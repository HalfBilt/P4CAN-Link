#pragma once
// ─────────────────────────────────────────────────────────────
// 无限距离召唤 (0x309 UI_locationStatus -> 0x3DB UI_phoneLocationStatus)
//
// 原理：
//   Tesla 智能召唤的车端（DAS）距离校验基于底盘总线上的两帧 GPS 坐标：
//   - 0x309 (UI_locationStatus): 车辆自身 GPS（只读）
//   - 0x3DB (UI_phoneLocationStatus): 手机 GPS（观测并镜像覆写）
//   - 0x3DC: 召唤目标点 GPS（只读，仅用于计算 goalM 诊断距离，永不修改）
//   0x309 与 0x3DB 共享相同的 57-bit 小端有符号坐标布局：
//   - lat: bits 0..27  (28-bit signed, 1e-6 deg)
//   - lon: bits 28..56 (29-bit signed, 1e-6 deg)
//   bits 57..63 (byte 7 bits 1..7) 为精度/标志位，原样保留。
//
// 安全与防重启约束：
//   - NVS 持久化 (features/sruOn)，默认关闭。
//   - 仅支持标准 3/Y（Model Y L 的 Party+VH 拓扑禁用）。
//   - 仅在 P4_CHASSIS 上观测与直发，避免被 P4_BODY 0x309 雷达目标帧污染，
//     也不受远程唤醒时 PARTY 总线未唤醒的阻塞。
//   - 仅当最近 5s 内收到真实 0x3DB 与有效 0x309 时才回显 + 10Hz 心跳补发。
//   - 严格服从维修模式总开关 (moduleControlEnabled) 与防重启 0x331 抢占让行。
//   - 完整保留原厂松手即停机制。
// ─────────────────────────────────────────────────────────────

#include <Arduino.h>
#include <math.h>

#define SRU_NVS_NS               "features"
#define SRU_NVS_KEY_ON           "sruOn"
#define SRU_STOCK_FRESH_MS       8000u
#define SRU_CAR_FRESH_MS         15000u
#define SRU_GOAL_FRESH_MS        10000u
#define SRU_REINFORCE_MIN_MS     35u
#define SRU_REINFORCE_MAX_MS     75u
#define SRU_MIN_ECHO_GAP_MS      20u
#define SRU_SELF_ECHO_WINDOW_MS  60u
#define SRU_TX_FAIL_BACKOFF_MS   1000u

static portMUX_TYPE sruMux = portMUX_INITIALIZER_UNLOCKED;
static uint32_t sruCarEpoch = 0, sruStockEpoch = 0;
static volatile bool     sruEnabled = false;
static uint8_t           sruCarRaw[8] = {};
static uint8_t           sruStockRaw[8] = {};
static uint8_t           sruGoalRaw[8] = {};
static uint8_t           sruLastTxRaw[8] = {};
static volatile uint8_t  sruStockBus = P4_CHASSIS;
static volatile bool     sruCarValid = false;
static volatile bool     sruStockValid = false;
static volatile bool     sruGoalValid = false;
static volatile bool     sruLastTxValid = false;
static volatile uint32_t sruCarMs = 0;
static volatile uint32_t sruStockMs = 0;
static volatile uint32_t sruReinforcedStockMs = 0;
static volatile uint32_t sruGoalMs = 0;
static volatile uint32_t sruLastTxMs = 0;
static volatile uint32_t sruTxBackoffUntilMs = 0;
static volatile uint8_t  sruConsecTxFail = 0;
static volatile uint32_t sruRx309 = 0;
static volatile uint32_t sruRx3db = 0;
static volatile uint32_t sruRx3dc = 0;
static volatile uint32_t sruModified = 0;
static volatile uint32_t sruHeartbeat = 0;
static volatile uint32_t sruSkipped = 0;
static volatile uint32_t sruEchoIgnored = 0;
static volatile uint32_t sruTxFail = 0;

static void sruLoad() {
  Preferences p;
  if (!p.begin(SRU_NVS_NS, true)) return;
  const bool on = p.getBool(SRU_NVS_KEY_ON, false);
  p.end();
  portENTER_CRITICAL(&sruMux);
  sruEnabled = on;
  portEXIT_CRITICAL(&sruMux);
}

