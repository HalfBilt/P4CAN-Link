#pragma once
#include <stdint.h>
#include <string.h>

// 副驾驶座椅记忆 / 便利进出纯逻辑层（无 Arduino / ESP-IDF 依赖，支持主机单测）
// 协议依据 Albert 逆向文档与实车 DBC：
// - 反馈帧：BODY 0x4E3 (VCRIGHT_seatStatus), DLC>=7, (d[0]&7)==5, 四轴 12bit LSB-first
// - 控制帧：BODY 0x4F3 (UI_frontSeatRequests), DLC=3..4, 小端 24bit 掩码，保留 d3+
// - 占位/安全带：BODY 0x31A (VCRIGHT_restraintStatus), 0x3C3 (VCRIGHT_switchStatus), 0x3A1

static constexpr uint16_t SEAT_ID_STATUS_RIGHT = 0x4E3u;
static constexpr uint16_t SEAT_ID_REQUEST_FRONT = 0x4F3u;
static constexpr uint16_t SEAT_ID_VCRIGHT_RESTRAINT = 0x31Au;
static constexpr uint16_t SEAT_ID_VCRIGHT_SWITCH = 0x3C3u;
static constexpr uint16_t SEAT_ID_VCFRONT_STATUS = 0x3A1u;

// 右（副驾）座椅控制位掩码（已从 Albert application.analysis.elf 0x48222c30..50 验证）
static constexpr uint32_t SEAT_R_TRACK_FWD     = 0x000001u; // target > current
static constexpr uint32_t SEAT_R_TRACK_BACK    = 0x000002u; // target < current
static constexpr uint32_t SEAT_R_BACK_RECLINE  = 0x000010u; // target < current
static constexpr uint32_t SEAT_R_BACK_FWD      = 0x000020u; // target > current
static constexpr uint32_t SEAT_R_TILT_UP       = 0x000100u; // target > current
static constexpr uint32_t SEAT_R_TILT_DOWN     = 0x000200u; // target < current
static constexpr uint32_t SEAT_R_LIFT_UP       = 0x001000u; // target > current
static constexpr uint32_t SEAT_R_LIFT_DOWN     = 0x002000u; // target < current
static constexpr uint32_t SEAT_R_ALL_ALLOWED   =
    SEAT_R_TRACK_FWD | SEAT_R_TRACK_BACK |
    SEAT_R_BACK_RECLINE | SEAT_R_BACK_FWD |
    SEAT_R_TILT_UP | SEAT_R_TILT_DOWN |
    SEAT_R_LIFT_UP | SEAT_R_LIFT_DOWN;

static constexpr uint16_t SEAT_AXIS_INVALID = 0x0FFFu;
static constexpr uint16_t SEAT_RECALL_DEADBAND = 5u;
static constexpr uint16_t SEAT_RECALL_MAX_TICKS = 500u; // 50ms * 500 = 25s 安全上限
static constexpr uint32_t SEAT_SERVICE_PERIOD_MS = 50u;
static constexpr uint32_t SEAT_MANUAL_LEASE_MS = 750u;
static constexpr uint32_t SEAT_TEMPLATE_MAX_AGE_MS = 1200u;
static constexpr uint32_t SEAT_POS_MAX_AGE_MS = 1500u;
static constexpr uint32_t SEAT_RESTRAINT_MAX_AGE_MS = 1500u;
static constexpr uint32_t SEAT_SELF_ECHO_MS = 120u;
static constexpr uint32_t SEAT_UNOCCUPIED_SETTLE_MS = 1500u;

enum SeatActionModePure : uint8_t {
  SEAT_ACT_IDLE = 0,
  SEAT_ACT_RECALL_OCCUPIED = 1,
  SEAT_ACT_RECALL_UNOCCUPIED = 2,
  SEAT_ACT_MANUAL = 3
};

enum SeatResultPure : uint8_t {
  SEAT_RES_NONE = 0,
  SEAT_RES_REACHED = 1,
  SEAT_RES_ALREADY_THERE = 2,
  SEAT_RES_PHYSICAL_YIELD = 3,
  SEAT_RES_TIMEOUT = 4,
  SEAT_RES_CANCELLED = 5,
  SEAT_RES_CAN_UNAVAILABLE = 6
};

struct SeatAxesPure {
  uint16_t track;     // bitOff 3
  uint16_t backrest;  // bitOff 16
  uint16_t lift;      // bitOff 28
  uint16_t tilt;      // bitOff 40
  bool valid;
};

static inline uint16_t seatReadBitsLE12Pure(const uint8_t *d, uint8_t bitOff) {
  uint16_t out = 0u;
  for (uint8_t i = 0u; i < 12u; ++i) {
    const uint8_t b = (uint8_t)(bitOff + i);
    if (((d[b >> 3] >> (b & 7u)) & 1u) != 0u) {
      out = (uint16_t)(out | (1u << i));
    }
  }
  return out;
}

