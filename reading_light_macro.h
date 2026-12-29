#pragma once
// ═══════════════════════════════════════════════════════════════════════════
// P4CAN Link 左右阅读灯自定义快捷键（Reading Light Macros）
//
// 实车抓包验证（2022 Model Y · BODY 总线 0x03E2 · DLC 7 · 事件驱动）：
//   - 左阅读灯物理按键（瞬时脉冲）：d[1] bit 6 (0x40)，按下 0->1、松手 1->0
//   - 右阅读灯物理按键（瞬时脉冲）：d[1] bit 7 (0x80)，按下 0->1、松手 1->0
//   - 仅监听物理触控按键上升沿，不监听灯具状态位（d[0] bit6 / d[1] bit0），
//     免疫开门亮顶灯与灭灯 ~550 ms 渐暗延迟。
//
// 安全与架构：
//   1) readingLightObserve() 运行在 CAN RX 路径，仅做轻量上升沿防抖与计数（零阻塞、零 NVS）；
//   2) readingLightMacroService() 运行在 Core 1 p4WebServicesTask（10 ms 周期），负责
//      静默结算与动作派发（支持 NVS 持久化操作而不阻塞 CAN 任务）；
//   3) 若同侧未绑定更高连击次数，达到目标次数时 0 ms 立即触发；若同侧同时绑定了更高次数
//      （例如 2 次与 3 次共存），自动等待 600 ms 静默窗确认后再执行；
//   4) P 挡车身/座椅类动作自动复用 bodyQuickTrigger() / seatRecallStart() / seatMassageStart()
//      的既有安全门控，非 P 挡或行车中自动拦截。
// ═══════════════════════════════════════════════════════════════════════════

#include <Arduino.h>
#include <Preferences.h>
#include <string.h>

