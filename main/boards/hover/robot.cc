#include "robot.h"
#include "em3.h"
#include "lulu_ble.h"
#include "imu.h"
#include <atomic>
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <driver/uart.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <esp_log.h>
#include <esp_flash.h>
#include <esp_heap_caps.h>
#include <esp_system.h>
#include <esp_timer.h>
#include <nvs.h>
#include <nvs_flash.h>
#include "robot_action.h"
#include "application.h"
#include "board.h"
#include "display.h"

#define ROBOT_TAG "ROBOT"

static constexpr uint32_t kTuningMagic = 0x48565432;  // "HVT2"
static constexpr uint16_t kTuningVersion = 1;
static constexpr const char* kTuningNvsNs = "hover_tune";
static constexpr const char* kTuningNvsKey = "cfg";
static constexpr int64_t kDriveTimeoutUs = 400LL * 1000;  // 400ms deadman timeout

float ctrl_vx = 0.0f;
float stable_vx = 0.0f;
float vx = 0.0f;
float vyaw = 0.0f;

float q_head = 0.0f;
float target_head_pos = 0.0f;
float filtered_head_pos = 0.0f;
float active_pitch_ref = 0.0f;
float active_balance_u = 0.0f;

float tor1 = 0.0f;
float tor2 = 0.0f;

PID pid_pos = {0, 0, 60.0f, 0.0f, 0.0f, 0, 0, 0, 0, 1000, 100, 0.0001f, 0, 1000, 0, 1000, 0, 1000};
PID pid_vel = {0, 0, 0.15f, 0.01f, 0.0f, 0, 0, 0, 0, 100, 100, 0.01f, 0, 100, 0, 100, 0, 100};
PID pid_pit = {0, 0, 21.0f, 0.0f, 0.0f, 0, 0, 0, 0, 1000, 0, 0.01f, 0, 1000, 0, 1000, 0, 1000};

float dq_u = 0.0f;
float kd_pit = 2.3f;
float dq_u_max = 60.0f;

int last11Pos = 512;
int last21Pos = 512;
float wheel1_vel = 0.0f;
float wheel2_vel = 0.0f;
float wheek_vx = 0.0f;
float wheel1_x = 0.0f;
float wheel2_x = 0.0f;
float wheel_x = 0.0f;

float imu_zero = -2.0f;
int stable_flag = 0;
float stable_pos = 0.0f;
long stable_time = 0;
float stable_yaw = 0.0f;
float yaw_u = 0.0f;
float k_yaw = 4.0f;
float yaw_ctrl_time = 0.0f;

int rx_index = 0;

float lqr_k[4] = {1300.0f, 5.0f, 25.0f, 0.4f};
int robot_state = 0;
int control_mode = 0;  // 0=Car (Balance), 1=Gimbal
float gimbal_pitch_target = 0.0f;
float gimbal_kp = 36.0f;
float gimbal_kd = 3.6f;
float gimbal_ff = -150.0f;
static bool gimbal_pitch_latched = false;

float lp_vel = 0.7f;
uint8_t isIMUInit = 0;

static HoverTuningConfig g_tuning = {};
static std::atomic<bool> g_estop{false};
static std::atomic<bool> g_head_sweep{false};
static int64_t g_head_sweep_start_us = 0;
static uint8_t g_last_head_torque = 1;
static std::atomic<int> g_estop_head_disable_retries{0};
static std::atomic<bool> g_estop_resume_sync{false};

// Multi-source drive arbitration (Track < Web UI < ESP-NOW)
struct DriveSlot {
    float vx = 0.0f;
    float vyaw = 0.0f;
    int64_t updated_us = 0;
    bool active = false;
};
static portMUX_TYPE g_drive_mux = portMUX_INITIALIZER_UNLOCKED;
static DriveSlot g_drive_slots[HOVER_DRIVE_SRC_COUNT];
static float g_smoothed_vx = 0.0f;
static float g_smoothed_vyaw = 0.0f;
static bool g_was_driving = false;
static bool g_pos_hold_settling = false;
static int64_t g_pos_brake_start_us = 0;
static int64_t g_pos_settle_since_us = 0;
static int64_t g_last_ctrl_us = 0;

// Simple cascaded PID calculation (used if user switches balance_algo to PID)
static void CalcPid(PID* p) {
    p->fpE = p->fpDes - p->fpFB;
    if (fabsf(p->fpE) < p->fpEMin) {
        p->fpE = 0.0f;
    }
    p->fpUp = Clip(p->fpKp * p->fpE, -p->fpPMax, p->fpPMax);
    p->fpSumE += p->fpE;
    p->fpUi = Clip(p->fpKi * p->fpSumE, -p->fpIMax, p->fpIMax);
    p->fpUd = Clip(p->fpKd * (p->fpE - p->fpPreE), -p->fpDMax, p->fpDMax);
    p->fpPreE = p->fpE;
    p->fpU = Clip(p->fpUp + p->fpUi + p->fpUd, -p->fpUMax, p->fpUMax);
}

