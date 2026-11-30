#include "wyoming_protocol.h"

#include "application.h"
#include "audio_service.h"
#include "board.h"
#include "display.h"
#include "settings.h"
#include "system_info.h"
#include "assets/lang_config.h"

#include <cJSON.h>
#include <esp_app_desc.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <lwip/inet.h>
#include <lwip/netdb.h>
#include <lwip/sockets.h>

#if __has_include(<mdns.h>)
#include <mdns.h>
#define WYOMING_HAS_MDNS 1
#else
#define WYOMING_HAS_MDNS 0
#endif

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstring>
#include <errno.h>

#define TAG "Wyoming"

namespace {

constexpr const char* kWyomingVersion = "1.5.4";
constexpr size_t kMaxHeaderLineLen = 4096;
constexpr size_t kMaxDataLen = 16384;
constexpr size_t kMaxPayloadLen = 65536;
constexpr int kIoTimeoutMs = 2000;
constexpr int64_t kPlaybackTailUs = 180LL * 1000;  // 180ms I2S DMA drain tail

// Smart listening & adaptive endpointing constants
constexpr int64_t kChimeArmGraceUs = 160LL * 1000;       // Wait up to 160ms for chime playback to enqueue
constexpr int64_t kChimeDecayTailUs = 220LL * 1000;      // Acoustic decay tail after wake chime drains
constexpr int64_t kChimeMaxDecayTailUs = 450LL * 1000;   // Max post-chime guard if user speaks immediately
constexpr size_t kMaxPrerollFrames = 12;                 // 12 x 60ms = 720ms pre-roll (warms HA VAD & preserves opening consonant)
constexpr int kMaxStreamedPauseMs = 180;                 // Stream at most 180ms of silence during mid-sentence pauses (+60ms resume = 240ms < HA Aggressive 250ms)
constexpr int kHesitationPauseMs = 480;                  // Pause >= 480ms before resuming counts as a hesitation/thinking pause
constexpr int kTrailingSilenceFrames = 3;                // 180ms extra trailing silence before audio-stop (~360ms total tail for Whisper)

float ComputeFrameRms(const uint8_t* payload, size_t len, float& out_zcr) {
    const size_t n = len / sizeof(int16_t);
    if (n == 0) {
        out_zcr = 0.0f;
        return 0.0f;
    }
    const auto* samples = reinterpret_cast<const int16_t*>(payload);
    double sum_sq = 0.0;
    size_t crossings = 0;
    int16_t prev = samples[0];
    for (size_t i = 0; i < n; ++i) {
        const int32_t s = samples[i];
        sum_sq += static_cast<double>(s) * static_cast<double>(s);
        if ((s >= 0 && prev < 0) || (s < 0 && prev >= 0)) {
            ++crossings;
        }
        prev = static_cast<int16_t>(s);
    }
    out_zcr = static_cast<float>(crossings) / static_cast<float>(n);
    return static_cast<float>(std::sqrt(sum_sq / static_cast<double>(n)));
}

WyomingProtocol::SmartListenConfig ClampSmartConfig(WyomingProtocol::SmartListenConfig cfg) {
    cfg.wait_timeout_ms = std::clamp(cfg.wait_timeout_ms, 3000, 15000);
    cfg.silence_timeout_ms = std::clamp(cfg.silence_timeout_ms, 600, 4000);
    cfg.max_listen_ms = std::clamp(cfg.max_listen_ms, 10000, 45000);
    return cfg;
}

WyomingProtocol* g_active_wyoming = nullptr;

std::string MakeSafeHostname(const std::string& name) {
    std::string out;
    out.reserve(name.size());
    for (char c : name) {
        if (std::isalnum(static_cast<unsigned char>(c))) {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        } else if (c == ' ' || c == '-' || c == '_') {
            if (!out.empty() && out.back() != '-') {
                out.push_back('-');
            }
        }
    }
    while (!out.empty() && out.back() == '-') {
        out.pop_back();
    }
    if (out.empty()) {
        out = "rig-hover";
    }
    if (out.size() > 32) {
        out.resize(32);
    }
    return out;
}

std::string GetMacHexCompact() {
    std::string mac = SystemInfo::GetMacAddress();
    std::string out;
    out.reserve(12);
    for (char c : mac) {
        if (std::isxdigit(static_cast<unsigned char>(c))) {
            out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
        }
    }
    return out.empty() ? "righover0000" : out;
}

}  // namespace

WyomingProtocol* WyomingProtocol::GetActiveInstance() {
    return g_active_wyoming;
}

WyomingProtocol::WyomingProtocol() {
    server_sample_rate_ = 16000;
    server_frame_duration_ = 60;
    LoadConfigFromNvs();
    g_active_wyoming = this;
}

WyomingProtocol::~WyomingProtocol() {
    stop_requested_ = true;
    if (listen_fd_ >= 0) {
        shutdown(listen_fd_, SHUT_RDWR);
        close(listen_fd_);
        listen_fd_ = -1;
    }
    for (int i = 0; i < 40 && running_.load(); ++i) {
        vTaskDelay(pdMS_TO_TICKS(25));
    }
    if (server_task_stack_) {
        heap_caps_free(server_task_stack_);
        server_task_stack_ = nullptr;
    }
    if (server_task_tcb_) {
        heap_caps_free(server_task_tcb_);
        server_task_tcb_ = nullptr;
    }
    StopMdns();
    if (g_active_wyoming == this) {
        g_active_wyoming = nullptr;
    }
}

void WyomingProtocol::LoadConfigFromNvs() {
    std::lock_guard<std::mutex> lock(config_mutex_);
    Settings settings("wyoming", false);

#ifdef CONFIG_WYOMING_SATELLITE_NAME
    const char* default_name = CONFIG_WYOMING_SATELLITE_NAME;
#else
    const char* default_name = "RIG Hover";
#endif
#ifdef CONFIG_WYOMING_SATELLITE_AREA
    const char* default_area = CONFIG_WYOMING_SATELLITE_AREA;
#else
    const char* default_area = "";
#endif
#ifdef CONFIG_WYOMING_PORT
    const int default_port = CONFIG_WYOMING_PORT;
#else
    const int default_port = 10700;
#endif

    name_ = settings.GetString("name", default_name);
    if (name_.empty()) {
        name_ = default_name;
    }
    area_ = settings.GetString("area", default_area);
    port_ = settings.GetInt("port", default_port);
    if (port_ < 1024 || port_ > 65535) {
        port_ = default_port;
    }
#if CONFIG_USE_MICRO_WAKE_WORD
    constexpr WakeMode kDefaultWakeMode = WakeMode::kLocalWakeWord;
#else
    constexpr WakeMode kDefaultWakeMode = WakeMode::kHaWakeWord;
#endif
    int mode = settings.GetInt("wake_mode", static_cast<int>(kDefaultWakeMode));
    if (mode == static_cast<int>(WakeMode::kManualTrigger)) {
        wake_mode_.store(WakeMode::kManualTrigger);
    } else if (mode == static_cast<int>(WakeMode::kHaWakeWord)) {
        wake_mode_.store(WakeMode::kHaWakeWord);
#if CONFIG_USE_MICRO_WAKE_WORD
    } else if (mode == static_cast<int>(WakeMode::kLocalWakeWord)) {
        wake_mode_.store(WakeMode::kLocalWakeWord);
#endif
    } else {
        wake_mode_.store(kDefaultWakeMode);
    }
    hostname_ = MakeSafeHostname(name_);

    SmartListenConfig scfg;
    scfg.enabled = settings.GetInt("smart_vad", 1) != 0;
    scfg.wait_timeout_ms = settings.GetInt("wait_ms", scfg.wait_timeout_ms);
    scfg.silence_timeout_ms = settings.GetInt("sil_ms", scfg.silence_timeout_ms);
    scfg.max_listen_ms = settings.GetInt("max_ms", scfg.max_listen_ms);
    smart_cfg_ = ClampSmartConfig(scfg);
}

void WyomingProtocol::SaveConfigToNvs() {
    std::lock_guard<std::mutex> lock(config_mutex_);
    Settings settings("wyoming", true);
    settings.SetString("name", name_);
    settings.SetString("area", area_);
    settings.SetInt("port", port_);
    settings.SetInt("wake_mode", static_cast<int>(wake_mode_.load()));
    settings.SetInt("smart_vad", smart_cfg_.enabled ? 1 : 0);
    settings.SetInt("wait_ms", smart_cfg_.wait_timeout_ms);
    settings.SetInt("sil_ms", smart_cfg_.silence_timeout_ms);
    settings.SetInt("max_ms", smart_cfg_.max_listen_ms);
}

