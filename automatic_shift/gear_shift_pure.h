#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdlib>
#include <cstring>

namespace albert_gear {

enum class Target : uint8_t {
  Unknown = 0,
  Park = 1,
  Reverse = 2,
  Drive = 4,
};

enum class GearCode : uint8_t {
  Unknown = 0,
  Park = 1,
  Reverse = 2,
  Neutral = 3,
  Drive = 4,
};

enum class LogicalBus : uint8_t {
  Veh = 0,
  Ch = 1,
  Party = 2,
};

enum class ProtocolMode : uint8_t {
  Auto = 0,
  V13_0x678 = 1,
  V12_0x229 = 2,
};

enum class ScrollAction : uint8_t {
  None = 0,
  Drive = 1,
  Reverse = 2,
  Park = 3,
  ToggleDR = 4,
};

enum class UssPreset : uint8_t {
  Near = 0,
  Mid = 1,
  Far = 2,
  Custom = 3,
};

enum class TriggerSource : uint8_t {
  None = 0,
  Steering = 1,
  Scroll = 2,
  ObstacleV13 = 3,
  ObstacleV12 = 4,
};

enum class BlockReason : uint8_t {
  None = 0,
  Disabled = 1,
  Suspended = 2,
  TopologyUnsupported = 3,
  NoTemplate = 4,
  GearMissingOrStale = 5,
  GearInvalid = 6,
  ApActive = 7,
  SpeedGateClosed = 8,
  BrakeNotPressed = 9,
  SeatbeltNotFastened = 10,
  SteeringConflict = 11,
  ShiftLimitInBrake = 12,
  CooldownActive = 13,
  AlreadyInTargetGear = 14,
  TxPending = 15,
  ConfirmTimeout = 16,
  TxSendFailed = 17,
  BrakeReleasedCancel = 18,
  SteeringDirectionMismatch = 19,
  ObstaclePaused = 20,
};

enum class ObstacleState : uint8_t {
  Idle = 0,
  Waiting = 1,
  Ready = 2,
  Triggered = 3,
  Paused = 4,
  SteeringWait = 5,
  Blocked = 6,
};

struct UssRadarConfig {
  uint8_t preset = static_cast<uint8_t>(UssPreset::Mid);
  uint16_t sdiBlockMax = 100;
  uint16_t sdiCautionMax = 150;
  uint8_t minValidSdi = 5;
  uint16_t radarBlockMaxRaw = 100;
};

struct Config {
  bool enabled = false;
  uint8_t protocolMode = static_cast<uint8_t>(ProtocolMode::Auto);
  bool seatbeltSafetyEnabled = true;
  bool brakeSafetyBypassEnabled = false;

  // Basic safety thresholds
  uint8_t shiftLimitPerBrake = 0;  // 0 = unlimited, 1..255 = max steering/obstacle shifts per brake press
  uint8_t maxSpeedKph = 3;         // 0..8 -> integer(realSpeedKph) <= maxSpeedKph
  uint16_t cooldownMs = 1000;      // 100..5000

  // Brake + Steering shifting
  bool steeringEnabled = true;     // D<->R and optional P->D/R via steering wheel
  bool parkSteeringEnabled = false;
  uint16_t parkSteeringThresholdDeciDeg = 1200;         // 10..3600 (0.1 deg)
  uint16_t driveReverseSteeringThresholdDeciDeg = 1200; // 10..3600 (0.1 deg)

  // Scroll wheel shifting
  bool scrollEnabled = false;
  bool scrollBrakeAuthorizationEnabled = true;
  uint8_t scrollLeftPositiveAction = static_cast<uint8_t>(ScrollAction::None);
  uint8_t scrollLeftNegativeAction = static_cast<uint8_t>(ScrollAction::None);
  uint8_t scrollRightPositiveAction = static_cast<uint8_t>(ScrollAction::None);
  uint8_t scrollRightNegativeAction = static_cast<uint8_t>(ScrollAction::None);

