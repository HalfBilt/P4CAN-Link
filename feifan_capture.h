#pragma once
// ═══════════════════════════════════════════════════════════════════════════
// 抓包（Packet capture）—— 独立于 LAB 的「研究抓包」
// ═══════════════════════════════════════════════════════════════════════════
//
// 设计（v3.3 高速大容量版）：
//   · 动态 PSRAM 环形缓冲：预留 >= 6 MB 给系统与研究抓包，按剩余 PSRAM 自动分档
//     最高 16 MB（1,048,576 帧，三路满载约 3.5 分钟 / 单路约 9 分钟），逐级降档
//     16M -> 12M -> 8M -> 4M -> 2M -> 1M -> 512K -> 256K，无 PSRAM 退到内部 RAM 2k 帧；
//   · 支持最多 16 个 11-bit ID 白名单过滤（逗号分隔，如 102,399,331）；
//   · 支持「仅变化帧（dedup=1）」去重模式：同总线同 ID 载荷未变直接跳过，
//     60 KB PSRAM 状态表换取 10~30 倍有效录制时长；
//   · 导出冻结锁（ffCapExporting）：导出时自动暂停录制并冻结缓冲，导出循环零自旋锁，
//     彻底消除与 3 路 CAN RX 任务的锁竞争；
//   · 每一行固定 16 字节（与 /api/capture/export.bin 原生零拷贝流式结构一致）。
// ═══════════════════════════════════════════════════════════════════════════

#include <esp_heap_caps.h>
#include <string.h>

#define FF_CAP_LIMIT_PSRAM 1048576u   // 16 MB (1,048,576 * 16 B)
#define FF_CAP_LIMIT_RAM   2048u
#define FF_CAP_MAX_IDS     16u
#define FF_CAP_PSRAM_RESERVE_BYTES (6u * 1024u * 1024u)

struct __attribute__((packed)) FfCapEntry {
  uint32_t ms;
  uint16_t id;
  uint8_t bus;
  uint8_t dlc;
  uint8_t d[8];
};
static_assert(sizeof(FfCapEntry) == 16, "FfCapEntry must be 16 bytes for binary export");

struct FfCapDedupSlot {
  uint8_t valid;
  uint8_t dlc;
  uint8_t d[8];
};
static constexpr uint32_t FF_CAP_DEDUP_SLOTS = 3u * 2048u;  // 3 buses * 2048 std IDs (~60 KB)

static FfCapEntry *ffCapBuf = nullptr;
static FfCapDedupSlot *ffCapDedupBuf = nullptr;
static uint32_t ffCapCap = 0;                // 实际分配的槽数
static volatile bool ffCapOn = false;
static volatile bool ffCapExporting = false; // 导出冻结锁：为 true 时禁止写入/修改/释放
static volatile uint32_t ffCapHead = 0;      // 下一个写入位置
static volatile uint32_t ffCapTotal = 0;     // 本次抓包累计写入（含被覆盖的）
static volatile uint32_t ffCapSeq = 0;       // 全局序号（清空也不回退）
static volatile uint32_t ffCapDedupSkipped = 0;
static volatile uint8_t ffCapBusMask = 0x07; // bit0=A bit1=B bit2=C
static volatile uint16_t ffCapId = 0;        // 兼容旧字段：单 ID 过滤时为该 ID，否则 0
static uint16_t ffCapIds[FF_CAP_MAX_IDS] = {};
static volatile uint8_t ffCapIdCount = 0;
static volatile uint8_t ffCapDedup = 0;      // 0=关闭, 1=精确8字节去重, 2=智能去重(忽略DLC>=7末尾计数器/校验字节d[6..7])
static volatile bool ffCapPsram = false;
static volatile uint32_t ffCapStartMs = 0;
static portMUX_TYPE ffCapMux = portMUX_INITIALIZER_UNLOCKED;

