# 更新日志 / Changelog

## App v3.5.1（0x293 免实验闸与智驾页分层） / 固件 v3.5.1-Link

- 标准 AP 打灯变道（`0x293`）门控去掉实验总闸依赖，仅检查功能开关、DAS 状态有效与 AP 激活；`web_api.h` 补注册 `/api/lab/auto-lane-change/stats|update`。
- 智驾页按依赖层级重分：基础智驾（免 EAP）/ EAP 解锁 / EAP 增强 / 域控监测；`0x293` 卡片移入基础智驾，NOA 自动打灯与无确认变道 `0x3F8` 归入 EAP 增强，联动门控细化到总闸、恢复总开关、防重启总开关与子项。
- App `3.5.1 / 30510 / Shell 26`（`minShell=21`），固件 `v3.5.1-Link`；四份 HTML、热更新包与文档同步。

## App v3.5.0（0x331 联动、MUX1 引擎与 OTA/BLE 修复） / 固件 v3.5.0-Link

- `0x331` 恢复与防重启自动联动：开启恢复自动打开防重启，关闭恢复自动关闭防重启；防重启子项需恢复处于开启状态；新增「本车已购原厂 EAP / FSD」开关。
- `0x3FD` MUX1 统一叠加引擎：R79 关闭时 DMS 监测抑制与视觉限速解除仍可通过共享快速回显/静默重注引擎工作。
- BLE `/api/cmd?line=set ...` 进程内直连执行并带一次重试；STA 尝试期间不再静默 BLE 广播；移除后台 25 s 循环重试 STA。
- OTA 擦写前不再调用 `WiFi.disconnect(true)` / `WIFI_OFF`（避免 ESP-Hosted C6 SDIO 死锁）；BLE 小分片拉取不再置位 `p4WifiLargeTxActive`。
- 双端 App 抓包导出校验空数据（`no-capture-data`），iOS 空导出删除临时文件。
- 智驾页 `0x331` 区域重排为「恢复总开关 + 自动联动防重启卡片（高级项折叠）+ 原厂 EAP 开关」。
- App `3.5.0 / 30500 / Shell 26`（`minShell=21`），固件 `v3.5.0-Link`；四份 HTML、热更新包与文档同步。

## App v3.4.9（FastBoot v3 与二次审计补丁） / 固件 v3.4.9-Link

- FastBoot 快照升级到 `v3`，补存并恢复 `tlssNrBanned` 与 `tlssNrWindowSec`，`tlssNrSetWindowSec()` 补齐快照失效。
- BUS_OFF 恢复前在 `canTxBarrierMutex` 保护下清空残留发送队列。
- `webBeat` 90 s 看门狗在 Wi-Fi 休眠期间豁免；STA 连接前应用 C6 `11b/g/n` 射频限制，OTA/大包期间强制 `WIFI_PS_NONE`。
- 免接管增加 `DAS_autopilotState == 8 (ABORTING)` 熔断保护。
- App `3.4.9 / 30490 / Shell 25`（`minShell=21`），固件 `v3.4.9-Link`；四份 HTML、热更新包与文档同步。

## App v3.4.8（全量功能审计、非 EAP 独立运行与 OTA/抓包稳定性加固） / 固件 v3.4.8-Link

- **根因修复：关闭 `0x331` / EAP 时非 EAP 功能全面恢复**：
  - `P4CAN-Link.ino` 将 `canUsbLoadMode()` 与 `setCanTxAdministrativeHold(false)` 移至 `nvs_flash_init()` 与 NVS 首次迁移之后，修复冷启动/新板 NVS 未就绪导致全局 CAN TX 被静默锁止的缺陷。
  - `p4_can.h` 从独占指纹表移除 `0x399u`，并为 `P4_PARTY` 的 `0x370u`/`0x38Eu` 增加自检免疫，彻底消除误判错接导致的发包锁止。
  - `can_runtime.h` 修正 `0x3F5` 转向灯位解析为 `P4_BODY d[6] bits 2..3 / 4..5` 及双闪 `d[0] bit4`。
- **免接管扭矩与保护窗口对齐社区安全基线**：
  - `can_core.h` 将 `yajNag` 扭矩调整为预防 `1.00~1.25 Nm` / 紧急 `1.25~1.50 Nm`（严守 `±1.8 Nm` 上限），人工接管让行阈值 `1.50 Nm`，保留 AP 激活 `2500 ms` 与 ALC/转向灯 `1500 ms` 退让窗口。
- **`0x331` P 挡保活增加 `0x3A1` 座舱无人休眠门控**：
  - `door_hazard.h` + `tlssc_norestart.h`：开启可选 P 挡 100ms 保活时，仅在车内有人或开门时持续保活（防 300.12 驻车重启），四门全闭且 `0x3A1`/`0x3C2`/`0x3C3` 确认座舱无人后自动停发，保障 OBD 正常休眠。
- **OTA 与抓包导出防卡死/防重启加固**：
  - `can_runtime.h` 修复 `prepareCanForMaintenance()` 提前返回导致 `P4_CHASSIS` 未停机即擦写 Flash 的问题。
  - `vehicle_logic.h`、`web_api.h`、`p4_ble_bridge.h`：OTA 前主动停止 `ffCapOn` 抓包、HTTP 200 刷完后再关 Wi-Fi 写入 Flash，`Update.begin(totalSize, U_FLASH)` 每 4 KB 喂狗 `webBeat++`；长导出白名单补齐 `.bin`/`.p4cb`，`p4WritePacedBytes()` 调优为 `1400 B / 4 ms` 节流与 `10 ms` 退避，并为 `httpCapCsv()` 增加分片流控。
- **界面选项按依赖与互斥关系重排（`apps/app_ui.html`）**：
  - 智驾页清晰分离「日常智驾（免 EAP 主力）」「EAP/防重启（`0x331` 总开关，关则零注入不重启）」「红绿灯（`0x3FD`）」「进阶域控（明确标注互斥与实验属性）」，同步修正免接管扭矩与车控实验模式 EAP 依赖说明。
- **二次全盘审计补丁（FastBoot / Bus-Off / C6 STA / AP 熔断）**：
  - `ultra_fast_boot.h` + `tlssc_norestart.h`：FastBoot 快照版本升级至 `v3`，补存并恢复 `tlssNrBanned` 与 `tlssNrWindowSec`，并为 `tlssNrSetWindowSec()` 补齐 `ultraFastBootInvalidate()`，修复冷启动命中 FastBoot 时丢失“被封车辆”状态与窗口时长的缺陷。
  - `can_runtime.h`：`twai_initiate_recovery_v2()` 前增加 `canTxBarrierMutex` 保护并先调用 `twai_clear_transmit_queue_v2()` 清空残留发送队列。
  - `P4CAN-Link.ino` + `apps/app_ui.html` + `README.md`：`webBeat` 90 秒看门狗增加 `!uWifiAsleep` 豁免，并修正 Wi-Fi 空闲休眠默认状态说明与 C6 风险提示。
  - `p4_uplink.h`：STA 发起连接前同步调用 `p4WifiApplyRadioSettings()` 锁定 C6 `11b/g/n`（禁 802.11ax），OTA/大包下发期间强制切回 `WIFI_PS_NONE`。
  - `can_core.h`：`yajNag` 增加 `DAS_autopilotState == 8 (ABORTING)` 熔断保护（Abort Guard）。
- App `3.4.8 / 30480 / Shell 25`（`minShell=21`），固件 `v3.4.8-Link`。

## App v3.4.7（R79 总开关与免接管低扭矩配置） / 固件 v3.4.7-Link

- R79 注入新增独立总开关 `r79Enabled`（默认关闭），`/api/r79/stats` 返回 `enabled`，`/api/r79/update?enabled=0|1` 单独控制；`r79Hw3Enabled` 默认改为开启（保留原厂 `bit47`）。
- 免接管扭矩改为低扭矩配置：预防 `0.65~0.95 Nm` / 紧急 `0.95~1.25 Nm`，周期 `4.5~8.0 s`，手力让行阈值 `1.25 → 1.00 Nm`；新增转向灯（`0x3F5` + 1500 ms 稳定期）与 AP 激活后 2500 ms 稳定期的让行，`/api/nag/stats` 增加 `skipTurnSignal`、`skipApSettle`。
- TLSSC 关闭「恢复」或「被封车辆」时同步清除旧版 `chinaRestoreEnabled` 并清零重试计数，避免 0x331 注入残留。
- README 重写为「全部功能开关与选项详解」，按 App 页签列出全部开关与默认状态。
- App `3.4.7 / 30470 / Shell 25`（`minShell=21`），固件 `v3.4.7-Link`；四份 HTML、热更新包与文档同步。

## App v3.4.6（界面样式精修） / 固件 v3.4.6-Link

- 界面样式精修：首页卡片与布局重排（展示台、能量条、底部数据格、分区标题），深色主题变量统一，连接栏新增离线态，分类胶囊样式整理。
- 仅界面与文档改动，固件逻辑与原生壳无变化；热更新包版本 `30460`。
- App `3.4.6 / 30460 / Shell 25`（`minShell=21`），固件 `v3.4.6-Link`；四份 HTML、热更新包与文档同步。

## App v3.4.5（OTA 预检与构建硬校验） / 固件 v3.4.5-Link

- OTA 页面：本地固件选择前检查 `0xE9` 镜像头与 4.5 MB 应用分区上限，缓存固件显示占用分区比例，板端 OTA 诊断状态自动刷新并高亮显示。
- 抓包：仅勾选「实时解码」时才轮询帧列表，状态栏显示暂存溢出（`dropped`）。
- `tools/build_release.py` 新增构建后硬校验：OTA 镜像 `0xE9` 与 4.5 MB 分区上限、32 MB FULLFLASH 布局（`0x2000`/`0x8000`/`0x10000`）、内嵌 gzip 网页与 `index_html.h` 字节一致、ELF 的 TinyCrypt ECC 链接归属；manifest 增加 `html_sha256`，支持 `--skip-verify`。
- 校验脚本（`tools/verify_p4_crypto.py` / `tools/verify_p4_twai.py`）兼容 Windows：TinyCrypt 源哈希按 LF 归一化、map/依赖路径反斜杠归一化、接受 Arduino `#line` 临时副本路径前缀。
- App `3.4.5 / 30450 / Shell 25`（`minShell=21`），固件 `v3.4.5-Link`；四份 HTML、热更新包与文档同步。

## App v3.4.4（抓包引擎无锁重构） / 固件 v3.4.4-Link

- 抓包引擎重构（`feifan_capture.h`）：CAN 实时路径不关中断、不访问 PSRAM，三路各自独占内部 SRAM 无锁 SPSC 环（3×256 帧，12 KB，紧张时降为 128 帧），队列满计入 `dropped`；Core 0 低优先级任务每 5 ms 批量搬运到最高 16 MB PSRAM 主环并在互斥锁下做智能去重；导出前自动排空 SRAM 并冻结主缓冲。
- `web_api.h`：`/api/can-errors` 与抓包帧读取改为分片写入并 `webBeat++` 喂狗，OTA 期间立即退出；抓包状态新增 `dropped` 字段，App 抓包状态栏显示丢帧数。
- App `3.4.4 / 30440 / Shell 25`（`minShell=21`），固件 `v3.4.4-Link`；四份 HTML、热更新包与文档同步。

## App v3.4.3（Wi-Fi OTA 稳定性加固 + 固件缓存 + 指纹修正） / 固件 v3.4.3-Link

- Wi-Fi OTA 前板端强制静默 BLE：停广播、主动断开已连客户端并等待 150 ms 排空 HCI/SDIO；OTA 或维护停机期间冻结非必要后台巡检；OTA 停滞看门狗 65 s → 45 s；先回 HTTP 200 再离线写 Flash。
- 双端 App（Shell 25）：OTA 固件下载到本地缓存，校验 `0xE9` 与 SHA-256 后复用；上传前手机主动断开 BLE 并静置 450 ms，完成后自动重连；移除部分失败分支的旧 BLE 诊断逻辑。
- `p4_can.h`：`0x370` / `0x38E` 不再作为 PARTY 独占指纹，避免 2024 Model 3 Highland 长续航误锁总线。
- App `3.4.3 / 30430 / Shell 25`（`minShell=21`），固件 `v3.4.3-Link`；四份 HTML、热更新包与文档同步。

## App v3.4.2（设备页精简 + GitHub Pages 自动部署） / 固件 v3.4.2-Link

