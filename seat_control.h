// ─────────────────────────────────────────────────────────────
// 前排座椅调节 / 座椅记忆（运行时 + 状态 JSON）
//
// 移植自 VictorHall6055/P4can-universal-noreboot-plus 的 seat_memory。
// 位定义已按官方 DBC 重核（见 seat_control_pure.h），并在上游基础上改了
// 四处：
//   1. 主驾也支持（0x4E2 反馈 + 0x4F3 左侧位 + 0x3C2 m0 物理按键让位）；
//   2. 组帧只写本侧 8 个 bit，byte2 恒 0、byte3 写 UI 来源枚举 —— 上游
//      沿用抓到的模板，模板若是「没人按」时抓的，source 就是 INACTIVE，
//      座椅控制器可能整条忽略；
//   3. 不再要求模板新鲜（上游 1.2 s 过期就会中止整段回位）；
//   4. 自动回位只在 P 档动作且默认关闭 —— 座椅自己动比灯光/召唤更容易
//      吓到人，必须先停车验证。
//
// 发送门控与灯光一致：TX 屏障 + 管理员挂起 + USB 被动 + 车身总线新鲜位，
// 另加上电 0x331 补发窗口让路。
// ─────────────────────────────────────────────────────────────
#pragma once
#include <Preferences.h>
#include "seat_control_pure.h"
#include "seat_lumbar_pure.h"

#ifndef P4_TLSSC_NR_PRIORITY_YIELD
#define P4_TLSSC_NR_PRIORITY_YIELD(nowMs) (false)
#endif

#define SEAT_NS            "seat"
#define SEAT_KEY_AUTO      "auto"
#define SEAT_KEY_RET       "ret"
#define SEAT_KEY_OCC_L     "occL"
#define SEAT_KEY_UNOCC_L   "unoccL"
#define SEAT_KEY_OCC_R     "occR"
#define SEAT_KEY_UNOCC_R   "unoccR"

struct SeatSideRt {
  uint32_t epoch = 0;
  SeatAxesPure pos = {};
  uint32_t posMs = 0;

  SeatAxesPure occSlot = {};
  SeatAxesPure unoccSlot = {};

  uint8_t action = SEAT_ACT_IDLE;
  uint8_t lastResult = SEAT_RES_NONE;
  uint16_t ticks = 0;
  uint32_t manualMask = 0;
  uint32_t manualExpireMs = 0;
  uint32_t lastStepMs = 0;
  bool stopPending = false;

  // ── 腰托 / 按摩（只动 0x4F3 byte2） ──
  uint32_t lumbarMask = 0;      // 手动腰托掩码（bit16..23）
  uint8_t massageMode = 0;      // SeatMassageModePure
  uint8_t massageStep = 0;
  uint32_t massageStepMs = 0;
  uint32_t massageCycles = 0;

  uint32_t txOk = 0;
  uint32_t txFail = 0;
  uint32_t yields = 0;
  uint32_t triggers = 0;
};

static portMUX_TYPE seatMux = portMUX_INITIALIZER_UNLOCKED;

static SeatSideRt seatSides[SEAT_SIDE_COUNT];
static volatile bool seatAutoEnabled = false;
static volatile bool seatReturnUnocc = false;

// 只为记录车自己发出的 0x4F3（DLC / 回显过滤 / 诊断），不参与组帧。
static bool seatTmplValid = false;
static uint8_t seatTmplDlc = 4;
static uint32_t seatTmplMs = 0;
static bool seatSelfSent = false;
static uint32_t seatSelfSentMs = 0;
static uint8_t seatSelfData[8] = {};
static uint8_t seatSelfDlc = 4;

static SeatRestraintPure seatRestraint = {};
static bool seatTrigInit = false;
static bool seatPrevBoth = false;
static bool seatWasSeated = false;
static bool seatUnbuckleReturned = true;
static uint32_t seatBothClearMs = 0;

static volatile uint32_t seatRx4f3 = 0;
static volatile uint32_t seatRxStatusL = 0;
static volatile uint32_t seatRxStatusR = 0;
static volatile uint32_t seatRx31a = 0;
static volatile uint32_t seatRx3c3 = 0;
// 收到原车 0x4F3 全零空闲帧时置位：把它冲掉的掩码立刻补回去，
// 否则按住/按摩会每 500 ms 顿一下（上游用任务通知，这里复用 10 ms 轮询）。
static volatile bool seatKickPending = false;

