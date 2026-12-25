# P4CAN Link

> **P4CAN Link — 为 2022 款 Model Y（Model Y Legacy）定制的特斯拉 CAN 固件 + 网页端 + 原生蓝牙 App**  
> 硬件平台：ESP32-P4 + ESP32-C6（32MB Flash，板卡 v3.2）

- 固件版本：`v2.4.0-Link`
- 目标车型：**2022 款 Model Y（Model Y Legacy，车辆配置 Profile 3）**，三路 CAN：`BODY + CHASSIS + PARTY`，怀挡拨杆，HW3，热泵空调
- 硬件：ESP32-P4 + ESP32-C6，32MB，板卡 v3.2（`ChipVariant=postv3`）
- 开源协议：GPL-3.0-or-later（延续上游固件协议，见 [LICENSE](LICENSE)）
- 公开仓库：`https://github.com/HalfBilt/P4CAN-Link`（公开开源，App 在线更新无需填写 Token）

> ⚠️ **安全提示**：本固件及实验性车控功能仅供封闭场地与台架研究测试。任何涉及辅助驾驶、召唤、换挡、座椅、灯光与车身控制的功能都要求驾驶员全程保持专注并随时接管；请勿在公共道路使用爆闪、强制远光、后雾灯领航等可能影响其他交通参与者的功能。使用即代表自行承担全部风险，详见文末免责声明。

---

## 1. 项目定位

P4CAN Link 不是功能大杂烩，而是**面向 2022 款 Model Y 的实用定制固件**：

| 部分 | 说明 |
| --- | --- |
| 核心固件 / CAN 逻辑 / Web API | 完全来自 `VictorHall6055/P4can-universal-noreboot-plus` 主干（含 `P4can-universal-unlock`、`kl79613/P4Can-automatic-shifting` 等上游谱系），保留基础固件的原有功能与接口行为 |
| 灯光设置 | **严格按照 `VictorHall6055/P4can-universal-noreboot-plus` 基线实现与命名**（AP 强制远光、远光爆闪手势/立即、喇叭联动远光、动态刹车灯、后雾灯领航模式、倒车后雾灯照明、后雾灯爆闪），不引入 Ultra 的眨眼雨刮、氛围灯等额外模块 |
| 座椅控制 | 采用上游修复版 `seat_control.h`（参考 `Kaiser-DMr/p4can-firmware-ban-reboot-fix` 对 `VictorHall6055` `seat_memory` 的四处关键修复）：主驾 + 副驾四轴、腰托、5 种按摩、两档记忆、自动便利进出 |
| 网页端视觉 | 仅借鉴 `lipanlp/Tesla-P4CAN-Ultra` 的卡片式蓝白视觉语言（圆角卡片、大号状态字、胶囊导航、深色模式），并在此基础上做 2022 Model Y 精简与优化 |
| 手机 App | 借鉴 `baicyber/P4can-No-Reboot` 的「原生壳 + JSON 界面热更新」机制与 App 形态，重新实现为 5-Tab 专用界面（总览 / 控制 / 车况 / 自动化 / 设备），支持界面包 / 固件 / App 在线更新 |
| 新增参考 | `Kaiser-DMr/p4can-firmware-ban-reboot-fix`（座椅修复、开门自动双闪、模块总开关）、`joshwardell/Model3CAN` 与 `commaai/opendbc`（信号位核对）、`dalathegreat/Battery-Emulator`（BMS 帧验证）、`flipper-tesla-fsd`（TLSSC 原理） |

---

## 2. 功能总览（均为 2022 款 Model Y 适用项）

### 2.1 驾驶辅助与行车

