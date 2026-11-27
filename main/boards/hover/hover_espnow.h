#ifndef _HOVER_ESPNOW_H_
#define _HOVER_ESPNOW_H_

#include "rc_protocol.h"
#include <cstdint>
#include <string>

struct HoverEspNowConfig {
    bool enabled = true;
    int deadzone = 60;              // Stick deadzone out of 1000
    float slow_scale = 0.55f;       // Speed multiplier when Switch 4 (Turbo) is OFF
    float head_sensitivity = 1.0f;  // Head stick/IMU scale multiplier
    float imu_tilt_gain = 1.6f;     // Degrees of head/gimbal per degree of transmitter tilt
    bool invert_drive = false;
    bool invert_turn = false;
    bool invert_head = false;
    int offline_channel = 1;        // Channel used if Wi-Fi STA is not connected (default 1)
};

struct HoverEspNowStatus {
    bool initialized = false;
    bool enabled = true;
    bool paired = false;
    uint8_t wifi_channel = 1;
    uint8_t peer_mac[6] = {};
    forgevolt::EDeviceType transmitter_type = forgevolt::eUndefined;
    std::string peer_name;
    uint32_t rx_packets = 0;
    uint32_t tx_telemetry = 0;
    uint32_t age_ms = 0;

    // Latest live inputs from transmitter
    int16_t lx = 0, ly = 0, lz = 0;
    int16_t rx = 0, ry = 0, rz = 0;
    bool joy_l_btn = false, joy_r_btn = false;
    bool sw1 = false, sw2 = false, sw3 = false, sw4 = false;
    float angle_x = 0.0f, angle_y = 0.0f;
};

// Lifecycle
bool hover_espnow_start();
void hover_espnow_stop();
bool hover_espnow_is_running();

// Status & config (thread-safe, used by Web UI)
HoverEspNowStatus hover_espnow_get_status();
HoverEspNowConfig hover_espnow_get_config();
void hover_espnow_set_config(const HoverEspNowConfig& cfg, bool save_to_nvs = true);

#endif  // _HOVER_ESPNOW_H_
