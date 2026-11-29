#ifndef __ROBOT_H
#define __ROBOT_H
#include "motor.h"
#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#define FLASH_ZERO_POS_ADDR 0xFFF000
#define PI 3.14159f

typedef struct
{
    float fpDes;
    float fpFB;
    float fpKp;
    float fpKi;
    float fpKd;
    float fpE;
    float fpPreE;
    float fpSumE;
    float fpU;
    float fpUMax;
    float fpEMax;
    float fpEMin;
    float fpUp;
    float fpPMax;
    float fpUi;
    float fpIMax;
    float fpUd;
    float fpDMax;
} PID;

// Persistent tuning configuration for RIG-Hover balancing, drive, gimbal & head control.
typedef struct
{
    uint32_t magic;
    uint16_t version;
    uint16_t reserved;

    // Balance controller
    uint8_t balance_algo;       // 0 = LQR, 1 = Cascaded PID
    uint8_t pos_hold_enable;    // 1 = hold wheel position when stopped
    uint8_t head_invert;        // 1 = invert head servo direction
    uint8_t head_torque_enable; // 1 = EM3 head servo torque enabled

    float lqr_k[4];             // [pos, vel, pitch, pitch_rate]
    float pid_pos_kp;
    float pid_pos_ki;
    float pid_pos_kd;
    float pid_vel_kp;
    float pid_vel_ki;
    float pid_vel_kd;
    float pid_pit_kp;
    float pid_pit_kd;
    float dq_u_max;

    float imu_zero;             // Mechanical balance zero pitch (deg)
    float head_pitch_comp_cos;  // Pitch ref cos(head) multiplier (default 1.0)
    float head_pitch_comp_sin;  // Pitch ref sin(head) lateral CG trim (default 0.0)
    float deadzone_thresh;      // Wheel torque deadzone boost threshold (default 20.0)
    float deadzone_boost;       // Wheel torque stiction boost (default 10.0)
    float max_balance_torque;   // Clamp on balance torque output (default 1000.0)
    float lp_vel;               // Wheel velocity low-pass filter alpha [0..0.98]
    float pos_hold_max_err;     // Position hold reset error (m, default 0.5)

    // Yaw & drive dynamics
    float k_yaw;                // Closed-loop yaw P gain
    float max_yaw_torque;       // Clamp on yaw differential torque
    float yaw_hold_timeout_ms;  // How long after yaw cmd before yaw tracks heading
    float max_drive_vx;         // Max commanded forward/back speed
    float max_drive_vyaw;       // Max commanded turn rate (deg/s)
    float drive_smooth_alpha;   // Drive command smoothing alpha [0.05..1.0]

    // Fall / stand / pickup safety thresholds
    float fall_pitch_deg;
    float fall_roll_deg;
    float stand_pitch_deg;
    float stand_roll_deg;
    float fall_hold_ms;
    float stand_hold_ms;
    float pickup_vel_limit;

    // Gimbal mode tuning
    float gimbal_kp;
    float gimbal_kd;
    float gimbal_ff;
    float gimbal_max_torque;
    float gimbal_detent_kp;
    float gimbal_detent_max_torque;

    // Head movement tuning
    float head_center_raw;      // EM3 raw center position (default 1500.0)
    float head_ticks_per_deg;   // EM3 raw ticks per degree (default 10.0)
    int16_t head_speed;         // EM3 servo velocity setting (default 1300)
    uint8_t startup_sound_enable;  // Play startup sound on boot (0=muted, 1=enabled)
    uint8_t head_pad;
    float head_min_deg;         // Minimum head angle (deg, default -75.0)
    float head_max_deg;         // Maximum head angle (deg, default +75.0)
    float head_smooth_alpha;    // Exponential smoothing alpha [0.02..1.0]
    float head_max_dps;         // Max slew rate (deg/s, default 360.0)
    float head_turn_look_gain;  // Auto-look into turns (deg per deg/s of vyaw)
} HoverTuningConfig;

// Drive command source IDs for multi-source arbitration (higher index = higher priority)
enum HoverDriveSource {
    HOVER_DRIVE_SRC_TRACK  = 0,  // Autonomous face tracking (lowest priority)
    HOVER_DRIVE_SRC_WEB    = 1,  // Web UI joystick / keyboard
    HOVER_DRIVE_SRC_ESPNOW = 2,  // Physical ESP-NOW transmitter (highest priority)
    HOVER_DRIVE_SRC_COUNT  = 3,
};

void robot_control();
float Clip(float fpValue, float fpMin, float fpMax);
void lulu_ble_on_rx_bytes(const uint8_t* data, size_t len);
void InitializeController();
void SetControlMode(int mode);
bool SetGimbalPitch(float angle, bool relative);
bool SetGimbalPitchQuiet(float angle, bool relative);

// Tuning & control API
HoverTuningConfig& GetHoverTuning();
void HoverTuningLoadDefaults(HoverTuningConfig& cfg);
void HoverTuningApply(const HoverTuningConfig& cfg);
bool HoverTuningSaveToNvs();
bool HoverTuningLoadFromNvs();
void HoverTuningResetDefaults(bool save_to_nvs);

void HoverSetEStop(bool estop);
bool HoverIsEStop();
void HoverCapturePitchZero();
void HoverSetDriveCommand(int source, float cmd_vx, float cmd_vyaw);
void HoverClearDriveCommand(int source);
bool HoverIsManualDriveActive();
void HoverSetHeadSweep(bool enable);
bool HoverIsHeadSweepActive();

extern int control_mode;
extern int robot_state;
extern float gimbal_pitch_target;
extern float gimbal_kp;
extern float gimbal_kd;
extern float gimbal_ff;
extern float vx;
extern float vyaw;
extern float q_head;
extern float target_head_pos;
extern float filtered_head_pos;
extern float active_pitch_ref;
extern float active_balance_u;
extern float dq_u_max;
extern uint8_t isIMUInit;
extern float imu_zero;
extern float stable_pos;
extern float stable_yaw;
extern float k_yaw;
extern float kd_pit;
extern float lp_vel;
extern float yaw_ctrl_time;
extern PID pid_pos;
extern PID pid_vel;
extern PID pid_pit;
extern float lqr_k[4];

extern float wheel1_vel;
extern float wheel2_vel;
extern float wheek_vx;
extern float wheel1_x;
extern float wheel2_x;
extern float wheel_x;
extern int last11Pos;
extern int last21Pos;
extern float tor1;
extern float tor2;
extern int rx_index;

#endif
