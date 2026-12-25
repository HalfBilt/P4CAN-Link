// P4CAN Link App 传输层脚本（原生壳注入）。
// 路由优先级：
//   1. 蓝牙已连接：/api/state 与 /api/cmd 走原生单包快路径（ui / set，约 0.1s）
//   2. Wi-Fi 可达：其余 /api/* 直接 HTTP 到板子（192.168.4.1 或自定义 host，毫秒级），
//      失败才回退蓝牙 HTTP 隧道
//   3. 蓝牙隧道兜底（apib / apie / apic）
// 原生侧回调：
//   window.__p4bleResolve(id, status, bodyBase64, contentType)   蓝牙结果
//   window.__p4netResolve(id, status, bodyBase64, contentType)   Wi-Fi 结果（status<=0 表示网络失败）
//   window.__p4netProbeCb(id, reachable)                         Wi-Fi 探测结果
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
  const wifi = {
    reachable: false,
    probing: false,
    lastProbe: 0,
    lastOkAt: 0,
    host: (window.P4NET && window.P4NET.initialHost) || '192.168.4.1',
  };
  const netPending = new Map();
  let netSeq = 1;
  const probePending = new Map();
  let probeSeq = 1;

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
      setReachable(false);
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
    setReachable(!!ok);
  };

  function probeWifi(force) {
    if (!hasNet()) return Promise.resolve(false);
    if (wifi.probing) return Promise.resolve(wifi.reachable);
    const now = Date.now();
    if (!force && now - wifi.lastProbe < 3500) return Promise.resolve(wifi.reachable);
    wifi.probing = true;
    wifi.lastProbe = now;
    return new Promise((resolve) => {
      const id = probeSeq++;
      const timer = setTimeout(() => {
        if (probePending.delete(id)) {
          wifi.probing = false;
          setReachable(false);
          resolve(false);
        }
      }, 2600);
      probePending.set(id, {
        timer,
        resolve: (v) => { wifi.probing = false; resolve(v); },
      });
      try { window.P4NET.probe(id); }
      catch (e) {
        clearTimeout(timer);
        probePending.delete(id);
        wifi.probing = false;
        resolve(false);
      }
    });
  }

  const wifiCall = (method, path, body, contentType, timeoutMs) => new Promise((resolve, reject) => {
    const id = netSeq++;
    const timer = setTimeout(() => {
      if (netPending.delete(id)) {
        setReachable(false);
        reject(new Error('wifi-timeout'));
      }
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

  const bleCall = (method, path, body, contentType, timeoutMs) => new Promise((resolve, reject) => {
    const id = seq++;
    let timer = 0;
    const wrap = (fn) => (v) => { clearTimeout(timer); fn(v); };
    pending.set(id, { resolve: wrap(resolve), reject: wrap(reject), contentType });
    timer = setTimeout(() => {
      if (pending.delete(id)) reject(new Error('ble-tunnel-timeout'));
    }, timeoutMs || 7000);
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
        window.P4BLE.request(id, method, path, body == null ? '' : String(body), contentType || '');
      }
    } catch (e) {
      clearTimeout(timer);
      pending.delete(id);
      reject(e);
    }
  });

  const bleReady = () => !!window.__p4bleConnected && !!window.P4BLE;

  const call = (method, path, body, contentType, timeoutMs) => {
    const isState = path === '/api/state' || (path.indexOf('/api/state?') === 0 && path.indexOf('full=1') < 0);
    const isCmd = path.indexOf('/api/cmd?') === 0 || path === '/api/cmd';
    // 1) 蓝牙已连接时 state/cmd 走原生单包快路径
    if (bleReady() && (isState || isCmd)) return bleCall(method, path, body, contentType, timeoutMs);
    // 2) Wi-Fi 可达时所有 /api/* 直连板子 HTTP，传输失败才回退蓝牙隧道
    if (wifi.reachable && hasNet()) {
      return wifiCall(method, path, body, contentType, timeoutMs).catch(() => {
        if (bleReady()) return bleCall(method, path, body, contentType, timeoutMs);
        throw new Error('wifi-and-ble-unavailable');
      });
    }
    // 3) 蓝牙隧道兜底
    if (window.P4BLE) return bleCall(method, path, body, contentType, timeoutMs);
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
      const slow = abs.search.indexOf('full=1') >= 0;
      return call(method, pname + abs.search, body, ct || guessType(pname), slow ? 9000 : 7000);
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
      if (abs.pathname === '/update') {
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
    setHost: (h) => {
      const v = String(h || '').trim().replace(/^https?:\/\//i, '').replace(/\/+$/, '');
      if (!v) return;
      wifi.host = v;
      try { if (window.P4NET && window.P4NET.setHost) window.P4NET.setHost(v); } catch (e) { /* ignore */ }
      wifi.lastProbe = 0;
      setReachable(false);
      probeWifi(true);
    },
    probe: () => probeWifi(true),
    lastOkAt: () => wifi.lastOkAt,
  };

  // 定期探测板子 HTTP 服务（仅原生壳内可用）
  if (hasNet()) {
    setTimeout(() => { probeWifi(true); }, 60);
    setInterval(() => { probeWifi(false); }, 4000);
  }
})();
