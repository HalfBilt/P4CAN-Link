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
#define TLSS_NR_KEY_PROF    "prof"      // 缓存绑定的车型 ID，换车自动失效
#define TLSS_NR_KEY_DRVLOCK "drvLock"   // 行车挡(D/R/N)禁止改写 0x331（防行车途中车机重启）
#define TLSS_NR_KEY_COLDBST "coldBst"   // 兼容旧字段（由 burstMode != 0 派生）
#define TLSS_NR_KEY_PARKBST "parkBst"   // P 挡 100ms 周期保活（可选，默认关）
#define TLSS_NR_KEY_LONGTAIL "longTail" // 60 秒三段阶梯长尾压制开关（12~60s @ 10Hz 兜底慢启动 MCU，默认开）
#define TLSS_NR_KEY_SILWAKE  "silWake"  // 0x331 独立静默唤醒触发开关（>=15s 无 0x331 后再现即重开压制窗，防常电漏触发，默认开）
#define TLSS_NR_KEY_WINSEC  "winSec"    // 保留兼容字段
#define TLSS_NR_KEY_BSTMODE "bstMode"   // 冷启动/唤醒抢发策略（0=关闭仅跟发, 1=首帧双发1次, 2=首帧高频, 3=开机立即高频）

static constexpr uint16_t TLSS_NR_WINDOW_SEC_MIN    = 15u;
static constexpr uint16_t TLSS_NR_WINDOW_SEC_MAX    = 120u;
static constexpr uint16_t TLSS_NR_WINDOW_SEC_DEF    = 60u;
static constexpr uint32_t TLSS_NR_PERIOD_MS         = 50u;     // 空闲轮询周期 50ms，缩短唤醒响应延迟
static constexpr uint32_t TLSS_NR_WAKE_PERIOD_MS    = 20u;     // 阶段1高频压制：20ms (50 Hz)
static constexpr uint32_t TLSS_NR_BURST_PERIOD_MS   = 50u;     // 阶段2中高频压制：50ms (20 Hz)
static constexpr uint32_t TLSS_NR_LONGTAIL_PERIOD_MS= 100u;    // 阶段3长尾兜底：100ms (10 Hz)
static constexpr uint32_t TLSS_NR_BURST_STAGE1_MS   = 2500u;   // 前 2.5s @ 50Hz，2.5~12s @ 20Hz
static constexpr uint32_t TLSS_NR_BURST_FAST_MS     = 12000u;  // 12s 高频压制窗
static constexpr uint32_t TLSS_NR_BURST_LONGTAIL_MS = 60000u;  // 60s 三段阶梯长尾总窗（开启 longTail 时）
static constexpr uint32_t TLSS_NR_WAKE_FAST_MS      = 15000u;
static constexpr uint32_t TLSS_NR_331_SILENT_WAKE_MS= 15000u;  // 0x331 自身静默 >=15s 后再现视为唤醒
static constexpr uint32_t TLSS_NR_STOCK_QUIET_MS    = 6000u;   // 车端 0x331 静默满 6s 才重开窗
static constexpr uint32_t TLSS_NR_REARM_GAP_MS      = 6000u;   // 窗口结束后总线活跃但 0x331 静默 6s = 车机二次重启
static constexpr uint8_t  TLSS_NR_MAX_WINDOWS       = 3u;      // 单次上电周期最多开窗次数
static constexpr uint32_t TLSS_NR_BUS_ALIVE_MS      = 1000u;   // CHASSIS 1s 内有新帧视为车辆清醒
static constexpr uint32_t TLSS_NR_SLEEP_MS          = 10000u;  // CHASSIS 安静 >=10s 视为车辆休眠
static constexpr uint32_t TLSS_NR_DEAD_MS           = 3000u;   // 放宽至 3s：防止开门分段唤醒的 1~2s 间隙误杀抢发窗
static constexpr uint32_t TLSS_NR_TICK_GAP_MS       = 500u;    // tick 间隔超 500ms 重置安静计时
static constexpr uint32_t TLSS_NR_REINFORCE_GAP_MS  = 60u;     // 非行车挡下原厂 0x331 回显后 +60ms / +120ms 补强
static constexpr uint8_t  TLSS_NR_REINFORCE_SHOTS   = 2u;
static constexpr uint32_t TLSS_NR_PARK_BURST_MS     = 100u;    // 可选 P 挡 100ms (10Hz) 周期保活
static constexpr uint8_t  TLSS_NR_ECHO_SLOTS        = 12u;     // 12 槽 25ms 软件自发回声过滤器
static constexpr uint32_t TLSS_NR_ECHO_WINDOW_MS    = 25u;
static constexpr uint16_t TLSS_NR_ID                = 0x331u;
static constexpr uint8_t  TLSS_NR_SELF_DRIVING_BITS = 0x1Bu;   // byte0 低 6 位（默认 0x1B）

enum TlssNrBurstMode : uint8_t {
  TLSS_NR_BURST_OFF        = 0, // 关闭（仅原车0x331跟发）
  TLSS_NR_BURST_FIRST_ONCE = 1, // 收到首帧抢发1次
  TLSS_NR_BURST_FIRST_3S   = 2, // 收到首帧抢发持续3秒
  TLSS_NR_BURST_BOOT_3S    = 3, // 开机立即抢发持续3秒
};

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
  TLSS_NR_END_DRIVE_LOCK = 6,
};

// TX 结果：把「锁忙 / 门未开」与「真发失败」分开，避免页面上出现假失败。
enum TlssNrTxResult : uint8_t {
  TLSS_NR_TX_OK = 0,
  TLSS_NR_TX_BUSY,    // 屏障锁被别的注入短暂占用（让位，非失败）
  TLSS_NR_TX_GATED,   // epoch/屏障/挂起/被动 未放行
  TLSS_NR_TX_FAIL     // 真正入队失败
};

struct TlssNrEchoSlot {
  uint32_t ms;
  uint8_t  dlc;
  uint8_t  data[8];
};

static volatile bool tlssNrEnabled = true;      // 防重启护航默认开启（原厂回显 + 200ms×3 补强）
static volatile bool tlssNrBanned = false;      // 被封车辆默认关闭
static volatile bool tlssNrRestore = false;     // TLSSC 恢复默认关闭
static volatile bool tlssNrDriveLock = true;    // D/R/N 行车挡禁止改写 0x331（默认开启）
static volatile uint8_t tlssNrBurstMode = TLSS_NR_BURST_BOOT_3S; // 默认 3=开机立即抢发（阶梯高频压制）
static volatile bool tlssNrColdBurst = true;    // 派生标志：tlssNrBurstMode != TLSS_NR_BURST_OFF
static volatile bool tlssNrParkBurst = false;   // 可选 P 挡 100ms 周期保活（默认关闭）
static volatile bool tlssNrLongTail = true;     // 60 秒三段阶梯长尾压制开关（默认开启）
static volatile bool tlssNrSilentWake = true;   // 0x331 独立静默 >=15s 唤醒触发开关（默认开启）
static volatile uint16_t tlssNrWindowSec = TLSS_NR_WINDOW_SEC_DEF; // 保留兼容字段

