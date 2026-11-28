#include "micro_wake_word.h"

#include "settings.h"

#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>

#include <algorithm>
#include <cmath>
#include <cstring>

#if __has_include(<frontend.h>)
#include <frontend.h>
#include <frontend_util.h>
#elif __has_include(<tensorflow/lite/experimental/microfrontend/lib/frontend.h>)
#include <tensorflow/lite/experimental/microfrontend/lib/frontend.h>
#include <tensorflow/lite/experimental/microfrontend/lib/frontend_util.h>
#else
#error "esp-micro-speech-features frontend.h header not found"
#endif

#include <tensorflow/lite/micro/micro_allocator.h>
#include <tensorflow/lite/micro/micro_interpreter.h>
#include <tensorflow/lite/micro/micro_mutable_op_resolver.h>
#include <tensorflow/lite/micro/micro_resource_variable.h>
#if __has_include(<tensorflow/lite/micro/schema/schema_generated.h>)
#include <tensorflow/lite/micro/schema/schema_generated.h>
#else
#include <tensorflow/lite/schema/schema_generated.h>
#endif

#define TAG "MicroWakeWord"

// Embedded TFLite wake word model (main/audio/wake_words/models/hey_kira_jiya.tflite)
extern const uint8_t hey_kira_jiya_tflite_start[] asm("_binary_hey_kira_jiya_tflite_start");
extern const uint8_t hey_kira_jiya_tflite_end[] asm("_binary_hey_kira_jiya_tflite_end");

namespace {

constexpr int kSampleRate = 16000;
constexpr int kFeatureWindowMs = 30;
constexpr int kFeatureStepMs = 10;
constexpr int kFeatureSliceSize = 40;
constexpr size_t kStepSamples = (kSampleRate * kFeatureStepMs) / 1000;  // 160 samples
constexpr size_t kPcmRingCapacity = kSampleRate / 2;                   // 500ms ring buffer
constexpr size_t kVarArenaSize = 8192;
constexpr int kMaxResourceVariables = 20;
constexpr int64_t kPeakHoldUs = 2000LL * 1000LL;  // 2s rolling peak hold for Web UI

constexpr EventBits_t kEventRunning = (1 << 0);
constexpr EventBits_t kEventDataReady = (1 << 1);
constexpr EventBits_t kEventStopTask = (1 << 2);

#ifdef CONFIG_MICRO_WAKE_WORD_NAME
constexpr const char* kDefaultWakeWordName = CONFIG_MICRO_WAKE_WORD_NAME;
#else
constexpr const char* kDefaultWakeWordName = "Hey Kira Jiya";
#endif

#ifdef CONFIG_MICRO_WAKE_WORD_PROBABILITY_CUTOFF
constexpr float kDefaultProbabilityCutoff = CONFIG_MICRO_WAKE_WORD_PROBABILITY_CUTOFF / 100.0f;
#else
constexpr float kDefaultProbabilityCutoff = 0.85f;
#endif

#ifdef CONFIG_MICRO_WAKE_WORD_SLIDING_WINDOW_SIZE
constexpr int kDefaultSlidingWindowSize = CONFIG_MICRO_WAKE_WORD_SLIDING_WINDOW_SIZE;
#else
constexpr int kDefaultSlidingWindowSize = 5;
#endif

#ifdef CONFIG_MICRO_WAKE_WORD_TENSOR_ARENA_SIZE
constexpr size_t kDefaultTensorArenaSize = CONFIG_MICRO_WAKE_WORD_TENSOR_ARENA_SIZE;
#else
constexpr size_t kDefaultTensorArenaSize = 60000;
#endif

}  // namespace

struct MicroWakeWord::Impl {
    FrontendConfig frontend_config = {};
    FrontendState frontend_state = {};
    bool frontend_initialized = false;

    uint8_t* tensor_arena = nullptr;
    uint8_t* var_arena = nullptr;
    size_t tensor_arena_size = kDefaultTensorArenaSize;

