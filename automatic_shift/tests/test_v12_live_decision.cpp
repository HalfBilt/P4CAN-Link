#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>

#include "../gear_shift_pure.h"

namespace {

using namespace albert_gear;

void make0x229(uint8_t counter, uint8_t out[8]) {
  static constexpr uint8_t kCountTable[16] = {0x46, 0x44, 0x52, 0x6D, 0x43, 0x41, 0xDD, 0xF9,
                                              0x4C, 0xA5, 0xF6, 0x8C, 0x49, 0x2F, 0x31, 0x3B};
  std::memset(out, 0, 8);
  out[0] = kCountTable[counter & 0x0F];
  out[1] = counter & 0x0F;
}

void packUss(const uint16_t vals[6], uint8_t out[8]) {
  std::memset(out, 0, 8);
  for (int i = 0, bitBase = 0; i < 6; ++i, bitBase += 9) {
    for (int b = 0; b < 9; ++b) {
      if ((vals[i] >> b) & 1u) {
        const int bit = bitBase + b;
        out[bit >> 3] |= static_cast<uint8_t>(1u << (bit & 7));
      }
    }
  }
}

void setupReadyV12Car(AlbertGearController& ctrl, uint8_t gearCode, uint32_t t) {
  uint8_t tpl[8]{};
  make0x229(0, tpl);
  ctrl.onCanFrame(LogicalBus::Veh, 0x229, 8, tpl, t);
  make0x229(1, tpl);
  ctrl.onCanFrame(LogicalBus::Veh, 0x229, 8, tpl, t + 10);

  uint8_t d118[8]{};
  d118[2] = static_cast<uint8_t>((gearCode & 7) << 5);
  ctrl.onCanFrame(LogicalBus::Ch, 0x118, 8, d118, t + 10);

  uint8_t d145[8]{};
  d145[3] = 0x40;
  ctrl.onCanFrame(LogicalBus::Ch, 0x145, 8, d145, t);
  ctrl.onCanFrame(LogicalBus::Ch, 0x145, 8, d145, t + 10);

  uint8_t d30a[8]{};
  d30a[0] = (1 << 3) | 1;
  uint16_t sum = 0x0D;
  for (int i = 0; i < 7; ++i) sum += d30a[i];
  d30a[7] = static_cast<uint8_t>(sum & 0xFF);
  ctrl.onCanFrame(LogicalBus::Party, 0x30A, 8, d30a, t);
  ctrl.onCanFrame(LogicalBus::Party, 0x30A, 8, d30a, t + 10);

  uint8_t d257[8]{};
  const uint16_t raw13 = 500;
  d257[5] = static_cast<uint8_t>((raw13 & 0x1F) << 3);
  d257[6] = static_cast<uint8_t>((raw13 >> 5) & 0xFF);
  ctrl.onCanFrame(LogicalBus::Ch, 0x257, 8, d257, t);
  ctrl.onCanFrame(LogicalBus::Ch, 0x257, 8, d257, t + 10);
}

}  // namespace

int main() {
  AlbertGearController ctrl;
  Config cfg{};
  cfg.enabled = true;
  cfg.protocolMode = 2;
  cfg.obstacleEnabled = true;
  applyUssPreset(cfg.uss, static_cast<uint8_t>(UssPreset::Mid));  // block<=100, caution<=150, radar<=100
  ctrl.setConfig(cfg);
  ctrl.setEnvironment(true, false);

  setupReadyV12Car(ctrl, 1 /* Park */, 1000);

  // Rear USS blocked + front USS clear, wait radar clear -> P suggests D
  uint8_t ussF[8]{}, ussR[8]{};
  const uint16_t clearUss[6] = {500, 500, 500, 500, 500, 500};
  const uint16_t blkUss[6] = {80, 500, 500, 500, 500, 500};
  packUss(clearUss, ussF);
  packUss(blkUss, ussR);
  ctrl.onCanFrame(LogicalBus::Ch, 0x20E, 8, ussF, 1020);
  ctrl.onCanFrame(LogicalBus::Ch, 0x22E, 8, ussR, 1020);

  // Front radar blocked overrides front to blocked too -> both blocked -> NO shift!
  uint8_t radarBlk[8]{90, 0, 1, 0, 0, 0, 0, 0};
  ctrl.onCanFrame(LogicalBus::Veh, 0x2BA, 8, radarBlk, 1020);
  TxFrameRequest tx{};
  assert(!ctrl.tick(1020, tx));
  assert(ctrl.snapshot(1020).v12FrontState == 3);
  assert(ctrl.snapshot(1020).v12RearState == 3);

  // Clear radar -> front clear + rear blocked -> suggests D!
  uint8_t radarClr[8]{200, 0, 1, 0, 0, 0, 0, 0};
  ctrl.onCanFrame(LogicalBus::Veh, 0x2BA, 8, radarClr, 1030);
  assert(ctrl.tick(1030, tx));
  assert(tx.id == 0x229 && ((tx.data[1] >> 4) & 7) == 4);

  std::cout << "PASS: test_v12_live_decision (V12 USS + Radar fusion)\n";
  return 0;
}
