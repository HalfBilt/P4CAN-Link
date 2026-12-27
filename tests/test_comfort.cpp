#include <cassert>
#include <cstdint>
#include <cstring>
#include <cstdlib>
#include <vector>
#include <string>
#include <map>

using portMUX_TYPE = int;
using esp_err_t = int;
constexpr int portMUX_INITIALIZER_UNLOCKED = 0, pdTRUE = 1, ESP_OK = 0;
constexpr uint8_t P4_BODY = 0, P4_CHASSIS = 1;
constexpr uint8_t TESLA_GEAR_P = 1, TESLA_GEAR_D = 4;
constexpr uint8_t CAN_TX_FRESH_VH = 1, CAN_TX_FRESH_PARTY = 4;
#define pdMS_TO_TICKS(x) (x)

int canTxBarrierMutex = 1, stateMux = 0, nagCtxMux = 0;
bool held = false, ready = true, passive = false, canTxAdministrativeHold = false;
bool admission = true, txBarrierAllows = true, txSuccess = true, bodyTxCapable = true;
uint32_t now = 100;
struct CanTxBarrierState { uint32_t epoch = 3; } canTxBarrierState;
uint8_t gear118Raw = TESLA_GEAR_P;
uint32_t gear118Ms = 100;
uint8_t doorOpenBits = 0;
uint32_t doorMsVal = 100;
struct { bool vehicleSpeedValid = true; uint32_t lastVehicleSpeedMs = 100; uint16_t vehicleSpeedRaw = 500; } nagCtx;

void portENTER_CRITICAL(int *) {}
void portEXIT_CRITICAL(int *) {}
int xSemaphoreTake(int, int) { if (held) return 0; held = true; return 1; }
void xSemaphoreGive(int) { assert(held); held = false; }
uint32_t millis() { return now; }
bool canUsbPassive() { return passive; }
bool p4CanAllRunning() { return ready; }
uint8_t p4CanBusB() { return 1; }
bool twaiNonSummonAdmissionOpen() { return admission; }
bool canTxBarrierAllowsMaskedPure(const CanTxBarrierState &, uint32_t, uint8_t) { return txBarrierAllows; }
void vTaskDelay(int) {}

struct CanFrame { uint32_t can_id = 0; uint8_t can_dlc = 0, bus = 0, data[8] = {}; };
std::vector<CanFrame> sent;
int p4CanSendFrame(const CanFrame *f) {
  assert(held);
  sent.push_back(*f);
  return txSuccess ? ESP_OK : -1;
}

uint32_t savedConfig = 0;
bool writeOk = true;
struct Preferences {
  bool begin(const char *, bool) { return true; }
  uint32_t getUInt(const char *, uint32_t) { return savedConfig; }
  size_t putUInt(const char *, uint32_t v) { if (!writeOk) return 0; savedConfig = v; return 4; }
  void end() {}
};

#include "runtime_gate_pure.h"

#define P4_COMFORT_BODY_TX_SUPPORTED() (bodyTxCapable)
#define P4_COMFORT_DOOR_SNAPSHOT(openBitsOut, msOut) \
  do { (openBitsOut) = doorOpenBits; (msOut) = doorMsVal; } while (0)
#include "comfort/comfort_runtime.h"

struct String : std::string {
  using std::string::string;
  String(std::string s) : std::string(s) {}
  int toInt() const { return std::stoi(*this); }
};
struct {
  std::map<std::string, String> args;
  int status = 0;
  std::string body;
  bool hasArg(const char *k) { return args.count(k) != 0; }
  String arg(const char *k) { return args[k]; }
  void send(int code, const char *, const String &b) { status = code; body = b; }
} server;
struct JsonWriterArduino {
  String &out;
  JsonWriterArduino(String &o) : out(o) { out += "{"; }
  void boolean(const char *k, bool v) { out += "\""; out += k; out += v ? "\":1," : "\":0,"; }
  void u32(const char *k, uint32_t v) { out += "\""; out += k; out += "\":"; out += std::to_string(v); out += ","; }
  void string(const char *k, const char *v) { out += "\""; out += k; out += "\":\""; out += v; out += "\","; }
  void finish() { out += "}"; }
};
bool httpBoolArg(const char *k, bool &out) {
  const String v = server.arg(k);
  if (v != "0" && v != "1") return false;
  out = v == "1";
  return true;
}
bool httpDecimalU16InRange(const String &raw, uint16_t mn, uint16_t mx, uint16_t &out) {
  if (raw.empty()) return false;
  for (char c : raw) if (c < '0' || c > '9') return false;
  const unsigned long v = strtoul(raw.c_str(), nullptr, 10);
  if (v < mn || v > mx) return false;
  out = (uint16_t)v;
  return true;
}
#include "comfort/comfort_web.h"

