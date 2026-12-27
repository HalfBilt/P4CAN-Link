#pragma once
// ═══════════════════════════════════════════════════════════════════════════
// P4CAN Link P 挡一键车身快捷控制（严格仅在 P 挡 + 静止时允许执行）
//
// 仅实现已由 Model3CAN.dbc 交叉验证的 0x273 (UI_vehicleControl, DLC 8) 信号：
//   - UI_mirrorFoldRequest : 24|2@1+ (d[3] bits 0..1)
//     0 = NONE, 1 = FOLD, 2 = UNFOLD, 3 = SNA
//
// 安全准则：
//   1) 照抄实车最新 0x273 模板，绝不改动 d[0]（原厂 0x81）或 d[2] bit7（后雾灯）；
//   2) 仅在 P 挡 (gateParked && 0x118 gear==1) 且车速 ≤ 0.5 km/h 时发送；
//   3) 3 帧短脉冲（间隔 80 ms）+ 1 帧释放 (req=0)，1.5 s 冷却，绝不持续占总线；
//   4) 遵循 0x331 优先级让行与 canTxBarrierMutex 非阻塞锁。
//
// 注：手套箱 / 前备箱 / 后备箱 / 充电口盖的 0x273 具体位定义尚未经过实车抓包确认，
// 暂不猜测写入，待抓包核实后再接入本模块。
// ═══════════════════════════════════════════════════════════════════════════

#include <Arduino.h>
#include <string.h>

#ifndef P4_TLSSC_NR_PRIORITY_YIELD
#define P4_TLSSC_NR_PRIORITY_YIELD(nowMs) (false)
#endif

namespace bodyquick {

static constexpr uint16_t ID_UI_VEHICLE_CONTROL = 0x273u;
static constexpr uint8_t  REQ_NONE   = 0u;
static constexpr uint8_t  REQ_FOLD   = 1u;
static constexpr uint8_t  REQ_UNFOLD = 2u;

static constexpr uint32_t TPL_MAX_AGE_MS  = 5000u;
static constexpr uint32_t PULSE_STEP_MS   = 80u;
static constexpr uint32_t COOLDOWN_MS     = 1500u;
static constexpr uint8_t  PULSE_FRAMES    = 3u;
static constexpr uint32_t GEAR_MAX_AGE_MS = 5000u;
static constexpr uint32_t SPD_MAX_AGE_MS  = 3000u;

struct Runtime {
  bool     tplValid = false;
  uint32_t tplMs    = 0;
  uint8_t  tpl[8]   = {};
  uint8_t  tplDlc   = 8;

  // 发送队列：activeReq=1/2 时发 PULSE_FRAMES 帧，然后发 1 帧 REQ_NONE 释放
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

static inline bool bodyQuickSafeNow(uint32_t now, const char **reasonOut = nullptr) {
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
  const bool tplFresh = bodyQuickRt.tplValid &&
                        bodyQuickRt.tplMs != 0u &&
                        (uint32_t)(now - bodyQuickRt.tplMs) <= bodyquick::TPL_MAX_AGE_MS;
  portEXIT_CRITICAL(&bodyQuickMux);
  if (!tplFresh) {
    if (reasonOut) *reasonOut = "no-0x273-template";
    return false;
  }
  return true;
}

static void bodyQuickObserve(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *d, uint32_t now) {
  if (bus != P4_BODY || id != bodyquick::ID_UI_VEHICLE_CONTROL || !d || dlc < 4u || dlc > 8u) return;
  portENTER_CRITICAL(&bodyQuickMux);
  // 不把我们刚发出的动作请求误存回原厂模板，避免污染释放帧
  if (bodyQuickRt.activeReq == 0u && !bodyQuickRt.releaseNeeded) {
    bodyQuickRt.tplValid = true;
    bodyQuickRt.tplMs    = now;
    bodyQuickRt.tplDlc   = dlc;
    memcpy(bodyQuickRt.tpl, d, dlc);
  } else if (bodyQuickRt.tplValid && (d[3] & 0x03u) == 0u) {
    bodyQuickRt.tplMs = now;
  }
  portEXIT_CRITICAL(&bodyQuickMux);
}

static bool bodyQuickTrigger(uint8_t req, const char **reasonOut = nullptr) {
  if (req != bodyquick::REQ_FOLD && req != bodyquick::REQ_UNFOLD) {
    if (reasonOut) *reasonOut = "bad-action";
    return false;
  }
  const uint32_t now = (uint32_t)millis();
  if (!bodyQuickSafeNow(now, reasonOut)) return false;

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

  uint8_t reqToSend = 0u;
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
  if (!bodyQuickRt.tplValid) {
    bodyQuickRt.activeReq = 0u;
    bodyQuickRt.framesLeft = 0u;
    bodyQuickRt.releaseNeeded = false;
    portEXIT_CRITICAL(&bodyQuickMux);
    return;
  }
  dlc = bodyQuickRt.tplDlc;
  memcpy(data, bodyQuickRt.tpl, dlc);
  if (bodyQuickRt.framesLeft > 0u) {
    reqToSend = bodyQuickRt.activeReq;
  } else {
    reqToSend = bodyquick::REQ_NONE;
    isRelease = true;
  }
  portEXIT_CRITICAL(&bodyQuickMux);

  // 如果中途挂离 P 挡或车速起来了，只放行释放帧，立即取消未发完的动作脉冲
  if (!isRelease) {
    const char *why = nullptr;
    if (!bodyQuickSafeNow(now, &why)) {
      portENTER_CRITICAL(&bodyQuickMux);
      bodyQuickRt.framesLeft = 0u;
      bodyQuickRt.activeReq = 0u;
      bodyQuickRt.releaseNeeded = false;
      portEXIT_CRITICAL(&bodyQuickMux);
      return;
    }
  }

  // 仅修改 d[3] bits 0..1 (UI_mirrorFoldRequest)，其余字节原样保留
  data[3] = (uint8_t)((data[3] & 0xFCu) | (reqToSend & 0x03u));

  struct CanFrame out = {};
  out.bus     = P4_BODY;
  out.can_id  = bodyquick::ID_UI_VEHICLE_CONTROL;
  out.can_dlc = dlc;
  memcpy(out.data, data, dlc);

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
  const bool ready = bodyQuickSafeNow(now, &why);
  portENTER_CRITICAL(&bodyQuickMux);
  const bool tplFresh = bodyQuickRt.tplValid && bodyQuickRt.tplMs != 0u &&
                        (uint32_t)(now - bodyQuickRt.tplMs) <= bodyquick::TPL_MAX_AGE_MS;
  const uint32_t txOk = bodyQuickRt.txOk;
  const uint32_t txFail = bodyQuickRt.txFail;
  const uint8_t lastAct = bodyQuickRt.lastAction;
  const bool busy = (bodyQuickRt.activeReq != 0u || bodyQuickRt.releaseNeeded);
  portEXIT_CRITICAL(&bodyQuickMux);

  String j;
  j.reserve(220);
  j += "{\"ok\":true,\"ready\":";
  j += ready ? "true" : "false";
  j += ",\"reason\":\"";
  j += ready ? "" : (why ? why : "unavailable");
  j += "\",\"tplFresh\":";
  j += tplFresh ? "true" : "false";
  j += ",\"busy\":";
  j += busy ? "true" : "false";
  j += ",\"lastAction\":\"";
  j += (lastAct == bodyquick::REQ_FOLD) ? "mirror_fold" :
       (lastAct == bodyquick::REQ_UNFOLD) ? "mirror_unfold" : "";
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
