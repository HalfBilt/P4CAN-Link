# P4CAN Link

2022 款 Model Y（Model Y Legacy）用的特斯拉 CAN 固件，带网页控制台和 Android / iOS 蓝牙 App。
硬件是 ESP32-P4 + ESP32-C6，32 MB Flash，板卡 v3.2，三路 CAN：`BODY`、`CHASSIS`、`PARTY`。

- 当前版本：`v2.5.11-Link`（固件，内部测试）、`2.6.3`（App，Shell 18）、界面包 v19
- 仓库：`https://github.com/HalfBilt/P4CAN-Link`（公开，App 内在线更新不需要 Token）
- 协议：GPL-3.0-or-later，见 [LICENSE](LICENSE)
- 适用车型：2022 款 Model Y（Profile 3，怀挡拨杆，HW3，热泵）

> 这套东西是给封闭场地和台架调试用的。爆闪、强制远光、后雾灯领航、座椅、换挡、召唤这类功能都会动到实车状态，用之前先确认周围没人没车，随时准备接管。风险自己承担，细节见文末。


## 在线演示

- **演示页**：https://halfbilt.github.io/P4CAN-Link/demo/ （网页控制台 + 手机 App 界面，模拟数据，无需连板子）
- 每次修改网页端或 App 界面后，`tools/build_demo.py` 会重新生成 `docs/demo/`，GitHub Actions 自动提交并更新演示页。
- 本地重建：`python tools/build_demo.py`，然后直接打开 `docs/demo/index.html`。

---

## 界面

截图来自 App 的预览模式和网页演示页，数据是模拟的。

| 总览 | 控制 | 座椅 | 车况 |
| :---: | :---: | :---: | :---: |
| <img src="docs/img/app-home.jpg" width="210"> | <img src="docs/img/app-control.jpg" width="210"> | <img src="docs/img/app-seat.jpg" width="210"> | <img src="docs/img/app-car.jpg" width="210"> |
| **自动化** | **设备** | **网页 · 系统设置** | **网页 · 在线刷机** |
| <img src="docs/img/app-auto.jpg" width="210"> | <img src="docs/img/app-device.jpg" width="210"> | <img src="docs/img/web-settings.jpg" width="210"> | <img src="docs/img/web-ota.jpg" width="210"> |

网页端其余页面：

| 网页 · 首页 | 网页 · 无线与网络 | 网页 · 抓包与诊断 |
| :---: | :---: | :---: |
| <img src="docs/img/web-home.jpg" width="260"> | <img src="docs/img/web-network.jpg" width="260"> | <img src="docs/img/web-tools.jpg" width="260"> |

---

## 1. 基线在哪里

这个项目是站在别人的工作上改的，边界先说清楚：

| 部分 | 来源 |
| --- | --- |
| 固件主体、CAN 逻辑、Web API、灯光设置 | `VictorHall6055/P4can-universal-noreboot-plus` 主干及其上游（`06066060606060`、`CARyanChan` 等）。没有裁剪原功能，接口行为保持一致 |
| 灯光 | 完全按 `VictorHall6055` 基线的命名和参数来（AP 强制远光、远光爆闪、喇叭联动远光、动态刹车灯、后雾灯领航/倒车照明/爆闪），没有加 Ultra 的眨眼雨刮、氛围灯之类的东西 |
| 网页视觉 | 只借了 `lipanlp/Tesla-P4CAN-Ultra` 的卡片式布局和配色思路，后来按特斯拉 App 的样子重画，没有引入它的任何功能或接口 |
| 手机 App | 壳 + JSON 界面热更新的做法参考 `baicyber/P4can-No-Reboot`，蓝牙连接和 GATT 服务参考 `baicyber/P4can-Bluetooth`，协议和代码是自己重写的 |
| 座椅、开门双闪、模块总开关 | `Kaiser-DMr/p4can-firmware-ban-reboot-fix` 的修复版座椅实现，以及开门双闪、车控总开关的思路 |
| 信号位核对 | `joshwardell/Model3CAN`、`commaai/opendbc` |

