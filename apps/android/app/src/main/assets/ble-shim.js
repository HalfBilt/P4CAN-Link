// P4CAN Link App 蓝牙隧道脚本（原生壳注入）。
// 页面中的 fetch('/api/...') 通过原生 BLE HTTP 隧道转发到板子（127.0.0.1:80）。
// 原生侧回调：window.__p4bleResolve(id, status, bodyBase64, contentType)
(() => {
  if (window.__p4bleInstalled) return;
  window.__p4bleInstalled = true;
  const pending = new Map();
  let seq = 1;

  window.__p4bleResolve = (id, status, bodyBase64, contentType) => {
    const p = pending.get(id);
    if (!p) return;
    pending.delete(id);
    if (!status || status <= 0) {
      p.reject(new Error('ble-tunnel-timeout'));
      return;
    }
    let bytes = new Uint8Array(0);
    try {
      const bin = atob(bodyBase64 || '');
      bytes = new Uint8Array(bin.length);
      for (let i = 0; i < bin.length; i++) bytes[i] = bin.charCodeAt(i);
    } catch (e) { /* 空 body */ }
    const body = (status === 204 || status === 304) ? null : bytes;
    const ct = contentType || p.contentType || 'application/json';
    p.resolve(new Response(body, { status, headers: { 'Content-Type': ct } }));
  };

  const call = (method, path, body, contentType, timeoutMs) => new Promise((resolve, reject) => {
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
      if (abs.pathname === '/update' && method === 'POST') {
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
          return body.text().then((t) => call(method, abs.pathname + abs.search, t, 'text/plain'));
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
      return call(method, abs.pathname + abs.search, body, ct || guessType(abs.pathname), slow ? 9000 : 7000);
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
})();
