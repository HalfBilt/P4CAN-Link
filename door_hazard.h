#pragma once
#include <Arduino.h>
#include <Preferences.h>
#include <string.h>

#ifndef P4_TLSSC_NR_PRIORITY_YIELD
#define P4_TLSSC_NR_PRIORITY_YIELD(nowMs) (false)
#endif

// ─────────────────────────────────────────────────────────────
// 任意门开门自动双闪
//
// 实车链路（和 0x3B3 无关，那条本车无效）：
//   门状态   0x102 / 0x103  d[0] 四个半字节，1 = 开，2 = 关
//            0x102：低 4 位左前，高 4 位左后；0x103：低 4 位右前，高 4 位右后
//   执行帧   0x3C2  MUX0（d[0] & 0x03 == 0），模拟顶灯双闪实体键：
//            d[0] bit3 上升沿 = 按下，下降沿 = 松开；bit2 是喇叭，发前必须清
//   闭环     0x3F5  d[0] bit4 = 双闪激活（亮/灭间隙都为 1，关闭后清 0）
//
// 为什么这次敢碰 0x3C2（它刚把换挡搞坏过）：
//   1) 单帧脉冲，不是周期重发 —— 一次开门最多两帧（按 + 松）；
//   2) 只在「刚收到原车 0x3C2 MUX0 后 45 ms 内」发，跟着原车周期走，
//      不额外占用总线时隙，也不让车机看到两帧时序打架；
//   3) 整帧照抄原车最新模板，只翻 d[0] 的 bit2/bit3 两个位，其余字节
//      逐字节相同 —— 陈旧模板覆盖新状态的风险被消掉；
//   4) 650 ms 冷却 + 0x3F5 bit4 闭环确认，最多重试 3 次；
//   5) 车主自己按双闪、或双闪本来就开着，立刻放弃所有权，绝不反抢。
//
// 点亮时长（2026-12-13 加，车主提议）
//   原来只有一条规则：全门关闭 400 ms 后立刻按一次关掉。路边放人下车时
//   关门太快，双闪一闪就灭，来不及提醒后车。现在多一个「最短点亮时长」：
//   · 0（默认）= 关门即灭，和旧行为完全一致；
//   · 5 / 10 / 30 秒 = 从自动点亮那一刻算，至少闪这么久，关门早了也继续；
//   · 一直闪 = 关门不熄，只有车主手动关 / 关总开关 / 10 分钟兜底才灭。
//   计时基准是 autoOnMs（我们按下双闪的那一刻），不是门沿 —— 门反复开合
//   不会把时间越攒越长。
// ─────────────────────────────────────────────────────────────

