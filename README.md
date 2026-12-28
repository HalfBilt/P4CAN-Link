# P4CAN Link

面向 **2022 款 Model Y（Model Y Legacy，HW3，实体拨杆）** 的 ESP32-P4 + ESP32-C6 三路 CAN 扩展固件、网页后台与 Android / iOS 手机 App。

| 项目 | 说明 |
| --- | --- |
| 当前版本 | 固件 `v3.2.2-Link` / App `3.2.2`（Shell `23` / 内置界面 `30220`），更新记录见 [CHANGELOG.md](CHANGELOG.md) |
| 默认车型 | `Model Y Legacy`（Profile 3，三路 CAN：`BODY` / `CHASSIS` / `PARTY`，实体拨杆） |
| 硬件平台 | ESP32-P4 + ESP32-C6（ESP-Hosted over SDIO），32 MB Flash，PSRAM，v3.2 板卡 |
| 通信方式 | Wi-Fi 直连优先，离线自动切 BLE 蓝牙隧道；抓包与日志导出走原生后台直下 |
| 在线演示 | https://halfbilt.github.io/P4CAN-Link/demo/ （内置模拟数据，无需连接硬件） |
| 开源协议 | GPL-3.0-or-later，详见 [LICENSE](LICENSE) 与 [THIRD_PARTY.md](THIRD_PARTY.md) |

> **安全提示**：所有写入功能都会向车辆 CAN 总线发帧并影响实车状态，仅限封闭场地与台架测试。使用前请确认周边安全、遵守当地交通法规，并随时准备人工接管。使用本项目产生的风险由使用者自行承担。

## 界面预览

本地可直接用浏览器打开 `apps/app_ui.html?demo=1` 预览（运行 `python tools/build_demo.py` 可重建 `docs/demo/index.html`）。App 与网页后台均支持浅色 / 深色 / 跟随系统切换。

| 总览 | 车控 | 座椅 | 车况 |
| :---: | :---: | :---: | :---: |
| <img src="docs/img/app-home.jpg" width="210"> | <img src="docs/img/app-control.jpg" width="210"> | <img src="docs/img/app-seat.jpg" width="210"> | <img src="docs/img/app-car.jpg" width="210"> |
| **智驾** | **设备** | **网页 · 系统设置** | **网页 · 在线刷机** |
| <img src="docs/img/app-auto.jpg" width="210"> | <img src="docs/img/app-device.jpg" width="210"> | <img src="docs/img/web-settings.jpg" width="210"> | <img src="docs/img/web-ota.jpg" width="210"> |

## 车型兼容性

固件底层保留 P4-CAN Universal 五车型框架（`vehicle_profile.h`），需配合同款 ESP32-P4 + C6 板卡及对应车型的三路 CAN 线束使用：

| 车型 / 年款 | 固件 Profile | 总线拓扑 | 兼容情况 | 说明 |
| --- | --- | --- | :---: | --- |
| **Model Y Legacy（2021–2024初，HW3）** | `Model Y Legacy`（默认） | `BODY + CHASSIS + PARTY` | **原生支持** | 本仓库主力实测车型，首次上电默认自动匹配。 |
| **Model Y Legacy（2024.02+，HW4 / AI4）** | `Model Y Legacy`（默认） | `BODY + CHASSIS + PARTY` | **大部分支持** | 电池预热已适配 `0x347` / `0x3A1`。**不要开启 R79 HW3**；TSL9 如 `Body 0x39B` 不生效请切到 `Chassis 0x399` 或方向盘扭矩模式；`0x331` 免重启、`0x273`/`0x3B3` P 挡车身快捷控制与自动泊车辅助请先在 P 挡实测；部分 HW4 车 `0x315` 帧定义不同，后电机定子温度可能无有效值。 |
| **Model 3 Legacy（2019–2023，实体拨杆）** | `Model 3 Legacy` | `BODY + CHASSIS + PARTY` | **高度兼容** | 首次上电需在「切换车型配置」中改为 `Model 3 Legacy`。本分支屏蔽了副驾腰托（早期 20–21 款带副驾腰托的车型无此功能）。 |
| **Model 3 Highland / Model Y Juniper** | `Model 3 Highland` / `Model Y Juniper` | `BODY + CHASSIS + PARTY` | **基础兼容** | 需使用焕新版对应线束，**先切换车型配置再开写入功能**；自动锁定 `0x399` 路由并屏蔽 `0x39B` / R79 HW3。 |
| **Model Y L** | `Model Y L` | `VEHICLE + BODY + PARTY` | **有限兼容** | 固件自动禁用 `0x331` TLSSC、自动泊车辅助和 P 挡车身快捷控制。 |
| **Model S / Model X** | 无 | — | **不支持** | CAN 总线拓扑与协议不同。 |

