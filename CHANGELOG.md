# 更新日志 / Changelog

## v2.4.0-Link（P4CAN Link · 特斯拉 App 风格 UI · 公开开源）

- **项目更名为 P4CAN Link**：仓库改为 `HalfBilt/P4CAN-Link`（公开），App 显示名、BLE 广播名、固件标识（`v2.4.0-Link`）、构建产物与文档同步更新。
- **全新图标**：深蓝渐变「P4 + 闪电 + CAN LINK」图标，Android 自适应图标与 iOS AppIcon 全部重生成。
- **UI 全面重构为特斯拉 App 风格**：浅灰底 + 白色极简卡片、黑色圆形快捷按钮、细线图标、克制配色、大号车型标题与车辆插画；控制 / 座椅 / 车况 / 自动化 / 设备与蓝牙连接页全部统一；网页端同步采用更干净的视觉与入口精简。
- **首页车辆模型**：更换为 2022 款白色 Model Y 侧视插画（App 与网页车辆卡片）。
- **App 在线更新免 Token**：仓库公开后界面包 / 固件 / App 在线检查与下载均无需填写 GitHub Token（Token 输入仅作可选保留）。
- **蓝牙连接体验**：全新扫描连接页（雷达动画、信号强度条、上次设备一键连接、连接成功状态卡）；首次启动不再自动连接陌生设备，改为 App 内引导；隐藏原生顶栏，整屏 App 界面。
- **座椅功能重做**：移植上游修复版 `seat_control.h`（主驾 0x4E2 + 副驾 0x4E3、0x4F3 去模板化组帧、四轴手动调节、四向腰托、5 种按摩、两档记忆、自动便利进出/离座回位、物理按键让行）；App 与网页座椅面板同步重做。
- **灯光设置对齐基线**：App 控制页按 `VictorHall6055/P4can-universal-noreboot-plus` 完整提供 AP 强制远光、远光爆闪手势/立即、喇叭联动远光、动态刹车灯、后雾灯领航模式、倒车后雾灯、后雾灯爆闪触发。
- **新增功能**：开门自动双闪（`/api/door-hazard/*`）、车控总开关（`/api/system/module-switch`）、AP 驾驶模式/动能回收、0-100 km/h 加速计时与最佳成绩（`/api/vehicle/accel/reset`）、额定能耗/理想续航/uSOE/距充满、热管理（0x312）、充电功率与限流（0x204/0x333）、0x31F 胎压兼容。
- **网页端清理与增强**：隐藏「实验」页与无实际用途 LAB 入口；新增能耗/热管理/加速信息、开门双闪卡片、车控总开关卡片、白色 Model Y 车辆插画；中英文与演示版同步。
- **版本**：固件 `v2.4.0-Link`，Android `2.4.0`（versionCode 6），iOS `2.4.0`（build 6），Shell v6，界面包 v6（`minShell=6`）。

## v2.2.0-Fusion（2022 款 Model Y 定制优化）

- **Wi-Fi 中继稳定性增强**：网关 TCP 健康探测（连续 3 次失败才重连）、外网可达性探测（仅展示）、DHCP 0.0.0.0 自愈、退避抖动、不固定 BSSID、手动立即重连（`reconnect=1`）、网段冲突一键切热点 IP（`100.100.1.1`），`/api/wifi/uplink` 新增 10+ 健康字段。
- **CAN 只读车辆状态遥测**：新增 `vehicle_telemetry.h` 与 `GET /api/vehicle/status`、`POST /api/vehicle/reference`，覆盖挡位/车速/SOC/续航/电压电流功率/能量/SoH/电池温度/电芯压差/车外温度/四轮胎压/车门/灯光/充电状态/温度曲线，全部带 `*Seen` 新鲜度标记。
- **板卡健康与启动黑匣子**：新增 `board_diag.h` 与 `GET /api/board/status`，内部温度传感器 + RTC 面包屑 + NVS 最近 10 次启动记录 + 三条 CAN 总线在线状态。
- **手机 App 重构**：全新 5-Tab 专用界面（总览/控制/车况/自动化/设备），精简为基线功能，全部控制闭环；支持界面包 / 固件 / App 在线检查与更新；Android 新增 `ApkProvider` 与安装未知来源应用权限；iOS 新增 `p4app` 原生桥。
- **网页端增强**：首页车辆状态卡片、设置页板卡健康卡片、中继健康度/立即重连/网段冲突一键修复；中英文与演示版同步更新。
- **致谢**：按指定名单在 README / THIRD_PARTY / App 设备页 / 网页关于页统一列出。

## v2.1.0-Fusion

- **Wi-Fi 中继稳定性增强**：网关/外网探测、DHCP 自愈、退避抖动、不固定 BSSID、手动立即重连、网段冲突一键修复。
- **CAN 只读遥测**：`/api/vehicle/status`、`/api/vehicle/reference`。
- **板卡健康与启动黑匣子**：`/api/board/status`。
- **手机 App 重构**：5-Tab 专用界面，支持界面包 / 固件 / App 在线更新；原生壳 Shell v3。
- **网页端**：车辆状态卡片、板卡健康卡片、中继健康度与一键修复。

## v2.0.0-Fusion（首个 Fusion 版本）

- **核心固件基线**：完整继承 `P4can-universal-noreboot-plus` 主干（`FW_VERSION` 标识为 `v2.0.0-Fusion`），未裁剪、未替换任何原生功能（TLSSC `0x331` 防重启、灯光/鸣笛联动、Wi-Fi 中继与 DNS 过滤、座椅记忆、独立抓包、SmartShift、R79、NAG、召唤、S3XY 等全部保留）。
- **网页视觉焕新**：仅采用蓝白卡片式视觉风格（浅色柔和渐变、圆角卡片、大号状态字、蓝色选中快捷磁贴、悬浮底部导航胶囊高亮、完整深色模式适配），并在网页「关于」页集中保留原作者致谢。不引入外部附加功能（无眨眼雨刮、无氛围灯等）。
- **新增 PCAN 蓝牙桥（`p4_ble_bridge.h`）**：GATT 服务 `5043414e-0001-...`，支持命令交互、HTTP-over-BLE 隧道（转发到板子本机 `127.0.0.1:80`）与独立蓝牙 OTA 固件升级；热点就绪后自动启动，新增 `/api/ble-bridge/stats` 状态接口，并与 S3XY 蓝牙生命周期互斥保护。
- **新增 Android / iOS 原生控制 App 源码（`apps/`）**：采用「WebView 壳 + JSON 界面热更新」架构，本地页面秒开，API 经蓝牙隧道透传，支持远程 JSON 下载与本地 JSON 文件导入、版本与 `minShell` 校验、`sha256` 完整性校验、蓝牙 OTA 刷机。
- **工具链**：新增 `tools/make_ui_update.py` 一键生成 `p4-ui-update.json`；`tools/build_release.py` 默认面向 ESP32-P4 + ESP32-C6（32MB，`ChipVariant=postv3`）构建中/英文固件，输出 OTA 与整包及含 SHA-256 的 `manifest.json`。

> 更早的基础固件历史变更记录请参阅原项目 `VictorHall6055/P4can-universal-noreboot-plus` 仓库。
