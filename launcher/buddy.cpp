#include "buddy.h"
#include "ble_core.h"

#include <Arduino.h>
#include <M5Unified.h>
#include <NimBLEDevice.h>
#include <ArduinoJson.h>
#include <string.h>
#include <time.h>

namespace buddy {

namespace {

// Nordic UART Service - the de-facto serial-over-BLE standard, and what the
// Claude desktop apps expect.
const NimBLEUUID SVC_NUS("6e400001-b5a3-f393-e0a9-e50e24dcca9e");
const NimBLEUUID CHR_RX ("6e400002-b5a3-f393-e0a9-e50e24dcca9e");  // desktop -> us
const NimBLEUUID CHR_TX ("6e400003-b5a3-f393-e0a9-e50e24dcca9e");  // us -> desktop

constexpr uint32_t STALE_MS = 30000;   // protocol says treat as dead after ~30 s
// NOTE: not LINE_MAX - that is a POSIX macro from <limits.h> and collides.
// Turn events can reach 4 KB; we parse the small lines and drop oversized ones.
constexpr size_t   RX_LINE_MAX = 2048;

NimBLEService*        g_svc  = nullptr;
NimBLECharacteristic* g_tx   = nullptr;
NimBLECharacteristic* g_rx   = nullptr;

bool          g_running   = false;
volatile bool g_connected = false;

Snapshot g_snap;
uint32_t g_lastSnapshot = 0;

char g_promptId[40]   = "";
char g_promptTool[32] = "";
char g_promptHint[96] = "";
volatile bool g_hasPrompt   = false;
volatile bool g_newPromptEv = false;

char g_ownerName[32]  = "";
char g_deviceLabel[32] = "";

// Counters reported back in the status ack.
uint32_t g_apprCount = 0;
uint32_t g_denyCount = 0;

// Reassembly buffer. Notifications and writes fragment at the MTU boundary, so
// bytes are accumulated until a newline before anything is parsed.
String g_rxLine;

void sendLine(const String& s) {
  if (!g_tx || !g_connected) return;
  String out = s;
  out += '\n';
  g_tx->setValue((uint8_t*)out.c_str(), out.length());
  g_tx->notify();
}

void sendAck(const char* cmd, bool ok, long n = 0) {
  JsonDocument doc;
  doc["ack"] = cmd;
  doc["ok"]  = ok;
  doc["n"]   = n;
  String out;
  serializeJson(doc, out);
  sendLine(out);
}

void sendStatusAck() {
  JsonDocument doc;
  doc["ack"] = "status";
  doc["ok"]  = true;
  JsonObject data = doc["data"].to<JsonObject>();
  data["name"] = g_deviceLabel[0] ? g_deviceLabel : blecore::name();

  // Honest reporting: this is whether the link is actually encrypted, not
  // whether we wish it were. See the security note in ble.md.
  data["sec"] = false;

  JsonObject bat = data["bat"].to<JsonObject>();
  bat["pct"] = M5.Power.getBatteryLevel();
  bat["mV"]  = M5.Power.getBatteryVoltage();

  // USB presence from the VBUS rail, NOT from isCharging(). isCharging() reads
  // a PMIC GPIO with no filtering and flickers 1/0/0 at the top of the charge
  // curve (measured - see power-management.md), which would make the desktop's
  // stats panel strobe. VBUS is a voltage and does not bounce.
  bat["usb"] = (M5.Power.getVBUSVoltage() > 4000);

  // bat.mA is deliberately omitted: getBatteryCurrent() has no case for the
  // M5PM1 in M5Unified 0.2.19, so it returns 0. The protocol says negative mA
  // means charging, so a hard 0 would read as "not charging" rather than
  // "unknown". The spec allows omitting fields you do not have; omit it.

  JsonObject sys = data["sys"].to<JsonObject>();
  sys["up"]   = (uint32_t)(millis() / 1000);
  sys["heap"] = (uint32_t)ESP.getFreeHeap();

  JsonObject stats = data["stats"].to<JsonObject>();
  stats["appr"] = g_apprCount;
  stats["deny"] = g_denyCount;

  String out;
  serializeJson(doc, out);
  sendLine(out);
}

// The desktop sends epoch seconds plus a timezone offset on connect. Free,
// authoritative time with no Wi-Fi involved - so this doubles as a clock sync.
void applyTimeSync(JsonArrayConst arr) {
  if (arr.size() < 1) return;
  const time_t epoch = (time_t)arr[0].as<long long>();
  if (epoch < 1600000000) return;   // sanity: anything before Sept 2020 is junk

  struct tm utc;
  gmtime_r(&epoch, &utc);
  M5.Rtc.setDateTime(&utc);         // the RTC holds UTC; see wireless.md

  struct timeval tv = { .tv_sec = epoch, .tv_usec = 0 };
  settimeofday(&tv, nullptr);
}

void handleLine(const String& line) {
  if (line.length() < 2) return;
  Serial.printf("buddy rx: %.120s\n", line.c_str());

  JsonDocument doc;
  if (deserializeJson(doc, line)) return;   // malformed or oversized: ignore

  // --- One-shot on connect: time sync ---
  if (doc["time"].is<JsonArrayConst>()) {
    applyTimeSync(doc["time"].as<JsonArrayConst>());
  }

  // --- Commands, each of which owes an ack ---
  if (doc["cmd"].is<const char*>()) {
    const char* cmd = doc["cmd"];

    if (!strcmp(cmd, "status")) {
      sendStatusAck();
      return;
    }
    if (!strcmp(cmd, "name")) {
      snprintf(g_deviceLabel, sizeof(g_deviceLabel), "%s",
               doc["name"] | "");
      sendAck("name", true);
      return;
    }
    if (!strcmp(cmd, "owner")) {
      snprintf(g_ownerName, sizeof(g_ownerName), "%s", doc["name"] | "");
      sendAck("owner", true);
      return;
    }
    if (!strcmp(cmd, "unpair")) {
      NimBLEDevice::deleteAllBonds();
      sendAck("unpair", true);
      return;
    }
    // Folder push is declined by simply NOT acking char_begin - the protocol
    // says the desktop times out and reports failure, which is what we want.
    // There is nothing on this device worth streaming GIFs into.
    return;
  }

  // --- Turn events: one-shot, not state. Ignored for now. ---
  if (doc["evt"].is<const char*>()) return;

  // --- Heartbeat snapshot ---
  g_snap.total       = doc["total"]        | 0;
  g_snap.running     = doc["running"]      | 0;
  g_snap.waiting     = doc["waiting"]      | 0;
  g_snap.tokens      = doc["tokens"]       | 0L;
  g_snap.tokensToday = doc["tokens_today"] | 0L;
  snprintf(g_snap.msg, sizeof(g_snap.msg), "%s", doc["msg"] | "");
  g_lastSnapshot = millis();

  // Transcript feed. Only replaced when the key is PRESENT: a keepalive that
  // omits it should leave the last known lines on screen rather than blank the
  // page every 10 s.
  if (doc["entries"].is<JsonArrayConst>()) {
    int n = 0;
    for (JsonVariantConst v : doc["entries"].as<JsonArrayConst>()) {
      if (n >= FEED_MAX) break;
      const char* s = v.as<const char*>();
      if (!s || !*s) continue;
      snprintf(g_snap.feed[n], FEED_CHARS, "%s", s);
      n++;
    }
    g_snap.feedN = n;
  }

  // Rate limits. Only the CLI bridge sends these; a desktop snapshot simply
  // omits the key, which leaves the last known values in place rather than
  // wiping them to "unknown" every heartbeat.
  if (doc["limits"].is<JsonObjectConst>()) {
    JsonObjectConst L = doc["limits"];
    g_snap.h5Pct     = L["h5_pct"] | -1;
    g_snap.d7Pct     = L["d7_pct"] | -1;
    g_snap.h5In      = L["h5_in"]  | -1L;
    g_snap.d7In      = L["d7_in"]  | -1L;
    g_snap.limitsAge = L["age"]    | -1L;
    g_snap.limitsAt  = millis();
  }

  // `prompt` is present only while a permission decision is needed.
  if (doc["prompt"].is<JsonObjectConst>()) {
    JsonObjectConst p = doc["prompt"];
    const char* id = p["id"] | "";
    const bool isNew = (strcmp(id, g_promptId) != 0);
    snprintf(g_promptId,   sizeof(g_promptId),   "%s", id);
    snprintf(g_promptTool, sizeof(g_promptTool), "%s", p["tool"] | "");
    snprintf(g_promptHint, sizeof(g_promptHint), "%s", p["hint"] | "");
    g_hasPrompt = true;
    if (isNew) g_newPromptEv = true;
  } else {
    // The prompt vanishing means it was answered elsewhere - on the desktop,
    // or it timed out. Drop it rather than leaving a stale question on screen.
    g_hasPrompt = false;
    g_promptId[0] = '\0';
  }
}

class RxCB : public NimBLECharacteristicCallbacks {
  void onWrite(NimBLECharacteristic* c, NimBLEConnInfo&) override {
    const std::string v = c->getValue();
    for (char ch : v) {
      if (ch == '\n') {
        handleLine(g_rxLine);
        g_rxLine = "";
      } else if (ch != '\r') {
        if (g_rxLine.length() < RX_LINE_MAX) g_rxLine += ch;
        else g_rxLine = "";      // oversized line: discard rather than truncate
      }
    }
  }
};

// Connection state comes from blecore rather than our own server callbacks:
// the server has ONE callbacks slot and setCallbacks() replaces it, so owning
// it here silently disabled the HID keyboard's. See ble_core.h.
void onConnChange(bool connected) {
  g_connected = connected;
  if (connected) {
    g_rxLine = "";
    Serial.println("buddy: host connected");
  } else {
    g_hasPrompt = false;
  }
}

RxCB g_rxCB;

void sendDecision(const char* decision) {
  if (!g_hasPrompt) return;
  JsonDocument doc;
  doc["cmd"]      = "permission";
  doc["id"]       = g_promptId;
  doc["decision"] = decision;
  String out;
  serializeJson(doc, out);
  sendLine(out);
  g_hasPrompt = false;
  g_promptId[0] = '\0';
}

}  // namespace

// Runs inside blecore::acquire(), BEFORE the server starts. Building this
// service lazily on first app open was the cause of intermittent host-side
// "Characteristic 6e400003-... was not found!" - NimBLE will not register a
// service added after NimBLEServer::start(), and which app opened first
// decided whether it worked.
void buildGatt(void* serverPtr) {
  NimBLEServer* server = (NimBLEServer*)serverPtr;
  g_svc = server->createService(SVC_NUS);
  g_rx = g_svc->createCharacteristic(
      CHR_RX, NIMBLE_PROPERTY::WRITE | NIMBLE_PROPERTY::WRITE_NR);
  g_rx->setCallbacks(&g_rxCB);
  g_tx = g_svc->createCharacteristic(CHR_TX, NIMBLE_PROPERTY::NOTIFY);
  g_svc->start();
}

void registerGatt() {
  blecore::registerGatt(buildGatt);
  blecore::registerConn(onConnChange);
}

void begin() {
  if (g_running) return;
  blecore::acquire();   // builds the GATT database if this is the first user

  // A central may ALREADY be attached. The stack outlives this app whenever
  // another BLE user is holding it up, so starting does not imply starting from
  // disconnected - and no onConnect will ever fire to correct it, because the
  // connection already happened. Seed from the live link count instead, or the
  // screen sits on ADVERTISING while a host is plainly connected.
  g_connected = blecore::connCount() > 0;

  Serial.printf("buddy: advertising as '%s'%s\n", blecore::name(),
                g_connected ? " (a central is already attached)" : "");
  g_running = true;
  blecore::advertiseNus(true);
}

void end() {
  if (!g_running) return;
  g_running   = false;
  blecore::advertiseNus(false);
  g_connected = false;
  g_hasPrompt = false;
  blecore::release();

  // Forget the characteristics ONLY if the stack actually went down, because
  // that is the only case where the next acquire() rebuilds them. If another
  // BLE user is still holding it up, acquire() returns early without running
  // any builder - so nulling these unconditionally left the buddy permanently
  // mute after an off/on cycle, with no way back short of a reboot.
  if (!blecore::up()) {
    g_tx  = nullptr;
    g_rx  = nullptr;
    g_svc = nullptr;
  }
}

bool isRunning()   { return g_running; }
bool isConnected() { return g_connected; }

const Snapshot& snapshot() { return g_snap; }
uint32_t lastSnapshotMs()  { return g_lastSnapshot; }
bool isStale() {
  return g_lastSnapshot == 0 || (millis() - g_lastSnapshot) > STALE_MS;
}

bool        hasPrompt()  { return g_hasPrompt; }
const char* promptTool() { return g_promptTool; }
const char* promptHint() { return g_promptHint; }

void allowOnce() { g_apprCount++; sendDecision("once"); }
void deny()      { g_denyCount++; sendDecision("deny"); }

bool takeNewPromptEvent() {
  if (!g_newPromptEv) return false;
  g_newPromptEv = false;
  return true;
}

void service() {
  // Nothing periodic is required: the desktop drives the conversation. Staleness
  // is derived on read rather than polled.
}

}  // namespace buddy
