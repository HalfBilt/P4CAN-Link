#pragma once
#include <stdint.h>
#include <string.h>
#include "tesla_can_fields_pure.h"

// ─────────────────────────────────────────────────────────────
// 前排座椅调节 / 座椅记忆 · 纯逻辑层（无 Arduino 依赖，可单独编译）
//
// 移植自 VictorHall6055/P4can-universal-noreboot-plus 的 seat_memory，
// 位定义全部重新对照官方 DBC 核过（Model3 2026.26.6.5 · VEH.dbc）。
//
// 帧与位
// ------
//   0x4E3 VCRIGHT_seatStatus  m5   副驾位置反馈
//        frontSeatTrackPosReal  3|12   mm     signed [-2048..2047]
//        frontSeatBackPosReal  16|12   0.1°   signed
//        frontSeatLiftPosReal  28|12   mm     signed
//        frontSeatTiltPosReal  40|12   0.1°   signed
//   0x4E2 VCLEFT_seatStatus   m5   主驾位置反馈（布局与 0x4E3 完全一致）
//   0x4F3 UI_frontSeatRequests     控制帧（GTW 发，VCRIGHT/VCLEFT 执行）
//        右：TrackFwd 0 / TrackBack 1 / BackBack 4 / BackFwd 5
//            TiltUp 8 / TiltDown 9 / LiftUp 12 / LiftDown 13
//        左：TrackFwd 2 / TrackBack 3 / BackBack 6 / BackFwd 7
//            TiltUp 10 / TiltDown 11 / LiftUp 14 / LiftDown 15
//        bit16..23 腰托（左右各四路），本模块不动；DLC=4，无计数器/校验。
//        发送周期：DBC 属性 GenMsgCycleTime = 500 ms（GTW 每 0.5 s 广播一次，
//        空闲时掩码为 0）。本模块按 50 ms 发，比车快 10 倍，保证按住期间
//        一直是我们的请求在总线上生效 —— 但每 500 ms 车那条零掩码帧会插进来
//        一次，电机因此可能每 0.5 s 顿一下，属正常现象。
//        bit24..26 UI_seatAdjustmentSource：
//            0 INACTIVE / 1 BOTTOM_BAR_DRIVER / 2 BOTTOM_BAR_PASSENGER
//            3 MFC / 4 QUICK_CONTROLS / 5 PROFILE_CREATION
//        ← 这一项是上游实现里最容易踩空的地方：它整帧套用抓到的模板，
//          若模板是在「没人按」的时刻抓的，source 就是 INACTIVE(0)，
//          座椅控制器很可能直接忽略这条请求。本实现每帧显式写入
//          副驾=2 / 主驾=1，不依赖模板。
//
// 关键一点：0x4F3 左右两侧各占 8 个 bit，共用 byte0/byte1。组帧时只写本侧
// 的 8 个 bit，byte2（腰托）保持 0，byte3 写 source —— 既不把另一侧正在按
// 的请求清零，也不会把模板里十分钟前的腰托请求重放出去。
//
//   0x31A VCRIGHT_restraintStatus  副驾占位 / 安全带（带加和校验）
//        frontOccupancyStatus 0|3   0=无人 1=有人
//        frontBuckleStatus    3|2   0=未系 1=已系
//        checksum 56|8 = ID_hi + ID_lo + d0..d6（与本固件 teslaAdditiveChecksumPure 一致）
//   0x3C3 VCRIGHT_switchStatus     m1：副驾物理座椅按键（2=按下）+ 占位/安全带
//        frontOccupancySwitch 42|2 （d5 bit2..3）1=无人 2=有人
//        buckle               40|2 （d5 bit0..1）1=未系 2=已系
//   0x3C2 VCLEFT_switchStatus      m0：主驾物理座椅按键（2=按下）
//        frontSeat* 8..23 每 2 bit 一路，腰托 24..30
//   0x3A1 VCFRONT_vehicleStatus    后备：d1 bit0 副驾有人，d4 bit3..2 未系(0=系)
// ─────────────────────────────────────────────────────────────

static constexpr uint16_t SEAT_ID_STATUS_LEFT   = 0x4E2u;
static constexpr uint16_t SEAT_ID_STATUS_RIGHT  = 0x4E3u;
static constexpr uint16_t SEAT_ID_REQUEST       = 0x4F3u;
static constexpr uint16_t SEAT_ID_R_RESTRAINT   = 0x31Au;
static constexpr uint16_t SEAT_ID_R_SWITCH      = 0x3C3u;
static constexpr uint16_t SEAT_ID_L_SWITCH      = 0x3C2u;
static constexpr uint16_t SEAT_ID_FRONT_STATUS  = 0x3A1u;