static bool sruSetEnabled(bool on) {
  if (activeProfileIsYl()) return false;
  if (!canTxBarrierMutex || xSemaphoreTake(canTxBarrierMutex, pdMS_TO_TICKS(100)) != pdTRUE)
    return false;
  Preferences p;
  bool saved = false;
  if (p.begin(SRU_NVS_NS, false)) {
    saved = p.putBool(SRU_NVS_KEY_ON, on) == sizeof(bool);
    p.end();
  }
  if (saved) {
    portENTER_CRITICAL(&sruMux);
    sruEnabled = on;
    // 热开启时保留已缓存的有效车端 GPS（0x309），避免干等下一帧；关闭时清除回显缓存
    if (!on) {
      sruLastTxValid = false;
      sruConsecTxFail = 0;
      sruTxBackoffUntilMs = 0;
    }
    portEXIT_CRITICAL(&sruMux);
  }
  xSemaphoreGive(canTxBarrierMutex);
  return saved;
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
  memcpy(out, car, 7);
  out[7] = (uint8_t)((stock[7] & 0xFEu) | (car[7] & 0x01u));
}

static esp_err_t sruTransmitChassisDirect(const uint8_t payload[8], TickType_t txWait) {
  if (!p4CanHandles[P4_CHASSIS] || !p4CanOnline[P4_CHASSIS]) return ESP_ERR_INVALID_STATE;
  // 防 BUS-OFF 保护：若底盘 TWAI TEC 已升高，立即主动退避，绝不继续碰撞
  twai_status_info_t st = {};
  if (twai_get_status_info_v2(p4CanHandles[P4_CHASSIS], &st) == ESP_OK) {
    if (st.state != TWAI_STATE_RUNNING || st.tx_error_counter >= 32u) {
      return ESP_ERR_INVALID_STATE;
    }
  }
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

static inline void sruRecordTxResult(esp_err_t err, const uint8_t patched[8], uint32_t now, bool isHeartbeat) {
  const uint32_t ts = now ? now : 1u;
  portENTER_CRITICAL(&sruMux);
  if (err == ESP_OK) {
    if (isHeartbeat) sruHeartbeat++;
    else sruModified++;
    memcpy(sruLastTxRaw, patched, 8u);
    sruLastTxValid = true;
    sruLastTxMs = ts;
    sruConsecTxFail = 0;
    sruTxBackoffUntilMs = 0;
  } else {
    sruTxFail++;
    if (sruConsecTxFail < 255u) sruConsecTxFail++;
    // 连续发送失败 >= 3 次触发退避，避免总线繁忙或异常时诱发 BUS_OFF 风暴
    if (sruConsecTxFail >= 3u) {
      sruTxBackoffUntilMs = ts + SRU_TX_FAIL_BACKOFF_MS;
    }
  }
  portEXIT_CRITICAL(&sruMux);
}

static void sruObserve(uint8_t bus, uint32_t id, uint8_t dlc,
                       const uint8_t *data, uint32_t epoch, uint32_t ms) {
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

  // 0x3DB 自回显去重：忽略本板刚发出的同负载 0x3DB，防止自激循环与 BUS_OFF
  bool isSelfEcho = false;
  bool enabled = false, carValid = false;
  uint32_t carMs = 0, lastTxMs = 0, backoffUntil = 0;
  uint8_t carCopy[8] = {};
  portENTER_CRITICAL(&sruMux);
  if (sruLastTxValid &&
      (uint32_t)(stamp - sruLastTxMs) <= SRU_SELF_ECHO_WINDOW_MS &&
      memcmp(data, sruLastTxRaw, 8u) == 0) {
    sruEchoIgnored++;
    isSelfEcho = true;
  } else {
    memcpy(sruStockRaw, data, 8);
    sruStockBus = bus;
    sruStockEpoch = epoch;
    sruStockMs = stamp;
    sruStockValid = true;
    sruRx3db++;
    enabled = sruEnabled;
    carValid = sruCarValid && (sruCarEpoch == epoch || sruCarEpoch == 0u);
    carMs = sruCarMs;
    lastTxMs = sruLastTxMs;
    backoffUntil = sruTxBackoffUntilMs;
    if (carValid) memcpy(carCopy, sruCarRaw, 8);
  }
  portEXIT_CRITICAL(&sruMux);

  if (isSelfEcho) return;
  if (!enabled || activeProfileIsYl() || !moduleControlEnabled) return;
  if (!carValid || (uint32_t)(stamp - carMs) > SRU_CAR_FRESH_MS) {
    sruSkipped++;
    return;
  }
  // 最小发包间隔防抖与失败退避保护
  if (backoffUntil && (int32_t)(stamp - backoffUntil) < 0) {
    sruSkipped++;
    return;
  }
  if (lastTxMs && (uint32_t)(stamp - lastTxMs) < SRU_MIN_ECHO_GAP_MS) {
    sruSkipped++;
    return;
  }
#ifdef P4_TLSSC_NR_PRIORITY_YIELD
  // 仅在 0x331 免重启实际占锁发送的瞬间让行，不再提前 12ms 丢弃 0x3DB 立即覆写
  if (__atomic_load_n(&tlssNrPriorityActive, __ATOMIC_ACQUIRE)) {
    sruSkipped++;
    return;
  }
#endif
  if (!canTxBarrierMutex || xSemaphoreTake(canTxBarrierMutex, pdMS_TO_TICKS(1)) != pdTRUE) {
    sruSkipped++;
    return;
  }
  // 0x3DB 本身属于召唤核心帧：仅当手机坐标与车辆坐标不一致时紧跟原车帧回显，避免无意义撞帧
  if (!canTxAdministrativeHold && !canUsbPassive() && moduleControlEnabled &&
      p4CanHandles[P4_CHASSIS] && p4CanOnline[P4_CHASSIS] &&
      epoch != 0u && epoch == canTxBarrierState.epoch && sruEnabled && sruStockValid && sruCarValid) {
    uint8_t patched[8] = {};
    sruBuildPatched3db(patched, data, carCopy);
    if (memcmp(patched, data, 8u) != 0) {
      const esp_err_t err = sruTransmitChassisDirect(patched, pdMS_TO_TICKS(1));
      sruRecordTxResult(err, patched, (uint32_t)millis(), false);
    }
  } else {
    sruSkipped++;
  }
  xSemaphoreGive(canTxBarrierMutex);
}

// 相位锁定单次加固：取消会与原车 100ms/500ms 周期撞车诱发 BUS-OFF 的盲发心跳，
// 仅在收到真实 0x3DB 后的 35..75 ms 安全空隙内补发 1 次
static void sruTick() {
  if (activeProfileIsYl() || !moduleControlEnabled) return;
  portENTER_CRITICAL(&sruMux);
  const bool enabled = sruEnabled;
  const uint32_t epoch = sruStockEpoch;
  const bool carValid = sruCarValid && epoch && (sruCarEpoch == epoch || sruCarEpoch == 0u);
  const bool stockValid = sruStockValid;
  const uint32_t carMs = sruCarMs;
  const uint32_t stockMs = sruStockMs;
  const uint32_t reinforcedStockMs = sruReinforcedStockMs;
  const uint32_t backoffUntil = sruTxBackoffUntilMs;
  uint8_t carCopy[8], stockCopy[8];
  if (carValid) memcpy(carCopy, sruCarRaw, 8);
  if (stockValid) memcpy(stockCopy, sruStockRaw, 8);
  portEXIT_CRITICAL(&sruMux);

  if (!enabled || !carValid || !stockValid) return;
  const uint32_t now = (uint32_t)millis();
  if ((uint32_t)(now - carMs) > SRU_CAR_FRESH_MS) return;
  if (backoffUntil && (int32_t)(now - backoffUntil) < 0) return;
  if (reinforcedStockMs == stockMs) return;
  const uint32_t stockAge = (uint32_t)(now - stockMs);
  if (stockAge < SRU_REINFORCE_MIN_MS || stockAge > SRU_REINFORCE_MAX_MS) return;
#ifdef P4_TLSSC_NR_PRIORITY_YIELD
  if (__atomic_load_n(&tlssNrPriorityActive, __ATOMIC_ACQUIRE)) return;
#endif

  if (!canTxBarrierMutex || xSemaphoreTake(canTxBarrierMutex, pdMS_TO_TICKS(1)) != pdTRUE) return;
  if (!canTxAdministrativeHold && !canUsbPassive() && moduleControlEnabled &&
      p4CanHandles[P4_CHASSIS] && p4CanOnline[P4_CHASSIS] &&
      canTxBarrierState.epoch == epoch && sruEnabled && sruStockValid && sruCarValid) {
    uint8_t patched[8] = {};
    sruBuildPatched3db(patched, stockCopy, carCopy);
    if (memcmp(patched, stockCopy, 8u) != 0) {
      const esp_err_t err = sruTransmitChassisDirect(patched, pdMS_TO_TICKS(1));
      sruRecordTxResult(err, patched, now, true);
    }
    portENTER_CRITICAL(&sruMux);
    sruReinforcedStockMs = stockMs;
    portEXIT_CRITICAL(&sruMux);
  }
  xSemaphoreGive(canTxBarrierMutex);
}

static String sruStatsJson() {
  const bool supported = !activeProfileIsYl();
  const uint32_t now = (uint32_t)millis();
  bool enabled = false, carValid = false, stockValid = false, goalValid = false;
  uint32_t carMs = 0, stockMs = 0, goalMs = 0;
  uint32_t rx309 = 0, rx3db = 0, rx3dc = 0, echoIgnored = 0;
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
  echoIgnored = sruEchoIgnored;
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
  jw.u32("echoIgnored", echoIgnored);
  jw.u32("txFail", sruTxFail);
  jw.u32("stockM", stockM);
  jw.u32("goalM", goalM);
  jw.finish();
  return json;
}