static uint8_t checksum3A1(uint8_t seed, const uint8_t *d) {
  return comfortAdditiveChecksumPure(seed, d, 7u);
}

static void feed(uint16_t id, const uint8_t *d, uint8_t dlc, uint32_t t) {
  comfortObserve(P4_BODY, id, d, dlc, t);
}

static void freshInputs() {
  gear118Ms = now;
  nagCtx.lastVehicleSpeedMs = now;
  doorMsVal = now;
}

static void make3C2(uint8_t *d) {
  memset(d, 0, 8);
  d[0] = 0x00;
  // d6: driver buckle=1, driver occ=2, rearLeft buckle=1, rearCenter occ=2
  d[6] = (uint8_t)(1u | (2u << 2) | (1u << 4) | (2u << 6));
  // d7: rearLeftOcc=2, rearRightOcc=2, brake=1, hvac=0, rearCenterBuckle=1
  d[7] = (uint8_t)(2u | (2u << 2) | (1u << 4) | (1u << 6));
}
static void make3C3(uint8_t *d) {
  memset(d, 0, 7);
  // d5: front buckle=1, front occ=2, rearCenter buckle=1, rearRight buckle=1
  d[5] = (uint8_t)(1u | (2u << 2) | (1u << 4) | (1u << 6));
}
static void make31A(uint8_t *d, bool buckled) {
  memset(d, 0, 8);
  d[0] = (uint8_t)(1u | (buckled ? 0x08u : 0x00u)); // occ=1, buckle 0/1
  d[7] = teslaAdditiveChecksumPure(0x31Au, d);
}
static void make3A1(uint8_t *d, bool driverPresent, bool driverBuckled, uint8_t ctr, uint8_t seed) {
  memset(d, 0, 8);
  if (driverPresent) d[0] |= 0x80u;
  d[4] = (uint8_t)(1u | (1u << 2) | (1u << 4) | (2u << 6)); // driver, pass, 2RowL unbuckled; center SNA
  d[5] = 1u; // 2RowRight unbuckled
  if (driverBuckled) { d[3] |= 0x40u; d[4] &= (uint8_t)~0x03u; }
  d[6] = (uint8_t)(ctr << 4);
  d[7] = checksum3A1(seed, d);
}
static void make2F3AcOn(uint8_t *d) {
  memset(d, 0, 8);
  uint8_t req[8] = {0x16, (uint8_t)(0x18 | (2u << 5)), (uint8_t)(5u | (1u << 4) | (0u << 6)), (uint8_t)(1u << 2), 0, 0, 0, 0};
  memcpy(d, req, 5);
}
static void make2F3Off(uint8_t *d) {
  memset(d, 0, 8);
  d[0] = 0x16; d[1] = (uint8_t)(0x18 | (1u << 5)); d[2] = 0; d[3] = 0; d[4] = 0;
}
static void make243(uint8_t *d, bool acRunning, uint8_t blower) {
  memset(d, 0, 8);
  d[0] = 0x00; // mux0
  d[5] = (uint8_t)(blower << 4);
  d[6] = (uint8_t)((acRunning ? (1u << 2) : 0u) | (1u << 3)); // acRunning + power ON
}

