#pragma once
// ═══════════════════════════════════════════════════════════════════════════
// 抓包（Packet capture）—— 独立于 LAB 的「研究抓包」
// ═══════════════════════════════════════════════════════════════════════════
//
// 设计（v3.4 无锁 SRAM 暂存 + Core 0 异步落盘 PSRAM 版）：
//   · CAN 实时路径（Core 1, canA/canB 优先级 5）绝不关中断、绝不访问 PSRAM：
//     三路总线各自独占一条内部 SRAM 无锁 SPSC 环形队列（3 × 256 帧 = 12 KB），
//     ffCapObserve() 仅做原子头尾指针写入，耗时 < 100 ns；队列满直接计入 dropped，
//     宁丢抓包帧绝不阻塞 CAN / 0x331 毫秒级时序，彻底杜绝抓包导致 ESP32 卡死或车机重启。
//   · Core 0 低优先级后台任务（ffCapDrainTask, prio 1）每 5 ms 批量把三路 SRAM 暂存帧
//     搬运至最高 16 MB 的 PSRAM 主环形缓冲，并在普通 FreeRTOS 互斥锁保护下完成智能去重
//     （全程不关中断、不抢占 SDIO/Wi-Fi/BLE 中断）。
//   · 导出冻结锁（ffCapExporting）：导出前自动排空 SRAM 暂存帧并冻结主缓冲，零锁竞争。
//   · 每一行固定 16 字节（与 /api/capture/export.bin 原生零拷贝流式结构一致）。
// ═══════════════════════════════════════════════════════════════════════════

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <esp_heap_caps.h>
#include <string.h>

#define FF_CAP_LIMIT_PSRAM 1048576u   // 16 MB (1,048,576 * 16 B)
#define FF_CAP_LIMIT_RAM   2048u
#define FF_CAP_MAX_IDS     16u
#define FF_CAP_PSRAM_RESERVE_BYTES (6u * 1024u * 1024u)
#define FF_CAP_SPSC_SLOTS_DEFAULT 256u // 每路 256 帧 × 3 路 × 16 B = 12 KB 内部 SRAM
#define FF_CAP_SPSC_SLOTS_FALLBACK 128u // 内部 SRAM 紧张时降档为 6 KB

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
static FfCapEntry *ffCapSpscBuf = nullptr;      // 内部 SRAM 3 路无锁 SPSC 暂存环
static uint32_t ffCapSpscMask = 0;              // slots - 1（2 的幂减 1）
static volatile uint32_t ffCapSpscHead[3] = {0, 0, 0};
static volatile uint32_t ffCapSpscTail[3] = {0, 0, 0};

static uint32_t ffCapCap = 0;                   // PSRAM 主缓冲实际分配槽数
static volatile bool ffCapOn = false;
static volatile bool ffCapExporting = false;    // 导出冻结锁：为 true 时禁止修改/释放主缓冲
static volatile uint32_t ffCapHead = 0;         // PSRAM 主缓冲下一个写入位置
static volatile uint32_t ffCapTotal = 0;        // 本次抓包累计写入（含被覆盖的）
static volatile uint32_t ffCapSeq = 0;          // 全局序号（清空也不回退）
static volatile uint32_t ffCapDedupSkipped = 0;
static volatile uint32_t ffCapDropped = 0;      // 内部 SRAM 暂存环满时丢弃的抓包帧数
static volatile uint8_t ffCapBusMask = 0x07;    // bit0=A bit1=B bit2=C
static volatile uint16_t ffCapId = 0;           // 兼容旧字段：单 ID 过滤时为该 ID，否则 0
static uint16_t ffCapIds[FF_CAP_MAX_IDS] = {};
static volatile uint8_t ffCapIdCount = 0;
static volatile uint8_t ffCapDedup = 0;         // 0=关闭, 1=精确8字节去重, 2=智能去重(忽略DLC>=7末尾计数器/校验字节d[6..7])
static volatile bool ffCapPsram = false;
static volatile uint32_t ffCapStartMs = 0;

