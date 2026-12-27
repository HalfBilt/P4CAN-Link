#pragma once
// ───────────────────────────────────────────────────────────────────────────
// P4CAN-Fusion 自动泊车辅助模块（Autopark Assist）
//
// 包含两项独立功能（均仅支持 Standard 3/Y：BODY + CHASSIS 双总线，Model YL 自动禁用）：
//   1. 自动泊车免安全带检测（NVS 持久化，默认关闭）
//      · 仅在 CHASSIS 0x399 报告「泊车就绪 / 泊车中」且低速（<=15 km/h）时介入
//      · 仅对 BODY 0x30A / 0x3A1 / 0x3C2 做主驾安全带回显改写
//      · 退出泊车或关闭开关后执行 3 轮原厂帧无阻塞恢复
//
//   2. 离车泊入 · 实验模式（仅驻留 RAM，绝不写入 NVS，重启必关）
//      · 需手动开启本会话布防，120s 自动撤防，提供紧急中止（0x293 ABORT=7）
//      · 参考 Tesla-P4CAN-Ultra ultra_away_park.h：
//        - 仅从 CHASSIS 0x399 读取 bit24(autoparkReady)/bit25(autoParked)/bit26(waitForBrake)
//        - 5 帧回显改写（0x30A / 0x3A1 习得校验种子 / 0x3C2 / 0x102 习得关门极性 / 0x2E1）
//          并对无计数器的 0x3C2 / 0x102 在 +15ms 做半周期加固
//        - 通过 CHASSIS 0x293 (UI_chassisControl) 发起开始（12 或车端 1..4）/ 中止（7）
//        - 泊车完成（bit25 持续 >=400ms）、中止、超时或撤防后执行 3 轮原厂帧恢复，
//          确保离车自动落锁与升窗正常工作。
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
static constexpr uint16_t AP_ID_OCC_30A            = 0x30Au; // BODY: restraint/occupancy
static constexpr uint16_t AP_ID_VCFRONT_3A1        = 0x3A1u; // BODY: VCFRONT_vehicleStatus
static constexpr uint16_t AP_ID_VCLEFT_3C2         = 0x3C2u; // BODY: VCLEFT_switchStatus
static constexpr uint16_t AP_ID_DOOR_102           = 0x102u; // BODY: VCLEFT_doorStatus
static constexpr uint16_t AP_ID_VCFRONT_2E1        = 0x2E1u; // BODY: VCFRONT_status

static constexpr uint32_t AP_DAS_FRESH_MS          = 1500u;
static constexpr uint32_t AP_TPL_FRESH_MS          = 2500u;
static constexpr uint32_t AP_SELF_ECHO_MS          = 220u;
static constexpr uint32_t AP_WALKAWAY_TIMEOUT_MS   = 120000u;
static constexpr uint32_t AP_PARKED_HOLD_MS        = 400u;
static constexpr uint32_t AP_BEGIN_HOLD_MS         = 4000u;
static constexpr uint32_t AP_CMD_BEGIN_PERIOD_MS   = 50u;
static constexpr uint32_t AP_CMD_PARK_PERIOD_MS    = 100u;
static constexpr uint32_t AP_MID_REINFORCE_MS      = 15u;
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
static uint8_t apRestoreMask = 0; // bit0=30A, bit1=3A1, bit2=3C2, bit3=102, bit4=2E1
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
static ApTplSlot apSlot3A1;
static ApTplSlot apSlot3C2;
static ApTplSlot apSlot102;
static ApTplSlot apSlot2E1;
static ApTplSlot apSlot293;

static bool apSeed3A1Valid = false;
static uint8_t apSeed3A1 = 0;
static bool apDoor102ClosedLearned = false;
static uint8_t apDoor102ClosedBit = 0; // byte1 bit0 关门时的稳态极性
static uint8_t apCtr3A1 = 0;
static uint8_t apCtr293 = 0;

static uint32_t apLastStatusNoteCode = 0; // 0=ok,1=yl-unsupported,2=speed,3=not-ready,4=timeout,5=aborted,6=done

