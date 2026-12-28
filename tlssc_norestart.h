// ─────────────────────────────────────────────────────────────
// TLSSC 免重启（TLSSC anti-restart） —— 从 P4can-No-Reboot v3.29.3 移植
//
// 背景
// ----
// 上游 v3.29.3 有两个与 TLSSC 有关的开关：
//   1) 被封车辆（Banned Car）       —— 声明这辆车的 DAS 配置被锁成「封禁」
//   2) TLSSC 恢复（TLSSC Restore）  —— 收到车自己发的 0x331 DAS_autopilotConfig
//                                      就把 byte0 低 6 位改成 0x1B(SELF_DRIVING)，
//                                      原帧照发 + 我们再补一份改过的。
// 上游 3.31 之后整体移除了这两个开关（见上游 CHANGELOG：
// "Fully remove Banned Car/TLSSC Restore state..."），0x331 那条路也没了。
// 因此本文件把这两项**重建**出来，并把 P4can-No-Reboot 的「免重启」补发逻辑
// 合并进同一份实现：没有前者，免重启无从谈起。
//
// 要解决的问题
// ------------
// 「读-改-重发」是旁路改写，不是主动造帧。而车机（MCU）只在自己启动时读一次
// DAS 配置并锁存：那一刻总线上要是还没有被改过的 0x331，车机就锁存「封禁」，
// 必须人工重启车机让它重读 —— 于是每轮上电都要捅一次。
//
// 本模块的做法
// ------------
//   1) 把「上一次补丁过的 0x331 载荷」缓存到 NVS（每个上电周期最多写一次，
//      护 flash）。断电后仍在，下一轮上电即可用。
//   2) 每次上电 CAN B 就绪后开一个 60 s 窗口，以 10 Hz 把缓存帧补发回总线，
//      不等车先发。这样车机启动读配置的任何时刻，总线上都已经有一条
//      SELF_DRIVING 的 0x331。
//   3) 车自己开始发 0x331（2 秒内有新鲜帧）就立刻停手，回到「跟随原厂 +
//      读改重发」，不跟真帧抢总线。
//   4) 窗口到期或补到 600 帧彻底停手，不会无限期造帧。
//
// 相对 v3.29.3 的三处实现改进（对应 No-Reboot 仓库的 rebootfix 版本）
// --------------------------------------------------------------
//   A. 单次持锁：epoch 读取、TX 屏障判定、入队全部发生在一把屏障锁内，
//      与 5 ms 灯光任务 / AP 注入 / 维护模式之间不再有「读到旧 epoch 再发」
//      的窗口。
//   B. 休眠唤醒后重开窗口：检测 recovery epoch 变化、总线唤醒计数增加、
//      或 0x331 长时间静默，都视为「新一轮上电」，重新开窗补发。
//   C. Model Y L 不补发：YL 的 0x331 路由与字段语义未经实车确认，只允许
//      Standard 3/Y（Body+Chassis）使用；YL 上开关直接置灰。
//
// 边界与安全
// ----------
//   · 只在「被封车辆」+「TLSSC 恢复」都开着时才动作，少一个都直接返回。
//   · 只走 CAN B（chassis / VH），与 0x331 的原生路由一致。
//   · 过和普通注入一样的闸门：TX 屏障、管理员挂起、USB 被动、epoch。
//   · 没有缓存帧（首次使用）时什么都不发，页面显示「等待首帧」。
//   · 所有发送失败只计数，不阻断 CAN 任务，也不影响其它功能。
// ─────────────────────────────────────────────────────────────
#pragma once

#include <Preferences.h>
#include <esp_system.h>

#define TLSS_NR_NS          "tlsscnr"   // 独立命名空间，不碰上游 features 布局
#define TLSS_NR_KEY_ON      "on"        // 免重启补发开关（跨上电保持）
#define TLSS_NR_KEY_BAN     "banned"    // 被封车辆
#define TLSS_NR_KEY_REST    "restore"   // TLSSC 恢复（0x331 读改重发）
#define TLSS_NR_KEY_HEX     "hex"       // 缓存的 0x331 载荷（hex）
#define TLSS_NR_KEY_LEN     "len"       // 缓存帧精确长度（通常 Model 3/Y 为 6 字节）