namespace doorhazard {

static constexpr uint16_t ID_DOOR_L     = 0x102u;
static constexpr uint16_t ID_DOOR_R     = 0x103u;
static constexpr uint16_t ID_SWITCH_L   = 0x3C2u;
static constexpr uint16_t ID_SWITCH_R   = 0x3C3u;
static constexpr uint16_t ID_FRONT_STAT = 0x3A1u;
static constexpr uint16_t ID_LIGHTING   = 0x3F5u;

static constexpr uint8_t DOOR_FL = 0x1u;
static constexpr uint8_t DOOR_FR = 0x2u;
static constexpr uint8_t DOOR_RL = 0x4u;
static constexpr uint8_t DOOR_RR = 0x8u;

static constexpr uint8_t D0_BIT_HORN  = 0x04u;   // 喇叭，发帧前清零
static constexpr uint8_t D0_BIT_HAZARD = 0x08u;  // 双闪键按下

static constexpr uint32_t TPL_MAX_AGE_MS        = 10000u;
static constexpr uint32_t WINDOW_MS             = 90u;    // 收到原车 MUX0 后的发送窗（覆盖 0x3C2 100 ms 周期）
static constexpr uint32_t RELEASE_MS            = 100u;   // 按下 → 松开（跨完整 100 ms 采样周期，提高 VCLEFT 识别率）
static constexpr uint32_t COOLDOWN_MS           = 650u;   // 一次翻转后的观察期
static constexpr uint32_t LIGHT_MAX_AGE_MS      = 600u;   // 0x3F5 状态有效期
static constexpr uint32_t OCC_MAX_AGE_MS        = 5000u;  // 座位占位状态有效期
static constexpr uint8_t  MAX_TRIES             = 3u;
static constexpr uint32_t WANT_TIMEOUT_MS       = 6000u;  // 等不到窗口就放弃（仅用于开灯）
static constexpr uint32_t USER_SUPPRESS_MS      = 4000u;  // 车主手动操作后静默
static constexpr uint32_t DOOR_SETTLE_MS        = 400u;   // 全门关闭确认
static constexpr uint32_t EMPTY_CLOSE_SETTLE_MS = 1200u;  // 全车无人+全门关闭兜底关双闪确认时长
static constexpr uint32_t ECHO_WINDOW_MS        = 40u;
// 我方按下后，车机可能把 bit3=1 保持得比回显窗更久（交换机状态反映）。
// 延长至 1000 ms，避免把车机回声误判成「车主在按」导致关门后不熄灯。
static constexpr uint32_t SELF_PRESS_GUARD_MS   = 1000u;
// 关门不自停修复（2026-12-12）：关灯不能再是「一次性意图」。双闪工作时
// 0x3C2 常被占用，关门那一刻未必有干净模板窗口，旧逻辑 6 秒超时就永久放弃
// 关灯，而关门沿不会再来 → 双闪一直亮。改为关灯意图锁存，持续在窗口内重试。
static constexpr uint32_t CLOSE_RETRY_MAX_MS = 120000u;  // 关灯最多重试 2 分钟
static constexpr uint32_t AUTO_ON_MAX_MS     = 300000u;  // 自动点亮兜底：5 分钟必熄
// 「一直闪」模式不因关门熄灭，但也不能真的永远亮着（忘记关就耗电 + 扰民），
// 给一个 10 分钟硬顶。
static constexpr uint32_t FOREVER_MAX_MS     = 600000u;

static constexpr uint8_t  CFG_VERSION = 2u;
static constexpr uint16_t HOLD_FOREVER = 0xFFFFu;   // holdSec 取这个值 = 一直闪
static constexpr uint16_t HOLD_MAX_SEC = 600u;      // 定时模式上限 10 分钟

struct Config {
  bool enabled = false;
  uint8_t doors = 0x0Fu;   // 默认四门
  // 最短点亮时长：0 = 关门即灭；2/5/10/30 = 至少闪 N 秒；HOLD_FOREVER = 一直闪
  // （N 秒是通用参数，接口接受 1..600，页面上给 2/5/10/30 四档）
  uint16_t holdSec = 0u;
};

struct Runtime {
  // 模板
  bool tplValid = false;
  uint32_t tplMs = 0;
  uint8_t tpl[8] = {};
  uint8_t tplDlc = 8;
  // 门
  bool doorOpen[4] = {false, false, false, false};  // FL / FR / RL / RR
  uint8_t openBits = 0;
  uint32_t doorMs = 0;
  uint32_t allClosedMs = 0;
  bool prevAnyOpen = false;
  // 灯光态
  bool lightOn = false;
  bool lightSeen = false;
  uint32_t lightMs = 0;
  // 状态机
  bool wantToggle = false;
  bool expectOn = false;
  uint32_t wantSinceMs = 0;
  uint8_t tries = 0;
  bool pulsePressed = false;   // 已发按下，等释放
  bool pulseIsClose = false;   // 这次脉冲是「关」而不是「开」
  uint32_t releaseAtMs = 0;
  uint32_t lastPulseMs = 0;
  bool autoOwned = false;
  bool closeLatch = false;        // 关门后待熄灭：持续重试，不因单次超时放弃
  bool manualHazardOwned = false; // 明确观测到车主在车内手动按双闪键开启
  uint32_t autoOnMs = 0;          // 自动点亮时刻，用于 5 分钟兜底熄灭
  uint32_t closeLatchMs = 0;      // 关灯意图起始时刻
  uint32_t lastDoorActivityMs = 0;// 最近一次开门时刻，用于全车无人兜底关闭
  uint32_t userSuppressUntil = 0;
  uint32_t selfPressUntil = 0;    // 我方按下窗口：窗内的 bit3=1 是回显，不是车主
  // 座位占位（0x3C2 主驾 / 0x3C3 副驾 / 0x3A1 driverPresent & 后排未系占位）
  uint8_t driverOccRaw = 0;       // 1=无人 2=有人
  uint32_t driverOccMs = 0;
  uint8_t passOccRaw = 0;         // 1=无人 2=有人
  uint32_t passOccMs = 0;
  bool driverPresent = false;
  uint32_t driverPresentMs = 0;
  bool rearOccupiedHint = false;
  uint32_t rearHintMs = 0;
  // 自发回环
  bool selfSent = false;
  uint32_t selfSentMs = 0;
  uint8_t selfData[8] = {};
  uint8_t selfDlc = 8;
  // 诊断
  uint32_t txOk = 0;
  uint32_t txFail = 0;
  uint32_t retries = 0;
  uint32_t skips = 0;       // 窗口/模板不满足
  uint32_t userBlocks = 0;  // 车主操作导致放弃
  uint32_t rx3C2 = 0;
  uint32_t rx3F5 = 0;
  uint32_t triggers = 0;
};

struct ScopedMux {
  portMUX_TYPE *mux;
  explicit ScopedMux(portMUX_TYPE *m) : mux(m) { portENTER_CRITICAL(mux); }
  ~ScopedMux() { portEXIT_CRITICAL(mux); }
};

}  // namespace doorhazard

static portMUX_TYPE doorHzMux = portMUX_INITIALIZER_UNLOCKED;
static doorhazard::Config doorHzCfg;
static doorhazard::Runtime doorHzRt;

