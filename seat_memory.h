#pragma once
#include "seat_memory_pure.h"
#ifdef ARDUINO
#include <Preferences.h>
#endif

// 副驾驶座椅记忆 / 便利进出运行时与 HTTP API
// - 使用 P4_BODY 总线（Model YL 下 P4_BODY 为只听模式，禁止发送并保持仅观测状态）
// - 发送前受 canTxBarrierMutex + P4_TLSSC_NR_PRIORITY_YIELD + canTxAdministrativeHold 约束

static portMUX_TYPE seatMemMux = portMUX_INITIALIZER_UNLOCKED;

struct SeatMemoryRuntime {
  uint32_t epoch = 0;

  // 配置（NVS "seatmem"）
  bool autoEnabled = false;
  bool returnUnoccupied = false;
  SeatAxesPure unoccupiedSlot = {};
  SeatAxesPure occupiedSlot = {};

  // 实时反馈（P4_BODY 0x4E3）
  SeatAxesPure currentPos = {};
  uint32_t posMs = 0;

  // 模板（P4_BODY 0x4F3）
  bool tmplValid = false;
  uint8_t tmplData[8] = {};
  uint8_t tmplDlc = 4;
  uint32_t tmplMs = 0;
  bool selfSent = false;
  uint32_t selfSentMs = 0;
  uint8_t selfLastData[8] = {};
  uint8_t selfLastDlc = 4;

  // 副驾占位与安全带（选项 B：两者同时满足才触发有人位）
  SeatRestraintPure restraint = {};
  bool triggerInit = false;
  bool prevBothReady = false;
  bool wasSeatedSession = false;
  uint32_t bothClearSinceMs = 0;
  bool unbuckleReturnedThisClear = true;

  // 运行动作状态机
  uint8_t action = SEAT_ACT_IDLE;
  uint8_t lastResult = SEAT_RES_NONE;
  uint16_t ticks = 0;
  uint32_t manualMask = 0;
  uint32_t manualExpireMs = 0;
  uint32_t lastStepMs = 0;
  bool stopFramePending = false;
  bool physicalYieldLatched = false;

  // 统计
  uint32_t txOk = 0;
  uint32_t txFail = 0;
  uint32_t physicalYieldCount = 0;
  uint32_t autoOccupiedTriggers = 0;
  uint32_t autoUnoccupiedTriggers = 0;
};

static SeatMemoryRuntime seatMemState;

static inline bool seatMemoryTxSupported() {
  return P4_LIGHTING_BODY_TX_SUPPORTED();
}

static inline void seatMemoryPackSlotWords(const SeatAxesPure &s, uint16_t words[5]) {
  words[0] = s.valid ? 1u : 0u;
  words[1] = s.track;
  words[2] = s.backrest;
  words[3] = s.lift;
  words[4] = s.tilt;
}

static inline void seatMemoryUnpackSlotWords(const uint16_t words[5], SeatAxesPure &s) {
  s = SeatAxesPure{};
  if (words[0] != 1u) return;
  if (words[1] < SEAT_AXIS_INVALID && words[2] < SEAT_AXIS_INVALID &&
      words[3] < SEAT_AXIS_INVALID && words[4] < SEAT_AXIS_INVALID) {
    s.track = words[1];
    s.backrest = words[2];
    s.lift = words[3];
    s.tilt = words[4];
    s.valid = true;
  }
}

