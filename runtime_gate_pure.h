#pragma once
#include <stdint.h>
#include "tesla_can_fields_pure.h"

// can a rx mode pure
static constexpr uint8_t CAN_A_RX_IMMEDIATE = 1u;
static constexpr uint8_t canARxReadBatchBudgetPure() {
  return CAN_A_RX_IMMEDIATE;
}

// runtime gate pure
// Host-testable AP state validity helpers. AP/NOA/manual state remains latched
// until the active topology receives a newer DAS_status frame or the relevant
// CAN recovery boundary invalidates that authorization.
static inline bool dasStateApActivePure(bool valid, uint8_t state4) {
  if (!valid) return false;
  return teslaApStateActivePure(state4);
}

static inline bool dasStateNoaPure(bool valid, uint8_t state4) {
  return valid && state4 == 5;
}

static inline bool dasStateAutosteerPure(bool valid, uint8_t state4) {
  return valid && state4 == 3;
}

static inline bool dasStateManualPure(bool valid, uint8_t state4) {
  if (!valid) return false;
  return state4 == 0 || state4 == 1 || state4 == 2 || state4 == 8 || state4 == 9 || state4 == 14;
}

enum NagSkipReasonPure : uint8_t {
  NAG_SKIP_NONE = 0,
  NAG_SKIP_DISABLED = 1,
  NAG_SKIP_BOOT_DELAY = 2,
  NAG_SKIP_WARMUP = 3,
  NAG_SKIP_SELF_FRAME = 4,
  NAG_SKIP_HANDS_ON = 5,
  NAG_SKIP_AP_INVALID = 6,
  NAG_SKIP_AP_INACTIVE = 7,
  NAG_SKIP_DECISION = 8,
  NAG_SKIP_STOPPED = 9,
  NAG_SKIP_SPEED_STALE = 10,
  NAG_SKIP_LANE_CHANGE = 11,
  NAG_SKIP_TURN_SIGNAL = 12,
  NAG_SKIP_AP_SETTLE = 13
};

static constexpr uint32_t NAG_LANE_CHANGE_SETTLE_MS_PURE = 1500u;
static constexpr uint32_t NAG_TURN_SIGNAL_SETTLE_MS_PURE = 1500u;
static constexpr uint32_t NAG_AP_SETTLE_MS_PURE = 2500u;

static inline bool nagAlcInProgressPure(bool alcValid, uint8_t alcState) {
  return alcValid && (alcState == 9u || alcState == 10u);
}

static inline bool nagLaneChangeBlocksPure(bool alcValid, uint8_t alcState,
                                           uint32_t alcLastActiveMs, uint32_t nowMs) {
  if (nagAlcInProgressPure(alcValid, alcState)) return true;
  if (alcLastActiveMs != 0u &&
      (uint32_t)(nowMs - alcLastActiveMs) < NAG_LANE_CHANGE_SETTLE_MS_PURE) {
    return true;
  }
  return false;
}

static inline bool nagTurnSignalBlocksPure(bool active, uint32_t lastActiveMs, uint32_t nowMs) {
  if (active) return true;
  if (lastActiveMs != 0u &&
      (uint32_t)(nowMs - lastActiveMs) < NAG_TURN_SIGNAL_SETTLE_MS_PURE) {
    return true;
  }
  return false;
}

static inline bool nagApSettleBlocksPure(uint32_t apEngagedMs, uint32_t nowMs) {
  if (apEngagedMs == 0u) return false;
  return (uint32_t)(nowMs - apEngagedMs) < NAG_AP_SETTLE_MS_PURE;
}