static void doorHazardConfigLoad() {
  Preferences p;
  if (!p.begin("dhz", true)) return;
  uint8_t raw[4] = {};
  const size_t n2 = p.getBytes("cfg_v2", raw, sizeof(raw));
  size_t n = n2;
  if (n2 < 4u) {
    // 从 v1 迁移：老配置只有 enabled + doors，时长按「关门即灭」处理
    uint8_t old[2] = {};
    const size_t n1 = p.getBytes("cfg_v1", old, sizeof(old));
    if (n1 >= 2u) { raw[0] = old[0]; raw[1] = old[1]; raw[2] = 0u; raw[3] = 0u; n = 4u; }
    else n = 0u;
  }
  p.end();
  if (n < 4u) return;
  doorhazard::Config c;
  c.enabled = raw[0] != 0u;
  c.doors = raw[1] & 0x0Fu;
  uint16_t hold = (uint16_t)raw[2] | (uint16_t)((uint16_t)raw[3] << 8);
  if (hold != doorhazard::HOLD_FOREVER && hold > doorhazard::HOLD_MAX_SEC) hold = 0u;
  c.holdSec = hold;
  doorhazard::ScopedMux lock(&doorHzMux);
  doorHzCfg = c;
}

static bool doorHazardConfigSave(const doorhazard::Config &c) {
  uint8_t raw[4] = {(uint8_t)(c.enabled ? 1u : 0u), (uint8_t)(c.doors & 0x0Fu),
                    (uint8_t)(c.holdSec & 0xFFu), (uint8_t)((c.holdSec >> 8) & 0xFFu)};
  Preferences p;
  if (!p.begin("dhz", false)) return false;
  const size_t written = p.putBytes("cfg_v2", raw, sizeof(raw));
  p.end();
  if (written != sizeof(raw)) return false;
  doorhazard::ScopedMux lock(&doorHzMux);
  doorHzCfg = c;
  return true;
}

static void doorHazardCleanupOnDisable(uint32_t now) {
  doorhazard::ScopedMux lock(&doorHzMux);
  // 关功能时把未完成的脉冲收干净，绝不留一个按下的 bit3 在总线上。
  // 但如果灯是我们点亮、现在仍亮着，就留一个一次性关灯意图，让 tick
  // 继续跑完这一次熄灭脉冲（一直闪模式下尤其需要）。
  doorHzRt.wantToggle = false;
  doorHzRt.pulsePressed = false;
  doorHzRt.tries = 0u;
  if (doorHzRt.autoOwned && doorHzRt.lightSeen && doorHzRt.lightOn) {
    doorHzRt.closeLatch = true;
    doorHzRt.closeLatchMs = now;
    doorHzRt.wantToggle = true;
    doorHzRt.expectOn = false;
    doorHzRt.wantSinceMs = now;
  } else {
    doorHzRt.autoOwned = false;
    doorHzRt.closeLatch = false;
    doorHzRt.autoOnMs = 0u;
  }
}

static bool doorHazardApplyEnabled(bool on) {
  doorhazard::Config next;
  {
    doorhazard::ScopedMux lock(&doorHzMux);
    next = doorHzCfg;
  }
  next.enabled = on;
  if (!doorHazardConfigSave(next)) return false;
  if (!on) doorHazardCleanupOnDisable((uint32_t)millis());
  return true;
}

// 单个半字节：1 = 开，2 = 关，其它（SNA / 未知）保持原状态不覆盖。
static inline bool doorHazardNibble(uint8_t nib, bool &out) {
  if (nib == 1u) { out = true; return true; }
  if (nib == 2u) { out = false; return true; }
  return false;
}

static inline uint8_t doorHazardBits(const bool *open) {
  uint8_t bits = 0u;
  if (open[0]) bits |= doorhazard::DOOR_FL;
  if (open[1]) bits |= doorhazard::DOOR_FR;
  if (open[2]) bits |= doorhazard::DOOR_RL;
  if (open[3]) bits |= doorhazard::DOOR_RR;
  return bits;
}

static inline bool doorHazardBusOk() {
  return !activeProfileIsYl() && !canTxAdministrativeHold && !canUsbPassive() &&
         p4CanAllRunning();
}

// ── 点亮时长 ─────────────────────────────────────────────────
static inline bool doorHazardForever() {
  return doorHzCfg.holdSec == doorhazard::HOLD_FOREVER;
}
// 最短点亮毫秒数。「一直闪」用 10 分钟硬顶，等价于「等到兜底才灭」。
static inline uint32_t doorHazardHoldMs() {
  return doorHazardForever() ? doorhazard::FOREVER_MAX_MS
                             : (uint32_t)doorHzCfg.holdSec * 1000u;
}
// 从自动点亮那一刻（autoOnMs）起，闪够最短时长了没？
// 没认领过灯（车主自己开的不算我们的）→ 视为已满足，保持旧行为。
static inline bool doorHazardHoldSatisfied(uint32_t now) {
  auto &rt = doorHzRt;
  if (!rt.autoOwned || rt.autoOnMs == 0u) return true;
  return (uint32_t)(now - rt.autoOnMs) >= doorHazardHoldMs();
}

// 供 comfort_runtime.h 在回显 0x3C2 安全带时让路，避免打架覆盖双闪脉冲或回显旧 bit3=1。
static inline bool doorHazardBusyWith3C2(uint32_t now) {
  doorhazard::ScopedMux lock(&doorHzMux);
  const auto &rt = doorHzRt;
  return rt.pulsePressed || rt.wantToggle || (int32_t)(rt.selfPressUntil - now) > 0;
}
#define P4_COMFORT_HAZARD_BUSY_3C2(nowMs) doorHazardBusyWith3C2(nowMs)

