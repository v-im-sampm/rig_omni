# RIG-Hover Balance, Drive & Head Tuning Guide

This guide explains how RIG-Hover's self-balancing controller works, what each parameter in the **RIG Hover Studio** web UI (`http://rig-hover.local/` or the robot's IP) actually does, and how to diagnose and tune specific behaviors with concrete examples.

---

## 1. Quick Start: Editing & Saving Parameters

All balance, drive, safety, and head parameters can be edited **live in RAM** while the robot is running:

1. Open **RIG Hover Studio** → **Balance & Gimbal** tab (or **Head Movement** tab).
2. Adjust any slider or number box — changes take effect immediately in RAM, **without** writing to flash.
   - Yes, **`lp_vel`** is directly editable here under **Balance Calibration & Friction → `Wheel Vel LPF`** (`0.00` to `0.95`, step `0.02`).
3. **Before experimenting**, click **Export JSON** to download a backup (`rig-hover-tuning.json`).
4. If an experiment goes badly, hit **E-STOP** (or reboot the robot) — unsaved RAM changes automatically revert to the last saved NVS configuration.
5. Once a setup feels good, click **Save All to Flash (NVS)** to persist it across reboots.

---

## 2. How the Balance Controller Works (Mental Model)

In **Balance Car** mode (`control_mode = 0`), `robot_control()` runs at ~166 Hz (~6 ms loop) and computes wheel torque `u` using discrete full-state LQR feedback (`main/boards/hover/robot.cc`):

```text
u = -( K0 * (wheel_x - stable_pos)
     + K1 * (wheel_vx - smoothed_vx)
     + K2 * (pitch - pitch_ref)
     + K3 * dq )
```

Where:
- `wheel_x - stable_pos` — wheel position drift from the latched hold point (meters).
- `wheel_vx - smoothed_vx` — wheel speed error vs. your smoothed drive command.
- `pitch - pitch_ref` — forward/backward body tilt error (degrees).
- `dq` — pitch angular velocity (degrees/second).

Then two post-processing steps apply before sending torque to the KP4012 hub motors:
1. **Stiction compensation**: if `|u| > deadzone_thresh`, `deadzone_boost` is added in the direction of `u`.
2. **Deferred position-hold latch**: while driving (`smoothed_vx ≠ 0`) and while physically braking to a stop, `stable_pos` tracks `wheel_x` until the wheels settle (`|wheel_vx| < 6`, `|pitch - pitch_ref| < 4°`, `|dq| < 25°/s` for 150 ms, or 1.2 s max), preventing position-hold slingshot on stops.

### Three Key Physics Rules to Remember

1. **Start/Stop Lean Ratio (`K1 / K2`)**
   When accelerating or braking, the robot leans by roughly `Δpitch ≈ (K1 / K2) × Δvx`.
   - Smaller `K1 / K2` (e.g., `0.09–0.11`) → crisp, shallow lean on starts/stops (~4–7°).
   - Larger `K1 / K2` (e.g., `0.20`, factory `5 / 25`) → deep 15–25° forward/backward pitching on starts/stops.

2. **Minimum Safe `K1` (Rolling-Drag Floor)**
   Rolling resistance on the KP4012 wheels consumes roughly `1.5` torque units per unit of `wheel_vx`. In steady cruise, actual wheel velocity settles near:
   ```text
   actual_vx ≈ (K1 / (K1 - 1.5)) * max_drive_vx
   ```
   - **Never set `lqr_k1` below `2.5`** — getting close to `1.5` weakens velocity damping and can cause speed runaway.
   - Higher `K1` makes cruise speed track `max_drive_vx` more tightly and improves disturbance rejection.

3. **Motor Breakaway Stiction (`~28–30` torque units)**
   The hub motors do not physically move until `|u| ≈ 28–30`.
   - Keep **`deadzone_thresh + deadzone_boost` safely below `~26`** (e.g., `8 + 12 = 20`). That pre-loads torque across most of the deadband so the robot corrects tiny tilts quickly, without crossing breakaway stiction and causing buzz.