void WyomingProtocol::StartMdns() {
#if WYOMING_HAS_MDNS
    std::string host;
    std::string friendly_name;
    int port = 10700;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        host = hostname_;
        friendly_name = name_;
        port = port_;
    }

    if (mdns_started_) {
        mdns_free();
        mdns_started_ = false;
    }

    esp_err_t err = mdns_init();
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mDNS init failed: %s", esp_err_to_name(err));
        return;
    }
    mdns_started_ = true;

    mdns_hostname_set(host.c_str());
    mdns_instance_name_set(friendly_name.c_str());

    // Use MAC hex as _wyoming._tcp instance name to match wyoming-satellite
    // convention so Home Assistant generates a stable unique_id.
    std::string mac_id = GetMacHexCompact();
    mdns_txt_item_t wyoming_txt[] = {
        {"version", kWyomingVersion},
    };
    err = mdns_service_add(mac_id.c_str(), "_wyoming", "_tcp", static_cast<uint16_t>(port),
                           wyoming_txt, sizeof(wyoming_txt) / sizeof(wyoming_txt[0]));
    if (err != ESP_OK) {
        ESP_LOGW(TAG, "mDNS _wyoming._tcp add failed: %s", esp_err_to_name(err));
    } else {
        ESP_LOGW(TAG, "mDNS advertising _wyoming._tcp (%s) on %s.local:%d",
                 mac_id.c_str(), host.c_str(), port);
    }

    // Also advertise the on-device HTTP control panel
    mdns_service_add(friendly_name.c_str(), "_http", "_tcp", 80, nullptr, 0);
#else
    ESP_LOGW(TAG, "mDNS header not available; add manually in Home Assistant via IP:%d", port_);
#endif
}

void WyomingProtocol::StopMdns() {
#if WYOMING_HAS_MDNS
    if (mdns_started_) {
        mdns_free();
        mdns_started_ = false;
    }
#endif
}

