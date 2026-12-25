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

import json
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
OUT = ROOT / 'docs' / 'demo'

MOCK_JS = r"""
<script>
/* ── P4CAN Link demo mock: answers /api/* from docs/demo/fixtures.json ── */
(function () {
  const FIX = __FIX__;
  const MAP = {
    '/api/profile/status': 'profile', '/api/vehicle/status': 'vehicle', '/api/vehicle/reference': 'vehicle',
    '/api/board/status': 'board', '/api/tlssc-nr/status': 'tlssc', '/api/blinkA/stats': 'blinkA',
    '/api/lighting/stats': 'lighting', '/api/preheat/stats': 'preheat', '/api/wifi/uplink': 'uplink',
    '/api/door-hazard/stats': 'doorHz', '/api/seat/stats': 'seat', '/api/features/status': 'features',
    '/api/capture/status': 'capture', '/api/capture/frames': 'capture', '/api/smartshift/stats': 'smartshift',
    '/api/pedalmap/stats': 'pedalmap', '/api/nag/stats': 'nag', '/api/nag/config': 'nagCfg',
    '/api/wifi/status': 'wifi', '/api/wifi/filter': 'filter', '/api/system/module-switch': 'moduleSwitch',
    '/api/summon/stats': 'summon', '/api/continuous-ap/config': 'contAp',
    '/api/driver-monitoring/config': 'dms', '/api/isa-suppression/config': 'isa',
    '/api/system/stats': 'board', '/api/system/can-gpio': 'board', '/api/ota/status': 'board'
  };
  const FAST = {
    nag: { torque: 0.42, handsOnState: 2, stoppedGate: false, stopCarrierActive: false, apActive: true, canAState: 1,
           canTaskHeartbeatTimeoutCountA: 0, canTaskHeartbeatTimeoutCountB: 0, canTaskHeartbeatTimeoutCountBoth: 0 },
    blink: { enabled: true, displayState: 'AUTOSTEER', dasState: 1, displayStateValid: true, dasStateValid: true },
    summon: { canState: 1, canStateName: 'RUNNING' }, cantraffic: {}, r79: {}
  };
  for (let i = 1; i <= 3; i++) {
    FAST.cantraffic['can' + i + 'State'] = 1;
    FAST.cantraffic['can' + i + 'Ready'] = true;
    FAST.cantraffic['can' + i + 'TrafficSeen'] = true;
    FAST.cantraffic['can' + i + 'TrafficOnline'] = true;
    FAST.cantraffic['can' + i + 'TrafficAgeMs'] = [96, 180, 340][i - 1];
  }
  const SLOW = { blink: { enabled: true }, summon: { tlssc: true },
    s3xy: { bluetoothEnabled: true, pairedCount: 2, connectedCount: 2 }, r79: {}, lab3f8: { alcMode: 0 } };
  function bodyFor(path) {
    const p = path.split('?')[0];
    if (p === '/api/snapshot') {
      if (path.indexOf('home-fast') >= 0) return { fast: FAST, slow: SLOW };
      if (path.indexOf('settings-lite') >= 0) return { system: FIX.board || {}, blink: FIX.blinkA || {}, summon: FIX.summon || {}, s3xy: SLOW.s3xy, lab3f8: SLOW.lab3f8 };
      if (path.indexOf('heartbeat') >= 0) return { ok: true };
      return { ok: true };
    }
    const k = MAP[p];
    if (k && FIX[k]) return Object.assign({ ok: true }, FIX[k]);
    return { ok: true };
  }
  const realFetch = window.fetch ? window.fetch.bind(window) : null;
  window.fetch = function (input, init) {
    const url = typeof input === 'string' ? input : (input && input.url) || '';
    const abs = new URL(url, location.href);
    if (abs.origin === location.origin && abs.pathname.indexOf('/api/') === 0) {
      const method = ((init && init.method) || 'GET').toUpperCase();
      let body = bodyFor(abs.pathname + abs.search);
      if (method === 'POST') body = Object.assign({ ok: true }, body);
      return Promise.resolve(new Response(JSON.stringify(body), { status: 200, headers: { 'Content-Type': 'application/json' } }));
    }
    return realFetch ? realFetch(input, init) : Promise.reject(new Error('offline'));
  };
})();
</script>
"""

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
    fixtures = json.loads((OUT / 'fixtures.json').read_text(encoding='utf-8'))

    # web demo: zh-CN dashboard with mock api layer
    zh = ROOT / 'zh-CN' / 'dashboard_source.zh-CN.html'
    src = (zh if zh.is_file() else ROOT / 'dashboard_source.html').read_text(encoding='utf-8')
    mock = MOCK_JS.replace('__FIX__', json.dumps(fixtures, ensure_ascii=False, separators=(',', ':')))
    if '<head>' in src:
        web = src.replace('<head>', '<head>' + mock, 1)
    else:
        web = mock + src
    banner = ('<div style="position:fixed;left:50%;bottom:14px;transform:translateX(-50%);z-index:99999;'
              'background:rgba(15,23,42,.78);color:#fff;font-size:11px;padding:6px 12px;border-radius:999px;'
              'pointer-events:none">在线演示 · 模拟数据（非真实车辆）</div></body>')
    web = web.replace('</body>', banner, 1)
    (OUT / 'web.html').write_text(web, encoding='utf-8', newline='\n')

    # app demo: current App UI (append ?demo=1 to open in preview mode)
    app = (ROOT / 'apps' / 'app_ui.html').read_text(encoding='utf-8')
    (OUT / 'app.html').write_text(app, encoding='utf-8', newline='\n')

    (OUT / 'index.html').write_text(HUB, encoding='utf-8', newline='\n')
    print(f'demo built: docs/demo/index.html ({len(HUB)}), web.html ({len(web)}), app.html ({len(app)})')


if __name__ == '__main__':
    main()