  // Obstacle shifting (V13/V14 0x255+0x12B & V12 USS+Radar)
  bool obstacleEnabled = true;
  bool obstacleSteeringConfirmEnabled = false;
  uint16_t obstacleSteeringThresholdDeciDeg = 300; // 10..3600 (0.1 deg)
  UssRadarConfig uss;
};

inline void applyUssPreset(UssRadarConfig& u, uint8_t preset) {
  static constexpr std::array<std::array<uint16_t, 4>, 3> kPresets = {{
      {50, 90, 5, 60},     // Near
      {100, 150, 5, 100},  // Mid (Default)
      {170, 240, 5, 150},  // Far
  }};
  if (preset < 3) {
    u.preset = preset;
    u.sdiBlockMax = kPresets[preset][0];
    u.sdiCautionMax = kPresets[preset][1];
    u.minValidSdi = static_cast<uint8_t>(kPresets[preset][2]);
    u.radarBlockMaxRaw = kPresets[preset][3];
  } else {
    u.preset = static_cast<uint8_t>(UssPreset::Custom);
  }
}

inline void sanitizeConfig(Config& c) {
  if (c.protocolMode > static_cast<uint8_t>(ProtocolMode::V12_0x229)) {
    c.protocolMode = static_cast<uint8_t>(ProtocolMode::Auto);
  }
  if (c.maxSpeedKph > 8) c.maxSpeedKph = 8;
  c.cooldownMs = static_cast<uint16_t>(std::clamp<uint16_t>(c.cooldownMs, 100, 5000));
  c.parkSteeringThresholdDeciDeg =
      static_cast<uint16_t>(std::clamp<uint16_t>(c.parkSteeringThresholdDeciDeg, 10, 3600));
  c.driveReverseSteeringThresholdDeciDeg =
      static_cast<uint16_t>(std::clamp<uint16_t>(c.driveReverseSteeringThresholdDeciDeg, 10, 3600));
  c.obstacleSteeringThresholdDeciDeg =
      static_cast<uint16_t>(std::clamp<uint16_t>(c.obstacleSteeringThresholdDeciDeg, 10, 3600));

  auto clampAction = [](uint8_t a) -> uint8_t {
    return a <= static_cast<uint8_t>(ScrollAction::ToggleDR) ? a : 0;
  };
  c.scrollLeftPositiveAction = clampAction(c.scrollLeftPositiveAction);
  c.scrollLeftNegativeAction = clampAction(c.scrollLeftNegativeAction);
  c.scrollRightPositiveAction = clampAction(c.scrollRightPositiveAction);
  c.scrollRightNegativeAction = clampAction(c.scrollRightNegativeAction);

  if (c.uss.preset > static_cast<uint8_t>(UssPreset::Custom)) {
    c.uss.preset = static_cast<uint8_t>(UssPreset::Mid);
  }
  if (c.uss.preset < static_cast<uint8_t>(UssPreset::Custom)) {
    applyUssPreset(c.uss, c.uss.preset);
  } else {
    c.uss.sdiBlockMax = static_cast<uint16_t>(std::min<uint16_t>(c.uss.sdiBlockMax, 511));
    c.uss.sdiCautionMax =
        static_cast<uint16_t>(std::clamp<uint16_t>(c.uss.sdiCautionMax, c.uss.sdiBlockMax, 511));
    c.uss.minValidSdi = static_cast<uint8_t>(std::min<uint8_t>(c.uss.minValidSdi, 6));
    c.uss.radarBlockMaxRaw = static_cast<uint16_t>(std::min<uint16_t>(c.uss.radarBlockMaxRaw, 255));
  }
}

inline void applySmoothPreset(Config& c) {
  c.cooldownMs = 1000;
  c.parkSteeringThresholdDeciDeg = 300;
  c.driveReverseSteeringThresholdDeciDeg = 600;
  c.obstacleSteeringThresholdDeciDeg = 300;
  sanitizeConfig(c);
}

// Binary config serialization for NVS ("features"/"autoShiftCfg")
// Format v3: 32 bytes fixed header+payload+checksum
struct ConfigBlobV3 {
  uint8_t magic[4];  // 'A','G','V','3'
  uint8_t flags0;    // bit0:enabled, bit1:seatbeltSafety, bit2:brakeBypass, bit3:steeringEnabled,
                     // bit4:parkSteering, bit5:scrollEnabled, bit6:scrollBrakeAuth, bit7:obstacleEnabled
  uint8_t flags1;    // bit0:obstacleSteeringConfirm
  uint8_t protocolMode;
  uint8_t shiftLimitPerBrake;
  uint8_t maxSpeedKph;
  uint16_t cooldownMs;
  uint16_t parkSteeringThresholdDeciDeg;
  uint16_t driveReverseSteeringThresholdDeciDeg;
  uint16_t obstacleSteeringThresholdDeciDeg;
  uint8_t scrollLeftPos;
  uint8_t scrollLeftNeg;
  uint8_t scrollRightPos;
  uint8_t scrollRightNeg;
  uint8_t ussPreset;
  uint8_t ussMinValidSdi;
  uint16_t ussSdiBlockMax;
  uint16_t ussSdiCautionMax;
  uint16_t ussRadarBlockMaxRaw;
  uint8_t reserved;
  uint8_t checksum;
};

inline uint8_t computeBlobChecksum(const uint8_t* data, size_t lenWithoutChecksum) {
  uint8_t acc = 0x5A;
  for (size_t i = 0; i < lenWithoutChecksum; ++i) {
    acc = static_cast<uint8_t>(acc ^ data[i]);
    acc = static_cast<uint8_t>((acc << 1) | (acc >> 7));
  }
  return acc;
}

inline size_t encodeConfigBlob(const Config& in, uint8_t* outBuf, size_t outCap) {
  static_assert(sizeof(ConfigBlobV3) <= 40, "ConfigBlobV3 too large");
  if (!outBuf || outCap < sizeof(ConfigBlobV3)) return 0;
  Config c = in;
  sanitizeConfig(c);
  ConfigBlobV3 b{};
  b.magic[0] = 'A';
  b.magic[1] = 'G';
  b.magic[2] = 'V';
  b.magic[3] = '3';
  b.flags0 = (c.enabled ? 0x01 : 0) |
             (c.seatbeltSafetyEnabled ? 0x02 : 0) |
             (c.brakeSafetyBypassEnabled ? 0x04 : 0) |
             (c.steeringEnabled ? 0x08 : 0) |
             (c.parkSteeringEnabled ? 0x10 : 0) |
             (c.scrollEnabled ? 0x20 : 0) |
             (c.scrollBrakeAuthorizationEnabled ? 0x40 : 0) |
             (c.obstacleEnabled ? 0x80 : 0);
  b.flags1 = (c.obstacleSteeringConfirmEnabled ? 0x01 : 0);
  b.protocolMode = c.protocolMode;
  b.shiftLimitPerBrake = c.shiftLimitPerBrake;
  b.maxSpeedKph = c.maxSpeedKph;
  b.cooldownMs = c.cooldownMs;
  b.parkSteeringThresholdDeciDeg = c.parkSteeringThresholdDeciDeg;
  b.driveReverseSteeringThresholdDeciDeg = c.driveReverseSteeringThresholdDeciDeg;
  b.obstacleSteeringThresholdDeciDeg = c.obstacleSteeringThresholdDeciDeg;
  b.scrollLeftPos = c.scrollLeftPositiveAction;
  b.scrollLeftNeg = c.scrollLeftNegativeAction;
  b.scrollRightPos = c.scrollRightPositiveAction;
  b.scrollRightNeg = c.scrollRightNegativeAction;
  b.ussPreset = c.uss.preset;
  b.ussMinValidSdi = c.uss.minValidSdi;
  b.ussSdiBlockMax = c.uss.sdiBlockMax;
  b.ussSdiCautionMax = c.uss.sdiCautionMax;
  b.ussRadarBlockMaxRaw = c.uss.radarBlockMaxRaw;
  b.reserved = 0;
  const auto* raw = reinterpret_cast<const uint8_t*>(&b);
  b.checksum = computeBlobChecksum(raw, offsetof(ConfigBlobV3, checksum));
  std::memcpy(outBuf, &b, sizeof(b));
  return sizeof(b);
}

inline bool decodeConfigBlob(const uint8_t* buf, size_t len, Config& out) {
  if (!buf || len != sizeof(ConfigBlobV3)) return false;
  ConfigBlobV3 b{};
  std::memcpy(&b, buf, sizeof(b));
  if (b.magic[0] != 'A' || b.magic[1] != 'G' || b.magic[2] != 'V' || b.magic[3] != '3') {
    return false;
  }
  const uint8_t expected =
      computeBlobChecksum(reinterpret_cast<const uint8_t*>(&b), offsetof(ConfigBlobV3, checksum));
  if (b.checksum != expected) return false;

  Config c{};
  c.enabled = (b.flags0 & 0x01) != 0;
  c.seatbeltSafetyEnabled = (b.flags0 & 0x02) != 0;
  c.brakeSafetyBypassEnabled = (b.flags0 & 0x04) != 0;
  c.steeringEnabled = (b.flags0 & 0x08) != 0;
  c.parkSteeringEnabled = (b.flags0 & 0x10) != 0;
  c.scrollEnabled = (b.flags0 & 0x20) != 0;
  c.scrollBrakeAuthorizationEnabled = (b.flags0 & 0x40) != 0;
  c.obstacleEnabled = (b.flags0 & 0x80) != 0;
  c.obstacleSteeringConfirmEnabled = (b.flags1 & 0x01) != 0;
  c.protocolMode = b.protocolMode;
  c.shiftLimitPerBrake = b.shiftLimitPerBrake;
  c.maxSpeedKph = b.maxSpeedKph;
  c.cooldownMs = b.cooldownMs;
  c.parkSteeringThresholdDeciDeg = b.parkSteeringThresholdDeciDeg;
  c.driveReverseSteeringThresholdDeciDeg = b.driveReverseSteeringThresholdDeciDeg;
  c.obstacleSteeringThresholdDeciDeg = b.obstacleSteeringThresholdDeciDeg;
  c.scrollLeftPositiveAction = b.scrollLeftPos;
  c.scrollLeftNegativeAction = b.scrollLeftNeg;
  c.scrollRightPositiveAction = b.scrollRightPos;
  c.scrollRightNegativeAction = b.scrollRightNeg;
  c.uss.preset = b.ussPreset;
  c.uss.minValidSdi = b.ussMinValidSdi;
  c.uss.sdiBlockMax = b.ussSdiBlockMax;
  c.uss.sdiCautionMax = b.ussSdiCautionMax;
  c.uss.radarBlockMaxRaw = b.ussRadarBlockMaxRaw;
  sanitizeConfig(c);
  out = c;
  return true;
}

// ---------- Low-level CAN protocol helpers (Albert P1.6.4 + P2.3.0 exact) ----------

inline bool isValid0x678Template(uint8_t dlc, const uint8_t* d) {
  if (!d || dlc != 7) return false;
  if (d[1] >= 0x10) return false;  // high nibble must be 0 in idle template
  uint16_t sum = 0x7E;
  for (int i = 1; i <= 6; ++i) sum += d[i];
  return d[0] == static_cast<uint8_t>(sum & 0xFF);
}

inline bool encode0x678Command(const uint8_t* tpl, uint8_t nextCounter, Target target,
                               uint8_t out[7]) {
  if (!tpl || !out) return false;
  uint8_t nibble = static_cast<uint8_t>(target);
  if (nibble != 1 && nibble != 2 && nibble != 4) return false;
  std::memcpy(out, tpl, 7);
  out[1] = static_cast<uint8_t>((nibble << 4) | (nextCounter & 0x0F));
  uint16_t sum = 0x7E;
  for (int i = 1; i <= 6; ++i) sum += out[i];
  out[0] = static_cast<uint8_t>(sum & 0xFF);
  return true;
}

inline bool isValid0x229Template(uint8_t dlc, const uint8_t* d) {
  static constexpr uint8_t kGearTable[8] = {0x00, 0xE0, 0xEF, 0x0F, 0xF1, 0xE9, 0x00, 0x00};
  static constexpr uint8_t kCountTable[16] = {0x46, 0x44, 0x52, 0x6D, 0x43, 0x41, 0xDD, 0xF9,
                                              0x4C, 0xA5, 0xF6, 0x8C, 0x49, 0x2F, 0x31, 0x3B};
  if (!d || (dlc != 3 && dlc != 8)) return false;
  const uint8_t code = (d[1] >> 4) & 0x07;
  if (code != 0) return false;  // only neutral idle stalk frames
  const uint8_t cnt = d[1] & 0x0F;
  return d[0] == static_cast<uint8_t>(kGearTable[code] ^ kCountTable[cnt]);
}

inline bool encode0x229Command(const uint8_t* tpl, uint8_t tplDlc, uint8_t nextCounter,
                               Target target, uint8_t out[8], uint8_t& outDlc) {
  static constexpr uint8_t kGearTable[8] = {0x00, 0xE0, 0xEF, 0x0F, 0xF1, 0xE9, 0x00, 0x00};
  static constexpr uint8_t kCountTable[16] = {0x46, 0x44, 0x52, 0x6D, 0x43, 0x41, 0xDD, 0xF9,
                                              0x4C, 0xA5, 0xF6, 0x8C, 0x49, 0x2F, 0x31, 0x3B};
  if (!tpl || !out || (tplDlc != 3 && tplDlc != 8)) return false;
  uint8_t code = 0;
  uint8_t park = 0;
  if (target == Target::Park) {
    code = 0;
    park = 1;
  } else if (target == Target::Reverse) {
    code = 2;
    park = 0;
  } else if (target == Target::Drive) {
    code = 4;
    park = 0;
  } else {
    return false;
  }
  outDlc = tplDlc;
  std::memcpy(out, tpl, tplDlc);
  const uint8_t cnt = nextCounter & 0x0F;
  out[0] = static_cast<uint8_t>(kGearTable[code] ^ kCountTable[cnt]);
  out[1] = static_cast<uint8_t>((tpl[1] & 0x80) | (code << 4) | cnt);
  out[2] = static_cast<uint8_t>((tpl[2] & 0xFC) | park);
  return true;
}

inline int8_t signExtend6(uint8_t raw6) {
  raw6 &= 0x3F;
  return (raw6 & 0x20) ? static_cast<int8_t>(raw6 | 0xC0) : static_cast<int8_t>(raw6);
}

inline void decode0x20eOr0x22e(const uint8_t d[8], uint16_t out[6]) {
  for (int i = 0, bitBase = 0; i < 6; ++i, bitBase += 9) {
    uint16_t val = 0;
    for (int b = 0; b < 9; ++b) {
      const int bit = bitBase + b;
      const uint8_t bitVal = (d[bit >> 3] >> (bit & 7)) & 0x01;
      val |= static_cast<uint16_t>(bitVal) << b;
    }
    out[i] = val;
  }
}

struct TxFrameRequest {
  uint32_t id = 0;
  uint8_t dlc = 0;
  uint8_t data[8]{};
  LogicalBus bus = LogicalBus::Veh;
};

struct StatusSnapshot {
  bool enabled = false;
  bool suspended = false;
  bool topologySupported = false;
  uint8_t activeProtocol = 0;      // 0=None, 1=V13(0x678), 2=V12(0x229)
  uint8_t detectedHardwareGen = 0; // 0=Unknown, 13=V13/V14, 12=V12

  // Gear 0x118
  GearCode currentGear = GearCode::Unknown;
  bool gearValid = false;
  bool gearFresh = false;
  int32_t gearAgeMs = -1;

  // TX templates
  uint32_t valid678Count = 0;
  int32_t template678AgeMs = -1;
  bool template678Ready = false;
  uint32_t tx678Count = 0;
  uint32_t echo678SuppressedCount = 0;

  uint32_t valid229Count = 0;
  int32_t template229AgeMs = -1;
  bool template229Ready = false;
  uint32_t tx229Count = 0;
  uint32_t echo229SuppressedCount = 0;

  // Brake 0x145
  bool brakePhysical = false;
  bool brakeConfirmed = false;
  uint8_t brakeConfirmFrames = 0;
  int32_t brakeAgeMs = -1;
  uint32_t brakeEpoch = 0;
  uint8_t shiftCountInBrake = 0;

  // Seatbelt 0x30A (+ 0x3A1 fallback)
  uint8_t driverOccupancyRaw = 0;
  uint8_t driverBuckleRaw = 0;
  bool seatbeltFrameValid = false;
  int32_t seatbeltAgeMs = -1;
  uint8_t seatbeltConfirmFrames = 0;
  bool seatbeltConfirmed = false;
  bool seatbeltUsingFallback3A1 = false;

  // Speed 0x257
  int32_t actualSpeedCx100 = 0;
  uint16_t uiSpeedRaw = 0;
  uint16_t speedGateIntegerKph = 0;
  uint8_t speedGateConfirmFrames = 0;
  bool speedGateOpen = false;
  int32_t speedAgeMs = -1;

  // AP 0x399
  uint8_t apStateRaw = 0;
  bool apActive = false;
  int32_t apAgeMs = -1;

  // Steering 0x129
  int32_t steeringAngleDeciDeg = 0;
  int32_t steeringAgeMs = -1;
  bool steeringValid = false;
  bool steeringConflict = false;
  int32_t steeringBaselineDeciDeg = 0;
  bool steeringBaselineValid = false;
  int32_t steeringDeltaDeciDeg = 0;
  int8_t steeringDirection = 0;  // -1 right, 0 none, +1 left
  uint8_t steeringMode = 0;      // 0 idle, 1 P, 2 D/R
  bool steeringArmed = false;

