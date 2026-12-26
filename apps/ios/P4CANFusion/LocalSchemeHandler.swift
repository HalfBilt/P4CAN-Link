import Foundation
import WebKit

/// 自定义 scheme (p4can://app/...) 本地资源处理器：
/// 页面本体、字体直接从本地返回，/api/* 兜底请求经蓝牙 HTTP 隧道转发。
/// 无需联网即可加载完整仪表盘，实现「只更新 JSON 就更新界面」。
final class LocalSchemeHandler: NSObject, WKURLSchemeHandler {
    private let lock = NSLock()
    private var stoppedTasks = Set<ObjectIdentifier>()
    private let apiQueue = DispatchQueue(label: "p4can.scheme.api")

    var htmlProvider: () -> String = { "" }
    weak var bridge: BleBridge?
    var isOtaRunning: (() -> Bool)?

    private func isStopped(_ task: WKURLSchemeTask) -> Bool {
        lock.lock()
        defer { lock.unlock() }
        return stoppedTasks.contains(ObjectIdentifier(task))
    }

    private func respond(_ task: WKURLSchemeTask, status: Int, mime: String, data: Data, cacheControl: String) {
        DispatchQueue.main.async {
            guard !self.isStopped(task) else { return }
            let url = task.request.url ?? URL(string: "p4can://app/")!
            let resp = HTTPURLResponse(
                url: url,
                statusCode: status,
                httpVersion: "HTTP/1.1",
                headerFields: [
                    "Content-Type": mime,
                    "Content-Length": String(data.count),
                    "Cache-Control": cacheControl,
                    "Access-Control-Allow-Origin": "*",
                ]
            )!
            task.didReceive(resp)
            if !data.isEmpty { task.didReceive(data) }
            task.didFinish()
        }
    }

    private func injectGlue(_ html: String) -> String {
        guard let shimUrl = Bundle.main.url(forResource: "ble-shim", withExtension: "js"),
              let shim = try? String(contentsOf: shimUrl, encoding: .utf8) else { return html }
        let host = UserDefaults.standard.string(forKey: "p4wifi.host") ?? "192.168.4.1"
        let hostLit = (host as NSString).replacingOccurrences(of: "\\", with: "\\\\").replacingOccurrences(of: "\"", with: "\\\"")
        let glue = "<script>window.P4NET={initialHost:\"\(hostLit)\",probe:function(cb,h){window.webkit.messageHandlers.p4net.postMessage({probe:cb,host:h||''});},scan:function(cb){window.webkit.messageHandlers.p4net.postMessage({scan:cb});},http:function(id,m,p,b,c){window.webkit.messageHandlers.p4net.postMessage({id:id,method:m,path:p,body:b||'',ct:c||''});},setHost:function(h){window.webkit.messageHandlers.p4net.postMessage({setHost:h});}};window.P4BLE={request:function(id,m,p,b,c){window.webkit.messageHandlers.p4ble.postMessage({id:id,method:m,path:p,body:b||'',ct:c||''});},state:function(id){window.webkit.messageHandlers.p4ble.postMessage({id:id,state:true});},cmd:function(id,line){window.webkit.messageHandlers.p4ble.postMessage({id:id,cmd:line||''});},otaBlocked:function(){window.webkit.messageHandlers.p4ble.postMessage({otaBlocked:true});}};</script><script>\(shim)</script>"
        if let range = html.range(of: "<head>") {
            var copy = html
            copy.insert(contentsOf: glue, at: range.upperBound)
            return copy
        }
        return glue + html
    }

    // MARK: - WKURLSchemeHandler
    func webView(_ webView: WKWebView, start urlSchemeTask: WKURLSchemeTask) {
        lock.lock()
        stoppedTasks.remove(ObjectIdentifier(urlSchemeTask))
        lock.unlock()

        guard let url = urlSchemeTask.request.url else {
            respond(urlSchemeTask, status: 400, mime: "text/plain", data: Data(), cacheControl: "no-store")
            return
        }
        let path = url.path.isEmpty ? "/" : url.path

        if path == "/" || path == "/index.html" {
            let data = injectGlue(htmlProvider()).data(using: .utf8) ?? Data()
            respond(urlSchemeTask, status: 200, mime: "text/html; charset=utf-8", data: data, cacheControl: "no-store")
            return
        }
        if path.hasPrefix("/fonts/") {
            let name = String(path.dropFirst("/fonts/".count))
            let base = (name as NSString).deletingPathExtension
            let fileUrl = Bundle.main.url(forResource: base, withExtension: "woff2") ?? Bundle.main.url(forResource: base, withExtension: "woff2", subdirectory: "fonts")
            if let fileUrl = fileUrl,
               let data = try? Data(contentsOf: fileUrl) {
                respond(urlSchemeTask, status: 200, mime: "font/woff2", data: data, cacheControl: "public, max-age=86400")
                return
            }
        }
        if path.hasSuffix(".webp") || path.hasSuffix(".png") || path.hasSuffix(".jpg") || path.hasSuffix(".jpeg") || path.hasSuffix(".svg") {
            let trimmed = path.hasPrefix("/") ? String(path.dropFirst()) : path
            if !trimmed.contains("..") {
                let ns = trimmed as NSString
                let base = ns.deletingPathExtension
                let ext = ns.pathExtension
                if let fileUrl = Bundle.main.url(forResource: base, withExtension: ext),
                   let data = try? Data(contentsOf: fileUrl) {
                    let mime = ext == "webp" ? "image/webp" : (ext == "png" ? "image/png" : (ext == "svg" ? "image/svg+xml" : "image/jpeg"))
                    respond(urlSchemeTask, status: 200, mime: mime, data: data, cacheControl: "public, max-age=86400")
                    return
                }
            }
        }
        if path.hasPrefix("/api/"), let bridge = bridge, bridge.ready {
            if isOtaRunning?() == true {
                let errData = "{\"ok\":false,\"error\":\"ota-active\"}".data(using: .utf8) ?? Data()
                respond(urlSchemeTask, status: 503, mime: "application/json", data: errData, cacheControl: "no-store")
                return
            }
            let method = urlSchemeTask.request.httpMethod ?? "GET"
            var pathAndQuery = path
            if let q = url.query, !q.isEmpty { pathAndQuery += "?" + q }
            apiQueue.async { [weak self] in
                guard let self = self else { return }
                if let r = bridge.http(method, pathAndQuery, body: nil, timeout: 25.0) {
                    let mime = path.hasSuffix(".csv") ? "text/csv" : "application/json"
                    self.respond(urlSchemeTask, status: r.code, mime: mime, data: r.body, cacheControl: "no-store")
                } else {
                    let errData = "{\"ok\":false,\"error\":\"ble-timeout\"}".data(using: .utf8) ?? Data()
                    self.respond(urlSchemeTask, status: 504, mime: "application/json", data: errData, cacheControl: "no-store")
                }
            }
            return
        }
        respond(urlSchemeTask, status: 204, mime: "text/plain", data: Data(), cacheControl: "no-store")
    }

    func webView(_ webView: WKWebView, stop urlSchemeTask: WKURLSchemeTask) {
        lock.lock()
        stoppedTasks.insert(ObjectIdentifier(urlSchemeTask))
        lock.unlock()
    }
}
