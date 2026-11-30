#ifndef _WYOMING_PROTOCOL_H_
#define _WYOMING_PROTOCOL_H_

#include "protocol.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <atomic>
#include <cstdint>
#include <deque>
#include <mutex>
#include <string>
#include <vector>

// Home Assistant Assist Satellite speaking the Wyoming TCP JSONL+PCM protocol.
// Advertises _wyoming._tcp via mDNS so Home Assistant discovers it automatically.
class WyomingProtocol : public Protocol {
public:
    enum class WakeMode : int {
        kManualTrigger = 0,  // Button/web trigger only (starts pipeline at ASR)
        kHaWakeWord = 1,     // Continuous mic streaming to HA microWakeWord/openWakeWord (starts pipeline at WAKE)
        kLocalWakeWord = 2,  // On-device microWakeWord detection (starts pipeline at ASR on local trigger)
    };

    struct SmartListenConfig {
        bool enabled = true;           // Chime guard + patient pre-speech wait + adaptive pause endpointing
        int wait_timeout_ms = 8000;    // Max wait after wake chime for speech to begin (3000-15000 ms)
        int silence_timeout_ms = 1800; // Base end-of-speech pause (600-4000 ms; auto-extends on hesitation)
        int max_listen_ms = 25000;     // Hard cap on active utterance duration (10000-45000 ms)
    };

    struct StatusSnapshot {
        bool running = false;
        bool ha_connected = false;
        bool satellite_running = false;
        bool streaming_mic = false;
        bool receiving_tts = false;
        int port = 10700;
#if CONFIG_USE_MICRO_WAKE_WORD
        WakeMode wake_mode = WakeMode::kLocalWakeWord;
#else
        WakeMode wake_mode = WakeMode::kHaWakeWord;
#endif
        SmartListenConfig smart_listen;
        float noise_floor_rms = 0.0f;
        int adaptive_silence_ms = 0;
        std::string name;
        std::string area;
        std::string hostname;
        std::string peer_ip;
        std::string state;
        std::string last_transcript;
        std::string last_response;
        std::string last_error;
        uint32_t pings_replied = 0;
        uint32_t rx_audio_chunks = 0;
        uint32_t tx_audio_chunks = 0;
    };

    WyomingProtocol();
    ~WyomingProtocol() override;

    static WyomingProtocol* GetActiveInstance();

    // Protocol overrides
    bool Start() override;
    bool OpenAudioChannel() override;
    void CloseAudioChannel(bool send_goodbye = true) override;
    bool IsAudioChannelOpened() const override;
    bool SendAudio(std::unique_ptr<AudioStreamPacket> packet) override;
    bool UsesRawPcm() const override { return true; }
    void SendStartListening(ListeningMode mode) override;
    void SendStopListening() override;
    void SendAbortSpeaking(AbortReason reason) override;

    // Runtime status & configuration (thread-safe, for Web UI / ESP-NOW)
    StatusSnapshot GetStatusSnapshot() const;
    WakeMode GetWakeMode() const { return wake_mode_.load(); }
    bool IsHaConnected() const { return active_fd_.load() >= 0; }
    bool IsSatelliteRunning() const { return satellite_running_.load(); }
    bool UpdateConfig(const std::string& name, const std::string& area, int port, WakeMode wake_mode);
    SmartListenConfig GetSmartListenConfig() const;
    bool UpdateSmartListenConfig(const SmartListenConfig& cfg);
    void TriggerListen();
    void NotifyLocalWakeWord(const std::string& wake_word);

private:
    struct ClientSlot {
        int fd = -1;
        std::string peer_ip;
        bool is_satellite = false;
    };

    static constexpr int kMaxClients = 2;

    void LoadConfigFromNvs();
    void SaveConfigToNvs();
    void StartMdns();
    void StopMdns();
    void ServerTask();
    void CloseSlot(ClientSlot& slot);
    bool HandleClientReadable(ClientSlot& slot);
    bool HandleEvent(ClientSlot& slot, const std::string& type, const cJSON* data,
                     const uint8_t* payload, size_t payload_len);

    // Wire protocol I/O (exact OHF-Voice/wyoming framing)
    bool ReadExact(int fd, uint8_t* buf, size_t len, int timeout_ms);
    bool ReadLine(int fd, std::string& line, size_t max_len, int timeout_ms);
    bool SendEvent(int fd, const std::string& type, const cJSON* data = nullptr,
                   const uint8_t* payload = nullptr, size_t payload_len = 0);
    bool SendAll(int fd, const uint8_t* data, size_t len);

