# P4CAN Link（2022 款 Model Y 正式稳定版）

面向 **2022 款特斯拉 Model Y（Model Y Legacy，HW3，实体怀挡/转向拨杆）** 深度定制的 ESP32-P4 + ESP32-C6 车载三路 CAN 扩展固件、内嵌网页后台与 Android / iOS 双通道手机 App。

| 项目 | 当前稳定版信息 |
| --- | --- |
| **正式版本** | App `v3.1.5`（Shell `22` / 内置界面 `v30150` 正式版） / 固件 `v3.1.5-Link` |
| **适用车型** | **2022 款 Model Y Legacy**（Profile 3，HW3，实体拨杆，热泵，三路 CAN：`BODY` / `CHASSIS` / `PARTY`） |
| **硬件平台** | ESP32-P4 + ESP32-C6（ESP-Hosted over SDIO，32 MB Flash，PSRAM，v3.2 板卡） |
| **通信方式** | **蓝牙 BLE + Wi-Fi 智能双通道**（同网段自动切换高速 Wi-Fi 直连，离线毫秒级回退蓝牙隧道） |
| **项目地址** | https://github.com/HalfBilt/P4CAN-Link |
| **开源协议** | GPL-3.0-or-later，详见 [LICENSE](LICENSE) 与 [THIRD_PARTY.md](THIRD_PARTY.md) |

> **安全提示**：本项目仅用于封闭场地和台架测试。所有涉及灯光、座椅、换挡、辅助驾驶提示的功能均会向车辆 CAN 总线发送报文并影响实车状态；使用前请确认周边环境安全、遵守当地道路交通法规，并随时准备人工接管。使用本项目所产生的一切风险由使用者自行承担。

---

## 最新版本更新摘要（含 P0 稳定性与功能强化）

- **4 项 P0 稳定性加固（参考 `Tesla-P4CAN-Ultra` 审计移植）**：
  1. **自动变道防抢盘（`0x399` + `0x370`）**：自动变道执行中（`ALC = 9/10`）及完成后 `1500 ms` 居中窗口内自动暂停 A/B/C/H 扭矩注入，记录 `LANE_CHANGE`（`/api/nag/stats` 导出 `skipLaneChange`）。
  2. **WebServer 防卡死自愈看门狗 + 低内存 `503` 守卫**：跨核死套接字监控（常规请求 8 s / 长导出 12 s 自动回收阻塞连接，豁免 `/update` OTA）、重型导出低堆内存保护与零堆分配诊断接口 `GET /api/system/heap`。
  3. **`0x331` 免重启 12V 常电休眠唤醒防拉起**：冷启动盲打上限收紧至 `10 s`；休眠静默 `>= 6 s` 后首帧即时回显，需 `2.5 s` 内连续 2 帧原厂 `0x331` 才恢复连续补发，避免 X170 常电拉醒循环。
  4. **Wi-Fi 空闲自动休眠（`ultra_wifi_sleep.h`）**：无客户端超时后调用 `WiFi.softAPdisconnect(false)` 熄灭热点降温省电，保留 ESP-Hosted 与蓝牙在线，下次上电自动恢复（`GET/POST /api/wifi/sleep`）。
- **首页辅助驾驶实时行车状态卡**：零额外轮询（复用紧凑 `/api/state`），实时展示 AP 阶段徽章、动态提示、当前路段（`0x238`）、变道状态（`0x399`）与方向盘扭矩（`0x370`）。
- **核心体验修复与升级**：
  - **抓包与导出防卡死**：优化独立 CAN 抓包流式 CSV 导出与 App 原生保存路径，修复记录卡顿与导出卡死问题。
  - **分座位安全带提醒抑制 & 空调自动干燥**：修复 2022 款 Model Y 分座位开关无法打开问题；空调自动干燥支持 30 分钟 `0x2F3` 模板缓存、可调风量（1–7 档）、低电量（< 20%）自动保护及结束后平滑关机。
  - **TPMS 胎压胎温修复与车况页重构**：修正 `0x219` 胎压/胎温解码范围与刷新周期；移除「0–100 km/h 加速计时」卡片，替换为真实 CAN 高压与热管理状态卡；智驾页增加 TSL9 防打盹方式直切。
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

