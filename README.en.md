# P4CAN Link

Tesla CAN firmware, web console and Android / iOS Bluetooth apps for the 2022 Model Y (Model Y Legacy).
Hardware: ESP32-P4 + ESP32-C6, 32 MB flash, board rev v3.2, three CAN buses (`BODY`, `CHASSIS`, `PARTY`).

- Versions: firmware `v2.5.10-Link` (internal test), apps `2.6.1` (Shell 16), UI package v17
- Repository: `https://github.com/HalfBilt/P4CAN-Link` (public, in-app updates need no token)
- License: GPL-3.0-or-later

The main documentation is in Chinese: [README.md](README.md).

## Online demo

- **Demo page**: https://halfbilt.github.io/P4CAN-Link/demo/ (web console + App UI, mock data, no board required)
- Every UI change is rebuilt into `docs/demo/` by `tools/build_demo.py`; GitHub Actions commits it automatically so the demo page always matches the latest interface.
- Local rebuild: `python tools/build_demo.py`, then open `docs/demo/index.html`.

## What is what

- **Firmware, CAN logic, Web API, lighting**: based on [`VictorHall6055/P4can-universal-noreboot-plus`](https://github.com/VictorHall6055/P4can-universal-noreboot-plus) and its upstream lineage. No original feature was removed and the API behaviour is unchanged.
- **Lighting**: follows the `VictorHall6055` baseline parameters and naming. None of the extra Ultra features (wink-wiper, ambient lighting, etc.) are included.
- **Visual style**: card layout idea borrowed from `lipanlp/Tesla-P4CAN-Ultra`, then redrawn in a Tesla-app style. No Ultra code or endpoints.
- **Apps (`apps/android`, `apps/ios`)**: a small WebView shell with a PCAN GATT Bluetooth tunnel (HTTP-over-BLE to the board's own `127.0.0.1:80`, plus BLE OTA). The shell + JSON UI update concept comes from `baicyber/P4can-No-Reboot`; protocol and code are our own. The interface is a 5-tab page (`apps/app_ui.html`): Overview / Control / Vehicle / Automation / Device.
- **Seats, door hazard, module switch**: the fixed seat implementation and ideas from `Kaiser-DMr/p4can-firmware-ban-reboot-fix`.

v2.5 adds no new car-control features. It changes the high-beam strobe gesture, merges the web settings pages, adds an online flashing page to the web console and replaces the hero image with a white Model Y.

## v2.5 highlights

- **High-beam strobe gesture**: three quick stalk pulls within 3 s no longer start the strobe. Release the third pull, then hold one separate pull for at least 800 ms to arm it. Releasing early or not starting the long pull within 5 s cancels. A single pull stops a running strobe (after a 600 ms guard), and it stops by itself after 30 s.
- **Web settings merged**: hotspot/radio + Wi-Fi uplink + uplink domain filter now live in one "Wireless & network" panel; capture, CAN GPIO, diagnostics and reboot live in "Capture & diagnostics"; "Online flashing" is its own page (pick OTA `.bin`, check the `0xE9` header, upload to `POST /update`, poll `/api/ota/status`, wait for reboot).
- **Online flashing**: accepts OTA packages only. `FULLFLASH.merged.bin` is rejected by the header check. Settings and NVS are kept across the update.

## Firmware (`Final-Build/`)

Built with Arduino-ESP32 **3.3.12**, FQBN:
`esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,PartitionScheme=app5M_fat24M_32MB,PSRAM=enabled,USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio`

- Web OTA (keeps NVS): `P4CAN-Link.C6.zh-CN.OTA.v2.5.10.bin` or `P4CAN-Link.C6.en.OTA.v2.5.10.bin`, uploaded from the web console at `http://192.168.4.1` (Settings -> Online flashing).
- USB full flash: `esptool.py --chip esp32p4 -p COMx -b 460800 write_flash 0x0 P4CAN-Link.C6.zh-CN.FULLFLASH.v2.5.10.merged.bin`
- Rebuild: `python tools/build_release.py --hosted C6 --languages zh-CN en`

## App builds

- Android / iOS are built by `.github/workflows/build-apps.yml` on every push touching `apps/**`: signed APK for Android, unsigned arm64 IPA for iOS.
- Android `2.6.1` (versionCode 18), iOS `2.6.1` (build 18), shell `SHELL_VERSION = 16`.
- Preview the UI in a browser: open `apps/app_ui.html?demo=1`.

## JSON UI update workflow

1. Edit `apps/app_ui.html` (and copy it to the Android/iOS asset paths).
2. Run `python tools/make_ui_update.py --version 8 --min-shell 7 --log "UI tweak"` to produce `p4-ui-update.json`.
3. In the app: check online (public repo, no token) or import the JSON file locally. Version, `minShell` and SHA-256 are verified before the page is replaced.

See `docs/UI_UPDATE_JSON.md` and `apps/README.md` for details.

## Credits

- Core firmware: `VictorHall6055/P4can-universal-noreboot-plus`, `CARyanChan/P4can-universal-noreboot`, `06066060606060/P4can-universal-unlock`, `kl79613`, and contributors (一缕微光, LP_YL, XBmod, Frizull, 3dfx, SupXL and others).
- Seat fix, door hazard, module switch: `Kaiser-DMr/p4can-firmware-ban-reboot-fix`.
- Visual style inspiration only: `lipanlp/Tesla-P4CAN-Ultra`.
- BLE and shell + JSON update concept: `baicyber/P4can-No-Reboot`, `baicyber/P4can-Bluetooth`.
- Signal definitions: `joshwardell/Model3CAN`, `commaai/opendbc`.

Licensed under GPL-3.0-or-later. Not affiliated with Tesla, Inc.
