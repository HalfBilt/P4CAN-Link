import Foundation
import CryptoKit

/// JSON 界面热更新管理器（iOS 版，与安卓 UiUpdater 逻辑一致）。
/// 文件格式：{"version": Int, "minShell": Int, "logTitle": String, "html": Base64(String), "sha256": Hex}
/// 也兼容外层 {"payload": Base64(json)} 包裹形式。
final class UiUpdater {
    static let shellVersion = 24
    static let builtinUiVersion = 30320

    struct BundleInfo {
        let version: Int
        let minShell: Int
        let logTitle: String
        let htmlData: Data
        let sha256: String
    }

    private let fm = FileManager.default
    private var htmlURL: URL {
        let dir = fm.urls(for: .applicationSupportDirectory, in: .userDomainMask)[0]
        try? fm.createDirectory(at: dir, withIntermediateDirectories: true)
        return dir.appendingPathComponent("ui-update.html")
    }
    private var metaURL: URL { htmlURL.deletingLastPathComponent().appendingPathComponent("ui-update-meta.json") }

    private var cachedHtml: String?
    private var cachedMeta: [String: Any]?

    func loadHtml() -> String {
        if let cachedHtml = cachedHtml { return cachedHtml }
        if let data = try? Data(contentsOf: htmlURL), let s = String(data: data, encoding: .utf8), !s.isEmpty {
            var metaObj: [String: Any]? = nil
            if let mData = try? Data(contentsOf: metaURL),
               let obj = try? JSONSerialization.jsonObject(with: mData) as? [String: Any] {
                metaObj = obj
            }
            let ver = (metaObj?["version"] as? Int) ?? (metaObj?["version"] as? NSNumber)?.intValue ?? 0
            if ver >= UiUpdater.builtinUiVersion {
                cachedHtml = s
                cachedMeta = metaObj
                return s
            }
            try? fm.removeItem(at: htmlURL)
            try? fm.removeItem(at: metaURL)
        }
        guard let url = Bundle.main.url(forResource: "index", withExtension: "html"),
              let s = try? String(contentsOf: url, encoding: .utf8) else {
            return "<!DOCTYPE html><html><body><h3>缺少内置 index.html 资源</h3></body></html>"
        }
        cachedHtml = s
        cachedMeta = nil
        return s
    }

    func currentMeta() -> [String: Any] {
        _ = loadHtml()
        return cachedMeta ?? ["version": UiUpdater.builtinUiVersion, "logTitle": "内置默认界面"]
    }

    func currentVersion() -> Int {
        let m = currentMeta()
        if let v = m["version"] as? Int { return v }
        if let n = m["version"] as? NSNumber { return n.intValue }
        return 1
    }

    func statusSummary() -> String {
        let m = currentMeta()
        let v = currentVersion()
        let custom = fm.fileExists(atPath: htmlURL.path)
        let log = (m["logTitle"] as? String) ?? ""
        return "当前界面版本: v\(v) (\(custom ? "JSON 更新" : "内置"))\nShell 原生壳版本: \(UiUpdater.shellVersion)" +
            (log.isEmpty ? "" : "\n说明: \(log)")
    }

    func applyBundle(_ b: BundleInfo) throws {
        try b.htmlData.write(to: htmlURL, options: .atomic)
        let meta: [String: Any] = [
            "version": b.version,
            "minShell": b.minShell,
            "logTitle": b.logTitle,
            "sha256": b.sha256,
            "updatedAt": Date().timeIntervalSince1970,
        ]
        if let mData = try? JSONSerialization.data(withJSONObject: meta) {
            try? mData.write(to: metaURL, options: .atomic)
        }
        cachedHtml = String(data: b.htmlData, encoding: .utf8)
        cachedMeta = meta
    }

    func hasCustomUi() -> Bool {
        fm.fileExists(atPath: htmlURL.path)
    }

    func currentLogTitle() -> String {
        (currentMeta()["logTitle"] as? String) ?? ""
    }

