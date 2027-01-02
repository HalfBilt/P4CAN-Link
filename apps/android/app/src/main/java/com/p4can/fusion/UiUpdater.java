package com.p4can.fusion;

import android.content.Context;
import android.os.Handler;
import android.os.Looper;
import android.util.Base64;

import org.json.JSONArray;
import org.json.JSONObject;

import java.io.ByteArrayOutputStream;
import java.io.File;
import java.io.FileInputStream;
import java.io.FileOutputStream;
import java.io.IOException;
import java.io.InputStream;
import java.net.HttpURLConnection;
import java.net.URL;
import java.nio.charset.StandardCharsets;
import java.security.MessageDigest;
import java.util.ArrayList;
import java.util.List;
import java.util.Locale;

/**
 * JSON 界面热更新管理器（参考 P4can-No-Reboot 的「壳 + JSON 页面更新」思路）：
 * - 内置 assets/index.html 作为出厂界面；
 * - 远程下载或本地导入 p4-ui-update.json（含 version / minShell / logTitle / html(base64) / sha256）；
 * - 校验 minShell 与 sha256 后落盘到 files/ui-update.html，后续启动直接加载该文件；
 * - 随时可以「恢复内置界面」。
 */
public class UiUpdater {
    public static final int SHELL_VERSION = 26;
    public static final int BUILTIN_UI_VERSION = 30500;

    public interface FetchCallback {
        void onResult(UiBundle bundle, Exception error);
    }

    public static class UiBundle {
        public int version;
        public int minShell;
        public String logTitle = "";
        public byte[] htmlBytes;
        public String sha256 = "";

        public String htmlString() {
            return new String(htmlBytes, StandardCharsets.UTF_8);
        }
    }

    private final Context context;
    private final Handler main = new Handler(Looper.getMainLooper());
    private final File htmlFile;
    private final File metaFile;
    private String cachedHtml;
    private JSONObject cachedMeta;

    public UiUpdater(Context context) {
        this.context = context.getApplicationContext();
        this.htmlFile = new File(this.context.getFilesDir(), "ui-update.html");
        this.metaFile = new File(this.context.getFilesDir(), "ui-update-meta.json");
    }

    public synchronized String loadHtml() {
        if (cachedHtml != null) return cachedHtml;
        if (htmlFile.isFile()) {
            try {
                JSONObject meta = readJsonFile(metaFile);
                int ver = meta != null ? meta.optInt("version", 0) : 0;
                if (ver >= BUILTIN_UI_VERSION) {
                    byte[] data = readFile(htmlFile, 32 * 1024 * 1024);
                    cachedHtml = new String(data, StandardCharsets.UTF_8);
                    cachedMeta = meta;
                    return cachedHtml;
                }
                htmlFile.delete();
                metaFile.delete();
            } catch (Exception ignored) {
            }
        }
        cachedHtml = readAsset("index.html");
        cachedMeta = null;
        return cachedHtml;
    }

    public synchronized String statusSummary() {
        JSONObject m = currentMeta();
        boolean custom = htmlFile.isFile();
        try {
            String log = m.optString("logTitle", "");
            if (log.isEmpty()) log = custom ? "已应用 JSON 界面" : "出厂内置界面";
            return "当前界面版本: v" + m.optInt("version", 1) + (custom ? " (JSON 更新)" : " (内置)") +
                    "\nShell 原生壳版本: " + SHELL_VERSION +
                    (log.isEmpty() ? "" : "\n说明: " + log);
        } catch (Exception e) {
            return "当前界面版本: v1 (内置)\nShell 原生壳版本: " + SHELL_VERSION;
        }
    }

    public synchronized JSONObject currentMeta() {
        loadHtml();
        if (cachedMeta != null) return cachedMeta;
        JSONObject m = new JSONObject();
        try {
            m.put("version", BUILTIN_UI_VERSION);
            m.put("logTitle", "内置默认界面");
        } catch (Exception ignored) {
        }
        return m;
    }

    public synchronized void applyBundle(UiBundle bundle, String sourceLabel) throws IOException {
        File tmp = new File(htmlFile.getParent(), "ui-update.html.tmp");
        FileOutputStream fos = new FileOutputStream(tmp);
        try {
            fos.write(bundle.htmlBytes);
            fos.flush();
            fos.getFD().sync();
        } finally {
            fos.close();
        }
        if (htmlFile.exists() && !htmlFile.delete()) {
            throw new IOException("无法替换旧界面文件");
        }
        if (!tmp.renameTo(htmlFile)) {
            throw new IOException("界面文件重命名失败");
        }

        JSONObject meta = new JSONObject();
        try {
            meta.put("version", bundle.version);
            meta.put("minShell", bundle.minShell);
            meta.put("logTitle", bundle.logTitle);
            meta.put("sha256", sha256Hex(bundle.htmlBytes));
            meta.put("source", sourceLabel);
            meta.put("updatedAt", System.currentTimeMillis());
        } catch (Exception ignored) {
        }
        writeFile(metaFile, meta.toString().getBytes(StandardCharsets.UTF_8));
        cachedHtml = bundle.htmlString();
        cachedMeta = meta;
    }

