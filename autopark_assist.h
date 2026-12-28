#pragma once
// ───────────────────────────────────────────────────────────────────────────
// P4CAN-Fusion 自动泊车辅助模块（Autopark Assist）
//
// 包含两项独立功能（支持 Standard 3/Y：BODY + CHASSIS + PARTY 三总线，Model YL 自动禁用）：
//   1. 自动泊车免安全带检测（NVS 持久化，默认关闭）
//      · 仅在 CHASSIS 0x399 报告「泊车就绪 / 泊车中」且低速（<=15 km/h）时介入
//      · 仅当原车帧实际处于「未系安全带 / 报警音激活」时按需紧跟回显覆写（<2 ms 响应），
//        覆盖 PARTY/BODY 0x30A (bit3)、BODY 0x40A (bit3)、BODY 0x3A1 mux0 (b3 bit6 + 消音 + b6高4位计数器)、
//        BODY 0x3C2 mux0 (buckle=2)
//      · 退出泊车或关闭开关后执行 3 轮原厂帧无阻塞恢复
//
//   2. 离车泊入 · 实验模式（仅驻留 RAM，绝不写入 NVS，重启必关）
//      · 需手动开启本会话布防，120s 自动撤防，提供紧急中止（0x293 ABORT=7）
//      · 在免安全带基础上按需覆写主驾在座（0x30A/0x40A bit0、0x3A1 mux0 bit7、0x3C2 occ=2）
//        与车门关闭（0x102 习得关门极性、0x2E1 mux0 仅在开门标志非零时清零），
//        并对无计数器的 0x3C2 / 0x102 在 +45 ms 安全空隙做半周期加固（避开 50 ms mux1 与 100 ms 原车帧）
//      · 通过 CHASSIS 0x293 (UI_chassisControl) 发起开始（12 或车端 1..4）/ 中止（7）
//      · 泊车完成（bit25 持续 >=400ms）、中止、超时或撤防后执行 3 轮原厂帧恢复，
//        确保离车自动落锁与升窗正常工作。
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
static constexpr uint16_t AP_ID_OCC_30A            = 0x30Au; // PARTY (or BODY): RCM restraint/occupancy
static constexpr uint16_t AP_ID_OCC_40A            = 0x40Au; // BODY: restraint/occupancy mirror
static constexpr uint16_t AP_ID_VCFRONT_3A1        = 0x3A1u; // BODY: VCFRONT_vehicleStatus (mux0 only)
static constexpr uint16_t AP_ID_VCLEFT_3C2         = 0x3C2u; // BODY: VCLEFT_switchStatus (mux0 only)
static constexpr uint16_t AP_ID_DOOR_102           = 0x102u; // BODY: VCLEFT_doorStatus
static constexpr uint16_t AP_ID_VCFRONT_2E1        = 0x2E1u; // BODY: VCFRONT_status (mux0 only)

static constexpr uint32_t AP_DAS_FRESH_MS          = 1500u;
static constexpr uint32_t AP_TPL_FRESH_MS          = 2500u;
static constexpr uint32_t AP_SELF_ECHO_MS          = 220u;
static constexpr uint32_t AP_WALKAWAY_TIMEOUT_MS   = 120000u;
static constexpr uint32_t AP_PARKED_HOLD_MS        = 400u;
static constexpr uint32_t AP_BEGIN_HOLD_MS         = 4000u;
static constexpr uint32_t AP_CMD_BEGIN_PERIOD_MS   = 50u;
static constexpr uint32_t AP_CMD_PARK_PERIOD_MS    = 100u;
static constexpr uint32_t AP_MID_REINFORCE_MS      = 45u;   // 避开 50ms mux1 与 100ms 原车帧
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

struct ApTplSlot {
  bool seen = false;
  uint8_t bus = P4_BODY;
  uint32_t ms = 0;
  uint8_t dlc = 0;
  uint8_t data[8] = {};
  bool pending = false;
  bool reinforceDue = false;
  uint32_t reinforceAtMs = 0;
  uint8_t reinforceData[8] = {};
  bool selfValid = false;
  uint32_t selfMs = 0;
  uint8_t selfDlc = 0;
  uint8_t selfData[8] = {};
  uint32_t rxCount = 0;
  uint32_t txOk = 0;
  uint32_t txFail = 0;
};

static portMUX_TYPE apMux = portMUX_INITIALIZER_UNLOCKED;

// 持久化配置（仅免安全带）
static bool apBeltFreeEnabled = false;

// 会话态配置（离车泊入：绝不写 NVS，重启必关）
static bool apWalkAwayArmed = false;
static uint8_t apWalkPhase = AP_PHASE_IDLE;
static uint32_t apWalkArmedAtMs = 0;
static uint32_t apWalkPhaseAtMs = 0;
static uint32_t apParkedSinceMs = 0;
static uint32_t apLastCmdTxMs = 0;
static uint8_t apCmdStartNibble = 12u; // 默认 12 (BEGIN)，若观测到车端 1..4 则跟随
static uint8_t apAbortBurstLeft = 0;

