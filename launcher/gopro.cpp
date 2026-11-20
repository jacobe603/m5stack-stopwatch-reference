#include "gopro.h"

#include "ble_core.h"

#include <NimBLEDevice.h>
#include <Preferences.h>

// GOPRO_PROBE = 1: on every link-up, dump the camera's hardware info, all of
// its statuses and all of its settings to serial, register for EVERY status
// push and log each one as it arrives. An experiment build for finding out
// what the camera reports - not for a game: it is chatty on serial and asks
// the camera for far more than the app uses.
#ifndef GOPRO_PROBE
#define GOPRO_PROBE 0
#endif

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

// Camera health. IDs from StatusId in OpenGoPro's statuses.py, and verified on
// a HERO11 Black (fw H22.01.02.32.70) on 2026-11-20 against the camera's own
// screen: 70 read 77% beside an on-screen 78%, 35 read 9538 s beside "2h:38m".
constexpr uint8_t STATUS_OVERHEATING = 6;     // 1 byte, 0/1
constexpr uint8_t STATUS_STORAGE     = 33;    // PRIMARY_STORAGE: 0 OK, 1 full, 2 removed,
                                              // 3 format error, 4 busy, 8 swapped
constexpr uint8_t STATUS_VIDEO_LEFT  = 35;    // REMAINING_VIDEO_TIME: 4 bytes, seconds
constexpr uint8_t STATUS_BATTERY     = 70;    // INTERNAL_BATTERY_PERCENTAGE: 1 byte
constexpr uint8_t STATUS_COLD        = 85;    // 1 byte, 0/1

// One registration for everything the app watches. The reply carries all six
// current values (more than one packet - this is why the accumulator exists),
// then the camera pushes each one as it changes.
//
// Deliberately NOT registered: 13, 14 and 54 (encoding duration, and SD space
// left in kB). The probe showed the camera pushing those about once a second
// while recording, which is traffic for nothing - 35 says the same thing in
// the unit that matters.
const uint8_t TLV_REG_STATUSES[] = {
  0x07, QUERY_REG_STATUS,
  STATUS_ENCODING, STATUS_BATTERY, STATUS_VIDEO_LEFT, STATUS_STORAGE,
  STATUS_OVERHEATING, STATUS_COLD,
};

// 35 is registered but was never seen PUSHED during a five-minute recording on
// the HERO11 (2026-11-20), so it is also asked for on a timer. Cheap: a
// two-byte write and a nine-byte answer.
constexpr uint8_t QUERY_GET_STATUS = 0x13;    // QueryCmdId.GET_STATUS_VAL
const uint8_t TLV_GET_VIDEO_LEFT[] = { 0x02, QUERY_GET_STATUS, STATUS_VIDEO_LEFT };
constexpr uint32_t VIDEO_LEFT_POLL_MS = 30000;

// Alert thresholds. Two steps each: the first is "plan for it at the next
// stoppage", the second is "it is about to stop". A level fires once on the way
// down and re-arms only once the value is back above the re-arm point, so a
// reading that wobbles across a threshold does not buzz on every wobble.
constexpr int BATT_LOW = 20, BATT_CRIT = 10, BATT_REARM = 25;                  // %
constexpr int32_t VID_LOW = 20 * 60, VID_CRIT = 5 * 60, VID_REARM = 25 * 60;   // s

// Probe requests. A Get/Register query with NO ids means "all of them"
// (OpenGoPro CmdId.GET_CAMERA_STATUSES = 0x13, GET_CAMERA_SETTINGS = 0x12,
// REGISTER_ALL_STATUSES = 0x53, GET_HW_INFO = 0x3C on the command char).
constexpr uint8_t QUERY_GET_SETTINGS = 0x12;
constexpr uint8_t CMD_GET_HW_INFO    = 0x3C;
#if GOPRO_PROBE
const uint8_t TLV_GET_ALL_STATUS[]   = { 0x01, QUERY_GET_STATUS };
const uint8_t TLV_GET_ALL_SETTINGS[] = { 0x01, QUERY_GET_SETTINGS };
const uint8_t TLV_REG_ALL_STATUS[]   = { 0x01, QUERY_REG_STATUS };
const uint8_t TLV_GET_HW_INFO[]      = { 0x01, CMD_GET_HW_INFO };
#endif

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

// Camera health, as last reported. -1 = the camera has not said, which the UI
// must show as nothing rather than as a number. Same rule as g_rec: reset when
// the link goes, because a stale "77%" is a lie by the next period.
volatile int16_t g_batt     = -1;
volatile int32_t g_videoS   = -1;
volatile int16_t g_storage  = -1;
volatile int8_t  g_hot      = -1;
volatile int8_t  g_cold     = -1;
uint32_t         g_lastVideoPoll = 0;

