# P4CAN Link（2022 款 Model Y 正式稳定版）

面向 **2022 款特斯拉 Model Y（Model Y Legacy，HW3，实体怀挡/转向拨杆）** 深度定制的 ESP32-P4 + ESP32-C6 车载三路 CAN 扩展固件、内嵌网页后台与 Android / iOS 双通道手机 App。

| 项目 | 当前稳定版信息 |
| --- | --- |
| **正式版本** | App `v3.2.1`（Shell `23` / 内置界面 `v30210` 正式版） / 固件 `v3.2.1-Link` |
| **适用车型** | **2022 款 Model Y Legacy**（Profile 3，HW3，实体拨杆，热泵，三路 CAN：`BODY` / `CHASSIS` / `PARTY`） |
| **硬件平台** | ESP32-P4 + ESP32-C6（ESP-Hosted over SDIO，32 MB Flash，PSRAM，v3.2 板卡） |
| **通信方式** | **蓝牙 BLE + Wi-Fi 智能双通道**（Wi-Fi 优先直连，离线毫秒级回退蓝牙隧道；文件导出走原生后台直下） |
| **项目地址** | https://github.com/HalfBilt/P4CAN-Link |
| **开源协议** | GPL-3.0-or-later，详见 [LICENSE](LICENSE) 与 [THIRD_PARTY.md](THIRD_PARTY.md) |

> **安全提示**：本项目仅用于封闭场地和台架测试。所有涉及灯光、座椅、换挡、辅助驾驶提示、安全带及泊车的功能均会向车辆 CAN 总线发送报文并影响实车状态；使用前请确认周边环境安全、遵守当地道路交通法规，并随时准备人工接管。使用本项目所产生的一切风险由使用者自行承担。

---

## 最新版本更新摘要（App v3.2.1 / 固件 v3.2.1-Link）

- **HW4（AI4）自动识别保护与车型兼容性矩阵（`vehicle_telemetry.h`）**：复用 `preheatTripId == PREHEAT_TRIP_347` 识别 HW4 车辆，`/api/vehicle/status` 新增 `hw4Detected` / `statorTemp315Supported`；识别到 HW4 时自动屏蔽 `0x315` 后电机定子温度解码（该帧在 HW4 上定义不同），App 车况页明确显示「HW4 不支持」并更新卡片副标题，避免误显异常温度。新增「车型与硬件兼容性矩阵」章节，列出五车型 Profile 与 2024 款 HW4 实车验证建议。
- **界面与版本**：内置与在线热更新界面 `v30210`（`minShell=21`），四份 HTML 哈希一致（`cdbcd588…ff19`）；App `3.2.1 / 30210 / Shell 23`，固件 `v3.2.1-Link`。
- **热更新多源自动回退（Shell 23，沿用）**：Android / iOS 原生壳依次尝试 GitHub Raw → `fastly.jsdelivr.net` CDN → Release 资产，单源连接超时 8 s，解决国内手机网络下 `raw.githubusercontent.com` 不可达导致「检索不到热更新」的问题；自动与手动检查均兼容自定义更新源。
- **Apple HIG + Liquid Glass 视觉重构与自动深浅色切换（沿用）**：App 与中英文网页后台统一 iOS / Apple HIG 层级（仅悬浮功能层使用磨砂玻璃，内容卡片保持高对比实底），自动跟随系统浅色/深色并补齐无障碍适配；`tools/update_readme_screenshots.py --dark` 一键刷新浅/深两套 README 预览图。
- **固件 v3.2.1-Link 主要能力（含 v3.1.9 沿用）**：
- **极速冷启动重排（`P4CAN-Link.ino`）**：仅先加载 `serviceSettingsLoad` + `tlssNrLoad` 两项轻量 NVS 配置就初始化三路 CAN、启动 CAN 收发任务与最高优先级 `tlsscNrTask`（prio 4）抢占 `0x331`，其余 20+ 项配置后移至 CAN 上线之后，压缩手套箱供电冷上电抢占总线耗时。
- **P 挡一键车身快捷控制（`body_quick_ctrl.h`）**：新增 `GET/POST /api/body/quick`，仅实现经 `Model3CAN.dbc` 验证的 `0x273 UI_mirrorFoldRequest`（折叠 / 展开后视镜）；严格仅 P 挡静止（≤0.5 km/h）发送 3 帧 80 ms 脉冲 + 1 帧释放，1.5 s 冷却，遵循 `0x331` 优先级让行；手套箱/后备箱/充电口盖位定义待实车抓包确认后再接入，不猜测写入。
- **Wi-Fi 延迟启动与 BLE 按需唤醒**：新增上电延迟启动热点（默认 15 s、0–60 s 可配 `bootDelaySec`），为 `0x331` 抢占让出窗口；BLE 新增 `wifi wake` / `wifi sleep` 与 `/api/wifi/sleep?wake=1`，App 设备页新增「唤醒热点」按钮；冷启动前 30 s 快广播（40–60 ms）上车秒连，之后自动降频至 160–200 ms。
- **Cold Boot NVS 写入保护（`board_diag.h`）**：正常冷上电仅保留本次启动记录于 RAM，异常复位或首次无记录才落盘 NVS，避免手套箱反复断电擦写 Flash 与断电瞬间写坏 NVS。
- **电机与定子加热只读遥测（`vehicle_telemetry.h`）**：新增 `0x376 / 0x315` 前后电机定子温度与 `0x2E5 / 0x266` 前后定子加热功率解码，输出至 `/api/vehicle/status`，App 车况页新增「电机与定子加热（只读）」卡片；新增 **HW4（`0x347`）自动识别保护**（输出 `hw4Detected` / `statorTemp315Supported`，识别到 HW4 车辆时自动屏蔽 `0x315` 后电机定子温度解码并在 App 明确标注，避免误显异常温度）。
- **C6 单射频与 SDIO 争抢根治（v3.1.8-Link 固件）**：
  - `p4_network.h` 将 2.4 GHz AP 发射功率限制至 **15 dBm**（`esp_wifi_set_max_tx_power(60)`），降低近距离峰值电流与发热，避免大包下发时 C6 欠压假死或压死 BLE 射频；
  - `web_api.h` 新增 `p4SendPacedProgmem()`，首页 / 图标 / 字体以 **4 KB 分片 + 2 ms 让出**节拍发送，并带 `ETag / 304` 缓存；传输期间通过 `p4WifiLargeTxActive` 冻结 STA 轮询、BLE 巡检与 WebServer 看门狗，避免 Core 0/1 争抢 ESP-Hosted SDIO；
  - WebServer 看门狗移除跨任务 `select()` 探测（LWIP 竞态），改为仅硬超时（常规 18 s / 长导出 45 s）回收；BLE 广播自愈修正 v3.1.7 的重复 `addServiceUUID()` 与跨任务 `ble_gap_conn_find()` 缺陷，巡检降至 5 s；
  - `P4CAN-Link.ino` 新增 `webBeat` 连续 25 s 无推进时安全重启自愈；`p4_uplink.h` 仅在开中继时每 5 s 刷新信道；`httpOtaUpload` 修正 `otaInProgress` 释放时机与 `otaTotal` 赋值顺序。
