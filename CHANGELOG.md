# 更新日志 / Changelog

## v2.1.0-Fusion

- **Wi-Fi 中继稳定性增强**：网关 TCP 健康探测（连续 3 次失败才重连）、外网可达性探测（仅展示）、DHCP 0.0.0.0 自愈、退避抖动、不固定 BSSID、手动立即重连（`reconnect=1`）、网段冲突一键切热点 IP（`100.100.1.1`），`/api/wifi/uplink` 新增 10+ 健康字段。
- **CAN 只读车辆状态遥测**：新增 `vehicle_telemetry.h` 与 `GET /api/vehicle/status`、`POST /api/vehicle/reference`，覆盖挡位/车速/SOC/续航/电压电流功率/能量/SoH/电池温度/电芯压差/车外温度/四轮胎压/车门/灯光/充电状态/温度曲线，全部带 `*Seen` 新鲜度标记。
- **板卡健康与启动黑匣子**：新增 `board_diag.h` 与 `GET /api/board/status`，内部温度传感器 + RTC 面包屑 + NVS 最近 10 次启动记录 + 三条 CAN 总线在线状态。
- **手机 App 重构**：全新 5-Tab 专用界面 `apps/app_ui.html`（总览/控制/车况/自动化/设备），精简为基线功能，全部控制闭环；支持界面包 / 固件 / App 在线检查与更新；原生壳升级到 Shell v3（Android 2.1.0 / versionCode 3，iOS 2.1.0 / build 3）；Android 新增 `ApkProvider` 与安装未知来源应用权限，支持应用内下载并调起 APK 安装器；iOS 新增 `p4app` 原生桥（`window.webkit.messageHandlers.p4app`）。
- **网页端增强**：首页车辆状态卡片、设置页板卡健康卡片、中继健康度/立即重连/网段冲突一键修复；中英文与演示版同步更新。
- **界面热更新**：`p4-ui-update.json` 升级为 v3（`minShell=3`），内容为新的 5-Tab App 界面。
- **致谢**：按指定名单在 README / THIRD_PARTY / App 设备页 / 网页关于页统一列出。

## v2.0.0-Fusion（首个 Fusion 版本）

- **核心固件基线**：完整继承 `P4can-universal-noreboot-plus` 主干（`FW_VERSION` 标识为 `v2.0.0-Fusion`），未裁剪、未替换任何原生功能（TLSSC `0x331` 防重启、灯光/鸣笛联动、Wi-Fi 中继与 DNS 过滤、座椅记忆、独立抓包、SmartShift、R79、NAG、召唤、S3XY 等全部保留）。
- **网页视觉焕新**：仅采用蓝白卡片式视觉风格（浅色柔和渐变、圆角卡片、大号状态字、蓝色选中快捷磁贴、悬浮底部导航胶囊高亮、完整深色模式适配），并在网页「关于」页集中保留原作者致谢。不引入外部附加功能（无爆闪、无眨眼雨刮等）。
- **新增 PCAN 蓝牙桥（`p4_ble_bridge.h`）**：GATT 服务 `5043414e-0001-...`，支持命令交互、HTTP-over-BLE 隧道（转发到板子本机 `127.0.0.1:80`）与独立蓝牙 OTA 固件升级；热点就绪后自动启动，新增 `/api/ble-bridge/stats` 状态接口，并与 S3XY 蓝牙生命周期互斥保护。
- **新增 Android / iOS 原生控制 App 源码（`apps/`）**：采用「WebView 壳 + JSON 界面热更新」架构，本地页面秒开，API 经蓝牙隧道透传，支持远程 JSON 下载与本地 JSON 文件导入、版本与 `minShell` 校验、`sha256` 完整性校验、蓝牙 OTA 刷机。
- **工具链**：新增 `tools/make_ui_update.py` 一键生成 `p4-ui-update.json`；`tools/build_release.py` 默认面向 ESP32-P4 + ESP32-C6（32MB，`ChipVariant=postv3`）构建中/英文固件，输出 OTA 与整包及含 SHA-256 的 `manifest.json`。

> 更早的基础固件历史变更记录请参阅原项目 `VictorHall6055/P4can-universal-noreboot-plus` 仓库。