// What the rest of the device should believe, as opposed to the raw values.
// Seen on the HERO11 on 2026-11-20: for a moment after the camera powers on,
// it reports storage 4 (BUSY) and 0 s of video left, then 0 (OK) and the real
// figure. Taken at face value that buzzed a card alert AND a "5 minutes left"
// alert on every camera power-on. So BUSY means "not known yet", and video
// time counts only while the card says OK - a full or missing card raises its
// own alert, and a 0 s beside it would only be a second buzz for one problem.
constexpr int STORAGE_BUSY = 4;
int effStorage() {
  const int s = g_storage;
  return s == STORAGE_BUSY ? -1 : s;
}
int32_t effVideo() {
  return g_storage == 0 ? (int32_t)g_videoS : -1;
}

void resetHealth() {
  g_batt = -1;
  g_videoS = -1;
  g_storage = -1;
  g_hot = -1;
  g_cold = -1;
}

// Alert state, owned by service() on the UI task. NOT reset with the values:
// a link that drops and comes back mid-game must not re-buzz a warning you
// already felt. A level re-arms only when the condition genuinely clears.
struct Alarm { uint8_t fired = 0; };
Alarm g_alBatt, g_alVideo, g_alStorage, g_alHot, g_alCold;
bool  g_healthEvt = false;

// HiLight acknowledgement. Written from the NimBLE notify task, read from the
// UI task - hence volatile. A tag is only ever counted here when the CAMERA
// said it took it.
volatile Ack      g_hiAck     = ACK_NONE;
volatile uint8_t  g_hiStatus  = 0;
volatile uint32_t g_hiOk      = 0;
volatile bool     g_hiFailEvt = false;
uint32_t          g_hiSentAt  = 0;
constexpr uint32_t HILIGHT_ACK_TIMEOUT_MS = 2000;

// Per-tag tracking. Every HiLight sent joins `pend` in send order; each
// HiLight answer resolves the OLDEST pending one, because the camera answers
// in order. Tracked tags then wait in `res` for takeTagResult(). Touched from
// the UI task (send, timeout, take) and the NimBLE task (answer, disconnect),
// so every access is inside g_tagMux - never Serial or BLE calls in there.
struct Pending { uint32_t id; uint32_t sentAt; bool tracked; };
constexpr uint8_t TAGQ = 8;   // 8 tags inside the 2 s timeout is not a hockey game
Pending   g_pend[TAGQ];
uint8_t   g_pendHead = 0, g_pendN = 0;
TagResult g_res[TAGQ];
uint8_t   g_resHead = 0, g_resN = 0;
uint32_t  g_tagSeq = 0;
portMUX_TYPE g_tagMux = portMUX_INITIALIZER_UNLOCKED;

// The HERO11 refuses a HiLight that follows the last one it ACCEPTED too
// closely, answering status 1. Measured 2026-11-20 from a session CSV: sent
// 250 ms and 550 ms after a confirmed tag -> rejected; 812 ms and 1200 ms ->
// confirmed. On a rebound the earlier marker is under a second away and
// already lands on the play, so such a refusal is logged as COVERED and does
// not alert - buzzing for it would teach the operator to ignore the alert.
// Measured against the last CONFIRMED send time, not the last attempt: a
// rejected tag does not restart the camera's window.
constexpr uint32_t HILIGHT_COVER_MS = 1000;
bool     g_haveConfirmed = false;
uint32_t g_lastConfirmedSentAt = 0;

// All four assume g_tagMux is held.
void pendPush(const Pending& p) {
  if (g_pendN == TAGQ) {                    // cannot happen in practice; drop oldest
    g_pendHead = (g_pendHead + 1) % TAGQ;
    g_pendN--;
  }
  g_pend[(g_pendHead + g_pendN) % TAGQ] = p;
  g_pendN++;
}
bool pendPopOldest(Pending& out) {
  if (!g_pendN) return false;
  out = g_pend[g_pendHead];
  g_pendHead = (g_pendHead + 1) % TAGQ;
  g_pendN--;
  return true;
}
void pendDropNewest() {
  if (g_pendN) g_pendN--;
}
void resolve(const Pending& p, Ack a, uint8_t status) {
  if (!p.tracked) return;
  if (g_resN == TAGQ) {                     // nobody is reading; keep the newest
    g_resHead = (g_resHead + 1) % TAGQ;
    g_resN--;
  }
  g_res[(g_resHead + g_resN) % TAGQ] = {p.id, a, status};
  g_resN++;
}

// The link went: every tag still waiting is never going to be answered.
void timeoutAllPending() {
  portENTER_CRITICAL(&g_tagMux);
  Pending p;
  while (pendPopOldest(p)) resolve(p, ACK_TIMEOUT, 0);
  portEXIT_CRITICAL(&g_tagMux);
}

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

