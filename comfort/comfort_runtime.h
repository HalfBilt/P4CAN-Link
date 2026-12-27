#pragma once
#include "comfort_pure.h"

#ifndef P4_TLSSC_NR_PRIORITY_YIELD
#define P4_TLSSC_NR_PRIORITY_YIELD(nowMs) (false)
#endif
#ifndef P4_COMFORT_BODY_TX_SUPPORTED
#define P4_COMFORT_BODY_TX_SUPPORTED() (true)
#endif
// 门状态由 door_hazard.h 的 0x102 / 0x103 解析提供；默认「未知 = 不开门」。
#ifndef P4_COMFORT_DOOR_SNAPSHOT
#define P4_COMFORT_DOOR_SNAPSHOT(openBitsOut, msOut) \
  do { (openBitsOut) = 0xFFu; (msOut) = 0u; } while (0)
#endif
#ifndef P4_COMFORT_HAZARD_BUSY_3C2
#define P4_COMFORT_HAZARD_BUSY_3C2(nowMs) (false)
#endif

#define COMFORT_NS              "features"
#define COMFORT_KEY             "comfort"
#define COMFORT_CFG_VALID       0x80000000u

#define COMFORT_SELF_ECHO_MS       250u
#define COMFORT_HVAC_MAX_AGE_MS    3000u
#define COMFORT_HVAC_TPL_CACHE_MS  1800000u   // 0x2F3 模板缓存 30 min（锁车静置期间不丢失）
#define COMFORT_DRY_TX_INTERVAL_MS 250u       // 干燥运行期间每 250ms 主动注入 0x2F3 保活
#define COMFORT_DRY_OFF_BURST_CNT  5u         // 干燥结束/停止后发送 5 帧关机帧确保风机关闭
#define COMFORT_DRY_OFF_GAP_MS     100u
#define COMFORT_DRY_MIN_SOC_X10    200u       // 电量低于 20.0% 跳过自动干燥保护电池
#define COMFORT_AC_WET_MIN_MS      120000u    // 连续/累计制冷 2 分钟才认为蒸发器潮湿
#define COMFORT_AC_WET_HOLD_MS     900000u    // 熄火/停 AC 后 15 min 内仍可触发
#define COMFORT_DRY_CLOSED_HOLD_MS 30000u     // 锁车关门后静置 30 s 再启动
#define COMFORT_DRY_COOLDOWN_MS    1800000u   // 两次自动干燥之间至少间隔 30 分钟
#define COMFORT_DRY_BLOWER_DEFAULT 4u         // 默认 4 档外循环吹风（可配 1..7 档）

// 干燥阶段
enum ComfortDryPhase : uint8_t {
  COMFORT_DRY_PHASE_IDLE = 0,
  COMFORT_DRY_PHASE_RUNNING = 1,
  COMFORT_DRY_PHASE_DONE = 2,
  COMFORT_DRY_PHASE_ABORTED = 3
};

// 干燥原因码（与 comfort_web.h 的文本映射一致）
enum ComfortDryReason : uint8_t {
  COMFORT_DRY_REASON_NONE = 0,
  COMFORT_DRY_REASON_RUNNING = 1,
  COMFORT_DRY_REASON_DONE = 2,
  COMFORT_DRY_REASON_STOP_USER = 3,
  COMFORT_DRY_REASON_STOP_DOOR = 4,
  COMFORT_DRY_REASON_STOP_GEAR = 5,
  COMFORT_DRY_REASON_STOP_HVAC = 6,
  COMFORT_DRY_REASON_STOP_TRANSPORT = 7,
  COMFORT_DRY_REASON_STOP_TEMPLATE = 8,
  COMFORT_DRY_REASON_BLOCK_PARK = 10,
  COMFORT_DRY_REASON_BLOCK_TEMPLATE = 11,
  COMFORT_DRY_REASON_BLOCK_TRANSPORT = 12,
  COMFORT_DRY_REASON_BLOCK_LOW_SOC = 13
};

enum ComfortSlotIdx : uint8_t {
  CS_SW_L = 0,
  CS_SW_R = 1,
  CS_RESTR = 2,
  CS_FRONT = 3,
  CS_HVAC_REQ = 4,
  CS_HVAC_STATUS = 5,
  CS_COUNT = 6
};
static const uint16_t kComfortSlotId[CS_COUNT] = {
  COMFORT_ID_SWITCH_L, COMFORT_ID_SWITCH_R, COMFORT_ID_RESTRAINT_R,
  COMFORT_ID_FRONT_STATUS, COMFORT_ID_HVAC_REQ, COMFORT_ID_HVAC_STATUS
};