    const tflite::Model* model = nullptr;
    tflite::MicroMutableOpResolver<20> op_resolver;
    tflite::MicroAllocator* var_allocator = nullptr;
    tflite::MicroResourceVariables* resource_variables = nullptr;
    tflite::MicroInterpreter* interpreter = nullptr;
    TfLiteTensor* input_tensor = nullptr;
    TfLiteTensor* output_tensor = nullptr;

    ~Impl() {
        delete interpreter;
        interpreter = nullptr;
        if (frontend_initialized) {
            FrontendFreeStateContents(&frontend_state);
            frontend_initialized = false;
        }
        if (tensor_arena != nullptr) {
            heap_caps_free(tensor_arena);
            tensor_arena = nullptr;
        }
        if (var_arena != nullptr) {
            heap_caps_free(var_arena);
            var_arena = nullptr;
        }
    }
};

MicroWakeWord::MicroWakeWord() {
    wake_word_name_ = kDefaultWakeWordName;
    probability_cutoff_ = kDefaultProbabilityCutoff;
    sliding_window_size_ = kDefaultSlidingWindowSize;
    LoadConfigFromNvs();
    event_group_ = xEventGroupCreate();
    pcm_ring_.resize(kPcmRingCapacity, 0);
}

MicroWakeWord::~MicroWakeWord() {
    Stop();
    stop_task_.store(true);
    if (event_group_ != nullptr) {
        xEventGroupSetBits(event_group_, kEventStopTask | kEventDataReady);
    }
    for (int i = 0; i < 40 && task_handle_ != nullptr; ++i) {
        vTaskDelay(pdMS_TO_TICKS(10));
    }
    delete impl_;
    impl_ = nullptr;
    if (task_stack_ != nullptr) {
        heap_caps_free(task_stack_);
        task_stack_ = nullptr;
    }
    if (task_tcb_ != nullptr) {
        heap_caps_free(task_tcb_);
        task_tcb_ = nullptr;
    }
    if (event_group_ != nullptr) {
        vEventGroupDelete(event_group_);
        event_group_ = nullptr;
    }
}

void MicroWakeWord::LoadConfigFromNvs() {
    std::lock_guard<std::mutex> lock(config_mutex_);
    Settings settings("wake_word", false);
    int cutoff_pct = settings.GetInt("cutoff_pct", static_cast<int>(std::lround(kDefaultProbabilityCutoff * 100.0f)));
    int window = settings.GetInt("window", kDefaultSlidingWindowSize);
    cutoff_pct = std::clamp(cutoff_pct, 5, 99);
    window = std::clamp(window, 1, 20);
    probability_cutoff_ = static_cast<float>(cutoff_pct) / 100.0f;
    sliding_window_size_ = window;
}

void MicroWakeWord::SaveConfigToNvs() {
    int cutoff_pct = 85;
    int window = 5;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        cutoff_pct = std::clamp(static_cast<int>(std::lround(probability_cutoff_ * 100.0f)), 5, 99);
        window = std::clamp(sliding_window_size_, 1, 20);
    }
    Settings settings("wake_word", true);
    settings.SetInt("cutoff_pct", cutoff_pct);
    settings.SetInt("window", window);
}