static constexpr uint8_t SEAT_SIDE_L = 0u;
static constexpr uint8_t SEAT_SIDE_R = 1u;
static constexpr uint8_t SEAT_SIDE_COUNT = 2u;

// UI_seatAdjustmentSource 取值（见 DBC VAL_ 1267）
static constexpr uint8_t SEAT_SRC_BOTTOM_BAR_DRIVER    = 1u;
static constexpr uint8_t SEAT_SRC_BOTTOM_BAR_PASSENGER = 2u;

struct SeatMaskSetPure {
  uint32_t fwd;       // track forward
  uint32_t back;      // track back
  uint32_t recline;   // backrest recline
  uint32_t upright;   // backrest forward
  uint32_t tiltUp;
  uint32_t tiltDown;
  uint32_t liftUp;
  uint32_t liftDown;
  uint32_t all;
  uint8_t byteMask0;  // 本侧在 byte0 占用的 bit
  uint8_t byteMask1;  // 本侧在 byte1 占用的 bit
  uint8_t source;     // 组帧时写进 byte3 的来源枚举
  // ── byte2：四向腰托（uint32 的 bit16..23 承载，正好对应 d[2] 的 8 个 bit）
  //    主驾 上 bit0 / 下 bit1 / 收回 bit4 / 顶出 bit5
  //    副驾 上 bit2 / 下 bit3 / 收回 bit6 / 顶出 bit7（左右对称 << 2）
  uint32_t lumbarUp;
  uint32_t lumbarDown;
  uint32_t lumbarOut;   // 顶出 / 鼓起
  uint32_t lumbarIn;    // 收回 / 泄压
  uint32_t allLumbar;
  uint8_t byteMask2;
};

static constexpr SeatMaskSetPure SEAT_MASKS[SEAT_SIDE_COUNT] = {
    // 主驾（左侧）：bit 2/3/6/7 + 10/11/14/15；腰托 d2 = 0x01/0x02/0x10/0x20
    {0x00000004u, 0x00000008u, 0x00000040u, 0x00000080u,
     0x00000400u, 0x00000800u, 0x00004000u, 0x00008000u,
     0x0000CCCCu, 0xCCu, 0xCCu, SEAT_SRC_BOTTOM_BAR_DRIVER,
     0x00010000u, 0x00020000u, 0x00200000u, 0x00100000u,
     0x00FF0000u, 0xFFu},
    // 副驾（右侧）：bit 0/1/4/5 + 8/9/12/13；腰托 d2 = 0x04/0x08/0x40/0x80
    {0x00000001u, 0x00000002u, 0x00000010u, 0x00000020u,
     0x00000100u, 0x00000200u, 0x00001000u, 0x00002000u,
     0x00003333u, 0x33u, 0x33u, SEAT_SRC_BOTTOM_BAR_PASSENGER,
     0x00040000u, 0x00080000u, 0x00800000u, 0x00400000u,
     0x00FF0000u, 0xFFu},
};

// 12bit 原始值里 0xFFF 是 SNA / 未标定
static constexpr uint16_t SEAT_RAW_INVALID = 0x0FFFu;
// 到位死区：track/lift 是 mm，back/tilt 是 0.1°。5 个单位吃掉传感器抖动，
// 又不会让座椅停在明显偏离的位置。
static constexpr int16_t SEAT_DEADBAND = 5;
// 20 ms 一步 × 1250 = 25 s 硬上限（整段行程正常 < 12 s）
static constexpr uint16_t SEAT_RECALL_MAX_TICKS = 1250u;
static constexpr uint32_t SEAT_SERVICE_PERIOD_MS = 20u;
// 手动租约：页面按住时每 400 ms 续一次，松手立刻 stop
static constexpr uint32_t SEAT_MANUAL_LEASE_MS = 750u;
static constexpr uint32_t SEAT_POS_MAX_AGE_MS = 1500u;
static constexpr uint32_t SEAT_RESTRAINT_MAX_AGE_MS = 1500u;
static constexpr uint32_t SEAT_SELF_ECHO_MS = 120u;
static constexpr uint32_t SEAT_UNOCCUPIED_SETTLE_MS = 1500u;

enum SeatActionPure : uint8_t {
  SEAT_ACT_IDLE = 0,
  SEAT_ACT_RECALL_OCC = 1,
  SEAT_ACT_RECALL_UNOCC = 2,
  SEAT_ACT_MANUAL = 3,
  SEAT_ACT_MASSAGE = 4
};

