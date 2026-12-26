# SmartShift Automatic Gear Shifting

P4-CAN-Universal uses the complete Albert P2.3.0 SmartShift engine across both Model 3/Y Highland/Juniper (V13/V14 `0x678`) and legacy USS/Radar Model 3/Y (V12 `0x229`) across all 5 supported Triple-CAN vehicle topologies (Standard `BODY`/`CHASSIS`/`PARTY` and Model Y L `VH`/`PARTY`).

## Core Capabilities

- **Closed-Loop Shift Transmission & Verification**:
  - Auto-detects HW/SW protocol (`0x678` on V13/V14, `0x229` on V12) or lets you force a specific protocol (`Auto` / `V13` / `V12`).
  - Echo-suppressed (`120 ms` window) TX onto `VEH` (`P4_BODY`) and closed-loop confirmation against `0x118` gear feedback within `500 ms`.
- **Independent Safety Gates**:
  - **2-Frame Debounced Brake Gate** (`0x145`): two consecutive pressed frames within `300 ms`. Optional `gearBrakeSafetyBypassEnabled` override.
  - **2-Frame Debounced Driver Seatbelt Gate** (`0x30A` primary on `PARTY`, `0x3A1` mux 2 fallback on `VEH`): two consecutive buckled frames; entering `P` bypasses the seatbelt gate. Optional `gearSeatbeltSafetyEnabled` toggle.
  - **Speed Gate** (`0x257` 13-bit speed `[(raw13 - 500) * 0.08] km/h`): compares integer km/h against `maxSpeedKph` (`0..8`); opens on 2 consecutive passing frames and drops immediately if exceeded or stale (`> 300 ms`).
  - **Autopilot Gate** (`0x399` state `3..6`): blocks auto-shifting while Autopilot/FSD is active.
  - **Per-Brake Shift Limit & Cooldown**: configurable max shifts per brake hold (`0 = unlimited`) and `100..5000 ms` shift cooldown.
- **Trigger Modes**:
  - **Brake + Steering Wheel (`0x129`)**: resolves CH and VEH steering copies (`>= 10.1°` difference triggers conflict block), captures baseline when speed/brake/gear gates open, supports `D <-> R` toggle and optional `P -> D/R` (`+deg` left = D, `-deg` right = R).
  - **Scroll Wheel (`0x3C2` mux 1)**: edge-triggered Left/Right Up/Down deflections (`None` / `D` / `R` / `P` / `Toggle D/R`), with **Low-Speed One-Shot Brake Credit** (`scrollBrakeAuthorizationEnabled`) that remains valid after releasing the brake until used or speed exits the threshold.
  - **Obstacle Shifting**:
    - **V13/V14**: reads `0x255` gear suggestion and `0x12B` torque direction on `PARTY` while parked (`P`), cleared upon leaving `P`, with optional steering-angle direction confirm.
    - **V12**: fuses front/rear USS (`0x20E`/`0x22E`), sensor faults (`0x32E`/`0x33E`/`0x389`/`0x399`), and front radar (`0x2BA`), with `Near` / `Mid` / `Far` / `Custom` sensitivity presets.
- **Smooth Preset**: one-click tuning (`cooldownMs = 1000`, `D/R angle = 60°`, `P angle = 30°`, `obstacle confirm angle = 30°`).

## Endpoints & Persistence

- `GET /api/smartshift/stats`: returns all configuration fields, active protocol/hardware detection, and live CAN loop diagnostics.
- `POST /api/smartshift/update`: validates and atomically updates settings (`features/autoShiftCfg` NVS v3 blob).