struct ComfortSlot {
  bool seen = false;
  uint32_t ms = 0;
  uint8_t dlc = 0;
  uint8_t data[8] = {};
  bool pending = false;
  bool selfValid = false;
  uint32_t selfMs = 0;
  uint8_t selfDlc = 0;
  uint8_t selfData[8] = {};
  uint32_t rxCount = 0;
  uint32_t txOk = 0;
  uint32_t txFail = 0;
};

static portMUX_TYPE comfortMux = portMUX_INITIALIZER_UNLOCKED;
static bool comfortBeltEnabled = false;
static uint8_t comfortBeltMask = 0u;
static bool comfortAcDryEnabled = false;
static uint8_t comfortAcDryMinutes = 5u;
static uint8_t comfortAcDryBlower = COMFORT_DRY_BLOWER_DEFAULT;
static uint32_t comfortEpoch = 0u;
static ComfortSlot comfortSlots[CS_COUNT];

// 0x2F3 模板长效缓存（停车锁车后即使原车停发 0x2F3 仍可安全主动干燥）
static bool comfortHvacTplValid = false;
static uint32_t comfortHvacTplMs = 0u;
static uint8_t comfortHvacTplDlc = 0u;
static uint8_t comfortHvacTplData[8] = {};

// 干燥状态机
static uint8_t comfortDryPhase = COMFORT_DRY_PHASE_IDLE;
static uint8_t comfortDryReason = COMFORT_DRY_REASON_NONE;
static bool comfortDryManual = false;
static uint32_t comfortDryStartMs = 0u;
static uint32_t comfortDryEndMs = 0u;
static uint32_t comfortDryLastTxMs = 0u;
static uint8_t comfortDryOffBurstLeft = 0u;
static uint32_t comfortDryOffLastTxMs = 0u;
static uint32_t comfortLastDryEndMs = 0u;
static uint32_t comfortDryDoneCount = 0u;
static uint32_t comfortDryAbortCount = 0u;
static bool comfortDryStartReq = false;
static bool comfortDryStopReq = false;

// AC 潮湿记忆 / 触发输入
static uint32_t comfortAcRunAccumMs = 0u;
static bool comfortAcWet = false;
static uint32_t comfortAcWetUntilMs = 0u;
static bool comfortDryCycleArmed = false;  // 严格每趟行车最多自动触发 1 次（必须先挂离 P 挡行车）
static bool comfortDriverExitSeen = false;
static bool comfortDriverPresent = false;
static uint32_t comfortDriverPresentMs = 0u;
static uint8_t comfortDriverOccRaw = 0u;
static uint32_t comfortDriverOccMs = 0u;
static uint32_t comfortAllClosedSinceMs = 0u;
static uint32_t comfortAcFbRunSinceMs = 0u;
static uint32_t comfortLastServiceMs = 0u;

// 最近一次 service 的观测快照（只读展示）
static bool comfortParkedNow = false;
static bool comfortSpeedOkNow = false;
static bool comfortDoorsClosedNow = false;
static bool comfortAcRunningNow = false;
static bool comfortTransportNow = false;
static bool comfortDriverAwayNow = false;
static bool comfortAcFbSeenNow = false;
static bool comfortAcReqFreshNow = false;
static uint8_t comfortSeed3A1 = 0u;
static bool comfortSeed3A1Valid = false;

static uint32_t comfortConfigEncodePure(bool beltEn, uint8_t beltMask, bool dryEn,
                                        uint8_t dryMin, uint8_t dryBlower = COMFORT_DRY_BLOWER_DEFAULT) {
  if (dryBlower < 1u || dryBlower > 7u) dryBlower = COMFORT_DRY_BLOWER_DEFAULT;
  return COMFORT_CFG_VALID | (beltEn ? 1u : 0u) |
         ((uint32_t)(beltMask & COMFORT_SEAT_MASK_ALL) << 1) |
         (dryEn ? 0x100u : 0u) | ((uint32_t)(dryMin & 0x1Fu) << 9) |
         ((uint32_t)(dryBlower & 0x07u) << 14);
}