bool WyomingProtocol::Start() {
    if (running_.load()) {
        return true;
    }

    stop_requested_ = false;
    restart_requested_ = false;
    StartMdns();

    auto task_entry = [](void* arg) {
        auto* self = static_cast<WyomingProtocol*>(arg);
        self->ServerTask();
        self->server_task_handle_ = nullptr;
        vTaskDelete(nullptr);
    };

    constexpr size_t kStackSize = 8192;
    if (!server_task_stack_) {
        server_task_stack_ = static_cast<StackType_t*>(
            heap_caps_malloc(kStackSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (!server_task_tcb_) {
        server_task_tcb_ = static_cast<StaticTask_t*>(
            heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    }
    if (server_task_stack_ && server_task_tcb_) {
        server_task_handle_ = xTaskCreateStaticPinnedToCore(
            task_entry, "wyoming_srv", kStackSize, this, 5,
            server_task_stack_, server_task_tcb_, 0);
        if (server_task_handle_ == nullptr) {
            ESP_LOGE(TAG, "Failed to create static wyoming_srv task");
            return false;
        }
    } else {
        BaseType_t ok = xTaskCreatePinnedToCore(
            task_entry, "wyoming_srv", kStackSize, this, 5, &server_task_handle_, 0);
        if (ok != pdPASS) {
            ESP_LOGE(TAG, "Failed to create wyoming_srv task");
            return false;
        }
    }
    return true;
}

bool WyomingProtocol::OpenAudioChannel() {
    if (active_fd_.load() < 0 || !satellite_running_.load()) {
        ESP_LOGW(TAG, "OpenAudioChannel requested but Home Assistant is not connected yet");
        SetStateString("Waiting for HA");
        if (on_audio_channel_closed_) {
            on_audio_channel_closed_();
        }
        return false;
    }
    if (on_audio_channel_opened_) {
        on_audio_channel_opened_();
    }
    return true;
}

void WyomingProtocol::CloseAudioChannel(bool send_goodbye) {
    int fd = active_fd_.load();
    ResetSmartListenState();
    pipeline_active_.store(false);
    pending_pipeline_restart_us_.store(0);
    if (streaming_mic_.exchange(false) && send_goodbye && fd >= 0) {
        cJSON* data = cJSON_CreateObject();
        cJSON_AddNumberToObject(data, "timestamp", mic_timestamp_ms_);
        SendEvent(fd, "audio-stop", data);
        cJSON_Delete(data);
    }
    if (on_audio_channel_closed_) {
        on_audio_channel_closed_();
    }
}

bool WyomingProtocol::IsAudioChannelOpened() const {
    return active_fd_.load() >= 0 && satellite_running_.load() &&
           (streaming_mic_.load() || smart_listen_active_.load());
}

void WyomingProtocol::SendStartListening(ListeningMode /*mode*/) {
    int fd = active_fd_.load();
    if (fd < 0 || !satellite_running_.load()) {
        ESP_LOGW(TAG, "Cannot start listening: HA not connected");
        return;
    }

    const bool ha_wake = (wake_mode_.load() == WakeMode::kHaWakeWord);
    if (ha_wake && (pipeline_active_.load() || pending_pipeline_restart_us_.load() > 0)) {
        // Either a pipeline is already running or ServerTask has a delayed restart
        // scheduled after 'played' / 'error' to let HA finish RUN_END cleanly.
        return;
    }

    const auto scfg = GetSmartListenConfig();
    if (!ha_wake && scfg.enabled) {
        std::lock_guard<std::mutex> lock(smart_mutex_);
        ResetSmartListenStateLocked();
        smart_state_ = SmartListenState::kWaitChime;
        smart_listen_active_.store(true);
        chime_wait_start_us_ = esp_timer_get_time();
        chime_empty_since_us_ = 0;
        chime_saw_playback_ = !Application::GetInstance().GetAudioService().IsPlaybackEmpty();
        last_adaptive_silence_ms_.store(scfg.silence_timeout_ms);
        SetStateString("Listening (Chime)");
        ESP_LOGI(TAG, "Smart listen started (wait=%dms, sil=%dms, max=%dms)",
                 scfg.wait_timeout_ms, scfg.silence_timeout_ms, scfg.max_listen_ms);
        return;
    }

    ResetSmartListenState();
    StartPipelineLocked(ha_wake);
}

void WyomingProtocol::SendStopListening() {
    int fd = active_fd_.load();
    ResetSmartListenState();
    pipeline_active_.store(false);
    pending_pipeline_restart_us_.store(0);
    if (streaming_mic_.exchange(false) && fd >= 0) {
        cJSON* data = cJSON_CreateObject();
        cJSON_AddNumberToObject(data, "timestamp", mic_timestamp_ms_);
        SendEvent(fd, "audio-stop", data);
        cJSON_Delete(data);
        SetStateString("Idle");
    }
}

void WyomingProtocol::SendAbortSpeaking(AbortReason /*reason*/) {
    receiving_tts_ = false;
    if (waiting_for_playback_done_.exchange(false)) {
        int fd = active_fd_.load();
        if (fd >= 0) {
            SendPlayed(fd);
        }
    }
}

bool WyomingProtocol::SendRawPcmChunk(int fd, const uint8_t* payload, size_t payload_len,
                                      int rate, int width, int channels) {
    if (fd < 0 || !payload || payload_len == 0) {
        return false;
    }

    cJSON* data = cJSON_CreateObject();
    cJSON_AddNumberToObject(data, "rate", rate);
    cJSON_AddNumberToObject(data, "width", width);
    cJSON_AddNumberToObject(data, "channels", channels);
    cJSON_AddNumberToObject(data, "timestamp", mic_timestamp_ms_);

    bool ok = SendEvent(fd, "audio-chunk", data, payload, payload_len);
    cJSON_Delete(data);

    if (ok) {
        size_t samples = payload_len / static_cast<size_t>(width * channels);
        mic_timestamp_ms_ += static_cast<uint32_t>((samples * 1000) / static_cast<size_t>(rate));
        tx_audio_chunks_.fetch_add(1);
    }
    return ok;
}

bool WyomingProtocol::SendAudio(std::unique_ptr<AudioStreamPacket> packet) {
    if (!packet || packet->payload.empty()) {
        return true;
    }
    int fd = active_fd_.load();
    if (fd < 0 || !satellite_running_.load()) {
        // Discard stale mic packets while paused/restarting so they don't accumulate
        return true;
    }
    if (smart_listen_active_.load()) {
        return HandleSmartAudioFrame(std::move(packet));
    }
    if (!streaming_mic_.load()) {
        return true;
    }

    int rate = packet->sample_rate > 0 ? packet->sample_rate : 16000;
    int width = packet->sample_width > 0 ? packet->sample_width : 2;
    int channels = packet->channels > 0 ? packet->channels : 1;
    return SendRawPcmChunk(fd, packet->payload.data(), packet->payload.size(), rate, width, channels);
}

void WyomingProtocol::ResetSmartListenStateLocked() {
    smart_listen_active_.store(false);
    smart_state_ = SmartListenState::kIdle;
    chime_wait_start_us_ = 0;
    chime_empty_since_us_ = 0;
    chime_saw_playback_ = false;
    wait_speech_start_us_ = 0;
    capture_start_us_ = 0;
    onset_speech_frames_ = 0;
    active_speech_ms_ = 0;
    silence_run_ms_ = 0;
    sent_pause_ms_ = 0;
    pause_count_ = 0;
    preroll_frames_.clear();
    pause_resume_frame_.reset();
}

void WyomingProtocol::ResetSmartListenState() {
    std::lock_guard<std::mutex> lock(smart_mutex_);
    pending_wake_word_.clear();
    ResetSmartListenStateLocked();
}

int WyomingProtocol::ComputeAdaptiveSilenceMsLocked(const SmartListenConfig& cfg) const {
    int threshold = cfg.silence_timeout_ms;

    // 1. Short/incomplete opening protection (e.g. "Um...", "Hey...", "Why do...")
    if (active_speech_ms_ < 900) {
        threshold += 1000;
    } else if (active_speech_ms_ < 1800) {
        threshold += 500;
    }

    // 2. Hesitation-cadence adaptation: if the speaker already paused to think and kept going,
    // give additional breathing room for subsequent mid-sentence pauses.
    if (pause_count_ > 0) {
        threshold += std::min(pause_count_ * 400, 1000);
    }

    // 3. Fluent long-utterance snappiness: if they spoke smoothly for >=4.5s with zero pauses,
    // respond a bit faster once they stop.
    if (active_speech_ms_ >= 4500 && pause_count_ == 0) {
        threshold = std::max(threshold - 300, 1000);
    }

    return std::clamp(threshold, 600, 4200);
}

void WyomingProtocol::FinishSmartCaptureLocked(int fd, const char* reason) {
    if (fd >= 0 && streaming_mic_.exchange(false)) {
        // Send a short clean trailing silence tail (~180-240ms on top of the 180ms pause tail)
        // so Whisper/STT preserves final consonants, then close the stream immediately.
        if (pause_resume_frame_ && !pause_resume_frame_->payload.empty()) {
            int rate = pause_resume_frame_->sample_rate > 0 ? pause_resume_frame_->sample_rate : 16000;
            int width = pause_resume_frame_->sample_width > 0 ? pause_resume_frame_->sample_width : 2;
            int channels = pause_resume_frame_->channels > 0 ? pause_resume_frame_->channels : 1;
            SendRawPcmChunk(fd, pause_resume_frame_->payload.data(), pause_resume_frame_->payload.size(),
                            rate, width, channels);
        }
        static const uint8_t kZeroFrame[1920] = {};  // 60ms @ 16kHz 16-bit mono
        for (int i = 0; i < kTrailingSilenceFrames; ++i) {
            SendRawPcmChunk(fd, kZeroFrame, sizeof(kZeroFrame), 16000, 2, 1);
        }
        cJSON* stop_data = cJSON_CreateObject();
        cJSON_AddNumberToObject(stop_data, "timestamp", mic_timestamp_ms_);
        SendEvent(fd, "audio-stop", stop_data);
        cJSON_Delete(stop_data);
    }

    ESP_LOGW(TAG, "Smart listen finished (%s): speech=%dms, pauses=%d, silence=%dms, sent=%ums -> audio-stop",
             reason, active_speech_ms_, pause_count_, silence_run_ms_,
             static_cast<unsigned>(mic_timestamp_ms_));
    pending_wake_word_.clear();
    ResetSmartListenStateLocked();
    SetStateString("Thinking");
}

bool WyomingProtocol::HandleSmartAudioFrame(std::unique_ptr<AudioStreamPacket> packet) {
    const int fd = active_fd_.load();
    if (fd < 0 || !satellite_running_.load()) {
        ResetSmartListenState();
        return true;
    }

    const int rate = packet->sample_rate > 0 ? packet->sample_rate : 16000;
    const int width = packet->sample_width > 0 ? packet->sample_width : 2;
    const int channels = packet->channels > 0 ? packet->channels : 1;
    const size_t samples = packet->payload.size() / static_cast<size_t>(width * channels);
    const int frame_ms = (samples > 0 && rate > 0)
                             ? std::max(10, static_cast<int>((samples * 1000) / static_cast<size_t>(rate)))
                             : 60;

    float zcr = 0.0f;
    const float rms = ComputeFrameRms(packet->payload.data(), packet->payload.size(), zcr);
    const int64_t now_us = esp_timer_get_time();
    const SmartListenConfig cfg = GetSmartListenConfig();

    bool ok = true;
    bool schedule_idle = false;
    bool schedule_thinking = false;

    {
        std::lock_guard<std::mutex> lock(smart_mutex_);
        if (!smart_listen_active_.load() || smart_state_ == SmartListenState::kIdle) {
            return true;
        }

        // Phase 1: Wait for wake chime playback + acoustic decay tail so the chime never triggers VAD
        if (smart_state_ == SmartListenState::kWaitChime) {
            const bool playback_empty = Application::GetInstance().GetAudioService().IsPlaybackEmpty();
            if (!playback_empty) {
                chime_saw_playback_ = true;
                chime_empty_since_us_ = 0;
                return true;
            }
            if (chime_empty_since_us_ == 0) {
                chime_empty_since_us_ = now_us;
            }
            bool chime_done = false;
            if (chime_saw_playback_) {
                const int64_t post_empty_us = now_us - chime_empty_since_us_;
                chime_done = (post_empty_us >= kChimeDecayTailUs && !packet->vad_speech) ||
                             (post_empty_us >= kChimeMaxDecayTailUs);
            } else {
                chime_done = (now_us - chime_wait_start_us_) >= kChimeArmGraceUs;
            }
            if (!chime_done) {
                return true;
            }

            smart_state_ = SmartListenState::kWaitSpeech;
            wait_speech_start_us_ = now_us;
            onset_speech_frames_ = 0;
            noise_floor_rms_ = std::clamp(rms, 40.0f, 800.0f);
            noise_floor_frames_ = 1;
            last_noise_floor_rms_.store(noise_floor_rms_);
            preroll_frames_.clear();
            SetStateString("Waiting for Speech");
            ESP_LOGI(TAG, "Smart listen armed: waiting up to %d ms for speech (noise_rms=%.0f)",
                     cfg.wait_timeout_ms, noise_floor_rms_);
        }

        // Phase 2: Patient pre-speech wait (default 8s) with rolling 720ms pre-roll ring buffer
        if (smart_state_ == SmartListenState::kWaitSpeech) {
#if CONFIG_USE_AUDIO_PROCESSOR && !CONFIG_USE_DEVICE_AEC
            const bool afe_voice = packet->vad_speech && (rms >= 40.0f);
            const bool strong_voice = afe_voice && (rms >= std::max(noise_floor_rms_ * 2.0f, 180.0f));
#else
            const bool afe_voice = (rms >= std::max(noise_floor_rms_ * 2.5f, 280.0f)) &&
                                   (zcr >= 0.015f && zcr <= 0.45f);
            const bool strong_voice = afe_voice && (rms >= std::max(noise_floor_rms_ * 3.5f, 450.0f));
#endif
            if (!afe_voice) {
                float alpha = (noise_floor_frames_ < 5) ? 0.25f : (rms > noise_floor_rms_ ? 0.01f : 0.04f);
                noise_floor_rms_ = std::clamp(noise_floor_rms_ * (1.0f - alpha) + rms * alpha, 30.0f, 1500.0f);
                ++noise_floor_frames_;
                last_noise_floor_rms_.store(noise_floor_rms_);
            }

            preroll_frames_.push_back(std::move(packet));
            while (preroll_frames_.size() > kMaxPrerollFrames) {
                preroll_frames_.pop_front();
            }

            if (afe_voice) {
                ++onset_speech_frames_;
                const int needed_frames = strong_voice ? 2 : 3;  // 120ms clear voice, 180ms soft voice
                if (onset_speech_frames_ >= needed_frames) {
                    // Speech confirmed: notify HA of deferred local wake word, start ASR pipeline,
                    // and flush the 720ms pre-roll buffer so opening syllables are preserved.
                    if (!pending_wake_word_.empty()) {
                        cJSON* det = cJSON_CreateObject();
                        cJSON_AddStringToObject(det, "name", pending_wake_word_.c_str());
                        cJSON_AddNumberToObject(det, "timestamp", 0);
                        SendEvent(fd, "detection", det);
                        cJSON_Delete(det);
                        pending_wake_word_.clear();
                    }
                    StartPipelineLocked(false);
                    for (auto& pre : preroll_frames_) {
                        if (pre && !pre->payload.empty()) {
                            int pr = pre->sample_rate > 0 ? pre->sample_rate : 16000;
                            int pw = pre->sample_width > 0 ? pre->sample_width : 2;
                            int pc = pre->channels > 0 ? pre->channels : 1;
                            if (!SendRawPcmChunk(fd, pre->payload.data(), pre->payload.size(), pr, pw, pc)) {
                                ok = false;
                                break;
                            }
                        }
                    }
                    preroll_frames_.clear();

                    smart_state_ = SmartListenState::kCapturingSpeech;
                    capture_start_us_ = now_us;
                    active_speech_ms_ = onset_speech_frames_ * frame_ms;
                    silence_run_ms_ = 0;
                    sent_pause_ms_ = 0;
                    pause_count_ = 0;
                    pause_resume_frame_.reset();
                    last_adaptive_silence_ms_.store(ComputeAdaptiveSilenceMsLocked(cfg));
                    SetStateString("Hearing Speech");
                    ESP_LOGW(TAG, "Smart listen speech onset after %lld ms (rms=%.0f, noise=%.0f) -> HA pipeline started",
                             static_cast<long long>((now_us - wait_speech_start_us_) / 1000LL),
                             rms, noise_floor_rms_);
                }
            } else {
                onset_speech_frames_ = 0;
                if (now_us - wait_speech_start_us_ >= static_cast<int64_t>(cfg.wait_timeout_ms) * 1000LL) {
                    ESP_LOGW(TAG, "Smart listen pre-speech timeout (%d ms) -> returning to standby",
                             cfg.wait_timeout_ms);
                    pending_wake_word_.clear();
                    ResetSmartListenStateLocked();
                    SetStateString(wake_mode_.load() == WakeMode::kLocalWakeWord
                                       ? "Wake Listening (Local)"
                                       : "Ready");
                    schedule_idle = true;
                }
            }
        } else if (smart_state_ == SmartListenState::kCapturingSpeech) {
            // Phase 3: Active speech capture with pause compaction & adaptive endpointing
#if CONFIG_USE_AUDIO_PROCESSOR && !CONFIG_USE_DEVICE_AEC
            const bool afe_voice = packet->vad_speech && (rms >= 35.0f);
            const bool energy_voice = (rms >= std::max(noise_floor_rms_ * 3.0f, 350.0f)) &&
                                      (zcr >= 0.015f && zcr <= 0.45f);
            const bool is_speech = afe_voice || energy_voice;
#else
            const bool is_speech = (rms >= std::max(noise_floor_rms_ * 2.2f, 240.0f)) &&
                                   (zcr >= 0.015f && zcr <= 0.45f);
#endif
            if (!is_speech) {
                float alpha = (rms > noise_floor_rms_) ? 0.008f : 0.03f;
                noise_floor_rms_ = std::clamp(noise_floor_rms_ * (1.0f - alpha) + rms * alpha, 30.0f, 1500.0f);
                last_noise_floor_rms_.store(noise_floor_rms_);
            }

            if (is_speech) {
                if (silence_run_ms_ >= kHesitationPauseMs) {
                    ++pause_count_;
                    ESP_LOGI(TAG, "Smart listen resumed after %d ms pause (hesitation #%d)",
                             silence_run_ms_, pause_count_);
                }
                if (pause_resume_frame_ && !pause_resume_frame_->payload.empty()) {
                    int pr = pause_resume_frame_->sample_rate > 0 ? pause_resume_frame_->sample_rate : 16000;
                    int pw = pause_resume_frame_->sample_width > 0 ? pause_resume_frame_->sample_width : 2;
                    int pc = pause_resume_frame_->channels > 0 ? pause_resume_frame_->channels : 1;
                    SendRawPcmChunk(fd, pause_resume_frame_->payload.data(),
                                    pause_resume_frame_->payload.size(), pr, pw, pc);
                    pause_resume_frame_.reset();
                }
                silence_run_ms_ = 0;
                sent_pause_ms_ = 0;
                active_speech_ms_ += frame_ms;
                last_adaptive_silence_ms_.store(ComputeAdaptiveSilenceMsLocked(cfg));
                ok = SendRawPcmChunk(fd, packet->payload.data(), packet->payload.size(),
                                     rate, width, channels);
            } else {
                silence_run_ms_ += frame_ms;
                if (sent_pause_ms_ < kMaxStreamedPauseMs) {
                    ok = SendRawPcmChunk(fd, packet->payload.data(), packet->payload.size(),
                                         rate, width, channels);
                    sent_pause_ms_ += frame_ms;
                } else {
                    // Hold back long internal silence so HA's server-side VAD doesn't cut off
                    // mid-question; retain the latest 60ms room-tone frame for smooth resume.
                    pause_resume_frame_ = std::move(packet);
                }

                const int adaptive_sil_ms = ComputeAdaptiveSilenceMsLocked(cfg);
                last_adaptive_silence_ms_.store(adaptive_sil_ms);
                if (silence_run_ms_ >= adaptive_sil_ms) {
                    FinishSmartCaptureLocked(fd, "adaptive_silence");
                    schedule_thinking = true;
                }
            }

            if (!schedule_thinking &&
                (now_us - capture_start_us_ >= static_cast<int64_t>(cfg.max_listen_ms) * 1000LL)) {
                FinishSmartCaptureLocked(fd, "max_duration");
                schedule_thinking = true;
            }
        }
    }

    if (schedule_idle) {
        Application::GetInstance().Schedule([]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateListening) {
                app.SetDeviceState(kDeviceStateIdle);
            }
        });
    } else if (schedule_thinking) {
        Application::GetInstance().Schedule([]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateListening) {
                app.GetAudioService().EnableVoiceProcessing(false);
                auto display = Board::GetInstance().GetDisplay();
                if (display) {
                    display->SetEmotion("thinking");
                    display->SetStatus(Lang::Strings::THINKING());
                }
            }
        });
    }
    return ok;
}