- **TLSSC 免重启（0x331 缓存回放）**：`/api/tlssc-nr/status`、`/api/tlssc-nr/set`；支持开关、清除缓存、补发统计。
- **SmartShift 自动换挡**：`/api/smartshift/stats|update`，支持平顺预设（`preset=smooth`）；自动识别 0x229 / 0x678 协议。
- **NAG 防握力提醒抑制**：A / B / C / H 模式（`/api/nag/mode?m=0|1|3|7`），`/api/nag/update?enabled=0|1`。
- **连续 AP（Continuous AP）**：拨杆双击 / 滚轮单击 / 滚轮双击，`/api/continuous-ap/config?enabled=&method=`。
- **驾驶员监控（DMS）**、**ISA 限速提示抑制**、**召唤 TLSSC**：`/api/driver-monitoring/config`、`/api/isa-suppression/config`、`/api/summon/tlssc-enable|disable`。
- **踏板映射（0x334）**：原厂 / 舒适 / 运动 / 性能，`/api/pedalmap/set?mode=STOCK|CHILL|SPORT|PERFORMANCE`。
- **AP 驾驶模式 / 动能回收**：`/api/features/ap-drive-profile?enabled=&regen=STANDARD|REDUCED|MINIMAL`。
- **开门取消**、**R79 计时**、**自动变道**、**ULC** 等基础固件已有功能保持可用（Web 端实验页默认隐藏，接口保留）。

### 2.2 灯光（严格对齐 VictorHall6055 基线）

| 功能 | 接口参数 | 说明 |
| --- | --- | --- |
| AP 强制远光 | `apForcedHighBeam=0|1` | Autopilot 内推一次拨杆开启，再推一次恢复 |
| 远光爆闪手势 | `strobeGesture=0|1` | 3 秒内连拉 3 次左拨杆启停 70ms 远光爆闪 |
| 远光爆闪（立即启停） | `strobeActive=0|1` | 仅当前生效，重启不保留 |
| 喇叭联动远光 | `hornFlash=0|1` | 轻按喇叭闪 2 下远光，长按连闪，松手停止 |
| 动态刹车灯 | `dynamicBrakeMode=0|1|2` | 关闭 / 轻踩 / 深踩 |
| 后雾灯领航模式 | `pilotMode=0|1|2|3` | 关闭 / 手势 20 闪 / 领航脉冲 / 领航常亮 |
| 倒车后雾灯照明 | `reverseRearFog=0|1` | 挂 R 挡自动点亮后雾灯 |
| 后雾灯爆闪触发 | `rearFogBurst=1` | 触发 20 次后雾灯爆闪 |

统一接口：`GET /api/lighting/stats`，`POST /api/lighting/update?...`。App「控制 → 灯光」与 Web「灯光与领航模式」面板均按上表提供完整设置。

### 2.3 座椅（主驾 + 副驾，v2.2 重做）

参考上游修复版实现（`seat_control.h` / `seat_control_pure.h` / `seat_lumbar_pure.h`）：

- **反馈**：主驾位置 `0x4E2`、副驾位置 `0x4E3`（mux5，四轴 12-bit）；副驾占位/安全带 `0x31A` / `0x3C3`。
- **控制**：`0x4F3 UI_frontSeatRequests`，每帧只写本侧 8 个轴位，byte2 为腰托位，byte3 显式写入 `UI_seatAdjustmentSource`（主驾=1，副驾=2），**不再依赖容易失效的抓包模板**。
- **四轴手动调节**：前后导轨、靠背角度、整体高度、坐垫倾角，按住移动、松手即停，最长 750ms 租约自动续期。
- **四向腰托**：上 / 下 / 顶出 / 收回。
- **5 种按摩**：深压、波浪、揉捏、脉动、对角（腰托气囊节奏）。
- **两档记忆**：有人位 / 无人位，保存当前四轴位置，闭环移动到目标位。
- **自动便利进出（副驾）**：检测到「有人 + 已系安全带」后自动调至有人位；P 挡静止、无人且解开安全带 1.5 秒后自动回无人位。默认关闭，仅 P 挡动作。
- **物理按键让行**：操作车内实体座椅按键（`0x3C3` 副驾 / `0x3C2` 主驾）时立即停止并让出控制权。
- 接口：`GET /api/seat/stats`，`POST /api/seat/config?auto=0|1&returnUnoccupied=0|1`，`POST /api/seat/action?action=move|stop|save|recall|massage&side=L|R&slot=occ|unocc&mask=0x...&mode=0..5`（同时兼容旧版 `save_unoccupied` 等别名）。

### 2.4 车身与自动化