  // Scroll 0x3C2
  int8_t scrollLeftVal = 0;
  int8_t scrollRightVal = 0;
  bool scrollBrakeAuthorized = false;
  uint32_t scrollBrakeUsedCount = 0;

  // Obstacle V13/V14 (0x255 + 0x12B)
  bool v13SourceReady = false;
  bool v13PairFresh = false;
  Target v13SuggestedGear = Target::Unknown;
  uint8_t v13TorqueDirection = 0;
  int32_t v13Msg255AgeMs = -1;
  int32_t v13Msg12bAgeMs = -1;
  bool v13Msg255DlcValid = false;
  bool v13Msg12bDlcValid = false;
  bool v13Paused = false;
  uint32_t v13ArrivalGen = 0;
  uint32_t v13BaselineGen = 0;

  // Obstacle V12 (USS + Radar)
  uint8_t v12FrontState = 0;      // 0 invalid, 1 clear, 2 caution, 3 blocked
  uint8_t v12RearState = 0;
  uint8_t v12FrontValidCount = 0;
  uint8_t v12RearValidCount = 0;
  uint16_t v12FrontMinRaw = 0x1FF;
  uint16_t v12RearMinRaw = 0x1FF;
  bool v12RadarValid = false;
  bool v12RadarBlocked = false;
  uint8_t v12RadarRaw = 0xFF;
  Target v12SuggestedGear = Target::Unknown;
  bool v12FaultActive = false;

  // Unified obstacle status
  Target obstacleTarget = Target::Unknown;
  ObstacleState obstacleTriggerState = ObstacleState::Idle;
  BlockReason obstacleTriggerReject = BlockReason::None;

  // Pending / Last outcomes
  Target pendingTarget = Target::Unknown;
  TriggerSource pendingSource = TriggerSource::None;
  bool ackPending = false;
  int32_t ackRemainingMs = 0;
  TriggerSource lastEvent = TriggerSource::None;
  Target lastAction = Target::Unknown;
  BlockReason lastBlockReason = BlockReason::None;
  bool cooldownActive = false;
  int32_t cooldownRemainingMs = 0;
  uint32_t eventCount = 0;
  uint32_t blockedCount = 0;
  uint32_t requestCount = 0;
  uint32_t successCount = 0;
  uint32_t failureCount = 0;
  uint32_t timeoutCount = 0;
};

class AlbertGearController {
 public:
  static constexpr uint32_t kInputFreshMs = 300;
  static constexpr uint32_t kApFreshMs = 500;
  static constexpr uint32_t kTemplateFreshMs = 300;
  static constexpr uint32_t kTemplate229FreshMs = 500;
  static constexpr uint32_t kUssFreshMs = 250;
  static constexpr uint32_t kUssFaultFreshMs = 500;
  static constexpr uint32_t kRadarFreshMs = 500;
  static constexpr uint32_t kSelfTxEchoWindowMs = 120;
  static constexpr uint32_t kAckWindowMs = 500;
  static constexpr uint32_t kTxRetryIntervalMs = 40;
  static constexpr uint8_t kTxMaxAttempts = 6;
  static constexpr uint8_t kMin678Templates = 5;
  static constexpr uint8_t kMin229Templates = 2;
  static constexpr int32_t kSteeringConflictDeciDeg = 101;

  AlbertGearController() { resetRuntimeState(false); }

  void setConfig(const Config& cfg) {
    Config prev = cfg_;
    cfg_ = cfg;
    sanitizeConfig(cfg_);
    if (!cfg_.enabled && prev.enabled) {
      cancelPending(BlockReason::Disabled);
      steeringBaselineValid_ = false;
      steeringArmed_ = false;
    }
    if (!cfg_.scrollBrakeAuthorizationEnabled || cfg_.brakeSafetyBypassEnabled) {
      scrollBrakeAuthorized_ = false;
    }
  }

  const Config& config() const { return cfg_; }

  void resetRuntimeState(bool keepConfig = true) {
    Config saved = cfg_;
    *this = AlbertGearController(PrivateTag{});
    if (keepConfig) cfg_ = saved;
  }

  void invalidateInputs(uint32_t nowMs, bool suspended = true) {
    (void)nowMs;
    suspended_ = suspended;
    cancelPending(BlockReason::Suspended);

    tpl678Valid_ = false;
    tpl678Count_ = 0;
    tpl229Valid_ = false;
    tpl229Count_ = 0;

    gearValid_ = false;
    gear_ = GearCode::Unknown;

    brakeSeen_ = false;
    brakePhysical_ = false;
    brakeConfirmed_ = false;
    brakeConsec_ = 0;

    belt30aSeen_ = false;
    belt30aConfirmed_ = false;
    belt30aConsec_ = 0;
    belt3a1Seen_ = false;
    belt3a1Confirmed_ = false;
    belt3a1Consec_ = 0;

    speedSeen_ = false;
    speedGateOpen_ = false;
    speedConsec_ = 0;
    scrollBrakeAuthorized_ = false;

    apSeen_ = false;
    apActive_ = false;

    steerChValid_ = false;
    steerVehValid_ = false;
    steerConflict_ = false;
    steeringBaselineValid_ = false;
    steeringArmed_ = false;

    obs255Seen_ = false;
    obs12bSeen_ = false;
    ++obsBaselineGen_;

    v12FrontSeen_ = false;
    v12RearSeen_ = false;
    v12FaultFrontSeen_ = false;
    v12FaultRearSeen_ = false;
    v12RadarSeen_ = false;
    v12LastFiredGear_ = GearCode::Unknown;
    v12LastFiredTarget_ = Target::Unknown;
  }

  void setEnvironment(bool topologySupported, bool suspended) {
    topologySupported_ = topologySupported;
    if (suspended && !suspended_) {
      cancelPending(BlockReason::Suspended);
    }
    suspended_ = suspended;
  }

