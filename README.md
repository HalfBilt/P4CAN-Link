# P4CAN Link

面向 **2022 款 Model Y（Model Y Legacy，HW3，实体拨杆）** 的 ESP32-P4 + ESP32-C6 三路 CAN 扩展固件、板载网页后台与 Android / iOS 手机 App。底层保留 P4-CAN Universal 五车型框架，可适配其他 Model 3 / Model Y 版本。

| 项目 | 说明 |
| --- | --- |
| 当前版本 | 固件 `v3.3.0-Link` / App `3.3.0`（原生壳 Shell `23` / 内置界面 `30300`），更新记录见 [CHANGELOG.md](CHANGELOG.md) |
| 默认车型 | `Model Y Legacy`（Profile 3，三路 CAN：`BODY` / `CHASSIS` / `PARTY`，实体拨杆） |
| 硬件平台 | Waveshare ESP32-P4-WIFI6（ESP32-P4 + ESP32-C6，ESP-Hosted over SDIO，32 MB Flash，PSRAM，v3.2） |
| 通信方式 | Wi-Fi 直连优先，离线自动切 BLE 蓝牙隧道；抓包与日志导出走原生后台二进制高速流式直下 |
| 在线演示 | https://halfbilt.github.io/P4CAN-Link/demo/ （内置模拟数据，无需连接硬件） |
| 开源协议 | GPL-3.0-or-later，详见 [LICENSE](LICENSE) 与 [THIRD_PARTY.md](THIRD_PARTY.md) |

> **安全提示**：所有写入功能都会向车辆 CAN 总线发帧并影响实车状态，仅限封闭场地与台架测试。使用前请确认周边安全、遵守当地交通法规，并随时准备人工接管。下载、编译、烧录或使用本项目产生的风险由使用者自行承担。

## 界面预览

本地可直接用浏览器打开 `apps/app_ui.html?demo=1`（App 端）或 `docs/demo/web.html`（Web 端）预览，运行 `python tools/build_demo.py` 可重建演示页。App 与网页后台均支持浅色 / 深色 / 跟随系统切换。

| 总览 | 车控 | 座椅 | 车况 |
| :---: | :---: | :---: | :---: |
| <img src="docs/img/app-home.jpg" width="210"> | <img src="docs/img/app-control.jpg" width="210"> | <img src="docs/img/app-seat.jpg" width="210"> | <img src="docs/img/app-car.jpg" width="210"> |
| **智驾** | **设备** | **网页 · 系统设置** | **网页 · 在线刷机** |
| <img src="docs/img/app-auto.jpg" width="210"> | <img src="docs/img/app-device.jpg" width="210"> | <img src="docs/img/web-settings.jpg" width="210"> | <img src="docs/img/web-ota.jpg" width="210"> |

## 车型兼容性

固件底层保留 `vehicle_profile.h` 五车型框架，需配合同款 ESP32-P4 + C6 板卡及对应车型的三路 CAN 线束使用：

| 车型 / 年款 | 固件 Profile | 总线拓扑 | 兼容情况 | 实测说明与注意事项 |
| --- | --- | --- | :---: | --- |
| **Model Y Legacy（2021–2024 初，HW3）** | `Model Y Legacy`（默认） | `BODY + CHASSIS + PARTY` | **原生支持** | 本仓库主力实测车型，首次上电默认自动匹配，全部功能均已完成实车闭环验证。 |
| **Model Y Legacy（2024.02+，HW4 / AI4）** | `Model Y Legacy`（默认） | `BODY + CHASSIS + PARTY` | **大部分支持** | 电池预热已适配 `0x347` / `0x3A1`。**不要开启 R79 HW3**；TSL9 如 `Body 0x39B` 不生效请改用 `Chassis 0x399` 或方向盘扭矩模式；`0x331` 免重启、`0x273`/`0x3B3` P 挡车身快捷控制与自动泊车辅助请先原地 P 挡验证；部分 HW4 车辆 `0x315` 定义不同，后电机定子温度可能无有效值。 |
| **Model 3 Legacy（2019–2023，实体拨杆）** | `Model 3 Legacy` | `BODY + CHASSIS + PARTY` | **高度兼容** | 首次上电需在「切换车型配置」中改为 `Model 3 Legacy`。本分支屏蔽了副驾腰托（早期 20–21 款带副驾腰托车型无此项）。 |
| **Model 3 Highland / Model Y Juniper** | `Model 3 Highland` / `Model Y Juniper` | `BODY + CHASSIS + PARTY` | **基础兼容** | 需使用焕新版对应线束，**先切换车型配置再开启写入功能**；固件自动锁定 `0x399` 路由并屏蔽 `0x39B` / R79 HW3。 |
| **Model Y L** | `Model Y L` | `VEHICLE + BODY + PARTY` | **有限兼容** | 固件自动禁用 `0x331` TLSSC、自动泊车辅助与 P 挡车身快捷控制。 |
| **Model S / Model X** | 无 | — | **不支持** | CAN 总线拓扑与协议栈不同。 |