enum SeatResultPure : uint8_t {
  SEAT_RES_NONE = 0,
  SEAT_RES_REACHED = 1,
  SEAT_RES_ALREADY_THERE = 2,
  SEAT_RES_YIELD = 3,       // 车上有人动了座椅 / 物理按键，主动让位
  SEAT_RES_TIMEOUT = 4,
  SEAT_RES_CANCELLED = 5,
  SEAT_RES_NO_CAN = 6,      // 门控拒绝 / 位置失效
  SEAT_RES_NO_TARGET = 7    // 该位还没保存过
};

struct SeatAxesPure {
  int16_t track;
  int16_t back;
  int16_t lift;
  int16_t tilt;
  bool valid;
};

static inline uint16_t seatReadBitsPure(const uint8_t *d, uint8_t bitOff, uint8_t bits) {
  uint16_t out = 0u;
  for (uint8_t i = 0u; i < bits; ++i) {
    const uint8_t b = (uint8_t)(bitOff + i);
    if (((d[b >> 3] >> (b & 7u)) & 1u) != 0u) out = (uint16_t)(out | (1u << i));
  }
  return out;
}

static inline int16_t seatSignExtend12Pure(uint16_t raw) {
  return (raw & 0x0800u) ? (int16_t)(raw | 0xF000u) : (int16_t)raw;
}

// mux5 一帧同时给出四轴真实位置（mm / 0.1°），不必凑齐 mux0..3。
static inline bool seatDecodeStatusPure(uint16_t id, const uint8_t *d, uint8_t dlc,
                                        SeatAxesPure &out) {
  out = SeatAxesPure{};
  if (d == nullptr || dlc < 7u) return false;
  if (id != SEAT_ID_STATUS_LEFT && id != SEAT_ID_STATUS_RIGHT) return false;
  if ((d[0] & 0x07u) != 5u) return false;
  const uint16_t tRaw = seatReadBitsPure(d, 3u, 12u);
  const uint16_t bRaw = seatReadBitsPure(d, 16u, 12u);
  const uint16_t lRaw = seatReadBitsPure(d, 28u, 12u);
  const uint16_t kRaw = seatReadBitsPure(d, 40u, 12u);
  if (tRaw == SEAT_RAW_INVALID || bRaw == SEAT_RAW_INVALID ||
      lRaw == SEAT_RAW_INVALID || kRaw == SEAT_RAW_INVALID) {
    return false;
  }
  out.track = seatSignExtend12Pure(tRaw);
  out.back = seatSignExtend12Pure(bRaw);
  out.lift = seatSignExtend12Pure(lRaw);
  out.tilt = seatSignExtend12Pure(kRaw);
  out.valid = true;
  return true;
}

static inline bool seatAxesEqualPure(const SeatAxesPure &a, const SeatAxesPure &b) {
  return a.valid && b.valid && a.track == b.track && a.back == b.back &&
         a.lift == b.lift && a.tilt == b.tilt;
}

// 闭环：当前位置和目标位置比，只对超出死区的轴给方向 bit。
static inline uint32_t seatClosedLoopMaskPure(uint8_t side, const SeatAxesPure &cur,
                                              const SeatAxesPure &tgt,
                                              int16_t deadband = SEAT_DEADBAND) {
  if (!cur.valid || !tgt.valid || side >= SEAT_SIDE_COUNT) return 0u;
  const SeatMaskSetPure &m = SEAT_MASKS[side];
  struct AxisRule {
    int16_t c;
    int16_t t;
    uint32_t incMask;
    uint32_t decMask;
  };
  const AxisRule rules[4] = {
      {cur.track, tgt.track, m.fwd, m.back},
      {cur.back, tgt.back, m.upright, m.recline},
      {cur.lift, tgt.lift, m.liftUp, m.liftDown},
      {cur.tilt, tgt.tilt, m.tiltUp, m.tiltDown},
  };
  uint32_t mask = 0u;
  for (uint8_t i = 0u; i < 4u; ++i) {
    const int32_t diff = (int32_t)rules[i].t - (int32_t)rules[i].c;
    if (diff > (int32_t)deadband) mask |= rules[i].incMask;
    else if (diff < -(int32_t)deadband) mask |= rules[i].decMask;
  }
  return mask;
}

