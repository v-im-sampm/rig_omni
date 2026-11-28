#ifndef _WYOMING_PROTOCOL_H_
#define _WYOMING_PROTOCOL_H_

#include "protocol.h"

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <atomic>
#include <cstdint>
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

    // Event builders/senders
    void SendInfo(int fd);
    void SendPong(int fd, const char* text);
    void SendPlayed(int fd);
    void StartPipelineLocked(bool ha_wake_mode);
    void CheckTtsPlaybackComplete();
    void CheckPendingPipelineRestart();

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
#if CONFIG_USE_MICRO_WAKE_WORD
    std::atomic<WakeMode> wake_mode_{WakeMode::kLocalWakeWord};
#else
    std::atomic<WakeMode> wake_mode_{WakeMode::kHaWakeWord};
#endif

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
