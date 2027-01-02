#pragma once
// ═══════════════════════════════════════════════════════════════════════════
// 上游 Wi-Fi 中继（AP + STA + NAPT）
// ═══════════════════════════════════════════════════════════════════════════
//
// 现象：手机连 P4 热点（192.168.4.1）后就没网了 —— 因为 P4 只是个 AP。
//
// 做法：把 Wi-Fi 切到 AP+STA，STA 连家里的路由器，再用 lwIP 的 NAPT
// （IP 转发 + 端口映射）把 AP 侧客户端的流量转出去。
//
//   · 本机编译用的 sdkconfig 里 CONFIG_LWIP_IP_FORWARD / IPV4_NAPT 都是 y，
//     所以 esp_netif_napt_enable() 可以直接用；
//   · AP 的 DHCP 要把 DNS 改成上游的 DNS，否则客户端「有 IP 但解析不了域名」，
//     看起来还是没网 —— 这一步最容易漏；
//   · 连不上时不阻塞：WiFi.begin() 只是发起，真正的状态由 p4UpLoop() 每秒轮询，
//     失败每 15 s 重试一次，不重启任何总线。
//
// 注意：不要调 WiFi.disconnect(true) / WiFi.mode(WIFI_OFF)。本机 Wi-Fi 是
// esp-hosted（P4 + C6/C5），关掉 Wi-Fi 会把 Hosted 传输一起拆掉，页面上就再也
// 连不回来了。
// 本版直接采用 baicyber/P4can-No-Reboot 的极简基线，另保留 v2.7.1 实车验证的
// 「关闭中继不切 WIFI_AP」修复与只读状态兼容字段。
// ═══════════════════════════════════════════════════════════════════════════

#include <esp_netif.h>
#include <Preferences.h>

#define P4_UP_NS "wifi"
#define P4_UP_SSID "up_ssid"
#define P4_UP_PASS "up_pass"
#define P4_UP_ON "up_on"
#define P4_UP_RETRY_MS 25000u
#define P4_UP_RELINK_DELAY_MS P4_UP_RETRY_MS
#define P4_UP_BLE_QUIET_MS 12000u
#define P4_UP_SCAN_MAX 24u
#define P4_UP_SCAN_TIMEOUT_MS 12000u
#define P4_UP_SCAN_CACHE_TTL_MS 8000u

static String p4UpSsid;
static String p4UpPass;
static bool p4UpEnabled = false;      // 用户打开过中继
static bool p4UpHaveCfg = false;
static bool p4UpPending = false;      // 需要重新发起连接
static bool p4UpConnected = false;
static bool p4UpNapt = false;
static uint32_t p4UpLastTryMs = 0;
static uint32_t p4UpConnectStartMs = 0;
static uint32_t p4UpAttempts = 0;
static uint32_t p4UpConnectedMs = 0;
static char p4UpLastErr[48] = "";
static volatile uint8_t p4UpLastDiscReason = 0;
static bool p4UpEventHooked = false;

// 状态与诊断字段
static bool p4UpConnecting = false;
static bool p4UpProbeActive = false;
static bool p4UpBgScanning = false;
static bool p4UpGwOk = false;
static bool p4UpNetOk = false;
static bool p4UpDnsOk = false;
static bool p4UpDnsNeedResync = false;
static bool p4UpSubnetConflictFlag = false;
static uint32_t p4UpLastGwRttMs = 0;
static uint32_t p4UpMissStreak = 0;
static String p4UpLastDropReason = "";
static int32_t p4UpRealChannel = 0;
static uint8_t p4DnsModeCfg = 0;
static bool p4DnsProbeSpoofCfg = false;
static uint32_t p4DnsProbeCount = 0;

struct P4UpScanEntry {
  String ssid;
  int32_t rssi;
  int32_t channel;
  bool open;
  uint8_t authMode;
};
static P4UpScanEntry p4UpScanCache[P4_UP_SCAN_MAX];
static size_t p4UpScanCount = 0;
static bool p4UpScanBusy = false;
static uint32_t p4UpScanStartMs = 0;
static uint32_t p4UpScanDoneMs = 0;

static bool p4UplinkWanted() { return p4UpEnabled && p4UpHaveCfg; }