- **BLE 广播存活与幽灵连接自愈（`p4_ble_bridge.h`，v3.1.7）**：
  - 首选连接间隔由 `7.5–22.5 ms` 调整为 **20–50 ms**（`0x10–0x28`），适配 ESP32-C6 Wi-Fi/BLE 单射频共存，显著降低监督超时掉线；
  - 链路断开后 **延迟 250 ms** 重开广播，避开 ESP-Hosted 尚未释放连接句柄导致的 `EBUSY` 永久失联；
  - 每 2.5 秒巡检广播状态与 NimBLE 连接句柄，连续 2 次幽灵连接触发 `p4BleOnLinkDown()` 自愈，广播意外停止自动重启；`/api/ble-bridge/stats` 新增 `advActive` / `advKicks` / `ghostResets`。
- **开门双闪全车无人兜底关闭 + 舒适回显避让（`door_hazard.h` / `comfort/comfort_runtime.h`）**：
  - 新增 `0x3C3`（副驾占位）、`0x3A1`（主驾在位 / 后排占位 hint）与 `0x3C2` 主驾占位观测；**全车无人 + 全门关闭 ≥1.2 s + 非车主手动按按钮开启 + 近期开过门**时强制闭环关双闪，避免残留 `bit3=1` 回声导致关门后双闪长亮；
  - 发送窗 `60→90 ms`、按下释放 `80→100 ms`（跨完整 100 ms 采样周期）、自按下回声保护 `650→1000 ms`；仅在 `0x331` 实际占锁瞬间让行，不再被驻车 20 Hz 预让路窗截断脉冲；
  - 安全带回显改写 `0x3C2` 时主动检测双闪脉冲/回显忙状态并让路，避免两套模块争抢 `0x3C2`。
- **Apple HIG + Liquid Glass 视觉重构与自动深浅色切换**：App 与中英文网页后台统一采用 iOS / Apple HIG 视觉层级（仅顶栏、悬浮底栏、抽屉、弹窗与 Toast 等悬浮功能层使用 Liquid Glass 磨砂，内容卡片保持高对比实底），完整自动跟随系统浅色/深色外观（`prefers-color-scheme: dark`，正文与强调色对比度均达 WCAG AA ≥ 4.5:1），并补齐减弱动态效果、降低透明度与增强对比度无障碍适配；将「爆闪参数设置」与「热管理 · 冷却液回路」默认收起，同时新增 `tools/update_readme_screenshots.py` 一键刷新 README 预览截图。

### 近期重要版本能力（v3.1.4 – v3.1.6）

- **自动泊车辅助（`autopark_assist.h`，v3.1.6 新增，仅标准 3/Y）**：
  - **自动泊车免安全带检测**（NVS 持久化，默认关闭）：仅 `0x399` 泊车就绪/泊车中且 ≤15 km/h 时改写 BODY `0x30A / 0x3A1 / 0x3C2` 主驾安全带回显，退出泊车或关闭开关后 3 轮原厂帧无阻塞恢复；
  - **离车泊入 · 实验模式**（仅 RAM、重启必关、120 s 自动撤防）：通过 `0x293` 发起泊入/紧急中止（ABORT=7），5 帧回显改写并对 `0x3C2 / 0x102` 在 +15 ms 半周期加固，泊车完成/中止/超时后 3 轮原厂帧恢复，保障离车自动落锁与升窗。
- **CAN-First 冷启动（v3.1.6）**：移除 400 ms 固定延迟，C6 SDIO / Wi-Fi 初始化后移至 CAN 与 `0x331` 防重启任务上线之后，冷上电 <120 ms 抢占总线；`0x331` 新增驻车未补丁期 20 Hz 护航与 `bootCanReadyMs` / `parkedFast` 诊断字段。
- **TPMS 实车解析修正（v3.1.6）**：`0x219` 限定 `P4_BODY` 且 `dlc>=6`，MUX 5 解析四轮实时胎压、MUX 0..3 解析单轮胎温、MUX 4 目标胎压不覆盖实时值，过滤 Bus B 上 3 字节无关帧。
- **远光爆闪参数可调（v3.1.6）**：移除长拉第 4 步与固定 30 s 上限；拉动次数（2–5 次）、半周期（40–300 ms）、自动停止时长（0 / 5–120 s）均持久化 NVS，App 可分段或自定义设置。
- **空调自动干燥防误触发（v3.1.6）**：严格每趟行车最多自动触发 1 次（须先挂离 P 挡行车 + 主驾开门离车）；制冷潮湿阈值 30 s→2 min、静置 15→30 s、冷却 60 s→30 min、关机帧 3→5 帧，并支持非运行态强制关机帧。
- **召唤解锁防 BUS_OFF（v3.1.6）**：`0x3DB` 自回显去重、最小发包间隔 20 ms、连续 3 次发送失败 250 ms 退避，仅在 `0x331` 实际占锁瞬间让行。
- **4 项 P0 稳定性补丁（v3.1.4）**：自动变道防抢盘（`0x399` + `0x370`，`skipLaneChange` 统计）、WebServer 跨核看门狗与低内存 `503` 守卫（`GET /api/system/heap`）、`0x331` 12V 常电休眠唤醒防拉起、Wi-Fi 空闲自动休眠（`GET/POST /api/wifi/sleep`）。
- **原生直下文件导出（v3.1.2）**：抓包 CSV 与运行日志改由原生后台线程直下文件（Wi-Fi 优先、BLE 下 120 行/片小片兜底），不再经 WebView JS 分片 + Base64 跨桥往返，解决导出卡死。
- **双通道架构与视觉同步**：蓝牙 BLE + Wi-Fi 智能双通道（参考 `Xingheee` 双通道与视觉体系，详见 [THIRD_PARTY.md](THIRD_PARTY.md)）；`apps/app_ui.html` 已同步至 Android / iOS / Demo 三端。

