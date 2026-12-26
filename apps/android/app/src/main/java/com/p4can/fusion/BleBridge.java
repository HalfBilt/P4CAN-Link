package com.p4can.fusion;

import android.annotation.SuppressLint;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothDevice;
import android.bluetooth.BluetoothGatt;
import android.bluetooth.BluetoothGattCallback;
import android.bluetooth.BluetoothGattCharacteristic;
import android.bluetooth.BluetoothGattDescriptor;
import android.bluetooth.BluetoothGattService;
import android.bluetooth.BluetoothManager;
import android.bluetooth.BluetoothProfile;
import android.bluetooth.le.BluetoothLeScanner;
import android.bluetooth.le.ScanCallback;
import android.bluetooth.le.ScanResult;
import android.bluetooth.le.ScanSettings;
import android.content.Context;
import android.os.Build;
import android.os.Handler;
import android.os.Looper;
import android.util.Log;

import java.io.ByteArrayOutputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayDeque;
import java.util.ArrayList;
import java.util.List;
import java.util.UUID;
import java.util.concurrent.BlockingQueue;
import java.util.concurrent.CountDownLatch;
import java.util.concurrent.LinkedBlockingQueue;
import java.util.concurrent.TimeUnit;
import java.util.concurrent.locks.ReentrantLock;
import java.util.zip.CRC32;

/**
 * BLE 直连桥：对应固件 p4_ble_bridge.h 的 PCAN GATT 服务。
 * 手机自己充当网关，把 HTTP 请求经 CMD/RSP 特征隧道到板子本机 Web API，
 * 固件升级走独立的 OTA 特征（绝对偏移 + CRC32）。
 */
public class BleBridge {
    private static final String TAG = "P4BleBridge";

    // 与官方 P4Link / P4BLELink 完全一致的 GATT UUID（4e00 段）
    public static final UUID SVC = UUID.fromString("5043414e-0001-4e00-8000-00805f9b34fb");
    public static final UUID CMD = UUID.fromString("5043414e-0002-4e00-8000-00805f9b34fb");
    public static final UUID RSP = UUID.fromString("5043414e-0003-4e00-8000-00805f9b34fb");
    public static final UUID OTA = UUID.fromString("5043414e-0004-4e00-8000-00805f9b34fb");
    public static final UUID INFO = UUID.fromString("5043414e-0005-4e00-8000-00805f9b34fb");
    private static final UUID CCCD = UUID.fromString("00002902-0000-1000-8000-00805f9b34fb");

    public interface Listener {
        void onState(String text);
        void onReady(String info);
        void onDisconnected();
        void onOtaProgress(int written, int total);
        void onOtaDone(boolean ok, String message);
    }

    public static class HttpResult {
        public final int code;
        public final byte[] body;

        HttpResult(int code, byte[] body) {
            this.code = code;
            this.body = body;
        }
    }

    private static class HttpTxn {
        final long id;
        final int code;
        final byte[] body;

        HttpTxn(long id, int code, byte[] body) {
            this.id = id;
            this.code = code;
            this.body = body;
        }
    }

    private final Context context;
    private final Handler main = new Handler(Looper.getMainLooper());
    private Listener listener;

    private BluetoothAdapter adapter;
    private BluetoothLeScanner scanner;
    private ScanCallback activeScanCallback;
    private BluetoothGatt gatt;
    private volatile boolean discovered = false;
    private BluetoothGattCharacteristic cmdChar;
    private BluetoothGattCharacteristic rspChar;
    private BluetoothGattCharacteristic otaChar;
    private BluetoothGattCharacteristic infoChar;

    private volatile boolean ready = false;
    private volatile boolean connecting = false;
    private volatile boolean scanning = false;
    private volatile int mtu = 23;

    private final ReentrantLock writeLock = new ReentrantLock();
    private volatile CountDownLatch writeLatch;
    private volatile long connectStartedMs = 0L;
    private volatile CountDownLatch cccdLatch;
    private volatile CountDownLatch mtuLatch;
    private volatile CountDownLatch servicesLatch;

    private final BlockingQueue<String> lines = new LinkedBlockingQueue<>();
    private final BlockingQueue<HttpTxn> httpQueue = new LinkedBlockingQueue<>();
    private final Object httpTxnLock = new Object();
    private final BlockingQueue<String> otaEvents = new LinkedBlockingQueue<>();
    private final java.util.concurrent.atomic.AtomicInteger otaConfirmed = new java.util.concurrent.atomic.AtomicInteger(0);

    // 接收解析状态
    private final ByteArrayOutputStream rxLine = new ByteArrayOutputStream();
    private final ByteArrayOutputStream bodyBuf = new ByteArrayOutputStream();
    private boolean inBody = false;
    private long bodyRemaining = 0;
    private long bodyId = 0;
    private volatile long awaitingId = -1;
    private int bodyCode = 0;

    private long nextTxnId = 1;
    private volatile int lastWriteStatus = 0;
    private volatile String cachedUiJson = null;
    private volatile long lastUiOkMs = 0L;
    private volatile long uiFailCooldownUntilMs = 0L;

