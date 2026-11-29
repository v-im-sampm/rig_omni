#ifndef _HOVER_FACE_TRACK_H_
#define _HOVER_FACE_TRACK_H_

#include <cstddef>
#include <cstdint>

struct HoverFaceTrackConfig {
    bool enabled = false;              // Continuous always-on face tracking
    bool wake_to_look = true;          // Auto-enable face tracking during voice Listening/Speaking
    bool wake_search_scan = true;      // Smoothly sweep head to find speaker if no face is in view on wake
    bool pan_enabled = true;           // Head servo horizontal pan tracking
    bool tilt_enabled = true;          // Gimbal pitch vertical tracking (gimbal mode only)
    bool body_yaw_follow = true;       // Wheel yaw rotation when head nears pan threshold (car mode)
    bool invert_pan = false;           // Flip horizontal tracking direction
    bool invert_tilt = false;          // Flip vertical tracking direction
    bool cam_hmirror = false;          // GC0308 sensor horizontal mirror
    bool cam_vflip = false;            // GC0308 sensor vertical flip
    bool cam_swap_bytes = false;       // false = RGB565BE (standard DVP), true = RGB565LE
    bool return_center = true;         // Gently return head/gimbal to 0 deg when face is lost

    float score_thresh = 0.50f;        // Detector confidence threshold [0.20..0.90]
    float deadzone = 0.08f;            // Normalized center deadzone [0.00..0.35]
    float pan_kp = 18.0f;              // Head pan gain (deg per normalized error)
    float tilt_kp = 10.0f;             // Gimbal tilt gain (deg per normalized error)
    float max_step_deg = 12.0f;        // Max single-frame angle step (deg)
    float smooth_alpha = 0.55f;        // EMA filter alpha on face error [0.10..1.0]

    float body_yaw_head_thresh = 22.0f; // Head angle (deg) before car body starts turning
    float body_yaw_kp = 1.4f;           // Body yaw gain (deg/s per deg beyond threshold)
    float body_yaw_max_dps = 55.0f;     // Max autonomous body turn rate (deg/s)

    float scan_speed_dps = 55.0f;       // Wake search scan speed (deg/s)
    float scan_range_deg = 65.0f;       // Wake search scan half-range (deg, clamped to head limits)
    int wake_hold_ms = 2500;            // Keep tracking briefly after conversation ends (ms)

    int lost_hold_ms = 1200;           // Hold current pose after losing face (ms)
    int lost_return_ms = 4000;         // Time before returning to center (ms)
    int loop_delay_ms = 20;            // Yield delay between frames (ms)
};

struct HoverFaceTrackStatus {
    bool initialized = false;
    bool enabled = false;
    bool wake_to_look = true;
    bool wake_active = false;          // True while Wake-to-Look is active due to voice conversation
    bool scanning = false;             // True while sweeping head to locate speaker
    bool active = false;               // True when inference loop is actively running
    bool camera_ok = false;
    bool model_loaded = false;

    bool detected = false;
    int face_count = 0;
    float face_x = 0.0f;               // Normalized [-1..+1], -1 = left, +1 = right
    float face_y = 0.0f;               // Normalized [-1..+1], -1 = top,  +1 = bottom
    int box_x1 = 0;
    int box_y1 = 0;
    int box_x2 = 0;
    int box_y2 = 0;
    int frame_w = 240;
    int frame_h = 240;
    float score = 0.0f;

    float fps = 0.0f;
    float infer_ms = 0.0f;
    float cmd_head = 0.0f;
    float cmd_pitch = 0.0f;
    float cmd_vyaw = 0.0f;
    uint32_t frames_processed = 0;
    uint32_t faces_found = 0;
};

// Lifecycle
bool hover_face_track_start();
void hover_face_track_stop();
bool hover_face_track_is_running();

// Runtime enable toggle (safe from HTTP/MCP/button)
void hover_face_track_set_enabled(bool enable, bool save_to_nvs = false);
bool hover_face_track_is_enabled();

// Thread-safe config & telemetry accessors
HoverFaceTrackConfig hover_face_track_get_config();
void hover_face_track_set_config(const HoverFaceTrackConfig& cfg, bool save_to_nvs = true);
HoverFaceTrackStatus hover_face_track_get_status();

// Capture a JPEG snapshot from the GC0308 camera (reuses latest tracker frame when active).
// On success returns true and allocates *out_buf (caller must free() it).
bool hover_face_track_capture_jpeg(uint8_t** out_buf, size_t* out_len, uint8_t quality = 70);

#endif  // _HOVER_FACE_TRACK_H_
