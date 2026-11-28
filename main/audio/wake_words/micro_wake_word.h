#ifndef MICRO_WAKE_WORD_H
#define MICRO_WAKE_WORD_H

#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <freertos/event_groups.h>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <functional>
#include <mutex>
#include <string>
#include <vector>

#include "audio_codec.h"

class MicroWakeWord {
public:
    struct StatusSnapshot {
        bool initialized = false;
        bool running = false;
        std::string wake_word;
        float probability_cutoff = 0.85f;
        int sliding_window_size = 5;
        float last_probability = 0.0f;
        float peak_probability = 0.0f;
        uint32_t detection_count = 0;
        uint32_t last_inference_us = 0;
        size_t arena_used_bytes = 0;
        size_t arena_total_bytes = 0;
    };

    MicroWakeWord();
    ~MicroWakeWord();

    bool Initialize(AudioCodec* codec);
    void Start();
    void Stop();
    void Reset();
    void Feed(const std::vector<int16_t>& data);

    bool IsInitialized() const { return initialized_.load(); }
    bool IsRunning() const { return running_.load(); }

    void OnWakeWordDetected(std::function<void(const std::string& wake_word)> callback);

    // Runtime configuration (thread-safe, persisted to NVS)
    void SetConfig(float probability_cutoff, int sliding_window_size, bool save_nvs = true);
    StatusSnapshot GetStatusSnapshot() const;
    std::string GetWakeWordName() const;

private:
    struct Impl;
    Impl* impl_ = nullptr;

    void LoadConfigFromNvs();
    void SaveConfigToNvs();
    void DetectionTask();
    bool ProcessPcmChunk(const int16_t* samples, size_t count);
    bool RunInference();
    void ResetInternalState();

    AudioCodec* codec_ = nullptr;
    EventGroupHandle_t event_group_ = nullptr;
    TaskHandle_t task_handle_ = nullptr;
    StackType_t* task_stack_ = nullptr;
    StaticTask_t* task_tcb_ = nullptr;

    std::atomic<bool> initialized_{false};
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_task_{false};
    std::atomic<bool> reset_requested_{false};

    // PCM ring buffer fed by AudioInputTask, consumed by DetectionTask
    mutable std::mutex pcm_mutex_;
    std::vector<int16_t> pcm_ring_;
    size_t pcm_read_pos_ = 0;
    size_t pcm_write_pos_ = 0;
    size_t pcm_count_ = 0;

    // Runtime config & callback
    mutable std::mutex config_mutex_;
    std::string wake_word_name_;
    float probability_cutoff_ = 0.85f;
    int sliding_window_size_ = 5;
    int64_t cooldown_us_ = 1500LL * 1000LL;
    int64_t last_detection_us_ = 0;
    std::function<void(const std::string&)> wake_word_detected_callback_;

    // Feature & probability sliding window (owned by DetectionTask)
    int model_stride_ = 3;
    float input_scale_ = 0.1019608f;
    int input_zero_point_ = -128;
    float output_scale_ = 1.0f / 256.0f;
    int output_zero_point_ = 0;
    int accumulated_slices_ = 0;
    int ignore_windows_ = 0;
    std::vector<int8_t> feature_buffer_;
    std::deque<float> recent_probabilities_;

    // Telemetry
    std::atomic<float> last_probability_{0.0f};
    std::atomic<float> peak_probability_{0.0f};
    std::atomic<int64_t> peak_timestamp_us_{0};
    std::atomic<uint32_t> detection_count_{0};
    std::atomic<uint32_t> last_inference_us_{0};
    std::atomic<size_t> arena_used_bytes_{0};
    std::atomic<size_t> arena_total_bytes_{0};
};

#endif  // MICRO_WAKE_WORD_H

