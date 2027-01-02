#pragma once
// ─────────────────────────────────────────────────────────────
// P4CAN-Fusion — CAN-First Cold Boot & Fast-Boot NVS Snapshot
//
//   - Single packed CRC32 + FNV-1a(FW_VERSION) NVS blob ("p4meta/fastboot").
//   - Deduplicates writes with memcmp to avoid flash wear.
//   - Protected by UltraStorageGuard against concurrent Web/BLE NVS writes.
//   - Used as a cold-boot acceleration hint: when matched against the verified
//     profile/GPIO/USB policy, pre-populates 0x331 anti-restart config & frame
//     from the single blob without extra NVS namespace opens.
// ─────────────────────────────────────────────────────────────

#include <Arduino.h>
#include <nvs.h>
#include <esp_timer.h>
#include <string.h>

static constexpr const char *ULTRA_FASTBOOT_NS  = "p4meta";
static constexpr const char *ULTRA_FASTBOOT_KEY = "fastboot";
static constexpr uint32_t ULTRA_FASTBOOT_MAGIC  = 0x50344642u; // "P4FB"
static constexpr uint16_t ULTRA_FASTBOOT_VER    = 3u;

struct __attribute__((packed)) UltraFastBootBlob {
  uint32_t magic;
  uint16_t version;
  uint16_t structSize;
  uint32_t fwHash;
  uint8_t  profile;
  uint8_t  topology;
  uint8_t  turnVariant;
  uint8_t  canTxPins[3];
  uint8_t  canRxPins[3];
  uint8_t  usbPassive;
  uint8_t  chinaRestore;
  uint8_t  chinaRestoreMode;
  uint8_t  tlssNrOn;
  uint8_t  tlssNrBanned;
  uint8_t  tlssNrRestore;
  uint8_t  tlssNrDriveLock;
  uint8_t  tlssNrBurstMode;
  uint8_t  tlssNrParkBurst;
  uint8_t  tlssNrLongTail;
  uint8_t  tlssNrSilentWake;
  uint16_t tlssNrWindowSec;
  uint8_t  tlssNrFrameValid;
  uint8_t  tlssNrFrameLen;
  uint8_t  tlssNrFrame[8];
  uint32_t crc32;
};

static volatile bool     uFastBootHit        = false;
static volatile bool     uFastBootSnapshotOk = false;
static volatile uint32_t uBootCanReadyUs     = 0;
static volatile uint32_t uBootFullSetupUs    = 0;

static uint32_t ultraFastBootFnv1a(const char *s) {
  uint32_t h = 2166136261u;
  if (!s) return h;
  while (*s) {
    h ^= (uint8_t)(*s++);
    h *= 16777619u;
  }
  return h;
}

static uint32_t ultraFastBootCrc32(const uint8_t *data, size_t len) {
  uint32_t crc = 0xFFFFFFFFu;
  for (size_t i = 0; i < len; ++i) {
    crc ^= data[i];
    for (uint8_t b = 0; b < 8; ++b) {
      crc = (crc & 1u) ? ((crc >> 1) ^ 0xEDB88320u) : (crc >> 1);
    }
  }
  return ~crc;
}

static bool ultraFastBootTryLoad(UltraFastBootBlob &out) {
  memset(&out, 0, sizeof(out));
  nvs_handle_t h;
  if (nvs_open(ULTRA_FASTBOOT_NS, NVS_READONLY, &h) != ESP_OK) return false;
  size_t sz = sizeof(out);
  const esp_err_t err = nvs_get_blob(h, ULTRA_FASTBOOT_KEY, &out, &sz);
  nvs_close(h);
  if (err != ESP_OK || sz != sizeof(out)) return false;
  if (out.magic != ULTRA_FASTBOOT_MAGIC ||
      out.version != ULTRA_FASTBOOT_VER ||
      out.structSize != sizeof(out)) return false;
  if (out.fwHash != ultraFastBootFnv1a(FW_VERSION)) return false;
  const uint32_t expectedCrc =
      ultraFastBootCrc32(reinterpret_cast<const uint8_t *>(&out),
                         sizeof(out) - sizeof(out.crc32));
  if (out.crc32 != expectedCrc) return false;

  if (!vehicleProfileValid(out.profile) ||
      !vehicleProfileTopologyValid(out.profile, out.topology) ||
      !vehicleProfileTurnValid(out.profile, out.topology, out.turnVariant)) {
    return false;
  }
  P4CanGpioMap map{};
  for (uint8_t i = 0; i < 3; ++i) {
    map.tx[i] = out.canTxPins[i];
    map.rx[i] = out.canRxPins[i];
  }
  if (!p4CanGpioMapValidPure(map)) return false;
  if (out.tlssNrFrameLen > 8u) return false;
  return true;
}