static void seatMemoryLoad() {
  Preferences p;
  if (!p.begin("seatmem", true)) return;
  const bool autoOn = p.getBool("auto", false);
  const bool retUnocc = p.getBool("ret", false);
  uint16_t uWords[5] = {};
  uint16_t oWords[5] = {};
  const bool hasU = p.getBytesLength("unocc") == sizeof(uWords) &&
                    p.getBytes("unocc", uWords, sizeof(uWords)) == sizeof(uWords);
  const bool hasO = p.getBytesLength("occ") == sizeof(oWords) &&
                    p.getBytes("occ", oWords, sizeof(oWords)) == sizeof(oWords);
  p.end();

  portENTER_CRITICAL(&seatMemMux);
  seatMemState.autoEnabled = autoOn;
  seatMemState.returnUnoccupied = retUnocc;
  if (hasU) seatMemoryUnpackSlotWords(uWords, seatMemState.unoccupiedSlot);
  if (hasO) seatMemoryUnpackSlotWords(oWords, seatMemState.occupiedSlot);
  portEXIT_CRITICAL(&seatMemMux);
}

static bool seatMemoryPersistConfig(bool autoOn, bool retUnocc,
                                    const SeatAxesPure *newUnocc,
                                    const SeatAxesPure *newOcc) {
  Preferences p;
  if (!p.begin("seatmem", false)) return false;
  bool ok = (p.putBool("auto", autoOn) == 1) && (p.putBool("ret", retUnocc) == 1);
  if (ok && newUnocc != nullptr) {
    uint16_t w[5] = {};
    seatMemoryPackSlotWords(*newUnocc, w);
    ok = (p.putBytes("unocc", w, sizeof(w)) == sizeof(w));
  }
  if (ok && newOcc != nullptr) {
    uint16_t w[5] = {};
    seatMemoryPackSlotWords(*newOcc, w);
    ok = (p.putBytes("occ", w, sizeof(w)) == sizeof(w));
  }
  p.end();
  return ok;
}

static void seatMemoryObserve(uint8_t bus, uint32_t canId, uint8_t dlc,
                              const uint8_t *data, uint32_t nowMs) {
  if (bus != P4_BODY || data == nullptr || dlc > 8u || canId > 0x7FFu) return;
  const uint16_t id = (uint16_t)canId;
  if (id != SEAT_ID_STATUS_RIGHT && id != SEAT_ID_REQUEST_FRONT &&
      id != SEAT_ID_VCRIGHT_RESTRAINT && id != SEAT_ID_VCRIGHT_SWITCH &&
      id != SEAT_ID_VCFRONT_STATUS) {
    return;
  }
  const uint32_t stamp = nowMs ? nowMs : 1u;

  portENTER_CRITICAL(&seatMemMux);
  auto &s = seatMemState;

  if (id == SEAT_ID_STATUS_RIGHT) {
    SeatAxesPure pos = {};
    if (seatDecode4E3Pure(data, dlc, pos)) {
      s.currentPos = pos;
      s.posMs = stamp;
    }
    portEXIT_CRITICAL(&seatMemMux);
    return;
  }

  if (id == SEAT_ID_REQUEST_FRONT && dlc >= 3u) {
    const bool echo = s.selfSent && s.selfSentMs != 0u &&
                      (uint32_t)(stamp - s.selfSentMs) <= SEAT_SELF_ECHO_MS &&
                      dlc == s.selfLastDlc && memcmp(data, s.selfLastData, dlc) == 0;
    if (!echo) {
      s.tmplValid = true;
      s.tmplDlc = dlc;
      s.tmplMs = stamp;
      memset(s.tmplData, 0, sizeof(s.tmplData));
      memcpy(s.tmplData, data, dlc);

      if ((data[0] != 0u || data[1] != 0u || data[2] != 0u) && s.action != SEAT_ACT_IDLE) {
        s.action = SEAT_ACT_IDLE;
        s.manualMask = 0u;
        s.stopFramePending = false;
        s.lastResult = SEAT_RES_PHYSICAL_YIELD;
        s.physicalYieldLatched = true;
        s.physicalYieldCount++;
      }
    }
    portEXIT_CRITICAL(&seatMemMux);
    return;
  }

  if (id == SEAT_ID_VCRIGHT_SWITCH && seatPhysicalSwitch3C3ActivePure(data, dlc)) {
    if (s.action != SEAT_ACT_IDLE) {
      s.action = SEAT_ACT_IDLE;
      s.manualMask = 0u;
      s.stopFramePending = true;
      s.lastResult = SEAT_RES_PHYSICAL_YIELD;
      s.physicalYieldLatched = true;
      s.physicalYieldCount++;
    }
  }

  seatRestraintObservePure(s.restraint, id, data, dlc, stamp);
  portEXIT_CRITICAL(&seatMemMux);
}