---

## 在线演示与界面预览

- **在线演示**：https://halfbilt.github.io/P4CAN-Link/demo/ （内置模拟数据，无需连接板卡即可体验完整 5-Tab App 界面与网页后台）
- **本地预览**：直接用浏览器打开 `apps/app_ui.html?demo=1`，或运行 `python tools/build_demo.py` 生成 `docs/demo/index.html`

| 总览 | 车控 | 座椅 | 车况 |
| :---: | :---: | :---: | :---: |
| <img src="docs/img/app-home.jpg" width="210"> | <img src="docs/img/app-control.jpg" width="210"> | <img src="docs/img/app-seat.jpg" width="210"> | <img src="docs/img/app-car.jpg" width="210"> |
| **智驾** | **设备** | **网页 · 系统设置** | **网页 · 在线刷机** |
| <img src="docs/img/app-auto.jpg" width="210"> | <img src="docs/img/app-device.jpg" width="210"> | <img src="docs/img/web-settings.jpg" width="210"> | <img src="docs/img/web-ota.jpg" width="210"> |

---

## 1. 设计理念与稳定版定位

本分支面向 **2022 款 Model Y Legacy** 车主打造，设计目标只有三条：

1. **零虚构按钮、零伪遥测**：界面上每一个开关、参数和遥测数值都 100% 绑定板端真实 `/api/*` 固件接口；舒适开关等支持乐观更新，失败自动回滚并提示真实错误原因。
2. **命名清晰、无歧义**：`v3.1.0` 对照固件底层逻辑与上游来源（`vehicle_logic.h`、`web_api.h`）重新审计了全部功能名称与二级说明，统一使用特斯拉与 P4CAN 社区直观术语，避免混淆。
3. **专注 2022 款 Model Y 稳定运行（`P4_MY22_LEAN`）**：
   - 首次上电（无 NVS 配置时）自动初始化为 `Model Y Legacy`（Profile 3、三路标准拓扑、实体拨杆），开箱即用；
   - 裁剪不适用于 2022 款国内车型的冗余注入（如焕新版专属协议、国家/地图覆写、EU ISA 限速音抑制、FSD 可视化覆写、氛围灯与仪表盘），降低 CAN 中断与内存开销；
   - 保留 2022 款实用且稳定的全部核心能力（含主/副驾座椅四轴手动记忆、副驾自动便利进出与主驾四向腰托）。

### 1.1 车型与硬件兼容性矩阵

固件底层保留 P4-CAN Universal 五车型框架（`vehicle_profile.h`），需搭配 ESP32-P4 + C6 三路 CAN 板卡及对应车型线束使用：

| 车型 / 年款 | 内置 Profile | 总线拓扑 | 兼容状态 | 说明与注意事项 |
| :--- | :--- | :--- | :---: | :--- |
| **Model Y Legacy（2021–2024初，HW3）** | `Model Y Legacy`（默认） | `BODY + CHASSIS + PARTY` | **原生支持** | 本分支主力验证车型，首次上电默认自动匹配，开箱即用。 |
| **Model Y Legacy（2024.02+，HW4 / AI4）** | `Model Y Legacy`（默认） | `BODY + CHASSIS + PARTY` | **大部分支持（部分需实车确认）** | 电池预热已原生识别 `0x347` + `0x3A1`；`vehicle_telemetry.h` 已自动识别 HW4 并屏蔽 `0x315` 后电机定子温度避免误显。**请勿开启 R79 HW3 路线**；TSL9 如 `Body 0x39B` 无效请切至 `Chassis 0x399` 或方向盘扭矩模式；`0x331` 免重启、`0x273` 后视镜折叠与自动泊车辅助请原地逐项实测。 |
| **Model 3 Legacy（2019–2023，实体拨杆）** | `Model 3 Legacy` | `BODY + CHASSIS + PARTY` | **高度兼容** | 首次上电需在「切换车型配置」中改为 `Model 3 Legacy`；注意本分支屏蔽了副驾腰托（早期 20–21 款带副驾腰托的车型无此项）。 |
| **Model 3 Highland / Model Y Juniper（焕新版）** | `Model 3 Highland` / `Model Y Juniper` | `BODY + CHASSIS + PARTY` | **基础兼容** | 需使用对应焕新版线束，并**先切换车型配置再开启写入功能**；自动走 `0x399` 路由并屏蔽 `0x39B` / R79 HW3。 |
| **Model Y L** | `Model Y L` | `VEHICLE + BODY + PARTY` | **有限兼容** | 代码自动禁用 `0x331` TLSSC、自动泊车辅助与车身快捷控制，仅支持通用智驾与预热功能。 |
| **Model S / Model X** | 无 | — | **不支持** | CAN 总线拓扑与报文协议体系不同。 |

> **2024 款 Model Y（HW4）实车验证建议**：① 首次装车先保持所有写入功能关闭（或开启维护总闸），在车况页确认车速、挡位、SOC、胎压正常刷新；② 确认预热页自动识别出 `0x347` 且车况页后电机定子温度显示「HW4 不支持」；③ 逐项测试 `0x273` 后视镜折叠、电池预热及 AP 防打盹（优先扭矩模式，再测 TSL9 路由），切勿一次性开启全部智驾写入开关。

---

## 2. 功能总览（App 5-Tab 架构）

App 与网页后台共用同一套板端 API，手机端采用原生 WebView 壳 + 5-Tab 结构：

### 2.1 总览（Home）
- **实车状态卡**：珍珠白 2022 款 Model Y 视觉展示、实时电量 SOC 进度条与预估续航（由 `0x33A UI_Range` 英里按 `1.60934 km/mi` 换算为 `km×10`）、当前挡位、车外温度、电池均温。
- **辅助驾驶实时行车状态卡 & 智驾总览**：顶部实时显示 AP 阶段徽章、动态行车提示，以及当前路段（`0x238`）、变道状态（`0x399`）、方向盘扭矩（`0x370`）；下方一眼查看 AP 状态、脱手监测、AP 防打盹（变道时自动提示「变道暂停」）、NOA 打灯、TLSSC、全路况变道、无限召唤、R79 解锁及最近发包状态，点击直达对应设置。
- **三路 CAN 总线实时监控**：实时展示 `BODY` / `CHASSIS` / `PARTY` 在线状态、收发帧计数与错误状态。
- **自定义快捷控制**：支持自由编辑常用开关与一键动作（AP 防打盹、连续 AP、自动换挡、NOA 自动打灯、TLSSC 免重启、无限距离召唤、摄像头防分心、开门自动双闪、车门键取消变道、AP 强制远光、远光爆闪、动态刹车灯、喇叭联动远光、倒车后雾灯、后雾灯 20 闪、电池预热、AP 动能回收、副驾有人位/无人位召回）。
- **板卡温控与中继入口**：显示 Wi-Fi 上游中继状态、蓝牙广播自愈统计与 ESP32-P4 芯片温度。