---

## 3. Current Saved Baseline (NVS)

These are the tuned values saved to NVS after live telemetry calibration, compared with factory defaults:

| Group | Web UI Label | Config Key | Factory | Saved Baseline |
|---|---|---|---:|---:|
| **LQR** | LQR K0 (Pos) | `lqr_k0` | `1300` | **`800`** |
| **LQR** | LQR K1 (Vel) | `lqr_k1` | `5.0` | **`4.5`** |
| **LQR** | LQR K2 (Pitch) | `lqr_k2` | `25.0` | **`42.0`** |
| **LQR** | LQR K3 (Rate dq) | `lqr_k3` | `0.40` | **`1.25`** |
| **Calibration** | Pitch Zero (deg) | `imu_zero` | `-2.0` | **`-0.25`** |
| **Friction** | Deadzone Thresh | `deadzone_thresh` | `20` | **`8`** |
| **Friction** | Deadzone Boost | `deadzone_boost` | `10` | **`12`** |
| **Filter** | Wheel Vel LPF | `lp_vel` | `0.70` | **`0.50`** |
| **Drive** | Max Drive Speed | `max_drive_vx` | `80` | **`55`** |
| **Drive** | Drive Smoothing | `drive_smooth_alpha` | `0.25` | **`0.03`** |
| **Safety** | Stand Pitch (deg) | `stand_pitch_deg` | `7.0` | **`10.0`** |
| **Safety** | Stand Roll (deg) | `stand_roll_deg` | `7.0` | **`15.0`** |
| **Safety** | Pickup Vel Limit | `pickup_vel_limit` | `350` | **`500`** |

---

## 4. Parameter Reference

### Balance — LQR State Feedback (`Balance & Gimbal` tab)
- **`LQR K0 (Pos)` (`lqr_k0`)** — Position-hold spring stiffness.
  - *Higher*: stays tightly planted on one spot when idle; resists pushes harder.
  - *Too high*: slow back-and-forth bouncing after stopping or being nudged.
  - *Typical range*: `500 – 1100`.
- **`LQR K1 (Vel)` (`lqr_k1`)** — Wheel velocity feedback & damping.
  - *Higher*: resists wheel coasting/overshoot, keeps cruise speed closer to `max_drive_vx`, increases lean during rapid starts/stops unless `K2` rises with it.
  - *Too low (< 2.5)*: sluggish braking, wide idle roll, risk of velocity runaway.
  - *Typical range*: `3.5 – 6.0`.
- **`LQR K2 (Pitch)` (`lqr_k2`)** — Upright stiffness against body tilt.
  - *Higher*: crisper upright posture, shallower start/stop pitch lean, better bump resistance.
  - *Too high*: sharp twitching or high-frequency oscillation (requires more `K3` damping).
  - *Typical range*: `32 – 55`.
- **`LQR K3 (Rate dq)` (`lqr_k3`)** — Pitch velocity damping (shock absorber).
  - *Higher*: kills pitch overshoot and rocking after starts, stops, and bumps.
  - *Too high*: audible buzzing/shuddering from gyro noise amplified into motor torque.
  - *Typical range*: `0.90 – 1.70`.

### Balance — Calibration, Friction & Filtering
- **`Pitch Zero (deg)` (`imu_zero`)** — Mechanical center-of-gravity angle.
  - Best set by letting her balance or holding her at her natural balance point and clicking **Capture Upright Pitch Zero**, or by watching the average `Pitch` metric while standing still (`vx ≈ 0`) and setting `imu_zero` to match.
- **`Deadzone Thresh` (`deadzone_thresh`) & `Deadzone Boost` (`deadzone_boost`)** — Static friction pre-load.
  - When `|u| > thresh`, adds `±boost`.
  - Keep `thresh + boost` between **`16` and `25`** (below the ~28–30 wheel breakaway friction).