- **2022 款 Model Y 精简范围（`P4_MY22_LEAN`）**：为降低总线与内存开销，本分支关闭了国内老款 Model Y 不适用的模块（EU ISA 限速音抑制、FSD 可视化覆写、国家/地图区域覆写、S3XY 蓝牙按键、氛围灯、副驾腰托），对应界面项已隐藏。
- **2024 款 Model Y（HW4）首次装车建议**：通电后先开启「车控总开关（维修模式）」或保持所有写入开关关闭，先在车况页确认挡位、车速、SOC、胎压、高压/低压电压正常刷新；再逐项原地 P 挡测试后视镜折叠与电池预热，最后上路单独测试防打盹，不要一次全开。

## 功能详解

### 1. 车控（写入控制）

- **灯光与车门**：
  - 远光爆闪：支持即时开关与左拨杆连拉 2–5 次手势触发，半周期（40–300 ms）与自动停止时长写入 NVS。
  - 常规灯光联动：后雾灯 20 闪、AP 强制远光、喇叭联动远光、动态刹车灯、后雾灯领航模式、倒车后雾灯补光。
  - 车门联动：开门自动双闪（四门独立勾选，全车无人且关门 ≥1.2 s 兜底熄灭）、主驾车门键取消 NOA 变道。
- **P 挡车身快捷控制**（`body_quick_ctrl.h`，App 与 Web 首页均已内置）：
  - 支持 5 个动作：后视镜折叠（`mirror_fold`）、后视镜展开（`mirror_unfold`）、打开前备箱（`frunk_open`，`0x273 d[0] bit5`）、打开手套箱（`glovebox_open`，`0x3B3 d[0] bit0`）、后备箱开/关（`trunk_toggle`，`0x3B3 d[0] bit1`）。
  - 全部经 2022 款 Model Y 实车抓包双次闭环验证；严格要求 **P 挡且车速 ≤0.5 km/h**，照抄原车稳态模板、发送 4 帧 80 ms 短脉冲 + 1 帧释放帧，并带 1.5 s 冷却防误触。
- **座椅控制**（`seat_control.h`）：
  - 主/副驾占位与四轴实时坐标读取（`0x4E2` / `0x4E3`）。
  - 四轴长按微调（检测到原车物理按键立即让行）、主驾四向腰托、有人位 / 无人位两档位置记忆、副驾自动便利进出。
- **动力与温控**：
  - 加速踏板映射（原厂 / 舒适 / 运动 / 性能）、AP 期间动能回收强度选择。
  - 主动电池预热（目标 20–50 °C，自动识别 `0x082` / `0x347` 帧），附冷却液回路状态图。
