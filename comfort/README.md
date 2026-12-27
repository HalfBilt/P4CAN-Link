# Comfort features (per-seat seatbelt reminder mute + automatic A/C drying)

Implemented independently in `comfort/comfort_pure.h`, `comfort/comfort_runtime.h` and
`comfort/comfort_web.h`; exposed in the web dashboard as **Features → Comfort** and over
`/api/comfort/stats` + `/api/comfort/update`. Settings live in NVS namespace `features`,
key `comfort` (one `uint32_t` with valid bit `0x80000000`); the existing reset operations
clear them together with the other feature settings.

## 1. Per-seat seatbelt reminder mute (BODY echo-edit)

- Master enable (`beltEnabled`, default off) + 5-bit seat mask (`beltMask`, default 0):
  bit0 driver, bit1 front passenger, bit2 rear left, bit3 rear center, bit4 rear right.
- Only the selected seats' "unbuckled" fields are changed in patched copies of the stock
  frames (the raw RX buffer is never mutated; the patch is sent by the 5 ms `comfortTask`
  right after the stock frame):
  - `0x3C2` `VCLEFT_switchStatus` (mux0, DLC8): `d6[1:0]` driver, `d6[5:4]` rear left,
    `d7[7:6]` rear center: `SWITCH_OFF(1) -> SWITCH_ON(2)`; occupancy bits are untouched.
  - `0x3C3` `VCRIGHT_switchStatus` (DLC7): `d5[1:0]` front passenger, `d5[5:4]` rear center,
    `d5[7:6]` rear right: `1 -> 2`.
  - `0x31A` `VCRIGHT_restraintStatus` (DLC8, additive checksum): `d0[4:3]` front passenger
    `0 -> 1`; only when the stock checksum is valid; checksum recomputed.
  - `0x3A1` `VCFRONT_vehicleStatus` (DLC8, additive checksum): `d3` bit6 driver buckle
    status `-> 1`; `d4[1:0]` driver, `d4[3:2]` passenger, `d4[5:4]` rear left,
    `d4[7:6]` rear center, `d5[1:0]` rear right `OCCUPIED_AND_UNBUCKLED(1) -> 0`
    (SNA `2` is preserved); the 4-bit counter `d6[7:4]` is advanced; the additive seed is
    learned from each stock frame (`d[7] - sum(d[0..6])`) and shown in stats as
    `seed3A1` / `seed3A1Valid`.
- `SNA(0)` / `FAULT(3)` / `SWITCH_FAULT` values are left unchanged.
- Frames are only sent on the physical BODY bus while BODY TX is allowed by the same gate
  as lighting (barrier mutex non-blocking, matching epoch, fresh BODY barrier state,
  `!canUsbPassive()`, all controllers running, non-Summon admission, TLSSC priority yield).
  `P4_COMFORT_BODY_TX_SUPPORTED()` is false for Model Y L profiles; enabling requests then
  return `409 body-tx-unsupported`.
- A sent echo frame seen again within 250 ms (`selfData`/`selfMs`) is ignored as a template.

## 2. Automatic A/C drying (BODY `0x2F3` echo-edit)

- Captures the stock `0x2F3` `UI_hvacRequest` (DLC5) template. **If no stock template has
  been seen, nothing is sent** (no fabricated telemetry).
- "Wet evaporator" memory: A/C requested/feedback running for an accumulated ≥30 s within the
  last 10 minutes (`COMFORT_AC_WET_MIN_MS` / `COMFORT_AC_WET_HOLD_MS`).
- Auto trigger: `acDryEnabled` + transport gate open + P gear fresh + speed 0 + all doors
  closed for ≥15 s + fresh `0x2F3` template + wet memory + A/C not running + driver away
  (`0x3A1` `driverPresent` false after fresh frame, `0x3C2` driver occupancy switch
  `SWITCH_OFF(1)`, or driver door opened while parked then closed) + 60 s cooldown
  (cooldown starts at epoch reset, so auto-dry cannot fire in the first 60 s after boot).
- Echo patch (`comfortPatchHvacDryPure`): `d2[3:0]` blower = 2, `d2[5:4]` recirc = 2
  (FRESH), `d2[7:6]` ACDisable = 1 (OFF), `d3[1:0]` manual defog = 0, `d3[4:2]` power = 1
  (ON), `d3[7:5]` second row = 1 (OFF), `d4[2:1]` keep climate = 0; temperatures and air
  distribution from the stock template are preserved.
- Duration: `acDryMinutes` 1–15 (default 5); stops automatically when elapsed.
- Abort conditions while running: transport gate closed, gear/speed no longer P/0, any door
  open, `0x2F3` template older than 3 s / missing, `0x243` mux0 `hvacACRunning` true for
  ≥5 s, or user stop. Manual "Dry now" requires transport + P gear + speed 0 + fresh template
  (auto-dry enable is not required); manual "Stop" ends a running session.
- Feedback comes from `0x243` `VCRIGHT_hvacStatus` mux0 (fresh ≤3 s) and stock `0x2F3`.

## HTTP API

- `GET /api/comfort/stats` — settings, per-frame template freshness, RX/TX counters, dry
  phase/reason (`acDryReason` string + `acDryPhase` numeric), remaining seconds, trigger
  flags and observed `0x3A1` seed. `bodyTxSupported` reports profile capability.
- `POST /api/comfort/update` — accepts `beltEnabled=0|1`, `beltMask=0..31`,
  `acDryEnabled=0|1`, `acDryMinutes=1..15`, `acDryNow=1|0`.
  Errors: `400 no-setting` / `invalid-*`, `409 body-tx-unsupported`,
  `503 save-failed-or-busy`. On success returns the updated stats JSON (or `{"ok":true}`
  with `fast=1`).

## Verification status

Host unit test `tests/test_comfort.cpp` covers pure frame patching, per-seat echo selection,
own-echo/wrong-bus filtering, TX gating and epoch reset, failed TX accounting, master-off,
manual dry start/stop/abort paths, auto wet → start → done, NVS persistence and HTTP
validation. Firmware compile check passes for the `P4_MY22_LEAN` zh-CN build.

**Unverified on hardware**: whether echoing modified `0x3C2` / `0x3C3` / `0x31A` / `0x3A1`
frames actually suppresses the seatbelt chime; whether `0x2F3` / `0x243` are broadcast
periodically on this 2022 Model Y Legacy BODY bus and whether the HVAC module accepts the
echo-edited `0x2F3`; the actual additive seed used by `0x3A1` on this vehicle. Confirm on a
bench / closed course before relying on either feature.
