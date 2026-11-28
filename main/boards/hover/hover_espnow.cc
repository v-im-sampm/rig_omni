#include "hover_espnow.h"
#include "robot.h"
#include "imu.h"
#include "motor.h"
#include "application.h"
#include "board.h"
#include "settings.h"
#include "assets/lang_config.h"

#if CONFIG_USE_WYOMING_PROTOCOL
#include "wyoming_protocol.h"
#endif

#include <esp_heap_caps.h>
#include <esp_idf_version.h>
#include <esp_log.h>
#include <esp_now.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>

#define TAG "HoverEspNow"

using namespace forgevolt;

namespace {

constexpr uint32_t kLinkTaskPeriodMs    = 50;
constexpr uint32_t kPairingIntervalMs   = 250;
constexpr uint32_t kHeartbeatIntervalMs = 200;
constexpr uint32_t kControlStaleMs      = 300;
constexpr const char* kRobotPeerName    = "RIG-Hover";

uint32_t NowMs() {
    return static_cast<uint32_t>(esp_timer_get_time() / 1000ULL);
}

uint64_t MacToU64(const uint8_t mac[6]) {
    uint64_t v = 0;
    for (int i = 0; i < 6; ++i) {
        v = (v << 8) | mac[i];
    }
    return v;
}

void CopyCStringFixed(char* dst, size_t dst_size, const char* src) {
    if (!dst || dst_size == 0) return;
    std::memset(dst, 0, dst_size);
    if (!src) return;
    std::snprintf(dst, dst_size, "%s", src);
}

void CopyWireName(char* dst, size_t dst_size, const char* wire, size_t wire_len) {
    if (!dst || dst_size == 0) return;
    size_t n = std::min(wire_len, dst_size - 1);
    std::memcpy(dst, wire, n);
    dst[n] = '\0';
}

int16_t ClampAxis(int16_t v) {
    return std::clamp(v, static_cast<int16_t>(cJoystickMin), static_cast<int16_t>(cJoystickMax));
}

float SanitizeAngle(float a) {
    if (!std::isfinite(a)) return 0.0f;
    return std::clamp(a, cIMUAngleMin, cIMUAngleMax);
}

float ApplyDeadzone(int16_t raw, int deadzone) {
    int mag = std::abs(static_cast<int>(raw));
    if (mag <= deadzone) return 0.0f;
    float norm = static_cast<float>(mag - deadzone) / static_cast<float>(cJoystickMax - deadzone);
    return (raw >= 0) ? norm : -norm;
}

class HoverEspNowReceiver {
public:
    HoverEspNowReceiver() {
        peer_mutex_ = xSemaphoreCreateMutex();
        data_mutex_ = xSemaphoreCreateMutex();
        LoadConfigFromNvs();
    }

    ~HoverEspNowReceiver() {
        Stop();
        if (peer_mutex_) vSemaphoreDelete(peer_mutex_);
        if (data_mutex_) vSemaphoreDelete(data_mutex_);
    }

