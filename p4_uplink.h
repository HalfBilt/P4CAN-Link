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
// esp-hosted（P4 + C6），关掉 Wi-Fi 会把 Hosted 传输一起拆掉，页面上就再也
// 连不回来了。
// ═══════════════════════════════════════════════════════════════════════════

#include <esp_netif.h>
#include <Preferences.h>
#include "dhcpserver/dhcpserver.h"
#include "dhcpserver/dhcpserver_options.h"

#define P4_UP_NS "wifi"
#define P4_UP_SSID "up_ssid"
#define P4_UP_PASS "up_pass"
#define P4_UP_ON "up_on"
#define P4_UP_BOOT_GRACE_MS      4500u   // 启动前 4.5s 仅保纯 AP，确保手机第一时间搜到并稳定连上热点
#define P4_UP_CONNECT_TIMEOUT_MS 8000u   // 仅在扫描命中目标 SSID 后发起单信道关联（8s 上限）
#define P4_UP_SCAN_CH_MS         30u     // 单信道主动探测窗口（30ms << AP 信标周期 102.4ms，避免 C5 失步断连）
#define P4_UP_PROBE_GAP_IDLE_MS  260u    // 无 AP 客户端时每跳间隔 >=2 个完整信标周期
#define P4_UP_PROBE_GAP_BUSY_MS  1400u   // 有 AP 客户端时大幅拉长探测间隔，优先保障热点不断流
#define P4_UP_RELINK_DELAY_MS    15000u  // 已连上游掉线后先保热点稳定 15s 再温和探测
#define P4_UP_RETRY_STEP1_MS     30000u
#define P4_UP_RETRY_STEP2_MS     45000u
#define P4_UP_RETRY_STEP3_MS     60000u

static String p4UpSsid;
static String p4UpPass;
static bool p4UpEnabled = false;      // 用户打开过中继
static bool p4UpHaveCfg = false;
static bool p4UpPending = false;      // 需要发起探测/连接
static bool p4UpManualTrigger = false;// UI 手动触发（保存/连接）
static bool p4UpConnecting = false;   // 当前正处于定向信道 STA 关联窗口内
static bool p4UpConnected = false;
static bool p4UpNapt = false;
static bool p4UpDnsOk = false;
static bool p4UpProbeActive = false;  // 逐信道微切片探测中
static bool p4UpBgScanning = false;   // 本状态机发起了异步单信道 scan
static bool p4UpUiScanActive = false; // UI 触发 /api/wifi/scan，暂停后台探测避免抢占
static uint8_t p4UpLastChan = 0;      // 上次命中的信道，优先第一跳检测
static uint8_t p4UpProbeChans[24] = {};
static uint8_t p4UpProbeCount = 0;
static uint8_t p4UpProbeIdx = 0;
static uint32_t p4UpScanStepStartMs = 0;
static uint32_t p4UpUiScanStartMs = 0;
static uint32_t p4UpNextProbeMs = 0;
static uint32_t p4UpLastTryMs = 0;
static uint32_t p4UpAttemptStartMs = 0;
static uint32_t p4UpAttempts = 0;
static uint32_t p4UpMissStreak = 0;
static uint32_t p4UpConnectedMs = 0;
static uint32_t p4UpLastApEpoch = 0;
static volatile bool p4UpDnsNeedResync = false;
static char p4UpLastErr[40] = "";
static char p4UpApDnsStr[20] = "223.5.5.5";

static bool p4UplinkWanted() { return p4UpEnabled && p4UpHaveCfg; }

static void p4UpForceNoSleep() {
  WiFi.setSleep(false);
  (void)esp_wifi_set_ps(WIFI_PS_NONE);
}

static void p4UpEnterPureAp() {
  WiFi.disconnect(false, false);
  if (WiFi.getMode() != WIFI_AP) {
    (void)WiFi.mode(WIFI_AP);
    p4WifiApplyRadioSettings();
  }
  p4UpForceNoSleep();
}