static inline bool seatDecode4E3Pure(const uint8_t *data, uint8_t dlc, SeatAxesPure &out) {
  out = SeatAxesPure{};
  if (data == nullptr || dlc < 7u || (data[0] & 0x07u) != 5u) return false;
  out.track = seatReadBitsLE12Pure(data, 3u);
  out.backrest = seatReadBitsLE12Pure(data, 16u);
  out.lift = seatReadBitsLE12Pure(data, 28u);
  out.tilt = seatReadBitsLE12Pure(data, 40u);
  if (out.track == SEAT_AXIS_INVALID || out.backrest == SEAT_AXIS_INVALID ||
      out.lift == SEAT_AXIS_INVALID || out.tilt == SEAT_AXIS_INVALID) {
    out.valid = false;
    return false;
  }
  out.valid = true;
  return true;
}

static inline uint32_t seatClosedLoopMaskPure(const SeatAxesPure &cur,
                                              const SeatAxesPure &tgt,
                                              uint16_t deadband = SEAT_RECALL_DEADBAND) {
  if (!cur.valid || !tgt.valid) return 0u;
  struct AxisRule {
    uint16_t c;
    uint16_t t;
    uint32_t incMask;
    uint32_t decMask;
  };
  const AxisRule rules[4] = {
      {cur.track, tgt.track, SEAT_R_TRACK_FWD, SEAT_R_TRACK_BACK},
      {cur.backrest, tgt.backrest, SEAT_R_BACK_FWD, SEAT_R_BACK_RECLINE},
      {cur.lift, tgt.lift, SEAT_R_LIFT_UP, SEAT_R_LIFT_DOWN},
      {cur.tilt, tgt.tilt, SEAT_R_TILT_UP, SEAT_R_TILT_DOWN},
  };
  uint32_t mask = 0u;
  for (uint8_t i = 0u; i < 4u; ++i) {
    const int32_t diff = (int32_t)rules[i].t - (int32_t)rules[i].c;
    if (diff > (int32_t)deadband) mask |= rules[i].incMask;
    else if (diff < -(int32_t)deadband) mask |= rules[i].decMask;
  }
  return mask;
}

static inline void seatBuild4F3FramePure(const uint8_t *tmpl, uint8_t tmplDlc,
                                         uint32_t mask, uint8_t out[8],
                                         uint8_t &outDlc) {
  memset(out, 0, 8);
  outDlc = (tmplDlc >= 4u && tmplDlc <= 8u) ? tmplDlc : 3u;
  if (tmpl != nullptr) {
    const uint8_t copyLen = tmplDlc <= 8u ? tmplDlc : 8u;
    memcpy(out, tmpl, copyLen);
  }
  out[0] = (uint8_t)(mask & 0xFFu);
  out[1] = (uint8_t)((mask >> 8) & 0xFFu);
  out[2] = (uint8_t)((mask >> 16) & 0xFFu);
}

static inline bool seatPhysicalSwitch3C3ActivePure(const uint8_t *data, uint8_t dlc) {
  if (data == nullptr || dlc < 2u) return false;
  // 0x3C3 d0/d1 低8位每2bit对应一个物理座椅按键：2 = SWITCH_ON
  for (uint8_t b = 0u; b < 2u; ++b) {
    for (uint8_t shift = 0u; shift < 8u; shift = (uint8_t)(shift + 2u)) {
      if (((data[b] >> shift) & 0x03u) == 2u) return true;
    }
  }
  return false;
}

struct SeatRestraintPure {
  bool seen31A;
  uint32_t ms31A;
  uint8_t occ31ARaw;
  uint8_t buckle31ARaw;
  uint8_t occ31AConsec;
  uint8_t buckle31AConsec;
  bool occ31AConfirmed;
  bool buckle31AConfirmed;

  bool seen3C3;
  uint32_t ms3C3;
  uint8_t occ3C3Raw;
  uint8_t buckle3C3Raw;
  uint8_t occ3C3Consec;
  uint8_t buckle3C3Consec;
  bool occ3C3Confirmed;
  bool buckle3C3Confirmed;

  bool seen3A1;
  uint32_t ms3A1;
  bool occ3A1Raw;
  bool buckle3A1Raw;
  uint8_t occ3A1Consec;
  uint8_t buckle3A1Consec;
  bool occ3A1Confirmed;
  bool buckle3A1Confirmed;
};