static inline bool doorHazardAllSeatsEmptyLocked(const doorhazard::Runtime &rt, uint32_t now) {
  const bool drvOccFresh = rt.driverOccMs != 0u && (uint32_t)(now - rt.driverOccMs) <= doorhazard::OCC_MAX_AGE_MS;
  const bool drvPreFresh = rt.driverPresentMs != 0u && (uint32_t)(now - rt.driverPresentMs) <= doorhazard::OCC_MAX_AGE_MS;
  const bool passFresh = rt.passOccMs != 0u && (uint32_t)(now - rt.passOccMs) <= doorhazard::OCC_MAX_AGE_MS;
  const bool rearFresh = rt.rearHintMs != 0u && (uint32_t)(now - rt.rearHintMs) <= doorhazard::OCC_MAX_AGE_MS;
  if (!drvOccFresh && !drvPreFresh) return false;
  const bool driverEmpty = (drvOccFresh && rt.driverOccRaw == 1u) || (drvPreFresh && !rt.driverPresent);
  if (!driverEmpty) return false;
  if (drvOccFresh && rt.driverOccRaw == 2u) return false;
  if (passFresh && rt.passOccRaw == 2u) return false;
  if (rearFresh && rt.rearOccupiedHint) return false;
  return true;
}

// 供 tlssc_norestart.h 读取：四门全闭且 0x3A1/0x3C2/0x3C3 确认座舱无人时返回 true，避免 P 挡保活阻止车辆休眠
static bool doorHazardCabinIdleForSleep(uint32_t now) {
  doorhazard::ScopedMux lock(&doorHzMux);
  const auto &rt = doorHzRt;
  const bool doorsKnownClosed = (rt.doorMs != 0u) && (rt.openBits == 0u);
  return doorsKnownClosed && doorHazardAllSeatsEmptyLocked(rt, now);
}

// 发一帧 0x3C2 MUX0：press=true 置 bit3，press=false 清 bit3；bit2 一律清零。
static bool doorHazardSendPulse(uint32_t now, bool press) {
#ifdef P4_TLSSC_NR_PRIORITY_YIELD
  // 仅在 0x331 实际占锁瞬间让行，不再被驻车 20Hz 提前 12ms 预让路窗截断按键脉冲
  if (__atomic_load_n(&tlssNrPriorityActive, __ATOMIC_ACQUIRE)) return false;
#endif
  if (!doorHazardBusOk()) return false;

  CanFrame out = {};
  {
    doorhazard::ScopedMux lock(&doorHzMux);
    auto &rt = doorHzRt;
    if (!rt.tplValid || (uint32_t)(now - rt.tplMs) > doorhazard::TPL_MAX_AGE_MS) {
      rt.skips++;
      return false;
    }
    out.bus = P4_BODY;
    out.can_id = doorhazard::ID_SWITCH_L;
    out.can_dlc = rt.tplDlc;
    memcpy(out.data, rt.tpl, sizeof(out.data));
  }
  out.data[0] &= (uint8_t)~doorhazard::D0_BIT_HORN;
  if (press) out.data[0] |= doorhazard::D0_BIT_HAZARD;
  else       out.data[0] &= (uint8_t)~doorhazard::D0_BIT_HAZARD;

  bool barrierTaken = false;
  if (canTxBarrierMutex != nullptr) {
    if (xSemaphoreTake(canTxBarrierMutex, 0) != pdTRUE) {
      doorhazard::ScopedMux lock(&doorHzMux);
      doorHzRt.skips++;
      return false;
    }
    barrierTaken = true;
  }
  const esp_err_t res = p4CanSendFrame(&out);
  if (barrierTaken) {
    xSemaphoreGive(canTxBarrierMutex);
  }
  if (res != ESP_OK) {
    doorhazard::ScopedMux lock(&doorHzMux);
    doorHzRt.txFail++;
    return false;
  }
  {
    doorhazard::ScopedMux lock(&doorHzMux);
    auto &rt = doorHzRt;
    rt.txOk++;
    rt.selfSent = true;
    rt.selfSentMs = now ? now : 1u;
    rt.selfDlc = out.can_dlc;
    memcpy(rt.selfData, out.data, out.can_dlc);
    if (press) {
      rt.selfPressUntil = rt.selfSentMs + doorhazard::SELF_PRESS_GUARD_MS;
    }
  }
  return true;
}

