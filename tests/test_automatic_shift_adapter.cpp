#include <cassert>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <map>
#include <string>
#include <vector>

#define P4_GEAR_SHIFT_HOST_TEST 1

// Minimal ESP32 / Arduino / FreeRTOS host stubs for adapter testing
using SemaphoreHandle_t = void*;
using TickType_t = uint32_t;
using BaseType_t = int32_t;
using esp_err_t = int32_t;
using portMUX_TYPE = int;
#define ESP_OK 0
#define ESP_FAIL -1
#define pdTRUE 1
#define pdPASS 1
#define pdMS_TO_TICKS(ms) (ms)
#define portMUX_INITIALIZER_UNLOCKED 0
#define portENTER_CRITICAL(x) ((void)(x))
#define portEXIT_CRITICAL(x) ((void)(x))
#define vTaskDelayUntil(p, t) ((void)(p), (void)(t))
inline uint32_t xTaskGetTickCount() { return 0; }
inline BaseType_t xSemaphoreTake(SemaphoreHandle_t, TickType_t) { return pdTRUE; }
inline void xSemaphoreGive(SemaphoreHandle_t) {}

enum P4CanBus : uint8_t { P4_BODY = 0, P4_CHASSIS = 1, P4_PARTY = 2, P4_CAN_COUNT = 3 };
struct CanFrame {
  uint8_t bus = 0;
  uint32_t can_id = 0;
  uint8_t can_dlc = 0;
  uint8_t data[8]{};
};

class String {
 public:
  String() = default;
  String(const char* s) : s_(s ? s : "") {}
  void reserve(size_t n) { s_.reserve(n); }
  size_t length() const { return s_.size(); }
  const char* c_str() const { return s_.c_str(); }
  char operator[](size_t i) const { return s_[i]; }
  String& operator+=(const char* s) { s_ += (s ? s : ""); return *this; }
  String& operator+=(char c) { s_ += c; return *this; }
  String& operator+=(unsigned long v) { s_ += std::to_string(v); return *this; }
  String& operator+=(long v) { s_ += std::to_string(v); return *this; }
  bool operator==(const char* o) const { return s_ == (o ? o : ""); }
  long toInt() const { return std::atol(s_.c_str()); }
  std::string s_;
};

struct JsonWriterArduino {
  std::string& out_;
  bool first_ = true;
  explicit JsonWriterArduino(String& o) : out_(o.s_) { out_ += '{'; }
  void prefix(const char* k) {
    if (!first_) out_ += ',';
    first_ = false;
    out_ += '"'; out_ += k; out_ += "\":";
  }
  void boolean(const char* k, bool v) { prefix(k); out_ += v ? "true" : "false"; }
  void u32(const char* k, uint32_t v) { prefix(k); out_ += std::to_string(v); }
  void i32(const char* k, int32_t v) { prefix(k); out_ += std::to_string(v); }
  void string(const char* k, const char* v) {
    prefix(k); out_ += '"'; out_ += (v ? v : ""); out_ += '"';
  }
  void finish() { out_ += '}'; }
};

struct MockStore {
  std::map<std::string, std::vector<uint8_t>> blobs;
  bool forceFailWrite = false;
};
static MockStore gMockNvs;

struct Preferences {
  std::string ns;
  bool begin(const char* name, bool) { ns = name ? name : ""; return true; }
  size_t putBytes(const char* key, const void* data, size_t len) {
    if (gMockNvs.forceFailWrite) return 0;
    const auto* b = static_cast<const uint8_t*>(data);
    gMockNvs.blobs[ns + "/" + key] = std::vector<uint8_t>(b, b + len);
    return len;
  }
  void end() {}
};

struct CheckedPreferences {
  std::string ns;
  bool begin(const char* name, bool) { ns = name ? name : ""; return true; }
  bool ok() const { return true; }
  size_t getBytesLength(const char* key) {
    auto it = gMockNvs.blobs.find(ns + "/" + key);
    return it == gMockNvs.blobs.end() ? 0 : it->second.size();
  }
  size_t getBytes(const char* key, void* out, size_t cap) {
    auto it = gMockNvs.blobs.find(ns + "/" + key);
    if (it == gMockNvs.blobs.end() || it->second.size() > cap) return 0;
    std::memcpy(out, it->second.data(), it->second.size());
    return it->second.size();
  }
  void end() {}
};