void WyomingProtocol::CheckSmartListenTimeout() {
    if (!smart_listen_active_.load()) {
        return;
    }

    const int64_t now_us = esp_timer_get_time();
    const SmartListenConfig cfg = GetSmartListenConfig();
    bool schedule_idle = false;
    bool schedule_thinking = false;

    {
        std::lock_guard<std::mutex> lock(smart_mutex_);
        if (!smart_listen_active_.load() || smart_state_ == SmartListenState::kIdle) {
            return;
        }
        if (smart_state_ == SmartListenState::kWaitSpeech) {
            if (now_us - wait_speech_start_us_ >= static_cast<int64_t>(cfg.wait_timeout_ms) * 1000LL) {
                ESP_LOGW(TAG, "Smart listen pre-speech watchdog timeout (%d ms) -> standby",
                         cfg.wait_timeout_ms);
                pending_wake_word_.clear();
                ResetSmartListenStateLocked();
                SetStateString(wake_mode_.load() == WakeMode::kLocalWakeWord
                                   ? "Wake Listening (Local)"
                                   : "Ready");
                schedule_idle = true;
            }
        } else if (smart_state_ == SmartListenState::kCapturingSpeech) {
            if (now_us - capture_start_us_ >= static_cast<int64_t>(cfg.max_listen_ms) * 1000LL) {
                FinishSmartCaptureLocked(active_fd_.load(), "watchdog_max_duration");
                schedule_thinking = true;
            }
        }
    }

    if (schedule_idle) {
        Application::GetInstance().Schedule([]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateListening) {
                app.SetDeviceState(kDeviceStateIdle);
            }
        });
    } else if (schedule_thinking) {
        Application::GetInstance().Schedule([]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateListening) {
                app.GetAudioService().EnableVoiceProcessing(false);
                auto display = Board::GetInstance().GetDisplay();
                if (display) {
                    display->SetEmotion("thinking");
                    display->SetStatus(Lang::Strings::THINKING());
                }
            }
        });
    }
}

bool WyomingProtocol::SendText(const std::string& /*text*/) {
    return true;
}

void WyomingProtocol::StartPipelineLocked(bool ha_wake_mode) {
    int fd = active_fd_.load();
    if (fd < 0) {
        return;
    }

    mic_timestamp_ms_ = 0;
    pending_pipeline_restart_us_.store(0);

    // Always use restart_on_end=false so the satellite controls when the next wake-word
    // pipeline starts (300 ms after 'played' or 1.5 s after an 'error'). This prevents
    // HA from re-arming during TTS playback and guarantees recovery after stt-no-text-recognized
    // where HA sets _pipeline_error=True and refuses to auto-restart.
    cJSON* pipe = cJSON_CreateObject();
    cJSON_AddStringToObject(pipe, "start_stage", ha_wake_mode ? "wake" : "asr");
    cJSON_AddStringToObject(pipe, "end_stage", "tts");
    cJSON_AddBoolToObject(pipe, "restart_on_end", false);
    SendEvent(fd, "run-pipeline", pipe);
    cJSON_Delete(pipe);

    ESP_LOGW(TAG, "Starting Wyoming pipeline (start_stage=%s, restart_on_end=false)",
             ha_wake_mode ? "wake" : "asr");

    cJSON* astart = cJSON_CreateObject();
    cJSON_AddNumberToObject(astart, "rate", 16000);
    cJSON_AddNumberToObject(astart, "width", 2);
    cJSON_AddNumberToObject(astart, "channels", 1);
    cJSON_AddNumberToObject(astart, "timestamp", 0);
    SendEvent(fd, "audio-start", astart);
    cJSON_Delete(astart);

    pipeline_active_.store(true);
    streaming_mic_ = true;
    SetStateString(ha_wake_mode ? "Streaming (HA Wake)" : "Listening");
}

void WyomingProtocol::TriggerListen() {
    auto& app = Application::GetInstance();
    if (active_fd_.load() < 0 || !satellite_running_.load()) {
        ESP_LOGW(TAG, "TriggerListen ignored: HA not connected");
        return;
    }
    if (app.GetDeviceState() == kDeviceStateIdle) {
        app.ToggleChatState();
    }
}

void WyomingProtocol::NotifyLocalWakeWord(const std::string& wake_word) {
    const auto scfg = GetSmartListenConfig();
    if (scfg.enabled && wake_mode_.load() != WakeMode::kHaWakeWord) {
        // Defer sending 'detection' until speech actually begins so HA never receives
        // an orphaned wake event if the user stays silent and times out locally.
        std::lock_guard<std::mutex> lock(smart_mutex_);
        pending_wake_word_ = wake_word;
        SetStateString("Wake Word Detected (" + wake_word + ")");
        return;
    }

    int fd = active_fd_.load();
    if (fd >= 0 && satellite_running_.load()) {
        cJSON* data = cJSON_CreateObject();
        cJSON_AddStringToObject(data, "name", wake_word.c_str());
        cJSON_AddNumberToObject(data, "timestamp", 0);
        SendEvent(fd, "detection", data);
        cJSON_Delete(data);
    }
    SetStateString("Wake Word Detected (" + wake_word + ")");
}

WyomingProtocol::SmartListenConfig WyomingProtocol::GetSmartListenConfig() const {
    std::lock_guard<std::mutex> lock(config_mutex_);
    return smart_cfg_;
}