- **开门自动双闪**（新增）：车门状态 `0x102/0x103` → 模拟原车双闪按键帧 `0x3C2 MUX0` → `0x3F5` 闭环确认；可选四门、最短点亮时长 0/2/5/10/30 秒/一直闪；车主手动操作立即让出控制权。接口：`GET /api/door-hazard/stats`，`POST /api/door-hazard/update?enabled=&doors=0..15&hold=0..600|forever`。
- **车控总开关（维修模式）**（新增）：`GET/POST /api/system/module-switch?enabled=0|1`；关闭后暂停所有车控 CAN 发送（仅 P 挡可关闭），蓝牙 / 网页 / 只读遥测 / 诊断不受影响，状态存 NVS。
- **电池预热**：`/api/preheat/stats|set`，目标温度 20.0~50.0°C。
- **自动转向灯**：`/api/blinkA/stats|enable|disable|delay`。
- **独立抓包**：`/api/capture/status|start|stop|clear|frames|export.csv`（只读环缓冲）。
- **重启板子**：`POST /api/system/reboot`。

### 2.5 只读车辆状态遥测（不发送任何 CAN 帧）

统一接口：`GET /api/vehicle/status`，所有信号带 `*Seen` 新鲜度标记，超期自动显示 `--`。

| 类别 | 信号与来源 |
| --- | --- |
| 行车 | 挡位 `0x118`、车速 `0x257`、刹车灯 `0x118` |
| 电池 | SOC `0x292`（`0x33A UI_SOC` 兜底）、续航/理想续航/额定能耗 `0x33A`、电压/电流/功率 `0x132`、满充/剩余能量/距充满 `0x352`、BoL `0x392/0x292`、SoH（手动或自动 BoL）、电池最高/最低温度与电芯电压 `0x332`、电池温度 1 小时历史曲线 |
| 热管理 | `0x312`：散热功率、冷却液流量、进液目标温度（冷/热/被动）、无流量请求 |
| 充电 | `0x204`：充电状态/故障、AC 当前/最大功率；`0x333`：充电限流、终止 SOC |
| 车身 | 车外温度 `0x321`、四轮胎压/胎温 `0x219` 与 `0x31F`、车门/前备箱/后备箱/喇叭 `0x2E1/0x102/0x103`、灯光状态 `0x3F5` |
| 温度 | 车机 CPU 温度 `0x353`、AP 板温度 `0x3FC` |
| 加速计时 | 由 `0x257` 车速驱动：最佳 / 最近 0-100 km/h、0-60 km/h 分段、实时计时；最佳成绩存 NVS（`POST /api/vehicle/accel/reset` 清除） |

满充参考容量标定：`POST /api/vehicle/reference?kwh=xx.x`（30~150 kWh，`kwhX10=0` 恢复自动）。

### 2.6 板卡健康与启动黑匣子

`GET /api/board/status`：

- ESP32-P4 内部硬件温度传感器（自动量程，≥65°C 偏热、≥78°C 高温提示）、峰值温度、剩余堆、最小剩余堆、运行时间；
- 本次复位原因、最近 10 次启动记录（上次运行秒数、芯片温度、剩余堆、启动耗时）；
- BODY / CHASSIS / PARTY 三条 CAN 总线在线状态与帧龄。
- 采用 `RTC_NOINIT_ATTR` CRC32 面包屑（每 2 秒更新，不写 Flash）+ NVS 环形记录，Panic / 看门狗 / 欠压复位后可溯源。

### 2.7 Wi-Fi 中继稳定性增强

`GET/POST /api/wifi/uplink`、`/api/wifi/uplink/scan`、`/api/wifi/filter`、`/api/wifi/status|radio|apply`：

- 网关 TCP 健康探测（每 8 秒，连续 3 次失败才触发自愈重连）；外网可达性探测（每 20 秒，仅状态展示）；
- STA 关联 15 秒仍无 IP 自动重关联；退避加入 ±15% 抖动；不固定 BSSID，兼容 Mesh / 多 AP；
- 手动立即重连：`POST /api/wifi/uplink?reconnect=1`；
- 网段冲突一键修复：`POST /api/wifi/radio?apIpMode=1`（热点 IP 切换为 `100.100.1.1` 并重启热点）；
- 状态字段：`gatewayOk / internetOk / gatewayRttMs / netRttMs / channel / autoHeals / nextRetryInSec / lastDropReason / subnetConflict` 等；
- 中继域名过滤（DNS 层黑/白名单、联网检测伪装），状态存 NVS。

### 2.8 手机 App（v2.4 / Shell v6）