static void resetState() {
  comfortBeltEnabled = false; comfortBeltMask = 0; comfortAcDryEnabled = false; comfortAcDryMinutes = 5;
  comfortEpoch = 0;
  for (uint8_t i = 0; i < CS_COUNT; ++i) comfortSlots[i] = ComfortSlot{};
  comfortDryPhase = 0; comfortDryReason = 0; comfortDryManual = false;
  comfortDryStartMs = comfortDryEndMs = comfortLastDryEndMs = 0;
  comfortDryDoneCount = comfortDryAbortCount = 0;
  comfortDryStartReq = comfortDryStopReq = false;
  comfortAcRunAccumMs = 0; comfortAcWet = false; comfortAcWetUntilMs = 0;
  comfortDriverExitSeen = false; comfortDriverPresent = false; comfortDriverPresentMs = 0;
  comfortDriverOccRaw = 0; comfortDriverOccMs = 0;
  comfortAllClosedSinceMs = 0; comfortAcFbRunSinceMs = 0; comfortLastServiceMs = 0;
  comfortParkedNow = comfortSpeedOkNow = comfortDoorsClosedNow = comfortAcRunningNow = false;
  comfortTransportNow = comfortDriverAwayNow = comfortAcFbSeenNow = comfortAcReqFreshNow = false;
  comfortSeed3A1 = 0; comfortSeed3A1Valid = false;
  sent.clear(); now = 100; savedConfig = 0; writeOk = true;
  held = false; ready = true; passive = false; canTxAdministrativeHold = false;
  txBarrierAllows = txSuccess = bodyTxCapable = true;
  admission = true; canTxBarrierState.epoch = 3;
  gear118Raw = TESLA_GEAR_P; doorOpenBits = 0;
  nagCtx.vehicleSpeedValid = true; nagCtx.vehicleSpeedRaw = 500;
  freshInputs();
  server.args.clear(); server.status = 0; server.body.clear();
}