### 2.2 车控（Control）
分为 **灯光与车门**、**座椅**、**动力与温控** 三个子面板：

- **灯光与车门**：
  - **远光爆闪**：即时启停开关 + 拨杆手势（3 s 内左拨杆连拉 2–5 次，默认 3 次启停，运行中再拉 1 次停止）；展开「爆闪参数设置」可配置半周期（40–300 ms，预设 50/70/100/150 ms）、拨杆次数（2–5 次）与自动停止时长（0 不限 / 5–120 s），参数持久化至 NVS。
  - 后雾灯 20 闪（一键触发，后车防跟车提醒）、AP 强制远光、喇叭联动远光（读取 `0x3C2` 喇叭：轻按快闪 2 次，长按连闪，松手即停）
  - 动态刹车灯（关闭 / 轻刹 / 深刹）、后雾灯领航模式（关闭 / 手动+20闪 / 领航闪烁 / 领航常亮）、倒车后雾灯照明
  - **开门自动双闪**：支持单独勾选左前/右前/左后/右后车门及最短闪烁时长，车主手动操作立即让权；全车无人 + 全门关闭兜底熄灭，关闭后不再常亮
  - **车门键取消自动变道**：按下主驾开门键时取消本次 NOA 自动变道
- **座椅**：
  - 支持主驾 / 副驾切换，实时显示传感器占位、安全带与四轴位置坐标（`0x4E2` / `0x4E3`）
  - 四轴长按微调（前后导轨、靠背角度、整体高度、坐垫倾角），松手即停，检测到原车实体按键立刻让行
  - 主驾 **四向腰托** 调节（上 / 下 / 顶出 / 收回；2022 款 Model Y 副驾无腰托，界面与固件均隐藏并拒绝副驾腰托指令）
  - 两档位置记忆（有人位 / 无人位保存与一键召回）+ 副驾自动便利进出（P 挡系安全带进有人位，离座解带 1.5s 退回无人位）
- **动力与温控**：
  - 加速踏板映射（原厂 / 舒适 / 运动 / 性能）
  - **AP 期间动能回收**（在 AP/NOA 期间自动切换 `标准 / 减弱 / 最小` 动能回收强度）
  - 主动电池预热（20.0 ~ 50.0°C 目标温度设定，实时查看定子加热功率与冷却液流量）
  - **热管理 · 冷却液回路**（高级折叠面板，默认收起）：复刻 Tesla Service Thermal 深色面板的实时回路 SVG，展示 Octovalve 八通阀、双泵、电池/座舱回路与温度/流量
  - **舒适辅助**（`/api/comfort/*`）：
    - **分座位安全带提醒抑制**：总开关 + 主驾 / 副驾 / 后排左 / 后排中 / 后排右五个座位独立勾选（bit `1/2/4/8/16`，默认关闭）。仅对勾选座位回显改写原车安全带回读帧（`0x3C2` / `0x3C3` / `0x31A` / `0x3A1`），占位与其它开关位保持不变；与原车双闪脉冲冲突时主动让路。
    - **空调自动干燥**：连续/累计制冷 ≥2 min 后，在 P 挡、车速 0、四门关闭、主驾开门离车且静置 30 s 后触发；严格每趟行车最多自动 1 次，两次自动干燥间隔 ≥30 min，SOC <20% 跳过，运行 1–15 分钟、风量 1–7 档可设，支持 P 挡下手动「立即干燥 / 停止」，结束/停止发送 5 帧关机帧。
  - **自动泊车辅助**（`/api/autopark/*`，仅标准 3/Y，Model YL 自动禁用）：
    - **自动泊车免安全带检测**（NVS 持久化，默认关闭）：仅 `0x399` 泊车就绪/泊车中且 ≤15 km/h 时改写 BODY `0x30A / 0x3A1 / 0x3C2` 主驾安全带回显，退出泊车或关闭开关后 3 轮原厂帧恢复。
    - **离车泊入 · 实验模式**（高级折叠面板，仅本会话 RAM、重启必关、120 s 自动撤防）：布防后可下发开始泊入 / 紧急中止（`0x293`），5 帧回显改写 + `0x3C2 / 0x102` +15 ms 半周期加固，完成后 3 轮原厂帧恢复，确保离车自动落锁与升窗正常。**仅限私有空旷场地，全程车外观察并随时准备紧急中止。**

### 2.3 智驾（Auto）
分为 **常用智驾**、**召唤与红绿灯**、**进阶策略** 三个子面板：
- **常用智驾**：
  - **AP 防打盹（方向盘防提示）**：支持 `A 标准 / B 轻柔 / C 响应 / H 接管` 四种模式；二级页可配置模拟方式（方向盘扭矩 / TSL9 信号，22 款推荐 `Body 0x39B`）、右滚轮辅助、零速暂停及 `Mode H 人工接管参数`；自动变道执行中（`ALC = 9/10`）及完成后 `1500 ms` 居中窗口内自动暂停扭矩注入（`skipLaneChange`）
  - **连续 AP（变道后自动续接）**：支持 `拨杆双击（22 款推荐）` / `滚轮单击` / `滚轮双击`
  - **NOA 自动打灯**：自定义触发延迟（0 ~ 30000 ms）、NOA 稳定时间、取消暂停时长与发包模式
  - **SmartShift 自动换挡**：2022 款三路 CAN 怀挡辅助，支持一键应用平顺预设、刹车开关/滚轮/转向换挡阈值与实时运行状态