    enum class SmartListenState : uint8_t {
        kIdle = 0,
        kWaitChime = 1,       // Waiting for wake chime playback + acoustic decay tail
        kWaitSpeech = 2,      // Patiently waiting up to wait_timeout_ms for speech onset
        kCapturingSpeech = 3, // Streaming to HA with mid-sentence pause compaction & adaptive endpointing
    };

    // Event builders/senders
    void SendInfo(int fd);
    void SendPong(int fd, const char* text);
    void SendPlayed(int fd);
    void StartPipelineLocked(bool ha_wake_mode);
    bool SendRawPcmChunk(int fd, const uint8_t* payload, size_t payload_len,
                         int rate, int width, int channels);
    void CheckTtsPlaybackComplete();
    void CheckPendingPipelineRestart();

    // Smart listening & adaptive endpointing helpers
    void ResetSmartListenState();
    void ResetSmartListenStateLocked();
    bool HandleSmartAudioFrame(std::unique_ptr<AudioStreamPacket> packet);
    void FinishSmartCaptureLocked(int fd, const char* reason);
    int ComputeAdaptiveSilenceMsLocked(const SmartListenConfig& cfg) const;
    void CheckSmartListenTimeout();

    // Helpers
    void EmitSyntheticJson(const char* json_str);
    bool SendText(const std::string& text) override;
    void SetStateString(const std::string& st);

    // Config (protected by config_mutex_)
    mutable std::mutex config_mutex_;
    std::string name_;
    std::string area_;
    std::string hostname_;
    int port_ = 10700;
    SmartListenConfig smart_cfg_;
#if CONFIG_USE_MICRO_WAKE_WORD
    std::atomic<WakeMode> wake_mode_{WakeMode::kLocalWakeWord};
#else
    std::atomic<WakeMode> wake_mode_{WakeMode::kHaWakeWord};
#endif

    // Smart listening state (protected by smart_mutex_; lock ordering: smart_mutex_ -> leaf locks)
    std::mutex smart_mutex_;
    std::atomic<bool> smart_listen_active_{false};
    SmartListenState smart_state_ = SmartListenState::kIdle;
    std::string pending_wake_word_;
    int64_t chime_wait_start_us_ = 0;
    int64_t chime_empty_since_us_ = 0;
    bool chime_saw_playback_ = false;
    int64_t wait_speech_start_us_ = 0;
    int64_t capture_start_us_ = 0;
    int onset_speech_frames_ = 0;
    int active_speech_ms_ = 0;
    int silence_run_ms_ = 0;
    int sent_pause_ms_ = 0;
    int pause_count_ = 0;
    float noise_floor_rms_ = 120.0f;
    int noise_floor_frames_ = 0;
    std::deque<std::unique_ptr<AudioStreamPacket>> preroll_frames_;
    std::unique_ptr<AudioStreamPacket> pause_resume_frame_;
    std::atomic<float> last_noise_floor_rms_{0.0f};
    std::atomic<int> last_adaptive_silence_ms_{0};

    // Runtime status (protected by status_mutex_)
    mutable std::mutex status_mutex_;
    std::string peer_ip_;
    std::string state_str_ = "Waiting for HA";
    std::string last_transcript_;
    std::string last_response_;
    std::string last_error_;

    // Networking state
    std::mutex send_mutex_;
    int listen_fd_ = -1;
    std::atomic<int> active_fd_{-1};
    std::atomic<bool> stop_requested_{false};
    std::atomic<bool> restart_requested_{false};
    std::atomic<bool> running_{false};
    std::atomic<bool> satellite_running_{false};
    std::atomic<bool> pipeline_active_{false};
    std::atomic<bool> streaming_mic_{false};
    std::atomic<bool> receiving_tts_{false};
    std::atomic<bool> waiting_for_playback_done_{false};
    int64_t tts_stop_time_us_ = 0;
    std::atomic<int64_t> pending_pipeline_restart_us_{0};

    // Audio format tracking
    int tts_sample_rate_ = 22050;
    int tts_sample_width_ = 2;
    int tts_channels_ = 1;
    uint32_t mic_timestamp_ms_ = 0;

    // Telemetry counters
    std::atomic<uint32_t> pings_replied_{0};
    std::atomic<uint32_t> rx_audio_chunks_{0};
    std::atomic<uint32_t> tx_audio_chunks_{0};

    bool mdns_started_ = false;
    TaskHandle_t server_task_handle_ = nullptr;
    StackType_t* server_task_stack_ = nullptr;
    StaticTask_t* server_task_tcb_ = nullptr;
};

#endif // _WYOMING_PROTOCOL_H_