- **舒适与泊车辅助**：
  - **分座位安全带提醒抑制**：五座独立勾选，仅回显改写原车安全带状态位，不修改占位信号，与双闪脉冲冲突时主动让行。
  - **空调自动干燥**：累计制冷 ≥2 min 后，离车关门静置 30 s 自动吹干蒸发箱（每趟最多 1 次，间隔 ≥30 min，SOC <20% 自动跳过，吹风时长 1–15 min、风量 1–7 档可调，支持 P 挡手动启停）。
  - **自动泊车免安全带**（仅标准 3/Y）：仅在 `0x399` 泊车就绪/泊车中且车速 ≤15 km/h 时介入，退出后连发 3 轮原厂帧恢复。
  - **离车泊入（实验模式）**：仅驻留 RAM、重启自动关闭、120 s 自动撤防，提供紧急中止（`0x293 ABORT=7`），完成后 3 轮原厂帧恢复以保障离车自动落锁与升窗。仅限空旷私有场地测试。

### 2. 智驾辅助

- **AP 防打盹（NAG 抑制）**：支持 `A 标准 / B 轻柔 / C 响应 / H 接管` 四种模式，可选方向盘扭矩或 TSL9 信号（22 款推荐 `Body 0x39B`），支持右滚轮辅助与零速暂停；自动变道期间及完成后 1.5 s 自动暂停扭矩注入（`skipLaneChange`）。
- **智驾与注入状态显示**：实时展示当前路段、变道状态（`0x238` / `0x399`）与方向盘扭矩（`0x370`），驻车或待命时按车况显示清晰状态，不再停留在「等待」。
- **连续 AP**：变道完成后自动续接 AP（老款走拨杆双击，焕新版走滚轮单击/双击）。
- **NOA 自动打灯**：触发延迟、稳定时间、取消暂停时长与发包模式均可独立调整。
- **SmartShift 自动换挡**：内置一键平顺预设，带刹车 / 安全带 / 车速 / 车门多条件安全互锁。
- **TLSSC 与召唤**：
  - **TLSSC 免重启**：冷上电优先启动三路 CAN 与最高优先级 `0x331` 注入任务（<120 ms 抢占总线），90 s 阶梯护航 + 驻车未补丁期 20 Hz 护航；12V 常电休眠期间防意外拉起。
  - **TLSSC 红绿灯启停解锁**、**无限距离召唤**（`0x3DB` 去重与退避）。
- **进阶策略**：车内摄像头监测抑制（DMS `0x3FD`）、ALC / ULC 无确认变道、视觉限速解除（`0x3FD bit49`）、R79 欧规解锁（仅 HW3，内置时序采集与导出）。

### 3. 车况遥测（纯只读）

所有车况信号均记录最近一次收到时间戳，JSON 同步输出 `*Seen` 标志位；未收到或超期时界面显示 `--`，绝不用 `0` 冒充真实数据。

- **电池健康与生涯充放电**：
  - `0x292` / `0x33A`：表显 SOC、预估续航、额定能耗（Wh/km）、理想续航、可用能量 uSOE。
  - `0x352`：满充能量、剩余能量、距充满还需能量、电池健康度 SoH（支持手动标定 BoL 参考容量，存入 NVS）。
  - `0x132`：高压母线电压、电流与实时充/放电功率（kW）。
  - `0x332`：电池最高/最低/平均温度、30 / 60 分钟温度曲线，以及电芯最高/最低电压与压差（mV）。
  - `0x3D2`（`BMS_kwhCounters`）：**生涯累计充电 kWh、生涯累计放电 kWh**，前端自动计算**估算等效满放循环次数**与**充/放比**。
- **12V / 16V 低压小电瓶与 DCDC 监控**：
  - `0x2B4`（`PCS_dcdcStatus`）：**低压母线电压（V）、DCDC 输出电流（A）与输出功率（W）**，自动识别 **16V 锂电**与 **12V 铅酸**系统（`8.00–18.00 V` 有效区间），低于阈值（16V `<13.8 V` / 12V `<12.2 V`）提示电压偏低。
  - App 车况「日常概览」「深度遥测」与 Web 端车况卡片均已同步展示。
- **热管理与电机定子**：
  - `0x312`：热管理散热功率、冷却液流量、进液目标温度（制冷 / 制热 / 被动）。
  - `0x376` / `0x315` 前后电机定子温度、`0x2E5` / `0x266` 定子加热功率（单电机后驱车型仅显示后电机数据）。
