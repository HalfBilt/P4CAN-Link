#pragma once
// ─────────────────────────────────────────────────────────────
// P4CAN-Fusion — Wi-Fi Smart Power-Save / Auto-Sleep (ported from Tesla-P4CAN-Ultra)
//   - Automatically stops Wi-Fi AP broadcast after N idle minutes (0 clients)
//     to reduce ESP32-C6 heat and power draw when parked or driving without App.
//   - Uses WiFi.softAPdisconnect(false) so ESP-Hosted transport & BLE remain
//     intact (never tears down Hosted).
//   - Automatically re-enables Wi-Fi AP on next vehicle power cycle.
// ─────────────────────────────────────────────────────────────

#include <Arduino.h>

#define ULTRA_WIFI_NS         "ultra"
#define ULTRA_WIFI_KEY_ON     "wifiSlpOn"
#define ULTRA_WIFI_KEY_MIN    "wifiSlpMin"
#define ULTRA_WIFI_KEY_DELAY  "wifiDlySec"
#define ULTRA_WIFI_KEY_DRVOFF "wifiDrvOff"

static constexpr uint8_t ULTRA_WIFI_BOOT_DELAY_DEFAULT_SEC = 15u;

static volatile bool     uWifiSleepEnabled = false;
static volatile uint8_t  uWifiSleepMin = 5;   // 1..120 minutes
static volatile uint8_t  uWifiBootDelaySec = ULTRA_WIFI_BOOT_DELAY_DEFAULT_SEC; // 0..60 seconds
static volatile bool     uWifiDriveAutoOff = false; // 借鉴 ESP32-P4-3Can：挂 D/R 挡 3 秒自动关 Wi-Fi 降温，回 P 挡恢复
static volatile bool     uWifiDriveSuspended = false;
static volatile uint32_t uWifiDriveSinceMs = 0;
static volatile uint32_t uWifiParkSinceMs = 0;
static volatile bool     uWifiBootDeferred = false;
static volatile bool     uWifiWakeRequested = false;
static volatile bool     uWifiAsleep = false;
static volatile bool     uWifiSleepFailed = false;
static volatile uint32_t uWifiLastActiveMs = 0;

// Implemented in web_api.h after wifiApActivate().
static bool wifiApWakeFromSleep();
static void ultraWifiRequestWake();

static void ultraWifiSleepLoad() {
  Preferences p;
  if (!p.begin(ULTRA_WIFI_NS, true)) return;
  uWifiSleepEnabled = p.getBool(ULTRA_WIFI_KEY_ON, false);
  uint8_t m = p.getUChar(ULTRA_WIFI_KEY_MIN, 5);
  uint8_t d = p.getUChar(ULTRA_WIFI_KEY_DELAY, ULTRA_WIFI_BOOT_DELAY_DEFAULT_SEC);
  uWifiDriveAutoOff = p.getBool(ULTRA_WIFI_KEY_DRVOFF, false);
  p.end();
  if (m < 1) m = 1; else if (m > 120) m = 120;
  if (d > 60) d = 60;
  uWifiSleepMin = m;
  uWifiBootDelaySec = d;
  uWifiLastActiveMs = (uint32_t)millis();
}

static bool ultraWifiSleepSave(bool on, uint8_t minutes, uint8_t bootDelaySec = uWifiBootDelaySec, bool driveAutoOff = uWifiDriveAutoOff) {
  if (minutes < 1) minutes = 1; else if (minutes > 120) minutes = 120;
  if (bootDelaySec > 60) bootDelaySec = 60;
  Preferences p;
  if (!p.begin(ULTRA_WIFI_NS, false)) return false;
  const bool ok = p.putBool(ULTRA_WIFI_KEY_ON, on) == sizeof(bool) &&
                  p.putUChar(ULTRA_WIFI_KEY_MIN, minutes) == 1 &&
                  p.putUChar(ULTRA_WIFI_KEY_DELAY, bootDelaySec) == 1 &&
                  p.putBool(ULTRA_WIFI_KEY_DRVOFF, driveAutoOff) == sizeof(bool);
  p.end();
  if (ok) {
    uWifiSleepEnabled = on;
    uWifiSleepMin = minutes;
    uWifiBootDelaySec = bootDelaySec;
    uWifiDriveAutoOff = driveAutoOff;
    if (!driveAutoOff) {
      uWifiDriveSinceMs = 0;
      uWifiParkSinceMs = 0;
      if (uWifiDriveSuspended) {
        uWifiDriveSuspended = false;
        ultraWifiRequestWake();
      }
    }
    uWifiLastActiveMs = (uint32_t)millis();
  }
  return ok;
}

static void ultraWifiTouch() {
  uWifiLastActiveMs = (uint32_t)millis();
}

static void ultraWifiRequestWake() {
  uWifiWakeRequested = true;
  uWifiLastActiveMs = (uint32_t)millis();
}

static bool ultraWifiWakeNow() {
  if (p4NetworkApStarted && !uWifiAsleep && !uWifiBootDeferred) {
    ultraWifiTouch();
    return true;
  }
  const bool ok = wifiApWakeFromSleep();
  if (ok) {
    uWifiAsleep = false;
    uWifiBootDeferred = false;
    uWifiWakeRequested = false;
    uWifiSleepFailed = false;
    ultraWifiTouch();
    P4CAN_SERIAL_PRINTLN("[WiFi Sleep] AP woken on demand");
  }
  return ok;
}