// 接收分发。bus 只认 P4_BODY。
static void doorHazardObserve(uint8_t bus, uint16_t id, const uint8_t *d, uint8_t dlc,
                              uint32_t nowMs) {
  if (bus != P4_BODY || d == nullptr || dlc > 8u) return;
  if (id != doorhazard::ID_DOOR_L && id != doorhazard::ID_DOOR_R &&
      id != doorhazard::ID_LIGHTING && id != doorhazard::ID_SWITCH_L &&
      id != doorhazard::ID_SWITCH_R && id != doorhazard::ID_FRONT_STAT) {
    return;
  }
  const uint32_t now = nowMs ? nowMs : 1u;
  doorhazard::ScopedMux lock(&doorHzMux);
  auto &rt = doorHzRt;

  if (id == doorhazard::ID_DOOR_L || id == doorhazard::ID_DOOR_R) {
    if (dlc < 1u) return;
    const uint8_t lo = (uint8_t)(d[0] & 0x0Fu);
    const uint8_t hi = (uint8_t)((d[0] >> 4) & 0x0Fu);
    // 0x102 管左前/左后（索引 0/2），0x103 管右前/右后（索引 1/3）
    const uint8_t frontIdx = (id == doorhazard::ID_DOOR_L) ? 0u : 1u;
    const bool a = doorHazardNibble(lo, rt.doorOpen[frontIdx]);
    const bool b = doorHazardNibble(hi, rt.doorOpen[frontIdx + 2u]);
    if (!a && !b) return;   // 整帧都是 SNA/未知：什么都不动
    rt.openBits = doorHazardBits(rt.doorOpen);
    rt.doorMs = now;
    if (rt.openBits == 0u) {
      if (rt.allClosedMs == 0u) rt.allClosedMs = now;
    } else {
      rt.allClosedMs = 0u;
      rt.lastDoorActivityMs = now;
    }
    return;
  }

  if (id == doorhazard::ID_LIGHTING) {
    rt.rx3F5++;
    if (dlc >= 1u) {
      rt.lightOn = (d[0] & 0x10u) != 0u;
      rt.lightSeen = true;
      rt.lightMs = now;
      if (!rt.lightOn) { rt.manualHazardOwned = false; }
    }
    return;
  }

  if (id == doorhazard::ID_SWITCH_R) {
    if (dlc >= 6u) {
      rt.passOccRaw = (uint8_t)((d[5] >> 2) & 0x03u);  // frontOccupancySwitch: 1=无人 2=有人
      rt.passOccMs = now;
    }
    return;
  }

  if (id == doorhazard::ID_FRONT_STAT) {
    if (dlc == 8u) {
      rt.driverPresent = (d[0] & 0x80u) != 0u;
      rt.driverPresentMs = now;
      rt.rearOccupiedHint = (((d[4] >> 4) & 0x03u) == 1u) ||
                            (((d[4] >> 6) & 0x03u) == 1u) ||
                            ((d[5] & 0x03u) == 1u);
      rt.rearHintMs = now;
    }
    return;
  }

  if (id == doorhazard::ID_SWITCH_L) {
    if ((d[0] & 0x03u) != 0u) return;   // 只认 MUX0
    rt.rx3C2++;
    if (dlc >= 7u) {
      rt.driverOccRaw = (uint8_t)((d[6] >> 2) & 0x03u);  // frontOccupancySwitch: 1=无人 2=有人
      rt.driverOccMs = now;
    }
    // 自发回环：刚发的那帧原样回来，不算原车帧，也不算「车主在按」。
    const bool echo = rt.selfSent && rt.selfSentMs != 0u &&
                      (uint32_t)(now - rt.selfSentMs) <= doorhazard::ECHO_WINDOW_MS &&
                      dlc == rt.selfDlc && memcmp(d, rt.selfData, dlc) == 0;
    if (echo) {
      rt.selfSent = false;   // 一次发送只抵一次回显
      return;
    }
    // 干净模板：无喇叭、无双闪按下。否则宁可不用这一帧。
    if ((d[0] & doorhazard::D0_BIT_HORN) == 0u &&
        (d[0] & doorhazard::D0_BIT_HAZARD) == 0u) {
      rt.tplValid = true;
      rt.tplMs = now;
      rt.tplDlc = dlc;
      memcpy(rt.tpl, d, sizeof(rt.tpl));
    }
    // 车主自己在按双闪（bit3 为 1 且不在我方保护窗内）→ 让位并标记为车主手动。
    // 若此时全车无人且车门全关，不可能有人在车内按顶灯按钮，忽略残留回声不误撤销关灯。
    if ((d[0] & doorhazard::D0_BIT_HAZARD) != 0u) {
      if ((int32_t)(rt.selfPressUntil - now) > 0) return;
      if (rt.openBits == 0u && doorHazardAllSeatsEmptyLocked(rt, now)) return;
      rt.userSuppressUntil = now + doorhazard::USER_SUPPRESS_MS;
      rt.manualHazardOwned = true;
      rt.autoOwned = false;
      rt.closeLatch = false;   // 车主接管，撤销我们的待熄灭意图
      rt.autoOnMs = 0;
      rt.wantToggle = false;
      rt.userBlocks++;
    }
    return;
  }
}