bool WyomingProtocol::UpdateSmartListenConfig(const SmartListenConfig& cfg) {
    const auto clamped = ClampSmartConfig(cfg);
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        smart_cfg_ = clamped;
    }
    SaveConfigToNvs();
    ESP_LOGW(TAG, "Smart listen config updated: enabled=%d, wait=%dms, sil=%dms, max=%dms",
             clamped.enabled ? 1 : 0, clamped.wait_timeout_ms,
             clamped.silence_timeout_ms, clamped.max_listen_ms);
    return true;
}

bool WyomingProtocol::UpdateConfig(const std::string& name, const std::string& area, int port, WakeMode wake_mode) {
    if (port < 1024 || port > 65535) {
        return false;
    }

    bool port_changed = false;
    bool mdns_changed = false;
    bool wake_mode_changed = (wake_mode_.load() != wake_mode);

    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        std::string clean_name = name.empty() ? "RIG Hover" : name;
        if (clean_name != name_ || area != area_) {
            name_ = clean_name;
            area_ = area;
            hostname_ = MakeSafeHostname(name_);
            mdns_changed = true;
        }
        if (port != port_) {
            port_ = port;
            port_changed = true;
            mdns_changed = true;
        }
    }

    wake_mode_.store(wake_mode);
    SaveConfigToNvs();

    if (mdns_changed) {
        StartMdns();
    }
    if (port_changed) {
        restart_requested_ = true;
        if (listen_fd_ >= 0) {
            shutdown(listen_fd_, SHUT_RDWR);
            close(listen_fd_);
            listen_fd_ = -1;
        }
    } else if (wake_mode_changed) {
        pending_pipeline_restart_us_.store(0);
        // Apply new wake mode immediately
        if (wake_mode == WakeMode::kHaWakeWord) {
            Application::GetInstance().Schedule([sat = satellite_running_.load()]() {
                auto& app = Application::GetInstance();
                app.GetAudioService().EnableWakeWordDetection(false);
                if (sat && app.GetDeviceState() == kDeviceStateIdle) {
                    app.ToggleChatState();
                }
            });
        } else if (wake_mode == WakeMode::kLocalWakeWord) {
            SendStopListening();
            SetStateString(satellite_running_.load() ? "Wake Listening (Local)" : "Waiting for HA");
            Application::GetInstance().Schedule([]() {
                auto& app = Application::GetInstance();
                if (app.GetDeviceState() != kDeviceStateIdle) {
                    app.SetDeviceState(kDeviceStateIdle);
                } else {
                    app.GetAudioService().EnableWakeWordDetection(true);
                }
            });
        } else {
            SendStopListening();
            SetStateString(satellite_running_.load() ? "Ready" : "Waiting for HA");
            Application::GetInstance().Schedule([]() {
                auto& app = Application::GetInstance();
                app.GetAudioService().EnableWakeWordDetection(false);
                if (app.GetDeviceState() != kDeviceStateIdle) {
                    app.SetDeviceState(kDeviceStateIdle);
                }
            });
        }
    }
    return true;
}

WyomingProtocol::StatusSnapshot WyomingProtocol::GetStatusSnapshot() const {
    StatusSnapshot snap;
    snap.running = running_.load();
    snap.ha_connected = active_fd_.load() >= 0;
    snap.satellite_running = satellite_running_.load();
    snap.streaming_mic = streaming_mic_.load();
    snap.receiving_tts = receiving_tts_.load();
    snap.wake_mode = wake_mode_.load();
    snap.pings_replied = pings_replied_.load();
    snap.rx_audio_chunks = rx_audio_chunks_.load();
    snap.tx_audio_chunks = tx_audio_chunks_.load();
    snap.noise_floor_rms = last_noise_floor_rms_.load();
    snap.adaptive_silence_ms = last_adaptive_silence_ms_.load();
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        snap.port = port_;
        snap.name = name_;
        snap.area = area_;
        snap.hostname = hostname_;
        snap.smart_listen = smart_cfg_;
    }
    {
        std::lock_guard<std::mutex> lock(status_mutex_);
        snap.peer_ip = peer_ip_;
        snap.state = state_str_;
        snap.last_transcript = last_transcript_;
        snap.last_response = last_response_;
        snap.last_error = last_error_;
    }
    return snap;
}

void WyomingProtocol::SetStateString(const std::string& st) {
    std::lock_guard<std::mutex> lock(status_mutex_);
    state_str_ = st;
}

void WyomingProtocol::EmitSyntheticJson(const char* json_str) {
    if (!on_incoming_json_ || !json_str) {
        return;
    }
    cJSON* root = cJSON_Parse(json_str);
    if (root) {
        on_incoming_json_(root);
        cJSON_Delete(root);
    }
}

void WyomingProtocol::CloseSlot(ClientSlot& slot) {
    if (slot.fd < 0) {
        return;
    }
    bool was_active = (slot.fd == active_fd_.load());
    ESP_LOGW(TAG, "Closing Wyoming client %s (fd=%d, active=%d)",
             slot.peer_ip.c_str(), slot.fd, was_active ? 1 : 0);
    shutdown(slot.fd, SHUT_RDWR);
    close(slot.fd);
    slot.fd = -1;
    slot.is_satellite = false;
    slot.peer_ip.clear();

    if (was_active) {
        active_fd_.store(-1);
        satellite_running_.store(false);
        ResetSmartListenState();
        pipeline_active_.store(false);
        pending_pipeline_restart_us_.store(0);
        streaming_mic_.store(false);
        receiving_tts_.store(false);
        waiting_for_playback_done_.store(false);
        {
            std::lock_guard<std::mutex> lock(status_mutex_);
            peer_ip_.clear();
            state_str_ = "Waiting for HA";
        }
        if (on_audio_channel_closed_) {
            on_audio_channel_closed_();
        }
    }
}