static void seatMemoryService() {
  const uint32_t now = (uint32_t)millis();
  if (P4_TLSSC_NR_PRIORITY_YIELD(now)) return;
  if (!canTxBarrierMutex || xSemaphoreTake(canTxBarrierMutex, 0) != pdTRUE) return;

  const uint32_t epoch = canTxBarrierState.epoch;
  const bool transport = seatMemoryTxSupported() && !canTxAdministrativeHold &&
                         !canUsbPassive() && p4CanAllRunning() && epoch != 0u &&
                         (P4_BODY != p4CanBusB() || twaiNonSummonAdmissionOpen());
  portENTER_CRITICAL(&stateMux);
  const bool parked = gateParked;
  portEXIT_CRITICAL(&stateMux);

  CanFrame outFrame = {};
  outFrame.bus = P4_BODY;
  outFrame.can_id = SEAT_ID_REQUEST_FRONT;
  bool shouldSend = false;
  uint32_t sentMask = 0u;

  portENTER_CRITICAL(&seatMemMux);
  auto &s = seatMemState;
  if (s.epoch != epoch) {
    s.epoch = epoch;
    s.tmplValid = false;
    s.tmplMs = 0u;
    s.posMs = 0u;
    s.action = SEAT_ACT_IDLE;
    s.manualMask = 0u;
    s.stopFramePending = false;
    s.triggerInit = false;
    s.prevBothReady = false;
    s.restraint = SeatRestraintPure{};
  }

  bool restFresh = false, occupied = false, buckled = false;
  seatRestraintSnapshotPure(s.restraint, now, restFresh, occupied, buckled);
  const bool bothNow = restFresh && occupied && buckled;

  // 选项 B：仅在占位与安全带同时确认的上升沿触发移动到有人位
  if (transport && restFresh) {
    if (!s.triggerInit) {
      s.triggerInit = true;
      s.prevBothReady = bothNow;
      s.wasSeatedSession = bothNow;
      s.unbuckleReturnedThisClear = !bothNow;
      s.bothClearSinceMs = bothNow ? 0u : now;
    } else {
      if (bothNow && !s.prevBothReady) {
        s.wasSeatedSession = true;
        s.unbuckleReturnedThisClear = false;
        s.bothClearSinceMs = 0u;
        if (s.autoEnabled && s.occupiedSlot.valid && s.action != SEAT_ACT_MANUAL) {
          const bool posFresh = s.currentPos.valid && s.posMs != 0u &&
                                (uint32_t)(now - s.posMs) <= SEAT_POS_MAX_AGE_MS;
          if (posFresh &&
              seatClosedLoopMaskPure(s.currentPos, s.occupiedSlot, SEAT_RECALL_DEADBAND) == 0u) {
            s.lastResult = SEAT_RES_ALREADY_THERE;
          } else if (posFresh) {
            s.action = SEAT_ACT_RECALL_OCCUPIED;
            s.ticks = 0u;
            s.lastStepMs = 0u;
            s.stopFramePending = false;
            s.physicalYieldLatched = false;
            s.autoOccupiedTriggers++;
          }
        }
      } else if (!occupied && !buckled) {
        if (s.bothClearSinceMs == 0u) s.bothClearSinceMs = now;
        if (s.autoEnabled && s.returnUnoccupied && s.wasSeatedSession &&
            !s.unbuckleReturnedThisClear && parked && s.unoccupiedSlot.valid &&
            (uint32_t)(now - s.bothClearSinceMs) >= SEAT_UNOCCUPIED_SETTLE_MS &&
            s.action == SEAT_ACT_IDLE) {
          s.unbuckleReturnedThisClear = true;
          const bool posFresh = s.currentPos.valid && s.posMs != 0u &&
                                (uint32_t)(now - s.posMs) <= SEAT_POS_MAX_AGE_MS;
          if (posFresh &&
              seatClosedLoopMaskPure(s.currentPos, s.unoccupiedSlot, SEAT_RECALL_DEADBAND) == 0u) {
            s.lastResult = SEAT_RES_ALREADY_THERE;
          } else if (posFresh) {
            s.action = SEAT_ACT_RECALL_UNOCCUPIED;
            s.ticks = 0u;
            s.lastStepMs = 0u;
            s.stopFramePending = false;
            s.physicalYieldLatched = false;
            s.autoUnoccupiedTriggers++;
          }
        }
      } else {
        s.bothClearSinceMs = 0u;
      }
      s.prevBothReady = bothNow;
    }
  }

  const bool tmplFresh = s.tmplValid && s.tmplMs != 0u &&
                         (uint32_t)(now - s.tmplMs) <= SEAT_TEMPLATE_MAX_AGE_MS;
  const bool posFresh = s.currentPos.valid && s.posMs != 0u &&
                        (uint32_t)(now - s.posMs) <= SEAT_POS_MAX_AGE_MS;

  if (!transport || !tmplFresh) {
    if (s.action != SEAT_ACT_IDLE) {
      s.action = SEAT_ACT_IDLE;
      s.manualMask = 0u;
      s.stopFramePending = false;
      s.lastResult = SEAT_RES_CAN_UNAVAILABLE;
    }
  } else if (s.stopFramePending) {
    shouldSend = true;
    sentMask = 0u;
    s.stopFramePending = false;
    seatBuild4F3FramePure(s.tmplData, s.tmplDlc, 0u, outFrame.data, outFrame.can_dlc);
  } else if (s.action == SEAT_ACT_MANUAL) {
    if ((int32_t)(now - s.manualExpireMs) >= 0 || (s.manualMask & SEAT_R_ALL_ALLOWED) == 0u) {
      s.action = SEAT_ACT_IDLE;
      s.manualMask = 0u;
      shouldSend = true;
      sentMask = 0u;
      seatBuild4F3FramePure(s.tmplData, s.tmplDlc, 0u, outFrame.data, outFrame.can_dlc);
    } else if (s.lastStepMs == 0u || (uint32_t)(now - s.lastStepMs) >= SEAT_SERVICE_PERIOD_MS) {
      shouldSend = true;
      sentMask = s.manualMask & SEAT_R_ALL_ALLOWED;
      seatBuild4F3FramePure(s.tmplData, s.tmplDlc, sentMask, outFrame.data, outFrame.can_dlc);
      s.lastStepMs = now;
    }
  } else if (s.action == SEAT_ACT_RECALL_OCCUPIED || s.action == SEAT_ACT_RECALL_UNOCCUPIED) {
    const SeatAxesPure &target =
        (s.action == SEAT_ACT_RECALL_OCCUPIED) ? s.occupiedSlot : s.unoccupiedSlot;
    if (!target.valid || !posFresh) {
      s.action = SEAT_ACT_IDLE;
      shouldSend = true;
      sentMask = 0u;
      s.lastResult = SEAT_RES_CAN_UNAVAILABLE;
      seatBuild4F3FramePure(s.tmplData, s.tmplDlc, 0u, outFrame.data, outFrame.can_dlc);
    } else if (s.lastStepMs == 0u || (uint32_t)(now - s.lastStepMs) >= SEAT_SERVICE_PERIOD_MS) {
      s.lastStepMs = now;
      s.ticks++;
      if (s.ticks > SEAT_RECALL_MAX_TICKS) {
        s.action = SEAT_ACT_IDLE;
        shouldSend = true;
        sentMask = 0u;
        s.lastResult = SEAT_RES_TIMEOUT;
        seatBuild4F3FramePure(s.tmplData, s.tmplDlc, 0u, outFrame.data, outFrame.can_dlc);
      } else {
        const uint32_t moveMask = seatClosedLoopMaskPure(s.currentPos, target, SEAT_RECALL_DEADBAND);
        if (moveMask == 0u) {
          s.action = SEAT_ACT_IDLE;
          shouldSend = true;
          sentMask = 0u;
          s.lastResult = SEAT_RES_REACHED;
          seatBuild4F3FramePure(s.tmplData, s.tmplDlc, 0u, outFrame.data, outFrame.can_dlc);
        } else {
          shouldSend = true;
          sentMask = moveMask;
          seatBuild4F3FramePure(s.tmplData, s.tmplDlc, moveMask, outFrame.data, outFrame.can_dlc);
        }
      }
    }
  }
  portEXIT_CRITICAL(&seatMemMux);

  if (shouldSend) {
    (void)sentMask;
    const esp_err_t res = p4CanSendFrame(&outFrame);
    portENTER_CRITICAL(&seatMemMux);
    if (res == ESP_OK) {
      seatMemState.txOk++;
      seatMemState.selfSent = true;
      seatMemState.selfSentMs = now ? now : 1u;
      seatMemState.selfLastDlc = outFrame.can_dlc;
      memcpy(seatMemState.selfLastData, outFrame.data, outFrame.can_dlc);
    } else {
      seatMemState.txFail++;
    }
    portEXIT_CRITICAL(&seatMemMux);
  }
  xSemaphoreGive(canTxBarrierMutex);
}