// The camera is remembered across power cycles in NVS namespace "gopro", so
// an accidental double-press of the power button mid-game costs a reconnect
// (seconds) instead of every tag until someone opens the GoPro app. Written on
// a successful link, only when it changed; cleared by forgetBonds().
//
// The address is stable: the HERO11 uses a static random address that came
// back identical after a reboot and a fresh scan (ble.md, "Address and bond").
bool g_peerSaved = false;   // NVS holds what g_peerAddr / g_peer hold now

// The saved camera will not encrypt with us any more and has to be put in
// pairing mode. Set by a classified secureConnection() failure, cleared by
// the next successful link. Auto-reconnect keeps trying meanwhile, so putting
// the camera in pairing mode is all it takes.
volatile bool g_needsPairing = false;

void loadPeer() {
  Preferences p;
  p.begin("gopro", false);
  const String a = p.getString("addr", "");
  const uint8_t t = p.getUChar("type", 0);
  const String n = p.getString("name", "");
  p.end();
  if (a.length() != 17) return;   // "aa:bb:cc:dd:ee:ff"
  g_peerAddr = NimBLEAddress(std::string(a.c_str()), t);
  g_havePeerAddr = true;
  g_peerSaved = true;
  snprintf(g_peer, sizeof(g_peer), "%s", n.c_str());
  Serial.printf("[gopro] saved camera %s(t%u) \"%s\"\n", a.c_str(), t, g_peer);
}

void savePeer() {
  Preferences p;
  p.begin("gopro", false);
  p.putString("addr", g_peerAddr.toString().c_str());
  p.putUChar("type", g_peerAddr.getType());
  p.putString("name", g_peer);
  p.end();
  g_peerSaved = true;
  Serial.printf("[gopro] camera saved: %s(t%u) \"%s\"\n",
                g_peerAddr.toString().c_str(), g_peerAddr.getType(), g_peer);
}

// "Leave the camera alone", remembered across reboots. Needed because
// reconnecting WAKES the camera: the HERO11 keeps BLE listening while powered
// off, and a connect turns it back on (seen 2026-11-20). Without this, the
// camera could not be switched off while the device was on, and every device
// power-up switched it on. Set by an explicit disconnect(), cleared by an
// explicit connect() and by forgetBonds() (which clears the namespace).
bool loadPaused() {
  Preferences p;
  p.begin("gopro", false);
  const bool v = p.getBool("paused", false);
  p.end();
  return v;
}
void savePaused(bool v) {
  Preferences p;
  p.begin("gopro", false);
  if (p.getBool("paused", false) != v) p.putBool("paused", v);
  p.end();
}

void clearPeer() {
  Preferences p;
  p.begin("gopro", false);
  p.clear();
  p.end();
  g_havePeerAddr = false;
  g_peerSaved = false;
  g_peer[0] = '\0';
}

void setError(const char* msg) {
  snprintf(g_error, sizeof(g_error), "%s", msg);
}

// --- Callbacks -------------------------------------------------------------

class ClientCB : public NimBLEClientCallbacks {
  void onDisconnect(NimBLEClient*, int reason) override {
    // Serial too, not just the GoPro screen: a failure at the rink has to be
    // readable afterwards, and reason codes are what tell the cases apart.
    // NimBLE reports HCI reasons as 0x200 + code (0x213 = remote user ended,
    // 0x208 = supervision timeout, 0x23D = MIC failure / key mismatch).
    Serial.printf("[gopro] disconnect reason=0x%X (state %u)\n", reason, (unsigned)g_state);
    g_chrCmd   = nullptr;
    g_chrSet   = nullptr;
    g_chrQuery = nullptr;
    g_rec      = REC_UNKNOWN;
    resetHealth();
    timeoutAllPending();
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
    // ota = the address on air right now; id = the identity address the bond
    // is stored under. If they differ the camera uses a private address, and
    // reconnecting by the ota address after a camera reboot will miss.
    Serial.printf("[gopro] auth: enc=%d bonded=%d authn=%d keysize=%u ota=%s(t%u) id=%s(t%u) mtu=%u\n",
                  connInfo.isEncrypted(), connInfo.isBonded(), connInfo.isAuthenticated(),
                  connInfo.getSecKeySize(),
                  connInfo.getAddress().toString().c_str(), connInfo.getAddress().getType(),
                  connInfo.getIdAddress().toString().c_str(), connInfo.getIdAddress().getType(),
                  connInfo.getMTU());
    if (!connInfo.isEncrypted()) {
      setError("not encrypted - cmds will be ignored");
    }
  }
};

ClientCB g_clientCB;