**2022 款 Model Y 精简范围（`P4_MY22_LEAN`）**：为降低总线与内存开销，本分支关闭了国内老款 Model Y 不适用的模块（EU ISA 限速音抑制、FSD 可视化覆写、国家/地图区域覆写、S3XY 蓝牙按键、氛围灯、副驾腰托），对应界面已隐藏。

**2024 款 Model Y（HW4）装车建议**：首次通电先开启「维护总闸」（或保持所有写入开关关闭），在车况页确认车速、挡位、SOC、胎压正常刷新；再逐项原地测试后视镜折叠与电池预热，最后上路单测防打盹，不要一次全开。

## 功能清单

### 车控
- **灯光与车门**：远光爆闪（即时开关 + 拨杆连拉 2–5 次手势，半周期 40–300 ms 与自动停止时长可存 NVS）、后雾灯 20 闪、AP 强制远光、喇叭联动远光、动态刹车灯、后雾灯领航、倒车后雾灯、开门自动双闪（四门独立勾选，全车无人 + 关门 ≥1.2 s 兜底熄灭）、主驾车门键取消 NOA 变道。
- **P 挡快捷控制**：后视镜一键折叠 / 展开（`0x273 d[3] bits 0..1`）、前备箱开启（`0x273 d[0] bit5`）、手套箱开启（`0x3B3 d[0] bit0`）、后备箱开/关（`0x3B3 d[0] bit1`），全部基于 2022 款 Model Y 实车抓包双次闭环验证；严格仅 P 挡且车速 ≤0.5 km/h 生效，照抄原车稳态模板、4 帧 80 ms 短脉冲 + 1 帧释放，1.5 s 冷却。
- **座椅**：主/副驾占位与四轴实时坐标（`0x4E2` / `0x4E3`）、四轴长按微调（检测到原车按键即让行）、主驾四向腰托、有人位/无人位两档记忆、副驾自动便利进出。
- **动力与温控**：加速踏板映射（原厂/舒适/运动/性能）、AP 期间动能回收强度、主动电池预热（20–50 °C，自动识别 `0x082` / `0x347`）、冷却液回路状态图（默认收起）。
- **舒适与泊车辅助**：
  - **分座位安全带提醒抑制**：五座独立勾选，仅回显改写原车安全带帧，不改动占位位，与双闪脉冲冲突时让行。
  - **空调自动干燥**：累计制冷 ≥2 min 后，离车关门静置 30 s 自动吹干（每趟最多 1 次，间隔 ≥30 min，SOC <20% 跳过，时长 1–15 min、风量 1–7 档可设，支持 P 挡手动启停）。
  - **自动泊车免安全带**（仅标准 3/Y）：仅 `0x399` 泊车就绪/泊车中且 ≤15 km/h 时介入，退出后 3 轮原厂帧恢复。
  - **离车泊入（实验模式）**：仅存 RAM、重启必关、120 s 自动撤防，提供紧急中止（`0x293 ABORT=7`），完成后 3 轮原厂帧恢复以保证离车自动落锁与升窗。仅限空旷私有场地测试。

### 智驾
- **AP 防打盹**：`A 标准 / B 轻柔 / C 响应 / H 接管` 四种模式，支持方向盘扭矩或 TSL9 信号（22 款推荐 `Body 0x39B`），支持右滚轮辅助与零速暂停；自动变道期间及完成后 1.5 s 自动暂停扭矩注入（`skipLaneChange`）。
- **连续 AP**：变道后自动续接（老款走拨杆双击，焕新版走滚轮单击/双击）。
- **NOA 自动打灯**：触发延迟、稳定时间、取消暂停时长与发包模式可调。
- **SmartShift 自动换挡**：支持一键平顺预设，带刹车/安全带/车速/车门互锁。
- **TLSSC 与召唤**：
  - **TLSSC 免重启**：冷上电优先启动三路 CAN 与 `0x331` 最高优先级任务（<120 ms 抢占总线），90 s 阶梯护航 + 驻车未补丁期 20 Hz 护航；12V 常电休眠防拉起。
  - **TLSSC 红绿灯启停解锁**、**无限距离召唤**（`0x3DB` 去重与退避）。
