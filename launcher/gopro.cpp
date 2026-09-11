#include "gopro.h"

#include "ble_core.h"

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
const NimBLEUUID CHR_QUERY       ("b5f90076-aa8d-11e3-9046-0002a5d5c51b");
const NimBLEUUID CHR_QUERY_RESP  ("b5f90077-aa8d-11e3-9046-0002a5d5c51b");

// TLV framing: [payload length][command id][param length][param...]
constexpr uint8_t CMD_SET_SHUTTER = 0x01;
constexpr uint8_t CMD_SLEEP       = 0x05;
constexpr uint8_t CMD_TAG_HILIGHT = 0x18;

const uint8_t TLV_HILIGHT[]     = { 0x01, CMD_TAG_HILIGHT };
const uint8_t TLV_SHUTTER_ON[]  = { 0x03, CMD_SET_SHUTTER, 0x01, 0x01 };
const uint8_t TLV_SLEEP[]       = { 0x01, CMD_SLEEP };

// There is no TLV_SHUTTER_OFF, on purpose. See the comment in gopro.h: the
// device must not be able to stop a recording, so the bytes that would do it
// do not exist in the firmware.

// --- Query: ask the camera what it is actually doing -----------------------
// Source: gopro/OpenGoPro, .../models/constants/constants.py (QueryCmdId) and
// .../constants/statuses.py (StatusId). Registering once gets both an
// immediate reply with the current value AND an unsolicited push on every
// change, which is exactly what we want: no polling, and the answer is the
// camera's, not ours.
constexpr uint8_t QUERY_REG_STATUS  = 0x53;   // QueryCmdId.REG_STATUS_VAL_UPDATE
constexpr uint8_t QUERY_STATUS_PUSH = 0x93;   // QueryCmdId.STATUS_VAL_PUSH
constexpr uint8_t STATUS_ENCODING   = 10;     // StatusId.ENCODING - "recording now"

const uint8_t TLV_REG_ENCODING[] = { 0x02, QUERY_REG_STATUS, STATUS_ENCODING };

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
NimBLERemoteCharacteristic* g_chrQuery = nullptr;

// The camera's own report, never our assumption. Reset to UNKNOWN whenever the
// link goes away, because a stale "RECORDING" is worse than admitting we do
// not know.
volatile Rec g_rec = REC_UNKNOWN;

// HiLight acknowledgement. Written from the NimBLE notify task, read from the
// UI task - hence volatile. A tag is only ever counted here when the CAMERA
// said it took it.
volatile Ack      g_hiAck     = ACK_NONE;
volatile uint8_t  g_hiStatus  = 0;
volatile uint32_t g_hiOk      = 0;
volatile bool     g_hiFailEvt = false;
uint32_t          g_hiSentAt  = 0;
constexpr uint32_t HILIGHT_ACK_TIMEOUT_MS = 2000;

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
    g_chrCmd   = nullptr;
    g_chrSet   = nullptr;
    g_chrQuery = nullptr;
    g_rec      = REC_UNKNOWN;
    if (g_hiAck == ACK_PENDING) {
      g_hiStatus = 0;             // silence, not a refusal - the UI says so
      g_hiAck = ACK_TIMEOUT;      // the answer is never coming now
      g_hiFailEvt = true;
    }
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
  // This notification is the ONLY thing on the device that constitutes proof a
  // command was acted on - writeValue() returning true does not.
  if (len < 3) return;

  if (data[1] == CMD_TAG_HILIGHT) {
    if (data[2] == 0) {
      g_hiStatus = 0;
      g_hiAck = ACK_OK;
      g_hiOk++;
    } else {
      g_hiStatus  = data[2];
      g_hiAck     = ACK_REJECTED;
      g_hiFailEvt = true;
    }
  }

  if (data[2] != 0) {
    snprintf(g_error, sizeof(g_error), "cmd 0x%02X status %u", data[1], data[2]);
  } else {
    // A command that worked also proves the link is fine, so an older error is
    // now stale. Nothing else clears it until the next connect, and a red line
    // that outlives its cause trains you to ignore the red line.
    g_error[0] = '\0';
  }
}

// Query responses carry the camera's own status. Framing, from OpenGoPro's
// tutorial_modules Response.accumulate() / QueryResponse.parse():
//
//   [header][query id][status][ id, len, value ]...
//
// The header's top bit marks a continuation packet and bits 6-5 select an
// extended length format. We only ever register for one one-byte status, so
// our replies always arrive as a single GENERAL packet - anything else belongs
// to a request we did not make, and is dropped rather than mis-parsed.
void onQueryNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
  if (len < 3) return;
  if (data[0] & 0x80) return;           // continuation of a longer response
  if ((data[0] & 0x60) != 0x00) return; // extended length header

  const uint8_t queryId = data[1];
  const uint8_t status  = data[2];
  if (queryId != QUERY_REG_STATUS && queryId != QUERY_STATUS_PUSH) return;
  if (status != 0) return;

  const uint8_t* p = data + 3;
  size_t n = len - 3;
  while (n >= 2) {
    const uint8_t id = p[0];
    const uint8_t vlen = p[1];
    if (n < (size_t)vlen + 2) break;
    if (id == STATUS_ENCODING && vlen >= 1) {
      g_rec = p[2] ? REC_ACTIVE : REC_STOPPED;
    }
    p += vlen + 2;
    n -= vlen + 2;
  }
}