static void p4UpLoad() {
  Preferences p;
  if (!p.begin(P4_UP_NS, true)) return;
  p4UpSsid = p.getString(P4_UP_SSID, "");
  p4UpPass = p.getString(P4_UP_PASS, "");
  p4UpEnabled = p.getBool(P4_UP_ON, false);
  p.end();
  p4UpHaveCfg = p4UpSsid.length() > 0;
  if (p4UplinkWanted()) p4UpPending = true;
}

static bool p4UpSave() {
  Preferences p;
  if (!p.begin(P4_UP_NS, false)) return false;
  const bool ok = p.putString(P4_UP_SSID, p4UpSsid) == p4UpSsid.length() &&
                  p.putString(P4_UP_PASS, p4UpPass) == p4UpPass.length() &&
                  p.putBool(P4_UP_ON, p4UpEnabled);
  p.end();
  return ok;
}

// 打开 / 更新上游：只存配置并把连接排进队列，真正 begin() 在 loop 里做，
// 这样 HTTP 请求不会被扫描+关联的几秒钟卡住。
static bool p4UpApply(const String &ssid, const String &pass) {
  if (ssid.length() == 0 || ssid.length() > 32 || pass.length() > 63) return false;
  p4UpSsid = ssid;
  p4UpPass = pass;
  p4UpHaveCfg = true;
  p4UpEnabled = true;
  p4UpPending = true;
  p4UpConnected = false;
  p4UpNapt = false;
  p4UpConnecting = true;
  p4UpSubnetConflictFlag = false;
  p4UpConnectedMs = 0;
  p4UpLastTryMs = 0;
  p4UpLastErr[0] = '\0';
  return p4UpSave();
}

// 关闭中继：仅断开 STA，保持 WIFI_AP_STA 接口常驻，不动 SoftAP 本身。
// 注意：不能切回 WIFI_AP —— esp-hosted 单射频下不重建 SoftAP 会直接打掉热点。
static void p4UpDisable() {
  p4UpEnabled = false;
  p4UpPending = false;
  p4UpConnecting = false;
  p4UpConnected = false;
  p4UpNapt = false;
  p4UpSubnetConflictFlag = false;
  p4UpConnectedMs = 0;
  p4UpLastDiscReason = 0;
  p4UpLastErr[0] = '\0';
  p4UpSave();
  WiFi.disconnect(false, false);
#ifndef P4CAN_HOSTED_C5
  (void)esp_wifi_set_max_tx_power(60);
#endif
}

// 手动重连：仅把连接排进队列，由 p4UpLoop() 执行。
static void p4UpReconnectManual() {
  p4UpPending = true;
  p4UpConnecting = true;
  p4UpLastTryMs = 0;
  p4UpLastErr[0] = '\0';
}

// AP 的 DHCP 下发上游 DNS。不做这一步，客户端能 ping IP 却解析不了域名。
static void p4UpSyncDns() {
  esp_netif_t *sta = WiFi.STA.netif();
  esp_netif_t *ap = WiFi.AP.netif();
  if (!sta || !ap) return;
  esp_netif_dns_info_t dns = {};
  if (esp_netif_get_dns_info(sta, ESP_NETIF_DNS_MAIN, &dns) != ESP_OK ||
      dns.ip.type != ESP_IPADDR_TYPE_V4 || dns.ip.u_addr.ip4.addr == 0) {
    dns = {};
    dns.ip.type = ESP_IPADDR_TYPE_V4;
    dns.ip.u_addr.ip4.addr = htonl(0xDF050505u);  // 223.5.5.5 兜底
  }
  esp_netif_dhcps_stop(ap);
  esp_netif_dhcps_option(ap, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER,
                         &dns.ip.u_addr.ip4, sizeof(esp_ip4_addr_t));
  esp_netif_dhcps_start(ap);
}

static bool p4UpEnableNapt() {
  esp_netif_t *ap = WiFi.AP.netif();
  if (!ap) return false;
  return esp_netif_napt_enable(ap) == ESP_OK;
}

static bool p4UpCheckSubnetConflict() {
  const IPAddress staIp = WiFi.localIP();
  const IPAddress apIp = WiFi.softAPIP();
  if (staIp == IPAddress(0, 0, 0, 0) || apIp == IPAddress(0, 0, 0, 0)) return false;
  return staIp[0] == apIp[0] && staIp[1] == apIp[1] && staIp[2] == apIp[2];
}

