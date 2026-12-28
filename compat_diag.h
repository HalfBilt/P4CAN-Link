#pragma once
// baicyber App 兼容只读诊断接口（基于本仓库已有 board_diag / tlssc-nr 数据，不引入额外注入逻辑）。

static String compatChipTempJson() {
  portENTER_CRITICAL(&bdMux);
  const bool tv = bdTempValid;
  const int16_t tNow = bdTempX10;
  portEXIT_CRITICAL(&bdMux);
  String s; JsonWriterArduino jw(s);
  jw.boolean("ok", true);
  jw.boolean("seen", tv);
  if (tv) jw.fixed("chipTempC", tNow, 1); else jw.u32("chipTempC", 0);
  jw.finish();
  return s;
}

static String compatLastRunJson() {
  BdLogBlob blob;
  bdReadBlob(blob);
  const bool hasLast = blob.count > 0u;
  const uint8_t newestIdx = hasLast ? (uint8_t)((blob.head + BD_LOG_CAP - 1u) % BD_LOG_CAP) : 0u;
  BdBootRecord rec = {};
  if (hasLast) rec = blob.rec[newestIdx];

  const bool crumbValid = (bdRtc.magic == BD_RTC_MAGIC) && (bdBreadcrumbCrc(bdRtc) == bdRtc.crc);
  // 本次上电时从面包屑/首条记录还原「上一次运行」
  const bool prevValid = hasLast ? (rec.prevValid != 0) : crumbValid;
  const uint32_t prevUp = hasLast ? rec.prevUptimeSec : (crumbValid ? bdRtc.uptimeSec : 0u);
  const uint32_t prevHeapKb = hasLast ? rec.prevHeapKb : (crumbValid ? bdRtc.freeHeapKb : 0u);
  uint8_t rr = bdResetReason;

  String s; s.reserve(600);
  JsonWriterArduino jw(s);
  jw.boolean("ok", true);
  jw.boolean("rtcRetentionValid", true);
  jw.u32("resetReason", rr);
  jw.string("lastResetReasonName", bdResetReasonText(rr));
  jw.string("fwVersion", FW_VERSION);
  jw.boolean("hasRecord", hasLast);
  jw.beginObject("lastRun");
  jw.boolean("valid", prevValid);
  jw.string("stageName", "RUN_LOOP");
  jw.u32("stageMs", 0);
  jw.u32("uptimeSec", prevUp);
  jw.u32("heapFree", prevHeapKb * 1024u);
  jw.u32("heapMin", (uint32_t)ESP.getMinFreeHeap());
  jw.u32("rxA", 0);
  jw.u32("rxB", 0);
  jw.u32("rxC", 0);
  jw.u32("rejected", 0);
  jw.u32("busOff", 0);
  jw.string("source", "board_diag");
  if (prevValid && hasLast) jw.fixed("prevTempC", rec.prevTempX10, 1);
  jw.endObject();
  jw.finish();
  return s;
}

static String compatRebootRecordJson() {
  BdLogBlob blob;
  bdReadBlob(blob);
  String s; s.reserve(1600);
  JsonWriterArduino jw(s);
  jw.boolean("ok", true);
  jw.u32("bootSeq", bdBootSeq);
  jw.u32("resetReason", bdResetReason);
  jw.string("lastResetReasonName", bdResetReasonText(bdResetReason));
  jw.boolean("rtcRetentionValid", true);
  jw.u32("count", blob.count);
  String arr = "[";
  for (uint8_t k = 0; k < blob.count; ++k) {
    const uint8_t idx = (uint8_t)((blob.head + BD_LOG_CAP - 1u - k) % BD_LOG_CAP);
    const BdBootRecord &r = blob.rec[idx];
    if (k) arr += ",";
    arr += '{';
    arr += "\"bootSeq\":";
    arr += String(r.bootSeq);
    arr += ",\"resetReason\":";
    arr += String(r.resetReason);
    arr += ",\"reason\":\"";
    arr += bdResetReasonText(r.resetReason);
    arr += '\"';
    arr += ",\"prevValid\":";
    arr += (r.prevValid ? "true" : "false");
    arr += ",\"prevUptimeSec\":";
    arr += String(r.prevUptimeSec);
    arr += ",\"prevHeapKb\":";
    arr += String(r.prevHeapKb);
    arr += ",\"curHeapKb\":";
    arr += String(r.curHeapKb);
    arr += ",\"bootMs\":";
    arr += String(r.bootMs);
    arr += '}';
  }
  arr += "]";
  jw.raw("records", arr);
  jw.finish();
  return s;
}

static String compatEapNrStatsJson() {
  const uint32_t now = (uint32_t)millis();
  const bool profileOk = tlssNrProfileSupported();
  const bool prereq = tlssNrRestoreActive() && profileOk;
  const uint32_t winMs = tlssNrWindowMs();
  uint32_t left = 0;
  if (tlssNrWindowActive && tlssNrArmedMs != 0u && (uint32_t)(now - tlssNrArmedMs) <= winMs)
    left = (winMs - (uint32_t)(now - tlssNrArmedMs)) / 1000u;
  const bool windowActive = tlssNrWindowActive && left > 0u;
  String hex;
  if (tlssNrFrameValid)
    for (uint8_t i = 0; i < tlssNrFrameLen; i++) {
      char b[3]; snprintf(b, sizeof(b), "%02X", tlssNrFrame[i]); hex += b;
    }
  const float stockAge = tlssNrStockMs ? (float)(now - tlssNrStockMs) / 1000.0f : -1.0f;

  String s; s.reserve(900);
  JsonWriterArduino jw(s);
  jw.boolean("ok", true);
  jw.beginObject("eapNr");
  jw.boolean("enabled", tlssNrEnabled);
  jw.boolean("banned", tlssNrBanned);
  jw.boolean("restore", tlssNrRestore);
  jw.boolean("prereq", prereq);
  jw.boolean("windowActive", windowActive);
  jw.boolean("asleep", false);
  jw.boolean("cacheValid", tlssNrFrameValid);
  jw.u32("cacheLen", tlssNrFrameLen);
  jw.string("cacheHex", hex);
  jw.boolean("persisted", tlssNrPersisted);
  jw.u32("stockRx", tlssNrStockRx);
  if (stockAge >= 0) jw.fixed("stockAge", (int32_t)(stockAge * 10), 1);
  jw.u32("replayOk", tlssNrReplayOk);
  jw.u32("replayFail", tlssNrReplayFail);
  jw.u32("replayBusy", tlssNrReplayBusy);
  jw.u32("gateReject", tlssNrReplaySkip);
  jw.u32("echoOk", tlssNrEchoOk);
  jw.u32("burst", tlssNrBurst);
  jw.u32("wakeRearms", tlssNrWakeRearms);
  jw.u32("windows", tlssNrWakeRearms + 1u);
  jw.string("armReason", "poweron");
  jw.string("endReason", "timeout");
  jw.u32("resetReason", bdResetReason);
  jw.boolean("powerOnBoot", bdResetReason == ESP_RST_POWERON);
  jw.u32("taskStartMs", 0);
  jw.u32("bootDeferMs", 0);
  jw.boolean("canBBoosted", false);
  jw.endObject();
  jw.finish();
  return s;
}

static void httpCompatChipTemp() { server.send(200, "application/json", compatChipTempJson()); }
static void httpCompatLastRun() { server.send(200, "application/json", compatLastRunJson()); }
static void httpCompatRebootRecord() { server.send(200, "application/json", compatRebootRecordJson()); }
static void httpCompatEapNr() { server.send(200, "application/json", compatEapNrStatsJson()); }
