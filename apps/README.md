# P4CAN Link 手机 App（v3.4.8 · Shell 25）

Android / iOS 原生 WebView 壳 + 5-Tab 界面（`apps/app_ui.html`，内置界面 `v30480`），通过 BLE + Wi-Fi 双通道连接 P4CAN Link 板卡，支持 Model 3 / Model Y 多车型切换。配套固件为 `v3.4.8-Link`。

## 1. 页面结构

- **总览（Home）**：顶栏蓝牙与 4 色三路总线状态灯、车型切换、SOC 电量与续航、挡位/车外温度/电池均温、智驾实时状态与总览、Wi-Fi 中继状态、可自定义快捷控制（含 5 项 P 挡车身快捷，默认 8 格：`电池预热 / AP 防打盹 / 开门双闪 / 泊车免安全带 / 打开手套箱 / 开/关后备箱 / 行车爆闪 / 雾灯爆闪`）、底部版本号。
- **车控（Control）**：
  - *灯光与车门*：远光爆闪（即时 + 2–5 次拨杆手势，半周期与自动停止时长可调）、后雾灯 20 闪、AP 强制远光、喇叭联动远光、动态刹车灯、后雾灯领航、倒车后雾灯、开门双闪（全车无人兜底关闭）、车门键取消变道。
  - *P 挡车身快捷*：折叠/展开后视镜、打开手套箱、打开前备箱、开/关后备箱（P 挡且 ≤0.5 km/h 互锁）。
  - *座椅*：主/副驾切换、四轴长按微调（原车按键让行）、主驾四向腰托、有人/无人位记忆、副驾便利进出、坐标明细。
  - *动力与温控*：加速踏板映射、AP 动能回收、电池预热（20–50 °C）与冷却液回路图、安全带提醒抑制（五座独立勾选）、空调自动干燥、泊车免安全带与离车泊入（实验，仅标准 3/Y）。
- **智驾（Auto）**（4 分区）：
  - *日常智驾*：AP 防打盹（A/B/C/H 四档，扭矩 / TSL9 路由、变道让行）、连续 AP、NOA 自动打灯、SmartShift 自动换挡。
  - *红绿灯与召唤*：红绿灯启停解锁（`0x3FD` TLSSC，高速门控与 NOA 屏蔽）、无限距离召唤。
  - *防重启*：`0x331` 防重启四选一抢发策略（关闭仅跟发 / 首帧抢发 1 次 / 首帧抢发 3 s / 开机立即抢发 3 s）、补丁模式、P 挡保活与状态统计。
  - *进阶域控*：DMS 监测抑制、自动变道辅助、视觉限速解除（`0x3FD bit49`）、R79 欧规解锁（HW3）。
- **车况（Car）**：日常概览（电池状态与 30m/1h 温度曲线、四轮胎压/胎温、高压与热管理、充电状态）+ 深度遥测（SoH 与 BoL 标定、生涯充放电循环、单体压差、12V/16V 低压 DCDC、电机定子与车机/智驾芯片温度）。
- **设备（Device）**：蓝牙与 Wi-Fi 连接管理、总线防呆与硬件诊断（三路总线实时状态、未插车 80 µs 硬件自检、错接告警与锁止、GPIO 引脚修改、车控总开关）、车型与线束切换、Wi-Fi 中继/热点/休眠、固件 OTA、界面热更新与原生壳更新、抓包与诊断日志导出、板卡健康与 RTC 启动黑匣子。

所有控制项均走板端 `/api/*`，失败回滚并提示原因，成功后回读状态。

## 2. 双通道连接、导出与 OTA

1. 打开 App 授蓝牙和本地网络权限，连接 `P4CAN-Link`；手机与板卡同网段或连上 `P4-CAN` 热点时自动切 Wi-Fi 直连。
2. 板卡通过蓝牙同步 AP/STA IP 变化，Wi-Fi 断线自动切回 BLE GATT 隧道。
3. 抓包与日志导出由原生后台线程直下写文件（Wi-Fi 优先 `/api/capture/export.bin` 本地转 CSV，旧固件回退 `/api/capture/export.csv`；BLE 按分片拉取），不阻塞 WebView。
4. 固件 OTA 优先 Wi-Fi `POST /update`，不可达时回退 BLE 16 KB 滑动窗口 OTA。

## 3. 原生桥（`Native.invoke`）

- Android：`window.P4AppNative.invoke(method, argsJson, cbId)`
- iOS：`window.webkit.messageHandlers.p4app.postMessage({method, args, cbId})`
- 统一回调 `window.__p4AppResolve(cbId, ok, payloadJson)` 与事件推送 `window.__p4AppEvent(eventJson)`。
- 常用方法：`getState`、`scan`、`stopScan`、`connect`、`disconnect`、`downloadAndSave`、`checkUiUpdate`、`applyUiUpdate`、`importUiJson`、`resetUi`、`checkFirmwareUpdate`、`downloadAndOta`、`pickFirmwareAndOta`、`checkAppUpdate`、`installAppUpdate`、`openExternal`、`toast`、`saveFile`。

## 4. 构建与同步

- **四份 HTML 同步**：`apps/app_ui.html` 是唯一源码，改完后运行 `python tools/sync_version.py`（或手动复制到 `apps/ios/P4CANFusion/Resources/index.html`、`apps/android/app/src/main/assets/index.html`、`docs/demo/app.html`）。
- **版本号同步**：同步 `version.json`、iOS `UiUpdater.swift`（`builtinUiVersion = 30480`、`shellVersion = 25`）与 Android `UiUpdater.java`（`BUILTIN_UI_VERSION = 30480`、`SHELL_VERSION = 25`），再跑 `python tools/make_ui_update.py --version 30480 --min-shell 21`。
- **Android 编译**：`cd apps/android && .\gradlew.bat clean assembleRelease`（或 `assembleDebug`）。
- **iOS 编译**：Xcode 打开 `apps/ios/P4CANFusion.xcodeproj`，`Shift + Cmd + K` 清理后 `Run`；CI 见 `.github/workflows/build-apps.yml`。
- **本地预览**：浏览器直接打开 `apps/app_ui.html?demo=1`。
