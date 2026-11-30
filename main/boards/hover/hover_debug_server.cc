#include "hover_debug_server.h"
#include "hover_web_ui.h"
#include "hover_espnow.h"
#include "hover_face_track.h"
#include "robot.h"
#include "motor.h"
#include "imu.h"
#include "application.h"
#include "audio_codec.h"
#include "board.h"
#include "display.h"
#include "mcp_server.h"
#include "assets/lang_config.h"

#if CONFIG_USE_WYOMING_PROTOCOL
#include "wyoming_protocol.h"
#endif
#if CONFIG_USE_MICRO_WAKE_WORD
#include "audio/wake_words/micro_wake_word.h"
#endif

#include <wifi_manager.h>
#include <esp_heap_caps.h>
#include <esp_http_server.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <esp_wifi.h>
#include <cJSON.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

static const char* TAG = "HoverWeb";

namespace {
    extern const char engine_startup_ogg_start[] asm("_binary_engine_startup_ogg_start");
    extern const char engine_startup_ogg_end[] asm("_binary_engine_startup_ogg_end");
    static const std::string_view HOVER_STARTUP_SOUND {
        static_cast<const char*>(engine_startup_ogg_start),
        static_cast<size_t>(engine_startup_ogg_end - engine_startup_ogg_start)
    };
}

#define DEBUG_VAR_COUNT 20
float debug_var[DEBUG_VAR_COUNT] = {0};

static httpd_handle_t server = NULL;

enum class BodyReadStatus {
    kOk,
    kBadRequest,
    kSocketError,
};

// Helper to read POST body as string safely without hanging httpd on stalled sockets
static BodyReadStatus read_body_string(httpd_req_t* req, std::string& out, int max_len = 8192) {
    int total = req->content_len;
    if (total <= 0 || total > max_len) {
        return BodyReadStatus::kBadRequest;
    }
    out.assign(static_cast<size_t>(total), '\0');
    int received = 0;
    int timeout_retries = 0;
    while (received < total) {
        int ret = httpd_req_recv(req, out.data() + received, total - received);
        if (ret <= 0) {
            if (ret == HTTPD_SOCK_ERR_TIMEOUT) {
                if (++timeout_retries <= 1) {
                    continue;
                }
                ESP_LOGW(TAG, "POST body recv timed out (%d/%d bytes)", received, total);
                return BodyReadStatus::kSocketError;
            }
            return BodyReadStatus::kSocketError;
        }
        received += ret;
    }
    return BodyReadStatus::kOk;
}

// Helper to read POST JSON body safely
static BodyReadStatus read_json_body(httpd_req_t* req, cJSON** out_root) {
    *out_root = nullptr;
    std::string body;
    BodyReadStatus st = read_body_string(req, body, 8192);
    if (st != BodyReadStatus::kOk) {
        return st;
    }
    *out_root = cJSON_Parse(body.c_str());
    return *out_root ? BodyReadStatus::kOk : BodyReadStatus::kBadRequest;
}

static esp_err_t send_json(httpd_req_t* req, cJSON* root) {
    char* json_str = cJSON_PrintUnformatted(root);
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    if (json_str) {
        httpd_resp_send(req, json_str, strlen(json_str));
        cJSON_free(json_str);
    } else {
        httpd_resp_sendstr(req, "{}");
    }
    return ESP_OK;
}