- 新增 `docs/.nojekyll`，`.github/workflows/demo.yml` 升级为 `Build and deploy online demo`：自动重编并提交 `docs/demo/` 后，通过 `configure-pages` / `upload-pages-artifact` / `deploy-pages` 发布 `docs/` 到 GitHub Pages。
- `tools/build_demo.py` 清理废弃的旧版 dashboard 与 MOCK_JS 代码，并自动保证 `docs/.nojekyll` 存在。
- App 设备页精简：休眠与上电延迟折叠为一项、文案缩短、修复线束锁止开关样式（`sw` → `switch`）。
- 固件清理：`p4_can.h` 移除未使用的 `p4CanMismatchHits`，`p4_network.h` 抽取 `p4NetworkApplyTxPowerRaw()` 去掉重复功率设置。
- App `3.4.2 / 30420 / Shell 24`（`minShell=21`），固件 `v3.4.2-Link`；四份 HTML、热更新包、演示页与 README 截图同步。

## App v3.4.1（OTA 流程改进 + 线束接反多票表决 + 低功率回归） / 固件 v3.4.1-Link

- Wi-Fi OTA：上传前静默 BLE 广播与桥接任务，4 KB 协作让出 tick，先回 HTTP 200 再离线把 PSRAM 写入 Flash，避免前端卡在 100%；擦写前停止 CAN 任务与 0x331 保活。
- 线束接反检测改为多票表决 + 本路免疫，更新三路独占指纹（BODY：0x243/0x343/0x3E2/0x3E3/0x3C2；CHASSIS：0x3FC/0x499/0x399），新增 NVS 持久化开关与计数重置（`POST /api/system/can-mismatch-guard`），App 诊断页可开关/重置。
- Wi-Fi 11 dBm 低功率降温选项重新加入，设备页新增开关；热点默认 15 dBm（中继 17.5 dBm）。
- 自动泊车回显窗收紧为 4 ms / 3 ms，0x3C2/0x102 增加 40 ms 保活覆写；舒适模块自回声窗 250 ms → 15 ms。
- 阅读灯快捷键新增后视镜折叠/展开切换与副驾座椅有人/无人位切换，后雾灯 20 闪改为启停。
- App `3.4.1 / 30410 / Shell 24`（`minShell=21`），固件 `v3.4.1-Link`；四份 HTML、热更新包、演示页与 README 截图同步。

## App v3.4.0（阅读灯快捷键简化） / 固件 v3.4.0-Link

- 左右阅读灯快捷键简化为每侧各配置 1 组「连按次数（2/3/4 次）+ 联动功能」，达到次数 0 ms 立即触发，不再多档共存等待 600 ms 静默窗。
- 联动动作精简为 13 项：电池预热、手套箱、后备箱、前备箱、后视镜折叠/展开、免接管、连续 AP、NOA 自动打灯、后雾灯 20 闪、远光爆闪、副驾座椅有人/无人位；移除开门双闪与主驾/副驾按摩项。
- App 快捷键页改为「触发次数」分段 + 「联动功能」下拉；四份 HTML、热更新包、演示页、README 截图与板载内嵌页同步，App `3.4.0 / 30400 / Shell 24`（`minShell=21`）。

## App v3.3.9（阅读灯自定义快捷键 + Web/App 界面统一单源） / 固件 v3.3.9-Link

- 新增左右阅读灯 2/3/4 连击自定义快捷键（`reading_light_macro.h`）：监听 BODY `0x03E2` 物理按键上升沿（左 `d[1] bit 6`、右 `d[1] bit 7`），可绑定电池预热、免接管、连续 AP、NOA 自动打灯、远光爆闪、后雾灯 20 闪、开门双闪及 P 挡车身/座椅控制；NVS 持久化、Core 1 异步执行，新增 `GET /api/reading-macro/status` 与 `POST /api/reading-macro/config`，App 车控页新增「快捷键」分类。
- 网页后台与 App 统一为单源 `apps/app_ui.html`：`tools/build_dashboard.py` 支持安全压缩（HTML/CSS/JS 精简 + gzip -9），`index_html.h` 压缩后 149,779 B（原约 232 KB）；`build_demo.py` 使用统一源，`update_readme_screenshots.py` 改为 8 张统一界面截图（新增快捷键、防重启页）。
- App `3.3.9 / 30390 / Shell 24`（`minShell=21`），固件 `v3.3.9-Link`；四份 HTML、热更新包与 README 同步。

## App v3.3.8（0x331 三段阶梯压制 + 冷启动立即抢发 + 召唤改为可开关） / 固件 v3.3.8-Link

- 0x331 防重启改为三段阶梯压制：0–2.5 s 50 Hz、2.5–12 s 20 Hz、可选 12–60 s 10 Hz 长尾（`longTail`）；新增 `silWake`（0x331 静默 ≥15 s 再现即重开压制窗）；默认开机立即抢发，CHASSIS 驱动就绪后立即双帧抢发；原厂 0x331 背靠背双帧 + `+60ms ×2` 补强；总线安静判定放宽到 3 s。
- 无限距离召唤改为默认关闭，NVS（`sru`）持久化开关；App 控制页新增折叠区与显式开关。
- 移除 Wi-Fi 11 dBm 低功率选项，热点恢复 15 dBm（中继 17.5 dBm）。
- App `3.3.8 / 30380 / Shell 24`（`minShell=21`），固件 `v3.3.8-Link`；四份 HTML 与热更新包同步，README / README.en / apps README 更新。

## App v3.3.7（正式版 · AP 自动雨刮抑制 + Wi-Fi 低功率降温 + 启动/恢复/存储加固） / 固件 v3.3.7-Link

- **AP 自动雨刮抑制（`ap_wiper_suppress.h` / `lighting/lighting_runtime.h` / `web_api.h`）**：复用 `lighting_runtime.h` 统一 `0x3E9` 合成通路，在 AP 激活或全程模式下将 `DAS_wiperSpeed`（byte0 bits 7..4）清零抑制自动干刮；监听 `0x249` 手动雨刮键（1/2）立即退让 20 s；新增 `GET/POST /api/wiper`，App 舒适区新增开关与「仅 AP 时抑制 / 全程抑制」分段。
- **Wi-Fi 低发射功率降温（`p4_network.h` / `ultra_wifi_sleep.h` / `web_api.h`）**：可切换 11 dBm AP 发射功率以降低 C6/C5 发热；修改配置后行车自动关热点享 10 s 宽限；App 设备页新增开关。
- **免接管命名与扭矩脉冲（`web_api.h` / `apps/app_ui.html`）**：原「AP 防打盹」统一更名为「免接管」，方向盘扭矩采用 `0x370` 平滑梯形脉冲，手力 >1.25 Nm 自动让行；保留 TSL9 Hands-On 方式。
- **启动 / 恢复 / 存储加固（`ultra_fast_boot.h` / `ultra_recovery.h` / `ultra_storage_guard.h` / `can_core.h` / `service_settings.h` / `tlssc_norestart.h`）**：新增打包 CRC32 + FNV-1a(FW_VERSION) 的 NVS 冷启动快照（`p4meta/fastboot`）；CAN 恢复/维护/模式切换时集中重置各模块瞬态状态（雨刮、召唤 GPS 缓存、0x331 唤醒/重试计时等）；`UltraStorageGuard` 互斥串行化 Web/BLE/后台任务的 NVS 写入；`can_core.h` 与 TLSSC 引擎进一步收敛。
- **版本与构建**：`Compile-P4-Variants.ps1` 重编中英文固件；四份 HTML 与热更新包 `p4-ui-update.json` 对齐，App `3.3.7 / 30370 / Shell 24`（`minShell=21`），固件 `v3.3.7-Link`；README / README.en / apps README 同步更新。

## App v3.3.6（0x331 四选一防重启 + 接线防呆自检 + 界面与命名整理） / 固件 v3.3.6-Link

- **0x331 防重启（`tlssc_norestart.h` / `web_api.h`）**：新增 4 选 1 互斥抢发策略（`bstMode`：`0` 关闭仅跟发 / `1` 首帧抢发 1 次 / `2` 首帧 50 Hz 持续 3 s / `3` 开机立即 50 Hz 持续 3 s）；原车 `0x331` 即时回显 + `+200ms × 3` 补强；12 槽 25 ms 自发回声过滤；D/R/N 行车挡锁止；可选 P 挡 100 ms 保活（默认关）；OTA 期间 P 挡轻量应答 `0x331`。
- **接线防呆与硬件诊断（`p4_can.h` / `pin_config.h` / `web_api.h`）**：CHASSIS 默认引脚改为 GPIO 22/23；按三路独占 ID 自动检测线束接反并锁止全部发包；上车前 80 µs 显性回读自检（`/api/can/selftest`，收到实车报文后自动隐藏按钮）；未选车型与停驱动时将 CAN TX 拉高为隐性电平；顶栏增加 4 色总线状态灯；OTA 期间暂停 BODY/PARTY。
- **温控与行车安全（`ultra_wifi_sleep.h` / `lighting/lighting_runtime.h` / `p4_ble_bridge.h` / `vehicle_telemetry.h` / `service_settings.h`）**：挂 D/R 挡 3 s 自动关 Wi-Fi 降温，回 P 挡 2 s 自动恢复；左拨杆长拉 ≥1000 ms 直接启停远光爆闪（10 s 上限）；行车挡禁止 BLE OTA；新增车机/智驾芯片温度遥测；`0x339` 服务模式限定仅 P 挡。
- **App 界面整理与代码排查（`apps/app_ui.html`）**：
  - 全端功能名称 1:1 统一；快捷控制新增「车身快捷（P 挡）」5 项（手套箱、后备箱、前备箱、折叠/展开后视镜），默认 8 格改为高频实用组合。
  - 智驾页签顺序调整为 `日常智驾 / 红绿灯与召唤 / 防重启 / 进阶域控`（`防重启` 放第 3 位）；总览最底部新增版本号行。
  - 清理 7 个详情弹窗中与主列表重复的开关和输入框，弹窗只保留实时遥测与进阶参数；修复 `hsTorque` 死 ID（改为 `hsHandsOn`）及 `uiVersion || 20` 过期兜底值（改为 `30360`）；清理残余「2022 款专版」文案。
- **版本与文档**：App `3.3.6 / 30360 / Shell 24`（`minShell=21`），固件 `v3.3.6-Link`；同步更新 `README.md`、`apps/README.md` 与 `app-update.json`。

## App v3.3.4（正式版 · 泊车/召唤对齐 Ultra + ChinaRestore 4 模式 + TLSSC 双回显） / 固件 v3.3.4-Link

- **自动泊车引擎对齐 Tesla-P4CAN-Ultra（`autopark_assist.h`）**：免安全带在低速（`<=15 km/h`）或静止时立即生效；紧跟原车帧零延迟覆写 `0x30A`（DLC 4/8）、`0x40A`（DLC 8）、`0x3A1`（精确驱动帧过滤 + 双 mux +1/+1 交替检测 + 自动学习校验种子）、`0x3C2` mux0（+15 ms 加固）；离车泊入模拟主驾在座 + 系安全带 + 关门，覆写 `0x30A/0x40A/0x3A1/0x3C2/0x102/0x2E1`，`0x293` 高 4 位滚动计数器 + 加法校验和按 50/100 ms 重发，完成/中止/超时后 3 轮原厂帧恢复。
- **召唤对齐上游（`summon_range_unlock.h` / `can_runtime.h`）**：`sruEnabled` 写死常开，严格仅 `P4_CHASSIS`；收到原厂 `0x3DB` 立即直发覆写并在 5 s 新鲜窗口内 10 Hz 心跳补发，不依赖 `p4CanAllRunning()`（远程唤醒不被 BODY/PARTY 休眠阻塞）；`sruObserve` 接入原生 RX 路径。
- **ChinaRestore 4 模式与诊断日志（`service_settings.h` / `tlssc_norestart.h`）**：新增 `0x1B`（默认）/ `0x12` / `low3=3` / `low3=2` 四种 byte0 改写模式（NVS `crMode` 持久化），直发 CHASSIS 双回显 `twai_transmit_v2 ×2`，记录 64 条原始/发送帧与标志位诊断日志；TLSSC 增加双回显与 `0x331` 静默 ≥6 s 后 2.5 s 内见第 2 帧才确认真唤醒的防误唤醒保护。
- **版本与构建**：`Compile-P4-Variants.ps1` 重编中英文固件；四份 HTML 与热更新包 `p4-ui-update.json` 对齐，App `3.3.4 / 30340 / Shell 24`（`minShell=21`），固件 `v3.3.4-Link`；README / README.en / apps README 同步更新。

## App v3.3.3（正式版 · TLSSC 防重启重构 + 召唤相位避让 + 安全看门狗） / 固件 v3.3.3-Link