- **召唤与红绿灯**：
  - **TLSSC 免重启**：`0x331` 缓存回放机制，每次上电/唤醒开启 90 秒护航窗口（前 3 秒 50 Hz、3–15 秒 20 Hz、15–90 秒 10 Hz）；驻车且原厂 `0x331` 仍未带补丁时维持 20 Hz 护航，防止 MCU 锁存未补丁帧；冷启动阶段已前移至 CAN 就绪之后实现 <120 ms 抢占
  - **TLSSC 红绿灯启停解锁**：解锁红绿灯与停车标志控制（`setTlsscEnabled`）
  - **无限距离召唤**：解除召唤距离限制；`0x3DB` 回显改写新增自回显去重、最小发包间隔与连续失败退避，详情页可查看 `0x309 / 0x3DB` 状态与统计
- **进阶策略**：
  - **车内摄像头监测抑制（DMS）**：抑制 AP 期间车内摄像头分心提醒（`0x3FD` 改写），附 DMS 状态与 DAS 监测明细
  - **自动变道与车道辅助**：ALC / 无确认变道 / ULC 全路况与精准配置
  - **视觉限速解除**：解除 AP 视觉限速约束（`0x3FD bit49`）
  - **R79 欧规解锁（HW3）**：2022 款 HW3 适用，支持 bit18 / Mode1 / AP 控制策略与 R79 时序采集导出
  - **2022 款精简说明**：ISA 提示音抑制、FSD 可视化覆写、国家/地图区域覆写、S3XY 蓝牙按键等模块在 `P4_MY22_LEAN` 固件中被禁用/不生效（对应接口返回 `disabled-in-my22-lean` 或 `removed`），App 与网页端均不展示，避免误操作。

### 2.4 车况（Car）
纯只读 CAN 遥测（不向总线发送控制帧），分为 **日常概览** 与 **深度遥测**：
- **电池状态与温度曲线**：SOC 电量条、预估续航、电池均温、30 分钟 / 1 小时历史温度折线图
- **四轮胎压与胎温**：基于 `0x219` 实车 MUX 解析（`P4_BODY` 且 `dlc>=6`：MUX 5 四轮实时胎压、MUX 0..3 单轮胎温），可视化底盘布局，支持 `bar / kPa` 切换，低于 `2.50 bar` 自动告警高亮
- **高压与热管理实时状态卡**：直接呈现真实 CAN 高压电压/电流/功率、电芯压差与热管理散热/流量状态
- **充电状态**：当前/最大 AC 充电功率、充电限流与终止 SOC（只读 CAN 遥测）
- **深度遥测**：电池健康度 SoH（支持 30~150 kWh 手动 BoL 容量标定）、满充/剩余能量、高压电压/电流/功率、电芯最大压差、额定能耗、理想续航、可用能量 uSOE、热管理散热功率、冷却液流量与目标进水温度

### 2.5 设备（Device）
- **双通道连接管理**：蓝牙雷达扫描（信号强度条 + 上次设备一键重连）与 Wi-Fi 直连 IP 自动跟随/手动探测；蓝牙广播状态与幽灵连接自愈计数可在 `/api/ble-bridge/stats` 查看
- **板子网络设置**：Wi-Fi 上游中继（AP + STA 并发 NAPT，扫描附近 Wi-Fi、网关自愈、DNS 黑白名单过滤）、板载热点/频段设置（支持 `192.168.4.1` / `100.100.1.1` 一键切网段避冲突）与 **Wi-Fi 空闲自动休眠**（3/5/10/30 分钟可选，休眠后保留蓝牙在线）
- **固件与界面更新**：板载固件 OTA（在线检查与本地 `.bin` 刷写，优先高速 Wi-Fi 直连，自动回退蓝牙滑动窗口 OTA）、App 界面 JSON 热更新（启动自动静默检查 + 手动导入）、App 原生壳版本检查
- **安全、诊断与维护**：
  - **车控总开关（维修模式）**：仅 P 挡可关闭，切断全部车控 CAN 发送，保留只读遥测与管理通道，方便进店维保
  - **板卡健康与 RTC 启动黑匣子**：芯片当前/峰值温度、剩余堆内存、复位原因与最近 10 次启动记录
  - **诊断与恢复**：崩溃现场、7 组诊断明细、9 项 JSON/CSV 日志一键导出到手机（原生后台直下，含运行日志 TXT 与抓包 CSV）
  - **运行日志**：记录本次会话连接切换、操作事件与失败详情（最新在前，上限 80 条）
  - **独立 CAN 抓包**：只读监听 `CAN A / B / C`，支持快捷 ID 筛选（`331 / 399 / 249 / 3C2 / 102 / 3A1`）、十六进制 ID 过滤、字节变化高亮、复制 CSV 与原生直下导出 CSV
  - **维护与恢复出厂**：恢复默认设置 / 重置 NVS（保留蓝牙）/ 恢复出厂设置（均二次确认）

---

## 3. 核心架构与稳定性机制

### 3.1 CAN-First 冷启动与蓝牙 + Wi-Fi 智能双通道

```text
冷上电 (0 ms) ──► 仅加载 2 项核心 NVS ──► 3 路 CAN + 0x331 (prio 4) 秒级抢占总线
                                               │
                                               ├──► 冷启动前 30 s BLE 快广播 (40–60 ms) → 自动降频 (160–200 ms)
                                               └──► Wi-Fi 热点延迟启动 (默认 15 s 可配) 或 BLE 指令按需唤醒

                       ┌── Wi-Fi 直连可达 (HTTP, 高速) ────► 板子 Web Server (:80, 4 KB 节拍下发)
手机 App (ble-shim.js) ┤
                       └── Wi-Fi 未唤醒 / 超时毫秒回退 ───► PCAN GATT 蓝牙隧道 ──► 127.0.0.1:80
                                      ▲                      (可发 wifi wake 按需拉起热点)
                                      │ 板子监测 AP/STA IP 变化 + 2.5 s 幽灵连接自愈
                                      │ 经 RSP Notify 推送 "ip ap=... sta=..."
                                      └──────────────────────── p4_ble_bridge.h
```