static cJSON* build_config_json() {
    const auto& t = GetHoverTuning();
    cJSON* root = cJSON_CreateObject();

    cJSON* bal = cJSON_CreateObject();
    cJSON_AddNumberToObject(bal, "algo", t.balance_algo);
    cJSON_AddNumberToObject(bal, "lqr_k0", lqr_k[0]);
    cJSON_AddNumberToObject(bal, "lqr_k1", lqr_k[1]);
    cJSON_AddNumberToObject(bal, "lqr_k2", lqr_k[2]);
    cJSON_AddNumberToObject(bal, "lqr_k3", lqr_k[3]);
    cJSON_AddNumberToObject(bal, "pid_pos_kp", pid_pos.fpKp);
    cJSON_AddNumberToObject(bal, "pid_pos_ki", pid_pos.fpKi);
    cJSON_AddNumberToObject(bal, "pid_pos_kd", pid_pos.fpKd);
    cJSON_AddNumberToObject(bal, "pid_vel_kp", pid_vel.fpKp);
    cJSON_AddNumberToObject(bal, "pid_vel_ki", pid_vel.fpKi);
    cJSON_AddNumberToObject(bal, "pid_vel_kd", pid_vel.fpKd);
    cJSON_AddNumberToObject(bal, "pid_pit_kp", pid_pit.fpKp);
    cJSON_AddNumberToObject(bal, "pid_pit_kd", kd_pit);
    cJSON_AddNumberToObject(bal, "dq_u_max", dq_u_max);
    cJSON_AddNumberToObject(bal, "imu_zero", imu_zero);
    cJSON_AddNumberToObject(bal, "head_pitch_comp_cos", t.head_pitch_comp_cos);
    cJSON_AddNumberToObject(bal, "head_pitch_comp_sin", t.head_pitch_comp_sin);
    cJSON_AddNumberToObject(bal, "deadzone_thresh", t.deadzone_thresh);
    cJSON_AddNumberToObject(bal, "deadzone_boost", t.deadzone_boost);
    cJSON_AddNumberToObject(bal, "max_balance_torque", t.max_balance_torque);
    cJSON_AddNumberToObject(bal, "lp_vel", lp_vel);
    cJSON_AddNumberToObject(bal, "pos_hold_enable", t.pos_hold_enable);
    cJSON_AddNumberToObject(bal, "pos_hold_max_err", t.pos_hold_max_err);
    cJSON_AddItemToObject(root, "balance", bal);

    cJSON* drv = cJSON_CreateObject();
    cJSON_AddNumberToObject(drv, "k_yaw", k_yaw);
    cJSON_AddNumberToObject(drv, "max_yaw_torque", t.max_yaw_torque);
    cJSON_AddNumberToObject(drv, "yaw_hold_timeout_ms", t.yaw_hold_timeout_ms);
    cJSON_AddNumberToObject(drv, "max_drive_vx", t.max_drive_vx);
    cJSON_AddNumberToObject(drv, "max_drive_vyaw", t.max_drive_vyaw);
    cJSON_AddNumberToObject(drv, "drive_smooth_alpha", t.drive_smooth_alpha);
    cJSON_AddItemToObject(root, "drive", drv);

    cJSON* saf = cJSON_CreateObject();
    cJSON_AddNumberToObject(saf, "fall_pitch_deg", t.fall_pitch_deg);
    cJSON_AddNumberToObject(saf, "fall_roll_deg", t.fall_roll_deg);
    cJSON_AddNumberToObject(saf, "stand_pitch_deg", t.stand_pitch_deg);
    cJSON_AddNumberToObject(saf, "stand_roll_deg", t.stand_roll_deg);
    cJSON_AddNumberToObject(saf, "fall_hold_ms", t.fall_hold_ms);
    cJSON_AddNumberToObject(saf, "stand_hold_ms", t.stand_hold_ms);
    cJSON_AddNumberToObject(saf, "pickup_vel_limit", t.pickup_vel_limit);
    cJSON_AddItemToObject(root, "safety", saf);

    cJSON* gim = cJSON_CreateObject();
    cJSON_AddNumberToObject(gim, "kp", gimbal_kp);
    cJSON_AddNumberToObject(gim, "kd", gimbal_kd);
    cJSON_AddNumberToObject(gim, "ff", gimbal_ff);
    cJSON_AddNumberToObject(gim, "max_torque", t.gimbal_max_torque);
    cJSON_AddNumberToObject(gim, "detent_kp", t.gimbal_detent_kp);
    cJSON_AddNumberToObject(gim, "detent_max_torque", t.gimbal_detent_max_torque);
    cJSON_AddItemToObject(root, "gimbal", gim);

    cJSON* hd = cJSON_CreateObject();
    cJSON_AddNumberToObject(hd, "center_raw", t.head_center_raw);
    cJSON_AddNumberToObject(hd, "ticks_per_deg", t.head_ticks_per_deg);
    cJSON_AddNumberToObject(hd, "speed", t.head_speed);
    cJSON_AddNumberToObject(hd, "min_deg", t.head_min_deg);
    cJSON_AddNumberToObject(hd, "max_deg", t.head_max_deg);
    cJSON_AddNumberToObject(hd, "invert", t.head_invert);
    cJSON_AddNumberToObject(hd, "smooth_alpha", t.head_smooth_alpha);
    cJSON_AddNumberToObject(hd, "max_dps", t.head_max_dps);
    cJSON_AddNumberToObject(hd, "turn_look_gain", t.head_turn_look_gain);
    cJSON_AddNumberToObject(hd, "torque_enable", t.head_torque_enable);
    cJSON_AddItemToObject(root, "head", hd);

    cJSON* aud = cJSON_CreateObject();
    cJSON_AddBoolToObject(aud, "startup_sound", t.startup_sound_enable != 0);
    cJSON_AddItemToObject(root, "audio", aud);

#if CONFIG_USE_WYOMING_PROTOCOL
    if (auto* wy = WyomingProtocol::GetActiveInstance()) {
        auto snap = wy->GetStatusSnapshot();
        cJSON* wj = cJSON_CreateObject();
        cJSON_AddStringToObject(wj, "name", snap.name.c_str());
        cJSON_AddStringToObject(wj, "area", snap.area.c_str());
        cJSON_AddNumberToObject(wj, "port", snap.port);
        cJSON_AddNumberToObject(wj, "wake_mode", static_cast<int>(snap.wake_mode));
        cJSON_AddBoolToObject(wj, "smart_vad", snap.smart_listen.enabled);
        cJSON_AddNumberToObject(wj, "wait_timeout_ms", snap.smart_listen.wait_timeout_ms);
        cJSON_AddNumberToObject(wj, "silence_timeout_ms", snap.smart_listen.silence_timeout_ms);
        cJSON_AddNumberToObject(wj, "max_listen_ms", snap.smart_listen.max_listen_ms);
        cJSON_AddItemToObject(root, "wyoming", wj);
    }
#endif

#if CONFIG_USE_MICRO_WAKE_WORD
    if (auto* mww = Application::GetInstance().GetAudioService().GetMicroWakeWord()) {
        auto wsnap = mww->GetStatusSnapshot();
        cJSON* wwj = cJSON_CreateObject();
        cJSON_AddBoolToObject(wwj, "enabled", true);
        cJSON_AddStringToObject(wwj, "name", wsnap.wake_word.c_str());
        cJSON_AddNumberToObject(wwj, "cutoff", wsnap.probability_cutoff);
        cJSON_AddNumberToObject(wwj, "window", wsnap.sliding_window_size);
        cJSON_AddItemToObject(root, "wake_word", wwj);
    }
#endif

    auto rc = hover_espnow_get_config();
    cJSON* rcj = cJSON_CreateObject();
    cJSON_AddBoolToObject(rcj, "enabled", rc.enabled);
    cJSON_AddNumberToObject(rcj, "deadzone", rc.deadzone);
    cJSON_AddNumberToObject(rcj, "slow_scale", rc.slow_scale);
    cJSON_AddNumberToObject(rcj, "head_sensitivity", rc.head_sensitivity);
    cJSON_AddNumberToObject(rcj, "imu_tilt_gain", rc.imu_tilt_gain);
    cJSON_AddBoolToObject(rcj, "invert_drive", rc.invert_drive);
    cJSON_AddBoolToObject(rcj, "invert_turn", rc.invert_turn);
    cJSON_AddBoolToObject(rcj, "invert_head", rc.invert_head);
    cJSON_AddNumberToObject(rcj, "offline_channel", rc.offline_channel);
    cJSON_AddItemToObject(root, "espnow", rcj);

#if CONFIG_HOVER_ENABLE_FACE_TRACKING
    auto ft = hover_face_track_get_config();
    cJSON* ftj = cJSON_CreateObject();
    cJSON_AddBoolToObject(ftj, "enabled", ft.enabled);
    cJSON_AddBoolToObject(ftj, "wake_to_look", ft.wake_to_look);
    cJSON_AddBoolToObject(ftj, "wake_search_scan", ft.wake_search_scan);
    cJSON_AddBoolToObject(ftj, "pan_enabled", ft.pan_enabled);
    cJSON_AddBoolToObject(ftj, "tilt_enabled", ft.tilt_enabled);
    cJSON_AddBoolToObject(ftj, "body_yaw_follow", ft.body_yaw_follow);
    cJSON_AddBoolToObject(ftj, "invert_pan", ft.invert_pan);
    cJSON_AddBoolToObject(ftj, "invert_tilt", ft.invert_tilt);
    cJSON_AddBoolToObject(ftj, "cam_hmirror", ft.cam_hmirror);
    cJSON_AddBoolToObject(ftj, "cam_vflip", ft.cam_vflip);
    cJSON_AddBoolToObject(ftj, "cam_swap_bytes", ft.cam_swap_bytes);
    cJSON_AddBoolToObject(ftj, "return_center", ft.return_center);
    cJSON_AddNumberToObject(ftj, "score_thresh", ft.score_thresh);
    cJSON_AddNumberToObject(ftj, "deadzone", ft.deadzone);
    cJSON_AddNumberToObject(ftj, "pan_kp", ft.pan_kp);
    cJSON_AddNumberToObject(ftj, "tilt_kp", ft.tilt_kp);
    cJSON_AddNumberToObject(ftj, "max_step_deg", ft.max_step_deg);
    cJSON_AddNumberToObject(ftj, "smooth_alpha", ft.smooth_alpha);
    cJSON_AddNumberToObject(ftj, "body_yaw_head_thresh", ft.body_yaw_head_thresh);
    cJSON_AddNumberToObject(ftj, "body_yaw_kp", ft.body_yaw_kp);
    cJSON_AddNumberToObject(ftj, "body_yaw_max_dps", ft.body_yaw_max_dps);
    cJSON_AddNumberToObject(ftj, "scan_speed_dps", ft.scan_speed_dps);
    cJSON_AddNumberToObject(ftj, "scan_range_deg", ft.scan_range_deg);
    cJSON_AddNumberToObject(ftj, "wake_hold_ms", ft.wake_hold_ms);
    cJSON_AddNumberToObject(ftj, "lost_hold_ms", ft.lost_hold_ms);
    cJSON_AddNumberToObject(ftj, "lost_return_ms", ft.lost_return_ms);
    cJSON_AddNumberToObject(ftj, "loop_delay_ms", ft.loop_delay_ms);
    cJSON_AddItemToObject(root, "face_track", ftj);
#endif

    return root;
}

static void read_float_if(const cJSON* obj, const char* key, float& out) {
    if (!obj) return;
    cJSON* it = cJSON_GetObjectItem(obj, key);
    if (cJSON_IsNumber(it)) {
        out = static_cast<float>(it->valuedouble);
    }
}

static void read_u8_if(const cJSON* obj, const char* key, uint8_t& out) {
    if (!obj) return;
    cJSON* it = cJSON_GetObjectItem(obj, key);
    if (cJSON_IsNumber(it)) {
        out = static_cast<uint8_t>(it->valueint);
    } else if (cJSON_IsBool(it)) {
        out = cJSON_IsTrue(it) ? 1 : 0;
    }
}