static constexpr uint32_t TLSS_NR_WINDOW_MS         = 60000u;  // 单次唤醒补发窗口 60s
static constexpr uint32_t TLSS_NR_PERIOD_MS         = 100u;    // 稳态补发周期 10 Hz
static constexpr uint32_t TLSS_NR_WAKE_PERIOD_MS    = 50u;     // 唤醒中期（3~15s）20 Hz 补发
static constexpr uint32_t TLSS_NR_BURST_PERIOD_MS   = 20u;     // 唤醒极速期（前 3s）50 Hz 抢占补发
static constexpr uint32_t TLSS_NR_BURST_FAST_MS     = 3000u;
static constexpr uint32_t TLSS_NR_WAKE_FAST_MS      = 15000u;
static constexpr uint16_t TLSS_NR_MAX_FRAMES        = 600u;    // 单窗口最多补发帧数
static constexpr uint32_t TLSS_NR_STOCK_QUIET_MS    = 6000u;   // 车端 0x331 静默满 6s 才补发（绝不与真帧交替）
static constexpr uint32_t TLSS_NR_REARM_GAP_MS      = 6000u;   // 窗口结束后总线活跃但 0x331 静默 6s = 车机二次重启
static constexpr uint8_t  TLSS_NR_MAX_WINDOWS       = 3u;      // 单次上电周期最多开窗次数
static constexpr uint32_t TLSS_NR_BUS_ALIVE_MS      = 1000u;   // CHASSIS 1s 内有新帧视为车辆清醒
static constexpr uint32_t TLSS_NR_SLEEP_MS          = 10000u;  // CHASSIS 安静 >=10s 视为车辆休眠
static constexpr uint32_t TLSS_NR_DEAD_MS           = 1000u;   // 窗口内总线安静 >=1s 立即停发（不拉醒休眠车）
static constexpr uint32_t TLSS_NR_TICK_GAP_MS       = 500u;    // tick 间隔超 500ms 重置安静计时
static constexpr uint16_t TLSS_NR_ID                = 0x331u;
static constexpr uint8_t  TLSS_NR_SELF_DRIVING_BITS = 0x1Bu;   // byte0 低 6 位

enum TlssNrArmReason : uint8_t {
  TLSS_NR_ARM_NONE = 0,
  TLSS_NR_ARM_POWERON = 1,
  TLSS_NR_ARM_WAKE = 2,
  TLSS_NR_ARM_REARM = 3,
};

enum TlssNrEndReason : uint8_t {
  TLSS_NR_END_NONE = 0,
  TLSS_NR_END_STOCK = 1,
  TLSS_NR_END_TIMEOUT = 2,
  TLSS_NR_END_MAX = 3,
  TLSS_NR_END_DISABLED = 4,
  TLSS_NR_END_BUS_QUIET = 5,
};

// TX 结果：把「锁忙 / 门未开」与「真发失败」分开，避免页面上出现假失败。
enum TlssNrTxResult : uint8_t {
  TLSS_NR_TX_OK = 0,
  TLSS_NR_TX_BUSY,    // 屏障锁被别的注入短暂占用（让位，非失败）
  TLSS_NR_TX_GATED,   // epoch/屏障/挂起/被动 未放行
  TLSS_NR_TX_FAIL     // 真正入队失败
};

static volatile bool tlssNrEnabled = true;    // 免重启默认开启
static volatile bool tlssNrBanned = false;    // 被封车辆默认关闭
static volatile bool tlssNrRestore = false;   // TLSSC 恢复默认关闭

static uint8_t tlssNrFrame[8] = {};           // 缓存的 0x331（已补丁）
static volatile uint8_t tlssNrFrameLen = 0;
static volatile bool tlssNrFrameValid = false;
static volatile bool tlssNrPersisted = false;      // 本轮上电是否已写过 NVS
static volatile bool tlssNrPersistPending = false; // 延迟由后台任务落盘，绝不阻塞 CAN B RX 线程
static volatile bool tlssNrStockUnpatched = false;

// 休眠 / 唤醒追踪（只在 tlsscNrTask 里读写）
static bool tlssNrPowerOnBoot = false;
static bool tlssNrAsleep = false;
static uint32_t tlssNrQuietSinceMs = 0;
static uint32_t tlssNrLastTickMs = 0;
static uint32_t tlssNrLastRxCount = 0;
static uint8_t  tlssNrResetReason = 0;
static volatile uint32_t tlssNrWakeCount = 0;

// 窗口状态
static volatile bool     tlssNrWindowActive = false;
static volatile bool     tlssNrWindowDone = false;
static volatile uint8_t  tlssNrArmReason = TLSS_NR_ARM_NONE;
static volatile uint8_t  tlssNrEndReason = TLSS_NR_END_NONE;
static volatile uint8_t  tlssNrWindows = 0;
static volatile bool     tlssNrStockHold = false;
static volatile bool     tlssNrWakeConfirmPending = false; // Ultra X170 休眠防误唤醒：静默 >=6s 后需 2.5s 内见第 2 帧原厂 0x331 才确认清醒
static volatile uint32_t tlssNrLastBusMs = 0;