1. **零虚构按钮、零伪遥测**：界面上每一个开关、参数和遥测数值都 100% 绑定板端真实 `/api/*` 固件接口；操作失败自动回滚状态并提示真实错误原因。
2. **命名清晰、无歧义**：`v3.1.0` 对照固件底层逻辑与上游来源（`vehicle_logic.h`、`web_api.h`）重新审计了全部功能名称与二级说明，统一使用特斯拉与 P4CAN 社区直观术语，避免混淆。
3. **专注 2022 款 Model Y 稳定运行（`P4_MY22_LEAN`）**：
   - 首次上电（无 NVS 配置时）自动初始化为 `Model Y Legacy`（Profile 3、三路标准拓扑、实体拨杆），开箱即用；
   - 裁剪不适用于 2022 款国内车型的冗余注入（如焕新版专属协议、国家/地图覆写、EU ISA 限速音抑制、FSD 可视化覆写、氛围灯与仪表盘），降低 CAN 中断与内存开销；
   - 保留 2022 款实用且稳定的全部核心能力（含主/副驾座椅四轴手动记忆、副驾自动便利进出与主驾四向腰托）。

---

## 2. 功能总览（App 5-Tab 架构）

App 与网页后台共用同一套板端 API，手机端采用原生 WebView 壳 + 5-Tab 结构：

### 2.1 总览（Home）
- **实车状态卡**：珍珠白 2022 款 Model Y 视觉展示、实时电量 SOC 进度条与预估续航、当前挡位、车外温度、电池均温。
- **辅助驾驶实时行车状态卡 & 智驾总览**：顶部实时显示 AP 阶段徽章、动态行车提示，以及当前路段（`0x238`）、变道状态（`0x399`）、方向盘扭矩（`0x370`）；下方一眼查看 AP 状态、原厂扭矩、AP 防打盹（变道时自动提示「变道暂停」）、NOA 打灯、TLSSC、全路况变道、无限召唤、R79 解锁及最近发包状态，点击直达对应设置。
- **三路 CAN 总线实时监控**：实时展示 `BODY` / `CHASSIS` / `PARTY` 在线状态、收发帧计数与错误状态。
- **自定义快捷控制**：支持自由编辑常用开关与一键动作（AP 防打盹、连续 AP、自动换挡、NOA 自动打灯、TLSSC 免重启、无限距离召唤、摄像头防分心、开门自动双闪、车门键取消变道、AP 强制远光、远光爆闪、动态刹车灯、喇叭联动远光、倒车后雾灯、后雾灯 20 闪、电池预热、AP 动能回收、副驾有人位/无人位召回）。
- **板卡温控与中继入口**：显示 Wi-Fi 上游中继状态与 ESP32-P4 芯片温度。

### 2.2 车控（Control）
分为 **灯光与车门**、**座椅**、**动力与温控** 三个子面板：
- **灯光与车门**：
  - 远光爆闪（即时触发 + 防误触手势开关：左拨杆三连拉松手后再长拉 0.8s 启停，最长 30s 兜底）
  - 后雾灯 20 闪（一键触发，后车防跟车提醒）
  - AP 强制远光（AP 期间下推拨杆强制远光）、喇叭联动远光（轻按快闪 2 次，长按连闪）
  - 动态刹车灯（关闭 / 轻刹 / 深刹）、后雾灯领航模式（关闭 / 手动+20闪 / 领航闪烁 / 领航常亮）、倒车后雾灯照明
  - 开门自动双闪（支持单独勾选左前/右前/左后/右后车门及最短闪烁时长，车主手动操作立即让权）
  - **车门键取消自动变道**：按下主驾开门键时取消本次 NOA 自动变道
