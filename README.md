# P4CAN Link

基于 **ESP32-P4 + ESP32-C6** 的特斯拉三路原生 CAN 总线网关固件、板载网页后台与 Android / iOS 双端 App。通过 `vehicle_profile.h` 支持运行期无缝切换 Model 3 / Model Y 全系车型（Legacy / Highland / Juniper / Model Y L，兼容 HW3 与 HW4）。

| 项目 | 说明 |
| --- | --- |
| 当前版本 | 固件 `v3.5.1-Link` / App `3.5.1`（Shell `26` / 内置界面 `30510`），详见 [CHANGELOG.md](CHANGELOG.md) |
| 支持车型 | Model 3 Legacy、Model 3 Highland、Model Y Legacy（HW3 / HW4）、Model Y Juniper、Model Y L |
| 硬件平台 | Waveshare ESP32-P4-WIFI6（ESP32-P4 双核 RISC-V + ESP32-C6 无线协处理器，ESP-Hosted SDIO，32 MB Flash / 32 MB PSRAM，v3.2） |
| 通信链路 | Wi-Fi AP/STA 中继优先，断线自动切 BLE GATT 隧道；三路 CAN 抓包支持 16 MB PSRAM 环形缓冲与 `.p4cb` 二进制直出 |
| 在线演示 | https://halfbilt.github.io/P4CAN-Link/demo/ （内置模拟数据） |
| 开源协议 | GPL-3.0-or-later，见 [LICENSE](LICENSE) 与 [THIRD_PARTY.md](THIRD_PARTY.md) |

> **安全与合规免责声明**：写入类功能会直接向车辆 CAN 总线注入报文并改变车辆行为，仅限封闭场地或台架调试。使用前请确认环境安全、遵守当地交通法规，并随时准备人工接管。CAN 总线读写可能影响原厂质保或型式认证，一切风险与后果由使用者自行承担。

---

## 目录

