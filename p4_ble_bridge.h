#pragma once
// ═══════════════════════════════════════════════════════════════════════════
// P4CAN Link BLE 控制桥（PCAN GATT 外设服务）
// ═══════════════════════════════════════════════════════════════════════════
// 协议参考：baicyber/P4can-Bluetooth（GATT 服务前缀 5043414e "PCAN"）
//
//   Service 5043414e-0001-…  CMD(写) 5043414e-0002-…  RSP(通知) 5043414e-0003-…
//   OTA(写无响应) 5043414e-0004-…  INFO(读) 5043414e-0005-…
//
// 设计要点：
//   · 独占 BLEDevice GATT server（蓝牙外设已清理，不做主机扫描或 deinit）；
//     只有 AP 首次起来后（p4NetworkAllowsBle()）才允许启动，避免抢 ESP-Hosted。
//   · 文本命令（每行一条，'\n' 结尾）：
//       ping / who / st / set k=v … / reboot
//       api <id> <METHOD> <path> [<bodyLen>] / apib <id> <chunk> / apie <id> / apic <id>
//       ota begin size=<n> crc=<hex> / ota status / ota done / ota abort
//   · HTTP-over-BLE 隧道：把 GATT 请求转发到板子自己的 127.0.0.1:80 Web API，
//     应答按 `j <id> <code> <len>` + 原始 body + `j <id> end` 分片回传。
//   · OTA 特征：绝对偏移帧 [offset u32 LE][payload ≤ 480B]，CRC32 增量校验。
// ═══════════════════════════════════════════════════════════════════════════

#include <Arduino.h>
#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEServer.h>
#include <BLE2902.h>
#include <Update.h>
#include <WiFi.h>
#include <WiFiClient.h>
#include <esp_heap_caps.h>
#if defined(CONFIG_NIMBLE_ENABLED)
#include <host/ble_hs.h>
#include <host/ble_hs_mbuf.h>
#include <host/ble_gatt.h>
#endif

#define P4BLE_SVC_UUID    "5043414e-0001-4e00-8000-00805f9b34fb"
#define P4BLE_CMD_UUID    "5043414e-0002-4e00-8000-00805f9b34fb"
#define P4BLE_RSP_UUID    "5043414e-0003-4e00-8000-00805f9b34fb"
#define P4BLE_OTA_UUID    "5043414e-0004-4e00-8000-00805f9b34fb"
#define P4BLE_INFO_UUID   "5043414e-0005-4e00-8000-00805f9b34fb"
#define P4BLE_DEVICE_NAME "P4CAN-Link"
#define P4BLE_PROTO_VER   1
#define P4BLE_OTA_MAX_PAYLOAD 480u
#define P4BLE_OTA_MAX_SIZE (5u * 1024u * 1024u)
// BLE 隧道响应体上限 96 KiB：避免 200~416 KiB 超大诊断包经 GATT Notify 持续打满 ESP-Hosted C6 SDIO 导致蓝牙与 Wi-Fi 同时掉线
#define P4BLE_API_MAX_BODY (96u * 1024u)
#define P4BLE_CMD_MAX_LINE 640u

// ── 状态 ────────────────────────────────────────────────────────────────────
static BLEServer *p4BleServer = nullptr;
static BLECharacteristic *p4BleCmdChar = nullptr;
static BLECharacteristic *p4BleRspChar = nullptr;
static BLECharacteristic *p4BleOtaChar = nullptr;
static BLECharacteristic *p4BleInfoChar = nullptr;
static volatile uint16_t p4BleMtu = 23;
static volatile uint16_t p4BleConnId = 0xFFFFu;
static volatile bool p4BleConnected = false;
static volatile bool p4BleBridgeStarted = false;
static volatile bool p4BlePausedForWifiOta = false;
static TaskHandle_t p4BleBridgeTaskHandle = nullptr;
static uint32_t p4BleCmdCount = 0, p4BleApiCount = 0, p4BleApiFail = 0;
static uint32_t p4BleAdvKickCount = 0, p4BleGhostResetCount = 0;
static volatile uint32_t p4BleLinkGen = 0;
static volatile uint32_t p4BleAdvRetryAtMs = 0;

// Wi-Fi OTA 启动前强制静默 BLE：停广播 + 主动断开已连客户端 + 等待 C6 HCI/SDIO 排空，
// 彻底杜绝蓝牙/Wi-Fi 共存状态下 2.4GHz 单射频与 SDIO 通道争抢导致上传卡死。
static void p4BleQuiesceForWifiOta(uint32_t waitMs) {
  if (!p4BleBridgeStarted) return;
  const bool hadLink = p4BleConnected;
  if (BLEDevice::getInitialized()) {
    BLEDevice::stopAdvertising();
    const uint16_t cid = p4BleConnId;
    if (hadLink && p4BleServer && cid != 0xFFFFu) {
      p4BleServer->disconnect(cid);
    }
  }
  const uint32_t startMs = (uint32_t)millis();
  while ((!p4BlePausedForWifiOta || p4BleConnected) &&
         (uint32_t)((uint32_t)millis() - startMs) < waitMs) {
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  if (hadLink) {
    // 给 ESP-Hosted C6 留出 150ms 释放 BLE ACL/HCI 缓冲，再开始大流量 Wi-Fi 接收
    vTaskDelay(pdMS_TO_TICKS(150));
  }
}
static SemaphoreHandle_t p4BleTxMutex = nullptr;
static portMUX_TYPE p4BleTxMuxInit = portMUX_INITIALIZER_UNLOCKED;

static SemaphoreHandle_t p4BleGetTxMutex() {
  if (!p4BleTxMutex) {
    portENTER_CRITICAL(&p4BleTxMuxInit);
    if (!p4BleTxMutex) p4BleTxMutex = xSemaphoreCreateRecursiveMutex();
    portEXIT_CRITICAL(&p4BleTxMuxInit);
  }
  return p4BleTxMutex;
}

struct P4BleTxGuard {
  SemaphoreHandle_t h;
  P4BleTxGuard() : h(p4BleGetTxMutex()) {
    if (h) xSemaphoreTakeRecursive(h, portMAX_DELAY);
  }
  ~P4BleTxGuard() { if (h) xSemaphoreGiveRecursive(h); }
};

// ── 命令队列（BLE 回调 → 桥任务）────────────────────────────────────────────
struct P4BleCmdMsg {
  uint16_t len;
  uint8_t data[P4BLE_CMD_MAX_LINE];
};
static QueueHandle_t p4BleCmdQueue = nullptr;

// ── OTA 帧队列 ──────────────────────────────────────────────────────────────
struct P4BleOtaMsg {
  uint32_t offset;
  uint16_t len;
  uint8_t data[P4BLE_OTA_MAX_PAYLOAD];
};
static QueueHandle_t p4BleOtaQueue = nullptr;
static volatile bool p4BleOtaActive = false;
static uint32_t p4BleOtaSize = 0, p4BleOtaWritten = 0, p4BleOtaCrc = 0, p4BleOtaCrcExpected = 0;
static uint32_t p4BleOtaLastNotify = 0, p4BleOtaStartMs = 0, p4BleOtaLastWriteMs = 0, p4BleOtaLastExpectMs = 0;

static inline size_t p4BleChunkSize() {
  // 对齐官方 P4Link：单通知包上限 191 B（MTU 247 协商失败退回 23 时按 20 B）。
  // 小包在 ESP-Hosted SDIO 通道上排空快、延迟低，也不会挤爆 NimBLE mbuf 池。
  const uint16_t mtu = p4BleMtu;
  size_t chunk = (mtu > 23) ? (size_t)(mtu - 3) : 20u;
  if (chunk > 191u) chunk = 191u;
  return chunk;
}

static uint32_t p4BleCrc32Update(uint32_t crc, const uint8_t *d, size_t n) {
  crc = ~crc;
  while (n--) {
    crc ^= *d++;
    for (uint8_t i = 0; i < 8; i++)
      crc = (crc >> 1) ^ (0xEDB88320u & (uint32_t)(-(int32_t)(crc & 1u)));
  }
  return ~crc;
}

// ── RSP 通知（单 0003 普通 Notify，对齐官方 P4Link 订阅 0x0001 模型）───────────
// 官方流畅的关键不在 Indicate，而在「单包 191B + 流控不丢片」：
// Arduino notify() 对 ble_gatts_notify_custom 的返回码完全丢弃（ENOMEM 时静默丢片），
// 而 notify(false) 在 Arduino 3.3.12 中共享信号量且 setIndicateWait 从不写表，超时/报错后
// 会乱序或整包丢弃。这里直接调用 NimBLE 的 ble_gatts_notify_custom：
//   · 文档明确保证无论 rc 为何都会消费（释放）om，因此失败时只需稍后重试，不可手动 free；
//   · ENOMEM / EBUSY / mbuf 分配失败时延时 4ms 重试（最长 2s），绝不丢一个字节；
//   · 每片之间让出 1ms，给 NimBLE host -> VHCI/SDIO -> C6 控制器留出排空窗口。
static bool p4BlePushNotifyChunk(const uint8_t *data, size_t n, uint32_t expectedGen = 0u) {
#if defined(CONFIG_NIMBLE_ENABLED)
  if (!p4BleServer || !p4BleRspChar) return false;
  const uint16_t connHandle = p4BleServer->getConnId();
  if (connHandle == BLE_HS_CONN_HANDLE_NONE) return false;
  for (int attempt = 0; attempt < 150 && p4BleConnected; ++attempt) {
    if (expectedGen && __atomic_load_n(&p4BleLinkGen, __ATOMIC_ACQUIRE) != expectedGen) return false;
    os_mbuf *om = ble_hs_mbuf_from_flat(data, (uint16_t)n);
    if (!om) {
      vTaskDelay(pdMS_TO_TICKS(4));
      continue;
    }
    const int rc = ble_gatts_notify_custom(connHandle, p4BleRspChar->getHandle(), om);
    if (rc == 0) return true;
    // BLE_HS_ENOMEM(6) / BLE_HS_EBUSY(15) / 控制器流控：退避重试，包绝不丢。
    vTaskDelay(pdMS_TO_TICKS(4));
  }
  return false;
#else
  (void)expectedGen;
  p4BleRspChar->setValue((uint8_t *)data, n);
  p4BleRspChar->notify();
  vTaskDelay(pdMS_TO_TICKS(4));
  return true;
#endif
}

static void p4BleNotifyRaw(const uint8_t *data, size_t len, uint32_t expectedGen = 0u) {
  if (!data || !len || !p4BleConnected || !p4BleRspChar) return;
  P4BleTxGuard lock;
  const size_t chunk = p4BleChunkSize();
  const bool largePayload = (len > 2048u);
  size_t off = 0;
  uint32_t sentPkts = 0;
  while (off < len && p4BleConnected) {
    if (expectedGen && __atomic_load_n(&p4BleLinkGen, __ATOMIC_ACQUIRE) != expectedGen) break;
    size_t n = len - off;
    if (n > chunk) n = chunk;
    if (!p4BlePushNotifyChunk(data + off, n, expectedGen)) break;
    off += n;
    sentPkts++;
    if (off < len) {
      // 大包（如诊断导出）适当放缓节奏，给 ESP-Hosted C6 SDIO（Wi-Fi + BLE 共用通道）留出排空窗口
      if (largePayload) {
        vTaskDelay(pdMS_TO_TICKS((sentPkts % 4u == 0u) ? 5u : 2u));
      } else {
        vTaskDelay(pdMS_TO_TICKS(1));
      }
    }
  }
}

static void p4BleNotifyLine(const char *line) {
  if (!line) return;
  p4BleNotifyRaw((const uint8_t *)line, strlen(line));
}

static void p4BleNotifyFmt(const char *fmt, ...) {
  char buf[512];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof(buf), fmt, ap);
  va_end(ap);
  p4BleNotifyLine(buf);
}