    func reset() {
        try? fm.removeItem(at: htmlURL)
        try? fm.removeItem(at: metaURL)
        cachedHtml = nil
        cachedMeta = nil
    }

    enum UpdaterError: LocalizedError {
        case badJson(String)
        case httpStatus(Int, String)
        var errorDescription: String? {
            switch self {
            case .badJson(let m): return m
            case .httpStatus(let code, let hint): return "HTTP \(code) \(hint)"
            }
        }
    }

    static func parseAndValidate(_ jsonData: Data) throws -> BundleInfo {
        guard var obj = try JSONSerialization.jsonObject(with: jsonData) as? [String: Any] else {
            throw UpdaterError.badJson("JSON 顶层不是对象")
        }
        if obj["html"] == nil, let payload = obj["payload"] as? String,
           let inner = Data(base64Encoded: payload, options: [.ignoreUnknownCharacters]),
           let innerObj = try? JSONSerialization.jsonObject(with: inner) as? [String: Any] {
            obj = innerObj
        }
        let version = (obj["version"] as? NSNumber)?.intValue ?? 0
        let minShell = (obj["minShell"] as? NSNumber)?.intValue ?? 1
        let logTitle = (obj["logTitle"] as? String) ?? ""
        let b64 = obj["html"] as? String ?? ""
        let expectedSha = (obj["sha256"] as? String ?? "").trimmingCharacters(in: .whitespacesAndNewlines).lowercased()

        guard version > 0 else { throw UpdaterError.badJson("JSON 中 version 无效") }
        guard minShell <= shellVersion else {
            throw UpdaterError.badJson("该界面需要更高版本 App（minShell=\(minShell)，当前壳=\(shellVersion)）")
        }
        guard !b64.isEmpty, let htmlData = Data(base64Encoded: b64, options: [.ignoreUnknownCharacters]),
              htmlData.count > 2000 else {
            throw UpdaterError.badJson("缺少有效的 html(base64) 内容")
        }
        let actualSha = sha256Hex(htmlData)
        if !expectedSha.isEmpty && expectedSha != actualSha {
            throw UpdaterError.badJson("SHA-256 校验失败，文件可能已损坏或被修改")
        }
        let probe = String(data: htmlData, encoding: .utf8)?.lowercased() ?? ""
        guard probe.contains("<html") || probe.contains("<head") || probe.contains("<!doctype") else {
            throw UpdaterError.badJson("解码后的内容不是有效的 HTML")
        }
        return BundleInfo(version: version, minShell: minShell, logTitle: logTitle, htmlData: htmlData, sha256: actualSha)
    }

    static func sha256Hex(_ data: Data) -> String {
        SHA256.hash(data: data).map { String(format: "%02x", $0) }.joined()
    }

    // MARK: - 远程下载（支持 raw URL 与 GitHub Release URL；私有仓库可带 Token）

    func fetchRemote(urlString: String, token: String, completion: @escaping (Result<BundleInfo, Error>) -> Void) {
        fetchRemote(urls: [urlString], token: token, completion: completion)
    }

    /// 依次尝试多个更新源，任一成功即返回；全部失败时返回最后一个错误。
    func fetchRemote(urls: [String], token: String, completion: @escaping (Result<BundleInfo, Error>) -> Void) {
        let cleanToken = token.trimmingCharacters(in: .whitespacesAndNewlines)
        let candidates = urls.map { $0.trimmingCharacters(in: .whitespacesAndNewlines) }.filter { !$0.isEmpty }
        guard !candidates.isEmpty else {
            completion(.failure(UpdaterError.badJson("没有可用的界面更新源")))
            return
        }
        let worker = DispatchQueue.global(qos: .userInitiated)
        worker.async {
            var lastError: Error = UpdaterError.badJson("没有可用的界面更新源")
            for cleanUrl in candidates {
                let semaphore = DispatchSemaphore(value: 0)
                var got: Data?
                var resp: URLResponse?
                var err: Error?
                self.downloadOnce(cleanUrl, token: cleanToken) { data, response, error in
                    got = data; resp = response; err = error
                    semaphore.signal()
                }
                semaphore.wait()
                if let err = err { lastError = err; continue }
                let code = (resp as? HTTPURLResponse)?.statusCode ?? 0
                guard code == 200, let data = got else {
                    let hint = code == 404 ? "（请检查网络连接，或改用本地 JSON 文件导入）" : ""
                    lastError = UpdaterError.httpStatus(code, hint)
                    continue
                }
                do {
                    let bundle = try UiUpdater.parseAndValidate(data)
                    DispatchQueue.main.async { completion(.success(bundle)) }
                    return
                } catch {
                    lastError = error
                }
            }
            DispatchQueue.main.async { completion(.failure(lastError)) }
        }
    }

