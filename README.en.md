# P4CAN Link

Tesla CAN firmware, embedded web console and Android / iOS apps for the **2022 Model Y (Model Y Legacy, HW3, physical stalks)**.
Hardware: ESP32-P4 + ESP32-C6 (ESP-Hosted over SDIO), 32 MB flash, PSRAM, three CAN buses (`BODY`, `CHASSIS`, `PARTY`).

- **Stable release**: firmware `v3.5.1-Link`, apps `3.5.1` (Shell 26), built-in UI `v30510`, hot-update `minShell=21`
- Repository: `https://github.com/HalfBilt/P4CAN-Link`
- License: GPL-3.0-or-later (see [LICENSE](LICENSE) and [THIRD_PARTY.md](THIRD_PARTY.md))
- Full Chinese documentation: [README.md](README.md)

## Online demo

- **Demo page**: https://halfbilt.github.io/P4CAN-Link/demo/ (web console + App UI, mock data, no board required)
- Every UI change is rebuilt into `docs/demo/` by `tools/build_demo.py`; GitHub Actions commits it automatically.
- Local rebuild: `python tools/build_demo.py`, then open `docs/demo/index.html`.

## v3.5.1 highlights

- **Standard AP lane change (`0x293`) no longer gated by the lab master switch** (`auto_lane_change_enable_pure.h`): the gate now only checks the feature switch, DAS state validity and AP active state; lab endpoints are registered again in `web_api.h`.
- **Driving tab regrouped by dependency layer** (`apps/app_ui.html`): 基础智驾 (no EAP) / EAP 解锁 / EAP 增强 / 域控监测, with the `0x293` lane-change card moved into basic driving, NOA auto-blink and confirm-free `0x3F8` grouped under EAP enhancement, and finer dependency gating (global module switch, restore master, anti-restart master and sub-options).

## v3.5.0 highlights

- **0x331 restore and anti-restart now linked** (`tlssc_norestart.h`): enabling 0x331 restore automatically enables anti-restart protection and disabling it turns protection off; sub-options require restore to be active; new factory EAP/FSD option for cars that already own it.
- **Unified 0x3FD MUX1 overlay engine** (`vehicle_logic.h`): DMS suppression and vision speed-limit unlock now keep working with R79 off via a shared fast-echo/silence-reinject engine; R79 bit rewriting only applies when R79 is enabled.
- **BLE command fast path** (`p4_ble_bridge.h`): `set ...` commands run in-process instead of looping through 127.0.0.1:80, with one retry on transient timeouts; BLE broadcast is no longer muted during STA attempts.
- **OTA / Wi-Fi deadlock fix** (`p4_ble_bridge.h`, `web_api.h`): removed `WiFi.disconnect(true)` / `WIFI_OFF` before flashing (deadlocks ESP-Hosted C6 SDIO); Wi-Fi uplink stops background 25 s STA retries; BLE small chunk pulls no longer set `p4WifiLargeTxActive`.
- **Capture export validation** (`MainActivity.java`, `BridgeViewController.swift`, `web_api.h`): empty exports are now rejected with `no-capture-data` instead of writing empty files; small BLE chunks (`limit <= 500`) keep the bridge task alive.
- **UI**: 0x331 section reorganized into restore (master) + linked anti-restart card with collapsible advanced options and factory EAP toggle.

## v3.4.9 highlights

- **FastBoot snapshot v3** (`ultra_fast_boot.h`, `tlssc_norestart.h`): the snapshot now also stores and restores `tlssNrBanned` and `tlssNrWindowSec`; `tlssNrSetWindowSec()` invalidates the snapshot so cold boot can no longer lose the banned state or window length.
- **Bus-off recovery hardening** (`can_runtime.h`): `twai_initiate_recovery_v2()` is now protected by `canTxBarrierMutex` and clears leftover TX queue entries first.
- **Watchdog and Wi-Fi fixes** (`P4CAN-Link.ino`, `p4_uplink.h`): the 90 s web watchdog is skipped while Wi-Fi is asleep; STA attempts apply the C6 `11b/g/n` radio restriction (no 802.11ax), and OTA/large transfers force `WIFI_PS_NONE`.
- **NAG abort guard** (`can_core.h`): torque injection stops when `DAS_autopilotState == 8 (ABORTING)`.
- README / UI notes now reflect that Wi-Fi idle auto-sleep defaults to off on ESP32-P4+C6.

## v3.4.8 highlights