static void seatMemoryTask(void *) {
  for (;;) {
    seatMemoryService();
    vTaskDelay(pdMS_TO_TICKS(15));
  }
}

#ifdef ARDUINO
static String seatAxesJson(const SeatAxesPure &a) {
  String j = "{";
  j += "\"valid\":"; j += a.valid ? "true" : "false";
  j += ",\"track\":"; j += String((unsigned)a.track);
  j += ",\"backrest\":"; j += String((unsigned)a.backrest);
  j += ",\"lift\":"; j += String((unsigned)a.lift);
  j += ",\"tilt\":"; j += String((unsigned)a.tilt);
  j += "}";
  return j;
}

static String seatMemoryStatusJson() {
  const uint32_t now = (uint32_t)millis();
  portENTER_CRITICAL(&seatMemMux);
  const auto s = seatMemState;
  portEXIT_CRITICAL(&seatMemMux);

  bool restFresh = false, occupied = false, buckled = false;
  seatRestraintSnapshotPure(s.restraint, now, restFresh, occupied, buckled);
  const bool posFresh = s.currentPos.valid && s.posMs != 0u &&
                        (uint32_t)(now - s.posMs) <= SEAT_POS_MAX_AGE_MS;
  const bool tmplFresh = s.tmplValid && s.tmplMs != 0u &&
                         (uint32_t)(now - s.tmplMs) <= SEAT_TEMPLATE_MAX_AGE_MS;

  String j = "{\"ok\":true";
  j += ",\"txSupported\":"; j += seatMemoryTxSupported() ? "true" : "false";
  j += ",\"autoEnabled\":"; j += s.autoEnabled ? "true" : "false";
  j += ",\"returnUnoccupied\":"; j += s.returnUnoccupied ? "true" : "false";
  j += ",\"posFresh\":"; j += posFresh ? "true" : "false";
  j += ",\"tmplFresh\":"; j += tmplFresh ? "true" : "false";
  j += ",\"restraintFresh\":"; j += restFresh ? "true" : "false";
  j += ",\"occupied\":"; j += occupied ? "true" : "false";
  j += ",\"buckled\":"; j += buckled ? "true" : "false";
  j += ",\"action\":"; j += String((unsigned)s.action);
  j += ",\"lastResult\":"; j += String((unsigned)s.lastResult);
  j += ",\"txOk\":"; j += (unsigned long)s.txOk;
  j += ",\"txFail\":"; j += (unsigned long)s.txFail;
  j += ",\"yieldCount\":"; j += (unsigned long)s.physicalYieldCount;
  j += ",\"occTriggers\":"; j += (unsigned long)s.autoOccupiedTriggers;
  j += ",\"unoccTriggers\":"; j += (unsigned long)s.autoUnoccupiedTriggers;
  j += ",\"current\":"; j += seatAxesJson(s.currentPos);
  j += ",\"unoccupiedSlot\":"; j += seatAxesJson(s.unoccupiedSlot);
  j += ",\"occupiedSlot\":"; j += seatAxesJson(s.occupiedSlot);
  j += "}";
  return j;
}