    private func downloadOnce(_ cleanUrl: String, token cleanToken: String,
                              completion: @escaping (Data?, URLResponse?, Error?) -> Void) {
        if !cleanToken.isEmpty && cleanUrl.hasPrefix("https://github.com/") {
            resolveReleaseAssetUrl(cleanUrl, token: cleanToken) { [weak self] resolved in
                guard let self = self else { completion(nil, nil, UpdaterError.badJson("已释放")); return }
                if let resolved {
                    self.plainGet(resolved, token: cleanToken, extraAccept: "application/octet-stream", completion: completion)
                } else {
                    self.plainGet(cleanUrl, token: cleanToken, completion: completion)
                }
            }
        } else {
            plainGet(cleanUrl, token: cleanToken, completion: completion)
        }
    }

    private func resolveReleaseAssetUrl(_ urlString: String, token: String, completion: @escaping (String?) -> Void) {
        let parts = URL(string: urlString)?.pathComponents ?? []
        guard parts.count >= 5, parts[3] == "releases" else { completion(nil); return }
        let owner = parts[1], repo = parts[2]
        let assetName = parts.last ?? "p4-ui-update.json"
        let apiStr: String
        if parts.count >= 6 && parts[4] == "latest" {
            apiStr = "https://api.github.com/repos/\(owner)/\(repo)/releases/latest"
        } else if parts.count >= 7 {
            apiStr = "https://api.github.com/repos/\(owner)/\(repo)/releases/tags/\(parts[5])"
        } else {
            completion(nil); return
        }
        guard let apiUrl = URL(string: apiStr) else { completion(nil); return }
        var req = URLRequest(url: apiUrl)
        req.setValue("Bearer \(token)", forHTTPHeaderField: "Authorization")
        req.setValue("application/vnd.github+json", forHTTPHeaderField: "Accept")
        req.setValue("P4CAN-Link-App", forHTTPHeaderField: "User-Agent")
        URLSession.shared.dataTask(with: req) { data, _, _ in
            guard let data,
                  let obj = try? JSONSerialization.jsonObject(with: data) as? [String: Any],
                  let assets = obj["assets"] as? [[String: Any]] else {
                completion(nil); return
            }
            for a in assets where (a["name"] as? String) == assetName {
                completion(a["url"] as? String)
                return
            }
            completion(nil)
        }.resume()
    }

    private func plainGet(_ urlStr: String, token: String, extraAccept: String? = nil,
                          completion: @escaping (Data?, URLResponse?, Error?) -> Void) {
        guard let url = URL(string: urlStr) else {
            completion(nil, nil, UpdaterError.badJson("下载地址 URL 无效"))
            return
        }
        var req = URLRequest(url: url)
        req.timeoutInterval = 20
        req.cachePolicy = .reloadIgnoringLocalCacheData
        req.setValue("P4CAN-Link-App/\(UiUpdater.shellVersion)", forHTTPHeaderField: "User-Agent")
        if let extraAccept = extraAccept { req.setValue(extraAccept, forHTTPHeaderField: "Accept") }
        if !token.isEmpty, let host = url.host,
           host.hasSuffix("github.com") || host.hasSuffix("githubusercontent.com") {
            req.setValue("Bearer \(token)", forHTTPHeaderField: "Authorization")
        }
        URLSession.shared.dataTask(with: req, completionHandler: completion).resume()
    }
}
