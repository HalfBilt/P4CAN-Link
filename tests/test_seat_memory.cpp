#include <cassert>
#include <cstdint>
#include "seat_memory_pure.h"

int main() {
  // 1. 测试 0x4E3 解码与无效值拦截
  {
    uint8_t d[8] = {0};
    // d[0] & 7 = 5, track=1000 (0x3E8), backrest=2000 (0x7D0), lift=500 (0x1F4), tilt=100 (0x064)
    auto setBits = [&](uint8_t bitOff, uint16_t val) {
      for (uint8_t i = 0; i < 12; ++i) {
        if ((val >> i) & 1u) {
          const uint8_t b = bitOff + i;
          d[b >> 3] |= (uint8_t)(1u << (b & 7));
        }
      }
    };
    d[0] = 5;
    setBits(3, 1000);
    setBits(16, 2000);
    setBits(28, 500);
    setBits(40, 100);
    SeatAxesPure ax{};
    assert(seatDecode4E3Pure(d, 7, ax));
    assert(ax.valid && ax.track == 1000 && ax.backrest == 2000 && ax.lift == 500 && ax.tilt == 100);

    // 死区 ±5 测试：target > current 时前/上，target < current 时后/下
    SeatAxesPure tgt = ax;
    assert(seatClosedLoopMaskPure(ax, tgt) == 0u);
    tgt.track = 1005;
    assert(seatClosedLoopMaskPure(ax, tgt) == 0u);
    tgt.track = 1006;
    assert(seatClosedLoopMaskPure(ax, tgt) == SEAT_R_TRACK_FWD);
    tgt.track = 994;
    assert(seatClosedLoopMaskPure(ax, tgt) == SEAT_R_TRACK_BACK);
    tgt.backrest = 1990;
    assert(seatClosedLoopMaskPure(ax, tgt) == (SEAT_R_TRACK_BACK | SEAT_R_BACK_RECLINE));
  }

  // 2. 测试 0x4F3 组帧保留 d3
  {
    uint8_t tmpl[4] = {0x00, 0x00, 0x00, 0x5A};
    uint8_t out[8] = {};
    uint8_t dlc = 0;
    seatBuild4F3FramePure(tmpl, 4, SEAT_R_TRACK_BACK | SEAT_R_BACK_RECLINE, out, dlc);
    assert(dlc == 4 && out[0] == 0x12 && out[1] == 0x00 && out[2] == 0x00 && out[3] == 0x5A);
  }

  // 3. 测试占位与安全带（0x31A + 0x3C3 + 0x3A1）防抖识别
  {
    SeatRestraintPure r{};
    uint8_t f31a[8] = {0x09, 0, 0, 0, 0, 0, 0, 0}; // occ=1 (bit0..2), buckle=1 (bits3..4=8 -> 1|8=9)
    uint16_t sum = 0x1D + 0x09;
    f31a[7] = (uint8_t)(sum & 0xFF);
    seatRestraintObservePure(r, 0x31A, f31a, 8, 1000);
    seatRestraintObservePure(r, 0x31A, f31a, 8, 1200);
    bool fresh = false, occ = false, buc = false;
    seatRestraintSnapshotPure(r, 1300, fresh, occ, buc);
    assert(fresh && occ && buc);

    uint8_t f3c3[7] = {};
    f3c3[5] = 0x05; // buckle=1 (OFF), occ=1 (OFF)
    seatRestraintObservePure(r, 0x3C3, f3c3, 7, 1400);
    seatRestraintObservePure(r, 0x3C3, f3c3, 7, 1500);
    seatRestraintSnapshotPure(r, 1600, fresh, occ, buc);
    assert(fresh && !buc); // 0x3C3 直接开关应覆盖为未系

    f3c3[0] = 0x02; // TrackBack physical switch ON
    assert(seatPhysicalSwitch3C3ActivePure(f3c3, 7));
  }

  return 0;
}
