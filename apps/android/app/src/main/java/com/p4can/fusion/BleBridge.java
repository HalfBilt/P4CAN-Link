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

    public static final UUID SVC = UUID.fromString("5043414e-0001-1000-8000-00805f9b34fb");
    public static final UUID CMD = UUID.fromString("5043414e-0002-1000-8000-00805f9b34fb");
    public static final UUID RSP = UUID.fromString("5043414e-0003-1000-8000-00805f9b34fb");
    public static final UUID OTA = UUID.fromString("5043414e-0004-1000-8000-00805f9b34fb");
    public static final UUID INFO = UUID.fromString("5043414e-0005-1000-8000-00805f9b34fb");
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

    // 接收解析状态
    private final ByteArrayOutputStream rxLine = new ByteArrayOutputStream();
    private final ByteArrayOutputStream bodyBuf = new ByteArrayOutputStream();
    private boolean inBody = false;
    private long bodyRemaining = 0;
    private long bodyId = 0;
    private volatile long awaitingId = -1;
    private int bodyCode = 0;

    private long nextTxnId = 1;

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

    private void resetRx() {
        synchronized (rxLine) {
            rxLine.reset();
            bodyBuf.reset();
            inBody = false;
            bodyRemaining = 0;
        }
        awaitingId = -1;
        lines.clear();
        httpQueue.clear();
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
                boolean asked = g.requestMtu(517);
                if (!asked) {
                    mtuLatch.countDown();
                    discover(g);
                } else {
                    main.postDelayed(() -> {
                        if (mtuLatch != null && mtuLatch.getCount() > 0) {
                            mtuLatch.countDown();
                            discover(g);
                        }
                    }, 1500);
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
                return;
            }
            BluetoothGattService svc = g.getService(SVC);
            if (svc == null) {
                connecting = false;
                state("未找到 PCAN 服务（固件是否为 P4CAN Link？）");
                return;
            }
            cmdChar = svc.getCharacteristic(CMD);
            rspChar = svc.getCharacteristic(RSP);
            otaChar = svc.getCharacteristic(OTA);
            infoChar = svc.getCharacteristic(INFO);
            if (cmdChar == null || rspChar == null) {
                connecting = false;
                state("PCAN 特征不完整");
                return;
            }
            g.setCharacteristicNotification(rspChar, true);
            BluetoothGattDescriptor d = rspChar.getDescriptor(CCCD);
            cccdLatch = new CountDownLatch(1);
            if (d != null) {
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
                    if (mtu <= 23 && gatt != null) {
                        mtuLatch = new CountDownLatch(1);
                        if (gatt.requestMtu(517)) {
                            try {
                                mtuLatch.await(1500, TimeUnit.MILLISECONDS);
                            } catch (InterruptedException ignored) {
                            }
                        }
                    }
                    String who = waitLine("who", "ok who", 4000);
                    if (who == null) {
                        try { Thread.sleep(300); } catch (InterruptedException ignored) {
                        }
                        who = waitLine("who", "ok who", 4000);
                    }
                    if (who != null) {
                        ready = true;
                        connecting = false;
                        final String msg = who;
                        if (listener != null) main.post(() -> listener.onReady(msg));
                    } else {
                        connecting = false;
                        ready = false;
                        state("握手失败");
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
            byte[] v = c.getValue();
            if (v != null && v.length > 0) feed(v);
        }

        @Override
        public void onCharacteristicChanged(BluetoothGatt g, BluetoothGattCharacteristic c, byte[] value) {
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
    private boolean writeRaw(BluetoothGattCharacteristic ch, byte[] data, boolean withResponse) {
        if (gatt == null || ch == null) return false;
        writeLock.lock();
        try {
            int max = Math.max(20, mtu - 3);
            for (int off = 0; off < data.length; off += max) {
                int n = Math.min(max, data.length - off);
                byte[] part = new byte[n];
                System.arraycopy(data, off, part, 0, n);
                ch.setWriteType(withResponse
                        ? BluetoothGattCharacteristic.WRITE_TYPE_DEFAULT
                        : BluetoothGattCharacteristic.WRITE_TYPE_NO_RESPONSE);
                ch.setValue(part);
                writeLatch = new CountDownLatch(1);
                boolean sent = false;
                for (int tries = 0; tries < 80 && !sent; tries++) {
                    sent = gatt.writeCharacteristic(ch);
                    if (!sent) {
                        try { Thread.sleep(3); } catch (InterruptedException e) { return false; }
                    }
                }
                if (!sent) return false;
                if (withResponse) {
                    try {
                        if (!writeLatch.await(2, TimeUnit.SECONDS)) {
                            // 个别机型偶发丢写回调：同一数据重发一次
                            ch.setValue(part);
                            writeLatch = new CountDownLatch(1);
                            boolean resent = false;
                            for (int tries = 0; tries < 40 && !resent; tries++) {
                                resent = gatt.writeCharacteristic(ch);
                                if (!resent) Thread.sleep(3);
                            }
                            if (!resent || !writeLatch.await(2, TimeUnit.SECONDS)) return false;
                        }
                    } catch (InterruptedException e) {
                        return false;
                    }
                } else {
                    try {
                        Thread.sleep(4);
                    } catch (InterruptedException ignored) {
                    }
                }
            }
            return true;
        } finally {
            writeLock.unlock();
        }
    }

    private void sendCmd(String cmd) {
        writeRaw(cmdChar, (cmd + "\n").getBytes(StandardCharsets.UTF_8), true);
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
            otaEvents.offer(line);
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

    /** 蓝牙快路径：单条 `ui` 命令取回单包紧凑状态（不经过 HTTP 隧道）。 */
    public String fastState() {
        if (!ready) return null;
        synchronized (httpTxnLock) {
            lines.clear();
            sendCmd("ui");
            try {
                long deadline = System.currentTimeMillis() + 4000;
                while (true) {
                    long left = deadline - System.currentTimeMillis();
                    if (left <= 0) return null;
                    String line = lines.poll(left, TimeUnit.MILLISECONDS);
                    if (line == null) return null;
                    if (line.startsWith("ui ")) return line.substring(3);
                    if (line.startsWith("err ")) return null;
                }
            } catch (InterruptedException e) {
                return null;
            }
        }
    }

    /** 蓝牙快路径：直接发送 `set k=v`，返回是否成功。 */
    public boolean fastSet(String line) {
        if (!ready || line == null) return false;
        synchronized (httpTxnLock) {
            lines.clear();
            sendCmd(line);
            try {
                long deadline = System.currentTimeMillis() + 4000;
                while (true) {
                    long left = deadline - System.currentTimeMillis();
                    if (left <= 0) return false;
                    String r = lines.poll(left, TimeUnit.MILLISECONDS);
                    if (r == null) return false;
                    if (r.startsWith("ok set")) return true;
                    if (r.startsWith("err set")) return false;
                }
            } catch (InterruptedException e) {
                return false;
            }
        }
    }

    /** 经 HTTP-over-BLE 隧道访问板子本机 Web API。path 需以 '/' 开头。 */
    public HttpResult http(String method, String path, String body, long timeoutMs) {
        synchronized (httpTxnLock) {
            if (!ready) return null;
            long id = nextTxnId++;
            httpQueue.clear();
            awaitingId = id;
            StringBuilder cmd = new StringBuilder();
            cmd.append("api ").append(id).append(' ').append(method).append(' ').append(path);
            byte[] bodyBytes = body == null ? new byte[0] : body.getBytes(StandardCharsets.UTF_8);
            if (bodyBytes.length > 8192) return null;
            if (bodyBytes.length > 0) {
                cmd.append(' ').append(bodyBytes.length);
            }
            sendCmd(cmd.toString());
            if (bodyBytes.length > 0) {
                // Firmware executes the request as soon as bodyGot >= bodyLen (no apie needed).
                // Split by whole Unicode code points so no multi-byte sequence is ever broken.
                final int budget = Math.max(48, Math.min(240, mtu - 3 - 24));
                StringBuilder chunk = new StringBuilder();
                int chunkBytes = 0;
                for (int i = 0; i < body.length(); ) {
                    int cp = body.codePointAt(i);
                    String s = new String(Character.toChars(cp));
                    byte[] sb = s.getBytes(StandardCharsets.UTF_8);
                    if (sb[0] == '\n' || sb[0] == '\r') {
                        i += Character.charCount(cp);
                        continue; // never put raw newlines inside a text command line
                    }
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
            awaitingId = -1;
            sendCmd("apic " + id);
            lines.clear();
            return null;
        }
    }

    // ── OTA ─────────────────────────────────────────────────────────────────
    public void otaStart(byte[] firmware, Listener l) {
        if (!ready || firmware == null || firmware.length < 1024) {
            if (l != null) main.post(() -> l.onOtaDone(false, "未连接或文件无效"));
            return;
        }
        new Thread(() -> {
            boolean ok = false;
            String msg = "";
            try {
                otaEvents.clear();
                CRC32 crc = new CRC32();
                crc.update(firmware);
                String hex = String.format("%08x", crc.getValue());
                sendCmd("ota begin size=" + firmware.length + " crc=" + hex);
                String r = otaEvents.poll(12, TimeUnit.SECONDS);
                if (r == null || !r.startsWith("ok ota begin")) {
                    msg = r == null ? "开始超时" : (r.equals("err ota args") ? "固件大小超出蓝牙 OTA 限制（4MB），请确认选的是 OTA .bin 而不是 merged 整包" : r);
                    final String em = msg; if (l != null) main.post(() -> l.onOtaDone(false, em));
                    return;
                }
                final int payloadMax = Math.min(480, Math.max(16, mtu - 7));
                int offset = 0;
                int framesSinceEvent = 0;
                long lastProgressAt = System.currentTimeMillis();
                boolean aborted = false;
                while (offset < firmware.length && !aborted) {
                    int n = Math.min(payloadMax, firmware.length - offset);
                    byte[] frame = new byte[4 + n];
                    frame[0] = (byte) (offset & 0xFF);
                    frame[1] = (byte) ((offset >> 8) & 0xFF);
                    frame[2] = (byte) ((offset >> 16) & 0xFF);
                    frame[3] = (byte) ((offset >> 24) & 0xFF);
                    System.arraycopy(firmware, offset, frame, 4, n);
                    // OTA 数据帧用无应答写入 + 固件 err ota expect 纠偏，速度比逐帧等 ACK 快数倍。
                    if (!writeRaw(otaChar, frame, false)) {
                        msg = "写入失败 @" + offset;
                        aborted = true;
                        break;
                    }
                    offset += n;
                    framesSinceEvent++;
                    lastProgressAt = System.currentTimeMillis();
                    String ev = otaEvents.poll();
                    while (ev != null) {
                        if (ev.startsWith("err ota expect=")) {
                            offset = Integer.parseInt(ev.substring("err ota expect=".length()).trim());
                            lastProgressAt = System.currentTimeMillis();
                        } else if (ev.startsWith("err ota ")) {
                            msg = ev;
                            aborted = true;
                        }
                        ev = otaEvents.poll();
                    }
                    if ((framesSinceEvent & 0x0F) == 0) {
                        if (l != null) {
                            final int done = offset;
                            main.post(() -> l.onOtaProgress(done, firmware.length));
                        }
                        Thread.sleep(6);
                    } else {
                        Thread.sleep(3);
                    }
                    if (System.currentTimeMillis() - lastProgressAt > 20000) {
                        msg = "进度停滞超时";
                        aborted = true;
                    }
                }
                if (aborted) {
                    sendCmd("ota abort");
                    final String em = msg; if (l != null) main.post(() -> l.onOtaDone(false, em));
                    return;
                }
                otaEvents.clear();
                sendCmd("ota done");
                String done = otaEvents.poll(45, TimeUnit.SECONDS);
                if (done != null && done.startsWith("ok ota done")) {
                    ok = true;
                    msg = "升级完成，设备重启中";
                } else {
                    msg = done == null ? "完成确认超时" : done;
                }
            } catch (Exception e) {
                msg = "OTA 异常: " + e.getMessage();
            }
            final boolean fok = ok;
            final String fmsg = msg;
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