// GET / - Comprehensive Single-Page Web UI (gzipped in flash to save ~46 KB)
static esp_err_t index_handler(httpd_req_t* req) {
    httpd_resp_set_type(req, "text/html; charset=utf-8");
    httpd_resp_set_hdr(req, "Content-Encoding", "gzip");
    httpd_resp_set_hdr(req, "Vary", "Accept-Encoding");
    httpd_resp_send(req, reinterpret_cast<const char*>(HOVER_WEB_UI_HTML_GZ), HOVER_WEB_UI_HTML_GZ_LEN);
    return ESP_OK;
}

// GET /api/status - Live Telemetry JSON
static esp_err_t status_handler(httpd_req_t* req) {
    cJSON* root = cJSON_CreateObject();

    cJSON* imu_j = cJSON_CreateObject();
    cJSON_AddBoolToObject(imu_j, "init", isIMUInit != 0);
    cJSON_AddNumberToObject(imu_j, "roll", roll);
    cJSON_AddNumberToObject(imu_j, "pitch", pitch);
    cJSON_AddNumberToObject(imu_j, "yaw", yaw);
    cJSON_AddNumberToObject(imu_j, "dq", dq);
    cJSON_AddNumberToObject(imu_j, "pitch_ref", active_pitch_ref);
    cJSON_AddItemToObject(root, "imu", imu_j);

    cJSON* wh = cJSON_CreateObject();
    cJSON_AddNumberToObject(wh, "vel1", wheel1_vel);
    cJSON_AddNumberToObject(wh, "vel2", wheel2_vel);
    cJSON_AddNumberToObject(wh, "vx_avg", wheek_vx);
    cJSON_AddNumberToObject(wh, "x", wheel_x);
    cJSON_AddNumberToObject(wh, "tor1", tor1);
    cJSON_AddNumberToObject(wh, "tor2", tor2);
    cJSON_AddNumberToObject(wh, "balance_u", active_balance_u);
    cJSON_AddItemToObject(root, "wheels", wh);

    cJSON* hd = cJSON_CreateObject();
    cJSON_AddNumberToObject(hd, "actual", q_head);
    cJSON_AddNumberToObject(hd, "target", target_head_pos);
    cJSON_AddNumberToObject(hd, "filtered", filtered_head_pos);
    cJSON_AddBoolToObject(hd, "sweep", HoverIsHeadSweepActive());
    cJSON_AddItemToObject(root, "head", hd);

    cJSON* st = cJSON_CreateObject();
    cJSON_AddNumberToObject(st, "control_mode", control_mode);
    cJSON_AddNumberToObject(st, "robot_state", robot_state);
    cJSON_AddBoolToObject(st, "estop", HoverIsEStop());
    cJSON_AddNumberToObject(st, "device_state", static_cast<int>(Application::GetInstance().GetDeviceState()));
    cJSON_AddItemToObject(root, "state", st);

    int batt_pct = 0;
    bool chg = false, dis = false;
    Board::GetInstance().GetBatteryLevel(batt_pct, chg, dis);
    cJSON* pwr = cJSON_CreateObject();
    cJSON_AddNumberToObject(pwr, "voltage", servo_voltage);
    cJSON_AddNumberToObject(pwr, "battery_pct", batt_pct);
    cJSON_AddItemToObject(root, "power", pwr);

    auto& wifi = WifiManager::GetInstance();
    auto* codec = Board::GetInstance().GetAudioCodec();
    cJSON* sys = cJSON_CreateObject();
    cJSON_AddNumberToObject(sys, "heap_internal", heap_caps_get_free_size(MALLOC_CAP_INTERNAL));
    cJSON_AddNumberToObject(sys, "heap_psram", heap_caps_get_free_size(MALLOC_CAP_SPIRAM));
    cJSON_AddStringToObject(sys, "ip", wifi.GetIpAddress().c_str());
    cJSON_AddStringToObject(sys, "ssid", wifi.GetSsid().c_str());
    cJSON_AddNumberToObject(sys, "rssi", wifi.GetRssi());
    cJSON_AddNumberToObject(sys, "channel", wifi.GetChannel());
    cJSON_AddNumberToObject(sys, "volume", codec ? codec->output_volume() : 0);
    cJSON_AddNumberToObject(sys, "uptime_s", static_cast<double>(esp_timer_get_time() / 1000000ULL));
    cJSON_AddItemToObject(root, "system", sys);

#if CONFIG_USE_WYOMING_PROTOCOL
    if (auto* wy = WyomingProtocol::GetActiveInstance()) {
        auto snap = wy->GetStatusSnapshot();
        cJSON* wj = cJSON_CreateObject();
        cJSON_AddBoolToObject(wj, "running", snap.running);
        cJSON_AddBoolToObject(wj, "ha_connected", snap.ha_connected);
        cJSON_AddBoolToObject(wj, "satellite_running", snap.satellite_running);
        cJSON_AddBoolToObject(wj, "streaming_mic", snap.streaming_mic);
        cJSON_AddBoolToObject(wj, "receiving_tts", snap.receiving_tts);
        cJSON_AddNumberToObject(wj, "port", snap.port);
        cJSON_AddNumberToObject(wj, "wake_mode", static_cast<int>(snap.wake_mode));
        cJSON_AddStringToObject(wj, "name", snap.name.c_str());
        cJSON_AddStringToObject(wj, "area", snap.area.c_str());
        cJSON_AddStringToObject(wj, "hostname", snap.hostname.c_str());
        cJSON_AddStringToObject(wj, "peer_ip", snap.peer_ip.c_str());
        cJSON_AddStringToObject(wj, "state", snap.state.c_str());
        cJSON_AddStringToObject(wj, "last_transcript", snap.last_transcript.c_str());
        cJSON_AddStringToObject(wj, "last_response", snap.last_response.c_str());
        cJSON_AddStringToObject(wj, "last_error", snap.last_error.c_str());
        cJSON_AddNumberToObject(wj, "pings", snap.pings_replied);
        cJSON_AddNumberToObject(wj, "rx_chunks", snap.rx_audio_chunks);
        cJSON_AddNumberToObject(wj, "tx_chunks", snap.tx_audio_chunks);
        cJSON_AddBoolToObject(wj, "smart_vad", snap.smart_listen.enabled);
        cJSON_AddNumberToObject(wj, "wait_timeout_ms", snap.smart_listen.wait_timeout_ms);
        cJSON_AddNumberToObject(wj, "silence_timeout_ms", snap.smart_listen.silence_timeout_ms);
        cJSON_AddNumberToObject(wj, "max_listen_ms", snap.smart_listen.max_listen_ms);
        cJSON_AddNumberToObject(wj, "noise_floor_rms", snap.noise_floor_rms);
        cJSON_AddNumberToObject(wj, "adaptive_silence_ms", snap.adaptive_silence_ms);
        cJSON_AddItemToObject(root, "wyoming", wj);
    }
#endif

#if CONFIG_USE_MICRO_WAKE_WORD
    if (auto* mww = Application::GetInstance().GetAudioService().GetMicroWakeWord()) {
        auto wsnap = mww->GetStatusSnapshot();
        cJSON* wwj = cJSON_CreateObject();
        cJSON_AddBoolToObject(wwj, "initialized", wsnap.initialized);
        cJSON_AddBoolToObject(wwj, "running", wsnap.running);
        cJSON_AddStringToObject(wwj, "name", wsnap.wake_word.c_str());
        cJSON_AddNumberToObject(wwj, "cutoff", wsnap.probability_cutoff);
        cJSON_AddNumberToObject(wwj, "window", wsnap.sliding_window_size);
        cJSON_AddNumberToObject(wwj, "prob", wsnap.last_probability);
        cJSON_AddNumberToObject(wwj, "peak", wsnap.peak_probability);
        cJSON_AddNumberToObject(wwj, "detections", wsnap.detection_count);
        cJSON_AddNumberToObject(wwj, "inference_us", wsnap.last_inference_us);
        cJSON_AddNumberToObject(wwj, "arena_used", static_cast<double>(wsnap.arena_used_bytes));
        cJSON_AddNumberToObject(wwj, "arena_total", static_cast<double>(wsnap.arena_total_bytes));
        cJSON_AddItemToObject(root, "wake_word", wwj);
    }
#endif

    auto rc = hover_espnow_get_status();
    cJSON* rcj = cJSON_CreateObject();
    cJSON_AddBoolToObject(rcj, "running", hover_espnow_is_running());
    cJSON_AddBoolToObject(rcj, "enabled", rc.enabled);
    cJSON_AddBoolToObject(rcj, "paired", rc.paired);
    cJSON_AddNumberToObject(rcj, "wifi_channel", rc.wifi_channel);
    char mac_str[18];
    snprintf(mac_str, sizeof(mac_str), "%02X:%02X:%02X:%02X:%02X:%02X",
             rc.peer_mac[0], rc.peer_mac[1], rc.peer_mac[2],
             rc.peer_mac[3], rc.peer_mac[4], rc.peer_mac[5]);
    cJSON_AddStringToObject(rcj, "peer_mac", mac_str);
    cJSON_AddStringToObject(rcj, "peer_name", rc.peer_name.c_str());
    cJSON_AddNumberToObject(rcj, "tx_type", static_cast<int>(rc.transmitter_type));
    cJSON_AddNumberToObject(rcj, "rx_packets", rc.rx_packets);
    cJSON_AddNumberToObject(rcj, "tx_telemetry", rc.tx_telemetry);
    cJSON_AddNumberToObject(rcj, "age_ms", rc.age_ms);
    cJSON_AddNumberToObject(rcj, "lx", rc.lx);
    cJSON_AddNumberToObject(rcj, "ly", rc.ly);
    cJSON_AddNumberToObject(rcj, "lz", rc.lz);
    cJSON_AddNumberToObject(rcj, "rx", rc.rx);
    cJSON_AddNumberToObject(rcj, "ry", rc.ry);
    cJSON_AddNumberToObject(rcj, "rz", rc.rz);
    cJSON_AddBoolToObject(rcj, "btn_l", rc.joy_l_btn);
    cJSON_AddBoolToObject(rcj, "btn_r", rc.joy_r_btn);
    cJSON_AddBoolToObject(rcj, "sw1", rc.sw1);
    cJSON_AddBoolToObject(rcj, "sw2", rc.sw2);
    cJSON_AddBoolToObject(rcj, "sw3", rc.sw3);
    cJSON_AddBoolToObject(rcj, "sw4", rc.sw4);
    cJSON_AddNumberToObject(rcj, "angle_x", rc.angle_x);
    cJSON_AddNumberToObject(rcj, "angle_y", rc.angle_y);
    cJSON_AddItemToObject(root, "espnow", rcj);

    cJSON* mcp_j = cJSON_CreateObject();
    cJSON_AddBoolToObject(mcp_j, "enabled", true);
    cJSON_AddStringToObject(mcp_j, "endpoint", "/mcp");
    cJSON_AddStringToObject(mcp_j, "transport", "streamable_http");
    cJSON_AddNumberToObject(mcp_j, "tool_count", static_cast<double>(McpServer::GetInstance().GetPublicToolCount()));
    cJSON_AddItemToObject(root, "mcp", mcp_j);

#if CONFIG_HOVER_ENABLE_FACE_TRACKING
    {
        auto fts = hover_face_track_get_status();
        cJSON* ftj = cJSON_CreateObject();
        cJSON_AddBoolToObject(ftj, "initialized", fts.initialized);
        cJSON_AddBoolToObject(ftj, "enabled", fts.enabled);
        cJSON_AddBoolToObject(ftj, "wake_to_look", fts.wake_to_look);
        cJSON_AddBoolToObject(ftj, "wake_active", fts.wake_active);
        cJSON_AddBoolToObject(ftj, "scanning", fts.scanning);
        cJSON_AddBoolToObject(ftj, "active", fts.active);
        cJSON_AddBoolToObject(ftj, "camera_ok", fts.camera_ok);
        cJSON_AddBoolToObject(ftj, "model_loaded", fts.model_loaded);
        cJSON_AddBoolToObject(ftj, "detected", fts.detected);
        cJSON_AddNumberToObject(ftj, "face_count", fts.face_count);
        cJSON_AddNumberToObject(ftj, "x", fts.face_x);
        cJSON_AddNumberToObject(ftj, "y", fts.face_y);
        cJSON* box = cJSON_CreateArray();
        cJSON_AddItemToArray(box, cJSON_CreateNumber(fts.box_x1));
        cJSON_AddItemToArray(box, cJSON_CreateNumber(fts.box_y1));
        cJSON_AddItemToArray(box, cJSON_CreateNumber(fts.box_x2));
        cJSON_AddItemToArray(box, cJSON_CreateNumber(fts.box_y2));
        cJSON_AddItemToObject(ftj, "box", box);
        cJSON_AddNumberToObject(ftj, "w", fts.frame_w);
        cJSON_AddNumberToObject(ftj, "h", fts.frame_h);
        cJSON_AddNumberToObject(ftj, "score", fts.score);
        cJSON_AddNumberToObject(ftj, "fps", fts.fps);
        cJSON_AddNumberToObject(ftj, "infer_ms", fts.infer_ms);
        cJSON_AddNumberToObject(ftj, "cmd_head", fts.cmd_head);
        cJSON_AddNumberToObject(ftj, "cmd_pitch", fts.cmd_pitch);
        cJSON_AddNumberToObject(ftj, "cmd_vyaw", fts.cmd_vyaw);
        cJSON_AddNumberToObject(ftj, "frames", fts.frames_processed);
        cJSON_AddNumberToObject(ftj, "faces", fts.faces_found);
        cJSON_AddItemToObject(root, "face_track", ftj);
    }
#endif

    esp_err_t res = send_json(req, root);
    cJSON_Delete(root);
    return res;
}

