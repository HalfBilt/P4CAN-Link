#pragma once
#include "driver/twai.h"
#include "p4_twai_priority.h"
#include "soc/soc_caps.h"
#include "pin_config.h"
#include "can_error_diag_macros.h"
#include "can_gpio_pure.h"
#include "r79_timing_capture_pure.h"
#include "p4_can_mode_pure.h"

#ifndef P4_R79_TIMING_RX
#define P4_R79_TIMING_RX(bus, frame) ((void)0)
#define P4_R79_TIMING_TX_BEGIN(bus, frame, wait) 0u
#define P4_R79_TIMING_TX_END(token, frame, result, called) ((void)(token))
#endif
#ifndef P4_R79_TIMING_GATE_REJECTED
#define P4_R79_TIMING_GATE_REJECTED(bus, frame, wait, result) ((void)0)
#endif
#ifndef P4_R79_TIMING_GATE_REASON
#define P4_R79_TIMING_GATE_REASON(bus, frame, wait, result, reason) P4_R79_TIMING_GATE_REJECTED(bus, frame, wait, result)
#endif
#if !defined(CONFIG_IDF_TARGET_ESP32P4) || SOC_TWAI_CONTROLLER_NUM < 3
#error "This firmware requires ESP32-P4 with three TWAI controllers"
#endif

// These identities are physical and never change with the vehicle profile.
enum P4CanBus : uint8_t { P4_BODY = 0, P4_CHASSIS = 1, P4_PARTY = 2, P4_CAN_COUNT = 3 };
static int p4CanTxPins[] = {CAN_BODY_TX, CAN_CHASSIS_TX, CAN_PARTY_TX};
static int p4CanRxPins[] = {CAN_BODY_RX, CAN_CHASSIS_RX, CAN_PARTY_RX};
static bool p4CanGpioValid = true;
static const char *const p4CanNames[] = {"BODY", "CHASSIS", "PARTY"};
static inline const char *p4CanRoleName(uint8_t bus) {
  if (bus >= P4_CAN_COUNT) return "UNKNOWN";
  if (activeProfileIsYl()) return bus == 0 ? "VEHICLE" : bus == 1 ? "BODY" : "PARTY";
  return p4CanNames[bus];
}
static twai_handle_t p4CanHandles[P4_CAN_COUNT] = {};
// Owned by each bus RX task; retain the latest dequeued MUX1 origin for retries.
static p4_twai_rx_metadata_t p4CanMux1Origin[P4_CAN_COUNT] = {};
static volatile bool p4CanOnline[P4_CAN_COUNT] = {};
static volatile uint8_t p4CanState[P4_CAN_COUNT] = {};
static volatile uint32_t p4CanRxCount[P4_CAN_COUNT] = {};
static volatile uint32_t p4CanLastRxMs[P4_CAN_COUNT] = {};
static volatile uint32_t p4CanTxAccepted[P4_CAN_COUNT] = {};
static volatile uint32_t p4CanTxRejected[P4_CAN_COUNT] = {};
static volatile uint32_t p4CanBusOffCount[P4_CAN_COUNT] = {};
static volatile uint32_t p4CanMissed[P4_CAN_COUNT] = {};
static volatile uint32_t p4CanOverrun[P4_CAN_COUNT] = {};
static volatile int32_t p4CanInitError[P4_CAN_COUNT] = {ESP_ERR_INVALID_STATE, ESP_ERR_INVALID_STATE, ESP_ERR_INVALID_STATE};
static volatile int32_t p4CanLastRxResult[P4_CAN_COUNT] = {ESP_ERR_INVALID_STATE, ESP_ERR_INVALID_STATE, ESP_ERR_INVALID_STATE};
static volatile uint32_t p4CanRxPolls[P4_CAN_COUNT] = {};
static volatile bool p4CanPassive[P4_CAN_COUNT] = {};
static volatile uint32_t p4CanTec[P4_CAN_COUNT] = {}, p4CanRec[P4_CAN_COUNT] = {};
static volatile uint32_t p4CanTxQueued[P4_CAN_COUNT] = {}, p4CanRxQueued[P4_CAN_COUNT] = {};
static volatile uint32_t p4CanBusErrors[P4_CAN_COUNT] = {}, p4CanArbLost[P4_CAN_COUNT] = {};
static volatile uint32_t p4CanDriverTxFailed[P4_CAN_COUNT] = {}, p4CanStatusMs[P4_CAN_COUNT] = {};
static volatile uint32_t p4CanRecoveries[P4_CAN_COUNT] = {}, p4CanRecoveryFailures[P4_CAN_COUNT] = {};
// 借鉴 ESP32-P4-3Can：三路独占 ID 错接检测（多票表决+本路免疫）、上车前 80us 回环自检、位掩码白名单拦截计数
static volatile uint8_t  p4CanDetectedRole[P4_CAN_COUNT] = {0xFFu, 0xFFu, 0xFFu};
static volatile uint8_t  p4CanMismatchHits[P4_CAN_COUNT] = {};
static volatile uint16_t p4CanRoleVotes[P4_CAN_COUNT][P4_CAN_COUNT] = {};
static volatile uint16_t p4CanMismatchTriggerId[P4_CAN_COUNT] = {};
static volatile bool     p4CanMismatchGuardEnabled = true;
static volatile uint8_t  p4CanSelfTest[P4_CAN_COUNT] = {}; // 0=未测, 1=通过, 2=短路到地, 3=开路/收发器异常
static volatile uint32_t p4CanMaskBlocked = 0;
static volatile bool     p4CanOtaKeep331Active = false;

