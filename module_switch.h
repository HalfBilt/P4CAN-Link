#pragma once
// ─────────────────────────────────────────────────────────────
// 模块总开关（车控发送总闸，适配 P4CAN-Fusion v3.35.3 基线）
//
// 停用后：不再发送任何车控 CAN 帧（canTxAdministrativeHold 保持为真，
// 所有注入/控制路径都会检查它）；蓝牙、网页、只读遥测与诊断照常工作。
// 停用方向要求当前为 P 挡；启用方向随时允许；状态存 NVS("module"/"on")，默认启用。
// ─────────────────────────────────────────────────────────────

static volatile bool moduleControlEnabled = true;

static bool moduleSwitchLoadFromNvs() {
  Preferences p;
  if (!p.begin("module", true)) return true;
  const bool on = p.getBool("on", true);
  p.end();
  return on;
}

static void moduleSwitchLoad() {
  moduleControlEnabled = moduleSwitchLoadFromNvs();
  moduleControlDisabled = !moduleControlEnabled;
  // 重新计算挂起标志（setCanTxAdministrativeHold 会 OR 上 moduleControlDisabled）
  setCanTxAdministrativeHold(canTxAdministrativeRequested);
}

static bool moduleSwitchSet(bool on, const char **err) {
  if (!on && !gateParked) {
    if (err) *err = "park-required";
    return false;
  }
  Preferences p;
  if (!p.begin("module", false)) {
    if (err) *err = "nvs-open-failed";
    return false;
  }
  const size_t n = p.putBool("on", on);
  p.end();
  if (n == 0) {
    if (err) *err = "nvs-write-failed";
    return false;
  }
  moduleControlEnabled = on;
  moduleControlDisabled = !on;
  setCanTxAdministrativeHold(canTxAdministrativeRequested);
  if (err) *err = nullptr;
  return true;
}