// --- Packet accumulator ------------------------------------------------------
// Every response on Command Response and Query Response is a message split
// into BLE packets. Framing, from OpenGoPro's Response.accumulate():
//
//   bit 7 set           continuation: drop byte 0, append the rest
//   bits 6-5 == 00      general:      length = b0 & 0x1F,             1-byte header
//   bits 6-5 == 01      extended 13:  length = ((b0 & 0x1F) << 8) | b1, 2-byte header
//   bits 6-5 == 10      extended 16:  length = (b1 << 8) | b2,          3-byte header
//
// One accumulator per characteristic. Both callbacks run on the NimBLE host
// task, so nothing here races.
struct Accum {
  uint8_t buf[1024];
  size_t  have   = 0;
  size_t  want   = 0;
  bool    active = false;
};
Accum g_accCmd, g_accQuery;

#if GOPRO_PROBE
void hexdump(const char* tag, const uint8_t* d, size_t n) {
  Serial.printf("[gp %lu] %s %u:", (unsigned long)millis(), tag, (unsigned)n);
  for (size_t i = 0; i < n; i++) Serial.printf(" %02X", d[i]);
  Serial.println();
}
#endif

// Returns true when a whole message is in a.buf[0 .. a.want).
bool accumulate(Accum& a, const uint8_t* d, size_t n) {
  if (n < 1) return false;
  size_t hdr;
  if (d[0] & 0x80) {
    if (!a.active) return false;     // continuation of something we never started
    hdr = 1;
  } else {
    switch ((d[0] >> 5) & 0x03) {
      case 0:  a.want = d[0] & 0x1F;                         hdr = 1; break;
      case 1:  if (n < 2) return false;
               a.want = ((size_t)(d[0] & 0x1F) << 8) | d[1]; hdr = 2; break;
      case 2:  if (n < 3) return false;
               a.want = ((size_t)d[1] << 8) | d[2];          hdr = 3; break;
      default: a.active = false; return false;              // reserved
    }
    a.have = 0;
    a.active = true;
    if (a.want > sizeof(a.buf)) {
      Serial.printf("[gopro] response too long (%u bytes), dropped\n", (unsigned)a.want);
      a.active = false;
      return false;
    }
  }
  const size_t body = n - hdr;
  const size_t room = a.want - a.have;
  const size_t take = body < room ? body : room;
  memcpy(a.buf + a.have, d + hdr, take);
  a.have += take;
  if (a.have < a.want) return false;
  a.active = false;
  return true;
}

// A complete command response: [cmd id][status][payload...]. Status 0 ==
// success. This is the ONLY thing on the device that constitutes proof a
// command was acted on - writeValue() returning true does not.
void handleCommandResp(const uint8_t* m, size_t n) {
#if GOPRO_PROBE
  hexdump("CMD msg", m, n);
  if (n >= 2 && m[0] == CMD_GET_HW_INFO && m[1] == 0) {
    // Payload is a run of [len][value] fields. Print each as text and hex.
    size_t i = 2;
    int field = 0;
    while (i < n) {
      const uint8_t fl = m[i++];
      if (i + fl > n) break;
      Serial.printf("[gp] HW field %d (%u): \"", field++, fl);
      for (uint8_t k = 0; k < fl; k++) {
        const char c = (char)m[i + k];
        Serial.print((c >= 32 && c < 127) ? c : '.');
      }
      Serial.print("\" ");
      for (uint8_t k = 0; k < fl; k++) Serial.printf("%02X", m[i + k]);
      Serial.println();
      i += fl;
    }
  }
#endif
  if (n < 2) return;

  bool covered = false;
  if (m[0] == CMD_TAG_HILIGHT) {
    portENTER_CRITICAL(&g_tagMux);
    Pending p;
    if (pendPopOldest(p)) {
      if (m[1] == 0) {
        g_haveConfirmed = true;
        g_lastConfirmedSentAt = p.sentAt;
        resolve(p, ACK_OK, 0);
      } else {
        covered = g_haveConfirmed && (p.sentAt - g_lastConfirmedSentAt) < HILIGHT_COVER_MS;
        resolve(p, covered ? ACK_COVERED : ACK_REJECTED, m[1]);
      }
    }
    portEXIT_CRITICAL(&g_tagMux);
    if (m[1] == 0) {
      g_hiStatus = 0;
      g_hiAck = ACK_OK;
      g_hiOk++;
    } else if (covered) {
      g_hiStatus = m[1];
      g_hiAck    = ACK_COVERED;   // no fail event: nothing was lost
    } else {
      g_hiStatus  = m[1];
      g_hiAck     = ACK_REJECTED;
      g_hiFailEvt = true;
    }
  }

  if (m[1] != 0 && !covered) {
    snprintf(g_error, sizeof(g_error), "cmd 0x%02X status %u", m[0], m[1]);
  } else {
    // A command that worked also proves the link is fine, so an older error is
    // now stale. Nothing else clears it until the next connect, and a red line
    // that outlives its cause trains you to ignore the red line.
    g_error[0] = '\0';
  }
}