- 专用 5-Tab 界面（`apps/app_ui.html`）：**总览 / 控制 / 车况 / 自动化 / 设备**，仅保留 2022 Model Y 适用功能。
- **全新蓝牙连接页**：渐变雷达扫描动画、信号强度条设备卡片、上次设备一键连接、连接成功状态卡、断开/重扫；首次无保存设备时不再自动连接陌生设备，而是由 App 引导扫描连接。
- **全部控制闭环**：每个开关/按钮调用真实板端 API，失败回滚并提示，成功后回读状态再渲染。
- **在线更新**：
  - 界面包：`p4-ui-update.json`（v6，`minShell=6`），校验版本 / `minShell` / SHA-256；
  - 固件：读取 GitHub Release 的 C6 OTA `.bin` → 下载 → 校验首字节 `0xE9` 与 SHA-256 → 蓝牙 OTA 写入；
  - App：Android 下载 APK 并调起系统安装器（`ApkProvider` + 未知来源权限引导）；iOS 打开 Release 页面由用户签名安装。
- **App 图标**：Android 自适应图标（mipmap + `mipmap-anydpi-v26`）与 iOS `Assets.xcassets/AppIcon` 已内置。
- 版本：Android `2.4.0`（versionCode 6），iOS `2.4.0`（build 6），原生壳 `SHELL_VERSION = 6`。

### 2.9 网页端（v2.2 优化）

- 首页：车辆状态卡片（含能耗、热管理、加速计时、胎压、SoH、BoL 标定等）；设置页：板卡健康与启动黑匣子、车控总开关。
- 功能页：新增「开门自动双闪」卡片；**座椅面板已重做**为主驾/副驾四轴、腰托、按摩与记忆；「实验」页及无实际用途的 LAB 入口默认隐藏，界面更干净。
- Wi-Fi 中继面板：健康度、探测延迟、信道、自动自愈、最近掉线原因、立即重连、网段冲突一键修复。
- 中英文与演示版（`web/demo.*.html`）同步更新。

---

## 3. 硬件与车辆配置

| 项目 | 要求 |
| --- | --- |
| 主板 | ESP32-P4 + ESP32-C6（ESP-Hosted SDIO Wi-Fi），32MB Flash，板卡版本 v3.2 |
| 编译 FQBN | `esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,PartitionScheme=app5M_fat24M_32MB,PSRAM=enabled,USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio` |
| Arduino-ESP32 | **3.3.12**（3.3.13 存在 TWAI 兼容问题，请勿升级） |
| 车辆 | 2022 款 Model Y（Model Y Legacy）；首次启动在网页端选择 **Model Y Legacy**（Profile 3），拓扑 `BODY + CHASSIS + PARTY`，转向灯 `STALK` |
| CAN 接线 | BODY / CHASSIS / PARTY 三路；默认引脚见 `pin_config.h`，可在网页「系统 → CAN GPIO」调整 |
| 热点 | SSID 默认 `P4-CAN`，默认密码 `12345678`，管理页 `http://192.168.4.1` |

> 其他车型（Model Y L、Model Y Juniper、Model 3 Highland/Legacy）虽保留 Profile 选项，但本项目仅针对 2022 款 Model Y 做功能取舍与验证；切换车型后部分功能会被能力检测自动禁用。

---

## 4. 快速开始

### 4.1 烧录固件

1. **网页 OTA（推荐，保留配置）**：连接板子热点 `P4-CAN` → 打开 `http://192.168.4.1` → 系统/设置 → 固件升级 → 选择 `Final-Build/P4CAN-Link.C6.zh-CN.OTA.v2.4.0.bin`（或 `en`）上传。
2. **USB 整包（首次烧录 / 救砖）**：
   ```bash
   esptool.py --chip esp32p4 -p COMx -b 460800 write_flash 0x0 P4CAN-Link.C6.zh-CN.FULLFLASH.v2.4.0.merged.bin
   ```
3. 首次启动后连接热点，在网页端选择车型 **Model Y Legacy** 并确认 CAN 接线与总线状态。

### 4.2 手机 App

