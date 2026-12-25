#pragma once

#include <stdint.h>
#include <string.h>

#include "gear_shift_pure.h"

#ifndef P4_GEAR_SHIFT_HOST_TEST
#include <Arduino.h>
#include <Preferences.h>
#include <esp_err.h>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include "../can_error_diag_macros.h"
#include "../nvs_checked.h"
#include "../p4_can.h"
#include "../vehicle_profile.h"
#endif

#ifdef P4_GEAR_SHIFT_HOST_TEST
extern SemaphoreHandle_t canTxBarrierMutex;
extern volatile bool canSubsystemBusy;
extern volatile bool canTxAdministrativeHold;
extern bool canUsbPassive();
extern bool canUsbTxHeld();
extern bool activeProfileIsYl();
extern bool activeCanAIsBody();
extern bool activeCanBIsChassis();
extern volatile bool vehicleProfileSetupMode;
extern volatile bool vehicleProfileNvsError;
extern volatile bool p4CanOnline[P4_CAN_COUNT];
extern bool p4CanAllRunning();
extern esp_err_t p4CanSendFrame(const CanFrame* in);
extern void restartP4CanSafely();
#endif

namespace albert_gear_rt {

static portMUX_TYPE gGearMux = portMUX_INITIALIZER_UNLOCKED;
static albert_gear::AlbertGearController gController;
static bool gNvsError = false;
static uint32_t gConfigRevision = 1;

static inline bool gearTopologySupported() {
  return (activeCanAIsBody() && activeCanBIsChassis()) || activeProfileIsYl();
}

static inline bool gearCanSuspendedLocked() {
  return canSubsystemBusy || canTxAdministrativeHold || canUsbPassive() || canUsbTxHeld() ||
         !p4CanAllRunning() || vehicleProfileSetupMode || vehicleProfileNvsError;
}

static inline bool persistConfigToNvs(const albert_gear::Config& cfg) {
  uint8_t blob[sizeof(albert_gear::ConfigBlobV3)]{};
  const size_t len = albert_gear::encodeConfigBlob(cfg, blob, sizeof(blob));
  if (len == 0) return false;

  Preferences prefs;
  if (!prefs.begin("features", false)) {
    gNvsError = true;
    return false;
  }
  const size_t written = prefs.putBytes("autoShiftCfg", blob, len);
  prefs.end();
  if (written != len) {
    gNvsError = true;
    return false;
  }

  // Verify read-back through CheckedPreferences when available
#ifdef P4_CAN_DIAG_NVS_WRITE
  CheckedPreferences verify;
  if (!verify.begin("features", true)) {
    gNvsError = true;
    return false;
  }
  uint8_t checkBuf[sizeof(albert_gear::ConfigBlobV3)]{};
  const size_t gotLen = verify.getBytes("autoShiftCfg", checkBuf, sizeof(checkBuf));
  const bool verifyOk = verify.ok() && gotLen == len && memcmp(checkBuf, blob, len) == 0;
  verify.end();
  if (!verifyOk) {
    gNvsError = true;
    return false;
  }
#endif
  gNvsError = false;
  return true;
}

}  // namespace albert_gear_rt

static inline void gearShiftConfigLoad() {
  albert_gear::Config loaded{};
  bool haveStored = false;

  CheckedPreferences prefs;
  if (prefs.begin("features", true)) {
    const size_t blobLen = prefs.getBytesLength("autoShiftCfg");
    if (blobLen == sizeof(albert_gear::ConfigBlobV3)) {
      uint8_t buf[sizeof(albert_gear::ConfigBlobV3)]{};
      if (prefs.getBytes("autoShiftCfg", buf, sizeof(buf)) == sizeof(buf) &&
          albert_gear::decodeConfigBlob(buf, sizeof(buf), loaded)) {
        haveStored = true;
      }
    }
    albert_gear_rt::gNvsError = !prefs.ok();
    prefs.end();
  } else {
    albert_gear_rt::gNvsError = true;
  }

  if (!haveStored) {
    loaded = albert_gear::Config{};
    albert_gear::sanitizeConfig(loaded);
  }

  portENTER_CRITICAL(&albert_gear_rt::gGearMux);
  albert_gear_rt::gController.setConfig(loaded);
  albert_gear_rt::gController.setEnvironment(albert_gear_rt::gearTopologySupported(), false);
  portEXIT_CRITICAL(&albert_gear_rt::gGearMux);
}