namespace rlmacro {

static constexpr uint16_t ID_MAP_LIGHT   = 0x3E2u;
static constexpr uint8_t  MASK_LEFT_BTN  = 0x40u;  // d[1] bit 6
static constexpr uint8_t  MASK_RIGHT_BTN = 0x80u;  // d[1] bit 7

static constexpr uint8_t  SIDE_LEFT  = 0u;
static constexpr uint8_t  SIDE_RIGHT = 1u;
static constexpr uint8_t  SIDE_COUNT = 2u;

static constexpr uint8_t  TAP_MIN    = 2u;
static constexpr uint8_t  TAP_MAX    = 4u;
static constexpr uint8_t  SLOT_COUNT = 3u;  // 0->2击, 1->3击, 2->4击

static constexpr uint32_t DEBOUNCE_MS    = 150u;
static constexpr uint32_t COOLDOWN_MS    = 1500u;
static constexpr uint32_t SETTLE_MS      = 600u;
static constexpr uint16_t GAP_MIN_MS     = 400u;
static constexpr uint16_t GAP_MAX_MS     = 2000u;
static constexpr uint16_t GAP_DEFAULT_MS = 900u;

static constexpr const char *NVS_NS = "rlmacro";

enum Action : uint8_t {
  ACT_NONE                = 0u,
  ACT_PREHEAT_TOGGLE      = 1u,   // 启停电池预热
  ACT_AP_NAG_TOGGLE       = 2u,   // 启停免接管
  ACT_CONT_AP_TOGGLE      = 3u,   // 启停连续 AP
  ACT_AUTO_BLINK_TOGGLE   = 4u,   // 启停 NOA 自动打灯
  ACT_STROBE_TOGGLE       = 5u,   // 启停远光爆闪 (0x249)
  ACT_REAR_FOG_20         = 6u,   // 触发后雾灯 20 闪
  ACT_DOOR_HAZARD_TOGGLE  = 7u,   // 启停开门自动双闪
  ACT_GLOVEBOX_OPEN       = 8u,   // 打开手套箱 (仅 P 挡)
  ACT_TRUNK_TOGGLE        = 9u,   // 开/关后备箱 (仅 P 挡)
  ACT_FRUNK_OPEN          = 10u,  // 打开前备箱 (仅 P 挡)
  ACT_MIRROR_FOLD         = 11u,  // 折叠后视镜 (仅 P 挡)
  ACT_MIRROR_UNFOLD       = 12u,  // 展开后视镜 (仅 P 挡)
  ACT_DRV_MASSAGE_TOGGLE  = 13u,  // 启停主驾腰托按摩 (仅 P 挡)
  ACT_PASS_MASSAGE_TOGGLE = 14u,  // 启停副驾腰托按摩 (仅 P 挡)
  ACT_PASS_SEAT_OCC       = 15u,  // 副驾座椅归位·有人位 (仅 P 挡)
  ACT_PASS_SEAT_UNOCC     = 16u,  // 副驾座椅归位·无人位 (仅 P 挡)
  ACT_MAX                 = 16u
};

static inline bool isValidAction(uint8_t act) {
  return act <= ACT_MAX;
}

static inline uint16_t clampGapMs(int32_t v) {
  if (v < (int32_t)GAP_MIN_MS) return GAP_MIN_MS;
  if (v > (int32_t)GAP_MAX_MS) return GAP_MAX_MS;
  return (uint16_t)v;
}

static inline const char *actionCode(uint8_t act) {
  switch (act) {
    case ACT_NONE:                return "none";
    case ACT_PREHEAT_TOGGLE:      return "preheat_toggle";
    case ACT_AP_NAG_TOGGLE:       return "ap_nag_toggle";
    case ACT_CONT_AP_TOGGLE:      return "cont_ap_toggle";
    case ACT_AUTO_BLINK_TOGGLE:   return "auto_blink_toggle";
    case ACT_STROBE_TOGGLE:       return "strobe_toggle";
    case ACT_REAR_FOG_20:         return "rear_fog_20";
    case ACT_DOOR_HAZARD_TOGGLE:  return "door_hazard_toggle";
    case ACT_GLOVEBOX_OPEN:       return "glovebox_open";
    case ACT_TRUNK_TOGGLE:        return "trunk_toggle";
    case ACT_FRUNK_OPEN:          return "frunk_open";
    case ACT_MIRROR_FOLD:         return "mirror_fold";
    case ACT_MIRROR_UNFOLD:       return "mirror_unfold";
    case ACT_DRV_MASSAGE_TOGGLE:  return "drv_massage_toggle";
    case ACT_PASS_MASSAGE_TOGGLE: return "pass_massage_toggle";
    case ACT_PASS_SEAT_OCC:       return "pass_seat_occ";
    case ACT_PASS_SEAT_UNOCC:     return "pass_seat_unocc";
    default:                      return "none";
  }
}

struct Config {
  bool     enabled  = false;
  uint16_t maxGapMs = GAP_DEFAULT_MS;
  uint8_t  map[SIDE_COUNT][SLOT_COUNT] = {{0, 0, 0}, {0, 0, 0}};
};

struct SideState {
  bool     inited        = false;
  bool     prevPressed   = false;
  uint8_t  tapCount      = 0u;
  uint32_t lastTapMs     = 0u;
  uint32_t cooldownEndMs = 0u;
  bool     pending       = false;
  uint8_t  pendingTaps   = 0u;
  uint8_t  pendingAction = ACT_NONE;
};

struct Runtime {
  SideState side[SIDE_COUNT];
  uint32_t  rxFrames      = 0u;
  uint32_t  lastRxMs      = 0u;
  uint32_t  trigOk        = 0u;
  uint32_t  trigBlocked   = 0u;
  uint32_t  lastTrigMs    = 0u;
  uint8_t   lastTrigSide  = 0u;
  uint8_t   lastTrigTaps  = 0u;
  uint8_t   lastTrigAct   = ACT_NONE;
  bool      lastTrigOk    = false;
  char      lastTrigNote[32] = "";
};

}  // namespace rlmacro

static portMUX_TYPE rlMacroMux = portMUX_INITIALIZER_UNLOCKED;
static rlmacro::Config  rlMacroCfg;
static rlmacro::Runtime rlMacroRt;

static inline bool rlMacroHasHigherBoundLocked(uint8_t side, uint8_t curTaps) {
  if (side >= rlmacro::SIDE_COUNT) return false;
  for (uint8_t t = (uint8_t)(curTaps + 1u); t <= rlmacro::TAP_MAX; ++t) {
    if (rlMacroCfg.map[side][t - rlmacro::TAP_MIN] != rlmacro::ACT_NONE) {
      return true;
    }
  }
  return false;
}