static uint8_t tlssNrFrame[8] = {};             // 缓存的 0x331（已补丁）
static volatile uint8_t tlssNrFrameLen = 0;
static volatile bool tlssNrFrameValid = false;
static volatile bool tlssNrPersisted = false;      // 本轮上电是否已写过 NVS
static volatile bool tlssNrPersistPending = false; // 延迟由后台任务落盘，绝不阻塞 CAN B RX 线程
static volatile bool tlssNrStockUnpatched = false;

// 12 槽 25ms 软件自发回声环形缓冲（防止硬件自发回声误判为车端原厂 0x331）
static TlssNrEchoSlot tlssNrEchoRing[TLSS_NR_ECHO_SLOTS] = {};
static uint8_t tlssNrEchoHead = 0;

// 休眠 / 唤醒追踪（只在 tlsscNrTask 里读写）
static bool tlssNrPowerOnBoot = false;
static bool tlssNrBootArmedOnce = false;
static bool tlssNrAsleep = false;
static uint32_t tlssNrQuietSinceMs = 0;
static uint32_t tlssNrLastTickMs = 0;
static uint32_t tlssNrLastRxCount = 0;
static uint8_t  tlssNrResetReason = 0;
static volatile uint32_t tlssNrWakeCount = 0;

// 窗口状态与事件驱动补强
static volatile bool     tlssNrWindowActive = false;
static volatile bool     tlssNrWindowDone = false;
static volatile uint8_t  tlssNrArmReason = TLSS_NR_ARM_NONE;
static volatile uint8_t  tlssNrEndReason = TLSS_NR_END_NONE;
static volatile uint8_t  tlssNrWindows = 0;
static volatile bool     tlssNrStockHold = false;
static volatile bool     tlssNrWakeConfirmPending = false; // Ultra X170 休眠防误唤醒：静默 >=6s 后需 2.5s 内见第 2 帧原厂 0x331 才确认清醒
static volatile uint32_t tlssNrLastBusMs = 0;
static volatile uint8_t  tlssNrRetryLeft = 0;              // 原厂 0x331 后 +200ms x3 事件补强剩余次数
static volatile uint32_t tlssNrNextRetryMs = 0;
static volatile uint32_t tlssNrLastParkBurstMs = 0;

// 统计
static volatile uint32_t tlssNrStockRx = 0;   // 车端 0x331 帧数
static volatile uint32_t tlssNrStockMs = 0;   // 最近一次车端 0x331 时刻
static volatile uint32_t tlssNrWakeRearms = 0;
static volatile uint32_t tlssNrReplayOk = 0;
static volatile uint32_t tlssNrReplayFail = 0;
static volatile uint32_t tlssNrReplayBusy = 0;
static volatile uint32_t tlssNrReplaySkip = 0;
static volatile uint32_t tlssNrStockYield = 0;
static volatile uint32_t tlssNrEchoOk = 0;       // 读改重发成功
static volatile uint32_t tlssNrEchoAlready = 0;  // 车端已是目标字节跳过重发
static volatile uint32_t tlssNrEchoFail = 0;
static volatile uint32_t tlssNrEchoFiltered = 0; // 25ms 软件回声过滤器拦截次数
static volatile uint32_t tlssNrReinforceOk = 0;  // +60ms x2 事件补强成功
static volatile uint32_t tlssNrParkBurstOk = 0;  // P 挡 100ms 周期保活成功
static volatile uint32_t tlssNrSilentWakeCnt = 0;// 0x331 独立静默唤醒触发次数
static volatile uint32_t tlssNrDriveBlocked = 0; // 行车挡锁止拦截次数
static volatile uint32_t tlssNrLastReplayMs = 0;
static volatile int16_t  tlssNrLastErr = 0;      // esp_err_t 用 int16_t，int8_t 会截断
static volatile uint32_t tlssNrArmedMs = 0;      // 窗口起点
static volatile uint16_t tlssNrBurst = 0;        // 本轮已补发帧数
static volatile bool tlssNrLastEchoOk = true;
static volatile bool tlssNrPriorityActive = false; // 仅在 0x331 实际占锁发送的瞬间置 true
static volatile uint32_t tlssNrBootCanReadyMs = 0; // CAN-First 冷启动就绪耗时 (ms)
static TaskHandle_t tlssNrTaskHandle = nullptr;
static portMUX_TYPE tlssNrStateMux = portMUX_INITIALIZER_UNLOCKED;

// 定义于 door_hazard.h：全门关闭且座舱确认无人时返回 true，供 P 挡 0x331 保活主动让路以保障 OBD 休眠
static bool doorHazardCabinIdleForSleep(uint32_t now);

// 行车挡判定（借鉴 ESP32-P4-3Can isNonDrivingGear）：仅已知为 R/N/D 挡时锁止；冷上电挡位未知或 P 挡时放行。
static inline bool tlssNrIsDrivingGear(uint32_t now) {
  uint8_t gearRaw = TESLA_GEAR_INVALID;
  portENTER_CRITICAL(&stateMux);
  const bool valid = r79FreshGearRawLocked(now, gearRaw);
  portEXIT_CRITICAL(&stateMux);
  return valid && (gearRaw == TESLA_GEAR_R || gearRaw == TESLA_GEAR_N || gearRaw == TESLA_GEAR_D);
}

static inline void tlssNrEchoRecord(const uint8_t *data, uint8_t dlc, uint32_t now) {
  if (!data || dlc == 0u || dlc > 8u) return;
  portENTER_CRITICAL(&tlssNrStateMux);
  TlssNrEchoSlot &s = tlssNrEchoRing[tlssNrEchoHead];
  s.ms = now ? now : 1u;
  s.dlc = dlc;
  memcpy(s.data, data, dlc);
  tlssNrEchoHead = (uint8_t)((tlssNrEchoHead + 1u) % TLSS_NR_ECHO_SLOTS);
  portEXIT_CRITICAL(&tlssNrStateMux);
}

static inline bool tlssNrIsEcho(const uint8_t *data, uint8_t dlc, uint32_t now) {
  if (!data || dlc == 0u || dlc > 8u) return false;
  bool matched = false;
  portENTER_CRITICAL(&tlssNrStateMux);
  for (uint8_t i = 0; i < TLSS_NR_ECHO_SLOTS; ++i) {
    const TlssNrEchoSlot &s = tlssNrEchoRing[i];
    if (s.ms != 0u && s.dlc == dlc && (uint32_t)(now - s.ms) <= TLSS_NR_ECHO_WINDOW_MS &&
        memcmp(s.data, data, dlc) == 0) {
      matched = true;
      break;
    }
  }
  portEXIT_CRITICAL(&tlssNrStateMux);
  return matched;
}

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

