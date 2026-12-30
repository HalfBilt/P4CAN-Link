#!/usr/bin/env python3
"""Build the static online demo pages under docs/demo/.

Outputs:
  docs/demo/index.html   demo hub (iframe tabs for Web console + App UI)
  docs/demo/web.html     current web dashboard with a mock /api/* layer
  docs/demo/app.html     current App UI (append ?demo=1 to force preview mode)

Run after any UI change:  python tools/build_demo.py
CI also runs it on every push that touches the UI sources.
"""
from __future__ import annotations

from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'docs' / 'demo'

HUB = """<!DOCTYPE html>
<html lang="zh-CN">
<head>
<meta charset="utf-8">
<meta name="viewport" content="width=device-width, initial-scale=1">
<title>P4CAN Link · 在线演示</title>
<style>
:root{--bg:#eef4fc;--card:#fff;--ink:#0f172a;--muted:#64748b;--line:rgba(15,23,42,.08);--accent:#2f6bff}
*{box-sizing:border-box}
body{margin:0;font-family:-apple-system,BlinkMacSystemFont,"Segoe UI","PingFang SC","Microsoft YaHei",sans-serif;background:linear-gradient(180deg,#e6f0fd,#f3f7fd 40%,#eef4fc);color:var(--ink);min-height:100vh}
header{display:flex;align-items:center;gap:12px;padding:14px 18px;flex-wrap:wrap}
.logo{font-size:20px;font-weight:800;letter-spacing:-.02em}
.logo span{font-size:10px;color:var(--accent);letter-spacing:.14em;margin-left:4px}
.sub{color:var(--muted);font-size:12px}
.tabs{margin-left:auto;display:flex;gap:6px;background:var(--card);padding:4px;border-radius:12px;border:1px solid var(--line)}
.tabs button{border:0;background:transparent;padding:8px 14px;border-radius:9px;font-size:13px;font-weight:600;color:var(--muted);cursor:pointer}
.tabs button.on{background:var(--accent);color:#fff}
.wrap{display:flex;justify-content:center;padding:4px 14px 24px}
.frame-box{position:relative;width:430px;max-width:100%;height:calc(100vh - 110px);min-height:620px;background:var(--card);border:1px solid var(--line);border-radius:26px;box-shadow:0 20px 50px rgba(51,81,130,.14);overflow:hidden}
.frame-box iframe{width:100%;height:100%;border:0;background:#fff}
.open{display:block;text-align:center;margin-top:8px;color:var(--accent);font-size:12px;text-decoration:none}
.badge{position:absolute;top:10px;right:10px;background:rgba(15,23,42,.72);color:#fff;font-size:10px;padding:3px 8px;border-radius:999px;z-index:2;pointer-events:none}
@media(min-width:900px){.frame-box{width:460px;height:calc(100vh - 96px)}}
</style>
</head>
<body>
<header>
  <div><div class="logo">P4CAN Link<span>DEMO</span></div><div class="sub">每次界面改动后自动重新生成的在线演示 · 数据为模拟数据</div></div>
  <div class="tabs"><button id="tabWeb" class="on">网页控制台</button><button id="tabApp">手机 App 界面</button></div>
</header>
<div class="wrap"><div class="frame-box"><span class="badge" id="badge">模拟数据</span><iframe id="frame" title="demo"></iframe></div></div>
<a class="open" id="openFull" href="web.html" target="_blank" rel="noopener">在新窗口打开完整页面 ↗</a>
<script>
const frame=document.getElementById('frame'),tabWeb=document.getElementById('tabWeb'),tabApp=document.getElementById('tabApp'),openFull=document.getElementById('openFull'),badge=document.getElementById('badge');
function show(which){
  const web=which==='web';
  tabWeb.classList.toggle('on',web);tabApp.classList.toggle('on',!web);
  frame.src=web?'web.html':'app.html?demo=1';
  openFull.href=web?'web.html':'app.html?demo=1';
  badge.textContent=web?'模拟数据':'预览模式';
}
tabWeb.onclick=()=>show('web');tabApp.onclick=()=>show('app');show('web');
</script>
</body>
</html>
"""


def main() -> None:
    OUT.mkdir(parents=True, exist_ok=True)
    nojekyll = ROOT / 'docs' / '.nojekyll'
    if not nojekyll.exists():
        nojekyll.write_text('', encoding='utf-8')

    # Unified App/Web UI with demo mode auto-enabled for web.html
    app = (ROOT / 'apps' / 'app_ui.html').read_text(encoding='utf-8')
    web = app.replace(
        "S.demo = params.has('demo') || (location.protocol === 'file:' && !Native.available);",
        "S.demo = true;",
        1,
    )
    (OUT / 'web.html').write_text(web, encoding='utf-8', newline='\n')
    (OUT / 'app.html').write_text(app, encoding='utf-8', newline='\n')
    (OUT / 'index.html').write_text(HUB, encoding='utf-8', newline='\n')
    print(f'demo built: docs/demo/index.html ({len(HUB)}), web.html ({len(web)}), app.html ({len(app)})')


if __name__ == '__main__':
    main()