// GET /api/config
static esp_err_t config_get_handler(httpd_req_t* req) {
    cJSON* root = build_config_json();
    esp_err_t res = send_json(req, root);
    cJSON_Delete(root);
    return res;
}

// POST /api/config
static esp_err_t config_post_handler(httpd_req_t* req) {
    cJSON* root = nullptr;
    BodyReadStatus bst = read_json_body(req, &root);
    if (bst == BodyReadStatus::kSocketError) {
        return ESP_FAIL;
    }
    if (bst != BodyReadStatus::kOk || !root) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_OK;
    }

    HoverTuningConfig cfg = GetHoverTuning();
    bool tune_dirty = false;

    if (cJSON* bal = cJSON_GetObjectItem(root, "balance"); cJSON_IsObject(bal)) {
        read_u8_if(bal, "algo", cfg.balance_algo);
        read_float_if(bal, "lqr_k0", cfg.lqr_k[0]);
        read_float_if(bal, "lqr_k1", cfg.lqr_k[1]);
        read_float_if(bal, "lqr_k2", cfg.lqr_k[2]);
        read_float_if(bal, "lqr_k3", cfg.lqr_k[3]);
        read_float_if(bal, "pid_pos_kp", cfg.pid_pos_kp);
        read_float_if(bal, "pid_pos_ki", cfg.pid_pos_ki);
        read_float_if(bal, "pid_pos_kd", cfg.pid_pos_kd);
        read_float_if(bal, "pid_vel_kp", cfg.pid_vel_kp);
        read_float_if(bal, "pid_vel_ki", cfg.pid_vel_ki);
        read_float_if(bal, "pid_vel_kd", cfg.pid_vel_kd);
        read_float_if(bal, "pid_pit_kp", cfg.pid_pit_kp);
        read_float_if(bal, "pid_pit_kd", cfg.pid_pit_kd);
        read_float_if(bal, "dq_u_max", cfg.dq_u_max);
        read_float_if(bal, "imu_zero", cfg.imu_zero);
        read_float_if(bal, "head_pitch_comp_cos", cfg.head_pitch_comp_cos);
        read_float_if(bal, "head_pitch_comp_sin", cfg.head_pitch_comp_sin);
        read_float_if(bal, "deadzone_thresh", cfg.deadzone_thresh);
        read_float_if(bal, "deadzone_boost", cfg.deadzone_boost);
        read_float_if(bal, "max_balance_torque", cfg.max_balance_torque);
        read_float_if(bal, "lp_vel", cfg.lp_vel);
        read_u8_if(bal, "pos_hold_enable", cfg.pos_hold_enable);
        read_float_if(bal, "pos_hold_max_err", cfg.pos_hold_max_err);
        tune_dirty = true;
    }

    if (cJSON* drv = cJSON_GetObjectItem(root, "drive"); cJSON_IsObject(drv)) {
        read_float_if(drv, "k_yaw", cfg.k_yaw);
        read_float_if(drv, "max_yaw_torque", cfg.max_yaw_torque);
        read_float_if(drv, "yaw_hold_timeout_ms", cfg.yaw_hold_timeout_ms);
        read_float_if(drv, "max_drive_vx", cfg.max_drive_vx);
        read_float_if(drv, "max_drive_vyaw", cfg.max_drive_vyaw);
        read_float_if(drv, "drive_smooth_alpha", cfg.drive_smooth_alpha);
        tune_dirty = true;
    }

    if (cJSON* saf = cJSON_GetObjectItem(root, "safety"); cJSON_IsObject(saf)) {
        read_float_if(saf, "fall_pitch_deg", cfg.fall_pitch_deg);
        read_float_if(saf, "fall_roll_deg", cfg.fall_roll_deg);
        read_float_if(saf, "stand_pitch_deg", cfg.stand_pitch_deg);
        read_float_if(saf, "stand_roll_deg", cfg.stand_roll_deg);
        read_float_if(saf, "fall_hold_ms", cfg.fall_hold_ms);
        read_float_if(saf, "stand_hold_ms", cfg.stand_hold_ms);
        read_float_if(saf, "pickup_vel_limit", cfg.pickup_vel_limit);
        tune_dirty = true;
    }

    if (cJSON* gim = cJSON_GetObjectItem(root, "gimbal"); cJSON_IsObject(gim)) {
        read_float_if(gim, "kp", cfg.gimbal_kp);
        read_float_if(gim, "kd", cfg.gimbal_kd);
        read_float_if(gim, "ff", cfg.gimbal_ff);
        read_float_if(gim, "max_torque", cfg.gimbal_max_torque);
        read_float_if(gim, "detent_kp", cfg.gimbal_detent_kp);
        read_float_if(gim, "detent_max_torque", cfg.gimbal_detent_max_torque);
        tune_dirty = true;
    }

    if (cJSON* hd = cJSON_GetObjectItem(root, "head"); cJSON_IsObject(hd)) {
        read_float_if(hd, "center_raw", cfg.head_center_raw);
        read_float_if(hd, "ticks_per_deg", cfg.head_ticks_per_deg);
        if (cJSON* sp = cJSON_GetObjectItem(hd, "speed"); cJSON_IsNumber(sp)) {
            cfg.head_speed = static_cast<int16_t>(sp->valueint);
        }
        read_float_if(hd, "min_deg", cfg.head_min_deg);
        read_float_if(hd, "max_deg", cfg.head_max_deg);
        read_u8_if(hd, "invert", cfg.head_invert);
        read_float_if(hd, "smooth_alpha", cfg.head_smooth_alpha);
        read_float_if(hd, "max_dps", cfg.head_max_dps);
        read_float_if(hd, "turn_look_gain", cfg.head_turn_look_gain);
        read_u8_if(hd, "torque_enable", cfg.head_torque_enable);
        tune_dirty = true;
    }

    if (cJSON* aud = cJSON_GetObjectItem(root, "audio"); cJSON_IsObject(aud)) {
        read_u8_if(aud, "startup_sound", cfg.startup_sound_enable);
        tune_dirty = true;
    }

    if (tune_dirty) {
        HoverTuningApply(cfg);
        if (cJSON* sv = cJSON_GetObjectItem(root, "save"); cJSON_IsTrue(sv)) {
            HoverTuningSaveToNvs();
        }
    }