// 统计
static volatile uint32_t tlssNrStockRx = 0;   // 车端 0x331 帧数
static volatile uint32_t tlssNrStockMs = 0;   // 最近一次车端 0x331 时刻
static volatile uint32_t tlssNrWakeRearms = 0;
static volatile uint32_t tlssNrReplayOk = 0;
static volatile uint32_t tlssNrReplayFail = 0;
static volatile uint32_t tlssNrReplayBusy = 0;
static volatile uint32_t tlssNrReplaySkip = 0;
static volatile uint32_t tlssNrStockYield = 0;
static volatile uint32_t tlssNrEchoOk = 0;    // 读改重发成功
static volatile uint32_t tlssNrEchoAlready = 0; // 车端已是 0x1B 跳过重发
static volatile uint32_t tlssNrEchoFail = 0;
static volatile uint32_t tlssNrLastReplayMs = 0;
static volatile int16_t  tlssNrLastErr = 0;   // esp_err_t 用 int16_t，int8_t 会截断
static volatile uint32_t tlssNrArmedMs = 0;   // 窗口起点
static volatile uint16_t tlssNrBurst = 0;     // 本轮已补发帧数
static volatile bool tlssNrLastEchoOk = true;
static volatile bool tlssNrPriorityActive = false; // 仅在 0x331 实际占锁发送的瞬间置 true
static volatile uint32_t tlssNrBootCanReadyMs = 0; // CAN-First 冷启动就绪耗时 (ms)
static TaskHandle_t tlssNrTaskHandle = nullptr;
static portMUX_TYPE tlssNrStateMux = portMUX_INITIALIZER_UNLOCKED;

// ── 车型能力与统一激活条件 ──────────────────────────────────
static bool tlssNrProfileSupported() {
  return activeCanBIsChassis() && !activeProfileIsYl();
}

static inline bool tlssNrRestoreActive() {
  portENTER_CRITICAL(&serviceSettingsMux);
  const bool svcRestore = chinaRestoreEnabled;
  portEXIT_CRITICAL(&serviceSettingsMux);
  return (tlssNrBanned && tlssNrRestore) || svcRestore;
}

static inline uint32_t tlssNrCurrentPeriodMs(uint32_t elapsedMs) {
  if (elapsedMs < TLSS_NR_BURST_FAST_MS) return TLSS_NR_BURST_PERIOD_MS;
  if (elapsedMs < TLSS_NR_WAKE_FAST_MS) return TLSS_NR_WAKE_PERIOD_MS;
  return TLSS_NR_PERIOD_MS;
}

// 仅在 0x331 实际占锁入队的微秒级瞬间让行，绝不提前 12ms 截断自动泊车/舒适/灯光/座椅等模块
static inline bool tlssNrPriorityYieldDue(uint32_t now) {
  (void)now;
  return __atomic_load_n(&tlssNrPriorityActive, __ATOMIC_ACQUIRE);
}

static void tlssNrArm(uint8_t reason, uint32_t now) {
  portENTER_CRITICAL(&tlssNrStateMux);
  tlssNrArmReason = reason;
  if (tlssNrWindows < 0xFFu) tlssNrWindows++;
  tlssNrStockHold = false;
  tlssNrWindowDone = false;
  tlssNrEndReason = TLSS_NR_END_NONE;
  tlssNrBurst = 0;
  tlssNrLastReplayMs = 0;
  tlssNrArmedMs = now ? now : 1u;
  tlssNrWindowActive = true;
  if (reason == TLSS_NR_ARM_WAKE || reason == TLSS_NR_ARM_REARM) {
    if (tlssNrWakeRearms != 0xFFFFFFFFu) tlssNrWakeRearms++;
  }
  portEXIT_CRITICAL(&tlssNrStateMux);
}

static void tlssNrEnd(uint8_t reason) {
  portENTER_CRITICAL(&tlssNrStateMux);
  if (tlssNrWindowActive) {
    tlssNrWindowActive = false;
    tlssNrWindowDone = true;
    tlssNrEndReason = reason;
    tlssNrStockHold = false;
  }
  portEXIT_CRITICAL(&tlssNrStateMux);
}

// ── 从旧固件迁移开关状态 ─────────────────────────────────────
static void tlssNrMigrateFromLegacy() {
  Preferences probe;
  if (!probe.begin(TLSS_NR_NS, true)) return;
  const bool fresh = !probe.isKey(TLSS_NR_KEY_BAN) && !probe.isKey(TLSS_NR_KEY_REST);
  probe.end();
  if (!fresh) return;

  bool banned = false, restore = false, readAnything = false;
  Preferences f;
  if (f.begin("features", true)) {
    uint8_t bytes[14] = {};
    const size_t len = f.getBytesLength("cfg3282");
    if (len == sizeof(bytes) && f.getBytes("cfg3282", bytes, sizeof(bytes)) == sizeof(bytes)) {
      if (bytes[0] == 1u) {
        banned = bytes[2] != 0u;
        restore = bytes[4] != 0u;
        readAnything = true;
      }
    } else if (f.isKey("banned") || f.isKey("tlRestore")) {
      banned = f.getBool("banned", false);
      restore = f.getBool("tlRestore", false);
      readAnything = true;
    }
    f.end();
  }
  if (!readAnything) return;
  Preferences p;
  if (!p.begin(TLSS_NR_NS, false)) return;
  (void)p.putBool(TLSS_NR_KEY_BAN, banned);
  (void)p.putBool(TLSS_NR_KEY_REST, restore);
  p.end();
}

