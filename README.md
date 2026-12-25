# P4CAN-Fusion

基于 **P4can-universal-noreboot-plus** 核心固件 + **卡片式蓝白网页视觉风格** + **专用 5-Tab 原生蓝牙控制 App（支持界面包 / 固件 / App 在线更新）** + **CAN 只读车辆状态遥测** 的 ESP32-P4 特斯拉 CAN 网关项目。

- 适用硬件：**ESP32-P4 + ESP32-C6（32MB Flash），板卡版本 v3.2**（编译参数 `ChipVariant=postv3`）
- 固件版本：`v2.1.0-Fusion`
- 开源协议：GPL-3.0-or-later（延续上游固件协议，见 [LICENSE](LICENSE)）

---

## 1. 本项目与参考项目的关系

本项目**不是功能缝合包**，边界划分如下：

| 部分 | 来源与说明 |
| --- | --- |
| **核心功能 / CAN 逻辑 / Web API** | **完全来自 `VictorHall6055/P4can-universal-noreboot-plus`**（及其上游 GPL 项目）。保留其全部原生功能与原有 Web API 行为。 |
| **网页端视觉风格** | 仅借鉴 `lipanlp/Tesla-P4CAN-Ultra` 的**界面视觉语言**（蓝白柔和渐变背景、圆角白色卡片、大号状态字、悬浮底部导航高亮胶囊、深色模式适配）。**不包含、不引入**该项目的爆闪、眨眼雨刮等额外功能代码或接口。 |
| **蓝牙控制 App 与界面 JSON 更新** | 借鉴 `baicyber/P4can-No-Reboot` 的「**原生 WebView 壳 + JSON 界面更新**」机制，以及蓝牙控制思路。**App 安装一次后，只需更新一个 `p4-ui-update.json` 文件即可更新界面**，无需重新安装 App。 |

详细的原作者、上游传承与许可证信息请见 [THIRD_PARTY.md](THIRD_PARTY.md)。


---

## v2.1.0 新增与重构

### 1. Wi-Fi 中继稳定性增强（`p4_uplink.h`）
- **真实链路健康探测**：每 8 秒对网关做非阻塞 TCP 探测（连续 3 次不可达才触发自愈重连），每 20 秒探测外网（223.5.5.5:53）仅作状态展示，避免受限内网误判；状态接口新增 `gatewayOk / internetOk / gatewayRttMs / netRttMs / gatewayFails / channel / autoHeals / nextRetryInSec / lastDropReason / subnetConflict`。
- **DHCP 假在线自愈**：STA 关联 15 秒后仍为 `0.0.0.0` 时自动重关联；退避加入 ±15% 抖动，避免多设备同步重连风暴。
- **不再固定 BSSID**：只锁定信道，允许 Mesh / 多 AP 环境下选择同信道更优节点；持续保持 `WIFI_PS_NONE` 与 `WIFI_AP_STA` 常驻，不重启 SoftAP 踢掉手机。
- **手动立即重连**：`POST /api/wifi/uplink?reconnect=1`（App 与网页均有按钮）。
- **网段冲突一键修复**：检测到上游网段与热点冲突时，页面给出提示并可一键 `POST /api/wifi/radio?apIpMode=1` 将热点 IP 切换为 `100.100.1.1` 后重启热点。

### 2. CAN 只读车辆状态遥测（`vehicle_telemetry.h`）
- 新增 `GET /api/vehicle/status`（所有信号均带 `*Seen` 新鲜度标记，超期显示 `--`，绝不以 0 冒充真实数据）：
  - 挡位 `0x118`、车速 `0x257`、SOC `0x292`（`0x33A` 兜底）、续航 `0x33A`、电池电压/电流/功率 `0x132`、满充/剩余能量 `0x352`（兼容新旧两种格式）、BoL `0x392/0x292`、电池最高/最低温度与电芯电压 `0x332`、车外温度 `0x321`、四轮胎压/胎温 `0x219`、车门/前备箱/后备箱/喇叭 `0x2E1/0x102/0x103`、灯光 `0x3F5`、充电状态 `0x204`、车机/AP 板温度 `0x353/0x3FC`、电池温度历史曲线（60 点 × 1 分钟）。