    public synchronized boolean reset() {
        cachedHtml = null;
        cachedMeta = null;
        boolean ok = true;
        if (htmlFile.exists()) ok &= htmlFile.delete();
        if (metaFile.exists()) ok &= metaFile.delete();
        return ok;
    }

    public static UiBundle parseAndValidate(byte[] jsonBytes) throws Exception {
        String text = new String(jsonBytes, StandardCharsets.UTF_8);
        JSONObject obj = new JSONObject(text);
        // 兼容外层包裹 {payload: base64(json)} 的形式
        if (!obj.has("html") && obj.has("payload")) {
            byte[] inner = Base64.decode(obj.getString("payload"), Base64.DEFAULT);
            obj = new JSONObject(new String(inner, StandardCharsets.UTF_8));
        }
        UiBundle b = new UiBundle();
        b.version = obj.optInt("version", 0);
        b.minShell = obj.optInt("minShell", 1);
        b.logTitle = obj.optString("logTitle", "");
        String b64 = obj.optString("html", "");
        String expectedSha = obj.optString("sha256", "").trim().toLowerCase(Locale.US);

        if (b.version <= 0) throw new Exception("JSON 中 version 无效");
        if (b.minShell > SHELL_VERSION) {
            throw new Exception("该界面需要更高版本的原生 App (minShell=" + b.minShell + "，当前壳=" + SHELL_VERSION + ")，请先升级 App");
        }
        if (b64.isEmpty()) throw new Exception("JSON 中缺少 html 字段");

        // Base64 MIME 容错（忽略换行）
        b.htmlBytes = Base64.decode(b64, Base64.DEFAULT);
        if (b.htmlBytes.length < 2000) throw new Exception("html 内容过小，不像有效页面");

        String actualSha = sha256Hex(b.htmlBytes);
        if (!expectedSha.isEmpty() && !expectedSha.equals(actualSha)) {
            throw new Exception("SHA-256 校验失败，文件可能已损坏或被修改");
        }
        String headProbe = b.htmlString().toLowerCase(Locale.US);
        if (!headProbe.contains("<html") && !headProbe.contains("<head") && !headProbe.contains("<!doctype")) {
            throw new Exception("解码后的内容不是有效的 HTML 页面");
        }
        b.sha256 = actualSha;
        return b;
    }

    public void fetchRemote(final String url, final String token, final FetchCallback cb) {
        List<String> urls = new ArrayList<>();
        urls.add(url);
        fetchRemote(urls, token, cb);
    }

    /** 依次尝试多个更新源，任一成功即返回；全部失败时抛出最后一个错误。 */
    public void fetchRemote(final List<String> urls, final String token, final FetchCallback cb) {
        new Thread(() -> {
            UiBundle result = null;
            Exception err = null;
            for (String url : urls) {
                if (url == null || url.trim().isEmpty()) continue;
                try {
                    byte[] data = downloadUiJson(url.trim(), token);
                    result = parseAndValidate(data);
                    err = null;
                    break;
                } catch (Exception e) {
                    err = e;
                }
            }
            if (result == null && err == null) err = new Exception("没有可用的界面更新源");
            final UiBundle fr = result;
            final Exception fe = err;
            main.post(() -> cb.onResult(fr, fe));
        }, "p4-ui-fetch").start();
    }

    private byte[] downloadUiJson(String urlStr, String token) throws Exception {
        // 若给的是 GitHub Release 下载链接且带 Token（私有仓库），自动改走 GitHub Assets API 下载
        if (token != null && !token.trim().isEmpty() && urlStr.startsWith("https://github.com/")) {
            String assetApiUrl = resolveReleaseAssetApiUrl(urlStr, token.trim());
            if (assetApiUrl != null) {
                return httpGetBytes(assetApiUrl, token.trim(), "application/octet-stream");
            }
        }
        return httpGetBytes(urlStr, (token == null ? "" : token.trim()), "application/json");
    }