- **Non-EAP features no longer locked when 0x331 / EAP is off**: `canUsbLoadMode()` and `setCanTxAdministrativeHold(false)` now run after NVS init and first migration (cold boot / new boards previously stuck in LISTEN_ONLY); `0x399` removed from the exclusive fingerprint table and `0x370`/`0x38E` act as PARTY self-votes only, eliminating false harness-mismatch TX lockout; `0x3F5` turn-signal bits corrected to `P4_BODY d[6] bits 2..3 / 4..5` plus hazard `d[0] bit4`.
- **Hands-on torque aligned with the community safety baseline** (`can_core.h`): preventive `1.00~1.25 Nm` / urgent `1.25~1.50 Nm`, human yield at `1.50 Nm`, keeping the 2500 ms AP-engage and 1500 ms ALC/turn-signal yield windows.
- **0x331 park keep-alive respects cabin sleep** (`door_hazard.h`, `tlssc_norestart.h`): optional P-gear 100 ms keep-alive only runs while someone is in the cabin or a door is open; stops automatically when all doors are closed and the cabin is confirmed empty.
- **OTA and capture export hardening**: `prepareCanForMaintenance()` no longer returns early with CHASSIS still running; OTA stops capture first, quiesces Wi-Fi after HTTP 200, calls `Update.begin(totalSize, U_FLASH)` with `webBeat++` every 4 KB; paced export tuned to `1400 B / 4 ms` with 10 ms backoff and chunked CSV flow control.
- **UI option regrouping** (`apps/app_ui.html`): driving tab now separates basic no-EAP features, EAP/anti-restart, traffic-light and advanced domain control, with EAP dependencies and mutual exclusions labelled.

## v3.4.7 highlights

- **R79 injection is now an opt-in master switch** (`vehicle_logic.h`, `web_api.h`): `r79Enabled` defaults to off and is exposed via `/api/r79/stats` (`enabled`) and `/api/r79/update?enabled=0|1`; the App adds a toggle in the R79 detail sheet. `r79Hw3Enabled` now defaults to on (stock `bit47`).
- **Gentler hands-on torque profile** (`can_core.h`, `runtime_gate_pure.h`): preventive `0.65~0.95 Nm` / urgent `0.95~1.25 Nm`, longer `4.5~8.0 s` cycle, human-torque yield threshold lowered to `1.00 Nm`; torque injection now pauses on turn signals (`0x3F5` + 1500 ms settle) and for 2500 ms after AP engagement.
- **TLSSC off switches really turn off** (`tlssc_norestart.h`): disabling restore/banned mode also clears the legacy `chinaRestoreEnabled` flag and resets retry counters so 0x331 injection cannot linger.
- README now documents every feature switch and option with defaults.

## v3.4.6 highlights

- **UI style polish (`apps/app_ui.html`)**: refined Apple HIG card styles and home layout (showcase stage, energy bar, dock cells, section headers), unified dark-theme color variables, an offline state for the connection bar, and cleaner category pills.
- No firmware or native shell changes; the hot-update bundle is bumped to `30460`.

## v3.4.5 highlights

- **OTA page validation (`apps/app_ui.html`)**: local firmware files are pre-checked for the 0xE9 image magic and the 4.5 MB app partition limit, cached firmware shows partition usage, and board OTA diagnostics refresh automatically.
- **Capture preview & overflow display**: frame polling only runs when real-time decode is checked, and the status bar shows staging overflow (`dropped`).
- **Build verification gates (`tools/build_release.py`)**: post-build hard checks for OTA magic/size, 32 MB merged layout, byte-exact embedded HTML match against `index_html.h`, and TinyCrypt ECC link ownership; manifest records `html_sha256`.

## v3.4.4 highlights

- **Lock-free capture engine (`feifan_capture.h`)**: CAN RX path never disables interrupts or touches PSRAM; each bus writes to its own internal-SRAM SPSC ring (3 x 256 frames, 12 KB, 128-frame fallback), queue full counts as `dropped`; a Core 0 prio-1 task drains batches every 5 ms into the up-to-16 MB PSRAM ring with smart dedup under a FreeRTOS mutex; export drains SRAM and freezes the buffer.
- **Large export watchdog feed (`web_api.h`)**: `/api/can-errors` and capture frame reads use paced writes with `webBeat++`, stop on OTA, and expose `dropped` in capture stats.

## v3.4.3 highlights

- **Wi-Fi OTA hardening (`p4_ble_bridge.h`, `P4CAN-Link.ino`, `MainActivity.java`, `BridgeViewController.swift`)**: BLE advertising is stopped and connected clients are dropped before Wi-Fi OTA with a 150 ms HCI drain; the App disconnects BLE and waits 450 ms before uploading, then reconnects after; OTA download is cached on-device (verified and reused); background polling freezes during OTA; OTA stall watchdog 65 s to 45 s; HTTP 200 is sent before the Flash commit.
- **CAN fingerprint fix (`p4_can.h`)**: `0x370` / `0x38E` are no longer treated as PARTY-exclusive fingerprints, avoiding false mismatch locks on 2024 Model 3 Highland Long Range.

## v3.4.2 highlights

- **GitHub Pages auto-deploy (`.github/workflows/demo.yml`, `docs/.nojekyll`, `tools/build_demo.py`)**: the demo workflow now builds, commits `docs/demo/`, uploads `docs/` and deploys to GitHub Pages via `configure-pages` / `upload-pages-artifact` / `deploy-pages`; legacy dashboard mock code removed from `build_demo.py` and `.nojekyll` is ensured automatically.
- **Device page UI cleanup (`apps/app_ui.html`)**: sleep/startup-delay settings folded into one section, shortened labels, fixed mismatch-guard switch styling.
- **Firmware cleanup (`p4_can.h`, `p4_network.h`)**: removed unused mismatch hit counter and deduplicated Wi-Fi TX power application.

## v3.4.1 highlights