static bool ultraFastBootMatches(const UltraFastBootBlob &b) {
  if (vehicleProfileSetupMode || vehicleProfileNvsError || !p4CanGpioValid ||
      b.profile != activeVehicleProfile || b.topology != activeVehicleTopology ||
      b.turnVariant != activeTurnSignalVariant || b.usbPassive != (canUsbPassive() ? 1u : 0u)) {
    return false;
  }
  for (unsigned bus = 0; bus < 3; ++bus) {
    if (b.canTxPins[bus] != p4CanTxPins[bus] || b.canRxPins[bus] != p4CanRxPins[bus]) return false;
  }
  return true;
}

static void ultraFastBootApplyHint(const UltraFastBootBlob &b) {
  const esp_reset_reason_t rr = esp_reset_reason();
  tlssNrResetReason = (uint8_t)rr;
  tlssNrPowerOnBoot = (rr == ESP_RST_POWERON || rr == ESP_RST_BROWNOUT);

  portENTER_CRITICAL(&serviceSettingsMux);
  chinaRestoreEnabled = (b.chinaRestore != 0u);
  chinaRestoreMode = chinaRestoreSanitizeMode(b.chinaRestoreMode);
  portEXIT_CRITICAL(&serviceSettingsMux);

  portENTER_CRITICAL(&tlssNrStateMux);
  tlssNrEnabled = (b.tlssNrOn != 0u);
  tlssNrBanned = (b.tlssNrBanned != 0u);
  tlssNrRestore = (b.tlssNrRestore != 0u);
  tlssNrDriveLock = (b.tlssNrDriveLock != 0u);
  tlssNrBurstMode = (b.tlssNrBurstMode <= TLSS_NR_BURST_BOOT_3S) ? b.tlssNrBurstMode : TLSS_NR_BURST_BOOT_3S;
  tlssNrColdBurst = (tlssNrBurstMode != TLSS_NR_BURST_OFF);
  tlssNrParkBurst = (b.tlssNrParkBurst != 0u);
  tlssNrLongTail = (b.tlssNrLongTail != 0u);
  tlssNrSilentWake = (b.tlssNrSilentWake != 0u);
  tlssNrWindowSec = tlssNrClampWindowSec(b.tlssNrWindowSec);
  if (b.tlssNrFrameValid && b.tlssNrFrameLen > 0u && b.tlssNrFrameLen <= 8u) {
    memcpy(tlssNrFrame, b.tlssNrFrame, b.tlssNrFrameLen);
    tlssNrFrameLen = b.tlssNrFrameLen;
    tlssNrFrameValid = true;
    tlssNrPersisted = true;
  }
  portEXIT_CRITICAL(&tlssNrStateMux);
  tlssNrAsleep = tlssNrPowerOnBoot ||
                 (tlssNrBurstMode == TLSS_NR_BURST_FIRST_ONCE || tlssNrBurstMode == TLSS_NR_BURST_FIRST_3S);
  uFastBootHit = true;
}