static inline NagSkipReasonPure nagEligibilityReasonPure(
    bool enabled, bool bootDelayPassed, bool canSeen, bool isOurs,
    uint8_t handsOnState, bool apStateValid, bool apActive, bool ignoreApState = false) {
  if (!enabled) return NAG_SKIP_DISABLED;
  if (!bootDelayPassed) return NAG_SKIP_BOOT_DELAY;
  if (!canSeen) return NAG_SKIP_WARMUP;
  if (isOurs) return NAG_SKIP_SELF_FRAME;
  if (handsOnState > 1) return NAG_SKIP_HANDS_ON;
  if (!ignoreApState && !apStateValid) return NAG_SKIP_AP_INVALID;
  if (!ignoreApState && !apActive) return NAG_SKIP_AP_INACTIVE;
  return NAG_SKIP_NONE;
}

// Mode H uses exact recent-TX payload matching because WAIT/REFRACTORY can
// preserve arbitrary OEM torque while forcing HO=1. A/B/C keep their proven
// torque-table self-frame heuristic.
static inline bool nagExactRecentTxEchoPure(bool exactEchoMode, bool lastTxValid,
                                             uint32_t ageMs, const uint8_t *rx,
                                             const uint8_t *tx, uint8_t dlc) {
  if (!exactEchoMode || !lastTxValid || !rx || !tx || dlc != 8 || ageMs > 20u) return false;
  for (uint8_t i = 0; i < 8; i++) {
    if (rx[i] != tx[i]) return false;
  }
  return true;
}

static inline uint32_t nagGapMaxUpdatePure(uint32_t previousTxMs, uint32_t nowMs,
                                           uint32_t currentMaxMs) {
  if (previousTxMs == 0) return currentMaxMs;
  const uint32_t gap = (uint32_t)(nowMs - previousTxMs);
  return gap > currentMaxMs ? gap : currentMaxMs;
}

// Tesla Party CAN 0x257 DI_vehicleSpeed: Intel bit 12, length 12,
// factor 0.08 km/h, offset -40 km/h. Raw 4095 is SNA.
static inline bool nagDecodePartySpeedRawPure(const uint8_t *data, uint8_t dlc, uint16_t &rawOut) {
  if (!data || dlc < 3) return false;
  const uint16_t raw = (uint16_t)(((uint16_t)(data[1] >> 4) & 0x0Fu) | ((uint16_t)data[2] << 4));
  if (raw == 0x0FFFu) return false;
  rawOut = raw;
  return true;
}

static inline int32_t nagPartySpeedKphX100Pure(uint16_t raw) {
  // (raw * 0.08 - 40.0) * 100 = raw * 8 - 4000.
  return (int32_t)raw * 8 - 4000;
}

static inline bool nagPauseAtZeroBlocksPure(bool optionEnabled, bool speedValid,
                                             bool speedFresh, uint16_t raw) {
  return optionEnabled && speedValid && speedFresh && raw == 500u;
}

enum NativeATxResultReason : uint8_t {
  NATIVE_A_TX_OK = 0,
  NATIVE_A_TX_INVALID_MSG = 1,
  NATIVE_A_TX_MUTEX_BUSY = 2,
  NATIVE_A_TX_NATIVE_A_NOT_READY = 3,
  NATIVE_A_TX_EPOCH_MISMATCH = 4,
  NATIVE_A_TX_FRESH_MASK = 5,
  NATIVE_A_TX_SEND_ERROR = 6
};

static inline NativeATxResultReason nativeATxResultReasonPure(
    bool msgValid, bool mutexAcquired, bool nativeAReady, uint32_t currentEpoch,
    uint8_t freshMask, uint32_t expectedEpoch, bool sendOk) {
  if (!msgValid) return NATIVE_A_TX_INVALID_MSG;
  if (!mutexAcquired) return NATIVE_A_TX_MUTEX_BUSY;
  if (!nativeAReady) return NATIVE_A_TX_NATIVE_A_NOT_READY;
  if (currentEpoch != expectedEpoch) return NATIVE_A_TX_EPOCH_MISMATCH;
  if (freshMask != 0x03u) return NATIVE_A_TX_FRESH_MASK;
  if (!sendOk) return NATIVE_A_TX_SEND_ERROR;
  return NATIVE_A_TX_OK;
}