- **Wi-Fi OTA flow rework (`web_api.h`, `p4_ble_bridge.h`)**: BLE advertising and bridge tasks are quiesced before Wi-Fi OTA, 4 KB cooperative yields keep SDIO flowing, and HTTP 200 is returned before the PSRAM-to-Flash commit so the UI no longer hangs at 100%; CAN tasks and 0x331 keep-alive stop before Flash erase.
- **CAN harness mismatch guard (`p4_can.h`, `P4CAN-Link.ino`, `web_api.h`, App)**: multi-vote mismatch detection with per-bus immunity, updated exclusive-ID fingerprints (0x243/0x343/0x3E2/0x3E3/0x3C2 for BODY, 0x3FC/0x499/0x399 for CHASSIS), NVS-persisted guard toggle and reset via `/api/system/can-mismatch-guard`.
- **Wi-Fi 11 dBm low-power option returns** (`ultra_wifi_sleep.h`, `p4_network.h`, `web_api.h`, App device page).
- **Autopark & comfort tuning (`autopark_assist.h`, `comfort/comfort_runtime.h`)**: echo guard windows tightened to 4 ms / 3 ms, 40 ms keep-alive override for counter-less 0x3C2/0x102, comfort self-echo window 250 ms to 15 ms.
- **Reading-light macros (`reading_light_macro.h`, App)**: added mirror fold/unfold toggle and passenger seat occupied/unoccupied toggle; rear fog 20-flash is now start/stop.

## v3.4.0 highlights

- **Reading-light macros simplified (`reading_light_macro.h`, `apps/app_ui.html`)**: each side now configures one tap count (2/3/4) plus one action and fires immediately at 0 ms; action list trimmed to 13 entries (preheat, glovebox, trunk, frunk, mirror fold/unfold, no-hands-on, continuous AP, NOA auto-blink, rear fog 20-flash, high-beam strobe, passenger seat occupied/unoccupied).

## v3.3.9 highlights

- **Reading-light macro hotkeys (`reading_light_macro.h`, `can_runtime.h`, `web_api.h`)**: listens to BODY `0x03E2` physical button rising edges (left `d[1] bit 6`, right `d[1] bit 7`) and maps 2/3/4 taps per side to actions such as battery preheat, no-hands-on, continuous AP, NOA auto-blink, high-beam strobe, rear fog 20-flash, door hazard and P-gear body/seat controls; NVS persisted, executed asynchronously on Core 1, with `GET /api/reading-macro/status` and `POST /api/reading-macro/config`.
- **Unified Web/App UI source (`tools/build_dashboard.py`, `tools/build_demo.py`)**: the embedded Web console now builds from `apps/app_ui.html` with safe HTML/CSS/JS compaction and gzip -9 (149,779 bytes, down from ~232 KB), the demo builder uses the same unified source, and README screenshots cover the 8 unified views (light and dark).

## v3.3.8 highlights

- **0x331 three-stage suppression (`tlssc_norestart.h`, `P4CAN-Link.ino`)**: 0-2.5 s at 50 Hz, 2.5-12 s at 20 Hz, optional 12-60 s long tail at 10 Hz (`longTail`); independent 0x331 silent-wake trigger after 15 s (`silWake`); default boot burst mode 3; immediate zero-delay double-frame prime as soon as the CHASSIS driver is ready; stock 0x331 echo doubled with +60 ms x2 reinforce; bus-quiet cutoff relaxed to 3 s.
- **Summon now opt-in (`summon_range_unlock.h`, `apps/app_ui.html`)**: disabled by default and persisted in NVS (`sru` namespace); App control tab adds an experimental fold with an explicit enable switch.
- **Removed Wi-Fi 11 dBm low-power option** (`ultra_wifi_sleep.h`, `p4_network.h`, `web_api.h`); AP TX power returns to 15 dBm (17.5 dBm with uplink).

## v3.3.7 highlights

- **AP auto-wiper suppression (`ap_wiper_suppress.h`, `lighting/lighting_runtime.h`, `web_api.h`)**: clears `0x3E9` `DAS_wiperSpeed` (byte0 bits 7..4) while AP is active or always (selectable), yields for 20 s when a manual wiper press is detected on `0x249`; new `GET/POST /api/wiper`, exposed in the App comfort section.
- **Wi-Fi 11 dBm low-TX thermal mode (`p4_network.h`, `ultra_wifi_sleep.h`, `web_api.h`)**: optional 11 dBm AP TX power to cut C6/C5 heat, 10 s grace after config change before drive auto-off.
- **No-hands-on (免接管) rename & torque pulse (`web_api.h`, `apps/app_ui.html`)**: renamed from AP NAG, 0x370 smooth trapezoid torque pulse with >1.25 Nm manual override.
- **Boot/recovery/storage hardening (`ultra_fast_boot.h`, `ultra_recovery.h`, `ultra_storage_guard.h`, `can_core.h`, `service_settings.h`, `tlssc_norestart.h`)**: packed CRC32 + FNV-1a(FW_VERSION) NVS fast-boot snapshot (`p4meta/fastboot`), centralized CAN recovery transient-state reset, mutex-serialized NVS writes across Web/BLE/tasks, and CAN core/TLSSC refinements.

## v3.3.6 highlights

