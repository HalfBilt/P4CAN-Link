# P4CAN Link

面向 **2022 款 Model Y（Model Y Legacy）** 定制的特斯拉 CAN 扩展固件、网页后台与 Android / iOS 双通道 App。  
硬件平台为 **ESP32-P4 + ESP32-C6**（32 MB Flash，v3.2 板卡），接入车身三路 CAN：`BODY`、`CHASSIS`、`PARTY`。

- **正式版本**：固件 `v3.0.3-Link`（2022 Model Y 精简专版，蓝牙/Wi-Fi/OTA 全面稳定性加固） / App `3.0.3`（Shell 18） / 界面热更新包 `v30003`
- **项目地址**：https://github.com/HalfBilt/P4CAN-Link
- **开源协议**：GPL-3.0-or-later，详见 [LICENSE](LICENSE) 与 [THIRD_PARTY.md](THIRD_PARTY.md)
- **适用车型**：2022 款 Model Y（Profile 3，HW3，怀挡拨杆，热泵）

> 本项目仅用于封闭场地和台架测试。涉及灯光、座椅、换挡、辅助驾驶提示的功能都会影响实车状态，使用前请确认周边安全并随时准备接管，风险自负。

## 在线演示

- **演示地址**：https://halfbilt.github.io/P4CAN-Link/demo/ （模拟数据，可直接在浏览器体验 App 界面和网页后台）
- 本地生成演示页：`python tools/build_demo.py`，然后打开 `docs/demo/index.html`。

## 界面预览

| 总览 | 车控 | 座椅 | 车况 |
| :---: | :---: | :---: | :---: |
| <img src="docs/img/app-home.jpg" width="210"> | <img src="docs/img/app-control.jpg" width="210"> | <img src="docs/img/app-seat.jpg" width="210"> | <img src="docs/img/app-car.jpg" width="210"> |
| **智驾** | **设备** | **网页 · 系统设置** | **网页 · 在线刷机** |
| <img src="docs/img/app-auto.jpg" width="210"> | <img src="docs/img/app-device.jpg" width="210"> | <img src="docs/img/web-settings.jpg" width="210"> | <img src="docs/img/web-ota.jpg" width="210"> |

网页后台其余页面：

| 网页 · 首页 | 网页 · 无线与网络 | 网页 · 抓包与诊断 |
| :---: | :---: | :---: |
| <img src="docs/img/web-home.jpg" width="260"> | <img src="docs/img/web-network.jpg" width="260"> | <img src="docs/img/web-tools.jpg" width="260"> |

---

## 1. 设计思路：为什么做 2022 Model Y 精简版

本项目基于 `VictorHall6055/P4can-universal-noreboot-plus` 二次开发。用过这类 P4-CAN 盒子的车主都知道两个痛点：

1. **连接麻烦**：纯网页后台每次都要切手机 Wi-Fi 连热点，切完手机还没外网；纯蓝牙连接速度又慢，轮询和刷机都偏卡。
2. **功能越堆越容易重启**：固件需要保 CAN 总线时序稳定，把各代车型的实验功能全打开，反而增加中断负担和竞态风险。

所以 `v2.6.0-Link` 做了两件核心的事：

- **蓝牙 + Wi-Fi 智能双通道**：平时连上蓝牙就行，板子拿到局域网或热点 IP 后会通过蓝牙主动推给手机 App；只要手机和板子在同一个 Wi-Fi（或连着板子热点），App 自动切到高速 Wi-Fi 直连；Wi-Fi 不可达或断开时，毫秒级自动回退到蓝牙隧道，全程不用手动折腾 IP。
- **针对 2022 款 Model Y 裁剪冗余（`P4_MY22_LEAN`）**：
  - **保留**：TLSSC 免重启（0x331 缓存回放）、NAG、连续 AP、SmartShift 自动换挡、自动转向灯、电池预热、灯光控制（远光爆闪/AP 远光/动态刹车/后雾灯）、开门自动双闪、四轴座椅调节 + 两档记忆 + 自动便利进出 + 主驾腰托、全车只读遥测与 0-100 计时、芯片温控与启动黑匣子、Wi-Fi 上游中继、BLE 蓝牙桥。
  - **精简禁用**：座椅按摩（22 款原车硬件不支持）、副驾腰托（22 款简配无硬件）、国家/地图地区覆写（`0x7FF`/`0x238` 额外监听开销）、EU ISA 限速音抑制（国内车型不适用）、FSD 可视化覆写（会干扰 AP 状态）。
  - **开箱即用**：首次上电（无 NVS 配置时）默认写入 `Model Y Legacy`（Profile 3、三路标准拓扑、怀挡拨杆），免去清 NVS 后每次重选车型。