// ── 可用性 / NVS ─────────────────────────────────────────────
// Model Y L 的车身总线只做观测（与上游一致）；其它车型走 P4_BODY，
// 和 0x249 / 0x3E9 灯光注入是同一条线。
static inline bool seatTxSupported() { return !activeProfileIsYl(); }

static inline const char *seatKeyFor(uint8_t side, bool occ) {
  if (side == SEAT_SIDE_L) return occ ? SEAT_KEY_OCC_L : SEAT_KEY_UNOCC_L;
  return occ ? SEAT_KEY_OCC_R : SEAT_KEY_UNOCC_R;
}

static inline void seatPackWords(const SeatAxesPure &s, uint16_t w[5]) {
  w[0] = s.valid ? 1u : 0u;
  w[1] = (uint16_t)s.track;
  w[2] = (uint16_t)s.back;
  w[3] = (uint16_t)s.lift;
  w[4] = (uint16_t)s.tilt;
}

static inline void seatUnpackWords(const uint16_t w[5], SeatAxesPure &s) {
  s = SeatAxesPure{};
  if (w[0] != 1u) return;
  s.track = (int16_t)w[1];
  s.back = (int16_t)w[2];
  s.lift = (int16_t)w[3];
  s.tilt = (int16_t)w[4];
  s.valid = true;
}

static void seatLoad() {
  Preferences p;
  if (!p.begin(SEAT_NS, true)) return;
  const bool autoOn = p.getBool(SEAT_KEY_AUTO, false);
  const bool retOn = p.getBool(SEAT_KEY_RET, false);
  const size_t want = sizeof(uint16_t) * 5u;
  SeatAxesPure occL{}, unoccL{}, occR{}, unoccR{};
  uint16_t buf[5] = {};
  if (p.getBytesLength(SEAT_KEY_OCC_L) == want && p.getBytes(SEAT_KEY_OCC_L, buf, want) == want)
    seatUnpackWords(buf, occL);
  if (p.getBytesLength(SEAT_KEY_UNOCC_L) == want && p.getBytes(SEAT_KEY_UNOCC_L, buf, want) == want)
    seatUnpackWords(buf, unoccL);
  if (p.getBytesLength(SEAT_KEY_OCC_R) == want && p.getBytes(SEAT_KEY_OCC_R, buf, want) == want)
    seatUnpackWords(buf, occR);
  if (p.getBytesLength(SEAT_KEY_UNOCC_R) == want && p.getBytes(SEAT_KEY_UNOCC_R, buf, want) == want)
    seatUnpackWords(buf, unoccR);
  p.end();

  portENTER_CRITICAL(&seatMux);
  seatAutoEnabled = autoOn;
  seatReturnUnocc = retOn;
  seatSides[SEAT_SIDE_L].occSlot = occL;
  seatSides[SEAT_SIDE_L].unoccSlot = unoccL;
  seatSides[SEAT_SIDE_R].occSlot = occR;
  seatSides[SEAT_SIDE_R].unoccSlot = unoccR;
  portEXIT_CRITICAL(&seatMux);
}

static bool seatPersist(bool autoOn, bool retOn) {
  Preferences p;
  if (!p.begin(SEAT_NS, false)) return false;
  const bool ok = (p.putBool(SEAT_KEY_AUTO, autoOn) == 1) && (p.putBool(SEAT_KEY_RET, retOn) == 1);
  p.end();
  return ok;
}

static bool seatPersistSlot(uint8_t side, bool occ, const SeatAxesPure &axes) {
  Preferences p;
  if (!p.begin(SEAT_NS, false)) return false;
  uint16_t w[5] = {};
  seatPackWords(axes, w);
  const size_t n = p.putBytes(seatKeyFor(side, occ), w, sizeof(w));
  p.end();
  return n == sizeof(w);
}

