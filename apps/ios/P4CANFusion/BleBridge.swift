import Foundation
import CoreBluetooth
import Dispatch

/// BLE 直连桥：对应固件 p4_ble_bridge.h 的 PCAN GATT 服务。
/// 手机自己充当网关，把 HTTP 请求经 CMD/RSP 特征隧道到板子本机 Web API；
/// 固件升级走独立的 OTA 特征（绝对偏移 + CRC32）。
final class BleBridge: NSObject, CBCentralManagerDelegate, CBPeripheralDelegate {

    // 与官方 P4Link / P4BLELink 完全一致的 GATT UUID（4e00 段）
    static let svcUUID = CBUUID(string: "5043414e-0001-4e00-8000-00805f9b34fb")
    static let cmdUUID = CBUUID(string: "5043414e-0002-4e00-8000-00805f9b34fb")
    static let rspUUID = CBUUID(string: "5043414e-0003-4e00-8000-00805f9b34fb")
    static let otaUUID = CBUUID(string: "5043414e-0004-4e00-8000-00805f9b34fb")
    static let infoUUID = CBUUID(string: "5043414e-0005-4e00-8000-00805f9b34fb")

    struct HttpResult {
        let code: Int
        let body: Data
    }

    enum BridgeError: Error {
        case notReady
        case timeout
        case writeFailed
        case tunnelFailed
    }

    // 回调（主线程）
    var onState: ((String) -> Void)?
    var onReady: ((String) -> Void)?
    var onDisconnected: (() -> Void)?
    var onOtaProgress: ((Int, Int) -> Void)?
    var onOtaDone: ((Bool, String) -> Void)?
    var onFound: ((String, UUID, Int) -> Void)?

    private let bleQueue = DispatchQueue(label: "p4can.ble")
    private let apiQueue = DispatchQueue(label: "p4can.api")
    private var central: CBCentralManager!
    private var peripheral: CBPeripheral?
    private var discoveredPeripherals: [UUID: CBPeripheral] = [:]
    private var cmdChar: CBCharacteristic?
    private var rspChar: CBCharacteristic?
    private var otaChar: CBCharacteristic?
    private var infoChar: CBCharacteristic?

    private(set) var ready = false
    private var scanning = false

    // 同步原语
    private let writeLock = NSLock()
    private var writeSem: DispatchSemaphore?
    private var discoverSem: DispatchSemaphore?
    private var notifySem: DispatchSemaphore?
    private var handshakeSem: DispatchSemaphore?

    // 接收状态
    private let rxLock = NSLock()
    private var rxLine = Data()
    private var inBody = false
    private var bodyRemaining = 0
    private var bodyId = 0
    private var bodyCode = 0
    private var bodyBuf = Data()

    private let lineLock = NSLock()
    private var lineWaiters: [(id: Int, cb: (String) -> Void)] = []
    private var nextLineWaiterId = 1
    private var bufferedLines: [String] = []

    private let httpLock = NSLock()
    private let httpSerialLock = NSLock()
    private var httpWaiters: [Int: (HttpResult) -> Void] = [:]

    private let otaLock = NSLock()
    private var otaEvents: [String] = []
    private var otaConfirmed: Int = 0
    private var otaWaiters: [(id: Int, cb: (String) -> Void)] = []
    private var nextOtaWaiterId = 1

    private var nextTxnId = 1
    private var lastWriteError: Error?
    private var cachedUiJson: String?
    private var lastUiOkAt: TimeInterval = 0
    private var uiFailCooldownUntil: TimeInterval = 0

    // MARK: - 生命周期

    override init() {
        super.init()
        central = CBCentralManager(delegate: self, queue: bleQueue, options: [CBCentralManagerOptionShowPowerAlertKey: true])
    }

    private func post(_ block: @escaping () -> Void) {
        DispatchQueue.main.async(execute: block)
    }

    private func state(_ s: String) {
        post { [weak self] in self?.onState?(s) }
    }

    var isBluetoothOn: Bool { central.state == .poweredOn }

    // MARK: - 扫描 / 连接

    func startScan() {
        bleQueue.async { [weak self] in
            guard let self = self, self.central.state == .poweredOn, !self.scanning else { return }
            self.scanning = true
            self.central.scanForPeripherals(withServices: nil, options: [CBCentralManagerScanOptionAllowDuplicatesKey: false])
            DispatchQueue.main.asyncAfter(deadline: .now() + 8) { [weak self] in self?.stopScan() }
        }
    }

