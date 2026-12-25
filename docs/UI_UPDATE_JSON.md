# App 界面 JSON 热更新说明

本机制参考 `baicyber/P4can-No-Reboot` 的思路：**App（原生壳）只需安装一次，之后想改界面、调布局、加主题样式，只需要更新一个 JSON 文件，不用重新编译安装 APK / IPA。**

## 1. 文件格式（`p4-ui-update.json`）

本项目使用清晰直观的明文外层字段（无需维护签名私钥），文件内容为 UTF-8 编码的 JSON：

```json
{
  "version": 2,
  "minShell": 3,
  "logTitle": "更新说明（显示在 App 弹窗里）",
  "html": "<base64编码后的完整仪表盘HTML>",
  "sha256": "<原始HTML字节流的SHA-256十六进制小写>"
}
```

| 字段 | 类型 | 必填 | 说明 |
| --- | --- | --- | --- |
| `version` | int | 是 | 界面版本号，正整数。远程检查更新时，只有 `version` **大于**手机当前界面版本才会提示「立即更新」。本地手动导入可强制应用。出厂内置界面视为 `version = 1`。 |
| `minShell` | int | 是 | 要求的最低**原生壳版本**。v2.1 起的 App 原生壳 `SHELL_VERSION = 3`（v2.0 旧壳为 2，无法加载 minShell=3 的新界面，需先升级 App）。若 JSON 要求的 `minShell` 大于当前壳版本，App 会拒绝加载并提示升级 App —— 这样你在 HTML 里用到新的原生能力时不会闪退。 |
| `logTitle` | string | 否 | 更新日志说明，更新确认弹窗中展示。 |
| `html` | string | 是 | **完整 HTML 页面**（不是片段）的 UTF-8 字节做 Base64 编码。支持 Base64 换行（解码时忽略非 Base64 字符）。 |
| `sha256` | string | 推荐 | 对**未编码的原始 HTML 字节**计算的 SHA-256（64 位小写 hex）。App 会强制校验，不一致则拒绝应用，防止下载半截损坏页面导致白屏。 |

> 兼容说明：如果拿到外层形如 `{"payload": "<base64>"}` 的文件（把上述对象整体再做一层 Base64 放在 `payload` 里），App 也会自动解开解析，便于与其他同类工具互通。

## 2. 一键生成 JSON

修改以下任一处界面文件后（本项目使用的是**中文正式版仪表盘**）：

- 主界面 HTML：`apps/app_ui.html`
- 主题 CSS：修改 `scripts/fusion-theme.css` 后先运行 `python ../scripts/apply_theme.py` 应用到 HTML

执行：

```bash
# 在仓库根目录运行；--version 不填时若已有 p4-ui-update.json 会自动在旧版本号 +1
python tools/make_ui_update.py --version 3 --log "优化功能页卡片间距与深色对比度"
```

默认输出到仓库根目录的 `p4-ui-update.json`（同时可用 `--html` 指定其它 HTML、`--out` 指定输出路径）。

> 注意：JSON 内嵌的 HTML 中 `/api/...` 请求会自动被 App 注入的 `ble-shim.js` 接管走蓝牙隧道，因此**界面更新里不需要、也不应该写死 `http://192.168.4.1` 的绝对地址**，保持相对路径 `/api/...` 即可。

## 3. 手机端三种更新方式

App 顶栏「界面」按钮打开菜单：

1. **从本地文件导入 JSON 界面（最推荐，私有仓库零配置）**
   - 你在电脑或手机浏览器上从 GitHub 私有仓库下载 `p4-ui-update.json`（微信文件助手传到手机也可以，选择用其他应用打开/保存到文件管理器）；
   - App 内点「从本地文件导入 JSON 界面」选中该文件 → 弹出版本号与说明 → 点「立即应用」。
   - **完全不需要网络、不需要 Token，支持任意升降级测试。**
2. **检查远程 JSON 界面更新（远程自动检查）**
   - 默认地址：`https://raw.githubusercontent.com/HalfBilt/P4CAN-Fusion/main/p4-ui-update.json`（每次把根目录的 `p4-ui-update.json` 推送到仓库 `main` 分支，用户检查更新即可获取）。
   - 也可在「设置界面更新地址 / Token」里改为 GitHub Release 附件地址（例如 `https://github.com/HalfBilt/P4CAN-Fusion/releases/latest/download/p4-ui-update.json`）。
   - 因为仓库是**私有**的，直接下载 raw 链接或 Release 链接需要 GitHub 鉴权：在设置里填入你自己的 **GitHub Token**（只读权限 PAT 即可；App 会带 `Authorization: Bearer ...` 请求，对 Release 链接自动改走 GitHub Assets API 下载）。
   - 如果你把 JSON 放到**公开可访问的静态地址**（公开 Gist、自己的静态服务器等），URL 里不填 Token 也能直接检查更新。
3. **恢复出厂内置界面**
   - 一键删除手机上保存的 JSON 界面文件，回到安装包里自带的界面（版本记为 v1）。

## 4. 为什么比「每次从板子拉网页」更快更好

- 传统蓝牙直连网页端是把板子上的 HTML（gzip 后约 125KB）通过蓝牙 GATT 下载到手机，一次就要十几到三十秒，而且换界面得重刷固件。
- 本方案 HTML 存在手机本地，页面**秒开**；蓝牙只传输几 KB 的 JSON API 数据。后续你想调整页面布局、主题配色、菜单文案，都不用重新刷板子固件，也不用重装 App —— **改 HTML → 跑一下 `make_ui_update.py` → 发个 JSON 文件到手机导入就完事**。
