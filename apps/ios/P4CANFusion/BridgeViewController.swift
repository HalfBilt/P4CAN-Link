import UIKit
import WebKit
import UniformTypeIdentifiers
import CryptoKit

/// P4CAN Link iOS 原生壳：
/// - 通过自定义 scheme `p4can://` 本地加载内置或 JSON 更新后的仪表盘 HTML（秒开）；
/// - 页面内 /api/* 请求经 PCAN GATT BLE 隧道转发到板子本机 Web API；
/// - 支持远程 / 本地 JSON 界面热更新与蓝牙 OTA 固件升级。
final class BridgeViewController: UIViewController, WKScriptMessageHandler, WKUIDelegate, WKNavigationDelegate, UIDocumentPickerDelegate {

    private let bridge = BleBridge()
    private let bleIoQueue = DispatchQueue(label: "com.p4can.ble.io", qos: .userInitiated)
    private let uiUpdater = UiUpdater()
    private let schemeHandler = LocalSchemeHandler()
    private let homeURL = URL(string: "p4can://app/index.html")!

    private var statusLabel: UILabel!
    private var connectButton: UIButton!
    private var uiButton: UIButton!
    private var otaButton: UIButton!
    private var progressView: UIProgressView!
    private var webView: WKWebView!
    private var overlay: UIView!
    private var deviceStack: UIStackView!

    private var ready = false
    private var otaRunning = false
    private var userDisconnected = false
    private var bleReconnectFailures = 0
    private var webViewLoaded = false

    // P4App 原生桥状态
    private var jsDevices: [[String: Any]] = []
    private var jsScanning = false
    private var lastStateText = "未连接"
    private var connectedDeviceName = ""
    private var pendingUiBundle: UiUpdater.BundleInfo?
    private var otaFromJs = false
    private var activeDownloader: P4Downloader?
    private var exportFileUrl: URL?
    private var exportHandle: FileHandle?
    private var exportBytes: Int64 = 0