// 3 轮无阻塞原厂帧恢复状态
static uint8_t apRestorePassesLeft = 0;
static uint32_t apRestoreLastMs = 0;
static uint8_t apRestoreMask = 0; // bit0=30A, bit1=3A1, bit2=3C2, bit3=102, bit4=2E1, bit5=40A
static bool apWasActive = false;

// 0x399 DAS_status 实时状态（仅 CHASSIS）
static bool apDasSeen = false;
static uint32_t apDasMs = 0;
static bool apDasReady = false;       // bit24 DAS_autoparkReady
static bool apDasAutoParked = false;  // bit25 DAS_autoParked
static bool apDasWaitBrake = false;   // bit26 DAS_waitForBrake
static uint8_t apDasStateRaw = 0;     // byte0 低 4 位（供参考展示）

// 模板与习得特征
static ApTplSlot apSlot30A;
static ApTplSlot apSlot40A;
static ApTplSlot apSlot3A1;
static ApTplSlot apSlot3C2;
static ApTplSlot apSlot102;
static ApTplSlot apSlot2E1;
static ApTplSlot apSlot293;

static bool apSeed30AValid = false;
static uint8_t apSeed30A = 0x0Du;     // 实测 0x03 + 0x0A = 0x0D
static bool apSeed40AValid = false;
static uint8_t apSeed40A = 0x0Eu;     // 实测 0x04 + 0x0A = 0x0E
static bool apSeed3A1Valid = false;
static uint8_t apSeed3A1 = 0x14u;     // 实测 0x14
static bool apDoor102ClosedLearned = false;
static uint8_t apDoor102ClosedBit = 0; // byte1 bit0 关门时的稳态极性
static uint8_t apCtr293 = 0;

static uint32_t apLastStatusNoteCode = 0; // 0=ok,1=yl-unsupported,2=speed,3=not-ready,4=timeout,5=aborted,6=done

static inline bool apProfileSupported() {
  return !activeProfileIsYl() && activeCanBIsChassis();
}

static inline bool autoparkIsActive() {
  portENTER_CRITICAL(&apMux);
  const bool active = apWalkAwayArmed ||
                      apWalkPhase == AP_PHASE_BEGIN ||
                      apWalkPhase == AP_PHASE_PARKING ||
                      apWasActive ||
                      apRestorePassesLeft > 0u;
  portEXIT_CRITICAL(&apMux);
  return active;
}

static inline uint8_t apSumBytes(const uint8_t *d, uint8_t n) {
  uint16_t s = 0;
  for (uint8_t i = 0; i < n; ++i) s = (uint16_t)(s + d[i]);
  return (uint8_t)(s & 0xFFu);
}

// 0x293 UI_chassisControl 校验和：(0x293低字节 + 0x293高字节 + d[0..6]) & 0xFF
static inline uint8_t apChecksum293(const uint8_t *d) {
  uint16_t s = (uint16_t)((AP_ID_UI_CHASSIS_CTRL & 0xFFu) + ((AP_ID_UI_CHASSIS_CTRL >> 8) & 0xFFu));
  for (uint8_t i = 0; i < 7u; ++i) s = (uint16_t)(s + d[i]);
  return (uint8_t)(s & 0xFFu);
}

// Tesla 加法校验和：末字节 = (sum(d[0..dlc-2]) + seed) & 0xFF
// 实车核对：0x30A seed=0x0D，0x40A seed=0x0E，0x3A1 seed=0x14
static inline void apFixAddChecksum(uint8_t *d, uint8_t dlc, uint8_t seed) {
  if (dlc < 2u || dlc > 8u) return;
  d[dlc - 1u] = (uint8_t)((apSumBytes(d, (uint8_t)(dlc - 1u)) + seed) & 0xFFu);
}

// 递增 byte6 高 4 位滚动计数器（保留低 4 位状态位不变）
static inline void apBumpHiNibbleCounter(uint8_t *d) {
  const uint8_t hi = (uint8_t)((((d[6] >> 4) + 1u) & 0x0Fu) << 4);
  d[6] = (uint8_t)((d[6] & 0x0Fu) | hi);
}

static void apConfigLoad() {
  Preferences p;
  bool belt = false;
  if (p.begin(AP_ASSIST_NS, true)) {
    belt = p.getBool(AP_ASSIST_KEY_BELT, false);
    p.end();
  }
  portENTER_CRITICAL(&apMux);
  apBeltFreeEnabled = belt;
  apWalkAwayArmed = false; // 强制启动关闭
  apWalkPhase = AP_PHASE_IDLE;
  portEXIT_CRITICAL(&apMux);
}

static void autoparkConfigLoad() { apConfigLoad(); }