- **GATT 服务**（`p4_ble_bridge.h`）：Service `5043414e-0001-…`，含 `CMD`（0002 Write）、`RSP`（0003 Notify）、`OTA`（0004 Write Without Response）、`INFO`（0005 Read）。
- **BLE 连接稳定性**：首选连接间隔 `20–50 ms` 适配 C6 单射频共存；断开后延迟 250 ms 重开广播避免 `EBUSY`；2.5 s 周期广播/幽灵连接自愈看门狗（NimBLE 连接句柄校验，连续 2 次失效触发链路重建），统计通过 `/api/ble-bridge/stats` 输出。
- **无蓝牙自动发现**：即使未连蓝牙，Android/iOS 原生壳也会自动扫描当前 Wi-Fi `/24` 网段与默认热点 `192.168.4.1`，命中 `/api/profile/status` 即自动接入。
- **原生直下文件导出**：参考上游 companion 的原生 `downloadData` 模式，抓包 CSV / 日志导出由 Android `netIo` 线程池 / iOS `DispatchQueue.global(.userInitiated)` 直接下载并写文件（Wi-Fi 优先流式写入，BLE 兜底按 120 行/片拉取），不经过 WebView JS 分片与 Base64 跨桥往返，避免界面冻结。
- **两阶段稳定 OTA**：板端优先走 Wi-Fi `POST /update`（PSRAM 缓冲，上传 100% 后约 15–20 秒离线写 Flash 并自动重启）；蓝牙通道采用 16 KB 滑动窗口与断点重传，结果持久化至 NVS `p4ota`，避免重启后状态误报。

### 3.2 CAN 总线并发与防重启保护
- **CAN-First 冷启动**：`P4CAN-Link.ino` 移除 400 ms 固定延时，先加载配置、启动 CAN 接收任务与 `tlsscNr` 最高优先级任务（prio 4），再初始化 C6 SDIO 与 Wi-Fi/Web，使冷上电 <120 ms 抢占总线、压过车机 MCU 首次配置锁存。
- 三路独立 TWAI 接收任务统一进入 `can_runtime.h` 分发，并将遥测/灯光/座椅/舒适/自动泊车观察器接入所有接收路径；所有发送帧经过 `moduleControlDisabled`（维修总闸）与 `canTxBarrierMutex` 仲裁，且带回显过滤。
- **`0x331` 优先护航**：`tlssNrPriorityActive` 原子标志只在 `0x331` 实际占锁发送的瞬间生效；驻车且原厂 `0x331` 仍未带补丁时维持 20 Hz 护航，避免其他模块过早让路导致 `0x3DB` / `0x3C2` 等帧被截断。
- **临界区最小化**：自旋锁内不调用 NVS、日志或阻塞发帧；发帧前非阻塞尝试取锁，避免看门狗触发复位。
- **RTC 黑匣子**（`board_diag.h`）：每 2 秒往 `RTC_NOINIT_ATTR` + CRC32 写入运行面包屑（不损耗 Flash），异常重启后自动归档至 NVS。

---

## 4. 硬件规格与编译环境

| 项目 | 参数 / 要求 |
| --- | --- |
| **硬件平台** | ESP32-P4 + ESP32-C6（ESP-Hosted over SDIO），32 MB Flash，PSRAM，v3.2 板卡 |
| **Arduino-ESP32 版本** | **固定使用 `3.3.12`**（`3.3.13` 的 TWAI 驱动存在兼容问题，请勿升级） |
| **编译 FQBN** | `esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,PartitionScheme=app5M_fat24M_32MB,PSRAM=enabled,USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio` |
| **默认 CAN 引脚** | 见 `pin_config.h`，支持在网页端「抓包与诊断 → CAN GPIO」在线查看与调整 |
| **默认板载热点** | SSID：`P4-CAN` / 密码：`12345678` / 默认 IP：`http://192.168.4.1`（冲突可切 `100.100.1.1`） |

---

## 5. 快速上手指南

### 5.1 刷写固件
1. **首次 USB 线刷（或救砖）**：使用 `FULLFLASH.merged.bin` 整包从 `0x0` 烧录：
   ```bash
   esptool.py --chip esp32p4 -p COMx -b 460800 write_flash 0x0 P4CAN-Link.C6.zh-CN.FULLFLASH.v3.2.1.merged.bin
   ```
2. **已有旧版在线升级（保留全部 NVS 配置）**：
   - **App 升级（推荐）**：打开手机 App → `设备` → `固件升级（OTA）` → 在线检查或选择本地 `ota/P4CAN-Link.C6.zh-CN.OTA.v3.2.1.bin` 刷写（Wi-Fi 直连仅需数秒）。
   - **网页后台升级**：连接热点 `P4-CAN`（密码 `12345678`），浏览器打开 `http://192.168.4.1` → `设置` → `在线刷机` → 上传 `.OTA.bin`。

> **注意**：OTA 在线升级**仅支持 `.OTA.bin` 增量应用包**，请勿上传 `FULLFLASH.merged.bin` 整包（网页端和 App 均会自动校验拦截）。OTA 上传 100% 后等待 15–20 秒离线写 Flash，期间请勿断电。

### 5.2 安装手机 App
- **iOS**：
  - **方式一（源码编译，推荐）**：在 Mac 上用 Xcode 打开 `apps/ios/P4CANFusion.xcodeproj`，选择自己的开发者 Team，执行 `Product → Clean Build Folder`（`Shift + Cmd + K`）后直接 `Run` 到真机。
  - **方式二（IPA 签名）**：下载 Release 中的未签名 `.ipa` 包，使用 Sideloadly / AltStore / 爱思助手等工具签名安装。