v2.5 没有新增车控功能，只改了四处：远光爆闪手势、网页设置页合并、网页加了在线刷机页、首页换成实车风格的白色 Model Y 图片。v2.5.1 修复手机端蓝牙隧道的轮询拥塞与命令优先、把 App 与界面包更新合并为一个入口并去掉 Token/地址输入；v2.5.2 把 App 控制链路精简为单条状态轮询加短命令，降低蓝牙与 Wi-Fi 延迟。后续要加功能会先在 issue 或对话里商量。

---

## 2. 硬件和车辆配置

| 项目 | 要求 |
| --- | --- |
| 主板 | ESP32-P4 + ESP32-C6（ESP-Hosted over SDIO），32 MB Flash，板卡 v3.2 |
| 编译 FQBN | `esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,PartitionScheme=app5M_fat24M_32MB,PSRAM=enabled,USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio` |
| Arduino-ESP32 | 3.3.12。3.3.13 的 TWAI 驱动有兼容问题，别升 |
| 车辆 | 2022 款 Model Y（Model Y Legacy）。首次启动后在网页里选 Profile 3 |
| CAN | BODY / CHASSIS / PARTY 三路，引脚默认见 `pin_config.h`，可在网页「系统 → CAN GPIO」改 |
| 热点 | 默认 `P4-CAN`，密码 `12345678`，地址 `http://192.168.4.1` |

网页里虽然还能选 Model Y L、Juniper、Model 3 等 Profile，但功能取舍和验证只针对 2022 款 Model Y。切到别的车型后，能力检测会自动禁掉不适用的模块。

---

## 3. 工作原理

### 3.1 数据通路

三条 CAN 各自跑一个 TWAI 接收任务，收到帧后进 `can_runtime.h` 统一分发：

```
车端帧 ──► TWAI RX (BODY / CHASSIS / PARTY)
              │
              ├─► vehicle_telemetry.h   只读解析，只更新内存里的状态，不回帧
              ├─► door_hazard.h         车门状态 → 双闪请求
              ├─► seat_control.h        0x4E2/0x4E3 位置反馈、物理按键、占位
              └─► lighting_runtime.h    0x249 拨杆、0x3F5 灯光状态、爆闪状态机
                        │
             各模块的发送请求 ──► canTxAdministrativeHold / moduleControlDisabled 仲裁
                        │
                        └─► TWAI TX（带回显过滤，避免把自己的帧当成车端状态）
```

所有车控发送都要过一道总闸：`moduleControlDisabled` 为真时，`canTxAdministrativeHold` 强制置位，任何模块都发不出去。只读遥测、网页、蓝牙、诊断不经过这个闸，所以关掉车控之后仍然能看数据。

### 3.2 远光爆闪手势（v2.5 改动）

输入是 BODY 上 `0x249 SCCM_leftStalk` 的 byte1 bits7..4，值为 `PULL` 表示拉杆。状态机在 `lighting/lighting_reference_pure.h` 的 `lightingHsGestureFeedPure()`，纯函数，不依赖 Arduino，可以直接在电脑上跑测试。

v2.4 及以前是 3 秒内连拉 3 次直接起爆，实车上偶尔会被误触发然后一直闪。v2.5 改成两段确认：

| 阶段 | 条件 | 结果 |
| --- | --- | --- |
| 计数 | 3 秒内 3 次上升沿，两次之间至少隔 40 ms | 进入等待长拉，**不启动** |
| 分离 | 第 3 次必须松开，`needRelease` 清零后才认下一次拉杆 | 第 3 次拉杆按住不放不算长拉 |
| 长拉 | 单独再拉一次并保持 ≥ 800 ms | `ARM`，开始 70 ms 间隔的远光爆闪 |
| 取消 | 长拉在 800 ms 前松手；或第 3 次之后 5 秒内没开始长拉 | 状态清零，不闪 |
| 停止 | 爆闪运行中再拉一次（600 ms 保护期后） | `DISARM` |
| 兜底 | 运行满 30 秒 | 自动停止 |

运行中如果拉杆还按着，会置 `strobeReleaseNeeded`，先补发一帧释放再停，避免车端以为拨杆卡住。

### 3.3 座椅