  // Feed CAN frame already mapped to Albert LogicalBus (Veh / Ch / Party)
  void onCanFrame(LogicalBus bus, uint32_t canId, uint8_t dlc, const uint8_t* data,
                  uint32_t nowMs) {
    if (!data) return;

    // 1. TX Templates on Veh
    if (bus == LogicalBus::Veh && canId == 0x678) {
      if (lastSelfTx678Valid_ && elapsed(nowMs, lastSelfTx678Ms_) <= kSelfTxEchoWindowMs) {
        if (dlc == 7 && std::memcmp(data, lastSelfTx678Data_, 7) == 0) {
          ++echo678SuppressedCount_;
          return;
        }
      }
      if (isValid0x678Template(dlc, data)) {
        std::memcpy(tpl678Data_, data, 7);
        tpl678Ms_ = nowMs;
        tpl678Valid_ = true;
        if (tpl678Count_ < 0xFFFFFFFFu) ++tpl678Count_;
        detectedHwGen_ = 13;
      }
      return;
    }

    if (bus == LogicalBus::Veh && canId == 0x229) {
      if (lastSelfTx229Valid_ && elapsed(nowMs, lastSelfTx229Ms_) <= kSelfTxEchoWindowMs) {
        if (dlc == lastSelfTx229Dlc_ && std::memcmp(data, lastSelfTx229Data_, dlc) == 0) {
          ++echo229SuppressedCount_;
          return;
        }
      }
      if (isValid0x229Template(dlc, data)) {
        std::memcpy(tpl229Data_, data, dlc);
        tpl229Dlc_ = dlc;
        tpl229Ms_ = nowMs;
        tpl229Valid_ = true;
        if (tpl229Count_ < 0xFFFFFFFFu) ++tpl229Count_;
        if (detectedHwGen_ == 0) detectedHwGen_ = 12;
      }
      return;
    }

    // 2. Chassis signals
    if (bus == LogicalBus::Ch) {
      switch (canId) {
        case 0x118: {
          if (dlc < 3) return;
          const uint8_t g = (data[2] >> 5) & 0x07;
          if (g >= 1 && g <= 4) {
            const auto newGear = static_cast<GearCode>(g);
            const GearCode prevGear = gear_;
            gear_ = newGear;
            gearValid_ = true;
            gearMs_ = nowMs;

            if (newGear != prevGear) {
              // Leaving old gear resets steering baseline to avoid ping-pong on steady hold
              steeringBaselineValid_ = false;
              steeringArmed_ = false;
              v12LastFiredGear_ = GearCode::Unknown;
              v12LastFiredTarget_ = Target::Unknown;

              if (newGear != GearCode::Park) {
                obs255Seen_ = false;
                obs12bSeen_ = false;
                ++obsBaselineGen_;
              }

              if (pendingTarget_ != Target::Unknown &&
                  static_cast<uint8_t>(newGear) == static_cast<uint8_t>(pendingTarget_)) {
                ++successCount_;
                pendingTarget_ = Target::Unknown;
                lastShiftCompletedMs_ = nowMs;
              }
            }
          } else {
            gearValid_ = false;
            gear_ = GearCode::Unknown;
          }
          return;
        }

        case 0x145: {
          if (dlc < 4) return;
          brakeUsingFallback_ = false;
          const bool pressed = ((data[3] & 0x60) == 0x40) || (static_cast<int8_t>(data[3]) < 0);
          handleBrakeFrame(pressed, nowMs);
          return;
        }

        case 0x257: {
          if (dlc < 5) return;
          uiSpeedRaw_ = static_cast<uint16_t>(((data[4] & 0x01) << 8) | data[3]);
          if (dlc < 7) {
            closeSpeedGate();
            return;
          }
          const uint16_t raw13 = static_cast<uint16_t>((data[6] << 5) | (data[5] >> 3));
          if (raw13 == 0x1FFFu) {
            closeSpeedGate();
            return;
          }
          speedSeen_ = true;
          speedMs_ = nowMs;
          actualSpeedCx100_ = (static_cast<int32_t>(raw13) - 500) * 8;
          const int32_t absCx100 = actualSpeedCx100_ < 0 ? -actualSpeedCx100_ : actualSpeedCx100_;
          speedGateIntegerKph_ = static_cast<uint16_t>(absCx100 / 100);
          if (speedGateIntegerKph_ <= cfg_.maxSpeedKph) {
            if (speedConsec_ < 2) ++speedConsec_;
            if (speedConsec_ >= 2 && !speedGateOpen_) {
              speedGateOpen_ = true;
              ++speedGateGen_;
              steeringBaselineValid_ = false;
              if (brakeConfirmed_ && cfg_.scrollBrakeAuthorizationEnabled &&
                  !cfg_.brakeSafetyBypassEnabled) {
                scrollBrakeAuthorized_ = true;
              }
            }
          } else {
            closeSpeedGate();
          }
          return;
        }

        case 0x399: {
          if (dlc < 1) return;
          apStateRaw_ = data[0] & 0x0F;
          apActive_ = (apStateRaw_ >= 3 && apStateRaw_ <= 6);
          apMs_ = nowMs;
          apSeen_ = true;
          if (dlc >= 2) {
            v12Park399Active_ = (((data[0] >> 4) & 0x03) != 0);
            v12Park399Ms_ = nowMs;
            v12Park399Seen_ = true;
          }
          return;
        }

        case 0x129: {
          decode0x129(true, dlc, data, nowMs);
          return;
        }

        case 0x20E: {
          if (dlc < 8) return;
          decode0x20eOr0x22e(data, v12FrontSdi_);
          v12FrontMs_ = nowMs;
          v12FrontSeen_ = true;
          return;
        }

        case 0x22E: {
          if (dlc < 8) return;
          decode0x20eOr0x22e(data, v12RearSdi_);
          v12RearMs_ = nowMs;
          v12RearSeen_ = true;
          return;
        }

        case 0x32E: {
          if (dlc < 5) return;
          v12FaultFront_ = (data[0] != 0) || ((data[3] & 0x03) != 1);
          v12FaultFrontMs_ = nowMs;
          v12FaultFrontSeen_ = true;
          return;
        }

        case 0x33E: {
          if (dlc < 5) return;
          v12FaultRear_ = (data[0] != 0) || ((data[3] & 0x03) != 1);
          v12FaultRearMs_ = nowMs;
          v12FaultRearSeen_ = true;
          return;
        }

        case 0x389: {
          if (dlc < 5) return;
          v12Sys389Ready_ = (((data[2] >> 3) & 0x03) != 0) || (((data[1] >> 2) & 0x07) != 0);
          v12Sys389Ms_ = nowMs;
          v12Sys389Seen_ = true;
          return;
        }

        default:
          return;
      }
    }

    // 3. Vehicle bus signals
    if (bus == LogicalBus::Veh) {
      switch (canId) {
        case 0x129:
          decode0x129(false, dlc, data, nowMs);
          return;

        case 0x3C2: {
          if (dlc != 8 || (data[0] & 0x03) != 0x01) return;
          const int8_t left = signExtend6(data[2] & 0x3F);
          const int8_t right = signExtend6(data[3] & 0x3F);
          scrollLeftVal_ = left;
          scrollRightVal_ = right;
          scrollMs_ = nowMs;
          scrollSeen_ = true;
          processScrollInput(left, right, nowMs);
          return;
        }

        case 0x2BA: {
          if (dlc < 3) return;
          uint8_t raw = 0xFE;
          if (data[0] != 0xFF) {
            raw = data[0];
          } else {
            const uint16_t s = static_cast<uint16_t>(data[1]) + 0x5Fu;
            raw = static_cast<uint8_t>(std::min<uint16_t>(s, 0xFEu));
          }
          v12RadarRaw_ = raw;
          v12RadarValidFlag_ = (data[2] & 0x01) != 0;
          v12RadarMs_ = nowMs;
          v12RadarSeen_ = true;
          return;
        }

        case 0x3A1: {
          if (dlc != 8 || (data[6] & 0x0F) != 0x02) return;
          uint16_t sum = 0xC0;
          for (int i = 0; i < 7; ++i) sum += data[i];
          if (static_cast<uint8_t>(sum & 0xFF) != data[7]) return;
          belt3a1Occupied_ = ((data[0] >> 7) & 0x01) != 0;
          belt3a1Buckled_ = ((data[3] & 0x40) != 0) && ((data[4] & 0x01) == 0);
          belt3a1Ms_ = nowMs;
          belt3a1Seen_ = true;
          if (belt3a1Buckled_) {
            if (belt3a1Consec_ < 2) ++belt3a1Consec_;
            if (belt3a1Consec_ >= 2) belt3a1Confirmed_ = true;
          } else {
            belt3a1Consec_ = 0;
            belt3a1Confirmed_ = false;
          }
          return;
        }

        default:
          return;
      }
    }

    // 4. Party bus signals
    if (bus == LogicalBus::Party) {
      switch (canId) {
        case 0x30A: {
          if (dlc != 8) return;
          uint16_t sum = 0x0D;
          for (int i = 0; i < 7; ++i) sum += data[i];
          if (static_cast<uint8_t>(sum & 0xFF) != data[7]) return;
          belt30aOccupancyRaw_ = data[0] & 0x07;
          belt30aBuckleRaw_ = (data[0] >> 3) & 0x03;
          belt30aMs_ = nowMs;
          belt30aSeen_ = true;
          if (belt30aBuckleRaw_ == 1) {
            if (belt30aConsec_ < 2) ++belt30aConsec_;
            if (belt30aConsec_ >= 2) belt30aConfirmed_ = true;
          } else {
            belt30aConsec_ = 0;
            belt30aConfirmed_ = false;
          }
          return;
        }

        case 0x255: {
          obs255DlcValid_ = (dlc == 4);
          if (dlc != 4) return;
          const uint8_t s = data[3] & 0x03;
          obs255Gear_ = (s == 1) ? Target::Drive : ((s == 2) ? Target::Reverse : Target::Unknown);
          obs255Ms_ = nowMs;
          obs255Seen_ = true;
          ++obsArrivalGen_;
          obs255Gen_ = obsArrivalGen_;
          obsV13ConsumedForPair_ = false;
          return;
        }

        case 0x12B: {
          obs12bDlcValid_ = (dlc == 4);
          if (dlc != 4) return;
          const uint8_t d = (data[2] >> 4) & 0x07;
          obs12bTorqueDir_ = d;  // 3=D, 2=R
          obs12bMs_ = nowMs;
          obs12bSeen_ = true;
          ++obsArrivalGen_;
          obs12bGen_ = obsArrivalGen_;
          obsV13ConsumedForPair_ = false;
          return;
        }

        default:
          return;
      }
    }
  }

  // Alternate YL brake fallback when CH 0x145 isn't arriving on PARTY
  void onFallbackBrakeFrame(const uint8_t* data, uint8_t dlc, uint32_t nowMs) {
    if (!data || dlc < 4) return;
    if (brakeSeen_ && elapsed(nowMs, brakeMs_) <= kInputFreshMs && !brakeUsingFallback_) return;
    brakeUsingFallback_ = true;
    const bool pressed = ((data[3] & 0x60) == 0x40) || (static_cast<int8_t>(data[3]) < 0);
    handleBrakeFrame(pressed, nowMs);
  }

  // Run periodic evaluation (call every ~10ms). Optionally outputs a CAN frame to transmit.
  bool tick(uint32_t nowMs, TxFrameRequest& outTx) {
    outTx = TxFrameRequest{};
    expireStaleInputs(nowMs);
    resolveSteering(nowMs);
    evaluateV13Obstacle(nowMs);
    evaluateV12Obstacle(nowMs);

    // Handle active TX confirmation / retry state machine
    if (pendingTarget_ != Target::Unknown) {
      if (gearValid_ && elapsed(nowMs, gearMs_) <= kInputFreshMs &&
          static_cast<uint8_t>(gear_) == static_cast<uint8_t>(pendingTarget_)) {
        ++successCount_;
        pendingTarget_ = Target::Unknown;
        lastShiftCompletedMs_ = nowMs;
      } else if (elapsed(nowMs, pendingStartMs_) >= kAckWindowMs) {
        ++timeoutCount_;
        ++failureCount_;
        lastBlockReason_ = BlockReason::ConfirmTimeout;
        ++blockedCount_;
        pendingTarget_ = Target::Unknown;
        lastShiftCompletedMs_ = nowMs;
      } else if (!suspended_ && cfg_.enabled && topologySupported_ && !apActiveEffective(nowMs) &&
                 pendingTxAttempts_ < kTxMaxAttempts &&
                 elapsed(nowMs, pendingLastTxMs_) >= kTxRetryIntervalMs) {
        if (buildPendingTxFrame(nowMs, outTx)) {
          return true;
        }
        cancelPending(BlockReason::TxSendFailed);
        ++failureCount_;
        lastShiftCompletedMs_ = nowMs;
      }
    }

    if (!cfg_.enabled) {
      steeringBaselineValid_ = false;
      steeringArmed_ = false;
      return false;
    }
    if (suspended_ || !topologySupported_) {
      steeringBaselineValid_ = false;
      steeringArmed_ = false;
      return false;
    }

    // Evaluate Scroll pending request (captured during onCanFrame)
    if (pendingScrollTrigger_.active) {
      const Target t = resolveScrollTarget(pendingScrollTrigger_.action);
      pendingScrollTrigger_.active = false;
      if (t != Target::Unknown) {
        if (tryStartShift(TriggerSource::Scroll, t, nowMs, outTx)) {
          return true;
        }
      }
    }

    // Steering baseline + evaluation
    updateSteeringState(nowMs);
    if (cfg_.steeringEnabled && steeringArmed_ && pendingTarget_ == Target::Unknown) {
      const int32_t delta = steeringAngleDeciDeg_ - steeringBaselineDeciDeg_;
      Target steerTarget = Target::Unknown;
      if (gear_ == GearCode::Park && cfg_.parkSteeringEnabled) {
        if (delta >= static_cast<int32_t>(cfg_.parkSteeringThresholdDeciDeg)) {
          steerTarget = Target::Drive;
        } else if (delta <= -static_cast<int32_t>(cfg_.parkSteeringThresholdDeciDeg)) {
          steerTarget = Target::Reverse;
        }
      } else if (gear_ == GearCode::Drive || gear_ == GearCode::Reverse) {
        const int32_t absDelta = delta < 0 ? -delta : delta;
        if (absDelta >= static_cast<int32_t>(cfg_.driveReverseSteeringThresholdDeciDeg)) {
          steerTarget = (gear_ == GearCode::Drive) ? Target::Reverse : Target::Drive;
        }
      }
      if (steerTarget != Target::Unknown) {
        if (tryStartShift(TriggerSource::Steering, steerTarget, nowMs, outTx)) {
          steeringArmed_ = false;
          steeringBaselineValid_ = false;
          return true;
        }
      }
    }

    // Obstacle shifting evaluation
    if (cfg_.obstacleEnabled && pendingTarget_ == Target::Unknown) {
      const uint8_t proto = selectActiveProtocol(nowMs);
      if (proto == 1) {
        // V13/V14 0x255 + 0x12B (in P only)
        if (v13SuggestedGear_ != Target::Unknown && !obsV13ConsumedForPair_) {
          if (checkObstacleSteeringConfirm(v13SuggestedGear_, true, nowMs)) {
            if (tryStartShift(TriggerSource::ObstacleV13, v13SuggestedGear_, nowMs, outTx)) {
              obsV13ConsumedForPair_ = true;
              obsTriggerState_ = ObstacleState::Triggered;
              return true;
            }
          } else {
            obsTriggerState_ = ObstacleState::SteeringWait;
            obsTriggerReject_ = BlockReason::SteeringDirectionMismatch;
          }
        }
      } else if (proto == 2) {
        // V12 USS + Radar (P, D, R)
        if (v12SuggestedGear_ != Target::Unknown &&
            !(v12LastFiredGear_ == gear_ && v12LastFiredTarget_ == v12SuggestedGear_ &&
              v12LastFiredBrakeEpoch_ == brakeEpoch_)) {
          if (checkObstacleSteeringConfirm(v12SuggestedGear_, false, nowMs)) {
            if (tryStartShift(TriggerSource::ObstacleV12, v12SuggestedGear_, nowMs, outTx)) {
              v12LastFiredGear_ = gear_;
              v12LastFiredTarget_ = v12SuggestedGear_;
              v12LastFiredBrakeEpoch_ = brakeEpoch_;
              obsTriggerState_ = ObstacleState::Triggered;
              return true;
            }
          } else {
            obsTriggerState_ = ObstacleState::SteeringWait;
            obsTriggerReject_ = BlockReason::SteeringDirectionMismatch;
          }
        }
      }
    }

    return false;
  }

