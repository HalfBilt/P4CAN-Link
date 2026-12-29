#pragma once
// ─────────────────────────────────────────────────────────────
// P4CAN-Fusion — Centralized CAN Recovery State Reset
//   - Called during full CAN recovery / maintenance / mode transition.
//   - Preserves durable user settings; clears transient/one-shot runtime
//     states across modules so stale frames never leak onto replacement
//     CAN controllers.
// ─────────────────────────────────────────────────────────────

static void ultraResetForCanRecovery() {
  // 1. AP auto-wiper suppressor transient state
  apWiperResetForCanRecovery();

  // 2. Summon range unlock cached GPS epochs/templates
  portENTER_CRITICAL(&sruMux);
  sruCarEpoch = 0;
  sruStockEpoch = 0;
  sruCarValid = false;
  sruStockValid = false;
  sruGoalValid = false;
  portEXIT_CRITICAL(&sruMux);

  // 3. EAP 0x331 anti-restart transient wake/retry timers
  portENTER_CRITICAL(&tlssNrStateMux);
  tlssNrWakeConfirmPending = false;
  tlssNrStockHold = false;
  tlssNrStockMs = 0;
  tlssNrRetryLeft = 0;
  tlssNrNextRetryMs = 0;
  portEXIT_CRITICAL(&tlssNrStateMux);

  // 4. Lighting 0x3E9 wiper-override latch
  portENTER_CRITICAL(&lightingSettingsMux);
  lightingState.body.wipeApplied = false;
  portEXIT_CRITICAL(&lightingSettingsMux);
}
