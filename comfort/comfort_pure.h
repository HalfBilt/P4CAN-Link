#pragma once
#include <stdint.h>
#include <string.h>
#include "../tesla_can_fields_pure.h"

// ─────────────────────────────────────────────────────────────
// 舒适功能 · 纯逻辑层（无 Arduino 依赖，可单独编译 / 主机测试）
//
// 1) 分座位安全带提醒抑制（echo-edit，只改「未系 → 已系」相关 bit）
//    座位位图 bit0..bit4 = 主驾 / 副驾 / 后排左 / 后排中 / 后排右。
//    只修改各帧里明确为「未系」的字段，不碰占位、不碰其它开关位：
//      0x3C2 VCLEFT_switchStatus  mux0
//          d6[1:0] frontBuckleSwitch        主驾  1=未系 -> 2=已系
//          d6[5:4] rearLeftBuckleSwitch     后排左
//          d7[7:6] rearCenterBuckleSwitch   后排中
//      0x3C3 VCRIGHT_switchStatus (DLC7，无 mux)
//          d5[1:0] frontBuckleSwitch        副驾
//          d5[5:4] rearCenterBuckleSwitch   后排中
//          d5[7:6] rearRightBuckleSwitch    后排右
//      0x31A VCRIGHT_restraintStatus（加法校验，DLC8）
//          d0[4:3] frontBuckle               副驾  0=未系 -> 1=已系
//      0x3A1 VCFRONT_vehicleStatus（加法校验 + 4bit 计数器，DLC8）
//          d3 bit6 driverBuckleStatus        主驾  0 -> 1
//          d4[1:0] driverUnbuckled           主驾  CHIME_OCCUPIED_AND_UNBUCKLED(1) -> 0
//          d4[3:2] passengerUnbuckled        副驾
//          d4[5:4] 2RowLeftUnbuckled         后排左
//          d4[7:6] 2RowCenterUnbuckled       后排中
//          d5[1:0] 2RowRightUnbuckled        后排右
//        SNA(2) 等异常值保持原样，不猜测。
//
// 2) 空调自动干燥（0x2F3 UI_hvacRequest echo-edit）
//      0x2F3（DLC5，无校验/计数器）：
//        d2[3:0] BlowerSegment      -> 低风量（默认 2 档）
//        d2[5:4] Recirc             -> 2 FRESH
//        d2[7:6] ACDisable          -> 1 OFF（压缩机不工作，仅吹风干燥）
//        d3[1:0] ManualDefogState   -> 0 NONE
//        d3[4:2] UserPowerState     -> 1 ON
//        d3[7:5] SecondRowState     -> 1 OFF（只吹前排）
//        d4[2:1] KeepClimateOn      -> 0 OFF
//      温度设定 / 出风方向 / 建模风道温度位保持原车模板不变。
//
// 所有位定义来自 joshwardell/Model3CAN（VEH.dbc）并与本地
// seat_control_pure.h / tesla_can_fields_pure.h 的既有解析交叉核对。
// 纯逻辑只证明帧构造正确；车端是否接受回显改写必须在台架 / 实车确认。
// ─────────────────────────────────────────────────────────────

enum ComfortSeat : uint8_t {
  COMFORT_SEAT_DRIVER = 0,
  COMFORT_SEAT_FRONT_PASSENGER = 1,
  COMFORT_SEAT_REAR_LEFT = 2,
  COMFORT_SEAT_REAR_CENTER = 3,
  COMFORT_SEAT_REAR_RIGHT = 4,
  COMFORT_SEAT_COUNT = 5
};
#define COMFORT_SEAT_BIT(s) (1u << (uint8_t)(s))
#define COMFORT_SEAT_MASK_ALL 0x1Fu

static const uint16_t COMFORT_ID_SWITCH_L = 0x3C2u;
static const uint16_t COMFORT_ID_SWITCH_R = 0x3C3u;
static const uint16_t COMFORT_ID_RESTRAINT_R = 0x31Au;
static const uint16_t COMFORT_ID_FRONT_STATUS = 0x3A1u;
static const uint16_t COMFORT_ID_HVAC_REQ = 0x2F3u;
static const uint16_t COMFORT_ID_HVAC_STATUS = 0x243u;