- **进阶策略**：车内摄像头监测抑制（DMS `0x3FD`）、ALC / ULC 无确认变道、视觉限速解除（`0x3FD bit49`）、R79 欧规解锁（仅 HW3，含时序采集导出）。

### 车况（纯只读）
- **电池与热管理**：SOC、预估续航、30/60 分钟电池温度曲线、SoH 健康度（支持手动标定 BoL 容量）、满充/剩余能量、高压电压/电流/功率、电芯压差、额定能耗、可用能量 uSOE、热管理散热功率、冷却液流量与目标进水温度。
- **电机与定子加热**：前后电机定子温度（`0x376` / `0x315`）与定子加热功率（`0x2E5` / `0x266`），单电机后驱车型仅显示后电机数据。
- **胎压与充电**：四轮胎压/胎温（`0x219` MUX 实车解析，低于 2.50 bar 告警）、AC 充电功率与限流、0–100 km/h 加速计时、车机 CPU 与 AP 主板温度。

### 设备与诊断
- **连接与网络**：蓝牙雷达扫描与自动重连、Wi-Fi 自动探测与上游中继（AP + STA NAPT、DNS 过滤）、热点网段切换（`192.168.4.1` / `100.100.1.1`）、热点延迟启动（默认 15 s 给 `0x331` 让出窗口）、Wi-Fi 空闲自动休眠与 BLE 按需唤醒热点。
- **维护与诊断**：车控总开关（维修模式，仅 P 挡切换，切断全部车控发帧）、RTC 启动黑匣子（记录最近 10 次启动与复位原因，正常冷上电不擦写 NVS）、崩溃现场与日志一键原生导出。
- **独立 CAN 抓包**：只读监听三路 CAN，支持十六进制 ID 过滤、字节变化高亮与 CSV 导出（PSRAM 环形缓冲 16384 帧，三路全量抓包约 2 秒就会回绕，抓取特定操作时请务必先填 ID 过滤）。

## 通信与冷启动架构

```text
冷上电 (0 ms) ──► 加载 2 项核心 NVS ──► 3 路 CAN + 0x331 (prio 4) <120 ms 抢占总线
                                           │
                                           ├──► 前 30 s BLE 快广播 (40–60 ms) → 降频 (160–200 ms)
                                           └──► Wi-Fi 热点延迟启动 (默认 15 s) 或 BLE 发 wifi wake 唤醒

                   ┌── Wi-Fi 直连 (HTTP, 4 KB 分片节拍下发) ──► 板载 Web Server (:80)
手机 App ──────────┤
                   └── Wi-Fi 离线 / 超时自动回退 ────────────► BLE GATT 隧道 ──► 127.0.0.1:80
```

- **BLE 服务**：`5043414e-0001-…`（`CMD` 0002 / `RSP` 0003 / `OTA` 0004 / `INFO` 0005），连接间隔 20–50 ms 适配 C6 单射频共存，带 2.5 s 广播与幽灵连接自愈。
- **C6 共存保护**：2.4 GHz AP 发射功率上限 15 dBm，网页静态资源 4 KB 分片 + 2 ms 让出 + `ETag / 304`，避免 SDIO 争抢导致断连。

## 硬件与刷机

### 编译与硬件参数

| 项目 | 参数 |
| --- | --- |
| 开发板 | ESP32-P4 + ESP32-C6（32 MB Flash / PSRAM，v3.2） |
| Arduino-ESP32 | **必须固定 `3.3.12`**（`3.3.13` 的 TWAI 驱动有兼容问题，勿升级） |
| FQBN | `esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,PartitionScheme=app5M_fat24M_32MB,PSRAM=enabled,USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio` |
| 默认热点 | SSID `P4-CAN` / 密码 `12345678` / 地址 `http://192.168.4.1` |
| 默认引脚 | 见 `pin_config.h`，支持在网页后台「抓包与诊断 → CAN GPIO」在线修改 |