static bool ultraFastBootSave() {
  if (vehicleProfileSetupMode || vehicleProfileNvsError || !p4CanGpioValid ||
      canMaintenanceActive() || __atomic_load_n(&canUsbTransitionHeld, __ATOMIC_ACQUIRE)) {
    return false;
  }
  if (!vehicleProfileValid(activeVehicleProfile) ||
      !vehicleProfileTopologyValid(activeVehicleProfile, activeVehicleTopology) ||
      !vehicleProfileTurnValid(activeVehicleProfile, activeVehicleTopology, activeTurnSignalVariant)) {
    return false;
  }

  UltraFastBootBlob b{};
  b.magic       = ULTRA_FASTBOOT_MAGIC;
  b.version     = ULTRA_FASTBOOT_VER;
  b.structSize  = sizeof(b);
  b.fwHash      = ultraFastBootFnv1a(FW_VERSION);
  b.profile     = activeVehicleProfile;
  b.topology    = activeVehicleTopology;
  b.turnVariant = activeTurnSignalVariant;
  for (uint8_t i = 0; i < 3; ++i) {
    b.canTxPins[i] = (uint8_t)p4CanTxPins[i];
    b.canRxPins[i] = (uint8_t)p4CanRxPins[i];
  }
  b.usbPassive = canUsbPassive() ? 1u : 0u;

  portENTER_CRITICAL(&serviceSettingsMux);
  b.chinaRestore     = chinaRestoreEnabled ? 1u : 0u;
  b.chinaRestoreMode = chinaRestoreMode;
  portEXIT_CRITICAL(&serviceSettingsMux);

  portENTER_CRITICAL(&tlssNrStateMux);
  b.tlssNrOn         = tlssNrEnabled ? 1u : 0u;
  b.tlssNrBanned     = tlssNrBanned ? 1u : 0u;
  b.tlssNrRestore    = tlssNrRestore ? 1u : 0u;
  b.tlssNrDriveLock  = tlssNrDriveLock ? 1u : 0u;
  b.tlssNrBurstMode  = tlssNrBurstMode;
  b.tlssNrParkBurst  = tlssNrParkBurst ? 1u : 0u;
  b.tlssNrLongTail   = tlssNrLongTail ? 1u : 0u;
  b.tlssNrSilentWake = tlssNrSilentWake ? 1u : 0u;
  b.tlssNrWindowSec  = tlssNrWindowSec;
  b.tlssNrFrameValid = tlssNrFrameValid ? 1u : 0u;
  b.tlssNrFrameLen   = (tlssNrFrameValid && tlssNrFrameLen <= 8u) ? tlssNrFrameLen : 0u;
  for (uint8_t i = 0; i < b.tlssNrFrameLen; ++i) b.tlssNrFrame[i] = tlssNrFrame[i];
  portEXIT_CRITICAL(&tlssNrStateMux);

  b.crc32 = ultraFastBootCrc32(reinterpret_cast<const uint8_t *>(&b),
                               sizeof(b) - sizeof(b.crc32));

  UltraStorageGuard guard;
  if (!guard) return false;

  // Avoid unnecessary flash wear if identical snapshot is already stored.
  UltraFastBootBlob existing{};
  if (ultraFastBootTryLoad(existing) && memcmp(&existing, &b, sizeof(b)) == 0) {
    uFastBootSnapshotOk = true;
    return true;
  }

  nvs_handle_t h;
  if (nvs_open(ULTRA_FASTBOOT_NS, NVS_READWRITE, &h) != ESP_OK) return false;
  if (canMaintenanceActive() || __atomic_load_n(&canUsbTransitionHeld, __ATOMIC_ACQUIRE)) {
    nvs_close(h);
    return false;
  }
  const esp_err_t w = nvs_set_blob(h, ULTRA_FASTBOOT_KEY, &b, sizeof(b));
  const esp_err_t c = (w == ESP_OK) ? nvs_commit(h) : w;
  nvs_close(h);
  if (c == ESP_OK) {
    uFastBootSnapshotOk = true;
    return true;
  }
  return false;
}

static void ultraFastBootInvalidate() {
  uFastBootSnapshotOk = false;
  UltraStorageGuard guard;
  if (!guard) return;
  nvs_handle_t h;
  if (nvs_open(ULTRA_FASTBOOT_NS, NVS_READWRITE, &h) != ESP_OK) return;
  const esp_err_t e = nvs_erase_key(h, ULTRA_FASTBOOT_KEY);
  if (e == ESP_OK) (void)nvs_commit(h);
  nvs_close(h);
}
