#pragma once
// ═══════════════════════════════════════════════════════════════════════════
// P4CAN Link 车辆状态只读遥测（CAN 被动监听，绝不发送任何 CAN 帧）
//
// 数据来源与致谢：
//   · 社区 Model 3 CAN 数据库 joshwardell/Model3CAN.dbc（MIT）信号位定义
//   · 基础固件 can_core.h / preheat_pure.h 的总线路由与温度解码口径
//   · 电池健康 / SoH / 0x352 双格式能量段解析参考 lipanlp Tesla-P4CAN-Ultra 与
//     dalathegreat Battery-Emulator 实车 BMS 帧验证结果（详见 THIRD_PARTY.md）
//
// 物理总线编号：BODY=0, CHASSIS=1, PARTY=2（与 p4_can.h 一致）。
// 所有信号都记录「是否见过 + 最近一次收到时间戳」，JSON 里同时输出 *Seen 字段，
// 页面在数据缺失/超期时显示 --，绝不拿 0 冒充真实车况。
// ═══════════════════════════════════════════════════════════════════════════

#include <Arduino.h>
#include <Preferences.h>

static portMUX_TYPE vtMux = portMUX_INITIALIZER_UNLOCKED;

static inline uint32_t vtGetBitsLe(const uint8_t *d, uint8_t start, uint8_t len) {
  uint32_t v = 0;
  for (uint8_t i = 0; i < len; ++i) {
    const uint8_t bit = start + i;
    if (d[bit >> 3] & (1u << (bit & 7u))) v |= (1u << i);
  }
  return v;
}

struct VtTire {
  uint16_t barX100 = 0;   // 胎压 bar * 100
  int8_t tempC = 0;       // 胎温 °C
  uint32_t ms = 0;        // 胎压时间戳
  uint32_t tempMs = 0;    // 胎温时间戳（仅由真实带胎温的 0x219 更新，避免 0x31F 误填胎温）
};

// 温度曲线：每 60s 存一个样本点，保留 60 个点（最近 1 小时），用于 App 车况页曲线。
static constexpr uint8_t VT_TEMP_HIST_CAP = 60u;
static int16_t vtHistPack[VT_TEMP_HIST_CAP];
static int16_t vtHistAmb[VT_TEMP_HIST_CAP];
static uint32_t vtHistMs[VT_TEMP_HIST_CAP];
static uint8_t vtHistHead = 0;
static uint8_t vtHistCount = 0;
static uint32_t vtHistLastMs = 0;

static struct {
  // 挡位 (0x118 DI_gear: 1=P 2=R 3=N 4=D)
  uint8_t gearCode = 0;
  uint32_t gearMs = 0;
  // 车速 (0x257 12-bit, *0.08 - 40)
  int16_t speedKmhX10 = 0;
  uint32_t speedMs = 0;
  // SOC (0x292 BMS_socUI 10..19 *0.1%；0x33A UI_SOC 兜底)
  uint16_t socX10 = 0;
  bool socFromUi292 = false;
  uint32_t socMs = 0;
  // 续航 (0x33A UI_Range miles *1.60934 -> km*10)
  uint16_t rangeKmX10 = 0;
  uint32_t rangeMs = 0;
  // 电池电压电流 (0x132: V*100, I 有符号 *0.1A，负=放电 正=充电)
  uint16_t packVx100 = 0;
  int16_t packAx10 = 0;
  uint32_t hvMs = 0;
  // 能量与健康 (0x352 + 0x392/0x292 BoL)，单位统一 kWh*10
  uint16_t fullKwhX10 = 0, remKwhX10 = 0, bufKwhX10 = 0, bolKwhX10 = 0;
  bool bolFrom392 = false, bolFrom292 = false;
  bool energyMux = false;
  uint32_t energyMs = 0;
  // 生涯累计充放电电量 (0x3D2 BMS_kwhCounters: 0|32 充电 Wh, 32|32 放电 Wh)，单位 0.1 kWh
  uint32_t totalChgKwhX10 = 0;
  uint32_t totalDisKwhX10 = 0;
  uint32_t kwhCounterMs = 0;
  // 12V/16V 低压小电瓶与 DCDC 状态 (0x2B4 PCS_dcdcStatus: 0|11 *0.01V, 32|12 *0.1A)
  uint16_t lvBusVx100 = 0;
  uint16_t lvDcdcAx10 = 0;
  uint32_t lvMs = 0;
  // 电池温度 (0x332 mux0 byte2/3/4 max/min/avg *0.5-40)
  int16_t packMaxCx10 = 0, packMinCx10 = 0, packAvgCx10 = 0;
  bool packAvgSeen = false;
  uint32_t packTempMs = 0;
  // 电芯最高/最低电压 (0x332 mux1 2|12 / 16|12 *0.002V)
  uint16_t cellMaxMv = 0, cellMinMv = 0;
  uint32_t cellVoltMs = 0;
  // 车外温度 (0x321 byte3 *0.5-40)
  int16_t ambCx10 = 0;
  uint32_t ambMs = 0;
  // 电池预热状态 (0x2E1 m0 bit63)
  bool heatingActive = false;
  uint32_t heatMs = 0;
  // 车门/开合件 (0x2E1 m0 + 0x102 + 0x103)
  bool anyDoorOpen = false;
  bool anyClosureOpen = false;
  bool hornOn = false;
  bool doorFlOpen = false, doorFrOpen = false, doorRlOpen = false, doorRrOpen = false;
  bool frunkOpen = false, trunkOpen = false;
  uint32_t closureMs = 0;
  uint32_t doorLeftMs = 0, doorRightMs = 0;
  // 灯光 (0x3F5 status==1 为亮) + 刹车 (0x118 bit19..20)
  bool lowBeam = false, highBeam = false, fogLight = false, turnLeft = false, turnRight = false, hazard = false, brakeLight = false;
  uint32_t lightMs = 0, brakeMs = 0;
  // 充电 (0x204 PCS_chgStatus)
  bool charging = false, chargeFault = false;
  uint8_t chargeState = 0;
  uint32_t chargeMs = 0;
  // 胎压 0x219: 0=FL 1=FR 2=RL 3=RR
  VtTire tires[4];
  // 芯片温度 (0x353 车机 CPU byte7 / PCB byte6 int8+40; 智驾 SoC 0x5E9 m171 > 0x3FC > 0x499 回退链)
  int16_t mcuCpuCx10 = 0;
  int16_t mcuPcbCx10 = 0;
  uint32_t mcuCpuMs = 0;
  int16_t apBoardCx10 = 0;
  uint32_t apBoardMs = 0;
  uint16_t apTempSource = 0;
  // 0x33A 附加：额定能耗 Wh/km*10、理想续航 km*10、uSOE %
  uint16_t ratedWhKmX10 = 0;
  uint16_t idealRangeKmX10 = 0;
  uint8_t usoePct = 0;
  uint32_t rangeExtraMs = 0;
  // 0x312 热管理：散热 kW*100、冷却液流量 L/min*10、进液目标温度 °C*10
  uint16_t thermDissipKwX100 = 0;
  uint16_t thermFlowLpmX10 = 0;
  int16_t inletCoolTargetCx10 = 0;
  int16_t inletHeatTargetCx10 = 0;
  int16_t inletPassiveTargetCx10 = 0;
  bool thermNoFlow = false;
  uint32_t thermMs = 0;
  // 0x376 / 0x315 电机定子温度 (°C*10)，0x2E5 / 0x266 定子加热功率 (kW*100) — 纯只读，复用 preheat_pure.h 已验证口径
  int16_t frontMotorTempCx10 = 0;
  uint32_t frontMotorTempMs = 0;
  int16_t rearMotorTempCx10 = 0;
  uint32_t rearMotorTempMs = 0;
  uint16_t frontStatorKwX100 = 0;
  uint32_t frontStatorKwMs = 0;
  uint16_t rearStatorKwX100 = 0;
  uint32_t rearStatorKwMs = 0;
  // 0x204 / 0x333 充电附加
  uint16_t chargeAcPowerKwX10 = 0;
  uint16_t chargeMaxAcPowerKwX10 = 0;
  uint8_t chargeLimitA = 0;
  uint16_t chargeLimitPctX10 = 0;
  uint32_t chargeExtraMs = 0;
  // 0-100 km/h 加速计时（由 0x257 车速帧驱动，纯只读）
  bool accelArmed = true;
  bool accelRunning = false;
  uint32_t accelStartMs = 0;
  uint32_t accel060Ms = 0;
  uint32_t accel0100Ms = 0;
  uint32_t accelBestMs = 0;
  bool accelBestDirty = false;
} vt;