- **`Wheel Vel LPF` (`lp_vel`)** — Exponential low-pass filter on wheel encoder velocity (`vel = lp_vel * vel + (1 - lp_vel) * raw`).
  - *Lower (`0.30–0.50`)*: less phase lag → crisper velocity damping and smaller idle rocking, slightly more encoder step noise.
  - *Higher (`0.65–0.85`)*: smoother velocity signal → quieter on rough floors, but adds ~80–150 ms lag that widens slow rocking.
  - *Sweet spot*: **`0.35 – 0.55`**.
- **`Position Hold When Stopped` (`pos_hold_enable`) & `Pos Hold Max (m)` (`pos_hold_max_err`)**
  - If the robot is pushed farther than `pos_hold_max_err` (default `0.5 m`), position hold resets to the new spot instead of fighting endlessly.

### Drive & Yaw Loop
- **`Max Drive Speed` (`max_drive_vx`)** — Commanded forward/reverse speed at full stick/key deflection (`35–85`).
- **`Drive Smoothing` (`drive_smooth_alpha`)** — Ramp rate applied every 6 ms (`0.02` ≈ 300 ms ramp, `0.03` ≈ 200 ms, `0.05` ≈ 120 ms, `0.25` ≈ 24 ms).
  - Lower values make starts/stops dramatically smoother at the cost of slightly gentler throttle response.
- **`Yaw Kp` (`k_yaw`) & `Max Yaw Torque` (`max_yaw_torque`)** — Heading hold and turning snappiness.
- **`Yaw Hold (ms)` (`yaw_hold_timeout_ms`)** — How long heading hold remains locked after a turn before relaxing to current heading.

### Safety Thresholds
- **`Stand Pitch / Stand Roll` (`stand_pitch_deg` / `stand_roll_deg`)** — Maximum tilt allowed during the 1.5 s stand-up hold (`stand_hold_ms`). If your IMU has a slight roll mounting offset (e.g., `-5°` to `-6°`), keep `stand_roll_deg` at `12–15°`.
- **`Pickup Vel Limit` (`pickup_vel_limit`)** — Wheel speed cutoff when picked up in the air. Keep around `450–550` so brief wheel-spin spikes over floor bumps don't shut off motors while upright.

### Head Movement & CG Compensation (`Head Movement` tab)
- **`CG Pitch Cos` (`head_pitch_comp_cos`)** & **`CG Pitch Sin` (`head_pitch_comp_sin`)**:
  ```text
  pitch_ref = imu_zero * head_pitch_comp_cos * cos(head) + head_pitch_comp_sin * sin(head)
  ```
  Turn on **Sweep Test** while balancing and watch `Pitch` / `Wheel X` on the live oscilloscope. If turning her head left/right makes her roll forward or backward, nudge `CG Pitch Sin` in `0.1` increments until head sweeps cause zero wheel drift.

---

## 5. Step-by-Step Safe Tuning Workflow

1. **Back up first**: Click **Export JSON**.
2. **Use the Live Oscilloscope** (`Control & Telemetry` tab): enable **Pitch**, **Pitch Ref**, **Torque u/10**, and **Wheel Vel/2**.
3. **Change one parameter at a time** in small steps:
   - `lqr_k0`: steps of `100`
   - `lqr_k1`: steps of `0.3 – 0.5`
   - `lqr_k2`: steps of `3 – 5`
   - `lqr_k3`: steps of `0.10 – 0.15`
   - `lp_vel`: steps of `0.05`
   - `deadzone_boost`: steps of `2`
   - `imu_zero`: steps of `0.1°`
   - `drive_smooth_alpha`: steps of `0.01`