// ── 接收：位置 / 模板 / 占位 / 物理按键 ────────────────────────
static void seatObserve(uint8_t bus, uint16_t id, const uint8_t *d, uint8_t dlc, uint32_t nowMs) {
  if (bus != P4_BODY || d == nullptr || dlc > 8u) return;
  const uint32_t now = nowMs ? nowMs : 1u;

  if (id == SEAT_ID_STATUS_LEFT || id == SEAT_ID_STATUS_RIGHT) {
    if (id == SEAT_ID_STATUS_LEFT) seatRxStatusL++; else seatRxStatusR++;
    SeatAxesPure ax = {};
    if (!seatDecodeStatusPure(id, d, dlc, ax)) return;
    portENTER_CRITICAL(&seatMux);
    auto &s = seatSides[id == SEAT_ID_STATUS_LEFT ? SEAT_SIDE_L : SEAT_SIDE_R];
    s.pos = ax;
    s.posMs = now;
    portEXIT_CRITICAL(&seatMux);
    return;
  }

  if (id == SEAT_ID_REQUEST) {
    seatRx4f3++;
    portENTER_CRITICAL(&seatMux);
    const bool echo = seatSelfSent && seatSelfSentMs != 0u &&
                      (uint32_t)(now - seatSelfSentMs) <= SEAT_SELF_ECHO_MS &&
                      dlc == seatSelfDlc && memcmp(d, seatSelfData, dlc) == 0;
    if (!echo) {
      seatTmplValid = true;
      seatTmplDlc = (dlc >= 3u && dlc <= 4u) ? dlc : 4u;
      seatTmplMs = now;
      // 车自己带着「本侧有请求」的帧出现 = 有人在按那一侧：立刻收手。
      // 不发零帧 —— 否则会把车主正在按的那次请求一起取消。
      // byte2 也一起看：车自己按腰托时我们要停按摩，否则两路掩码打架。
      const uint32_t liveMask = (uint32_t)d[0] | ((uint32_t)d[1] << 8) | ((uint32_t)d[2] << 16);
      for (uint8_t i = 0; i < SEAT_SIDE_COUNT; ++i) {
        auto &s = seatSides[i];
        if (s.action != SEAT_ACT_IDLE && (liveMask & seatAnyRequestMaskPure(i)) != 0u) {
          s.action = SEAT_ACT_IDLE;
          s.manualMask = 0u;
          s.lumbarMask = 0u;
          s.massageMode = 0u;
          s.stopPending = false;
          s.lastResult = SEAT_RES_YIELD;
          s.yields++;
        }
      }
      // 收到原车空闲帧（全零）= 它会把我们的掩码冲掉，立刻补一帧。
      if (liveMask == 0u) seatKickPending = true;
    }
    portEXIT_CRITICAL(&seatMux);
    return;
  }

  bool physical = false;
  if (id == SEAT_ID_R_SWITCH) {
    seatRx3c3++;
    physical = seatPhysicalSwitchRightPure(d, dlc);
  } else if (id == SEAT_ID_L_SWITCH) {
    physical = seatPhysicalSwitchLeftPure(d, dlc) || seatLumbarSwitchLeftPure(d, dlc);
  }
  if (physical) {
    portENTER_CRITICAL(&seatMux);
    for (uint8_t i = 0; i < SEAT_SIDE_COUNT; ++i) {
      auto &s = seatSides[i];
      if (s.action != SEAT_ACT_IDLE) {
        s.action = SEAT_ACT_IDLE;
        s.manualMask = 0u;
        s.lumbarMask = 0u;
        s.massageMode = 0u;
        s.stopPending = true;   // 物理按键走另一条帧，补一帧零掩码收尾
        s.lastResult = SEAT_RES_YIELD;
        s.yields++;
      }
    }
    portEXIT_CRITICAL(&seatMux);
  }

  if (id == SEAT_ID_R_RESTRAINT) {
    seatRx31a++;
  } else if (id != SEAT_ID_R_SWITCH && id != SEAT_ID_FRONT_STATUS) {
    return;
  }
  portENTER_CRITICAL(&seatMux);
  seatRestraintObservePure(seatRestraint, id, d, dlc, now);
  portEXIT_CRITICAL(&seatMux);
}