  // Must be called immediately after p4CanSendFrame fails for the TX produced by tick()
  void notifyTxSendFailed(uint32_t nowMs) {
    if (pendingTarget_ != Target::Unknown) {
      ++failureCount_;
      cancelPending(BlockReason::TxSendFailed);
      lastShiftCompletedMs_ = nowMs;
    }
  }

  StatusSnapshot snapshot(uint32_t nowMs) const {
    StatusSnapshot s{};
    s.enabled = cfg_.enabled;
    s.suspended = suspended_;
    s.topologySupported = topologySupported_;
    s.activeProtocol = selectActiveProtocol(nowMs);
    s.detectedHardwareGen = detectedHwGen_;

    s.currentGear = gear_;
    s.gearValid = gearValid_;
    s.gearFresh = gearValid_ && elapsed(nowMs, gearMs_) <= kInputFreshMs;
    s.gearAgeMs = gearValid_ ? static_cast<int32_t>(elapsed(nowMs, gearMs_)) : -1;

    s.valid678Count = tpl678Count_;
    s.template678AgeMs = tpl678Valid_ ? static_cast<int32_t>(elapsed(nowMs, tpl678Ms_)) : -1;
    s.template678Ready =
        tpl678Valid_ && tpl678Count_ >= kMin678Templates && elapsed(nowMs, tpl678Ms_) < kTemplateFreshMs;
    s.tx678Count = tx678Count_;
    s.echo678SuppressedCount = echo678SuppressedCount_;

    s.valid229Count = tpl229Count_;
    s.template229AgeMs = tpl229Valid_ ? static_cast<int32_t>(elapsed(nowMs, tpl229Ms_)) : -1;
    s.template229Ready = tpl229Valid_ && tpl229Count_ >= kMin229Templates &&
                         elapsed(nowMs, tpl229Ms_) < kTemplate229FreshMs;
    s.tx229Count = tx229Count_;
    s.echo229SuppressedCount = echo229SuppressedCount_;

    s.brakePhysical = brakePhysical_;
    s.brakeConfirmed = brakeConfirmed_;
    s.brakeConfirmFrames = brakeConsec_;
    s.brakeAgeMs = brakeSeen_ ? static_cast<int32_t>(elapsed(nowMs, brakeMs_)) : -1;
    s.brakeEpoch = brakeEpoch_;
    s.shiftCountInBrake = shiftCountInBrake_;

    const bool usePrimaryBelt =
        belt30aSeen_ && elapsed(nowMs, belt30aMs_) <= kApFreshMs;
    if (usePrimaryBelt) {
      s.driverOccupancyRaw = belt30aOccupancyRaw_;
      s.driverBuckleRaw = belt30aBuckleRaw_;
      s.seatbeltFrameValid = true;
      s.seatbeltAgeMs = static_cast<int32_t>(elapsed(nowMs, belt30aMs_));
      s.seatbeltConfirmFrames = belt30aConsec_;
      s.seatbeltConfirmed = belt30aConfirmed_;
      s.seatbeltUsingFallback3A1 = false;
    } else if (belt3a1Seen_ && elapsed(nowMs, belt3a1Ms_) <= kApFreshMs) {
      s.driverOccupancyRaw = belt3a1Occupied_ ? 1 : 0;
      s.driverBuckleRaw = belt3a1Buckled_ ? 1 : 0;
      s.seatbeltFrameValid = true;
      s.seatbeltAgeMs = static_cast<int32_t>(elapsed(nowMs, belt3a1Ms_));
      s.seatbeltConfirmFrames = belt3a1Consec_;
      s.seatbeltConfirmed = belt3a1Confirmed_;
      s.seatbeltUsingFallback3A1 = true;
    }

    s.actualSpeedCx100 = actualSpeedCx100_;
    s.uiSpeedRaw = uiSpeedRaw_;
    s.speedGateIntegerKph = speedGateIntegerKph_;
    s.speedGateConfirmFrames = speedConsec_;
    s.speedGateOpen = speedGateOpen_;
    s.speedAgeMs = speedSeen_ ? static_cast<int32_t>(elapsed(nowMs, speedMs_)) : -1;

    s.apStateRaw = apStateRaw_;
    s.apActive = apActiveEffective(nowMs);
    s.apAgeMs = apSeen_ ? static_cast<int32_t>(elapsed(nowMs, apMs_)) : -1;

    s.steeringAngleDeciDeg = steeringAngleDeciDeg_;
    s.steeringAgeMs = steerValid_ ? static_cast<int32_t>(elapsed(nowMs, steerLatestMs_)) : -1;
    s.steeringValid = steerValid_;
    s.steeringConflict = steerConflict_;
    s.steeringBaselineDeciDeg = steeringBaselineDeciDeg_;
    s.steeringBaselineValid = steeringBaselineValid_;
    s.steeringDeltaDeciDeg = steeringBaselineValid_ ? (steeringAngleDeciDeg_ - steeringBaselineDeciDeg_) : 0;
    if (s.steeringDeltaDeciDeg >= 10) {
      s.steeringDirection = 1;
    } else if (s.steeringDeltaDeciDeg <= -10) {
      s.steeringDirection = -1;
    } else {
      s.steeringDirection = 0;
    }
    s.steeringMode = steeringMode_;
    s.steeringArmed = steeringArmed_;

    s.scrollLeftVal = scrollLeftVal_;
    s.scrollRightVal = scrollRightVal_;
    s.scrollBrakeAuthorized = scrollBrakeAuthorized_;
    s.scrollBrakeUsedCount = scrollBrakeUsedCount_;

    s.v13SourceReady = (gearValid_ && gear_ == GearCode::Park && elapsed(nowMs, gearMs_) <= kInputFreshMs);
    s.v13PairFresh = obs255Seen_ && obs12bSeen_ &&
                     elapsed(nowMs, obs255Ms_) <= kInputFreshMs &&
                     elapsed(nowMs, obs12bMs_) <= kInputFreshMs &&
                     obs255Gen_ > obsBaselineGen_ && obs12bGen_ > obsBaselineGen_;
    s.v13SuggestedGear = v13SuggestedGear_;
    s.v13TorqueDirection = obs12bTorqueDir_;
    s.v13Msg255AgeMs = obs255Seen_ ? static_cast<int32_t>(elapsed(nowMs, obs255Ms_)) : -1;
    s.v13Msg12bAgeMs = obs12bSeen_ ? static_cast<int32_t>(elapsed(nowMs, obs12bMs_)) : -1;
    s.v13Msg255DlcValid = obs255DlcValid_;
    s.v13Msg12bDlcValid = obs12bDlcValid_;
    s.v13Paused = !s.v13SourceReady;
    s.v13ArrivalGen = obsArrivalGen_;
    s.v13BaselineGen = obsBaselineGen_;

    s.v12FrontState = v12FrontState_;
    s.v12RearState = v12RearState_;
    s.v12FrontValidCount = v12FrontValidCount_;
    s.v12RearValidCount = v12RearValidCount_;
    s.v12FrontMinRaw = v12FrontMinRaw_;
    s.v12RearMinRaw = v12RearMinRaw_;
    s.v12RadarValid = v12RadarSeen_ && elapsed(nowMs, v12RadarMs_) <= kRadarFreshMs && v12RadarValidFlag_;
    s.v12RadarBlocked = s.v12RadarValid && v12RadarRaw_ <= cfg_.uss.radarBlockMaxRaw;
    s.v12RadarRaw = v12RadarRaw_;
    s.v12SuggestedGear = v12SuggestedGear_;
    s.v12FaultActive = v12FaultActive_;

    s.obstacleTarget = (s.activeProtocol == 2) ? v12SuggestedGear_ : v13SuggestedGear_;
    s.obstacleTriggerState = obsTriggerState_;
    s.obstacleTriggerReject = obsTriggerReject_;

    s.pendingTarget = pendingTarget_;
    s.pendingSource = pendingSource_;
    s.ackPending = (pendingTarget_ != Target::Unknown);
    if (s.ackPending) {
      const uint32_t el = elapsed(nowMs, pendingStartMs_);
      s.ackRemainingMs = el < kAckWindowMs ? static_cast<int32_t>(kAckWindowMs - el) : 0;
    }
    s.lastEvent = lastEvent_;
    s.lastAction = lastAction_;
    s.lastBlockReason = lastBlockReason_;
    const uint32_t cdEl = (lastShiftCompletedMs_ != 0) ? elapsed(nowMs, lastShiftCompletedMs_) : 0xFFFFFFFFu;
    s.cooldownActive = (lastShiftCompletedMs_ != 0 && cdEl < cfg_.cooldownMs);
    s.cooldownRemainingMs = s.cooldownActive ? static_cast<int32_t>(cfg_.cooldownMs - cdEl) : 0;
    s.eventCount = eventCount_;
    s.blockedCount = blockedCount_;
    s.requestCount = requestCount_;
    s.successCount = successCount_;
    s.failureCount = failureCount_;
    s.timeoutCount = timeoutCount_;
    return s;
  }

 private:
  struct PrivateTag {};
  explicit AlbertGearController(PrivateTag) {}

  struct PendingScrollTrigger {
    bool active = false;
    uint8_t action = 0;
  };

  static uint32_t elapsed(uint32_t nowMs, uint32_t thenMs) {
    return nowMs - thenMs;
  }

