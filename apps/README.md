# P4CAN Link 手机 App（v3.3.3 正式版 · Shell 24）

Android / iOS 原生 WebView 壳 + 专用 5-Tab App 界面（`apps/app_ui.html`，内置界面版本 `v30330`），支持 **蓝牙 BLE + Wi-Fi 智能双通道** 连接 P4CAN Link 板卡，针对 **2022 款 Model Y Legacy（HW3）** 深度适配。配套固件为 `v3.3.3-Link`。

## 1. 5-Tab 功能结构

- **总览（Home）**：珍珠白 2022 款 Model Y 主视觉、SOC 电量条与续航、挡位/车外温度/电池均温、辅助驾驶实时行车状态卡（AP 阶段徽章、`0x238` 路段、`0x399` 变道、`0x370` 扭矩）与智驾总览（含脱手监测）、三路 CAN（`BODY / CHASSIS / PARTY`）实时收发与错误状态、Wi-Fi 中继入口、可自定义快捷开关、芯片温度入口。
- **车控（Control）**：
  - *灯光与车门*：远光爆闪（即时 + 2–5 次拨杆手势，半周期 40–300 ms、自动停止 0/5–120 s 可调）、后雾灯 20 闪、AP 强制远光、喇叭联动远光、动态刹车灯、后雾灯领航模式、倒车后雾灯照明、开门自动双闪（全车无人兜底关闭）、车门键取消自动变道。
  - *座椅*：主/副驾切换、四轴长按微调（原车按键让行）、主驾四向腰托（副驾无腰托，自动隐藏）、有人位/无人位两档记忆、副驾自动便利进出、传感器与坐标明细。
  - *动力与温控*：加速踏板映射（原厂/舒适/运动/性能）、AP 期间动能回收（标准/减弱/最小）、主动电池预热（20~50°C）、热管理冷却液回路实时 SVG（默认折叠）、舒适辅助（`beltMask` 五座位安全带抑制 + 空调自动干燥，乐观更新与失败回滚）、自动泊车辅助（免安全带检测 + 离车泊入实验模式，仅标准 3/Y）。
- **智驾（Auto）**：
  - *常用智驾*：AP 防打盹（A 标准 / B 轻柔 / C 响应 / H 接管，扭矩 / TSL9 路由、Mode H 参数、自动变道防抢盘）、连续 AP（22 款推荐拨杆双击）、NOA 自动打灯、SmartShift 自动换挡。
  - *召唤与红绿灯*：TLSSC 免重启（`0x331` 缓存回放 + 驻车 20 Hz 护航 + CAN-First 冷启动）、TLSSC 红绿灯启停解锁、无限距离召唤（自回显去重与失败退避）。
  - *进阶策略*：车内摄像头监测抑制（DMS）、自动变道与车道辅助、视觉限速解除（`0x3FD bit49`）、R79 欧规解锁（HW3）。
- **车况（Car）**：日常概览（电池状态与 30m/1h 温度曲线、可视化四轮胎压/胎温、高压与热管理实时状态卡、充电状态）+ 深度遥测（SoH 与 BoL 容量标定、电芯压差、高压功率、热管理与进水目标温度）。
- **设备（Device）**：蓝牙 + Wi-Fi 双通道管理、Wi-Fi 上游中继与 DNS 过滤、热点与频段、Wi-Fi 空闲自动休眠、固件 OTA（优先 Wi-Fi 直连，支持本地 `.bin` 与在线检查）、App 界面热更新、App 原生壳更新、车控总开关（维修模式）、诊断与恢复（9 项 JSON/CSV 导出 + 运行日志 TXT）、独立 CAN 抓包（快捷 ID 筛选、字节变化高亮、复制 CSV、原生直下导出）、板卡健康与 RTC 启动黑匣子、维护与恢复出厂。

所有控制均为闭环：调用真实板端 `/api/*` → 失败自动回滚并提示原因 → 成功后回读渲染。

## 2. 双通道连接、导出与 OTA

1. 打开 App 授予蓝牙与本地网络权限，扫描并连接 `P4CAN-Link`；若手机与板子在同一 Wi-Fi 或已连上板子热点 `P4-CAN`，App 会自动探测并切换至高速 Wi-Fi 直连。
2. 板子通过蓝牙每秒监测 AP/STA IP 变化并推送给 App，IP 变动时自动跟随；Wi-Fi 不可达时毫秒级回退蓝牙 GATT 隧道。
3. 抓包 CSV / 运行日志导出由原生后台线程直接下载并写文件（Wi-Fi 优先 `/api/capture/export.bin` 二进制流式直下并在本地转换 CSV，旧固件回退单次流式 CSV；BLE 下抓包按 120 行/片拉取），不经过 WebView JS 分片与 Base64 跨桥往返，避免界面冻结。
4. 固件 OTA（在线或本地 `.bin`）优先走 Wi-Fi 直连 `POST /update`（PSRAM 两阶段写入），不可达时自动回退蓝牙 16 KB 滑动窗口 OTA。

## 3. 原生桥（`Native.invoke`）

- Android：`window.P4AppNative.invoke(method, argsJson, cbId)`
- iOS：`window.webkit.messageHandlers.p4app.postMessage({method, args, cbId})`
- 统一回调 `window.__p4AppResolve(cbId, ok, payloadJson)` 与事件推送 `window.__p4AppEvent(eventJson)`。
- 常用原生方法：`getState`、`scan`、`stopScan`、`connect`、`disconnect`、`downloadAndSave`、`checkUiUpdate`、`applyUiUpdate`、`importUiJson`、`resetUi`、`checkFirmwareUpdate`、`downloadAndOta`、`pickFirmwareAndOta`、`checkAppUpdate`、`installAppUpdate`、`openExternal`、`toast`、`saveFile`。

## 4. 构建与同步规范

- **四份 HTML 同步**：`apps/app_ui.html` 为主源码；修改后需同步复制到：
  - `apps/ios/P4CANFusion/Resources/index.html`
  - `apps/android/app/src/main/assets/index.html`
  - `docs/demo/app.html`
- **版本号同步**：同步更新 `apps/ios/P4CANFusion/UiUpdater.swift`（`builtinUiVersion = 30330`、`shellVersion = 24`）、`apps/android/app/src/main/java/com/p4can/fusion/UiUpdater.java`（`BUILTIN_UI_VERSION = 30330`、`SHELL_VERSION = 24`）、根目录 `version.json`（`3.3.3 / 30330 / Shell 24`），并运行 `python tools/make_ui_update.py --version 30330 --min-shell 21`。
- **Android 编译**：`cd apps/android && .\gradlew.bat clean assembleRelease`（或 `assembleDebug`）。
- **iOS 编译**：Xcode 打开 `apps/ios/P4CANFusion.xcodeproj`，`Shift + Cmd + K` 清理后 `Run` 到真机；CI 命令行打包见 `.github/workflows/build-apps.yml`。
- **无板卡预览**：浏览器直接打开 `apps/app_ui.html?demo=1`。