bool MicroWakeWord::Initialize(AudioCodec* codec) {
    if (initialized_.load()) {
        return true;
    }
    codec_ = codec;

    const size_t model_size = static_cast<size_t>(hey_kira_jiya_tflite_end - hey_kira_jiya_tflite_start);
    ESP_LOGW(TAG, "Initializing microWakeWord '%s' (model %u bytes, arena %u bytes)",
             wake_word_name_.c_str(),
             static_cast<unsigned>(model_size),
             static_cast<unsigned>(kDefaultTensorArenaSize));

    impl_ = new Impl();

    // 1. Configure microfrontend to match microWakeWord v2 training pipeline (pymicro-features)
    FrontendFillConfigWithDefaults(&impl_->frontend_config);
    impl_->frontend_config.window.size_ms = kFeatureWindowMs;
    impl_->frontend_config.window.step_size_ms = kFeatureStepMs;
    impl_->frontend_config.filterbank.num_channels = kFeatureSliceSize;
    impl_->frontend_config.filterbank.lower_band_limit = 125.0f;
    impl_->frontend_config.filterbank.upper_band_limit = 7500.0f;
    impl_->frontend_config.noise_reduction.smoothing_bits = 10;
    impl_->frontend_config.noise_reduction.even_smoothing = 0.025f;
    impl_->frontend_config.noise_reduction.odd_smoothing = 0.06f;
    impl_->frontend_config.noise_reduction.min_signal_remaining = 0.05f;
    impl_->frontend_config.pcan_gain_control.enable_pcan = 1;
    impl_->frontend_config.pcan_gain_control.strength = 0.95f;
    impl_->frontend_config.pcan_gain_control.offset = 80.0f;
    impl_->frontend_config.pcan_gain_control.gain_bits = 21;
    impl_->frontend_config.log_scale.enable_log = 1;
    impl_->frontend_config.log_scale.scale_shift = 6;

    if (!FrontendPopulateState(&impl_->frontend_config, &impl_->frontend_state, kSampleRate)) {
        ESP_LOGE(TAG, "FrontendPopulateState failed");
        delete impl_;
        impl_ = nullptr;
        return false;
    }
    impl_->frontend_initialized = true;

    // 2. Load TFLite FlatBuffer directly from flash (XIP, zero RAM copy)
    impl_->model = tflite::GetModel(hey_kira_jiya_tflite_start);
    if (impl_->model == nullptr || impl_->model->version() != TFLITE_SCHEMA_VERSION) {
        ESP_LOGE(TAG, "Invalid TFLite model or schema version mismatch (got %lu, expected %d)",
                 impl_->model ? static_cast<unsigned long>(impl_->model->version()) : 0UL,
                 TFLITE_SCHEMA_VERSION);
        delete impl_;
        impl_ = nullptr;
        return false;
    }

    // 3. Register microWakeWord v2 MixConv streaming operators
    auto& r = impl_->op_resolver;
    bool ops_ok = true;
    ops_ok &= (r.AddCallOnce() == kTfLiteOk);
    ops_ok &= (r.AddVarHandle() == kTfLiteOk);
    ops_ok &= (r.AddReadVariable() == kTfLiteOk);
    ops_ok &= (r.AddAssignVariable() == kTfLiteOk);
    ops_ok &= (r.AddReshape() == kTfLiteOk);
    ops_ok &= (r.AddConcatenation() == kTfLiteOk);
    ops_ok &= (r.AddStridedSlice() == kTfLiteOk);
    ops_ok &= (r.AddConv2D() == kTfLiteOk);
    ops_ok &= (r.AddDepthwiseConv2D() == kTfLiteOk);
    ops_ok &= (r.AddSplitV() == kTfLiteOk);
    ops_ok &= (r.AddFullyConnected() == kTfLiteOk);
    ops_ok &= (r.AddLogistic() == kTfLiteOk);
    ops_ok &= (r.AddQuantize() == kTfLiteOk);
    // Additional standard microWakeWord ops for drop-in model compatibility
    ops_ok &= (r.AddAdd() == kTfLiteOk);
    ops_ok &= (r.AddMul() == kTfLiteOk);
    ops_ok &= (r.AddMean() == kTfLiteOk);
    ops_ok &= (r.AddPad() == kTfLiteOk);
    ops_ok &= (r.AddMaxPool2D() == kTfLiteOk);
    ops_ok &= (r.AddPack() == kTfLiteOk);
    ops_ok &= (r.AddSub() == kTfLiteOk);
    if (!ops_ok) {
        ESP_LOGE(TAG, "Failed to register TFLite Micro ops");
        delete impl_;
        impl_ = nullptr;
        return false;
    }

    // 4. Allocate 16-byte aligned arenas in PSRAM to keep internal SRAM free for Wi-Fi/DMA
    impl_->tensor_arena_size = kDefaultTensorArenaSize;
    impl_->tensor_arena = static_cast<uint8_t*>(
        heap_caps_aligned_alloc(16, impl_->tensor_arena_size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    impl_->var_arena = static_cast<uint8_t*>(
        heap_caps_aligned_alloc(16, kVarArenaSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    if (impl_->tensor_arena == nullptr || impl_->var_arena == nullptr) {
        ESP_LOGE(TAG, "Failed to allocate TFLite arenas in PSRAM (%u + %u bytes)",
                 static_cast<unsigned>(impl_->tensor_arena_size),
                 static_cast<unsigned>(kVarArenaSize));
        delete impl_;
        impl_ = nullptr;
        return false;
    }

    impl_->var_allocator = tflite::MicroAllocator::Create(impl_->var_arena, kVarArenaSize);
    if (impl_->var_allocator == nullptr) {
        ESP_LOGE(TAG, "Failed to create MicroAllocator for resource variables");
        delete impl_;
        impl_ = nullptr;
        return false;
    }

    impl_->resource_variables = tflite::MicroResourceVariables::Create(impl_->var_allocator, kMaxResourceVariables);
    if (impl_->resource_variables == nullptr) {
        ESP_LOGE(TAG, "Failed to create MicroResourceVariables");
        delete impl_;
        impl_ = nullptr;
        return false;
    }

    impl_->interpreter = new tflite::MicroInterpreter(
        impl_->model,
        impl_->op_resolver,
        impl_->tensor_arena,
        impl_->tensor_arena_size,
        impl_->resource_variables);

    if (impl_->interpreter->AllocateTensors() != kTfLiteOk) {
        ESP_LOGE(TAG, "TFLite AllocateTensors() failed (arena=%u bytes)",
                 static_cast<unsigned>(impl_->tensor_arena_size));
        delete impl_;
        impl_ = nullptr;
        return false;
    }

    impl_->input_tensor = impl_->interpreter->input(0);
    impl_->output_tensor = impl_->interpreter->output(0);
    if (impl_->input_tensor == nullptr || impl_->output_tensor == nullptr ||
        impl_->input_tensor->dims == nullptr || impl_->input_tensor->dims->size < 3) {
        ESP_LOGE(TAG, "Unexpected input/output tensor shape");
        delete impl_;
        impl_ = nullptr;
        return false;
    }

    model_stride_ = impl_->input_tensor->dims->data[1];
    int feature_dim = impl_->input_tensor->dims->data[2];
    if (model_stride_ <= 0 || feature_dim != kFeatureSliceSize) {
        ESP_LOGE(TAG, "Unsupported input shape [1, %d, %d] (expected [1, stride, %d])",
                 model_stride_, feature_dim, kFeatureSliceSize);
        delete impl_;
        impl_ = nullptr;
        return false;
    }

    if (impl_->input_tensor->params.scale > 0.0f) {
        input_scale_ = impl_->input_tensor->params.scale;
        input_zero_point_ = impl_->input_tensor->params.zero_point;
    }
    if (impl_->output_tensor->params.scale > 0.0f) {
        output_scale_ = impl_->output_tensor->params.scale;
        output_zero_point_ = impl_->output_tensor->params.zero_point;
    }

    feature_buffer_.assign(static_cast<size_t>(model_stride_ * kFeatureSliceSize), static_cast<int8_t>(input_zero_point_));
    accumulated_slices_ = 0;

    arena_used_bytes_.store(impl_->interpreter->arena_used_bytes());
    arena_total_bytes_.store(impl_->tensor_arena_size);

    ESP_LOGW(TAG, "microWakeWord ready: '%s' stride=%d input_type=%d output_type=%d arena=%u/%u B cutoff=%.2f win=%d",
             wake_word_name_.c_str(),
             model_stride_,
             static_cast<int>(impl_->input_tensor->type),
             static_cast<int>(impl_->output_tensor->type),
             static_cast<unsigned>(arena_used_bytes_.load()),
             static_cast<unsigned>(arena_total_bytes_.load()),
             probability_cutoff_,
             sliding_window_size_);

    // 5. Spawn low-priority detection task on Core 1 (well below prio-12 IMU/motor tasks)
    constexpr size_t kTaskStackBytes = 8192;
    task_stack_ = static_cast<StackType_t*>(
        heap_caps_malloc(kTaskStackBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    task_tcb_ = static_cast<StaticTask_t*>(
        heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));

    auto task_entry = [](void* arg) {
        auto* self = static_cast<MicroWakeWord*>(arg);
        self->DetectionTask();
        self->task_handle_ = nullptr;
        vTaskDelete(nullptr);
    };

    if (task_stack_ != nullptr && task_tcb_ != nullptr) {
        task_handle_ = xTaskCreateStaticPinnedToCore(
            task_entry, "micro_wake", kTaskStackBytes / sizeof(StackType_t), this, 4,
            task_stack_, task_tcb_, 1);
    } else {
        xTaskCreatePinnedToCore(task_entry, "micro_wake", kTaskStackBytes / sizeof(StackType_t),
                                this, 4, &task_handle_, 1);
    }

    if (task_handle_ == nullptr) {
        ESP_LOGE(TAG, "Failed to create micro_wake task");
        delete impl_;
        impl_ = nullptr;
        return false;
    }

    initialized_.store(true);
    return true;
}

void MicroWakeWord::Start() {
    if (!initialized_.load()) {
        return;
    }
    reset_requested_.store(true);
    {
        std::lock_guard<std::mutex> lock(pcm_mutex_);
        pcm_read_pos_ = 0;
        pcm_write_pos_ = 0;
        pcm_count_ = 0;
    }
    running_.store(true);
    xEventGroupSetBits(event_group_, kEventRunning);
    ESP_LOGI(TAG, "microWakeWord started");
}

void MicroWakeWord::Stop() {
    running_.store(false);
    if (event_group_ != nullptr) {
        xEventGroupClearBits(event_group_, kEventRunning | kEventDataReady);
    }
    std::lock_guard<std::mutex> lock(pcm_mutex_);
    pcm_read_pos_ = 0;
    pcm_write_pos_ = 0;
    pcm_count_ = 0;
}

void MicroWakeWord::Reset() {
    reset_requested_.store(true);
}

void MicroWakeWord::ResetInternalState() {
    if (impl_ != nullptr) {
        if (impl_->frontend_initialized) {
            FrontendReset(&impl_->frontend_state);
        }
        if (impl_->interpreter != nullptr) {
            impl_->interpreter->Reset();
        }
    }
    accumulated_slices_ = 0;
    recent_probabilities_.clear();
    // Ignore initial ~240ms of warmup frames right after reset/start
    ignore_windows_ = 8;
    last_probability_.store(0.0f);
}

void MicroWakeWord::Feed(const std::vector<int16_t>& data) {
    if (!running_.load() || data.empty()) {
        return;
    }

    const int channels = (codec_ != nullptr && codec_->input_channels() > 1) ? codec_->input_channels() : 1;
    const size_t mono_samples = data.size() / static_cast<size_t>(channels);
    if (mono_samples == 0) {
        return;
    }

    {
        std::lock_guard<std::mutex> lock(pcm_mutex_);
        if (mono_samples >= kPcmRingCapacity) {
            // Keep only the most recent samples if an unusually huge chunk arrives
            size_t start_idx = mono_samples - kPcmRingCapacity;
            pcm_read_pos_ = 0;
            pcm_write_pos_ = 0;
            pcm_count_ = 0;
            for (size_t i = start_idx; i < mono_samples; ++i) {
                pcm_ring_[pcm_write_pos_] = data[i * channels];
                pcm_write_pos_ = (pcm_write_pos_ + 1) % kPcmRingCapacity;
                pcm_count_++;
            }
        } else {
            // If ring would overflow, drop oldest samples so AudioInputTask never blocks
            size_t free_space = kPcmRingCapacity - pcm_count_;
            if (mono_samples > free_space) {
                size_t drop = mono_samples - free_space;
                pcm_read_pos_ = (pcm_read_pos_ + drop) % kPcmRingCapacity;
                pcm_count_ -= drop;
            }
            for (size_t i = 0; i < mono_samples; ++i) {
                pcm_ring_[pcm_write_pos_] = data[i * channels];
                pcm_write_pos_ = (pcm_write_pos_ + 1) % kPcmRingCapacity;
            }
            pcm_count_ += mono_samples;
        }
    }

    xEventGroupSetBits(event_group_, kEventDataReady);
}

void MicroWakeWord::OnWakeWordDetected(std::function<void(const std::string& wake_word)> callback) {
    std::lock_guard<std::mutex> lock(config_mutex_);
    wake_word_detected_callback_ = std::move(callback);
}

void MicroWakeWord::SetConfig(float probability_cutoff, int sliding_window_size, bool save_nvs) {
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        probability_cutoff_ = std::clamp(probability_cutoff, 0.05f, 0.99f);
        sliding_window_size_ = std::clamp(sliding_window_size, 1, 20);
    }
    if (save_nvs) {
        SaveConfigToNvs();
    }
    ESP_LOGW(TAG, "microWakeWord config updated: cutoff=%.2f window=%d",
             probability_cutoff_, sliding_window_size_);
}

std::string MicroWakeWord::GetWakeWordName() const {
    std::lock_guard<std::mutex> lock(config_mutex_);
    return wake_word_name_;
}

MicroWakeWord::StatusSnapshot MicroWakeWord::GetStatusSnapshot() const {
    StatusSnapshot snap;
    snap.initialized = initialized_.load();
    snap.running = running_.load();
    snap.last_probability = last_probability_.load();
    int64_t now = esp_timer_get_time();
    if (now - peak_timestamp_us_.load() > kPeakHoldUs) {
        snap.peak_probability = snap.last_probability;
    } else {
        snap.peak_probability = peak_probability_.load();
    }
    snap.detection_count = detection_count_.load();
    snap.last_inference_us = last_inference_us_.load();
    snap.arena_used_bytes = arena_used_bytes_.load();
    snap.arena_total_bytes = arena_total_bytes_.load();
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        snap.wake_word = wake_word_name_;
        snap.probability_cutoff = probability_cutoff_;
        snap.sliding_window_size = sliding_window_size_;
    }
    return snap;
}

void MicroWakeWord::DetectionTask() {
    std::vector<int16_t> chunk;
    chunk.reserve(kStepSamples * 4);

    while (!stop_task_.load()) {
        EventBits_t bits = xEventGroupWaitBits(
            event_group_, kEventDataReady | kEventStopTask, pdTRUE, pdFALSE, pdMS_TO_TICKS(100));
        if (stop_task_.load() || (bits & kEventStopTask)) {
            break;
        }
        if (!running_.load()) {
            continue;
        }
        if (reset_requested_.exchange(false)) {
            ResetInternalState();
        }

        while (running_.load() && !stop_task_.load()) {
            chunk.clear();
            {
                std::lock_guard<std::mutex> lock(pcm_mutex_);
                if (pcm_count_ < kStepSamples) {
                    break;
                }
                size_t to_read = std::min(pcm_count_, kStepSamples * 4);
                chunk.resize(to_read);
                for (size_t i = 0; i < to_read; ++i) {
                    chunk[i] = pcm_ring_[pcm_read_pos_];
                    pcm_read_pos_ = (pcm_read_pos_ + 1) % kPcmRingCapacity;
                }
                pcm_count_ -= to_read;
            }

            if (reset_requested_.exchange(false)) {
                ResetInternalState();
            }

            if (ProcessPcmChunk(chunk.data(), chunk.size())) {
                // Detection fired; pause processing until AudioService restarts us
                break;
            }
        }
    }
}

bool MicroWakeWord::ProcessPcmChunk(const int16_t* samples, size_t count) {
    size_t offset = 0;
    while (offset < count && running_.load()) {
        size_t num_samples_read = 0;
        FrontendOutput output = FrontendProcessSamples(
            &impl_->frontend_state,
            samples + offset,
            count - offset,
            &num_samples_read);

        offset += num_samples_read;

        if (output.values != nullptr && output.size == kFeatureSliceSize) {
            int8_t* dst = feature_buffer_.data() + accumulated_slices_ * kFeatureSliceSize;
            const float inv_scale = 1.0f / input_scale_;
            for (int i = 0; i < kFeatureSliceSize; ++i) {
                // microfrontend outputs uint16 scaled by 25.6 (scale_shift=6 -> 0.0390625f per unit)
                float float_feat = static_cast<float>(output.values[i]) * 0.0390625f;
                int32_t q = static_cast<int32_t>(std::lround(float_feat * inv_scale)) + input_zero_point_;
                dst[i] = static_cast<int8_t>(std::clamp<int32_t>(q, -128, 127));
            }

            accumulated_slices_++;
            if (accumulated_slices_ >= model_stride_) {
                accumulated_slices_ = 0;
                if (RunInference()) {
                    return true;
                }
            }
        }

        if (num_samples_read == 0) {
            break;
        }
    }
    return false;
}

bool MicroWakeWord::RunInference() {
    if (impl_ == nullptr || impl_->interpreter == nullptr) {
        return false;
    }

    const size_t bytes_needed = static_cast<size_t>(model_stride_ * kFeatureSliceSize);
    if (impl_->input_tensor->type == kTfLiteInt8) {
        std::memcpy(impl_->input_tensor->data.int8, feature_buffer_.data(), bytes_needed);
    } else if (impl_->input_tensor->type == kTfLiteUInt8) {
        for (size_t i = 0; i < bytes_needed; ++i) {
            impl_->input_tensor->data.uint8[i] = static_cast<uint8_t>(static_cast<int>(feature_buffer_[i]) + 128);
        }
    } else {
        for (size_t i = 0; i < bytes_needed; ++i) {
            impl_->input_tensor->data.f[i] =
                (static_cast<float>(feature_buffer_[i]) - static_cast<float>(input_zero_point_)) * input_scale_;
        }
    }

    int64_t t0 = esp_timer_get_time();
    TfLiteStatus status = impl_->interpreter->Invoke();
    int64_t t1 = esp_timer_get_time();
    last_inference_us_.store(static_cast<uint32_t>(t1 - t0));

    if (status != kTfLiteOk) {
        ESP_LOGE(TAG, "TFLite Invoke() failed (%d)", static_cast<int>(status));
        return false;
    }

    float prob = 0.0f;
    if (impl_->output_tensor->type == kTfLiteUInt8) {
        prob = (static_cast<float>(impl_->output_tensor->data.uint8[0]) - static_cast<float>(output_zero_point_)) *
               output_scale_;
    } else if (impl_->output_tensor->type == kTfLiteInt8) {
        prob = (static_cast<float>(impl_->output_tensor->data.int8[0]) - static_cast<float>(output_zero_point_)) *
               output_scale_;
    } else if (impl_->output_tensor->type == kTfLiteFloat32) {
        prob = impl_->output_tensor->data.f[0];
    }
    prob = std::clamp(prob, 0.0f, 1.0f);

    if (ignore_windows_ > 0) {
        ignore_windows_--;
        return false;
    }

    float cutoff = 0.85f;
    int window_size = 5;
    std::string wake_name;
    std::function<void(const std::string&)> cb;
    {
        std::lock_guard<std::mutex> lock(config_mutex_);
        cutoff = probability_cutoff_;
        window_size = sliding_window_size_;
    }

    recent_probabilities_.push_back(prob);
    while (static_cast<int>(recent_probabilities_.size()) > window_size) {
        recent_probabilities_.pop_front();
    }

    float sum = 0.0f;
    for (float p : recent_probabilities_) {
        sum += p;
    }
    float avg_prob = sum / static_cast<float>(recent_probabilities_.size());
    last_probability_.store(avg_prob);

    if (avg_prob >= peak_probability_.load() || (t1 - peak_timestamp_us_.load()) > kPeakHoldUs) {
        peak_probability_.store(avg_prob);
        peak_timestamp_us_.store(t1);
    }

    if (static_cast<int>(recent_probabilities_.size()) >= window_size && avg_prob >= cutoff) {
        if (t1 - last_detection_us_ >= cooldown_us_) {
            last_detection_us_ = t1;
            detection_count_.fetch_add(1);
            {
                std::lock_guard<std::mutex> lock(config_mutex_);
                wake_name = wake_word_name_;
                cb = wake_word_detected_callback_;
            }
            ESP_LOGW(TAG, "Wake word detected: '%s' (prob=%.3f >= %.2f, inf=%lu us)",
                     wake_name.c_str(), avg_prob, cutoff,
                     static_cast<unsigned long>(last_inference_us_.load()));
            ResetInternalState();
            if (cb) {
                cb(wake_name);
            }
            return true;
        }
    }
    return false;
}