static SemaphoreHandle_t ffCapMutex = nullptr;
static TaskHandle_t ffCapTaskHandle = nullptr;
static portMUX_TYPE ffCapInitMux = portMUX_INITIALIZER_UNLOCKED;

static SemaphoreHandle_t ffCapGetMutex() {
  if (!ffCapMutex) {
    SemaphoreHandle_t m = xSemaphoreCreateMutex();
    portENTER_CRITICAL(&ffCapInitMux);
    if (!ffCapMutex) {
      ffCapMutex = m;
      m = nullptr;
    }
    portEXIT_CRITICAL(&ffCapInitMux);
    if (m) vSemaphoreDelete(m);
  }
  return ffCapMutex;
}

static bool ffCapEnsureSpsc() {
  if (ffCapSpscBuf && ffCapSpscMask > 0u) return true;
  const size_t freeInt = heap_caps_get_free_size(MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  uint32_t slots = (freeInt >= 32768u) ? FF_CAP_SPSC_SLOTS_DEFAULT : FF_CAP_SPSC_SLOTS_FALLBACK;
  void *p = heap_caps_malloc(sizeof(FfCapEntry) * 3u * slots, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  if (!p && slots > FF_CAP_SPSC_SLOTS_FALLBACK) {
    slots = FF_CAP_SPSC_SLOTS_FALLBACK;
    p = heap_caps_malloc(sizeof(FfCapEntry) * 3u * slots, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
  }
  if (!p) return false;
  ffCapSpscBuf = (FfCapEntry *)p;
  ffCapSpscMask = slots - 1u;
  for (uint8_t b = 0; b < 3u; ++b) {
    ffCapSpscHead[b] = 0;
    ffCapSpscTail[b] = 0;
  }
  return true;
}

static bool ffCapAlloc() {
  if (!ffCapEnsureSpsc()) return false;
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

// 热路径（Core 1 CAN 实时接收任务）：绝对无锁、不关中断、不访问 PSRAM。
static inline void ffCapObserve(uint8_t bus, uint16_t id, uint8_t dlc, const uint8_t *d) {
  if (!__atomic_load_n(&ffCapOn, __ATOMIC_ACQUIRE)) return;
  if (ffCapExporting || !ffCapSpscBuf || bus > 2u || !d || dlc > 8u) return;
  if (!(ffCapBusMask & (1u << bus))) return;
  const uint8_t idCnt = ffCapIdCount;
  if (idCnt > 0u) {
    bool hit = false;
    for (uint8_t i = 0; i < idCnt; ++i) {
      if (ffCapIds[i] == id) { hit = true; break; }
    }
    if (!hit) return;
  }
  const uint32_t mask = ffCapSpscMask;
  const uint32_t head = __atomic_load_n(&ffCapSpscHead[bus], __ATOMIC_RELAXED);
  const uint32_t tail = __atomic_load_n(&ffCapSpscTail[bus], __ATOMIC_ACQUIRE);
  if ((uint32_t)(head - tail) > mask) {
    __atomic_fetch_add(&ffCapDropped, 1u, __ATOMIC_RELAXED);
    return;
  }
  FfCapEntry &e = ffCapSpscBuf[(size_t)bus * (mask + 1u) + (head & mask)];
  e.ms = (uint32_t)millis();
  e.id = id;
  e.bus = bus;
  e.dlc = dlc;
  for (uint8_t i = 0; i < dlc; ++i) e.d[i] = d[i];
  for (uint8_t i = dlc; i < 8u; ++i) e.d[i] = 0;
  __atomic_store_n(&ffCapSpscHead[bus], head + 1u, __ATOMIC_RELEASE);
}

// 仅在持有 ffCapMutex 且 !ffCapExporting 时由 Core 0 调用：把三路 SRAM 暂存帧落盘到 PSRAM 主缓冲
static uint32_t ffCapDrainSpscLocked(uint32_t maxFrames) {
  if (!ffCapSpscBuf || !ffCapBuf || ffCapCap == 0u || ffCapExporting) return 0u;
  const uint32_t mask = ffCapSpscMask;
  const uint32_t stride = mask + 1u;
  uint32_t drained = 0u;

  while (drained < maxFrames) {
    // 选择三路队头中时间戳最旧的一帧，保持多总线整体时间正序
    int pickBus = -1;
    uint32_t pickMs = 0u;
    uint32_t pickTail = 0u;
    for (uint8_t b = 0; b < 3u; ++b) {
      const uint32_t t = __atomic_load_n(&ffCapSpscTail[b], __ATOMIC_RELAXED);
      const uint32_t h = __atomic_load_n(&ffCapSpscHead[b], __ATOMIC_ACQUIRE);
      if (t == h) continue;
      const uint32_t ms = ffCapSpscBuf[(size_t)b * stride + (t & mask)].ms;
      if (pickBus < 0 || (int32_t)(ms - pickMs) < 0) {
        pickBus = (int)b;
        pickMs = ms;
        pickTail = t;
      }
    }
    if (pickBus < 0) break;

    const FfCapEntry e = ffCapSpscBuf[(size_t)pickBus * stride + (pickTail & mask)];
    __atomic_store_n(&ffCapSpscTail[pickBus], pickTail + 1u, __ATOMIC_RELEASE);
    drained++;

    if (ffCapDedup != 0u && ffCapDedupBuf && e.id < 2048u && e.bus <= 2u) {
      FfCapDedupSlot &last = ffCapDedupBuf[(uint32_t)e.bus * 2048u + (uint32_t)e.id];
      const uint8_t cmpLen = (ffCapDedup == 2u && e.dlc >= 7u) ? 6u : e.dlc;
      if (last.valid && last.dlc == e.dlc) {
        bool same = true;
        for (uint8_t i = 0; i < cmpLen; ++i) {
          if (last.d[i] != e.d[i]) { same = false; break; }
        }
        if (same) {
          ffCapDedupSkipped = (uint32_t)(ffCapDedupSkipped + 1u);
          continue;
        }
      }
      last.valid = 1u;
      last.dlc = e.dlc;
      for (uint8_t i = 0; i < e.dlc; ++i) last.d[i] = e.d[i];
    }

    const uint32_t slot = ffCapHead;
    ffCapBuf[slot] = e;
    ffCapHead = (slot + 1u >= ffCapCap) ? 0u : (slot + 1u);
    ffCapTotal = (uint32_t)(ffCapTotal + 1u);
    ffCapSeq = (uint32_t)(ffCapSeq + 1u);
  }
  return drained;
}

static void ffCapDrainTask(void *) {
  for (;;) {
    if (!__atomic_load_n(&ffCapOn, __ATOMIC_ACQUIRE) || ffCapExporting) {
      vTaskDelay(pdMS_TO_TICKS(25));
      continue;
    }
    uint32_t n = 0u;
    SemaphoreHandle_t mtx = ffCapGetMutex();
    if (mtx && xSemaphoreTake(mtx, pdMS_TO_TICKS(20)) == pdTRUE) {
      n = ffCapDrainSpscLocked(512u);
      xSemaphoreGive(mtx);
    }
    // 队列还有积压时立即让出 1 tick 继续搬运，否则休眠 5ms 省 CPU
    vTaskDelay(n >= 512u ? 1 : pdMS_TO_TICKS(5));
  }
}

static bool ffCapEnsureTask() {
  if (ffCapTaskHandle) return true;
  if (xTaskCreatePinnedToCore(ffCapDrainTask, "ffCap", 4096, nullptr, 1,
                              &ffCapTaskHandle, 0) != pdPASS) {
    ffCapTaskHandle = nullptr;
    return false;
  }
  return true;
}

static bool ffCapStartEx(uint8_t busMask, const uint16_t *ids, uint8_t idCount, uint8_t dedupMode) {
  if (ffCapExporting) return false;
  SemaphoreHandle_t mtx = ffCapGetMutex();
  if (!mtx || xSemaphoreTake(mtx, pdMS_TO_TICKS(500)) != pdTRUE) return false;
  if (ffCapExporting) {
    xSemaphoreGive(mtx);
    return false;
  }
  // 先停接收并留 2ms 让 Core 1 上正在进行的 30ns SPSC 写入自然完成
  __atomic_store_n(&ffCapOn, false, __ATOMIC_RELEASE);
  vTaskDelay(pdMS_TO_TICKS(2));

  if (!ffCapAlloc() || !ffCapEnsureTask()) {
    xSemaphoreGive(mtx);
    return false;
  }
  uint8_t useDedup = (dedupMode > 2u) ? 2u : dedupMode;
  if (useDedup != 0u && !ffCapEnsureDedupBuf()) useDedup = 0u;
  if (idCount > FF_CAP_MAX_IDS) idCount = FF_CAP_MAX_IDS;

  // 清空三路 SPSC 暂存指针（无关中断操作）
  for (uint8_t b = 0; b < 3u; ++b) {
    const uint32_t h = __atomic_load_n(&ffCapSpscHead[b], __ATOMIC_ACQUIRE);
    __atomic_store_n(&ffCapSpscTail[b], h, __ATOMIC_RELEASE);
  }
  ffCapBusMask = (uint8_t)(busMask & 0x07u);
  if (!ffCapBusMask) ffCapBusMask = 0x07u;
  ffCapIdCount = idCount;
  for (uint8_t i = 0; i < idCount; ++i) ffCapIds[i] = ids[i];
  ffCapId = (idCount == 1u) ? ids[0] : 0u;
  ffCapDedup = useDedup;
  ffCapDedupSkipped = 0;
  __atomic_store_n(&ffCapDropped, 0u, __ATOMIC_RELAXED);
  // 全程开中断清零 60 KB PSRAM 去重表，彻底消除关中断自旋锁饿死看门狗
  if (ffCapDedupBuf) memset(ffCapDedupBuf, 0, sizeof(FfCapDedupSlot) * FF_CAP_DEDUP_SLOTS);
  ffCapTotal = 0;
  ffCapHead = 0;
  ffCapStartMs = (uint32_t)millis();
  __atomic_store_n(&ffCapOn, true, __ATOMIC_RELEASE);
  xSemaphoreGive(mtx);
  return true;
}

static bool ffCapStart(uint8_t busMask, uint16_t idFilter) {
  if (idFilter) return ffCapStartEx(busMask, &idFilter, 1u, 0u);
  return ffCapStartEx(busMask, nullptr, 0u, 0u);
}

static void ffCapStop() {
  __atomic_store_n(&ffCapOn, false, __ATOMIC_RELEASE);
  SemaphoreHandle_t mtx = ffCapGetMutex();
  if (mtx && xSemaphoreTake(mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
    vTaskDelay(pdMS_TO_TICKS(2));
    if (!ffCapExporting) ffCapDrainSpscLocked(2048u);
    xSemaphoreGive(mtx);
  }
}

static bool ffCapClear(bool releaseBuf = false) {
  FfCapEntry *freeMain = nullptr;
  FfCapDedupSlot *freeDedup = nullptr;
  SemaphoreHandle_t mtx = ffCapGetMutex();
  if (!mtx || xSemaphoreTake(mtx, pdMS_TO_TICKS(300)) != pdTRUE) return false;
  if (ffCapExporting) {
    xSemaphoreGive(mtx);
    return false;
  }
  const bool wasOn = __atomic_load_n(&ffCapOn, __ATOMIC_ACQUIRE);
  __atomic_store_n(&ffCapOn, false, __ATOMIC_RELEASE);
  if (wasOn) vTaskDelay(pdMS_TO_TICKS(2));
  for (uint8_t b = 0; b < 3u; ++b) {
    const uint32_t h = __atomic_load_n(&ffCapSpscHead[b], __ATOMIC_ACQUIRE);
    __atomic_store_n(&ffCapSpscTail[b], h, __ATOMIC_RELEASE);
  }
  ffCapTotal = 0;
  ffCapHead = 0;
  ffCapDedupSkipped = 0;
  __atomic_store_n(&ffCapDropped, 0u, __ATOMIC_RELAXED);
  if (ffCapDedupBuf) memset(ffCapDedupBuf, 0, sizeof(FfCapDedupSlot) * FF_CAP_DEDUP_SLOTS);
  if (releaseBuf && !wasOn) {
    freeMain = ffCapBuf;
    freeDedup = ffCapDedupBuf;
    ffCapBuf = nullptr;
    ffCapDedupBuf = nullptr;
    ffCapCap = 0;
    ffCapPsram = false;
  } else if (wasOn) {
    __atomic_store_n(&ffCapOn, true, __ATOMIC_RELEASE);
  }
  xSemaphoreGive(mtx);
  if (freeMain) heap_caps_free(freeMain);
  if (freeDedup) heap_caps_free(freeDedup);
  return true;
}

// 读取最近 limit 帧（供 /api/capture/frames 使用，普通互斥锁保护，不关中断）
static uint32_t ffCapReadRecent(FfCapEntry *outSnap, uint32_t limit, uint32_t &outBaseSeq) {
  outBaseSeq = 0u;
  if (!outSnap || limit == 0u) return 0u;
  SemaphoreHandle_t mtx = ffCapGetMutex();
  if (!mtx || xSemaphoreTake(mtx, pdMS_TO_TICKS(100)) != pdTRUE) return 0u;
  if (!ffCapExporting) ffCapDrainSpscLocked(512u);
  uint32_t n = 0u;
  if (ffCapBuf && ffCapCap > 0u) {
    const uint32_t total = ffCapTotal;
    const uint32_t cap = ffCapCap;
    const uint32_t head = ffCapHead;
    uint32_t have = total < cap ? total : cap;
    if (have > limit) have = limit;
    for (uint32_t i = 0; i < have; ++i) {
      const uint32_t back = have - i;
      const uint32_t idx = (head + cap - back) % cap;
      outSnap[i] = ffCapBuf[idx];
    }
    n = have;
    outBaseSeq = (total >= n) ? (total - n) : 0u;
  }
  xSemaphoreGive(mtx);
  return n;
}

// 导出冻结锁：进入时自动暂停录制并排空暂存队列，返回后缓冲在 ffCapEndExport() 前只读不可变
static bool ffCapBeginExport(bool autoPause, uint32_t &outTotal, uint32_t &outCap, uint32_t &outHead) {
  SemaphoreHandle_t mtx = ffCapGetMutex();
  if (!mtx || xSemaphoreTake(mtx, pdMS_TO_TICKS(500)) != pdTRUE) return false;
  if (ffCapExporting) {
    xSemaphoreGive(mtx);
    return false;
  }
  if (autoPause) {
    __atomic_store_n(&ffCapOn, false, __ATOMIC_RELEASE);
    vTaskDelay(pdMS_TO_TICKS(2));
  }
  ffCapDrainSpscLocked(2048u);
  ffCapExporting = true;
  outTotal = ffCapTotal;
  outCap = ffCapBuf ? ffCapCap : 0u;
  outHead = ffCapHead;
  xSemaphoreGive(mtx);
  return true;
}

static void ffCapEndExport() {
  SemaphoreHandle_t mtx = ffCapGetMutex();
  if (mtx && xSemaphoreTake(mtx, pdMS_TO_TICKS(200)) == pdTRUE) {
    ffCapExporting = false;
    xSemaphoreGive(mtx);
  } else {
    ffCapExporting = false;
  }
}

// 抓包里最旧一行的全局序号（导出 / 分页用）
static uint32_t ffCapFirstSeq() {
  const uint32_t total = ffCapTotal;
  return (ffCapCap > 0u && total > ffCapCap) ? (total - ffCapCap) : 0u;
}