- **Android**：直接安装 Release 中的 `.apk`，或在本机 `apps/android` 目录运行 `.\gradlew.bat clean assembleDebug` / `assembleRelease` 编译安装。
- **首次连接**：授予蓝牙和本地网络权限，打开 App 点击「扫描并连接」连接 `P4CAN-Link`；随后可在「设备 → Wi-Fi 上游中继」配置车载/手机热点，之后每次同网段将自动切换 Wi-Fi 高速直连。
- **升级提示**：`p4-ui-update.json` 的 `minShell=21`，原生壳 21/22 均可自动应用界面热更新；如需使用 `downloadAndSave` 原生直下导出，请安装 Shell ≥20 的 App 壳。完整安装包与固件见 [Releases](https://github.com/HalfBilt/P4CAN-Link/releases)。

---

## 6. 开发者本地构建与发布

### 6.1 固件与网页后台构建
```bash
# 1. 重新打包中英文内嵌网页（生成 index_html.h）并做 UI 语法校验
python tools/build_dashboard.py --language zh-CN
python tools/build_dashboard.py --language en
node tools/check_dashboard_ui.js

# 2. 编译中英文 C6 固件（同时输出 OTA 包与 FULLFLASH 整包到 Final-Build/）
./Compile-P4-Variants.ps1
# 或直接调用 Python 构建脚本：
python tools/build_release.py --cli <path-to-arduino-cli.exe> --hosted C6 --languages zh-CN en
```

### 6.2 App 界面修改与免重装热更新发布（推荐工作流）
日常仅修改界面、增减开关或对接已存在的固件接口时，**无需重新编译 APK / IPA**，仅通过 JSON 热更新即可双端生效：
1. 修改 `apps/app_ui.html`，并同步复制到 `apps/android/app/src/main/assets/index.html`、`apps/ios/P4CANFusion/Resources/index.html` 与 `docs/demo/app.html`（四份 HTML 应保持一致）。
2. 生成仓库根目录热更新包 `p4-ui-update.json`（`--version` 需严格大于手机当前界面版本号，`--min-shell` 不低于所需原生壳版本）：
   ```bash
   python tools/make_ui_update.py --version 30210 --min-shell 21 --log "v3.2.1：HW4（0x347）自动识别保护，屏蔽 0x315 后电机定子温度并在 App 明确标注；车型与硬件兼容性矩阵"
   ```
3. 将 `p4-ui-update.json` 推送至仓库（App 启动自动静默拉取），或直接发送到手机在 `设备 → App 与界面热更新 → 从本地文件导入 JSON 界面` 导入生效；仅在修改原生壳代码（`MainActivity.java` / `BridgeViewController.swift`）、默认热更新地址或 App 版本号时才需重新打包 APK / IPA。
4. Android / iOS 原生壳发布包由 GitHub Actions（`.github/workflows/build-apps.yml`）在推送 `apps/**` 后自动构建；固件与 App 同步更新时应将 `ota/manifest.json`、`app-update.json`、`version.json` 与 `p4-ui-update.json` 一并更新并归档到 Release。

---

## 7. 主要 Web API 一览

App 与板载网页后台共用同一套 REST 接口（完整路由定义见 `web_api.h`）：

| 功能模块 | 接口路由 |
| --- | --- |
| 综合状态与短命令 | `GET /api/state`（`?full=1` 全量）、`POST /api/cmd` |
| 车型配置 | `GET /api/profile/status`、`POST /api/profile/select` |
| 灯光与远光爆闪参数 | `GET /api/lighting/stats`、`POST /api/lighting/update`（`strobeHalfMs` / `strobePulls` / `strobeMaxSec` / `strobeGesture` / `strobeActive` 等） |
| 座椅控制 | `GET /api/seat/stats`、`POST /api/seat/config`、`POST /api/seat/action` |
| 舒适功能（安全带提醒抑制 / 空调自动干燥） | `GET /api/comfort/stats`、`POST /api/comfort/update` |
| 自动泊车辅助（免安全带 / 离车泊入实验模式） | `GET /api/autopark/status`、`POST /api/autopark/config`、`POST /api/autopark/walkaway`、`POST /api/autopark/action` |
| P 挡快捷车身控制（折叠 / 展开后视镜） | `GET/POST /api/body/quick`（`action=mirror_fold` / `mirror_unfold`，仅 P 挡静止） |
| 开门双闪 / 预热 / 自动打灯 | `/api/door-hazard/*`、`/api/preheat/*`、`/api/blinkA/*` |
| 智驾与辅助 | `/api/tlssc-nr/*`、`/api/smartshift/*`、`/api/nag/*`、`/api/continuous-ap/*`、`/api/pedalmap/*`、`/api/features/*`、`/api/summon/*`、`/api/summon-range/*`、`/api/driver-monitoring/*`、`/api/r79/*` |
| 车辆只读遥测与加速 | `GET /api/vehicle/status`、`POST /api/vehicle/reference?kwh=`、`POST /api/vehicle/accel/reset` |
| 板卡健康、诊断与维护 | `GET /api/board/status`、`GET /api/system/heap`、`/api/system/module-switch`、`/api/system/stats`、`/api/system/can-errors.json`、`/api/system/reboot`、`/api/ble-bridge/stats`、`/api/capture/*`（含分片 `export.csv?offset=&limit=`） |
| 无线网络与中继 | `/api/wifi/status`、`/api/wifi/sleep`、`/api/wifi/uplink`、`/api/wifi/uplink/scan`、`/api/wifi/filter`、`/api/wifi/radio`、`/api/wifi/apply` |
| 固件 OTA | `POST /update`、`GET /api/ota/status` |

---

## 8. 仓库目录结构

```text
P4CAN-Fusion/
├── P4CAN-Link.ino                 # 固件主入口、CAN-First 任务调度与 22 款 Model Y 默认配置
├── pin_config.h                   # 三路 CAN 默认 GPIO 引脚定义
├── vehicle_profile.h              # 车型 Profile、CAN 拓扑与能力矩阵
├── can_runtime.h / can_core.h     # 三路 TWAI 收发分发、观察器与总线保护核心
├── web_api.h                      # 统一 HTTP REST API（App 与网页共用）
├── p4_ble_bridge.h                # PCAN GATT 蓝牙桥、20–50 ms 连接间隔、广播/幽灵连接自愈与 BLE OTA
├── p4_uplink.h / p4_dns_filter.h  # Wi-Fi 上游中继（NAPT）与 DNS 域名过滤
├── ultra_wifi_sleep.h             # Wi-Fi 空闲自动休眠（保留 ESP-Hosted 与蓝牙）
├── vehicle_logic.h                # 智驾辅助、TLSSC、防打盹、R79、DMS 等核心逻辑
├── tlssc_norestart.h              # TLSSC 免重启（0x331 缓存回放与驻车 20 Hz 护航）
├── autopark_assist.h              # 自动泊车免安全带检测 + 离车泊入实验模式
├── body_quick_ctrl.h              # P 挡一键车身快捷控制（0x273 折叠/展开后视镜）
├── summon_range_unlock.h          # 无限距离召唤 0x3DB 回显改写与自回显去重
├── lighting/                      # 灯光控制与可调远光爆闪参数状态机
├── comfort/                       # 分座位安全带提醒抑制与空调自动干燥（回显改写）
├── automatic_shift/               # SmartShift 自动换挡引擎
├── seat_control.h / _pure.h       # 座椅四轴、两档记忆、自动便利进出与四向腰托
├── door_hazard.h                  # 开门自动双闪（90 ms 窗口 + 全车无人兜底关闭）
├── module_switch.h                # 车控总开关（维修模式）
├── vehicle_telemetry.h            # 全车只读遥测（含 0x219 TPMS MUX 实车解析）
├── board_diag.h                   # 芯片温度监控与 RTC 启动黑匣子
├── dashboard_source.html          # 英文网页后台源码
├── zh-CN/                         # 中文网页后台源码
├── index_html.h                   # 编译内嵌的 gzip 压缩网页资源
├── apps/
│   ├── app_ui.html                # Android / iOS 共用 5-Tab App 界面源码（主源）
│   ├── car-modely-white.webp      # 2022 款珍珠白 Model Y 实车图资源
│   ├── android/                   # Android 原生壳（Shell 23）与 ble-shim.js
│   ├── ios/                       # iOS 原生壳（Shell 23）与 ble-shim.js
│   └── README.md                  # 手机端架构、原生桥与构建细则
├── ota/                           # App 在线检查使用的固件清单（manifest.json）与 OTA 包
├── p4-ui-update.json              # App 界面在线热更新包（v30210, minShell=21）
├── app-update.json                # App 原生壳版本检查清单（v3.2.1）
├── version.json                   # 统一版本元信息（3.2.1 / 30210 / Shell 23）
├── docs/                          # BLE 协议文档、UI 热更新规范、演示页与截图
├── tools/                         # 固件编译、网页打包、UI 热更新与协议校验脚本
├── tests/                         # 纯函数逻辑单元测试
├── Compile-P4-Variants.ps1/.cmd   # Windows 一键编译入口
├── CHANGELOG.md                   # 版本更新日志
├── THIRD_PARTY.md                 # 第三方开源组件与修改边界声明
└── LICENSE                        # GPL-3.0-or-later 协议全文
```

---

## 9. 常见问题排查（FAQ）

1. **手机装了新版 App 但界面没变？**
   - 原生壳在 `UiUpdater` 中会对比缓存热更新版本与 `builtinUiVersion`（`30210`）。若曾手动导入过更高版本号的旧测试包，可在 `设备 → App 与界面热更新` 中点击「恢复内置界面」；同时确认在线热更新包 `minShell=21` 与当前原生壳匹配。
2. **Wi-Fi 环境下本地 OTA 无法选择 `.bin`？**
   - 确认手机已连上板子热点或与板子在同一局域网后，直接点击「选择本地 `.bin` 文件」；OTA 仅接受 `.OTA.bin`，整包 `.FULLFLASH.merged.bin` 请用 USB 线刷。
3. **首页车辆提示“维修模式已开启”且所有开关无效？**
   - 在 `设备 → 安全、诊断与维护` 中检查「车控总开关（维修模式）」是否被关闭；开启后恢复所有车控发送（仅 P 挡可切换）。
4. **连接热点后手机无法上外网？**
   - 在 `设备 → Wi-Fi 上游中继` 中配置家庭 Wi-Fi 或随身热点，开启 NAPT 转发；若与上级路由器同为 `192.168.4.x` 网段，在「热点与频段」一键切换至 `100.100.1.1`。
5. **蓝牙频繁掉线或显示已连接却无响应？**
   - 升级到 `v3.1.8-Link`：C6 发射功率已限制至 15 dBm、网页大包分片节拍发送、BLE 广播自愈修正了重复追加 UUID 的问题，且 `webBeat` 连续 25 s 停滞自动安全重启；可在 `/api/ble-bridge/stats` 查看 `advActive` / `advKicks` / `ghostResets` 辅助判断。若手机长时间无操作，也可优先使用 Wi-Fi 直连。
6. **抓包 CSV 或运行日志导出时卡住？**
   - 确认 App 已升级到 Shell ≥20（支持 `downloadAndSave` 原生后台直下）；导出在 BLE 下会按 120 行/片拉取，大抓包请耐心等待，或连接 Wi-Fi 高速直连后再导出。
7. **编译固件时 TWAI 报错或总线异常？**
   - 请务必确认 Arduino-ESP32 核心版本为 **`3.3.12`**，不要升级到 `3.3.13`。

---

## 10. 开源致谢

本项目站在众多特斯拉 P4-CAN 社区开发者的成果之上，完整出处与许可证说明请查阅 [THIRD_PARTY.md](THIRD_PARTY.md)：

- **VictorHall6055 / P4can-universal-noreboot-plus**：直接固件基线及上游社区贡献者
- **[Xingheee](https://github.com/Xingheee?tab=repositories) / [p4can-bluetooth-v4-hybrid](https://github.com/Xingheee/p4can-bluetooth-v4-hybrid)、[p4can-bluetooth-wifi-hybrid](https://github.com/Xingheee/p4can-bluetooth-wifi-hybrid) & [p4can-companion-no-reboot](https://github.com/Xingheee/p4can-companion-no-reboot)**：蓝牙 + Wi-Fi 双通道（Wi-Fi 优先 / 自动回退 BLE）架构思路、原生直下文件导出与 v3.1.0 车控 / 智驾 / 车况界面视觉改版参考
- **CARyanChan / P4can-universal-noreboot**：通用免重启扩展功能参考
- **06066060606060 / P4can-universal-unlock**：P4-CAN 通用底层框架
- **baicyber / P4can-No-Reboot & P4can-Bluetooth**：`0x331` TLSSC 缓存回放、蓝牙桥与 JSON 界面热更新参考
- **Kaiser-DMr / p4can-companion & p4can-firmware-ban-reboot-fix**：座椅控制、开门双闪、车控总开关与 iOS 视觉风格参考
- **kl79613 / P4Can-automatic-shifting**：SmartShift 自动换挡核心引擎（MIT）
- **lipanlp / Tesla-P4CAN-Ultra**：电池健康监控、芯片温控、RTC 启动黑匣子与 P0 稳定性补丁参考（GPL-3.0）
- **dalathegreat / Battery-Emulator**、**joshwardell / Model3CAN**、**commaai / opendbc**：CAN 信号解码核对

---

## 11. 免责声明

1. 本项目与 Tesla, Inc. 无任何关联；Tesla、Model Y、Autopilot、FSD 均为 Tesla, Inc. 的注册商标。
2. 任何对车辆 CAN 总线的读取或写入操作均可能影响车辆正常功能、原厂质保或当地道路法规合规性。
3. 请仅在封闭场地或台架环境下测试；任何涉及灯光、座椅、换挡、安全带、泊车或辅助驾驶的功能，使用前请确认周边安全并随时准备接管。
4. 下载、编译、烧录或使用本项目即表示您已充分理解上述风险并自行承担全部责任。