void HoverTuningLoadDefaults(HoverTuningConfig& cfg) {
    memset(&cfg, 0, sizeof(cfg));
    cfg.magic = kTuningMagic;
    cfg.version = kTuningVersion;

    cfg.balance_algo = 0;  // LQR
    cfg.pos_hold_enable = 1;
    cfg.head_invert = 0;
    cfg.head_torque_enable = 1;

    cfg.lqr_k[0] = 1300.0f;
    cfg.lqr_k[1] = 5.0f;
    cfg.lqr_k[2] = 25.0f;
    cfg.lqr_k[3] = 0.4f;

    cfg.pid_pos_kp = 60.0f;
    cfg.pid_pos_ki = 0.0f;
    cfg.pid_pos_kd = 0.0f;
    cfg.pid_vel_kp = 0.15f;
    cfg.pid_vel_ki = 0.01f;
    cfg.pid_vel_kd = 0.0f;
    cfg.pid_pit_kp = 21.0f;
    cfg.pid_pit_kd = 2.3f;
    cfg.dq_u_max = 60.0f;

    cfg.imu_zero = -2.0f;
    cfg.head_pitch_comp_cos = 1.0f;
    cfg.head_pitch_comp_sin = 0.0f;
    cfg.deadzone_thresh = 20.0f;
    cfg.deadzone_boost = 10.0f;
    cfg.max_balance_torque = 1000.0f;
    cfg.lp_vel = 0.7f;
    cfg.pos_hold_max_err = 0.5f;

    cfg.k_yaw = 4.0f;
    cfg.max_yaw_torque = 80.0f;
    cfg.yaw_hold_timeout_ms = 3000.0f;
    cfg.max_drive_vx = 80.0f;
    cfg.max_drive_vyaw = 120.0f;
    cfg.drive_smooth_alpha = 0.25f;

    cfg.fall_pitch_deg = 60.0f;
    cfg.fall_roll_deg = 40.0f;
    cfg.stand_pitch_deg = 7.0f;
    cfg.stand_roll_deg = 7.0f;
    cfg.fall_hold_ms = 500.0f;
    cfg.stand_hold_ms = 1500.0f;
    cfg.pickup_vel_limit = 350.0f;

    cfg.gimbal_kp = 36.0f;
    cfg.gimbal_kd = 3.6f;
    cfg.gimbal_ff = -150.0f;
    cfg.gimbal_max_torque = 500.0f;
    cfg.gimbal_detent_kp = 1.5f;
    cfg.gimbal_detent_max_torque = 80.0f;

    cfg.head_center_raw = 1500.0f;
    cfg.head_ticks_per_deg = 10.0f;
    cfg.head_speed = 1300;
    cfg.startup_sound_enable = 0;  // Muted by default (configurable in Web UI)
    cfg.head_min_deg = -75.0f;
    cfg.head_max_deg = 75.0f;
    cfg.head_smooth_alpha = 0.35f;
    cfg.head_max_dps = 360.0f;
    cfg.head_turn_look_gain = 0.0f;
}

HoverTuningConfig& GetHoverTuning() {
    return g_tuning;
}

void HoverTuningApply(const HoverTuningConfig& cfg) {
    g_tuning = cfg;
    g_tuning.magic = kTuningMagic;
    g_tuning.version = kTuningVersion;

    // Clamp critical safety bounds
    g_tuning.lp_vel = Clip(g_tuning.lp_vel, 0.0f, 0.98f);
    g_tuning.drive_smooth_alpha = Clip(g_tuning.drive_smooth_alpha, 0.02f, 1.0f);
    g_tuning.max_balance_torque = Clip(g_tuning.max_balance_torque, 50.0f, 1200.0f);
    g_tuning.max_yaw_torque = Clip(g_tuning.max_yaw_torque, 10.0f, 400.0f);
    g_tuning.gimbal_max_torque = Clip(g_tuning.gimbal_max_torque, 50.0f, 800.0f);
    g_tuning.head_center_raw = Clip(g_tuning.head_center_raw, 1000.0f, 2000.0f);
    g_tuning.head_ticks_per_deg = Clip(g_tuning.head_ticks_per_deg, 2.0f, 25.0f);
    if (g_tuning.head_speed < 50) g_tuning.head_speed = 50;
    if (g_tuning.head_speed > 3500) g_tuning.head_speed = 3500;
    g_tuning.head_min_deg = Clip(g_tuning.head_min_deg, -120.0f, 0.0f);
    g_tuning.head_max_deg = Clip(g_tuning.head_max_deg, 0.0f, 120.0f);
    g_tuning.head_smooth_alpha = Clip(g_tuning.head_smooth_alpha, 0.02f, 1.0f);
    g_tuning.head_max_dps = Clip(g_tuning.head_max_dps, 10.0f, 2000.0f);
    g_tuning.head_turn_look_gain = Clip(g_tuning.head_turn_look_gain, -1.5f, 1.5f);

    // Mirror into legacy global variables for full compatibility
    lqr_k[0] = g_tuning.lqr_k[0];
    lqr_k[1] = g_tuning.lqr_k[1];
    lqr_k[2] = g_tuning.lqr_k[2];
    lqr_k[3] = g_tuning.lqr_k[3];

    pid_pos.fpKp = g_tuning.pid_pos_kp;
    pid_pos.fpKi = g_tuning.pid_pos_ki;
    pid_pos.fpKd = g_tuning.pid_pos_kd;
    pid_vel.fpKp = g_tuning.pid_vel_kp;
    pid_vel.fpKi = g_tuning.pid_vel_ki;
    pid_vel.fpKd = g_tuning.pid_vel_kd;
    pid_pit.fpKp = g_tuning.pid_pit_kp;
    pid_pit.fpUMax = g_tuning.max_balance_torque;
    kd_pit = g_tuning.pid_pit_kd;
    dq_u_max = g_tuning.dq_u_max;

    imu_zero = g_tuning.imu_zero;
    lp_vel = g_tuning.lp_vel;
    k_yaw = g_tuning.k_yaw;
    gimbal_kp = g_tuning.gimbal_kp;
    gimbal_kd = g_tuning.gimbal_kd;
    gimbal_ff = g_tuning.gimbal_ff;
}