    func stopScan() {
        bleQueue.async { [weak self] in
            guard let self = self, self.scanning else { return }
            self.scanning = false
            self.central.stopScan()
        }
    }

    func connect(_ peripheral: CBPeripheral) {
        bleQueue.async { [weak self] in
            guard let self = self else { return }
            if let old = self.peripheral, old.identifier != peripheral.identifier {
                self.central.cancelPeripheralConnection(old)
            }
            self.resetRx()
            self.ready = false
            self.peripheral = peripheral
            peripheral.delegate = self
            self.central.connect(peripheral, options: nil)
            self.state("正在连接 \(peripheral.identifier.uuidString.prefix(8)) …")
        }
    }

    /// 用 identifier 直接重连（优先缓存，否则通过 CoreBluetooth retrievePeripherals 恢复）。
    func connectByIdentifier(_ uuid: UUID, fallbackToScan: Bool = false) {
        bleQueue.async { [weak self] in
            guard let self = self else { return }
            guard self.central.state == .poweredOn else {
                self.state("请先开启手机蓝牙")
                return
            }
            let target: CBPeripheral? = self.discoveredPeripherals[uuid]
                ?? self.central.retrievePeripherals(withIdentifiers: [uuid]).first
            guard let p = target else {
                if fallbackToScan {
                    self.state("未命中缓存，正在扫描设备 …")
                    self.startScan()
                } else {
                    self.state("设备已失效，请重新扫描")
                }
                return
            }
            self.discoveredPeripherals[uuid] = p
            if self.scanning {
                self.scanning = false
                self.central.stopScan()
            }
            if let old = self.peripheral, old.identifier != p.identifier {
                self.central.cancelPeripheralConnection(old)
            }
            self.resetRx()
            self.ready = false
            self.peripheral = p
            p.delegate = self
            self.central.connect(p, options: nil)
            self.state("正在连接 \(uuid.uuidString.prefix(8)) …")
        }
    }

    func disconnect() {
        bleQueue.async { [weak self] in
            guard let self = self else { return }
            if let p = self.peripheral {
                self.central.cancelPeripheralConnection(p)
            }
            self.ready = false
            self.peripheral = nil
            self.cmdChar = nil; self.rspChar = nil; self.otaChar = nil; self.infoChar = nil
        }
    }

    // MARK: - CBCentralManagerDelegate

    func centralManagerDidUpdateState(_ central: CBCentralManager) {
        if central.state != .poweredOn {
            state("蓝牙不可用（状态 \(central.state.rawValue)）")
        }
    }

    func centralManager(_ central: CBCentralManager, didDiscover peripheral: CBPeripheral,
                        advertisementData: [String: Any], rssi RSSI: NSNumber) {
        let name = (advertisementData[CBAdvertisementDataLocalNameKey] as? String) ?? peripheral.name
        let services = (advertisementData[CBAdvertisementDataServiceUUIDsKey] as? [CBUUID]) ?? []
        let match = services.contains(BleBridge.svcUUID) || (name?.contains("P4CAN") ?? false) || (name?.contains("P4-CAN") ?? false)
        if !match { return }
        let shown = (name?.isEmpty == false) ? name! : "P4CAN Link"
        let uuid = peripheral.identifier
        let rssi = RSSI.intValue
        discoveredPeripherals[uuid] = peripheral
        post { [weak self] in self?.onFound?(shown, uuid, rssi) }
    }

    func centralManager(_ central: CBCentralManager, didConnect peripheral: CBPeripheral) {
        state("已连接，发现服务…")
        discoverSem = DispatchSemaphore(value: 0)
        peripheral.discoverServices([BleBridge.svcUUID])
    }

    func centralManager(_ central: CBCentralManager, didFailToConnect peripheral: CBPeripheral, error: Error?) {
        ready = false
        state("连接失败：\(error?.localizedDescription ?? "未知错误")")
        post { [weak self] in self?.onDisconnected?() }
    }

    func centralManager(_ central: CBCentralManager, didDisconnectPeripheral peripheral: CBPeripheral, error: Error?) {
        ready = false
        state("已断开")
        post { [weak self] in self?.onDisconnected?() }
    }

    // MARK: - CBPeripheralDelegate

    func peripheral(_ peripheral: CBPeripheral, didDiscoverServices error: Error?) {
        guard error == nil, let svc = peripheral.services?.first(where: { $0.uuid == BleBridge.svcUUID }) else {
            state("未找到 PCAN 服务（固件是否为 P4CAN Link？）")
            discoverSem?.signal()
            return
        }
        peripheral.discoverCharacteristics([BleBridge.cmdUUID, BleBridge.rspUUID, BleBridge.otaUUID, BleBridge.infoUUID], for: svc)
    }