static inline uint8_t tlssNrClampBurstMode(uint8_t m) {
  return (m <= TLSS_NR_BURST_BOOT_3S) ? m : (uint8_t)TLSS_NR_BURST_OFF;
}
static inline const char *tlssNrBurstModeName(uint8_t m) {
  switch (m) {
    case TLSS_NR_BURST_FIRST_ONCE: return "first-once";
    case TLSS_NR_BURST_FIRST_3S:   return "first-3s";
    case TLSS_NR_BURST_BOOT_3S:    return "boot-3s";
    default:                       return "off";
  }
}
static inline uint16_t tlssNrClampWindowSec(uint16_t sec) {
  if (sec < TLSS_NR_WINDOW_SEC_MIN) return TLSS_NR_WINDOW_SEC_MIN;
  if (sec > TLSS_NR_WINDOW_SEC_MAX) return TLSS_NR_WINDOW_SEC_MAX;
  return sec;
}
static inline uint32_t tlssNrWindowMs() {
  // 模式 1 首帧双发 1 次；模式 2/3：开 longTail 为 60s 三段阶梯，关 longTail 为 12s 两段阶梯
  return tlssNrLongTail ? TLSS_NR_BURST_LONGTAIL_MS : TLSS_NR_BURST_FAST_MS;
}
static inline uint16_t tlssNrMaxFrames() {
  if (tlssNrBurstMode == TLSS_NR_BURST_FIRST_ONCE) return 1u;
  // 12s: 125+190=315(上限360)；60s: 125+190+480=795(上限860)
  return tlssNrLongTail ? 860u : 360u;
}
static inline uint32_t tlssNrCurrentPeriodMs(uint32_t elapsedMs) {
  if (elapsedMs < TLSS_NR_BURST_STAGE1_MS) return TLSS_NR_WAKE_PERIOD_MS;
  if (elapsedMs < TLSS_NR_BURST_FAST_MS)   return TLSS_NR_BURST_PERIOD_MS;
  return TLSS_NR_LONGTAIL_PERIOD_MS;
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
  tlssNrWakeConfirmPending = false;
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
  tlssNrDriveLock = p.getBool(TLSS_NR_KEY_DRVLOCK, true);
  tlssNrBurstMode = tlssNrClampBurstMode(p.getUChar(TLSS_NR_KEY_BSTMODE, TLSS_NR_BURST_BOOT_3S));
  tlssNrColdBurst = (tlssNrBurstMode != TLSS_NR_BURST_OFF);
  if (tlssNrBurstMode == TLSS_NR_BURST_FIRST_ONCE || tlssNrBurstMode == TLSS_NR_BURST_FIRST_3S) {
    tlssNrAsleep = true; // 收到 CHASSIS 首帧即触发对应首帧抢发
  }
  tlssNrParkBurst = p.getBool(TLSS_NR_KEY_PARKBST, false);
  tlssNrLongTail = p.getBool(TLSS_NR_KEY_LONGTAIL, true);
  tlssNrSilentWake = p.getBool(TLSS_NR_KEY_SILWAKE, true);
  tlssNrWindowSec = tlssNrClampWindowSec(p.getUShort(TLSS_NR_KEY_WINSEC, TLSS_NR_WINDOW_SEC_DEF));
  String hex = p.getString(TLSS_NR_KEY_HEX, "");
  const bool hasLenKey = p.isKey(TLSS_NR_KEY_LEN);
  const uint8_t savedLen = (uint8_t)p.getUChar(TLSS_NR_KEY_LEN, 0u);
  const uint8_t savedProf = (uint8_t)p.getUChar(TLSS_NR_KEY_PROF, 0u);
  p.end();

  const bool profMatches = (savedProf == 0u || activeVehicleProfile == 0u || savedProf == activeVehicleProfile);
  if (profMatches && hex.length() >= 2 && hex.length() <= 16 && (hex.length() % 2u) == 0u) {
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
    if (ok) {
      // 修复旧版冷启动硬编码 0x1B 缺陷：兼容 0x1B / 0x12 / low3=3 / low3=2，并按当前补丁模式同步 byte0
      portENTER_CRITICAL(&serviceSettingsMux);
      const uint8_t crMode = chinaRestoreMode;
      portEXIT_CRITICAL(&serviceSettingsMux);
      tlssNrFrame[0] = chinaRestorePatchByte0(tlssNrFrame[0], crMode);
      if (savedLen >= 1u && savedLen <= byteCount) {
        byteCount = savedLen;
      } else if (!hasLenKey && byteCount == 8u && tlssNrFrame[6] == 0u && tlssNrFrame[7] == 0u) {
        byteCount = 6u;
      }
      tlssNrFrameLen = byteCount;
      tlssNrFrameValid = true;
    }
  }
  tlssNrPersisted = tlssNrFrameValid && hasLenKey && (savedProf == activeVehicleProfile);
  tlssNrLastEchoOk = true;
  tlssNrWindowActive = false;
  tlssNrWindowDone = false;
  tlssNrWindows = 0;
  tlssNrStockHold = false;
  tlssNrRetryLeft = 0;
  tlssNrNextRetryMs = 0;
}

static void tlssNrOnModeChanged() {
  portENTER_CRITICAL(&serviceSettingsMux);
  const uint8_t crMode = chinaRestoreMode;
  portEXIT_CRITICAL(&serviceSettingsMux);
  portENTER_CRITICAL(&tlssNrStateMux);
  if (tlssNrFrameValid && tlssNrFrameLen >= 1u) {
    tlssNrFrame[0] = chinaRestorePatchByte0(tlssNrFrame[0], crMode);
    tlssNrPersisted = false;
    tlssNrPersistPending = true;
  }
  portEXIT_CRITICAL(&tlssNrStateMux);
  TaskHandle_t h = tlssNrTaskHandle;
  if (h) xTaskNotifyGive(h);
}

static void tlssNrPersistFrame() {
  if (tlssNrPersisted || !tlssNrFrameValid || tlssNrFrameLen == 0u || tlssNrFrameLen > 8u) return;
  char hex[17];
  uint8_t len = 0u;
  uint8_t copy[8] = {};
  portENTER_CRITICAL(&tlssNrStateMux);
  len = tlssNrFrameLen;
  if (len > 8u) len = 8u;
  memcpy(copy, tlssNrFrame, len);
  portEXIT_CRITICAL(&tlssNrStateMux);
  if (len == 0u) return;
  for (uint8_t i = 0; i < len; i++) snprintf(hex + i * 2, 3, "%02X", copy[i]);
  hex[len * 2] = '\0';
  bool persistedNow = false;
  {
    UltraStorageGuard guard;
    if (!guard) return;
    Preferences p;
    if (!p.begin(TLSS_NR_NS, false)) return;
    const size_t n = p.putString(TLSS_NR_KEY_HEX, hex);
    const size_t nl = p.putUChar(TLSS_NR_KEY_LEN, len);
    const size_t np = p.putUChar(TLSS_NR_KEY_PROF, activeVehicleProfile);
    p.end();
    if (n > 0 && nl > 0 && np > 0) {
      tlssNrPersisted = true;
      persistedNow = true;
    }
  }
  if (persistedNow) ultraFastBootInvalidate();
}