int main() {
  // ── 1. Pure patch logic ────────────────────────────────────
  {
    uint8_t d[8]; make3C2(d);
    const uint8_t origOcc = (uint8_t)(d[6] & 0xCCu);
    const uint8_t origTop = (uint8_t)(d[7] & 0x3Fu);
    assert(comfortPatchSwitchLeftPure(d, 8, COMFORT_SEAT_BIT(COMFORT_SEAT_DRIVER) |
                                              COMFORT_SEAT_BIT(COMFORT_SEAT_REAR_LEFT) |
                                              COMFORT_SEAT_BIT(COMFORT_SEAT_REAR_CENTER)));
    assert(((d[6] >> 0) & 3u) == 2u && ((d[6] >> 4) & 3u) == 2u);  // driver + rearLeft
    assert((d[6] & 0xCCu) == origOcc);                              // occupancy untouched
    assert(((d[7] >> 6) & 3u) == 2u && (d[7] & 0x3Fu) == origTop);  // rearCenter only
    assert(!comfortPatchSwitchLeftPure(d, 8, 0x1Fu));               // already buckled -> no change
    uint8_t mux1[8]; make3C2(mux1); mux1[0] = 0x01;
    assert(!comfortPatchSwitchLeftPure(mux1, 8, 0x1Fu));            // mux1 never touched
    uint8_t sna[8]; make3C2(sna); sna[6] = (uint8_t)((sna[6] & 0xFCu) | 0x00u); // SNA stays SNA
    assert(!comfortPatchSwitchLeftPure(sna, 8, COMFORT_SEAT_BIT(COMFORT_SEAT_DRIVER)) || ((sna[6] & 3u) == 0u));
    assert((sna[6] & 3u) == 0u);

    uint8_t r[7]; make3C3(r);
    assert(comfortPatchSwitchRightPure(r, 7, COMFORT_SEAT_BIT(COMFORT_SEAT_FRONT_PASSENGER) |
                                              COMFORT_SEAT_BIT(COMFORT_SEAT_REAR_RIGHT)));
    assert(((r[5] >> 0) & 3u) == 2u && ((r[5] >> 2) & 3u) == 2u);
    assert(((r[5] >> 4) & 3u) == 1u);   // unselected rear center untouched
    assert(((r[5] >> 6) & 3u) == 2u);
    assert(comfortPatchSwitchRightPure(r, 7, 0x1Fu));   // remaining rearCenter patched
    assert(((r[5] >> 4) & 3u) == 2u);
    assert(!comfortPatchSwitchRightPure(r, 7, 0x1Fu));

    uint8_t d31a[8]; make31A(d31a, false);
    assert(!comfortPatchRestraint31APure(d31a, 8, COMFORT_SEAT_BIT(COMFORT_SEAT_DRIVER)));
    assert(comfortPatchRestraint31APure(d31a, 8, COMFORT_SEAT_BIT(COMFORT_SEAT_FRONT_PASSENGER)));
    assert(((d31a[0] >> 3) & 3u) == 1u && (d31a[0] & 0x07u) == 1u);
    assert(d31a[7] == teslaAdditiveChecksumPure(0x31Au, d31a));
    assert(!comfortPatchRestraint31APure(d31a, 8, 0x1Fu));
    uint8_t bad31a[8]; make31A(bad31a, false); bad31a[7] ^= 0x01u;
    assert(!comfortPatchRestraint31APure(bad31a, 8, COMFORT_SEAT_BIT(COMFORT_SEAT_FRONT_PASSENGER)));

    uint8_t f[8]; make3A1(f, true, false, 5, 0xC0u);
    assert(!comfortPatchFrontStatus3A1Pure(f, 8, 0, true));
    assert(comfortPatchFrontStatus3A1Pure(f, 8, COMFORT_SEAT_MASK_ALL, true));
    assert((f[3] & 0x40u) != 0u);                     // driverBuckleStatus = 1
    assert((f[4] & 0x03u) == 0u);                     // driver chime none
    assert(((f[4] >> 2) & 3u) == 0u);                 // passenger chime none
    assert(((f[4] >> 4) & 3u) == 0u);                 // 2RowLeft chime none
    assert(((f[4] >> 6) & 3u) == 2u);                 // SNA kept
    assert((f[5] & 0x03u) == 0u);                     // 2RowRight chime none
    assert((f[6] >> 4) == 6u);                        // counter bumped
    assert(comfortAdditiveSeedPure(f, 7u) == 0xC0u);
    assert(f[7] == checksum3A1(0xC0u, f));
    assert(!comfortPatchFrontStatus3A1Pure(f, 8, COMFORT_SEAT_MASK_ALL, true));

    // 0x2F3 drying echo
    uint8_t h[8]; make2F3AcOn(h);
    const uint8_t tempLeft = h[0], tempRightLow = (uint8_t)(h[1] & 0x1Fu);
    const uint8_t distr = (uint8_t)((h[1] >> 5) & 7u);
    assert(comfortPatchHvacDryPure(h, 5, 2));
    ComfortHvacReqPure req{};
    assert(comfortParseHvacReqPure(h, 5, req));
    assert(req.blower == 2 && req.recirc == 2 && req.acDisable == 1);
    assert(req.power == 1 && req.secondRow == 1 && req.manualDefog == 0 && req.keepClimate == 0);
    assert(req.tempLeftRaw == tempLeft && req.tempRightRaw == tempRightLow && req.distribution == distr);
    assert(!comfortPatchHvacDryPure(h, 5, 2));
    assert(!comfortPatchHvacDryPure(h, 5, 0));

    uint8_t st[8]; make243(st, true, 6);
    ComfortHvacStatusPure stp{};
    assert(comfortParseHvacStatusPure(st, 8, stp) && stp.acRunning && stp.power == 1 && stp.blower == 6);
    st[0] = 0x01;
    assert(!comfortParseHvacStatusPure(st, 8, stp));
  }

  // ── 2. Runtime: belt echo per-seat selection ────────────────
  {
    resetState();
    assert(comfortConfigSave(true, (uint8_t)(COMFORT_SEAT_BIT(COMFORT_SEAT_DRIVER) |
                                             COMFORT_SEAT_BIT(COMFORT_SEAT_REAR_RIGHT)), true, 1));
    uint8_t d3c2[8], d3c3[8], d31a[8], d3a1[8];
    make3C2(d3c2); make3C3(d3c3); make31A(d31a, false); make3A1(d3a1, true, false, 3, 0xC0u);
    comfortService(); // establish epoch
    assert(sent.empty());
    now += 20; freshInputs();
    feed(0x3C2, d3c2, 8, now); feed(0x3C3, d3c3, 7, now);
    feed(0x31A, d31a, 8, now); feed(0x3A1, d3a1, 8, now);
    comfortService();
    // 0x31A is front-passenger-only and that seat is NOT selected -> no 0x31A TX.
    assert(sent.size() == 3);
    bool saw3c2 = false, saw3c3 = false, saw31a = false, saw3a1 = false;
    for (const auto &f : sent) {
      assert(f.bus == P4_BODY);
      if (f.can_id == 0x3C2) {
        saw3c2 = true;
        assert(((f.data[6] >> 0) & 3u) == 2u);   // driver selected -> buckled
        assert(((f.data[6] >> 4) & 3u) == 1u);   // rearLeft NOT selected
        assert(((f.data[7] >> 6) & 3u) == 1u);   // rearCenter NOT selected
      } else if (f.can_id == 0x3C3) {
        saw3c3 = true;
        assert(((f.data[5] >> 0) & 3u) == 1u);   // passenger NOT selected
        assert(((f.data[5] >> 6) & 3u) == 2u);   // rearRight selected
      } else if (f.can_id == 0x31A) {
        saw31a = true;
        assert(((f.data[0] >> 3) & 3u) == 0u);   // passenger NOT selected -> unchanged
      } else if (f.can_id == 0x3A1) {
        saw3a1 = true;
        assert((f.data[3] & 0x40u) != 0u);       // driver buckled
        assert((f.data[4] & 0x03u) == 0u);
        assert((f.data[4] & 0x0Cu) != 0u);       // passenger untouched
        assert((f.data[5] & 0x03u) == 0u);       // rearRight cleared
        assert((f.data[6] >> 4) == 4u);          // counter bumped
        assert(comfortAdditiveSeedPure(f.data, 7u) == 0xC0u);
        assert(f.data[7] == checksum3A1(0xC0u, f.data));
      }
    }
    assert(saw3c2 && saw3c3 && !saw31a && saw3a1);
    httpComfortStats();
    assert(server.body.find("\"seed3A1Valid\":1") != std::string::npos);
    assert(server.body.find("\"seed3A1\":192") != std::string::npos);
    assert(comfortSlots[CS_SW_L].txOk == 1 && comfortSlots[CS_FRONT].txOk == 1);
    // No new RX -> no resend.
    comfortService();
    assert(sent.size() == 3);
    // Own echo is ignored as a template / does not loop.
    const auto last = sent.back();
    const uint32_t rxBefore = comfortSlots[CS_FRONT].rxCount;
    feed((uint16_t)last.can_id, last.data, last.can_dlc, now + 1);
    assert(comfortSlots[CS_FRONT].rxCount == rxBefore + 1);
    assert(comfortSlots[CS_FRONT].txOk == 1);
    // Wrong bus ignored.
    uint8_t body[8]; make3C2(body);
    const uint32_t rx3c2 = comfortSlots[CS_SW_L].rxCount;
    comfortObserve(P4_CHASSIS, 0x3C2, body, 8, now + 2);
    assert(comfortSlots[CS_SW_L].rxCount == rx3c2);

    // Transport gating drops pending frames and sends nothing.
    passive = true;
    now += 20; freshInputs(); feed(0x3C2, d3c2, 8, now);
    comfortService();
    assert(sent.size() == 3);
    passive = false;
    comfortService();
    assert(sent.size() == 3); // stale pending frame never fires later
    // Barrier epoch change resets templates & TX gating.
    canTxBarrierState.epoch = 4; now += 20; freshInputs(); feed(0x3C2, d3c2, 8, now);
    comfortService();
    assert(sent.size() == 3);
    now += 20; freshInputs(); feed(0x3C2, d3c2, 8, now); comfortService();
    assert(sent.size() == 4);
    // Failed send counted, not marked as own echo.
    txSuccess = false; now += 20; freshInputs(); feed(0x3C2, d3c2, 8, now); comfortService();
    assert(sent.size() == 5 && comfortSlots[CS_SW_L].txFail == 1);
    txSuccess = true;
    // Master off or empty mask -> no TX.
    assert(comfortConfigSave(false, 0x1Fu, true, 1));
    now += 20; freshInputs(); feed(0x3C2, d3c2, 8, now); feed(0x3C3, d3c3, 7, now);
    comfortService();
    assert(sent.size() == 5);
  }

  // ── 3. Manual A/C dry + abort paths ─────────────────────────
  {
    resetState();
    assert(comfortConfigSave(false, 0, false, 1));
    uint8_t hv[8]; make2F3Off(hv);
    comfortService();
    // Not parked -> blocked.
    gear118Raw = TESLA_GEAR_D; now += 20; freshInputs(); feed(0x2F3, hv, 5, now);
    comfortRequestDryStart(); comfortService();
    assert(comfortDryPhase == COMFORT_DRY_PHASE_IDLE && comfortDryReason == COMFORT_DRY_REASON_BLOCK_PARK);
    // Parked, template ready -> manual starts even with auto disabled.
    gear118Raw = TESLA_GEAR_P; now += 20; freshInputs(); feed(0x2F3, hv, 5, now);
    comfortRequestDryStart(); comfortService();
    assert(comfortDryPhase == COMFORT_DRY_PHASE_RUNNING && comfortDryManual);
    // Stock 0x2F3 -> one patched echo.
    now += 200; freshInputs(); feed(0x2F3, hv, 5, now); comfortService();
    // One echo for the template frame already pending at start, one for the new stock frame.
    assert(sent.size() == 2);
    for (const auto &f : sent) assert(f.can_id == 0x2F3 && f.bus == P4_BODY && f.can_dlc == 5);
    {
      ComfortHvacReqPure req{};
      assert(comfortParseHvacReqPure(sent.back().data, 5, req));
      assert(req.power == 1 && req.blower == COMFORT_DRY_BLOWER_SEGMENT && req.recirc == 2 && req.acDisable == 1);
      assert(sent.back().data[0] == hv[0]);
    }
    // Door opens -> abort.
    doorOpenBits = 0x01; doorMsVal = now + 10; now += 10;
    comfortService();
    assert(comfortDryPhase == COMFORT_DRY_PHASE_ABORTED && comfortDryReason == COMFORT_DRY_REASON_STOP_DOOR);
    assert(comfortDryAbortCount == 1);
    // Any door aborts (rear right here), not just the driver door.
    doorOpenBits = 0; freshInputs(); feed(0x2F3, hv, 5, now); comfortRequestDryStart(); comfortService();
    assert(comfortDryPhase == COMFORT_DRY_PHASE_RUNNING);
    doorOpenBits = 0x08; doorMsVal = now + 10; now += 10;
    comfortService();
    assert(comfortDryPhase == COMFORT_DRY_PHASE_ABORTED && comfortDryReason == COMFORT_DRY_REASON_STOP_DOOR);
    assert(comfortDryAbortCount == 2);
    // Manual stop.
    doorOpenBits = 0; freshInputs(); feed(0x2F3, hv, 5, now); comfortRequestDryStart(); comfortService();
    assert(comfortDryPhase == COMFORT_DRY_PHASE_RUNNING);
    comfortRequestDryStop(); comfortService();
    assert(comfortDryPhase == COMFORT_DRY_PHASE_ABORTED && comfortDryReason == COMFORT_DRY_REASON_STOP_USER);
    assert(comfortDryAbortCount == 3);
    // Template missing -> blocked.
    now += 10000; freshInputs(); comfortRequestDryStart(); comfortService();
    assert(comfortDryPhase == COMFORT_DRY_PHASE_IDLE && comfortDryReason == COMFORT_DRY_REASON_BLOCK_TEMPLATE);
    // Transport gate blocks manual start.
    feed(0x2F3, hv, 5, now); passive = true; comfortRequestDryStart(); comfortService();
    assert(comfortDryReason == COMFORT_DRY_REASON_BLOCK_TRANSPORT);
    passive = false;
  }

  // ── 4. Auto dry: AC wet -> park/exit/doors closed -> run -> done ──
  {
    resetState();
    assert(comfortConfigSave(false, 0, true, 1));
    uint8_t acOn[8], acOff[8], stOn[8], stOff[8], f3a1[8];
    make2F3AcOn(acOn); make2F3Off(acOff);
    make243(stOn, true, 5); make243(stOff, false, 0);
    make3A1(f3a1, true, true, 1, 0xC0u);
    comfortService();
    now += 60000; freshInputs();   // first-session cooldown starts at epoch reset
    // 35 s of AC running while parked but driver still present, doors closed.
    now += 20; freshInputs(); feed(0x2F3, acOn, 5, now); feed(0x243, stOn, 8, now); feed(0x3A1, f3a1, 8, now); comfortService();
    for (int i = 0; i < 6; ++i) {
      now += 6000; freshInputs();
      feed(0x2F3, acOn, 5, now); feed(0x243, stOn, 8, now); feed(0x3A1, f3a1, 8, now);
      comfortService();
    }
    assert(comfortAcWet && comfortDryPhase == COMFORT_DRY_PHASE_IDLE); // driver still in seat
    // AC turned off; driver opens & closes door, leaves; wait 15 s closed.
    make3A1(f3a1, false, false, 2, 0xC0u);
    doorOpenBits = 0x01; doorMsVal = now; now += 500;
    feed(0x2F3, acOff, 5, now); feed(0x243, stOff, 8, now); feed(0x3A1, f3a1, 8, now); comfortService();
    assert(comfortDryPhase == COMFORT_DRY_PHASE_IDLE);
    doorOpenBits = 0; doorMsVal = now;
    bool started = false;
    for (int i = 0; i < 5 && !started; ++i) {
      now += 4000; freshInputs();
      feed(0x2F3, acOff, 5, now); feed(0x243, stOff, 8, now); feed(0x3A1, f3a1, 8, now);
      comfortService();
      if (comfortDryPhase == COMFORT_DRY_PHASE_RUNNING) started = true;
    }
    assert(started && !comfortDryManual);
    // Feed stock 0x2F3 every 5 s; session finishes after 60 s.
    const size_t before = sent.size();
    for (int i = 0; i < 14 && comfortDryPhase == COMFORT_DRY_PHASE_RUNNING; ++i) {
      now += 5000; freshInputs();
      feed(0x2F3, acOff, 5, now); feed(0x243, stOff, 8, now); feed(0x3A1, f3a1, 8, now);
      comfortService();
    }
    assert(comfortDryPhase == COMFORT_DRY_PHASE_DONE && comfortDryReason == COMFORT_DRY_REASON_DONE);
    assert(comfortDryDoneCount == 1);
    assert(sent.size() > before);
    for (size_t i = before; i < sent.size(); ++i) {
      assert(sent[i].can_id == 0x2F3);
      ComfortHvacReqPure req{};
      assert(comfortParseHvacReqPure(sent[i].data, 5, req));
      assert(req.power == 1 && req.recirc == 2 && req.acDisable == 1);
    }
    assert(!comfortAcWet);
    // No immediate auto-retrigger.
    now += 5000; freshInputs();
    feed(0x2F3, acOff, 5, now); feed(0x243, stOff, 8, now); feed(0x3A1, f3a1, 8, now);
    comfortService();
    assert(comfortDryPhase == COMFORT_DRY_PHASE_DONE);
  }

  // ── 5. NVS persistence & HTTP API validation ────────────────
  {
    resetState();
    assert(comfortConfigSave(true, 0x0Au, true, 10));
    comfortBeltEnabled = false; comfortBeltMask = 0; comfortAcDryEnabled = false; comfortAcDryMinutes = 5;
    comfortConfigLoad();
    assert(comfortBeltEnabled && comfortBeltMask == 0x0Au && comfortAcDryEnabled && comfortAcDryMinutes == 10);
    writeOk = false;
    assert(!comfortConfigSave(false, 0, false, 5));
    assert(comfortBeltEnabled && comfortBeltMask == 0x0Au);
    writeOk = true;

    server.args = {{"beltMask", "32"}}; httpComfortUpdate(); assert(server.status == 400);
    server.args = {{"beltMask", "abc"}}; httpComfortUpdate(); assert(server.status == 400);
    server.args = {{"acDryMinutes", "0"}}; httpComfortUpdate(); assert(server.status == 400);
    server.args = {{"acDryMinutes", "16"}}; httpComfortUpdate(); assert(server.status == 400);
    server.args = {{"beltEnabled", "2"}}; httpComfortUpdate(); assert(server.status == 400);
    server.args.clear(); httpComfortUpdate(); assert(server.status == 400);
    server.args = {{"beltMask", "5"}}; httpComfortUpdate(); assert(server.status == 200 && comfortBeltMask == 5);
    server.args = {{"acDryNow", "1"}}; httpComfortUpdate(); assert(server.status == 200);
    assert(comfortDryStartReq);
    server.args = {{"acDryNow", "0"}}; httpComfortUpdate(); assert(server.status == 200 && comfortDryStopReq);
    bodyTxCapable = false;
    server.args = {{"beltMask", "31"}}; httpComfortUpdate(); assert(server.status == 409 && comfortBeltMask == 5);
    httpComfortStats(); assert(server.status == 200 && server.body.find("comfort") == std::string::npos);
    assert(server.body.find("\"bodyTxSupported\":0") != std::string::npos);
    assert(server.body.find("\"beltMask\":5") != std::string::npos);
  }
  return 0;
}
