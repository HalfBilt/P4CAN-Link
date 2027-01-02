// P4CAN Link - ESP32-P4 Tesla CAN gateway (base: P4can-universal-noreboot-plus + PCAN BLE bridge)

#include <Arduino.h>
#include <WiFi.h>
#include <WebServer.h>
#include <Preferences.h>
#include <nvs_flash.h>
#include <esp_system.h>
#include <esp_heap_caps.h>
#include <freertos/semphr.h>
#include "ultra_storage_guard.h"
#include <Update.h>
#include <BLEDevice.h>
#include <BLEUtils.h>
#include <BLEScan.h>
#include <BLEAdvertisedDevice.h>
#include <BLEClient.h>
#include <BLESecurity.h>
#if defined(CONFIG_BLUEDROID_ENABLED)
#include <esp_gap_ble_api.h>
#elif defined(CONFIG_NIMBLE_ENABLED)
#include <host/ble_gap.h>
#include <host/ble_store.h>
#include <nimble/nimble_port.h>
#endif
#include "driver/twai.h"
#include "pin_config.h"

#ifndef P4CAN_SERIAL_DIAGNOSTICS
#define P4CAN_SERIAL_DIAGNOSTICS 0
#endif
#include "serial_diag.h"
#if P4CAN_SERIAL_DIAGNOSTICS
#error "USB CAN logger requires diagnostics disabled to preserve protocol framing"
#endif
#if !ARDUINO_USB_MODE || !ARDUINO_USB_CDC_ON_BOOT
#error "USB CAN logger requires Hardware CDC and JTAG with CDC on boot"
#endif
#include "index_html.h"
#ifndef P4CAN_EMBED_WEB_FONTS
#define P4CAN_EMBED_WEB_FONTS 0
#endif
#if P4CAN_EMBED_WEB_FONTS
#include "lab_fonts.h"
#endif
#include "dashboard_icon.h"
#include "p4_twai_diag.h"
#include "p4_twai_error_decode_pure.h"
#include "can_error_hooks.h"
#include "vehicle_profile.h"
#include "r79_timing_capture.h"
#define P4_R79_TIMING_GATE_REJECTED(bus, frame, wait, result) p4R79TimingGateRejected(bus, frame, wait, result)
#define P4_R79_TIMING_GATE_REASON(bus, frame, wait, result, reason) p4R79TimingGateRejected(bus, frame, wait, result, reason, p4CanReadinessMask())
#define P4_R79_TIMING_RX(bus, frame) p4R79TimingRx(bus, frame)
#define P4_R79_TIMING_TX_BEGIN(bus, frame, wait) p4R79TimingTxBegin(bus, frame, wait, p4CanReadinessMask())
#define P4_R79_TIMING_TX_END(token, frame, result, called) p4R79TimingTxEnd(token, frame, result, called)
#include "p4_can.h"
#include "can_gpio_runtime.h"
#include "r79_timing_driver.h"
#include "esp32-hal-hosted.h"
#include "p4_network.h"
#include "summon_state_pure.h"
#include "auto_blinker_pure.h"
#include "runtime_gate_pure.h"
#include "can_task_diagnostics_pure.h"
#include "can_research_capture_pure.h"
#include "das_status_pure.h"
#include "ap_display_hold_pure.h"
#include "mode_h_pure.h"
#include "pedal_map_session_pure.h"
#include "ulc_compositor_pure.h"
#include "feature_config_migration_pure.h"
#include "can_busoff_persistence_pure.h"
#include "auto_lane_change_enable_pure.h"
#include "country_override_pure.h"
#include "nvs_keep_ble_reset_pure.h"
#include "tsl9_input_scheduler_pure.h"
#include "driver_window_lab_pure.h"
#include "preheat_pure.h"
#include "driver_monitor_capture_pure.h"
#include "r79_fixed_policy_pure.h"
#include "r79_dms_composition_pure.h"
#include "tsl9_hands_on_0x399_pure.h"
#include "fixed_point_pure.h"
#include "text_format_arduino.h"
#include "json_writer_arduino.h"

// 全车型通用版：保留国家/地图覆写、ISA、FSD 设置、完整座椅控制与首次车型选择流程
#ifndef P4_MY22_LEAN
#define P4_MY22_LEAN 0
#endif
#define FW_VERSION "v3.5.1-Link"