    func peripheral(_ peripheral: CBPeripheral, didDiscoverCharacteristicsFor service: CBService, error: Error?) {
        guard error == nil, let chars = service.characteristics else {
            discoverSem?.signal()
            return
        }
        for c in chars {
            switch c.uuid {
            case BleBridge.cmdUUID: cmdChar = c
            case BleBridge.rspUUID: rspChar = c
            case BleBridge.otaUUID: otaChar = c
            case BleBridge.infoUUID: infoChar = c
            default: break
            }
        }
        guard let rsp = rspChar, cmdChar != nil else {
            state("PCAN 特征不完整")
            discoverSem?.signal()
            return
        }
        notifySem = DispatchSemaphore(value: 0)
        peripheral.setNotifyValue(true, for: rsp)
        discoverSem?.signal()
        // 握手放到独立队列：不能在 CoreBluetooth 回调队列里阻塞等待
        // didUpdateNotificationStateFor，否则订阅回调永远进不来，白等 2 秒。
        apiQueue.async { [weak self] in
            guard let self = self else { return }
            _ = self.notifySem?.wait(timeout: .now() + 2)
            var who = try? self.waitLine("who", prefix: "ok who", timeout: 4.0)
            if who == nil {
                Thread.sleep(forTimeInterval: 0.3)
                who = try? self.waitLine("who", prefix: "ok who", timeout: 4.0)
            }
            if let w = who, w.hasPrefix("ok who"), w.contains("api=1") {
                self.ready = true
                self.state("已就绪")
                self.post { self.onReady?(w) }
            } else {
                self.ready = false
                if let w = who, w.hasPrefix("ok who") {
                    self.state("固件不支持蓝牙控制通道 (缺少 api=1)")
                } else {
                    self.state("握手失败（若持续失败请在系统蓝牙中忽略 P4-CAN 后重试）")
                }
                if peripheral.state == .connected || peripheral.state == .connecting {
                    self.central.cancelPeripheralConnection(peripheral)
                } else {
                    self.post { [weak self] in self?.onDisconnected?() }
                }
            }
        }
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateNotificationStateFor characteristic: CBCharacteristic, error: Error?) {
        notifySem?.signal()
    }

    func peripheral(_ peripheral: CBPeripheral, didWriteValueFor characteristic: CBCharacteristic, error: Error?) {
        lastWriteError = error
        writeSem?.signal()
    }

    func peripheral(_ peripheral: CBPeripheral, didUpdateValueFor characteristic: CBCharacteristic, error: Error?) {
        guard characteristic.uuid == BleBridge.rspUUID else { return }
        guard let value = characteristic.value, !value.isEmpty else { return }
        feed(value)
    }

    // MARK: - 写特征

    private func maxWriteLength(_ withResponse: Bool) -> Int {
        guard let p = peripheral else { return 20 }
        let len = p.maximumWriteValueLength(for: withResponse ? .withResponse : .withoutResponse)
        return max(20, len)
    }

    private func isPairingError(_ err: Error?) -> Bool {
        guard let ns = err as NSError? else { return false }
        if ns.domain == CBATTErrorDomain {
            return ns.code == CBATTError.Code.insufficientAuthentication.rawValue ||
                   ns.code == CBATTError.Code.insufficientEncryption.rawValue
        }
        if ns.domain == CBErrorDomain {
            return ns.code == CBError.Code.peerRemovedPairingInformation.rawValue
        }
        return false
    }

    private func writeRaw(_ char: CBCharacteristic, _ data: Data) -> Bool {
        guard let p = peripheral else { return false }
        writeLock.lock()
        defer { writeLock.unlock() }
        // 对齐官方 P4Link / P4BLELink：CMD 单包上限 min(191, mtu-3)
        let chunk = min(191, maxWriteLength(true))
        var offset = 0
        while offset < data.count {
            let n = min(chunk, data.count - offset)
            let part = data.subdata(in: offset..<(offset + n))
            var pairAttempts = 0
            while true {
                let sem = DispatchSemaphore(value: 0)
                lastWriteError = nil
                writeSem = sem
                p.writeValue(part, for: char, type: .withResponse)
                if sem.wait(timeout: .now() + 2.0) == .timedOut {
                    resetStreamParser()
                    return false
                }
                if let err = lastWriteError {
                    if isPairingError(err) && pairAttempts < 8 {
                        // 对齐官方 P4BLELink：配对未完成时等 1.2s 让系统配对弹窗完成，再重写同一片
                        pairAttempts += 1
                        Thread.sleep(forTimeInterval: 1.2)
                        continue
                    }
                    return false
                }
                break
            }
            offset += n
        }
        return true
    }

