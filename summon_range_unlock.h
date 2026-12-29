#pragma once
// ─────────────────────────────────────────────────────────────
// Infinite-Range Summon (0x309 UI_locationStatus -> 0x3DB UI_phoneLocationStatus)
//
// 严格对齐 CARyanChan/P4can-universal-noreboot（默认写死常开）
// 与 lipanlp/Tesla-P4CAN-Ultra（直发 P4_CHASSIS，零额外拦截）：
//   - sruEnabled = true 写死常开（不可被 NVS/UI/HTTP 误关）
//   - 仅支持标准 3/Y（Model Y L 的 Party+VH 拓扑自动排除）
//   - 严格过滤 P4_CHASSIS，防止 P4_BODY 0x309 雷达帧污染车辆 GPS
//   - 收到原厂 0x3DB 立即直发 P4_CHASSIS 覆写，并在 5s 新鲜窗口内 10Hz 心跳补发
//   - 不依赖 p4CanAllRunning()，远程唤醒时不被 BODY/PARTY 休眠阻塞
//   - 完整保留原厂松手即停机制
// ─────────────────────────────────────────────────────────────

#include <Arduino.h>
#include <math.h>

#define SRU_STOCK_FRESH_MS    5000u
#define SRU_CAR_FRESH_MS      5000u
#define SRU_GOAL_FRESH_MS     10000u
#define SRU_HEARTBEAT_MS      100u

static portMUX_TYPE sruMux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t sruCarEpoch = 0, sruStockEpoch = 0;
// 实验模式：默认关闭，通过 NVS 持久化开关控制（不再写死常开）
static volatile bool     sruEnabled = false;
static uint8_t           sruCarRaw[8] = {};
static uint8_t           sruStockRaw[8] = {};
static uint8_t           sruGoalRaw[8] = {};
static volatile uint8_t  sruStockBus = P4_CHASSIS;
static volatile bool     sruCarValid = false;
static volatile bool     sruStockValid = false;
static volatile bool     sruGoalValid = false;
static volatile uint32_t sruCarMs = 0;
static volatile uint32_t sruStockMs = 0;
static volatile uint32_t sruGoalMs = 0;
static volatile uint32_t sruLastTxMs = 0;
static volatile uint32_t sruRx309 = 0;
static volatile uint32_t sruRx3db = 0;
static volatile uint32_t sruRx3dc = 0;
static volatile uint32_t sruModified = 0;
static volatile uint32_t sruHeartbeat = 0;
static volatile uint32_t sruSkipped = 0;
static volatile uint32_t sruTxFail = 0;

static void sruLoad() {
  Preferences p;
  if (!p.begin("sru", true)) {
    sruEnabled = false;
    return;
  }
  const bool en = p.getBool("on", false);
  p.end();
  portENTER_CRITICAL(&sruMux);
  sruEnabled = en && !activeProfileIsYl();
  portEXIT_CRITICAL(&sruMux);
}

static bool sruSetEnabled(bool on) {
  if (activeProfileIsYl()) return false;
  UltraStorageGuard guard;
  if (!guard) return false;
  Preferences p;
  if (!p.begin("sru", false)) return false;
  const bool ok = p.putBool("on", on) == sizeof(bool);
  p.end();
  if (ok) {
    portENTER_CRITICAL(&sruMux);
    sruEnabled = on;
    portEXIT_CRITICAL(&sruMux);
  }
  return ok;
}

static inline void sruDecodeCoords(const uint8_t d[8], int32_t &latMicro, int32_t &lonMicro) {
  uint64_t raw = 0;
  for (uint8_t i = 0; i < 8; ++i) raw |= ((uint64_t)d[i]) << (i * 8u);
  int32_t lat = (int32_t)(raw & 0x0FFFFFFFull);
  if (lat & 0x08000000) lat |= (int32_t)0xF0000000u;
  int32_t lon = (int32_t)((raw >> 28) & 0x1FFFFFFFull);
  if (lon & 0x10000000) lon |= (int32_t)0xE0000000u;
  latMicro = lat;
  lonMicro = lon;
}

static inline uint32_t sruDistanceMeters(const uint8_t a[8], const uint8_t b[8]) {
  int32_t lat1 = 0, lon1 = 0, lat2 = 0, lon2 = 0;
  sruDecodeCoords(a, lat1, lon1);
  sruDecodeCoords(b, lat2, lon2);
  if ((lat1 == 0 && lon1 == 0) || (lat2 == 0 && lon2 == 0)) return 0u;
  const double dLat = (double)(lat2 - lat1) * 1e-6 * 111320.0;
  const double cosLat = cos((double)lat1 * 1e-6 * 0.017453292519943295);
  const double dLon = (double)(lon2 - lon1) * 1e-6 * 111320.0 * cosLat;
  const double m = sqrt(dLat * dLat + dLon * dLon);
  if (!(m >= 0.0)) return 0u;
  if (m > 99999.0) return 99999u;
  return (uint32_t)(m + 0.5);
}