static void readingLightMacroLoad() {
  rlmacro::Config c;
  Preferences prefs;
  if (prefs.begin(rlmacro::NVS_NS, true)) {
    c.enabled  = prefs.getBool("on", false);
    c.maxGapMs = rlmacro::clampGapMs((int32_t)prefs.getUShort("gap", rlmacro::GAP_DEFAULT_MS));
    const char *keys[rlmacro::SIDE_COUNT][rlmacro::SLOT_COUNT] = {
        {"l2", "l3", "l4"},
        {"r2", "r3", "r4"}
    };
    for (uint8_t s = 0; s < rlmacro::SIDE_COUNT; ++s) {
      for (uint8_t i = 0; i < rlmacro::SLOT_COUNT; ++i) {
        const uint8_t v = prefs.getUChar(keys[s][i], rlmacro::ACT_NONE);
        c.map[s][i] = rlmacro::isValidAction(v) ? v : rlmacro::ACT_NONE;
      }
    }
    prefs.end();
  }
  portENTER_CRITICAL(&rlMacroMux);
  rlMacroCfg = c;
  portEXIT_CRITICAL(&rlMacroMux);
}

static bool readingLightMacroSave(const rlmacro::Config &in) {
  rlmacro::Config c = in;
  c.maxGapMs = rlmacro::clampGapMs((int32_t)c.maxGapMs);
  for (uint8_t s = 0; s < rlmacro::SIDE_COUNT; ++s) {
    for (uint8_t i = 0; i < rlmacro::SLOT_COUNT; ++i) {
      if (!rlmacro::isValidAction(c.map[s][i])) c.map[s][i] = rlmacro::ACT_NONE;
    }
  }
  Preferences prefs;
  if (!prefs.begin(rlmacro::NVS_NS, false)) return false;
  bool ok = true;
  ok = ok && (prefs.putBool("on", c.enabled) == 1u);
  ok = ok && (prefs.putUShort("gap", c.maxGapMs) == sizeof(uint16_t));
  const char *keys[rlmacro::SIDE_COUNT][rlmacro::SLOT_COUNT] = {
      {"l2", "l3", "l4"},
      {"r2", "r3", "r4"}
  };
  for (uint8_t s = 0; s < rlmacro::SIDE_COUNT; ++s) {
    for (uint8_t i = 0; i < rlmacro::SLOT_COUNT; ++i) {
      ok = ok && (prefs.putUChar(keys[s][i], c.map[s][i]) == 1u);
    }
  }
  prefs.end();
  if (!ok) return false;

  portENTER_CRITICAL(&rlMacroMux);
  rlMacroCfg = c;
  for (uint8_t s = 0; s < rlmacro::SIDE_COUNT; ++s) {
    rlMacroRt.side[s].tapCount = 0u;
    rlMacroRt.side[s].pending = false;
  }
  portEXIT_CRITICAL(&rlMacroMux);
  return true;
}

static void readingLightObserve(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *d, uint32_t now) {
  if (bus != P4_BODY || id != rlmacro::ID_MAP_LIGHT || !d || dlc < 2u) return;

  const bool pressed[rlmacro::SIDE_COUNT] = {
      (d[1] & rlmacro::MASK_LEFT_BTN) != 0u,
      (d[1] & rlmacro::MASK_RIGHT_BTN) != 0u
  };

  portENTER_CRITICAL(&rlMacroMux);
  rlMacroRt.rxFrames++;
  rlMacroRt.lastRxMs = now;
  const bool enabled = rlMacroCfg.enabled;
  const uint16_t maxGap = rlMacroCfg.maxGapMs;

  for (uint8_t s = 0; s < rlmacro::SIDE_COUNT; ++s) {
    auto &st = rlMacroRt.side[s];
    if (!st.inited) {
      st.inited = true;
      st.prevPressed = pressed[s];
      continue;
    }
    const bool rising = (!st.prevPressed && pressed[s]);
    st.prevPressed = pressed[s];
    if (!rising || !enabled) continue;

    // 冷却锁与最小防抖
    if (st.cooldownEndMs != 0u && (int32_t)(now - st.cooldownEndMs) < 0) continue;
    if (st.lastTapMs != 0u && (uint32_t)(now - st.lastTapMs) < rlmacro::DEBOUNCE_MS) continue;

    // 超过连击间隔上限则开启新的一轮计数
    if (st.tapCount > 0u && (uint32_t)(now - st.lastTapMs) > (uint32_t)maxGap) {
      st.tapCount = 0u;
    }
    if (st.tapCount < rlmacro::TAP_MAX) {
      st.tapCount++;
    }
    st.lastTapMs = now;

    // 检查是否可 0 ms 立即触发（已匹配绑定且同侧无更高次数绑定）
    if (st.tapCount >= rlmacro::TAP_MIN && st.tapCount <= rlmacro::TAP_MAX) {
      const uint8_t act = rlMacroCfg.map[s][st.tapCount - rlmacro::TAP_MIN];
      const bool hasHigher = rlMacroHasHigherBoundLocked(s, st.tapCount);
      if (act != rlmacro::ACT_NONE && !hasHigher) {
        st.pending       = true;
        st.pendingTaps   = st.tapCount;
        st.pendingAction = act;
        st.tapCount      = 0u;
        st.cooldownEndMs = now + rlmacro::COOLDOWN_MS;
      } else if (!hasHigher) {
        // 已到无更高绑定的最大次数且未绑定任何动作，归零
        st.tapCount = 0u;
      }
    }
  }
  portEXIT_CRITICAL(&rlMacroMux);
}

