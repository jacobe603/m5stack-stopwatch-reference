#include "gopro.h"

#include "ble_core.h"

#include "logfile.h"

#include <FFat.h>
#include <M5Unified.h>
#include <NimBLEDevice.h>
#include <sys/time.h>
#include <Preferences.h>
#include <esp_system.h>
#include <stdarg.h>
#include <time.h>

// GOPRO_PROBE = 1: on every link-up, dump the camera's hardware info, all of
// its statuses and all of its settings to serial, register for EVERY status
// push and log each one as it arrives. An experiment build for finding out
// what the camera reports - not for a game: it is chatty on serial and asks
// the camera for far more than the app uses.
#ifndef GOPRO_PROBE
#define GOPRO_PROBE 0
#endif

namespace gopro {

// --- Link log ----------------------------------------------------------------
// Why this exists: on 2026-12-0x the link failed DURING A GAME and was fixed by
// resetting the camera's connections and re-pairing - and nothing recorded why.
// Every diagnostic line here used to go to Serial only, and nobody has a
// laptop on the bench. Now they also land in /ble.log on FFat.
//
// Lines come from three tasks (the loop, the connect worker, the NimBLE host
// task's callbacks), and FATFS must not be written from a BLE callback, so
// linkLog() only formats into a RAM ring; flushLog() on the loop task writes it.
// The loop runs flushLog() every iteration, so a power-off loses at most the
// lines of the last few milliseconds.
namespace {
constexpr const char* LOG_PATH = "/ble.log";
constexpr const char* LOG_OLD  = "/ble-old.log";
constexpr size_t      LOG_MAX  = 128 * 1024;   // ~5-10 games; then one rotation kept

char         g_ring[6144];
size_t       g_ringLen     = 0;
uint32_t     g_ringDropped = 0;
portMUX_TYPE g_logMux      = portMUX_INITIALIZER_UNLOCKED;
uint32_t     g_boot        = 0;    // boot number, from NVS - the RTC may be wrong

void flushLog() {
  if (!g_ringLen && !g_ringDropped) return;
  static char out[sizeof(g_ring)];
  portENTER_CRITICAL(&g_logMux);
  const size_t n = g_ringLen;
  memcpy(out, g_ring, n);
  g_ringLen = 0;
  const uint32_t dropped = g_ringDropped;
  g_ringDropped = 0;
  portEXIT_CRITICAL(&g_logMux);

  if (!logfile::mounted()) return;   // setup() mounts it; never format from here
  if (FFat.exists(LOG_PATH)) {
    File s = FFat.open(LOG_PATH, FILE_READ);
    const size_t size = s ? s.size() : 0;
    if (s) s.close();
    if (size > LOG_MAX) {
      FFat.remove(LOG_OLD);
      FFat.rename(LOG_PATH, LOG_OLD);
    }
  }
  File f = FFat.open(LOG_PATH, FILE_APPEND);
  if (!f) return;
  if (dropped) f.printf("(log ring overflowed: %lu lines lost)\n", (unsigned long)dropped);
  f.write((const uint8_t*)out, n);
  f.close();
}
}  // namespace

// One buffer, formatted in place: this also runs inside NimBLE callbacks, on
// the host task, whose stack is small.
void linkLog(const char* fmt, ...) {
  // Boot number + uptime always; wall clock only when it is plausible. The RTC
  // has been seen reading year 2000, and a confident wrong date is worse than
  // none - boot + uptime still orders everything.
  char line[224];
  const uint32_t ms = millis();
  int p = snprintf(line, sizeof(line), "B%lu %lu.%03lu ", (unsigned long)g_boot,
                   (unsigned long)(ms / 1000), (unsigned long)(ms % 1000));
  const time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);
  if (lt.tm_year + 1900 >= 2025) p += strftime(line + p, sizeof(line) - p, "%Y-%m-%d %H:%M:%S ", &lt);
  else                           p += snprintf(line + p, sizeof(line) - p, "-- ");
  const int msgAt = p;

  va_list ap;
  va_start(ap, fmt);
  const int m = vsnprintf(line + p, sizeof(line) - p - 1, fmt, ap);   // -1: room for '\n'
  va_end(ap);
  size_t len = (m < 0) ? (size_t)p : (size_t)p + (size_t)m;
  if (len > sizeof(line) - 2) len = sizeof(line) - 2;   // truncated
  line[len++] = '\n';
  line[len] = '\0';
  Serial.printf("[gopro] %s", line + msgAt);

  portENTER_CRITICAL(&g_logMux);
  if (g_ringLen + len <= sizeof(g_ring)) {
    memcpy(g_ring + g_ringLen, line, len);
    g_ringLen += len;
  } else {
    g_ringDropped++;
  }
  portEXIT_CRITICAL(&g_logMux);
}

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
constexpr uint8_t STATUS_ENC_SECONDS = 13;    // ENCODING_DURATION: 4 bytes, s into this recording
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
// few bytes each way.
//
// And while recording the ANSWER does not move either: it read 1h32m for the
// whole of a watched stretch of recording (2026-12-23), so the screen never
// counted down and the 20 / 5 minute alerts could not fire. So 13 is asked for
// with it, and effVideo() subtracts the recorded time. 13 comes first, so it is
// fresh when 35 is handled.
constexpr uint8_t QUERY_GET_STATUS = 0x13;    // QueryCmdId.GET_STATUS_VAL
const uint8_t TLV_GET_VIDEO_LEFT[] = { 0x03, QUERY_GET_STATUS, STATUS_ENC_SECONDS, STATUS_VIDEO_LEFT };
constexpr uint32_t VIDEO_LEFT_POLL_MS = 30000;
constexpr uint32_t VIDEO_LEFT_SOON_MS = 3000;   // after a start, a stop or a new link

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
#endif

// Get Hardware Info, on EVERY link now, for two reasons:
// * GoPro's BLE spec says the camera is not ready to talk straight after
//   connecting, and the client "shall continuously poll Get Hardware Info until
//   it returns a success status" before anything else. We used to register for
//   statuses immediately - so on a camera still booting from a battery swap,
//   the registration could be ignored and health stayed blank all period.
// * Its answer (model, firmware, serial) goes in the link log, so "did
//   something change on the camera" has an answer: a firmware update, or a
//   different camera answering at the saved address.
const uint8_t TLV_GET_HW_INFO[] = { 0x01, CMD_GET_HW_INFO };

// Get Local Date Time (OpenGoPro BLE query docs, command 0x10): the camera's
// clock as LOCAL time, plus its UTC offset in minutes and a DST flag. Read on
// every link and copied into the device clock, so the session CSV and the
// camera's file timestamps come from ONE clock. The phone app sets the camera's
// clock; the device's RTC had drifted to year 2000. The reply's layout is from
// the docs, not yet seen on this camera, so the raw bytes are logged too.
constexpr uint8_t CMD_GET_LOCAL_TIME = 0x10;
const uint8_t TLV_GET_LOCAL_TIME[] = { 0x01, CMD_GET_LOCAL_TIME };
volatile bool g_dtOk  = false;      // set by the response handler
uint8_t       g_dtRaw[16];
uint8_t       g_dtLen = 0;
volatile bool   g_clockPending = false;   // worker -> loop task: apply g_clockTo
time_t          g_clockTo      = 0;
constexpr long  CLOCK_SET_MIN_DIFF_S = 2;  // the camera only gives whole seconds
constexpr int      HW_READY_TRIES   = 12;
constexpr uint32_t HW_READY_WAIT_MS = 250;
volatile bool g_hwOk = false;        // set by the response handler (NimBLE task)
char g_hwModel[24] = "", g_hwFw[24] = "", g_hwSerial[24] = "";
uint32_t g_hwModelNum = 0;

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
volatile int32_t g_encS     = 0;    // status 13: seconds into this recording
volatile int32_t g_encBase  = 0;    // g_encS when 35 last changed mid-recording
volatile uint32_t g_lastVideoPoll = 0;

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
// A second form of the same lie, seen 2026-12-05 (/ble.log boot 8): a camera
// WOKEN by our connect reported card OK (33 = 0) and 0 s of video in its first
// reply, and buzzed a "5 minutes left" alert. Exactly 0 in the first 15 s of a
// link is "not known yet". A genuinely full card reports 33 = 1, which alerts
// on its own.
uint32_t g_linkUpAt = 0;
constexpr uint32_t VIDEO_SETTLE_MS = 15000;
int32_t effVideo() {
  if (g_storage != 0) return -1;
  const int32_t v = g_videoS;
  if (v == 0 && millis() - g_linkUpAt < VIDEO_SETTLE_MS) return -1;
  if (v <= 0 || g_rec != REC_ACTIVE) return v;
  // Recording: 35 is frozen, so count it down by the time recorded since it
  // was last true (see TLV_GET_VIDEO_LEFT).
  const int32_t used = g_encS - g_encBase;
  return used <= 0 ? v : (used >= v ? 0 : v - used);
}