    /** 对齐官方 P4Link：单包上限 min(191, mtu - 3)。 */
    private int maxCmdPacket() {
        return Math.min(191, Math.max(20, mtu - 3));
    }

    public BleBridge(Context context, Listener listener) {
        this.context = context.getApplicationContext();
        this.listener = listener;
        BluetoothManager bm = (BluetoothManager) this.context.getSystemService(Context.BLUETOOTH_SERVICE);
        if (bm != null) adapter = bm.getAdapter();
    }

    public boolean isBluetoothEnabled() {
        return adapter != null && adapter.isEnabled();
    }

    public boolean isReady() {
        return ready;
    }

    public int getMtu() {
        return mtu;
    }

    private void state(String s) {
        if (listener != null) main.post(() -> listener.onState(s));
    }

    // ── 扫描 ────────────────────────────────────────────────────────────────
    public interface ScanListener {
        void onFound(String name, String address, int rssi);
    }

    @SuppressLint("MissingPermission")
    public void startScan(ScanListener l) {
        if (adapter == null || !adapter.isEnabled()) {
            state("蓝牙未开启");
            return;
        }
        if (scanning) return;
        scanner = adapter.getBluetoothLeScanner();
        if (scanner == null) {
            state("无法启动扫描");
            return;
        }
        ScanSettings settings = new ScanSettings.Builder()
                .setScanMode(ScanSettings.SCAN_MODE_LOW_LATENCY)
                .build();
        activeScanCallback = new ScanCallback() {
            @Override
            public void onScanResult(int callbackType, ScanResult result) {
                BluetoothDevice d = result.getDevice();
                if (d == null) return;
                String name = null;
                try {
                    name = d.getName();
                } catch (SecurityException ignored) {
                }
                boolean match = false;
                if (result.getScanRecord() != null) {
                    List<android.os.ParcelUuid> uuids = result.getScanRecord().getServiceUuids();
                    if (uuids != null) {
                        for (android.os.ParcelUuid pu : uuids) {
                            if (SVC.equals(pu.getUuid())) {
                                match = true;
                                break;
                            }
                        }
                    }
                    if (name == null) name = result.getScanRecord().getDeviceName();
                }
                if (name != null && (name.contains("P4CAN") || name.contains("P4-CAN"))) match = true;
                if (!match) return;
                String shown = (name == null || name.isEmpty()) ? "P4CAN Link" : name;
                l.onFound(shown, d.getAddress(), result.getRssi());
            }

            @Override
            public void onScanFailed(int errorCode) {
                scanning = false;
                state("扫描失败: " + errorCode);
            }
        };
        scanning = true;
        scanner.startScan(null, settings, activeScanCallback);
    }

    @SuppressLint("MissingPermission")
    public void stopScan() {
        if (!scanning || scanner == null || activeScanCallback == null) return;
        try {
            scanner.stopScan(activeScanCallback);
        } catch (Exception ignored) {
        }
        scanning = false;
        activeScanCallback = null;
    }

    // ── 连接 ────────────────────────────────────────────────────────────────
    private void closeGattQuietly() {
        if (gatt != null) {
            try { gatt.disconnect(); } catch (Exception ignored) {
            }
            try { gatt.close(); } catch (Exception ignored) {
            }
            gatt = null;
        }
        cmdChar = rspChar = otaChar = infoChar = null;
        discovered = false;
    }

    @SuppressLint("MissingPermission")
    public void connect(BluetoothDevice device) {
        if (ready) return;
        // 上一次连接尝试若超过 12 秒没有任何回调（设备离线/地址过期），允许重新发起，
        // 否则 connecting 永远为 true，后续点击连接都会被直接忽略。
        if (connecting && System.currentTimeMillis() - connectStartedMs < 12000L) return;
        closeGattQuietly();
        connecting = true;
        connectStartedMs = System.currentTimeMillis();
        state("正在连接 " + device.getAddress() + " …");
        resetRx();
        mtu = 23;
        try {
            if (Build.VERSION.SDK_INT >= Build.VERSION_CODES.M) {
                gatt = device.connectGatt(context, false, gattCallback, BluetoothDevice.TRANSPORT_LE);
            } else {
                gatt = device.connectGatt(context, false, gattCallback);
            }
        } catch (Exception e) {
            gatt = null;
            connecting = false;
            state("连接失败: " + e.getMessage());
            if (listener != null) main.post(() -> listener.onDisconnected());
            return;
        }
        if (gatt == null) {
            connecting = false;
            state("连接失败");
            if (listener != null) main.post(() -> listener.onDisconnected());
        }
    }

    @SuppressLint("MissingPermission")
    public void connectByAddress(String address) {
        if (adapter == null || address == null) return;
        try {
            connect(adapter.getRemoteDevice(address));
        } catch (Exception e) {
            state("连接地址无效: " + address);
        }
    }