---

## 2. 硬件与编译环境

| 项目 | 说明 |
| --- | --- |
| 硬件平台 | ESP32-P4 + ESP32-C6（ESP-Hosted over SDIO），32 MB Flash，板卡 v3.2 |
| 编译 FQBN | `esp32:esp32:esp32p4:ChipVariant=postv3,FlashSize=32M,PartitionScheme=app5M_fat24M_32MB,PSRAM=enabled,USBMode=hwcdc,CDCOnBoot=cdc,FlashMode=qio` |
| Arduino-ESP32 | 固定使用 **3.3.12**（3.3.13 的 TWAI 驱动有兼容问题，不要升级） |
| 三路 CAN | `BODY` / `CHASSIS` / `PARTY`，默认引脚见 `pin_config.h`，支持在网页「抓包与诊断 → CAN GPIO」修改 |
| 默认热点 | SSID `P4-CAN`，密码 `12345678`，默认地址 `http://192.168.4.1`（冲突时可一键切 `100.100.1.1`） |

---

## 3. 核心工作原理

### 3.1 蓝牙 + Wi-Fi 智能双通道切换

很多时候板子连了家里的路由器或者手机热点，每次分配到的局域网 IP 都不一样，纯 Wi-Fi 方案每次都得去查 IP。这里的解决思路是用蓝牙做「发现层 + 保底通道」，用 Wi-Fi 做「高速数据通道」：

```text
                       ┌── Wi-Fi 直连可达 (HTTP, 3.5s 超时) ──► 板子 Web Server (:80)
手机 App (ble-shim.js) ┤
                       └── Wi-Fi 不可达 / 失败瞬间回退 ────────► PCAN GATT 蓝牙隧道 ──► 127.0.0.1:80
                                      ▲
                                      │ 板子每秒检测 AP/STA IP 变化
                                      │ 主动通过 RSP Notify 推送 "ip ap=... sta=..."
                                      └──────────────────────── p4_ble_bridge.h
```

1. **GATT 服务定义**（`p4_ble_bridge.h`）：
   - Service：`5043414e-0001-…`
   - `CMD`（`0002`，Write）：手机下发封装的 HTTP 请求或控制指令
   - `RSP`（`0003`，Notify）：板子回传 HTTP 响应分片，以及实时事件推送
   - `OTA`（`0004`，Write Without Response）：蓝牙 OTA 固件数据流
   - `INFO`（`0005`，Read）：包含固件版本、热点 IP 和 STA IP（`ap=<apIp>|sta=<staIp>`）
2. **动态 IP 推送**：板子每 1 秒检查一次 `apIp` 和 `staIp`。一旦路由器重新分配了 IP 或切换了热点网段，固件立刻刷新 `INFO` 特征值，并经 `RSP` 推送 `ip ap=<apIp> sta=<staIp>\n`；同时 `/api/state` 也返回当前 `apIp` 与 `staIp`。
3. **透明路由与毫秒回退**（`ble-shim.js`）：App 界面和网页后台共用同一套 `/api/*` 接口。`ble-shim.js` 拦截所有请求：只要 Wi-Fi 探测可达，无论状态轮询还是控制命令都优先走 Wi-Fi；一旦单次请求超时或断开，立即标记 Wi-Fi 不可达并自动切回蓝牙隧道，操作不卡死。
4. **防卡死与异常保护**：
   - BLE 桥任务优先级控制在 `1`，低于 CAN 核心任务，不抢占实时帧收发；
   - 蓝牙断开时采用延迟标志位 `p4BleLinkDownPending` 在任务循环内清理，不在 NimBLE 回调里直接操作互斥锁；
   - 蓝牙 OTA 中途断连时，`p4BleOtaAbortAndRecover()` 自动中止 `Update` 会话并恢复服务；
   - 即使 CAN 引脚配置错误进入安全恢复模式，系统仍会拉起蓝牙桥，方便手机连上恢复配置。