// 25 ms 一次的状态机 + 脉冲执行。now 用 millis()。
static void doorHazardTick(uint32_t now) {
  bool needRelease = false;
  {
    doorhazard::ScopedMux lock(&doorHzMux);
    auto &rt = doorHzRt;
    if (!doorHzCfg.enabled) {
      // 功能已关：只允许「把我们自己点亮的双闪熄掉」这一件事继续跑完，
      // 否则关了开关灯还亮着，只能等兜底超时。
      if (!(rt.autoOwned && rt.closeLatch)) {
        if (rt.pulsePressed) rt.pulsePressed = false;
        rt.prevAnyOpen = (rt.openBits & doorHzCfg.doors) != 0u;
        return;
      }
    }
    needRelease = rt.pulsePressed && (int32_t)(now - rt.releaseAtMs) >= 0;
  }
  if (!doorHazardBusOk()) {
    doorhazard::ScopedMux lock(&doorHzMux);
    if (doorHzRt.pulsePressed) doorHzRt.pulsePressed = false;
    return;
  }

  // 1) 释放帧到点就发（锁外发帧，避免持自旋锁进 FreeRTOS mutex）
  if (needRelease && doorHazardSendPulse(now, false)) {
    doorhazard::ScopedMux lock(&doorHzMux);
    auto &rt = doorHzRt;
    rt.pulsePressed = false;
    rt.lastPulseMs = now;
    // 注意：绝不能在发完释放帧时提前清掉 autoOwned / closeLatch！
    // 若本次 0x3C2 脉冲被车机漏接，必须保持 closeLatch 有效，等下方 0x3F5
    // 闭环确认 lightOn == false 后才交还所有权，否则关门后双闪会一直亮着。
    if (rt.pulseIsClose) {
      rt.pulseIsClose = false;
    }
  }

  // 2) 门状态触发 + 3) 翻转脉冲前置判断
  bool logClosed = false;
  uint32_t logClosedMs = 0u;
  bool logHold = false;
  uint16_t logHoldSec = 0u;
  bool logAutoTimeout = false;
  bool needPress = false;
  {
    doorhazard::ScopedMux lock(&doorHzMux);
    auto &rt = doorHzRt;
    const bool anyOpen = (rt.openBits & doorHzCfg.doors) != 0u;
    const bool lightFresh = rt.lightSeen &&
                            (uint32_t)(now - rt.lightMs) <= doorhazard::LIGHT_MAX_AGE_MS;
    // 全门关闭的计时必须**电平维护**且早于下面的熄灭判定：
    // 关门那一帧 allClosedMs 才被置成 now，若等「稳定 400 ms」成立再进入
    // 门沿分支，就永远等不到（详见下方熄灭判定的注释）。
    if (anyOpen) rt.allClosedMs = 0u;
    else if (rt.allClosedMs == 0u) rt.allClosedMs = now;

    if (doorHzCfg.enabled && anyOpen && !rt.prevAnyOpen) {
      rt.triggers++;
      rt.wantToggle = false;   // 新的开门事件覆盖掉尚未执行的关闭意图
      if (!lightFresh) {
        // 不知道双闪现在什么状态就不按 —— 盲按可能把车主已经开着的双闪关掉。
        rt.skips++;
        rt.autoOwned = false;
        rt.closeLatch = false;
      } else if (rt.lightOn) {
        // 开门前就开着：车主自己开的（autoOwned=false）不认领；本功能开的
        // （autoOwned=true）保留所有权并清掉之前的关灯锁存，确保再次关门时能重新触发熄灭。
        if (rt.autoOwned) {
          rt.closeLatch = false;
          rt.tries = 0u;
        }
      } else if (!rt.autoOwned) {
        rt.autoOwned = true;
        rt.autoOnMs = now;         // 记录自动点亮时刻，供 5 分钟兜底
        rt.closeLatch = false;
        rt.wantToggle = true;
        rt.expectOn = true;
        rt.wantSinceMs = now;
        rt.tries = 0;
      } else {
        // 我们开过的双闪已经被车主关掉了：尊重车主，清所有权，不再反抢。
        rt.autoOwned = false;
        rt.closeLatch = false;
      }
    }
    // 关门自停：**电平触发**，明确不依赖门沿。
    const bool allEmpty = doorHazardAllSeatsEmptyLocked(rt, now);
    const bool recentDoorSession = rt.lastDoorActivityMs != 0u &&
        (uint32_t)(now - rt.lastDoorActivityMs) <= doorhazard::AUTO_ON_MAX_MS;
    // 规则 A：我方自动点亮的双闪在全门关闭 + 满足最短时长后熄灭
    const bool normalCloseDue = !anyOpen && rt.autoOwned && !rt.closeLatch &&
        rt.allClosedMs != 0u &&
        (uint32_t)(now - rt.allClosedMs) >= doorhazard::DOOR_SETTLE_MS &&
        doorHazardHoldSatisfied(now);
    // 规则 B（全车无人兜底）：车上全空 + 四门全关 >= 1.2s + 非手动按按钮开启 + 近期开过门 + 双闪仍亮 -> 强制闭环关双闪
    const bool emptyFallbackDue = doorHzCfg.enabled && !doorHazardForever() &&
        !anyOpen && allEmpty && !rt.manualHazardOwned && !rt.closeLatch &&
        recentDoorSession && lightFresh && rt.lightOn &&
        rt.allClosedMs != 0u &&
        (uint32_t)(now - rt.allClosedMs) >= doorhazard::EMPTY_CLOSE_SETTLE_MS &&
        doorHazardHoldSatisfied(now);
    if (normalCloseDue || emptyFallbackDue) {
      rt.autoOwned = true;
      rt.closeLatch = true;
      rt.closeLatchMs = now;
      rt.wantToggle = true;
      rt.expectOn = false;
      rt.wantSinceMs = now;
      rt.tries = 0u;
      logClosed = true;
      logClosedMs = (uint32_t)(now - rt.allClosedMs);
    }

    // 定时到点即关：选了 N 秒就该在 N 秒后灭，**不看门开没开**。
    if (!doorHazardForever() && doorHzCfg.holdSec > 0u && rt.autoOwned &&
        rt.autoOnMs != 0u && !rt.closeLatch &&
        (uint32_t)(now - rt.autoOnMs) >= doorHazardHoldMs()) {
      rt.closeLatch = true;
      rt.closeLatchMs = now;
      rt.wantToggle = true;
      rt.expectOn = false;
      rt.wantSinceMs = now;
      rt.tries = 0u;
      logHold = true;
      logHoldSec = doorHzCfg.holdSec;
    }

    // 兜底：自动点亮超时仍未熄灭，无条件置关灯锁存，避免双闪长时间亮着耗电/扰民。
    const uint32_t autoMax = doorHazardForever()
        ? doorhazard::FOREVER_MAX_MS
        : doorhazard::AUTO_ON_MAX_MS;
    if (rt.autoOwned && rt.autoOnMs != 0u &&
        (uint32_t)(now - rt.autoOnMs) >= autoMax && !rt.closeLatch) {
      rt.closeLatch = true;
      rt.closeLatchMs = now;
      rt.wantToggle = true;
      rt.expectOn = false;
      rt.wantSinceMs = now;
      rt.tries = 0;
      logAutoTimeout = true;
    }
    rt.prevAnyOpen = anyOpen;

    // 3) 执行翻转脉冲：只在原车 0x3C2 MUX0 到达后的窗口内发
    if (rt.wantToggle && !rt.pulsePressed) {
      if ((int32_t)(rt.userSuppressUntil - now) > 0) {
        rt.wantToggle = false;
        rt.skips++;
      } else if ((uint32_t)(now - rt.lastPulseMs) >= doorhazard::COOLDOWN_MS) {
        if (lightFresh && (int32_t)(now - rt.lastPulseMs) >= (int32_t)doorhazard::COOLDOWN_MS &&
            rt.lightOn == rt.expectOn) {
          rt.wantToggle = false;
          rt.tries = 0u;
          if (!rt.expectOn) {
            rt.closeLatch = false;
            rt.autoOwned = false;
            rt.autoOnMs = 0;
          }
        } else if (rt.tries >= doorhazard::MAX_TRIES) {
          if (rt.closeLatch) {
            rt.tries = 0u;
            rt.wantSinceMs = now;   // 重新计时，配合 closeLatchMs 的总上限
          } else {
            rt.wantToggle = false;
            rt.tries = 0u;
          }
        } else {
          const uint32_t attemptLimit = rt.closeLatch
              ? doorhazard::CLOSE_RETRY_MAX_MS : doorhazard::WANT_TIMEOUT_MS;
          const uint32_t since = rt.closeLatch ? rt.closeLatchMs : rt.wantSinceMs;
          if ((uint32_t)(now - since) > attemptLimit) {
            rt.wantToggle = false;
            rt.tries = 0u;
            rt.closeLatch = false;
            rt.autoOwned = false;
            rt.autoOnMs = 0;
          } else if (!rt.tplValid || (uint32_t)(now - rt.tplMs) > doorhazard::TPL_MAX_AGE_MS ||
                     (uint32_t)(now - rt.tplMs) > doorhazard::WINDOW_MS) {
            rt.skips++;
          } else {
            needPress = true;
          }
        }
      }
    }
  }

  if (logClosed) {
    P4CAN_SERIAL_PRINTF("[DHZ] doors closed %lu ms -> close latch\n",
                        (unsigned long)logClosedMs);
  }
  if (logHold) {
    P4CAN_SERIAL_PRINTF("[DHZ] hold %u s elapsed -> close latch\n",
                        (unsigned)logHoldSec);
  }
  if (logAutoTimeout) {
    P4CAN_SERIAL_PRINTLN("[DHZ] auto-on timeout -> force close latch");
  }

  if (needPress && doorHazardSendPulse(now, true)) {
    doorhazard::ScopedMux lock(&doorHzMux);
    auto &rt = doorHzRt;
    rt.pulsePressed = true;
    rt.pulseIsClose = !rt.expectOn;
    rt.releaseAtMs = now + doorhazard::RELEASE_MS;
    rt.tries++;
    if (rt.tries > 1u) rt.retries++;
    // 冷却从释放算起（释放分支会重写 lastPulseMs），这里只防重复触发
    rt.lastPulseMs = now;
  }
}