#include "continuous_ap_fsm_pure.h"
#include "p4can_core_state.h"
#include "p4can_forward.h"
#include "can_usb_logger.h"
#include "can_research_capture.h"
#include "driver_monitor_capture.h"
#include "can_core.h"
#include "can_busoff_persistence.h"
#include "vehicle_logic.h"
#include "automatic_shift/gear_shift_runtime.h"
#include "continuous_ap_runtime.h"
#include "preheat_runtime.h"
#include "tlssc_norestart.h"
#define P4_TLSSC_NR_PRIORITY_YIELD(nowMs) tlssNrPriorityYieldDue(nowMs)
#define P4_LIGHTING_BODY_TX_SUPPORTED() (!activeProfileIsYl())
#include "lighting/lighting_runtime.h"
#include "seat_control.h"
#include "door_hazard.h"
// 车辆只读遥测放在舒适模块之前，供空调自动干燥读取 SOC 低电量保护阈值。
#include "vehicle_telemetry.h"
// P 挡一键车身快捷控制（0x273 UI_mirrorFoldRequest，严格仅 P 挡静止可用）
#include "body_quick_ctrl.h"
// 左右阅读灯自定义快捷键（0x03E2 物理按键上升沿多击联动）
#include "reading_light_macro.h"
// 舒适功能（分座位安全带提醒抑制 + 空调自动干燥）：回显改写 BODY 帧。
#define P4_COMFORT_BODY_TX_SUPPORTED() (!activeProfileIsYl())
#define P4_COMFORT_DOOR_SNAPSHOT(openBitsOut, msOut) \
  do { portENTER_CRITICAL(&doorHzMux); (openBitsOut) = doorHzRt.openBits; \
       (msOut) = doorHzRt.doorMs; portEXIT_CRITICAL(&doorHzMux); } while (0)
#define P4_COMFORT_SOC_LOW(nowMs) \
  ([](uint32_t _n) -> bool { \
    portENTER_CRITICAL(&vtMux); \
    const bool _ok = (vt.socMs != 0u && (uint32_t)(_n - vt.socMs) <= 600000UL); \
    const uint16_t _s = vt.socX10; \
    portEXIT_CRITICAL(&vtMux); \
    return _ok && _s < COMFORT_DRY_MIN_SOC_X10; \
  }(nowMs))
#include "comfort/comfort_runtime.h"
#include "ap_wiper_suppress.h"
#include "autopark_assist.h"
#include "module_switch.h"
#include "summon_range_unlock.h"
#include "ultra_wifi_sleep.h"
#include "ultra_fast_boot.h"
#include "ultra_recovery.h"
// Wi-Fi 中继：对齐 baicyber/P4can-No-Reboot 极简稳定基线（无 DNS 代理任务）
#include "p4_uplink.h"
#include "board_diag.h"
#include "feifan_capture.h"
#include "p4_ble_bridge.h"
#include "web_api.h"
#include "can_runtime.h"
#include "can_usb_logger_task.h"