- **Android**：安装 `Final-Build/P4CAN-Link.Android.v2.4.0.apk`（已签名）。首次安装需允许「安装未知来源应用」；打开后按引导授权蓝牙 → App 自动弹出扫描连接页 → 选择 `P4CAN Link` 连接。
- **iOS**：`Final-Build/P4CAN-Link.iOS.v2.4.0.unsigned.ipa` 未签名，需用 Sideloadly / AltStore / 爱思助手配合 Apple ID 签名后安装（免费 Apple ID 签名 7 天有效，到期需重签）。
- App 连接后无需 Wi-Fi；所有 `/api/*` 通过 PCAN GATT 蓝牙隧道转发到板子本机 Web 服务。

### 4.3 在线更新

- **界面包**：`p4-ui-update.json`（当前 v6，`minShell=6`）随仓库与 Release 发布；App「设备 → 界面包更新」可在线检查（公开仓库无需 Token）或导入本地 JSON；应用后自动刷新，无需重装 App。
- **固件**：App「设备 → 固件升级 → 在线检查新固件」会读取 `HalfBilt/P4CAN-Link` 最新 Release 中的 `.OTA.` 固件，下载校验后通过蓝牙 OTA 写入。
- **App 自更新**：App「设备 → App 更新」比较 Release 版本号；Android 下载 APK 并调起系统安装器，iOS 打开下载页。
- 重新生成界面包：`python tools/make_ui_update.py --version 5 --min-shell 4 --log "更新说明"`。

---

## 5. 目录结构

```text
P4CAN Link/
├── P4CAN-Link.ino              # 固件主程序（setup/loop、任务启动）
├── vehicle_profile.h             # 车型/拓扑/能力定义（Model Y Legacy = 3）
├── seat_control.h / _pure.h      # 主副驾座椅控制、记忆、腰托、按摩（上游修复版）
├── seat_lumbar_pure.h            # 腰托与 5 种按摩曲线
├── door_hazard.h                 # 开门自动双闪（0x3C2/0x3F5 闭环）
├── module_switch.h               # 车控总开关（维修模式）
├── vehicle_telemetry.h           # CAN 只读遥测 + 0-100 加速计时
├── board_diag.h                  # 芯片温控 + 启动黑匣子
├── p4_uplink.h / p4_dns_filter.h # Wi-Fi 中继稳定性增强 + DNS 过滤
├── p4_ble_bridge.h               # PCAN GATT 蓝牙桥（HTTP 隧道 + 蓝牙 OTA）
├── lighting/                     # 基线灯光模块（严格按 VictorHall6055）
├── automatic_shift/              # SmartShift 自动换挡
├── web_api.h / can_runtime.h     # Web API 与 CAN 运行时
├── zh-CN/                        # 中文网页源码/演示版
├── dashboard_source.html         # 英文网页源码
├── index_html.h                  # 内嵌 gzip 网页（tools/build_dashboard.py 生成）
├── Final-Build/                  # 编译产物：OTA、整包、APK、IPA、manifest.json
├── p4-ui-update.json             # App 界面热更新包（v4）
├── web/                          # 可直接在电脑浏览器打开的演示页
├── apps/
│   ├── app_ui.html               # 5-Tab 专用 App 界面（Android/iOS 共用）
│   ├── android/                  # Android 原生壳工程（Shell v4，含 ApkProvider）
│   └── ios/                      # iOS 原生壳工程（Shell v4，含 AppIcon）
├── docs/                         # BLE 协议、界面 JSON 格式说明
├── tools/                        # build_release.py / build_dashboard.py / make_ui_update.py
└── keystore/fusion.p12           # Android 发布签名（密码 p4canfusion，别名 fusion）
```

---

## 6. 构建

```bash
# 1) 构建中/英文 C6 固件（OTA + 整包），自动更新 Final-Build/manifest.json
python tools/build_release.py --cli ../tools/arduino-cli/arduino-cli.exe --hosted C6 --languages zh-CN en

# 2) 重新嵌入网页（build_release 会自动处理；单独构建时使用）
python tools/build_dashboard.py --language zh-CN
python tools/build_dashboard.py --language en

# 3) 重新生成 App 界面热更新包
python tools/make_ui_update.py --version 4 --min-shell 4 --log "更新说明"
```

- Android / iOS App 由 GitHub Actions 工作流 `.github/workflows/build-apps.yml` 在云端编译（`apps/**` 变更自动触发）：Android 产出签名 APK，iOS 产出未签名 ARM64 IPA。
- 本地测试 App 界面：直接用浏览器打开 `apps/app_ui.html?demo=1` 进入预览模式（模拟后端，所有控件仍可闭环演示）。