static void comfortResetDryLocked(uint32_t now) {
  comfortDryPhase = COMFORT_DRY_PHASE_IDLE;
  comfortDryReason = COMFORT_DRY_REASON_NONE;
  comfortDryManual = false;
  comfortDryStartMs = 0u;
  comfortDryEndMs = 0u;
  comfortDryLastTxMs = 0u;
  comfortDryOffBurstLeft = 0u;
  comfortAcRunAccumMs = 0u;
  comfortAcWet = false;
  comfortAcWetUntilMs = 0u;
  comfortDryCycleArmed = false;
  comfortDriverExitSeen = false;
  comfortAllClosedSinceMs = 0u;
  comfortAcFbRunSinceMs = 0u;
  comfortLastDryEndMs = now ? now : 1u;
}

static void comfortStopDryLocked(uint32_t now, uint8_t phase, uint8_t reason) {
  const bool wasRunning = (comfortDryPhase == COMFORT_DRY_PHASE_RUNNING);
  comfortDryPhase = phase;
  comfortDryReason = reason;
  comfortLastDryEndMs = now ? now : 1u;
  comfortAcRunAccumMs = 0u;
  comfortAcWet = false;
  comfortAcWetUntilMs = 0u;
  comfortDryCycleArmed = false;
  comfortDriverExitSeen = false;
  comfortAllClosedSinceMs = 0u;
  comfortAcFbRunSinceMs = 0u;
  // 无论正常结束、用户停止还是异常中止，只要刚在运行就发送关机帧避免风机残留
  if (wasRunning && reason != COMFORT_DRY_REASON_STOP_TRANSPORT &&
      reason != COMFORT_DRY_REASON_STOP_TEMPLATE) {
    comfortDryOffBurstLeft = COMFORT_DRY_OFF_BURST_CNT;
    comfortDryOffLastTxMs = 0u;
  } else {
    comfortDryOffBurstLeft = 0u;
  }
  if (phase == COMFORT_DRY_PHASE_DONE) comfortDryDoneCount++;
  else comfortDryAbortCount++;
}

static void comfortStartDryLocked(uint32_t now, uint8_t minutes, bool manual) {
  if (minutes < 1u) minutes = 1u;
  if (minutes > 15u) minutes = 15u;
  comfortDryPhase = COMFORT_DRY_PHASE_RUNNING;
  comfortDryReason = COMFORT_DRY_REASON_RUNNING;
  comfortDryManual = manual;
  comfortDryCycleArmed = false;  // 一旦启动即消费本趟行车额度，绝不重复触发
  comfortDryStartMs = now;
  comfortDryEndMs = now + (uint32_t)minutes * 60000u;
  comfortDryLastTxMs = 0u;
  comfortDryOffBurstLeft = 0u;
  comfortAcFbRunSinceMs = 0u;
}

static void comfortConfigLoad() {
  Preferences p;
  uint32_t raw = 0u;
  if (p.begin(COMFORT_NS, true)) { raw = p.getUInt(COMFORT_KEY, 0u); p.end(); }
  bool belt = false, dry = false;
  uint8_t mask = 0u, minutes = 5u, blower = COMFORT_DRY_BLOWER_DEFAULT;
  if ((raw & COMFORT_CFG_VALID) != 0u) {
    belt = (raw & 1u) != 0u;
    mask = (uint8_t)((raw >> 1) & COMFORT_SEAT_MASK_ALL);
    dry = (raw & 0x100u) != 0u;
    minutes = (uint8_t)((raw >> 9) & 0x1Fu);
    if (minutes < 1u || minutes > 15u) minutes = 5u;
    const uint8_t b = (uint8_t)((raw >> 14) & 0x07u);
    if (b >= 1u && b <= 7u) blower = b;
  }
  portENTER_CRITICAL(&comfortMux);
  comfortBeltEnabled = belt;
  comfortBeltMask = mask;
  comfortAcDryEnabled = dry;
  comfortAcDryMinutes = minutes;
  comfortAcDryBlower = blower;
  portEXIT_CRITICAL(&comfortMux);
}

