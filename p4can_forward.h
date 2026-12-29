#pragma once

// Explicit prototypes for functions implemented in included module headers.
// This removes dependence on Arduino's .ino auto-prototype generator.
struct NagConfig;
struct NagContext;
struct R79RuntimeStatus;

static inline uint16_t nagModeCNextRawPure(uint16_t previousRaw, uint16_t &seed);
static inline void canTxBarrierMarkFreshPure(CanTxBarrierState &state, uint8_t busBit);
static inline bool canTxBarrierAllowsPure(const CanTxBarrierState &state, uint32_t expectedEpoch);
static inline void canRxObserve(uint8_t bus, uint32_t frameNow);
static inline uint32_t canRxTotal();
static void csvEscapeField(const char *src, char *dst, size_t dstLen);
static inline uint32_t bootCaptureNowMs();
static void bootCaptureMarkOnce(volatile uint32_t *slot);
static void bootCaptureObservePartyFrame(uint16_t id, uint8_t dlc, const uint8_t *data);
static void bootCaptureObserveVhFrame(uint32_t id, uint8_t dlc);
static int8_t bootCaptureHardStart(uint8_t reason);
static void bootCaptureHardFinish(int8_t idx, bool success);
static const char* resetReasonName(esp_reset_reason_t r);
static uint32_t canTxEpochSnapshot();
static void canTxMarkFresh(uint8_t busBit);
static esp_err_t canTxTwaiTransmitTagged(const twai_message_t *msg,
                                         uint32_t expectedEpoch,
                                         uint8_t traceSource);
static esp_err_t canTxTwaiTransmitWithMaskTagged(
    const twai_message_t *msg, uint32_t expectedEpoch,
    uint8_t requiredFreshMask, uint8_t traceSource);
static uint32_t canTxCancellationGenerationSnapshot(
    const volatile uint32_t *generation);
static void canTxCancellationGenerationAdvance(
    volatile uint32_t *generation);
static esp_err_t canTxTwaiTransmitWithMaskTaggedGuarded(
    const twai_message_t *msg, uint32_t expectedEpoch,
    uint8_t requiredFreshMask, uint8_t traceSource,
    const volatile uint32_t *generation, uint32_t expectedGeneration);
static esp_err_t canTxTwaiTransmit(const twai_message_t *msg, uint32_t expectedEpoch);
static esp_err_t canTxTwaiTransmitValidated(
    twai_message_t *msg, uint32_t expectedEpoch, uint8_t requiredFreshMask,
    bool (*validate)(twai_message_t *, void *), void *context);
static bool canTxNativeASendTagged(const struct CanFrame *msg,
                               uint32_t expectedEpoch, uint8_t traceSource,
                               esp_err_t &errOut,
                               NativeATxResultReason *reasonOut = nullptr);
static bool canTxNativeASendTaggedGuarded(
    const struct CanFrame *msg, uint32_t expectedEpoch, uint8_t traceSource,
    const volatile uint32_t *generation, uint32_t expectedGeneration,
    esp_err_t &errOut, NativeATxResultReason *reasonOut = nullptr);
static bool canTxNativeASend(const struct CanFrame *msg, uint32_t expectedEpoch, esp_err_t &errOut,
                         NativeATxResultReason *reasonOut = nullptr);
static void nagClampTorque(uint8_t& b2, uint8_t& b3);
static void nagCfgSetCommonDefaults(NagConfig& c);
static void nagCfgDefaultsModeA(NagConfig& c);
static void nagCfgDefaultsModeB(NagConfig& c);
static void nagCfgDefaultsModeC(NagConfig& c);
static void nagCfgDefaultsModeH(NagConfig& c);
static void nagCfgClampAll(NagConfig& c);
static bool nagCfgApplyActiveProfilePolicy(NagConfig& c, bool disableIfFallback);
static void nagCfgLoad();
static bool nagCfgSave();
static bool nagDecideInjection(uint8_t dlc, uint8_t& out_b2, uint8_t& out_b3, bool& out_setHo);
static void nagExactEchoReset();
static void nagHumanRuntimeReset(bool reseed);
static uint8_t nagHumanVariantSnapshot();
static void nagHumanRuntimeSetVariant(uint8_t variant);
static ModeHBaseStepResultPure nagHumanRuntimeStep(uint32_t nowMs, uint16_t sourceRaw,
                                                    bool runAllowed, bool speedValid,
                                                    bool speedFresh, uint16_t speedRaw);
static void nagHumanRuntimeApTransition(bool apActive, bool wasApActive);
static void nagUpdateApState(const uint8_t* data, uint8_t dlc);
static void nagUpdateSteering(const uint8_t* data, uint8_t dlc);
static void nagProcessNativeAFrame(const struct CanFrame& rxf);
static inline uint8_t readMuxID(const uint8_t *data);