bool HoverTuningSaveToNvs() {
    // Sync any direct edits to legacy globals back into g_tuning before saving
    g_tuning.lqr_k[0] = lqr_k[0];
    g_tuning.lqr_k[1] = lqr_k[1];
    g_tuning.lqr_k[2] = lqr_k[2];
    g_tuning.lqr_k[3] = lqr_k[3];
    g_tuning.pid_pos_kp = pid_pos.fpKp;
    g_tuning.pid_pos_kd = pid_pos.fpKd;
    g_tuning.pid_vel_kp = pid_vel.fpKp;
    g_tuning.pid_vel_ki = pid_vel.fpKi;
    g_tuning.pid_pit_kp = pid_pit.fpKp;
    g_tuning.pid_pit_kd = kd_pit;
    g_tuning.imu_zero = imu_zero;
    g_tuning.k_yaw = k_yaw;
    g_tuning.lp_vel = lp_vel;
    g_tuning.gimbal_kp = gimbal_kp;
    g_tuning.gimbal_kd = gimbal_kd;
    g_tuning.gimbal_ff = gimbal_ff;

    nvs_handle_t h = 0;
    esp_err_t err = nvs_open(kTuningNvsNs, NVS_READWRITE, &h);
    if (err != ESP_OK) {
        ESP_LOGE(ROBOT_TAG, "Failed to open NVS '%s': %s", kTuningNvsNs, esp_err_to_name(err));
        return false;
    }
    err = nvs_set_blob(h, kTuningNvsKey, &g_tuning, sizeof(g_tuning));
    if (err == ESP_OK) {
        err = nvs_commit(h);
    }
    nvs_close(h);
    if (err == ESP_OK) {
        ESP_LOGW(ROBOT_TAG, "Saved Hover tuning config to NVS");
        return true;
    }
    ESP_LOGE(ROBOT_TAG, "Failed to save Hover tuning config: %s", esp_err_to_name(err));
    return false;
}

bool HoverTuningLoadFromNvs() {
    nvs_handle_t h = 0;
    esp_err_t err = nvs_open(kTuningNvsNs, NVS_READONLY, &h);
    if (err != ESP_OK) {
        return false;
    }
    HoverTuningConfig loaded = {};
    size_t sz = sizeof(loaded);
    err = nvs_get_blob(h, kTuningNvsKey, &loaded, &sz);
    nvs_close(h);

    if (err == ESP_OK && sz == sizeof(loaded) &&
        loaded.magic == kTuningMagic && loaded.version == kTuningVersion) {
        HoverTuningApply(loaded);
        ESP_LOGW(ROBOT_TAG, "Loaded Hover tuning config from NVS (imu_zero=%.2f, LQR=[%.1f,%.2f,%.1f,%.2f])",
                 g_tuning.imu_zero, g_tuning.lqr_k[0], g_tuning.lqr_k[1], g_tuning.lqr_k[2], g_tuning.lqr_k[3]);
        return true;
    }
    return false;
}

void HoverTuningResetDefaults(bool save_to_nvs) {
    HoverTuningConfig def;
    HoverTuningLoadDefaults(def);
    HoverTuningApply(def);
    if (save_to_nvs) {
        HoverTuningSaveToNvs();
    }
}