主驾位置反馈走 `0x4E2`，副驾走 `0x4E3`，都是 mux5 的四轴 12-bit 位置。控制帧是 `0x4F3 UI_frontSeatRequests`，每帧只写当前这一侧的 8 个轴位，byte2 放腰托，byte3 显式写 `UI_seatAdjustmentSource`（主驾 1，副驾 2），不依赖抓包模板。

按住方向键时每次下发 750 ms 的租约并自动续期，松手就停。支持四轴手动调节、四向腰托、5 种按摩（深压/波浪/揉捏/脉动/对角）、两档记忆（有人位/无人位）。自动便利进出只在 P 挡动作：检测到副驾有人且系安全带，调到有人位；P 挡静止、无人、解开安全带 1.5 秒后回无人位。操作车内实体按键（`0x3C2` 主驾 / `0x3C3` 副驾）时立即停手让行。

### 3.4 开门自动双闪

车门状态来自 `0x102/0x103`。开门后不直接写灯，而是等原车 `0x3C2` 的 MUX0 帧，在收到它之后 45 ms 的窗口内把自己的帧发出去，模拟按一下顶灯双闪实体键。然后读 `0x3F5` 的 bit4 确认双闪真的亮了，650 ms 冷却，最多重试 3 次。

这样做是因为 `0x3C2` 上还挂着换挡相关的东西，乱发会把车搞懵。所以发送窗口卡得很死，跟着原车的发送节奏走，带冷却和闭环确认；车主手动开/关双闪时立即让出控制权。最短点亮时长可选 0 / 2 / 5 / 10 / 30 秒或一直闪。

### 3.5 车控总开关（维修模式）

`moduleControlDisabled` 打开后所有车控发送暂停，效果等同于前面说的总闸。只允许在 P 挡关闭（关闭 = 停止发车控指令），状态存 NVS 的 `module/on`。适合修车、排查 CAN 问题时用。

### 3.6 TLSSC 免重启（0x331 缓存回放）

车机每次上电会读 `0x331 DAS_autopilotConfig` 并锁存，如果那一刻总线上没有补丁过的帧，就会把车标成「封禁」。固件的做法：

1. 把上一次补丁过的 `0x331` 载荷缓存到 NVS（每个上电周期最多写一次）；
2. 上电后 CAN B 就绪时开一个 60 秒窗口，以 10 Hz 把缓存帧补发回去；
3. 车自己开始发 `0x331`（2 秒内有新鲜帧）就立刻停手，回到跟随原厂；
4. `0x331` 静默 ≥ 6 秒又恢复，视为新一轮上电，重新开窗；
5. Model Y L 不补发，因为路由和字段语义没在实车上确认过。

没有缓存帧（第一次用）时什么都不发，页面显示「等待首帧」。接口是 `/api/tlssc-nr/status` 和 `/api/tlssc-nr/set`。

### 3.7 驾驶辅助

- **SmartShift 自动换挡**：识别 `0x678`（V13）和 `0x229`（V12）两种协议，按挡位和踏板状态自动发换挡请求，带 USS 雷达阈值预设（`smooth` 等）。
- **NAG 防握力提醒抑制**：A / B / C / H 四种模式，往转向柱扭矩帧里注入小扭矩，让车以为手在方向盘上。
- **连续 AP**：拨杆双击、滚轮单击、滚轮双击三种触发方式，由 `continuous_ap_fsm_pure.h` 的状态机决定何时补发 `0x249`。
- **其他**：DMS 驾驶员监控、ISA 限速提示抑制、召唤 TLSSC、踏板映射 `0x334`、AP 驾驶模式/动能回收、开门取消、R79 计时、自动变道、ULC。这些都是基线固件已有的，接口保留，网页「实验」页默认隐藏。

### 3.8 只读遥测和加速计时

`vehicle_telemetry.h` 只监听不发帧，统一走 `GET /api/vehicle/status`。每个信号带 `*Seen` 标记，超过时限就显示 `--`。