- **舒适功能**（网页端 Features → Comfort，对应 `/api/comfort/*`）：
  - **分座位安全带提醒抑制**：总开关 + 主驾 / 副驾 / 后排左 / 后排中 / 后排右五个座位独立勾选（默认关闭）。仅对勾选座位回显改写原车安全带回读帧（`0x3C2` / `0x3C3` / `0x31A` / `0x3A1`）中的未系字段，占位与其它开关位保持不变；仅在 2022 款 Model Y Legacy 启用 BODY 回显发送。
  - **空调自动干燥**：检测到制冷运行 ≥30 秒后，在 P 挡、车速 0、所有车门关闭且主驾离车时，回显改写原车 `0x2F3` 空调请求为低风量 / 外循环 / 压缩机关闭 / 后排关闭，运行 1–15 分钟（可设）；支持 P 挡下手动「立即干燥 / 停止」。需先捕获原车 `0x2F3` 模板，缺失时不发送任何帧。
  - 两项功能均为原车帧回显改写，**效果需台架 / 实车确认**；页面实时显示模板、发送计数、触发条件与观测到的 `0x3A1` 加和种子。
- **座椅**：
  - 支持主驾 / 副驾切换，实时显示传感器占位、安全带与四轴位置坐标（`0x4E2` / `0x4E3`）
  - 四轴长按微调（前后导轨、靠背角度、整体高度、坐垫倾角），松手即停，检测到原车实体按键立刻让行
  - 主驾 **四向腰托** 调节（上 / 下 / 顶出 / 收回；2022 款 Model Y 副驾无腰托，界面与固件均隐藏并拒绝副驾腰托指令）
  - 两档位置记忆（有人位 / 无人位保存与一键召回）+ 副驾自动便利进出（P 挡系安全带进有人位，离座解带 1.5s 退回无人位）
- **动力与温控**：
  - 加速踏板映射（原厂 / 舒适 / 运动 / 性能）
  - **AP 期间动能回收**（在 AP/NOA 期间自动切换 `标准 / 减弱 / 最小` 动能回收强度）
  - 主动电池预热（20.0 ~ 50.0°C 目标温度设定，实时查看定子加热功率与冷却液流量）

### 2.3 智驾（Auto）
分为 **常用智驾**、**召唤与红绿灯**、**进阶策略** 三个子面板：
- **常用智驾**：
  - **AP 防打盹（方向盘防提示）**：支持 `A 标准 / B 轻柔 / C 响应 / H 接管` 四种模式；二级页可配置模拟方式（方向盘扭矩 / TSL9 信号，22 款推荐 `Body 0x39B`）、右滚轮辅助、零速暂停及 `Mode H 人工接管参数`
  - **连续 AP（变道后自动续接）**：支持 `拨杆双击（22 款推荐）` / `滚轮单击` / `滚轮双击`
  - **NOA 自动打灯**：自定义触发延迟（0 ~ 30000 ms）、NOA 稳定时间、取消暂停时长与发包模式
  - **SmartShift 自动换挡**：2022 款三路 CAN 怀挡辅助，支持一键应用平顺预设、刹车开关/滚轮/转向换挡阈值与实时运行状态
- **召唤与红绿灯**：
  - **TLSSC 免重启**：`0x331` 缓存回放机制，每次上电/唤醒开启 90 秒护航窗口（前 3 秒 50 Hz、3–15 秒 20 Hz、15–90 秒 10 Hz）抢占补发，车端自己发 `0x331` 时立即让行；支持清除缓存、高速门控与 NOA 屏蔽配置
  - **TLSSC 红绿灯启停解锁**：解锁红绿灯与停车标志控制（`setTlsscEnabled`）
  - **无限距离召唤**：解除召唤距离限制，详情页可查看 `0x309 / 0x3DB` 状态与统计
- **进阶策略**：
  - **车内摄像头监测抑制（DMS）**：抑制 AP 期间车内摄像头分心提醒（`0x3FD` 改写），附 DMS 状态与 DAS 监测明细
  - **自动变道与车道辅助**：ALC / 无确认变道 / ULC 全路况与精准配置
  - **视觉限速解除**：解除 AP 视觉限速约束（`0x3FD bit49`）
  - **R79 欧规解锁（HW3）**：2022 款 HW3 适用，支持 bit18 / Mode1 / AP 控制策略与 R79 时序采集导出
  - **2022 款精简说明**：ISA 提示音抑制、FSD 可视化覆写、国家/地图区域覆写、S3XY 蓝牙按键等模块在 `P4_MY22_LEAN` 固件中被禁用/不生效（对应接口返回 `disabled-in-my22-lean` 或 `removed`），App 与网页端均不展示，避免误操作。