#if CONFIG_USE_WYOMING_PROTOCOL
    if (cJSON* wj = cJSON_GetObjectItem(root, "wyoming"); cJSON_IsObject(wj)) {
        if (auto* wy = WyomingProtocol::GetActiveInstance()) {
            auto snap = wy->GetStatusSnapshot();
            std::string name = snap.name;
            std::string area = snap.area;
            int port = snap.port;
            auto mode = snap.wake_mode;

            if (cJSON* it = cJSON_GetObjectItem(wj, "name"); cJSON_IsString(it)) name = it->valuestring;
            if (cJSON* it = cJSON_GetObjectItem(wj, "area"); cJSON_IsString(it)) area = it->valuestring;
            if (cJSON* it = cJSON_GetObjectItem(wj, "port"); cJSON_IsNumber(it)) port = it->valueint;
            if (cJSON* it = cJSON_GetObjectItem(wj, "wake_mode"); cJSON_IsNumber(it)) {
                if (it->valueint == 0) {
                    mode = WyomingProtocol::WakeMode::kManualTrigger;
                } else if (it->valueint == 1) {
                    mode = WyomingProtocol::WakeMode::kHaWakeWord;
#if CONFIG_USE_MICRO_WAKE_WORD
                } else if (it->valueint == 2) {
                    mode = WyomingProtocol::WakeMode::kLocalWakeWord;
#endif
                }
            }
            wy->UpdateConfig(name, area, port, mode);

            auto scfg = snap.smart_listen;
            bool smart_dirty = false;
            if (cJSON* it = cJSON_GetObjectItem(wj, "smart_vad"); cJSON_IsBool(it)) {
                scfg.enabled = cJSON_IsTrue(it);
                smart_dirty = true;
            }
            if (cJSON* it = cJSON_GetObjectItem(wj, "wait_timeout_ms"); cJSON_IsNumber(it)) {
                scfg.wait_timeout_ms = it->valueint;
                smart_dirty = true;
            }
            if (cJSON* it = cJSON_GetObjectItem(wj, "silence_timeout_ms"); cJSON_IsNumber(it)) {
                scfg.silence_timeout_ms = it->valueint;
                smart_dirty = true;
            }
            if (cJSON* it = cJSON_GetObjectItem(wj, "max_listen_ms"); cJSON_IsNumber(it)) {
                scfg.max_listen_ms = it->valueint;
                smart_dirty = true;
            }
            if (smart_dirty) {
                wy->UpdateSmartListenConfig(scfg);
            }
        }
    }
#endif