// Store one status value. Integers are big-endian and come in 1, 4 and (for SD
// space) 8 byte widths, so read up to 8. Runs on the NimBLE task; every target
// is a single aligned word, so the UI task never sees a torn value.
void applyStatus(uint8_t id, const uint8_t* v, uint8_t vlen) {
  if (vlen == 0 || vlen > 8) return;
  uint64_t x = 0;
  for (uint8_t k = 0; k < vlen; k++) x = (x << 8) | v[k];

  int32_t before = 0, after = 0;
  switch (id) {
    case STATUS_ENCODING:
      g_rec = x ? REC_ACTIVE : REC_STOPPED;
      return;
    case STATUS_BATTERY:
      before = g_batt;
      g_batt = (x > 100) ? -1 : (int16_t)x;
      after = g_batt;
      break;
    case STATUS_VIDEO_LEFT:
      // All-ones is how this camera says "not applicable" (status 34 read
      // 0xFFFFFFFF in the probe) - treat it as unknown, not as 136 years.
      before = g_videoS;
      g_videoS = (x >= 0x7FFFFFFF) ? -1 : (int32_t)x;
      after = g_videoS;
      break;
    case STATUS_STORAGE:
      before = g_storage; g_storage = (int16_t)(x & 0x7FFF); after = g_storage;
      break;
    case STATUS_OVERHEATING:
      before = g_hot; g_hot = x ? 1 : 0; after = g_hot;
      break;
    case STATUS_COLD:
      before = g_cold; g_cold = x ? 1 : 0; after = g_cold;
      break;
    default:
      return;
  }
  // Changes only - the 30 s poll of 35 would otherwise fill the log.
  if (before != after) Serial.printf("[gopro] status %u = %ld\n", id, (long)after);
}

// A complete query response: [query id][status][ id, len, value ]...
// Status replies and pushes carry status ids; 0x12 replies carry setting ids.
void handleQueryResp(const uint8_t* m, size_t n) {
#if GOPRO_PROBE
  hexdump("QRY msg", m, n);
#endif
  if (n < 2) return;
  const uint8_t queryId = m[0];
  const uint8_t status  = m[1];
  const bool isStatus = (queryId == QUERY_REG_STATUS || queryId == QUERY_STATUS_PUSH ||
                         queryId == QUERY_GET_STATUS);
  const bool isSetting = (queryId == QUERY_GET_SETTINGS);
  if (!isStatus && !isSetting) return;
  if (status != 0) {
    Serial.printf("[gopro] query 0x%02X status %u\n", queryId, status);
    return;
  }

  const uint8_t* p = m + 2;
  size_t left = n - 2;
  while (left >= 2) {
    const uint8_t id = p[0];
    const uint8_t vlen = p[1];
    if (left < (size_t)vlen + 2) break;
    const uint8_t* v = p + 2;
    if (isStatus) applyStatus(id, v, vlen);
#if GOPRO_PROBE
    // Integers are big-endian. Print strings as text when they look like one.
    uint32_t iv = 0;
    for (uint8_t k = 0; k < vlen && k < 4; k++) iv = (iv << 8) | v[k];
    bool text = vlen > 1;
    for (uint8_t k = 0; k < vlen && text; k++) text = (v[k] >= 32 && v[k] < 127) || (v[k] == 0 && k == vlen - 1);
    Serial.printf("[gp] %s 0x%02X %s %3u len %u = ", queryId == QUERY_STATUS_PUSH ? "PUSH" : "    ",
                  queryId, isSetting ? "SET" : "ST ", id, vlen);
    if (text) {
      Serial.print('"');
      for (uint8_t k = 0; k < vlen && v[k]; k++) Serial.print((char)v[k]);
      Serial.println('"');
    } else if (vlen <= 4) {
      Serial.printf("%lu (0x%lX)\n", (unsigned long)iv, (unsigned long)iv);
    } else {
      for (uint8_t k = 0; k < vlen; k++) Serial.printf("%02X", v[k]);
      Serial.println();
    }
#endif
    p += vlen + 2;
    left -= vlen + 2;
  }
}

void onNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
#if GOPRO_PROBE
  hexdump("CMD pkt", data, len);
#endif
  if (accumulate(g_accCmd, data, len)) handleCommandResp(g_accCmd.buf, g_accCmd.want);
}