4. **Test in this order**:
   1. Idle standing (10 seconds hands-off)
   2. Gentle nudge forward/back by hand (should recover in 1–2 cycles)
   3. Start → cruise → stop (forward and backward)
   4. Quick forward ↔ reverse direction change
   5. Turns + head rotation
5. **Save**: Click **Save All to Flash (NVS)** only after all 5 checks feel solid.

---

## 6. Hypothetical Scenarios & Tuning Recipes

### Example 1: Slow Back-and-Forth Rocking at Rest (~0.6–1.2 Hz, ±1–3 cm)
- **Oscilloscope clue**: `Pitch` smoothly swings ±1° while `Wheel Vel` sits flat at `0` for ~0.4 s, then jumps to `±10` as `Torque u` crosses `±30`.
- **Diagnosis**: Motor stiction limit cycle (wheels stick until `|u| ≈ 30`, then break loose and overshoot because of velocity filter lag).
- **What to adjust**:
  1. Lower **`Wheel Vel LPF` (`lp_vel`)** from `0.50` → `0.40` → `0.35` (reduces lag so velocity damping catches the roll sooner).
  2. Nudge **`Deadzone Boost`** up by `+2` at a time (e.g., `12 → 14`), keeping `deadzone_thresh + deadzone_boost ≤ 25` (e.g., `thresh = 6, boost = 16` = `22`).
  3. If she still rocks ~1–2 cm, bump **`LQR K1 (Vel)`** by `+0.5` (e.g., `4.5 → 5.0`) and **`LQR K2`** by `+4` (`42 → 46`) to keep the start/stop lean ratio constant.

### Example 2: Fast Buzzing / Shuddering Wheels at Rest (> 4 Hz)
- **Oscilloscope clue**: `Torque u` rapidly flips `+ / -` every sample (`dq` jittery, audible motor whine/buzz).
- **Diagnosis**: Over-aggressive stiction boost, too-high `K3`, or too-low `lp_vel` letting encoder quantization noise into the loop.
- **What to adjust**:
  1. First, drop **`Deadzone Boost`** by `-3` to `-4` (e.g., `12 → 8`) or raise **`Deadzone Thresh`** (`8 → 10`).
  2. If buzzing persists, raise **`Wheel Vel LPF` (`lp_vel`)** by `+0.10` (e.g., `0.35 → 0.45`).
  3. If pitch itself shudders, lower **`LQR K3 (Rate dq)`** by `-0.15` (e.g., `1.40 → 1.25`).

### Example 3: Increasing Top Speed Without Bringing Back Start/Stop Wobble
- **Goal**: Make her cruise noticeably faster (e.g., across a large room) while staying smooth on starts and stops.
- **What to adjust**:
  1. Increase **`Max Drive Speed` (`max_drive_vx`)** in steps of `+10` (`55 → 65 → 75`).
  2. Keep **`Drive Smoothing` (`drive_smooth_alpha`)** low (`0.025 – 0.035`) so the faster target speed ramps up smoothly over ~200–250 ms instead of jerking.
  3. If higher-speed stops lean back too far (`> 10°`), either:
     - Raise **`LQR K2 (Pitch)`** slightly (`42 → 48`) and **`LQR K3`** (`1.25 → 1.40`) to stiffen pitch against braking lean, **or**
     - Lower **`Drive Smoothing`** one notch (`0.03 → 0.025`).
  4. On fast runs, verify **`Pickup Vel Limit`** (`500`) is well above your peak cruise `Wheel Vel` (if cruising at `120+`, raise `pickup_vel_limit` to `600`).

### Example 4: Driving on Carpet vs. Hardwood / Tile
- **On carpet (higher rolling resistance, softer traction)**:
  - She may feel sluggish to start or drift slightly before stopping.
  - Try: `deadzone_boost` `+2 to +4` (more torque to overcome carpet pile), `lqr_k1` `+0.5` (`4.5 → 5.0`), `max_drive_vx` `+10` (`55 → 65`).