  void closeSpeedGate() {
    speedConsec_ = 0;
    if (speedGateOpen_) {
      speedGateOpen_ = false;
      ++speedGateGen_;
      scrollBrakeAuthorized_ = false;
      steeringBaselineValid_ = false;
      steeringArmed_ = false;
      v12LastFiredGear_ = GearCode::Unknown;
      v12LastFiredTarget_ = Target::Unknown;
    }
  }

  void handleBrakeFrame(bool pressed, uint32_t nowMs) {
    brakePhysical_ = pressed;
    brakeMs_ = nowMs;
    brakeSeen_ = true;
    if (pressed) {
      if (brakeConsec_ < 2) ++brakeConsec_;
      if (brakeConsec_ >= 2 && !brakeConfirmed_) {
        brakeConfirmed_ = true;
        if (speedGateOpen_ && cfg_.scrollBrakeAuthorizationEnabled &&
            !cfg_.brakeSafetyBypassEnabled) {
          scrollBrakeAuthorized_ = true;
          brakeGrantedEpoch_ = brakeEpoch_;
        }
      } else if (brakeConfirmed_ && speedGateOpen_ && cfg_.scrollBrakeAuthorizationEnabled &&
                 !cfg_.brakeSafetyBypassEnabled && !scrollBrakeAuthorized_ &&
                 brakeGrantedEpoch_ != brakeEpoch_) {
        scrollBrakeAuthorized_ = true;
        brakeGrantedEpoch_ = brakeEpoch_;
      }
    } else {
      brakeConsec_ = 0;
      if (brakeConfirmed_) {
        brakeConfirmed_ = false;
        ++brakeEpoch_;
        shiftCountInBrake_ = 0;
        steeringBaselineValid_ = false;
        steeringArmed_ = false;
        v12LastFiredGear_ = GearCode::Unknown;
        v12LastFiredTarget_ = Target::Unknown;
        if (pendingTarget_ != Target::Unknown && pendingSource_ != TriggerSource::Scroll) {
          cancelPending(BlockReason::BrakeReleasedCancel);
        }
      }
    }
  }

  void decode0x129(bool isCh, uint8_t dlc, const uint8_t* data, uint32_t nowMs) {
    if (dlc != 8 || (data[1] >> 6) != 0) {
      if (isCh) steerChValid_ = false;
      else steerVehValid_ = false;
      return;
    }
    const int32_t raw = static_cast<int32_t>(data[2] | ((data[3] & 0x3F) << 8));
    const int32_t decDeg = 8192 - raw;  // positive = left, negative = right
    if (isCh) {
      steerChAngle_ = decDeg;
      steerChMs_ = nowMs;
      steerChValid_ = true;
    } else {
      steerVehAngle_ = decDeg;
      steerVehMs_ = nowMs;
      steerVehValid_ = true;
    }
  }

  void resolveSteering(uint32_t nowMs) {
    const bool chFresh = steerChValid_ && elapsed(nowMs, steerChMs_) <= kInputFreshMs;
    const bool vehFresh = steerVehValid_ && elapsed(nowMs, steerVehMs_) <= kInputFreshMs;
    if (chFresh && vehFresh) {
      const int32_t diff = steerChAngle_ >= steerVehAngle_
                               ? (steerChAngle_ - steerVehAngle_)
                               : (steerVehAngle_ - steerChAngle_);
      if (diff >= kSteeringConflictDeciDeg) {
        steerConflict_ = true;
        steerValid_ = false;
        steeringBaselineValid_ = false;
        steeringArmed_ = false;
        return;
      }
      steerConflict_ = false;
      steerValid_ = true;
      if (elapsed(nowMs, steerChMs_) <= elapsed(nowMs, steerVehMs_)) {
        steeringAngleDeciDeg_ = steerChAngle_;
        steerLatestMs_ = steerChMs_;
      } else {
        steeringAngleDeciDeg_ = steerVehAngle_;
        steerLatestMs_ = steerVehMs_;
      }
    } else if (chFresh) {
      steerConflict_ = false;
      steerValid_ = true;
      steeringAngleDeciDeg_ = steerChAngle_;
      steerLatestMs_ = steerChMs_;
    } else if (vehFresh) {
      steerConflict_ = false;
      steerValid_ = true;
      steeringAngleDeciDeg_ = steerVehAngle_;
      steerLatestMs_ = steerVehMs_;
    } else {
      steerConflict_ = false;
      steerValid_ = false;
      steeringBaselineValid_ = false;
      steeringArmed_ = false;
    }
  }

  void expireStaleInputs(uint32_t nowMs) {
    if (gearValid_ && elapsed(nowMs, gearMs_) > kInputFreshMs) {
      gearValid_ = false;
      obs255Seen_ = false;
      obs12bSeen_ = false;
      ++obsBaselineGen_;
      steeringBaselineValid_ = false;
      steeringArmed_ = false;
    }
    if (brakeSeen_ && elapsed(nowMs, brakeMs_) > kInputFreshMs) {
      handleBrakeFrame(false, nowMs);
      brakeSeen_ = false;
    }
    if (belt30aSeen_ && elapsed(nowMs, belt30aMs_) > kApFreshMs) {
      belt30aSeen_ = false;
      belt30aConsec_ = 0;
      belt30aConfirmed_ = false;
    }
    if (belt3a1Seen_ && elapsed(nowMs, belt3a1Ms_) > kApFreshMs) {
      belt3a1Seen_ = false;
      belt3a1Consec_ = 0;
      belt3a1Confirmed_ = false;
    }
    if (speedSeen_ && elapsed(nowMs, speedMs_) > kInputFreshMs) {
      speedSeen_ = false;
      closeSpeedGate();
    }
    if (apSeen_ && elapsed(nowMs, apMs_) > kApFreshMs) {
      apSeen_ = false;
      apActive_ = false;
    }
  }

  void processScrollInput(int8_t left, int8_t right, uint32_t nowMs) {
    (void)nowMs;
    if (left == 0) {
      scrollLeftArmed_ = true;
    } else if (scrollLeftArmed_) {
      scrollLeftArmed_ = false;
      if (cfg_.enabled && cfg_.scrollEnabled) {
        const uint8_t action = (left > 0) ? cfg_.scrollLeftPositiveAction
                                          : cfg_.scrollLeftNegativeAction;
        if (action != 0) {
          pendingScrollTrigger_.active = true;
          pendingScrollTrigger_.action = action;
        }
      }
    }

    if (right == 0) {
      scrollRightArmed_ = true;
    } else if (scrollRightArmed_) {
      scrollRightArmed_ = false;
      if (cfg_.enabled && cfg_.scrollEnabled) {
        const uint8_t action = (right > 0) ? cfg_.scrollRightPositiveAction
                                           : cfg_.scrollRightNegativeAction;
        if (action != 0) {
          pendingScrollTrigger_.active = true;
          pendingScrollTrigger_.action = action;
        }
      }
    }
  }

  Target resolveScrollTarget(uint8_t action) const {
    switch (static_cast<ScrollAction>(action)) {
      case ScrollAction::Drive:
        return Target::Drive;
      case ScrollAction::Reverse:
        return Target::Reverse;
      case ScrollAction::Park:
        return Target::Park;
      case ScrollAction::ToggleDR:
        if (!gearValid_) return Target::Unknown;
        return (gear_ == GearCode::Drive) ? Target::Reverse : Target::Drive;
      default:
        return Target::Unknown;
    }
  }

  void updateSteeringState(uint32_t nowMs) {
    if (!cfg_.steeringEnabled || !speedGateOpen_ || apActiveEffective(nowMs) ||
        !gearValid_ || !steerValid_ || steerConflict_) {
      steeringMode_ = 0;
      steeringArmed_ = false;
      steeringBaselineValid_ = false;
      return;
    }

    const bool brakeOk = cfg_.brakeSafetyBypassEnabled || brakeConfirmed_;
    if (!brakeOk) {
      steeringMode_ = 0;
      steeringArmed_ = false;
      steeringBaselineValid_ = false;
      return;
    }

    if (!cfg_.brakeSafetyBypassEnabled && cfg_.shiftLimitPerBrake > 0 &&
        shiftCountInBrake_ >= cfg_.shiftLimitPerBrake) {
      steeringMode_ = 0;
      steeringArmed_ = false;
      return;
    }

    const bool eligibleGear =
        (gear_ == GearCode::Drive || gear_ == GearCode::Reverse ||
         (gear_ == GearCode::Park && cfg_.parkSteeringEnabled));
    if (!eligibleGear) {
      steeringMode_ = 0;
      steeringArmed_ = false;
      steeringBaselineValid_ = false;
      return;
    }

    if (!steeringBaselineValid_ ||
        steeringBaselineSpeedGen_ != speedGateGen_ ||
        steeringBaselineBrakeEpoch_ != brakeEpoch_ ||
        steeringBaselineGear_ != gear_) {
      steeringBaselineDeciDeg_ = steeringAngleDeciDeg_;
      steeringBaselineValid_ = true;
      steeringBaselineSpeedGen_ = speedGateGen_;
      steeringBaselineBrakeEpoch_ = brakeEpoch_;
      steeringBaselineGear_ = gear_;
    }

    steeringMode_ = (gear_ == GearCode::Park) ? 1 : 2;
    steeringArmed_ = true;
  }

  void evaluateV13Obstacle(uint32_t nowMs) {
    v13SuggestedGear_ = Target::Unknown;
    if (!gearValid_ || gear_ != GearCode::Park || elapsed(nowMs, gearMs_) > kInputFreshMs) {
      obsTriggerState_ = ObstacleState::Paused;
      return;
    }

    const bool fresh255 = obs255Seen_ && elapsed(nowMs, obs255Ms_) <= kInputFreshMs &&
                          obs255Gen_ > obsBaselineGen_;
    const bool fresh12b = obs12bSeen_ && elapsed(nowMs, obs12bMs_) <= kInputFreshMs &&
                          obs12bGen_ > obsBaselineGen_;
    if (!fresh255 || !fresh12b) {
      obsTriggerState_ = ObstacleState::Waiting;
      return;
    }

    Target matched = Target::Unknown;
    if (obs255Gear_ == Target::Drive && obs12bTorqueDir_ == 3) {
      matched = Target::Drive;
    } else if (obs255Gear_ == Target::Reverse && obs12bTorqueDir_ == 2) {
      matched = Target::Reverse;
    }
    v13SuggestedGear_ = matched;
    if (matched != Target::Unknown && !obsV13ConsumedForPair_) {
      obsTriggerState_ = ObstacleState::Ready;
    } else if (obsV13ConsumedForPair_) {
      obsTriggerState_ = ObstacleState::Triggered;
    } else {
      obsTriggerState_ = ObstacleState::Waiting;
    }
  }