    /// 无应答写入（OTA 数据帧专用）：按 withoutResponse 上限分片，帧间留出 TX 排空时间。
    private func writeRawNoResp(_ char: CBCharacteristic, _ data: Data) -> Bool {
        guard let p = peripheral else { return false }
        writeLock.lock()
        defer { writeLock.unlock() }
        let chunk = maxWriteLength(false)
        var offset = 0
        while offset < data.count {
            let n = min(chunk, data.count - offset)
            let part = data.subdata(in: offset..<(offset + n))
            p.writeValue(part, for: char, type: .withoutResponse)
            offset += n
            if offset < data.count { Thread.sleep(forTimeInterval: 0.004) }
        }
        return true
    }

    private func sendCmd(_ cmd: String) -> Bool {
        guard let c = cmdChar else { return false }
        return writeRaw(c, (cmd + "\n").data(using: .utf8)!)
    }

    // MARK: - 接收解析

    /// 仅复位字节流解析器（绝不动 otaEvents 或正在等待的 httpWaiters）。
    private func resetStreamParser() {
        rxLock.lock()
        rxLine.removeAll(); bodyBuf.removeAll(); inBody = false
        bodyRemaining = 0; bodyId = 0; bodyCode = 0
        rxLock.unlock()
        lineLock.lock()
        bufferedLines.removeAll()
        lineLock.unlock()
    }

    private func resetRx() {
        resetStreamParser()
        cachedUiJson = nil; lastUiOkAt = 0; uiFailCooldownUntil = 0
        lineLock.lock()
        let staleLineWaiters = lineWaiters
        lineWaiters.removeAll()
        lineLock.unlock()
        for w in staleLineWaiters { w.cb("") }
        httpLock.lock(); httpWaiters.removeAll(); httpLock.unlock()
        otaLock.lock()
        otaEvents.removeAll()
        let staleOtaWaiters = otaWaiters
        otaWaiters.removeAll()
        otaLock.unlock()
        for w in staleOtaWaiters { w.cb("") }
    }

    private func feed(_ data: Data) {
        rxLock.lock()
        for byte in data {
            let b = Int(byte)
            if inBody {
                bodyBuf.append(byte)
                bodyRemaining -= 1
                if bodyRemaining <= 0 {
                    inBody = false
                    let id = bodyId, code = bodyCode, body = bodyBuf
                    bodyBuf.removeAll()
                    rxLock.unlock()
                    deliverHttp(id: id, result: HttpResult(code: code, body: body))
                    rxLock.lock()
                }
                continue
            }
            if b == 0x0A {
                let line = String(data: rxLine, encoding: .utf8)?.trimmingCharacters(in: .whitespacesAndNewlines) ?? ""
                rxLine.removeAll()
                if !line.isEmpty {
                    rxLock.unlock()
                    handleLine(line)
                    rxLock.lock()
                }
            } else if b != 0x0D {
                rxLine.append(byte)
            }
        }
        rxLock.unlock()
    }

