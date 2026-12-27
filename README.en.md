# P4CAN Link

Tesla CAN firmware, embedded web console and Android / iOS apps for the **2022 Model Y (Model Y Legacy, HW3, physical stalks)**.
Hardware: ESP32-P4 + ESP32-C6 (ESP-Hosted over SDIO), 32 MB flash, PSRAM, three CAN buses (`BODY`, `CHASSIS`, `PARTY`).

- **Stable release**: firmware `v3.1.0-Link`, apps `3.1.0` (Shell 18), built-in UI `v30100`
- Repository: `https://github.com/HalfBilt/P4CAN-Link`
- License: GPL-3.0-or-later (see [LICENSE](LICENSE) and [THIRD_PARTY.md](THIRD_PARTY.md))
- Full Chinese documentation: [README.md](README.md)

## Online demo

- **Demo page**: https://halfbilt.github.io/P4CAN-Link/demo/ (web console + App UI, mock data, no board required)
- Every UI change is rebuilt into `docs/demo/` by `tools/build_demo.py`; GitHub Actions commits it automatically.
- Local rebuild: `python tools/build_demo.py`, then open `docs/demo/index.html`.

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

## Feature overview

### Firmware

- **CAN & safety**: three independent TWAI buses, runtime CAN GPIO remap, TX barrier + echo suppression, BUS-OFF persistence, RTC boot black box (last 10 boots), chip temperature monitor, module master switch (P gear required to disable all vehicle-control TX), independent read-only PSRAM capture (`/api/capture/*`).
- **Autopilot**: NAG suppression (A/B/C/H modes, torque or TSL9 `0x399` route, right-scroll torque assist, zero-speed pause, Mode H human-interaction profile), Continuous AP (stalk double-click / scroll single / scroll double), Auto Blinker / Advanced EAP (NOA turn signal with delay, stabilization, cancel pause, TX mode), TLSSC traffic-light/stop-sign unlock (with highway gate and NOA block), Confirm-Free lane change / ULC (`0x3F8`: off-highway, blind-spot enum, timing), ALC (`0x293` experimental), Vision speed control disable (`0x3FD` bit49), DMS cabin-camera suppression, R79 EU unlock (HW3 bit47/bit18/Mode1 + AP control + timing capture), unlimited-range summon (SRU `0x309 → 0x3DB` 10 Hz heartbeat).
- **TLSSC anti-reboot**: caches `0x331`; replays at 50 Hz (0–3 s) / 20 Hz (3–15 s) / 10 Hz (15–90 s) on boot/wake, yields when the car sends its own `0x331`; unified with service-mode TLSSC restore.
- **SmartShift**: auto gear shift engine (V12 `0x229` / V13-V14 `0x678`), brake/seatbelt/speed/door interlocks, steering/scroll/obstacle shift, smooth preset.
- **Lighting**: AP forced high beam, 3-pull + long-pull strobe gesture, immediate strobe, horn-to-high-beam flash, dynamic brake light (Off/Light/Hard), rear fog pilot mode (Off/gesture 20×/1 Hz/steady), reverse rear-fog assist, 20× rear-fog burst.
- **Comfort**: main/passenger 4-axis seat memory (occupied/unoccupied slots, long-press jog, physical-switch yield), passenger auto convenience entry/return, **driver-only** 4-way lumbar (2022 lean), door-open auto hazard, door-button cancel NOA lane change, pedal map (Stock/Chill/Sport/Performance), AP regen profile (Standard/Reduced/Minimal), active battery preheat (20–50 °C, `0x082`/`0x347`), Wi-Fi uplink relay (NAPT + DNS filter), 0–100 km/h timer, full read-only telemetry (SOC/range/pack temp, TPMS, charging, SoH/BoL, cell delta, HV power, thermal/coolant, uSOE).
- **Comfort (web Features → Comfort, `/api/comfort/*`)**: per-seat seatbelt reminder mute (master switch + driver / front passenger / rear left / rear center / rear right, default off) via BODY echo-edits of the stock buckle frames (`0x3C2` / `0x3C3` / `0x31A` / `0x3A1`: unbuckled → buckled, occupancy and all other switch bits untouched; BODY echo TX on 2022 Model Y Legacy only), and automatic A/C drying (after ≥30 s of A/C running, once parked in P at 0 km/h with all doors closed and the driver away, echo-edit stock `0x2F3` to low blower / fresh air / compressor off / second row off for 1–15 selectable minutes, plus manual Dry now / Stop in P; requires a captured stock `0x2F3` template and sends nothing when absent). Both are echo-edits whose real-vehicle effect is hardware-unverified.

### Apps

- 5-tab UI: Overview / Control / Auto / Vehicle / Device, shared by Android and iOS WebView shells.
- BLE GATT tunnel (`5043414e-…` service) + Wi-Fi direct HTTP with auto IP follow and BLE fallback; OTA over Wi-Fi (`POST /update`) or BLE sliding-window; JSON UI hot update (`p4-ui-update.json`) and App update manifest (`app-update.json`).

## Firmware build

Arduino-ESP32 **3.3.12** (do not upgrade to 3.3.13), FQBN:
`esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,PartitionScheme=app5M_fat24M_32MB,PSRAM=enabled,USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio`

- OTA (keeps NVS): `P4CAN-Link.C6.zh-CN.OTA.v3.1.0.bin`
- USB full flash: `esptool.py --chip esp32p4 -p COMx -b 460800 write_flash 0x0 P4CAN-Link.C6.zh-CN.FULLFLASH.v3.1.0.merged.bin`
- Rebuild: `python tools/build_release.py --hosted C6 --languages zh-CN`

## App builds

- CI workflow `.github/workflows/build-apps.yml` builds a signed release APK and an unsigned arm64 IPA on every push touching `apps/**`; signing keystore is restored from Actions secret `P4CAN_KEYSTORE_B64`.
- Android `3.1.0` (versionCode 30100), iOS `3.1.0` (build 30100), Shell `18`, built-in UI `30100`.
- Preview the UI in a browser: open `apps/app_ui.html?demo=1`.

## JSON UI update workflow

1. Edit `apps/app_ui.html`, then copy to `apps/android/app/src/main/assets/index.html` and `apps/ios/P4CANFusion/Resources/index.html`.
2. Run `python tools/make_ui_update.py --version 30100 --min-shell 18 --log "..."` to generate `p4-ui-update.json`.
3. In the app: check online or import the JSON locally; version, `minShell` and SHA-256 are verified before applying.

## Credits

- Core firmware: `VictorHall6055/P4can-universal-noreboot-plus`, `CARyanChan/P4can-universal-noreboot`, `06066060606060/P4can-universal-unlock`, `kl79613/P4Can-automatic-shifting`, `Kaiser-DMr/p4can-firmware-ban-reboot-fix`, and contributors.
- Dual-channel BLE + Wi-Fi architecture & v3.1.0 UI redesign reference: **[Xingheee](https://github.com/Xingheee?tab=repositories)** — `p4can-bluetooth-v4-hybrid`, `p4can-bluetooth-wifi-hybrid`, `p4can-companion-no-reboot`.
- BLE tunnel / shell + JSON UI update concept: `baicyber/P4can-No-Reboot`, `baicyber/P4can-Bluetooth`.
- Visual style reference: `lipanlp/Tesla-P4CAN-Ultra`.
- Signal definitions: `joshwardell/Model3CAN`, `commaai/opendbc`, `dalathegreat/Battery-Emulator`.

Licensed under GPL-3.0-or-later. Not affiliated with Tesla, Inc.