- **0x331 no-restart engine: 4-way boot/wake burst policy (`tlssc_norestart.h`)**: NVS `bstMode` selects off (echo-only) / burst 1 frame on first CHASSIS frame / 50 Hz for 3 s after first frame / 50 Hz for 3 s immediately at boot; event-driven stock echo + `+200ms × 3` reinforce, 12-slot 25 ms software echo filter, D/R/N driving-gear lockout, optional P-gear 100 ms keep-alive, and P-gear keep-alive during OTA.
- **CAN harness protection & bench self-test (`p4_can.h`, `pin_config.h`, `web_api.h`)**: CHASSIS default pins moved to GPIO 22/23, exclusive-ID bus mismatch detection with zero-TX fuse and App banner, 80 µs loopback/short self-test on bench power, TX driven recessive before CAN init/on driver stop, bitmask whitelist guard for body control frames, OTA pauses BODY/PARTY while CHASSIS answers `0x331`.
- **Thermal & driving safeguards (`ultra_wifi_sleep.h`, `lighting/lighting_runtime.h`, `p4_ble_bridge.h`, `vehicle_telemetry.h`, `service_settings.h`)**: Wi-Fi auto-off after 3 s in D/R (restores 2 s after parked), left-stalk long-pull >=1000 ms toggles high-beam strobe (10 s cap), BLE OTA blocked while driving, chip temperature telemetry (`0x353` / `0x5E9` / `0x3FC` / `0x499`), `0x339` service mode Park-only.
- **Apple HIG App UI refactor (`apps/app_ui.html`)**: light/dark system palette, header pills with BLE/bus status, Driving tab split into Daily / No-Restart / TLSSC & Summon / Advanced sections, model switcher, three-bus status + hardware self-test + GPIO editor.

## v3.3.4 highlights

- **Autopark engine aligned with Tesla-P4CAN-Ultra (`autopark_assist.h`)**: full rewrite of the belt-free / walk-away park echo engine — low-speed (<=15 km/h) immediate on-demand override of `0x30A` (DLC 4/8), `0x40A`, `0x3A1` (exact drive-frame filter, dual-mux +1/+1 alternation detection, auto-learned checksum seed) and `0x3C2` mux0 (+15 ms reinforce); walk-away park simulates driver present + buckled + door closed, writes `0x293` with rolling counter/checksum at 50/100 ms, and restores stock frames in 3 rounds on completion/abort/timeout.
- **Summon aligned with upstream (`summon_range_unlock.h`, `can_runtime.h`)**: always-on (`sruEnabled = true`), CHASSIS-only filtering, immediate `0x3DB` override plus 10 Hz heartbeat within a 5 s fresh window, no dependency on `p4CanAllRunning()` so remote wake is not blocked by sleeping BODY/PARTY; `sruObserve` wired into the native RX paths.
- **ChinaRestore modes & diagnostics (`service_settings.h`, `tlssc_norestart.h`)**: four byte0 patch modes (`0x1B`, `0x12`, `low3=3`, `low3=2`, NVS `crMode`), direct CHASSIS double-echo transmit, 64-entry diagnostic log with raw/tx frames and flags; TLSSC adds double-echo and a 2.5 s wake-confirm window after >=6 s `0x331` silence.

## v3.3.3 highlights

- **TLSSC no-restart engine rewrite (`tlssc_norestart.h`)**: 60 s single-wake window (max 600 frames, up to 3 windows per power cycle), only transmits when stock `0x331` has been quiet for 6 s (never interleaves with real frames), stops immediately if the bus goes quiet for 1 s to avoid waking a sleeping car, tracks sleep/wake with CHASSIS activity, and exposes arm/end reasons plus echo-already counters.
- **Summon 10 Hz phase-avoiding heartbeat (`summon_range_unlock.h`)**: continuous 100 ms override within a 5 s fresh window, silenced during the `[455..535] ms` window of each 500 ms stock period to avoid same-phase collisions; TEC backoff threshold raised to 96 (Error-Passive) and fail backoff 250 ms.
- **Watchdog & default profile (`P4CAN-Link.ino`, `autopark_assist.h`, `service_settings.h`)**: web/SDIO watchdog relaxed to 90 s and only reboots when parked (or bench, no gear/speed) and autopark is inactive; `P4_MY22_LEAN` defaults to 0 (full multi-model build); china restore echo skips frames already carrying `0x1B`.

## v3.3.2 highlights

- **Autopark belt-free deadlock fix (`autopark_assist.h`)**: real-car captures show `0x399` `autoparkReady` itself depends on the driver seatbelt being buckled; `beltActive` no longer waits for `dasParkingOrReady` and instead applies on-demand echo overrides at low speed (`<=15 km/h`), auto-restoring stock frames when speed exceeds 15 km/h or the switch is turned off.
- **Paced capture export (`web_api.h`)**: `/api/capture/export.csv` and `export.bin` now write through a 4 KB paced writer (`p4WritePacedBytes`, 2 ms pacing, 5 s backpressure timeout, `webBeat` watchdog feed) instead of raw `sendContent`, preventing Wi-Fi/SDIO stalls from tripping the watchdog; binary chunks are 256 frames (4 KB) staged in RAM.

## v3.3.1 highlights