void HoverSetEStop(bool estop) {
    const bool was_estop = g_estop.exchange(estop, std::memory_order_acq_rel);
    if (estop) {
        portENTER_CRITICAL(&g_drive_mux);
        for (int i = 0; i < HOVER_DRIVE_SRC_COUNT; ++i) {
            g_drive_slots[i].vx = 0.0f;
            g_drive_slots[i].vyaw = 0.0f;
            g_drive_slots[i].active = false;
        }
        portEXIT_CRITICAL(&g_drive_mux);

        robot_state = 0;
        vx = 0.0f;
        vyaw = 0.0f;
        g_smoothed_vx = 0.0f;
        g_smoothed_vyaw = 0.0f;
        g_was_driving = false;
        g_pos_hold_settling = false;
        g_pos_brake_start_us = 0;
        g_pos_settle_since_us = 0;
        tor1 = 0.0f;
        tor2 = 0.0f;
        active_balance_u = 0.0f;
        yaw_u = 0.0f;
        pid_pos.fpSumE = 0.0f;
        pid_vel.fpSumE = 0.0f;
        pid_pit.fpSumE = 0.0f;
        gimbal_pitch_latched = false;
        g_head_sweep.store(false, std::memory_order_release);
        // Send EM3 torque-disable multiple cycles to guarantee shutdown on half-duplex bus
        g_estop_head_disable_retries.store(3, std::memory_order_release);
        ESP_LOGW(ROBOT_TAG, "EMERGENCY STOP ACTIVATED");
    } else if (was_estop) {
        g_estop_head_disable_retries.store(0, std::memory_order_release);
        g_estop_resume_sync.store(true, std::memory_order_release);
        ESP_LOGW(ROBOT_TAG, "Emergency stop cleared");
    }
}

bool HoverIsEStop() {
    return g_estop.load(std::memory_order_acquire);
}

void HoverCapturePitchZero() {
    float new_zero = Clip(pitch, -15.0f, 15.0f);
    imu_zero = new_zero;
    g_tuning.imu_zero = new_zero;
    ESP_LOGW(ROBOT_TAG, "Captured pitch zero: %.2f deg", new_zero);
}

void HoverSetDriveCommand(int source, float cmd_vx, float cmd_vyaw) {
    if (source < 0 || source >= HOVER_DRIVE_SRC_COUNT) return;
    if (g_estop.load(std::memory_order_acquire)) {
        HoverClearDriveCommand(source);
        return;
    }
    const float clipped_vx = Clip(cmd_vx, -g_tuning.max_drive_vx, g_tuning.max_drive_vx);
    const float clipped_vyaw = Clip(cmd_vyaw, -g_tuning.max_drive_vyaw, g_tuning.max_drive_vyaw);
    const int64_t now_us = esp_timer_get_time();
    portENTER_CRITICAL(&g_drive_mux);
    g_drive_slots[source].vx = clipped_vx;
    g_drive_slots[source].vyaw = clipped_vyaw;
    g_drive_slots[source].updated_us = now_us;
    g_drive_slots[source].active = true;
    portEXIT_CRITICAL(&g_drive_mux);
}

void HoverClearDriveCommand(int source) {
    if (source < 0 || source >= HOVER_DRIVE_SRC_COUNT) return;
    portENTER_CRITICAL(&g_drive_mux);
    g_drive_slots[source].vx = 0.0f;
    g_drive_slots[source].vyaw = 0.0f;
    g_drive_slots[source].active = false;
    portEXIT_CRITICAL(&g_drive_mux);
}

bool HoverIsManualDriveActive() {
    const int64_t now_us = esp_timer_get_time();
    bool active = false;
    portENTER_CRITICAL(&g_drive_mux);
    for (int src = HOVER_DRIVE_SRC_ESPNOW; src >= HOVER_DRIVE_SRC_WEB; --src) {
        if (g_drive_slots[src].active && (now_us - g_drive_slots[src].updated_us <= kDriveTimeoutUs)) {
            active = true;
            break;
        }
    }
    portEXIT_CRITICAL(&g_drive_mux);
    return active;
}

void HoverSetHeadSweep(bool enable) {
    if (enable && g_estop.load(std::memory_order_acquire)) {
        return;
    }
    g_head_sweep.store(enable, std::memory_order_release);
    if (enable) {
        g_head_sweep_start_us = esp_timer_get_time();
    }
}

bool HoverIsHeadSweepActive() {
    return g_head_sweep.load(std::memory_order_acquire);
}

void InitializeController() {
    HoverTuningConfig def;
    HoverTuningLoadDefaults(def);
    HoverTuningApply(def);
    // Override defaults with saved NVS parameters if present
    HoverTuningLoadFromNvs();
    g_last_ctrl_us = esp_timer_get_time();
}

void SetControlMode(int mode) {
    control_mode = (mode == 1) ? 1 : 0;
    gimbal_pitch_latched = false;
    if (control_mode == 1) {
        gimbal_pitch_target = Clip(pitch, -45.0f, 45.0f);
        ESP_LOGW(ROBOT_TAG, "mode=gimbal, pitch_target=%.1f", gimbal_pitch_target);
    } else {
        robot_state = 0;  // 回小车先倒地，避免突然平衡冲出
        ESP_LOGW(ROBOT_TAG, "mode=car");
    }
}

bool SetGimbalPitchQuiet(float angle, bool relative) {
    if (control_mode != 1) {
        return false;
    }
    // 用户语义抬头为正，IMU 抬头为负，只反目标不反力矩
    const float cmd = -angle;
    float next = relative ? (gimbal_pitch_target + cmd) : cmd;
    gimbal_pitch_target = Clip(next, -45.0f, 45.0f);
    gimbal_pitch_latched = true;
    return true;
}