- **TLSSC 防重启引擎重构（`tlssc_norestart.h`）**：单次唤醒窗口改为 60 s（最多 600 帧，单次上电周期最多开 3 窗）；仅在车端 `0x331` 静默满 6 s 才补发（绝不与真帧交替）；窗口内 CHASSIS 总线安静 ≥1 s 立即停发（不拉醒休眠车）；按 CHASSIS 活跃度判定车辆清醒/休眠并记录开窗与结束原因（stock/timeout/max/disabled/bus-quiet）及 echo-already 计数。
- **召唤 10 Hz 相位避让心跳（`summon_range_unlock.h`）**：在真实 `0x3DB` 后 5 s 新鲜窗口内以 100 ms 间隔持续覆写，同时在每个 500 ms 周期 `[455..535] ms` 区间主动静默让行，避开车端 500/1000 ms 原厂帧；TEC 退避阈值放宽至 96（Error-Passive）、失败退避 250 ms。
- **看门狗与默认配置（`P4CAN-Link.ino` / `autopark_assist.h` / `service_settings.h`）**：Web/SDIO 看门狗由 25 s 放宽至 90 s，且仅在 P 挡静止（或台架无挡位/车速）且自动泊车未激活时才允许整板自愈；`P4_MY22_LEAN` 默认改为 0（全车型通用版，保留国家/地图覆写、ISA、FSD 设置与完整座椅控制）；中国恢复回显跳过已带 `0x1B` 的原厂帧。
- **版本与构建**：`Compile-P4-Variants.ps1` 重编中英文固件；四份 HTML 与热更新包 `p4-ui-update.json` 对齐，App `3.3.3 / 30330 / Shell 24`（`minShell=21`），固件 `v3.3.3-Link`；README / README.en / apps README 同步更新。

## App v3.3.2（正式版 · 泊车免安全带死锁修复 + 抓包节拍导出） / 固件 v3.3.2-Link

- **自动泊车免安全带死锁修复（`autopark_assist.h`）**：实车抓包证实 `0x399` 的 `autoparkReady` 本身依赖主驾安全带已系；原逻辑等待 `dasParkingOrReady` 才覆写，导致泊车前永远无法触发免安全带。现改为低速（`<=15 km/h`）即按需覆写，车速超过 15 km/h 或关闭开关后自动执行 3 轮原厂帧恢复。
- **抓包 CSV / BIN 导出改为节拍写入（`web_api.h`）**：新增 `p4WritePacedBytes()`，4 KB 分块直写 `cli.write`、每块 2 ms 节拍、写阻塞 5 s 背压超时、持续 `webBeat++` 喂狗并在 `otaInProgress` 时立即退出；CSV 输出缓冲 8 KB → 4 KB，二进制导出每块 1,024 帧（16 KB）改为 256 帧（4 KB）经 `txStage` 中转，避免长时间阻塞触发看门狗重启。
- **版本与构建**：`Compile-P4-Variants.ps1` 重编中英文固件；四份 HTML 与热更新包 `p4-ui-update.json` 对齐，App `3.3.2 / 30320 / Shell 24`（`minShell=21`），固件 `v3.3.2-Link`；README / README.en / apps README 同步更新。

## App v3.3.1（正式版 · 智能去重 + 热点优先导出 + 泊车/召唤加固） / 固件 v3.3.1-Link

- **抓包智能去重 `dedup=2`（`feifan_capture.h` / `web_api.h`）**：新增三级去重 `0=关闭 / 1=精确 8 字节 / 2=智能去重`；智能模式下对 `DLC >= 7` 的帧仅比对 `d[0..5]`，自动忽略末尾滚动计数器与校验和字节，App「仅变化帧」默认走 `dedup=2`，体积可再压缩 20–70 倍。
- **二进制导出提速（`web_api.h`）**：`/api/capture/export.bin` 与 `export.csv` 启用 `TCP_NODELAY`，二进制直发块由 512 帧（8 KB）提升至 1,024 帧（16 KB），每 4,096 帧让出 1 tick。
- **App 导出优先直连 P4-CAN 热点（Android / iOS 原生壳 Shell 24）**：抓包导出时先探测 `192.168.4.1` / `100.100.1.1`，不可达再回退已保存的 Wi-Fi 主机；双端仍优先走 `/api/capture/export.bin` 16 B/帧二进制直下并在本地流式转 CSV，旧固件自动回退单次流式 CSV。
- **自动泊车免安全带 / 离车泊入加固（`autopark_assist.h`）**：扩展至 PARTY/BODY `0x30A`、BODY `0x40A`、`0x3A1` mux0、`0x3C2` mux0、`0x102`、`0x2E1`，按需紧跟原车帧回显覆写，习得并固化校验种子（0x30A=0x0D、0x40A=0x0E、0x3A1=0x14），`+45 ms` 安全空隙加固避开 50 ms mux1 与 100 ms 原车帧。
- **召唤防 BUS_OFF（`summon_range_unlock.h`）**：取消会与原车 100/500 ms 周期撞帧的盲发心跳，改为收到真实 `0x3DB` 后 35–75 ms 相位锁定单次加固；仅当手机坐标与车辆坐标不一致时才回显，并加入 TWAI TEC ≥32 主动退避。
- **版本与构建**：`python tools/build_dashboard.py --language zh-CN/en` 重建内嵌页，`Compile-P4-Variants.ps1` 重编中英文固件；四份 HTML 与热更新包 `p4-ui-update.json` 对齐，App `3.3.1 / 30310 / Shell 24`（`minShell=21`），固件 `v3.3.1-Link`；README / README.en / apps README 同步更新。

## App v3.3.0（正式版 · 16 MB 高速大容量抓包 + 二进制流式导出） / 固件 v3.3.0-Link

- **抓包引擎重构为最高 16 MB PSRAM 动态环形缓冲（`feifan_capture.h`）**：由 2 MB（131,072 帧）扩容至最高 **16 MB（1,048,576 帧）**，按剩余 PSRAM 自动分档 `16M → 12M → 8M → 4M → 2M → 1M → 512K → 256K → 内部 RAM 2048`；超过 2 MB 的档位预留至少 6 MB PSRAM 给系统与研究抓包；三路满载约 3.5 分钟、单路约 9 分钟。
- **多 ID 白名单与仅变化帧去重**：`/api/capture/start` 支持逗号分隔最多 16 个 11-bit 十六进制 ID（如 `102,399,331`）与 `dedup=1` 去重模式；约 60 KB PSRAM 状态表按「总线 + ID + 载荷」比对，未变化帧直接跳过，有效录制时长提升 10–30 倍；状态与帧统计新增 `memKB`、`dedup`、`skipped`、`exporting`、`ids` 字段。
- **零膨胀二进制高速导出与导出冻结锁（`web_api.h` / `feifan_capture.h`）**：新增 `/api/capture/export.bin?pause=1`，16 B/帧 `P4CB` 二进制流（较 CSV 体积缩小约 70%、ESP32-P4 零格式化开销）；导出时 `ffCapExporting` 自动暂停录制并冻结缓冲，导出循环零自旋锁，彻底消除与三路 CAN RX 任务的锁竞争；`/api/capture/export.csv?pause=1` 保留单次流式兜底。
- **Android / iOS 原生壳与全四份界面同步**：双端 `downloadAndSave` 优先单次流式拉取 `export.bin` 并在手机本地转换为标准 CSV（旧固件 404 自动回退单次流式 CSV），上传/下载上限提高至 64 MB、导出超时 180 s；App 与 Web 内嵌页新增「仅变化帧」开关、多 ID 输入提示与内存占用/去重计数显示；抓包导出彻底告别卡死与重启。
- **版本与构建**：重新执行 `python tools/build_dashboard.py --language zh-CN` 生成 `index_html.h`；四份 App HTML（`apps/app_ui.html`、Android/iOS 内置、`docs/demo/app.html`）与热更新包 `p4-ui-update.json` 对齐，App `3.3.0 / 30300 / Shell 23`（`minShell=21`），固件 `v3.3.0-Link`；README / README.en / apps README 同步更新。

## App v3.2.3（正式版 · 电池健康/低压 DCDC + 2 MB 抓包 + 全栈性能与 Apple HIG 精修） / 固件 v3.2.3-Link

- **电池健康与 12V/16V 低压 DCDC 遥测（`vehicle_telemetry.h` / `apps/app_ui.html` / Web 后台）**：新增 `0x3D2`（`BMS_kwhCounters` 生涯累计充电/放电 kWh 与充放电效率）及 `0x2B4`（`PCS_dcdcStatus` 12V/16V 低压母线电压、DCDC 输出电流与功率、欠压/过压提示），App 车况页与 Web 网页后台同步展示。
- **CAN 抓包环形缓冲扩容至 2 MB PSRAM（`feifan_capture.h`）**：抓取容量由 16,384 帧（256 KB）扩容至 **131,072 帧（2 MB PSRAM）**，支持多级降级回退（`131072 → 65536 → 32768 → 16384 → RAM 2048`），三路全速约可缓存 27 秒、单路超过 60 秒。
- **OTA 稳定性与固件瘦身（`P4CAN-Link.ino` / `web_api.h`）**：Wi-Fi OTA 期间暂停 BLE 广播避免 C6 单射频争抢，新增 65 s OTA 停滞安全重启看门狗；修复 `P4CAN_SERIAL_DIAGNOSTICS=0` 时 `loop()` 中 `now` 变量未声明的编译隐患并去除 `[BEAT]` 重复日志；默认关闭内嵌 WOFF2 字体（`P4CAN_EMBED_WEB_FONTS=0`），缩减固件与 OTA 传输体积。
- **P 挡一键车身快捷控制扩展（`body_quick_ctrl.h` / `apps/app_ui.html` / Web 后台）**：基于 2022 款 Model Y 实车抓包双次闭环验证，`/api/body/quick` 新增前备箱开启（`BODY 0x273 d[0] bit5`，`frunk_open`）、手套箱开启（`BODY 0x3B3 d[0] bit0`，`glovebox_open`）与后备箱开/关（`BODY 0x3B3 d[0] bit1`，`trunk_toggle`）；严格 P 挡静止门控（≤0.5 km/h）、4 帧 80 ms 短脉冲 + 释放帧、1.5 s 冷却，App 车控页与 Web 后台同步接入。
- **Web 轮询瘦身与 Apple HIG 视觉统一（`apps/app_ui.html` / `tools/fusion-theme.css` / `dashboard_source*.html`）**：消除 Web 端重复 `/api/vehicle/status` 轮询并在标签页隐藏（`document.hidden`）时自动暂停后台定时器；Web 端统一对齐 App 的 iOS 浅/深色系统色板并新增顶栏一键切换；将 `--muted2` 对比度提升至 WCAG AA ≥ 4.5:1、移除内容卡片 `backdrop-filter` 仅在悬浮层保留 Liquid Glass。
- **电机定子温度 SNA 过滤修正（`vehicle_telemetry.h`）**：移除以 `0x347` 判定 HW4 的误判逻辑（2022 款上海 LFP Model Y 后驱同样存在 `0x347` 且 `0x315` 后电机定子温度有效），统一过滤 `0x00 / 0xFF` SNA 无效字节；单电机后驱仅显示后电机数据。
- **文档与版本同步**：重写中文 `README.md`、同步 `README.en.md` 与 `CHANGELOG.md`；四份 App HTML（`apps/app_ui.html`、Android/iOS 内置、在线演示）与 `index_html.h`、`docs/demo/` 全部重新构建对齐；App `3.2.3 / 30230 / Shell 23`，固件 `v3.2.3-Link`。

## App v3.2.2（正式版 · P 挡车身快捷控制扩展 + 定子温度修正） / 固件 v3.2.2-Link

- **P 挡一键车身快捷控制扩展（`body_quick_ctrl.h` / `apps/app_ui.html`）**：基于 2022 款 Model Y 实车抓包双次闭环验证，`/api/body/quick` 新增前备箱开启（`BODY 0x273 d[0] bit5`，`frunk_open`）、手套箱开启（`BODY 0x3B3 d[0] bit0`，`glovebox_open`）与后备箱开/关（`BODY 0x3B3 d[0] bit1`，`trunk_toggle`）；同步观测 `0x273` 与 `0x3B3` 原车稳态模板（自动跳过瞬态请求帧），严格 P 挡静止门控（≤0.5 km/h）、4 帧 80 ms 短脉冲 + 释放帧、1.5 s 冷却，App 车控页同步新增三键快捷入口。
- **电机定子温度 SNA 过滤修正（`vehicle_telemetry.h`）**：移除以 `0x347` 判定 HW4 的误判逻辑（2022 款上海 LFP Model Y 后驱同样存在 `0x347` 且 `0x315` 后电机定子温度有效），统一过滤 `0x00 / 0xFF` SNA 无效字节。
- **车型与硬件兼容性矩阵（`README.md` / `README.en.md`）**：重构中文 README 并补充五车型 Profile 兼容表与 2024 款 HW4 装车验证建议。
- **界面与版本**：四份 App HTML 保持同步；App `3.2.2 / 30220 / Shell 23`，固件 `v3.2.2-Link`。