- **On slick hardwood / tile (low friction, easy wheel spin)**:
  - Too much `deadzone_boost` or `lqr_k2` can cause micro-chatter or wheel slip on rapid braking.
  - Try: `deadzone_boost` `-2` (`12 → 10`), `drive_smooth_alpha` `0.025`, `lp_vel` `0.50–0.55`.
- *Tip*: Use **Export JSON** to keep separate `hover-hardwood.json` and `hover-carpet.json` profiles and load them with **Import JSON**.

### Example 5: Slow Creep Forward or Backward When Idle
- **Oscilloscope clue**: `Wheel Vel` sits steadily at `+4` to `+10` for seconds with `Pitch` consistently off `Pitch Ref` by `0.5°–1.5°`.
- **Diagnosis**: `imu_zero` doesn't match the true mechanical balance angle (or `lqr_k0` is too soft to arrest creep).
- **What to adjust**:
  1. Watch the live **Pitch** number while standing on a level floor (average over 5 seconds) and set **`Pitch Zero (deg)`** to that value (or hold her at the balance point and click **Capture Upright Pitch Zero**).
  2. Ensure **`Position Hold When Stopped`** is checked and **`LQR K0 (Pos)`** is at least `600–800`.
  3. If she only drifts when her **head is turned off-center**, run **Head Movement → Sweep Test** and adjust **`CG Pitch Sin`** (`±0.1` steps) until she stays centered at `-60°`, `0°`, and `+60°`.

### Example 6: Won't Enter Balance Mode or Shuts Off Over Floor Transitions
- **Won't enter Balance Mode**: Check live **Pitch** and **Roll** while holding her upright. Both `|Pitch| < stand_pitch_deg` and `|Roll| < stand_roll_deg` must hold continuously for `stand_hold_ms` (1.5 s). If `Roll` reads `-5°` to `-6°` when visually level, keep **`Stand Roll`** at `15°`. Also verify **IMU OK** (takes ~5 s after boot) and **E-STOP** is cleared.
- **Cuts out over bumps/rugs while still upright**: A wheel briefly unloading spikes `Wheel Vel` past `pickup_vel_limit`. Raise **`Pickup Vel Limit`** (`500 → 600`) so real falls still cut off via `fall_pitch_deg` / `fall_roll_deg` while bumps don't trigger false cutoffs.

---

## 7. Quick Symptom → Knob Cheat Sheet

| Symptom | First Knob to Try | Second Knob to Try |
|---|---|---|
| Slow 0.5–1.2 Hz idle rock | Lower `lp_vel` (`-0.05`) | Raise `deadzone_boost` (`+2`, keep `thresh+boost ≤ 25`) |
| Fast idle buzz / wheel whine | Lower `deadzone_boost` (`-3`) | Raise `lp_vel` (`+0.10`) or lower `lqr_k3` (`-0.15`) |
| Big pitch whip on start/stop | Lower `drive_smooth_alpha` (`-0.01`) | Raise `lqr_k2` (`+4`) & `lqr_k3` (`+0.15`) |
| Bounces backward after stopping | Lower `lqr_k0` (`-150`) | Lower `drive_smooth_alpha` (`-0.01`) |
| Slowly creeps away when idle | Re-capture `imu_zero` | Raise `lqr_k0` (`+150`) |
| Too slow | Raise `max_drive_vx` (`+10`) | Raise `lqr_k1` (`+0.5`) & `lqr_k2` (`+4`) |
| Drifts when head turns | Tune `head_pitch_comp_sin` (`±0.1`) | Tune `head_pitch_comp_cos` (`±0.05`) |
| Cuts out over small bumps | Raise `pickup_vel_limit` (`+100`) | Raise `lqr_k3` (`+0.15`) |
| Hard to lock into Balance Mode | Raise `stand_roll_deg` / `stand_pitch_deg` | Lower `stand_hold_ms` (`1500 → 1000`) |