// 不再持有 canTxBarrierMutex 写 NVS：避免 CAN 发送高峰时抢锁超时返回 503 导致开关打不开。
static bool comfortConfigSave(bool beltEnabled, uint8_t beltMask, bool dryEnabled,
                              uint8_t dryMinutes, uint8_t dryBlower = COMFORT_DRY_BLOWER_DEFAULT) {
  if (!comfortSeatMaskValidPure(beltMask) || dryMinutes < 1u || dryMinutes > 15u) return false;
  if (dryBlower < 1u || dryBlower > 7u) dryBlower = COMFORT_DRY_BLOWER_DEFAULT;
  Preferences p;
  bool saved = false;
  const uint32_t value = comfortConfigEncodePure(beltEnabled, beltMask, dryEnabled, dryMinutes, dryBlower);
  if (p.begin(COMFORT_NS, false)) {
    saved = p.putUInt(COMFORT_KEY, value) == sizeof(uint32_t) &&
            p.getUInt(COMFORT_KEY, 0u) == value;
    p.end();
  }
  // 即使 NVS 偶尔写入繁忙也先更新内存态，确保实时生效；NVS 成功则返回 true
  if (saved) {
    const uint32_t now = (uint32_t)millis();
    portENTER_CRITICAL(&comfortMux);
    if (comfortAcDryEnabled && !dryEnabled && comfortDryPhase == COMFORT_DRY_PHASE_RUNNING) {
      comfortStopDryLocked(now, COMFORT_DRY_PHASE_ABORTED, COMFORT_DRY_REASON_STOP_USER);
    }
    comfortBeltEnabled = beltEnabled;
    comfortBeltMask = beltMask;
    comfortAcDryEnabled = dryEnabled;
    comfortAcDryMinutes = dryMinutes;
    comfortAcDryBlower = dryBlower;
    portEXIT_CRITICAL(&comfortMux);
  }
  return saved;
}

static void comfortRequestDryStart() {
  portENTER_CRITICAL(&comfortMux);
  comfortDryStartReq = true;
  comfortDryStopReq = false;
  portEXIT_CRITICAL(&comfortMux);
}

static void comfortRequestDryStop() {
  portENTER_CRITICAL(&comfortMux);
  comfortDryStopReq = true;
  comfortDryStartReq = false;
  portEXIT_CRITICAL(&comfortMux);
}

// 三路 RX 路径都会调用；只处理 P4_BODY 上的标准 11bit 帧。
static void comfortObserve(uint8_t bus, uint16_t id, const uint8_t *d, uint8_t dlc,
                           uint32_t nowMs) {
  if (bus != P4_BODY || d == nullptr || dlc > 8u) return;
  int8_t slot = -1;
  for (uint8_t i = 0u; i < CS_COUNT; ++i) {
    if (kComfortSlotId[i] == id) { slot = (int8_t)i; break; }
  }
  if (slot < 0) return;
  if (id == COMFORT_ID_HVAC_REQ && dlc < 5u) return;
  if (id == COMFORT_ID_HVAC_STATUS && dlc < 8u) return;
  const uint32_t now = nowMs ? nowMs : 1u;
  portENTER_CRITICAL(&comfortMux);
  ComfortSlot &s = comfortSlots[slot];
  s.rxCount++;
  const bool ownEcho = s.selfValid && s.selfMs != 0u &&
                       (uint32_t)(now - s.selfMs) <= COMFORT_SELF_ECHO_MS &&
                       s.selfDlc == dlc && memcmp(s.selfData, d, dlc) == 0;
  if (ownEcho) {
    s.selfValid = false;
    portEXIT_CRITICAL(&comfortMux);
    return;
  }
  s.seen = true;
  s.ms = now;
  s.dlc = dlc;
  memcpy(s.data, d, dlc);
  s.pending = true;
  if (id == COMFORT_ID_HVAC_REQ && dlc >= 5u) {
    comfortHvacTplValid = true;
    comfortHvacTplMs = now;
    comfortHvacTplDlc = dlc;
    memcpy(comfortHvacTplData, d, dlc);
  } else if (id == COMFORT_ID_FRONT_STATUS && dlc == 8u) {
    comfortDriverPresent = (d[0] & 0x80u) != 0u;   // VCFRONT_driverPresent (7|1)
    comfortDriverPresentMs = now;
    comfortSeed3A1 = comfortAdditiveSeedPure(d, 7u);
    comfortSeed3A1Valid = true;
  } else if (id == COMFORT_ID_SWITCH_L && dlc == 8u && (d[0] & 0x03u) == 0u) {
    comfortDriverOccRaw = (uint8_t)((d[6] >> 2) & 0x03u);  // frontOccupancySwitch
    comfortDriverOccMs = now;
  }
  portEXIT_CRITICAL(&comfortMux);
}