// ── 自动回位（只副驾）：占位 + 安全带同现 → 有人位 ─────────────
static void seatAutoTriggerLocked(uint32_t now, bool transport, bool parked) {
  bool fresh = false, occupied = false, buckled = false;
  seatRestraintSnapshotPure(seatRestraint, now, fresh, occupied, buckled);
  const bool bothNow = fresh && occupied && buckled;

  if (!transport || !fresh) return;

  auto &s = seatSides[SEAT_SIDE_R];

  if (!seatTrigInit) {
    seatTrigInit = true;
    seatPrevBoth = bothNow;
    seatWasSeated = bothNow;
    seatUnbuckleReturned = !bothNow;
    seatBothClearMs = bothNow ? 0u : now;
    return;
  }

  if (bothNow && !seatPrevBoth) {
    seatWasSeated = true;
    seatUnbuckleReturned = false;
    seatBothClearMs = 0u;
    if (seatAutoEnabled && s.occSlot.valid && s.action == SEAT_ACT_IDLE && parked) {
      const bool posFresh = s.pos.valid && s.posMs != 0u &&
                            (uint32_t)(now - s.posMs) <= SEAT_POS_MAX_AGE_MS;
      if (!posFresh) {
        s.lastResult = SEAT_RES_NO_CAN;
      } else if (seatClosedLoopMaskPure(SEAT_SIDE_R, s.pos, s.occSlot) == 0u) {
        s.lastResult = SEAT_RES_ALREADY_THERE;
      } else {
        s.action = SEAT_ACT_RECALL_OCC;
        s.ticks = 0u;
        s.lastStepMs = 0u;
        s.stopPending = false;
        s.triggers++;
      }
    }
    seatPrevBoth = true;
    return;
  }

  if (!occupied && !buckled) {
    if (seatBothClearMs == 0u) seatBothClearMs = now;
    if (seatAutoEnabled && seatReturnUnocc && seatWasSeated && !seatUnbuckleReturned &&
        parked && s.unoccSlot.valid && s.action == SEAT_ACT_IDLE &&
        (uint32_t)(now - seatBothClearMs) >= SEAT_UNOCCUPIED_SETTLE_MS) {
      seatUnbuckleReturned = true;
      const bool posFresh = s.pos.valid && s.posMs != 0u &&
                            (uint32_t)(now - s.posMs) <= SEAT_POS_MAX_AGE_MS;
      if (!posFresh) {
        s.lastResult = SEAT_RES_NO_CAN;
      } else if (seatClosedLoopMaskPure(SEAT_SIDE_R, s.pos, s.unoccSlot) == 0u) {
        s.lastResult = SEAT_RES_ALREADY_THERE;
      } else {
        s.action = SEAT_ACT_RECALL_UNOCC;
        s.ticks = 0u;
        s.lastStepMs = 0u;
        s.stopPending = false;
        s.triggers++;
      }
    }
  } else {
    seatBothClearMs = 0u;
  }
  seatPrevBoth = bothNow;
}