    bool Start() {
        if (running_.load()) {
            return true;
        }
        if (!peer_mutex_ || !data_mutex_) {
            ESP_LOGE(TAG, "Mutexes not created");
            return false;
        }

        // Ensure Wi-Fi driver is in STA or APSTA mode and awake for ESP-NOW.
        wifi_mode_t mode = WIFI_MODE_NULL;
        if (esp_wifi_get_mode(&mode) != ESP_OK || mode == WIFI_MODE_NULL) {
            ESP_LOGW(TAG, "Wi-Fi not started yet; deferring ESP-NOW init");
            return false;
        }

        // Disable Wi-Fi modem sleep so broadcast pairing & 20 Hz control frames are not dropped
        esp_wifi_set_ps(WIFI_PS_NONE);

        esp_err_t err = esp_now_init();
        if (err != ESP_OK && err != ESP_ERR_ESPNOW_EXIST) {
            ESP_LOGE(TAG, "esp_now_init failed: %s", esp_err_to_name(err));
            return false;
        }

        // Register persistent broadcast peer on channel 0 (follows active STA channel)
        if (!esp_now_is_peer_exist(cBroadcastAddress)) {
            esp_now_peer_info_t bcast = {};
            std::memcpy(bcast.peer_addr, cBroadcastAddress, 6);
            bcast.channel = 0;  // 0 = use current Wi-Fi channel (STA-coexistence safe)
            bcast.ifidx = WIFI_IF_STA;
            bcast.encrypt = false;
            esp_now_add_peer(&bcast);
        }

        instance_ = this;
        esp_now_register_recv_cb(OnRecvStatic);
        esp_now_register_send_cb(OnSendStatic);

        initialized_ = true;
        running_ = true;

        constexpr size_t kLinkStackSize = 4096;
        if (!link_task_stack_) {
            link_task_stack_ = static_cast<StackType_t*>(
                heap_caps_malloc(kLinkStackSize, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
        }
        if (!link_task_tcb_) {
            link_task_tcb_ = static_cast<StaticTask_t*>(
                heap_caps_malloc(sizeof(StaticTask_t), MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT));
        }
        if (link_task_stack_ && link_task_tcb_) {
            link_task_ = xTaskCreateStaticPinnedToCore(
                LinkTaskStatic, "espnow_link", kLinkStackSize, this, 4,
                link_task_stack_, link_task_tcb_, 0);
            if (link_task_ == nullptr) {
                ESP_LOGE(TAG, "Failed to create static espnow_link task");
                running_ = false;
                return false;
            }
        } else {
            BaseType_t ok = xTaskCreatePinnedToCore(
                LinkTaskStatic, "espnow_link", kLinkStackSize, this, 4, &link_task_, 0);
            if (ok != pdPASS) {
                ESP_LOGE(TAG, "Failed to create espnow_link task");
                running_ = false;
                return false;
            }
        }

        uint8_t ch = 0;
        wifi_second_chan_t ch2 = WIFI_SECOND_CHAN_NONE;
        esp_wifi_get_channel(&ch, &ch2);
        ESP_LOGW(TAG, "ForgeVolt ESP-NOW receiver started (RCProtocol v%d, Wi-Fi ch=%u)",
                 cAppProtocolVersion, ch);
        return true;
    }

    void Stop() {
        if (!running_.exchange(false)) {
            return;
        }
        for (int i = 0; i < 20 && link_task_ != nullptr; ++i) {
            vTaskDelay(pdMS_TO_TICKS(20));
        }
        HoverClearDriveCommand(HOVER_DRIVE_SRC_ESPNOW);
        if (initialized_) {
            esp_now_unregister_recv_cb();
            esp_now_unregister_send_cb();
            esp_now_deinit();
            initialized_ = false;
        }
        if (instance_ == this) {
            instance_ = nullptr;
        }
        if (link_task_stack_) {
            heap_caps_free(link_task_stack_);
            link_task_stack_ = nullptr;
        }
        if (link_task_tcb_) {
            heap_caps_free(link_task_tcb_);
            link_task_tcb_ = nullptr;
        }
    }

    bool IsRunning() const { return running_.load(); }

    HoverEspNowConfig GetConfig() const {
        xSemaphoreTake(data_mutex_, portMAX_DELAY);
        HoverEspNowConfig copy = config_;
        xSemaphoreGive(data_mutex_);
        return copy;
    }

    void SetConfig(const HoverEspNowConfig& cfg, bool save_to_nvs) {
        HoverEspNowConfig clean = cfg;
        clean.deadzone = std::clamp(clean.deadzone, 0, 400);
        clean.slow_scale = std::clamp(clean.slow_scale, 0.1f, 1.0f);
        clean.head_sensitivity = std::clamp(clean.head_sensitivity, 0.1f, 3.0f);
        clean.imu_tilt_gain = std::clamp(clean.imu_tilt_gain, 0.2f, 5.0f);
        clean.offline_channel = std::clamp(clean.offline_channel, 1, 13);

        xSemaphoreTake(data_mutex_, portMAX_DELAY);
        config_ = clean;
        xSemaphoreGive(data_mutex_);

        if (!clean.enabled) {
            HoverClearDriveCommand(HOVER_DRIVE_SRC_ESPNOW);
        }
        if (save_to_nvs) {
            SaveConfigToNvs(clean);
        }
    }

    HoverEspNowStatus GetStatus() const {
        HoverEspNowStatus st;
        st.initialized = initialized_.load();

        uint8_t ch = 0;
        wifi_second_chan_t ch2 = WIFI_SECOND_CHAN_NONE;
        if (esp_wifi_get_channel(&ch, &ch2) == ESP_OK) {
            st.wifi_channel = ch;
        }

        xSemaphoreTake(peer_mutex_, portMAX_DELAY);
        st.paired = has_peer_;
        if (has_peer_) {
            std::memcpy(st.peer_mac, peer_mac_, 6);
            st.peer_name = peer_name_;
            st.transmitter_type = transmitter_type_;
        }
        xSemaphoreGive(peer_mutex_);

        xSemaphoreTake(data_mutex_, portMAX_DELAY);
        st.enabled = config_.enabled;
        st.rx_packets = rx_packets_;
        st.tx_telemetry = tx_telemetry_;
        uint32_t last_ms = last_ctrl_ms_.load();
        st.age_ms = (last_ms > 0) ? (NowMs() - last_ms) : 0;
        st.lx = latest_rx_.joyLX;
        st.ly = latest_rx_.joyLY;
        st.lz = latest_rx_.joyLZ;
        st.rx = latest_rx_.joyRX;
        st.ry = latest_rx_.joyRY;
        st.rz = latest_rx_.joyRZ;
        st.joy_l_btn = (latest_rx_.joyLBtn != 0);
        st.joy_r_btn = (latest_rx_.joyRBtn != 0);
        st.sw1 = (latest_rx_.switch1 != 0);
        st.sw2 = (latest_rx_.switch2 != 0);
        st.sw3 = (latest_rx_.switch3 != 0);
        st.sw4 = (latest_rx_.switch4 != 0);
        st.angle_x = latest_rx_.angleX;
        st.angle_y = latest_rx_.angleY;
        xSemaphoreGive(data_mutex_);

        return st;
    }

private:
    static HoverEspNowReceiver* instance_;

    void LoadConfigFromNvs() {
        Settings settings("hover_rc", false);
        config_.enabled = settings.GetBool("enabled", true);
        config_.deadzone = settings.GetInt("deadzone", 60);
        config_.slow_scale = settings.GetInt("slow_pct", 55) / 100.0f;
        config_.head_sensitivity = settings.GetInt("head_sens", 100) / 100.0f;
        config_.imu_tilt_gain = settings.GetInt("imu_gain", 160) / 100.0f;
        config_.invert_drive = settings.GetBool("inv_drv", false);
        config_.invert_turn = settings.GetBool("inv_trn", false);
        config_.invert_head = settings.GetBool("inv_hd", false);
        config_.offline_channel = settings.GetInt("off_ch", 1);
    }

    void SaveConfigToNvs(const HoverEspNowConfig& cfg) {
        Settings settings("hover_rc", true);
        settings.SetBool("enabled", cfg.enabled);
        settings.SetInt("deadzone", cfg.deadzone);
        settings.SetInt("slow_pct", static_cast<int>(cfg.slow_scale * 100.0f));
        settings.SetInt("head_sens", static_cast<int>(cfg.head_sensitivity * 100.0f));
        settings.SetInt("imu_gain", static_cast<int>(cfg.imu_tilt_gain * 100.0f));
        settings.SetBool("inv_drv", cfg.invert_drive);
        settings.SetBool("inv_trn", cfg.invert_turn);
        settings.SetBool("inv_hd", cfg.invert_head);
        settings.SetInt("off_ch", cfg.offline_channel);
    }

    static void OnRecvStatic(const esp_now_recv_info_t* info, const uint8_t* data, int len) {
        if (instance_ && info && data && len >= 2) {
            instance_->OnRecv(info->src_addr, data, static_cast<size_t>(len));
        }
    }

#if ESP_IDF_VERSION >= ESP_IDF_VERSION_VAL(5, 5, 0)
    static void OnSendStatic(const esp_now_send_info_t* /*tx_info*/, esp_now_send_status_t /*status*/) {}
#else
    static void OnSendStatic(const uint8_t* /*mac_addr*/, esp_now_send_status_t /*status*/) {}
#endif

    void OnRecv(const uint8_t src[6], const uint8_t* data, size_t len) {
        const uint8_t msg_type = data[0];
        const uint8_t version = data[1];

        if (msg_type == ePairingResponse) {
            if (version != cLinkProtocolVersion || len != sizeof(PairingResponseData)) {
                return;
            }
            PairingResponseData pr;
            std::memcpy(&pr, data, sizeof(pr));
            HandlePairingResponse(pr, src);
            return;
        }

        if (msg_type == eTransmitter) {
            // Only accept frames from our paired peer
            if (!IsFromPairedPeer(src)) {
                return;
            }
            if (version != cAppProtocolVersion || len != sizeof(TransmitterData)) {
                return;
            }
            TransmitterData td;
            std::memcpy(&td, data, sizeof(td));
            HandleTransmitterData(td);
        }
    }

    bool IsFromPairedPeer(const uint8_t src[6]) {
        uint64_t id = MacToU64(src);
        xSemaphoreTake(peer_mutex_, portMAX_DELAY);
        bool match = has_peer_ && (peer_id_ == id);
        if (match) {
            last_peer_msg_ms_ = NowMs();
        }
        xSemaphoreGive(peer_mutex_);
        return match;
    }

    void HandlePairingResponse(const PairingResponseData& pr, const uint8_t src[6]) {
        uint64_t id = MacToU64(src);
        xSemaphoreTake(peer_mutex_, portMAX_DELAY);
        if (has_peer_) {
            if (peer_id_ == id) {
                last_peer_msg_ms_ = NowMs();
            }
            xSemaphoreGive(peer_mutex_);
            return;
        }

        esp_now_del_peer(src);
        esp_now_peer_info_t pi = {};
        std::memcpy(pi.peer_addr, src, 6);
        pi.channel = 0;  // Follow active STA channel
        pi.ifidx = WIFI_IF_STA;
        pi.encrypt = false;
        if (esp_now_add_peer(&pi) != ESP_OK) {
            xSemaphoreGive(peer_mutex_);
            ESP_LOGW(TAG, "Failed to register paired transmitter peer");
            return;
        }

        has_peer_ = true;
        peer_id_ = id;
        std::memcpy(peer_mac_, src, 6);
        transmitter_type_ = static_cast<EDeviceType>(pr.device);
        char name_buf[cNameLen + 1];
        CopyWireName(name_buf, sizeof(name_buf), pr.name, cNameLen);
        peer_name_ = name_buf;
        last_peer_msg_ms_ = NowMs();
        xSemaphoreGive(peer_mutex_);

        ESP_LOGW(TAG, "Paired with ForgeVolt Transmitter '%s' (type=%d, MAC=%02X:%02X:%02X:%02X:%02X:%02X)",
                 name_buf, static_cast<int>(pr.device),
                 src[0], src[1], src[2], src[3], src[4], src[5]);
    }

    void HandleTransmitterData(TransmitterData& td) {
        td.joyLX = ClampAxis(td.joyLX);
        td.joyLY = ClampAxis(td.joyLY);
        td.joyLZ = ClampAxis(td.joyLZ);
        td.joyRX = ClampAxis(td.joyRX);
        td.joyRY = ClampAxis(td.joyRY);
        td.joyRZ = ClampAxis(td.joyRZ);
        td.angleX = SanitizeAngle(td.angleX);
        td.angleY = SanitizeAngle(td.angleY);

        xSemaphoreTake(data_mutex_, portMAX_DELAY);
        latest_rx_ = td;
        btn_l_edge_ |= (td.joyLBtn != 0);
        btn_r_edge_ |= (td.joyRBtn != 0);
        rx_packets_++;
        has_new_ctrl_ = true;
        last_ctrl_ms_.store(NowMs());
        xSemaphoreGive(data_mutex_);
    }

    void ApplyControlStep() {
        HoverEspNowConfig cfg;
        TransmitterData td;
        bool has_new = false;
        bool btn_l = false;
        bool btn_r = false;
        EDeviceType tx_type = eUndefined;

        xSemaphoreTake(peer_mutex_, portMAX_DELAY);
        bool paired = has_peer_;
        tx_type = transmitter_type_;
        xSemaphoreGive(peer_mutex_);

        xSemaphoreTake(data_mutex_, portMAX_DELAY);
        cfg = config_;
        td = latest_rx_;
        has_new = has_new_ctrl_;
        has_new_ctrl_ = false;
        btn_l = btn_l_edge_;
        btn_r = btn_r_edge_;
        btn_l_edge_ = false;
        btn_r_edge_ = false;
        xSemaphoreGive(data_mutex_);

        if (!cfg.enabled || !paired) {
            if (was_paired_) {
                HoverClearDriveCommand(HOVER_DRIVE_SRC_ESPNOW);
                was_paired_ = false;
                rc_driving_ = false;
            }
            return;
        }
        was_paired_ = true;

        // Staleness watchdog shorter than peer timeout: stop motion during brief dropouts
        uint32_t last_ms = last_ctrl_ms_.load();
        if (last_ms == 0 || (NowMs() - last_ms > kControlStaleMs)) {
            if (rc_driving_) {
                HoverClearDriveCommand(HOVER_DRIVE_SRC_ESPNOW);
                rc_driving_ = false;
            }
            return;
        }

        if (!has_new) {
            return;
        }

        // Switch 1 is reserved for transmitter menu; transmitter zeroes axes while menu is open
        if (td.switch1 != 0) {
            if (rc_driving_) {
                HoverClearDriveCommand(HOVER_DRIVE_SRC_ESPNOW);
                rc_driving_ = false;
            }
            return;
        }

        // Switch 2: Car (0) vs Gimbal (1) — apply on toggle change so Web UI can still switch too
        bool sw2 = (td.switch2 != 0);
        if (!sw_initialized_) {
            last_sw2_ = sw2;
            sw_initialized_ = true;
        } else if (sw2 != last_sw2_) {
            last_sw2_ = sw2;
            SetControlMode(sw2 ? 1 : 0);
        }

        const bool imu_tilt_mode = (td.switch3 != 0);
        const bool turbo_mode = (td.switch4 != 0);
        const float speed_mult = turbo_mode ? 1.0f : cfg.slow_scale;
        const auto& tune = GetHoverTuning();

        // Turn axis matches forgevolt/Hexapod convention: LZ twist on 1-joy, RX on 2-joy
        const int16_t raw_turn = (tx_type == eTransmitter1Joy) ? td.joyLZ : td.joyRX;

        float drive_norm = ApplyDeadzone(td.joyLY, cfg.deadzone);
        float turn_norm  = ApplyDeadzone(raw_turn, cfg.deadzone);
        float head_norm  = ApplyDeadzone(td.joyLX, cfg.deadzone);

        if (cfg.invert_drive) drive_norm = -drive_norm;
        if (cfg.invert_turn)  turn_norm  = -turn_norm;
        if (cfg.invert_head)  head_norm  = -head_norm;

        if (control_mode == 1) {
            // Gimbal mode: LY (or transmitter IMU angleY) controls gimbal pitch; LX (or angleX) controls head
            if (rc_driving_) {
                HoverClearDriveCommand(HOVER_DRIVE_SRC_ESPNOW);
                rc_driving_ = false;
            }
            if (imu_tilt_mode) {
                float pitch_cmd = Clip(td.angleY * cfg.imu_tilt_gain, -45.0f, 45.0f);
                SetGimbalPitch(pitch_cmd, false);
                float head_cmd = Clip(td.angleX * cfg.imu_tilt_gain * cfg.head_sensitivity,
                                      tune.head_min_deg, tune.head_max_deg);
                target_head_pos = head_cmd;
            } else {
                if (fabsf(drive_norm) > 0.0f) {
                    SetGimbalPitch(drive_norm * 45.0f, false);
                }
                if (fabsf(head_norm) > 0.0f) {
                    float max_span = fmaxf(fabsf(tune.head_min_deg), fabsf(tune.head_max_deg));
                    target_head_pos = Clip(-head_norm * max_span * cfg.head_sensitivity,
                                           tune.head_min_deg, tune.head_max_deg);
                }
            }
        } else {
            // Balancing Car mode: only claim drive priority when sticks leave deadzone so idle RC doesn't block Web UI
            float cmd_vx = drive_norm * tune.max_drive_vx * speed_mult;
            float cmd_vyaw = -turn_norm * tune.max_drive_vyaw * speed_mult;
            if (fabsf(drive_norm) > 0.0f || fabsf(turn_norm) > 0.0f) {
                HoverSetDriveCommand(HOVER_DRIVE_SRC_ESPNOW, cmd_vx, cmd_vyaw);
                rc_driving_ = true;
            } else if (rc_driving_) {
                HoverClearDriveCommand(HOVER_DRIVE_SRC_ESPNOW);
                rc_driving_ = false;
            }

            // Head pan via transmitter IMU tilt (when Switch 3 ON) or Left Stick X
            if (imu_tilt_mode) {
                float dir = cfg.invert_head ? -1.0f : 1.0f;
                target_head_pos = Clip(dir * td.angleX * cfg.imu_tilt_gain * cfg.head_sensitivity,
                                       tune.head_min_deg, tune.head_max_deg);
            } else if (fabsf(head_norm) > 0.0f) {
                float max_span = fmaxf(fabsf(tune.head_min_deg), fabsf(tune.head_max_deg));
                target_head_pos = Clip(-head_norm * max_span * cfg.head_sensitivity,
                                       tune.head_min_deg, tune.head_max_deg);
            }
        }

        // Left Joystick Button: Center head (and gimbal pitch) + clear E-Stop if set
        if (btn_l) {
            if (HoverIsEStop()) {
                HoverSetEStop(false);
            }
            HoverSetHeadSweep(false);
            target_head_pos = 0.0f;
            if (control_mode == 1) {
                SetGimbalPitch(0.0f, false);
            }
            ESP_LOGI(TAG, "ESP-NOW BtnL: Centered head");
        }

        // Right Joystick Button: Trigger Home Assistant Wyoming voice listening (or 360 spin if HA offline)
        if (btn_r) {
#if CONFIG_USE_WYOMING_PROTOCOL
            auto* wy = WyomingProtocol::GetActiveInstance();
            if (wy && wy->IsSatelliteRunning()) {
                wy->TriggerListen();
                ESP_LOGI(TAG, "ESP-NOW BtnR: Triggered Home Assistant Wyoming listen");
            } else {
                stable_yaw += 360.0f;
                yaw_ctrl_time = static_cast<float>(esp_timer_get_time() / 1000.0);
                ESP_LOGI(TAG, "ESP-NOW BtnR: Spin 360 (HA offline)");
            }
#else
            stable_yaw += 360.0f;
            yaw_ctrl_time = static_cast<float>(esp_timer_get_time() / 1000.0);
#endif
        }
    }

    void RemoveLostPeer() {
        bool removed = false;
        uint8_t lost_mac[6] = {};

        xSemaphoreTake(peer_mutex_, portMAX_DELAY);
        const uint32_t now = NowMs();
        if (has_peer_ && (now - last_peer_msg_ms_ > cPeerTimeoutMs)) {
            std::memcpy(lost_mac, peer_mac_, 6);
            esp_now_del_peer(peer_mac_);
            has_peer_ = false;
            peer_id_ = 0;
            peer_name_.clear();
            transmitter_type_ = eUndefined;
            removed = true;
        }
        xSemaphoreGive(peer_mutex_);

        if (removed) {
            sw_initialized_ = false;
            HoverClearDriveCommand(HOVER_DRIVE_SRC_ESPNOW);
            ESP_LOGW(TAG, "Transmitter peer %02X:%02X:%02X:%02X:%02X:%02X timed out",
                     lost_mac[0], lost_mac[1], lost_mac[2], lost_mac[3], lost_mac[4], lost_mac[5]);
        }
    }

    void SendPairingBroadcast() {
        PairingRequestData req;
        req.device = eBalancingCube;
        CopyCStringFixed(req.name, sizeof(req.name), kRobotPeerName);
        esp_now_send(cBroadcastAddress, reinterpret_cast<const uint8_t*>(&req), sizeof(req));
    }

    void SendTelemetryHeartbeat() {
        uint8_t dest[6] = {};
        xSemaphoreTake(peer_mutex_, portMAX_DELAY);
        bool paired = has_peer_;
        if (paired) {
            std::memcpy(dest, peer_mac_, 6);
        }
        xSemaphoreGive(peer_mutex_);
        if (!paired) {
            return;
        }

        TelemetryData td;
        // Switch labels shown on ForgeVolt Transmitter TFT
        CopyCStringFixed(td.switchLabels[0], cLabelLen, "Menu");
        CopyCStringFixed(td.switchLabels[1], cLabelLen, control_mode ? "Gimbal" : "Balance");
        CopyCStringFixed(td.switchLabels[2], cLabelLen, "IMU Tilt");
        CopyCStringFixed(td.switchLabels[3], cLabelLen, "Turbo");

        // Button labels
        CopyCStringFixed(td.btnLabels[0], cLabelLen, "Center Head");
#if CONFIG_USE_WYOMING_PROTOCOL
        auto* wy = WyomingProtocol::GetActiveInstance();
        CopyCStringFixed(td.btnLabels[1], cLabelLen,
                         (wy && wy->IsSatelliteRunning()) ? "HA Assist" : "Spin 360");
#else
        CopyCStringFixed(td.btnLabels[1], cLabelLen, "Spin 360");
#endif

        // 4 live telemetry label/value pairs
        const char* mode_val = "FALL";
        if (HoverIsEStop()) {
            mode_val = "E-STOP";
        } else if (control_mode == 1) {
            mode_val = "GIMBAL";
        } else if (robot_state == 1) {
            mode_val = "BALANCING";
        }
        CopyCStringFixed(td.messages[0][0], cLabelLen, "State:");
        CopyCStringFixed(td.messages[0][1], cLabelLen, mode_val);

        char buf[16];
        std::snprintf(buf, sizeof(buf), "%.1f deg", pitch);
        CopyCStringFixed(td.messages[1][0], cLabelLen, "Pitch:");
        CopyCStringFixed(td.messages[1][1], cLabelLen, buf);

        std::snprintf(buf, sizeof(buf), "%.1f deg", q_head);
        CopyCStringFixed(td.messages[2][0], cLabelLen, "Head:");
        CopyCStringFixed(td.messages[2][1], cLabelLen, buf);

        int batt_pct = 0;
        bool chg = false, dis = false;
        if (Board::GetInstance().GetBatteryLevel(batt_pct, chg, dis)) {
            std::snprintf(buf, sizeof(buf), "%.1fV %d%%", servo_voltage, batt_pct);
        } else {
            std::snprintf(buf, sizeof(buf), "%.1fV", servo_voltage);
        }
        CopyCStringFixed(td.messages[3][0], cLabelLen, "Batt:");
        CopyCStringFixed(td.messages[3][1], cLabelLen, buf);

        if (esp_now_send(dest, reinterpret_cast<const uint8_t*>(&td), sizeof(td)) == ESP_OK) {
            xSemaphoreTake(data_mutex_, portMAX_DELAY);
            tx_telemetry_++;
            xSemaphoreGive(data_mutex_);
        }
    }

    static void LinkTaskStatic(void* arg) {
        auto* self = static_cast<HoverEspNowReceiver*>(arg);
        self->LinkTask();
        self->link_task_ = nullptr;
        vTaskDelete(nullptr);
    }

    void LinkTask() {
        uint32_t last_pair_ms = 0;
        uint32_t last_hb_ms = 0;

        while (running_.load()) {
            const uint32_t now = NowMs();
            RemoveLostPeer();
            ApplyControlStep();

            bool enabled = true;
            xSemaphoreTake(data_mutex_, portMAX_DELAY);
            enabled = config_.enabled;
            xSemaphoreGive(data_mutex_);

            if (enabled) {
                xSemaphoreTake(peer_mutex_, portMAX_DELAY);
                bool paired = has_peer_;
                xSemaphoreGive(peer_mutex_);

                if (!paired) {
                    if (now - last_pair_ms >= kPairingIntervalMs) {
                        last_pair_ms = now;
                        SendPairingBroadcast();
                    }
                } else {
                    if (now - last_hb_ms >= kHeartbeatIntervalMs) {
                        last_hb_ms = now;
                        SendTelemetryHeartbeat();
                    }
                }
            }

            vTaskDelay(pdMS_TO_TICKS(kLinkTaskPeriodMs));
        }
    }

    SemaphoreHandle_t peer_mutex_ = nullptr;
    SemaphoreHandle_t data_mutex_ = nullptr;
    TaskHandle_t link_task_ = nullptr;
    StackType_t* link_task_stack_ = nullptr;
    StaticTask_t* link_task_tcb_ = nullptr;

    std::atomic<bool> initialized_{false};
    std::atomic<bool> running_{false};

    // Peer state (peer_mutex_)
    bool has_peer_ = false;
    uint64_t peer_id_ = 0;
    uint8_t peer_mac_[6] = {};
    EDeviceType transmitter_type_ = eUndefined;
    std::string peer_name_;
    uint32_t last_peer_msg_ms_ = 0;

    // Control & telemetry state (data_mutex_)
    HoverEspNowConfig config_;
    TransmitterData latest_rx_;
    bool has_new_ctrl_ = false;
    bool btn_l_edge_ = false;
    bool btn_r_edge_ = false;
    uint32_t rx_packets_ = 0;
    uint32_t tx_telemetry_ = 0;
    std::atomic<uint32_t> last_ctrl_ms_{0};

    // Edge tracking inside LinkTask
    bool was_paired_ = false;
    bool rc_driving_ = false;
    bool sw_initialized_ = false;
    bool last_sw2_ = false;
};

HoverEspNowReceiver* HoverEspNowReceiver::instance_ = nullptr;

HoverEspNowReceiver& GetReceiver() {
    static HoverEspNowReceiver rx;
    return rx;
}

}  // namespace

bool hover_espnow_start() {
    return GetReceiver().Start();
}

void hover_espnow_stop() {
    GetReceiver().Stop();
}

bool hover_espnow_is_running() {
    return GetReceiver().IsRunning();
}

HoverEspNowStatus hover_espnow_get_status() {
    return GetReceiver().GetStatus();
}

HoverEspNowConfig hover_espnow_get_config() {
    return GetReceiver().GetConfig();
}

void hover_espnow_set_config(const HoverEspNowConfig& cfg, bool save_to_nvs) {
    GetReceiver().SetConfig(cfg, save_to_nvs);
}