void setup() {
  const uint32_t diagnosticBootId = esp_random();
  p4TwaiDiagInit(diagnosticBootId);
  canDiagInit(diagnosticBootId);
  bootTime = millis();
  Serial.begin(115200);
  // CAN-First 冷启动优化：移除 400ms 固定延迟并将 C6 SDIO Wi-Fi 准备后移至 CAN 就绪之后，
  // 让 0x331 防重启补发在冷上电 <120ms 内抢占总线，压过车机 MCU 首次配置锁存。
  Serial.println("[P4CAN] BOOT " FW_VERSION " (CAN-First)");

  rtcBootCount++;
#if P4CAN_SERIAL_DIAGNOSTICS
  esp_reset_reason_t reset_reason = esp_reset_reason();
  Serial.printf("\n=== P4-CAN Unified BOOT ===\n");
  Serial.printf("Reset reason: %d (%s)\n", reset_reason, resetReasonName(reset_reason));
  Serial.printf("RTC boot count: %lu\n", (unsigned long)rtcBootCount);
  if (reset_reason == ESP_RST_BROWNOUT) {
    Serial.println("WARNING: Brownout detected!");
  }
  Serial.printf("IDF version: %s\n", esp_get_idf_version());
#endif

  // NVS init. Universal v3.x never auto-erases a configured profile because of an
  // initialization error. An explicit first-Universal migration or Factory
  // Reset is the only path that erases the full NVS partition.
  esp_err_t err = nvs_flash_init();
  if (err != ESP_OK) {
    vehicleProfileNvsError = true;
    vehicleProfileSetupMode = true;
    P4CAN_SERIAL_PRINTF("NVS: Init failed %d (%s) -> SAFE SETUP MODE, no CAN/BLE\n",
                  (int)err, esp_err_to_name(err));
  } else {
    bool keepBleResetGuardActive = false;
    const bool keepBleResetGuardReadOk =
        resetNvsKeepBleGuardRead(keepBleResetGuardActive);
    const NvsKeepBleGuardBootActionPure keepBleBootAction =
        nvsKeepBleGuardBootActionPure(
            keepBleResetGuardReadOk, keepBleResetGuardActive);
    if (keepBleBootAction == NVS_KEEP_BLE_GUARD_SAFE_ERROR_PURE) {
      vehicleProfileNvsError = true;
      vehicleProfileSetupMode = true;
      P4CAN_SERIAL_PRINTLN("BLE-preserving reset guard unreadable -> SAFE SETUP MODE");
    } else if (keepBleBootAction == NVS_KEEP_BLE_GUARD_RECOVER_PURE) {
      if (!resetNvsKeepBleRecoverIfNeeded()) {
        vehicleProfileNvsError = true;
        P4CAN_SERIAL_PRINTLN("BLE-preserving reset recovery failed -> SAFE SETUP MODE");
      } else {
        P4CAN_SERIAL_PRINTLN("BLE-preserving reset recovered after interrupted reset");
      }
      vehicleProfileSetupMode = true;
    } else {
      CheckedPreferences profileProbe;
      bool universalInitialized = false;
      uint8_t storedProfile = VEHICLE_PROFILE_NONE;
      const bool profileProbeOpened =
          profileProbe.begin(VEHICLE_PROFILE_NAMESPACE, true);
      if (profileProbeOpened) {
        universalInitialized = profileProbe.getBool(VEHICLE_UNIVERSAL_INIT_KEY, false);
        storedProfile = profileProbe.getUChar(VEHICLE_PROFILE_KEY, VEHICLE_PROFILE_NONE);
        vehicleProfileMigrationNotice = profileProbe.getBool(VEHICLE_MIGRATION_NOTICE_KEY, false);
      }
      const bool profileProbeReadOk = profileProbeOpened && profileProbe.ok();
      profileProbe.end();

      if (!profileProbeReadOk) {
        vehicleProfileNvsError = true;
        vehicleProfileSetupMode = true;
        P4CAN_SERIAL_PRINTLN("Vehicle profile read failed -> SAFE SETUP MODE, preserving NVS");
      } else if (!vehicleProfileValid(storedProfile)) {
        if (!universalInitialized) {
          P4CAN_SERIAL_PRINTLN("Universal first boot: erasing previous NVS configuration...");
          if (P4_CAN_DIAG_NVS_WRITE(5, nvs_flash_erase()) == ESP_OK && nvs_flash_init() == ESP_OK &&
              vehicleProfileWriteBootstrapMarker(true)) {
            vehicleProfileMigrationNotice = true;
          } else {
            vehicleProfileNvsError = true;
            P4CAN_SERIAL_PRINTLN("Universal migration erase/re-init failed -> SAFE SETUP MODE");
          }
        }
#if P4_MY22_LEAN
        // 2022 Model Y 专版：首次启动直接自动落盘 Profile 3 (Model Y Legacy)，免去安全设置页手动选车
        if (!vehicleProfileNvsError &&
            vehicleProfileSave(VEHICLE_MODEL_Y_LEGACY, VEHICLE_TOPOLOGY_TRIPLE_STANDARD, TURN_SIGNAL_STALK) &&
            vehicleProfileLoadFromNvs()) {
          vehicleProfileSetupMode = false;
          P4CAN_SERIAL_PRINTLN("MY22 Lean: auto-selected Model Y Legacy (Profile 3)");
        } else {
          vehicleProfileSetupMode = true;
        }
#else
        vehicleProfileSetupMode = true;
#endif
      } else if (!vehicleProfileLoadFromNvs()) {
        vehicleProfileSetupMode = true;
        P4CAN_SERIAL_PRINTLN("Vehicle profile invalid/incomplete -> SAFE SETUP MODE");
      }
    }
  }

  // 必须在 nvs_flash_init() 及首次迁移完成后再读取 usblog NVS，否则 prefs.begin() 返回
  // ESP_ERR_NVS_NOT_INITIALIZED，导致 canUsbPassiveMode 永久锁死为 true（全总线 LISTEN_ONLY + 全功能停摆）。
  if (!vehicleProfileNvsError) {
    canUsbLoadMode();
  } else {
    __atomic_store_n(&canUsbPassiveMode, true, __ATOMIC_RELEASE);
  }
  setCanTxAdministrativeHold(false);

  (void)p4CanGpioLoadAtBoot();
  p4CanMismatchGuardLoad();

  canTxBarrierMutex = xSemaphoreCreateMutex();
  if (!canTxBarrierMutex) {
    P4CAN_SERIAL_PRINTLN("CAN TX recovery barrier allocation failed! Rebooting...");
    restartP4CanSafely();
  }

  // No valid profile means fail-closed setup mode: Wi-Fi/Web/OTA/profile
  // selection and BLE control bridge stay available so a bad NVS state after
  // OTA can still be recovered from either the web page or the phone App.
  // CAN controllers, CAN tasks and the recovery supervisor are not initialized.
  if (vehicleProfileSetupMode || vehicleProfileNvsError) {
    // 借鉴 ESP32-P4-3Can：未确认车型前将 CAN TX 拉高为隐性电平，避免浮空拉低车端总线
    p4CanDriveTxRecessive();
    Serial.printf("[P4CAN] BOOT SAFE SETUP MODE profile=%u nvsError=%s migrationNotice=%s\n",
                  (unsigned)activeVehicleProfile, vehicleProfileNvsError ? "YES" : "NO",
                  vehicleProfileMigrationNotice ? "YES" : "NO");
    (void)p4NetworkPrepare();
    wifiApBootStart();
    BaseType_t retWeb = xTaskCreatePinnedToCore(webTask, "web", 20480, nullptr, 1, &webTaskHandle, 0);
    if (retWeb != pdPASS) {
      Serial.printf("[P4CAN] Web task creation failed in setup mode: %d\n", retWeb);
      restartP4CanSafely();
    }
    p4BleBridgeStartTask();
    Serial.println("[P4CAN] BLE bridge task started in setup mode");
    Serial.println("[P4CAN] BOOT SAFE SETUP MODE READY");
    return;
  }

  P4CAN_SERIAL_PRINTF("Vehicle Profile=%s CAN A=%s CAN B=%s Turn=%s\n",
                vehicleProfileName(activeVehicleProfile),
                activeProfileCanAName(),
                activeProfileCanBName(),
                turnSignalVariantName(activeTurnSignalVariant));

  // 极速冷启动重排（手套箱供电优化）：
  // 1) GPIO 异常直接走恢复路径；
  // 2) 正常路径下仅先加载 0x331 所需的 2 个轻量 NVS 配置（serviceSettingsLoad + tlssNrLoad），
  //    立刻初始化三路 CAN、启动 CAN 收发任务与 tlsscNrTask (prio 4)，把其余 20+ 项 NVS 配置
  //    后移至 CAN 上线之后，将冷上电到首帧 0x331 抢占总线的时间压缩到极限。
  if (!p4CanGpioValid) {
    p4CanDriveTxRecessive();
    Serial.printf("[P4-CAN] %s; WiFi/dashboard recovery only\n", p4CanGpioLastError);
    (void)p4NetworkPrepare();
    wifiApBootStart();
    const BaseType_t retWeb = xTaskCreatePinnedToCore(webTask, "web", 20480, nullptr, 1, &webTaskHandle, 0);
    if (retWeb != pdPASS) restartP4CanSafely();
    p4BleBridgeStartTask();
    return;
  }

  UltraFastBootBlob fastBootBlob{};
  if (ultraFastBootTryLoad(fastBootBlob) && ultraFastBootMatches(fastBootBlob)) {
    ultraFastBootApplyHint(fastBootBlob);
    Serial.println("[P4CAN] FastBoot NVS snapshot hit (single CRC32 read)");
  } else {
    serviceSettingsLoad();
    tlssNrLoad();
  }
  P4CAN_SERIAL_PRINTLN("Driver-wake power detected. Starting CAN + 0x331 immediately...");

  // Match the reference's physical controller order, regardless of profile.
  bool allCanReady = true;
  for (uint8_t bus = 0; bus < P4_CAN_COUNT; ++bus) {
    const bool ready = p4CanInstall(bus, canUsbPassive(),
        bus == p4CanBusB() ? TWAI_TX_QUEUE_LEN : 32);
    allCanReady = ready && allCanReady;
    if (ready && bus == P4_CHASSIS) {
      // CHASSIS 驱动刚就绪立即零延迟抢发 2 帧缓存 0x331，抢在车机 MCU 锁存之前
      tlssNrColdBootPrimeNow();
    }
    Serial.printf("[P4-CAN] CAN%u %s TWAI%u TX%d RX%d %s: %s\n", bus + 1,
        p4CanRoleName(bus), bus, p4CanTxPins[bus], p4CanRxPins[bus],
        p4CanPassive[bus] ? "LISTEN_ONLY" : "NORMAL", esp_err_to_name(p4CanInitError[bus]));
  }
  nativeAReady = p4CanOnline[p4CanBusA()];
  twaiReady = p4CanOnline[p4CanBusB()];
  // YL additional BODY is optional for VEHICLE R79; keep its failure visible
  // while allowing the required VEHICLE/PARTY pair to start normally.
  if (!allCanReady && !(activeProfileIsYl() && nativeAReady && twaiReady))
    restartP4CanSafely();
  canTwaiResetErrorAlertWindow();
  canInitTime = millis();
  bootCaptureMarkOnce(&bootCapCanInitDoneMs);
  if (!recoveryStartCanTasks()) restartP4CanSafely();
  // 免重启补发独立最高优先级任务（prio 4）：最先上线抢占 0x331。
  if(xTaskCreatePinnedToCore(tlsscNrTask,"tlsscNr",4096,nullptr,4,nullptr,0)!=pdPASS)restartP4CanSafely();
  tlssNrBootCanReadyMs = (uint32_t)(millis() - bootTime);
  uBootCanReadyUs = (uint32_t)esp_timer_get_time();
  Serial.printf("[P4CAN] CAN-First + 0x331 ready in %lu ms (fastBoot=%s)\n",
                (unsigned long)tlssNrBootCanReadyMs, uFastBootHit ? "HIT" : "MISS");

  // CAN 与 0x331 防重启已上线，再顺序加载其余功能模块 NVS 配置并启动业务任务。
  nvsSchemaRead();
  (void)(featureConfigMigrateToSchema2() && featureConfigMigrateToSchema3());
  featureCfgLoad();
  fsdSettingsLoad();
  gearShiftConfigLoad();
  lightingSettingsLoad();
  seatLoad();
  doorHazardConfigLoad();
  readingLightMacroLoad();
  comfortConfigLoad();
  apWiperLoad();
  autoparkConfigLoad();
  moduleSwitchLoad();
  continuousApControlLoad();
  nagCfgLoad();
  summonCfgLoad();
  sruLoad();
  ulcCfgLoadAndMigrate();
  retiredLabSpeedSettingsCleanup();
  visionControlCfgLoad();
  autoLaneChangeLabCfgLoadAndMigrate();
#if P4_MY22_LEAN
  // 2022 款 Model Y 专版：禁用国家/地图覆写、欧标 ISA 提示音抑制与阻断 AP 的 FSD 可视化
  isaSuppressionEnabled = false;
  fsdSettingsEnabled = false;
#else
  countryOverrideCfgLoad();
#endif
  r79CfgLoad();
  nvsSchemaFinalize();
  canBusOffPersistenceLoad();
  preheatMenuLoad();
  ultraWifiSleepLoad();
  if (labMenuEnabled) {
    researchCaptureInit();
    driverMonitorCaptureInit();
  } else {
    P4CAN_SERIAL_PRINTLN("CAN Research Capture: LAB OFF · resources not allocated");
    P4CAN_SERIAL_PRINTLN("Driver Monitoring Capture: LAB OFF · resources not allocated");
  }

  P4CAN_SERIAL_PRINTF("Nag mode=%u id=0x%03X torqueCount=%u enabled=%u\n",
    nagCfg.mode, nagCfg.targetId, nagCfg.torqueCount, nagCfg.enabled);
  P4CAN_SERIAL_PRINTLN("Summon Monitor=ALWAYS_ON (state/capture/priority only)");
  P4CAN_SERIAL_PRINTF("TLSSC enabled=%s highwayGate=%s (0x3FD mux0 bit38/39)\n",
                tlsscEnabled ? "true" : "false",
                tlsscHighwayGateEnabled ? "true" : "false");
  P4CAN_SERIAL_PRINTF("LAB enabled=%s ULC alcOff=%u blind=%u ulcOff=%u confirmTiming=%u legacyGate=AUTOSTEER policyGate=AP_ACTIVE\n",
                labMenuEnabled ? "ON" : "OFF",
                (unsigned)lab3f8AlcMode, (unsigned)lab3f8UlcBlindMode,
                (unsigned)lab3f8UlcOffHighwayMode, (unsigned)ulcNoConfirmTimingMode);
  P4CAN_SERIAL_PRINTF("R79 en=%u mode=1 bit19=0 bit47=%s bit18Mode=%u mode1WaitMode=%u mode1DelayMs=%u policy=OPT_IN_MANUAL_DR_SUSPEND\n",
                (unsigned)r79Enabled, r79Hw3Active() ? "STOCK" : "1", (unsigned)r79Bit18Policy,
                (unsigned)r79Mode1TxWaitMode, (unsigned)r79Mode1DelayMs);

  if(xTaskCreatePinnedToCore(gearShiftTask,"autoShift",12288,nullptr,2,nullptr,0)!=pdPASS)restartP4CanSafely();
  if(xTaskCreatePinnedToCore(lightingTask,"lighting",4096,nullptr,1,nullptr,0)!=pdPASS)restartP4CanSafely();
  if(xTaskCreatePinnedToCore(seatControlTask,"seatCtl",5120,nullptr,1,nullptr,0)!=pdPASS)restartP4CanSafely();
  if(xTaskCreatePinnedToCore(comfortTask,"comfort",4096,nullptr,1,nullptr,0)!=pdPASS)restartP4CanSafely();
  if(xTaskCreatePinnedToCore(autoparkTask,"autopark",4096,nullptr,1,nullptr,0)!=pdPASS)restartP4CanSafely();
  bootCaptureMarkOnce(&bootCapCanTasksStartedMs);

  BaseType_t retSup = xTaskCreatePinnedToCore(canSupervisorTask, "canSup", 6144, nullptr, 3, &canSupervisorHandle, 0);
  if (retSup != pdPASS) {
    P4CAN_SERIAL_PRINTF("CAN supervisor task creation failed: %d\n", retSup);
    restartP4CanSafely();
  }

  // CAN 通道与 0x331 防重启均已上线后，再初始化 C6 SDIO 与 Wi-Fi/Web。
  if (!p4NetworkPrepare())
    Serial.println("[P4-CAN WiFi] HOSTED_PINS_FAILED: WiFi/BLE initialization blocked");
  else
    Serial.println("[P4-CAN WiFi] HOSTED_PINS_OK");
  wifiApBootStart();
  Serial.println("[P4CAN] AP boot requested; starting web task");
  BaseType_t retWeb = xTaskCreatePinnedToCore(webTask, "web", 20480, nullptr, 1, &webTaskHandle, 0);
  if (retWeb != pdPASS) {
    P4CAN_SERIAL_PRINTF("Web task creation failed: %d\n", retWeb);
    restartP4CanSafely();
  }

  // S3XY BLE remote peripheral removed: BLE radio stays dedicated to the phone app GATT server.

  vehicleTelemetryBegin();
  boardDiagBegin();
  P4CAN_SERIAL_PRINTLN("BOOT OK");
  // PCAN BLE 控制桥：任务自身等待 AP 首次就绪后才启动主机/广播。
  p4BleBridgeStartTask();
  Serial.println("[P4CAN] BLE bridge task started");
  canUsbStartTask();
  __atomic_fetch_add(&canUsbControllerEpoch, 1U, __ATOMIC_RELAXED);
  (void)ultraFastBootSave();
  uBootFullSetupUs = (uint32_t)esp_timer_get_time();
}

