# P4CAN-Fusion 手机 App（v2.1 · Shell v3）

# P4CAN-Fusion 手机蓝牙控制 App（Android / iOS）

两个 App 都是「**原生 WebView 壳 + JSON 界面热更新**」架构，安装后通过 BLE 蓝牙隧道控制板子，无需连接板子的 Wi-Fi。

## 共同功能

- 本地加载仪表盘 HTML（内置在 App 包内，或来自 JSON 更新后的持久化文件），**本地秒开**。
- 页面内 `/api/*` 的 `fetch` 请求被自动注入的 `ble-shim.js` 接管，经 PCAN GATT 蓝牙隧道（`5043414e-0001-...`）转发到板子本机 `127.0.0.1:80`。
- 本地字体随 App 打包，无需经蓝牙下载字体文件。
- 支持 **蓝牙 OTA 固件升级**（独立 OTA 特征，支持偏移校验与 CRC32）。网页自带的「Wi-Fi OTA 上传」在蓝牙模式下会被自动拦截并跳转到 App 的蓝牙升级按钮。
- 支持 **JSON 界面热更新**：远程 URL 检查更新 / 本地 JSON 文件导入 / 恢复内置界面；内置 `version`、`minShell` 与 `sha256` 三重校验。格式详见 [../docs/UI_UPDATE_JSON.md](../docs/UI_UPDATE_JSON.md)。

## 直接安装云端已编译的安装包（最快）

GitHub Actions 已编译好两个安装包，存放在仓库 `Final-Build/` 目录以及私有 Pre-release `v2.0.0-test` 中：

- `P4CAN-Fusion.Android.v2.0.0.apk`：已签名，直接发到安卓手机安装即可。
- `P4CAN-Fusion.iOS.v2.0.0.unsigned.ipa`：未签名真机包，用 Sideloadly / AltStore 或爱思助手配合你的 Apple ID 签名后安装。

## Android（`android/`）

### 用 Android Studio 构建（推荐，零命令行配置）

1. 安装 **Android Studio**（自带 JDK 17）和 **Android SDK Platform 34**。
2. 在 Android Studio 中选择 `File > Open`，打开本目录的 `android/` 文件夹。
3. 首次打开 Gradle 会自动同步（若提示缺少 SDK，按提示点 `Install missing SDK packages` 安装 SDK 34）。
4. 点击菜单 `Build > Build APK(s)` 生成测试包，在弹窗里点 `locate` 找到 `app/build/outputs/apk/debug/app-debug.apk`。
5. 把 APK 发到安卓手机安装（首次安装需在系统弹窗允许「安装未知来源应用」）。

也可以用命令行构建（需要本机配置好 `JAVA_HOME` 和 `ANDROID_HOME` / `ANDROID_SDK_ROOT`）：

```bash
# Linux / macOS
./gradlew assembleDebug
# Windows PowerShell / CMD
gradlew.bat assembleDebug
```

工程已附带 Gradle 8.7 Wrapper（与 AGP 8.5.2 匹配）。调试包使用系统默认 debug 签名；如需正式签名发布，在 `build > Generate Signed Bundle / APK` 生成你自己的 keystore（**请把 keystore 密码保管好，不要提交到公开仓库**）。

### 使用步骤

1. 确保板子已烧录 `P4CAN-Fusion` 固件并开机，等待约 10 秒板子热点起来（蓝牙服务在热点启动后才开启）。
2. 打开 App，首次启动允许蓝牙权限（Android 12+ 为「附近的设备」，安卓 11 及以下为「位置信息」）。
3. 默认会自动尝试连接上次设备或首个广播 PCAN 服务的设备；若没连上或有多块板子，点顶栏「连接」在列表里手动选择。
4. 状态栏显示「蓝牙已连接」后即可像平时网页一样控制所有功能。
5. 点顶栏「界面」→「从本地文件导入 JSON 界面」，可直接导入仓库根目录附带的 `p4-ui-update.json` 测试热更新流程。

## iOS（`ios/`）

### 用 Xcode 构建并安装到 iPhone