// 收获异步 Wi-Fi 扫描结果（按 SSID 去重并按信号强度降序排列）
static void p4UpScanPoll() {
  const int16_t st = WiFi.scanComplete();
  if (st == WIFI_SCAN_RUNNING) {
    p4UpScanBusy = true;
    p4UpBgScanning = true;
    if (p4UpScanStartMs != 0 && (uint32_t)(millis() - p4UpScanStartMs) > P4_UP_SCAN_TIMEOUT_MS) {
      WiFi.scanDelete();
      p4UpScanBusy = false;
      p4UpBgScanning = false;
    }
    return;
  }
  if (st >= 0) {
    p4UpScanCount = 0;
    for (int16_t i = 0; i < st; ++i) {
      String ssid = WiFi.SSID(i);
      ssid.trim();
      if (ssid.length() == 0) continue;
      const int32_t rssi = WiFi.RSSI(i);
      const int32_t ch = WiFi.channel(i);
      const wifi_auth_mode_t enc = WiFi.encryptionType(i);
      const bool isOpen = (enc == WIFI_AUTH_OPEN);
      bool merged = false;
      for (size_t k = 0; k < p4UpScanCount; ++k) {
        if (p4UpScanCache[k].ssid == ssid) {
          if (rssi > p4UpScanCache[k].rssi) {
            p4UpScanCache[k].rssi = rssi;
            p4UpScanCache[k].channel = ch;
            p4UpScanCache[k].open = isOpen;
            p4UpScanCache[k].authMode = (uint8_t)enc;
          }
          merged = true;
          break;
        }
      }
      if (!merged && p4UpScanCount < P4_UP_SCAN_MAX) {
        p4UpScanCache[p4UpScanCount++] = {ssid, rssi, ch, isOpen, (uint8_t)enc};
      }
    }
    // 按信号强度降序排序
    for (size_t i = 0; i < p4UpScanCount; ++i) {
      for (size_t j = i + 1; j < p4UpScanCount; ++j) {
        if (p4UpScanCache[j].rssi > p4UpScanCache[i].rssi) {
          P4UpScanEntry tmp = p4UpScanCache[i];
          p4UpScanCache[i] = p4UpScanCache[j];
          p4UpScanCache[j] = tmp;
        }
      }
    }
    WiFi.scanDelete();
    p4UpScanBusy = false;
    p4UpBgScanning = false;
    p4UpScanDoneMs = (uint32_t)millis();
    return;
  }
  // WIFI_SCAN_FAILED (-2)
  p4UpScanBusy = false;
  p4UpBgScanning = false;
}

// 仅记录 STA 断开原因码（纯原子写入，不发任何跨芯片 RPC），用于精准诊断密码错/无2.4G/握手超时。
static void p4UpEnsureEventHook() {
  if (p4UpEventHooked) return;
  p4UpEventHooked = true;
  WiFi.onEvent([](WiFiEvent_t event, WiFiEventInfo_t info) {
    if (event == ARDUINO_EVENT_WIFI_STA_DISCONNECTED) {
      p4UpLastDiscReason = info.wifi_sta_disconnected.reason;
    } else if (event == ARDUINO_EVENT_WIFI_STA_GOT_IP) {
      p4UpLastDiscReason = 0;
    }
  });
}

static void p4UpFormatDiscReason(uint8_t reason, char *buf, size_t len) {
  switch (reason) {
    case 201: snprintf(buf, len, "ssid-not-found-2.4g(201)"); break;
    case 2:   snprintf(buf, len, "auth-expire(2)"); break;
    case 202: snprintf(buf, len, "auth-failed(202)"); break;
    case 15:  snprintf(buf, len, "4way-timeout(15)"); break;
    case 204: snprintf(buf, len, "handshake-timeout(204)"); break;
    case 200: snprintf(buf, len, "beacon-timeout(200)"); break;
    case 4:   snprintf(buf, len, "assoc-expire(4)"); break;
    case 203: snprintf(buf, len, "assoc-failed(203)"); break;
    case 205: snprintf(buf, len, "connect-failed(205)"); break;
    default:  snprintf(buf, len, "disc-reason(%u)", (unsigned)reason); break;
  }
}