// ── 发送主循环（20 Hz） ───────────────────────────────────────
static void seatControlService() {
  // 上电 0x331 补发窗口内让路：那几十帧决定车机会不会重启。
  const uint32_t now = (uint32_t)millis();
  if (P4_TLSSC_NR_PRIORITY_YIELD(now)) return;
  if (!canTxBarrierMutex || xSemaphoreTake(canTxBarrierMutex, 0) != pdTRUE) return;

  const uint32_t epoch = canTxBarrierState.epoch;
  const uint8_t bodyFresh = (P4_BODY == p4CanBusB()) ? CAN_TX_FRESH_VH : CAN_TX_FRESH_PARTY;
  const bool transport = seatTxSupported() && !canTxAdministrativeHold && !canUsbPassive() &&
                         p4CanAllRunning() && epoch != 0u &&
                         canTxBarrierAllowsMaskedPure(canTxBarrierState, epoch, bodyFresh);
  const bool parked = gateParked;

  portENTER_CRITICAL(&seatMux);
  seatAutoTriggerLocked(now, transport, parked);
  const uint8_t reqDlc = seatTmplValid ? seatTmplDlc : 4u;
  portEXIT_CRITICAL(&seatMux);

  // 原车空闲帧刚把我们的请求冲掉：这一轮无视 20 ms 周期，立刻补帧。
  const bool kick = seatKickPending;
  if (kick) seatKickPending = false;

  for (uint8_t side = 0; side < SEAT_SIDE_COUNT; ++side) {
    CanFrame out = {};
    out.bus = P4_BODY;
    out.can_id = SEAT_ID_REQUEST;
    bool shouldSend = false;
    uint32_t sentMask = 0u;

    portENTER_CRITICAL(&seatMux);
    auto &s = seatSides[side];
    if (s.epoch != epoch) {
      s.epoch = epoch;
      s.posMs = 0u;
      s.action = SEAT_ACT_IDLE;
      s.manualMask = 0u;
      s.lumbarMask = 0u;
      s.massageMode = 0u;
      s.massageStep = 0u;
      s.massageStepMs = 0u;
      s.stopPending = false;
      s.lastStepMs = 0u;
    }

    const bool posFresh = s.pos.valid && s.posMs != 0u &&
                          (uint32_t)(now - s.posMs) <= SEAT_POS_MAX_AGE_MS;

    if (!transport) {
      if (s.action != SEAT_ACT_IDLE) {
        s.action = SEAT_ACT_IDLE;
        s.manualMask = 0u;
        s.lumbarMask = 0u;
        s.massageMode = 0u;
        s.stopPending = false;
        s.lastResult = SEAT_RES_NO_CAN;
      }
    } else if (s.stopPending) {
      s.stopPending = false;
      shouldSend = true;
      seatBuildRequestPure(side, 0u, reqDlc, out.data, out.can_dlc);
    } else if (s.action == SEAT_ACT_MANUAL) {
      // 四轴 + 腰托共用一条租约：按住任何一个方向都在续租。
      const uint32_t activeMask = s.manualMask | s.lumbarMask;
      if ((int32_t)(now - s.manualExpireMs) >= 0 || activeMask == 0u) {
        s.action = SEAT_ACT_IDLE;
        s.manualMask = 0u;
        s.lumbarMask = 0u;
        shouldSend = true;
        seatBuildRequestPure(side, 0u, reqDlc, out.data, out.can_dlc);
      } else if (s.lastStepMs == 0u || kick ||
                 (uint32_t)(now - s.lastStepMs) >= SEAT_SERVICE_PERIOD_MS) {
        s.lastStepMs = now;
        shouldSend = true;
        sentMask = activeMask;
        seatBuildRequestPure(side, activeMask, reqDlc, out.data, out.can_dlc);
      }
    } else if (s.action == SEAT_ACT_MASSAGE) {
#if P4_MY22_LEAN
      // 2022 款 Model Y 无座椅按摩硬件：立即归零，不向 BODY CAN 发送冗余 0x4F3 脉动帧
      s.action = SEAT_ACT_IDLE;
      s.massageMode = 0u;
      s.massageStep = 0u;
      s.massageStepMs = 0u;
#else
      const SeatMassageCurvePure &cv = seatMassageCurvePure(s.massageMode);
      if (cv.steps == 0u) {
        s.action = SEAT_ACT_IDLE;
        s.massageMode = 0u;
        shouldSend = true;
        seatBuildRequestPure(side, 0u, reqDlc, out.data, out.can_dlc);
      } else {
        if (s.massageStepMs == 0u) {
          s.massageStep = 0u;
          s.massageStepMs = now;
        }
        const SeatMassageStepPure &curStep = cv.seq[s.massageStep % cv.steps];
        if ((uint32_t)(now - s.massageStepMs) >= curStep.holdMs) {
          s.massageStep = (uint8_t)((s.massageStep + 1u) % cv.steps);
          if (s.massageStep == 0u) s.massageCycles++;
          s.massageStepMs = now;
        }
        const uint32_t m = seatLumbarMaskFromDirsPure(side, cv.seq[s.massageStep % cv.steps].dirs);
        if (s.lastStepMs == 0u || kick ||
            (uint32_t)(now - s.lastStepMs) >= SEAT_SERVICE_PERIOD_MS) {
          s.lastStepMs = now;
          shouldSend = true;
          sentMask = m;
          seatBuildRequestPure(side, m, reqDlc, out.data, out.can_dlc);
        }
      }
#endif
    } else if (s.action == SEAT_ACT_RECALL_OCC || s.action == SEAT_ACT_RECALL_UNOCC) {
      const SeatAxesPure &target = (s.action == SEAT_ACT_RECALL_OCC) ? s.occSlot : s.unoccSlot;
      if (!target.valid) {
        s.action = SEAT_ACT_IDLE;
        s.lastResult = SEAT_RES_NO_TARGET;
      } else if (!posFresh) {
        s.action = SEAT_ACT_IDLE;
        s.lastResult = SEAT_RES_NO_CAN;
        shouldSend = true;
        seatBuildRequestPure(side, 0u, reqDlc, out.data, out.can_dlc);
      } else if (s.lastStepMs == 0u || (uint32_t)(now - s.lastStepMs) >= SEAT_SERVICE_PERIOD_MS) {
        s.lastStepMs = now;
        s.ticks++;
        if (s.ticks > SEAT_RECALL_MAX_TICKS) {
          s.action = SEAT_ACT_IDLE;
          s.lastResult = SEAT_RES_TIMEOUT;
          shouldSend = true;
          seatBuildRequestPure(side, 0u, reqDlc, out.data, out.can_dlc);
        } else {
          const uint32_t moveMask = seatClosedLoopMaskPure(side, s.pos, target);
          if (moveMask == 0u) {
            s.action = SEAT_ACT_IDLE;
            s.lastResult = SEAT_RES_REACHED;
            shouldSend = true;
            seatBuildRequestPure(side, 0u, reqDlc, out.data, out.can_dlc);
          } else {
            shouldSend = true;
            sentMask = moveMask;
            seatBuildRequestPure(side, moveMask, reqDlc, out.data, out.can_dlc);
          }
        }
      }
    }
    portEXIT_CRITICAL(&seatMux);

    if (shouldSend) {
      (void)sentMask;
      const esp_err_t res = p4CanSendFrame(&out);
      portENTER_CRITICAL(&seatMux);
      auto &s2 = seatSides[side];
      if (res == ESP_OK) {
        s2.txOk++;
        seatSelfSent = true;
        seatSelfSentMs = now ? now : 1u;
        seatSelfDlc = out.can_dlc;
        memcpy(seatSelfData, out.data, out.can_dlc);
      } else {
        s2.txFail++;
      }
      portEXIT_CRITICAL(&seatMux);
    }
  }

  xSemaphoreGive(canTxBarrierMutex);
}