static bool autoparkSetBeltFree(bool enable) {
  Preferences p;
  if (!p.begin(AP_ASSIST_NS, false)) return false;
  const size_t n = p.putBool(AP_ASSIST_KEY_BELT, enable);
  p.end();
  if (n == 0) return false;
  portENTER_CRITICAL(&apMux);
  const bool wasOn = apBeltFreeEnabled;
  apBeltFreeEnabled = enable;
  if (wasOn && !enable && !apWalkAwayArmed && apWasActive) {
    apRestorePassesLeft = AP_RESTORE_PASSES;
    apRestoreMask = 0x27u; // 30A/40A/3A1/3C2
    apRestoreLastMs = 0;
  }
  portEXIT_CRITICAL(&apMux);
  return true;
}

static void apTriggerRestoreLocked(uint8_t mask) {
  apRestorePassesLeft = AP_RESTORE_PASSES;
  apRestoreMask |= mask;
  apRestoreLastMs = 0;
}

static bool autoparkSetWalkAwayArmed(bool armed, const char *&note) {
  note = "applied";
  if (!apProfileSupported()) {
    note = "profile-unsupported";
    return false;
  }
  const uint32_t now = (uint32_t)millis();
  portENTER_CRITICAL(&apMux);
  if (armed) {
    apWalkAwayArmed = true;
    apWalkPhase = AP_PHASE_ARMED;
    apWalkArmedAtMs = now ? now : 1u;
    apWalkPhaseAtMs = apWalkArmedAtMs;
    apParkedSinceMs = 0;
    apAbortBurstLeft = 0;
    apLastStatusNoteCode = 0;
  } else {
    const bool wasActive = apWalkAwayArmed || apWalkPhase == AP_PHASE_BEGIN || apWalkPhase == AP_PHASE_PARKING;
    apWalkAwayArmed = false;
    apWalkPhase = AP_PHASE_IDLE;
    apParkedSinceMs = 0;
    if (wasActive) {
      apAbortBurstLeft = 3u;
      apTriggerRestoreLocked(0x3Fu);
    }
  }
  portEXIT_CRITICAL(&apMux);
  return true;
}

static bool autoparkAction(const char *action, const char *&note) {
  note = "applied";
  if (!action) { note = "bad-action"; return false; }
  if (!apProfileSupported()) { note = "profile-unsupported"; return false; }
  const uint32_t now = (uint32_t)millis();
  if (strcmp(action, "abort") == 0) {
    portENTER_CRITICAL(&apMux);
    apWalkAwayArmed = false;
    apWalkPhase = AP_PHASE_ABORTED;
    apWalkPhaseAtMs = now ? now : 1u;
    apParkedSinceMs = 0;
    apAbortBurstLeft = 3u;
    apLastStatusNoteCode = 5u;
    apTriggerRestoreLocked(0x3Fu);
    portEXIT_CRITICAL(&apMux);
    return true;
  }
  if (strcmp(action, "start") == 0) {
    portENTER_CRITICAL(&vtMux);
    const bool spdFresh = (vt.speedMs != 0u && (uint32_t)(now - vt.speedMs) <= 3000u);
    const int16_t spdX10 = vt.speedKmhX10;
    portEXIT_CRITICAL(&vtMux);
    if (spdFresh && spdX10 > AP_MAX_SPEED_KMH_X10) {
      note = "speed-too-high";
      portENTER_CRITICAL(&apMux);
      apLastStatusNoteCode = 2u;
      portEXIT_CRITICAL(&apMux);
      return false;
    }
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
    apWalkPhase = AP_PHASE_BEGIN;
    apWalkPhaseAtMs = now ? now : 1u;
    apWalkArmedAtMs = apWalkPhaseAtMs;
    apLastCmdTxMs = 0;
    apParkedSinceMs = 0;
    apAbortBurstLeft = 0;
    apLastStatusNoteCode = 0;
    portEXIT_CRITICAL(&apMux);
    return true;
  }
  note = "bad-action";
  return false;
}

static inline bool apCheckOwnEcho(ApTplSlot &s, const uint8_t *d, uint8_t dlc, uint32_t now) {
  if (s.selfValid && s.selfMs != 0u && (uint32_t)(now - s.selfMs) <= AP_SELF_ECHO_MS &&
      s.selfDlc == dlc && memcmp(s.selfData, d, dlc) == 0) {
    s.selfValid = false;
    return true;
  }
  return false;
}