static int32_t p4UpCached2gChannel(const String &ssid) {
  for (size_t i = 0; i < p4UpScanCount; ++i) {
    if (p4UpScanCache[i].ssid == ssid && p4UpScanCache[i].channel >= 1 && p4UpScanCache[i].channel <= 13) {
      return p4UpScanCache[i].channel;
    }
  }
  return 0;
}

// STA 握手前 12 秒内通知 BLE 暂停空闲广播（不断开已连上的 App），减少 C6 单射频争抢。
static inline bool p4UpQuietBleActive() {
  if (!p4UpConnecting || p4UpConnected || p4UpConnectStartMs == 0u) return false;
  return (uint32_t)((uint32_t)millis() - p4UpConnectStartMs) < P4_UP_BLE_QUIET_MS;
}

static void p4UpBeginAttempt(uint32_t now) {
  p4UpEnsureEventHook();
  p4UpAttempts++;
  p4UpLastTryMs = now;
  p4UpConnectStartMs = now;
  p4UpLastDiscReason = 0;
  p4UpConnecting = true;
  if (WiFi.getMode() != WIFI_AP_STA) {
    if (!WiFi.mode(WIFI_AP_STA)) {
      p4UpConnecting = false;
      snprintf(p4UpLastErr, sizeof(p4UpLastErr), "mode-failed");
      return;
    }
  }
  // 同步应用射频协议限制（C6 下对 WIFI_IF_STA 关闭 802.11ax，避免 esp-hosted SDIO RX 溢出）
  p4WifiApplyRadioSettings();
  // 先干净断开旧 STA 状态（不关 Wi-Fi、不擦 NVS），给 C6 Hosted SDIO 留足 150ms 状态回收窗口。
  WiFi.disconnect(false, false);
  delay(150);
#ifndef P4CAN_HOSTED_C5
  // C6 单射频 Wi-Fi/BLE 共存：开启中继时放宽至 17.5 dBm，并改用共存友好的 MIN_MODEM，
  // 避免强行 WIFI_PS_NONE 与 NimBLE 抢射频导致四次握手丢包超时。
  (void)esp_wifi_set_max_tx_power(70);
  (void)esp_wifi_set_ps(WIFI_PS_MIN_MODEM);
#endif
  const bool hasPass = (p4UpPass.length() > 0);
  WiFi.setMinSecurity(hasPass ? WIFI_AUTH_WPA_PSK : WIFI_AUTH_OPEN);
  const int32_t cachedCh = p4UpCached2gChannel(p4UpSsid);
  if (cachedCh >= 1 && cachedCh <= 13) {
    WiFi.begin(p4UpSsid.c_str(), hasPass ? p4UpPass.c_str() : nullptr, cachedCh);
  } else {
    WiFi.begin(p4UpSsid.c_str(), hasPass ? p4UpPass.c_str() : nullptr);
  }
}