    enum PickerPurpose { case firmware, uiJson, export }
    private var pickerPurpose: PickerPurpose = .firmware

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = UIColor(red: 0.90, green: 0.94, blue: 0.99, alpha: 1)
        buildUi()
        schemeHandler.isOtaRunning = { [weak self] in self?.otaRunning == true }
        wireBridge()
        webViewLoaded = true
        loadDashboard()
        DispatchQueue.main.asyncAfter(deadline: .now() + 0.8) { [weak self] in
            guard let self = self else { return }
            let saved = UserDefaults.standard.string(forKey: "lastBleUuid") ?? ""
            if let uuid = UUID(uuidString: saved), !self.ready {
                self.lastStateText = "正在自动重连上次设备 …"
                self.emitBleState()
                self.bridge.connectByIdentifier(uuid, fallbackToScan: true)
            } else {
                self.emitBleState()
            }
        }
    }

    // MARK: - UI

    private func buildUi() {
        let bar = UIView()
        bar.backgroundColor = .white
        bar.isHidden = true
        bar.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(bar)

        statusLabel = UILabel()
        statusLabel.font = UIFont.systemFont(ofSize: 12.5)
        statusLabel.textColor = UIColor(red: 0.06, green: 0.09, blue: 0.16, alpha: 1)
        statusLabel.text = "未连接 · 自动扫描中"
        statusLabel.lineBreakMode = .byTruncatingTail
        statusLabel.translatesAutoresizingMaskIntoConstraints = false
        bar.addSubview(statusLabel)

        connectButton = makeButton("连接")
        connectButton.addTarget(self, action: #selector(onConnectTapped), for: .touchUpInside)
        uiButton = makeButton("界面")
        uiButton.addTarget(self, action: #selector(onUiMenuTapped), for: .touchUpInside)
        otaButton = makeButton("OTA")
        otaButton.addTarget(self, action: #selector(onOtaTapped), for: .touchUpInside)

        let buttons = UIStackView(arrangedSubviews: [connectButton, uiButton, otaButton])
        buttons.axis = .horizontal
        buttons.spacing = 2
        buttons.translatesAutoresizingMaskIntoConstraints = false
        bar.addSubview(buttons)

        progressView = UIProgressView(progressViewStyle: .bar)
        progressView.progressTintColor = UIColor(red: 0.18, green: 0.42, blue: 1.0, alpha: 1)
        progressView.isHidden = true
        progressView.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(progressView)

        let config = WKWebViewConfiguration()
        config.defaultWebpagePreferences.allowsContentJavaScript = true
        schemeHandler.bridge = bridge
        schemeHandler.htmlProvider = { [weak self] in self?.uiUpdater.loadHtml() ?? "" }
        config.setURLSchemeHandler(schemeHandler, forURLScheme: "p4can")
        config.userContentController.add(WeakScriptHandler(target: self), name: "p4ble")
        config.userContentController.add(WeakScriptHandler(target: self), name: "p4net")
        config.userContentController.add(WeakScriptHandler(target: self), name: "p4app")

        webView = WKWebView(frame: .zero, configuration: config)
        webView.uiDelegate = self
        webView.navigationDelegate = self
        webView.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(webView)

        overlay = buildOverlay()
        overlay.translatesAutoresizingMaskIntoConstraints = false
        view.addSubview(overlay)
        overlay.isHidden = true

        NSLayoutConstraint.activate([
            bar.topAnchor.constraint(equalTo: view.safeAreaLayoutGuide.topAnchor),
            bar.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            bar.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            bar.heightAnchor.constraint(equalToConstant: 0),

            statusLabel.leadingAnchor.constraint(equalTo: bar.leadingAnchor, constant: 12),
            statusLabel.centerYAnchor.constraint(equalTo: bar.centerYAnchor),
            statusLabel.trailingAnchor.constraint(lessThanOrEqualTo: buttons.leadingAnchor, constant: -6),

            buttons.trailingAnchor.constraint(equalTo: bar.trailingAnchor, constant: -6),
            buttons.centerYAnchor.constraint(equalTo: bar.centerYAnchor),

            progressView.topAnchor.constraint(equalTo: bar.bottomAnchor),
            progressView.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            progressView.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            progressView.heightAnchor.constraint(equalToConstant: 3),

            webView.topAnchor.constraint(equalTo: progressView.bottomAnchor),
            webView.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            webView.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            webView.bottomAnchor.constraint(equalTo: view.bottomAnchor),

            overlay.topAnchor.constraint(equalTo: progressView.bottomAnchor),
            overlay.leadingAnchor.constraint(equalTo: view.leadingAnchor),
            overlay.trailingAnchor.constraint(equalTo: view.trailingAnchor),
            overlay.bottomAnchor.constraint(equalTo: view.bottomAnchor),
        ])
    }

    private func makeButton(_ title: String) -> UIButton {
        let b = UIButton(type: .system)
        b.setTitle(title, for: .normal)
        b.setTitleColor(UIColor(red: 0.18, green: 0.42, blue: 1.0, alpha: 1), for: .normal)
        b.titleLabel?.font = UIFont.systemFont(ofSize: 13, weight: .semibold)
        b.contentEdgeInsets = UIEdgeInsets(top: 6, left: 10, bottom: 6, right: 10)
        return b
    }

    private func buildOverlay() -> UIView {
        let box = UIView()
        box.backgroundColor = UIColor(red: 0.93, green: 0.96, blue: 0.99, alpha: 1)

        let title = UILabel()
        title.text = "连接蓝牙设备"
        title.font = UIFont.systemFont(ofSize: 20, weight: .semibold)
        title.textColor = UIColor(red: 0.06, green: 0.09, blue: 0.16, alpha: 1)

        let hint = UILabel()
        hint.numberOfLines = 0
        hint.font = UIFont.systemFont(ofSize: 13)
        hint.textColor = UIColor(red: 0.35, green: 0.41, blue: 0.5, alpha: 1)
        hint.text = "蓝牙直连板子，无需连接 Wi-Fi。\n选择下方搜索到的 P4CAN Link 设备即可控制与刷写固件。"

        let row = UIStackView()
        row.axis = .horizontal
        row.distribution = .fillEqually
        row.spacing = 10

        let scan = makeCardButton("重新扫描")
        scan.addTarget(self, action: #selector(startScan), for: .touchUpInside)
        let close = makeCardButton("返回界面")
        close.addTarget(self, action: #selector(closeOverlay), for: .touchUpInside)
        row.addArrangedSubview(scan)
        row.addArrangedSubview(close)

        deviceStack = UIStackView()
        deviceStack.axis = .vertical
        deviceStack.spacing = 8

        let scroll = UIScrollView()
        scroll.addSubview(deviceStack)
        deviceStack.translatesAutoresizingMaskIntoConstraints = false
        NSLayoutConstraint.activate([
            deviceStack.topAnchor.constraint(equalTo: scroll.topAnchor, constant: 8),
            deviceStack.leadingAnchor.constraint(equalTo: scroll.leadingAnchor),
            deviceStack.trailingAnchor.constraint(equalTo: scroll.trailingAnchor),
            deviceStack.bottomAnchor.constraint(equalTo: scroll.bottomAnchor),
            deviceStack.widthAnchor.constraint(equalTo: scroll.widthAnchor),
        ])

        let stack = UIStackView(arrangedSubviews: [title, hint, row, scroll])
        stack.axis = .vertical
        stack.spacing = 12
        stack.translatesAutoresizingMaskIntoConstraints = false
        box.addSubview(stack)
        NSLayoutConstraint.activate([
            stack.topAnchor.constraint(equalTo: box.topAnchor, constant: 24),
            stack.leadingAnchor.constraint(equalTo: box.leadingAnchor, constant: 20),
            stack.trailingAnchor.constraint(equalTo: box.trailingAnchor, constant: -20),
            stack.bottomAnchor.constraint(equalTo: box.bottomAnchor, constant: -20),
        ])
        return box
    }

    private func makeCardButton(_ title: String) -> UIButton {
        let b = UIButton(type: .system)
        b.setTitle(title, for: .normal)
        b.setTitleColor(UIColor(red: 0.18, green: 0.42, blue: 1.0, alpha: 1), for: .normal)
        b.titleLabel?.font = UIFont.systemFont(ofSize: 14, weight: .semibold)
        b.backgroundColor = .white
        b.layer.cornerRadius = 12
        b.contentEdgeInsets = UIEdgeInsets(top: 10, left: 12, bottom: 10, right: 12)
        return b
    }

    // MARK: - BLE 回调

    private func wireBridge() {
        bridge.onState = { [weak self] text in
            guard let self = self else { return }
            self.statusLabel.text = text
            self.lastStateText = text
            self.emitBleState()
        }
        bridge.onFound = { [weak self] name, uuid, rssi in
            guard let self = self else { return }
            self.addDevice(name: name, uuid: uuid, rssi: rssi)
            if self.jsScanning && !self.jsDevices.contains(where: { ($0["id"] as? String) == uuid.uuidString }) {
                self.jsDevices.append(["id": uuid.uuidString, "name": name, "rssi": rssi])
                self.emitDevices()
            }
            let saved = UserDefaults.standard.string(forKey: "lastBleUuid") ?? ""
            if !self.ready && !self.userDisconnected && uuid.uuidString == saved {
                self.bridge.stopScan()
                self.bridge.connectByIdentifier(uuid)
            }
        }
        bridge.onReady = { [weak self] info in
            guard let self = self else { return }
            self.ready = true
            self.userDisconnected = false
            self.jsScanning = false
            self.bleReconnectFailures = 0
            self.lastStateText = "已连接"
            self.connectedDeviceName = UserDefaults.standard.string(forKey: "lastBleName") ?? ""
            self.connectButton.setTitle("已连接", for: .normal)
            self.statusLabel.text = "已连接 · 蓝牙隧道就绪"
            self.showOverlay(false)
            self.emitBleState()
            if !self.webViewLoaded {
                self.webViewLoaded = true
                self.loadDashboard()
            }
            _ = info
        }
        bridge.onDisconnected = { [weak self] in
            guard let self = self else { return }
            self.ready = false
            self.jsScanning = false
            self.lastStateText = "已断开"
            self.connectButton.setTitle("连接", for: .normal)
            self.statusLabel.text = "已断开 · 点击「连接」重新连接"
            self.emitBleState()
            if !self.userDisconnected && !self.otaRunning && self.bleReconnectFailures < 5 {
                let delaySec = min(24.0, 3.0 * pow(2.0, Double(self.bleReconnectFailures)))
                self.bleReconnectFailures += 1
                DispatchQueue.main.asyncAfter(deadline: .now() + delaySec) { [weak self] in
                    guard let self = self, !self.ready && !self.userDisconnected && !self.otaRunning else { return }
                    if let s = UserDefaults.standard.string(forKey: "lastBleUuid"), let uuid = UUID(uuidString: s) {
                        self.bridge.connectByIdentifier(uuid, fallbackToScan: true)
                    }
                }
            }
        }
        bridge.onOtaProgress = { [weak self] written, total in
            guard let self = self, total > 0 else { return }
            let pct = Float(written) / Float(total)
            self.progressView.isHidden = false
            self.progressView.progress = pct
            self.statusLabel.text = "OTA 写入 \(Int(pct * 100))% (\(written)/\(total))"
            self.emitOta("write", written, total)
        }
        bridge.onOtaDone = { [weak self] ok, message in
            guard let self = self else { return }
            self.otaRunning = false
            self.emitOtaDone(ok, message)
            if self.otaFromJs {
                self.otaFromJs = false
                self.progressView.isHidden = true
                if ok {
                    self.userDisconnected = true
                    self.bridge.disconnect()
                    DispatchQueue.main.asyncAfter(deadline: .now() + 12.0) { [weak self] in
                        guard let self = self, !self.ready else { return }
                        self.userDisconnected = false
                        self.bridge.startScan()
                    }
                }
                return
            }
            if ok {
                self.progressView.progress = 1
                self.statusLabel.text = "OTA 完成，设备重启中…"
                self.alert(title: "升级成功", message: "设备正在重启，请稍候重新连接蓝牙。") { _ in
                    self.progressView.isHidden = true
                    self.userDisconnected = true
                    self.bridge.disconnect()
                }
            } else {
                self.progressView.isHidden = true
                self.statusLabel.text = "OTA 失败：\(message)"
                self.alert(title: "升级失败", message: message)
            }
        }
    }

    private func addDevice(name: String, uuid: UUID, rssi: Int) {
        guard let stack = deviceStack else { return }
        for v in stack.arrangedSubviews {
            if let b = v as? UIButton, b.accessibilityIdentifier == uuid.uuidString { return }
        }
        let b = makeCardButton("\(name)\n\(uuid.uuidString.prefix(8))…  RSSI \(rssi)")
        b.contentHorizontalAlignment = .leading
        b.titleLabel?.numberOfLines = 2
        b.titleLabel?.font = UIFont.systemFont(ofSize: 13)
        b.accessibilityIdentifier = uuid.uuidString
        b.addAction(UIAction { [weak self] _ in
            guard let self = self else { return }
            self.bridge.stopScan()
            self.jsScanning = false
            UserDefaults.standard.set(uuid.uuidString, forKey: "lastBleUuid")
            UserDefaults.standard.set(name, forKey: "lastBleName")
            self.userDisconnected = false
            self.bridge.connectByIdentifier(uuid)
            self.statusLabel.text = "正在连接所选设备…"
        }, for: .touchUpInside)
        stack.addArrangedSubview(b)
    }

    @objc private func startScan() {
        deviceStack.arrangedSubviews.forEach { $0.removeFromSuperview() }
        statusLabel.text = "正在扫描蓝牙设备…"
        jsScanning = true
        jsDevices.removeAll()
        emitDevices()
        bridge.startScan()
        DispatchQueue.main.asyncAfter(deadline: .now() + 12.0) { [weak self] in
            guard let self = self, self.jsScanning else { return }
            self.jsScanning = false
            self.bridge.stopScan()
        }
    }

    @objc private func closeOverlay() {
        showOverlay(false)
    }

    @objc private func onConnectTapped() {
        if ready {
            let a = UIAlertController(title: "蓝牙连接", message: "当前已通过蓝牙连接板子。", preferredStyle: .actionSheet)
            a.addAction(UIAlertAction(title: "断开连接", style: .destructive) { [weak self] _ in
                self?.userDisconnected = true
                self?.bridge.disconnect()
            })
            a.addAction(UIAlertAction(title: "断开并扫描其他设备", style: .default) { [weak self] _ in
                guard let self = self else { return }
                self.userDisconnected = true
                self.bridge.disconnect()
                self.showOverlay(true)
                self.startScan()
            })
            a.addAction(UIAlertAction(title: "取消", style: .cancel))
            a.popoverPresentationController?.sourceView = connectButton
            present(a, animated: true)
        } else {
            userDisconnected = false
            showOverlay(true)
            startScan()
        }
    }

    private func showOverlay(_ show: Bool) {
        overlay.isHidden = !show
    }

    private func loadDashboard() {
        var comps = URLComponents(url: homeURL, resolvingAgainstBaseURL: false)!
        comps.queryItems = [URLQueryItem(name: "t", value: String(Int(Date().timeIntervalSince1970)))]
        webView.load(URLRequest(url: comps.url ?? homeURL))
    }

    // MARK: - 界面 JSON 更新菜单

    @objc private func onUiMenuTapped() {
        let a = UIAlertController(title: "界面与 App 设置", message: uiUpdater.statusSummary(), preferredStyle: .actionSheet)
        a.addAction(UIAlertAction(title: "检查远程 JSON 界面更新", style: .default) { [weak self] _ in
            self?.startRemoteUiCheck()
        })
        a.addAction(UIAlertAction(title: "从本地文件导入 JSON 界面", style: .default) { [weak self] _ in
            self?.openDocumentPicker(purpose: .uiJson)
        })
        a.addAction(UIAlertAction(title: "设置界面更新地址 / Token", style: .default) { [weak self] _ in
            self?.showUpdateUrlDialog()
        })
        a.addAction(UIAlertAction(title: "恢复出厂内置界面", style: .destructive) { [weak self] _ in
            guard let self = self else { return }
            self.uiUpdater.reset()
            self.loadDashboard()
            self.toast("已恢复内置界面")
        })
        a.addAction(UIAlertAction(title: "刷新当前页面", style: .default) { [weak self] _ in
            self?.loadDashboard()
        })
        a.addAction(UIAlertAction(title: "取消", style: .cancel))
        a.popoverPresentationController?.sourceView = uiButton
        present(a, animated: true)
    }

    private var uiUpdateDefaultUrl: String {
        "https://raw.githubusercontent.com/HalfBilt/P4CAN-Link/main/p4-ui-update.json"
    }

    /// 国内网络 raw.githubusercontent.com 经常不可达，依次自动回退到 CDN 与 Release。
    private var uiUpdateFallbackUrls: [String] {
        [
            uiUpdateDefaultUrl,
            "https://fastly.jsdelivr.net/gh/HalfBilt/P4CAN-Link@main/p4-ui-update.json",
            "https://github.com/HalfBilt/P4CAN-Link/releases/download/v3.1.9/p4-ui-update.json"
        ]
    }

    private func uiUpdateSourceList() -> [String] {
        let defaults = UserDefaults.standard
        var urls: [String] = []
        if let custom = defaults.string(forKey: "uiUpdateUrl"), !custom.trimmingCharacters(in: .whitespacesAndNewlines).isEmpty {
            urls.append(custom.trimmingCharacters(in: .whitespacesAndNewlines))
        }
        for u in uiUpdateFallbackUrls where !urls.contains(u) { urls.append(u) }
        return urls
    }

    private func startRemoteUiCheck() {
        let defaults = UserDefaults.standard
        let ts = String(Int(Date().timeIntervalSince1970 * 1000))
        let urls = uiUpdateSourceList().map { $0 + ($0.contains("?") ? "&" : "?") + "_t=" + ts }
        let token = defaults.string(forKey: "githubToken") ?? ""
        statusLabel.text = "正在检查界面更新…"
        uiUpdater.fetchRemote(urls: urls, token: token) { [weak self] result in
            guard let self = self else { return }
            self.statusLabel.text = self.ready ? "已连接 · 蓝牙隧道就绪" : "未连接"
            switch result {
            case .failure(let err):
                self.alert(title: "界面更新检查失败", message: "\(err.localizedDescription)\n\n也可以从 GitHub 下载 p4-ui-update.json 到手机后，选择「从本地文件导入 JSON 界面」。")
            case .success(let bundle):
                let cur = self.uiUpdater.currentVersion()
                let msg = (bundle.logTitle.isEmpty ? "" : "\(bundle.logTitle)\n\n") + "服务器版本: v\(bundle.version)，当前界面: v\(cur)"
                let a = UIAlertController(title: bundle.version > cur ? "发现新界面 v\(bundle.version)" : "当前界面已是最新",
                                          message: msg, preferredStyle: .alert)
                a.addAction(UIAlertAction(title: "关闭", style: .cancel))
                a.addAction(UIAlertAction(title: bundle.version > cur ? "立即更新" : "强制重新应用", style: .default) { [weak self] _ in
                    guard let self = self else { return }
                    do {
                        try self.uiUpdater.applyBundle(bundle)
                        self.toast("界面已更新到 v\(bundle.version)")
                        self.loadDashboard()
                    } catch {
                        self.toast("保存失败: \(error.localizedDescription)")
                    }
                })
                self.present(a, animated: true)
            }
        }
    }

    private func showUpdateUrlDialog() {
        let defaults = UserDefaults.standard
        let a = UIAlertController(title: "JSON 界面更新源设置",
                                  message: "留空则使用内置多源自动回退（GitHub Raw → jsDelivr CDN → Release）。\n亦可填写自定义 JSON 地址，或直接用「本地文件导入」。",
                                  preferredStyle: .alert)
        a.addTextField { tf in
            tf.placeholder = "JSON 下载 URL"
            tf.text = defaults.string(forKey: "uiUpdateUrl") ?? "https://raw.githubusercontent.com/HalfBilt/P4CAN-Link/main/p4-ui-update.json"
            tf.autocapitalizationType = .none
            tf.keyboardType = .URL
        }
        a.addTextField { tf in
            tf.placeholder = "GitHub Token（公开仓库可留空）"
            tf.text = defaults.string(forKey: "githubToken")
            tf.isSecureTextEntry = true
        }
        a.addAction(UIAlertAction(title: "取消", style: .cancel))
        a.addAction(UIAlertAction(title: "保存", style: .default) { _ in
            defaults.set(a.textFields?.first?.text?.trimmingCharacters(in: .whitespacesAndNewlines) ?? "", forKey: "uiUpdateUrl")
            defaults.set(a.textFields?.last?.text?.trimmingCharacters(in: .whitespacesAndNewlines) ?? "", forKey: "githubToken")
        })
        present(a, animated: true)
    }

    private func resolveOtaWifiHost() -> String? {
        let primary = wifiHost()
        if wifiProbe(primary) { return primary }
        if primary != "192.168.4.1" && wifiProbe("192.168.4.1") { return "192.168.4.1" }
        Thread.sleep(forTimeInterval: 0.6)
        if wifiProbe(primary) { return primary }
        if primary != "192.168.4.1" && wifiProbe("192.168.4.1") { return "192.168.4.1" }
        return nil
    }

    private func startFirmwareUpload(_ data: Data) {
        otaRunning = true
        otaFromJs = true
        progressView.isHidden = false
        progressView.progress = 0
        statusLabel.text = "OTA 准备中…"
        emitOta("write", 0, data.count)
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            guard let self = self else { return }
            let otaHost = self.resolveOtaWifiHost()
            DispatchQueue.main.async {
                if let host = otaHost {
                    // 蓝牙与 Wi-Fi 共存状态下，手机端先主动断开 BLE 并静置 0.45s，
                    // 彻底避免手机与板端 ESP32-C6 的 2.4GHz 单射频 + SDIO 通道争抢导致上传卡死。
                    let hadBle = self.ready
                    let startUpload = { [weak self] in
                        guard let self = self else { return }
                        self.statusLabel.text = "Wi-Fi OTA 上传中（\(host)）…"
                        self.wifiOtaUpload(data, host: host) { [weak self] ok, msg in
                            DispatchQueue.main.async {
                                guard let self = self else { return }
                                let reconnectBleIfNeeded = { [weak self] in
                                    guard let self = self, hadBle, !self.ready, !self.userDisconnected, !self.otaRunning else { return }
                                    if let s = UserDefaults.standard.string(forKey: "lastBleUuid"), let uuid = UUID(uuidString: s) {
                                        self.bridge.connectByIdentifier(uuid, fallbackToScan: true)
                                    }
                                }
                                if ok {
                                    self.otaRunning = false
                                    self.progressView.progress = 1
                                    self.statusLabel.text = "OTA 完成，设备重启中…"
                                    self.emitOtaDone(true, "Wi-Fi 升级完成，板子正在重启")
                                    self.emitNativeNotifyUI("升级成功", "Wi-Fi 刷写完成，板子正在重启。")
                                    DispatchQueue.main.asyncAfter(deadline: .now() + 11.0) { [weak self] in
                                        self?.loadDashboard()
                                        reconnectBleIfNeeded()
                                    }
                                } else {
                                    self.otaRunning = false
                                    self.progressView.isHidden = true
                                    self.statusLabel.text = "OTA 失败：\(msg)"
                                    self.emitOtaDone(false, msg)
                                    self.emitNativeNotifyUI("升级失败", msg)
                                    DispatchQueue.main.asyncAfter(deadline: .now() + 1.5) {
                                        reconnectBleIfNeeded()
                                    }
                                }
                            }
                        }
                    }
                    if hadBle {
                        self.statusLabel.text = "暂停蓝牙连接，切换纯净 Wi-Fi 通道…"
                        self.bridge.disconnect()
                        DispatchQueue.main.asyncAfter(deadline: .now() + 0.45, execute: startUpload)
                    } else {
                        startUpload()
                    }
                } else if self.ready {
                    self.statusLabel.text = "蓝牙 OTA 开始中…"
                    self.bridge.otaStart(data)
                } else {
                    self.otaRunning = false
                    self.progressView.isHidden = true
                    self.statusLabel.text = "OTA 失败"
                    self.emitOtaDone(false, "Wi-Fi 不可达且蓝牙未连接")
                }
            }
        }
    }

    private func emitNativeNotifyUI(_ title: String, _ msg: String) {
        let a = UIAlertController(title: title, message: msg, preferredStyle: .alert)
        a.addAction(UIAlertAction(title: "好", style: .default))
        present(a, animated: true)
    }

    private func wifiOtaUpload(_ data: Data, host: String, completion: @escaping (Bool, String) -> Void) {
        let boundary = "P4CANOTA"
        let head = "--\(boundary)\r\nContent-Disposition: form-data; name=\"update\"; filename=\"firmware.bin\"\r\nContent-Type: application/octet-stream\r\n\r\n".data(using: .utf8)!
        let tail = "\r\n--\(boundary)--\r\n".data(using: .utf8)!
        var body = Data(); body.append(head); body.append(data); body.append(tail)
        guard let url = URL(string: "http://\(host)/update") else {
            completion(false, "无效的板子 Wi-Fi 地址"); return
        }
        var req = URLRequest(url: url)
        req.httpMethod = "POST"
        req.timeoutInterval = 240
        req.setValue("multipart/form-data; boundary=\(boundary)", forHTTPHeaderField: "Content-Type")
        req.setValue("\(body.count)", forHTTPHeaderField: "Content-Length")
        req.setValue("close", forHTTPHeaderField: "Connection")
        let delegate = WifiOtaProgressDelegate(body: body, onProgress: { [weak self] sent, total in
            DispatchQueue.main.async {
                self?.emitOta("wifi", Int(sent), Int(total))
                if total > 0 { self?.progressView.progress = Float(sent) / Float(total) }
            }
        }, onComplete: completion)
        let cfg = URLSessionConfiguration.default
        cfg.allowsCellularAccess = false
        cfg.waitsForConnectivity = false
        cfg.timeoutIntervalForRequest = 120
        cfg.timeoutIntervalForResource = 260
        let sess = URLSession(configuration: cfg, delegate: delegate, delegateQueue: nil)
        delegate.session = sess
        let task = sess.uploadTask(withStreamedRequest: req)
        task.resume()
    }

    // MARK: - 固件 OTA 与文件选择

    @objc private func onOtaTapped() {
        if otaRunning {
            toast("升级进行中…")
            return
        }
        if !ready {
            toast("正在检测 Wi-Fi 直连…")
            DispatchQueue.global(qos: .userInitiated).async { [weak self] in
                guard let self = self else { return }
                let wok = self.wifiProbe() || (self.wifiHost() != "192.168.4.1" && self.wifiProbe("192.168.4.1"))
                DispatchQueue.main.async {
                    if !self.ready && !wok {
                        self.toast("请先连接板子 Wi-Fi 热点或蓝牙再升级固件")
                        self.onConnectTapped()
                        return
                    }
                    self.openDocumentPicker(purpose: .firmware)
                }
            }
            return
        }
        openDocumentPicker(purpose: .firmware)
    }

    private func fetchAppUpdateManifestOrRelease(cbId: Int) {
        let u = "https://raw.githubusercontent.com/HalfBilt/P4CAN-Link/main/app-update.json?_t=" + String(Int(Date().timeIntervalSince1970 * 1000))
        guard let url = URL(string: u) else {
            fetchLatestRelease { [weak self] rel in self?.resolveApp(cbId: cbId, ok: true, payload: rel) }
            return
        }
        var req = URLRequest(url: url)
        req.cachePolicy = .reloadIgnoringLocalAndRemoteCacheData
        req.timeoutInterval = 12
        URLSession.shared.dataTask(with: req) { [weak self] data, _, _ in
            guard let self = self else { return }
            if let data = data, let obj = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
               let ver = obj["version"] as? String, let ios = obj["ios"] as? [String: Any] {
                let latest = self.parseVersion(ver), cur = self.parseVersion(self.appVersionName())
                let page = ios["page"] as? String ?? ios["url"] as? String ?? ""
                let payload: [String: Any] = [
                    "ok": true,
                    "available": self.cmpVersion(latest, cur) > 0,
                    "version": ver,
                    "tag": "v" + ver,
                    "current": self.appVersionName(),
                    "notes": obj["notes"] as? String ?? "",
                    "url": page,
                    "htmlUrl": page,
                    "canInstall": false,
                    "size": ios["size"] as? Int ?? 0,
                    "sha256": ios["sha256"] as? String ?? ""
                ]
                self.resolveApp(cbId: cbId, ok: true, payload: payload)
            } else {
                self.fetchLatestRelease { [weak self] rel in
                    self?.resolveApp(cbId: cbId, ok: true, payload: rel)
                }
            }
        }.resume()
    }

    private func openDocumentPicker(purpose: PickerPurpose) {
        pickerPurpose = purpose
        let types: [UTType] = purpose == .firmware ? [.data, UTType(filenameExtension: "bin") ?? .data] : [.json, .data]
        let picker = UIDocumentPickerViewController(forOpeningContentTypes: types, asCopy: true)
        picker.delegate = self
        present(picker, animated: true)
    }

    func documentPicker(_ controller: UIDocumentPickerViewController, didPickDocumentsAt urls: [URL]) {
        if pickerPurpose == .export { pickerPurpose = .firmware; return }
        guard let url = urls.first else { return }
        let purpose = pickerPurpose
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            guard let self = self else { return }
            let data = (try? Data(contentsOf: url)) ?? Data()
            if purpose == .uiJson {
                do {
                    let bundle = try UiUpdater.parseAndValidate(data)
                    DispatchQueue.main.async {
                        let msg = "版本: v\(bundle.version) (最低壳版本 \(bundle.minShell))\n" +
                            (bundle.logTitle.isEmpty ? "" : "说明: \(bundle.logTitle)\n") +
                            "大小: \(bundle.htmlData.count) 字节\n\n立即应用并刷新界面？"
                        let a = UIAlertController(title: "导入 JSON 界面", message: msg, preferredStyle: .alert)
                        a.addAction(UIAlertAction(title: "取消", style: .cancel))
                        a.addAction(UIAlertAction(title: "立即应用", style: .default) { _ in
                            do {
                                try self.uiUpdater.applyBundle(bundle)
                                self.toast("界面已更新到 v\(bundle.version)")
                                self.loadDashboard()
                            } catch {
                                self.toast("保存失败: \(error.localizedDescription)")
                            }
                        })
                        self.present(a, animated: true)
                    }
                } catch {
                    DispatchQueue.main.async { self.alert(title: "JSON 导入失败", message: error.localizedDescription) }
                }
                return
            }

            DispatchQueue.main.async {
                guard data.count > 1024, data.first == 0xE9 else {
                    self.toast("请选择有效的 OTA 固件 .bin（首字节应为 0xE9，非整包 merged.bin）")
                    return
                }
                let a = UIAlertController(title: "固件升级",
                                          message: "文件大小：\(data.count) 字节\n\n自动优先使用 Wi-Fi 直连刷写，不可达时走蓝牙。请确认固件匹配板载无线芯片（P4+C6 选 C6 固件）。刷写期间保持手机亮屏、靠近板子；完成后板子自动重启。",
                                          preferredStyle: .alert)
                a.addAction(UIAlertAction(title: "取消", style: .cancel))
                a.addAction(UIAlertAction(title: "开始升级", style: .default) { [weak self] _ in
                    guard let self = self else { return }
                    self.startFirmwareUpload(data)
                })
                self.present(a, animated: true)
            }
        }
    }

    // MARK: - WKScriptMessageHandler

    func userContentController(_ userContentController: WKUserContentController, didReceive message: WKScriptMessage) {
        guard let body = message.body as? [String: Any] else { return }
        if message.name == "p4app" {
            handleAppInvoke(body)
            return
        }
        if message.name == "p4net" {
            handleNetMessage(body)
            return
        }
        if body["otaBlocked"] != nil {
            DispatchQueue.main.async {
                self.toast("蓝牙模式下请使用顶部「OTA」按钮刷写固件")
                self.onOtaTapped()
            }
            return
        }
        if let id = body["id"] as? Int, body["state"] != nil {
            if otaRunning {
                let b64 = Data("{\"ok\":false,\"error\":\"ota-running\"}".utf8).base64EncodedString()
                let js = "window.__p4bleResolve && window.__p4bleResolve(\(id),503,'\(b64)','application/json');"
                DispatchQueue.main.async { self.webView.evaluateJavaScript(js, completionHandler: nil) }
                return
            }
            bleIoQueue.async { [weak self] in
                guard let self = self else { return }
                let s = self.otaRunning ? nil : self.bridge.fastState()
                let status = (s == nil) ? (self.otaRunning ? 503 : 504) : 200
                let b64 = Data((s ?? "").utf8).base64EncodedString()
                let js = "window.__p4bleResolve && window.__p4bleResolve(\(id),\(status),'\(b64)','application/json');"
                DispatchQueue.main.async { self.webView.evaluateJavaScript(js, completionHandler: nil) }
            }
            return
        }
        if let id = body["id"] as? Int, let line = body["cmd"] as? String {
            if otaRunning {
                let b64 = Data("{\"ok\":false,\"error\":\"ota-running\"}".utf8).base64EncodedString()
                let js = "window.__p4bleResolve && window.__p4bleResolve(\(id),503,'\(b64)','application/json');"
                DispatchQueue.main.async { self.webView.evaluateJavaScript(js, completionHandler: nil) }
                return
            }
            bleIoQueue.async { [weak self] in
                guard let self = self else { return }
                let ok = !self.otaRunning && self.bridge.fastSet(line)
                let errReason = self.otaRunning ? "ota-running" : (self.bridge.lastSetError.isEmpty ? "cmd-failed" : self.bridge.lastSetError)
                let status = ok ? 200 : ((errReason == "ota-running" || errReason == "ble-not-connected") ? 503 : 400)
                let payload: String
                if ok {
                    payload = "{\"ok\":true,\"reply\":\"ok\"}"
                } else if let d = try? JSONSerialization.data(withJSONObject: ["ok": false, "error": errReason]), let s = String(data: d, encoding: .utf8) {
                    payload = s
                } else {
                    payload = "{\"ok\":false,\"error\":\"cmd-failed\"}"
                }
                let b64 = Data(payload.utf8).base64EncodedString()
                let js = "window.__p4bleResolve && window.__p4bleResolve(\(id),\(status),'\(b64)','application/json');"
                DispatchQueue.main.async { self.webView.evaluateJavaScript(js, completionHandler: nil) }
            }
            return
        }
        guard let id = body["id"] as? Int,
              let method = body["method"] as? String,
              let path = body["path"] as? String else { return }
        if otaRunning {
            let b64 = Data("{\"ok\":false,\"error\":\"ota-running\"}".utf8).base64EncodedString()
            let js = "window.__p4bleResolve && window.__p4bleResolve(\(id),503,'\(b64)','application/json');"
            DispatchQueue.main.async { self.webView.evaluateJavaScript(js, completionHandler: nil) }
            return
        }
        let reqBody = body["body"] as? String
        let isSlowHttp = path.contains("full=1") || path.contains(".csv") || path.contains("/api/system/stats") || path.contains("can-errors") || path.contains("/api/wifi/uplink/scan")
        bleIoQueue.async { [weak self] in
            guard let self = self else { return }
            let r = self.otaRunning ? nil : self.bridge.http(method, path, body: (reqBody?.isEmpty == false) ? reqBody : nil, timeout: isSlowHttp ? 30.0 : 9.0)
            let status = r?.code ?? (self.otaRunning ? 503 : 504)
            let b64 = r.map { $0.body.base64EncodedString() } ?? ""
            let mime = path.contains(".csv") ? "text/csv" : "application/json"
            let js = "window.__p4bleResolve && window.__p4bleResolve(\(id),\(status),'\(b64)','\(mime)');"
            DispatchQueue.main.async {
                self.webView.evaluateJavaScript(js, completionHandler: nil)
            }
        }
    }


    // MARK: - Wi-Fi 数据通道（JS: window.webkit.messageHandlers.p4net.postMessage）

    private func wifiHost() -> String {
        let raw = UserDefaults.standard.string(forKey: "p4wifi.host") ?? "192.168.4.1"
        var v = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if v.hasPrefix("http://") { v.removeFirst(7) }
        else if v.hasPrefix("https://") { v.removeFirst(8) }
        while v.hasSuffix("/") { v.removeLast() }
        return v.isEmpty ? "192.168.4.1" : v
    }

    private func sanitizeHost(_ raw: String) -> String {
        var v = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if v.hasPrefix("http://") { v.removeFirst(7) }
        else if v.hasPrefix("https://") { v.removeFirst(8) }
        while v.hasSuffix("/") { v.removeLast() }
        return v.isEmpty ? "192.168.4.1" : v
    }

    /// 对齐官方 P4WiFiTransport：专用会话，禁蜂窝、waitsForConnectivity=false（否则 Wi-Fi 断开时 iOS 会挂起请求而非快速失败）。
    private lazy var wifiSession: URLSession = {
        let cfg = URLSessionConfiguration.default
        cfg.waitsForConnectivity = false
        cfg.allowsCellularAccess = false
        cfg.timeoutIntervalForRequest = 4.0
        cfg.timeoutIntervalForResource = 16.0
        cfg.requestCachePolicy = .reloadIgnoringLocalCacheData
        cfg.urlCache = nil
        return URLSession(configuration: cfg)
    }()

    private func wifiProbe(_ host: String? = nil) -> Bool {
        let h = sanitizeHost((host?.isEmpty == false) ? host! : wifiHost())
        guard let url = URL(string: "http://\(h)/api/profile/status?probe=1") else { return false }
        var req = URLRequest(url: url)
        req.timeoutInterval = 2.5
        req.httpMethod = "GET"
        req.setValue("P4CAN-Link-App/\(appVersionName())", forHTTPHeaderField: "User-Agent")
        let sem = DispatchSemaphore(value: 0)
        let lock = NSLock()
        var ok = false
        let task = wifiSession.dataTask(with: req) { _, resp, _ in
            lock.lock()
            if let h = resp as? HTTPURLResponse, h.statusCode > 0 { ok = true }
            lock.unlock()
            sem.signal()
        }
        task.resume()
        if sem.wait(timeout: .now() + 3.0) == .timedOut {
            task.cancel()
            return false
        }
        lock.lock(); let res = ok; lock.unlock()
        return res
    }

    /// 抓包导出优先直连 P4-CAN 软 AP 热点（192.168.4.1 / 100.100.1.1），仅本次导出临时选择，不改写长期保存的 p4wifi.host。
    private func captureHost() -> String {
        for h in ["192.168.4.1", "100.100.1.1"] {
            if wifiProbe(h) { return h }
        }
        return wifiHost()
    }

    private func wifiHttp(_ method: String, _ path: String, body: String?, ct: String, host: String? = nil) -> (Int, Data, String) {
        let mime = path.hasSuffix(".csv") ? "text/csv" : (path.hasSuffix(".bin") ? "application/octet-stream" : "application/json")
        guard path.hasPrefix("/"), let url = URL(string: "http://\(host ?? wifiHost())\(path)") else { return (0, Data(), mime) }
        let isExport = path.contains("/api/capture/export.")
        let isSlowPath = path.contains("full=1") || path.contains("/api/wifi/uplink/scan") || path.contains(".csv") || path.contains("/api/system/stats") || path.contains("can-errors")
        let reqTimeout: TimeInterval = isExport ? 180.0 : (isSlowPath ? 30.0 : 4.0)
        var req = URLRequest(url: url)
        req.timeoutInterval = reqTimeout
        req.httpMethod = method
        req.setValue("P4CAN-Link-App/\(appVersionName())", forHTTPHeaderField: "User-Agent")
        if let b = body, !b.isEmpty, method != "GET" {
            req.httpBody = b.data(using: .utf8)
            req.setValue(ct.isEmpty ? "application/json" : ct, forHTTPHeaderField: "Content-Type")
        }
        let sem = DispatchSemaphore(value: 0)
        let lock = NSLock()
        var code = 0
        var data = Data()
        let task = wifiSession.dataTask(with: req) { d, resp, _ in
            lock.lock()
            if let h = resp as? HTTPURLResponse {
                code = h.statusCode
                data = d ?? Data()
            }
            lock.unlock()
            sem.signal()
        }
        task.resume()
        if sem.wait(timeout: .now() + reqTimeout + 1.0) == .timedOut {
            task.cancel()
            return (0, Data(), mime)
        }
        lock.lock(); let res = (code, data, mime); lock.unlock()
        return res
    }

    /// 手机当前 Wi-Fi（en0）的 /24 网段前缀，例如 "192.168.43"。
    private func localWifiPrefix() -> String? {
        var addrs: UnsafeMutablePointer<ifaddrs>?
        guard getifaddrs(&addrs) == 0, let first = addrs else { return nil }
        defer { freeifaddrs(addrs) }
        var ptr = first
        while true {
            let ifa = ptr.pointee
            if let sa = ifa.ifa_addr, sa.pointee.sa_family == UInt8(AF_INET) {
                let name = String(cString: ifa.ifa_name)
                if name == "en0" {
                    var host = [CChar](repeating: 0, count: Int(NI_MAXHOST))
                    if getnameinfo(sa, socklen_t(sa.pointee.sa_len), &host, socklen_t(host.count), nil, 0, NI_NUMERICHOST) == 0 {
                        let ip = String(cString: host)
                        if let idx = ip.lastIndex(of: ".") { return String(ip[..<idx]) }
                    }
                }
            }
            guard let next = ifa.ifa_next else { break }
            ptr = next
        }
        return nil
    }

    /// 并发探测当前网段 1-254，返回第一个响应 P4CAN 接口的 IP（找不到返回空串）。
    private func scanLanForBoard() -> String {
        guard let prefix = localWifiPrefix() else { return "" }
        let lock = NSLock()
        var found: String?
        let group = DispatchGroup()
        let queue = DispatchQueue(label: "p4can.lan.scan", attributes: .concurrent)
        let limiter = DispatchSemaphore(value: 32)
        let config = URLSessionConfiguration.ephemeral
        config.timeoutIntervalForRequest = 0.8
        config.timeoutIntervalForResource = 1.8
        config.waitsForConnectivity = false
        let session = URLSession(configuration: config)
        for i in 1...254 {
            let host = "\(prefix).\(i)"
            group.enter()
            queue.async {
                limiter.wait()
                defer { limiter.signal(); group.leave() }
                lock.lock()
                let done = found != nil
                lock.unlock()
                if done { return }
                guard let url = URL(string: "http://\(host)/api/profile/status?probe=1") else { return }
                var req = URLRequest(url: url)
                req.timeoutInterval = 0.8
                let sem = DispatchSemaphore(value: 0)
                var ok = false
                session.dataTask(with: req) { data, resp, _ in
                    if let h = resp as? HTTPURLResponse, h.statusCode > 0, let d = data {
                        let t = String(data: d, encoding: .utf8) ?? ""
                        if t.contains("profileName") || t.contains("fwVersion") || t.contains("setupMode") { ok = true }
                    }
                    sem.signal()
                }.resume()
                _ = sem.wait(timeout: .now() + 0.9)
                if ok {
                    lock.lock()
                    if found == nil { found = host }
                    lock.unlock()
                }
            }
        }
        _ = group.wait(timeout: .now() + 9.5)
        session.invalidateAndCancel()
        return found ?? ""
    }

    private func handleNetMessage(_ body: [String: Any]) {
        if let cbId = body["probe"] as? Int {
            if otaRunning {
                DispatchQueue.main.async { [weak self] in
                    self?.webView?.evaluateJavaScript("window.__p4netProbeCb && window.__p4netProbeCb(\(cbId),false);", completionHandler: nil)
                }
                return
            }
            let host = body["host"] as? String ?? ""
            DispatchQueue.global(qos: .userInitiated).async { [weak self] in
                let ok = self?.wifiProbe(host) ?? false
                let js = "window.__p4netProbeCb && window.__p4netProbeCb(\(cbId),\(ok ? "true" : "false"));"
                DispatchQueue.main.async { self?.webView?.evaluateJavaScript(js, completionHandler: nil) }
            }
            return
        }
        if let cbId = body["scan"] as? Int {
            DispatchQueue.global(qos: .userInitiated).async { [weak self] in
                let ip = self?.scanLanForBoard() ?? ""
                let js = "window.__p4netScanCb && window.__p4netScanCb(\(cbId),'\(ip)');"
                DispatchQueue.main.async { self?.webView?.evaluateJavaScript(js, completionHandler: nil) }
            }
            return
        }
        if let host = body["setHost"] as? String {
            var v = host.trimmingCharacters(in: .whitespacesAndNewlines)
            if v.hasPrefix("http://") { v.removeFirst(7) }
            else if v.hasPrefix("https://") { v.removeFirst(8) }
            while v.hasSuffix("/") { v.removeLast() }
            if !v.isEmpty { UserDefaults.standard.set(v, forKey: "p4wifi.host") }
            return
        }
        guard let id = body["id"] as? Int,
              let method = body["method"] as? String,
              let path = body["path"] as? String else { return }
        let reqBody = body["body"] as? String
        if otaRunning {
            let b64 = Data("{\"ok\":false,\"error\":\"ota-running\"}".utf8).base64EncodedString()
            DispatchQueue.main.async { [weak self] in
                self?.webView?.evaluateJavaScript("window.__p4netResolve && window.__p4netResolve(\(id),409,'\(b64)','application/json');", completionHandler: nil)
            }
            return
        }
        let ct = body["ct"] as? String ?? ""
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            guard let self = self else { return }
            let (status, data, mime) = self.wifiHttp(method, path, body: (reqBody?.isEmpty == false) ? reqBody : nil, ct: ct)
            let b64 = data.base64EncodedString()
            let js = "window.__p4netResolve && window.__p4netResolve(\(id),\(status),'\(b64)','\(mime)');"
            DispatchQueue.main.async { self.webView?.evaluateJavaScript(js, completionHandler: nil) }
        }
    }

    // MARK: - P4App 原生桥（JS: window.webkit.messageHandlers.p4app.postMessage）

    private func jsStringLiteral(_ text: String) -> String {
        let data = (try? JSONSerialization.data(withJSONObject: [text], options: [])) ?? Data("[\"\"]".utf8)
        var out = String(data: data, encoding: .utf8) ?? "[\"\"]"
        if out.hasPrefix("[") { out.removeFirst() }
        if out.hasSuffix("]") { out.removeLast() }
        return out
    }

    private func resolveApp(cbId: Int, ok: Bool, payload: [String: Any]) {
        let data = (try? JSONSerialization.data(withJSONObject: payload, options: [])) ?? Data("{}".utf8)
        let json = String(data: data, encoding: .utf8) ?? "{}"
        let js = "window.__p4AppResolve&&window.__p4AppResolve(\(cbId),\(ok ? "true" : "false"),\(jsStringLiteral(json)));"
        DispatchQueue.main.async { [weak self] in
            self?.webView.evaluateJavaScript(js, completionHandler: nil)
        }
    }

    private func emitAppEvent(_ ev: [String: Any]) {
        guard JSONSerialization.isValidJSONObject(ev),
              let data = try? JSONSerialization.data(withJSONObject: ev, options: []),
              let json = String(data: data, encoding: .utf8) else { return }
        let js = "window.__p4AppEvent&&window.__p4AppEvent(\(jsStringLiteral(json)));"
        DispatchQueue.main.async { [weak self] in
            self?.webView.evaluateJavaScript(js, completionHandler: nil)
        }
    }

    private func emitBleState() {
        var name = connectedDeviceName
        if name.isEmpty {
            let uuid = UserDefaults.standard.string(forKey: "lastBleUuid") ?? ""
            name = jsDevices.first(where: { ($0["id"] as? String) == uuid }).flatMap { $0["name"] as? String } ?? ""
        }
        emitAppEvent(["type": "ble", "connected": ready, "state": lastStateText, "device": name])
    }

    private func emitDevices() {
        emitAppEvent(["type": "devices", "devices": jsDevices])
    }

    private func emitOta(_ phase: String, _ written: Int, _ total: Int) {
        let pct = total > 0 ? min(100, written * 100 / total) : 0
        emitAppEvent(["type": "ota", "phase": phase, "written": written, "total": total, "percent": pct])
    }

    private func emitOtaDone(_ ok: Bool, _ message: String) {
        emitAppEvent(["type": "otaDone", "ok": ok, "message": message])
    }

    private func emitAppDownload(_ written: Int64, _ total: Int64) {
        let pct = total > 0 ? Int(min(100, written * 100 / total)) : 0
        emitAppEvent(["type": "appDownload", "written": Int(written), "total": Int(total), "percent": pct])
    }

    private func emitAppInstall(_ ok: Bool, _ message: String) {
        emitAppEvent(["type": "appInstall", "ok": ok, "message": message])
    }

    private func appVersionName() -> String {
        (Bundle.main.infoDictionary?["CFBundleShortVersionString"] as? String) ?? "2.1.0"
    }

    private func appVersionCode() -> Int {
        Int((Bundle.main.infoDictionary?["CFBundleVersion"] as? String) ?? "3") ?? 3
    }

    private func githubToken() -> String {
        UserDefaults.standard.string(forKey: "githubToken") ?? ""
    }

    private func parseVersion(_ raw: String) -> [Int] {
        var s = raw.trimmingCharacters(in: .whitespacesAndNewlines)
        if s.hasPrefix("v") || s.hasPrefix("V") { s.removeFirst() }
        let parts = s.split(separator: ".").map { Int($0.prefix(while: { $0.isNumber })) ?? 0 }
        return [parts.count > 0 ? parts[0] : 0, parts.count > 1 ? parts[1] : 0, parts.count > 2 ? parts[2] : 0]
    }

    private func cmpVersion(_ a: [Int], _ b: [Int]) -> Int {
        for i in 0..<3 where a[i] != b[i] { return a[i] < b[i] ? -1 : 1 }
        return 0
    }

    private func sha256Hex(_ data: Data) -> String {
        SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }

    private func httpGetText(_ urlString: String, token: String, accept: String?, completion: @escaping (Result<String, Error>) -> Void) {
        guard let url = URL(string: urlString) else {
            completion(.failure(NSError(domain: "p4", code: -1, userInfo: [NSLocalizedDescriptionKey: "URL 无效"])))
            return
        }
        var req = URLRequest(url: url)
        req.timeoutInterval = 25
        req.setValue("P4CAN-Link-App/\(appVersionName())", forHTTPHeaderField: "User-Agent")
        if let accept = accept { req.setValue(accept, forHTTPHeaderField: "Accept") }
        if !token.isEmpty, let host = url.host, host.lowercased() == "api.github.com" {
            req.setValue("Bearer \(token)", forHTTPHeaderField: "Authorization")
        }
        URLSession.shared.dataTask(with: req) { data, resp, err in
            if let err = err { DispatchQueue.main.async { completion(.failure(err)) }; return }
            let code = (resp as? HTTPURLResponse)?.statusCode ?? 0
            guard code >= 200 && code < 300, let data = data, let text = String(data: data, encoding: .utf8) else {
                DispatchQueue.main.async { completion(.failure(NSError(domain: "p4", code: code, userInfo: [NSLocalizedDescriptionKey: "HTTP \(code)"]))) }
                return
            }
            DispatchQueue.main.async { completion(.success(text)) }
        }.resume()
    }

    private func buildReleaseDict(_ rel: [String: Any], assets: [[String: Any]], shaMap: [String: String]) -> [String: Any] {
        let list: [[String: Any]] = assets.map { a in
            let nm = a["name"] as? String ?? ""
            return [
                "name": nm,
                "size": a["size"] as? Int ?? 0,
                "url": a["url"] as? String ?? "",
                "browserUrl": a["browser_download_url"] as? String ?? "",
                "sha256": shaMap[nm] ?? ""
            ]
        }
        return [
            "ok": true,
            "tag": rel["tag_name"] as? String ?? "",
            "name": rel["name"] as? String ?? "",
            "notes": rel["body"] as? String ?? "",
            "htmlUrl": rel["html_url"] as? String ?? "",
            "prerelease": rel["prerelease"] as? Bool ?? false,
            "assets": list
        ]
    }

    private func fetchFirmwareManifest(completion: @escaping ([String: Any]) -> Void) {
        let url = "https://raw.githubusercontent.com/HalfBilt/P4CAN-Link/main/ota/manifest.json"
        httpGetText(url, token: "", accept: nil) { [weak self] result in
            guard let self = self else { return }
            switch result {
            case .failure:
                self.fetchLatestRelease(completion: completion)
            case .success(let text):
                guard let data = text.data(using: .utf8),
                      let mo = (try? JSONSerialization.jsonObject(with: data)) as? [String: Any],
                      let src = mo["assets"] as? [[String: Any]] else {
                    self.fetchLatestRelease(completion: completion)
                    return
                }
                var list: [[String: Any]] = []
                for a in src {
                    list.append([
                        "name": a["name"] as? String ?? "",
                        "size": a["size"] as? Int ?? 0,
                        "url": a["url"] as? String ?? "",
                        "sha256": a["sha256"] as? String ?? ""
                    ])
                }
                let ver = mo["version"] as? String ?? ""
                completion([
                    "ok": true,
                    "tag": ver,
                    "name": ver,
                    "notes": mo["notes"] as? String ?? "",
                    "htmlUrl": "",
                    "prerelease": false,
                    "assets": list
                ])
            }
        }
    }

    private func fetchLatestRelease(completion: @escaping ([String: Any]) -> Void) {
        let token = githubToken()
        httpGetText("https://api.github.com/repos/HalfBilt/P4CAN-Link/releases?per_page=10", token: token, accept: "application/vnd.github+json") { [weak self] result in
            guard let self = self else { return }
            switch result {
            case .failure(let err):
                completion(["ok": false, "error": err.localizedDescription])
            case .success(let text):
                guard let data = text.data(using: .utf8),
                      let arr = (try? JSONSerialization.jsonObject(with: data)) as? [[String: Any]] else {
                    completion(["ok": false, "error": "Release JSON 解析失败"])
                    return
                }
                guard let rel = arr.first(where: { !($0["draft"] as? Bool ?? false) }) else {
                    completion(["ok": false, "error": "未找到 Release"])
                    return
                }
                let assets = (rel["assets"] as? [[String: Any]]) ?? []
                if let manifest = assets.first(where: { ($0["name"] as? String) == "manifest.json" }),
                   let murl = manifest["url"] as? String {
                    self.httpGetText(murl, token: token, accept: "application/octet-stream") { mres in
                        var shaMap: [String: String] = [:]
                        if case .success(let mt) = mres, let md = mt.data(using: .utf8),
                           let mo = (try? JSONSerialization.jsonObject(with: md)) as? [String: Any] {
                            for (k, v) in mo {
                                if let e = v as? [String: Any], let sha = e["sha256"] as? String { shaMap[k] = sha }
                            }
                        }
                        completion(self.buildReleaseDict(rel, assets: assets, shaMap: shaMap))
                    }
                } else {
                    completion(self.buildReleaseDict(rel, assets: assets, shaMap: [:]))
                }
            }
        }
    }

    private func downloadFile(_ urlString: String, token: String, accept: String?, expectedSize: Int64,
                              onProgress: @escaping (Int64, Int64) -> Void,
                              completion: @escaping (Result<Data, Error>) -> Void) {
        guard let url = URL(string: urlString) else {
            completion(.failure(NSError(domain: "p4", code: -1, userInfo: [NSLocalizedDescriptionKey: "URL 无效"])))
            return
        }
        var req = URLRequest(url: url)
        req.timeoutInterval = 60
        req.setValue("P4CAN-Link-App/\(appVersionName())", forHTTPHeaderField: "User-Agent")
        if let accept = accept { req.setValue(accept, forHTTPHeaderField: "Accept") }
        if !token.isEmpty, let host = url.host, host.lowercased() == "api.github.com" {
            req.setValue("Bearer \(token)", forHTTPHeaderField: "Authorization")
        }
        let dl = P4Downloader(request: req, expectedSize: expectedSize, onProgress: onProgress, completion: completion)
        activeDownloader = dl
        dl.start()
    }

    private func sanitizeFileName(_ raw: String) -> String {
        var n = raw.replacingOccurrences(of: "\\", with: "/")
        if let slash = n.lastIndex(of: "/") { n = String(n[n.index(after: slash)...]) }
        let allowed = CharacterSet(charactersIn: "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789._-")
        n = String(n.unicodeScalars.map { allowed.contains($0) ? Character($0) : "_" })
        if n.isEmpty { n = "p4can-export.txt" }
        if n.count > 120 { n = String(n.suffix(120)) }
        return n
    }

    private func stripCsvHeader(_ body: Data) -> Data {
        guard body.count >= 5, body[0] == 0x73, body[1] == 0x65, body[2] == 0x71, body[3] == 0x2C else { return body }
        let limit = min(body.count, 128)
        if let nl = body[0..<limit].firstIndex(of: 0x0A) {
            return body.subdata(in: body.index(after: nl)..<body.endIndex)
        }
        return body
    }

    private func closeExportFile() {
        try? exportHandle?.close()
        exportHandle = nil
    }

    private func openExportFile(_ name: String) throws -> URL {
        closeExportFile()
        let dir = FileManager.default.urls(for: .documentDirectory, in: .userDomainMask).first!
        let url = dir.appendingPathComponent(name)
        try Data().write(to: url, options: .atomic)
        exportHandle = try FileHandle(forWritingTo: url)
        exportBytes = 0
        exportFileUrl = url
        return url
    }

    private func presentExportPicker(_ url: URL) {
        DispatchQueue.main.async { [weak self] in
            guard let self = self else { return }
            self.pickerPurpose = .export
            let picker = UIDocumentPickerViewController(forExporting: [url], asCopy: true)
            picker.delegate = self
            self.present(picker, animated: true)
        }
    }

    private func handleAppInvoke(_ body: [String: Any]) {
        let method = body["method"] as? String ?? ""
        let cbId = (body["cbId"] as? NSNumber)?.intValue ?? 0
        let argsText = body["args"] as? String ?? "{}"
        var args: [String: Any] = [:]
        if let ad = argsText.data(using: .utf8), let ao = try? JSONSerialization.jsonObject(with: ad), let adict = ao as? [String: Any] { args = adict }
        let defaults = UserDefaults.standard

        switch method {
        case "getState":
            resolveApp(cbId: cbId, ok: true, payload: [
                "ok": true, "available": true, "platform": "ios",
                "connected": ready, "state": lastStateText, "device": connectedDeviceName,
                "appVersion": appVersionName(), "appVersionCode": appVersionCode(),
                "shellVersion": UiUpdater.shellVersion, "uiVersion": uiUpdater.currentVersion(),
                "uiCustom": uiUpdater.hasCustomUi(), "uiLogTitle": uiUpdater.currentLogTitle(),
                "savedDevice": defaults.string(forKey: "lastBleUuid") ?? ""
            ])
        case "scan":
            DispatchQueue.main.async { [weak self] in
                guard let self = self else { return }
                self.userDisconnected = false
                self.deviceStack?.arrangedSubviews.forEach { $0.removeFromSuperview() }
                self.jsScanning = true
                self.jsDevices.removeAll()
                self.emitDevices()
                self.bridge.startScan()
                DispatchQueue.main.asyncAfter(deadline: .now() + 12.0) { [weak self] in
                    guard let self = self, self.jsScanning else { return }
                    self.jsScanning = false
                    self.bridge.stopScan()
                }
            }
            resolveApp(cbId: cbId, ok: true, payload: ["ok": true])
        case "stopScan":
            jsScanning = false
            bridge.stopScan()
            resolveApp(cbId: cbId, ok: true, payload: ["ok": true])
        case "connect":
            let id = args["id"] as? String ?? ""
            DispatchQueue.main.async { [weak self] in
                guard let self = self else { return }
                self.bridge.stopScan()
                self.jsScanning = false
                if let uuid = UUID(uuidString: id) {
                    defaults.set(uuid.uuidString, forKey: "lastBleUuid")
                    if let d = self.jsDevices.first(where: { ($0["id"] as? String) == id }), let nm = d["name"] as? String {
                        defaults.set(nm, forKey: "lastBleName")
                    }
                    self.userDisconnected = false
                    self.bridge.connectByIdentifier(uuid)
                } else if let saved = defaults.string(forKey: "lastBleUuid"), let uuid = UUID(uuidString: saved) {
                    self.userDisconnected = false
                    self.bridge.connectByIdentifier(uuid)
                }
            }
            resolveApp(cbId: cbId, ok: true, payload: ["ok": true])
        case "disconnect":
            DispatchQueue.main.async { [weak self] in
                self?.userDisconnected = true
                self?.jsScanning = false
                self?.bridge.disconnect()
            }
            resolveApp(cbId: cbId, ok: true, payload: ["ok": true])
        case "getUpdateSource":
            resolveApp(cbId: cbId, ok: true, payload: [
                "ok": true,
                "url": defaults.string(forKey: "uiUpdateUrl") ?? uiUpdateDefaultUrl,
                "token": ""
            ])
        case "setUpdateSource":
            resolveApp(cbId: cbId, ok: true, payload: ["ok": true])
        case "checkUiUpdate":
            let ts = String(Int(Date().timeIntervalSince1970 * 1000))
            let bustUrls = uiUpdateSourceList().map { $0 + ($0.contains("?") ? "&" : "?") + "_t=" + ts }
            uiUpdater.fetchRemote(urls: bustUrls, token: defaults.string(forKey: "githubToken") ?? "") { [weak self] result in
                guard let self = self else { return }
                switch result {
                case .failure(let err):
                    self.resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": err.localizedDescription])
                case .success(let bundle):
                    self.pendingUiBundle = bundle
                    let cur = self.uiUpdater.currentVersion()
                    self.resolveApp(cbId: cbId, ok: true, payload: [
                        "ok": true, "available": bundle.version > cur, "version": bundle.version,
                        "current": cur, "minShell": bundle.minShell, "logTitle": bundle.logTitle
                    ])
                }
            }
        case "applyUiUpdate":
            guard let b = pendingUiBundle else {
                resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": "no-pending-update"])
                return
            }
            do {
                try uiUpdater.applyBundle(b)
                pendingUiBundle = nil
                resolveApp(cbId: cbId, ok: true, payload: ["ok": true, "version": b.version])
                DispatchQueue.main.asyncAfter(deadline: .now() + 0.35) { [weak self] in self?.loadDashboard() }
            } catch {
                resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": "保存界面失败: \(error.localizedDescription)"])
            }
        case "importUiJson":
            DispatchQueue.main.async { [weak self] in self?.openDocumentPicker(purpose: .uiJson) }
            resolveApp(cbId: cbId, ok: true, payload: ["ok": true, "picking": true])
        case "resetUi":
            uiUpdater.reset()
            resolveApp(cbId: cbId, ok: true, payload: ["ok": true])
            DispatchQueue.main.asyncAfter(deadline: .now() + 0.25) { [weak self] in self?.loadDashboard() }
        case "checkFirmwareUpdate":
            fetchFirmwareManifest { [weak self] rel in
                self?.resolveApp(cbId: cbId, ok: true, payload: rel)
            }
        case "checkAppUpdate":
            fetchAppUpdateManifestOrRelease(cbId: cbId)
        case "downloadAndOta":
            let url = args["url"] as? String ?? ""
            let rawName = args["name"] as? String ?? "firmware.bin"
            let safeName = sanitizeFileName(rawName.lowercased().hasSuffix(".bin") ? rawName : "\(rawName).bin")
            let sha = args["sha256"] as? String ?? ""
            let expected = Int64(args["size"] as? Int ?? 0)
            guard !otaRunning else {
                resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": "ota-running"])
                return
            }
            otaRunning = true
            let cacheDir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first!
                .appendingPathComponent("fw_cache", isDirectory: true)
            try? FileManager.default.createDirectory(at: cacheDir, withIntermediateDirectories: true)
            let cacheUrl = cacheDir.appendingPathComponent(safeName)
            if let cached = try? Data(contentsOf: cacheUrl),
               cached.count >= 4096, cached.first == 0xE9,
               (expected <= 0 || Int64(cached.count) == expected),
               (sha.isEmpty || sha.lowercased() == sha256Hex(cached)) {
                emitOta("download", cached.count, cached.count)
                resolveApp(cbId: cbId, ok: true, payload: ["ok": true, "size": cached.count, "cached": true, "name": safeName])
                startFirmwareUpload(cached)
                return
            }
            emitOta("download", 0, Int(expected))
            downloadFile(url, token: githubToken(), accept: "application/octet-stream", expectedSize: expected, onProgress: { [weak self] w, t in
                self?.emitOta("download", Int(w), Int(t))
            }, completion: { [weak self] result in
                guard let self = self else { return }
                self.activeDownloader = nil
                switch result {
                case .failure(let err):
                    self.otaRunning = false
                    self.emitOtaDone(false, err.localizedDescription)
                    self.resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": err.localizedDescription])
                case .success(let data):
                    guard data.count >= 4096, data.first == 0xE9 else {
                        self.otaRunning = false
                        let msg = "不是有效的 OTA 固件 .bin（首字节应为 0xE9）"
                        self.emitOtaDone(false, msg)
                        self.resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": msg])
                        return
                    }
                    if !sha.isEmpty && sha.lowercased() != self.sha256Hex(data) {
                        self.otaRunning = false
                        let msg = "SHA-256 校验失败，固件可能损坏或被篡改"
                        self.emitOtaDone(false, msg)
                        self.resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": msg])
                        return
                    }
                    try? data.write(to: cacheUrl, options: .atomic)
                    self.resolveApp(cbId: cbId, ok: true, payload: ["ok": true, "size": data.count, "cached": false, "name": safeName])
                    self.startFirmwareUpload(data)
                }
            })
        case "listCachedFirmware":
            let cacheDir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first!
                .appendingPathComponent("fw_cache", isDirectory: true)
            var items: [[String: Any]] = []
            if let urls = try? FileManager.default.contentsOfDirectory(
                at: cacheDir,
                includingPropertiesForKeys: [.fileSizeKey, .contentModificationDateKey],
                options: [.skipsHiddenFiles]
            ) {
                let sorted = urls.sorted { a, b in
                    let da = (try? a.resourceValues(forKeys: [.contentModificationDateKey]).contentModificationDate) ?? .distantPast
                    let db = (try? b.resourceValues(forKeys: [.contentModificationDateKey]).contentModificationDate) ?? .distantPast
                    return da > db
                }
                for u in sorted where u.pathExtension.lowercased() == "bin" {
                    let vals = try? u.resourceValues(forKeys: [.fileSizeKey, .contentModificationDateKey])
                    let sz = vals?.fileSize ?? 0
                    if sz < 4096 { continue }
                    let mt = Int64(((vals?.contentModificationDate?.timeIntervalSince1970) ?? 0) * 1000.0)
                    items.append(["name": u.lastPathComponent, "size": sz, "mtime": mt])
                }
            }
            resolveApp(cbId: cbId, ok: true, payload: ["ok": true, "items": items])
        case "flashCachedFirmware":
            let safeName = sanitizeFileName(args["name"] as? String ?? "")
            guard !otaRunning else {
                resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": "ota-running"])
                return
            }
            let cacheUrl = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first!
                .appendingPathComponent("fw_cache", isDirectory: true)
                .appendingPathComponent(safeName)
            guard let data = try? Data(contentsOf: cacheUrl), data.count >= 4096, data.first == 0xE9 else {
                resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": "缓存固件不存在或已损坏，请重新下载"])
                return
            }
            otaRunning = true
            resolveApp(cbId: cbId, ok: true, payload: ["ok": true, "size": data.count, "cached": true])
            startFirmwareUpload(data)
        case "deleteCachedFirmware":
            let rawName = args["name"] as? String ?? ""
            let cacheDir = FileManager.default.urls(for: .applicationSupportDirectory, in: .userDomainMask).first!
                .appendingPathComponent("fw_cache", isDirectory: true)
            if rawName.isEmpty {
                if let urls = try? FileManager.default.contentsOfDirectory(at: cacheDir, includingPropertiesForKeys: nil) {
                    for u in urls { try? FileManager.default.removeItem(at: u) }
                }
            } else {
                try? FileManager.default.removeItem(at: cacheDir.appendingPathComponent(sanitizeFileName(rawName)))
            }
            resolveApp(cbId: cbId, ok: true, payload: ["ok": true])
        case "pickFirmwareAndOta":
            otaFromJs = true
            DispatchQueue.main.async { [weak self] in self?.onOtaTapped() }
            resolveApp(cbId: cbId, ok: true, payload: ["ok": true, "picking": true])
        case "saveFile":
            let name = sanitizeFileName(args["name"] as? String ?? "p4can-export.txt")
            let b64 = args["base64"] as? String ?? ""
            guard let data = Data(base64Encoded: b64, options: .ignoreUnknownCharacters), !data.isEmpty else {
                resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": "empty-file"])
                return
            }
            do {
                let fileUrl = try openExportFile(name)
                try exportHandle?.write(contentsOf: data)
                closeExportFile()
                resolveApp(cbId: cbId, ok: true, payload: ["ok": true, "path": name, "bytes": data.count])
                presentExportPicker(fileUrl)
            } catch {
                closeExportFile()
                resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": "save-failed: \(error.localizedDescription)"])
            }
        case "saveBegin":
            let name = sanitizeFileName(args["name"] as? String ?? "p4can-export.txt")
            do {
                _ = try openExportFile(name)
                resolveApp(cbId: cbId, ok: true, payload: ["ok": true, "path": name])
            } catch {
                closeExportFile()
                resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": "save-begin-failed: \(error.localizedDescription)"])
            }
        case "saveAppend":
            let b64 = args["base64"] as? String ?? ""
            guard let data = Data(base64Encoded: b64, options: .ignoreUnknownCharacters), !data.isEmpty else {
                resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": "empty-chunk"])
                return
            }
            guard let handle = exportHandle, exportFileUrl != nil else {
                resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": "no-open-file"])
                return
            }
            do {
                try handle.write(contentsOf: data)
                exportBytes += Int64(data.count)
                resolveApp(cbId: cbId, ok: true, payload: ["ok": true, "bytes": exportBytes])
            } catch {
                closeExportFile()
                resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": "save-append-failed: \(error.localizedDescription)"])
            }
        case "saveEnd":
            guard let handle = exportHandle, let fileUrl = exportFileUrl else {
                resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": "no-open-file"])
                return
            }
            let name = fileUrl.lastPathComponent
            let bytes = exportBytes
            closeExportFile()
            exportFileUrl = nil
            resolveApp(cbId: cbId, ok: true, payload: ["ok": true, "path": name, "bytes": bytes])
            presentExportPicker(fileUrl)
        case "saveCancel":
            closeExportFile()
            exportFileUrl = nil
            resolveApp(cbId: cbId, ok: true, payload: ["ok": true])
        case "downloadAndSave":
            let path = args["path"] as? String ?? ""
            let name = sanitizeFileName(args["name"] as? String ?? "p4can-export.csv")
            guard path.hasPrefix("/api/") else {
                resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": "invalid-path"])
                return
            }
            DispatchQueue.global(qos: .userInitiated).async { [weak self] in
                guard let self = self else { return }
                self.closeExportFile()
                do {
                    let url = try self.openExportFile(name)
                    var bytes = 0
                    var transport = ""
                    var lastErr = ""
                    var ok = false
                    let isCapCsv = path.contains("/api/capture/export.csv")
                    let capHost = isCapCsv ? self.captureHost() : self.wifiHost()
                    let csvHdr = Data("seq,ms,bus,id_hex,id_dec,dlc,d0,d1,d2,d3,d4,d5,d6,d7\r\n".utf8)
                    if isCapCsv {
                        try self.exportHandle?.write(contentsOf: csvHdr)
                        bytes += csvHdr.count
                    }
                    let (pc, pdata, _) = self.wifiHttp("GET", "/api/capture/status", body: nil, ct: "", host: capHost)
                    let wifiOk = pc == 200
                    if !wifiOk { lastErr = "HTTP \(pc)" }
                    if wifiOk {
                        if isCapCsv {
                            // Wi-Fi 优先直连 P4-CAN 热点并走单次流式零膨胀二进制 /api/capture/export.bin（体积减 70%），本地直转标准 CSV；
                            // 旧固件无此接口（404）时自动回退单次流式 /api/capture/export.csv?pause=1。
                            let (bcode, bdata, _) = self.wifiHttp("GET", "/api/capture/export.bin?pause=1", body: nil, ct: "", host: capHost)
                            if bcode == 200 && bdata.count >= 16 && bdata[0] == 0x50 && bdata[1] == 0x34 && bdata[2] == 0x43 && bdata[3] == 0x42 {
                                let firstSeq = bdata.withUnsafeBytes { $0.load(fromByteOffset: 8, as: UInt32.self).littleEndian }
                                let rowCount = bdata.withUnsafeBytes { $0.load(fromByteOffset: 12, as: UInt32.self).littleEndian }
                                let avail = min(Int(rowCount), (bdata.count - 16) / 16)
                                let hexChars: [UInt8] = Array("0123456789ABCDEF".utf8)
                                var out = Data(); out.reserveCapacity(32768)
                                bdata.withUnsafeBytes { raw in
                                    let base = raw.baseAddress!
                                    for i in 0..<avail {
                                        let o = 16 + i * 16
                                        let ms = raw.load(fromByteOffset: o, as: UInt32.self).littleEndian
                                        let cid = raw.load(fromByteOffset: o + 4, as: UInt16.self).littleEndian
                                        let bus = raw.load(fromByteOffset: o + 6, as: UInt8.self)
                                        let dlc = min(raw.load(fromByteOffset: o + 7, as: UInt8.self), 8)
                                        let busCh = bus == 0 ? "A" : (bus == 1 ? "B" : (bus == 2 ? "C" : "?"))
                                        var line = "\(firstSeq &+ UInt32(i)),\(ms),\(busCh),0x" + String(format: "%04X,%u,%u", cid, cid, dlc)
                                        for k in 0..<8 {
                                            line.append(",")
                                            if k < Int(dlc) {
                                                let v = base.load(fromByteOffset: o + 8 + k, as: UInt8.self)
                                                line.append(Character(UnicodeScalar(hexChars[Int(v >> 4)])))
                                                line.append(Character(UnicodeScalar(hexChars[Int(v & 0x0F)])))
                                            }
                                        }
                                        line.append("\r\n")
                                        out.append(contentsOf: line.utf8)
                                        if out.count >= 32768 {
                                            try? self.exportHandle?.write(contentsOf: out)
                                            bytes += out.count
                                            out.removeAll(keepingCapacity: true)
                                        }
                                    }
                                }
                                if !out.isEmpty {
                                    try self.exportHandle?.write(contentsOf: out)
                                    bytes += out.count
                                }
                                if avail > 0 && bytes > csvHdr.count {
                                    ok = true
                                    transport = "wifi-bin"
                                } else {
                                    lastErr = rowCount == 0 ? "no-capture-data" : "wifi-bin-empty"
                                }
                            } else {
                                let (code, data, _) = self.wifiHttp("GET", "/api/capture/export.csv?pause=1", body: nil, ct: "", host: capHost)
                                if code == 200 && data.count <= 64 * 1024 * 1024 {
                                    let body = self.stripCsvHeader(data)
                                    if !body.isEmpty {
                                        try self.exportHandle?.write(contentsOf: body)
                                        bytes += body.count
                                        ok = true
                                        transport = "wifi"
                                    } else {
                                        lastErr = "no-capture-data"
                                    }
                                } else { lastErr = "HTTP \(code)" }
                            }
                        } else {
                            let (code, data, _) = self.wifiHttp("GET", path, body: nil, ct: "")
                            if code == 200 && data.count <= 64 * 1024 * 1024 {
                                if !data.isEmpty {
                                    try self.exportHandle?.write(contentsOf: data)
                                    bytes += data.count
                                }
                                ok = bytes > 0
                                transport = "wifi"
                            } else { lastErr = "HTTP \(code)" }
                        }
                    }
                    if !ok {
                        let statusData = wifiOk ? pdata : self.bridge.http("GET", "/api/capture/status", body: nil, timeout: 6.0)?.body
                        var rows = 0
                        if let sd = statusData, let sj = try? JSONSerialization.jsonObject(with: sd) as? [String: Any] {
                            rows = min(Int(sj["total"] as? Int ?? 0), Int(sj["cap"] as? Int ?? 0))
                        }
                        if isCapCsv {
                            let LIM = 120
                            let deadline = Date().addingTimeInterval(90)
                            var fails = 0
                            var off = 0
                            while off < rows && Date() < deadline {
                                guard let r = self.bridge.http("GET", "/api/capture/export.csv?offset=\(off)&limit=\(LIM)", body: nil, timeout: 8.0), r.code == 200 else {
                                    fails += 1
                                    if fails >= 3 { lastErr = "ble-export-failed"; break }
                                    continue
                                }
                                fails = 0
                                let body = self.stripCsvHeader(r.body)
                                if !body.isEmpty {
                                    try self.exportHandle?.write(contentsOf: body)
                                    bytes += body.count
                                }
                                off += LIM
                                transport = "ble"
                            }
                            ok = fails < 3 && bytes > csvHdr.count
                            if !ok && lastErr.isEmpty { lastErr = rows == 0 ? "no-capture-data" : "ble-export-empty" }
                        } else if let r = self.bridge.http("GET", path, body: nil, timeout: 20.0), r.code == 200 {
                            try self.exportHandle?.write(contentsOf: r.body)
                            bytes = r.body.count
                            ok = bytes > 0
                            transport = "ble"
                        } else { lastErr = "ble-export-failed" }
                    }
                    self.closeExportFile()
                    if !ok || bytes == 0 || (isCapCsv && bytes <= csvHdr.count) {
                        try? FileManager.default.removeItem(at: url)
                        self.exportFileUrl = nil
                        resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": lastErr.isEmpty ? "no-capture-data" : lastErr])
                        return
                    }
                    let saved = url.lastPathComponent
                    self.exportFileUrl = nil
                    resolveApp(cbId: cbId, ok: true, payload: ["ok": true, "path": saved, "bytes": bytes, "transport": transport])
                    self.presentExportPicker(url)
                } catch {
                    self.closeExportFile()
                    self.exportFileUrl = nil
                    resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": "download-failed: \(error.localizedDescription)"])
                }
            }
        case "openExternal":
            if let s = args["url"] as? String, let url = URL(string: s) {
                DispatchQueue.main.async { UIApplication.shared.open(url, options: [:], completionHandler: nil) }
            }
            resolveApp(cbId: cbId, ok: true, payload: ["ok": true])
        case "toast":
            resolveApp(cbId: cbId, ok: true, payload: ["ok": true])
        default:
            resolveApp(cbId: cbId, ok: true, payload: ["ok": false, "error": "unknown-method"])
        }
    }

    // MARK: - 外部链接跳转到 Safari（避免跳出本地壳后无法返回）

    func webView(_ webView: WKWebView, decidePolicyFor navigationAction: WKNavigationAction,
                 decisionHandler: @escaping (WKNavigationActionPolicy) -> Void) {
        if let url = navigationAction.request.url,
           (url.scheme == "http" || url.scheme == "https"),
           url.host != "p4ble.local" {
            decisionHandler(.cancel)
            UIApplication.shared.open(url, options: [:], completionHandler: nil)
            return
        }
        decisionHandler(.allow)
    }

    func webView(_ webView: WKWebView, createWebViewWith configuration: WKWebViewConfiguration,
                 for navigationAction: WKNavigationAction, windowFeatures: WKWindowFeatures) -> WKWebView? {
        if let url = navigationAction.request.url,
           (url.scheme == "http" || url.scheme == "https") {
            UIApplication.shared.open(url, options: [:], completionHandler: nil)
        }
        return nil
    }

    // MARK: - 工具

    private func alert(title: String, message: String, handler: ((UIAlertAction) -> Void)? = nil) {
        let a = UIAlertController(title: title, message: message, preferredStyle: .alert)
        a.addAction(UIAlertAction(title: "好", style: .default, handler: handler))
        present(a, animated: true)
    }

    private func toast(_ s: String) {
        let show = {
            self.view.viewWithTag(99401)?.removeFromSuperview()
            let lbl = UILabel()
            lbl.tag = 99401
            lbl.text = "  " + s + "  "
            lbl.font = .systemFont(ofSize: 13.5, weight: .semibold)
            lbl.textColor = .white
            lbl.textAlignment = .center
            lbl.numberOfLines = 2
            lbl.backgroundColor = UIColor.black.withAlphaComponent(0.82)
            lbl.layer.cornerRadius = 18
            lbl.clipsToBounds = true
            lbl.translatesAutoresizingMaskIntoConstraints = false
            lbl.alpha = 0
            self.view.addSubview(lbl)
            NSLayoutConstraint.activate([
                lbl.centerXAnchor.constraint(equalTo: self.view.centerXAnchor),
                lbl.bottomAnchor.constraint(equalTo: self.view.safeAreaLayoutGuide.bottomAnchor, constant: -86),
                lbl.leadingAnchor.constraint(greaterThanOrEqualTo: self.view.leadingAnchor, constant: 24),
                lbl.trailingAnchor.constraint(lessThanOrEqualTo: self.view.trailingAnchor, constant: -24),
                lbl.heightAnchor.constraint(greaterThanOrEqualToConstant: 36)
            ])
            UIView.animate(withDuration: 0.18) { lbl.alpha = 1 }
            DispatchQueue.main.asyncAfter(deadline: .now() + 2.0) {
                UIView.animate(withDuration: 0.22, animations: { lbl.alpha = 0 }) { _ in lbl.removeFromSuperview() }
            }
        }
        if Thread.isMainThread { show() } else { DispatchQueue.main.async(execute: show) }
    }
}

/// 避免 WKUserContentController 强引用 Controller 造成循环引用。
private final class WeakScriptHandler: NSObject, WKScriptMessageHandler {
    weak var target: WKScriptMessageHandler?

    init(target: WKScriptMessageHandler) {
        self.target = target
    }

    func userContentController(_ userContentController: WKUserContentController, didReceive message: WKScriptMessage) {
        target?.userContentController(userContentController, didReceive: message)
    }
}


/// 带进度的文件下载器（在线固件 / APK / IPA 资产）。
final class P4Downloader: NSObject, URLSessionDownloadDelegate {
    private let request: URLRequest
    private let expectedSize: Int64
    private let onProgress: (Int64, Int64) -> Void
    private let completion: (Result<Data, Error>) -> Void
    private var session: URLSession?
    private var finished = false
    private var data: Data?

    init(request: URLRequest, expectedSize: Int64,
         onProgress: @escaping (Int64, Int64) -> Void,
         completion: @escaping (Result<Data, Error>) -> Void) {
        self.request = request
        self.expectedSize = expectedSize
        self.onProgress = onProgress
        self.completion = completion
        super.init()
    }

    func start() {
        let cfg = URLSessionConfiguration.default
        cfg.timeoutIntervalForRequest = 60
        cfg.timeoutIntervalForResource = 600
        let s = URLSession(configuration: cfg, delegate: self, delegateQueue: nil)
        session = s
        s.downloadTask(with: request).resume()
    }

    func urlSession(_ session: URLSession, downloadTask: URLSessionDownloadTask,
                    didWriteData bytesWritten: Int64, totalBytesWritten: Int64,
                    totalBytesExpectedToWrite: Int64) {
        let total = totalBytesExpectedToWrite > 0 ? totalBytesExpectedToWrite : expectedSize
        DispatchQueue.main.async { self.onProgress(totalBytesWritten, total) }
    }

    func urlSession(_ session: URLSession, downloadTask: URLSessionDownloadTask, didFinishDownloadingTo location: URL) {
        let code = (downloadTask.response as? HTTPURLResponse)?.statusCode ?? 0
        if code < 200 || code >= 300 {
            finish(.failure(NSError(domain: "p4", code: code, userInfo: [NSLocalizedDescriptionKey: "HTTP \(code)"])))
            return
        }
        do {
            let d = try Data(contentsOf: location)
            data = d
            let total = max(d.count, Int(expectedSize))
            DispatchQueue.main.async { self.onProgress(Int64(d.count), Int64(total)) }
        } catch {
            finish(.failure(error))
        }
    }

    func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: Error?) {
        if let error = error {
            finish(.failure(error))
            return
        }
        if let d = data {
            finish(.success(d))
        } else {
            finish(.failure(NSError(domain: "p4", code: -2, userInfo: [NSLocalizedDescriptionKey: "下载失败"])))
        }
    }

    private func finish(_ result: Result<Data, Error>) {
        if finished { return }
        finished = true
        session?.finishTasksAndInvalidate()
        DispatchQueue.main.async { self.completion(result) }
    }
}