static bool readingLightMacroExecute(uint8_t act, char *noteBuf, size_t noteCap) {
  auto setNote = [&](const char *msg) {
    if (!noteBuf || noteCap == 0u) return;
    snprintf(noteBuf, noteCap, "%s", msg ? msg : "");
  };

  if (canUsbPassive() || canMaintenanceActive() || otaInProgress) {
    setNote("maintenance-active");
    return false;
  }

  switch (act) {
    case rlmacro::ACT_PREHEAT_TOGGLE: {
      if (!activeProfilePreheatSupported()) {
        setNote("preheat-unsupported");
        return false;
      }
      const bool next = !preheatEnabled;
      if (!preheatSetEnabled(next)) {
        setNote("preheat-save-failed");
        return false;
      }
      if (next && !preheatMenuEnabled) preheatMenuSetEnabled(true);
      setNote(next ? "preheat-on" : "preheat-off");
      return true;
    }
    case rlmacro::ACT_AP_NAG_TOGGLE: {
      NagConfig nc;
      portENTER_CRITICAL(&nagCfgMux);
      nc = nagCfg;
      portEXIT_CRITICAL(&nagCfgMux);
      const NagConfig previous = nc;
      nagCfgApplyActiveProfilePolicy(nc, false);
      nc.enabled = !previous.enabled;
      nagCfgClampAll(nc);
      const bool changed = (previous.enabled != nc.enabled);
      if (changed && !tsl9InputQuiesceForConfig()) {
        setNote("quiesce-pending");
        return false;
      }
      if (changed) setCanTxAdministrativeHold(true);
      if (!nagCfgSaveCandidate(nc)) {
        if (changed) setCanTxAdministrativeHold(false);
        setNote("save-failed");
        return false;
      }
      if (changed) nagTsl9RuntimeReset();
      nagCfgCommit(nc);
      if (changed) {
        tsl9InputHardResetAfterQuiesce(false);
        setCanTxAdministrativeHold(false);
      }
      setNote(nc.enabled ? "nag-on" : "nag-off");
      return true;
    }
    case rlmacro::ACT_CONT_AP_TOGGLE: {
      ContApConfig next{};
      portENTER_CRITICAL(&continuousApMux);
      next = continuousApConfig;
      portEXIT_CRITICAL(&continuousApMux);
      next.enabled = !next.enabled;
      if (next.enabled && next.method == ContApMethod::Unset) {
        setNote("choose-method");
        return false;
      }
      if (next.enabled &&
          continuousApGestureRoutePure(activeVehicleProfile, activeVehicleTopology, next.method) == ContApRoute::None) {
        setNote("unsupported-method");
        return false;
      }
      if (!continuousApControlApply(next)) {
        setNote("save-failed");
        return false;
      }
      setNote(next.enabled ? "cont-ap-on" : "cont-ap-off");
      return true;
    }
    case rlmacro::ACT_AUTO_BLINK_TOGGLE: {
      bool cur = false;
      portENTER_CRITICAL(&blinkAMux);
      cur = blinkAEnabled;
      portEXIT_CRITICAL(&blinkAMux);
      const bool next = !cur;
      if (next && !activeProfileAdvancedEapSupported()) {
        setNote("eap-unavailable");
        return false;
      }
      if (!setAutoBlinkerEnabled(next, true)) {
        setNote("save-failed");
        return false;
      }
      setNote(next ? "auto-blink-on" : "auto-blink-off");
      return true;
    }
    case rlmacro::ACT_STROBE_TOGGLE: {
      bool armed = false;
      portENTER_CRITICAL(&lightingSettingsMux);
      armed = lightingState.hs2.armed;
      portEXIT_CRITICAL(&lightingSettingsMux);
      const bool next = !armed;
      if (!lightingSetStrobeActive(next)) {
        setNote("strobe-unsupported");
        return false;
      }
      setNote(next ? "strobe-on" : "strobe-off");
      return true;
    }
    case rlmacro::ACT_REAR_FOG_20: {
      if (!lightingTriggerRearFogBurst()) {
        setNote("body-tx-unsupported");
        return false;
      }
      setNote("rear-fog-20");
      return true;
    }
    case rlmacro::ACT_DOOR_HAZARD_TOGGLE: {
      bool cur = false;
      portENTER_CRITICAL(&doorHzMux);
      cur = doorHzCfg.enabled;
      portEXIT_CRITICAL(&doorHzMux);
      const bool next = !cur;
      if (!doorHazardApplyEnabled(next)) {
        setNote("save-failed");
        return false;
      }
      setNote(next ? "door-hazard-on" : "door-hazard-off");
      return true;
    }
    case rlmacro::ACT_GLOVEBOX_OPEN:
    case rlmacro::ACT_TRUNK_TOGGLE:
    case rlmacro::ACT_FRUNK_OPEN:
    case rlmacro::ACT_MIRROR_FOLD:
    case rlmacro::ACT_MIRROR_UNFOLD: {
      uint8_t req = bodyquick::REQ_NONE;
      if (act == rlmacro::ACT_GLOVEBOX_OPEN) req = bodyquick::REQ_GLOVEBOX_OPEN;
      else if (act == rlmacro::ACT_TRUNK_TOGGLE) req = bodyquick::REQ_TRUNK_TOGGLE;
      else if (act == rlmacro::ACT_FRUNK_OPEN) req = bodyquick::REQ_FRUNK_OPEN;
      else if (act == rlmacro::ACT_MIRROR_FOLD) req = bodyquick::REQ_FOLD;
      else if (act == rlmacro::ACT_MIRROR_UNFOLD) req = bodyquick::REQ_UNFOLD;
      const char *reason = nullptr;
      if (!bodyQuickTrigger(req, &reason)) {
        setNote(reason ? reason : "blocked");
        return false;
      }
      setNote("sent");
      return true;
    }
    case rlmacro::ACT_DRV_MASSAGE_TOGGLE:
    case rlmacro::ACT_PASS_MASSAGE_TOGGLE: {
      const uint8_t side = (act == rlmacro::ACT_DRV_MASSAGE_TOGGLE) ? SEAT_SIDE_L : SEAT_SIDE_R;
      uint8_t curMode = 0u;
      portENTER_CRITICAL(&seatMux);
      curMode = seatSides[side].massageMode;
      portEXIT_CRITICAL(&seatMux);
      const uint8_t nextMode = (curMode != 0u) ? 0u : 1u;
      const char *res = seatMassageStart(side, nextMode);
      if (strcmp(res, "ok") != 0) {
        setNote(res);
        return false;
      }
      setNote(nextMode ? "massage-on" : "massage-off");
      return true;
    }
    case rlmacro::ACT_PASS_SEAT_OCC:
    case rlmacro::ACT_PASS_SEAT_UNOCC: {
      const bool occ = (act == rlmacro::ACT_PASS_SEAT_OCC);
      const char *res = seatRecallStart(SEAT_SIDE_R, occ);
      if (strcmp(res, "ok") != 0) {
        setNote(res);
        return false;
      }
      setNote(occ ? "seat-occ" : "seat-unocc");
      return true;
    }
    default:
      setNote("unbound");
      return false;
  }
}