| 类别 | 来源 |
| --- | --- |
| 行车 | 挡位、刹车 `0x118`；车速 `0x257` |
| 电池 | SOC `0x292`（`0x33A UI_SOC` 兜底）、续航/理想续航/额定能耗 `0x33A`、电压电流功率 `0x132`、能量 `0x352`、BoL `0x392/0x292`、温度与电芯电压 `0x332`、温度 1 小时曲线 |
| 热管理 | `0x312`：散热功率、冷却液流量、进液目标温度、无流量请求 |
| 充电 | `0x204`：状态/故障、AC 当前与最大功率；`0x333`：限流、终止 SOC |
| 车身 | 车外温度 `0x321`、胎压胎温 `0x219/0x31F`、车门/前备箱/后备箱/喇叭 `0x2E1/0x102/0x103`、灯光 `0x3F5` |
| 温度 | 车机 CPU `0x353`、AP 板 `0x3FC` |
| 加速 | 由 `0x257` 车速算 0-100、0-60 和实时计时，最佳成绩存 NVS |

满充参考容量可以手动标定：`POST /api/vehicle/reference?kwh=xx.x`（30~150 kWh）。

### 3.9 板卡健康和启动黑匣子

`board_diag.h` 读 ESP32-P4 内部温度传感器（自动量程，≥65°C 偏热，≥78°C 高温），同时维护一个 `RTC_NOINIT_ATTR` + CRC32 的面包屑，每 2 秒更新一次，不写 Flash。重启后在 NVS 里留一条记录，保存最近 10 次启动的运行秒数、芯片温度、剩余堆和复位原因。Panic、看门狗、欠压复位之后能查到是哪一次、跑了多久、多热。接口 `GET /api/board/status`。

### 3.10 Wi-Fi 中继

板子同时开热点和 STA，STA 连家里路由器，做 NAPT 转发，让手机连热点也能上网。

- 网关探测：每 8 秒 TCP 连一次网关，连续 3 次失败才自愈重连；
- 外网探测：每 20 秒一次，只用于状态展示，不触发重连；
- STA 关联 15 秒还拿不到 IP 就重新关联；退避带 ±15% 抖动；不固定 BSSID，兼容 Mesh；
- 手动立即重连：`POST /api/wifi/uplink?reconnect=1`；
- 网段冲突（热点 192.168.4.1 和家里路由器撞网段）时一键把热点切到 `100.100.1.1`：`POST /api/wifi/radio?apIpMode=1`；
- 中继域名过滤：DNS 层黑白名单，可伪装联网检测域名，规则存 NVS。

状态里能看到 `gatewayOk / internetOk / gatewayRttMs / netRttMs / channel / autoHeals / nextRetryInSec / lastDropReason / subnetConflict`。

### 3.11 蓝牙桥和 App

固件里 `p4_ble_bridge.h` 起了一个 PCAN GATT 外设：

| UUID | 用途 |
| --- | --- |
| `5043414e-0001-…` | Service |
| `5043414e-0002-…` | CMD（写） |
| `5043414e-0003-…` | RSP（通知） |
| `5043414e-0004-…` | OTA（写无响应） |
| `5043414e-0005-…` | INFO（读） |

App 不直接实现业务逻辑。它把板子的 HTTP API 通过 GATT 隧道转发到板子自己的 `127.0.0.1:80`，页面里的 `fetch('/api/...')` 由 `ble-shim.js` 拦下来改走蓝牙，所以 App 和网页调的是同一套接口、同一套状态。

App 界面是 `apps/app_ui.html`，一个 5-Tab 的单页：总览 / 控制 / 车况 / 自动化 / 设备。原生壳只做三件事：WebView 容器、蓝牙、更新。Android 通过 `P4AppNative.invoke(method, argsJson, cbId)` 调原生，iOS 通过 `window.webkit.messageHandlers.p4app.postMessage`，回调统一走 `window.__p4AppResolve` / `window.__p4AppEvent`。

界面热更新：`p4-ui-update.json` 里带版本号、`minShell`、SHA-256 和整份 HTML。App 启动或手动检查时下载，校验通过就替换本地页面，下次启动生效，不用重装。当前 Shell 18，界面包 v19；App 启动后自动在线检查界面包，有新版且在空闲时自动应用并刷新，日常界面修改无需重装 IPA/APK。