- 新增 `POST /api/vehicle/reference?kwh=xx.x`（或 `kwhX10`）手动标定满充参考容量 BoL（30~150 kWh，`0` 恢复自动），用于计算 SoH 电池健康度。
- 全部为被动只读监听，不进入任何 CAN 发送路径。

### 3. 板卡健康与启动黑匣子（`board_diag.h`）
- 新增 `GET /api/board/status`：ESP32-P4 内部硬件温度传感器（自动量程切换，≥65°C 偏热、≥78°C 高温提示）、峰值温度、剩余堆、运行时间、复位原因、最近 10 次启动记录（`bootLog`，含上次异常/正常关机前运行秒数、芯片温度、剩余堆），以及 BODY / CHASSIS / PARTY 三条 CAN 总线在线状态与帧龄。
- 采用 `RTC_NOINIT_ATTR` CRC32 面包屑（每 2 秒更新，不写 Flash）+ NVS 环形记录，Panic / 看门狗 / 欠压复位后可溯源。

### 4. 手机 App 重构为专用 5-Tab 界面（`apps/app_ui.html`）
- 借鉴 `baicyber/P4can-No-Reboot` 的 App 形态（**总览 / 控制 / 车况 / 自动化 / 设备**），精简为当前固件已支持的功能，**不包含**爆闪、眨眼雨刮、氛围灯等额外功能：
  - **总览**：车型 + 电量/续航、车辆主视觉、挡位/车外温度/电池均温、Wi-Fi 中继状态横幅、可编辑快捷开关（2~6 个，持久化到本地）、芯片温度入口。
  - **控制**：灯光（领航强制远光、动态刹车灯三档、后雾灯领航模式、倒车后雾灯、鸣笛联动远光）、副驾座椅记忆、辅助（连续 AP、DMS、ISA 抑制、召唤 TLSSC）、行车（SmartShift、开门取消、踏板映射）、更多（实验室开关、重启板子、独立抓包）。
  - **车况**：四轮胎压/胎温俯视图（bar/kPa 切换）、SOC/续航/均温、30 分钟/1 小时电池温度 SVG 曲线、SoH/能量/电压电流/功率/电芯压差/加热状态/BoL 标定、车门与灯光状态芯片。
  - **自动化**：SmartShift（含平顺预设）、NAG（A/B/C/H 模式）、自动转向灯延迟、TLSSC 免重启与清缓存、电池预热目标温度、动态刹车灯。
  - **设备**：蓝牙管理、Wi-Fi 中继配置与健康度、热点与射频设置、固件升级（在线检查 Release + 蓝牙 OTA / 本地 .bin）、界面包更新、App 自更新、板卡健康与启动记录、关于与致谢。
- **全部控制闭环**：每个开关/分段按钮都调用真实板端 API，失败回滚并提示，成功后回读状态再渲染；无假按钮、无仅本地状态。
- **在线更新**：界面包（`p4-ui-update.json`，`minShell=3`）、固件（读取 GitHub Release 资产并下载 → SHA-256 校验 → 蓝牙 OTA）、App 自更新（Android 下载 APK 并调起系统安装器；iOS 打开 Release 下载页）。
- 原生壳版本升至 **Shell v3**（Android `versionCode 3 / 2.1.0`，iOS `2.1.0 / build 3`）。

### 5. 网页端增强
- 首页新增 **车辆状态** 卡片（挡位、车速、车外温度、SOC、续航、电池均温、功率、SoH、能量、电压电流、电芯压差、四轮胎压、车门/灯光/充电状态、BoL 标定），设置页新增 **板卡健康与启动黑匣子** 卡片。
- Wi-Fi 中继面板新增网关/外网连通、探测延迟、信道/热点 IP、自动自愈/下次重试、最近掉线原因、**立即重连** 与 **网段冲突一键修复**。
- 网页端与 App 使用同一套 `/api/vehicle/status`、`/api/board/status` 与 `/api/wifi/uplink` 接口。

