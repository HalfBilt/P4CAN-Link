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

static volatile bool     uWifiSleepEnabled = false;
static volatile uint8_t  uWifiSleepMin = 5;   // 1..120 minutes
static volatile bool     uWifiAsleep = false;
static volatile bool     uWifiSleepFailed = false;
static volatile uint32_t uWifiLastActiveMs = 0;

static void ultraWifiSleepLoad() {
  Preferences p;
  if (!p.begin(ULTRA_WIFI_NS, true)) return;
  uWifiSleepEnabled = p.getBool(ULTRA_WIFI_KEY_ON, false);
  uint8_t m = p.getUChar(ULTRA_WIFI_KEY_MIN, 5);
  p.end();
  if (m < 1) m = 1; else if (m > 120) m = 120;
  uWifiSleepMin = m;
  uWifiLastActiveMs = (uint32_t)millis();
}

static bool ultraWifiSleepSave(bool on, uint8_t minutes) {
  if (minutes < 1) minutes = 1; else if (minutes > 120) minutes = 120;
  Preferences p;
  if (!p.begin(ULTRA_WIFI_NS, false)) return false;
  const bool ok = p.putBool(ULTRA_WIFI_KEY_ON, on) == sizeof(bool) &&
                  p.putUChar(ULTRA_WIFI_KEY_MIN, minutes) == 1;
  p.end();
  if (ok) {
    uWifiSleepEnabled = on;
    uWifiSleepMin = minutes;
    uWifiLastActiveMs = (uint32_t)millis();
  }
  return ok;
}

static void ultraWifiTouch() {
  uWifiLastActiveMs = (uint32_t)millis();
}

static bool ultraWifiSleepNow() {
  if (uWifiAsleep) return true;
  // Safe on ESP-Hosted: stop AP without tearing down Hosted/BLE transport.
  uWifiAsleep = WiFi.softAPdisconnect(false);
  uWifiSleepFailed = !uWifiAsleep;
  if (!uWifiAsleep) {
    ultraWifiTouch();
    return false;
  }
  P4CAN_SERIAL_PRINTLN("[WiFi Sleep] AP entered power-save sleep (auto-restores next boot)");
  return true;
}

static void ultraWifiSleepTick() {
  if (canMaintenanceActive()) return;
  if (!uWifiSleepEnabled || uWifiAsleep || !p4NetworkApStarted) return;
  const uint32_t now = (uint32_t)millis();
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
  const uint32_t remainSec = (!uWifiSleepEnabled || uWifiAsleep || clients > 0 || elapsed >= limitMs)
      ? 0u : (limitMs - elapsed) / 1000u;
  String json;
  JsonWriterArduino jw(json);
  jw.boolean("ok", true);
  jw.boolean("enabled", uWifiSleepEnabled);
  jw.u32("minutes", uWifiSleepMin);
  jw.boolean("asleep", uWifiAsleep);
  jw.boolean("sleepFailed", uWifiSleepFailed);
  jw.u32("clients", clients);
  jw.u32("remainSec", remainSec);
  jw.finish();
  return json;
}