// 组 0x4F3：byte0/1 写本侧 8 个四轴 bit，byte2 写本侧 4 个腰托 bit，
// byte3 = 来源枚举。mask 的 bit16..23 承载腰托掩码（见 SEAT_MASKS）。
// dlc 只接受 3..4，其余按 4 处理（DBC 定义 4；实车模板常见 3，byte2 正好是
// 最后一字节，腰托仍然有效）。
static inline void seatBuildRequestPure(uint8_t side, uint32_t mask, uint8_t dlc,
                                        uint8_t out[8], uint8_t &outDlc) {
  memset(out, 0, 8);
  outDlc = (dlc >= 3u && dlc <= 4u) ? dlc : 4u;
  if (side >= SEAT_SIDE_COUNT) return;
  const SeatMaskSetPure &m = SEAT_MASKS[side];
  const uint8_t low = (uint8_t)(mask & 0xFFu);
  const uint8_t high = (uint8_t)((mask >> 8) & 0xFFu);
  const uint8_t lumb = (uint8_t)((mask >> 16) & 0xFFu);
  out[0] = (uint8_t)(low & m.byteMask0);
  out[1] = (uint8_t)(high & m.byteMask1);
  out[2] = (uint8_t)(lumb & m.byteMask2);
  if (outDlc >= 4u) out[3] = (uint8_t)(m.source & 0x07u);
}

// 本侧「有人在动」判定用：四轴 + 腰托都要算，否则车自己按腰托时我们不收手。
static inline uint32_t seatAnyRequestMaskPure(uint8_t side) {
  if (side >= SEAT_SIDE_COUNT) return 0u;
  return SEAT_MASKS[side].all | SEAT_MASKS[side].allLumbar;
}

// 从 bitOff 起、每 2 bit 一路，值为 2 表示「按下」（DBC 域 1..3，2=SWITCH_ON）
static inline bool seatAnyTwoBitPressedPure(const uint8_t *d, uint8_t bitOff, uint8_t fields) {
  for (uint8_t i = 0u; i < fields; ++i) {
    const uint8_t b = (uint8_t)(bitOff + i * 2u);
    if (((d[b >> 3] >> (b & 7u)) & 0x03u) == 2u) return true;
  }
  return false;
}

// 0x3C3 m1：副驾物理按键在 bit2..15（d0 的 bit2..7 + d1 的 bit0..7）
static inline bool seatPhysicalSwitchRightPure(const uint8_t *d, uint8_t dlc) {
  if (d == nullptr || dlc < 2u) return false;
  if ((d[0] & 0x01u) != 1u) return false;   // 只认 m1，m0 那半段是车窗/喇叭
  return seatAnyTwoBitPressedPure(d, 2u, 7u);
}

// 0x3C2 m0：主驾物理按键在 bit8..30（含腰托）
static inline bool seatPhysicalSwitchLeftPure(const uint8_t *d, uint8_t dlc) {
  if (d == nullptr || dlc < 4u) return false;
  if ((d[0] & 0x01u) != 0u) return false;   // 只认 m0
  return seatAnyTwoBitPressedPure(d, 8u, 12u);
}

// 0x3C2 m0 d[3]：主驾四向腰托实体键。空闲 0x55，按下是整字节枚举值
// （上 0x59 / 下 0x56 / 突出 0x95 / 收回 0x65），不是 2 bit 域，所以上面
// 那个每 2 bit 扫描的函数抓不到它。只白名单已知四值，宁可漏判也不要
// 把车窗/喇叭状态误当成「有人在按腰托」而打断按摩。
static inline bool seatLumbarSwitchLeftPure(const uint8_t *d, uint8_t dlc) {
  if (d == nullptr || dlc < 4u) return false;
  if ((d[0] & 0x01u) != 0u) return false;   // 只认 m0
  const uint8_t k = d[3];
  return k == 0x59u || k == 0x56u || k == 0x95u || k == 0x65u;
}

// ── 副驾占位 / 安全带 ─────────────────────────────────────────
struct SeatRestraintPure {
  bool seen31A; uint32_t ms31A; uint8_t occ31ARaw; uint8_t buckle31ARaw;
  uint8_t occ31AConsec; uint8_t buckle31AConsec;
  bool occ31AConf; bool buckle31AConf;

  bool seen3C3; uint32_t ms3C3; uint8_t occ3C3Raw; uint8_t buckle3C3Raw;
  uint8_t occ3C3Consec; uint8_t buckle3C3Consec;
  bool occ3C3Conf; bool buckle3C3Conf;

  bool seen3A1; uint32_t ms3A1; bool occ3A1Raw; bool buckle3A1Raw;
  uint8_t occ3A1Consec; uint8_t buckle3A1Consec;
  bool occ3A1Conf; bool buckle3A1Conf;
};