void WyomingProtocol::ServerTask() {
    running_ = true;

    while (!stop_requested_.load()) {
        restart_requested_ = false;
        int bind_port = 10700;
        {
            std::lock_guard<std::mutex> lock(config_mutex_);
            bind_port = port_;
        }

        int srv = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
        if (srv < 0) {
            ESP_LOGE(TAG, "socket() failed: errno=%d", errno);
            vTaskDelay(pdMS_TO_TICKS(1000));
            continue;
        }

        int opt = 1;
        setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

        struct sockaddr_in addr = {};
        addr.sin_family = AF_INET;
        addr.sin_addr.s_addr = htonl(INADDR_ANY);
        addr.sin_port = htons(static_cast<uint16_t>(bind_port));

        if (bind(srv, reinterpret_cast<struct sockaddr*>(&addr), sizeof(addr)) < 0) {
            ESP_LOGE(TAG, "bind(port=%d) failed: errno=%d", bind_port, errno);
            close(srv);
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        if (listen(srv, 4) < 0) {
            ESP_LOGE(TAG, "listen() failed: errno=%d", errno);
            close(srv);
            vTaskDelay(pdMS_TO_TICKS(2000));
            continue;
        }

        listen_fd_ = srv;
        ESP_LOGW(TAG, "Wyoming Satellite TCP server listening on port %d", bind_port);
        SetStateString("Waiting for HA");

        ClientSlot slots[kMaxClients];

        while (!stop_requested_.load() && !restart_requested_.load()) {
            fd_set readfds;
            FD_ZERO(&readfds);
            int max_fd = srv;
            FD_SET(srv, &readfds);

            for (int i = 0; i < kMaxClients; ++i) {
                if (slots[i].fd >= 0) {
                    FD_SET(slots[i].fd, &readfds);
                    if (slots[i].fd > max_fd) {
                        max_fd = slots[i].fd;
                    }
                }
            }

            struct timeval tv;
            tv.tv_sec = 0;
            tv.tv_usec = 25000;  // 25ms tick to check playback drain without delaying pings

            int ready = select(max_fd + 1, &readfds, nullptr, nullptr, &tv);
            if (ready < 0) {
                if (errno == EINTR) {
                    continue;
                }
                if (stop_requested_.load() || restart_requested_.load()) {
                    break;
                }
                ESP_LOGW(TAG, "select() error: errno=%d", errno);
                vTaskDelay(pdMS_TO_TICKS(50));
                continue;
            }

            // Accept new connection
            if (ready > 0 && FD_ISSET(srv, &readfds)) {
                struct sockaddr_in cli_addr = {};
                socklen_t cli_len = sizeof(cli_addr);
                int cfd = accept(srv, reinterpret_cast<struct sockaddr*>(&cli_addr), &cli_len);
                if (cfd >= 0) {
                    int nodelay = 1;
                    setsockopt(cfd, IPPROTO_TCP, TCP_NODELAY, &nodelay, sizeof(nodelay));
                    int keepalive = 1;
                    setsockopt(cfd, SOL_SOCKET, SO_KEEPALIVE, &keepalive, sizeof(keepalive));

                    char ip_buf[INET_ADDRSTRLEN] = {};
                    inet_ntop(AF_INET, &cli_addr.sin_addr, ip_buf, sizeof(ip_buf));

                    // Pick an empty slot; if full, recycle a non-satellite probe slot first
                    int target = -1;
                    for (int i = 0; i < kMaxClients; ++i) {
                        if (slots[i].fd < 0) {
                            target = i;
                            break;
                        }
                    }
                    if (target < 0) {
                        for (int i = 0; i < kMaxClients; ++i) {
                            if (!slots[i].is_satellite) {
                                CloseSlot(slots[i]);
                                target = i;
                                break;
                            }
                        }
                    }
                    if (target < 0) {
                        CloseSlot(slots[0]);
                        target = 0;
                    }

                    slots[target].fd = cfd;
                    slots[target].peer_ip = ip_buf;
                    slots[target].is_satellite = false;
                    ESP_LOGW(TAG, "Accepted Wyoming TCP client %s (fd=%d, slot=%d)", ip_buf, cfd, target);
                }
            }

            // Handle client events
            if (ready > 0) {
                for (int i = 0; i < kMaxClients; ++i) {
                    if (slots[i].fd >= 0 && FD_ISSET(slots[i].fd, &readfds)) {
                        if (!HandleClientReadable(slots[i])) {
                            CloseSlot(slots[i]);
                        }
                    }
                }
            }

            // Asynchronously check TTS playback completion, smart listen timeouts, and scheduled restarts
            CheckTtsPlaybackComplete();
            CheckSmartListenTimeout();
            CheckPendingPipelineRestart();
        }

        for (int i = 0; i < kMaxClients; ++i) {
            CloseSlot(slots[i]);
        }
        if (listen_fd_ >= 0) {
            close(listen_fd_);
            listen_fd_ = -1;
        }
    }

    running_ = false;
}

void WyomingProtocol::CheckTtsPlaybackComplete() {
    if (!waiting_for_playback_done_.load()) {
        return;
    }
    auto& audio = Application::GetInstance().GetAudioService();
    if (!audio.IsPlaybackEmpty()) {
        return;
    }
    int64_t now = esp_timer_get_time();
    if (now - tts_stop_time_us_ < kPlaybackTailUs) {
        return;
    }

    waiting_for_playback_done_.store(false);
    pipeline_active_.store(false);
    const bool ha_wake = (wake_mode_.load() == WakeMode::kHaWakeWord && satellite_running_.load());
    const bool local_wake = (wake_mode_.load() == WakeMode::kLocalWakeWord && satellite_running_.load());
    if (ha_wake) {
        SetStateString("Restarting HA Wake");
    } else if (local_wake) {
        SetStateString("Wake Listening (Local)");
    } else {
        SetStateString(satellite_running_.load() ? "Ready" : "Waiting for HA");
    }

    int fd = active_fd_.load();
    if (fd >= 0) {
        ESP_LOGW(TAG, "TTS playback complete -> sending 'played' to HA");
        SendPlayed(fd);
    }

    if (ha_wake && fd >= 0) {
        // Give HA 300ms to finish RUN_END after 'played' before starting the next wake pipeline
        pending_pipeline_restart_us_.store(esp_timer_get_time() + 300000LL);
    }

    // Tell Application TTS playback ended (transitions Speaking -> Listening and re-enables mic)
    EmitSyntheticJson("{\"type\":\"tts\",\"state\":\"stop\"}");
}

void WyomingProtocol::CheckPendingPipelineRestart() {
    int64_t due_us = pending_pipeline_restart_us_.load();
    if (due_us <= 0) {
        return;
    }
    if (esp_timer_get_time() < due_us) {
        return;
    }
    pending_pipeline_restart_us_.store(0);

    if (wake_mode_.load() != WakeMode::kHaWakeWord ||
        !satellite_running_.load() ||
        active_fd_.load() < 0 ||
        receiving_tts_.load() ||
        waiting_for_playback_done_.load()) {
        return;
    }

    ESP_LOGW(TAG, "Scheduled restart -> starting fresh HA wake-word pipeline");
    StartPipelineLocked(true);
}

bool WyomingProtocol::ReadExact(int fd, uint8_t* buf, size_t len, int timeout_ms) {
    size_t got = 0;
    int64_t deadline = esp_timer_get_time() + static_cast<int64_t>(timeout_ms) * 1000LL;
    while (got < len) {
        int64_t rem_us = deadline - esp_timer_get_time();
        if (rem_us <= 0) {
            return false;
        }
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        struct timeval tv;
        tv.tv_sec = static_cast<long>(rem_us / 1000000LL);
        tv.tv_usec = static_cast<long>(rem_us % 1000000LL);
        int sel = select(fd + 1, &rfds, nullptr, nullptr, &tv);
        if (sel <= 0) {
            if (sel < 0 && errno == EINTR) {
                continue;
            }
            return false;
        }
        ssize_t n = recv(fd, buf + got, len - got, 0);
        if (n <= 0) {
            return false;
        }
        got += static_cast<size_t>(n);
    }
    return true;
}

bool WyomingProtocol::ReadLine(int fd, std::string& line, size_t max_len, int timeout_ms) {
    line.clear();
    int64_t deadline = esp_timer_get_time() + static_cast<int64_t>(timeout_ms) * 1000LL;
    while (line.size() < max_len) {
        char c = 0;
        ssize_t n = recv(fd, &c, 1, MSG_DONTWAIT);
        if (n == 1) {
            if (c == '\n') {
                return true;
            }
            if (c != '\r') {
                line.push_back(c);
            }
            continue;
        }
        if (n == 0) {
            return false;
        }
        if (errno != EWOULDBLOCK && errno != EAGAIN && errno != EINTR) {
            return false;
        }
        int64_t rem_us = deadline - esp_timer_get_time();
        if (rem_us <= 0) {
            return false;
        }
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(fd, &rfds);
        struct timeval tv;
        tv.tv_sec = static_cast<long>(rem_us / 1000000LL);
        tv.tv_usec = static_cast<long>(rem_us % 1000000LL);
        int sel = select(fd + 1, &rfds, nullptr, nullptr, &tv);
        if (sel <= 0) {
            if (sel < 0 && errno == EINTR) {
                continue;
            }
            return false;
        }
    }
    return false;
}

bool WyomingProtocol::SendAll(int fd, const uint8_t* data, size_t len) {
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, data + sent, len - sent, 0);
        if (n < 0) {
            if (errno == EINTR) {
                continue;
            }
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                vTaskDelay(pdMS_TO_TICKS(5));
                continue;
            }
            return false;
        }
        if (n == 0) {
            return false;
        }
        sent += static_cast<size_t>(n);
    }
    return true;
}

bool WyomingProtocol::SendEvent(int fd, const std::string& type, const cJSON* data,
                                const uint8_t* payload, size_t payload_len) {
    if (fd < 0) {
        return false;
    }

    char* data_str = nullptr;
    size_t data_len = 0;
    if (data != nullptr) {
        data_str = cJSON_PrintUnformatted(data);
        if (data_str) {
            data_len = std::strlen(data_str);
        }
    }

    cJSON* header = cJSON_CreateObject();
    cJSON_AddStringToObject(header, "type", type.c_str());
    cJSON_AddStringToObject(header, "version", kWyomingVersion);
    if (data_len > 0) {
        cJSON_AddNumberToObject(header, "data_length", static_cast<double>(data_len));
    }
    if (payload != nullptr && payload_len > 0) {
        cJSON_AddNumberToObject(header, "payload_length", static_cast<double>(payload_len));
    }

    char* header_str = cJSON_PrintUnformatted(header);
    cJSON_Delete(header);

    if (!header_str) {
        if (data_str) cJSON_free(data_str);
        return false;
    }

    std::string framed;
    framed.reserve(std::strlen(header_str) + 1 + data_len);
    framed.append(header_str);
    framed.push_back('\n');
    if (data_str && data_len > 0) {
        framed.append(data_str, data_len);
    }

    cJSON_free(header_str);
    if (data_str) {
        cJSON_free(data_str);
    }

    std::lock_guard<std::mutex> lock(send_mutex_);
    bool ok = SendAll(fd, reinterpret_cast<const uint8_t*>(framed.data()), framed.size());
    if (ok && payload != nullptr && payload_len > 0) {
        ok = SendAll(fd, payload, payload_len);
    }
    return ok;
}

bool WyomingProtocol::HandleClientReadable(ClientSlot& slot) {
    std::string header_line;
    if (!ReadLine(slot.fd, header_line, kMaxHeaderLineLen, kIoTimeoutMs)) {
        return false;
    }
    if (header_line.empty()) {
        return true;
    }

    cJSON* header = cJSON_Parse(header_line.c_str());
    if (!header) {
        ESP_LOGW(TAG, "Invalid JSON header from %s", slot.peer_ip.c_str());
        return false;
    }

    cJSON* type_item = cJSON_GetObjectItem(header, "type");
    if (!cJSON_IsString(type_item) || !type_item->valuestring) {
        cJSON_Delete(header);
        return false;
    }
    std::string event_type = type_item->valuestring;

    size_t data_length = 0;
    cJSON* data_len_item = cJSON_GetObjectItem(header, "data_length");
    if (cJSON_IsNumber(data_len_item) && data_len_item->valueint > 0) {
        data_length = static_cast<size_t>(data_len_item->valueint);
    }

    size_t payload_length = 0;
    cJSON* payload_len_item = cJSON_GetObjectItem(header, "payload_length");
    if (cJSON_IsNumber(payload_len_item) && payload_len_item->valueint > 0) {
        payload_length = static_cast<size_t>(payload_len_item->valueint);
    }

    cJSON* extra_data = nullptr;
    if (data_length > 0) {
        if (data_length > kMaxDataLen) {
            ESP_LOGE(TAG, "Wyoming data_length too large: %u", static_cast<unsigned>(data_length));
            cJSON_Delete(header);
            return false;
        }
        std::string data_buf(data_length, '\0');
        if (!ReadExact(slot.fd, reinterpret_cast<uint8_t*>(data_buf.data()), data_length, kIoTimeoutMs)) {
            cJSON_Delete(header);
            return false;
        }
        extra_data = cJSON_Parse(data_buf.c_str());
    }

    std::vector<uint8_t> payload;
    if (payload_length > 0) {
        if (payload_length > kMaxPayloadLen) {
            ESP_LOGE(TAG, "Wyoming payload_length too large: %u", static_cast<unsigned>(payload_length));
            if (extra_data) cJSON_Delete(extra_data);
            cJSON_Delete(header);
            return false;
        }
        payload.resize(payload_length);
        if (!ReadExact(slot.fd, payload.data(), payload_length, kIoTimeoutMs)) {
            if (extra_data) cJSON_Delete(extra_data);
            cJSON_Delete(header);
            return false;
        }
    }

    // Prefer separate data_length JSON if present, else inline "data" object
    const cJSON* data_obj = extra_data ? extra_data : cJSON_GetObjectItem(header, "data");
    bool ok = HandleEvent(slot, event_type, data_obj,
                          payload.empty() ? nullptr : payload.data(), payload.size());

    if (extra_data) {
        cJSON_Delete(extra_data);
    }
    cJSON_Delete(header);
    return ok;
}