static inline bool comfortSeatMaskValidPure(uint8_t mask) {
  return (mask & (uint8_t)~COMFORT_SEAT_MASK_ALL) == 0u;
}

// ── Switch frames: only SWITCH_OFF(1) -> SWITCH_ON(2); keep SNA(0)/FAULT(3) ──
static inline bool comfortPatchSwitchFieldPure(uint8_t &byte, uint8_t shift, bool enabled,
                                               bool &changed) {
  if (!enabled) return false;
  const uint8_t mask = (uint8_t)(0x03u << shift);
  if (((byte >> shift) & 0x03u) != 1u) return false;
  byte = (uint8_t)((byte & (uint8_t)~mask) | (uint8_t)(0x02u << shift));
  changed = true;
  return true;
}

static inline bool comfortPatchSwitchLeftPure(uint8_t *d, uint8_t dlc, uint8_t seatMask) {
  if (!d || dlc != 8u || (d[0] & 0x03u) != 0u) return false;
  if (!comfortSeatMaskValidPure(seatMask)) return false;
  bool changed = false;
  comfortPatchSwitchFieldPure(d[6], 0u,
      (seatMask & COMFORT_SEAT_BIT(COMFORT_SEAT_DRIVER)) != 0u, changed);
  comfortPatchSwitchFieldPure(d[6], 4u,
      (seatMask & COMFORT_SEAT_BIT(COMFORT_SEAT_REAR_LEFT)) != 0u, changed);
  comfortPatchSwitchFieldPure(d[7], 6u,
      (seatMask & COMFORT_SEAT_BIT(COMFORT_SEAT_REAR_CENTER)) != 0u, changed);
  return changed;
}

static inline bool comfortPatchSwitchRightPure(uint8_t *d, uint8_t dlc, uint8_t seatMask) {
  if (!d || dlc < 6u) return false;
  if (!comfortSeatMaskValidPure(seatMask)) return false;
  bool changed = false;
  comfortPatchSwitchFieldPure(d[5], 0u,
      (seatMask & COMFORT_SEAT_BIT(COMFORT_SEAT_FRONT_PASSENGER)) != 0u, changed);
  comfortPatchSwitchFieldPure(d[5], 4u,
      (seatMask & COMFORT_SEAT_BIT(COMFORT_SEAT_REAR_CENTER)) != 0u, changed);
  comfortPatchSwitchFieldPure(d[5], 6u,
      (seatMask & COMFORT_SEAT_BIT(COMFORT_SEAT_REAR_RIGHT)) != 0u, changed);
  return changed;
}

// ── 0x31A VCRIGHT_restraintStatus (front passenger, additive checksum) ──
static inline bool comfortPatchRestraint31APure(uint8_t *d, uint8_t dlc, uint8_t seatMask) {
  if (!d || dlc != 8u) return false;
  if (!comfortSeatMaskValidPure(seatMask)) return false;
  if ((seatMask & COMFORT_SEAT_BIT(COMFORT_SEAT_FRONT_PASSENGER)) == 0u) return false;
  if (d[7] != teslaAdditiveChecksumPure(COMFORT_ID_RESTRAINT_R, d)) return false;
  if (((d[0] >> 3) & 0x03u) != 0u) return false;   // already buckled / SNA / fault
  d[0] = (uint8_t)((d[0] & (uint8_t)~0x18u) | 0x08u);
  d[7] = teslaAdditiveChecksumPure(COMFORT_ID_RESTRAINT_R, d);
  return true;
}

// ── 0x3A1 VCFRONT_vehicleStatus (additive checksum with model-dependent seed) ──
// The seed byte is learned from the frame itself (delta checksum), so Model 3 /
// Model Y / YL seeds all work without a hard-coded table. When bumpCounter is
// true the 4-bit rolling counter advances so the E2E receiver accepts the echo
// instead of discarding it as a duplicate of the stock frame.
static inline uint8_t comfortAdditiveSeedPure(const uint8_t *d, uint8_t checksumIdx) {
  uint16_t sum = 0u;
  for (uint8_t i = 0u; i < checksumIdx; ++i) sum += d[i];
  return (uint8_t)(d[checksumIdx] - (uint8_t)sum);
}