### 3.12 在线更新

三条线互相独立：

| 更新对象 | 入口 | 流程 |
| --- | --- | --- |
| 界面包 | App「设备 → 检查更新」里的界面包分区 | 读仓库里的 `p4-ui-update.json` → 校验版本、`minShell`、SHA-256 → 替换本地 HTML |
| 固件 | 网页「在线刷机」/ App「固件升级」 | 网页：选 OTA `.bin` → 检查首字节 `0xE9` → `POST /update`（multipart 字段 `update`）→ 轮询 `/api/ota/status` 等重启；App：下载 Release 里的 `.OTA.` 固件 → 校验 `0xE9` 和 SHA-256 → 走 GATT OTA 写入 |
| App 自身 | App「设备 → 检查更新」里的 App 分区 | 比对 Release 版本号；Android 下载 APK 后交给系统安装器（`ApkProvider`），iOS 打开 Release 页自行签名安装。界面包与 App 在一次检查里分别执行、分别显示结果 |

固件 OTA 只接受 `app5M` 分区布局下的 OTA 包，不能拿 `FULLFLASH.merged.bin` 来刷，网页端会在上传前检查首字节并拒绝整包。刷机时板子暂停 CAN 发送并自动重启，配置和 NVS 保留。

---

## 4. 功能与接口

### 4.1 灯光（`GET /api/lighting/stats`、`POST /api/lighting/update?...`）

| 功能 | 参数 | 说明 |
| --- | --- | --- |
| AP 强制远光 | `apForcedHighBeam=0|1` | Autopilot 内推一次开启，再推一次恢复 |
| 远光爆闪手势 | `strobeGesture=0|1` | 3 秒内拉 3 次，松手后再长拉 0.8 秒起爆；运行中单拉停止，最长 30 秒 |
| 远光爆闪（立即） | `strobeActive=0|1` | 仅当前生效，重启不保留 |
| 喇叭联动远光 | `hornFlash=0|1` | 轻按闪 2 下，长按连闪，松手停 |
| 动态刹车灯 | `dynamicBrakeMode=0|1|2` | 关 / 轻踩 / 深踩 |
| 后雾灯领航 | `pilotMode=0|1|2|3` | 关 / 手势 20 闪 / 领航脉冲 / 领航常亮 |
| 倒车后雾灯 | `reverseRearFog=0|1` | 挂 R 自动点亮 `0x273` |
| 后雾灯爆闪 | `rearFogBurst=1` | 触发 20 次 |

### 4.2 座椅（`GET /api/seat/stats`、`POST /api/seat/config`、`POST /api/seat/action`）

`action=move|stop|save|recall|massage&side=L|R&slot=occ|unocc&mask=0x...&mode=0..5`，兼容旧参数 `save_unoccupied / recall_occupied / manual_start` 等。

### 4.3 车身与系统

| 模块 | 接口 |
| --- | --- |
| 开门双闪 | `GET /api/door-hazard/stats`、`POST /api/door-hazard/update?enabled=&doors=0..15&hold=0..600|forever` |
| 车控总开关 | `GET/POST /api/system/module-switch?enabled=0|1` |
| 电池预热 | `/api/preheat/stats|set`，目标 20.0~50.0°C |
| 自动转向灯 | `/api/blinkA/stats|enable|disable|delay` |
| 独立抓包 | `/api/capture/status|start|stop|clear|frames|export.csv` |
| 重启 | `POST /api/system/reboot` |

### 4.4 其他 API

| 模块 | 接口 |
| --- | --- |
| 车辆遥测 | `GET /api/vehicle/status`、`POST /api/vehicle/reference?kwh=`、`POST /api/vehicle/accel/reset` |
| 板卡健康 | `GET /api/board/status` |
| TLSSC 免重启 | `GET /api/tlssc-nr/status`、`POST /api/tlssc-nr/set` |
| Wi-Fi 中继 | `GET/POST /api/wifi/uplink`、`GET /api/wifi/uplink/scan`、`GET/POST /api/wifi/filter`、`GET/POST /api/wifi/radio`、`POST /api/wifi/apply` |
| 固件 | `POST /update`、`GET /api/ota/status`、`GET /api/system/stats` |
| 驾驶辅助 | `/api/smartshift/*`、`/api/nag/*`、`/api/pedalmap/*`、`/api/features/*`、`/api/summon/*`、`/api/continuous-ap/*`、`/api/driver-monitoring/*`、`/api/isa-suppression/*` |

