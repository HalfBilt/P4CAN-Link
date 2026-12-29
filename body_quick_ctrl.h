#pragma once
// ═══════════════════════════════════════════════════════════════════════════
// P4CAN Link P 挡一键车身快捷控制（严格仅在 P 挡 + 静止时允许执行）
//
// 仅实现已由 Model3CAN.dbc 与 2022 款 Model Y 实车抓包双次闭环验证的 BODY 信号：
//   1) 0x273 (UI_vehicleControl, BODY, DLC 8)
//      - UI_mirrorFoldRequest : 24|2@1+ (d[3] bits 0..1) -> 0=NONE, 1=FOLD, 2=UNFOLD
//      - Frunk open           : d[0] bit5 (mask 0x20)    -> 2026-12-28 实车抓包双次闭环确认
//   2) 0x3B3 (UI_vehicleControl2, BODY, DLC 8)
//      - Glovebox open        : d[0] bit0 (mask 0x01)    -> 2026-12-28 实车抓包双次闭环确认
//      - Trunk open/close     : d[0] bit1 (mask 0x02)    -> 2026-12-28 实车抓包开/关双向闭环确认
//
// 安全准则：
//   1) 照抄实车最新原厂 0x273 / 0x3B3 稳态模板，仅改写对应请求位，绝不改动其余字节；
//   2) 观测时自动跳过带请求位或本模块发送中的帧，绝不污染基准模板；
//   3) 仅在 P 挡 (gateParked && 0x118 gear==1) 且车速 ≤ 0.5 km/h 时发送；
//   4) 4 帧短脉冲（间隔 80 ms，约 320 ms）+ 1 帧释放 (req=0)，1.5 s 冷却，绝不持续占总线；
//   5) 遵循 0x331 优先级让行与 canTxBarrierMutex 非阻塞锁。
// ═══════════════════════════════════════════════════════════════════════════

#include <Arduino.h>
#include <string.h>

#ifndef P4_TLSSC_NR_PRIORITY_YIELD
#define P4_TLSSC_NR_PRIORITY_YIELD(nowMs) (false)
#endif

namespace bodyquick {

static constexpr uint16_t ID_UI_VEHICLE_CONTROL  = 0x273u;
static constexpr uint16_t ID_UI_VEHICLE_CONTROL2 = 0x3B3u;

static constexpr uint8_t  REQ_NONE          = 0u;
static constexpr uint8_t  REQ_FOLD          = 1u;  // 0x273 d[3] bits 0..1 = 1
static constexpr uint8_t  REQ_UNFOLD        = 2u;  // 0x273 d[3] bits 0..1 = 2
static constexpr uint8_t  REQ_FRUNK_OPEN    = 3u;  // 0x273 d[0] bit5 (0x20)
static constexpr uint8_t  REQ_GLOVEBOX_OPEN = 4u;  // 0x3B3 d[0] bit0 (0x01)
static constexpr uint8_t  REQ_TRUNK_TOGGLE  = 5u;  // 0x3B3 d[0] bit1 (0x02)

static constexpr uint32_t TPL_MAX_AGE_MS  = 5000u;
static constexpr uint32_t PULSE_STEP_MS   = 80u;
static constexpr uint32_t COOLDOWN_MS     = 1500u;
static constexpr uint8_t  PULSE_FRAMES    = 4u;
static constexpr uint32_t GEAR_MAX_AGE_MS = 5000u;
static constexpr uint32_t SPD_MAX_AGE_MS  = 3000u;

static inline bool isValidReq(uint8_t req) {
  return req >= REQ_FOLD && req <= REQ_TRUNK_TOGGLE;
}

static inline bool uses3b3(uint8_t req) {
  return req == REQ_GLOVEBOX_OPEN || req == REQ_TRUNK_TOGGLE;
}

static inline const char *actionName(uint8_t req) {
  switch (req) {
    case REQ_FOLD:          return "mirror_fold";
    case REQ_UNFOLD:        return "mirror_unfold";
    case REQ_FRUNK_OPEN:    return "frunk_open";
    case REQ_GLOVEBOX_OPEN: return "glovebox_open";
    case REQ_TRUNK_TOGGLE:  return "trunk_toggle";
    default:                return "";
  }
}

struct Runtime {
  // 0x273 (UI_vehicleControl) 稳态模板
  bool     tplValid = false;
  uint32_t tplMs    = 0;
  uint8_t  tpl[8]   = {};
  uint8_t  tplDlc   = 8;