static void httpSeatMemoryStats() {
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", seatMemoryStatusJson());
}

static bool seatHttpBoolArg(const char *name, bool &out) {
  if (!server.hasArg(name)) return false;
  String v = server.arg(name);
  v.trim();
  if (v == "1" || v.equalsIgnoreCase("true") || v.equalsIgnoreCase("on")) {
    out = true;
    return true;
  }
  if (v == "0" || v.equalsIgnoreCase("false") || v.equalsIgnoreCase("off")) {
    out = false;
    return true;
  }
  return false;
}

static void httpSeatMemoryConfig() {
  bool nextAuto = seatMemState.autoEnabled;
  bool nextRet = seatMemState.returnUnoccupied;
  if (server.hasArg("autoEnabled")) {
    if (!seatHttpBoolArg("autoEnabled", nextAuto)) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid autoEnabled\"}");
      return;
    }
  }
  if (server.hasArg("returnUnoccupied")) {
    if (!seatHttpBoolArg("returnUnoccupied", nextRet)) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid returnUnoccupied\"}");
      return;
    }
  }
  if (!seatMemoryPersistConfig(nextAuto, nextRet, nullptr, nullptr)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"nvs-write\"}");
    return;
  }
  portENTER_CRITICAL(&seatMemMux);
  seatMemState.autoEnabled = nextAuto;
  seatMemState.returnUnoccupied = nextRet;
  portEXIT_CRITICAL(&seatMemMux);
  server.send(200, "application/json", seatMemoryStatusJson());
}