### 6. 致谢（按指定名单）
```
@06066060606060 — P4can-universal-unlock：P4-CAN 通用底层框架与 v3.29.3 基线。
@baicyber — P4can-No-Reboot：0x331 TLSSC 缓存回放免重启思路、唤醒诊断与蓝牙管理架构。
@kl79613 — P4Can-automatic-shifting：SmartShift 自动换挡核心引擎（MIT）。
@lipanlp — Tesla-P4CAN-Ultra：动力电池健康监控、芯片温控与板卡启动黑匣子参考（GPL-3.0）。
@lingxin7377 — P4CAN-ProMax：驻车空调干燥等功能思路参考。
@dalathegreat — Battery-Emulator：特斯拉 BMS CAN 帧解码参考。
flipper-tesla-fsd：0x331 TLSSC 恢复原理参考。
基础固件与上游贡献者：VictorHall6055（P4can-universal-noreboot-plus）及 P4-CAN 社区。
```
详细出处与许可证见 [THIRD_PARTY.md](THIRD_PARTY.md)。

---

## 2. 保留的基础固件功能（原封不动）

`P4CAN-Fusion` 完整保留基础固件的全部能力，包括：

- **TLSSC 防重启（`0x331` 高优先级回放，含独立 `/api/tlssc-nr/*` 配置）**
- 灯光 / 鸣笛联动（含 AP 强制远光权限、动态刹车灯、后雾灯领航、倒车后雾灯等原生项）
- **Wi-Fi 中继（Uplink）与 DNS 过滤 / 广告过滤**、双频 AP 射频配置
- **座椅记忆**（`/api/seat/*`）
- **独立 CAN 抓包（`/api/capture/*`）** 与启动抓包导出
- SmartShift 自动换挡、R79 计时优化、NAG 提醒抑制（多方案）、ISA 提醒抑制、关闭驾驶员监控、视觉限速控制、自动转向灯、召唤辅助、Continuous AP、S3XY 蓝牙按键等。
- 中文 / 英文双语仪表盘，以及支持自定义引脚（CAN GPIO 映射）、车辆拓扑配置（Model 3 / Model Y / Model Y L 等）。

---

## 3. 目录结构

```text
P4CAN-Fusion/
├── P4CAN-Fusion.ino            # 固件主程序（含蓝牙桥任务启动）
├── p4_ble_bridge.h             # PCAN GATT 蓝牙桥（HTTP-over-BLE 隧道 + 蓝牙 OTA）
├── web_api.h                   # 基础固件 Web API（含 /api/ble-bridge/stats）
├── dashboard_source.html       # 英文仪表盘源码（已套新主题）
├── zh-CN/                      # 中文正式版 / 演示版仪表盘
├── index_html.h                # 由 tools/build_dashboard.py 生成的内嵌 gzip 网页
├── Final-Build/                # 已编译好的固件（OTA 包、整包、manifest.json 含 SHA-256）
├── p4-ui-update.json           # App 界面热更新 JSON 文件（可直接导入手机测试）
├── web/                        # 可在电脑浏览器直接打开的演示网页
├── apps/
│   ├── android/                # Android 原生壳源码（完整 Android Studio / Gradle 工程）
│   └── ios/                    # iOS 原生壳源码（完整 .xcodeproj，可直接用 Xcode 打开）
├── scripts/                    # 主题 CSS 层与一键套用主题、整理致谢卡片的脚本
├── tools/
│   ├── build_release.py        # 一键构建 C6 固件（支持 zh-CN / en）并生成带 sha256 的清单
│   ├── build_dashboard.py      # 将 HTML 仪表盘压缩嵌入 index_html.h
│   └── make_ui_update.py       # 把修改后的 HTML 打包成 p4-ui-update.json
└── docs/
    ├── BLE_PROTOCOL.md         # 蓝牙 GATT 服务与协议说明
    └── UI_UPDATE_JSON.md       # App 界面 JSON 热更新格式与使用说明
```

---

## 4. 固件烧录与升级（P4 + C6，32MB，v3.2）

### 4.1 直接下载使用（推荐）

`Final-Build/` 目录已内置编译好的固件：

| 文件 | 用途 |
| --- | --- |
| `P4CAN-Fusion.C6.zh-CN.OTA.v2.1.0.bin` | **网页 OTA 升级包（中文版界面）**。适用于当前已经在跑同分区表（`app5M_fat24M_32MB`）的基础固件，通过 Wi-Fi 热点网页直接上传升级，**保留 NVS 配置**。 |
| `P4CAN-Fusion.C6.en.OTA.v2.1.0.bin` | 同上，**英文版界面**。 |
| `P4CAN-Fusion.C6.zh-CN.FULLFLASH.v2.1.0.merged.bin` | **USB 整包（中文版）**，从地址 `0x0` 刷入。用于全新板子首次烧录或恢复。 |
| `P4CAN-Fusion.C6.en.FULLFLASH.v2.1.0.merged.bin` | 同上，英文版界面。 |
| `P4CAN-Fusion.Android.v2.1.0.apk` | **已编译并签名的安卓安装包**，可直接安装（或到私有仓库的 Pre-release 页下载）。 |
| `P4CAN-Fusion.iOS.v2.1.0.unsigned.ipa` | **已编译的 iOS 安装包（未签名，ARM64）**，需用 AltStore / Sideloadly / 爱思助手签名后安装。 |
| `manifest.json` | 固件与 App 安装包的文件大小与 SHA-256 校验值。 |