## App v3.2.1（正式版 · HW4 自动识别保护） / 固件 v3.2.1-Link

- **HW4（AI4）自动识别保护（`vehicle_telemetry.h`）**：复用 `preheatTripId == PREHEAT_TRIP_347` 识别 HW4 车辆，`/api/vehicle/status` 新增 `hw4Detected` / `statorTemp315Supported`；识别到 HW4 时自动屏蔽 `0x315` 后电机定子温度解码，避免误显异常温度。（注：该判定在 v3.2.2 中因 2022 款 LFP 车同样发 `0x347` 而撤回。）
- **App 车况页适配（`apps/app_ui.html`）**：读取 `hw4Detected` / `statorTemp315Supported`，HW4 车辆将后电机定子温度显示为「HW4 不支持」并更新卡片副标题。
- **车型与硬件兼容性矩阵（`README.md` / `README.en.md`）**：补充五车型 Profile 的兼容状态与 2024 款 HW4 实车验证建议。
- **界面与版本**：内置与在线热更新界面 `v30210`（`minShell=21`）；App `3.2.1 / 30210 / Shell 23`，固件 `v3.2.1-Link`。

## App v3.2.0（正式版 · 热更新多源回退 + Apple HIG 视觉重构） / 固件沿用 v3.1.9-Link

- **热更新多源自动回退（Shell 23）**：Android `UiUpdater.java` / `MainActivity.java` 与 iOS `UiUpdater.swift` / `BridgeViewController.swift` 新增依次尝试多个更新源（GitHub Raw → `fastly.jsdelivr.net` CDN → v3.1.9 Release 资产），单源连接超时 8 s / 请求 20–25 s，任一成功即应用；自动热更新检查与手动检查均读取用户自定义更新源；解决国内手机网络下 `raw.githubusercontent.com` 不可达导致「检索不到热更新」的问题。
- **Apple HIG + Liquid Glass 视觉重构与自动深浅色切换**：App 与中英文网页后台统一 iOS / Apple HIG 视觉层级（仅顶栏、悬浮底栏、抽屉、弹窗与 Toast 等悬浮功能层使用 Liquid Glass 磨砂，内容卡片保持高对比实底），完整自动跟随系统 `prefers-color-scheme: dark`，正文与强调色对比度达 WCAG AA ≥ 4.5:1，补齐减弱动态效果、降低透明度与增强对比度无障碍适配；新增 `tools/update_readme_screenshots.py --dark`，一键刷新浅色与深色 README 预览图。
- **界面热更新与版本**：内置界面 `v30200`（`minShell=21`），在线热更新包 `p4-ui-update.json` 同步至 `30200`，四份 HTML 哈希一致（`761544a5…128f3`）；App `3.2.0 / 30200 / Shell 23`，固件仍为 `v3.1.9-Link`。

## App v3.1.9（正式版 · 极速冷启动 + P 挡快捷车身控制） / 固件 v3.1.9-Link

- **极速冷启动重排（`P4CAN-Link.ino`）**：将 20+ 项 NVS 配置加载后移至 CAN 上线之后，冷启动只先加载 `serviceSettingsLoad` + `tlssNrLoad` 两项轻量配置，立即初始化三路 CAN、启动 CAN 收发任务与 `tlsscNrTask`（prio 4）抢占 `0x331`，再启动其余业务任务，压缩冷上电到首帧 `0x331` 总线抢占耗时。
- **P 挡一键车身快捷控制（`body_quick_ctrl.h`）**：新增 `GET/POST /api/body/quick`，仅实现经 `Model3CAN.dbc` 交叉验证的 `0x273 UI_mirrorFoldRequest`（折叠 / 展开后视镜）；严格仅在 P 挡（`gateParked && 0x118 gear==1`）且车速 ≤0.5 km/h 时发送 3 帧 80 ms 脉冲 + 1 帧释放，1.5 s 冷却，遵循 `0x331` 优先级让行与 `canTxBarrierMutex`；手套箱/前后备箱/充电口盖位定义待实车抓包核实后再接入，不猜测写入。App 车控页新增「P 挡快捷车身控制」双按钮与状态提示。
- **Wi-Fi 延迟启动与 BLE 按需唤醒（`ultra_wifi_sleep.h` / `web_api.h` / `p4_ble_bridge.h` / `p4_network.h`）**：新增上电延迟启动热点（默认 15 s、0–60 s 可配，`bootDelaySec`），给 `0x331` 抢占让出窗口；BLE 新增 `wifi wake` / `wifi sleep` 指令与 `/api/wifi/sleep?wake=1`，App 设备页新增「唤醒热点」按钮；冷启动前 30 s 快广播（40–60 ms，上车秒连）后自动降频至 160–200 ms；`p4NetworkAllowsBle()` 放宽为 Hosted 就绪即允许 BLE。
- **Cold Boot NVS 写入保护（`board_diag.h`）**：正常冷上电（`POWERON` / `DEEPSLEEP`）仅留存本次启动记录于 RAM，异常复位或首次无记录时才落盘 NVS，避免手套箱供电反复断电擦写 Flash 与断电瞬间写坏 NVS。
- **电机与定子加热只读遥测（`vehicle_telemetry.h`）**：新增 `0x376 / 0x315` 前后电机定子温度与 `0x2E5 / 0x266` 前后定子加热功率解码并输出至 `/api/vehicle/status`，App 车况页新增「电机与定子加热（只读）」卡片（过滤 `0x00 / 0xFF` SNA 无效值，单电机后驱车型仅显示后电机数据）。
- **界面与版本**：统一菜单视觉节奏，车控/智驾/车况分组标题与卡片间距优化；App `3.1.9 / 30190 / Shell 22`，内置与热更新界面 `v30190`（`minShell=21`），四份 HTML 100% 同步；固件 `v3.1.9-Link`。

## 固件 v3.1.8-Link（仅固件 · C6 单射频与 SDIO 争抢根治） / App 沿用 v3.1.7

- **网页大包下发节拍化 + ETag 缓存（`web_api.h`）**：新增 `p4SendPacedProgmem()`，首页 / 图标 / 字体以 4 KB 分片、每片让出 2 ms 发送并带 `ETag / 304` 缓存；大包传输期间通过 `p4WifiLargeTxActive` 暂停 STA 轮询、BLE 后台巡检与 WebServer 看门狗，避免 Core 0/1 同时争抢 ESP-Hosted C6 SDIO。
- **C6 发射功率限制（`p4_network.h`）**：2.4 GHz AP 发射功率限制至 15 dBm（`esp_wifi_set_max_tx_power(60)`），降低近距离峰值电流与发热，避免大包下发时 C6 欠压假死或压死 BLE 射频。
- **WebServer 看门狗收敛**：移除跨任务 `select()` 探测 Core 0 socket 的 LWIP 竞态，改为仅硬超时（常规 18 s / 长导出 45 s）回收连接；首页、图标与字体等静态资源豁免。
- **BLE 广播自愈修正 v3.1.7 缺陷（`p4_ble_bridge.h`）**：不再重复 `adv->addServiceUUID()`（避免广播包超 31 B 与每 2.5 s SDIO HCI 风暴），不在非 NimBLE 主机任务调 `ble_gap_conn_find()`；巡检周期 2.5→5 s、断连重开广播 250→300 ms、IP 同步 1→5 s、主机检查 200→500 ms。
- **冷启动与 OTA 修正**：`P4CAN-Link.ino` 新增 `webBeat` 连续 25 s 无推进时安全重启自愈；`p4_uplink.h` 仅在启用中继时每 5 s 刷新信道；`web_api.h` 修正 OTA `otaInProgress` 释放时机与 `otaTotal` 赋值顺序。
- **发布范围**：仅固件 `v3.1.8-Link`（中英文 OTA + FULLFLASH）与 `ota/manifest.json`；App 沿用 `3.1.7 / 30170 / Shell 22`、内置界面 `v30180`，无需重装 App。

## 界面热更新 v30180（仅 UI，无需重装 App / 重刷固件）

- **首页快捷控制增强**：新增「泊车免安全带」（`apBeltFree`）、「安全带提醒抑制」（`comfortBelt`）与「车控总开关」（`moduleSwitch`，关闭前二次确认）三个快捷项；分组调整为「舒适与座椅」「安全维护」，新增「恢复推荐」按钮，默认快捷组合更新为 `preheat / nag / blinkA / sru / doorHz / apBeltFree / strobeActive / fogBurst`；`renderAutopark` / `renderComfort` / `renderModuleSwitch` 同步刷新快捷网格。
- **车控页精简**：移除灯光与车门页顶部的「立即远光爆闪 / 后雾灯 20 闪」双操作卡（改为首页快捷入口），合并重复的灯光详情入口并补充 `0x249 / 0x273 / 0x3E9 / 0x3E3` 说明；热管理回路折叠箭头文案与默认收起状态对齐。
- **发布范围**：四份 HTML 与 `p4-ui-update.json`（`version=30180, minShell=21`）；v3.1.7 Release 的 Android APK / iOS IPA 已同步内置 `v30180` 界面（双端 `builtinUiVersion = 30180`），固件仍为 `v3.1.7-Link`。

## App v3.1.7（正式版 · BLE 广播自愈与双闪兜底关闭） / 固件 v3.1.7-Link

- **BLE 广播存活与幽灵连接自愈（`p4_ble_bridge.h`）**：首选连接间隔调整为 20–50 ms 适配 ESP32-C6 Wi-Fi/BLE 单射频共存；断连后延迟 250 ms 重开广播避免 ESP-Hosted 未释放连接句柄导致的 `EBUSY` 永久失联；每 2.5 s 巡检广播状态与 NimBLE 连接句柄，连续 2 次幽灵连接触发 `p4BleOnLinkDown()` 自愈，广播意外停止自动重启；`/api/ble-bridge/stats` 新增 `advActive` / `advKicks` / `ghostResets`。
- **开门双闪全车无人兜底关闭 + 舒适回显避让（`door_hazard.h` / `comfort/comfort_runtime.h`）**：新增 `0x3C3` 副驾占位、`0x3A1` 主驾在位与后排占位 hint、`0x3C2` 主驾占位观测；全车无人 + 全门关闭 ≥1.2 s + 非车主手动按按钮开启 + 近期开过门时强制闭环关双闪；发送窗 60→90 ms、按下释放 80→100 ms、自按下回声保护 650→1000 ms，仅在 `0x331` 实际占锁瞬间让行；安全带回显改写 `0x3C2` 时主动避开双闪脉冲与回显，避免模块争抢。
- **界面与文档**：「爆闪参数设置」与「热管理 · 冷却液回路」折叠面板改为默认收起；四份 HTML 100% 同步；`README.md` / `README.en.md` / `apps/README.md` 全文更新至 v3.1.7。
- **版本**：App `3.1.7 / 30170 / Shell 22`，内置界面 `v30180`、热更新包 `version=30180, minShell=21`；固件 `v3.1.7-Link`。

## App v3.1.6（正式版 · 自动泊车辅助与多项稳定性加固） / 固件 v3.1.6-Link

- **新增自动泊车辅助模块（`autopark_assist.h`）**：仅标准 3/Y（Model YL 自动禁用）。
  - 自动泊车免安全带检测（NVS 持久化，默认关闭）：仅 `0x399` 泊车就绪/泊车中且 ≤15 km/h 时改写 BODY `0x30A/0x3A1/0x3C2` 主驾安全带回显，退出泊车或关闭开关后 3 轮原厂帧无阻塞恢复。
  - 离车泊入 · 实验模式（仅 RAM、重启必关、120 s 自动撤防）：通过 `0x293` 发起泊入/中止（ABORT=7），5 帧回显改写并对 `0x3C2/0x102` 在 +15 ms 半周期加固，泊车完成/中止/超时后 3 轮原厂帧恢复，确保离车自动落锁与升窗正常。
  - 新增 Web API：`GET /api/autopark/status`、`POST /api/autopark/config`、`/api/autopark/walkaway`、`/api/autopark/action`，并纳入紧凑 `/api/state` 的 `autopark` 字段。
