package com.p4can.fusion;

import android.Manifest;
import android.annotation.SuppressLint;
import android.app.AlertDialog;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothManager;
import android.content.ContentValues;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageInfo;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Environment;
import android.os.Handler;
import android.os.Looper;
import android.provider.MediaStore;
import android.provider.Settings;
import android.text.InputType;
import android.util.Base64;
import android.view.Gravity;
import android.view.View;
import android.view.ViewGroup;
import android.webkit.JavascriptInterface;
import android.webkit.WebResourceRequest;
import android.webkit.WebResourceResponse;
import android.webkit.WebView;
import android.webkit.WebViewClient;
import android.widget.ArrayAdapter;
import android.widget.Button;
import android.widget.EditText;
import android.widget.LinearLayout;
import android.widget.ListView;
import android.widget.TextView;
import android.widget.Toast;

import java.io.ByteArrayInputStream;
import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.io.OutputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.Arrays;
import java.util.Locale;
import org.json.JSONArray;
import org.json.JSONObject;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * P4CAN Link 安卓原生壳（参考 P4can-No-Reboot 的「WebView 壳 + JSON 界面更新」方案）：
 * - 本地加载内置或 JSON 更新后的完整仪表盘页面，秒开无需经蓝牙下载页面；
 * - 页面内的 /api/* 请求由 ble-shim.js 经 PCAN GATT 蓝牙隧道转发到板子本机 Web 服务；
 * - 支持远程/本地 p4-ui-update.json 界面热更新与蓝牙 OTA 固件升级。
 */
public class MainActivity extends android.app.Activity implements BleBridge.Listener {

    private static final String LOCAL_HOST = "p4ble.local";
    private static final String DEFAULT_UPDATE_URL =
            "https://raw.githubusercontent.com/HalfBilt/P4CAN-Link/main/p4-ui-update.json";
    /** 国内网络下 raw.githubusercontent.com 经常不可达，依次自动回退到 CDN 与 Release。 */
    private static final String[] UI_UPDATE_FALLBACK_URLS = new String[] {
            DEFAULT_UPDATE_URL,
            "https://fastly.jsdelivr.net/gh/HalfBilt/P4CAN-Link@main/p4-ui-update.json",
            "https://github.com/HalfBilt/P4CAN-Link/releases/download/v3.1.9/p4-ui-update.json"
    };
    private static final String OTA_MANIFEST_URL =
            "https://raw.githubusercontent.com/HalfBilt/P4CAN-Link/main/ota/manifest.json";
    private static final int REQ_PERMISSIONS = 1001;
    private static final int REQ_OTA_FILE = 1002;
    private static final int REQ_JSON_FILE = 1003;

    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final ExecutorService bleIo = Executors.newSingleThreadExecutor();
    private final ExecutorService appIo = Executors.newSingleThreadExecutor();
    // Wi-Fi 数据通道：可并行直连板子 HTTP，不占用蓝牙隧道
    private final ExecutorService netIo = Executors.newFixedThreadPool(4);
    // 局域网 IP 扫描：单线程排队触发 + 24 线程并发探测
    private final ExecutorService scanIo = Executors.newSingleThreadExecutor();
    private final ExecutorService scanPool = Executors.newFixedThreadPool(24);
    private static final String REPO = "HalfBilt/P4CAN-Link";
    private final Map<String, String> jsDevices = new LinkedHashMap<>();
    private volatile String lastStateText = "未连接";
    private volatile UiUpdater.UiBundle pendingUiBundle = null;
    private volatile boolean otaFromJs = false;
    private volatile boolean jsScanning = false;
    private volatile boolean pendingJsScan = false;
    private final Map<String, String> foundDevices = new LinkedHashMap<>();
    private final ArrayList<String> deviceLabels = new ArrayList<>();
    private final ArrayList<String> deviceAddrs = new ArrayList<>();

    private BleBridge ble;
    private UiUpdater uiUpdater;
    private SharedPreferences prefs;
    private WebView webView;
    private TextView statusView;
    private Button connectBtn;
    private android.app.AlertDialog scanDialog;
    private ArrayAdapter<String> scanAdapter;