#if CONFIG_USE_MICRO_WAKE_WORD
    if (cJSON* wwj = cJSON_GetObjectItem(root, "wake_word"); cJSON_IsObject(wwj)) {
        if (auto* mww = Application::GetInstance().GetAudioService().GetMicroWakeWord()) {
            auto wsnap = mww->GetStatusSnapshot();
            float cutoff = wsnap.probability_cutoff;
            int window = wsnap.sliding_window_size;
            if (cJSON* it = cJSON_GetObjectItem(wwj, "cutoff"); cJSON_IsNumber(it)) {
                cutoff = static_cast<float>(it->valuedouble);
            }
            if (cJSON* it = cJSON_GetObjectItem(wwj, "window"); cJSON_IsNumber(it)) {
                window = it->valueint;
            }
            mww->SetConfig(cutoff, window, true);
        }
    }
#endif

    if (cJSON* rcj = cJSON_GetObjectItem(root, "espnow"); cJSON_IsObject(rcj)) {
        auto rc = hover_espnow_get_config();
        if (cJSON* it = cJSON_GetObjectItem(rcj, "enabled"); cJSON_IsBool(it)) rc.enabled = cJSON_IsTrue(it);
        if (cJSON* it = cJSON_GetObjectItem(rcj, "deadzone"); cJSON_IsNumber(it)) rc.deadzone = it->valueint;
        if (cJSON* it = cJSON_GetObjectItem(rcj, "slow_scale"); cJSON_IsNumber(it)) rc.slow_scale = (float)it->valuedouble;
        if (cJSON* it = cJSON_GetObjectItem(rcj, "head_sensitivity"); cJSON_IsNumber(it)) rc.head_sensitivity = (float)it->valuedouble;
        if (cJSON* it = cJSON_GetObjectItem(rcj, "imu_tilt_gain"); cJSON_IsNumber(it)) rc.imu_tilt_gain = (float)it->valuedouble;
        if (cJSON* it = cJSON_GetObjectItem(rcj, "invert_drive"); cJSON_IsBool(it)) rc.invert_drive = cJSON_IsTrue(it);
        if (cJSON* it = cJSON_GetObjectItem(rcj, "invert_turn"); cJSON_IsBool(it)) rc.invert_turn = cJSON_IsTrue(it);
        if (cJSON* it = cJSON_GetObjectItem(rcj, "invert_head"); cJSON_IsBool(it)) rc.invert_head = cJSON_IsTrue(it);
        if (cJSON* it = cJSON_GetObjectItem(rcj, "offline_channel"); cJSON_IsNumber(it)) rc.offline_channel = it->valueint;
        hover_espnow_set_config(rc, true);
    }

#if CONFIG_HOVER_ENABLE_FACE_TRACKING
    if (cJSON* ftj = cJSON_GetObjectItem(root, "face_track"); cJSON_IsObject(ftj)) {
        auto ft = hover_face_track_get_config();
        if (cJSON* it = cJSON_GetObjectItem(ftj, "enabled"); cJSON_IsBool(it)) ft.enabled = cJSON_IsTrue(it);
        if (cJSON* it = cJSON_GetObjectItem(ftj, "wake_to_look"); cJSON_IsBool(it)) ft.wake_to_look = cJSON_IsTrue(it);
        if (cJSON* it = cJSON_GetObjectItem(ftj, "wake_search_scan"); cJSON_IsBool(it)) ft.wake_search_scan = cJSON_IsTrue(it);
        if (cJSON* it = cJSON_GetObjectItem(ftj, "pan_enabled"); cJSON_IsBool(it)) ft.pan_enabled = cJSON_IsTrue(it);
        if (cJSON* it = cJSON_GetObjectItem(ftj, "tilt_enabled"); cJSON_IsBool(it)) ft.tilt_enabled = cJSON_IsTrue(it);
        if (cJSON* it = cJSON_GetObjectItem(ftj, "body_yaw_follow"); cJSON_IsBool(it)) ft.body_yaw_follow = cJSON_IsTrue(it);
        if (cJSON* it = cJSON_GetObjectItem(ftj, "invert_pan"); cJSON_IsBool(it)) ft.invert_pan = cJSON_IsTrue(it);
        if (cJSON* it = cJSON_GetObjectItem(ftj, "invert_tilt"); cJSON_IsBool(it)) ft.invert_tilt = cJSON_IsTrue(it);
        if (cJSON* it = cJSON_GetObjectItem(ftj, "cam_hmirror"); cJSON_IsBool(it)) ft.cam_hmirror = cJSON_IsTrue(it);
        if (cJSON* it = cJSON_GetObjectItem(ftj, "cam_vflip"); cJSON_IsBool(it)) ft.cam_vflip = cJSON_IsTrue(it);
        if (cJSON* it = cJSON_GetObjectItem(ftj, "cam_swap_bytes"); cJSON_IsBool(it)) ft.cam_swap_bytes = cJSON_IsTrue(it);
        if (cJSON* it = cJSON_GetObjectItem(ftj, "return_center"); cJSON_IsBool(it)) ft.return_center = cJSON_IsTrue(it);
        read_float_if(ftj, "score_thresh", ft.score_thresh);
        read_float_if(ftj, "deadzone", ft.deadzone);
        read_float_if(ftj, "pan_kp", ft.pan_kp);
        read_float_if(ftj, "tilt_kp", ft.tilt_kp);
        read_float_if(ftj, "max_step_deg", ft.max_step_deg);
        read_float_if(ftj, "smooth_alpha", ft.smooth_alpha);
        read_float_if(ftj, "body_yaw_head_thresh", ft.body_yaw_head_thresh);
        read_float_if(ftj, "body_yaw_kp", ft.body_yaw_kp);
        read_float_if(ftj, "body_yaw_max_dps", ft.body_yaw_max_dps);
        read_float_if(ftj, "scan_speed_dps", ft.scan_speed_dps);
        read_float_if(ftj, "scan_range_deg", ft.scan_range_deg);
        if (cJSON* it = cJSON_GetObjectItem(ftj, "wake_hold_ms"); cJSON_IsNumber(it)) ft.wake_hold_ms = it->valueint;
        if (cJSON* it = cJSON_GetObjectItem(ftj, "lost_hold_ms"); cJSON_IsNumber(it)) ft.lost_hold_ms = it->valueint;
        if (cJSON* it = cJSON_GetObjectItem(ftj, "lost_return_ms"); cJSON_IsNumber(it)) ft.lost_return_ms = it->valueint;
        if (cJSON* it = cJSON_GetObjectItem(ftj, "loop_delay_ms"); cJSON_IsNumber(it)) ft.loop_delay_ms = it->valueint;
        if (ft.enabled) {
            HoverSetHeadSweep(false);
        }
        bool save = true;
        if (cJSON* sv = cJSON_GetObjectItem(root, "save"); cJSON_IsBool(sv)) {
            save = cJSON_IsTrue(sv);
        }
        hover_face_track_set_config(ft, save);
    }
#endif

    cJSON_Delete(root);

    cJSON* resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddItemToObject(resp, "config", build_config_json());
    esp_err_t res = send_json(req, resp);
    cJSON_Delete(resp);
    return res;
}

// POST /api/config/save
static esp_err_t config_save_handler(httpd_req_t* req) {
    bool ok = HoverTuningSaveToNvs();
    cJSON* resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", ok);
    esp_err_t res = send_json(req, resp);
    cJSON_Delete(resp);
    return res;
}

// POST /api/config/reset
static esp_err_t config_reset_handler(httpd_req_t* req) {
    bool save = true;
    cJSON* body = nullptr;
    BodyReadStatus bst = read_json_body(req, &body);
    if (bst == BodyReadStatus::kSocketError) {
        return ESP_FAIL;
    }
    if (body) {
        if (cJSON* s = cJSON_GetObjectItem(body, "save"); cJSON_IsBool(s)) {
            save = cJSON_IsTrue(s);
        }
        cJSON_Delete(body);
    }
    HoverTuningResetDefaults(save);
    cJSON* resp = cJSON_CreateObject();
    cJSON_AddBoolToObject(resp, "ok", true);
    cJSON_AddItemToObject(resp, "config", build_config_json());
    esp_err_t res = send_json(req, resp);
    cJSON_Delete(resp);
    return res;
}