static inline void sruBuildPatched3db(uint8_t out[8], const uint8_t stock[8], const uint8_t car[8]) {
  // Copy lat (0|28) + lon (28|29) = bits 0..56; preserve byte 7 bits 1..7 (57..63).
  memcpy(out, car, 7);
  out[7] = (uint8_t)((stock[7] & 0xFEu) | (car[7] & 0x01u));
}

// Direct P4_CHASSIS TX helper (aligned with Tesla-P4CAN-Ultra):
// Standard 3/Y Summon lives entirely on CHASSIS CAN and must NOT be blocked
// when PARTY/BODY CAN is still asleep during remote wake.
static esp_err_t sruTransmitChassisDirect(const uint8_t payload[8], TickType_t txWait) {
  if (!p4CanHandles[P4_CHASSIS] || !p4CanOnline[P4_CHASSIS]) return ESP_ERR_INVALID_STATE;
  twai_message_t f = {};
  f.identifier = 0x3DBu;
  f.extd = 0;
  f.rtr = 0;
  f.data_length_code = 8u;
  memcpy(f.data, payload, 8u);
  const esp_err_t err = twai_transmit_v2(p4CanHandles[P4_CHASSIS], &f, txWait);
  if (err == ESP_OK) __atomic_add_fetch(&p4CanTxAccepted[P4_CHASSIS], 1U, __ATOMIC_RELAXED);
  else __atomic_add_fetch(&p4CanTxRejected[P4_CHASSIS], 1U, __ATOMIC_RELAXED);
  return err;
}

static void sruObserve(uint8_t bus, uint32_t id, uint8_t dlc,
                       const uint8_t *data, uint32_t epoch, uint32_t ms) {
  // UI_locationStatus (0x309), UI_phoneLocationStatus (0x3DB), and target (0x3DC)
  // live on P4_CHASSIS. Filtering strictly to P4_CHASSIS prevents P4_BODY's
  // ID309DAS_object (radar/vision objects) from corrupting vehicle GPS coords!
  if (!data || dlc != 8u || bus != P4_CHASSIS) return;
  if (id != 0x309u && id != 0x3DBu && id != 0x3DCu) return;
  const uint32_t stamp = ms ? ms : 1u;

  if (id == 0x309u) {
    int32_t lat = 0, lon = 0;
    sruDecodeCoords(data, lat, lon);
    if ((lat == 0 && lon == 0) || lat < -90000000 || lat > 90000000 ||
        lon < -180000000 || lon > 180000000) return;
    portENTER_CRITICAL(&sruMux);
    memcpy(sruCarRaw, data, 8);
    sruCarEpoch = epoch;
    sruCarMs = stamp;
    sruCarValid = true;
    sruRx309++;
    portEXIT_CRITICAL(&sruMux);
    return;
  }

  if (id == 0x3DCu) {
    portENTER_CRITICAL(&sruMux);
    memcpy(sruGoalRaw, data, 8);
    sruGoalMs = stamp;
    sruGoalValid = true;
    sruRx3dc++;
    portEXIT_CRITICAL(&sruMux);
    return;
  }

  // id == 0x3DBu (UI_phoneLocationStatus)
  bool enabled = false, carValid = false;
  uint32_t carMs = 0;
  uint8_t carCopy[8] = {};
  portENTER_CRITICAL(&sruMux);
  memcpy(sruStockRaw, data, 8);
  sruStockBus = bus;
  sruStockEpoch = epoch;
  sruStockMs = stamp;
  sruStockValid = true;
  sruRx3db++;
  enabled = sruEnabled;
  carValid = sruCarValid && sruCarEpoch == epoch;
  carMs = sruCarMs;
  if (carValid) memcpy(carCopy, sruCarRaw, 8);
  portEXIT_CRITICAL(&sruMux);

  if (!enabled || activeProfileIsYl()) return;
  if (!carValid || (uint32_t)(stamp - carMs) > SRU_CAR_FRESH_MS) {
    sruSkipped++;
    return;
  }
  if (!canTxBarrierMutex || xSemaphoreTake(canTxBarrierMutex, pdMS_TO_TICKS(1)) != pdTRUE) {
    sruSkipped++;
    return;
  }
  if (!canTxAdministrativeHold && !canUsbPassive() &&
      p4CanHandles[P4_CHASSIS] && p4CanOnline[P4_CHASSIS] &&
      epoch != 0u && epoch == canTxBarrierState.epoch && sruEnabled && sruStockValid && sruCarValid &&
      (bus != p4CanBusB() || twaiNonSummonAdmissionOpen())) {
    uint8_t patched[8] = {};
    sruBuildPatched3db(patched, data, carCopy);
    const esp_err_t err = sruTransmitChassisDirect(patched, pdMS_TO_TICKS(1));
    if (err == ESP_OK) {
      sruModified++;
      sruLastTxMs = (uint32_t)millis();
      if (sruLastTxMs == 0) sruLastTxMs = 1u;
    } else {
      sruTxFail++;
    }
  } else {
    sruSkipped++;
  }
  xSemaphoreGive(canTxBarrierMutex);
}