// ── NVS ─────────────────────────────────────────────────────
static void tlssNrLoad() {
  const esp_reset_reason_t rr = esp_reset_reason();
  tlssNrResetReason = (uint8_t)rr;
  tlssNrPowerOnBoot = (rr == ESP_RST_POWERON || rr == ESP_RST_BROWNOUT);
  // 仅断电上电视为刚经历休眠，等待 CHASSIS 出现车端首帧再开窗；软重启/OTA 不盲打。
  tlssNrAsleep = tlssNrPowerOnBoot;

  tlssNrMigrateFromLegacy();
  Preferences p;
  if (!p.begin(TLSS_NR_NS, true)) return;
  tlssNrEnabled = p.getBool(TLSS_NR_KEY_ON, true);
  tlssNrBanned = p.getBool(TLSS_NR_KEY_BAN, false);
  tlssNrRestore = p.getBool(TLSS_NR_KEY_REST, false);
  String hex = p.getString(TLSS_NR_KEY_HEX, "");
  const bool hasLenKey = p.isKey(TLSS_NR_KEY_LEN);
  const uint8_t savedLen = (uint8_t)p.getUChar(TLSS_NR_KEY_LEN, 0u);
  p.end();

  if (hex.length() >= 2 && hex.length() <= 16 && (hex.length() % 2u) == 0u) {
    uint8_t byteCount = (uint8_t)(hex.length() / 2u);
    bool ok = true;
    for (uint8_t i = 0; i < byteCount; i++) {
      auto nib = [](char c) -> int8_t {
        if (c >= '0' && c <= '9') return (int8_t)(c - '0');
        if (c >= 'a' && c <= 'f') return (int8_t)(c - 'a' + 10);
        if (c >= 'A' && c <= 'F') return (int8_t)(c - 'A' + 10);
        return -1;
      };
      const int8_t a = nib(hex[i * 2]), b = nib(hex[i * 2 + 1]);
      if (a < 0 || b < 0) { ok = false; break; }
      tlssNrFrame[i] = (uint8_t)((a << 4) | b);
    }
    if (ok && (tlssNrFrame[0] & 0x3Fu) == TLSS_NR_SELF_DRIVING_BITS) {
      if (savedLen >= 1u && savedLen <= byteCount) {
        byteCount = savedLen;
      } else if (!hasLenKey && byteCount == 8u && tlssNrFrame[6] == 0u && tlssNrFrame[7] == 0u) {
        byteCount = 6u;
      }
      tlssNrFrameLen = byteCount;
      tlssNrFrameValid = true;
    }
  }
  tlssNrPersisted = tlssNrFrameValid && hasLenKey;
  tlssNrLastEchoOk = true;
  tlssNrWindowActive = false;
  tlssNrWindowDone = false;
  tlssNrWindows = 0;
  tlssNrStockHold = false;
}

static void tlssNrPersistFrame() {
  if (tlssNrPersisted || !tlssNrFrameValid || tlssNrFrameLen == 0u || tlssNrFrameLen > 8u) return;
  char hex[17];
  const uint8_t len = tlssNrFrameLen;
  for (uint8_t i = 0; i < len; i++) snprintf(hex + i * 2, 3, "%02X", tlssNrFrame[i]);
  hex[len * 2] = '\0';
  Preferences p;
  if (!p.begin(TLSS_NR_NS, false)) return;
  const size_t n = p.putString(TLSS_NR_KEY_HEX, hex);
  const size_t nl = p.putUChar(TLSS_NR_KEY_LEN, len);
  p.end();
  if (n > 0 && nl > 0) tlssNrPersisted = true;
}

static bool tlssNrPersistFlag(const char *key, bool value) {
  Preferences p;
  if (!p.begin(TLSS_NR_NS, false)) return false;
  const size_t n = p.putBool(key, value);
  p.end();
  return n > 0;
}

