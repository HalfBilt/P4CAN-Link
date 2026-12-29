#pragma once
// ─────────────────────────────────────────────────────────────
// P4CAN-Fusion — Wi-Fi Smart Power-Save / Auto-Sleep
//   - Optional Low TX Power mode (11 dBm) to cut ESP32-C5/C6 heat & power draw.
//   - Optional Drive-Gear (D/R) Auto-Off with 10 s config grace window.
//   - Auto-wake when CAN resumes after >=15 s silence (vehicle wake-up).
//   - Optional Idle Auto-Sleep: stops SoftAP after N idle minutes (0 clients).
//   - Uses WiFi.softAPdisconnect(false) so ESP-Hosted transport & BLE remain
//     intact (never tears down Hosted).
// ─────────────────────────────────────────────────────────────

#include <Arduino.h>

#define ULTRA_WIFI_NS         "ultra"
#define ULTRA_WIFI_KEY_ON     "wifiSlpOn"
#define ULTRA_WIFI_KEY_MIN    "wifiSlpMin"
#define ULTRA_WIFI_KEY_DELAY  "wifiDlySec"
#define ULTRA_WIFI_KEY_DRVOFF "wifiDrvOff"
#define ULTRA_WIFI_KEY_LOWPWR "wifiLowPwr"

static constexpr uint8_t ULTRA_WIFI_BOOT_DELAY_DEFAULT_SEC = 15u;

static volatile bool     uWifiSleepEnabled = false;
static volatile uint8_t  uWifiSleepMin = 5;   // 1..120 minutes
static volatile uint8_t  uWifiBootDelaySec = ULTRA_WIFI_BOOT_DELAY_DEFAULT_SEC; // 0..60 seconds
static volatile bool     uWifiDriveAutoOff = false; // 挂 D/R 挡 3 秒自动关 Wi-Fi 降温，回 P 挡 2 秒恢复
static volatile bool     uWifiLowPower = false;     // 11 dBm 低发射功率降温档
static volatile bool     uWifiDriveSuspended = false;
static volatile uint32_t uWifiDriveSinceMs = 0;
static volatile uint32_t uWifiParkSinceMs = 0;
static volatile uint32_t uWifiLastConfigMs = 0;     // 改配置后 10s 宽限期，防止保存时立刻断网
static volatile uint32_t uWifiSleepEnterMs = 0;
static volatile bool     uWifiWasCanSilent = false; // 休眠期间 CAN 静默 >=15s，恢复活动后自动唤醒 AP
static volatile uint32_t uWifiWakeCount = 0;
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
  uWifiLowPower = p.getBool(ULTRA_WIFI_KEY_LOWPWR, false);
  p.end();
  if (m < 1) m = 1; else if (m > 120) m = 120;
  if (d > 60) d = 60;
  uWifiSleepMin = m;
  uWifiBootDelaySec = d;
  p4NetworkLowTxPower = uWifiLowPower;
  p4NetworkApplyTxPower();
  uWifiLastActiveMs = (uint32_t)millis();
}

static bool ultraWifiSleepSave(bool on, uint8_t minutes, uint8_t bootDelaySec = uWifiBootDelaySec,
                               bool driveAutoOff = uWifiDriveAutoOff, bool lowPower = uWifiLowPower) {
  if (minutes < 1) minutes = 1; else if (minutes > 120) minutes = 120;
  if (bootDelaySec > 60) bootDelaySec = 60;
  UltraStorageGuard guard;
  if (!guard) return false;
  Preferences p;
  if (!p.begin(ULTRA_WIFI_NS, false)) return false;
  const bool ok = p.putBool(ULTRA_WIFI_KEY_ON, on) == sizeof(bool) &&
                  p.putUChar(ULTRA_WIFI_KEY_MIN, minutes) == 1 &&
                  p.putUChar(ULTRA_WIFI_KEY_DELAY, bootDelaySec) == 1 &&
                  p.putBool(ULTRA_WIFI_KEY_DRVOFF, driveAutoOff) == sizeof(bool) &&
                  p.putBool(ULTRA_WIFI_KEY_LOWPWR, lowPower) == sizeof(bool);
  p.end();
  if (ok) {
    const uint32_t now = (uint32_t)millis();
    uWifiSleepEnabled = on;
    uWifiSleepMin = minutes;
    uWifiBootDelaySec = bootDelaySec;
    uWifiDriveAutoOff = driveAutoOff;
    uWifiLowPower = lowPower;
    p4NetworkLowTxPower = lowPower;
    p4NetworkApplyTxPower();
    uWifiLastConfigMs = now ? now : 1u;
    uWifiDriveSinceMs = 0;
    if (!driveAutoOff) {
      uWifiParkSinceMs = 0;
      if (uWifiDriveSuspended) {
        uWifiDriveSuspended = false;
        ultraWifiRequestWake();
      }
    }
    uWifiLastActiveMs = now;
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
    uWifiDriveSuspended = false;
    uWifiBootDeferred = false;
    uWifiWakeRequested = false;
    uWifiSleepFailed = false;
    uWifiWasCanSilent = false;
    uWifiDriveSinceMs = 0;
    uWifiParkSinceMs = 0;
    uWifiWakeCount++;
    ultraWifiTouch();
    P4CAN_SERIAL_PRINTLN("[WiFi Sleep] AP woken on demand");
  }
  return ok;
}