// 挂接在三路物理 CAN RX 路径（与 comfortObserve 同级）
static void autoparkObserve(uint8_t bus, uint16_t id, const uint8_t *d, uint8_t dlc, uint32_t nowMs) {
  if (d == nullptr || dlc == 0u || dlc > 8u) return;
  const uint32_t now = nowMs ? nowMs : 1u;

  // 1) CHASSIS: 0x399 DAS_status（严格仅 CHASSIS，防 0x39B 污染）与 0x293 UI_chassisControl
  if (bus == P4_CHASSIS) {
    if (id == AP_ID_DAS_STATUS && dlc >= 4u) {
      const bool ready = (d[3] & 0x01u) != 0u;      // bit24
      const bool parked = (d[3] & 0x02u) != 0u;     // bit25
      const bool waitBrake = (d[3] & 0x04u) != 0u;  // bit26
      portENTER_CRITICAL(&apMux);
      apDasSeen = true;
      apDasMs = now;
      apDasReady = ready;
      apDasAutoParked = parked;
      apDasWaitBrake = waitBrake;
      apDasStateRaw = (uint8_t)(d[0] & 0x0Fu);
      portEXIT_CRITICAL(&apMux);
      return;
    }
    if (id == AP_ID_UI_CHASSIS_CTRL && dlc == 8u) {
      portENTER_CRITICAL(&apMux);
      apSlot293.rxCount++;
      if (!apCheckOwnEcho(apSlot293, d, dlc, now)) {
        apSlot293.seen = true;
        apSlot293.bus = P4_CHASSIS;
        apSlot293.ms = now;
        apSlot293.dlc = dlc;
        memcpy(apSlot293.data, d, dlc);
        apCtr293 = (uint8_t)(d[6] & 0x0Fu);
        const uint8_t nib = (uint8_t)((d[3] >> 4) & 0x0Fu);
        if (nib >= 1u && nib <= 4u) apCmdStartNibble = nib;
      }
      portEXIT_CRITICAL(&apMux);
      return;
    }
    return;
  }

  // 2) PARTY / BODY: 0x30A（2022 Model Y 位于 PARTY，兼容部分车型 BODY）
  if (id == AP_ID_OCC_30A && (bus == P4_PARTY || bus == P4_BODY) && (dlc == 4u || dlc == 8u)) {
    portENTER_CRITICAL(&apMux);
    apSlot30A.rxCount++;
    if (!apCheckOwnEcho(apSlot30A, d, dlc, now)) {
      apSlot30A.seen = true;
      apSlot30A.bus = bus;
      apSlot30A.ms = now;
      apSlot30A.dlc = dlc;
      memcpy(apSlot30A.data, d, dlc);
      apSlot30A.pending = true;
      if (dlc >= 2u) {
        apSeed30A = (uint8_t)((d[dlc - 1u] - apSumBytes(d, (uint8_t)(dlc - 1u))) & 0xFFu);
        apSeed30AValid = true;
      }
    }
    portEXIT_CRITICAL(&apMux);
    return;
  }

  // 3) BODY 专属：0x40A / 0x3A1(仅 mux0) / 0x3C2(仅 mux0) / 0x102 / 0x2E1(仅 mux0)
  if (bus != P4_BODY) return;

  if (id == AP_ID_OCC_40A && dlc == 8u) {
    portENTER_CRITICAL(&apMux);
    apSlot40A.rxCount++;
    if (!apCheckOwnEcho(apSlot40A, d, dlc, now)) {
      apSlot40A.seen = true;
      apSlot40A.bus = P4_BODY;
      apSlot40A.ms = now;
      apSlot40A.dlc = dlc;
      memcpy(apSlot40A.data, d, dlc);
      apSlot40A.pending = true;
      apSeed40A = (uint8_t)((d[7] - apSumBytes(d, 7u)) & 0xFFu);
      apSeed40AValid = true;
    }
    portEXIT_CRITICAL(&apMux);
    return;
  }

  // 0x3A1 严格限定 mux0 (d[0] & 0x01 == 0)，绝不触碰 mux1，防止破坏其他域控状态与 TX BIT ERROR
  if (id == AP_ID_VCFRONT_3A1 && dlc == 8u && (d[0] & 0x01u) == 0u) {
    portENTER_CRITICAL(&apMux);
    apSlot3A1.rxCount++;
    if (!apCheckOwnEcho(apSlot3A1, d, dlc, now)) {
      apSlot3A1.seen = true;
      apSlot3A1.bus = P4_BODY;
      apSlot3A1.ms = now;
      apSlot3A1.dlc = dlc;
      memcpy(apSlot3A1.data, d, dlc);
      apSlot3A1.pending = true;
      apSeed3A1 = (uint8_t)((d[7] - apSumBytes(d, 7u)) & 0xFFu);
      apSeed3A1Valid = true;
    }
    portEXIT_CRITICAL(&apMux);
    return;
  }

  if (id == AP_ID_VCLEFT_3C2 && dlc == 8u && (d[0] & 0x03u) == 0u) {
    portENTER_CRITICAL(&apMux);
    apSlot3C2.rxCount++;
    if (!apCheckOwnEcho(apSlot3C2, d, dlc, now)) {
      apSlot3C2.seen = true;
      apSlot3C2.bus = P4_BODY;
      apSlot3C2.ms = now;
      apSlot3C2.dlc = dlc;
      memcpy(apSlot3C2.data, d, dlc);
      apSlot3C2.pending = true;
    }
    portEXIT_CRITICAL(&apMux);
    return;
  }

  if (id == AP_ID_DOOR_102 && dlc == 8u) {
    portENTER_CRITICAL(&apMux);
    apSlot102.rxCount++;
    if (!apCheckOwnEcho(apSlot102, d, dlc, now)) {
      apSlot102.seen = true;
      apSlot102.bus = P4_BODY;
      apSlot102.ms = now;
      apSlot102.dlc = dlc;
      memcpy(apSlot102.data, d, dlc);
      apSlot102.pending = true;
      // 当车辆报告全门关闭时学习 0x102 byte1 bit0 的关门稳态极性
      if (!apDoor102ClosedLearned && apSlot2E1.seen && (apSlot2E1.data[6] & 0x06u) == 0u) {
        apDoor102ClosedBit = (uint8_t)(d[1] & 0x01u);
        apDoor102ClosedLearned = true;
      }
    }
    portEXIT_CRITICAL(&apMux);
    return;
  }

  if (id == AP_ID_VCFRONT_2E1 && dlc == 8u && (d[0] & 0x07u) == 0u) {
    portENTER_CRITICAL(&apMux);
    apSlot2E1.rxCount++;
    if (!apCheckOwnEcho(apSlot2E1, d, dlc, now)) {
      apSlot2E1.seen = true;
      apSlot2E1.bus = P4_BODY;
      apSlot2E1.ms = now;
      apSlot2E1.dlc = dlc;
      memcpy(apSlot2E1.data, d, dlc);
      apSlot2E1.pending = true;
    }
    portEXIT_CRITICAL(&apMux);
    return;
  }
}

