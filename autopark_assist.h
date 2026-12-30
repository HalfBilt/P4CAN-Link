#pragma once
// ───────────────────────────────────────────────────────────────────────────
// P4CAN-Fusion 自动泊车辅助模块（Autopark Assist）
// 底层实车引擎 100% 对齐 lipanlp/Tesla-P4CAN-Ultra (ultra_away_park.h)：
//
//   1. 自动泊车免安全带检测（NVS 持久化，默认关闭）
//      · 打开开关后在低速（<=15 km/h）或静止时立即生效（泊车前与泊车全程无缝保持），
//        无需先系安全带才能点开始泊车。
//      · 紧跟原车帧在 RX 路径零延迟回显覆写 0x30A (DLC 4/8)、0x40A (DLC 8)、
//        0x3A1（精确驱动帧过滤 + 双 mux +1/+1 交替检测 + 自动学习校验种子）、
//        0x3C2 mux0（+15 ms 加固）。
//
//   2. 离车泊入（仅驻留 RAM，绝不写 NVS，重启必关）
//      · 布防开启后立即全量模拟主驾在座 + 系安全带 + 关门（支持直接点中控屏开始后下车，
//        也支持 App/Web 通过 0x293 发起开始 12/1..4 或紧急中止 7）。
//      · 完整覆写 0x30A/0x40A、0x3A1（driverPresent=1, driverIsLeavingAnySpeed=0,
//        door=1, buckle=1, driverIsLeaving=0, driverUnbuckled=0）、0x3C2 mux0 (0x0A)、
//        0x102（自动学习关门极性 + 清除把手/按键标志）、0x2E1 mux0（清开门标志）。
//      · 0x293 采用高 4 位滚动计数器（d[6] >> 4）+ teslaAdditiveChecksumPure 校验，
//        50 ms (BEGIN/ABORT) / 100 ms (PARKING) 递增计数器重发。
//      · 泊车完成（0x399 bit25 持续 >=400 ms 且静止）、中止、超时或撤防后执行
//        3 轮递增计数器原厂帧无阻塞恢复，1.5 s 自动撤防，确保离车自动落锁。
// ───────────────────────────────────────────────────────────────────────────

#include <Arduino.h>
#include <Preferences.h>

#ifndef P4_TLSSC_NR_PRIORITY_YIELD
#define P4_TLSSC_NR_PRIORITY_YIELD(nowMs) (false)
#endif

static constexpr const char *AP_ASSIST_NS          = "autopark";
static constexpr const char *AP_ASSIST_KEY_BELT    = "beltFree";

static constexpr uint16_t AP_ID_DAS_STATUS         = 0x399u; // CHASSIS: DAS_status
static constexpr uint16_t AP_ID_UI_CHASSIS_CTRL    = 0x293u; // CHASSIS: UI_chassisControl
static constexpr uint16_t AP_ID_OCC_30A            = 0x30Au; // PARTY/BODY: RCM occupancy
static constexpr uint16_t AP_ID_OCC_40A            = 0x40Au; // BODY: occupancy mirror
static constexpr uint16_t AP_ID_VCFRONT_3A1        = 0x3A1u; // BODY: VCFRONT_vehicleStatus
static constexpr uint16_t AP_ID_VCLEFT_3C2         = 0x3C2u; // BODY: VCLEFT_switchStatus
static constexpr uint16_t AP_ID_DOOR_102           = 0x102u; // BODY: VCLEFT_doorStatus
static constexpr uint16_t AP_ID_VCFRONT_2E1        = 0x2E1u; // BODY: VCFRONT_status

static constexpr uint32_t AP_DAS_FRESH_MS          = 1500u;
static constexpr uint32_t AP_TPL_FRESH_MS          = 2500u;
static constexpr uint32_t AP_SIM_FRESH_MS          = 1500u;
static constexpr uint32_t AP_ECHO_GUARD_MS         = 4u;  // 精确回显窗 <4 ms，绝不吞掉 100 Hz (10 ms) 原厂 0x3A1
static constexpr uint32_t AP_CTR_ECHO_GUARD_MS     = 3u;  // 滚码回显窗 <3 ms，且含真实开门/解安全带标志时绝不丢弃
static constexpr uint32_t AP_DUAL_MUX_FRESH_MS     = 600u;
static constexpr uint32_t AP_WALKAWAY_TIMEOUT_MS   = 120000u;
static constexpr uint32_t AP_PARKED_CONFIRM_MS     = 400u;
static constexpr uint32_t AP_DONE_DISARM_MS        = 1500u;
static constexpr uint32_t AP_BEGIN_TO_PARK_MS      = 1500u;
static constexpr uint32_t AP_ABORT_HOLD_MS         = 500u;
static constexpr uint32_t AP_CMD_BEGIN_PERIOD_MS   = 50u;
static constexpr uint32_t AP_CMD_PARK_PERIOD_MS    = 100u;
static constexpr uint32_t AP_REINFORCE_DELAY_MS    = 15u;
static constexpr uint32_t AP_KEEPALIVE_MS          = 40u; // 无计数器 0x3C2/0x102 40 ms 周期保活覆写
static constexpr uint32_t AP_RESTORE_INTERVAL_MS   = 15u;
static constexpr uint8_t  AP_RESTORE_PASSES        = 3u;
static constexpr int16_t  AP_MAX_SPEED_KMH_X10     = 150;    // 15.0 km/h

enum ApWalkPhase : uint8_t {
  AP_PHASE_IDLE = 0,
  AP_PHASE_ARMED = 1,
  AP_PHASE_BEGIN = 2,
  AP_PHASE_PARKING = 3,
  AP_PHASE_DONE = 4,
  AP_PHASE_ABORTED = 5
};

enum ApReqCode : uint8_t {
  AP_REQ_NONE  = 0u,
  AP_REQ_ABORT = 7u,
  AP_REQ_BEGIN = 12u
};

struct ApFrameCache {
  bool valid = false;
  uint8_t bus = 0u;
  uint8_t dlc = 0u;
  uint32_t ms = 0u;
  uint8_t data[8] = {};
};

struct ApSeedTracker {
  bool locked = false;
  uint8_t seed = 0u;
  bool havePrev = false;
  uint8_t prevSeed = 0u;
  uint8_t prevCtr = 0u;
  uint32_t prevMs = 0u;
  uint32_t lastRxMs = 0u;
};

struct ApTxGuard {
  bool valid = false;
  uint8_t lastTxCtr = 0u;
  uint8_t lastTxDlc = 0u;
  uint32_t lastTxMs = 0u;
  uint8_t lastTxData[8] = {};
};

static portMUX_TYPE apMux = portMUX_INITIALIZER_UNLOCKED;

// 持久化配置（仅免安全带）
static bool apBeltFreeEnabled = false;

// 会话态配置（离车泊入：绝不写 NVS，重启必关）
static bool apWalkAwayArmed = false;
static uint8_t apWalkPhase = AP_PHASE_IDLE;
static uint8_t apRequest = AP_REQ_NONE;
static uint8_t apActiveDir = 0u;
static uint32_t apWalkArmedAtMs = 0u;
static uint32_t apWalkPhaseAtMs = 0u;
static uint32_t apParkedSinceMs = 0u;
static bool apSawParkedClear = false;
static uint32_t apLastCmdTxMs = 0u;
static uint32_t apAbortUntilMs = 0u;
static bool apWasSimActive = false;

// 3 轮无阻塞原厂帧恢复状态（递增滚动计数器）
static uint8_t apRestoreRemain = 0u;
static uint32_t apRestoreNextMs = 0u;

// 0x399 DAS_status 实时状态（仅 CHASSIS）
static bool apDasSeen = false;
static uint32_t apDasMs = 0u;
static bool apDasReady = false;
static bool apDasAutoParked = false;
static bool apDasWaitBrake = false;
static uint8_t apDasStateRaw = 0u;

// 分通道原厂帧缓存（永不被自身回显污染）
static ApFrameCache apStock293[P4_CAN_COUNT] = {};
static ApFrameCache apStock30a[P4_CAN_COUNT] = {};
static ApFrameCache apStock40a[P4_CAN_COUNT] = {};
static ApFrameCache apStock3a1[P4_CAN_COUNT] = {};
static ApFrameCache apStock3c2[P4_CAN_COUNT] = {};
static ApFrameCache apStock102[P4_CAN_COUNT] = {};
static ApFrameCache apStock2e1[P4_CAN_COUNT] = {};

static ApSeedTracker apSeed30a[P4_CAN_COUNT] = {};
static ApSeedTracker apSeed40a[P4_CAN_COUNT] = {};
static ApSeedTracker apSeed3a1[P4_CAN_COUNT] = {};