### 3.2 CAN 总线架构与防重启机制

三路 CAN 各自运行独立 TWAI 接收任务，统一进入 `can_runtime.h` 分发：

```text
车端报文 ──► TWAI RX (BODY / CHASSIS / PARTY)
               │
               ├─► vehicle_telemetry.h   只读解码（电池/胎压/热管理/加速），不回帧
               ├─► door_hazard.h         车门状态 → 同步窗口触发双闪
               ├─► seat_control.h        0x4E2/0x4E3 位置反馈、实体键让行、占位检测
               └─► lighting_runtime.h    0x249 拨杆手势、0x3F5 状态、爆闪状态机
                         │
              各模块 TX 请求 ──► moduleControlDisabled（维修总闸）& canTxBarrierMutex 仲裁
                         │
                         └─► TWAI TX（带回显过滤，防止把自发帧误判为车端状态）
```

**防重启与并发保护要点**：
- **TLSSC 优先让路**：`P4_TLSSC_NR_PRIORITY_YIELD` 宏挂载在座椅、开门双闪等低优先级服务入口，在 `0x331` 免重启补发窗口内主动让出总线时间片。
- **临界区最小化**：`door_hazard.h` 使用独立自旋锁 `portMUX_TYPE doorHzMux` 保护跨核共享状态，且绝不在临界区内调用 NVS、串口日志或 CAN 发送；发帧前非阻塞尝试 `canTxBarrierMutex`，拿不到锁直接下一周期重试，避免看门狗复位。
- **车控总开关（维修模式）**：关闭 `moduleControlDisabled` 后强制置位 `canTxAdministrativeHold`，切断所有车控 CAN 发送（仅 P 挡可关闭，状态存 NVS `module/on`），但只读遥测、网页、蓝牙和诊断保持正常，方便进店维保或查障。

### 3.3 TLSSC 免重启（0x331 缓存回放）

车机每次上电都会读取并锁存 `0x331 DAS_autopilotConfig`。如果上电瞬间总线上没有补丁帧，车机就会触发状态异常。固件的处理流程：

1. 将上一次生效的 `0x331` 载荷写入 NVS（每个上电周期最多写一次，保护 Flash）；
2. 上电后 CAN B 就绪即开启 60 秒窗口，以 10 Hz 回放缓存帧；
3. 一旦检测到车端发出新鲜 `0x331`（2 秒内有帧），立即停发并切回跟随原车；
4. 若 `0x331` 静默超过 6 秒后重新出现，判定为新一轮上电，重新开窗。

首次使用尚未缓存过帧时不会乱发，界面显示「等待首帧」。

### 3.4 远光爆闪防误触手势

输入取自 BODY 总线 `0x249 SCCM_leftStalk`（byte1 bits7..4 为 `PULL`），逻辑封装在纯函数 `lighting/lighting_reference_pure.h` 的 `lightingHsGestureFeedPure()` 中，采用两段确认防止日常闪灯误触发：

| 阶段 | 触发条件 | 动作 |
| --- | --- | --- |
| 计数 | 3 秒内连拉 3 次（间隔 ≥ 40 ms） | 进入等待长拉状态，**此时不爆闪** |
| 释放分离 | 第 3 次必须松手（`needRelease` 清零） | 防止第 3 次按住不放直接误触 |
| 长拉启动 | 单独再拉一次并保持 ≥ 800 ms | 启动 70 ms 间隔远光爆闪 |
| 自动取消 | 长拉不足 800 ms 松手，或超过 5 秒未长拉 | 状态清零 |
| 停止与兜底 | 运行中再拉一次（600 ms 保护期后）停止；最长 30 秒自动停 | 结束时如仍按住拨杆会补发释放帧 |