- **Smart capture dedup & faster binary export (`feifan_capture.h`, `web_api.h`)**: added `dedup=2` smart mode (App "changed frames only" defaults to it) that compares only `d[0..5]` for `DLC >= 7` frames, ignoring rolling counters/checksums in the last two bytes; `/api/capture/export.bin` now sends 16 KB chunks with `TCP_NODELAY` and yields every 4,096 frames.
- **Autopark & summon hardening (`autopark_assist.h`, `summon_range_unlock.h`)**: expanded belt-free / walk-away park echo rewrite to PARTY/BODY `0x30A`, `0x40A`, `0x3A1` mux0, `0x3C2` mux0, `0x102`/`0x2E1` with learned checksum seeds and 45 ms mid-cycle reinforce; summon `0x3DB` is now phase-locked single reinforce (35-75 ms after real frame) with TWAI TEC backoff to prevent BUS_OFF.
- **App capture export prefers the P4-CAN hotspot**: Android/iOS `downloadAndSave` probes `192.168.4.1` / `100.100.1.1` first for capture exports and falls back to the saved Wi-Fi host.

## v3.3.0 highlights

- **High-capacity CAN capture engine (`feifan_capture.h`, `web_api.h`)**: dynamic PSRAM ring buffer up to **16 MB (1,048,576 frames)** with automatic tiered fallback (16M → 12M → 8M → 4M → 2M → 1M → 512K → 256K, keeping ≥6 MB PSRAM reserved for system/research capture) — ~3.5 min of 3-bus traffic or ~9 min on a single bus.
- **Capture filters and dedup**: up to 16 comma-separated 11-bit ID whitelist entries (`?id=102,399,331`) and an optional changed-frames-only mode (`?dedup=1`) using a ~60 KB PSRAM state table for 10–30× longer effective recording.
- **Zero-inflation binary export (`/api/capture/export.bin`)**: fixed 16 B/frame `P4CB` stream (~70% smaller than CSV, zero formatting on ESP32-P4) with an export freeze lock (`ffCapExporting`) that pauses recording and removes spin-lock contention with the three CAN RX tasks. Android/iOS native `downloadAndSave` and both Web UIs stream-convert it locally to standard CSV, automatically falling back to single-pass `/api/capture/export.csv?pause=1` on older firmware.

## v3.2.3 highlights

- **Battery health & 12V/16V LV / DCDC telemetry (`vehicle_telemetry.h`, `apps/app_ui.html`, Web UI)**: added `0x3D2` (`BMS_kwhCounters`, lifetime charge/discharge kWh, DC/AC breakdown, round-trip efficiency) and `0x2B4` (`PCS_dcdcStatus`, 12V/16V LV bus voltage, DCDC output current/power, low/high voltage warnings) across both the mobile App and embedded Web console.
- **2 MB PSRAM CAN capture expansion (`feifan_capture.h`)**: expanded the ring buffer from 16,384 frames (256 KB) to **131,072 frames (2 MB PSRAM)** with automatic tiered fallback (`131072 → 65536 → 32768 → 16384 → RAM 2048`), holding ~27 s of 3-bus traffic or >60 s of single-bus capture.
- **OTA stability & firmware hygiene (`web_api.h`, `P4CAN-Link.ino`)**: pauses BLE advertising during Wi-Fi OTA to eliminate C6 single-radio contention, adds a 65 s OTA stall watchdog, fixes the `now` scope bug when `P4CAN_SERIAL_DIAGNOSTICS=0`, and disables embedded WOFF2 web fonts by default (`P4CAN_EMBED_WEB_FONTS=0`) to shrink Flash/OTA size and eliminate extra SDIO font fetches.
- **P-gear body quick controls expanded (`body_quick_ctrl.h`, `/api/body/quick`)**: added real-car capture-verified `BODY` controls alongside mirror fold/unfold — frunk open (`0x273 d[0] bit5`, `frunk_open`), glovebox open (`0x3B3 d[0] bit0`, `glovebox_open`), and rear trunk open/close (`0x3B3 d[0] bit1`, `trunk_toggle`), wired into both the App and Web console. Strictly gated to P-gear + stationary (`≤0.5 km/h`), copying stock idle templates (`0x273` / `0x3B3`), 4-frame 80 ms pulse + release frame, 1.5 s cooldown, and `0x331` priority yield.
- **Unified Apple HIG UI & Web polling cleanup (`apps/app_ui.html`, `tools/fusion-theme.css`, `dashboard_source*.html`)**: aligned the Web console to the App's iOS light/dark system palette (`#f2f2f7/#007aff` and `#000000/#0a84ff`), added a top-bar light/dark toggle, raised `--muted2` contrast to WCAG AA (≥4.5:1), removed blur from content cards, and eliminated duplicate `/api/vehicle/status` Web polling plus paused background timers when `document.hidden`.
- **Vehicle compatibility matrix & stator telemetry fix (`vehicle_telemetry.h`)**: added a 5-profile vehicle compatibility matrix; removed the `0x347`-based HW4 assumption (2022 Shanghai LFP Model Y RWD also sends `0x347` alongside valid `0x315` rear-stator temperature) and added `0x00`/`0xFF` SNA filtering.