static inline uint8_t comfortAdditiveChecksumPure(uint8_t seed, const uint8_t *d,
                                                  uint8_t checksumIdx) {
  uint16_t sum = seed;
  for (uint8_t i = 0u; i < checksumIdx; ++i) sum += d[i];
  return (uint8_t)sum;
}

static inline bool comfortClearChimeFieldPure(uint8_t &byte, uint8_t shift, bool enabled,
                                              bool &changed) {
  if (!enabled) return false;
  if (((byte >> shift) & 0x03u) != 1u) return false;   // 1=OCCUPIED_AND_UNBUCKLED only; keep SNA(2)
  byte = (uint8_t)(byte & (uint8_t)~(0x03u << shift));
  changed = true;
  return true;
}

static inline bool comfortPatchFrontStatus3A1Pure(uint8_t *d, uint8_t dlc, uint8_t seatMask,
                                                  bool bumpCounter) {
  if (!d || dlc != 8u) return false;
  if (!comfortSeatMaskValidPure(seatMask)) return false;
  if (seatMask == 0u) return false;
  const uint8_t seed = comfortAdditiveSeedPure(d, 7u);
  bool changed = false;
  if ((seatMask & COMFORT_SEAT_BIT(COMFORT_SEAT_DRIVER)) != 0u) {
    if ((d[4] & 0x03u) == 1u) {
      d[4] = (uint8_t)(d[4] & (uint8_t)~0x03u);
      changed = true;
    }
    if ((d[3] & 0x40u) == 0u) {
      d[3] = (uint8_t)(d[3] | 0x40u);
      changed = true;
    }
  }
  comfortClearChimeFieldPure(d[4], 2u,
      (seatMask & COMFORT_SEAT_BIT(COMFORT_SEAT_FRONT_PASSENGER)) != 0u, changed);
  comfortClearChimeFieldPure(d[4], 4u,
      (seatMask & COMFORT_SEAT_BIT(COMFORT_SEAT_REAR_LEFT)) != 0u, changed);
  comfortClearChimeFieldPure(d[4], 6u,
      (seatMask & COMFORT_SEAT_BIT(COMFORT_SEAT_REAR_CENTER)) != 0u, changed);
  comfortClearChimeFieldPure(d[5], 0u,
      (seatMask & COMFORT_SEAT_BIT(COMFORT_SEAT_REAR_RIGHT)) != 0u, changed);
  if (!changed) return false;
  if (bumpCounter) {
    const uint8_t ctr = (uint8_t)(((d[6] >> 4) + 1u) & 0x0Fu);
    d[6] = (uint8_t)((d[6] & 0x0Fu) | (uint8_t)(ctr << 4));
  }
  d[7] = comfortAdditiveChecksumPure(seed, d, 7u);
  return true;
}

// ── 0x2F3 UI_hvacRequest decoding / drying echo builder ──
struct ComfortHvacReqPure {
  uint8_t tempLeftRaw = 0, tempRightRaw = 0;
  uint8_t distribution = 0, blower = 0, recirc = 0, acDisable = 0;
  uint8_t manualDefog = 0, power = 0, secondRow = 0, keepClimate = 0;
};

static inline uint8_t comfortByteBitsPure(uint8_t byte, uint8_t shift, uint8_t width) {
  const uint8_t mask = (uint8_t)((1u << width) - 1u);
  return (uint8_t)((byte >> shift) & mask);
}

static inline void comfortSetByteBitsPure(uint8_t &byte, uint8_t shift, uint8_t width,
                                          uint8_t value) {
  const uint8_t mask = (uint8_t)(((1u << width) - 1u) << shift);
  byte = (uint8_t)((byte & (uint8_t)~mask) | (uint8_t)((value << shift) & mask));
}