static inline bool getBit(const uint8_t *data, int bit);
static inline void setBit(uint8_t *data, int bit, bool val);
static const char* r79RuntimeStateName(uint8_t state);
static const char* r79GearName(uint8_t raw);
static void r79LabObserve3fdMux1(const uint8_t *data, uint8_t dlc);
static void r79LabRecordTxResult(bool ok, const twai_message_t &out, uint8_t txKind);
static inline uint8_t readVehicleGear(const uint8_t *data);
static inline int gearState(uint8_t gear);
static inline uint8_t readDASState4(const uint8_t *data);
static inline uint8_t readDASAutoLaneChangeState(const uint8_t *data);
static bool autoBlinkerNOAGateOpen(uint32_t now, uint32_t* ageOut);
static bool autoBlinkerALCAllowsDirection(uint8_t reqDir, uint32_t now, uint8_t *alcOut);
static void ulcSnoozeSetResult(const char *text, uint8_t dir, bool accepted);
static bool ulcSnoozeRequestActive(uint32_t now);
static void ulcSnoozeFinishRequest();
static void handleS3xySingleAction();
static bool researchCaptureInit();
static const char *researchCaptureLabelSlotName(uint8_t slot);
static bool researchCaptureRequest(uint8_t labelSlot);
static bool researchCaptureSetMode(uint8_t mode);
static void researchCaptureObserveParty(uint16_t id, uint8_t dlc, const uint8_t *data);
static void researchCaptureObserveVh(uint16_t id, uint8_t dlc, const uint8_t *data);
static void researchCaptureObserveTxVh(uint16_t id, uint8_t dlc, const uint8_t *data, bool txOk);
static void researchCaptureTick(uint32_t now);
static void researchCaptureReset();
static String researchCaptureStatsToJson();
static bool httpRequireLab();
static void httpResearchCaptureStats();
static void httpResearchCaptureStart();
static void httpResearchCaptureLabels();
static void httpResearchCaptureReset();
static void httpResearchCaptureCsv();
static const char *pedalMapName(uint8_t v);
static const char *alcStateName(uint8_t v);
static const char* twaiStateName(int state);
static SummonRoutePure activeSummonRoute();
static void refreshSummonState();
static bool summonLoadSheddingActive();
static bool twaiReadQueueStatus(twai_status_info_t *out);
static bool twaiNonSummonAdmissionOpen();
static bool manualDrivingGateOpen(uint32_t now);
static uint8_t ui334Checksum(const uint8_t *data);
static bool apDriveProfileGateOpen();
static void requestPedalMapToggleFromButton();
static void requestPedalMapPerformanceFromButton();
static bool requestPedalMapMode(uint8_t targetRaw, const char *sourceLabel);
static bool pedalMapTransmitImmediateFromCache(uint8_t targetRaw);
static void pedalMapClearSessionOnParkTransition(int previousGearState, int currentGearState);
static bool setTlsscEnabled(bool enabled, bool persist);
static bool setAutoBlinkerEnabled(bool enabled, bool persist);
static void toggleTlsscEnabledFromButton();
static void toggleAutoBlinkerEnabledFromButton();
static void togglePreheatEnabledFromButton();
static bool requestTurnSignalPulseFromButton(uint8_t dir);
static bool requestApLaneChangeFromButton(uint8_t dir);
static void handlePedalMap334OnCanB(const twai_message_t &src);
static void handlePedalMap334OnCanA(const struct CanFrame &src);
static String pedalMapStatsJson();
static void httpPedalMapStats();
static void httpPedalMapSet();
static void httpUlcUpdate();
static void httpAutoLaneChangeLabUpdate();
static esp_err_t canTxTwaiTransmitWithMask(const twai_message_t *msg, uint32_t expectedEpoch, uint8_t requiredFreshMask);
static inline uint32_t readBitsLE(const uint8_t *data, int startBit, int len);
static inline void writeBitsLE(uint8_t *data, int startBit, int len, uint32_t value);
static inline uint8_t leftStalkChecksum(const uint8_t frame[4], uint8_t counter);
static inline uint8_t dirToTurn(uint8_t dir);
static void handle249OnCanB(const uint8_t *data, uint8_t dlc);
static void handle249OnCanA(const uint8_t *data, uint8_t dlc);
static void handle3C2OnCanA(const struct CanFrame &incoming);
static void handleDriverWindowLab3C2CanB(const twai_message_t &incoming);
static void driverWindowLabResetRuntime();
static void driverWindowLabResetRuntimeUnderTxBarrier();
static void driverWindowLabServiceTick();
static void preheatRuntimeResetUnderTxBarrier();
static void preheatRuntimeTick();
static bool r79FreshGearRawLocked(uint32_t now, uint8_t &rawOut);
static bool canRunBenchSelfTestSafe(String &errOut);
static void tsl9InputObserveCanA(const struct CanFrame &incoming);
static void tsl9InputObserveCanB(const twai_message_t &incoming);
static void tsl9InputServiceCanA();
static void tsl9InputServiceCanB();
static void tsl9InputRequestCancel(Tsl9InputFailurePure reason,
                                   bool invalidateTemplates = false);