bool SetGimbalPitch(float angle, bool relative) {
    if (!SetGimbalPitchQuiet(angle, relative)) {
        return false;
    }
    ESP_LOGW(ROBOT_TAG, "gimbal pitch=%.1f", gimbal_pitch_target);
    return true;
}

static void update_drive_inputs(float dt_sec, int64_t now_us) {
    if (g_estop.load(std::memory_order_acquire)) {
        vx = 0.0f;
        vyaw = 0.0f;
        g_smoothed_vx = 0.0f;
        g_smoothed_vyaw = 0.0f;
        g_was_driving = false;
        g_pos_hold_settling = false;
        g_pos_brake_start_us = 0;
        g_pos_settle_since_us = 0;
        return;
    }

    // Priority: active ESP-NOW > Web UI > autonomous Track; deadman clears stale sources
    float req_vx = 0.0f;
    float req_vyaw = 0.0f;
    bool any_remote = false;

    portENTER_CRITICAL(&g_drive_mux);
    for (int src = HOVER_DRIVE_SRC_ESPNOW; src >= HOVER_DRIVE_SRC_TRACK; --src) {
        if (g_drive_slots[src].active) {
            if (now_us - g_drive_slots[src].updated_us > kDriveTimeoutUs) {
                g_drive_slots[src].active = false;
                g_drive_slots[src].vx = 0.0f;
                g_drive_slots[src].vyaw = 0.0f;
            } else {
                req_vx = g_drive_slots[src].vx;
                req_vyaw = g_drive_slots[src].vyaw;
                any_remote = true;
                break;
            }
        }
    }
    portEXIT_CRITICAL(&g_drive_mux);

    if (any_remote) {
        vx = req_vx;
        vyaw = req_vyaw;
    } else if (g_was_driving) {
        vx = 0.0f;
        vyaw = 0.0f;
    }

    const float alpha = Clip(g_tuning.drive_smooth_alpha, 0.02f, 1.0f);
    g_smoothed_vx += alpha * (vx - g_smoothed_vx);
    g_smoothed_vyaw += alpha * (vyaw - g_smoothed_vyaw);

    if (fabsf(g_smoothed_vx) < 0.05f && fabsf(vx) < 0.05f) {
        g_smoothed_vx = 0.0f;
    }
    if (fabsf(g_smoothed_vyaw) < 0.05f && fabsf(vyaw) < 0.05f) {
        g_smoothed_vyaw = 0.0f;
    }

    const bool vx_driving = (fabsf(g_smoothed_vx) > 0.2f);
    const bool vyaw_driving = (fabsf(g_smoothed_vyaw) > 0.5f);
    const bool driving_now = vx_driving || vyaw_driving;

    if (vx_driving) {
        // Track position while driving so position-hold does not fight forward/reverse velocity,
        // and defer latching stable_pos until physical braking finishes.
        stable_pos = wheel_x;
        g_pos_hold_settling = true;
        g_pos_brake_start_us = 0;
        g_pos_settle_since_us = 0;
    } else if (g_pos_hold_settling) {
        // Keep tracking wheel_x while decelerating so lqr_k0 doesn't slingshot her backward.
        stable_pos = wheel_x;
        if (g_pos_brake_start_us == 0) {
            g_pos_brake_start_us = now_us;
        }
        const bool physically_settled =
            (fabsf(wheek_vx) < 6.0f &&
             fabsf(pitch - active_pitch_ref) < 4.0f &&
             fabsf(dq) < 25.0f);
        if (physically_settled) {
            if (g_pos_settle_since_us == 0) {
                g_pos_settle_since_us = now_us;
            }
        } else {
            g_pos_settle_since_us = 0;
        }
        const bool settle_hold_done =
            (g_pos_settle_since_us > 0 && (now_us - g_pos_settle_since_us >= 150LL * 1000));
        const bool settle_timeout =
            (now_us - g_pos_brake_start_us >= 1200LL * 1000);
        if (settle_hold_done || settle_timeout) {
            stable_pos = wheel_x;
            g_pos_hold_settling = false;
            g_pos_brake_start_us = 0;
            g_pos_settle_since_us = 0;
        }
    }

    if (vyaw_driving) {
        stable_yaw += g_smoothed_vyaw * dt_sec;
        yaw_ctrl_time = static_cast<float>(now_us / 1000.0);
    }

    g_was_driving = driving_now || any_remote;
}