    @SuppressLint("MissingPermission")
    public void disconnect() {
        ready = false;
        connecting = false;
        closeGattQuietly();
    }

    /** 仅复位流式字节解析器，绝不清 otaEvents（OTA 与隧道超时互不污染）。 */
    private void resetStreamParser() {
        synchronized (rxLine) {
            rxLine.reset();
            bodyBuf.reset();
            inBody = false;
            bodyRemaining = 0;
            bodyId = 0;
            bodyCode = 0;
        }
        awaitingId = -1;
        lines.clear();
        httpQueue.clear();
    }

    private void resetRx() {
        resetStreamParser();
        cachedUiJson = null;
        lastUiOkMs = 0L;
        uiFailCooldownUntilMs = 0L;
        otaEvents.clear();
    }

    private final BluetoothGattCallback gattCallback = new BluetoothGattCallback() {
        @SuppressLint("MissingPermission")
        @Override
        public void onConnectionStateChange(BluetoothGatt g, int status, int newState) {
            if (status != BluetoothGatt.GATT_SUCCESS) {
                connecting = false;
                ready = false;
                closeGattQuietly();
                state("连接错误: " + status);
                if (listener != null) main.post(() -> listener.onDisconnected());
                return;
            }
            if (newState == BluetoothProfile.STATE_CONNECTED) {
                discovered = false;
                state("已连接，协商 MTU…");
                mtuLatch = new CountDownLatch(1);
                boolean asked = g.requestMtu(247);
                if (!asked) {
                    mtuLatch.countDown();
                    discover(g);
                } else {
                    // 官方 P4Link 700ms 兜底，避免部分机型不发 onMtuChanged 导致发现服务无限推迟
                    main.postDelayed(() -> {
                        if (mtuLatch != null && mtuLatch.getCount() > 0) {
                            mtuLatch.countDown();
                            discover(g);
                        }
                    }, 700);
                }
            } else if (newState == BluetoothProfile.STATE_DISCONNECTED) {
                ready = false;
                connecting = false;
                closeGattQuietly();
                state("已断开");
                if (listener != null) main.post(() -> listener.onDisconnected());
            }
        }

        private void discover(BluetoothGatt g) {
            if (discovered) return;
            discovered = true;
            servicesLatch = new CountDownLatch(1);
            try {
                g.discoverServices();
            } catch (Exception ignored) {
            }
        }

        @Override
        public void onMtuChanged(BluetoothGatt g, int newMtu, int status) {
            if (status == BluetoothGatt.GATT_SUCCESS) mtu = newMtu;
            if (mtuLatch != null) mtuLatch.countDown();
            state("MTU " + mtu + "，发现服务…");
            discover(g);
        }

        @Override
        public void onServicesDiscovered(BluetoothGatt g, int status) {
            if (servicesLatch != null) servicesLatch.countDown();
            if (status != BluetoothGatt.GATT_SUCCESS) {
                connecting = false;
                state("服务发现失败: " + status);
                closeGattQuietly();
                if (listener != null) main.post(() -> listener.onDisconnected());
                return;
            }
            BluetoothGattService svc = g.getService(SVC);
            if (svc == null) {
                connecting = false;
                state("未找到 PCAN 服务（固件是否为 P4CAN Link？）");
                closeGattQuietly();
                if (listener != null) main.post(() -> listener.onDisconnected());
                return;
            }
            cmdChar = svc.getCharacteristic(CMD);
            rspChar = svc.getCharacteristic(RSP);
            otaChar = svc.getCharacteristic(OTA);
            infoChar = svc.getCharacteristic(INFO);
            if (cmdChar == null || rspChar == null) {
                connecting = false;
                state("PCAN 特征不完整");
                closeGattQuietly();
                if (listener != null) main.post(() -> listener.onDisconnected());
                return;
            }
            g.setCharacteristicNotification(rspChar, true);
            BluetoothGattDescriptor d = rspChar.getDescriptor(CCCD);
            cccdLatch = new CountDownLatch(1);
            if (d != null) {
                // 对齐官方 P4Link：仅订阅普通 Notify（CCCD 0x0001），不订阅 Indicate。
                if (Build.VERSION.SDK_INT >= 33) {
                    g.writeDescriptor(d, BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE);
                } else {
                    d.setValue(BluetoothGattDescriptor.ENABLE_NOTIFICATION_VALUE);
                    g.writeDescriptor(d);
                }
            } else {
                cccdLatch.countDown();
            }
            // 握手确认固件协议。GATT 回调线程不能阻塞等待，否则 onDescriptorWrite 与
            // 通知回调都进不来，CCCD 永远等满 2 秒、握手容易超时。
            new Thread(() -> {
                try {
                    try { cccdLatch.await(2, TimeUnit.SECONDS); } catch (InterruptedException ignored) {
                    }
                    String who = waitLine("who", "ok who", 4000);
                    if (who == null) {
                        try { Thread.sleep(300); } catch (InterruptedException ignored) {
                        }
                        who = waitLine("who", "ok who", 4000);
                    }
                    if (who != null && who.contains("api=1")) {
                        ready = true;
                        connecting = false;
                        final String msg = who;
                        if (listener != null) main.post(() -> listener.onReady(msg));
                    } else if (who != null) {
                        connecting = false;
                        ready = false;
                        state("固件不支持蓝牙控制通道 (缺少 api=1)");
                        closeGattQuietly();
                        if (listener != null) main.post(() -> listener.onDisconnected());
                    } else {
                        connecting = false;
                        ready = false;
                        state("握手失败（若持续失败请在系统蓝牙中忽略 P4-CAN 后重试）");
                        closeGattQuietly();
                        if (listener != null) main.post(() -> listener.onDisconnected());
                    }
                } catch (Exception e) {
                    connecting = false;
                    state("握手异常: " + e.getMessage());
                }
            }, "p4ble-handshake").start();
        }

        @Override
        public void onCharacteristicWrite(BluetoothGatt g, BluetoothGattCharacteristic c, int status) {
            lastWriteStatus = status;
            CountDownLatch l = writeLatch;
            if (l != null) l.countDown();
        }

        @Override
        public void onDescriptorWrite(BluetoothGatt g, BluetoothGattDescriptor d, int status) {
            CountDownLatch l = cccdLatch;
            if (l != null) l.countDown();
        }

        @Override
        public void onCharacteristicChanged(BluetoothGatt g, BluetoothGattCharacteristic c) {
            // Android 13（API 33）起系统优先走带 value 的新回调；旧回调在部分机型上
            // c.getValue() 为空，会导致握手与所有响应都收不到。
            if (Build.VERSION.SDK_INT >= 33) return;
            if (c == null || !RSP.equals(c.getUuid())) return;
            byte[] v = c.getValue();
            if (v != null && v.length > 0) feed(v);
        }

        @Override
        public void onCharacteristicChanged(BluetoothGatt g, BluetoothGattCharacteristic c, byte[] value) {
            if (c == null || !RSP.equals(c.getUuid())) return;
            if (value != null && value.length > 0) feed(value);
        }
    };