以上全部文件也已打包上传到本仓库的私有 Pre-release（测试预发布）页面：**`Releases → v2.0.0-test`**（仓库保持私有，发布页仅你和受邀协作者可见，不会对外公开）。

- **Wi-Fi 网页升级方法**：手机/电脑连接板子 Wi-Fi 热点（默认 SSID 形如 `P4-CAN`，密码与基础固件一致），浏览器打开板子管理页面（默认 `http://192.168.4.1`），在系统/设置里的 OTA 上传处选择 `*.OTA.v2.0.0.bin` 上传。上传完成后板子自动重启。
- **USB 整包烧录方法**（使用 esptool）：
  ```bash
  esptool.py --chip esp32p4 -p COMx -b 460800 write_flash 0x0 P4CAN-Fusion.C6.zh-CN.FULLFLASH.v2.1.0.merged.bin
  ```

### 4.2 自行编译固件

- Arduino-ESP32 核心版本：**3.3.12**（请勿使用 3.3.13，后者存在 TWAI HAL 符号变更导致链接失败）。
- FQBN：
  ```
  esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,PartitionScheme=app5M_fat24M_32MB,PSRAM=enabled,USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio
  ```
- 一键构建（默认只构建你的板子对应的 **C6** 中文 + 英文版本，输出到 `Final-Build/`）：
  ```bash
  python tools/build_release.py --cli path/to/arduino-cli --hosted C6 --languages zh-CN en
  ```
  如以后需要 C5 协处理器版本，可加 `--hosted both`。

---

## 5. 蓝牙 App（Android / iOS）

### 5.1 它是怎么工作的

固件在热点启动后自动开启 PCAN GATT 蓝牙外设（服务 UUID `5043414e-0001-1000-8000-00805f9b34fb`）：

1. **HTTP-over-BLE 隧道**：App 通过蓝牙命令/通知特征转发标准 HTTP 请求到板子本机 `127.0.0.1:80`，因此**手机不需要连接板子的 Wi-Fi**，所有网页控制项在蓝牙下都能用。
2. **本地页面秒开**：App 把仪表盘 HTML 放在手机本地，通过本地拦截加载，蓝牙只传 API 数据，不用像网页端那样经慢速蓝牙下载几百 KB 页面。
3. **界面 JSON 热更新（重点）**：
   - App 安装包里有出厂内置界面；
   - 之后修改了界面（改 `zh-CN/dashboard_source.zh-CN.html` 或主题 CSS），只要运行 `python tools/make_ui_update.py` 生成新的 `p4-ui-update.json`；
   - 手机端通过**远程 URL 检查更新**或**从手机本地导入 JSON 文件**，即可把界面升级到新版（校验版本号、`minShell` 和 `sha256`），**完全不用重新打包或安装 App**。
   - 随时可以一键「恢复出厂内置界面」。
4. **蓝牙固件 OTA**：App 顶栏「OTA」按钮可直接选择手机上的 OTA `.bin` 固件经蓝牙刷写（独立 OTA 特征 + 分块偏移校验 + CRC32），无需 Wi-Fi。

详细格式与用法见 [docs/UI_UPDATE_JSON.md](docs/UI_UPDATE_JSON.md) 和 [apps/README.md](apps/README.md)。

### 5.2 怎么安装到手机

**云端已编译好的成品包已放在仓库里**（同时也可在仓库 `Releases` 的 `v2.0.0-test` 测试预发布页一键下载）：

