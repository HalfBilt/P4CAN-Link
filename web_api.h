#include "r79_timing_web.h"
#pragma once
#include "can_error_diag_macros.h"
#include <stdarg.h>
#include <new>
#include <sys/socket.h>
#include <sys/select.h>
#include "text_format_arduino.h"

// WEB API / OTA / DASHBOARD SERVICE
// Kept in the same translation unit to preserve proven runtime behavior.

// ─── WebServer Anti-Hang Self-Healing Watchdog & Low-Heap Guard ─────
// Serializes active client fd ownership between Core 0 (webTask middleware)
// and Core 1 (loop() 1 Hz watchdog) so shutdown() never touches a closed
// or recycled fd (zero ABA race, zero NetworkClient cross-core access).
static SemaphoreHandle_t webWdgMutex = nullptr;
static int webWdgActiveFd = -1;
static uint32_t webWdgReqStartMs = 0u;
static bool webWdgReqIsLongExport = false;
static uint8_t webWdgUnwritableTicks = 0u;
static volatile uint32_t webWdgStallCount = 0u;
static volatile uint32_t webWdgStallPeakMs = 0u;
static volatile uint32_t webWdgLastStallMs = 0u;

struct WebWdgArmGuard {
  bool armed;
  explicit WebWdgArmGuard(bool a) : armed(a) {}
  ~WebWdgArmGuard() {
    if (!armed) return;
    SemaphoreHandle_t mtx = __atomic_load_n(&webWdgMutex, __ATOMIC_ACQUIRE);
    if (mtx != nullptr && xSemaphoreTake(mtx, portMAX_DELAY) == pdTRUE) {
      webWdgActiveFd = -1;
      webWdgReqStartMs = 0u;
      webWdgReqIsLongExport = false;
      webWdgUnwritableTicks = 0u;
      xSemaphoreGive(mtx);
    }
  }
};

static bool webServerWatchdogMiddleware(WebServer &srv, Middleware::Callback next) {
  ultraWifiTouch();
  const String uri = srv.uri();
  const bool exempt = (uri == "/update") || (uri == "/") || (uri == "/apple-touch-icon.png") || uri.startsWith("/fonts/") || otaInProgress;
  const bool isLongExport = uri.endsWith(".csv") || uri.endsWith(".json") || uri.endsWith(".bin") || uri.endsWith(".p4cb");
  bool armed = false;
  SemaphoreHandle_t mtx = __atomic_load_n(&webWdgMutex, __ATOMIC_ACQUIRE);
  if (!exempt && mtx != nullptr) {
    const int fd = srv.client().fd();
    if (fd >= 0 && xSemaphoreTake(mtx, pdMS_TO_TICKS(50)) == pdTRUE) {
      webWdgActiveFd = fd;
      webWdgReqStartMs = millis();
      webWdgReqIsLongExport = isLongExport;
      webWdgUnwritableTicks = 0u;
      armed = true;
      xSemaphoreGive(mtx);
    }
  }
  WebWdgArmGuard guard(armed);
  return next();
}

static void webServerWatchdogTick() {
  if (otaInProgress || p4WifiLargeTxActive) return;
  SemaphoreHandle_t mtx = __atomic_load_n(&webWdgMutex, __ATOMIC_ACQUIRE);
  if (mtx == nullptr) return;
  if (xSemaphoreTake(mtx, 0) != pdTRUE) return;

  const int fd = webWdgActiveFd;
  const uint32_t startMs = webWdgReqStartMs;
  const bool isLong = webWdgReqIsLongExport;
  if (fd < 0 || otaInProgress || p4WifiLargeTxActive) {
    webWdgUnwritableTicks = 0u;
    xSemaphoreGive(mtx);
    return;
  }

  // Do not call select() from Core 1 on Core 0's active LWIP socket (unsafe cross-task LWIP race).
  // Only intervene on a hard timeout when a non-static request is genuinely wedged.
  const uint32_t now = millis();
  const uint32_t elapsed = now - startMs;
  const uint32_t hardMs = isLong ? 45000u : 18000u;

  if (elapsed >= hardMs && !otaInProgress && !p4WifiLargeTxActive) {
    shutdown(fd, SHUT_RDWR);
    webWdgActiveFd = -1;
    webWdgReqStartMs = 0u;
    webWdgUnwritableTicks = 0u;
    __atomic_fetch_add(&webWdgStallCount, 1u, __ATOMIC_RELAXED);
    __atomic_store_n(&webWdgLastStallMs, now, __ATOMIC_RELAXED);
    const uint32_t prevPeak = __atomic_load_n(&webWdgStallPeakMs, __ATOMIC_RELAXED);
    if (elapsed > prevPeak) {
      __atomic_store_n(&webWdgStallPeakMs, elapsed, __ATOMIC_RELAXED);
    }
  }
  xSemaphoreGive(mtx);
}

static bool httpLowHeapGuard(uint32_t minFreeHeap = 24576u, uint32_t minInternalFree = 16384u) {
  const uint32_t freeHeap = ESP.getFreeHeap();
  const uint32_t maxAlloc = ESP.getMaxAllocHeap();
  const uint32_t intFree = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (freeHeap < minFreeHeap || maxAlloc < (minFreeHeap / 2u) || intFree < minInternalFree) {
    server.sendHeader("Cache-Control", "no-store");
    server.sendHeader("Retry-After", "2");
    server.send(503, "application/json", "{\"ok\":false,\"error\":\"low-heap\"}");
    return true;
  }
  return false;
}

static void httpSystemHeap() {
  char buf[280];
  const uint32_t freeHeap = ESP.getFreeHeap();
  const uint32_t minFree = ESP.getMinFreeHeap();
  const uint32_t maxAlloc = ESP.getMaxAllocHeap();
  const uint32_t intFree = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  const uint32_t intMin = (uint32_t)heap_caps_get_minimum_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  const uint32_t psramFree = (uint32_t)heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  const uint32_t uptimeS = (uint32_t)((millis() - bootTime) / 1000u);
  const uint32_t stalls = __atomic_load_n(&webWdgStallCount, __ATOMIC_RELAXED);
  const uint32_t stallPeak = __atomic_load_n(&webWdgStallPeakMs, __ATOMIC_RELAXED);
  snprintf(
    buf, sizeof(buf),
    "{\"ok\":true,\"fw\":\"%s\",\"free\":%lu,\"min\":%lu,\"maxAlloc\":%lu,"
    "\"intFree\":%lu,\"intMin\":%lu,\"psramFree\":%lu,\"uptimeS\":%lu,"
    "\"webStalls\":%lu,\"webStallPeakMs\":%lu}",
    FW_VERSION,
    (unsigned long)freeHeap, (unsigned long)minFree, (unsigned long)maxAlloc,
    (unsigned long)intFree, (unsigned long)intMin, (unsigned long)psramFree,
    (unsigned long)uptimeS, (unsigned long)stalls, (unsigned long)stallPeak);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", buf);
}

static void httpWifiSleepStats() {
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", ultraWifiSleepStatsJson());
}

static void httpWifiSleepUpdate() {
  if (server.hasArg("wake") && (server.arg("wake") == "1" || server.arg("wake") == "true")) {
    const bool ok = ultraWifiWakeNow();
    server.sendHeader("Cache-Control", "no-store");
    server.send(ok ? 200 : 500, "application/json", ultraWifiSleepStatsJson());
    return;
  }
  if (server.hasArg("now") && (server.arg("now") == "1" || server.arg("now") == "true")) {
    const bool ok = ultraWifiSleepNow();
    server.sendHeader("Cache-Control", "no-store");
    server.send(ok ? 200 : 500, "application/json", ultraWifiSleepStatsJson());
    return;
  }
  bool on = uWifiSleepEnabled;
  uint8_t minutes = uWifiSleepMin;
  uint8_t bootDelaySec = uWifiBootDelaySec;
  bool driveAutoOff = uWifiDriveAutoOff;
  bool lowPower = uWifiLowPower;
  if (server.hasArg("enabled")) {
    const String v = server.arg("enabled");
    on = (v == "1" || v == "true" || v == "on");
  }
  if (server.hasArg("minutes")) {
    int m = server.arg("minutes").toInt();
    if (m < 1) m = 1; else if (m > 120) m = 120;
    minutes = (uint8_t)m;
  }
  if (server.hasArg("bootDelaySec")) {
    int d = server.arg("bootDelaySec").toInt();
    if (d < 0) d = 0; else if (d > 60) d = 60;
    bootDelaySec = (uint8_t)d;
  }
  if (server.hasArg("driveAutoOff")) {
    const String v = server.arg("driveAutoOff");
    driveAutoOff = (v == "1" || v == "true" || v == "on");
  }
  if (server.hasArg("lowPower")) {
    const String v = server.arg("lowPower");
    lowPower = (v == "1" || v == "true" || v == "on");
  }
  const bool ok = ultraWifiSleepSave(on, minutes, bootDelaySec, driveAutoOff, lowPower);
  server.sendHeader("Cache-Control", "no-store");
  server.send(ok ? 200 : 500, "application/json", ultraWifiSleepStatsJson());
}

static void httpApWiperStats() {
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", apWiperStatsJson());
}

static void httpApWiperUpdate() {
  if (activeProfileIsYl()) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"BODY TX unavailable on current profile\"}");
    return;
  }
  portENTER_CRITICAL(&apWiperMux);
  bool on = apWiperOffEnabled;
  bool always = apWiperAlways;
  portEXIT_CRITICAL(&apWiperMux);
  if (server.hasArg("enabled")) {
    const String v = server.arg("enabled");
    on = (v == "1" || v == "true" || v == "on");
  }
  if (server.hasArg("always")) {
    const String v = server.arg("always");
    always = (v == "1" || v == "true" || v == "on");
  }
  const bool ok = apWiperSaveConfig(on, always);
  server.sendHeader("Cache-Control", "no-store");
  server.send(ok ? 200 : 500, "application/json", apWiperStatsJson());
}

static void httpCanSelfTest() {
  String err;
  const bool ok = canRunBenchSelfTestSafe(err);
  String resp;
  JsonWriterArduino jw(resp);
  jw.boolean("ok", ok);
  if (!ok) jw.string("error", err.c_str());
  jw.u32("st0", p4CanSelfTest[0]);
  jw.u32("st1", p4CanSelfTest[1]);
  jw.u32("st2", p4CanSelfTest[2]);
  jw.boolean("anyMismatch", p4CanAnyRoleMismatch());
  jw.finish();
  server.sendHeader("Cache-Control", "no-store");
  server.send(ok ? 200 : 409, "application/json", resp);
}

// ═══════════════════════════════════════════════════════════════
// WEB SERVER
// ═══════════════════════════════════════════════════════════════


static void httpPedalMapStats(){server.send(200,"application/json",pedalMapStatsJson());}

static void httpPedalMapSet() {
  if (!activeProfilePedalMapSupported()) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"PedalMap is unavailable for current vehicle/CAN topology\"}");
    return;
  }
  if (!server.hasArg("mode")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"missing mode\"}");
    return;
  }
  String mode = server.arg("mode");
  mode.toUpperCase();
  uint8_t target = PEDAL_MAP_RAW_STOCK;
  if (mode == "STOCK") target = PEDAL_MAP_RAW_STOCK;
  else if (mode == "CHILL" || mode == "COMFORT" || mode == "0") target = PEDAL_MAP_RAW_CHILL;
  else if (mode == "SPORT" || mode == "1") target = PEDAL_MAP_RAW_SPORT;
  else if (mode == "PERFORMANCE" || mode == "2") target = PEDAL_MAP_RAW_PERFORMANCE;
  else {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid mode\"}");
    return;
  }

  // Deliberately runtime-only. No Preferences/NVS write is allowed here.
  if (!requestPedalMapMode(target, "SETTINGS PedalMap")) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"PedalMap request blocked by live vehicle state\"}");
    return;
  }
  server.send(200, "application/json", pedalMapStatsJson());
}

static String nagCfgToJson() {
  NagConfig c;
  const uint8_t variant = nagHumanVariantSnapshot();
  const ModeHConfigPure humanV4 = modeHRuntimeConfigSnapshot();
  portENTER_CRITICAL(&nagCfgMux);
  c = nagCfg;
  portEXIT_CRITICAL(&nagCfgMux);
  bool torqueRightScrollEnabled, tsl9RightPeriodicEnabled;
  uint16_t torqueRightScrollInterval, tsl9RightPeriodicInterval;
  uint8_t torqueRightScrollPattern;
  portENTER_CRITICAL(&nagRightScrollMux);
  torqueRightScrollEnabled = nagTorqueRightScrollEnabled;
  torqueRightScrollInterval = nagTorqueRightScrollIntervalSeconds;
  torqueRightScrollPattern =
      nagRightScrollPatternSanitize(nagTorqueRightScrollPattern);
  tsl9RightPeriodicEnabled = nagTsl9RightPeriodicEnabled;
  tsl9RightPeriodicInterval = nagTsl9RightPeriodicIntervalSeconds;
  portEXIT_CRITICAL(&nagRightScrollMux);
  String s;
  s.reserve(820);
  JsonWriterArduino jw(s);
  jw.boolean("enabled", c.enabled);
  jw.boolean("ignoreApState", c.ignoreApState);
  jw.u32("method", nagMethodSanitizePure(c.method));
  jw.string("methodName", nagMethodNamePure(c.method));
  jw.u32("tsl9Sequence", tsl9SequenceSanitizePure(c.tsl9Sequence));
  jw.string("tsl9SequenceName", tsl9SequenceNamePure(c.tsl9Sequence));
  jw.u32("tsl9Window", tsl9DowngradeWindowSanitizePure(
      c.tsl9DowngradeWindow));
  jw.string("tsl9WindowName", tsl9DowngradeWindowNamePure(
      c.tsl9DowngradeWindow));
  jw.u32("tsl9InputMode", tsl9InputModeSanitizePure(c.tsl9InputMode));
  jw.boolean("torqueRightScrollEnabled", torqueRightScrollEnabled);
  jw.u32("torqueRightScrollIntervalSeconds", torqueRightScrollInterval);
  jw.u32("torqueRightScrollPattern", torqueRightScrollPattern);
  jw.boolean("tsl9RightPeriodicEnabled", tsl9RightPeriodicEnabled);
  jw.u32("tsl9RightPeriodicIntervalSeconds", tsl9RightPeriodicInterval);
  jw.u32("tsl9LegacyRoute", tsl9LegacyRouteSanitizePure(c.tsl9LegacyRoute));
  jw.boolean("tsl9LegacyRouteSelectable",
      vehicleProfileLegacyTsl9RouteSelectable(
          activeVehicleProfile, activeVehicleTopology));
  jw.string("tsl9EffectiveRoute", activeProfileIsYl()
      ? "PARTY_0x399" : nagTsl9Body39BSelected()
          ? "BODY_0x39B" : "CHASSIS_0x399");
  jw.boolean("pauseAtZeroSpeed", c.pauseAtZeroSpeed);
  jw.u32("modeHStopBehavior", c.modeHStopBehavior);
  jw.string("modeHStopBehaviorName", nagModeHStopBehaviorNamePure(c.modeHStopBehavior));
  jw.u32("mode", c.mode);
  jw.u32("targetId", c.targetId);
  jw.u32("hoRatePct", c.hoRatePct);
  jw.u32("burstMs", c.burstMs);
  jw.u32("pauseMs", c.pauseMs);
  jw.u32("apStateId", c.apStateId);
  jw.u32("steeringId", c.steeringId);
  jw.u32("humanVariant", variant);
  jw.string("humanVariantCode", nagModeHVariantCodePure(variant));
  jw.string("humanVariantLabel", nagModeHVariantLabelPure(variant));
{
    jw.string("humanPreset", "HUMAN_INTERACTION_OPPOSITE_CARRIER");
    jw.fixed("humanPeakMinNm", (int32_t)humanV4.base.peakMinRaw, 2u);
    jw.fixed("humanPeakMaxNm", (int32_t)humanV4.base.peakMaxRaw, 2u);
    jw.u32("hoPolicy", (uint32_t)humanV4.hoPolicy);
    jw.string("hoPolicyName", modeHHandsOnHoPolicyNamePure(humanV4.hoPolicy));
    jw.fixed("ho1ThresholdNm", (int32_t)humanV4.ho1ThresholdRaw, 2u);
    jw.fixed("ho2ThresholdNm", (int32_t)humanV4.ho2ThresholdRaw, 2u);
    jw.boolean("visualRescueEnabled", humanV4.visualRescueEnabled);
    jw.u32("visualRescueDelayMs", (uint32_t)humanV4.visualRescueDelayMs);
  }
  jw.beginArray("torque");
  for (uint8_t i = 0; i < c.torqueCount; i++) {
    if (i) s += ',';
    JsonWriterArduino tw(s);
    tw.u32("b2", c.torqueB2[i]);
    tw.u32("b3", c.torqueB3[i]);
    const uint16_t raw = ((c.torqueB2[i] & 0x0F) << 8) | c.torqueB3[i];
    const int16_t centiNm = (int16_t)raw - 2050;
    tw.fixed("nm", (int32_t)centiNm, 2u);
    tw.finish();
  }
  jw.endArray();
  jw.finish();
  return s;
}

static String nagStatsToJson() {
  NagContext c;
  portENTER_CRITICAL(&nagCtxMux); c = nagCtx; portEXIT_CRITICAL(&nagCtxMux);
  bool apValid, apActive;
  uint8_t apState4;
  uint32_t dasLast;
  portENTER_CRITICAL(&stateMux);
  apValid = dasAutopilotStateValid;
  apActive = gateAPActive;
  apState4 = dasAutopilotState4;
  dasLast = lastDASStatusMillis;
  portEXIT_CRITICAL(&stateMux);

  uint32_t txOk, txFail, skDisabled, skBoot, skWarmup, skSelf, skHo, skInvalid, skInactive, skDecision, skStopped, skSpeedStale, skLaneChange, skTurnSignal, skApSettle, stopCarrierTxOk;
  uint32_t bMutex, bNativeA, bEpoch, bFresh, bInvalid, sendErr, lastTx, maxGap, sessStart, sessTx;
  uint8_t lastSkip, lastBlock;
  uint32_t lastSkipMs, lastBlockMs;
  portENTER_CRITICAL(&nagDiagMux);
  txOk=nagTxOk; txFail=nagTxFail;
  skDisabled=nagSkipDisabled; skBoot=nagSkipBootDelay; skWarmup=nagSkipWarmup; skSelf=nagSkipSelfFrame;
  skHo=nagSkipHandsOn; skInvalid=nagSkipApInvalid; skInactive=nagSkipApInactive; skDecision=nagSkipDecision; skStopped=nagSkipStopped; skSpeedStale=nagSkipSpeedStale; skLaneChange=nagSkipLaneChange; skTurnSignal=nagSkipTurnSignal; skApSettle=nagSkipApSettle; stopCarrierTxOk=nagStopCarrierTxOk;
  bMutex=nagBlockMutex; bNativeA=nagBlockNativeANotReady; bEpoch=nagBlockEpoch; bFresh=nagBlockFreshMask;
  bInvalid=nagBlockInvalidMsg; sendErr=nagSendError;
  lastTx=nagLastTxOkMs; maxGap=nagMaxTxGapMs; sessStart=nagSessionStartMs; sessTx=nagSessionTxOk;
  lastSkip=nagLastSkipReason; lastSkipMs=nagLastSkipMs; lastBlock=nagLastTxBlockReason; lastBlockMs=nagLastTxBlockMs;
  portEXIT_CRITICAL(&nagDiagMux);

  const uint32_t now = (uint32_t)millis();
  bool pauseAtZero = false;
  uint8_t nagModeNow = MODE_A;
  uint8_t nagMethodNow = NAG_METHOD_DEFAULT_PURE;
  uint8_t tsl9SequenceNow = TSL9_SEQUENCE_DEFAULT_PURE;
  uint8_t tsl9WindowNow = TSL9_DOWNGRADE_WINDOW_DEFAULT_PURE;
  uint8_t modeHStopBehavior = nagModeHDefaultStopBehaviorPure();
  portENTER_CRITICAL(&nagCfgMux);
  pauseAtZero = nagCfg.pauseAtZeroSpeed;
  nagModeNow = nagCfg.mode;
  nagMethodNow = nagMethodSanitizePure(nagCfg.method);
  tsl9SequenceNow = tsl9SequenceSanitizePure(nagCfg.tsl9Sequence);
  tsl9WindowNow = tsl9DowngradeWindowSanitizePure(
      nagCfg.tsl9DowngradeWindow);
  modeHStopBehavior = nagModeHStopBehaviorValidPure(nagCfg.modeHStopBehavior)
      ? nagCfg.modeHStopBehavior : nagModeHDefaultStopBehaviorPure();
  portEXIT_CRITICAL(&nagCfgMux);
  const uint32_t speedAgeMs = c.lastVehicleSpeedMs == 0 ? 999999UL : (uint32_t)(now - c.lastVehicleSpeedMs);
  const bool speedFresh = c.vehicleSpeedValid && c.lastVehicleSpeedMs != 0 && speedAgeMs <= NAG_SPEED_FRESH_MS;
  const uint16_t speedKphX100 = c.vehicleSpeedValid ? nagPartySpeedKphX100Pure(c.vehicleSpeedRaw) : 0u;
  const bool humanMode = nagModeNow == MODE_H;
  const uint8_t humanVariant = nagHumanVariantSnapshot();
  const ModeHStatePure humanV4 = humanMode ? modeHRuntimeSnapshot() : ModeHStatePure{};
  const ModeHConfigPure humanV4Config = modeHRuntimeConfigSnapshot();
  const bool humanPaused = humanMode && humanV4.base.phase == MH_PAUSED_STOPPED;
  const bool stoppedGate = nagPauseAtZeroBlocksPure(pauseAtZero, c.vehicleSpeedValid, speedFresh, c.vehicleSpeedRaw) || humanPaused;
  uint32_t tsl9Rx, tsl9Modified, tsl9HandsOnModified;
  uint32_t tsl9TxOk, tsl9TxFail;
  portENTER_CRITICAL(&nagTsl9Mux);
  tsl9Rx = nagTsl9Rx;
  tsl9Modified = nagTsl9Modified;
  tsl9HandsOnModified = nagTsl9HandsOnModified;
  tsl9TxOk = nagTsl9TxOk;
  tsl9TxFail = nagTsl9TxFail;
  portEXIT_CRITICAL(&nagTsl9Mux);
  Tsl9InputSnapshotPure tsl9Input = {};
  bool tsl9InputTemplateValid = false;
  uint32_t tsl9InputTemplateMs = 0;
  uint32_t tsl9InputMux1Count, tsl9InputOk, tsl9InputFail, tsl9InputCleanup;
  portENTER_CRITICAL(&tsl9InputMux);
  tsl9Input = tsl9InputScheduler.snapshot(now);
  if (activeProfileTsl9InputOnBodyCanA()) {
    tsl9InputTemplateValid = tsl9InputCanATemplateValid;
    tsl9InputTemplateMs = tsl9InputCanATemplateMs;
  } else {
    tsl9InputTemplateValid = tsl9InputCanBTemplateValid;
    tsl9InputTemplateMs = tsl9InputCanBTemplateMs;
  }
  tsl9InputMux1Count = tsl9InputMux1Rx;
  tsl9InputOk = tsl9InputTxOk;
  tsl9InputFail = tsl9InputTxFail;
  tsl9InputCleanup = tsl9InputCleanupTx;
  portEXIT_CRITICAL(&tsl9InputMux);
  const uint16_t humanOutputRaw = humanV4.base.outputRaw != 0u ? humanV4.base.outputRaw : MODE_H_BASE_TORQUE_CENTER_RAW;
  const int16_t humanOutputCenti = (int16_t)humanOutputRaw - 2050;

  String s;
  s.reserve(1750);
  JsonWriterArduino jw(s);
  jw.u32("method", nagMethodNow);
  jw.string("methodName", nagMethodNamePure(nagMethodNow));
  jw.u32("tsl9Sequence", tsl9SequenceNow);
  jw.string("tsl9SequenceName", tsl9SequenceNamePure(tsl9SequenceNow));
  jw.u32("tsl9Window", tsl9WindowNow);
  jw.string("tsl9WindowName", tsl9DowngradeWindowNamePure(tsl9WindowNow));
  jw.u32("tsl9Rx", tsl9Rx);
  jw.u32("tsl9Modified", tsl9Modified);
  jw.u32("tsl9HandsOnModified", tsl9HandsOnModified);
  jw.u32("tsl9TxOk", tsl9TxOk);
  jw.u32("tsl9TxFail", tsl9TxFail);
  jw.boolean("tsl9InputActive", tsl9Input.active);
  jw.boolean("tsl9InputRetryPending", tsl9Input.retryPending);
  jw.boolean("tsl9InputCleanupPending", tsl9Input.cleanupPending);
  jw.u32("tsl9InputMode", tsl9Input.mode);
  jw.u32("tsl9InputStep", tsl9Input.step);
  jw.u32("tsl9InputIntervalMs", tsl9Input.currentIntervalMs);
  jw.u32("tsl9InputNextMs", tsl9Input.nextActionInMs);
  jw.u32("tsl9InputTriggers", tsl9Input.triggerCount);
  jw.u32("tsl9InputSuccess", tsl9Input.successCount);
  jw.u32("tsl9InputCanceled", tsl9Input.failureCancelCount);
  jw.u32("tsl9InputManualDeferrals", tsl9Input.manualDeferralCount);
  jw.u32("tsl9InputLastFailure", tsl9Input.lastFailure);
  jw.boolean("tsl9InputTemplateValid", tsl9InputTemplateValid);
  jw.u32("tsl9InputTemplateAgeMs", tsl9InputTemplateValid
      ? (uint32_t)(now - tsl9InputTemplateMs) : 999999UL);
  jw.u32("tsl9InputMux1Rx", tsl9InputMux1Count);
  jw.u32("tsl9InputTxOk", tsl9InputOk);
  jw.u32("tsl9InputTxFail", tsl9InputFail);
  jw.u32("tsl9InputCleanupTx", tsl9InputCleanup);
  jw.u32("rx", nagRxFrames);
  jw.u32("echo", nagEchoCount);
  jw.u32("txOk", txOk);
  jw.u32("txFail", txFail);
  jw.u32("nativeATxOkTotal", nativeATxOk);
  jw.u32("nativeATxFailTotal", nativeATxFail);
  jw.u32("latUs", nagEchoLatUs);
  jw.u32("ho", nagRealHo);
  jw.fixed("torque", (int32_t)nagRealTorqueCenti, 2u);
  jw.u32("injHo", nagLastInjectedHo);
  jw.fixed("injNm", (int32_t)nagLastInjectedCenti, 2u);
  jw.u32("uptimeS", (uint32_t)((millis() - bootTime) / 1000));
  jw.u32("apState", c.apState);
  jw.u32("dasState", (uint32_t)(apState4));
  jw.boolean("dasStateValid", apValid);
  jw.u32("handsOnState", c.handsOnState);
  jw.fixed("steeringDeg", (int32_t)c.steeringAngleDeciDeg, 1u);
  jw.fixed("vehicleSpeedKph", (int32_t)speedKphX100, 2u);
  jw.u32("vehicleSpeedRaw", (uint32_t)(c.vehicleSpeedRaw));
  jw.boolean("vehicleSpeedValid", c.vehicleSpeedValid);
  jw.boolean("vehicleSpeedFresh", speedFresh);
  jw.u32("vehicleSpeedAgeMs", speedAgeMs);
  jw.boolean("pauseAtZeroSpeed", pauseAtZero);
  jw.boolean("stoppedGate", stoppedGate);
  jw.boolean("humanMode", humanMode);
  jw.u32("humanVariant", (uint32_t)(humanVariant));
  jw.string("humanVariantCode", nagModeHVariantCodePure(humanVariant));
  jw.string("humanVariantLabel", nagModeHVariantLabelPure(humanVariant));
{
    jw.string("humanPreset", "HUMAN_INTERACTION_OPPOSITE_CARRIER");
    jw.fixed("humanPeakMinNm", (int32_t)humanV4Config.base.peakMinRaw, 2u);
    jw.fixed("humanPeakMaxNm", (int32_t)humanV4Config.base.peakMaxRaw, 2u);
    jw.boolean("visualRescueEnabled", humanV4Config.visualRescueEnabled);
    jw.u32("visualRescueDelayMs", (uint32_t)humanV4Config.visualRescueDelayMs);
    jw.boolean("visualRescuePending", humanV4.visualRescuePending);
    jw.u32("visualRescueCount", humanV4.visualRescueCount);
    jw.string("humanPhase", modeHBasePhaseNamePure(humanV4.base.phase));
    jw.string("humanMotion", modeHBaseMotionNamePure(humanV4.base.motion));
    jw.string("humanEventType", modeHBaseEventTypeNamePure(humanV4.base.event.type));
    jw.u32("humanEventCount", (uint32_t)(humanV4.base.eventCount));
    jw.i32("humanDirection", (int32_t)(humanV4.base.event.direction));
    jw.boolean("humanCarrier", humanV4.base.carrier);
    jw.fixed("humanCarrierSampleNm", (int32_t)humanV4.lastCarrierMagnitudeRaw, 2u);
    jw.boolean("humanCarrierApplied", humanV4.lastCarrierApplied);
    jw.u32("humanSessionAgeMs", (uint32_t)((humanV4.base.sessionStartMs ? now-humanV4.base.sessionStartMs : 0UL)));
  }
  jw.fixed("humanOutputNm", (int32_t)humanOutputCenti, 2u);
  jw.boolean("humanPaused", humanPaused);
  jw.u32("modeHStopBehavior", modeHStopBehavior);
  jw.string("modeHStopBehaviorName", nagModeHStopBehaviorNamePure(modeHStopBehavior));
  jw.boolean("stopCarrierActive", humanPaused && modeHStopBehavior == H_STOP_STOCK_CARRIER);
  jw.u32("stopCarrierTxOk", stopCarrierTxOk);
  jw.u32("apStaleMs", (uint32_t)((c.lastApStateMs == 0) ? 999999UL : (now - c.lastApStateMs)));
  jw.u32("dasAgeMs", (uint32_t)((dasLast == 0) ? 999999UL : (uint32_t)(now-dasLast)));
  jw.u32("stStaleMs", (uint32_t)((c.lastSteeringMs == 0) ? 999999UL : (now - c.lastSteeringMs)));
  jw.i32("canAState", (int32_t)(nativeAState));
  jw.boolean("apActive", apValid && apActive);
  jw.u32("lastTxAgeMs", (uint32_t)(lastTx ? (uint32_t)(now-lastTx) : 999999UL));
  jw.u32("maxTxGapMs", maxGap);
  jw.u32("sessionAgeMs", (uint32_t)(sessStart ? (uint32_t)(now-sessStart) : 0UL));
  jw.u32("sessionTxOk", sessTx);
  jw.u32("skipDisabled", skDisabled);
  jw.u32("skipBootDelay", skBoot);
  jw.u32("skipWarmup", skWarmup);
  jw.u32("skipSelfFrame", skSelf);
  jw.u32("skipHandsOn", skHo);
  jw.u32("skipApInvalid", skInvalid);
  jw.u32("skipApInactive", skInactive);
  jw.u32("skipDecision", skDecision);
  jw.u32("skipStopped", skStopped);
  jw.u32("skipSpeedStale", skSpeedStale);
  jw.u32("skipLaneChange", skLaneChange);
  jw.u32("skipTurnSignal", skTurnSignal);
  jw.u32("skipApSettle", skApSettle);
  jw.u32("blockMutex", bMutex);
  jw.u32("blockNativeANotReady", bNativeA);
  jw.u32("blockEpoch", bEpoch);
  jw.u32("blockFreshMask", bFresh);
  jw.u32("blockInvalidMsg", bInvalid);
  jw.u32("sendError", sendErr);
  jw.string("lastSkip", nagSkipReasonName(lastSkip));
  jw.u32("lastSkipAgeMs", (uint32_t)(lastSkipMs ? (uint32_t)(now-lastSkipMs) : 999999UL));
  jw.string("lastTxBlock", nagTxBlockReasonName(lastBlock));
  jw.u32("lastTxBlockAgeMs", (uint32_t)(lastBlockMs ? (uint32_t)(now-lastBlockMs) : 999999UL));
  jw.finish();
  return s;
}

static String summonStatsToJson() {
  const uint32_t now = (uint32_t)millis();
  bool tlssc, tlsscHighwayGate, tlsscNoaBlock, tlsscOwned, tlsscClear, ap, parked, summon, aca, spr;
  bool acaStateValid, sprStateValid, manualLatchActive;
  uint32_t tlsscClearOk, tlsscClearFail;
  uint8_t gearSource, sprRaw, confirmedGearState, confirmedGearSource;
  uint32_t acaObservedMs, sprObservedMs, gearObservedMs;
  uint32_t confirmedGearObservedMs, confirmedGearTransitions;
  uint32_t tok, tfail, r280, r390, r921, r1016;

  portENTER_CRITICAL(&stateMux);
  tlssc = tlsscEnabled;
  tlsscHighwayGate = tlsscHighwayGateEnabled;
  tlsscNoaBlock = tlsscBlockInNoa;
  tlsscOwned = tlsscInjectedActive;
  tlsscClear = tlsscClearPending;
  tlsscClearOk = tlsscClearTxOk;
  tlsscClearFail = tlsscClearTxFail;
  ap = gateAPActive;
  parked = gateParked;
  summon = gateSummoning;
  aca = lastAca;
  spr = sprSeen;
  acaStateValid = acaValid;
  sprStateValid = sprValid;
  acaObservedMs = lastAcaMillis;
  sprObservedMs = lastSprMillis;
  sprRaw = lastSprRaw;
  gearSource = summonGearSource;
  gearObservedMs = summonGearObservedMs;
  confirmedGearState = summonConfirmedGearLatch.state;
  confirmedGearSource = summonConfirmedGearLatch.source;
  confirmedGearObservedMs = summonConfirmedGearLatch.observedMs;
  confirmedGearTransitions = summonConfirmedGearTransitions;
  manualLatchActive = r79ManualSuppression.active;
  tok = sumTxOk;
  tfail = sumTxFail;
  r280 = sumRx280;
  r390 = sumRx390;
  r921 = sumRx921;
  r1016 = sumRx1016;
  portEXIT_CRITICAL(&stateMux);

  const SummonRoutePure route = activeSummonRoute();
  const uint32_t gearAge = gearObservedMs ? (uint32_t)(now - gearObservedMs) : 999999UL;
  const uint32_t confirmedGearAge = confirmedGearObservedMs
      ? (uint32_t)(now - confirmedGearObservedMs) : 999999UL;
  const uint32_t acaAge = acaObservedMs ? (uint32_t)(now - acaObservedMs) : 999999UL;
  const uint32_t sprAge = sprObservedMs ? (uint32_t)(now - sprObservedMs) : 999999UL;
  const bool acaFresh = acaStateValid && summonAgeFreshPure(now, acaObservedMs, SUMMON_ACA_FRESH_MS);
  const bool sprFresh = sprStateValid && summonAgeFreshPure(now, sprObservedMs, SUMMON_SPR_FRESH_MS);
  const bool remoteStartupEvidence = (acaFresh && aca) || (sprFresh && sprRaw != 0);
  const uint8_t priorityState = summonPriorityStateSnapshot(now);
  bool r79RetryPendingLocal;
  uint8_t r79RetryIndexLocal;
  uint32_t r79RetryScheduledLocal, r79RetryOkLocal, r79RetryFailLocal, r79RetryExhaustedLocal;
  uint32_t r79LastRetryMsLocal, r79FlushCountLocal, r79FlushOkLocal, r79FlushFailLocal;
  portENTER_CRITICAL(&r79LabMux);
  r79RetryPendingLocal = r79RetryPending;
  r79RetryIndexLocal = r79RetryIndex;
  r79RetryScheduledLocal = r79RetryScheduled;
  r79RetryOkLocal = r79RetryTxOk;
  r79RetryFailLocal = r79RetryTxFail;
  r79RetryExhaustedLocal = r79RetryExhausted;
  r79LastRetryMsLocal = r79LastRetryMs;
  r79FlushCountLocal = r79EmergencyQueueFlushCount;
  r79FlushOkLocal = r79FlushTriggeredRetryOk;
  r79FlushFailLocal = r79FlushTriggeredRetryFail;
  portEXIT_CRITICAL(&r79LabMux);
  const char *gearBusName = route.gearBusMask == SUMMON_BUS_A
      ? activeProfileCanAName()
      : (route.gearBusMask == SUMMON_BUS_B ? activeProfileCanBName() : "NONE");
  const char *dasBusName = route.dasBusMask == SUMMON_BUS_A
      ? activeProfileCanAName()
      : (route.dasBusMask == SUMMON_BUS_B ? activeProfileCanBName() : "NONE");
  const char *sprBusName = route.sprBusMask == SUMMON_BUS_A
      ? activeProfileCanAName()
      : (route.sprBusMask == SUMMON_BUS_B ? activeProfileCanBName() : "NONE");
  const char *transportBusName = route.transportBusMask == SUMMON_BUS_A
      ? activeProfileCanAName()
      : (route.transportBusMask == SUMMON_BUS_B ? activeProfileCanBName() : "NONE");

  bool roadValid, gpsRoadMatch, navRouteActive, controlledAccess, leftOffRamp, rightOffRamp, highwayConfirmed;
  uint8_t roadClass, highwayPositiveCount, highwayNegativeCount;
  uint32_t roadLast, highwayBlockedCount, highwayTransitions;
  portENTER_CRITICAL(&roadContextMux);
  roadValid = roadContextValid;
  roadClass = roadContextRoadClass;
  gpsRoadMatch = roadContextGpsRoadMatch;
  navRouteActive = roadContextNavRouteActive;
  controlledAccess = roadContextControlledAccess;
  leftOffRamp = roadContextLeftOffRamp;
  rightOffRamp = roadContextRightOffRamp;
  roadLast = roadContextLastRxMs;
  highwayConfirmed = tlsscHighwayHysteresis.confirmed;
  highwayPositiveCount = tlsscHighwayHysteresis.positiveCount;
  highwayNegativeCount = tlsscHighwayHysteresis.negativeCount;
  highwayBlockedCount = tlsscHighwayGateBlockedCount;
  highwayTransitions = tlsscHighwayTransitions;
  portEXIT_CRITICAL(&roadContextMux);
  const uint32_t roadAge = roadLast == 0 ? 999999UL : (uint32_t)(now - roadLast);
  const bool roadFresh = roadValid && roadLast != 0 && roadAge <= ROAD_CONTEXT_FRESH_MS;
  const bool highwayBlocked = tlsscHighwayGateBlocked(now);

  twai_status_info_t st = {};
  const bool twaiStatusOk = (p4CanReadBStatusForWeb(&st) == ESP_OK);

  String out;
  out.reserve(2600);
  JsonWriterArduino jw(out);
  jw.raw("monitoring", "true");
  jw.boolean("tlssc", tlssc);
  jw.boolean("tlsscHighwayGateEnabled", tlsscHighwayGate);
  jw.boolean("tlsscBlockInNoa", tlsscNoaBlock);
  jw.boolean("tlsscInjectedActive", tlsscOwned);
  jw.boolean("tlsscClearPending", tlsscClear);
  jw.u32("tlsscClearTxOk", (uint32_t)(tlsscClearOk));
  jw.u32("tlsscClearTxFail", (uint32_t)(tlsscClearFail));
  jw.boolean("roadContextValid", roadValid);
  jw.boolean("roadContextFresh", roadFresh);
  jw.u32("roadContextAgeMs", (uint32_t)(roadAge));
  jw.i32("roadClass", (int32_t)(roadClass));
  jw.boolean("gpsRoadMatch", gpsRoadMatch);
  jw.boolean("navRouteActive", navRouteActive);
  jw.boolean("controlledAccess", controlledAccess);
  jw.boolean("leftOffRamp", leftOffRamp);
  jw.boolean("rightOffRamp", rightOffRamp);
  jw.boolean("tlsscHighwayConfirmed", highwayConfirmed);
  jw.boolean("tlsscHighwayBlocked", highwayBlocked);
  jw.i32("tlsscHighwayPositiveCount", (int32_t)(highwayPositiveCount));
  jw.i32("tlsscHighwayNegativeCount", (int32_t)(highwayNegativeCount));
  jw.u32("tlsscHighwayBlockedCount", (uint32_t)(highwayBlockedCount));
  jw.u32("tlsscHighwayTransitions", (uint32_t)(highwayTransitions));
  jw.boolean("summonRouteValid", route.valid);
  jw.string("gearBusName", gearBusName);
  jw.string("dasBusName", dasBusName);
  jw.string("sprBusName", sprBusName);
  jw.string("transportBusName", transportBusName);
  jw.boolean("allow186Fallback", route.allow186Fallback);
  jw.u32("gearSource", (uint32_t)(gearSource));
  jw.string("gearSourceName", summonGearSourceNamePure(gearSource));
  jw.u32("gearAgeMs", (uint32_t)(gearAge));
  jw.u32("confirmedGearState", (uint32_t)(confirmedGearState));
  jw.string("confirmedGearStateName", summonConfirmedGearNamePure(confirmedGearState));
  jw.string("confirmedGearSourceName", summonGearSourceNamePure(confirmedGearSource));
  jw.u32("confirmedGearAgeMs", (uint32_t)(confirmedGearAge));
  jw.u32("confirmedGearTransitions", (uint32_t)(confirmedGearTransitions));
  jw.boolean("acaValid", acaStateValid);
  jw.boolean("acaFresh", acaFresh);
  jw.u32("acaAgeMs", (uint32_t)(acaAge));
  jw.boolean("sprValid", sprStateValid);
  jw.u32("sprRaw", (uint32_t)(sprRaw));
  jw.boolean("sprFresh", sprFresh);
  jw.u32("sprAgeMs", (uint32_t)(sprAge));
  jw.boolean("ap", ap);
  jw.boolean("parked", parked);
  jw.boolean("summon", summon);
  jw.boolean("aca", aca);
  jw.boolean("spr", spr);
  jw.boolean("remoteStartupEvidence", remoteStartupEvidence);
  jw.boolean("manualLatchActive", manualLatchActive);
  jw.u32("priorityState", (uint32_t)(priorityState));
  jw.string("priorityStateName", summonPriorityStateName(priorityState));
  jw.boolean("loadSheddingActive", priorityState == SUMMON_PRIORITY_READY || priorityState == SUMMON_PRIORITY_ACTIVE);
  jw.u32("txQueueNow", (uint32_t)(twaiTxQueueNow));
  jw.u32("txQueueMax", (uint32_t)(twaiTxQueueMax));
  jw.u32("nonSummonShed", (uint32_t)(twaiNonSummonShed));
  jw.u32("parkSoftShed", (uint32_t)(twaiParkSoftShed));
  jw.u32("readyShed", (uint32_t)(twaiReadyShed));
  jw.u32("activeShed", (uint32_t)(twaiActiveShed));
  jw.boolean("r79RetryPending", r79RetryPendingLocal);
  jw.u32("r79RetryIndex", (uint32_t)(r79RetryPendingLocal ? r79RetryIndexLocal + 1U : 0U));
  jw.u32("r79RetryScheduled", (uint32_t)(r79RetryScheduledLocal));
  jw.u32("r79RetryTxOk", (uint32_t)(r79RetryOkLocal));
  jw.u32("r79RetryTxFail", (uint32_t)(r79RetryFailLocal));
  jw.u32("r79RetryExhausted", (uint32_t)(r79RetryExhaustedLocal));
  jw.u32("r79LastRetryAgeMs", (uint32_t)(r79LastRetryMsLocal ? now-r79LastRetryMsLocal : 999999UL));
  jw.u32("r79EmergencyQueueFlushCount", (uint32_t)(r79FlushCountLocal));
  jw.u32("r79FlushTriggeredRetryOk", (uint32_t)(r79FlushOkLocal));
  jw.u32("r79FlushTriggeredRetryFail", (uint32_t)(r79FlushFailLocal));
  jw.u32("txOk", tok);
  jw.u32("txFail", tfail);
  jw.u32("rx280", r280);
  jw.u32("rx390", r390);
  jw.u32("rx921", r921);
  jw.u32("rx1016", r1016);
  jw.i32("canState", twaiStatusOk ? (int32_t)st.state : -1);
  jw.string("canStateName", twaiStatusOk ? twaiStateName(st.state) : "UNAVAILABLE");
  jw.u32("uptimeS", (uint32_t)((millis() - bootTime) / 1000));
  jw.finish();
  return out;
}

static const char *autoBlinkerNoaSessionStateName(
    AutoBlinkerNoaPhasePure phase) {
  switch (phase) {
    case AUTO_BLINKER_NOA_STABILIZING_PURE: return "STABILIZATION";
    case AUTO_BLINKER_NOA_READY_PURE: return "READY";
    case AUTO_BLINKER_NOA_EXIT_WAIT_PURE: return "EXIT_WAIT";
    default: return "INACTIVE";
  }
}

static const char *blinkerTxModeName(uint8_t mode) {
  return mode == BLINKER_TX_MODE_LEGACY_PURE
      ? "350ms BURST" : "SINGLE TX";
}

static const char *blinkerTxSourceName(uint8_t source) {
  if (source == BLINKER_TX_SOURCE_AUTO_PURE) return "AUTO_BLINKER";
  if (source == BLINKER_TX_SOURCE_S3XY_PURE) return "S3XY_BUTTON";
  return "NONE";
}

static const char *blinkerTxResultName(uint8_t result) {
  switch (result) {
    case 1: return "PENDING";
    case 2: return "TX_OK";
    case 3: return "TX_FAIL";
    case 4: return "BLOCKED";
    default: return "NONE";
  }
}

static String blinkAStatsToJson() {
  bool en, ap, noaRaw, noaEffective, dasStateValid, alcValid;
  uint8_t dasState4, alcState, noaStabilizationSeconds, cancelPauseSeconds;
  uint8_t curTurn, pending, behavior;
  uint32_t delayMs, remain, retryIn, requestAge, retryCount, txOk, txFail, r249, visualLast;
  uint32_t noaStabilizationRemainingMs, noaExitRemainingMs;
  uint32_t cancelPauseRemainingMs;
  bool armed, seen, selfTest, noaStabilized, cancelPaused;
  AutoBlinkerNoaPhasePure noaSessionState;
  uint8_t txMode, txActiveSource, txLastDirection, txLastSource, txLastResult;
  uint32_t txRequests, txBlocked;
  uint8_t rCnt, rTurn, rCk, rDlc;
  uint8_t raw249[8] = {0};
  portENTER_CRITICAL(&blinkAMux);
  en = blinkAEnabled;
  curTurn = activeTurn;
  pending = autoPendingDir;
  delayMs = blinkADelayMs;
  armed = autoArmed;
  uint32_t now = millis();
  noaStabilizationSeconds = blinkANoaStabilizationSeconds;
  cancelPauseSeconds = blinkACancelPauseSeconds;
  noaSessionState = autoBlinkerNoaPhasePure(
      autoBlinkerNoaSessionState, now);
  noaStabilized = noaSessionState == AUTO_BLINKER_NOA_READY_PURE;
  noaStabilizationRemainingMs =
      autoBlinkerNoaRemainingMsPure(autoBlinkerNoaSessionState, now);
  noaExitRemainingMs =
      autoBlinkerNoaExitRemainingMsPure(autoBlinkerNoaSessionState, now);
  cancelPaused = autoBlinkerPauseActivePure(
      autoBlinkerCancelPauseState, now);
  cancelPauseRemainingMs = autoBlinkerPauseRemainingMsPure(
      autoBlinkerCancelPauseState, now);
  remain = (autoArmed && (int32_t)(autoFireAt - now) > 0) ? (autoFireAt - now) : 0;
  retryIn = (autoArmed && (int32_t)(autoRetryAt - now) > 0) ? (autoRetryAt - now) : 0;
  requestAge = autoRequestLastSeenMs ? (uint32_t)(now - autoRequestLastSeenMs) : 999999UL;
  retryCount = autoRetryCount;
  txOk = blkATxOk;
  txFail = blkATxFail;
  txMode = blinkerTxMode;
  txActiveSource = oneShotSource != BLINKER_TX_SOURCE_NONE_PURE
      ? oneShotSource : blinkerTxRequestState.pendingSource;
  txLastDirection = blinkerTxLastDir;
  txLastSource = blinkerTxLastSource;
  txLastResult = blinkerTxLastResult;
  txRequests = blinkerTxRequestCount;
  txBlocked = blinkerTxBlockedCount;
  r249 = rx249;
  rCnt = realCounter;
  rTurn = realTurn;
  rCk = realCksum;
  seen = seen249;
  selfTest = cksumSelfTest;
  rDlc = realDlc;
  behavior = visualBehaviorType;
  visualLast = visualDebugLastMs;
  memcpy(raw249, realRaw249, sizeof(raw249));
  portEXIT_CRITICAL(&blinkAMux);
  uint32_t noaLastMs;
  portENTER_CRITICAL(&stateMux);
  ap = gateAPActive;
  noaRaw = gateNOAActive;
  dasStateValid = dasAutopilotStateValid;
  dasState4 = dasAutopilotState4;
  alcState = dasAutoLaneChangeState;
  alcValid = dasAutoLaneChangeStateValid;
  noaLastMs = lastDASStatusMillis;
  portEXIT_CRITICAL(&stateMux);

  const uint32_t noaNow = (uint32_t)millis();
  const uint32_t noaAgeMs = (noaLastMs == 0) ? UINT32_MAX : (uint32_t)(noaNow - noaLastMs);
  const uint32_t visualAgeMs = (visualLast == 0) ? UINT32_MAX : (uint32_t)(noaNow - visualLast);
  const bool visualFresh = (visualLast != 0 && visualAgeMs <= BLINKA_REQUEST_FRESH_MS);
  uint8_t rawReqDir = 0;
  if (behavior == 2) rawReqDir = 1;
  else if (behavior == 3) rawReqDir = 2;
  const bool alcDirectionAllowed = rawReqDir != 0 &&
      autoBlinkerALCAllowsDirection(rawReqDir, noaNow);
  const bool pendingAlcAllowed = pending != 0 &&
      autoBlinkerALCAllowsDirection(pending, noaNow);
  const bool waitingEligibility = armed && remain == 0 && !pendingAlcAllowed;
  noaEffective = dasStateValid && noaRaw;

  String s;
  s.reserve(2300);
  JsonWriterArduino jw(s);
  jw.boolean("enabled", en);
  jw.boolean("apActive", ap);
  jw.boolean("noaActive", noaEffective);
  jw.boolean("noaRawActive", noaRaw);
  jw.u32("noaStabilizationSeconds", noaStabilizationSeconds);
  jw.boolean("noaStabilized", noaStabilized);
  jw.u32("noaStabilizationRemainingMs", noaStabilizationRemainingMs);
  jw.u32("noaSessionState", (uint32_t)noaSessionState);
  jw.string("noaSessionStateName",
            autoBlinkerNoaSessionStateName(noaSessionState));
  jw.u32("noaExitRemainingMs", noaExitRemainingMs);
  jw.u32("cancelPauseSeconds", cancelPauseSeconds);
  jw.boolean("cancelPaused", cancelPaused);
  jw.u32("cancelPauseRemainingMs", cancelPauseRemainingMs);
  jw.boolean("dasStateValid", dasStateValid);
  // Backward-compatible key for cached dashboards: mirrors validity, not age.
  jw.boolean("noaFresh", dasStateValid);
  jw.u32("noaAgeMs", (noaAgeMs == UINT32_MAX) ? 999999UL : noaAgeMs);
  jw.u32("noaFreshLimitMs", 0);
  jw.u32("dasState", dasState4);
  jw.u32("alcState", alcState);
  jw.boolean("alcValid", alcValid);
  jw.u32("requestFreshMs", BLINKA_REQUEST_FRESH_MS);
  jw.boolean("visualFresh", visualFresh);
  jw.u32("visualAgeMs", (visualAgeMs == UINT32_MAX) ? 999999UL : visualAgeMs);
  jw.boolean("alcDirectionAllowed", alcDirectionAllowed);
  jw.u32("behaviorType", behavior);
  jw.u32("activeTurn", curTurn);
  jw.u32("delayMs", delayMs);
  jw.boolean("autoArmed", armed);
  jw.u32("autoPending", pending);
  jw.u32("autoRemainMs", remain);
  jw.u32("autoRetryInMs", retryIn);
  jw.u32("autoRetryCount", retryCount);
  jw.u32("autoRequestAgeMs", requestAge);
  jw.boolean("autoWaitingEligibility", waitingEligibility);
  jw.boolean("pendingAlcAllowed", pendingAlcAllowed);
  jw.u32("txMode", txMode);
  jw.string("txModeName", blinkerTxModeName(txMode));
  jw.string("txActiveSource", blinkerTxSourceName(txActiveSource));
  jw.u32("txLastDirection", txLastDirection);
  jw.string("txLastSource", blinkerTxSourceName(txLastSource));
  jw.string("txLastResult", blinkerTxResultName(txLastResult));
  jw.u32("txRequests", txRequests);
  jw.u32("txOk", txOk);
  jw.u32("txFail", txFail);
  jw.u32("txBlocked", txBlocked);
  jw.u32("rx249", r249);
  jw.boolean("seen249", seen);
  jw.u32("realCounter", rCnt);
  jw.u32("realTurn", rTurn);
  jw.u32("realCksum", rCk);
  jw.u32("realDlc", rDlc);
  jw.u32("visualDebugRx", visualDebugRxCount);
  const String rawHex = canFrameHexArduino(raw249, rDlc);
  jw.string("realRaw", rawHex);
  jw.boolean("cksumSelfTest", selfTest);
  jw.i32("canBState", (int32_t)twaiReady);
  jw.u32("uptimeS", (millis() - bootTime) / 1000);
  jw.finish();
  return s;
}

static String dasTelemetryStatsToJson() {
  uint32_t now = millis();
  String s;
  s.reserve(256);
  JsonWriterArduino jw(s);
  jw.u32("behaviorType", visualBehaviorType);
  jw.u32("ulcBlindSpotConfig", uiUlcBlindSpotConfig);
  jw.u32("visualDebugRx", visualDebugRxCount);
  jw.u32("visualDebugStaleMs", visualDebugLastMs == 0 ? 999999UL : (now - visualDebugLastMs));
  jw.finish();
  return s;
}


static String lab3f8RawHex(const uint8_t *data, uint8_t dlc) {
  return canFrameHexArduino(data, dlc);
}

static String ulcStatsToJson() {
  const uint32_t now = (uint32_t)millis();
  uint8_t alcMode, blindMode, ulcOffHighwayMode;
  uint32_t ulcOffTxOk, ulcOffTxFail, ulcOffBlocked, ulcOffLastTxMs;
  bool ulcOffLastTxValid;
  uint8_t ulcOffLastTxRaw;
  bool noConfirmEnabled, stockStalkConfirm, stockStalkConfirmValid, noConfirmLastTxValid, noConfirmLastTxBit1;
  uint8_t noConfirmTimingMode;
  uint32_t txOk, txFail, blocked, driverAssistLast;
  uint32_t noConfirmTxOk, noConfirmTxFail, noConfirmTxBOk, noConfirmTxBFail;
  uint32_t noConfirmBlocked, noConfirmBlockedB, noConfirmLastTxMs;
  bool driverAssistBValid;
  uint32_t driverAssistRxB, driverAssistBMs, driverAssistBPeriod;
  uint8_t driverAssistBDlc, driverAssistBData[8];
  bool autoLcEnabled, autoLcAValid, autoLcBValid, autoLcLastValid;
  uint8_t autoLcTargetBus, autoLcARaw, autoLcBRaw, autoLcLastBus, autoLcLastRaw;
  uint32_t autoLcAMs, autoLcBMs, autoLcRxA, autoLcRxB, autoLcTxAOk, autoLcTxAFail, autoLcTxBOk, autoLcTxBFail, autoLcBlockedA, autoLcBlockedB, autoLcLastMs;
  portENTER_CRITICAL(&lab3f8Mux);
  alcMode = lab3f8AlcMode;
  blindMode = lab3f8UlcBlindMode;
  ulcOffHighwayMode = lab3f8UlcOffHighwayMode;
  txOk = lab3f8TxOk;
  txFail = lab3f8TxFail;
  blocked = lab3f8GateBlocked;
  ulcOffTxOk = ulcOffHighwayTxOk;
  ulcOffTxFail = ulcOffHighwayTxFail;
  ulcOffBlocked = ulcOffHighwayGateBlocked;
  ulcOffLastTxValid = ulcOffHighwayLastTxValid;
  ulcOffLastTxRaw = ulcOffHighwayLastTxRaw;
  ulcOffLastTxMs = ulcOffHighwayLastTxMs;
  noConfirmEnabled = ulcNoConfirmEnabled;
  stockStalkConfirm = uiUlcStalkConfirm;
  stockStalkConfirmValid = false;
  noConfirmTimingMode = ulcNoConfirmTimingMode;
  noConfirmTxOk = ulcNoConfirmTxOk;
  noConfirmTxFail = ulcNoConfirmTxFail;
  noConfirmTxBOk = ulcNoConfirmTxBOk;
  noConfirmTxBFail = ulcNoConfirmTxBFail;
  noConfirmBlocked = ulcNoConfirmGateBlocked;
  noConfirmBlockedB = ulcNoConfirmGateBlockedB;
  noConfirmLastTxValid = ulcNoConfirmLastTxValid;
  noConfirmLastTxBit1 = ulcNoConfirmLastTxBit1;
  noConfirmLastTxMs = ulcNoConfirmLastTxMs;
  driverAssistLast = uiDriverAssistLastRxMs;
  driverAssistBValid = lab3f8CanBValid;
  driverAssistRxB = lab3f8CanBRx;
  driverAssistBMs = lab3f8CanBLastMs;
  driverAssistBPeriod = lab3f8CanBPeriodMs;
  driverAssistBDlc = lab3f8CanBDlc;
  memcpy(driverAssistBData, lab3f8CanBData, 8);
  portEXIT_CRITICAL(&lab3f8Mux);
  portENTER_CRITICAL(&autoLc293Mux);
  autoLcEnabled = uiAutoLaneChangeEnabled;
  autoLcTargetBus = uiAutoLaneChangeTargetBus;
  autoLcAValid = uiAutoLaneChangeStockAValid;
  autoLcBValid = uiAutoLaneChangeStockBValid;
  autoLcARaw = uiAutoLaneChangeStockARaw;
  autoLcBRaw = uiAutoLaneChangeStockBRaw;
  autoLcAMs = uiAutoLaneChangeStockAMs;
  autoLcBMs = uiAutoLaneChangeStockBMs;
  autoLcRxA = uiAutoLaneChangeRxA;
  autoLcRxB = uiAutoLaneChangeRxB;
  autoLcTxAOk = uiAutoLaneChangeTxAOk;
  autoLcTxAFail = uiAutoLaneChangeTxAFail;
  autoLcTxBOk = uiAutoLaneChangeTxBOk;
  autoLcTxBFail = uiAutoLaneChangeTxBFail;
  autoLcBlockedA = uiAutoLaneChangeGateBlockedA;
  autoLcBlockedB = uiAutoLaneChangeGateBlockedB;
  autoLcLastValid = uiAutoLaneChangeLastTxValid;
  autoLcLastBus = uiAutoLaneChangeLastTxBus;
  autoLcLastRaw = uiAutoLaneChangeLastTxRaw;
  autoLcLastMs = uiAutoLaneChangeLastTxMs;
  portEXIT_CRITICAL(&autoLc293Mux);

  uint8_t state4;
  bool dasStateValid;
  uint32_t dasLast;
  portENTER_CRITICAL(&stateMux);
  state4 = dasAutopilotState4;
  dasStateValid = dasAutopilotStateValid;
  dasLast = lastDASStatusMillis;
  portEXIT_CRITICAL(&stateMux);

  const bool gate = lab3f8AutosteerGateOpen(now);
  const bool policyGate = lab3f8ApPolicyGateOpen(true);
  const bool noConfirmSupported = activeProfileUlcNoConfirmSupported();
  const bool noConfirmGate = ulcNoConfirmGateOpen();
  const bool autoLcGate = uiAutoLaneChangeGateOpen();
  const uint32_t dasAge = dasLast == 0 ? 999999UL : (uint32_t)(now - dasLast);
  const uint32_t rxAge = driverAssistLast == 0 ? 999999UL : (uint32_t)(now - driverAssistLast);
  const uint32_t noConfirmLastTxAge = (!noConfirmLastTxValid || noConfirmLastTxMs == 0) ? 999999UL : (uint32_t)(now - noConfirmLastTxMs);
  const uint32_t ulcOffLastTxAge = (!ulcOffLastTxValid || ulcOffLastTxMs == 0) ? 999999UL : (uint32_t)(now - ulcOffLastTxMs);
  const uint32_t autoLcAAge = (!autoLcAValid || autoLcAMs == 0) ? 999999UL : (uint32_t)(now - autoLcAMs);
  const uint32_t autoLcBAge = (!autoLcBValid || autoLcBMs == 0) ? 999999UL : (uint32_t)(now - autoLcBMs);
  const uint32_t autoLcLastAge = (!autoLcLastValid || autoLcLastMs == 0) ? 999999UL : (uint32_t)(now - autoLcLastMs);
  const char *canBName = activeProfileCanBName();
  const uint32_t driverAssistBAge = (!driverAssistBValid || driverAssistBMs == 0) ? 999999UL : (uint32_t)(now - driverAssistBMs);
  const uint32_t driverAssistBHzDeci = driverAssistBPeriod ? (10000u + driverAssistBPeriod / 2u) / driverAssistBPeriod : 0u;
  if (driverAssistBValid && driverAssistBDlc >= 1) {
    stockStalkConfirm = getBit(driverAssistBData, 1);
    stockStalkConfirmValid = true;
  }

  String s;
  s.reserve(4200);
  JsonWriterArduino jw(s);
  jw.boolean("anyOverride", lab3f8AnyOverrideSelected());
  jw.boolean("gateOpen", gate);
  jw.string("gateRule", "AUTOSTEER_ONLY");
  jw.i32("dasState", (int32_t)(state4));
  jw.boolean("dasStateValid", dasStateValid);
  jw.u32("dasAgeMs", (uint32_t)(dasAge));
  jw.i32("alcMode", (int32_t)(alcMode));
  jw.i32("ulcBlindMode", (int32_t)(blindMode));
  jw.i32("ulcOffHighwayMode", (int32_t)(ulcOffHighwayMode));
  jw.boolean("policyGateOpen", policyGate);
  jw.boolean("stockAlcOffHighway", uiAlcOffHighwayEnable);
  jw.boolean("stockUlcOffHighway", uiUlcOffHighway);
  jw.i32("stockUlcBlindSpot", (int32_t)(uiUlcBlindSpotConfig));
  jw.u32("ulcOffHighwayTxOk", (uint32_t)(ulcOffTxOk));
  jw.u32("ulcOffHighwayTxFail", (uint32_t)(ulcOffTxFail));
  jw.u32("ulcOffHighwayBlocked", (uint32_t)(ulcOffBlocked));
  jw.boolean("ulcOffHighwayLastTxValid", ulcOffLastTxValid);
  jw.i32("ulcOffHighwayLastTxRaw", (int32_t)(ulcOffLastTxRaw));
  jw.u32("ulcOffHighwayLastTxAgeMs", (uint32_t)(ulcOffLastTxAge));
  jw.u32("rxAgeMs", (uint32_t)(rxAge));
  jw.u32("txOk", (uint32_t)(txOk));
  jw.u32("txFail", (uint32_t)(txFail));
  jw.u32("gateBlocked", (uint32_t)(blocked));
  jw.boolean("stalkConfirmSupported", noConfirmSupported);
  jw.boolean("stalkConfirmEnabled", noConfirmEnabled);
  jw.i32("stalkConfirmTimingMode", (int32_t)(noConfirmTimingMode));
  jw.boolean("stalkConfirmGateOpen", noConfirmGate);
  jw.string("stalkConfirmRoute", "CAN B / Chassis");
  jw.string("stalkConfirmCanBName", canBName);
  jw.boolean("stockStalkConfirmValid", stockStalkConfirmValid);
  jw.i32("stockStalkConfirm", stockStalkConfirmValid ? (stockStalkConfirm ? 1 : 0) : -1);
  jw.raw("forcedStalkConfirm", "0");
  jw.u32("stalkConfirmTxOk", (uint32_t)(noConfirmTxOk));
  jw.u32("stalkConfirmTxFail", (uint32_t)(noConfirmTxFail));
  jw.u32("stalkConfirmTxBOk", (uint32_t)(noConfirmTxBOk));
  jw.u32("stalkConfirmTxBFail", (uint32_t)(noConfirmTxBFail));
  jw.u32("stalkConfirmBlocked", (uint32_t)(noConfirmBlocked));
  jw.u32("stalkConfirmBlockedB", (uint32_t)(noConfirmBlockedB));
  jw.boolean("stalkConfirmLastTxValid", noConfirmLastTxValid);
  jw.u32("stalkConfirmLastTxBit1", noConfirmLastTxBit1 ? 1u : 0u);
  jw.u32("stalkConfirmLastTxAgeMs", (uint32_t)(noConfirmLastTxAge));
  jw.u32("driverAssistRxB", (uint32_t)(driverAssistRxB));
  jw.u32("driverAssistAgeBMs", (uint32_t)(driverAssistBAge));
  jw.fixed("driverAssistHzB", (int32_t)driverAssistBHzDeci, 1u);
  jw.i32("driverAssistBit1B", driverAssistBValid && driverAssistBDlc ? (getBit(driverAssistBData, 1) ? 1 : 0) : -1);
  jw.string("driverAssistRawB", lab3f8RawHex(driverAssistBData, driverAssistBValid ? driverAssistBDlc : 0));
  jw.boolean("autoLaneChangeEnabled", autoLcEnabled);
  jw.i32("autoLaneChangeTargetBus", (int32_t)(autoLcTargetBus));
  jw.boolean("autoLaneChangeGateOpen", autoLcGate);
  jw.boolean("autoLaneChangeStockAValid", autoLcAValid);
  jw.i32("autoLaneChangeStockARaw", (int32_t)(autoLcARaw));
  jw.u32("autoLaneChangeStockAAgeMs", (uint32_t)(autoLcAAge));
  jw.u32("autoLaneChangeRxA", (uint32_t)(autoLcRxA));
  jw.boolean("autoLaneChangeStockBValid", autoLcBValid);
  jw.i32("autoLaneChangeStockBRaw", (int32_t)(autoLcBRaw));
  jw.u32("autoLaneChangeStockBAgeMs", (uint32_t)(autoLcBAge));
  jw.u32("autoLaneChangeRxB", (uint32_t)(autoLcRxB));
  jw.u32("autoLaneChangeTxAOk", (uint32_t)(autoLcTxAOk));
  jw.u32("autoLaneChangeTxAFail", (uint32_t)(autoLcTxAFail));
  jw.u32("autoLaneChangeTxBOk", (uint32_t)(autoLcTxBOk));
  jw.u32("autoLaneChangeTxBFail", (uint32_t)(autoLcTxBFail));
  jw.u32("autoLaneChangeBlockedA", (uint32_t)(autoLcBlockedA));
  jw.u32("autoLaneChangeBlockedB", (uint32_t)(autoLcBlockedB));
  jw.boolean("autoLaneChangeLastTxValid", autoLcLastValid);
  jw.i32("autoLaneChangeLastTxBus", (int32_t)(autoLcLastBus));
  jw.i32("autoLaneChangeLastTxRaw", (int32_t)(autoLcLastRaw));
  jw.u32("autoLaneChangeLastTxAgeMs", (uint32_t)(autoLcLastAge));
  jw.finish();
  return s;
}

static const char* r79RuntimeReasonNameForUi(const R79RuntimeStatus &status) {
  switch (status.state) {
    case R79_TX_STATE_SUSPENDED:
      return status.postApOffHold ? "AP OFF" : r79TxReasonNamePure(status.decision.reason);
    case R79_TX_STATE_WAIT_TEMPLATE:
    case R79_TX_STATE_CAN_OFFLINE:
    case R79_TX_STATE_ADMIN_HOLD:
    case R79_TX_STATE_AP_BLOCKED:
    case R79_TX_STATE_AP_WAIT:
    case R79_TX_STATE_AP_UNKNOWN:
      return r79RuntimeStateName(status.state);
    default:
      return r79TxReasonNamePure(status.decision.reason);
  }
}

static String r79ApControlStatsToJson() {
  const uint32_t now = (uint32_t)millis();
  portENTER_CRITICAL(&stateMux);
  const R79ApGateConfigPure config = r79ApGateConfig;
  const R79ApGateDecisionPure gate = r79ApGateDecisionLocked(now);
  const bool ap = dasStateApActivePure(dasAutopilotStateValid, dasAutopilotState4);
  portEXIT_CRITICAL(&stateMux);
  String s; s.reserve(240);
  JsonWriterArduino jw(s);
  jw.boolean("enabled", config.enabled);
  jw.boolean("allowManualDriving", config.allowManualDriving);
  jw.u32("mode", config.mode);
  jw.u32("delaySeconds", config.delaySeconds);
  jw.boolean("apActive", ap);
  jw.boolean("gateAllowed", gate.allowed);
  jw.string("gateReason", r79ApGateReasonName(gate.reason));
  jw.u32("remainingMs", gate.remainingMs);
  jw.finish();
  return s;
}

static String r79StatsToJson() {
  const uint32_t now = (uint32_t)millis();
  const R79RuntimeStatus runtime = r79RuntimeStatusSnapshot(now);
  uint8_t bit18Policy, mode1WaitMode, stockBit43, effectiveBit43;
  bool enabled, stockValid, lastTxValid, dmsNagEnabled, mode1Reinject;
  bool hw3Enabled;
  uint8_t stockBit47;
  uint16_t mode1Delay;
  uint32_t bit43Rx0, bit43Rx1, bit43Changes;
  uint32_t rx, txOk, txFail, fastAttempts, fastOk, fastFail;
  uint32_t periodicOk, periodicFail, quietArm, quietFire, quietGuard;
  uint32_t dmsOnlyOk, dmsOnlyFail, dmsBlockedByR79;
  portENTER_CRITICAL(&r79LabMux);
  enabled = r79Enabled;
  bit18Policy = r79Bit18Policy;
  mode1WaitMode = r79Mode1WaitModeSanitizePure(r79Mode1TxWaitMode);
  mode1Reinject = r79Mode1ReinjectEnabled;
  mode1Delay = r79FixedQuietDelaySanitizePure(r79Mode1DelayMs);
  hw3Enabled = r79Hw3Enabled;
  stockBit47 = (r79LabLastStockRaw[5] >> 7) & 1u;
  stockValid = r79LabStockValid;
  lastTxValid = r79LabLastTxValid;
  stockBit43 = r79LabStockCabinCamera;
  effectiveBit43 = r79LabEffectiveCabinCamera;
  bit43Rx0 = r79LabBit43Rx0;
  bit43Rx1 = r79LabBit43Rx1;
  bit43Changes = r79LabBit43Changes;
  rx = r79Lab3fdRx;
  txOk = r79LabTxOk;
  txFail = r79LabTxFail;
  fastAttempts = r79FastEchoAttempts;
  fastOk = r79FastEchoTxOk;
  fastFail = r79FastEchoTxFail;
  periodicOk = r79LabPeriodicTxOk;
  periodicFail = r79LabPeriodicTxFail;
  quietArm = r79QuietArmCount;
  quietFire = r79QuietFireCount;
  quietGuard = r79QuietGuardSkip;
  dmsOnlyOk = r79DmsOnlyTxOk;
  dmsOnlyFail = r79DmsOnlyTxFail;
  dmsBlockedByR79 = r79DmsOnlyBlockedByR79;
  portEXIT_CRITICAL(&r79LabMux);
  dmsNagEnabled = driverMonitoringControlSnapshot();

  String s;
  s.reserve(780);
  JsonWriterArduino jw(s);
  jw.boolean("enabled", enabled);
  jw.boolean("fixedPolicy", true);
  jw.u32("mode", 1u);
  jw.string("modeName", "Mode 1");
  jw.string("transport", mode1WaitMode == R79_MODE1_FAST_ECHO_PURE
      ? "D9_MUX1_FAST_ECHO_0MS" : "D9_MUX1_2MS_WAIT");
  if (mode1Reinject) {
    String periodic = "MUX2_PLUS_";
    periodic += (unsigned int)mode1Delay;
    periodic += "MS_1X";
    jw.string("periodic", periodic);
  } else {
    jw.string("periodic", "OFF");
  }
  jw.u32("mode1TxWaitMode", mode1WaitMode);
  jw.boolean("mode1ReinjectEnabled", mode1Reinject);
  jw.u32("mode1DelayMs", mode1Delay);
  jw.u32("bit18Mode", bit18Policy);
  jw.string("bit18ModeName", bit18Policy == R79_BIT18_STOCK_PURE ? "STOCK" : "FORCE_0");
  jw.u32("bit19", 0u);
  const bool hw3Supported = activeProfileR79Hw3Supported();
  const bool hw3Active = hw3Enabled && hw3Supported;
  jw.boolean("hw3Enabled", hw3Enabled);
  jw.boolean("hw3Supported", hw3Supported);
  jw.boolean("hw3Active", hw3Active);
  jw.string("bit47ModeName", hw3Active ? "STOCK" : "FORCE_1");
  jw.boolean("stockBit47Valid", stockValid);
  jw.u32("stockBit47", stockBit47);
  jw.boolean("bit47Valid", !hw3Active || stockValid);
  jw.u32("bit47", hw3Active ? stockBit47 : 1u);
  jw.boolean("dmsNagSupported", activeProfileDmsNagSupported());
  jw.boolean("dmsNagEnabled", dmsNagEnabled);
  jw.boolean("dmsNagActive", r79DmsControlActive());
  jw.boolean("stockBit43Valid", stockValid);
  jw.u32("stockBit43", stockBit43);
  jw.boolean("effectiveBit43Valid", lastTxValid);
  jw.u32("effectiveBit43", effectiveBit43);
  jw.u32("bit43Rx0", bit43Rx0);
  jw.u32("bit43Rx1", bit43Rx1);
  jw.u32("bit43Changes", bit43Changes);
  jw.string("runtimeState", r79RuntimeStateName(runtime.state));
  jw.u32("apWaitRemainingMs", runtime.apGate.remainingMs);
  jw.string("apGateReason", r79ApGateReasonName(runtime.apGate.reason));
  jw.boolean("stockTemplateValid", stockValid);
  jw.u32("stockMux1Rx", rx);
  jw.u32("txOk", txOk);
  jw.u32("txFail", txFail);
  jw.u32("fastAttempts", fastAttempts);
  jw.u32("fastTxOk", fastOk);
  jw.u32("fastTxFail", fastFail);
  jw.u32("periodicTxOk", periodicOk);
  jw.u32("periodicTxFail", periodicFail);
  jw.u32("quietArm", quietArm);
  jw.u32("quietFire", quietFire);
  jw.u32("quietGuardSkip", quietGuard);
  jw.u32("dmsOnlyTxOk", dmsOnlyOk);
  jw.u32("dmsOnlyTxFail", dmsOnlyFail);
  jw.u32("dmsOnlyBlockedByR79", dmsBlockedByR79);
  jw.finish();
  return s;
}

static constexpr uint32_t CAN_TRAFFIC_UI_FRESH_MS = 1500;

struct CanTrafficUiSnapshot {
  bool nativeASeen;
  bool twaiSeen;
  bool nativeAOnline;
  bool twaiOnline;
  uint32_t nativeAAgeMs;
  uint32_t twaiAgeMs;
};

static CanTrafficUiSnapshot canTrafficUiSnapshot() {
  const uint32_t lastA = __atomic_load_n(&lastCanAFrameMs, __ATOMIC_RELAXED);
  const uint32_t lastB = __atomic_load_n(&lastCanBFrameMs, __ATOMIC_RELAXED);
  const uint32_t now = (uint32_t)millis();
  CanTrafficUiSnapshot t = {};
  t.nativeASeen = lastA != 0;
  t.twaiSeen = lastB != 0;
  t.nativeAAgeMs = t.nativeASeen ? (uint32_t)(now - lastA) : 0;
  t.twaiAgeMs = t.twaiSeen ? (uint32_t)(now - lastB) : 0;
  t.nativeAOnline = t.nativeASeen && t.nativeAAgeMs <= CAN_TRAFFIC_UI_FRESH_MS;
  t.twaiOnline = t.twaiSeen && t.twaiAgeMs <= CAN_TRAFFIC_UI_FRESH_MS;
  return t;
}

static void p4CanWriteStatus(JsonWriterArduino &jw, bool details = false, int selectedBus = -1,
                             const char *view = nullptr) {
  // Copy producer timestamps before sampling now. Serializing earlier fields
  // may yield to RX/status producers; later reads could otherwise be in the
  // future relative to now and wrap a fresh age into an apparent long outage.
  uint32_t rxMs[P4_CAN_COUNT], statusMs[P4_CAN_COUNT];
  for (uint8_t bus = 0; bus < P4_CAN_COUNT; ++bus) {
    rxMs[bus] = __atomic_load_n(&p4CanLastRxMs[bus], __ATOMIC_RELAXED);
    statusMs[bus] = __atomic_load_n(&p4CanStatusMs[bus], __ATOMIC_RELAXED);
  }
  const uint32_t now = millis();
  const bool full = !view || !view[0];
  const bool status = full || strcmp(view, "status") == 0;
  const bool traffic = full || strcmp(view, "traffic") == 0;
  const bool errors = full || strcmp(view, "errors") == 0;
  const bool recovery = full || strcmp(view, "recovery") == 0;
  jw.u32("canBusCount", 3);
  for (uint8_t bus = 0; bus < P4_CAN_COUNT; ++bus) {
    if (selectedBus >= 0 && bus != selectedBus) continue;
    char key[40];
    const auto number = [&](const char *field, uint32_t value) {
      snprintf(key, sizeof(key), "can%u%s", bus + 1, field); jw.u32(key, value);
    };
    const auto flag = [&](const char *field, bool value) {
      snprintf(key, sizeof(key), "can%u%s", bus + 1, field); jw.boolean(key, value);
    };
    const auto text = [&](const char *field, const char *value) {
      snprintf(key, sizeof(key), "can%u%s", bus + 1, field); jw.string(key, value);
    };
    text("Name", p4CanRoleName(bus));
    number("State", p4CanState[bus]);
    flag("Ready", p4CanOnline[bus]);
    if (details) {
      number("StatusAgeMs", statusMs[bus] ? (uint32_t)(now - statusMs[bus]) : 0);
      flag("StatusSeen", statusMs[bus] != 0);
    }
    if (status) {
      if (p4CanGpioValid) {
        number("TxPin", p4CanTxPins[bus]); number("RxPin", p4CanRxPins[bus]);
      } else {
        snprintf(key, sizeof(key), "can%uTxPin", bus + 1); jw.raw(key, "null");
        snprintf(key, sizeof(key), "can%uRxPin", bus + 1); jw.raw(key, "null");
      }
      if (details) {
        number("Controller", bus);
        const P4CanTimingConfiguration configured = p4CanConfiguredTiming(bus);
        const twai_timing_config_t &timing = configured.timing;
        const uint32_t totalQuanta = 1u + timing.tseg_1 + timing.tseg_2;
        number("Bitrate", configured.bitrate);
        number("SamplePointPermille", 1000u * (1u + timing.tseg_1) / totalQuanta);
        number("TimingQuantaHz", timing.quanta_resolution_hz);
        number("TimingTseg1", timing.tseg_1); number("TimingTseg2", timing.tseg_2);
        number("TimingSjw", timing.sjw);
        flag("TimingTripleSampling", timing.triple_sampling);
        text("TimingSemantics", "configuration supplied to driver; not register readback or measured waveform; mode/init status determines operation");
        text("InitResult", esp_err_to_name((esp_err_t)p4CanInitError[bus]));
        text("Mode", p4CanPassive[bus] ? "LISTEN_ONLY" : "NORMAL");
      }
    }
    if (traffic) {
      const uint32_t last = rxMs[bus];
      const uint32_t age = last ? now - last : 0;
      number("RxCount", p4CanRxCount[bus]); number("TrafficAgeMs", age);
      number("TxAccepted", p4CanTxAccepted[bus]); number("TxRejected", p4CanTxRejected[bus]);
      flag("TrafficSeen", last != 0);
      flag("TrafficOnline", last && age <= CAN_TRAFFIC_UI_FRESH_MS);
      if (details) {
        text("RxCounterLifetime", "BOOT"); text("AppCounterLifetime", "RESET_STATS");
        text("DriverCounterLifetime", "DRIVER_INSTALL");
        number("RxPolls", p4CanRxPolls[bus]);
        number("TxQueued", p4CanTxQueued[bus]); number("RxQueued", p4CanRxQueued[bus]);
        text("RxResult", esp_err_to_name((esp_err_t)p4CanLastRxResult[bus]));
      }
    }
    if (errors) {
      number("RxMissed", p4CanMissed[bus]); number("RxOverrun", p4CanOverrun[bus]);
      if (details) {
        if (!traffic) text("DriverCounterLifetime", "DRIVER_INSTALL");
        flag("ErrorCountersFrozen", p4CanPassive[bus]);
        number("Tec", p4CanTec[bus]); number("Rec", p4CanRec[bus]);
        number("BusErrors", p4CanBusErrors[bus]); number("ArbLost", p4CanArbLost[bus]);
        number("DriverTxFailed", p4CanDriverTxFailed[bus]);
      }
    }
    if (recovery) {
      number("BusOffCount", p4CanBusOffCount[bus]);
      if (details) {
        if (!traffic) text("AppCounterLifetime", "RESET_STATS");
        number("Recoveries", p4CanRecoveries[bus]); number("RecoveryFailures", p4CanRecoveryFailures[bus]);
      }
    }
  }
}

static String canTrafficStatsToJson() {
  const CanTrafficUiSnapshot t = canTrafficUiSnapshot();
  uint32_t overflowCount, overflowLastMs;
  uint8_t overflowLastFlags;
  nativeARxOverflowSnapshot(overflowCount, overflowLastMs, overflowLastFlags);
  String s;
  s.reserve(384);
  JsonWriterArduino jw(s);
  p4CanWriteStatus(jw);
  jw.boolean("nativeATrafficSeen", t.nativeASeen);
  jw.boolean("nativeATrafficOnline", t.nativeAOnline);
  jw.u32("nativeATrafficAgeMs", t.nativeAAgeMs);
  jw.boolean("twaiTrafficSeen", t.twaiSeen);
  jw.boolean("twaiTrafficOnline", t.twaiOnline);
  jw.u32("twaiTrafficAgeMs", t.twaiAgeMs);
  jw.u32("trafficFreshMs", CAN_TRAFFIC_UI_FRESH_MS);
  jw.u32("nativeARxOverflowCount", overflowCount);
  jw.u32("nativeARxOverflowLastAgeMs", overflowLastMs ? millis() - overflowLastMs : 999999UL);
  jw.u32("nativeARxOverflowLastFlags", overflowLastFlags);
  jw.finish();
  return s;
}

// Select only the visible diagnostic group before querying heaps, tasks or controllers.
static bool systemStatsSectionValid(const char *section) {
  if (!section || !section[0]) return true;
  static const char *const sections[] = {"system", "memory", "wireless", "ble", "can1", "can2", "can3", "recovery"};
  for (const char *candidate : sections) if (strcmp(section, candidate) == 0) return true;
  return false;
}

static void systemMemoryWriteStatus(JsonWriterArduino &jw) {
  jw.u32("freeHeap", ESP.getFreeHeap());
  jw.u32("minFreeHeap", ESP.getMinFreeHeap());
  jw.u32("largestHeapBlock", ESP.getMaxAllocHeap());
  const uint32_t internalCaps = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  const uint32_t psramCaps = MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT;
  jw.string("internalRamRegion", "P4 INTERNAL 8BIT");
  jw.u32("internalRamTotalBytes", heap_caps_get_total_size(internalCaps));
  jw.u32("internalRamFreeBytes", heap_caps_get_free_size(internalCaps));
  jw.u32("internalRamMinFreeBytes", heap_caps_get_minimum_free_size(internalCaps));
  jw.u32("internalRamLargestBlockBytes", heap_caps_get_largest_free_block(internalCaps));
  jw.string("psramRegion", "P4 PSRAM");
  jw.u32("psramTotalBytes", heap_caps_get_total_size(psramCaps));
  jw.u32("psramFreeBytes", heap_caps_get_free_size(psramCaps));
  jw.u32("psramMinFreeBytes", heap_caps_get_minimum_free_size(psramCaps));
  jw.u32("psramLargestBlockBytes", heap_caps_get_largest_free_block(psramCaps));
}

static int32_t p4ChipTempDeciC(uint32_t nowMs) {
  static uint32_t lastReadMs = 0;
  static int32_t cachedDeciC = -32768;
#if defined(ARDUINO) && defined(SOC_TEMP_SENSOR_SUPPORTED)
  if (lastReadMs == 0 || (uint32_t)(nowMs - lastReadMs) >= 2000u) {
    lastReadMs = nowMs ? nowMs : 1u;
    const float c = temperatureRead();
    if (isfinite(c) && c > -50.0f && c < 150.0f) {
      cachedDeciC = (int32_t)lroundf(c * 10.0f);
    }
  }
#else
  (void)nowMs;
#endif
  return cachedDeciC;
}

static void systemCoreWriteStatus(JsonWriterArduino &jw) {
  jw.string("fwVersion", FW_VERSION);
  jw.string("chipModel", ESP.getChipModel());
  jw.u32("cpuFreqMHz", ESP.getCpuFreqMHz());
  jw.u32("cpuCores", ESP.getChipCores());
  const uint32_t now = (uint32_t)millis();
  jw.u32("uptimeS", (uint32_t)((now - bootTime) / 1000));
  const int32_t tempDeciC = p4ChipTempDeciC(now);
  jw.boolean("chipTempValid", tempDeciC > -30000);
  if (tempDeciC > -30000) jw.fixed("chipTempC", tempDeciC, 1u);
  if (canTaskNativeAHandle) jw.u32("stackCanA", (uint32_t)uxTaskGetStackHighWaterMark(canTaskNativeAHandle));
  if (canTaskTwaiHandle) jw.u32("stackCanB", (uint32_t)uxTaskGetStackHighWaterMark(canTaskTwaiHandle));
  if (canSupervisorHandle) jw.u32("stackCanSup", (uint32_t)uxTaskGetStackHighWaterMark(canSupervisorHandle));
  if (webTaskHandle) jw.u32("stackWeb", (uint32_t)uxTaskGetStackHighWaterMark(webTaskHandle));
  jw.boolean("otaInProgress", otaInProgress);
  jw.boolean("otaSuccess", otaSuccess);
  jw.boolean("otaError", otaError);
  jw.string("otaErrMsg", otaErrMsg);
  jw.string("otaStage", otaStage);
  jw.u32("otaUpdateError", otaUpdateError);
  jw.u32("otaAttempt", otaAttempt);
  jw.u32("otaBytes", otaBytes);
  jw.u32("otaTotal", otaTotal);
}

static void systemWirelessWriteStatus(JsonWriterArduino &jw) {
  jw.string("networkState", p4NetworkPhaseName());
  char hostedVersion[32];
  if (p4NetworkHostVersion[0] || p4NetworkHostVersion[1] || p4NetworkHostVersion[2]) {
    snprintf(hostedVersion, sizeof(hostedVersion), "%lu.%lu.%lu",
        (unsigned long)p4NetworkHostVersion[0], (unsigned long)p4NetworkHostVersion[1],
        (unsigned long)p4NetworkHostVersion[2]);
    jw.string("hostedHostVersion", hostedVersion);
  }
  if (p4NetworkSlaveVersion[0] || p4NetworkSlaveVersion[1] || p4NetworkSlaveVersion[2]) {
    snprintf(hostedVersion, sizeof(hostedVersion), "%lu.%lu.%lu",
        (unsigned long)p4NetworkSlaveVersion[0], (unsigned long)p4NetworkSlaveVersion[1],
        (unsigned long)p4NetworkSlaveVersion[2]);
    jw.string("hostedC6Version", hostedVersion);
  }
  jw.boolean("hostedPinsReady", p4NetworkPinsReady);
#ifdef P4CAN_HOSTED_C5
  jw.string("hostedVariant", "C5");
#else
  jw.string("hostedVariant", "C6");
#endif
  jw.boolean("wifiStarted", p4NetworkWifiStarted);
  jw.boolean("apStarted", p4NetworkApStarted);
  jw.u32("wifiMode", (uint32_t)WiFi.getMode());
  if (p4NetworkApStarted) {
    jw.string("apIp", WiFi.softAPIP().toString());
    jw.u32("apClients", (uint32_t)WiFi.softAPgetStationNum());
  }
}

static void systemRecoveryWriteStatus(JsonWriterArduino &jw) {
  twai_status_info_t twaiNow = {};
  const bool twaiStatusOk = (p4CanReadBStatusForWeb(&twaiNow) == ESP_OK);
  CanTwaiRecoverySnapshot busOffSnap = {};
  uint32_t twaiBusOffCount, twaiStoppedCount, twaiLocalRecoveryStartCount;
  uint32_t twaiRecoveryStartFailCount, twaiRestartOkCount, twaiRestartFailCount;
  uint32_t twaiLastEventMs, lastRxGapMs, maxRxGapMs;
  uint8_t twaiLastEventReason, lastHardDiagReason;
  uint8_t taskHeartbeatLastCause;
  uint32_t taskHeartbeatLastAgeAms, taskHeartbeatLastAgeBms;
  uint32_t taskHeartbeatTimeoutCountA, taskHeartbeatTimeoutCountB, taskHeartbeatTimeoutCountBoth;
  CanTaskTimeoutSnapshotPure taskSnapshotA = {};
  CanTaskTimeoutSnapshotPure taskSnapshotB = {};
  portENTER_CRITICAL(&canRecoveryMux);
  busOffSnap = canTwaiLastBusOffSnapshot;
  twaiBusOffCount = canTwaiBusOffCount;
  twaiStoppedCount = canTwaiStoppedCount;
  twaiLocalRecoveryStartCount = canTwaiLocalRecoveryStartCount;
  twaiRecoveryStartFailCount = canTwaiRecoveryStartFailCount;
  twaiRestartOkCount = canTwaiRestartOkCount;
  twaiRestartFailCount = canTwaiRestartFailCount;
  twaiLastEventReason = canTwaiLastEventReason;
  twaiLastEventMs = canTwaiLastEventMs;
  lastHardDiagReason = canLastHardDiagReason;
  lastRxGapMs = canBLastRxGapMs;
  maxRxGapMs = canBMaxRxGapMs;
  taskHeartbeatLastCause = canTaskHeartbeatLastCause;
  taskHeartbeatLastAgeAms = canTaskHeartbeatLastAgeAms;
  taskHeartbeatLastAgeBms = canTaskHeartbeatLastAgeBms;
  taskHeartbeatTimeoutCountA = canTaskHeartbeatTimeoutCountA;
  taskHeartbeatTimeoutCountB = canTaskHeartbeatTimeoutCountB;
  taskHeartbeatTimeoutCountBoth = canTaskHeartbeatTimeoutCountBoth;
  taskSnapshotA = canTaskHeartbeatLastSnapshotA;
  taskSnapshotB = canTaskHeartbeatLastSnapshotB;
  portEXIT_CRITICAL(&canRecoveryMux);
  const uint32_t statsNow = (uint32_t)millis();
  const bool canARecordCurrent =
      canBusOffPersistenceBoot[0] == CAN_BUS_OFF_BOOT_CURRENT;
  const bool canBRecordCurrent =
      canBusOffPersistenceBoot[1] == CAN_BUS_OFF_BOOT_CURRENT;
  jw.boolean("nativeAReady", nativeAReady);
  jw.u32("nativeAState", (uint32_t)(nativeAState));
  jw.boolean("twaiReady", twaiReady);
  const CanTrafficUiSnapshot traffic = canTrafficUiSnapshot();
  jw.boolean("nativeATrafficSeen", traffic.nativeASeen);
  jw.boolean("nativeATrafficOnline", traffic.nativeAOnline);
  jw.u32("nativeATrafficAgeMs", (uint32_t)(traffic.nativeAAgeMs));
  jw.boolean("twaiTrafficSeen", traffic.twaiSeen);
  jw.boolean("twaiTrafficOnline", traffic.twaiOnline);
  jw.u32("twaiTrafficAgeMs", (uint32_t)(traffic.twaiAgeMs));
  jw.u32("trafficFreshMs", (uint32_t)(CAN_TRAFFIC_UI_FRESH_MS));
  uint32_t nativeAOverflowCount, nativeAOverflowLastMs;
  uint8_t nativeAOverflowLastFlags;
  nativeARxOverflowSnapshot(nativeAOverflowCount, nativeAOverflowLastMs, nativeAOverflowLastFlags);
  jw.u32("nativeARxOverflowCount", (uint32_t)(nativeAOverflowCount));
  jw.u32("nativeARxOverflowLastAgeMs", (uint32_t)((nativeAOverflowLastMs ? millis() - nativeAOverflowLastMs : 999999UL)));
  jw.u32("nativeARxOverflowLastFlags", (uint32_t)(nativeAOverflowLastFlags));
  jw.u32("canARxFramesProcessed", (uint32_t)canARxDiagnostics.framesProcessed);
  jw.u32("canARxMaxFramesPerLoop", (uint32_t)canARxDiagnostics.maxFramesPerLoop);
  jw.u32("canARxBudgetExhaustedLoops", (uint32_t)canARxDiagnostics.budgetExhaustedLoops);
  jw.u32("nativeAQueueOverflowObservations", (uint32_t)canARxDiagnostics.queueOverflowObservations);
  jw.u32("nativeAControllerOverrunObservations", (uint32_t)canARxDiagnostics.controllerOverrunObservations);
  jw.u32("nativeARxFramesAtLastOverflow", (uint32_t)canARxDiagnostics.framesAtLastOverflow);
  jw.u32("nativeARxBudgetHitsAtLastOverflow", (uint32_t)canARxDiagnostics.budgetExhaustedAtLastOverflow);
  CanABusOffSnapshot canASnap = {};
  uint8_t canATraceFrozenCountLocal = 0;
  uint32_t canATraceFrozenMsLocal = 0, canATraceBusOffOrdinalLocal = 0;
  portENTER_CRITICAL(&canATxTraceMux);
  canASnap = canALastBusOffSnapshot;
  canATraceFrozenCountLocal = canATxTraceFrozenCount;
  canATraceFrozenMsLocal = canATxTraceFrozenMs;
  canATraceBusOffOrdinalLocal = canATxTraceFrozenBusOffOrdinal;
  portEXIT_CRITICAL(&canATxTraceMux);
  jw.u32("nativeAControllerState", (uint32_t)(nativeALastControllerState));
  jw.u32("nativeAControllerStateAgeMs", (uint32_t)((nativeALastControllerStateMs ? statsNow - nativeALastControllerStateMs : 999999UL)));
  jw.u32("nativeATxFailConsecutive", (uint32_t)(nativeATxFailConsecutive));
  jw.u32("nativeATxOk", (uint32_t)(nativeATxOk));
  jw.u32("nativeATxFail", (uint32_t)(nativeATxFail));
  jw.u32("nativeALastRecoverAgeMs", (uint32_t)((lastNativeARecoverMs ? statsNow - lastNativeARecoverMs : 999999UL)));
  jw.u32("nativeABusOffCount", (uint32_t)(canANativeABusOffCount));
  jw.boolean("nativeABusOffSnapshotValid", canASnap.valid);
  jw.u32("nativeABusOffSnapshotAgeMs", (uint32_t)((canASnap.valid && canARecordCurrent ? statsNow - canASnap.capturedMs : 999999UL)));
  jw.u32("nativeABusOffSnapshotControllerState", (uint32_t)(canASnap.controllerState));
  jw.u32("nativeABusOffSnapshotTxFailSeq", (uint32_t)(canASnap.txFailConsecutive));
  jw.u32("nativeABusOffSnapshotRxAgeMs", (uint32_t)(canASnap.rxAgeMs));
  jw.u32("nativeABusOffSnapshotRxOverflow", (uint32_t)(canASnap.rxOverflowCount));
  jw.u32("nativeABusOffSnapshotTxOk", (uint32_t)(canASnap.txOk));
  jw.u32("nativeABusOffSnapshotTxFail", (uint32_t)(canASnap.txFail));
  jw.u32("canATxTraceCount", (uint32_t)(canATraceFrozenCountLocal));
  jw.u32("canATxTraceAgeMs", (uint32_t)((canATraceFrozenMsLocal && canARecordCurrent ? statsNow - canATraceFrozenMsLocal : 999999UL)));
  jw.u32("canATxTraceBusOffOrdinal", (uint32_t)(canATraceBusOffOrdinalLocal));
  jw.beginObject("canABusOffRecord");
  jw.string("busOffRecordBoot", canBusOffRecordBootName(CAN_BUS_OFF_BUS_A_PURE));
  jw.u32("busOffEventUptimeMs", canATraceFrozenMsLocal);
  jw.string("busOffPersistState", canBusOffPersistStateName(CAN_BUS_OFF_BUS_A_PURE));
  jw.string("busOffPersistError", canBusOffPersistErrorName(CAN_BUS_OFF_BUS_A_PURE));
  jw.endObject();
  jw.u32("rtcBootCount", (uint32_t)(rtcBootCount));
  jw.u32("runtimeStatsResetCount", (uint32_t)(runtimeStatsResetCount));
  jw.u32("runtimeStatsLastResetMs", (uint32_t)(runtimeStatsLastResetMs));
  jw.u32("canHardReinit", (uint32_t)(canHardReinitCount));
  jw.u32("canHardReinitFail", (uint32_t)(canHardReinitFailCount));
  jw.i32("canLastHardReason", (int32_t)(canLastHardReinitReason));
  jw.i32("canLastHardDiagReason", (int32_t)(lastHardDiagReason));
  jw.string("canLastHardDiagReasonName", canRecoveryDiagnosticReasonName(lastHardDiagReason));
  jw.u32("canTaskHeartbeatLastCause", (uint32_t)taskHeartbeatLastCause);
  jw.string("canTaskHeartbeatLastCauseName", canTaskHeartbeatTimeoutCauseName(taskHeartbeatLastCause));
  jw.u32("canTaskHeartbeatLastAgeAms", (uint32_t)taskHeartbeatLastAgeAms);
  jw.u32("canTaskHeartbeatLastAgeBms", (uint32_t)taskHeartbeatLastAgeBms);
  jw.u32("canTaskHeartbeatTimeoutCountA", (uint32_t)taskHeartbeatTimeoutCountA);
  jw.u32("canTaskHeartbeatTimeoutCountB", (uint32_t)taskHeartbeatTimeoutCountB);
  jw.u32("canTaskHeartbeatTimeoutCountBoth", (uint32_t)taskHeartbeatTimeoutCountBoth);
  jw.string("canTaskSnapshotAStateName", taskHeartbeatLastCause
      ? canTaskStateName(taskSnapshotA.taskState) : "NONE");
  jw.string("canTaskSnapshotAStageName", canTaskStageNamePure(taskSnapshotA.stage));
  jw.u32("canTaskSnapshotAStageAgeMs", (uint32_t)taskSnapshotA.stageAgeMs);
  jw.u32("canTaskSnapshotAHeartbeatCount", (uint32_t)taskSnapshotA.heartbeatCount);
  jw.u32("canTaskSnapshotAMaxHeartbeatGapMs", (uint32_t)taskSnapshotA.maxHeartbeatGapMs);
  jw.u32("canTaskSnapshotALoopCount", (uint32_t)taskSnapshotA.loopCount);
  jw.u32("canTaskSnapshotALastLoopUs", (uint32_t)taskSnapshotA.lastLoopDurationUs);
  jw.u32("canTaskSnapshotAMaxLoopUs", (uint32_t)taskSnapshotA.maxLoopDurationUs);
  jw.u32("canTaskSnapshotAStackHighWater", (uint32_t)taskSnapshotA.stackHighWater);
  jw.string("canTaskSnapshotBStateName", taskHeartbeatLastCause
      ? canTaskStateName(taskSnapshotB.taskState) : "NONE");
  jw.string("canTaskSnapshotBStageName", canTaskStageNamePure(taskSnapshotB.stage));
  jw.u32("canTaskSnapshotBStageAgeMs", (uint32_t)taskSnapshotB.stageAgeMs);
  jw.u32("canTaskSnapshotBHeartbeatCount", (uint32_t)taskSnapshotB.heartbeatCount);
  jw.u32("canTaskSnapshotBMaxHeartbeatGapMs", (uint32_t)taskSnapshotB.maxHeartbeatGapMs);
  jw.u32("canTaskSnapshotBLoopCount", (uint32_t)taskSnapshotB.loopCount);
  jw.u32("canTaskSnapshotBLastLoopUs", (uint32_t)taskSnapshotB.lastLoopDurationUs);
  jw.u32("canTaskSnapshotBMaxLoopUs", (uint32_t)taskSnapshotB.maxLoopDurationUs);
  jw.u32("canTaskSnapshotBStackHighWater", (uint32_t)taskSnapshotB.stackHighWater);
  jw.boolean("canRecoverySleeping", recoverySleeping);
  jw.i32("twaiState", twaiStatusOk ? (int32_t)twaiNow.state : -1);
  jw.string("twaiStateName", twaiStatusOk ? twaiStateName(twaiNow.state) : "UNAVAILABLE");
  jw.u32("twaiBusOffCount", (uint32_t)(twaiBusOffCount));
  jw.u32("twaiStoppedCount", (uint32_t)(twaiStoppedCount));
  jw.u32("twaiLocalRecoveryStartCount", (uint32_t)(twaiLocalRecoveryStartCount));
  jw.u32("twaiRecoveryStartFailCount", (uint32_t)(twaiRecoveryStartFailCount));
  jw.u32("twaiRestartOkCount", (uint32_t)(twaiRestartOkCount));
  jw.u32("twaiRestartFailCount", (uint32_t)(twaiRestartFailCount));
  jw.i32("twaiLastEventReason", (int32_t)(twaiLastEventReason));
  jw.string("twaiLastEventReasonName", canRecoveryDiagnosticReasonName(twaiLastEventReason));
  jw.u32("twaiLastEventAgeMs", (uint32_t)((twaiLastEventMs ? statsNow - twaiLastEventMs : 999999UL)));
  jw.u32("canBLastRxGapMs", (uint32_t)(lastRxGapMs));
  jw.u32("canBMaxRxGapMs", (uint32_t)(maxRxGapMs));
  jw.u32("twaiTxErrorCounter", (uint32_t)((twaiStatusOk ? twaiNow.tx_error_counter : 0)));
  jw.u32("twaiRxErrorCounter", (uint32_t)((twaiStatusOk ? twaiNow.rx_error_counter : 0)));
  jw.u32("twaiTxFailedCount", (uint32_t)((twaiStatusOk ? twaiNow.tx_failed_count : 0)));
  jw.u32("twaiRxMissedCount", (uint32_t)((twaiStatusOk ? twaiNow.rx_missed_count : 0)));
  jw.u32("twaiRxOverrunCount", (uint32_t)((twaiStatusOk ? twaiNow.rx_overrun_count : 0)));
  jw.u32("twaiArbLostCount", (uint32_t)((twaiStatusOk ? twaiNow.arb_lost_count : 0)));
  jw.u32("twaiBusErrorCount", (uint32_t)((twaiStatusOk ? twaiNow.bus_error_count : 0)));
  jw.boolean("twaiBusOffSnapshotValid", busOffSnap.valid);
  jw.u32("twaiBusOffSnapshotAgeMs", (uint32_t)((busOffSnap.valid && canBRecordCurrent ? statsNow - busOffSnap.capturedMs : 999999UL)));
  jw.u32("twaiBusOffSnapshotRxGapMs", (uint32_t)(busOffSnap.rxGapMs));
  jw.u32("twaiBusOffSnapshotTxQueue", (uint32_t)(busOffSnap.msgsToTx));
  jw.u32("twaiBusOffSnapshotRxQueue", (uint32_t)(busOffSnap.msgsToRx));
  jw.u32("twaiBusOffSnapshotTxErr", (uint32_t)(busOffSnap.txErrorCounter));
  jw.u32("twaiBusOffSnapshotRxErr", (uint32_t)(busOffSnap.rxErrorCounter));
  jw.u32("twaiBusOffSnapshotTxFailed", (uint32_t)(busOffSnap.txFailedCount));
  jw.u32("twaiBusOffSnapshotRxMissed", (uint32_t)(busOffSnap.rxMissedCount));
  jw.u32("twaiBusOffSnapshotRxOverrun", (uint32_t)(busOffSnap.rxOverrunCount));
  jw.u32("twaiBusOffSnapshotArbLost", (uint32_t)(busOffSnap.arbLostCount));
  jw.u32("twaiBusOffSnapshotBusError", (uint32_t)(busOffSnap.busErrorCount));
  jw.u32("twaiBusOffSnapshotAlertSeenMask", busOffSnap.alertSeenMask);
  jw.u32("twaiBusOffSnapshotAlertBatchMask", busOffSnap.alertBatchMask);
  jw.u32("twaiBusOffSnapshotTxFailedAlertAgeMs",
         (busOffSnap.alertSeenMask & TWAI_ALERT_TX_FAILED)
             ? busOffSnap.txFailedAlertAgeMs : 999999UL);
  jw.u32("twaiBusOffSnapshotErrPassAlertAgeMs",
         (busOffSnap.alertSeenMask & TWAI_ALERT_ERR_PASS)
             ? busOffSnap.errPassAlertAgeMs : 999999UL);
  jw.u32("twaiBusOffSnapshotBusErrorAlertAgeMs",
         (busOffSnap.alertSeenMask & TWAI_ALERT_BUS_ERROR)
             ? busOffSnap.busErrorAlertAgeMs : 999999UL);
  uint8_t txTraceFrozenCount = 0;
  uint32_t txTraceFrozenMs = 0, txTraceBusOffOrdinal = 0;
  portENTER_CRITICAL(&canBTxTraceMux);
  txTraceFrozenCount = canBTxTraceFrozenCount;
  txTraceFrozenMs = canBTxTraceFrozenMs;
  txTraceBusOffOrdinal = canBTxTraceFrozenBusOffOrdinal;
  portEXIT_CRITICAL(&canBTxTraceMux);
  jw.u32("canBTxTraceCount", (uint32_t)(txTraceFrozenCount));
  jw.u32("canBTxTraceAgeMs", (uint32_t)((txTraceFrozenMs && canBRecordCurrent ? statsNow - txTraceFrozenMs : 999999UL)));
  jw.u32("canBTxTraceBusOffOrdinal", (uint32_t)(txTraceBusOffOrdinal));
  jw.beginObject("canBBusOffRecord");
  jw.string("busOffRecordBoot", canBusOffRecordBootName(CAN_BUS_OFF_BUS_B_PURE));
  jw.u32("busOffEventUptimeMs", txTraceFrozenMs);
  jw.string("busOffPersistState", canBusOffPersistStateName(CAN_BUS_OFF_BUS_B_PURE));
  jw.string("busOffPersistError", canBusOffPersistErrorName(CAN_BUS_OFF_BUS_B_PURE));
  jw.endObject();
  jw.u32("twaiTxQueueNow", (uint32_t)(twaiTxQueueNow));
  jw.u32("twaiTxQueueMax", (uint32_t)(twaiTxQueueMax));
  jw.u32("twaiRxQueueNow", (uint32_t)(twaiRxQueueNow));
  jw.u32("twaiRxQueueMax", (uint32_t)(twaiRxQueueMax));
  jw.u32("twaiNonSummonShed", (uint32_t)(twaiNonSummonShed));
}

static String systemStatsToJson(const char *section, const char *view = nullptr) {
  if (section && strcmp(section, "ble") == 0) return String("{\"ok\":true,\"bluetoothEnabled\":false,\"bleInitialized\":false,\"removed\":true}");
  const bool full = !section || !section[0];
  String s;
  s.reserve(full ? 7000u : 1800u);
  JsonWriterArduino jw(s);
  if (full || strcmp(section, "system") == 0) systemCoreWriteStatus(jw);
  if (full || strcmp(section, "memory") == 0) systemMemoryWriteStatus(jw);
  if (full || strcmp(section, "wireless") == 0) systemWirelessWriteStatus(jw);
  if (full) p4CanWriteStatus(jw, true);
  else if (strncmp(section, "can", 3) == 0) p4CanWriteStatus(jw, true, section[3] - '1', view);
  if (full || strcmp(section, "recovery") == 0) systemRecoveryWriteStatus(jw);
  if (full) {
    jw.boolean("s3xyDiagnosticsEnabled", false);
    jw.u32("s3xyLogCapacity", 0U);
    jw.raw("ble", "{\"ok\":true,\"bluetoothEnabled\":false,\"bleInitialized\":false,\"removed\":true}");
  }
  jw.finish();
  return s;
}

static String systemStatsToJson() { return systemStatsToJson(nullptr); }

// ─── Boot timing capture export ─────────────────────────────

static const char* bootCaptureHardReasonName(uint8_t reason) {
  switch (reason) {
    case CAN_SUP_HARD_ACQUIRE: return "ACQUIRE";
    case CAN_SUP_HARD_STALE:   return "STALE";
    case CAN_SUP_HARD_MANUAL:  return "MANUAL";
    default:                   return "UNKNOWN";
  }
}

static void bootCaptureAppendEvent(String &out, const char *event, uint32_t t, const String &detail = String()) {
  out += event;
  out += ",";
  if (t == BOOT_CAPTURE_UNSET) out += "-1";
  else out += String((unsigned long)t);
  out += ",\"";
  out += detail;
  out += "\"\n";
}

static String bootCaptureToCsv() {
  uint32_t canInitDone, canTasks, wifiReady, firstA, firstB;
  uint32_t first370, first370Torque, first399, first24A, first249;
  uint16_t first370Raw, first370TorqueRaw;
  uint8_t hardCount;
  uint32_t hardDropped;
  BootHardReinitEvent hard[BOOT_CAPTURE_HARD_MAX];

  portENTER_CRITICAL(&bootCaptureMux);
  canInitDone = bootCapCanInitDoneMs;
  canTasks = bootCapCanTasksStartedMs;
  wifiReady = bootCapWifiReadyMs;
  firstA = bootCapFirstCanAMs;
  firstB = bootCapFirstCanBMs;
  first370 = bootCapFirst370Ms;
  first370Torque = bootCapFirst370TorqueMs;
  first399 = bootCapFirst399Ms;
  first24A = bootCapFirstParty24AMs;
  first249 = bootCapFirstVh249Ms;
  first370Raw = bootCapFirst370Raw;
  first370TorqueRaw = bootCapFirst370TorqueRaw;
  hardCount = bootCapHardCount;
  hardDropped = bootCapHardDropped;
  for (uint8_t i = 0; i < hardCount && i < BOOT_CAPTURE_HARD_MAX; i++) hard[i] = bootCapHard[i];
  portEXIT_CRITICAL(&bootCaptureMux);

  String out;
  out.reserve(2200);
  out = "event,time_ms,detail\n";
  bootCaptureAppendEvent(out, "BOOT_SETUP_START", 0, String(FW_VERSION));
  bootCaptureAppendEvent(out, "CAN_INIT_DONE", canInitDone);
  bootCaptureAppendEvent(out, "CAN_RX_TASKS_STARTED", canTasks);
  bootCaptureAppendEvent(out, "WIFI_AP_READY", wifiReady);
  bootCaptureAppendEvent(out, "FIRST_CAN_A_ANY", firstA, "Party/TWAI");
  bootCaptureAppendEvent(out, "FIRST_CAN_B_ANY", firstB, "VH/TWAI");

  String d370;
  if (first370Raw != 0xFFFF) {
    const int16_t centiNm = (int16_t)first370Raw - 2050;
    d370 = "raw=" + String((unsigned)first370Raw) + ";torque_nm=" + centiString((int32_t)centiNm);
  } else d370 = "not_seen";
  bootCaptureAppendEvent(out, "FIRST_PARTY_0x370", first370, d370);

  String dTorque;
  if (first370TorqueRaw != 0xFFFF) {
    const int16_t centiNm = (int16_t)first370TorqueRaw - 2050;
    dTorque = "abs_torque_ge_0.10Nm;raw=" + String((unsigned)first370TorqueRaw) + ";torque_nm=" + centiString((int32_t)centiNm);
  } else dTorque = "not_seen";
  bootCaptureAppendEvent(out, "FIRST_0x370_ABS_TORQUE_GE_0.10NM", first370Torque, dTorque);

  bootCaptureAppendEvent(out, "FIRST_PARTY_0x399", first399, "DAS/AP state");
  bootCaptureAppendEvent(out, "FIRST_PARTY_0x24A_DLC8", first24A, "DAS visual debug / Auto Blinker source");
  bootCaptureAppendEvent(out, "FIRST_VH_0x249_DLC4", first249, "SCCM stalk status");

  for (uint8_t i = 0; i < hardCount && i < BOOT_CAPTURE_HARD_MAX; i++) {
    String startName = "HARD_REINIT_" + String((unsigned)(i + 1)) + "_START";
    String endName = "HARD_REINIT_" + String((unsigned)(i + 1)) + "_END";
    String detail = "reason=" + String(bootCaptureHardReasonName(hard[i].reason));
    bootCaptureAppendEvent(out, startName.c_str(), hard[i].startMs, detail);
    String endDetail = detail + ";success=" + String(hard[i].success == 1 ? "1" : hard[i].success == 0 ? "0" : "in_progress");
    bootCaptureAppendEvent(out, endName.c_str(), hard[i].endMs, endDetail);
  }

  bootCaptureAppendEvent(out, "EXPORT", bootCaptureNowMs(),
    "hard_reinit_events=" + String((unsigned)hardCount) +
    ";hard_reinit_dropped=" + String((unsigned long)hardDropped) +
    ";nativeA_rx_count=" + String((unsigned long)__atomic_load_n(&canARxCount, __ATOMIC_RELAXED)) +
    ";vh_rx_count=" + String((unsigned long)__atomic_load_n(&canBRxCount, __ATOMIC_RELAXED)));
  return out;
}

static void httpBootCaptureCsv() {
  if (httpLowHeapGuard()) return;
  server.sendHeader("Content-Disposition", "attachment; filename=P4-CAN_boot_capture.csv");
  server.send(200, "text/csv", bootCaptureToCsv());
}

// CAN error JSON export: fixed snapshot and complete bounded preparation precede
// every success header. Serialization never reads the live journal or holds its
// CAN lock, and one ordinary WebServer send owns transport/backpressure.
// One bounded response String plus two heap snapshots; no per-event heap or
// large task-stack buffer. Full maximal-width rings are covered by the host
// export fixture, including RX-origin metadata on every native TX identity.
// The 416KiB cap covers the maximal-width rings; allocation/append failure
// returns 503 before HTTP headers.
static constexpr size_t CAN_ERROR_JSON_MAX_BYTES = 416u * 1024u;
static constexpr uint32_t CAN_ERROR_JSON_RING_CAPACITY = 32u;
static_assert(CanDiag::BUS_COUNT == 3u && CanDiag::EVENT_CAPACITY == CAN_ERROR_JSON_RING_CAPACITY &&
              CanDiag::FLASH_CAPACITY == CAN_ERROR_JSON_RING_CAPACITY,
              "CAN error export must match the fixed physical journal layout");
static_assert(P4_TWAI_DIAG_BUS_COUNT == 3u && P4_TWAI_DIAG_CAPACITY == 64u &&
              P4_TWAI_TX_LIFECYCLE_CAPACITY == 32u && P4_TWAI_RX_WINDOW_CAPACITY == 4u &&
              P4_TWAI_RX_PRE_CAPACITY == 16u && P4_TWAI_RX_POST_CAPACITY == 16u &&
              CanDiag::REINIT_CAPACITY == 8u,
              "CAN error export must match the fixed ISR error ring layout");

template <typename SnapshotType>
class CanDiagExportSnapshot {
public:
  SnapshotType *value;
  CanDiagExportSnapshot() : value(nullptr) {
    void *memory = heap_caps_malloc(sizeof(SnapshotType), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!memory) memory = heap_caps_malloc(sizeof(SnapshotType), MALLOC_CAP_8BIT);
    if (memory) value = new (memory) SnapshotType{};
  }
  ~CanDiagExportSnapshot() {
    if (value) { value->~SnapshotType(); heap_caps_free(value); }
  }
  CanDiagExportSnapshot(const CanDiagExportSnapshot &) = delete;
  CanDiagExportSnapshot &operator=(const CanDiagExportSnapshot &) = delete;
};

// PSRAM 优先缓冲：避免在内部 DRAM 一次性 reserve 416 KiB 挤爆 ESP-Hosted C6 SDIO / NimBLE / LwIP 堆导致蓝牙与 Wi-Fi 同时掉线。
struct CanDiagJsonBuf {
  char *data = nullptr;
  size_t len = 0;
  size_t cap = 0;
  CanDiagJsonBuf() = default;
  ~CanDiagJsonBuf() {
    if (data) { heap_caps_free(data); data = nullptr; }
    len = 0;
    cap = 0;
  }
  bool reserve(size_t want) {
    if (want == 0u || want > CAN_ERROR_JSON_MAX_BYTES) return false;
    if (data && cap >= want) return true;
    char *p = (char *)heap_caps_malloc(want + 1u, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (!p) p = (char *)heap_caps_malloc(want + 1u, MALLOC_CAP_8BIT);
    if (!p) return false;
    if (data) {
      if (len) memcpy(p, data, len);
      heap_caps_free(data);
    }
    data = p;
    data[len] = '\0';
    cap = want;
    return true;
  }
  size_t length() const { return len; }
  bool concat(const char *text, unsigned int bytes) {
    if (!text || !data || len > cap || (size_t)bytes > cap - len) return false;
    if (bytes) memcpy(data + len, text, bytes);
    len += bytes;
    data[len] = '\0';
    return true;
  }
  CanDiagJsonBuf(const CanDiagJsonBuf &) = delete;
  CanDiagJsonBuf &operator=(const CanDiagJsonBuf &) = delete;
};

static bool canDiagJsonAppend(CanDiagJsonBuf &json, const char *text, size_t bytes) {
  if (!text || json.length() > CAN_ERROR_JSON_MAX_BYTES ||
      bytes > CAN_ERROR_JSON_MAX_BYTES - json.length()) return false;
  return json.concat(text, (unsigned int)bytes);
}

static bool canDiagJsonAppendf(CanDiagJsonBuf &json, const char *format, ...) {
  char part[768];
  va_list args;
  va_start(args, format);
  const int written = vsnprintf(part, sizeof(part), format, args);
  va_end(args);
  return written >= 0 && (size_t)written < sizeof(part) &&
         canDiagJsonAppend(json, part, (size_t)written);
}

static bool canDiagJsonStatus(CanDiagJsonBuf &json, const CanDiag::Status &status) {
  return canDiagJsonAppendf(json,
    "{\"state\":%lu,\"tec\":%lu,\"rec\":%lu,\"txPending\":%lu,\"rxPending\":%lu,"
    "\"txFailed\":%lu,\"missed\":%lu,\"overrun\":%lu,\"busErrors\":%lu,\"arbLost\":%lu}",
    (unsigned long)status.state, (unsigned long)status.tec, (unsigned long)status.rec,
    (unsigned long)status.txPending, (unsigned long)status.rxPending,
    (unsigned long)status.txFailed, (unsigned long)status.missed,
    (unsigned long)status.overrun, (unsigned long)status.busErrors, (unsigned long)status.arbLost);
}

static bool canDiagJsonTx(CanDiagJsonBuf &json, const CanDiag::Tx &tx) {
  if (tx.dlc > 8u) return false;
  static const char hex[] = "0123456789ABCDEF";
  char data[17] = {};
  for (uint8_t i = 0; i < tx.dlc; ++i) {
    data[2u * i] = hex[tx.data[i] >> 4u];
    data[2u * i + 1u] = hex[tx.data[i] & 15u];
  }
  return canDiagJsonAppendf(json,
    "{\"valid\":%s,\"observedUs\":\"%llu\",\"id\":%lu,\"dlc\":%u,\"source\":%u,"
    "\"called\":%s,\"callId\":%lu,\"resultPending\":%s,\"resultDelayUs\":%lu,\"result\":",
    tx.valid ? "true" : "false", (unsigned long long)tx.observedUs,
    (unsigned long)tx.id, (unsigned)tx.dlc, (unsigned)tx.source,
    tx.called ? "true" : "false", (unsigned long)tx.callId,
    tx.resultPending ? "true" : "false", (unsigned long)tx.resultDelayUs) &&
    (tx.resultPending ? canDiagJsonAppendf(json, "null") : canDiagJsonAppendf(json, "%ld", (long)tx.result)) &&
    canDiagJsonAppendf(json, ",\"dataHex\":\"%s\"}", data);
}

static bool canDiagJsonFlash(CanDiagJsonBuf &json, const CanDiag::FlashWindow &window) {
  return canDiagJsonAppendf(json,
    "{\"beginUs\":\"%llu\",\"endUs\":\"%llu\",\"seq\":%lu,\"activeCount\":%u,\"source\":%u,\"flags\":%u}",
    (unsigned long long)window.beginUs, (unsigned long long)window.endUs,
    (unsigned long)window.seq, (unsigned)window.activeCount,
    (unsigned)window.source, (unsigned)window.flags);
}

static bool canDiagJsonEvent(CanDiagJsonBuf &json, const CanDiag::Event &event, uint8_t bus) {
  if (event.bus != bus) return false;
  return canDiagJsonAppendf(json,
    "{\"observedUs\":\"%llu\",\"statusObservedUs\":\"%llu\",\"seq\":%lu,\"epoch\":%lu,"
    "\"reasonMask\":%lu,\"alerts\":%lu,\"physicalBus\":%u,\"statusValid\":%s,\"status\":",
    (unsigned long long)event.observedUs, (unsigned long long)event.statusObservedUs,
    (unsigned long)event.seq, (unsigned long)event.epoch,
    (unsigned long)event.reasonMask, (unsigned long)event.alerts,
    (unsigned)event.bus, event.statusValid ? "true" : "false") &&
    canDiagJsonStatus(json, event.status) && canDiagJsonAppendf(json, ",\"delta\":") &&
    canDiagJsonStatus(json, event.delta) && canDiagJsonAppendf(json, ",\"tx\":") &&
    canDiagJsonTx(json, event.tx) && canDiagJsonAppendf(json, ",\"flashCurrent\":") &&
    canDiagJsonFlash(json, event.flashCurrent) && canDiagJsonAppendf(json, ",\"flashLast\":") &&
    canDiagJsonFlash(json, event.flashLast) && canDiagJsonAppendf(json,
      ",\"rxSeen\":%s,\"rxAgeUs\":%lu,\"serviceSeen\":%s,\"serviceGapUs\":%lu}",
      event.rxSeen ? "true" : "false", (unsigned long)event.rxAgeUs,
      event.serviceSeen ? "true" : "false", (unsigned long)event.serviceGapUs);
}

static bool canDiagJsonBus(CanDiagJsonBuf &json, const CanDiag::BusSnapshot &bus, uint8_t physicalBus) {
  if (bus.count > CAN_ERROR_JSON_RING_CAPACITY) return false;
  const char *name = p4CanRoleName(physicalBus);
  if (!canDiagJsonAppendf(json,
      "{\"physicalBus\":%u,\"canNumber\":%u,\"name\":\"%s\",\"capacity\":%lu,\"count\":%lu,"
      "\"observed\":%lu,\"overwritten\":%lu,\"epoch\":%lu,\"hasStatus\":%s,"
      "\"copiedAtUs\":\"%llu\",\"latestStatusUs\":\"%llu\",\"latestStatus\":",
      (unsigned)physicalBus, (unsigned)physicalBus + 1u, name,
      (unsigned long)CAN_ERROR_JSON_RING_CAPACITY, (unsigned long)bus.count,
      (unsigned long)bus.observed, (unsigned long)bus.overwritten, (unsigned long)bus.epoch,
      bus.hasStatus ? "true" : "false", (unsigned long long)bus.copiedAtUs,
      (unsigned long long)bus.latestStatusUs) ||
      !canDiagJsonStatus(json, bus.latestStatus) || !canDiagJsonAppendf(json, ",\"latestTx\":") ||
      !canDiagJsonTx(json, bus.latestTx) || !canDiagJsonAppendf(json,
      ",\"rxSeen\":%s,\"lastRxUs\":\"%llu\",\"serviceSeen\":%s,\"lastServiceUs\":\"%llu\","
      "\"maxServiceGapUs\":%lu,\"unmatchedTxResults\":%lu,\"firstError\":",
      bus.rxSeen ? "true" : "false", (unsigned long long)bus.lastRxUs,
      bus.serviceSeen ? "true" : "false", (unsigned long long)bus.lastServiceUs,
      (unsigned long)bus.maxServiceGapUs, (unsigned long)bus.unmatchedTxResults)) return false;
  if (bus.hasFirstError ? !canDiagJsonEvent(json, bus.firstError, physicalBus) : !canDiagJsonAppendf(json, "null")) return false;
  if (!canDiagJsonAppendf(json, ",\"latestError\":")) return false;
  if (bus.hasLatestError ? !canDiagJsonEvent(json, bus.latestError, physicalBus) : !canDiagJsonAppendf(json, "null")) return false;
  if (!canDiagJsonAppendf(json, ",\"firstBusOff\":")) return false;
  if (bus.hasFirstBusOff ? !canDiagJsonEvent(json, bus.firstBusOff, physicalBus) : !canDiagJsonAppendf(json, "null")) return false;
  if (!canDiagJsonAppendf(json, ",\"events\":[")) return false;
  for (uint32_t i = 0; i < bus.count; ++i) {
    if ((i && !canDiagJsonAppendf(json, ",")) || !canDiagJsonEvent(json, bus.events[i], physicalBus)) return false;
  }
  return canDiagJsonAppendf(json, "]}");
}

static bool canDiagJsonControllerTx(CanDiagJsonBuf &json, const P4TwaiTxIdentity &tx) {
  if (tx.dlc > 8u || tx.flags > 3u || tx.valid > 1u || tx.active > 1u ||
      (tx.active && !tx.valid)) return false;
  static const char hex[] = "0123456789ABCDEF";
  char data[17] = {};
  for (uint8_t i = 0; i < tx.dlc; ++i) {
    data[2u * i] = hex[tx.data[i] >> 4u];
    data[2u * i + 1u] = hex[tx.data[i] & 15u];
  }
  if (!canDiagJsonAppendf(json,
    "{\"valid\":%s,\"active\":%s,\"loadedUs\":\"%llu\",\"identifier\":%lu,"
    "\"queuedUs\":\"%llu\",\"requestId\":%lu,\"dlc\":%u,\"source\":%u,\"flags\":%u,\"dataHex\":\"%s\"",
    tx.valid ? "true" : "false", tx.active ? "true" : "false",
    (unsigned long long)tx.loadedUs, (unsigned long)tx.identifier,
    (unsigned long long)tx.queuedUs, (unsigned long)tx.requestId, (unsigned)tx.dlc, (unsigned)tx.source, (unsigned)tx.flags, data)) return false;
  // Additive schema: absence means no originating RX identity was supplied.
  // All origin values are exact decimal strings, including the sequence token.
  if (tx.rxSequence && !canDiagJsonAppendf(json,
      ",\"rxOrigin\":{\"sequence\":\"%lu\",\"observedUs\":\"%llu\",\"dequeuedUs\":\"%llu\"}",
      (unsigned long)tx.rxSequence, (unsigned long long)tx.rxObservedUs,
      (unsigned long long)tx.rxDequeuedUs)) return false;
  return canDiagJsonAppendf(json, "}");
}

static bool canDiagJsonVehicleAge(CanDiagJsonBuf &json, bool valid, uint32_t observedMs,
                                  uint32_t eventMs) {
  return valid ? canDiagJsonAppendf(json, "%lu", (unsigned long)(uint32_t)(eventMs - observedMs)) :
                 canDiagJsonAppendf(json, "null");
}

static bool canDiagJsonVehicle(CanDiagJsonBuf &json, const P4TwaiVehicleContext &vehicle,
                               uint64_t eventUs) {
  if (vehicle.gearValid > 1u || vehicle.apValid > 1u || vehicle.summonValid > 1u ||
      vehicle.summonActive > 1u) return false;
  const uint32_t eventMs = (uint32_t)(eventUs / 1000u);
  return canDiagJsonAppendf(json,
    "{\"publishedMs\":%lu,\"publicationAgeMs\":%lu,\"gearObservedMs\":%lu,"
    "\"apObservedMs\":%lu,\"summonObservedMs\":%lu,\"gear\":%u,\"gearSource\":%u,"
    "\"gearValid\":%s,\"apState\":%u,\"apValid\":%s,\"summonActive\":%s,\"summonValid\":%s,\"gearAgeMs\":",
    (unsigned long)vehicle.publishedMs, (unsigned long)(uint32_t)(eventMs - vehicle.publishedMs),
    (unsigned long)vehicle.gearObservedMs, (unsigned long)vehicle.apObservedMs,
    (unsigned long)vehicle.summonObservedMs, (unsigned)vehicle.gear, (unsigned)vehicle.gearSource,
    vehicle.gearValid ? "true" : "false", (unsigned)vehicle.apState,
    vehicle.apValid ? "true" : "false", vehicle.summonActive ? "true" : "false",
    vehicle.summonValid ? "true" : "false") &&
    canDiagJsonVehicleAge(json, vehicle.gearValid, vehicle.gearObservedMs, eventMs) &&
    canDiagJsonAppendf(json, ",\"apAgeMs\":") &&
    canDiagJsonVehicleAge(json, vehicle.apValid, vehicle.apObservedMs, eventMs) &&
    canDiagJsonAppendf(json, ",\"summonAgeMs\":") &&
    canDiagJsonVehicleAge(json, vehicle.summonValid, vehicle.summonObservedMs, eventMs) &&
    canDiagJsonAppendf(json, "}");
}

static bool canDiagJsonLifecycle(CanDiagJsonBuf &json, const P4TwaiTxLifecycleSnapshot &lifecycle) {
  if (lifecycle.count > P4_TWAI_TX_LIFECYCLE_CAPACITY) return false;
  if (!canDiagJsonAppendf(json,
      "{\"capacity\":%u,\"count\":%lu,\"observed\":%lu,\"overwritten\":%lu,\"events\":[",
      (unsigned)P4_TWAI_TX_LIFECYCLE_CAPACITY, (unsigned long)lifecycle.count,
      (unsigned long)lifecycle.observed, (unsigned long)lifecycle.overwritten)) return false;
  for (uint32_t i = 0; i < lifecycle.count; ++i) {
    const P4TwaiTxLifecycleEvent &event = lifecycle.events[i];
    if ((i && !canDiagJsonAppendf(json, ",")) || !canDiagJsonAppendf(json,
        "{\"observedUs\":\"%llu\",\"seq\":%lu,\"kind\":%u,\"reason\":%u,\"tx\":",
        (unsigned long long)event.observedUs, (unsigned long)event.seq,
        (unsigned)event.kind, (unsigned)event.reason) ||
        !canDiagJsonControllerTx(json, event.tx) || !canDiagJsonAppendf(json, ",\"vehicle\":") ||
        !canDiagJsonVehicle(json, event.vehicle, event.observedUs) || !canDiagJsonAppendf(json, "}")) return false;
  }
  return canDiagJsonAppendf(json, "]}");
}

static bool canDiagJsonDriverEvent(CanDiagJsonBuf &json, const P4TwaiErrorEvent &event) {
  const P4TwaiErrorDecoded decoded = p4TwaiDecodeError(event.ecc);
  return canDiagJsonAppendf(json,
    "{\"observedUs\":\"%llu\",\"seq\":%lu,\"ecc\":%lu,\"status\":%lu,\"tec\":%lu,\"rec\":%lu,"
    "\"halFlags\":%lu,\"type\":%u,\"direction\":%u,\"segment\":%u,\"ackError\":%s,\"tx\":",
    (unsigned long long)event.observedUs, (unsigned long)event.seq,
    (unsigned long)event.ecc, (unsigned long)event.status, (unsigned long)event.tec,
    (unsigned long)event.rec, (unsigned long)event.halFlags, (unsigned)decoded.type,
    (unsigned)decoded.direction, (unsigned)decoded.segment, decoded.ackError ? "true" : "false") &&
    canDiagJsonControllerTx(json, event.tx) && canDiagJsonAppendf(json, ",\"vehicle\":") &&
    canDiagJsonVehicle(json, event.vehicle, event.observedUs) && canDiagJsonAppendf(json, "}");
}

static bool canDiagJsonDriverBus(CanDiagJsonBuf &json, const P4TwaiErrorBusSnapshot &bus, uint8_t physicalBus) {
  if (bus.count > P4_TWAI_DIAG_CAPACITY) return false;
  const char *name = p4CanRoleName(physicalBus);
  const P4CanTimingConfiguration configured = p4CanConfiguredTiming(physicalBus);
  const twai_timing_config_t &timing = configured.timing;
  const uint32_t totalQuanta = 1u + timing.tseg_1 + timing.tseg_2;
  if (!canDiagJsonAppendf(json,
      "{\"physicalBus\":%u,\"canNumber\":%u,\"name\":\"%s\",\"capacity\":%u,\"count\":%lu,"
      "\"observed\":%lu,\"overwritten\":%lu,\"copiedAtUs\":\"%llu\",\"configuredTiming\":{"
      "\"bitrate\":%lu,\"samplePointPermille\":%lu,\"timingQuantaHz\":%lu,"
      "\"timingTseg1\":%lu,\"timingTseg2\":%lu,\"timingSjw\":%lu,\"timingTripleSampling\":%s},\"first\":",
      (unsigned)physicalBus, (unsigned)physicalBus + 1u, name, (unsigned)P4_TWAI_DIAG_CAPACITY,
      (unsigned long)bus.count, (unsigned long)bus.observed, (unsigned long)bus.overwritten,
      (unsigned long long)bus.copiedAtUs, (unsigned long)configured.bitrate,
      (unsigned long)(1000u * (1u + timing.tseg_1) / totalQuanta),
      (unsigned long)timing.quanta_resolution_hz, (unsigned long)timing.tseg_1,
      (unsigned long)timing.tseg_2, (unsigned long)timing.sjw,
      timing.triple_sampling ? "true" : "false")) return false;
  if (bus.hasFirst ? !canDiagJsonDriverEvent(json, bus.first) : !canDiagJsonAppendf(json, "null")) return false;
  if (!canDiagJsonAppendf(json, ",\"last\":")) return false;
  if (bus.hasLast ? !canDiagJsonDriverEvent(json, bus.last) : !canDiagJsonAppendf(json, "null")) return false;
  if (!canDiagJsonAppendf(json, ",\"events\":[")) return false;
  for (uint32_t i = 0; i < bus.count; ++i) {
    if ((i && !canDiagJsonAppendf(json, ",")) || !canDiagJsonDriverEvent(json, bus.events[i])) return false;
  }
  return canDiagJsonAppendf(json, "],\"r79Lifecycle\":") &&
         canDiagJsonLifecycle(json, bus.lifecycle) && canDiagJsonAppendf(json, "}");
}

static bool canDiagJsonRxFrame(CanDiagJsonBuf &json, const P4TwaiRxFrame &frame) {
  if (frame.dlc > 8u || (frame.flags & ~3u)) return false;
  char data[17] = {};
  // RTR carries a requested DLC, never a received payload.
  if (!(frame.flags & 2u)) {
    for (uint8_t i = 0; i < frame.dlc; ++i) snprintf(data + 2u * i, 3, "%02X", frame.data[i]);
  }
  return canDiagJsonAppendf(json,
    "{\"observedUs\":\"%llu\",\"observationOrder\":\"%llu\",\"seq\":%lu,\"identifier\":%lu,\"dlc\":%u,\"flags\":%u,\"dataHex\":\"%s\"}",
    (unsigned long long)frame.observedUs, (unsigned long long)frame.observationOrder,
    (unsigned long)frame.seq, (unsigned long)frame.identifier, (unsigned)frame.dlc, (unsigned)frame.flags, data);
}

static bool canDiagJsonRxCapture(CanDiagJsonBuf &json, const P4TwaiRxCaptureSnapshot &capture) {
  if (capture.enabled > 1u || capture.physicalBus != 1u || capture.count > P4_TWAI_RX_WINDOW_CAPACITY) return false;
  if (!canDiagJsonAppendf(json,
    "{\"version\":%u,\"enabled\":%s,\"physicalBus\":%u,\"controllerSession\":%lu,\"capacity\":%u,\"preCapacity\":%u,\"postCapacity\":%u,\"postTimeoutUs\":%u,"
    "\"count\":%lu,\"observed\":%lu,\"overwritten\":%lu,\"rxObserved\":%lu,\"invalidDlc\":%lu,\"windows\":[",
    (unsigned)P4_TWAI_RX_CAPTURE_VERSION, capture.enabled ? "true" : "false", (unsigned)capture.physicalBus,
    (unsigned long)capture.controllerSession, (unsigned)P4_TWAI_RX_WINDOW_CAPACITY,
    (unsigned)P4_TWAI_RX_PRE_CAPACITY, (unsigned)P4_TWAI_RX_POST_CAPACITY, (unsigned)P4_TWAI_RX_POST_TIMEOUT_US,
    (unsigned long)capture.count, (unsigned long)capture.observed, (unsigned long)capture.overwritten,
    (unsigned long)capture.rxObserved, (unsigned long)capture.invalidDlc)) return false;
  for (uint32_t i = 0; i < capture.count; ++i) {
    const P4TwaiRxWindow &window = capture.windows[i];
    if (window.preCount > P4_TWAI_RX_PRE_CAPACITY || window.postCount > P4_TWAI_RX_POST_CAPACITY ||
        window.status < P4_TWAI_RX_COLLECTING || window.status > P4_TWAI_RX_RECONFIGURED) return false;
    if ((i && !canDiagJsonAppendf(json, ",")) || !canDiagJsonAppendf(json,
      "{\"seq\":%lu,\"controllerSession\":%lu,\"firstErrorSeq\":%lu,\"lastErrorSeq\":%lu,\"errorCount\":%lu,"
      "\"firstErrorUs\":\"%llu\",\"lastErrorUs\":\"%llu\",\"firstErrorOrder\":\"%llu\",\"lastErrorOrder\":\"%llu\","
      "\"deadlineUs\":\"%llu\",\"closedUs\":\"%llu\",\"status\":%u,\"preCount\":%u,\"postCount\":%u,\"postPartial\":%s,\"pre\":[",
      (unsigned long)window.seq, (unsigned long)window.controllerSession, (unsigned long)window.firstErrorSeq,
      (unsigned long)window.lastErrorSeq, (unsigned long)window.errorCount,
      (unsigned long long)window.firstErrorUs, (unsigned long long)window.lastErrorUs,
      (unsigned long long)window.firstErrorOrder, (unsigned long long)window.lastErrorOrder,
      (unsigned long long)window.deadlineUs, (unsigned long long)window.closedUs,
      (unsigned)window.status, (unsigned)window.preCount, (unsigned)window.postCount,
      window.postCount < P4_TWAI_RX_POST_CAPACITY ? "true" : "false")) return false;
    for (uint8_t n = 0; n < window.preCount; ++n) {
      if ((n && !canDiagJsonAppendf(json, ",")) || !canDiagJsonRxFrame(json, window.pre[n])) return false;
    }
    if (!canDiagJsonAppendf(json, "],\"post\":[")) return false;
    for (uint8_t n = 0; n < window.postCount; ++n) {
      if ((n && !canDiagJsonAppendf(json, ",")) || !canDiagJsonRxFrame(json, window.post[n])) return false;
    }
    if (!canDiagJsonAppendf(json, "]}")) return false;
  }
  return canDiagJsonAppendf(json, "]}");
}

static bool canDiagJsonReinitializations(CanDiagJsonBuf &json, const CanDiag::Snapshot &snapshot) {
  if (snapshot.reinitCount > CanDiag::REINIT_CAPACITY) return false;
  if (!canDiagJsonAppendf(json,
    "{\"capacity\":%lu,\"count\":%lu,\"observed\":%lu,\"overwritten\":%lu,\"events\":[",
    (unsigned long)CanDiag::REINIT_CAPACITY, (unsigned long)snapshot.reinitCount,
    (unsigned long)snapshot.reinitObserved, (unsigned long)snapshot.reinitOverwritten)) return false;
  for (uint32_t i = 0; i < snapshot.reinitCount; ++i) {
    const CanDiag::ReinitEvent &event = snapshot.reinitEvents[i];
    if ((event.statusValidMask & ~7u) || event.phase < 1u || event.phase > 3u) return false;
    if ((i && !canDiagJsonAppendf(json, ",")) || !canDiagJsonAppendf(json,
      "{\"observedUs\":\"%llu\",\"seq\":%lu,\"requestId\":%lu,\"reason\":%u,\"diagnosticReason\":%u,\"phase\":%u,\"statusValidMask\":%u,\"buses\":[",
      (unsigned long long)event.observedUs, (unsigned long)event.seq, (unsigned long)event.requestId,
      (unsigned)event.reason, (unsigned)event.diagnosticReason, (unsigned)event.phase, (unsigned)event.statusValidMask)) return false;
    for (uint8_t bus = 0; bus < CanDiag::BUS_COUNT; ++bus) {
      if (!canDiagJsonAppendf(json,
        "%s{\"physicalBus\":%u,\"controllerEpoch\":%lu,\"busErrors\":%lu,\"statusObservedUs\":\"%llu\",\"statusValid\":%s}",
        bus ? "," : "", (unsigned)bus, (unsigned long)event.controllerEpoch[bus], (unsigned long)event.busErrors[bus],
        (unsigned long long)event.statusObservedUs[bus], event.statusValidMask & (1u << bus) ? "true" : "false")) return false;
    }
    if (!canDiagJsonAppendf(json, "]}")) return false;
  }
  return canDiagJsonAppendf(json, "]}");
}

static bool canDiagJsonDriverCapture(CanDiagJsonBuf &json, const P4TwaiErrorSnapshot &snapshot) {
  if (!canDiagJsonAppendf(json,
      "{\"bootId\":%lu,\"captureBeginUs\":\"%llu\",\"capturedUs\":\"%llu\",\"consistent\":true,\"invalidBus\":%lu,",
      (unsigned long)snapshot.bootId, (unsigned long long)snapshot.captureBeginUs,
      (unsigned long long)snapshot.capturedUs, (unsigned long)snapshot.invalidBus)) return false;
  static const char metadata[] =
      "\"contextVersion\":1,"
      "\"capabilities\":{\"rawEcc\":true,\"type\":true,\"direction\":true,\"segment\":true,"
      "\"failedRxIdentifier\":false,\"physicalCause\":false,\"wireTimestamps\":false,\"controllerLoadedTx\":true,\"vehicleContext\":true,\"r79Lifecycle\":true,\"bodyRxPrePost\":true},"
      "\"semantics\":{\"capturePoint\":\"existing TWAI HAL error-capture read in the ISR; ecc preserves the full raw 32-bit register value\","
      "\"snapshotConsistency\":\"same boot as the general journal; independently timed coherent bounded capture interval [captureBeginUs,capturedUs], per-bus copiedAtUs; not an atomic instant across sources\","
      "\"timeSource\":\"ISR software observation in microseconds, not wire timestamps; uint64 values are decimal strings\","
      "\"configuredTiming\":\"configuration supplied to driver; not register readback or measured waveform; mode/init status determines operation; samplePointPermille=1000*(1+TSEG1)/(1+TSEG1+TSEG2)\","
      "\"halFlags\":\"raw HAL state_flags, not driver interrupt event bits\","
      "\"interrupts\":\"error interrupts may be coalesced; one captured record is not guaranteed per wire error\","
      "\"classification\":\"type/direction/segment are ECC bit fields; ACK error only for OTHER plus ACK_SLOT; CRC segment does not classify a CRC error; unknown codes retain raw evidence; no failed RX ID or physical cause guarantee\","
      "\"journalLifetime\":\"RAM only, current boot; reboot clears evidence, Reset Stats retains it, export is read-only\","
      "\"storedEvents\":\"error interrupts only; routine RX/TX/status events are not stored in this dedicated ring\","
      "\"controllerTx\":\"tx is controller-loaded identity, not latest enqueue; loadedUs is software controller load, not wire start; active=false preserves historical identity and must not be treated as a failed TX ID; RX error identifier remains unknown; active TX beside RX ECC does not imply causation; ordinary source is UNKNOWN\","
      "\"rxOrigin\":\"optional tx.rxOrigin only when RX sequence is nonzero; sequence, observedUs and dequeuedUs are exact decimal strings; sequence is a per-controller nonzero wrapping RX token; observedUs is native FIFO software observation, dequeuedUs is application receive dequeue, neither is a physical wire timestamp; queuedUs is admission, loadedUs is controller load, completed event observedUs is completion observation; retained across lifecycle and ECC contexts; absent for ordinary TX or origin unavailable\","
      "\"vehicleContext\":\"latest task-published raw state copied at ECC/lifecycle observation, not simultaneous physical measurement; validity is diagnostic publication-time validity, not proof of current wire state; so inspect publication and signal ages for staleness; invalid signal ages are null; timestamps/ages are uint32 milliseconds with modulo-2^32 subtraction, ambiguous beyond one wrap; an all-zero unpublished context has all valid flags false\","
      "\"r79Lifecycle\":\"separate bounded R79-only ring; queued/loaded/completed/cancelled record software observations; completed SUCCESS means controller TX completion, not ECU acceptance; requestId plus queuedUs links one R79 request across admission/load/cancel/completion and ECC TX context; requestId is per-controller nonzero wrapping token, ordinary token/time are zero; loadedUs is actual load observation; queued/cancelled-before-load have valid=false and loadedUs=0; overwritten discloses lost rows, no one-to-one lifecycle completeness guarantee\","
      "\"rxCapture\":\"bounded successful RX frames around BODY errors on physical bus 1 when enabled for YL; pre/post means ISR software observation order relative to first error, not wire order or wire timestamps; FIFO backlog after ECC may have arrived before it; failed RX identifier and damaged payload remain unknown; repeated errors while collecting share a window with first/last error sequence and order; no causation claim\","
      "\"rxWindowLifetime\":\"RAM only, retained across Reset Stats and controller reconfiguration; controllerSession separates installations and clears live prehistory; reconfiguration closes partial windows; postPartial means fewer than postCapacity observed frames; COLLECTING may be incomplete at export, EXPIRED reached deadline, RECONFIGURED ended early; overwritten counts lost oldest windows, not lost wire frames; uint64 observationOrder is software hook order, decimal string\","
      "\"counters\":\"observed, overwritten and seq saturate at uint32 max; events remain oldest to newest\",\"autoPersistence\":false},"
      "\"codebook\":{\"txSources\":{\"UNKNOWN\":0,\"R79_UNKNOWN\":1,\"R79_IMMEDIATE\":2,\"R79_PERIODIC\":3},"
      "\"gearSources\":{\"NONE\":0,\"CAN_0x118\":1,\"CAN_0x186\":2},"
      "\"rxWindowStatuses\":{\"COLLECTING\":1,\"COMPLETE\":2,\"EXPIRED\":3,\"RECONFIGURED\":4},"
      "\"rxFlags\":{\"EXT\":1,\"RTR\":2},"
      "\"txFlags\":{\"EXT\":1,\"RTR\":2},"
      "\"lifecycleKinds\":{\"QUEUED\":1,\"LOADED\":2,\"COMPLETED\":3,\"CANCELLED\":4},"
      "\"lifecycleReasons\":{\"NONE\":0,\"SUCCESS\":1,\"FAILED\":2,\"GENERATION\":3,\"CANCEL_GENERATION\":4,\"HOLD\":5,\"DEADLINE\":6,\"BUS_OFF\":7,\"STOP\":8,\"RECOVERY\":9,\"UNINSTALL\":10,\"QUEUE_CLEAR\":11,\"START\":12,\"REPLACED\":13,\"RX_BOUNDARY\":14,\"RX_PENDING\":15},"
      "\"types\":{";
  if (!canDiagJsonAppend(json, metadata, sizeof(metadata) - 1u)) return false;
  for (uint8_t code = 0; code < 4u; ++code) {
    if (!canDiagJsonAppendf(json, "%s\"%u\":\"%s\"", code ? "," : "", (unsigned)code,
                           p4TwaiErrorTypeLabel(code))) return false;
  }
  if (!canDiagJsonAppendf(json, "},\"directions\":{")) return false;
  for (uint8_t code = 0; code < 2u; ++code) {
    if (!canDiagJsonAppendf(json, "%s\"%u\":\"%s\"", code ? "," : "", (unsigned)code,
                           p4TwaiErrorDirectionLabel(code))) return false;
  }
  if (!canDiagJsonAppendf(json, "},\"segments\":{")) return false;
  for (uint8_t code = 0; code < 32u; ++code) {
    if (!canDiagJsonAppendf(json, "%s\"%u\":\"%s\"", code ? "," : "", (unsigned)code,
                           p4TwaiErrorSegmentLabel(code))) return false;
  }
  if (!canDiagJsonAppendf(json, "}},\"buses\":[")) return false;
  for (uint8_t bus = 0; bus < P4_TWAI_DIAG_BUS_COUNT; ++bus) {
    if ((bus && !canDiagJsonAppendf(json, ",")) || !canDiagJsonDriverBus(json, snapshot.buses[bus], bus)) return false;
  }
  return canDiagJsonAppendf(json, "],\"rxCapture\":") &&
         canDiagJsonRxCapture(json, snapshot.rxCapture) && canDiagJsonAppendf(json, "}");
}

static bool canDiagJsonSerialize(CanDiagJsonBuf &json, const CanDiag::Snapshot &snapshot,
                                 const P4TwaiErrorSnapshot &driverSnapshot) {
  if (!snapshot.consistent || !driverSnapshot.consistent || snapshot.bootId != driverSnapshot.bootId ||
      snapshot.flashCount > CAN_ERROR_JSON_RING_CAPACITY ||
      !json.reserve(CAN_ERROR_JSON_MAX_BYTES)) return false;
  if (!canDiagJsonAppendf(json,
      "{\"schemaVersion\":1,\"firmware\":\"%s\",\"bootId\":%lu,\"captureBeginUs\":\"%llu\",\"capturedUs\":\"%llu\",\"consistent\":true,",
      FW_VERSION, (unsigned long)snapshot.bootId, (unsigned long long)snapshot.captureBeginUs,
      (unsigned long long)snapshot.capturedUs)) return false;
  static const char semantics[] =
      "\"semantics\":{\"timestampUnit\":\"microseconds\",\"uint64Encoding\":\"decimal strings\","
      "\"timeSource\":\"CPU software observation, not wire timestamps\",\"snapshotConsistency\":\"retained events structurally coherent over bounded capture interval [captureBeginUs,capturedUs]; live RX/TX/service context copied per bus at copiedAtUs, not an atomic instant\","
      "\"txResult\":\"driver queue acceptance or rejection, not wire completion or ECU acceptance; result is null while resultPending\",\"txResultAttribution\":\"callId matches completion to submission; unmatchedTxResults counts results superseded by a newer TX observation\",\"txTiming\":\"observedUs is submission observation; resultDelayUs is result observation delay, saturated at uint32 max\",\"txIdEncoding\":\"low 29 bits identifier; bit31 extended, bit30 RTR\","
      "\"alerts\":\"coalesced driver bits, not one alert per frame or ACK/CRC/Bit classification\","
      "\"journalLifetime\":\"RAM only, current boot; cleared by reboot, retained across Reset Stats; export does not clear evidence\","
      "\"counterLifetime\":\"driver install/reset epoch; epoch change establishes a fresh baseline\","
      "\"serviceTiming\":\"task observations; SERVICE_GAP records gaps >=50000 us, including recovery and maintenance; correlation does not prove cause\","
      "\"flashScope\":\"application-owned NVS operations only; SDK-internal BLE/flash is not observed\",\"autoPersistence\":false,\"ageEncoding\":\"uint32 microsecond ages saturate at 4294967295\",\"flashHistory\":\"completed aggregate windows; nested operations share an overlapped window\"},"
      "\"reinitializationSemantics\":\"bounded hard-reinit BEGIN/SUCCESS/FAILED task observations in current boot; requestId joins attempt phases, missing phases may be overwritten; retained across Reset Stats; per-bus busErrors/controllerEpoch/statusObservedUs are cached diagnostics, not simultaneous hardware readback; invalid cached status is explicit in statusValidMask\","
      "\"reinitializationCodebook\":{\"phases\":{\"BEGIN\":1,\"SUCCESS\":2,\"FAILED\":3},\"reasons\":{\"NONE\":0,\"ACQUIRE\":1,\"STALE\":2,\"MANUAL\":3},"
      "\"diagnosticReasons\":{\"NONE\":0,\"TWAI_BUS_OFF\":1,\"TWAI_RECOVERY_FAIL\":2,\"TWAI_STOPPED\":3,\"TWAI_RESTART_FAIL\":4,\"ONE_BUS_STALE\":5,\"WAKE_ACQUIRE_TIMEOUT\":6,\"COLD_ACQUIRE_TIMEOUT\":7,\"TASK_HEARTBEAT_TIMEOUT\":8,\"MANUAL\":9,\"NATIVE_A_REINIT_FAIL\":10}},"
      "\"controllerStates\":{\"STOPPED\":0,\"RUNNING\":1,\"BUS_OFF\":2,\"RECOVERING\":3},"
      "\"flashFlags\":{\"VALID\":1,\"OVERLAPPED\":2},";
  if (!canDiagJsonAppend(json, semantics, sizeof(semantics) - 1u) ||
      !canDiagJsonAppendf(json,
        "\"reasonBits\":{\"BASELINE\":%lu,\"PERIODIC\":%lu,\"STATUS_CHANGE\":%lu,\"COUNTER_CHANGE\":%lu,\"ALERT\":%lu,"
        "\"COUNTER_RESET\":%lu,\"CONTROLLER_EPOCH\":%lu,\"RECOVERY_START\":%lu,\"RECOVERY_ACCEPTED\":%lu,"
        "\"RECOVERY_FAILURE\":%lu,\"RECOVERY_RUNNING\":%lu,\"BUS_OFF_ALERT\":%lu,\"SERVICE_GAP\":%lu},",
        (unsigned long)CanDiag::BASELINE, (unsigned long)CanDiag::PERIODIC,
        (unsigned long)CanDiag::STATUS_CHANGE, (unsigned long)CanDiag::COUNTER_CHANGE,
        (unsigned long)CanDiag::ALERT, (unsigned long)CanDiag::COUNTER_RESET,
        (unsigned long)CanDiag::CONTROLLER_EPOCH, (unsigned long)CanDiag::RECOVERY_START,
        (unsigned long)CanDiag::RECOVERY_ACCEPTED, (unsigned long)CanDiag::RECOVERY_FAILURE,
        (unsigned long)CanDiag::RECOVERY_RUNNING, (unsigned long)CanDiag::BUS_OFF_ALERT,
        (unsigned long)CanDiag::SERVICE_GAP)) return false;
  static const char contextSources[] =
      "\"txSources\":{\"FEATURE_UNSPECIFIED\":0,\"AUTO_BLINKER\":1,\"S3XY_BUTTON\":2,\"DRIVER_WINDOW_LAB\":3,"
      "\"TLSSC\":4,\"TLSSC_CLEAR\":5,\"R79\":6,\"R79_REINJECT\":7,\"DMS\":8,\"DISPLAY\":9},"
      "\"appNvsSources\":{\"SETTINGS\":1,\"BLE_REGISTRY\":2,\"PREHEAT\":3,\"BUS_OFF_EVIDENCE\":4,"
      "\"WEB_RESET_NETWORK\":5,\"USB\":6,\"CONTINUOUS_AP\":7,\"CHECKED_BLOB\":8},\"flashCurrent\":";
  if (!canDiagJsonAppend(json, contextSources, sizeof(contextSources) - 1u)) return false;
  if (!canDiagJsonFlash(json, snapshot.flashCurrent) || !canDiagJsonAppendf(json, ",\"flashLast\":") ||
      !canDiagJsonFlash(json, snapshot.flashLast) || !canDiagJsonAppendf(json,
      ",\"flashHistory\":{\"capacity\":%lu,\"count\":%lu,\"observed\":%lu,\"overwritten\":%lu,\"windows\":[",
      (unsigned long)CAN_ERROR_JSON_RING_CAPACITY, (unsigned long)snapshot.flashCount,
      (unsigned long)snapshot.flashObserved, (unsigned long)snapshot.flashOverwritten)) return false;
  for (uint32_t i = 0; i < snapshot.flashCount; ++i) {
    if ((i && !canDiagJsonAppendf(json, ",")) || !canDiagJsonFlash(json, snapshot.flashWindows[i])) return false;
  }
  if (!canDiagJsonAppendf(json, "]},\"buses\":[")) return false;
  for (uint8_t bus = 0; bus < 3u; ++bus) {
    if ((bus && !canDiagJsonAppendf(json, ",")) || !canDiagJsonBus(json, snapshot.buses[bus], bus)) return false;
  }
  return canDiagJsonAppendf(json, "],\"driverErrorCapture\":") &&
         canDiagJsonDriverCapture(json, driverSnapshot) && canDiagJsonAppendf(json, ",\"reinitializations\":") &&
         canDiagJsonReinitializations(json, snapshot) && canDiagJsonAppendf(json, "}");
}

static void httpCanErrorsJson() {
  if (httpLowHeapGuard()) return;
  CanDiagExportSnapshot<CanDiag::Snapshot> snapshot;
  CanDiagExportSnapshot<P4TwaiErrorSnapshot> driverSnapshot;
  CanDiagJsonBuf json;
  if (!snapshot.value || !driverSnapshot.value || !canDiagSnapshot(*snapshot.value) ||
      !p4TwaiDiagSnapshot(driverSnapshot.value) ||
      !canDiagJsonSerialize(json, *snapshot.value, *driverSnapshot.value)) {
    server.send(503, "application/json", "{\"ok\":false,\"error\":\"CAN error JSON preparation failed\"}");
    return;
  }
  struct LargeTxGuard {
    LargeTxGuard() { p4WifiLargeTxActive = true; }
    ~LargeTxGuard() { p4WifiLargeTxActive = false; }
  } txGuard;
  server.sendHeader("Content-Disposition", "attachment; filename=P4-CAN_CAN_ERRORS.json");
  server.sendHeader("Cache-Control", "no-store");
  server.setContentLength(json.length());
  server.send(200, "application/json", "");
  // 2KB 分片写出并让出调度 + 喂狗，防止 200~416KB 大包被看门狗掐断或拖垮 LwIP/SDIO
  size_t off = 0;
  const size_t total = json.length();
  while (off < total) {
    if (!server.client().connected() || otaInProgress) break;
    size_t chunk = total - off;
    if (chunk > 2048u) chunk = 2048u;
    server.sendContent(json.data + off, chunk);
    off += chunk;
    webBeat++;
    if (off < total) vTaskDelay(pdMS_TO_TICKS(2));
  }
}
// End CAN error JSON export.

static const char *canTxTraceSourceName(uint8_t source) {
  if (source == CAN_TX_TRACE_SOURCE_AUTO_BLINKER) return "AUTO_BLINKER";
  if (source == CAN_TX_TRACE_SOURCE_S3XY_BUTTON) return "S3XY_BUTTON";
  if (source == CAN_TX_TRACE_SOURCE_DRIVER_WINDOW_LAB) return "DRIVER_WINDOW_LAB";
  return nullptr;
}

static void canTxTraceRawHex(const uint8_t *data, uint8_t dlc,
                             char *out, size_t outLen) {
  formatHexBytesPure(data, dlc < 8u ? dlc : 8u, out, outLen);
}

static const char *canATxTraceSourceName(uint8_t source, uint16_t id) {
  const char *tagged = canTxTraceSourceName(source);
  if (tagged) return tagged;
  if (id == (uint16_t)(nagCfg.targetId & 0x7FFU)) return "NAG";
  switch (id) {
    case 0x293: return "AUTO_LANE_CHANGE_ENABLE";
    case 0x334: return "PEDAL_MAP";
    case 0x249: return "AUTO_BLINKER_STALK";
    case 0x3C2: return "AUTO_BLINKER_STALKLESS";
    default: return "OTHER";
  }
}

static const char *canATxGateReasonName(uint8_t reason) {
  return reason == NATIVE_A_TX_OK ? "OK" : nagTxBlockReasonName(reason);
}

// Both frozen trace routes contain at most 64 rows. Assemble before success
// headers so a slow/failed peer cannot cause one write retry loop per CSV row.
// This bounds construction memory; the standard WebServer send may still wait
// on a slow network peer and is not an end-to-end transport deadline.
static constexpr size_t CAN_TX_TRACE_CSV_MAX_BYTES = 512u + 64u * 320u;
static bool canTxTraceCsvAppend(String &csv, const char *line, int length,
                                size_t capacity) {
  if (!line || length < 0 || (size_t)length >= capacity) return false;
  const size_t bytes = (size_t)length;
  if (csv.length() > CAN_TX_TRACE_CSV_MAX_BYTES ||
      bytes > CAN_TX_TRACE_CSV_MAX_BYTES - csv.length()) return false;
  return csv.concat(line, (unsigned int)bytes);
}
static void canTxTraceCsvUnavailable() {
  server.send(503, "application/json", "{\"ok\":false,\"error\":\"TX CSV preparation failed\"}");
}

static void httpCanATxTraceCsv() {
  CanATxTraceEntry entries[CAN_A_TX_TRACE_CAPACITY] = {};
  uint8_t count = 0;
  uint32_t frozenMs = 0;
  uint32_t busOffOrdinal = 0;
  CanABusOffSnapshot snap = {};
  portENTER_CRITICAL(&canATxTraceMux);
  count = canATxTraceFrozenCount;
  frozenMs = canATxTraceFrozenMs;
  busOffOrdinal = canATxTraceFrozenBusOffOrdinal;
  snap = canALastBusOffSnapshot;
  if (count > CAN_A_TX_TRACE_CAPACITY) count = CAN_A_TX_TRACE_CAPACITY;
  memcpy(entries, canATxTraceFrozen, sizeof(CanATxTraceEntry) * count);
  portEXIT_CRITICAL(&canATxTraceMux);

  String csv;
  if (!csv.reserve(CAN_TX_TRACE_CSV_MAX_BYTES)) { canTxTraceCsvUnavailable(); return; }
  char line[384];
  int written = snprintf(line, sizeof(line),
           "#record_boot,%s\n#persist_state,%s\n#persist_error,%s\n#bus_off_ordinal,%lu\n#event_uptime_ms,%lu\n#entry_count,%u\n#snapshot_controllerState,0x%02X\n#snapshot_tx_fail_seq,%u\n#snapshot_rx_age_ms,%lu\n",
           canBusOffRecordBootName(CAN_BUS_OFF_BUS_A_PURE),
           canBusOffPersistStateName(CAN_BUS_OFF_BUS_A_PURE),
           canBusOffPersistErrorName(CAN_BUS_OFF_BUS_A_PURE),
           (unsigned long)busOffOrdinal, (unsigned long)frozenMs, (unsigned)count,
           (unsigned)snap.controllerState, (unsigned)snap.txFailConsecutive, (unsigned long)snap.rxAgeMs);
  if (!canTxTraceCsvAppend(csv, line, written, sizeof(line))) { canTxTraceCsvUnavailable(); return; }
  static const char columns[] = "seq,relative_ms,uptime_ms,id,source,dlc,nativeA_result,result_name,gate_reason,raw\n";
  if (!canTxTraceCsvAppend(csv, columns, sizeof(columns) - 1, sizeof(columns))) { canTxTraceCsvUnavailable(); return; }
  for (uint8_t i = 0; i < count; i++) {
    const CanATxTraceEntry &e = entries[i];
    char raw[32] = {};
    canTxTraceRawHex(e.data, e.dlc, raw, sizeof(raw));
    const int32_t rel = frozenMs ? (int32_t)(e.capturedMs - frozenMs) : 0;
    const char *resultName = e.result == (int32_t)ESP_OK ? "OK" : "ERROR";
    written = snprintf(line, sizeof(line), "%lu,%ld,%lu,0x%03X,%s,%u,%ld,%s,%s,%s\n",
             (unsigned long)e.seq, (long)rel, (unsigned long)e.capturedMs,
             (unsigned)e.id, canATxTraceSourceName(e.source, e.id), (unsigned)e.dlc,
             (long)e.result, resultName, canATxGateReasonName(e.reason), raw);
    if (!canTxTraceCsvAppend(csv, line, written, sizeof(line))) { canTxTraceCsvUnavailable(); return; }
  }
  server.sendHeader("Content-Disposition", "attachment; filename=P4-CAN_CANA_TX_TRACE.csv");
  server.setContentLength(csv.length());
  server.send(200, "text/csv", csv);
}

static const char *canBTxTraceSourceName(uint8_t source, uint16_t id) {
  const char *tagged = canTxTraceSourceName(source);
  if (tagged) return tagged;
  switch (id) {
    case 0x293: return "AUTO_LANE_CHANGE_ENABLE";
    case 0x249: return "AUTO_BLINKER";
    case 0x334: return "PEDAL_MAP";
    case 0x3F8: return "DRIVER_ASSIST_OVERLAY";
    case 0x3FD: return "R79_SUMMON_TLSSC";
    default: return "OTHER";
  }
}

static void httpCanBTxTraceCsv() {
  CanBTxTraceEntry entries[CAN_B_TX_TRACE_CAPACITY] = {};
  uint8_t count = 0;
  uint32_t frozenMs = 0;
  uint32_t busOffOrdinal = 0;
  portENTER_CRITICAL(&canBTxTraceMux);
  count = canBTxTraceFrozenCount;
  frozenMs = canBTxTraceFrozenMs;
  busOffOrdinal = canBTxTraceFrozenBusOffOrdinal;
  if (count > CAN_B_TX_TRACE_CAPACITY) count = CAN_B_TX_TRACE_CAPACITY;
  memcpy(entries, canBTxTraceFrozen, sizeof(CanBTxTraceEntry) * count);
  portEXIT_CRITICAL(&canBTxTraceMux);

  String csv;
  if (!csv.reserve(CAN_TX_TRACE_CSV_MAX_BYTES)) { canTxTraceCsvUnavailable(); return; }
  char line[320];
  int written = snprintf(line, sizeof(line), "#record_boot,%s\n#persist_state,%s\n#persist_error,%s\n#bus_off_ordinal,%lu\n#event_uptime_ms,%lu\n#entry_count,%u\n",
           canBusOffRecordBootName(CAN_BUS_OFF_BUS_B_PURE),
           canBusOffPersistStateName(CAN_BUS_OFF_BUS_B_PURE),
           canBusOffPersistErrorName(CAN_BUS_OFF_BUS_B_PURE),
           (unsigned long)busOffOrdinal, (unsigned long)frozenMs, (unsigned)count);
  if (!canTxTraceCsvAppend(csv, line, written, sizeof(line))) { canTxTraceCsvUnavailable(); return; }
  static const char columns[] = "seq,relative_ms,uptime_ms,id,source,dlc,result,result_name,raw\n";
  if (!canTxTraceCsvAppend(csv, columns, sizeof(columns) - 1, sizeof(columns))) { canTxTraceCsvUnavailable(); return; }
  for (uint8_t i = 0; i < count; i++) {
    const CanBTxTraceEntry &e = entries[i];
    char raw[32] = {};
    canTxTraceRawHex(e.data, e.dlc, raw, sizeof(raw));
    const int32_t rel = frozenMs ? (int32_t)(e.capturedMs - frozenMs) : 0;
    written = snprintf(line, sizeof(line), "%lu,%ld,%lu,0x%03X,%s,%u,%ld,%s,%s\n",
             (unsigned long)e.seq, (long)rel, (unsigned long)e.capturedMs,
             (unsigned)e.id, canBTxTraceSourceName(e.source, e.id), (unsigned)e.dlc,
             (long)e.result, esp_err_to_name((esp_err_t)e.result), raw);
    if (!canTxTraceCsvAppend(csv, line, written, sizeof(line))) { canTxTraceCsvUnavailable(); return; }
  }
  server.sendHeader("Content-Disposition", "attachment; filename=P4-CAN_CANB_TX_TRACE.csv");
  server.setContentLength(csv.length());
  server.send(200, "text/csv", csv);
}




// ─── Wi-Fi access-point configuration ────────────────────────
static String wifiApActiveSsid;
static String wifiApActivePassword;

static void wifiApBuildDefaultSsid(String &ssid) {
  uint8_t mac[6] = {0};
  WiFi.softAPmacAddress(mac);
  char buf[24];
  snprintf(buf, sizeof(buf), "P4-CAN-%02X%02X", mac[4], mac[5]);
  ssid = buf;
}

static bool wifiApTextHasControl(const String &v) {
  for (size_t i = 0; i < v.length(); i++) {
    const uint8_t c = (uint8_t)v[i];
    if (c < 0x20 || c == 0x7F) return true;
  }
  return false;
}

static bool wifiApConfigValid(const String &ssid, const String &password, String *error = nullptr) {
  if (ssid.length() < 1 || ssid.length() > 32) {
    if (error) *error = "SSID must be 1-32 bytes";
    return false;
  }
  if (password.length() < 8 || password.length() > 63) {
    if (error) *error = "password must be 8-63 bytes";
    return false;
  }
  if (wifiApTextHasControl(ssid) || wifiApTextHasControl(password)) {
    if (error) *error = "SSID/password contain control characters";
    return false;
  }
  return true;
}

static void wifiApLoadConfig(String &ssid, String &password) {
  wifiApBuildDefaultSsid(ssid);
  password = "12345678";
  Preferences p;
  if (p.begin("wifiap", true)) {
    const String storedSsid = p.getString("ssid", "");
    const String storedPass = p.getString("pass", "");
    p.end();
    String ignored;
    if (wifiApConfigValid(storedSsid, storedPass, &ignored)) {
      ssid = storedSsid;
      password = storedPass;
    }
  }
}

static bool wifiApPersistConfig(const String &ssid, const String &password) {
  Preferences p;
  if (!p.begin("wifiap", false)) return false;
  const size_t a = P4_CAN_DIAG_NVS_WRITE(5, p.putString("ssid", ssid));
  const size_t b = P4_CAN_DIAG_NVS_WRITE(5, p.putString("pass", password));
  p.end();
  return a > 0 && b > 0;
}

static bool wifiApStartOnce(const String &ssid, const String &password) {
  for (uint8_t attempt = 0; attempt < 3; attempt++) {
    if (p4NetworkStartAp(ssid.c_str(), password.c_str())) {
      wifiApActiveSsid = ssid;
      wifiApActivePassword = password;
      return true;
    }
    P4CAN_SERIAL_PRINTF("WiFi: AP start failed for SSID=%s attempt=%u/3\n",
                  ssid.c_str(), (unsigned)(attempt + 1));
    vTaskDelay(pdMS_TO_TICKS(500));
  }
  return false;
}

static bool wifiApActivate(const String &requestedSsid, const String &requestedPassword, bool allowFallback) {
  if (!p4NetworkBeginWifi()) return false;
  if (wifiApStartOnce(requestedSsid, requestedPassword)) return true;
  if (!allowFallback || p4NetworkPhase != P4_NET_AP_FAILED) return false;

  String fallbackSsid;
  wifiApBuildDefaultSsid(fallbackSsid);
  const String fallbackPassword = "12345678";
  P4CAN_SERIAL_PRINTLN("WiFi: custom AP failed; restoring fail-safe default AP");
  if (!wifiApStartOnce(fallbackSsid, fallbackPassword)) return false;
  // A transient connection failure must not overwrite saved credentials.
  return true;
}

static bool wifiApWakeFromSleep() {
  String ssid = wifiApActiveSsid;
  String password = wifiApActivePassword;
  if (!ssid.length() || !password.length()) wifiApLoadConfig(ssid, password);
  return wifiApActivate(ssid, password, true);
}

// Called from setup before the web/BLE/USB writer tasks are launched. These
// boot messages therefore cannot interleave with the USB CAN capture protocol.
static void wifiApBootStart() {
  // 先读中继与域名过滤配置：p4NetworkBeginWifi() 要根据它决定起 AP 还是 AP+STA。
  p4DnsFilterLoad();
  p4UpLoad();
#ifdef P4CAN_HOSTED_C5
  Serial.println("[P4-CAN WiFi] Starting ESP-Hosted C5...");
#else
  Serial.println("[P4-CAN WiFi] Starting ESP-Hosted C6...");
#endif
  bool ready = p4NetworkBeginWifi();
  if (ready) {
    Serial.printf("[P4-CAN WiFi] Hosted host %lu.%lu.%lu / Slave %lu.%lu.%lu\n",
        (unsigned long)p4NetworkHostVersion[0], (unsigned long)p4NetworkHostVersion[1],
        (unsigned long)p4NetworkHostVersion[2], (unsigned long)p4NetworkSlaveVersion[0],
        (unsigned long)p4NetworkSlaveVersion[1], (unsigned long)p4NetworkSlaveVersion[2]);
    const bool canDeferAp = !vehicleProfileSetupMode && !vehicleProfileNvsError &&
                            p4CanGpioValid && (uWifiBootDelaySec > 0u);
    if (canDeferAp) {
      uWifiBootDeferred = true;
      Serial.printf("[P4-CAN WiFi] AP deferred %us (BLE ready immediately; BLE wake supported)\n",
                    (unsigned)uWifiBootDelaySec);
    } else {
      String ssid, password;
      wifiApLoadConfig(ssid, password);
      ready = wifiApActivate(ssid, password, true);
    }
  }
  p4DnsProxyStartTask();
  if (uWifiBootDeferred) {
    Serial.println("[P4-CAN WiFi] Hosted ready; AP will auto-start after boot delay");
  } else if (ready) {
    Serial.printf("[P4-CAN WiFi] AP %s / http://%s\n",
                  wifiApActiveSsid.c_str(), WiFi.softAPIP().toString().c_str());
  } else {
    Serial.printf("[P4-CAN WiFi] %s; web task will retry, BLE waits for Hosted\n", p4NetworkPhaseName());
  }
}

static String wifiApJsonEscape(const String &in) {
  return escapedTextArduino(in.c_str(), in.length(), JsonTextPolicy::Wifi);
}

static String wifiApStatusJson() {
  String ssid = wifiApActiveSsid;
  String password = wifiApActivePassword;
  if (!ssid.length() || !password.length()) wifiApLoadConfig(ssid, password);
  p4WifiRadioLoad();
  String j;
  j.reserve(ssid.length() + 280);
  JsonWriterArduino jw(j);
  jw.boolean("ok", true);
  jw.string("fwVersion", FW_VERSION);
  jw.string("ssid", wifiApJsonEscape(ssid));
  jw.boolean("passwordIsDefault", password == "12345678");
  jw.string("ip", WiFi.softAPIP().toString());
  jw.string("networkState", p4NetworkPhaseName());
  jw.boolean("hostedWifiStarted", p4NetworkWifiStarted);
  jw.boolean("bleStartupAllowed", p4NetworkAllowsBle());
#ifdef P4CAN_HOSTED_C5
  jw.string("hostedVariant", "C5");
#else
  jw.string("hostedVariant", "C6");
#endif
  jw.boolean("supports5g", p4WifiSupports5g);
  jw.boolean("supportsWifi6", true);
  jw.string("bandMode", p4WifiBandCfgName(p4WifiBandCfg));
  jw.u32("apChannel", (uint32_t)p4WifiApChanCfg);
  jw.u32("effectiveChannel", (uint32_t)p4WifiEffectiveChannel());
  jw.u32("actualChannel", (uint32_t)WiFi.channel());
  jw.boolean("wifi6", p4Wifi6Cfg);
  jw.u32("apIpMode", (uint32_t)p4WifiApIpModeCfg);
  jw.string("apIpTarget", p4WifiApIpStr());
  jw.string("activeBand", p4WifiLiveBandName());
  jw.string("bandModeActive", p4WifiLiveBandModeName());
  jw.finish();
  return j;
}

static void httpWifiStatus() {
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", wifiApStatusJson());
}

// ── P4CAN Link v2.1：车辆 CAN 只读状态 + 板卡诊断 ──────────────────────
static void httpVehicleStatus() {
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", vehicleTelemetryJson());
}

static void httpVehicleReference() {
  if (server.method() == HTTP_POST) {
    uint16_t kwhX10 = 0;
    if (server.hasArg("kwhX10")) {
      const long v = server.arg("kwhX10").toInt();
      if (v < 0 || v > 1500) {
        server.send(400, "application/json", "{\"ok\":false,\"error\":\"bad-kwhX10\"}");
        return;
      }
      kwhX10 = (uint16_t)v;
    } else if (server.hasArg("kwh")) {
      const float v = server.arg("kwh").toFloat();
      if (v < 0.0f || v > 150.0f) {
        server.send(400, "application/json", "{\"ok\":false,\"error\":\"bad-kwh\"}");
        return;
      }
      kwhX10 = (uint16_t)(v * 10.0f + 0.5f);
    } else {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"kwh-or-kwhX10-required\"}");
      return;
    }
    if (!vehicleTelemetrySetRefKwhX10(kwhX10)) {
      server.send(500, "application/json", "{\"ok\":false,\"error\":\"save-failed\"}");
      return;
    }
  }
  server.send(200, "application/json", vehicleTelemetryJson());
}

static void httpVehicleAccelReset() {
  portENTER_CRITICAL(&vtMux);
  vt.accelBestMs = 0;
  vt.accel060Ms = 0;
  vt.accel0100Ms = 0;
  vt.accelBestDirty = false;
  portEXIT_CRITICAL(&vtMux);
  Preferences p;
  if (p.begin("fusion", false)) {
    p.remove("best0100");
    p.end();
  }
  server.send(200, "application/json", vehicleTelemetryJson());
}

static String boardStatusJson() {
  String b = boardDiagJson();
  String j = b.substring(0, b.length() - 1);
  j += ",\"buses\":[";
  const uint32_t nowMs = (uint32_t)millis();
  for (uint8_t bus = 0; bus < P4_CAN_COUNT; ++bus) {
    if (bus) j += ",";
    const uint32_t last = p4CanLastRxMs[bus];
    const uint32_t age = last ? (uint32_t)(nowMs - last) : 0u;
    const uint32_t txFail = p4CanTxRejected[bus] + p4CanDriverTxFailed[bus];
    const uint32_t rxDrop = p4CanMissed[bus] + p4CanOverrun[bus];
    char item[224];
    snprintf(item, sizeof(item),
             "{\"name\":\"%s\",\"ready\":%s,\"rxCount\":%lu,\"txOk\":%lu,\"txFail\":%lu,\"rxDrop\":%lu,\"busErr\":%lu,\"busOff\":%lu,\"tec\":%u,\"rec\":%u,\"ageMs\":%lu,\"online\":%s}",
             p4CanRoleName(bus),
             p4CanOnline[bus] ? "true" : "false",
             (unsigned long)p4CanRxCount[bus],
             (unsigned long)p4CanTxAccepted[bus],
             (unsigned long)txFail,
             (unsigned long)rxDrop,
             (unsigned long)p4CanBusErrors[bus],
             (unsigned long)p4CanBusOffCount[bus],
             (unsigned)p4CanTec[bus],
             (unsigned)p4CanRec[bus],
             (unsigned long)age,
             (last && age <= 2500u) ? "true" : "false");
    j += item;
  }
  j += "]}";
  return j;
}
static void httpBoardStatus() {
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", boardStatusJson());
}

// ── P4CAN Link v2.2：模块总开关 / 开门双闪 / 座椅控制（主副驾+腰托+按摩）──
static bool httpBoolArg(const char *name, bool &out);

static void httpModuleSwitch() {
  if (server.method() == HTTP_GET) {
    String j = "{\"ok\":true,\"enabled\":";
    j += moduleControlEnabled ? "true" : "false";
    j += "}";
    server.send(200, "application/json", j);
    return;
  }
  bool enabled = true;
  if (!httpBoolArg("enabled", enabled)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid-enabled\"}");
    return;
  }
  const char *err = nullptr;
  if (!moduleSwitchSet(enabled, &err)) {
    String j = "{\"ok\":false,\"error\":\"";
    j += (err ? err : "failed");
    j += "\"}";
    server.send(409, "application/json", j);
    return;
  }
  String j = "{\"ok\":true,\"enabled\":";
  j += moduleControlEnabled ? "true" : "false";
  j += "}";
  server.send(200, "application/json", j);
}

static String seatControlJsonCompat() {
  const uint32_t now = (uint32_t)millis();
  portENTER_CRITICAL(&seatMux);
  const SeatSideRt &r = seatSides[SEAT_SIDE_R];
  const SeatAxesPure curPos = r.pos;
  const SeatAxesPure unocc = r.unoccSlot;
  const SeatAxesPure occ = r.occSlot;
  const bool posFresh = r.pos.valid && r.posMs != 0u && (uint32_t)(now - r.posMs) <= SEAT_POS_MAX_AGE_MS;
  const uint8_t action = r.action, lastResult = r.lastResult;
  const uint32_t txOk = r.txOk, txFail = r.txFail, yields = r.yields;
  const uint32_t triggers = seatSides[SEAT_SIDE_L].triggers + r.triggers;
  const bool autoOn = seatAutoEnabled, retOn = seatReturnUnocc;
  bool restFresh = false, occupied = false, buckled = false;
  seatRestraintSnapshotPure(seatRestraint, now, restFresh, occupied, buckled);
  portEXIT_CRITICAL(&seatMux);

  String j = seatControlJson();
  if (j.endsWith("}")) j.remove(j.length() - 1);
  j += ",\"ok\":true,\"txSupported\":"; j += seatTxSupported() ? "true" : "false";
  j += ",\"posFresh\":"; j += posFresh ? "true" : "false";
  j += ",\"tmplFresh\":true";
  j += ",\"action\":"; j += String((unsigned)action);
  j += ",\"lastResult\":"; j += String((unsigned)lastResult);
  j += ",\"txOk\":"; j += String((unsigned long)txOk);
  j += ",\"txFail\":"; j += String((unsigned long)txFail);
  j += ",\"yieldCount\":"; j += String((unsigned long)yields);
  j += ",\"autoEnabled\":"; j += autoOn ? "true" : "false";
  j += ",\"returnUnoccupied\":"; j += retOn ? "true" : "false";
  j += ",\"occupied\":"; j += occupied ? "true" : "false";
  j += ",\"buckled\":"; j += buckled ? "true" : "false";
  j += ",\"restraintFresh\":"; j += restFresh ? "true" : "false";
  j += ",\"occTriggers\":"; j += String((unsigned long)triggers);
  j += ",\"unoccTriggers\":"; j += String((unsigned long)triggers);
  j += ",\"current\":"; seatAxesJson(j, curPos);
  j += ",\"unoccupiedSlot\":"; seatAxesJson(j, unocc);
  j += ",\"occupiedSlot\":"; seatAxesJson(j, occ);
  j += "}";
  return j;
}

static void httpSeatStats() {
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", seatControlJsonCompat());
}

static void httpSeatAction() {
  if (!server.hasArg("action")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"missing-action\"}");
    return;
  }
  const String action = server.arg("action");
  uint8_t side = SEAT_SIDE_R;
  if (server.hasArg("side")) {
    String s = server.arg("side"); s.toLowerCase();
    if (s == "l" || s == "left" || s == "driver") side = SEAT_SIDE_L;
  }
  bool occ = true;
  if (server.hasArg("slot")) {
    String s = server.arg("slot"); s.toLowerCase();
    if (s == "unocc" || s == "unoccupied" || s == "0") occ = false;
  }
  bool legacy = false;
  String act = action;
  if (act == "save_unoccupied") { legacy = true; act = "save"; occ = false; side = SEAT_SIDE_R; }
  else if (act == "save_occupied") { legacy = true; act = "save"; occ = true; side = SEAT_SIDE_R; }
  else if (act == "recall_unoccupied") { legacy = true; act = "recall"; occ = false; side = SEAT_SIDE_R; }
  else if (act == "recall_occupied") { legacy = true; act = "recall"; occ = true; side = SEAT_SIDE_R; }
  else if (act == "manual_start") { legacy = true; act = "move"; side = SEAT_SIDE_R; }
  else if (act == "manual_stop") { legacy = true; act = "stop"; side = SEAT_SIDE_R; }

  const char *result = "unknown-action";
  if (act == "move") {
    const uint32_t mask = server.hasArg("mask")
                              ? (uint32_t)strtoul(server.arg("mask").c_str(), nullptr, 0)
                              : 0u;
    result = seatManualStart(side, mask);
  } else if (act == "stop" || act == "cancel") {
    seatStopAll();
    result = "ok";
  } else if (act == "save") {
    result = seatSaveSlot(side, occ);
  } else if (act == "recall") {
    result = seatRecallStart(side, occ);
  } else if (act == "massage") {
    const uint8_t mode = server.hasArg("mode")
                             ? (uint8_t)strtoul(server.arg("mode").c_str(), nullptr, 0)
                             : 0u;
    result = seatMassageStart(side, mode);
  }
  const bool ok = strcmp(result, "ok") == 0;
  if (legacy) {
    String j = seatControlJsonCompat();
    if (j.endsWith("}")) j.remove(j.length() - 1);
    j += ",\"ok\":"; j += ok ? "true" : "false";
    j += ",\"result\":\""; j += result; j += "\"}";
    server.sendHeader("Cache-Control", "no-store");
    server.send(ok ? 200 : 409, "application/json", j);
    return;
  }
  String j = "{\"ok\":";
  j += ok ? "true" : "false";
  j += ",\"result\":\"";
  j += result;
  j += "\",\"seat\":";
  j += seatControlJson();
  j += "}";
  server.sendHeader("Cache-Control", "no-store");
  server.send(ok ? 200 : 409, "application/json", j);
}

static void httpSeatConfig() {
  bool autoOn = seatAutoEnabled;
  bool retOn = seatReturnUnocc;
  if (server.hasArg("auto") && !httpBoolArg("auto", autoOn)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid-auto\"}");
    return;
  }
  if (server.hasArg("autoEnabled") && !httpBoolArg("autoEnabled", autoOn)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid-autoEnabled\"}");
    return;
  }
  if (server.hasArg("returnUnoccupied") && !httpBoolArg("returnUnoccupied", retOn)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid-returnUnoccupied\"}");
    return;
  }
  if (!seatPersist(autoOn, retOn)) {
    server.send(503, "application/json", "{\"ok\":false,\"error\":\"nvs-write\"}");
    return;
  }
  portENTER_CRITICAL(&seatMux);
  seatAutoEnabled = autoOn;
  seatReturnUnocc = retOn;
  portEXIT_CRITICAL(&seatMux);
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", seatControlJsonCompat());
}

// ── Wi-Fi 中继（/api/wifi/uplink）─────────────────────────────────────────
// GET  : 读状态（不返回密码）
// POST : ssid / password 连接；带 off=1 关闭并退回纯 AP
static void httpWifiUplink() {
  if (server.method() == HTTP_POST) {
    if (server.hasArg("reconnect")) {
      p4UpReconnectManual();
      String j = "{\"ok\":true,\"note\":\"reconnecting\",\"uplink\":";
      j += p4UpStatusJson();
      j += "}";
      server.send(200, "application/json", j);
      return;
    }
    if (server.hasArg("off")) {
      p4UpDisable();
      String j = "{\"ok\":true,\"uplink\":";
      j += p4UpStatusJson();
      j += "}";
      server.send(200, "application/json", j);
      return;
    }
    String ssid = server.hasArg("ssid") ? server.arg("ssid") : String("");
    String pass = server.hasArg("password") ? server.arg("password") : String("");
    const bool isOpen = server.hasArg("open") && server.arg("open") == "1";
    ssid.trim();
    if (ssid.length() == 0 || ssid.length() > 32 || pass.length() > 63 ||
        (!isOpen && pass.length() > 0 && pass.length() < 8)) {
      server.send(400, "application/json",
                  "{\"ok\":false,\"error\":\"bad-ssid-or-password\"}");
      return;
    }
    if (isOpen) {
      pass = "";
    } else {
      // 密码留空 = 沿用已存的那条；换 SSID 就必须重新带密码。
      if (pass.length() == 0 && ssid == p4UpSsid) pass = p4UpPass;
      if (pass.length() == 0) {
        server.send(400, "application/json", "{\"ok\":false,\"error\":\"password-required\"}");
        return;
      }
    }
    if (!p4UpApply(ssid, pass)) {
      server.send(500, "application/json", "{\"ok\":false,\"error\":\"nvs-write\"}");
      return;
    }
    String j = "{\"ok\":true,\"note\":\"joining\",\"uplink\":";
    j += p4UpStatusJson();
    j += "}";
    server.send(200, "application/json", j);
    return;
  }
  String j = "{\"ok\":true,\"uplink\":";
  j += p4UpStatusJson();
  j += "}";
  server.send(200, "application/json", j);
}

static void httpWifiUplinkScan() {
  server.sendHeader("Cache-Control", "no-store");
  const bool forceRefresh = server.hasArg("refresh") && server.arg("refresh") == "1";
  server.send(200, "application/json", p4UpScanJson(forceRefresh));
}

static bool httpBoolArg(const char *name, bool &out);

static void httpWifiFilter() {
  server.sendHeader("Cache-Control", "no-store");
  if (server.method() == HTTP_GET) {
    server.send(200, "application/json", p4DnsFilterStatusJson());
    return;
  }
  server.send(409, "application/json", "{\"ok\":false,\"supported\":false,\"error\":\"dns-filter-removed\"}");
}

static void httpWifiRadio() {
  if (server.method() == HTTP_GET) {
    httpWifiStatus();
    return;
  }
  p4WifiRadioLoad();
  uint8_t nextBand = p4WifiBandCfg;
  uint16_t nextChan = p4WifiApChanCfg;
  bool nextWifi6 = p4Wifi6Cfg;
  uint8_t nextIpMode = p4WifiApIpModeCfg;
  bool any = false;
  if (server.hasArg("bandMode")) {
    any = true;
    String bm = server.arg("bandMode");
    bm.toLowerCase();
    if (bm == "auto" || bm == "0") nextBand = P4_WIFI_BAND_AUTO;
    else if (bm == "2g" || bm == "1") nextBand = P4_WIFI_BAND_2G;
    else if (bm == "5g" || bm == "2") nextBand = P4_WIFI_BAND_5G;
    else {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid bandMode\"}");
      return;
    }
    if (!p4WifiSupports5g && nextBand != P4_WIFI_BAND_2G) {
      server.send(409, "application/json", "{\"ok\":false,\"error\":\"5GHz requires ESP32-C5\"}");
      return;
    }
  }
  if (server.hasArg("apChannel")) {
    any = true;
    const long ch = server.arg("apChannel").toInt();
    if (ch < 0 || ch > 165) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid apChannel\"}");
      return;
    }
    nextChan = (uint16_t)ch;
  }
  if (server.hasArg("wifi6")) {
    any = true;
    if (!httpBoolArg("wifi6", nextWifi6)) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid wifi6\"}");
      return;
    }
  }
  if (server.hasArg("apIpMode")) {
    any = true;
    String ipm = server.arg("apIpMode");
    ipm.trim();
    if (ipm == "0" || ipm == "192.168.4.1") nextIpMode = P4_WIFI_AP_IP_DEFAULT;
    else if (ipm == "1" || ipm == "100.100.1.1") nextIpMode = P4_WIFI_AP_IP_PUBLIC;
    else {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid apIpMode\"}");
      return;
    }
  }
  if (!any) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"no radio parameter\"}");
    return;
  }
  if (!p4WifiChannelValidForBand(nextChan, nextBand)) {
    nextChan = 0; // 自动匹配所选频段默认信道
  }
  const bool changed = (nextBand != p4WifiBandCfg) || (nextChan != p4WifiApChanCfg) ||
                       (nextWifi6 != p4Wifi6Cfg) || (nextIpMode != p4WifiApIpModeCfg);
  if (!p4WifiRadioSave(nextBand, nextChan, nextWifi6, nextIpMode)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"NVS write failed\"}");
    return;
  }
  server.sendHeader("Connection", "close");
  server.send(200, "application/json", wifiApStatusJson());
  if (!changed) return;

  delay(450);
  String ssid = wifiApActiveSsid, password = wifiApActivePassword;
  if (!ssid.length() || !password.length()) wifiApLoadConfig(ssid, password);
  const bool ok = wifiApActivate(ssid, password, true);
  P4CAN_SERIAL_PRINTF("WiFi: radio apply %s band=%s ch=%d wifi6=%d ip=%s\n",
                      ok ? "OK" : "FAILED", p4WifiBandCfgName(p4WifiBandCfg),
                      p4WifiEffectiveChannel(), p4Wifi6Cfg ? 1 : 0, p4WifiApIpStr());
}

static void httpWifiApply() {
  if (!server.hasArg("ssid")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"missing ssid\"}");
    return;
  }
  String ssid = server.arg("ssid");
  String password = server.hasArg("password") ? server.arg("password") : String();
  // A blank password field means preserve the currently configured password.
  // The saved password is never returned by /api/wifi/status.
  if (password.length() == 0) {
    password = wifiApActivePassword;
    if (!password.length()) {
      String currentSsid;
      wifiApLoadConfig(currentSsid, password);
    }
  }
  String err;
  if (!wifiApConfigValid(ssid, password, &err)) {
    server.send(400, "application/json",
                String("{\"ok\":false,\"error\":\"") + wifiApJsonEscape(err) + "\"}");
    return;
  }
  if (!wifiApPersistConfig(ssid, password)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"NVS write failed\"}");
    return;
  }
  const bool changed = (ssid != wifiApActiveSsid) || (password != wifiApActivePassword);
  String resp = String("{\"ok\":true,\"reconnecting\":") + (changed ? "true" : "false") +
                ",\"ssid\":\"" + wifiApJsonEscape(ssid) + "\"}";
  server.sendHeader("Connection", "close");
  server.send(200, "application/json", resp);
  if (!changed) return;

  // Only the SoftAP is recycled. CAN, BLE and the MCU remain running.
  delay(450);  // allow the HTTP response to leave before the client is dropped
  const bool ok = wifiApActivate(ssid, password, true);
  P4CAN_SERIAL_PRINTF("WiFi: AP config apply %s · SSID=%s IP=%s\n",
                ok ? "OK" : "FAILED", wifiApActiveSsid.c_str(), WiFi.softAPIP().toString().c_str());
}

// ─── S3XY BLE remote removed: compatibility stubs (never touch BLE host) ───
static void httpS3xyStats() {
  server.send(200, "application/json",
              "{\"ok\":true,\"bluetoothEnabled\":false,\"autoEnabled\":false,\"bleInitialized\":false,\"pairedCount\":0,\"connectedCount\":0,\"devices\":[],\"removed\":true}");
}
static void httpS3xyRemovedWrite() {
  server.send(200, "application/json", "{\"ok\":true,\"enabled\":false,\"removed\":true}");
}
static void httpS3xyUnsupported() {
  server.send(200, "application/json", "{\"ok\":false,\"error\":\"S3XY Bluetooth remote removed\"}");
}
static void httpS3xyBluetoothEnable() { httpS3xyRemovedWrite(); }
static void httpS3xyBluetoothDisable() { httpS3xyRemovedWrite(); }
static void httpS3xyResetAllBluetooth() { httpS3xyRemovedWrite(); }
static void httpS3xyScan() { httpS3xyUnsupported(); }
static void httpS3xyPair() { httpS3xyUnsupported(); }
static void httpS3xyDeviceConnect() { httpS3xyUnsupported(); }
static void httpS3xyDeviceDisconnect() { httpS3xyUnsupported(); }
static void httpS3xyDeviceForget() { httpS3xyUnsupported(); }
static void httpS3xyDeviceHandshake() { httpS3xyUnsupported(); }
static void httpS3xyDeviceRename() { httpS3xyUnsupported(); }
static void httpS3xyDeviceAction() { httpS3xyUnsupported(); }
static void httpS3xyDeviceAuto() { httpS3xyUnsupported(); }
static void httpS3xyAutoEnable() { httpS3xyRemovedWrite(); }
static void httpS3xyAutoDisable() { httpS3xyRemovedWrite(); }
static void httpS3xyClear() { httpS3xyRemovedWrite(); }
static void httpS3xyLogCsv() {
  server.send(200, "text/csv", "seq,ms,slot,type,rssi,len,data,detail\n");
}


// ─── OTA update ─────────────────────────────────────────────

// Diagnostics remain available after the multipart parser abandons a request.
// A new START clears the prior attempt; querying status never changes it.
static void otaRecordFailure(const char *stage, const char *message, uint8_t error) {
    if (otaError) return; // Preserve the first failure when ABORT follows it.
    otaError = true;
    otaSuccess = false;
    otaStage = stage;
    otaUpdateError = error;
    strncpy(otaErrMsg, message, sizeof(otaErrMsg) - 1);
    otaErrMsg[sizeof(otaErrMsg) - 1] = '\0';
}

static String otaStatusJson() {
    static bool otaLastResultLoaded = false;
    if (!otaLastResultLoaded) { otaLastResultLoaded = true; otaLoadLastResultFromNvs(); }
    String resp;
    JsonWriterArduino jw(resp);
    jw.boolean("ok", otaSuccess && !otaError);
    jw.boolean("inProgress", otaInProgress);
    jw.string("error", otaErrMsg);
    jw.string("stage", otaStage);
    jw.u32("updateError", otaUpdateError);
    jw.u32("attempt", otaAttempt);
    jw.u32("receivedBytes", otaBytes);
    jw.u32("totalBytes", otaTotal);
    jw.finish();
    return resp;
}

static void httpOtaStatus() {
    server.sendHeader("Connection", "close");
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json", otaStatusJson());
}

static uint32_t otaLastYieldBytes = 0;
static uint8_t *otaHttpPsramBuf = nullptr;
static size_t   otaHttpPsramCap = 0;
static bool     otaHttpUsePsram = false;
static bool     otaPendingPsramCommit = false;

static void otaHttpFreePsram() {
    if (otaHttpPsramBuf) {
        heap_caps_free(otaHttpPsramBuf);
        otaHttpPsramBuf = nullptr;
    }
    otaHttpPsramCap = 0;
    otaHttpUsePsram = false;
}

static void httpOtaUpload() {
    HTTPUpload &up = server.upload();

    if (up.status == UPLOAD_FILE_START) {
        server.client().setTimeout(30000);
        otaHttpFreePsram();
        otaPendingPsramCommit = false;
        ++otaAttempt;
        otaUploadEnded = false;
        otaInProgress = true;
        otaTouchActivity();
        otaSuccess    = false;
        otaError      = false;
        otaBytes      = 0;
        otaTotal      = 0;
        otaLastYieldBytes = 0;
        otaStage      = "begin";
        otaUpdateError = 0;
        otaErrMsg[0]  = '\0';
        P4CAN_SERIAL_PRINTF("[OTA] Start: %s\n", up.filename.c_str());

        // 行车中禁止 OTA 升级，防止升级过程影响行车总线
        const uint32_t otaNow = (uint32_t)millis();
        portENTER_CRITICAL(&vtMux);
        const bool drvGear = (vt.gearMs != 0u && (uint32_t)(otaNow - vt.gearMs) <= 5000u && (vt.gearCode >= 2u && vt.gearCode <= 4u));
        const bool drvSpd = (vt.speedMs != 0u && (uint32_t)(otaNow - vt.speedMs) <= 5000u && vt.speedKmhX10 >= 5);
        portEXIT_CRITICAL(&vtMux);
        if (drvGear || drvSpd) {
            otaRecordFailure("driving", "行车中禁止 OTA 升级，请挂入 P 挡停稳后操作", 0);
            otaInProgress = false;
            return;
        }

        bool maintOk = false;
        for (int attempt = 0; attempt < 3 && !maintOk; attempt++) {
            maintOk = prepareCanForOta();
            if (!maintOk) vTaskDelay(pdMS_TO_TICKS(100));
        }
        if (!maintOk) {
            otaRecordFailure("maintenance", "CAN stop not confirmed; OTA refused. Reboot required.", 0);
            otaInProgress = false;
            return;
        }
        // OTA 开始前自动停止抓包，避免后台 PSRAM 落盘与 OTA 争抢总线和内存
        __atomic_store_n(&ffCapOn, false, __ATOMIC_RELEASE);
        // 静默 BLE 广播与桥接任务，将 C6 单射频与 SDIO 队列完全让给 Wi-Fi OTA 流
        p4BleQuiesceForWifiOta(800u);
        otaTouchActivity();
        webBeat++;
        // 优先使用 32MB PSRAM 暂存完整固件：接收全程零 Flash 擦写、零 Cache 冻结，
        // 彻底避免 ESP-Hosted C6 SDIO 在上传途中超时死锁（蓝牙/Wi-Fi 同时消失）。
        otaHttpPsramBuf = p4OtaAllocPsramBuffer(0, &otaHttpPsramCap);
        if (otaHttpPsramBuf && otaHttpPsramCap >= 2560u * 1024u) {
            otaHttpUsePsram = true;
            otaStage = "recv";
            P4CAN_SERIAL_PRINTF("[OTA] PSRAM staging ready (%u KB)\n", (unsigned)(otaHttpPsramCap / 1024u));
        } else {
            otaHttpFreePsram();
            if (!Update.begin(UPDATE_SIZE_UNKNOWN)) {
                otaRecordFailure("begin", Update.getError() ? Update.errorString() : "Update begin failed without an error code", Update.getError());
                P4CAN_SERIAL_PRINTF("[OTA] begin() failed: %s\n", otaErrMsg);
            }
        }
    } else if (up.status == UPLOAD_FILE_WRITE) {
        if (!otaError) {
            if (otaHttpUsePsram) {
                otaStage = "recv";
                if (otaBytes == 0 && up.currentSize > 0 && up.buf[0] != 0xE9u) {
                    otaRecordFailure("magic", "Invalid OTA image (missing 0xE9 header)", 0);
                } else if ((size_t)otaBytes + up.currentSize > otaHttpPsramCap) {
                    otaRecordFailure("overflow", "Firmware exceeds PSRAM OTA buffer", 0);
                } else {
                    memcpy(otaHttpPsramBuf + otaBytes, up.buf, up.currentSize);
                }
            } else {
                otaStage = "write";
                if (Update.write(up.buf, up.currentSize) != up.currentSize) {
                    otaRecordFailure("write", Update.errorString(), Update.getError());
                    Update.abort();
                    P4CAN_SERIAL_PRINTF("[OTA] write() failed: %s\n", otaErrMsg);
                }
            }
        }
        otaBytes += up.currentSize;
        otaTouchActivity();
        webBeat++;
        if (otaHttpUsePsram) {
            // 每 4 KB 协作让出 2ms，确保 Core 0 IDLE 看门狗与 ESP-Hosted C6 SDIO 流控不饿死
            if ((otaBytes - otaLastYieldBytes) >= 4096u) {
                otaLastYieldBytes = otaBytes;
                vTaskDelay(pdMS_TO_TICKS(2));
            }
        } else if ((otaBytes - otaLastYieldBytes) >= 4096u) {
            otaLastYieldBytes = otaBytes;
            vTaskDelay(pdMS_TO_TICKS(3));
        }
    } else if (up.status == UPLOAD_FILE_END) {
        otaUploadEnded = true;
        otaTouchActivity();
        if (!otaError && otaHttpUsePsram) {
            if (!otaHttpPsramBuf || otaBytes < 4096u || otaHttpPsramBuf[0] != 0xE9u) {
                otaRecordFailure("magic", "Invalid OTA image (too small or missing 0xE9 header)", 0);
                otaHttpFreePsram();
                otaInProgress = false;
            } else {
                // 先在 httpOtaFinish() 立即回 HTTP 200 给浏览器/App，再离线把 PSRAM 写入 Flash，
                // 彻底避免 15~25 秒 Flash 擦写期间 TCP/SDIO 超时导致前端卡死在 100%。
                otaSuccess = true;
                otaStage   = "flashing";
                otaTotal   = otaBytes;
                otaPendingPsramCommit = true;
                P4CAN_SERIAL_PRINTF("[OTA] PSRAM staged %u bytes; deferring flash commit after HTTP 200\n", (unsigned)otaTotal);
            }
        } else if (!otaError) {
            if (Update.end(true)) {
                otaSuccess = true;
                otaStage   = "complete";
                otaTotal   = otaBytes;
                otaSaveLastResultToNvs(true, otaTotal);
                P4CAN_SERIAL_PRINTF("[OTA] Success: %u bytes\n", up.totalSize);
            } else {
                otaRecordFailure("end", Update.errorString(), Update.getError());
                Update.abort();
                P4CAN_SERIAL_PRINTF("[OTA] end() failed: %s\n", otaErrMsg);
                otaInProgress = false;
            }
        } else {
            otaHttpFreePsram();
            otaInProgress = false;
        }
    } else if (up.status == UPLOAD_FILE_ABORTED) {
        const uint32_t received = up.totalSize + (otaUploadEnded ? 0 : up.currentSize);
        if (received > otaBytes) otaBytes = received;
        const bool usedPsram = otaHttpUsePsram;
        otaPendingPsramCommit = false;
        otaHttpFreePsram();
        const uint8_t priorError = usedPsram ? 0 : Update.getError();
        if (!usedPsram) Update.abort();
        if (!otaError) {
            otaRecordFailure("abort", "Upload interrupted (connection closed or receive timeout)",
                             priorError);
        }
        otaInProgress = false;
        P4CAN_SERIAL_PRINTLN("[OTA] Aborted");
    }
}

static void httpOtaFinish() {
    const bool ok = otaSuccess && !otaError;
    const bool doPsramCommit = ok && otaPendingPsramCommit && otaHttpPsramBuf != nullptr;
    otaPendingPsramCommit = false;
    server.sendHeader("Connection", "close");
    server.send(200, "application/json", otaStatusJson());
    server.client().flush();
    if (doPsramCommit) {
        vTaskDelay(pdMS_TO_TICKS(450));
        // 擦写 Flash 前彻底停掉 0x331 保活、全部 CAN 驱动与 Wi-Fi 射频，
        // 防止关 SPI0 Flash Cache 期间触发 ESP-Hosted C6 SDIO 超时死锁或 TWAI 中断冲突
        p4CanOtaKeep331Active = false;
        for (int tries = 0; tries < 10 && !prepareCanForMaintenance(); ++tries) {
            vTaskDelay(pdMS_TO_TICKS(50));
        }
        WiFi.softAPdisconnect(true);
        WiFi.disconnect(true);
        WiFi.mode(WIFI_OFF);
        vTaskDelay(pdMS_TO_TICKS(100));
        otaStage = "flash";
        const char *errStage = "flash";
        char errBuf[64] = "";
        uint8_t errCode = 0;
        const bool committed = p4OtaCommitPsramToFlash(
            otaHttpPsramBuf, otaBytes, errStage, errBuf, sizeof(errBuf), errCode);
        otaHttpFreePsram();
        if (committed) {
            otaStage = "complete";
            otaSaveLastResultToNvs(true, otaTotal);
            P4CAN_SERIAL_PRINTF("[OTA] PSRAM->Flash Success: %u bytes; rebooting\n", (unsigned)otaTotal);
            vTaskDelay(pdMS_TO_TICKS(250));
            ESP.restart();
        } else {
            otaRecordFailure(errStage, errBuf[0] ? errBuf : "PSRAM flash commit failed", errCode);
            P4CAN_SERIAL_PRINTF("[OTA] PSRAM->Flash failed (%s): %s\n", errStage, otaErrMsg);
            vTaskDelay(pdMS_TO_TICKS(500));
            ESP.restart();
        }
    } else if (ok) {
        vTaskDelay(pdMS_TO_TICKS(700));
        restartP4CanSafely();
    } else {
        otaHttpFreePsram();
        otaInProgress = false;
    }
}

static uint8_t researchCaptureParseSlot(const String &raw) {
  String s = raw;
  s.trim();
  s.toUpperCase();
  if (s == "A" || s == "0") return RESEARCH_CAPTURE_LABEL_A;
  if (s == "B" || s == "1") return RESEARCH_CAPTURE_LABEL_B;
  if (s == "C" || s == "2") return RESEARCH_CAPTURE_LABEL_C;
  if (s == "D" || s == "3") return RESEARCH_CAPTURE_LABEL_D;
  return RESEARCH_CAPTURE_LABEL_NONE;
}

static String researchCaptureJsonEscape(const char *in) {
  return escapedTextArduino(in, in ? strlen(in) : 0, JsonTextPolicy::Research);
}

static const char *researchCapturePhysicalBusName(uint8_t bus) {
  return bus <= RESEARCH_CAPTURE_BUS_EXTRA ? p4CanPhysicalName(p4CanLogicalBus(bus)) : "UNKNOWN";
}

static const char *researchCaptureProfileBusName(uint8_t bus) {
  return bus <= RESEARCH_CAPTURE_BUS_EXTRA ? p4CanRoleName(p4CanLogicalBus(bus)) : "UNKNOWN";
}

static String researchCaptureStatsToJson() {
  const uint32_t now = (uint32_t)millis();
  uint8_t state, mode, currentSlot, lastSlot, preValid, nextPost, lastPre, lastPost, postCount;
  uint16_t segment, completed, knownIds, triggerRows;
  uint32_t count, start, requests, ignored, dropped, preWindowMs, postWindowMs, extendedPreIntervalMs;
  uint32_t rawPreStartIndex, rawPreFrameCount, rawArchiveCount, rawTriggerMs, rawPostDeadlineMs, rawEvicted, rawPreCoverageMs;
  uint32_t autoQualifiedTransitions, autoTriggerCount, autoRejectLane, autoRejectWarmup, autoRejectBusy, autoMergedEvents;
  uint32_t autoOpenCount, autoBlockedCount, autoLastTriggerMs;
  uint8_t autoLastEvent, autoLastFrom, autoLastTo;
  bool rawTriggered;
  bool exporting;
  bool psram;
  char labels[RESEARCH_CAPTURE_LABEL_SLOTS][RESEARCH_CAPTURE_LABEL_BYTES] = {};
  char currentLabel[RESEARCH_CAPTURE_LABEL_BYTES] = {};
  char lastLabel[RESEARCH_CAPTURE_LABEL_BYTES] = {};
  ResearchCaptureLatest lane239 = {};
  ResearchCaptureLatest alc399 = {};

  portENTER_CRITICAL(&researchCaptureMux);
  state = researchCaptureState;
  mode = researchCaptureMode;
  count = researchCaptureCount;
  segment = researchCaptureSegment;
  completed = researchCaptureCompletedSegments;
  knownIds = researchCaptureKnownIds;
  currentSlot = researchCaptureCurrentLabelSlot;
  lastSlot = researchCaptureLastLabelSlot;
  preValid = (uint8_t)(researchCapturePreValidCount + researchCapturePreExtValidCount);
  preWindowMs = researchCapturePreWindowMs;
  postWindowMs = researchCapturePostWindowMs;
  extendedPreIntervalMs = researchCaptureExtendedIntervalMs(preWindowMs);
  postCount = researchCapturePostCountForWindow(postWindowMs);
  nextPost = researchCaptureNextPostIndex;
  lastPre = researchCaptureLastPreSnapshotsCopied;
  lastPost = researchCaptureLastPostSnapshotsCopied;
  triggerRows = researchCaptureLastTriggerRows;
  start = researchCaptureStartMs;
  requests = researchCaptureRequests;
  ignored = researchCaptureIgnored;
  dropped = researchCaptureDropped;
  rawPreStartIndex = researchCaptureRawPreStartIndex;
  rawPreFrameCount = researchCaptureRawPreFrameCount;
  rawArchiveCount = researchCaptureRawArchiveCount;
  rawTriggerMs = researchCaptureRawTriggerMs;
  rawPostDeadlineMs = researchCaptureRawPostDeadlineMs;
  rawEvicted = researchCaptureRawEvicted;
  rawPreCoverageMs = researchCaptureRawPreCoverageMsLocked(now);
  rawTriggered = researchCaptureRawTriggered;
  exporting = researchCaptureExporting;
  autoQualifiedTransitions = researchCaptureAutoQualifiedTransitions;
  autoTriggerCount = researchCaptureAutoTriggerCount;
  autoRejectLane = researchCaptureAutoRejectLane;
  autoRejectWarmup = researchCaptureAutoRejectWarmup;
  autoRejectBusy = researchCaptureAutoRejectBusy;
  autoMergedEvents = researchCaptureAutoMergedEvents;
  autoOpenCount = researchCaptureAutoOpenCount;
  autoBlockedCount = researchCaptureAutoBlockedCount;
  autoLastTriggerMs = researchCaptureAutoLastTriggerMs;
  autoLastEvent = researchCaptureAutoLastEvent;
  autoLastFrom = researchCaptureAutoLastFrom;
  autoLastTo = researchCaptureAutoLastTo;
  psram = researchCaptureUsingPsram;
  memcpy(labels, researchCaptureLabels, sizeof(labels));
  if (researchCaptureLatest) {
    lane239 = researchCaptureLatest[researchCaptureStateIndex(RESEARCH_CAPTURE_BUS_PARTY, 0x239)];
    alc399 = researchCaptureLatest[researchCaptureStateIndex(RESEARCH_CAPTURE_BUS_PARTY, 0x399)];
  }
  if (segment > 0 && segment <= RESEARCH_CAPTURE_MAX_SEGMENTS) {
    const ResearchCaptureSegmentMeta &meta = researchCaptureSegments[segment - 1];
    strncpy(lastLabel, meta.label, sizeof(lastLabel) - 1);
    if (state == RESEARCH_CAPTURE_CAPTURING) strncpy(currentLabel, meta.label, sizeof(currentLabel) - 1);
  }
  portEXIT_CRITICAL(&researchCaptureMux);

  const bool laneValid = lane239.valid && lane239.dlc >= 7;
  const bool alcValid = alc399.valid && alc399.dlc >= 7;
  const DasLane239Decoded laneDecoded = dasLane239DecodePure(lane239.data, lane239.dlc);
  const uint8_t alcRaw = alcValid ? das399ReadAlcPure(alc399.data, alc399.dlc) : 0xFF;
  const uint8_t leftLaneExists = laneDecoded.valid ? (laneDecoded.leftLaneExists ? 1 : 0) : 0xFF;
  const uint8_t rightLaneExists = laneDecoded.valid ? (laneDecoded.rightLaneExists ? 1 : 0) : 0xFF;
  const uint8_t leftLineUsage = laneDecoded.valid ? laneDecoded.leftLineUsage : 0xFF;
  const uint8_t rightLineUsage = laneDecoded.valid ? laneDecoded.rightLineUsage : 0xFF;
  const uint8_t leftFork = laneDecoded.valid ? laneDecoded.leftFork : 0xFF;
  const uint8_t rightFork = laneDecoded.valid ? laneDecoded.rightFork : 0xFF;
  const uint32_t laneAge = lane239.valid ? (uint32_t)(now - lane239.lastSeenMs) : 999999UL;
  const uint32_t alcAge = alc399.valid ? (uint32_t)(now - alc399.lastSeenMs) : 999999UL;

  // Reference decode for legacy/public Tesla DAS_lanes geometry. YL mapping is being validated empirically.
  const int32_t virtualLaneWidthX10000 = laneValid ? (20000 + 3125 * (int32_t)((lane239.data[0] >> 4) & 0x0FU)) : 0;
  const uint16_t laneViewRange = laneValid ? (uint16_t)lane239.data[1] : 0U;
  const int32_t virtualLaneC0X10000 = laneValid ? (-35000 + 350 * (int32_t)lane239.data[2]) : 0;
  const int32_t virtualLaneC1X100000 = laneValid ? (-20000 + 160 * (int32_t)lane239.data[3]) : 0;
  const int32_t virtualLaneC2X1000000 = laneValid ? (-2500 + 20 * (int32_t)lane239.data[4]) : 0;
  const bool rawMode = researchCaptureModeIsRaw(mode);
  const uint32_t rawRequiredPreMs = mode == RESEARCH_CAPTURE_MODE_RAW_AUTO_ALC
      ? RESEARCH_CAPTURE_RAW_AUTO_PRE_MS : researchCaptureRawManualPreMsForMode(mode);
  const uint32_t rawPostMs = researchCaptureRawPostMsForMode(mode);
  const bool rawPreReady = rawPreCoverageMs >= rawRequiredPreMs;
  const bool rawManualPreReady = rawPreCoverageMs >= researchCaptureRawManualPreMsForMode(mode);

  uint32_t remaining = 0;
  if (state == RESEARCH_CAPTURE_CAPTURING) {
    if (rawMode && rawPostDeadlineMs != 0) {
      remaining = (int32_t)(rawPostDeadlineMs - now) > 0 ? (uint32_t)(rawPostDeadlineMs - now) : 0U;
    } else if (!rawMode && start != 0) {
      const uint32_t elapsed = (uint32_t)(now - start);
      const uint32_t postEnd = postCount ? RESEARCH_CAPTURE_POST_TARGETS[postCount - 1U] : 0U;
      remaining = elapsed >= postEnd ? 0 : (postEnd - elapsed);
    }
  }
  const uint32_t rawRingUsagePermille = RESEARCH_CAPTURE_RAW_PRE_CAPACITY
      ? ((uint32_t)rawPreFrameCount * 1000u + RESEARCH_CAPTURE_RAW_PRE_CAPACITY / 2u) / RESEARCH_CAPTURE_RAW_PRE_CAPACITY : 0u;
  const uint32_t rawArchiveUsagePermille = RESEARCH_CAPTURE_RAW_ARCHIVE_CAPACITY
      ? ((uint32_t)rawArchiveCount * 1000u + RESEARCH_CAPTURE_RAW_ARCHIVE_CAPACITY / 2u) / RESEARCH_CAPTURE_RAW_ARCHIVE_CAPACITY : 0u;
  size_t allocatedMainBytes, allocatedAuxBytes, allocatedCommonBytes;
  portENTER_CRITICAL(&researchCaptureMux);
  allocatedMainBytes = researchCaptureAllocatedMainBytes;
  allocatedAuxBytes = researchCaptureAllocatedAuxBytes;
  allocatedCommonBytes = (researchCaptureLatest ? RESEARCH_CAPTURE_LATEST_BYTES + RESEARCH_CAPTURE_FROZEN_BYTES : 0U)
                       + (researchCaptureKnownIndices ? RESEARCH_CAPTURE_KNOWN_BYTES : 0U);
  portEXIT_CRITICAL(&researchCaptureMux);
  const size_t memoryBytes = allocatedMainBytes + allocatedAuxBytes + allocatedCommonBytes;
  const size_t psramTotalBytes = heap_caps_get_total_size(MALLOC_CAP_SPIRAM);
  const size_t psramFreeBytes = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
  const uint32_t effectiveCapacity = rawMode ? RESEARCH_CAPTURE_RAW_ARCHIVE_CAPACITY : RESEARCH_CAPTURE_CAPACITY;
  const uint8_t effectiveMaxSegments = rawMode ? RESEARCH_CAPTURE_RAW_MAX_SEGMENTS : RESEARCH_CAPTURE_MAX_SEGMENTS;
  const char *fullReason = "NONE";
  if (state == RESEARCH_CAPTURE_FULL) {
    if (rawMode && rawArchiveCount >= RESEARCH_CAPTURE_RAW_ARCHIVE_CAPACITY) fullReason = "ARCHIVE";
    else if (segment >= effectiveMaxSegments) fullReason = "SEGMENTS";
    else fullReason = rawMode ? "ARCHIVE" : "SAMPLES";
  }

  // Fixed keys, scalar values and built-in descriptions fit in 3072 bytes.
  // User labels may double in size when escaped; reserve them separately.
  size_t jsonCapacity = 3072u + 2u * (strlen(currentLabel) + strlen(lastLabel));
  for (uint8_t i = 0; i < RESEARCH_CAPTURE_LABEL_SLOTS; ++i)
    jsonCapacity += 2u * strlen(labels[i]);
  String j; j.reserve(jsonCapacity);
  j = "{\"diagnosticOnly\":true,\"captureGeneratesTx\":false,\"recordsExisting3f8Tx\":true,\"recordsExisting399Tx\":true";
  JsonWriterArduino jw(j, true);
  jw.string("state", researchCaptureStateName(state));
  jw.string("fullReason", fullReason);
  jw.boolean("exporting", exporting);
  jw.string("captureMode", researchCaptureModeName(mode));
  jw.string("canAName", activeProfileCanAName());
  jw.string("canBName", activeProfileCanBName());
  jw.boolean("rawAutoAlcSupported", activeProfileIsYl());
  jw.boolean("capturing", state == RESEARCH_CAPTURE_CAPTURING);
  jw.u32("segment", (uint32_t)(segment));
  jw.u32("completedSegments", (uint32_t)(completed));
  jw.string("currentSlot", researchCaptureLabelSlotName(currentSlot));
  jw.string("lastSlot", researchCaptureLabelSlotName(lastSlot));
  jw.string("currentLabel", researchCaptureJsonEscape(currentLabel));
  jw.string("lastLabel", researchCaptureJsonEscape(lastLabel));
  jw.beginObject("labels");
  for (uint8_t i = 0; i < RESEARCH_CAPTURE_LABEL_SLOTS; i++) {
    jw.string(researchCaptureLabelSlotName(i), researchCaptureJsonEscape(labels[i]));
  }
  jw.endObject();
  jw.u32("samples", (uint32_t)(count));
  jw.u32("capacity", (uint32_t)(effectiveCapacity));
  jw.u32("maxSegments", (uint32_t)(effectiveMaxSegments));
  jw.u32("knownIds", (uint32_t)(knownIds));
  jw.u32("preSnapshotsReady", (uint32_t)(preValid));
  jw.u32("preSnapshotSlots", (uint32_t)(RESEARCH_CAPTURE_PRE_SLOT_COUNT));
  jw.u32("lastPreSnapshotsCopied", (uint32_t)(lastPre));
  jw.u32("lastTriggerRows", (uint32_t)(triggerRows));
  jw.u32("lastPostSnapshotsCopied", (uint32_t)(lastPost));
  jw.u32("nextPostIndex", (uint32_t)(nextPost));
  jw.u32("remainingMs", (uint32_t)(remaining));
  jw.u32("preMs", preWindowMs); // backward-compatible alias
  jw.u32("postMs", postWindowMs); // backward-compatible alias
  jw.u32("preWindowMs", (uint32_t)(preWindowMs));
  jw.u32("postWindowMs", (uint32_t)(postWindowMs));
  jw.u32("preDenseIntervalMs", (uint32_t)(RESEARCH_CAPTURE_PRE_DENSE_INTERVAL_MS));
  jw.u32("preExtendedIntervalMs", (uint32_t)(extendedPreIntervalMs));
  jw.u32("postSnapshotCount", (uint32_t)(postCount));
  jw.u32("requests", (uint32_t)(requests));
  jw.u32("ignored", (uint32_t)(ignored));
  jw.u32("dropped", (uint32_t)(dropped));
  jw.boolean("rawTriggered", rawTriggered);
  jw.u32("rawTriggerMs", (uint32_t)(rawTriggerMs));
  jw.u32("rawRingStartIndex", (uint32_t)(rawPreStartIndex));
  jw.u32("rawRingFrames", (uint32_t)(rawPreFrameCount));
  jw.u32("rawRingCapacity", (uint32_t)(RESEARCH_CAPTURE_RAW_PRE_CAPACITY));
  jw.fixed("rawRingUsagePct", (int32_t)rawRingUsagePermille, 1u);
  jw.u32("rawArchiveFrames", (uint32_t)(rawArchiveCount));
  jw.u32("rawArchiveCapacity", (uint32_t)(RESEARCH_CAPTURE_RAW_ARCHIVE_CAPACITY));
  jw.fixed("rawArchiveUsagePct", (int32_t)rawArchiveUsagePermille, 1u);
  jw.u32("rawEvicted", (uint32_t)(rawEvicted));
  jw.u32("rawPreCoverageMs", (uint32_t)(rawPreCoverageMs));
  jw.boolean("rawPreReady", rawPreReady);
  jw.boolean("rawManualPreReady", rawManualPreReady);
  jw.u32("autoQualifiedTransitions", (uint32_t)(autoQualifiedTransitions));
  jw.u32("autoTriggerCount", (uint32_t)(autoTriggerCount));
  jw.u32("autoRejectLane", (uint32_t)(autoRejectLane));
  jw.u32("autoRejectWarmup", (uint32_t)(autoRejectWarmup));
  jw.u32("autoRejectBusy", (uint32_t)(autoRejectBusy));
  jw.u32("autoMergedEvents", (uint32_t)(autoMergedEvents));
  jw.u32("autoOpenCount", (uint32_t)(autoOpenCount));
  jw.u32("autoBlockedCount", (uint32_t)(autoBlockedCount));
  jw.u32("autoLastTriggerAgeMs", (uint32_t)((autoLastTriggerMs ? now - autoLastTriggerMs : 999999UL)));
  jw.string("autoLastEvent", researchCaptureAutoEventName(autoLastEvent));
  jw.u32("autoLastFrom", (uint32_t)(autoLastFrom));
  jw.u32("autoLastTo", (uint32_t)(autoLastTo));
  jw.string("autoLastFromName", autoLastFrom == 0xFF ? "NONE" : alcStateName(autoLastFrom));
  jw.string("autoLastToName", autoLastTo == 0xFF ? "NONE" : alcStateName(autoLastTo));
  jw.u32("rawPreMs", (uint32_t)(rawRequiredPreMs));
  jw.u32("rawPostMs", (uint32_t)(rawPostMs));
  jw.boolean("usingPsram", psram);
  jw.u32("memoryBytes", (uint32_t)(memoryBytes));
  jw.u32("psramTotalBytes", (uint32_t)(psramTotalBytes));
  jw.u32("psramFreeBytes", (uint32_t)(psramFreeBytes));
  jw.string("snapshotPlan", rawMode
      ? (mode == RESEARCH_CAPTURE_MODE_ULC_CONFIRM
          ? "ULC CONFIRM targeted RX · PRE 3s + trigger + POST 7s · 6 IDs · CAN 1 + CAN 2 + CAN 3"
          : mode == RESEARCH_CAPTURE_MODE_RAW_AUTO_ALC
            ? "RAW AUTO LEFT OPEN 6/8 ↔ BLOCKED other state · PRE 2s + POST 2s · manual C/D PRE 5s + POST 2s"
            : "RAW RX ring PRE 5s + trigger + POST 2s · auto re-arm")
      : "rolling snapshot PRE + trigger + selected POST");
  jw.boolean("alcValid", alcValid);
  jw.u32("alcRaw", (uint32_t)(alcRaw));
  jw.string("alcName", alcValid ? alcStateName(alcRaw) : "NO DATA");
  jw.u32("alcAgeMs", (uint32_t)(alcAge));
  jw.boolean("lane239Valid", laneValid);
  jw.u32("lane239AgeMs", (uint32_t)(laneAge));
  jw.u32("leftLaneExists", (uint32_t)(leftLaneExists));
  jw.u32("rightLaneExists", (uint32_t)(rightLaneExists));
  jw.u32("leftLineUsageRaw", (uint32_t)(leftLineUsage));
  jw.u32("rightLineUsageRaw", (uint32_t)(rightLineUsage));
  jw.u32("leftForkRaw", (uint32_t)(leftFork));
  jw.u32("rightForkRaw", (uint32_t)(rightFork));
  jw.fixed("virtualLaneWidth", virtualLaneWidthX10000, 4u);
  jw.u32("laneViewRange", (uint32_t)(laneViewRange));
  jw.fixed("virtualLaneC0", virtualLaneC0X10000, 4u);
  jw.fixed("virtualLaneC1", virtualLaneC1X100000, 5u);
  jw.fixed("virtualLaneC2", virtualLaneC2X1000000, 6u);
  jw.finish();
  return j;
}

static void httpResearchCaptureStats() {
  server.send(200, "application/json", researchCaptureStatsToJson());
}

static void httpResearchCaptureStart() {
  const uint8_t slot = server.hasArg("slot") ? researchCaptureParseSlot(server.arg("slot")) : RESEARCH_CAPTURE_LABEL_NONE;
  if (slot >= RESEARCH_CAPTURE_LABEL_SLOTS) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"slot must be A, B, C or D\"}");
    return;
  }
  const bool ok = researchCaptureRequest(slot);
  server.send(ok ? 202 : 409, "application/json", researchCaptureStatsToJson());
}

static void httpResearchCaptureLabels() {
  if (!server.hasArg("slot") || !server.hasArg("label")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"slot and label are required\"}");
    return;
  }
  const uint8_t slot = researchCaptureParseSlot(server.arg("slot"));
  const String label = server.arg("label");
  if (slot >= RESEARCH_CAPTURE_LABEL_SLOTS || !researchCaptureSetLabel(slot, label)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"label must be 1-63 UTF-8 bytes\"}");
    return;
  }
  server.send(200, "application/json", researchCaptureStatsToJson());
}


static void httpResearchCaptureConfig() {
  if (!server.hasArg("preMs") || !server.hasArg("postMs")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"preMs and postMs are required\"}");
    return;
  }
  const uint32_t preMs = (uint32_t)server.arg("preMs").toInt();
  const uint32_t postMs = (uint32_t)server.arg("postMs").toInt();
  if (!researchCapturePreWindowSupported(preMs) || !researchCapturePostWindowSupported(postMs)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"PRE must be 2000/5000/10000/15000 ms and POST 2000/5000/10000 ms\"}");
    return;
  }
  if (!researchCaptureSetConfig(preMs, postMs)) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"capture busy or NVS write failed\"}");
    return;
  }
  server.send(200, "application/json", researchCaptureStatsToJson());
}

static void httpResearchCaptureMode() {
  if (!server.hasArg("mode")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"mode is required\"}");
    return;
  }
  String raw = server.arg("mode");
  raw.trim(); raw.toUpperCase();
  uint8_t mode = 0xFF;
  if (raw == "SNAPSHOT" || raw == "0") mode = RESEARCH_CAPTURE_MODE_SNAPSHOT;
  else if (raw == "RAW_TRANSITION" || raw == "RAW" || raw == "1") mode = RESEARCH_CAPTURE_MODE_RAW_TRANSITION;
  if (mode == 0xFF) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"mode must be SNAPSHOT or RAW_TRANSITION\"}");
    return;
  }
  if (!researchCaptureSetMode(mode)) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"capture busy or NVS write failed\"}");
    return;
  }
  server.send(200, "application/json", researchCaptureStatsToJson());
}

static void httpResearchCaptureReset() {
  portENTER_CRITICAL(&researchCaptureMux);
  const bool exporting = researchCaptureExporting;
  portEXIT_CRITICAL(&researchCaptureMux);
  if (exporting) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"CSV export active\"}");
    return;
  }
  researchCaptureReset();
  server.send(200, "application/json", researchCaptureStatsToJson());
}

static void researchCaptureCsvHex(const uint8_t *data, uint8_t dlc, char *out, size_t outLen) {
  // Preserve the existing CSV formatter's conservative small-buffer limit.
  const size_t fitting = outLen > 4u ? (outLen - 4u) / 3u + 1u : 0u;
  size_t count = dlc > 8u ? 8u : dlc;
  if (count > fitting) count = fitting;
  formatHexBytesPure(data, count, out, outLen);
}

static void researchCaptureCsvQuote(const char *in, char *out, size_t outLen) {
  if (!out || outLen < 3) return;
  size_t pos = 0;
  out[pos++] = '"';
  for (const char *p = in ? in : ""; *p && pos + 3 < outLen; ++p) {
    if (*p == '"') out[pos++] = '"';
    out[pos++] = *p;
  }
  out[pos++] = '"';
  out[pos] = '\0';
}

static constexpr size_t RESEARCH_CAPTURE_CSV_CHUNK_BYTES = 8192;

static inline void researchCaptureCsvFlush(String &chunk) {
  if (!chunk.length()) return;
  server.sendContent(chunk.c_str(), chunk.length());
  chunk.remove(0);
}

static inline void researchCaptureCsvAppend(String &chunk, const char *line) {
  if (!line || !line[0]) return;
  const size_t len = strlen(line);
  if (chunk.length() && chunk.length() + len > RESEARCH_CAPTURE_CSV_CHUNK_BYTES) {
    researchCaptureCsvFlush(chunk);
  }
  if (len >= RESEARCH_CAPTURE_CSV_CHUNK_BYTES) {
    server.sendContent(line, len);
    return;
  }
  chunk.concat(line, len);
}

static inline void researchCaptureCsvEndExport() {
  portENTER_CRITICAL(&researchCaptureMux);
  researchCaptureExporting = false;
  portEXIT_CRITICAL(&researchCaptureMux);
}

static uint32_t researchCaptureCsvExportRows(uint8_t mode, uint32_t count, uint16_t rawCompleted,
                                             const ResearchCaptureEntry *entries,
                                             const ResearchCaptureRawEntry *archive) {
  if (researchCaptureModeIsRaw(mode)) {
    if (!archive || rawCompleted == 0) return 0;
    const uint16_t exportSegments = rawCompleted > RESEARCH_CAPTURE_RAW_MAX_SEGMENTS
        ? RESEARCH_CAPTURE_RAW_MAX_SEGMENTS : rawCompleted;
    uint32_t rows = 0;
    for (uint16_t seg = 1; seg <= exportSegments; seg++) {
      const ResearchCaptureSegmentMeta meta = researchCaptureSegments[seg - 1U];
      if (meta.rawFrameCount == 0) continue;
      const uint32_t end = meta.rawStartIndex + meta.rawFrameCount;
      if (end > RESEARCH_CAPTURE_RAW_ARCHIVE_CAPACITY) continue;
      rows += meta.rawFrameCount;
    }
    return rows;
  }

  if (!entries) return 0;
  uint32_t rows = 0;
  for (uint32_t i = 0; i < count; i++) {
    const uint16_t segment = entries[i].segment;
    if (segment != 0 && segment <= RESEARCH_CAPTURE_MAX_SEGMENTS) rows++;
  }
  return rows;
}

static void httpResearchCaptureCsv() {
  uint8_t state, mode;
  uint32_t count;
  uint16_t rawCompleted;
  ResearchCaptureEntry *entries;
  ResearchCaptureRawEntry *archive;

  // Freeze only archive-mutating operations while exporting. RX observation and
  // the independent RAW PRE ring continue running; completed archive rows are
  // immutable until this flag is cleared.
  portENTER_CRITICAL(&researchCaptureMux);
  state = researchCaptureState;
  if (state == RESEARCH_CAPTURE_CAPTURING || researchCaptureExporting ||
      researchCaptureSnapshotBusy || researchCaptureRawCopyPendingLocked()) {
    portEXIT_CRITICAL(&researchCaptureMux);
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"capture or CSV export still active\"}");
    return;
  }
  researchCaptureExporting = true;
  mode = researchCaptureMode;
  count = researchCaptureCount;
  rawCompleted = researchCaptureCompletedSegments;
  entries = researchCaptureEntries;
  archive = researchCaptureRawArchiveBase();
  portEXIT_CRITICAL(&researchCaptureMux);

  const uint32_t exportRows = researchCaptureCsvExportRows(mode, count, rawCompleted, entries, archive);
  server.sendHeader("X-P4-CAN-CSV-Rows", String((unsigned long)exportRows));
  server.sendHeader("Content-Disposition", "attachment; filename=CAN_Research_Capture.csv");
  server.sendHeader("Cache-Control", "no-store");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/csv", "");
  server.sendContent("segment_id,label_slot,label,phase,relative_ms,trigger_uptime_ms,snapshot_uptime_ms,frame_age_ms,physical_bus,bus_role,source,tx_ok,id,dlc,raw\n");

  String chunk;
  chunk.reserve(RESEARCH_CAPTURE_CSV_CHUNK_BYTES);
  char line[640];

  if (researchCaptureModeIsRaw(mode)) {
    if (rawCompleted == 0 || !archive) {
      server.sendContent("# RAW capture has no completed segment yet\n");
      server.sendContent("", 0);
      researchCaptureCsvEndExport();
      return;
    }

    const uint16_t exportSegments = rawCompleted > RESEARCH_CAPTURE_RAW_MAX_SEGMENTS
        ? RESEARCH_CAPTURE_RAW_MAX_SEGMENTS : rawCompleted;
    for (uint16_t seg = 1; seg <= exportSegments; seg++) {
      // Completed segment metadata and archive rows cannot be mutated while
      // researchCaptureExporting is true, so no per-row critical section is needed.
      const ResearchCaptureSegmentMeta meta = researchCaptureSegments[seg - 1U];
      if (meta.rawFrameCount == 0) continue;

      char quotedLabel[(RESEARCH_CAPTURE_LABEL_BYTES * 2) + 4];
      researchCaptureCsvQuote(meta.label, quotedLabel, sizeof(quotedLabel));
      const uint32_t end = meta.rawStartIndex + meta.rawFrameCount;
      if (end > RESEARCH_CAPTURE_RAW_ARCHIVE_CAPACITY) continue;

      snprintf(line, sizeof(line),
               "#segment_summary,segment_id=%u,label_slot=%s,label=%s,trigger_alc_from=%d,trigger_alc_to=%d,left_lane_exists=%d,left_line_usage=%d,right_lane_exists=%d,das_state=%d,road_class=%d,gps_road_match=%d,nav_route_active=%d,controlled_access=%d,left_off_ramp=%d,right_off_ramp=%d,road_age_ms=%ld\n",
               (unsigned)seg, researchCaptureLabelSlotName(meta.labelSlot), quotedLabel,
               meta.triggerAlcFrom == 0xFF ? -1 : (int)meta.triggerAlcFrom,
               meta.triggerAlcTo == 0xFF ? -1 : (int)meta.triggerAlcTo,
               meta.triggerLeftLaneExists == 0xFF ? -1 : (int)meta.triggerLeftLaneExists,
               meta.triggerLeftLineUsage == 0xFF ? -1 : (int)meta.triggerLeftLineUsage,
               meta.triggerRightLaneExists == 0xFF ? -1 : (int)meta.triggerRightLaneExists,
               meta.triggerDasState == 0xFF ? -1 : (int)meta.triggerDasState,
               meta.triggerRoadClass == 0xFF ? -1 : (int)meta.triggerRoadClass,
               meta.triggerGpsRoadMatch == 0xFF ? -1 : (int)meta.triggerGpsRoadMatch,
               meta.triggerNavRouteActive == 0xFF ? -1 : (int)meta.triggerNavRouteActive,
               meta.triggerControlledAccess == 0xFF ? -1 : (int)meta.triggerControlledAccess,
               meta.triggerLeftOffRamp == 0xFF ? -1 : (int)meta.triggerLeftOffRamp,
               meta.triggerRightOffRamp == 0xFF ? -1 : (int)meta.triggerRightOffRamp,
               meta.triggerRoadAgeMs == 0xFFFFFFFFUL ? -1L : (long)meta.triggerRoadAgeMs);
      researchCaptureCsvAppend(chunk, line);

      for (uint32_t i = 0; i < meta.rawFrameCount; i++) {
        const ResearchCaptureRawEntry e = archive[meta.rawStartIndex + i];
        const int32_t rel = (int32_t)(e.timestampMs - meta.triggerMs);
        const char *phase = rel < 0 ? "RAW_PRE" : (rel == 0 ? "RAW_TRIGGER_MS" : "RAW_POST");
        const char *physicalBus = researchCapturePhysicalBusName(e.bus);
        const char *busRole = researchCaptureProfileBusName(e.bus);
        const char *source = "RX";
        const int txOk = -1;
        char raw[32]; researchCaptureCsvHex(e.data, e.dlc, raw, sizeof(raw));
        snprintf(line, sizeof(line), "%u,%s,%s,%s,%ld,%lu,%lu,0,%s,%s,%s,%d,0x%03X,%u,\"%s\"\n",
                 (unsigned)seg, researchCaptureLabelSlotName(meta.labelSlot), quotedLabel, phase, (long)rel,
                 (unsigned long)meta.triggerMs, (unsigned long)e.timestampMs, physicalBus, busRole, source, txOk,
                 (unsigned)e.id, (unsigned)e.dlc, raw);
        researchCaptureCsvAppend(chunk, line);
        if ((i & 0x3FFU) == 0x3FFU) vTaskDelay(1);
      }
    }
    researchCaptureCsvFlush(chunk);
    server.sendContent("", 0);
    researchCaptureCsvEndExport();
    return;
  }

  // SNAPSHOT CSV path. Export guard keeps entries and segment metadata stable.
  if (!entries) {
    server.sendContent("# Snapshot capture buffer unavailable\n");
    server.sendContent("", 0);
    researchCaptureCsvEndExport();
    return;
  }
  uint16_t lastSummarySegment = 0;
  for (uint32_t i = 0; i < count; i++) {
    const ResearchCaptureEntry e = entries[i];
    if (e.segment == 0 || e.segment > RESEARCH_CAPTURE_MAX_SEGMENTS) continue;

    const ResearchCaptureSegmentMeta meta = researchCaptureSegments[e.segment - 1U];
    if (lastSummarySegment != e.segment) {
      lastSummarySegment = e.segment;
      char summaryLabel[(RESEARCH_CAPTURE_LABEL_BYTES * 2) + 4];
      researchCaptureCsvQuote(meta.label, summaryLabel, sizeof(summaryLabel));
      snprintf(line, sizeof(line),
               "#segment_summary,segment_id=%u,label_slot=%s,label=%s,trigger_alc_from=%d,trigger_alc_to=%d,left_lane_exists=%d,left_line_usage=%d,right_lane_exists=%d,das_state=%d,road_class=%d,gps_road_match=%d,nav_route_active=%d,controlled_access=%d,left_off_ramp=%d,right_off_ramp=%d,road_age_ms=%ld\n",
               (unsigned)e.segment, researchCaptureLabelSlotName(meta.labelSlot), summaryLabel,
               meta.triggerAlcFrom == 0xFF ? -1 : (int)meta.triggerAlcFrom,
               meta.triggerAlcTo == 0xFF ? -1 : (int)meta.triggerAlcTo,
               meta.triggerLeftLaneExists == 0xFF ? -1 : (int)meta.triggerLeftLaneExists,
               meta.triggerLeftLineUsage == 0xFF ? -1 : (int)meta.triggerLeftLineUsage,
               meta.triggerRightLaneExists == 0xFF ? -1 : (int)meta.triggerRightLaneExists,
               meta.triggerDasState == 0xFF ? -1 : (int)meta.triggerDasState,
               meta.triggerRoadClass == 0xFF ? -1 : (int)meta.triggerRoadClass,
               meta.triggerGpsRoadMatch == 0xFF ? -1 : (int)meta.triggerGpsRoadMatch,
               meta.triggerNavRouteActive == 0xFF ? -1 : (int)meta.triggerNavRouteActive,
               meta.triggerControlledAccess == 0xFF ? -1 : (int)meta.triggerControlledAccess,
               meta.triggerLeftOffRamp == 0xFF ? -1 : (int)meta.triggerLeftOffRamp,
               meta.triggerRightOffRamp == 0xFF ? -1 : (int)meta.triggerRightOffRamp,
               meta.triggerRoadAgeMs == 0xFFFFFFFFUL ? -1L : (long)meta.triggerRoadAgeMs);
      researchCaptureCsvAppend(chunk, line);
    }
    const char *phase = e.relativeMs < 0 ? "PRE_STATE" : (e.relativeMs == 0 ? "TRIGGER_STATE" : "POST_STATE");
    const char *physicalBus = researchCapturePhysicalBusName(e.bus);
    const char *busRole = researchCaptureProfileBusName(e.bus);
    const bool isTx = (e.flags & RESEARCH_CAPTURE_FLAG_TX) != 0;
    const int txOk = isTx ? ((e.flags & RESEARCH_CAPTURE_FLAG_TX_OK) != 0 ? 1 : 0) : -1;
    const int64_t snapMs = (int64_t)meta.triggerMs + (int64_t)e.relativeMs;
    char raw[32]; researchCaptureCsvHex(e.data, e.dlc, raw, sizeof(raw));
    char quotedLabel[(RESEARCH_CAPTURE_LABEL_BYTES * 2) + 4];
    researchCaptureCsvQuote(meta.label, quotedLabel, sizeof(quotedLabel));
    snprintf(line, sizeof(line), "%u,%s,%s,%s,%d,%lu,%lld,%u,%s,%s,%s,%d,0x%03X,%u,\"%s\"\n",
             (unsigned)e.segment, researchCaptureLabelSlotName(meta.labelSlot), quotedLabel, phase, (int)e.relativeMs,
             (unsigned long)meta.triggerMs, (long long)snapMs, (unsigned)e.frameAgeMs,
             physicalBus, busRole, isTx ? "P4-CAN_TX" : "RX", txOk, (unsigned)e.id, (unsigned)e.dlc, raw);
    researchCaptureCsvAppend(chunk, line);
    if ((i & 0x3FFU) == 0x3FFU) vTaskDelay(1);
  }
  researchCaptureCsvFlush(chunk);
  server.sendContent("", 0);
  researchCaptureCsvEndExport();
}


// ─── Universal Driver Monitoring Capture · read-only CAN A/B research ──────
static uint8_t driverMonitorParseSlot(const String &rawIn) {
  String raw = rawIn;
  raw.trim(); raw.toUpperCase();
  if (raw.length() != 1) return DRIVER_MONITOR_LABEL_NONE;
  const char c = raw[0];
  return (c >= 'A' && c <= 'F') ? (uint8_t)(c - 'A') : DRIVER_MONITOR_LABEL_NONE;
}

static void httpDriverMonitorStats() {
  server.send(200, "application/json", driverMonitorCaptureStatsToJson());
}

static void httpDriverMonitorStart() {
  if (!httpRequireLab()) return;
  const uint8_t slot = server.hasArg("slot") ? driverMonitorParseSlot(server.arg("slot")) : DRIVER_MONITOR_LABEL_NONE;
  if (slot >= DRIVER_MONITOR_LABEL_COUNT) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"slot must be A-F\"}");
    return;
  }
  const bool ok = driverMonitorCaptureRequest(slot);
  server.send(ok ? 202 : 409, "application/json", driverMonitorCaptureStatsToJson());
}

static void httpDriverMonitorReset() {
  if (!httpRequireLab()) return;
  driverMonitorCaptureReset();
  server.send(200, "application/json", driverMonitorCaptureStatsToJson());
}

static void httpDriverMonitorCsv() {
  if (!httpRequireLab()) return;

  uint16_t count = 0;
  if (!driverMonitorCaptureBeginExport(&count)) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"capture or CSV export still active\"}");
    return;
  }

  server.sendHeader("X-P4-CAN-CSV-Rows", String((unsigned)count));
  server.sendHeader("Content-Disposition", "attachment; filename=Driver_Monitoring_Capture.csv");
  server.sendHeader("Cache-Control", "no-store");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/csv", "");
  server.sendContent("segment,label,label_name,phase,relative_ms,uptime_ms,physical_bus,bus_role,can_id,dlc,raw,driver_interaction_raw,driver_interaction_name,das_hands_on_raw,epas_hands_on_raw,epas_torque_nm\n");

  char line[520];
  char raw[32];
  char epasTorque[20];
  for (uint16_t i = 0; i < count; i++) {
    DriverMonitorRecord r = {};
    if (!driverMonitorCaptureCopyRecord(i, &r)) continue;
    researchCaptureCsvHex(r.sample.data, r.sample.dlc, raw, sizeof(raw));
    const char *phase = r.relativeMs < 0 ? "PRE" : (r.relativeMs == 0 ? "TRIGGER" : "POST");
    const uint8_t interaction = (r.sample.id == DRIVER_MONITOR_ID_STATUS2)
        ? driver_monitor_capture_pure::driverMonitorInteractionLevelPure(r.sample.data, r.sample.dlc) : 0xFF;
    const int interactionRaw = interaction == 0xFF ? -1 : (int)interaction;
    const char *interactionName = interaction == 0xFF ? "" : driverMonitorInteractionName(interaction);
    const uint8_t dasHands = (r.sample.id == DRIVER_MONITOR_ID_DAS_STATUS)
        ? driver_monitor_capture_pure::driverMonitorDasHandsOnPure(r.sample.data, r.sample.dlc) : 0xFF;
    const uint8_t epasHands = (r.sample.id == DRIVER_MONITOR_ID_EPAS_STATUS)
        ? driver_monitor_capture_pure::driverMonitorEpasHandsOnPure(r.sample.data, r.sample.dlc) : 0xFF;
    const int16_t epasCenti = (r.sample.id == DRIVER_MONITOR_ID_EPAS_STATUS)
        ? driver_monitor_capture_pure::driverMonitorEpasTorqueCentiNmPure(r.sample.data, r.sample.dlc) : INT16_MIN;
    epasTorque[0] = '\0';
    if (epasCenti != INT16_MIN) (void)formatCentiPure((int32_t)epasCenti, epasTorque, sizeof(epasTorque));
    snprintf(line, sizeof(line), "%u,%s,%s,%s,%ld,%lu,%s,%s,0x%03X,%u,\"%s\",%d,%s,%d,%d,%s\n",
             (unsigned)r.segment, driverMonitorLabelSlotName(r.label), driverMonitorLabelName(r.label), phase,
             (long)r.relativeMs, (unsigned long)r.sample.ms, driverMonitorPhysicalBusName(r.sample.bus),
             driverMonitorProfileBusName(r.sample.bus), (unsigned)r.sample.id, (unsigned)r.sample.dlc, raw,
             interactionRaw, interactionName, dasHands == 0xFF ? -1 : (int)dasHands,
             epasHands == 0xFF ? -1 : (int)epasHands, epasTorque);
    server.sendContent(line);
    if ((i & 0x7FU) == 0x7FU) vTaskDelay(1);
  }
  server.sendContent("", 0);
  driverMonitorCaptureEndExport();
}

static void httpSystemStats() {
  const String section = server.hasArg("section") ? server.arg("section") : String();
  if (!systemStatsSectionValid(section.c_str())) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"unknown-system-section\"}");
    return;
  }
  const String view = server.hasArg("view") ? server.arg("view") : String();
  if (server.hasArg("view")) {
    const bool canSection = section == "can1" || section == "can2" || section == "can3";
    const bool validView = view == "status" || view == "traffic" || view == "errors" || view == "recovery";
    if (!canSection || !validView) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"unknown-can-view\"}");
      return;
    }
  }
  server.send(200, "application/json", systemStatsToJson(section.c_str(), view.c_str()));
}



// ─── Universal v3.3 profile / feature policy APIs ───────────────────
static void writeProfileCapabilityJson(JsonWriterArduino &jw) {
  jw.boolean("nagSupported", activeProfileNagSupported());
  jw.boolean("nagTorqueSupported", activeProfileNagTorqueSupported());
  jw.boolean("nagTsl9Supported", activeProfileNagTsl9Supported());
  jw.boolean("advancedEapSupported", activeProfileAdvancedEapSupported());
  jw.boolean("pedalMapSupported", activeProfilePedalMapSupported());
  jw.boolean("apDriveProfileSupported", activeProfileApDriveProfileSupported());
  jw.boolean("preheatSupported", activeProfilePreheatSupported());
  jw.boolean("apDriveProfile", activeProfileApDriveProfileSupported() && apDriveProfileEnabled);
  jw.u32("apDriveProfileRegenRaw", apDriveProfileRegenRaw);
  jw.string("apDriveProfileRegenName", apDriveRegenNamePure(apDriveProfileRegenRaw));
  jw.boolean("bodyControlsSupported", activeProfileBodyControlsSupported());
  jw.boolean("euUnlockSupported", activeProfileEuUnlockSupported());
}

static String vehicleProfileStatusJson() {
  String j;
  j.reserve(560);
  JsonWriterArduino jw(j);
  p4CanWriteStatus(jw);
  jw.string("fwVersion", FW_VERSION);
  jw.boolean("ok", true);
  jw.boolean("setupMode", vehicleProfileSetupMode);
  jw.boolean("nvsError", vehicleProfileNvsError);
  jw.boolean("migrationNotice", vehicleProfileMigrationNotice);
  jw.u32("profile", activeVehicleProfile);
  jw.string("profileName", vehicleProfileName(activeVehicleProfile));
  jw.u32("topology", activeVehicleTopology);
  jw.string("topologyName", vehicleProfileTopologyName(activeVehicleTopology));
  jw.string("canA", activeProfileCanAName());
  jw.string("canB", activeProfileCanBName());
  jw.string("canExtra", p4CanRoleName(p4CanBusExtra()));
  jw.u32("routeABus", p4CanBusA()+1);
  jw.u32("routeBBus", p4CanBusB()+1);
  jw.u32("turn", activeTurnSignalVariant);
  jw.string("turnName", turnSignalVariantName(activeTurnSignalVariant));
  writeProfileCapabilityJson(jw);
  jw.finish();
  return j;
}

static String v3FeaturePolicyJson() {
  const bool doorCancelReported = (activeProfileBodyControlsSupported() || activeProfileIsYl()) && doorOpenCancelEnabled;
  String j;
  j.reserve(390);
  JsonWriterArduino jw(j);
  jw.boolean("ok", true);
  jw.boolean("lab", labMenuEnabled);
  jw.boolean("preheat", preheatMenuEnabled);
  jw.boolean("doorCancel", doorCancelReported);
  writeProfileCapabilityJson(jw);
  jw.boolean("s3xy", false);
  jw.finish();
  return j;
}

static bool httpBoolArg(const char *name, bool &out) {
  if (!server.hasArg(name)) return false;
  const String value = server.arg(name);
  return parseHttpBoolPure(value.c_str(), value.length(), out, HttpBoolPolicy::StrictAliases);
}

static bool httpDecimalU16InRange(const String &raw, uint16_t minimum,
                                  uint16_t maximum, uint16_t &out) {
  if (raw.length() == 0u) return false;
  uint32_t value = 0u;
  for (size_t i = 0; i < raw.length(); ++i) {
    const char ch = raw.charAt(i);
    if (ch < '0' || ch > '9') return false;
    value = value * 10u + (uint32_t)(ch - '0');
    if (value > maximum) return false;
  }
  if (value < minimum) return false;
  out = (uint16_t)value;
  return true;
}

static void httpProfileStatus() {
  server.send(200, "application/json", vehicleProfileStatusJson());
}

static String driverMonitoringControlJson() {
  String json;
  JsonWriterArduino jw(json);
  jw.boolean("enabled", driverMonitoringControlSnapshot());
  jw.boolean("supported", activeProfileDmsNagSupported());
  jw.boolean("active", r79DmsControlActive());
  jw.finish();
  return json;
}

static void httpDriverMonitoringControlConfig() {
  server.send(200, "application/json", driverMonitoringControlJson());
}

static void httpDriverMonitoringControlUpdate() {
  bool enabled;
  if (server.args() != 1 || !httpBoolArg("enabled", enabled)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid enabled\"}");
    return;
  }
  if (enabled && !activeProfileDmsNagSupported()) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"driver monitoring control unavailable for current profile\"}");
    return;
  }
  if (!driverMonitoringControlApply(enabled)) {
    server.send(503, "application/json", "{\"ok\":false,\"error\":\"save failed\"}");
    return;
  }
  server.send(200, "application/json", driverMonitoringControlJson());
}

static String isaSuppressionControlJson() {
  uint32_t modified, txOk, txFail;
  portENTER_CRITICAL(&isaSuppressionControlMux);
  modified = isaSuppressionModified;
  txOk = isaSuppressionTxOk;
  txFail = isaSuppressionTxFail;
  portEXIT_CRITICAL(&isaSuppressionControlMux);
  String json;
  JsonWriterArduino jw(json);
  jw.boolean("enabled", isaSuppressionControlSnapshot());
  jw.boolean("supported", activeProfileIsaSuppressionSupported());
  jw.boolean("active", isaSuppressionControlActive());
  jw.string("route", activeProfileIsYl()
      ? "PARTY_0x399" : "CHASSIS_0x399");
  jw.u32("modified", modified);
  jw.u32("txOk", txOk);
  jw.u32("txFail", txFail);
  jw.finish();
  return json;
}

static void httpIsaSuppressionControlConfig() {
#if P4_MY22_LEAN
  server.send(200, "application/json", "{\"ok\":true,\"supported\":false,\"enabled\":false,\"note\":\"disabled-in-my22-lean\"}");
#else
  server.send(200, "application/json", isaSuppressionControlJson());
#endif
}

static void httpIsaSuppressionControlUpdate() {
#if P4_MY22_LEAN
  server.send(409, "application/json", "{\"ok\":false,\"supported\":false,\"error\":\"disabled-in-my22-lean\"}");
#else
  bool enabled;
  if (server.args() != 1 || !httpBoolArg("enabled", enabled)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid enabled\"}");
    return;
  }
  if (enabled && !activeProfileIsaSuppressionSupported()) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"ISA suppression unavailable for current profile\"}");
    return;
  }
  if (!isaSuppressionControlApply(enabled)) {
    server.send(503, "application/json", "{\"ok\":false,\"error\":\"save failed\"}");
    return;
  }
  server.send(200, "application/json", isaSuppressionControlJson());
#endif
}

static String continuousApControlJson(){
  const uint32_t now=(uint32_t)millis(),epoch=canTxEpochSnapshot();
  portENTER_CRITICAL(&continuousApMux);
  const auto cfg=continuousApConfig;const auto status=continuousApFsm.status();
  auto inputs=continuousApInputsLocked(now,epoch,false);
  // Do not hide an observed stale/invalid primary behind an unseen fallback.
  // These diagnostic-only substitutions cannot satisfy freshness if control
  // selection rejected the primary, and never affect the transmission inputs.
  if(!inputs.gear.seen&&continuousApGear118.seen)inputs.gear=continuousApGear118;
  if(inputs.topology==VEHICLE_TOPOLOGY_TRIPLE_STANDARD&&!inputs.torque.seen&&continuousApTorqueS.seen)inputs.torque=continuousApTorqueS;
  // Diagnostics describe the selected method even while an old adapter releases.
  inputs.control=cfg.method==ContApMethod::StalkDouble?continuousApStalkControl:continuousApScrollControl;
  portEXIT_CRITICAL(&continuousApMux);
  const auto route=continuousApGestureRoutePure(inputs.profile,inputs.topology,cfg.method);
  const bool stalk=vehicleProfileContinuousApMethodSupported(inputs.profile,inputs.topology,1);
  const bool single=vehicleProfileContinuousApMethodSupported(inputs.profile,inputs.topology,2);
  const bool doubleClick=vehicleProfileContinuousApMethodSupported(inputs.profile,inputs.topology,3);
  String json;JsonWriterArduino jw(json);
  jw.boolean("enabled",cfg.enabled);jw.u32("method",(uint8_t)cfg.method);
  jw.boolean("effectiveEnabled",cfg.enabled&&route!=ContApRoute::None);
  jw.boolean("supported",stalk||single||doubleClick);
  jw.boolean("stalkSupported",stalk);jw.boolean("scrollSingleSupported",single);jw.boolean("scrollDoubleSupported",doubleClick);
  jw.string("supportReason",stalk||single||doubleClick?"Select a supported method that matches your vehicle's Autopilot setting.":"Unavailable for this vehicle connection. Body + Chassis is required for Continuous AP.");
  jw.string("route",route==ContApRoute::BodyA?"Body CAN A":route==ContApRoute::ChassisB?"Chassis CAN B":"Unavailable");
  jw.string("state",continuousApStateName(status.state));jw.string("blockedReason",continuousApReasonName(status.reason));
  jw.string("lastCancelReason",status.lastCancelReason==ContApReason::None?"None":continuousApReasonName(status.lastCancelReason));
  jw.string("signalReadiness",continuousApSignalReadinessPure(inputs));
  const ContApObservation observations[]={inputs.ap,inputs.turn,inputs.brake,inputs.gear,inputs.torque,inputs.control};
  const char *prefixes[]={"rxAp","rxTurn","rxBrake","rxGear","rxTorque","rxControl"};
  const uint32_t limits[]={1000,350,250,1000,250,continuousApInputFreshLimitPure(cfg.method)};
  for(unsigned n=0;n<6;++n){
    const auto &sample=observations[n];char key[32],value[48];
    snprintf(key,sizeof(key),"%sStatus",prefixes[n]);jw.string(key,continuousApRxStatusPure(sample,now,epoch,limits[n]));
    snprintf(key,sizeof(key),"%sAgeMs",prefixes[n]);jw.u32(key,sample.seen?(uint32_t)(now-sample.rxMs):UINT32_MAX);
    snprintf(key,sizeof(key),"%sValue",prefixes[n]);
    if(!sample.seen)snprintf(value,sizeof(value),"—");
    else if(n==4)snprintf(value,sizeof(value),"%.2f Nm",sample.value/100.0);
    else if(n==5)snprintf(value,sizeof(value),"%s",sample.value==0?"Idle":sample.value==1?"Moving":"Pressed");
    else snprintf(value,sizeof(value),"%ld",(long)sample.value);
    jw.string(key,value);
    snprintf(key,sizeof(key),"%sId",prefixes[n]);
    const uint16_t expected[]={0x399,0x3f5,0x145,0x118,uint16_t(inputs.topology==VEHICLE_TOPOLOGY_TRIPLE_STANDARD?0x372:0x370),uint16_t(cfg.method==ContApMethod::StalkDouble?0x229:0x3c2)};
    snprintf(value,sizeof(value),"0x%03X",sample.sourceId?sample.sourceId:expected[n]);jw.string(key,value);
    snprintf(key,sizeof(key),"%sBus",prefixes[n]);
    jw.string(key,n==2?(sample.sourceRoute==ContApRoute::BodyA?"Body CAN A":sample.sourceRoute==ContApRoute::PartyA?"Party CAN A":sample.sourceRoute==ContApRoute::ChassisB?"Chassis CAN B":"CAN A / CAN B"):n==4?(inputs.topology==VEHICLE_TOPOLOGY_TRIPLE_STANDARD?"Body CAN A":"Party CAN A"):n==5?(route==ContApRoute::BodyA?"Body CAN A":route==ContApRoute::ChassisB?"Chassis CAN B":"Unavailable"):"Chassis CAN B");
  }
  jw.u32("attempts",status.attempts);jw.u32("txOk",status.txOk);jw.u32("txFail",status.txFail);jw.u32("cleanupSends",status.cleanupSends);
  jw.boolean("releasePending",status.releaseOwed);jw.boolean("cleanupUnconfirmed",status.cleanupUnconfirmed);jw.finish();return json;
}
static void httpContinuousApControlConfig(){server.send(200,"application/json",continuousApControlJson());}
static void httpContinuousApControlUpdate(){
  bool enabled;unsigned enabledArgs=0,methodArgs=0;
  for(int n=0;n<server.args();++n){
    const String name=server.argName(n);
    if(name=="enabled")++enabledArgs;else if(name=="method")++methodArgs;
    else {server.send(400,"application/json","{\"ok\":false,\"error\":\"unknown argument\"}");return;}
  }
  const String method=server.arg("method");
  if(server.args()!=2||enabledArgs!=1||methodArgs!=1||!httpBoolArg("enabled",enabled)||!(method=="0"||method=="1"||method=="2"||method=="3")){
    server.send(400,"application/json","{\"ok\":false,\"error\":\"invalid enabled or method\"}");return;
  }
  ContApConfig next{enabled,method=="1"?ContApMethod::StalkDouble:method=="2"?ContApMethod::ScrollSingle:method=="3"?ContApMethod::ScrollDouble:ContApMethod::Unset};
  if(enabled&&next.method==ContApMethod::Unset){server.send(400,"application/json","{\"ok\":false,\"error\":\"choose a method\"}");return;}
  if(enabled&&continuousApGestureRoutePure(activeVehicleProfile,activeVehicleTopology,next.method)==ContApRoute::None){server.send(409,"application/json","{\"ok\":false,\"error\":\"unsupported method\"}");return;}
  if(!continuousApControlApply(next)){server.send(503,"application/json","{\"ok\":false,\"error\":\"save failed\"}");return;}
  server.send(200,"application/json",continuousApControlJson());
}

static void httpFeatureStatus() {
  server.send(200, "application/json", v3FeaturePolicyJson());
}

// ─── 独立抓包（/api/capture/*）────────────────────────────────────────────
// 和 LAB 里的「研究抓包」无关：这里只有 开始 / 停止 / 清空 / 分页读 / 导出
// 五个动作。环缓冲，只读，绝不发帧。

static const char *ffCapBusName(uint8_t bus) {
  return bus == 0 ? "A" : (bus == 1 ? "B" : (bus == 2 ? "C" : "?"));
}

static String ffCapStatsJson() {
  String j = "{\"ok\":true,\"on\":";
  j += ffCapOn ? "true" : "false";
  j += ",\"exporting\":"; j += ffCapExporting ? "true" : "false";
  j += ",\"cap\":"; j += (unsigned long)ffCapCap;
  j += ",\"memKB\":"; j += (unsigned long)((ffCapCap * sizeof(FfCapEntry)) / 1024u);
  j += ",\"total\":"; j += (unsigned long)ffCapTotal;
  j += ",\"seq\":"; j += (unsigned long)ffCapSeq;
  j += ",\"busMask\":"; j += (unsigned int)ffCapBusMask;
  j += ",\"idFilter\":"; j += (unsigned int)ffCapId;
  j += ",\"ids\":\"";
  const uint8_t cnt = ffCapIdCount;
  for (uint8_t i = 0; i < cnt && i < FF_CAP_MAX_IDS; ++i) {
    if (i) j += ',';
    char hb[8];
    snprintf(hb, sizeof(hb), "%03X", (unsigned)ffCapIds[i]);
    j += hb;
  }
  j += "\""
       ",\"dedup\":"; j += ffCapDedup ? "true" : "false";
  j += ",\"skipped\":"; j += (unsigned long)ffCapDedupSkipped;
  j += ",\"dropped\":"; j += (unsigned long)__atomic_load_n(&ffCapDropped, __ATOMIC_RELAXED);
  j += ",\"psram\":"; j += ffCapPsram ? "true" : "false";
  j += ",\"startMs\":"; j += (unsigned long)ffCapStartMs;
  j += ",\"uptimeMs\":"; j += (unsigned long)millis();
  j += "}";
  return j;
}

static void httpCapStatus() { server.send(200, "application/json", ffCapStatsJson()); }

static void httpCapStart() {
  if (ffCapExporting) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"export-active\"}");
    return;
  }
  uint8_t mask = 0x07;
  if (server.hasArg("bus")) {
    String b = server.arg("bus");
    b.trim(); b.toUpperCase();
    mask = 0;
    if (b.indexOf('A') >= 0) mask |= 0x01;
    if (b.indexOf('B') >= 0) mask |= 0x02;
    if (b.indexOf('C') >= 0) mask |= 0x04;
  }
  uint16_t ids[FF_CAP_MAX_IDS];
  uint8_t idCount = 0;
  if (server.hasArg("id")) {
    String raw = server.arg("id");
    int pos = 0;
    const int len = raw.length();
    while (pos < len && idCount < FF_CAP_MAX_IDS) {
      while (pos < len && (raw[pos] == ',' || raw[pos] == ' ' || raw[pos] == ';' || raw[pos] == '\t')) pos++;
      if (pos >= len) break;
      int end = pos;
      while (end < len && raw[end] != ',' && raw[end] != ' ' && raw[end] != ';' && raw[end] != '\t') end++;
      String tok = raw.substring(pos, end);
      pos = end;
      if (tok.startsWith("0x") || tok.startsWith("0X")) tok = tok.substring(2);
      if (tok.length() > 0 && tok.length() <= 4) {
        bool hexOk = true;
        for (size_t i = 0; i < tok.length(); i++) {
          const char c = tok[i];
          if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f') || (c >= 'A' && c <= 'F'))) {
            hexOk = false;
            break;
          }
        }
        if (hexOk) {
          const unsigned long v = strtoul(tok.c_str(), nullptr, 16);
          if (v > 0 && v <= 0x7FFu) ids[idCount++] = (uint16_t)v;
        }
      }
    }
  }
  uint8_t dedupMode = 0u;
  if (server.hasArg("dedup")) {
    const String dv = server.arg("dedup");
    if (dv == "2" || dv == "smart") dedupMode = 2u;
    else if (dv == "1" || dv == "true") dedupMode = 1u;
  }
  if (!ffCapStartEx(mask, ids, idCount, dedupMode)) {
    server.send(ffCapExporting ? 409 : 507, "application/json",
                ffCapExporting ? "{\"ok\":false,\"error\":\"export-active\"}"
                               : "{\"ok\":false,\"error\":\"out-of-memory\"}");
    return;
  }
  server.send(200, "application/json", ffCapStatsJson());
}

static void httpCapStop() {
  ffCapStop();
  server.send(200, "application/json", ffCapStatsJson());
}

static void httpCapClear() {
  const bool releaseBuf = server.hasArg("free") && server.arg("free") == "1";
  if (!ffCapClear(releaseBuf)) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"export-active\"}");
    return;
  }
  server.send(200, "application/json", ffCapStatsJson());
}

// 最近 limit 行（按时间正序返回），页面用来做实时列表。
static void httpCapFrames() {
  uint32_t limit = server.hasArg("limit") ? (uint32_t)server.arg("limit").toInt() : 30u;
  if (limit == 0u) limit = 30u;
  if (limit > 60u) limit = 60u;
  static FfCapEntry snap[60];
  uint32_t baseSeq = 0;
  const uint32_t n = ffCapReadRecent(snap, limit, baseSeq);
  if (n == 0u) {
    server.send(200, "application/json", "{\"ok\":true,\"first\":0,\"rows\":[]}");
    return;
  }

  String j;
  j.reserve(256u + n * 96u);
  j += "{\"ok\":true,\"first\":";
  j += (unsigned long)baseSeq;
  j += ",\"rows\":[";
  for (uint32_t i = 0; i < n; i++) {
    if (i) j += ',';
    const FfCapEntry &e = snap[i];
    j += "{\"seq\":"; j += (unsigned long)(baseSeq + i);
    j += ",\"ms\":"; j += (unsigned long)e.ms;
    j += ",\"bus\":\""; j += ffCapBusName(e.bus); j += "\"";
    j += ",\"id\":"; j += (unsigned int)e.id;
    j += ",\"dlc\":"; j += (unsigned int)e.dlc;
    j += ",\"hex\":\"";
    static const char *kHexDigit = "0123456789ABCDEF";
    char hb[3];
    for (uint8_t k = 0; k < e.dlc; k++) {
      hb[0] = kHexDigit[(e.d[k] >> 4) & 0x0F];
      hb[1] = kHexDigit[e.d[k] & 0x0F];
      hb[2] = 0;
      if (k) j += ' ';
      j += hb;
    }
    j += "\"}";
  }
  j += "]}";
  server.send(200, "application/json", j);
}

struct FfCapExportLease {
  bool locked = false;
  ~FfCapExportLease() {
    if (locked) {
      p4WifiLargeTxActive = false;
      ffCapEndExport();
    }
  }
};

// 高速流式导出 CSV（默认自动暂停录制 + 冻结锁 + p4WifiLargeTxActive 保护）：
// · 导出期间循环零自旋锁，不与 3 路 CAN RX 抢锁；
// · 8 KB 固定输出缓冲直写，每 1,024 帧让出 1 ms（比旧版 32 帧/3 ms 快近百倍）；
// · 保留 ?offset=N&limit=M 供 BLE 窄通道分片拉取。
// 单 MSS (1400 B) + 4 ms 节拍 + 背压退避：防止 ESP-Hosted C6 SDIO TX 环形队列溢出卡死重启
static bool p4WritePacedBytes(WiFiClient &cli, const uint8_t *data, size_t len) {
  size_t off = 0;
  uint32_t stallStartMs = 0u;
  while (off < len && cli.connected() && !otaInProgress) {
    size_t toWrite = len - off;
    if (toWrite > 1400u) toWrite = 1400u;
    const size_t w = cli.write(data + off, toWrite);
    if (w > 0u) {
      off += w;
      stallStartMs = 0u;
      webBeat++;
      vTaskDelay(pdMS_TO_TICKS(4));
    } else {
      const uint32_t now = millis();
      if (stallStartMs == 0u) stallStartMs = now;
      if ((now - stallStartMs) > 6000u) return false;
      webBeat++;
      vTaskDelay(pdMS_TO_TICKS(10));
    }
  }
  return off == len;
}

static bool p4WritePacedHttpChunk(WiFiClient &cli, const char *data, size_t len) {
  if (len == 0u) return true;
  char hdr[16];
  const int hn = snprintf(hdr, sizeof(hdr), "%X\r\n", (unsigned)len);
  if (hn <= 0) return false;
  if (!p4WritePacedBytes(cli, (const uint8_t *)hdr, (size_t)hn)) return false;
  if (!p4WritePacedBytes(cli, (const uint8_t *)data, len)) return false;
  static const uint8_t kCrlf[2] = {'\r', '\n'};
  return p4WritePacedBytes(cli, kCrlf, 2u);
}

static void httpCapCsv() {
  const bool autoPause = !(server.hasArg("pause") && server.arg("pause") == "0");
  uint32_t total = 0, cap = 0, head = 0;
  if (!ffCapBeginExport(autoPause, total, cap, head)) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"export-active\"}");
    return;
  }
  FfCapExportLease lease;
  lease.locked = true;
  p4WifiLargeTxActive = true;

  const uint32_t have = (cap > 0u) ? (total < cap ? total : cap) : 0u;
  uint32_t offset = 0u, limit = 0u;
  if (server.hasArg("offset")) {
    const long v = server.arg("offset").toInt();
    if (v > 0) offset = (uint32_t)v;
  }
  if (server.hasArg("limit")) {
    const long v = server.arg("limit").toInt();
    if (v > 0) limit = (uint32_t)v;
  }
  if (offset >= have) offset = have;
  uint32_t end = have;
  if (limit > 0u && (uint64_t)offset + limit < (uint64_t)end) end = offset + limit;
  const uint32_t rows = end - offset;

  server.sendHeader("Content-Disposition", "attachment; filename=P4-CAN_capture.csv");
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("X-P4-CAN-CSV-Rows", String((unsigned long)rows));
  server.sendHeader("X-P4-CAN-CSV-Total", String((unsigned long)have));
  server.sendHeader("X-P4-CAN-CSV-Offset", String((unsigned long)offset));
  server.sendHeader("X-P4-CAN-CSV-HasMore", (end < have) ? "1" : "0");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "text/csv", "");
  auto cli = server.client();
  if (offset == 0u) {
    static const char kCsvHdr[] = "seq,ms,bus,id_hex,id_dec,dlc,d0,d1,d2,d3,d4,d5,d6,d7\r\n";
    if (!p4WritePacedHttpChunk(cli, kCsvHdr, sizeof(kCsvHdr) - 1u)) return;
  }
  if (rows == 0u || !ffCapBuf) {
    static const uint8_t kEndChunk[5] = {'0', '\r', '\n', '\r', '\n'};
    (void)p4WritePacedBytes(cli, kEndChunk, sizeof(kEndChunk));
    return;
  }

  static const char kHex[] = "0123456789ABCDEF";
  static char outBuf[2800];
  size_t outPos = 0;
  const uint32_t firstSeq = (total > have) ? (total - have) : 0u;
  const uint32_t startIdx = (total > cap) ? head : 0u;
  bool writeOk = true;

  for (uint32_t i = 0; i < rows; ++i) {
    const uint32_t idx = (startIdx + offset + i) % cap;
    const FfCapEntry &e = ffCapBuf[idx];
    char *p = outBuf + outPos;
    int n = snprintf(p, sizeof(outBuf) - outPos, "%lu,%lu,%c,0x%04X,%u,%u",
                     (unsigned long)(firstSeq + offset + i),
                     (unsigned long)e.ms,
                     (e.bus == 0 ? 'A' : (e.bus == 1 ? 'B' : (e.bus == 2 ? 'C' : '?'))),
                     (unsigned)e.id,
                     (unsigned)e.id,
                     (unsigned)e.dlc);
    if (n > 0) outPos += (size_t)n;
    for (uint8_t k = 0; k < 8u; ++k) {
      outBuf[outPos++] = ',';
      if (k < e.dlc) {
        outBuf[outPos++] = kHex[(e.d[k] >> 4) & 0x0F];
        outBuf[outPos++] = kHex[e.d[k] & 0x0F];
      }
    }
    outBuf[outPos++] = '\r';
    outBuf[outPos++] = '\n';
    if (outPos >= sizeof(outBuf) - 96u) {
      if (!p4WritePacedHttpChunk(cli, outBuf, outPos)) { writeOk = false; break; }
      outPos = 0;
    }
  }
  if (writeOk && outPos > 0u) {
    writeOk = p4WritePacedHttpChunk(cli, outBuf, outPos);
  }
  if (writeOk && cli.connected() && !otaInProgress) {
    static const uint8_t kEndChunk[5] = {'0', '\r', '\n', '\r', '\n'};
    (void)p4WritePacedBytes(cli, kEndChunk, sizeof(kEndChunk));
  }
}

// 零膨胀二进制导出（16 B/帧，传输体积比 CSV 缩小 70%，ESP32-P4 零格式化开销直出）：
// Header (16 B): "P4CB" + ver(1) + flags(bit0=dedup,bit1=wrapped) + busMask + rsv(0) + firstSeq(u32LE) + rowCount(u32LE)
// Body: rowCount * sizeof(FfCapEntry) (16 B/row, little-endian)
static void httpCapBin() {
  const bool autoPause = !(server.hasArg("pause") && server.arg("pause") == "0");
  uint32_t total = 0, cap = 0, head = 0;
  if (!ffCapBeginExport(autoPause, total, cap, head)) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"export-active\"}");
    return;
  }
  FfCapExportLease lease;
  lease.locked = true;
  p4WifiLargeTxActive = true;

  const uint32_t have = (cap > 0u) ? (total < cap ? total : cap) : 0u;
  const uint32_t firstSeq = (total > have) ? (total - have) : 0u;
  const uint32_t startIdx = (total > cap) ? head : 0u;
  const uint64_t totalBytes = 16ull + (uint64_t)have * (uint64_t)sizeof(FfCapEntry);

  uint8_t hdr[16];
  hdr[0] = 'P'; hdr[1] = '4'; hdr[2] = 'C'; hdr[3] = 'B';
  hdr[4] = 1u;
  hdr[5] = (uint8_t)((ffCapDedup ? 0x01u : 0x00u) | ((total > cap) ? 0x02u : 0x00u));
  hdr[6] = ffCapBusMask;
  hdr[7] = 0u;
  memcpy(hdr + 8, &firstSeq, 4);
  memcpy(hdr + 12, &have, 4);

  server.sendHeader("Content-Disposition", "attachment; filename=P4-CAN_capture.p4cb");
  server.sendHeader("Cache-Control", "no-store");
  server.sendHeader("X-P4-CAN-BIN-Rows", String((unsigned long)have));
  server.sendHeader("X-P4-CAN-BIN-FirstSeq", String((unsigned long)firstSeq));
  server.setContentLength((size_t)totalBytes);
  server.send(200, "application/octet-stream", "");
  auto cli = server.client();
  if (!p4WritePacedBytes(cli, hdr, sizeof(hdr))) return;
  if (have == 0u || !ffCapBuf) return;

  // 与 p4SendPacedProgmem 同款防重启节拍：每块 256 帧 (4 KB) 直写 cli.write + 背压退避 + webBeat 喂狗
  static uint8_t txStage[4096];
  uint32_t sent = 0;
  while (sent < have && cli.connected() && !otaInProgress) {
    const uint32_t idx = (startIdx + sent) % cap;
    uint32_t chunk = have - sent;
    if (idx + chunk > cap) chunk = cap - idx;
    if (chunk > 256u) chunk = 256u;
    const size_t nBytes = (size_t)chunk * sizeof(FfCapEntry);
    memcpy(txStage, ffCapBuf + idx, nBytes);
    if (!p4WritePacedBytes(cli, txStage, nBytes)) break;
    sent += chunk;
  }
}

// ── TLSSC 免重启（/api/tlssc-nr/*）────────────────────────────────────────
// 一个 GET 拿全量状态（开关 + 缓存 + 计数），一个 POST 改开关。
// 页面每 2 s 拉一次；开关本身与缓存载荷都在独立 NVS 命名空间里跨上电保持。
static void httpTlsscNrStatus() {
  server.send(200, "application/json", tlsscNrStatusJson());
}

static void httpTlsscNrSet() {
  const char *note = "applied";
  // clear=1：清掉缓存的 0x331（换车或缓存脏了时用），不影响开关状态。
  if (server.hasArg("clear") && server.arg("clear").toInt() != 0) {
    if (!tlssNrClearCache(note)) {
      String j = "{\"ok\":false,\"error\":\"";
      j += note;
      j += "\",\"state\":";
      j += tlsscNrStatusJson();
      j += "}";
      server.send(500, "application/json", j);
      return;
    }
    String j = "{\"ok\":true,\"note\":\"";
    j += note;
    j += "\",\"state\":";
    j += tlsscNrStatusJson();
    j += "}";
    server.send(200, "application/json", j);
    return;
  }
  // crMode=0..3：切换 0x331 补丁模式（0=0x1B FSD 3+3, 1=0x12 EAP 2+2, 2=low3=3, 3=low3=2）
  if (server.hasArg("crMode")) {
    const int reqMode = server.arg("crMode").toInt();
    if (reqMode < 0 || reqMode >= (int)CHINA_RESTORE_MODE_COUNT) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid crMode\"}");
      return;
    }
    if (!serviceSettingsSetMode((uint8_t)reqMode)) {
      String j = "{\"ok\":false,\"error\":\"mode-save-failed\",\"state\":";
      j += tlsscNrStatusJson();
      j += "}";
      server.send(503, "application/json", j);
      return;
    }
    tlssNrOnModeChanged();
    String j = "{\"ok\":true,\"note\":\"mode-applied\",\"state\":";
    j += tlsscNrStatusJson();
    j += "}";
    server.send(200, "application/json", j);
    return;
  }
  // burstMode=0..3：4选1抢发策略（0=关闭仅原车0x331跟发, 1=收到首帧抢发1次, 2=收到首帧抢发持续3秒, 3=开机立即抢发持续3秒）
  if (server.hasArg("burstMode")) {
    const int reqBurst = server.arg("burstMode").toInt();
    if (reqBurst < 0 || reqBurst > (int)TLSS_NR_BURST_BOOT_3S) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid burstMode (0..3)\"}");
      return;
    }
    if (!tlssNrSetBurstMode((uint8_t)reqBurst, note)) {
      String j = "{\"ok\":false,\"error\":\"";
      j += note;
      j += "\",\"state\":";
      j += tlsscNrStatusJson();
      j += "}";
      server.send(500, "application/json", j);
      return;
    }
    String j = "{\"ok\":true,\"note\":\"burstmode-applied\",\"state\":";
    j += tlsscNrStatusJson();
    j += "}";
    server.send(200, "application/json", j);
    return;
  }
  // winSec=15..120：配置冷启动抢发持续时长（秒）
  if (server.hasArg("winSec")) {
    const int reqSec = server.arg("winSec").toInt();
    if (reqSec < (int)TLSS_NR_WINDOW_SEC_MIN || reqSec > (int)TLSS_NR_WINDOW_SEC_MAX) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid winSec (15..120)\"}");
      return;
    }
    if (!tlssNrSetWindowSec((uint16_t)reqSec, note)) {
      String j = "{\"ok\":false,\"error\":\"";
      j += note;
      j += "\",\"state\":";
      j += tlsscNrStatusJson();
      j += "}";
      server.send(500, "application/json", j);
      return;
    }
    String j = "{\"ok\":true,\"note\":\"winsec-applied\",\"state\":";
    j += tlsscNrStatusJson();
    j += "}";
    server.send(200, "application/json", j);
    return;
  }
  if (!server.hasArg("key") || !server.hasArg("enabled")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"missing key or enabled\"}");
    return;
  }
  const String key = server.arg("key");
  const bool value = server.arg("enabled").toInt() != 0;
  if (!tlssNrSet(key.c_str(), value, note)) {
    String j = "{\"ok\":false,\"error\":\"";
    j += note;
    j += "\",\"state\":";
    j += tlsscNrStatusJson();
    j += "}";
    server.send(500, "application/json", j);
    return;
  }
  String j = "{\"ok\":true,\"note\":\"";
  j += note;
  j += "\",\"state\":";
  j += tlsscNrStatusJson();
  j += "}";
  server.send(200, "application/json", j);
}

static void httpProfileSelect() {
  if (vehicleProfileNvsError) {
    server.send(503, "application/json", "{\"ok\":false,\"error\":\"nvs unavailable; factory reset required\"}");
    return;
  }
  if (!server.hasArg("profile")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"missing profile\"}");
    return;
  }
  const int profile = server.arg("profile").toInt();
  if (!vehicleProfileValid((uint8_t)profile)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid profile\"}");
    return;
  }

  uint8_t topology = (uint8_t)vehicleProfileDefaultTopology((uint8_t)profile);
  if (server.hasArg("topology")) {
    topology = (uint8_t)server.arg("topology").toInt();
  }
  if (!vehicleProfileTopologyValid((uint8_t)profile, topology)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid topology for profile\"}");
    return;
  }

  uint8_t turn = TURN_SIGNAL_UNSET;
  if (topology != VEHICLE_TOPOLOGY_RETIRED_PARTY_CHASSIS) {
    turn = (uint8_t)vehicleProfileDefaultTurn((uint8_t)profile);
    if ((uint8_t)profile == VEHICLE_MODEL_3_HIGHLAND) {
      turn = server.hasArg("turn") ? (uint8_t)server.arg("turn").toInt() : (uint8_t)TURN_SIGNAL_STALKLESS;
    }
  }
  if (!vehicleProfileTurnValid((uint8_t)profile, topology, turn)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid turn variant\"}");
    return;
  }

  // Runtime profile changes are boot-boundary only. Close the global TX gate
  // before persistence so no old-profile frame can race the reboot.
  if (!prepareCanForMaintenance()) {
    server.send(503, "application/json", "{\"ok\":false,\"error\":\"CAN stop not confirmed; retry reboot\"}");
    return;
  }
  setCanTxAdministrativeHold(true);
  if (!vehicleProfileSetupMode) invalidateCanTxStateForFullRecovery();
  if (!vehicleProfileSave((uint8_t)profile, topology, turn)) {
    setCanTxAdministrativeHold(false);
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"profile NVS write failed\"}");
    return;
  }
  server.send(200, "application/json", "{\"ok\":true,\"rebooting\":true}");
  delay(300);
  restartP4CanSafely();
}

static void httpFeatureLab() {
  bool enabled;
  if (!httpBoolArg("enabled", enabled)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid enabled\"}");
    return;
  }
  if (enabled && !researchCaptureEntries && !researchCaptureInit()) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"Research Capture allocation failed\"}");
    return;
  }
  if (!countryOverrideSetLabEnabledWithBarrier(enabled, true)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"Settings could not be saved\"}");
    return;
  }
  if (enabled && !driverMonitorPreRing) {
    // Capture allocation is diagnostic-only; failure is shown in its panel.
    driverMonitorCaptureInit();
  } else if (!enabled) {
    portENTER_CRITICAL(&researchCaptureMux);
    researchCaptureSnapshotCancelled = true;
    if (!researchCaptureExporting && researchCaptureState == RESEARCH_CAPTURE_CAPTURING)
      researchCaptureState = RESEARCH_CAPTURE_PAUSED;
    portEXIT_CRITICAL(&researchCaptureMux);
    driverMonitorCaptureSuspend();
    driverWindowLabResetRuntime();
  }
  server.send(200, "application/json", v3FeaturePolicyJson());
}


static bool httpDecimalTenthsInRange(const String &raw, int32_t minimum,
                                     int32_t maximum, int32_t &out) {
  if (raw.length() == 0u || raw.length() > 8u) return false;
  size_t i = 0;
  int32_t sign = 1;
  if (raw.charAt(0) == '-') {
    sign = -1;
    i = 1;
  } else if (raw.charAt(0) == '+') {
    i = 1;
  }
  int32_t whole = 0;
  bool sawWhole = false;
  for (; i < raw.length(); ++i) {
    const char ch = raw.charAt(i);
    if (ch == '.') break;
    if (ch < '0' || ch > '9') return false;
    whole = whole * 10 + (int32_t)(ch - '0');
    if (whole > 1000) return false;
    sawWhole = true;
  }
  if (!sawWhole) return false;
  int32_t frac = 0;
  if (i < raw.length()) {
    // raw.charAt(i) is '.', and exactly one digit must follow it.
    if (i + 2u != raw.length()) return false;
    const char ch = raw.charAt(i + 1u);
    if (ch < '0' || ch > '9') return false;
    frac = (int32_t)(ch - '0');
  }
  const int32_t value = sign * (whole * 10 + frac);
  if (value < minimum || value > maximum) return false;
  out = value;
  return true;
}

static void httpFeaturePreheat() {
  bool enabled;
  if (!httpBoolArg("enabled", enabled)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid enabled\"}");
    return;
  }
  if (enabled && !activeProfilePreheatSupported()) {
    server.send(409, "application/json",
                "{\"ok\":false,\"error\":\"preheat requires the Vehicle/Body CAN\"}");
    return;
  }
  if (!preheatMenuSetEnabled(enabled)) {
    server.send(500, "application/json",
                "{\"ok\":false,\"error\":\"Settings could not be saved\"}");
    return;
  }
  server.send(200, "application/json", v3FeaturePolicyJson());
}

static void httpFeatureDoorCancel() {
  FeatureCfgSnapshot next = featureCfgRuntimeSnapshot();
  if (!activeProfileBodyControlsSupported() && !activeProfileIsYl()) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"door cancel requires Body CAN\"}");
    return;
  }
  bool enabled;
  if (!httpBoolArg("enabled", enabled)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid enabled\"}");
    return;
  }
  next.door = enabled;
  if (!featureCfgPersistCandidate(next)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"Settings could not be saved\"}");
    return;
  }
  featureCfgRuntimeRestore(next);
  server.send(200, "application/json", v3FeaturePolicyJson());
}

static void httpFeatureApDriveProfile() {
  FeatureCfgSnapshot next = featureCfgRuntimeSnapshot();
  if (!activeProfileApDriveProfileSupported()) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"AP Pedal / Regen Profile requires a supported 0x334 route\"}");
    return;
  }

  bool changed = false;
  if (server.hasArg("enabled")) {
    bool enabled = false;
    if (!httpBoolArg("enabled", enabled)) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid enabled\"}");
      return;
    }
    next.apDrive = enabled;
    changed = true;
  }

  if (server.hasArg("regen")) {
    String regen = server.arg("regen");
    regen.toUpperCase();
    uint8_t raw = 0xFF;
    if (regen == "STANDARD" || regen == "20") raw = AP_DRIVE_REGEN_STANDARD_RAW;
    else if (regen == "REDUCED" || regen == "10") raw = AP_DRIVE_REGEN_REDUCED_RAW;
    else if (regen == "MINIMAL" || regen == "1") raw = AP_DRIVE_REGEN_MINIMAL_RAW;
    if (!apDriveRegenRawSelectablePure(raw)) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid regen profile\"}");
      return;
    }
    next.regen = raw;
    changed = true;
  }

  if (!changed) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"missing enabled or regen\"}");
    return;
  }

  // AP Drive Profile owns outgoing 0x334 only while its AP gate is open.
  // A manual PedalMap drive-session target remains armed and resumes after AP.
  if (!featureCfgPersistCandidate(next)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"Settings could not be saved\"}");
    return;
  }
  featureCfgRuntimeRestore(next);
  server.send(200, "application/json", v3FeaturePolicyJson());
}

static void httpFeatureS3xy() {
  server.send(200, "application/json", "{\"ok\":true,\"enabled\":false,\"removed\":true}");
}

// CAN GPIO configuration: boot-only pins, complete checked record and no hot apply.
static String p4CanGpioMapJson(const P4CanGpioMap &map) {
  String json = "[";
  for (unsigned bus = 0; bus < 3; ++bus) {
    if (bus) json += ',';
    char row[40];
    snprintf(row, sizeof(row), "{\"tx\":%u,\"rx\":%u}", map.tx[bus], map.rx[bus]);
    json += row;
  }
  json += ']';
  return json;
}
static String p4CanGpioAllowedPinsJson() {
  String json = "[";
  bool first = true;
  for (unsigned pin = 0; pin < P4_CAN_GPIO_COUNT; ++pin) {
    if (!p4CanGpioPinAllowedPure(pin)) continue;
    if (!first) json += ',';
    first = false;
    char value[4];
    snprintf(value, sizeof(value), "%u", pin);
    json += value;
  }
  json += ']';
  return json;
}
static bool p4CanGpioCanStopped() {
  if (__atomic_load_n(&canMaintenanceStopped, __ATOMIC_ACQUIRE)) return true;
  for (unsigned bus = 0; bus < 3; ++bus) if (p4CanHandles[bus]) return false;
  return true;
}
static void httpCanGpioFailure(int status, const char *error) {
  String json;
  JsonWriterArduino jw(json);
  jw.boolean("ok", false);
  jw.string("error", error);
  jw.boolean("canStopped", p4CanGpioCanStopped());
  jw.boolean("rebootRequired", canMaintenanceActive() || !p4CanGpioValid);
  jw.finish();
  server.send(status, "application/json", json);
}
static void httpCanGpioStatus() {
  P4CanGpioMap saved{};
  const P4CanGpioSavedState state = p4CanGpioReadSaved(saved);
  const bool savedValid = state == P4_GPIO_VALID || state == P4_GPIO_MISSING;
  const P4CanGpioMap active = p4CanGpioActiveMap();
  const char *error = p4CanGpioLastError;
  if (state == P4_GPIO_CORRUPT) error = "Stored CAN GPIO record is invalid";
  else if (state == P4_GPIO_READ_ERROR) error = "CAN GPIO storage read failed";
  else if (!p4CanGpioValid && !*error) error = "Saved CAN GPIO mapping requires reboot";
  String json;
  json.reserve(460);
  JsonWriterArduino jw(json);
  jw.boolean("ok", true);
  jw.boolean("valid", p4CanGpioValid);
  if (p4CanGpioValid) jw.raw("active", p4CanGpioMapJson(active));
  else jw.raw("active", "null");
  if (savedValid) jw.raw("saved", p4CanGpioMapJson(saved));
  else jw.raw("saved", "null");
  jw.raw("defaults", p4CanGpioMapJson(p4CanGpioDefaultsPure()));
  jw.raw("allowedPins", p4CanGpioAllowedPinsJson());
  jw.boolean("rebootRequired", canMaintenanceActive() || !p4CanGpioValid ||
      !savedValid || !p4CanGpioMapsEqualPure(active, saved));
  jw.boolean("canStopped", p4CanGpioCanStopped());
  jw.boolean("anyMismatch", p4CanAnyRoleMismatch());
  jw.boolean("mismatchGuard", p4CanMismatchGuardEnabled);
  {
    const uint32_t now = (uint32_t)millis();
    static const char *const roleNames[P4_CAN_COUNT] = {"BODY", "CHASSIS", "PARTY"};
    String buses = "[";
    for (uint8_t i = 0; i < P4_CAN_COUNT; ++i) {
      if (i) buses += ",";
      const uint32_t rx = __atomic_load_n(&p4CanRxCount[i], __ATOMIC_RELAXED);
      const uint32_t tx = __atomic_load_n(&p4CanTxAccepted[i], __ATOMIC_RELAXED);
      const uint32_t txFail = __atomic_load_n(&p4CanTxRejected[i], __ATOMIC_RELAXED);
      const uint32_t lastMs = __atomic_load_n(&p4CanLastRxMs[i], __ATOMIC_RELAXED);
      const bool fresh = (rx > 0u && lastMs != 0u && (uint32_t)(now - lastMs) <= 3000u);
      const int32_t ageMs = (rx > 0u && lastMs != 0u) ? (int32_t)(now - lastMs) : -1;
      const uint8_t roleIdx = (activeProfileIsYl() && i < 2u) ? (uint8_t)(1u - i) : i;
      buses += "{\"bus\":"; buses += String((unsigned)(i + 1u));
      buses += ",\"role\":\""; buses += roleNames[roleIdx];
      buses += "\",\"online\":"; buses += p4CanOnline[i] ? "true" : "false";
      buses += ",\"fresh\":"; buses += fresh ? "true" : "false";
      buses += ",\"rx\":"; buses += String((unsigned long)rx);
      buses += ",\"tx\":"; buses += String((unsigned long)tx);
      buses += ",\"txFail\":"; buses += String((unsigned long)txFail);
      buses += ",\"ageMs\":"; buses += String((long)ageMs);
      buses += ",\"tec\":"; buses += String((unsigned)p4CanTec[i]);
      buses += ",\"rec\":"; buses += String((unsigned)p4CanRec[i]);
      buses += ",\"mismatch\":"; buses += p4CanHasRoleMismatch(i) ? "true" : "false";
      buses += ",\"rawMismatch\":"; buses += p4CanHasRawRoleMismatch(i) ? "true" : "false";
      buses += ",\"ownVotes\":"; buses += String((unsigned)p4CanRoleVotes[i][i]);
      const uint16_t trigId = p4CanMismatchTriggerId[i];
      if (trigId != 0u) {
        buses += ",\"mismatchId\":"; buses += String((unsigned)trigId);
      }
      buses += ",\"busOff\":"; buses += (p4CanState[i] == TWAI_STATE_BUS_OFF) ? "true" : "false";
      const uint8_t detRole = p4CanDetectedRole[i];
      if (detRole < P4_CAN_COUNT) {
        const uint8_t detRoleIdx = (activeProfileIsYl() && detRole < 2u) ? (uint8_t)(1u - detRole) : detRole;
        buses += ",\"detectedRole\":\""; buses += roleNames[detRoleIdx]; buses += "\"";
      }
      buses += ",\"selfTest\":"; buses += String((unsigned)p4CanSelfTest[i]);
      buses += "}";
    }
    buses += "]";
    jw.raw("buses", buses);
  }
  jw.string("error", error);
  jw.finish();
  server.send(200, "application/json", json);
}
static void httpCanMismatchGuard() {
  bool changed = false;
  if (server.hasArg("enabled")) {
    const String v = server.arg("enabled");
    const bool en = (v == "1" || v == "true" || v == "on");
    if (!p4CanMismatchGuardSet(en)) {
      server.send(500, "application/json", "{\"ok\":false,\"error\":\"保存防呆开关失败\"}");
      return;
    }
    changed = true;
  }
  if (server.hasArg("reset")) {
    const String rv = server.arg("reset");
    if (rv == "1" || rv == "true") {
      p4CanResetMismatchState();
      changed = true;
    }
  }
  String json;
  json.reserve(128);
  JsonWriterArduino jw(json);
  jw.boolean("ok", true);
  jw.boolean("changed", changed);
  jw.boolean("mismatchGuard", p4CanMismatchGuardEnabled);
  jw.boolean("anyMismatch", p4CanAnyRoleMismatch());
  jw.finish();
  server.send(200, "application/json", json);
}
static void httpCanGpioSet() {
  if (tlssNrIsDrivingGear((uint32_t)millis())) {
    httpCanGpioFailure(409, "行车中（D/R/N 挡）禁止修改 CAN 引脚，请挂入 P 挡停稳后操作");
    return;
  }
  static const char *const keys[] = {"tx1", "rx1", "tx2", "rx2", "tx3", "rx3"};
  P4CanGpioMap candidate{};
  for (unsigned i = 0; i < 6; ++i) {
    if (!server.hasArg(keys[i])) {
      httpCanGpioFailure(400, "All six CAN GPIO values are required");
      return;
    }
    const String raw = server.arg(keys[i]);
    uint8_t pin;
    if (raw.length() != strlen(raw.c_str()) || !p4CanGpioParsePinPure(raw.c_str(), pin)) {
      httpCanGpioFailure(400, "CAN GPIO values must be ASCII decimal integers");
      return;
    }
    if (i & 1u) candidate.rx[i / 2] = pin;
    else candidate.tx[i / 2] = pin;
  }
  if (!p4CanGpioMapValidPure(candidate)) {
    httpCanGpioFailure(400, "Use six unique GPIOs in 0-54 not already used by C6 or USB");
    return;
  }
  // The irreversible maintenance request parks CAN even on handshake failure.
  // Never write/reboot until confirmed; the UI can retry or explicitly reboot.
  if (!prepareCanForMaintenance()) {
    p4CanGpioLastError = "CAN stop not confirmed; CAN may remain stopped; reboot required";
    httpCanGpioFailure(503, p4CanGpioLastError);
    return;
  }
  if (!p4CanGpioPersist(candidate)) {
    httpCanGpioFailure(500, p4CanGpioLastError);
    return;
  }
  server.send(200, "application/json", "{\"ok\":true,\"rebooting\":true}");
  delay(250);
  restartP4CanSafely();
}
// End CAN GPIO configuration.

static bool resetFirmwareSettingsPreserveProfileAndBle() {
  // Deliberately preserve v3profile, wifiap, s3xy and s3xyreg. p4meta is internal
  // schema metadata and is also preserved so a settings reset cannot replay
  // old migrations.
  static const char *const clearNamespaces[] = {
    "nag", "summon", "lab3f8", "ulc", "alc293lab", "countrylab", "r79lab", "r79", "lanegraph",
    "researchcap", "features", "labv3fd", "preheat"
  };
  bool ok = true;
  for (const char *ns : clearNamespaces) {
    Preferences p;
    if (!p.begin(ns, false)) { ok = false; continue; }
    if (!P4_CAN_DIAG_NVS_WRITE(5, p.clear())) ok = false;
    p.end();
  }
  return ok;
}

static bool factoryResetAllNvs() {
  const esp_err_t eraseErr = P4_CAN_DIAG_NVS_WRITE(5, nvs_flash_erase());
  if (eraseErr != ESP_OK) return false;
  const esp_err_t initErr = nvs_flash_init();
  if (initErr != ESP_OK) return false;
  // Explicit Factory Reset is not an OTA migration, so do not show the
  // MAJOR FIRMWARE UPDATE notice on the resulting setup screen.
  return vehicleProfileWriteBootstrapMarker(false);
}

static constexpr const char *NVS_KEEP_BLE_RESET_GUARD_NAMESPACE = "p4reset";
static constexpr const char *NVS_KEEP_BLE_RESET_GUARD_KEY = "pending";

static bool resetNvsKeepBleGuardRead(bool &active) {
  active = false;
  CheckedPreferences p;
  // A missing guard is normal; a read error must block destructive recovery.
  if (!p.begin(NVS_KEEP_BLE_RESET_GUARD_NAMESPACE, true)) return false;
  active = p.getBool(NVS_KEEP_BLE_RESET_GUARD_KEY, false);
  const bool ok = p.ok();
  p.end();
  return ok;
}

static bool resetNvsKeepBleGuardWrite(bool active) {
  Preferences p;
  if (!p.begin(NVS_KEEP_BLE_RESET_GUARD_NAMESPACE, false)) return false;
  const bool ok = active
      ? P4_CAN_DIAG_NVS_WRITE(5, p.putBool(NVS_KEEP_BLE_RESET_GUARD_KEY, true)) > 0u
      : P4_CAN_DIAG_NVS_WRITE(5, p.clear());
  p.end();
  return ok;
}

static bool resetNvsKeepBleClearApplicationNamespaces() {
  // Explicit application allowlist: S3XY settings/registry and opaque BLE
  // stack bond namespaces are intentionally absent.
  static const char *const clearNamespaces[] = {
    "v3profile", "wifiap", "nag", "summon", "lab3f8", "ulc",
    "alc293lab", "countrylab", "r79lab", "r79", "lanegraph", "researchcap", "features",
    "p4CanDiag", "p4meta", "labv3fd", "preheat"
  };
  static_assert(
      sizeof(clearNamespaces) / sizeof(clearNamespaces[0]) ==
          NVS_KEEP_BLE_APPLICATION_NAMESPACE_COUNT_PURE,
      "keep-BLE reset allowlist count must match the failure model");
  bool ok = true;
  for (const char *ns : clearNamespaces) {
    Preferences p;
    if (!p.begin(ns, false)) { ok = false; continue; }
    if (!P4_CAN_DIAG_NVS_WRITE(5, p.clear())) ok = false;
    p.end();
  }
  return ok;
}

static bool resetNvsKeepBleFinalize() {
  if (!resetNvsKeepBleClearApplicationNamespaces()) return false;
  if (!vehicleProfileWriteBootstrapMarker(false)) return false;
  return resetNvsKeepBleGuardWrite(false);
}

static bool resetNvsKeepBleRecoverIfNeeded() {
  bool active = false;
  if (!resetNvsKeepBleGuardRead(active)) return false;
  return !active || resetNvsKeepBleFinalize();
}

static void httpResetNvsPreserveS3xyBle() {
  if (!prepareCanForMaintenance()) {
    server.send(503, "application/json", "{\"ok\":false,\"error\":\"CAN stop not confirmed; retry reboot\"}");
    return;
  }

  if (!resetNvsKeepBleGuardWrite(true)) {
    server.send(500, "application/json",
                "{\"ok\":false,\"error\":\"BLE-preserving reset guard write failed; nothing was cleared\"}");
    return;
  }
  setCanTxAdministrativeHold(true);
  if (!vehicleProfileSetupMode && !vehicleProfileNvsError)
    invalidateCanTxStateForFullRecovery();
  const bool completed = resetNvsKeepBleFinalize();
  if (!completed) {
    server.send(500, "application/json",
                "{\"ok\":false,\"rebooting\":true,\"error\":\"BLE-preserving reset interrupted; boot recovery will retry without erasing BLE\"}");
  } else {
    server.send(200, "application/json",
                "{\"ok\":true,\"rebooting\":true,\"profileSetup\":true,\"blePreserved\":true}");
  }
  delay(300);
  restartP4CanSafely();
}

static void httpResetFirmwareSettings() {
  if (vehicleProfileSetupMode || vehicleProfileNvsError) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"not available in setup mode\"}");
    return;
  }
  if (!prepareCanForMaintenance()) {
    server.send(503, "application/json", "{\"ok\":false,\"error\":\"CAN stop not confirmed; retry reboot\"}");
    return;
  }
  setCanTxAdministrativeHold(true);
  invalidateCanTxStateForFullRecovery();
  if (!resetFirmwareSettingsPreserveProfileAndBle()) {
    setCanTxAdministrativeHold(false);
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"settings reset failed\"}");
    return;
  }
  const FeatureConfigV37Pure defaults = featureConfigV37DefaultsPure();
  if (!featureConfigWriteSchema3Values(defaults) ||
      !featureConfigSchema3ReadBackMatches(defaults)) {
    setCanTxAdministrativeHold(false);
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"settings defaults write failed\"}");
    return;
  }
  portENTER_CRITICAL(&r79LabMux);
  r79Bit18Policy = defaults.r79Bit18Mode;
  r79FixedQuietState = {};
  portEXIT_CRITICAL(&r79LabMux);
  portENTER_CRITICAL(&blinkAMux);
  blinkANoaStabilizationSeconds = defaults.noaStabilizationSeconds;
  blinkACancelPauseSeconds = defaults.cancelPauseSeconds;
  autoBlinkerNoaSessionResetPure(autoBlinkerNoaSessionState);
  autoBlinkerCancelPauseResetPure(autoBlinkerCancelPauseState);
  portEXIT_CRITICAL(&blinkAMux);
  server.send(200, "application/json", "{\"ok\":true,\"rebooting\":true,\"profilePreserved\":true,\"blePreserved\":true}");
  delay(300);
  restartP4CanSafely();
}

static void httpFactoryReset() {
  if (!prepareCanForMaintenance()) {
    server.send(503, "application/json", "{\"ok\":false,\"error\":\"CAN stop not confirmed; retry reboot\"}");
    return;
  }

  setCanTxAdministrativeHold(true);
  if (!vehicleProfileSetupMode && !vehicleProfileNvsError) invalidateCanTxStateForFullRecovery();
  const bool ok = factoryResetAllNvs();
  server.send(ok ? 200 : 500, "application/json",
              ok ? "{\"ok\":true,\"rebooting\":true}"
                 : "{\"ok\":false,\"error\":\"factory reset failed; rebooting safe\"}");
  delay(300);
  restartP4CanSafely();
}

static void httpCanHardReinit() {
  if (canMaintenanceActive()) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"CAN stopped for maintenance; reboot required\"}");
    return;
  }
  requestCanSubsystemRestart(CAN_SUP_HARD_MANUAL, CAN_REC_MANUAL);
  server.send(202, "application/json", "{\"ok\":true,\"action\":\"hard-can-reinit-requested\"}");
}

static void httpRebootP4Can() {
  if (!prepareCanForMaintenance()) {
    server.send(503, "application/json", "{\"ok\":false,\"error\":\"CAN stop not confirmed; retry reboot\"}");
    return;
  }
  server.send(200, "application/json", "{\"ok\":true,\"action\":\"rebooting\"}");
  delay(250);
  restartP4CanSafely();
}

static bool p4DnsIsOwnHost(String host) {
  host.trim();
  host.toLowerCase();
  const int colon = host.indexOf(':');
  if (colon >= 0) host.remove(colon);
  if (host.length() == 0) return true;
  if (host == "192.168.4.1" || host == "100.100.1.1" ||
      host == "p4can.local" || host == "localhost" || host == "127.0.0.1") {
    return true;
  }
  if (host == WiFi.softAPIP().toString()) return true;
  const String staIp = WiFi.localIP().toString();
  if (staIp != "0.0.0.0" && host == staIp) return true;
  return false;
}

static bool p4DnsHandleHttpSpoofIfApplicable() {
  if (!p4DnsProbeSpoofEnabled()) return false;
  const String rawHost = server.header("Host");
  if (p4DnsIsOwnHost(rawHost)) return false;

  String host = rawHost;
  host.trim();
  host.toLowerCase();
  const int colon = host.indexOf(':');
  if (colon >= 0) host.remove(colon);

  String uri = server.uri();
  uri.toLowerCase();
  String ua = server.header("User-Agent");
  ua.toLowerCase();

  __atomic_add_fetch(&p4DnsProbeCount, 1u, __ATOMIC_RELAXED);
  server.sendHeader("Cache-Control", "no-store, no-cache, must-revalidate");
  server.sendHeader("Connection", "close");

  if (uri.indexOf("generate_204") >= 0 || uri.indexOf("gen_204") >= 0 ||
      host.indexOf("gstatic") >= 0 || host.indexOf("android") >= 0 ||
      host.indexOf("google") >= 0 || host.indexOf("miui") >= 0 ||
      host.indexOf("hicloud") >= 0 || host.indexOf("huawei") >= 0) {
    server.send(204, "text/plain", "");
    return true;
  }
  if (uri == "/connecttest.txt" || host.indexOf("msftconnecttest") >= 0) {
    server.send(200, "text/plain", "Microsoft Connect Test");
    return true;
  }
  if (uri == "/ncsi.txt" || host.indexOf("msftncsi") >= 0) {
    server.send(200, "text/plain", "Microsoft NCSI");
    return true;
  }
  if (uri == "/canonical.html" || host.indexOf("firefox") >= 0) {
    server.send(200, "text/html",
                "<meta http-equiv=\"refresh\" content=\"0;url=https://support.mozilla.org/kb/captive-portal\"/>");
    return true;
  }
  if (uri == "/hotspot-detect.html" || uri == "/library/test/success.html" ||
      host.indexOf("apple") >= 0) {
    server.send(200, "text/html",
                "<HTML><HEAD><TITLE>Success</TITLE></HEAD><BODY>Success</BODY></HTML>");
    return true;
  }
  if (ua.indexOf("android") >= 0 || ua.indexOf("dalvik") >= 0 || ua.indexOf("okhttp") >= 0) {
    server.send(204, "text/plain", "");
    return true;
  }
  server.send(200, "text/html",
              "<HTML><HEAD><TITLE>Success</TITLE></HEAD><BODY>Success</BODY></HTML>");
  return true;
}

static void httpCaptiveOrNotFound() {
  if (p4DnsHandleHttpSpoofIfApplicable()) return;
  server.send(404, "text/plain", "Not Found");
}

static void p4SendPacedProgmem(const char *contentType, const uint8_t *data, size_t len, bool isGzip, const char *etagSuffix) {
  char etag[96];
  snprintf(etag, sizeof(etag), "\"p4-%s-%s-%u\"", FW_VERSION, etagSuffix, (unsigned)len);
  server.sendHeader("ETag", etag);
  server.sendHeader("Cache-Control", "public, max-age=86400");
  if (server.hasHeader("If-None-Match") && server.header("If-None-Match") == etag) {
    server.send(304, "", "");
    return;
  }
  if (isGzip) {
    server.sendHeader("Content-Encoding", "gzip");
  }
  server.setContentLength(len);
  server.send(200, contentType, "");
  auto cli = server.client();
  p4WifiLargeTxActive = true;
  size_t offset = 0;
  constexpr size_t kChunkSize = 4096u;
  uint32_t stallStartMs = 0u;
  while (offset < len && cli.connected() && !otaInProgress) {
    size_t toWrite = len - offset;
    if (toWrite > kChunkSize) toWrite = kChunkSize;
    size_t written = cli.write(data + offset, toWrite);
    if (written > 0u) {
      offset += written;
      stallStartMs = 0u;
      webBeat++;
      vTaskDelay(pdMS_TO_TICKS(2));
    } else {
      const uint32_t now = millis();
      if (stallStartMs == 0u) stallStartMs = now;
      if ((now - stallStartMs) > 4000u) break;
      webBeat++;
      vTaskDelay(pdMS_TO_TICKS(5));
    }
  }
  p4WifiLargeTxActive = false;
}

static void httpRoot() {
  if (p4DnsHandleHttpSpoofIfApplicable()) return;
  p4SendPacedProgmem("text/html", INDEX_HTML_GZ, INDEX_HTML_GZ_LEN, true, "root");
}
static void httpAppleTouchIcon() {
  p4SendPacedProgmem("image/png", APPLE_TOUCH_ICON, APPLE_TOUCH_ICON_LEN, false, "icon");
}
#if P4CAN_EMBED_WEB_FONTS
static void httpLabGeistFont() {
  p4SendPacedProgmem("font/woff2", LAB_GEIST_FONT, LAB_GEIST_FONT_LEN, false, "geist");
}
static void httpLabGeistMonoFont() {
  p4SendPacedProgmem("font/woff2", LAB_GEIST_MONO_FONT, LAB_GEIST_MONO_FONT_LEN, false, "gmono");
}
#endif
static void httpNagConfig() { server.send(200, "application/json", nagCfgToJson()); }
static void httpNagStats()  { server.send(200, "application/json", nagStatsToJson()); }

static void httpNagSetMode() {
  if (!activeProfileNagTorqueSupported()) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"Torque NAG unavailable for current topology\"}");
    return;
  }
  int m = server.arg("m").toInt();
  bool enabled, ignoreApState;
  bool pauseAtZero = false;
  uint8_t method = NAG_METHOD_DEFAULT_PURE;
  uint8_t tsl9Sequence = TSL9_SEQUENCE_DEFAULT_PURE;
  uint8_t tsl9Window = TSL9_DOWNGRADE_WINDOW_DEFAULT_PURE;
  uint8_t tsl9InputMode = TSL9_INPUT_MODE_DEFAULT_PURE;
  uint8_t tsl9LegacyRoute = TSL9_LEGACY_ROUTE_DEFAULT_PURE;
  portENTER_CRITICAL(&nagCfgMux);
  enabled = nagCfg.enabled;
  ignoreApState = nagCfg.ignoreApState;
  pauseAtZero = nagCfg.pauseAtZeroSpeed;
  method = nagMethodSanitizePure(nagCfg.method);
  tsl9Sequence = tsl9SequenceSanitizePure(nagCfg.tsl9Sequence);
  tsl9Window = tsl9DowngradeWindowSanitizePure(
      nagCfg.tsl9DowngradeWindow);
  tsl9InputMode = tsl9InputModeSanitizePure(nagCfg.tsl9InputMode);
  tsl9LegacyRoute = tsl9LegacyRouteSanitizePure(nagCfg.tsl9LegacyRoute);
  portEXIT_CRITICAL(&nagCfgMux);

  NagConfig nc;
  if      (m == MODE_B) nagCfgDefaultsModeB(nc);
  else if (m == MODE_C) nagCfgDefaultsModeC(nc);
  else if (m == MODE_H) nagCfgDefaultsModeH(nc);
  else                  nagCfgDefaultsModeA(nc);
  // Pause-at-zero is a common NAG policy, not a mode waveform parameter.
  // Preserve it when switching modes. Explicit NAG reset still restores OFF.
  nc.enabled = enabled;
  nc.ignoreApState = ignoreApState;
  nc.pauseAtZeroSpeed = pauseAtZero;
  nc.method = method;
  nc.tsl9Sequence = tsl9Sequence;
  nc.tsl9DowngradeWindow = tsl9Window;
  nc.tsl9InputMode = tsl9InputMode;
  nc.tsl9LegacyRoute = tsl9LegacyRoute;
  if (!nagCfgSaveCandidate(nc)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"Settings could not be saved\"}"); return;
  }
  nagCfgCommit(nc);
  server.send(200, "application/json", nagCfgToJson());
}

static void httpNagSetHumanVariant() {
  server.send(410, "application/json", "{\"ok\":false,\"error\":\"Mode H profiles retired; Mode H uses one engine\"}");
}

static void httpNagUpdate() {
  NagConfig nc;
  portENTER_CRITICAL(&nagCfgMux); nc = nagCfg; portEXIT_CRITICAL(&nagCfgMux);
  const NagConfig previous = nc;
  bool torqueRightScrollEnabled, tsl9RightPeriodicEnabled;
  uint16_t torqueRightScrollInterval, tsl9RightPeriodicInterval;
  uint8_t torqueRightScrollPattern;
  portENTER_CRITICAL(&nagRightScrollMux);
  torqueRightScrollEnabled = nagTorqueRightScrollEnabled;
  torqueRightScrollInterval = nagTorqueRightScrollIntervalSeconds;
  torqueRightScrollPattern =
      nagRightScrollPatternSanitize(nagTorqueRightScrollPattern);
  tsl9RightPeriodicEnabled = nagTsl9RightPeriodicEnabled;
  tsl9RightPeriodicInterval = nagTsl9RightPeriodicIntervalSeconds;
  portEXIT_CRITICAL(&nagRightScrollMux);
  const bool previousTorqueRightScrollEnabled = torqueRightScrollEnabled;
  const uint16_t previousTorqueRightScrollInterval = torqueRightScrollInterval;
  const uint8_t previousTorqueRightScrollPattern = torqueRightScrollPattern;
  const bool previousTsl9RightPeriodicEnabled = tsl9RightPeriodicEnabled;
  const uint16_t previousTsl9RightPeriodicInterval = tsl9RightPeriodicInterval;
  nagCfgApplyActiveProfilePolicy(nc, false);
  if (server.hasArg("ignoreApState") && !httpBoolArg("ignoreApState", nc.ignoreApState)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid ignoreApState\"}");
    return;
  }
  if (server.hasArg("enabled"))
    nc.enabled = (server.arg("enabled") == "1");
  if (server.hasArg("method")) {
    const String raw = server.arg("method");
    if (raw != "0" && raw != "1") {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"method-must-be-0-or-1\"}");
      return;
    }
    const uint8_t requested = nagMethodSanitizePure((uint8_t)raw.toInt());
    if ((requested == NAG_METHOD_TORQUE_PURE && !activeProfileNagTorqueSupported()) ||
        (requested == NAG_METHOD_TSL9_PURE && !activeProfileNagTsl9Supported())) {
      server.send(409, "application/json", "{\"ok\":false,\"error\":\"NAG method unavailable for current topology\"}");
      return;
    }
    nc.method = requested;
  }
  if (server.hasArg("tsl9Sequence")) {
    const String raw = server.arg("tsl9Sequence");
    if (raw != "0" && raw != "1") {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"tsl9Sequence-must-be-0-or-1\"}");
      return;
    }
    nc.tsl9Sequence = tsl9SequenceSanitizePure((uint8_t)raw.toInt());
  }
  if (server.hasArg("tsl9Window")) {
    const String raw = server.arg("tsl9Window");
    if (raw != "0" && raw != "1") {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"tsl9Window-must-be-0-or-1\"}");
      return;
    }
    nc.tsl9DowngradeWindow =
        tsl9DowngradeWindowSanitizePure((uint8_t)raw.toInt());
  }
  if (server.hasArg("tsl9InputMode")) {
    const String raw = server.arg("tsl9InputMode");
    if (raw != "0" && raw != "1") {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"tsl9InputMode-must-be-0-or-1\"}");
      return;
    }
    nc.tsl9InputMode = tsl9InputModeSanitizePure((uint8_t)raw.toInt());
  }
  if (server.hasArg("torqueRightScrollEnabled")) {
    const String raw = server.arg("torqueRightScrollEnabled");
    if (raw != "0" && raw != "1" && raw != "false" && raw != "true") {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid torqueRightScrollEnabled\"}");
      return;
    }
    torqueRightScrollEnabled = httpBoolValue(raw, HttpBoolPolicy::LegacyOneTrue);
  }
  if (server.hasArg("torqueRightScrollIntervalSeconds")) {
    uint16_t value;
    if (!httpDecimalU16InRange(
            server.arg("torqueRightScrollIntervalSeconds"), 1u, 600u,
            value)) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"torqueRightScrollIntervalSeconds must be 1..600\"}");
      return;
    }
    torqueRightScrollInterval = value;
  }
  if (server.hasArg("torqueRightScrollPattern")) {
    const String raw = server.arg("torqueRightScrollPattern");
    if (raw != "0" && raw != "1") {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"torqueRightScrollPattern must be 0 or 1\"}");
      return;
    }
    torqueRightScrollPattern =
        nagRightScrollPatternSanitize((uint8_t)raw.toInt());
  }
  if (server.hasArg("tsl9RightPeriodicEnabled")) {
    const String raw = server.arg("tsl9RightPeriodicEnabled");
    if (raw != "0" && raw != "1" && raw != "false" && raw != "true") {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid tsl9RightPeriodicEnabled\"}");
      return;
    }
    tsl9RightPeriodicEnabled = httpBoolValue(raw, HttpBoolPolicy::LegacyOneTrue);
  }
  if (server.hasArg("tsl9RightPeriodicIntervalSeconds")) {
    uint16_t value;
    if (!httpDecimalU16InRange(
            server.arg("tsl9RightPeriodicIntervalSeconds"), 1u, 600u,
            value)) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"tsl9RightPeriodicIntervalSeconds must be 1..600\"}");
      return;
    }
    tsl9RightPeriodicInterval = value;
  }
  if (server.hasArg("tsl9LegacyRoute")) {
    const String raw = server.arg("tsl9LegacyRoute");
    if (raw != "0" && raw != "1") {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"tsl9LegacyRoute-must-be-0-or-1\"}");
      return;
    }
    if (!vehicleProfileLegacyTsl9RouteSelectable(
            activeVehicleProfile, activeVehicleTopology)) {
      server.send(409, "application/json", "{\"ok\":false,\"error\":\"Legacy TSL9 route selector unavailable for current profile\"}");
      return;
    }
    nc.tsl9LegacyRoute = tsl9LegacyRouteSanitizePure(
        (uint8_t)raw.toInt());
  }
  if (server.hasArg("pauseAtZeroSpeed"))
    nc.pauseAtZeroSpeed = (server.arg("pauseAtZeroSpeed") == "1" || server.arg("pauseAtZeroSpeed") == "true");
  if (server.hasArg("modeHStopBehavior")) {
    int val = server.arg("modeHStopBehavior").toInt();
    if (val < 0 || val > 255 || !nagModeHStopBehaviorValidPure((uint8_t)val)) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid Mode H stop behavior\"}");
      return;
    }
    nc.modeHStopBehavior = (uint8_t)val;
  }
  if (server.hasArg("targetId")) {
    char* endptr;
    long val = strtol(server.arg("targetId").c_str(), &endptr, 0);
    if (*endptr == '\0' && val > 0 && val <= 0x7FF)
      nc.targetId = (uint16_t)val;
  }
  if (server.hasArg("hoRatePct")) {
    int val = server.arg("hoRatePct").toInt();
    if (val >= 0 && val <= 100) nc.hoRatePct = (uint8_t)val;
  }
  if (server.hasArg("burstMs")) {
    int val = server.arg("burstMs").toInt();
    if (val >= 50 && val <= 10000) nc.burstMs = (uint16_t)val;
  }
  if (server.hasArg("pauseMs")) {
    int val = server.arg("pauseMs").toInt();
    if (val >= 0 && val <= 10000) nc.pauseMs = (uint16_t)val;
  }
  if (server.hasArg("apStateId")) {
    char* endptr;
    long val = strtol(server.arg("apStateId").c_str(), &endptr, 0);
    if (*endptr == '\0' && val > 0 && val <= 0x7FF)
      nc.apStateId = (uint16_t)val;
  }
  if (server.hasArg("steeringId")) {
    char* endptr;
    long val = strtol(server.arg("steeringId").c_str(), &endptr, 0);
    if (*endptr == '\0' && val > 0 && val <= 0x7FF)
      nc.steeringId = (uint16_t)val;
  }
  if (server.hasArg("count")) {
    uint8_t n = (uint8_t)server.arg("count").toInt();
    if (n > NAG_MAX_TORQUE_ENTRIES) n = NAG_MAX_TORQUE_ENTRIES;
    if (n < 1) n = 1;
    for (uint8_t i = 0; i < n; i++) {
      String k2 = "b2_" + String(i);
      String k3 = "b3_" + String(i);
      if (server.hasArg(k2)) {
        char* endptr;
        long val = strtol(server.arg(k2).c_str(), &endptr, 0);
        if (*endptr == '\0' && val >= 0 && val <= 255)
          nc.torqueB2[i] = (uint8_t)val;
      }
      if (server.hasArg(k3)) {
        char* endptr;
        long val = strtol(server.arg(k3).c_str(), &endptr, 0);
        if (*endptr == '\0' && val >= 0 && val <= 255)
          nc.torqueB3[i] = (uint8_t)val;
      }
    }
    nc.torqueCount = n;
  }
  nagCfgClampAll(nc);
  const bool tsl9TransportChanged =
      previous.enabled != nc.enabled ||
      nagMethodSanitizePure(previous.method) !=
          nagMethodSanitizePure(nc.method) ||
      tsl9InputModeSanitizePure(previous.tsl9InputMode) !=
          tsl9InputModeSanitizePure(nc.tsl9InputMode) ||
      tsl9LegacyRouteSanitizePure(previous.tsl9LegacyRoute) !=
          tsl9LegacyRouteSanitizePure(nc.tsl9LegacyRoute);
  const bool rightScrollChanged =
      previousTorqueRightScrollEnabled != torqueRightScrollEnabled ||
      previousTorqueRightScrollInterval != torqueRightScrollInterval ||
      previousTorqueRightScrollPattern != torqueRightScrollPattern ||
      previousTsl9RightPeriodicEnabled != tsl9RightPeriodicEnabled ||
      previousTsl9RightPeriodicInterval != tsl9RightPeriodicInterval ||
      nagMethodSanitizePure(previous.method) != nagMethodSanitizePure(nc.method) ||
      tsl9InputModeSanitizePure(previous.tsl9InputMode) !=
          tsl9InputModeSanitizePure(nc.tsl9InputMode);
  const bool inputTransportChanged =
      tsl9TransportChanged || rightScrollChanged;
  if (inputTransportChanged && !tsl9InputQuiesceForConfig()) {
    server.send(503, "application/json",
                "{\"ok\":false,\"error\":\"TSL9 input cleanup pending; retry after a fresh MUX1 frame\"}");
    return;
  }
  if (inputTransportChanged) setCanTxAdministrativeHold(true);
  const NagScrollStoredSnapshot nextScroll = {torqueRightScrollEnabled,
      torqueRightScrollInterval, torqueRightScrollPattern,
      tsl9RightPeriodicEnabled, tsl9RightPeriodicInterval};
  if (!nagCfgSaveCandidateWithScroll(nc, nextScroll)) {
    if (inputTransportChanged) setCanTxAdministrativeHold(false);
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"Settings could not be saved\"}"); return;
  }
  nagScrollRuntimeRestore(nextScroll);
  if (tsl9TransportChanged) nagTsl9RuntimeReset();
  nagCfgCommit(nc);
  if (previous.ignoreApState != nc.ignoreApState) {
    nagExactEchoReset();
    nagHumanRuntimeReset(false);
  }
  if (inputTransportChanged) {
    tsl9InputHardResetAfterQuiesce(false);
    setCanTxAdministrativeHold(false);
  }
  server.send(200, "application/json", nagCfgToJson());
}

static void httpNagReset() {
  if (!tsl9InputQuiesceForConfig()) {
    server.send(503, "application/json",
                "{\"ok\":false,\"error\":\"TSL9 input cleanup pending; retry after a fresh MUX1 frame\"}");
    return;
  }
  setCanTxAdministrativeHold(true);
  NagConfig nc;
  nagCfgDefaultsModeH(nc);
  nagCfgApplyActiveProfilePolicy(nc, true);
  const NagScrollStoredSnapshot defaultScroll = {false,
      AP_RIGHT_SCROLL_DEFAULT_INTERVAL_S_PURE, NAG_RIGHT_SCROLL_PATTERN_DEFAULT,
      false, AP_RIGHT_SCROLL_DEFAULT_INTERVAL_S_PURE};
  if (!nagCfgPersistSnapshot(nc, modeHDefaultConfigPure(),
          nagModeHDefaultVariantPure(), defaultScroll)) {
    setCanTxAdministrativeHold(false);
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"Settings could not be saved\"}"); return;
  }
  nagHumanRuntimeLoadDefaults();
  nagScrollRuntimeRestore(defaultScroll);
  nagCfgCommit(nc);
  nagRxFrames = nagEchoCount = nativeATxOk = nativeATxFail = 0;
  portENTER_CRITICAL(&nagDiagMux);
  nagTxOk=nagTxFail=0; nagSkipDisabled=nagSkipBootDelay=nagSkipWarmup=nagSkipSelfFrame=0;
  nagSkipHandsOn=nagSkipApInvalid=nagSkipApInactive=nagSkipDecision=nagSkipStopped=nagSkipSpeedStale=nagSkipLaneChange=nagSkipTurnSignal=nagSkipApSettle=nagStopCarrierTxOk=0;
  nagBlockMutex=nagBlockNativeANotReady=nagBlockEpoch=nagBlockFreshMask=nagBlockInvalidMsg=nagSendError=0;
  nagLastTxOkMs=nagMaxTxGapMs=nagSessionTxOk=0; nagSessionStartMs=0;
  nagLastSkipReason=NAG_SKIP_NONE; nagLastSkipMs=0; nagLastTxBlockReason=NATIVE_A_TX_OK; nagLastTxBlockMs=0;
  portEXIT_CRITICAL(&nagDiagMux);
  portENTER_CRITICAL(&nagExactEchoMux);
  nagExactEchoLastTxValid=false; nagExactEchoLastTxMs=0; memset(nagExactEchoLastTxRaw,0,sizeof(nagExactEchoLastTxRaw));
  portEXIT_CRITICAL(&nagExactEchoMux);
  portENTER_CRITICAL(&nagTsl9Mux);
  nagTsl9State = {};
  nagTsl9Rx = nagTsl9Modified = nagTsl9HandsOnModified =
      nagTsl9TxOk = nagTsl9TxFail = 0;
  portEXIT_CRITICAL(&nagTsl9Mux);
  portENTER_CRITICAL(&nagRightScrollMux);
  nagTorqueRightScrollEnabled = false;
  nagTorqueRightScrollIntervalSeconds =
      AP_RIGHT_SCROLL_DEFAULT_INTERVAL_S_PURE;
  nagTorqueRightScrollPattern = NAG_RIGHT_SCROLL_PATTERN_DEFAULT;
  nagTsl9RightPeriodicEnabled = false;
  nagTsl9RightPeriodicIntervalSeconds =
      AP_RIGHT_SCROLL_DEFAULT_INTERVAL_S_PURE;
  portEXIT_CRITICAL(&nagRightScrollMux);
  tsl9InputHardResetAfterQuiesce(true);
  setCanTxAdministrativeHold(false);
  server.send(200, "application/json", nagCfgToJson());
}

static void httpSummonStats()  { server.send(200, "application/json", summonStatsToJson()); }
static void httpSummonTlsscEnable() {
    if (!setTlsscEnabled(true, true)) {
      server.send(500, "application/json", "{\"ok\":false,\"error\":\"Settings could not be saved\"}"); return;
    }
    server.send(200, "application/json", summonStatsToJson());
}
static void httpSummonTlsscDisable() {
    if (!setTlsscEnabled(false, true)) {
      server.send(500, "application/json", "{\"ok\":false,\"error\":\"Settings could not be saved\"}"); return;
    }
    server.send(200, "application/json", summonStatsToJson());
}
static void httpSummonTlsscHighwayGate() {
  SummonCfgSnapshot next = summonCfgRuntimeSnapshot();
    if (!server.hasArg("enabled")) {
      server.send(400, "text/plain", "missing enabled");
      return;
    }
    const String arg = server.arg("enabled");
    if (arg != "0" && arg != "1") {
      server.send(400, "text/plain", "invalid enabled");
      return;
    }
    const bool enabled = (arg == "1");
  next.highway = enabled;
    if (!summonCfgPersistCandidate(next)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"Settings could not be saved\"}"); return;
  }
  summonCfgRuntimeRestore(next);
    server.send(200, "application/json", summonStatsToJson());
}

static void httpSummonTlsscNoaBlock() {
  SummonCfgSnapshot next = summonCfgRuntimeSnapshot();
    bool enabled;
    if (!httpBoolArg("enabled", enabled)) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid enabled\"}");
      return;
    }
  next.noa = enabled;
    if (!summonCfgPersistCandidate(next)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"Settings could not be saved\"}"); return;
  }
  summonCfgRuntimeRestore(next);
  portENTER_CRITICAL(&stateMux);
  if (enabled && gateNOAActive && tlsscInjectedActive) tlsscClearPending = true;
  portEXIT_CRITICAL(&stateMux);
    server.send(200, "application/json", summonStatsToJson());
}

static void httpDasTelemetryStats() {
  server.send(200, "application/json", dasTelemetryStatsToJson());
}


static void httpServiceSettingsStats(){
  portENTER_CRITICAL(&serviceSettingsMux);const bool enabled=chinaRestoreEnabled;const uint8_t crMode=chinaRestoreMode;const uint32_t ok=chinaRestoreTxOk,fail=chinaRestoreTxFail;portEXIT_CRITICAL(&serviceSettingsMux);
  const bool parked=serviceSettingsIsParked((uint32_t)millis());
  String json;JsonWriterArduino jw(json);jw.boolean("ok",true);jw.boolean("chinaRestore",enabled);jw.u32("crMode",crMode);jw.string("crModeName",chinaRestoreModeName(crMode));jw.u32("restoreTxOk",ok);jw.u32("restoreTxFail",fail);
  jw.boolean("isParked",parked);jw.boolean("canEnter",parked&&!canTxAdministrativeHold&&!canUsbPassive()&&p4CanAllRunning());jw.finish();server.send(200,"application/json",json);
}
static void httpServiceSettingsEnter(){if(serviceSettingsEnter()!=ESP_OK){server.send(409,"application/json","{\"error\":\"tx-unavailable\"}");return;}httpServiceSettingsStats();}
static void httpServiceSettingsRestore(){bool enabled;if(!httpBoolArg("enabled",enabled)){server.send(400,"application/json","{\"error\":\"invalid-enabled\"}");return;}if(!serviceSettingsSetRestore(enabled)){server.send(503,"application/json","{\"error\":\"save-failed-or-busy\"}");return;}if(enabled){tlsscNrNotifyWake((uint32_t)millis());}httpServiceSettingsStats();}

#include "automatic_shift/gear_shift_web.h"
#include "lighting/lighting_web.h"
#include "comfort/comfort_web.h"
#include "compat_diag.h"

static void httpAutoparkStatus() {
  server.send(200, "application/json", autoparkStatusJson());
}
static void httpAutoparkConfig() {
  bool beltFree = false;
  if (!httpBoolArg("beltFree", beltFree)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid-beltFree\"}");
    return;
  }
  if (!autoparkSetBeltFree(beltFree)) {
    server.send(503, "application/json", "{\"ok\":false,\"error\":\"nvs-write-failed\"}");
    return;
  }
  server.send(200, "application/json", autoparkStatusJson());
}
static void httpAutoparkWalkAway() {
  bool armed = false;
  if (!httpBoolArg("armed", armed)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid-armed\"}");
    return;
  }
  const char *note = "applied";
  if (!autoparkSetWalkAwayArmed(armed, note)) {
    server.send(409, "application/json", String("{\"ok\":false,\"error\":\"") + note + "\"}");
    return;
  }
  server.send(200, "application/json", autoparkStatusJson());
}
static void httpAutoparkAction() {
  const String act = server.arg("action");
  const char *note = "applied";
  if (!autoparkAction(act.c_str(), note)) {
    server.send(409, "application/json", String("{\"ok\":false,\"error\":\"") + note + "\"}");
    return;
  }
  server.send(200, "application/json", autoparkStatusJson());
}

static void httpFsdSettingsStats() {
#if P4_MY22_LEAN
  server.send(200, "application/json", "{\"ok\":true,\"supported\":false,\"enabled\":false,\"values\":0,\"suspendDuringAp\":false,\"apBlocked\":false,\"note\":\"disabled-in-my22-lean\"}");
#else
  const uint32_t epoch=canTxEpochSnapshot(), now=(uint32_t)millis();
  String json; JsonWriterArduino jw(json);
  portENTER_CRITICAL(&fsdSettingsMux);
  const bool enabled=fsdSettingsEnabled, suspendAp=fsdSettingsSuspendAp; const uint8_t values=fsdSettingsValues;
  uint8_t stock[8]; bool fresh[2]; uint32_t ok=fsdSettingsTxOk,fail=fsdSettingsTxFail;
  memcpy(stock,fsdSettingsStock,sizeof(stock));
  for(uint8_t i=0;i<2;i++) fresh[i]=fsdSettingsSeen[i] && epoch!=0u && fsdSettingsEpoch[i]==epoch && now-fsdSettingsMs[i]<=3000u;
  portEXIT_CRITICAL(&fsdSettingsMux);
  jw.boolean("ok",true);jw.boolean("suspendDuringAp",suspendAp);jw.boolean("apBlocked",fsdSettingsApBlocked());jw.boolean("enabled",enabled);jw.u32("values",values);
  for(uint8_t i=0;i<8;i++){String key="stock";key+=i;jw.u32(key.c_str(),stock[i]);}
  jw.boolean("mux0Fresh",fresh[0]);jw.boolean("mux2Fresh",fresh[1]);jw.u32("txOk",ok);jw.u32("txFail",fail);
  jw.finish();server.send(200,"application/json",json);
#endif
}
static void httpFsdSettingsUpdate() {
#if P4_MY22_LEAN
  server.send(409, "application/json", "{\"ok\":false,\"supported\":false,\"error\":\"disabled-in-my22-lean\"}");
#else
  bool enabled;
  portENTER_CRITICAL(&fsdSettingsMux);bool suspendAp=fsdSettingsSuspendAp;portEXIT_CRITICAL(&fsdSettingsMux);
  if(server.hasArg("suspendDuringAp") && !httpBoolArg("suspendDuringAp",suspendAp)){server.send(400,"application/json","{\"error\":\"invalid-suspendDuringAp\"}");return;}
  const String raw=server.arg("values");
  int values=0;
  if(!httpBoolArg("enabled",enabled) || raw.length()==0 || raw.length()>3) {server.send(400,"application/json","{\"error\":\"invalid-settings\"}");return;}
  for(unsigned int i=0;i<raw.length();i++){if(raw[i]<'0'||raw[i]>'9'){server.send(400,"application/json","{\"error\":\"invalid-values\"}");return;}values=values*10+raw[i]-'0';}
  if(values!=0&&values!=2){server.send(400,"application/json","{\"error\":\"invalid-values\"}");return;}
  if(!canTxBarrierMutex || xSemaphoreTake(canTxBarrierMutex,pdMS_TO_TICKS(100))!=pdTRUE){server.send(409,"application/json","{\"error\":\"tx-busy\"}");return;}
  if(!fsdSettingsSave(enabled,(uint8_t)values,suspendAp)){xSemaphoreGive(canTxBarrierMutex);server.send(503,"application/json","{\"error\":\"save-failed\"}");return;}
  portENTER_CRITICAL(&fsdSettingsMux);fsdSettingsEnabled=enabled;fsdSettingsSuspendAp=suspendAp;fsdSettingsValues=(uint8_t)values;portEXIT_CRITICAL(&fsdSettingsMux);
  xSemaphoreGive(canTxBarrierMutex);httpFsdSettingsStats();
#endif
}

static bool httpRequireLab() {
  if (labMenuEnabled) return true;
  server.send(409, "application/json", "{\"ok\":false,\"error\":\"LAB disabled\"}");
  return false;
}


static String driverWindowLabStatsToJson() {
  const uint32_t now = (uint32_t)millis();
  const DriverWindowArmResultPure availability = driverWindowLabAvailability(now);
  bool pending, stockValid, lastTxValid;
  uint8_t framesSent, lastArm, lastConsume, lastState;
  uint32_t stockMs, lastTxMs, requests, completed, txOk, txFail, blocked;
  uint8_t stockRaw[8], lastTxRaw[8];
  portENTER_CRITICAL(&driverWindowLabMux);
  pending = driverWindowLabState.pending;
  framesSent = driverWindowLabState.framesSent;
  stockValid = driverWindowLabStockValid;
  stockMs = driverWindowLabStockMs;
  memcpy(stockRaw, driverWindowLabStockRaw, sizeof(stockRaw));
  lastTxValid = driverWindowLabLastTxValid;
  lastTxMs = driverWindowLabLastTxMs;
  memcpy(lastTxRaw, driverWindowLabLastTxRaw, sizeof(lastTxRaw));
  requests = driverWindowLabRequests;
  completed = driverWindowLabCompleted;
  txOk = driverWindowLabTxOk;
  txFail = driverWindowLabTxFail;
  blocked = driverWindowLabBlocked;
  lastArm = driverWindowLabLastArmResult;
  lastConsume = driverWindowLabLastConsumeReason;
  lastState = driverWindowLabLastResult;
  portEXIT_CRITICAL(&driverWindowLabMux);

  const char *lastResult = "IDLE";
  if (pending || lastState == DRIVER_WINDOW_RESULT_ARMED) lastResult = "PENDING";
  else if (lastState == DRIVER_WINDOW_RESULT_COMPLETED) lastResult = "COMPLETED";
  else if (lastState == DRIVER_WINDOW_RESULT_CANCELED) lastResult = "CANCELED";
  else if (lastState == DRIVER_WINDOW_RESULT_BLOCKED)
    lastResult = driverWindowLabConsumeReasonName(lastConsume);
  else if (lastState == DRIVER_WINDOW_RESULT_REJECTED)
    lastResult = driverWindowLabArmResultName(lastArm);
  String j;
  j.reserve(512);
  JsonWriterArduino jw(j);
  jw.boolean("ok", true);
  jw.boolean("supported", driverWindowLabProfileSupported());
  jw.boolean("available", availability == DRIVER_WINDOW_ARM_OK);
  jw.boolean("pending", pending);
  jw.u32("framesSent", framesSent);
  jw.u32("stockAgeMs", stockValid ? (uint32_t)(now - stockMs) : 999999u);
  jw.u32("lastTxAgeMs", lastTxValid ? (uint32_t)(now - lastTxMs) : 999999u);
  jw.u32("requests", requests);
  jw.u32("completed", completed);
  jw.u32("txOk", txOk);
  jw.u32("txFail", txFail);
  jw.u32("blocked", blocked);
  jw.string("availability", driverWindowLabArmResultName(availability));
  jw.string("lastResult", lastResult);
  jw.string("stockRaw", lab3f8RawHex(stockRaw, stockValid ? 8u : 0u));
  jw.string("lastTxRaw", lab3f8RawHex(lastTxRaw, lastTxValid ? 8u : 0u));
  jw.finish();
  return j;
}

static void httpDriverWindowLabStats() {
  if (!httpRequireLab()) return;
  server.send(200, "application/json", driverWindowLabStatsToJson());
}

static void httpDriverWindowLabOpen() {
  if (!httpRequireLab()) return;
  const DriverWindowArmResultPure result = driverWindowLabRequestOpen();
  server.send(result == DRIVER_WINDOW_ARM_OK ? 202 : 409,
              "application/json", driverWindowLabStatsToJson());
}

static String preheatStatsToJson() {
  PreheatRuntimeSnapshot s = {};
  preheatRuntimeSnapshot((uint32_t)millis(), s);

  String j;
  j.reserve(1400);
  JsonWriterArduino jw(j);
  jw.boolean("ok", true);
  jw.boolean("supported", s.supported);
  jw.boolean("enabled", s.enabled);
  // Auto-off target, in tenths of a degree Celsius rendered with one decimal.
  // The tab posts it back as targetC, and reads targetReached from the same
  // predicate the engine switches itself off with - the pack average reaching
  // the target - so the two cannot disagree.
  jw.fixed("targetC", (int32_t)s.targetCx10, 1);
  jw.boolean("targetReached", s.targetReached);
  // The payload is a fixed constant, so there is no mode to report: the tab reads
  // lastTxRaw to see what actually went out.
  jw.boolean("active", s.active);
  // The live gate, not the history: lastSkipReason still reads BOOT_DELAY
  // minutes after boot, so a tab that used it could not tell a stalled engine
  // from a transmitting one. blocked is true exactly when the engine is armed
  // and a gate is holding it back - the state the strip must never paint as
  // "Heating" - and blockedReason names that gate. evalAgeMs grows only when the
  // CAN service stage itself stops running, which the skip counters cannot show
  // because they freeze along with it.
  jw.boolean("blocked", s.blocked);
  jw.string("blockedReason", preheatSkipReasonName(s.evalReason));
  jw.u32("evalAgeMs", s.evalAgeMs);
  // The spec declares this field but never defines its threshold, and the car's
  // own gate (0x212 bit 5) never rises on this firmware - all 268 captured
  // frames were byte-identical while the pack heated at 8 kW. Reporting false
  // keeps row 1 on the real state instead of guessing "Battery warm"; the pack
  // temperature itself is row 2 and the heating state is row 5.
  jw.boolean("batteryWarm", false);
  jw.u32("txOk", s.txOk);
  jw.u32("txFail", s.txFail);
  jw.u32("lastReason", s.lastReason);
  jw.boolean("sourceSeen", s.sourceSeen);
  jw.u32("skipNoSource", s.sourceSkipped);
  // Witness fields, for a field report that has no CAN log. tripId is the ID the
  // car's own trip planning was seen on - "0x082", "0x347" on HW4, or "unknown"
  // until the car has sent one (blockedReason NO_TRIP_ID). srcRaw is the last frame
  // the car itself sent on it, lastTxRaw the frame this engine sent - a constant
  // per ID, "AB 50 C8 13 FF 03 8E 14" on 0x082 and "AF 24 9D 1D FF 03 F2 07" on
  // 0x347, every 100 ms - so the src* booleans describe the car's own claim rather
  // than a decision this feature made on it.
  jw.string("tripId", preheatTripIdName(s.tripId));
  jw.string("srcRaw", s.sourceSeen ? lab3f8RawHex(s.srcRaw, PREHEAT_DLC) : String());
  jw.u32("srcAgeMs", s.sourceAgeMs);
  jw.boolean("srcEnergiesValid", s.srcEnergiesValid);
  jw.boolean("srcRouteBits", s.srcRouteBits);
  jw.boolean("energyCacheValid", s.energyCacheValid);
  jw.string("lastTxRaw", s.lastTxValid ? lab3f8RawHex(s.lastTxRaw, PREHEAT_DLC) : String());
  jw.boolean("packSeen", s.packSeen);
  jw.fixed("packTempMinC", s.packTempMinCx10, 1);
  jw.fixed("packTempMaxC", s.packTempMaxCx10, 1);
  // The car's own average, BMS_thermistorTAvg (0x332 mux 0). It is the number the
  // auto-off compares AND the one the PACK TEMP cell prints, and the cell
  // alternates it with the range above. It is read from the car rather than
  // computed from min/max: across 180 mux-0 frames of the eight captures the
  // derived pair disagrees with what the car sends in 111 of them, by up to
  // 0.5 C. The tab does no arithmetic on sensor readings, so it could not be
  // derived in the browser anyway.
  jw.fixed("packTempAvgC", s.packAvgCx10, 1);
  jw.boolean("bmsSeen", s.bmsSeen);
  jw.boolean("bmsPreconditionAllowed", s.bmsAllowed);
  jw.boolean("bmsHeatingWorthwhile", s.bmsWorthwhile);
  jw.boolean("bmsKeepWarmRequest", s.bmsKeepWarm);
  // 0x252 BMS_maxStationaryHeatPower: what the BMS will ALLOW the pack to be
  // heated with, not what is flowing. It is a raw telemetry row now rather than
  // the HEAT POWER cell, because the two are not the same number: a PASSIVE log
  // read 0.00 kW here in all 1213 of its frames while the drive units held 3.60 kW
  // each for 34 seconds, and a research capture read 5.00 kW in the
  // home-route segment where nothing was heating at all. The value is served as
  // ptHeatLimitKw with the age of the frame it came from.
  jw.boolean("coolantSeen", s.coolantSeen);
  jw.fixed("coolantFlowLpm", (int32_t)s.coolantLpmX10, 1);
  jw.boolean("heatingSeen", s.heatingSeen);
  // Stator heating, from the drive units' own 10 Hz power frames (0x2E5 front,
  // 0x266 rear) - the only kW reading of pack heating that decodes on this bus.
  // The strip prints the two sides as a pair and the HEAT POWER cell as their
  // sum; statorHeatKw is that sum, computed here so the tab does no arithmetic on
  // sensor readings.
  jw.boolean("statorFrontSeen", s.statorFrontSeen);
  jw.u32("statorFrontAgeMs", s.statorFrontAgeMs);
  jw.fixed("statorHeatFrontKw", (int32_t)s.statorFrontKwx100, 2);
  jw.boolean("statorRearSeen", s.statorRearSeen);
  jw.u32("statorRearAgeMs", s.statorRearAgeMs);
  jw.fixed("statorHeatRearKw", (int32_t)s.statorRearKwx100, 2);
  jw.fixed("statorHeatKw",
           (int32_t)(s.statorFrontKwx100 + s.statorRearKwx100), 2);
  jw.boolean("heatingActive", s.heatingActive);
  // Why the engine last switched itself off. The payload is a constant, so a
  // stator stall is the one failure a field report cannot see in lastTxRaw: the
  // frame looks correct on the way out and nothing heats. autoOffReason reads
  // "STATOR_STALL" for exactly that case. This is the ONLY surface of it: the tab
  // shows the reason in the status chip and paints nothing else -
  // no red row and no count of the silence - so a stall is read here.
  jw.string("autoOffReason", preheatAutoOffReasonName(s.autoOffReason));
  // Per-signal telemetry, each value next to the age of the frame it came from.
  // The seven signals live in four different IDs, so a single freshness figure
  // for the card would hide a stale row behind a fresh one.
  jw.boolean("ptAvgSeen", s.avgSeen);
  jw.u32("ptAvgAgeMs", s.avgAgeMs);
  jw.fixed("ptPackAvgC", (int32_t)s.packAvgCx10, 1);
  jw.boolean("ptMaxPackSeen", s.maxPackSeen);
  jw.u32("ptMaxPackAgeMs", s.maxPackAgeMs);
  jw.fixed("ptMaxPackC", (int32_t)s.maxPackCx10, 1);
  jw.boolean("ptFlowReqSeen", s.flowReqSeen);
  jw.u32("ptFlowReqAgeMs", s.flowReqAgeMs);
  jw.fixed("ptFlowReqLpm", (int32_t)s.flowReqLpmX4 * 25, 2);
  jw.boolean("ptCellTargetSeen", s.cellTargetSeen);
  jw.u32("ptCellTargetAgeMs", s.cellTargetAgeMs);
  jw.fixed("ptCellTargetC", (int32_t)s.cellTargetCx4 * 25, 2);
  jw.boolean("ptHpPowerSeen", s.hpPowerSeen);
  jw.u32("ptHpPowerAgeMs", s.hpPowerAgeMs);
  jw.u32("ptHpPowerW", s.hpPowerW);
  jw.boolean("ptPumpSeen", s.pumpSeen);
  jw.u32("ptPumpAgeMs", s.pumpAgeMs);
  jw.u32("ptPumpRpm", s.pumpRpm);
  // 0x321 byte3 VCFRONT_tempAmbient: the car's own outside-air reading. A witness
  // for the strip's AMBIENT cell, measured constant per session in the captures
  // (8.5 C in the reference capture, 11.5 C in a PASSIVE capture).
  jw.boolean("ptAmbientSeen", s.ambientSeen);
  jw.u32("ptAmbientAgeMs", s.ambientAgeMs);
  jw.fixed("ptAmbientC", (int32_t)s.ambientCx10, 1);
  // 0x252 BMS_maxStationaryHeatPower: a permission from the BMS, not a flow.
  jw.boolean("ptHeatLimitSeen", s.heatSeen);
  jw.u32("ptHeatLimitAgeMs", s.heatAgeMs);
  jw.fixed("ptHeatLimitKw", (int32_t)s.heatKwx100, 2);
  // Diagnostics past the contract, for the read-only support card.
  jw.u32("echoCount", s.echoCount);
  jw.u32("latUs", s.latUs);
  jw.u32("lastTxAgeMs", s.lastTxAgeMs);
  jw.u32("maxTxGapMs", s.maxTxGapMs);
  jw.u32("autoOffCount", s.autoOffCount);
  jw.string("lastSkipReason", preheatSkipReasonName(s.lastSkipReason));
  jw.u32("skipDisabled", preheatRuntimeSkipCount(PREHEAT_SKIP_DISABLED));
  jw.u32("skipUnsupported", preheatRuntimeSkipCount(PREHEAT_SKIP_UNSUPPORTED));
  jw.u32("skipBootDelay", preheatRuntimeSkipCount(PREHEAT_SKIP_BOOT_DELAY));
  jw.u32("skipWarmup", preheatRuntimeSkipCount(PREHEAT_SKIP_WARMUP));
  jw.u32("skipBusSilent", preheatRuntimeSkipCount(PREHEAT_SKIP_BUS_SILENT));
  jw.u32("skipNoTripId", preheatRuntimeSkipCount(PREHEAT_SKIP_NO_TRIP_ID));
  // Immediate reassertion, counted per armed session. carConflict is how many of
  // the car's own trip frames disagreed with ours, replyTx how many of them we
  // answered, replyLat* how long that took from the car's frame. heatDrops counts
  // hot->cold edges of the heat witness while transmitting, heatDropsNearCar those
  // within 3 s of a disagreeing car frame - the field verdict on this revision.
  jw.u32("carConflict", s.carConflict);
  jw.u32("replyTx", s.replyTx);
  jw.u32("replyFail", s.replyFail);
  jw.u32("replyLatLastMs", s.replyLatLastMs);
  jw.u32("replyLatMaxMs", s.replyLatMaxMs);
  jw.u32("heatDrops", s.heatDrops);
  jw.u32("heatDropsNearCar", s.heatDropsNearCar);
  // Thermal schematic: the tab's own drawing of the service "Thermal" screen. Each
  // value carries the age of its source frame (UINT32_MAX = never seen); the tab
  // prints a dash for anything older than its window (5 s for the 10 Hz frames,
  // 15 s for the slow ones). C and LPM are x10 fixed point.
  jw.u32("thVitalsAgeMs", s.thVitalsAgeMs);
  jw.u32("thPumpBatRpm", s.thPumpBatRpm);
  jw.u32("thPumpPtRpm", s.thPumpPtRpm);
  jw.u32("thFanRpm", s.thFanRpm);
  // Coolant valve, 0x201 index 1: where it is (0 SERIES, 1 PARALLEL, 2 BLEND,
  // 3 AMBIENT_SOURCE) and what the heat pump asks (2 SERIES_BYPASS, 4 AMBIENT...);
  // thHeatPump from 0x3A1 says Octovalve (true) or the legacy 4-way valve.
  jw.u32("thModeAgeMs", s.thModeAgeMs);
  jw.u32("thValveMode", s.thValveMode);
  jw.u32("thHpReq", s.thHpReq);
  jw.u32("thSysAgeMs", s.thSysAgeMs);
  jw.boolean("thHeatPump", s.thHeatPump);
  jw.u32("thInletsAgeMs", s.thInletsAgeMs);
  jw.fixed("thBatInletC", s.thBatInletCx10, 1);
  jw.fixed("thPtInletC", s.thPtInletCx10, 1);
  jw.u32("thFlowsAgeMs", s.thFlowsAgeMs);
  jw.fixed("thFlowBatLpm", (int32_t)s.thFlowBatLpmX10, 1);
  jw.fixed("thFlowPtLpm", (int32_t)s.thFlowPtLpmX10, 1);
  jw.u32("thPcsAgeMs", s.thPcsAgeMs);
  jw.fixed("thDcdcC", s.thDcdcCx10, 1);
  jw.fixed("thChargerC", s.thChargerCx10, 1);
  jw.u32("thInvFrontAgeMs", s.thInvFrontAgeMs);
  jw.i32("thInvFrontC", s.thInvFrontC);
  jw.u32("thInvRearAgeMs", s.thInvRearAgeMs);
  jw.i32("thInvRearC", s.thInvRearC);
  jw.u32("thApAgeMs", s.thApAgeMs);
  jw.i32("thApC", s.thApC);
  jw.u32("thInfoAgeMs", s.thInfoAgeMs);
  jw.i32("thInfoC", s.thInfoC);
  // True once more answers went out in a second than the car could ever ask for:
  // a loop, and the engine then runs on the 10 Hz frame alone for the session.
  jw.boolean("replyBreaker", s.replyBreaker);
  jw.finish();
  return j;
}

static void httpPreheatStats() {
  server.send(200, "application/json", preheatStatsToJson());
}

static void httpPreheatSet() {
  const bool hasEnabled = server.hasArg("enabled");
  const bool hasTarget = server.hasArg("targetC");
  if (!hasEnabled && !hasTarget) {
    server.send(400, "application/json",
                "{\"ok\":false,\"error\":\"enabled or targetC is required\"}");
    return;
  }
  bool enabled = false;
  if (hasEnabled && !httpBoolArg("enabled", enabled)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid enabled\"}");
    return;
  }
  int32_t targetCx10 = 0;
  if (hasTarget &&
      !httpDecimalTenthsInRange(server.arg("targetC"), PREHEAT_TARGET_MIN_CX10,
                                PREHEAT_TARGET_MAX_CX10, targetCx10)) {
    server.send(400, "application/json",
                "{\"ok\":false,\"error\":\"targetC must be 20.0..50.0\"}");
    return;
  }
  // Turning the engine off is always allowed, so an unsupported profile can
  // still be returned to a safe state.
  if (((hasEnabled && enabled) || hasTarget) &&
      !activeProfilePreheatSupported()) {
    server.send(409, "application/json",
                "{\"ok\":false,\"error\":\"preheat requires the Vehicle/Body CAN\"}");
    return;
  }
  if (hasTarget && !preheatSetTargetCx10(targetCx10)) {
    server.send(500, "application/json",
                "{\"ok\":false,\"error\":\"Settings could not be saved\"}");
    return;
  }
  if (hasEnabled && !preheatSetEnabled(enabled)) {
    server.send(500, "application/json",
                "{\"ok\":false,\"error\":\"Settings could not be saved\"}");
    return;
  }
  server.send(200, "application/json", preheatStatsToJson());
}

static String summonHeartbeatOverrideStatsToJson() {
  const uint32_t now = (uint32_t)millis();
  const uint32_t epoch = canTxEpochSnapshot();
  bool enabled, stockValid, appliedValid;
  uint8_t selectedValue, stockValue = 0xFFu, appliedValue;
  uint32_t stockMs, stockEpoch, appliedMs, appliedCount, txFail, blocked;
  portENTER_CRITICAL(&lab3f8Mux);
  enabled = summonHeartbeatOverrideEnabled;
  selectedValue = summonHeartbeatOverrideValue;
  stockEpoch = lab3f8CanBEpoch;
  stockValid = lab3f8CanBValid && lab3f8CanBDlc == 8u &&
      epoch != 0u && stockEpoch == epoch;
  if (stockValid) stockValue = (uint8_t)((lab3f8CanBData[0] >> 2) & 0x03u);
  stockMs = lab3f8CanBLastMs;
  appliedValid = summonHeartbeatLastAppliedValid;
  appliedValue = summonHeartbeatLastAppliedValue;
  appliedMs = summonHeartbeatLastAppliedMs;
  appliedCount = summonHeartbeatAppliedCount;
  txFail = summonHeartbeatTxFail;
  blocked = summonHeartbeatBlocked;
  portEXIT_CRITICAL(&lab3f8Mux);

  const bool supported = summonHeartbeatOverrideSupported();
  const uint32_t stockAge = stockValid ? (uint32_t)(now - stockMs) : 999999u;
  const bool stockFresh = stockValid && stockAge <= LAB3F8_FRESH_MS_PURE;
  const bool gateOpen = labMenuEnabled && supported;
  const char *state = !supported ? "UNSUPPORTED" : !labMenuEnabled ? "LAB_DISABLED" :
      !enabled ? "OFF" : !stockFresh ? "WAIT_STOCK" : "ACTIVE";
  String json;
  JsonWriterArduino jw(json);
  jw.boolean("ok", true);
  jw.boolean("supported", supported);
  jw.boolean("labEnabled", labMenuEnabled);
  jw.boolean("enabled", enabled);
  jw.u32("selectedValue", selectedValue);
  jw.boolean("gateOpen", gateOpen);
  jw.boolean("stockValid", stockValid);
  jw.boolean("stockFresh", stockFresh);
  jw.i32("stockValue", stockValid ? (int32_t)stockValue : -1);
  jw.u32("stockAgeMs", stockAge);
  jw.boolean("lastAppliedValid", appliedValid);
  jw.i32("lastAppliedValue", appliedValid ? (int32_t)appliedValue : -1);
  jw.u32("lastAppliedAgeMs",
      appliedValid ? (uint32_t)(now - appliedMs) : 999999u);
  jw.u32("appliedCount", appliedCount);
  jw.u32("txFail", txFail);
  jw.u32("blocked", blocked);
  jw.string("state", state);
  jw.finish();
  return json;
}

static void httpSummonRangeStats() {
  server.send(200, "application/json", sruStatsJson());
}

static void httpSummonRangeUpdate() {
  if (!server.hasArg("enabled")) {
    server.send(400, "application/json", "{\"error\":\"invalid-enabled\"}");
    return;
  }
  const String a = server.arg("enabled");
  bool enabled = false;
  if (a == "1" || a == "true" || a == "on") enabled = true;
  else if (a == "0" || a == "false" || a == "off") enabled = false;
  else {
    server.send(400, "application/json", "{\"error\":\"invalid-enabled\"}");
    return;
  }
  if (activeProfileIsYl()) {
    server.send(409, "application/json", "{\"error\":\"unsupported-profile\"}");
    return;
  }
  if (!sruSetEnabled(enabled)) {
    server.send(503, "application/json", "{\"error\":\"save-failed-or-busy\"}");
    return;
  }
  httpSummonRangeStats();
}

static void httpSummonHeartbeatOverrideStats() {
  server.send(200, "application/json", summonHeartbeatOverrideStatsToJson());
}

static void httpSummonHeartbeatOverrideUpdate() {
  if (!server.hasArg("enabled") || !server.hasArg("value")) {
    server.send(400, "application/json",
        "{\"ok\":false,\"error\":\"enabled and value required\"}");
    return;
  }
  bool enabled;
  if (!httpBoolArg("enabled", enabled)) {
    server.send(400, "application/json",
        "{\"ok\":false,\"error\":\"invalid enabled\"}");
    return;
  }
  const String valueArg = server.arg("value");
  if (valueArg != "0" && valueArg != "1" &&
      valueArg != "2" && valueArg != "3") {
    server.send(400, "application/json",
        "{\"ok\":false,\"error\":\"invalid value\"}");
    return;
  }
  if (enabled && !labMenuEnabled) {
    server.send(409, "application/json",
        "{\"ok\":false,\"error\":\"LAB disabled\"}");
    return;
  }
  if (enabled && !summonHeartbeatOverrideSupported()) {
    server.send(409, "application/json",
        "{\"ok\":false,\"error\":\"Invalid vehicle topology\"}");
    return;
  }
  if (!summonHeartbeatOverrideApply(enabled, (uint8_t)valueArg.toInt())) {
    server.send(503, "application/json",
        "{\"ok\":false,\"error\":\"TX barrier unavailable\"}");
    return;
  }
  server.send(200, "application/json", summonHeartbeatOverrideStatsToJson());
}

static void writeNagHumanV1ConfigJson(JsonWriterArduino &jw,
                                      const ModeHBaseConfigPure &config) {
  jw.raw("tuningEditable", "true");
  jw.fixed("peakMinNm", (int32_t)config.peakMinRaw, 2u);
  jw.fixed("peakMaxNm", (int32_t)config.peakMaxRaw, 2u);
  jw.u32("waitMinMs", (uint32_t)config.waitMinMs);
  jw.u32("waitMaxMs", (uint32_t)config.waitMaxMs);
  jw.u32("refractoryMinMs", (uint32_t)config.refractoryMinMs);
  jw.u32("refractoryMaxMs", (uint32_t)config.refractoryMaxMs);
}

static void writeNagHumanV1StateJson(JsonWriterArduino &jw,
                                     const ModeHBaseStatePure &state,
                                     uint16_t outputRaw,
                                     uint8_t stopBehavior) {
  jw.string("phase", modeHBasePhaseNamePure(state.phase));
  jw.string("motion", modeHBaseMotionNamePure(state.motion));
  jw.string("eventType", modeHBaseEventTypeNamePure(state.event.type));
  jw.fixed("activeEventPeakNm", (int32_t)state.event.peakRaw, 2u);
  jw.u32("eventCount", (uint32_t)state.eventCount);
  jw.fixed("outputNm", (int32_t)outputRaw - 2050, 2u);
  jw.boolean("carrier", state.carrier);
  jw.boolean("stopCarrierActive",
             state.phase == MH_PAUSED_STOPPED &&
                 stopBehavior == H_STOP_STOCK_CARRIER);
}

static String nagHumanProfileStatsToJson() {
  const uint8_t variant = nagHumanVariantSnapshot();
  uint8_t stopBehavior = nagModeHDefaultStopBehaviorPure();
  uint32_t stopCarrierTxOk = 0;
  portENTER_CRITICAL(&nagCfgMux);
  stopBehavior = nagModeHStopBehaviorValidPure(nagCfg.modeHStopBehavior)
      ? nagCfg.modeHStopBehavior : nagModeHDefaultStopBehaviorPure();
  portEXIT_CRITICAL(&nagCfgMux);
  portENTER_CRITICAL(&nagDiagMux);
  stopCarrierTxOk = nagStopCarrierTxOk;
  portEXIT_CRITICAL(&nagDiagMux);
  String j;
  j.reserve(1300);
  JsonWriterArduino jw(j);
  jw.u32("variant", (uint32_t)(variant));
  jw.string("variantCode", nagModeHVariantCodePure(variant));
  jw.string("variantLabel", nagModeHVariantLabelPure(variant));
  jw.u32("stopBehavior", (uint32_t)(stopBehavior));
  jw.string("stopBehaviorName", nagModeHStopBehaviorNamePure(stopBehavior));
  jw.u32("stopCarrierTxOk", stopCarrierTxOk);
{
    const ModeHConfigPure c = modeHRuntimeConfigSnapshot();
    const ModeHStatePure state = modeHRuntimeSnapshot();
    const uint16_t outputRaw = state.base.outputRaw != 0u ? state.base.outputRaw : MODE_H_BASE_TORQUE_CENTER_RAW;
    writeNagHumanV1ConfigJson(jw, c.base);
    jw.fixed("carrierMinNm", (int32_t)c.carrierMinRaw, 2u);
    jw.fixed("carrierMaxNm", (int32_t)c.carrierMaxRaw, 2u);
    jw.u32("hoPolicy", (uint32_t)c.hoPolicy);
    jw.string("hoPolicyName", modeHHandsOnHoPolicyNamePure(c.hoPolicy));
    jw.fixed("ho1ThresholdNm", (int32_t)c.ho1ThresholdRaw, 2u);
    jw.fixed("ho2ThresholdNm", (int32_t)c.ho2ThresholdRaw, 2u);
    jw.raw("negativeBiasPct", "80");
    jw.fixed("stockDeadbandNm", (int32_t)MODE_H_STOCK_DEADBAND_RAW, 2u);
    jw.string("carrierMode", "OPPOSITE_STOCK_PER_RX");
    jw.boolean("visualRescueEnabled", c.visualRescueEnabled);
    jw.u32("visualRescueDelayMs", (uint32_t)c.visualRescueDelayMs);
    jw.boolean("visualRescuePending", state.visualRescuePending);
    jw.u32("visualRescueCount", state.visualRescueCount);
    jw.fixed("carrierSampleNm", (int32_t)state.lastCarrierMagnitudeRaw, 2u);
    jw.boolean("carrierApplied", state.lastCarrierApplied);
    writeNagHumanV1StateJson(jw, state.base, outputRaw, stopBehavior);
  }
  jw.finish();
  return j;
}

static bool httpParseHumanNm(const String &arg, uint16_t &rawOut) {
  String text = arg;
  text.trim();
  return parseUnsignedCentiPure(text.c_str(), rawOut, 10000u);
}

static void httpNagHumanProfileStats() {
  if (!activeProfileNagTorqueSupported()) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"NAG unavailable for current topology\"}");
    return;
  }
  server.send(200, "application/json", nagHumanProfileStatsToJson());
}

static void httpNagHumanProfileUpdate() {
  if (!activeProfileNagTorqueSupported()) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"NAG unavailable for current topology\"}");
    return;
  }


  auto parse16=[&](const char* name,uint16_t& dst)->bool{
    if(!server.hasArg(name)) return true;
    String v=server.arg(name); char* e=nullptr; long n=strtol(v.c_str(),&e,10);
    if(!e||*e!='\0'||n<0||n>65535) return false;
    dst=(uint16_t)n; return true;
  };

{
    ModeHConfigPure c = modeHRuntimeConfigSnapshot();
    uint16_t peakMinRaw=c.base.peakMinRaw, peakMaxRaw=c.base.peakMaxRaw;
    uint16_t waitMinMs=c.base.waitMinMs, waitMaxMs=c.base.waitMaxMs;
    uint16_t refMinMs=c.base.refractoryMinMs, refMaxMs=c.base.refractoryMaxMs;
    uint16_t carrierMinRaw=c.carrierMinRaw, carrierMaxRaw=c.carrierMaxRaw;
    uint16_t ho1Raw=c.ho1ThresholdRaw, ho2Raw=c.ho2ThresholdRaw;
    uint16_t visualRescueDelayMs=c.visualRescueDelayMs;
    uint8_t hoPolicy=c.hoPolicy;
    bool visualRescueEnabled=c.visualRescueEnabled;
    if (server.hasArg("peakMinNm") && !httpParseHumanNm(server.arg("peakMinNm"), peakMinRaw)) { server.send(400,"application/json","{\"ok\":false,\"error\":\"invalid peakMinNm\"}"); return; }
    if (server.hasArg("peakMaxNm") && !httpParseHumanNm(server.arg("peakMaxNm"), peakMaxRaw)) { server.send(400,"application/json","{\"ok\":false,\"error\":\"invalid peakMaxNm\"}"); return; }
    if (server.hasArg("carrierMinNm") && !httpParseHumanNm(server.arg("carrierMinNm"), carrierMinRaw)) { server.send(400,"application/json","{\"ok\":false,\"error\":\"invalid carrierMinNm\"}"); return; }
    if (server.hasArg("carrierMaxNm") && !httpParseHumanNm(server.arg("carrierMaxNm"), carrierMaxRaw)) { server.send(400,"application/json","{\"ok\":false,\"error\":\"invalid carrierMaxNm\"}"); return; }
    if (server.hasArg("ho1ThresholdNm") && !httpParseHumanNm(server.arg("ho1ThresholdNm"), ho1Raw)) { server.send(400,"application/json","{\"ok\":false,\"error\":\"invalid ho1ThresholdNm\"}"); return; }
    if (server.hasArg("ho2ThresholdNm") && !httpParseHumanNm(server.arg("ho2ThresholdNm"), ho2Raw)) { server.send(400,"application/json","{\"ok\":false,\"error\":\"invalid ho2ThresholdNm\"}"); return; }
    if (!parse16("waitMinMs",waitMinMs)||!parse16("waitMaxMs",waitMaxMs)||!parse16("refractoryMinMs",refMinMs)||!parse16("refractoryMaxMs",refMaxMs)||!parse16("visualRescueDelayMs",visualRescueDelayMs)) { server.send(400,"application/json","{\"ok\":false,\"error\":\"invalid Mode H timing\"}"); return; }
    if (server.hasArg("hoPolicy")) { int v=server.arg("hoPolicy").toInt(); if(v<0||v>255||!modeHHandsOnHoPolicyValidPure((uint8_t)v)){server.send(400,"application/json","{\"ok\":false,\"error\":\"invalid hoPolicy\"}");return;} hoPolicy=(uint8_t)v; }
    if (server.hasArg("visualRescueEnabled") && !httpBoolArg("visualRescueEnabled", visualRescueEnabled)) { server.send(400,"application/json","{\"ok\":false,\"error\":\"invalid visualRescueEnabled\"}"); return; }
    c.base.peakMinRaw=peakMinRaw; c.base.peakMaxRaw=peakMaxRaw;
    c.base.waitMinMs=waitMinMs; c.base.waitMaxMs=waitMaxMs;
    c.base.refractoryMinMs=refMinMs; c.base.refractoryMaxMs=refMaxMs;
    c.base.hoOverridePct=0u; c.carrierMinRaw=carrierMinRaw; c.carrierMaxRaw=carrierMaxRaw;
    c.hoPolicy=hoPolicy; c.ho1ThresholdRaw=ho1Raw; c.ho2ThresholdRaw=ho2Raw;
    c.visualRescueEnabled=visualRescueEnabled; c.visualRescueDelayMs=visualRescueDelayMs;
    if (!modeHConfigValidPure(c)) {
      server.send(400,"application/json","{\"ok\":false,\"error\":\"Rev.4 ranges invalid: peak 1.00..3.00 Nm, carrier 0.10..0.80 Nm, HO thresholds 0.10..3.00 Nm with HO1 <= HO2, wait 0.3..5.0 s, refractory 0.3..2.5 s, rescue delay 0..2.0 s\"}");
      return;
    }
    NagConfig config;
    portENTER_CRITICAL(&nagCfgMux); config = nagCfg; portEXIT_CRITICAL(&nagCfgMux);
    if (!nagCfgPersist(config, c, nagHumanVariant)) {
      server.send(500, "application/json", "{\"ok\":false,\"error\":\"Settings could not be saved\"}"); return;
    }
    (void)modeHRuntimeSetLabTuning(peakMinRaw,peakMaxRaw,waitMinMs,waitMaxMs,refMinMs,refMaxMs,
        carrierMinRaw,carrierMaxRaw,hoPolicy,ho1Raw,ho2Raw,visualRescueEnabled,visualRescueDelayMs);
  }
  server.send(200,"application/json",nagHumanProfileStatsToJson());
}

static void httpNagHumanProfileReset() {
  if (!activeProfileNagTorqueSupported()) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"NAG unavailable for current topology\"}");
    return;
  }
{
    const ModeHConfigPure d = modeHDefaultConfigPure();
    NagConfig config;
    portENTER_CRITICAL(&nagCfgMux); config = nagCfg; portEXIT_CRITICAL(&nagCfgMux);
    if (!nagCfgPersist(config, d, nagHumanVariant)) {
      server.send(500, "application/json", "{\"ok\":false,\"error\":\"Settings could not be saved\"}"); return;
    }
    (void)modeHRuntimeSetLabTuning(d.base.peakMinRaw,d.base.peakMaxRaw,
        d.base.waitMinMs,d.base.waitMaxMs,d.base.refractoryMinMs,d.base.refractoryMaxMs,
        d.carrierMinRaw,d.carrierMaxRaw,d.hoPolicy,d.ho1ThresholdRaw,d.ho2ThresholdRaw,
        d.visualRescueEnabled,d.visualRescueDelayMs);
  }
  server.send(200, "application/json", nagHumanProfileStatsToJson());
}

static void httpR79ApControlStats() {
  server.send(200, "application/json", r79ApControlStatsToJson());
}

static void httpR79ApControlUpdate() {
  if (!server.hasArg("enabled") || !server.hasArg("mode") ||
      !server.hasArg("delaySeconds") || !server.hasArg("allowManualDriving")) {
    server.send(400, "application/json", "{\"error\":\"missing-ap-control-setting\"}");
    return;
  }
  const String enabled = server.arg("enabled");
  const String mode = server.arg("mode");
  const String delay = server.arg("delaySeconds");
  const String allowManual = server.arg("allowManualDriving");
  uint16_t seconds = 0u;
  if ((enabled != "0" && enabled != "1") ||
      (mode != "0" && mode != "1") ||
      (allowManual != "0" && allowManual != "1") ||
      !r79DelayTextParsePure(delay.c_str(), 10u, seconds) || seconds < 2u) {
    server.send(400, "application/json", "{\"error\":\"invalid-ap-control-setting\"}");
    return;
  }
  const R79ApGateConfigPure next = {enabled == "1", (uint8_t)(mode == "1"), (uint8_t)seconds, allowManual == "1"};
  if (!r79ApControlApply(next)) {
    server.send(503, "application/json", "{\"error\":\"ap-control-save-failed\"}");
    return;
  }
  server.send(200, "application/json", r79ApControlStatsToJson());
}

static void httpR79Stats() { server.send(200, "application/json", r79StatsToJson()); }
static void httpR79Update() {
  if (server.hasArg("mode") || server.hasArg("mode2Reinject") ||
      server.hasArg("mode2DelayMs")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"r79-mode-fixed-to-1\"}");
    return;
  }

  if (server.hasArg("enabled")) {
    if (server.hasArg("hw3Enabled") || server.hasArg("mode") || server.hasArg("bit18Mode") ||
        server.hasArg("mode1TxWaitMode") || server.hasArg("mode1Reinject") ||
        server.hasArg("mode1DelayMs") || server.hasArg("mode2Reinject") ||
        server.hasArg("mode2DelayMs")) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"mixed-r79-enabled-settings\"}");
      return;
    }
    const String raw = server.arg("enabled");
    if (raw != "0" && raw != "1") {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"enabled-must-be-0-or-1\"}");
      return;
    }
    if (!r79EnabledApply(raw == "1")) {
      server.send(503, "application/json", "{\"ok\":false,\"error\":\"r79-enabled-save-failed\"}");
      return;
    }
    server.send(200, "application/json", r79StatsToJson());
    return;
  }

  if (server.hasArg("hw3Enabled")) {
    // One scalar transaction; do not partially commit a mixed settings request.
    if (server.hasArg("mode") || server.hasArg("bit18Mode") ||
        server.hasArg("mode1TxWaitMode") || server.hasArg("mode1Reinject") ||
        server.hasArg("mode1DelayMs") || server.hasArg("mode2Reinject") ||
        server.hasArg("mode2DelayMs")) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"mixed-hw3-settings\"}");
      return;
    }
    const String raw = server.arg("hw3Enabled");
    if (raw != "0" && raw != "1") {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"hw3Enabled-must-be-0-or-1\"}");
      return;
    }
    if (raw == "1" && !activeProfileR79Hw3Supported()) {
      server.send(409, "application/json", "{\"ok\":false,\"error\":\"hw3-unsupported-profile\"}");
      return;
    }
    if (!r79Hw3Apply(raw == "1")) {
      server.send(503, "application/json", "{\"ok\":false,\"error\":\"hw3-save-failed\"}");
      return;
    }
    server.send(200, "application/json", r79StatsToJson());
    return;
  }
  const bool hasBit18 = server.hasArg("bit18Mode");
  const bool hasMode1Wait = server.hasArg("mode1TxWaitMode");
  const bool hasMode1Reinject = server.hasArg("mode1Reinject");
  const bool hasMode1Delay = server.hasArg("mode1DelayMs");
  if (!hasBit18 && !hasMode1Wait && !hasMode1Reinject && !hasMode1Delay) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"missing-r79-setting\"}");
    return;
  }
  uint8_t nextBit18, nextMode1Wait;
  bool nextMode1Reinject;
  uint16_t nextMode1Delay;
  portENTER_CRITICAL(&r79LabMux);
  nextBit18 = r79Bit18Policy;
  nextMode1Wait = r79Mode1TxWaitMode;
  nextMode1Reinject = r79Mode1ReinjectEnabled;
  nextMode1Delay = r79Mode1DelayMs;
  portEXIT_CRITICAL(&r79LabMux);
  if (hasBit18) {
    const String raw = server.arg("bit18Mode");
    if (raw != "0" && raw != "1") {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"bit18Mode-must-be-0-or-1\"}");
      return;
    }
    nextBit18 = (uint8_t)raw.toInt();
  }
  if (hasMode1Wait) {
    const String raw = server.arg("mode1TxWaitMode");
    if (raw != "0" && raw != "1") {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"mode1TxWaitMode-must-be-0-or-1\"}");
      return;
    }
    nextMode1Wait = (uint8_t)raw.toInt();
  }
  if (hasMode1Reinject) {
    const String raw = server.arg("mode1Reinject");
    if (raw != "0" && raw != "1" && raw != "false" && raw != "true") {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid-mode1Reinject\"}");
      return;
    }
    nextMode1Reinject = httpBoolValue(raw, HttpBoolPolicy::LegacyOneTrue);
  }
  if (hasMode1Delay) {
    const String rawText = server.arg("mode1DelayMs");
    uint16_t raw = 0u;
    if (!r79DelayTextParsePure(
            rawText.c_str(), R79_FIXED_QUIET_HARD_END_MS_PURE, raw)) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"mode1DelayMs-must-be-0-to-340\"}");
      return;
    }
    nextMode1Delay = raw;
  }
  uint8_t currentBit18, currentMode1Wait;
  bool currentMode1Reinject;
  uint16_t currentMode1Delay;
  portENTER_CRITICAL(&r79LabMux);
  currentBit18 = r79Bit18Policy;
  currentMode1Wait = r79Mode1TxWaitMode;
  currentMode1Reinject = r79Mode1ReinjectEnabled;
  currentMode1Delay = r79Mode1DelayMs;
  portEXIT_CRITICAL(&r79LabMux);
  const bool onlyMode1ReinjectChanged =
      nextMode1Reinject != currentMode1Reinject &&
      nextBit18 == currentBit18 &&
      nextMode1Wait == currentMode1Wait &&
      nextMode1Delay == currentMode1Delay;
  const bool disablingMode1Reinject =
      currentMode1Reinject && !nextMode1Reinject;

  const R79CfgSnapshot next = {nextBit18, nextMode1Wait,
      nextMode1Reinject, nextMode1Delay};
  if (!r79CfgPersistCandidate(next)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"Settings could not be saved\"}"); return;
  }
  if (!onlyMode1ReinjectChanged) setCanTxAdministrativeHold(true);
  portENTER_CRITICAL(&r79LabMux);
  r79Bit18Policy = r79Bit18PolicySanitizePure(nextBit18);
  r79Mode1TxWaitMode = r79Mode1WaitModeSanitizePure(nextMode1Wait);
  r79Mode1ReinjectEnabled = nextMode1Reinject;
  r79Mode1DelayMs = r79FixedQuietDelaySanitizePure(nextMode1Delay);
  r79FixedQuietState = {};
  if (onlyMode1ReinjectChanged) {
    if (disablingMode1Reinject &&
        r79Mode1DisableCancelsRetryPure(
            r79RetryPending, r79RetryOriginKind == R79LAB_TX_PERIODIC)) {
      r79RetryPending = false;
      r79RetryIndex = 0;
      r79RetryOriginKind = R79LAB_TX_NONE;
      r79RetryDueMs = 0;
      r79RetryGeneration = 0u;
    }
  } else {
    r79RetryPending = false;
    r79RetryIndex = 0;
    r79RetryOriginKind = R79LAB_TX_NONE;
    r79RetryDueMs = 0;
    r79RetryGeneration = 0u;
  }
  portEXIT_CRITICAL(&r79LabMux);
  if (disablingMode1Reinject)
    canTxCancellationGenerationAdvance(&r79Mode1PostMux2Generation);

  if (!onlyMode1ReinjectChanged) setCanTxAdministrativeHold(false);
  server.send(200, "application/json", r79StatsToJson());
}
static void httpUlcStats() {
  server.send(200, "application/json", ulcStatsToJson());
}

static void httpUlcUpdate() {
  FeatureConfigMigrationPure before = featureConfigRuntimeSnapshot();
  FeatureConfigMigrationPure next = before;
  bool any = false;
  if (server.hasArg("alcOff")) {
    bool enabled;
    if (!httpBoolArg("alcOff", enabled)) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid alcOff\"}"); return;
    }
    next.ulc.alcOffHighwayEnabled = enabled; any = true;
  }
  if (server.hasArg("blind")) {
    const String arg = server.arg("blind");
    if (arg == "stock") next.ulc.blindSpotMode = LAB3F8_STOCK;
    else if (arg == "0" || arg == "1" || arg == "2") next.ulc.blindSpotMode = (uint8_t)arg.toInt();
    else { server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid blind\"}"); return; }
    any = true;
  }
  if (server.hasArg("ulcOff")) {
    const String arg = server.arg("ulcOff");
    if (arg == "stock") next.ulc.ulcOffHighwayMode = LAB3F8_STOCK;
    else if (arg == "0" || arg == "1") next.ulc.ulcOffHighwayMode = (uint8_t)arg.toInt();
    else { server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid ulcOff\"}"); return; }
    any = true;
  }
  if (server.hasArg("confirm")) {
    if (!httpBoolArg("confirm", next.ulc.confirmFreeEnabled)) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid confirm\"}"); return;
    }
    if (next.ulc.confirmFreeEnabled && !activeProfileUlcNoConfirmSupported()) {
      server.send(409, "application/json", "{\"ok\":false,\"error\":\"Confirm-Free unsupported\"}"); return;
    }
    any = true;
  }
  if (server.hasArg("timing")) {
    const String arg = server.arg("timing");
    if (arg != "0" && arg != "1") {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid timing\"}"); return;
    }
    next.ulc.confirmFreeTiming = (uint8_t)arg.toInt(); any = true;
  }
  if (!any) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"no setting supplied\"}"); return;
  }

  if (!ulcCfgPersistCandidate(next)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"NVS write failed\"}"); return;
  }
  portENTER_CRITICAL(&lab3f8Mux);
  lab3f8AlcMode = next.ulc.alcOffHighwayEnabled ? LAB3F8_ALC_FORCE_ON : LAB3F8_ALC_STOCK;
  lab3f8UlcBlindMode = next.ulc.blindSpotMode;
  lab3f8UlcOffHighwayMode = next.ulc.ulcOffHighwayMode;
  ulcNoConfirmEnabled = next.ulc.confirmFreeEnabled;
  ulcNoConfirmTimingMode = next.ulc.confirmFreeTiming;
  portEXIT_CRITICAL(&lab3f8Mux);

  if (next.ulc.confirmFreeEnabled) {
    portENTER_CRITICAL(&blinkAMux);
    autoBlinkerClearPendingLocked();
    oneShotTurn = STALK_IDLE; oneShotUntil = 0; oneShotReleaseAt = 0; activeTurn = STALK_IDLE;
    portEXIT_CRITICAL(&blinkAMux);
  }
  server.send(200, "application/json", ulcStatsToJson());
}


static void httpAutoLaneChangeLabStats() {
  server.send(200, "application/json", ulcStatsToJson());
}


static void httpVisionControlStats() {
  server.send(200, "application/json", getVisionControlStatsJson());
}

static void httpVisionControlUpdate() {
  if (!visionControlSupported()) {
    server.send(409, "application/json", "{\"error\":\"unsupported-profile\"}"); return;
  }
  const bool hasDisabled = server.hasArg("disabled"), hasBus = server.hasArg("bus");
  if ((!hasDisabled && !hasBus) || server.args() != (int)hasDisabled + (int)hasBus) {
    server.send(400, "application/json", "{\"error\":\"disabled-or-bus-only\"}"); return;
  }
  bool disabled = visionControlRequestDisabled();
  uint8_t bus = visionControlBusSnapshot();
  if (hasDisabled) {
    const String raw = server.arg("disabled");
    if (raw != "0" && raw != "1" && raw != "false" && raw != "true") {
      server.send(400, "application/json", "{\"error\":\"invalid-disabled\"}"); return;
    }
    disabled = httpBoolValue(raw, HttpBoolPolicy::LegacyOneTrue);
  }
  if (hasBus) {
    const String raw = server.arg("bus");
    if (raw != "0" && raw != "1") {
      server.send(400, "application/json", "{\"error\":\"invalid-bus\"}"); return;
    }
    bus = raw == "1" ? 1u : 0u;
  }
  if (!visionControlBusSupported(bus)) {
    server.send(409, "application/json", "{\"error\":\"unsupported-bus\"}"); return;
  }
  if (!visionControlApplySettings(disabled, bus)) {
    server.send(503, "application/json", "{\"error\":\"save-failed\"}"); return;
  }
  server.send(200, "application/json", getVisionControlStatsJson());
}


static void httpAutoLaneChangeLabUpdate() {
  const bool hasEnabled = server.hasArg("enabled");
  const bool hasBus = server.hasArg("bus");
  if (!hasEnabled && !hasBus) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"enabled or bus required\"}"); return;
  }
  FeatureConfigMigrationPure before = featureConfigRuntimeSnapshot();
  bool enabled = before.autoLaneChange.enabled;
  uint8_t targetBus = before.autoLaneChange.bus;
  if (hasEnabled && !httpBoolArg("enabled", enabled)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid enabled\"}"); return;
  }
  if (hasBus) {
    const String arg = server.arg("bus");
    if (arg != "1" && arg != "2" && arg != "3") {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid bus\"}"); return;
    }
    targetBus = (uint8_t)arg.toInt();
  }
  FeatureConfigMigrationPure next = before;
  next.autoLaneChange.enabled = enabled; next.autoLaneChange.bus = targetBus;
  if (!autoLaneChangeLabCfgPersistCandidate(next)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"NVS write failed\"}"); return;
  }
  portENTER_CRITICAL(&autoLc293Mux);
  uiAutoLaneChangeEnabled = enabled;
  uiAutoLaneChangeTargetBus = targetBus;
  portEXIT_CRITICAL(&autoLc293Mux);

  server.send(200, "application/json", ulcStatsToJson());
}

static String countryOverrideStatsToJson() {
  const uint32_t now = (uint32_t)millis();
  uint8_t mode, mapMode, lastBus, lastPage, lastResult;
  uint16_t lastId;
  uint32_t rx238, rx7ffA, rx7ffB, blocked, txOk, txFail, lastMs;
  bool lastValid;
  uint8_t lastRaw[8];
  portENTER_CRITICAL(&countryOverrideMux);
  mode = countryOverrideMode;
  mapMode = countryOverrideMapMode;
  rx238 = countryOverrideRx238;
  rx7ffA = countryOverrideRx7ffA;
  rx7ffB = countryOverrideRx7ffB;
  blocked = countryOverrideBlocked;
  txOk = countryOverrideTxOk;
  txFail = countryOverrideTxFail;
  lastValid = countryOverrideLastValid;
  lastResult = countryOverrideLastResult;
  lastBus = countryOverrideLastBus;
  lastPage = countryOverrideLastPage;
  lastId = countryOverrideLastId;
  lastMs = countryOverrideLastMs;
  memcpy(lastRaw, countryOverrideLastRaw, sizeof(lastRaw));
  portEXIT_CRITICAL(&countryOverrideMux);

  bool r79StockValid;
  uint32_t r79StockMs, r79StockRx;
  uint8_t r79StockRaw[8];
  portENTER_CRITICAL(&r79LabMux);
  r79StockValid = r79LabStockValid;
  r79StockMs = r79LabLastStockMs;
  r79StockRx = r79Lab3fdRx;
  memcpy(r79StockRaw, r79LabLastStockRaw, sizeof(r79StockRaw));
  portEXIT_CRITICAL(&r79LabMux);

  String s;
  s.reserve(820);
  JsonWriterArduino jw(s);
  jw.boolean("countrySupported",
      vehicleProfileTopologyValid(activeVehicleProfile, activeVehicleTopology));
  jw.i32("countryMode", (int32_t)mode);
  jw.string("countryModeName", mode == COUNTRY_OVERRIDE_US_PURE ? "US" :
      mode == COUNTRY_OVERRIDE_KR_PURE ? "KOREA" :
      mode == COUNTRY_OVERRIDE_NZ_PURE ? "NEW ZEALAND" : "STOCK");
  const bool gate = countryOverrideGateOpen();
  jw.i32("mode", (int32_t)mode);
  jw.string("modeName", mode == 1u ? "US" : mode == 2u ? "KOREA" : mode == 3u ? "NEW ZEALAND" : "STOCK");
  jw.i32("mapMode", (int32_t)mapMode);
  jw.string("mapModeName", mapMode == 1u ? "US" : mapMode == 2u ? "KOREA" : "STOCK");
  jw.boolean("gateAllowed", gate);
  jw.boolean("countryActive", gate && mode != 0u);
  jw.boolean("mapActive", gate && mapMode != 0u);
  jw.string("countryCanAName", activeProfileCanAName());
  jw.string("countryCanBName", activeProfileCanBName());
  jw.boolean("countryGateOpen", countryOverrideGateOpen());
  jw.u32("countryRx238", rx238);
  jw.u32("countryRx7ffA", rx7ffA);
  jw.u32("countryRx7ffB", rx7ffB);
  jw.u32("countryBlocked", blocked);
  jw.u32("countryTxOk", txOk);
  jw.u32("countryTxFail", txFail);
  jw.boolean("countryLastValid", lastValid);
  jw.string("countryLastResult", lastResult == 1u ? "QUEUED" : lastResult == 2u ? "FAILED" : "NONE");
  jw.i32("countryLastBus", (int32_t)lastBus);
  jw.i32("countryLastId", (int32_t)lastId);
  jw.i32("countryLastPage", lastValid && lastPage != 0xFFu ? (int32_t)lastPage : -1);
  jw.u32("countryLastAgeMs", !lastValid || lastMs == 0 ? 999999UL : (uint32_t)(now - lastMs));
  jw.string("countryLastRaw", lastValid ? lab3f8RawHex(lastRaw, 8) : String());
  jw.boolean("r79StockValid", r79StockValid);
  jw.u32("r79StockBit19", r79StockValid ? ((r79StockRaw[2] >> 3) & 0x01u) : 0u);
  jw.u32("r79StockBit47", r79StockValid ? ((r79StockRaw[5] >> 7) & 0x01u) : 0u);
  jw.u32("r79StockAgeMs", !r79StockValid || r79StockMs == 0
      ? 999999UL : (uint32_t)(now - r79StockMs));
  jw.u32("r79StockRx", r79StockRx);
  jw.string("r79StockRaw", r79StockValid ? lab3f8RawHex(r79StockRaw, 8) : String());
  jw.finish();
  return s;
}

static void httpCountryOverrideStats() {
#if P4_MY22_LEAN
  server.send(200, "application/json", "{\"ok\":true,\"supported\":false,\"countryMode\":0,\"mapMode\":0,\"note\":\"disabled-in-my22-lean\"}");
#else
  server.send(200, "application/json", countryOverrideStatsToJson());
#endif
}

static void httpCountryOverrideUpdate() {
#if P4_MY22_LEAN
  server.send(409, "application/json", "{\"ok\":false,\"supported\":false,\"error\":\"disabled-in-my22-lean\"}");
#else
  if (!vehicleProfileTopologyValid(activeVehicleProfile, activeVehicleTopology)) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"Invalid vehicle topology\"}"); return;
  }
  const bool hasCountry = server.hasArg("countryMode"), hasLegacy = server.hasArg("mode");
  const bool hasMap = server.hasArg("mapMode");
  if ((!hasCountry && !hasLegacy && !hasMap) || (hasCountry && hasLegacy)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"countryMode or mapMode required\"}"); return;
  }
  uint8_t country = countryOverrideModeSnapshot(), map = countryOverrideMapModeSnapshot();
  if (hasCountry || hasLegacy) {
    const String arg = server.arg(hasCountry ? "countryMode" : "mode");
    if (arg != "0" && arg != "1" && arg != "2" && arg != "3") {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid countryMode\"}"); return;
    }
    country = (uint8_t)arg.toInt();
  }
  if (hasMap) {
    const String arg = server.arg("mapMode");
    if (arg != "0" && arg != "1" && arg != "2") {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid mapMode\"}"); return;
    }
    map = (uint8_t)arg.toInt();
  }
  if (!countryOverrideApplySelection(country, map)) {
    server.send(503, "application/json", "{\"ok\":false,\"error\":\"settings save failed\"}"); return;
  }
  server.send(200, "application/json", countryOverrideStatsToJson());
#endif
}

static void httpBlinkAStats() {
  server.send(200, "application/json", blinkAStatsToJson());
}

static void httpBlinkAEnable() {
  if (!activeProfileAdvancedEapSupported()) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"Advanced EAP unavailable for current topology\"}");
    return;
  }
  if (!setAutoBlinkerEnabled(true, true)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"Settings could not be saved\"}"); return;
  }
  server.send(200, "application/json", blinkAStatsToJson());
}

static void httpBlinkADisable() {
  if (!setAutoBlinkerEnabled(false, true)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"Settings could not be saved\"}"); return;
  }
  server.send(200, "application/json", blinkAStatsToJson());
}

static void httpBlinkADelay() {
  SummonCfgSnapshot next = summonCfgRuntimeSnapshot();
  if (!activeProfileAdvancedEapSupported()) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"Advanced EAP unavailable for current topology\"}");
    return;
  }
  int v = server.hasArg("ms") ? server.arg("ms").toInt() : (int)BLINKA_AUTO_DELAY_DEFAULT_MS;
  v = constrain(v, 0, 30000);
  next.delayMs = (uint32_t)v;
  if (!summonCfgPersistCandidate(next)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"Settings could not be saved\"}"); return;
  }
  summonCfgRuntimeRestore(next);
  server.send(200, "application/json", blinkAStatsToJson());
}

static void httpBlinkATiming() {
  if (!activeProfileAdvancedEapSupported()) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"Advanced EAP unavailable for current topology\"}");
    return;
  }
  const bool hasNoa = server.hasArg("noaStabilizationSeconds");
  const bool hasPause = server.hasArg("cancelPauseSeconds");
  if (!hasNoa && !hasPause) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"no timing setting supplied\"}");
    return;
  }

  uint8_t previousNoa, nextNoa, nextPause;
  portENTER_CRITICAL(&blinkAMux);
  previousNoa = blinkANoaStabilizationSeconds;
  nextNoa = previousNoa;
  nextPause = blinkACancelPauseSeconds;
  portEXIT_CRITICAL(&blinkAMux);
  if (hasNoa) {
    const int value = server.arg("noaStabilizationSeconds").toInt();
    if (value < BLINKA_NOA_STABILIZE_MIN_S_PURE ||
        value > BLINKA_NOA_STABILIZE_MAX_S_PURE) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"noaStabilizationSeconds must be 1..20\"}");
      return;
    }
    nextNoa = (uint8_t)value;
  }
  if (hasPause) {
    const int value = server.arg("cancelPauseSeconds").toInt();
    if (value < BLINKA_CANCEL_PAUSE_MIN_S_PURE ||
        value > BLINKA_CANCEL_PAUSE_MAX_S_PURE) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"cancelPauseSeconds must be 10..100\"}");
      return;
    }
    nextPause = (uint8_t)value;
  }

  SummonCfgSnapshot next = summonCfgRuntimeSnapshot();
  next.stabilize = nextNoa; next.pause = nextPause;
  if (!summonCfgPersistCandidate(next)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"Settings could not be saved\"}"); return;
  }
  const uint32_t now = (uint32_t)millis();
  portENTER_CRITICAL(&blinkAMux);
  if (hasNoa && nextNoa != previousNoa)
    autoBlinkerNoaReconfigurePure(autoBlinkerNoaSessionState, now, nextNoa);
  blinkANoaStabilizationSeconds = nextNoa;
  blinkACancelPauseSeconds = nextPause;
  portEXIT_CRITICAL(&blinkAMux);
  server.send(200, "application/json", blinkAStatsToJson());
}

static void httpBlinkATxMode() {
  if (!server.hasArg("mode")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"missing mode\"}");
    return;
  }
  const String modeArg = server.arg("mode");
  if (modeArg != "0" && modeArg != "1") {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid mode\"}");
    return;
  }
  const uint8_t requested = (uint8_t)modeArg.toInt();
  if (!blinkerTxModePersist(requested)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"NVS write failed\"}");
    return;
  }
  if (!blinkerTxSetMode(requested)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"runtime mode update failed\"}");
    return;
  }
  server.send(200, "application/json", blinkAStatsToJson());
}


// Adaptive dashboard snapshots. These serializers are display-only consumers:
// they never change CAN state, injection decisions, BLE behavior, or recovery state.
// HOME uses one request at the selected 250/500/1000 ms rate and conditionally
// includes slow/on-demand groups so HTTP requests never overlap just to refresh UI.
static String homeFastSnapshotToJson() {
  const uint32_t now = (uint32_t)millis();

  bool apActive, noaRaw, dasValid;
  uint8_t dasState4;
  ApDisplayHoldPure apDisplayHoldLocal;
  portENTER_CRITICAL(&stateMux);
  apActive = gateAPActive;
  noaRaw = gateNOAActive;
  dasValid = dasAutopilotStateValid;
  dasState4 = dasAutopilotState4;
  apDisplayHoldLocal = apDisplayHold;
  portEXIT_CRITICAL(&stateMux);
  const bool canReinitializing = canSubsystemBusy;
  const ApDisplayValuePure apDisplay = apDisplayResolvePure(
      apDisplayHoldLocal, dasValid, dasState4, canReinitializing, now);

  NagContext nagHomeCtx;
  portENTER_CRITICAL(&nagCtxMux); nagHomeCtx = nagCtx; portEXIT_CRITICAL(&nagCtxMux);
  bool nagPauseZero;
  uint8_t nagModeHome;
  uint8_t nagStopBehaviorHome;
  portENTER_CRITICAL(&nagCfgMux);
  nagPauseZero = nagCfg.pauseAtZeroSpeed;
  nagModeHome = nagCfg.mode;
  nagStopBehaviorHome = nagModeHStopBehaviorValidPure(nagCfg.modeHStopBehavior)
      ? nagCfg.modeHStopBehavior : nagModeHDefaultStopBehaviorPure();
  portEXIT_CRITICAL(&nagCfgMux);
  const uint32_t nagSpeedAge = nagHomeCtx.lastVehicleSpeedMs ? (uint32_t)(now - nagHomeCtx.lastVehicleSpeedMs) : 999999UL;
  const bool nagSpeedFresh = nagHomeCtx.vehicleSpeedValid && nagHomeCtx.lastVehicleSpeedMs != 0 && nagSpeedAge <= NAG_SPEED_FRESH_MS;
  bool nagHumanPaused = false;
  if (nagModeHome == MODE_H) {
    nagHumanPaused = modeHRuntimeSnapshot().base.phase == MH_PAUSED_STOPPED;
  }
  const bool nagStoppedGate = nagPauseAtZeroBlocksPure(nagPauseZero, nagHomeCtx.vehicleSpeedValid, nagSpeedFresh, nagHomeCtx.vehicleSpeedRaw) || nagHumanPaused;
  const bool nagStopCarrierActive = nagModeHome == MODE_H && nagHumanPaused && nagStopBehaviorHome == H_STOP_STOCK_CARRIER;

  bool blinkEnabled, blinkCancelPaused;
  AutoBlinkerNoaPhasePure blinkNoaPhase;
  uint32_t blinkNoaRemainingMs, blinkNoaExitRemainingMs;
  portENTER_CRITICAL(&blinkAMux);
  blinkEnabled = blinkAEnabled;
  blinkNoaPhase = autoBlinkerNoaPhasePure(autoBlinkerNoaSessionState, now);
  blinkNoaRemainingMs = autoBlinkerNoaRemainingMsPure(
      autoBlinkerNoaSessionState, now);
  blinkNoaExitRemainingMs = autoBlinkerNoaExitRemainingMsPure(
      autoBlinkerNoaSessionState, now);
  blinkCancelPaused = autoBlinkerPauseActivePure(
      autoBlinkerCancelPauseState, now);
  portEXIT_CRITICAL(&blinkAMux);
  const bool noaActive = dasValid && noaRaw;

  bool r79LastTxValidLocal;
  uint32_t r79TxOkLocal, r79TxFailLocal, r79LastTxMsLocal;
  portENTER_CRITICAL(&r79LabMux);
  r79LastTxValidLocal = r79LabLastTxValid;
  r79TxOkLocal = r79LabTxOk;
  r79TxFailLocal = r79LabTxFail;
  r79LastTxMsLocal = r79LabLastTxMs;
  portEXIT_CRITICAL(&r79LabMux);
  const R79RuntimeStatus r79RuntimeLocal = r79RuntimeStatusSnapshot(now);
  const char *r79TxReasonLocal = r79RuntimeReasonNameForUi(r79RuntimeLocal);

  const CanTrafficUiSnapshot traffic = canTrafficUiSnapshot();
  twai_status_info_t twaiHome = {};
  const bool twaiHomeOk = p4CanReadBStatusForWeb(&twaiHome) == ESP_OK;

  String j; j.reserve(820);
  JsonWriterArduino jw(j);
  jw.beginObject("nag");
  jw.fixed("torque", (int32_t)nagRealTorqueCenti, 2u);
  jw.u32("handsOnState", nagHomeCtx.handsOnState);
  jw.boolean("stoppedGate", nagStoppedGate);
  jw.boolean("stopCarrierActive", nagStopCarrierActive);
  jw.boolean("apActive", dasValid && apActive);
  jw.i32("canAState", (int32_t)nativeAState);
  jw.endObject();
  jw.beginObject("blink");
  jw.boolean("enabled", blinkEnabled);
  jw.boolean("noaActive", noaActive);
  jw.u32("noaSessionState", (uint32_t)blinkNoaPhase);
  jw.string("noaSessionStateName",
            autoBlinkerNoaSessionStateName(blinkNoaPhase));
  jw.u32("noaStabilizationRemainingMs", blinkNoaRemainingMs);
  jw.u32("noaExitRemainingMs", blinkNoaExitRemainingMs);
  jw.boolean("cancelPaused", blinkCancelPaused);
  jw.boolean("dasStateValid", dasValid);
  jw.u32("dasState", dasState4);
  jw.boolean("displayStateValid", apDisplay.valid);
  jw.u32("displayState", apDisplay.state);
  jw.boolean("canReinitializing", canReinitializing);
  jw.endObject();
  jw.beginObject("summon");
  jw.i32("canState", twaiHomeOk ? (int32_t)twaiHome.state : -1);
  jw.string("canStateName", twaiHomeOk ? twaiStateName(twaiHome.state) : "UNAVAILABLE");
  jw.endObject();
  jw.beginObject("cantraffic");
  p4CanWriteStatus(jw);
  jw.boolean("nativeATrafficSeen", traffic.nativeASeen);
  jw.boolean("nativeATrafficOnline", traffic.nativeAOnline);
  jw.u32("nativeATrafficAgeMs", traffic.nativeAAgeMs);
  jw.boolean("twaiTrafficSeen", traffic.twaiSeen);
  jw.boolean("twaiTrafficOnline", traffic.twaiOnline);
  jw.u32("twaiTrafficAgeMs", traffic.twaiAgeMs);
  jw.endObject();
  jw.beginObject("r79");
  jw.string("txState", r79RuntimeStateName(r79RuntimeLocal.state));
  jw.u32("apWaitRemainingMs", r79RuntimeLocal.apGate.remainingMs);
  jw.string("apGateReason", r79ApGateReasonName(r79RuntimeLocal.apGate.reason));
  jw.string("txReason", r79TxReasonLocal);
  jw.string("gearName", r79RuntimeLocal.gearValid ? r79GearName(r79RuntimeLocal.gearRaw) : "UNKNOWN");
  jw.u32("dasState", r79RuntimeLocal.dasState4);
  jw.boolean("dasStateValid", r79RuntimeLocal.dasValid);
  jw.u32("txOk", r79TxOkLocal);
  jw.u32("txFail", r79TxFailLocal);
  jw.boolean("lastTxValid", r79LastTxValidLocal);
  jw.u32("lastTxAgeMs", r79LastTxMsLocal ? now - r79LastTxMsLocal : 999999UL);
  jw.endObject();
  jw.beginObject("sys");
  jw.u32("uptimeS", (uint32_t)((now - bootTime) / 1000u));
  const int32_t tempDeciC = p4ChipTempDeciC(now);
  jw.boolean("chipTempValid", tempDeciC > -30000);
  if (tempDeciC > -30000) jw.fixed("chipTempC", tempDeciC, 1u);
  jw.endObject();
  jw.finish();
  return j;
}

static String homeSlowSnapshotToJson() {
  bool blinkEnabled, tlssc;
  uint32_t blinkDelayMsLocal;
  portENTER_CRITICAL(&blinkAMux);
  blinkEnabled = blinkAEnabled;
  blinkDelayMsLocal = blinkADelayMs;
  portEXIT_CRITICAL(&blinkAMux);
  portENTER_CRITICAL(&stateMux); tlssc = tlsscEnabled; portEXIT_CRITICAL(&stateMux);

  bool btEnabled = false;
  uint8_t s3Paired = 0, s3Connected = 0;

  uint8_t r79Smart, alcModeLocal;
  portENTER_CRITICAL(&r79LabMux); r79Smart = r79Bit18Policy; portEXIT_CRITICAL(&r79LabMux);
  portENTER_CRITICAL(&lab3f8Mux); alcModeLocal = lab3f8AlcMode; portEXIT_CRITICAL(&lab3f8Mux);

  String j; j.reserve(360);
  JsonWriterArduino jw(j);
  jw.beginObject("blink");
  jw.boolean("enabled", blinkEnabled);
  jw.u32("delayMs", blinkDelayMsLocal);
  jw.endObject();
  jw.beginObject("summon");
  jw.boolean("tlssc", tlssc);
  jw.endObject();
  jw.beginObject("s3xy");
  jw.boolean("bluetoothEnabled", btEnabled);
  jw.u32("pairedCount", s3Paired);
  jw.u32("connectedCount", s3Connected);
  jw.endObject();
  jw.beginObject("r79");
  jw.u32("smartMode", r79Smart);
  jw.endObject();
  jw.beginObject("lab3f8");
  jw.u32("alcMode", alcModeLocal);
  jw.endObject();
  jw.beginObject("sys");
  const uint32_t now = (uint32_t)millis();
  jw.u32("uptimeS", (uint32_t)((now - bootTime) / 1000u));
  const int32_t tempDeciC = p4ChipTempDeciC(now);
  jw.boolean("chipTempValid", tempDeciC > -30000);
  if (tempDeciC > -30000) jw.fixed("chipTempC", tempDeciC, 1u);
  jw.endObject();
  jw.finish();
  return j;
}

static String settingsLiteSnapshotToJson() {
  bool blinkEnabled, tlssc, summonSession;
  uint32_t blinkDelayMsLocal;
  portENTER_CRITICAL(&blinkAMux);
  blinkEnabled = blinkAEnabled;
  blinkDelayMsLocal = blinkADelayMs;
  portEXIT_CRITICAL(&blinkAMux);
  portENTER_CRITICAL(&stateMux);
  tlssc = tlsscEnabled;
  summonSession = gateSummoning;
  portEXIT_CRITICAL(&stateMux);

  bool btEnabled = false, autoEnabled = false;
  uint8_t paired = 0, connected = 0;

  uint8_t alcModeLocal;
  portENTER_CRITICAL(&lab3f8Mux); alcModeLocal = lab3f8AlcMode; portEXIT_CRITICAL(&lab3f8Mux);

  String j; j.reserve(500);
  JsonWriterArduino jw(j);
  jw.beginObject("system");
  jw.string("fwVersion", FW_VERSION);
  jw.endObject();
  jw.beginObject("blink");
  jw.boolean("enabled", blinkEnabled);
  jw.u32("delayMs", blinkDelayMsLocal);
  jw.endObject();
  jw.beginObject("summon");
  jw.boolean("tlssc", tlssc);
  jw.boolean("sessionActive", summonSession);
  jw.endObject();
  jw.beginObject("s3xy");
  jw.boolean("bluetoothEnabled", btEnabled);
  jw.boolean("autoEnabled", autoEnabled);
  jw.u32("pairedCount", paired);
  jw.u32("connectedCount", connected);
  jw.endObject();
  jw.beginObject("lab3f8");
  jw.u32("alcMode", alcModeLocal);
  jw.endObject();
  jw.beginObject("sys");
  const uint32_t now = (uint32_t)millis();
  jw.u32("uptimeS", (uint32_t)((now - bootTime) / 1000u));
  const int32_t tempDeciC = p4ChipTempDeciC(now);
  jw.boolean("chipTempValid", tempDeciC > -30000);
  if (tempDeciC > -30000) jw.fixed("chipTempC", tempDeciC, 1u);
  jw.endObject();
  jw.finish();
  return j;
}

static String labLiteSnapshotToJson() {
  const uint32_t now = (uint32_t)millis();
  uint8_t dasState4;
  bool dasStateValid;
  uint32_t dasLast;
  portENTER_CRITICAL(&stateMux);
  dasState4 = dasAutopilotState4;
  dasStateValid = dasAutopilotStateValid;
  dasLast = lastDASStatusMillis;
  portEXIT_CRITICAL(&stateMux);
  const R79RuntimeStatus r79Runtime = r79RuntimeStatusSnapshot(now);
  const char *r79TxReason = r79RuntimeReasonNameForUi(r79Runtime);
  bool dmsNagEnabled, dmsStockValid, dmsTxValid;
  uint8_t dmsStockBit43, dmsTxBit43;
  dmsNagEnabled = driverMonitoringControlSnapshot();
  portENTER_CRITICAL(&r79LabMux);
  dmsStockValid = r79LabStockValid;
  dmsTxValid = r79LabLastTxValid;
  dmsStockBit43 = r79LabStockCabinCamera;
  dmsTxBit43 = r79LabEffectiveCabinCamera;
  portEXIT_CRITICAL(&r79LabMux);

  ResearchCaptureLatest lane239 = {};
  ResearchCaptureLatest alc399 = {};
  portENTER_CRITICAL(&researchCaptureMux);
  if (researchCaptureLatest) {
    lane239 = researchCaptureLatest[researchCaptureStateIndex(RESEARCH_CAPTURE_BUS_PARTY, 0x239)];
    alc399 = researchCaptureLatest[researchCaptureStateIndex(RESEARCH_CAPTURE_BUS_PARTY, 0x399)];
  }
  portEXIT_CRITICAL(&researchCaptureMux);

  const bool alcValid = alc399.valid && alc399.dlc >= 7;
  const DasLane239Decoded laneDecoded = dasLane239DecodePure(lane239.data, lane239.dlc);
  const uint8_t alcRaw = alcValid ? das399ReadAlcPure(alc399.data, alc399.dlc) : 0xFF;
  const uint32_t laneAge = lane239.valid ? (uint32_t)(now - lane239.lastSeenMs) : 999999UL;
  const uint32_t alcAge = alc399.valid ? (uint32_t)(now - alc399.lastSeenMs) : 999999UL;

  String j; j.reserve(680);
  JsonWriterArduino jw(j);
  jw.beginObject("r79");
  jw.string("txState", r79RuntimeStateName(r79Runtime.state));
  jw.u32("apWaitRemainingMs", r79Runtime.apGate.remainingMs);
  jw.string("apGateReason", r79ApGateReasonName(r79Runtime.apGate.reason));
  jw.string("txReason", r79TxReason);
  jw.boolean("txEnabled", r79Runtime.state == R79_TX_STATE_ACTIVE);
  jw.boolean("manualSuppressed", r79Runtime.decision.manualSuppressed);
  jw.u32("gearRaw", r79Runtime.gearRaw);
  jw.string("gearName", r79Runtime.gearValid ? r79GearName(r79Runtime.gearRaw) : "UNKNOWN");
  jw.u32("dasState", dasState4);
  jw.boolean("dasStateValid", dasStateValid);
  jw.u32("dasAgeMs", dasLast ? now - dasLast : 999999UL);
  jw.endObject();
  jw.beginObject("dmsNag");
  jw.boolean("supported", activeProfileDmsNagSupported());
  jw.boolean("enabled", dmsNagEnabled);
  jw.boolean("active", r79DmsControlActive());
  jw.boolean("stockValid", dmsStockValid);
  jw.u32("stockBit43", dmsStockBit43);
  jw.boolean("txValid", dmsTxValid);
  jw.u32("txBit43", dmsTxBit43);
  jw.endObject();
  jw.beginObject("alc");
  jw.boolean("alcValid", alcValid);
  jw.u32("alcRaw", alcRaw);
  jw.u32("alcAgeMs", alcAge);
  jw.boolean("lane239Valid", laneDecoded.valid);
  jw.u32("lane239AgeMs", laneAge);
  jw.u32("leftLaneExists", laneDecoded.valid ? (laneDecoded.leftLaneExists ? 1u : 0u) : 255u);
  jw.u32("rightLaneExists", laneDecoded.valid ? (laneDecoded.rightLaneExists ? 1u : 0u) : 255u);
  jw.u32("leftLineUsageRaw", laneDecoded.valid ? laneDecoded.leftLineUsage : 255u);
  jw.u32("rightLineUsageRaw", laneDecoded.valid ? laneDecoded.rightLineUsage : 255u);
  jw.u32("leftForkRaw", laneDecoded.valid ? laneDecoded.leftFork : 255u);
  jw.u32("rightForkRaw", laneDecoded.valid ? laneDecoded.rightFork : 255u);
  jw.endObject();
  jw.finish();
  return j;
}

// Lightweight HOME snapshot. The HOME page is polled at 250/500/1000 ms,
// so avoid building the full diagnostics payloads that are only needed inside
// feature/detail panels. This keeps visible HOME behavior unchanged while
// reducing transient String allocation, JSON serialization and Wi-Fi payload.
static String homeSnapshotToJson() {
  const uint32_t now = (uint32_t)millis();

  // Shared vehicle/AP/Summon state in one short stateMux snapshot.
  bool apActive, noaRaw, dasValid, parked, summon, aca, spr, tlssc;
  uint8_t dasState4;
  uint32_t sumTxOkLocal, sumTxFailLocal;
  portENTER_CRITICAL(&stateMux);
  apActive = gateAPActive;
  noaRaw = gateNOAActive;
  dasValid = dasAutopilotStateValid;
  dasState4 = dasAutopilotState4;
  parked = gateParked;
  summon = gateSummoning;
  aca = lastAca;
  spr = sprSeen;
  tlssc = tlsscEnabled;
  sumTxOkLocal = sumTxOk;
  sumTxFailLocal = sumTxFail;
  portEXIT_CRITICAL(&stateMux);

  // NAG HOME telemetry only.
  NagContext nagHomeCtx;
  portENTER_CRITICAL(&nagCtxMux); nagHomeCtx = nagCtx; portEXIT_CRITICAL(&nagCtxMux);
  uint32_t nagTxOkLocal, nagTxFailLocal, nagLastTxLocal, nagMaxGapLocal;
  portENTER_CRITICAL(&nagDiagMux);
  nagTxOkLocal = nagTxOk; nagTxFailLocal = nagTxFail;
  nagLastTxLocal = nagLastTxOkMs; nagMaxGapLocal = nagMaxTxGapMs;
  portEXIT_CRITICAL(&nagDiagMux);
  bool nagPauseZero;
  uint8_t nagModeHome;
  uint8_t nagStopBehaviorHome;
  portENTER_CRITICAL(&nagCfgMux);
  nagPauseZero = nagCfg.pauseAtZeroSpeed;
  nagModeHome = nagCfg.mode;
  nagStopBehaviorHome = nagModeHStopBehaviorValidPure(nagCfg.modeHStopBehavior)
      ? nagCfg.modeHStopBehavior : nagModeHDefaultStopBehaviorPure();
  portEXIT_CRITICAL(&nagCfgMux);
  const uint32_t nagSpeedAge = nagHomeCtx.lastVehicleSpeedMs ? (uint32_t)(now - nagHomeCtx.lastVehicleSpeedMs) : 999999UL;
  const bool nagSpeedFresh = nagHomeCtx.vehicleSpeedValid && nagHomeCtx.lastVehicleSpeedMs != 0 && nagSpeedAge <= NAG_SPEED_FRESH_MS;
  bool nagHumanPaused = false;
  if (nagModeHome == MODE_H) {
    nagHumanPaused = modeHRuntimeSnapshot().base.phase == MH_PAUSED_STOPPED;
  }
  const bool nagStoppedGate = nagPauseAtZeroBlocksPure(nagPauseZero, nagHomeCtx.vehicleSpeedValid, nagSpeedFresh, nagHomeCtx.vehicleSpeedRaw) || nagHumanPaused;
  const bool nagStopCarrierActive = nagModeHome == MODE_H && nagHumanPaused && nagStopBehaviorHome == H_STOP_STOCK_CARRIER;

  // Auto Blinker HOME telemetry only.
  bool blinkEnabled, blinkCancelPaused;
  AutoBlinkerNoaPhasePure blinkNoaPhase;
  uint32_t blinkDelayMsLocal, blinkRx249Local;
  uint32_t blinkNoaRemainingMs, blinkNoaExitRemainingMs;
  portENTER_CRITICAL(&blinkAMux);
  blinkEnabled = blinkAEnabled;
  blinkDelayMsLocal = blinkADelayMs;
  blinkRx249Local = rx249;
  blinkNoaPhase = autoBlinkerNoaPhasePure(autoBlinkerNoaSessionState, now);
  blinkNoaRemainingMs = autoBlinkerNoaRemainingMsPure(
      autoBlinkerNoaSessionState, now);
  blinkNoaExitRemainingMs = autoBlinkerNoaExitRemainingMsPure(
      autoBlinkerNoaSessionState, now);
  blinkCancelPaused = autoBlinkerPauseActivePure(
      autoBlinkerCancelPauseState, now);
  portEXIT_CRITICAL(&blinkAMux);
  const bool noaActive = dasValid && noaRaw;

  // S3XY HOME telemetry only; no device registry JSON or diagnostics. Snapshot
  // the three-device registry in one short lock instead of taking separate
  // locks for master/registered/connected counts every HOME poll.
  bool btEnabled = false;
  uint8_t s3Paired = 0, s3Connected = 0;
  uint32_t ulcTxOkLocal, ulcTxFailLocal;
  portENTER_CRITICAL(&ulcSnoozeMux);
  ulcTxOkLocal = ulcSnoozeTxOk;
  ulcTxFailLocal = ulcSnoozeTxFail;
  portEXIT_CRITICAL(&ulcSnoozeMux);

  // R79 HOME telemetry only.
  uint8_t r79Smart;
  bool r79LastTxValidLocal;
  uint32_t r79TxOkLocal, r79TxFailLocal, r79LastTxMsLocal;
  portENTER_CRITICAL(&r79LabMux);
  r79Smart = r79Bit18Policy;
  r79LastTxValidLocal = r79LabLastTxValid;
  r79TxOkLocal = r79LabTxOk;
  r79TxFailLocal = r79LabTxFail;
  r79LastTxMsLocal = r79LabLastTxMs;
  portEXIT_CRITICAL(&r79LabMux);
  const R79RuntimeStatus r79RuntimeLocal = r79RuntimeStatusSnapshot(now);
  const char *r79TxReasonLocal = r79RuntimeReasonNameForUi(r79RuntimeLocal);

  uint8_t alcModeLocal;
  portENTER_CRITICAL(&lab3f8Mux); alcModeLocal = lab3f8AlcMode; portEXIT_CRITICAL(&lab3f8Mux);

  const CanTrafficUiSnapshot traffic = canTrafficUiSnapshot();
  twai_status_info_t twaiHome = {};
  const bool twaiHomeOk = p4CanReadBStatusForWeb(&twaiHome) == ESP_OK;

  String j;
  j.reserve(1550);
  JsonWriterArduino jw(j);
  jw.beginObject("nag");
  jw.fixed("torque", (int32_t)nagRealTorqueCenti, 2u);
  jw.u32("ho", nagRealHo);
  jw.fixed("injNm", (int32_t)nagLastInjectedCenti, 2u);
  jw.u32("injHo", nagLastInjectedHo);
  jw.u32("rx", nagRxFrames);
  jw.u32("txOk", nagTxOkLocal);
  jw.u32("txFail", nagTxFailLocal);
  jw.u32("lastTxAgeMs", nagLastTxLocal ? now - nagLastTxLocal : 999999UL);
  jw.u32("maxTxGapMs", nagMaxGapLocal);
  jw.boolean("stoppedGate", nagStoppedGate);
  jw.boolean("stopCarrierActive", nagStopCarrierActive);
  jw.boolean("apActive", dasValid && apActive);
  jw.i32("canAState", (int32_t)nativeAState);
  jw.endObject();

  jw.beginObject("blink");
  jw.boolean("enabled", blinkEnabled);
  jw.u32("delayMs", blinkDelayMsLocal);
  jw.boolean("noaActive", noaActive);
  jw.u32("noaSessionState", (uint32_t)blinkNoaPhase);
  jw.string("noaSessionStateName",
            autoBlinkerNoaSessionStateName(blinkNoaPhase));
  jw.u32("noaStabilizationRemainingMs", blinkNoaRemainingMs);
  jw.u32("noaExitRemainingMs", blinkNoaExitRemainingMs);
  jw.boolean("cancelPaused", blinkCancelPaused);
  jw.boolean("dasStateValid", dasValid);
  jw.u32("dasState", dasState4);
  jw.u32("rx249", blinkRx249Local);
  jw.endObject();

  jw.beginObject("summon");
  jw.boolean("tlssc", tlssc);
  jw.boolean("sessionActive", summon);
  jw.boolean("loadSheddingActive", summon);
  jw.boolean("parked", parked);
  jw.boolean("aca", aca);
  jw.boolean("spr", spr);
  jw.u32("txQueueNow", twaiTxQueueNow);
  jw.u32("txQueueMax", twaiTxQueueMax);
  jw.u32("txOk", sumTxOkLocal);
  jw.u32("txFail", sumTxFailLocal);
  jw.i32("canState", twaiHomeOk ? (int32_t)twaiHome.state : -1);
  jw.string("canStateName", twaiHomeOk ? twaiStateName(twaiHome.state) : "UNAVAILABLE");
  jw.endObject();

  jw.beginObject("s3xy");
  jw.boolean("bluetoothEnabled", btEnabled);
  jw.u32("pairedCount", s3Paired);
  jw.u32("connectedCount", s3Connected);
  jw.u32("ulcTxOk", ulcTxOkLocal);
  jw.u32("ulcTxFail", ulcTxFailLocal);
  jw.endObject();

  jw.beginObject("cantraffic");
  p4CanWriteStatus(jw);
  jw.boolean("nativeATrafficSeen", traffic.nativeASeen);
  jw.boolean("nativeATrafficOnline", traffic.nativeAOnline);
  jw.u32("nativeATrafficAgeMs", traffic.nativeAAgeMs);
  jw.boolean("twaiTrafficSeen", traffic.twaiSeen);
  jw.boolean("twaiTrafficOnline", traffic.twaiOnline);
  jw.u32("twaiTrafficAgeMs", traffic.twaiAgeMs);
  jw.endObject();

  jw.beginObject("r79");
  jw.u32("smartMode", r79Smart);
  jw.string("txState", r79RuntimeStateName(r79RuntimeLocal.state));
  jw.u32("apWaitRemainingMs", r79RuntimeLocal.apGate.remainingMs);
  jw.string("apGateReason", r79ApGateReasonName(r79RuntimeLocal.apGate.reason));
  jw.string("txReason", r79TxReasonLocal);
  jw.boolean("txEnabled", r79RuntimeLocal.state == R79_TX_STATE_ACTIVE);
  jw.boolean("manualSuppressed", r79RuntimeLocal.decision.manualSuppressed);
  jw.u32("gearRaw", r79RuntimeLocal.gearRaw);
  jw.string("gearName", r79RuntimeLocal.gearValid ? r79GearName(r79RuntimeLocal.gearRaw) : "UNKNOWN");
  jw.u32("dasState", r79RuntimeLocal.dasState4);
  jw.boolean("dasStateValid", r79RuntimeLocal.dasValid);
  jw.boolean("summonSessionActive", r79RuntimeLocal.summonSessionActive);
  jw.boolean("remoteStartupEvidence", r79RuntimeLocal.remoteStartupEvidence);
  jw.boolean("manualLatchActive", r79RuntimeLocal.manualLatchActive);
  jw.boolean("postApOffHold", r79RuntimeLocal.postApOffHold);
  jw.u32("txOk", r79TxOkLocal);
  jw.u32("txFail", r79TxFailLocal);
  jw.boolean("lastTxValid", r79LastTxValidLocal);
  jw.u32("lastTxAgeMs", r79LastTxMsLocal ? now - r79LastTxMsLocal : 999999UL);
  jw.endObject();

  jw.beginObject("lab3f8");
  jw.u32("alcMode", alcModeLocal);
  jw.endObject();
  jw.beginObject("sys");
  jw.u32("uptimeS", (uint32_t)((now - bootTime) / 1000u));
  const int32_t tempDeciC = p4ChipTempDeciC(now);
  jw.boolean("chipTempValid", tempDeciC > -30000);
  if (tempDeciC > -30000) jw.fixed("chipTempC", tempDeciC, 1u);
  jw.endObject();
  jw.finish();
  return j;
}

static bool snapshotGroupRequested(const String &groups, const char *name) {
  if (!name || !name[0]) return false;
  if (groups == "all") return true;
  const int len = (int)groups.length();
  const int nameLen = (int)strlen(name);
  int pos = 0;
  while ((pos = groups.indexOf(name, pos)) >= 0) {
    const int end = pos + nameLen;
    const bool leftOk = (pos == 0) || groups.charAt(pos - 1) == ',';
    const bool rightOk = (end == len) || groups.charAt(end) == ',';
    if (leftOk && rightOk) return true;
    pos = end;
  }
  return false;
}

static void snapshotSendGroup(bool &first, const char *name, const String &payload) {
  if (!first) server.sendContent(",");
  server.sendContent("\"");
  server.sendContent(name);
  server.sendContent("\":");
  server.sendContent(payload);
  first = false;
}

using SnapshotJsonBuilder = String (*)();
struct SnapshotGroupSpec {
  const char *name;
  SnapshotJsonBuilder build;
};

static const SnapshotGroupSpec SNAPSHOT_GROUP_SPECS[] = {
  {"nag", nagStatsToJson},
  {"blink", blinkAStatsToJson},
  {"das", dasTelemetryStatsToJson},
  {"summon", summonStatsToJson},
  {"system", systemStatsToJson},
  {"cantraffic", canTrafficStatsToJson},
  {"ulc", ulcStatsToJson},
  {"r79", r79StatsToJson},
  {"researchcapture", researchCaptureStatsToJson},
};
static constexpr size_t SNAPSHOT_GROUP_SPEC_COUNT = sizeof(SNAPSHOT_GROUP_SPECS) / sizeof(SNAPSHOT_GROUP_SPECS[0]);

static void httpSnapshot() {
  String groups;
  groups.reserve(80);
  groups = server.hasArg("groups") ? server.arg("groups") : "home";
  if (groups == "home-fast") {
    const bool includeSlow = server.hasArg("slow") && server.arg("slow") == "1";
    server.sendHeader("Cache-Control", "no-store");
    server.setContentLength(CONTENT_LENGTH_UNKNOWN);
    server.send(200, "application/json", "");
    server.sendContent("{\"fast\":");
    server.sendContent(homeFastSnapshotToJson());
    if (includeSlow) { server.sendContent(",\"slow\":"); server.sendContent(homeSlowSnapshotToJson()); }
    server.sendContent("}");
    server.sendContent("");
    return;
  }
  if (groups == "lab-lite") {
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json", labLiteSnapshotToJson());
    return;
  }
  if (groups == "settings-lite") {
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json", settingsLiteSnapshotToJson());
    return;
  }
  if (groups == "heartbeat") {
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json", "{\"ok\":true}");
    return;
  }
  if (groups == "home-lite") {
    // Backward compatibility for cached v3.3b4 dashboards.
    server.sendHeader("Cache-Control", "no-store");
    server.send(200, "application/json", homeSnapshotToJson());
    return;
  }
  if (groups == "home") groups = "nag,blink,summon,cantraffic,r79,lab3f8";
  else if (groups == "lab") groups = "lab3f8,r79,researchcapture";
  else if (groups == "settings") groups = "system,lab3f8";

  server.sendHeader("Cache-Control", "no-store");
  server.setContentLength(CONTENT_LENGTH_UNKNOWN);
  server.send(200, "application/json", "");
  server.sendContent("{");
  bool first = true;
  for (size_t i = 0; i < SNAPSHOT_GROUP_SPEC_COUNT; ++i) {
    const SnapshotGroupSpec &spec = SNAPSHOT_GROUP_SPECS[i];
    if (snapshotGroupRequested(groups, spec.name)) snapshotSendGroup(first, spec.name, spec.build());
  }
  server.sendContent("}");
  server.sendContent("");
}

// Reset only diagnostic/session counters. No NVS/configuration, live feature state,
// CAN liveness timestamps, or nativeARxCount warmup state is modified.
static bool resetRuntimeStats() {
  const bool durableCleared = canBusOffPersistenceClear();
  if (!durableCleared) return false;
  nagRxFrames = 0;
  nagEchoCount = 0;
  nativeATxOk = 0;
  nativeATxFail = 0;
  nativeARxOverflowReset();
  nagEchoLatUs = 0;
  portENTER_CRITICAL(&nagDiagMux);
  nagTxOk=nagTxFail=0; nagSkipDisabled=nagSkipBootDelay=nagSkipWarmup=nagSkipSelfFrame=0;
  nagSkipHandsOn=nagSkipApInvalid=nagSkipApInactive=nagSkipDecision=nagSkipStopped=nagSkipSpeedStale=nagSkipLaneChange=nagSkipTurnSignal=nagSkipApSettle=nagStopCarrierTxOk=0;
  nagBlockMutex=nagBlockNativeANotReady=nagBlockEpoch=nagBlockFreshMask=nagBlockInvalidMsg=nagSendError=0;
  nagLastTxOkMs=nagMaxTxGapMs=nagSessionTxOk=0; nagSessionStartMs=0;
  nagLastSkipReason=NAG_SKIP_NONE; nagLastSkipMs=0; nagLastTxBlockReason=NATIVE_A_TX_OK; nagLastTxBlockMs=0;
  portEXIT_CRITICAL(&nagDiagMux);

  portENTER_CRITICAL(&stateMux);
  sumTxOk = 0;
  sumTxFail = 0;
  sumRx280 = 0;
  sumRx390 = 0;
  sumRx921 = 0;
  sumRx1016 = 0;
  summonConfirmedGearTransitions = 0;
  portEXIT_CRITICAL(&stateMux);

  portENTER_CRITICAL(&r79LabMux);
  r79LabTxOk = 0;
  r79LabTxFail = 0;
  r79LabPeriodicTxOk = 0;
  r79LabPeriodicTxFail = 0;
  r79RetryScheduled = 0;
  r79RetryTxOk = 0;
  r79RetryTxFail = 0;
  r79RetryExhausted = 0;
  r79LastRetryMs = 0;
  r79EmergencyQueueFlushCount = 0;
  r79FlushTriggeredRetryOk = 0;
  r79FlushTriggeredRetryFail = 0;
  r79LabBit43Rx0 = 0;
  r79LabBit43Rx1 = 0;
  r79LabBit43Changes = 0;
  r79DmsOnlyTxOk = 0;
  r79DmsOnlyTxFail = 0;
  r79DmsOnlyBlockedByR79 = 0;
  r79QuietArmCount = 0;
  r79QuietFireCount = 0;
  r79QuietGuardSkip = 0;
  r79FixedQuietState = {};
  r79FastEchoAttempts = 0;
  r79FastEchoTxOk = 0;
  r79FastEchoTxFail = 0;
  portEXIT_CRITICAL(&r79LabMux);

  portENTER_CRITICAL(&blinkAMux);
  rx249 = 0;
  blkATxOk = 0;
  blkATxFail = 0;
  blinkerTxRequestCount = 0;
  blinkerTxBlockedCount = 0;
  blinkerTxLastDir = 0;
  blinkerTxLastSource = BLINKER_TX_SOURCE_NONE_PURE;
  blinkerTxLastResult = 0;
  autoRetryCount = 0;
  portEXIT_CRITICAL(&blinkAMux);
  portENTER_CRITICAL(&driverWindowLabMux);
  driverWindowLabRequests = 0;
  driverWindowLabCompleted = 0;
  driverWindowLabTxOk = 0;
  driverWindowLabTxFail = 0;
  driverWindowLabBlocked = 0;
  driverWindowLabLastTxValid = false;
  driverWindowLabLastTxMs = 0;
  driverWindowLabLastResult = DRIVER_WINDOW_RESULT_IDLE;
  memset(driverWindowLabLastTxRaw, 0, sizeof(driverWindowLabLastTxRaw));
  portEXIT_CRITICAL(&driverWindowLabMux);
  tsl9InputResetCounters();
  visualDebugRxCount = 0;

  portENTER_CRITICAL(&lab3f8Mux);
  lab3f8TxOk = 0;
  lab3f8TxFail = 0;
  lab3f8GateBlocked = 0;
  ulcOffHighwayTxOk = ulcOffHighwayTxFail = ulcOffHighwayGateBlocked = 0;
  ulcOffHighwayLastTxValid = false;
  ulcOffHighwayLastTxMs = 0;
  ulcNoConfirmTxOk = 0;
  ulcNoConfirmTxFail = 0;
  ulcNoConfirmTxBOk = ulcNoConfirmTxBFail = 0;
  ulcNoConfirmGateBlocked = 0;
  ulcNoConfirmGateBlockedB = 0;
  ulcNoConfirmLastTxValid = false;
  ulcNoConfirmLastTxMs = 0;
  lab3f8CanBRx = 0;
  lab3f8CanBValid = false;
  lab3f8CanBLastMs = 0;
  lab3f8CanBPeriodMs = 0;
  portEXIT_CRITICAL(&lab3f8Mux);
  portENTER_CRITICAL(&autoLc293Mux);
  uiAutoLaneChangeRxA = uiAutoLaneChangeRxB = 0;
  uiAutoLaneChangeTxAOk = uiAutoLaneChangeTxAFail = 0;
  uiAutoLaneChangeTxBOk = uiAutoLaneChangeTxBFail = 0;
  uiAutoLaneChangeGateBlockedA = uiAutoLaneChangeGateBlockedB = 0;
  uiAutoLaneChangeLastTxValid = false;
  uiAutoLaneChangeLastTxMs = 0;
  portEXIT_CRITICAL(&autoLc293Mux);

  portENTER_CRITICAL(&countryOverrideMux);
  countryOverrideRx238 = 0;
  countryOverrideRx7ffA = countryOverrideRx7ffB = 0;
  countryOverrideBlocked = 0;
  countryOverrideTxOk = countryOverrideTxFail = 0;
  countryOverrideLastValid = false;
  countryOverrideLastResult = 0;
  countryOverrideLastMs = 0;
  portEXIT_CRITICAL(&countryOverrideMux);


  portENTER_CRITICAL(&roadContextMux);
  tlsscHighwayGateBlockedCount = 0;
  tlsscHighwayTransitions = 0;
  portEXIT_CRITICAL(&roadContextMux);

  twai_status_info_t queueSnapshot = {};
  if (p4CanReadBStatusForWeb(&queueSnapshot) == ESP_OK) {
    twaiTxQueueNow = queueSnapshot.msgs_to_tx;
    twaiRxQueueNow = queueSnapshot.msgs_to_rx;
  }
  twaiTxQueueMax = twaiTxQueueNow;
  twaiRxQueueMax = twaiRxQueueNow;
  twaiNonSummonShed = 0;
  twaiParkSoftShed = 0;
  twaiReadyShed = 0;
  twaiActiveShed = 0;

  portENTER_CRITICAL(&canRecoveryMux);
  canHardReinitCount = 0;
  canHardReinitFailCount = 0;
  canRecoverySleepCount = 0;
  canRecoveryWakeCount = 0;
  canLastHardReinitReason = CAN_SUP_NONE;
  canPendingHardDiagReason = CAN_REC_NONE;
  canLastHardDiagReason = CAN_REC_NONE;
  canTaskHeartbeatLastCause = CAN_TASK_HEARTBEAT_NONE;
  canTaskHeartbeatLastAgeAms = 0;
  canTaskHeartbeatLastAgeBms = 0;
  canTaskHeartbeatTimeoutCountA = 0;
  canTaskHeartbeatTimeoutCountB = 0;
  canTaskHeartbeatTimeoutCountBoth = 0;
  canTaskHeartbeatLastSnapshotA = {};
  canTaskHeartbeatLastSnapshotB = {};
  canTwaiBusOffCount = 0;
  canTwaiStoppedCount = 0;
  canTwaiLocalRecoveryStartCount = 0;
  canTwaiRecoveryStartFailCount = 0;
  canTwaiRestartOkCount = 0;
  canTwaiRestartFailCount = 0;
  canTwaiLastEventReason = CAN_REC_NONE;
  canTwaiLastEventMs = 0;
  canBLastRxGapMs = 0;
  canBMaxRxGapMs = 0;
  canTwaiLastBusOffSnapshot = {};
  canTwaiErrorAlertWindow = {};
  canTwaiBusOffAlertEvidence = {};
  portEXIT_CRITICAL(&canRecoveryMux);
  canTaskDiagnosticsResetPure(canTaskNativeADiagnostics);
  canTaskDiagnosticsResetPure(canTaskTwaiDiagnostics);
  canARxDiagnosticsResetPure(canARxDiagnostics);
  canATraceReset();
  canBTraceReset();

  for (uint8_t bus = 0; bus < P4_CAN_COUNT; ++bus) {
    __atomic_store_n(&p4CanTxAccepted[bus], 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&p4CanTxRejected[bus], 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&p4CanBusOffCount[bus], 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&p4CanRecoveries[bus], 0U, __ATOMIC_RELAXED);
    __atomic_store_n(&p4CanRecoveryFailures[bus], 0U, __ATOMIC_RELAXED);
  }
  runtimeStatsResetCount++;
  runtimeStatsLastResetMs = (uint32_t)millis();
  return true;
}

static void httpResetRuntimeStats() {
  if (!resetRuntimeStats()) {
    server.send(500, "application/json",
                "{\"ok\":false,\"error\":\"bus-off-persistence-clear-failed\"}");
    return;
  }
  server.send(200, "application/json", "{\"ok\":true,\"action\":\"runtime-stats-reset\"}");
}

// ── 精简控制通道：一次请求拿全量常用状态，一条短命令完成开关 ────────────────
// 参考 baicyber/P4can-No-Reboot 的做法：避免手机端每 1~2 秒发 8~10 个独立
// HTTP 事务（Wi-Fi 单线程 WebServer 与 BLE loopback 隧道都会因此排队）。
// 蓝牙单包紧凑状态：目标 < 500 字节，MTU 517 时一个通知包发完。
// 高频轮询与快捷开关完全不经过 HTTP/WebServer，和 baicyber 的网关做法一致。
static String p4BleUiJson() {
  const uint32_t now = (uint32_t)millis();
  auto fresh = [now](uint32_t ms, uint32_t win) -> bool {
    return ms != 0u && (uint32_t)(now - ms) <= win;
  };
  portENTER_CRITICAL(&vtMux);
  const uint8_t gear = vt.gearCode;
  const uint32_t gearMs = vt.gearMs;
  const bool socOk = fresh(vt.socMs, 15000UL);
  const uint16_t socX10 = vt.socX10;
  const bool rngOk = fresh(vt.rangeMs, 15000UL);
  const uint16_t rngX10 = vt.rangeKmX10;
  const bool ambOk = fresh(vt.ambMs, 30000UL);
  const int16_t amb = vt.ambCx10;
  const bool tpOk = fresh(vt.packTempMs, VT_TEMP_FRESH_MS);
  const int16_t tAvg = vt.packAvgSeen ? vt.packAvgCx10 : (int16_t)(((int32_t)vt.packMaxCx10 + vt.packMinCx10) / 2);
  portEXIT_CRITICAL(&vtMux);
  portENTER_CRITICAL(&bdMux);
  const bool tv = bdTempValid;
  const int16_t tNow = bdTempX10;
  const int16_t tPeak = bdPeakTempX10;
  portEXIT_CRITICAL(&bdMux);
  portENTER_CRITICAL(&nagCfgMux);
  const bool nagOn = nagCfg.enabled;
  portEXIT_CRITICAL(&nagCfgMux);
  bool gearAuto = false;
  {
    albert_gear::Config next{};
    albert_gear::StatusSnapshot st{};
    bool err = false;
    uint32_t rev = 0;
    gearShiftSnapshot(next, st, err, rev);
    gearAuto = next.enabled;
  }
  const char *gStr = "-";
  if (gear == 1) gStr = "P"; else if (gear == 2) gStr = "R"; else if (gear == 3) gStr = "N"; else if (gear == 4) gStr = "D";
  char buf[1792];
  const bool upCg = p4UpConnecting || p4UpProbeActive || p4UpBgScanning;
  bool apAct = false, apValid = false, alcValid = false;
  uint8_t apDs = 0, alcState = 0xFF;
  portENTER_CRITICAL(&stateMux);
  apAct = gateAPActive;
  apValid = dasAutopilotStateValid;
  apDs = dasAutopilotState4;
  alcValid = dasAutoLaneChangeStateValid;
  alcState = dasAutoLaneChangeState;
  portEXIT_CRITICAL(&stateMux);
  bool rdValid = false, rdHighway = false, rdNav = false, rdRamp = false;
  portENTER_CRITICAL(&roadContextMux);
  const uint32_t rdRxMs = roadContextLastRxMs;
  if (roadContextValid && rdRxMs != 0u && (uint32_t)(now - rdRxMs) <= ROAD_CONTEXT_FRESH_MS) {
    rdValid = true;
    rdHighway = roadContextControlledAccess;
    rdNav = roadContextNavRouteActive;
    rdRamp = roadContextLeftOffRamp || roadContextRightOffRamp;
  }
  portEXIT_CRITICAL(&roadContextMux);
  NagContext nagHomeCtx;
  portENTER_CRITICAL(&nagCtxMux); nagHomeCtx = nagCtx; portEXIT_CRITICAL(&nagCtxMux);
  const bool tqValid = nagHomeCtx.lastTorqueMs != 0u && (uint32_t)(now - nagHomeCtx.lastTorqueMs) <= 2000u;
  const int32_t tqCenti = (int32_t)nagRealTorqueCenti;
  const bool s3xyBt = false, s3xyAuto = false;
  const uint8_t s3xyPaired = 0, s3xyConn = 0;
  uint8_t alcOn = 0;
  portENTER_CRITICAL(&lab3f8Mux);
  alcOn = (lab3f8AlcMode == LAB3F8_ALC_FORCE_ON) ? 1u : 0u;
  portEXIT_CRITICAL(&lab3f8Mux);
  uint32_t r79Ok = 0, r79Fail = 0, r79Age = 999999UL;
  portENTER_CRITICAL(&r79LabMux);
  r79Ok = r79LabTxOk; r79Fail = r79LabTxFail;
  r79Age = r79LabLastTxMs ? (uint32_t)(now - r79LabLastTxMs) : 999999UL;
  portEXIT_CRITICAL(&r79LabMux);
  const R79RuntimeStatus r79rt = r79RuntimeStatusSnapshot(now);
  const char *r79StateName = r79RuntimeStateName(r79rt.state);
  // 板子作为 STA 连上上游热点后的当前 IP，App 用它自动切换到 Wi-Fi 直连
  const String staIpStr = (WiFi.status() == WL_CONNECTED) ? WiFi.localIP().toString() : String("");
  int busOnline[3] = {0, 0, 0};
  int busReadyMask = 0;
  int busMismatchMask = 0;
  int busOffMask = 0;
  int busWarnMask = 0;
  int busDet[3] = {-1, -1, -1};
  uint32_t busAge[3] = {0, 0, 0};
  for (uint8_t b = 0; b < 3 && b < P4_CAN_COUNT; ++b) {
    const uint32_t last = p4CanLastRxMs[b];
    busAge[b] = last ? (uint32_t)(now - last) : 0u;
    busOnline[b] = (last && busAge[b] <= 2500u) ? 1 : 0;
    if (p4CanOnline[b]) busReadyMask |= (1 << b);
    if (p4CanHasRoleMismatch(b)) busMismatchMask |= (1 << b);
    if (p4CanState[b] == TWAI_STATE_BUS_OFF) busOffMask |= (1 << b);
    if (p4CanRec[b] >= 32u || p4CanTec[b] >= 96u) busWarnMask |= (1 << b);
    busDet[b] = (p4CanDetectedRole[b] < 3u) ? (int)p4CanDetectedRole[b] : -1;
  }
  portENTER_CRITICAL(&comfortMux);
  const bool cBeltEn = comfortBeltEnabled;
  const uint8_t cBeltMask = comfortBeltMask;
  const bool cDryEn = comfortAcDryEnabled;
  const bool cDryAct = (comfortDryPhase == COMFORT_DRY_PHASE_RUNNING);
  const uint8_t cDryMin = comfortAcDryMinutes;
  const uint8_t cDryBlw = comfortAcDryBlower;
  portEXIT_CRITICAL(&comfortMux);
  snprintf(buf, sizeof(buf),
    "{\"c\":1,\"fw\":\"%s\",\"pn\":\"%s\",\"tp\":\"%s\","
    "\"soc\":%.1f,\"socOk\":%d,\"rng\":%.1f,\"rngOk\":%d,\"gr\":\"%s\",\"grOk\":%d,"
    "\"amb\":%.1f,\"ambOk\":%d,\"pt\":%.1f,\"ptOk\":%d,"
    "\"chip\":%.1f,\"chipOk\":%d,\"peak\":%.1f,\"warn\":%d,\"hot\":%d,\"heap\":%u,\"up\":%lu,"
    "\"tl\":%d,\"ba\":%d,\"ph\":%d,\"br\":%u,\"hn\":%d,\"rf\":%d,\"ss\":%d,\"ng\":%d,\"dh\":%d,\"ms\":%d,\"sru\":%d,"
    "\"perm\":%d,\"sg\":%d,\"sa\":%d,\"pil\":%d,"
    "\"cb\":%d,\"cbm\":%u,\"cd\":%d,\"cda\":%d,\"cdm\":%u,\"cdb\":%u,\"cbtx\":%d,"
    "\"upEn\":%d,\"upCn\":%d,\"upGw\":%d,\"upNet\":%d,\"upCg\":%d,\"upNapt\":%d,\"upCf\":%d,\"upRtt\":%lu,"
    "\"upSsid\":\"%s\",\"apSsid\":\"%s\",\"apIp\":\"%s\",\"sip\":\"%s\",\"ch\":%u,\"bm\":\"%s\","
    "\"ap\":%d,\"apv\":%d,\"apd\":%u,\"tq\":%ld,\"tqv\":%d,\"ho\":%u,"
    "\"alcv\":%d,\"alcs\":%u,\"rdv\":%d,\"rdh\":%d,\"rdn\":%d,\"rdr\":%d,"
    "\"wsEn\":%d,\"wsMin\":%u,\"wsSlp\":%d,\"wsDrv\":%d,\"wsDrvS\":%d,\"wsLp\":%d,\"awEn\":%d,\"awAll\":%d,"
    "\"r79s\":\"%s\",\"r79ok\":%lu,\"r79f\":%lu,\"r79a\":%lu,"
    "\"sx\":%d,\"sxa\":%d,\"sxp\":%u,\"sxc\":%u,\"alc\":%d,"
    "\"b1\":%d,\"b2\":%d,\"b3\":%d,\"brm\":%d,\"bmis\":%d,\"boff\":%d,\"bwarn\":%d,\"bst\":\"%u,%u,%u\",\"bdet\":\"%d,%d,%d\",\"brec\":\"%u,%u,%u\",\"btec\":\"%u,%u,%u\",\"ba1\":%lu,\"ba2\":%lu,\"ba3\":%lu}",
    FW_VERSION, vehicleProfileName(activeVehicleProfile), vehicleProfileTopologyName(activeVehicleTopology),
    socX10 / 10.0, socOk ? 1 : 0, rngX10 / 10.0, rngOk ? 1 : 0, gStr, fresh(gearMs, 5000UL) ? 1 : 0,
    amb / 10.0, ambOk ? 1 : 0, tAvg / 10.0, tpOk ? 1 : 0,
    tNow / 10.0, tv ? 1 : 0, (tv && tPeak != -32768) ? (tPeak / 10.0) : 0.0, (tv && tNow >= 650) ? 1 : 0, (tv && tNow >= 780) ? 1 : 0,
    (unsigned)(ESP.getFreeHeap() / 1024u), (unsigned long)(now / 1000u),
    tlssNrEnabled ? 1 : 0, blinkAEnabled ? 1 : 0, preheatEnabled ? 1 : 0, (unsigned)lightingBrakeMode,
    lightingHornFlash ? 1 : 0, lightingReverseRearFog ? 1 : 0, gearAuto ? 1 : 0, nagOn ? 1 : 0,
    doorHzCfg.enabled ? 1 : 0, moduleControlEnabled ? 1 : 0, sruEnabled ? 1 : 0,
    lightingPermission ? 1 : 0, lightingStrobeGesture ? 1 : 0, lightingState.hs2.armed ? 1 : 0,
    (unsigned)lightingPilotMode,
    cBeltEn ? 1 : 0, (unsigned)cBeltMask, cDryEn ? 1 : 0, cDryAct ? 1 : 0, (unsigned)cDryMin, (unsigned)cDryBlw, P4_COMFORT_BODY_TX_SUPPORTED() ? 1 : 0,
    p4UpEnabled ? 1 : 0, p4UpConnected ? 1 : 0, p4UpGwOk ? 1 : 0, p4UpNetOk ? 1 : 0,
    upCg ? 1 : 0, p4UpNapt ? 1 : 0, p4UpSubnetConflictFlag ? 1 : 0, (unsigned long)p4UpLastGwRttMs,
    p4UpJsonEscape(p4UpSsid).c_str(), wifiApJsonEscape(wifiApActiveSsid).c_str(),
    WiFi.softAPIP().toString().c_str(), staIpStr.c_str(), (unsigned)WiFi.channel(), p4WifiLiveBandModeName(),
    (apAct && apValid) ? 1 : 0, apValid ? 1 : 0, (unsigned)apDs, (long)tqCenti, tqValid ? 1 : 0, (unsigned)nagHomeCtx.handsOnState,
    alcValid ? 1 : 0, (unsigned)alcState, rdValid ? 1 : 0, rdHighway ? 1 : 0, rdNav ? 1 : 0, rdRamp ? 1 : 0,
    uWifiSleepEnabled ? 1 : 0, (unsigned)uWifiSleepMin, uWifiAsleep ? 1 : 0, uWifiDriveAutoOff ? 1 : 0, uWifiDriveSuspended ? 1 : 0, uWifiLowPower ? 1 : 0, apWiperOffEnabled ? 1 : 0, apWiperAlways ? 1 : 0,
    r79StateName, (unsigned long)r79Ok, (unsigned long)r79Fail, (unsigned long)r79Age,
    s3xyBt ? 1 : 0, s3xyAuto ? 1 : 0, (unsigned)s3xyPaired, (unsigned)s3xyConn, (int)alcOn,
    busOnline[0], busOnline[1], busOnline[2], busReadyMask, busMismatchMask, busOffMask, busWarnMask,
    (unsigned)p4CanSelfTest[0], (unsigned)p4CanSelfTest[1], (unsigned)p4CanSelfTest[2],
    busDet[0], busDet[1], busDet[2],
    (unsigned)p4CanRec[0], (unsigned)p4CanRec[1], (unsigned)p4CanRec[2],
    (unsigned)p4CanTec[0], (unsigned)p4CanTec[1], (unsigned)p4CanTec[2],
    (unsigned long)busAge[0], (unsigned long)busAge[1], (unsigned long)busAge[2]);
  return String(buf);
}

static String autoStatusJson() {
  const uint32_t now = (uint32_t)millis();
  bool apAct = false, apValid = false, alcValid = false;
  uint8_t apDs = 0, alcState = 0xFF;
  portENTER_CRITICAL(&stateMux);
  apAct = gateAPActive;
  apValid = dasAutopilotStateValid;
  apDs = dasAutopilotState4;
  alcValid = dasAutoLaneChangeStateValid;
  alcState = dasAutoLaneChangeState;
  portEXIT_CRITICAL(&stateMux);
  bool rdValid = false, rdHighway = false, rdNav = false, rdRamp = false;
  portENTER_CRITICAL(&roadContextMux);
  const uint32_t rdRxMs = roadContextLastRxMs;
  if (roadContextValid && rdRxMs != 0u && (uint32_t)(now - rdRxMs) <= ROAD_CONTEXT_FRESH_MS) {
    rdValid = true;
    rdHighway = roadContextControlledAccess;
    rdNav = roadContextNavRouteActive;
    rdRamp = roadContextLeftOffRamp || roadContextRightOffRamp;
  }
  portEXIT_CRITICAL(&roadContextMux);
  NagContext nagHomeCtx;
  portENTER_CRITICAL(&nagCtxMux); nagHomeCtx = nagCtx; portEXIT_CRITICAL(&nagCtxMux);
  portENTER_CRITICAL(&nagCfgMux);
  const bool nagOn = nagCfg.enabled;
  portEXIT_CRITICAL(&nagCfgMux);
  const bool tqValid = nagHomeCtx.lastTorqueMs != 0u && (uint32_t)(now - nagHomeCtx.lastTorqueMs) <= 2000u;
  const int32_t tqCenti = (int32_t)nagRealTorqueCenti;
  uint8_t alcOn = 0;
  portENTER_CRITICAL(&lab3f8Mux);
  alcOn = (lab3f8AlcMode == LAB3F8_ALC_FORCE_ON) ? 1u : 0u;
  portEXIT_CRITICAL(&lab3f8Mux);
  uint32_t r79Ok = 0, r79Fail = 0, r79Age = 999999UL;
  portENTER_CRITICAL(&r79LabMux);
  r79Ok = r79LabTxOk; r79Fail = r79LabTxFail;
  r79Age = r79LabLastTxMs ? (uint32_t)(now - r79LabLastTxMs) : 999999UL;
  portEXIT_CRITICAL(&r79LabMux);
  const R79RuntimeStatus r79rt = r79RuntimeStatusSnapshot(now);
  const char *r79StateName = r79RuntimeStateName(r79rt.state);
  char buf[448];
  snprintf(buf, sizeof(buf),
    "{\"ap\":%s,\"apv\":%s,\"apd\":%u,\"tq\":%ld,\"tqv\":%s,\"ho\":%u,\"nagOn\":%s,\"alc\":%s,\"sru\":%s,"
    "\"alcv\":%s,\"alcs\":%u,\"rdv\":%s,\"rdh\":%s,\"rdn\":%s,\"rdr\":%s,"
    "\"r79s\":\"%s\",\"r79ok\":%lu,\"r79f\":%lu,\"r79a\":%lu}",
    (apAct && apValid) ? "true" : "false",
    apValid ? "true" : "false",
    (unsigned)apDs,
    (long)tqCenti,
    tqValid ? "true" : "false",
    (unsigned)nagHomeCtx.handsOnState,
    nagOn ? "true" : "false",
    alcOn ? "true" : "false",
    sruEnabled ? "true" : "false",
    alcValid ? "true" : "false",
    (unsigned)alcState,
    rdValid ? "true" : "false",
    rdHighway ? "true" : "false",
    rdNav ? "true" : "false",
    rdRamp ? "true" : "false",
    r79StateName, (unsigned long)r79Ok, (unsigned long)r79Fail, (unsigned long)r79Age);
  return String(buf);
}

static void httpFastState() {
  server.sendHeader("Cache-Control", "no-store");
  if (server.hasArg("full")) {
    String j = "{\"ok\":true";
    auto merge = [&](const char *key, const String &sub) {
      if (sub.length() > 2 && sub.startsWith("{") && sub.endsWith("}")) {
        j += ",\""; j += key; j += "\":"; j += sub;
      }
    };
    merge("profile", vehicleProfileStatusJson());
    merge("vehicle", vehicleTelemetryJson());
    merge("board", boardStatusJson());
    merge("wifi", wifiApStatusJson());
    merge("uplink", p4UpStatusJson());
    merge("tlssc", tlsscNrStatusJson());
    merge("blinkA", blinkAStatsToJson());
    merge("lighting", lightingStatsJson());
    merge("comfort", comfortStatsJson());
    merge("autopark", autoparkStatusJson());
    merge("preheat", preheatStatsToJson());
    merge("doorHz", doorHazardStatsJson());
    merge("features", v3FeaturePolicyJson());
    merge("smartshift", albert_gear_web::buildStatusJson());
    merge("nag", nagStatsToJson());
    merge("nagCfg", nagCfgToJson());
    merge("autoStatus", autoStatusJson());
    merge("capture", ffCapStatsJson());
    merge("seat", seatControlJsonCompat());
    merge("pedalmap", pedalMapStatsJson());
    merge("filter", p4DnsFilterStatusJson());
    String aux = "{\"contAp\":";
    aux += continuousApControlJson();
    aux += ",\"dms\":"; aux += driverMonitoringControlJson();
    aux += ",\"isa\":"; aux += isaSuppressionControlJson();
    aux += ",\"summon\":"; aux += summonStatsToJson();
    aux += ",\"sru\":"; aux += sruStatsJson();
    aux += "}";
    merge("aux", aux);
    j += ",\"moduleSwitch\":{\"ok\":true,\"enabled\":";
    j += moduleControlEnabled ? "true" : "false";
    j += "}}";
    server.send(200, "application/json", j);
    return;
  }

  // 高频轮询用精简包：不读 NVS、不拼大数组，单次响应控制在 ~2 KB 内，
  // BLE 分片与 Wi-Fi 单线程 WebServer 都能立刻处理完，避免命令排队。
  const uint32_t now = (uint32_t)millis();
  auto fresh = [now](uint32_t ms, uint32_t win) -> bool {
    return ms != 0u && (uint32_t)(now - ms) <= win;
  };
  portENTER_CRITICAL(&vtMux);
  const uint8_t gear = vt.gearCode;
  const uint32_t gearMs = vt.gearMs;
  const bool socOk = fresh(vt.socMs, 15000UL);
  const uint16_t socX10 = vt.socX10;
  const bool rngOk = fresh(vt.rangeMs, 15000UL);
  const uint16_t rngX10 = vt.rangeKmX10;
  const bool ambOk = fresh(vt.ambMs, 30000UL);
  const int16_t amb = vt.ambCx10;
  const bool tpOk = fresh(vt.packTempMs, VT_TEMP_FRESH_MS);
  const int16_t tAvg = vt.packAvgSeen ? vt.packAvgCx10 : (int16_t)(((int32_t)vt.packMaxCx10 + vt.packMinCx10) / 2);
  portEXIT_CRITICAL(&vtMux);
  portENTER_CRITICAL(&bdMux);
  const bool tv = bdTempValid;
  const int16_t tNow = bdTempX10;
  portEXIT_CRITICAL(&bdMux);

  String j;
  j.reserve(2200);
  JsonWriterArduino jw(j);
  jw.boolean("ok", true);
  jw.string("fwVersion", FW_VERSION);
  jw.string("profileName", vehicleProfileName(activeVehicleProfile));
  jw.string("topologyName", vehicleProfileTopologyName(activeVehicleTopology));
  jw.boolean("pedalMapSupported", activeProfilePedalMapSupported());
  const char *gStr = "-";
  if (gear == 1) gStr = "P"; else if (gear == 2) gStr = "R"; else if (gear == 3) gStr = "N"; else if (gear == 4) gStr = "D";
  jw.beginObject("vehicle");
  jw.boolean("socSeen", socOk);
  jw.fixed("socPct", socX10, 1);
  jw.boolean("rangeSeen", rngOk);
  jw.fixed("rangeKm", rngX10, 1);
  jw.boolean("gearSeen", fresh(gearMs, 5000UL));
  jw.string("gear", gStr);
  jw.boolean("ambientSeen", ambOk);
  jw.fixed("ambientC", amb, 1);
  jw.boolean("packTempSeen", tpOk);
  jw.fixed("packTempAvgC", tAvg, 1);
  jw.endObject();
  jw.beginObject("board");
  jw.boolean("chipTempSeen", tv);
  jw.fixed("chipTempC", tv ? tNow : 0, 1);
  jw.fixed("chipPeakC", (tv && bdPeakTempX10 != -32768) ? bdPeakTempX10 : 0, 1);
  jw.boolean("chipTempWarn", tv && tNow >= 650);
  jw.boolean("chipTempHot", tv && tNow >= 780);
  jw.u32("freeHeapKb", ESP.getFreeHeap() / 1024u);
  jw.u32("uptimeSec", now / 1000u);
  jw.endObject();
  jw.beginObject("wifi");
  jw.string("fwVersion", FW_VERSION);
  jw.raw("ssid", ("\"" + wifiApJsonEscape(wifiApActiveSsid) + "\"").c_str());
  jw.string("ip", WiFi.softAPIP().toString());
  jw.string("bandMode", p4WifiBandCfgName(p4WifiBandCfg));
  jw.string("bandModeActive", p4WifiLiveBandModeName());
  jw.u32("actualChannel", (uint32_t)WiFi.channel());
  jw.u32("effectiveChannel", (uint32_t)p4WifiEffectiveChannel());
  jw.string("apIpTarget", p4WifiApIpStr());
  jw.endObject();
  uint32_t nextRetrySec = 0;
  if (p4UplinkWanted() && !p4UpConnected && !p4UpConnecting && !p4UpProbeActive &&
      !p4UpBgScanning && !p4UpPending) {
    const uint32_t delayMs = (p4UpMissStreak == 0) ? P4_UP_RELINK_DELAY_MS : p4UpBackoffDelayMs(p4UpMissStreak);
    const int32_t rem = (int32_t)(p4UpLastTryMs + delayMs - now);
    if (rem > 0) nextRetrySec = (uint32_t)((rem + 999) / 1000);
  }
  jw.beginObject("uplink");
  jw.boolean("enabled", p4UpEnabled);
  jw.boolean("haveCfg", p4UpHaveCfg);
  jw.raw("ssid", ("\"" + p4UpJsonEscape(p4UpSsid) + "\"").c_str());
  jw.boolean("connected", p4UpConnected);
  jw.boolean("connecting", p4UpConnecting || p4UpProbeActive || p4UpBgScanning);
  jw.boolean("napt", p4UpNapt);
  jw.boolean("subnetConflict", p4UpSubnetConflictFlag);
  jw.u32("channel", (uint32_t)p4UpRealChannel);
  jw.boolean("gatewayOk", p4UpGwOk);
  jw.boolean("internetOk", p4UpNetOk);
  jw.u32("gatewayRttMs", (uint32_t)p4UpLastGwRttMs);
  jw.u32("nextRetryInSec", nextRetrySec);
  jw.raw("lastDropReason", ("\"" + p4UpJsonEscape(p4UpLastDropReason) + "\"").c_str());
  jw.endObject();
  auto merge = [&](const char *key, const String &sub) {
    if (sub.length() > 2 && sub.startsWith("{") && sub.endsWith("}")) {
      j += ",\""; j += key; j += "\":"; j += sub;
    }
  };
  merge("tlssc", tlsscNrStatusJson());
  merge("blinkA", blinkAStatsToJson());
  merge("lighting", lightingStatsJson());
  merge("comfort", comfortStatsJson());
  merge("preheat", preheatStatsToJson());
  merge("doorHz", doorHazardStatsJson());
  merge("smartshift", albert_gear_web::buildStatusJson());
  merge("nag", nagStatsToJson());
  merge("nagCfg", nagCfgToJson());
  merge("autoStatus", autoStatusJson());
  j += ",\"moduleSwitch\":{\"ok\":true,\"enabled\":";
  j += moduleControlEnabled ? "true" : "false";
  j += "}}";
  server.send(200, "application/json", j);
}

// 进程内直接执行快捷设置：不经过 127.0.0.1:80 回环，避免 WebServer 自己等自己。
static bool p4ApplyQuickSet(const String &key, bool on, String &errOut) {
  if (key == "perm" || key == "strobeGesture" || key == "strobeActive" ||
      key == "horn" || key == "revfog" || key == "brake" || key == "pilot") {
    portENTER_CRITICAL(&lightingSettingsMux);
    bool permission = lightingPermission;
    uint8_t mode = lightingBrakeMode;
    bool strobeGesture = lightingStrobeGesture;
    uint8_t pilot = lightingPilotMode;
    bool revfog = lightingReverseRearFog;
    bool horn = lightingHornFlash;
    portEXIT_CRITICAL(&lightingSettingsMux);
    if (key == "perm") permission = on;
    else if (key == "strobeGesture") strobeGesture = on;
    else if (key == "brake") mode = on ? 1 : 0;
    else if (key == "pilot") pilot = on ? 1 : 0;
    else if (key == "revfog") revfog = on;
    else if (key == "horn") horn = on;
    if ((key == "perm" || key == "strobeGesture" || key == "strobeActive") && on &&
        activeTurnSignalVariant != TURN_SIGNAL_STALK) { errOut = "stalk-required"; return false; }
    if (key != "perm" && key != "brake" && !P4_LIGHTING_BODY_TX_SUPPORTED()) {
      errOut = "body-tx-unsupported"; return false;
    }
    if (key != "strobeActive" &&
        !lightingSettingsSaveAll(permission, mode, strobeGesture, pilot, revfog, horn)) {
      errOut = "save-failed"; return false;
    }
    if (key == "strobeActive" && !lightingSetStrobeActive(on)) {
      errOut = "stalk-required"; return false;
    }
    return true;
  }
  if (key == "ab" || key == "blink" || key == "blinkA") {
    if (on && !activeProfileAdvancedEapSupported()) { errOut = "eap-unavailable"; return false; }
    if (!setAutoBlinkerEnabled(on, true)) { errOut = "save-failed"; return false; }
    return true;
  }
  if (key == "tlssc") {
    const char *note = "applied";
    if (!tlssNrSet("on", on, note)) { errOut = note; return false; }
    return true;
  }
  if (key == "nag") {
    NagConfig nc;
    portENTER_CRITICAL(&nagCfgMux); nc = nagCfg; portEXIT_CRITICAL(&nagCfgMux);
    const NagConfig previous = nc;
    nagCfgApplyActiveProfilePolicy(nc, false);
    nc.enabled = on;
    nagCfgClampAll(nc);
    const bool changed = previous.enabled != nc.enabled;
    if (changed && !tsl9InputQuiesceForConfig()) { errOut = "quiesce-pending"; return false; }
    if (changed) setCanTxAdministrativeHold(true);
    if (!nagCfgSaveCandidate(nc)) {
      if (changed) setCanTxAdministrativeHold(false);
      errOut = "save-failed"; return false;
    }
    if (changed) nagTsl9RuntimeReset();
    nagCfgCommit(nc);
    if (changed) {
      tsl9InputHardResetAfterQuiesce(false);
      setCanTxAdministrativeHold(false);
    }
    return true;
  }
  if (key == "ash" || key == "smartshift") {
    if (vehicleProfileSetupMode || vehicleProfileNvsError) { errOut = "setup-mode"; return false; }
    albert_gear::Config next{};
    albert_gear::StatusSnapshot stats{};
    bool err = false; uint32_t rev = 0;
    gearShiftSnapshot(next, stats, err, rev);
    next.enabled = on;
    if (!gearShiftApplyAndSaveConfig(next)) { errOut = "save-failed"; return false; }
    return true;
  }
  if (key == "preheat") {
    if (on && !activeProfilePreheatSupported()) { errOut = "preheat-unsupported"; return false; }
    if (!preheatSetEnabled(on)) { errOut = "save-failed"; return false; }
    if (on && !preheatMenuEnabled) preheatMenuSetEnabled(true);
    return true;
  }
  if (key == "doorHz") {
    if (!doorHazardApplyEnabled(on)) { errOut = "save-failed"; return false; }
    return true;
  }
  if (key == "module") {
    const char *err = nullptr;
    if (!moduleSwitchSet(on, &err)) { errOut = err ? err : "failed"; return false; }
    return true;
  }
  if (key == "sru") {
    if (activeProfileIsYl()) { errOut = "yl-unsupported"; return false; }
    if (!sruSetEnabled(on)) { errOut = "save-failed"; return false; }
    return true;
  }
  if (key == "contAp") {
    ContApConfig next{};
    portENTER_CRITICAL(&continuousApMux); next = continuousApConfig; portEXIT_CRITICAL(&continuousApMux);
    next.enabled = on;
    if (on && next.method == ContApMethod::Unset) { errOut = "choose-method"; return false; }
    if (on && continuousApGestureRoutePure(activeVehicleProfile, activeVehicleTopology, next.method) == ContApRoute::None) {
      errOut = "unsupported-method"; return false;
    }
    if (!continuousApControlApply(next)) { errOut = "save-failed"; return false; }
    return true;
  }
  if (key == "dms") {
    if (on && !activeProfileDmsNagSupported()) { errOut = "unsupported"; return false; }
    if (!driverMonitoringControlApply(on)) { errOut = "save-failed"; return false; }
    return true;
  }
  if (key == "isa") {
    if (on && !activeProfileIsaSuppressionSupported()) { errOut = "unsupported"; return false; }
    if (!isaSuppressionControlApply(on)) { errOut = "save-failed"; return false; }
    return true;
  }
  if (key == "doorCancel") {
    if (!activeProfileBodyControlsSupported() && !activeProfileIsYl()) { errOut = "body-required"; return false; }
    FeatureCfgSnapshot next = featureCfgRuntimeSnapshot();
    next.door = on;
    if (!featureCfgPersistCandidate(next)) { errOut = "save-failed"; return false; }
    featureCfgRuntimeRestore(next);
    return true;
  }
  if (key == "apDrive") {
    if (!activeProfileApDriveProfileSupported()) { errOut = "unsupported"; return false; }
    FeatureCfgSnapshot next = featureCfgRuntimeSnapshot();
    next.apDrive = on;
    if (!featureCfgPersistCandidate(next)) { errOut = "save-failed"; return false; }
    featureCfgRuntimeRestore(next);
    return true;
  }
  if (key == "lab") {
    if (on && !researchCaptureEntries && !researchCaptureInit()) { errOut = "alloc-failed"; return false; }
    if (!countryOverrideSetLabEnabledWithBarrier(on, true)) { errOut = "save-failed"; return false; }
    if (!on) {
      portENTER_CRITICAL(&researchCaptureMux);
      researchCaptureSnapshotCancelled = true;
      if (!researchCaptureExporting && researchCaptureState == RESEARCH_CAPTURE_CAPTURING)
        researchCaptureState = RESEARCH_CAPTURE_PAUSED;
      portEXIT_CRITICAL(&researchCaptureMux);
      driverMonitorCaptureSuspend();
      driverWindowLabResetRuntime();
    }
    return true;
  }
  errOut = key;
  return false;
}

static void httpFastCmd() {
  String line = server.hasArg("line") ? server.arg("line") : String("");
  line.trim();
  if (!line.startsWith("set ")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"bad-cmd\"}");
    return;
  }
  String rest = line.substring(4);
  rest.trim();
  int pos = 0;
  int applied = 0;
  String errOut;
  while (pos < rest.length()) {
    const int end = rest.indexOf(' ', pos);
    const String tok = rest.substring(pos, end < 0 ? rest.length() : end);
    pos = end < 0 ? rest.length() : end + 1;
    const int eq = tok.indexOf('=');
    if (eq <= 0) { errOut = "bad-arg"; break; }
    const String key = tok.substring(0, eq);
    const String val = tok.substring(eq + 1);
    if (val != "0" && val != "1") { errOut = "bad-value"; break; }
    if (!p4ApplyQuickSet(key, val == "1", errOut)) break;
    applied++;
  }
  if (errOut.length() || applied == 0) {
    String j = "{\"ok\":false,\"error\":\"";
    j += errOut.length() ? errOut : "empty-cmd";
    j += "\"}";
    server.send(400, "application/json", j);
    return;
  }
  server.send(200, "application/json", "{\"ok\":true,\"reply\":\"ok\"}");
}

static void httpReadingMacroStatus() {
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", readingLightMacroJson());
}

static void httpReadingMacroConfig() {
  rlmacro::Config next;
  portENTER_CRITICAL(&rlMacroMux);
  next = rlMacroCfg;
  portEXIT_CRITICAL(&rlMacroMux);

  if (server.hasArg("enabled") && !httpBoolArg("enabled", next.enabled)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid-enabled\"}");
    return;
  }
  if (server.hasArg("maxGapMs")) {
    next.maxGapMs = rlmacro::clampGapMs(server.arg("maxGapMs").toInt());
  }
  if (server.hasArg("lTaps")) next.taps[0] = rlmacro::clampTaps(server.arg("lTaps").toInt());
  if (server.hasArg("rTaps")) next.taps[1] = rlmacro::clampTaps(server.arg("rTaps").toInt());
  if (server.hasArg("lAct")) {
    const long v = server.arg("lAct").toInt();
    if (v < 0 || v > (long)rlmacro::ACT_MAX) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid-action\"}");
      return;
    }
    next.action[0] = (uint8_t)v;
  }
  if (server.hasArg("rAct")) {
    const long v = server.arg("rAct").toInt();
    if (v < 0 || v > (long)rlmacro::ACT_MAX) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid-action\"}");
      return;
    }
    next.action[1] = (uint8_t)v;
  }
  if (server.hasArg("reset")) {
    bool doReset = false;
    if (httpBoolArg("reset", doReset) && doReset) {
      next = rlmacro::Config{};
    }
  }
  if (!readingLightMacroSave(next)) {
    server.send(503, "application/json", "{\"ok\":false,\"error\":\"nvs-write\"}");
    return;
  }
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", readingLightMacroJson());
}

// 后台服务从 webTask 剥离到 Core 1，保证 Core 0 的 WebServer 与 BLE 隧道
// 主循环与上游一致：只有 server.handleClient() + vTaskDelay(1)。
static TaskHandle_t p4WebSvcTaskHandle = nullptr;
static void p4WebServicesTask(void *) {
  for (;;) {
    p4R79TimingDriverPoll();
    researchCaptureService();
    preheatSettingsService();
    readingLightMacroService();
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}
static void p4WebServicesStart() {
  if (p4WebSvcTaskHandle) return;
  if (xTaskCreatePinnedToCore(p4WebServicesTask, "webSvc", 6144, nullptr, 1,
                              &p4WebSvcTaskHandle, 1) != pdPASS)
    p4WebSvcTaskHandle = nullptr;
}

static void webTask(void *arg) {
  P4CAN_SERIAL_PRINTLN("WiFi: Starting AP...");
  while (!p4NetworkAllowsBle()) {
    if (p4NetworkBeginWifi()) {
      String ssid, password;
      wifiApLoadConfig(ssid, password);
      if (wifiApActivate(ssid, password, true)) break;
    }
    vTaskDelay(pdMS_TO_TICKS(3000));
  }
#if P4CAN_SERIAL_DIAGNOSTICS
  IPAddress ip = WiFi.softAPIP();
#endif
  bootCaptureMarkOnce(&bootCapWifiReadyMs);
#if P4CAN_SERIAL_DIAGNOSTICS
  P4CAN_SERIAL_PRINTF("AP: SSID=%s IP=%s\n", wifiApActiveSsid.c_str(), ip.toString().c_str());
#endif

  server.on("/", HTTP_GET, httpRoot);
  server.on("/apple-touch-icon.png", HTTP_GET, httpAppleTouchIcon);
#if P4CAN_EMBED_WEB_FONTS
  server.on("/fonts/geist-lab.woff2", HTTP_GET, httpLabGeistFont);
  server.on("/fonts/geist-mono-lab.woff2", HTTP_GET, httpLabGeistMonoFont);
#endif
  server.on("/api/state", HTTP_GET, httpFastState);
  server.on("/api/cmd", HTTP_POST, httpFastCmd);
  server.on("/api/profile/status", HTTP_GET, httpProfileStatus);
  server.on("/api/profile/select", HTTP_POST, httpProfileSelect);
  server.on("/api/system/factory-reset", HTTP_POST, httpFactoryReset);
  server.on("/api/system/reset-nvs-keep-ble", HTTP_POST, httpResetNvsPreserveS3xyBle);
  server.on("/api/system/reboot", HTTP_POST, httpRebootP4Can);
  server.on("/api/system/can-gpio", HTTP_GET, httpCanGpioStatus);
  server.on("/api/system/can-gpio", HTTP_POST, httpCanGpioSet);
  server.on("/api/system/can-selftest", HTTP_POST, httpCanSelfTest);
  server.on("/api/system/can-mismatch-guard", HTTP_POST, httpCanMismatchGuard);
  server.on("/api/wifi/status", HTTP_GET, httpWifiStatus);
  server.on("/api/wifi/apply", HTTP_POST, httpWifiApply);
  server.on("/api/wifi/radio", HTTP_GET, httpWifiRadio);
  server.on("/api/wifi/radio", HTTP_POST, httpWifiRadio);
  server.on("/api/wifi/uplink", HTTP_GET, httpWifiUplink);
  server.on("/api/wifi/uplink", HTTP_POST, httpWifiUplink);
  server.on("/api/wifi/uplink/scan", HTTP_GET, httpWifiUplinkScan);
  server.on("/api/vehicle/status", HTTP_GET, httpVehicleStatus);
  server.on("/api/vehicle/reference", HTTP_GET, httpVehicleReference);
  server.on("/api/vehicle/reference", HTTP_POST, httpVehicleReference);
  server.on("/api/board/status", HTTP_GET, httpBoardStatus);
  server.on("/api/vehicle/accel/reset", HTTP_POST, httpVehicleAccelReset);
  server.on("/api/wifi/filter", HTTP_GET, httpWifiFilter);
  server.on("/api/wifi/filter", HTTP_POST, httpWifiFilter);
  server.on("/api/ble-bridge/stats", HTTP_GET, httpBleBridgeStats);
  server.on("/api/ota/status", HTTP_GET, httpOtaStatus);
  server.on("/api/door-hazard/stats", HTTP_GET, httpDoorHazardStats);
  server.on("/api/door-hazard/update", HTTP_POST, httpDoorHazardUpdate);
  server.on("/api/system/module-switch", HTTP_GET, httpModuleSwitch);
  server.on("/api/system/module-switch", HTTP_POST, httpModuleSwitch);
  server.on("/update", HTTP_POST, httpOtaFinish, httpOtaUpload);

  if (!vehicleProfileSetupMode && !vehicleProfileNvsError) {
    server.on("/api/lighting/stats",HTTP_GET,httpLightingStats);
    server.on("/api/lighting/update",HTTP_POST,httpLightingUpdate);
    server.on("/api/body/quick",HTTP_GET,httpBodyQuick);
    server.on("/api/body/quick",HTTP_POST,httpBodyQuick);
    server.on("/api/reading-macro/status",HTTP_GET,httpReadingMacroStatus);
    server.on("/api/reading-macro/config",HTTP_POST,httpReadingMacroConfig);
    server.on("/api/comfort/stats",HTTP_GET,httpComfortStats);
    server.on("/api/comfort/update",HTTP_POST,httpComfortUpdate);
    server.on("/api/autopark/status",HTTP_GET,httpAutoparkStatus);
    server.on("/api/autopark/config",HTTP_POST,httpAutoparkConfig);
    server.on("/api/autopark/walkaway",HTTP_POST,httpAutoparkWalkAway);
    server.on("/api/autopark/action",HTTP_POST,httpAutoparkAction);
    server.on("/api/seat/stats", HTTP_GET, httpSeatStats);
    server.on("/api/seat/config", HTTP_POST, httpSeatConfig);
    server.on("/api/seat/action", HTTP_POST, httpSeatAction);
    server.on("/api/service-mode/stats",HTTP_GET,httpServiceSettingsStats);
    server.on("/api/service-mode/enter",HTTP_POST,httpServiceSettingsEnter);
    server.on("/api/service-mode/restore",HTTP_POST,httpServiceSettingsRestore);
    server.on("/api/smartshift/stats",HTTP_GET,httpGearShiftStatus);
    server.on("/api/smartshift/update",HTTP_POST,httpGearShiftConfig);
    server.on("/api/fsd/stats", HTTP_GET, httpFsdSettingsStats);
    server.on("/api/fsd/update", HTTP_POST, httpFsdSettingsUpdate);
    server.on("/api/snapshot", HTTP_GET, httpSnapshot);
    if (activeProfileNagSupported()) {
      server.on("/api/nag/config", HTTP_GET, httpNagConfig);
      server.on("/api/nag/stats", HTTP_GET, httpNagStats);
      server.on("/api/nag/mode", HTTP_POST, httpNagSetMode);
    server.on("/api/nag/h-variant", HTTP_POST, httpNagSetHumanVariant);
      server.on("/api/nag/update", HTTP_POST, httpNagUpdate);
      server.on("/api/nag/reset", HTTP_POST, httpNagReset);
    }
    server.on("/api/driver-monitoring/config", HTTP_GET,
              httpDriverMonitoringControlConfig);
    server.on("/api/driver-monitoring/config", HTTP_POST,
              httpDriverMonitoringControlUpdate);
    server.on("/api/continuous-ap/config", HTTP_GET, httpContinuousApControlConfig);
    server.on("/api/continuous-ap/config", HTTP_POST, httpContinuousApControlUpdate);
    server.on("/api/isa-suppression/config", HTTP_GET,
              httpIsaSuppressionControlConfig);
    server.on("/api/isa-suppression/config", HTTP_POST,
              httpIsaSuppressionControlUpdate);
    server.on("/api/summon/stats", HTTP_GET, httpSummonStats);
    server.on("/api/summon/tlssc-enable", HTTP_POST, httpSummonTlsscEnable);
    server.on("/api/summon/tlssc-disable", HTTP_POST, httpSummonTlsscDisable);
    server.on("/api/summon/tlssc-highway-gate", HTTP_POST, httpSummonTlsscHighwayGate);
    server.on("/api/summon/tlssc-noa-block", HTTP_POST, httpSummonTlsscNoaBlock);
    server.on("/api/summon-range/stats", HTTP_GET, httpSummonRangeStats);
    server.on("/api/summon-range/update", HTTP_POST, httpSummonRangeUpdate);
    server.on("/api/blinkA/stats", HTTP_GET, httpBlinkAStats);
    server.on("/api/blinkA/enable", HTTP_POST, httpBlinkAEnable);
    server.on("/api/blinkA/disable", HTTP_POST, httpBlinkADisable);
    server.on("/api/blinkA/delay", HTTP_POST, httpBlinkADelay);
    server.on("/api/blinkA/timing", HTTP_POST, httpBlinkATiming);
    server.on("/api/blinkA/tx-mode", HTTP_POST, httpBlinkATxMode);
    server.on("/api/lab/driver-window/stats", HTTP_GET, httpDriverWindowLabStats);
    server.on("/api/lab/driver-window/open", HTTP_POST, httpDriverWindowLabOpen);
    server.on("/api/lab/summon-heartbeat/stats", HTTP_GET,
              httpSummonHeartbeatOverrideStats);
    server.on("/api/lab/summon-heartbeat/update", HTTP_POST,
              httpSummonHeartbeatOverrideUpdate);
    server.on("/api/features/status", HTTP_GET, httpFeatureStatus);
    server.on("/api/features/lab", HTTP_POST, httpFeatureLab);
    server.on("/api/features/preheat", HTTP_POST, httpFeaturePreheat);
    server.on("/api/preheat/stats", HTTP_GET, httpPreheatStats);
    server.on("/api/preheat/set", HTTP_POST, httpPreheatSet);
    server.on("/api/features/door-cancel", HTTP_POST, httpFeatureDoorCancel);
    server.on("/api/features/ap-drive-profile", HTTP_POST, httpFeatureApDriveProfile);
    server.on("/api/features/s3xy", HTTP_POST, httpFeatureS3xy);
    server.on("/api/tlssc-nr/status", HTTP_GET, httpTlsscNrStatus);
    server.on("/api/tlssc-nr/set", HTTP_POST, httpTlsscNrSet);
    // 独立抓包（只读，绝不发帧）
    server.on("/api/capture/status", HTTP_GET, httpCapStatus);
    server.on("/api/capture/start", HTTP_POST, httpCapStart);
    server.on("/api/capture/stop", HTTP_POST, httpCapStop);
    server.on("/api/capture/clear", HTTP_POST, httpCapClear);
    server.on("/api/capture/frames", HTTP_GET, httpCapFrames);
    server.on("/api/capture/export.csv", HTTP_GET, httpCapCsv);
    server.on("/api/capture/export.bin", HTTP_GET, httpCapBin);
    server.on("/api/das/stats", HTTP_GET, httpDasTelemetryStats);
    server.on("/api/r79/stats", HTTP_GET, httpR79Stats);
    server.on("/api/r79/timing/status", HTTP_GET, httpP4R79TimingStatus);
    server.on("/api/r79/timing/start", HTTP_POST, httpP4R79TimingStart);
    server.on("/api/r79/timing/stop", HTTP_POST, httpP4R79TimingStop);
    server.on("/api/r79/timing/csv", HTTP_GET, httpP4R79TimingCsv);
    server.on("/api/r79/update", HTTP_POST, httpR79Update);
    server.on("/api/r79/ap-control/stats", HTTP_GET, httpR79ApControlStats);
    server.on("/api/r79/ap-control/update", HTTP_POST, httpR79ApControlUpdate);
    server.on("/api/nag/h-profile/stats", HTTP_GET, httpNagHumanProfileStats);
    server.on("/api/nag/h-profile/update", HTTP_POST, httpNagHumanProfileUpdate);
    server.on("/api/nag/h-profile/reset", HTTP_POST, httpNagHumanProfileReset);
    server.on("/api/ulc/stats", HTTP_GET, httpUlcStats);
    server.on("/api/ulc/update", HTTP_POST, httpUlcUpdate);
    server.on("/api/lab/auto-lane-change/stats", HTTP_GET, httpAutoLaneChangeLabStats);
    server.on("/api/lab/auto-lane-change/update", HTTP_POST, httpAutoLaneChangeLabUpdate);
    server.on("/api/vision-control/stats", HTTP_GET, httpVisionControlStats);
    server.on("/api/vision-control/update", HTTP_POST, httpVisionControlUpdate);
    server.on("/api/lab/vision-control/stats", HTTP_GET, httpVisionControlStats);
    server.on("/api/lab/vision-control/update", HTTP_POST, httpVisionControlUpdate);
    server.on("/api/country/stats", HTTP_GET, httpCountryOverrideStats);
    server.on("/api/country/update", HTTP_POST, httpCountryOverrideUpdate);
    server.on("/api/lab/country/stats", HTTP_GET, httpCountryOverrideStats);
    server.on("/api/lab/country/update", HTTP_POST, httpCountryOverrideUpdate);
    server.on("/api/researchcapture/stats", HTTP_GET, httpResearchCaptureStats);
    server.on("/api/researchcapture/start", HTTP_POST, httpResearchCaptureStart);
    server.on("/api/researchcapture/labels", HTTP_POST, httpResearchCaptureLabels);
    server.on("/api/researchcapture/config", HTTP_POST, httpResearchCaptureConfig);
    server.on("/api/researchcapture/mode", HTTP_POST, httpResearchCaptureMode);
    server.on("/api/researchcapture/reset", HTTP_POST, httpResearchCaptureReset);
    server.on("/api/researchcapture/log.csv", HTTP_GET, httpResearchCaptureCsv);
    server.on("/api/drivermonitor/stats", HTTP_GET, httpDriverMonitorStats);
    server.on("/api/drivermonitor/start", HTTP_POST, httpDriverMonitorStart);
    server.on("/api/drivermonitor/reset", HTTP_POST, httpDriverMonitorReset);
    server.on("/api/drivermonitor/log.csv", HTTP_GET, httpDriverMonitorCsv);
    server.on("/api/pedalmap/stats", HTTP_GET, httpPedalMapStats);
    server.on("/api/pedalmap/set", HTTP_POST, httpPedalMapSet);
    server.on("/api/system/stats", HTTP_GET, httpSystemStats);
    server.on("/api/system/heap", HTTP_GET, httpSystemHeap);
    server.on("/api/wifi/sleep", HTTP_GET, httpWifiSleepStats);
    server.on("/api/wifi/sleep", HTTP_POST, httpWifiSleepUpdate);
    server.on("/api/wiper", HTTP_GET, httpApWiperStats);
    server.on("/api/wiper", HTTP_POST, httpApWiperUpdate);
    server.on("/api/system/boot-capture.csv", HTTP_GET, httpBootCaptureCsv);
    server.on("/api/system/chip-temp", HTTP_GET, httpCompatChipTemp);
    server.on("/api/system/last-run", HTTP_GET, httpCompatLastRun);
    server.on("/api/system/reboot-record", HTTP_GET, httpCompatRebootRecord);
    server.on("/api/eap-nr/stats", HTTP_GET, httpCompatEapNr);
    server.on("/api/system/can-errors.json", HTTP_GET, httpCanErrorsJson);
    server.on("/api/system/cana-tx.csv", HTTP_GET, httpCanATxTraceCsv);
    server.on("/api/system/canb-tx.csv", HTTP_GET, httpCanBTxTraceCsv);
    server.on("/api/system/reset-stats", HTTP_POST, httpResetRuntimeStats);
    server.on("/api/system/reinit-can", HTTP_POST, httpCanHardReinit);
    server.on("/api/system/reset-settings", HTTP_POST, httpResetFirmwareSettings);
    server.on("/api/s3xy/stats", HTTP_GET, httpS3xyStats);
    server.on("/api/s3xy/bluetooth-enable", HTTP_POST, httpS3xyBluetoothEnable);
    server.on("/api/s3xy/bluetooth-disable", HTTP_POST, httpS3xyBluetoothDisable);
    server.on("/api/s3xy/reset-all", HTTP_POST, httpS3xyResetAllBluetooth);
    server.on("/api/s3xy/scan", HTTP_POST, httpS3xyScan);
    server.on("/api/s3xy/pair", HTTP_POST, httpS3xyPair);
    server.on("/api/s3xy/device/connect", HTTP_POST, httpS3xyDeviceConnect);
    server.on("/api/s3xy/device/disconnect", HTTP_POST, httpS3xyDeviceDisconnect);
    server.on("/api/s3xy/device/forget", HTTP_POST, httpS3xyDeviceForget);
    server.on("/api/s3xy/device/handshake", HTTP_POST, httpS3xyDeviceHandshake);
    server.on("/api/s3xy/device/rename", HTTP_POST, httpS3xyDeviceRename);
    server.on("/api/s3xy/device/action", HTTP_POST, httpS3xyDeviceAction);
    server.on("/api/s3xy/device/auto", HTTP_POST, httpS3xyDeviceAuto);
    server.on("/api/s3xy/auto-enable", HTTP_POST, httpS3xyAutoEnable);
    server.on("/api/s3xy/auto-disable", HTTP_POST, httpS3xyAutoDisable);
    server.on("/api/s3xy/clear", HTTP_POST, httpS3xyClear);
    server.on("/api/s3xy/log.csv", HTTP_GET, httpS3xyLogCsv);
  }
  if (!webWdgMutex) webWdgMutex = xSemaphoreCreateMutex();
  server.addMiddleware(webServerWatchdogMiddleware);
  const char *kHdrKeys[] = {"Host", "User-Agent", "If-None-Match"};
  server.collectHeaders(kHdrKeys, 3);
  server.onNotFound(httpCaptiveOrNotFound);
  server.begin();
  p4WebServicesStart();

  for (;;) {
    server.handleClient();
    webBeat++;
    vTaskDelay(1);
  }
}