    private String readInfo() {
        if (infoChar == null || gatt == null) return "";
        try {
            gatt.readCharacteristic(infoChar);
            Thread.sleep(150);
            String s = infoChar.getStringValue(0);
            return s == null ? "" : s;
        } catch (Exception e) {
            return "";
        }
    }

    // ── 写特征 ──────────────────────────────────────────────────────────────
    @SuppressLint("MissingPermission")
    private boolean writePartOnce(BluetoothGatt g, BluetoothGattCharacteristic ch, byte[] part, int writeType) {
        lastWriteStatus = 0;
        writeLatch = new CountDownLatch(1);
        boolean sent = false;
        for (int tries = 0; tries < 80 && !sent; tries++) {
            if (Build.VERSION.SDK_INT >= 33) {
                sent = g.writeCharacteristic(ch, part, writeType) == 0;
            } else {
                ch.setWriteType(writeType);
                ch.setValue(part);
                sent = g.writeCharacteristic(ch);
            }
            if (!sent) {
                try { Thread.sleep(15); } catch (InterruptedException e) { return false; }
            }
        }
        return sent;
    }

    @SuppressLint("MissingPermission")
    private boolean writeRaw(BluetoothGattCharacteristic ch, byte[] data, boolean withResponse) {
        if (gatt == null || ch == null) return false;
        writeLock.lock();
        try {
            // CMD 按官方 maxPacket=min(191, mtu-3) 切片；OTA 帧本身已保证 <= mtu-3，不可再切（否则绝对偏移帧被切碎）。
            int max = withResponse ? maxCmdPacket() : Math.max(20, mtu - 3);
            int writeType = withResponse ? BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT : BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE;
            for (int off = 0; off < data.length; off += max) {
                int n = Math.min(max, data.length - off);
                byte[] part = new byte[n];
                System.arraycopy(data, off, part, 0, n);
                int pairAttempts = 0;
                while (true) {
                    if (!writePartOnce(gatt, ch, part, writeType)) return false;
                    if (!withResponse) {
                        try { Thread.sleep(4); } catch (InterruptedException ignored) { }
                        break;
                    }
                    try {
                        boolean acked = writeLatch.await(2500, TimeUnit.MILLISECONDS);
                        if (!acked) {
                            resetStreamParser();
                            return false;
                        }
                    } catch (InterruptedException e) {
                        return false;
                    }
                    // 官方 P4Link：写状态 5(insufficient auth)/15(insufficient encryption) 触发配对并 1.2s 后重写
                    int st = lastWriteStatus;
                    if ((st == 5 || st == 15) && pairAttempts < 8 && gatt != null) {
                        pairAttempts++;
                        try { gatt.getDevice().createBond(); } catch (Exception ignored) { }
                        try { Thread.sleep(1200); } catch (InterruptedException e) { return false; }
                        continue;
                    }
                    if (st != 0) return false;
                    break;
                }
            }
            return true;
        } finally {
            writeLock.unlock();
        }
    }