static void seatControlTask(void *) {
  for (;;) {
    seatControlService();
    // 10 ms 轮询 + 20 ms 发送周期：腰托/按摩要「连续走」的观感，
    // 50 ms 一帧在 500 ms 原厂空闲帧插入时会明显一顿一顿。
    vTaskDelay(pdMS_TO_TICKS(10));
  }
}

// ── 页面动作（feifan_api.h 的 /api/seat/action 调用） ─────────
// mask 的 bit0..15 = 四轴，bit16..23 = 腰托；两者可以同时给（同一帧发出）。
static const char *seatManualStart(uint8_t side, uint32_t mask) {
  if (side >= SEAT_SIDE_COUNT) return "bad-side";
  if (!seatTxSupported()) return "body-tx-unsupported";
  const uint32_t allowedLumbar = (P4_MY22_LEAN && side == SEAT_SIDE_R) ? 0u : SEAT_MASKS[side].allLumbar;
  const uint32_t allowed = SEAT_MASKS[side].all | allowedLumbar;
  if (mask == 0u || (mask & ~allowed) != 0u) return "bad-mask";
  const uint32_t axisMask = mask & SEAT_MASKS[side].all;
  const uint32_t lumbMask = mask & allowedLumbar;
  if (axisMask == 0u && lumbMask == 0u) return "bad-mask";
  const uint32_t now = (uint32_t)millis();
  portENTER_CRITICAL(&seatMux);
  auto &s = seatSides[side];
  s.action = SEAT_ACT_MANUAL;
  s.manualMask = axisMask;
  s.lumbarMask = lumbMask;
  s.massageMode = 0u;
  s.massageStep = 0u;
  s.manualExpireMs = now + SEAT_MANUAL_LEASE_MS;
  s.lastStepMs = 0u;
  s.stopPending = false;
  portEXIT_CRITICAL(&seatMux);
  return "ok";
}