void WyomingProtocol::SendInfo(int fd) {
    std::string sat_name;
    std::string sat_area;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        sat_name = name_;
        sat_area = area_;
    }
    auto* app_desc = esp_app_get_description();
    const char* fw_ver = (app_desc && app_desc->version[0]) ? app_desc->version : "1.0.0";

    cJSON* data = cJSON_CreateObject();
    cJSON_AddItemToObject(data, "asr", cJSON_CreateArray());
    cJSON_AddItemToObject(data, "tts", cJSON_CreateArray());
    cJSON_AddItemToObject(data, "handle", cJSON_CreateArray());
    cJSON_AddItemToObject(data, "intent", cJSON_CreateArray());

    // Wake word detection is handled by Home Assistant (microWakeWord / openWakeWord)
    cJSON_AddItemToObject(data, "wake", cJSON_CreateArray());

    // Microphone info
    cJSON* mic_arr = cJSON_CreateArray();
    {
        cJSON* mic = cJSON_CreateObject();
        cJSON_AddStringToObject(mic, "name", "i2s-mic");
        cJSON* attr = cJSON_CreateObject();
        cJSON_AddStringToObject(attr, "name", "RIG-Hover");
        cJSON_AddStringToObject(attr, "url", "https://github.com/LuwuDynamics/rig_omni");
        cJSON_AddItemToObject(mic, "attribution", attr);
        cJSON_AddBoolToObject(mic, "installed", true);
        cJSON_AddStringToObject(mic, "description", "16kHz 16-bit mono I2S microphone");
        cJSON_AddStringToObject(mic, "version", fw_ver);
        cJSON* fmt = cJSON_CreateObject();
        cJSON_AddNumberToObject(fmt, "rate", 16000);
        cJSON_AddNumberToObject(fmt, "width", 2);
        cJSON_AddNumberToObject(fmt, "channels", 1);
        cJSON_AddItemToObject(mic, "mic_format", fmt);
        cJSON_AddItemToArray(mic_arr, mic);
    }
    cJSON_AddItemToObject(data, "mic", mic_arr);

    // Speaker info
    cJSON* snd_arr = cJSON_CreateArray();
    {
        cJSON* snd = cJSON_CreateObject();
        cJSON_AddStringToObject(snd, "name", "i2s-speaker");
        cJSON* attr = cJSON_CreateObject();
        cJSON_AddStringToObject(attr, "name", "RIG-Hover");
        cJSON_AddStringToObject(attr, "url", "https://github.com/LuwuDynamics/rig_omni");
        cJSON_AddItemToObject(snd, "attribution", attr);
        cJSON_AddBoolToObject(snd, "installed", true);
        cJSON_AddStringToObject(snd, "description", "I2S speaker with hardware resampling");
        cJSON_AddStringToObject(snd, "version", fw_ver);
        cJSON* fmt = cJSON_CreateObject();
        cJSON_AddNumberToObject(fmt, "rate", 16000);
        cJSON_AddNumberToObject(fmt, "width", 2);
        cJSON_AddNumberToObject(fmt, "channels", 1);
        cJSON_AddItemToObject(snd, "snd_format", fmt);
        cJSON_AddItemToArray(snd_arr, snd);
    }
    cJSON_AddItemToObject(data, "snd", snd_arr);

    // Satellite info (required by Home Assistant WyomingService)
    cJSON* sat = cJSON_CreateObject();
    cJSON_AddStringToObject(sat, "name", sat_name.c_str());
    cJSON* sat_attr = cJSON_CreateObject();
    cJSON_AddStringToObject(sat_attr, "name", "RIG-Omni");
    cJSON_AddStringToObject(sat_attr, "url", "https://github.com/LuwuDynamics/rig_omni");
    cJSON_AddItemToObject(sat, "attribution", sat_attr);
    cJSON_AddBoolToObject(sat, "installed", true);
    cJSON_AddStringToObject(sat, "description", "RIG Hover Balancing Robot Voice Satellite");
    cJSON_AddStringToObject(sat, "version", fw_ver);
    if (!sat_area.empty()) {
        cJSON_AddStringToObject(sat, "area", sat_area.c_str());
    }
    cJSON_AddBoolToObject(sat, "has_vad", false);
    cJSON_AddItemToObject(sat, "active_wake_words", cJSON_CreateArray());
    cJSON_AddNumberToObject(sat, "max_active_wake_words", 0);
    cJSON_AddBoolToObject(sat, "supports_trigger", false);
    cJSON_AddItemToObject(data, "satellite", sat);

    SendEvent(fd, "info", data);
    cJSON_Delete(data);
}

void WyomingProtocol::SendPong(int fd, const char* text) {
    cJSON* data = cJSON_CreateObject();
    if (text != nullptr) {
        cJSON_AddStringToObject(data, "text", text);
    } else {
        cJSON_AddNullToObject(data, "text");
    }
    SendEvent(fd, "pong", data);
    cJSON_Delete(data);
    pings_replied_.fetch_add(1);
}

void WyomingProtocol::SendPlayed(int fd) {
    SendEvent(fd, "played", nullptr);
}