static inline void seatRestraintObservePure(SeatRestraintPure &r, uint16_t id,
                                            const uint8_t *d, uint8_t dlc, uint32_t nowMs) {
  if (d == nullptr) return;
  const uint32_t stamp = nowMs ? nowMs : 1u;

  if (id == SEAT_ID_R_RESTRAINT && dlc == 8u) {
    // 校验不过整帧丢：安全相关判据不接受脏帧。
    if (d[7] != teslaAdditiveChecksumPure(SEAT_ID_R_RESTRAINT, d)) return;
    r.seen31A = true;
    r.ms31A = stamp;
    r.occ31ARaw = (uint8_t)(d[0] & 0x07u);
    r.buckle31ARaw = (uint8_t)((d[0] >> 3) & 0x03u);
    if (r.occ31ARaw == 1u) {
      if (r.occ31AConsec < 2u) r.occ31AConsec++;
      if (r.occ31AConsec >= 2u) r.occ31AConf = true;
    } else if (r.occ31ARaw == 0u) {
      r.occ31AConsec = 0u;
      r.occ31AConf = false;
    }
    if (r.buckle31ARaw == 1u) {
      if (r.buckle31AConsec < 2u) r.buckle31AConsec++;
      if (r.buckle31AConsec >= 2u) r.buckle31AConf = true;
    } else if (r.buckle31ARaw == 0u) {
      r.buckle31AConsec = 0u;
      r.buckle31AConf = false;
    }
  } else if (id == SEAT_ID_R_SWITCH && dlc >= 6u) {
    r.seen3C3 = true;
    r.ms3C3 = stamp;
    r.buckle3C3Raw = (uint8_t)(d[5] & 0x03u);
    r.occ3C3Raw = (uint8_t)((d[5] >> 2) & 0x03u);
    if (r.occ3C3Raw == 2u) {
      if (r.occ3C3Consec < 2u) r.occ3C3Consec++;
      if (r.occ3C3Consec >= 2u) r.occ3C3Conf = true;
    } else if (r.occ3C3Raw == 1u) {
      r.occ3C3Consec = 0u;
      r.occ3C3Conf = false;
    }
    if (r.buckle3C3Raw == 2u) {
      if (r.buckle3C3Consec < 2u) r.buckle3C3Consec++;
      if (r.buckle3C3Consec >= 2u) r.buckle3C3Conf = true;
    } else if (r.buckle3C3Raw == 1u) {
      r.buckle3C3Consec = 0u;
      r.buckle3C3Conf = false;
    }
  } else if (id == SEAT_ID_FRONT_STATUS && dlc == 8u) {
    r.seen3A1 = true;
    r.ms3A1 = stamp;
    r.occ3A1Raw = (d[1] & 0x01u) != 0u;
    const uint8_t unb = (uint8_t)((d[4] >> 2) & 0x03u);
    r.buckle3A1Raw = (unb == 0u);
    if (r.occ3A1Raw) {
      if (r.occ3A1Consec < 2u) r.occ3A1Consec++;
      if (r.occ3A1Consec >= 2u) r.occ3A1Conf = true;
    } else {
      r.occ3A1Consec = 0u;
      r.occ3A1Conf = false;
    }
    if (unb == 0u) {
      if (r.buckle3A1Consec < 2u) r.buckle3A1Consec++;
      if (r.buckle3A1Consec >= 2u) r.buckle3A1Conf = true;
    } else if (unb == 1u) {
      r.buckle3A1Consec = 0u;
      r.buckle3A1Conf = false;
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

  if (f31A && (r.occ31ARaw == 0u || r.occ31ARaw == 1u)) {
    occupiedOut = r.occ31AConf;
  } else if (f3C3 && (r.occ3C3Raw == 1u || r.occ3C3Raw == 2u)) {
    occupiedOut = r.occ3C3Conf;
  } else if (f3A1) {
    occupiedOut = r.occ3A1Conf;
  } else {
    occupiedOut = false;
  }

  if (f3C3 && (r.buckle3C3Raw == 1u || r.buckle3C3Raw == 2u)) {
    buckledOut = r.buckle3C3Conf;
  } else if (f31A && (r.buckle31ARaw == 0u || r.buckle31ARaw == 1u)) {
    buckledOut = r.buckle31AConf;
  } else if (f3A1) {
    buckledOut = r.buckle3A1Conf;
  } else {
    buckledOut = false;
  }
}