## v3.1.9 highlights

- **Ultra-fast cold boot**: only `serviceSettingsLoad` + `tlssNrLoad` are loaded before CAN init and `tlsscNrTask` (prio 4) start; 20+ other NVS configs load after CAN is live to minimize time to first `0x331` bus takeover.
- **P-gear mirror fold/unfold (`body_quick_ctrl.h`, `/api/body/quick`)**: initial P-gear-only mirror fold/unfold on `0x273 UI_mirrorFoldRequest` (extended in v3.2.1 with frunk, glovebox, and trunk).
- **Wi-Fi deferred AP boot + BLE on-demand wake**: `bootDelaySec` (default 15 s, 0–60 s) defers SoftAP start to let `0x331` win the bus; BLE supports `wifi wake` / `wifi sleep` commands and `/api/wifi/sleep?wake=1`; 30 s fast advertising (40–60 ms) on cold boot then automatic downshift to 160–200 ms.
- **Cold-boot NVS write protection (`board_diag.h`)**: normal `POWERON`/`DEEPSLEEP` boot logs stay in RAM only; only abnormal resets archive to NVS, preventing Flash wear and write corruption on glovebox power cycling.
- **Motor stator telemetry**: read-only `0x376 / 0x315` front/rear motor stator temperature and `0x2E5 / 0x266` stator heating power in `/api/vehicle/status` and the Car tab (RWD single-motor cars show rear motor only; `0x00 / 0xFF` SNA values filtered).
- **Apple HIG + Liquid Glass UI & automatic Light/Dark mode**: unified iOS-style layout across App and web console with Liquid Glass restricted to floating navigation/modal chrome, automatic system appearance switching (`prefers-color-scheme: dark`, WCAG AA ≥ 4.5:1 contrast), and full accessibility support (`prefers-reduced-motion`, `prefers-reduced-transparency`, `prefers-contrast`). Added `tools/update_readme_screenshots.py` to refresh README screenshots in one command.

## v3.1.8 firmware highlights

- **C6 single-radio / SDIO contention fix**: AP TX power capped at 15 dBm (`esp_wifi_set_max_tx_power(60)`); `p4SendPacedProgmem()` streams root/icon/font assets in 4 KB chunks with 2 ms yields and `ETag / 304`, freezing STA polling, BLE housekeeping and WebServer watchdog during large Tx via `p4WifiLargeTxActive`; WebServer watchdog drops cross-task `select()` (LWIP race) and only intervenes on hard timeout (18 s / 45 s); BLE watchdog fixes v3.1.7's repeated `addServiceUUID()` and cross-task `ble_gap_conn_find()`; `webBeat` 25 s stall triggers safe reboot; OTA `otaInProgress` release order fixed.

## v3.1.7 highlights

- **BLE stability**: 20–50 ms preferred connection interval for ESP32-C6 Wi-Fi/BLE coexistence, 250 ms delayed advertising restart after link drop (avoids `EBUSY`), and a 2.5 s advertising / ghost-connection watchdog with NimBLE connection-handle validation. `/api/ble-bridge/stats` exposes `advActive`, `advKicks`, `ghostResets`.
- **Door-open hazard lights**: occupancy observation from `0x3C2` / `0x3C3` / `0x3A1` plus an all-empty + all-doors-closed ≥1.2 s fallback that reliably turns hazard lights off; 90 ms TX window, 100 ms press/release, 1000 ms self-press echo guard; comfort seatbelt echo yields while hazard pulses are active.
- **Autopark assist (`autopark_assist.h`, v3.1.6, Standard 3/Y only)**: NVS-persisted seatbelt-check bypass during `0x399` park-ready/parking at ≤15 km/h, plus RAM-only walk-away park experimental mode (120 s auto-disarm, `0x293` start/abort, 5-frame echo edits, 3-pass stock-frame restore).
- **CAN-First cold boot (v3.1.6)**: C6 SDIO / Wi-Fi initialization moved after CAN + `0x331` anti-reboot tasks are live (<120 ms bus takeover); `0x331` 20 Hz parked protection while stock frames remain unpatched.
- **TPMS real-vehicle decode (v3.1.6)**: `0x219` restricted to `P4_BODY` with `dlc>=6`; MUX 5 = four-wheel live pressure, MUX 0..3 = per-wheel temperature, MUX 4 = target pressure (does not overwrite live values).
- **Configurable high-beam strobe (v3.1.6)**: 2–5 stalk pulls (default 3), 40–300 ms half-period (default 70 ms), 0 / 5–120 s auto-stop, persisted in NVS.
- **P0 stability patches (v3.1.4)**: automatic lane-change torque pause (`0x399` + `0x370`), WebServer cross-core dead-socket watchdog + low-heap `503` guard, `0x331` 12V always-on sleep/wake anti-wakeup, Wi-Fi idle auto-sleep.
- **Native direct file export (v3.1.2)**: capture CSV / log export runs on native background threads (Wi-Fi first, BLE 120-row chunks), no WebView JS chunking or Base64 bridge round-trips.

## v3.1.0 highlights

