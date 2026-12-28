# P4CAN Link

基于 **ESP32-P4 + ESP32-C6** 的特斯拉三路 CAN 总线扩展固件、板载网页后台与 Android / iOS 手机端控制程序。底层采用 `vehicle_profile.h` 多车型配置架构，支持在运行时切换 **Model 3 / Model Y 全系多代车型（Legacy / Highland / Juniper / Model Y L，兼容 HW3 与 HW4）** 及其对应的三路 CAN 总线拓扑。

| 项目 | 说明 |
| --- | --- |
| 当前版本 | 固件 `v3.3.6-Link` / App `3.3.6`（原生壳 Shell `24` / Apple HIG 界面重构），变更记录见 [CHANGELOG.md](CHANGELOG.md) |
| 支持车型 | Model 3 Legacy、Model 3 Highland、Model Y Legacy（HW3 / HW4）、Model Y Juniper、Model Y L（详见下方兼容表） |
| 硬件平台 | Waveshare ESP32-P4-WIFI6（ESP32-P4 + ESP32-C6，ESP-Hosted over SDIO，32 MB Flash，32 MB PSRAM，v3.2） |
| 通信方式 | Wi-Fi 直连 / STA 上游中继优先，离线自动切 BLE GATT 隧道；抓包支持 16 MB PSRAM 与 `.p4cb` 二进制流式导出 |
| 在线演示 | https://halfbilt.github.io/P4CAN-Link/demo/ （内置模拟数据，无需连接硬件） |
| 开源协议 | GPL-3.0-or-later，详见 [LICENSE](LICENSE) 与 [THIRD_PARTY.md](THIRD_PARTY.md) |

> **安全与免责声明**：本项目的写入类功能会直接向车辆 CAN 总线发送控制帧并改变实车状态，仅限封闭场地与台架测试。使用前请确认周边安全、遵守当地交通法规，并随时准备人工接管。CAN 总线读写可能影响原厂质保或合规性，下载、编译、烧录或使用本项目产生的全部风险由使用者自行承担。

---

## 目录