### 2.4 车况（Car）
纯只读 CAN 遥测（不向总线发送控制帧），分为 **日常概览** 与 **深度遥测**：
- **电池状态与温度曲线**：SOC 电量条、预估续航、电池均温、30 分钟 / 1 小时历史温度折线图
- **四轮胎压与胎温**：基于 `0x219` 校准解码，可视化底盘布局，支持 `bar / kPa` 切换，低于 `2.50 bar` 自动告警高亮
- **高压与热管理实时状态卡**：替代旧版 0–100 加速卡，直接呈现真实 CAN 高压电压/电流/功率、电芯压差与热管理散热/流量状态
- **充电状态**：当前/最大 AC 充电功率、充电限流与终止 SOC（只读 CAN 遥测）
- **深度遥测**：电池健康度 SoH（支持 30~150 kWh 手动 BoL 容量标定）、满充/剩余能量、高压电压/电流/功率、电芯最大压差、额定能耗、理想续航、可用能量 uSOE、热管理散热功率、冷却液流量与目标进水温度

### 2.5 设备（Device）
- **双通道连接管理**：蓝牙雷达扫描（信号强度条 + 上次设备一键重连）与 Wi-Fi 直连 IP 自动跟随/手动探测
- **板子网络设置**：Wi-Fi 上游中继（AP + STA 并发 NAPT，扫描附近 Wi-Fi、网关自愈、DNS 黑白名单过滤）、板载热点/频段设置（支持 `192.168.4.1` / `100.100.1.1` 一键切网段避冲突）与 **Wi-Fi 空闲自动休眠**（3/5/10/30 分钟可选，休眠后保留蓝牙在线）
- **固件与界面更新**：板载固件 OTA（支持在线检查与本地 `.bin` 刷写，优先走高速 Wi-Fi 直连，自动回退蓝牙滑动窗口 OTA）、App 界面 JSON 热更新（启动自动静默检查 + 手动导入）、App 原生壳版本检查
- **安全、诊断与维护**：
  - **车控总开关（维修模式）**：仅 P 挡可关闭，切断全部车控 CAN 发送，保留只读遥测与管理通道，方便进店维保
  - **板卡健康与 RTC 启动黑匣子**：芯片当前/峰值温度、剩余堆内存、复位原因与最近 10 次启动记录
  - **诊断与恢复**：崩溃现场、7 组诊断明细、9 项 JSON/CSV 日志一键导出到手机、重新初始化 CAN、重置统计
  - **运行日志**：记录本次会话连接切换、操作事件与失败详情（最新在前，上限 80 条）
  - **独立 CAN 抓包**：只读监听 `CAN A / B / C`，支持十六进制 ID 过滤与导出 CSV
  - **维护与恢复出厂**：恢复默认设置 / 重置 NVS（保留蓝牙）/ 恢复出厂设置（均二次确认）

---

## 3. 核心架构与稳定性机制

### 3.1 蓝牙 + Wi-Fi 智能双通道

```text
                       ┌── Wi-Fi 直连可达 (HTTP, 高速) ────► 板子 Web Server (:80)
手机 App (ble-shim.js) ┤
                       └── Wi-Fi 不可达 / 超时毫秒回退 ───► PCAN GATT 蓝牙隧道 ──► 127.0.0.1:80
                                      ▲
                                      │ 板子每秒监测 AP/STA IP 变化
                                      │ 经 RSP Notify 推送 "ip ap=... sta=..."
                                      └──────────────────────── p4_ble_bridge.h
```

- **GATT 服务**（`p4_ble_bridge.h`）：Service `5043414e-0001-…`，含 `CMD`（0002 Write）、`RSP`（0003 Notify）、`OTA`（0004 Write Without Response）、`INFO`（0005 Read）。
- **无蓝牙自动发现**：即使未连蓝牙，Android/iOS 原生壳也会自动扫描当前 Wi-Fi `/24` 网段与默认热点 `192.168.4.1`，命中 `/api/profile/status` 即自动接入。
- **两阶段稳定 OTA**：板端优先走 Wi-Fi `POST /update`（PSRAM 缓冲，上传 100% 后约 15–20 秒离线写 Flash 并自动重启）；蓝牙通道采用 16 KB 滑动窗口与断点重传，结果持久化至 NVS `p4ota`，避免重启后状态误报。