void onQueryNotify(NimBLERemoteCharacteristic*, uint8_t* data, size_t len, bool) {
#if GOPRO_PROBE
  hexdump("QRY pkt", data, len);
#endif
  if (accumulate(g_accQuery, data, len)) handleQueryResp(g_accQuery.buf, g_accQuery.want);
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
  Serial.printf("[gopro] direct connect to %s(t%u)\n",
                g_peerAddr.toString().c_str(), g_peerAddr.getType());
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
    // Why it failed decides what to do. The two sides each hold a key; if
    // only one does, they can never encrypt again, and the old advice
    // ("forget bonds") was wrong half the time and destructive the other.
    //
    // * 0x206 PIN/key missing: the CAMERA lost its key. NimBLE already deletes
    //   our stale bond and retries as a fresh pairing (NimBLEClient.cpp,
    //   ENC_CHANGE), so if we still failed, the camera refused to pair - it
    //   is not in pairing mode.
    // * 0x23D MIC failure: the keys disagree. Delete our bond for THIS camera
    //   only, so the next attempt pairs fresh instead of retrying a key that
    //   cannot work, forever.
    // * 0x5xx: the camera refused pairing (we have no key, or it wants
    //   pairing mode). Nothing to delete.
    // * Anything else (timeouts, link dropped mid-way) is transient: keep the
    //   bond, a working key must not be thrown away over a bad radio moment.
    const int err = g_client->getLastError();
    const NimBLEAddress peer = g_client->getPeerAddress();
    const bool keyMismatch  = (err == 0x23D);
    const bool needsPairing = (err == 0x206) || keyMismatch || (err >= 0x500 && err < 0x600);
    Serial.printf("[gopro] secureConnection failed err=0x%X peer=%s bonded=%d -> %s\n",
                  err, peer.toString().c_str(), NimBLEDevice::isBonded(peer),
                  needsPairing ? "needs pairing mode" : "transient, will retry");
    if (keyMismatch && NimBLEDevice::isBonded(peer)) {
      NimBLEDevice::deleteBond(peer);
      Serial.println("[gopro] deleted the stale bond for this camera only");
    }
    g_needsPairing = needsPairing;
    if (needsPairing) {
      setError("camera forgot us - pairing mode");
    } else {
      snprintf(g_error, sizeof(g_error), "pairing failed (0x%X) - retrying", err);
    }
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
  // A half-received message from a previous link must not prefix this one.
  g_accCmd.active = false;
  g_accQuery.active = false;
  if (resp)  resp->subscribe(true, onNotify);
  if (qresp) qresp->subscribe(true, onQueryNotify);
  Serial.printf("[gopro] linked: peer=%s(t%u) name=\"%s\" cmd=%d set=%d query=%d resp=%d qresp=%d\n",
                g_client->getPeerAddress().toString().c_str(), g_client->getPeerAddress().getType(),
                g_peer, g_chrCmd != nullptr, g_chrSet != nullptr, g_chrQuery != nullptr,
                resp != nullptr, qresp != nullptr);

  g_needsPairing = false;
  const NimBLEAddress linkedAddr = g_client->getPeerAddress();
  const bool changed = !g_havePeerAddr || !(linkedAddr == g_peerAddr);
  g_havePeerAddr = true;
  g_peerAddr = linkedAddr;
  if (changed || !g_peerSaved) savePeer();
  g_lastKeepAlive = millis();
  g_autoReconnect = true;
  g_rec = REC_UNKNOWN;   // until the camera answers, we do not know
  resetHealth();
  g_hiAck = ACK_NONE;
  g_lastVideoPoll = millis();   // the registration reply carries 35 already
  g_state = READY;

  // Subscribe to recording state and camera health. Must come after
  // g_state=READY because write() refuses anything else. The camera answers
  // immediately with the current values and then pushes every change, so this
  // one write is the whole mechanism - if it fails we simply stay UNKNOWN,
  // which is honest.
  write(g_chrQuery, TLV_REG_STATUSES, sizeof(TLV_REG_STATUSES));
#if GOPRO_PROBE
  Serial.println("[gp] --- probe: hardware info ---");
  write(g_chrCmd, TLV_GET_HW_INFO, sizeof(TLV_GET_HW_INFO));
  vTaskDelay(pdMS_TO_TICKS(400));
  Serial.println("[gp] --- probe: all statuses ---");
  write(g_chrQuery, TLV_GET_ALL_STATUS, sizeof(TLV_GET_ALL_STATUS));
  vTaskDelay(pdMS_TO_TICKS(800));
  Serial.println("[gp] --- probe: all settings ---");
  write(g_chrQuery, TLV_GET_ALL_SETTINGS, sizeof(TLV_GET_ALL_SETTINGS));
  vTaskDelay(pdMS_TO_TICKS(800));
  Serial.println("[gp] --- probe: register all statuses (pushes follow) ---");
  write(g_chrQuery, TLV_REG_ALL_STATUS, sizeof(TLV_REG_ALL_STATUS));
#endif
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

  // Keep a saved camera's name for the screen; only a fresh pair starts blank.
  if (!g_havePeerAddr) g_peer[0] = '\0';
  g_state = SCANNING;
  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setActiveScan(true);
  scan->setInterval(100);
  scan->setWindow(99);
  NimBLEScanResults results = scan->getResults(SCAN_SECONDS * 1000, false);

  const NimBLEAdvertisedDevice* target = nullptr;
  Serial.printf("[gopro] scan: %d devices\n", results.getCount());
  for (int i = 0; i < results.getCount(); i++) {
    const NimBLEAdvertisedDevice* d = results.getDevice(i);
    // GoPro advertises the FEA6 control service. Fall back to the name, since
    // some models only put the service UUID in the scan response.
    const bool svc  = d->isAdvertisingService(SVC_CONTROL_QUERY);
    const bool name = d->getName().rfind("GoPro", 0) == 0;
    if (svc || name) {
      // Once a camera is saved, ONLY that camera. Reconnecting now happens
      // unattended from power-on, and at a rink full of other parents'
      // GoPros "the first one heard" would try to pair with a stranger's
      // camera, fail, and look exactly like a broken bond. Pairing a
      // different camera means Forget first, which clears the saved one.
      const bool ours = !g_havePeerAddr || d->getAddress() == g_peerAddr;
      // Log every candidate, not just the one taken.
      Serial.printf("[gopro]   candidate %s(t%u) \"%s\" rssi=%d fea6=%d%s\n",
                    d->getAddress().toString().c_str(), d->getAddress().getType(),
                    d->getName().c_str(), d->getRSSI(), svc,
                    !ours ? "  (not the saved camera)" : (target ? "" : "  <- taken"));
      if (ours && !target) target = d;
    }
  }

  if (!target) {
    setError(g_havePeerAddr ? "camera not found - is it on?"
                            : "no GoPro found - is it in pairing mode?");
    g_state = FAILED;
    scan->clearResults();
    g_taskBusy = false;
    vTaskDelete(nullptr);
    return;
  }

  // The name rides in the scan response, which a scan does not always catch -
  // seen 2026-11-20: the saved HERO11 heard with fea6=1 and no name. Keep the
  // saved camera's name rather than replacing it with a bare address.
  if (!target->getName().empty() || !g_havePeerAddr || g_peer[0] == '\0') {
    snprintf(g_peer, sizeof(g_peer), "%s", target->getName().c_str());
  }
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

// level: 0 fine, 1 low, 2 critical. Fires when the level rises past what has
// already been felt; re-arms only on `clear`. An unknown value is level 0 and
// NOT clear, so a reconnect neither buzzes nor forgets.
bool stepAlarm(Alarm& a, uint8_t level, bool clear) {
  if (clear) a.fired = 0;
  if (level > a.fired) {
    a.fired = level;
    return true;
  }
  return false;
}

void serviceHealthAlerts() {
  const int     b  = g_batt;
  const int32_t vs = effVideo();
  const int     sd = effStorage();
  const int     hot = g_hot, cold = g_cold;

  bool fire = false;
  fire |= stepAlarm(g_alBatt,
                    b < 0 ? 0 : (b <= BATT_CRIT ? 2 : (b <= BATT_LOW ? 1 : 0)),
                    b >= BATT_REARM);
  fire |= stepAlarm(g_alVideo,
                    vs < 0 ? 0 : (vs <= VID_CRIT ? 2 : (vs <= VID_LOW ? 1 : 0)),
                    vs > VID_REARM);
  fire |= stepAlarm(g_alStorage, sd > 0 ? 1 : 0, sd == 0);
  fire |= stepAlarm(g_alHot,  hot  == 1 ? 1 : 0, hot  == 0);
  fire |= stepAlarm(g_alCold, cold == 1 ? 1 : 0, cold == 0);

  if (fire) {
    g_healthEvt = true;
    Serial.printf("[gopro] health alert: batt=%d video=%lds storage=%d hot=%d cold=%d\n",
                  b, (long)vs, sd, hot, cold);
  }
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
  // blecore owns init/deinit and the security policy, so a future second BLE
  // user cannot pull the stack out from under this one.
  blecore::acquire();
  g_stackUp = true;
  g_state = IDLE;
  g_error[0] = '\0';
  if (!g_havePeerAddr) loadPeer();
}

bool startIfPaired() {
  loadPeer();
  if (!g_havePeerAddr) return false;
  if (loadPaused()) {
    // Deliberately disconnected before the reboot. Leave the radio off and the
    // camera asleep; LEFT in the GoPro app resumes.
    Serial.println("[gopro] auto-connect paused by an explicit disconnect");
    return false;
  }
  begin();
  // Arm auto-reconnect and backdate the last attempt, so service() starts
  // the first connect on its very next call instead of 20 s from now.
  g_autoReconnect = true;
  g_lastAttempt = millis() - RECONNECT_INTERVAL_MS;
  return true;
}

bool hasSavedCamera() { return g_havePeerAddr; }
bool needsPairing()   { return g_needsPairing; }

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
    resetHealth();
    g_stackUp = false;
    g_state = OFF;
  }
}