static bool ultraWifiSleepNow() {
  if (uWifiBootDeferred && !p4NetworkApStarted) {
    uWifiBootDeferred = false;
    uWifiAsleep = true;
    uWifiSleepFailed = false;
    return true;
  }
  if (uWifiAsleep) return true;
  // Safe on ESP-Hosted: stop AP without tearing down Hosted/BLE transport.
  uWifiAsleep = WiFi.softAPdisconnect(false);
  uWifiSleepFailed = !uWifiAsleep;
  if (!uWifiAsleep) {
    ultraWifiTouch();
    return false;
  }
  P4CAN_SERIAL_PRINTLN("[WiFi Sleep] AP entered power-save sleep (BLE wake or next boot restores)");
  return true;
}

static void ultraWifiSleepTick() {
  const uint32_t now = (uint32_t)millis();
  if (uWifiWakeRequested) {
    uWifiWakeRequested = false;
    (void)ultraWifiWakeNow();
    return;
  }
  if (uWifiBootDeferred) {
    if (!p4NetworkApStarted && !otaInProgress &&
        (uint32_t)(now - bootTime) >= (uint32_t)uWifiBootDelaySec * 1000u) {
      uWifiBootDeferred = false;
      (void)ultraWifiWakeNow();
    }
    return;
  }
  if (canMaintenanceActive() || otaInProgress) return;
  // 行车自动关 Wi-Fi 降温：挂 D/R 挡或车速 >=1 km/h 满 3s 停射频，回 P 挡静止满 2s 自动恢复（不影响 BLE）
  if (uWifiDriveAutoOff) {
    portENTER_CRITICAL(&vtMux);
    const bool gearFresh = (vt.gearMs != 0u && (uint32_t)(now - vt.gearMs) <= 3000u);
    const bool spdFresh = (vt.speedMs != 0u && (uint32_t)(now - vt.speedMs) <= 3000u);
    const uint8_t gear = vt.gearCode;
    const int16_t spdX10 = vt.speedKmhX10;
    portEXIT_CRITICAL(&vtMux);
    const bool driving = (gearFresh && (gear == 2u || gear == 4u)) || (spdFresh && spdX10 >= 10);
    const bool parked = (!gearFresh || gear == 1u) && (!spdFresh || spdX10 < 5);
    if (driving) {
      uWifiParkSinceMs = 0;
      if (uWifiDriveSinceMs == 0u) uWifiDriveSinceMs = now ? now : 1u;
      if (!uWifiAsleep && p4NetworkApStarted && (uint32_t)(now - uWifiDriveSinceMs) >= 3000u) {
        if (ultraWifiSleepNow()) {
          uWifiDriveSuspended = true;
          P4CAN_SERIAL_PRINTLN("[WiFi Sleep] Drive auto-off suspended Wi-Fi AP for cooling");
        }
      }
      return;
    } else {
      uWifiDriveSinceMs = 0;
      if (uWifiDriveSuspended && parked) {
        if (uWifiParkSinceMs == 0u) uWifiParkSinceMs = now ? now : 1u;
        if ((uint32_t)(now - uWifiParkSinceMs) >= 2000u) {
          uWifiDriveSuspended = false;
          uWifiParkSinceMs = 0;
          (void)ultraWifiWakeNow();
          P4CAN_SERIAL_PRINTLN("[WiFi Sleep] Parked; Wi-Fi AP restored");
        }
      } else {
        uWifiParkSinceMs = 0;
      }
    }
  }
  if (!uWifiSleepEnabled || uWifiAsleep || !p4NetworkApStarted) return;
  if (WiFi.softAPgetStationNum() > 0) {
    uWifiLastActiveMs = now;
    return;
  }
  const uint32_t limitMs = (uint32_t)uWifiSleepMin * 60000u;
  if ((uint32_t)(now - uWifiLastActiveMs) >= limitMs) {
    ultraWifiSleepNow();
  }
}

static String ultraWifiSleepStatsJson() {
  const uint32_t now = (uint32_t)millis();
  const uint32_t clients = p4NetworkApStarted && !uWifiAsleep ? (uint32_t)WiFi.softAPgetStationNum() : 0u;
  const uint32_t limitMs = (uint32_t)uWifiSleepMin * 60000u;
  const uint32_t elapsed = (uint32_t)(now - uWifiLastActiveMs);
  const uint32_t remainSec = (!uWifiSleepEnabled || uWifiAsleep || uWifiBootDeferred || clients > 0 || elapsed >= limitMs)
      ? 0u : (limitMs - elapsed) / 1000u;
  String json;
  JsonWriterArduino jw(json);
  jw.boolean("ok", true);
  jw.boolean("enabled", uWifiSleepEnabled);
  jw.u32("minutes", uWifiSleepMin);
  jw.u32("bootDelaySec", uWifiBootDelaySec);
  jw.boolean("driveAutoOff", uWifiDriveAutoOff);
  jw.boolean("driveSuspended", uWifiDriveSuspended);
  jw.boolean("bootDeferred", uWifiBootDeferred);
  jw.boolean("asleep", uWifiAsleep);
  jw.boolean("sleepFailed", uWifiSleepFailed);
  jw.u32("clients", clients);
  jw.u32("remainSec", remainSec);
  jw.finish();
  return json;
}