### 3.2 CAN 总线并发与防重启保护
- 三路独立 TWAI 接收任务统一进入 `can_runtime.h` 分发；所有发送帧经过 `moduleControlDisabled`（维修总闸）与 `canTxBarrierMutex` 仲裁，且带回显过滤。
- **TLSSC 优先让路**：`P4_TLSSC_NR_PRIORITY_YIELD` 确保在 `0x331` 免重启补发窗口内低优先级任务主动让出时间片。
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
   esptool.py --chip esp32p4 -p COMx -b 460800 write_flash 0x0 P4CAN-Link.C6.zh-CN.FULLFLASH.v3.1.0.merged.bin
   ```
2. **已有旧版在线升级（保留全部 NVS 配置）**：
   - **App 升级（推荐）**：打开手机 App → `设备` → `固件升级（OTA）` → 在线检查或选择本地 `ota/P4CAN-Link.C6.zh-CN.OTA.v3.1.0.bin` 刷写（Wi-Fi 直连仅需数秒）。
   - **网页后台升级**：连接热点 `P4-CAN`（密码 `12345678`），浏览器打开 `http://192.168.4.1` → `设置` → `在线刷机` → 上传 `.OTA.bin`。

> **注意**：OTA 在线升级**仅支持 `.OTA.bin` 增量应用包**，请勿上传 `FULLFLASH.merged.bin` 整包（网页端和 App 均会自动校验拦截）。

### 5.2 安装手机 App
- **iOS**：
  - **方式一（源码编译，推荐）**：在 Mac 上用 Xcode 打开 `apps/ios/P4CANFusion.xcodeproj`，选择自己的开发者 Team，执行 `Product → Clean Build Folder`（`Shift + Cmd + K`）后直接 `Run` 到真机。
  - **方式二（IPA 签名）**：下载未签名 `.ipa` 包，使用 Sideloadly / AltStore / 爱思助手等工具签名安装。
- **Android**：
  - 直接安装已签名 `.apk`，或在本机 `apps/android` 目录运行 `.\gradlew.bat clean assembleDebug` / `assembleRelease` 编译安装。
- **首次连接**：授予蓝牙和本地网络权限，打开 App 点击「扫描并连接」连接 `P4CAN-Link`；随后可在「设备 → Wi-Fi 上游中继」配置车载/手机热点，之后每次同网段将自动切换 Wi-Fi 高速直连。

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
日常修改界面、增减开关或对接新固件接口时，**无需重新编译 APK / IPA**，仅通过 JSON 热更新即可双端生效：
1. 修改 `apps/app_ui.html`（如需同步出厂包再复制到 `apps/ios/P4CANFusion/Resources/index.html`、`apps/android/app/src/main/assets/index.html` 与 `docs/demo/app.html`）。
2. 生成仓库根目录热更新包 `p4-ui-update.json`（`--version` 需严格大于手机当前界面版本号）：
   ```bash
   python tools/make_ui_update.py --version 30140 --min-shell 21 --log "v3.1.4 正式版界面：4 项 P0 稳定性补丁 + 首页实时智驾状态卡 + Wi-Fi 空闲自动休眠"
   ```
3. 将 `p4-ui-update.json` 推送至热更新仓库（App 启动自动静默拉取），或直接发送到手机在 `设备 → App 与界面热更新 → 从本地文件导入 JSON 界面` 导入生效；仅在修改原生壳代码（`MainActivity.java` / `BridgeViewController.swift`）或默认更新地址时才需重新打包 APK / IPA。
4. Android / iOS 原生壳发布包也可由 GitHub Actions（`.github/workflows/build-apps.yml`）在推送 `apps/**` 后自动构建。

---

## 7. 主要 Web API 一览

App 与板载网页后台共用同一套 REST 接口（完整路由定义见 `web_api.h`）：