- **CAN-First 冷启动**：移除 400 ms 固定延迟，将 C6 SDIO/Wi-Fi 初始化后移至 CAN 与 `0x331` 防重启任务上线之后，让冷上电 <120 ms 抢占总线、压过车机 MCU 首次配置锁存；`tlssc` 新增驻车未补丁期 20 Hz 护航与 `bootCanReadyMs`/`parkedFast` 状态。
- **TPMS 实车解析修正**：`0x219` 限定 `P4_BODY` 且 `dlc>=6`，MUX 5 解析四轮实时胎压、MUX 0..3 解析单轮胎温，MUX 4 目标胎压不覆盖实时值，过滤 Bus B 上 3 字节无关帧。
- **远光爆闪参数可调 & 手势简化**：移除长拉第 4 步与固定 30 s 上限；拨杆拉动次数（2–5 次）、半周期（40–300 ms）、自动停止时长（0/5–120 s）均可配置并持久化 NVS（`lightStrobe`）；App 车控页提供分段与自定义输入。
- **稳定性加固**：空调自动干燥严格每趟行车最多自动触发 1 次（须挂离 P 挡行车 + 主驾开门离车），制冷潮湿阈值 30 s→2 min、冷却 60 s→30 min、关机帧 3→5 帧，并支持非运行态强制关机帧；双闪 `WINDOW/RELEASE/SELF_PRESS_GUARD` 调整为 60/80/650 ms，释放后不再提前清 `autoOwned/closeLatch`，以 `0x3F5` 闭环确认；召唤解锁新增自回显去重、最小发包间隔与连续失败退避，避免 BUS_OFF；热管理实时回路 SVG 复刻 Tesla Service Thermal 深色面板；独立抓包新增快捷 ID 筛选与字节变化高亮。
- **版本**：App `3.1.6 / 30160 / Shell 22`，内置界面 `v30160`、热更新包 `version=30160, minShell=21`；固件 `v3.1.6-Link`，四份 HTML 已同步。

## App v3.1.5（正式版 · 全五页统一浅色视觉） / 固件沿用 v3.1.4-Link

- **全五页统一精致浅色视觉系统**：车况高压功率卡、设备页 Hero 卡与三路总线卡由深色/高饱和蓝改为与首页、车况电池卡一致的珍珠白浅色渐变，统一卡片圆角 20px、分组标题、设置行、图标块与卡片内分段控制器样式；独立抓包改为可折叠面板并采用 2 列按钮网格，减少设备页纵向占用。
- **舒适开关交互优化**：`updateComfort()` 增加乐观更新与请求序号防竞态，开关/座位/风量/时长调整即时反馈，失败时回滚并重新拉取 `/api/comfort/stats`；演示模式补全 `/api/comfort/stats` 与 `/api/comfort/update` 模拟数据。
- **发布范围**：App `3.1.5 / 30150 / Shell 22`（含双端 APK/IPA 与界面热更新包 `version=30150, minShell=21`），四份 HTML 已同步；固件保持 `v3.1.4-Link`（OTA 清单不变），无需重刷固件，但需安装本版 App 壳以匹配 `app-update.json`。

## App v3.1.4（正式版 · 4 项 P0 稳定性补丁 + 首页实时智驾状态卡） / 固件 v3.1.4-Link

- **P0-1 自动变道防抢盘（`0x399` + `0x370` 扭矩暂停）**：在 `0x399` 自动变道执行中（`ALC = 9/10`）及完成后 `1500 ms` 居中稳定窗口内自动暂停 A/B/C/H 全部防打盹扭矩注入（Mode H 同步复位），记录 `NAG_SKIP_LANE_CHANGE`（`"LANE_CHANGE"`），`/api/nag/stats` 导出 `skipLaneChange` 并纳入统计清零。
- **P0-2 WebServer 跨核防卡死自愈看门狗 + 低内存 `503` 守卫**：Core 0 中间件 + Core 1 1 Hz `webServerWatchdogTick()` 监控活跃 socket（常规 8 s / 长导出 12 s 连续不可写时自动 `shutdown(fd, SHUT_RDWR)` 回收死连接，豁免 `/update` OTA）；重型导出（`httpBootCaptureCsv`、`httpCanErrorsJson`）接入 `httpLowHeapGuard()` 低堆保护；新增零堆分配诊断接口 `GET /api/system/heap`。
- **P0-3 `0x331` 免重启 12V 常电休眠唤醒防拉起**：冷启动未见原厂 `0x331` 时盲打预热上限由 `90 s` 收紧至 `10 s`；总线或 `0x331` 静默 `>= 6 s` 后进入唤醒确认态，首帧仍亚毫秒即时回显，须 `2.5 s` 内连续见到第 2 帧原厂 `0x331` 才恢复连续高频补发，彻底防止 X170 常电模式下车辆休眠被反复拉醒。
- **P0-4 Wi-Fi 空闲自动休眠（`ultra_wifi_sleep.h`）**：无客户端连接超时后通过 `WiFi.softAPdisconnect(false)` 熄灭热点降温省电，完整保留 ESP-Hosted 与蓝牙在线，下次上电自动恢复；新增 `GET / POST /api/wifi/sleep`（1–120 分钟 NVS 持久化，默认关闭 / 5 分钟）。
- **首页辅助驾驶实时行车状态卡与设备页休眠开关**：复用紧凑 `/api/state`（缓冲区扩至 1536 B，零额外轮询），新增 `alcv/alcs`、`rdv/rdh/rdn/rdr`、`tqv`、`wsEn/wsMin/wsSlp` 字段；App 首页顶部实时展示 AP 阶段徽章、动态提示、当前路段（`0x238`）、变道状态（`0x399`）与方向盘扭矩（`0x370`），设备页新增 Wi-Fi 空闲自动休眠开关与延时分段选择器（3/5/10/30 分钟），4 份 HTML 已 100% 同步。
- **版本**：App `3.1.4 / 30140 / Shell 22`，内置界面 `v30140`、热更新包 `minShell=21`；固件 `v3.1.4-Link`。

## App v3.1.3（正式版 · 导出防卡死加固 + 舒适与车况增强） / 固件 v3.1.3-Link

- **抓包导出彻底加固（ESP32-C6 SDIO 拥塞）**：固件 `/api/capture/export.csv` 在临界区内原子快照 `total/cap`，支持 `?pause=1` 导出前暂停录制，每批 32 行主动让出 3 ms、检测客户端断开立即退出，避免持续向死 socket 刷包拖死 C6 SDIO；`/api/capture/frames` 预分配 String 容量。Android / iOS 原生直下 Wi-Fi 路径也改为 600 行/片分段拉取（首片带 `pause=1`），BLE 路径沿用 120 行/片；旧壳 / 浏览器回退同样改为 600 行分页 + 导出前暂停，杜绝大流拥塞。
- **BLE 紧凑包同步舒适状态**：`p4BleUiJson()` 新增 `cb/cbm/cd/cda/cdm/cdb/cbtx` 字段，App 在蓝牙通道下也能实时显示安全带抑制与空调干燥状态。
- **舒适功能增强**：
  - `0x2F3` 模板缓存 30 分钟（锁车静置期间不丢失），干燥运行每 250 ms 主动注入保活，结束发送 3 帧关机帧让风机平滑停止；
  - 新增 1–7 档吹风风量（`acDryBlower`，默认 4 档），NVS 配置位扩展并去掉 `canTxBarrierMutex` 抢锁，避免开关偶发 503；
  - SOC 低于 20% 跳过自动干燥（`low-soc` 保护电池）；潮湿记忆窗口 10→15 分钟；开启安全带抑制且未勾选座位时默认全选 5 座。
- **TPMS 解析修正**：`0x219` 放开总线限制并校验合法胎压/胎温范围，新增 `tempMs` 独立胎温时间戳；`0x31F` 按 `UI_tirePressures` 仅解析 4 路胎压（不再误填胎温），新增 `tireXXTempSeen` 字段；胎压保留窗口 5→60 分钟，车况页胎温仅在收到真实传感帧时显示。
- **App 界面增强**：车况页以「高压实时功率」深色卡片替换 0-100 加速卡，展示母线电压/电流、电芯压差、SoH、MCU/AP/环境温度及车门灯光摘要；智驾页新增「TSL9 Hands-On」一键直切；抓包页新增「实时预览」勾选（默认关，避免轮询帧列表拖慢）。
- **版本**：App `3.1.3 / 30130 / Shell 21`，内置界面 `v30130`、热更新包 `minShell=21`；固件 `v3.1.3-Link`（OTA 1724784 B）。

## App v3.1.2（正式版 · 原生直下导出 + App 舒适开关） / 固件沿用 v3.1.1-Link

- **彻底修复抓包 CSV / 运行日志导出卡死**：v3.1.1 虽已做固件分片，但 App 仍由 WebView JS 循环 `fetch` 并把每片 Base64 经原生桥回传，BLE 下多次跨桥与 Android `appIo` 单线程文件写入会长时间独占线程，导致界面冻结甚至只能重启。参考 `Xingheee/p4can-companion-no-reboot` 的原生 `downloadData` 直下模式，新增 `downloadAndSave`：
  - Android 在 `netIo` 后台线程池、iOS 在 `DispatchQueue.global(.userInitiated)` 中直接下载并写文件，不再经过 JS 分片循环与 Base64 往返，也不占用 `appIo` 主线程；
  - **Wi-Fi 优先**：先用 `/api/capture/status` 轻量探测，可用则流式直下（上限 8 MB）；**BLE 兜底**：抓包 CSV 按 120 行/片（约 7 KB/片）拉取并直接写文件，90 秒截止、连续 3 次失败报错；
  - CSV 表头只在客户端写一次，自动剥离固件分片自带表头；Android MediaStore 打开模式 `"wa"` 改回 `"w"`，导出流加锁保护，杜绝写串或空文件误判成功。
- **App 车控页补齐舒适功能开关**：接入 `/api/state` 中的 `comfort` 与 `POST /api/comfort/update`，在「车控 → 动力与温控 → 舒适辅助」新增分座位安全带提醒抑制总开关 + 主驾/副驾/后排左/后排中/后排右五个座位勾选（bit `1/2/4/8/16`，与网页端一致）、空调自动干燥开关、1–15 分钟时长、立即干燥/停止按钮及模板/发送/干燥状态显示；不支持 BODY 回写的车型自动禁用。未改动另一个 AI 的固件与网页端舒适功能实现。
- **版本**：App `3.1.2 / 30120 / Shell 20`，内置界面 `v30120`、热更新包 `minShell=20`（需升级原生壳后方可使用 `downloadAndSave`）；固件无改动，仍为 `v3.1.1-Link`，OTA 清单不变。

## App v3.1.1（正式版 · 续航与文件导出修复） / 固件 v3.1.1-Link

- **修正总览续航（里程）显示**：`0x33A` 的 `UI_Range` 与 `UI_Range_Ideal` 单位为英里，固件换算写入 `rangeKmX10` / `idealRangeKmX10` 时误除以 100000（应为 10000），导致总览、车况及网页端续航显示为真实值的 1/10（例如 426 km 显示为 42.6 km）；已修正为 `mi * 160934 / 10000`，API 的 `rangeKm` / `idealRangeKm` 与车机一致。
- **修复独立抓包 CSV 无法导出**：BLE 通道单响应上限 96 KB，抓包缓冲达数千帧时整段导出必然触发 413 `payload-too-large-for-ble`。固件 `/api/capture/export.csv` 新增 `?offset=&limit=` 分片导出与 `X-P4-CAN-CSV-Total/Rows/Offset/HasMore` 响应头；App 自动按 700 行/片拉取，经原生 `saveBegin/saveAppend/saveEnd` 流式写入手机文件，支持任意帧数导出且无重复表头；旧原生壳收到 `unknown-method` 时自动回退单次 `saveFile`。
- **运行日志与诊断文件导出**：设备页「运行日志」新增「导出日志」按钮，一键保存本次会话日志为 TXT；Android `saveFile` 在 MediaStore 失败时自动回退应用私有下载目录；Wi-Fi 慢路径读缓冲由 2 MB 提至 8 MB、超时由 15 s 提至 30 s；BLE 413 提示改为明确建议连接板子 Wi-Fi。
- **原生壳升级**：Shell 19、内置界面 `v30110`，界面热更新包 `minShell=19`；Android / iOS 均支持分片流式保存。
- **含下一节舒适功能**：分座位安全带提醒抑制 + 空调自动干燥随本版一并发布，实车验证状态见下节说明。

## 未发布（本地固件增强） · 舒适功能：分座位安全带提醒抑制 + 空调自动干燥

