# 第三方代码与致谢 / Third-party code & attribution

P4CAN Link 基于开源社区的多个项目构建。所有原始版权与许可证归各自作者所有；在按要求致谢的同时，我们尽量不在产品界面、功能命名与外部宣传中保留非必要的外部品牌痕迹。


## 0. 指定致谢名单（v2.1 起）

@06066060606060 — P4can-universal-unlock：P4-CAN 通用底层框架与 v3.29.3 基线。
@baicyber — P4can-No-Reboot：0x331 TLSSC 缓存回放免重启思路、唤醒诊断与蓝牙管理架构。
@kl79613 — P4Can-automatic-shifting：SmartShift 自动换挡核心引擎（MIT）。
@lipanlp — Tesla-P4CAN-Ultra：动力电池健康监控、芯片温控与板卡启动黑匣子参考（GPL-3.0）。
@lingxin7377 — P4CAN-ProMax：驻车空调干燥等功能思路参考。
@dalathegreat — Battery-Emulator：特斯拉 BMS CAN 帧解码参考。
flipper-tesla-fsd：0x331 TLSSC 恢复原理参考。
基础固件与上游贡献者：VictorHall6055（P4can-universal-noreboot-plus）及 P4-CAN 社区。

- **joshwardell/Model3CAN**（MIT）：`Model3CAN.dbc` 信号位定义参考。
- **commaai/opendbc**：特斯拉 CAN 信号定义交叉核对参考。
- **Espressif esp_hosted / ESP-IDF**：ESP32-P4 + ESP32-C6 SDIO Wi-Fi 与网络自愈机制参考。

## 1. 核心固件来源（GPL-3.0-or-later）