static uint32_t ap3a1OtherMuxMs[P4_CAN_COUNT] = {};
static bool ap3a1HaveLast[P4_CAN_COUNT] = {};
static bool ap3a1LastWasDriver[P4_CAN_COUNT] = {};
static uint8_t ap3a1LastRxCtr[P4_CAN_COUNT] = {};
static uint8_t ap3a1AltHits[P4_CAN_COUNT] = {};

static bool ap293CtrValid[P4_CAN_COUNT] = {};
static uint8_t ap293LastCtr[P4_CAN_COUNT] = {};

static ApTxGuard apGuard30a[P4_CAN_COUNT] = {};
static ApTxGuard apGuard40a[P4_CAN_COUNT] = {};
static ApTxGuard apGuard3a1[P4_CAN_COUNT] = {};
static ApTxGuard apGuard3c2[P4_CAN_COUNT] = {};
static ApTxGuard apGuard102[P4_CAN_COUNT] = {};
static ApTxGuard apGuard2e1[P4_CAN_COUNT] = {};
static uint32_t ap3c2ReinforcedMs[P4_CAN_COUNT] = {};
static uint32_t ap102ReinforcedMs[P4_CAN_COUNT] = {};

static bool apClosedLatchSwKnown = false;
static bool apClosedLatchSwVal = false;

static volatile uint32_t apTxOkTotal = 0u;
static volatile uint32_t apTxFailTotal = 0u;
static uint32_t apLastStatusNoteCode = 0u; // 0=ok,1=yl-unsupported,2=speed,3=not-ready,4=timeout,5=aborted,6=done

static inline bool apProfileSupported() {
  return !activeProfileIsYl() && activeCanBIsChassis();
}

static inline bool apVehicleLowSpeedOrParked(uint32_t now, bool &isMovingOut) {
  portENTER_CRITICAL(&vtMux);
  const bool spdFresh = (vt.speedMs != 0u && (uint32_t)(now - vt.speedMs) <= 3000u);
  const int16_t spdX10 = vt.speedKmhX10;
  portEXIT_CRITICAL(&vtMux);
  isMovingOut = spdFresh && spdX10 > 5; // > 0.5 km/h
  return !spdFresh || spdX10 <= AP_MAX_SPEED_KMH_X10;
}

// 0=关闭, 1=仅免安全带, 2=离车泊入全量模拟
static inline uint8_t apDesiredSimModeLocked(bool lowSpeedOk) {
  if (!apProfileSupported()) return 0u;
  if (apWalkAwayArmed && apWalkPhase != AP_PHASE_DONE && apWalkPhase != AP_PHASE_ABORTED) return 2u;
  if (apBeltFreeEnabled && lowSpeedOk) return 1u;
  return 0u;
}

static inline bool autoparkIsActive() {
  portENTER_CRITICAL(&apMux);
  const bool active = apWalkAwayArmed ||
                      apWalkPhase == AP_PHASE_BEGIN ||
                      apWalkPhase == AP_PHASE_PARKING ||
                      apWasSimActive ||
                      apRestoreRemain > 0u;
  portEXIT_CRITICAL(&apMux);
  return active;
}

// ─── Ultra 纯校验和与补丁工具函数 ────────────────────────────

static inline uint8_t apAdditiveSeedOf(const uint8_t *d, uint8_t ckIdx) {
  uint16_t s = 0u;
  for (uint8_t i = 0; i < ckIdx; ++i) s += d[i];
  return (uint8_t)(d[ckIdx] - (uint8_t)s);
}

static inline uint8_t apChecksumWithSeed(const uint8_t *d, uint8_t ckIdx, uint8_t seed) {
  uint16_t s = seed;
  for (uint8_t i = 0; i < ckIdx; ++i) s += d[i];
  return (uint8_t)s;
}

static inline bool apKnownSeed30a(uint8_t s) { return s == 0x0Du; }
static inline bool apKnownSeed40a(uint8_t s) { return s == 0x0Eu; }
static inline bool apKnownSeed3a1(uint8_t s) {
  return s == 0x34u || s == 0xC0u || s == 0xA4u || s == 0x14u;
}

static inline bool apAcceptSeedLocked(ApSeedTracker &st, uint8_t obsSeed, uint8_t ctr,
                                      uint32_t now, bool isKnown, uint8_t &seedOut) {
  if (st.locked) {
    if (obsSeed == st.seed) {
      st.lastRxMs = now;
      st.havePrev = true;
      st.prevSeed = obsSeed;
      st.prevCtr = ctr;
      st.prevMs = now;
      seedOut = st.seed;
      return true;
    }
    if (isKnown && (uint32_t)(now - st.lastRxMs) > 2000u) {
      st.seed = obsSeed;
      st.lastRxMs = now;
      st.havePrev = true;
      st.prevSeed = obsSeed;
      st.prevCtr = ctr;
      st.prevMs = now;
      seedOut = obsSeed;
      return true;
    }
    if (st.havePrev && ctr != st.prevCtr && obsSeed == st.prevSeed &&
        (uint32_t)(now - st.prevMs) <= 1500u) {
      st.seed = obsSeed;
      st.lastRxMs = now;
      st.prevMs = now;
      seedOut = obsSeed;
      return true;
    }
    st.havePrev = true;
    st.prevSeed = obsSeed;
    st.prevCtr = ctr;
    st.prevMs = now;
    return false;
  }
  if (isKnown) {
    st.locked = true;
    st.seed = obsSeed;
    st.havePrev = true;
    st.prevSeed = obsSeed;
    st.prevCtr = ctr;
    st.lastRxMs = now;
    st.prevMs = now;
    seedOut = obsSeed;
    return true;
  }
  if (st.havePrev && ctr != st.prevCtr && obsSeed == st.prevSeed &&
      (uint32_t)(now - st.prevMs) <= 1500u) {
    st.locked = true;
    st.seed = obsSeed;
    st.lastRxMs = now;
    st.prevMs = now;
    seedOut = obsSeed;
    return true;
  }
  st.havePrev = true;
  st.prevSeed = obsSeed;
  st.prevCtr = ctr;
  st.prevMs = now;
  return false;
}

static inline bool apIsOwnEchoLocked(const ApTxGuard &g, const uint8_t *data,
                                     uint8_t dlc, uint32_t now) {
  if (!g.valid || (uint32_t)(now - g.lastTxMs) >= AP_ECHO_GUARD_MS) return false;
  return g.lastTxDlc == dlc && memcmp(g.lastTxData, data, dlc) == 0;
}

static inline bool apIsRecentCtrEchoLocked(const ApTxGuard &g, uint8_t ctr, uint32_t now) {
  return g.valid && g.lastTxCtr == ctr && (uint32_t)(now - g.lastTxMs) < AP_CTR_ECHO_GUARD_MS;
}
static inline bool apOccNeedsPatch(const uint8_t *d, bool fullWalkAway) {
  if (fullWalkAway) return (d[0] & 0x0Fu) != 0x0Au;
  return (d[0] & 0x03u) != 0x02u;
}

static inline void apRecordGuardLocked(ApTxGuard &g, const uint8_t *data, uint8_t dlc,
                                       uint8_t ctr, uint32_t now) {
  g.valid = true;
  g.lastTxCtr = ctr;
  g.lastTxDlc = dlc;
  g.lastTxMs = now ? now : 1u;
  memcpy(g.lastTxData, data, dlc);
}

static inline bool apIs3a1DriverFrame(const uint8_t *d, uint8_t dlc) {
  if (!d || dlc != 8u) return false;
  if (d[1] == 0xFFu && d[2] == 0xFFu && d[3] == 0xFFu) return false;
  const uint8_t lo = (uint8_t)(d[6] & 0x0Fu);
  if (lo == 2u) return true;
  if ((d[0] & 0x01u) == 0u && lo <= 3u) return true;
  return false;
}

static inline bool ap3a1NeedsPatch(const uint8_t *d, bool fullWalkAway) {
  if (fullWalkAway) {
    return ((d[0] & 0x80u) == 0u) || ((d[1] & 0x20u) != 0u) ||
           ((d[3] & 0xD0u) != 0xC0u) || ((d[4] & 0x03u) != 0u);
  }
  return ((d[3] & 0x50u) != 0x40u) || ((d[4] & 0x03u) != 0u);
}