- **分座位安全带提醒抑制**：网页端 Features → Comfort 新增总开关与主驾 / 副驾 / 后排左 / 后排中 / 后排右五个座位独立勾选（默认关闭，NVS `features/comfort` 持久化）。仅对勾选座位回显改写原车 BODY 安全带回读帧（`0x3C2` mux0 / `0x3C3` / `0x31A` / `0x3A1`）中的未系字段，占位、SNA 与其它开关位不改动；`0x31A` 校验无效时不改写，`0x3A1` 从原车帧学习加和种子并递增 4bit 计数器；250 ms 内自回显不作为下一次模板。发送沿用与灯光一致的 TX 门控（barrier epoch、总线新鲜度、维修模式、USB 被动、TLSSC 321 让行、车型 BODY TX 支持），非 Legacy 车型返回 `409 body-tx-unsupported`。
- **空调自动干燥**：制冷累计运行 ≥30 秒（潮湿记忆保持 10 分钟）后，在 P 挡、车速 0、全部车门关闭 ≥15 秒且主驾离车时，回显改写原车 `0x2F3` 空调请求为低风量 2 档 / 外循环 / 压缩机关闭 / 手动除雾关闭 / 后排关闭 / Keep Climate 关闭，保留温度与出风方向，按 1–15 分钟（可设）运行并自动停止；运行中遇到发送门控失效、挡位/车速变化、任意车门打开、`0x2F3` 模板丢失、`0x243` 反馈压缩机运行 ≥5 秒或手动停止立即中止；支持 P 挡下「立即干燥 / 停止」。原车 `0x2F3` 模板缺失时不发送任何帧。
- **Web API**：新增 `GET /api/comfort/stats`、`POST /api/comfort/update`（字段 `beltEnabled`、`beltMask`、`acDryEnabled`、`acDryMinutes`、`acDryNow`）；中英文仪表盘新增 Comfort 面板（实时显示模板、发送成功/失败计数、干燥状态/原因、触发条件与观测到的 `0x3A1` 种子）。该次改动未启用 App 原生界面按钮（无虚构控件）；App 端对应开关于 v3.1.2 补齐。
- **独立实现与致谢**：`THIRD_PARTY.md` 新增第 7 节；`baicyber/P4can-No-Reboot` 的安全带/空调干燥菜单项属于 TSL BLE 配置字段（三路 CAN 不可达），未复制；`lingxin7377/P4CAN-ProMax` 仅作为驻车空调干燥思路参考；`baicyber` 的 feifan P4 原生项（`0x334` 加速、`0x2B6` 越野/关 ESP、`0x229` 滚轮换挡）未移植。信号位定义参考 `joshwardell/Model3CAN` DBC 并与本仓库既有解析交叉核对。
- **验证状态**：`tests/test_comfort.cpp` 主机单测覆盖纯帧改写、逐座位回显、自回显/错总线忽略、发送门控与 epoch 重置、失败计数、主开关关闭、手动干燥/中止路径、自动潮湿触发至完成、NVS 持久化与 HTTP 校验；固件 `P4_MY22_LEAN` 编译通过。**实车效果（回显改写能否真正消除安全带提示音、空调是否接受改写后的 `0x2F3` 及 `0x243`/`0x2F3` 是否在本车 BODY 周期广播）尚未实车验证，需台架 / 封闭场地确认。**

## App v3.1.0（正式版 · 全功能审计 + 三页视觉重构） / 固件 v3.1.0-Link

- **对照上游来源完成全功能审计**（`THIRD_PARTY.md`：P4can-universal-noreboot / noreboot-plus / unlock、SmartShift、baicyber No-Reboot、Kaiser-DMr、Xingheee 双通道等），逐项核对固件实现、Web API 字段与 App 显示项，修正以下不一致：
  - **视觉限速解除**：App 详情页误读 `visionDisabled`，实际固件字段为 `requestDisabled`，导致开关始终显示关闭；已修正，并按 `busSelectorVisible` / `busSupported` 控制总线选择与状态显示。
  - **SmartShift**：App 主行与详情页误读 `targetText`，固件实际字段为 `gearPendingTargetText`，导致目标挡位从不显示；已修正；换挡上限为 0 时显示「不限」。
  - **NOA 自动打灯**：App「取消后暂停」允许 1~120 秒，固件实际校验 10~100 秒，输入会被拒绝；已修正为 10~100 秒。
  - **AP 防打盹**：TSL9「降级窗口」原为开关且发送 true/false，固件只接受 `0/1` 导致保存必失败；改为「前 12 秒 / 整个 AP 会话」分段控件；旧路由在不可选车型上禁用并显示当前生效路由；Mode H 停走默认值修正为硬暂停。
  - **电池预热**：主行阻塞原因误用数字枚举 `lastReason`，改为固件字符串 `blockedReason`。
  - **R79 AP 控制**：固件要求每次提交同时携带 `enabled / mode / delaySeconds / allowManualDriving`，App 原实现逐项单发导致全部被 400 拒绝；改为整组提交，退出延迟范围由 0~600 修正为固件实际 2~10 秒。
  - **灯光**：详情页按 `stalkSupported / bodyTxSupported` 禁用不支持的拨杆与 BODY 发送项；`lighting/README.md` 与 `SOURCE.json` 同步更新为实际已启用的 8 项功能。
  - **无限距离召唤**：修正说明，明确只绕过车端 DAS 距离校验，Tesla App 端仍可能按版本保留 15 m / 85 m 限制。
  - **ULC 盲区**：不再使用未经验证的「标准/积极/激进」命名，改为原厂枚举档位 0/1/2。
  - **2022 款精简**：副驾腰托在 App 与网页端隐藏，固件拒绝副驾腰托 mask；README / apps/README 同步修正「主驾四向腰托」「TLSSC 90 秒窗口（3s 50Hz / 15s 20Hz / 90s 10Hz）」「充电状态」等过期描述。
- **车控 / 智驾 / 车况三页视觉重构**（参考 `Xingheee/p4can-bluetooth-v4-hybrid`）：34px 大标题 + 副标题、胶囊分段标签（蓝色渐变选中态）、22px 大圆角卡片与柔和阴影、40px 彩色图标块、更紧凑的设置行与 30px 大号电池数值；保留全部控件 ID 与接口绑定不变。
- **致谢与出处**：`THIRD_PARTY.md` 新增第 6 节，明确蓝牙 + Wi-Fi 双通道（Wi-Fi 优先、自动回退 BLE）架构思路与三页视觉改版参考 `Xingheee`（`p4can-bluetooth-v4-hybrid` / `p4can-bluetooth-wifi-hybrid` / `p4can-companion-no-reboot`）；App「开源致谢与出处」与 README 同步。
- **版本**：`3.1.0 / 30100 / Shell 18`，固件 `v3.1.0-Link`，界面热更新包 `v30100`。

## App v3.0.21（正式稳定版 · 2022 款 Model Y 专项审计） / 固件 v3.0.20-Link

- **全量功能命名与固件源码实查审计**：
  - 对照 `p4can-bluetooth-v4-hybrid`、`P4can-universal-noreboot` 及本仓库 `vehicle_logic.h` / `web_api.h` 逐项核验，修正误导与模糊命名：
    - `红绿灯召唤（TLSSC）` → **TLSSC 红绿灯启停解锁**（与 `TLSSC 免重启` 明确区分）
    - `开门自动取消` → **车门键取消自动变道**
    - `握力抑制 / 方向盘提醒抑制 / Nag Killer` → 统一为 **AP 防打盹（方向盘防提示）**
    - `AP 驾驶模式 / 动能回收` → **AP 期间动能回收**（枚举汉化为 `标准 / 减弱 / 最小`）
    - `自动转向灯` → **NOA 自动打灯**；`驾驶员监测（DMS）` → **车内摄像头监测抑制（DMS）**
    - `视觉限速控制` → **视觉限速解除**；`R79 模式` → **R79 欧规解锁（HW3）**
- **界面与交互精简优化**：
  - 删除智驾页顶部蓝色横幅卡片（`.ap-hero` 及 `syncAutoHero()`），页面直接呈现核心智驾开关与分组；
  - 首页内嵌珍珠白 2022 款 Model Y 实车图，修复图片空白问题；三路 CAN 状态卡展示实时收发与错误计数；快捷控制支持丰富候选项并自适应排布；
  - 重构车控 / 智驾 / 车况三页分组与视觉层次，保留 2022 款 Model Y 副驾四向腰托；
  - 修复 iOS Wi-Fi 环境下本地 OTA 选择 `.bin` 被探测提示阻断的问题，增加 `192.168.4.1` 兜底探测；
  - 修复首页维修模式状态判断（`S.moduleSwitch`）失效与重复错误映射键，踏板映射显示值全面汉化。
- **工程整理与文档重构**：
  - 内置界面版本升级至 `30021`（iOS `UiUpdater.swift`、Android `UiUpdater.java`、三端 `index.html` / `app_ui.html`、`p4-ui-update.json`、`version.json` 全部同步）；
  - 完善 `.gitignore`（新增 `keystore/` 与 `*.p12` 保护签名证书）；彻底重写根目录 `README.md` 与 `apps/README.md`。

## 固件 v2.5.11 / App 2.6.3（OTA 修复 · 连接状态条 · 界面逻辑分组 · 新图标 · JSON 自动热更新）

- **OTA 上传完报错根因与修复（固件 + Android + iOS）**：
  - 根因：蓝牙 OTA 无滑动窗口流控，发送端 ~150KB/s 猛发超过板端 `Update.write()` 与队列（24 槽）承载，队列丢帧后 `err ota expect` 风暴再占满通知通道；发送端清空事件队列丢掉迟到错误、未等固件确认写满就发 `ota done`，于是 100% 后报 `err ota short` / CRC / 完成确认超时；iOS 未检查 `isReadyToSendWriteWithoutResponse`；板子重启后 `/api/ota/status` 的 `otaSuccess` 是 RAM 变量复位为 false，网页轮询重启后状态误判失败。
  - 修复：固件 OTA 队列扩到 48、`expect` 通知限速 250ms、进度 2KB 上报、45s 无写入空闲超时；`ota done` 成功写入 `otaSuccess=true` 并连同结果写入 NVS（命名空间 `p4ota`），重启后查询仍报 `ok:true`（网页 OTA 重启后等待不再误报）。
  - Android / iOS `otaStart` 重写：16KB 滑动窗口（按固件确认字节数推进）、收到 `expect` 回退重发、发完后轮询 `ota status` 直到 `written==size` 才发 `ota done`、`done` 短写自动续传重试（最多 5 轮）、iOS 严格检查 `isReadyToSendWriteWithoutResponse`。
  - 新增 **Wi-Fi 直连刷写固件**（App 内在线 OTA 与本地选 `.bin` 均自动优先走 `POST http://<板子IP>/update` multipart 上传，几秒到几十秒完成；不可达时自动回退蓝牙），不再强制要求蓝牙已连接。
  - 首次拿到本版固件：旧固件仍带旧 OTA 代码，请先用网页端 Wi-Fi OTA（浏览器打开板子 IP → 系统 → 上传 OTA 固件）或 USB 线刷一次 v2.5.11，之后 App 内在线/蓝牙 OTA 即走新逻辑。
- **App 顶部改为连接方式状态条**：不再反复弹「板子未响应 · 请检查连接」；固定一行显示当前通道——「双通道在线 · Wi-Fi 直连 + 蓝牙」「Wi-Fi 直连 · IP」「蓝牙连接 · 设备名」或「未连接板子」，右侧按钮按当前通道打开对应详情页。单次接口失败不再闪烁切换横条。
- **设置逻辑重组（有关联的项放在一起）**：
  - 自动化：分为「辅助驾驶自动化」（SmartShift / NAG / 自动转向灯 / TLSSC）、「车身与灯光自动化」（动态刹车灯 / 开门双闪）、「电池与温控自动化」（电池预热）。
  - 控制：辅助页把连续 AP+触发方式、DMS 开关+详情、ISA 开关+详情、召唤 TLSSC 连续排在一起；行车页分「踏板与动力响应」「换挡与车身联动」并紧邻 SmartShift 详情入口；更多页把 18 个平铺入口分为「智驾与提醒抑制 / 灯光、换挡与舒适 / TLSSC、蓝牙与系统 / 诊断与维护」四组。
  - 车况：顺序调整为 电池状态（含温度曲线）→ 充电状态 → 电池详情（含 BoL）→ 能耗与热管理 → 轮胎压力 → 0-100 加速。
