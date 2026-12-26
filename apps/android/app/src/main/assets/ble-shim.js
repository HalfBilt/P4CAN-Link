// P4CAN Link App 智能双通道传输层脚本（原生壳注入）。
// 路由优先级（Wi-Fi 优先 + 蓝牙动态推送 IP + 断网秒级回退蓝牙）：
//   1. Wi-Fi 可达：所有 /api/*（含 /api/state 与 /api/cmd）优先走 Wi-Fi 直连板子 HTTP；
//      一旦传输失败立即标记 Wi-Fi 不可达并无感回退到蓝牙通道。
//   2. 蓝牙兜底：/api/state 与 /api/cmd 走原生单包快路径（ui / set），其余走 BLE HTTP 隧道。
// 板子 IP 自动发现：
//   - 蓝牙连接时，板子通过 ui 紧凑包与 INFO/RSP 实时下发最新 STA IP / AP IP，
//     界面脚本调用 P4NET_JS.autoHost(ip) 自动切到新 IP 并探测连通性。
//   - 没有 BLE 时，原生层扫描当前局域网 /24 段找到板子 HTTP 服务。
// 原生侧回调：
//   window.__p4bleResolve(id, status, bodyBase64, contentType)   蓝牙结果
//   window.__p4netResolve(id, status, bodyBase64, contentType)   Wi-Fi 结果（status<=0 表示网络失败）
//   window.__p4netProbeCb(id, reachable)                         指定 host 探测结果
//   window.__p4netScanCb(id, ip)                                 局域网扫描结果（空串表示未找到）
(() => {
  if (window.__p4bleInstalled) return;
  window.__p4bleInstalled = true;
  const pending = new Map();
  let seq = 1;

  const decode = (b64) => {
    let bytes = new Uint8Array(0);
    try {
      const bin = atob(b64 || '');
      bytes = new Uint8Array(bin.length);
      for (let i = 0; i < bin.length; i++) bytes[i] = bin.charCodeAt(i);
    } catch (e) { /* 空 body */ }
    return bytes;
  };
  const mkResponse = (status, b64, ct, fallbackCt) => {
    const body = (status === 204 || status === 304) ? null : decode(b64);
    return new Response(body, { status, headers: { 'Content-Type': ct || fallbackCt || 'application/json' } });
  };

  window.__p4bleResolve = (id, status, bodyBase64, contentType) => {
    const p = pending.get(id);
    if (!p) return;
    pending.delete(id);
    if (!status || status <= 0) {
      p.reject(new Error('ble-tunnel-timeout'));
      return;
    }
    p.resolve(mkResponse(status, bodyBase64, contentType, p.contentType));
  };

  // ── Wi-Fi 数据通道 ──────────────────────────────────────────────────────
  const hasNet = () => !!(window.P4NET && typeof window.P4NET.http === 'function');
  const initialHost = (window.P4NET && window.P4NET.initialHost) || '192.168.4.1';
  const wifi = {
    reachable: false,
    failUntil: 0,
    probing: false,
    scanning: false,
    lastProbe: 0,
    lastOkAt: 0,
    lastScanAt: 0,
    lastSipAt: 0,
    manualHost: '',
    host: initialHost,
    autoIps: [],           // 最近发现的板子 STA IP，最近使用的在前
  };
  const netPending = new Map();
  let netSeq = 1;
  const probePending = new Map();
  let probeSeq = 1;
  const scanPending = new Map();
  let scanSeq = 1;

  function validIp(ip) {
    if (typeof ip !== 'string') return false;
    const m = ip.trim().match(/^(\d{1,3})\.(\d{1,3})\.(\d{1,3})\.(\d{1,3})$/);
    if (!m) return false;
    for (let i = 1; i <= 4; i++) { const n = Number(m[i]); if (n < 0 || n > 255) return false; }
    const first = Number(m[1]);
    return first !== 0 && first !== 127 && first !== 255;
  }

  function candidates() {
    const out = [];
    const push = (h) => { if (h && out.indexOf(h) < 0) out.push(h); };
    if (wifi.manualHost) push(wifi.manualHost);
    for (let i = 0; i < wifi.autoIps.length; i++) push(wifi.autoIps[i]);
    push(initialHost);
    push('192.168.4.1');
    push('100.100.1.1');
    return out;
  }

  // 原生层 HTTP 使用其保存的 host，这里在切换地址时同步过去
  let nativeHost = initialHost;
  function syncNativeHost(h) {
    if (!h || h === nativeHost) return;
    nativeHost = h;
    try { if (window.P4NET && window.P4NET.setHost) window.P4NET.setHost(h); } catch (e) { /* ignore */ }
  }

  function setReachable(ok) {
    const changed = wifi.reachable !== ok;
    wifi.reachable = ok;
    if (ok) wifi.lastOkAt = Date.now();
    if (changed) {
      try { if (typeof window.__p4netChange === 'function') window.__p4netChange(ok); } catch (e) { /* ignore */ }
    }
  }

  window.__p4netResolve = (id, status, bodyBase64, contentType) => {
    const p = netPending.get(id);
    if (!p) return;
    netPending.delete(id);
    clearTimeout(p.timer);
    if (!status || status <= 0) {
      p.reject(new Error('wifi-unreachable'));
      return;
    }
    wifi.lastOkAt = Date.now();
    p.resolve(mkResponse(status, bodyBase64, contentType, p.contentType));
  };

  window.__p4netProbeCb = (id, ok) => {
    const p = probePending.get(id);
    if (p) {
      probePending.delete(id);
      clearTimeout(p.timer);
      p.resolve(!!ok);
    }
  };

  window.__p4netScanCb = (id, ip) => {
    const p = scanPending.get(id);
    if (p) {
      scanPending.delete(id);
      clearTimeout(p.timer);
      p.resolve(typeof ip === 'string' ? ip : '');
    }
  };

  function probeHost(host) {
    return new Promise((resolve) => {
      if (!hasNet() || !host) { resolve(false); return; }
      const id = probeSeq++;
      const timer = setTimeout(() => {
        if (probePending.delete(id)) resolve(false);
      }, 2200);
      probePending.set(id, { timer, resolve });
      try { window.P4NET.probe(id, host); }
      catch (e) { clearTimeout(timer); probePending.delete(id); resolve(false); }
    });
  }

  function probeWifi(force) {
    if (!hasNet() || window.__p4OtaRunning) return Promise.resolve(wifi.reachable);
    if (wifi.probing) return Promise.resolve(wifi.reachable);
    const now = Date.now();
    // 官方 P4HybridTransport：探测节流 minInterval = 4s
    if (!force && now - wifi.lastProbe < 4000) return Promise.resolve(wifi.reachable);
    wifi.probing = true;
    wifi.lastProbe = now;
    const list = candidates();
    const finishOk = (host) => {
      wifi.probing = false;
      wifi.host = host;
      syncNativeHost(host);
      setReachable(true);
      // 官方规则：探测到 Wi-Fi 恢复后立即清除跳窗，下一次请求直接回 Wi-Fi
      wifi.failUntil = 0;
      return true;
    };
    const probeAll = (targets) => new Promise((resolve) => {
      if (!targets.length) { resolve(''); return; }
      let left = targets.length;
      let done = false;
      targets.forEach((h) => {
        probeHost(h).then((ok) => {
          if (done) return;
          if (ok) { done = true; resolve(h); return; }
          left -= 1;
          if (left <= 0) { done = true; resolve(''); }
        });
      });
    });
    // 已在线时先探测当前 host，避免无谓并发；不可达或当前 host 失联时并发探测其余候选，大幅缩短恢复耗时
    const first = wifi.reachable && wifi.host ? wifi.host : '';
    const rest = first ? list.filter((h) => h !== first) : list;
    const run = first
      ? probeHost(first).then((ok) => (ok ? first : probeAll(rest)))
      : probeAll(rest);
    return run.then((hit) => {
      if (hit) return finishOk(hit);
      wifi.probing = false;
      setReachable(false);
      // 蓝牙已在线时不扫 /24 局域网（254 个 IP 并发探测只会挤占 Wi-Fi 射频与 CPU）。
      if (!window.__p4bleConnected) maybeScan(now);
      return false;
    });
  }

  // 没有 BLE 提供 IP 且所有候选都不可达时，扫描当前局域网 /24 段
  function maybeScan(now) {
    if (!hasNet() || wifi.scanning) return;
    if (now - wifi.lastScanAt < 12000) return;
    // BLE 已连接时界面会通过 ui 包快速给出 sip，不需要频繁扫描
    if (window.__p4bleConnected && now - wifi.lastSipAt < 8000) return;
    wifi.lastScanAt = now;
    scanLan();
  }

  function scanLan() {
    if (!hasNet() || wifi.scanning) return Promise.resolve('');
    wifi.scanning = true;
    return new Promise((resolve) => {
      const id = scanSeq++;
      const timer = setTimeout(() => {
        if (scanPending.delete(id)) { wifi.scanning = false; resolve(''); }
      }, 12000);
      scanPending.set(id, {
        timer,
        resolve: (ip) => {
          wifi.scanning = false;
          if (ip && validIp(ip)) {
            if (wifi.autoIps.indexOf(ip) < 0) wifi.autoIps.unshift(ip);
            if (wifi.autoIps.length > 4) wifi.autoIps.length = 4;
            wifi.lastSipAt = Date.now();
            wifi.lastProbe = 0;
            probeWifi(true);
          }
          resolve(ip);
        },
      });
      try { window.P4NET.scan(id); }
      catch (e) { clearTimeout(timer); scanPending.delete(id); wifi.scanning = false; resolve(''); }
    });
  }

  const wifiCall = (method, path, body, contentType, timeoutMs) => new Promise((resolve, reject) => {
    const id = netSeq++;
    const timer = setTimeout(() => {
      if (netPending.delete(id)) reject(new Error('wifi-timeout'));
    }, timeoutMs || 6000);
    netPending.set(id, {
      contentType,
      timer,
      resolve: (r) => { clearTimeout(timer); resolve(r); },
      reject: (e) => { clearTimeout(timer); reject(e); },
    });
    try {
      window.P4NET.http(id, method, path, body == null ? '' : String(body), contentType || '');
    } catch (e) {
      clearTimeout(timer);
      netPending.delete(id);
      reject(e);
    }
  });

  // 借鉴 P4can-Bluetooth：JS 侧严格串行化 BLE 事务，避免后台轮询与用户点击同时起表导致假超时
  let bleChain = Promise.resolve();
  const bleEnqueue = (task) => {
    const run = bleChain.then(task, task);
    bleChain = run.then(() => {}, () => {});
    return run;
  };

  const bleCall = (method, path, body, contentType, timeoutMs) => bleEnqueue(() => new Promise((resolve, reject) => {
    const id = seq++;
    let timer = 0;
    const wrap = (fn) => (v) => { clearTimeout(timer); fn(v); };
    pending.set(id, { resolve: wrap(resolve), reject: wrap(reject), contentType });
    timer = setTimeout(() => {
      if (pending.delete(id)) reject(new Error('ble-tunnel-timeout'));
    }, timeoutMs || 10000);
    try {
      const isState = path === '/api/state' || (path.indexOf('/api/state?') === 0 && path.indexOf('full=1') < 0);
      const isCmd = path.indexOf('/api/cmd?') === 0 || path === '/api/cmd';
      if (isState && typeof window.P4BLE.state === 'function') {
        window.P4BLE.state(id);
      } else if (isCmd && typeof window.P4BLE.cmd === 'function') {
        let line = '';
        const qi = path.indexOf('?');
        if (qi >= 0) {
          try { line = new URLSearchParams(path.slice(qi + 1)).get('line') || ''; } catch (e) { line = ''; }
        }
        window.P4BLE.cmd(id, line);
      } else {
        // 借鉴 P4can-Bluetooth：短表单 POST 直接拼入 URL query 并将 body 置空，绕开 apib 多包分片，单包直达更稳
        let reqPath = path;
        let reqBody = body == null ? '' : String(body);
        const ct = String(contentType || '').toLowerCase();
        if (method === 'POST' && reqBody && reqBody.length <= 360 &&
            reqBody.indexOf('\n') < 0 && reqBody.indexOf('\r') < 0 &&
            (ct.indexOf('application/x-www-form-urlencoded') >= 0 || (!ct && /^[a-zA-Z0-9_%=&.,+\-]+$/.test(reqBody)))) {
          reqPath = path + (path.indexOf('?') >= 0 ? '&' : '?') + reqBody;
          reqBody = '';
        }
        window.P4BLE.request(id, method, reqPath, reqBody, contentType || '');
      }
    } catch (e) {
      clearTimeout(timer);
      pending.delete(id);
      reject(e);
    }
  }));

  const bleReady = () => !!window.__p4bleConnected && !!window.P4BLE;

  const call = (method, path, body, contentType, timeoutMs) => {
    // 官方混合模型（P4HybridTransport）：
    // 1) Wi-Fi 优先；Wi-Fi 超时窗口给足 4.5s（NVS 写入/CAN 静默也可能 1~2.5s），避免提前放弃又在 BLE 重发同一 POST。
    // 2) 只有传输层失败（连接失败/超时）才回退 BLE，并进入 12s 跳窗（期间直接走蓝牙不再白等 Wi-Fi 超时）。
    //    固件 HTTP 4xx/5xx 属于真实回答，不触发此 catch。
    // 3) 后台 4s 轻量探测，一旦恢复立即清跳窗回到 Wi-Fi。
    const isCmdPath = path.indexOf('/api/cmd') === 0;
    if (wifi.reachable && hasNet() && Date.now() >= wifi.failUntil && !window.__p4OtaRunning) {
      const wifiTimeout = (timeoutMs && timeoutMs > 10000) ? Math.min(timeoutMs, 16500) : 4500;
      return wifiCall(method, path, body, contentType, wifiTimeout).catch(() => {
        setReachable(false);
        wifi.failUntil = Date.now() + 12000;
        if (bleReady() && window.__p4bleConnected && !window.__p4OtaRunning) {
          return bleCall(method, path, body, contentType, timeoutMs);
        }
        throw new Error('wifi-unavailable');
      });
    }
    // 2) 12s 跳窗内或 Wi-Fi 不可达时走蓝牙（必须确认蓝牙已连接就绪，避免未连时盲目排队超时）
    if (bleReady() && window.__p4bleConnected) return bleCall(method, path, body, contentType, timeoutMs);
    return Promise.reject(new Error('not-connected'));
  };

  const guessType = (path) => {
    if (/\.csv(\?|$)/i.test(path)) return 'text/csv';
    if (/\.txt(\?|$)/i.test(path)) return 'text/plain';
    return 'application/json';
  };

  const isLocalPageUrl = (abs) =>
    abs.hostname === 'p4ble.local' ||
    abs.origin === location.origin ||
    location.protocol === 'file:' ||
    location.protocol === 'p4can:';

  const origFetch = window.fetch ? window.fetch.bind(window) : null;
  window.fetch = function (input, init) {
    try {
      const url = typeof input === 'string' ? input : (input && input.url) || '';
      const abs = new URL(url, location.href);
      if (!isLocalPageUrl(abs)) {
        return origFetch ? origFetch(input, init) : Promise.reject(new Error('offline'));
      }
      const method = ((init && init.method) || (input && input.method) || 'GET').toUpperCase();
      // file:// 页面下 /api/state 会被解析成 /C:/api/state，这里归一化回真实路径
      let pname = abs.pathname || '';
      if (/^\/[A-Za-z]:\//.test(pname)) pname = pname.slice(3);
      if (pname === '/update' && method === 'POST') {
        if (window.P4BLE && window.P4BLE.otaBlocked) window.P4BLE.otaBlocked();
        return Promise.resolve(new Response('{"ok":false,"error":"ota-use-app"}', {
          status: 409, headers: { 'Content-Type': 'application/json' },
        }));
      }
      let body = init ? init.body : undefined;
      if (body != null && typeof body !== 'string') {
        if (typeof URLSearchParams !== 'undefined' && body instanceof URLSearchParams) {
          body = body.toString();
        } else if (typeof Blob !== 'undefined' && body instanceof Blob) {
          return body.text().then((t) => call(method, pname + abs.search, t, 'text/plain'));
        } else if (typeof FormData !== 'undefined' && body instanceof FormData) {
          const usp = new URLSearchParams();
          body.forEach((v, k) => usp.append(k, typeof v === 'string' ? v : ''));
          body = usp.toString();
        } else {
          return Promise.reject(new Error('unsupported-body'));
        }
      }
      const ct = (init && init.headers && (init.headers['Content-Type'] || init.headers['content-type'])) || '';
      const slow = abs.search.indexOf('full=1') >= 0 || /\.csv(\?|$)/i.test(pname) ||
        pname.indexOf('/api/system/stats') === 0 || pname.indexOf('can-errors') >= 0 ||
        pname.indexOf('/api/wifi/uplink/scan') === 0;
      return call(method, pname + abs.search, body, ct || guessType(pname), slow ? 25000 : 7000);
    } catch (e) {
      return Promise.reject(e);
    }
  };

  // 网页端 Wi-Fi OTA 上传走 XMLHttpRequest：引导使用 App 顶部「固件升级」（走蓝牙 OTA 特征）
  const xhrOpen = XMLHttpRequest.prototype.open;
  XMLHttpRequest.prototype.open = function (method, url) {
    this.__p4bleUrl = String(url);
    return xhrOpen.apply(this, arguments);
  };
  const xhrSend = XMLHttpRequest.prototype.send;
  XMLHttpRequest.prototype.send = function () {
    try {
      const abs = new URL(this.__p4bleUrl, location.href);
      if (abs.pathname === '/update' || /\/update$/.test(abs.pathname || '')) {
        if (window.P4BLE && window.P4BLE.otaBlocked) window.P4BLE.otaBlocked();
        const xhr = this;
        setTimeout(() => {
          try {
            if (xhr.onerror) xhr.onerror(new ProgressEvent('error'));
            else xhr.dispatchEvent(new Event('error'));
          } catch (e) { /* ignore */ }
        }, 0);
        return;
      }
    } catch (e) { /* ignore */ }
    return xhrSend.apply(this, arguments);
  };

  // 暴露给界面脚本：Wi-Fi 数据通道状态与地址设置
  window.P4NET_JS = {
    reachable: () => wifi.reachable,
    host: () => wifi.host,
    // 手动设置板卡地址（设备页输入）
    setHost: (h) => {
      const v = String(h || '').trim().replace(/^https?:\/\//i, '').replace(/\/+$/, '');
      if (!v) return;
      wifi.manualHost = v;
      wifi.host = v;
      nativeHost = v;
      try { if (window.P4NET && window.P4NET.setHost) window.P4NET.setHost(v); } catch (e) { /* ignore */ }
      wifi.failUntil = 0;
      wifi.lastProbe = 0;
      setReachable(false);
      probeWifi(true);
    },
    // 清除手动地址，恢复自动发现（自动 IP / 默认 192.168.4.1 / 局域网扫描）
    resetHost: () => {
      wifi.manualHost = '';
      wifi.host = wifi.autoIps[0] || initialHost;
      wifi.failUntil = 0;
      wifi.lastProbe = 0;
      wifi.lastScanAt = 0;
      setReachable(false);
      syncNativeHost(wifi.host);
      probeWifi(true);
    },
    // 自动发现：界面从状态包拿到板子 STA IP 后调用
    autoHost: (ip) => {
      const v = String(ip || '').trim();
      if (!validIp(v)) return;
      wifi.lastSipAt = Date.now();
      const isNew = wifi.autoIps.indexOf(v) < 0;
      if (isNew) {
        wifi.autoIps.unshift(v);
        if (wifi.autoIps.length > 4) wifi.autoIps.length = 4;
      }
      // 已可达且就是当前 host 时无需动作
      if (wifi.reachable && wifi.host === v) return;
      if (!wifi.manualHost || wifi.host !== wifi.manualHost) {
        // 没有手动指定时自动跟随板子新 IP
        if (isNew || wifi.host !== v) {
          wifi.host = v;
          syncNativeHost(v);
          wifi.lastProbe = 0;
          probeWifi(true);
        }
      } else {
        // 手动 host 优先，但也探测新发现的 IP 作为候选
        if (isNew) { wifi.lastProbe = 0; probeWifi(true); }
      }
    },
    probe: () => probeWifi(true),
    scan: () => scanLan(),
    scanning: () => wifi.scanning,
    candidates: () => candidates(),
    lastOkAt: () => wifi.lastOkAt,
    failRemainingMs: () => Math.max(0, wifi.failUntil - Date.now()),
    mode: () => {
      const w = wifi.reachable && Date.now() >= wifi.failUntil;
      const b = !!window.__p4bleConnected;
      return w ? (b ? 'both' : 'wifi') : (b ? 'ble' : 'none');
    },
  };

  // 定期探测板子 HTTP 服务（仅原生壳内可用）
  if (hasNet()) {
    setTimeout(() => { probeWifi(true); }, 60);
    setInterval(() => { probeWifi(false); }, 4000);
  }
})();