static bool apSendCanFrameLocked(uint8_t bus, uint16_t id, const uint8_t *d, uint8_t dlc, ApTplSlot &slot, uint32_t now) {
  CanFrame cf = {};
  cf.bus = bus;
  cf.can_id = id;
  cf.can_dlc = dlc;
  memcpy(cf.data, d, dlc);
  const esp_err_t err = p4CanSendFrame(&cf, 0u);
  portENTER_CRITICAL(&apMux);
  if (err == ESP_OK) {
    slot.txOk++;
    slot.selfValid = true;
    slot.selfMs = now ? now : 1u;
    slot.selfDlc = dlc;
    memcpy(slot.selfData, d, dlc);
  } else {
    slot.txFail++;
  }
  portEXIT_CRITICAL(&apMux);
  return err == ESP_OK;
}

static void autoparkService() {
  const uint32_t now = (uint32_t)millis();
  if (P4_TLSSC_NR_PRIORITY_YIELD(now)) return;
  if (!apProfileSupported()) return;
  if (canTxAdministrativeHold || canUsbPassive() || !p4CanAllRunning()) return;
  if (!canTxBarrierMutex || xSemaphoreTake(canTxBarrierMutex, 0) != pdTRUE) return;

  const uint32_t epoch = canTxBarrierState.epoch;
  const bool transportOk = (epoch != 0u) &&
                           canTxBarrierAllowsMaskedPure(canTxBarrierState, epoch, CAN_TX_FRESH_BOTH);
  if (!transportOk) {
    xSemaphoreGive(canTxBarrierMutex);
    return;
  }

  // 读取车速快照（安全联锁）
  portENTER_CRITICAL(&vtMux);
  const bool spdFresh = (vt.speedMs != 0u && (uint32_t)(now - vt.speedMs) <= 3000u);
  const int16_t spdX10 = vt.speedKmhX10;
  portEXIT_CRITICAL(&vtMux);
  const bool lowSpeedOk = !spdFresh || spdX10 <= AP_MAX_SPEED_KMH_X10;

  // 状态机推进 + 待发帧快照
  bool beltActive = false;
  bool walkSimActive = false;
  bool sendCmd = false;
  uint8_t cmdNibble = 0;
  uint8_t cmdBuf[8] = {};

  bool tx30A = false, tx40A = false, tx3A1 = false, tx3C2 = false, tx102 = false, tx2E1 = false;
  uint8_t bus30A = P4_PARTY;
  uint8_t b30A[8] = {}, dlc30A = 0;
  uint8_t b40A[8] = {};
  uint8_t b3A1[8] = {};
  uint8_t b3C2[8] = {};
  uint8_t b102[8] = {};
  uint8_t b2E1[8] = {};

  portENTER_CRITICAL(&apMux);
  const bool dasFresh = apDasSeen && apDasMs != 0u && (uint32_t)(now - apDasMs) <= AP_DAS_FRESH_MS;
  const bool dasParkingOrReady = dasFresh && (apDasReady || apDasAutoParked || apDasWaitBrake || apDasStateRaw == 6u);

  // 离车泊入超时 / 高速 / 完成状态推进
  if (apWalkAwayArmed) {
    if (!lowSpeedOk) {
      apWalkAwayArmed = false;
      apWalkPhase = AP_PHASE_ABORTED;
      apLastStatusNoteCode = 2u;
      apAbortBurstLeft = 3u;
      apTriggerRestoreLocked(0x3Fu);
    } else if (apWalkArmedAtMs != 0u && (uint32_t)(now - apWalkArmedAtMs) >= AP_WALKAWAY_TIMEOUT_MS) {
      apWalkAwayArmed = false;
      apWalkPhase = AP_PHASE_IDLE;
      apLastStatusNoteCode = 4u;
      apTriggerRestoreLocked(0x3Fu);
    } else if (apWalkPhase == AP_PHASE_BEGIN) {
      if (dasFresh && (apDasAutoParked || apDasStateRaw == 6u)) {
        apWalkPhase = AP_PHASE_PARKING;
        apWalkPhaseAtMs = now;
      } else if ((uint32_t)(now - apWalkPhaseAtMs) >= AP_BEGIN_HOLD_MS) {
        apWalkPhase = AP_PHASE_PARKING;
        apWalkPhaseAtMs = now;
      }
    } else if (apWalkPhase == AP_PHASE_PARKING) {
      if (dasFresh && (apDasAutoParked || (apDasStateRaw != 6u && !apDasReady)) && gateParked) {
        if (apParkedSinceMs == 0u) apParkedSinceMs = now;
        else if ((uint32_t)(now - apParkedSinceMs) >= AP_PARKED_HOLD_MS) {
          apWalkPhase = AP_PHASE_DONE;
          apWalkAwayArmed = false;
          apLastStatusNoteCode = 6u;
          apTriggerRestoreLocked(0x3Fu);
        }
      } else {
        apParkedSinceMs = 0u;
      }
    }
  }

  walkSimActive = apWalkAwayArmed && lowSpeedOk;
  // 解除死锁：实车抓包证实 0x399 ready=1 (autoparkReady) 本身依赖主驾安全带已系；
  // 若继续等 ready=1 才覆写，泊车前永远无法触发免安全带。改为低速 (<=15 km/h) 即按需覆写，
  // 车速超过 15 km/h 或关闭开关后自动执行 3 轮原厂帧恢复。
  beltActive = apBeltFreeEnabled && !walkSimActive && lowSpeedOk;
  const bool anyActive = walkSimActive || beltActive;

  if (apWasActive && !anyActive && apRestorePassesLeft == 0u) {
    apTriggerRestoreLocked(0x3Fu);
  }
  apWasActive = anyActive;

  // 0x293 开始/中止指令节拍
  if (apAbortBurstLeft > 0u && apSlot293.seen && (uint32_t)(now - apSlot293.ms) <= AP_TPL_FRESH_MS) {
    if (apLastCmdTxMs == 0u || (uint32_t)(now - apLastCmdTxMs) >= 30u) {
      memcpy(cmdBuf, apSlot293.data, 8u);
      cmdNibble = 7u; // ABORT
      apCtr293 = (uint8_t)((apCtr293 + 1u) & 0x0Fu);
      cmdBuf[3] = (uint8_t)((cmdBuf[3] & 0x0Fu) | ((cmdNibble & 0x0Fu) << 4));
      cmdBuf[6] = (uint8_t)((cmdBuf[6] & 0xF0u) | apCtr293);
      cmdBuf[7] = apChecksum293(cmdBuf);
      sendCmd = true;
      apLastCmdTxMs = now;
      apAbortBurstLeft--;
    }
  } else if (walkSimActive && (apWalkPhase == AP_PHASE_BEGIN || apWalkPhase == AP_PHASE_PARKING) &&
             apSlot293.seen && (uint32_t)(now - apSlot293.ms) <= AP_TPL_FRESH_MS) {
    const uint32_t period = (apWalkPhase == AP_PHASE_BEGIN) ? AP_CMD_BEGIN_PERIOD_MS : AP_CMD_PARK_PERIOD_MS;
    if (apLastCmdTxMs == 0u || (uint32_t)(now - apLastCmdTxMs) >= period) {
      memcpy(cmdBuf, apSlot293.data, 8u);
      cmdNibble = apCmdStartNibble;
      apCtr293 = (uint8_t)((apCtr293 + 1u) & 0x0Fu);
      cmdBuf[3] = (uint8_t)((cmdBuf[3] & 0x0Fu) | ((cmdNibble & 0x0Fu) << 4));
      cmdBuf[6] = (uint8_t)((cmdBuf[6] & 0xF0u) | apCtr293);
      cmdBuf[7] = apChecksum293(cmdBuf);
      sendCmd = true;
      apLastCmdTxMs = now;
    }
  }

  // 3 轮无阻塞原厂帧恢复（退出/完成/撤防后）
  if (!anyActive && apRestorePassesLeft > 0u) {
    if (apRestoreLastMs == 0u || (uint32_t)(now - apRestoreLastMs) >= AP_RESTORE_INTERVAL_MS) {
      apRestoreLastMs = now;
      apRestorePassesLeft--;
      if ((apRestoreMask & 0x01u) && apSlot30A.seen && (uint32_t)(now - apSlot30A.ms) <= AP_TPL_FRESH_MS) {
        memcpy(b30A, apSlot30A.data, apSlot30A.dlc);
        dlc30A = apSlot30A.dlc;
        bus30A = apSlot30A.bus;
        if (dlc30A == 8u) {
          apBumpHiNibbleCounter(b30A);
          apFixAddChecksum(b30A, dlc30A, apSeed30AValid ? apSeed30A : 0x0Du);
        }
        tx30A = true;
      }
      if ((apRestoreMask & 0x20u) && apSlot40A.seen && (uint32_t)(now - apSlot40A.ms) <= AP_TPL_FRESH_MS) {
        memcpy(b40A, apSlot40A.data, 8u);
        apBumpHiNibbleCounter(b40A);
        apFixAddChecksum(b40A, 8u, apSeed40AValid ? apSeed40A : 0x0Eu);
        tx40A = true;
      }
      if ((apRestoreMask & 0x02u) && apSlot3A1.seen && apSeed3A1Valid && (uint32_t)(now - apSlot3A1.ms) <= AP_TPL_FRESH_MS) {
        memcpy(b3A1, apSlot3A1.data, 8u);
        apBumpHiNibbleCounter(b3A1);
        apFixAddChecksum(b3A1, 8u, apSeed3A1);
        tx3A1 = true;
      }
      if ((apRestoreMask & 0x04u) && apSlot3C2.seen && (uint32_t)(now - apSlot3C2.ms) <= AP_TPL_FRESH_MS) {
        memcpy(b3C2, apSlot3C2.data, 8u); tx3C2 = true;
      }
      if ((apRestoreMask & 0x08u) && apSlot102.seen && (uint32_t)(now - apSlot102.ms) <= AP_TPL_FRESH_MS) {
        memcpy(b102, apSlot102.data, 8u); tx102 = true;
      }
      if ((apRestoreMask & 0x10u) && apSlot2E1.seen && (uint32_t)(now - apSlot2E1.ms) <= AP_TPL_FRESH_MS) {
        memcpy(b2E1, apSlot2E1.data, 8u); tx2E1 = true;
      }
      if (apRestorePassesLeft == 0u) apRestoreMask = 0u;
    }
  } else if (anyActive) {
    // 1) 0x30A (PARTY/BODY): 主驾安全带 bit3 (0x08) + 离车泊入附带主驾在座 bit0 (0x01)
    //    仅在原车帧实际未系/离座时按需紧跟覆写，避免无谓总线冲突
    if (apSlot30A.pending && apSlot30A.seen) {
      apSlot30A.pending = false;
      const uint8_t needMask = walkSimActive ? 0x09u : 0x08u;
      if ((apSlot30A.data[0] & needMask) != needMask) {
        memcpy(b30A, apSlot30A.data, apSlot30A.dlc);
        dlc30A = apSlot30A.dlc;
        bus30A = apSlot30A.bus;
        b30A[0] = (uint8_t)(b30A[0] | needMask);
        if (dlc30A == 8u) apBumpHiNibbleCounter(b30A);
        apFixAddChecksum(b30A, dlc30A, apSeed30AValid ? apSeed30A : 0x0Du);
        tx30A = true;
      }
    }

    // 2) 0x40A (BODY): 与 0x30A 同步的车身安全带/在座镜像帧
    if (apSlot40A.pending && apSlot40A.seen) {
      apSlot40A.pending = false;
      const uint8_t needMask = walkSimActive ? 0x09u : 0x08u;
      if ((apSlot40A.data[0] & needMask) != needMask) {
        memcpy(b40A, apSlot40A.data, 8u);
        b40A[0] = (uint8_t)(b40A[0] | needMask);
        apBumpHiNibbleCounter(b40A);
        apFixAddChecksum(b40A, 8u, apSeed40AValid ? apSeed40A : 0x0Eu);
        tx40A = true;
      }
    }

    // 3) 0x3A1 mux0 (BODY): VCFRONT 主驾安全带 (b3 bit6) + 消音 (b4 low2) +（离车泊入在座 b0 bit7）
    //    严格使用 byte6 高 4 位滚动计数器，绝不破坏低 4 位与 mux1
    if (apSlot3A1.pending && apSlot3A1.seen && apSeed3A1Valid) {
      apSlot3A1.pending = false;
      const bool dirtyBelt = ((apSlot3A1.data[3] & 0x40u) == 0u) || ((apSlot3A1.data[4] & 0x03u) != 0u);
      const bool dirtyOcc = walkSimActive && ((apSlot3A1.data[0] & 0x80u) == 0u);
      if (dirtyBelt || dirtyOcc) {
        memcpy(b3A1, apSlot3A1.data, 8u);
        b3A1[3] = (uint8_t)(b3A1[3] | 0x40u);   // driver buckle = 1 (bit6)
        b3A1[4] = (uint8_t)(b3A1[4] & ~0x03u);  // clear unbuckled chime
        if (walkSimActive) b3A1[0] = (uint8_t)(b3A1[0] | 0x80u); // driverPresent
        apBumpHiNibbleCounter(b3A1);
        apFixAddChecksum(b3A1, 8u, apSeed3A1);
        tx3A1 = true;
      }
    }

    // 4) 0x3C2 mux0 (BODY): frontBuckleSwitch=2 (+ 离车泊入时 frontOccupancySwitch=2)
    if (apSlot3C2.pending && apSlot3C2.seen) {
      apSlot3C2.pending = false;
      const bool dirtyBelt = ((apSlot3C2.data[6] & 0x03u) != 0x02u);
      const bool dirtyOcc = walkSimActive && ((apSlot3C2.data[6] & 0x0Cu) != 0x08u);
      if (dirtyBelt || dirtyOcc) {
        memcpy(b3C2, apSlot3C2.data, 8u);
        b3C2[6] = (uint8_t)((b3C2[6] & ~0x03u) | 0x02u);
        if (walkSimActive) b3C2[6] = (uint8_t)((b3C2[6] & ~0x0Cu) | 0x08u);
        memcpy(apSlot3C2.reinforceData, b3C2, 8u);
        apSlot3C2.reinforceDue = true;
        apSlot3C2.reinforceAtMs = now + AP_MID_REINFORCE_MS;
        tx3C2 = true;
      } else {
        apSlot3C2.reinforceDue = false;
      }
    } else if (apSlot3C2.reinforceDue && (int32_t)(now - apSlot3C2.reinforceAtMs) >= 0) {
      apSlot3C2.reinforceDue = false;
      memcpy(b3C2, apSlot3C2.reinforceData, 8u);
      tx3C2 = true;
    }

    // 5) 仅离车泊入：0x102 关门状态 + +45ms 安全空隙加固（仅实际开门时注入）
    if (walkSimActive) {
      if (apSlot102.pending && apSlot102.seen) {
        apSlot102.pending = false;
        const uint8_t targetBit = apDoor102ClosedLearned ? (uint8_t)(apDoor102ClosedBit & 0x01u) : 0u;
        if ((apSlot102.data[1] & 0x01u) != targetBit) {
          memcpy(b102, apSlot102.data, 8u);
          b102[1] = (uint8_t)((b102[1] & ~0x01u) | targetBit);
          memcpy(apSlot102.reinforceData, b102, 8u);
          apSlot102.reinforceDue = true;
          apSlot102.reinforceAtMs = now + AP_MID_REINFORCE_MS;
          tx102 = true;
        } else {
          apSlot102.reinforceDue = false;
        }
      } else if (apSlot102.reinforceDue && (int32_t)(now - apSlot102.reinforceAtMs) >= 0) {
        apSlot102.reinforceDue = false;
        memcpy(b102, apSlot102.reinforceData, 8u);
        tx102 = true;
      }

      // 6) 仅离车泊入：0x2E1 mux0 仅在 anyClosureOpen / anyDoorOpen 非零时清零，避免门关时盲发撞帧
      if (apSlot2E1.pending && apSlot2E1.seen) {
        apSlot2E1.pending = false;
        if ((apSlot2E1.data[6] & 0x06u) != 0u) {
          memcpy(b2E1, apSlot2E1.data, 8u);
          b2E1[6] = (uint8_t)(b2E1[6] & ~0x06u);
          tx2E1 = true;
        }
      }
    }
  }
  portEXIT_CRITICAL(&apMux);

  // 在屏障锁内完成安全发帧
  if (sendCmd) (void)apSendCanFrameLocked(P4_CHASSIS, AP_ID_UI_CHASSIS_CTRL, cmdBuf, 8u, apSlot293, now);
  if (tx30A)   (void)apSendCanFrameLocked(bus30A, AP_ID_OCC_30A, b30A, dlc30A, apSlot30A, now);
  if (tx40A)   (void)apSendCanFrameLocked(P4_BODY, AP_ID_OCC_40A, b40A, 8u, apSlot40A, now);
  if (tx3A1)   (void)apSendCanFrameLocked(P4_BODY, AP_ID_VCFRONT_3A1, b3A1, 8u, apSlot3A1, now);
  if (tx3C2)   (void)apSendCanFrameLocked(P4_BODY, AP_ID_VCLEFT_3C2, b3C2, 8u, apSlot3C2, now);
  if (tx102)   (void)apSendCanFrameLocked(P4_BODY, AP_ID_DOOR_102, b102, 8u, apSlot102, now);
  if (tx2E1)   (void)apSendCanFrameLocked(P4_BODY, AP_ID_VCFRONT_2E1, b2E1, 8u, apSlot2E1, now);

  xSemaphoreGive(canTxBarrierMutex);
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
  const uint32_t txOk = apSlot30A.txOk + apSlot40A.txOk + apSlot3A1.txOk + apSlot3C2.txOk +
                        apSlot102.txOk + apSlot2E1.txOk + apSlot293.txOk;
  const uint32_t txFail = apSlot30A.txFail + apSlot40A.txFail + apSlot3A1.txFail + apSlot3C2.txFail +
                          apSlot102.txFail + apSlot2E1.txFail + apSlot293.txFail;
  const bool tplReady = apSlot3A1.seen && apSeed3A1Valid && apSlot3C2.seen && (apSlot30A.seen || apSlot40A.seen);
  const bool tpl293 = apSlot293.seen && (uint32_t)(now - apSlot293.ms) <= AP_TPL_FRESH_MS;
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
  jw.boolean("tpl293Ready", tpl293);
  jw.u32("txOk", txOk);
  jw.u32("txFail", txFail);
  jw.u32("noteCode", noteCode);
  jw.finish();
  return json;
}