static void httpSeatMemoryAction() {
  if (!server.hasArg("action")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"missing action\"}");
    return;
  }
  const String act = server.arg("action");
  const uint32_t now = (uint32_t)millis();

  if (act == "save_unoccupied" || act == "save_occupied") {
    portENTER_CRITICAL(&seatMemMux);
    const SeatAxesPure cur = seatMemState.currentPos;
    const uint32_t posMs = seatMemState.posMs;
    const bool curAuto = seatMemState.autoEnabled;
    const bool curRet = seatMemState.returnUnoccupied;
    portEXIT_CRITICAL(&seatMemMux);
    if (!cur.valid || posMs == 0u || (uint32_t)(now - posMs) > SEAT_POS_MAX_AGE_MS) {
      server.send(409, "application/json", "{\"ok\":false,\"error\":\"seat-position-unavailable\"}");
      return;
    }
    const bool isOcc = (act == "save_occupied");
    if (!seatMemoryPersistConfig(curAuto, curRet, isOcc ? nullptr : &cur, isOcc ? &cur : nullptr)) {
      server.send(500, "application/json", "{\"ok\":false,\"error\":\"nvs-write\"}");
      return;
    }
    portENTER_CRITICAL(&seatMemMux);
    if (isOcc) seatMemState.occupiedSlot = cur;
    else seatMemState.unoccupiedSlot = cur;
    portEXIT_CRITICAL(&seatMemMux);
    server.send(200, "application/json", seatMemoryStatusJson());
    return;
  }

  if (!seatMemoryTxSupported()) {
    server.send(409, "application/json", "{\"ok\":false,\"error\":\"body-tx-unsupported\"}");
    return;
  }

  if (act == "recall_unoccupied" || act == "recall_occupied") {
    const bool isOcc = (act == "recall_occupied");
    portENTER_CRITICAL(&seatMemMux);
    const SeatAxesPure tgt = isOcc ? seatMemState.occupiedSlot : seatMemState.unoccupiedSlot;
    const SeatAxesPure cur = seatMemState.currentPos;
    const bool posFresh = cur.valid && seatMemState.posMs != 0u &&
                          (uint32_t)(now - seatMemState.posMs) <= SEAT_POS_MAX_AGE_MS;
    const bool tmplFresh = seatMemState.tmplValid && seatMemState.tmplMs != 0u &&
                           (uint32_t)(now - seatMemState.tmplMs) <= SEAT_TEMPLATE_MAX_AGE_MS;
    if (!tgt.valid || !posFresh || !tmplFresh) {
      portEXIT_CRITICAL(&seatMemMux);
      server.send(409, "application/json", "{\"ok\":false,\"error\":\"not-ready\"}");
      return;
    }
    if (seatClosedLoopMaskPure(cur, tgt, SEAT_RECALL_DEADBAND) == 0u) {
      seatMemState.action = SEAT_ACT_IDLE;
      seatMemState.lastResult = SEAT_RES_ALREADY_THERE;
    } else {
      seatMemState.action = isOcc ? SEAT_ACT_RECALL_OCCUPIED : SEAT_ACT_RECALL_UNOCCUPIED;
      seatMemState.ticks = 0u;
      seatMemState.lastStepMs = 0u;
      seatMemState.stopFramePending = false;
    }
    portEXIT_CRITICAL(&seatMemMux);
    server.send(200, "application/json", seatMemoryStatusJson());
    return;
  }

  if (act == "manual_start") {
    uint32_t mask = 0u;
    if (server.hasArg("mask")) {
      mask = (uint32_t)strtoul(server.arg("mask").c_str(), nullptr, 0);
    }
    // 手动调节一次只允许一个方向 bit
    if (mask == 0u || (mask & ~SEAT_R_ALL_ALLOWED) != 0u || (mask & (mask - 1u)) != 0u) {
      server.send(400, "application/json", "{\"ok\":false,\"error\":\"invalid mask\"}");
      return;
    }
    portENTER_CRITICAL(&seatMemMux);
    const bool tmplFresh = seatMemState.tmplValid && seatMemState.tmplMs != 0u &&
                           (uint32_t)(now - seatMemState.tmplMs) <= SEAT_TEMPLATE_MAX_AGE_MS;
    if (!tmplFresh) {
      portEXIT_CRITICAL(&seatMemMux);
      server.send(409, "application/json", "{\"ok\":false,\"error\":\"template-unavailable\"}");
      return;
    }
    seatMemState.action = SEAT_ACT_MANUAL;
    seatMemState.manualMask = mask;
    seatMemState.manualExpireMs = now + SEAT_MANUAL_LEASE_MS;
    seatMemState.lastStepMs = 0u;
    seatMemState.stopFramePending = false;
    portEXIT_CRITICAL(&seatMemMux);
    server.send(200, "application/json", seatMemoryStatusJson());
    return;
  }

  if (act == "manual_stop" || act == "cancel") {
    portENTER_CRITICAL(&seatMemMux);
    const bool wasActive = (seatMemState.action != SEAT_ACT_IDLE);
    seatMemState.action = SEAT_ACT_IDLE;
    seatMemState.manualMask = 0u;
    if (wasActive) {
      seatMemState.stopFramePending = true;
      seatMemState.lastResult = SEAT_RES_CANCELLED;
    }
    portEXIT_CRITICAL(&seatMemMux);
    server.send(200, "application/json", seatMemoryStatusJson());
    return;
  }

  server.send(400, "application/json", "{\"ok\":false,\"error\":\"unknown action\"}");
}
#endif