static uint16_t vtManualRefKwhX10 = 0; // 0 = 自动用 BMS BoL；>0 手动校准满充参考容量(0.1kWh)
static constexpr uint32_t VT_TEMP_FRESH_MS = 30000UL;
// BLE TPMS 静止/低速时可能长时间不广播，延长保留窗口至 60 分钟避免车况页频繁变 --
static constexpr uint32_t VT_TPMS_FRESH_MS = 3600000UL;

static uint16_t vtManualRefLoadFromPrefs() {
  Preferences p;
  if (!p.begin("fusion", true)) return 0;
  uint16_t v = p.getUShort("bolRef", 0);
  p.end();
  if (v < 300 || v > 1500) return 0;
  return v;
}

static bool vtSaveManualRef(uint16_t kwhX10) {
  Preferences p;
  if (!p.begin("fusion", false)) return false;
  const bool ok = (kwhX10 == 0) ? (p.remove("bolRef"), true) : (p.putUShort("bolRef", kwhX10) == 2);
  p.end();
  return ok;
}

static void vehicleTelemetryBegin() {
  vtManualRefKwhX10 = vtManualRefLoadFromPrefs();
  Preferences p;
  if (p.begin("fusion", true)) {
    const uint32_t b = p.getUInt("best0100", 0);
    p.end();
    if (b >= 1500u && b <= 30000u) {
      portENTER_CRITICAL(&vtMux);
      vt.accelBestMs = b;
      portEXIT_CRITICAL(&vtMux);
    }
  }
}

static void vehicleTelemetryTick() {
  bool dirty = false;
  uint32_t best = 0;
  portENTER_CRITICAL(&vtMux);
  if (vt.accelBestDirty) {
    dirty = true;
    best = vt.accelBestMs;
    vt.accelBestDirty = false;
  }
  portEXIT_CRITICAL(&vtMux);
  if (!dirty) return;
  Preferences p;
  if (p.begin("fusion", false)) {
    p.putUInt("best0100", best);
    p.end();
  }
}

static bool vehicleTelemetrySetRefKwhX10(uint16_t kwhX10) {
  if (kwhX10 != 0 && (kwhX10 < 300 || kwhX10 > 1500)) return false;
  if (!vtSaveManualRef(kwhX10)) return false;
  portENTER_CRITICAL(&vtMux);
  vtManualRefKwhX10 = kwhX10;
  portEXIT_CRITICAL(&vtMux);
  return true;
}

static inline void vtPushTempHist(uint32_t now, int16_t packCx10, int16_t ambCx10) {
  if (vtHistLastMs != 0 && (uint32_t)(now - vtHistLastMs) < 60000UL) return;
  vtHistLastMs = now;
  vtHistPack[vtHistHead] = packCx10;
  vtHistAmb[vtHistHead] = ambCx10;
  vtHistMs[vtHistHead] = now;
  vtHistHead = (vtHistHead + 1u) % VT_TEMP_HIST_CAP;
  if (vtHistCount < VT_TEMP_HIST_CAP) vtHistCount++;
}

// Model 3/Y 锁扣状态解码（Model3CAN.dbc）：1=OPENED 2=CLOSED 3=CLOSING 4=OPENING 5=AJAR；0/7/8=SNA/DEFAULT/FAULT 忽略
static inline bool vtDecodeLatch(uint8_t v, bool &openOut) {
  if (v == 2u) { openOut = false; return true; }
  if (v == 1u || v == 3u || v == 4u || v == 5u) { openOut = true; return true; }
  return false;
}