static uint32_t gMockMillis = 1000;
inline unsigned long millis() { return gMockMillis; }

struct MockServer {
  std::map<std::string, std::string> args;
  int lastCode = 0;
  std::string lastBody;
  bool hasArg(const char* k) const { return args.count(k) > 0; }
  String arg(const char* k) const {
    auto it = args.find(k);
    return it == args.end() ? String("") : String(it->second.c_str());
  }
  void sendHeader(const char*, const char*) {}
  void send(int code, const char*, const String& body) {
    lastCode = code;
    lastBody = body.s_;
  }
};
static MockServer server;

static bool httpBoolArg(const char* name, bool& out) {
  if (!server.hasArg(name)) return false;
  const std::string v = server.arg(name).s_;
  if (v == "1" || v == "true" || v == "on") { out = true; return true; }
  if (v == "0" || v == "false" || v == "off") { out = false; return true; }
  return false;
}

static int gBarrierDummy = 1;
SemaphoreHandle_t canTxBarrierMutex = &gBarrierDummy;
volatile bool canSubsystemBusy = false;
volatile bool canTxAdministrativeHold = false;
static bool gUsbPassive = false, gUsbHeld = false, gIsYl = false, gAllRun = true;
bool canUsbPassive() { return gUsbPassive; }
bool canUsbTxHeld() { return gUsbHeld; }
bool activeProfileIsYl() { return gIsYl; }
bool activeCanAIsBody() { return !gIsYl; }
bool activeCanBIsChassis() { return !gIsYl; }
volatile bool vehicleProfileSetupMode = false;
volatile bool vehicleProfileNvsError = false;
volatile bool p4CanOnline[P4_CAN_COUNT] = {true, true, true};
bool p4CanAllRunning() { return gAllRun; }
void restartP4CanSafely() {}

static std::vector<CanFrame> gSentFrames;
esp_err_t p4CanSendFrame(const CanFrame* in) {
  if (!in) return ESP_FAIL;
  gSentFrames.push_back(*in);
  return ESP_OK;
}

#include "../automatic_shift/gear_shift_runtime.h"
#include "../automatic_shift/gear_hint_display_runtime.h"
#include "../automatic_shift/gear_shift_web.h"

int main() {
  gearShiftConfigLoad();

  // Check web update: smooth preset + enable
  server.args.clear();
  server.args["gearAutomationEnabled"] = "1";
  server.args["gearParkSteeringEnabled"] = "1";
  server.args["preset"] = "smooth";
  httpGearShiftConfig();
  assert(server.lastCode == 200);
  assert(server.lastBody.find("\"gearAutomationEnabled\":true") != std::string::npos);
  assert(server.lastBody.find("\"gearCooldownMs\":1000") != std::string::npos);
  assert(server.lastBody.find("\"gearParkSteeringThresholdDeciDeg\":300") != std::string::npos);

  // Check YL bus mapping: 0x118/0x257/0x145/0x30A arrive on P4_PARTY(2), 0x678 on P4_BODY(0)
  gIsYl = true;
  uint8_t d678[7]{};
  for (uint8_t i = 0; i < 5; ++i) {
    d678[1] = i;
    uint16_t s = 0x7E;
    for (int k = 1; k <= 6; ++k) s += d678[k];
    d678[0] = static_cast<uint8_t>(s);
    gearHintDisplayObserveRaw(P4_BODY, 0x678, 7, false, false, d678);
    gMockMillis += 10;
  }
  uint8_t d118[8]{}; d118[2] = (1 << 5);  // Park
  gearHintDisplayObserveRaw(P4_PARTY, 0x118, 8, false, false, d118);

  server.args.clear();
  httpGearShiftStatus();
  assert(server.lastCode == 200);
  assert(server.lastBody.find("\"isYl\":true") != std::string::npos);
  assert(server.lastBody.find("\"topologySupported\":true") != std::string::npos);
  assert(server.lastBody.find("\"currentGearText\":\"P\"") != std::string::npos);

  // Check validation rejection (out of range speed)
  server.args.clear();
  server.args["gearAutoShiftMaxSpeedKph"] = "12";
  httpGearShiftConfig();
  assert(server.lastCode == 400);

  std::cout << "PASS: test_automatic_shift_adapter\n";
  return 0;
}
