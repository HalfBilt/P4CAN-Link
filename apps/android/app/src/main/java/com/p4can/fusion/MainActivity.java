package com.p4can.fusion;

import android.Manifest;
import android.annotation.SuppressLint;
import android.app.AlertDialog;
import android.bluetooth.BluetoothAdapter;
import android.bluetooth.BluetoothManager;
import android.content.Context;
import android.content.Intent;
import android.content.SharedPreferences;
import android.content.pm.PackageManager;
import android.graphics.Color;
import android.graphics.drawable.GradientDrawable;
import android.net.Uri;
import android.os.Build;
import android.os.Bundle;
import android.os.Handler;
import android.os.Looper;
import android.provider.Settings;
import android.text.InputType;
import android.util.Base64;
import android.view.Gravity;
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
import java.io.InputStream;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.HashMap;
import java.util.LinkedHashMap;
import java.util.List;
import java.util.Map;
import java.util.concurrent.ExecutorService;
import java.util.concurrent.Executors;

/**
 * P4CAN-Fusion 安卓原生壳（参考 P4can-No-Reboot 的「WebView 壳 + JSON 界面更新」方案）：
 * - 本地加载内置或 JSON 更新后的完整仪表盘页面，秒开无需经蓝牙下载页面；
 * - 页面内的 /api/* 请求由 ble-shim.js 经 PCAN GATT 蓝牙隧道转发到板子本机 Web 服务；
 * - 支持远程/本地 p4-ui-update.json 界面热更新与蓝牙 OTA 固件升级。
 */
public class MainActivity extends android.app.Activity implements BleBridge.Listener {

    private static final String LOCAL_HOST = "p4ble.local";
    private static final String DEFAULT_UPDATE_URL =
            "https://raw.githubusercontent.com/HalfBilt/P4CAN-Fusion/main/p4-ui-update.json";
    private static final int REQ_PERMISSIONS = 1001;
    private static final int REQ_OTA_FILE = 1002;
    private static final int REQ_JSON_FILE = 1003;

    private final Handler mainHandler = new Handler(Looper.getMainLooper());
    private final ExecutorService bleIo = Executors.newSingleThreadExecutor();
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
    private volatile boolean bleReady = false;
    private volatile boolean userDisconnected = false;
    private volatile boolean otaRunning = false;