- **网页首页改版与容量标定移位**：首页车辆卡改为「白车图 + 挡位/车速 + SOC 电量条/续航 + 电池均温/车外温度/SoH 三宫格 + 折叠明细」；BoL 满充容量标定移到「设置」页（车控总开关下方），首页不再出现输入框。
- **App 图标与首页 CAN 卡**：更换为亮色红车 P4CAN 图标（Android 普通/圆形/自适应与 iOS 全尺寸）；首页 CAN 卡补齐内边距与等高分栏，状态文案精简避免换行错位。
- **界面 JSON 自动热更新**：App 启动后自动检查 `p4-ui-update.json`，有新版且当前无弹窗/操作时自动应用并刷新；请求加防缓存参数；界面包 v19 `minShell=16`（App 2.6.1 / 2.6.2 用户可直接热更新界面，无需重装 APK/IPA）。
- **App 在线更新不依赖公开 Release**：新增仓库根目录 `app-update.json` 版本清单，APK 存放于 `Final-Build/` 并从 raw 链接下载（公开仓库无需 Token，也不需要创建 Release）。
- **固件新增兼容只读接口**：`/api/system/chip-temp`、`/api/system/last-run`、`/api/system/reboot-record`、`/api/eap-nr/stats`（映射到本仓库已有诊断与 TLSSC-NR 数据）。其余 baicyber 专属功能因需要未公开的 CAN 配置位定义/专属硬件或会与本机注入冲突，未移植。
- **版本**：固件 `v2.5.11-Link`，App `2.6.3`（versionCode/build 20），Shell 18，界面包 v19（`minShell=16`）。仅内部测试，不发布公开 Release。

## App 2.6.2（对齐 baicyber：运行日志、诊断与恢复、详细设置补齐、原生文件导出）

- **背景**：对照 `baicyber/P4can-No-Reboot` 的 App 界面，补齐我方缺失的日志、状态信息与设置项；只移植能由本仓库现有固件接口（138 个 `/api/*`）支撑的部分，不引入其专属固件依赖。
- **运行日志**：新增本次会话日志（最新在前，上限 80 条），自动记录蓝牙连接/断开、Wi-Fi 直连切换、板子 IP 更新、离线、控制开关、网络扫描/探测、重启、抓包、OTA/界面包/App 更新、维护操作、文件导出及失败原因；设备页「系统与连接」新增入口并实时显示条数。
- **诊断与恢复**（控制 → 更多 与 设备页均可进入）：
  1. 崩溃现场：上次退出原因、该次运行时长、上次芯片温度、上次空闲堆、本次启动耗时、启动序号、记录可信标志、CAN 在线数，并给出结论文案；
  2. 诊断摘要：运行时间、剩余/最小堆、内部 RAM/PSRAM、芯片温度、芯片/CPU、任务栈余量、复位/启动序号、CAN 总线、R79、BLE 桥、网络/热点、OTA、硬重初始化与心跳；
  3. 导出记录：system/memory/wireless/recovery 统计、CAN 错误、启动捕获、CAN A/B 发送、S3XY 日志共 9 项 JSON/CSV 一键导出到手机；
  4. 恢复动作：重新初始化 CAN、重置运行时统计（均二次确认）；
  5. 诊断明细：7 个 section 全字段中文标签展示。
- **维护与恢复**：设备页新增「恢复默认设置（保留车型与蓝牙）」「重置 NVS（保留蓝牙）」「恢复出厂设置」，全部二次确认并记录日志。
- **详细设置补齐**：
  - SmartShift 新增「换挡方式」（刹车开关/P 档转向/滚轮/滚轮刹车授权/障碍物/障碍物转向确认开关与三个角度阈值）与「运行状态」（当前挡位、协议、模板就绪、安全带/刹车确认、车速门控、请求/成功/失败/阻止计数、最近动作、冷却倒计时）；
  - 新增驾驶员监测（DMS）与 ISA 提示音抑制详情页（开关 + supported/active/route/modified/txOk/txFail 状态）；
  - R79 新增时序采集（开始/停止/导出 CSV）；S3XY 新增已配对按钮列表（地址/连接/RSSI/单击双击长按动作）与蓝牙日志导出/清空；
  - 自动转向灯、电池预热、Nag、TLSSC 详情页补齐固件新字段。
- **原生文件导出**：界面 `downloadFromBoard()` 先经当前数据通道取文件，再调原生 `saveFile`：Android 写入 `Download/P4CAN-Link`（MediaStore，失败回退应用下载目录），iOS 写入 Documents 后弹系统保存面板；Web/演示模式回退浏览器下载。
- **大文件超时**：`.csv`、`/api/system/stats`、`can-errors` 请求超时放宽到 20 秒（shim 与 Android 原生侧同步）。
- **验证**：Playwright 覆盖日志/维护/诊断与恢复/诊断明细/SmartShift/DMS/ISA/S3XY/R79/blink/preheat/nag/tlssc 字段，以及自建 harness 验证 `saveFile` 导出内容与文件名；旧版 Wi-Fi 通道、IP 自动发现、原生流程与演示页回归通过。
- **版本**：固件保持 `v2.5.10-Link`（无需重刷），App `2.6.2`（versionCode/build 19），Shell 17，界面包 v18（`minShell=17`）。仅内部测试，不发布公开 Release。

## App 2.6.1 / 固件 v2.5.10（板子热点 IP 自动发现与跟随）

- **问题**：车里的热点给 ESP32 分配的是 DHCP 地址，每次重连都会变；App 之前只认固定的 `192.168.4.1`，热点 IP 一变就退回慢速蓝牙隧道。
- **固件 v2.5.10**：BLE `ui` 紧凑包新增 `sip` 字段（板子 STA IP，未连上游时为空串）；同时把重复字段拆开——`br` 只表示刹车灯模式，`brm` 表示 CAN 总线就绪掩码（之前两者同名互相覆盖，导致总线就绪状态偶发显示错误）。
- **App 2.6.1**：
  1. **蓝牙在线自动跟随**：`/api/state` 紧凑包里的 `sip`（或全量包 `uplink.ip`）变化时，自动把 Wi-Fi 直连地址切到新 IP 并立即探测，无需手动改地址；运行中板子换了 IP 也会在下一轮状态轮询自动切过去。
  2. **无蓝牙时自动扫描**：Android 通过 `ConnectivityManager/WifiManager` 取当前 `wlan` 网段、iOS 通过 `getifaddrs` 取 `en0` 网段，并发探测 `/24` 段（Android 24 线程、iOS 并发 24），命中 `/api/profile/status` 即识别为板子并自动连接。
  3. **Wi-Fi 数据通道页**：新增「扫描局域网」按钮与「当前地址」显示；地址留空保存即恢复自动发现（`resetHost`），手动地址仍优先，但不可达时会回退到自动发现的 IP。
- **验证**：Playwright 覆盖 4 个场景——蓝牙 `sip` 自动切换、运行中 IP 变化跟随、无蓝牙局域网扫描命中、Wi-Fi 通道页手动扫描/清空恢复自动发现、紧凑包 `brm` 总线就绪显示；旧版 Wi-Fi 三场景与快速通道回归通过。
- **版本**：固件 `v2.5.10-Link`（需刷入后才上报 `sip`；旧固件仍可用 192.168.4.1 或手动地址），App `2.6.1`（versionCode/build 18），Shell 16，界面包 v17（`minShell=16`）。

## App 2.6.0（Wi-Fi 数据通道：优先直连板子 HTTP，自动回退蓝牙）

- **问题**：App 之前所有 `/api/*` 都经蓝牙 HTTP 隧道串行转发，详情页/全量状态（21 KB）单次要 1–3 秒，且互相排队，操作明显卡顿。
- **方案**（参考 `Xingheee/p4can-bluetooth-wifi-hybrid` / `v4-hybrid` 的 Wi-Fi 优先传输层）：原生壳新增 `P4NET` 通道，直接 `http://192.168.4.1`（可改 `host:port`）请求板子 Web API，连接超时 1.5 s、读取 6 s，可并发；`ble-shim.js` 按以下优先级路由：
  1. 蓝牙已连接：`/api/state` 走原生 `ui` 单包、`/api/cmd` 走原生 `set`（约 0.1 s）；
  2. Wi-Fi 可达：其余 `/api/*`（含 `full=1`、灯光/座椅/NAG 等详情接口）全部直连 HTTP，毫秒级；
  3. Wi-Fi 失败或不可用：自动回退蓝牙 HTTP 隧道，两条链路可同时在线。
- **界面**：设备页新增「Wi-Fi 数据通道」入口（状态 + 板卡地址设置 + 重新检测）；仅 Wi-Fi 未连蓝牙时也显示「Wi-Fi 直连」并正常工作，不再强弹蓝牙连接面板；离线判定仅在两条链路都失败时触发。
- **轮询**：蓝牙链路下全量状态刷新从 12 s 放宽到 30 s（切页仍立即刷新），减少隧道排队；Wi-Fi 下保持 12 s。
- **平台**：Android `usesCleartextTraffic=true`（局域网 HTTP）；iOS 增加 ATS 局域网明文例外与本地网络权限说明。
- **验证**：Playwright 三种场景通过——仅 Wi-Fi（7 次请求全部走 Wi-Fi、0 次蓝牙）、BLE+Wi-Fi（state 走 BLE `ui`、`full=1` 走 Wi-Fi）、仅 BLE（全部走蓝牙隧道，回归通过）。
- **版本**：固件保持 `v2.5.9-Link`（无需重刷），App `2.6.0`（versionCode/build 17），Shell 15，界面包 v16（`minShell=15`）。

## App 2.5.9 / 固件 v2.5.9（蓝牙连接层加固）

- **电脑蓝牙实测固件侧**：`who` 0.04 s、`ui` 0.09–0.17 s（689 字节 / 68 字段）、`/api/state?full=1` 约 1.0 s（21 KB，合法 JSON）、`set` 正常；按 App 节奏做 32 秒压测（22 次 `ui` + 2 次 `full=1` + 3 次 `set`）0 失败。问题集中在手机原生连接层。
- **Android 连接层加固**：
  - `connecting` 卡死修复：上次连接尝试超过 12 秒无任何回调时允许重新发起；每次连接前先 `disconnect+close` 旧 GATT，避免状态 133。
  - 连接错误 / 断开 / 握手失败时统一关闭 GATT 并回调断开，不再留下半连接状态。
  - 握手改为 `waitLine("who","ok who")`：忽略过期行、失败自动重试一次，仍失败则明确报「握手失败」并清理连接。
  - 写回调偶发丢失时同一数据重发一次；连接失败/异常全部走回调提示，不再静默。
- **iOS 连接层加固**：CCCD 等待移出 CoreBluetooth 回调队列（不再阻塞 2 秒）；握手改为前缀匹配 + 重试一次，失败后取消连接并通知界面；连接新设备前先取消旧连接。
- **App 界面**：蓝牙连接面板与 Toast 直接显示原生层返回的具体失败原因（握手失败 / 连接错误: 133 / 服务发现失败 等），方便定位。
- **版本**：固件保持 `v2.5.9-Link`（无需重刷），App `2.5.9`（versionCode/build 16），Shell 14，界面包 v15（`minShell=14`）。

## v2.5.9-Link（内部测试：App 状态显示补齐 + 更多上游详情页 + 在线演示页）

- **功能基线对齐**：功能以 `VictorHall6055` 基线为准（完整源码与网页端一致），参考 `baicyber/P4can-No-Reboot` 补齐状态显示项，并对照 `ldchenzee/P4CAN-PureEdition`（上游 06066060606060 v3.29.3 功能清单）确认 App 覆盖全部模块：智驾核心、灯光、自动换挡、优化重启（TLSSC 免重启）、车辆与数据、网络、系统与维护。
- **蓝牙紧凑状态扩展**：`ui` 命令新增 AP 状态（ap/apv/apd）、原厂扭矩（tq）、Hands-On（ho）、R79 运行状态/成功/失败/最近发送（r79s/r79ok/r79f/r79a）、S3XY 蓝牙（sx/sxa/sxp/sxc）、越野 ALC（alc）以及三路 CAN 的在线/就绪/时延（b1~b3/br/ba1~ba3），单包约 680 字节。
- **App 首页新增状态卡片**：「智驾与注入状态」显示 AP 状态、原厂扭矩、NAG、转向灯、TLSSC、越野 ALC、S3XY 蓝牙、R79 注入与最近发送；「CAN 总线」显示三路 BODY/CHASSIS/PARTY 的 LIVE/等待报文/离线与时延。
- **新增 4 个详情页**：S3XY 蓝牙按钮（主机开关/自动回连/扫描/清除配对）、Nag 人工接管 Mode H（峰值/驻车扭矩、HO 策略与阈值、视觉救援）、系统诊断（芯片温度、复位原因、内存与 PSRAM、BLE 桥统计、CAN 总线、启动记录）、CAN GPIO 引脚（当前/已保存/默认映射只读查看）。
- **在线演示页**：新增 `docs/demo/`（`index.html` 演示中心、`web.html` 网页端模拟数据、`app.html` App 预览模式），`tools/build_demo.py` 一键重建；GitHub Actions `Build online demo` 在界面文件变更时自动重建并提交，演示页始终反映最新界面。
- **版本**：固件 `v2.5.9-Link`，Android/iOS `2.5.8`（versionCode/build 15），Shell 13，界面包 v14（`minShell=13`）。仅内部测试，不发布公开 Release。