static bool p4UpEnterApStaForProbe() {
  if (WiFi.getMode() != WIFI_AP_STA) {
    if (!WiFi.mode(WIFI_AP_STA)) {
      snprintf(p4UpLastErr, sizeof(p4UpLastErr), "mode-failed");
      return false;
    }
    WiFi.persistent(false);
    WiFi.setAutoReconnect(false);
    p4WifiApplyRadioSettings();
  }
  p4UpForceNoSleep();
  return true;
}

static void p4UpPauseStaQuietly() {
  // 保持 WIFI_AP_STA 接口常驻，仅断开 STA 尝试，避免 C5 在 AP<->AP_STA 切换时重建 SoftAP 踢掉手机
  WiFi.disconnect(false, false);
  p4UpForceNoSleep();
}

static void p4UpLoad() {
  Preferences p;
  if (!p.begin(P4_UP_NS, true)) return;
  p4UpSsid = p.getString(P4_UP_SSID, "");
  p4UpPass = p.getString(P4_UP_PASS, "");
  p4UpEnabled = p.getBool(P4_UP_ON, false);
  p.end();
  p4UpHaveCfg = p4UpSsid.length() > 0;
  p4UpManualTrigger = false;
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

// 打开 / 更新上游：只存配置并把探测排进队列，真正扫描与连接在 loop 里按单信道微切片执行。
static bool p4UpApply(const String &ssid, const String &pass) {
  if (ssid.length() == 0 || ssid.length() > 32 || pass.length() > 63) return false;
  p4UpSsid = ssid;
  p4UpPass = pass;
  p4UpHaveCfg = true;
  p4UpEnabled = true;
  p4UpPending = true;
  p4UpManualTrigger = true;
  p4UpProbeActive = false;
  p4UpConnecting = false;
  p4UpMissStreak = 0;
  p4UpLastChan = 0;
  p4UpConnectedMs = 0;
  p4UpLastErr[0] = '\0';
  return p4UpSave();
}

// 关闭中继：先关闭 AP 转发，再断开 STA 退回纯 AP。不动 AP 本身，页面不会掉线。
static void p4UpDisable() {
  p4UpEnabled = false;
  p4UpPending = false;
  p4UpManualTrigger = false;
  p4UpProbeActive = false;
  if (p4UpBgScanning && WiFi.scanComplete() != WIFI_SCAN_RUNNING) {
    WiFi.scanDelete();
  }
  p4UpBgScanning = false;
  p4UpConnecting = false;
  p4UpMissStreak = 0;
  p4UpConnected = false;
  p4UpNapt = false;
  p4UpDnsOk = false;
  p4UpConnectedMs = 0;
  p4UpLastErr[0] = '\0';
  p4DnsProxyUpdateRuntime(false, 0u);
  p4UpSave();
  WiFi.AP.enableNAPT(false);
  p4UpEnterPureAp();
  p4WifiApplyRadioSettings();
}

// 必须同时写入 AP 的 netif DNS 并将 ESP_NETIF_DOMAIN_NAME_SERVER 设成 OFFER_DNS 位掩码！
// 当域名过滤或联网检测伪装启用时，下发 P4 AP 地址作为客户端 DNS 由本机 UDP 53 代理；
// 否则直接下发上游 STA DNS，不经代理。
static bool p4UpSyncDns() {
  esp_netif_t *sta = WiFi.STA.netif();
  esp_netif_t *ap = WiFi.AP.netif();
  if (!sta || !ap) return false;

  const uint32_t selfApRaw = (uint32_t)p4WifiApIp();
  esp_netif_dns_info_t upDns = {};
  const bool staDnsValid = (esp_netif_get_dns_info(sta, ESP_NETIF_DNS_MAIN, &upDns) == ESP_OK) &&
                           upDns.ip.type == ESP_IPADDR_TYPE_V4 &&
                           upDns.ip.u_addr.ip4.addr != 0 &&
                           upDns.ip.u_addr.ip4.addr != selfApRaw &&
                           upDns.ip.u_addr.ip4.addr != (uint32_t)IPAddress(192, 168, 4, 1) &&
                           upDns.ip.u_addr.ip4.addr != (uint32_t)IPAddress(100, 100, 1, 1);
  if (!staDnsValid) {
    upDns = {};
    upDns.ip.type = ESP_IPADDR_TYPE_V4;
    upDns.ip.u_addr.ip4.addr = (uint32_t)IPAddress(223, 5, 5, 5);
  }
  const uint32_t upstreamRaw = upDns.ip.u_addr.ip4.addr;
  p4DnsProxyUpdateRuntime(p4UpConnected || WiFi.status() == WL_CONNECTED, upstreamRaw);

  esp_netif_dns_info_t apMain = upDns;
  esp_netif_dns_info_t apBackup = {};
  apBackup.ip.type = ESP_IPADDR_TYPE_V4;
  if (p4DnsFilterActive()) {
    apMain = {};
    apMain.ip.type = ESP_IPADDR_TYPE_V4;
    apMain.ip.u_addr.ip4.addr = selfApRaw;
    apBackup.ip.u_addr.ip4.addr = selfApRaw;
  } else {
    apBackup.ip.u_addr.ip4.addr = (upstreamRaw == (uint32_t)IPAddress(223, 5, 5, 5))
                                      ? (uint32_t)IPAddress(8, 8, 8, 8)
                                      : (uint32_t)IPAddress(223, 5, 5, 5);
  }

  const uint8_t *b = (const uint8_t *)&apMain.ip.u_addr.ip4.addr;
  snprintf(p4UpApDnsStr, sizeof(p4UpApDnsStr), "%u.%u.%u.%u", b[0], b[1], b[2], b[3]);

  (void)esp_netif_set_dns_info(ap, ESP_NETIF_DNS_MAIN, &apMain);
  (void)esp_netif_set_dns_info(ap, ESP_NETIF_DNS_BACKUP, &apBackup);

  const esp_err_t stopErr = esp_netif_dhcps_stop(ap);
  dhcps_offer_t offer = OFFER_DNS;
  const esp_err_t optErr = esp_netif_dhcps_option(
      ap, ESP_NETIF_OP_SET, ESP_NETIF_DOMAIN_NAME_SERVER, &offer, sizeof(offer));
  const esp_err_t startErr = esp_netif_dhcps_start(ap);
  return (stopErr == ESP_OK || stopErr == ESP_ERR_ESP_NETIF_DHCP_ALREADY_STOPPED) &&
         optErr == ESP_OK &&
         (startErr == ESP_OK || startErr == ESP_ERR_ESP_NETIF_DHCP_ALREADY_STARTED);
}

static bool p4UpCheckSubnetConflict() {
  const uint32_t staNet = (uint32_t)WiFi.localIP() & (uint32_t)WiFi.subnetMask();
  const uint32_t apMask = (uint32_t)IPAddress(255, 255, 255, 0);
  const uint32_t apNet = (uint32_t)WiFi.softAPIP() & apMask;
  if (staNet != 0 && staNet == apNet) {
    snprintf(p4UpLastErr, sizeof(p4UpLastErr), "subnet-conflict");
    return true;
  }
  return false;
}

static bool p4UpEnableNapt() {
  esp_netif_t *sta = WiFi.STA.netif();
  esp_netif_t *ap = WiFi.AP.netif();
  if (!sta || !ap) return false;
  (void)p4UpCheckSubnetConflict();
  // 将上游 STA 设为 lwIP 默认路由出口（ESP-Hosted AP->STA 转发依赖 netif_default）。
  (void)WiFi.STA.setDefault();
  if (WiFi.AP.enableNAPT(true)) return true;
  return esp_netif_napt_enable(ap) == ESP_OK;
}

static String p4UpJsonEscape(const String &in) {
  String out;
  out.reserve(in.length() + 4);
  for (size_t i = 0; i < in.length(); ++i) {
    const char c = in[i];
    if (c == '"' || c == '\\') { out += '\\'; out += c; }
    else if (c == '\n') out += "\\n";
    else if (c == '\r') out += "\\r";
    else if (c == '\t') out += "\\t";
    else if ((uint8_t)c >= 0x20u) out += c;
  }
  return out;
}

static bool p4UpEnsureStaScanMode() {
  if (!p4NetworkBeginWifi()) return false;
  const wifi_mode_t m = WiFi.getMode();
  if (m != WIFI_AP_STA) {
    if (!WiFi.mode(WIFI_AP_STA)) {
      snprintf(p4UpLastErr, sizeof(p4UpLastErr), "mode-failed");
      return false;
    }
    p4WifiApplyRadioSettings();
  }
  return true;
}

static void p4UpBuildProbeList(bool limitForBusyAp = false) {
  static const uint8_t kProbeOrder[] = {
    1, 6, 11,
    149, 153, 157, 161, 165, 36, 40, 44, 48,
    2, 3, 4, 5, 7, 8, 9, 10, 12, 13
  };
  p4UpProbeCount = 0;
  const int32_t apCh = WiFi.channel();
  const bool apIs5g = (apCh > 14);
  auto addChan = [&](uint8_t ch) {
    if (ch == 0 || !p4WifiChannelValidForBand(ch, p4WifiBandCfg)) return;
    for (uint8_t i = 0; i < p4UpProbeCount; ++i) {
      if (p4UpProbeChans[i] == ch) return;
    }
    if (p4UpProbeCount < (uint8_t)sizeof(p4UpProbeChans)) {
      p4UpProbeChans[p4UpProbeCount++] = ch;
    }
  };
  if (p4UpLastChan > 0) addChan(p4UpLastChan);
  if (limitForBusyAp) {
    // SoftAP 有客户端连接且非首轮探测时，仅同频段少数主信道轻量扫描，避免跨频扫网拖垮 C5 AP
    static const uint8_t kFast2g[] = {1, 6, 11};
    static const uint8_t kFast5g[] = {36, 149, 44, 157};
    if (apIs5g) {
      for (size_t i = 0; i < sizeof(kFast5g); ++i) addChan(kFast5g[i]);
    } else {
      for (size_t i = 0; i < sizeof(kFast2g); ++i) addChan(kFast2g[i]);
    }
    if (p4UpProbeCount > 4) p4UpProbeCount = 4;
  } else {
    for (size_t i = 0; i < sizeof(kProbeOrder); ++i) {
      addChan(kProbeOrder[i]);
    }
  }
  if (p4UpProbeCount == 0) {
    addChan(1);
    addChan(6);
    addChan(11);
  }
}

static void p4UpBeginStaChannel(int32_t ch, const uint8_t *bssid) {
  WiFi.persistent(false);
  WiFi.setAutoReconnect(false);
  p4UpForceNoSleep();
  WiFi.setScanMethod(WIFI_FAST_SCAN);
  if (ch > 0 && bssid != nullptr) {
    if (p4UpPass.length() > 0) WiFi.begin(p4UpSsid.c_str(), p4UpPass.c_str(), ch, bssid, true);
    else WiFi.begin(p4UpSsid.c_str(), nullptr, ch, bssid, true);
  } else {
    if (p4UpPass.length() > 0) WiFi.begin(p4UpSsid.c_str(), p4UpPass.c_str());
    else WiFi.begin(p4UpSsid.c_str());
  }
  p4UpConnecting = true;
  p4UpAttemptStartMs = (uint32_t)millis();
}

// 异步扫描附近 Wi-Fi（不阻塞 Web / CAN 任务）。
static String p4UpScanJson() {
  // 暂停后台微切片探测，优先响应页面主动全信道扫描
  p4UpProbeActive = false;
  if (p4UpBgScanning) {
    const int bg = WiFi.scanComplete();
    if (bg == WIFI_SCAN_RUNNING) {
      p4UpUiScanActive = true;
      p4UpUiScanStartMs = (uint32_t)millis();
      return "{\"ok\":true,\"scanning\":true,\"networks\":[]}";
    }
    if (bg >= 0) WiFi.scanDelete();
    p4UpBgScanning = false;
  }
  if (!p4UpEnsureStaScanMode()) {
    p4UpUiScanActive = false;
    return "{\"ok\":false,\"error\":\"wifi-mode-failed\",\"scanning\":false,\"networks\":[]}";
  }
  p4UpForceNoSleep();
  int n = WiFi.scanComplete();
  if (n == WIFI_SCAN_FAILED) {
    // 尚未开始或上次已清理：启动一次异步扫描
    p4UpUiScanActive = true;
    p4UpUiScanStartMs = (uint32_t)millis();
    const int started = WiFi.scanNetworks(true, false);
    if (started == WIFI_SCAN_RUNNING) {
      return "{\"ok\":true,\"scanning\":true,\"networks\":[]}";
    }
    n = started;
  }
  if (n == WIFI_SCAN_RUNNING) {
    p4UpUiScanActive = true;
    return "{\"ok\":true,\"scanning\":true,\"networks\":[]}";
  }
  if (n < 0) {
    p4UpUiScanActive = false;
    return "{\"ok\":false,\"error\":\"scan-failed\",\"scanning\":false,\"networks\":[]}";
  }

  // 按信号强度降序、按 SSID 去重（保留信号最强条目）
  const int count = n;
  int idx[32];
  int kept = 0;
  for (int i = 0; i < count; ++i) {
    String s = WiFi.SSID(i);
    if (s.length() == 0) continue;
    bool dup = false;
    for (int k = 0; k < kept; ++k) {
      if (WiFi.SSID(idx[k]) == s) {
        if (WiFi.RSSI(i) > WiFi.RSSI(idx[k])) idx[k] = i;
        dup = true;
        break;
      }
    }
    if (!dup && kept < 32) idx[kept++] = i;
  }
  for (int i = 0; i < kept; ++i) {
    for (int j = i + 1; j < kept; ++j) {
      if (WiFi.RSSI(idx[j]) > WiFi.RSSI(idx[i])) {
        const int tmp = idx[i];
        idx[i] = idx[j];
        idx[j] = tmp;
      }
    }
  }

  String j = "{\"ok\":true,\"scanning\":false,\"networks\":[";
  for (int k = 0; k < kept; ++k) {
    const int i = idx[k];
    if (k > 0) j += ",";
    const bool open = (WiFi.encryptionType(i) == WIFI_AUTH_OPEN);
    const int ch = (int)WiFi.channel(i);
    j += "{\"ssid\":\"";
    j += p4UpJsonEscape(WiFi.SSID(i));
    j += "\",\"rssi\":";
    j += String((int)WiFi.RSSI(i));
    j += ",\"ch\":";
    j += String(ch);
    j += ",\"band\":\"";
    j += (ch > 14) ? "5G" : "2.4G";
    j += "\",\"open\":";
    j += open ? "true" : "false";
    j += "}";
  }
  j += "]}";
  WiFi.scanDelete();
  p4UpUiScanActive = false;
  return j;
}

static uint32_t p4UpBackoffDelayMs(uint32_t misses) {
  if (misses <= 1u) return P4_UP_RETRY_STEP1_MS;
  if (misses == 2u) return P4_UP_RETRY_STEP2_MS;
  return P4_UP_RETRY_STEP3_MS;
}

// 由 loop() 动态按返回间隔推进：单信道 40ms 探测后即刻回主信道，未命中则切回纯 WIFI_AP 退避。
static uint32_t p4UpLoop() {
  const uint32_t now = (uint32_t)millis();

  // OTA 或总线维护期间停止 STA 扫描与重连，避免单射频抢占信道导致断线。
  if (otaInProgress || canMaintenanceActive()) {
    p4UpProbeActive = false;
    p4UpManualTrigger = false;
    if (p4UpBgScanning && WiFi.scanComplete() != WIFI_SCAN_RUNNING) {
      WiFi.scanDelete();
      p4UpBgScanning = false;
    }
    if (p4UpConnecting) {
      WiFi.disconnect(false, false);
      p4UpConnecting = false;
    }
    return 1000u;
  }

  if (!p4UplinkWanted()) {
    p4UpConnected = false;
    p4UpConnecting = false;
    p4UpProbeActive = false;
    p4UpManualTrigger = false;
    p4UpMissStreak = 0;
    if (p4UpBgScanning && WiFi.scanComplete() != WIFI_SCAN_RUNNING) {
      WiFi.scanDelete();
      p4UpBgScanning = false;
    }
    if (!p4UpUiScanActive && WiFi.getMode() != WIFI_AP && WiFi.scanComplete() != WIFI_SCAN_RUNNING) {
      p4UpEnterPureAp();
    }
    p4DnsProxyUpdateRuntime(false, 0u);
    return 1000u;
  }

  const bool linked = (WiFi.status() == WL_CONNECTED);
  if (linked) {
    p4UpConnecting = false;
    p4UpProbeActive = false;
    p4UpPending = false;
    p4UpManualTrigger = false;
    if (p4UpBgScanning && WiFi.scanComplete() != WIFI_SCAN_RUNNING) {
      WiFi.scanDelete();
      p4UpBgScanning = false;
    }
    p4UpMissStreak = 0;
    const int32_t curCh = WiFi.channel();
    if (curCh > 0 && curCh < 255) p4UpLastChan = (uint8_t)curCh;
    const bool apRestarted = (p4NetworkApConfigEpoch != p4UpLastApEpoch);
    if (!p4UpConnected || apRestarted || p4UpDnsNeedResync) {
      p4UpConnected = true;
      p4UpConnectedMs = (apRestarted || p4UpDnsNeedResync) && p4UpConnectedMs ? p4UpConnectedMs : now;
      p4UpLastApEpoch = p4NetworkApConfigEpoch;
      p4UpDnsNeedResync = false;
      p4UpLastErr[0] = '\0';
      p4UpDnsOk = p4UpSyncDns();
      p4UpNapt = p4UpEnableNapt();
    } else if (!p4UpNapt || !p4UpDnsOk || !WiFi.STA.isDefault()) {
      if (!p4UpDnsOk) p4UpDnsOk = p4UpSyncDns();
      p4UpNapt = p4UpEnableNapt();
    }
    return 1000u;
  }

  if (p4UpConnected || p4UpNapt) {
    // 热点离线后关闭 AP 转发与 DNS 代理，同时维持 WIFI_AP_STA 不折腾 SoftAP 状态机，稳定保活热点。
    WiFi.AP.enableNAPT(false);
    p4UpConnected = false;
    p4UpNapt = false;
    p4UpDnsOk = false;
    p4DnsProxyUpdateRuntime(false, 0u);
    p4UpPauseStaQuietly();
    p4UpLastTryMs = now;
    p4UpMissStreak = 0;
    snprintf(p4UpLastErr, sizeof(p4UpLastErr), "ap-disconnected");
    return 1000u;
  }

  if (p4UpUiScanActive) {
    const int uiScan = WiFi.scanComplete();
    if (uiScan == WIFI_SCAN_RUNNING || (uint32_t)(now - p4UpUiScanStartMs) < 8000u) {
      return 1000u;
    }
    if (uiScan >= 0) WiFi.scanDelete();
    p4UpUiScanActive = false;
  }

  // 定向信道 STA 关联进行中：仅在确认热点存在后才会进入该状态。
  if (p4UpConnecting) {
    const wl_status_t st = WiFi.status();
    const uint32_t elapsed = (uint32_t)(now - p4UpAttemptStartMs);
    const bool hardFail = (st == WL_CONNECT_FAILED || st == WL_NO_SSID_AVAIL) && elapsed >= 1500u;
    if (!hardFail && elapsed < P4_UP_CONNECT_TIMEOUT_MS) {
      return 500u;
    }
    p4UpConnecting = false;
    p4UpManualTrigger = false;
    p4UpMissStreak++;
    p4UpLastTryMs = now;
    p4UpPauseStaQuietly();
    snprintf(p4UpLastErr, sizeof(p4UpLastErr), "%s", hardFail ? "auth-or-ap-fail" : "connect-timeout");
    return 1000u;
  }

  // 正在执行单信道定向微扫描（30ms 主动探测）：读取结果后马上释放。
  if (p4UpBgScanning) {
    const int n = WiFi.scanComplete();
    if (n == WIFI_SCAN_RUNNING) {
      if ((uint32_t)(now - p4UpScanStepStartMs) < 1500u) {
        return 100u;
      }
      WiFi.scanDelete();
      p4UpBgScanning = false;
    } else {
      int bestIdx = -1;
      int bestRssi = -999;
      if (n > 0) {
        for (int i = 0; i < n; ++i) {
          if (WiFi.SSID(i) == p4UpSsid && WiFi.RSSI(i) > bestRssi) {
            bestRssi = WiFi.RSSI(i);
            bestIdx = i;
          }
        }
      }
      if (bestIdx >= 0) {
        const int32_t foundCh = (int32_t)WiFi.channel(bestIdx);
        uint8_t foundBssid[6] = {};
        const uint8_t *rawBssid = WiFi.BSSID(bestIdx);
        const bool hasBssid = (rawBssid != nullptr);
        if (hasBssid) memcpy(foundBssid, rawBssid, sizeof(foundBssid));
        if (foundCh > 0 && foundCh < 255) p4UpLastChan = (uint8_t)foundCh;
        WiFi.scanDelete();
        p4UpBgScanning = false;
        p4UpProbeActive = false;
        p4UpBeginStaChannel(foundCh, hasBssid ? foundBssid : nullptr);
        return 500u;
      }
      if (n >= 0) WiFi.scanDelete();
      p4UpBgScanning = false;
    }

    p4UpProbeIdx++;
    if (p4UpProbeIdx < p4UpProbeCount) {
      const bool busyAp = (WiFi.softAPgetStationNum() > 0) && !p4UpManualTrigger;
      const uint32_t gap = busyAp ? P4_UP_PROBE_GAP_BUSY_MS : P4_UP_PROBE_GAP_IDLE_MS;
      p4UpNextProbeMs = now + gap;
      return gap;
    }
    // 整轮未扫到热点：仅断开 STA 进入长退避，不再反复折腾 WiFi.mode(WIFI_AP) 保持热点零抖动
    p4UpProbeActive = false;
    p4UpManualTrigger = false;
    p4UpMissStreak++;
    p4UpLastTryMs = now;
    p4UpPauseStaQuietly();
    if (!p4UpLastErr[0] || strcmp(p4UpLastErr, "ap-not-found-backoff") != 0) {
      snprintf(p4UpLastErr, sizeof(p4UpLastErr), "ap-not-found-backoff");
    }
    return 1000u;
  }

  // 启动/手动保存/定时重连触发点
  if (p4UpPending) {
    if (!p4UpManualTrigger && now < P4_UP_BOOT_GRACE_MS) {
      if (WiFi.getMode() != WIFI_AP) p4UpEnterPureAp();
      return 1000u;
    }
    p4UpPending = false;
    p4UpAttempts++;
    p4UpLastTryMs = now;
    p4UpBuildProbeList(false);
    p4UpProbeActive = (p4UpProbeCount > 0);
    p4UpProbeIdx = 0;
    p4UpNextProbeMs = now;
  } else if (!p4UpProbeActive) {
    const uint32_t retryDelay = (p4UpMissStreak == 0) ? P4_UP_RELINK_DELAY_MS : p4UpBackoffDelayMs(p4UpMissStreak);
    if ((uint32_t)(now - p4UpLastTryMs) < retryDelay) {
      return 1000u;
    }
    p4UpAttempts++;
    p4UpLastTryMs = now;
    const bool busyAp = (WiFi.softAPgetStationNum() > 0) && !p4UpManualTrigger && p4UpMissStreak >= 1u;
    p4UpBuildProbeList(busyAp);
    p4UpProbeActive = (p4UpProbeCount > 0);
    p4UpProbeIdx = 0;
    p4UpNextProbeMs = now;
  }

  if (p4UpProbeActive) {
    if ((int32_t)(now - p4UpNextProbeMs) < 0) {
      const uint32_t rem = (uint32_t)(p4UpNextProbeMs - now);
      return rem < 1000u ? rem : 1000u;
    }
    if (WiFi.scanComplete() == WIFI_SCAN_RUNNING) return 100u;
    if (WiFi.scanComplete() >= 0) WiFi.scanDelete();
    if (!p4UpEnterApStaForProbe()) {
      p4UpProbeActive = false;
      p4UpManualTrigger = false;
      p4UpMissStreak++;
      p4UpLastTryMs = now;
      return 1000u;
    }
    const int started = WiFi.scanNetworks(
        true, true, false, P4_UP_SCAN_CH_MS,
        (uint8_t)p4UpProbeChans[p4UpProbeIdx], p4UpSsid.c_str());
    if (started == WIFI_SCAN_FAILED) {
      p4UpProbeIdx++;
      if (p4UpProbeIdx >= p4UpProbeCount) {
        p4UpProbeActive = false;
        p4UpManualTrigger = false;
        p4UpMissStreak++;
        p4UpLastTryMs = now;
        p4UpPauseStaQuietly();
        return 1000u;
      }
      p4UpNextProbeMs = now + 50u;
      return 50u;
    }
    p4UpBgScanning = true;
    p4UpScanStepStartMs = now;
    return (started == WIFI_SCAN_RUNNING) ? 100u : 50u;
  }

  return 1000u;
}

static String p4UpStatusJson() {
  String j = "{";
  j += "\"enabled\":"; j += p4UpEnabled ? "true" : "false";
  j += ",\"haveCfg\":"; j += p4UpHaveCfg ? "true" : "false";
  j += ",\"ssid\":\""; j += p4UpJsonEscape(p4UpSsid); j += "\"";
  j += ",\"connected\":"; j += p4UpConnected ? "true" : "false";
  j += ",\"napt\":"; j += p4UpNapt ? "true" : "false";
  j += ",\"dnsOk\":"; j += p4UpDnsOk ? "true" : "false";
  j += ",\"apDns\":\""; j += p4UpApDnsStr; j += "\"";
  j += ",\"ip\":\""; j += p4UpConnected ? WiFi.localIP().toString() : String(""); j += "\"";
  j += ",\"gw\":\""; j += p4UpConnected ? WiFi.gatewayIP().toString() : String(""); j += "\"";
  j += ",\"dns\":\""; j += p4UpConnected ? WiFi.dnsIP(0).toString() : String(""); j += "\"";
  j += ",\"rssi\":"; j += p4UpConnected ? String((int)WiFi.RSSI()) : String("0");
  j += ",\"attempts\":"; j += (unsigned long)p4UpAttempts;
  j += ",\"upSec\":"; j += p4UpConnected ? (unsigned long)((millis() - p4UpConnectedMs) / 1000UL) : 0UL;
  j += ",\"stations\":"; j += String((int)WiFi.softAPgetStationNum());
  j += ",\"error\":\""; j += p4UpLastErr; j += "\"";
  j += "}";
  return j;
}