static void readingLightMacroService() {
  const uint32_t now = (uint32_t)millis();
  bool hasJob = false;
  uint8_t jobSide = 0u;
  uint8_t jobTaps = 0u;
  uint8_t jobAct  = rlmacro::ACT_NONE;

  portENTER_CRITICAL(&rlMacroMux);
  const bool enabled = rlMacroCfg.enabled;
  const uint32_t maxGap = (uint32_t)rlMacroCfg.maxGapMs;
  const uint32_t settleMs = (maxGap < rlmacro::SETTLE_MS) ? maxGap : rlmacro::SETTLE_MS;

  for (uint8_t s = 0; s < rlmacro::SIDE_COUNT; ++s) {
    auto &st = rlMacroRt.side[s];
    if (!enabled) {
      st.tapCount = 0u;
      st.pending = false;
      continue;
    }
    if (!hasJob && st.pending) {
      hasJob = true;
      jobSide = s;
      jobTaps = st.pendingTaps;
      jobAct  = st.pendingAction;
      st.pending = false;
      continue;
    }
    if (st.tapCount > 0u) {
      const uint32_t idle = (uint32_t)(now - st.lastTapMs);
      if (st.tapCount >= rlmacro::TAP_MIN && st.tapCount <= rlmacro::TAP_MAX) {
        if (idle >= settleMs) {
          const uint8_t act = rlMacroCfg.map[s][st.tapCount - rlmacro::TAP_MIN];
          if (!hasJob && act != rlmacro::ACT_NONE) {
            hasJob = true;
            jobSide = s;
            jobTaps = st.tapCount;
            jobAct  = act;
            st.cooldownEndMs = now + rlmacro::COOLDOWN_MS;
          }
          st.tapCount = 0u;
        }
      } else if (idle > maxGap) {
        st.tapCount = 0u;
      }
    }
  }
  portEXIT_CRITICAL(&rlMacroMux);

  if (!hasJob) return;

  char note[32] = "";
  const bool ok = readingLightMacroExecute(jobAct, note, sizeof(note));

  portENTER_CRITICAL(&rlMacroMux);
  if (ok) rlMacroRt.trigOk++;
  else    rlMacroRt.trigBlocked++;
  rlMacroRt.lastTrigMs   = now;
  rlMacroRt.lastTrigSide = jobSide;
  rlMacroRt.lastTrigTaps = jobTaps;
  rlMacroRt.lastTrigAct  = jobAct;
  rlMacroRt.lastTrigOk   = ok;
  snprintf(rlMacroRt.lastTrigNote, sizeof(rlMacroRt.lastTrigNote), "%s", note);
  portEXIT_CRITICAL(&rlMacroMux);
}