static inline bool apPatch293(uint8_t *d, uint8_t dlc, uint8_t req, uint8_t dir,
                              bool useExplicitCtr = false, uint8_t explicitCtr = 0u) {
  if (!d || dlc < 8u) return false;
  uint8_t code = 0u;
  if (req == AP_REQ_BEGIN) {
    code = (dir >= 1u && dir <= 4u) ? dir : AP_REQ_BEGIN;
  } else if (req == AP_REQ_ABORT) {
    code = AP_REQ_ABORT;
  } else {
    return false;
  }
  d[3] = (uint8_t)((d[3] & 0x0Fu) | ((code & 0x0Fu) << 4));
  const uint8_t ctr = useExplicitCtr ? (uint8_t)(explicitCtr & 0x0Fu)
                                     : (uint8_t)(((d[6] >> 4) + 1u) & 0x0Fu);
  d[6] = (uint8_t)((d[6] & 0x0Fu) | (ctr << 4));
  d[7] = teslaAdditiveChecksumPure(AP_ID_UI_CHASSIS_CTRL, d);
  return true;
}

static inline bool apPatchOccFrame(uint8_t *d, uint8_t dlc, bool fullWalkAway,
                                   bool bumpCtr, uint8_t seed, bool alwaysSync) {
  if (!d || (dlc != 4u && dlc != 8u)) return false;
  const uint8_t ckIdx = (dlc == 4u) ? 3u : 7u;
  if (apChecksumWithSeed(d, ckIdx, seed) != d[ckIdx]) return false;
  const uint8_t before0 = d[0];
  if (fullWalkAway) {
    d[0] = (uint8_t)((d[0] & 0xF8u) | 0x01u); // seat occupancy = 1
  }
  d[0] = (uint8_t)((d[0] & 0xE7u) | 0x08u);   // driver buckle = 1
  if (!alwaysSync && d[0] == before0) return false;
  if (bumpCtr) {
    const uint8_t ctrIdx = (dlc == 4u) ? 2u : 6u;
    const uint8_t ctr = (uint8_t)(((d[ctrIdx] >> 4) + 1u) & 0x0Fu);
    d[ctrIdx] = (uint8_t)((d[ctrIdx] & 0x0Fu) | (ctr << 4));
  }
  d[ckIdx] = apChecksumWithSeed(d, ckIdx, seed);
  return true;
}

static inline bool apPatch3a1WithCtr(uint8_t *d, uint8_t dlc, bool fullWalkAway,
                                     uint8_t seed, uint8_t targetCtr, bool setTargetCtr,
                                     bool bumpCtr, bool alwaysSync) {
  if (!apIs3a1DriverFrame(d, dlc)) return false;
  if (apChecksumWithSeed(d, 7u, seed) != d[7]) return false;
  uint8_t before[8];
  memcpy(before, d, 8u);
  if (fullWalkAway) {
    d[0] |= 0x80u;                                        // VCFRONT_driverPresent = 1
    d[1] &= (uint8_t)~0x20u;                              // VCFRONT_driverIsLeavingAnySpeed = 0
    d[3] = (uint8_t)((d[3] | 0xC0u) & (uint8_t)~0x10u);   // door=1, buckle=1, driverIsLeaving=0
    d[4] &= (uint8_t)~0x03u;                              // VCFRONT_driverUnbuckled = 0
  } else {
    d[3] = (uint8_t)((d[3] | 0x40u) & (uint8_t)~0x10u);   // driverBuckleStatus=1, driverIsLeaving=0
    d[4] &= (uint8_t)~0x03u;                              // VCFRONT_driverUnbuckled = 0
  }
  if (!alwaysSync && !setTargetCtr && memcmp(before, d, 8u) == 0) return false;
  if (setTargetCtr) {
    d[6] = (uint8_t)((d[6] & 0x0Fu) | ((targetCtr & 0x0Fu) << 4));
  } else if (bumpCtr) {
    const uint8_t ctr = (uint8_t)(((d[6] >> 4) + 1u) & 0x0Fu);
    d[6] = (uint8_t)((d[6] & 0x0Fu) | (ctr << 4));
  }
  d[7] = apChecksumWithSeed(d, 7u, seed);
  return true;
}

static inline bool apPatch3c2(uint8_t *d, uint8_t dlc, bool fullWalkAway, bool forceSend = false) {
  if (!d || dlc != 8u || (d[0] & 0x03u) != 0u) return false;
  const uint8_t next6 = fullWalkAway
      ? (uint8_t)((d[6] & 0xF0u) | 0x0Au)  // buckle=2, occ=2
      : (uint8_t)((d[6] & 0xFCu) | 0x02u); // buckle=2
  if (!forceSend && d[6] == next6) return false;
  d[6] = next6;
  return true;
}

static inline bool apPatch102(uint8_t *d, uint8_t dlc, bool knowLatchSw, bool closedLatchSw, bool forceSend = false) {
  if (!d || dlc != 8u) return false;
  uint8_t before[8];
  memcpy(before, d, 8u);
  d[0] = (uint8_t)((d[0] & 0xF0u) | 0x02u); // frontLatchStatus = 2 (CLOSED)
  d[1] &= (uint8_t)~0x14u;                  // clear handlePulled & relActuatorSwitch
  if (knowLatchSw) {
    d[1] = closedLatchSw ? (uint8_t)(d[1] | 0x01u) : (uint8_t)(d[1] & (uint8_t)~0x01u);
  }
  d[3] &= (uint8_t)~0x80u;                  // frontIntSwitchPressed = 0
  d[7] &= (uint8_t)~0x40u;                  // frontHandlePulledPersist = 0
  return forceSend || memcmp(before, d, 8u) != 0;
}

static inline bool apPatch2e1(uint8_t *d, uint8_t dlc) {
  if (!d || dlc != 8u || (d[0] & 0x07u) != 0u) return false;
  if ((d[6] & 0x06u) == 0u) return false;
  d[6] &= (uint8_t)~0x06u;
  return true;
}

static inline void apScheduleRestoreLocked(uint32_t now) {
  apRestoreRemain = AP_RESTORE_PASSES;
  apRestoreNextMs = now ? now : 1u;
}

// ─── 直发指定物理通道（不依赖 p4CanAllRunning，防休眠阻塞）───

static esp_err_t apSendFrameSafe(uint8_t bus, uint16_t id, uint8_t dlc, const uint8_t *data) {
  if (bus >= P4_CAN_COUNT || !data || dlc < 1u || dlc > 8u) return ESP_ERR_INVALID_ARG;
  if (P4_TLSSC_NR_PRIORITY_YIELD((uint32_t)millis())) return ESP_ERR_TIMEOUT;
  if (!canTxBarrierMutex || xSemaphoreTake(canTxBarrierMutex, pdMS_TO_TICKS(1)) != pdTRUE) {
    return ESP_ERR_TIMEOUT;
  }
  esp_err_t err = ESP_ERR_INVALID_STATE;
  if (!canTxAdministrativeHold && !canUsbPassive() &&
      p4CanHandles[bus] && p4CanOnline[bus] && canTxBarrierState.epoch != 0u &&
      (bus != p4CanBusB() || twaiNonSummonAdmissionOpen())) {
    twai_message_t f = {};
    f.identifier = id;
    f.extd = 0;
    f.rtr = 0;
    f.data_length_code = dlc;
    memcpy(f.data, data, dlc);
    err = twai_transmit_v2(p4CanHandles[bus], &f, 0);
    if (err == ESP_OK) __atomic_add_fetch(&p4CanTxAccepted[bus], 1U, __ATOMIC_RELAXED);
    else __atomic_add_fetch(&p4CanTxRejected[bus], 1U, __ATOMIC_RELAXED);
  }
  xSemaphoreGive(canTxBarrierMutex);
  return err;
}

static bool apFresh293Locked(uint32_t now, uint8_t outData[8], uint8_t &outBus, uint32_t maxAgeMs) {
  uint8_t best = 0xFFu;
  uint32_t bestMs = 0u;
  for (uint8_t b = 0; b < P4_CAN_COUNT; ++b) {
    if (!apStock293[b].valid || apStock293[b].dlc != 8u) continue;
    if ((uint32_t)(now - apStock293[b].ms) > maxAgeMs) continue;
    if (best == 0xFFu || (int32_t)(apStock293[b].ms - bestMs) > 0) {
      best = b;
      bestMs = apStock293[b].ms;
    }
  }
  if (best == 0xFFu) return false;
  outBus = best;
  memcpy(outData, apStock293[best].data, 8u);
  return true;
}