- **胎压、充电、性能与域控温度**：
  - `0x219` MUX 四轮胎压与胎温（60 分钟保持窗口，胎压 `<2.50 bar` 标红告警，胎温仅在收到真实传感帧时更新）。
  - `0x204` / `0x333` 充电状态、当前/最大 AC 充电功率、限流与终止 SOC；`0x257` 0–60 / 0–100 km/h 加速计时；`0x353` MCU 芯片温度与 `0x3FC` AP 主板温度；`0x102` / `0x103` / `0x2E1` / `0x3F5` 车门、前后备箱与外部灯光状态。

### 4. 设备、独立抓包、OTA 与 Web 后台

- **双通道连接与网络**：蓝牙雷达扫描与自动重连、Wi-Fi 自动探测、上游中继（AP + STA NAPT、DNS 过滤）、热点网段切换（`192.168.4.1` / `100.100.1.1`）、冷启动热点延迟启动（默认 15 s 给 `0x331` 让出窗口）、Wi-Fi 空闲自动休眠与 BLE 按需唤醒热点。
- **独立 CAN 抓包**（`feifan_capture.h`）：
  - 只读监听三路 CAN，支持总线勾选、逗号分隔最多 16 个十六进制 ID 白名单、「仅变化帧」去重（dedup）、实时字节变化高亮与导出冻结锁。
  - **最高 16 MB PSRAM 环形缓冲（`1,048,576` 帧）**，按剩余 PSRAM 自动分档并预留 6 MB 给系统与研究抓包（`16M → 12M → 8M → 4M → 2M → 1M → 512K → 256K → 内部 RAM 2048`）：三路满载约可留存 **3.5 分钟**，单路或 ID 过滤更久；开启去重可再延长 10–30 倍有效录制时长。
  - **零膨胀二进制导出**（`/api/capture/export.bin`，16 B/帧，体积较 CSV 缩小约 70%）：导出时自动暂停录制并冻结缓冲、零自旋锁，App 与 Web 端本地流式转标准 CSV；旧固件自动回退单次流式 `/api/capture/export.csv?pause=1`。
- **OTA 稳定性保护**：
  - Wi-Fi HTTP OTA 期间自动暂停 BLE 广播，避免 ESP32-C6 单射频同时收发 Wi-Fi 大包与 BLE 广播导致链路卡死；传输中止或完成后自动恢复。
  - PSRAM 写入 Flash 阶段每 16 KB 留出 6 ms SDIO 呼吸窗口，叠加 65 s 无活动看门狗自恢复机制，防止异常断链后板子永久锁死在 OTA 状态。
- **维护与诊断**：车控总开关（维修模式，仅 P 挡可关闭，切断全部车控 CAN 发送且不影响只读遥测与网络）、RTC 启动黑匣子（记录最近 10 次启动与复位原因，正常冷上电不擦写 NVS）、崩溃现场与运行日志一键原生导出。
- **Web 端仪表盘**：采用与 App 一致的 `P4CAN Link` 卡片风格，顶部栏集成浅色/深色一键切换，首页内置 P 挡车身快捷控制，车况区同步展示生涯充放电与 12V/16V 低压监控，并保留完整的在线 OTA 刷机与 CAN GPIO 配置入口。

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
- **C6 共存保护**：2.4 GHz AP 发射功率上限 15 dBm，网页静态资源 4 KB 分片 + 2 ms 让出 + `ETag / 304`，降低 SDIO 争抢断连概率。

## 硬件参数与默认引脚

### 开发板与编译环境

| 项目 | 参数 |
| --- | --- |
| 开发板 | Waveshare ESP32-P4-WIFI6（ESP32-P4 + ESP32-C6，32 MB Flash / PSRAM，v3.2） |
| Arduino-ESP32 | **必须固定 `3.3.12`**（`3.3.13` 的 TWAI 驱动存在兼容问题，请勿升级） |
| FQBN | `esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,PartitionScheme=app5M_fat24M_32MB,PSRAM=enabled,USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio` |
| 默认热点 | SSID `P4-CAN` / 密码 `12345678` / 网页后台 `http://192.168.4.1` |