---

## 7. 主要 API 速查

| 模块 | 接口 |
| --- | --- |
| 车辆遥测 | `GET /api/vehicle/status`、`POST /api/vehicle/reference?kwh=`、`POST /api/vehicle/accel/reset` |
| 板卡健康 | `GET /api/board/status` |
| 座椅 | `GET /api/seat/stats`、`POST /api/seat/config`、`POST /api/seat/action` |
| 灯光 | `GET /api/lighting/stats`、`POST /api/lighting/update` |
| 开门双闪 | `GET /api/door-hazard/stats`、`POST /api/door-hazard/update` |
| 车控总开关 | `GET/POST /api/system/module-switch` |
| TLSSC 免重启 | `GET /api/tlssc-nr/status`、`POST /api/tlssc-nr/set` |
| Wi-Fi 中继 | `GET/POST /api/wifi/uplink`、`GET /api/wifi/uplink/scan`、`GET/POST /api/wifi/filter`、`GET/POST /api/wifi/radio`、`POST /api/wifi/apply` |
| 固件 / 系统 | `POST /update`（网页 OTA）、`GET /api/system/stats`、`POST /api/system/reboot`、`GET /api/ota/status` |
| 驾驶辅助 | `/api/smartshift/*`、`/api/nag/*`、`/api/blinkA/*`、`/api/preheat/*`、`/api/pedalmap/*`、`/api/features/*`、`/api/summon/*`、`/api/continuous-ap/*`、`/api/driver-monitoring/*`、`/api/isa-suppression/*` |
| 抓包 | `/api/capture/status|start|stop|clear|frames|export.csv` |

完整路由见 `web_api.h` 的 `server.on(...)` 注册区。

---

## 8. 致谢

```text
@06066060606060 — P4can-universal-unlock：P4-CAN 通用底层框架与 v3.29.3 基线。
@baicyber — P4can-No-Reboot：0x331 TLSSC 缓存回放免重启思路、唤醒诊断与蓝牙管理架构。
@kl79613 — P4Can-automatic-shifting：SmartShift 自动换挡核心引擎（MIT）。
@lipanlp — Tesla-P4CAN-Ultra：动力电池健康监控、芯片温控与板卡启动黑匣子参考（GPL-3.0）。
@lingxin7377 — P4CAN-ProMax：驻车空调干燥等功能思路参考。
@dalathegreat — Battery-Emulator：特斯拉 BMS CAN 帧解码参考。
flipper-tesla-fsd：0x331 TLSSC 恢复原理参考。
```

其他重要参考与上游：

- **VictorHall6055/P4can-universal-noreboot-plus**：本项目直接基线（固件功能、Web API、灯光设置、仪表盘与上游贡献者：一缕微光、LP_YL、XBmod、Frizull、3dfx、SupXL）。
- **Kaiser-DMr/p4can-firmware-ban-reboot-fix**：座椅控制修复版（主副驾/腰托/按摩/去模板化）、开门自动双闪、模块总开关、芯片温控与遥测字段参考（GPL-3.0）。
- **joshwardell/Model3CAN**（MIT）、**commaai/opendbc**：CAN 信号位定义核对。
- **Espressif esp_hosted / ESP-IDF**：ESP32-P4 + ESP32-C6 SDIO Wi-Fi 与网络自愈机制参考。

详细出处与许可证见 [THIRD_PARTY.md](THIRD_PARTY.md)。

---

## 9. 免责声明

1. 本项目与 Tesla, Inc. 无任何关联；Tesla、Model 3、Model Y、Autopilot、FSD 等为 Tesla, Inc. 的商标。
2. 修改或向车辆 CAN 总线注入报文可能影响车辆灯光、辅助驾驶提示、座椅与车身状态，甚至违反当地法律法规与保修条款。
3. 请在封闭场地或台架环境测试；涉及座椅动作、换挡、灯光、召唤与辅助驾驶的功能，必须确保周围安全并随时准备接管。
4. 部分功能（座椅、开门双闪、灯光、模块开关等）基于社区逆向与上游实现，未在所有年款/配置的 2022 Model Y 上逐一实车验证；首次使用请逐项确认。
5. 使用本固件即表示你已理解并自行承担全部风险。