// ── 页面 API ─────────────────────────────────────────────────
static String doorHazardStatsJson() {
  doorhazard::Config cfg;
  doorhazard::Runtime rt;
  {
    doorhazard::ScopedMux lock(&doorHzMux);
    cfg = doorHzCfg;
    rt = doorHzRt;
  }
  const bool forever = cfg.holdSec == doorhazard::HOLD_FOREVER;
  const uint32_t nowMs = (uint32_t)millis();
  String j;
  j.reserve(420);
  j += "{\"ok\":true,\"enabled\":";
  j += cfg.enabled ? "true" : "false";
  j += ",\"doors\":"; j += String((unsigned)cfg.doors);
  j += ",\"holdSec\":"; j += String((unsigned)cfg.holdSec);
  j += ",\"holdForever\":"; j += forever ? "true" : "false";
  {
    uint32_t holdRemain = 0u;
    if (rt.autoOwned && rt.autoOnMs != 0u) {
      const uint32_t h = forever ? doorhazard::FOREVER_MAX_MS : (uint32_t)cfg.holdSec * 1000u;
      const uint32_t age = (uint32_t)(nowMs - rt.autoOnMs);
      holdRemain = age < h ? h - age : 0u;
    }
    j += ",\"holdRemainMs\":"; j += String((unsigned long)holdRemain);
  }
  j += ",\"openBits\":"; j += String((unsigned)rt.openBits);
  j += ",\"anyOpen\":";
  j += ((rt.openBits & cfg.doors) != 0u) ? "true" : "false";
  j += ",\"hazardOn\":";
  j += rt.lightOn ? "true" : "false";
  j += ",\"lightFresh\":";
  j += (rt.lightSeen && (uint32_t)(nowMs - rt.lightMs) <= doorhazard::LIGHT_MAX_AGE_MS)
           ? "true" : "false";
  j += ",\"owned\":";
  j += rt.autoOwned ? "true" : "false";
  j += ",\"closeLatch\":"; j += rt.closeLatch ? "true" : "false";
  j += ",\"autoOnAgeMs\":";
  j += String((unsigned long)(rt.autoOnMs ? (nowMs - rt.autoOnMs) : 0u));
  j += ",\"tplSeen\":"; j += rt.tplValid ? "true" : "false";
  j += ",\"tplAgeMs\":"; j += String((unsigned long)(rt.tplValid ? (nowMs - rt.tplMs) : 0u));
  j += ",\"want\":"; j += rt.wantToggle ? "true" : "false";
  j += ",\"expectOn\":"; j += rt.expectOn ? "true" : "false";
  j += ",\"tries\":"; j += String((unsigned)rt.tries);
  j += ",\"txOk\":"; j += String((unsigned long)rt.txOk);
  j += ",\"txFail\":"; j += String((unsigned long)rt.txFail);
  j += ",\"retries\":"; j += String((unsigned long)rt.retries);
  j += ",\"skips\":"; j += String((unsigned long)rt.skips);
  j += ",\"userBlocks\":"; j += String((unsigned long)rt.userBlocks);
  j += ",\"triggers\":"; j += String((unsigned long)rt.triggers);
  j += ",\"rx3C2\":"; j += String((unsigned long)rt.rx3C2);
  j += ",\"rx3F5\":"; j += String((unsigned long)rt.rx3F5);
  j += "}";
  return j;
}