- **Android**：直接下载安装 `Final-Build/P4CAN-Fusion.Android.v2.1.0.apk`（已用固定证书签名，覆盖升级不会报签名冲突；首次安装需在手机系统弹窗允许「安装未知来源应用」）。
  - 以后自己重新编译时，正式签名证书位于 `keystore/fusion.p12`（storeType `PKCS12`，密码 `p4canfusion`，别名 `fusion`），只要保持使用它签名就能一直覆盖升级。
- **iOS**：下载 `Final-Build/P4CAN-Fusion.iOS.v2.1.0.unsigned.ipa`（Apple Silicon/Xcode 真机编译的 `arm64` 包，已去除调试动态库，**未签名**）。安装方法任选其一：
  1. **Sideloadly / AltStore（Windows 可用，推荐）**：电脑装好 iTunes 与对应工具，用数据线连 iPhone，选择该 `.ipa`，登录你自己的 Apple ID 完成签名并安装（免费 Apple ID 7 天有效，到期用工具续签或重签即可）。
  2. **爱思助手**：电脑打开爱思助手 →「IPA 签名」→ 选择此 `.ipa` 和你的 Apple ID 签名，然后连接手机安装。
  3. **有 Mac + Xcode**：直接打开 `apps/ios/P4CANFusion.xcodeproj`（已生成好），选你的 Apple ID 团队，连手机 `Cmd+R` 安装。
- **云端重新编译（GitHub Actions）**：仓库已内置 `.github/workflows/build-apps.yml`，修改 `apps/` 下代码推送到 `main` 会自动重新编译 APK 和 IPA；也可在 GitHub 仓库网页点 `Actions → Build Android APK & iOS IPA → Run workflow` 手动触发，编译产物在运行结果的 Artifacts 里下载。

---

## 6. 快速体验与调试

- 电脑浏览器预览新界面（含模拟数据）：直接打开 `web/demo.zh-CN.html` 或 `web/demo.en.html`。
- 检查蓝牙桥运行状态：在浏览器访问 `http://192.168.4.1/api/ble-bridge/stats`。
- 在蓝牙模式下，网页里的「Wi-Fi OTA 上传」会被拦截并引导使用 App 的「OTA」蓝牙升级功能，避免网页固件上传走不通的通道。

---

## 7. 致谢

P4CAN-Fusion 建立在多个开源项目的成果之上，在此郑重感谢原作者和贡献者：

1. **核心固件基础**：[`VictorHall6055/P4can-universal-noreboot-plus`](https://github.com/VictorHall6055/P4can-universal-noreboot-plus)（本项目核心功能与基础代码的主要来源）；
   - 上游传承：[`CARyanChan/P4can-universal-noreboot`](https://github.com/CARyanChan/P4can-universal-noreboot)、[`06066060606060/P4can-universal-unlock`](https://github.com/06066060606060/P4can-universal-unlock)（GPL-3.0-or-later），以及功能灵感参考 `i520e3e4/p4can-unlock-more`；
   - 维护者与贡献者：一缕微光、LP_YL、XBmod、Frizull、3dfx、SupXL，以及 `kl79613`（SmartShift 自动换挡逻辑）等。
2. **网页视觉风格参考**：[`lipanlp/Tesla-P4CAN-Ultra`](https://github.com/lipanlp/Tesla-P4CAN-Ultra) —— 仅参考其卡片式蓝白界面风格与配色语言，未合并其功能代码。
3. **蓝牙控制与 App 形态参考**：
   - [`baicyber/P4can-No-Reboot`](https://github.com/baicyber/P4can-No-Reboot)（界面 JSON 热更新机制思路，以及上游防重启概念、Wi-Fi 中继 `p4_uplink.h`、独立抓包 `feifan_capture.h` 模块来源）；
   - [`baicyber/P4can-Bluetooth`](https://github.com/baicyber/P4can-Bluetooth)（蓝牙直连控制思路参考）。
4. **硬件与平台**：Espressif ESP32-P4 / ESP32-C6、Arduino-ESP32 开源社区、ESP-Hosted。
5. 参考固件早期引用过第三方 MIT 模块（`p4_uplink.h`、`feifan_capture.h`），相关 MIT 版权声明保留在各源文件头部。

> 免责声明：本项目为个人学习与爱好者开源项目，与 Tesla, Inc. 无任何隶属或官方关系。Tesla、Model 3、Model Y、Autopilot、FSD 等商标归 Tesla, Inc. 所有。修改车辆 CAN 总线行为存在风险，请自行评估并在确保安全的前提下使用。