void connect() {
  if (!g_stackUp || g_taskBusy) return;
  if (g_state == READY) return;
  savePaused(false);   // an explicit connect lifts a persisted disconnect
  xTaskCreate(connectTask, "gopro", 6144, nullptr, 4, nullptr);
}

void disconnect() {
  // An explicit disconnect must stick. Without clearing this, service() would
  // reconnect within seconds and the button would appear not to work.
  g_autoReconnect = false;
  g_linkLost = false;
  savePaused(true);    // ...and across a reboot - see loadPaused()
  if (g_client && g_client->isConnected()) g_client->disconnect();
  g_rec = REC_UNKNOWN;
  resetHealth();
  g_state = g_stackUp ? IDLE : OFF;
}

void forgetBonds() {
  disconnect();
  clearPeer();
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

bool hilight(uint32_t* tagId) {
  // Queued BEFORE the write, for the same reason PENDING is stamped first
  // below: the answer can arrive before writeValue() returns.
  portENTER_CRITICAL(&g_tagMux);
  const uint32_t id = ++g_tagSeq;
  pendPush({id, millis(), tagId != nullptr});
  portEXIT_CRITICAL(&g_tagMux);
  if (tagId) *tagId = id;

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
    // Never left the device, so no answer will come for it. The caller sees
    // false and records that itself; no TAG result is produced.
    portENTER_CRITICAL(&g_tagMux);
    pendDropNewest();
    portEXIT_CRITICAL(&g_tagMux);
    g_hiAck = ACK_TIMEOUT;      // never even left the device
    g_hiFailEvt = true;
    return false;
  }
  return true;
}