// ── 发送：直发 P4_CHASSIS，不依赖 p4CanAllRunning()（远程唤醒不被 BODY/PARTY 阻塞）──
static TlssNrTxResult tlssNrTransmit(const twai_message_t &msg, bool priorityWait = false, bool doubleEcho = false) {
  if (canTxAdministrativeHold) return TLSS_NR_TX_GATED;
  if (!canTxBarrierMutex) return TLSS_NR_TX_BUSY;
  if (priorityWait) __atomic_store_n(&tlssNrPriorityActive, true, __ATOMIC_RELEASE);
  const TickType_t waitTicks = priorityWait ? pdMS_TO_TICKS(4) : 0;
  if (xSemaphoreTake(canTxBarrierMutex, waitTicks) != pdTRUE) {
    if (priorityWait) __atomic_store_n(&tlssNrPriorityActive, false, __ATOMIC_RELEASE);
    return TLSS_NR_TX_BUSY;
  }

  esp_err_t err = ESP_ERR_INVALID_STATE;
  const uint32_t epoch = canTxBarrierState.epoch;
  if (!canTxAdministrativeHold && !canUsbPassive() && twaiReady &&
      p4CanHandles[P4_CHASSIS] && p4CanOnline[P4_CHASSIS] && epoch != 0u &&
      canTxBarrierAllowsMaskedPure(canTxBarrierState, epoch, CAN_TX_FRESH_VH)) {
    twai_message_t tx = msg;
    const TickType_t txWait = doubleEcho ? pdMS_TO_TICKS(1) : 0;
    err = twai_transmit_v2(p4CanHandles[P4_CHASSIS], &tx, txWait);
    if (err == ESP_OK) __atomic_add_fetch(&p4CanTxAccepted[P4_CHASSIS], 1U, __ATOMIC_RELAXED);
    else __atomic_add_fetch(&p4CanTxRejected[P4_CHASSIS], 1U, __ATOMIC_RELAXED);
    if (doubleEcho) {
      const esp_err_t err2 = twai_transmit_v2(p4CanHandles[P4_CHASSIS], &tx, txWait);
      if (err2 == ESP_OK) {
        __atomic_add_fetch(&p4CanTxAccepted[P4_CHASSIS], 1U, __ATOMIC_RELAXED);
        if (err != ESP_OK) err = ESP_OK;
      } else {
        __atomic_add_fetch(&p4CanTxRejected[P4_CHASSIS], 1U, __ATOMIC_RELAXED);
      }
    }
  }

  xSemaphoreGive(canTxBarrierMutex);
  if (priorityWait) __atomic_store_n(&tlssNrPriorityActive, false, __ATOMIC_RELEASE);
  canBTraceRecordTx(&msg, err, CAN_TX_TRACE_SOURCE_TLSSC);
  tlssNrLastErr = (int16_t)err;

  if (err == ESP_OK) return TLSS_NR_TX_OK;
  if (err == ESP_ERR_TIMEOUT) return TLSS_NR_TX_BUSY;
  if (err == ESP_ERR_INVALID_STATE) return TLSS_NR_TX_GATED;
  return TLSS_NR_TX_FAIL;
}

// 由 CAN B RX 路径在检测到静默后恢复时即时唤醒 tlsscNrTask 检查总线活动
static inline void tlsscNrNotifyWake(uint32_t now) {
  (void)now;
  TaskHandle_t h = tlssNrTaskHandle;
  if (h) xTaskNotifyGive(h);
}

// ── 车端 0x331 观察（CAN B 分发表调用）─────────────────────
static void tlsscNrObserve331(const twai_message_t &f) {
  if (!tlssNrProfileSupported()) return;
  if (f.extd || f.rtr || f.data_length_code < 1u) return;
  const uint32_t now = (uint32_t)millis();
  const uint32_t stamp = now ? now : 1u;
  tlssNrStockRx++;
  // Ultra X170 休眠保护：0x331 静默 >=6s 后，需在 2.5s 内收到第 2 帧原厂 0x331 才确认真唤醒
  if (tlssNrStockMs) {
    const uint32_t gap = (uint32_t)(stamp - tlssNrStockMs);
    if (gap >= TLSS_NR_REARM_GAP_MS) {
      tlssNrWakeConfirmPending = true;
    } else if (tlssNrWakeConfirmPending && gap <= 2500u) {
      tlssNrWakeConfirmPending = false;
    }
  } else {
    tlssNrWakeConfirmPending = false;
  }
  tlssNrStockMs = stamp;
  // 车端正在发 0x331：补发主动让位（不销毁窗口，静默满 6s 后再接管）
  tlssNrStockHold = true;

  portENTER_CRITICAL(&serviceSettingsMux);
  const uint8_t crMode = chinaRestoreMode;
  portEXIT_CRITICAL(&serviceSettingsMux);

  uint8_t patched[8] = {};
  const uint8_t n = f.data_length_code > 8u ? 8u : f.data_length_code;
  memcpy(patched, f.data, n);
  patched[0] = chinaRestorePatchByte0(f.data[0], crMode);
  const bool stockUnpatched = (patched[0] != f.data[0]);
  tlssNrStockUnpatched = stockUnpatched;

  // 1) 对齐 Ultra：零延迟双回显（twai_transmit_v2 x2），提高单帧覆写成功率
  const bool restoreActive = tlssNrRestoreActive();
  if (restoreActive && !canUsbPassive()) {
    if (!stockUnpatched) {
      tlssNrEchoAlready++;
      tlssNrLastEchoOk = true;
    } else {
      twai_message_t out = f;
      out.flags = 0;
      memcpy(out.data, patched, n);
      out.data_length_code = n;
      const TlssNrTxResult r = tlssNrTransmit(out, true, true);
      if (r == TLSS_NR_TX_OK) {
        tlssNrEchoOk++;
        tlssNrLastEchoOk = true;
      } else {
        tlssNrLastEchoOk = false;
        if (r == TLSS_NR_TX_FAIL) tlssNrEchoFail++;
        TaskHandle_t h = tlssNrTaskHandle;
        if (h) xTaskNotifyGive(h);
      }
    }
  }

  // 2) 更新 RAM 缓存并标记后台落盘（绝不在 CAN B RX 线程里直接写 Flash）
  portENTER_CRITICAL(&tlssNrStateMux);
  const bool changed = !tlssNrFrameValid || (tlssNrFrameLen != n) ||
                       memcmp(tlssNrFrame, patched, n) != 0;
  if (changed) {
    memcpy(tlssNrFrame, patched, n);
    tlssNrFrameLen = n;
    tlssNrFrameValid = true;
    if (tlssNrEnabled && !tlssNrPersisted) {
      tlssNrPersistPending = true;
    }
  }
  portEXIT_CRITICAL(&tlssNrStateMux);
}