    private func handleLine(_ line: String) {
        if line.hasPrefix("j ") {
            let t = line.split(separator: " ").map(String.init)
            if t.count >= 4, let id = Int(t[1]), let code = Int(t[2]), let len = Int(t[3]) {
                rxLock.lock()
                bodyId = id; bodyCode = code; bodyRemaining = len; bodyBuf.removeAll(); inBody = true
                if len <= 0 {
                    inBody = false
                    rxLock.unlock()
                    deliverHttp(id: id, result: HttpResult(code: code, body: Data()))
                    return
                }
                rxLock.unlock()
            }
            return
        }
        if line.hasPrefix("p ota ") {
            let t = line.split(separator: " ").map(String.init)
            if t.count >= 4, let w = Int(t[2]), let total = Int(t[3]) {
                otaLock.lock(); otaConfirmed = w; otaLock.unlock()
                post { [weak self] in self?.onOtaProgress?(w, total) }
            }
            return
        }
        if line.hasPrefix("ok ota ") || line.hasPrefix("err ota ") {
            if line.hasPrefix("ok ota state=") {
                for kv in line.split(separator: " ") where kv.hasPrefix("written=") {
                    if let w = Int(kv.dropFirst(8)) { otaLock.lock(); otaConfirmed = w; otaLock.unlock() }
                }
            } else if line.hasPrefix("err ota expect=") {
                if let w = Int(line.dropFirst("err ota expect=".count).trimmingCharacters(in: .whitespaces)) {
                    otaLock.lock(); otaConfirmed = w; otaLock.unlock()
                }
            }
            otaLock.lock()
            if let w = otaWaiters.first {
                otaWaiters.removeFirst()
                otaLock.unlock()
                w.cb(line)
            } else {
                otaEvents.append(line)
                otaLock.unlock()
            }
            return
        }
        if line.hasPrefix("err api ") {
            httpLock.lock()
            let waiters = Array(httpWaiters.values)
            httpWaiters.removeAll()
            httpLock.unlock()
            let errBody = Data("{\"ok\":false,\"error\":\"ble-api-error\"}".utf8)
            for w in waiters { w(HttpResult(code: 503, body: errBody)) }
            return
        }
        lineLock.lock()
        if let w = lineWaiters.first {
            lineWaiters.removeFirst()
            lineLock.unlock()
            w.cb(line)
        } else {
            bufferedLines.append(line)
            lineLock.unlock()
        }
    }

    private func deliverHttp(id: Int, result: HttpResult) {
        httpLock.lock()
        let waiter = httpWaiters.removeValue(forKey: id)
        httpLock.unlock()
        waiter?(result)
    }

    private func pollOtaEvent() -> String? {
        otaLock.lock()
        defer { otaLock.unlock() }
        return otaEvents.isEmpty ? nil : otaEvents.removeFirst()
    }

    private func nextOtaEvent(_ timeout: TimeInterval) -> String? {
        if timeout <= 0 { return pollOtaEvent() }
        let sem = DispatchSemaphore(value: 0)
        let box = OtaWaiterBox()
        otaLock.lock()
        if !otaEvents.isEmpty {
            let e = otaEvents.removeFirst()
            otaLock.unlock()
            return e
        }
        let wid = nextOtaWaiterId
        nextOtaWaiterId += 1
        otaWaiters.append((id: wid, cb: { line in
            box.value = line
            sem.signal()
        }))
        otaLock.unlock()
        if sem.wait(timeout: .now() + timeout) == .timedOut {
            otaLock.lock()
            otaWaiters.removeAll { $0.id == wid }
            otaLock.unlock()
            return nil
        }
        if let v = box.value, !v.isEmpty { return v }
        return nil
    }

    // MARK: - 同步命令

    private func nextLine(timeout: TimeInterval) -> String? {
        let sem = DispatchSemaphore(value: 0)
        let box = LineBox()
        lineLock.lock()
        if !bufferedLines.isEmpty {
            let l = bufferedLines.removeFirst()
            lineLock.unlock()
            return l
        }
        let wid = nextLineWaiterId
        nextLineWaiterId += 1
        lineWaiters.append((id: wid, cb: { line in
            box.value = line
            sem.signal()
        }))
        lineLock.unlock()
        if sem.wait(timeout: .now() + timeout) == .timedOut {
            lineLock.lock()
            lineWaiters.removeAll { $0.id == wid }
            lineLock.unlock()
            return nil
        }
        if let v = box.value, !v.isEmpty { return v }
        return nil
    }

    func exec(_ cmd: String, timeout: TimeInterval) throws -> String? {
        guard sendCmd(cmd) else { throw BridgeError.writeFailed }
        return nextLine(timeout: timeout)
    }