static bool apSend293Now(uint8_t bus, const uint8_t stock[8], uint8_t req, uint8_t dir,
                         uint32_t now, bool periodicResend = false) {
  if (bus >= P4_CAN_COUNT || req == AP_REQ_NONE) return false;
  uint8_t buf[8] = {};
  memcpy(buf, stock, 8u);
  uint8_t nextCtr = (uint8_t)(((stock[6] >> 4) + 1u) & 0x0Fu);
  portENTER_CRITICAL(&apMux);
  if (periodicResend && ap293CtrValid[bus]) {
    nextCtr = (uint8_t)((ap293LastCtr[bus] + 1u) & 0x0Fu);
  }
  portEXIT_CRITICAL(&apMux);
  if (!apPatch293(buf, 8u, req, dir, true, nextCtr)) return false;
  const esp_err_t e = apSendFrameSafe(bus, AP_ID_UI_CHASSIS_CTRL, 8u, buf);
  portENTER_CRITICAL(&apMux);
  if (e == ESP_OK) {
    apTxOkTotal++;
    ap293CtrValid[bus] = true;
    ap293LastCtr[bus] = nextCtr;
    apLastCmdTxMs = now ? now : 1u;
  } else {
    apTxFailTotal++;
  }
  portEXIT_CRITICAL(&apMux);
  return e == ESP_OK;
}

// 3 轮递增滚动计数器原厂帧恢复（绝不卡死总线，确保离车自动落锁）
static void apRunRestorePass(uint8_t step, uint32_t now) {
  ApFrameCache c30a[P4_CAN_COUNT] = {}, c40a[P4_CAN_COUNT] = {}, c3a1[P4_CAN_COUNT] = {};
  ApFrameCache c3c2[P4_CAN_COUNT] = {}, c102[P4_CAN_COUNT] = {}, c2e1[P4_CAN_COUNT] = {};
  uint8_t s30a[P4_CAN_COUNT] = {}, s40a[P4_CAN_COUNT] = {}, s3a1[P4_CAN_COUNT] = {};
  uint8_t bCtr30a[P4_CAN_COUNT] = {}, bCtr40a[P4_CAN_COUNT] = {}, bCtr3a1[P4_CAN_COUNT] = {};
  bool l30a[P4_CAN_COUNT] = {}, l40a[P4_CAN_COUNT] = {}, l3a1[P4_CAN_COUNT] = {};

  portENTER_CRITICAL(&apMux);
  for (uint8_t b = 0; b < P4_CAN_COUNT; ++b) {
    if (apStock30a[b].valid && (uint32_t)(now - apStock30a[b].ms) <= AP_SIM_FRESH_MS) {
      c30a[b] = apStock30a[b];
      l30a[b] = apSeed30a[b].locked;
      s30a[b] = l30a[b] ? apSeed30a[b].seed : 0x0Du;
      const uint8_t ctrIdx = (c30a[b].dlc == 4u) ? 2u : 6u;
      bCtr30a[b] = (apGuard30a[b].valid && (uint32_t)(now - apGuard30a[b].lastTxMs) <= AP_SIM_FRESH_MS)
          ? apGuard30a[b].lastTxCtr : (uint8_t)(c30a[b].data[ctrIdx] >> 4);
    }
    if (apStock40a[b].valid && (uint32_t)(now - apStock40a[b].ms) <= AP_SIM_FRESH_MS) {
      c40a[b] = apStock40a[b];
      l40a[b] = apSeed40a[b].locked;
      s40a[b] = l40a[b] ? apSeed40a[b].seed : 0x0Eu;
      bCtr40a[b] = (apGuard40a[b].valid && (uint32_t)(now - apGuard40a[b].lastTxMs) <= AP_SIM_FRESH_MS)
          ? apGuard40a[b].lastTxCtr : (uint8_t)(c40a[b].data[6] >> 4);
    }
    if (apStock3a1[b].valid && (uint32_t)(now - apStock3a1[b].ms) <= AP_SIM_FRESH_MS) {
      c3a1[b] = apStock3a1[b];
      l3a1[b] = apSeed3a1[b].locked;
      s3a1[b] = l3a1[b] ? apSeed3a1[b].seed : 0x34u;
      bCtr3a1[b] = (apGuard3a1[b].valid && (uint32_t)(now - apGuard3a1[b].lastTxMs) <= AP_SIM_FRESH_MS)
          ? apGuard3a1[b].lastTxCtr : (uint8_t)(c3a1[b].data[6] >> 4);
    }
    if (apStock3c2[b].valid && (uint32_t)(now - apStock3c2[b].ms) <= AP_SIM_FRESH_MS) c3c2[b] = apStock3c2[b];
    if (apStock102[b].valid && (uint32_t)(now - apStock102[b].ms) <= AP_SIM_FRESH_MS) c102[b] = apStock102[b];
    if (apStock2e1[b].valid && (uint32_t)(now - apStock2e1[b].ms) <= AP_SIM_FRESH_MS) c2e1[b] = apStock2e1[b];
  }
  portEXIT_CRITICAL(&apMux);

  for (uint8_t b = 0; b < P4_CAN_COUNT; ++b) {
    if (c30a[b].valid && l30a[b] && (c30a[b].dlc == 4u || c30a[b].dlc == 8u)) {
      const uint8_t ctrIdx = (c30a[b].dlc == 4u) ? 2u : 6u;
      const uint8_t ckIdx  = (c30a[b].dlc == 4u) ? 3u : 7u;
      const uint8_t ctr = (uint8_t)((bCtr30a[b] + step) & 0x0Fu);
      c30a[b].data[ctrIdx] = (uint8_t)((c30a[b].data[ctrIdx] & 0x0Fu) | (ctr << 4));
      c30a[b].data[ckIdx] = apChecksumWithSeed(c30a[b].data, ckIdx, s30a[b]);
      (void)apSendFrameSafe(b, AP_ID_OCC_30A, c30a[b].dlc, c30a[b].data);
    }
    if (c40a[b].valid && l40a[b] && c40a[b].dlc == 8u) {
      const uint8_t ctr = (uint8_t)((bCtr40a[b] + step) & 0x0Fu);
      c40a[b].data[6] = (uint8_t)((c40a[b].data[6] & 0x0Fu) | (ctr << 4));
      c40a[b].data[7] = apChecksumWithSeed(c40a[b].data, 7u, s40a[b]);
      (void)apSendFrameSafe(b, AP_ID_OCC_40A, 8u, c40a[b].data);
    }
    if (c3a1[b].valid && l3a1[b] && c3a1[b].dlc == 8u) {
      const uint8_t ctr = (uint8_t)((bCtr3a1[b] + step) & 0x0Fu);
      c3a1[b].data[6] = (uint8_t)((c3a1[b].data[6] & 0x0Fu) | (ctr << 4));
      c3a1[b].data[7] = apChecksumWithSeed(c3a1[b].data, 7u, s3a1[b]);
      (void)apSendFrameSafe(b, AP_ID_VCFRONT_3A1, 8u, c3a1[b].data);
    }
    if (c3c2[b].valid && c3c2[b].dlc == 8u) (void)apSendFrameSafe(b, AP_ID_VCLEFT_3C2, 8u, c3c2[b].data);
    if (c102[b].valid && c102[b].dlc == 8u) (void)apSendFrameSafe(b, AP_ID_DOOR_102, 8u, c102[b].data);
    if (c2e1[b].valid && c2e1[b].dlc == 8u) (void)apSendFrameSafe(b, AP_ID_VCFRONT_2E1, 8u, c2e1[b].data);
  }
}

// ─── 公共配置与控制接口（保持 100% 兼容）─────────────────────

static void apConfigLoad() {
  Preferences p;
  bool belt = false;
  if (p.begin(AP_ASSIST_NS, true)) {
    belt = p.getBool(AP_ASSIST_KEY_BELT, false);
    p.end();
  }
  portENTER_CRITICAL(&apMux);
  apBeltFreeEnabled = belt;
  apWalkAwayArmed = false;
  apWalkPhase = AP_PHASE_IDLE;
  apRequest = AP_REQ_NONE;
  portEXIT_CRITICAL(&apMux);
}

static void autoparkConfigLoad() { apConfigLoad(); }

static bool autoparkSetBeltFree(bool enable) {
  Preferences p;
  if (!p.begin(AP_ASSIST_NS, false)) return false;
  const size_t n = p.putBool(AP_ASSIST_KEY_BELT, enable);
  p.end();
  if (n == 0) return false;
  const uint32_t now = (uint32_t)millis();
  portENTER_CRITICAL(&apMux);
  const bool wasOn = apBeltFreeEnabled;
  apBeltFreeEnabled = enable;
  if (wasOn && !enable && !apWalkAwayArmed) {
    apScheduleRestoreLocked(now);
  }
  portEXIT_CRITICAL(&apMux);
  return true;
}