  // 0x3B3 (UI_vehicleControl2) 稳态模板
  bool     tpl3b3Valid = false;
  uint32_t tpl3b3Ms    = 0;
  uint8_t  tpl3b3[8]   = {};
  uint8_t  tpl3b3Dlc   = 8;

  // 发送队列：activeReq != 0 时发 PULSE_FRAMES 帧，然后发 1 帧对应释放帧 (bit 归 0)
  uint8_t  activeReq     = 0;
  uint8_t  framesLeft    = 0;
  bool     releaseNeeded = false;
  uint32_t lastTxMs      = 0;
  uint32_t cooldownEndMs = 0;

  uint32_t txOk          = 0;
  uint32_t txFail        = 0;
  uint32_t lastActionMs  = 0;
  uint8_t  lastAction    = 0;
};

}  // namespace bodyquick

static portMUX_TYPE bodyQuickMux = portMUX_INITIALIZER_UNLOCKED;
static bodyquick::Runtime bodyQuickRt;

static inline bool bodyQuickSafeNow(uint32_t now, const char **reasonOut = nullptr, uint8_t req = 0u) {
  if (activeProfileIsYl()) {
    if (reasonOut) *reasonOut = "profile-unsupported";
    return false;
  }
  if (canUsbPassive() || canMaintenanceActive() || otaInProgress) {
    if (reasonOut) *reasonOut = "maintenance-active";
    return false;
  }
  if (!gateParked) {
    if (reasonOut) *reasonOut = "not-parked";
    return false;
  }
  bool gearOk = false, spdOk = false;
  uint8_t gear = 0;
  int16_t spdX10 = 0;
  portENTER_CRITICAL(&vtMux);
  gearOk = (vt.gearMs != 0u && (uint32_t)(now - vt.gearMs) <= bodyquick::GEAR_MAX_AGE_MS);
  gear   = vt.gearCode;
  spdOk  = (vt.speedMs != 0u && (uint32_t)(now - vt.speedMs) <= bodyquick::SPD_MAX_AGE_MS);
  spdX10 = vt.speedKmhX10;
  portEXIT_CRITICAL(&vtMux);
  if (gearOk && gear != 1u) {
    if (reasonOut) *reasonOut = "not-parked";
    return false;
  }
  if (spdOk && spdX10 > 5) {
    if (reasonOut) *reasonOut = "vehicle-moving";
    return false;
  }
  portENTER_CRITICAL(&bodyQuickMux);
  const bool tpl273Fresh = bodyQuickRt.tplValid &&
                           bodyQuickRt.tplMs != 0u &&
                           (uint32_t)(now - bodyQuickRt.tplMs) <= bodyquick::TPL_MAX_AGE_MS;
  const bool tpl3b3Fresh = bodyQuickRt.tpl3b3Valid &&
                           bodyQuickRt.tpl3b3Ms != 0u &&
                           (uint32_t)(now - bodyQuickRt.tpl3b3Ms) <= bodyquick::TPL_MAX_AGE_MS;
  portEXIT_CRITICAL(&bodyQuickMux);

  if (req == 0u) {
    if (!tpl273Fresh && !tpl3b3Fresh) {
      if (reasonOut) *reasonOut = "no-0x273-template";
      return false;
    }
  } else if (bodyquick::uses3b3(req)) {
    if (!tpl3b3Fresh) {
      if (reasonOut) *reasonOut = "no-0x3b3-template";
      return false;
    }
  } else {
    if (!tpl273Fresh) {
      if (reasonOut) *reasonOut = "no-0x273-template";
      return false;
    }
  }
  return true;
}