static void sruTick() {
  if (activeProfileIsYl()) return;
  portENTER_CRITICAL(&sruMux);
  const bool enabled = sruEnabled;
  const uint32_t epoch = sruCarEpoch;
  const bool carValid = sruCarValid && epoch && epoch == sruStockEpoch;
  const bool stockValid = sruStockValid;
  const uint32_t carMs = sruCarMs;
  const uint32_t stockMs = sruStockMs;
  const uint8_t bus = sruStockBus;
  uint8_t carCopy[8], stockCopy[8];
  if (carValid) memcpy(carCopy, sruCarRaw, 8);
  if (stockValid) memcpy(stockCopy, sruStockRaw, 8);
  portEXIT_CRITICAL(&sruMux);

  if (!enabled || !carValid || !stockValid) return;
  const uint32_t now = (uint32_t)millis();
  if ((uint32_t)(now - stockMs) > SRU_STOCK_FRESH_MS) return;
  if ((uint32_t)(now - carMs) > SRU_CAR_FRESH_MS) return;
  if (sruLastTxMs && (uint32_t)(now - sruLastTxMs) < SRU_HEARTBEAT_MS) return;

  if (!canTxBarrierMutex || xSemaphoreTake(canTxBarrierMutex, pdMS_TO_TICKS(1)) != pdTRUE) return;
  if (!canTxAdministrativeHold && !canUsbPassive() &&
      p4CanHandles[P4_CHASSIS] && p4CanOnline[P4_CHASSIS] &&
      canTxBarrierState.epoch == epoch && sruEnabled && sruStockValid && sruCarValid &&
      (bus != p4CanBusB() || twaiNonSummonAdmissionOpen())) {
    uint8_t patched[8] = {};
    sruBuildPatched3db(patched, stockCopy, carCopy);
    const esp_err_t err = sruTransmitChassisDirect(patched, pdMS_TO_TICKS(1));
    if (err == ESP_OK) {
      sruHeartbeat++;
      sruLastTxMs = now ? now : 1u;
    } else {
      sruTxFail++;
    }
  }
  xSemaphoreGive(canTxBarrierMutex);
}

static String sruStatsJson() {
  const bool supported = !activeProfileIsYl();
  const uint32_t now = (uint32_t)millis();
  bool enabled = false, carValid = false, stockValid = false, goalValid = false;
  uint32_t carMs = 0, stockMs = 0, goalMs = 0;
  uint32_t rx309 = 0, rx3db = 0, rx3dc = 0;
  uint8_t carCopy[8] = {}, stockCopy[8] = {}, goalCopy[8] = {};
  portENTER_CRITICAL(&sruMux);
  enabled = sruEnabled;
  carValid = sruCarValid;
  stockValid = sruStockValid;
  goalValid = sruGoalValid;
  carMs = sruCarMs;
  stockMs = sruStockMs;
  goalMs = sruGoalMs;
  rx309 = sruRx309;
  rx3db = sruRx3db;
  rx3dc = sruRx3dc;
  if (carValid) memcpy(carCopy, sruCarRaw, 8);
  if (stockValid) memcpy(stockCopy, sruStockRaw, 8);
  if (goalValid) memcpy(goalCopy, sruGoalRaw, 8);
  portEXIT_CRITICAL(&sruMux);

  const uint32_t carAge = carValid ? (uint32_t)(now - carMs) : 0u;
  const uint32_t stockAge = stockValid ? (uint32_t)(now - stockMs) : 0u;
  const bool carFresh = carValid && carAge <= SRU_CAR_FRESH_MS;
  const bool stockFresh = stockValid && stockAge <= SRU_STOCK_FRESH_MS;
  const bool goalFresh = goalValid && (uint32_t)(now - goalMs) <= SRU_GOAL_FRESH_MS;
  const uint32_t stockM = (carValid && stockValid) ? sruDistanceMeters(carCopy, stockCopy) : 0u;
  const uint32_t goalM = (carValid && goalValid) ? sruDistanceMeters(carCopy, goalCopy) : 0u;

  const char *state = "off";
  if (!supported) state = "unsupported";
  else if (!enabled) state = "off";
  else if (carFresh && stockFresh) state = "active";
  else state = "standby";

  String json;
  JsonWriterArduino jw(json);
  jw.boolean("ok", true);
  jw.boolean("supported", supported);
  jw.boolean("enabled", enabled && supported);
  jw.string("state", state);
  jw.boolean("carValid", carValid);
  jw.boolean("carFresh", carFresh);
  jw.u32("carAgeMs", carAge);
  jw.boolean("stockValid", stockValid);
  jw.boolean("stockFresh", stockFresh);
  jw.u32("stockAgeMs", stockAge);
  jw.boolean("goalValid", goalValid);
  jw.boolean("goalFresh", goalFresh);
  jw.u32("rx309", rx309);
  jw.u32("rx3db", rx3db);
  jw.u32("rx3dc", rx3dc);
  jw.u32("modified", sruModified);
  jw.u32("hb", sruHeartbeat);
  jw.u32("skipped", sruSkipped);
  jw.u32("txFail", sruTxFail);
  jw.u32("stockM", stockM);
  jw.u32("goalM", goalM);
  jw.finish();
  return json;
}