static bool autoparkSetWalkAwayArmed(bool armed, const char *&note) {
  note = "applied";
  if (!apProfileSupported()) {
    note = "profile-unsupported";
    return false;
  }
  const uint32_t now = (uint32_t)millis();
  uint8_t stock293[8] = {}, bus293 = 0u;
  bool sendAbortNow = false;

  portENTER_CRITICAL(&apMux);
  if (armed) {
    apWalkAwayArmed = true;
    apWalkPhase = AP_PHASE_ARMED;
    apRequest = AP_REQ_NONE;
    apActiveDir = 0u;
    apWalkArmedAtMs = now ? now : 1u;
    apWalkPhaseAtMs = apWalkArmedAtMs;
    apParkedSinceMs = 0u;
    apSawParkedClear = !apDasAutoParked;
    apRestoreRemain = 0u;
    apLastStatusNoteCode = 0u;
  } else {
    const bool needAbort = (apWalkPhase == AP_PHASE_BEGIN || apWalkPhase == AP_PHASE_PARKING);
    apWalkAwayArmed = false;
    apParkedSinceMs = 0u;
    if (needAbort) {
      apWalkPhase = AP_PHASE_ABORTED;
      apRequest = AP_REQ_ABORT;
      apWalkPhaseAtMs = now ? now : 1u;
      apAbortUntilMs = now + AP_ABORT_HOLD_MS;
      apLastCmdTxMs = 0u;
      sendAbortNow = apFresh293Locked(now, stock293, bus293, AP_TPL_FRESH_MS);
    } else {
      apWalkPhase = AP_PHASE_IDLE;
      apRequest = AP_REQ_NONE;
    }
    apScheduleRestoreLocked(now);
  }
  portEXIT_CRITICAL(&apMux);

  if (sendAbortNow) (void)apSend293Now(bus293, stock293, AP_REQ_ABORT, 0u, now, false);
  return true;
}

static bool autoparkAction(const char *action, const char *&note) {
  note = "applied";
  if (!action) { note = "bad-action"; return false; }
  if (!apProfileSupported()) { note = "profile-unsupported"; return false; }
  const uint32_t now = (uint32_t)millis();
  if (strcmp(action, "abort") == 0) {
    uint8_t stock293[8] = {}, bus293 = 0u;
    bool sendAbortNow = false;
    portENTER_CRITICAL(&apMux);
    apWalkAwayArmed = false;
    apWalkPhase = AP_PHASE_ABORTED;
    apRequest = AP_REQ_ABORT;
    apWalkPhaseAtMs = now ? now : 1u;
    apAbortUntilMs = now + AP_ABORT_HOLD_MS;
    apParkedSinceMs = 0u;
    apLastCmdTxMs = 0u;
    apLastStatusNoteCode = 5u;
    sendAbortNow = apFresh293Locked(now, stock293, bus293, AP_TPL_FRESH_MS);
    apScheduleRestoreLocked(now);
    portEXIT_CRITICAL(&apMux);
    if (sendAbortNow) (void)apSend293Now(bus293, stock293, AP_REQ_ABORT, 0u, now, false);
    return true;
  }
  if (strcmp(action, "start") == 0) {
    bool isMoving = false;
    if (!apVehicleLowSpeedOrParked(now, isMoving)) {
      note = "speed-too-high";
      portENTER_CRITICAL(&apMux);
      apLastStatusNoteCode = 2u;
      portEXIT_CRITICAL(&apMux);
      return false;
    }
    uint8_t stock293[8] = {}, bus293 = 0u;
    uint8_t dir = 0u;
    bool sendBeginNow = false;
    portENTER_CRITICAL(&apMux);
    if (!apWalkAwayArmed) {
      portEXIT_CRITICAL(&apMux);
      note = "not-armed";
      return false;
    }
    const bool dasFresh = apDasSeen && apDasMs != 0u && (uint32_t)(now - apDasMs) <= AP_DAS_FRESH_MS;
    if (!dasFresh || !apDasReady) {
      apLastStatusNoteCode = 3u;
      portEXIT_CRITICAL(&apMux);
      note = "autopark-not-ready";
      return false;
    }
    if (apFresh293Locked(now, stock293, bus293, AP_TPL_FRESH_MS)) {
      const uint8_t stockDir = (uint8_t)(stock293[3] >> 4);
      dir = (stockDir >= 1u && stockDir <= 4u) ? stockDir : 0u;
      sendBeginNow = true;
    }
    apActiveDir = dir;
    apWalkPhase = AP_PHASE_BEGIN;
    apRequest = AP_REQ_BEGIN;
    apWalkPhaseAtMs = now ? now : 1u;
    apWalkArmedAtMs = apWalkPhaseAtMs;
    apLastCmdTxMs = 0u;
    apParkedSinceMs = 0u;
    apSawParkedClear = true;
    apLastStatusNoteCode = 0u;
    portEXIT_CRITICAL(&apMux);
    if (sendBeginNow) (void)apSend293Now(bus293, stock293, AP_REQ_BEGIN, dir, now, false);
    return true;
  }
  note = "bad-action";
  return false;
}

// ─── 三路物理 CAN RX 即时观察与零延迟回显（完全对齐 Ultra）───