// 以标准 `j <id> <code> <len>` + JSON body + `j <id> end` 帧回错误，让原生 http()
// 立即收到完整响应而无需傻等超时（body 内不含换行，严格按字节计数解析）。
static void p4BleNotifyHttpError(uint32_t id, int code, const char *err) {
  char body[96];
  const int bn = snprintf(body, sizeof(body), "{\"ok\":false,\"error\":\"%s\"}", (err && err[0]) ? err : "api-error");
  if (bn <= 0) return;
  P4BleTxGuard lock;
  p4BleNotifyFmt("j %lu %d %d\n", (unsigned long)id, code, bn);
  p4BleNotifyRaw((const uint8_t *)body, (size_t)bn);
  p4BleNotifyFmt("j %lu end\n", (unsigned long)id);
}

// ── 本地回环 HTTP 客户端（127.0.0.1:80 → 本机 WebServer）────────────────────
struct P4BleHttpResult {
  int code = 0;
  uint8_t *body = nullptr;
  size_t len = 0;
  bool tooLarge = false;
};

static void p4BleHttpFree(P4BleHttpResult &r) {
  if (r.body) {
    free(r.body);
    r.body = nullptr;
  }
  r.len = 0;
  r.code = 0;
}

static bool p4BleHttpReadLine(WiFiClient &c, String &line, uint32_t deadlineMs) {
  line = "";
  while ((int32_t)(millis() - deadlineMs) < 0) {
    while (c.available()) {
      const int ch = c.read();
      if (ch < 0) break;
      if (ch == '\n') return true;
      if (ch != '\r') {
        line += (char)ch;
        if (line.length() > 512) return false;
      }
    }
    if (!c.connected()) return line.length() > 0;
    vTaskDelay(1);
  }
  return false;
}