static void comfortService() {
  const uint32_t now = (uint32_t)millis();
  if (P4_TLSSC_NR_PRIORITY_YIELD(now)) return;
  if (!canTxBarrierMutex || xSemaphoreTake(canTxBarrierMutex, 0) != pdTRUE) return;

  const uint32_t epoch = canTxBarrierState.epoch;
  const bool bodyTxSupported = P4_COMFORT_BODY_TX_SUPPORTED();
  const uint8_t bodyFresh = (P4_BODY == p4CanBusB()) ? CAN_TX_FRESH_VH : CAN_TX_FRESH_PARTY;
  const bool transport = bodyTxSupported && !canTxAdministrativeHold && !canUsbPassive() &&
                         p4CanAllRunning() && epoch != 0u &&
                         (P4_BODY != p4CanBusB() || twaiNonSummonAdmissionOpen()) &&
                         canTxBarrierAllowsMaskedPure(canTxBarrierState, epoch, bodyFresh);

  portENTER_CRITICAL(&stateMux);
  const uint8_t gear = gear118Raw;
  const uint32_t gearMs = gear118Ms;
  portEXIT_CRITICAL(&stateMux);
  portENTER_CRITICAL(&nagCtxMux);
  const bool speedValid = nagCtx.vehicleSpeedValid && nagCtx.lastVehicleSpeedMs != 0u &&
                          (uint32_t)(now - nagCtx.lastVehicleSpeedMs) <= 500u;
  const int32_t speedX100 = speedValid ? nagPartySpeedKphX100Pure(nagCtx.vehicleSpeedRaw) : 0;
  portEXIT_CRITICAL(&nagCtxMux);
  const bool gearFresh = gearMs != 0u && (uint32_t)(now - gearMs) <= 1500u;
  const bool parkedFresh = gearFresh && gear == TESLA_GEAR_P;
  const bool speedZero = speedValid && speedX100 >= 0 && speedX100 < 100;

  uint8_t openBits = 0xFFu;
  uint32_t doorMs = 0u;
  P4_COMFORT_DOOR_SNAPSHOT(openBits, doorMs);
  const bool doorsFresh = doorMs != 0u && (uint32_t)(now - doorMs) <= 3000u;
  const bool doorsClosed = doorsFresh && openBits == 0x00u;
  const bool anyDoorOpen = doorsFresh && openBits != 0x00u;
  const bool driverDoorOpen = doorsFresh && ((openBits & 0x01u) != 0u);

  struct ComfortOut { uint8_t slot; uint8_t dlc; uint8_t data[8]; };
  ComfortOut outs[CS_COUNT] = {};
  uint8_t outCount = 0u;

  portENTER_CRITICAL(&comfortMux);
  if (comfortEpoch != epoch) {
    comfortEpoch = epoch;
    for (uint8_t i = 0u; i < CS_COUNT; ++i) {
      ComfortSlot &s = comfortSlots[i];
      s.seen = false; s.ms = 0u; s.pending = false; s.selfValid = false; s.selfMs = 0u;
    }
    comfortResetDryLocked(now);
    comfortDriverPresentMs = 0u;
    comfortDriverOccMs = 0u;
    comfortSeed3A1Valid = false;
    comfortSeed3A1 = 0u;
    comfortLastServiceMs = 0u;
    comfortDryStartReq = false;
    comfortDryStopReq = false;
  }

  const uint32_t dt = comfortLastServiceMs ? (uint32_t)(now - comfortLastServiceMs) : 0u;
  comfortLastServiceMs = now;

  ComfortSlot &hvacReqSlot = comfortSlots[CS_HVAC_REQ];
  const bool hvacTemplateFresh = hvacReqSlot.seen && hvacReqSlot.ms != 0u &&
                                 (uint32_t)(now - hvacReqSlot.ms) <= COMFORT_HVAC_MAX_AGE_MS;
  const bool hvacTemplateCached = hvacTemplateFresh ||
                                  (comfortHvacTplValid && comfortHvacTplMs != 0u &&
                                   (uint32_t)(now - comfortHvacTplMs) <= COMFORT_HVAC_TPL_CACHE_MS);
  ComfortHvacReqPure hvacReq = {};
  const bool hvacReqFresh = hvacTemplateFresh &&
                            comfortParseHvacReqPure(hvacReqSlot.data, hvacReqSlot.dlc, hvacReq);
  const bool reqAcActive = hvacReqFresh && comfortHvacAcActivePure(hvacReq);

  ComfortSlot &hvacStatSlot = comfortSlots[CS_HVAC_STATUS];
  const bool hvacStatFresh = hvacStatSlot.seen && hvacStatSlot.ms != 0u &&
                             (uint32_t)(now - hvacStatSlot.ms) <= 3000u;
  ComfortHvacStatusPure hvacStat = {};
  if (hvacStatFresh) comfortParseHvacStatusPure(hvacStatSlot.data, hvacStatSlot.dlc, hvacStat);
  const bool acRunningFb = hvacStatFresh && hvacStat.acRunning;
  const bool acRunningNow = acRunningFb || reqAcActive;

  const bool driverPresentFresh = comfortDriverPresentMs != 0u &&
                                  (uint32_t)(now - comfortDriverPresentMs) <= 3000u;
  const bool driverPresent = comfortDriverPresent;
  const bool occFresh = comfortDriverOccMs != 0u &&
                        (uint32_t)(now - comfortDriverOccMs) <= 3000u;
  const bool driverUnoccupied = occFresh && comfortDriverOccRaw == 1u;

  const bool beltActive = comfortBeltEnabled && comfortBeltMask != 0u;
  const uint8_t beltMask = comfortBeltMask;

  // AC 潮湿记忆：制冷累计 >= 30 s，之后 10 min 内允许触发
  if (acRunningNow) {
    comfortAcRunAccumMs += dt;
    if (comfortAcRunAccumMs > 600000u) comfortAcRunAccumMs = 600000u;
    if (comfortAcRunAccumMs >= COMFORT_AC_WET_MIN_MS) {
      comfortAcWet = true;
      comfortAcWetUntilMs = now + COMFORT_AC_WET_HOLD_MS;
    }
  } else if (comfortAcWet) {
    if ((int32_t)(now - comfortAcWetUntilMs) >= 0) {
      comfortAcWet = false;
      comfortAcRunAccumMs = 0u;
    }
  } else if (comfortAcRunAccumMs > 0u && dt > 60000u) {
    comfortAcRunAccumMs = 0u;
  }

  // 停车 + 关门 + 主驾离车跟踪
  if (!parkedFresh || !speedZero) {
    comfortAllClosedSinceMs = 0u;
    comfortDriverExitSeen = false;
    // 只有真正挂离 P 挡行车过，才允许本趟停车后触发一次自动干燥
    if (gearFresh && gear != TESLA_GEAR_P) {
      comfortDryCycleArmed = true;
    }
  } else {
    if (doorsClosed) {
      if (comfortAllClosedSinceMs == 0u) comfortAllClosedSinceMs = now;
    } else {
      comfortAllClosedSinceMs = 0u;
    }
    if (driverDoorOpen) comfortDriverExitSeen = true;
  }
  if (occFresh && comfortDriverOccRaw == 2u) comfortDriverExitSeen = false;

  // 手动启停请求
  if (comfortDryStopReq) {
    comfortDryStopReq = false;
    if (comfortDryPhase == COMFORT_DRY_PHASE_RUNNING) {
      comfortStopDryLocked(now, COMFORT_DRY_PHASE_ABORTED, COMFORT_DRY_REASON_STOP_USER);
    } else if (comfortHvacTplValid && comfortHvacTplDlc >= 5u) {
      // 即使状态机已不在 RUNNING，用户主动点「停止干燥」也强制发一轮关机帧
      comfortDryCycleArmed = false;
      comfortAcWet = false;
      comfortDryOffBurstLeft = COMFORT_DRY_OFF_BURST_CNT;
      comfortDryOffLastTxMs = 0u;
      comfortDryReason = COMFORT_DRY_REASON_STOP_USER;
    }
  }
  if (comfortDryStartReq) {
    comfortDryStartReq = false;
    if (comfortDryPhase != COMFORT_DRY_PHASE_RUNNING) {
      if (!bodyTxSupported || !transport) {
        comfortDryPhase = COMFORT_DRY_PHASE_IDLE;
        comfortDryReason = COMFORT_DRY_REASON_BLOCK_TRANSPORT;
      } else if (!parkedFresh || !speedZero) {
        comfortDryPhase = COMFORT_DRY_PHASE_IDLE;
        comfortDryReason = COMFORT_DRY_REASON_BLOCK_PARK;
      } else if (!hvacTemplateCached) {
        comfortDryPhase = COMFORT_DRY_PHASE_IDLE;
        comfortDryReason = COMFORT_DRY_REASON_BLOCK_TEMPLATE;
      } else {
        comfortStartDryLocked(now, comfortAcDryMinutes, true);
      }
    }
  }

  // 严格离车判定：必须曾开启主驾门下车，且主驾无人（避免人在车内误触发反复开空调）
  const bool driverAbsent = driverUnoccupied || (driverPresentFresh && !driverPresent);
  const bool driverAway = comfortDriverExitSeen && driverAbsent;
  if (comfortDryPhase == COMFORT_DRY_PHASE_RUNNING) {
    if (!transport) {
      comfortStopDryLocked(now, COMFORT_DRY_PHASE_ABORTED, COMFORT_DRY_REASON_STOP_TRANSPORT);
    } else if (!parkedFresh || !speedZero) {
      comfortStopDryLocked(now, COMFORT_DRY_PHASE_ABORTED, COMFORT_DRY_REASON_STOP_GEAR);
    } else if (anyDoorOpen) {
      comfortStopDryLocked(now, COMFORT_DRY_PHASE_ABORTED, COMFORT_DRY_REASON_STOP_DOOR);
    } else if (!hvacTemplateCached) {
      comfortStopDryLocked(now, COMFORT_DRY_PHASE_ABORTED, COMFORT_DRY_REASON_STOP_TEMPLATE);
    } else if (acRunningFb) {
      if (comfortAcFbRunSinceMs == 0u) comfortAcFbRunSinceMs = now;
      else if ((uint32_t)(now - comfortAcFbRunSinceMs) >= 5000u)
        comfortStopDryLocked(now, COMFORT_DRY_PHASE_ABORTED, COMFORT_DRY_REASON_STOP_HVAC);
    } else {
      comfortAcFbRunSinceMs = 0u;
      if ((int32_t)(now - comfortDryEndMs) >= 0)
        comfortStopDryLocked(now, COMFORT_DRY_PHASE_DONE, COMFORT_DRY_REASON_DONE);
    }
  } else {
    const bool cooldownOk = comfortLastDryEndMs == 0u ||
                            (uint32_t)(now - comfortLastDryEndMs) >= COMFORT_DRY_COOLDOWN_MS;
    const bool closedLongEnough = comfortAllClosedSinceMs != 0u &&
                                  (uint32_t)(now - comfortAllClosedSinceMs) >= COMFORT_DRY_CLOSED_HOLD_MS;
    if (comfortAcDryEnabled && comfortDryCycleArmed && transport && parkedFresh && speedZero &&
        doorsClosed && closedLongEnough && hvacTemplateCached && comfortAcWet && !acRunningNow &&
        driverAway && cooldownOk) {
      // 低电量保护：仅当已知 SOC 且低于 20% 时跳过自动干燥
      bool lowSoc = false;
      #ifdef P4_COMFORT_SOC_LOW
      lowSoc = P4_COMFORT_SOC_LOW(now);
      #endif
      if (lowSoc) {
        comfortDryReason = COMFORT_DRY_REASON_BLOCK_LOW_SOC;
        comfortDryCycleArmed = false;
        comfortLastDryEndMs = now ? now : 1u;
      } else {
        comfortStartDryLocked(now, comfortAcDryMinutes, false);
      }
    }
  }

  // 记录观测快照
  comfortParkedNow = parkedFresh;
  comfortSpeedOkNow = speedZero;
  comfortDoorsClosedNow = doorsClosed;
  comfortAcRunningNow = acRunningNow;
  comfortTransportNow = transport;
  comfortDriverAwayNow = driverAway;
  comfortAcFbSeenNow = hvacStatFresh;
  comfortAcReqFreshNow = hvacReqFresh;

  auto pushOut = [&](uint8_t slot, uint8_t dlc, const uint8_t *buf) {
    if (outCount >= CS_COUNT) return;
    outs[outCount].slot = slot;
    outs[outCount].dlc = dlc;
    memset(outs[outCount].data, 0, sizeof(outs[outCount].data));
    memcpy(outs[outCount].data, buf, dlc);
    outCount++;
  };

  if (transport) {
    if (beltActive) {
      for (uint8_t i = 0u; i < CS_HVAC_REQ; ++i) {
        ComfortSlot &s = comfortSlots[i];
        if (!s.pending) continue;
        uint8_t buf[8] = {};
        const uint8_t dlc = s.dlc;
        memcpy(buf, s.data, dlc);
        bool changed = false;
        if (i == CS_SW_L) {
          // 双闪正在执行 0x3C2 按键脉冲或原帧带双闪位时让路，避免覆盖脉冲或回显旧 bit3=1
          if (!P4_COMFORT_HAZARD_BUSY_3C2(now) && (buf[0] & 0x08u) == 0u) {
            changed = comfortPatchSwitchLeftPure(buf, dlc, beltMask);
          }
        }
        else if (i == CS_SW_R) changed = comfortPatchSwitchRightPure(buf, dlc, beltMask);
        else if (i == CS_RESTR) changed = comfortPatchRestraint31APure(buf, dlc, beltMask);
        else if (i == CS_FRONT)
          changed = comfortPatchFrontStatus3A1Pure(buf, dlc, beltMask, true);
        if (changed) pushOut(i, dlc, buf);
      }
    }
    if (comfortDryPhase == COMFORT_DRY_PHASE_RUNNING && hvacTemplateCached) {
      ComfortSlot &s = comfortSlots[CS_HVAC_REQ];
      const bool periodicDue = (comfortDryLastTxMs == 0u) ||
                               ((uint32_t)(now - comfortDryLastTxMs) >= COMFORT_DRY_TX_INTERVAL_MS);
      if (s.pending || periodicDue) {
        uint8_t buf[8] = {};
        const uint8_t dlc = s.pending ? s.dlc : comfortHvacTplDlc;
        if (dlc >= 5u && dlc <= 8u) {
          memcpy(buf, s.pending ? s.data : comfortHvacTplData, dlc);
          if (comfortPatchHvacDryPure(buf, dlc, comfortAcDryBlower)) {
            pushOut(CS_HVAC_REQ, dlc, buf);
            comfortDryLastTxMs = now;
          }
        }
      }
    } else if (comfortDryOffBurstLeft > 0u && comfortHvacTplValid && comfortHvacTplDlc >= 5u) {
      if (comfortDryOffLastTxMs == 0u || (uint32_t)(now - comfortDryOffLastTxMs) >= COMFORT_DRY_OFF_GAP_MS) {
        uint8_t buf[8] = {};
        memcpy(buf, comfortHvacTplData, comfortHvacTplDlc);
        comfortPatchHvacOffPure(buf, comfortHvacTplDlc);
        pushOut(CS_HVAC_REQ, comfortHvacTplDlc, buf);
        comfortDryOffLastTxMs = now;
        comfortDryOffBurstLeft--;
      }
    }
  }
  for (uint8_t i = 0u; i < CS_COUNT; ++i) comfortSlots[i].pending = false;
  portEXIT_CRITICAL(&comfortMux);

  for (uint8_t k = 0u; k < outCount; ++k) {
    CanFrame f = {};
    f.bus = P4_BODY;
    f.can_id = kComfortSlotId[outs[k].slot];
    f.can_dlc = outs[k].dlc;
    memcpy(f.data, outs[k].data, outs[k].dlc);
    const esp_err_t result = p4CanSendFrame(&f);
    portENTER_CRITICAL(&comfortMux);
    ComfortSlot &s = comfortSlots[outs[k].slot];
    if (result == ESP_OK) {
      s.txOk++;
      s.selfValid = true;
      s.selfMs = now;
      s.selfDlc = outs[k].dlc;
      memset(s.selfData, 0, sizeof(s.selfData));
      memcpy(s.selfData, outs[k].data, outs[k].dlc);
    } else {
      s.txFail++;
    }
    portEXIT_CRITICAL(&comfortMux);
  }
  xSemaphoreGive(canTxBarrierMutex);
}

static void comfortTask(void *) {
  for (;;) {
    comfortService();
    vTaskDelay(pdMS_TO_TICKS(5));
  }
}
