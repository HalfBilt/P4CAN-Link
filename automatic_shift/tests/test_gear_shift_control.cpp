#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <vector>

#include "../gear_shift_pure.h"

namespace {

using namespace albert_gear;

void make0x678(uint8_t counter, uint8_t nibble, uint8_t out[7]) {
  out[1] = static_cast<uint8_t>(((nibble & 0x0F) << 4) | (counter & 0x0F));
  out[2] = 0x11;
  out[3] = 0x22;
  out[4] = 0x33;
  out[5] = 0x44;
  out[6] = 0x55;
  uint16_t sum = 0x7E;
  for (int i = 1; i <= 6; ++i) sum += out[i];
  out[0] = static_cast<uint8_t>(sum & 0xFF);
}

void make0x229(uint8_t counter, uint8_t code, uint8_t out[8]) {
  static constexpr uint8_t kGearTable[8] = {0x00, 0xE0, 0xEF, 0x0F, 0xF1, 0xE9, 0x00, 0x00};
  static constexpr uint8_t kCountTable[16] = {0x46, 0x44, 0x52, 0x6D, 0x43, 0x41, 0xDD, 0xF9,
                                              0x4C, 0xA5, 0xF6, 0x8C, 0x49, 0x2F, 0x31, 0x3B};
  std::memset(out, 0, 8);
  out[0] = static_cast<uint8_t>(kGearTable[code & 7] ^ kCountTable[counter & 0x0F]);
  out[1] = static_cast<uint8_t>(((code & 7) << 4) | (counter & 0x0F));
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

void feedBelt30a(AlbertGearController& c, bool buckled, uint32_t t) {
  uint8_t d[8]{};
  d[0] = static_cast<uint8_t>((buckled ? (1 << 3) : 0) | 1);
  uint16_t sum = 0x0D;
  for (int i = 0; i < 7; ++i) sum += d[i];
  d[7] = static_cast<uint8_t>(sum & 0xFF);
  c.onCanFrame(LogicalBus::Party, 0x30A, 8, d, t);
}

void feedBelt3a1(AlbertGearController& c, bool buckled, uint32_t t) {
  uint8_t d[8]{};
  d[0] = 0x80;  // occupied
  d[3] = buckled ? 0x40 : 0x00;
  d[4] = 0x00;
  d[6] = 0x02;  // mux2
  uint16_t sum = 0xC0;
  for (int i = 0; i < 7; ++i) sum += d[i];
  d[7] = static_cast<uint8_t>(sum & 0xFF);
  c.onCanFrame(LogicalBus::Veh, 0x3A1, 8, d, t);
}

void feedSpeedCx100(AlbertGearController& c, int32_t targetCx100, uint32_t t) {
  const uint16_t raw13 = static_cast<uint16_t>(500 + targetCx100 / 8);
  uint8_t d[8]{};
  d[5] = static_cast<uint8_t>((raw13 & 0x1F) << 3);
  d[6] = static_cast<uint8_t>((raw13 >> 5) & 0xFF);
  c.onCanFrame(LogicalBus::Ch, 0x257, 8, d, t);
}

void feedSteer(AlbertGearController& c, LogicalBus bus, int32_t deciDeg, uint32_t t) {
  const int32_t raw = 8192 - deciDeg;
  uint8_t d[8]{};
  d[1] = 0x00;
  d[2] = static_cast<uint8_t>(raw & 0xFF);
  d[3] = static_cast<uint8_t>((raw >> 8) & 0x3F);
  c.onCanFrame(bus, 0x129, 8, d, t);
}

void feedScroll(AlbertGearController& c, int8_t left, int8_t right, uint32_t t) {
  uint8_t d[8]{};
  d[0] = 0x01;
  d[2] = static_cast<uint8_t>(left & 0x3F);
  d[3] = static_cast<uint8_t>(right & 0x3F);
  c.onCanFrame(LogicalBus::Veh, 0x3C2, 8, d, t);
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

void feedTemplates678(AlbertGearController& c, uint32_t t) {
  uint8_t d[7]{};
  for (uint8_t i = 0; i < 6; ++i) {
    make0x678(i, 0, d);
    c.onCanFrame(LogicalBus::Veh, 0x678, 7, d, t + i * 10);
  }
}

void testConfigSerialization() {
  Config cfg{};
  cfg.enabled = true;
  cfg.protocolMode = 2;
  cfg.seatbeltSafetyEnabled = false;
  cfg.brakeSafetyBypassEnabled = true;
  cfg.shiftLimitPerBrake = 3;
  cfg.maxSpeedKph = 5;
  applySmoothPreset(cfg);
  cfg.scrollEnabled = true;
  cfg.scrollLeftPositiveAction = static_cast<uint8_t>(ScrollAction::ToggleDR);
  cfg.uss.preset = static_cast<uint8_t>(UssPreset::Custom);
  cfg.uss.sdiBlockMax = 75;
  cfg.uss.sdiCautionMax = 135;
  cfg.uss.minValidSdi = 4;
  cfg.uss.radarBlockMaxRaw = 88;

  uint8_t buf[sizeof(ConfigBlobV3)]{};
  assert(encodeConfigBlob(cfg, buf, sizeof(buf)) == sizeof(ConfigBlobV3));

  Config restored{};
  assert(decodeConfigBlob(buf, sizeof(buf), restored));
  assert(restored.enabled == true);
  assert(restored.protocolMode == 2);
  assert(restored.cooldownMs == 1000);
  assert(restored.parkSteeringThresholdDeciDeg == 300);
  assert(restored.driveReverseSteeringThresholdDeciDeg == 600);
  assert(restored.obstacleSteeringThresholdDeciDeg == 300);
  assert(restored.scrollLeftPositiveAction == static_cast<uint8_t>(ScrollAction::ToggleDR));
  assert(restored.uss.sdiBlockMax == 75);
  assert(restored.uss.sdiCautionMax == 135);
  assert(restored.uss.minValidSdi == 4);
  assert(restored.uss.radarBlockMaxRaw == 88);

  buf[0] ^= 0xFF;
  assert(!decodeConfigBlob(buf, sizeof(buf), restored));
}

void testSteeringAndSafetyGates() {
  AlbertGearController ctrl;
  Config cfg{};
  cfg.enabled = true;
  applySmoothPreset(cfg);
  cfg.parkSteeringEnabled = true;
  ctrl.setConfig(cfg);
  ctrl.setEnvironment(true, false);

  feedTemplates678(ctrl, 1000);
  feedGear(ctrl, 1, 1060);  // P
  feedSpeedCx100(ctrl, 50, 1060);
  feedSpeedCx100(ctrl, 50, 1070);
  feedBrake(ctrl, true, 1060);
  feedBrake(ctrl, true, 1070);
  feedBelt30a(ctrl, true, 1060);
  feedBelt30a(ctrl, true, 1070);
  feedSteer(ctrl, LogicalBus::Ch, 0, 1070);

  TxFrameRequest tx{};
  assert(!ctrl.tick(1070, tx));  // baseline captured at 0
  feedSteer(ctrl, LogicalBus::Ch, 350, 1080);  // +35 deg left -> Drive
  assert(ctrl.tick(1080, tx));
  assert(tx.id == 0x678 && ((tx.data[1] >> 4) & 0x0F) == 4);

  // Confirm via 0x118 D
  feedGear(ctrl, 4, 1100);
  assert(!ctrl.tick(1100, tx));
  assert(ctrl.snapshot(1100).successCount == 1);
}

void testScrollCreditAndV12Uss() {
  AlbertGearController ctrl;
  Config cfg{};
  cfg.enabled = true;
  cfg.protocolMode = 2;
  cfg.scrollEnabled = true;
  cfg.scrollLeftPositiveAction = static_cast<uint8_t>(ScrollAction::ToggleDR);
  cfg.scrollRightNegativeAction = static_cast<uint8_t>(ScrollAction::Park);
  cfg.obstacleEnabled = true;
  applyUssPreset(cfg.uss, static_cast<uint8_t>(UssPreset::Near));
  ctrl.setConfig(cfg);
  ctrl.setEnvironment(true, false);

  uint8_t tpl[8]{};
  make0x229(0, 0, tpl);
  ctrl.onCanFrame(LogicalBus::Veh, 0x229, 8, tpl, 2000);
  make0x229(1, 0, tpl);
  ctrl.onCanFrame(LogicalBus::Veh, 0x229, 8, tpl, 2020);
  feedBelt3a1(ctrl, true, 2000);
  feedBelt3a1(ctrl, true, 2020);
  feedSpeedCx100(ctrl, 0, 2000);
  feedSpeedCx100(ctrl, 0, 2020);
  feedBrake(ctrl, true, 2000);
  feedBrake(ctrl, true, 2020);
  feedGear(ctrl, 4, 2020);  // D
  feedBrake(ctrl, false, 2040);  // Release brake, credit remains!

  TxFrameRequest tx{};
  assert(!ctrl.tick(2040, tx));
  assert(ctrl.snapshot(2040).scrollBrakeAuthorized);

  feedScroll(ctrl, 1, 0, 2050);  // Left Up -> Toggle D->R without holding brake
  assert(ctrl.tick(2050, tx));
  assert(tx.id == 0x229 && ((tx.data[1] >> 4) & 7) == 2);  // Reverse
  assert(ctrl.snapshot(2050).scrollBrakeUsedCount == 1);
  assert(!ctrl.snapshot(2050).scrollBrakeAuthorized);

  feedGear(ctrl, 2, 2080);  // Confirm R
  assert(!ctrl.tick(2080, tx));

  // Unbuckled still allows Park via scroll!
  feedBelt3a1(ctrl, false, 3100);
  feedBrake(ctrl, true, 3100);
  feedBrake(ctrl, true, 3110);
  feedScroll(ctrl, 0, -1, 3120);  // Right Down -> Park
  assert(ctrl.tick(3120, tx));
  assert(tx.id == 0x229 && (tx.data[2] & 3) == 1);

  // V12 USS front blocked + rear clear in D -> suggests R
  feedBelt3a1(ctrl, true, 4500);
  feedBelt3a1(ctrl, true, 4520);
  feedGear(ctrl, 4, 4520);
  feedBrake(ctrl, true, 4500);
  feedBrake(ctrl, true, 4520);
  uint8_t ussF[8]{}, ussR[8]{};
  const uint16_t frontBlocked[6] = {40, 500, 500, 500, 500, 500};
  const uint16_t rearClear[6] = {500, 500, 500, 500, 500, 500};
  packUss(frontBlocked, ussF);
  packUss(rearClear, ussR);
  ctrl.onCanFrame(LogicalBus::Ch, 0x20E, 8, ussF, 4520);
  ctrl.onCanFrame(LogicalBus::Ch, 0x22E, 8, ussR, 4520);
  assert(ctrl.tick(4530, tx));
  assert(tx.id == 0x229 && ((tx.data[1] >> 4) & 7) == 2);
}

}  // namespace

int main() {
  testConfigSerialization();
  testSteeringAndSafetyGates();
  testScrollCreditAndV12Uss();
  std::cout << "PASS: Albert gear_shift_pure tests\n";
  return 0;
}