static bool ffCapAlloc() {
  if (ffCapBuf) return true;
  const size_t freePsram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  const size_t largestPsram = heap_caps_get_largest_free_block(MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  static const uint32_t kPsramTiers[] = {
    1048576u, // 16 MB
    786432u,  // 12 MB
    524288u,  // 8 MB
    262144u,  // 4 MB
    131072u,  // 2 MB
    65536u,   // 1 MB
    32768u,   // 512 KB
    16384u    // 256 KB
  };
  for (uint8_t i = 0; i < (uint8_t)(sizeof(kPsramTiers) / sizeof(kPsramTiers[0])); ++i) {
    const uint32_t slots = kPsramTiers[i];
    const size_t bytes = sizeof(FfCapEntry) * (size_t)slots;
    if (bytes > largestPsram) continue;
    // 大于 2 MB 的档位必须为研究抓包与系统预留至少 6 MB PSRAM
    if (slots > 131072u && (bytes + FF_CAP_PSRAM_RESERVE_BYTES) > freePsram) continue;
    void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
    if (p) {
      ffCapBuf = (FfCapEntry *)p;
      ffCapCap = slots;
      ffCapPsram = true;
      return true;
    }
  }
  void *p = heap_caps_malloc(sizeof(FfCapEntry) * FF_CAP_LIMIT_RAM, MALLOC_CAP_8BIT);
  if (!p) return false;
  ffCapBuf = (FfCapEntry *)p;
  ffCapCap = FF_CAP_LIMIT_RAM;
  ffCapPsram = false;
  return true;
}

static bool ffCapEnsureDedupBuf() {
  if (ffCapDedupBuf) return true;
  const size_t bytes = sizeof(FfCapDedupSlot) * FF_CAP_DEDUP_SLOTS;
  void *p = heap_caps_malloc(bytes, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT);
  if (!p) p = heap_caps_malloc(bytes, MALLOC_CAP_8BIT);
  if (!p) return false;
  memset(p, 0, bytes);
  ffCapDedupBuf = (FfCapDedupSlot *)p;
  return true;
}

// 热路径：每个收到的帧调一次。关闭或导出冻结时只做一次 bool 读。
static inline void ffCapObserve(uint8_t bus, uint16_t id, uint8_t dlc, const uint8_t *d) {
  if (!ffCapOn || ffCapExporting || !ffCapBuf || bus > 2 || !d || dlc > 8) return;
  if (!(ffCapBusMask & (1u << bus))) return;
  const uint8_t idCnt = ffCapIdCount;
  if (idCnt > 0u) {
    bool hit = false;
    for (uint8_t i = 0; i < idCnt; ++i) {
      if (ffCapIds[i] == id) { hit = true; break; }
    }
    if (!hit) return;
  }
  portENTER_CRITICAL(&ffCapMux);
  if (!ffCapOn || ffCapExporting || !ffCapBuf || ffCapCap == 0u) {
    portEXIT_CRITICAL(&ffCapMux);
    return;
  }
  if (ffCapDedup != 0u && ffCapDedupBuf && id < 2048u) {
    FfCapDedupSlot &last = ffCapDedupBuf[(uint32_t)bus * 2048u + (uint32_t)id];
    const uint8_t cmpLen = (ffCapDedup == 2u && dlc >= 7u) ? 6u : dlc;
    if (last.valid && last.dlc == dlc) {
      bool same = true;
      for (uint8_t i = 0; i < cmpLen; ++i) {
        if (last.d[i] != d[i]) { same = false; break; }
      }
      if (same) {
        ffCapDedupSkipped = (uint32_t)(ffCapDedupSkipped + 1u);
        portEXIT_CRITICAL(&ffCapMux);
        return;
      }
    }
    last.valid = 1u;
    last.dlc = dlc;
    for (uint8_t i = 0; i < dlc; ++i) last.d[i] = d[i];
  }
  const uint32_t slot = ffCapHead;
  FfCapEntry &e = ffCapBuf[slot];
  e.ms = (uint32_t)millis();
  e.id = id;
  e.bus = bus;
  e.dlc = dlc;
  for (uint8_t i = 0; i < dlc; ++i) e.d[i] = d[i];
  for (uint8_t i = dlc; i < 8u; ++i) e.d[i] = 0;
  ffCapHead = (slot + 1u >= ffCapCap) ? 0u : (slot + 1u);
  ffCapTotal = (uint32_t)(ffCapTotal + 1u);
  ffCapSeq = (uint32_t)(ffCapSeq + 1u);
  portEXIT_CRITICAL(&ffCapMux);
}

static bool ffCapStartEx(uint8_t busMask, const uint16_t *ids, uint8_t idCount, uint8_t dedupMode) {
  if (ffCapExporting) return false;
  if (!ffCapAlloc()) return false;
  uint8_t useDedup = (dedupMode > 2u) ? 2u : dedupMode;
  if (useDedup != 0u && !ffCapEnsureDedupBuf()) useDedup = 0u;
  if (idCount > FF_CAP_MAX_IDS) idCount = FF_CAP_MAX_IDS;

  portENTER_CRITICAL(&ffCapMux);
  if (ffCapExporting) {
    portEXIT_CRITICAL(&ffCapMux);
    return false;
  }
  ffCapOn = false;
  ffCapBusMask = (uint8_t)(busMask & 0x07u);
  if (!ffCapBusMask) ffCapBusMask = 0x07u;
  ffCapIdCount = idCount;
  for (uint8_t i = 0; i < idCount; ++i) ffCapIds[i] = ids[i];
  ffCapId = (idCount == 1u) ? ids[0] : 0u;
  ffCapDedup = useDedup;
  ffCapDedupSkipped = 0;
  if (ffCapDedupBuf) memset(ffCapDedupBuf, 0, sizeof(FfCapDedupSlot) * FF_CAP_DEDUP_SLOTS);
  ffCapTotal = 0;
  ffCapHead = 0;
  ffCapStartMs = (uint32_t)millis();
  ffCapOn = true;
  portEXIT_CRITICAL(&ffCapMux);
  return true;
}

static bool ffCapStart(uint8_t busMask, uint16_t idFilter) {
  if (idFilter) return ffCapStartEx(busMask, &idFilter, 1u, 0u);
  return ffCapStartEx(busMask, nullptr, 0u, 0u);
}

static void ffCapStop() {
  portENTER_CRITICAL(&ffCapMux);
  ffCapOn = false;
  portEXIT_CRITICAL(&ffCapMux);
}

static bool ffCapClear(bool releaseBuf = false) {
  FfCapEntry *freeMain = nullptr;
  FfCapDedupSlot *freeDedup = nullptr;
  portENTER_CRITICAL(&ffCapMux);
  if (ffCapExporting) {
    portEXIT_CRITICAL(&ffCapMux);
    return false;
  }
  ffCapTotal = 0;
  ffCapHead = 0;
  ffCapDedupSkipped = 0;
  if (ffCapDedupBuf) memset(ffCapDedupBuf, 0, sizeof(FfCapDedupSlot) * FF_CAP_DEDUP_SLOTS);
  if (releaseBuf && !ffCapOn) {
    freeMain = ffCapBuf;
    freeDedup = ffCapDedupBuf;
    ffCapBuf = nullptr;
    ffCapDedupBuf = nullptr;
    ffCapCap = 0;
    ffCapPsram = false;
  }
  portEXIT_CRITICAL(&ffCapMux);
  if (freeMain) heap_caps_free(freeMain);
  if (freeDedup) heap_caps_free(freeDedup);
  return true;
}

// 导出冻结锁：进入时自动暂停录制（默认），返回后缓冲在 ffCapEndExport() 前只读不可变
static bool ffCapBeginExport(bool autoPause, uint32_t &outTotal, uint32_t &outCap, uint32_t &outHead) {
  portENTER_CRITICAL(&ffCapMux);
  if (ffCapExporting) {
    portEXIT_CRITICAL(&ffCapMux);
    return false;
  }
  if (autoPause) ffCapOn = false;
  ffCapExporting = true;
  outTotal = ffCapTotal;
  outCap = ffCapBuf ? ffCapCap : 0u;
  outHead = ffCapHead;
  portEXIT_CRITICAL(&ffCapMux);
  return true;
}

static void ffCapEndExport() {
  portENTER_CRITICAL(&ffCapMux);
  ffCapExporting = false;
  portEXIT_CRITICAL(&ffCapMux);
}

// 抓包里最旧一行的全局序号（导出 / 分页用）
static uint32_t ffCapFirstSeq() {
  const uint32_t total = ffCapTotal;
  return (ffCapCap > 0u && total > ffCapCap) ? (total - ffCapCap) : 0u;
}