### 刷写固件
1. **首次 USB 线刷 / 救砖**（使用 `FULLFLASH.merged.bin`）：
   ```bash
   esptool.py --chip esp32p4 -p COMx -b 460800 write_flash 0x0 P4CAN-Link.C6.zh-CN.FULLFLASH.v3.2.2.merged.bin
   ```
2. **OTA 在线升级（保留 NVS 配置，仅使用 `.OTA.bin`）**：
   - **App**：`设备 → 固件升级（OTA）` → 在线检查或选择本地 `.OTA.bin`（Wi-Fi 直连几秒传完，离线自动回退蓝牙 OTA）。
   - **网页**：连上 `P4-CAN` 热点，访问 `http://192.168.4.1` → `设置 → 在线刷机` → 上传 `.OTA.bin`。
   - 上传到 100% 后板子会用约 15–20 秒从 PSRAM 写 Flash 并自动重启，期间不要断电。不要在 OTA 入口上传 `FULLFLASH.merged.bin`。

### 安装 App
安装包与固件发布在 [Releases](https://github.com/HalfBilt/P4CAN-Link/releases)：
- **Android**：直接安装 `.apk`，或在 `apps/android` 下运行 `.\gradlew.bat clean assembleRelease`。
- **iOS**：用 Xcode 打开 `apps/ios/P4CANFusion.xcodeproj` 选自己账号编译安装，或用 Sideloadly / AltStore 给 Release 里的未签名 `.ipa` 签名安装。
- **首次连接**：授予蓝牙和本地网络权限，打开 App 扫描连接 `P4CAN-Link`；随后可在「设备 → Wi-Fi 上游中继」里配置车载/手机热点，同网段会自动切 Wi-Fi 直连。

## 本地编译与界面热更新

### 编译固件与网页后台
```bash
# 重新打包中英文内嵌网页（生成 index_html.h）并校验语法
python tools/build_dashboard.py --language zh-CN
python tools/build_dashboard.py --language en
node tools/check_dashboard_ui.js

# 编译中英文 C6 固件（输出 OTA 包与 FULLFLASH 整包到 Final-Build/）
./Compile-P4-Variants.ps1
# 或直接运行 Python 脚本
python tools/build_release.py --cli <path-to-arduino-cli.exe> --hosted C6 --languages zh-CN en
```

### App 界面免重装热更新
只改前端界面且不涉及原生壳代码时，不需要重编 APK / IPA：
1. 编辑 `apps/app_ui.html`，并同步复制到 `apps/android/app/src/main/assets/index.html`、`apps/ios/P4CANFusion/Resources/index.html` 与 `docs/demo/app.html`。
2. 生成热更新包 `p4-ui-update.json`（`--version` 需大于当前手机界面版本号，`--min-shell 21`）：
   ```bash
   python tools/make_ui_update.py --version 30220 --min-shell 21 --log "更新说明"
   ```
3. 推送到仓库后 App 启动会自动拉取（Shell 23 支持 GitHub Raw → `fastly.jsdelivr.net` → Release 多源自动回退），也可在 App「设备 → App 与界面热更新 → 从本地文件导入」直接生效。

## 常用 Web API 与目录结构

App 与网页后台共用一套 REST 接口（完整定义见 `web_api.h`）：

| 模块 | 主要接口 |
| --- | --- |
| 综合状态与车型 | `GET /api/state`、`POST /api/cmd`、`GET /api/profile/status`、`POST /api/profile/select` |
| 灯光 / 座椅 / 舒适 / 泊车 / 车身 | `/api/lighting/*`、`/api/seat/*`、`/api/comfort/*`、`/api/autopark/*`、`/api/body/quick` |
| 智驾与辅助 | `/api/tlssc-nr/*`、`/api/smartshift/*`、`/api/nag/*`、`/api/continuous-ap/*`、`/api/blinkA/*`、`/api/preheat/*`、`/api/pedalmap/*`、`/api/summon*`、`/api/driver-monitoring/*`、`/api/r79/*` |
| 车况遥测 | `GET /api/vehicle/status`、`POST /api/vehicle/reference?kwh=`、`POST /api/vehicle/accel/reset` |
| 设备 / 抓包 / 网络 / OTA | `/api/board/status`、`/api/system/*`、`/api/ble-bridge/stats`、`/api/capture/*`、`/api/wifi/*`、`POST /update`、`GET /api/ota/status` |

```text
P4CAN-Fusion/
├── P4CAN-Link.ino                 # 主入口、CAN-First 冷启动调度与默认车型初始化
├── pin_config.h / vehicle_profile.h
├── can_runtime.h / can_core.h     # 三路 TWAI 驱动、观察器分发与总线保护
├── web_api.h                      # HTTP REST 接口
├── p4_ble_bridge.h                # BLE GATT 桥、广播/幽灵连接自愈与 BLE OTA
├── p4_uplink.h / p4_dns_filter.h / ultra_wifi_sleep.h
├── vehicle_logic.h / tlssc_norestart.h / summon_range_unlock.h
├── autopark_assist.h / body_quick_ctrl.h / door_hazard.h
├── lighting/ / comfort/ / automatic_shift/ / seat_control.h
├── vehicle_telemetry.h / board_diag.h / module_switch.h
├── dashboard_source.html / zh-CN/ / index_html.h
├── apps/                          # app_ui.html 主源、Android / iOS 原生壳（Shell 23）
├── ota/ / docs/ / tools/ / tests/
├── version.json / app-update.json / p4-ui-update.json
└── CHANGELOG.md / THIRD_PARTY.md / LICENSE
```

## 常见问题

1. **装了新版 App 但界面还是旧的**：之前手动导入过高版本号测试包时会覆盖内置界面，在 `设备 → App 与界面热更新` 点「恢复内置界面」即可。
2. **开关全部点不动，首页提示维修模式**：在 `设备 → 安全、诊断与维护` 中打开「车控总开关（维修模式）」（需挂 P 挡）。
3. **连上板子热点后手机没网**：去 `设备 → Wi-Fi 上游中继` 配置手机或车载热点开启 NAPT；如与上级网段冲突，在热点设置里一键切到 `100.100.1.1`。
4. **抓包导出的 CSV 只有 2 秒**：三路 CAN 未过滤时每秒约 8000 帧，16384 帧环形缓冲约 2 秒就会写满覆盖；单勾选 `BODY` 路可留约 7 秒。抓特定动作时建议单选对应总线、5 秒内完成操作并立刻点停止，或在抓包页填入单个目标十六进制 ID（例如 `273` 或 `3B3`）过滤。
5. **OTA 上传失败或选不到文件**：确认选的是 `.OTA.bin` 而不是 `.FULLFLASH.merged.bin`；Wi-Fi 异常时可先切回蓝牙或在设备页点「唤醒热点」。
6. **编译报 TWAI 错误**：检查 Arduino-ESP32 核心版本是否为 **`3.3.12`**，不要用 `3.3.13`。

## 致谢与免责声明

完整上游出处与协议说明见 [THIRD_PARTY.md](THIRD_PARTY.md)：
- **VictorHall6055 / P4can-universal-noreboot-plus**、**CARyanChan / P4can-universal-noreboot**、**06066060606060 / P4can-universal-unlock**：固件基线与通用框架
- **Xingheee**（`p4can-bluetooth-v4-hybrid` / `p4can-bluetooth-wifi-hybrid` / `p4can-companion-no-reboot`）：Wi-Fi + BLE 双通道与原生直下导出思路
- **baicyber**（`P4can-No-Reboot` / `P4can-Bluetooth`）：`0x331` 缓存回放、蓝牙桥与 JSON 界面热更新
- **Kaiser-DMr**（`p4can-companion` / `p4can-firmware-ban-reboot-fix`）：座椅控制、开门双闪与车控总开关
- **kl79613 / P4Can-automatic-shifting**（MIT）：SmartShift 自动换挡引擎
- **lipanlp / Tesla-P4CAN-Ultra**（GPL-3.0）：电池健康、芯片温控、RTC 黑匣子与稳定性补丁参考
- **dalathegreat / Battery-Emulator**、**joshwardell / Model3CAN**、**commaai / opendbc**：CAN 信号核对

本项目与 Tesla, Inc. 无关；Tesla、Model Y、Autopilot、FSD 为 Tesla, Inc. 注册商标。CAN 总线读写可能影响原厂质保或当地法规合规性，下载、编译、烧录或使用本项目即视为自行承担全部风险。