    /// 发送命令并等待以 prefix 开头的响应行（忽略过期/无关行），超时返回 nil。
    func waitLine(_ cmd: String, prefix: String, timeout: TimeInterval) throws -> String? {
        lineLock.lock(); bufferedLines.removeAll(); lineLock.unlock()
        guard sendCmd(cmd) else { throw BridgeError.writeFailed }
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            let left = max(0.05, deadline.timeIntervalSinceNow)
            guard let s = nextLine(timeout: left) else { return nil }
            if s.hasPrefix(prefix) { return s }
        }
        return nil
    }

    /// 拉取一次 `ui` 并写缓存（调用方须已持有 httpSerialLock）。
    private func fetchUiLocked(timeout: TimeInterval) -> String? {
        lineLock.lock(); bufferedLines.removeAll(); lineLock.unlock()
        guard sendCmd("ui") else {
            uiFailCooldownUntil = Date().timeIntervalSince1970 + 3.0
            resetStreamParser()
            return nil
        }
        let deadline = Date().addingTimeInterval(timeout)
        while Date() < deadline {
            let left = max(0.05, deadline.timeIntervalSinceNow)
            guard let s = nextLine(timeout: left) else { break }
            if s.hasPrefix("ui ") {
                let json = String(s.dropFirst(3))
                cachedUiJson = json
                lastUiOkAt = Date().timeIntervalSince1970
                uiFailCooldownUntil = 0
                return json
            }
            if s.hasPrefix("err ") { break }
        }
        uiFailCooldownUntil = Date().timeIntervalSince1970 + 3.0
        resetStreamParser()
        return nil
    }

    /// 官方 P4Link 的 /api/state 缓存模型：新鲜缓存直接回、失败冷却期回旧缓存，避免轮询叠加堵死 set。
    func fastState() -> String? {
        guard ready else { return nil }
        httpSerialLock.lock()
        defer { httpSerialLock.unlock() }
        let now = Date().timeIntervalSince1970
        if let cached = cachedUiJson, (now - lastUiOkAt < 1.5 || now < uiFailCooldownUntil) {
            return cached
        }
        return fetchUiLocked(timeout: 3.5) ?? cachedUiJson
    }

    private(set) var lastSetError: String = ""

    /// 蓝牙快路径：直接发送 `set k=v`；成功后立即刷新状态缓存。
    func fastSet(_ line: String) -> Bool {
        lastSetError = ""
        guard ready else { lastSetError = "ble-not-connected"; return false }
        httpSerialLock.lock()
        defer { httpSerialLock.unlock() }
        lineLock.lock(); bufferedLines.removeAll(); lineLock.unlock()
        guard sendCmd(line) else {
            lastSetError = "ble-write-failed"
            resetStreamParser()
            return false
        }
        let deadline = Date().addingTimeInterval(6.5)
        while Date() < deadline {
            let left = max(0.05, deadline.timeIntervalSinceNow)
            guard let s = nextLine(timeout: left) else { break }
            if s.hasPrefix("ok set") {
                _ = fetchUiLocked(timeout: 3.0)
                return true
            }
            if s.hasPrefix("err set") {
                let why = String(s.dropFirst(8)).trimmingCharacters(in: .whitespaces)
                lastSetError = why.isEmpty ? "set-failed" : why
                return false
            }
        }
        lastSetError = "cmd-timeout"
        resetStreamParser()
        return false
    }

    /// HTTP-over-BLE 隧道。path 必须以 "/" 开头。
    func http(_ method: String, _ path: String, body: String?, timeout: TimeInterval = 9.0) -> HttpResult? {
        httpSerialLock.lock()
        defer { httpSerialLock.unlock() }

        httpLock.lock()
        let id = nextTxnId
        nextTxnId += 1
        httpLock.unlock()

        // 先注册回调再发命令，避免响应先于 waiter 注册到达而被丢弃。
        let sem = DispatchSemaphore(value: 0)
        let box = HttpBox()
        httpLock.lock()
        httpWaiters[id] = { result in
            box.value = result
            sem.signal()
        }
        httpLock.unlock()

        var command = "api \(id) \(method) \(path)"
        // 先剔除 \r\n 再计算 bodyLen，保证实发字节数与声明长度严格一致
        let bodyStr = (body ?? "").replacingOccurrences(of: "\r", with: "").replacingOccurrences(of: "\n", with: "")
        let bodyData = bodyStr.data(using: .utf8) ?? Data()
        if bodyData.count > 8192 {
            httpLock.lock(); httpWaiters.removeValue(forKey: id); httpLock.unlock()
            return nil
        }
        if !bodyData.isEmpty { command += " \(bodyData.count)" }
        guard sendCmd(command) else {
            httpLock.lock(); httpWaiters.removeValue(forKey: id); httpLock.unlock()
            return nil
        }
        if !bodyStr.isEmpty {
            // 固件在收满 bodyLen 字节后会立即执行，不需要再发 apie。
            // 按完整 Unicode 标量切分，保证多字节 UTF-8 不被截断。
            let budget = max(48, min(160, min(191, maxWriteLength(true)) - 24))
            var chunk = ""
            var chunkBytes = 0
            for ch in bodyStr {
                let s = String(ch)
                let n = s.utf8.count
                if chunkBytes + n > budget && !chunk.isEmpty {
                    _ = sendCmd("apib \(id) \(chunk)")
                    chunk = ""
                    chunkBytes = 0
                }
                chunk.append(ch)
                chunkBytes += n
            }
            if !chunk.isEmpty {
                _ = sendCmd("apib \(id) \(chunk)")
            }
        }
        if sem.wait(timeout: .now() + timeout) == .timedOut {
            httpLock.lock()
            httpWaiters.removeValue(forKey: id)
            httpLock.unlock()
            _ = sendCmd("apic \(id)")
            resetStreamParser()
            return nil
        }
        return box.value
    }

    // MARK: - OTA

    private func currentOtaConfirmed() -> Int {
        otaLock.lock(); defer { otaLock.unlock() }
        return otaConfirmed
    }

    private func setOtaConfirmed(_ v: Int) {
        otaLock.lock(); otaConfirmed = v; otaLock.unlock()
    }

    private func queryOtaWritten(_ timeout: TimeInterval) -> Int {
        otaLock.lock(); otaEvents.removeAll { $0.hasPrefix("ok ota state=") }; otaLock.unlock()
        _ = sendCmd("ota status")
        let until = Date().addingTimeInterval(timeout)
        while Date() < until {
            guard let line = nextOtaEvent(0.25) else { continue }
            if line.hasPrefix("ok ota state=") {
                for kv in line.split(separator: " ") where kv.hasPrefix("written=") {
                    if let w = Int(kv.dropFirst(8)) { setOtaConfirmed(w); return w }
                }
            }
        }
        return currentOtaConfirmed()
    }

    func otaStart(_ firmware: Data) {
        apiQueue.async { [weak self] in
            guard let self = self else { return }
            guard self.ready, firmware.count > 1024, let ota = self.otaChar else {
                self.post { self.onOtaDone?(false, "未连接或文件无效") }
                return
            }
            self.httpSerialLock.lock()
            defer { self.httpSerialLock.unlock() }
            self.otaLock.lock(); self.otaEvents.removeAll(); self.otaConfirmed = 0; self.otaLock.unlock()
            // CRC32 (IEEE)
            var crc: UInt32 = 0xFFFFFFFF
            firmware.withUnsafeBytes { (ptr: UnsafeRawBufferPointer) in
                for byte in ptr {
                    crc ^= UInt32(byte)
                    for _ in 0..<8 {
                        crc = (crc >> 1) ^ (0xEDB88320 & (0 &- (crc & 1)))
                    }
                }
            }
            crc ^= 0xFFFFFFFF
            let hex = String(format: "%08x", crc)
            _ = self.sendCmd("ota begin size=\(firmware.count) crc=\(hex)")
            var beginLine: String? = self.nextOtaEvent(20.0)
            while let l = beginLine, l.hasPrefix("ok ota state=") { beginLine = self.nextOtaEvent(20.0) }
            guard let begin = beginLine, begin.hasPrefix("ok ota begin") else {
                let errText: String
                if beginLine == "err ota maintenance" {
                    errText = "CAN 停机未确认，请先重启板子后再重试 OTA"
                } else if beginLine == "err ota args" {
                    errText = "固件大小超出蓝牙 OTA 限制（5MB），请选 OTA .bin 而非 merged 整包"
                } else {
                    errText = beginLine ?? "OTA 开始超时（板子未确认 ota begin）"
                }
                self.post { self.onOtaDone?(false, errText) }
                return
            }
            // 借鉴 P4can-Bluetooth：首包写入后立即查 ota status 确认推进，若底层静默丢大包则自动减半 payloadMax
            var payloadMax = min(480, max(16, self.maxWriteLength(false) - 4))
            for _ in 0..<4 {
                let n = min(payloadMax, firmware.count)
                var firstFrame = Data(count: 4 + n)
                firstFrame.replaceSubrange(4..<(4 + n), with: firmware.subdata(in: 0..<n))
                _ = self.writeRawNoResp(ota, firstFrame)
                Thread.sleep(forTimeInterval: 0.08)
                if self.queryOtaWritten(1.5) > 0 { break }
                if payloadMax <= 20 { break }
                payloadMax = max(20, payloadMax / 2)
            }
            let windowBytes = 8 * 1024
            var failMsg = ""
            var lastProgressPush = Date.distantPast

            var pass = 0
            while pass < 5 {
                pass += 1
                var offset = self.queryOtaWritten(2.5)
                var confirmed = offset
                var lastConfirmChange = Date()
                var aborted = false

                while offset < firmware.count && !aborted {
                    let c = self.currentOtaConfirmed()
                    if c != confirmed { confirmed = c; lastConfirmChange = Date() }
                    if offset - c > windowBytes {
                        Thread.sleep(forTimeInterval: 0.003)
                        if Date().timeIntervalSince(lastConfirmChange) > 30 {
                            let real = self.queryOtaWritten(2.5)
                            if real <= confirmed && (offset - real) > windowBytes {
                                failMsg = "OTA 进度停滞超时（已确认 \(real)/\(firmware.count)）"
                                aborted = true
                                break
                            }
                            offset = real
                            lastConfirmChange = Date()
                        }
                        continue
                    }
                    // 系统发送缓冲未就绪时等待，避免 CoreBluetooth 静默丢包
                    if let p = self.peripheral, !p.canSendWriteWithoutResponse {
                        Thread.sleep(forTimeInterval: 0.002)
                        continue
                    }
                    let n = min(payloadMax, firmware.count - offset)
                    var frame = Data(count: 4 + n)
                    let off = UInt32(offset)
                    frame[0] = UInt8(off & 0xFF)
                    frame[1] = UInt8((off >> 8) & 0xFF)
                    frame[2] = UInt8((off >> 16) & 0xFF)
                    frame[3] = UInt8((off >> 24) & 0xFF)
                    frame.replaceSubrange(4..<(4 + n), with: firmware.subdata(in: offset..<(offset + n)))
                    if !self.writeRawNoResp(ota, frame) {
                        failMsg = "写入失败 @\(offset)"
                        aborted = true
                        break
                    }
                    offset += n

                    while let ev = self.pollOtaEvent() {
                        if ev.hasPrefix("err ota expect=") {
                            if let e = Int(ev.replacingOccurrences(of: "err ota expect=", with: "").trimmingCharacters(in: .whitespaces)) {
                                if e >= 0 && e <= firmware.count { offset = e }
                            }
                        } else if ev.hasPrefix("err ota ") && ev != "err ota busy" {
                            failMsg = ev
                            aborted = true
                            break
                        }
                    }
                    if Date().timeIntervalSince(lastProgressPush) > 0.3 {
                        lastProgressPush = Date()
                        let doneB = min(offset, self.currentOtaConfirmed())
                        self.post { self.onOtaProgress?(doneB, firmware.count) }
                    }
                    Thread.sleep(forTimeInterval: 0.003)
                }
                if aborted { break }

                // 轮询确认固件已写满所有字节
                let confirmDeadline = Date().addingTimeInterval(30)
                var written = self.queryOtaWritten(1.5)
                while written < firmware.count && Date() < confirmDeadline {
                    Thread.sleep(forTimeInterval: 0.3)
                    written = self.queryOtaWritten(1.5)
                }
                if written < firmware.count { continue }

                // 不清空 otaEvents，直接读取 ota done 结果
                _ = self.sendCmd("ota done")
                let doneDeadline = Date().addingTimeInterval(45)
                var doneOk = false
                var canRetry = false
                while Date() < doneDeadline {
                    guard let d = self.nextOtaEvent(1.0) else { continue }
                    if d.hasPrefix("ok ota done") { doneOk = true; break }
                    if d.hasPrefix("err ota short") || d.hasPrefix("err ota expect=") { canRetry = true; break }
                    if d.hasPrefix("err ota ") { failMsg = d; break }
                }
                if doneOk {
                    self.post { self.onOtaDone?(true, "升级完成，设备重启中") }
                    return
                }
                if !canRetry && !failMsg.isEmpty { break }
            }
            _ = self.sendCmd("ota abort")
            let m = failMsg.isEmpty ? "固件数据未写满（可重试或改用 Wi-Fi 升级）" : failMsg
            self.post { self.onOtaDone?(false, m) }
        }
    }

    static func gunzip(_ data: Data) -> Data {
        guard !data.isEmpty else { return data }
        // 使用 Compression 框架的 zlib 解码（gzip 封装：跳过 10 字节头 + 8 字节尾）
        guard data.count > 18, data[0] == 0x1F, data[1] == 0x8B else { return data }
        let payload = data.subdata(in: 10..<(data.count - 8))
        do {
            return try (payload as NSData).decompressed(using: .zlib) as Data
        } catch {
            return data
        }
    }
}

private final class LineBox { var value: String? }
private final class OtaWaiterBox { var value: String? }
private final class HttpBox { var value: BleBridge.HttpResult? }