// Note: can_runtime.h calls gearShiftInvalidateInputs() while ALREADY holding canTxBarrierMutex.
// Never acquire canTxBarrierMutex here; use gGearMux only.
static inline void gearShiftInvalidateInputs() {
  const uint32_t nowMs = static_cast<uint32_t>(millis());
  portENTER_CRITICAL(&albert_gear_rt::gGearMux);
  albert_gear_rt::gController.invalidateInputs(nowMs, true);
  portEXIT_CRITICAL(&albert_gear_rt::gGearMux);
}

static inline void gearShiftObserveRaw(uint8_t physicalBus, uint32_t canId, uint8_t dlc, bool ext,
                                       bool rtr, const uint8_t* data) {
  if (ext || rtr || !data || dlc > 8) return;

  const uint32_t nowMs = static_cast<uint32_t>(millis());
  const bool isYl = activeProfileIsYl();

  if (!isYl) {
    // Standard Triple topology: P4_BODY(0)=Veh, P4_CHASSIS(1)=Ch, P4_PARTY(2)=Party
    if (physicalBus == P4_BODY) {
      if (canId == 0x678 || canId == 0x229 || canId == 0x129 || canId == 0x3C2 ||
          canId == 0x2BA || canId == 0x3A1) {
        portENTER_CRITICAL(&albert_gear_rt::gGearMux);
        albert_gear_rt::gController.onCanFrame(albert_gear::LogicalBus::Veh, canId, dlc, data,
                                               nowMs);
        portEXIT_CRITICAL(&albert_gear_rt::gGearMux);
      }
      return;
    }
    if (physicalBus == P4_CHASSIS) {
      if (canId == 0x118 || canId == 0x145 || canId == 0x257 || canId == 0x129 ||
          canId == 0x399 || canId == 0x20E || canId == 0x22E || canId == 0x32E ||
          canId == 0x33E || canId == 0x389) {
        portENTER_CRITICAL(&albert_gear_rt::gGearMux);
        albert_gear_rt::gController.onCanFrame(albert_gear::LogicalBus::Ch, canId, dlc, data,
                                               nowMs);
        portEXIT_CRITICAL(&albert_gear_rt::gGearMux);
      }
      return;
    }
    if (physicalBus == P4_PARTY) {
      if (canId == 0x30A || canId == 0x255 || canId == 0x12B) {
        portENTER_CRITICAL(&albert_gear_rt::gGearMux);
        albert_gear_rt::gController.onCanFrame(albert_gear::LogicalBus::Party, canId, dlc, data,
                                               nowMs);
        portEXIT_CRITICAL(&albert_gear_rt::gGearMux);
      }
      return;
    }
    return;
  }

  // Model Y L Triple topology:
  //   P4_BODY(0)  -> Veh (0x678/0x229 TX templates, 0x129 VEH, 0x3C2, 0x2BA, 0x3A1, fallback 0x145)
  //   P4_PARTY(2) -> Ch (0x118, 0x145, 0x257, 0x129 CH, 0x399, 0x20E, 0x22E, 0x32E, 0x33E, 0x389)
  //               + Party (0x30A, 0x255, 0x12B)
  if (physicalBus == P4_BODY) {
    if (canId == 0x678 || canId == 0x229 || canId == 0x129 || canId == 0x3C2 || canId == 0x2BA ||
        canId == 0x3A1) {
      portENTER_CRITICAL(&albert_gear_rt::gGearMux);
      albert_gear_rt::gController.onCanFrame(albert_gear::LogicalBus::Veh, canId, dlc, data, nowMs);
      portEXIT_CRITICAL(&albert_gear_rt::gGearMux);
    } else if (canId == 0x145) {
      portENTER_CRITICAL(&albert_gear_rt::gGearMux);
      albert_gear_rt::gController.onFallbackBrakeFrame(data, dlc, nowMs);
      portEXIT_CRITICAL(&albert_gear_rt::gGearMux);
    }
    return;
  }

  if (physicalBus == P4_PARTY) {
    if (canId == 0x30A || canId == 0x255 || canId == 0x12B) {
      portENTER_CRITICAL(&albert_gear_rt::gGearMux);
      albert_gear_rt::gController.onCanFrame(albert_gear::LogicalBus::Party, canId, dlc, data,
                                             nowMs);
      portEXIT_CRITICAL(&albert_gear_rt::gGearMux);
    } else if (canId == 0x118 || canId == 0x145 || canId == 0x257 || canId == 0x129 ||
               canId == 0x399 || canId == 0x20E || canId == 0x22E || canId == 0x32E ||
               canId == 0x33E || canId == 0x389) {
      portENTER_CRITICAL(&albert_gear_rt::gGearMux);
      albert_gear_rt::gController.onCanFrame(albert_gear::LogicalBus::Ch, canId, dlc, data, nowMs);
      portEXIT_CRITICAL(&albert_gear_rt::gGearMux);
    }
    return;
  }
}

