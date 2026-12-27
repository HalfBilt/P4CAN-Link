#pragma once
// ═══════════════════════════════════════════════════════════════════════════
// P4CAN Link 板卡健康：芯片温控 + 启动黑匣子（板卡异常重启溯源）
//
// 思路参考 lipanlp/Tesla-P4CAN-Ultra 的板卡诊断模块（详见 THIRD_PARTY.md）：
//   · ESP-IDF 内部硬件温度传感器（自动在 [-10,80]°C 与 [20,100]°C 量程切换）；
//   · RTC_NOINIT_ATTR CRC32 面包屑每 2s 更新一次（记录本次已运行秒数、芯片温度、
//     剩余堆内存），即使发生 Panic / 看门狗 / 欠压复位，下次上电也能还原「复位前」
//     板子工作了多久、芯片多热、内存剩多少；
//   · NVS 保存最近 10 次启动记录（含 esp_reset_reason 复位原因），写入放在独立
//     小缓冲区里一次性提交，避免高频擦写 Flash。
// ═══════════════════════════════════════════════════════════════════════════

#include <Arduino.h>
#include <Preferences.h>
#include <driver/temperature_sensor.h>
#include <esp_system.h>
#include <nvs.h>

static constexpr uint32_t BD_RTC_MAGIC = 0x46424C31u; // "FBL1"
static constexpr uint32_t BD_LOG_MAGIC = 0x46424C4Eu; // "FBLN"
static constexpr uint8_t BD_LOG_CAP = 10u;

struct __attribute__((packed)) BdBreadcrumb {
  uint32_t magic;
  uint32_t bootSeq;
  uint32_t uptimeSec;
  int16_t chipTempX10;
  uint16_t freeHeapKb;
  uint32_t crc;
};

struct __attribute__((packed)) BdBootRecord {
  uint32_t bootSeq;
  uint8_t resetReason;      // esp_reset_reason_t
  uint8_t prevValid;        // 是否有上一次运行的面包屑
  uint16_t curHeapKb;       // 本次启动记录时的剩余堆 (KB)
  uint32_t prevUptimeSec;   // 上次异常/正常关机前已运行秒数
  int16_t prevTempX10;      // 上次最后记录时的芯片温度 (0.1°C)
  uint16_t prevHeapKb;      // 上次最后记录时的剩余堆 (KB)
  uint32_t bootMs;          // 本次启动到写入记录时的耗时 (ms)
};

struct __attribute__((packed)) BdLogBlob {
  uint32_t magic;
  uint8_t head;
  uint8_t count;
  uint16_t reserved;
  uint32_t bootSeqCounter;
  uint32_t crc;
  BdBootRecord rec[BD_LOG_CAP];
};

static RTC_NOINIT_ATTR BdBreadcrumb bdRtc;
static portMUX_TYPE bdMux = portMUX_INITIALIZER_UNLOCKED;
static temperature_sensor_handle_t bdTempHandle = nullptr;
static bool bdTempHighRange = false;
static bool bdTempValid = false;
static int16_t bdTempX10 = -32768;
static int16_t bdPeakTempX10 = -32768;
static uint32_t bdLastSampleMs = 0;
static bool bdBootRecorded = false;
static uint8_t bdResetReason = 0;
static uint32_t bdBootSeq = 1;
static BdBootRecord bdCurrentRamRec = {};
static bool bdCurrentRamOnly = false;

static uint32_t bdCrc32(const uint8_t *data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (uint8_t b = 0; b < 8; ++b) crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
  }
  return ~crc;
}

static uint32_t bdBreadcrumbCrc(const BdBreadcrumb &b) {
  return bdCrc32(reinterpret_cast<const uint8_t *>(&b), sizeof(BdBreadcrumb) - sizeof(uint32_t));
}

static bool bdInstallTempRange(bool highRange) {
  if (bdTempHandle) {
    (void)temperature_sensor_disable(bdTempHandle);
    (void)temperature_sensor_uninstall(bdTempHandle);
    bdTempHandle = nullptr;
  }
  temperature_sensor_config_t cfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(-10, 80);
  if (highRange) {
    temperature_sensor_config_t hiCfg = TEMPERATURE_SENSOR_CONFIG_DEFAULT(20, 100);
    cfg = hiCfg;
  }
  if (temperature_sensor_install(&cfg, &bdTempHandle) != ESP_OK || !bdTempHandle) {
    bdTempHandle = nullptr;
    return false;
  }
  if (temperature_sensor_enable(bdTempHandle) != ESP_OK) {
    (void)temperature_sensor_uninstall(bdTempHandle);
    bdTempHandle = nullptr;
    return false;
  }
  bdTempHighRange = highRange;
  return true;
}