// POST /api/control
static esp_err_t control_handler(httpd_req_t* req) {
    cJSON* root = nullptr;
    BodyReadStatus bst = read_json_body(req, &root);
    if (bst == BodyReadStatus::kSocketError) {
        return ESP_FAIL;
    }
    if (bst != BodyReadStatus::kOk || !root) {
        httpd_resp_send_err(req, HTTPD_400_BAD_REQUEST, "Invalid JSON");
        return ESP_OK;
    }

    if (cJSON* it = cJSON_GetObjectItem(root, "estop"); cJSON_IsBool(it)) {
        HoverSetEStop(cJSON_IsTrue(it));
    }
    if (cJSON* it = cJSON_GetObjectItem(root, "stop"); cJSON_IsTrue(it)) {
        HoverClearDriveCommand(HOVER_DRIVE_SRC_WEB);
        HoverClearDriveCommand(HOVER_DRIVE_SRC_TRACK);
    }
    if (cJSON* drv = cJSON_GetObjectItem(root, "drive"); cJSON_IsObject(drv)) {
        float cmd_vx = 0.0f, cmd_vyaw = 0.0f;
        if (cJSON* x = cJSON_GetObjectItem(drv, "vx"); cJSON_IsNumber(x)) cmd_vx = (float)x->valuedouble;
        if (cJSON* w = cJSON_GetObjectItem(drv, "vyaw"); cJSON_IsNumber(w)) cmd_vyaw = (float)w->valuedouble;
        HoverSetDriveCommand(HOVER_DRIVE_SRC_WEB, cmd_vx, cmd_vyaw);
    }
    if (cJSON* it = cJSON_GetObjectItem(root, "mode"); cJSON_IsNumber(it)) {
        SetControlMode(it->valueint);
    }
    if (cJSON* it = cJSON_GetObjectItem(root, "gimbal_pitch"); cJSON_IsNumber(it)) {
        SetGimbalPitch((float)it->valuedouble, false);
    }
    if (cJSON* it = cJSON_GetObjectItem(root, "head"); cJSON_IsNumber(it)) {
        HoverSetHeadSweep(false);
        const auto& t = GetHoverTuning();
        target_head_pos = Clip((float)it->valuedouble, t.head_min_deg, t.head_max_deg);
    }
    if (cJSON* it = cJSON_GetObjectItem(root, "head_sweep"); cJSON_IsBool(it)) {
        bool sw = cJSON_IsTrue(it);
#if CONFIG_HOVER_ENABLE_FACE_TRACKING
        if (sw) {
            hover_face_track_set_enabled(false, false);
        }
#endif
        HoverSetHeadSweep(sw);
    }
#if CONFIG_HOVER_ENABLE_FACE_TRACKING
    if (cJSON* it = cJSON_GetObjectItem(root, "face_track"); cJSON_IsBool(it)) {
        bool en = cJSON_IsTrue(it);
        if (en) {
            HoverSetHeadSweep(false);
        }
        hover_face_track_set_enabled(en, false);
    }
#endif
    if (cJSON* it = cJSON_GetObjectItem(root, "move_cm"); cJSON_IsNumber(it)) {
        if (!HoverIsEStop()) {
            stable_pos += static_cast<float>(it->valuedouble) / 100.0f;
        }
    }
    if (cJSON* it = cJSON_GetObjectItem(root, "rotate_deg"); cJSON_IsNumber(it)) {
        if (!HoverIsEStop()) {
            stable_yaw += static_cast<float>(it->valuedouble);
            yaw_ctrl_time = static_cast<float>(esp_timer_get_time() / 1000.0);
        }
    }
    if (cJSON* it = cJSON_GetObjectItem(root, "capture_zero"); cJSON_IsTrue(it)) {
        HoverCapturePitchZero();
    }
    if (cJSON* it = cJSON_GetObjectItem(root, "volume"); cJSON_IsNumber(it)) {
        int vol = it->valueint;
        if (vol < 0) vol = 0;
        if (vol > 100) vol = 100;
        if (auto* codec = Board::GetInstance().GetAudioCodec()) {
            codec->SetOutputVolume(vol);
        }
    }
    if (cJSON* it = cJSON_GetObjectItem(root, "emotion"); cJSON_IsString(it) && it->valuestring) {
        std::string emo = it->valuestring;
        Application::GetInstance().Schedule([emo]() {
            if (auto* d = Board::GetInstance().GetDisplay()) {
                d->SetEmotion(emo.c_str());
            }
        });
    }
    if (cJSON* it = cJSON_GetObjectItem(root, "sound"); cJSON_IsString(it) && it->valuestring) {
        std::string snd = it->valuestring;
        Application::GetInstance().Schedule([snd]() {
            auto& app = Application::GetInstance();
            if (snd == "startup" || snd == "bubble") {
                app.PlaySound(HOVER_STARTUP_SOUND);
            } else if (snd == "success") {
                app.PlaySound(Lang::Sounds::OGG_SUCCESS());
            } else if (snd == "hi" || snd == "chime") {
                app.PlaySound(Lang::Sounds::OGG_HI());
            } else if (snd == "popup") {
                app.PlaySound(Lang::Sounds::OGG_POPUP());
            }
        });
    }
#if CONFIG_USE_WYOMING_PROTOCOL
    if (cJSON* it = cJSON_GetObjectItem(root, "wyoming_listen"); cJSON_IsTrue(it)) {
        if (auto* wy = WyomingProtocol::GetActiveInstance()) {
            wy->TriggerListen();
        }
    }
#endif
    if (cJSON* it = cJSON_GetObjectItem(root, "reboot"); cJSON_IsTrue(it)) {
        Application::GetInstance().Schedule([]() {
            Application::GetInstance().Reboot();
        });
    }

    cJSON_Delete(root);
    char resp_buf[48];
    snprintf(resp_buf, sizeof(resp_buf), "{\"ok\":true,\"estop\":%s}",
             HoverIsEStop() ? "true" : "false");
    httpd_resp_set_type(req, "application/json");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_sendstr(req, resp_buf);
    return ESP_OK;
}

// Legacy GET /api/data preserved for existing tools
static esp_err_t data_handler(httpd_req_t* req) {
    cJSON* root = cJSON_CreateObject();
    cJSON* imu_j = cJSON_CreateObject();
    cJSON_AddNumberToObject(imu_j, "roll", roll);
    cJSON_AddNumberToObject(imu_j, "pitch", pitch);
    cJSON_AddNumberToObject(imu_j, "yaw", yaw);
    cJSON_AddItemToObject(root, "imu", imu_j);

    cJSON* vars = cJSON_CreateArray();
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(target_head_pos));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(0));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(pid_pos.fpKp));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(pid_pos.fpKd));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(pid_vel.fpKp));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(pid_vel.fpKi));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(pid_pit.fpKp));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(kd_pit));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(imu_zero));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(0));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(lqr_k[0]));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(lqr_k[1]));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(lqr_k[2]));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(lqr_k[3]));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(gimbal_kp));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(gimbal_kd));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(gimbal_ff));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(0));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(0));
    cJSON_AddItemToArray(vars, cJSON_CreateNumber(0));
    cJSON_AddItemToObject(root, "vars", vars);

    esp_err_t res = send_json(req, root);
    cJSON_Delete(root);
    return res;
}