static String readingLightMacroJson() {
  rlmacro::Config c;
  rlmacro::Runtime r;
  portENTER_CRITICAL(&rlMacroMux);
  c = rlMacroCfg;
  r = rlMacroRt;
  portEXIT_CRITICAL(&rlMacroMux);

  const uint32_t now = (uint32_t)millis();
  String j;
  j.reserve(420);
  j += "{\"ok\":true,\"enabled\":";
  j += c.enabled ? "true" : "false";
  j += ",\"maxGapMs\":";
  j += String((unsigned)c.maxGapMs);
  j += ",\"l2\":"; j += String((unsigned)c.map[0][0]);
  j += ",\"l3\":"; j += String((unsigned)c.map[0][1]);
  j += ",\"l4\":"; j += String((unsigned)c.map[0][2]);
  j += ",\"r2\":"; j += String((unsigned)c.map[1][0]);
  j += ",\"r3\":"; j += String((unsigned)c.map[1][1]);
  j += ",\"r4\":"; j += String((unsigned)c.map[1][2]);
  j += ",\"rxFrames\":"; j += String((unsigned long)r.rxFrames);
  j += ",\"lastRxAgeMs\":";
  j += (r.lastRxMs != 0u) ? String((unsigned long)(now - r.lastRxMs)) : String("-1");
  j += ",\"trigOk\":"; j += String((unsigned long)r.trigOk);
  j += ",\"trigBlocked\":"; j += String((unsigned long)r.trigBlocked);
  j += ",\"lastTrigAgeMs\":";
  j += (r.lastTrigMs != 0u) ? String((unsigned long)(now - r.lastTrigMs)) : String("-1");
  j += ",\"lastTrigSide\":"; j += String((unsigned)r.lastTrigSide);
  j += ",\"lastTrigTaps\":"; j += String((unsigned)r.lastTrigTaps);
  j += ",\"lastTrigAct\":"; j += String((unsigned)r.lastTrigAct);
  j += ",\"lastTrigOk\":"; j += r.lastTrigOk ? "true" : "false";
  j += ",\"lastTrigNote\":\""; j += r.lastTrigNote; j += "\"}";
  return j;
}
