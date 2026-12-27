#!/usr/bin/env python3
"""Regenerate README preview screenshots in docs/img/ using Edge/Chrome headless + CDP.

Zero third-party Python dependencies (uses stdlib http.server + minimal RFC6455 CDP client).
Run from repo root on Windows:
    python tools/update_readme_screenshots.py
Optional dark-mode preview set (writes docs/img/*-dark.jpg):
    python tools/update_readme_screenshots.py --dark
"""
from __future__ import annotations

import argparse
import base64
import hashlib
import http.server
import json
import os
import shutil
import socket
import struct
import subprocess
import tempfile
import threading
import time
import urllib.parse
import urllib.request
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT_DIR = ROOT / "docs" / "img"
LOOPBACK = "127.0.0.1"


def find_browser() -> str:
    candidates = [
        shutil.which("msedge"),
        shutil.which("chrome"),
        shutil.which("chromium"),
        r"C:\Program Files (x86)\Microsoft\Edge\Application\msedge.exe",
        r"C:\Program Files\Microsoft\Edge\Application\msedge.exe",
        r"C:\Program Files\Google\Chrome\Application\chrome.exe",
        r"C:\Program Files (x86)\Google\Chrome\Application\chrome.exe",
    ]
    for path in candidates:
        if path and Path(path).is_file():
            return path
    raise SystemExit("未找到 Microsoft Edge 或 Google Chrome，请安装后重试。")


def free_port() -> int:
    with socket.socket(socket.AF_INET, socket.SOCK_STREAM) as s:
        s.bind((LOOPBACK, 0))
        return s.getsockname()[1]


def build_local_url(port: int, path: str, query: str = "") -> str:
    return urllib.parse.urlunsplit(("http", f"{LOOPBACK}:{port}", path, query, ""))


class MinimalCDP:
    """Minimal stdlib RFC6455 WebSocket client for Chrome/Edge DevTools Protocol."""

    def __init__(self, ws_url: str):
        parsed = urllib.parse.urlsplit(ws_url)
        host = parsed.hostname or LOOPBACK
        port = parsed.port or 9222
        path = parsed.path or "/"
        if parsed.query:
            path = f"{path}?{parsed.query}"
        self.sock = socket.create_connection((host, port), timeout=15)
        key = base64.b64encode(os.urandom(16)).decode("ascii")
        req = (
            f"GET {path} HTTP/1.1\r\n"
            f"Host: {host}:{port}\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            f"Sec-WebSocket-Key: {key}\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n"
        )
        self.sock.sendall(req.encode("ascii"))
        buf = b""
        while b"\r\n\r\n" not in buf:
            chunk = self.sock.recv(4096)
            if not chunk:
                raise RuntimeError("CDP handshake closed")
            buf += chunk
        accept = base64.b64encode(
            hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()
        ).decode("ascii")
        if accept.encode() not in buf:
            raise RuntimeError("CDP WebSocket handshake failed")
        self._buf = buf.split(b"\r\n\r\n", 1)[1]
        self._id = 0

    def _read_exact(self, n: int) -> bytes:
        while len(self._buf) < n:
            chunk = self.sock.recv(65536)
            if not chunk:
                raise RuntimeError("CDP connection closed")
            self._buf += chunk
        out, self._buf = self._buf[:n], self._buf[n:]
        return out

    def _send_frame(self, text: str) -> None:
        payload = text.encode("utf-8")
        mask = os.urandom(4)
        header = bytearray([0x81])
        length = len(payload)
        if length < 126:
            header.append(0x80 | length)
        elif length < 65536:
            header.append(0x80 | 126)
            header.extend(struct.pack("!H", length))
        else:
            header.append(0x80 | 127)
            header.extend(struct.pack("!Q", length))
        header.extend(mask)
        masked = bytes(b ^ mask[i % 4] for i, b in enumerate(payload))
        self.sock.sendall(bytes(header) + masked)

    def _recv_frame(self) -> str:
        while True:
            b1, b2 = self._read_exact(2)
            opcode = b1 & 0x0F
            length = b2 & 0x7F
            if length == 126:
                length = struct.unpack("!H", self._read_exact(2))[0]
            elif length == 127:
                length = struct.unpack("!Q", self._read_exact(8))[0]
            mask = self._read_exact(4) if (b2 & 0x80) else None
            data = self._read_exact(length)
            if mask:
                data = bytes(b ^ mask[i % 4] for i, b in enumerate(data))
            if opcode == 0x8:
                raise RuntimeError("CDP socket closed by browser")
            if opcode == 0x9:
                self.sock.sendall(b"\x8a\x80" + os.urandom(4))
                continue
            if opcode == 0x1:
                return data.decode("utf-8")

    def call(self, method: str, params: dict | None = None) -> dict:
        self._id += 1
        cid = self._id
        self._send_frame(json.dumps({"id": cid, "method": method, "params": params or {}}))
        while True:
            msg = json.loads(self._recv_frame())
            if msg.get("id") == cid:
                if "error" in msg:
                    raise RuntimeError(f"CDP {method} error: {msg['error']}")
                return msg.get("result", {})

    def close(self) -> None:
        try:
            self.sock.close()
        except OSError:
            pass