private final class WifiOtaProgressDelegate: NSObject, URLSessionDataDelegate {
    private let body: Data
    private let onProgress: (Int64, Int64) -> Void
    private let onComplete: (Bool, String) -> Void
    private var responseData = Data()
    private var statusCode = 0
    private var totalSent: Int64 = 0
    private var cancelled = false
    weak var session: URLSession?

    init(body: Data, onProgress: @escaping (Int64, Int64) -> Void, onComplete: @escaping (Bool, String) -> Void) {
        self.body = body
        self.onProgress = onProgress
        self.onComplete = onComplete
    }

    // 关键优化：使用 4KB 限速流式喂入（每块 6ms），防止 iOS 全速突发把 ESP-Hosted C6 SDIO 接收缓冲打爆。
    func urlSession(_ session: URLSession, task: URLSessionTask, needNewBodyStream completionHandler: @escaping (InputStream?) -> Void) {
        var inStream: InputStream?
        var outStream: OutputStream?
        Stream.getBoundStreams(withBufferSize: 16384, inputStream: &inStream, outputStream: &outStream)
        guard let input = inStream, let output = outStream else {
            completionHandler(InputStream(data: body))
            return
        }
        completionHandler(input)
        DispatchQueue.global(qos: .userInitiated).async {
            output.open()
            defer { output.close() }
            let chunkSize = 4096
            var offset = 0
            let total = self.body.count
            self.body.withUnsafeBytes { rawBuf in
                guard let base = rawBuf.bindMemory(to: UInt8.self).baseAddress else { return }
                while offset < total && !self.cancelled {
                    let n = min(chunkSize, total - offset)
                    var written = 0
                    while written < n && !self.cancelled {
                        if !output.hasSpaceAvailable {
                            Thread.sleep(forTimeInterval: 0.002)
                            continue
                        }
                        let w = output.write(base.advanced(by: offset + written), maxLength: n - written)
                        if w <= 0 { self.cancelled = true; break }
                        written += w
                    }
                    offset += written
                    self.totalSent = Int64(offset)
                    Thread.sleep(forTimeInterval: 0.006)
                }
            }
        }
    }