| 功能模块 | 接口路由 |
| --- | --- |
| 综合状态与短命令 | `GET /api/state`（`?full=1` 全量）、`POST /api/cmd` |
| 车型配置 | `GET /api/profile/status` |
| 灯光控制 | `GET /api/lighting/stats`、`POST /api/lighting/update` |
| 座椅控制 | `GET /api/seat/stats`、`POST /api/seat/config`、`POST /api/seat/action` |
| 舒适功能（安全带提醒抑制 / 空调自动干燥） | `GET /api/comfort/stats`、`POST /api/comfort/update` |
| 开门双闪 / 预热 / 自动打灯 | `/api/door-hazard/*`、`/api/preheat/*`、`/api/blinkA/*` |
| 智驾与辅助 | `/api/tlssc-nr/*`、`/api/smartshift/*`、`/api/nag/*`、`/api/continuous-ap/*`、`/api/pedalmap/*`、`/api/features/*`、`/api/summon/*`、`/api/summon-range/*`、`/api/driver-monitoring/*`、`/api/r79/*` |
| 车辆只读遥测与加速 | `GET /api/vehicle/status`、`POST /api/vehicle/reference?kwh=`、`POST /api/vehicle/accel/reset` |
| 板卡健康、诊断与维护 | `GET /api/board/status`、`GET /api/system/heap`、`/api/system/module-switch`、`/api/system/stats`、`/api/system/can-errors.json`、`/api/system/reboot`、`/api/capture/*` |
| 无线网络与中继 | `/api/wifi/status`、`/api/wifi/sleep`、`/api/wifi/uplink`、`/api/wifi/uplink/scan`、`/api/wifi/filter`、`/api/wifi/radio`、`/api/wifi/apply` |
| 固件 OTA | `POST /update`、`GET /api/ota/status` |

---

## 8. 仓库目录结构