static void autoparkObserve(uint8_t bus, uint16_t id, const uint8_t *data, uint8_t dlc, uint32_t nowMs) {
  if (!data || bus >= P4_CAN_COUNT || dlc < 4u || dlc > 8u) return;
  const uint32_t stamp = nowMs ? nowMs : 1u;

  // 1) 0x399 DAS_status (仅 CHASSIS)
  if (bus == P4_CHASSIS && id == AP_ID_DAS_STATUS && dlc >= 4u) {
    const bool ready     = (data[3] & 0x01u) != 0u;
    const bool parked    = (data[3] & 0x02u) != 0u;
    const bool waitBrake = (data[3] & 0x04u) != 0u;
    bool isMoving = false;
    (void)apVehicleLowSpeedOrParked(stamp, isMoving);
    portENTER_CRITICAL(&apMux);
    apDasSeen       = true;
    apDasMs         = stamp;
    apDasReady      = ready;
    apDasAutoParked = parked;
    apDasWaitBrake  = waitBrake;
    apDasStateRaw   = (uint8_t)(data[0] & 0x0Fu);
    if (!parked) {
      apSawParkedClear = true;
      apParkedSinceMs = 0u;
    } else if (apParkedSinceMs == 0u) {
      apParkedSinceMs = stamp;
    }
    const bool parkedConfirmed = parked && !isMoving && apParkedSinceMs != 0u &&
        (uint32_t)(stamp - apParkedSinceMs) >= AP_PARKED_CONFIRM_MS;
    // 支持「仅开离车布防 -> 点中控屏开始 -> 直接下车」：泊车完成后自动撤防并恢复原厂帧
    if (apWalkAwayArmed && apWalkPhase == AP_PHASE_ARMED && parkedConfirmed && apSawParkedClear) {
      apWalkPhase = AP_PHASE_DONE;
      apRequest = AP_REQ_NONE;
      apWalkPhaseAtMs = stamp;
      apLastStatusNoteCode = 6u;
      apScheduleRestoreLocked(stamp);
    }
    portEXIT_CRITICAL(&apMux);
    return;
  }

  // 2) 0x293 UI_chassisControl：缓存原厂帧并在 BEGIN/PARKING/ABORTED 期间立即回显
  if (id == AP_ID_UI_CHASSIS_CTRL && dlc == 8u) {
    if (data[7] != teslaAdditiveChecksumPure(AP_ID_UI_CHASSIS_CTRL, data)) return;
    bool echoNow = false;
    uint8_t req = AP_REQ_NONE, dir = 0u;
    portENTER_CRITICAL(&apMux);
    ApFrameCache &c = apStock293[bus];
    c.valid = true; c.bus = bus; c.dlc = 8u; c.ms = stamp;
    memcpy(c.data, data, 8u);
    if (apRequest != AP_REQ_NONE &&
        ((apWalkAwayArmed && (apWalkPhase == AP_PHASE_BEGIN || apWalkPhase == AP_PHASE_PARKING)) ||
         (apWalkPhase == AP_PHASE_ABORTED && (int32_t)(stamp - apAbortUntilMs) < 0))) {
      echoNow = true;
      req = apRequest;
      dir = apActiveDir;
    }
    portEXIT_CRITICAL(&apMux);
    if (echoNow) (void)apSend293Now(bus, data, req, dir, stamp, false);
    return;
  }

  bool isMoving = false;
  const bool lowSpeedOk = apVehicleLowSpeedOrParked(stamp, isMoving);

  // 3) 0x30A (DLC 4 或 8)：自动学习种子 + 12ms 自回显保护 + 紧跟递增计数器覆写
  if (id == AP_ID_OCC_30A && (dlc == 4u || dlc == 8u)) {
    const uint8_t ctrIdx = (dlc == 4u) ? 2u : 6u;
    const uint8_t ckIdx  = (dlc == 4u) ? 3u : 7u;
    const uint8_t rxCtr  = (uint8_t)(data[ctrIdx] >> 4);
    const uint8_t obsSeed = apAdditiveSeedOf(data, ckIdx);
    uint8_t simMode = 0u, seed = 0x0Du;
    bool seedOk = false;
    portENTER_CRITICAL(&apMux);
    const uint8_t simHint30a = apDesiredSimModeLocked(lowSpeedOk);
    const bool ignoreEcho = apIsOwnEchoLocked(apGuard30a[bus], data, dlc, stamp) ||
                            (!apOccNeedsPatch(data, simHint30a == 2u) && apIsRecentCtrEchoLocked(apGuard30a[bus], rxCtr, stamp));
    if (!ignoreEcho) {
      seedOk = apAcceptSeedLocked(apSeed30a[bus], obsSeed, rxCtr, stamp, apKnownSeed30a(obsSeed), seed);
      if (seedOk) {
        ApFrameCache &c = apStock30a[bus];
        c.valid = true; c.bus = bus; c.dlc = dlc; c.ms = stamp;
        memcpy(c.data, data, dlc);
        simMode = apDesiredSimModeLocked(lowSpeedOk);
      }
    }
    portEXIT_CRITICAL(&apMux);
    if (simMode > 0u && seedOk) {
      uint8_t patched[8] = {};
      memcpy(patched, data, dlc);
      if (apPatchOccFrame(patched, dlc, simMode == 2u, true, seed, simMode == 2u)) {
        const esp_err_t e = apSendFrameSafe(bus, AP_ID_OCC_30A, dlc, patched);
        portENTER_CRITICAL(&apMux);
        if (e == ESP_OK) {
          apTxOkTotal++;
          apRecordGuardLocked(apGuard30a[bus], patched, dlc, (uint8_t)(patched[ctrIdx] >> 4), stamp);
        } else {
          apTxFailTotal++;
        }
        portEXIT_CRITICAL(&apMux);
      }
    }
    return;
  }

  // 4) 0x40A (DLC 8)：BODY 侧约束/安全带镜像帧
  if (id == AP_ID_OCC_40A && dlc == 8u) {
    const uint8_t rxCtr  = (uint8_t)(data[6] >> 4);
    const uint8_t obsSeed = apAdditiveSeedOf(data, 7u);
    uint8_t simMode = 0u, seed = 0x0Eu;
    bool seedOk = false;
    portENTER_CRITICAL(&apMux);
    const bool ignoreEcho = apIsOwnEchoLocked(apGuard40a[bus], data, 8u, stamp) ||
                            apIsRecentCtrEchoLocked(apGuard40a[bus], rxCtr, stamp);
    if (!ignoreEcho) {
      seedOk = apAcceptSeedLocked(apSeed40a[bus], obsSeed, rxCtr, stamp, apKnownSeed40a(obsSeed), seed);
      if (seedOk) {
        ApFrameCache &c = apStock40a[bus];
        c.valid = true; c.bus = bus; c.dlc = 8u; c.ms = stamp;
        memcpy(c.data, data, 8u);
        simMode = apDesiredSimModeLocked(lowSpeedOk);
      }
    }
    portEXIT_CRITICAL(&apMux);
    if (simMode > 0u && seedOk) {
      uint8_t patched[8] = {};
      memcpy(patched, data, 8u);
      if (apPatchOccFrame(patched, 8u, simMode == 2u, true, seed, simMode == 2u)) {
        const esp_err_t e = apSendFrameSafe(bus, AP_ID_OCC_40A, 8u, patched);
        portENTER_CRITICAL(&apMux);
        if (e == ESP_OK) {
          apTxOkTotal++;
          apRecordGuardLocked(apGuard40a[bus], patched, 8u, (uint8_t)(patched[6] >> 4), stamp);
        } else {
          apTxFailTotal++;
        }
        portEXIT_CRITICAL(&apMux);
      }
    }
    return;
  }

  // 5) 0x3A1 (DLC 8)：Ultra 精确驱动帧过滤 + 双 mux +1/+1 交替检测 + 自动学习种子
  if (id == AP_ID_VCFRONT_3A1 && dlc == 8u) {
    const uint8_t rxCtr   = (uint8_t)(data[6] >> 4);
    const uint8_t obsSeed = apAdditiveSeedOf(data, 7u);
    const bool isDriver   = apIs3a1DriverFrame(data, 8u);
    uint8_t simMode = 0u, seed = 0x34u, targetCtr = 0u;
    bool seedOk = false, sendPatched = false, useTargetCtr = false;
    uint8_t baseData[8] = {};

    portENTER_CRITICAL(&apMux);
    const uint8_t simHint3a1 = apDesiredSimModeLocked(lowSpeedOk);
    const bool ignoreEcho = apIsOwnEchoLocked(apGuard3a1[bus], data, 8u, stamp) ||
                            (isDriver && !ap3a1NeedsPatch(data, simHint3a1 == 2u) && apIsRecentCtrEchoLocked(apGuard3a1[bus], rxCtr, stamp));
    if (!ignoreEcho) {
      seedOk = apAcceptSeedLocked(apSeed3a1[bus], obsSeed, rxCtr, stamp, apKnownSeed3a1(obsSeed), seed);
      if (seedOk) {
        simMode = apDesiredSimModeLocked(lowSpeedOk);
        if (ap3a1HaveLast[bus] && ap3a1LastWasDriver[bus] != isDriver) {
          const uint8_t step = (uint8_t)((rxCtr - ap3a1LastRxCtr[bus]) & 0x0Fu);
          if (step == 1u) {
            if (ap3a1AltHits[bus] < 8u) ap3a1AltHits[bus]++;
          } else {
            ap3a1AltHits[bus] = 0u;
          }
        }
        ap3a1HaveLast[bus] = true;
        ap3a1LastWasDriver[bus] = isDriver;
        ap3a1LastRxCtr[bus] = rxCtr;

        const bool sharedDualMux = (ap3a1AltHits[bus] >= 2u) &&
            (ap3a1OtherMuxMs[bus] != 0u) &&
            ((uint32_t)(stamp - ap3a1OtherMuxMs[bus]) <= AP_DUAL_MUX_FRESH_MS);

        if (isDriver) {
          ApFrameCache &c = apStock3a1[bus];
          c.valid = true; c.bus = bus; c.dlc = 8u; c.ms = stamp;
          memcpy(c.data, data, 8u);
          if (simMode > 0u) {
            const bool alreadyLocked = sharedDualMux && apGuard3a1[bus].valid &&
                apGuard3a1[bus].lastTxCtr == rxCtr &&
                (uint32_t)(stamp - apGuard3a1[bus].lastTxMs) <= 150u;
            if (!sharedDualMux || (!alreadyLocked && ap3a1NeedsPatch(data, simMode == 2u))) {
              memcpy(baseData, data, 8u);
              sendPatched = true;
              useTargetCtr = false;
            }
          }
        } else {
          ap3a1OtherMuxMs[bus] = stamp;
          const bool provenNow = (ap3a1AltHits[bus] >= 2u);
          if (simMode > 0u && provenNow && apStock3a1[bus].valid &&
              (uint32_t)(stamp - apStock3a1[bus].ms) <= AP_SIM_FRESH_MS &&
              (simMode == 2u || ap3a1NeedsPatch(apStock3a1[bus].data, false))) {
            memcpy(baseData, apStock3a1[bus].data, 8u);
            sendPatched = true;
            useTargetCtr = true;
            targetCtr = (uint8_t)((rxCtr + 1u) & 0x0Fu);
          }
        }
      }
    }
    portEXIT_CRITICAL(&apMux);

    if (sendPatched) {
      if (apPatch3a1WithCtr(baseData, 8u, simMode == 2u, seed, targetCtr, useTargetCtr, !useTargetCtr, simMode == 2u)) {
        const esp_err_t e = apSendFrameSafe(bus, AP_ID_VCFRONT_3A1, 8u, baseData);
        portENTER_CRITICAL(&apMux);
        if (e == ESP_OK) {
          apTxOkTotal++;
          apRecordGuardLocked(apGuard3a1[bus], baseData, 8u, (uint8_t)(baseData[6] >> 4), stamp);
        } else {
          apTxFailTotal++;
        }
        portEXIT_CRITICAL(&apMux);
      }
    }
    return;
  }

  // 6) 0x3C2 mux0：主驾安全带/在座开关
  if (id == AP_ID_VCLEFT_3C2 && dlc == 8u && (data[0] & 0x03u) == 0u) {
    uint8_t simMode = 0u;
    portENTER_CRITICAL(&apMux);
    const bool ignoreEcho = apIsOwnEchoLocked(apGuard3c2[bus], data, 8u, stamp);
    if (!ignoreEcho) {
      ApFrameCache &c = apStock3c2[bus];
      c.valid = true; c.bus = bus; c.dlc = 8u; c.ms = stamp;
      memcpy(c.data, data, 8u);
      simMode = apDesiredSimModeLocked(lowSpeedOk);
    }
    portEXIT_CRITICAL(&apMux);
    if (simMode > 0u) {
      uint8_t patched[8] = {};
      memcpy(patched, data, 8u);
      if (apPatch3c2(patched, 8u, simMode == 2u)) {
        const esp_err_t e = apSendFrameSafe(bus, AP_ID_VCLEFT_3C2, 8u, patched);
        portENTER_CRITICAL(&apMux);
        if (e == ESP_OK) {
          apTxOkTotal++;
          apRecordGuardLocked(apGuard3c2[bus], patched, 8u, 0u, stamp);
        } else {
          apTxFailTotal++;
        }
        portEXIT_CRITICAL(&apMux);
      }
    }
    return;
  }

  // 7) 0x102 VCLEFT_doorStatus（仅离车泊入模式覆写；平时自动学习关门极性）
  if (id == AP_ID_DOOR_102 && dlc == 8u) {
    uint8_t simMode = 0u;
    bool knowSw = false, closedSw = false;
    portENTER_CRITICAL(&apMux);
    const bool ignoreEcho = apIsOwnEchoLocked(apGuard102[bus], data, 8u, stamp);
    if (!ignoreEcho) {
      ApFrameCache &c = apStock102[bus];
      c.valid = true; c.bus = bus; c.dlc = 8u; c.ms = stamp;
      memcpy(c.data, data, 8u);
      if ((data[0] & 0x0Fu) == 2u && (data[1] & 0x14u) == 0u && (data[3] & 0x80u) == 0u) {
        apClosedLatchSwKnown = true;
        apClosedLatchSwVal = (data[1] & 0x01u) != 0u;
      }
      knowSw = apClosedLatchSwKnown;
      closedSw = apClosedLatchSwVal;
      simMode = apDesiredSimModeLocked(lowSpeedOk);
    }
    portEXIT_CRITICAL(&apMux);
    if (simMode == 2u) {
      uint8_t patched[8] = {};
      memcpy(patched, data, 8u);
      if (apPatch102(patched, 8u, knowSw, closedSw)) {
        const esp_err_t e = apSendFrameSafe(bus, AP_ID_DOOR_102, 8u, patched);
        portENTER_CRITICAL(&apMux);
        if (e == ESP_OK) {
          apTxOkTotal++;
          apRecordGuardLocked(apGuard102[bus], patched, 8u, 0u, stamp);
        } else {
          apTxFailTotal++;
        }
        portEXIT_CRITICAL(&apMux);
      }
    }
    return;
  }

  // 8) 0x2E1 mux0（仅离车泊入模式覆写）
  if (id == AP_ID_VCFRONT_2E1 && dlc == 8u && (data[0] & 0x07u) == 0u) {
    uint8_t simMode = 0u;
    portENTER_CRITICAL(&apMux);
    const bool ignoreEcho = apIsOwnEchoLocked(apGuard2e1[bus], data, 8u, stamp);
    if (!ignoreEcho) {
      ApFrameCache &c = apStock2e1[bus];
      c.valid = true; c.bus = bus; c.dlc = 8u; c.ms = stamp;
      memcpy(c.data, data, 8u);
      simMode = apDesiredSimModeLocked(lowSpeedOk);
    }
    portEXIT_CRITICAL(&apMux);
    if (simMode == 2u) {
      uint8_t patched[8] = {};
      memcpy(patched, data, 8u);
      if (apPatch2e1(patched, 8u)) {
        const esp_err_t e = apSendFrameSafe(bus, AP_ID_VCFRONT_2E1, 8u, patched);
        portENTER_CRITICAL(&apMux);
        if (e == ESP_OK) {
          apTxOkTotal++;
          apRecordGuardLocked(apGuard2e1[bus], patched, 8u, 0u, stamp);
        } else {
          apTxFailTotal++;
        }
        portEXIT_CRITICAL(&apMux);
      }
    }
    return;
  }
}