static void bodyQuickObserve(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *d, uint32_t now) {
  if (bus != P4_BODY || !d || dlc > 8u) return;

  if (id == bodyquick::ID_UI_VEHICLE_CONTROL && dlc >= 4u) {
    // 跳过带后视镜请求或前备箱请求位的瞬态帧，避免污染稳态模板
    const bool isIdleFrame = ((d[3] & 0x03u) == 0u) && ((d[0] & 0x20u) == 0u);
    if (!isIdleFrame) return;
    portENTER_CRITICAL(&bodyQuickMux);
    if (bodyQuickRt.activeReq == 0u && !bodyQuickRt.releaseNeeded) {
      bodyQuickRt.tplValid = true;
      bodyQuickRt.tplMs    = now;
      bodyQuickRt.tplDlc   = dlc;
      memcpy(bodyQuickRt.tpl, d, dlc);
    } else if (bodyQuickRt.tplValid) {
      bodyQuickRt.tplMs = now;
    }
    portEXIT_CRITICAL(&bodyQuickMux);
    return;
  }

  if (id == bodyquick::ID_UI_VEHICLE_CONTROL2 && dlc >= 1u) {
    // 跳过带手套箱(bit0)或后备箱(bit1)请求位的瞬态帧，避免污染稳态模板
    const bool isIdleFrame = ((d[0] & 0x03u) == 0u);
    if (!isIdleFrame) return;
    portENTER_CRITICAL(&bodyQuickMux);
    if (bodyQuickRt.activeReq == 0u && !bodyQuickRt.releaseNeeded) {
      bodyQuickRt.tpl3b3Valid = true;
      bodyQuickRt.tpl3b3Ms    = now;
      bodyQuickRt.tpl3b3Dlc   = dlc;
      memcpy(bodyQuickRt.tpl3b3, d, dlc);
    } else if (bodyQuickRt.tpl3b3Valid) {
      bodyQuickRt.tpl3b3Ms = now;
    }
    portEXIT_CRITICAL(&bodyQuickMux);
  }
}

static bool bodyQuickTrigger(uint8_t req, const char **reasonOut = nullptr) {
  if (!bodyquick::isValidReq(req)) {
    if (reasonOut) *reasonOut = "bad-action";
    return false;
  }
  const uint32_t now = (uint32_t)millis();
  if (!bodyQuickSafeNow(now, reasonOut, req)) return false;

  portENTER_CRITICAL(&bodyQuickMux);
  if (bodyQuickRt.activeReq != 0u || bodyQuickRt.releaseNeeded) {
    portEXIT_CRITICAL(&bodyQuickMux);
    if (reasonOut) *reasonOut = "busy";
    return false;
  }
  if (bodyQuickRt.cooldownEndMs != 0u && (int32_t)(now - bodyQuickRt.cooldownEndMs) < 0) {
    portEXIT_CRITICAL(&bodyQuickMux);
    if (reasonOut) *reasonOut = "cooldown";
    return false;
  }
  bodyQuickRt.activeReq     = req;
  bodyQuickRt.framesLeft    = bodyquick::PULSE_FRAMES;
  bodyQuickRt.releaseNeeded = true;
  bodyQuickRt.lastTxMs      = 0u;
  bodyQuickRt.lastAction    = req;
  bodyQuickRt.lastActionMs  = now;
  portEXIT_CRITICAL(&bodyQuickMux);
  return true;
}

