#include "gopro.h"

#include <NimBLEDevice.h>

namespace gopro {

namespace {

// --- Protocol constants ----------------------------------------------------
// Source: gopro/OpenGoPro, demos/python/.../models/constants/uuids.py and
// .../constants.py. Not from memory, not from a blog post.

const NimBLEUUID SVC_CONTROL_QUERY("0000fea6-0000-1000-8000-00805f9b34fb");
const NimBLEUUID CHR_COMMAND     ("b5f90072-aa8d-11e3-9046-0002a5d5c51b");
const NimBLEUUID CHR_COMMAND_RESP("b5f90073-aa8d-11e3-9046-0002a5d5c51b");
const NimBLEUUID CHR_SETTINGS    ("b5f90074-aa8d-11e3-9046-0002a5d5c51b");

// TLV framing: [payload length][command id][param length][param...]
constexpr uint8_t CMD_SET_SHUTTER = 0x01;
constexpr uint8_t CMD_SLEEP       = 0x05;
constexpr uint8_t CMD_TAG_HILIGHT = 0x18;

const uint8_t TLV_HILIGHT[]     = { 0x01, CMD_TAG_HILIGHT };
const uint8_t TLV_SHUTTER_ON[]  = { 0x03, CMD_SET_SHUTTER, 0x01, 0x01 };
const uint8_t TLV_SHUTTER_OFF[] = { 0x03, CMD_SET_SHUTTER, 0x01, 0x00 };
const uint8_t TLV_SLEEP[]       = { 0x01, CMD_SLEEP };

// Keep-alive is a write of setting 91 (LED) = 66. That is genuinely how Open
// GoPro defines it - it is not a real LED change, it is the documented ping.
constexpr uint8_t SETTING_LED = 91;   // 0x5B
const uint8_t TLV_KEEPALIVE[] = { 0x03, SETTING_LED, 0x01, 66 };
constexpr uint32_t KEEPALIVE_INTERVAL_MS = 3000;

constexpr uint32_t SCAN_SECONDS = 8;

// --- State -----------------------------------------------------------------

volatile State g_state = OFF;
char           g_peer[32]  = "";
char           g_error[48] = "";
bool           g_stackUp   = false;
volatile bool  g_taskBusy  = false;

NimBLEClient*               g_client   = nullptr;
NimBLERemoteCharacteristic* g_chrCmd   = nullptr;
NimBLERemoteCharacteristic* g_chrSet   = nullptr;

uint32_t g_lastKeepAlive = 0;

// Auto-reconnect. Enabled only after a link has succeeded once, and cleared by
// an explicit disconnect - otherwise "disconnect" would immediately undo itself.
volatile bool g_autoReconnect = false;
volatile bool g_linkLost      = false;
uint32_t      g_lastAttempt   = 0;
constexpr uint32_t RECONNECT_INTERVAL_MS = 20000;

// Remembering the camera's address lets a reconnect skip the scan entirely:
// a direct connect is a second or two instead of eight, and does not spend the
// battery listening on all three advertising channels.
bool          g_havePeerAddr = false;
NimBLEAddress g_peerAddr;

void setError(const char* msg) {
  snprintf(g_error, sizeof(g_error), "%s", msg);
}

// --- Callbacks -------------------------------------------------------------

class ClientCB : public NimBLEClientCallbacks {
  void onDisconnect(NimBLEClient*, int reason) override {
    g_chrCmd = nullptr;
    g_chrSet = nullptr;
    if (g_state == READY) {
      snprintf(g_error, sizeof(g_error), "link dropped (%d)", reason);
      g_state = IDLE;
      g_linkLost = true;   // consumed once by the launcher, becomes an alert buzz
    }
  }