static inline bool comfortParseHvacReqPure(const uint8_t *d, uint8_t dlc,
                                           ComfortHvacReqPure &out) {
  if (!d || dlc < 5u) return false;
  out.tempLeftRaw = comfortByteBitsPure(d[0], 0u, 5u);
  out.tempRightRaw = comfortByteBitsPure(d[1], 0u, 5u);
  out.distribution = comfortByteBitsPure(d[1], 5u, 3u);
  out.blower = comfortByteBitsPure(d[2], 0u, 4u);
  out.recirc = comfortByteBitsPure(d[2], 4u, 2u);
  out.acDisable = comfortByteBitsPure(d[2], 6u, 2u);
  out.manualDefog = comfortByteBitsPure(d[3], 0u, 2u);
  out.power = comfortByteBitsPure(d[3], 2u, 3u);
  out.secondRow = comfortByteBitsPure(d[3], 5u, 3u);
  out.keepClimate = comfortByteBitsPure(d[4], 1u, 2u);
  return true;
}

// AC compressor is requested: power on (any non-OFF state), ACDisable != OFF(1),
// blower segment > 0. Used to decide whether the evaporator is "wet".
static inline bool comfortHvacAcActivePure(const ComfortHvacReqPure &r) {
  return r.power != 0u && r.acDisable != 1u && r.blower != 0u;
}

static inline bool comfortPatchHvacDryPure(uint8_t *d, uint8_t dlc, uint8_t blowerSegment) {
  if (!d || dlc < 5u) return false;
  if (blowerSegment < 1u || blowerSegment > 11u) return false;
  uint8_t before[5] = {};
  memcpy(before, d, 5u);
  comfortSetByteBitsPure(d[2], 0u, 4u, blowerSegment);  // BlowerSegment low
  comfortSetByteBitsPure(d[2], 4u, 2u, 2u);             // Recirc = FRESH
  comfortSetByteBitsPure(d[2], 6u, 2u, 1u);             // ACDisable = OFF
  comfortSetByteBitsPure(d[3], 0u, 2u, 0u);             // ManualDefogState = NONE
  comfortSetByteBitsPure(d[3], 2u, 3u, 1u);             // UserPowerState = ON
  comfortSetByteBitsPure(d[3], 5u, 3u, 1u);             // SecondRowState = OFF
  comfortSetByteBitsPure(d[4], 1u, 2u, 0u);             // KeepClimateOn = OFF
  return memcmp(before, d, 5u) != 0;
}

static inline bool comfortPatchHvacOffPure(uint8_t *d, uint8_t dlc) {
  if (!d || dlc < 5u) return false;
  uint8_t before[5] = {};
  memcpy(before, d, 5u);
  comfortSetByteBitsPure(d[2], 0u, 4u, 0u);             // BlowerSegment = 0
  comfortSetByteBitsPure(d[2], 6u, 2u, 1u);             // ACDisable = OFF
  comfortSetByteBitsPure(d[3], 0u, 2u, 0u);             // ManualDefogState = NONE
  comfortSetByteBitsPure(d[3], 2u, 3u, 0u);             // UserPowerState = OFF
  comfortSetByteBitsPure(d[3], 5u, 3u, 1u);             // SecondRowState = OFF
  comfortSetByteBitsPure(d[4], 1u, 2u, 0u);             // KeepClimateOn = OFF
  return memcmp(before, d, 5u) != 0;
}

// ── 0x243 VCRIGHT_hvacStatus (mux0) ──
struct ComfortHvacStatusPure {
  bool acRunning = false;
  uint8_t power = 0, blower = 0, recirc = 0, secondRow = 0;
};

static inline bool comfortParseHvacStatusPure(const uint8_t *d, uint8_t dlc,
                                              ComfortHvacStatusPure &out) {
  if (!d || dlc < 8u || (d[0] & 0x03u) != 0u) return false;
  out.acRunning = ((d[6] >> 2) & 0x01u) != 0u;
  out.power = comfortByteBitsPure(d[6], 3u, 3u);
  out.recirc = comfortByteBitsPure(d[6], 0u, 2u);
  out.blower = comfortByteBitsPure(d[5], 4u, 4u);
  out.secondRow = comfortByteBitsPure(d[7], 0u, 3u);
  return true;
}
