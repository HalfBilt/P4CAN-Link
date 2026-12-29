#pragma once
// ─────────────────────────────────────────────────────────────
// P4CAN-Fusion — NVS / Storage Serialization Guard
//   - Serializes NVS/Preferences writes and boot-snapshot updates
//     across WebServer, BLE bridge, and background tasks.
//   - Never wait on storage while holding an ISR spinlock.
// ─────────────────────────────────────────────────────────────

#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>

class UltraStorageGuard {
  SemaphoreHandle_t held = nullptr;
public:
  explicit UltraStorageGuard(TickType_t wait = pdMS_TO_TICKS(500)) {
    static SemaphoreHandle_t mutex = xSemaphoreCreateMutex();
    if (mutex && xSemaphoreTake(mutex, wait) == pdTRUE) held = mutex;
  }
  explicit operator bool() const { return held != nullptr; }
  ~UltraStorageGuard() { if (held) xSemaphoreGive(held); }
  UltraStorageGuard(const UltraStorageGuard &) = delete;
  UltraStorageGuard &operator=(const UltraStorageGuard &) = delete;
};

// Implemented in ultra_fast_boot.h; call only when UltraStorageGuard is NOT held.
static void ultraFastBootInvalidate();