### 3.5 座椅控制（2022 Model Y 适配）

- **位置反馈与控制**：主驾读 `0x4E2`、副驾读 `0x4E3`（mux5 四轴 12-bit 位置）；发控制帧 `0x4F3 UI_frontSeatRequests`，显式写入 `UI_seatAdjustmentSource`（主驾 1 / 副驾 2），不依赖录包模板。
- **操作保护**：手动点动按住时每次下发 750 ms 租约并自动续期，松手即停；检测到原车实体按键（`0x3C2` / `0x3C3`）立刻让行。
- **记忆与便利进出**：支持有人位 / 无人位两档记忆。自动便利进出仅在 P 挡生效：副驾有人且系安全带自动移到有人位；P 挡静止、无人且解开安全带 1.5 秒后退回无人位。
- **22 款精简**：仅主驾保留四向腰托控制，副驾腰托与全车座椅按摩在固件与界面层同步关闭。

### 3.6 开门自动双闪

读取 `0x102`/`0x103` 车门状态。由于 `0x3C2` 同时承载换挡相关信号，直接硬发容易引起总线冲突，因此固件监听原车 `0x3C2` MUX0 帧，在收到后的 **45 ms 同步窗口**内发帧模拟按下双闪开关，再读 `0x3F5` bit4 做闭环确认（650 ms 冷却，最多重试 3 次）。车主手动开关双闪时立即交还控制权；关闭功能时自动清理残留状态。

### 3.7 驾驶辅助、只读遥测与板卡黑匣子

- **驾驶辅助**：保留 SmartShift 自动换挡（兼容 `0x678` V13 / `0x229` V12，带 `smooth` 平顺预设）、NAG（A/B/C/H 四模式）、连续 AP（`continuous_ap_fsm_pure.h`，支持拨杆双击/滚轮单击/滚轮双击）、自动转向灯、电池预热、DMS、R79、自动变道与踏板映射。
- **只读遥测与加速计时**（`vehicle_telemetry.h`）：纯监听不发帧，覆盖挡位/刹车（`0x118`）、车速与 0-100 / 0-60 加速计时（`0x257`，最佳成绩存 NVS）、电池 SOC/电压电流功率/电芯温差与 1 小时温度曲线（`0x292`/`0x33A`/`0x132`/`0x352`/`0x332`）、热管理（`0x312`）、充电（`0x204`/`0x333`）、胎压胎温（`0x219`/`0x31F`）、车机与 AP 板温度（`0x353`/`0x3FC`）。支持手动标定满充参考容量（30~150 kWh）。
- **芯片温控与启动黑匣子**（`board_diag.h`）：监控 ESP32-P4 芯片温度（≥65°C 偏热，≥78°C 高温），每 2 秒往 `RTC_NOINIT_ATTR` + CRC32 写一次运行面包屑（不磨损 Flash），异常复位后自动把最近 10 次启动的运行时间、温度、剩余堆和复位原因记入 NVS，方便排查重启原因。
- **Wi-Fi 上游中继**（`p4_uplink.h` / `p4_dns_filter.h`）：AP + STA 并发加 NAPT 转发，让连着板子热点的设备也能上网；每 8 秒探测网关（连败 3 次自愈重连）、不锁 BSSID 兼容 Mesh、热点与上级路由器网段冲突时一键切 `100.100.1.1`，支持 DNS 层域名过滤。

### 3.8 三条独立在线更新通道（日常更新免连电脑）

安装好正式版后，后续升级全部可以在 App 内完成：

| 更新内容 | 入口 | 原理说明 |
| --- | --- | --- |
| **App 界面热更新** | 设备 → App 与界面热更新 | 读取仓库 `p4-ui-update.json`，校验版本号、`minShell` 和 SHA-256 后替换本地页面；App 启动后和切回前台时也会在空闲状态自动静默更新，改界面不用重装 APK/IPA |
| **板载固件 OTA** | App「设备 → 固件升级」或网页「在线刷机」 | 读取仓库 `ota/manifest.json` 和 Release 中的 `.OTA.bin`，校验文件头 `0xE9` 与 SHA-256，经 Wi-Fi 或蓝牙 GATT 写入；刷写期间自动暂停车控 CAN 发送，完成后重启并保留全部 NVS 配置 |
| **App 原生壳更新** | 设备 → App 与界面热更新 | 检查最新 Release；Android 直接下载 APK 调起系统安装器，iOS 跳转 Release 页面签名安装 |

