# P4CAN Link 手机 App（v2.6.1 · Shell 16）

Android / iOS 原生 WebView 壳 + 专用 5-Tab App 界面（`apps/app_ui.html`），通过蓝牙直连 P4CAN Link 板子，无需连接 Wi-Fi。

## 1. 功能

- **总览**：车型、电量/续航、车辆主视觉、挡位/车外温度/电池均温、Wi-Fi 中继状态、可编辑快捷开关（2~6 个）、芯片温度入口；未连接时显示醒目的连接卡片。
- **控制**：灯光（完整基线设置）、座椅（主/副驾、四轴点按、腰托、5 种按摩、两档记忆、自动便利进出）、辅助（连续 AP、DMS、ISA 抑制、召唤 TLSSC）、行车（SmartShift、AP 驾驶模式/动能回收、开门取消、踏板映射）、更多（重启、独立抓包）。
- **车况**：四轮胎压/胎温、SOC/续航/均温、30 分钟/1 小时电池温度曲线、0-100 km/h 加速计时、能耗与热管理、电池详情与 BoL 标定、充电状态、车身/灯光状态。
- **自动化**：SmartShift、NAG、自动转向灯、TLSSC 免重启、电池预热、动态刹车灯、开门自动双闪。
- **设备**：蓝牙连接管理（全新雷达扫描连接页）、Wi-Fi 中继、热点与射频、固件升级（在线 / 本地 .bin）、界面包更新、App 更新、车控总开关、板卡健康与启动记录、关于与致谢。

所有控制均为闭环：调用真实板端 API → 失败回滚并提示 → 成功后回读状态渲染。

## 2. 蓝牙连接流程

1. 安装并打开 App，首次进入自动弹出蓝牙连接页（若已有上次设备则先显示「连接上次设备」）。
2. 点击「扫描附近设备」，等待雷达扫描出 `P4CAN-Link` 设备卡片（带信号强度条）。
3. 点击设备卡片连接；连接成功后自动进入总览并开始读取数据。
4. 在「设备 → 蓝牙连接」可随时断开或重新扫描；操作提示与权限引导均在页面内完成。

原生壳启动时不再自动连接陌生设备；若系统尚未授予蓝牙权限，会在授权完成后自动继续扫描。

## 3. 在线更新

- **界面包**：`p4-ui-update.json`（v17，`minShell=16`）由 `tools/make_ui_update.py` 生成；App 支持在线检查（公开仓库无需 Token，可选配置 URL / Token）与本地 JSON 导入，校验版本 / `minShell` / SHA-256 后应用并自动刷新。
- **固件**：在线读取 `HalfBilt/P4CAN-Link` 最新 Release，下载 C6 OTA `.bin`（校验 `0xE9` 与 SHA-256）后通过蓝牙 OTA 写入并显示进度。
- **App 自更新**：比较 Release 版本号；Android 下载 APK 并通过 `ApkProvider` 调起系统安装器（首次需允许安装未知来源应用）；iOS 打开 Release 页面由用户使用 Sideloadly / AltStore / 爱思助手签名安装。

## 4. 原生桥

页面通过统一 `Native.invoke(method, args)` 调用原生能力：

- Android：`window.P4AppNative.invoke(method, argsJson, cbId)`；回调 `window.__p4AppResolve(cbId, ok, payloadJson)`；事件 `window.__p4AppEvent(eventJson)`。
- iOS：`window.webkit.messageHandlers.p4app.postMessage({method, args, cbId})`；同样的回调与事件。
- 方法：`getState`、`scan`、`stopScan`、`connect`、`disconnect`、`getUpdateSource`、`setUpdateSource`、`checkUiUpdate`、`applyUiUpdate`、`importUiJson`、`resetUi`、`checkFirmwareUpdate`、`downloadAndOta`、`pickFirmwareAndOta`、`checkAppUpdate`、`installAppUpdate`、`openExternal`、`toast`。
- 蓝牙数据通道：`ble-shim.js` 拦截页面内 `/api/*` 请求，通过 PCAN GATT HTTP 隧道转发到板子本机 Web 服务。

## 5. 构建与发布

- Android：`cd apps/android && ./gradlew assembleRelease`（CI 自动构建签名 APK）。
- iOS：`xcodebuild -project apps/ios/P4CANFusion.xcodeproj -scheme P4CANFusion -configuration Release -sdk iphoneos -destination 'generic/platform=iOS' CODE_SIGNING_ALLOWED=NO CODE_SIGNING_REQUIRED=NO CODE_SIGN_IDENTITY="" ENABLE_DEBUG_DYLIB=NO build`（CI 自动打包未签名 IPA）。
- 版本：Android `2.6.1`（versionCode 18），iOS `2.6.1`（build 18），Shell `SHELL_VERSION = 16`。
- App 图标：Android `res/mipmap-*` + `mipmap-anydpi-v26`；iOS `P4CANFusion/Assets.xcassets/AppIcon.appiconset`。
- 界面源文件：`apps/app_ui.html`，修改后需同步复制到 `apps/android/app/src/main/assets/index.html` 与 `apps/ios/P4CANFusion/Resources/index.html`，并重新生成 `p4-ui-update.json`。

## 6. 预览模式

浏览器直接打开 `apps/app_ui.html?demo=1` 可进入预览模式（本地模拟后端，不连接真实设备），便于查看界面与验证交互。