void update_state() {
    wheel_x = (wheel1_x + wheel2_x) / 2.0f / 1024.0f * 3.1415f * 0.06f;
    wheek_vx = (wheel1_vel + wheel2_vel) / 2.0f;
    const int64_t now_us = esp_timer_get_time();
    const double now_ms = now_us / 1000.0;

    if (fabsf(pitch) > 15.0f) {
        stable_time = static_cast<long>(now_ms);
    }
    if ((now_ms - stable_time > 1000.0) && stable_flag == 0) {
        stable_flag = 1;
    }

    if (stable_flag == 0 || !g_tuning.pos_hold_enable || robot_state == 0) {
        stable_pos = wheel_x;
        if (robot_state == 0) {
            g_pos_hold_settling = false;
            g_pos_brake_start_us = 0;
            g_pos_settle_since_us = 0;
        }
    }
    if ((fabsf(stable_pos - wheel_x) > g_tuning.pos_hold_max_err || fabsf(pitch) > 30.0f) && stable_flag) {
        stable_flag = 0;
    }

    if (now_ms - yaw_ctrl_time > g_tuning.yaw_hold_timeout_ms) {
        stable_yaw = yaw - q_head;
    }

    const int64_t fall_hold_us = static_cast<int64_t>(g_tuning.fall_hold_ms * 1000.0f);
    const int64_t stand_hold_us = static_cast<int64_t>(g_tuning.stand_hold_ms * 1000.0f);
    const bool fallen_pose = (fabsf(pitch) >= g_tuning.fall_pitch_deg || fabsf(roll) >= g_tuning.fall_roll_deg);
    const bool upright_pose = (fabsf(pitch) < g_tuning.stand_pitch_deg && fabsf(roll) < g_tuning.stand_roll_deg);
    static int64_t fall_since_us = 0;
    static int64_t upright_since_us = 0;
    static int64_t pick_up_count = 0;

    const bool estop_now = g_estop.load(std::memory_order_acquire);
    if (!isIMUInit || estop_now) {
        robot_state = 0;
        fall_since_us = 0;
        upright_since_us = 0;
    } else if (fallen_pose) {
        if (fall_since_us == 0) {
            fall_since_us = now_us;
        }
        upright_since_us = 0;
        if (now_us - fall_since_us >= fall_hold_us) {
            robot_state = 0;
        }
    } else {
        fall_since_us = 0;

        if (upright_pose) {
            if (upright_since_us == 0) {
                upright_since_us = now_us;
            }
            if (now_us - upright_since_us >= stand_hold_us) {
                robot_state = 1;
            }
        } else {
            upright_since_us = 0;
        }
    }

    if (fabsf(wheel1_vel) > g_tuning.pickup_vel_limit || fabsf(wheel2_vel) > g_tuning.pickup_vel_limit) {
        pick_up_count++;
        if (pick_up_count > 8) {
            robot_state = 0;
        }
    } else {
        pick_up_count = 0;
    }
}