> 固件 OTA 只支持 `.OTA.bin` 增量应用包，请勿上传 `FULLFLASH.merged.bin` 整包（网页端和 App 均会在刷写前校验拦截）。

---

## 4. 快速上手

### 4.1 刷写固件

- **首次 USB 烧录（或救砖）**：使用 `Final-Build/P4CAN-Link.C6.zh-CN.FULLFLASH.v2.6.0.merged.bin`（英文版为 `en`）：

  ```bash
  esptool.py --chip esp32p4 -p COMx -b 460800 write_flash 0x0 P4CAN-Link.C6.zh-CN.FULLFLASH.v2.6.0.merged.bin
  ```

- **已有旧版在线升级（保留配置）**：
  - **方式一（推荐）**：打开手机 App → 设备 → 固件升级 → 在线检查新固件 → 一键升级。
  - **方式二**：连接热点 `P4-CAN`（密码 `12345678`）→ 浏览器访问 `http://192.168.4.1` → 设置 → 在线刷机 → 上传 `P4CAN-Link.C6.zh-CN.OTA.v2.6.0.bin`。

首次启动会自动初始化为 **2022 Model Y Legacy（Profile 3）**，上车后在首页或设备页确认三路 CAN 均为在线即可。

### 4.2 安装手机 App

- **Android**：安装 `Final-Build/P4CAN-Link.Android.v3.0.3.apk`（已签名），首次授予蓝牙和附近设备权限，点击「扫描并连接」即可。
- **iOS**：`Final-Build/P4CAN-Link.iOS.v3.0.3-unsigned.ipa` 为未签名包，使用 Sideloadly / AltStore / 爱思助手等工具用个人 Apple ID 签名安装。

---

## 5. 主要 Web API 一览

App 与网页后台共用以下接口（完整路由见 `web_api.h`）：

| 模块 | 接口 |
| --- | --- |
| 综合状态与短命令 | `GET /api/state`（`?full=1` 全量）、`POST /api/cmd` |
| 灯光 | `GET /api/lighting/stats`、`POST /api/lighting/update` |
| 座椅 | `GET /api/seat/stats`、`POST /api/seat/config`、`POST /api/seat/action` |
| 开门双闪 / 预热 / 转向灯 | `/api/door-hazard/*`、`/api/preheat/*`、`/api/blinkA/*` |
| 驾驶辅助 | `/api/tlssc-nr/*`、`/api/smartshift/*`、`/api/nag/*`、`/api/continuous-ap/*`、`/api/pedalmap/*`、`/api/features/*`、`/api/summon/*`、`/api/driver-monitoring/*` |
| 车辆遥测与加速 | `GET /api/vehicle/status`、`POST /api/vehicle/reference?kwh=`、`POST /api/vehicle/accel/reset` |
| 板卡健康与维护 | `GET /api/board/status`、`/api/system/module-switch`、`/api/system/reboot`、`/api/capture/*` |
| 网络与中继 | `/api/wifi/uplink`、`/api/wifi/uplink/scan`、`/api/wifi/filter`、`/api/wifi/radio`、`/api/wifi/apply` |
| 固件 OTA | `POST /update`、`GET /api/ota/status` |

---

## 6. 本地构建与发布

```bash
# 1. 重新生成中英文内嵌网页（index_html.h）并校验
python tools/build_dashboard.py --language zh-CN
python tools/build_dashboard.py --language en
node tools/check_dashboard_ui.js

# 2. 生成 App 界面热更新包（p4-ui-update.json）
python tools/make_ui_update.py --version 20 --min-shell 16 --log "v2.6.0 正式版界面"

# 3. 编译中英文 C6 固件（同时输出 OTA 与 FULLFLASH 整包并更新 manifest）
python tools/build_release.py --cli ../tools/arduino-cli/arduino-cli.exe --hosted C6 --languages zh-CN en
```

