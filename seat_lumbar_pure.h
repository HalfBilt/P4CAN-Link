#pragma once
#include <stdint.h>
#include "seat_control_pure.h"

// ─────────────────────────────────────────────────────────────
// 四向腰托 + 座椅按摩 · 纯逻辑层
//
// 全部只驱动 0x4F3 的 d[2]（byte2），绝不碰 byte0/byte1（四轴）——
// 与出过锁挡事故的 0x3C2 不是同一帧。
//
// 腰托位（与实车实体按键半字节对齐）：
//   主驾：上 0x01(bit0) 下 0x02(bit1) 收回 0x10(bit4) 顶出 0x20(bit5)
//   副驾：上 0x04(bit2) 下 0x08(bit3) 收回 0x40(bit6) 顶出 0x80(bit7)
//
// 按摩：15 Hz 采样不到的慢动作电机，靠「掩码 + 保持时长」排出节奏即可。
// 每一步只允许一个方向位（对角模式允许 up+out 组合），中间留空档让电机
// 松开 —— 连续换向不松手会让电机原地抖，还会明显发烫。
//
// 注意：原车 0x4F3 每 500 ms 会发一帧全零空闲帧，固件用 20 ms 周期重发 +
// 收到空闲帧立即对冲（见 seat_control.h）来保持节奏，否则按摩会一顿一顿。
// ─────────────────────────────────────────────────────────────

enum SeatMassageModePure : uint8_t {
  SEAT_MSG_NONE  = 0,
  SEAT_MSG_PRESS = 1,   // 前后深压（顶出 ↔ 收回）
  SEAT_MSG_WAVE  = 2,   // 上下波浪（上 ↔ 下）
  SEAT_MSG_KNEAD = 3,   // 十字揉捏（上 → 顶出 → 下 → 收回）
  SEAT_MSG_PULSE = 4,   // 定点脉动（顶出快脉冲）
  SEAT_MSG_DIAG  = 5,   // 对角揉捏（上+顶出 ↔ 下+收回）
};

// 方向位：可组合
static constexpr uint8_t SEAT_LUMB_UP   = 0x01u;
static constexpr uint8_t SEAT_LUMB_DOWN = 0x02u;
static constexpr uint8_t SEAT_LUMB_OUT  = 0x04u;
static constexpr uint8_t SEAT_LUMB_IN   = 0x08u;

struct SeatMassageStepPure {
  uint8_t dirs;      // 0 = 松手
  uint16_t holdMs;
};

struct SeatMassageCurvePure {
  uint8_t steps;
  SeatMassageStepPure seq[8];
};

// 5 条曲线。节奏总长都在 2.2–3.6 s，肉眼是「揉」而不是「抽」。
static constexpr SeatMassageCurvePure SEAT_MASSAGE_CURVES[6] = {
    // NONE
    {0, {{0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}, {0, 0}}},
    // PRESS：顶出 700 → 松 260 → 收回 700 → 松 260
    {4, {{SEAT_LUMB_OUT, 700}, {0, 260}, {SEAT_LUMB_IN, 700}, {0, 260},
         {0, 0}, {0, 0}, {0, 0}, {0, 0}}},
    // WAVE：上 520 → 松 140 → 下 520 → 松 140
    {4, {{SEAT_LUMB_UP, 520}, {0, 140}, {SEAT_LUMB_DOWN, 520}, {0, 140},
         {0, 0}, {0, 0}, {0, 0}, {0, 0}}},
    // KNEAD：上 → 顶出 → 下 → 收回，每步 340 ms 不留空档（十字连续感）
    {4, {{SEAT_LUMB_UP, 340}, {SEAT_LUMB_OUT, 340}, {SEAT_LUMB_DOWN, 340},
         {SEAT_LUMB_IN, 340}, {0, 0}, {0, 0}, {0, 0}, {0, 0}}},
    // PULSE：顶出 170 → 松 300 → 顶出 170 → 松 300（定点脉动）
    {4, {{SEAT_LUMB_OUT, 170}, {0, 300}, {SEAT_LUMB_OUT, 170}, {0, 300},
         {0, 0}, {0, 0}, {0, 0}, {0, 0}}},
    // DIAG：上+顶出 560 → 松 200 → 下+收回 560 → 松 200
    {4, {{(uint8_t)(SEAT_LUMB_UP | SEAT_LUMB_OUT), 560}, {0, 200},
         {(uint8_t)(SEAT_LUMB_DOWN | SEAT_LUMB_IN), 560}, {0, 200},
         {0, 0}, {0, 0}, {0, 0}, {0, 0}}},
};

static inline const SeatMassageCurvePure &seatMassageCurvePure(uint8_t mode) {
  return SEAT_MASSAGE_CURVES[(mode < 6u) ? mode : 0u];
}

static inline const char *seatMassageNamePure(uint8_t mode) {
  switch (mode) {
    case SEAT_MSG_PRESS: return "press";
    case SEAT_MSG_WAVE:  return "wave";
    case SEAT_MSG_KNEAD: return "knead";
    case SEAT_MSG_PULSE: return "pulse";
    case SEAT_MSG_DIAG:  return "diag";
    default: return "off";
  }
}

// 方向位 → 该侧 0x4F3 byte2 掩码（uint32 的 bit16..23）
static inline uint32_t seatLumbarMaskFromDirsPure(uint8_t side, uint8_t dirs) {
  if (side >= SEAT_SIDE_COUNT) return 0u;
  const SeatMaskSetPure &m = SEAT_MASKS[side];
  uint32_t out = 0u;
  if (dirs & SEAT_LUMB_UP)   out |= m.lumbarUp;
  if (dirs & SEAT_LUMB_DOWN) out |= m.lumbarDown;
  if (dirs & SEAT_LUMB_OUT)  out |= m.lumbarOut;
  if (dirs & SEAT_LUMB_IN)   out |= m.lumbarIn;
  return out;
}

// 手动腰托：把方向位当作一个「长按掩码」，直接交给 seatManualStart 的
// 同一套租约机制（按住 400 ms 续租一次，松手归零）。
static inline uint32_t seatLumbarManualMaskPure(uint8_t side, uint8_t dirs) {
  return seatLumbarMaskFromDirsPure(side, dirs);
}