void robot_control() {
    const int64_t now_us = esp_timer_get_time();
    float dt_sec = (g_last_ctrl_us > 0) ? static_cast<float>(now_us - g_last_ctrl_us) * 1e-6f : 0.006f;
    dt_sec = Clip(dt_sec, 0.001f, 0.05f);
    g_last_ctrl_us = now_us;

    const bool estop_now = g_estop.load(std::memory_order_acquire);
    if (!estop_now && g_estop_resume_sync.exchange(false, std::memory_order_acq_rel)) {
        // Sync targets to current physical pose so clearing E-Stop never jerks
        const float clamped_head = Clip(q_head, g_tuning.head_min_deg, g_tuning.head_max_deg);
        target_head_pos = clamped_head;
        filtered_head_pos = clamped_head;
        stable_pos = wheel_x;
        stable_yaw = yaw - q_head;
        gimbal_pitch_latched = false;
        g_pos_hold_settling = false;
        g_pos_brake_start_us = 0;
        g_pos_settle_since_us = 0;
    }

    update_state();
    update_drive_inputs(dt_sec, now_us);

    float temp_u = 0.0f;

    if (estop_now) {
        tor1 = 0.0f;
        tor2 = 0.0f;
        active_balance_u = 0.0f;
        yaw_u = 0.0f;
    } else if (control_mode == 1) {
        // Gimbal mode: right wheel PD tracks pitch, left wheel 8-detent knob
        if (isIMUInit && !gimbal_pitch_latched) {
            gimbal_pitch_target = Clip(pitch, -45.0f, 45.0f);
            gimbal_pitch_latched = true;
        }
        if (isIMUInit) {
            const float des = Clip(gimbal_pitch_target, -45.0f, 45.0f);
            active_pitch_ref = des;
            const float pd = gimbal_kp * (des - pitch) - gimbal_kd * dq;
            const float ff = gimbal_ff * sinf(pitch * PI / 180.0f);
            tor2 = Clip(pd + ff, -g_tuning.gimbal_max_torque, g_tuning.gimbal_max_torque);
            active_balance_u = tor2;
        } else {
            tor2 = 0.0f;
            active_balance_u = 0.0f;
        }

        const float step = 1024.0f / 8.0f;
        float pos = (float)last11Pos;
        float target = roundf(pos / step) * step;
        if (target >= 1024.0f) target -= 1024.0f;
        if (target < 0.0f) target += 1024.0f;
        float err = target - pos;
        if (err > 512.0f) err -= 1024.0f;
        if (err < -512.0f) err += 1024.0f;
        if (fabsf(err) < 6.0f) err = 0.0f;
        tor1 = Clip(g_tuning.gimbal_detent_kp * err,
                    -g_tuning.gimbal_detent_max_torque, g_tuning.gimbal_detent_max_torque);
    } else {
        const float head_rad = q_head * PI / 180.0f;
        const float pitch_ref = imu_zero * g_tuning.head_pitch_comp_cos * cosf(head_rad)
                                + g_tuning.head_pitch_comp_sin * sinf(head_rad);
        active_pitch_ref = pitch_ref;

        if (g_tuning.balance_algo == 1) {
            // Cascaded PID mode (optional alternative to LQR)
            pid_pos.fpDes = stable_pos;
            pid_pos.fpFB = wheel_x;
            CalcPid(&pid_pos);

            pid_vel.fpDes = g_smoothed_vx + (g_tuning.pos_hold_enable ? pid_pos.fpU : 0.0f);
            pid_vel.fpFB = wheek_vx;
            CalcPid(&pid_vel);

            pid_pit.fpDes = pitch_ref + pid_vel.fpU;
            pid_pit.fpFB = pitch;
            CalcPid(&pid_pit);

            dq_u = Clip(-kd_pit * dq, -dq_u_max, dq_u_max);
            temp_u = pid_pit.fpU + dq_u;
        } else {
            // Discrete LQR full-state feedback: u = -K * x
            const float lqr_x = g_tuning.pos_hold_enable ? (wheel_x - stable_pos) : 0.0f;
            const float lqr_vx = wheek_vx - g_smoothed_vx;
            const float lqr_q = pitch - pitch_ref;
            const float lqr_dq = dq;

            temp_u = -(lqr_k[0] * lqr_x
                       + lqr_k[1] * lqr_vx
                       + lqr_k[2] * lqr_q
                       + lqr_k[3] * lqr_dq);
        }

        // Motor stiction / deadzone compensation
        if (g_tuning.deadzone_boost > 0.0f) {
            if (temp_u < -g_tuning.deadzone_thresh) {
                temp_u -= g_tuning.deadzone_boost;
            } else if (temp_u > g_tuning.deadzone_thresh) {
                temp_u += g_tuning.deadzone_boost;
            }
        }
        temp_u = Clip(temp_u, -g_tuning.max_balance_torque, g_tuning.max_balance_torque);
        active_balance_u = temp_u;

        yaw_u = Clip(k_yaw * (yaw - q_head - stable_yaw),
                     -g_tuning.max_yaw_torque, g_tuning.max_yaw_torque);
        if (robot_state == 0) {
            tor1 = 0.0f;
            tor2 = 0.0f;
        } else {
            tor1 = -temp_u + yaw_u;
            tor2 = temp_u + yaw_u;
        }
    }

    // Head movement sweep test, clamping, auto-look, smoothing & slew-rate limiting
    if (!estop_now) {
        if (g_head_sweep.load(std::memory_order_acquire)) {
            float t = static_cast<float>(now_us - g_head_sweep_start_us) * 1e-6f;
            float amp = fminf(fabsf(g_tuning.head_min_deg), fabsf(g_tuning.head_max_deg)) * 0.8f;
            target_head_pos = amp * sinf(2.0f * PI * 0.35f * t);
        }

        float cmd_head = target_head_pos;
        if (control_mode == 0 && fabsf(g_tuning.head_turn_look_gain) > 0.001f) {
            cmd_head += g_tuning.head_turn_look_gain * g_smoothed_vyaw;
        }
        cmd_head = Clip(cmd_head, g_tuning.head_min_deg, g_tuning.head_max_deg);

        // Slew-rate + exponential filter for smooth head motion
        float desired = filtered_head_pos + g_tuning.head_smooth_alpha * (cmd_head - filtered_head_pos);
        float max_step = g_tuning.head_max_dps * dt_sec;
        float delta = Clip(desired - filtered_head_pos, -max_step, max_step);
        filtered_head_pos = Clip(filtered_head_pos + delta, g_tuning.head_min_deg, g_tuning.head_max_deg);
    } else {
        filtered_head_pos = Clip(q_head, g_tuning.head_min_deg, g_tuning.head_max_deg);
    }

    const uint8_t desired_head_torque = (g_tuning.head_torque_enable && !estop_now) ? 1 : 0;
    if (desired_head_torque != g_last_head_torque) {
        em3_enable(3, desired_head_torque);
        g_last_head_torque = desired_head_torque;
    } else if (estop_now) {
        int retries = g_estop_head_disable_retries.load(std::memory_order_relaxed);
        if (retries > 0) {
            em3_enable(3, 0);
            g_estop_head_disable_retries.store(retries - 1, std::memory_order_relaxed);
        }
    }

    if (desired_head_torque) {
        const float dir = g_tuning.head_invert ? 1.0f : -1.0f;
        const float raw_f = g_tuning.head_center_raw + dir * filtered_head_pos * g_tuning.head_ticks_per_deg;
        const short raw_pos = static_cast<short>(Clip(raw_f, 500.0f, 2500.0f));
        WriteByte_P_V(3, raw_pos, g_tuning.head_speed);
    }
    vTaskDelay(pdMS_TO_TICKS(2));

    if (!estop_now && (control_mode == 1 || isIMUInit == 1)) {
        sendWheelTor(static_cast<short>(tor1), static_cast<short>(tor2));
    } else {
        sendWheelTor(0, 0);
    }
    vTaskDelay(pdMS_TO_TICKS(2));

    if (rx_index == 0) {
        ReadWheelState(1);
    } else if (rx_index == 1) {
        ReadWheelState(2);
    } else if (rx_index == 2) {
        ReadWheelState(11);
    } else if (rx_index == 3) {
        ReadWheelState(21);
    } else {
        ReadMotorState(3);
    }
    vTaskDelay(pdMS_TO_TICKS(2));
    if (rx_index++ > 4) {
        rx_index = 0;
    }

    // Read battery voltage periodically (~once per 15 seconds for fresher telemetry)
    static int voltage_counter_hover = 0;
    if (++voltage_counter_hover % 2000 == 0) {
        ReadServoVoltage(3);
    }
}