    private String resolveReleaseAssetApiUrl(String urlStr, String token) {
        try {
            // https://github.com/<owner>/<repo>/releases/latest/download/<asset>
            // 或 https://github.com/<owner>/<repo>/releases/download/<tag>/<asset>
            URL u = new URL(urlStr);
            String[] parts = u.getPath().split("/");
            // ["", owner, repo, "releases", ...]
            if (parts.length < 5 || !"releases".equals(parts[3])) return null;
            String owner = parts[1];
            String repo = parts[2];
            String apiRelease;
            if (parts.length >= 6 && "latest".equals(parts[4])) {
                apiRelease = "https://api.github.com/repos/" + owner + "/" + repo + "/releases/latest";
            } else if (parts.length >= 7) {
                apiRelease = "https://api.github.com/repos/" + owner + "/" + repo + "/releases/tags/" + parts[5];
            } else {
                return null;
            }
            String assetName = parts[parts.length - 1];
            byte[] metaBytes = httpGetBytes(apiRelease, token, "application/vnd.github+json");
            JSONObject rel = new JSONObject(new String(metaBytes, StandardCharsets.UTF_8));
            JSONArray assets = rel.optJSONArray("assets");
            if (assets != null) {
                for (int i = 0; i < assets.length(); i++) {
                    JSONObject a = assets.optJSONObject(i);
                    if (a != null && assetName.equals(a.optString("name"))) {
                        return a.optString("url");
                    }
                }
            }
        } catch (Exception ignored) {
        }
        return null;
    }

    private byte[] httpGetBytes(String startUrl, String token, String accept) throws Exception {
        String current = startUrl;
        for (int hop = 0; hop < 6; hop++) {
            URL u = new URL(current);
            HttpURLConnection conn = (HttpURLConnection) u.openConnection();
            conn.setInstanceFollowRedirects(false);
            conn.setConnectTimeout(8000);
            conn.setReadTimeout(25000);
            conn.setRequestProperty("User-Agent", "P4CAN-Link-App/" + SHELL_VERSION);
            conn.setRequestProperty("Cache-Control", "no-cache");
            if (accept != null) conn.setRequestProperty("Accept", accept);
            boolean githubHost = u.getHost() != null &&
                    (u.getHost().endsWith("github.com") || u.getHost().endsWith("githubusercontent.com"));
            if (token != null && !token.isEmpty() && githubHost) {
                conn.setRequestProperty("Authorization", "Bearer " + token);
            }
            int code = conn.getResponseCode();
            if (code == 301 || code == 302 || code == 303 || code == 307 || code == 308) {
                String loc = conn.getHeaderField("Location");
                conn.disconnect();
                if (loc == null) throw new Exception("下载重定向缺少 Location");
                current = new URL(u, loc).toString();
                continue;
            }
            InputStream in = code >= 200 && code < 300 ? conn.getInputStream() : conn.getErrorStream();
            byte[] body = in == null ? new byte[0] : readStream(in, 32 * 1024 * 1024);
            conn.disconnect();
            if (code < 200 || code >= 300) {
                String hint = code == 404 ? "（请检查网络连接，或改用本地 JSON 文件导入）" : "";
                throw new Exception("HTTP " + code + hint);
            }
            return body;
        }
        throw new Exception("下载重定向次数过多");
    }

    private String readAsset(String name) {
        try {
            InputStream in = context.getAssets().open(name);
            return new String(readStream(in, 32 * 1024 * 1024), StandardCharsets.UTF_8);
        } catch (IOException e) {
            throw new RuntimeException("内置 index.html 读取失败: " + e.getMessage());
        }
    }

    private static byte[] readFile(File f, int limit) throws IOException {
        InputStream in = new FileInputStream(f);
        try {
            return readStream(in, limit);
        } finally {
            in.close();
        }
    }

    private static JSONObject readJsonFile(File f) {
        if (!f.isFile()) return null;
        try {
            return new JSONObject(new String(readFile(f, 1024 * 1024), StandardCharsets.UTF_8));
        } catch (Exception e) {
            return null;
        }
    }

    private static void writeFile(File f, byte[] data) throws IOException {
        FileOutputStream out = new FileOutputStream(f);
        try {
            out.write(data);
            out.flush();
        } finally {
            out.close();
        }
    }

    private static byte[] readStream(InputStream in, int limit) throws IOException {
        try {
            ByteArrayOutputStream bos = new ByteArrayOutputStream();
            byte[] buf = new byte[16384];
            int n;
            int total = 0;
            while ((n = in.read(buf)) != -1) {
                total += n;
                if (total > limit) throw new IOException("文件过大");
                bos.write(buf, 0, n);
            }
            return bos.toByteArray();
        } finally {
            try { in.close(); } catch (Exception ignored) { }
        }
    }

    public static String sha256Hex(byte[] data) throws Exception {
        MessageDigest md = MessageDigest.getInstance("SHA-256");
        byte[] dig = md.digest(data);
        StringBuilder sb = new StringBuilder(dig.length * 2);
        for (byte b : dig) sb.append(String.format(Locale.US, "%02x", b));
        return sb.toString();
    }
}