## v2.5.8-Link（内部测试：修复 App 离线/板子未响应根因 + 上游功能详细设置页）

- **修复 `/api/state` 与 `/api/state?full=1` 返回非法 JSON（关键）**：`httpFastState` 合并子对象时误删了开头的 `{`，输出成 `"tlssc":"enabled":false,...` / `"profile":"canBusCount":3,...`，导致 App 走 HTTP 隧道时解析失败：全量状态拿不到（CAN 显示离线、控制页详情缺失）、回退请求报“板子未响应”。已改为完整拼接子对象，并用电脑蓝牙直连实测两个接口均返回合法 JSON（`/api/state` 11.8 KB / 0.56 s，`full=1` 21 KB / 1.0 s）。
- **修复 BLE `diag` 无响应**：`p4BleNotifyFmt` 缓冲只有 192 字节，`diag` 行被截断丢失换行符，客户端永远等不到完整行；扩到 512 字节后 `diag` 0.1 s 返回完整 205 字节。
- **修复 Android 13+ 蓝牙握手失败**：新增 API 33+ 的 `onCharacteristicChanged(g, c, value)` 回调直接取 `value`（旧回调在部分机型 `c.getValue()` 为空导致收不到任何响应）；CCCD 写入与握手等待移出 GATT 回调线程，避免 `onDescriptorWrite` 被阻塞、CCCD 永远等满 2 秒。
- **App 详细设置页（对齐上游原始面板）**：控制 → 更多 新增「上游功能详细设置」，包含 12 个详情页：灯光与领航模式、Nag Killer（方法/波形/扭矩滚轮/TSL9 全参数）、SmartShift（安全带/刹车门/协议/上限/冷却/平顺预设）、自动转向灯、TLSSC（高速门控/NOA 屏蔽/清缓存）、电池预热、R79（HW3/bit18/Mode1/AP 控制）、FSD 可视化、视觉限速控制、变道（ALC/无确认/ULC 越野与盲区）、国家/地图、服务模式。
- **App 状态显示修正**：CAN 总线在控制器就绪但未收到报文时显示「等待报文」（与网页端 WAITING 一致），未加载时显示「读取中」；设备页蓝牙指示改为真实状态圆点 + 已连接/连接中/未连接/网页直连；离线提示改为连续 2 次主轮询失败才出现，避免单次超时误报。
- **版本**：固件 `v2.5.8-Link`，Android/iOS `2.5.7`（versionCode/build 14），Shell 12，界面包 v13（`minShell=12`）。仅内部测试，不发布公开 Release。

## v2.5.7-Link（内部测试：网页 UI 换回自有 v2.5 版本 + 全链路审查修复）

- **网页 UI 换回以前的版本**：中英文 `dashboard_source` 恢复为我们自己的 v2.5 Tesla 风格界面（设置页 4 个合并入口：无线与网络 / 在线刷机 / 抓包与诊断 / 关于与致谢 + 车控总开关 + 板卡健康卡片），不再使用原作者基线页面。
- **修复蓝牙 `set` 驼峰键失效**：BLE 桥把键名转小写，导致 App 的 `blinkA` / `doorHz` / `contAp` / `doorCancel` / `apDrive` 全部返回 `err set`；改为保留原始键名。
- **修复 Android 快路径未启用**：`injectGlue` 的 `window.P4BLE` 缺少 `state` / `cmd` 方法，导致 App 仍在走 HTTP 隧道；补齐后 `/api/state` 与 `/api/cmd` 真正走原生 `ui` / `set` 单包快路径。
- **修复 App 紧凑状态覆盖详情字段**：`compactToState` 改为合并进现有状态对象，不再把 TLSSC 缓存/发送计数、灯光模板、预热目标温度、双闪参数等冲成默认值；补齐中继连接中 / NAPT / 网段冲突 / 延迟字段与刹车灯 0/1/2 档位。
- **iOS 快路径与 OTA**：`fastState` / `fastSet` 先清理过期缓冲行并只匹配 `ui ` / `ok set` 前缀；OTA 数据帧改为无应答写入（帧间 4 ms，保留 `err ota expect` 纠偏）；在线固件检查改读 `ota/manifest.json`，与 Android 一致。
- **OTA / 下载鉴权**：GitHub Token 只发给 `api.github.com`，不再附带在 `raw.githubusercontent.com` 固件下载请求上，避免旧 Token 导致在线更新失败。
- **BLE 队列与响应**：命令队列 8→16、OTA 帧队列 16→24，入队改为最多等待 12 ms 而非直接丢弃分片；OTA 期间桥任务轮询间隔缩短到 1 ms。
- **版本**：固件 `v2.5.7-Link`，Android/iOS `2.5.6`（versionCode/build 13），Shell 11，界面包 v12（`minShell=11`）。仅内部测试，不发布公开 Release。

## v2.5.5-Link（内部测试：蓝牙快路径 ui/set + 网页端恢复 VictorHall6055 基线）

- **蓝牙快路径（参考 baicyber）**：新增 BLE `ui` 命令，单包（约 400 字节，MTU 517 时一个通知）返回 App 首页/快捷开关所需的全部状态；`set k=v` 直接进程内执行。App 原生层新增 `P4BLE.state()` / `P4BLE.cmd()`，`/api/state`（非 full）与 `/api/cmd` 不再经过 HTTP 隧道，高频轮询不再占用 WebServer。
- **App 侧可靠性**：原生桥所有请求加 try/catch 兜底，JS 侧加 7 秒超时，避免原生回调丢失时轮询卡死；`ui` 失败时自动回退 HTTP `/api/state`。
- **网页仪表盘（已回退）**：v2.5.5 曾临时把网页仪表盘换回 `VictorHall6055` 基线版；v2.5.7 已换回我们自己的 v2.5 界面。
- **版本**：固件 `v2.5.5-Link`，Android/iOS `2.5.4`（versionCode/build 11），Shell 10，界面包 v10（`minShell=10`）。仅内部测试，不发布公开 Release。

## v2.5.4-Link（内部测试：修复 BLE 通知丢包 / MTU 过小 / 过期响应串包）

- **BLE 通知按连接间隔发送**：`p4BleNotifyRaw()` 原先每片只 `vTaskDelay(1)`（1 ms 连发），控制器 TX 队列很快溢出丢包，手机端收不齐 body 只能等满 9 秒超时；改为仅在还有后续分片时按 20 ms（小 MTU 时 8 ms）节流，单包响应（如 `ok set`）不再额外等待。
- **主动协商大 MTU**：固件 BLE 初始化时 `BLEDevice::setMTU(517)`；Android 在服务发现后若 MTU 仍为 23 会再请求一次 517，避免退回 20 字节分片（3 KB 状态要拆 150 个通知包）。
- **Android 丢弃过期响应**：`BleBridge` 记录当前等待的事务 id，收到非当前 id 的 `j ...` 只消费字节不投递，避免一次超时后旧响应串进新请求导致连环 9 秒超时。
- **版本**：固件 `v2.5.4-Link`，Android/iOS `2.5.3`（versionCode/build 10），Shell 9 / 界面包 v9 不变，需同时刷固件并安装新 App。仅内部测试，不发布公开 Release。

## v2.5.3-Link（内部测试：修复 v2.5.2 控制通道自死锁）

- **修复 `/api/cmd` 自死锁**：v2.5.2 的 `/api/cmd` 运行在 `webTask` 内，却调用 `p4BleSetQuick()` 再次向 `127.0.0.1:80` 发回环 HTTP，等于 WebServer 等待自己，每次命令必然 6 秒超时并阻塞整条 Web 服务（表现为 Wi-Fi 网页无响应、蓝牙已连接但板子未响应）。改为进程内 `p4ApplyQuickSet()` 直接调用底层设置函数，BLE `set` 与 `/api/cmd` 共用，不再产生嵌套 HTTP 事务。
- **Web 循环与上游对齐**：`webTask()` 回到纯 `server.handleClient()` + `vTaskDelay(1)`，优先级恢复 1、栈 20480；R79 时序/抓包拷贝/预热持久化三个后台服务移到 Core 1 独立低优先级任务；BLE 桥优先级提升到 2。
- **新增 BLE `diag` 诊断命令**：不依赖 WebServer，直接回传 `webBeat`、网络阶段、AP/BLE 状态、API 成功/失败计数与安全模式标志，便于在隧道异常时定位。
- **版本**：固件 `v2.5.3-Link`，与 v2.5.2 App / 界面包 v9 协议兼容，只需刷写固件。仅内部测试，不发布公开 Release。

## v2.5.2-Link（内部测试：精简控制链路，降低蓝牙 / Wi-Fi 延迟）

参考 `baicyber/P4can-No-Reboot` 的精简思路，重做手机端与固件之间的控制通道，功能范围不变：

- **单次状态轮询**：App 首页/自动化页不再每 1.2~5 秒并行轮询 6~9 个 `/api/*`，改为每 1.5 秒只请求一次 `/api/state` 精简包；控制/车况/设备页每 12 秒或切页时按需取一次 `/api/state?full=1`。精简包不读 NVS、不拼大数组，单次响应约 2 KB。
- **短命令控制**：所有开关与快捷按钮统一走 `POST /api/cmd?line=set k=v`（参数放 query，无 body/apib 分片），响应固定 `{"ok":true,"reply":"ok"}`；固件侧 `p4BleSetQuick()` 灯光路径带 `fast=1`，不再回传整份灯光状态。命令通过 App 内串行队列发送，乐观更新 UI，不再追加回读 GET。
- **命令优先与在飞保护**：轮询在命令在飞时暂停，开关在 `busy` 状态不被轮询回写；座椅长按保证同一时刻仅一条 `move`，松手 `stop` 严格排在其后。
- **Web 主循环瘦身**：`webTask()` 中的 R79 时序导出、抓包后台拷贝、预热持久化服务降频到 10 ms 一次，主循环保持贴近上游的纯 `server.handleClient()` 节奏；Web 任务优先级提升为 2。
- **版本**：固件 `v2.5.2-Link`，Android `2.5.2`（versionCode 9），iOS `2.5.2`（build 9），Shell 9，界面包 v9（`minShell=9`）。仅内部测试，不发布公开 Release。

## v2.5.1-Link（爆闪手势两段确认 · 网页设置合并 · 在线刷机 · 首页实车图）

- **远光爆闪手势改为「三连拉 + 长拉」**：3 秒内拉 3 次左拨杆后不再直接起爆，必须松开第 3 次，再单独长拉 ≥ 800 ms 才开始爆闪；长拉提前松手或 5 秒内未开始长拉自动取消；运行中单拉停止（600 ms 保护期后）；运行满 30 秒自动停止。第 3 次拉杆按住不放不会被当成第 4 次长拉。
- **网页设置页合并**：热点与射频、Wi-Fi 中继、中继域名过滤合并为「无线与网络」一个面板；抓包、CAN GPIO、系统诊断、重启合并为「抓包与诊断」；新增独立「在线刷机」页（选择 OTA `.bin` → 首字节 `0xE9` 校验 → 上传进度 → 轮询 `/api/ota/status` 等重启）。
- **网页视觉对齐 App**：浅灰底、白色卡片、黑色圆形快捷按钮、细线图标、黑色选中态，底部导航与 App 一致。
- **首页车辆图片**：换成白色 2022 款 Model Y 实车风格图片（App 总览与网页车辆卡片同步）。
- **文档**：README 重写，补全硬件/数据通路/各功能执行机制说明与演示截图；App 与界面包文档同步到 Shell 8 / 界面包 v8。
- **版本**：固件 `v2.5.1-Link`，Android `2.5.0`（versionCode 8），iOS `2.5.0`（build 8），Shell 8，界面包 v8（`minShell=8`）。
- **未新增车控功能**：功能范围仍与 v2.4 相同，全部在 `VictorHall6055` 基线能力内。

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