  // "Just works" pairing: the camera has no keypad for us to type into and we
  // have no display it can read, so no MITM protection is negotiated.
  void onPassKeyEntry(NimBLEConnInfo&) override {}
  void onConfirmPasskey(NimBLEConnInfo& connInfo, uint32_t) override {
    NimBLEDevice::injectConfirmPasskey(connInfo, true);
  }
  void onAuthenticationComplete(NimBLEConnInfo& connInfo) override {
    if (!connInfo.isEncrypted()) {
      setError("not encrypted - cmds will be ignored");
    }
  }
};

ClientCB g_clientCB;

void onNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
  // Command responses are TLV: [len][cmd id][status]. Status 0 == success.
  if (len >= 3 && data[2] != 0) {
    snprintf(g_error, sizeof(g_error), "cmd 0x%02X status %u", data[1], data[2]);
  }
}

// --- Connection worker -----------------------------------------------------
// Scanning blocks for seconds at a time, so it runs off the UI task. Without
// this the haptics and screen would freeze during every connect attempt.

// Fast path: reconnect to a camera we have already bonded with, by address,
// without scanning. Returns false to fall through to a full scan.
bool reconnectDirect() {
  if (!g_havePeerAddr) return false;
  g_state = CONNECTING;
  if (!g_client) {
    g_client = NimBLEDevice::createClient();
    g_client->setClientCallbacks(&g_clientCB, false);
  }
  g_client->setConnectTimeout(6000);
  return g_client->connect(g_peerAddr);
}

// Shared tail: secure the link and resolve characteristics. Used by both the
// direct reconnect and the full scan path, so the security step cannot be
// accidentally skipped on one of them.
bool secureAndDiscover() {
  g_state = SECURING;
  if (!g_client->secureConnection()) {
    setError("pairing failed - forget bonds and retry");
    g_client->disconnect();
    return false;
  }

  NimBLERemoteService* svc = g_client->getService(SVC_CONTROL_QUERY);
  if (!svc) {
    setError("no FEA6 service");
    g_client->disconnect();
    return false;
  }

  g_chrCmd = svc->getCharacteristic(CHR_COMMAND);
  g_chrSet = svc->getCharacteristic(CHR_SETTINGS);
  NimBLERemoteCharacteristic* resp = svc->getCharacteristic(CHR_COMMAND_RESP);

  if (!g_chrCmd) {
    setError("no command characteristic");
    g_client->disconnect();
    return false;
  }
  if (resp) resp->subscribe(true, onNotify);

  g_havePeerAddr = true;
  g_peerAddr = g_client->getPeerAddress();
  g_lastKeepAlive = millis();
  g_autoReconnect = true;
  g_state = READY;
  return true;
}

void connectTask(void*) {
  g_taskBusy = true;
  g_error[0] = '\0';

  // Try the cheap path first.
  if (reconnectDirect() && secureAndDiscover()) {
    g_taskBusy = false;
    vTaskDelete(nullptr);
    return;
  }

  g_peer[0] = '\0';
  g_state = SCANNING;
  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setActiveScan(true);
  scan->setInterval(100);
  scan->setWindow(99);
  NimBLEScanResults results = scan->getResults(SCAN_SECONDS * 1000, false);

  const NimBLEAdvertisedDevice* target = nullptr;
  for (int i = 0; i < results.getCount(); i++) {
    const NimBLEAdvertisedDevice* d = results.getDevice(i);
    // GoPro advertises the FEA6 control service. Fall back to the name, since
    // some models only put the service UUID in the scan response.
    if (d->isAdvertisingService(SVC_CONTROL_QUERY) ||
        d->getName().rfind("GoPro", 0) == 0) {
      target = d;
      break;
    }
  }

  if (!target) {
    setError("no GoPro found - is it in pairing mode?");
    g_state = FAILED;
    scan->clearResults();
    g_taskBusy = false;
    vTaskDelete(nullptr);
    return;
  }

  snprintf(g_peer, sizeof(g_peer), "%s", target->getName().c_str());
  if (g_peer[0] == '\0') {
    snprintf(g_peer, sizeof(g_peer), "%s", target->getAddress().toString().c_str());
  }

  g_state = CONNECTING;
  if (!g_client) {
    g_client = NimBLEDevice::createClient();
    g_client->setClientCallbacks(&g_clientCB, false);
  }
  g_client->setConnectTimeout(10000);

  if (!g_client->connect(target)) {
    setError("connect failed");
    g_state = FAILED;
    scan->clearResults();
    g_taskBusy = false;
    vTaskDelete(nullptr);
    return;
  }
  scan->clearResults();

  // THE step that cannot be skipped. Without an encrypted link the camera
  // accepts writes and ignores them.
  if (!secureAndDiscover()) g_state = FAILED;

  g_taskBusy = false;
  vTaskDelete(nullptr);
}

bool write(NimBLERemoteCharacteristic* chr, const uint8_t* tlv, size_t len) {
  if (g_state != READY || !chr) return false;
  return chr->writeValue(tlv, len, true);
}

}  // namespace