static bool p4BleHttpRequest(const char *method, const String &path,
                             const uint8_t *body, size_t bodyLen,
                             P4BleHttpResult &out, uint32_t timeoutMs = 6000u) {
  out.code = 0;
  out.body = nullptr;
  out.len = 0;
  WiFiClient client;
  if (!client.connect(IPAddress(127, 0, 0, 1), 80, 800)) return false;
  String req;
  req.reserve(128 + path.length() + bodyLen);
  req += method;
  req += ' ';
  req += path;
  req += " HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n";
  if (bodyLen > 0) {
    req += "Content-Type: application/x-www-form-urlencoded\r\nContent-Length: ";
    req += String((unsigned long)bodyLen);
    req += "\r\n";
  }
  req += "\r\n";
  client.write((const uint8_t *)req.c_str(), req.length());
  if (bodyLen > 0 && body) client.write(body, bodyLen);
  client.setTimeout(timeoutMs);

  const uint32_t deadline = millis() + timeoutMs;
  String statusLine;
  if (!p4BleHttpReadLine(client, statusLine, deadline)) {
    client.stop();
    return false;
  }
  // "HTTP/1.1 200 OK"
  const int sp1 = statusLine.indexOf(' ');
  if (sp1 < 0) {
    client.stop();
    return false;
  }
  out.code = statusLine.substring(sp1 + 1).toInt();
  if (out.code <= 0) out.code = 200;

  long contentLength = -1;
  bool chunked = false;
  for (;;) {
    String h;
    if (!p4BleHttpReadLine(client, h, deadline)) break;
    if (h.length() == 0) break;
    String hl = h;
    hl.toLowerCase();
    if (hl.startsWith("content-length:")) {
      contentLength = hl.substring(15).toInt();
    } else if (hl.startsWith("transfer-encoding:") && hl.indexOf("chunked") >= 0) {
      chunked = true;
    }
  }

  if (chunked) {
    // 本项目 WebServer 仅对不定长流使用分块传输；使用 PSRAM 缓冲解码并限制体积，避免挤占内部 DRAM。
    uint8_t *psBuf = (uint8_t *)heap_caps_malloc(P4BLE_API_MAX_BODY, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!psBuf) psBuf = (uint8_t *)malloc(P4BLE_API_MAX_BODY);
    if (!psBuf) {
      client.stop();
      return false;
    }
    size_t gotTotal = 0;
    for (;;) {
      String sz;
      if (!p4BleHttpReadLine(client, sz, deadline)) break;
      const long n = strtol(sz.c_str(), nullptr, 16);
      if (n <= 0) break;
      if (gotTotal + (size_t)n > P4BLE_API_MAX_BODY) {
        free(psBuf);
        client.stop();
        out.tooLarge = true;
        return false;
      }
      long left = n;
      while (left > 0) {
        const int want = left > 256L ? 256 : (int)left;
        const int got = client.read(psBuf + gotTotal, want);
        if (got <= 0) {
          if ((int32_t)(millis() - deadline) >= 0) break;
          vTaskDelay(1);
          continue;
        }
        gotTotal += (size_t)got;
        left -= got;
      }
      String crlf;
      p4BleHttpReadLine(client, crlf, deadline);
    }
    client.stop();
    out.body = psBuf;
    out.len = gotTotal;
    return true;
  }

  if (contentLength >= 0) {
    if ((size_t)contentLength > P4BLE_API_MAX_BODY) {
      client.stop();
      out.tooLarge = true;
      return false;
    }
    out.body = (uint8_t *)heap_caps_malloc(contentLength ? (size_t)contentLength : 1,
                                            MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!out.body) out.body = (uint8_t *)malloc(contentLength ? (size_t)contentLength : 1);
    if (!out.body) {
      client.stop();
      return false;
    }
    size_t got = 0;
    const size_t want = (size_t)contentLength;
    while (got < want) {
      const int avail = client.available();
      if (avail > 0) {
        const int n = client.read(out.body + got, want - got);
        if (n > 0) got += (size_t)n;
      } else if (!client.connected()) {
        break;
      } else {
        if ((int32_t)(millis() - deadline) >= 0) break;
        vTaskDelay(1);
      }
    }
    client.stop();
    out.len = got;
    return true;
  }

  // 无 Content-Length：读到连接关闭（限制最大体积）。
  size_t cap = 4096;
  uint8_t *buf = (uint8_t *)heap_caps_malloc(cap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!buf) buf = (uint8_t *)malloc(cap);
  if (!buf) {
    client.stop();
    return false;
  }
  size_t got = 0;
  for (;;) {
    const int avail = client.available();
    if (avail > 0) {
      if (got + (size_t)avail > P4BLE_API_MAX_BODY) break;
      if (got + (size_t)avail > cap) {
        size_t ncap = cap;
        while (ncap < got + (size_t)avail) ncap *= 2;
        if (ncap > P4BLE_API_MAX_BODY) ncap = P4BLE_API_MAX_BODY;
        uint8_t *nb = (uint8_t *)heap_caps_realloc(buf, ncap, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
        if (!nb) nb = (uint8_t *)realloc(buf, ncap);
        if (!nb) break;
        buf = nb;
        cap = ncap;
      }
      const int n = client.read(buf + got, cap - got);
      if (n > 0) got += (size_t)n;
    } else if (!client.connected()) {
      break;
    } else {
      if ((int32_t)(millis() - deadline) >= 0) break;
      vTaskDelay(1);
    }
  }
  client.stop();
  out.body = buf;
  out.len = got;
  return true;
}

// ── HTTP-over-BLE 隧道事务状态 ──────────────────────────────────────────────
struct P4BleTxn {
  bool active = false;
  uint32_t id = 0;
  char method[8] = {0};
  String path;
  size_t bodyLen = 0;
  size_t bodyGot = 0;
  uint8_t *body = nullptr;
  uint32_t startedMs = 0;
};
static P4BleTxn p4BleTxn;

static void p4BleTxnReset(bool notifyCancel) {
  if (p4BleTxn.body) {
    free(p4BleTxn.body);
    p4BleTxn.body = nullptr;
  }
  p4BleTxn.active = false;
  p4BleTxn.path = "";
  p4BleTxn.bodyLen = 0;
  p4BleTxn.bodyGot = 0;
  if (notifyCancel) p4BleNotifyLine("ok api cancel\n");
}

// HTTP 隧道执行剥离到独立 worker：bleBridge 只负责解析命令与收发 GATT，
// 回环 HTTP 再慢（最长 6s）也不会阻塞 `ui`/`set`/`ping` 的即时响应。
struct P4BleApiJob {
  uint32_t id = 0;
  uint32_t linkGen = 0;
  uint32_t enqueuedMs = 0;
  char method[8] = {0};
  char *path = nullptr;
  uint8_t *body = nullptr;
  size_t bodyLen = 0;
};
static QueueHandle_t p4BleApiJobQueue = nullptr;
static TaskHandle_t p4BleApiWorkerHandle = nullptr;
static volatile uint32_t p4BleApiRunning = 0;

static void p4BleFreeApiJob(P4BleApiJob *job) {
  if (!job) return;
  if (job->path) free(job->path);
  if (job->body) free(job->body);
  free(job);
}

static void p4BleDrainApiJobQueue() {
  if (!p4BleApiJobQueue) return;
  P4BleApiJob *job = nullptr;
  while (xQueueReceive(p4BleApiJobQueue, &job, 0) == pdTRUE) p4BleFreeApiJob(job);
}

static String p4BleUrlDecode(const String &in) {
  String out;
  out.reserve(in.length());
  for (size_t i = 0; i < in.length(); ++i) {
    const char c = in[i];
    if (c == '+') {
      out += ' ';
    } else if (c == '%' && i + 2 < in.length()) {
      auto hexVal = [](char ch) -> int {
        if (ch >= '0' && ch <= '9') return ch - '0';
        if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
        if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
        return -1;
      };
      const int hi = hexVal(in[i + 1]);
      const int lo = hexVal(in[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out += (char)((hi << 4) | lo);
        i += 2;
      } else {
        out += c;
      }
    } else {
      out += c;
    }
  }
  return out;
}

// 高频 `/api/cmd?line=set ...` 直接进程内执行，完全绕过 127.0.0.1:80 回环 TCP，彻底消除开关超时。
static bool p4BleTryDirectApi(const String &reqPath, int &codeOut, String &bodyOut) {
  if (!reqPath.startsWith("/api/cmd")) return false;
  const int qpos = reqPath.indexOf("?line=");
  if (qpos < 0) return false;
  int amp = reqPath.indexOf('&', qpos + 6);
  String line = p4BleUrlDecode(reqPath.substring(qpos + 6, amp < 0 ? reqPath.length() : amp));
  line.trim();
  if (!line.startsWith("set ")) {
    codeOut = 400;
    bodyOut = "{\"ok\":false,\"error\":\"bad-cmd\"}";
    return true;
  }
  String rest = line.substring(4);
  rest.trim();
  int pos = 0, applied = 0;
  String errOut;
  while (pos < (int)rest.length()) {
    const int end = rest.indexOf(' ', pos);
    const String tok = rest.substring(pos, end < 0 ? rest.length() : end);
    pos = end < 0 ? (int)rest.length() : end + 1;
    const int eq = tok.indexOf('=');
    if (eq <= 0) { errOut = "bad-arg"; break; }
    const String key = tok.substring(0, eq);
    const String val = tok.substring(eq + 1);
    if (val != "0" && val != "1") { errOut = "bad-value"; break; }
    if (!p4ApplyQuickSet(key, val == "1", errOut)) break;
    applied++;
  }
  if (errOut.length() || applied == 0) {
    codeOut = 400;
    bodyOut = String("{\"ok\":false,\"error\":\"") + (errOut.length() ? errOut : String("empty-cmd")) + "\"}";
  } else {
    codeOut = 200;
    bodyOut = "{\"ok\":true,\"reply\":\"ok\"}";
  }
  return true;
}

static void p4BleApiWorkerTask(void *) {
  for (;;) {
    P4BleApiJob *job = nullptr;
    if (xQueueReceive(p4BleApiJobQueue, &job, portMAX_DELAY) != pdTRUE || !job) continue;
    if ((uint32_t)(millis() - job->enqueuedMs) > 8000u) {
      // 排队已老化的请求直接回超时，不占用回环 HTTP 阻塞后续新鲜请求。
      if (p4BleConnected && __atomic_load_n(&p4BleLinkGen, __ATOMIC_ACQUIRE) == job->linkGen) {
        p4BleNotifyHttpError(job->id, 504, "api-queue-expired");
      }
      p4BleFreeApiJob(job);
      continue;
    }
    __atomic_store_n(&p4BleApiRunning, 1u, __ATOMIC_RELEASE);
    p4BleApiCount++;
    const String reqPath(job->path ? job->path : "/");
    int directCode = 0;
    String directBody;
    if (p4BleTryDirectApi(reqPath, directCode, directBody)) {
      if (p4BleConnected && __atomic_load_n(&p4BleLinkGen, __ATOMIC_ACQUIRE) == job->linkGen) {
        P4BleTxGuard lock;
        char hdr[64];
        snprintf(hdr, sizeof(hdr), "j %lu %d %lu\n", (unsigned long)job->id, directCode, (unsigned long)directBody.length());
        p4BleNotifyRaw((const uint8_t *)hdr, strlen(hdr), job->linkGen);
        if (directBody.length()) {
          p4BleNotifyRaw((const uint8_t *)directBody.c_str(), directBody.length(), job->linkGen);
        }
        if (p4BleConnected && __atomic_load_n(&p4BleLinkGen, __ATOMIC_ACQUIRE) == job->linkGen) {
          p4BleNotifyFmt("j %lu end\n", (unsigned long)job->id);
        }
      }
      __atomic_store_n(&p4BleApiRunning, 0u, __ATOMIC_RELEASE);
      p4BleFreeApiJob(job);
      continue;
    }
    P4BleHttpResult res;
    const bool isSlowExport = (reqPath.indexOf("/api/system/") == 0) || (reqPath.indexOf(".csv") >= 0);
    const uint32_t reqTimeout = isSlowExport ? 12000u : 8000u;
    bool ok = p4BleHttpRequest(job->method, reqPath, job->body, job->bodyLen, res, reqTimeout);
    if (!ok && !res.tooLarge && p4BleConnected) {
      // 单线程 WebServer 偶发瞬时占满时重试一次，避免开关误报超时。
      vTaskDelay(pdMS_TO_TICKS(60));
      p4BleHttpFree(res);
      ok = p4BleHttpRequest(job->method, reqPath, job->body, job->bodyLen, res, reqTimeout);
    }
    if (!ok) {
      p4BleApiFail++;
      if (p4BleConnected && __atomic_load_n(&p4BleLinkGen, __ATOMIC_ACQUIRE) == job->linkGen) {
        if (res.tooLarge) p4BleNotifyHttpError(job->id, 413, "payload-too-large-for-ble");
        else p4BleNotifyHttpError(job->id, 504, "ble-http-timeout");
      }
      p4BleHttpFree(res);
    } else if (p4BleConnected && __atomic_load_n(&p4BleLinkGen, __ATOMIC_ACQUIRE) == job->linkGen) {
      P4BleTxGuard lock;
      char hdr[64];
      snprintf(hdr, sizeof(hdr), "j %lu %d %lu\n", (unsigned long)job->id, res.code, (unsigned long)res.len);
      p4BleNotifyRaw((const uint8_t *)hdr, strlen(hdr), job->linkGen);
      if (res.len && res.body) p4BleNotifyRaw(res.body, res.len, job->linkGen);
      if (p4BleConnected && __atomic_load_n(&p4BleLinkGen, __ATOMIC_ACQUIRE) == job->linkGen) {
        p4BleNotifyFmt("j %lu end\n", (unsigned long)job->id);
      }
      p4BleHttpFree(res);
    } else {
      p4BleHttpFree(res);
    }
    __atomic_store_n(&p4BleApiRunning, 0u, __ATOMIC_RELEASE);
    p4BleFreeApiJob(job);
  }
}

static void p4BleTxnExecute() {
  if (!p4BleTxn.active) return;
  P4BleApiJob *job = (P4BleApiJob *)calloc(1, sizeof(P4BleApiJob));
  if (!job) {
    const uint32_t id = p4BleTxn.id;
    p4BleTxnReset(false);
    p4BleNotifyHttpError(id, 503, "api-oom");
    return;
  }
  job->id = p4BleTxn.id;
  job->linkGen = __atomic_load_n(&p4BleLinkGen, __ATOMIC_ACQUIRE);
  job->enqueuedMs = (uint32_t)millis();
  strncpy(job->method, p4BleTxn.method, sizeof(job->method) - 1);
  job->path = strdup(p4BleTxn.path.c_str());
  job->body = p4BleTxn.body;
  job->bodyLen = p4BleTxn.bodyGot;
  p4BleTxn.body = nullptr;
  p4BleTxn.active = false;
  p4BleTxn.path = "";
  if (!job->path || !p4BleApiJobQueue || __atomic_load_n(&p4BleApiRunning, __ATOMIC_ACQUIRE) != 0u ||
      xQueueSend(p4BleApiJobQueue, &job, 0) != pdTRUE) {
    const uint32_t id = job->id;
    p4BleFreeApiJob(job);
    p4BleNotifyHttpError(id, 429, "api-busy");
    return;
  }
}

// ── `set k=v` 快捷控制（复用本机 Web API，行为与网页端完全一致）──────────────
static bool p4BleSetQuick(const String &key, bool on, String &errOut) {
  // 直接进程内执行，不再经 127.0.0.1:80 回环 HTTP，避免嵌套事务和额外延迟。
  return p4ApplyQuickSet(key, on, errOut);
}

// ── OTA 控制 ────────────────────────────────────────────────────────────────
// 对齐 No-Reboot：OTA 中止/失败只终止刷写并返回明确错误，绝不自动重启。
// 自动重启会让 SoftAP/BLE 瞬间掉线，用户看到的就是「Wi-Fi 断开 / 蓝牙断连」；
// 失败后板子保持在线可立即重试，确需恢复 CAN 时可手动重启（reboot / 网页重启按钮）。
static uint8_t *p4BleOtaPsramBuf = nullptr;
static bool     p4BleOtaUsePsram = false;

static void p4BleOtaFreePsram() {
  if (p4BleOtaPsramBuf) {
    heap_caps_free(p4BleOtaPsramBuf);
    p4BleOtaPsramBuf = nullptr;
  }
  p4BleOtaUsePsram = false;
}

static void p4BleOtaAbortAndRecover(const char *notifyLine) {
  const bool wasDirectFlash = p4BleOtaActive && !p4BleOtaUsePsram;
  p4BleOtaActive = false;
  p4BleOtaFreePsram();
  if (wasDirectFlash) Update.abort();
  if (notifyLine && notifyLine[0] != '\0') p4BleNotifyLine(notifyLine);
  otaInProgress = false;
  otaSuccess = false;
  otaError = true;
  otaStage = "abort";
  if (p4BleOtaQueue) xQueueReset(p4BleOtaQueue);
}

static void p4BleOtaDrainQueue(bool notifyProgress) {
  if (!p4BleOtaQueue) return;
  P4BleOtaMsg msg;
  uint32_t writtenFrames = 0;
  while (p4BleOtaActive && xQueueReceive(p4BleOtaQueue, &msg, 0) == pdTRUE) {
    if (msg.offset != p4BleOtaWritten) {
      const uint32_t ms = (uint32_t)millis();
      if ((uint32_t)(ms - p4BleOtaLastExpectMs) >= 250u) {
        p4BleOtaLastExpectMs = ms;
        p4BleNotifyFmt("err ota expect=%lu\n", (unsigned long)p4BleOtaWritten);
      }
      continue;
    }
    if ((size_t)p4BleOtaWritten + msg.len > p4BleOtaSize) {
      p4BleOtaAbortAndRecover("err ota overflow\n");
      return;
    }
    if (p4BleOtaUsePsram) {
      if (p4BleOtaWritten == 0 && msg.len > 0 && msg.data[0] != 0xE9u) {
        p4BleOtaAbortAndRecover("err ota magic\n");
        return;
      }
      memcpy(p4BleOtaPsramBuf + p4BleOtaWritten, msg.data, msg.len);
    } else {
      const size_t w = Update.write(msg.data, msg.len);
      if (w != msg.len) {
        p4BleNotifyFmt("err ota write code=%d\n", (int)Update.getError());
        p4BleOtaAbortAndRecover(nullptr);
        return;
      }
    }
    const uint32_t prevSector = p4BleOtaWritten >> 12;
    p4BleOtaCrc = p4BleCrc32Update(p4BleOtaCrc, msg.data, msg.len);
    p4BleOtaWritten += (uint32_t)msg.len;
    p4BleOtaLastWriteMs = (uint32_t)millis();
    otaTouchActivity();
    if (notifyProgress && (p4BleOtaWritten - p4BleOtaLastNotify >= 2048u || p4BleOtaWritten == p4BleOtaSize)) {
      p4BleOtaLastNotify = p4BleOtaWritten;
      p4BleNotifyFmt("p ota %lu %lu\n", (unsigned long)p4BleOtaWritten, (unsigned long)p4BleOtaSize);
    }
    if (p4BleOtaUsePsram) {
      if ((++writtenFrames % 8u) == 0u) vTaskDelay(1);
    } else if ((p4BleOtaWritten >> 12) != prevSector) {
      vTaskDelay(pdMS_TO_TICKS(2));
    } else if ((++writtenFrames % 2u) == 0u) {
      vTaskDelay(1);
    }
  }
}

static void p4BleOtaBegin(const String &args) {
  if (otaInProgress || p4BleOtaActive) {
    p4BleNotifyLine("err ota busy\n");
    return;
  }
  uint32_t size = 0, crc = 0;
  bool hasSize = false, hasCrc = false;
  int i = 0;
  while (i < (int)args.length()) {
    while (i < (int)args.length() && args[i] == ' ') i++;
    int s = i;
    while (i < (int)args.length() && args[i] != ' ') i++;
    String kv = args.substring(s, i);
    const int eq = kv.indexOf('=');
    if (eq <= 0) continue;
    String k = kv.substring(0, eq);
    String v = kv.substring(eq + 1);
    if (k == "size") { size = (uint32_t)strtoul(v.c_str(), nullptr, 10); hasSize = true; }
    else if (k == "crc") { crc = (uint32_t)strtoul(v.c_str(), nullptr, 16); hasCrc = true; }
  }
  if (!hasSize || !hasCrc || size == 0 || size > P4BLE_OTA_MAX_SIZE) {
    p4BleNotifyLine("err ota args\n");
    return;
  }
  if (p4BleTxn.active) p4BleTxnReset(false);
  const uint32_t bleOtaNow = (uint32_t)millis();
  portENTER_CRITICAL(&vtMux);
  const bool drvGear = (vt.gearMs != 0u && (uint32_t)(bleOtaNow - vt.gearMs) <= 5000u && (vt.gearCode >= 2u && vt.gearCode <= 4u));
  const bool drvSpd = (vt.speedMs != 0u && (uint32_t)(bleOtaNow - vt.speedMs) <= 5000u && vt.speedKmhX10 >= 5);
  portEXIT_CRITICAL(&vtMux);
  if (drvGear || drvSpd) {
    p4BleNotifyLine("err ota driving\n");
    return;
  }
  bool maintOk = false;
  for (int attempt = 0; attempt < 3 && !maintOk; attempt++) {
    maintOk = prepareCanForOta();
    if (!maintOk) vTaskDelay(pdMS_TO_TICKS(80));
  }
  if (!maintOk) {
    p4BleNotifyLine("err ota maintenance\n");
    return;
  }
  __atomic_store_n(&ffCapOn, false, __ATOMIC_RELEASE);
  p4BleOtaFreePsram();
  otaInProgress = true;
  otaTouchActivity();
  otaSuccess = false;
  otaError = false;
  otaStage = "begin";
  // 优先按精确 size 分配 PSRAM 缓冲：蓝牙收包全程零 Flash 擦写、零 Cache 冻结，
  // 彻底杜绝收包途中 SDIO 死锁导致蓝牙/Wi-Fi 同时掉线。
  size_t gotCap = 0;
  p4BleOtaPsramBuf = p4OtaAllocPsramBuffer(size, &gotCap);
  if (p4BleOtaPsramBuf && gotCap >= size) {
    p4BleOtaUsePsram = true;
    otaStage = "recv";
  } else {
    p4BleOtaFreePsram();
    if (!Update.begin(UPDATE_SIZE_UNKNOWN, U_FLASH)) {
      p4BleNotifyFmt("err ota begin code=%d\n", (int)Update.getError());
      p4BleOtaAbortAndRecover(nullptr);
      return;
    }
  }
  if (p4BleOtaQueue) xQueueReset(p4BleOtaQueue);
  p4BleOtaSize = size;
  p4BleOtaWritten = 0;
  p4BleOtaCrc = 0;
  p4BleOtaCrcExpected = crc;
  p4BleOtaLastNotify = 0;
  p4BleOtaStartMs = (uint32_t)millis();
  p4BleOtaLastWriteMs = p4BleOtaStartMs;
  p4BleOtaLastExpectMs = 0;
  p4BleOtaActive = true;
  p4BleNotifyFmt("ok ota begin size=%lu\n", (unsigned long)size);
}

static void p4BleOtaHandle(const String &rest) {
  String args = rest;
  args.trim();
  String cmd = args;
  const int sp = args.indexOf(' ');
  if (sp > 0) {
    cmd = args.substring(0, sp);
    args = args.substring(sp + 1);
  } else {
    args = "";
  }
  if (cmd == "begin") {
    p4BleOtaBegin(args);
  } else if (cmd == "status") {
    p4BleNotifyFmt("ok ota state=%s written=%lu size=%lu crc=%08lx\n",
                   p4BleOtaActive ? "active" : "idle", (unsigned long)p4BleOtaWritten,
                   (unsigned long)p4BleOtaSize, (unsigned long)p4BleOtaCrc);
  } else if (cmd == "done") {
    if (!p4BleOtaActive) {
      p4BleNotifyLine("err ota idle\n");
      return;
    }
    p4BleOtaDrainQueue(false);
    if (!p4BleOtaActive) return;
    if (p4BleOtaWritten != p4BleOtaSize) {
      p4BleNotifyFmt("err ota short written=%lu expect=%lu\n",
                     (unsigned long)p4BleOtaWritten, (unsigned long)p4BleOtaSize);
      return;
    }
    if (p4BleOtaCrc != p4BleOtaCrcExpected) {
      p4BleNotifyFmt("err ota crc got=%08lx expect=%08lx\n",
                     (unsigned long)p4BleOtaCrc, (unsigned long)p4BleOtaCrcExpected);
      otaSuccess = false;
      otaError = true;
      otaStage = "crc";
      strncpy(otaErrMsg, "OTA CRC mismatch", sizeof(otaErrMsg) - 1);
      p4BleOtaAbortAndRecover(nullptr);
      return;
    }
    if (p4BleOtaUsePsram) {
      // 先通知 App 校验通过，再离线停 CAN 0x331 保活并写入 Flash，
      // 避免 15~25 秒 Flash 擦写期间 XIP Cache 冻结导致 BLE 监督超时误报失败。
      const uint32_t totalBytes = p4BleOtaWritten;
      const uint32_t elapsedMs = (uint32_t)(millis() - p4BleOtaStartMs);
      p4BleOtaActive = false;
      otaSuccess = true;
      otaError = false;
      otaStage = "flashing";
      otaBytes = totalBytes;
      otaTotal = totalBytes;
      otaErrMsg[0] = '\0';
      p4BleNotifyFmt("ok ota done bytes=%lu ms=%lu\n",
                     (unsigned long)totalBytes, (unsigned long)elapsedMs);
      vTaskDelay(pdMS_TO_TICKS(450));
      p4CanOtaKeep331Active = false;
      for (int tries = 0; tries < 10 && !prepareCanForMaintenance(); ++tries) {
        vTaskDelay(pdMS_TO_TICKS(50));
      }
      // 严禁调用 WiFi.disconnect(true) / WiFi.mode(WIFI_OFF)：ESP32-P4 + C6 Hosted SDIO 会直接死锁卡死！
      otaTouchActivity();
      vTaskDelay(pdMS_TO_TICKS(60));
      otaStage = "flash";
      const char *errStage = "flash";
      char errBuf[64] = "";
      uint8_t errCode = 0;
      const bool flashed = p4OtaCommitPsramToFlash(p4BleOtaPsramBuf, totalBytes,
                                                   errStage, errBuf, sizeof(errBuf), errCode);
      p4BleOtaFreePsram();
      if (flashed) {
        otaStage = "complete";
        otaSaveLastResultToNvs(true, totalBytes);
        vTaskDelay(pdMS_TO_TICKS(250));
        ESP.restart();
      } else {
        otaSuccess = false;
        otaError = true;
        otaStage = errStage;
        otaUpdateError = errCode;
        strncpy(otaErrMsg, errBuf[0] ? errBuf : "Flash commit failed", sizeof(otaErrMsg) - 1);
        otaErrMsg[sizeof(otaErrMsg) - 1] = '\0';
        otaSaveLastResultToNvs(false, 0);
        vTaskDelay(pdMS_TO_TICKS(500));
        ESP.restart();
      }
      return;
    }
    if (!Update.end(true)) {
      p4BleNotifyFmt("err ota end code=%d\n", (int)Update.getError());
      p4BleOtaAbortAndRecover(nullptr);
      return;
    }
    p4BleOtaActive = false;
    otaSuccess = true;
    otaError = false;
    otaStage = "complete";
    otaBytes = p4BleOtaWritten;
    otaTotal = p4BleOtaWritten;
    otaErrMsg[0] = '\0';
    otaSaveLastResultToNvs(true, p4BleOtaWritten);
    p4BleNotifyFmt("ok ota done bytes=%lu ms=%lu\n",
                   (unsigned long)p4BleOtaWritten, (unsigned long)(millis() - p4BleOtaStartMs));
    vTaskDelay(pdMS_TO_TICKS(600));
    restartP4CanSafely();
  } else if (cmd == "abort") {
    p4BleOtaAbortAndRecover("ok ota abort\n");
  } else {
    p4BleNotifyLine("err ota cmd\n");
  }
}

// ── 命令分发 ────────────────────────────────────────────────────────────────
static void p4BleHandleLine(String line) {
  line.trim();
  if (line.length() == 0) return;
  p4BleCmdCount++;

  if (line == "ping") {
    p4BleNotifyLine("ok pong\n");
    return;
  }
  if (line == "ui") {
    // 单包紧凑状态：不经过 HTTP/WebServer，供 App 高频轮询直接使用。
    String ui = String("ui ") + p4BleUiJson() + "\n";
    p4BleNotifyRaw((const uint8_t *)ui.c_str(), ui.length());
    return;
  }
  if (line == "who") {
    const String apIp = WiFi.softAPIP().toString();
    const String staIp = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : String("");
    p4BleNotifyFmt("ok who name=%s ver=%s proto=%d mtu=%u chunk=%u api=1 ota=1 ap=%s sta=%s\n",
                   P4BLE_DEVICE_NAME, FW_VERSION, P4BLE_PROTO_VER,
                   (unsigned)p4BleMtu, (unsigned)p4BleChunkSize(),
                   apIp.c_str(), staIp.c_str());
    return;
  }
  if (line == "st") {
    const uint32_t up = millis() / 1000u;
    p4BleNotifyFmt("st up=%lus heap=%lu psram=%lu canA=%d canB=%d canC=%d ota=%d txn=%d\n",
                   (unsigned long)up, (unsigned long)ESP.getFreeHeap(),
                   (unsigned long)ESP.getFreePsram(),
                   (int)p4CanOnline[p4CanBusA()], (int)p4CanOnline[p4CanBusB()],
                   (int)p4CanOnline[p4CanBusExtra()], otaInProgress ? 1 : 0,
                   p4BleTxn.active ? 1 : 0);
    return;
  }
  if (line.startsWith("set ")) {
    String rest = line.substring(4);
    rest.trim();
    String bad;
    bool allOk = true;
    int i = 0;
    while (i < (int)rest.length()) {
      while (i < (int)rest.length() && rest[i] == ' ') i++;
      int s = i;
      while (i < (int)rest.length() && rest[i] != ' ') i++;
      String kv = rest.substring(s, i);
      if (kv.length() == 0) continue;
      const int eq = kv.indexOf('=');
      if (eq <= 0) { allOk = false; bad = kv; break; }
      // 保留键名大小写：p4ApplyQuickSet 使用 blinkA / doorHz / contAp 等驼峰键。
      const String k = kv.substring(0, eq);
      const String v = kv.substring(eq + 1);
      const bool on = (v == "1" || v == "true" || v == "on");
      String err;
      if (!p4BleSetQuick(k, on, err)) {
        allOk = false;
        bad = err;
        break;
      }
    }
    if (allOk) p4BleNotifyLine("ok set\n");
    else p4BleNotifyFmt("err set %s\n", bad.c_str());
    return;
  }
  if (line == "diag") {
    // 不依赖 127.0.0.1:80 的 WebServer，用于在网页/隧道异常时直接读板子状态。
    p4BleNotifyFmt(
      "diag {\"uptimeMs\":%lu,\"freeHeap\":%u,\"webBeat\":%lu,\"netPhase\":\"%s\","
      "\"apStarted\":%s,\"bleStarted\":%s,\"bleConnected\":%s,\"apiOk\":%lu,\"apiFail\":%lu,"
      "\"setupMode\":%s,\"nvsError\":%s,\"gpioValid\":%s}\n",
      (unsigned long)millis(), (unsigned)ESP.getFreeHeap(), (unsigned long)webBeat,
      p4NetworkPhaseName(),
      p4NetworkAllowsBle() ? "true" : "false",
      p4BleBridgeStarted ? "true" : "false",
      p4BleConnected ? "true" : "false",
      (unsigned long)(p4BleApiCount - p4BleApiFail), (unsigned long)p4BleApiFail,
      vehicleProfileSetupMode ? "true" : "false",
      vehicleProfileNvsError ? "true" : "false",
      p4CanGpioValid ? "true" : "false");
    return;
  }
  if (line == "reboot") {
    if (otaInProgress || p4BleTxn.active) {
      p4BleNotifyLine("err reboot busy\n");
      return;
    }
    p4BleNotifyLine("ok reboot\n");
    vTaskDelay(pdMS_TO_TICKS(250));
    restartP4CanSafely();
    return;
  }
  if (line.startsWith("ota")) {
    p4BleOtaHandle(line.substring(3));
    return;
  }
  if (line.startsWith("api ")) {
    // api <id> <METHOD> <path> [<bodyLen>]
    String rest = line.substring(4);
    rest.trim();
    const int sp1 = rest.indexOf(' ');
    if (sp1 <= 0) {
      p4BleNotifyLine("err api bad-txn\n");
      return;
    }
    const uint32_t id = (uint32_t)strtoul(rest.substring(0, sp1).c_str(), nullptr, 10);
    if (p4BleTxn.active || __atomic_load_n(&p4BleApiRunning, __ATOMIC_ACQUIRE) != 0u) {
      p4BleNotifyHttpError(id, 429, "api-busy");
      return;
    }
    if (otaInProgress) {
      p4BleNotifyHttpError(id, 503, "ota-running");
      return;
    }
    String tail = rest.substring(sp1 + 1);
    tail.trim();
    const int sp2 = tail.indexOf(' ');
    String method = (sp2 > 0) ? tail.substring(0, sp2) : tail;
    String pathAndLen = (sp2 > 0) ? tail.substring(sp2 + 1) : String("");
    pathAndLen.trim();
    method.toUpperCase();
    if (method != "GET" && method != "POST") {
      p4BleNotifyLine("err api bad-txn\n");
      return;
    }
    size_t bodyLen = 0;
    String path = pathAndLen;
    const int sp3 = pathAndLen.lastIndexOf(' ');
    if (sp3 > 0) {
      const String maybeLen = pathAndLen.substring(sp3 + 1);
      bool digits = maybeLen.length() > 0 && maybeLen.length() <= 7;
      for (size_t k = 0; k < maybeLen.length() && digits; k++)
        if (maybeLen[k] < '0' || maybeLen[k] > '9') digits = false;
      if (digits) {
        bodyLen = (size_t)strtoul(maybeLen.c_str(), nullptr, 10);
        path = pathAndLen.substring(0, sp3);
      }
    }
    if (path.length() == 0 || path.length() > 512 || path[0] != '/' || bodyLen > 8192u) {
      p4BleNotifyLine("err api bad-txn\n");
      return;
    }
    p4BleTxn.active = true;
    p4BleTxn.id = id;
    strncpy(p4BleTxn.method, method.c_str(), sizeof(p4BleTxn.method) - 1);
    p4BleTxn.path = path;
    p4BleTxn.bodyLen = bodyLen;
    p4BleTxn.bodyGot = 0;
    p4BleTxn.body = nullptr;
    p4BleTxn.startedMs = millis();
    if (bodyLen > 0) {
      p4BleTxn.body = (uint8_t *)malloc(bodyLen);
      if (!p4BleTxn.body) {
        p4BleTxn.active = false;
        p4BleNotifyLine("err api begin\n");
      }
    }
    if (bodyLen == 0) p4BleTxnExecute();
    return;
  }
  if (line.startsWith("apib ")) {
    if (!p4BleTxn.active || !p4BleTxn.body) {
      p4BleNotifyLine("err api bad-txn\n");
      return;
    }
    const int sp = line.indexOf(' ', 5);
    const uint32_t id = (uint32_t)strtoul(line.substring(5, sp > 0 ? sp : line.length()).c_str(), nullptr, 10);
    if (id != p4BleTxn.id) {
      p4BleNotifyLine("err api bad-txn\n");
      return;
    }
    String chunk = (sp > 0) ? line.substring(sp + 1) : String("");
    const size_t n = chunk.length();
    if (p4BleTxn.bodyGot + n > p4BleTxn.bodyLen) {
      p4BleTxnReset(false);
      p4BleNotifyLine("err api bad-txn\n");
      return;
    }
    memcpy(p4BleTxn.body + p4BleTxn.bodyGot, chunk.c_str(), n);
    p4BleTxn.bodyGot += n;
    if (p4BleTxn.bodyGot >= p4BleTxn.bodyLen) p4BleTxnExecute();
    return;
  }
  if (line.startsWith("apie ")) {
    if (!p4BleTxn.active) {
      p4BleNotifyLine("err api bad-txn\n");
      return;
    }
    const uint32_t id = (uint32_t)strtoul(line.substring(5).c_str(), nullptr, 10);
    if (id != p4BleTxn.id) {
      p4BleNotifyLine("err api bad-txn\n");
      return;
    }
    p4BleTxnExecute();
    return;
  }
  if (line.startsWith("apic ")) {
    if (p4BleTxn.active) p4BleTxnReset(true);
    else p4BleNotifyLine("err api bad-txn\n");
    return;
  }
  if (line == "wifi wake") {
    ultraWifiRequestWake();
    p4BleNotifyLine("ok wifi wake\n");
    return;
  }
  if (line == "wifi sleep") {
    const bool ok = ultraWifiSleepNow();
    p4BleNotifyLine(ok ? "ok wifi sleep\n" : "err wifi sleep\n");
    return;
  }
  p4BleNotifyLine("err cmd unknown\n");
}

// ── 回调公共实现（与协议栈无关）──────────────────────────────────────────────
static volatile bool p4BleLinkDownPending = false;
static volatile bool p4BleQueueFullPending = false;

static void p4BleOnLinkDown() {
  p4BleConnected = false;
  p4BleConnId = 0xFFFFu;
  __atomic_add_fetch(&p4BleLinkGen, 1u, __ATOMIC_RELAXED);
  // 断连后立刻归位默认 MTU=23，避免跨客户端重连时沿用旧 MTU 导致分片截断
  p4BleMtu = 23;
  // 仅置标志位，由 p4BleBridgeTask 主循环回收事务、中止 OTA 并重开广播，
  // 避免在 NimBLE/Bluedroid 回调线程并发释放 p4BleTxn.body 或调用 Update.abort()。
  p4BleLinkDownPending = true;
}

static void p4BleOnCmdWrite(BLECharacteristic *c) {
  if (!c || !p4BleCmdQueue) return;
  const String v = c->getValue();
  if (v.length() == 0) return;
  // 单次写入可能超过一个队列槽；按 480B 切片入队，桥任务侧按 '\n' 拼行。
  size_t off = 0;
  const size_t total = v.length();
  while (off < total) {
    P4BleCmdMsg msg;
    size_t n = total - off;
    if (n > 480u) n = 480u;
    msg.len = (uint16_t)n;
    memcpy(msg.data, v.c_str() + off, n);
    off += n;
    // 绝不在 GATT 回调里 vTaskDelay：回调阻塞会拖死 NimBLE/Bluedroid 主机任务，
    // 造成整条 BLE 链路卡死。队列满直接丢弃，由桥任务回错并让上层重试。
    if (xQueueSend(p4BleCmdQueue, &msg, 0) != pdTRUE) {
      p4BleQueueFullPending = true;
      break;
    }
  }
}

static void p4BleOnOtaWrite(BLECharacteristic *c) {
  if (!c || !p4BleOtaQueue || !p4BleOtaActive) return;
  const String v = c->getValue();
  if (v.length() <= 4 || v.length() > 4u + P4BLE_OTA_MAX_PAYLOAD) return;
  P4BleOtaMsg msg;
  memcpy(&msg.offset, v.c_str(), 4); // 小端（ESP32 与 Android/iOS 均为 LE）
  msg.len = (uint16_t)(v.length() - 4u);
  memcpy(msg.data, v.c_str() + 4, msg.len);
  // 队列满时丢弃该帧：设备侧会在下一帧报 err ota expect=<n> 让 App 从 n 续传。
  (void)xQueueSend(p4BleOtaQueue, &msg, 0);
}

// ── GATT 回调 ───────────────────────────────────────────────────────────────
class P4BleServerCallbacks : public BLEServerCallbacks {
 public:
#if defined(CONFIG_NIMBLE_ENABLED)
  void onConnect(BLEServer *srv, ble_gap_conn_desc *desc) override {
    (void)srv;
    p4BleConnId = desc ? desc->conn_handle : 0xFFFFu;
    p4BleConnected = true;
  }
  void onDisconnect(BLEServer *srv, ble_gap_conn_desc *desc) override {
    (void)srv; (void)desc;
    p4BleOnLinkDown();
  }
  void onMtuChanged(BLEServer *srv, ble_gap_conn_desc *desc, uint16_t mtu) override {
    (void)srv; (void)desc;
    if (mtu > 0) p4BleMtu = mtu;
  }
#elif defined(CONFIG_BLUEDROID_ENABLED)
  void onConnect(BLEServer *srv, esp_ble_gatts_cb_param_t *param) override {
    (void)srv;
    p4BleConnId = param ? param->connect.conn_id : 0xFFFFu;
    p4BleConnected = true;
  }
  void onDisconnect(BLEServer *srv, esp_ble_gatts_cb_param_t *param) override {
    (void)srv; (void)param;
    p4BleOnLinkDown();
  }
  void onMtuChanged(BLEServer *srv, esp_ble_gatts_cb_param_t *param) override {
    (void)srv;
    if (param && param->mtu.mtu > 0) p4BleMtu = param->mtu.mtu;
  }
#endif
};

class P4BleCmdCallbacks : public BLECharacteristicCallbacks {
 public:
#if defined(CONFIG_NIMBLE_ENABLED)
  void onWrite(BLECharacteristic *c, ble_gap_conn_desc *desc) override {
    (void)desc;
    p4BleOnCmdWrite(c);
  }
#elif defined(CONFIG_BLUEDROID_ENABLED)
  void onWrite(BLECharacteristic *c, esp_ble_gatts_cb_param_t *param) override {
    (void)param;
    p4BleOnCmdWrite(c);
  }
#endif
};

class P4BleOtaCallbacks : public BLECharacteristicCallbacks {
 public:
#if defined(CONFIG_NIMBLE_ENABLED)
  void onWrite(BLECharacteristic *c, ble_gap_conn_desc *desc) override {
    (void)desc;
    p4BleOnOtaWrite(c);
  }
#elif defined(CONFIG_BLUEDROID_ENABLED)
  void onWrite(BLECharacteristic *c, esp_ble_gatts_cb_param_t *param) override {
    (void)param;
    p4BleOnOtaWrite(c);
  }
#endif
};

// ── 服务生命周期 ────────────────────────────────────────────────────────────
static void p4BleBridgeTeardown() {
  p4BleServer = nullptr;
  p4BleCmdChar = nullptr;
  p4BleRspChar = nullptr;
  p4BleOtaChar = nullptr;
  p4BleInfoChar = nullptr;
  p4BleConnected = false;
  p4BleConnId = 0xFFFFu;
  p4BleBridgeStarted = false;
  p4BleMtu = 23;
  if (p4BleTxn.active) p4BleTxnReset(false);
  if (p4BleOtaActive) {
    const bool wasDirectFlash = !p4BleOtaUsePsram;
    p4BleOtaActive = false;
    p4BleOtaFreePsram();
    if (wasDirectFlash) Update.abort();
    otaInProgress = false;
  } else {
    p4BleOtaFreePsram();
  }
}

static bool p4BleBridgeStartServer() {
  if (p4BleServer) return true;
  if (!p4NetworkAllowsBle()) return false;
  if (otaInProgress) return false;
  BLEServer *srv = BLEDevice::createServer();
  if (!srv) return false;
  srv->setCallbacks(new P4BleServerCallbacks());
  BLEService *svc = srv->createService(P4BLE_SVC_UUID);
  if (!svc) return false;

  p4BleCmdChar = svc->createCharacteristic(P4BLE_CMD_UUID,
      BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  p4BleCmdChar->setCallbacks(new P4BleCmdCallbacks());

  // 与官方 P4Link 完全一致：仅 0003 Notify + CCCD，客户端写 0x0001 订阅。
  p4BleRspChar = svc->createCharacteristic(P4BLE_RSP_UUID,
      BLECharacteristic::PROPERTY_NOTIFY | BLECharacteristic::PROPERTY_READ);
  p4BleRspChar->addDescriptor(new BLE2902());

  p4BleOtaChar = svc->createCharacteristic(P4BLE_OTA_UUID,
      BLECharacteristic::PROPERTY_WRITE | BLECharacteristic::PROPERTY_WRITE_NR);
  p4BleOtaChar->setCallbacks(new P4BleOtaCallbacks());

  p4BleInfoChar = svc->createCharacteristic(P4BLE_INFO_UUID,
      BLECharacteristic::PROPERTY_READ);
  const String apIpInit = (p4NetworkApStarted && !uWifiAsleep) ? WiFi.softAPIP().toString() : String("");
  const String staIpInit = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : String("");
  const String info = String("P4CAN-Link|") + FW_VERSION + "|proto=1|ap=" + apIpInit + "|sta=" + staIpInit;
  p4BleInfoChar->setValue(info);

  svc->start();

  BLEAdvertising *adv = BLEDevice::getAdvertising();
  if (adv) {
    adv->addServiceUUID(P4BLE_SVC_UUID);
    adv->setScanResponse(true);
    // 冷启动前 30s 快广播（40~60ms，0x40~0x60 × 0.625ms）：手套箱断电重启后手机上车秒连；
    // 30s 后若未连接由看门狗自动降频至 160~200ms 降低 C6 射频负载。
    adv->setMinInterval(0x40);
    adv->setMaxInterval(0x60);
    // 20~50 ms 首选连接间隔：适配 ESP32-C6 Wi-Fi/BLE 单射频共存，显著降低监督超时掉线
    adv->setMinPreferred(0x10);
    adv->setMaxPreferred(0x28);
  }
  BLEDevice::startAdvertising();
  p4BleServer = srv;
  p4BleBridgeStarted = true;
  return true;
}

// ── 桥任务（Core 0）─────────────────────────────────────────────────────────
static char p4BleLineBuf[P4BLE_CMD_MAX_LINE + 8];
static size_t p4BleLineLen = 0;

static void p4BleBridgeTask(void *) {
  p4BleLineLen = 0;
  uint32_t lastHostCheckMs = 0;
  uint32_t lastIpSyncMs = 0;
  uint32_t lastAdvWatchdogMs = 0;
  uint32_t fastAdvStartMs = 0;
  bool fastAdvActive = false;
  uint8_t ghostTicks = 0;
  bool blePausedForWifiOta = false;
  String lastReportedApIp;
  String lastReportedStaIp;
  for (;;) {
    // Wi-Fi HTTP OTA 或中继 STA 关联握手前 12 秒期间，若当前无蓝牙客户端已连上，
    // 暂停 BLE 广播并让出 ESP-Hosted C6 单射频，避免四次握手或 OTA 争抢超时。
    const bool pauseBleForWifi = (otaInProgress && !p4BleOtaActive) || p4UpQuietBleActive();
    if (pauseBleForWifi) {
      if (!blePausedForWifiOta) {
        blePausedForWifiOta = true;
        if (p4BleBridgeStarted && BLEDevice::getInitialized()) {
          BLEDevice::stopAdvertising();
        }
      }
      if (otaInProgress && !p4BleOtaActive) {
        p4BlePausedForWifiOta = true;
        vTaskDelay(pdMS_TO_TICKS(50));
        continue;
      }
    } else if (blePausedForWifiOta) {
      blePausedForWifiOta = false;
      p4BlePausedForWifiOta = false;
      if (p4BleBridgeStarted && !p4BleConnected && BLEDevice::getInitialized()) {
        BLEDevice::startAdvertising();
      }
    } else {
      p4BlePausedForWifiOta = false;
    }
    // Wi-Fi 网页大包下发期间短暂停顿 BLE 后台巡检，让出 ESP-Hosted C6 SDIO 通道
    if (p4WifiLargeTxActive && !p4BleOtaActive) {
      vTaskDelay(pdMS_TO_TICKS(15));
      continue;
    }
    const uint32_t now = millis();
    // 主机生命周期跟随 BLEDevice：若系统层关闭蓝牙导致 host deinit，这里放弃旧指针。
    if (now - lastHostCheckMs >= 500u) {
      lastHostCheckMs = now;
      const bool hostUp = BLEDevice::getInitialized();
      if (!hostUp && p4BleBridgeStarted) p4BleBridgeTeardown();
    }
    // 每 5 秒低频检测热点/STA 动态 IP 变化（避免每秒高频跨芯片 WiFi RPC 与 BLE/HTTP 抢 SDIO）
    if (p4BleBridgeStarted && p4BleInfoChar && (uint32_t)(now - lastIpSyncMs) >= 5000u) {
      lastIpSyncMs = now;
      const String curApIp = (p4NetworkApStarted && !uWifiAsleep) ? WiFi.softAPIP().toString() : String("");
      const String curStaIp = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : String("");
      if (curApIp != lastReportedApIp || curStaIp != lastReportedStaIp) {
        lastReportedApIp = curApIp;
        lastReportedStaIp = curStaIp;
        const String info = String("P4CAN-Link|") + FW_VERSION + "|proto=1|ap=" + curApIp + "|sta=" + curStaIp;
        p4BleInfoChar->setValue(info);
        if (p4BleConnected && !p4BleOtaActive && !p4BleTxn.active) {
          p4BleNotifyFmt("ip ap=%s sta=%s\n", curApIp.c_str(), curStaIp.c_str());
        }
      }
    }
    if (p4BleQueueFullPending) {
      p4BleQueueFullPending = false;
      p4BleNotifyLine("err cmd queue-full\n");
    }
    if (p4BleLinkDownPending) {
      p4BleLinkDownPending = false;
      p4BleQueueFullPending = false;
      p4BleLineLen = 0;
      ghostTicks = 0;
      if (p4BleCmdQueue) xQueueReset(p4BleCmdQueue);
      if (p4BleTxn.active) p4BleTxnReset(false);
      p4BleDrainApiJobQueue();
      if (p4BleOtaActive) p4BleOtaAbortAndRecover(nullptr);
      // 延迟 300 ms 重开广播：避免 ESP-Hosted C6 尚未释放连接句柄时立刻广播报 EBUSY 导致永久失联
      p4BleAdvRetryAtMs = now + 300u;
    }
    if (p4BleBridgeStarted && !p4BleConnected && p4BleAdvRetryAtMs != 0u &&
        (int32_t)(now - p4BleAdvRetryAtMs) >= 0) {
      p4BleAdvRetryAtMs = 0u;
      if (BLEDevice::getInitialized()) {
        BLEDevice::startAdvertising();
        p4BleAdvKickCount++;
      }
    }
    // 蓝牙广播存活与幽灵连接自愈看门狗（每 5 秒低频巡检）：
    // 修复 v3.1.7 致命缺陷：
    // 1) 绝不重复调用 adv->addServiceUUID()（会不断追加 UUID 导致广播包超 31B 永久失败并引发每 2.5s SDIO HCI 风暴）；
    // 2) 不在非 NimBLE 主机任务中直接调 ble_gap_conn_find()，避免跨任务锁竞态。
    if (p4BleBridgeStarted && p4BleServer && BLEDevice::getInitialized() &&
        (uint32_t)(now - lastAdvWatchdogMs) >= 5000u) {
      lastAdvWatchdogMs = now;
      if (p4BleConnected) {
        const bool linkAlive = p4BleServer->getConnectedCount() > 0;
        if (!linkAlive) {
          if (++ghostTicks >= 2u) {
            ghostTicks = 0;
            p4BleGhostResetCount++;
            p4BleOnLinkDown();
          }
        } else {
          ghostTicks = 0;
        }
      } else {
        ghostTicks = 0;
        if (fastAdvActive && (uint32_t)(now - fastAdvStartMs) >= 30000u) {
          fastAdvActive = false;
          BLEAdvertising *adv = BLEDevice::getAdvertising();
          if (adv) {
            BLEDevice::stopAdvertising();
            adv->setMinInterval(0x100); // 160 ms
            adv->setMaxInterval(0x140); // 200 ms
            BLEDevice::startAdvertising();
          }
        }
#if defined(CONFIG_NIMBLE_ENABLED)
        if (!ble_gap_adv_active()) {
          BLEDevice::startAdvertising();
          p4BleAdvKickCount++;
        }
#endif
      }
    }
    if (!p4BleBridgeStarted) {
      if (p4NetworkAllowsBle() && !otaInProgress) {
        if (BLEDevice::getInitialized() || BLEDevice::init(P4BLE_DEVICE_NAME)) {
          // 对齐官方 P4Link：MTU 247（App 同样 requestMtu(247)），单包封顶 191B。
          BLEDevice::setMTU(247);
          if (p4BleBridgeStartServer()) {
            fastAdvActive = true;
            fastAdvStartMs = now;
          }
        }
      }
      if (!p4BleBridgeStarted) {
        vTaskDelay(pdMS_TO_TICKS(250));
        continue;
      }
    }

    // 1) OTA 帧优先处理（刷写期间不让 HTTP 隧道插队）
    if (p4BleOtaActive) {
      p4BleOtaDrainQueue(true);
      // 45 秒没有任何有效字节写入才算真正停滞（按 App 窗口流控，正常刷写远大于总时长）。
      if (p4BleOtaActive && (uint32_t)(millis() - p4BleOtaLastWriteMs) > 45000u) {
        otaSuccess = false;
        p4BleOtaAbortAndRecover("err ota timeout\n");
      }
    }

    // 2) 命令队列
    P4BleCmdMsg msg;
    bool gotAny = false;
    while (xQueueReceive(p4BleCmdQueue, &msg, 0) == pdTRUE) {
      gotAny = true;
      for (uint16_t i = 0; i < msg.len; i++) {
        const char ch = (char)msg.data[i];
        if (ch == '\n' || ch == '\r') {
          if (p4BleLineLen > 0) {
            p4BleLineBuf[p4BleLineLen] = '\0';
            p4BleLineLen = 0;
            p4BleHandleLine(String(p4BleLineBuf));
          }
          continue;
        }
        if (p4BleLineLen >= P4BLE_CMD_MAX_LINE) {
          p4BleLineLen = 0;
          p4BleNotifyLine("err cmd too-long\n");
          continue;
        }
        p4BleLineBuf[p4BleLineLen++] = ch;
      }
    }

    // 3) HTTP 隧道 body 拼装 15 秒未完成自动回收并回标准 HTTP 帧
    if (p4BleTxn.active && (uint32_t)(now - p4BleTxn.startedMs) > 15000u) {
      const uint32_t tid = p4BleTxn.id;
      p4BleTxnReset(false);
      p4BleNotifyHttpError(tid, 408, "api-body-timeout");
    }

    if (!gotAny) vTaskDelay(pdMS_TO_TICKS(p4BleOtaActive ? 1 : 4));
  }
}

static void p4BleBridgeStartTask() {
  if (p4BleBridgeTaskHandle) return;
  if (!p4BleCmdQueue) p4BleCmdQueue = xQueueCreate(64, sizeof(P4BleCmdMsg));
  if (!p4BleOtaQueue) p4BleOtaQueue = xQueueCreate(64, sizeof(P4BleOtaMsg));
  if (!p4BleApiJobQueue) p4BleApiJobQueue = xQueueCreate(1, sizeof(P4BleApiJob *));
  (void)p4BleGetTxMutex();
  if (!p4BleCmdQueue || !p4BleOtaQueue || !p4BleApiJobQueue) {
    P4CAN_SERIAL_PRINTLN("[BLE-BRIDGE] queue alloc failed");
    return;
  }
  if (!p4BleApiWorkerHandle) {
    if (xTaskCreatePinnedToCore(p4BleApiWorkerTask, "bleApi", 8192, nullptr, 1,
                                &p4BleApiWorkerHandle, 0) != pdPASS) {
      p4BleApiWorkerHandle = nullptr;
      P4CAN_SERIAL_PRINTLN("[BLE-BRIDGE] api worker create failed");
    }
  }
  // 与 webTask(1) 同优先级：OTA 期间 Update.write() 擦 Flash 会长时间占用 CPU，
  // 若本任务优先级更高会饿死 Core 0 上的 esp-hosted Wi-Fi 任务导致热点掉线。
  if (xTaskCreatePinnedToCore(p4BleBridgeTask, "bleBridge", 8192, nullptr, 1,
                              &p4BleBridgeTaskHandle, 0) != pdPASS) {
    p4BleBridgeTaskHandle = nullptr;
    P4CAN_SERIAL_PRINTLN("[BLE-BRIDGE] task create failed");
  }
}

static String p4BleBridgeStatsJson() {
  String j = "{";
  j += "\"started\":"; j += p4BleBridgeStarted ? "true" : "false";
  j += ",\"connected\":"; j += p4BleConnected ? "true" : "false";
#if defined(CONFIG_NIMBLE_ENABLED)
  j += ",\"advActive\":"; j += (BLEDevice::getInitialized() && ble_gap_adv_active()) ? "true" : "false";
#endif
  j += ",\"mtu\":"; j += String((unsigned)p4BleMtu);
  j += ",\"chunk\":"; j += String((unsigned)p4BleChunkSize());
  j += ",\"cmds\":"; j += String((unsigned long)p4BleCmdCount);
  j += ",\"apiOk\":"; j += String((unsigned long)(p4BleApiCount - p4BleApiFail));
  j += ",\"apiFail\":"; j += String((unsigned long)p4BleApiFail);
  j += ",\"advKicks\":"; j += String((unsigned long)p4BleAdvKickCount);
  j += ",\"ghostResets\":"; j += String((unsigned long)p4BleGhostResetCount);
  j += ",\"otaActive\":"; j += p4BleOtaActive ? "true" : "false";
  j += ",\"otaWritten\":"; j += String((unsigned long)p4BleOtaWritten);
  j += ",\"otaSize\":"; j += String((unsigned long)p4BleOtaSize);
  j += "}";
  return j;
}

static void httpBleBridgeStats() {
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", p4BleBridgeStatsJson());
}