static inline bool apProfileSupported() {
  return !activeProfileIsYl() && activeCanBIsChassis();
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

// 0x30A 校验和：所有字节求和低 8 位 == 0x0D（末字节为校验和）
static inline void apFixChecksum30A(uint8_t *d, uint8_t dlc) {
  if (dlc < 2u || dlc > 8u) return;
  uint8_t s = apSumBytes(d, (uint8_t)(dlc - 1u));
  d[dlc - 1u] = (uint8_t)((0x0Du - s) & 0xFFu);
}

static inline void apFixChecksum3A1(uint8_t *d, uint8_t seed) {
  d[7] = (uint8_t)((apSumBytes(d, 7u) + seed) & 0xFFu);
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
  const uint32_t now = (uint32_t)millis();
  portENTER_CRITICAL(&apMux);
  const bool wasOn = apBeltFreeEnabled;
  apBeltFreeEnabled = enable;
  if (wasOn && !enable && !apWalkAwayArmed && apWasActive) {
    apRestorePassesLeft = AP_RESTORE_PASSES;
    apRestoreMask = 0x07u; // 30A/3A1/3C2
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
      apTriggerRestoreLocked(0x1Fu);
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
    apTriggerRestoreLocked(0x1Fu);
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

  // 2) BODY: 0x30A / 0x3A1 / 0x3C2(mux0) / 0x102 / 0x2E1(mux0)
  if (bus != P4_BODY) return;

  if (id == AP_ID_OCC_30A && (dlc == 4u || dlc == 8u)) {
    portENTER_CRITICAL(&apMux);
    apSlot30A.rxCount++;
    if (!apCheckOwnEcho(apSlot30A, d, dlc, now)) {
      apSlot30A.seen = true;
      apSlot30A.ms = now;
      apSlot30A.dlc = dlc;
      memcpy(apSlot30A.data, d, dlc);
      apSlot30A.pending = true;
    }
    portEXIT_CRITICAL(&apMux);
    return;
  }

  if (id == AP_ID_VCFRONT_3A1 && dlc == 8u) {
    portENTER_CRITICAL(&apMux);
    apSlot3A1.rxCount++;
    if (!apCheckOwnEcho(apSlot3A1, d, dlc, now)) {
      apSlot3A1.seen = true;
      apSlot3A1.ms = now;
      apSlot3A1.dlc = dlc;
      memcpy(apSlot3A1.data, d, dlc);
      apSlot3A1.pending = true;
      apSeed3A1 = (uint8_t)((d[7] - apSumBytes(d, 7u)) & 0xFFu);
      apSeed3A1Valid = true;
      apCtr3A1 = (uint8_t)(d[6] & 0x0Fu);
    }
    portEXIT_CRITICAL(&apMux);
    return;
  }

  if (id == AP_ID_VCLEFT_3C2 && dlc == 8u && (d[0] & 0x03u) == 0u) {
    portENTER_CRITICAL(&apMux);
    apSlot3C2.rxCount++;
    if (!apCheckOwnEcho(apSlot3C2, d, dlc, now)) {
      apSlot3C2.seen = true;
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
      apSlot102.ms = now;
      apSlot102.dlc = dlc;
      memcpy(apSlot102.data, d, dlc);
      apSlot102.pending = true;
      // 当车辆报告全门关闭且处于低速/驻车外时学习 0x102 byte1 bit0 的关门极性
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

  bool tx30A = false, tx3A1 = false, tx3C2 = false, tx102 = false, tx2E1 = false;
  uint8_t b30A[8] = {}, dlc30A = 0;
  uint8_t b3A1[8] = {};
  uint8_t b3C2[8] = {};
  uint8_t b102[8] = {};
  uint8_t b2E1[8] = {};

  portENTER_CRITICAL(&apMux);
  const bool dasFresh = apDasSeen && apDasMs != 0u && (uint32_t)(now - apDasMs) <= AP_DAS_FRESH_MS;
  const bool dasParkingOrReady = dasFresh && (apDasReady || apDasAutoParked || apDasWaitBrake);

  // 离车泊入超时 / 高速 / 完成状态推进
  if (apWalkAwayArmed) {
    if (!lowSpeedOk) {
      apWalkAwayArmed = false;
      apWalkPhase = AP_PHASE_ABORTED;
      apLastStatusNoteCode = 2u;
      apAbortBurstLeft = 3u;
      apTriggerRestoreLocked(0x1Fu);
    } else if (apWalkArmedAtMs != 0u && (uint32_t)(now - apWalkArmedAtMs) >= AP_WALKAWAY_TIMEOUT_MS) {
      apWalkAwayArmed = false;
      apWalkPhase = AP_PHASE_IDLE;
      apLastStatusNoteCode = 4u;
      apTriggerRestoreLocked(0x1Fu);
    } else if (apWalkPhase == AP_PHASE_BEGIN) {
      if (dasFresh && apDasAutoParked) {
        apWalkPhase = AP_PHASE_PARKING;
        apWalkPhaseAtMs = now;
      } else if ((uint32_t)(now - apWalkPhaseAtMs) >= AP_BEGIN_HOLD_MS) {
        apWalkPhase = AP_PHASE_PARKING;
        apWalkPhaseAtMs = now;
      }
    } else if (apWalkPhase == AP_PHASE_PARKING) {
      if (dasFresh && apDasAutoParked && gateParked) {
        if (apParkedSinceMs == 0u) apParkedSinceMs = now;
        else if ((uint32_t)(now - apParkedSinceMs) >= AP_PARKED_HOLD_MS) {
          apWalkPhase = AP_PHASE_DONE;
          apWalkAwayArmed = false;
          apLastStatusNoteCode = 6u;
          apTriggerRestoreLocked(0x1Fu);
        }
      } else {
        apParkedSinceMs = 0u;
      }
    }
  }

  walkSimActive = apWalkAwayArmed && lowSpeedOk;
  beltActive = apBeltFreeEnabled && !walkSimActive && lowSpeedOk && dasParkingOrReady;
  const bool anyActive = walkSimActive || beltActive;

  if (apWasActive && !anyActive && apRestorePassesLeft == 0u) {
    apTriggerRestoreLocked(0x1Fu);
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
        memcpy(b30A, apSlot30A.data, apSlot30A.dlc); dlc30A = apSlot30A.dlc; tx30A = true;
      }
      if ((apRestoreMask & 0x02u) && apSlot3A1.seen && apSeed3A1Valid && (uint32_t)(now - apSlot3A1.ms) <= AP_TPL_FRESH_MS) {
        memcpy(b3A1, apSlot3A1.data, 8u);
        apCtr3A1 = (uint8_t)((apCtr3A1 + 1u) & 0x0Fu);
        b3A1[6] = (uint8_t)((b3A1[6] & 0xF0u) | apCtr3A1);
        apFixChecksum3A1(b3A1, apSeed3A1);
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
    // 1) 0x30A: 主驾安全带 + 离车泊入时附带主驾在座
    if (apSlot30A.pending && apSlot30A.seen) {
      apSlot30A.pending = false;
      memcpy(b30A, apSlot30A.data, apSlot30A.dlc);
      dlc30A = apSlot30A.dlc;
      b30A[0] = (uint8_t)(b30A[0] | 0x02u); // driver buckle latched
      if (walkSimActive) b30A[0] = (uint8_t)(b30A[0] | 0x01u); // driver occupied
      apFixChecksum30A(b30A, dlc30A);
      tx30A = true;
    }

    // 2) 0x3A1: VCFRONT_vehicleStatus 主驾安全带 + 消音 +（离车泊入时在座）
    if (apSlot3A1.pending && apSlot3A1.seen && apSeed3A1Valid) {
      apSlot3A1.pending = false;
      memcpy(b3A1, apSlot3A1.data, 8u);
      b3A1[3] = (uint8_t)(b3A1[3] | 0x40u);   // driver buckle = 1 (bit6)
      b3A1[4] = (uint8_t)(b3A1[4] & ~0x03u);  // clear unbuckled chime
      if (walkSimActive) b3A1[0] = (uint8_t)(b3A1[0] | 0x80u); // driverPresent
      apCtr3A1 = (uint8_t)((apCtr3A1 + 1u) & 0x0Fu);
      b3A1[6] = (uint8_t)((b3A1[6] & 0xF0u) | apCtr3A1);
      apFixChecksum3A1(b3A1, apSeed3A1);
      tx3A1 = true;
    }

    // 3) 0x3C2 mux0: frontBuckleSwitch=2 (+ 离车泊入时 frontOccupancySwitch=2)
    if (apSlot3C2.pending && apSlot3C2.seen) {
      apSlot3C2.pending = false;
      memcpy(b3C2, apSlot3C2.data, 8u);
      b3C2[6] = (uint8_t)((b3C2[6] & ~0x03u) | 0x02u);
      if (walkSimActive) {
        b3C2[6] = (uint8_t)((b3C2[6] & ~0x0Cu) | 0x08u);
        memcpy(apSlot3C2.reinforceData, b3C2, 8u);
        apSlot3C2.reinforceDue = true;
        apSlot3C2.reinforceAtMs = now + AP_MID_REINFORCE_MS;
      }
      tx3C2 = true;
    } else if (walkSimActive && apSlot3C2.reinforceDue && (int32_t)(now - apSlot3C2.reinforceAtMs) >= 0) {
      apSlot3C2.reinforceDue = false;
      memcpy(b3C2, apSlot3C2.reinforceData, 8u);
      tx3C2 = true;
    }

    // 4) 仅离车泊入：0x102 关门状态 + +15ms 加固
    if (walkSimActive) {
      if (apSlot102.pending && apSlot102.seen) {
        apSlot102.pending = false;
        memcpy(b102, apSlot102.data, 8u);
        if (apDoor102ClosedLearned) {
          b102[1] = (uint8_t)((b102[1] & ~0x01u) | (apDoor102ClosedBit & 0x01u));
        } else {
          b102[1] = (uint8_t)(b102[1] & ~0x01u);
        }
        memcpy(apSlot102.reinforceData, b102, 8u);
        apSlot102.reinforceDue = true;
        apSlot102.reinforceAtMs = now + AP_MID_REINFORCE_MS;
        tx102 = true;
      } else if (apSlot102.reinforceDue && (int32_t)(now - apSlot102.reinforceAtMs) >= 0) {
        apSlot102.reinforceDue = false;
        memcpy(b102, apSlot102.reinforceData, 8u);
        tx102 = true;
      }

      // 5) 仅离车泊入：0x2E1 mux0 清除 anyClosureOpen / anyDoorOpen
      if (apSlot2E1.pending && apSlot2E1.seen) {
        apSlot2E1.pending = false;
        memcpy(b2E1, apSlot2E1.data, 8u);
        b2E1[6] = (uint8_t)(b2E1[6] & ~0x06u);
        tx2E1 = true;
      }
    }
  }
  portEXIT_CRITICAL(&apMux);

  // 在屏障锁内完成安全发帧
  if (sendCmd) (void)apSendCanFrameLocked(P4_CHASSIS, AP_ID_UI_CHASSIS_CTRL, cmdBuf, 8u, apSlot293, now);
  if (tx30A)   (void)apSendCanFrameLocked(P4_BODY, AP_ID_OCC_30A, b30A, dlc30A, apSlot30A, now);
  if (tx3A1)   (void)apSendCanFrameLocked(P4_BODY, AP_ID_VCFRONT_3A1, b3A1, 8u, apSlot3A1, now);
  if (tx3C2)   (void)apSendCanFrameLocked(P4_BODY, AP_ID_VCLEFT_3C2, b3C2, 8u, apSlot3C2, now);
  if (tx102)   (void)apSendCanFrameLocked(P4_BODY, AP_ID_DOOR_102, b102, 8u, apSlot102, now);
  if (tx2E1)   (void)apSendCanFrameLocked(P4_BODY, AP_ID_VCFRONT_2E1, b2E1, 8u, apSlot2E1, now);

  xSemaphoreGive(canTxBarrierMutex);
}

static void autoparkTask(void *) {
  for (;;) {
    autoparkService();
    vTaskDelay(pdMS_TO_TICKS(10));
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
  const uint32_t txOk = apSlot30A.txOk + apSlot3A1.txOk + apSlot3C2.txOk +
                        apSlot102.txOk + apSlot2E1.txOk + apSlot293.txOk;
  const uint32_t txFail = apSlot30A.txFail + apSlot3A1.txFail + apSlot3C2.txFail +
                          apSlot102.txFail + apSlot2E1.txFail + apSlot293.txFail;
  const bool tplReady = apSlot3A1.seen && apSeed3A1Valid && apSlot3C2.seen;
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