static bool tlssNrPersistFlag(const char *key, bool value) {
  bool ok = false;
  {
    UltraStorageGuard guard;
    if (!guard) return false;
    Preferences p;
    if (!p.begin(TLSS_NR_NS, false)) return false;
    const size_t n = p.putBool(key, value);
    p.end();
    ok = (n > 0);
  }
  if (ok) ultraFastBootInvalidate();
  return ok;
}

// ── 发送：直发 P4_CHASSIS，不依赖 p4CanAllRunning()（远程唤醒不被 BODY/PARTY 阻塞）──
static TlssNrTxResult tlssNrTransmit(const twai_message_t &msg, bool priorityWait = false, bool doubleEcho = false, bool bypassFresh = false) {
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
  if (!canTxAdministrativeHold && !canUsbPassive() && twaiReady && !p4CanAnyRoleMismatch() &&
      p4CanHandles[P4_CHASSIS] && p4CanOnline[P4_CHASSIS] && epoch != 0u &&
      (bypassFresh || canTxBarrierAllowsMaskedPure(canTxBarrierState, epoch, CAN_TX_FRESH_VH))) {
    twai_message_t tx = msg;
    const TickType_t txWait = doubleEcho ? pdMS_TO_TICKS(1) : 0;
    err = twai_transmit_v2(p4CanHandles[P4_CHASSIS], &tx, txWait);
    if (err == ESP_OK) {
      __atomic_add_fetch(&p4CanTxAccepted[P4_CHASSIS], 1U, __ATOMIC_RELAXED);
      tlssNrEchoRecord(tx.data, tx.data_length_code, (uint32_t)millis());
    } else {
      __atomic_add_fetch(&p4CanTxRejected[P4_CHASSIS], 1U, __ATOMIC_RELAXED);
    }
    if (doubleEcho) {
      const esp_err_t err2 = twai_transmit_v2(p4CanHandles[P4_CHASSIS], &tx, txWait);
      if (err2 == ESP_OK) {
        __atomic_add_fetch(&p4CanTxAccepted[P4_CHASSIS], 1U, __ATOMIC_RELAXED);
        tlssNrEchoRecord(tx.data, tx.data_length_code, (uint32_t)millis());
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

// 冷启动零延迟首帧抢发：在 P4CAN-Link.ino 安装完 CHASSIS TWAI 后立刻调用（不等任务调度）
static void tlssNrColdBootPrimeNow() {
  if (!tlssNrEnabled || !tlssNrRestoreActive() || !tlssNrProfileSupported()) return;
  if (tlssNrBurstMode != TLSS_NR_BURST_BOOT_3S || canUsbPassive() || canTxAdministrativeHold) return;
  if (!p4CanHandles[P4_CHASSIS] || !p4CanOnline[P4_CHASSIS] || p4CanAnyRoleMismatch()) return;
  uint8_t frameCopy[8] = {};
  uint8_t flen = 0u;
  portENTER_CRITICAL(&tlssNrStateMux);
  if (tlssNrFrameValid && tlssNrFrameLen > 0u && tlssNrFrameLen <= 8u) {
    flen = tlssNrFrameLen;
    memcpy(frameCopy, tlssNrFrame, flen);
  }
  portEXIT_CRITICAL(&tlssNrStateMux);
  if (flen == 0u) return;
  twai_message_t out = {};
  out.identifier = TLSS_NR_ID;
  out.extd = 0;
  out.rtr = 0;
  out.data_length_code = flen;
  memcpy(out.data, frameCopy, flen);
  const uint32_t now = (uint32_t)millis();
  for (uint8_t i = 0; i < 2u; ++i) {
    if (twai_transmit_v2(p4CanHandles[P4_CHASSIS], &out, pdMS_TO_TICKS(1)) == ESP_OK) {
      __atomic_add_fetch(&p4CanTxAccepted[P4_CHASSIS], 1U, __ATOMIC_RELAXED);
      tlssNrEchoRecord(out.data, flen, now);
      tlssNrReplayOk++;
    }
  }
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
  const uint8_t n = f.data_length_code > 8u ? 8u : f.data_length_code;
  // 12 槽 25ms 软件自发回声过滤：忽略本机刚发出的 0x331，避免干扰原厂计数与触发死循环
  if (tlssNrIsEcho(f.data, n, now)) {
    tlssNrEchoFiltered++;
    return;
  }
  const uint32_t stamp = now ? now : 1u;
  const uint32_t prevStockMs = tlssNrStockMs;
  const bool silent331Wake = tlssNrSilentWake && prevStockMs != 0u &&
                             (uint32_t)(now - prevStockMs) >= TLSS_NR_331_SILENT_WAKE_MS;
  tlssNrStockRx++;
  // 收到有效原厂 0x331 即表明 DAS 已唤醒，绝不再阻塞等待第 2 帧，直接放行抢发与回显
  tlssNrWakeConfirmPending = false;
  tlssNrStockMs = stamp;
  // 对齐 yaj806 v1.2.2：模式 2/3 的 3 秒 100ms 压制窗内不因收到原厂 0x331 提前退出，
  // 而是自动切到实时原厂模板继续 100ms 覆盖，直至满 3 秒或挂入 D/R/N 挡。
  if (tlssNrBurstMode <= TLSS_NR_BURST_FIRST_ONCE) {
    tlssNrStockHold = true;
    if (tlssNrWindowActive) tlssNrEnd(TLSS_NR_END_STOCK);
  }

  portENTER_CRITICAL(&serviceSettingsMux);
  const uint8_t crMode = chinaRestoreMode;
  portEXIT_CRITICAL(&serviceSettingsMux);

  uint8_t patched[8] = {};
  memcpy(patched, f.data, n);
  patched[0] = chinaRestorePatchByte0(f.data[0], crMode);
  const bool stockUnpatched = (patched[0] != f.data[0]);
  tlssNrStockUnpatched = stockUnpatched;

  // 1) 更新 RAM 缓存并标记后台落盘（模式/载荷变化时允许重新落盘，绝不在 CAN RX 线程直接写 Flash）
  portENTER_CRITICAL(&tlssNrStateMux);
  const bool changed = !tlssNrFrameValid || (tlssNrFrameLen != n) ||
                       memcmp(tlssNrFrame, patched, n) != 0;
  if (changed) {
    memcpy(tlssNrFrame, patched, n);
    tlssNrFrameLen = n;
    tlssNrFrameValid = true;
    tlssNrPersisted = false;
    if (tlssNrEnabled && tlssNrRestoreActive()) {
      tlssNrPersistPending = true;
    }
  }
  portEXIT_CRITICAL(&tlssNrStateMux);

  // 2) 行车挡保护（D/R/N 挡禁止改写 0x331，杜绝行车途中车机重启）
  const bool driveBlocked = tlssNrDriveLock && tlssNrIsDrivingGear(now);
  if (driveBlocked) {
    tlssNrDriveBlocked++;
    tlssNrRetryLeft = 0;
    return;
  }

  // 2.5) 0x331 独立静默唤醒触发（防常电哨兵/休眠期间总线杂帧阻断全总线静默判定）
  const bool restoreActive = tlssNrRestoreActive();
  if (silent331Wake && tlssNrEnabled && restoreActive && !canUsbPassive() &&
      tlssNrBurstMode != TLSS_NR_BURST_OFF && !tlssNrWindowActive && tlssNrFrameValid) {
    tlssNrSilentWakeCnt++;
    tlssNrWindows = 0;
    tlssNrArm(TLSS_NR_ARM_WAKE, now);
    TaskHandle_t h = tlssNrTaskHandle;
    if (h) xTaskNotifyGive(h);
  }

  // 3) 原厂 d[0] != wantByte0 时背靠背双帧跟发 + 非行车挡 +60ms/+120ms 轻量补强，确保压过车机采样窗
  if (tlssNrEnabled && restoreActive && !canUsbPassive()) {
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
      }
      tlssNrLastReplayMs = now ? now : 1u;
      portENTER_CRITICAL(&tlssNrStateMux);
      tlssNrRetryLeft = TLSS_NR_REINFORCE_SHOTS;
      tlssNrNextRetryMs = now + TLSS_NR_REINFORCE_GAP_MS;
      portEXIT_CRITICAL(&tlssNrStateMux);
      TaskHandle_t h = tlssNrTaskHandle;
      if (h) xTaskNotifyGive(h);
    }
  }
}

// ── 休眠 / 唤醒检测（监控 CHASSIS 真实 RX 计数）───────────────
static bool tlssNrTrackBus(uint32_t now) {
  if (!p4CanOnline[P4_CHASSIS] || !p4CanHandles[P4_CHASSIS]) {
    tlssNrLastTickMs = 0;
    tlssNrQuietSinceMs = 0;
    return false;
  }
  // 模式 3（开机立即抢发持续 3 秒）：CHASSIS 驱动就绪后不等首帧，立即开窗抢发 3 秒（单次开机仅 1 次）
  if (tlssNrBurstMode == TLSS_NR_BURST_BOOT_3S && !tlssNrBootArmedOnce && twaiReady && !p4CanAnyRoleMismatch()) {
    tlssNrBootArmedOnce = true;
    const bool stockSeen = tlssNrStockMs && (uint32_t)(now - tlssNrStockMs) < TLSS_NR_SLEEP_MS;
    const bool driveBlocked = tlssNrDriveLock && tlssNrIsDrivingGear(now);
    if (tlssNrEnabled && tlssNrRestoreActive() && tlssNrProfileSupported() && tlssNrFrameValid && !stockSeen && !driveBlocked) {
      tlssNrArm(TLSS_NR_ARM_POWERON, now);
    }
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
      const bool driveBlocked = tlssNrDriveLock && tlssNrIsDrivingGear(now);
      if (tlssNrEnabled && tlssNrBurstMode != TLSS_NR_BURST_OFF && tlssNrRestoreActive() && tlssNrProfileSupported() && tlssNrFrameValid && !stockSeen && !driveBlocked) {
        tlssNrArm((tlssNrWakeCount == 1u && tlssNrPowerOnBoot)
                      ? TLSS_NR_ARM_POWERON : TLSS_NR_ARM_WAKE, now);
      }
    }
    return true;
  }
  if (tlssNrQuietSinceMs == 0u) tlssNrQuietSinceMs = now ? now : 1u;
  const uint32_t quiet = (uint32_t)(now - tlssNrQuietSinceMs);
  const bool bootNoQuietAbort = (tlssNrBurstMode == TLSS_NR_BURST_BOOT_3S && tlssNrArmReason == TLSS_NR_ARM_POWERON);
  if (tlssNrWindowActive && !bootNoQuietAbort && quiet >= TLSS_NR_DEAD_MS) tlssNrEnd(TLSS_NR_END_BUS_QUIET);
  if (!tlssNrAsleep && quiet >= TLSS_NR_SLEEP_MS) {
    tlssNrAsleep = true;
    tlssNrWakeConfirmPending = false;
  }
  return false;
}

// 窗口结束后，若总线活着（<1s 有帧）但 0x331 静默 >=6s（车机单独二次重启），有界重开窗（最多 3 次）
static void tlssNrMaybeRearm(uint32_t now) {
  if (!tlssNrEnabled || !tlssNrColdBurst || !tlssNrRestoreActive() || !tlssNrProfileSupported()) return;
  if (tlssNrDriveLock && tlssNrIsDrivingGear(now)) return;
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
  // OTA 期间 P 挡保活模式：轻量直接抽干 CHASSIS RX 并仅应答 0x331，绝不碰 Flash/NVS
  if (p4CanOtaKeep331Active) {
    twai_handle_t h = p4CanHandles[P4_CHASSIS];
    if (h && !p4CanAnyRoleMismatch() && !canUsbPassive()) {
      twai_message_t rx = {};
      for (uint8_t i = 0; i < 16u && twai_receive_v2(h, &rx, 0) == ESP_OK; ++i) {
        if (!rx.extd && !rx.rtr && rx.identifier == TLSS_NR_ID && rx.data_length_code >= 6u && rx.data_length_code <= 8u) {
          if (tlssNrIsEcho(rx.data, rx.data_length_code, now)) {
            tlssNrEchoFiltered++;
            continue;
          }
          portENTER_CRITICAL(&serviceSettingsMux);
          const uint8_t crMode = chinaRestoreMode;
          portEXIT_CRITICAL(&serviceSettingsMux);
          const uint8_t b0 = chinaRestorePatchByte0(rx.data[0], crMode);
          if (b0 != rx.data[0]) {
            twai_message_t out = rx;
            out.flags = 0;
            out.data[0] = b0;
            if (twai_transmit_v2(h, &out, pdMS_TO_TICKS(1)) == ESP_OK) {
              tlssNrEchoRecord(out.data, out.data_length_code, now);
              tlssNrEchoOk++;
            }
          }
        }
      }
    }
    return;
  }
  tlssNrTrackBus(now);

  // 唤醒高速期结束后安全落盘 NVS
  if (tlssNrPersistPending && !tlssNrPersisted &&
      (!tlssNrWindowActive || (uint32_t)(now - tlssNrArmedMs) >= TLSS_NR_WAKE_FAST_MS)) {
    tlssNrPersistPending = false;
    tlssNrPersistFrame();
  }

  // 行车挡保护：挂 D/R/N 挡时立即取消补强与冷启动抢发窗口，杜绝行车重启
  const bool driveBlocked = tlssNrDriveLock && tlssNrIsDrivingGear(now);
  if (driveBlocked) {
    if (tlssNrRetryLeft > 0u) tlssNrRetryLeft = 0u;
    if (tlssNrWindowActive) tlssNrEnd(TLSS_NR_END_DRIVE_LOCK);
    return;
  }

  // 1) 事件驱动 +200ms x3 补强（紧跟原厂 0x331 之后，非行车挡生效）
  if (tlssNrRetryLeft > 0u && tlssNrRestoreActive() && tlssNrProfileSupported() &&
      !canUsbPassive() && !canTxAdministrativeHold && twaiReady) {
    if ((int32_t)(now - tlssNrNextRetryMs) >= 0) {
      bool valid = false;
      uint8_t flen = 0;
      uint8_t frameCopy[8] = {};
      portENTER_CRITICAL(&tlssNrStateMux);
      valid = tlssNrFrameValid;
      flen = tlssNrFrameLen;
      if (valid && flen > 0u && flen <= 8u) memcpy(frameCopy, tlssNrFrame, flen);
      if (tlssNrRetryLeft > 0u) tlssNrRetryLeft--;
      tlssNrNextRetryMs = now + TLSS_NR_REINFORCE_GAP_MS;
      portEXIT_CRITICAL(&tlssNrStateMux);
      if (valid && flen > 0u) {
        twai_message_t out = {};
        out.identifier = TLSS_NR_ID;
        out.extd = 0;
        out.rtr = 0;
        out.data_length_code = flen;
        memcpy(out.data, frameCopy, flen);
        const TlssNrTxResult r = tlssNrTransmit(out, true);
        if (r == TLSS_NR_TX_OK) tlssNrReinforceOk++;
        else if (r == TLSS_NR_TX_FAIL) tlssNrReplayFail++;
      }
    }
  }

  // 2) 冷启动/唤醒阶梯抢发窗口（前 2.5s @ 50Hz + 2.5~12s @ 20Hz）
  if (!tlssNrWindowActive) {
    tlssNrMaybeRearm(now);
    // 3) 可选 P 挡 100ms 周期保活（仅 P 挡、总线清醒且车内有人/开门时生效；全门关闭且无人自动停发以保 OBD 休眠）
    if (!tlssNrWindowActive && tlssNrEnabled && tlssNrParkBurst && tlssNrRestoreActive() &&
        tlssNrProfileSupported() && !canUsbPassive() && !canTxAdministrativeHold && twaiReady &&
        serviceSettingsIsParked(now) && !doorHazardCabinIdleForSleep(now) &&
        tlssNrLastBusMs != 0u && (uint32_t)(now - tlssNrLastBusMs) <= TLSS_NR_BUS_ALIVE_MS) {
      if (tlssNrLastParkBurstMs == 0u || (uint32_t)(now - tlssNrLastParkBurstMs) >= TLSS_NR_PARK_BURST_MS) {
        bool valid = false;
        uint8_t flen = 0;
        uint8_t frameCopy[8] = {};
        portENTER_CRITICAL(&tlssNrStateMux);
        valid = tlssNrFrameValid;
        flen = tlssNrFrameLen;
        if (valid && flen > 0u && flen <= 8u) memcpy(frameCopy, tlssNrFrame, flen);
        portEXIT_CRITICAL(&tlssNrStateMux);
        if (valid && flen > 0u) {
          twai_message_t out = {};
          out.identifier = TLSS_NR_ID;
          out.extd = 0;
          out.rtr = 0;
          out.data_length_code = flen;
          memcpy(out.data, frameCopy, flen);
          const TlssNrTxResult r = tlssNrTransmit(out, false);
          tlssNrLastParkBurstMs = now ? now : 1u;
          if (r == TLSS_NR_TX_OK) tlssNrParkBurstOk++;
          else if (r == TLSS_NR_TX_FAIL) tlssNrReplayFail++;
        }
      }
    }
    return;
  }
  if (!tlssNrEnabled || !tlssNrColdBurst || !tlssNrRestoreActive() || !tlssNrProfileSupported()) {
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
  if (elapsed > tlssNrWindowMs()) { tlssNrEnd(TLSS_NR_END_TIMEOUT); return; }
  if (burst >= tlssNrMaxFrames()) { tlssNrEnd(TLSS_NR_END_MAX); return; }
  if (!valid || flen == 0u) { tlssNrReplaySkip++; return; }

  // 模式 2/3 在 3 秒 100ms 压制窗内不因原厂 0x331 退让（对齐 yaj806 v1.2.2）；模式 0/1 仍让位给原厂跟发
  if (tlssNrBurstMode <= TLSS_NR_BURST_FIRST_ONCE && tlssNrStockMs && tlssNrLastEchoOk &&
      (uint32_t)(now - tlssNrStockMs) < TLSS_NR_STOCK_QUIET_MS) {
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

  const bool bypassFresh = (tlssNrBurstMode == TLSS_NR_BURST_BOOT_3S && tlssNrArmReason == TLSS_NR_ARM_POWERON);
  const bool burstDouble = (tlssNrBurstMode == TLSS_NR_BURST_FIRST_ONCE);
  const TlssNrTxResult r = tlssNrTransmit(out, true, burstDouble, bypassFresh);
  if (r == TLSS_NR_TX_BUSY) {
    tlssNrReplayBusy++;
    return;
  }
  if (r == TLSS_NR_TX_GATED) { tlssNrReplaySkip++; return; }

  tlssNrLastReplayMs = now ? now : 1u;
  uint16_t curBurst = 0;
  portENTER_CRITICAL(&tlssNrStateMux);
  tlssNrBurst++;
  curBurst = tlssNrBurst;
  portEXIT_CRITICAL(&tlssNrStateMux);
  if (curBurst >= tlssNrMaxFrames()) tlssNrEnd(TLSS_NR_END_MAX);
  if (r == TLSS_NR_TX_OK) tlssNrReplayOk++;
  else tlssNrReplayFail++;
}

static void tlsscNrTask(void *) {
  tlssNrTaskHandle = xTaskGetCurrentTaskHandle();
  for (;;) {
    tlsscNrTick();
    const uint32_t now = (uint32_t)millis();
    uint32_t waitMs = tlssNrWindowActive
                          ? tlssNrCurrentPeriodMs((uint32_t)(now - tlssNrArmedMs))
                          : TLSS_NR_PERIOD_MS;
    if (tlssNrRetryLeft > 0u && waitMs > 20u) waitMs = 20u;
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
  const bool isDrvLock = strcmp(key, "driveLock") == 0;
  const bool isColdBst = strcmp(key, "coldBurst") == 0;
  const bool isParkBst = strcmp(key, "parkBurst") == 0;
  const bool isLongTail = strcmp(key, "longTail") == 0;
  const bool isSilWake = strcmp(key, "silentWake") == 0;
  if (!isOn && !isBan && !isRes && !isDrvLock && !isColdBst && !isParkBst && !isLongTail && !isSilWake) {
    note = "bad-key"; return false;
  }
  if ((isBan || isRes) && !tlssNrProfileSupported()) {
    note = "profile-unsupported";
    return false;
  }
  // 上游门控：未开启 0x331 增强配置恢复时，禁止单独开启防重启或防重启子项
  if (value && (isOn || isDrvLock || isColdBst || isParkBst || isLongTail || isSilWake) && !tlssNrRestoreActive()) {
    note = "restore-required";
    return false;
  }

  const char *nvsKey = isOn ? TLSS_NR_KEY_ON
      : (isBan ? TLSS_NR_KEY_BAN
      : (isRes ? TLSS_NR_KEY_REST
      : (isDrvLock ? TLSS_NR_KEY_DRVLOCK
      : (isColdBst ? TLSS_NR_KEY_COLDBST
      : (isParkBst ? TLSS_NR_KEY_PARKBST
      : (isLongTail ? TLSS_NR_KEY_LONGTAIL : TLSS_NR_KEY_SILWAKE))))));
  if (!tlssNrPersistFlag(nvsKey, value)) { note = "nvs-write-failed"; return false; }

  if (isOn) tlssNrEnabled = value;
  else if (isBan) tlssNrBanned = value;
  else if (isRes) {
    tlssNrRestore = value;
    // 上下游自动联动：开启 0x331 恢复时自动打开防重启保护，关闭时自动关闭防重启保护
    if (tlssNrEnabled != value) {
      if (tlssNrPersistFlag(TLSS_NR_KEY_ON, value)) tlssNrEnabled = value;
    }
  }
  else if (isDrvLock) tlssNrDriveLock = value;
  else if (isColdBst) {
    tlssNrBurstMode = value ? TLSS_NR_BURST_FIRST_3S : TLSS_NR_BURST_OFF;
    tlssNrColdBurst = value;
  }
  else if (isParkBst) tlssNrParkBurst = value;
  else if (isLongTail) tlssNrLongTail = value;
  else tlssNrSilentWake = value;

  // 关闭「TLSSC 恢复」或「被封车辆」时同步清除旧版 chinaRestoreEnabled，避免残留导致关不掉 0x331 注入
  if (!value && (isRes || isBan)) {
    portENTER_CRITICAL(&serviceSettingsMux);
    const bool legacyRestore = chinaRestoreEnabled;
    portEXIT_CRITICAL(&serviceSettingsMux);
    if (legacyRestore) (void)serviceSettingsSetRestore(false);
    if (tlssNrEnabled) {
      if (tlssNrPersistFlag(TLSS_NR_KEY_ON, false)) tlssNrEnabled = false;
    }
  }

  if ((!value && (isOn || isColdBst || isRes || isBan)) || (isDrvLock && value && tlssNrIsDrivingGear((uint32_t)millis()))) {
    if (!value && (isOn || isRes || isBan)) tlssNrRetryLeft = 0u;
    tlssNrEnd(isDrvLock ? TLSS_NR_END_DRIVE_LOCK : TLSS_NR_END_DISABLED);
  } else if (value && tlssNrFrameValid && !tlssNrPersisted && tlssNrRestoreActive()) {
    tlssNrPersistPending = true;
  }
  TaskHandle_t h = tlssNrTaskHandle;
  if (h) xTaskNotifyGive(h);
  return true;
}

static bool tlssNrSetBurstMode(uint8_t mode, const char *&note) {
  note = "applied";
  const uint8_t clamped = tlssNrClampBurstMode(mode);
  {
    UltraStorageGuard guard;
    if (!guard) { note = "nvs-busy"; return false; }
    Preferences p;
    if (!p.begin(TLSS_NR_NS, false)) { note = "nvs-open-failed"; return false; }
    const size_t n = p.putUChar(TLSS_NR_KEY_BSTMODE, clamped);
    p.end();
    if (n == 0) { note = "nvs-write-failed"; return false; }
  }
  tlssNrBurstMode = clamped;
  tlssNrColdBurst = (clamped != TLSS_NR_BURST_OFF);
  if (clamped == TLSS_NR_BURST_OFF) tlssNrEnd(TLSS_NR_END_DISABLED);
  ultraFastBootInvalidate();
  TaskHandle_t h = tlssNrTaskHandle;
  if (h) xTaskNotifyGive(h);
  return true;
}

static bool tlssNrSetWindowSec(uint16_t sec, const char *&note) {
  note = "applied";
  const uint16_t clamped = tlssNrClampWindowSec(sec);
  {
    UltraStorageGuard guard;
    if (!guard) { note = "nvs-busy"; return false; }
    Preferences p;
    if (!p.begin(TLSS_NR_NS, false)) { note = "nvs-open-failed"; return false; }
    const size_t n = p.putUShort(TLSS_NR_KEY_WINSEC, clamped);
    p.end();
    if (n == 0) { note = "nvs-write-failed"; return false; }
  }
  tlssNrWindowSec = clamped;
  ultraFastBootInvalidate();
  TaskHandle_t h = tlssNrTaskHandle;
  if (h) xTaskNotifyGive(h);
  return true;
}

static bool tlssNrClearCache(const char *&note) {
  note = "cleared";
  size_t n = 0;
  {
    UltraStorageGuard guard;
    if (!guard) { note = "nvs-busy"; return false; }
    Preferences p;
    if (!p.begin(TLSS_NR_NS, false)) { note = "nvs-open-failed"; return false; }
    n = p.remove(TLSS_NR_KEY_HEX);
    p.remove(TLSS_NR_KEY_LEN);
    p.remove(TLSS_NR_KEY_PROF);
    p.end();
  }
  ultraFastBootInvalidate();
  portENTER_CRITICAL(&tlssNrStateMux);
  memset(tlssNrFrame, 0, sizeof(tlssNrFrame));
  tlssNrFrameLen = 0;
  tlssNrFrameValid = false;
  tlssNrPersisted = false;
  tlssNrPersistPending = false;
  tlssNrBurst = 0;
  tlssNrRetryLeft = 0;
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
    case TLSS_NR_END_STOCK:      return "stock";
    case TLSS_NR_END_TIMEOUT:    return "timeout";
    case TLSS_NR_END_MAX:        return "max-frames";
    case TLSS_NR_END_DISABLED:   return "disabled";
    case TLSS_NR_END_BUS_QUIET:  return "bus-quiet";
    case TLSS_NR_END_DRIVE_LOCK: return "drive-lock";
    default:                     return "";
  }
}

// ── 状态 JSON ────────────────────────────────────────────────
static String tlsscNrStatusJson() {
  const uint32_t now = (uint32_t)millis();
  const bool profileOk = tlssNrProfileSupported();
  const bool restoreOn = tlssNrRestoreActive();
  const bool prereq = restoreOn && profileOk;
  portENTER_CRITICAL(&serviceSettingsMux);
  const uint8_t crMode = chinaRestoreMode;
  portEXIT_CRITICAL(&serviceSettingsMux);
  const bool drivingNow = tlssNrDriveLock && tlssNrIsDrivingGear(now);
  String j = "{";
  j += "\"enabled\":";    j += tlssNrEnabled ? "true" : "false";
  j += ",\"banned\":";     j += (tlssNrBanned || restoreOn) ? "true" : "false";
  j += ",\"restore\":";    j += restoreOn ? "true" : "false";
  j += ",\"driveLock\":";  j += tlssNrDriveLock ? "true" : "false";
  j += ",\"coldBurst\":";  j += tlssNrColdBurst ? "true" : "false";
  j += ",\"burstMode\":";  j += String((unsigned)tlssNrBurstMode);
  j += ",\"burstModeName\":\""; j += tlssNrBurstModeName(tlssNrBurstMode);
  j += "\",\"parkBurst\":";  j += tlssNrParkBurst ? "true" : "false";
  j += ",\"longTail\":";   j += tlssNrLongTail ? "true" : "false";
  j += ",\"silentWake\":"; j += tlssNrSilentWake ? "true" : "false";
  j += ",\"crMode\":";     j += String((unsigned)crMode);
  j += ",\"crModeName\":\""; j += chinaRestoreModeName(crMode);
  j += "\",\"drivingBlocked\":"; j += drivingNow ? "true" : "false";
  j += ",\"profileOk\":";  j += profileOk ? "true" : "false";
  j += ",\"prereq\":";     j += prereq ? "true" : "false";
  j += ",\"cacheValid\":"; j += tlssNrFrameValid ? "true" : "false";
  j += ",\"cacheHex\":\"";
  if (tlssNrFrameValid)
    for (uint8_t i = 0; i < tlssNrFrameLen; i++) {
      char b[3];
      snprintf(b, sizeof(b), "%02X", tlssNrFrame[i]);
      j += b;
    }
  j += "\",\"stockRx\":";       j += String((unsigned long)tlssNrStockRx);
  j += ",\"stockMs\":";         j += String((unsigned long)tlssNrStockMs);
  j += ",\"replayOk\":";        j += String((unsigned long)tlssNrReplayOk);
  j += ",\"replayFail\":";      j += String((unsigned long)tlssNrReplayFail);
  j += ",\"replayBusy\":";      j += String((unsigned long)tlssNrReplayBusy);
  j += ",\"replaySkip\":";      j += String((unsigned long)tlssNrReplaySkip);
  j += ",\"stockYield\":";      j += String((unsigned long)tlssNrStockYield);
  j += ",\"echoOk\":";          j += String((unsigned long)tlssNrEchoOk);
  j += ",\"echoAlready\":";     j += String((unsigned long)tlssNrEchoAlready);
  j += ",\"echoFail\":";        j += String((unsigned long)tlssNrEchoFail);
  j += ",\"echoFiltered\":";    j += String((unsigned long)tlssNrEchoFiltered);
  j += ",\"reinforceOk\":";     j += String((unsigned long)tlssNrReinforceOk);
  j += ",\"parkBurstOk\":";     j += String((unsigned long)tlssNrParkBurstOk);
  j += ",\"silentWakeCnt\":";   j += String((unsigned long)tlssNrSilentWakeCnt);
  j += ",\"driveBlockedCnt\":"; j += String((unsigned long)tlssNrDriveBlocked);
  j += ",\"retryLeft\":";       j += String((unsigned)tlssNrRetryLeft);
  j += ",\"burst\":";           j += String((unsigned)tlssNrBurst);
  j += ",\"wakeRearms\":";      j += String((unsigned long)tlssNrWakeRearms);
  j += ",\"windows\":";         j += String((unsigned)tlssNrWindows);
  j += ",\"windowActive\":";    j += tlssNrWindowActive ? "true" : "false";
  j += ",\"windowDone\":";      j += tlssNrWindowDone ? "true" : "false";
  j += ",\"stockHold\":";       j += tlssNrStockHold ? "true" : "false";
  j += ",\"asleep\":";          j += tlssNrAsleep ? "true" : "false";
  j += ",\"wakeCount\":";       j += String((unsigned long)tlssNrWakeCount);
  j += ",\"powerOnBoot\":";     j += tlssNrPowerOnBoot ? "true" : "false";
  j += ",\"resetReason\":";     j += String((unsigned)tlssNrResetReason);
  j += ",\"armReason\":\"";     j += tlssNrArmName(tlssNrArmReason);
  j += "\",\"endReason\":\"";   j += tlssNrEndName(tlssNrEndReason);
  j += "\",\"lastMs\":";        j += String((unsigned long)tlssNrLastReplayMs);
  j += ",\"lastErr\":";         j += String((int)tlssNrLastErr);
  j += ",\"lastErrName\":\"";
  switch ((uint16_t)tlssNrLastErr) {
    case 0:     j += "OK"; break;
    case 0x107: j += "TX-busy"; break;
    case 0x103: j += "gate-closed"; break;
    case 0x10B: j += "send-failed"; break;
    default:    j += "other"; break;
  }
  j += "\"";
  const uint32_t winMs = tlssNrWindowMs();
  uint32_t left = 0;
  if (tlssNrWindowActive && tlssNrArmedMs != 0u && (uint32_t)(now - tlssNrArmedMs) <= winMs)
    left = (winMs - (uint32_t)(now - tlssNrArmedMs)) / 1000u;
  j += ",\"windowLeft\":";     j += String((unsigned long)left);
  j += ",\"windowSec\":";      j += String((unsigned)tlssNrClampWindowSec(tlssNrWindowSec));
  j += ",\"windowMs\":";       j += String((unsigned long)winMs);
  j += ",\"maxFrames\":";      j += String((unsigned)tlssNrMaxFrames());
  j += ",\"bootCanReadyMs\":"; j += String((unsigned long)tlssNrBootCanReadyMs);
  j += ",\"parkedFast\":";     j += tlssNrParkBurst ? "true" : "false";
  j += ",\"epoch\":\"";        j += canTxEpochSnapshot() ? "live" : "boot";
  j += "\"}";
  return j;
}