// 每秒调一次（loop()）。
static void p4UpLoop() {
  // OTA / 维护停车 / 网页大包下发期间冻结 STA 轮询与跨芯片 SDIO RPC，
  // 避免 Core 1 与 Core 0 WebServer/BLE 同时争抢 ESP-Hosted C6 SDIO 通道。
  static bool p4UpPsForcedNone = false;
  if (otaInProgress || canMaintenanceActive() || p4WifiLargeTxActive) {
#ifndef P4CAN_HOSTED_C5
    if (!p4UpPsForcedNone && p4UplinkWanted() && (otaInProgress || p4WifiLargeTxActive)) {
      (void)esp_wifi_set_ps(WIFI_PS_NONE);
      p4UpPsForcedNone = true;
    }
#endif
    return;
  }
  p4UpPsForcedNone = false;
  // 等待延迟热点真正启动且未休眠后再发起 STA 中继，避免冷启动抢跑被 StartAp 切回 ch1 打断。
  if (!p4NetworkApStarted || uWifiBootDeferred || uWifiAsleep) return;
  const uint32_t now = (uint32_t)millis();
  if (p4UpScanBusy) {
    p4UpScanPoll();
    return;  // 扫描期间暂缓发起 STA 连接，避免驱动状态冲突
  }

  if (!p4UplinkWanted()) {
    p4UpConnected = false;
    p4UpConnecting = false;
    p4UpNapt = false;
    p4UpSubnetConflictFlag = false;
    p4UpGwOk = false;
    p4UpNetOk = false;
    return;
  }

  // 仅在启用 Wi-Fi 中继时低频刷新信道，避免未开中继时每秒发无意义的跨芯片 SDIO RPC。
  static uint32_t lastChanSyncMs = 0;
  if ((uint32_t)(now - lastChanSyncMs) >= 5000u) {
    lastChanSyncMs = now;
    p4UpRealChannel = (int32_t)WiFi.channel();
  }

  if (p4UpPending) {
    p4UpPending = false;
    p4UpBeginAttempt(now);
    return;
  }

  const wl_status_t st = WiFi.status();
  const bool linked = (st == WL_CONNECTED) && (WiFi.localIP() != IPAddress(0, 0, 0, 0));
  p4UpGwOk = linked;
  p4UpNetOk = linked;
  if (linked) {
    p4UpConnecting = false;
    const bool conflict = p4UpCheckSubnetConflict();
    p4UpSubnetConflictFlag = conflict;
    if (!p4UpConnected) {
      p4UpConnected = true;
      p4UpConnectedMs = now;
      if (conflict) {
        p4UpNapt = false;
        snprintf(p4UpLastErr, sizeof(p4UpLastErr), "subnet-conflict");
      } else {
        p4UpLastErr[0] = '\0';
        // 先开转发，再改 DHCP 的 DNS：顺序反了会让已连上的客户端拿到旧 DNS。
        p4UpNapt = p4UpEnableNapt();
        p4UpSyncDns();
      }
    } else if (!conflict && !p4UpNapt) {
      p4UpNapt = p4UpEnableNapt();
    }
    return;
  }

  p4UpConnected = false;
  p4UpNapt = false;
  p4UpSubnetConflictFlag = false;

  const uint32_t elapsed = (uint32_t)(now - p4UpLastTryMs);
  const uint8_t discReason = p4UpLastDiscReason;
  if (discReason != 0u && elapsed >= 4000u) {
    p4UpFormatDiscReason(discReason, p4UpLastErr, sizeof(p4UpLastErr));
    p4UpLastDropReason = String(p4UpLastErr);
    p4UpConnecting = false;
  } else if (st == WL_NO_SSID_AVAIL && elapsed >= 4000u) {
    snprintf(p4UpLastErr, sizeof(p4UpLastErr), "ssid-not-found-2.4g");
    p4UpLastDropReason = "ssid-not-found-2.4g";
    p4UpConnecting = false;
  } else if (st == WL_CONNECT_FAILED && elapsed >= 4000u) {
    snprintf(p4UpLastErr, sizeof(p4UpLastErr), "auth-or-connect-failed");
    p4UpLastDropReason = "auth-or-connect-failed";
    p4UpConnecting = false;
  } else if (p4UpConnecting && elapsed >= P4_UP_RETRY_MS) {
    snprintf(p4UpLastErr, sizeof(p4UpLastErr), "connect-timeout");
    p4UpLastDropReason = "connect-timeout";
    p4UpConnecting = false;
  }

  if (elapsed >= P4_UP_RETRY_MS) {
    p4UpBeginAttempt(now);
  }
}

static String p4UpJsonEscape(const String &in) {
  String out;
  out.reserve(in.length() + 8);
  for (size_t i = 0; i < in.length(); ++i) {
    const char c = in[i];
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if ((unsigned char)c >= 0x20) out += c;
  }
  return out;
}