// ── 休眠 / 唤醒检测（监控 CHASSIS 真实 RX 计数）───────────────
static bool tlssNrTrackBus(uint32_t now) {
  if (!p4CanOnline[P4_CHASSIS] || !p4CanHandles[P4_CHASSIS]) {
    tlssNrLastTickMs = 0;
    tlssNrQuietSinceMs = 0;
    return false;
  }
  const uint32_t cnt = __atomic_load_n(&p4CanRxCount[P4_CHASSIS], __ATOMIC_RELAXED);
  if (tlssNrLastTickMs == 0u || (uint32_t)(now - tlssNrLastTickMs) > TLSS_NR_TICK_GAP_MS) {
    tlssNrLastRxCount = cnt;
    tlssNrQuietSinceMs = now ? now : 1u;
    tlssNrLastTickMs = now ? now : 1u;
    return false;
  }
  tlssNrLastTickMs = now ? now : 1u;

  if (cnt != tlssNrLastRxCount) {
    tlssNrLastRxCount = cnt;
    tlssNrQuietSinceMs = 0;
    tlssNrLastBusMs = now ? now : 1u;
    if (tlssNrAsleep) {
      tlssNrAsleep = false;
      tlssNrWakeCount++;
      const bool stockSeen = tlssNrStockMs && (uint32_t)(now - tlssNrStockMs) < TLSS_NR_SLEEP_MS;
      if (tlssNrEnabled && tlssNrRestoreActive() && tlssNrProfileSupported() && !stockSeen) {
        tlssNrArm((tlssNrWakeCount == 1u && tlssNrPowerOnBoot)
                      ? TLSS_NR_ARM_POWERON : TLSS_NR_ARM_WAKE, now);
      }
    }
    return true;
  }
  if (tlssNrQuietSinceMs == 0u) tlssNrQuietSinceMs = now ? now : 1u;
  const uint32_t quiet = (uint32_t)(now - tlssNrQuietSinceMs);
  if (tlssNrWindowActive && quiet >= TLSS_NR_DEAD_MS) tlssNrEnd(TLSS_NR_END_BUS_QUIET);
  if (!tlssNrAsleep && quiet >= TLSS_NR_SLEEP_MS) tlssNrAsleep = true;
  return false;
}

// 窗口结束后，若总线活着（<1s 有帧）但 0x331 静默 >=6s（车机单独二次重启），有界重开窗（最多 3 次）
static void tlssNrMaybeRearm(uint32_t now) {
  if (!tlssNrEnabled || !tlssNrRestoreActive() || !tlssNrProfileSupported()) return;
  if (!tlssNrFrameValid) return;
  if (tlssNrWindows >= TLSS_NR_MAX_WINDOWS) return;
  if (tlssNrStockRx == 0u) return;
  if (tlssNrLastBusMs == 0u || (uint32_t)(now - tlssNrLastBusMs) > TLSS_NR_BUS_ALIVE_MS) return;
  if (tlssNrStockMs == 0u || (uint32_t)(now - tlssNrStockMs) < TLSS_NR_REARM_GAP_MS) return;
  tlssNrArm(TLSS_NR_ARM_REARM, now);
}