static inline void gearHintDisplayObserveRaw(uint8_t bus, uint32_t canId, uint8_t dlc, bool ext,
                                             bool rtr, const uint8_t* data) {
  gearShiftObserveRaw(bus, canId, dlc, ext, rtr, data);
}

static inline void gearShiftServiceTick() {
  if (!canTxBarrierMutex) return;
  if (xSemaphoreTake(canTxBarrierMutex, pdMS_TO_TICKS(10)) != pdTRUE) return;

  const uint32_t nowMs = static_cast<uint32_t>(millis());
  const bool topoSupported = albert_gear_rt::gearTopologySupported();
  const bool suspended = albert_gear_rt::gearCanSuspendedLocked();
  albert_gear::TxFrameRequest txReq{};

  portENTER_CRITICAL(&albert_gear_rt::gGearMux);
  albert_gear_rt::gController.setEnvironment(topoSupported, suspended);
  const bool shouldTx = albert_gear_rt::gController.tick(nowMs, txReq);
  portEXIT_CRITICAL(&albert_gear_rt::gGearMux);

  if (shouldTx && !suspended && topoSupported && txReq.dlc > 0 && txReq.dlc <= 8) {
    CanFrame frame{};
    frame.bus = P4_BODY;  // VEH TX target in both TRIPLE_STANDARD and TRIPLE_YL
    frame.can_id = txReq.id;
    frame.can_dlc = txReq.dlc;
    memcpy(frame.data, txReq.data, txReq.dlc);
    if (p4CanSendFrame(&frame) != ESP_OK) {
      portENTER_CRITICAL(&albert_gear_rt::gGearMux);
      albert_gear_rt::gController.notifyTxSendFailed(static_cast<uint32_t>(millis()));
      portEXIT_CRITICAL(&albert_gear_rt::gGearMux);
    }
  }

  xSemaphoreGive(canTxBarrierMutex);
}

static inline void gearShiftTask(void* param) {
  (void)param;
  TickType_t lastWake = xTaskGetTickCount();
  for (;;) {
    gearShiftServiceTick();
    vTaskDelayUntil(&lastWake, pdMS_TO_TICKS(10));
  }
}

static inline void gearShiftSnapshot(albert_gear::Config& outCfg,
                                     albert_gear::StatusSnapshot& outStats,
                                     bool& outNvsError,
                                     uint32_t& outRev) {
  const uint32_t nowMs = static_cast<uint32_t>(millis());
  portENTER_CRITICAL(&albert_gear_rt::gGearMux);
  outCfg = albert_gear_rt::gController.config();
  outStats = albert_gear_rt::gController.snapshot(nowMs);
  outNvsError = albert_gear_rt::gNvsError;
  outRev = albert_gear_rt::gConfigRevision;
  portEXIT_CRITICAL(&albert_gear_rt::gGearMux);
}

static inline bool gearShiftApplyAndSaveConfig(const albert_gear::Config& candidate) {
  albert_gear::Config normalized = candidate;
  albert_gear::sanitizeConfig(normalized);
  if (!albert_gear_rt::persistConfigToNvs(normalized)) {
    return false;
  }
  portENTER_CRITICAL(&albert_gear_rt::gGearMux);
  albert_gear_rt::gController.setConfig(normalized);
  ++albert_gear_rt::gConfigRevision;
  portEXIT_CRITICAL(&albert_gear_rt::gGearMux);
  return true;
}