bool WyomingProtocol::HandleEvent(ClientSlot& slot, const std::string& type, const cJSON* data,
                                  const uint8_t* payload, size_t payload_len) {
    if (type == "ping") {
        const char* text = nullptr;
        if (data) {
            cJSON* t = cJSON_GetObjectItem(data, "text");
            if (cJSON_IsString(t)) {
                text = t->valuestring;
            }
        }
        SendPong(slot.fd, text);
        return true;
    }

    if (type == "describe") {
        ESP_LOGI(TAG, "Received describe from %s -> sending info", slot.peer_ip.c_str());
        SendInfo(slot.fd);
        return true;
    }

    if (type == "run-satellite") {
        ESP_LOGW(TAG, "Home Assistant satellite session active (%s)", slot.peer_ip.c_str());
        slot.is_satellite = true;
        active_fd_.store(slot.fd);
        satellite_running_.store(true);
        pipeline_active_.store(false);
        pending_pipeline_restart_us_.store(0);
        {
            std::lock_guard<std::mutex> lock(status_mutex_);
            peer_ip_ = slot.peer_ip;
            state_str_ = "Ready";
            last_error_.clear();
        }
        if (on_connected_) {
            on_connected_();
        }
        if (wake_mode_.load() == WakeMode::kHaWakeWord) {
            Application::GetInstance().Schedule([]() {
                auto& app = Application::GetInstance();
                app.GetAudioService().EnableWakeWordDetection(false);
                if (app.GetDeviceState() == kDeviceStateIdle) {
                    app.ToggleChatState();
                } else if (app.GetDeviceState() == kDeviceStateListening) {
                    auto* wy = WyomingProtocol::GetActiveInstance();
                    if (wy) {
                        wy->SendStartListening(kListeningModeAutoStop);
                    }
                }
            });
        } else if (wake_mode_.load() == WakeMode::kLocalWakeWord) {
            SetStateString("Wake Listening (Local)");
            Application::GetInstance().Schedule([]() {
                auto& app = Application::GetInstance();
                if (app.GetDeviceState() == kDeviceStateIdle) {
                    app.GetAudioService().EnableWakeWordDetection(true);
                }
            });
        }
        return true;
    }

    if (type == "pause-satellite") {
        ESP_LOGW(TAG, "Home Assistant paused satellite");
        satellite_running_.store(false);
        ResetSmartListenState();
        pipeline_active_.store(false);
        pending_pipeline_restart_us_.store(0);
        streaming_mic_.store(false);
        SetStateString("Paused by HA");
        Application::GetInstance().Schedule([]() {
            auto& app = Application::GetInstance();
            app.GetAudioService().EnableWakeWordDetection(false);
            if (app.GetDeviceState() == kDeviceStateListening) {
                app.SetDeviceState(kDeviceStateIdle);
            }
        });
        return true;
    }

    if (type == "detect") {
        ESP_LOGW(TAG, "HA armed wake-word detection (detect)");
        SetStateString("Wake Listening (HA)");
        Application::GetInstance().Schedule([]() {
            auto& app = Application::GetInstance();
            if (app.GetDeviceState() == kDeviceStateListening) {
                auto display = Board::GetInstance().GetDisplay();
                if (display) {
                    display->SetEmotion("neutral");
                }
            }
        });
        return true;
    }

    if (type == "detection") {
        ESP_LOGW(TAG, "HA wake-word detected!");
        SetStateString("Wake Word Detected");
        Application::GetInstance().Schedule([]() {
            auto display = Board::GetInstance().GetDisplay();
            if (display) {
                display->SetEmotion("listen");
            }
            Application::GetInstance().PlaySound(Lang::Sounds::OGG_HI());
        });
        return true;
    }

    if (type == "transcribe") {
        SetStateString("Listening (STT)");
        return true;
    }

    if (type == "voice-started") {
        SetStateString("Hearing Speech");
        return true;
    }

    if (type == "voice-stopped") {
        SetStateString("Thinking");
        if (wake_mode_.load() != WakeMode::kHaWakeWord) {
            ResetSmartListenState();
        }
        if (wake_mode_.load() != WakeMode::kHaWakeWord && streaming_mic_.exchange(false)) {
            cJSON* stop_data = cJSON_CreateObject();
            cJSON_AddNumberToObject(stop_data, "timestamp", mic_timestamp_ms_);
            SendEvent(slot.fd, "audio-stop", stop_data);
            cJSON_Delete(stop_data);
            Application::GetInstance().Schedule([]() {
                auto& app = Application::GetInstance();
                app.GetAudioService().EnableVoiceProcessing(false);
                auto display = Board::GetInstance().GetDisplay();
                if (display) {
                    display->SetEmotion("thinking");
                }
            });
        }
        return true;
    }

    if (type == "transcript") {
        std::string text;
        if (data) {
            cJSON* t = cJSON_GetObjectItem(data, "text");
            if (cJSON_IsString(t) && t->valuestring) {
                text = t->valuestring;
            }
        }
        ESP_LOGW(TAG, "STT Transcript: %s", text.c_str());
        {
            std::lock_guard<std::mutex> lock(status_mutex_);
            last_transcript_ = text;
            state_str_ = "Thinking";
        }
        if (wake_mode_.load() != WakeMode::kHaWakeWord) {
            ResetSmartListenState();
            streaming_mic_.store(false);
        }
        cJSON* msg = cJSON_CreateObject();
        cJSON_AddStringToObject(msg, "type", "stt");
        cJSON_AddStringToObject(msg, "text", text.c_str());
        if (on_incoming_json_) {
            on_incoming_json_(msg);
        }
        cJSON_Delete(msg);
        return true;
    }

    if (type == "synthesize") {
        std::string text;
        if (data) {
            cJSON* t = cJSON_GetObjectItem(data, "text");
            if (cJSON_IsString(t) && t->valuestring) {
                text = t->valuestring;
            }
        }
        ESP_LOGW(TAG, "TTS Response: %s", text.c_str());
        {
            std::lock_guard<std::mutex> lock(status_mutex_);
            last_response_ = text;
            state_str_ = "Speaking";
        }
        cJSON* msg = cJSON_CreateObject();
        cJSON_AddStringToObject(msg, "type", "tts");
        cJSON_AddStringToObject(msg, "state", "sentence_start");
        cJSON_AddStringToObject(msg, "text", text.c_str());
        if (on_incoming_json_) {
            on_incoming_json_(msg);
        }
        cJSON_Delete(msg);
        return true;
    }

    if (type == "audio-start") {
        tts_sample_rate_ = 22050;
        tts_sample_width_ = 2;
        tts_channels_ = 1;
        if (data) {
            cJSON* r = cJSON_GetObjectItem(data, "rate");
            cJSON* w = cJSON_GetObjectItem(data, "width");
            cJSON* c = cJSON_GetObjectItem(data, "channels");
            if (cJSON_IsNumber(r) && r->valueint > 0) tts_sample_rate_ = r->valueint;
            if (cJSON_IsNumber(w) && w->valueint > 0) tts_sample_width_ = w->valueint;
            if (cJSON_IsNumber(c) && c->valueint > 0) tts_channels_ = c->valueint;
        }
        ESP_LOGI(TAG, "TTS audio-start: %d Hz, width=%d, ch=%d",
                 tts_sample_rate_, tts_sample_width_, tts_channels_);
        ResetSmartListenState();
        streaming_mic_.store(false);
        pending_pipeline_restart_us_.store(0);
        receiving_tts_.store(true);
        waiting_for_playback_done_.store(false);
        SetStateString("Speaking");

        // Reset playback queue before any audio-chunk arrives, then transition
        // immediately so incoming audio-chunk packets right behind audio-start
        // are accepted by Application's OnIncomingAudio callback.
        Application::GetInstance().GetAudioService().ResetDecoder();
        Application::GetInstance().SetDeviceState(kDeviceStateSpeaking);
        EmitSyntheticJson("{\"type\":\"tts\",\"state\":\"start\"}");
        return true;
    }

    if (type == "audio-chunk") {
        if (payload && payload_len > 0 && on_incoming_audio_) {
            int rate = tts_sample_rate_;
            int width = tts_sample_width_;
            int channels = tts_channels_;
            if (data) {
                cJSON* r = cJSON_GetObjectItem(data, "rate");
                cJSON* w = cJSON_GetObjectItem(data, "width");
                cJSON* c = cJSON_GetObjectItem(data, "channels");
                if (cJSON_IsNumber(r) && r->valueint > 0) rate = r->valueint;
                if (cJSON_IsNumber(w) && w->valueint > 0) width = w->valueint;
                if (cJSON_IsNumber(c) && c->valueint > 0) channels = c->valueint;
            }
            auto pkt = std::make_unique<AudioStreamPacket>();
            pkt->is_pcm = true;
            pkt->sample_rate = rate;
            pkt->sample_width = width;
            pkt->channels = channels;
            pkt->payload.assign(payload, payload + payload_len);
            rx_audio_chunks_.fetch_add(1);
            on_incoming_audio_(std::move(pkt));
        }
        return true;
    }

    if (type == "audio-stop") {
        ESP_LOGI(TAG, "TTS audio-stop received");
        receiving_tts_.store(false);
        tts_stop_time_us_ = esp_timer_get_time();
        waiting_for_playback_done_.store(true);
        return true;
    }

    if (type == "error") {
        std::string err_text = "Pipeline error";
        std::string err_code;
        if (data) {
            cJSON* t = cJSON_GetObjectItem(data, "text");
            cJSON* c = cJSON_GetObjectItem(data, "code");
            if (cJSON_IsString(t) && t->valuestring) err_text = t->valuestring;
            if (cJSON_IsString(c) && c->valuestring) err_code = c->valuestring;
        }
        ESP_LOGW(TAG, "Wyoming error [%s]: %s", err_code.c_str(), err_text.c_str());
        const bool ha_wake = (wake_mode_.load() == WakeMode::kHaWakeWord && satellite_running_.load());
        const bool local_wake = (wake_mode_.load() == WakeMode::kLocalWakeWord && satellite_running_.load());
        {
            std::lock_guard<std::mutex> lock(status_mutex_);
            last_error_ = err_code.empty() ? err_text : (err_code + ": " + err_text);
            state_str_ = ha_wake ? "Restarting HA Wake"
                                 : (local_wake ? "Wake Listening (Local)" : "Ready");
        }
        receiving_tts_.store(false);
        waiting_for_playback_done_.store(false);
        ResetSmartListenState();
        pipeline_active_.store(false);
        streaming_mic_.store(false);
        if (ha_wake) {
            // HA sets _pipeline_error=True on any error (e.g. stt-no-text-recognized) and
            // will NOT auto-restart. Schedule a fresh run-pipeline after 1.5s backoff.
            pending_pipeline_restart_us_.store(esp_timer_get_time() + 1500000LL);
            Application::GetInstance().Schedule([err_text]() {
                auto& app = Application::GetInstance();
                if (app.GetDeviceState() != kDeviceStateListening) {
                    app.SetDeviceState(kDeviceStateListening);
                }
                auto display = Board::GetInstance().GetDisplay();
                if (display) {
                    display->ShowNotification(err_text.c_str(), 3000);
                }
            });
        } else {
            pending_pipeline_restart_us_.store(0);
            Application::GetInstance().Schedule([err_text]() {
                auto& app = Application::GetInstance();
                app.SetDeviceState(kDeviceStateIdle);
                auto display = Board::GetInstance().GetDisplay();
                if (display) {
                    display->ShowNotification(err_text.c_str(), 3000);
                }
            });
        }
        return true;
    }

    if (type == "timer-finished") {
        ESP_LOGW(TAG, "Home Assistant timer finished!");
        Application::GetInstance().Schedule([]() {
            Application::GetInstance().Alert("Timer", "Timer finished!", "happy", Lang::Sounds::OGG_POPUP());
        });
        return true;
    }

    if (type == "timer-started" || type == "timer-updated" || type == "timer-cancelled") {
        ESP_LOGI(TAG, "Received timer event: %s", type.c_str());
        return true;
    }

    ESP_LOGD(TAG, "Unhandled Wyoming event: %s", type.c_str());
    return true;
}