static void bodyQuickTick(uint32_t now) {
  if (activeProfileIsYl()) return;
  if (P4_TLSSC_NR_PRIORITY_YIELD(now)) return;

  uint8_t activeAct = 0u;
  bool isRelease = false;
  uint8_t dlc = 8u;
  uint8_t data[8] = {};

  portENTER_CRITICAL(&bodyQuickMux);
  const bool pending = (bodyQuickRt.activeReq != 0u || bodyQuickRt.releaseNeeded);
  if (!pending) {
    portEXIT_CRITICAL(&bodyQuickMux);
    return;
  }
  if (bodyQuickRt.lastTxMs != 0u && (uint32_t)(now - bodyQuickRt.lastTxMs) < bodyquick::PULSE_STEP_MS) {
    portEXIT_CRITICAL(&bodyQuickMux);
    return;
  }
  activeAct = bodyQuickRt.activeReq;
  const bool use3b3 = bodyquick::uses3b3(activeAct);
  const bool tplOk = use3b3 ? bodyQuickRt.tpl3b3Valid : bodyQuickRt.tplValid;
  if (!tplOk || !bodyquick::isValidReq(activeAct)) {
    bodyQuickRt.activeReq = 0u;
    bodyQuickRt.framesLeft = 0u;
    bodyQuickRt.releaseNeeded = false;
    portEXIT_CRITICAL(&bodyQuickMux);
    return;
  }
  if (use3b3) {
    dlc = bodyQuickRt.tpl3b3Dlc;
    memcpy(data, bodyQuickRt.tpl3b3, dlc);
  } else {
    dlc = bodyQuickRt.tplDlc;
    memcpy(data, bodyQuickRt.tpl, dlc);
  }
  isRelease = (bodyQuickRt.framesLeft == 0u);
  portEXIT_CRITICAL(&bodyQuickMux);

  // 如果中途挂离 P 挡或车速起来了，只放行释放帧，立即取消未发完的动作脉冲
  if (!isRelease) {
    const char *why = nullptr;
    if (!bodyQuickSafeNow(now, &why, activeAct)) {
      portENTER_CRITICAL(&bodyQuickMux);
      bodyQuickRt.framesLeft = 0u;
      bodyQuickRt.activeReq = 0u;
      bodyQuickRt.releaseNeeded = false;
      portEXIT_CRITICAL(&bodyQuickMux);
      return;
    }
  }

  uint8_t stockTpl[8] = {};
  memcpy(stockTpl, data, dlc);

  // 仅修改目标控制位，其余字节原样保留原车模板
  switch (activeAct) {
    case bodyquick::REQ_FOLD:
    case bodyquick::REQ_UNFOLD: {
      const uint8_t val = isRelease ? 0u : (activeAct == bodyquick::REQ_FOLD ? 1u : 2u);
      data[3] = (uint8_t)((data[3] & 0xFCu) | (val & 0x03u));
      break;
    }
    case bodyquick::REQ_FRUNK_OPEN: {
      if (isRelease) data[0] = (uint8_t)(data[0] & (uint8_t)~0x20u);
      else           data[0] = (uint8_t)(data[0] | 0x20u);
      break;
    }
    case bodyquick::REQ_GLOVEBOX_OPEN: {
      if (isRelease) data[0] = (uint8_t)(data[0] & (uint8_t)~0x01u);
      else           data[0] = (uint8_t)(data[0] | 0x01u);
      break;
    }
    case bodyquick::REQ_TRUNK_TOGGLE: {
      if (isRelease) data[0] = (uint8_t)(data[0] & (uint8_t)~0x02u);
      else           data[0] = (uint8_t)(data[0] | 0x02u);
      break;
    }
    default:
      return;
  }

  struct CanFrame out = {};
  out.bus     = P4_BODY;
  out.can_id  = bodyquick::uses3b3(activeAct) ? bodyquick::ID_UI_VEHICLE_CONTROL2
                                              : bodyquick::ID_UI_VEHICLE_CONTROL;
  out.can_dlc = dlc;
  memcpy(out.data, data, dlc);
  (void)p4CanMaskAllowedBodyCtrl(out.can_id, stockTpl, out.data, out.can_dlc);

  if (canTxBarrierMutex != nullptr) {
    if (xSemaphoreTake(canTxBarrierMutex, 0) != pdTRUE) return;
  }
  const esp_err_t res = p4CanSendFrame(&out);
  if (canTxBarrierMutex != nullptr) {
    xSemaphoreGive(canTxBarrierMutex);
  }

  portENTER_CRITICAL(&bodyQuickMux);
  bodyQuickRt.lastTxMs = now;
  if (res == ESP_OK) {
    bodyQuickRt.txOk++;
    if (isRelease) {
      bodyQuickRt.activeReq = 0u;
      bodyQuickRt.releaseNeeded = false;
      bodyQuickRt.cooldownEndMs = now + bodyquick::COOLDOWN_MS;
    } else if (bodyQuickRt.framesLeft > 0u) {
      bodyQuickRt.framesLeft--;
    }
  } else {
    bodyQuickRt.txFail++;
    bodyQuickRt.activeReq = 0u;
    bodyQuickRt.framesLeft = 0u;
    bodyQuickRt.releaseNeeded = false;
  }
  portEXIT_CRITICAL(&bodyQuickMux);
}