    private String shimJs = "";
    private final Object exportLock = new Object();
    private OutputStream exportStream = null;
    private String exportPath = "";
    private long exportBytes = 0;
    private volatile boolean bleReady = false;
    private volatile boolean userDisconnected = false;
    private volatile boolean otaRunning = false;
    private int bleReconnectFailures = 0;
    private boolean webViewLoaded = false;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        prefs = getSharedPreferences("p4fusion", Context.MODE_PRIVATE);
        uiUpdater = new UiUpdater(this);
        ble = new BleBridge(this, this);
        shimJs = readAsset("ble-shim.js");
        buildUi();
        webViewLoaded = true;
        loadLocalDashboard();
        ensurePermissionsAndScan();
    }

    // ── UI ──────────────────────────────────────────────────────────────────
    private void buildUi() {
        LinearLayout root = new LinearLayout(this);
        root.setOrientation(LinearLayout.VERTICAL);
        int topPad = statusBarHeight();
        root.setPadding(0, topPad, 0, 0);
        root.setBackgroundColor(Color.parseColor("#e6f0fd"));

        LinearLayout bar = new LinearLayout(this);
        bar.setOrientation(LinearLayout.HORIZONTAL);
        bar.setGravity(Gravity.CENTER_VERTICAL);
        bar.setPadding(dp(12), dp(6), dp(8), dp(6));
        GradientDrawable barBg = new GradientDrawable();
        barBg.setColor(Color.WHITE);
        bar.setBackground(barBg);

        statusView = new TextView(this);
        statusView.setText("未连接");
        statusView.setTextColor(Color.parseColor("#0f172a"));
        statusView.setTextSize(12.5f);
        statusView.setMaxLines(1);
        statusView.setEllipsize(android.text.TextUtils.TruncateAt.END);
        LinearLayout.LayoutParams stLp = new LinearLayout.LayoutParams(0, ViewGroup.LayoutParams.WRAP_CONTENT, 1f);
        bar.addView(statusView, stLp);

        connectBtn = makeBarButton("连接");
        connectBtn.setOnClickListener(v -> onConnectButton());
        Button uiBtn = makeBarButton("界面");
        uiBtn.setOnClickListener(v -> showUiMenu());
        Button otaBtn = makeBarButton("OTA");
        otaBtn.setOnClickListener(v -> onOtaButton());
        bar.addView(connectBtn);
        bar.addView(uiBtn);
        bar.addView(otaBtn);

        webView = new WebView(this);
        setupWebView();

        // v2.2：隐藏原生顶栏，由 App 界面自行绘制顶部区域（整屏体验）
        bar.setVisibility(View.GONE);
        root.addView(webView, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, 0, 1f));
        setContentView(root);
    }

    private Button makeBarButton(String title) {
        Button b = new Button(this);
        b.setText(title);
        b.setTextSize(13);
        b.setAllCaps(false);
        b.setTextColor(Color.parseColor("#2f6bff"));
        b.setMinWidth(0);
        b.setMinimumWidth(0);
        LinearLayout.LayoutParams lp = new LinearLayout.LayoutParams(
                ViewGroup.LayoutParams.WRAP_CONTENT, ViewGroup.LayoutParams.WRAP_CONTENT);
        lp.setMarginStart(dp(4));
        b.setLayoutParams(lp);
        return b;
    }

    private int dp(int v) {
        return (int) (v * getResources().getDisplayMetrics().density + 0.5f);
    }

    private int statusBarHeight() {
        int id = getResources().getIdentifier("status_bar_height", "dimen", "android");
        return id > 0 ? getResources().getDimensionPixelSize(id) : 0;
    }

    // ── WebView 与蓝牙隧道 ─────────────────────────────────────────────────
    @SuppressLint("SetJavaScriptEnabled")
    private void setupWebView() {
        webView.getSettings().setJavaScriptEnabled(true);
        webView.getSettings().setDomStorageEnabled(true);
        webView.getSettings().setDatabaseEnabled(true);
        webView.getSettings().setMediaPlaybackRequiresUserGesture(false);
        webView.getSettings().setCacheMode(android.webkit.WebSettings.LOAD_NO_CACHE);
        webView.addJavascriptInterface(new BleJsApi(), "P4BLENative");
        webView.addJavascriptInterface(new NetJsApi(), "P4NETNative");
        webView.addJavascriptInterface(new AppJsApi(), "P4AppNative");

        webView.setWebViewClient(new WebViewClient() {
            @Override
            public boolean shouldOverrideUrlLoading(WebView view, WebResourceRequest request) {
                Uri uri = request.getUrl();
                if (uri.getHost() != null && !LOCAL_HOST.equals(uri.getHost())) {
                    try {
                        startActivity(new Intent(Intent.ACTION_VIEW, uri));
                        return true;
                    } catch (Exception ignored) {
                    }
                }
                return false;
            }

            @Override
            public WebResourceResponse shouldInterceptRequest(WebView view, WebResourceRequest request) {
                Uri uri = request.getUrl();
                if (!LOCAL_HOST.equals(uri.getHost())) {
                    return super.shouldInterceptRequest(view, request);
                }
                String path = uri.getPath();
                if (path == null) path = "/";
                String pathAndQuery = uri.getQuery() != null ? path + "?" + uri.getQuery() : path;

                // 1. 页面本体：本地 HTML + 注入 BLE 隧道脚本（秒开，不占用蓝牙带宽下载页面）
                if ("/".equals(path) || "/index.html".equals(path)) {
                    String html = injectGlue(uiUpdater.loadHtml());
                    return textResponse(200, "text/html", "no-store", html.getBytes(StandardCharsets.UTF_8));
                }
                // 2. 静态资源（字体与图片）走本地 assets，无需蓝牙传输
                if (path.startsWith("/fonts/")) {
                    String asset = "fonts/" + path.substring("/fonts/".length());
                    try {
                        byte[] data = readAssetBytes(asset);
                        return new WebResourceResponse("font/woff2", null, 200, "OK",
                                headers("public, max-age=86400"), new ByteArrayInputStream(data));
                    } catch (Exception ignored) {
                    }
                }
                if (path.endsWith(".webp") || path.endsWith(".png") || path.endsWith(".jpg") || path.endsWith(".jpeg") || path.endsWith(".svg")) {
                    String asset = path.startsWith("/") ? path.substring(1) : path;
                    if (!asset.contains("..")) {
                        try {
                            byte[] data = readAssetBytes(asset);
                            String mime = path.endsWith(".webp") ? "image/webp"
                                    : path.endsWith(".png") ? "image/png"
                                    : path.endsWith(".svg") ? "image/svg+xml" : "image/jpeg";
                            return new WebResourceResponse(mime, null, 200, "OK",
                                    headers("public, max-age=86400"), new ByteArrayInputStream(data));
                        } catch (Exception ignored) {
                        }
                    }
                }
                // 3. 兜底：少数未经 fetch 的本地请求（如下载 CSV、图片）直接同步走蓝牙 HTTP 隧道
                if (path.startsWith("/api/")) {
                    if (!bleReady || otaRunning) {
                        return jsonBytes(503, otaRunning ? "{\"ok\":false,\"error\":\"ota-running\"}" : "{\"ok\":false,\"error\":\"ble-not-connected\"}");
                    }
                    try {
                        long tmo = (pathAndQuery.contains("full=1") || pathAndQuery.contains("/api/wifi/uplink/scan") || pathAndQuery.contains(".csv") || pathAndQuery.contains("/api/system/stats") || pathAndQuery.contains("can-errors")) ? 30000 : 9000;
                        BleBridge.HttpResult r = ble.http(request.getMethod(), pathAndQuery, null, tmo);
                        if (r != null) {
                            String ct = path.endsWith(".csv") ? "text/csv" : "application/json";
                            return textResponse(r.code, ct, "no-store", r.body);
                        }
                    } catch (Exception ignored) {
                    }
                    return jsonBytes(504, "{\"ok\":false,\"error\":\"ble-timeout\"}");
                }
                return textResponse(204, "text/plain", "no-store", new byte[0]);
            }
        });
    }

    private String injectGlue(String html) {
        String glue = "<script>" +
                "window.P4NET={initialHost:" + JSONObject.quote(wifiHost()) + "," +
                "probe:function(cb,h){window.P4NETNative.probe(cb,h||'');}," +
                "scan:function(cb){window.P4NETNative.scan(cb);}," +
                "http:function(id,m,p,b,c){window.P4NETNative.http(id,m,p,b||'',c||'');}," +
                "setHost:function(h){window.P4NETNative.setHost(h);}};" +
                "window.P4BLE={" +
                "request:function(id,m,p,b,c){window.P4BLENative.request(id,m,p,b||'',c||'');}," +
                "state:function(id){window.P4BLENative.state(id);}," +
                "cmd:function(id,line){window.P4BLENative.cmd(id,line||'');}," +
                "otaBlocked:function(){window.P4BLENative.otaBlocked();}" +
                "};" +
                "</script><script>" + shimJs + "</script>";
        String lower = html.toLowerCase(java.util.Locale.US);
        int h = lower.indexOf("<head>");
        if (h >= 0) {
            return html.substring(0, h + 6) + glue + html.substring(h + 6);
        }
        int h2 = lower.indexOf("<head");
        if (h2 >= 0) {
            int end = html.indexOf('>', h2);
            if (end > 0) return html.substring(0, end + 1) + glue + html.substring(end + 1);
        }
        return glue + html;
    }

    private void loadLocalDashboard() {
        webView.loadUrl("https://" + LOCAL_HOST + "/index.html?t=" + System.currentTimeMillis());
    }

    private static Map<String, String> headers(String cacheControl) {
        Map<String, String> h = new HashMap<>();
        h.put("Cache-Control", cacheControl);
        h.put("Access-Control-Allow-Origin", "*");
        return h;
    }

    private static WebResourceResponse textResponse(int code, String mime, String cache, byte[] data) {
        return new WebResourceResponse(mime, code == 204 ? null : "utf-8", code,
                code == 200 ? "OK" : "Status", headers(cache), new ByteArrayInputStream(data));
    }

    private static WebResourceResponse jsonBytes(int code, String json) {
        return textResponse(code, "application/json", "no-store", json.getBytes(StandardCharsets.UTF_8));
    }

    // ── JS 接口 ─────────────────────────────────────────────────────────────
    public class BleJsApi {
        @JavascriptInterface
        public void request(int id, String method, String path, String body, String ct) {
            bleIo.execute(() -> {
                int code = 0;
                byte[] bytes = new byte[0];
                String replyCt = (path != null && path.endsWith(".csv")) ? "text/csv" : (ct != null && !ct.isEmpty() && ct.startsWith("application/json") ? ct : guessReplyType(path));
                if (bleReady && !otaRunning && path != null && path.startsWith("/")) {
                    try {
                        long tmo = (path.contains("full=1") || path.contains("/api/wifi/uplink/scan") || path.contains(".csv") || path.contains("/api/system/stats") || path.contains("can-errors")) ? 30000 : 9000;
                        BleBridge.HttpResult r = ble.http(method, path, body == null || body.isEmpty() ? null : body, tmo);
                        if (r != null) {
                            code = r.code;
                            bytes = r.body;
                        } else {
                            code = 504;
                        }
                    } catch (Throwable t) {
                        code = 504;
                    }
                } else {
                    code = 503;
                    bytes = (otaRunning ? "{\"ok\":false,\"error\":\"ota-running\"}" : "{\"ok\":false,\"error\":\"ble-not-connected\"}").getBytes(StandardCharsets.UTF_8);
                }
                final String js = "window.__p4bleResolve && window.__p4bleResolve(" + id + "," + code + ",'" +
                        Base64.encodeToString(bytes, Base64.NO_WRAP) + "','" + replyCt + "');";
                mainHandler.post(() -> webView.evaluateJavascript(js, null));
            });
        }

        /** 蓝牙快路径：单条 ui 命令取回紧凑状态（不经过 HTTP 隧道）。 */
        @JavascriptInterface
        public void state(int id) {
            bleIo.execute(() -> {
                int code = 504;
                String json = "";
                try {
                    if (bleReady && !otaRunning) {
                        // 仅走 ui 快路径：失败立即返回让下一轮重试，绝不回退到最长占锁 6s 的
                        // 回环 HTTP（旧回退是点开关排队超时 cmd-failed 的主要来源之一）。
                        String s = ble.fastState();
                        if (s != null && !s.isEmpty()) { code = 200; json = s; }
                    } else {
                        code = 503;
                        json = otaRunning ? "{\"ok\":false,\"error\":\"ota-running\"}" : "{\"ok\":false,\"error\":\"ble-not-connected\"}";
                    }
                } catch (Throwable t) {
                    code = 504;
                }
                final String js = "window.__p4bleResolve && window.__p4bleResolve(" + id + "," + code + ",'" +
                        Base64.encodeToString(json.getBytes(StandardCharsets.UTF_8), Base64.NO_WRAP) + "','application/json');";
                mainHandler.post(() -> webView.evaluateJavascript(js, null));
            });
        }

        /** 蓝牙快路径：直接发送 set k=v。 */
        @JavascriptInterface
        public void cmd(int id, String line) {
            bleIo.execute(() -> {
                boolean ok = false;
                try {
                    ok = bleReady && !otaRunning && line != null && ble.fastSet(line);
                } catch (Throwable ignored) {
                }
                String err = otaRunning ? "ota-running" : (ble.lastSetError != null && !ble.lastSetError.isEmpty() ? ble.lastSetError : "cmd-failed");
                String json;
                try {
                    json = ok ? "{\"ok\":true,\"reply\":\"ok\"}" : new JSONObject().put("ok", false).put("error", err).toString();
                } catch (Exception e) {
                    json = "{\"ok\":false,\"error\":\"cmd-failed\"}";
                }
                int code = ok ? 200 : (("ble-not-connected".equals(err) || "ota-running".equals(err)) ? 503 : 400);
                final String js = "window.__p4bleResolve && window.__p4bleResolve(" + id + "," + code + ",'" +
                        Base64.encodeToString(json.getBytes(StandardCharsets.UTF_8), Base64.NO_WRAP) + "','application/json');";
                mainHandler.post(() -> webView.evaluateJavascript(js, null));
            });
        }

        @JavascriptInterface
        public void otaBlocked() {
            mainHandler.post(() -> {
                toast("网页 Wi-Fi OTA 在蓝牙模式下不可用，请选择 .bin 固件通过蓝牙升级");
                onOtaButton();
            });
        }
    }

    // ── Wi-Fi 数据通道（P4NETNative）────────────────────────────────────────
    private String wifiHost() {
        String h = prefs != null ? prefs.getString("wifi_host", "192.168.4.1") : "192.168.4.1";
        return sanitizeHost(h);
    }

    private static String sanitizeHost(String h) {
        String v = h == null ? "" : h.trim();
        if (v.startsWith("http://")) v = v.substring(7);
        else if (v.startsWith("https://")) v = v.substring(8);
        while (v.endsWith("/")) v = v.substring(0, v.length() - 1);
        return v.isEmpty() ? "192.168.4.1" : v;
    }

    private java.net.HttpURLConnection wifiConnection(String path, String method, String body, String ct,
                                                     int connectMs, int readMs) throws Exception {
        return wifiConnectionTo(wifiHost(), path, method, body, ct, connectMs, readMs);
    }

    /** 找到当前已连接的 Wi-Fi Network，供访问板子热点/局域网地址时强制绑定网卡。 */
    private android.net.Network findWifiNetwork() {
        try {
            android.net.ConnectivityManager cm = (android.net.ConnectivityManager) getSystemService(Context.CONNECTIVITY_SERVICE);
            if (cm == null) return null;
            for (android.net.Network n : cm.getAllNetworks()) {
                android.net.NetworkCapabilities nc = cm.getNetworkCapabilities(n);
                if (nc == null || !nc.hasTransport(android.net.NetworkCapabilities.TRANSPORT_WIFI)) continue;
                android.net.LinkProperties lp = cm.getLinkProperties(n);
                if (lp == null) continue;
                String iface = lp.getInterfaceName();
                if (iface != null && iface.startsWith("wlan")) return n;
            }
        } catch (Throwable ignored) {
        }
        return null;
    }

    private java.net.HttpURLConnection wifiConnectionTo(String host, String path, String method, String body, String ct,
                                                       int connectMs, int readMs) throws Exception {
        if (path == null || !path.startsWith("/")) return null;
        String h = sanitizeHost(host);
        java.net.URL url = new java.net.URL("http://" + h + path);
        // 关键修复：板子热点没有互联网时，安卓默认网络是蜂窝数据，普通 openConnection()
        // 会被打上蜂窝网络的 SO_MARK 把发往 192.168.4.1 的包塞进移动数据出口导致 OTA 卡死。
        // 显式使用 Wi-Fi Network.openConnection 绑定 WLAN 网卡。
        android.net.Network wn = findWifiNetwork();
        java.net.HttpURLConnection c = (java.net.HttpURLConnection) (wn != null ? wn.openConnection(url) : url.openConnection());
        c.setConnectTimeout(connectMs);
        c.setReadTimeout(readMs);
        c.setUseCaches(false);
        c.setInstanceFollowRedirects(false);
        c.setRequestMethod(method == null || method.isEmpty() ? "GET" : method);
        c.setRequestProperty("Accept", "*/*");
        if (body != null && !body.isEmpty() && !"GET".equalsIgnoreCase(method)) {
            c.setDoOutput(true);
            if (ct != null && !ct.isEmpty()) c.setRequestProperty("Content-Type", ct);
            byte[] out = body.getBytes(StandardCharsets.UTF_8);
            c.setFixedLengthStreamingMode(out.length);
            java.io.OutputStream os = c.getOutputStream();
            os.write(out);
            os.flush();
            os.close();
        }
        return c;
    }

    private boolean wifiProbe(String host) {
        java.net.HttpURLConnection c = null;
        try {
            c = wifiConnectionTo((host == null || host.isEmpty()) ? wifiHost() : host, "/api/profile/status?probe=1", "GET", null, null, 1200, 2500);
            if (c == null) return false;
            int code = c.getResponseCode();
            return code > 0;
        } catch (Throwable t) {
            return false;
        } finally {
            if (c != null) c.disconnect();
        }
    }

    /** 抓包导出优先直连 P4-CAN 软 AP 热点（192.168.4.1 / 100.100.1.1），仅本次导出临时选择，不改写长期保存的 wifi_host。 */
    private String preferCaptureHotspotHost() {
        for (String h : new String[]{"192.168.4.1", "100.100.1.1"}) {
            if (wifiProbe(h)) return h;
        }
        return wifiHost();
    }

    /** 手机当前 Wi-Fi 的 /24 网段前缀，例如 "192.168.43"。 */
    private String localWifiPrefix() {
        try {
            android.net.ConnectivityManager cm = (android.net.ConnectivityManager) getSystemService(Context.CONNECTIVITY_SERVICE);
            if (cm != null) {
                for (android.net.Network n : cm.getAllNetworks()) {
                    android.net.LinkProperties lp = cm.getLinkProperties(n);
                    if (lp == null) continue;
                    String iface = lp.getInterfaceName();
                    if (iface == null || !iface.startsWith("wlan")) continue;
                    for (android.net.LinkAddress la : lp.getLinkAddresses()) {
                        java.net.InetAddress a = la.getAddress();
                        if (a instanceof java.net.Inet4Address) {
                            String ip = a.getHostAddress();
                            int idx = ip.lastIndexOf('.');
                            if (idx > 0) return ip.substring(0, idx);
                        }
                    }
                }
            }
        } catch (Throwable ignored) {
        }
        try {
            android.net.wifi.WifiManager wm = (android.net.wifi.WifiManager) getApplicationContext().getSystemService(Context.WIFI_SERVICE);
            if (wm != null) {
                int ipInt = wm.getConnectionInfo().getIpAddress();
                if (ipInt != 0) {
                    String ip = String.format(java.util.Locale.US, "%d.%d.%d.%d",
                            ipInt & 0xff, (ipInt >> 8) & 0xff, (ipInt >> 16) & 0xff, (ipInt >> 24) & 0xff);
                    int idx = ip.lastIndexOf('.');
                    if (idx > 0) return ip.substring(0, idx);
                }
            }
        } catch (Throwable ignored) {
        }
        return null;
    }

    /** 并发探测当前网段 1-254，返回第一个响应 P4CAN 接口的 IP（找不到返回空串）。 */
    private String scanLanForBoard() {
        final String prefix = localWifiPrefix();
        if (prefix == null) return "";
        final android.net.Network wifiNet = findWifiNetwork();
        final java.util.concurrent.atomic.AtomicReference<String> found = new java.util.concurrent.atomic.AtomicReference<>();
        final java.util.concurrent.CountDownLatch latch = new java.util.concurrent.CountDownLatch(254);
        for (int i = 1; i <= 254; i++) {
            final String host = prefix + "." + i;
            scanPool.execute(() -> {
                try {
                    if (found.get() != null) return;
                    java.net.URL u = new java.net.URL("http://" + host + "/api/profile/status?probe=1");
                    java.net.HttpURLConnection c = (java.net.HttpURLConnection) (wifiNet != null ? wifiNet.openConnection(u) : u.openConnection());
                    c.setConnectTimeout(450);
                    c.setReadTimeout(700);
                    c.setUseCaches(false);
                    c.setRequestMethod("GET");
                    int code = c.getResponseCode();
                    if (code > 0 && found.get() == null) {
                        java.io.InputStream is = code >= 400 ? c.getErrorStream() : c.getInputStream();
                        if (is != null) {
                            java.io.ByteArrayOutputStream bo = new java.io.ByteArrayOutputStream();
                            byte[] buf = new byte[1024];
                            int n, total = 0;
                            while ((n = is.read(buf)) > 0 && total < 4096) { bo.write(buf, 0, n); total += n; }
                            is.close();
                            String body = new String(bo.toByteArray(), StandardCharsets.UTF_8);
                            if (body.contains("profileName") || body.contains("fwVersion") || body.contains("setupMode")) {
                                found.compareAndSet(null, host);
                            }
                        }
                    }
                    c.disconnect();
                } catch (Throwable ignored) {
                } finally {
                    latch.countDown();
                }
            });
        }
        try {
            latch.await(9, java.util.concurrent.TimeUnit.SECONDS);
        } catch (InterruptedException ignored) {
        }
        String r = found.get();
        return r == null ? "" : r;
    }

    public class NetJsApi {
        @JavascriptInterface
        public void probe(int cbId, String host) {
            netIo.execute(() -> {
                boolean ok = !otaRunning && wifiProbe(host);
                final String js = "window.__p4netProbeCb && window.__p4netProbeCb(" + cbId + "," + (ok ? "true" : "false") + ");";
                mainHandler.post(() -> { if (webView != null) webView.evaluateJavascript(js, null); });
            });
        }

        /** 扫描手机当前 Wi-Fi 所在 /24 网段，找到板子 HTTP 服务所在 IP。 */
        @JavascriptInterface
        public void scan(int cbId) {
            scanIo.execute(() -> {
                String found = scanLanForBoard();
                final String js = "window.__p4netScanCb && window.__p4netScanCb(" + cbId + "," + JSONObject.quote(found == null ? "" : found) + ");";
                mainHandler.post(() -> { if (webView != null) webView.evaluateJavascript(js, null); });
            });
        }

        @JavascriptInterface
        public void http(int id, String method, String path, String body, String ct) {
            netIo.execute(() -> {
                int code = 0;
                byte[] bytes = new byte[0];
                String replyCt = guessReplyType(path);
                java.net.HttpURLConnection conn = null;
                try {
                    if (otaRunning) {
                        code = 409;
                        bytes = "{\"ok\":false,\"error\":\"ota-running\"}".getBytes(StandardCharsets.UTF_8);
                    } else {
                    boolean isSlowPath = path != null && (path.contains("full=1") || path.contains("/api/wifi/uplink/scan") || path.contains(".csv") || path.contains("/api/system/stats") || path.contains("can-errors"));
                    conn = wifiConnection(path, method, body, ct, 2000, isSlowPath ? 30000 : 4000);
                    if (conn != null) {
                        code = conn.getResponseCode();
                        java.io.InputStream is = code >= 400 ? conn.getErrorStream() : conn.getInputStream();
                        if (is != null) {
                            java.io.ByteArrayOutputStream bo = new java.io.ByteArrayOutputStream();
                            byte[] buf = new byte[4096];
                            int n;
                            while ((n = is.read(buf)) > 0) {
                                bo.write(buf, 0, n);
                                if (bo.size() > 8 * 1024 * 1024) break;
                            }
                            is.close();
                            bytes = bo.toByteArray();
                        }
                    }
                    }
                } catch (Throwable t) {
                    code = 0;
                } finally {
                    if (conn != null) conn.disconnect();
                }
                final int fcode = code;
                final byte[] fbytes = bytes;
                final String js = "window.__p4netResolve && window.__p4netResolve(" + id + "," + fcode + ",'" +
                        Base64.encodeToString(fbytes, Base64.NO_WRAP) + "','" + replyCt + "');";
                mainHandler.post(() -> { if (webView != null) webView.evaluateJavascript(js, null); });
            });
        }

        @JavascriptInterface
        public void setHost(String host) {
            if (prefs != null) prefs.edit().putString("wifi_host", sanitizeHost(host)).apply();
        }
    }

    // ── 统一 JS 原生桥（P4AppNative.invoke）─────────────────────────────────
    private interface ProgressCallback {
        void onProgress(long written, long total);
    }

    private static JSONObject errObj(String msg) {
        try {
            return new JSONObject().put("ok", false).put("error", msg == null ? "error" : msg);
        } catch (Exception e) {
            return new JSONObject();
        }
    }

    private void resolveJs(int cbId, boolean ok, JSONObject payload) {
        final String js = "window.__p4AppResolve&&window.__p4AppResolve(" + cbId + "," + (ok ? "true" : "false") + ","
                + JSONObject.quote(payload == null ? "{}" : payload.toString()) + ");";
        mainHandler.post(() -> { if (webView != null) webView.evaluateJavascript(js, null); });
    }

    private void emitJsEvent(JSONObject ev) {
        if (ev == null) return;
        final String js = "window.__p4AppEvent&&window.__p4AppEvent(" + JSONObject.quote(ev.toString()) + ");";
        mainHandler.post(() -> { if (webView != null) webView.evaluateJavascript(js, null); });
    }

    private void emitBleState() {
        try {
            JSONObject ev = new JSONObject();
            ev.put("type", "ble");
            ev.put("connected", bleReady);
            ev.put("state", lastStateText);
            ev.put("device", prefs.getString("last_bt_name", ""));
            emitJsEvent(ev);
        } catch (Exception ignored) {
        }
    }

    private void emitDevices() {
        try {
            JSONArray arr = new JSONArray();
            for (Map.Entry<String, String> e : jsDevices.entrySet()) {
                String[] p = e.getValue().split("\\|", 2);
                JSONObject d = new JSONObject();
                d.put("id", e.getKey());
                d.put("name", p[0]);
                d.put("rssi", p.length > 1 ? Integer.parseInt(p[1]) : 0);
                arr.put(d);
            }
            JSONObject ev = new JSONObject();
            ev.put("type", "devices");
            ev.put("devices", arr);
            emitJsEvent(ev);
        } catch (Exception ignored) {
        }
    }

    private void emitOta(String phase, long written, long total) {
        try {
            JSONObject ev = new JSONObject();
            ev.put("type", "ota");
            ev.put("phase", phase);
            ev.put("written", written);
            ev.put("total", total);
            ev.put("percent", total > 0 ? (int) Math.min(100, written * 100 / total) : 0);
            emitJsEvent(ev);
        } catch (Exception ignored) {
        }
    }

    private void emitOtaDone(boolean ok, String message) {
        try {
            JSONObject ev = new JSONObject();
            ev.put("type", "otaDone");
            ev.put("ok", ok);
            ev.put("message", message == null ? "" : message);
            emitJsEvent(ev);
        } catch (Exception ignored) {
        }
    }

    private void emitAppDownload(long written, long total) {
        try {
            JSONObject ev = new JSONObject();
            ev.put("type", "appDownload");
            ev.put("written", written);
            ev.put("total", total);
            ev.put("percent", total > 0 ? (int) Math.min(100, written * 100 / total) : 0);
            emitJsEvent(ev);
        } catch (Exception ignored) {
        }
    }

    private void emitAppInstall(boolean ok, String message) {
        try {
            JSONObject ev = new JSONObject();
            ev.put("type", "appInstall");
            ev.put("ok", ok);
            ev.put("message", message == null ? "" : message);
            emitJsEvent(ev);
        } catch (Exception ignored) {
        }
    }

    private String appVersionName() {
        try {
            PackageInfo pi = getPackageManager().getPackageInfo(getPackageName(), 0);
            return pi.versionName == null ? "2.1.0" : pi.versionName;
        } catch (Exception e) {
            return "2.1.0";
        }
    }

    private long appVersionCode() {
        try {
            PackageInfo pi = getPackageManager().getPackageInfo(getPackageName(), 0);
            return Build.VERSION.SDK_INT >= 28 ? pi.getLongVersionCode() : pi.versionCode;
        } catch (Exception e) {
            return 3;
        }
    }

    private String githubToken() {
        return prefs.getString("github_token", "");
    }

    private static String sha256Hex(byte[] data) {
        try {
            MessageDigest md = MessageDigest.getInstance("SHA-256");
            byte[] d = md.digest(data);
            StringBuilder sb = new StringBuilder();
            for (byte b : d) sb.append(String.format(Locale.US, "%02x", b));
            return sb.toString();
        } catch (Exception e) {
            return "";
        }
    }

    private static int[] parseVersion(String s) {
        if (s == null) return new int[]{0, 0, 0};
        java.util.regex.Matcher m = java.util.regex.Pattern.compile("(\\d+)\\.(\\d+)(?:\\.(\\d+))?").matcher(s);
        if (m.find()) {
            return new int[]{Integer.parseInt(m.group(1)), Integer.parseInt(m.group(2)),
                    m.group(3) != null ? Integer.parseInt(m.group(3)) : 0};
        }
        return new int[]{0, 0, 0};
    }

    private static int cmpVersion(int[] a, int[] b) {
        for (int i = 0; i < 3; i++) {
            if (a[i] != b[i]) return a[i] < b[i] ? -1 : 1;
        }
        return 0;
    }

    private static boolean isApiGithub(String url) {
        try {
            String host = new URL(url).getHost();
            return host != null && host.equalsIgnoreCase("api.github.com");
        } catch (Exception e) {
            return false;
        }
    }

    private String httpGetText(String url, String token, String accept) throws Exception {
        HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
        c.setConnectTimeout(15000);
        c.setReadTimeout(25000);
        c.setRequestProperty("User-Agent", "P4CAN-Link-App/" + appVersionName());
        if (accept != null) c.setRequestProperty("Accept", accept);
        if (token != null && !token.isEmpty() && isApiGithub(url)) {
            c.setRequestProperty("Authorization", "Bearer " + token);
        }
        int code = c.getResponseCode();
        InputStream in = (code >= 200 && code < 300) ? c.getInputStream() : c.getErrorStream();
        ByteArrayOutputStream bos = new ByteArrayOutputStream();
        if (in != null) {
            byte[] buf = new byte[8192];
            int n;
            while ((n = in.read(buf)) != -1) bos.write(buf, 0, n);
            in.close();
        }
        c.disconnect();
        if (code < 200 || code >= 300) throw new IOException("HTTP " + code);
        return new String(bos.toByteArray(), StandardCharsets.UTF_8);
    }

    private byte[] httpDownload(String url, String token, String accept, long expectedSize, ProgressCallback cb) throws Exception {
        HttpURLConnection c = (HttpURLConnection) new URL(url).openConnection();
        c.setConnectTimeout(15000);
        c.setReadTimeout(60000);
        c.setRequestProperty("User-Agent", "P4CAN-Link-App/" + appVersionName());
        if (accept != null) c.setRequestProperty("Accept", accept);
        if (token != null && !token.isEmpty() && isApiGithub(url)) {
            c.setRequestProperty("Authorization", "Bearer " + token);
        }
        c.setInstanceFollowRedirects(true);
        int code = c.getResponseCode();
        if (code < 200 || code >= 300) {
            c.disconnect();
            throw new IOException("HTTP " + code);
        }
        long total = c.getContentLengthLong();
        if (total <= 0) total = expectedSize;
        ByteArrayOutputStream bos = new ByteArrayOutputStream();
        InputStream in = c.getInputStream();
        byte[] buf = new byte[16384];
        int n;
        long written = 0, lastEmit = 0;
        while ((n = in.read(buf)) != -1) {
            bos.write(buf, 0, n);
            written += n;
            if (cb != null && (written - lastEmit >= 32768 || (total > 0 && written >= total))) {
                lastEmit = written;
                cb.onProgress(written, total);
            }
        }
        in.close();
        c.disconnect();
        if (cb != null) cb.onProgress(written, total > 0 ? total : written);
        return bos.toByteArray();
    }

    private JSONObject fetchFirmwareManifest() throws Exception {
        String txt = httpGetText(OTA_MANIFEST_URL, "", null);
        JSONObject mo = new JSONObject(txt);
        JSONArray src = mo.optJSONArray("assets");
        if (src == null) throw new IOException("manifest assets missing");
        JSONArray out = new JSONArray();
        for (int i = 0; i < src.length(); i++) {
            JSONObject a = src.getJSONObject(i);
            JSONObject o = new JSONObject();
            o.put("name", a.optString("name"));
            o.put("size", a.optLong("size"));
            o.put("url", a.optString("url"));
            o.put("sha256", a.optString("sha256"));
            out.put(o);
        }
        JSONObject res = new JSONObject();
        res.put("ok", true);
        res.put("tag", mo.optString("version"));
        res.put("name", mo.optString("version"));
        res.put("notes", mo.optString("notes"));
        res.put("htmlUrl", "");
        res.put("prerelease", false);
        res.put("assets", out);
        return res;
    }

    private static final String APP_UPDATE_JSON_URL =
            "https://raw.githubusercontent.com/HalfBilt/P4CAN-Link/main/app-update.json";

    private JSONObject fetchAppUpdateManifest() {
        try {
            String txt = httpGetText(APP_UPDATE_JSON_URL + "?_t=" + System.currentTimeMillis(), githubToken(), "application/json");
            JSONObject m = new JSONObject(txt);
            String ver = m.optString("version", "");
            if (ver.isEmpty()) return null;
            JSONObject a = m.optJSONObject("android");
            if (a == null || a.optString("url", "").isEmpty()) return null;
            JSONObject o = new JSONObject();
            int[] latest = parseVersion(ver), cur = parseVersion(appVersionName());
            o.put("ok", true);
            o.put("available", cmpVersion(latest, cur) > 0);
            o.put("version", ver);
            o.put("tag", "v" + ver);
            o.put("current", appVersionName());
            o.put("notes", m.optString("notes", ""));
            o.put("url", a.optString("url", ""));
            o.put("canInstall", true);
            o.put("apkUrl", a.optString("url", ""));
            o.put("apkName", a.optString("name", "P4CAN-Link.apk"));
            o.put("size", a.optLong("size", 0));
            o.put("sha256", a.optString("sha256", ""));
            return o;
        } catch (Exception e) {
            return null;
        }
    }

    private JSONObject fetchLatestRelease() throws Exception {
        String token = githubToken();
        String txt = httpGetText("https://api.github.com/repos/" + REPO + "/releases?per_page=10", "", "application/vnd.github+json");
        JSONArray arr = new JSONArray(txt);
        JSONObject rel = null;
        for (int i = 0; i < arr.length(); i++) {
            JSONObject r = arr.getJSONObject(i);
            if (!r.optBoolean("draft", false)) { rel = r; break; }
        }
        if (rel == null) throw new IOException("未找到 Release");
        JSONArray assets = rel.optJSONArray("assets");
        Map<String, String> shaMap = new HashMap<>();
        if (assets != null) {
            for (int i = 0; i < assets.length(); i++) {
                JSONObject a = assets.getJSONObject(i);
                if ("manifest.json".equals(a.optString("name"))) {
                    try {
                        String mt = httpGetText(a.optString("url"), token, "application/octet-stream");
                        JSONObject mo = new JSONObject(mt);
                        java.util.Iterator<String> it = mo.keys();
                        while (it.hasNext()) {
                            String k = it.next();
                            JSONObject e = mo.optJSONObject(k);
                            if (e != null && e.has("sha256")) shaMap.put(k, e.optString("sha256"));
                        }
                    } catch (Exception ignored) {
                    }
                    break;
                }
            }
        }
        JSONArray out = new JSONArray();
        if (assets != null) {
            for (int i = 0; i < assets.length(); i++) {
                JSONObject a = assets.getJSONObject(i);
                JSONObject o = new JSONObject();
                String nm = a.optString("name");
                o.put("name", nm);
                o.put("size", a.optLong("size"));
                o.put("url", a.optString("url"));
                o.put("browserUrl", a.optString("browser_download_url"));
                o.put("sha256", shaMap.containsKey(nm) ? shaMap.get(nm) : "");
                out.put(o);
            }
        }
        JSONObject res = new JSONObject();
        res.put("ok", true);
        res.put("tag", rel.optString("tag_name"));
        res.put("name", rel.optString("name"));
        res.put("notes", rel.optString("body"));
        res.put("htmlUrl", rel.optString("html_url"));
        res.put("prerelease", rel.optBoolean("prerelease"));
        res.put("assets", out);
        return res;
    }

    private void installApk(File apk) {
        try {
            if (Build.VERSION.SDK_INT >= 26 && !getPackageManager().canRequestPackageInstalls()) {
                toast("请允许「安装未知来源应用」后再次点击安装");
                Intent i = new Intent(Settings.ACTION_MANAGE_UNKNOWN_APP_SOURCES, Uri.parse("package:" + getPackageName()));
                startActivity(i);
                emitAppInstall(false, "需要允许安装未知来源应用，授权后请再次点击安装");
                return;
            }
            Uri uri = ApkProvider.uriFor(apk);
            Intent i = new Intent(Intent.ACTION_VIEW);
            i.setDataAndType(uri, "application/vnd.android.package-archive");
            i.addFlags(Intent.FLAG_GRANT_READ_URI_PERMISSION | Intent.FLAG_ACTIVITY_NEW_TASK);
            startActivity(i);
            emitAppInstall(true, "已调起系统安装器");
        } catch (Exception e) {
            emitAppInstall(false, e.getMessage() == null ? "无法调起安装器" : e.getMessage());
        }
    }

    private void startJsScan() {
        mainHandler.post(() -> {
            if (!hasBlePermissions()) {
                pendingJsScan = true;
                ensurePermissionsAndScan();
                return;
            }
            userDisconnected = false;
            jsScanning = true;
            jsDevices.clear();
            emitDevices();
            ble.startScan((name, address, rssi) -> mainHandler.post(() -> {
                if (!jsScanning) return;
                jsDevices.put(address, name + "|" + rssi);
                emitDevices();
            }));
            mainHandler.postDelayed(() -> {
                if (jsScanning) {
                    jsScanning = false;
                    ble.stopScan();
                }
            }, 12000);
        });
    }

    private void handleInvoke(final String method, final JSONObject args, final int cbId) {
        try {
            switch (method == null ? "" : method) {
                case "getState": {
                    JSONObject o = new JSONObject();
                    o.put("ok", true);
                    o.put("available", true);
                    o.put("platform", "android");
                    o.put("connected", bleReady);
                    o.put("state", lastStateText);
                    o.put("device", prefs.getString("last_bt_name", ""));
                    o.put("appVersion", appVersionName());
                    o.put("appVersionCode", appVersionCode());
                    o.put("shellVersion", UiUpdater.SHELL_VERSION);
                    JSONObject meta = uiUpdater.currentMeta();
                    o.put("uiVersion", meta.optInt("version", 3));
                    o.put("uiCustom", new File(getFilesDir(), "ui-update.html").isFile());
                    o.put("uiLogTitle", meta.optString("logTitle", ""));
                    o.put("savedDevice", prefs.getString("last_bt_addr", ""));
                    resolveJs(cbId, true, o);
                    break;
                }
                case "scan": {
                    startJsScan();
                    resolveJs(cbId, true, new JSONObject().put("ok", true));
                    break;
                }
                case "stopScan": {
                    mainHandler.post(() -> {
                        jsScanning = false;
                        pendingJsScan = false;
                        ble.stopScan();
                    });
                    resolveJs(cbId, true, new JSONObject().put("ok", true));
                    break;
                }
                case "connect": {
                    final String id = args.optString("id", "");
                    mainHandler.post(() -> {
                        jsScanning = false;
                        pendingJsScan = false;
                        ble.stopScan();
                        String addr = id.isEmpty() ? prefs.getString("last_bt_addr", "") : id;
                        if (addr.isEmpty()) {
                            autoConnectSaved();
                            return;
                        }
                        String name = "";
                        String entry = jsDevices.get(addr);
                        if (entry != null) name = entry.split("\\|", 2)[0];
                        prefs.edit().putString("last_bt_addr", addr).putString("last_bt_name", name).apply();
                        userDisconnected = false;
                        ble.connectByAddress(addr);
                    });
                    resolveJs(cbId, true, new JSONObject().put("ok", true));
                    break;
                }
                case "disconnect": {
                    mainHandler.post(() -> {
                        userDisconnected = true;
                        jsScanning = false;
                        pendingJsScan = false;
                        ble.disconnect();
                    });
                    resolveJs(cbId, true, new JSONObject().put("ok", true));
                    break;
                }
                case "getUpdateSource": {
                    JSONObject o = new JSONObject();
                    o.put("ok", true);
                    o.put("url", prefs.getString("ui_update_url", DEFAULT_UPDATE_URL));
                    o.put("token", "");
                    resolveJs(cbId, true, o);
                    break;
                }
                case "setUpdateSource": {
                    resolveJs(cbId, true, new JSONObject().put("ok", true));
                    break;
                }
                case "checkUiUpdate": {
                    long ts = System.currentTimeMillis();
                    List<String> urls = new ArrayList<>();
                    for (String u : uiUpdateSourceList()) {
                        urls.add(u + (u.contains("?") ? "&" : "?") + "_t=" + ts);
                    }
                    uiUpdater.fetchRemote(urls, prefs.getString("github_token", ""), (bundle, error) -> {
                        if (error != null) {
                            resolveJs(cbId, true, errObj(error.getMessage()));
                            return;
                        }
                        try {
                            int cur = uiUpdater.currentMeta().optInt("version", 1);
                            pendingUiBundle = bundle;
                            JSONObject o = new JSONObject();
                            o.put("ok", true);
                            o.put("available", bundle.version > cur);
                            o.put("version", bundle.version);
                            o.put("current", cur);
                            o.put("minShell", bundle.minShell);
                            o.put("logTitle", bundle.logTitle);
                            resolveJs(cbId, true, o);
                        } catch (Exception e) {
                            resolveJs(cbId, true, errObj(e.getMessage()));
                        }
                    });
                    break;
                }
                case "applyUiUpdate": {
                    UiUpdater.UiBundle b = pendingUiBundle;
                    if (b == null) {
                        resolveJs(cbId, true, errObj("no-pending-update"));
                        break;
                    }
                    try {
                        uiUpdater.applyBundle(b, "remote-js");
                        pendingUiBundle = null;
                        JSONObject o = new JSONObject();
                        o.put("ok", true);
                        o.put("version", b.version);
                        resolveJs(cbId, true, o);
                        mainHandler.postDelayed(this::loadLocalDashboard, 350);
                    } catch (Exception e) {
                        resolveJs(cbId, true, errObj("保存界面失败: " + e.getMessage()));
                    }
                    break;
                }
                case "importUiJson": {
                    mainHandler.post(this::pickJsonFile);
                    resolveJs(cbId, true, new JSONObject().put("ok", true).put("picking", true));
                    break;
                }
                case "resetUi": {
                    uiUpdater.reset();
                    resolveJs(cbId, true, new JSONObject().put("ok", true));
                    mainHandler.postDelayed(this::loadLocalDashboard, 250);
                    break;
                }
                case "checkFirmwareUpdate": {
                    JSONObject fw;
                    try {
                        fw = fetchFirmwareManifest();
                    } catch (Exception e) {
                        fw = fetchLatestRelease();
                    }
                    resolveJs(cbId, true, fw);
                    break;
                }
                case "checkAppUpdate": {
                    JSONObject mres = fetchAppUpdateManifest();
                    if (mres != null) {
                        resolveJs(cbId, true, mres);
                        break;
                    }
                    JSONObject rel = fetchLatestRelease();
                    String tag = rel.optString("tag");
                    int[] latest = parseVersion(tag);
                    int[] cur = parseVersion(appVersionName());
                    JSONObject o = new JSONObject();
                    o.put("ok", true);
                    o.put("available", cmpVersion(latest, cur) > 0);
                    o.put("version", tag.replaceFirst("^v", ""));
                    o.put("tag", tag);
                    o.put("current", appVersionName());
                    o.put("notes", rel.optString("notes"));
                    o.put("url", rel.optString("htmlUrl"));
                    o.put("canInstall", true);
                    JSONArray assets = rel.optJSONArray("assets");
                    boolean found = false;
                    if (assets != null) {
                        for (int i = 0; i < assets.length(); i++) {
                            JSONObject a = assets.getJSONObject(i);
                            String nm = a.optString("name");
                            if (nm.toLowerCase(Locale.US).endsWith(".apk")) {
                                o.put("apkUrl", a.optString("url"));
                                o.put("apkName", nm);
                                o.put("size", a.optLong("size"));
                                o.put("sha256", a.optString("sha256"));
                                found = true;
                                break;
                            }
                        }
                    }
                    if (!found) {
                        o.put("available", false);
                        o.put("error", "release-no-apk");
                    }
                    resolveJs(cbId, true, o);
                    break;
                }
                case "downloadAndOta": {
                    final String url = args.optString("url", "");
                    final String rawName = args.optString("name", "firmware.bin");
                    final String safeName = sanitizeFileName(rawName.endsWith(".bin") ? rawName : (rawName + ".bin"));
                    final String sha = args.optString("sha256", "");
                    final long expected = args.optLong("size", 0);
                    if (otaRunning) {
                        resolveJs(cbId, true, errObj("ota-running"));
                        break;
                    }
                    otaRunning = true;
                    otaFromJs = true;
                    try {
                        File cacheDir = new File(getFilesDir(), "fw_cache");
                        if (!cacheDir.exists()) cacheDir.mkdirs();
                        File cacheFile = new File(cacheDir, safeName);
                        byte[] data = null;
                        boolean fromCache = false;
                        if (cacheFile.isFile() && cacheFile.length() >= 4096
                                && (expected <= 0 || cacheFile.length() == expected)) {
                            byte[] cached = readFileBytes(cacheFile);
                            if (cached != null && cached.length >= 4096 && (cached[0] & 0xFF) == 0xE9
                                    && (sha.isEmpty() || sha.equalsIgnoreCase(sha256Hex(cached)))) {
                                data = cached;
                                fromCache = true;
                                emitOta("download", data.length, data.length);
                            }
                        }
                        if (data == null) {
                            data = httpDownload(url, githubToken(), "application/octet-stream", expected,
                                    (w, t) -> emitOta("download", w, t));
                            if (data.length < 4096 || (data[0] & 0xFF) != 0xE9) {
                                throw new IOException("不是有效的 OTA 固件 .bin（首字节应为 0xE9）");
                            }
                            if (!sha.isEmpty() && !sha.equalsIgnoreCase(sha256Hex(data))) {
                                throw new IOException("SHA-256 校验失败，固件可能损坏或被篡改");
                            }
                            File tmp = new File(cacheDir, safeName + ".tmp");
                            try (FileOutputStream fos = new FileOutputStream(tmp)) {
                                fos.write(data);
                            }
                            if (cacheFile.exists()) cacheFile.delete();
                            tmp.renameTo(cacheFile);
                        }
                        otaRunning = true;
                        JSONObject o = new JSONObject();
                        o.put("ok", true);
                        o.put("size", data.length);
                        o.put("cached", fromCache);
                        o.put("name", safeName);
                        resolveJs(cbId, true, o);
                        startFirmwareUpload(data, safeName);
                    } catch (Exception e) {
                        otaRunning = false;
                        emitOtaDone(false, e.getMessage());
                        resolveJs(cbId, true, errObj(e.getMessage()));
                    }
                    break;
                }
                case "listCachedFirmware": {
                    File cacheDir = new File(getFilesDir(), "fw_cache");
                    JSONArray arr = new JSONArray();
                    File[] files = cacheDir.isDirectory() ? cacheDir.listFiles() : null;
                    if (files != null) {
                        Arrays.sort(files, (a, b) -> Long.compare(b.lastModified(), a.lastModified()));
                        for (File f : files) {
                            if (!f.isFile() || !f.getName().toLowerCase(Locale.US).endsWith(".bin") || f.length() < 4096) continue;
                            JSONObject item = new JSONObject();
                            item.put("name", f.getName());
                            item.put("size", f.length());
                            item.put("mtime", f.lastModified());
                            arr.put(item);
                        }
                    }
                    JSONObject o = new JSONObject();
                    o.put("ok", true);
                    o.put("items", arr);
                    resolveJs(cbId, true, o);
                    break;
                }
                case "flashCachedFirmware": {
                    final String safeName = sanitizeFileName(args.optString("name", ""));
                    if (otaRunning) {
                        resolveJs(cbId, true, errObj("ota-running"));
                        break;
                    }
                    File cacheFile = new File(new File(getFilesDir(), "fw_cache"), safeName);
                    if (!cacheFile.isFile() || cacheFile.length() < 4096) {
                        resolveJs(cbId, true, errObj("缓存固件不存在，请重新下载"));
                        break;
                    }
                    otaRunning = true;
                    otaFromJs = true;
                    try {
                        byte[] data = readFileBytes(cacheFile);
                        if (data == null || data.length < 4096 || (data[0] & 0xFF) != 0xE9) {
                            throw new IOException("缓存固件已损坏（首字节非 0xE9），请删除后重下");
                        }
                        JSONObject o = new JSONObject();
                        o.put("ok", true);
                        o.put("size", data.length);
                        o.put("cached", true);
                        resolveJs(cbId, true, o);
                        startFirmwareUpload(data, safeName);
                    } catch (Exception e) {
                        otaRunning = false;
                        emitOtaDone(false, e.getMessage());
                        resolveJs(cbId, true, errObj(e.getMessage()));
                    }
                    break;
                }
                case "deleteCachedFirmware": {
                    final String rawName = args.optString("name", "");
                    File cacheDir = new File(getFilesDir(), "fw_cache");
                    if (rawName.isEmpty()) {
                        File[] files = cacheDir.isDirectory() ? cacheDir.listFiles() : null;
                        if (files != null) for (File f : files) f.delete();
                    } else {
                        File f = new File(cacheDir, sanitizeFileName(rawName));
                        if (f.exists()) f.delete();
                    }
                    resolveJs(cbId, true, new JSONObject().put("ok", true));
                    break;
                }
                case "pickFirmwareAndOta": {
                    otaFromJs = true;
                    mainHandler.post(this::onOtaButton);
                    resolveJs(cbId, true, new JSONObject().put("ok", true).put("picking", true));
                    break;
                }
                case "installAppUpdate": {
                    final String url = args.optString("url", "");
                    final String name = args.optString("name", "");
                    final String sha = args.optString("sha256", "");
                    final long expected = args.optLong("size", 0);
                    try {
                        byte[] data = httpDownload(url, githubToken(), "application/octet-stream", expected,
                                (w, t) -> emitAppDownload(w, t));
                        if (data.length < 1024 || data[0] != 'P' || data[1] != 'K') {
                            throw new IOException("下载的 APK 无效");
                        }
                        if (!sha.isEmpty() && !sha.equalsIgnoreCase(sha256Hex(data))) {
                            throw new IOException("APK SHA-256 校验失败");
                        }
                        File dir = new File(getCacheDir(), "updates");
                        if (!dir.exists()) dir.mkdirs();
                        File out = new File(dir, (name != null && name.toLowerCase(Locale.US).endsWith(".apk"))
                                ? name : "p4can-fusion-update.apk");
                        try (FileOutputStream fos = new FileOutputStream(out)) {
                            fos.write(data);
                        }
                        JSONObject o = new JSONObject();
                        o.put("ok", true);
                        o.put("path", out.getAbsolutePath());
                        resolveJs(cbId, true, o);
                        mainHandler.post(() -> installApk(out));
                    } catch (Exception e) {
                        emitAppInstall(false, e.getMessage());
                        resolveJs(cbId, true, errObj(e.getMessage()));
                    }
                    break;
                }
                case "saveFile": {
                    final String name = sanitizeFileName(args.optString("name", "p4can-export.txt"));
                    final String mime = args.optString("mime", "application/octet-stream");
                    final String b64 = args.optString("base64", "");
                    try {
                        byte[] data = Base64.decode(b64, Base64.DEFAULT);
                        if (data.length == 0) throw new Exception("empty-file");
                        closeExportStream();
                        String saved;
                        try {
                            exportStream = openExportStream(name, mime);
                            exportStream.write(data);
                            saved = exportPath;
                        } finally {
                            closeExportStream();
                        }
                        JSONObject o = new JSONObject();
                        o.put("ok", true);
                        o.put("path", saved);
                        o.put("bytes", data.length);
                        resolveJs(cbId, true, o);
                    } catch (Exception e) {
                        resolveJs(cbId, true, errObj("save-failed: " + e.getMessage()));
                    }
                    break;
                }
                case "saveBegin": {
                    final String name = sanitizeFileName(args.optString("name", "p4can-export.txt"));
                    final String mime = args.optString("mime", "application/octet-stream");
                    try {
                        closeExportStream();
                        exportStream = openExportStream(name, mime);
                        exportBytes = 0;
                        JSONObject o = new JSONObject();
                        o.put("ok", true);
                        o.put("path", exportPath);
                        resolveJs(cbId, true, o);
                    } catch (Exception e) {
                        resolveJs(cbId, true, errObj("save-begin-failed: " + e.getMessage()));
                    }
                    break;
                }
                case "saveAppend": {
                    try {
                        if (exportStream == null) throw new Exception("no-open-file");
                        byte[] data = Base64.decode(args.optString("base64", ""), Base64.DEFAULT);
                        if (data.length == 0) throw new Exception("empty-chunk");
                        exportStream.write(data);
                        exportBytes += data.length;
                        JSONObject o = new JSONObject();
                        o.put("ok", true);
                        o.put("bytes", exportBytes);
                        resolveJs(cbId, true, o);
                    } catch (Exception e) {
                        closeExportStream();
                        resolveJs(cbId, true, errObj("save-append-failed: " + e.getMessage()));
                    }
                    break;
                }
                case "saveEnd": {
                    try {
                        if (exportStream == null) throw new Exception("no-open-file");
                        String saved = exportPath;
                        long bytes = exportBytes;
                        closeExportStream();
                        JSONObject o = new JSONObject();
                        o.put("ok", true);
                        o.put("path", saved);
                        o.put("bytes", bytes);
                        resolveJs(cbId, true, o);
                    } catch (Exception e) {
                        closeExportStream();
                        resolveJs(cbId, true, errObj("save-end-failed: " + e.getMessage()));
                    }
                    break;
                }
                case "saveCancel": {
                    closeExportStream();
                    resolveJs(cbId, true, new JSONObject().put("ok", true));
                    break;
                }
                case "downloadAndSave": {
                    // 参考上游 companion 的原生直下：原生层按 Wi-Fi 优先 / BLE 兜底直接取数据写文件，
                    // 不经过 WebView fetch + Base64 往返，也不会长期占用 appIo 单线程导致界面冻结。
                    final String path = args.optString("path", "");
                    final String name = sanitizeFileName(args.optString("name", "p4can-export.csv"));
                    final String mime = args.optString("mime", "text/csv");
                    netIo.execute(() -> {
                        try {
                            if (!path.startsWith("/api/")) throw new Exception("invalid-path");
                            closeExportStream();
                            String saved;
                            synchronized (exportLock) {
                                exportStream = openExportStream(name, mime);
                                saved = exportPath;
                            }
                            final boolean isCapCsv = path.indexOf("/api/capture/export.csv") == 0;
                            final String capWifiHost = isCapCsv ? preferCaptureHotspotHost() : wifiHost();
                            final byte[] csvHdr = "seq,ms,bus,id_hex,id_dec,dlc,d0,d1,d2,d3,d4,d5,d6,d7\r\n".getBytes(StandardCharsets.US_ASCII);
                            long bytes = 0;
                            if (isCapCsv) {
                                synchronized (exportLock) {
                                    if (exportStream == null) throw new Exception("stream-closed");
                                    exportStream.write(csvHdr);
                                }
                                bytes = csvHdr.length;
                            }
                            String transport = "";
                            Exception lastErr = null;
                            boolean ok = false;
                            boolean wifiOk = false;
                            long wifiCapRows = 0;
                            // 先用轻量接口探测 Wi-Fi 并获取抓包总行数，避免单次大流把 C6 SDIO 拖死
                            try {
                                java.net.HttpURLConnection probe = wifiConnectionTo(capWifiHost, "/api/capture/status", "GET", null, "", 1500, 2500);
                                if (probe != null) {
                                    int pc = probe.getResponseCode();
                                    if (pc == 200) {
                                        wifiOk = true;
                                        if (isCapCsv) {
                                            java.io.InputStream pis = probe.getInputStream();
                                            java.io.ByteArrayOutputStream pbos = new java.io.ByteArrayOutputStream();
                                            byte[] pbuf = new byte[512];
                                            int pn;
                                            while ((pn = pis.read(pbuf)) > 0) pbos.write(pbuf, 0, pn);
                                            pis.close();
                                            JSONObject sj = new JSONObject(new String(pbos.toByteArray(), StandardCharsets.UTF_8));
                                            long tot = sj.optLong("total", 0), cap = sj.optLong("cap", 0);
                                            wifiCapRows = Math.min(tot, cap);
                                        }
                                    } else lastErr = new Exception("HTTP " + pc);
                                    probe.disconnect();
                                }
                            } catch (Exception e) { lastErr = e; }
                            if (wifiOk) {
                                try {
                                    if (isCapCsv) {
                                        // Wi-Fi 优先走单次流式零膨胀二进制 /api/capture/export.bin（体积减 70%），手机本地流式直转 CSV；
                                        // 旧固件无此接口（404）时自动回退单次流式 /api/capture/export.csv?pause=1。
                                        boolean binOk = false;
                                        java.net.HttpURLConnection bc = wifiConnectionTo(capWifiHost, "/api/capture/export.bin?pause=1", "GET", null, "", 3000, 180000);
                                        if (bc != null) {
                                            int bcode = bc.getResponseCode();
                                            if (bcode == 200) {
                                                java.io.DataInputStream dis = new java.io.DataInputStream(new java.io.BufferedInputStream(bc.getInputStream(), 16384));
                                                byte[] hdr = new byte[16];
                                                dis.readFully(hdr);
                                                if (hdr[0] == 'P' && hdr[1] == '4' && hdr[2] == 'C' && hdr[3] == 'B') {
                                                    long firstSeq = ((hdr[8] & 0xFFL)) | ((hdr[9] & 0xFFL) << 8) | ((hdr[10] & 0xFFL) << 16) | ((hdr[11] & 0xFFL) << 24);
                                                    long rowCount = ((hdr[12] & 0xFFL)) | ((hdr[13] & 0xFFL) << 8) | ((hdr[14] & 0xFFL) << 16) | ((hdr[15] & 0xFFL) << 24);
                                                    final char[] HEX = "0123456789ABCDEF".toCharArray();
                                                    byte[] rec = new byte[16];
                                                    StringBuilder sb = new StringBuilder(32768);
                                                    long parsedRows = 0;
                                                    for (long i = 0; i < rowCount; i++) {
                                                        try { dis.readFully(rec); } catch (java.io.EOFException eof) { break; }
                                                        parsedRows++;
                                                        long ms = ((rec[0] & 0xFFL)) | ((rec[1] & 0xFFL) << 8) | ((rec[2] & 0xFFL) << 16) | ((rec[3] & 0xFFL) << 24);
                                                        int cid = (rec[4] & 0xFF) | ((rec[5] & 0xFF) << 8);
                                                        int bus = rec[6] & 0xFF;
                                                        int dlc = Math.min(rec[7] & 0xFF, 8);
                                                        sb.append(firstSeq + i).append(',').append(ms).append(',')
                                                          .append(bus == 0 ? 'A' : (bus == 1 ? 'B' : (bus == 2 ? 'C' : '?')))
                                                          .append(",0x")
                                                          .append(HEX[(cid >> 12) & 0xF]).append(HEX[(cid >> 8) & 0xF])
                                                          .append(HEX[(cid >> 4) & 0xF]).append(HEX[cid & 0xF])
                                                          .append(',').append(cid).append(',').append(dlc);
                                                        for (int k = 0; k < 8; k++) {
                                                            sb.append(',');
                                                            if (k < dlc) {
                                                                int v = rec[8 + k] & 0xFF;
                                                                sb.append(HEX[(v >> 4) & 0xF]).append(HEX[v & 0xF]);
                                                            }
                                                        }
                                                        sb.append("\r\n");
                                                        if (sb.length() >= 32768) {
                                                            byte[] out = sb.toString().getBytes(StandardCharsets.US_ASCII);
                                                            synchronized (exportLock) {
                                                                if (exportStream == null) throw new Exception("stream-closed");
                                                                exportStream.write(out);
                                                            }
                                                            bytes += out.length;
                                                            sb.setLength(0);
                                                        }
                                                    }
                                                    if (sb.length() > 0) {
                                                        byte[] out = sb.toString().getBytes(StandardCharsets.US_ASCII);
                                                        synchronized (exportLock) {
                                                            if (exportStream == null) throw new Exception("stream-closed");
                                                            exportStream.write(out);
                                                        }
                                                        bytes += out.length;
                                                    }
                                                    if (parsedRows > 0 && bytes > csvHdr.length) {
                                                        binOk = true;
                                                        ok = true;
                                                        transport = "wifi-bin";
                                                    } else {
                                                        lastErr = new Exception(rowCount == 0 ? "no-capture-data" : "wifi-bin-empty");
                                                    }
                                                }
                                                dis.close();
                                            }
                                            bc.disconnect();
                                        }
                                        if (!binOk) {
                                            java.net.HttpURLConnection c = wifiConnectionTo(capWifiHost, "/api/capture/export.csv?pause=1", "GET", null, "", 3000, 180000);
                                            if (c != null) {
                                                int code = c.getResponseCode();
                                                if (code == 200) {
                                                    java.io.InputStream is = c.getInputStream();
                                                    byte[] buf = new byte[16384];
                                                    int n;
                                                    boolean firstChunk = true;
                                                    while ((n = is.read(buf)) > 0) {
                                                        int sOff = 0, sLen = n;
                                                        if (firstChunk) {
                                                            firstChunk = false;
                                                            int nl = -1;
                                                            for (int i = 0; i < n && i < 128; i++) if (buf[i] == '\n') { nl = i; break; }
                                                            if (nl >= 0 && n >= 4 && buf[0] == 's' && buf[1] == 'e' && buf[2] == 'q' && buf[3] == ',') {
                                                                sOff = nl + 1;
                                                                sLen = n - sOff;
                                                            }
                                                        }
                                                        if (sLen > 0) {
                                                            synchronized (exportLock) {
                                                                if (exportStream == null) throw new Exception("stream-closed");
                                                                exportStream.write(buf, sOff, sLen);
                                                            }
                                                            bytes += sLen;
                                                            if (bytes > 64L * 1024 * 1024) throw new Exception("too-large");
                                                        }
                                                    }
                                                    is.close();
                                                    if (bytes > csvHdr.length) {
                                                        ok = true;
                                                        transport = "wifi";
                                                    } else {
                                                        lastErr = new Exception("no-capture-data");
                                                    }
                                                } else lastErr = new Exception("HTTP " + code);
                                                c.disconnect();
                                            }
                                        }
                                    } else {
                                        java.net.HttpURLConnection c = wifiConnection(path, "GET", null, "", 2000, 60000);
                                        if (c != null) {
                                            int code = c.getResponseCode();
                                            if (code == 200) {
                                                java.io.InputStream is = c.getInputStream();
                                                byte[] buf = new byte[16384];
                                                int n;
                                                while ((n = is.read(buf)) > 0) {
                                                    synchronized (exportLock) {
                                                        if (exportStream == null) throw new Exception("stream-closed");
                                                        exportStream.write(buf, 0, n);
                                                    }
                                                    bytes += n;
                                                    if (bytes > 64L * 1024 * 1024) throw new Exception("too-large");
                                                }
                                                is.close();
                                                ok = true;
                                                transport = "wifi";
                                            } else lastErr = new Exception("HTTP " + code);
                                            c.disconnect();
                                        }
                                    }
                                } catch (Exception e) { lastErr = e; }
                            }
                            if (!ok && bleReady && !otaRunning) {
                                if (isCapCsv) {
                                    // BLE 窄通道：按 120 行小片拉取（~7 KB/片），直接写文件
                                    long rows = 0;
                                    try {
                                        BleBridge.HttpResult st = ble.http("GET", "/api/capture/status", null, 6000);
                                        if (st != null && st.code == 200) {
                                            String s = new String(st.body, StandardCharsets.UTF_8);
                                            rows = Math.min(extractJsonLong(s, "total"), extractJsonLong(s, "cap"));
                                        }
                                    } catch (Exception ignored) {}
                                    final int LIM = 120;
                                    final long deadline = System.currentTimeMillis() + 90000;
                                    int fails = 0;
                                    for (long off = 0; off < rows && System.currentTimeMillis() < deadline; off += LIM) {
                                        String url = "/api/capture/export.csv?offset=" + off + "&limit=" + LIM;
                                        BleBridge.HttpResult r = null;
                                        try { r = ble.http("GET", url, null, 8000); } catch (Exception ignored) {}
                                        if (r == null || r.code != 200) {
                                            if (++fails >= 3) { lastErr = new Exception("ble-export-failed"); break; }
                                            off -= LIM;
                                            continue;
                                        }
                                        fails = 0;
                                        byte[] body = r.body;
                                        if (body.length >= 4 && body[0] == 's' && body[1] == 'e' && body[2] == 'q' && body[3] == ',') {
                                            int nl = -1;
                                            for (int i = 0; i < body.length && i < 128; i++) if (body[i] == '\n') { nl = i; break; }
                                            if (nl >= 0) body = java.util.Arrays.copyOfRange(body, nl + 1, body.length);
                                        }
                                        if (body.length > 0) {
                                            synchronized (exportLock) {
                                                if (exportStream == null) throw new Exception("stream-closed");
                                                exportStream.write(body);
                                            }
                                            bytes += body.length;
                                        }
                                        transport = "ble";
                                    }
                                    ok = fails < 3 && bytes > csvHdr.length;
                                    if (!ok && lastErr == null) lastErr = new Exception(rows == 0 ? "no-capture-data" : "ble-export-empty");
                                } else {
                                    BleBridge.HttpResult r = ble.http("GET", path, null, 20000);
                                    if (r != null && r.code == 200) {
                                        synchronized (exportLock) {
                                            if (exportStream == null) throw new Exception("stream-closed");
                                            exportStream.write(r.body);
                                        }
                                        bytes = r.body.length;
                                        ok = bytes > 0;
                                        transport = "ble";
                                    } else lastErr = new Exception(r != null && r.code == 413 ? "payload-too-large-for-ble" : "ble-export-failed");
                                }
                            }
                            closeExportStream();
                            if (!ok || (isCapCsv && bytes <= csvHdr.length)) throw (lastErr != null ? lastErr : new Exception("no-capture-data"));
                            JSONObject o = new JSONObject();
                            o.put("ok", true); o.put("path", saved); o.put("bytes", bytes); o.put("transport", transport);
                            resolveJs(cbId, true, o);
                        } catch (Exception e) {
                            closeExportStream();
                            resolveJs(cbId, true, errObj("download-failed: " + e.getMessage()));
                        }
                    });
                    break;
                }
                case "openExternal": {
                    final String url = args.optString("url", "");
                    mainHandler.post(() -> {
                        try {
                            startActivity(new Intent(Intent.ACTION_VIEW, Uri.parse(url)));
                        } catch (Exception ignored) {
                        }
                    });
                    resolveJs(cbId, true, new JSONObject().put("ok", true));
                    break;
                }
                case "toast": {
                    toast(args.optString("text", ""));
                    resolveJs(cbId, true, new JSONObject().put("ok", true));
                    break;
                }
                default:
                    resolveJs(cbId, true, errObj("unknown-method"));
            }
        } catch (Exception e) {
            resolveJs(cbId, true, errObj(e.getMessage()));
        }
    }

    public class AppJsApi {
        @JavascriptInterface
        public void invoke(String method, String argsJson, int cbId) {
            JSONObject a;
            try {
                a = (argsJson == null || argsJson.isEmpty()) ? new JSONObject() : new JSONObject(argsJson);
            } catch (Exception e) {
                a = new JSONObject();
            }
            final JSONObject fargs = a;
            appIo.execute(() -> handleInvoke(method, fargs, cbId));
        }

        @JavascriptInterface
        public String getUiInfo() {
            return uiUpdater.statusSummary();
        }

        @JavascriptInterface
        public void checkUiUpdate() {
            mainHandler.post(() -> startRemoteUiCheck(true));
        }

        @JavascriptInterface
        public void importUiJson() {
            mainHandler.post(() -> pickJsonFile());
        }
    }

    private static byte[] readFileBytes(File f) throws IOException {
        ByteArrayOutputStream out = new ByteArrayOutputStream((int) Math.min(f.length(), 8 * 1024 * 1024));
        byte[] buf = new byte[16384];
        try (FileInputStream fis = new FileInputStream(f)) {
            int n;
            while ((n = fis.read(buf)) > 0) out.write(buf, 0, n);
        }
        return out.toByteArray();
    }

    private static String sanitizeFileName(String raw) {
        String n = raw == null ? "" : raw.replace('\\', '/');
        int slash = n.lastIndexOf('/');
        if (slash >= 0) n = n.substring(slash + 1);
        n = n.replaceAll("[^A-Za-z0-9._-]", "_");
        if (n.isEmpty()) n = "p4can-export.txt";
        if (n.length() > 120) n = n.substring(n.length() - 120);
        return n;
    }

    private OutputStream openExportStream(String name, String mime) throws Exception {
        synchronized (exportLock) {
        closeExportStream();
        Exception firstErr = null;
        if (Build.VERSION.SDK_INT >= 29) {
            try {
                ContentValues cv = new ContentValues();
                cv.put(MediaStore.MediaColumns.DISPLAY_NAME, name);
                cv.put(MediaStore.MediaColumns.MIME_TYPE, mime);
                cv.put(MediaStore.MediaColumns.RELATIVE_PATH, Environment.DIRECTORY_DOWNLOADS + "/P4CAN-Link");
                Uri uri = getContentResolver().insert(MediaStore.Downloads.EXTERNAL_CONTENT_URI, cv);
                if (uri == null) throw new Exception("mediastore-failed");
                OutputStream os = getContentResolver().openOutputStream(uri, "w");
                if (os == null) throw new Exception("open-output-failed");
                exportPath = "\u4e0b\u8f7d/P4CAN-Link/" + name;
                return os;
            } catch (Exception e) {
                firstErr = e;
            }
        }
        File dir = new File(getExternalFilesDir(Environment.DIRECTORY_DOWNLOADS), "P4CAN-Link");
        if (!dir.exists() && !dir.mkdirs()) throw (firstErr != null ? firstErr : new Exception("mkdir-failed"));
        File out = new File(dir, name);
        exportPath = out.getAbsolutePath();
        return new FileOutputStream(out);
        }
    }

    private void closeExportStream() {
        synchronized (exportLock) {
            if (exportStream != null) {
                try { exportStream.close(); } catch (Exception ignored) {}
                exportStream = null;
            }
        }
    }

    private static long extractJsonLong(String json, String key) {
        if (json == null) return 0L;
        String needle = "\"" + key + "\"";
        int i = json.indexOf(needle);
        if (i < 0) return 0L;
        i = json.indexOf(':', i + needle.length());
        if (i < 0) return 0L;
        int j = i + 1;
        while (j < json.length() && (json.charAt(j) == ' ' || json.charAt(j) == '\t')) j++;
        int k = j;
        while (k < json.length() && (Character.isDigit(json.charAt(k)) || json.charAt(k) == '-')) k++;
        if (k == j) return 0L;
        try { return Long.parseLong(json.substring(j, k)); } catch (Exception e) { return 0L; }
    }

    private static String guessReplyType(String path) {
        if (path == null) return "application/json";
        if (path.contains(".csv")) return "text/csv";
        if (path.contains(".txt")) return "text/plain";
        return "application/json";
    }

    // ── 蓝牙扫描与连接 ──────────────────────────────────────────────────────
    private boolean hasBlePermissions() {
        if (Build.VERSION.SDK_INT >= 31) {
            return checkSelfPermission(Manifest.permission.BLUETOOTH_SCAN) == PackageManager.PERMISSION_GRANTED &&
                    checkSelfPermission(Manifest.permission.BLUETOOTH_CONNECT) == PackageManager.PERMISSION_GRANTED;
        }
        return checkSelfPermission(Manifest.permission.ACCESS_FINE_LOCATION) == PackageManager.PERMISSION_GRANTED;
    }

    private void ensurePermissionsAndScan() {
        if (hasBlePermissions()) {
            autoConnectSaved();
        } else if (Build.VERSION.SDK_INT >= 31) {
            requestPermissions(new String[]{Manifest.permission.BLUETOOTH_SCAN, Manifest.permission.BLUETOOTH_CONNECT}, REQ_PERMISSIONS);
        } else {
            requestPermissions(new String[]{Manifest.permission.ACCESS_FINE_LOCATION}, REQ_PERMISSIONS);
        }
    }

    @Override
    public void onRequestPermissionsResult(int requestCode, String[] permissions, int[] grantResults) {
        super.onRequestPermissionsResult(requestCode, permissions, grantResults);
        if (requestCode == REQ_PERMISSIONS) {
            if (hasBlePermissions()) {
                if (pendingJsScan) {
                    pendingJsScan = false;
                    startJsScan();
                } else {
                    autoConnectSaved();
                }
            } else {
                pendingJsScan = false;
                emitBleState();
                toast("需要蓝牙权限才能连接板子（请在系统设置中授权）");
            }
        }
    }

    @SuppressLint("MissingPermission")
    private void autoConnectSaved() {
        String last = prefs.getString("last_bt_addr", "");
        BluetoothManager bm = (BluetoothManager) getSystemService(Context.BLUETOOTH_SERVICE);
        BluetoothAdapter ad = bm != null ? bm.getAdapter() : null;
        if (ad != null && !ad.isEnabled()) {
            try { startActivity(new Intent(BluetoothAdapter.ACTION_REQUEST_ENABLE)); } catch (Exception ignored) { }
        }
        if (!last.isEmpty() && !bleReady) {
            statusView.setText("正在连接上次设备…");
            ble.connectByAddress(last);
        } else if (!bleReady) {
            // 未保存过设备时不自动连接陌生设备，由 App 界面弹出扫描/连接页
            emitBleState();
        }
    }

    private void onConnectButton() {
        if (bleReady) {
            new AlertDialog.Builder(this)
                    .setTitle("蓝牙连接")
                    .setMessage("当前已通过蓝牙连接板子。可断开连接或重新扫描其他设备。")
                    .setNegativeButton("断开连接", (d, w) -> {
                        userDisconnected = true;
                        ble.disconnect();
                    })
                    .setPositiveButton("扫描其他设备", (d, w) -> {
                        userDisconnected = true;
                        ble.disconnect();
                        showScanDialog();
                    })
                    .setNeutralButton("取消", null)
                    .show();
        } else {
            showScanDialog();
        }
    }

    private void showScanDialog() {
        if (!hasBlePermissions()) {
            ensurePermissionsAndScan();
            return;
        }
        userDisconnected = false;
        foundDevices.clear();
        deviceLabels.clear();
        deviceAddrs.clear();
        scanAdapter = new ArrayAdapter<>(this, android.R.layout.simple_list_item_1, deviceLabels);
        ListView list = new ListView(this);
        list.setAdapter(scanAdapter);
        android.app.AlertDialog dlg = new AlertDialog.Builder(this)
                .setTitle("选择 P4CAN Link 设备")
                .setView(list)
                .setNegativeButton("取消", (d, w) -> ble.stopScan())
                .create();
        list.setOnItemClickListener((parent, view, position, id) -> {
            if (position < 0 || position >= deviceAddrs.size()) return;
            String addr = deviceAddrs.get(position);
            prefs.edit().putString("last_bt_addr", addr).putString("last_bt_name", deviceLabels.get(position).split("\\n")[0].replaceAll("\\s*\\(.*$", "")).apply();
            ble.stopScan();
            dlg.dismiss();
            ble.connectByAddress(addr);
        });
        scanDialog = dlg;
        dlg.setOnDismissListener(d -> ble.stopScan());
        dlg.show();
        ble.startScan((name, address, rssi) -> mainHandler.post(() -> {
            if (foundDevices.put(address, name) == null && scanDialog != null && scanDialog.isShowing()) {
                deviceLabels.add(name + "  (" + rssi + " dBm)\n" + address);
                deviceAddrs.add(address);
                if (scanAdapter != null) scanAdapter.notifyDataSetChanged();
            }
        }));
    }

    // ── BleBridge.Listener（回调已在主线程）─────────────────────────────────
    @Override
    public void onState(String text) {
        lastStateText = text == null ? "" : text;
        statusView.setText(text);
        emitBleState();
    }

    @Override
    public void onReady(String info) {
        bleReady = true;
        userDisconnected = false;
        jsScanning = false;
        bleReconnectFailures = 0;
        lastStateText = "已连接";
        connectBtn.setText("已连接");
        statusView.setText("蓝牙已连接 · " + info);
        emitBleState();
        if (!webViewLoaded) {
            webViewLoaded = true;
            loadLocalDashboard();
        }
    }

    @Override
    public void onDisconnected() {
        bleReady = false;
        lastStateText = "已断开";
        connectBtn.setText("连接");
        statusView.setText("已断开 · 点击「连接」重新连接");
        emitBleState();
        if (!userDisconnected && !otaRunning && bleReconnectFailures < 5) {
            long delayMs = Math.min(24000L, 3000L * (1L << bleReconnectFailures));
            bleReconnectFailures++;
            mainHandler.postDelayed(() -> {
                if (!bleReady && !userDisconnected && !otaRunning && !isFinishing()) autoConnectSaved();
            }, delayMs);
        }
    }

    private void setStatusSafe(String text) {
        mainHandler.post(() -> { if (statusView != null && !isFinishing()) statusView.setText(text); });
    }

    private String resolveOtaWifiHost() {
        String primary = wifiHost();
        if (wifiProbe(primary)) return primary;
        if (!"192.168.4.1".equals(primary) && wifiProbe("192.168.4.1")) return "192.168.4.1";
        try { Thread.sleep(600); } catch (InterruptedException ignored) { }
        if (wifiProbe(primary)) return primary;
        if (!"192.168.4.1".equals(primary) && wifiProbe("192.168.4.1")) return "192.168.4.1";
        return null;
    }

    private String queryOtaStatusDiag(String host) {
        java.net.HttpURLConnection c = null;
        try {
            c = wifiConnectionTo(host, "/api/ota/status", "GET", null, null, 2000, 3000);
            if (c == null || c.getResponseCode() != 200) return "";
            try (InputStream is = c.getInputStream()) {
                java.io.ByteArrayOutputStream bo = new java.io.ByteArrayOutputStream();
                byte[] buf = new byte[1024]; int n;
                while ((n = is.read(buf)) > 0 && bo.size() < 4096) bo.write(buf, 0, n);
                JSONObject o = new JSONObject(new String(bo.toByteArray(), StandardCharsets.UTF_8));
                String err = o.optString("error", "");
                String stg = o.optString("stage", "");
                long rx = o.optLong("receivedBytes", 0);
                if (!err.isEmpty()) return " [板端诊断: " + err + (stg.isEmpty() ? "" : " / 阶段 " + stg) + " / 已收 " + rx + "B]";
            }
        } catch (Throwable ignored) {
        } finally {
            if (c != null) c.disconnect();
        }
        return "";
    }

    private void startFirmwareUpload(byte[] data, String name) {
        otaRunning = true;
        setStatusSafe("OTA 准备中…");
        emitOta("write", 0, data.length);
        new Thread(() -> {
            final String otaHost = resolveOtaWifiHost();
            if (otaHost != null) {
                // 蓝牙与 Wi-Fi 共存状态下，手机端先主动断开 BLE 并静置 450ms，
                // 彻底避免手机与板端 ESP32-C6 的 2.4GHz 单射频 + SDIO 通道争抢导致上传卡死。
                final boolean hadBle = bleReady;
                if (hadBle) {
                    setStatusSafe("暂停蓝牙连接，切换纯净 Wi-Fi 通道…");
                    mainHandler.post(() -> ble.disconnect());
                    try { Thread.sleep(450); } catch (InterruptedException ignored) { }
                }
                try {
                    setStatusSafe("Wi-Fi OTA 上传中（" + otaHost + "）…");
                    final String err = uploadViaHttpAndGetError(otaHost, data);
                    if (err == null) {
                        otaRunning = false;
                        setStatusSafe("OTA 完成，设备重启中");
                        emitOta("wifi", data.length, data.length);
                        emitOtaDone(true, "Wi-Fi 升级完成，板子正在重启");
                        mainHandler.postDelayed(() -> {
                            if (!isFinishing()) {
                                loadLocalDashboard();
                                if (hadBle && !userDisconnected && !bleReady) autoConnectSaved();
                            }
                        }, 11000);
                        return;
                    }
                    otaRunning = false;
                    final String diag = err.contains("传输中断") ? queryOtaStatusDiag(otaHost) : "";
                    final String full = err + diag + (err.contains("maintenance") || err.contains("abort") || err.contains("write") ? "（板子仍在热点上，可直接重试或手动重启恢复 CAN）" : "");
                    setStatusSafe("OTA 失败: " + full);
                    emitOtaDone(false, full);
                    if (hadBle && !userDisconnected) {
                        mainHandler.postDelayed(() -> {
                            if (!isFinishing() && !bleReady && !userDisconnected && !otaRunning) autoConnectSaved();
                        }, 1500);
                    }
                    return;
                } catch (Exception e) {
                    otaRunning = false;
                    final String em = "OTA 异常：" + e.getMessage();
                    setStatusSafe(em);
                    emitOtaDone(false, em);
                    if (hadBle && !userDisconnected) {
                        mainHandler.postDelayed(() -> {
                            if (!isFinishing() && !bleReady && !userDisconnected && !otaRunning) autoConnectSaved();
                        }, 1500);
                    }
                    return;
                }
            }
            if (!bleReady) {
                otaRunning = false;
                emitOtaDone(false, "Wi-Fi 不可达且蓝牙未连接：请先连接板子热点或蓝牙");
                return;
            }
            setStatusSafe("蓝牙 OTA 开始中…");
            ble.otaStart(data, MainActivity.this);
        }, "p4-wifi-ota").start();
    }

    private String uploadViaHttpAndGetError(String host, byte[] data) {
        boolean[] payloadStarted = new boolean[]{false};
        try {
            String head = "--P4CANOTA\r\nContent-Disposition: form-data; name=\"update\"; filename=\"firmware.bin\"\r\nContent-Type: application/octet-stream\r\n\r\n";
            String tail = "\r\n--P4CANOTA--\r\n";
            byte[] h = head.getBytes(StandardCharsets.UTF_8), t = tail.getBytes(StandardCharsets.UTF_8);
            final long total = h.length + data.length + t.length;
            java.net.HttpURLConnection c = wifiConnectionTo(host, "/update", "POST", null, null, 8000, 240000);
            c.setRequestProperty("Content-Type", "multipart/form-data; boundary=P4CANOTA");
            c.setRequestProperty("Connection", "close");
            c.setFixedLengthStreamingMode((int) total);
            c.setDoOutput(true);
            java.io.OutputStream os = c.getOutputStream();
            os.write(h);
            os.flush();
            // 关键优化：按 4KB（ESP32-P4 单 Flash 扇区大小）限速流式发送（每块 6ms），
            // 防止手机全速突发把 ESP-Hosted C6 SDIO 接收队列打爆导致传输中断。
            final int chunk = 4096;
            long written = 0, lastEmit = 0;
            for (int off = 0; off < data.length; off += chunk) {
                int n = Math.min(chunk, data.length - off);
                os.write(data, off, n);
                payloadStarted[0] = true;
                written += n;
                if ((written & 0x3FFF) == 0 || written == data.length) {
                    os.flush();
                }
                if (written - lastEmit >= 32768 || written == data.length) {
                    lastEmit = written;
                    final long fw = written;
                    mainHandler.post(() -> { emitOta("wifi", fw, data.length); statusView.setText("Wi-Fi OTA: " + (fw * 100 / data.length) + "%"); });
                }
                try { Thread.sleep(8); } catch (InterruptedException ignored) { }
            }
            os.write(t);
            os.flush();
            os.close();
            int code = c.getResponseCode();
            String body = "";
            try (InputStream is = code >= 400 ? c.getErrorStream() : c.getInputStream()) {
                if (is != null) {
                    java.io.ByteArrayOutputStream bo = new java.io.ByteArrayOutputStream();
                    byte[] buf = new byte[4096]; int n;
                    while ((n = is.read(buf)) > 0 && bo.size() < 8192) bo.write(buf, 0, n);
                    body = new String(bo.toByteArray(), StandardCharsets.UTF_8);
                }
            } finally {
                c.disconnect();
            }
            try {
                JSONObject o = new JSONObject(body);
                if (code == 200 && o.optBoolean("ok", false)) return null;
                return "Wi-Fi OTA 被板端拒绝：" + o.optString("error", "HTTP " + code) + "（阶段 " + o.optString("stage", "") + "）";
            } catch (Exception e) {
                return "Wi-Fi OTA 响应异常（HTTP " + code + "）";
            }
        } catch (Exception e) {
            return "Wi-Fi OTA 连接失败" + (payloadStarted[0] ? "（传输中断）" : "(0B)") + "：" +
                    (e.getMessage() != null ? e.getMessage() : "网络错误");
        }
    }

    @Override
    public void onOtaProgress(int written, int total) {
        if (total > 0) statusView.setText("蓝牙 OTA: " + (written * 100 / total) + "% (" + written + "/" + total + ")");
        emitOta("write", written, total);
    }

    @Override
    public void onOtaDone(boolean ok, String message) {
        otaRunning = false;
        statusView.setText(ok ? "OTA 完成，设备重启中" : "OTA 失败: " + message);
        if (otaFromJs) {
            otaFromJs = false;
            emitOtaDone(ok, message);
            if (ok) {
                ble.disconnect();
                mainHandler.postDelayed(() -> { if (!isFinishing()) autoConnectSaved(); }, 12000);
            }
            return;
        }
        emitOtaDone(ok, message);
        new AlertDialog.Builder(this)
                .setTitle(ok ? "固件升级完成" : "固件升级失败")
                .setMessage(ok ? "板子正在重启，稍后将自动重连蓝牙。" : message)
                .setPositiveButton("好", (d, w) -> {
                    if (ok) {
                        ble.disconnect();
                        mainHandler.postDelayed(() -> {
                            if (!isFinishing()) autoConnectSaved();
                        }, 12000);
                    }
                })
                .show();
    }

    // ── 固件升级（蓝牙 OTA）────────────────────────────────────────────────
    private void onOtaButton() {
        if (otaRunning) {
            toast("固件升级正在进行中");
            return;
        }
        toast("正在检测板子连接…");
        new Thread(() -> {
            final boolean canNet = bleReady || wifiProbe(wifiHost());
            mainHandler.post(() -> {
                if (!canNet) {
                    toast("请先连接板子 Wi-Fi 热点或蓝牙再升级固件");
                    showScanDialog();
                    return;
                }
                Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
                intent.addCategory(Intent.CATEGORY_OPENABLE);
                intent.setType("*/*");
                startActivityForResult(intent, REQ_OTA_FILE);
            });
        }, "p4-ota-precheck").start();
    }

    private void handlePickedFirmware(Uri uri) {
        try {
            InputStream in = getContentResolver().openInputStream(uri);
            byte[] data = readAllBytes(in, 16 * 1024 * 1024);
            if (data.length < 4096) {
                toast("固件文件太小，不是有效的固件 .bin");
                return;
            }
            // ESP32 固件镜像首字节固定为 0xE9（镜像头魔数）
            if ((data[0] & 0xFF) != 0xE9) {
                toast("首字节不是 0xE9，请确认选择的是 OTA 固件 .bin（非 merged 整包）");
                return;
            }
            if (data.length > 5 * 1024 * 1024) {
                toast("固件超过 5MB，看起来是 merged 整包；蓝牙 OTA 请选择 OTA .bin");
                return;
            }
            new AlertDialog.Builder(this)
                    .setTitle("固件升级")
                    .setMessage("固件大小: " + data.length + " 字节\n\n" +
                            "1. 自动优先使用 Wi-Fi 直连刷写，失败回退蓝牙。\n" +
                            "2. 确认固件匹配板载无线模块（P4+C6 选 C6 固件）。\n" +
                            "3. 刷写期间保持手机亮屏、靠近板子；完成后板子自动重启。\n\n开始升级？")
                    .setNegativeButton("取消", null)
                    .setPositiveButton("开始升级", (d, w) -> startFirmwareUpload(data, "local-ota.bin"))
                    .show();
        } catch (Exception e) {
            toast("读取固件失败: " + e.getMessage());
        }
    }

    // ── 界面 JSON 更新 ─────────────────────────────────────────────────────
    private void showUiMenu() {
        String[] items = {
                "检查远程 JSON 界面更新",
                "从本地文件导入 JSON 界面",
                "设置界面更新地址 / Token",
                "查看当前界面版本",
                "恢复出厂内置界面",
                "刷新页面",
        };
        new AlertDialog.Builder(this)
                .setTitle("界面与 App 设置")
                .setItems(items, (d, which) -> {
                    switch (which) {
                        case 0: startRemoteUiCheck(true); break;
                        case 1: pickJsonFile(); break;
                        case 2: showUpdateUrlDialog(); break;
                        case 3: toast(uiUpdater.statusSummary()); break;
                        case 4:
                            new AlertDialog.Builder(this)
                                    .setTitle("恢复内置界面")
                                    .setMessage("将删除已下载/导入的 JSON 界面，恢复 App 安装包内置的页面。确定？")
                                    .setNegativeButton("取消", null)
                                    .setPositiveButton("恢复", (dd, ww) -> {
                                        uiUpdater.reset();
                                        loadLocalDashboard();
                                        toast("已恢复内置界面");
                                    })
                                    .show();
                            break;
                        case 5: loadLocalDashboard(); break;
                    }
                })
                .show();
    }

    private List<String> uiUpdateSourceList() {
        List<String> urls = new ArrayList<>();
        String custom = prefs.getString("ui_update_url", "");
        if (custom != null && !custom.trim().isEmpty()) urls.add(custom.trim());
        for (String u : UI_UPDATE_FALLBACK_URLS) {
            if (!urls.contains(u)) urls.add(u);
        }
        return urls;
    }

    private void startRemoteUiCheck(boolean manual) {
        long ts = System.currentTimeMillis();
        List<String> urls = new ArrayList<>();
        for (String base : uiUpdateSourceList()) {
            urls.add(base + (base.contains("?") ? "&" : "?") + "_t=" + ts);
        }
        String token = prefs.getString("github_token", "");
        statusView.setText("正在检查界面更新…");
        uiUpdater.fetchRemote(urls, token, (bundle, error) -> {
            statusView.setText(bleReady ? "蓝牙已连接" : "未连接");
            if (error != null) {
                if (manual) {
                    new AlertDialog.Builder(this)
                            .setTitle("界面更新检查失败")
                            .setMessage(error.getMessage() + "\n\n也可以从 GitHub 下载 p4-ui-update.json 到手机后，选择「从本地文件导入 JSON 界面」。")
                            .setPositiveButton("好", null)
                            .show();
                }
                return;
            }
            int curVer = uiUpdater.currentMeta().optInt("version", 1);
            if (bundle.version <= curVer) {
                new AlertDialog.Builder(this)
                        .setTitle("当前界面已是最新")
                        .setMessage("服务器版本: v" + bundle.version + "，当前界面: v" + curVer + "\n\n如需强制重新应用该 JSON，可点击下方按钮。")
                        .setNegativeButton("关闭", null)
                        .setPositiveButton("强制重新应用", (d, w) -> applyUiBundleAndReload(bundle, "remote-url"))
                        .show();
                return;
            }
            new AlertDialog.Builder(this)
                    .setTitle("发现新界面 v" + bundle.version)
                    .setMessage((bundle.logTitle.isEmpty() ? "" : bundle.logTitle + "\n\n") +
                            "当前界面版本: v" + curVer + "\n更新内容将通过 JSON 下发，无需重新安装 App。")
                    .setNegativeButton("暂不", null)
                    .setPositiveButton("立即更新", (d, w) -> applyUiBundleAndReload(bundle, "remote-multi"))
                    .show();
        });
    }

    private void applyUiBundleAndReload(UiUpdater.UiBundle bundle, String sourceLabel) {
        try {
            uiUpdater.applyBundle(bundle, sourceLabel);
            toast("界面已更新到 v" + bundle.version);
            loadLocalDashboard();
        } catch (Exception e) {
            toast("保存界面失败: " + e.getMessage());
        }
    }

    private void showUpdateUrlDialog() {
        LinearLayout box = new LinearLayout(this);
        box.setOrientation(LinearLayout.VERTICAL);
        int pad = dp(16);
        box.setPadding(pad, dp(8), pad, 0);

        final EditText urlEdit = new EditText(this);
        urlEdit.setHint("p4-ui-update.json 下载地址 (URL)");
        urlEdit.setInputType(InputType.TYPE_TEXT_VARIATION_URI);
        urlEdit.setText(prefs.getString("ui_update_url", DEFAULT_UPDATE_URL));
        urlEdit.setSingleLine(true);
        box.addView(urlEdit);

        final EditText tokenEdit = new EditText(this);
        tokenEdit.setHint("GitHub Token（私有仓库下载必填，可留空）");
        tokenEdit.setInputType(InputType.TYPE_CLASS_TEXT | InputType.TYPE_TEXT_VARIATION_PASSWORD);
        tokenEdit.setText(prefs.getString("github_token", ""));
        tokenEdit.setSingleLine(true);
        box.addView(tokenEdit);

        new AlertDialog.Builder(this)
                .setTitle("JSON 界面更新源设置")
                .setMessage("留空则使用内置多源自动回退（GitHub Raw → jsDelivr CDN → Release）。\n亦可填写自定义 JSON 地址，或直接用「本地文件导入」。")
                .setView(box)
                .setNegativeButton("取消", null)
                .setPositiveButton("保存", (d, w) -> {
                    prefs.edit()
                            .putString("ui_update_url", urlEdit.getText().toString().trim())
                            .putString("github_token", tokenEdit.getText().toString().trim())
                            .apply();
                    toast("已保存更新设置");
                })
                .show();
    }

    private void pickJsonFile() {
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        startActivityForResult(intent, REQ_JSON_FILE);
    }

    private void handlePickedJson(Uri uri) {
        new Thread(() -> {
            try {
                InputStream in = getContentResolver().openInputStream(uri);
                byte[] data = readAllBytes(in, 32 * 1024 * 1024);
                final UiUpdater.UiBundle bundle = UiUpdater.parseAndValidate(data);
                mainHandler.post(() -> new AlertDialog.Builder(this)
                        .setTitle("导入 JSON 界面")
                        .setMessage("版本: v" + bundle.version + " (最低壳版本 " + bundle.minShell + ")\n" +
                                (bundle.logTitle.isEmpty() ? "" : "说明: " + bundle.logTitle + "\n") +
                                "大小: " + bundle.htmlBytes.length + " 字节\n\n立即应用并刷新界面？")
                        .setNegativeButton("取消", null)
                        .setPositiveButton("立即应用", (d, w) -> applyUiBundleAndReload(bundle, "local-import"))
                        .show());
            } catch (Exception e) {
                mainHandler.post(() -> new AlertDialog.Builder(this)
                        .setTitle("JSON 导入失败")
                        .setMessage(e.getMessage())
                        .setPositiveButton("好", null)
                        .show());
            }
        }, "p4-json-import").start();
    }

    @Override
    protected void onActivityResult(int requestCode, int resultCode, Intent data) {
        super.onActivityResult(requestCode, resultCode, data);
        if (resultCode != RESULT_OK || data == null || data.getData() == null) return;
        Uri uri = data.getData();
        if (requestCode == REQ_OTA_FILE) handlePickedFirmware(uri);
        else if (requestCode == REQ_JSON_FILE) handlePickedJson(uri);
    }

    // ── 工具 ────────────────────────────────────────────────────────────────
    private String readAsset(String name) {
        return new String(readAssetBytes(name), StandardCharsets.UTF_8);
    }

    private byte[] readAssetBytes(String name) {
        try {
            return readAllBytes(getAssets().open(name), 32 * 1024 * 1024);
        } catch (Exception e) {
            return new byte[0];
        }
    }

    private static byte[] readAllBytes(InputStream in, int maxSize) throws Exception {
        if (in == null) throw new Exception("无法打开文件");
        try {
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            byte[] buf = new byte[16384];
            int n;
            int total = 0;
            while ((n = in.read(buf)) != -1) {
                total += n;
                if (total > maxSize) throw new Exception("文件超过大小限制");
                bos.write(buf, 0, n);
            }
            return bos.toByteArray();
        } finally {
            try { in.close(); } catch (Exception ignored) { }
        }
    }

    private void toast(String s) {
        mainHandler.post(() -> Toast.makeText(this, s, Toast.LENGTH_LONG).show());
    }

    @Override
    protected void onDestroy() {
        ble.stopScan();
        ble.disconnect();
        bleIo.shutdownNow();
        appIo.shutdownNow();
        super.onDestroy();
    }
}
