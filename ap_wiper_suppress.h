#pragma once
// ─────────────────────────────────────────────────────────────
// P4CAN-Fusion — AP 自动雨刮抑制 (0x3E9 DAS_bodyControls)
//
//   - 复用 lighting_runtime.h 作为唯一 0x3E9 车身帧合成者，零总线冲突。
//   - 基于实车 DBC：0x3E9 (P4_BODY) byte0 bits 7..4 = DAS_wiperSpeed (0 = OFF)
//   - 监听 0x249 (SCCMLeftStalk) byte1 bits 7..6 = SCCM_washWipeButtonStatus：
//     检测到手动按压雨刮键 (1 或 2) 立即自动退让 20 秒，绝不抢方向盘手动控制。
// ─────────────────────────────────────────────────────────────

#include <Arduino.h>
#include <Preferences.h>
#include "tesla_can_fields_pure.h"
#include "auto_blinker_pure.h"

#define AP_WIPER_NS          "ultra"
#define AP_WIPER_KEY_ON      "apWiperOff"
#define AP_WIPER_KEY_ALWAYS  "wiperAll"

static portMUX_TYPE apWiperMux = portMUX_INITIALIZER_UNLOCKED;

static volatile bool     apWiperOffEnabled = false;
static volatile bool     apWiperAlways = false;   // false=仅 AP 激活时抑制，true=全程抑制
static volatile uint8_t  apWiperLastReq = 0;
static volatile uint32_t apWiperSuppressed = 0;
static volatile uint32_t apWiperManualPauseUntilMs = 0;

static void apWiperLoad() {
  Preferences p;
  if (!p.begin(AP_WIPER_NS, true)) return;
  const bool wOn = p.getBool(AP_WIPER_KEY_ON, false);
  const bool wAll = p.getBool(AP_WIPER_KEY_ALWAYS, false);
  p.end();
  portENTER_CRITICAL(&apWiperMux);
  apWiperOffEnabled = wOn;
  apWiperAlways = wAll;
  portEXIT_CRITICAL(&apWiperMux);
}

static bool apWiperSaveConfig(bool on, bool always) {
  UltraStorageGuard guard;
  if (!guard) return false;
  Preferences p;
  if (!p.begin(AP_WIPER_NS, false)) return false;
  const bool ok = p.putBool(AP_WIPER_KEY_ON, on) == sizeof(bool) &&
                  p.putBool(AP_WIPER_KEY_ALWAYS, always) == sizeof(bool);
  p.end();
  if (ok) {
    portENTER_CRITICAL(&apWiperMux);
    apWiperOffEnabled = on;
    apWiperAlways = always;
    portEXIT_CRITICAL(&apWiperMux);
  }
  return ok;
}

static void apWiperObserve(uint8_t bus, uint16_t id, const uint8_t *data, uint8_t dlc, uint32_t ms) {
  if (!data || bus != P4_BODY) return;

  // 0x249 ID249SCCMLeftStalk:
  //   SCCM_washWipeButtonStatus : 14|2@1+ = (data[1] >> 6) & 0x03 (1=轻按, 2=重按喷水)
  if (id == 0x249u && dlc == 4u) {
    const uint8_t ctr = data[1] & 0x0Fu;
    if (data[0] == leftStalkChecksumPure(data, ctr)) {
      const uint8_t washWipe = (uint8_t)((data[1] >> 6) & 0x03u);
      if (washWipe == 1u || washWipe == 2u) {
        portENTER_CRITICAL(&apWiperMux);
        uint32_t until = ms + 20000u;
        apWiperManualPauseUntilMs = until ? until : 1u;
        portEXIT_CRITICAL(&apWiperMux);
      }
    }
    return;
  }

  if (id == 0x3E9u && dlc == 8u && data[7] == teslaAdditiveChecksumPure(0x3E9u, data)) {
    portENTER_CRITICAL(&apWiperMux);
    apWiperLastReq = (uint8_t)(data[0] >> 4);
    portEXIT_CRITICAL(&apWiperMux);
  }
}

static bool apWiperRequested(uint32_t now) {
  portENTER_CRITICAL(&stateMux);
  const bool apOn = gateAPActive;
  portEXIT_CRITICAL(&stateMux);
  portENTER_CRITICAL(&apWiperMux);
  const bool requested = apWiperOffEnabled && (apWiperAlways || apOn) &&
      !(apWiperManualPauseUntilMs != 0u && (int32_t)(apWiperManualPauseUntilMs - now) > 0);
  portEXIT_CRITICAL(&apWiperMux);
  return requested;
}

static void apWiperSent() {
  portENTER_CRITICAL(&apWiperMux);
  ++apWiperSuppressed;
  portEXIT_CRITICAL(&apWiperMux);
}

static void apWiperResetForCanRecovery() {
  portENTER_CRITICAL(&apWiperMux);
  apWiperLastReq = 0;
  apWiperManualPauseUntilMs = 0;
  portEXIT_CRITICAL(&apWiperMux);
}

static String apWiperStatsJson() {
  const uint32_t now = (uint32_t)millis();
  portENTER_CRITICAL(&apWiperMux);
  const bool wOn = apWiperOffEnabled;
  const bool wAll = apWiperAlways;
  const uint8_t wReq = apWiperLastReq;
  const uint32_t wSup = apWiperSuppressed;
  const bool wPaused = (apWiperManualPauseUntilMs != 0u && (int32_t)(apWiperManualPauseUntilMs - now) > 0);
  portEXIT_CRITICAL(&apWiperMux);

  portENTER_CRITICAL(&stateMux);
  const bool apOn = gateAPActive;
  portEXIT_CRITICAL(&stateMux);

  String json;
  JsonWriterArduino jw(json);
  jw.boolean("ok", true);
  jw.boolean("enabled", wOn);
  jw.boolean("always", wAll);
  jw.u32("lastReq", wReq);
  jw.u32("suppressed", wSup);
  jw.boolean("manualPaused", wPaused);
  jw.boolean("apActive", apOn);
  jw.boolean("bodyTxSupported", !activeProfileIsYl());
  jw.finish();
  return json;
}
