import UIKit
import WebKit
import UniformTypeIdentifiers

/// P4CAN-Fusion iOS 原生壳：
/// - 通过自定义 scheme `p4can://` 本地加载内置或 JSON 更新后的仪表盘 HTML（秒开）；
/// - 页面内 /api/* 请求经 PCAN GATT BLE 隧道转发到板子本机 Web API；
/// - 支持远程 / 本地 JSON 界面热更新与蓝牙 OTA 固件升级。
final class BridgeViewController: UIViewController, WKScriptMessageHandler, WKUIDelegate, WKNavigationDelegate, UIDocumentPickerDelegate {

    private let bridge = BleBridge()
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

    enum PickerPurpose { case firmware, uiJson }
    private var pickerPurpose: PickerPurpose = .firmware

    override func viewDidLoad() {
        super.viewDidLoad()
        view.backgroundColor = UIColor(red: 0.90, green: 0.94, blue: 0.99, alpha: 1)
        buildUi()
        wireBridge()
        loadDashboard()
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.0) { [weak self] in
            self?.bridge.startScan()
        }
    }

    // MARK: - UI

    private func buildUi() {
        let bar = UIView()
        bar.backgroundColor = .white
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
            bar.heightAnchor.constraint(equalToConstant: 48),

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
        hint.text = "蓝牙直连板子，无需连接 Wi-Fi。\n选择下方搜索到的 P4CAN-Fusion 设备即可控制与刷写固件。"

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
        bridge.onState = { [weak self] text in self?.statusLabel.text = text }
        bridge.onFound = { [weak self] name, uuid, rssi in
            guard let self = self else { return }
            self.addDevice(name: name, uuid: uuid, rssi: rssi)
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
            self.connectButton.setTitle("已连接", for: .normal)
            self.statusLabel.text = "已连接 · 蓝牙隧道就绪"
            self.showOverlay(false)
            self.loadDashboard()
            _ = info
        }
        bridge.onDisconnected = { [weak self] in
            guard let self = self else { return }
            self.ready = false
            self.connectButton.setTitle("连接", for: .normal)
            self.statusLabel.text = "已断开 · 点击「连接」重新连接"
            if !self.userDisconnected && !self.otaRunning {
                DispatchQueue.main.asyncAfter(deadline: .now() + 3.0) { [weak self] in
                    guard let self = self, !self.ready && !self.userDisconnected else { return }
                    if let s = UserDefaults.standard.string(forKey: "lastBleUuid"), !s.isEmpty, UUID(uuidString: s) != nil {
                        self.bridge.startScan()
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
        }
        bridge.onOtaDone = { [weak self] ok, message in
            guard let self = self else { return }
            self.otaRunning = false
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
            UserDefaults.standard.set(uuid.uuidString, forKey: "lastBleUuid")
            self.userDisconnected = false
            self.bridge.connectByIdentifier(uuid)
            self.statusLabel.text = "正在连接所选设备…"
        }, for: .touchUpInside)
        stack.addArrangedSubview(b)
    }

    @objc private func startScan() {
        deviceStack.arrangedSubviews.forEach { $0.removeFromSuperview() }
        statusLabel.text = "正在扫描蓝牙设备…"
        bridge.startScan()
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

    private func startRemoteUiCheck() {
        let defaults = UserDefaults.standard
        let url = defaults.string(forKey: "uiUpdateUrl") ?? "https://raw.githubusercontent.com/HalfBilt/P4CAN-Fusion/main/p4-ui-update.json"
        let token = defaults.string(forKey: "githubToken") ?? ""
        statusLabel.text = "正在检查界面更新…"
        uiUpdater.fetchRemote(urlString: url, token: token) { [weak self] result in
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
                                  message: "支持 raw.githubusercontent.com 或 GitHub Releases 链接。\n私有仓库也可直接下载 JSON 后用「本地文件导入」免配置。",
                                  preferredStyle: .alert)
        a.addTextField { tf in
            tf.placeholder = "JSON 下载 URL"
            tf.text = defaults.string(forKey: "uiUpdateUrl") ?? "https://raw.githubusercontent.com/HalfBilt/P4CAN-Fusion/main/p4-ui-update.json"
            tf.autocapitalizationType = .none
            tf.keyboardType = .URL
        }
        a.addTextField { tf in
            tf.placeholder = "GitHub Token（私有仓库可选）"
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

    // MARK: - 固件 OTA 与文件选择

    @objc private func onOtaTapped() {
        if !ready {
            toast("请先连接蓝牙再升级固件")
            onConnectTapped()
            return
        }
        if otaRunning {
            toast("升级进行中…")
            return
        }
        openDocumentPicker(purpose: .firmware)
    }

    private func openDocumentPicker(purpose: PickerPurpose) {
        pickerPurpose = purpose
        let types: [UTType] = purpose == .firmware ? [.data, UTType(filenameExtension: "bin") ?? .data] : [.json, .data]
        let picker = UIDocumentPickerViewController(forOpeningContentTypes: types, asCopy: true)
        picker.delegate = self
        present(picker, animated: true)
    }

    func documentPicker(_ controller: UIDocumentPickerViewController, didPickDocumentsAt urls: [URL]) {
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
                let a = UIAlertController(title: "蓝牙刷写固件",
                                          message: "文件大小：\(data.count) 字节\n\n请确认固件匹配板载无线芯片（P4+C6 请选 C6 固件）。\n刷写期间保持手机亮屏、靠近板子；完成后板子自动重启。",
                                          preferredStyle: .alert)
                a.addAction(UIAlertAction(title: "取消", style: .cancel))
                a.addAction(UIAlertAction(title: "开始升级", style: .default) { [weak self] _ in
                    guard let self = self else { return }
                    self.otaRunning = true
                    self.progressView.isHidden = false
                    self.progressView.progress = 0
                    self.statusLabel.text = "OTA 准备中…"
                    self.bridge.otaStart(data)
                })
                self.present(a, animated: true)
            }
        }
    }

    // MARK: - WKScriptMessageHandler

    func userContentController(_ userContentController: WKUserContentController, didReceive message: WKScriptMessage) {
        guard let body = message.body as? [String: Any] else { return }
        if body["otaBlocked"] != nil {
            DispatchQueue.main.async {
                self.toast("蓝牙模式下请使用顶部「OTA」按钮刷写固件")
                self.onOtaTapped()
            }
            return
        }
        guard let id = body["id"] as? Int,
              let method = body["method"] as? String,
              let path = body["path"] as? String else { return }
        let reqBody = body["body"] as? String
        DispatchQueue.global(qos: .userInitiated).async { [weak self] in
            guard let self = self else { return }
            let r = self.bridge.http(method, path, body: (reqBody?.isEmpty == false) ? reqBody : nil, timeout: 22.0)
            let status = r?.code ?? 504
            let b64 = r.map { $0.body.base64EncodedString() } ?? ""
            let mime = path.contains(".csv") ? "text/csv" : "application/json"
            let js = "window.__p4bleResolve && window.__p4bleResolve(\(id),\(status),'\(b64)','\(mime)');"
            DispatchQueue.main.async {
                self.webView.evaluateJavaScript(js, completionHandler: nil)
            }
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
        let a = UIAlertController(title: nil, message: s, preferredStyle: .alert)
        present(a, animated: true)
        DispatchQueue.main.asyncAfter(deadline: .now() + 1.4) { a.dismiss(animated: true) }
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