1. **[VictorHall6055/P4can-universal-noreboot-plus](https://github.com/VictorHall6055/P4can-universal-noreboot-plus)**
   - 本项目固件功能、Web API、CAN 驱动与原始仪表盘的直接基线。
   - 维护者与贡献者署名：一缕微光、LP_YL、XBmod、Frizull、3dfx、SupXL。
2. **[CARyanChan/P4can-universal-noreboot](https://github.com/CARyanChan/P4can-universal-noreboot)**（`v3.35.3-norestart2`，GPL-3.0-or-later）
   - 核心上游基线：TLSSC 防重启（`tlssc_norestart.h` `0x331` 高优先级回放）、三路 TWAI CAN 控制器驱动、CAN GPIO 运行时重映射、R79 计时修复、SmartShift、电池预热、Continuous AP、自动转向灯、服务模式等。
3. **[06066060606060/P4can-universal-unlock](https://github.com/06066060606060/P4can-universal-unlock)**（GPL-3.0-or-later）
   - 更早期的上游固件基础（universal-unlock 系列）。
4. **[kl79613/P4Can-automatic-shifting](https://github.com/kl79613/P4Can-automatic-shifting)**
   - SmartShift 自动换挡逻辑来源（经上游固件引入）。
5. **i520e3e4/p4can-unlock-more**（上游 README 中声明的新增部分参考规格 / 功能灵感来源）
   - 部分灯光交互（喇叭联动远光等概念）在早期上游固件中的参考来源。P4CAN Link 仅沿用基线固件自身已实现并开放的功能。

## 2. 视觉风格参考（仅界面视觉，不含功能代码）

- **[lipanlp/Tesla-P4CAN-Ultra](https://github.com/lipanlp/Tesla-P4CAN-Ultra)**
  - P4CAN Link 仅借鉴其网页端的视觉风格与配色语言（蓝白渐变、圆角白卡片、大号标题字、胶囊底部导航与蓝色选中态），并重新实现于独立 CSS 主题层 `fusionTheme`（见 `scripts` 主题生成记录与各 HTML 内 `<style id="fusionTheme">`）。
  - **未复制、未合并**该项目的任何功能模块、CAN 注入逻辑、额外接口（如 `/api/ultra/...`）或页面脚本。

## 3. App 架构与蓝牙控制参考

- **[baicyber/P4can-No-Reboot](https://github.com/baicyber/P4can-No-Reboot)**（MIT / 见原仓库）
  - 「原生 WebView 壳 + JSON 界面热更新」的机制思路来源（本项目的 JSON 结构、`minShell` 约束与本地持久化为独立重新实现，未使用其签名私钥体系，也不与其更新服务器互通）。
  - 上游固件谱系中 MIT 许可模块 `p4_uplink.h`（Wi-Fi 中继）与 `feifan_capture.h`（独立抓包）的早期来源，其文件内 MIT 版权头保持原样。
- **[baicyber/P4can-Bluetooth](https://github.com/baicyber/P4can-Bluetooth)**
  - 手机端蓝牙直连控制方式与交互体验的参考。本项目的 PCAN GATT 服务（`5043414e-...`）、HTTP 隧道帧格式与 OTA 协议为本项目自行设计并在 `p4_ble_bridge.h` 中实现。

## 4. 基础平台与许可证

- **ESP32 Arduino Core**（Espressif，LGPL-2.1 / Apache-2.0 及各自组件许可）与 **NimBLE / Bluedroid** 蓝牙协议栈。
- **ESP-Hosted**（Espressif，Apache-2.0）：ESP32-P4 与 ESP32-C6 协处理器之间的 SDIO Wi-Fi 通信。
- 固件本体整体采用 **GPL-3.0-or-later**（见 [LICENSE](LICENSE)）。

> Tesla、Model 3、Model Y、Model Y L、Autopilot、FSD 为 Tesla, Inc. 的商标；本项目与 Tesla, Inc. 无任何关联。

## 5. v2.2 新增参考

- **Kaiser-DMr/p4can-firmware-ban-reboot-fix**（GPL-3.0）：`seat_control.h` / `seat_control_pure.h` / `seat_lumbar_pure.h`（基于 VictorHall6055 `seat_memory` 修复：主副驾、去模板化组帧、腰托、5 种按摩、自动回位）、`door_hazard.h`（开门自动双闪）、模块总开关思路，以及只读遥测字段参考。
- **joshwardell/Model3CAN**（MIT）与 **commaai/opendbc**：CAN 信号位定义与帧格式核对。
- **Espressif esp_hosted / ESP-IDF**：ESP32-P4 + ESP32-C6 SDIO Wi-Fi、网络自愈机制参考。

## 6. 双通道（蓝牙 + Wi-Fi）与界面设计参考

- **[Xingheee](https://github.com/Xingheee?tab=repositories)**
  - **[p4can-bluetooth-v4-hybrid](https://github.com/Xingheee/p4can-bluetooth-v4-hybrid)**：P4-CAN 4.0「官方 UI147 + Wi-Fi 数据通道」补丁项目。本项目 **蓝牙 BLE + Wi-Fi 双通道自动切换（Wi-Fi 优先、不可达时毫秒级回退蓝牙隧道）** 的架构思路，以及 `v3.1.0` 车控 / 智驾 / 车况三页的视觉改版（大号标题、胶囊分段、圆角卡片、彩色图标块、紧凑设置行），均参考该项目。
  - **[p4can-bluetooth-wifi-hybrid](https://github.com/Xingheee/p4can-bluetooth-wifi-hybrid)**：Wi-Fi-first 传输与固件内嵌网页后台整合的参考。
  - **[p4can-companion-no-reboot](https://github.com/Xingheee/p4can-companion-no-reboot)**：统一 Wi-Fi + Bluetooth 传输、Wi-Fi 优先连接界面的参考。
  - **边界说明**：本项目仅借鉴其双通道传输思路与界面视觉风格；双通道实现（`p4_ble_bridge.h`、`p4_network.h`、双端 `ble-shim.js`）与全部界面代码均为独立实现，未复制其二进制补丁、签名证书或私有框架，也不与其更新服务器互通。

## 7. 舒适功能（分座位安全带提醒抑制 / 空调自动干燥）

- **实现边界**：`comfort/comfort_pure.h`、`comfort/comfort_runtime.h`、`comfort/comfort_web.h` 与网页端 Comfort 面板均为本项目独立实现（GPL-3.0-or-later），未复制或合并任何第三方功能代码。
- **baicyber/P4can-No-Reboot**：仅作为协议调研对照。其安全带提醒与空调干燥菜单项属于 TSL BLE 配置字段，三路 CAN 无法触达，因此未移植也未在界面中虚构对应控件；其 feifan P4 原生项（`0x334` 加速、`0x2B6` 越野/关闭 ESP、`0x229` 滚轮换挡）出于风险与现有功能覆盖考虑同样未移植。本项目通过 BODY 原车帧回显改写（`0x3C2` / `0x3C3` / `0x31A` / `0x3A1` / `0x2F3`）独立实现。
- **lingxin7377/P4CAN-ProMax**：仅作为「驻车空调干燥等功能思路参考」（见第 0 节），未复制其代码或快捷指令实现。
- **信号定义**：参考 **joshwardell/Model3CAN**（MIT）`Model3CAN.dbc` 的位定义（`0x3C2` / `0x3C3` / `0x31A` / `0x3A1` / `0x2F3` / `0x243`），并与本项目 `seat_control_pure.h`、`tesla_can_fields_pure.h` 的既有解析交叉核对。
- **验证状态**：仅完成主机单元测试与固件编译验证；回显改写能否真正消除安全带提示音、车端是否接受改写后的 `0x2F3` 空调请求，必须在台架或封闭场地实车确认（见 `comfort/README.md` 与 `comfort/SOURCE.json`）。