完整路由在 `web_api.h` 的 `server.on(...)` 注册区。

---

## 5. 网页端

网页是板子内嵌的 gzip 页面（`index_html.h`，由 `dashboard_source.html` 和 `zh-CN/dashboard_source.zh-CN.html` 生成），连热点打开 `http://192.168.4.1` 就能用。

v2.5 把设置页收了一下，原来一长串卡片现在是三个入口：

- **无线与网络**：热点与射频、Wi-Fi 中继、中继域名过滤合在一个面板里，AP 和 STA 一起配；
- **在线刷机**：独立的刷机页，选文件、校验、上传进度、等待重启都在这一页完成；
- **抓包与诊断**：独立抓包、CAN GPIO、系统诊断、重启板子合在一起；
- **关于与致谢**：版本信息和上游致谢。

网页的配色、卡片和底部导航按 App 的样子统一了：浅灰底、白卡片、黑色圆形快捷按钮、细线图标。App 和网页共用同一套 API，状态一致。

---

## 6. 快速开始

### 6.1 烧录固件

1. **网页 OTA（保留配置）**：连 `P4-CAN` 热点 → 打开 `http://192.168.4.1` → 设置 → 在线刷机 → 选 `Final-Build/P4CAN-Link.C6.zh-CN.OTA.v2.5.11.bin`（英文用 `en`）→ 开始刷机 → 等板子重启。
2. **USB 整包（首次烧录或救砖）**：

   ```bash
   esptool.py --chip esp32p4 -p COMx -b 460800 write_flash 0x0 P4CAN-Link.C6.zh-CN.FULLFLASH.v2.5.11.merged.bin
   ```

3. 首次启动后连热点，在网页里选车型 **Model Y Legacy**，确认三路 CAN 状态都是在线。

### 6.2 手机 App

- **Android**：装 `Final-Build/P4CAN-Link.Android.v2.6.3.apk`（已签名）。首次要允许安装未知来源应用，打开后授权蓝牙，App 会引导扫描并连接 `P4CAN Link`。
- **iOS**：`Final-Build/P4CAN-Link.iOS.v2.6.3-unsigned.ipa` 没有签名，用 Sideloadly / AltStore / 爱思助手配合 Apple ID 签完再装。免费账号 7 天过期，到期重签。
- 连上之后不需要 Wi-Fi，所有 `/api/*` 都走蓝牙隧道。

### 6.3 在线更新

- 界面包：仓库根目录的 `p4-ui-update.json`，当前 v19，`minShell=16`（兼容 App 2.6.1/2.6.2 直接热更新）。App 里点检查更新即可，公开仓库不需要 Token。
- 固件：App 里点检查新固件，会读 `HalfBilt/P4CAN-Link` 最新 Release 里的 `.OTA.` 文件。
- 重新生成界面包：

  ```bash
  python tools/make_ui_update.py --version 8 --min-shell 8 --log "更新说明"
  ```

---

## 7. 构建

```bash
# 中英文 C6 固件（OTA + 整包），同时更新 Final-Build/manifest.json
python tools/build_release.py --cli ../tools/arduino-cli/arduino-cli.exe --hosted C6 --languages zh-CN en

# 单独重新生成内嵌网页
python tools/build_dashboard.py --language zh-CN
python tools/build_dashboard.py --language en

# 重新生成界面热更新包
python tools/make_ui_update.py --version 8 --min-shell 8 --log "更新说明"
```

- Android / iOS 由 `.github/workflows/build-apps.yml` 在云端编译，`apps/**` 有改动就触发：Android 出签名 APK，iOS 出未签名 ARM64 IPA。
- 本地看 App 界面：浏览器直接打开 `apps/app_ui.html?demo=1`，进预览模式，所有控件都能点。
- 爆闪手势的状态机不依赖硬件，可以单独在电脑上编译测试，测试用例覆盖了三连拉不启动、必须释放、800 ms 长拉、提前松手取消、5 秒超时、第 3 次长按不算长拉、运行中单拉停止等。