// 按摩：2022 款 Model Y 精简版不启用无硬件按摩，避免无意义占用 BODY CAN。
static const char *seatMassageStart(uint8_t side, uint8_t mode) {
#if P4_MY22_LEAN
  (void)side;
  return (mode == 0u) ? "ok" : "massage-unsupported";
#else
  if (side >= SEAT_SIDE_COUNT) return "bad-side";
  if (!seatTxSupported()) return "body-tx-unsupported";
  if (mode > SEAT_MSG_DIAG) return "bad-mode";
  const uint32_t now = (uint32_t)millis();
  portENTER_CRITICAL(&seatMux);
  auto &s = seatSides[side];
  s.manualMask = 0u;
  s.lumbarMask = 0u;
  if (mode == 0u) {
    const bool wasActive = (s.action != SEAT_ACT_IDLE);
    s.action = SEAT_ACT_IDLE;
    s.massageMode = 0u;
    s.massageStep = 0u;
    s.massageStepMs = 0u;
    if (wasActive) s.stopPending = true;   // 补一帧零掩码，把电机停稳
  } else {
    s.action = SEAT_ACT_MASSAGE;
    s.massageMode = mode;
    s.massageStep = 0u;
    s.massageStepMs = now;
    s.massageCycles = 0u;
    s.lastStepMs = 0u;
    s.stopPending = false;
  }
  portEXIT_CRITICAL(&seatMux);
  return "ok";
#endif
}

static void seatStopAll() {
  portENTER_CRITICAL(&seatMux);
  for (uint8_t i = 0; i < SEAT_SIDE_COUNT; ++i) {
    auto &s = seatSides[i];
    const bool active = (s.action != SEAT_ACT_IDLE);
    s.action = SEAT_ACT_IDLE;
    s.manualMask = 0u;
    s.lumbarMask = 0u;
    s.massageMode = 0u;
    s.massageStep = 0u;
    s.massageStepMs = 0u;
    if (active) {
      s.stopPending = true;
      s.lastResult = SEAT_RES_CANCELLED;
    }
  }
  portEXIT_CRITICAL(&seatMux);
}

static const char *seatRecallStart(uint8_t side, bool occ) {
  if (side >= SEAT_SIDE_COUNT) return "bad-side";
  if (!seatTxSupported()) return "body-tx-unsupported";
  const uint32_t now = (uint32_t)millis();
  portENTER_CRITICAL(&seatMux);
  auto &s = seatSides[side];
  const SeatAxesPure tgt = occ ? s.occSlot : s.unoccSlot;
  const bool posFresh = s.pos.valid && s.posMs != 0u &&
                        (uint32_t)(now - s.posMs) <= SEAT_POS_MAX_AGE_MS;
  if (!tgt.valid) {
    portEXIT_CRITICAL(&seatMux);
    return "no-slot";
  }
  if (!posFresh) {
    portEXIT_CRITICAL(&seatMux);
    return "position-unavailable";
  }
  if (seatClosedLoopMaskPure(side, s.pos, tgt) == 0u) {
    s.lastResult = SEAT_RES_ALREADY_THERE;
    portEXIT_CRITICAL(&seatMux);
    return "already-there";
  }
  s.action = occ ? SEAT_ACT_RECALL_OCC : SEAT_ACT_RECALL_UNOCC;
  s.ticks = 0u;
  s.lastStepMs = 0u;
  s.stopPending = false;
  portEXIT_CRITICAL(&seatMux);
  return "ok";
}

static const char *seatSaveSlot(uint8_t side, bool occ) {
  if (side >= SEAT_SIDE_COUNT) return "bad-side";
  const uint32_t now = (uint32_t)millis();
  portENTER_CRITICAL(&seatMux);
  auto &s = seatSides[side];
  const SeatAxesPure cur = s.pos;
  const uint32_t posMs = s.posMs;
  portEXIT_CRITICAL(&seatMux);
  if (!cur.valid || posMs == 0u || (uint32_t)(now - posMs) > SEAT_POS_MAX_AGE_MS)
    return "position-unavailable";
  if (!seatPersistSlot(side, occ, cur)) return "nvs-write";
  portENTER_CRITICAL(&seatMux);
  if (occ) s.occSlot = cur; else s.unoccSlot = cur;
  portEXIT_CRITICAL(&seatMux);
  return "ok";
}