def start_static_server() -> tuple[http.server.ThreadingHTTPServer, int]:
    port = free_port()

    class QuietHandler(http.server.SimpleHTTPRequestHandler):
        def __init__(self, *args, **kwargs):
            super().__init__(*args, directory=str(ROOT), **kwargs)

        def log_message(self, fmt, *args):
            pass

    srv = http.server.ThreadingHTTPServer((LOOPBACK, port), QuietHandler)
    t = threading.Thread(target=srv.serve_forever, daemon=True)
    t.start()
    return srv, port


def capture(
    cdp: MinimalCDP,
    url: str,
    out_path: Path,
    width: int,
    height: int,
    scale: float,
    dark: bool,
    js_after: str | None = None,
    wait_s: float = 0.9,
) -> None:
    cdp.call(
        "Emulation.setDeviceMetricsOverride",
        {
            "width": width,
            "height": height,
            "deviceScaleFactor": scale,
            "mobile": width < 600,
        },
    )
    cdp.call(
        "Emulation.setEmulatedMedia",
        {
            "features": [
                {"name": "prefers-color-scheme", "value": "dark" if dark else "light"}
            ]
        },
    )
    cdp.call("Page.navigate", {"url": url})
    time.sleep(wait_s)
    if js_after:
        cdp.call("Runtime.evaluate", {"expression": js_after, "awaitPromise": True})
        time.sleep(0.45)
    res = cdp.call("Page.captureScreenshot", {"format": "jpeg", "quality": 88})
    out_path.write_bytes(base64.b64decode(res["data"]))
    print(f"  [OK] {out_path.relative_to(ROOT)} ({width}x{height}@{scale}x, {'dark' if dark else 'light'})")