- **Full feature audit against upstream sources** (THIRD_PARTY.md): firmware ↔ Web API ↔ App UI cross-checked; fixed App display/parameter bugs:
  - Vision speed control toggle now reads the real `requestDisabled` field; bus selector respects `busSelectorVisible` / `busSupported`.
  - SmartShift target gear now reads `gearPendingTargetText` (main row + detail); shift limit `0` shows as unlimited.
  - Auto Blinker cancel-pause range corrected to firmware `10..100 s`.
  - NAG TSL9 downgrade window changed from a broken switch to a `0/1` segmented control (前 12 秒 / 整个 AP 会话); legacy route selector respects profile support.
  - Preheat blocked reason now shows the string `blockedReason` instead of a numeric enum.
  - R79 AP control now sends all four required parameters in one request and limits exit delay to `2..10 s` (previously every request was rejected by firmware).
  - Lighting detail disables unsupported stalk/BODY TX controls; SRU note corrected for Tesla App-side distance limits; ULC blind-spot labels use raw enum values.
- **Redesigned 车控 / 智驾 / 车况 tabs** with a clean iOS/Tesla-style visual language (large titles, pill segment tabs, 22 px rounded cards, colored 40 px icon tiles, compact rows), inspired by `Xingheee/p4can-bluetooth-v4-hybrid`.
- **2022 Model Y lean**: passenger lumbar is hidden in App/web UI and rejected by firmware; 28 stale OTA `.bin` files removed; keystore removed from Git (restored in CI from Actions secret `P4CAN_KEYSTORE_B64`).
- **Dual-channel BLE + Wi-Fi**: Wi-Fi direct preferred, millisecond fallback to the BLE GATT tunnel; PSRAM two-stage OTA (upload → offline flash write ~15–20 s → auto reboot).

## Vehicle & hardware compatibility

The firmware retains the P4-CAN Universal 5-profile framework (`vehicle_profile.h`) for ESP32-P4 + C6 three-CAN boards with a model-matching harness:

| Vehicle / Year | Built-in Profile | Bus Topology | Status | Notes |
| :--- | :--- | :--- | :---: | :--- |
| **Model Y Legacy (2021–early 2024, HW3)** | `Model Y Legacy` (default) | `BODY + CHASSIS + PARTY` | **Full** | Primary target; auto-selected on first boot with uninitialized NVS. |
| **Model Y Legacy (Feb 2024+, HW4 / AI4)** | `Model Y Legacy` (default) | `BODY + CHASSIS + PARTY` | **Mostly supported (verify TX)** | Battery preheat supports `0x347` + `0x3A1`. **Do not enable R79 HW3**; if TSL9 `Body 0x39B` has no effect, switch to `Chassis 0x399` or torque mode; test `0x331` anti-reboot, `0x273` mirror fold, and autopark assist in P first; some HW4 cars use a different `0x315` layout. |
| **Model 3 Legacy (2019–2023, stalks)** | `Model 3 Legacy` | `BODY + CHASSIS + PARTY` | **High** | Switch profile from `Model Y Legacy` to `Model 3 Legacy` on first boot; passenger lumbar is disabled in this lean build. |
| **Model 3 Highland / Model Y Juniper** | `Model 3 Highland` / `Model Y Juniper` | `BODY + CHASSIS + PARTY` | **Basic** | Requires matching refresh harness; switch vehicle profile **before** enabling TX features (locks `0x399` and disables `0x39B` / R79 HW3). |
| **Model Y L** | `Model Y L` | `VEHICLE + BODY + PARTY` | **Limited** | `0x331` TLSSC, autopark assist, and body quick controls are disabled by firmware. |
| **Model S / Model X** | None | — | **Unsupported** | Different CAN topology and message definitions. |

## Feature overview

### Firmware