static String bodyQuickStatsJson() {
  const uint32_t now = (uint32_t)millis();
  const char *why = nullptr;
  const bool ready = bodyQuickSafeNow(now, &why, 0u);
  portENTER_CRITICAL(&bodyQuickMux);
  const bool tplFresh = bodyQuickRt.tplValid && bodyQuickRt.tplMs != 0u &&
                        (uint32_t)(now - bodyQuickRt.tplMs) <= bodyquick::TPL_MAX_AGE_MS;
  const bool tpl3b3Fresh = bodyQuickRt.tpl3b3Valid && bodyQuickRt.tpl3b3Ms != 0u &&
                           (uint32_t)(now - bodyQuickRt.tpl3b3Ms) <= bodyquick::TPL_MAX_AGE_MS;
  const uint32_t txOk = bodyQuickRt.txOk;
  const uint32_t txFail = bodyQuickRt.txFail;
  const uint8_t lastAct = bodyQuickRt.lastAction;
  const bool busy = (bodyQuickRt.activeReq != 0u || bodyQuickRt.releaseNeeded);
  portEXIT_CRITICAL(&bodyQuickMux);

  String j;
  j.reserve(260);
  j += "{\"ok\":true,\"ready\":";
  j += ready ? "true" : "false";
  j += ",\"reason\":\"";
  j += ready ? "" : (why ? why : "unavailable");
  j += "\",\"tplFresh\":";
  j += tplFresh ? "true" : "false";
  j += ",\"tpl3b3Fresh\":";
  j += tpl3b3Fresh ? "true" : "false";
  j += ",\"busy\":";
  j += busy ? "true" : "false";
  j += ",\"lastAction\":\"";
  j += bodyquick::actionName(lastAct);
  j += "\",\"txOk\":";
  j += String((unsigned long)txOk);
  j += ",\"txFail\":";
  j += String((unsigned long)txFail);
  j += "}";
  return j;
}

static void httpBodyQuick() {
  if (server.method() == HTTP_GET && !server.hasArg("action")) {
    server.send(200, "application/json", bodyQuickStatsJson());
    return;
  }
  const String act = server.arg("action");
  uint8_t req = 0u;
  if (act == "mirror_fold" || act == "fold") {
    req = bodyquick::REQ_FOLD;
  } else if (act == "mirror_unfold" || act == "unfold") {
    req = bodyquick::REQ_UNFOLD;
  } else if (act == "frunk_open" || act == "frunk") {
    req = bodyquick::REQ_FRUNK_OPEN;
  } else if (act == "glovebox_open" || act == "glovebox") {
    req = bodyquick::REQ_GLOVEBOX_OPEN;
  } else if (act == "trunk_toggle" || act == "trunk") {
    req = bodyquick::REQ_TRUNK_TOGGLE;
  } else {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"bad-action\"}");
    return;
  }
  const char *why = nullptr;
  if (!bodyQuickTrigger(req, &why)) {
    String err = "{\"ok\":false,\"error\":\"";
    err += (why ? why : "rejected");
    err += "\"}";
    server.send(409, "application/json", err);
    return;
  }
  server.send(200, "application/json", bodyQuickStatsJson());
}