### 默认 GPIO 引脚映射（`pin_config.h`）

支持在网页后台「抓包与诊断 → CAN GPIO」中在线修改并持久化到 NVS：

| 通道 / 外设 | TX / 信号引脚 | RX / 其余引脚 | 说明 |
| --- | --- | --- | --- |
| **CAN 1（BODY）** | `GPIO 20` | `GPIO 21` | 车身总线（500 kbit/s） |
| **CAN 2（CHASSIS）** | `GPIO 50` | `GPIO 49` | 底盘总线（500 kbit/s） |
| **CAN 3（PARTY）** | `GPIO 26` | `GPIO 27` | PARTY 总线（500 kbit/s） |
| **ESP-Hosted SDIO（C6）** | `CLK 18` / `CMD 19` | `D0–D3: 14, 15, 16, 17` / `RST 54` / `BOOT 6` | P4 ↔ C6 无线协处理器接口 |

## 刷机与安装

### 1. 刷写固件

- **首次 USB 线刷 / 救砖**（使用 `FULLFLASH.merged.bin`，含引导分区与分区表）：
  ```bash
  esptool.py --chip esp32p4 -p COMx -b 460800 write_flash 0x0 P4CAN-Link.C6.zh-CN.FULLFLASH.v3.3.0.merged.bin
  ```
- **OTA 在线升级**（保留全部 NVS 配置，**仅使用 `.OTA.bin`**）：
  - **App**：`设备 → 固件升级（OTA）` → 在线检查或选择本地 `.OTA.bin`（Wi-Fi 直连几秒传完，离线自动回退蓝牙 OTA）。
  - **网页**：连上 `P4-CAN` 热点，打开 `http://192.168.4.1` → `设置 → 在线刷机` → 上传 `.OTA.bin`。
  - 上传到 100% 后板子需约 **15–25 秒**从 PSRAM 写入 Flash 并自动重启，期间请勿断电。切勿在 OTA 入口上传 `FULLFLASH.merged.bin`。

### 2. 安装 App 与首次连接