- [界面预览](#界面预览)
- [系统架构与固件总体设计](#系统架构与固件总体设计)
  - [1. 硬件与通信拓扑架构](#1-硬件与通信拓扑架构)
  - [2. CAN-First 极速冷启动与 FreeRTOS 任务矩阵](#2-can-first-极速冷启动与-freertos-任务矩阵)
  - [3. CAN 发送七重安全门控流水线](#3-can-发送七重安全门控流水线)
  - [4. 0x331 防重启原理与三段阶梯状态机](#4-0x331-防重启原理与三段阶梯状态机)
  - [5. 存储保护、总线自愈与热管理机制](#5-存储保护总线自愈与热管理机制)
- [完整 CAN 发送码字清单（CAN TX Inventory）](#完整-can-发送码字清单can-tx-inventory)
- [车型与总线拓扑兼容说明](#车型与总线拓扑兼容说明)
- [全部功能开关与选项详解](#全部功能开关与选项详解)
- [车况遥测（只读 CAN RX）](#车况遥测只读-can-rx)
- [三路 CAN 抓包与二进制导出](#三路-can-抓包与二进制导出)
- [硬件引脚映射与接线防呆](#硬件引脚映射与接线防呆)
- [刷机与 App 安装](#刷机与-app-安装)
- [本地编译与界面热更新](#本地编译与界面热更新)
- [HTTP API 与代码目录结构](#http-api-与代码目录结构)
- [常见问题](#常见问题)
- [致谢](#致谢)

---

## 界面预览

**网页后台与 App 端现已统一为同一套设计语言与功能源码**（单源 `apps/app_ui.html`，通过 `tools/build_dashboard.py` 自动安全精简并经 `gzip -9` 压缩写入板载 `index_html.h`，在保留完整功能与浏览器本地 `.bin` OTA 能力的前提下显著缩小 Flash 占用）。本地可直接用浏览器打开 `apps/app_ui.html?demo=1` 或 `docs/demo/web.html` 预览，App 与网页端均支持浅色 / 深色 / 跟随系统切换。

| 总览 | 车控 · 灯光与车门 | 车控 · 阅读灯快捷键 | 车控 · 座椅 |
| :---: | :---: | :---: | :---: |
| <img src="docs/img/app-home.jpg" width="210"> | <img src="docs/img/app-control.jpg" width="210"> | <img src="docs/img/app-macro.jpg" width="210"> | <img src="docs/img/app-seat.jpg" width="210"> |
| **实时车况** | **智驾 · 日常智驾** | **智驾 · 0x331 防重启** | **设备 · 网页/App 统一端** |
| <img src="docs/img/app-car.jpg" width="210"> | <img src="docs/img/app-auto.jpg" width="210"> | <img src="docs/img/app-noreboot.jpg" width="210"> | <img src="docs/img/app-device.jpg" width="210"> |

> 重新生成板载精简网页与最新 8 张预览截图（支持 `--dark` 同步生成深色版）：
> ```powershell
> python tools/build_dashboard.py
> python tools/update_readme_screenshots.py --dark
> ```

---

## 系统架构与固件总体设计

### 1. 硬件与通信拓扑架构

P4CAN Link 采用 **主控计算与无线解耦、三路原生 TWAI 并联旁路（Tap）** 架构：ESP32-P4 负责全部三路 500 kbit/s CAN 实时收发、报文合成、协议状态机与 16 MB PSRAM 抓包缓冲；ESP32-C6 通过高速 SDIO（ESP-Hosted）承载 2.4 GHz Wi-Fi 与 BLE 5.0 无线栈，确保无线波动或客户端断连不会阻塞实时 CAN 任务。

```mermaid
flowchart LR
  subgraph CAR["Tesla Model 3 / Y 整车三路 CAN (500 kbit/s 并联旁路)"]
    B1["CAN 1: BODY (车身/灯光/座椅/空调/门锁)"]
    B2["CAN 2: CHASSIS (智驾 DAS / MCU / 制动 / 换挡)"]
    B3["CAN 3: PARTY (方向盘扭矩 / 动力 / 电池)"]
  end

  subgraph P4["ESP32-P4 主控 (双核 RISC-V · 32MB PSRAM · 32MB Flash)"]
    TWAI["3x 原生 TWAI 驱动 (p4_twai_driver.c / p4_can.h)"]
    RX["CAN RX 观察器分发总线 (can_runtime.h)"]
    FSM["实时业务状态机 (防重启 / 免接管 / 泊车 / 灯光 / 舒适 / 座椅 / 遥测)"]
    GATE["TX 七重安全门控与屏障锁 (canTxBarrierMutex + Epoch)"]
    CAP["16MB PSRAM 环形抓包缓冲 (feifan_capture.h)"]
    NVS["NVS + UltraStorageGuard + UltraFastBoot 快照"]
    HTTP["板载 HTTP Server (:80) + 精简状态 /api/state"]
  end

  subgraph C6["ESP32-C6 无线协处理器 (ESP-Hosted SDIO)"]
    WIFI["Wi-Fi AP / STA 中继 + NAPT (ultra_wifi_sleep.h)"]
    BLE["BLE GATT 隧道桥接 (p4_ble_bridge.h)"]
  end

  subgraph CLIENT["控制端"]
    APP["Android / iOS App (Shell 24 · Wi-Fi 优先 / BLE 自动兜底)"]
    WEB["浏览器网页后台 (http://192.168.4.1)"]
  end

  B1 <--> TWAI
  B2 <--> TWAI
  B3 <--> TWAI
  TWAI --> RX
  RX --> FSM
  RX --> CAP
  FSM --> GATE --> TWAI
  FSM <--> NVS
  HTTP <--> FSM
  HTTP <--> CAP
  P4 <== "SDIO 4-bit" ==> C6
  WIFI <--> APP
  WIFI <--> WEB
  BLE <--> APP
```

---

### 2. CAN-First 极速冷启动与 FreeRTOS 任务矩阵

为压低冷上电到首帧 `0x331` 抢占 CHASSIS 总线的延迟，固件在 `P4CAN-Link.ino` 中重构了启动链路：移除传统 `delay(400)` 与启动期 Wi-Fi 阻塞，引入 `UltraFastBoot` 单次 CRC32 NVS 快照，将 **CHASSIS TWAI 就绪 + 首帧抢发** 提前至整机最前端（典型冷启就绪 `<120 ms`）。

```mermaid
flowchart TD
  S0["0 ms · 硬件冷上电 / 唤醒复位"] --> S1["初始化诊断 ID 与 NVS 分区"]
  S1 --> S2{"UltraFastBoot CRC32 快照命中?"}
  S2 -- "命中 (单次读取)" --> S3["直接恢复车型 / GPIO / 0x331 缓存与防重启配置"]
  S2 -- "未命中 / 首次 / 变更" --> S4["加载 serviceSettingsLoad + tlssNrLoad"]
  S3 --> S5["安装 3 路 TWAI 驱动 (BODY / CHASSIS / PARTY)"]
  S4 --> S5
  S5 --> S6["CHASSIS 就绪瞬间调用 tlssNrColdBootPrimeNow() 零延迟双帧抢发 0x331"]
  S6 --> S7["启动 CAN RX 任务 + tlsscNrTask (Priority 4 最高优)"]
  S7 --> S8["顺序加载其余 20+ 项功能模块 NVS 配置并启动业务任务"]
  S8 --> S9["初始化 C6 SDIO · 启动 BLE 快广播 (前 30s 40-60ms)"]
  S9 --> S10["延迟启动 Wi-Fi 热点 (默认 15s) 或由 BLE 按需秒唤"]
```

#### FreeRTOS 任务调度矩阵

| 任务名称 | 核心 / 优先级 | 主要职责与调度特征 |
| --- | :---: | --- |
| `tlsscNrTask` | Core 0 / **Prio 4** | 最高优先级 `0x331` 防重启压制、阶梯发包、事件补强与 OTA P 挡 `0x331` 保活 |
| `canTask` / `canBTask` | Core 1 / **Prio 3** | 三路 TWAI 高速收包、硬件回声过滤、观察器实时分发与低延迟同步回显 |
| `canSupervisorTask` | Core 0 / **Prio 3** | 总线健康巡检、Bus-Off 自动恢复、`epoch` 推进、错接指纹判别与恢复退避（`ultra_recovery.h`） |
| `autoShift` (`gearShiftTask`) | Core 0 / **Prio 2** | SmartShift 自动换挡状态机（刹车/车门/安全带/车速/障碍物多源互锁） |
| `lighting` / `comfort` / `seat` / `autopark` | Core 0 / **Prio 1–2** | 5 ms 灯光合成（`0x3E9` / `0x249` / `0x273`）、安全带与空调干燥、座椅四轴、2 ms 泊车轮询 |
| `webTask` | Core 0 / **Prio 1** | HTTP REST 接口、16 KB 二进制抓包流式导出（`TCP_NODELAY`）、Wi-Fi OTA 接收 |
| `p4BleBridgeTask` | Core 0 / **Prio 1** | BLE GATT 隧道转发（映射到 `127.0.0.1:80`）、BLE OTA、幽灵连接与 2.5 s 广播自愈 |

---

### 3. CAN 发送七重安全门控流水线

固件内**所有非诊断写入路径**必须通过统一的七重安全门控（位于 `can_core.h` / `p4_can.h` / `module_switch.h` / `tlssc_norestart.h`），任一环节不满足即静默丢弃并记录分项统计，绝不向总线盲打非法帧：

```mermaid
flowchart LR
  REQ["业务模块请求发帧"] --> G1{"1. 车控总开关\n(moduleSwitch == ON)"}
  G1 -- 关/维修模式 --> DROP["拦截并计数 (零发包)"]
  G1 -- 开 --> G2{"2. 三路指纹防呆\n(!p4CanAnyRoleMismatch)"}
  G2 -- 线束接反 --> DROP
  G2 -- 匹配 --> G3{"3. 非被动模式\n(!canUsbPassive && !AdminHold)"}
  G3 -- 被动/OTA挂起 --> DROP
  G3 -- 放行 --> G4{"4. 车型能力与挡位/车速互锁\n(如 P 挡 / 非行车挡)"}
  G4 -- 越界 --> DROP
  G4 -- 合规 --> G5{"5. TX 屏障锁 + Epoch\n(canTxBarrierMutex)"}
  G5 -- 恢复期/锁忙 --> YIELD["让位重试 (非故障)"]
  G5 -- 持锁 --> G6{"6. 0x331 瞬时让行\n(!tlssNrPriorityYieldDue)"}
  G6 -- 0x331 占锁中 --> YIELD
  G6 -- 放行 --> G7["7. TWAI 入队 + 校验和/计数器更新 + 软件回声登记"]
```

---

### 4. `0x331` 防重启原理与三段阶梯状态机

#### 重启根因
1. **旁路并联物理限制**：P4CAN 并联挂载于 CHASSIS 总线（非串联阻断 MITM 网关），无法物理拦截 DAS 发出的原车未补丁 `0x331`（`DAS_autopilotConfig`）。
2. **MCU 锁存跳变触发重启**：车机 MCU 唤醒后会采样并锁存 `0x331`；若先读到原车配置、随后又收到补丁帧（如 `0x1B FSD`），MCU 判定配置发生跳变即触发重启。若板子采用滞后通电的 USB 供电，或压制窗口过短未能覆盖慢启动 MCU，极易落入竞态。

#### 固件解决方案（`tlssc_norestart.h`）
- **零延迟冷启首帧**：CHASSIS 驱动安装成功瞬间直发 2 帧 NVS 缓存补丁帧，不等待任务调度。
- **三段阶梯高频压制（可开关）**：
  - `0 ~ 2.5 s`：**50 Hz（20 ms）** 极限抢占；
  - `2.5 ~ 12 s`：**20 Hz（50 ms）** 中高频压制；
  - `12 ~ 60 s`：**10 Hz（100 ms）** 长尾兜底（通过 **`longTail` 开关**控制，默认开启；关闭则 12 s 结束），覆盖慢启动 MCU 与先开后备箱后上车场景。
- **原车帧背靠背双帧压制 + 快速补强**：收到原车未补丁 `0x331` 时不退让，立即背靠背双帧回显（`<1 ms` 间隔）并触发 `+60 ms` / `+120 ms` 两次补强；同时以 **12 槽 25 ms 软件自发回声表**过滤本机回声，防止自激。
- **`0x331` 独立静默唤醒触发（可开关）**：通过 **`silentWake` 开关**控制（默认开启）。针对 12V 常电车型在哨兵/休眠期间 CHASSIS 总线偶发 BMS 杂帧导致全总线静默判定失效的问题，只要 **`0x331` 自身静默 ≥15 s 后再现**，即刻重置窗口计数并重开压制窗。
- **行车挡绝对保护**：一旦检测到 D/R/N 挡（`driveLock` 默认开启），立即终止压制窗与补强，杜绝行车途中车机重启。

```mermaid
stateDiagram-v2
  [*] --> ColdPrime: "冷上电 CHASSIS 就绪 (模式3)"
  ColdPrime --> Stage1_50Hz: "零延迟双帧抢发 -> 开窗"
  Idle --> Stage1_50Hz: "全总线静默>=10s唤醒 或 0x331独立静默>=15s再现"
  Stage1_50Hz --> Stage2_20Hz: "elapsed >= 2.5s"
  Stage2_20Hz --> Stage3_10Hz: "elapsed >= 12s 且 longTail=ON"
  Stage2_20Hz --> Idle: "elapsed >= 12s 且 longTail=OFF"
  Stage3_10Hz --> Idle: "elapsed >= 60s 或 达到帧上限"
  Stage1_50Hz --> DriveLock: "挂入 D/R/N 挡"
  Stage2_20Hz --> DriveLock: "挂入 D/R/N 挡"
  Stage3_10Hz --> DriveLock: "挂入 D/R/N 挡"
  DriveLock --> Idle: "回 P 挡"
```

---

### 5. 存储保护、总线自愈与热管理机制

- **`UltraStorageGuard`（`ultra_storage_guard.h`）**：统一协调 NVS 并发写入，在 OTA 刷写、USB 被动模式切换或维护窗口期间自动互斥，防止 Flash 写入撕裂与 CAN 任务长阻塞。
- **`UltraFastBoot`（`ultra_fast_boot.h`）**：将车型、拓扑、GPIO 与 `0x331` 防重启全套配置（含 `longTail` / `silentWake`）打包为单个带 `FNV-1a(FW_VERSION)` + `CRC32` 的 NVS 快照，写入前先做 `memcmp` 去重护 Flash。
- **`UltraRecovery`（`ultra_recovery.h`）**：总线 Bus-Off 与连续错误恢复采用退避策略，避免故障状态下高频反复重装驱动拖死系统。
- **Wi-Fi 智能温控休眠（`ultra_wifi_sleep.h`）**：
  - 支持无客户端空闲超时熄灭热点、冷启动延迟开热点（默认 15 s）、挂 D/R 挡 3 s 自动关热点降温（回 P 挡 2 s 自动恢复）。
  - 内置 **10 秒改配置宽限期**（刚改完配置不会立刻被行车规则熄灭）与 **总线静默 ≥15 s 后再唤醒自动拉起热点** 机制；C6 单射频纯车内热点功率上限 `15 dBm`（开启中继 `17.5 dBm`）。

---

## 完整 CAN 发送码字清单（CAN TX Inventory）

以下清单逐一核对自当前固件源码，覆盖全部写入通道。**只读遥测帧不在此列**，见下一节。

### 1. 智驾辅助、防重启与召唤

| CAN ID | 目标总线 | DLC / 校验机制 | 改写位域与功能含义 | 触发方式与频率 | 安全互锁与生效前提 |
| :---: | :---: | :--- | :--- | :--- | :--- |
| **`0x331`** | `CHASSIS` | 原车 DLC (6–8B) / 无 | `d[0]` 低位改写为 `0x1B`(FSD) / `0x12`(EAP) / `low3=3` / `low3=2`，保留高 2 位与其余字节 | 冷启首帧双发 + 三段阶梯（50/20/10 Hz）+ 原车帧背靠背双帧跟发 + `+60/120 ms` 补强 | 需开 `0x331 增强配置恢复`（关闭时零发包）；D/R/N 挡自动锁止；Model Y L 自动禁用 |
| **`0x3FD`** | `CHASSIS` | 8B / 计数器+校验 | `mux0 bit38/39` 红绿灯启停(TLSSC)；`bit49` 视觉限速解除；DMS 抑制位；`mux1 bit18/19/47` R79 欧规解锁 | 基于原车 `0x3FD` 实时回显改写（单合成器输出） | R79 新增独立总开关且**默认关闭**（HW3 默认保留原厂 `bit47`）；TLSSC 支持高速门控 / NOA 屏蔽 |
| **`0x370`** | `PARTY` | 8B / 计数器+校验 | 方向盘扭矩传感器信号，输出平滑梯形微扭矩脉冲实现免接管（预防 `0.65~0.95 Nm` / 紧急 `0.95~1.25 Nm`） | AP 激活且需要消除握盘提示时按 `4.5~8.0 s` 周期平滑注入 | 真实手力 `>1.00 Nm` 立即让行；打转向灯（`0x3F5` + 1500 ms 稳定期）、自动变道（ALC 9/10 + 1500 ms）及 AP 激活后 2500 ms 稳定期自动暂停 |
| **`0x399`** | `CHASSIS` | 8B / 计数器+校验 | `DAS_status` `bit42..45`（TSL9 Hands-On 握盘状态注入） | 选 TSL9 模式且 AP 激活时按调度序列跟发 | 变道让行（`skipLaneChange`）、零速暂停、手力让行 |
| **`0x39B`** | `BODY` | 8B / 计数器+校验 | TSL9 Hands-On 车身侧路由注入（仅老款 HW3 适用） | 同上（路由选 `Body 0x39B` 时） | 焕新版自动锁定禁用 `0x39B` |
| **`0x3F8`** | `CHASSIS` | 8B / 校验 | `UI_driverAssistControl`：ALC / ULC 无确认变道策略与盲区位合成 | 基于原车 `0x3F8` 按需单帧覆写（全 STOCK 时纯只读） | 仅 AP 激活策略门控放行 |
| **`0x249`** | `BODY` / `CHASSIS` | 4B / 计数器+加法校验 | `SCCM_leftStalk`：NOA 自动打灯、连续 AP 拨杆续接、远光爆闪 / AP 强制远光 | 同步原车空闲 `0x249` 模板单次/周期叠加 | 必须先捕获真实原车 `0x249` 模板，绝不从全零伪造；焕新版无拨杆走 `0x3C2` |
| **`0x293`** | `CHASSIS` | 8B / 校验 | `UI_chassisControl`：自动泊车紧急中止（`ABORT=7`） / LAB 自动变道实验 | 用户触发急停或实验开关激活时发送 | 急停随时可用；变道实验仅 LAB 开启生效 |
| **`0x3DB`** | `CHASSIS` | 8B / 心跳校验 | 无限距离召唤（SRU，实验模式）：覆写手机 GPS 相对距离，保留原厂松手即停 | 收到原车 `0x3DB` 后按需回显并相位避让补发 | **默认关闭**（位于实验模式）；监测 TWAI `TEC` 防底盘 Bus-Off |

### 2. 车身控制、灯光、雨刮与门锁

| CAN ID | 目标总线 | DLC / 校验机制 | 改写位域与功能含义 | 触发方式与频率 | 安全互锁与生效前提 |
| :---: | :---: | :--- | :--- | :--- | :--- |
| **`0x3E9`** | `BODY` | 8B / 加法校验 (`d[7]`) | `DAS_bodyControls` 唯一合成者：动态刹车灯（`d[2] bit6`）+ AP 自动雨刮抑制（`d[0] bits7..4 = 0`） | 灯光任务统一 5 ms 调度合成，两项功能零冲突 | 动态刹车需 D 挡且车速 `>8 km/h`；手动按雨刮键自动退让 20 s |
| **`0x273`** | `BODY` | 8B / 无 | `UI_vehicleControl`：后雾灯（领航/20闪/倒车补光）、后视镜折叠/展开（`d[3] bits0..1 = 1/2`）、开前备箱（`d[0] bit5`） | 灯光按模式触发；车身快捷控制复制原车模板发 4×80 ms 脉冲 + 1 释放帧 | 后视镜/前备箱强制 **P 挡且车速 ≤0.5 km/h** + 1.5 s 冷却；倒车补光仅 R 挡 |
| **`0x3B3`** | `BODY` | 8B / 无 | `UI_vehicleControl2`：开手套箱（`d[0] bit0`）、后备箱开/关（`d[0] bit1`） | 复制原车稳态模板发 4×80 ms 短脉冲 + 1 释放帧 | 强制 **P 挡且车速 ≤0.5 km/h** + 1.5 s 冷却；Model Y L 禁用 |
| **`0x3C2`** | `BODY` | 8B / `mux0`/`mux1` | `VCLEFT_switchStatus`：开门自动双闪（`mux0 bit3`）、喇叭闪灯跟随、焕新版滚轮/转向续接 AP、安全带抑制（`d[6]`） | 严格在收到原车 `0x3C2` 后 45–90 ms 窗口内跟发，配合 `0x3F5` 闭环确认 | 双闪脉冲与安全带抑制自动互斥让行，650 ms 冷却；最多重试 3 次 |

### 3. 座椅、舒适与自动泊车辅助

| CAN ID | 目标总线 | DLC / 校验机制 | 改写位域与功能含义 | 触发方式与频率 | 安全互锁与生效前提 |
| :---: | :---: | :--- | :--- | :--- | :--- |
| **`0x4F3`** | `BODY` | 8B / 无 | 主/副驾座椅四轴电机移动与主驾四向腰托（`d[2]`）；支持双档记忆与副驾便利进出 | 长按或记忆回位时按周期发送，遇原车全零空闲帧补位 | 检测到 `0x3C2` 实体座椅按键立即让行；`0x331` 占锁瞬间让行 |
| **`0x2F3`** | `BODY` | 5B / 无 | `UI_hvacRequest`：空调自动干燥吹风请求与风量（1–7 档） | 锁车静置 30 s 后基于缓存的原车模板每 250 ms 保活 | 制冷 ≥2 min 记忆、每趟最多 1 次、间隔 ≥30 min、SOC `<20%` 自动跳过 |
| **`0x3C3`** | `BODY` | 7B / 无 | `VCRIGHT_switchStatus`：副驾与后排中/右安全带状态位抑制（`d[5]`） | 仅在原车报未系安全带时按需紧跟回显 | 分座位独立开关，默认全关，不篡改占位信号 |
| **`0x31A`** | `BODY` | 8B / 加法校验 | `VCRIGHT_restraintStatus`：副驾安全带扣状态抑制（`d[0] bits4..3`） | 同上，按需紧跟回显 | 仅勾选副驾安全带抑制时生效 |
| **`0x3A1`** | `BODY` | 8B / 动态种子+4bit计数 | `VCFRONT_vehicleStatus`（严格仅 `mux0`）：主驾安全带（`d[3] bit6`）、未系提示音清零（`d[4] bits1..0`）、离车在座位（`bit7`） | 2 ms 泊车轮询 / 安全带按需紧跟回显，绝不触碰 `mux1` | 泊车免安全带仅泊车中且车速 `≤15 km/h` 生效；退出执行 3 轮原厂恢复 |
| **`0x30A`** | `PARTY` / `BODY` | 8B / 动态种子+4bit计数 | 自动泊车免安全带/离车泊入：主驾安全带（`d[0] bit3`）与在座（`d[0] bit0`） | 2 ms 轮询，仅原车未系/离座时紧跟覆写 | 仅泊车中且车速 `≤15 km/h`；离车泊入仅驻留 RAM、120 s 自动撤防 |
| **`0x40A`** | `BODY` | 8B / 动态种子+4bit计数 | BODY 侧安全带镜像帧，与 `0x30A` 同步改写 `d[0] bit3`/`bit0` | 同 `0x30A` | 同 `0x30A` |
| **`0x102` / `0x2E1`** | `BODY` | 8B / `mux0` | 离车泊入（实验模式）：按需覆写车门闭合状态（习得原车关门极性） | 仅离车泊入布防且检测到开门标志非零时紧跟覆写 | 仅驻留 RAM（重启必关），泊车完成挂 P 挡 ≥400 ms 自动 3 轮恢复原厂帧 |

### 4. 动力、热管理与自动换挡

| CAN ID | 目标总线 | DLC / 校验机制 | 改写位域与功能含义 | 触发方式与频率 | 安全互锁与生效前提 |
| :---: | :---: | :--- | :--- | :--- | :--- |
| **`0x334`** | `CHASSIS` | 8B / 校验 | `UI_powertrainControl`：加速踏板映射（原厂/舒适/运动/性能）与 AP 动能回收强度 | 按设定状态同步发送 | 需有效锁存 `0x399` 状态 |
| **`0x082` / `0x347`** | `CHASSIS` | 8B / 原车参考帧 | 主动电池预热请求（自动识别 HW3 `0x082` 或 HW4 `0x347` 行程预热 ID） | 预热开启且电池均温低于目标（20–50 °C）时周期发送 | 达到目标温度自动停止，支持随时手动中止 |
| **`0x678` / `0x229`** | `CHASSIS` | 8B / 协议计数校验 | SmartShift 自动换挡执行帧（V13 `0x678` / V12 `0x229` 自动匹配） | 满足换挡条件时触发脉冲 | 强制刹车、安全带、车门闭合、低速与障碍物（USS/雷达/视觉）多重互锁 |

---

## 车型与总线拓扑兼容说明

固件内置 5 套车型配置（`vehicle_profile.h`），可在 App **「总览顶部车型 / 设备 → 车型与线束」** 切换：

| 车型与年款 | 固件 Profile | 总线拓扑 | 适配说明与注意事项 |
| --- | --- | --- | --- |
| **Model 3 Legacy**（2019–2023，实体拨杆） | `Model 3 Legacy` | `BODY + CHASSIS + PARTY` | 首次上电请先切换至本 Profile；全套车控、智驾辅助与遥测支持。 |
| **Model Y Legacy（HW3）**（2021–2024 初，实体拨杆） | `Model Y Legacy` | `BODY + CHASSIS + PARTY` | 全功能支持，固件默认初始 Profile。 |
| **Model Y Legacy（HW4 / AI4）**（2024.02+） | `Model Y Legacy` | `BODY + CHASSIS + PARTY` | 电池预热已兼容 `0x347` / `0x3A1`。**不要开启 R79 HW3**；TSL9 请用 `Chassis 0x399` 或方向盘扭矩模式；部分 HW4 车辆 `0x315` 定义不同，后电机定子温度可能显示 `--`。 |
| **Model 3 Highland / Model Y Juniper**（焕新版） | `Model 3 Highland` / `Model Y Juniper` | `BODY + CHASSIS + PARTY` | 需使用焕新版线束并先切换 Profile；连续 AP 自动走滚轮单击/双击，自动锁定 `0x399` 路由并禁用 `0x39B` 与 R79 HW3。 |
| **Model Y L** | `Model Y L` | `VEHICLE + BODY + PARTY` | 拓扑差异导致底盘独立通道不可用，自动禁用 `0x331` TLSSC、自动泊车辅助、无限距离召唤与 P 挡车身快捷控制。 |
| **Model S / Model X** | 不支持 | — | 整车总线架构与协议栈不兼容。 |

**首次装车建议流程**：
1. 首次通电先关闭「车控总开关」（进入维修模式），或保持全部写入开关关闭。
2. 切至对应车型 Profile 后，进入车况页核对挡位、车速、SOC、胎压、高压与 12V/16V 低压电压是否正常刷新。
3. 在原地 **P 挡** 逐项验证后视镜、手套箱/前后备箱、电池预热等静态功能，最后再到封闭路段单独测试免接管、变道与泊车辅助。

---

## 全部功能开关与选项详解

以下按 App / 网页后台的实际页签结构列出全部功能开关、分段选项与默认状态。**所有涉及 EAP/AP 改写的高阶注入功能默认均为关闭（Opt-in）**；不需要 EAP 的车主只需保持相关开关关闭，即可零干扰地使用车身、灯光、座椅、预热、遥测等其他功能。

### 一、车控页（车身 · 灯光 · 座椅 · 动力 · 舒适 · 快捷键）

#### 1. 灯光与车门联动

| 开关 / 选项 | 默认值 | 功能说明与安全前提 |
| --- | :---: | --- |
| **AP 强制远光** | 关 | AP 激活期间前推左拨杆强制常亮远光，再次前推恢复自适应远光。 |
| **远光爆闪手势** | 关 | 3 秒内左拨杆连拉触发远光爆闪（`0x249`），再拉 1 次停止；折叠区可调半周期（`40–300 ms`，默认 `70 ms`）、连拉次数（`2–5 次`，默认 `3 次`）与自动超时（不限时 / `10–60 s`）。 |
| **喇叭联动远光** | 关 | 监听 `0x3C2` 喇叭按键：轻按快闪 2 下，长按连续闪烁，松手即停。 |
| **动态刹车灯** | 关闭 | 可选 `关闭 / 轻踩 / 深踩`，D 挡且车速 `>8 km/h` 满足制动条件时触发 `0x3E9` 爆闪警示刹车灯。 |
| **后雾灯领航模式** | 关闭 | 可选 `关闭 / 手势·20闪 / 领航脉冲 / 领航常亮`，通过 `0x273` 控制后雾灯领航或警示闪烁。 |
| **倒车后雾灯** | 关 | 挂入 R 挡自动点亮后雾灯辅助倒车照明，退出 R 挡自动关闭。 |
| **开门自动双闪** | 关 | 通过 `0x3C2` + `0x3F5` 闭环控制，打开勾选车门自动开双闪，关门自动熄灭；折叠区可独立勾选 `左前 / 右前 / 左后 / 右后` 四门与最短点亮时长（`关门即灭 / 2–30 秒 / 一直闪`）。 |
| **车门键取消变道** | 关 | 按下主驾实体开门键时立即取消当前正在执行的 NOA 自动变道。 |
| **P 挡车身快捷控制**（按钮） | 即时触发 | 折叠/展开后视镜、开前备箱、开手套箱、开/关后备箱；强制 **P 挡且车速 ≤0.5 km/h** + 1.5 s 冷却互锁。 |

#### 2. 座椅与舒适辅助

| 开关 / 选项 | 默认值 | 功能说明与安全前提 |
| --- | :---: | --- |
| **副驾自动便利进出** | 关 | P 挡检测到副驾有人且系上安全带后，自动将副驾座椅移至已保存的「有人位」。 |
| **离座自动回无人位** | 关 | P 挡检测到副驾无人且解开安全带 1.5 秒后，自动退回「无人位」（实体按键优先让行）。 |
| **座椅记忆与四轴微调** | 即时触发 | 支持主/副驾切换、存/恢复有人位与无人位、四轴微调与主驾四向腰托（`0x4F3`）。 |
| **安全带提醒抑制** | 关 | 需同时点选下方座位按钮（`主驾 / 副驾 / 后排左 / 后排中 / 后排右`），仅在原车报未系带时紧跟抑制提示音，不篡改占位信号。 |
| **泊车免安全带** | 关 | 自动泊车期间且车速 `≤15 km/h` 时临时抑制主驾未系带中断（`0x30A` / `0x3A1` / `0x40A`），退出后自动 3 轮恢复原厂帧。 |
| **AP 自动雨刮抑制** | 关 | 复用 `0x3E9` 唯一合成器抑制自动干刮；下方分段可选 `仅 AP 时抑制 / 全程抑制`，手动按雨刮键自动退让 20 秒。 |

#### 3. 动力、踏板与电池预热

| 开关 / 选项 | 默认值 | 功能说明与安全前提 |
| --- | :---: | --- |
| **加速踏板映射** | 原厂 | 可选 `原厂 / 舒适 / 运动 / 性能`，通过 `0x334` 动态调整加速踏板响应曲线。 |
| **AP 动能回收** + **回收强度** | 关 / 标准 | 开启后可在 AP 激活期间调整动能回收强度（`标准 / 减弱 / 最小`）。 |
| **电池预热** + **自动关闭温度** | 关 / 预设温度 | 主动向底盘发送预热请求（自动识别 HW3 `0x082` 或 HW4 `0x347`），电池均温达到目标（`20.0–50.0 °C`）后自动停止。 |

#### 4. 实验模式（Beta，位于车控页底部折叠区）

| 开关 / 选项 | 默认值 | EAP 依赖 | 功能说明与安全前提 |
| --- | :---: | :---: | --- |
| **启用驻车自动干燥（`0x2F3`）** | 关 | **免 EAP** | 纯 BODY 舒适功能：单趟行车制冷 ≥2 分钟后，离车锁门静置 30 秒自动吹风干燥蒸发箱（每趟最多 1 次，间隔 ≥30 min，SOC `<20%` 跳过）；可调时长（`1–15 min`）与风量（`1–7 档`）。 |
| **启用本会话离车泊入布防** | 关（绝不存 NVS） | **需 EAP 自动泊车** | 仅驻留内存，重启必关，120 秒无操作自动撤防；需原厂或 `0x331` 解锁自动泊车，泊完挂 P 挡自动 3 轮恢复原厂帧。 |
| **启用无限距离召唤（SRU）** | 关 | **需 EAP 召唤** | 覆写 `0x3DB` 手机相对距离解除召唤距离限制，保留原厂松手即停；需原厂或 `0x331` 解锁召唤，关闭时零发包。 |

#### 5. 阅读灯自定义快捷键（`0x03E2`）

| 开关 / 选项 | 默认值 | 功能说明与安全前提 |
| --- | :---: | --- |
| **启用阅读灯自定义快捷键** | 关 | 监听 BODY 总线 `0x03E2` 物理按键上升沿（开门亮顶灯不误触），达到设定次数 0 ms 立即触发绑定动作（纯 BODY 功能，不依赖 EAP）。 |
| **连击最大间隔** | `900 ms` | 可选 `700 / 900 / 1200 / 1500 ms`，两次按键间隔超过此值则重新计数。 |
| **左侧 / 右侧触发次数与联动功能** | 连按 2 次 / 无 | 左右阅读灯独立配置触发次数（`2 / 3 / 4 次`，偶数次触发后灯自动恢复熄灭）与绑定动作（电池预热、免接管、连续 AP、NOA 打灯、爆闪、P 挡车控/座椅等）。 |

### 二、智驾页（日常智驾 · EAP/防重启 · 红绿灯 · 进阶域控）

#### 1. 日常智驾

| 开关 / 选项 | 默认值 | EAP 依赖 / 互斥 | 功能说明与安全前提 |
| --- | :---: | :---: | --- |
| **免接管** | 关 | **免 EAP** | AP 激活时自动消除方向盘握盘提示；关闭时零发包。 |
| **免接管方式** | 方向盘扭矩 | **免 EAP** | `方向盘扭矩`（推荐，`0x370` 平滑梯形脉冲，预防 `1.00~1.25 Nm` / 紧急 `1.25~1.50 Nm`，严守 `±1.8 Nm` 上限，手力 `>1.50 Nm` 立即让行，打转向灯/ALC +1.5 s 与 AP 激活 +2.5 s 自动暂停）；`TSL9 Hands-On`（`0x399` / `0x39B` 握盘状态注入）。 |
| **免接管与 TSL9 高级参数**（详情页） | 默认安全值 | **免 EAP** | 含 `忽略 AP 状态`（默认关，仅台架调试用）、`TSL9 序列 / 降级窗口 / 输入辅助 / 旧路由 0x39B`（焕新版锁定禁用 `0x39B`）、`右滚轮辅助与周期发送`（波形与 `1–600 s` 间隔）。 |
| **连续 AP** + **续接触发方式** | 关 / 拨杆双击 | **免 EAP（BAP 推荐）** | 人工打灯变道退出 AP 后，变道完成自动重新激活 AP；可选 `拨杆双击`（老款实体拨杆推荐）、`滚轮单击`、`滚轮双击`（焕新版）。 |
| **NOA 自动打灯** + **进阶参数** | 关 | **需 EAP（与无确认变道互斥）** | NOA 建议变道时自动模拟转向灯确认；开启 `0x3F8 无确认变道` 时本项自动失效；可设触发延迟（`0–30000 ms`）、NOA 稳定时间（`1–20 s`）、取消后暂停（`10–100 s`）及发送模式（`单次发送 / 350ms 连发`）。 |
| **SmartShift 自动换挡** + **参数详情** | 关 | **免 EAP** | 驻车/低速自动切换 D/R/P 挡（`0x229` V12 雷达 / `0x678` V13-V14 视觉）；详情页含 `要求驾驶员安全带`（默认开）、`旁路刹车安全门`（默认关）、`协议模式`、`最大速度(0–8 km/h)/冷却` 与 4 种触发方式。 |

#### 2. `0x331` EAP/FSD 解锁与防重启（不用 EAP 保持关闭即可）

| 开关 / 选项 | 默认值 | 功能说明与安全前提 |
| --- | :---: | --- |
| **0x331 增强配置恢复** | **关** | **总前提开关**。开启后才向 CHASSIS 总线改写 `0x331` 解锁 EAP/FSD 配置；**保持关闭则零 `0x331` 注入、无车机重启，且所有免 EAP 独立功能（安全带、免接管、连续 AP、SmartShift、灯光、预热、车控等）全部正常运行**。 |
| **0x331 补丁模式** | `0x1B FSD` | 可选 `0x1B FSD`（3+3）、`0x12 EAP`（2+2）、`low3=3`、`low3=2`；切换后自动同步更新 NVS 冷启动缓存（兼容 DLC 6/8）。 |
| **0x331 防重启** | 开（受上方前提门控） | 配合「增强配置恢复」使用：缓存 `0x331` 并在冷上电/唤醒时抢先压制车机采样窗；上方恢复开关关闭时本项自动静默。 |
| **冷启动 / 唤醒压制策略** | 开机立即高频压制 | 4 选 1：`关闭（仅原车双帧跟发）` / `收到首帧双发 1 次` / `收到首帧高频压制` / `开机立即高频压制（推荐）`。 |
| **60 秒三段阶梯长尾兜底** | 开 | `0–2.5 s @ 50Hz → 2.5–12 s @ 20Hz → 12–60 s @ 10Hz` 兜底慢启动车机，挂 D/R/N 挡即停；关闭则 12 秒结束。 |
| **0x331 独立静默唤醒触发** | 开 | `0x331` 自身静默 ≥15 秒后再现即重开压制窗，防常电哨兵/休眠杂帧导致漏触发。 |
| **行车挡禁止改写 0x331** | 开（强烈推荐） | 挂入 D/R/N 挡后自动锁止全部 `0x331` 写入，杜绝行车途中车机重启。 |
| **P 挡 100ms 周期保活** | 关 | 可选功能（300.12 驻车防重启）：仅 P 挡且车内有人或开门时按 10 Hz 保活 `0x331`，四门全闭且 `0x3A1` 确认座舱无人时自动停发，保障 OBD 正常休眠。 |

#### 3. 红绿灯识别（`0x3FD` TLSSC）

| 开关 / 选项 | 默认值 | 功能说明与安全前提 |
| --- | :---: | --- |
| **红绿灯识别启停解锁** | 关 | 改写 `0x3FD` MUX0 `bit38/39` 解锁红绿灯识别与启停控制（TLSSC，常配合 `0x331` 使用）；关闭时零发包。 |
| **高速门控** | 按需 | 开启后在高速/特定道路条件下限制 `0x3FD` 红绿灯控制注入。 |
| **NOA 激活时屏蔽** | 按需 | NOA 导航辅助驾驶激活期间自动暂停 `0x3FD` 红绿灯控制注入，避免与 NOA 策略冲突。 |

#### 4. 进阶域控（智驾 → 进阶域控，均默认关闭）

| 开关 / 选项 | 默认值 | EAP 依赖 / 互斥 | 功能说明与安全前提 |
| --- | :---: | :---: | --- |
| **DMS 监测抑制** | 关 | **免 EAP** | 抑制车内摄像头（DMS）疲劳/分心提醒（`0x3FD` MUX1 `bit43`）；与 R79 总开关解耦，仅 AP 激活时生效。 |
| **自动变道 ALC（`0x293`）** | 关 | **实验（不依赖 `0x3F8`）** | 位于「自动变道与车道辅助」：标准 AP 下打转向灯触发自动变道（实验性），可选目标总线 `CAN A / CAN B / A + B`。 |
| **无确认变道 / ULC（`0x3F8`）** | 关 / 原厂 | **与 NOA 自动打灯互斥** | 位于「自动变道与车道辅助」：含 `无确认变道 Confirm-Free`（清除 `bit1`，欧规无效）、`生效时机`（AP 激活后 / AP 启动前）、`全路况变道 ALC`、`ULC 全路况标志` 与 `ULC 盲区档位`。 |
| **解除 AP 视觉限速** | 关 | **实验未完全验证** | 位于「视觉限速解除」：AP 激活时改写 `0x3FD` MUX1 `bit49=0`，支持选择注入总线（`Chassis / Body`）。 |
| **启用 R79 注入（`0x3FD`）** | **关** | **非欧规/BAP 建议关闭** | 位于「辅助增强（R79 欧规解锁）」：**R79 独立总开关**，仅欧规/需解锁 R79 转向限制时开启；普通 AP 保持关闭防报错。 |
| **R79 进阶参数**（详情页） | HW3 默认开 | 隶属 R79 | 含 `V12/V13 HW3 适配`（开启保留原厂 `bit47`，老款 HW3 默认开）、`bit18`（STOCK/FORCE 0）、`Mode1 发送等待/重注/延迟`、`R79 AP 控制` 与时序采集导出。 |

### 三、设备页（安全总开关 · 网络与温控 · 抓包与维护）

| 开关 / 选项 | 默认值 | 功能说明与安全前提 |
| --- | :---: | --- |
| **车控总开关** | 开 | 关闭后进入**维修模式（仅 P 挡允许切换）**，一键拦截全部车控 CAN 发包，蓝牙连接与只读车况遥测不受影响。 |
| **车型与线束架构** | Model Y Legacy | 切换 5 套内置车型 Profile，自动匹配总线拓扑、专属 ID 与功能白名单。 |
| **Wi-Fi 上游中继** / **热点与射频** | 关 / `P4-CAN` | 配置手机/路由器 STA 上游联网与 NAPT 共享，或修改板载热点 SSID、密码与后台网段。 |
| **Wi-Fi 空闲自动休眠** + **休眠/上电延迟** | 关 / 5 min / 15 s | 无客户端连接超时后自动关闭热点降温（保留蓝牙，可一键唤醒；ESP32-P4+C6 建议保持关闭以防协处理器休眠断连/重启）；上电延迟启动 Wi-Fi（`0/10/15/30 s`）用于加速冷启动 CAN 就绪。 |
| **Wi-Fi 低发射功率降温（11 dBm）** | 关 | 将热点发射功率降至 `11 dBm`，显著降低车内近距离使用时的芯片发热与功耗。 |
| **行车自动关闭 Wi-Fi（挂挡降温）** | 关 | 挂入 D/R 挡 3 秒后自动关闭热点降温，挂回 P 挡 2 秒后自动恢复热点（改配置后有 10 秒宽限期）。 |
| **服务模式**（详情页） | 按钮触发 | 仅 P 挡可用，单次发送 `0x339` 进入原厂服务模式；内含兼容入口「TLSSC 恢复」。 |
| **独立抓包（只读 CAN 监听）** | 关 | 可独立勾选 `CAN A / CAN B / CAN C`、`仅变化帧`（`dedup=2`）、`实时解码` 与最多 16 个十六进制 ID 白名单，支持二进制直出与 CSV 导出。 |
| **深浅色模式** | 跟随系统 | App 与网页端界面主题切换（`跟随系统 / 浅色 / 深色`）。 |

---

## 车况遥测（只读 CAN RX）

所有遥测信号带时间戳和 `*Seen` 标志；未收到或超时显示 `--`，不填 `0`：

| 分类 | 核心 CAN ID | 监控指标 |
| --- | --- | --- |
| 电池 SOC 与能量 | `0x292`、`0x33A`、`0x352` | 表显 SOC、预估/理想续航、额定能耗、满充/剩余/待充能量、SoH（支持标定 BoL 参考容量） |
| 生涯充放电循环 | `0x3D2`（`BMS_kwhCounters`） | 生涯累计充电/放电 kWh、等效满放循环次数与充放比 |
| 高压母线与电芯 | `0x132`、`0x332` | 高压电压、电流、充/放电功率（kW）；电池最高/最低/均温、30/60 min 曲线、单体压差（mV） |
| 12V / 16V 低压与 DCDC | `0x2B4`（`PCS_dcdcStatus`） | 低压电压、DCDC 电流（A）与功率（W），自动区分 16V 锂电 / 12V 铅酸并设告警阈值（`<13.8 V` / `<12.2 V`） |
| 热管理与电机定子 | `0x312`、`0x376`、`0x315`、`0x2E5`、`0x266` | 散热功率、冷却液流量、进液目标温度；前后电机定子温度与加热功率 |
| 胎压、充电与域控 | `0x219`、`0x204`、`0x333`、`0x257`、`0x353`、`0x5E9`、`0x3FC`、`0x102`/`0x103`/`0x2E1`/`0x3F5` | 四轮胎压与胎温（`<2.50 bar` 告警）、AC 充电功率/限流/终止 SOC、0–60/0–100 计时、车机与智驾芯片温度、门盖与灯光 |

---

## 三路 CAN 抓包与二进制导出

代码位于 `feifan_capture.h` 与 `web_api.h`：

- **最高 16 MB PSRAM 环形缓冲（`1,048,576` 帧）**：预留至少 6 MB PSRAM 给系统，按剩余空间分档自动降级分配（`16M → 12M → 8M → 4M → 2M → 1M → 512K → 256K → 内部 RAM 2048`）。
- **过滤与三级去重**：三路总线独立勾选，支持最多 16 个十六进制 ID 白名单；`dedup=0`（关）、`dedup=1`（全 8B 比对）、`dedup=2`（「仅变化帧」默认启用，`DLC ≥ 7` 忽略末尾计数器与校验字节）。
- **高速二进制流式导出**：`/api/capture/export.bin?pause=1` 以 16 B/帧（`P4CB` 头 + 原始结构体）开启 `TCP_NODELAY` 直出，体积比 CSV 小约 70%；Android / iOS 原生壳（Shell 24）与网页端本地转 CSV。

---

## 硬件引脚映射与接线防呆

### 开发板与编译环境

| 项目 | 参数 |
| --- | --- |
| 开发板 | Waveshare ESP32-P4-WIFI6（ESP32-P4 + ESP32-C6，32 MB Flash / 32 MB PSRAM，v3.2） |
| Arduino-ESP32 核心 | **锁定 `3.3.12`**（`3.3.13` 的 TWAI 驱动有兼容问题，不要升级） |
| 编译 FQBN | `esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,PartitionScheme=app5M_fat24M_32MB,PSRAM=enabled,USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio` |
| 默认热点与后台 | SSID `P4-CAN` / 密码 `12345678` / 网页 `http://192.168.4.1`（可选切 `100.100.1.1`） |
| BLE GATT 服务 | `5043414e-0001-…`（`CMD` 0002 / `RSP` 0003 / `OTA` 0004 / `INFO` 0005） |

### 默认 GPIO 引脚与实车独占指纹（`pin_config.h` / `p4_can.h`）

| 通道 / 接口 | TX / 信号引脚 | RX / 辅助引脚 | 说明与实车独占指纹 |
| --- | --- | --- | --- |
| **CAN 1（BODY）** | `GPIO 20` | `GPIO 21` | 车身总线（500 kbit/s，独占指纹 `0x243` / `0x343` / `0x332`） |
| **CAN 2（CHASSIS）** | `GPIO 22` | `GPIO 23` | 底盘总线（500 kbit/s，独占指纹 `0x3FC` / `0x499`） |
| **CAN 3（PARTY）** | `GPIO 26` | `GPIO 27` | PARTY 总线（500 kbit/s，独占指纹 `0x370` / `0x38E`） |
| **ESP-Hosted SDIO（C6）** | `CLK 18` / `CMD 19` | `D0–D3: 14, 15, 16, 17` / `RST 54` / `BOOT 6` | P4 ↔ C6 无线协处理器接口（不可复用为 CAN） |

- **上车前 80 µs 显性回读自检**：仅接 USB 未插车时查线头短路、总线拉低或引脚错误，收到实车报文后自动隐藏按钮。
- **错接零发包熔断**：上车后若检测到线束接反（如 BODY 与 CHASSIS 互换），自动熔断全部发包并在 App 顶栏高亮告警；未选车型或停驱动时将 CAN TX 拉高为隐性电平，防止悬空拉低总线。

---

## 刷机与 App 安装

### 1. 固件烧录
- **首次 USB 线刷 / 救砖**（含引导与分区表的 `FULLFLASH.merged.bin`）：
  ```bash
  esptool.py --chip esp32p4 -p COMx -b 460800 write_flash 0x0 P4CAN-Link.C6.zh-CN.FULLFLASH.v3.5.1.merged.bin
  ```
- **OTA 在线升级**（保留全部 NVS 配置，**仅上传 `.OTA.bin`**）：
  - **App**：`设备 → 固件升级（OTA）`（Wi-Fi 优先，离线自动切 BLE OTA）。
  - **网页**：`http://192.168.4.1` → `设置 → 在线刷机`。
  - 上传至 100% 后等待 **15–25 秒**完成 PSRAM → Flash 写入并重启（期间请勿断电；OTA 期间仅保留 CHASSIS P 挡 `0x331` 应答）。

### 2. App 安装
- 预编译固件与安装包见 [Releases](https://github.com/HalfBilt/P4CAN-Link/releases)。
- **Android**：安装 `.apk`，或在 `apps/android` 运行 `.\gradlew.bat clean assembleRelease`。
- **iOS**：Xcode 打开 `apps/ios/P4CANFusion.xcodeproj` 签名安装，或使用 Sideloadly / AltStore 安装未签名 `.ipa`。

---

## 本地编译与界面热更新

```bash
# 1. 修改网页后台源码后重新生成 index_html.h
python tools/build_dashboard.py --language zh-CN
python tools/build_dashboard.py --language en
node tools/check_dashboard_ui.js

# 2. 同步 apps/app_ui.html 到 Android / iOS / 演示页四份 HTML
python tools/sync_version.py

# 3. 编译中英文 C6 固件（产物输出至 Final-Build/）
./Compile-P4-Variants.ps1
# 或直接运行批处理脚本：Compile-P4-Variants.cmd
```

仅修改前端界面未改动原生壳时，可通过 `python tools/make_ui_update.py --version <新版本号> --min-shell 21 --log "更新说明"` 生成热更新包 `p4-ui-update.json` 实现免重装升级。

---

## HTTP API 与代码目录结构

App 与板载网页共用同一套 REST 接口（完整定义见 `web_api.h`）：

| 模块 | 主要接口 |
| --- | --- |
| 综合状态与车型 | `GET /api/state`、`POST /api/cmd`、`GET /api/profile/status`、`POST /api/profile/select` |
| P 挡车身快捷控制 | `POST /api/body/quick?action=mirror_fold\|mirror_unfold\|glovebox_open\|frunk_open\|trunk_toggle` |
| 灯光 / 雨刮 / 座椅 / 舒适 / 泊车 | `/api/lighting/*`、`/api/ap-wiper/*`、`/api/seat/*`、`/api/comfort/*`、`/api/autopark/*`、`/api/door-hazard/*` |
| 智驾与防重启 | `/api/tlssc-nr/*`（含 `burstMode` / `crMode` / `longTail` / `silentWake` / `driveLock` / `parkBurst`）、`/api/smartshift/*`、`/api/nag/*`、`/api/continuous-ap/*`、`/api/blinkA/*`、`/api/preheat/*`、`/api/pedalmap/*`、`/api/summon*`、`/api/driver-monitoring/*`、`/api/r79/*` |
| 车况遥测 | `GET /api/vehicle/status`、`POST /api/vehicle/reference?kwh=`、`POST /api/vehicle/accel/reset` |
| 设备 / 抓包 / 网络 / OTA | `/api/board/status`、`/api/system/*`、`/api/ble-bridge/stats`、`/api/capture/*`、`/api/wifi/*`、`POST /update`、`GET /api/ota/status` |

```text
P4CAN-Fusion/
├── P4CAN-Link.ino                 # 主入口、CAN-First 冷启动调度、零延迟首帧抢发与 OTA 看门狗
├── pin_config.h / vehicle_profile.h
├── can_runtime.h / can_core.h     # 三路 TWAI 驱动、观察器分发与七重安全门控
├── tlssc_norestart.h              # 0x331 三段阶梯防重启、独立静默唤醒与回声过滤
├── ultra_fast_boot.h              # 单次 CRC32 快启快照（v2）
├── ultra_storage_guard.h          # NVS 并发写入保护与维护/OTA 互斥
├── ultra_recovery.h               # 总线 Bus-Off 退避自愈
├── ultra_wifi_sleep.h             # Wi-Fi 空闲休眠、挂挡降温、10s 宽限与总线静默唤醒
├── web_api.h                      # HTTP REST 接口、二进制抓包流式导出与 Wi-Fi OTA
├── p4_ble_bridge.h                # BLE GATT 隧道、OTA 广播协调、幽灵连接自愈与 BLE OTA
├── p4_uplink.h / p4_network.h     # Wi-Fi AP/STA 中继与 NAPT
├── vehicle_logic.h / ap_wiper_suppress.h / summon_range_unlock.h
├── autopark_assist.h / body_quick_ctrl.h / reading_light_macro.h / door_hazard.h / feifan_capture.h
├── lighting/ / comfort/ / automatic_shift/ / seat_control.h
├── vehicle_telemetry.h / board_diag.h / module_switch.h
├── dashboard_source.html / zh-CN/ / index_html.h
├── apps/                          # app_ui.html 主源、Android / iOS 原生壳（Shell 24）
└── ota/ / docs/ / tools/ / tests/
```

---

## 常见问题

1. **上车仍然偶发车机重启**
   - 优先确认供电方式：若接手套箱/扶手箱 USB，特斯拉休眠断电后唤醒延迟给电可能导致板子晚于车机上线；改接 12V 常电降压模块效果提升最明显。
   - 在 App「智驾 → 防重启」确认已开启：**0x331 增强配置恢复** + **0x331 防重启** + **开机立即高频压制** + **60 秒三段阶梯长尾兜底** + **0x331 独立静默唤醒触发** + **行车挡禁止改写**。
2. **抓包导出慢或体积太大**
   - 手机直连 `P4-CAN` 热点并使用最新版 App（走 `/api/capture/export.bin` 二进制直出）；查特定功能时勾选「仅变化帧」（`dedup=2`）并填 ID 白名单。
3. **装了新版 App 还是旧界面**
   - 之前导入的高版本热更新包会覆盖内置界面，到 `设备 → App 与界面热更新` 点「恢复内置界面」。
4. **开关点不动，总览提示维修模式**
   - 挂 P 挡后，到 `设备 → 总线防呆与硬件诊断` 重新打开「车控总开关」。
5. **OTA 到 100% 卡住或编译报 TWAI 错误**
   - OTA 只能上传 `.OTA.bin`（不要传 `FULLFLASH.merged.bin`），100% 后等 15–25 秒自动重启；本地编译请锁定 Arduino-ESP32 `3.3.12`。

---

## 致谢

完整上游出处与开源许可清单见 [THIRD_PARTY.md](THIRD_PARTY.md)：

- **VictorHall6055 / P4can-universal-noreboot-plus**、**CARyanChan / P4can-universal-noreboot**、**06066060606060 / P4can-universal-unlock**：固件基线与多车型通用框架
- **Xingheee**（`p4can-bluetooth-v4-hybrid` / `p4can-bluetooth-wifi-hybrid` / `p4can-companion-no-reboot`）：Wi-Fi + BLE 双通道与原生直下导出架构参考
- **baicyber**（`P4can-No-Reboot` / `P4can-Bluetooth`）：`0x331` 缓存回放、蓝牙桥与 JSON 界面热更新思路
- **Kaiser-DMr**（`p4can-companion` / `p4can-firmware-ban-reboot-fix`）：座椅控制、开门双闪、车控总开关与高速抓包参考
- **kl79613 / P4Can-automatic-shifting**（MIT）：SmartShift 自动换挡引擎
- **lipanlp / Tesla-P4CAN-Ultra**（GPL-3.0）：电池健康、芯片温控、RTC 黑匣子、快启快照与存储保护参考
- **dalathegreat / Battery-Emulator**、**joshwardell / Model3CAN**、**commaai / opendbc**：CAN 信号核对

本项目与 Tesla, Inc. 无关联；Tesla、Model 3、Model Y、Autopilot、FSD 为 Tesla, Inc. 注册商标。