    private boolean sendCmd(String cmd) {
        return writeRaw(cmdChar, (cmd + "\n").getBytes(StandardCharsets.UTF_8), true);
    }

    /** 发送命令并等待以 prefix 开头的响应行；忽略过期/无关行，超时返回 null。 */
    private String waitLine(String cmd, String prefix, long timeoutMs) {
        if (cmdChar == null || gatt == null) return null;
        synchronized (httpTxnLock) {
            lines.clear();
            if (!writeRaw(cmdChar, (cmd + "\n").getBytes(StandardCharsets.UTF_8), true)) return null;
            long deadline = System.currentTimeMillis() + timeoutMs;
            while (true) {
                long left = deadline - System.currentTimeMillis();
                if (left <= 0) return null;
                try {
                    String line = lines.poll(left, TimeUnit.MILLISECONDS);
                    if (line == null) return null;
                    if (line.startsWith(prefix)) return line;
                } catch (InterruptedException e) {
                    return null;
                }
            }
        }
    }

    // ── 接收解析 ────────────────────────────────────────────────────────────
    private void feed(byte[] data) {
        synchronized (rxLine) {
            for (byte raw : data) {
                int b = raw & 0xFF;
                if (inBody) {
                    if (bodyId == awaitingId) bodyBuf.write(b);
                    bodyRemaining--;
                    if (bodyRemaining <= 0) {
                        inBody = false;
                        if (bodyId == awaitingId) {
                            httpQueue.offer(new HttpTxn(bodyId, bodyCode, bodyBuf.toByteArray()));
                        }
                        bodyBuf.reset();
                    }
                    continue;
                }
                if (b == '\n') {
                    String line = new String(rxLine.toByteArray(), StandardCharsets.UTF_8).trim();
                    rxLine.reset();
                    if (!line.isEmpty()) handleLine(line);
                } else if (b != '\r') {
                    rxLine.write(b);
                }
            }
        }
    }

    private void handleLine(String line) {
        if (line.startsWith("j ")) {
            String[] t = line.split(" ");
            if (t.length >= 4) {
                try {
                    bodyId = Long.parseLong(t[1]);
                    bodyCode = Integer.parseInt(t[2]);
                    bodyRemaining = Long.parseLong(t[3]);
                } catch (NumberFormatException e) {
                    return;
                }
                bodyBuf.reset();
                inBody = true;
                if (bodyRemaining <= 0) {
                    inBody = false;
                    if (bodyId == awaitingId) {
                        httpQueue.offer(new HttpTxn(bodyId, bodyCode, new byte[0]));
                    }
                }
            }
            // "j <id> end" 只是结束标记，无需处理
            return;
        }
        if (line.startsWith("p ota ")) {
            String[] t = line.split(" ");
            if (t.length >= 4) {
                try { otaConfirmed.set(Integer.parseInt(t[2])); } catch (NumberFormatException ignored) { }
            }
            if (t.length >= 4 && listener != null) {
                try {
                    final int written = Integer.parseInt(t[2]);
                    final int total = Integer.parseInt(t[3]);
                    main.post(() -> listener.onOtaProgress(written, total));
                } catch (NumberFormatException ignored) {
                }
            }
            return;
        }
        if (line.startsWith("ok ota ") || line.startsWith("err ota ")) {
            if (line.startsWith("ok ota state=")) {
                for (String kv : line.split(" ")) {
                    if (kv.startsWith("written=")) {
                        try { otaConfirmed.set(Integer.parseInt(kv.substring(8))); } catch (NumberFormatException ignored) { }
                    }
                }
            }
            if (line.startsWith("err ota expect=")) {
                try { otaConfirmed.set(Integer.parseInt(line.substring("err ota expect=".length()).trim())); } catch (NumberFormatException ignored) { }
            }
            otaEvents.offer(line);
            return;
        }
        if (line.startsWith("err api ")) {
            // 隧道层错误立即投递 httpQueue 唤醒 http()，绝不放进 lines 干扰 set/ui 解析。
            long id = awaitingId;
            awaitingId = -1;
            httpQueue.offer(new HttpTxn(id, 503,
                    "{\"ok\":false,\"error\":\"ble-api-error\"}".getBytes(StandardCharsets.UTF_8)));
            return;
        }
        lines.offer(line);
    }

    // ── 同步命令 ────────────────────────────────────────────────────────────
    public String exec(String cmd, long timeoutMs) {
        synchronized (httpTxnLock) {
            lines.clear();
            sendCmd(cmd);
            try {
                return lines.poll(timeoutMs, TimeUnit.MILLISECONDS);
            } catch (InterruptedException e) {
                return null;
            }
        }
    }