固件与安装包发布在 [Releases](https://github.com/HalfBilt/P4CAN-Link/releases)：
- **Android**：直接安装 `.apk`，或在 `apps/android` 目录运行 `.\gradlew.bat clean assembleRelease` 本地打包。
- **iOS**：用 Xcode 打开 `apps/ios/P4CANFusion.xcodeproj` 选个人账号编译安装，或使用 Sideloadly / AltStore 给 Release 中的未签名 `.ipa` 签名安装。
- **首次连接**：授予蓝牙与本地网络权限，打开 App 扫描并连接 `P4CAN-Link`；随后可在「设备 → Wi-Fi 上游中继」配置手机或车载热点，同网段下自动切至 Wi-Fi 直连。

## 本地编译与界面热更新

### 编译网页后台与固件

```bash
# 1. 修改 zh-CN/dashboard_source.zh-CN.html 或 dashboard_source.html 后，必须重新生成 index_html.h
python tools/build_dashboard.py --language zh-CN
python tools/build_dashboard.py --language en
node tools/check_dashboard_ui.js

# 2. 编译中英文 C6 固件（生成 .OTA.bin 与 .FULLFLASH.merged.bin 到 Final-Build/）
./Compile-P4-Variants.ps1
# 或直接调用 Python 构建脚本
python tools/build_release.py --cli <path-to-arduino-cli.exe> --hosted C6 --languages zh-CN en
```

### App 界面免重装热更新

仅修改前端界面且不涉及 Android/iOS 原生壳代码时，无需重新编译 APK / IPA：
1. 编辑 `apps/app_ui.html`，并同步复制到 `apps/android/app/src/main/assets/index.html`、`apps/ios/P4CANFusion/Resources/index.html` 与 `docs/demo/app.html`。
2. 生成热更新清单 `p4-ui-update.json`（`--version` 需大于当前手机内置版本号，`--min-shell 21`）：
   ```bash
   python tools/make_ui_update.py --version 30300 --min-shell 21 --log "更新说明"
   ```
3. 推送到仓库后 App 启动会自动拉取（Shell 23 支持 GitHub Raw → `fastly.jsdelivr.net` → Release 多源自动回退），也可在 App「设备 → App 与界面热更新 → 从本地文件导入」直接生效。

## Web API 速查与目录结构

App 与网页后台共用同一套 HTTP REST 接口（完整路由见 `web_api.h`）：

| 模块 | 主要接口 |
| --- | --- |
| 综合状态与车型 | `GET /api/state`、`POST /api/cmd`、`GET /api/profile/status`、`POST /api/profile/select` |
| P 挡车身快捷控制 | `POST /api/body/quick?action=mirror_fold\|mirror_unfold\|glovebox_open\|frunk_open\|trunk_toggle` |
| 灯光 / 座椅 / 舒适 / 泊车 | `/api/lighting/*`、`/api/seat/*`、`/api/comfort/*`、`/api/autopark/*`、`/api/door-hazard/*` |
| 智驾与辅助 | `/api/tlssc-nr/*`、`/api/smartshift/*`、`/api/nag/*`、`/api/continuous-ap/*`、`/api/blinkA/*`、`/api/preheat/*`、`/api/pedalmap/*`、`/api/summon*`、`/api/driver-monitoring/*`、`/api/r79/*` |
| 车况遥测 | `GET /api/vehicle/status`（含 `0x3D2` 生涯 kWh 与 `0x2B4` 低压/DCDC）、`POST /api/vehicle/reference?kwh=`、`POST /api/vehicle/accel/reset` |
| 设备 / 抓包 / 网络 / OTA | `/api/board/status`、`/api/system/*`、`/api/ble-bridge/stats`、`/api/capture/*`（含 `/api/capture/export.bin` 与 `/api/capture/export.csv`）、`/api/wifi/*`、`POST /update`、`GET /api/ota/status` |

```text
P4CAN-Fusion/
├── P4CAN-Link.ino                 # 主入口、CAN-First 冷启动调度、OTA 看门狗与默认车型初始化
├── pin_config.h / vehicle_profile.h
├── can_runtime.h / can_core.h     # 三路 TWAI 驱动、观察器分发与总线保护
├── web_api.h                      # HTTP REST 接口与 Wi-Fi OTA 处理
├── p4_ble_bridge.h                # BLE GATT 桥、OTA 期间广播协调、幽灵连接自愈与 BLE OTA
├── p4_uplink.h / p4_dns_filter.h / ultra_wifi_sleep.h
├── vehicle_logic.h / tlssc_norestart.h / summon_range_unlock.h
├── autopark_assist.h / body_quick_ctrl.h / door_hazard.h / feifan_capture.h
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
4. **抓包导出耗时久或只想抓特定动作**：当前 PSRAM 环形缓冲最高 `1,048,576` 帧（16 MB，按剩余 PSRAM 自动降档），导出走 `/api/capture/export.bin` 二进制高速流式直下并在手机本地转 CSV。导出十万级数据帧请优先连接 Wi-Fi 热点（蓝牙隧道较慢）；若只需定位特定开关/传感器，建议只勾选对应总线、填入逗号分隔十六进制 ID 白名单（例如 `102,399,331`）并勾选「仅变化帧」去重。
5. **OTA 传到 100% 停住或偶发失败**：确认上传的是 `.OTA.bin` 而非 `.FULLFLASH.merged.bin`；传完 100% 后需等待 15–25 秒让板子完成 PSRAM→Flash 写入并自动重启，期间勿断电。Wi-Fi 异常时可先切回蓝牙或在设备页点「唤醒热点」。
6. **改了网页源码但刷进板子还是旧界面**：烧录前需先运行 `python tools/build_dashboard.py --language zh-CN` 重新生成 `index_html.h`，再编译固件。
7. **编译报 TWAI 错误**：检查 Arduino-ESP32 核心版本是否为 **`3.3.12`**，不要使用 `3.3.13`。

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