// ── 周期补发（独立高优任务：仅在 0x331 静默窗口内按 50/20/10 Hz 补发）──
static void tlsscNrTick() {
  const uint32_t now = (uint32_t)millis();
  tlssNrTrackBus(now);

  // 唤醒高速期结束后安全落盘 NVS（每轮上电最多 1 次）
  if (tlssNrPersistPending && !tlssNrPersisted &&
      (!tlssNrWindowActive || (uint32_t)(now - tlssNrArmedMs) >= TLSS_NR_WAKE_FAST_MS)) {
    tlssNrPersistPending = false;
    tlssNrPersistFrame();
  }

  if (tlssNrWakeConfirmPending) return;
  if (!tlssNrWindowActive) {
    tlssNrMaybeRearm(now);
    return;
  }
  if (!tlssNrEnabled || !tlssNrRestoreActive() || !tlssNrProfileSupported()) {
    tlssNrEnd(TLSS_NR_END_DISABLED);
    return;
  }

  portENTER_CRITICAL(&tlssNrStateMux);
  const uint32_t armedMs = tlssNrArmedMs;
  const uint16_t burst = tlssNrBurst;
  const bool valid = tlssNrFrameValid;
  const uint8_t flen = tlssNrFrameLen;
  uint8_t frameCopy[8] = {};
  if (valid) memcpy(frameCopy, tlssNrFrame, 8);
  portEXIT_CRITICAL(&tlssNrStateMux);

  const uint32_t elapsed = (uint32_t)(now - armedMs);
  if (elapsed > TLSS_NR_WINDOW_MS) { tlssNrEnd(TLSS_NR_END_TIMEOUT); return; }
  if (burst >= TLSS_NR_MAX_FRAMES) { tlssNrEnd(TLSS_NR_END_MAX); return; }
  if (!valid || flen == 0u) { tlssNrReplaySkip++; return; }

  // 车端正在发 0x331 时主动让位给零延迟逐帧回显，满 6s 静默才补发，杜绝交替注入
  if (tlssNrStockMs && tlssNrLastEchoOk && (uint32_t)(now - tlssNrStockMs) < TLSS_NR_STOCK_QUIET_MS) {
    tlssNrStockHold = true;
    tlssNrStockYield++;
    return;
  }
  tlssNrStockHold = false;

  if (canUsbPassive() || canTxAdministrativeHold || !twaiReady) return;
  const uint32_t period = tlssNrCurrentPeriodMs(elapsed);
  if (tlssNrLastReplayMs && (uint32_t)(now - tlssNrLastReplayMs) < period) return;

  twai_message_t out = {};
  out.identifier = TLSS_NR_ID;
  out.extd = 0;
  out.rtr = 0;
  out.data_length_code = flen;
  memcpy(out.data, frameCopy, flen);

  const TlssNrTxResult r = tlssNrTransmit(out, true);
  if (r == TLSS_NR_TX_BUSY) {
    tlssNrReplayBusy++;
    return;
  }
  if (r == TLSS_NR_TX_GATED) { tlssNrReplaySkip++; return; }

  tlssNrLastReplayMs = now ? now : 1u;
  portENTER_CRITICAL(&tlssNrStateMux);
  tlssNrBurst++;
  portEXIT_CRITICAL(&tlssNrStateMux);
  if (r == TLSS_NR_TX_OK) tlssNrReplayOk++;
  else tlssNrReplayFail++;
}

static void tlsscNrTask(void *) {
  tlssNrTaskHandle = xTaskGetCurrentTaskHandle();
  for (;;) {
    tlsscNrTick();
    const uint32_t now = (uint32_t)millis();
    const uint32_t waitMs = tlssNrWindowActive
                                ? tlssNrCurrentPeriodMs((uint32_t)(now - tlssNrArmedMs))
                                : TLSS_NR_PERIOD_MS;
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(waitMs));
  }
}

// ── 开关写入 ─────────────────────────────────────────────────
static bool tlssNrSet(const char *key, bool value, const char *&note) {
  note = "applied";
  if (!key) { note = "bad-key"; return false; }
  const bool isOn = strcmp(key, "on") == 0;
  const bool isBan = strcmp(key, "banned") == 0;
  const bool isRes = strcmp(key, "restore") == 0;
  if (!isOn && !isBan && !isRes) { note = "bad-key"; return false; }
  if ((isBan || isRes) && !tlssNrProfileSupported()) {
    note = "profile-unsupported";
    return false;
  }

  const char *nvsKey = isOn ? TLSS_NR_KEY_ON : (isBan ? TLSS_NR_KEY_BAN : TLSS_NR_KEY_REST);
  if (!tlssNrPersistFlag(nvsKey, value)) { note = "nvs-write-failed"; return false; }

  if (isOn) tlssNrEnabled = value;
  else if (isBan) tlssNrBanned = value;
  else tlssNrRestore = value;

  if (!value && isOn) {
    tlssNrEnd(TLSS_NR_END_DISABLED);
  } else if (value && tlssNrFrameValid && !tlssNrPersisted) {
    tlssNrPersistPending = true;
  }
  return true;
}

static bool tlssNrClearCache(const char *&note) {
  note = "cleared";
  Preferences p;
  if (!p.begin(TLSS_NR_NS, false)) { note = "nvs-open-failed"; return false; }
  const size_t n = p.remove(TLSS_NR_KEY_HEX);
  p.remove(TLSS_NR_KEY_LEN);
  p.end();
  portENTER_CRITICAL(&tlssNrStateMux);
  memset(tlssNrFrame, 0, sizeof(tlssNrFrame));
  tlssNrFrameLen = 0;
  tlssNrFrameValid = false;
  tlssNrPersisted = false;
  tlssNrPersistPending = false;
  tlssNrBurst = 0;
  portEXIT_CRITICAL(&tlssNrStateMux);
  if (n == 0) { note = "nothing-to-clear"; return true; }
  return true;
}

static const char *tlssNrArmName(uint8_t r) {
  switch (r) {
    case TLSS_NR_ARM_POWERON: return "poweron";
    case TLSS_NR_ARM_WAKE:    return "wake";
    case TLSS_NR_ARM_REARM:   return "rearm";
    default:                  return "none";
  }
}