// Defined below; declared here so secureAndDiscover() can use the one helper
// that enforces "only write when READY" rather than writing around it.
bool write(NimBLERemoteCharacteristic* chr, const uint8_t* tlv, size_t len);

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

  g_chrCmd   = svc->getCharacteristic(CHR_COMMAND);
  g_chrSet   = svc->getCharacteristic(CHR_SETTINGS);
  g_chrQuery = svc->getCharacteristic(CHR_QUERY);
  NimBLERemoteCharacteristic* resp  = svc->getCharacteristic(CHR_COMMAND_RESP);
  NimBLERemoteCharacteristic* qresp = svc->getCharacteristic(CHR_QUERY_RESP);

  if (!g_chrCmd) {
    setError("no command characteristic");
    g_client->disconnect();
    return false;
  }
  if (resp)  resp->subscribe(true, onNotify);
  if (qresp) qresp->subscribe(true, onQueryNotify);

  g_havePeerAddr = true;
  g_peerAddr = g_client->getPeerAddress();
  g_lastKeepAlive = millis();
  g_autoReconnect = true;
  g_rec = REC_UNKNOWN;   // until the camera answers, we do not know
  g_hiAck = ACK_NONE;
  g_state = READY;

  // Subscribe to the camera's recording state. Must come after g_state=READY
  // because write() refuses anything else. The camera answers immediately with
  // the current value and then pushes every change, so this one write is the
  // whole mechanism - if it fails we simply stay UNKNOWN, which is honest.
  write(g_chrQuery, TLV_REG_ENCODING, sizeof(TLV_REG_ENCODING));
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
  // The confirmed-tag count is reset HERE, not on each link. A mid-game
  // reconnect zeroing the number you are meant to compare against the footage
  // would defeat the point of showing it.
  g_hiOk = 0;
  g_hiAck = ACK_NONE;
  g_hiStatus = 0;
  // Shared with the HID keyboard, which is a peripheral while this is a
  // central. blecore owns init/deinit and the security policy so neither can
  // pull the stack out from under the other.
  blecore::acquire();
  g_stackUp = true;
  g_state = IDLE;
  g_error[0] = '\0';
}

void end() {
  if (!g_stackUp) return;
  if (g_client && g_client->isConnected()) g_client->disconnect();
  // Do not tear the stack down while the worker is mid-connect.
  if (!g_taskBusy) {
    blecore::release();
    g_client = nullptr;
    g_chrCmd = nullptr;
    g_chrSet = nullptr;
    g_chrQuery = nullptr;
    g_rec = REC_UNKNOWN;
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
  g_rec = REC_UNKNOWN;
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

bool hilight() {
  // PENDING is stamped BEFORE the write, not after. write() is a blocking
  // write-with-response, and the NimBLE host task runs at a higher priority
  // than this one - it can deliver the camera's command response, setting
  // ACK_OK, before writeValue() has even returned. Stamping PENDING afterwards
  // would overwrite that answer with "still waiting", and two seconds later
  // service() would time out a tag the camera had already confirmed and buzz
  // an alert for it.
  g_hiStatus = 0;
  g_hiAck    = ACK_PENDING;
  g_hiSentAt = millis();

  if (!write(g_chrCmd, TLV_HILIGHT, sizeof(TLV_HILIGHT))) {
    g_hiAck = ACK_TIMEOUT;      // never even left the device
    g_hiFailEvt = true;
    return false;
  }
  return true;
}

Ack      hilightAck()        { return g_hiAck; }
uint8_t  hilightAckStatus()  { return g_hiStatus; }
uint32_t hilightsConfirmed() { return g_hiOk; }

bool takeHilightFailEvent() {
  if (!g_hiFailEvt) return false;
  g_hiFailEvt = false;
  return true;
}

bool sleep()          { return write(g_chrCmd, TLV_SLEEP, sizeof(TLV_SLEEP)); }
bool startRecording() { return write(g_chrCmd, TLV_SHUTTER_ON, sizeof(TLV_SHUTTER_ON)); }

Rec recording() { return g_rec; }

void service() {
  if (!g_stackUp || g_taskBusy) return;

  // A HiLight the camera never answered is a lost tag, and silence is exactly
  // what it looks like from here - so it has to be turned into a result.
  if (g_hiAck == ACK_PENDING && millis() - g_hiSentAt > HILIGHT_ACK_TIMEOUT_MS) {
    g_hiStatus = 0;               // silence, not a refusal
    g_hiAck = ACK_TIMEOUT;
    g_hiFailEvt = true;
  }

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