- **CAN & safety**: three independent TWAI buses, runtime CAN GPIO remap, TX barrier + echo suppression, BUS-OFF persistence, RTC boot black box (last 10 boots), chip temperature monitor, module master switch (P gear required to disable all vehicle-control TX), independent read-only PSRAM capture (`/api/capture/*`).
- **Autopilot**: NAG suppression (A/B/C/H modes, torque or TSL9 `0x399` route, right-scroll torque assist, zero-speed pause, Mode H human-interaction profile), Continuous AP (stalk double-click / scroll single / scroll double), Auto Blinker / Advanced EAP (NOA turn signal with delay, stabilization, cancel pause, TX mode), TLSSC traffic-light/stop-sign unlock (with highway gate and NOA block), Confirm-Free lane change / ULC (`0x3F8`: off-highway, blind-spot enum, timing), ALC (`0x293` experimental), Vision speed control disable (`0x3FD` bit49), DMS cabin-camera suppression, R79 EU unlock (HW3 bit47/bit18/Mode1 + AP control + timing capture), unlimited-range summon (SRU `0x309 → 0x3DB` 10 Hz heartbeat).
- **TLSSC anti-reboot**: caches `0x331`; replays at 50 Hz (0–3 s) / 20 Hz (3–15 s) / 10 Hz (15–90 s) on boot/wake, yields when the car sends its own `0x331`; unified with service-mode TLSSC restore.
- **SmartShift**: auto gear shift engine (V12 `0x229` / V13-V14 `0x678`), brake/seatbelt/speed/door interlocks, steering/scroll/obstacle shift, smooth preset.
- **Lighting**: AP forced high beam, configurable stalk-pull strobe gesture (2–5 pulls, 40–300 ms half-period, 0 / 5–120 s auto-stop), immediate strobe, horn-to-high-beam flash, dynamic brake light (Off/Light/Hard), rear fog pilot mode (Off/gesture 20×/1 Hz/steady), reverse rear-fog assist, 20× rear-fog burst.
- **Comfort**: main/passenger 4-axis seat memory (occupied/unoccupied slots, long-press jog, physical-switch yield), passenger auto convenience entry/return, **driver-only** 4-way lumbar (2022 lean), door-open auto hazard, door-button cancel NOA lane change, pedal map (Stock/Chill/Sport/Performance), AP regen profile (Standard/Reduced/Minimal), active battery preheat (20–50 °C, `0x082`/`0x347`), Wi-Fi uplink relay (NAPT + DNS filter), 0–100 km/h timer, full read-only telemetry (SOC/range/pack temp, TPMS, charging, SoH/BoL, cell delta, HV power, thermal/coolant, uSOE).
- **Comfort (web Features → Comfort, `/api/comfort/*`)**: per-seat seatbelt reminder mute (master switch + driver / front passenger / rear left / rear center / rear right, default off) via BODY echo-edits of the stock buckle frames (`0x3C2` / `0x3C3` / `0x31A` / `0x3A1`: unbuckled → buckled, occupancy and all other switch bits untouched; yields to hazard pulses; BODY echo TX on 2022 Model Y Legacy only), and automatic A/C drying (after ≥2 min of A/C running, at most once per drive after leaving P gear and opening the driver door, P at 0 km/h with all doors closed and driver away for 30 s, 30 min cooldown, low-SOC <20% protection; echo-edit stock `0x2F3` to low blower / fresh air / compressor off / second row off for 1–15 selectable minutes and blower level 1–7, plus manual Dry now / Stop in P; 5-frame shutdown burst). Both are echo-edits whose real-vehicle effect is hardware-unverified.

### Apps

- 5-tab UI: Overview / Control / Auto / Vehicle / Device, shared by Android and iOS WebView shells.
- BLE GATT tunnel (`5043414e-…` service) + Wi-Fi direct HTTP with auto IP follow and BLE fallback; OTA over Wi-Fi (`POST /update`) or BLE sliding-window; JSON UI hot update (`p4-ui-update.json`) and App update manifest (`app-update.json`).

## Firmware build

Arduino-ESP32 **3.3.12** (do not upgrade to 3.3.13), FQBN:
`esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,PartitionScheme=app5M_fat24M_32MB,PSRAM=enabled,USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio`

- OTA (keeps NVS): `P4CAN-Link.C6.zh-CN.OTA.v3.5.1.bin`
- USB full flash: `esptool.py --chip esp32p4 -p COMx -b 460800 write_flash 0x0 P4CAN-Link.C6.zh-CN.FULLFLASH.v3.5.1.merged.bin`
- Rebuild: `python tools/build_release.py --hosted C6 --languages zh-CN en`

## App builds

- CI workflow `.github/workflows/build-apps.yml` builds a signed release APK and an unsigned arm64 IPA on every push touching `apps/**`; signing keystore is restored from Actions secret `P4CAN_KEYSTORE_B64`.
- Android `3.5.1` (versionCode 30510), iOS `3.5.1` (build 30510), Shell `26`, built-in UI `30510`. UI JSON updates try multiple sources automatically (GitHub Raw → fastly.jsdelivr CDN → Release asset) so mainland networks can still reach them.
- Preview the UI in a browser: open `apps/app_ui.html?demo=1`.

## JSON UI update workflow

1. Edit `apps/app_ui.html`, then copy to `apps/android/app/src/main/assets/index.html`, `apps/ios/P4CANFusion/Resources/index.html` and `docs/demo/app.html`.
2. Run `python tools/make_ui_update.py --version 30510 --min-shell 21 --log "..."` to generate `p4-ui-update.json`.
3. In the app: check online or import the JSON locally; version, `minShell` and SHA-256 are verified before applying.

## Credits

- Core firmware: `VictorHall6055/P4can-universal-noreboot-plus`, `CARyanChan/P4can-universal-noreboot`, `06066060606060/P4can-universal-unlock`, `kl79613/P4Can-automatic-shifting`, `Kaiser-DMr/p4can-firmware-ban-reboot-fix`, and contributors.
- Dual-channel BLE + Wi-Fi architecture & v3.1.0 UI redesign reference: **[Xingheee](https://github.com/Xingheee?tab=repositories)** — `p4can-bluetooth-v4-hybrid`, `p4can-bluetooth-wifi-hybrid`, `p4can-companion-no-reboot`.
- BLE tunnel / shell + JSON UI update concept: `baicyber/P4can-No-Reboot`, `baicyber/P4can-Bluetooth`.
- Visual style reference: `lipanlp/Tesla-P4CAN-Ultra`.
- Signal definitions: `joshwardell/Model3CAN`, `commaai/opendbc`, `dalathegreat/Battery-Emulator`.

Licensed under GPL-3.0-or-later. Not affiliated with Tesla, Inc.