static const char *tlssNrEndName(uint8_t r) {
  switch (r) {
    case TLSS_NR_END_STOCK:     return "stock";
    case TLSS_NR_END_TIMEOUT:   return "timeout";
    case TLSS_NR_END_MAX:       return "max-frames";
    case TLSS_NR_END_DISABLED:  return "disabled";
    case TLSS_NR_END_BUS_QUIET: return "bus-quiet";
    default:                    return "";
  }
}

// ── 状态 JSON ────────────────────────────────────────────────
static String tlsscNrStatusJson() {
  const uint32_t now = (uint32_t)millis();
  const bool profileOk = tlssNrProfileSupported();
  const bool restoreOn = tlssNrRestoreActive();
  const bool prereq = restoreOn && profileOk;
  String j = "{";
  j += "\"enabled\":"; j += tlssNrEnabled ? "true" : "false";
  j += ",\"banned\":";  j += (tlssNrBanned || restoreOn) ? "true" : "false";
  j += ",\"restore\":"; j += restoreOn ? "true" : "false";
  j += ",\"profileOk\":"; j += profileOk ? "true" : "false";
  j += ",\"prereq\":";  j += prereq ? "true" : "false";
  j += ",\"cacheValid\":"; j += tlssNrFrameValid ? "true" : "false";
  j += ",\"cacheHex\":\"";
  if (tlssNrFrameValid)
    for (uint8_t i = 0; i < tlssNrFrameLen; i++) {
      char b[3];
      snprintf(b, sizeof(b), "%02X", tlssNrFrame[i]);
      j += b;
    }
  j += "\",\"stockRx\":";     j += String((unsigned long)tlssNrStockRx);
  j += ",\"stockMs\":";       j += String((unsigned long)tlssNrStockMs);
  j += ",\"replayOk\":";      j += String((unsigned long)tlssNrReplayOk);
  j += ",\"replayFail\":";    j += String((unsigned long)tlssNrReplayFail);
  j += ",\"replayBusy\":";    j += String((unsigned long)tlssNrReplayBusy);
  j += ",\"replaySkip\":";    j += String((unsigned long)tlssNrReplaySkip);
  j += ",\"stockYield\":";    j += String((unsigned long)tlssNrStockYield);
  j += ",\"echoOk\":";        j += String((unsigned long)tlssNrEchoOk);
  j += ",\"echoAlready\":";   j += String((unsigned long)tlssNrEchoAlready);
  j += ",\"echoFail\":";      j += String((unsigned long)tlssNrEchoFail);
  j += ",\"burst\":";         j += String((unsigned)tlssNrBurst);
  j += ",\"wakeRearms\":";    j += String((unsigned long)tlssNrWakeRearms);
  j += ",\"windows\":";       j += String((unsigned)tlssNrWindows);
  j += ",\"windowActive\":";  j += tlssNrWindowActive ? "true" : "false";
  j += ",\"windowDone\":";    j += tlssNrWindowDone ? "true" : "false";
  j += ",\"stockHold\":";     j += tlssNrStockHold ? "true" : "false";
  j += ",\"asleep\":";        j += tlssNrAsleep ? "true" : "false";
  j += ",\"wakeCount\":";     j += String((unsigned long)tlssNrWakeCount);
  j += ",\"powerOnBoot\":";   j += tlssNrPowerOnBoot ? "true" : "false";
  j += ",\"resetReason\":";   j += String((unsigned)tlssNrResetReason);
  j += ",\"armReason\":\"";   j += tlssNrArmName(tlssNrArmReason);
  j += "\",\"endReason\":\""; j += tlssNrEndName(tlssNrEndReason);
  j += "\",\"lastMs\":";      j += String((unsigned long)tlssNrLastReplayMs);
  j += ",\"lastErr\":";       j += String((int)tlssNrLastErr);
  j += ",\"lastErrName\":\"";
  switch ((uint16_t)tlssNrLastErr) {
    case 0:     j += "OK"; break;
    case 0x107: j += "TX-busy"; break;
    case 0x103: j += "gate-closed"; break;
    case 0x10B: j += "send-failed"; break;
    default:    j += "other"; break;
  }
  j += "\"";
  uint32_t left = 0;
  if (tlssNrWindowActive && tlssNrArmedMs != 0u && (uint32_t)(now - tlssNrArmedMs) <= TLSS_NR_WINDOW_MS)
    left = (TLSS_NR_WINDOW_MS - (uint32_t)(now - tlssNrArmedMs)) / 1000u;
  j += ",\"windowLeft\":";     j += String((unsigned long)left);
  j += ",\"windowMs\":";       j += String((unsigned long)TLSS_NR_WINDOW_MS);
  j += ",\"maxFrames\":";      j += String((unsigned)TLSS_NR_MAX_FRAMES);
  j += ",\"bootCanReadyMs\":"; j += String((unsigned long)tlssNrBootCanReadyMs);
  j += ",\"parkedFast\":false";
  j += ",\"epoch\":\"";        j += canTxEpochSnapshot() ? "live" : "boot";
  j += "\"}";
  return j;
}