void resetHealth() {
  g_batt = -1;
  g_videoS = -1;
  g_encS = 0;
  g_encBase = 0;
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
constexpr uint32_t HILIGHT_ACK_TIMEOUT_MS = 2000;   // per send

// --- HiLight pacing and retry ------------------------------------------------
// The HERO11 refuses (status 1) a HiLight that arrives too soon after the last
// one it RECEIVED, refused or not. Measured: 250 / 550 ms after a confirmed
// tag -> refused, 812 / 1200 ms -> confirmed (2026-11-20); 708 ms after a
// REFUSED one -> refused again, though 1014 ms after the last confirmed
// (2026-12-05 CSV, tags 8-10). The window runs from the last attempt, ~0.75 s.
//
// Until 2026-12-05 a refused tag was dropped (as "covered" if within 1 s of a
// confirmed one). Now every tag gets its own marker: a tag that comes too soon
// WAITS in `g_out` and is sent once HILIGHT_SPACING_MS has passed since the
// last attempt, and a refused one goes back to the front of the queue to be
// tried again. The marker lands up to a second or so late during a scramble,
// and the TAG row's sent_ms says exactly when the one that landed was sent.
// Gives up (REJECTED, with an alert) after HILIGHT_MAX_TRIES sends or
// HILIGHT_GIVEUP_MS after the press, whichever comes first - a marker further
// than that from the play is not worth having.
// 1000, not 850: on 2026-12-05 (CSV shots-20261205-1210, tag 5) a send 813 ms
// after a CONFIRMED tag was refused, costing a retry and landing the marker
// 1.29 s after the press. 812 ms had been accepted on 2026-11-20, so the
// lockout sits right at ~0.8 s - keep clear of it.
constexpr uint32_t HILIGHT_SPACING_MS = 1000;
constexpr uint8_t  HILIGHT_MAX_TRIES  = 4;
constexpr uint32_t HILIGHT_GIVEUP_MS  = 4000;

// Per-tag tracking. A tag waits in `out` until it may be sent, then joins
// `pend` in send order; each HiLight answer resolves the OLDEST pending one,
// because the camera answers in order. Tracked tags then wait in `res` for
// takeTagResult(). Touched from the UI task (queue, send, timeout, take) and
// the NimBLE task (answer, disconnect), so every access is inside g_tagMux -
// never Serial or BLE calls in there.
struct Pending {
  uint32_t id;
  uint32_t sentAt;      // this attempt; 0 while still queued
  uint32_t pressedAt;   // the press - the give-up clock runs from here
  uint8_t  tries;       // sends so far
  bool     tracked;
};
constexpr uint8_t TAGQ = 8;   // 8 tags inside a few seconds is not a hockey game
Pending   g_pend[TAGQ];
uint8_t   g_pendHead = 0, g_pendN = 0;
Pending   g_out[TAGQ];
uint8_t   g_outHead = 0, g_outN = 0;
TagResult g_res[TAGQ];
uint8_t   g_resHead = 0, g_resN = 0;
uint32_t  g_tagSeq = 0;
uint32_t  g_lastAttemptAt = 0;
bool      g_anyAttempt = false;
portMUX_TYPE g_tagMux = portMUX_INITIALIZER_UNLOCKED;

// All of these assume g_tagMux is held.
void outPushBack(const Pending& p) {
  if (g_outN == TAGQ) return;               // cannot happen in practice
  g_out[(g_outHead + g_outN) % TAGQ] = p;
  g_outN++;
}
void outPushFront(const Pending& p) {       // a retry keeps its place in line
  if (g_outN == TAGQ) return;
  g_outHead = (g_outHead + TAGQ - 1) % TAGQ;
  g_out[g_outHead] = p;
  g_outN++;
}
bool outPopFront(Pending& o) {
  if (!g_outN) return false;
  o = g_out[g_outHead];
  g_outHead = (g_outHead + 1) % TAGQ;
  g_outN--;
  return true;
}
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
// A tag's FINAL answer: into the results queue (tracked tags), and into the
// latest-ack state and confirmed count the GoPro screen shows. A failure
// raises the one-shot fail event - the alert buzz. sentAt = the attempt that
// produced this answer (for a tag that never left, the press).
void resolve(const Pending& p, Ack a, uint8_t status) {
  g_hiStatus = status;
  g_hiAck = a;
  if (a == ACK_OK) g_hiOk++;
  else             g_hiFailEvt = true;
  if (!p.tracked) return;
  if (g_resN == TAGQ) {                     // nobody is reading; keep the newest
    g_resHead = (g_resHead + 1) % TAGQ;
    g_resN--;
  }
  g_res[(g_resHead + g_resN) % TAGQ] = {p.id, a, status, p.sentAt ? p.sentAt : p.pressedAt};
  g_resN++;
}

// The link went: every tag sent or still queued is never going to land.
void timeoutAllPending() {
  portENTER_CRITICAL(&g_tagMux);
  Pending p;
  while (pendPopOldest(p)) resolve(p, ACK_TIMEOUT, 0);
  while (outPopFront(p))   resolve(p, ACK_TIMEOUT, 0);
  portEXIT_CRITICAL(&g_tagMux);
}

uint32_t g_lastKeepAlive = 0;

// Auto-reconnect. Enabled only after a link has succeeded once, and cleared by
// an explicit disconnect - otherwise "disconnect" would immediately undo itself.
volatile bool g_autoReconnect = false;
volatile bool g_linkLost      = false;

// When the camera last switched itself off (0x213), 0 = not since the last
// connect. Its screen goes dark long before it is safe to pull the battery:
// on 2026-12-23, after recording to a card, a pull 2 s and 5 s after power-off
// left its Bluetooth silent until a restart, and a pull after 37 s did not
// (ble.md). So the device counts the wait down and buzzes when it is over.
volatile uint32_t g_camOffAt = 0;
bool g_swapReadySaid = false;
constexpr uint32_t SWAP_WAIT_MS = 30000;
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

// The saved camera's serial (NVS "serial", written by logCameraIdentity). It is
// the one identifier that survived the camera's address change on 2026-12-05:
// after a recovery on the camera the HERO11 turned up in pairing mode at a new
// address with no name in its advert - same serial. A camera at any
// address is accepted as ours only if its serial matches (see "Adopting").
char g_savedSerial[24] = "";

// Adopting: the saved camera was not heard, so a button press tries the
// strongest other GoPro and keeps it ONLY if its serial matches. Set by the
// scan, consumed by secureAndDiscover(). A camera whose serial did not match
// is remembered for this power-on and not tried again.
bool          g_verifyPending = false;
NimBLEAddress g_rejected[4];
int           g_rejectedCount = 0;

// Attempts in a row that heard no GoPro at all with a camera saved: not a
// refusal, silence. Two in a row and the screen stops saying "is it on?" and
// gives the fix that worked: after a battery pull the HERO11's radio stayed
// off behind a menu saying Wireless Connections On (2026-12-12). Turning it
// Off, restarting the camera and turning it On brought it back, pairing intact;
// toggling without the restart did not (2026-12-20). Cleared by a good link.
//
// Kept in NVS ("silent"): on 2026-12-20 the user restarted the device between
// attempts, so a RAM-only count never reached 2 and the fix never showed.
int g_silentStreak = 0;
int g_lastScanGopros = -1;   // GoPros heard by the last scan, -1 = no scan
constexpr int SILENT_HINT = 2;

void setSilentStreak(int n) {
  if (n > SILENT_HINT) n = SILENT_HINT;   // only the threshold matters; spare the flash
  if (n == g_silentStreak) return;
  g_silentStreak = n;
  Preferences p;
  p.begin("gopro", false);
  p.putUChar("silent", (uint8_t)n);
  p.end();
}

bool isRejected(const NimBLEAddress& a) {
  for (int i = 0; i < g_rejectedCount; i++) if (g_rejected[i] == a) return true;
  return false;
}

// HERO11 names itself "GoPro " + the last 4 digits of its serial ("GoPro 6763"
// / C3471325486763, /ble.log 2026-12-05). The advert does not always carry the
// name (pairing mode on 2026-12-05 had none), so the name is built from the
// serial instead of trusting whatever the scan caught.
bool nameFromSerial(char* out, size_t n) {
  const size_t len = strlen(g_hwSerial);
  if (len < 4) return false;
  snprintf(out, n, "GoPro %s", g_hwSerial + len - 4);
  return true;
}

void loadPeer() {
  Preferences p;
  p.begin("gopro", false);
  const String a = p.getString("addr", "");
  const uint8_t t = p.getUChar("type", 0);
  const String n = p.getString("name", "");
  const String s = p.getString("serial", "");
  g_silentStreak = p.getUChar("silent", 0);
  p.end();
  snprintf(g_savedSerial, sizeof(g_savedSerial), "%s", s.c_str());
  if (a.length() != 17) return;   // "aa:bb:cc:dd:ee:ff"
  g_peerAddr = NimBLEAddress(std::string(a.c_str()), t);
  g_havePeerAddr = true;
  g_peerSaved = true;
  snprintf(g_peer, sizeof(g_peer), "%s", n.c_str());
}

void savePeer() {
  Preferences p;
  p.begin("gopro", false);
  p.putString("addr", g_peerAddr.toString().c_str());
  p.putUChar("type", g_peerAddr.getType());
  p.putString("name", g_peer);
  p.end();
  g_peerSaved = true;
  linkLog("camera saved: %s(t%u) \"%s\"",
       g_peerAddr.toString().c_str(), g_peerAddr.getType(), g_peer);
}

// --- Key backup ---------------------------------------------------------------
// Our half of the bond with the camera can be deleted by a failure that may
// not be permanent:
// * NimBLE itself deletes it when the camera answers 0x206 "key missing"
//   (NimBLEClient.cpp, ENC_CHANGE) and retries as a fresh pairing.
// * We delete it on 0x23D (MIC failure, keys disagree) so a fresh pairing can
//   happen at all.
// If the camera only answered that way for a moment - booting after a battery
// swap, say - it still holds ITS key for us, we no longer hold ours, and a
// camera that is not in pairing mode refuses the fresh pairing. Then nothing
// short of resetting the camera's connections gets the link back, which is
// what happened at a game. So: a copy of our key records (ours and the
// camera's) is kept in NVS after every good link, and restored ONCE after a
// failure deleted them. If the restored key fails the same way, the camera
// really did lose it, and the restore is not retried until a link succeeds.
//
// The records are the stack's own struct, stored raw with their size; a build
// with a different struct layout sees a size mismatch and ignores the copy.
// Key bytes never go to the log.
bool readSec(const NimBLEAddress& a, ble_store_value_sec& our, ble_store_value_sec& peer) {
  ble_store_key_sec k{};
  k.peer_addr = *a.getBase();
  return ble_store_read_our_sec(&k, &our) == 0 && ble_store_read_peer_sec(&k, &peer) == 0;
}

void backupBond(const NimBLEAddress& a) {
  ble_store_value_sec our{}, peer{};
  if (!readSec(a, our, peer)) {
    linkLog("key backup: no key records for %s", a.toString().c_str());
    return;
  }
  Preferences p;
  p.begin("gopro", false);
  ble_store_value_sec oldOur{}, oldPeer{};
  const bool same =
      p.getBytesLength("bk_our") == sizeof(our) && p.getBytesLength("bk_peer") == sizeof(peer) &&
      p.getBytes("bk_our", &oldOur, sizeof(oldOur)) == sizeof(oldOur) &&
      p.getBytes("bk_peer", &oldPeer, sizeof(oldPeer)) == sizeof(oldPeer) &&
      memcmp(&oldOur, &our, sizeof(our)) == 0 && memcmp(&oldPeer, &peer, sizeof(peer)) == 0;
  if (!same) {
    p.putBytes("bk_our", &our, sizeof(our));
    p.putBytes("bk_peer", &peer, sizeof(peer));
    linkLog("key backup: saved (new key for %s)", a.toString().c_str());
  }
  p.end();
}

bool restoreBond(const NimBLEAddress& a) {
  ble_store_value_sec our{}, peer{};
  Preferences p;
  p.begin("gopro", true);
  const bool have =
      p.getBytesLength("bk_our") == sizeof(our) && p.getBytesLength("bk_peer") == sizeof(peer) &&
      p.getBytes("bk_our", &our, sizeof(our)) == sizeof(our) &&
      p.getBytes("bk_peer", &peer, sizeof(peer)) == sizeof(peer);
  p.end();
  if (!have) return false;
  if (memcmp(&peer.peer_addr, a.getBase(), sizeof(ble_addr_t)) != 0) return false;   // other camera
  const bool ok = ble_store_write_our_sec(&our) == 0 && ble_store_write_peer_sec(&peer) == 0;
  linkLog("key backup: restore for %s %s", a.toString().c_str(), ok ? "OK" : "FAILED");
  return ok;
}

bool hasBondBackup() {
  Preferences p;
  p.begin("gopro", true);
  const bool v = p.getBytesLength("bk_our") > 0;
  p.end();
  return v;
}

// Our key for the camera was deleted by a failure; restore it on the next
// attempt (once). Cleared by a good link and by forgetBonds().
volatile bool g_restoreArmed = false;
bool          g_restoreUsed  = false;

// One line for the state of the bond store - logged at stack-up, after every
// failure, and on forget, so a vanished key shows up in the log as a change.
void logBonds(const char* why) {
  if (!blecore::up()) return;
  const int n = NimBLEDevice::getNumBonds();
  char list[120];
  int k = 0;
  list[0] = '\0';
  for (int i = 0; i < n && k < (int)sizeof(list) - 24; i++) {
    k += snprintf(list + k, sizeof(list) - k, " %s", NimBLEDevice::getBondedAddress(i).toString().c_str());
  }
  linkLog("bonds (%s): %d [%s ] saved-cam-bonded=%d backup=%d", why, n, list,
       g_havePeerAddr ? (int)NimBLEDevice::isBonded(g_peerAddr) : -1, (int)hasBondBackup());
}

// Attempts in a row where the camera was THERE (answered a connect, or was
// heard in the scan) and still did not link. Three means the camera is
// refusing us, and the screen should say pairing mode rather than "turn the
// camera on". GoPro has an open firmware bug of exactly this shape (OpenGoPro
// issue #476: after a power cycle the camera ignores a bonded client until
// it is put back in pairing mode).
int g_refusedStreak = 0;
constexpr int REFUSED_HINT = 3;

// Link bookkeeping for the log.
uint32_t g_attempt        = 0;
bool     g_attemptByUser  = false;
uint32_t g_keepAliveFails = 0;

// HCI "remote user terminated", as NimBLE reports it (0x200 + 0x13). Seen
// on the HERO11 when its power button turns it off (/ble.log, 2026-12-05).
constexpr int REASON_CAMERA_ENDED = 0x213;

const char* reasonText(int r) {
  switch (r) {
    case 0x208: return "supervision timeout - out of range or camera died";
    case 0x213: return "camera ended the link (power off / sleep)";
    case 0x216: return "we ended the link";
    case 0x22A: return "different transaction collision";
    case 0x23B: return "unacceptable connection parameters";
    case 0x23D: return "MIC failure - keys disagree";
    case 0x23E: return "failed to establish";
    case 0x206: return "key missing";
    default:    return "";
  }
}

void clearPeer() {
  Preferences p;
  p.begin("gopro", false);
  p.clear();
  p.end();
  g_havePeerAddr = false;
  g_peerSaved = false;
  g_peer[0] = '\0';
  g_savedSerial[0] = '\0';
  g_rejectedCount = 0;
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
    if (g_state == READY) {
      linkLog("LINK DOWN reason=0x%X %s; up %lus, tags ok %lu, keepalive fails %lu",
           reason, reasonText(reason), (unsigned long)((millis() - g_linkUpAt) / 1000),
           (unsigned long)g_hiOk, (unsigned long)g_keepAliveFails);
    } else {
      linkLog("disconnect reason=0x%X %s (during %s)", reason, reasonText(reason), stateText());
    }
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
      g_state = IDLE;
      g_linkLost = true;   // consumed once by the launcher, becomes an alert buzz
      if (reason == REASON_CAMERA_ENDED) {
        // The camera closed the link itself: its power button, or sleep. Do
        // NOT auto-reconnect - a connect wakes a powered-off HERO11, and on
        // 2026-12-05 the device turned the camera back on 10 s after it was
        // switched off between periods. Wait for a button press instead.
        // The alert buzz still fires: a camera that shuts ITSELF down
        // (battery, heat) ends the link the same way, and that must be felt.
        // Out of range / battery pulled (0x208) is unaffected and retries.
        g_autoReconnect = false;
        g_swapReadySaid = false;
        g_camOffAt = millis() | 1;   // never 0
        setError("camera turned off");
        linkLog("camera ended the link: auto-reconnect off until a button press");
      } else {
        snprintf(g_error, sizeof(g_error), "link dropped (0x%X)", reason);
      }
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
    linkLog("auth: enc=%d bonded=%d authn=%d keysize=%u ota=%s(t%u) id=%s(t%u) mtu=%u",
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

  // Hardware info: a run of [len][value] fields - model number, model name,
  // board type, firmware, serial, AP SSID, AP MAC (OpenGoPro GetHardwareInfo).
  // Only stored here; the connect worker logs it (no NVS from this task).
  if (m[0] == CMD_GET_LOCAL_TIME) {
    if (m[1] != 0) return;
    g_dtLen = (uint8_t)((n - 2) < sizeof(g_dtRaw) ? (n - 2) : sizeof(g_dtRaw));
    memcpy(g_dtRaw, m + 2, g_dtLen);
    g_dtOk = true;
    return;
  }

  if (m[0] == CMD_GET_HW_INFO) {
    if (m[1] != 0) return;   // not ready yet - the worker polls again
    char* dst[] = { nullptr, g_hwModel, nullptr, g_hwFw, g_hwSerial };
    size_t i = 2;
    for (int field = 0; field < 5 && i < n; field++) {
      const uint8_t fl = m[i++];
      if (i + fl > n) break;
      if (field == 0) {
        g_hwModelNum = 0;
        for (uint8_t k = 0; k < fl && k < 4; k++) g_hwModelNum = (g_hwModelNum << 8) | m[i + k];
      } else if (dst[field]) {
        const size_t c = fl < 23 ? fl : 23;
        for (size_t k = 0; k < c; k++) {
          const char ch = (char)m[i + k];
          dst[field][k] = (ch >= 32 && ch < 127) ? ch : '?';
        }
        dst[field][c] = '\0';
      }
      i += fl;
    }
    g_hwOk = true;
    return;
  }

  bool retrying = false;
  if (m[0] == CMD_TAG_HILIGHT) {
    portENTER_CRITICAL(&g_tagMux);
    Pending p;
    if (pendPopOldest(p)) {
      if (m[1] == 0) {
        resolve(p, ACK_OK, 0);
      } else if (p.tries < HILIGHT_MAX_TRIES && millis() - p.pressedAt < HILIGHT_GIVEUP_MS) {
        // Refused - almost always "too soon". Back to the FRONT of the queue,
        // so it keeps its place ahead of later presses; pump() resends it
        // once the spacing allows. Still PENDING as far as anyone can tell.
        p.sentAt = 0;
        outPushFront(p);
        retrying = true;
      } else {
        resolve(p, ACK_REJECTED, m[1]);
      }
    }
    portEXIT_CRITICAL(&g_tagMux);
  }

  if (m[1] != 0 && !retrying) {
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
    case STATUS_ENCODING: {
      const Rec r = x ? REC_ACTIVE : REC_STOPPED;
      if (r != g_rec) {
        linkLog("camera %s", r == REC_ACTIVE ? "RECORDING" : "not recording");
        // On a stop, keep the counted-down figure until the camera gives a
        // fresh one, or the screen would jump back up to the old value.
        const int32_t left = effVideo();
        if (r == REC_STOPPED && g_rec == REC_ACTIVE && left >= 0) g_videoS = left;
        g_encS = 0;
        g_encBase = 0;
        g_lastVideoPoll = millis() - VIDEO_LEFT_POLL_MS + VIDEO_LEFT_SOON_MS;
      }
      g_rec = r;
      return;
    }
    case STATUS_ENC_SECONDS:
      if (g_rec == REC_ACTIVE && x < 0x7FFFFFFF) g_encS = (int32_t)x;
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
      // Should the camera ever refresh it mid-recording, count from there.
      if (before >= 0 && after != before && g_rec == REC_ACTIVE) g_encBase = g_encS;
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
  // Changes only - the 30 s poll of 35 would otherwise fill the log. Video time
  // left changes on every poll while recording, so it stays on serial only.
  if (before == after) return;
  if (id == STATUS_VIDEO_LEFT) Serial.printf("[gopro] status %u = %ld\n", id, (long)after);
  else                         linkLog("status %u = %ld", id, (long)after);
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
// without scanning. Returns false to fall through to a full scan. `seen` is
// set when the camera answered - it is there, whatever happens next.
bool reconnectDirect(bool& seen) {
  if (!g_havePeerAddr) return false;

  // A failure last time deleted our key for this camera (see "Key backup").
  // Put it back, once, before trying again.
  if (g_restoreArmed && !g_restoreUsed && !NimBLEDevice::isBonded(g_peerAddr)) {
    g_restoreArmed = false;
    if (restoreBond(g_peerAddr)) g_restoreUsed = true;
  }

  linkLog("attempt %lu (%s): direct connect to %s(t%u) bonded=%d",
       (unsigned long)g_attempt, g_attemptByUser ? "button" : "auto",
       g_peerAddr.toString().c_str(), g_peerAddr.getType(),
       (int)NimBLEDevice::isBonded(g_peerAddr));
  g_state = CONNECTING;
  if (!g_client) {
    g_client = NimBLEDevice::createClient();
    g_client->setClientCallbacks(&g_clientCB, false);
  }
  g_client->setConnectTimeout(6000);
  const uint32_t t0 = millis();
  if (g_client->connect(g_peerAddr)) {
    seen = true;
    return true;
  }
  linkLog("direct connect failed after %lums err=%d - scanning",
       (unsigned long)(millis() - t0), g_client->getLastError());
  return false;
}

// Was it the same camera, on the same firmware, as last time? Answers "did
// something change on the GoPro" without guessing.
void logCameraIdentity(int tries) {
  linkLog("camera ready after %d poll(s): model %lu \"%s\" fw %s serial %s",
       tries, (unsigned long)g_hwModelNum, g_hwModel, g_hwFw, g_hwSerial);
  Preferences p;
  p.begin("gopro", false);
  const String fw = p.getString("fw", "");
  const String sn = p.getString("serial", "");
  if (sn.length() && sn != g_hwSerial) linkLog("CAMERA CHANGED: serial %s -> %s", sn.c_str(), g_hwSerial);
  if (fw.length() && fw != g_hwFw)     linkLog("CAMERA FIRMWARE CHANGED: %s -> %s", fw.c_str(), g_hwFw);
  if (fw != g_hwFw)     p.putString("fw", g_hwFw);
  if (sn != g_hwSerial) p.putString("serial", g_hwSerial);
  p.end();
  snprintf(g_savedSerial, sizeof(g_savedSerial), "%s", g_hwSerial);
}

// Ask the camera for its clock and queue it for the device clock (applied by
// service() on the loop task - the RTC shares the I2C bus with touch and the
// IMU, which the loop owns). Runs on the connect worker, after READY.
//
// The camera's LOCAL time is what is copied, converted to UTC through the
// device's own TZ rule (config.h). Not through the camera's offset/DST bytes:
// the point is that the device's local column equals the camera's local
// timestamps, and GoPro has open bugs about how it applies UTC/DST
// (OpenGoPro issue #479). The camera's offset is logged for comparison.
void readCameraClock() {
  g_dtOk = false;
  write(g_chrCmd, TLV_GET_LOCAL_TIME, sizeof(TLV_GET_LOCAL_TIME));
  for (int w = 0; w < 40 && !g_dtOk; w++) vTaskDelay(pdMS_TO_TICKS(25));
  if (!g_dtOk) {
    linkLog("clock: camera did not answer Get Local Date Time");
    return;
  }
  char hex[3 * sizeof(g_dtRaw) + 1];
  int h = 0;
  for (uint8_t i = 0; i < g_dtLen; i++) h += snprintf(hex + h, sizeof(hex) - h, "%02X", g_dtRaw[i]);

  // Docs: [response_length][year u16][month][day][hour][min][sec][offset i16][is_dst].
  // Accept it with or without the leading length byte.
  const uint8_t* d = g_dtRaw;
  uint8_t len = g_dtLen;
  if (len >= 8 && d[0] == len - 1) { d++; len--; }
  if (len < 7) {
    linkLog("clock: reply too short (%u bytes: %s)", (unsigned)g_dtLen, hex);
    return;
  }
  struct tm t{};
  t.tm_year  = ((d[0] << 8) | d[1]) - 1900;
  t.tm_mon   = d[2] - 1;
  t.tm_mday  = d[3];
  t.tm_hour  = d[4];
  t.tm_min   = d[5];
  t.tm_sec   = d[6];
  t.tm_isdst = -1;   // let the TZ rule decide
  const int offMin = (len >= 9) ? (int16_t)((d[7] << 8) | d[8]) : 0;
  const int dst    = (len >= 10) ? d[9] : -1;

  if (t.tm_year + 1900 < 2025 || t.tm_year + 1900 > 2099 || t.tm_mon < 0 || t.tm_mon > 11) {
    linkLog("clock: camera time implausible (%s) - device clock left alone", hex);
    return;
  }
  const time_t epoch = mktime(&t);
  linkLog("clock: camera %04d-%02d-%02d %02d:%02d:%02d local (offset %d min, dst %d) raw %s",
          d[0] << 8 | d[1], d[2], d[3], d[4], d[5], d[6], offMin, dst, hex);
  g_clockTo = epoch;
  g_clockPending = true;
}

// Loop task: apply a camera time queued by readCameraClock().
void applyCameraClock() {
  if (!g_clockPending) return;
  g_clockPending = false;
  const time_t before = time(nullptr);
  const long diff = (long)(g_clockTo - before);
  if (diff > -CLOCK_SET_MIN_DIFF_S && diff < CLOCK_SET_MIN_DIFF_S) {
    linkLog("clock: device already matches the camera (%+lds)", diff);
    return;
  }
  struct timeval tv = { g_clockTo, 0 };
  settimeofday(&tv, nullptr);
  struct tm utc;
  gmtime_r(&g_clockTo, &utc);
  M5.Rtc.setDateTime(&utc);   // the RTC holds UTC - see CLAUDE.md, clock traps
  struct tm was;
  localtime_r(&before, &was);
  char w[24];
  strftime(w, sizeof(w), "%Y-%m-%d %H:%M:%S", &was);
  linkLog("clock: device set from camera (was %s local, off by %+lds)", w, diff);
}

// Shared tail: secure the link and resolve characteristics. Used by both the
// direct reconnect and the full scan path, so the security step cannot be
// accidentally skipped on one of them.
bool secureAndDiscover() {
  g_state = SECURING;
  const NimBLEAddress peer = g_client->getPeerAddress();
  const bool bondedBefore = NimBLEDevice::isBonded(peer);
  const uint32_t t0 = millis();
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
    // Both deletions are undone once by the key backup, in case the camera
    // only said so for a moment.
    const int err = g_client->getLastError();
    const bool keyMismatch  = (err == 0x23D);
    const bool needsPairing = (err == 0x206) || keyMismatch || (err >= 0x500 && err < 0x600);
    linkLog("secure FAILED err=0x%X %s after %lums peer=%s bonded %d->%d -> %s",
         err, reasonText(err), (unsigned long)(millis() - t0), peer.toString().c_str(),
         (int)bondedBefore, (int)NimBLEDevice::isBonded(peer),
         needsPairing ? "needs pairing mode" : "transient, will retry");
    if (keyMismatch && NimBLEDevice::isBonded(peer)) {
      NimBLEDevice::deleteBond(peer);
      linkLog("deleted the stale bond for this camera only");
    }
    if (bondedBefore && !NimBLEDevice::isBonded(peer)) {
      if (!g_restoreUsed) {
        g_restoreArmed = true;
        linkLog("our key for the camera is gone; the backup is tried on the next attempt");
      } else {
        linkLog("our key is gone AGAIN after a restore - the camera really lost it");
      }
    }
    logBonds("after secure failure");
    g_needsPairing = needsPairing;
    if (needsPairing) {
      setError("camera refused us - pairing mode");
    } else {
      snprintf(g_error, sizeof(g_error), "pairing failed (0x%X) - retrying", err);
    }
    g_client->disconnect();
    return false;
  }
  linkLog("secure OK in %lums (bonded before=%d)", (unsigned long)(millis() - t0), (int)bondedBefore);

  NimBLERemoteService* svc = g_client->getService(SVC_CONTROL_QUERY);
  if (!svc) {
    setError("no FEA6 service");
    linkLog("service discovery: no FEA6 service");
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
    linkLog("service discovery: no command characteristic");
    g_client->disconnect();
    return false;
  }
  // A half-received message from a previous link must not prefix this one.
  g_accCmd.active = false;
  g_accQuery.active = false;
  // GoPro does not cache subscriptions across links; they are redone every time.
  const bool subCmd = resp  && resp->subscribe(true, onNotify);
  const bool subQry = qresp && qresp->subscribe(true, onQueryNotify);
  linkLog("LINKED: peer=%s(t%u) name=\"%s\" cmd=%d set=%d query=%d sub-resp=%d sub-qresp=%d",
       peer.toString().c_str(), peer.getType(), g_peer,
       g_chrCmd != nullptr, g_chrSet != nullptr, g_chrQuery != nullptr, (int)subCmd, (int)subQry);

  // A camera at an address other than the saved one is not ours until its
  // serial says so (see "Adopting"). Nothing below may be saved before that -
  // not the address, not the key backup, not the serial.
  const bool adopting = g_verifyPending;
  g_verifyPending = false;
  const bool autoBefore = g_autoReconnect;

  g_lastKeepAlive = millis();
  g_autoReconnect = true;
  g_rec = REC_UNKNOWN;   // until the camera answers, we do not know
  resetHealth();
  g_hiAck = ACK_NONE;
  g_lastVideoPoll = millis();   // the registration reply carries 35 already
  g_linkUpAt = millis();
  g_keepAliveFails = 0;
  g_state = READY;

  // Wait for the camera to say it is ready (see TLV_GET_HW_INFO). Must come
  // after g_state=READY because write() refuses anything else. A camera that
  // never answers does not stop the link - tags may still work - but it is
  // logged, because that is the kind of camera that ignores what comes next.
  g_hwOk = false;
  g_hwSerial[0] = '\0';   // a stale serial from the last link must not pass the check
  int tries = 0;
  while (!g_hwOk && tries < HW_READY_TRIES && g_state == READY) {
    tries++;
    write(g_chrCmd, TLV_GET_HW_INFO, sizeof(TLV_GET_HW_INFO));
    for (uint32_t w = 0; w < HW_READY_WAIT_MS && !g_hwOk; w += 25) vTaskDelay(pdMS_TO_TICKS(25));
  }

  if (adopting) {
    if (!g_hwOk || strcmp(g_hwSerial, g_savedSerial) != 0) {
      linkLog("NOT OUR CAMERA: %s serial \"%s\" (saved camera is %s) - dropped, our bond for it deleted",
              peer.toString().c_str(), g_hwOk ? g_hwSerial : "no answer", g_savedSerial);
      g_state = SECURING;   // so the disconnect is not reported as a lost link
      g_autoReconnect = autoBefore;
      g_client->disconnect();
      for (int w = 0; w < 40 && g_client->isConnected(); w++) vTaskDelay(pdMS_TO_TICKS(25));
      if (NimBLEDevice::isBonded(peer)) NimBLEDevice::deleteBond(peer);
      if (g_rejectedCount < (int)(sizeof(g_rejected) / sizeof(g_rejected[0]))) {
        g_rejected[g_rejectedCount++] = peer;
      }
      setError("another camera - not ours");
      return false;
    }
    linkLog("ADDRESS CHANGED: camera serial %s moved %s -> %s - adopted",
            g_hwSerial, g_peerAddr.toString().c_str(), peer.toString().c_str());
    // The old address's bond can never be used again; free its slot (the
    // store holds only 3).
    if (g_havePeerAddr && !(g_peerAddr == peer) && NimBLEDevice::isBonded(g_peerAddr)) {
      NimBLEDevice::deleteBond(g_peerAddr);
      linkLog("deleted the bond for the old address %s", g_peerAddr.toString().c_str());
    }
  }

  g_needsPairing  = false;
  g_refusedStreak = 0;
  setSilentStreak(0);
  g_restoreArmed  = false;
  g_restoreUsed   = false;
  bool changed = !g_havePeerAddr || !(peer == g_peerAddr);
  char derived[32];
  if (g_hwOk && nameFromSerial(derived, sizeof(derived)) && strcmp(derived, g_peer) != 0) {
    linkLog("camera name \"%s\" -> \"%s\" (from serial)", g_peer, derived);
    snprintf(g_peer, sizeof(g_peer), "%s", derived);
    changed = true;
  }
  g_havePeerAddr = true;
  g_peerAddr = peer;
  if (changed || !g_peerSaved) savePeer();
  backupBond(peer);

  if (g_hwOk) logCameraIdentity(tries);
  else        linkLog("camera did not answer Get Hardware Info in %d polls - continuing", tries);

  // Subscribe to recording state and camera health. The camera answers
  // immediately with the current values and then pushes every change, so this
  // one write is the whole mechanism - if it fails we simply stay UNKNOWN,
  // which is honest.
  if (!write(g_chrQuery, TLV_REG_STATUSES, sizeof(TLV_REG_STATUSES))) {
    linkLog("status registration write failed");
  }
  readCameraClock();
#if GOPRO_PROBE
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

// Slow path: scan, pick the saved camera (or, with none saved, the first
// GoPro), connect, secure.
bool scanAndConnect(bool& seen) {
  // Keep a saved camera's name for the screen; only a fresh pair starts blank.
  if (!g_havePeerAddr) g_peer[0] = '\0';
  g_state = SCANNING;
  NimBLEScan* scan = NimBLEDevice::getScan();
  scan->setActiveScan(true);
  scan->setInterval(100);
  scan->setWindow(99);
  NimBLEScanResults results = scan->getResults(SCAN_SECONDS * 1000, false);

  const NimBLEAdvertisedDevice* target = nullptr;
  bool byName = false;
  int gopros = 0;
  // Best other GoPro for adopting (see "Adopting"): an identity hint that
  // matches the saved serial beats pairing mode, which beats signal strength.
  const NimBLEAdvertisedDevice* adopt = nullptr;
  int adoptScore = -1;
  for (int i = 0; i < results.getCount(); i++) {
    const NimBLEAdvertisedDevice* d = results.getDevice(i);
    // GoPro advertises the FEA6 control service. Fall back to the name, since
    // some models only put the service UUID in the scan response.
    const bool svc  = d->isAdvertisingService(SVC_CONTROL_QUERY);
    const bool name = d->getName().rfind("GoPro", 0) == 0;
    if (!svc && !name) {
      // Diagnostic (2026-12-12): after a battery pull the HERO11 was ON, even
      // in pairing mode, and the scan counted 0 GoPros. Log every strong
      // non-GoPro device so a camera advertising in a form this filter
      // misses shows up. A camera next to the device reads about -40..-60.
      if (d->getRSSI() >= -60) {
        const std::string m = d->getManufacturerData();
        char hex[3 * 12 + 1] = "";
        for (size_t k = 0; k < m.size() && k < 12; k++) snprintf(hex + 3 * k, 4, "%02X ", (uint8_t)m[k]);
        char uu[64] = "";
        int uk = 0;
        for (int s = 0; s < (int)d->getServiceUUIDCount() && uk < (int)sizeof(uu) - 12; s++) {
          uk += snprintf(uu + uk, sizeof(uu) - uk, "%s ", d->getServiceUUID(s).toString().c_str());
        }
        linkLog("  near %s(t%u) \"%s\" rssi=%d conn=%d mfr[%u] %s uuids: %s",
                d->getAddress().toString().c_str(), d->getAddress().getType(), d->getName().c_str(),
                d->getRSSI(), (int)d->isConnectable(), (unsigned)m.size(), hex, uu);
      }
      continue;
    }
    gopros++;

    // What the camera says about itself, from GoPro's own parser
    // (OpenGoPro demos/kotlin/.../GpBleAdvertisement.kt, read 2026-12-12).
    // Manufacturer data, after the 2-byte company ID NimBLE leaves on:
    //   [0] schema  [1] status: bit0 awake, bit1 Wi-Fi AP, bit2 PAIRING MODE
    //   [2] camera id (58 = HERO11, serial prefix "C347")  [3] capabilities
    //   [5..10] "ID hash": in GoPro's code the serial's middle 6 characters
    //   WHEN they decode as text (their own test vector is binary - so a hint,
    //   never proof)  [11] media offload
    // FEA6 service data (scan response): [0..3] AP MAC part, [4..7] the
    // serial's LAST 4 characters as ASCII.
    // The full serial read after connecting is still the only proof.
    const std::string mfr = d->getManufacturerData();
    const std::string sd  = d->getServiceData(SVC_CONTROL_QUERY);
    const uint8_t* mp = (const uint8_t*)mfr.data() + 2;
    const bool haveMfr = mfr.size() >= 2 + 12;
    const bool pairing = haveMfr && (mp[1] & 0x04);
    char last4[5] = "";
    if (sd.size() >= 8) {
      for (int k = 0; k < 4; k++) last4[k] = (sd[4 + k] >= 32 && sd[4 + k] < 127) ? sd[4 + k] : '?';
      last4[4] = '\0';
    }
    char hashTxt[7] = "";
    bool hashIsText = haveMfr;
    for (int k = 0; haveMfr && k < 6; k++) {
      const uint8_t c = mp[5 + k];
      if (c < 32 || c >= 127) hashIsText = false;
      hashTxt[k] = (char)c;
    }
    hashTxt[hashIsText ? 6 : 0] = '\0';
    // Identity hint against the saved serial: +1 matches, -1 contradicts, 0 unknown.
    int hint = 0;
    const size_t sl = strlen(g_savedSerial);
    if (sl >= 4 && last4[0]) hint = strcmp(last4, g_savedSerial + sl - 4) == 0 ? 1 : -1;
    if (hint >= 0 && sl >= 10 && hashTxt[0]) hint = strncmp(hashTxt, g_savedSerial + 4, 6) == 0 ? 1 : -1;
    // Once a camera is saved, ONLY that camera. Connecting happens on a button
    // press and on auto-reconnect, and at a rink full of other parents'
    // GoPros "the first one heard" would try to pair with a stranger's camera,
    // fail, and look exactly like a broken bond. Pairing a different camera
    // means Forget first, which clears the saved one.
    //
    // One exception: the saved camera's NAME ("GoPro 1234" - the last digits
    // of its serial) at a NEW address. The HERO11's address has been stable
    // across reboots, but a static random address is allowed to change at
    // power-up (a battery pull kept it, 2026-12-12). If it ever does change,
    // the address-only rule would lock the device out of its own camera for
    // good; following the name, and logging it loudly, does not. Another
    // camera cannot pass this: its name carries different digits.
    const bool addrMatch = !g_havePeerAddr || d->getAddress() == g_peerAddr;
    const bool nameMatch = g_havePeerAddr && !addrMatch && strncmp(g_peer, "GoPro", 5) == 0 &&
                           d->getName() == g_peer;
    const bool take = !target && (addrMatch || nameMatch);
    linkLog("  candidate %s(t%u) \"%s\" rssi=%d fea6=%d%s",
         d->getAddress().toString().c_str(), d->getAddress().getType(),
         d->getName().c_str(), d->getRSSI(), svc,
         take ? (nameMatch ? "  <- SAVED NAME AT A NEW ADDRESS, taken" : "  <- taken")
              : (addrMatch || nameMatch ? "" : "  (not the saved camera)"));
    {
      char hex[3 * 16 + 1] = "";
      for (size_t k = 0; k < mfr.size() && k < 16; k++) snprintf(hex + 3 * k, 4, "%02X ", (uint8_t)mfr[k]);
      linkLog("    adv: mfr[%u] %s| pairing=%d cam=%d hash=\"%s\" last4=\"%s\" sd[%u] hint=%d",
              (unsigned)mfr.size(), hex, (int)pairing, haveMfr ? mp[2] : -1, hashTxt, last4,
              (unsigned)sd.size(), hint);
    }
    if (take) {
      target = d;
      byName = nameMatch;
    } else if (g_havePeerAddr && !addrMatch && hint >= 0 && !isRejected(d->getAddress())) {
      const int score = (hint > 0 ? 2000 : 0) + (pairing ? 1000 : 0) + (d->getRSSI() + 200);
      if (score > adoptScore) {
        adopt = d;
        adoptScore = score;
      }
    }
  }
  linkLog("scan: %d devices, %d GoPro", results.getCount(), gopros);
  g_lastScanGopros = gopros;

  // Adopting. The saved camera was not heard at its address, but another
  // GoPro was. On 2026-12-05 the HERO11 came back at a new address with no
  // name (after a recovery on the camera), and only Forget + a fresh pair
  // recovered it. So try
  // the best other GoPro and keep it only if its full serial matches the
  // saved one (checked in secureAndDiscover before anything is saved).
  // Only on a button press - unless its advert already names our serial - so
  // auto-reconnect mid-game never pairs with a stranger's camera in pairing
  // mode. A camera whose advert contradicts our serial is never tried.
  if (!target && adopt && g_savedSerial[0] && (g_attemptByUser || adoptScore >= 2000)) {
    target = adopt;
    g_verifyPending = true;
    linkLog("saved camera not heard; trying %s - kept only if its serial is %s",
            adopt->getAddress().toString().c_str(), g_savedSerial);
  }
  // The name fallback is verified the same way, now that the serial is known.
  if (target && byName && g_savedSerial[0]) g_verifyPending = true;

  if (!target) {
    setError(g_havePeerAddr ? "camera not found - is it on?"
                            : "no GoPro found - is it in pairing mode?");
    g_state = FAILED;
    scan->clearResults();
    return false;
  }
  seen = true;
  if (byName) {
    linkLog("ADDRESS CHANGED: saved camera \"%s\" was %s, now %s", g_peer,
         g_peerAddr.toString().c_str(), target->getAddress().toString().c_str());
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

  const uint32_t t0 = millis();
  if (!g_client->connect(target)) {
    linkLog("connect to %s failed after %lums err=%d", target->getAddress().toString().c_str(),
         (unsigned long)(millis() - t0), g_client->getLastError());
    setError("connect failed");
    g_state = FAILED;
    scan->clearResults();
    return false;
  }
  scan->clearResults();

  // THE step that cannot be skipped. Without an encrypted link the camera
  // accepts writes and ignores them.
  if (!secureAndDiscover()) {
    g_state = FAILED;
    return false;
  }
  return true;
}

void connectTask(void*) {
  g_taskBusy = true;
  g_error[0] = '\0';
  g_attempt++;
  const uint32_t t0 = millis();

  bool seen = false;
  bool linked = false;
  g_verifyPending = false;
  g_lastScanGopros = -1;
  if (!g_havePeerAddr) {
    linkLog("attempt %lu (%s): no saved camera - scanning for one in pairing mode",
         (unsigned long)g_attempt, g_attemptByUser ? "button" : "auto");
  }
  // Try the cheap path first.
  if (reconnectDirect(seen)) linked = secureAndDiscover();
  if (!linked) linked = scanAndConnect(seen);

  if (!linked) {
    // Seen but not linked, attempt after attempt: the camera is refusing us,
    // and "turn the camera on" is the wrong advice. Not seen at all (off, out
    // of range, battery out) does not count either way.
    if (seen) g_refusedStreak++;
    if (g_refusedStreak >= REFUSED_HINT && !g_needsPairing) {
      g_needsPairing = true;
      setError("camera refusing us - pairing mode");
    }
    // Heard nothing at all, with a camera saved: silence, not refusal. The
    // refused streak never moves for this (2026-12-05: four empty scans, the
    // screen kept saying "is it on?"), so count it separately.
    if (g_havePeerAddr && !seen && g_lastScanGopros == 0) {
      setSilentStreak(g_silentStreak + 1);
      if (g_silentStreak >= SILENT_HINT) setError("camera not heard - see screen");
    } else {
      setSilentStreak(0);
    }
    linkLog("attempt %lu FAILED in %lus: %s (camera seen=%d, refused streak %d)",
         (unsigned long)g_attempt, (unsigned long)((millis() - t0) / 1000), g_error,
         (int)seen, g_refusedStreak);
  }
  g_attemptByUser = false;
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
    linkLog("health alert: batt=%d video=%lds storage=%d hot=%d cold=%d",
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
  // Our own address too: if it ever changed, the camera would not know us.
  linkLog("stack up: own addr %s", NimBLEDevice::getAddress().toString().c_str());
  logBonds("stack up");
}

void bootLog() {
  Preferences p;
  p.begin("gplog", false);
  g_boot = p.getUInt("boot", 0) + 1;
  p.putUInt("boot", g_boot);
  p.end();
  {
    // Left behind by the build that connected at power-on; nothing reads it now.
    Preferences g;
    g.begin("gopro", false);
    if (g.isKey("paused")) g.remove("paused");
    g.end();
  }
  loadPeer();

  // The reset reason separates "double-pressed the power button" (POWERON)
  // from a crash (PANIC / *WDT) or a sagging battery (BROWNOUT) - and a crash
  // mid-game looks exactly like a link drop from the bench.
  const char* why = "?";
  switch (esp_reset_reason()) {
    case ESP_RST_POWERON:   why = "power-on"; break;
    case ESP_RST_SW:        why = "software restart"; break;
    case ESP_RST_PANIC:     why = "CRASH (panic)"; break;
    case ESP_RST_INT_WDT:   why = "CRASH (interrupt watchdog)"; break;
    case ESP_RST_TASK_WDT:  why = "CRASH (task watchdog)"; break;
    case ESP_RST_WDT:       why = "CRASH (watchdog)"; break;
    case ESP_RST_BROWNOUT:  why = "BROWNOUT (battery sag)"; break;
    case ESP_RST_DEEPSLEEP: why = "deep sleep wake"; break;
    case ESP_RST_USB:       why = "USB reset"; break;
    default: break;
  }
  linkLog("=== BOOT %lu (%s), build %s %s; saved camera: %s(t%u) \"%s\"",
       (unsigned long)g_boot, why, __DATE__, __TIME__,
       g_havePeerAddr ? g_peerAddr.toString().c_str() : "none",
       g_havePeerAddr ? g_peerAddr.getType() : 0, g_peer);
  flushLog();
}

void serialInfo() {
  Serial.printf("BLEINFO state=%s error=\"%s\" saved=%s(t%u) \"%s\" auto=%d needsPairing=%d "
                "refusedStreak=%d restoreArmed=%d restoreUsed=%d backup=%d boot=%lu\n",
                stateText(), g_error,
                g_havePeerAddr ? g_peerAddr.toString().c_str() : "none",
                g_havePeerAddr ? g_peerAddr.getType() : 0, g_peer,
                (int)g_autoReconnect, (int)g_needsPairing, g_refusedStreak,
                (int)g_restoreArmed, (int)g_restoreUsed, (int)hasBondBackup(),
                (unsigned long)g_boot);
  if (!blecore::up()) {
    Serial.println("BLEINFO stack down - open the GoPro app to list bonds");
    return;
  }
  Serial.printf("BLEINFO own addr %s\n", NimBLEDevice::getAddress().toString().c_str());
  const int n = NimBLEDevice::getNumBonds();
  for (int i = 0; i < n; i++) {
    Serial.printf("BLEINFO bond %d: %s\n", i, NimBLEDevice::getBondedAddress(i).toString().c_str());
  }
  Serial.printf("BLEINFO camera fw %s serial %s\n", g_hwFw, g_hwSerial);
}

bool hasSavedCamera() { return g_havePeerAddr; }
bool needsPairing()   { return g_needsPairing; }
// The count survives a restart, so also require that the latest attempt of THIS
// power-on heard nothing: a fresh boot first says "turn the camera on".
bool cameraSilent()   {
  return g_silentStreak >= SILENT_HINT && g_lastScanGopros == 0 && g_state != READY;
}
uint32_t bootNumber()  { return g_boot; }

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
  g_attemptByUser = true;
  g_camOffAt = 0;             // reconnecting wakes the camera: no wait left to show
  g_lastAttempt = millis();   // the next auto retry counts from this one
  xTaskCreate(connectTask, "gopro", 8192, nullptr, 4, nullptr);
}

void disconnect() {
  // An explicit disconnect must stick. Without clearing this, service() would
  // reconnect within seconds and the button would appear not to work.
  // The link summary is written HERE for a user disconnect: by the time the
  // disconnect callback runs, the state is no longer READY and it would not.
  if (g_state == READY) {
    linkLog("user: disconnect; link was up %lus, tags ok %lu, keepalive fails %lu",
            (unsigned long)((millis() - g_linkUpAt) / 1000), (unsigned long)g_hiOk,
            (unsigned long)g_keepAliveFails);
  } else {
    linkLog("user: disconnect (was %s)", stateText());
  }
  g_autoReconnect = false;
  g_linkLost = false;
  if (g_client && g_client->isConnected()) g_client->disconnect();
  g_rec = REC_UNKNOWN;
  resetHealth();
  g_state = g_stackUp ? IDLE : OFF;
}

void forgetBonds() {
  disconnect();
  linkLog("user: FORGET camera \"%s\" - saved camera, bonds and key backup cleared", g_peer);
  clearPeer();   // also clears the key backup and fw/serial (same namespace)
  NimBLEDevice::deleteAllBonds();
  g_restoreArmed = false;
  g_restoreUsed = false;
  g_needsPairing = false;
  g_refusedStreak = 0;
  g_silentStreak = 0;
  logBonds("after forget");
  setError("bonds cleared");
}

bool autoReconnectEnabled() { return g_autoReconnect; }

int swapWaitSeconds() {
  const uint32_t off = g_camOffAt;
  if (!off) return -1;
  const uint32_t gone = millis() - off;
  // Signed: `off` is rounded up to odd, so it can be 1 ms ahead of millis().
  if ((int32_t)gone < 0) return SWAP_WAIT_MS / 1000;
  return gone >= SWAP_WAIT_MS ? 0 : (int)((SWAP_WAIT_MS - gone + 999) / 1000);
}

bool takeSwapReadyEvent() {
  if (g_swapReadySaid || swapWaitSeconds() != 0) return false;
  g_swapReadySaid = true;
  return true;
}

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
    // A known camera is not "ready to pair" - that sends you to the camera's
    // pairing menu, which is the wrong fix for a camera that is merely off.
    case IDLE:       return g_havePeerAddr ? "NOT CONNECTED" : "READY TO PAIR";
    case SCANNING:   return "SCANNING";
    case CONNECTING: return "CONNECTING";
    case SECURING:   return "PAIRING";
    case READY:      return "CONNECTED";
    case FAILED:     return "FAILED";
  }
  return "?";
}

// Send the next queued HiLight if the camera will take it now: one per call,
// at most one per HILIGHT_SPACING_MS since the last attempt (see "HiLight
// pacing and retry"). Loop task only - write() blocks for a BLE round trip.
static void pumpHilights() {
  if (g_state != READY) return;
  const uint32_t now = millis();
  Pending p;
  portENTER_CRITICAL(&g_tagMux);
  // Too old to be worth a marker: give up on it without sending.
  while (g_outN && now - g_out[g_outHead].pressedAt >= HILIGHT_GIVEUP_MS) {
    outPopFront(p);
    resolve(p, p.tries ? ACK_REJECTED : ACK_TIMEOUT, p.tries ? 1 : 0);
  }
  const bool go = g_outN && (!g_anyAttempt || now - g_lastAttemptAt >= HILIGHT_SPACING_MS);
  if (go) {
    outPopFront(p);
    p.sentAt = now;
    p.tries++;
    // Into `pend` BEFORE the write: the answer can arrive before
    // writeValue() returns (the NimBLE host task outranks this one).
    pendPush(p);
    g_lastAttemptAt = now;
    g_anyAttempt = true;
  }
  portEXIT_CRITICAL(&g_tagMux);
  if (!go) return;
  if (p.tries > 1) linkLog("hilight %lu: retry %u", (unsigned long)p.id, (unsigned)p.tries);

  if (!write(g_chrCmd, TLV_HILIGHT, sizeof(TLV_HILIGHT))) {
    // Never left the device, so no answer will come for this attempt.
    portENTER_CRITICAL(&g_tagMux);
    pendDropNewest();
    resolve(p, ACK_TIMEOUT, 0);
    portEXIT_CRITICAL(&g_tagMux);
  }
}

bool hilight(uint32_t* tagId, uint32_t* sentMs) {
  if (g_state != READY || !g_chrCmd) return false;   // nothing queued
  const uint32_t now = millis();
  portENTER_CRITICAL(&g_tagMux);
  const uint32_t id = ++g_tagSeq;
  outPushBack({id, 0, now, 0, tagId != nullptr});
  portEXIT_CRITICAL(&g_tagMux);
  if (tagId) *tagId = id;
  if (sentMs) *sentMs = now;   // the PRESS; the TAG row carries the send that landed

  // PENDING until the tag's final answer. Stamped here, before any write, so
  // a fast answer can never be overwritten by a late "still waiting".
  g_hiStatus = 0;
  g_hiAck    = ACK_PENDING;
  pumpHilights();   // sends now unless the camera's spacing says wait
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
  applyCameraClock();   // before flushLog, so its line goes out this pass
  flushLog();   // first, and whatever the link is doing - see "Link log"
  if (!g_stackUp || g_taskBusy) return;

  pumpHilights();   // queued / retried tags go out as the spacing allows

  // A HiLight the camera never answered is a lost tag, and silence is exactly
  // what it looks like from here - so it has to be turned into a result. Only
  // the oldest can have expired first, since they were sent in order.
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
      if (g_rec == REC_ACTIVE) {   // the previous answer; serial only
        Serial.printf("[gopro] video left: camera says %ld s, %ld s recorded -> %ld s\n",
                      (long)g_videoS, (long)g_encS, (long)effVideo());
      }
    }
    if (now - g_lastKeepAlive < KEEPALIVE_INTERVAL_MS) return;
    g_lastKeepAlive = now;
    if (!write(g_chrSet, TLV_KEEPALIVE, sizeof(TLV_KEEPALIVE))) {
      // The first failure on a link is logged; the count is in LINK DOWN.
      if (g_keepAliveFails++ == 0) linkLog("keep-alive write failed");
    }
    return;
  }

  // Camera asleep, out of range, or the link glitched: keep trying, quietly.
  // Counting must never wait on BLE, so this is entirely in the background.
  if (!g_autoReconnect) return;
  if (g_state != IDLE && g_state != FAILED) return;
  if (millis() - g_lastAttempt < RECONNECT_INTERVAL_MS) return;
  g_lastAttempt = millis();
  xTaskCreate(connectTask, "gopro", 8192, nullptr, 4, nullptr);
}

}  // namespace gopro
