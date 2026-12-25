# 更新日志 / Changelog

## v2.0.0-Fusion（首个 Fusion 版本）

- **核心固件基线**：完整继承 `P4can-universal-noreboot-plus` 主干（`FW_VERSION` 标识为 `v2.0.0-Fusion`），未裁剪、未替换任何原生功能（TLSSC `0x331` 防重启、灯光/鸣笛联动、Wi-Fi 中继与 DNS 过滤、座椅记忆、独立抓包、SmartShift、R79、NAG、召唤、S3XY 等全部保留）。
- **网页视觉焕新**：仅采用蓝白卡片式视觉风格（浅色柔和渐变、圆角卡片、大号状态字、蓝色选中快捷磁贴、悬浮底部导航胶囊高亮、完整深色模式适配），并在网页「关于」页集中保留原作者致谢。不引入外部附加功能（无爆闪、无眨眼雨刮等）。
- **新增 PCAN 蓝牙桥（`p4_ble_bridge.h`）**：GATT 服务 `5043414e-0001-...`，支持命令交互、HTTP-over-BLE 隧道（转发到板子本机 `127.0.0.1:80`）与独立蓝牙 OTA 固件升级；热点就绪后自动启动，新增 `/api/ble-bridge/stats` 状态接口，并与 S3XY 蓝牙生命周期互斥保护。
- **新增 Android / iOS 原生控制 App 源码（`apps/`）**：采用「WebView 壳 + JSON 界面热更新」架构，本地页面秒开，API 经蓝牙隧道透传，支持远程 JSON 下载与本地 JSON 文件导入、版本与 `minShell` 校验、`sha256` 完整性校验、蓝牙 OTA 刷机。
- **工具链**：新增 `tools/make_ui_update.py` 一键生成 `p4-ui-update.json`；`tools/build_release.py` 默认面向 ESP32-P4 + ESP32-C6（32MB，`ChipVariant=postv3`）构建中/英文固件，输出 OTA 与整包及含 SHA-256 的 `manifest.json`。

> 更早的基础固件历史变更记录请参阅原项目 `VictorHall6055/P4can-universal-noreboot-plus` 仓库。
