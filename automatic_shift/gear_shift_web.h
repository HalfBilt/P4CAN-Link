#pragma once

#include <stdint.h>

#ifndef P4_GEAR_SHIFT_HOST_TEST
#include <Arduino.h>
#endif

#include "gear_shift_runtime.h"

namespace albert_gear_web {

static inline bool parseIntRangeArg(const char* name, int32_t minVal, int32_t maxVal,
                                    int32_t& outVal) {
  if (!server.hasArg(name)) return false;
  const String raw = server.arg(name);
  if (raw.length() == 0 || raw.length() > 11) return false;
  for (unsigned int i = 0; i < raw.length(); ++i) {
    const char ch = raw[i];
    if (i == 0 && (ch == '-' || ch == '+')) {
      if (raw.length() == 1) return false;
      continue;
    }
    if (ch < '0' || ch > '9') return false;
  }
  const long v = raw.toInt();
  if (v < minVal || v > maxVal) return false;
  outVal = static_cast<int32_t>(v);
  return true;
}

static inline const char* gearCodeText(albert_gear::GearCode g) {
  switch (g) {
    case albert_gear::GearCode::Park:
      return "P";
    case albert_gear::GearCode::Reverse:
      return "R";
    case albert_gear::GearCode::Neutral:
      return "N";
    case albert_gear::GearCode::Drive:
      return "D";
    default:
      return "-";
  }
}

static inline const char* targetText(albert_gear::Target t) {
  switch (t) {
    case albert_gear::Target::Park:
      return "P";
    case albert_gear::Target::Reverse:
      return "R";
    case albert_gear::Target::Drive:
      return "D";
    default:
      return "-";
  }
}

static inline String buildStatusJson() {
  albert_gear::Config cfg{};
  albert_gear::StatusSnapshot st{};
  bool nvsErr = false;
  uint32_t rev = 0;
  gearShiftSnapshot(cfg, st, nvsErr, rev);

  String json;
  json.reserve(2400);
  JsonWriterArduino jw(json);

  jw.boolean("ok", true);
  jw.boolean("enabled", cfg.enabled);
  jw.boolean("suspended", st.suspended);
  jw.boolean("topologySupported", st.topologySupported);
  jw.boolean("isYl", activeProfileIsYl());
  jw.boolean("nvsError", nvsErr);
  jw.u32("revision", rev);
  jw.u32("protocolMode", cfg.protocolMode);
  jw.u32("activeProtocol", st.activeProtocol);
  jw.u32("detectedHardwareGen", st.detectedHardwareGen);

  // Config keys
  jw.boolean("gearAutomationEnabled", cfg.enabled);
  jw.boolean("gearSeatbeltSafetyEnabled", cfg.seatbeltSafetyEnabled);
  jw.boolean("gearBrakeSafetyBypassEnabled", cfg.brakeSafetyBypassEnabled);
  jw.u32("gearShiftLimit", cfg.shiftLimitPerBrake);
  jw.u32("gearAutoShiftMaxSpeedKph", cfg.maxSpeedKph);
  jw.u32("gearCooldownMs", cfg.cooldownMs);

  jw.boolean("gearBrakeToggleEnabled", cfg.steeringEnabled);
  jw.boolean("gearParkSteeringEnabled", cfg.parkSteeringEnabled);
  jw.u32("gearParkSteeringThresholdDeciDeg", cfg.parkSteeringThresholdDeciDeg);
  jw.u32("gearDriveReverseSteeringThresholdDeciDeg", cfg.driveReverseSteeringThresholdDeciDeg);

  jw.boolean("gearScrollEnabled", cfg.scrollEnabled);
  jw.boolean("gearScrollBrakeAuthorizationEnabled", cfg.scrollBrakeAuthorizationEnabled);
  jw.u32("gearLeftPositiveAction", cfg.scrollLeftPositiveAction);
  jw.u32("gearLeftNegativeAction", cfg.scrollLeftNegativeAction);
  jw.u32("gearRightPositiveAction", cfg.scrollRightPositiveAction);
  jw.u32("gearRightNegativeAction", cfg.scrollRightNegativeAction);

  jw.boolean("bleObstacleFeatureEnabled", cfg.obstacleEnabled);
  jw.boolean("bleObstacleSteeringConfirmEnabled", cfg.obstacleSteeringConfirmEnabled);
  jw.u32("bleObstacleSteeringThresholdDeciDeg", cfg.obstacleSteeringThresholdDeciDeg);
  jw.u32("gearUssDistancePreset", cfg.uss.preset);
  jw.u32("gearUssSdiBlockMax", cfg.uss.sdiBlockMax);
  jw.u32("gearUssSdiCautionMax", cfg.uss.sdiCautionMax);
  jw.u32("gearUssMinValidSdi", cfg.uss.minValidSdi);
  jw.u32("gearUssRadarBlockMaxRaw", cfg.uss.radarBlockMaxRaw);

  // Live diagnostics
  jw.u32("currentGear", static_cast<uint32_t>(st.currentGear));
  jw.string("currentGearText", gearCodeText(st.currentGear));
  jw.boolean("gearValid", st.gearValid);
  jw.boolean("gearFresh", st.gearFresh);
  jw.i32("gearAgeMs", st.gearAgeMs);

  jw.i32("gearTemplate678AgeMs", st.template678AgeMs);
  jw.boolean("gearTemplate678Ready", st.template678Ready);
  jw.u32("gearValid678Count", st.valid678Count);
  jw.u32("gearTx678Count", st.tx678Count);
  jw.u32("gearEcho678Suppressed", st.echo678SuppressedCount);

  jw.i32("gearTemplate229AgeMs", st.template229AgeMs);
  jw.boolean("gearTemplate229Ready", st.template229Ready);
  jw.u32("gearValid229Count", st.valid229Count);
  jw.u32("gearTx229Count", st.tx229Count);
  jw.u32("gearEcho229Suppressed", st.echo229SuppressedCount);

  jw.boolean("gearBrakePhysical", st.brakePhysical);
  jw.boolean("gearBrakeSystem", st.brakeConfirmed);
  jw.boolean("gearBrakeConfirmed", st.brakeConfirmed);
  jw.u32("gearBrakeConfirmFrames", st.brakeConfirmFrames);
  jw.i32("gearBrakeAgeMs", st.brakeAgeMs);
  jw.u32("gearBrakeEpoch", st.brakeEpoch);
  jw.u32("gearShiftCountInBrake", st.shiftCountInBrake);

  jw.u32("driverSeatOccupancyRaw", st.driverOccupancyRaw);
  jw.u32("driverSeatBuckleRaw", st.driverBuckleRaw);
  jw.boolean("driverSeatStatusValid", st.seatbeltFrameValid);
  jw.i32("driverSeatStatusAgeMs", st.seatbeltAgeMs);
  jw.u32("driverSeatbeltConfirmFrames", st.seatbeltConfirmFrames);
  jw.boolean("driverSeatbeltConfirmed", st.seatbeltConfirmed);
  jw.boolean("driverSeatbeltFallback3A1", st.seatbeltUsingFallback3A1);

  jw.i32("gearActualSpeedCx100", st.actualSpeedCx100);
  jw.u32("gearUiSpeedRaw", st.uiSpeedRaw);
  jw.u32("gearSpeedGateIntegerKph", st.speedGateIntegerKph);
  jw.u32("gearSpeedGateConfirmFrames", st.speedGateConfirmFrames);
  jw.boolean("gearSpeedGateOpen", st.speedGateOpen);
  jw.i32("gearSpeedAgeMs", st.speedAgeMs);

  jw.boolean("apActive", st.apActive);
  jw.u32("apStateRaw", st.apStateRaw);

  jw.i32("gearSteeringAngleDeciDeg", st.steeringAngleDeciDeg);
  jw.i32("gearSteeringAngleAgeMs", st.steeringAgeMs);
  jw.boolean("gearSteeringValid", st.steeringValid);
  jw.i32("gearSteeringBaselineDeciDeg", st.steeringBaselineDeciDeg);
  jw.boolean("gearSteeringBaselineValid", st.steeringBaselineValid);
  jw.i32("gearSteeringDeltaDeciDeg", st.steeringDeltaDeciDeg);
  jw.i32("gearSteeringDirection", st.steeringDirection);
  jw.u32("gearSteeringMode", st.steeringMode);
  jw.boolean("gearSteeringArmed", st.steeringArmed);
  jw.boolean("gearSteeringConflict", st.steeringConflict);

  jw.i32("gearScrollLeftVal", st.scrollLeftVal);
  jw.i32("gearScrollRightVal", st.scrollRightVal);
  jw.boolean("gearScrollBrakeAuthorized", st.scrollBrakeAuthorized);
  jw.u32("gearScrollBrakeUsed", st.scrollBrakeUsedCount);

  jw.boolean("partyObstacleSourceReady", st.v13SourceReady);
  jw.boolean("partyObstaclePairFresh", st.v13PairFresh);
  jw.u32("partyObstacleSuggestedGear", static_cast<uint32_t>(st.v13SuggestedGear));
  jw.u32("partyObstacleTorqueDirection", st.v13TorqueDirection);
  jw.i32("partyObstacle255AgeMs", st.v13Msg255AgeMs);
  jw.i32("partyObstacle12BAgeMs", st.v13Msg12bAgeMs);
  jw.boolean("partyObstacle255DlcValid", st.v13Msg255DlcValid);
  jw.boolean("partyObstacle12BDlcValid", st.v13Msg12bDlcValid);
  jw.boolean("partyObstaclePaused", st.v13Paused);
  jw.u32("partyObstacleArrivalGeneration", st.v13ArrivalGen);
  jw.u32("partyObstacleBaselineGeneration", st.v13BaselineGen);

  jw.u32("v12FrontState", st.v12FrontState);
  jw.u32("v12RearState", st.v12RearState);
  jw.u32("v12FrontValidCount", st.v12FrontValidCount);
  jw.u32("v12RearValidCount", st.v12RearValidCount);
  jw.u32("v12FrontMinRaw", st.v12FrontMinRaw);
  jw.u32("v12RearMinRaw", st.v12RearMinRaw);
  jw.boolean("v12RadarValid", st.v12RadarValid);
  jw.boolean("v12RadarBlocked", st.v12RadarBlocked);
  jw.u32("v12RadarRaw", st.v12RadarRaw);
  jw.u32("v12SuggestedGear", static_cast<uint32_t>(st.v12SuggestedGear));
  jw.boolean("v12FaultActive", st.v12FaultActive);

  jw.u32("bleObstacleTarget", static_cast<uint32_t>(st.obstacleTarget));
  jw.string("bleObstacleTargetText", targetText(st.obstacleTarget));
  jw.u32("bleObstacleTriggerState", static_cast<uint32_t>(st.obstacleTriggerState));
  jw.u32("bleObstacleTriggerReject", static_cast<uint32_t>(st.obstacleTriggerReject));

  jw.u32("gearPendingTarget", static_cast<uint32_t>(st.pendingTarget));
  jw.string("gearPendingTargetText", targetText(st.pendingTarget));
  jw.u32("gearPendingSource", static_cast<uint32_t>(st.pendingSource));
  jw.boolean("gearSteeringAckPending", st.ackPending);
  jw.i32("gearSteeringAckRemainingMs", st.ackRemainingMs);
  jw.boolean("gearCooldownActive", st.cooldownActive);
  jw.i32("gearCooldownRemainingMs", st.cooldownRemainingMs);
  jw.u32("gearLastEvent", static_cast<uint32_t>(st.lastEvent));
  jw.u32("gearLastAction", static_cast<uint32_t>(st.lastAction));
  jw.string("gearLastActionText", targetText(st.lastAction));
  jw.u32("gearLastBlockReason", static_cast<uint32_t>(st.lastBlockReason));
  jw.u32("gearEventCount", st.eventCount);
  jw.u32("gearBlockedCount", st.blockedCount);
  jw.u32("gearRequestCount", st.requestCount);
  jw.u32("gearSuccessCount", st.successCount);
  jw.u32("gearFailureCount", st.failureCount);
  jw.u32("gearTimeoutCount", st.timeoutCount);

  jw.finish();
  return json;
}

}  // namespace albert_gear_web