    /** 阻塞拉取一次 `ui` 紧凑状态并写入缓存（调用方须已持有 httpTxnLock）。 */
    private String fetchUiLocked(long timeoutMs) {
        lines.clear();
        if (!sendCmd("ui")) {
            uiFailCooldownUntilMs = System.currentTimeMillis() + 3000L;
            resetStreamParser();
            return null;
        }
        try {
            long deadline = System.currentTimeMillis() + timeoutMs;
            while (true) {
                long left = deadline - System.currentTimeMillis();
                if (left <= 0) break;
                String line = lines.poll(left, TimeUnit.MILLISECONDS);
                if (line == null) break;
                if (line.startsWith("ui ")) {
                    String json = line.substring(3);
                    cachedUiJson = json;
                    lastUiOkMs = System.currentTimeMillis();
                    uiFailCooldownUntilMs = 0L;
                    return json;
                }
                if (line.startsWith("err ")) break;
            }
        } catch (InterruptedException e) {
            // fall through
        }
        uiFailCooldownUntilMs = System.currentTimeMillis() + 3000L;
        // 超时/失败必须完整复位流解析器：防止半包 rxLine 或残留 bodyRemaining 污染下一次 set/http
        resetStreamParser();
        return null;
    }

    /**
     * 官方 P4Link 的 /api/state 缓存模型：
     * 页面怎么刷都优先返回本地缓存；链路空闲且缓存过期（>=1.5s）才发一次 `ui`；
     * 刚失败进入 3s 冷却时直接回旧缓存，避免慢包在单线程队列里叠加造成后续开关假超时。
     */
    public String fastState() {
        if (!ready) return null;
        long now = System.currentTimeMillis();
        if (cachedUiJson != null && now - lastUiOkMs < 1500L) return cachedUiJson;
        synchronized (httpTxnLock) {
            if (!ready) return cachedUiJson;
            now = System.currentTimeMillis();
            if (cachedUiJson != null && (now - lastUiOkMs < 1500L || now < uiFailCooldownUntilMs)) {
                return cachedUiJson;
            }
            String fresh = fetchUiLocked(3500L);
            return fresh != null ? fresh : cachedUiJson;
        }
    }

    public volatile String lastSetError = "";

    /** 蓝牙快路径：直接发送 `set k=v`，失败原因写入 lastSetError 供 UI 透传；成功后立即刷新状态缓存。 */
    public boolean fastSet(String line) {
        lastSetError = "";
        if (!ready || line == null) { lastSetError = "ble-not-connected"; return false; }
        synchronized (httpTxnLock) {
            lines.clear();
            if (!sendCmd(line)) {
                lastSetError = "ble-write-failed";
                resetStreamParser();
                return false;
            }
            try {
                long deadline = System.currentTimeMillis() + 6500;
                while (true) {
                    long left = deadline - System.currentTimeMillis();
                    if (left <= 0) {
                        lastSetError = "cmd-timeout";
                        resetStreamParser();
                        return false;
                    }
                    String r = lines.poll(left, TimeUnit.MILLISECONDS);
                    if (r == null) {
                        lastSetError = "cmd-timeout";
                        resetStreamParser();
                        return false;
                    }
                    if (r.startsWith("ok set")) {
                        // 对齐官方 routeCommand：set 成功后立即拉一次状态刷新缓存（失败不影响开关结果）
                        if (ready) fetchUiLocked(3000L);
                        return true;
                    }
                    if (r.startsWith("err set")) {
                        String why = r.length() > 8 ? r.substring(8).trim() : "set-failed";
                        lastSetError = why.isEmpty() ? "set-failed" : why;
                        return false;
                    }
                }
            } catch (InterruptedException e) {
                lastSetError = "cmd-timeout";
                resetStreamParser();
                return false;
            }
        }
    }

    /** 经 HTTP-over-BLE 隧道访问板子本机 Web API。path 需以 '/' 开头。 */
    public HttpResult http(String method, String path, String body, long timeoutMs) {
        synchronized (httpTxnLock) {
            if (!ready) return null;
            long id = nextTxnId++;
            resetStreamParser();
            awaitingId = id;
            StringBuilder cmd = new StringBuilder();
            cmd.append("api ").append(id).append(' ').append(method).append(' ').append(path);
            // 先剔除 \r\n 再计算 bodyLen，保证实发字节数与声明长度严格一致
            String cleanBody = body == null ? "" : body.replace("\r", "").replace("\n", "");
            byte[] bodyBytes = cleanBody.isEmpty() ? new byte[0] : cleanBody.getBytes(StandardCharsets.UTF_8);
            if (bodyBytes.length > 8192) return null;
            if (bodyBytes.length > 0) {
                cmd.append(' ').append(bodyBytes.length);
            }
            if (!sendCmd(cmd.toString())) { awaitingId = -1; return null; }
            if (bodyBytes.length > 0) {
                // Firmware executes the request as soon as bodyGot >= bodyLen (no apie needed).
                // Split by whole Unicode code points so no multi-byte sequence is ever broken.
                final int budget = Math.max(48, Math.min(160, maxCmdPacket() - 24));
                StringBuilder chunk = new StringBuilder();
                int chunkBytes = 0;
                for (int i = 0; i < cleanBody.length(); ) {
                    int cp = cleanBody.codePointAt(i);
                    String s = new String(Character.toChars(cp));
                    byte[] sb = s.getBytes(StandardCharsets.UTF_8);
                    if (chunkBytes + sb.length > budget && chunk.length() > 0) {
                        sendCmd("apib " + id + " " + chunk);
                        chunk.setLength(0);
                        chunkBytes = 0;
                    }
                    chunk.append(s);
                    chunkBytes += sb.length;
                    i += Character.charCount(cp);
                }
                if (chunk.length() > 0) {
                    sendCmd("apib " + id + " " + chunk);
                }
            }
            long deadline = System.currentTimeMillis() + timeoutMs;
            while (System.currentTimeMillis() < deadline) {
                try {
                    HttpTxn t = httpQueue.poll(Math.max(10, deadline - System.currentTimeMillis()), TimeUnit.MILLISECONDS);
                    if (t == null) break;
                    if (t.id == id) {
                        awaitingId = -1;
                        return new HttpResult(t.code, t.body);
                    }
                } catch (InterruptedException e) {
                    break;
                }
            }
            // 超时自愈（对齐官方 P4Link）：先通知固件放弃事务，再彻底复位本地字节流状态。
            sendCmd("apic " + id);
            resetStreamParser();
            return null;
        }
    }