    func urlSession(_ session: URLSession, task: URLSessionTask, didSendBodyData bytesSent: Int64,
                    totalBytesSent: Int64, totalBytesExpectedToSend: Int64) {
        totalSent = max(totalSent, totalBytesSent)
        let expected = totalBytesExpectedToSend > 0 ? totalBytesExpectedToSend : Int64(body.count)
        onProgress(totalSent, expected)
    }

    func urlSession(_ session: URLSession, dataTask: URLSessionDataTask, didReceive response: URLResponse,
                    completionHandler: @escaping (URLSession.ResponseDisposition) -> Void) {
        statusCode = (response as? HTTPURLResponse)?.statusCode ?? 0
        completionHandler(.allow)
    }

    func urlSession(_ session: URLSession, dataTask: URLSessionDataTask, didReceive data: Data) {
        if responseData.count < 8192 { responseData.append(data) }
    }

    func urlSession(_ session: URLSession, task: URLSessionTask, didCompleteWithError error: Error?) {
        cancelled = true
        defer { session.finishTasksAndInvalidate() }
        if let err = error {
            let tag = totalSent == 0 ? "(0B)" : "（传输中断）"
            onComplete(false, "Wi-Fi OTA 连接失败\(tag)：\(err.localizedDescription)")
            return
        }
        if statusCode == 200,
           let obj = (try? JSONSerialization.jsonObject(with: responseData)) as? [String: Any],
           (obj["ok"] as? Bool) == true {
            onComplete(true, "")
        } else {
            let txt = String(data: responseData, encoding: .utf8) ?? "HTTP \(statusCode)"
            onComplete(false, "Wi-Fi OTA 未成功（HTTP \(statusCode)）：\(txt.prefix(120))")
        }
    }
}