static inline void httpGearShiftStatus() {
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", albert_gear_web::buildStatusJson());
}

static inline void httpGearShiftConfig() {
  server.sendHeader("Cache-Control", "no-store");
  if (vehicleProfileSetupMode || vehicleProfileNvsError) {
    server.send(409, "application/json",
                "{\"ok\":false,\"error\":\"setup-mode-or-nvs-error\"}");
    return;
  }

  albert_gear::Config next{};
  albert_gear::StatusSnapshot unusedStats{};
  bool unusedErr = false;
  uint32_t unusedRev = 0;
  gearShiftSnapshot(next, unusedStats, unusedErr, unusedRev);

  auto sendInvalid = [](const char* field) {
    String err = "{\"ok\":false,\"error\":\"invalid-";
    err += field;
    err += "\"}";
    server.send(400, "application/json", err);
  };

  if (server.hasArg("preset")) {
    const String p = server.arg("preset");
    if (p == "smooth") {
      albert_gear::applySmoothPreset(next);
    } else {
      sendInvalid("preset");
      return;
    }
  }

  // Booleans (accept either enabled or gearAutomationEnabled)
  if (server.hasArg("gearAutomationEnabled")) {
    if (!httpBoolArg("gearAutomationEnabled", next.enabled)) {
      sendInvalid("gearAutomationEnabled");
      return;
    }
  } else if (server.hasArg("enabled")) {
    if (!httpBoolArg("enabled", next.enabled)) {
      sendInvalid("enabled");
      return;
    }
  }

  struct BoolArg {
    const char* name;
    bool* target;
  } boolArgs[] = {
      {"gearSeatbeltSafetyEnabled", &next.seatbeltSafetyEnabled},
      {"gearBrakeSafetyBypassEnabled", &next.brakeSafetyBypassEnabled},
      {"gearBrakeToggleEnabled", &next.steeringEnabled},
      {"gearParkSteeringEnabled", &next.parkSteeringEnabled},
      {"gearScrollEnabled", &next.scrollEnabled},
      {"gearScrollBrakeAuthorizationEnabled", &next.scrollBrakeAuthorizationEnabled},
      {"bleObstacleFeatureEnabled", &next.obstacleEnabled},
      {"bleObstacleSteeringConfirmEnabled", &next.obstacleSteeringConfirmEnabled},
  };
  for (const auto& ba : boolArgs) {
    if (server.hasArg(ba.name) && !httpBoolArg(ba.name, *ba.target)) {
      sendInvalid(ba.name);
      return;
    }
  }

  int32_t v = 0;
  if (server.hasArg("protocolMode")) {
    if (!albert_gear_web::parseIntRangeArg("protocolMode", 0, 2, v)) {
      sendInvalid("protocolMode");
      return;
    }
    next.protocolMode = static_cast<uint8_t>(v);
  }
  if (server.hasArg("gearShiftLimit")) {
    if (!albert_gear_web::parseIntRangeArg("gearShiftLimit", 0, 255, v)) {
      sendInvalid("gearShiftLimit");
      return;
    }
    next.shiftLimitPerBrake = static_cast<uint8_t>(v);
  }
  if (server.hasArg("gearAutoShiftMaxSpeedKph")) {
    if (!albert_gear_web::parseIntRangeArg("gearAutoShiftMaxSpeedKph", 0, 8, v)) {
      sendInvalid("gearAutoShiftMaxSpeedKph");
      return;
    }
    next.maxSpeedKph = static_cast<uint8_t>(v);
  }
  if (server.hasArg("gearCooldownMs")) {
    if (!albert_gear_web::parseIntRangeArg("gearCooldownMs", 100, 5000, v)) {
      sendInvalid("gearCooldownMs");
      return;
    }
    next.cooldownMs = static_cast<uint16_t>(v);
  }
  if (server.hasArg("gearParkSteeringThresholdDeciDeg")) {
    if (!albert_gear_web::parseIntRangeArg("gearParkSteeringThresholdDeciDeg", 10, 3600, v)) {
      sendInvalid("gearParkSteeringThresholdDeciDeg");
      return;
    }
    next.parkSteeringThresholdDeciDeg = static_cast<uint16_t>(v);
  }
  if (server.hasArg("gearDriveReverseSteeringThresholdDeciDeg")) {
    if (!albert_gear_web::parseIntRangeArg("gearDriveReverseSteeringThresholdDeciDeg", 10, 3600,
                                           v)) {
      sendInvalid("gearDriveReverseSteeringThresholdDeciDeg");
      return;
    }
    next.driveReverseSteeringThresholdDeciDeg = static_cast<uint16_t>(v);
  }
  if (server.hasArg("bleObstacleSteeringThresholdDeciDeg")) {
    if (!albert_gear_web::parseIntRangeArg("bleObstacleSteeringThresholdDeciDeg", 10, 3600, v)) {
      sendInvalid("bleObstacleSteeringThresholdDeciDeg");
      return;
    }
    next.obstacleSteeringThresholdDeciDeg = static_cast<uint16_t>(v);
  }

  struct ScrollArg {
    const char* name;
    uint8_t* target;
  } scrollArgs[] = {
      {"gearLeftPositiveAction", &next.scrollLeftPositiveAction},
      {"gearLeftNegativeAction", &next.scrollLeftNegativeAction},
      {"gearRightPositiveAction", &next.scrollRightPositiveAction},
      {"gearRightNegativeAction", &next.scrollRightNegativeAction},
  };
  for (const auto& sa : scrollArgs) {
    if (server.hasArg(sa.name)) {
      if (!albert_gear_web::parseIntRangeArg(sa.name, 0, 4, v)) {
        sendInvalid(sa.name);
        return;
      }
      *sa.target = static_cast<uint8_t>(v);
    }
  }

  if (server.hasArg("gearUssDistancePreset")) {
    if (!albert_gear_web::parseIntRangeArg("gearUssDistancePreset", 0, 3, v)) {
      sendInvalid("gearUssDistancePreset");
      return;
    }
    albert_gear::applyUssPreset(next.uss, static_cast<uint8_t>(v));
  }
  const bool hasCustomUssField =
      server.hasArg("gearUssSdiBlockMax") || server.hasArg("gearUssSdiCautionMax") ||
      server.hasArg("gearUssMinValidSdi") || server.hasArg("gearUssRadarBlockMaxRaw");
  if (next.uss.preset == static_cast<uint8_t>(albert_gear::UssPreset::Custom) ||
      hasCustomUssField) {
    if (server.hasArg("gearUssSdiBlockMax")) {
      if (!albert_gear_web::parseIntRangeArg("gearUssSdiBlockMax", 0, 511, v)) {
        sendInvalid("gearUssSdiBlockMax");
        return;
      }
      next.uss.sdiBlockMax = static_cast<uint16_t>(v);
    }
    if (server.hasArg("gearUssSdiCautionMax")) {
      if (!albert_gear_web::parseIntRangeArg("gearUssSdiCautionMax", 0, 511, v)) {
        sendInvalid("gearUssSdiCautionMax");
        return;
      }
      next.uss.sdiCautionMax = static_cast<uint16_t>(v);
    }
    if (server.hasArg("gearUssMinValidSdi")) {
      if (!albert_gear_web::parseIntRangeArg("gearUssMinValidSdi", 0, 6, v)) {
        sendInvalid("gearUssMinValidSdi");
        return;
      }
      next.uss.minValidSdi = static_cast<uint8_t>(v);
    }
    if (server.hasArg("gearUssRadarBlockMaxRaw")) {
      if (!albert_gear_web::parseIntRangeArg("gearUssRadarBlockMaxRaw", 0, 255, v)) {
        sendInvalid("gearUssRadarBlockMaxRaw");
        return;
      }
      next.uss.radarBlockMaxRaw = static_cast<uint16_t>(v);
    }
    if (hasCustomUssField && !server.hasArg("gearUssDistancePreset")) {
      next.uss.preset = static_cast<uint8_t>(albert_gear::UssPreset::Custom);
    }
    if (next.uss.sdiCautionMax < next.uss.sdiBlockMax) {
      sendInvalid("gearUssSdiCautionMax");
      return;
    }
  }

  if (!gearShiftApplyAndSaveConfig(next)) {
    server.send(500, "application/json", "{\"ok\":false,\"error\":\"save-failed\"}");
    return;
  }

  server.send(200, "application/json", albert_gear_web::buildStatusJson());
}