// ─── 周期状态机 + +15ms 加固 + 3 轮恢复（每 2ms 运行）────────

static void autoparkService() {
  const uint32_t now = (uint32_t)millis();
  bool isMoving = false;
  const bool lowSpeedOk = apVehicleLowSpeedOrParked(now, isMoving);

  // 1) 无阻塞 3 轮原厂帧恢复
  uint8_t restoreStep = 0u;
  portENTER_CRITICAL(&apMux);
  const uint8_t simModeNow = apDesiredSimModeLocked(lowSpeedOk);
  if (apWasSimActive && simModeNow == 0u && apRestoreRemain == 0u) {
    apScheduleRestoreLocked(now);
  }
  apWasSimActive = (simModeNow > 0u);
  if (apRestoreRemain > 0u && simModeNow == 0u && (int32_t)(now - apRestoreNextMs) >= 0) {
    restoreStep = (uint8_t)((AP_RESTORE_PASSES - apRestoreRemain) + 1u);
    apRestoreRemain--;
    apRestoreNextMs = apRestoreRemain > 0u ? (now + AP_RESTORE_INTERVAL_MS) : 0u;
  }
  portEXIT_CRITICAL(&apMux);
  if (restoreStep > 0u) apRunRestorePass(restoreStep, now);

  // 2) 无计数器 0x3C2 / 0x102 +15 ms 半周期加固（对齐 Ultra）
  bool rein3c2[P4_CAN_COUNT] = {}, rein102[P4_CAN_COUNT] = {};
  uint8_t r3c2Data[P4_CAN_COUNT][8] = {}, r102Data[P4_CAN_COUNT][8] = {};
  portENTER_CRITICAL(&apMux);
  if (simModeNow > 0u) {
    const bool knowSw = apClosedLatchSwKnown;
    const bool closedSw = apClosedLatchSwVal;
    for (uint8_t b = 0; b < P4_CAN_COUNT; ++b) {
      if (apStock3c2[b].valid && apStock3c2[b].dlc == 8u &&
          (uint32_t)(now - apStock3c2[b].ms) <= AP_SIM_FRESH_MS) {
        const uint32_t age = (uint32_t)(now - apStock3c2[b].ms);
        const bool fastRein = (apStock3c2[b].ms != ap3c2ReinforcedMs[b]) && (age >= AP_REINFORCE_DELAY_MS && age <= 45u);
        const bool keepAlive = (simModeNow == 2u) && (apGuard3c2[b].valid
            ? ((uint32_t)(now - apGuard3c2[b].lastTxMs) >= AP_KEEPALIVE_MS) : (age >= AP_KEEPALIVE_MS));
        if (fastRein || keepAlive) {
          memcpy(r3c2Data[b], apStock3c2[b].data, 8u);
          if (apPatch3c2(r3c2Data[b], 8u, simModeNow == 2u, keepAlive)) {
            rein3c2[b] = true;
            if (fastRein) ap3c2ReinforcedMs[b] = apStock3c2[b].ms;
          }
        }
      }
      if (simModeNow == 2u && apStock102[b].valid && apStock102[b].dlc == 8u &&
          (uint32_t)(now - apStock102[b].ms) <= AP_SIM_FRESH_MS) {
        const uint32_t age = (uint32_t)(now - apStock102[b].ms);
        const bool fastRein = (apStock102[b].ms != ap102ReinforcedMs[b]) && (age >= AP_REINFORCE_DELAY_MS && age <= 45u);
        const bool keepAlive = apGuard102[b].valid
            ? ((uint32_t)(now - apGuard102[b].lastTxMs) >= AP_KEEPALIVE_MS) : (age >= AP_KEEPALIVE_MS);
        if (fastRein || keepAlive) {
          memcpy(r102Data[b], apStock102[b].data, 8u);
          if (apPatch102(r102Data[b], 8u, knowSw, closedSw, keepAlive)) {
            rein102[b] = true;
            if (fastRein) ap102ReinforcedMs[b] = apStock102[b].ms;
          }
        }
      }
    }
  }
  portEXIT_CRITICAL(&apMux);
  for (uint8_t b = 0; b < P4_CAN_COUNT; ++b) {
    if (rein3c2[b]) {
      const esp_err_t e = apSendFrameSafe(b, AP_ID_VCLEFT_3C2, 8u, r3c2Data[b]);
      portENTER_CRITICAL(&apMux);
      if (e == ESP_OK) { apTxOkTotal++; apRecordGuardLocked(apGuard3c2[b], r3c2Data[b], 8u, 0u, now); }
      else apTxFailTotal++;
      portEXIT_CRITICAL(&apMux);
    }
    if (rein102[b]) {
      const esp_err_t e = apSendFrameSafe(b, AP_ID_DOOR_102, 8u, r102Data[b]);
      portENTER_CRITICAL(&apMux);
      if (e == ESP_OK) { apTxOkTotal++; apRecordGuardLocked(apGuard102[b], r102Data[b], 8u, 0u, now); }
      else apTxFailTotal++;
      portEXIT_CRITICAL(&apMux);
    }
  }

  // 3) 离车泊入状态机与 0x293 周期递增计数器重发
  bool sendResend = false;
  uint8_t txBus = 0u, txReq = AP_REQ_NONE, txDir = 0u;
  uint8_t txStock[8] = {};

  portENTER_CRITICAL(&apMux);
  if (apWalkAwayArmed && isMoving) {
    apWalkArmedAtMs = now ? now : 1u; // 移动中自动续期，绝不中途撤防
  }
  if (apWalkAwayArmed && !isMoving && apWalkArmedAtMs != 0u &&
      (uint32_t)(now - apWalkArmedAtMs) >= AP_WALKAWAY_TIMEOUT_MS &&
      (apWalkPhase == AP_PHASE_ARMED || apWalkPhase == AP_PHASE_DONE || apWalkPhase == AP_PHASE_ABORTED)) {
    apWalkAwayArmed = false;
    apWalkPhase = AP_PHASE_IDLE;
    apRequest = AP_REQ_NONE;
    apLastStatusNoteCode = 4u;
    apScheduleRestoreLocked(now);
  }
  if (apWalkPhase == AP_PHASE_DONE && apWalkAwayArmed &&
      (uint32_t)(now - apWalkPhaseAtMs) >= AP_DONE_DISARM_MS) {
    apWalkAwayArmed = false;
    apWalkPhase = AP_PHASE_IDLE;
    apRequest = AP_REQ_NONE;
    apScheduleRestoreLocked(now);
  }

  const bool dasFresh = apDasSeen && apDasMs != 0u && (uint32_t)(now - apDasMs) <= AP_DAS_FRESH_MS;
  if (dasFresh && apDasAutoParked) {
    if (apParkedSinceMs == 0u) apParkedSinceMs = now ? now : 1u;
  } else {
    apParkedSinceMs = 0u;
  }
  const bool parkedConfirmed = dasFresh && apDasAutoParked && !isMoving &&
      apParkedSinceMs != 0u && (uint32_t)(now - apParkedSinceMs) >= AP_PARKED_CONFIRM_MS;

  if (apWalkPhase == AP_PHASE_BEGIN || apWalkPhase == AP_PHASE_PARKING) {
    if (parkedConfirmed) {
      apWalkPhase = AP_PHASE_DONE;
      apRequest = AP_REQ_NONE;
      apWalkPhaseAtMs = now ? now : 1u;
      apLastStatusNoteCode = 6u;
      apScheduleRestoreLocked(now);
    } else {
      if (apWalkPhase == AP_PHASE_BEGIN &&
          ((uint32_t)(now - apWalkPhaseAtMs) >= AP_BEGIN_TO_PARK_MS || isMoving)) {
        apWalkPhase = AP_PHASE_PARKING;
        apWalkPhaseAtMs = now ? now : 1u;
      }
      const uint32_t resendInt = (apWalkPhase == AP_PHASE_PARKING)
          ? AP_CMD_PARK_PERIOD_MS : AP_CMD_BEGIN_PERIOD_MS;
      if ((apLastCmdTxMs == 0u || (uint32_t)(now - apLastCmdTxMs) >= resendInt) &&
          apFresh293Locked(now, txStock, txBus, AP_TPL_FRESH_MS)) {
        sendResend = true;
        txReq = apRequest;
        txDir = apActiveDir;
      }
    }
  } else if (apWalkPhase == AP_PHASE_ABORTED && apRequest == AP_REQ_ABORT) {
    if ((int32_t)(now - apAbortUntilMs) >= 0) {
      apRequest = AP_REQ_NONE;
      apScheduleRestoreLocked(now);
    } else if ((apLastCmdTxMs == 0u || (uint32_t)(now - apLastCmdTxMs) >= AP_CMD_BEGIN_PERIOD_MS) &&
               apFresh293Locked(now, txStock, txBus, AP_TPL_FRESH_MS)) {
      sendResend = true;
      txReq = AP_REQ_ABORT;
      txDir = 0u;
    }
  }
  portEXIT_CRITICAL(&apMux);

  if (sendResend) (void)apSend293Now(txBus, txStock, txReq, txDir, now, true);
}