// 纯只读 CAN 帧入口（挂在 preheatRuntimeIngestPhysical 同一处，不入任何 TX 路径）
static void vehicleTelemetryObservePhysical(uint8_t bus, uint32_t id, uint8_t dlc, const uint8_t *d) {
  if (!d || dlc == 0 || dlc > 8u || id > 0x7FFu) return;
  const uint32_t now = (uint32_t)millis();
  uint64_t raw = 0;
  for (uint8_t i = 0; i < dlc; ++i) raw |= ((uint64_t)d[i]) << (i * 8u);

  switch (id) {
    case 0x118u: { // DI_systemStatus (BODY/PARTY): gear 21|3, brake 19|2
      if (bus == P4_CHASSIS) return;
      if (dlc < 3) return;
      const uint8_t g = (uint8_t)vtGetBitsLe(d, 21, 3);
      const uint8_t brk = (uint8_t)vtGetBitsLe(d, 19, 2);
      portENTER_CRITICAL(&vtMux);
      if (g >= 1u && g <= 4u) { vt.gearCode = g; vt.gearMs = now; }
      if (brk != 2u) { vt.brakeLight = (brk == 1u); vt.brakeMs = now; }
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x257u: { // DI_vehicleSpeed: 12|12 (0.08,-40)
      if (dlc < 3) return;
      const uint16_t r = (uint16_t)(((d[1] >> 4) & 0x0Fu) | ((uint16_t)d[2] << 4));
      if (r == 0x0FFFu) return;
      int32_t kphX10 = (int32_t)r * 8 - 4000;
      if (kphX10 < 0) kphX10 = 0;
      if (kphX10 > 2600) kphX10 = 2600;
      portENTER_CRITICAL(&vtMux);
      vt.speedKmhX10 = (int16_t)kphX10;
      vt.speedMs = now;
      if (kphX10 <= 5) {
        vt.accelRunning = false;
        vt.accelArmed = true;
      } else if (vt.accelArmed && kphX10 >= 10 && !vt.accelRunning) {
        vt.accelArmed = false;
        vt.accelRunning = true;
        vt.accelStartMs = now;
        vt.accel060Ms = 0;
        vt.accel0100Ms = 0;
      } else if (vt.accelRunning) {
        const uint32_t el = (uint32_t)(now - vt.accelStartMs);
        if (vt.accel060Ms == 0u && kphX10 >= 600) vt.accel060Ms = el ? el : 1u;
        if (kphX10 >= 1000) {
          vt.accel0100Ms = el ? el : 1u;
          vt.accelRunning = false;
          if (vt.accelBestMs == 0u || vt.accel0100Ms < vt.accelBestMs) {
            vt.accelBestMs = vt.accel0100Ms;
            vt.accelBestDirty = true;
          }
        } else if (el > 20000u) {
          vt.accelRunning = false;
        }
      }
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x292u: { // BMS_socStatus: socUI 10|10 (0.1%), BoL 40|10 (0.1kWh)
      if (dlc < 7) return;
      const uint16_t soc = (uint16_t)((raw >> 10) & 0x3FFu);
      const uint16_t bol = (uint16_t)((raw >> 40) & 0x3FFu);
      if (soc > 1000u) return;
      portENTER_CRITICAL(&vtMux);
      vt.socX10 = soc;
      vt.socFromUi292 = true;
      vt.socMs = now;
      if (!vt.bolFrom392 && bol >= 300u && bol <= 1022u) {
        vt.bolKwhX10 = bol;
        vt.bolFrom292 = true;
      }
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x33Au: { // UI_rangeSOC (BODY): UI_Range 0|10 (mi), UI_SOC 48|7 (%)
      if (bus != P4_BODY || dlc < 7) return;
      const uint16_t mi = (uint16_t)(raw & 0x3FFu);
      const uint16_t idealMi = (uint16_t)((raw >> 16) & 0x3FFu);
      const uint16_t ratedRaw = (uint16_t)((raw >> 32) & 0x3FFu);
      const uint8_t socInt = (uint8_t)((raw >> 48) & 0x7Fu);
      const uint8_t usoe = (uint8_t)((raw >> 56) & 0x7Fu);
      // UI_Range / UI_Range_Ideal 单位为英里；1 mi = 1.60934 km，
      // 存入 *X10 定标须乘 16.0934（160934/10000），否则 API 输出会小 10 倍。
      const uint32_t kmX10 = (uint32_t)(((uint64_t)mi * 160934ULL) / 10000ULL);
      const uint32_t idealKmX10 = (uint32_t)(((uint64_t)idealMi * 160934ULL) / 10000ULL);
      const uint16_t ratedX10 = (uint16_t)(((uint32_t)ratedRaw * 1609u + 50u) / 100u);
      portENTER_CRITICAL(&vtMux);
      if (mi < 1000u) { vt.rangeKmX10 = (uint16_t)kmX10; vt.rangeMs = now; }
      if (idealMi < 1000u) vt.idealRangeKmX10 = (uint16_t)idealKmX10;
      if (ratedRaw >= 50u && ratedRaw <= 600u) vt.ratedWhKmX10 = ratedX10;
      if (usoe <= 100u) vt.usoePct = usoe;
      vt.rangeExtraMs = now;
      if (!vt.socFromUi292 && socInt <= 100u) { vt.socX10 = socInt * 10u; vt.socMs = now; }
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x132u: { // BMS_hvBusStatus: V 0|16 *0.01V, I 16|16 signed *0.1A (-放电/+充电)
      if (dlc < 4) return;
      const uint16_t rawV = (uint16_t)d[0] | ((uint16_t)d[1] << 8);
      const int16_t rawI = (int16_t)((uint16_t)d[2] | ((uint16_t)d[3] << 8));
      if (rawV < 15000u || rawV > 55000u) return;
      portENTER_CRITICAL(&vtMux);
      vt.packVx100 = rawV;
      int32_t ax10 = rawI; // 1 bit = 0.1A => 直接就是 0.1A 单位
      if (ax10 > 20000) ax10 = 20000;
      if (ax10 < -20000) ax10 = -20000;
      vt.packAx10 = (int16_t)ax10;
      vt.hvMs = now;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x392u: { // BMS_packConfig mux1 BoL 位40..49 (*0.1kWh)
      if (dlc == 8u && d[0] == 1u) {
        const uint16_t bol = (uint16_t)(((uint16_t)(d[6] & 0x03u) << 8) | d[5]);
        if (bol >= 300u && bol <= 1022u) {
          portENTER_CRITICAL(&vtMux);
          vt.bolKwhX10 = bol;
          vt.bolFrom392 = true;
          portEXIT_CRITICAL(&vtMux);
        }
      }
      break;
    }
    case 0x352u: { // BMS_energyStatus: 兼容新版 mux (0/1) 与旧版非 mux
      if (dlc != 8u) return;
      const uint16_t fullLeg = (uint16_t)(raw & 0x7FFu), remLeg = (uint16_t)((raw >> 11) & 0x7FFu);
      const uint16_t expLeg = (uint16_t)((raw >> 22) & 0x7FFu);
      const bool legacyOk = fullLeg >= 200u && fullLeg <= 1400u && remLeg <= fullLeg + 100u;
      const uint16_t fullRaw = (uint16_t)((raw >> 16) & 0xFFFFu), remRaw = (uint16_t)((raw >> 32) & 0xFFFFu);
      const bool mux0 = (d[0] == 0u) && fullRaw >= 1000u && fullRaw <= 7000u && remRaw <= fullRaw + 500u;
      portENTER_CRITICAL(&vtMux);
      if (mux0) {
        vt.energyMux = true;
        vt.fullKwhX10 = (fullRaw + 2u) / 5u;
        vt.remKwhX10 = (remRaw + 2u) / 5u;
        vt.energyMs = now;
      } else if (d[0] == 1u && vt.energyMux && fullRaw <= 2000u) {
        vt.bufKwhX10 = (fullRaw + 5u) / 10u;
      } else if (legacyOk && d[0] > 2u) {
        vt.energyMux = false;
        vt.fullKwhX10 = fullLeg;
        vt.remKwhX10 = remLeg;
        vt.bufKwhX10 = 0;
        vt.energyMs = now;
      }
      (void)expLeg;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x3D2u: { // BMS_kwhCounters (BODY/PARTY): 0|32 累计充电 Wh, 32|32 累计放电 Wh
      if (bus == P4_CHASSIS || dlc != 8u) return;
      const uint32_t chgWh = (uint32_t)(raw & 0xFFFFFFFFULL);
      const uint32_t disWh = (uint32_t)((raw >> 32) & 0xFFFFFFFFULL);
      if ((chgWh == 0u && disWh == 0u) || chgWh > 2000000000u || disWh > 2000000000u) return;
      portENTER_CRITICAL(&vtMux);
      vt.totalChgKwhX10 = (chgWh + 50u) / 100u;
      vt.totalDisKwhX10 = (disWh + 50u) / 100u;
      vt.kwhCounterMs = now;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x2B4u: { // PCS_dcdcStatus (BODY/PARTY): 0|11 LV母线*0.01V, 32|12 DCDC电流*0.1A
      if (bus == P4_CHASSIS || dlc < 6u) return;
      const uint16_t lvV = (uint16_t)vtGetBitsLe(d, 0, 11);
      const uint16_t lvA = (uint16_t)vtGetBitsLe(d, 32, 12);
      // 兼容 12V 铅酸 (9.0~15.5V) 与 16V 锂电 (12.0~17.5V)，范围 8.00~18.00V
      if (lvV < 800u || lvV > 1800u || lvA > 2500u) return;
      portENTER_CRITICAL(&vtMux);
      vt.lvBusVx100 = lvV;
      vt.lvDcdcAx10 = lvA;
      vt.lvMs = now;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x332u: { // BMS 温度(mux0)与电芯电压(mux1) (BODY/PARTY)
      if (bus == P4_CHASSIS || dlc < 6) return;
      const uint8_t mux = d[0] & 0x03u;
      if (mux == 0u) {
        if (d[2] == 0xFFu || d[3] == 0xFFu) return;
        const int16_t tMax = (int16_t)d[2] * 5 - 400, tMin = (int16_t)d[3] * 5 - 400;
        if (tMin < -400 || tMax > 900 || tMax < tMin) return;
        const bool hasAvg = (d[4] != 0xFFu);
        const int16_t tAvg = hasAvg ? ((int16_t)d[4] * 5 - 400) : (int16_t)(((int32_t)tMax + tMin) / 2);
        portENTER_CRITICAL(&vtMux);
        vt.packMaxCx10 = tMax; vt.packMinCx10 = tMin;
        vt.packAvgCx10 = tAvg; vt.packAvgSeen = hasAvg;
        vt.packTempMs = now;
        vtPushTempHist(now, tAvg, vt.ambCx10);
        portEXIT_CRITICAL(&vtMux);
      } else if (mux == 1u) {
        const uint16_t vMax = vtGetBitsLe(d, 2, 12) * 2u, vMin = vtGetBitsLe(d, 16, 12) * 2u;
        if (vMax < 2000u || vMax > 4500u || vMin < 2000u || vMin > vMax) return;
        portENTER_CRITICAL(&vtMux);
        vt.cellMaxMv = vMax; vt.cellMinMv = vMin; vt.cellVoltMs = now;
        portEXIT_CRITICAL(&vtMux);
      }
      break;
    }
    case 0x321u: { // VCFRONT_sensors (BODY/CHASSIS): 优先 d[5] VCFRONT_tempAmbientFiltered，回退 d[3] 原始传感器
      if (bus == P4_PARTY || dlc < 8) return;
      const uint8_t rawAmb = (d[5] != 0u && d[5] != 0xFFu) ? d[5] : d[3];
      if (rawAmb == 0u || rawAmb == 0xFFu) return;
      const int16_t ambX10 = (int16_t)((int16_t)rawAmb * 5 - 400);
      if (ambX10 < -400 || ambX10 > 800) return;
      portENTER_CRITICAL(&vtMux);
      vt.ambCx10 = ambX10; vt.ambMs = now;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x2E1u: { // VCFRONT_status mux0 (BODY): 车门/前备箱/鸣笛/电池加热
      if (bus != P4_BODY || dlc < 8 || (d[0] & 0x07u) != 0u) return;
      const uint8_t frunkL = (d[0] >> 3) & 0x0Fu;
      bool frunkOp = false;
      const bool frunkOk = vtDecodeLatch(frunkL, frunkOp);
      portENTER_CRITICAL(&vtMux);
      vt.anyClosureOpen = ((d[6] >> 1) & 1u) != 0;
      vt.anyDoorOpen = ((d[6] >> 2) & 1u) != 0;
      vt.hornOn = ((d[6] >> 3) & 1u) != 0;
      vt.heatingActive = ((d[7] >> 7) & 1u) != 0;
      if (frunkOk) vt.frunkOpen = frunkOp;
      vt.closureMs = now; vt.heatMs = now;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x102u: { // VCLEFT_doorStatus (BODY 专用，避免与 PARTY 0x102 冲突)
      if (bus != P4_BODY || dlc < 1) return;
      bool flOp = false, rlOp = false;
      const bool flOk = vtDecodeLatch(d[0] & 0x0Fu, flOp);
      const bool rlOk = vtDecodeLatch((d[0] >> 4) & 0x0Fu, rlOp);
      if (!flOk && !rlOk) return;
      portENTER_CRITICAL(&vtMux);
      if (flOk) vt.doorFlOpen = flOp;
      if (rlOk) vt.doorRlOpen = rlOp;
      vt.doorLeftMs = now;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x103u: { // VCRIGHT_doorStatus (BODY 专用，避免与 CHASSIS/PARTY 0x103 冲突)
      if (bus != P4_BODY || dlc < 8) return;
      bool frOp = false, rrOp = false, tkOp = false;
      const bool frOk = vtDecodeLatch(d[0] & 0x0Fu, frOp);
      const bool rrOk = vtDecodeLatch((d[0] >> 4) & 0x0Fu, rrOp);
      const bool tkOk = vtDecodeLatch(d[7] & 0x0Fu, tkOp);
      if (!frOk && !rrOk && !tkOk) return;
      portENTER_CRITICAL(&vtMux);
      if (frOk) vt.doorFrOpen = frOp;
      if (rrOk) vt.doorRrOpen = rrOp;
      if (tkOk) vt.trunkOpen = tkOp;
      vt.doorRightMs = now;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x3F5u: { // VCFRONT_lighting (BODY): 状态 1 = 亮，0 = 灭；d[0] bit4 = 双闪
      if (bus != P4_BODY || dlc < 7) return;
      const bool tL = vtGetBitsLe(d, 50, 2) == 1u;
      const bool tR = vtGetBitsLe(d, 52, 2) == 1u;
      portENTER_CRITICAL(&vtMux);
      vt.lowBeam = vtGetBitsLe(d, 28, 2) == 1u || vtGetBitsLe(d, 30, 2) == 1u;
      vt.highBeam = vtGetBitsLe(d, 32, 2) == 1u || vtGetBitsLe(d, 34, 2) == 1u;
      vt.fogLight = vtGetBitsLe(d, 40, 2) == 1u || vtGetBitsLe(d, 42, 2) == 1u;
      vt.turnLeft = tL;
      vt.turnRight = tR;
      vt.hazard = ((d[0] & 0x10u) != 0u) || (tL && tR);
      vt.lightMs = now;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x204u: { // PCS_chgStatus: hvChargeStatus bits4..5 (2=充电中 3=故障), chgMainState bits0..3
      if (dlc < 1) return;
      const uint8_t hv = (d[0] >> 4) & 3u, main = d[0] & 0x0Fu;
      const uint16_t ac = (uint16_t)((raw >> 16) & 0xFFu);
      const uint16_t maxAc = (uint16_t)((raw >> 24) & 0xFFu);
      portENTER_CRITICAL(&vtMux);
      vt.chargeState = hv;
      vt.charging = (hv == 2u || main == 6u);
      vt.chargeFault = (hv == 3u || main == 8u);
      vt.chargeAcPowerKwX10 = ac;
      vt.chargeMaxAcPowerKwX10 = maxAc;
      vt.chargeExtraMs = now;
      vt.chargeMs = now;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x333u: { // UI_chargeRequest: acChargeCurrentLimit 8|7 A, chargeTerminationPct 16|10 (0.1%)
      if (dlc < 4) return;
      const uint8_t limA = (uint8_t)vtGetBitsLe(d, 8, 7);
      const uint16_t limPct = (uint16_t)vtGetBitsLe(d, 16, 10);
      portENTER_CRITICAL(&vtMux);
      vt.chargeLimitA = limA;
      if (limPct <= 1000u) vt.chargeLimitPctX10 = limPct;
      vt.chargeExtraMs = now;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x312u: { // BMS_thermalStatus: 散热/流量/进液目标温度
      if (dlc < 8) return;
      const uint16_t diss = (uint16_t)vtGetBitsLe(d, 0, 10);
      const uint8_t flow = (uint8_t)vtGetBitsLe(d, 10, 7);
      const uint16_t coolRaw = (uint16_t)vtGetBitsLe(d, 17, 9);
      const uint16_t passRaw = (uint16_t)vtGetBitsLe(d, 26, 9);
      const uint16_t heatRaw = (uint16_t)vtGetBitsLe(d, 35, 9);
      const bool noFlow = ((d[7] >> 7) & 1u) != 0u;
      const auto convT = [](uint16_t rawT) -> int16_t {
        if (rawT >= 0x1FFu) return 0;
        return (int16_t)(((int32_t)rawT * 25) / 10 - 250);
      };
      portENTER_CRITICAL(&vtMux);
      vt.thermDissipKwX100 = (uint16_t)(diss * 2u);
      vt.thermFlowLpmX10 = (uint16_t)(flow * 3u);
      vt.inletCoolTargetCx10 = convT(coolRaw);
      vt.inletPassiveTargetCx10 = convT(passRaw);
      vt.inletHeatTargetCx10 = convT(heatRaw);
      vt.thermNoFlow = noFlow;
      vt.thermMs = now;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x219u: { // VCSEC_TPMSData (P4_BODY, DLC>=6):
      // 实车 2022 Model Y 抓包验证：
      //   MUX 5 (d[0]==0x05): d[2..5] 依次为 FL/FR/RL/RR 实时胎压 (*0.025 bar)，驻车不断播
      //   MUX 0..3 (d[0]==0..3): 单轮传感器帧，d[3] 为胎温 (raw - 40 °C，0xFF=休眠/无效)
      //   MUX 4 (d[0]==0x04): 前后目标胎压，不覆盖实时胎压
      //   注：Bus B 上存在 3 字节无关 0x219，必须限定 P4_BODY 且 dlc >= 6
      if (bus != P4_BODY || dlc < 6u) return;
      const uint8_t mux = d[0];
      if (mux == 5u) {
        portENTER_CRITICAL(&vtMux);
        for (uint8_t w = 0u; w < 4u; ++w) {
          const uint8_t rawP = d[2u + w];
          if (rawP < 20u || rawP > 220u) continue;
          vt.tires[w].barX100 = (uint16_t)(((uint32_t)rawP * 25u + 5u) / 10u);
          vt.tires[w].ms = now;
        }
        portEXIT_CRITICAL(&vtMux);
      } else if (mux <= 3u) {
        const uint8_t rawT = d[3];
        if (rawT >= 10u && rawT <= 160u) {
          portENTER_CRITICAL(&vtMux);
          vt.tires[mux].tempC = (int8_t)((int16_t)rawT - 40);
          vt.tires[mux].tempMs = now;
          portEXIT_CRITICAL(&vtMux);
        }
      }
      break;
    }
    case 0x31Fu: { // UI_tirePressures / TPMS_data: d[0..3] 依次为 FL/FR/RL/RR 胎压(*0.025 bar)，不含胎温！
      if (dlc < 4) return;
      portENTER_CRITICAL(&vtMux);
      for (uint8_t w = 0; w < 4u; ++w) {
        const uint8_t rawP = d[w];
        if (rawP < 20u || rawP > 220u) continue;
        vt.tires[w].barX100 = (uint16_t)(((uint32_t)rawP * 25u + 5u) / 10u);
        vt.tires[w].ms = now;
      }
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x353u: { // UI_status (BODY/CHASSIS) 车机 CPU(byte7) & PCB(byte6) 温度 int8 + 40
      if (bus == P4_PARTY || dlc < 8) return;
      const int16_t cpu10 = (int16_t)(((int16_t)(int8_t)d[7]) + 40) * 10;
      const int16_t pcb10 = (int16_t)(((int16_t)(int8_t)d[6]) + 40) * 10;
      if (cpu10 < -300 || cpu10 > 1300) return;
      portENTER_CRITICAL(&vtMux);
      vt.mcuCpuCx10 = cpu10;
      if (pcb10 >= -300 && pcb10 <= 1300) vt.mcuPcbCx10 = pcb10;
      vt.mcuCpuMs = now;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x5E9u: { // APP_alertLog (CHASSIS) mux 171: 智驾芯片核心温度（最高优先级）
      if (bus != P4_CHASSIS || dlc < 6) return;
      const uint16_t alertId = (uint16_t)(((uint16_t)d[0]) | (((uint16_t)(d[1] & 0x3Fu)) << 8));
      if (alertId != 171u) return;
      const int16_t tA = (int16_t)d[2] - 128;
      const int16_t tB = (int16_t)d[3] - 128;
      const int16_t tP = (int16_t)d[4] - 128;
      const int16_t mx = (tA > tB ? (tA > tP ? tA : tP) : (tB > tP ? tB : tP));
      if (mx <= -30 || mx >= 130) return;
      portENTER_CRITICAL(&vtMux);
      vt.apBoardCx10 = (int16_t)(mx * 10);
      vt.apBoardMs = now;
      vt.apTempSource = 0x5E9u;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x3FCu: { // APP_boardTemperatures (CHASSIS/BODY) byte0 - 128（次优先级回退）
      if (bus == P4_PARTY || dlc < 1 || d[0] == 0u) return;
      const int16_t c10 = ((int16_t)d[0] - 128) * 10;
      if (c10 < -300 || c10 > 1300) return;
      portENTER_CRITICAL(&vtMux);
      const bool highFresh = (vt.apTempSource == 0x5E9u && vt.apBoardMs != 0u && (uint32_t)(now - vt.apBoardMs) <= VT_TEMP_FRESH_MS);
      if (!highFresh) {
        vt.apBoardCx10 = c10; vt.apBoardMs = now; vt.apTempSource = 0x3FCu;
      }
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x499u: { // APP_cameraTemperatures (CHASSIS) byte3 - 60（兜底回退）
      if (bus != P4_CHASSIS || dlc < 5 || d[3] == 0xFFu) return;
      const int16_t c10 = ((int16_t)d[3] - 60) * 10;
      if (c10 < -300 || c10 > 1300) return;
      portENTER_CRITICAL(&vtMux);
      const bool betterFresh = ((vt.apTempSource == 0x5E9u || vt.apTempSource == 0x3FCu) && vt.apBoardMs != 0u && (uint32_t)(now - vt.apBoardMs) <= VT_TEMP_FRESH_MS);
      if (!betterFresh) {
        vt.apBoardCx10 = c10; vt.apBoardMs = now; vt.apTempSource = 0x499u;
      }
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x376u: { // DIF (前电机定子温度, 复用 preheat_pure.h 已实车验证口径; 单电机后驱无此帧)
      if (dlc < 8 || (d[0] & 0x07u) != 0u || d[3] == 0u || d[3] == 0xFFu) return;
      const int16_t c = (int16_t)d[3] - 40;
      if (c < -40 || c > 180) return;
      portENTER_CRITICAL(&vtMux);
      vt.frontMotorTempCx10 = (int16_t)(c * 10);
      vt.frontMotorTempMs = now;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x315u: { // DIR (后电机定子温度, 复用 preheat_pure.h 已实车验证口径; 2022 款 LFP 车同样发 0x347 与 0x315，不可按 0x347 误判屏蔽)
      if (dlc < 8 || (d[0] & 0x07u) != 0u || d[3] == 0u || d[3] == 0xFFu) return;
      const int16_t c = (int16_t)d[3] - 40;
      if (c < -40 || c > 180) return;
      portENTER_CRITICAL(&vtMux);
      vt.rearMotorTempCx10 = (int16_t)(c * 10);
      vt.rearMotorTempMs = now;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x2E5u: { // DIF 前电机定子加热功率 (d[4] * 0.08 kW)
      if (dlc < 8) return;
      const uint16_t kw100 = (uint16_t)((uint32_t)d[4] * 8u);
      portENTER_CRITICAL(&vtMux);
      vt.frontStatorKwX100 = kw100;
      vt.frontStatorKwMs = now;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    case 0x266u: { // DIR 后电机定子加热功率 (d[4] * 0.08 kW)
      if (dlc < 8) return;
      const uint16_t kw100 = (uint16_t)((uint32_t)d[4] * 8u);
      portENTER_CRITICAL(&vtMux);
      vt.rearStatorKwX100 = kw100;
      vt.rearStatorKwMs = now;
      portEXIT_CRITICAL(&vtMux);
      break;
    }
    default:
      break;
  }
  (void)bus;
}

// 输出车况 JSON（所有信号配 *Seen，超期自动标 false）
static String vehicleTelemetryJson() {
  const uint32_t now = (uint32_t)millis();
  auto fresh = [now](uint32_t ms, uint32_t win) -> bool { return ms != 0u && (uint32_t)(now - ms) <= win; };

  String s;
  s.reserve(2600);
  JsonWriterArduino jw(s);

  portENTER_CRITICAL(&vtMux);
  const uint8_t gear = vt.gearCode;
  const uint32_t gearMs = vt.gearMs, speedMs = vt.speedMs;
  const int32_t spdX10 = vt.speedKmhX10;
  const bool socOk = fresh(vt.socMs, 15000UL);
  const uint16_t socX10 = vt.socX10;
  const bool soc292 = vt.socFromUi292;
  const bool rngOk = fresh(vt.rangeMs, 15000UL);
  const uint16_t rngX10 = vt.rangeKmX10;
  const bool hvOk = fresh(vt.hvMs, 5000UL);
  const uint16_t pv = vt.packVx100;
  const int16_t pa = vt.packAx10;
  const bool enOk = fresh(vt.energyMs, 20000UL);
  const uint16_t fullX10 = vt.fullKwhX10, remX10 = vt.remKwhX10;
  const uint16_t bol = (vtManualRefKwhX10 != 0u) ? vtManualRefKwhX10 : vt.bolKwhX10;
  const bool bolCal = (vtManualRefKwhX10 != 0u);
  const bool kwhOk = fresh(vt.kwhCounterMs, 60000UL);
  const uint32_t totChgX10 = vt.totalChgKwhX10, totDisX10 = vt.totalDisKwhX10;
  const bool lvOk = fresh(vt.lvMs, 10000UL);
  const uint16_t lvVx100 = vt.lvBusVx100, lvAx10 = vt.lvDcdcAx10;
  const bool tpOk = fresh(vt.packTempMs, VT_TEMP_FRESH_MS);
  const int16_t tMax = vt.packMaxCx10, tMin = vt.packMinCx10;
  const int16_t tAvg = vt.packAvgSeen ? vt.packAvgCx10 : (int16_t)(((int32_t)tMax + tMin) / 2);
  const bool cellOk = fresh(vt.cellVoltMs, VT_TEMP_FRESH_MS);
  const uint16_t cMax = vt.cellMaxMv, cMin = vt.cellMinMv;
  const bool ambOk = fresh(vt.ambMs, 30000UL);
  const int16_t amb = vt.ambCx10;
  const bool heatOk = fresh(vt.heatMs, 10000UL);
  const bool heatAct = vt.heatingActive;
  const bool cloOk = fresh(vt.closureMs, 10000UL);
  const bool dFL = fresh(vt.doorLeftMs, 10000UL) && vt.doorFlOpen;
  const bool dRL = fresh(vt.doorLeftMs, 10000UL) && vt.doorRlOpen;
  const bool dFR = fresh(vt.doorRightMs, 10000UL) && vt.doorFrOpen;
  const bool dRR = fresh(vt.doorRightMs, 10000UL) && vt.doorRrOpen;
  const bool frunk = fresh(vt.closureMs, 10000UL) && vt.frunkOpen;
  const bool trunk = fresh(vt.doorRightMs, 10000UL) && vt.trunkOpen;
  const bool horn = fresh(vt.closureMs, 10000UL) && vt.hornOn;
  const bool ltOk = fresh(vt.lightMs, 10000UL);
  const bool lowB = ltOk && vt.lowBeam, hiB = ltOk && vt.highBeam, fogB = ltOk && vt.fogLight;
  const bool tL = ltOk && vt.turnLeft, tR = ltOk && vt.turnRight, haz = ltOk && vt.hazard;
  const bool brk = fresh(vt.brakeMs, 5000UL) && vt.brakeLight;
  const bool chgOk = fresh(vt.chargeMs, 10000UL);
  const bool chg = chgOk && vt.charging, chgFault = chgOk && vt.chargeFault;
  VtTire tCopy[4];
  for (uint8_t i = 0; i < 4; ++i) tCopy[i] = vt.tires[i];
  const bool doorSeen = (vt.doorLeftMs != 0u || vt.doorRightMs != 0u);
  const bool cpuOk = fresh(vt.mcuCpuMs, VT_TEMP_FRESH_MS);
  const int16_t cpuC = vt.mcuCpuCx10;
  const int16_t pcbC = vt.mcuPcbCx10;
  const bool apOk = fresh(vt.apBoardMs, VT_TEMP_FRESH_MS);
  const int16_t apC = vt.apBoardCx10;
  const uint16_t apSrc = apOk ? vt.apTempSource : 0u;
  const bool rngExOk = fresh(vt.rangeExtraMs, 15000UL);
  const uint16_t ratedX10 = vt.ratedWhKmX10, idealX10 = vt.idealRangeKmX10;
  const uint8_t usoe = vt.usoePct;
  const bool thermOk = fresh(vt.thermMs, 10000UL);
  const uint16_t thermDiss = vt.thermDissipKwX100, thermFlow = vt.thermFlowLpmX10;
  const int16_t inletCool = vt.inletCoolTargetCx10, inletHeat = vt.inletHeatTargetCx10, inletPass = vt.inletPassiveTargetCx10;
  const bool thermNoFlow = vt.thermNoFlow;
  const bool fmOk = fresh(vt.frontMotorTempMs, VT_TEMP_FRESH_MS);
  const int16_t fmC10 = vt.frontMotorTempCx10;
  const bool rmOk = fresh(vt.rearMotorTempMs, VT_TEMP_FRESH_MS);
  const int16_t rmC10 = vt.rearMotorTempCx10;
  const bool fsOk = fresh(vt.frontStatorKwMs, 10000UL);
  const uint16_t fsKw100 = vt.frontStatorKwX100;
  const bool rsOk = fresh(vt.rearStatorKwMs, 10000UL);
  const uint16_t rsKw100 = vt.rearStatorKwX100;
  const bool chgExOk = fresh(vt.chargeExtraMs, 10000UL);
  const uint16_t chgAc = vt.chargeAcPowerKwX10, chgMaxAc = vt.chargeMaxAcPowerKwX10;
  const uint8_t chgLimA = vt.chargeLimitA;
  const uint16_t chgLimPct = vt.chargeLimitPctX10;
  const bool accelRun = vt.accelRunning;
  const uint32_t accelEl = accelRun ? (uint32_t)(now - vt.accelStartMs) : 0u;
  const uint32_t accel60 = vt.accel060Ms, accel100 = vt.accel0100Ms, accelBest = vt.accelBestMs;
  const uint8_t hCount = vtHistCount, hHead = vtHistHead;
  int16_t histP[VT_TEMP_HIST_CAP];
  for (uint8_t i = 0; i < hCount; ++i) {
    const uint8_t idx = (uint8_t)((hHead + VT_TEMP_HIST_CAP - hCount + i) % VT_TEMP_HIST_CAP);
    histP[i] = vtHistPack[idx];
  }
  portEXIT_CRITICAL(&vtMux);

  // 温度历史数组单独组装（JSON 数组不含键名，拼接到字符串末尾最省事）
  String histArr = "[";
  for (uint8_t i = 0; i < hCount; ++i) {
    if (i) histArr += ",";
    char buf[16];
    snprintf(buf, sizeof(buf), "%.1f", histP[i] / 10.0);
    histArr += buf;
  }
  histArr += "]";

  jw.boolean("ok", true);
  jw.boolean("gearSeen", fresh(gearMs, 5000UL));
  const char *gStr = "-";
  if (gear == 1) gStr = "P"; else if (gear == 2) gStr = "R"; else if (gear == 3) gStr = "N"; else if (gear == 4) gStr = "D";
  jw.string("gear", gStr);
  jw.u32("gearCode", gear);
  jw.boolean("speedSeen", fresh(speedMs, 3000UL));
  jw.fixed("speedKmh", spdX10, 1);
  jw.boolean("socSeen", socOk);
  jw.fixed("socPct", socX10, 1);
  jw.string("socSource", soc292 ? "0x292-ui" : "0x33a-ui");
  jw.boolean("rangeSeen", rngOk);
  jw.fixed("rangeKm", rngX10, 1);
  jw.boolean("ratedWhKmSeen", rngExOk && ratedX10 > 0u);
  jw.fixed("ratedWhKm", ratedX10, 1);
  jw.boolean("idealRangeSeen", rngExOk && idealX10 > 0u);
  jw.fixed("idealRangeKm", idealX10, 1);
  jw.boolean("usoeSeen", rngExOk && usoe <= 100u);
  jw.u32("usoePct", usoe);
  jw.boolean("hvSeen", hvOk);
  jw.fixed("packVoltage", (int32_t)pv, 2);
  jw.fixed("packCurrentA", pa, 1);
  // 功率 kW（正数=充电/回收，负数=驱动放电）：pv(V*100)*pa(A*10) = W*1000，kW*100 = pv*pa/10000
  const int32_t pwrFinalX100 = (int32_t)(((int64_t)pv * pa) / 10000LL);
  jw.fixed("packPowerKw", pwrFinalX100, 2);

  jw.boolean("energySeen", enOk);
  jw.fixed("fullKwh", fullX10, 1);
  jw.fixed("remKwh", remX10, 1);
  jw.boolean("sohSeen", enOk && bol > 0u && fullX10 > 0u);
  const uint16_t sohX10 = (bol > 0u) ? (uint16_t)min(1000L, (1000L * fullX10) / bol) : 0u;
  jw.fixed("sohPct", sohX10, 1);
  jw.u32("bolRefX10", bol);
  jw.boolean("bolManual", bolCal);
  jw.boolean("energyToChargeSeen", enOk && fullX10 >= remX10);
  jw.fixed("energyToChargeKwh", (int32_t)fullX10 - (int32_t)remX10, 1);
  jw.boolean("kwhCounterSeen", kwhOk);
  jw.fixed("totalChargeKwh", (int32_t)totChgX10, 1);
  jw.fixed("totalDischargeKwh", (int32_t)totDisX10, 1);
  jw.boolean("lvSeen", lvOk);
  jw.fixed("lvVoltage", (int32_t)lvVx100, 2);
  jw.fixed("lvCurrentA", (int32_t)lvAx10, 1);
  // 低压 DCDC 输出功率 W: lvVx100 (0.01V) * lvAx10 (0.1A) / 1000
  const uint32_t lvPwrW = ((uint32_t)lvVx100 * (uint32_t)lvAx10 + 500u) / 1000u;
  jw.u32("lvPowerW", lvPwrW);
  jw.boolean("lvIs16V", lvOk && lvVx100 >= 1480u);

  jw.boolean("packTempSeen", tpOk);
  jw.fixed("packTempAvgC", tAvg, 1);
  jw.fixed("packTempMinC", tMin, 1);
  jw.fixed("packTempMaxC", tMax, 1);
  jw.boolean("cellSeen", cellOk);
  jw.u32("cellMaxMv", cMax);
  jw.u32("cellMinMv", cMin);
  jw.u32("cellDeltaMv", (cellOk && cMax >= cMin) ? (cMax - cMin) : 0u);
  jw.boolean("ambientSeen", ambOk);
  jw.fixed("ambientC", amb, 1);
  jw.boolean("preheatSeen", heatOk);
  jw.boolean("heatingActive", heatAct);
  jw.boolean("thermalSeen", thermOk);
  jw.fixed("thermalDissipationKw", thermDiss, 2);
  jw.fixed("coolantFlowLpm", thermFlow, 1);
  jw.fixed("inletCoolTargetC", inletCool, 1);
  jw.fixed("inletHeatTargetC", inletHeat, 1);
  jw.fixed("inletPassiveTargetC", inletPass, 1);
  jw.boolean("coolantNoFlow", thermOk && thermNoFlow);
  jw.boolean("frontMotorTempSeen", fmOk);
  jw.fixed("frontMotorTempC", fmC10, 1);
  jw.boolean("rearMotorTempSeen", rmOk);
  jw.fixed("rearMotorTempC", rmC10, 1);
  jw.boolean("frontStatorKwSeen", fsOk);
  jw.fixed("frontStatorKw", fsKw100, 2);
  jw.boolean("rearStatorKwSeen", rsOk);
  jw.fixed("rearStatorKw", rsKw100, 2);

  jw.boolean("closureSeen", cloOk || doorSeen);
  jw.boolean("doorFlOpen", dFL); jw.boolean("doorFrOpen", dFR);
  jw.boolean("doorRlOpen", dRL); jw.boolean("doorRrOpen", dRR);
  jw.boolean("frunkOpen", frunk); jw.boolean("trunkOpen", trunk);
  jw.boolean("hornOn", horn);

  jw.boolean("lightsSeen", ltOk);
  jw.boolean("lowBeam", lowB); jw.boolean("highBeam", hiB); jw.boolean("fogLight", fogB);
  jw.boolean("turnLeft", tL); jw.boolean("turnRight", tR); jw.boolean("hazard", haz); jw.boolean("brakeLight", brk);

  jw.boolean("chargeSeen", chgOk);
  jw.boolean("charging", chg);
  jw.boolean("chargeFault", chgFault);
  jw.boolean("chargeExtraSeen", chgExOk);
  jw.fixed("chargeAcPowerKw", chgAc, 1);
  jw.fixed("chargeMaxAcPowerKw", chgMaxAc, 1);
  jw.boolean("chargeLimitSeen", chgExOk && chgLimA > 0u);
  jw.u32("chargeLimitA", chgLimA);
  jw.fixed("chargeLimitPct", chgLimPct, 1);

  const char *tKeys[4] = {"fl", "fr", "rl", "rr"};
  for (uint8_t i = 0; i < 4; ++i) {
    String kOk = String("tire") + tKeys[i] + "Seen";
    String kBar = String("tire") + tKeys[i] + "Bar";
    String kTempOk = String("tire") + tKeys[i] + "TempSeen";
    String kTemp = String("tire") + tKeys[i] + "TempC";
    const bool pFresh = fresh(tCopy[i].ms, VT_TPMS_FRESH_MS);
    const bool tFresh = fresh(tCopy[i].tempMs, VT_TPMS_FRESH_MS);
    jw.boolean(kOk.c_str(), pFresh);
    jw.fixed(kBar.c_str(), tCopy[i].barX100, 2);
    jw.boolean(kTempOk.c_str(), tFresh);
    jw.i32(kTemp.c_str(), tFresh ? tCopy[i].tempC : 0);
  }

  jw.boolean("mcuTempSeen", cpuOk);
  jw.fixed("mcuTempC", cpuC, 1);
  jw.boolean("mcuPcbSeen", cpuOk);
  jw.fixed("mcuPcbTempC", pcbC, 1);
  jw.boolean("apTempSeen", apOk);
  jw.fixed("apTempC", apC, 1);
  jw.u32("apTempSource", apSrc);
  jw.boolean("accelRunning", accelRun);
  jw.u32("accelElapsedMs", accelEl);
  jw.u32("accel060Ms", accel60);
  jw.u32("accel0100Ms", accel100);
  jw.u32("accelBestMs", accelBest);
  jw.raw("packTempHistC", histArr);
  jw.finish();
  return s;
}
