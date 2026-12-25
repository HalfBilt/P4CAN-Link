# P4CAN-Fusion

ESP32-P4 + ESP32-C6 (32 MB flash, board rev v3.2 / `ChipVariant=postv3`) Tesla CAN gateway firmware, web dashboard and companion Bluetooth apps for Android and iOS.

## What is what

- **Features & firmware logic**: 100% from [`VictorHall6055/P4can-universal-noreboot-plus`](https://github.com/VictorHall6055/P4can-universal-noreboot-plus) and its upstream GPL lineage (TLSSC `0x331` anti-restart, lighting/horn linkage, Wi-Fi uplink + DNS filter, seat memory, standalone capture, SmartShift, R79, NAG, summon, S3XY BLE, etc.).
- **Visual style**: clean blue/white card-based dashboard theme inspired by `lipanlp/Tesla-P4CAN-Ultra`'s look & feel only. **None** of that project's extra features (strobe routines, wink-wiper, etc.) or endpoints are included.
- **Mobile apps (`apps/android`, `apps/ios`)**: lightweight native WebView shell + PCAN GATT Bluetooth tunnel (HTTP-over-BLE to `127.0.0.1:80` on the board, plus BLE OTA). Modeled after the shell + JSON-update concept of `baicyber/P4can-No-Reboot`: **once the app is installed, you only update `p4-ui-update.json` to change the UI** — no app reinstall needed. Local JSON file import, remote URL updates and version/`minShell`/SHA-256 verification are built in.

## Firmware (`Final-Build/`)

Built with Arduino-ESP32 **3.3.12**, FQBN:
`esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,PartitionScheme=app5M_fat24M_32MB,PSRAM=enabled,USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio`

- OTA from the same-partition base firmware (keeps NVS): `P4CAN-Fusion.C6.zh-CN.OTA.v2.0.0.bin` (Chinese UI) or `...C6.en.OTA.v2.0.0.bin` (English UI), uploaded at `http://192.168.4.1`.
- Full flash via USB (`esptool.py write_flash 0x0 ...`): `*.FULLFLASH.v2.0.0.merged.bin`.
- Rebuild: `python tools/build_release.py --hosted C6 --languages zh-CN en`.

## JSON UI update workflow

1. Edit `zh-CN/dashboard_source.zh-CN.html` (or `scripts/fusion-theme.css` and re-apply).
2. Run `python tools/make_ui_update.py --version 3 --log "UI tweak"` to produce `p4-ui-update.json`.
3. In the app: either import the JSON file locally from your phone storage (works offline and with private repos), or configure a download URL (and GitHub token for private repos) and tap check for updates.

See `docs/UI_UPDATE_JSON.md` and `apps/README.md` for full details.

## Credits

- Core firmware: `VictorHall6055/P4can-universal-noreboot-plus`, `CARyanChan/P4can-universal-noreboot`, `06066060606060/P4can-universal-unlock` and contributors (一缕微光, LP_YL, XBmod, Frizull, 3dfx, SupXL, kl79613 and others).
- Visual style inspiration only: `lipanlp/Tesla-P4CAN-Ultra`.
- BLE & shell + JSON update concept: `baicyber/P4can-No-Reboot` and `baicyber/P4can-Bluetooth`.

Licensed under GPL-3.0-or-later. Not affiliated with Tesla, Inc.