```text
P4CAN-Fusion/
├── P4CAN-Link.ino                 # 固件主入口、任务调度与 22 款 Model Y 默认配置
├── pin_config.h                   # 三路 CAN 默认 GPIO 引脚定义
├── vehicle_profile.h              # 车型 Profile、CAN 拓扑与能力矩阵
├── can_runtime.h / can_core.h     # 三路 TWAI 收发分发与总线保护核心
├── web_api.h                      # 统一 HTTP REST API（App 与网页共用）
├── p4_ble_bridge.h                # PCAN GATT 蓝牙桥、动态 IP 推送与 BLE OTA
├── p4_uplink.h / p4_dns_filter.h  # Wi-Fi 上游中继（NAPT）与 DNS 域名过滤
├── ultra_wifi_sleep.h             # Wi-Fi 空闲自动休眠（保留 ESP-Hosted 与蓝牙）
├── vehicle_logic.h                # 智驾辅助、TLSSC、防打盹、R79、DMS 等核心逻辑
├── tlssc_norestart.h              # TLSSC 免重启（0x331 缓存回放）
├── lighting/                      # 灯光控制与远光爆闪防误触状态机
├── comfort/                       # 分座位安全带提醒抑制与空调自动干燥（回显改写）
├── automatic_shift/               # SmartShift 自动换挡引擎
├── seat_control.h / _pure.h       # 座椅四轴、两档记忆、自动便利进出与四向腰托
├── door_hazard.h                  # 开门自动双闪（45ms 同步窗口 + 闭环确认）
├── module_switch.h                # 车控总开关（维修模式）
├── vehicle_telemetry.h            # 全车只读遥测与 0–100 km/h 加速计时
├── board_diag.h                   # 芯片温度监控与 RTC 启动黑匣子
├── dashboard_source.html          # 英文网页后台源码
├── zh-CN/                         # 中文网页后台源码
├── index_html.h                   # 编译内嵌的 gzip 压缩网页资源
├── apps/
│   ├── app_ui.html                # Android / iOS 共用 5-Tab App 界面源码（主源）
│   ├── car-modely-white.webp      # 2022 款珍珠白 Model Y 实车图资源
│   ├── android/                   # Android 原生壳（Shell 18）与 ble-shim.js
│   ├── ios/                       # iOS 原生壳（Shell 18）与 ble-shim.js
│   └── README.md                  # 手机端架构、原生桥与构建细则
├── ota/                           # App 在线检查使用的固件清单（manifest.json）与最新 OTA 包
├── p4-ui-update.json              # App 界面在线热更新包（v30100）
├── app-update.json                # App 原生壳版本检查清单（v3.1.0）
├── version.json                   # 统一版本元信息（3.1.0 / 30100 / Shell 18）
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
   - 原生壳在 `UiUpdater` 中会对比缓存热更新版本与 `builtinUiVersion`（`30100`）。若曾手动导入过更高版本号的旧测试包，可在 `设备 → App 与界面热更新` 中点击「恢复内置界面」。
2. **Wi-Fi 环境下本地 OTA 无法选择 `.bin`？**
   - `v3.1.0` 已修复 iOS 端 Wi-Fi 探测期间弹窗阻断文件选择器的问题，并增加 `192.168.4.1` 兜底探测。确认手机已连上板子热点或与板子在同一局域网后，直接点击「选择本地 `.bin` 文件」即可。
3. **首页车辆提示“维修模式已开启”且所有开关无效？**
   - 在 `设备 → 安全、诊断与维护` 中检查「车控总开关（维修模式）」是否被关闭；开启后恢复所有车控发送。
4. **连接热点后手机无法上外网？**
   - 在 `设备 → Wi-Fi 上游中继` 中配置家庭 Wi-Fi 或随身热点，开启 NAPT 转发；若与上级路由器同为 `192.168.4.x` 网段，在「热点与频段」一键切换至 `100.100.1.1`。
5. **编译固件时 TWAI 报错或总线异常？**
   - 请务必确认 Arduino-ESP32 核心版本为 **`3.3.12`**，不要升级到 `3.3.13`。

---

## 10. 开源致谢

本项目站在众多特斯拉 P4-CAN 社区开发者的成果之上，完整出处与许可证说明请查阅 [THIRD_PARTY.md](THIRD_PARTY.md)：

- **VictorHall6055 / P4can-universal-noreboot-plus**：直接固件基线及上游社区贡献者
- **[Xingheee](https://github.com/Xingheee?tab=repositories) / [p4can-bluetooth-v4-hybrid](https://github.com/Xingheee/p4can-bluetooth-v4-hybrid) & [p4can-bluetooth-wifi-hybrid](https://github.com/Xingheee/p4can-bluetooth-wifi-hybrid)**：蓝牙 + Wi-Fi 双通道（Wi-Fi 优先 / 自动回退 BLE）架构思路与 v3.1.0 车控 / 智驾 / 车况界面视觉改版参考
- **CARyanChan / P4can-universal-noreboot**：通用免重启扩展功能参考
- **06066060606060 / P4can-universal-unlock**：P4-CAN 通用底层框架
- **baicyber / P4can-No-Reboot & P4can-Bluetooth**：`0x331` TLSSC 缓存回放、蓝牙桥与 JSON 界面热更新参考
- **Kaiser-DMr / p4can-companion & p4can-firmware-ban-reboot-fix**：座椅控制、开门双闪、车控总开关与 iOS 视觉风格参考
- **kl79613 / P4Can-automatic-shifting**：SmartShift 自动换挡核心引擎（MIT）
- **lipanlp / Tesla-P4CAN-Ultra**：电池健康监控、芯片温控与 RTC 启动黑匣子参考（GPL-3.0）
- **dalathegreat / Battery-Emulator**、**joshwardell / Model3CAN**、**commaai / opendbc**：CAN 信号解码核对

---

## 11. 免责声明

1. 本项目与 Tesla, Inc. 无任何关联；Tesla、Model Y、Autopilot、FSD 均为 Tesla, Inc. 的注册商标。
2. 任何对车辆 CAN 总线的读取或写入操作均可能影响车辆正常功能、原厂质保或当地道路法规合规性。
3. 请仅在封闭场地或台架环境下测试；任何涉及灯光、座椅、换挡或辅助驾驶的功能，使用前请确认周边安全并随时准备接管。
4. 下载、编译、烧录或使用本项目即表示您已充分理解上述风险并自行承担全部责任。