static inline void seatRestraintObservePure(SeatRestraintPure &r, uint16_t id,
                                            const uint8_t *data, uint8_t dlc,
                                            uint32_t nowMs) {
  if (data == nullptr) return;
  const uint32_t stamp = nowMs ? nowMs : 1u;
  if (id == SEAT_ID_VCRIGHT_RESTRAINT && dlc == 8u) {
    uint16_t sum = 0x1Du;
    for (uint8_t i = 0u; i < 7u; ++i) sum = (uint16_t)(sum + data[i]);
    if ((uint8_t)(sum & 0xFFu) != data[7]) return;
    r.seen31A = true;
    r.ms31A = stamp;
    r.occ31ARaw = data[0] & 0x07u;
    r.buckle31ARaw = (data[0] >> 3) & 0x03u;
    if (r.occ31ARaw == 1u) {
      if (r.occ31AConsec < 2u) r.occ31AConsec++;
      if (r.occ31AConsec >= 2u) r.occ31AConfirmed = true;
    } else if (r.occ31ARaw == 0u) {
      r.occ31AConsec = 0u;
      r.occ31AConfirmed = false;
    }
    if (r.buckle31ARaw == 1u) {
      if (r.buckle31AConsec < 2u) r.buckle31AConsec++;
      if (r.buckle31AConsec >= 2u) r.buckle31AConfirmed = true;
    } else if (r.buckle31ARaw == 0u) {
      r.buckle31AConsec = 0u;
      r.buckle31AConfirmed = false;
    }
  } else if (id == SEAT_ID_VCRIGHT_SWITCH && dlc >= 6u) {
    r.seen3C3 = true;
    r.ms3C3 = stamp;
    r.buckle3C3Raw = data[5] & 0x03u;
    r.occ3C3Raw = (data[5] >> 2) & 0x03u;
    if (r.occ3C3Raw == 2u) {
      if (r.occ3C3Consec < 2u) r.occ3C3Consec++;
      if (r.occ3C3Consec >= 2u) r.occ3C3Confirmed = true;
    } else if (r.occ3C3Raw == 1u) {
      r.occ3C3Consec = 0u;
      r.occ3C3Confirmed = false;
    }
    if (r.buckle3C3Raw == 2u) {
      if (r.buckle3C3Consec < 2u) r.buckle3C3Consec++;
      if (r.buckle3C3Consec >= 2u) r.buckle3C3Confirmed = true;
    } else if (r.buckle3C3Raw == 1u) {
      r.buckle3C3Consec = 0u;
      r.buckle3C3Confirmed = false;
    }
  } else if (id == SEAT_ID_VCFRONT_STATUS && dlc == 8u) {
    // Model3CAN.dbc BO_ 929: VCFRONT_passengerPresent bit 8 (d1 bit 0),
    // VCFRONT_passengerUnbuckled bit 34 (d4 bits 3..2: 0=buckled, 1=unbuckled)
    r.seen3A1 = true;
    r.ms3A1 = stamp;
    r.occ3A1Raw = (data[1] & 0x01u) != 0u;
    const uint8_t unb = (data[4] >> 2) & 0x03u;
    r.buckle3A1Raw = (unb == 0u);
    if (r.occ3A1Raw) {
      if (r.occ3A1Consec < 2u) r.occ3A1Consec++;
      if (r.occ3A1Consec >= 2u) r.occ3A1Confirmed = true;
    } else {
      r.occ3A1Consec = 0u;
      r.occ3A1Confirmed = false;
    }
    if (unb == 0u) {
      if (r.buckle3A1Consec < 2u) r.buckle3A1Consec++;
      if (r.buckle3A1Consec >= 2u) r.buckle3A1Confirmed = true;
    } else if (unb == 1u) {
      r.buckle3A1Consec = 0u;
      r.buckle3A1Confirmed = false;
    }
  }
}

static inline void seatRestraintSnapshotPure(const SeatRestraintPure &r, uint32_t nowMs,
                                             bool &freshOut, bool &occupiedOut,
                                             bool &buckledOut) {
  auto fresh = [&](bool seen, uint32_t ms) {
    return seen && ms != 0u && (uint32_t)(nowMs - ms) <= SEAT_RESTRAINT_MAX_AGE_MS;
  };
  const bool f3C3 = fresh(r.seen3C3, r.ms3C3);
  const bool f31A = fresh(r.seen31A, r.ms31A);
  const bool f3A1 = fresh(r.seen3A1, r.ms3A1);
  freshOut = f3C3 || f31A || f3A1;

  // 占位优先级：0x31A（约束模块校验帧） / 0x3C3（右车身占位开关） / 0x3A1 后备
  if (f31A && (r.occ31ARaw == 0u || r.occ31ARaw == 1u)) {
    occupiedOut = r.occ31AConfirmed;
  } else if (f3C3 && (r.occ3C3Raw == 1u || r.occ3C3Raw == 2u)) {
    occupiedOut = r.occ3C3Confirmed;
  } else if (f3A1) {
    occupiedOut = r.occ3A1Confirmed;
  } else {
    occupiedOut = false;
  }

  // 安全带优先级：0x3C3（右车身直接安全带开关） / 0x31A / 0x3A1 后备
  if (f3C3 && (r.buckle3C3Raw == 1u || r.buckle3C3Raw == 2u)) {
    buckledOut = r.buckle3C3Confirmed;
  } else if (f31A && (r.buckle31ARaw == 0u || r.buckle31ARaw == 1u)) {
    buckledOut = r.buckle31AConfirmed;
  } else if (f3A1) {
    buckledOut = r.buckle3A1Confirmed;
  } else {
    buckledOut = false;
  }
}
