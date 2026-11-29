#include "hover_face_track.h"
#include "robot.h"
#include "imu.h"
#include "application.h"
#include "device_state.h"

#include <sdkconfig.h>
#include <esp_camera.h>
#include <esp_heap_caps.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include "jpg/image_to_jpeg.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <vector>

#if CONFIG_HOVER_ENABLE_FACE_TRACKING
#include "dl_model_base.hpp"
extern const uint8_t human_face_detect_espdl[] asm("_binary_human_face_detect_espdl_start");
#endif

static const char* TAG = "HoverFaceTrack";

static constexpr uint32_t kConfigMagic = 0x48465431;  // "HFT1"
static constexpr uint16_t kConfigVersion = 2;
static constexpr const char* kNvsNs = "hover_ftrack";
static constexpr const char* kNvsKey = "cfg";
static constexpr size_t kTaskStackBytes = 12 * 1024;
static constexpr int64_t kScanStartDelayUs = 350LL * 1000LL;   // Wait ~2-3 frames before scanning
static constexpr int64_t kScanTimeoutUs = 7500LL * 1000LL;     // Max scan duration per wake session

struct PersistedFaceTrackConfig {
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;
    HoverFaceTrackConfig cfg;
};

namespace {

portMUX_TYPE g_cfg_mux = portMUX_INITIALIZER_UNLOCKED;
HoverFaceTrackConfig g_cfg;
HoverFaceTrackStatus g_status;

std::atomic<bool> g_running{false};
std::atomic<bool> g_stop_req{false};
std::atomic<bool> g_cfg_dirty{false};

TaskHandle_t g_task_handle = nullptr;
StackType_t* g_task_stack = nullptr;
StaticTask_t* g_task_tcb = nullptr;

SemaphoreHandle_t g_frame_mutex = nullptr;
uint8_t* g_snap_buf = nullptr;
size_t g_snap_cap = 0;
uint16_t g_snap_w = 0;
uint16_t g_snap_h = 0;
int64_t g_snap_ts_us = 0;

void sanitize_config(HoverFaceTrackConfig& c) {
    c.score_thresh = Clip(c.score_thresh, 0.20f, 0.90f);
    c.deadzone = Clip(c.deadzone, 0.0f, 0.35f);
    c.pan_kp = Clip(c.pan_kp, 1.0f, 60.0f);
    c.tilt_kp = Clip(c.tilt_kp, 1.0f, 45.0f);
    c.max_step_deg = Clip(c.max_step_deg, 1.0f, 35.0f);
    c.smooth_alpha = Clip(c.smooth_alpha, 0.10f, 1.0f);
    c.body_yaw_head_thresh = Clip(c.body_yaw_head_thresh, 5.0f, 65.0f);
    c.body_yaw_kp = Clip(c.body_yaw_kp, 0.1f, 6.0f);
    c.body_yaw_max_dps = Clip(c.body_yaw_max_dps, 10.0f, 150.0f);
    c.scan_speed_dps = Clip(c.scan_speed_dps, 15.0f, 140.0f);
    c.scan_range_deg = Clip(c.scan_range_deg, 15.0f, 75.0f);
    if (c.wake_hold_ms < 200) c.wake_hold_ms = 200;
    if (c.wake_hold_ms > 15000) c.wake_hold_ms = 15000;
    if (c.lost_hold_ms < 100) c.lost_hold_ms = 100;
    if (c.lost_hold_ms > 10000) c.lost_hold_ms = 10000;
    if (c.lost_return_ms < 500) c.lost_return_ms = 500;
    if (c.lost_return_ms > 30000) c.lost_return_ms = 30000;
    if (c.loop_delay_ms < 5) c.loop_delay_ms = 5;
    if (c.loop_delay_ms > 500) c.loop_delay_ms = 500;
}

void apply_camera_orientation(const HoverFaceTrackConfig& c) {
    sensor_t* s = esp_camera_sensor_get();
    if (!s) return;
    if (s->set_hmirror) {
        s->set_hmirror(s, c.cam_hmirror ? 1 : 0);
    }
    if (s->set_vflip) {
        s->set_vflip(s, c.cam_vflip ? 1 : 0);
    }
}

void save_config_nvs(const HoverFaceTrackConfig& c) {
    nvs_handle_t h = 0;
    if (nvs_open(kNvsNs, NVS_READWRITE, &h) != ESP_OK) {
        return;
    }
    PersistedFaceTrackConfig p = {};
    p.magic = kConfigMagic;
    p.version = kConfigVersion;
    p.cfg = c;
    if (nvs_set_blob(h, kNvsKey, &p, sizeof(p)) == ESP_OK) {
        nvs_commit(h);
    }
    nvs_close(h);
}

void load_config_nvs(HoverFaceTrackConfig& c) {
    nvs_handle_t h = 0;
    if (nvs_open(kNvsNs, NVS_READONLY, &h) != ESP_OK) {
        return;
    }
    PersistedFaceTrackConfig p = {};
    size_t sz = sizeof(p);
    esp_err_t err = nvs_get_blob(h, kNvsKey, &p, &sz);
    nvs_close(h);
    if (err == ESP_OK && sz == sizeof(p) && p.magic == kConfigMagic && p.version == kConfigVersion) {
        c = p.cfg;
        sanitize_config(c);
    }
}

float apply_deadzone(float err, float dz) {
    const float a = fabsf(err);
    if (a <= dz) {
        return 0.0f;
    }
    const float denom = (1.0f - dz > 0.05f) ? (1.0f - dz) : 0.05f;
    const float mag = (a - dz) / denom;
    return (err > 0.0f) ? mag : -mag;
}

#if CONFIG_HOVER_ENABLE_FACE_TRACKING

struct FaceBox {
    int x1;
    int y1;
    int x2;
    int y2;
    float score;
};

// Lightweight RGB565 -> int8 RGB888 nearest-neighbor resize directly into ESPDet's input tensor.
// Avoids linking ESP-DL's ~244 KB generic pixel-converter dispatch tables.
static void preprocess_rgb565_to_int8(const uint8_t* src,
                                      uint16_t src_w,
                                      uint16_t src_h,
                                      bool swap_bytes,
                                      dl::TensorBase* inp,
                                      const int8_t quant_lut[256]) {
    const int dst_h = inp->shape[1];
    const int dst_w = inp->shape[2];
    int8_t* dst = static_cast<int8_t*>(inp->data);

    // Precompute source x byte offsets for each destination column
    int x_off[256];
    const int max_w = (dst_w < 256) ? dst_w : 256;
    for (int dx = 0; dx < max_w; ++dx) {
        int sx = (dx * src_w) / dst_w;
        if (sx >= src_w) sx = src_w - 1;
        x_off[dx] = sx * 2;
    }

    const int src_row_bytes = static_cast<int>(src_w) * 2;
    for (int dy = 0; dy < dst_h; ++dy) {
        int sy = (dy * src_h) / dst_h;
        if (sy >= src_h) sy = src_h - 1;
        const uint8_t* row = src + sy * src_row_bytes;
        for (int dx = 0; dx < max_w; ++dx) {
            const uint8_t* px = row + x_off[dx];
            const uint8_t b0 = swap_bytes ? px[1] : px[0];
            const uint8_t b1 = swap_bytes ? px[0] : px[1];
            const uint8_t r = b0 & 0xF8;
            const uint8_t g = static_cast<uint8_t>(((b0 & 0x07) << 5) | ((b1 & 0xE0) >> 3));
            const uint8_t b = static_cast<uint8_t>((b1 & 0x1F) << 3);
            dst[0] = quant_lut[r];
            dst[1] = quant_lut[g];
            dst[2] = quant_lut[b];
            dst += 3;
        }
    }
}

static void decode_espdet_stage(dl::TensorBase* score_t,
                                dl::TensorBase* box_t,
                                int stride,
                                int offset,
                                float inv_sig_thr,
                                float scale_x,
                                float scale_y,
                                int src_w,
                                int src_h,
                                std::vector<FaceBox>& out) {
    if (!score_t || !box_t || !score_t->data || !box_t->data) return;
    const int H = score_t->shape[1];
    const int W = score_t->shape[2];
    const int C = score_t->shape[3];
    const float score_scale = DL_SCALE(score_t->exponent);
    const float box_scale = DL_SCALE(box_t->exponent);

    if (score_t->dtype == dl::DATA_TYPE_INT8 && box_t->dtype == dl::DATA_TYPE_INT8) {
        const int8_t* sp = static_cast<const int8_t*>(score_t->data);
        const int8_t* bp = static_cast<const int8_t*>(box_t->data);
        for (int y = 0; y < H; ++y) {
            const float cy = static_cast<float>(y * stride + offset);
            for (int x = 0; x < W; ++x) {
                const float cx = static_cast<float>(x * stride + offset);
                for (int c = 0; c < C; ++c) {
                    const float logit = static_cast<float>(*sp) * score_scale;
                    if (logit >= inv_sig_thr) {
                        const float prob = 1.0f / (1.0f + expf(-logit));
                        int x1 = static_cast<int>((cx - static_cast<float>(bp[0]) * box_scale * stride) * scale_x);
                        int y1 = static_cast<int>((cy - static_cast<float>(bp[1]) * box_scale * stride) * scale_y);
                        int x2 = static_cast<int>((cx + static_cast<float>(bp[2]) * box_scale * stride) * scale_x);
                        int y2 = static_cast<int>((cy + static_cast<float>(bp[3]) * box_scale * stride) * scale_y);
                        if (x1 < 0) x1 = 0;
                        if (y1 < 0) y1 = 0;
                        if (x2 >= src_w) x2 = src_w - 1;
                        if (y2 >= src_h) y2 = src_h - 1;
                        if (x2 > x1 + 3 && y2 > y1 + 3) {
                            out.push_back({x1, y1, x2, y2, prob});
                        }
                    }
                    ++sp;
                }
                bp += 4;
            }
        }
    }
}

static void decode_espdet_outputs(dl::Model* model,
                                  int src_w,
                                  int src_h,
                                  int dst_w,
                                  int dst_h,
                                  float score_thr,
                                  float nms_thr,
                                  std::vector<FaceBox>& results) {
    results.clear();
    const float thr = Clip(score_thr, 0.05f, 0.99f);
    const float inv_sig_thr = logf(thr / (1.0f - thr));
    const float scale_x = static_cast<float>(src_w) / static_cast<float>(dst_w);
    const float scale_y = static_cast<float>(src_h) / static_cast<float>(dst_h);

    decode_espdet_stage(model->get_output("score0"), model->get_output("box0"), 8, 4,
                        inv_sig_thr, scale_x, scale_y, src_w, src_h, results);
    decode_espdet_stage(model->get_output("score1"), model->get_output("box1"), 16, 8,
                        inv_sig_thr, scale_x, scale_y, src_w, src_h, results);
    decode_espdet_stage(model->get_output("score2"), model->get_output("box2"), 32, 16,
                        inv_sig_thr, scale_x, scale_y, src_w, src_h, results);

    if (results.size() <= 1) return;

    std::sort(results.begin(), results.end(), [](const FaceBox& a, const FaceBox& b) {
        return a.score > b.score;
    });

    std::vector<FaceBox> kept;
    kept.reserve(10);
    for (const auto& cand : results) {
        bool suppressed = false;
        const float cand_area = static_cast<float>((cand.x2 - cand.x1 + 1) * (cand.y2 - cand.y1 + 1));
        for (const auto& k : kept) {
            const int ix1 = (cand.x1 > k.x1) ? cand.x1 : k.x1;
            const int iy1 = (cand.y1 > k.y1) ? cand.y1 : k.y1;
            const int ix2 = (cand.x2 < k.x2) ? cand.x2 : k.x2;
            const int iy2 = (cand.y2 < k.y2) ? cand.y2 : k.y2;
            const int iw = ix2 - ix1 + 1;
            const int ih = iy2 - iy1 + 1;
            if (iw > 0 && ih > 0) {
                const float inter = static_cast<float>(iw * ih);
                const float k_area = static_cast<float>((k.x2 - k.x1 + 1) * (k.y2 - k.y1 + 1));
                const float iou = inter / (cand_area + k_area - inter);
                if (iou > nms_thr) {
                    suppressed = true;
                    break;
                }
            }
        }
        if (!suppressed) {
            kept.push_back(cand);
            if (kept.size() >= 10) break;
        }
    }
    results.swap(kept);
}

void face_track_task(void* arg) {
    (void)arg;
    ESP_LOGI(TAG, "Face tracking task started on core %d", xPortGetCoreID());

    dl::Model* model = nullptr;
    int8_t quant_lut[256] = {};
    int model_in_w = 224;
    int model_in_h = 224;
    uint8_t* work_buf = nullptr;
    size_t work_cap = 0;

    bool was_active = false;
    bool prev_voice_active = false;
    bool wake_session_active = false;
    int64_t wake_start_us = 0;
    int64_t voice_last_active_us = 0;
    bool found_face_this_wake = false;

    // Wake search-scan state
    bool scan_active = false;
    bool scan_completed = false;
    int64_t scan_start_us = 0;
    float scan_target_deg = 0.0f;
    float scan_dir = 1.0f;
    int scan_reversals = 0;

    bool have_prev_face = false;
    float prev_cx = 0.0f;
    float prev_cy = 0.0f;
    float filt_err_x = 0.0f;
    float filt_err_y = 0.0f;
    bool body_yaw_engaged = false;
    int64_t last_face_us = 0;
    int64_t last_frame_us = 0;
    float smooth_fps = 0.0f;
    std::vector<FaceBox> results;
    results.reserve(32);

    while (!g_stop_req.load(std::memory_order_acquire)) {
        const int64_t loop_now_us = esp_timer_get_time();
        HoverFaceTrackConfig cfg = hover_face_track_get_config();
        const bool cam_ready = (esp_camera_sensor_get() != nullptr);
        const DeviceState dev_state = Application::GetInstance().GetDeviceState();
        const bool app_ready = (dev_state != kDeviceStateUnknown &&
                                dev_state != kDeviceStateStarting &&
                                dev_state != kDeviceStateActivating) ||
                               (loop_now_us > 20LL * 1000LL * 1000LL);

        // Pre-load ESPDet model once app activation/Wyoming/WakeWord have finished initializing
        // so contiguous internal SRAM stays unfragmented for Wi-Fi, httpd, and activation tasks.
        if (cam_ready && app_ready && model == nullptr && (cfg.enabled || cfg.wake_to_look)) {
            ESP_LOGW(TAG, "Loading ESP-DL ESPDet-Pico 224x224 face model...");
            model = new dl::Model(
                reinterpret_cast<const char*>(human_face_detect_espdl),
                "espdet_pico_224_224_face.espdl",
                fbs::MODEL_LOCATION_IN_FLASH_RODATA);
            if (model == nullptr || model->get_input() == nullptr) {
                ESP_LOGE(TAG, "Failed to load ESPDet face model");
                delete model;
                model = nullptr;
                vTaskDelay(pdMS_TO_TICKS(500));
                continue;
            }
            model->minimize();
            dl::TensorBase* inp = model->get_input();
            model_in_h = (inp->shape.size() > 1) ? inp->shape[1] : 224;
            model_in_w = (inp->shape.size() > 2) ? inp->shape[2] : 224;
            const float inv_scale = (inp->exponent > 0) ? (1.0f / static_cast<float>(1 << inp->exponent))
                                                        : static_cast<float>(1 << -inp->exponent);
            for (int j = 0; j < 256; ++j) {
                int v = static_cast<int>(lroundf((static_cast<float>(j) / 255.0f) * inv_scale));
                if (v > 127) v = 127;
                if (v < -128) v = -128;
                quant_lut[j] = static_cast<int8_t>(v);
            }
            ESP_LOGW(TAG, "ESPDet face model ready (%dx%d, exp=%d)", model_in_w, model_in_h, inp->exponent);
        }

        // Track voice conversation state for Wake-to-Look
        const bool voice_active = (dev_state == kDeviceStateListening || dev_state == kDeviceStateSpeaking);

        if (cfg.wake_to_look) {
            if (voice_active) {
                voice_last_active_us = loop_now_us;
                if (!prev_voice_active) {
                    // Fresh voice interaction started (wake word, button, or Web UI Talk)
                    wake_session_active = true;
                    wake_start_us = loop_now_us;
                    found_face_this_wake = false;
                    scan_active = false;
                    scan_completed = false;
                    scan_reversals = 0;
                    ESP_LOGI(TAG, "Wake-to-Look triggered (state=%d)", static_cast<int>(dev_state));
                }
            } else if (wake_session_active) {
                const int64_t idle_since_ms = (loop_now_us - voice_last_active_us) / 1000;
                if (idle_since_ms >= cfg.wake_hold_ms) {
                    wake_session_active = false;
                    scan_active = false;
                    scan_completed = false;
                    ESP_LOGI(TAG, "Wake-to-Look session ended");
                    // Gently recenter head/gimbal if continuous tracking is off
                    if (!cfg.enabled && cfg.return_center &&
                        !HoverIsEStop() && !HoverIsHeadSweepActive() && !HoverIsManualDriveActive()) {
                        if (cfg.pan_enabled) {
                            target_head_pos = 0.0f;
                        }
                        if (cfg.tilt_enabled && control_mode == 1) {
                            SetGimbalPitchQuiet(0.0f, /*relative=*/false);
                        }
                    }
                }
            }
        } else {
            wake_session_active = false;
            scan_active = false;
            scan_completed = false;
        }
        prev_voice_active = voice_active;

        const bool should_run = cam_ready && (cfg.enabled || wake_session_active);

        if (!should_run) {
            if (was_active) {
                HoverClearDriveCommand(HOVER_DRIVE_SRC_TRACK);
                body_yaw_engaged = false;
                have_prev_face = false;
                scan_active = false;
                filt_err_x = 0.0f;
                filt_err_y = 0.0f;
                was_active = false;
                ESP_LOGI(TAG, "Face tracking standby (enabled=%d, wake=%d, cam=%d)",
                         cfg.enabled ? 1 : 0, cfg.wake_to_look ? 1 : 0, cam_ready ? 1 : 0);
            }
            portENTER_CRITICAL(&g_cfg_mux);
            g_status.enabled = cfg.enabled;
            g_status.wake_to_look = cfg.wake_to_look;
            g_status.wake_active = false;
            g_status.scanning = false;
            g_status.active = false;
            g_status.camera_ok = cam_ready;
            g_status.model_loaded = (model != nullptr);
            g_status.detected = false;
            g_status.face_count = 0;
            g_status.score = 0.0f;
            g_status.fps = 0.0f;
            g_status.cmd_vyaw = 0.0f;
            portEXIT_CRITICAL(&g_cfg_mux);

            vTaskDelay(pdMS_TO_TICKS(cfg.wake_to_look ? 50 : 100));
            continue;
        }

        if (!was_active) {
            apply_camera_orientation(cfg);
            was_active = true;
            last_frame_us = loop_now_us;
            last_face_us = loop_now_us;
            ESP_LOGW(TAG, "Face tracking active (continuous=%d, wake_session=%d)",
                     cfg.enabled ? 1 : 0, wake_session_active ? 1 : 0);
        }

        if (g_cfg_dirty.exchange(false, std::memory_order_acq_rel)) {
            apply_camera_orientation(cfg);
        }

        if (model == nullptr) {
            vTaskDelay(pdMS_TO_TICKS(100));
            continue;
        }

        // Grab latest camera frame and immediately release DMA framebuffer
        camera_fb_t* fb = esp_camera_fb_get();
        if (!fb) {
            vTaskDelay(pdMS_TO_TICKS(30));
            continue;
        }

        const uint16_t w = static_cast<uint16_t>(fb->width);
        const uint16_t h = static_cast<uint16_t>(fb->height);
        const size_t len = fb->len;
        const pixformat_t fmt = fb->format;

        if (fmt != PIXFORMAT_RGB565 || len < static_cast<size_t>(w) * h * 2) {
            esp_camera_fb_return(fb);
            vTaskDelay(pdMS_TO_TICKS(50));
            continue;
        }

        if (work_cap < len) {
            if (work_buf) {
                heap_caps_free(work_buf);
            }
            work_buf = static_cast<uint8_t*>(heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            work_cap = work_buf ? len : 0;
        }

        if (!work_buf) {
            esp_camera_fb_return(fb);
            vTaskDelay(pdMS_TO_TICKS(200));
            continue;
        }

        memcpy(work_buf, fb->buf, len);
        esp_camera_fb_return(fb);

        // Update snapshot buffer for Web UI preview without blocking inference
        if (g_frame_mutex && xSemaphoreTake(g_frame_mutex, pdMS_TO_TICKS(5)) == pdTRUE) {
            if (g_snap_cap < len) {
                if (g_snap_buf) {
                    heap_caps_free(g_snap_buf);
                }
                g_snap_buf = static_cast<uint8_t*>(heap_caps_malloc(len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
                g_snap_cap = g_snap_buf ? len : 0;
            }
            if (g_snap_buf) {
                memcpy(g_snap_buf, work_buf, len);
                g_snap_w = w;
                g_snap_h = h;
                g_snap_ts_us = esp_timer_get_time();
            }
            xSemaphoreGive(g_frame_mutex);
        }

        // Preprocess RGB565 -> int8 224x224 and run ESPDet inference
        const int64_t t0 = esp_timer_get_time();
        dl::TensorBase* inp = model->get_input();
        preprocess_rgb565_to_int8(work_buf, w, h, cfg.cam_swap_bytes, inp, quant_lut);
        model->run();
        decode_espdet_outputs(model, w, h, model_in_w, model_in_h, cfg.score_thresh, 0.50f, results);
        const int64_t t1 = esp_timer_get_time();
        const float infer_ms = static_cast<float>(t1 - t0) / 1000.0f;

        static int64_t last_diag_us = 0;
        if (t1 - last_diag_us > 2000000LL) {
            last_diag_us = t1;
            if (!results.empty()) {
                const auto& r = results.front();
                ESP_LOGI(TAG, "Det: n=%u infer=%.0fms top=[%d,%d,%d,%d] score=%.2f",
                         static_cast<unsigned>(results.size()), infer_ms,
                         r.x1, r.y1, r.x2, r.y2, r.score);
            } else {
                ESP_LOGI(TAG, "Det: n=0 infer=%.0fms", infer_ms);
            }
        }

        float frame_dt_s = 0.12f;
        if (last_frame_us > 0) {
            const float dt_s = static_cast<float>(t1 - last_frame_us) * 1e-6f;
            if (dt_s > 0.005f) {
                frame_dt_s = Clip(dt_s, 0.02f, 0.35f);
                const float inst_fps = 1.0f / dt_s;
                smooth_fps = (smooth_fps <= 0.01f) ? inst_fps : (0.75f * smooth_fps + 0.25f * inst_fps);
            }
        }
        last_frame_us = t1;

        // Pick best face (largest area with sticky hysteresis near previously tracked face)
        bool found = false;
        const FaceBox* best = nullptr;
        float best_metric = -1.0f;
        const int face_count = static_cast<int>(results.size());

        for (const auto& res : results) {
            const int bw = res.x2 - res.x1;
            const int bh = res.y2 - res.y1;
            if (bw <= 4 || bh <= 4) continue;
            const float area_norm = static_cast<float>(bw * bh) / static_cast<float>(w * h);
            const float cx = 0.5f * static_cast<float>(res.x1 + res.x2);
            const float cy = 0.5f * static_cast<float>(res.y1 + res.y2);

            float sticky = 1.0f;
            if (have_prev_face) {
                const float dx = (cx - prev_cx) / static_cast<float>(w);
                const float dy = (cy - prev_cy) / static_cast<float>(h);
                const float dist = sqrtf(dx * dx + dy * dy);
                // Prefer keeping lock on the same person unless another face is much closer/larger
                sticky = 1.0f + 0.45f * fmaxf(0.0f, 1.0f - dist * 2.5f);
            }
            const float metric = (area_norm + 0.02f) * (0.5f + 0.5f * res.score) * sticky;
            if (metric > best_metric) {
                best_metric = metric;
                best = &res;
                found = true;
            }
        }

        const bool can_actuate = !HoverIsEStop() && !HoverIsHeadSweepActive() && !HoverIsManualDriveActive();
        float cmd_head_out = target_head_pos;
        float cmd_pitch_out = -gimbal_pitch_target;  // user-semantic pitch (+ up)
        float cmd_vyaw_out = 0.0f;

        int bx1 = 0, by1 = 0, bx2 = 0, by2 = 0;
        float score = 0.0f;
        float raw_err_x = 0.0f, raw_err_y = 0.0f;

        if (found && best) {
            bx1 = best->x1;
            by1 = best->y1;
            bx2 = best->x2;
            by2 = best->y2;
            score = best->score;

            // Stop any active speaker search scan immediately upon locking a face
            if (scan_active) {
                scan_active = false;
                ESP_LOGI(TAG, "Wake-to-Look locked onto speaker (head=%.1f deg)", filtered_head_pos);
            }
            if (wake_session_active) {
                found_face_this_wake = true;
            }

            const float cx = 0.5f * static_cast<float>(bx1 + bx2);
            const float cy = 0.5f * static_cast<float>(by1 + by2);
            prev_cx = cx;
            prev_cy = cy;
            have_prev_face = true;
            last_face_us = t1;

            const float half_w = 0.5f * static_cast<float>(w);
            const float half_h = 0.5f * static_cast<float>(h);
            raw_err_x = Clip((cx - half_w) / half_w, -1.0f, 1.0f);
            raw_err_y = Clip((cy - half_h) / half_h, -1.0f, 1.0f);

            filt_err_x += cfg.smooth_alpha * (raw_err_x - filt_err_x);
            filt_err_y += cfg.smooth_alpha * (raw_err_y - filt_err_y);

            const float dz_x = apply_deadzone(filt_err_x, cfg.deadzone);
            const float dz_y = apply_deadzone(filt_err_y, cfg.deadzone);

            if (can_actuate) {
                const auto& tuning = GetHoverTuning();

                // 1. Head horizontal pan (both car mode and gimbal mode)
                if (cfg.pan_enabled && fabsf(dz_x) > 0.001f) {
                    const float pan_sign = cfg.invert_pan ? 1.0f : -1.0f;
                    const float delta_head = Clip(pan_sign * dz_x * cfg.pan_kp,
                                                  -cfg.max_step_deg, cfg.max_step_deg);
                    const float next_head = Clip(filtered_head_pos + delta_head,
                                                 tuning.head_min_deg, tuning.head_max_deg);
                    target_head_pos = next_head;
                    cmd_head_out = next_head;
                }

                // 2. Gimbal vertical tilt (gimbal mode only)
                if (cfg.tilt_enabled && control_mode == 1 && fabsf(dz_y) > 0.001f) {
                    const float tilt_sign = cfg.invert_tilt ? 1.0f : -1.0f;
                    const float delta_pitch = Clip(tilt_sign * dz_y * cfg.tilt_kp,
                                                   -cfg.max_step_deg, cfg.max_step_deg);
                    if (fabsf(delta_pitch) >= 0.15f) {
                        // Reference actual IMU pitch (-pitch in user semantics) to prevent windup
                        const float cur_user_pitch = Clip(-pitch, -45.0f, 45.0f);
                        const float next_user_pitch = Clip(cur_user_pitch + delta_pitch, -45.0f, 45.0f);
                        SetGimbalPitchQuiet(next_user_pitch, /*relative=*/false);
                        cmd_pitch_out = next_user_pitch;
                    }
                }

                // 3. Body yaw follow (balancing car mode only, when standing upright)
                if (cfg.body_yaw_follow && control_mode == 0 && robot_state == 1) {
                    const float head_ang = filtered_head_pos;
                    const float engage_thr = cfg.body_yaw_head_thresh;
                    const float release_thr = cfg.body_yaw_head_thresh * 0.55f;

                    if (!body_yaw_engaged && fabsf(head_ang) > engage_thr) {
                        body_yaw_engaged = true;
                    } else if (body_yaw_engaged && fabsf(head_ang) < release_thr) {
                        body_yaw_engaged = false;
                    }

                    if (body_yaw_engaged) {
                        const float excess = fmaxf(0.0f, fabsf(head_ang) - release_thr);
                        const float dir = (head_ang > 0.0f) ? 1.0f : -1.0f;
                        cmd_vyaw_out = Clip(dir * excess * cfg.body_yaw_kp,
                                            -cfg.body_yaw_max_dps, cfg.body_yaw_max_dps);
                        HoverSetDriveCommand(HOVER_DRIVE_SRC_TRACK, 0.0f, cmd_vyaw_out);
                    } else {
                        HoverClearDriveCommand(HOVER_DRIVE_SRC_TRACK);
                    }
                } else {
                    body_yaw_engaged = false;
                    HoverClearDriveCommand(HOVER_DRIVE_SRC_TRACK);
                }
            } else {
                body_yaw_engaged = false;
                HoverClearDriveCommand(HOVER_DRIVE_SRC_TRACK);
            }
        } else {
            // No face detected in this frame: stop body yaw immediately
            body_yaw_engaged = false;
            HoverClearDriveCommand(HOVER_DRIVE_SRC_TRACK);

            // Wake-to-Look search scan: if woken and no face has been spotted yet, smoothly sweep head
            const bool eligible_for_scan = can_actuate && cfg.pan_enabled && wake_session_active &&
                                           cfg.wake_search_scan && !found_face_this_wake && !scan_completed;
            if (eligible_for_scan && !scan_active && (t1 - wake_start_us) >= kScanStartDelayUs) {
                scan_active = true;
                scan_start_us = t1;
                scan_target_deg = filtered_head_pos;
                scan_dir = (filtered_head_pos >= 0.0f) ? -1.0f : 1.0f;
                scan_reversals = 0;
                ESP_LOGI(TAG, "Wake-to-Look starting speaker search scan (dir=%.0f)", scan_dir);
            }

            if (scan_active) {
                if (!can_actuate || !wake_session_active || !cfg.wake_search_scan ||
                    (t1 - scan_start_us) >= kScanTimeoutUs) {
                    scan_active = false;
                    scan_completed = true;
                    if (can_actuate && cfg.return_center && cfg.pan_enabled) {
                        target_head_pos = 0.0f;
                        cmd_head_out = 0.0f;
                    }
                    ESP_LOGI(TAG, "Wake-to-Look search scan finished without lock");
                } else {
                    const auto& tuning = GetHoverTuning();
                    const float min_scan = fmaxf(tuning.head_min_deg, -cfg.scan_range_deg);
                    const float max_scan = fminf(tuning.head_max_deg, cfg.scan_range_deg);
                    const float prev_scan_deg = scan_target_deg;
                    scan_target_deg += scan_dir * cfg.scan_speed_dps * frame_dt_s;
                    if (scan_target_deg >= max_scan) {
                        scan_target_deg = max_scan;
                        scan_dir = -1.0f;
                        scan_reversals++;
                    } else if (scan_target_deg <= min_scan) {
                        scan_target_deg = min_scan;
                        scan_dir = 1.0f;
                        scan_reversals++;
                    }
                    target_head_pos = scan_target_deg;
                    cmd_head_out = scan_target_deg;
                    // After sweeping both sides and returning past center, finish scanning
                    const bool crossed_center = (prev_scan_deg <= 0.0f && scan_target_deg >= 0.0f) ||
                                                (prev_scan_deg >= 0.0f && scan_target_deg <= 0.0f);
                    if (scan_reversals >= 2 && (crossed_center || fabsf(scan_target_deg) < 10.0f)) {
                        scan_active = false;
                        scan_completed = true;
                        target_head_pos = 0.0f;
                        cmd_head_out = 0.0f;
                        ESP_LOGI(TAG, "Wake-to-Look completed full scan without lock");
                    }
                }
            } else {
                const int64_t lost_ms = (t1 - last_face_us) / 1000;
                if (lost_ms > cfg.lost_hold_ms) {
                    have_prev_face = false;
                    filt_err_x *= 0.7f;
                    filt_err_y *= 0.7f;
                }
                if (can_actuate && cfg.return_center && lost_ms > cfg.lost_return_ms) {
                    if (cfg.pan_enabled && fabsf(target_head_pos) > 0.5f) {
                        target_head_pos *= 0.85f;
                        if (fabsf(target_head_pos) < 0.8f) {
                            target_head_pos = 0.0f;
                        }
                        cmd_head_out = target_head_pos;
                    }
                    if (cfg.tilt_enabled && control_mode == 1 && fabsf(gimbal_pitch_target) > 0.5f) {
                        float cur_user = -gimbal_pitch_target;
                        cur_user *= 0.85f;
                        if (fabsf(cur_user) < 0.8f) {
                            cur_user = 0.0f;
                        }
                        SetGimbalPitchQuiet(cur_user, /*relative=*/false);
                        cmd_pitch_out = cur_user;
                    }
                }
            }
        }

        // Update telemetry snapshot
        portENTER_CRITICAL(&g_cfg_mux);
        g_status.enabled = cfg.enabled;
        g_status.wake_to_look = cfg.wake_to_look;
        g_status.wake_active = wake_session_active;
        g_status.scanning = scan_active;
        g_status.active = true;
        g_status.camera_ok = true;
        g_status.model_loaded = true;
        g_status.detected = found;
        g_status.face_count = face_count;
        g_status.face_x = found ? raw_err_x : 0.0f;
        g_status.face_y = found ? raw_err_y : 0.0f;
        g_status.box_x1 = bx1;
        g_status.box_y1 = by1;
        g_status.box_x2 = bx2;
        g_status.box_y2 = by2;
        g_status.frame_w = w;
        g_status.frame_h = h;
        g_status.score = score;
        g_status.fps = smooth_fps;
        g_status.infer_ms = infer_ms;
        g_status.cmd_head = cmd_head_out;
        g_status.cmd_pitch = cmd_pitch_out;
        g_status.cmd_vyaw = cmd_vyaw_out;
        g_status.frames_processed++;
        if (found) {
            g_status.faces_found++;
        }
        portEXIT_CRITICAL(&g_cfg_mux);

        vTaskDelay(pdMS_TO_TICKS(cfg.loop_delay_ms));
    }

    HoverClearDriveCommand(HOVER_DRIVE_SRC_TRACK);
    if (model) {
        delete model;
        model = nullptr;
    }
    if (work_buf) {
        heap_caps_free(work_buf);
        work_buf = nullptr;
    }
    g_running.store(false, std::memory_order_release);
    g_task_handle = nullptr;
    vTaskDelete(nullptr);
}
#endif  // CONFIG_HOVER_ENABLE_FACE_TRACKING

}  // namespace

bool hover_face_track_start() {
#if !CONFIG_HOVER_ENABLE_FACE_TRACKING
    return false;
#else
    if (g_running.load(std::memory_order_acquire)) {
        return true;
    }

    HoverFaceTrackConfig cfg;
    load_config_nvs(cfg);
    apply_camera_orientation(cfg);

    if (!g_frame_mutex) {
        g_frame_mutex = xSemaphoreCreateMutex();
    }

    portENTER_CRITICAL(&g_cfg_mux);
    g_cfg = cfg;
    g_status = HoverFaceTrackStatus{};
    g_status.initialized = true;
    g_status.enabled = cfg.enabled;
    g_status.wake_to_look = cfg.wake_to_look;
    g_status.camera_ok = (esp_camera_sensor_get() != nullptr);
    portEXIT_CRITICAL(&g_cfg_mux);

    g_stop_req.store(false, std::memory_order_release);
    g_running.store(true, std::memory_order_release);

    // Place large task stack in PSRAM and StaticTask_t TCB in internal RAM (required by FreeRTOS)
    if (!g_task_stack) {
        g_task_stack = static_cast<StackType_t*>(
            heap_caps_malloc(kTaskStackBytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
    }
    if (!g_task_tcb) {
        g_task_tcb = static_cast<StaticTask_t*>(
            heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
    }

    if (g_task_stack && g_task_tcb) {
        g_task_handle = xTaskCreateStaticPinnedToCore(
            face_track_task, "face_track",
            kTaskStackBytes / sizeof(StackType_t),
            nullptr, 3, g_task_stack, g_task_tcb, 1);
    } else {
        BaseType_t ok = xTaskCreatePinnedToCore(
            face_track_task, "face_track",
            8192, nullptr, 3, &g_task_handle, 1);
        if (ok != pdPASS) {
            g_task_handle = nullptr;
        }
    }

    if (!g_task_handle) {
        ESP_LOGE(TAG, "Failed to create face_track task");
        g_running.store(false, std::memory_order_release);
        return false;
    }

    ESP_LOGW(TAG, "Face tracking service ready (enabled=%d, camera=%d)",
             cfg.enabled ? 1 : 0, (esp_camera_sensor_get() != nullptr) ? 1 : 0);
    return true;
#endif
}

void hover_face_track_stop() {
#if CONFIG_HOVER_ENABLE_FACE_TRACKING
    g_stop_req.store(true, std::memory_order_release);
    HoverClearDriveCommand(HOVER_DRIVE_SRC_TRACK);
#endif
}

bool hover_face_track_is_running() {
    return g_running.load(std::memory_order_acquire);
}

void hover_face_track_set_enabled(bool enable, bool save_to_nvs) {
    HoverFaceTrackConfig cfg = hover_face_track_get_config();
    cfg.enabled = enable;
    hover_face_track_set_config(cfg, save_to_nvs);
}

bool hover_face_track_is_enabled() {
    portENTER_CRITICAL(&g_cfg_mux);
    bool en = g_cfg.enabled;
    portEXIT_CRITICAL(&g_cfg_mux);
    return en;
}

HoverFaceTrackConfig hover_face_track_get_config() {
    portENTER_CRITICAL(&g_cfg_mux);
    HoverFaceTrackConfig copy = g_cfg;
    portEXIT_CRITICAL(&g_cfg_mux);
    return copy;
}

void hover_face_track_set_config(const HoverFaceTrackConfig& cfg, bool save_to_nvs) {
    HoverFaceTrackConfig clean = cfg;
    sanitize_config(clean);

    portENTER_CRITICAL(&g_cfg_mux);
    g_cfg = clean;
    g_status.enabled = clean.enabled;
    g_status.wake_to_look = clean.wake_to_look;
    portEXIT_CRITICAL(&g_cfg_mux);

    g_cfg_dirty.store(true, std::memory_order_release);
    apply_camera_orientation(clean);

    if (!clean.enabled && !clean.wake_to_look) {
        HoverClearDriveCommand(HOVER_DRIVE_SRC_TRACK);
    }
    if (save_to_nvs) {
        save_config_nvs(clean);
    }
}

HoverFaceTrackStatus hover_face_track_get_status() {
    portENTER_CRITICAL(&g_cfg_mux);
    HoverFaceTrackStatus copy = g_status;
    portEXIT_CRITICAL(&g_cfg_mux);
    return copy;
}

bool hover_face_track_capture_jpeg(uint8_t** out_buf, size_t* out_len, uint8_t quality) {
    if (!out_buf || !out_len) return false;
    *out_buf = nullptr;
    *out_len = 0;

    if (esp_camera_sensor_get() == nullptr) {
        return false;
    }

    const HoverFaceTrackConfig cfg = hover_face_track_get_config();
    uint8_t* raw_copy = nullptr;
    size_t raw_len = 0;
    uint16_t w = 0, h = 0;
    bool got_frame = false;

    // Prefer the latest frame captured by the tracking loop if fresh (<1s old)
    const int64_t now_us = esp_timer_get_time();
    if (g_frame_mutex && xSemaphoreTake(g_frame_mutex, pdMS_TO_TICKS(20)) == pdTRUE) {
        if (g_snap_buf && g_snap_w > 0 && g_snap_h > 0 && (now_us - g_snap_ts_us) < 1000000LL) {
            raw_len = static_cast<size_t>(g_snap_w) * g_snap_h * 2;
            raw_copy = static_cast<uint8_t*>(heap_caps_malloc(raw_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (raw_copy) {
                memcpy(raw_copy, g_snap_buf, raw_len);
                w = g_snap_w;
                h = g_snap_h;
                got_frame = true;
            }
        }
        xSemaphoreGive(g_frame_mutex);
    }

    // Otherwise grab a fresh frame directly from the camera driver
    if (!got_frame) {
        apply_camera_orientation(cfg);
        camera_fb_t* fb = esp_camera_fb_get();
        if (!fb) {
            return false;
        }
        if (fb->format == PIXFORMAT_RGB565 && fb->len >= static_cast<size_t>(fb->width) * fb->height * 2) {
            w = static_cast<uint16_t>(fb->width);
            h = static_cast<uint16_t>(fb->height);
            raw_len = static_cast<size_t>(w) * h * 2;
            raw_copy = static_cast<uint8_t*>(heap_caps_malloc(raw_len, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
            if (raw_copy) {
                memcpy(raw_copy, fb->buf, raw_len);
                got_frame = true;
            }
        }
        esp_camera_fb_return(fb);
    }

    if (!got_frame || !raw_copy) {
        if (raw_copy) heap_caps_free(raw_copy);
        return false;
    }

    // Convert RGB565BE -> RGB565LE when camera outputs big-endian (default DVP)
    if (!cfg.cam_swap_bytes) {
        uint16_t* px = reinterpret_cast<uint16_t*>(raw_copy);
        const size_t n = raw_len / 2;
        for (size_t i = 0; i < n; ++i) {
            px[i] = __builtin_bswap16(px[i]);
        }
    }

    bool ok = image_to_jpeg(raw_copy, raw_len, w, h, V4L2_PIX_FMT_RGB565, quality, out_buf, out_len);
    heap_caps_free(raw_copy);
    return ok && (*out_buf != nullptr) && (*out_len > 0);
}