    // ── OTA ─────────────────────────────────────────────────────────────────
    private static boolean passExhausted(String m) { return m == null || m.isEmpty(); }

    private int queryWritten(int timeoutMs) {
        try {
            otaEvents.removeIf(x -> x.startsWith("ok ota state="));
            sendCmd("ota status");
            long until = System.currentTimeMillis() + timeoutMs;
            while (System.currentTimeMillis() < until) {
                String line = otaEvents.poll(250, TimeUnit.MILLISECONDS);
                if (line == null) continue;
                if (line.startsWith("ok ota state=")) {
                    for (String kv : line.split(" ")) {
                        if (kv.startsWith("written=")) {
                            int w = Integer.parseInt(kv.substring(8));
                            otaConfirmed.set(w);
                            return w;
                        }
                    }
                }
            }
        } catch (Exception ignored) { }
        return otaConfirmed.get();
    }

    public void otaStart(byte[] firmware, Listener l) {
        if (!ready || firmware == null || firmware.length < 1024) {
            if (l != null) main.post(() -> l.onOtaDone(false, "未连接或文件无效"));
            return;
        }
        new Thread(() -> {
            boolean ok = false;
            String msg = "";
            try {
              synchronized (httpTxnLock) {
                final int totalSize = firmware.length;
                CRC32 crc = new CRC32();
                crc.update(firmware);
                String hex = String.format("%08x", crc.getValue());
                otaEvents.clear();
                otaConfirmed.set(0);
                sendCmd("ota begin size=" + totalSize + " crc=" + hex);
                String r = otaEvents.poll(20, TimeUnit.SECONDS);
                while (r != null && r.startsWith("ok ota state=")) {
                    r = otaEvents.poll(20, TimeUnit.SECONDS);
                }
                if (r == null || !r.startsWith("ok ota begin")) {
                    msg = r == null ? "OTA 开始超时（板子未确认 ota begin，请确认固件已更新并靠近板子）" :
                            (r.equals("err ota args") ? "固件大小超出蓝牙 OTA 限制（5MB），请确认选的是 OTA .bin 而不是 merged 整包" :
                            (r.equals("err ota maintenance") ? "CAN 停机未确认，请先重启板子后再重试 OTA" : r));
                    final String em = msg; if (l != null) main.post(() -> l.onOtaDone(false, em));
                    return;
                }
                // 借鉴 P4can-Bluetooth：首包写入后立即查 ota status 确认推进，若底层静默丢大包则自动减半 payloadMax
                int payloadMax = Math.min(480, Math.max(16, mtu - 7));
                for (int probe = 0; probe < 4; probe++) {
                    int n = Math.min(payloadMax, totalSize);
                    byte[] firstFrame = new byte[4 + n];
                    System.arraycopy(firmware, 0, firstFrame, 4, n);
                    writeRaw(otaChar, firstFrame, false);
                    Thread.sleep(80);
                    if (queryWritten(1500) > 0) break;
                    if (payloadMax <= 20) break;
                    payloadMax = Math.max(20, payloadMax / 2);
                }
                final int windowBytes = 8 * 1024;    // 未确认字节最多 8KB，避免 Flash 擦除期间队列溢出丢帧
                int offset = 0;
                boolean aborted = false;
                int pass = 0;
                long lastConfirmChangeAt = System.currentTimeMillis();
                int lastSeenConfirmed = 0;
                long lastUiProgressAt = 0;

                while (pass < 5 && !aborted) {
                    pass++;
                    int confirmedNow = queryWritten(2500);
                    offset = confirmedNow;
                    lastSeenConfirmed = confirmedNow;
                    lastConfirmChangeAt = System.currentTimeMillis();

                    // 1) 按窗口流控发送剩余数据；收到 expect 时回退到固件确认的位置重发
                    while (offset < totalSize && !aborted) {
                        int conf = otaConfirmed.get();
                        if (conf != lastSeenConfirmed) {
                            lastSeenConfirmed = conf;
                            lastConfirmChangeAt = System.currentTimeMillis();
                        }
                        if (offset - conf > windowBytes) {
                            Thread.sleep(3);
                            if (System.currentTimeMillis() - lastConfirmChangeAt > 30000) {
                                int real = queryWritten(2500);
                                if (real <= lastSeenConfirmed && (offset - real) > windowBytes) {
                                    msg = "OTA 进度停滞超时（已确认 " + real + "/" + totalSize + " 字节）";
                                    aborted = true;
                                    break;
                                }
                                offset = real;
                                lastConfirmChangeAt = System.currentTimeMillis();
                            }
                            continue;
                        }
                        int n = Math.min(payloadMax, totalSize - offset);
                        byte[] frame = new byte[4 + n];
                        frame[0] = (byte) (offset & 0xFF);
                        frame[1] = (byte) ((offset >> 8) & 0xFF);
                        frame[2] = (byte) ((offset >> 16) & 0xFF);
                        frame[3] = (byte) ((offset >> 24) & 0xFF);
                        System.arraycopy(firmware, offset, frame, 4, n);
                        if (!writeRaw(otaChar, frame, false)) {
                            Thread.sleep(10);
                            if (!writeRaw(otaChar, frame, false)) {
                                msg = "写入失败 @" + offset;
                                aborted = true;
                                break;
                            }
                        }
                        offset += n;

                        String ev = otaEvents.poll();
                        while (ev != null) {
                            if (ev.startsWith("err ota expect=")) {
                                int exp = Integer.parseInt(ev.substring("err ota expect=".length()).trim());
                                if (exp >= 0 && exp <= totalSize) offset = exp;
                            } else if (ev.startsWith("err ota ") && !ev.equals("err ota busy")) {
                                msg = ev;
                                aborted = true;
                                break;
                            }
                            ev = otaEvents.poll();
                        }
                        long nowMs = System.currentTimeMillis();
                        if (nowMs - lastUiProgressAt > 300) {
                            lastUiProgressAt = nowMs;
                            final int doneBytes = Math.min(offset, otaConfirmed.get());
                            if (l != null) main.post(() -> l.onOtaProgress(doneBytes, firmware.length));
                        }
                        Thread.sleep(3);
                    }
                    if (aborted) break;

                    // 2) 发送全部交给系统后，轮询固件确认 written==size 再发 ota done（不再清空 otaEvents）
                    long confirmDeadline = System.currentTimeMillis() + 30000;
                    int written = queryWritten(1500);
                    while (written < totalSize && System.currentTimeMillis() < confirmDeadline && !aborted) {
                        Thread.sleep(300);
                        written = queryWritten(1500);
                    }
                    if (written < totalSize) {
                        // 回到外层按 written 续传剩余字节
                        continue;
                    }

                    // 3) 发送 ota done 并等待 ok（短写则续传重试）
                    sendCmd("ota done");
                    long doneDeadline = System.currentTimeMillis() + 45000;
                    boolean doneOk = false, doneShort = false;
                    while (System.currentTimeMillis() < doneDeadline) {
                        String d = otaEvents.poll(1, TimeUnit.SECONDS);
                        if (d == null) continue;
                        if (d.startsWith("ok ota done")) { doneOk = true; break; }
                        if (d.startsWith("err ota short") || d.startsWith("err ota expect=")) { doneShort = true; break; }
                        if (d.startsWith("err ota ")) { msg = d; doneOk = false; doneShort = false; break; }
                    }
                    if (doneOk) {
                        ok = true;
                        msg = "升级完成，设备重启中";
                        break;
                    }
                    if (!doneShort && msg.startsWith("err ota ")) break; // crc/write 等硬错误
                    // 短写或确认超时：外层循环会查询 written 并续传
                }
              }
            } catch (Exception e) {
                msg = "OTA 异常: " + e.getMessage();
            }
            final boolean fok = ok;
            final String fmsg = ok ? "升级完成，设备重启中" : ((msg.isEmpty() || passExhausted(msg)) ? "固件 OTA 未完成：数据未写满（可重试或改用 Wi-Fi 升级）" : msg);
            if (l != null) main.post(() -> l.onOtaDone(fok, fmsg));
        }, "p4ble-ota").start();
    }

    public static byte[] gunzip(byte[] gz) {
        try (java.util.zip.GZIPInputStream in = new java.util.zip.GZIPInputStream(new java.io.ByteArrayInputStream(gz))) {
            ByteArrayOutputStream out = new ByteArrayOutputStream();
            byte[] buf = new byte[8192];
            int n;
            while ((n = in.read(buf)) > 0) out.write(buf, 0, n);
            return out.toByteArray();
        } catch (Exception e) {
            Log.w(TAG, "gunzip failed", e);
            return gz;
        }
    }
}