1. 需要 **macOS 电脑** 和 **Xcode 15 或更高版本**。
2. 直接双击打开 `ios/P4CANFusion.xcodeproj`（**仓库已预生成完整 `.xcodeproj`**，不需要安装 XcodeGen；如果你更习惯用 XcodeGen，目录里也附了等价的 `project.yml`）。
3. 在左侧选中 `P4CANFusion` 项目 → `P4CANFusion` Target → **Signing & Capabilities**：
   - 勾选 `Automatically manage signing`；
   - 在 `Team` 下拉框选择你的 Apple ID（可用 Xcode 菜单 `Settings > Accounts` 登录个人 Apple ID 添加，免费账号即可，App 7 天内有效，到期重插电脑点一次运行或自动续签即可）；
   - 如需修改 Bundle Identifier 避免与他人重名冲突，可改为 `com.<你的名字>.P4CANFusion`。
4. 用数据线连接你的 iPhone（手机上点「信任此电脑」，首次调试需在 iPhone `设置 > 隐私与安全性` 里开启「开发者模式」）。
5. 顶部设备下拉框选中你的 iPhone，按 `Cmd + R` 运行，App 会自动装到手机上。
6. 首次安装个人证书签名的 App 后，如果提示「不受信任的开发者」，在 iPhone `设置 > 通用 > VPN与设备管理` 里找到你的 Apple ID 点「信任」即可。

### 资源文件说明

`P4CANFusion/Resources/` 下包含：

- `index.html`：出厂内置中文仪表盘页面
- `ble-shim.js`：把网页 `fetch('/api/...')` 路由到蓝牙隧道的脚本
- `fonts/geist-lab.woff2` 与 `fonts/geist-mono-lab.woff2`：页面字体

如果你修改了默认界面并想让新装用户直接内置新版，替换 `Resources/index.html` 后重新编译即可；日常界面微调**不需要重新编译**，更新 JSON 就行。


---

## v2.1 更新说明

- **专用 5-Tab 界面**：`apps/app_ui.html` 为 Android/iOS 共用页面（已分别复制到 `android/app/src/main/assets/index.html` 与 `ios/P4CANFusion/Resources/index.html`），采用总览 / 控制 / 车况 / 自动化 / 设备五页结构，功能精简为基线固件已支持项。
- **统一原生桥**：页面通过 `Native.invoke(method, args)` 调用原生能力：
  - Android：`window.P4AppNative.invoke(method, argsJson, cbId)`，原生回调 `window.__p4AppResolve(cbId, ok, payloadJson)` 与事件 `window.__p4AppEvent(eventJson)`。
  - iOS：`window.webkit.messageHandlers.p4app.postMessage({method, args, cbId})`，同样通过 `__p4AppResolve` / `__p4AppEvent` 回调。
  - 支持方法：`getState`、`scan`、`stopScan`、`connect`、`disconnect`、`getUpdateSource`、`setUpdateSource`、`checkUiUpdate`、`applyUiUpdate`、`importUiJson`、`resetUi`、`checkFirmwareUpdate`、`downloadAndOta`、`pickFirmwareAndOta`、`checkAppUpdate`、`installAppUpdate`、`openExternal`、`toast`。
- **在线更新**：
  - **界面包**：`checkUiUpdate` 拉取 `p4-ui-update.json` 并校验版本 / `minShell` / SHA-256，确认后写入本地并自动刷新。
  - **固件**：`checkFirmwareUpdate` 读取 `HalfBilt/P4CAN-Fusion` 最新 Release，`downloadAndOta` 下载 C6 OTA `.bin` → 校验首字节 `0xE9` 与 SHA-256 → 蓝牙 OTA 写入并回传进度。
  - **App**：`checkAppUpdate` 比较版本；Android `installAppUpdate` 下载 APK → 校验 → 通过 `ApkProvider` 调起系统安装器（首次需允许安装未知来源应用）；iOS 打开 Release 页面由用户签名安装。
- **预览模式**：直接用浏览器打开 `apps/app_ui.html`（或加 `?demo=1`）会启用本地模拟后端，便于查看界面与演示闭环；连接真实板子请使用 App 或在板子热点下访问网页端。
- **重新生成界面热更新包**：`python tools/make_ui_update.py --version 4 --min-shell 3 --log "更新说明"`。