static void autoparkTask(void *) {
  for (;;) {
    autoparkService();
    vTaskDelay(pdMS_TO_TICKS(2));
  }
}

static const char *autoparkPhaseName(uint8_t p) {
  switch (p) {
    case AP_PHASE_ARMED:   return "armed";
    case AP_PHASE_BEGIN:   return "begin";
    case AP_PHASE_PARKING: return "parking";
    case AP_PHASE_DONE:    return "done";
    case AP_PHASE_ABORTED: return "aborted";
    default:               return "idle";
  }
}

static String autoparkStatusJson() {
  const uint32_t now = (uint32_t)millis();
  portENTER_CRITICAL(&apMux);
  const bool beltEn = apBeltFreeEnabled;
  const bool walkArmed = apWalkAwayArmed;
  const uint8_t phase = apWalkPhase;
  const bool dasFresh = apDasSeen && apDasMs != 0u && (uint32_t)(now - apDasMs) <= AP_DAS_FRESH_MS;
  const bool ready = dasFresh && apDasReady;
  const bool autoParked = dasFresh && apDasAutoParked;
  const bool waitBrake = dasFresh && apDasWaitBrake;
  const uint32_t armedLeftSec = (walkArmed && apWalkArmedAtMs != 0u &&
                                 (uint32_t)(now - apWalkArmedAtMs) < AP_WALKAWAY_TIMEOUT_MS)
                                ? ((AP_WALKAWAY_TIMEOUT_MS - (uint32_t)(now - apWalkArmedAtMs) + 999u) / 1000u)
                                : 0u;
  const uint32_t txOk = apTxOkTotal;
  const uint32_t txFail = apTxFailTotal;
  bool seen3a1 = false, seen3c2 = false, seenOcc = false, seen293 = false;
  for (uint8_t b = 0; b < P4_CAN_COUNT; ++b) {
    if (apStock3a1[b].valid && apSeed3a1[b].locked) seen3a1 = true;
    if (apStock3c2[b].valid) seen3c2 = true;
    if (apStock30a[b].valid || apStock40a[b].valid) seenOcc = true;
    if (apStock293[b].valid && (uint32_t)(now - apStock293[b].ms) <= AP_TPL_FRESH_MS) seen293 = true;
  }
  const bool tplReady = seen3a1 && seen3c2 && seenOcc;
  const uint32_t noteCode = apLastStatusNoteCode;
  portEXIT_CRITICAL(&apMux);

  String json;
  JsonWriterArduino jw(json);
  jw.boolean("ok", true);
  jw.boolean("supported", apProfileSupported());
  jw.boolean("beltFreeEnabled", beltEn);
  jw.boolean("walkAwayArmed", walkArmed);
  jw.u32("phaseCode", phase);
  jw.string("phase", autoparkPhaseName(phase));
  jw.u32("armedLeftSec", armedLeftSec);
  jw.boolean("dasFresh", dasFresh);
  jw.boolean("autoparkReady", ready);
  jw.boolean("autoParked", autoParked);
  jw.boolean("waitForBrake", waitBrake);
  jw.boolean("tplReady", tplReady);
  jw.boolean("tpl293Ready", seen293);
  jw.u32("txOk", txOk);
  jw.u32("txFail", txFail);
  jw.u32("noteCode", noteCode);
  jw.finish();
  return json;
}