- [界面预览](#界面预览)
- [车型与总线拓扑兼容说明](#车型与总线拓扑兼容说明)
- [核心功能与技术细节](#核心功能与技术细节)
  - [1. 车身、灯光、座椅与温控](#1-车身灯光座椅与温控)
  - [2. 智驾辅助与 TLSSC 免重启](#2-智驾辅助与-tlssc-免重启)
  - [3. 自动泊车免安全带与离车泊入](#3-自动泊车免安全带与离车泊入)
  - [4. 全量车况遥测（只读）](#4-全量车况遥测只读)
  - [5. 独立三路 CAN 抓包与高速导出](#5-独立三路-can-抓包与高速导出)
  - [6. 网络、蓝牙桥接、OTA 与诊断保护](#6-网络蓝牙桥接ota-与诊断保护)
- [冷启动与双通道通信架构](#冷启动与双通道通信架构)
- [硬件规格与引脚映射](#硬件规格与引脚映射)
- [刷机与 App 安装](#刷机与-app-安装)
- [本地编译与界面热更新](#本地编译与界面热更新)
- [HTTP API 路由与目录结构](#http-api-路由与目录结构)
- [常见问题与排障](#常见问题与排障)
- [致谢](#致谢)

---

## 界面预览

本地可直接用浏览器打开 `apps/app_ui.html?demo=1`（App 端）或 `docs/demo/web.html`（网页后台）预览，执行 `python tools/build_demo.py` 可同步重建演示页。App 与网页端均支持浅色 / 深色 / 跟随系统切换。

| 总览 | 车控 | 座椅 | 车况 |
| :---: | :---: | :---: | :---: |
| <img src="docs/img/app-home.jpg" width="210"> | <img src="docs/img/app-control.jpg" width="210"> | <img src="docs/img/app-seat.jpg" width="210"> | <img src="docs/img/app-car.jpg" width="210"> |
| **智驾** | **设备** | **网页 · 系统设置** | **网页 · 在线刷机** |
| <img src="docs/img/app-auto.jpg" width="210"> | <img src="docs/img/app-device.jpg" width="210"> | <img src="docs/img/web-settings.jpg" width="210"> | <img src="docs/img/web-ota.jpg" width="210"> |

---

## 车型与总线拓扑兼容说明

固件内置五套可切换车型 Profile（`vehicle_profile.h`），并支持在 **App「首页车型标题 / 设备 → 车型与线束架构」** 一键切换车型及在 **「设备 → 三路总线、硬件自检与 GPIO 引脚」** 中实时查看三路总线通信、执行 80 µs 收发器硬件自检与在线修改三路 CAN GPIO 映射（`pin_config.h`，行车挡锁止保护）。使用前只需配齐对应车型的三路 CAN 转接线束并匹配车型配置即可：

| 车型与年款 | 固件 Profile | 总线拓扑 | 适配说明与注意事项 |
| --- | --- | --- | --- |
| **Model 3 Legacy**（2019–2023，实体拨杆） | `Model 3 Legacy` | `BODY + CHASSIS + PARTY` | 首次上电请先切换至本 Profile；支持实体拨杆续接 AP、全套车控、智驾辅助与遥测。 |
| **Model Y Legacy（HW3）**（2021–2024 初，实体拨杆） | `Model Y Legacy` | `BODY + CHASSIS + PARTY` | 全功能支持，固件默认初始 Profile。 |
| **Model Y Legacy（HW4 / AI4）**（2024.02+） | `Model Y Legacy` | `BODY + CHASSIS + PARTY` | 电池预热已兼容 `0x347` / `0x3A1`。**不要开启 R79 HW3**；TSL9 若 `Body 0x39B` 无效请切至 `Chassis 0x399` 或方向盘扭矩模式；部分 HW4 车辆 `0x315` 定义不同，后电机定子温度可能显示 `--`。 |
| **Model 3 Highland / Model Y Juniper**（焕新版，无拨杆/单拨杆） | `Model 3 Highland` / `Model Y Juniper` | `BODY + CHASSIS + PARTY` | 需使用焕新版对应线束并先切换 Profile；连续 AP 自动走滚轮单击/双击，固件自动锁定 `0x399` 路由并禁用 `0x39B` 与 R79 HW3。 |
| **Model Y L** | `Model Y L` | `VEHICLE + BODY + PARTY` | 拓扑差异导致底盘独立通道不可用，固件自动禁用 `0x331` TLSSC、自动泊车辅助、无限距离召唤与 P 挡车身快捷控制，保留遥测与通用车控。 |
| **Model S / Model X** | 不支持 | — | 整车总线架构与协议栈不兼容。 |

**首次装车建议流程（全车型通用）**：
1. 首次通电先开启「车控总开关（维修模式）」或保持所有写入开关为关闭状态。
2. 切至对应车型 Profile 后，进入车况页核对挡位、车速、SOC、胎压、高压电压、12V/16V 低压电压是否正常刷新。
3. 在原地 **P 挡** 逐项验证后视镜折叠、手套箱/前后备箱、电池预热等静态功能，最后再到封闭路段单独测试防打盹、变道与泊车辅助，避免一次性开启全部写入开关。

---

## 核心功能与技术细节

### 1. 车身、灯光、座椅与温控

- **灯光与车门联动**（`lighting/`、`door_hazard.h`）：
  - 远光爆闪：支持即时开关与左拨杆连拉 2–5 次手势触发，半周期（40–300 ms）与自动停止时长存入 NVS。
  - 灯光扩展：后雾灯 20 闪、AP 强制远光、喇叭联动远光、动态刹车灯、后雾灯领航模式、倒车后雾灯补光。
  - 车门联动：开门自动双闪（四门独立勾选，全车无人且关门 ≥1.2 s 自动兜底熄灭）、主驾车门按键取消 NOA 变道。
- **P 挡车身快捷控制**（`body_quick_ctrl.h`）：
  - 5 项动作：后视镜折叠（`mirror_fold`）、后视镜展开（`mirror_unfold`）、打开前备箱（`0x273 d[0] bit5`）、打开手套箱（`0x3B3 d[0] bit0`）、后备箱开/关（`0x3B3 d[0] bit1`）。
  - 强制 **P 挡且车速 ≤0.5 km/h** 互锁；复制原车稳态模板发送 4 帧 80 ms 短脉冲 + 1 帧释放帧，附 1.5 s 冷却防误触。
- **座椅控制**（`seat_control.h`）：
  - 实时读取主/副驾占位与四轴坐标（`0x4E2` / `0x4E3`）。
  - 支持四轴长按微调（检测到原车物理按键立即让行）、主驾四向腰托、有人位/无人位两档记忆、副驾自动便利进出。
- **动力与热管理**：
  - 加速踏板映射（原厂 / 舒适 / 运动 / 性能）、AP 期间动能回收强度调节。
  - 主动电池预热（目标 20–50 °C，自动识别 `0x082` / `0x347` 帧），附冷却液回路实时状态图。
- **舒适性辅助**（`comfort/`）：
  - **分座位安全带提醒抑制**：五座独立勾选，仅按需回显改写原车安全带状态位，不篡改占位信号，与双闪脉冲冲突时主动让行。
  - **空调自动干燥**：单程累计制冷 ≥2 min 后，离车关门静置 30 s 自动吹干蒸发箱（每趟最多 1 次，间隔 ≥30 min，SOC <20% 自动跳过，吹风时长 1–15 min、风量 1–7 档可调，支持 P 挡手动启停）。

### 2. 智驾辅助与 0x331 防重启（四大独立分区）

App「智驾」页按协议与功能职责拆分为 **日常智驾 / 防重启 / 红绿灯与召唤 / 进阶域控** 四个独立分区，彻底消除选项混杂：

- **日常智驾**：
  - **AP 防打盹（NAG 抑制）**：支持 `A 标准 / B 轻柔 / C 响应 / H 接管` 四档策略，可选方向盘扭矩注入或 TSL9 信号（`Body 0x39B` / `Chassis 0x399`），支持右滚轮辅助、零速暂停与变道期间自动让行（`skipLaneChange`）。
  - **连续 AP**：变道完成后自动续接 AP（实体拨杆车型走拨杆双击，焕新版走滚轮单击/双击）。
  - **NOA 自动打灯**：触发延迟、稳定窗口、取消暂停时长与发包模式均可独立调整。
  - **SmartShift 自动换挡**（`automatic_shift/`）：内置平顺预设，带刹车、安全带、车速与车门多条件互锁。
- **0x331 防重启护航（`tlssc_norestart.h`）**：
  - 提供 **4 选 1 互斥冷启动/唤醒抢发策略**（NVS `bstMode` 持久化，默认 `0`）：
    - `关闭（仅原车0x331跟发）`：零盲发，收到原厂 `0x331` 即时回显 + `+200ms × 3` 补强。
    - `收到首帧抢发1次`：上电或休眠唤醒后收到 CHASSIS 首帧时抢发 1 次 NVS 缓存帧，随即收窗交回跟发。
    - `收到首帧抢发持续3秒`：收到 CHASSIS 首帧后 50 Hz 持续抢发 3 秒，一旦收到原车 `0x331` 立即停止并切回跟发。
    - `开机立即抢发持续3秒`：CHASSIS 驱动就绪即刻 50 Hz 抢发 3 秒（不等首帧），收到原车 `0x331` 或挂行车挡立即终止。
  - **跟随原厂 `0x331` 即时回显 + `+200ms × 3` 事件补强**：仅在非行车挡（非 D/R/N 挡）且开启「`0x331` 增强配置恢复」时介入，支持 `0x12 EAP` / `0x1B FSD` / `low3` 补丁模式，严格保留 `byte0` 高 2 位与原车精确 `DLC`（6~8 字节）。
  - 内置 **12 槽 25 ms 软件自发回声过滤**（防自激）、**行车挡（D/R/N）自动锁止**（杜绝行车途中车机重启）、**可选 P 挡 100 ms 周期保活**（默认关闭）及 **OTA 期间 P 挡 `0x331` 保活**。
- **红绿灯与召唤**：
  - **红绿灯识别启停解锁（`0x3FD` TLSSC）**：与 `0x331` 防重启完全独立，自带「高速门控」与「NOA 激活时屏蔽」安全开关。
  - **无限距离召唤**（`summon_range_unlock.h`）：
  - 监听 CHASSIS `0x309`（车端 GPS）并覆写 `0x3DB`（手机 GPS），保留原厂松手即停机制。
  - 采用**按需回显 + 相位锁定单次加固（收到原车 `0x3DB` 后 35–75 ms 安全窗口内补发 1 次）**，并实时监测底盘 TWAI `TEC` 错误计数（`TEC ≥ 32` 立即退避 1 s），彻底避免盲发心跳与原车周期撞车导致的 CHASSIS BUS-OFF。
- **进阶策略**：车内摄像头监测抑制（DMS `0x3FD`）、ALC / ULC 无确认变道、视觉限速解除（`0x3FD bit49`）、R79 欧规解锁（仅 HW3，含时序采集导出）。

### 3. 自动泊车免安全带与离车泊入

模块位于 `autopark_assist.h`（仅标准三总线 Model 3 / Y 可用，Model Y L 自动禁用）：

- **自动泊车免安全带（NVS 持久化，默认关闭）**：
  - 仅在 CHASSIS `0x399` 处于泊车就绪/泊车中（`ready / autoParked / waitForBrake / das==6`）且车速 `≤15 km/h` 时介入。
  - **四路全覆盖 + 按需紧跟覆写（2 ms 轮询）**：仅在原车帧实际报告“未系安全带 / 报警音激活”时紧跟回发，正常系带时零注入、零总线负担：
    - `0x030A`（自动适配 PARTY / BODY 总线）：改写 `b0 bit3 (0x08)` 主驾安全带，递增 `b6` 高 4 位计数器，动态学习加法校验种子（典型值 `0x0D`）。
    - `0x040A`（BODY 安全带镜像帧）：同步改写 `b0 bit3 (0x08)` 与 `b6` 高 4 位计数器，动态学习校验种子（典型值 `0x0E`）。
    - `0x03A1`（BODY，严格限定 `mux==0`，绝不触碰 `mux==1`）：改写 `b3 bit6` 主驾安全带并清零 `b4` 低 2 位未系提示音，递增 `b6` 高 4 位计数器，动态学习校验种子（典型值 `0x14`）。
    - `0x03C2`（BODY，仅 `mux==0`）：改写 `b6` `frontBuckleSwitch=2`，并在 `+45 ms` 安全空隙做半周期加固（避开 50 ms `mux1` 与 100 ms 原车帧）。
  - 退出泊车或关闭开关后执行 3 轮原厂帧无阻塞恢复。
- **离车泊入 · 实验模式（仅驻留 RAM，重启必关）**：
  - 手动布防，120 s 自动撤防，提供紧急中止（CHASSIS `0x293 ABORT=7`），泊车完成（挂 P 档且持续 ≥400 ms）或中止后执行 3 轮原厂帧恢复，确保离车自动落锁与升窗正常。
  - 在免安全带基础上按需覆写主驾在座（`0x030A` / `0x040A` `bit0`、`0x03A1 mux0 bit7`、`0x03C2 occ=2`）与车门关闭（`0x0102` 习得关门极性、`0x02E1 mux0` 仅在开门标志非零时清零）。
  - **硬件拓扑边界说明**：P4CAN 采用**并联旁路**接线而非串联断线 MITM 网关，无法物理拦截原车控制器周期发出的“开门/离座”帧。对于部分按单帧边沿即中止泊车的车机版本，离车泊入存在偶发中止的物理上限，请仅在空旷私有场地测试。

### 4. 全量车况遥测（只读）

所有遥测信号均附带时间戳与 `*Seen` 标志位；未收到或超期时界面显示 `--`，不以 `0` 填充无效值：

| 分类 | 核心 CAN ID | 监控指标 |
| --- | --- | --- |
| 电池 SOC 与能量 | `0x292`、`0x33A`、`0x352` | 表显 SOC、预估/理想续航、额定能耗、满充/剩余/待充能量、SoH（支持 NVS 标定 BoL 参考容量） |
| 生涯充放电循环 | `0x3D2`（`BMS_kwhCounters`） | 生涯累计充电 kWh、生涯累计放电 kWh、自动估算等效满放循环次数与充放比 |
| 高压母线与电芯 | `0x132`、`0x332` | 高压电压、电流、实时充/放电功率（kW）；电池最高/最低/平均温度、30/60 min 温度曲线、最高/最低单体电压与压差（mV） |
| 12V / 16V 低压与 DCDC | `0x2B4`（`PCS_dcdcStatus`） | 低压母线电压、DCDC 输出电流（A）与功率（W），自动识别 16V 锂电 / 12V 铅酸并设低压告警阈值（`<13.8 V` / `<12.2 V`） |
| 热管理与电机定子 | `0x312`、`0x376`、`0x315`、`0x2E5`、`0x266` | 散热功率、冷却液流量、进液目标温度；前后电机定子温度与加热功率（后驱车型仅显示后电机） |
| 胎压、充电与域控 | `0x219`、`0x204`、`0x333`、`0x257`、`0x353`、`0x3FC`、`0x102`/`0x103`/`0x2E1`/`0x3F5` | 四轮胎压与胎温（60 min 保持，`<2.50 bar` 告警）、AC 充电功率/限流/终止 SOC、0–60/0–100 km/h 加速计时、MCU/AP 温度、门盖与外部灯光 |

### 5. 独立三路 CAN 抓包与高速导出

独立于研究抓包，代码位于 `feifan_capture.h` 与 `web_api.h`：

- **最高 16 MB PSRAM 环形缓冲（`1,048,576` 帧）**：自动预留 ≥6 MB PSRAM 给系统与研究抓包，按剩余连续空间分档分配（`16M → 12M → 8M → 4M → 2M → 1M → 512K → 256K → 内部 RAM 2048`）。
- **多维过滤与智能去重**：
  - 支持三路总线独立勾选、逗号分隔最多 16 个十六进制 ID 白名单（如 `399,293,30A,40A,3A1,3C2`）。
  - 支持三级去重：`dedup=0`（关闭）、`dedup=1`（精确 8 字节比对）、**`dedup=2`（智能状态去重，App/Web 勾选「仅变化帧」默认启用）**——对 `DLC ≥ 7` 的帧仅比对前 6 字节 `d[0..5]`，自动忽略特斯拉 100 Hz 帧末尾每帧跳变的滚动计数器与校验和字节，大幅降低无用体积。
- **零膨胀二进制导出与 TCP 优化**：
  - 导出入口 `/api/capture/export.bin?pause=1` 以原生 16 B/帧（16 B 文件头 `P4CB` + 原始结构体）流式直出，体积比 CSV 缩小约 **70%**；导出前自动暂停录制并加冻结锁（`ffCapExporting`），零自旋锁直写 16 KB 块并开启 `TCP_NODELAY`。
  - Android / iOS 原生壳（Shell 24）与网页后台在本地流式转换为标准 CSV，不经过 WebView JS Base64 跨桥拷贝；连接旧固件时自动回退 `/api/capture/export.csv?pause=1`。

### 6. 网络、蓝牙桥接、OTA 与诊断保护

- **Wi-Fi + BLE 双通道**：支持蓝牙雷达扫描与自动重连、Wi-Fi 自动探测、AP+STA 上游中继（NAPT + DNS 过滤）、热点网段切换（`192.168.4.1` / `100.100.1.1`）、冷启动热点延迟（默认 15 s 给 `0x331` 让出窗口）、Wi-Fi 空闲休眠与 BLE 按需唤醒。
- **OTA 稳定性保护**：Wi-Fi OTA 期间自动暂停 BLE 广播防止 C6 单射频争抢；PSRAM 刷写 Flash 阶段每 16 KB 留出 6 ms SDIO 呼吸窗口，配合 65 s 无活动看门狗自恢复。
- **维护与诊断**：车控总开关（维修模式，仅 P 挡可关闭，切断全部车控发帧且不影响遥测与网络）、RTC 启动黑匣子（记录最近 10 次冷启动/复位原因，正常上电不擦写 NVS）、三路 TWAI 详细错误捕获与总线恢复快照导出。

---

## 冷启动与双通道通信架构

```text
冷上电 (0 ms) ──► 加载 2 项核心 NVS ──► 3 路 CAN + 0x331 (prio 4) <120 ms 抢占总线
                                           │
                                           ├──► 前 30 s BLE 快广播 (40–60 ms) → 降频 (160–200 ms)
                                           └──► Wi-Fi 热点延迟启动 (默认 15 s) 或 BLE 发 wifi wake 唤醒

                   ┌── Wi-Fi 直连 / STA (HTTP, 16 KB 二进制流 + TCP_NODELAY) ──► 板载 Web Server (:80)
手机 App ──────────┤
                   └── Wi-Fi 离线 / 超时自动回退 ──────────────────────────────► BLE GATT 隧道 ──► 127.0.0.1:80
```

- **BLE 服务 UUID**：`5043414e-0001-…`（`CMD` 0002 / `RSP` 0003 / `OTA` 0004 / `INFO` 0005），连接间隔 20–50 ms 适配 C6 单射频共存，带 2.5 s 广播与幽灵连接自愈。
- **C6 共存限制**：2.4 GHz AP 发射功率上限 15 dBm；网页静态资源采用 4 KB 分片 + 2 ms 让出 + `ETag / 304`。

---

## 硬件规格与引脚映射

### 开发板与编译环境

| 项目 | 参数 |
| --- | --- |
| 开发板 | Waveshare ESP32-P4-WIFI6（ESP32-P4 + ESP32-C6，32 MB Flash / 32 MB PSRAM，v3.2） |
| Arduino-ESP32 核心 | **必须锁定 `3.3.12`**（`3.3.13` 的 TWAI 驱动存在兼容回归，请勿升级） |
| 编译 FQBN | `esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,PartitionScheme=app5M_fat24M_32MB,PSRAM=enabled,USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio` |
| 默认热点与后台 | SSID `P4-CAN` / 密码 `12345678` / 网页地址 `http://192.168.4.1` |

### 默认 GPIO 引脚、上车前硬件自检与错接熔断（`pin_config.h` / `p4_can.h`）

三路 CAN 引脚均可在 **App「设备 → 三路总线、硬件自检与 GPIO 引脚」** 中在线查看实时通信、执行 80 µs 收发器回环自检（仅接 USB 未插车时查对地短路/开路虚焊）及修改持久化至 NVS（行车挡禁止修改）：

| 通道 / 接口 | TX / 信号引脚 | RX / 辅助引脚 | 说明与实车独占指纹 |
| --- | --- | --- | --- |
| **CAN 1（BODY）** | `GPIO 20` | `GPIO 21` | 车身总线（500 kbit/s，独占指纹 `0x243` / `0x343` / `0x332`） |
| **CAN 2（CHASSIS）** | `GPIO 22` | `GPIO 23` | 底盘总线（500 kbit/s，独占指纹 `0x3FC` / `0x499`） |
| **CAN 3（PARTY）** | `GPIO 26` | `GPIO 27` | PARTY 总线（500 kbit/s，独占指纹 `0x370` / `0x38E`） |
| **ESP-Hosted SDIO（C6）** | `CLK 18` / `CMD 19` | `D0–D3: 14, 15, 16, 17` / `RST 54` / `BOOT 6` | P4 ↔ C6 无线协处理器接口（不可复用为 CAN） |

> 上车后若检测到线束接反（如 BODY 与 CHASSIS 互换），`p4_can.h` 将自动触发零发包熔断并在 App 顶部高亮告警。

---

## 刷机与 App 安装

### 1. 固件烧录

- **首次 USB 线刷 / 救砖**（使用含引导与分区表的 `FULLFLASH.merged.bin`）：
  ```bash
  esptool.py --chip esp32p4 -p COMx -b 460800 write_flash 0x0 P4CAN-Link.C6.zh-CN.FULLFLASH.v3.3.6.merged.bin
  ```
- **OTA 在线升级**（保留全部 NVS 配置，**仅上传 `.OTA.bin`**）：
  - **App**：`设备 → 固件升级（OTA）` → 在线拉取或选择本地 `.OTA.bin`（Wi-Fi 直连优先，离线自动切 BLE OTA）。
  - **网页**：连接 `P4-CAN` 热点，访问 `http://192.168.4.1` → `设置 → 在线刷机` → 选择 `.OTA.bin`。
  - 上传至 100% 后需等待 **15–25 秒**完成 PSRAM → Flash 写入并自动重启，期间请勿断电。切勿在 OTA 入口上传 `FULLFLASH.merged.bin`。

### 2. App 安装与连接

预编译固件与安装包发布在 [Releases](https://github.com/HalfBilt/P4CAN-Link/releases)：
- **Android**：安装 `.apk`，或在 `apps/android` 目录运行 `.\gradlew.bat clean assembleRelease` 本地打包。
- **iOS**：使用 Xcode 打开 `apps/ios/P4CANFusion.xcodeproj` 签名真机安装，或使用 Sideloadly / AltStore 对未签名 `.ipa` 签名安装。
- **首次配对**：授予蓝牙与本地网络权限，打开 App 扫描并连接 `P4CAN-Link`；随后可在「设备 → Wi-Fi 上游中继」配置手机或车载热点，或直连 `P4-CAN` 热点获取最高导出速率。

---

## 本地编译与界面热更新

### 编译网页资源与固件

```bash
# 1. 修改 zh-CN/dashboard_source.zh-CN.html 或 dashboard_source.html 后，必须重新生成 index_html.h
python tools/build_dashboard.py --language zh-CN
python tools/build_dashboard.py --language en
node tools/check_dashboard_ui.js

# 2. 编译中英文 C6 固件（产物输出至 Final-Build/）
./Compile-P4-Variants.ps1
# 或直接调用 Python 构建脚本
python tools/build_release.py --cli <path-to-arduino-cli.exe> --hosted C6 --languages zh-CN en
```

### App 界面免重装热更新

仅修改前端界面、未改动 Android/iOS 原生壳代码时，无需重新编译 APK / IPA：
1. 编辑 `apps/app_ui.html`，同步复制到 `apps/android/app/src/main/assets/index.html`、`apps/ios/P4CANFusion/Resources/index.html` 与 `docs/demo/app.html`。
2. 生成热更新清单 `p4-ui-update.json`（`--version` 需大于手机当前内置版本号）：
   ```bash
   python tools/make_ui_update.py --version 30360 --min-shell 21 --log "更新说明"
   ```
3. 推送到仓库后 App 启动自动检测拉取（Shell 24 支持 GitHub Raw → `fastly.jsdelivr.net` → Release 多源回退），也可在 App「设备 → App 与界面热更新 → 从本地文件导入」离线生效。

---

## HTTP API 路由与目录结构

App 与板载网页共用同一套 REST 接口（完整定义见 `web_api.h`）：

| 模块 | 主要接口 |
| --- | --- |
| 综合状态与车型 | `GET /api/state`、`POST /api/cmd`、`GET /api/profile/status`、`POST /api/profile/select` |
| P 挡车身快捷控制 | `POST /api/body/quick?action=mirror_fold\|mirror_unfold\|glovebox_open\|frunk_open\|trunk_toggle` |
| 灯光 / 座椅 / 舒适 / 泊车 | `/api/lighting/*`、`/api/seat/*`、`/api/comfort/*`、`/api/autopark/*`、`/api/door-hazard/*` |
| 智驾与辅助 | `/api/tlssc-nr/*`、`/api/smartshift/*`、`/api/nag/*`、`/api/continuous-ap/*`、`/api/blinkA/*`、`/api/preheat/*`、`/api/pedalmap/*`、`/api/summon*`、`/api/driver-monitoring/*`、`/api/r79/*` |
| 车况遥测 | `GET /api/vehicle/status`、`POST /api/vehicle/reference?kwh=`、`POST /api/vehicle/accel/reset` |
| 设备 / 抓包 / 网络 / OTA | `/api/board/status`、`/api/system/*`、`/api/ble-bridge/stats`、`/api/capture/*`（含 `/api/capture/export.bin` 与 `/api/capture/export.csv`）、`/api/wifi/*`、`POST /update`、`GET /api/ota/status` |

```text
P4CAN-Fusion/
├── P4CAN-Link.ino                 # 主入口、CAN-First 冷启动调度与 OTA 看门狗
├── pin_config.h / vehicle_profile.h
├── can_runtime.h / can_core.h     # 三路 TWAI 驱动、观察器分发与总线恢复保护
├── web_api.h                      # HTTP REST 接口、二进制抓包流式导出与 Wi-Fi OTA
├── p4_ble_bridge.h                # BLE GATT 隧道、OTA 广播协调、幽灵连接自愈与 BLE OTA
├── p4_uplink.h / p4_dns_filter.h / ultra_wifi_sleep.h
├── vehicle_logic.h / tlssc_norestart.h / summon_range_unlock.h
├── autopark_assist.h / body_quick_ctrl.h / door_hazard.h / feifan_capture.h
├── lighting/ / comfort/ / automatic_shift/ / seat_control.h
├── vehicle_telemetry.h / board_diag.h / module_switch.h
├── dashboard_source.html / zh-CN/ / index_html.h
├── apps/                          # app_ui.html 主源、Android / iOS 原生壳（Shell 24）
├── ota/ / docs/ / tools/ / tests/
├── version.json / app-update.json / p4-ui-update.json
└── CHANGELOG.md / THIRD_PARTY.md / LICENSE
```

---

## 常见问题与排障

1. **抓包导出慢或几分钟体积就上十 MB**
   - 优先让手机**直连板子 `P4-CAN` 热点**（而非蓝牙或手机热点中继），并确保手机已安装重新编译的最新版 App（走 `/api/capture/export.bin` 16 B/帧二进制直下）。
   - 全三路总线满载可达 ~7,000 帧/秒；排查特定功能时请**勾选「仅变化帧」（默认智能去重 `dedup=2`，自动忽略末尾计数器/校验字节）**并填入目标 ID 白名单（如泊车/安全带填 `399,293,30A,40A,3A1,3C2,102,2E1`），体积可压缩 20–70 倍，1 秒内导完。
2. **安装新版 App 后界面还是旧版**
   - 手动导入过高版本号热更新包会覆盖内置界面，在 `设备 → App 与界面热更新` 点击「恢复内置界面」即可。
3. **所有写入开关无法操作，首页提示维修模式**
   - 在 `设备 → 安全、诊断与维护` 中重新打开「车控总开关（维修模式）」（需处于 P 挡）。
4. **连上板子热点后手机无法上网**
   - 在 `设备 → Wi-Fi 上游中继` 配置手机或车载热点开启 NAPT；若与上级网段冲突，在热点设置里切至 `100.100.1.1`。
5. **OTA 传到 100% 停住或失败**
   - 确认上传的是 `.OTA.bin` 而非 `.FULLFLASH.merged.bin`；传完 100% 后等待 15–25 秒完成刷写与重启，勿断电。Wi-Fi 异常时可切回 BLE 或在设备页点「唤醒热点」。
6. **修改网页源码后刷机仍是旧页面**
   - 编译固件前必须先执行 `python tools/build_dashboard.py --language zh-CN`（及 `en`）重新生成 `index_html.h`。
7. **编译报 TWAI 驱动错误**
   - 核对 Arduino-ESP32 核心版本是否为 **`3.3.12`**，不要使用 `3.3.13`。

---

## 致谢

完整上游出处与开源许可清单见 [THIRD_PARTY.md](THIRD_PARTY.md)：

- **VictorHall6055 / P4can-universal-noreboot-plus**、**CARyanChan / P4can-universal-noreboot**、**06066060606060 / P4can-universal-unlock**：固件基线与多车型通用框架
- **Xingheee**（`p4can-bluetooth-v4-hybrid` / `p4can-bluetooth-wifi-hybrid` / `p4can-companion-no-reboot`）：Wi-Fi + BLE 双通道与原生直下导出架构参考
- **baicyber**（`P4can-No-Reboot` / `P4can-Bluetooth`）：`0x331` 缓存回放、蓝牙桥与 JSON 界面热更新思路
- **Kaiser-DMr**（`p4can-companion` / `p4can-firmware-ban-reboot-fix`）：座椅控制、开门双闪、车控总开关与高速抓包参考
- **kl79613 / P4Can-automatic-shifting**（MIT）：SmartShift 自动换挡引擎
- **lipanlp / Tesla-P4CAN-Ultra**（GPL-3.0）：电池健康、芯片温控、RTC 黑匣子与稳定性补丁参考
- **dalathegreat / Battery-Emulator**、**joshwardell / Model3CAN**、**commaai / opendbc**：CAN 信号核对

本项目与 Tesla, Inc. 无关联；Tesla、Model 3、Model Y、Autopilot、FSD 为 Tesla, Inc. 注册商标。