- Android APK 与 iOS IPA 由 `.github/workflows/build-apps.yml` 在 `apps/**` 变更时自动云端构建。
- 浏览器直接打开 `apps/app_ui.html?demo=1` 可在无板卡环境下预览和调试 App 界面。

---

## 7. 仓库目录结构

```text
P4CAN-Link/
├── P4CAN-Link.ino              # 固件主入口、任务启动与 22 款 Model Y 默认配置
├── vehicle_profile.h           # 车型 Profile、CAN 拓扑与能力矩阵
├── can_runtime.h / web_api.h   # 三路 CAN 分发与统一 HTTP API
├── p4_ble_bridge.h             # PCAN GATT 蓝牙桥、动态 IP 推送与 BLE OTA
├── p4_uplink.h / p4_dns_filter.h  # Wi-Fi 上游中继（NAPT）与 DNS 过滤
├── lighting/                   # 灯光控制与远光爆闪纯状态机
├── automatic_shift/            # SmartShift 自动换挡引擎
├── seat_control.h / _pure.h    # 座椅四轴、记忆、自动便利进出与主驾腰托
├── door_hazard.h               # 开门自动双闪（45ms 同步窗口 + 闭环确认）
├── module_switch.h             # 车控总开关（维修模式）
├── vehicle_telemetry.h         # 全车只读遥测与 0-100 加速计时
├── board_diag.h                # 芯片温度监控与 RTC 启动黑匣子
├── dashboard_source.html       # 英文网页后台源码
├── zh-CN/                      # 中文网页后台源码
├── index_html.h                # 编译内嵌的 gzip 网页
├── apps/
│   ├── app_ui.html             # Android / iOS 共用 5-Tab 界面源码
│   ├── android/                # Android 原生壳（Shell 18）与 ble-shim.js
│   └── ios/                    # iOS 原生壳（Shell 18）与 ble-shim.js
├── p4-ui-update.json           # App 界面在线热更新包
├── ota/                        # App 在线检查使用的固件清单
├── Final-Build/                # 编译输出的 OTA / 整包 / APK / IPA
├── docs/                       # 协议文档、演示页与截图
└── tools/                      # 编译、网页打包、UI 热更新与校验脚本
```

---

## 8. 开源致谢

本项目站在多位社区开发者的成果之上，完整出处、修改边界与许可证说明请查看 [THIRD_PARTY.md](THIRD_PARTY.md)：

- **VictorHall6055 / P4can-universal-noreboot-plus**：直接固件基线及上游社区贡献者
- **06066060606060 / P4can-universal-unlock**：P4-CAN 通用底层框架
- **baicyber / P4can-No-Reboot & P4can-Bluetooth**：0x331 TLSSC 缓存回放思路、蓝牙桥与界面热更新参考
- **Kaiser-DMr / p4can-firmware-ban-reboot-fix**：座椅控制、开门双闪与车控总开关参考
- **kl79613 / P4Can-automatic-shifting**：SmartShift 自动换挡核心引擎（MIT）
- **lipanlp / Tesla-P4CAN-Ultra**：电池健康监控、芯片温控与启动黑匣子参考（GPL-3.0）
- **dalathegreat / Battery-Emulator**、**joshwardell / Model3CAN**、**commaai / opendbc**：CAN 信号解码核对

---

## 9. 免责声明

1. 本项目与 Tesla, Inc. 无任何关联；Tesla、Model Y、Autopilot、FSD 均为 Tesla, Inc. 商标。
2. 任何对车辆 CAN 总线的读取或写入操作都可能影响车辆功能、质保或当地道路法规合规性。
3. 请仅在封闭场地或台架环境下测试；涉及灯光、座椅、换挡和辅助驾驶的功能，请先确认周边安全并随时接管。
4. 使用本项目即表示你已充分了解相关风险并自行承担全部责任。