bool takeTagResult(TagResult& out) {
  portENTER_CRITICAL(&g_tagMux);
  const bool have = g_resN > 0;
  if (have) {
    out = g_res[g_resHead];
    g_resHead = (g_resHead + 1) % TAGQ;
    g_resN--;
  }
  portEXIT_CRITICAL(&g_tagMux);
  return have;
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

int     batteryPct()       { return g_batt; }
int32_t videoSecondsLeft() { return effVideo(); }
int     storageStatus()    { return effStorage(); }
bool    overheating()      { return g_hot == 1; }
bool    tooCold()          { return g_cold == 1; }

const char* healthProblem() {
  const int sd = effStorage();   // BUSY is "not known yet", never a problem
  if (sd > 0) {
    switch (sd) {
      case 1:  return "CARD FULL";
      case 2:  return "NO CARD";
      case 3:  return "CARD ERROR";
      case 8:  return "CARD SWAPPED";
      default: return "CARD?";
    }
  }
  if (g_hot == 1)  return "HOT";
  if (g_cold == 1) return "COLD";
  return "";
}

bool healthLow() {
  const int b = g_batt;
  const int32_t vs = effVideo();
  return (b >= 0 && b <= BATT_LOW) || (vs >= 0 && vs <= VID_LOW) || healthProblem()[0];
}

bool takeHealthAlertEvent() {
  if (!g_healthEvt) return false;
  g_healthEvt = false;
  return true;
}

void service() {
  if (!g_stackUp || g_taskBusy) return;

  // A HiLight the camera never answered is a lost tag, and silence is exactly
  // what it looks like from here - so it has to be turned into a result.
  if (g_hiAck == ACK_PENDING && millis() - g_hiSentAt > HILIGHT_ACK_TIMEOUT_MS) {
    g_hiStatus = 0;               // silence, not a refusal
    g_hiAck = ACK_TIMEOUT;
    g_hiFailEvt = true;
  }
  // The same, per tag. Only the oldest can have expired first, since they
  // were queued in send order.
  {
    const uint32_t now = millis();
    portENTER_CRITICAL(&g_tagMux);
    while (g_pendN && now - g_pend[g_pendHead].sentAt > HILIGHT_ACK_TIMEOUT_MS) {
      Pending p;
      pendPopOldest(p);
      resolve(p, ACK_TIMEOUT, 0);
    }
    portEXIT_CRITICAL(&g_tagMux);
  }

  serviceHealthAlerts();

  if (g_state == READY) {
    const uint32_t now = millis();
    if (now - g_lastVideoPoll >= VIDEO_LEFT_POLL_MS) {
      g_lastVideoPoll = now;
      write(g_chrQuery, TLV_GET_VIDEO_LEFT, sizeof(TLV_GET_VIDEO_LEFT));
    }
    if (now - g_lastKeepAlive < KEEPALIVE_INTERVAL_MS) return;
    g_lastKeepAlive = now;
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