    @Override
    protected void onCreate(Bundle savedInstanceState) {
        super.onCreate(savedInstanceState);
        prefs = getSharedPreferences("p4fusion", Context.MODE_PRIVATE);
        uiUpdater = new UiUpdater(this);
        ble = new BleBridge(this, this);
        shimJs = readAsset("ble-shim.js");
        buildUi();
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

        root.addView(bar, new LinearLayout.LayoutParams(ViewGroup.LayoutParams.MATCH_PARENT, dp(48)));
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
                // 2. 字体走本地 assets，无需蓝牙传输
                if (path.startsWith("/fonts/")) {
                    String asset = "fonts/" + path.substring("/fonts/".length());
                    try {
                        byte[] data = readAssetBytes(asset);
                        return new WebResourceResponse("font/woff2", null, 200, "OK",
                                headers("public, max-age=86400"), new ByteArrayInputStream(data));
                    } catch (Exception ignored) {
                    }
                }
                // 3. 兜底：少数未经 fetch 的本地请求（如下载 CSV、图片）直接同步走蓝牙 HTTP 隧道
                if (path.startsWith("/api/")) {
                    if (!bleReady) {
                        return jsonBytes(503, "{\"ok\":false,\"error\":\"ble-not-connected\"}");
                    }
                    try {
                        BleBridge.HttpResult r = ble.http(request.getMethod(), pathAndQuery, null, 20000);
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
                "window.P4BLE={" +
                "request:function(id,m,p,b,c){window.P4BLENative.request(id,m,p,b||'',c||'');}," +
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
                if (bleReady && path != null && path.startsWith("/")) {
                    BleBridge.HttpResult r = ble.http(method, path, body == null || body.isEmpty() ? null : body, 22000);
                    if (r != null) {
                        code = r.code;
                        bytes = r.body;
                    } else {
                        code = 504;
                    }
                } else {
                    code = 503;
                    bytes = "{\"ok\":false,\"error\":\"ble-not-connected\"}".getBytes(StandardCharsets.UTF_8);
                }
                final String js = "window.__p4bleResolve && window.__p4bleResolve(" + id + "," + code + ",'" +
                        Base64.encodeToString(bytes, Base64.NO_WRAP) + "','" + replyCt + "');";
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

    public class AppJsApi {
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
            if (hasBlePermissions()) autoConnectSaved();
            else toast("需要蓝牙权限才能连接板子（请在系统设置中授权）");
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
            // 未保存过设备时自动扫第一个广播 PCAN 服务的设备
            ble.startScan((name, address, rssi) -> mainHandler.post(() -> {
                if (!bleReady && !userDisconnected) {
                    ble.stopScan();
                    prefs.edit().putString("last_bt_addr", address).apply();
                    ble.connectByAddress(address);
                }
            }));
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
                .setTitle("选择 P4CAN-Fusion 设备")
                .setView(list)
                .setNegativeButton("取消", (d, w) -> ble.stopScan())
                .create();
        list.setOnItemClickListener((parent, view, position, id) -> {
            if (position < 0 || position >= deviceAddrs.size()) return;
            String addr = deviceAddrs.get(position);
            prefs.edit().putString("last_bt_addr", addr).apply();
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
        statusView.setText(text);
    }

    @Override
    public void onReady(String info) {
        bleReady = true;
        userDisconnected = false;
        connectBtn.setText("已连接");
        statusView.setText("蓝牙已连接 · " + info);
        loadLocalDashboard();
    }

    @Override
    public void onDisconnected() {
        bleReady = false;
        connectBtn.setText("连接");
        statusView.setText("已断开 · 点击「连接」重新连接");
        if (!userDisconnected && !otaRunning) {
            mainHandler.postDelayed(() -> {
                if (!bleReady && !userDisconnected && !isFinishing()) autoConnectSaved();
            }, 2500);
        }
    }

    @Override
    public void onOtaProgress(int written, int total) {
        if (total > 0) statusView.setText("蓝牙 OTA: " + (written * 100 / total) + "% (" + written + "/" + total + ")");
    }

    @Override
    public void onOtaDone(boolean ok, String message) {
        otaRunning = false;
        statusView.setText(ok ? "OTA 完成，设备重启中" : "OTA 失败: " + message);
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
        if (!bleReady) {
            toast("请先连接蓝牙再升级固件");
            showScanDialog();
            return;
        }
        if (otaRunning) {
            toast("固件升级正在进行中");
            return;
        }
        Intent intent = new Intent(Intent.ACTION_OPEN_DOCUMENT);
        intent.addCategory(Intent.CATEGORY_OPENABLE);
        intent.setType("*/*");
        startActivityForResult(intent, REQ_OTA_FILE);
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
            new AlertDialog.Builder(this)
                    .setTitle("蓝牙刷写固件")
                    .setMessage("固件大小: " + data.length + " 字节\n\n" +
                            "注意：\n1. 请确认固件对应板载无线模块（P4+C6 请选 C6 版本）。\n" +
                            "2. 刷写约需数分钟，请保持手机亮屏并靠近板子。\n" +
                            "3. 完成后板子自动重启，配置保留。\n\n开始升级？")
                    .setNegativeButton("取消", null)
                    .setPositiveButton("开始升级", (d, w) -> {
                        otaRunning = true;
                        statusView.setText("OTA 开始中…");
                        ble.otaStart(data, MainActivity.this);
                    })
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

    private void startRemoteUiCheck(boolean manual) {
        String url = prefs.getString("ui_update_url", DEFAULT_UPDATE_URL);
        String token = prefs.getString("github_token", "");
        statusView.setText("正在检查界面更新…");
        uiUpdater.fetchRemote(url, token, (bundle, error) -> {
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
                    .setPositiveButton("立即更新", (d, w) -> applyUiBundleAndReload(bundle, "remote:" + url))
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
                .setMessage("支持 raw.githubusercontent.com 链接或 Releases 下载链接。\n私有仓库建议直接下载 JSON 文件后用「本地文件导入」，完全免配置。")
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
        super.onDestroy();
    }
}