static void httpDoorHazardStats() {
  server.send(200, "application/json", doorHazardStatsJson());
}

static void httpDoorHazardUpdate() {
  if (!server.hasArg("enabled") && !server.hasArg("doors") && !server.hasArg("hold")) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"bad-argument\"}");
    return;
  }
  doorhazard::Config next;
  {
    doorhazard::ScopedMux lock(&doorHzMux);
    next = doorHzCfg;
  }
  if (server.hasArg("enabled")) {
    const String v = server.arg("enabled");
    if (v == "1" || v.equalsIgnoreCase("true")) next.enabled = true;
    else if (v == "0" || v.equalsIgnoreCase("false") || v.length() == 0) next.enabled = false;
    else { server.send(400, "application/json", "{\"ok\":false,\"error\":\"bad-enabled\"}"); return; }
  }
  if (server.hasArg("doors")) {
    const uint32_t m = (uint32_t)strtoul(server.arg("doors").c_str(), nullptr, 0);
    if (m > 0x0Fu) { server.send(400, "application/json", "{\"ok\":false,\"error\":\"bad-doors\"}"); return; }
    next.doors = (uint8_t)m;
  }
  if (server.hasArg("hold")) {
    // 允许 0（关门即灭）/ 1..600（秒）/ forever（一直闪）
    const String raw = server.arg("hold");
    uint16_t hold = 0u;
    if (raw.equalsIgnoreCase("forever") || raw == "-1" || raw == "65535") {
      hold = doorhazard::HOLD_FOREVER;
    } else {
      const long v = (long)strtol(raw.c_str(), nullptr, 0);
      if (v < 0 || v > (long)doorhazard::HOLD_MAX_SEC) {
        server.send(400, "application/json", "{\"ok\":false,\"error\":\"bad-hold\"}");
        return;
      }
      hold = (uint16_t)v;
    }
    next.holdSec = hold;
  }
  if (!doorHazardConfigSave(next)) {
    server.send(400, "application/json", "{\"ok\":false,\"error\":\"save-failed\"}");
    return;
  }
  if (!next.enabled) {
    doorHazardCleanupOnDisable((uint32_t)millis());
  }
  server.send(200, "application/json", doorHazardStatsJson());
}