static inline void p4CanDriveTxRecessive() {
  for (uint8_t bus = 0; bus < P4_CAN_COUNT; ++bus) {
    if (p4CanTxPins[bus] >= 0 && p4CanTxPins[bus] < (int)P4_CAN_GPIO_COUNT) {
      pinMode(p4CanTxPins[bus], OUTPUT);
      digitalWrite(p4CanTxPins[bus], HIGH);
    }
  }
}
static inline void p4CanResetMismatchState() {
  for (uint8_t bus = 0; bus < P4_CAN_COUNT; ++bus) {
    p4CanDetectedRole[bus] = 0xFFu;
    p4CanMismatchHits[bus] = 0u;
    p4CanMismatchTriggerId[bus] = 0u;
    for (uint8_t r = 0; r < P4_CAN_COUNT; ++r) p4CanRoleVotes[bus][r] = 0u;
  }
}
static inline void p4CanMismatchGuardLoad() {
  Preferences p;
  if (p.begin("p4gpio", true)) {
    p4CanMismatchGuardEnabled = p.getBool("mguard", true);
    p.end();
  }
}
static inline bool p4CanMismatchGuardSet(bool enabled) {
  p4CanMismatchGuardEnabled = enabled;
  Preferences p;
  if (!p.begin("p4gpio", false)) return false;
  p.putBool("mguard", enabled);
  p.end();
  return true;
}
static inline uint8_t p4CanExpectedBusForExclusiveId(uint32_t id) {
  // 返回物理总线索引（自动适配 YL CAN1/CAN2 交叉拓扑）
  // 跨 HW3/HW4/焕新3/焕新Y 实车复核：
  // 0x331(B/C)、0x3FD(A/B)、0x145(B/C)、0x257(A/B/C) 以及 2024 HW4.0 的 0x332 存在跨总线网关桥接，已剔除。
  if (id == 0x243u || id == 0x343u || id == 0x3E2u || id == 0x3E3u || id == 0x3C2u) {
    return activeProfileIsYl() ? P4_CHASSIS : P4_BODY;
  }
  if (id == 0x3FCu || id == 0x499u || id == 0x399u) {
    return activeProfileIsYl() ? P4_BODY : P4_CHASSIS;
  }
  // 0x370 / 0x38E 不再作为 PARTY 独占指纹：2024 Model 3 Highland 长续航的
  // CHASSIS 总线同样广播这两个 ID；保留它们即使有本路免疫也会在启动早期
  // （本路指纹尚未累计够 5 帧）造成短暂误锁。BODY/PARTY、CHASSIS/PARTY
  // 互换仍会由 BODY/CHASSIS 独占指纹出现在错误通道上触发锁止。
  return 0xFFu;
}
static inline void p4CanObserveRoleFingerprint(uint8_t bus, uint32_t id) {
  if (bus >= P4_CAN_COUNT) return;
  const uint8_t expBus = p4CanExpectedBusForExclusiveId(id);
  if (expBus == 0xFFu) return;
  if (p4CanRoleVotes[bus][expBus] < 60000u) p4CanRoleVotes[bus][expBus]++;
  if (expBus == bus) {
    p4CanMismatchHits[bus] = 0u;
    // 只要收到足够多的本路独占指纹即自愈锁定为本路正常
    if (p4CanRoleVotes[bus][bus] >= 3u) p4CanDetectedRole[bus] = bus;
    return;
  }
  // 记录最近一次触发异路指纹的 CAN ID（用于诊断页排查）
  p4CanMismatchTriggerId[bus] = (uint16_t)(id & 0xFFFFu);
  // 本路免疫：本路已确认收到 >=5 帧合法本路独占指纹时，绝不因个别跨总线桥接帧误判接反
  if (p4CanRoleVotes[bus][bus] >= 5u) {
    p4CanDetectedRole[bus] = bus;
    return;
  }
  if (p4CanMismatchHits[bus] < 250u) p4CanMismatchHits[bus]++;
  // 真正接反判定：本路命中必须为 0、该路已收满 >=30 帧排除上电瞬态、且最高票异路命中 >=10 帧
  if (p4CanRoleVotes[bus][bus] == 0u &&
      __atomic_load_n(&p4CanRxCount[bus], __ATOMIC_RELAXED) >= 30u) {
    uint8_t bestOther = 0xFFu;
    uint16_t bestVotes = 0u;
    for (uint8_t r = 0; r < P4_CAN_COUNT; ++r) {
      if (r == bus) continue;
      const uint16_t v = p4CanRoleVotes[bus][r];
      if (v > bestVotes) { bestVotes = v; bestOther = r; }
    }
    if (bestOther < P4_CAN_COUNT && bestVotes >= 10u) {
      p4CanDetectedRole[bus] = bestOther;
    }
  }
}
static inline bool p4CanHasRawRoleMismatch(uint8_t bus) {
  if (bus >= P4_CAN_COUNT) return false;
  const uint8_t det = p4CanDetectedRole[bus];
  return det < P4_CAN_COUNT && det != bus;
}
static inline bool p4CanHasRoleMismatch(uint8_t bus) {
  return p4CanMismatchGuardEnabled && p4CanHasRawRoleMismatch(bus);
}
static inline bool p4CanAnyRoleMismatch() {
  if (!p4CanMismatchGuardEnabled) return false;
  return p4CanHasRawRoleMismatch(0) || p4CanHasRawRoleMismatch(1) || p4CanHasRawRoleMismatch(2);
}
// 统一高频车身控制帧位掩码白名单校验（防止误写未授权控制位）
static inline bool p4CanMaskAllowedBodyCtrl(uint32_t id, const uint8_t *stock, uint8_t *out, uint8_t dlc) {
  if (!stock || !out || dlc < 8u) return true;
  static const uint8_t mask294[8] = {0x00, 0x0E, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00};
  // 0x273: 覆盖座椅加热/后视镜折叠/后雾灯/前备箱/尾门/手套箱/门锁等所有已实现合法位
  static const uint8_t mask273[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  static const uint8_t mask3B3[8] = {0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
  const uint8_t *mask = nullptr;
  if (id == 0x294u) mask = mask294;
  else if (id == 0x273u) mask = mask273;
  else if (id == 0x3B3u) mask = mask3B3;
  if (!mask) return true;
  for (uint8_t i = 0; i < 8u; ++i) {
    if (((out[i] ^ stock[i]) & ~mask[i]) != 0u) {
      __atomic_add_fetch(&p4CanMaskBlocked, 1U, __ATOMIC_RELAXED);
      out[i] = (uint8_t)((stock[i] & ~mask[i]) | (out[i] & mask[i]));
      return false;
    }
  }
  return true;
}

// A/B identify existing feature routes, not connectors. YL user names:
// A=PARTY, B=VEHICLE(original VH), extra=BODY; internal enums are retained. Other models: A=Body, B=Chassis, extra=Party.
static inline uint8_t p4CanBusA() { return activeProfileIsYl() ? P4_PARTY : P4_BODY; }
static inline uint8_t p4CanBusB() { return activeProfileIsYl() ? P4_BODY : P4_CHASSIS; }
static inline uint8_t p4CanBusExtra() { return activeProfileIsYl() ? P4_CHASSIS : P4_PARTY; }
static inline uint8_t p4CanLogicalBus(uint8_t route) {
  return route == 0 ? p4CanBusA() : route == 1 ? p4CanBusB() : p4CanBusExtra();
}
static inline const char *p4CanPhysicalName(uint8_t bus) {
  return bus == P4_BODY ? "CAN 1" : bus == P4_CHASSIS ? "CAN 2" : "CAN 3";
}
static inline twai_handle_t p4CanHandleB() { return p4CanHandles[p4CanBusB()]; }
static volatile bool p4CanExtraFresh = false;
static inline uint32_t p4CanReadinessMask() {
  return (p4CanOnline[0] ? 1u : 0u) | (p4CanOnline[1] ? 2u : 0u) |
      (p4CanOnline[2] ? 4u : 0u) | (p4CanExtraFresh ? 8u : 0u);
}
static inline bool p4CanAllRunning() {
  return p4CanOnline[0] && p4CanOnline[1] && p4CanOnline[2] && p4CanExtraFresh;
}

// A copied frame retains its physical origin. New A-route frames resolve the
// default at the final enqueue boundary; no frame is mirrored to another bus.
struct CanFrame {
  uint32_t can_id = 0;
  uint8_t can_dlc = 0;
  uint8_t data[8] = {};
  uint8_t bus = 0xff;
};

struct P4CanTimingConfiguration {
  uint32_t bitrate;
  twai_timing_config_t timing;
};
static P4CanTimingConfiguration p4CanConfiguredTiming(uint8_t bus) {
  P4CanTimingConfiguration config = {500000u, TWAI_TIMING_CONFIG_500KBITS()};
  if (activeProfileIsYl() && bus == P4_CHASSIS) {
    // YL physical CAN2 is BODY. Preserve XTAL and 500 kbit/s.
    // P4 requires an even BRP: XTAL40 / 4MHz = 10, 8 TQ/bit,
    // sample at (1 + 6) / 8 = 87.5%. SJW must not exceed TSEG2.
    config.timing.quanta_resolution_hz = 4000000u;
    config.timing.brp = 0u;
    config.timing.prop_seg = 0u;
    config.timing.tseg_1 = 6u;
    config.timing.tseg_2 = 1u;
    config.timing.sjw = 1u;
  }
  return config;
}
static uint32_t p4CanConfiguredBitrate(uint8_t bus) {
  return bus < P4_CAN_COUNT ? p4CanConfiguredTiming(bus).bitrate : 0u;
}

static bool p4CanInstall(uint8_t bus, bool passive, uint32_t txQueueLength = 32) {
  if (bus >= P4_CAN_COUNT || p4CanHandles[bus]) return false;
  if (!p4CanGpioValid) { p4CanInitError[bus] = ESP_ERR_INVALID_STATE; return false; }
  const bool effectivePassive = p4CanReceiveOnlyPure(activeProfileIsYl(), bus, passive);
  twai_general_config_t g = TWAI_GENERAL_CONFIG_DEFAULT_V2(
      bus, (gpio_num_t)p4CanTxPins[bus], (gpio_num_t)p4CanRxPins[bus],
      effectivePassive ? TWAI_MODE_LISTEN_ONLY : TWAI_MODE_NORMAL);
  g.rx_queue_len = 256;
  g.tx_queue_len = txQueueLength;
  g.alerts_enabled = TWAI_ALERT_TX_FAILED | TWAI_ALERT_ERR_PASS |
      TWAI_ALERT_BUS_ERROR | TWAI_ALERT_BUS_OFF | TWAI_ALERT_RX_QUEUE_FULL;
  twai_timing_config_t t = p4CanConfiguredTiming(bus).timing;
  twai_filter_config_t f = TWAI_FILTER_CONFIG_ACCEPT_ALL();
  p4CanPassive[bus] = effectivePassive;
  P4_CAN_DIAG_RX_CONFIG(bus, activeProfileIsYl() && bus == P4_CHASSIS);
  p4CanInitError[bus] = twai_driver_install_v2(&g, &t, &f, &p4CanHandles[bus]);
  if (p4CanInitError[bus] != ESP_OK) return false;
  P4_CAN_DIAG_EPOCH(bus);
  p4CanInitError[bus] = twai_start_v2(p4CanHandles[bus]);
  if (p4CanInitError[bus] != ESP_OK) {
    if (twai_driver_uninstall_v2(p4CanHandles[bus]) == ESP_OK) p4CanHandles[bus] = nullptr;
    return false;
  }
  if (bus == p4CanBusExtra()) p4CanExtraFresh = false;
  p4CanState[bus] = TWAI_STATE_RUNNING;
  p4CanOnline[bus] = true;
  p4CanLastRxMs[bus] = 0;
  p4CanMissed[bus] = 0;
  p4CanOverrun[bus] = 0;
  return true;
}

// Called only after the CAN tasks and senders have parked. A recovering
// controller is kept installed until it stops; a failed teardown never starts it.
static bool p4CanUninstall(uint8_t bus) {
  if (bus >= P4_CAN_COUNT) return false;
  p4CanOnline[bus] = false;
  if (!p4CanHandles[bus]) return true;
  const uint32_t waitStart = (uint32_t)millis();
  for (;;) {
    twai_status_info_t st = {};
    if (twai_get_status_info_v2(p4CanHandles[bus], &st) != ESP_OK) return false;
    if (st.state == TWAI_STATE_RUNNING) {
      if (twai_stop_v2(p4CanHandles[bus]) != ESP_OK) return false;
      break;
    }
    if (st.state != TWAI_STATE_RECOVERING) break;
    if ((uint32_t)((uint32_t)millis() - waitStart) >= 1200u) return false;
    vTaskDelay(pdMS_TO_TICKS(10));
  }
  if (twai_driver_uninstall_v2(p4CanHandles[bus]) != ESP_OK) return false;
  p4CanHandles[bus] = nullptr;
  p4CanState[bus] = TWAI_STATE_STOPPED;
  // 卸载驱动后主动将 TX 拉高（隐性态），防止悬空被干扰拉低而拖死原车 CAN 总线
  pinMode(p4CanTxPins[bus], OUTPUT);
  digitalWrite(p4CanTxPins[bus], HIGH);
  pinMode(p4CanRxPins[bus], INPUT);
  return true;
}
static bool p4CanReinstall(uint8_t bus, bool passive, uint32_t txQueueLength = 32) {
  if (bus >= P4_CAN_COUNT) return false;
  const uint32_t start = millis();
  while (p4CanHandles[bus]) {
    twai_status_info_t st = {};
    if (twai_get_status_info_v2(p4CanHandles[bus], &st) != ESP_OK) return false;
    if (st.state != TWAI_STATE_RECOVERING) break;
    if ((uint32_t)(millis() - start) >= 1800) return false;
    delay(5);
  }
  return p4CanUninstall(bus) && p4CanInstall(bus, passive, txQueueLength);
}
static bool p4CanStopAll() {
  bool ok = true;
  for (uint8_t bus = 0; bus < P4_CAN_COUNT; ++bus) {
    const bool stopped = p4CanUninstall(bus);
    ok = stopped && ok;
  }
  return ok;
}
static bool p4CanStopExcept(uint8_t keepBus) {
  bool ok = true;
  for (uint8_t bus = 0; bus < P4_CAN_COUNT; ++bus) {
    if (bus == keepBus) continue;
    const bool stopped = p4CanUninstall(bus);
    ok = stopped && ok;
  }
  return ok;
}
// 上车前 80us 硬件回环/短路自检：仅当三路均未收到车端帧（台架 USB 供电）时允许执行
static bool p4CanRunBenchSelfTest(String &errOut) {
  if (!p4CanGpioValid) {
    errOut = "CAN 引脚配置无效，无法自检";
    return false;
  }
  for (uint8_t bus = 0; bus < P4_CAN_COUNT; ++bus) {
    if (__atomic_load_n(&p4CanRxCount[bus], __ATOMIC_RELAXED) > 0u) {
      errOut = "检测到车端总线已有报文，请先断开车辆插头再执行上车前自检";
      return false;
    }
  }
  bool wasInstalled[P4_CAN_COUNT] = {};
  bool wasPassive[P4_CAN_COUNT] = {};
  bool uninstalled[P4_CAN_COUNT] = {};
  bool uninstallOk = true;
  for (uint8_t bus = 0; bus < P4_CAN_COUNT; ++bus) {
    wasInstalled[bus] = (p4CanHandles[bus] != nullptr);
    wasPassive[bus] = p4CanPassive[bus];
    if (wasInstalled[bus]) {
      if (!p4CanUninstall(bus)) {
        errOut = "暂停 CAN 驱动失败，请稍后重试";
        uninstallOk = false;
        break;
      }
      uninstalled[bus] = true;
    }
  }
  if (uninstallOk) {
    for (uint8_t bus = 0; bus < P4_CAN_COUNT; ++bus) {
      const int tx = p4CanTxPins[bus], rx = p4CanRxPins[bus];
      uint8_t res = 3u;
      if (tx >= 0 && rx >= 0) {
        pinMode(rx, INPUT);
        pinMode(tx, OUTPUT);
        digitalWrite(tx, HIGH);
        delayMicroseconds(100);
        const int hiVal = digitalRead(rx);
        if (hiVal == LOW) {
          res = 2u; // 短路到地或总线被拉死
        } else {
          digitalWrite(tx, LOW);
          delayMicroseconds(80);
          const int loVal = digitalRead(rx);
          digitalWrite(tx, HIGH);
          res = (loVal == LOW) ? 1u : 3u; // 1=通过, 3=开路/CANH-CANL短路/收发器异常
        }
        delayMicroseconds(100);
      }
      p4CanSelfTest[bus] = res;
    }
  }
  for (uint8_t bus = 0; bus < P4_CAN_COUNT; ++bus) {
    if (uninstalled[bus]) {
      (void)p4CanInstall(bus, wasPassive[bus], 32);
    } else if (!wasInstalled[bus]) {
      pinMode(p4CanTxPins[bus], OUTPUT);
      digitalWrite(p4CanTxPins[bus], HIGH);
    }
  }
  return uninstallOk;
}
static void p4CanObserveRx(uint8_t bus) {
  __atomic_add_fetch(&p4CanRxCount[bus], 1U, __ATOMIC_RELAXED);
  __atomic_store_n(&p4CanLastRxMs[bus], (uint32_t)millis(), __ATOMIC_RELAXED);
}
static void p4CanPublishStatus(uint8_t bus, const twai_status_info_t &st) {
  P4_CAN_DIAG_STATUS(bus, st, 0u);
  p4CanState[bus] = (uint8_t)st.state;
  p4CanMissed[bus] = st.rx_missed_count;
  p4CanOverrun[bus] = st.rx_overrun_count;
  p4CanTec[bus] = st.tx_error_counter;
  p4CanRec[bus] = st.rx_error_counter;
  p4CanTxQueued[bus] = st.msgs_to_tx;
  p4CanRxQueued[bus] = st.msgs_to_rx;
  p4CanBusErrors[bus] = st.bus_error_count;
  p4CanArbLost[bus] = st.arb_lost_count;
  p4CanDriverTxFailed[bus] = st.tx_failed_count;
  p4CanStatusMs[bus] = millis();
}
// The same native receive call as the working reference, shared by all three
// physical controllers. Counters are updated before any vehicle decoder/gate.
static esp_err_t p4CanReceiveRaw(uint8_t bus, twai_message_t *out, TickType_t wait = 0) {
  if (!out || bus >= P4_CAN_COUNT) return ESP_ERR_INVALID_ARG;
  if (!p4CanHandles[bus]) return ESP_ERR_INVALID_STATE;
  __atomic_add_fetch(&p4CanRxPolls[bus], 1U, __ATOMIC_RELAXED);
  // Native RX writes EXT/RTR only. Copied RX templates must not inherit
  // stale TX-only SS/SELF or reserved bits from the destination object.
  out->flags = 0;
  const esp_err_t err = twai_receive_v2(p4CanHandles[bus], out, wait);
  p4CanLastRxResult[bus] = err;
  if (err == ESP_OK) {
    out->flags &= TWAI_MSG_FLAG_EXTD | TWAI_MSG_FLAG_RTR;
    if (!out->extd && !out->rtr && out->identifier == 0x3FD &&
        out->data_length_code == 8 && (out->data[0] & 7) == 1) {
      p4CanMux1Origin[bus] = {};
      (void)p4_twai_rx_metadata_v2(p4CanHandles[bus], &p4CanMux1Origin[bus]);
    }
    if (!out->extd && !out->rtr) {
      p4CanObserveRoleFingerprint(bus, out->identifier);
    }
    P4_CAN_DIAG_RX(bus);
    p4CanObserveRx(bus);
    P4_R79_TIMING_RX(bus, *out);
  }
  return err;
}
static esp_err_t p4CanReadFrame(uint8_t bus, CanFrame *out) {
  if (!out || bus >= P4_CAN_COUNT || !p4CanHandles[bus]) return ESP_ERR_INVALID_ARG;
  twai_message_t f = {};
  const esp_err_t err = p4CanReceiveRaw(bus, &f);
  if (err != ESP_OK) return err;
  if (f.data_length_code > 8 || f.identifier > (f.extd ? 0x1fffffffUL : 0x7ffUL))
    return ESP_ERR_INVALID_ARG;
  *out = {};
  out->bus = bus;
  out->can_id = f.identifier | (f.extd ? 0x80000000UL : 0) | (f.rtr ? 0x40000000UL : 0);
  out->can_dlc = f.data_length_code;
  if (!f.rtr) memcpy(out->data, f.data, f.data_length_code);
  return ESP_OK;
}
static esp_err_t p4CanReadFrameA(CanFrame *out) { return p4CanReadFrame(p4CanBusA(), out); }
static esp_err_t p4CanSendFrame(const CanFrame *in, uint8_t source = 0u) {
  (void)source;
  if (!in || in->can_dlc > 8 || (in->can_id & 0x20000000UL)) return ESP_ERR_INVALID_ARG;
  const uint8_t bus = in->bus == 0xff ? p4CanBusA() : in->bus;
  if (bus >= P4_CAN_COUNT || !p4CanHandles[bus] || !p4CanAllRunning() || p4CanAnyRoleMismatch()) {
    if (in->can_id == 0x3FDu && in->can_dlc == 8u) {
      twai_message_t rejected = {};
      rejected.identifier = in->can_id;
      rejected.data_length_code = in->can_dlc;
      memcpy(rejected.data, in->data, 8);
      P4_R79_TIMING_GATE_REASON(bus, &rejected, 0, ESP_ERR_INVALID_STATE, p4_r79_timing::ALL_CONTROLLERS_NOT_READY);
    }
    twai_message_t rejectedDiag = {};
    rejectedDiag.identifier = in->can_id & 0x1fffffffUL;
    rejectedDiag.extd = (in->can_id & 0x80000000UL) != 0;
    rejectedDiag.rtr = (in->can_id & 0x40000000UL) != 0;
    rejectedDiag.data_length_code = in->can_dlc;
    memcpy(rejectedDiag.data, in->data, in->can_dlc);
    P4_CAN_DIAG_TX(bus, &rejectedDiag, ESP_ERR_INVALID_STATE, false, source);
    return ESP_ERR_INVALID_STATE;
  }
  twai_message_t f = {};
  f.extd = (in->can_id & 0x80000000UL) != 0;
  f.rtr = (in->can_id & 0x40000000UL) != 0;
  f.identifier = in->can_id & 0x1fffffffUL;
  if (f.identifier > (f.extd ? 0x1fffffffUL : 0x7ffUL)) return ESP_ERR_INVALID_ARG;
  f.data_length_code = in->can_dlc;
  if (!f.rtr) memcpy(f.data, in->data, in->can_dlc);
  const auto timingToken = P4_R79_TIMING_TX_BEGIN(bus, &f, 0);
  const auto diagToken = P4_CAN_DIAG_TX_BEGIN(bus, &f, source);
  const esp_err_t err = twai_transmit_v2(p4CanHandles[bus], &f, 0);
  P4_R79_TIMING_TX_END(timingToken, &f, err, true);
  P4_CAN_DIAG_TX_END(bus, diagToken, &f, err, source);
  if (err == ESP_OK) __atomic_add_fetch(&p4CanTxAccepted[bus], 1U, __ATOMIC_RELAXED);
  else __atomic_add_fetch(&p4CanTxRejected[bus], 1U, __ATOMIC_RELAXED);
  return err;
}
static esp_err_t p4CanSendB(const twai_message_t *f, TickType_t wait = 0, uint8_t source = 0u,
    const p4_twai_priority_guard_t *priority = nullptr, bool mux1ImmediateOnly = false) {
  (void)source;
  const uint8_t bus = p4CanBusB();
  if (!f || f->data_length_code > 8 || f->identifier > (f->extd ? 0x1fffffffUL : 0x7ffUL)) {
    return ESP_ERR_INVALID_ARG;
  }
  // YL R79 depends on VEHICLE transport and PARTY state, not additional BODY.
  // Only the explicit guarded priority route gets this exception. Ordinary
  // features retain their existing all-controller admission requirements.
  const bool ready = (priority && activeProfileIsYl()
      ? p4CanOnline[p4CanBusA()] && p4CanOnline[bus] && p4CanHandles[bus]
      : p4CanAllRunning()) && !p4CanAnyRoleMismatch();
  if (!ready) {
    P4_R79_TIMING_GATE_REASON(bus, f, wait, ESP_ERR_INVALID_STATE, p4_r79_timing::ALL_CONTROLLERS_NOT_READY);
    P4_CAN_DIAG_TX(bus, f, ESP_ERR_INVALID_STATE, false, source);
    return ESP_ERR_INVALID_STATE;
  }
  const auto timingToken = P4_R79_TIMING_TX_BEGIN(bus, f, wait);
  const auto diagToken = P4_CAN_DIAG_TX_BEGIN(bus, f, source);
  const esp_err_t err = priority
      ? p4_twai_transmit_r79_v2(p4CanHandles[bus], f, priority)
      : mux1ImmediateOnly ? p4_twai_transmit_mux1_now_v2(p4CanHandles[bus], f)
      : twai_transmit_v2(p4CanHandles[bus], f, wait);
  P4_R79_TIMING_TX_END(timingToken, f, err, true);
  P4_CAN_DIAG_TX_END(bus, diagToken, f, err, source);
  if (err == ESP_OK) __atomic_add_fetch(&p4CanTxAccepted[bus], 1U, __ATOMIC_RELAXED);
  else __atomic_add_fetch(&p4CanTxRejected[bus], 1U, __ATOMIC_RELAXED);
  return err;
}

static bool p4CanR79InputCurrent() {
  return p4_twai_r79_input_current_v2(p4CanHandleB(), p4CanMux1Origin[p4CanBusB()].sequence);
}
static void p4CanR79InputDone() {
  p4_twai_r79_input_done_v2(p4CanHandleB(), p4CanMux1Origin[p4CanBusB()].sequence);
}

// Only the final authorized R79 composers use this explicit priority route.
static esp_err_t p4CanSendR79B(const twai_message_t *f, const p4_twai_priority_guard_t &guard) {
  p4_twai_priority_guard_t tagged = guard;
  const p4_twai_rx_metadata_t &origin = p4CanMux1Origin[p4CanBusB()];
  tagged.rx_sequence = origin.sequence;
  tagged.rx_observed_us = origin.observed_us;
  tagged.rx_dequeued_us = origin.dequeued_us;
  return p4CanSendB(f, 0u, 0u, &tagged);
}

// Stock-derived MUX1 overlays are valid only for immediate ordinary TX.
// Busy admission leaves ULC pending for a fresh stock frame or R79 composition.
static esp_err_t p4CanSendMux1B(const twai_message_t *f) {
  return p4CanSendB(f, 0u, 0u, nullptr, true);
}
