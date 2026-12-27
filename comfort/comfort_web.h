#pragma once

static const char *comfortDryReasonName(uint8_t reason) {
  switch (reason) {
    case COMFORT_DRY_REASON_RUNNING: return "running";
    case COMFORT_DRY_REASON_DONE: return "done";
    case COMFORT_DRY_REASON_STOP_USER: return "user-stop";
    case COMFORT_DRY_REASON_STOP_DOOR: return "door-open";
    case COMFORT_DRY_REASON_STOP_GEAR: return "gear-moved";
    case COMFORT_DRY_REASON_STOP_HVAC: return "hvac-on";
    case COMFORT_DRY_REASON_STOP_TRANSPORT: return "tx-gated";
    case COMFORT_DRY_REASON_STOP_TEMPLATE: return "template-lost";
    case COMFORT_DRY_REASON_BLOCK_PARK: return "park-required";
    case COMFORT_DRY_REASON_BLOCK_TEMPLATE: return "hvac-can-absent";
    case COMFORT_DRY_REASON_BLOCK_TRANSPORT: return "body-tx-unsupported";
    case COMFORT_DRY_REASON_BLOCK_LOW_SOC: return "low-soc";
    default: return "idle";
  }
}

static String comfortStatsJson() {
  const uint32_t now = (uint32_t)millis();
  bool beltEnabled = false, dryEnabled = false;
  uint8_t beltMask = 0u, dryMinutes = 5u, dryBlower = COMFORT_DRY_BLOWER_DEFAULT;
  bool tpl[CS_COUNT] = {};
  bool hvacTplCached = false;
  uint32_t rx[CS_COUNT] = {}, txOk[CS_COUNT] = {}, txFail[CS_COUNT] = {};
  uint8_t phase = 0u, reason = 0u;
  uint32_t remainingSec = 0u, doneCount = 0u, abortCount = 0u;
  bool acWet = false, parked = false, doorsClosed = false, driverAway = false;
  bool acRunning = false, transportOk = false, acFbSeen = false;
  uint8_t seed3A1 = 0u;
  bool seed3A1Valid = false;

  portENTER_CRITICAL(&comfortMux);
  beltEnabled = comfortBeltEnabled;
  beltMask = comfortBeltMask;
  dryEnabled = comfortAcDryEnabled;
  dryMinutes = comfortAcDryMinutes;
  dryBlower = comfortAcDryBlower;
  for (uint8_t i = 0u; i < CS_COUNT; ++i) {
    const ComfortSlot &s = comfortSlots[i];
    tpl[i] = s.seen && s.ms != 0u && (uint32_t)(now - s.ms) <= COMFORT_HVAC_MAX_AGE_MS;
    rx[i] = s.rxCount;
    txOk[i] = s.txOk;
    txFail[i] = s.txFail;
  }
  hvacTplCached = tpl[CS_HVAC_REQ] ||
                  (comfortHvacTplValid && comfortHvacTplMs != 0u &&
                   (uint32_t)(now - comfortHvacTplMs) <= COMFORT_HVAC_TPL_CACHE_MS);
  phase = comfortDryPhase;
  reason = comfortDryReason;
  doneCount = comfortDryDoneCount;
  abortCount = comfortDryAbortCount;
  if (phase == COMFORT_DRY_PHASE_RUNNING && (int32_t)(comfortDryEndMs - now) > 0) {
    remainingSec = ((uint32_t)(comfortDryEndMs - now) + 999u) / 1000u;
  }
  acWet = comfortAcWet;
  parked = comfortParkedNow;
  doorsClosed = comfortDoorsClosedNow;
  driverAway = comfortDriverAwayNow;
  acRunning = comfortAcRunningNow;
  transportOk = comfortTransportNow;
  acFbSeen = comfortAcFbSeenNow;
  seed3A1 = comfortSeed3A1;
  seed3A1Valid = comfortSeed3A1Valid;
  portEXIT_CRITICAL(&comfortMux);

  const bool bodyTx = P4_COMFORT_BODY_TX_SUPPORTED();
  String json;
  JsonWriterArduino jw(json);
  jw.boolean("ok", true);
  jw.boolean("bodyTxSupported", bodyTx);
  jw.boolean("beltEnabled", beltEnabled);
  jw.u32("beltMask", beltMask);
  jw.boolean("beltActive", beltEnabled && beltMask != 0u && bodyTx);
  jw.boolean("tpl3C2", tpl[CS_SW_L]);
  jw.boolean("tpl3C3", tpl[CS_SW_R]);
  jw.boolean("tpl31A", tpl[CS_RESTR]);
  jw.boolean("tpl3A1", tpl[CS_FRONT]);
  jw.u32("rx3C2", rx[CS_SW_L]);
  jw.u32("rx3C3", rx[CS_SW_R]);
  jw.u32("rx31A", rx[CS_RESTR]);
  jw.u32("rx3A1", rx[CS_FRONT]);
  jw.u32("beltTxOk", txOk[CS_SW_L] + txOk[CS_SW_R] + txOk[CS_RESTR] + txOk[CS_FRONT]);
  jw.u32("beltTxFail", txFail[CS_SW_L] + txFail[CS_SW_R] + txFail[CS_RESTR] + txFail[CS_FRONT]);
  jw.boolean("acDryEnabled", dryEnabled);
  jw.u32("acDryMinutes", dryMinutes);
  jw.u32("acDryBlower", dryBlower);
  jw.boolean("acDryActive", phase == COMFORT_DRY_PHASE_RUNNING);
  jw.u32("acDryPhase", phase);
  jw.u32("acDryReasonCode", reason);
  jw.string("acDryReason", comfortDryReasonName(reason));
  jw.u32("acDryRemainingSec", remainingSec);
  jw.boolean("hvacTemplateReady", hvacTplCached);
  jw.boolean("hvacTemplateLive", tpl[CS_HVAC_REQ]);
  jw.boolean("acStatusSeen", acFbSeen);
  jw.boolean("acRunning", acRunning);
  jw.boolean("acWet", acWet);
  jw.boolean("parked", parked);
  jw.boolean("doorsClosed", doorsClosed);
  jw.boolean("driverAway", driverAway);
  jw.boolean("txTransport", transportOk);
  jw.u32("rx2F3", rx[CS_HVAC_REQ]);
  jw.u32("rx243", rx[CS_HVAC_STATUS]);
  jw.u32("dryTxOk", txOk[CS_HVAC_REQ]);
  jw.u32("dryTxFail", txFail[CS_HVAC_REQ]);
  jw.u32("dryDoneCount", doneCount);
  jw.u32("dryAbortCount", abortCount);
  jw.boolean("seed3A1Valid", seed3A1Valid);
  jw.u32("seed3A1", seed3A1);
  jw.finish();
  return json;
}