// 将 0~255 映射到 [min, max]
static int from_order_range(uint8_t b, int min, int max) {
    return min + (int)b * (max - min) / 255;
}

// LULU BLE 遥控协议解析入口 (preserved for board compatibility)
void lulu_ble_on_rx_bytes(const uint8_t* data, size_t len) {
    if (!data || len < 7) {
        return;
    }

    size_t i = 0;
    while (i + 1 < len && !(data[i] == 0x55 && data[i + 1] == 0x00)) {
        ++i;
    }
    if (i + 1 >= len) {
        return;
    }

    const uint8_t* frame = &data[i];
    size_t remaining = len - i;
    if (remaining < 7) {
        return;
    }

    uint8_t length = frame[2];
    if (length > remaining) {
        return;
    }

    uint8_t order = frame[3];
    const uint8_t* payload = &frame[4];
    size_t payload_len = length - 7;
    if (4 + payload_len + 3 > remaining) {
        return;
    }

    uint8_t checksum = frame[4 + payload_len];
    uint8_t tail0 = frame[4 + payload_len + 1];
    uint8_t tail1 = frame[4 + payload_len + 2];

    if (tail0 != 0x00 || tail1 != 0xAA) {
        return;
    }

    uint32_t sum = length + order;
    for (size_t j = 0; j < payload_len; ++j) {
        sum += payload[j];
    }
    sum &= 0xFF;
    if (checksum != (uint8_t)(0xFF - sum)) {
        return;
    }

    if (order == 0x02) {
        if (payload_len < 1) return;
        uint8_t addr = payload[0];
        uint8_t resp[32];
        size_t resp_len = 0;

        if (addr == 0x07) {
            const char* version = "L-1.0.0";
            size_t ver_len = strlen(version);
            resp[0] = 0x55;
            resp[1] = 0x00;
            resp[2] = 8 + ver_len;
            resp[3] = 0x12;
            resp[4] = addr;
            memcpy(&resp[5], version, ver_len);
            uint32_t s = resp[2] + resp[3] + resp[4];
            for (size_t j = 0; j < ver_len; j++) s += resp[5 + j];
            resp[5 + ver_len] = (uint8_t)(0xFF - (s & 0xFF));
            resp[6 + ver_len] = 0x00;
            resp[7 + ver_len] = 0xAA;
            resp_len = 8 + ver_len;
        } else if (addr == 0x01) {
            resp[0] = 0x55;
            resp[1] = 0x00;
            resp[2] = 8;
            resp[3] = 0x12;
            resp[4] = addr;
            resp[5] = 100;
            uint32_t s = resp[2] + resp[3] + resp[4] + resp[5];
            resp[6] = (uint8_t)(0xFF - (s & 0xFF));
            resp[7] = 0x00;
            resp[8] = 0xAA;
            resp_len = 9;
        } else {
            resp[0] = 0x55;
            resp[1] = 0x00;
            resp[2] = 8;
            resp[3] = 0x12;
            resp[4] = addr;
            resp[5] = 0x00;
            uint32_t s = resp[2] + resp[3] + resp[4] + resp[5];
            resp[6] = (uint8_t)(0xFF - (s & 0xFF));
            resp[7] = 0x00;
            resp[8] = 0xAA;
            resp_len = 9;
        }

        if (resp_len > 0) {
            lulu_ble_send(resp, resp_len);
        }
        return;
    }

    if (order != 0x00 && order != 0x01) {
        return;
    }
    if (payload_len < 2) {
        return;
    }

    uint8_t addr = payload[0];
    uint8_t value = payload[1];

    switch (addr) {
        case 0x30: {
            int v = from_order_range(value, -100, 100);
            vx = (float)v;
            break;
        }
        case 0x32: {
            int w = from_order_range(value, -100, 100);
            vyaw = (float)w;
            break;
        }
        default:
            break;
    }
}

float Clip(float fpValue, float fpMin, float fpMax) {
    if (fpValue <= fpMin) {
        return fpMin;
    } else if (fpValue >= fpMax) {
        return fpMax;
    } else {
        return fpValue;
    }
}