static String p4UpStatusJson() {
  String j = "{";
  j += "\"enabled\":"; j += p4UpEnabled ? "true" : "false";
  j += ",\"haveCfg\":"; j += p4UpHaveCfg ? "true" : "false";
  j += ",\"ssid\":\""; j += p4UpJsonEscape(p4UpSsid); j += "\"";
  j += ",\"connected\":"; j += p4UpConnected ? "true" : "false";
  j += ",\"connecting\":"; j += p4UpConnecting ? "true" : "false";
  j += ",\"napt\":"; j += p4UpNapt ? "true" : "false";
  j += ",\"subnetConflict\":"; j += p4UpSubnetConflictFlag ? "true" : "false";
  j += ",\"ip\":\""; j += p4UpConnected ? WiFi.localIP().toString() : String(""); j += "\"";
  j += ",\"gw\":\""; j += p4UpConnected ? WiFi.gatewayIP().toString() : String(""); j += "\"";
  j += ",\"apIp\":\""; j += WiFi.softAPIP().toString(); j += "\"";
  j += ",\"channel\":"; j += String((int)WiFi.channel());
  j += ",\"rssi\":"; j += p4UpConnected ? String((int)WiFi.RSSI()) : String("0");
  j += ",\"attempts\":"; j += (unsigned long)p4UpAttempts;
  j += ",\"upSec\":"; j += p4UpConnected ? (unsigned long)((millis() - p4UpConnectedMs) / 1000UL) : 0UL;
  j += ",\"stations\":"; j += String((int)WiFi.softAPgetStationNum());
  j += ",\"scanning\":"; j += p4UpScanBusy ? "true" : "false";
  j += ",\"error\":\""; j += p4UpJsonEscape(String(p4UpLastErr)); j += "\"";
  j += ",\"lastDropReason\":\""; j += p4UpJsonEscape(p4UpLastDropReason); j += "\"";
  j += "}";
  return j;
}

// ── 异步安全 Wi-Fi 扫描（不阻塞 HTTP、不中断 SoftAP）────────────────────────
static String p4UpScanJson(bool forceRefresh = false) {
  if (otaInProgress || canMaintenanceActive()) {
    return String("{\"ok\":false,\"supported\":true,\"scanning\":false,\"networks\":[],\"apList\":[],\"error\":\"ota-busy\"}");
  }
  p4UpScanPoll();
  const uint32_t now = (uint32_t)millis();
  const bool cacheFresh = (p4UpScanDoneMs != 0 && (uint32_t)(now - p4UpScanDoneMs) < P4_UP_SCAN_CACHE_TTL_MS);
  if (!p4UpScanBusy && (forceRefresh || !cacheFresh)) {
    if (WiFi.getMode() != WIFI_AP_STA) {
      WiFi.mode(WIFI_AP_STA);
    }
    // 如果 STA 正在卡死连接中，先暂停本次连接避免 ESP_ERR_WIFI_STATE 拒绝扫描
    if (!p4UpConnected && p4UpConnecting) {
      WiFi.disconnect(false, false);
      p4UpConnecting = false;
      p4UpLastTryMs = now;
    }
    WiFi.scanDelete();
    const int16_t ret = WiFi.scanNetworks(true, false, false, 120);
    if (ret == WIFI_SCAN_RUNNING) {
      p4UpScanBusy = true;
      p4UpBgScanning = true;
      p4UpScanStartMs = now;
    } else if (ret >= 0) {
      p4UpScanPoll();
    }
  }
  String arr = "[";
  for (size_t i = 0; i < p4UpScanCount; ++i) {
    if (i > 0) arr += ",";
    const P4UpScanEntry &e = p4UpScanCache[i];
    arr += "{\"ssid\":\""; arr += p4UpJsonEscape(e.ssid);
    arr += "\",\"rssi\":"; arr += String((int)e.rssi);
    arr += ",\"channel\":"; arr += String((int)e.channel);
    arr += ",\"open\":"; arr += e.open ? "true" : "false";
    arr += ",\"band\":\""; arr += (e.channel > 14 ? "5G" : "2.4G"); arr += "\"}";
  }
  arr += "]";
  String j = "{\"ok\":true,\"supported\":true,\"scanning\":";
  j += p4UpScanBusy ? "true" : "false";
  j += ",\"count\":"; j += String((unsigned long)p4UpScanCount);
  j += ",\"networks\":"; j += arr;
  j += ",\"apList\":"; j += arr;
  j += "}";
  return j;
}

// 稳定基线不启动独立 DNS 代理任务：DNS 由 p4UpSyncDns() 直接下发上游。
static void p4DnsFilterLoad() {}
static bool p4DnsFilterSave(uint8_t, bool, bool, const String &, bool, const String &) { return false; }
static String p4DnsFilterStatusJson() {
  return String("{\"ok\":true,\"supported\":false,\"mode\":0,\"probeSpoof\":false,\"blacklist\":\"\",\"whitelist\":\"\"}");
}
static void p4DnsProxyStartTask() {}
static uint32_t p4UpBackoffDelayMs(uint32_t) { return P4_UP_RETRY_MS; }
static bool p4DnsProbeSpoofEnabled() { return false; }