static void httpComfortStats() {
  server.send(200, "application/json", comfortStatsJson());
}

static void httpComfortUpdate() {
  portENTER_CRITICAL(&comfortMux);
  bool beltEnabled = comfortBeltEnabled;
  uint8_t beltMask = comfortBeltMask;
  bool dryEnabled = comfortAcDryEnabled;
  uint8_t dryMinutes = comfortAcDryMinutes;
  uint8_t dryBlower = comfortAcDryBlower;
  portEXIT_CRITICAL(&comfortMux);

  const bool hasBeltEnabled = server.hasArg("beltEnabled");
  const bool hasBeltMask = server.hasArg("beltMask");
  const bool hasDryEnabled = server.hasArg("acDryEnabled");
  const bool hasDryMinutes = server.hasArg("acDryMinutes");
  const bool hasDryBlower = server.hasArg("acDryBlower");
  const bool hasDryNow = server.hasArg("acDryNow");
  if (!hasBeltEnabled && !hasBeltMask && !hasDryEnabled && !hasDryMinutes && !hasDryBlower && !hasDryNow) {
    server.send(400, "application/json", "{\"error\":\"no-setting\"}");
    return;
  }
  if (hasBeltEnabled && !httpBoolArg("beltEnabled", beltEnabled)) {
    server.send(400, "application/json", "{\"error\":\"invalid-belt-enabled\"}");
    return;
  }
  if (hasBeltMask) {
    uint16_t v = 0u;
    if (!httpDecimalU16InRange(server.arg("beltMask"), 0u, COMFORT_SEAT_MASK_ALL, v)) {
      server.send(400, "application/json", "{\"error\":\"invalid-belt-mask\"}");
      return;
    }
    beltMask = (uint8_t)v;
  }
  // 开启总开关时若未勾选任何座位，默认勾选全部 5 座，避免打开后无实际生效座位
  if (hasBeltEnabled && beltEnabled && !hasBeltMask && beltMask == 0u) {
    beltMask = COMFORT_SEAT_MASK_ALL;
  }
  if (hasDryEnabled && !httpBoolArg("acDryEnabled", dryEnabled)) {
    server.send(400, "application/json", "{\"error\":\"invalid-ac-dry-enabled\"}");
    return;
  }
  if (hasDryMinutes) {
    uint16_t v = 0u;
    if (!httpDecimalU16InRange(server.arg("acDryMinutes"), 1u, 15u, v)) {
      server.send(400, "application/json", "{\"error\":\"invalid-ac-dry-minutes\"}");
      return;
    }
    dryMinutes = (uint8_t)v;
  }
  if (hasDryBlower) {
    uint16_t v = 0u;
    if (!httpDecimalU16InRange(server.arg("acDryBlower"), 1u, 7u, v)) {
      server.send(400, "application/json", "{\"error\":\"invalid-ac-dry-blower\"}");
      return;
    }
    dryBlower = (uint8_t)v;
  }
  bool dryNow = false;
  if (hasDryNow && !httpBoolArg("acDryNow", dryNow)) {
    server.send(400, "application/json", "{\"error\":\"invalid-ac-dry-now\"}");
    return;
  }
  const bool enabling = (hasBeltEnabled && beltEnabled) ||
                        (hasBeltMask && beltMask != 0u && beltEnabled) ||
                        (hasDryEnabled && dryEnabled) || (hasDryNow && dryNow);
  if (enabling && !P4_COMFORT_BODY_TX_SUPPORTED()) {
    server.send(409, "application/json", "{\"error\":\"body-tx-unsupported\"}");
    return;
  }
  if (hasBeltEnabled || hasBeltMask || hasDryEnabled || hasDryMinutes || hasDryBlower) {
    if (!comfortConfigSave(beltEnabled, beltMask, dryEnabled, dryMinutes, dryBlower)) {
      server.send(503, "application/json", "{\"error\":\"save-failed-or-busy\"}");
      return;
    }
  }
  if (hasDryNow) {
    if (dryNow) comfortRequestDryStart();
    else comfortRequestDryStop();
  }
  if (server.hasArg("fast")) server.send(200, "application/json", "{\"ok\":true}");
  else httpComfortStats();
}