  uint8_t classifyUssBumper(const uint16_t sdi[6], uint8_t& outValidCount,
                            uint16_t& outMinRaw) const {
    outValidCount = 0;
    outMinRaw = 0x1FF;
    for (int i = 0; i < 6; ++i) {
      if (sdi[i] != 0 && sdi[i] != 0x1FF) {
        ++outValidCount;
        if (sdi[i] < outMinRaw) outMinRaw = sdi[i];
      }
    }
    if (outValidCount < cfg_.uss.minValidSdi) {
      return 0;  // invalid
    }

    // Group sensors into pairs (0,1), (2,3), (4,5)
    uint8_t bumperState = 1;  // clear
    for (int pair = 0; pair < 3; ++pair) {
      uint8_t pairState = 0;
      for (int j = 0; j < 2; ++j) {
        const uint16_t v = sdi[pair * 2 + j];
        if (v == 0 || v == 0x1FF) continue;
        uint8_t s = 1;  // clear
        if (v == 1 || (v != 500 && v <= cfg_.uss.sdiBlockMax)) {
          s = 3;  // blocked
        } else if (v != 500 && v <= cfg_.uss.sdiCautionMax) {
          s = 2;  // caution
        }
        if (s > pairState) pairState = s;
      }
      if (pairState > bumperState) bumperState = pairState;
    }
    return bumperState;
  }

  void evaluateV12Obstacle(uint32_t nowMs) {
    v12SuggestedGear_ = Target::Unknown;
    v12FrontState_ = 0;
    v12RearState_ = 0;
    v12FrontValidCount_ = 0;
    v12RearValidCount_ = 0;
    v12FrontMinRaw_ = 0x1FF;
    v12RearMinRaw_ = 0x1FF;

    const bool faultFront =
        v12FaultFrontSeen_ && elapsed(nowMs, v12FaultFrontMs_) <= kUssFaultFreshMs && v12FaultFront_;
    const bool faultRear =
        v12FaultRearSeen_ && elapsed(nowMs, v12FaultRearMs_) <= kUssFaultFreshMs && v12FaultRear_;
    v12FaultActive_ = faultFront || faultRear;
    if (v12FaultActive_) {
      if (selectActiveProtocol(nowMs) == 2) obsTriggerState_ = ObstacleState::Paused;
      return;
    }

    const bool frontFresh = v12FrontSeen_ && elapsed(nowMs, v12FrontMs_) <= kUssFreshMs;
    const bool rearFresh = v12RearSeen_ && elapsed(nowMs, v12RearMs_) <= kUssFreshMs;
    if (!frontFresh || !rearFresh) {
      if (selectActiveProtocol(nowMs) == 2) obsTriggerState_ = ObstacleState::Waiting;
      return;
    }

    v12FrontState_ = classifyUssBumper(v12FrontSdi_, v12FrontValidCount_, v12FrontMinRaw_);
    v12RearState_ = classifyUssBumper(v12RearSdi_, v12RearValidCount_, v12RearMinRaw_);

    if (v12RadarSeen_ && elapsed(nowMs, v12RadarMs_) <= kRadarFreshMs && v12RadarValidFlag_ &&
        v12RadarRaw_ <= cfg_.uss.radarBlockMaxRaw) {
      if (v12FrontState_ != 0) v12FrontState_ = 3;  // Radar overrides front to blocked
    }

    if (v12FrontState_ == 0 || v12RearState_ == 0 || !gearValid_) {
      if (selectActiveProtocol(nowMs) == 2) obsTriggerState_ = ObstacleState::Waiting;
      return;
    }

    if (gear_ == GearCode::Park) {
      if (v12FrontState_ == 1 && v12RearState_ == 3) v12SuggestedGear_ = Target::Drive;
      else if (v12RearState_ == 1 && v12FrontState_ == 3) v12SuggestedGear_ = Target::Reverse;
    } else if (gear_ == GearCode::Drive) {
      if (v12FrontState_ == 3 && v12RearState_ == 1) v12SuggestedGear_ = Target::Reverse;
    } else if (gear_ == GearCode::Reverse) {
      if (v12RearState_ == 3 && v12FrontState_ == 1) v12SuggestedGear_ = Target::Drive;
    }

    if (selectActiveProtocol(nowMs) == 2) {
      obsTriggerState_ =
          (v12SuggestedGear_ != Target::Unknown) ? ObstacleState::Ready : ObstacleState::Idle;
    }
  }

  bool checkObstacleSteeringConfirm(Target suggested, bool isV13, uint32_t nowMs) const {
    if (!cfg_.obstacleSteeringConfirmEnabled) return true;
    (void)nowMs;
    if (!steerValid_ || steerConflict_ || !steeringBaselineValid_) return false;
    const int32_t delta = steeringAngleDeciDeg_ - steeringBaselineDeciDeg_;
    const int32_t thresh = static_cast<int32_t>(cfg_.obstacleSteeringThresholdDeciDeg);
    if (isV13 || gear_ == GearCode::Park) {
      if (suggested == Target::Drive) return delta >= thresh;
      if (suggested == Target::Reverse) return delta <= -thresh;
      return false;
    }
    return (delta >= thresh) || (delta <= -thresh);
  }

  bool apActiveEffective(uint32_t nowMs) const {
    return apSeen_ && elapsed(nowMs, apMs_) <= kApFreshMs && apActive_;
  }

  bool seatbeltSatisfied(Target target, uint32_t nowMs) const {
    if (!cfg_.seatbeltSafetyEnabled || target == Target::Park) return true;
    if (belt30aSeen_ && elapsed(nowMs, belt30aMs_) <= kApFreshMs) {
      return belt30aConfirmed_;
    }
    if (belt3a1Seen_ && elapsed(nowMs, belt3a1Ms_) <= kApFreshMs) {
      return belt3a1Confirmed_;
    }
    return false;
  }

  uint8_t selectActiveProtocol(uint32_t nowMs) const {
    const bool ready678 =
        tpl678Valid_ && tpl678Count_ >= kMin678Templates && elapsed(nowMs, tpl678Ms_) < kTemplateFreshMs;
    const bool ready229 =
        tpl229Valid_ && tpl229Count_ >= kMin229Templates && elapsed(nowMs, tpl229Ms_) < kTemplate229FreshMs;
    if (cfg_.protocolMode == static_cast<uint8_t>(ProtocolMode::V13_0x678)) {
      return ready678 ? 1 : 0;
    }
    if (cfg_.protocolMode == static_cast<uint8_t>(ProtocolMode::V12_0x229)) {
      return ready229 ? 2 : 0;
    }
    if (ready678) return 1;
    if (ready229) return 2;
    if (detectedHwGen_ == 12 && tpl229Valid_) return 2;
    if (detectedHwGen_ == 13 && tpl678Valid_) return 1;
    return 0;
  }

  bool tryStartShift(TriggerSource source, Target target, uint32_t nowMs,
                     TxFrameRequest& outTx) {
    ++eventCount_;
    lastEvent_ = source;
    lastAction_ = target;

    BlockReason block = BlockReason::None;
    const bool isScroll = (source == TriggerSource::Scroll);
    bool usedScrollCredit = false;

    if (!cfg_.enabled) {
      block = BlockReason::Disabled;
    } else if (suspended_) {
      block = BlockReason::Suspended;
    } else if (!topologySupported_) {
      block = BlockReason::TopologyUnsupported;
    } else if (pendingTarget_ != Target::Unknown) {
      block = BlockReason::TxPending;
    } else if (!gearValid_ || elapsed(nowMs, gearMs_) > kInputFreshMs) {
      block = BlockReason::GearMissingOrStale;
    } else if (gear_ == GearCode::Unknown || gear_ == GearCode::Neutral) {
      block = BlockReason::GearInvalid;
    } else if (static_cast<uint8_t>(gear_) == static_cast<uint8_t>(target)) {
      block = BlockReason::AlreadyInTargetGear;
    } else if (apActiveEffective(nowMs)) {
      block = BlockReason::ApActive;
    } else if (lastShiftCompletedMs_ != 0 && elapsed(nowMs, lastShiftCompletedMs_) < cfg_.cooldownMs) {
      block = BlockReason::CooldownActive;
    } else if (!speedGateOpen_) {
      block = BlockReason::SpeedGateClosed;
    } else if (!seatbeltSatisfied(target, nowMs)) {
      block = BlockReason::SeatbeltNotFastened;
    } else if (!cfg_.brakeSafetyBypassEnabled) {
      if (isScroll) {
        if (!brakeConfirmed_) {
          if (cfg_.scrollBrakeAuthorizationEnabled && scrollBrakeAuthorized_) {
            usedScrollCredit = true;
          } else {
            block = BlockReason::BrakeNotPressed;
          }
        }
      } else {
        if (!brakeConfirmed_) {
          block = BlockReason::BrakeNotPressed;
        } else if (cfg_.shiftLimitPerBrake > 0 && shiftCountInBrake_ >= cfg_.shiftLimitPerBrake) {
          block = BlockReason::ShiftLimitInBrake;
        }
      }
    }

    if (block != BlockReason::None) {
      recordBlock(block, source);
      return false;
    }

    const uint8_t proto = selectActiveProtocol(nowMs);
    if (proto == 0) {
      recordBlock(BlockReason::NoTemplate, source);
      return false;
    }

    pendingProtocol_ = proto;
    pendingTarget_ = target;
    pendingSource_ = source;
    pendingStartMs_ = nowMs;
    pendingTxAttempts_ = 0;
    pendingLastTxMs_ = 0;
    pendingRollingCounterSet_ = false;
    pendingUsing229_ = (proto == 2);

    if (!buildPendingTxFrame(nowMs, outTx)) {
      pendingTarget_ = Target::Unknown;
      recordBlock(BlockReason::NoTemplate, source);
      return false;
    }

    ++requestCount_;
    if (!isScroll && !cfg_.brakeSafetyBypassEnabled && shiftCountInBrake_ < 255) {
      ++shiftCountInBrake_;
    }
    if (usedScrollCredit) {
      scrollBrakeAuthorized_ = false;
      ++scrollBrakeUsedCount_;
    }
    lastBlockReason_ = BlockReason::None;
    return true;
  }