static bool ultraWifiSleepNow() {
  const uint32_t now = (uint32_t)millis();
  if (uWifiBootDeferred && !p4NetworkApStarted) {
    uWifiBootDeferred = false;
    uWifiAsleep = true;
    uWifiSleepFailed = false;
    uWifiSleepEnterMs = now;
    uWifiWasCanSilent = false;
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
  uWifiSleepEnterMs = now;
  uWifiWasCanSilent = false;
  P4CAN_SERIAL_PRINTLN("[WiFi Sleep] AP entered power-save sleep (BLE wake or CAN wake restores)");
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

  // CAN 静默 >=15s 后重新出现总线活动（车辆从休眠苏醒）：自动唤醒已休眠的 Wi-Fi AP
  if (uWifiAsleep && (uint32_t)(now - uWifiSleepEnterMs) >= 3000u) {
    const uint32_t lastCan = (uint32_t)__atomic_load_n(&lastCanFrameMs, __ATOMIC_RELAXED);
    const bool canLive = (lastCan != 0u) && ((uint32_t)(now - lastCan) < 2500u);
    if (!canLive) {
      if (lastCan == 0u || (uint32_t)(now - lastCan) >= 15000u) {
        uWifiWasCanSilent = true;
      }
    } else if (uWifiWasCanSilent) {
      uWifiWasCanSilent = false;
      (void)ultraWifiWakeNow();
      P4CAN_SERIAL_PRINTLN("[WiFi Sleep] CAN resumed after >=15s silence; AP auto-woken");
      return;
    }
  }

  // 行车自动关 Wi-Fi 降温：挂 D/R 挡或车速 >=1 km/h 满 3s 停射频（改配置后享 10s 宽限期），回 P 挡静止满 2s 自动恢复
  if (uWifiDriveAutoOff) {
    portENTER_CRITICAL(&vtMux);
    const bool gearFresh = (vt.gearMs != 0u && (uint32_t)(now - vt.gearMs) <= 3000u);
    const bool spdFresh = (vt.speedMs != 0u && (uint32_t)(now - vt.speedMs) <= 3000u);
    const uint8_t gear = vt.gearCode;
    const int16_t spdX10 = vt.speedKmhX10;
    portEXIT_CRITICAL(&vtMux);
    const bool driving = (gearFresh && (gear == 2u || gear == 4u)) || (spdFresh && spdX10 >= 10);
    const bool parked = (!gearFresh || gear == 1u) && (!spdFresh || spdX10 < 5);
    const bool configGrace = (uWifiLastConfigMs != 0u) && ((uint32_t)(now - uWifiLastConfigMs) < 10000u);
    if (driving && !configGrace) {
      uWifiParkSinceMs = 0;
      if (uWifiDriveSinceMs == 0u) uWifiDriveSinceMs = now ? now : 1u;
      if (!uWifiAsleep && p4NetworkApStarted && (uint32_t)(now - uWifiDriveSinceMs) >= 3000u) {
        if (ultraWifiSleepNow()) {
          uWifiDriveSuspended = true;
          P4CAN_SERIAL_PRINTLN("[WiFi Sleep] Drive auto-off suspended Wi-Fi AP for cooling");
        }
      }
      return;
    } else if (!driving) {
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
    } else {
      uWifiDriveSinceMs = 0;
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
  jw.boolean("lowPower", uWifiLowPower);
  jw.u32("txPowerDbm", uWifiLowPower ? 11u : (p4WifiSupports5g ? 20u : 15u));
  jw.boolean("driveSuspended", uWifiDriveSuspended);
  jw.boolean("bootDeferred", uWifiBootDeferred);
  jw.boolean("asleep", uWifiAsleep);
  jw.boolean("sleepFailed", uWifiSleepFailed);
  jw.u32("clients", clients);
  jw.u32("remainSec", remainSec);
  jw.u32("wakeCount", uWifiWakeCount);
  jw.finish();
  return json;
}