static void tsl9InputHardResetAfterQuiesce(bool resetCounters = false);
static void tsl9InputResetCounters();
static bool tsl9InputQuiesceForConfig();
static void handle102LaneChangeCancel(const uint8_t *data, uint8_t dlc);
static void sendStalkFrameCanB(uint8_t turn, uint32_t txEpoch, bool directUser);
static void sendStalkFrameCanA(uint8_t turn, uint32_t txEpoch, bool directUser);
static void evaluateAutoBlinker();
static void blinkATxTick();
static bool nagApInjectionGateOpen();
static void nagApGateSnapshot(bool &validOut, bool &activeOut);
static void handle280(const uint8_t *data);
static void handle390(const uint8_t *data);
static void handle921(const uint8_t *data, uint8_t dlc);
static void handle1016(const uint8_t *data, uint8_t dlc);
static bool ulcNoConfirmEnabledSnapshot();
static bool ulcNoConfirmGateOpen();
static bool lab3f8AutosteerGateOpen(uint32_t now);
static bool lab3f8AnyOverrideSelected();
static void injectDriverAssistControl(const twai_message_t &src);
static bool injectUlcSnooze3fdMux1(const twai_message_t &src);
static R79RuntimeStatus r79RuntimeStatusSnapshot(uint32_t now);
static bool r79LabTransmitShadow(const uint8_t *stock, uint32_t now, uint8_t txKind);
static void r79LabRetryTick();
static void injectTLSSC(const twai_message_t &src);
static void featureCfgLoad();
static bool featureCfgSave();
static bool featureCfgPersistLab(bool enabled);
static bool countryOverrideSetLabEnabledWithBarrier(bool enabled, bool persist = false);
static bool isaSuppressionControlSnapshot();
static void isaSuppressionControlSnapshot(bool &enabledOut,
                                          uint32_t &generationOut);
static void summonCfgLoad();
static bool summonCfgSave();
static bool ulcCfgLoadAndMigrate();
static bool ulcCfgSave();
static bool autoLaneChangeLabCfgLoadAndMigrate();
static bool autoLaneChangeLabCfgSave();
static void countryOverrideCfgLoad();
static void r79CfgLoad();
static bool r79CfgSave();
static String nagCfgToJson();
static String nagStatsToJson();
static String summonStatsToJson();
static String blinkAStatsToJson();
static String dasTelemetryStatsToJson();
static String ulcStatsToJson();
static String systemStatsToJson();
static const char* bootCaptureHardReasonName(uint8_t reason);
static void bootCaptureAppendEvent(String &out, const char *event, uint32_t t, const String &detail);
static String bootCaptureToCsv();
static void httpBootCaptureCsv();
static void httpOtaUpload();
static void httpOtaFinish();
static void httpSystemStats();
static void httpCanHardReinit();
static void httpRebootP4Can();
static void httpRoot();
static void httpNagConfig();
static void httpNagStats();
static void httpNagSetMode();
static void httpNagUpdate();
static void httpNagReset();
static void httpSummonStats();
static void httpSummonTlsscEnable();
static void httpSummonTlsscDisable();
static void httpDasTelemetryStats();
static void httpUlcStats();
static void httpAutoLaneChangeLabStats();
static void httpBlinkAStats();
static void httpBlinkAEnable();
static void httpBlinkADisable();
static void httpBlinkADelay();
static bool resetRuntimeStats();
static void httpResetRuntimeStats();
static void webTask(void *arg);
static void invalidateCanTxStateForCanARecovery();
static void invalidateCanTxStateForCanBRecovery();
static void invalidateCanTxStateForFullRecovery();
static bool nativeAInitChecked();
static bool nativeAReinit();
static void canTaskNativeA(void* arg);
static void canTaskTwai(void* arg);
static inline bool recoveryFresh(uint32_t now, uint32_t ts, uint32_t timeoutMs);
static void requestCanSubsystemRestart(uint8_t reason, uint8_t diagReason);
static bool recoveryNativeAColdInit();
static bool recoveryTwaiInstallFresh();
static bool recoveryTwaiFullReinit();
static bool recoveryStopCanTasks();
static bool recoveryStartCanTasks();
static bool recoveryHardReinitialize(uint8_t reason, uint8_t diagReason);
static void canSupervisorTask(void* arg);

static bool canMaintenanceActive();
static bool prepareCanForMaintenance();
static bool prepareCanForOta();
static void restartP4CanSafely();

static inline bool continuousApOwnsInputRoute(ContApRoute route);

static inline bool continuousApValidateNagCanA(struct CanFrame *out,void *arg);
static inline bool continuousApValidateNagCanB(twai_message_t *out,void *arg);

static bool toggleFsdSettingsFromButton();

// 蓝牙单包紧凑状态（高频轮询用，不经过 HTTP 隧道）
static String p4BleUiJson();

// 进程内快捷设置（Web /api/cmd 与 BLE `set` 共用，禁止回环 HTTP 自死锁）
static bool p4ApplyQuickSet(const String &key, bool on, String &errOut);