void loop() {
  const unsigned long now = millis();
#if P4CAN_SERIAL_DIAGNOSTICS
  static unsigned long lastBeatLog = 0;
  static uint32_t loopBeat = 0;
  loopBeat++;

  if (now - lastBeatLog >= 5000) {
    lastBeatLog = now;
    const unsigned long canAgeMs = (lastCanFrameMs == 0) ? 999999 : (now - lastCanFrameMs);
    Serial.printf(
      "[BEAT] uptime=%lu loop=%lu canBeat=%lu canRxTotal=%lu webBeat=%lu canAgeMs=%lu nativeATxOk=%lu nativeATxFail=%lu sumTxOk=%lu sumTxFail=%lu heap=%u\n",
      now / 1000,
      (unsigned long)loopBeat,
      (unsigned long)canBeat,
      (unsigned long)canRxTotal(),
      (unsigned long)webBeat,
      canAgeMs,
      (unsigned long)nativeATxOk,
      (unsigned long)nativeATxFail,
      (unsigned long)sumTxOk,
      (unsigned long)sumTxFail,
      ESP.getFreeHeap()
    );
  }
#endif
  // OTA 或维护停机期间冻结非必要后台巡检，把全部 CPU 与 C6 SDIO 带宽留给 OTA
  if (!otaInProgress && !canMaintenanceActive()) {
    vehicleTelemetryTick();
    boardDiagTick();
    ultraWifiSleepTick();
  }
  webServerWatchdogTick();
  p4UpLoop();

  // webTask / ESP-Hosted C6 SDIO 死锁自愈看门狗：
  // 放宽至 90 秒，且仅在 P 档静止（或桌面未接车）、非 OTA、非泊车辅助期间才允许整板自愈，绝不中断行车/泊车 CAN。
  static uint32_t lastSeenWebBeat = 0;
  static uint16_t webBeatStallSec = 0;
  portENTER_CRITICAL(&vtMux);
  const bool wdgGearFresh = (vt.gearMs != 0u && (uint32_t)(now - vt.gearMs) <= 5000u);
  const bool wdgSpeedFresh = (vt.speedMs != 0u && (uint32_t)(now - vt.speedMs) <= 5000u);
  const bool wdgParkedSafe = (!wdgGearFresh || vt.gearCode == 1u) &&
                             (!wdgSpeedFresh || vt.speedKmhX10 <= 5);
  portEXIT_CRITICAL(&vtMux);
  if (p4NetworkApStarted && !uWifiAsleep && !otaInProgress && wdgParkedSafe && !autoparkIsActive()) {
    const uint32_t curBeat = webBeat;
    if (curBeat == lastSeenWebBeat) {
      if (++webBeatStallSec >= 90u) {
        webBeatStallSec = 0;
        P4CAN_SERIAL_PRINTLN("[WDG] webTask/SDIO stalled >90s; safe rebooting");
        restartP4CanSafely();
      }
    } else {
      lastSeenWebBeat = curBeat;
      webBeatStallSec = 0;
    }
  } else {
    lastSeenWebBeat = webBeat;
    webBeatStallSec = 0;
    // OTA 死锁兜底：即使 otaInProgress=true，若连续 45 秒没有任何收包/写扇区推进，
    // 说明 Wi-Fi/BLE OTA 链路已卡死且未触发 abort，强制安全重启恢复。
    if (otaInProgress && otaLastActivityMs != 0u &&
        (uint32_t)(now - otaLastActivityMs) >= 45000u) {
      P4CAN_SERIAL_PRINTLN("[WDG] OTA stalled >45s with no progress; safe rebooting");
      restartP4CanSafely();
    }
  }

  vTaskDelay(pdMS_TO_TICKS(1000));
}