static void bdSampleTemp(uint32_t now) {
  if (bdTempHandle == nullptr) {
    if (!bdInstallTempRange(false) && !bdInstallTempRange(true)) return;
  }
  float c = 0.0f;
  esp_err_t err = temperature_sensor_get_celsius(bdTempHandle, &c);
  // 超量程时自动切换到另一个温度区间
  if (err != ESP_OK || !isfinite(c)) {
    if (bdInstallTempRange(!bdTempHighRange)) {
      (void)temperature_sensor_get_celsius(bdTempHandle, &c);
    }
  }
  if (c > -50.0f && c < 150.0f) {
    portENTER_CRITICAL(&bdMux);
    bdTempX10 = (int16_t)lroundf(c * 10.0f);
    if (bdPeakTempX10 == -32768 || bdTempX10 > bdPeakTempX10) bdPeakTempX10 = bdTempX10;
    bdTempValid = true;
    portEXIT_CRITICAL(&bdMux);
  }
  (void)now;
}

static bool bdReadBlob(BdLogBlob &blob) {
  memset(&blob, 0, sizeof(blob));
  Preferences p;
  if (!p.begin("fusion", true)) return false;
  size_t n = p.getBytesLength("bootlog");
  bool ok = (n == sizeof(BdLogBlob)) && p.getBytes("bootlog", &blob, sizeof(BdLogBlob)) == sizeof(BdLogBlob);
  p.end();
  if (!ok || blob.magic != BD_LOG_MAGIC ||
      blob.crc != bdCrc32(reinterpret_cast<const uint8_t *>(&blob), sizeof(BdLogBlob) - sizeof(uint32_t))) {
    memset(&blob, 0, sizeof(blob));
    blob.magic = BD_LOG_MAGIC;
    return false;
  }
  return true;
}

static bool bdWriteBlob(const BdLogBlob &in) {
  BdLogBlob tmp = in;
  tmp.magic = BD_LOG_MAGIC;
  tmp.crc = bdCrc32(reinterpret_cast<const uint8_t *>(&tmp), sizeof(BdLogBlob) - sizeof(uint32_t));
  Preferences p;
  if (!p.begin("fusion", false)) return false;
  const bool ok = p.putBytes("bootlog", &tmp, sizeof(BdLogBlob)) == sizeof(BdLogBlob);
  p.end();
  return ok;
}

static void boardDiagBegin() {
  bdResetReason = (uint8_t)esp_reset_reason();
  BdLogBlob blob;
  bdReadBlob(blob);
  const uint32_t nextSeq = blob.bootSeqCounter + 1u;
  blob.bootSeqCounter = nextSeq;
  bdBootSeq = nextSeq;

  const bool rtcValid = (bdRtc.magic == BD_RTC_MAGIC && bdRtc.crc == bdBreadcrumbCrc(bdRtc));

  BdBootRecord r = {};
  r.bootSeq = nextSeq;
  r.resetReason = bdResetReason;
  r.prevValid = rtcValid ? 1u : 0u;
  r.curHeapKb = (uint16_t)(ESP.getFreeHeap() / 1024u);
  r.prevUptimeSec = rtcValid ? bdRtc.uptimeSec : 0u;
  r.prevTempX10 = rtcValid ? bdRtc.chipTempX10 : -32768;
  r.prevHeapKb = rtcValid ? bdRtc.freeHeapKb : 0u;
  r.bootMs = (uint32_t)millis();

  // 手套箱 USB 供电每次休眠都会断电冷启动：正常上电（POWERON / DEEPSLEEP）仅留存 RAM，
  // 绝不每次上电擦写 NVS Flash（既防断电瞬间写坏 NVS，又避免数千次无意义磨损）；
  // 仅在异常复位（Panic / 看门狗 / 欠压 / 软件重启）或首次无记录时才落盘归档。
  const bool isNormalColdBoot =
      (bdResetReason == ESP_RST_POWERON || bdResetReason == ESP_RST_DEEPSLEEP);
  if (!isNormalColdBoot || blob.count == 0u) {
    blob.rec[blob.head] = r;
    blob.head = (uint8_t)((blob.head + 1u) % BD_LOG_CAP);
    if (blob.count < BD_LOG_CAP) blob.count++;
    (void)bdWriteBlob(blob);
    bdCurrentRamOnly = false;
  } else {
    bdCurrentRamRec = r;
    bdCurrentRamOnly = true;
  }
  bdBootRecorded = true;

  // 清零 RTC 面包屑并写入本次新 bootSeq，随后由 tick 每 2s 刷新
  memset(&bdRtc, 0, sizeof(bdRtc));
  bdRtc.magic = BD_RTC_MAGIC;
  bdRtc.bootSeq = nextSeq;
  bdRtc.chipTempX10 = -32768;
  bdRtc.crc = bdBreadcrumbCrc(bdRtc);
}