def main() -> None:
    ap = argparse.ArgumentParser()
    ap.add_argument("--dark", action="store_true", help="Also capture *-dark.jpg previews")
    ap.add_argument("--skip-demo-build", action="store_true", help="Skip running tools/build_demo.py first")
    args = ap.parse_args()

    if not args.skip_demo_build:
        build_demo = ROOT / "tools" / "build_demo.py"
        if build_demo.is_file():
            print("-> 重建 docs/demo/ 预览文件…")
            subprocess.run(["python", str(build_demo)], cwd=str(ROOT), check=True)

    OUT_DIR.mkdir(parents=True, exist_ok=True)
    browser = find_browser()
    srv, http_port = start_static_server()
    cdp_port = free_port()
    profile_dir = tempfile.mkdtemp(prefix="p4can_shot_")

    proc = subprocess.Popen(
        [
            browser,
            "--headless=new",
            "--disable-gpu",
            "--no-first-run",
            "--no-default-browser-check",
            f"--remote-debugging-port={cdp_port}",
            f"--user-data-dir={profile_dir}",
            "about:blank",
        ],
        stdout=subprocess.DEVNULL,
        stderr=subprocess.DEVNULL,
    )

    try:
        ws_url = None
        cdp_list_url = build_local_url(cdp_port, "/json")
        for _ in range(40):
            try:
                with urllib.request.urlopen(cdp_list_url, timeout=1) as r:
                    targets = json.loads(r.read().decode("utf-8"))
                for t in targets:
                    if t.get("type") == "page" and t.get("webSocketDebuggerUrl"):
                        ws_url = t["webSocketDebuggerUrl"]
                        break
                if ws_url:
                    break
            except Exception:
                time.sleep(0.25)
        if not ws_url:
            raise RuntimeError("无法连接到无头浏览器 CDP 端口")

        cdp = MinimalCDP(ws_url)
        cdp.call("Page.enable")
        cdp.call("Runtime.enable")

        web_url = build_local_url(http_port, "/docs/demo/web.html")
        modes = [False, True] if args.dark else [False]
        for dark in modes:
            suffix = "-dark" if dark else ""
            print(f"-> 截取 {'深色' if dark else '浅色'}模式 README 预览图…")
            # 6 App views (iPhone 15 Pro logical viewport 393x852 @2x)
            capture(cdp, build_local_url(http_port, "/apps/app_ui.html", "demo=1&shot=1&tab=home"), OUT_DIR / f"app-home{suffix}.jpg", 393, 852, 2, dark)
            capture(cdp, build_local_url(http_port, "/apps/app_ui.html", "demo=1&shot=1&tab=control"), OUT_DIR / f"app-control{suffix}.jpg", 393, 852, 2, dark)
            capture(cdp, build_local_url(http_port, "/apps/app_ui.html", "demo=1&shot=1&tab=control&detail=seat"), OUT_DIR / f"app-seat{suffix}.jpg", 393, 852, 2, dark)
            capture(cdp, build_local_url(http_port, "/apps/app_ui.html", "demo=1&shot=1&tab=car"), OUT_DIR / f"app-car{suffix}.jpg", 393, 852, 2, dark)
            capture(cdp, build_local_url(http_port, "/apps/app_ui.html", "demo=1&shot=1&tab=auto"), OUT_DIR / f"app-auto{suffix}.jpg", 393, 852, 2, dark)
            capture(cdp, build_local_url(http_port, "/apps/app_ui.html", "demo=1&shot=1&tab=device"), OUT_DIR / f"app-device{suffix}.jpg", 393, 852, 2, dark)

            # 2 Web dashboard views
            click_settings = (
                "(() => { const b = document.querySelector('[data-page-tab=\"settings\"], [data-target=\"settings\"]') "
                "|| [...document.querySelectorAll('button,a')].find(el => /系统设置|设置/.test(el.textContent || '')); "
                "if (b) b.click(); })()"
            )
            click_ota = (
                "(() => { const b = document.querySelector('[data-page-tab=\"ota\"], [data-target=\"ota\"]') "
                "|| [...document.querySelectorAll('button,a')].find(el => /固件|在线刷机|OTA/.test(el.textContent || '')); "
                "if (b) b.click(); })()"
            )
            capture(cdp, web_url, OUT_DIR / f"web-settings{suffix}.jpg", 430, 860, 2, dark, js_after=click_settings, wait_s=1.1)
            capture(cdp, web_url, OUT_DIR / f"web-ota{suffix}.jpg", 430, 860, 2, dark, js_after=click_ota, wait_s=1.1)

        cdp.close()
        print("完成！所有 README 预览图已更新到 docs/img/。")
    finally:
        proc.terminate()
        try:
            proc.wait(timeout=5)
        except Exception:
            proc.kill()
        srv.shutdown()
        shutil.rmtree(profile_dir, ignore_errors=True)


if __name__ == "__main__":
    main()