// ── 状态 JSON ─────────────────────────────────────────────────
static void seatAxesJson(String &j, const SeatAxesPure &a) {
  j += "{\"valid\":";
  j += a.valid ? "true" : "false";
  j += ",\"track\":"; j += String((int)a.track);
  j += ",\"back\":"; j += String((int)a.back);
  j += ",\"lift\":"; j += String((int)a.lift);
  j += ",\"tilt\":"; j += String((int)a.tilt);
  j += "}";
}

static String seatControlJson() {
  const uint32_t now = (uint32_t)millis();
  bool fresh = false, occupied = false, buckled = false;
  portENTER_CRITICAL(&seatMux);
  seatRestraintSnapshotPure(seatRestraint, now, fresh, occupied, buckled);
  const SeatSideRt l = seatSides[SEAT_SIDE_L];
  const SeatSideRt r = seatSides[SEAT_SIDE_R];
  const bool autoOn = seatAutoEnabled;
  const bool retOn = seatReturnUnocc;
  const bool tmplSeen = seatTmplValid;
  const uint32_t tmplAge = (seatTmplValid && seatTmplMs != 0u) ? (uint32_t)(now - seatTmplMs) : 0u;
  portEXIT_CRITICAL(&seatMux);

  String j = "{";
  j += "\"supported\":"; j += seatTxSupported() ? "true" : "false";
  j += ",\"autoEnabled\":"; j += autoOn ? "true" : "false";
  j += ",\"returnUnoccupied\":"; j += retOn ? "true" : "false";
  j += ",\"tmplSeen\":"; j += tmplSeen ? "true" : "false";
  j += ",\"tmplAgeMs\":"; j += String((unsigned long)tmplAge);
  j += ",\"rx4f3\":"; j += String((unsigned long)seatRx4f3);
  j += ",\"rxStatusL\":"; j += String((unsigned long)seatRxStatusL);
  j += ",\"rxStatusR\":"; j += String((unsigned long)seatRxStatusR);
  j += ",\"rx31a\":"; j += String((unsigned long)seatRx31a);
  j += ",\"rx3c3\":"; j += String((unsigned long)seatRx3c3);
  j += ",\"restraintFresh\":"; j += fresh ? "true" : "false";
  j += ",\"occupied\":"; j += occupied ? "true" : "false";
  j += ",\"buckled\":"; j += buckled ? "true" : "false";
  j += ",\"autoTriggers\":"; j += (unsigned long)(l.triggers + r.triggers);

  const char *sideKeys[SEAT_SIDE_COUNT] = {"left", "right"};
  for (uint8_t i = 0; i < SEAT_SIDE_COUNT; ++i) {
    const SeatSideRt &s = (i == SEAT_SIDE_L) ? l : r;
    j += ",\"";
    j += sideKeys[i];
    j += "\":{\"action\":"; j += String((unsigned)s.action);
    j += ",\"result\":"; j += String((unsigned)s.lastResult);
    j += ",\"posFresh\":";
    j += (s.pos.valid && s.posMs != 0u && (uint32_t)(now - s.posMs) <= SEAT_POS_MAX_AGE_MS)
             ? "true" : "false";
    j += ",\"txOk\":"; j += String((unsigned long)s.txOk);
    j += ",\"txFail\":"; j += String((unsigned long)s.txFail);
    j += ",\"yields\":"; j += String((unsigned long)s.yields);
    j += ",\"lumbarMask\":"; j += String((unsigned long)(s.lumbarMask >> 16));
    j += ",\"massage\":"; j += String((unsigned)s.massageMode);
    j += ",\"massageStep\":"; j += String((unsigned)s.massageStep);
    j += ",\"massageCycles\":"; j += String((unsigned long)s.massageCycles);
    j += ",\"pos\":"; seatAxesJson(j, s.pos);
    j += ",\"occSlot\":"; seatAxesJson(j, s.occSlot);
    j += ",\"unoccSlot\":"; seatAxesJson(j, s.unoccSlot);
    j += "}";
  }
  j += "}";
  return j;
}