---

## 8. 目录结构

```text
P4CAN-Fusion/
├── P4CAN-Link.ino              # 固件入口（setup/loop、任务）
├── vehicle_profile.h           # 车型、拓扑、能力
├── lighting/                   # 灯光模块（lighting_reference_pure.h 是纯逻辑）
├── automatic_shift/            # SmartShift
├── seat_control.h / _pure.h    # 座椅控制、记忆、腰托、按摩
├── door_hazard.h               # 开门自动双闪
├── module_switch.h             # 车控总开关
├── vehicle_telemetry.h         # 只读遥测、加速计时
├── board_diag.h                # 芯片温度、启动黑匣子
├── p4_uplink.h / p4_dns_filter.h
├── p4_ble_bridge.h             # PCAN GATT 蓝牙桥（HTTP 隧道 + OTA）
├── web_api.h / can_runtime.h   # Web API 与 CAN 分发
├── zh-CN/                      # 中文网页源码与演示页
├── dashboard_source.html       # 英文网页源码
├── index_html.h                # 内嵌 gzip 网页
├── Final-Build/                # OTA、整包、APK、IPA、manifest.json
├── p4-ui-update.json           # App 界面热更新包
├── web/                        # 电脑浏览器可直接打开的演示页
├── apps/
│   ├── app_ui.html             # 5-Tab 界面（Android/iOS 共用）
│   ├── android/                # Android 原生壳（Shell 18）
│   └── ios/                    # iOS 原生壳（Shell 18）
├── docs/                       # 协议说明、界面 JSON 格式、截图
├── tools/                      # build_release.py / build_dashboard.py / make_ui_update.py
└── keystore/fusion.p12         # Android 发布签名
```

---

## 9. 致谢

```text
@06066060606060 — P4can-universal-unlock：P4-CAN 通用底层框架与 v3.29.3 基线。
@baicyber — P4can-No-Reboot：0x331 TLSSC 缓存回放免重启思路、唤醒诊断与蓝牙管理架构。
@kl79613 — P4Can-automatic-shifting：SmartShift 自动换挡核心引擎（MIT）。
@lipanlp — Tesla-P4CAN-Ultra：动力电池健康监控、芯片温控与板卡启动黑匣子参考（GPL-3.0）。
@lingxin7377 — P4CAN-ProMax：驻车空调干燥等功能思路参考。
@dalathegreat — Battery-Emulator：特斯拉 BMS CAN 帧解码参考。
flipper-tesla-fsd：0x331 TLSSC 恢复原理参考。
```

另外这些项目也帮了很多：

- **VictorHall6055/P4can-universal-noreboot-plus**：直接基线，以及上游贡献者一缕微光、LP_YL、XBmod、Frizull、3dfx、SupXL。
- **Kaiser-DMr/p4can-firmware-ban-reboot-fix**：修复版座椅、开门双闪、模块总开关、遥测字段。
- **joshwardell/Model3CAN**（MIT）、**commaai/opendbc**：CAN 信号位核对。
- **Espressif esp_hosted / ESP-IDF**：P4 + C6 的 SDIO Wi-Fi 和网络自愈参考。

出处和许可证见 [THIRD_PARTY.md](THIRD_PARTY.md)。

---

## 10. 免责声明

1. 本项目和 Tesla, Inc. 没关系。Tesla、Model 3、Model Y、Autopilot、FSD 是 Tesla 的商标。
2. 改 CAN 报文会影响灯光、辅助驾驶提示、座椅和车身状态，也可能影响保修和当地法规。
3. 只在封闭场地或台架上测。涉及座椅、换挡、灯光、召唤、辅助驾驶的功能，确认周围安全，随时准备接管。
4. 座椅、开门双闪、灯光、模块开关这些基于社区逆向和上游实现，没有在每一台 2022 款 Model Y 上逐项实车验证，第一次用请一项一项确认。
5. 用了就表示你明白并自己承担后果。