// 每 1~2 秒在 loop() 调用一次，非阻塞
static void boardDiagTick() {
  const uint32_t now = (uint32_t)millis();
  if (bdLastSampleMs != 0u && (uint32_t)(now - bdLastSampleMs) < 2000u) return;
  bdLastSampleMs = now;
  bdSampleTemp(now);

  // 更新 RTC 面包屑（不写 Flash）
  portENTER_CRITICAL(&bdMux);
  const int16_t tNow = bdTempX10;
  portEXIT_CRITICAL(&bdMux);
  bdRtc.magic = BD_RTC_MAGIC;
  bdRtc.bootSeq = bdBootSeq;
  bdRtc.uptimeSec = now / 1000u;
  bdRtc.chipTempX10 = tNow;
  bdRtc.freeHeapKb = (uint16_t)(ESP.getFreeHeap() / 1024u);
  bdRtc.crc = bdBreadcrumbCrc(bdRtc);
}

static const char *bdResetReasonText(uint8_t r) {
  switch (r) {
    case ESP_RST_POWERON:   return "上电启动";
    case ESP_RST_EXT:       return "外部复位";
    case ESP_RST_SW:        return "软件重启";
    case ESP_RST_PANIC:     return "异常崩溃 Panic";
    case ESP_RST_INT_WDT:   return "中断看门狗";
    case ESP_RST_TASK_WDT:  return "任务看门狗";
    case ESP_RST_WDT:       return "其他看门狗";
    case ESP_RST_DEEPSLEEP: return "深度睡眠唤醒";
    case ESP_RST_BROWNOUT:  return "欠压复位 Brownout";
    case ESP_RST_SDIO:      return "SDIO 复位";
    case ESP_RST_USB:       return "USB 复位";
    case ESP_RST_JTAG:      return "JTAG 复位";
    default:                return "其他/未知";
  }
}

static String boardDiagJson() {
  BdLogBlob blob;
  bdReadBlob(blob);

  portENTER_CRITICAL(&bdMux);
  const bool tv = bdTempValid;
  const int16_t tNow = bdTempX10, tPeak = bdPeakTempX10;
  portEXIT_CRITICAL(&bdMux);

  String s;
  s.reserve(1800);
  JsonWriterArduino jw(s);
  jw.boolean("ok", true);
  jw.boolean("chipTempSeen", tv);
  jw.fixed("chipTempC", tv ? tNow : 0, 1);
  jw.fixed("chipPeakC", (tv && tPeak != -32768) ? tPeak : 0, 1);
  jw.boolean("chipTempWarn", tv && tNow >= 650);  // >=65°C 提示
  jw.boolean("chipTempHot", tv && tNow >= 780);   // >=78°C 高温
  jw.u32("resetReason", bdResetReason);
  jw.string("resetReasonText", bdResetReasonText(bdResetReason));
  jw.u32("freeHeapKb", ESP.getFreeHeap() / 1024u);
  jw.u32("minFreeHeapKb", ESP.getMinFreeHeap() / 1024u);
  jw.u32("bootSeq", bdBootSeq);
  jw.u32("uptimeSec", millis() / 1000u);

  // 倒序输出（最新一条在最前；正常冷上电时首条展示 RAM 中的本次记录，其余展示 NVS 归档）
  String arr = "[";
  auto appendRec = [&](const BdBootRecord &r, bool first) {
    if (!first) arr += ",";
    arr += "{\"bootSeq\":";
    arr += String(r.bootSeq);
    arr += ",\"resetReason\":";
    arr += String(r.resetReason);
    arr += ",\"reason\":\"";
    arr += bdResetReasonText(r.resetReason);
    arr += "\",\"prevValid\":";
    arr += r.prevValid ? "true" : "false";
    arr += ",\"prevUptimeSec\":";
    arr += String(r.prevUptimeSec);
    arr += ",\"prevTempC\":";
    if (r.prevTempX10 == -32768) arr += "null";
    else { char b[12]; snprintf(b, sizeof(b), "%.1f", r.prevTempX10 / 10.0); arr += b; }
    arr += ",\"prevHeapKb\":";
    arr += String(r.prevHeapKb);
    arr += ",\"curHeapKb\":";
    arr += String(r.curHeapKb);
    arr += ",\"bootMs\":";
    arr += String(r.bootMs);
    arr += "}";
  };
  uint8_t emitted = 0u;
  if (bdCurrentRamOnly) {
    appendRec(bdCurrentRamRec, true);
    emitted = 1u;
  }
  for (uint8_t k = 0; k < blob.count && emitted < BD_LOG_CAP; ++k) {
    const uint8_t idx = (uint8_t)((blob.head + BD_LOG_CAP - 1u - k) % BD_LOG_CAP);
    appendRec(blob.rec[idx], emitted == 0u);
    emitted++;
  }
  arr += "]";
  jw.raw("bootLog", arr);
  jw.finish();
  return s;
}