// --- Public API ------------------------------------------------------------

void begin() {
  if (g_stackUp) return;
  NimBLEDevice::init("M5StopWatch");
  NimBLEDevice::setPower(3);   // dBm

  // Bonding ON, MITM off, secure connections on. This is the whole ballgame.
  NimBLEDevice::setSecurityAuth(true, false, true);
  NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);

  g_stackUp = true;
  g_state = IDLE;
  g_error[0] = '\0';
}

void end() {
  if (!g_stackUp) return;
  if (g_client && g_client->isConnected()) g_client->disconnect();
  // Do not tear the stack down while the worker is mid-connect.
  if (!g_taskBusy) {
    NimBLEDevice::deinit(true);
    g_client = nullptr;
    g_chrCmd = nullptr;
    g_chrSet = nullptr;
    g_stackUp = false;
    g_state = OFF;
  }
}

void connect() {
  if (!g_stackUp || g_taskBusy) return;
  if (g_state == READY) return;
  xTaskCreate(connectTask, "gopro", 6144, nullptr, 4, nullptr);
}

void disconnect() {
  // An explicit disconnect must stick. Without clearing this, service() would
  // reconnect within seconds and the button would appear not to work.
  g_autoReconnect = false;
  g_linkLost = false;
  if (g_client && g_client->isConnected()) g_client->disconnect();
  g_state = g_stackUp ? IDLE : OFF;
}

void forgetBonds() {
  disconnect();
  g_havePeerAddr = false;
  NimBLEDevice::deleteAllBonds();
  setError("bonds cleared");
}

bool autoReconnectEnabled() { return g_autoReconnect; }

bool takeLinkLostEvent() {
  if (!g_linkLost) return false;
  g_linkLost = false;
  return true;
}

State state() { return g_state; }
bool  isReady() { return g_state == READY; }
const char* peerName()  { return g_peer; }
const char* lastError() { return g_error; }

const char* stateText() {
  switch (g_state) {
    case OFF:        return "OFF";
    case IDLE:       return "READY TO PAIR";
    case SCANNING:   return "SCANNING";
    case CONNECTING: return "CONNECTING";
    case SECURING:   return "PAIRING";
    case READY:      return "CONNECTED";
    case FAILED:     return "FAILED";
  }
  return "?";
}

bool hilight()          { return write(g_chrCmd, TLV_HILIGHT, sizeof(TLV_HILIGHT)); }
bool sleep()            { return write(g_chrCmd, TLV_SLEEP, sizeof(TLV_SLEEP)); }
bool shutter(bool on)   {
  return on ? write(g_chrCmd, TLV_SHUTTER_ON,  sizeof(TLV_SHUTTER_ON))
            : write(g_chrCmd, TLV_SHUTTER_OFF, sizeof(TLV_SHUTTER_OFF));
}

void service() {
  if (!g_stackUp || g_taskBusy) return;

  if (g_state == READY) {
    if (millis() - g_lastKeepAlive < KEEPALIVE_INTERVAL_MS) return;
    g_lastKeepAlive = millis();
    write(g_chrSet, TLV_KEEPALIVE, sizeof(TLV_KEEPALIVE));
    return;
  }

  // Camera asleep, out of range, or the link glitched: keep trying, quietly.
  // Counting must never wait on BLE, so this is entirely in the background.
  if (!g_autoReconnect) return;
  if (g_state != IDLE && g_state != FAILED) return;
  if (millis() - g_lastAttempt < RECONNECT_INTERVAL_MS) return;
  g_lastAttempt = millis();
  xTaskCreate(connectTask, "gopro", 6144, nullptr, 4, nullptr);
}

}  // namespace gopro