  bool buildPendingTxFrame(uint32_t nowMs, TxFrameRequest& outTx) {
    if (pendingUsing229_) {
      if (!tpl229Valid_ || elapsed(nowMs, tpl229Ms_) >= kTemplate229FreshMs) return false;
      uint8_t nextCnt = 0;
      if (!pendingRollingCounterSet_ || tpl229Ms_ > pendingLastTxMs_) {
        nextCnt = static_cast<uint8_t>((tpl229Data_[1] + 1) & 0x0F);
      } else {
        nextCnt = static_cast<uint8_t>((pendingRollingCounter_ + 1) & 0x0F);
      }
      uint8_t cmd[8]{};
      uint8_t dlc = 0;
      if (!encode0x229Command(tpl229Data_, tpl229Dlc_, nextCnt, pendingTarget_, cmd, dlc)) {
        return false;
      }
      outTx.id = 0x229;
      outTx.dlc = dlc;
      outTx.bus = LogicalBus::Veh;
      std::memcpy(outTx.data, cmd, dlc);

      std::memcpy(lastSelfTx229Data_, cmd, dlc);
      lastSelfTx229Dlc_ = dlc;
      lastSelfTx229Ms_ = nowMs;
      lastSelfTx229Valid_ = true;
      ++tx229Count_;
      pendingRollingCounter_ = nextCnt;
      pendingRollingCounterSet_ = true;
      pendingLastTxMs_ = nowMs;
      ++pendingTxAttempts_;
      return true;
    }

    if (!tpl678Valid_ || tpl678Count_ < kMin678Templates || elapsed(nowMs, tpl678Ms_) >= kTemplateFreshMs) {
      return false;
    }
    uint8_t nextCnt = 0;
    if (!pendingRollingCounterSet_ || tpl678Ms_ > pendingLastTxMs_) {
      nextCnt = static_cast<uint8_t>((tpl678Data_[1] + 1) & 0x0F);
    } else {
      nextCnt = static_cast<uint8_t>((pendingRollingCounter_ + 1) & 0x0F);
    }
    uint8_t cmd[7]{};
    if (!encode0x678Command(tpl678Data_, nextCnt, pendingTarget_, cmd)) return false;

    outTx.id = 0x678;
    outTx.dlc = 7;
    outTx.bus = LogicalBus::Veh;
    std::memcpy(outTx.data, cmd, 7);

    std::memcpy(lastSelfTx678Data_, cmd, 7);
    lastSelfTx678Ms_ = nowMs;
    lastSelfTx678Valid_ = true;
    ++tx678Count_;
    pendingRollingCounter_ = nextCnt;
    pendingRollingCounterSet_ = true;
    pendingLastTxMs_ = nowMs;
    ++pendingTxAttempts_;
    return true;
  }

  void cancelPending(BlockReason reason) {
    if (pendingTarget_ != Target::Unknown) {
      lastBlockReason_ = reason;
      ++blockedCount_;
      pendingTarget_ = Target::Unknown;
    }
  }

  void recordBlock(BlockReason reason, TriggerSource source) {
    lastBlockReason_ = reason;
    ++blockedCount_;
    if (source == TriggerSource::ObstacleV13 || source == TriggerSource::ObstacleV12) {
      obsTriggerState_ = ObstacleState::Blocked;
      obsTriggerReject_ = reason;
    }
  }

  Config cfg_;
  bool suspended_ = false;
  bool topologySupported_ = true;
  uint8_t detectedHwGen_ = 0;

  // Templates
  uint8_t tpl678Data_[7]{};
  uint32_t tpl678Ms_ = 0;
  bool tpl678Valid_ = false;
  uint32_t tpl678Count_ = 0;
  uint8_t lastSelfTx678Data_[7]{};
  uint32_t lastSelfTx678Ms_ = 0;
  bool lastSelfTx678Valid_ = false;
  uint32_t tx678Count_ = 0;
  uint32_t echo678SuppressedCount_ = 0;

  uint8_t tpl229Data_[8]{};
  uint8_t tpl229Dlc_ = 0;
  uint32_t tpl229Ms_ = 0;
  bool tpl229Valid_ = false;
  uint32_t tpl229Count_ = 0;
  uint8_t lastSelfTx229Data_[8]{};
  uint8_t lastSelfTx229Dlc_ = 0;
  uint32_t lastSelfTx229Ms_ = 0;
  bool lastSelfTx229Valid_ = false;
  uint32_t tx229Count_ = 0;
  uint32_t echo229SuppressedCount_ = 0;

  // Gear 0x118
  GearCode gear_ = GearCode::Unknown;
  bool gearValid_ = false;
  uint32_t gearMs_ = 0;

  // Brake 0x145
  bool brakeSeen_ = false;
  bool brakePhysical_ = false;
  bool brakeConfirmed_ = false;
  uint8_t brakeConsec_ = 0;
  uint32_t brakeMs_ = 0;
  uint32_t brakeEpoch_ = 0;
  uint32_t brakeGrantedEpoch_ = 0xFFFFFFFFu;
  uint8_t shiftCountInBrake_ = 0;
  bool brakeUsingFallback_ = false;

  // Seatbelt 0x30A & 0x3A1
  bool belt30aSeen_ = false;
  uint8_t belt30aOccupancyRaw_ = 0;
  uint8_t belt30aBuckleRaw_ = 0;
  uint8_t belt30aConsec_ = 0;
  bool belt30aConfirmed_ = false;
  uint32_t belt30aMs_ = 0;

  bool belt3a1Seen_ = false;
  bool belt3a1Occupied_ = false;
  bool belt3a1Buckled_ = false;
  uint8_t belt3a1Consec_ = 0;
  bool belt3a1Confirmed_ = false;
  uint32_t belt3a1Ms_ = 0;

  // Speed 0x257
  bool speedSeen_ = false;
  uint32_t speedMs_ = 0;
  int32_t actualSpeedCx100_ = 0;
  uint16_t uiSpeedRaw_ = 0;
  uint16_t speedGateIntegerKph_ = 0;
  uint8_t speedConsec_ = 0;
  bool speedGateOpen_ = false;
  uint32_t speedGateGen_ = 0;

  // AP 0x399
  bool apSeen_ = false;
  uint8_t apStateRaw_ = 0;
  bool apActive_ = false;
  uint32_t apMs_ = 0;

  // Steering 0x129
  bool steerChValid_ = false;
  int32_t steerChAngle_ = 0;
  uint32_t steerChMs_ = 0;
  bool steerVehValid_ = false;
  int32_t steerVehAngle_ = 0;
  uint32_t steerVehMs_ = 0;
  bool steerConflict_ = false;
  bool steerValid_ = false;
  int32_t steeringAngleDeciDeg_ = 0;
  uint32_t steerLatestMs_ = 0;
  int32_t steeringBaselineDeciDeg_ = 0;
  bool steeringBaselineValid_ = false;
  uint32_t steeringBaselineSpeedGen_ = 0;
  uint32_t steeringBaselineBrakeEpoch_ = 0;
  GearCode steeringBaselineGear_ = GearCode::Unknown;
  uint8_t steeringMode_ = 0;
  bool steeringArmed_ = false;

  // Scroll 0x3C2
  bool scrollSeen_ = false;
  uint32_t scrollMs_ = 0;
  int8_t scrollLeftVal_ = 0;
  int8_t scrollRightVal_ = 0;
  bool scrollLeftArmed_ = true;
  bool scrollRightArmed_ = true;
  bool scrollBrakeAuthorized_ = false;
  uint32_t scrollBrakeUsedCount_ = 0;
  PendingScrollTrigger pendingScrollTrigger_{};

  // Obstacle V13/V14
  bool obs255Seen_ = false;
  bool obs255DlcValid_ = false;
  Target obs255Gear_ = Target::Unknown;
  uint32_t obs255Ms_ = 0;
  uint32_t obs255Gen_ = 0;
  bool obs12bSeen_ = false;
  bool obs12bDlcValid_ = false;
  uint8_t obs12bTorqueDir_ = 0;
  uint32_t obs12bMs_ = 0;
  uint32_t obs12bGen_ = 0;
  uint32_t obsArrivalGen_ = 0;
  uint32_t obsBaselineGen_ = 0;
  bool obsV13ConsumedForPair_ = false;
  Target v13SuggestedGear_ = Target::Unknown;
  ObstacleState obsTriggerState_ = ObstacleState::Idle;
  BlockReason obsTriggerReject_ = BlockReason::None;

  // Obstacle V12
  uint16_t v12FrontSdi_[6]{};
  uint32_t v12FrontMs_ = 0;
  bool v12FrontSeen_ = false;
  uint16_t v12RearSdi_[6]{};
  uint32_t v12RearMs_ = 0;
  bool v12RearSeen_ = false;
  bool v12FaultFront_ = false;
  uint32_t v12FaultFrontMs_ = 0;
  bool v12FaultFrontSeen_ = false;
  bool v12FaultRear_ = false;
  uint32_t v12FaultRearMs_ = 0;
  bool v12FaultRearSeen_ = false;
  bool v12Sys389Ready_ = false;
  uint32_t v12Sys389Ms_ = 0;
  bool v12Sys389Seen_ = false;
  bool v12Park399Active_ = false;
  uint32_t v12Park399Ms_ = 0;
  bool v12Park399Seen_ = false;
  uint8_t v12RadarRaw_ = 0xFF;
  bool v12RadarValidFlag_ = false;
  uint32_t v12RadarMs_ = 0;
  bool v12RadarSeen_ = false;
  uint8_t v12FrontState_ = 0;
  uint8_t v12RearState_ = 0;
  uint8_t v12FrontValidCount_ = 0;
  uint8_t v12RearValidCount_ = 0;
  uint16_t v12FrontMinRaw_ = 0x1FF;
  uint16_t v12RearMinRaw_ = 0x1FF;
  bool v12FaultActive_ = false;
  Target v12SuggestedGear_ = Target::Unknown;
  GearCode v12LastFiredGear_ = GearCode::Unknown;
  Target v12LastFiredTarget_ = Target::Unknown;
  uint32_t v12LastFiredBrakeEpoch_ = 0;

  // Pending TX state
  uint8_t pendingProtocol_ = 0;
  bool pendingUsing229_ = false;
  Target pendingTarget_ = Target::Unknown;
  TriggerSource pendingSource_ = TriggerSource::None;
  uint32_t pendingStartMs_ = 0;
  uint32_t pendingLastTxMs_ = 0;
  uint8_t pendingTxAttempts_ = 0;
  uint8_t pendingRollingCounter_ = 0;
  bool pendingRollingCounterSet_ = false;

  // Outcome stats
  TriggerSource lastEvent_ = TriggerSource::None;
  Target lastAction_ = Target::Unknown;
  BlockReason lastBlockReason_ = BlockReason::None;
  uint32_t lastShiftCompletedMs_ = 0;
  uint32_t eventCount_ = 0;
  uint32_t blockedCount_ = 0;
  uint32_t requestCount_ = 0;
  uint32_t successCount_ = 0;
  uint32_t failureCount_ = 0;
  uint32_t timeoutCount_ = 0;
};

}  // namespace albert_gear