// Legacy GET /api/set?i=0&v=1.5 preserved for existing tools
static esp_err_t set_handler(httpd_req_t* req) {
    char buf[100];
    int buf_len = httpd_req_get_url_query_len(req) + 1;
    if (buf_len > 1 && buf_len < (int)sizeof(buf)) {
        httpd_req_get_url_query_str(req, buf, buf_len);
        char param[32];
        int index = -1;
        float value = 0.0f;
        if (httpd_query_key_value(buf, "i", param, sizeof(param)) == ESP_OK) index = atoi(param);
        if (httpd_query_key_value(buf, "v", param, sizeof(param)) == ESP_OK) value = atof(param);

        auto& t = GetHoverTuning();
        switch (index) {
            case 0: target_head_pos = value; break;
            case 1: stable_pos += value; break;
            case 2: pid_pos.fpKp = t.pid_pos_kp = value; break;
            case 3: pid_pos.fpKd = t.pid_pos_kd = value; break;
            case 4: pid_vel.fpKp = t.pid_vel_kp = value; break;
            case 5: pid_vel.fpKi = t.pid_vel_ki = value; break;
            case 6: pid_pit.fpKp = t.pid_pit_kp = value; break;
            case 7: kd_pit = t.pid_pit_kd = value; break;
            case 8: imu_zero = t.imu_zero = value; break;
            case 9: stable_yaw += value; yaw_ctrl_time = (float)(esp_timer_get_time() / 1000.0); break;
            case 10: lqr_k[0] = t.lqr_k[0] = value; break;
            case 11: lqr_k[1] = t.lqr_k[1] = value; break;
            case 12: lqr_k[2] = t.lqr_k[2] = value; break;
            case 13: lqr_k[3] = t.lqr_k[3] = value; break;
            case 14: gimbal_kp = t.gimbal_kp = value; break;
            case 15: gimbal_kd = t.gimbal_kd = value; break;
            case 16: gimbal_ff = t.gimbal_ff = value; break;
            default: break;
        }
    }
    httpd_resp_set_type(req, "application/json");
    httpd_resp_sendstr(req, "{\"ok\":true}");
    return ESP_OK;
}

// POST /mcp - Streamable HTTP MCP Server endpoint (JSON-RPC 2.0)
static esp_err_t mcp_post_handler(httpd_req_t* req) {
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");

    std::string body;
    BodyReadStatus bst = read_body_string(req, body, 16384);
    if (bst == BodyReadStatus::kSocketError) {
        return ESP_FAIL;
    }
    if (bst != BodyReadStatus::kOk) {
        httpd_resp_set_status(req, "400 Bad Request");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"jsonrpc\":\"2.0\",\"id\":null,\"error\":{\"code\":-32700,\"message\":\"Empty or oversized request body\"}}");
        return ESP_OK;
    }

    std::string negotiated_ver;
    auto resp = McpServer::GetInstance().HandleHttpRequest(body, &negotiated_ver);
    if (!negotiated_ver.empty()) {
        httpd_resp_set_hdr(req, "MCP-Protocol-Version", negotiated_ver.c_str());
    }

    if (!resp.has_value()) {
        httpd_resp_set_status(req, "202 Accepted");
        httpd_resp_send(req, nullptr, 0);
        return ESP_OK;
    }

    httpd_resp_set_type(req, "application/json");
    httpd_resp_send(req, resp->c_str(), resp->size());
    return ESP_OK;
}

// GET /mcp - Stateless Streamable HTTP does not expose a standalone GET SSE stream (spec: return 405)
static esp_err_t mcp_get_handler(httpd_req_t* req) {
    httpd_resp_set_status(req, "405 Method Not Allowed");
    httpd_resp_set_hdr(req, "Allow", "POST, DELETE, OPTIONS");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_send(req, nullptr, 0);
    return ESP_OK;
}

// DELETE /mcp - Stateless session termination
static esp_err_t mcp_delete_handler(httpd_req_t* req) {
    httpd_resp_set_status(req, "204 No Content");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_send(req, nullptr, 0);
    return ESP_OK;
}

// OPTIONS /mcp - CORS preflight for browser MCP inspectors
static esp_err_t mcp_options_handler(httpd_req_t* req) {
    httpd_resp_set_status(req, "204 No Content");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Methods", "POST, GET, DELETE, OPTIONS");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Headers", "Content-Type, Accept, Mcp-Session-Id, MCP-Protocol-Version");
    httpd_resp_send(req, nullptr, 0);
    return ESP_OK;
}

// GET /api/camera/snapshot - Latest GC0308 camera frame as JPEG
static esp_err_t camera_snapshot_handler(httpd_req_t* req) {
    uint8_t* jpg_buf = nullptr;
    size_t jpg_len = 0;
    if (!hover_face_track_capture_jpeg(&jpg_buf, &jpg_len, 70) || !jpg_buf || jpg_len == 0) {
        httpd_resp_set_status(req, "503 Service Unavailable");
        httpd_resp_set_type(req, "application/json");
        httpd_resp_sendstr(req, "{\"ok\":false,\"error\":\"Camera snapshot unavailable\"}");
        return ESP_OK;
    }
    httpd_resp_set_type(req, "image/jpeg");
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Access-Control-Allow-Origin", "*");
    esp_err_t res = httpd_resp_send(req, reinterpret_cast<const char*>(jpg_buf), jpg_len);
    free(jpg_buf);
    return res;
}

void hover_debug_server_start(void) {
    if (server != NULL) {
        ESP_LOGW(TAG, "Web server already running");
        return;
    }

    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.server_port = 80;
    config.max_uri_handlers = 20;
    config.stack_size = 6144;
    config.lru_purge_enable = true;
    config.recv_wait_timeout = 3;
    config.send_wait_timeout = 3;

    esp_err_t ret = httpd_start(&server, &config);
    if (ret != ESP_OK) {
        ESP_LOGE(TAG, "Failed to start web server: %s", esp_err_to_name(ret));
        return;
    }

    const httpd_uri_t uris[] = {
        { .uri = "/",                   .method = HTTP_GET,     .handler = index_handler },
        { .uri = "/api/status",         .method = HTTP_GET,     .handler = status_handler },
        { .uri = "/api/config",         .method = HTTP_GET,     .handler = config_get_handler },
        { .uri = "/api/config",         .method = HTTP_POST,    .handler = config_post_handler },
        { .uri = "/api/config/save",    .method = HTTP_POST,    .handler = config_save_handler },
        { .uri = "/api/config/reset",   .method = HTTP_POST,    .handler = config_reset_handler },
        { .uri = "/api/control",        .method = HTTP_POST,    .handler = control_handler },
        { .uri = "/api/camera/snapshot",.method = HTTP_GET,     .handler = camera_snapshot_handler },
        { .uri = "/api/data",           .method = HTTP_GET,     .handler = data_handler },
        { .uri = "/api/set",            .method = HTTP_GET,     .handler = set_handler },
        { .uri = "/mcp",                .method = HTTP_POST,    .handler = mcp_post_handler },
        { .uri = "/mcp",                .method = HTTP_GET,     .handler = mcp_get_handler },
        { .uri = "/mcp",                .method = HTTP_DELETE,  .handler = mcp_delete_handler },
        { .uri = "/mcp",                .method = HTTP_OPTIONS, .handler = mcp_options_handler },
    };

    for (const auto& u : uris) {
        httpd_register_uri_handler(server, &u);
    }

    ESP_LOGW(TAG, "RIG Hover Web & MCP Server started on port 80 (/mcp ready, %u tools)",
             static_cast<unsigned>(McpServer::GetInstance().GetPublicToolCount()));
}

void hover_debug_server_stop(void) {
    if (server != NULL) {
        httpd_stop(server);
        server = NULL;
        ESP_LOGI(TAG, "Web server stopped");
    }
}

bool hover_debug_server_is_running(void) {
    return server != NULL;
}
