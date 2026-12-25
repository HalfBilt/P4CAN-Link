#include <cassert>
#include <cstdint>
#include <iostream>

#include "../gear_shift_pure.h"

namespace {

using namespace albert_gear;

void make0x678(uint8_t counter, uint8_t out[7]) {
  out[1] = counter & 0x0F;
  out[2] = 0x10;
  out[3] = 0x20;
  out[4] = 0x30;
  out[5] = 0x40;
  out[6] = 0x50;
  uint16_t sum = 0x7E;
  for (int i = 1; i <= 6; ++i) sum += out[i];
  out[0] = static_cast<uint8_t>(sum & 0xFF);
}

void feedGear(AlbertGearController& c, uint8_t gearCode, uint32_t t) {
  uint8_t d[8]{};
  d[2] = static_cast<uint8_t>((gearCode & 7) << 5);
  c.onCanFrame(LogicalBus::Ch, 0x118, 8, d, t);
}

void feedBrake(AlbertGearController& c, bool pressed, uint32_t t) {
  uint8_t d[8]{};
  d[3] = pressed ? 0x40 : 0x00;
  c.onCanFrame(LogicalBus::Ch, 0x145, 8, d, t);
}

void feedBelt(AlbertGearController& c, uint32_t t) {
  uint8_t d[8]{};
  d[0] = (1 << 3) | 1;
  uint16_t sum = 0x0D;
  for (int i = 0; i < 7; ++i) sum += d[i];
  d[7] = static_cast<uint8_t>(sum & 0xFF);
  c.onCanFrame(LogicalBus::Party, 0x30A, 8, d, t);
}

void feedSpeedZero(AlbertGearController& c, uint32_t t) {
  uint8_t d[8]{};
  const uint16_t raw13 = 500;
  d[5] = static_cast<uint8_t>((raw13 & 0x1F) << 3);
  d[6] = static_cast<uint8_t>((raw13 >> 5) & 0xFF);
  c.onCanFrame(LogicalBus::Ch, 0x257, 8, d, t);
}

void feedPartyObs(AlbertGearController& c, uint8_t s255, uint8_t dir12b, uint32_t t) {
  uint8_t d255[4]{0, 0, 0, s255};
  uint8_t d12b[4]{0, 0, static_cast<uint8_t>((dir12b & 7) << 4), 0};
  c.onCanFrame(LogicalBus::Party, 0x255, 4, d255, t);
  c.onCanFrame(LogicalBus::Party, 0x12B, 4, d12b, t);
}

}  // namespace

int main() {
  AlbertGearController ctrl;
  Config cfg{};
  cfg.enabled = true;
  cfg.obstacleEnabled = true;
  ctrl.setConfig(cfg);
  ctrl.setEnvironment(true, false);

  uint8_t tpl[7]{};
  for (uint8_t i = 0; i < 6; ++i) {
    make0x678(i, tpl);
    ctrl.onCanFrame(LogicalBus::Veh, 0x678, 7, tpl, 100 + i * 10);
  }
  feedGear(ctrl, 1, 160);  // P
  feedBrake(ctrl, true, 160);
  feedBrake(ctrl, true, 170);
  feedBelt(ctrl, 160);
  feedBelt(ctrl, 170);
  feedSpeedZero(ctrl, 160);
  feedSpeedZero(ctrl, 170);

  // Valid V13/V14 obstacle pair in P: 0x255=1 (D) + 0x12B=3 (D)
  feedPartyObs(ctrl, 1, 3, 180);
  TxFrameRequest tx{};
  assert(ctrl.tick(180, tx));
  assert(tx.id == 0x678 && ((tx.data[1] >> 4) & 0x0F) == 4);

  // Transition to D must clear obstacle state so stale frames cannot re-trigger
  feedGear(ctrl, 4, 200);
  assert(!ctrl.tick(200, tx));
  assert(!ctrl.snapshot(200).v13PairFresh);

  std::cout << "PASS: test_gear_hint_display (V13/V14 PARTY 0x255+0x12B)\n";
  return 0;
}
