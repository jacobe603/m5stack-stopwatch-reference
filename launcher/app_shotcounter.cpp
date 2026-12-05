// Hockey goalie shot counter, two goalies, orientation-selected.
//
// Operated by a coach or parent on the bench who is WATCHING THE GAME, not the
// device. That single constraint drives everything here:
//
//   - Counting is on the physical buttons, never on touch. A target you cannot
//     see and cannot feel is a target you miss.
//   - Every logged event confirms with a distinct haptic pattern, so a press
//     can be trusted without looking.
//   - Counters hit NVS on EVERY event. The power button is wired to the PMIC,
//     so the firmware gets no shutdown warning - see power-management.md.
//
// --- Two goalies, selected by which way the screen faces --------------------
//
//   Screen UP    -> HOME  (the goalie you came to watch). Big on the display.
//   Screen DOWN  -> OPP   (the other team's goalie). Shown small, always.
//
// Flipping your hand over switches which counter the buttons feed. Face down
// you cannot see the screen at all, so the switch confirms with a mirror-image
// haptic (LONG-short for HOME, short-LONG for OPP) and every press keeps its
// usual pattern. The display layout NEVER changes - HOME stays big - so
// glancing back always shows the same thing in the same place.
//
// The switch needs both a wide dead band and a dwell time. Without them,
// setting the device down on the bench or picking it up would silently move
// shots onto the wrong goalie, and a miscount you did not notice is worse than
// no count at all.
//
// --- Time of possession -----------------------------------------------------
//
// The same flip also splits playing time between the teams, so possession
// costs the operator no extra input. Screen UP means my goalie is under
// pressure, which means THE OTHER TEAM has the puck; screen DOWN means we are
// attacking. It accrues only while the session clock runs, so whistles do not
// land on either side.
//
// It is only as good as the flipping: the orientation switch needs a 500 ms
// dwell before it takes, so each change of possession is credited to the
// previous side for up to half a second. That bias is symmetric and roughly
// cancels over a period, but a stretch of play where the device is not being
// turned is simply not being measured.
//
// --- Advanced features: a Settings toggle, OFF by default ------------------
//
// With ADVANCED SHOT COUNTER off (sys/scadv = false), the app counts YOUR
// goalie only: the orientation switch is not polled, possession does not
// accrue, and the possession row and the opponent block are not drawn. Every
// shot still counts, logs and fires a HiLight exactly as before. The flag is
// read on entry, so changing it in Settings takes effect next time the app
// opens. Counts already recorded for OPP are kept, just not shown.
//
// Controls (identical in both modes):
//   BtnA (left / thumb)        click -> SAVE   hold -> REMOVE a save
//   BtnB (right / forefinger)  click -> GOAL   hold -> REMOVE a goal
//   Both buttons held                          -> exit to launcher
//   Touch upper third                          -> pause / resume the clock

#include "apps.h"
#include "ui.h"
#include "gopro.h"
#include "logfile.h"
#include "shots.h"
#include <Preferences.h>

namespace {

constexpr uint8_t EV_SAVE = 0;
constexpr uint8_t EV_GOAL = 1;
constexpr uint8_t MAX_LOG = 48;   // per team; counters are not limited by it

constexpr uint8_t TEAM_HOME = 0;
constexpr uint8_t TEAM_OPP  = 1;

// Orientation thresholds. az is in g, +1.0 face up (verified on hardware).
// The gap between them is deliberate hysteresis: anything between -0.6 and
// +0.6 g holds the current mode, so the device has to be decisively one way up.
constexpr float ORIENT_UP    =  0.60f;
constexpr float ORIENT_DOWN  = -0.60f;
constexpr uint32_t ORIENT_DWELL_MS = 500;   // must hold the new attitude
constexpr uint32_t ORIENT_POLL_MS  = 100;

// Possession buckets. The flip that picks the goalie already says who has the
// puck, so this needs no extra input: if my goalie is under pressure (screen
// up), the other team has it. Indices are deliberately NOT the TEAM_* ones -
// possession is credited to the opposite side from the goalie being counted,
// and reusing the same index would make that inversion invisible.
constexpr uint8_t POSS_US   = 0;   // my team attacking   - screen DOWN
constexpr uint8_t POSS_THEM = 1;   // my goalie pressured - screen UP

struct Persist {
  uint8_t  version;
  uint16_t saves[2];
  uint16_t goals[2];
  uint32_t elapsedMs;
  uint32_t possMs[2];    // time of possession, indexed by POSS_*
  uint8_t  logN[2];
  uint8_t  log[2][MAX_LOG];
};

constexpr uint8_t PERSIST_VERSION = 3;

Preferences prefs;
Persist  g_st{};
uint8_t  g_team = TEAM_HOME;

// Path of this session's CSV on FFat, "" until the first event opens one.
// Kept in NVS too, so re-entering the app resumes the same file.
char     g_logPath[48] = "";

bool     g_advanced  = false;   // Settings: flip-to-switch + possession

bool     g_running   = false;
uint32_t g_runStart  = 0;

bool     g_prompt = false;
bool     g_dirty  = true;
// Loaded from NVS once per boot, by shots::begin() - the session is shared
// with the GoPro app, so it must not be re-read (and its running clock reset)
// every time this screen opens.
bool     g_loaded = false;
// Something was done to the session this boot (a shot, an undo, or the
// resume/new question answered). The question is only for a session carried
// over from before a power-off, asked once - not on every visit to this
// screen in the middle of a game being logged from the GoPro app.
bool     g_sessionTouched = false;
uint32_t g_lastClockDraw = 0;

int8_t   g_pendingTeam  = -1;
uint32_t g_pendingSince = 0;
uint32_t g_lastOrient   = 0;

inline uint16_t shotsOf(uint8_t t) { return g_st.saves[t] + g_st.goals[t]; }
inline uint16_t totalShots() { return shotsOf(0) + shotsOf(1); }

uint32_t elapsedNow() {
  return g_running ? g_st.elapsedMs + (millis() - g_runStart) : g_st.elapsedMs;
}

// --- Time of possession ----------------------------------------------------
// Accrues ONLY while the session clock runs, to whichever side the device is
// currently facing. Same shape as elapsedMs: a persisted base plus a live
// segment, so a redraw never has to mutate state to read a current value.

uint32_t g_possStart = 0;

inline uint8_t possBucket() { return (g_team == TEAM_HOME) ? POSS_THEM : POSS_US; }

uint32_t possNow(uint8_t b) {
  if (!g_advanced) return g_st.possMs[b];
  return (g_running && possBucket() == b) ? g_st.possMs[b] + (millis() - g_possStart)
                                          : g_st.possMs[b];
}

// Folds the live segment into its bucket and opens a new one. Idempotent, so
// it is safe before any write or mode change - and it MUST run before g_team
// moves, or the segment lands on the side that did not play it.
void possFlush() {
  if (!g_running || !g_advanced) return;   // simple mode: possession never accrues
  const uint32_t now = millis();
  g_st.possMs[possBucket()] += now - g_possStart;
  g_possStart = now;
}

// --- Persistence -----------------------------------------------------------
// Written on every single event. A session is 150-odd bytes; NVS wear
// levelling on a 16 MB part handles thousands of writes a day without concern.
// Losing a count because we batched writes would be far worse.

void save() {
  possFlush();   // the live possession segment must reach NVS with the counts
  const uint32_t held = g_st.elapsedMs;
  g_st.elapsedMs = elapsedNow();
  prefs.putBytes("state", &g_st, sizeof(g_st));
  g_st.elapsedMs = held;   // keep the in-RAM base intact while running
}

void load() {
  Persist tmp{};
  const size_t n = prefs.getBytes("state", &tmp, sizeof(tmp));
  if (n == sizeof(tmp) && tmp.version == PERSIST_VERSION) {
    g_st = tmp;
    for (int t = 0; t < 2; t++) if (g_st.logN[t] > MAX_LOG) g_st.logN[t] = 0;
  } else {
    g_st = Persist{};
    g_st.version = PERSIST_VERSION;
  }
  g_running = false;
}

void forgetRecent();   // below, with the recent-shot list

void resetSession() {
  g_st = Persist{};
  g_st.version = PERSIST_VERSION;
  g_running = false;
  // Forget the log path, so the next event opens a NEW file. The old CSV is
  // deliberately left on the filesystem - a new session must never be able to
  // destroy a game that has not been downloaded yet.
  g_logPath[0] = '\0';
  prefs.clear();
  save();
  g_sessionTouched = true;
  forgetRecent();   // undo must never reach into the previous game's shots
}

// --- Session log -----------------------------------------------------------
// A CSV per session on FFat, for syncing the counts to video. The path lives
// in NVS alongside the counters (g_logPath, declared with the other state
// above) so that leaving the app and coming back APPENDS to the same game
// rather than starting a second file for it.

void logRow(const char* type, const char* goalie, int32_t sv, int32_t ga,
            uint32_t tagId = 0, const char* tag = "", uint32_t sentMs = 0,
            const char* shot = "") {
  const uint32_t boot = gopro::bootNumber();
  // The file is created lazily, at the first thing worth recording, so idly
  // opening the app never leaves an empty session behind.
  if (!g_logPath[0]) {
    const char* p = logfile::startSession();
    if (!p[0]) return;                      // no filesystem - counting goes on
    strncpy(g_logPath, p, sizeof(g_logPath) - 1);
    prefs.putString("logf", g_logPath);
    logfile::append(g_logPath, {"START", "-", 0, -1, -1, 0, 0, 0, "", 0, boot, ""});
  }
  possFlush();   // so the possession columns are current as of this row
  logfile::append(g_logPath, {type, goalie, elapsedNow(), sv, ga,
                              g_st.possMs[POSS_US], g_st.possMs[POSS_THEM],
                              tagId, tag, sentMs, boot, shot});
}

inline const char* teamName(uint8_t t) { return t == TEAM_HOME ? "HOME" : "OPP"; }
inline const char* shotName(uint8_t type) { return type == EV_SAVE ? "SAVE" : "GOAL"; }

// Recent shots, in RAM, so the camera's answer (a TAG row) and an undo (a
// *_REMOVED row) can each name the shot they belong to: its goalie, SAVE or
// GOAL, and its tag_id. Without this a TAG row only had a tag_id to join on,
// and an undone GOAL's HiLight - which stays in the video - had nothing
// tying the removal to it, so it would still read as a goal.
//
// RAM only, deliberately: answers arrive within 2 s and undos within seconds,
// and keeping tag ids in Persist would mean a PERSIST_VERSION bump that
// discards an in-progress game. After a power-off the list is empty, so an
// undo of a shot from before it writes an empty tag_id - the software then
// falls back to "the latest such shot for that goalie".
struct RecentShot {
  uint32_t tagId;    // 0 = shot had no tag (no link)
  uint32_t sentMs;
  uint8_t  type;
  uint8_t  team;
  bool     removed;
};
constexpr uint8_t RECENT_N = 16;
RecentShot g_recent[RECENT_N];
uint8_t    g_recentNext = 0, g_recentN = 0;

void forgetRecent() {
  g_recentN = 0;
  g_recentNext = 0;
}

void rememberShot(const RecentShot& s) {
  g_recent[g_recentNext] = s;
  g_recentNext = (g_recentNext + 1) % RECENT_N;
  if (g_recentN < RECENT_N) g_recentN++;
}

// Newest first.
RecentShot* findRecent(bool (*match)(const RecentShot&, uint32_t, uint8_t, uint8_t),
                       uint32_t id, uint8_t type, uint8_t team) {
  for (uint8_t k = 0; k < g_recentN; k++) {
    RecentShot& s = g_recent[(g_recentNext + RECENT_N - 1 - k) % RECENT_N];
    if (match(s, id, type, team)) return &s;
  }
  return nullptr;
}

// --- Event handling --------------------------------------------------------

void logEvent(uint8_t team, uint8_t type) {
  uint8_t& n = g_st.logN[team];
  if (n >= MAX_LOG) {
    memmove(g_st.log[team], g_st.log[team] + 1, MAX_LOG - 1);
    n = MAX_LOG - 1;
  }
  g_st.log[team][n++] = type;
}

// The clock starts itself on the first event. Requiring an explicit start is
// friction that gets forgotten, and a forgotten start loses data silently.
void ensureRunning() {
  if (!g_running) {
    g_running = true;
    g_runStart = millis();
    g_possStart = g_runStart;   // possession only ever accrues with the clock

    // An event that restarts a stopped clock is a RESUME, and the log has to
    // say so. Without this the file shows two PAUSE rows in a row with the
    // session clock inexplicably advanced between them, and nothing to tell a
    // reader when play actually restarted.
    if (g_logPath[0]) logRow("RESUME", "-", -1, -1);
  }
}

void addEvent(uint8_t team, uint8_t type) {
  g_sessionTouched = true;
  ensureRunning();
  if (type == EV_SAVE) g_st.saves[team]++; else g_st.goals[team]++;
  logEvent(team, type);
  save();

  // Mark the moment in the GoPro recording. Every shot gets a tag, so the
  // video becomes navigable shot by shot rather than something to scrub.
  //
  // Ordering matters: the count is persisted BEFORE the tag is attempted. BLE
  // is best-effort and must never be able to cost a count - if the write
  // blocks, fails, or the camera is asleep, the number on screen is already
  // safe in NVS.
  //
  // The row records how the tag left the device; the camera's answer follows
  // as a TAG row with the same tag_id (serviceTagResults). With a camera
  // saved but the link down, the shot is logged "no-link" - a shot with no
  // marker that must be found by hand - and, if the device is meant to be
  // connected, it buzzes the alert INSTEAD of the save/goal pattern: a shot
  // the video will not show must not feel like one that worked. No camera
  // saved, or deliberately disconnected: no tag, and no fuss.
  uint32_t    tagId = 0;
  const char* tag   = "";
  bool        untagged = false;
  // When the shot happened on the device clock. A sent tag overwrites it with
  // the exact instant gopro.cpp queued the HiLight; an untagged shot keeps
  // this, so video software can still place it between its tagged neighbours.
  uint32_t    sentMs = millis();
  if (gopro::isReady()) {
    if (!gopro::hilight(&tagId, &sentMs)) { tag = "send-failed"; tagId = 0; }
    else tag = "sent";
  } else if (gopro::hasSavedCamera()) {
    tag = "no-link";
    untagged = gopro::autoReconnectEnabled();
  }

  // Log after the HiLight for the same reason the count is saved before it:
  // the tag wants to land as close to the button press as possible, and a
  // FATFS write is the slowest thing on this path.
  Serial.printf("[shots] %s tag %lu %s%s\n", type == EV_SAVE ? "SAVE" : "GOAL",
                (unsigned long)tagId, tag[0] ? tag : "(no camera)", untagged ? " ALERT" : "");
  logRow(type == EV_SAVE ? "SAVE" : "GOAL", teamName(team),
         g_st.saves[team], g_st.goals[team], tagId, tag, sentMs, shotName(type));
  rememberShot({tagId, sentMs, type, team, false});

  ui::buzz(untagged ? ui::BUZZ_ALERT
                    : (type == EV_SAVE ? ui::BUZZ_TICK : ui::BUZZ_DOUBLE));
  ui::flash(type == EV_SAVE ? ui::COL_SAVE : ui::COL_GOAL);
  g_dirty = true;
}

// The camera's answer to each tag, as its own row: tag_id joins it to the
// SAVE/GOAL row that sent it. A separate row rather than editing the shot
// row, because the log is append-only and closed after every write - and the
// answer, tens of ms later, is not worth holding the shot row back for: a
// power-off in that window would lose the shot, not just its answer.
void serviceTagResults() {
  gopro::TagResult r;
  while (gopro::takeTagResult(r)) {
    char tag[24];
    switch (r.result) {
      case gopro::ACK_OK:       snprintf(tag, sizeof(tag), "confirmed"); break;
      case gopro::ACK_REJECTED: snprintf(tag, sizeof(tag), "rejected-%u", (unsigned)r.status); break;
      // Refused as too soon after a confirmed tag, which marks this moment.
      case gopro::ACK_COVERED:  snprintf(tag, sizeof(tag), "covered"); break;
      default:                  snprintf(tag, sizeof(tag), "timeout"); break;
    }
    Serial.printf("[shots] tag %lu -> %s\n", (unsigned long)r.id, tag);
    // Same sent_ms as its shot row: the TAG row is written when the answer
    // arrives, but the marker in the video sits at the moment it was SENT.
    // And the shot's goalie and SAVE/GOAL, so this row alone says what the
    // marker means. A tag not in the recent list (none expected) keeps "-".
    const RecentShot* s = findRecent(
        [](const RecentShot& x, uint32_t id, uint8_t, uint8_t) { return x.tagId == id; },
        r.id, 0, 0);
    logRow("TAG", s ? teamName(s->team) : "-", -1, -1, r.id, tag, r.sentMs,
           s ? shotName(s->type) : "");
  }
}

// Removes the most recent event OF THE GIVEN TYPE for the active team, so
// holding the save button takes back a save even if a goal was logged after.
void removeEvent(uint8_t team, uint8_t type) {
  g_sessionTouched = true;
  uint16_t& counter = (type == EV_SAVE) ? g_st.saves[team] : g_st.goals[team];
  if (counter == 0) {
    ui::buzz(ui::BUZZ_LONG);   // nothing to remove - still confirm the press
    return;
  }
  counter--;

  uint8_t& n = g_st.logN[team];
  for (int i = (int)n - 1; i >= 0; i--) {
    if (g_st.log[team][i] == type) {
      memmove(&g_st.log[team][i], &g_st.log[team][i + 1], n - i - 1);
      n--;
      break;
    }
  }

  save();
  // Removals get their own row rather than editing the file. The log is an
  // append-only journal of what happened, including the corrections - a row
  // that quietly vanished would be impossible to reconcile against video.
  //
  // The row names the shot it undoes - its tag_id and sent_ms - because its
  // HiLight is still in the video: the software must drop that marker (or
  // relabel it), not the latest one that happens to be the same type. Same
  // rule as the counter: the most recent un-removed shot of this type for
  // this goalie.
  RecentShot* s = findRecent(
      [](const RecentShot& x, uint32_t, uint8_t ty, uint8_t tm) {
        return !x.removed && x.type == ty && x.team == tm;
      },
      0, type, team);
  if (s) s->removed = true;
  logRow(type == EV_SAVE ? "SAVE_REMOVED" : "GOAL_REMOVED", teamName(team),
         g_st.saves[team], g_st.goals[team],
         s ? s->tagId : 0, "", s ? s->sentMs : 0, shotName(type));
  ui::buzz(ui::BUZZ_LONG);
  ui::flash(ui::COL_WARN);
  g_dirty = true;
}

void togglePause() {
  if (g_running) {
    possFlush();   // credit the segment played before the whistle
    g_st.elapsedMs += millis() - g_runStart;
    g_running = false;
  } else {
    g_runStart = millis();
    g_possStart = g_runStart;
    g_running = true;
  }
  save();
  // Stoppages are part of syncing to video: without them a gap in the session
  // clock looks like a gap in the game.
  if (g_logPath[0]) {
    logRow(g_running ? "RESUME" : "PAUSE", "-", -1, -1);
  }
  ui::buzz(ui::BUZZ_RAMP);
  g_dirty = true;
}

// --- Orientation -----------------------------------------------------------

void serviceOrientation() {
  if (millis() - g_lastOrient < ORIENT_POLL_MS) return;
  g_lastOrient = millis();

  float ax = 0, ay = 0, az = 0;
  M5.Imu.update();
  if (!M5.Imu.getAccel(&ax, &ay, &az)) return;

  uint8_t want = g_team;
  if (az >= ORIENT_UP)        want = TEAM_HOME;
  else if (az <= ORIENT_DOWN) want = TEAM_OPP;
  // Between the thresholds: hold the current mode. This is the dead band.

  if (want == g_team) {
    g_pendingTeam = -1;
    return;
  }

  // Candidate switch: require it to persist, so a flip in transit or a device
  // being set down does not move shots onto the wrong goalie.
  if (g_pendingTeam != (int8_t)want) {
    g_pendingTeam = (int8_t)want;
    g_pendingSince = millis();
    return;
  }
  if (millis() - g_pendingSince < ORIENT_DWELL_MS) return;

  possFlush();   // MUST precede the switch: credit the puck to whoever had it
  g_team = want;
  g_pendingTeam = -1;
  ui::buzz(g_team == TEAM_HOME ? ui::BUZZ_MODE_HOME : ui::BUZZ_MODE_AWAY);
  g_dirty = true;
}

// --- Drawing ---------------------------------------------------------------

void drawPrompt() {
  M5.Display.startWrite();
  ui::clear();
  ui::text("SESSION IN PROGRESS", 120, ui::COL_DIM, &fonts::Font2, 1);

  char buf[24];
  snprintf(buf, sizeof(buf), "%u",
           (unsigned)(g_advanced ? totalShots() : shotsOf(TEAM_HOME)));
  ui::bigNumber(buf, 205, ui::COL_TEXT, 2);
  ui::text("SHOTS RECORDED", 262, ui::COL_DIM, &fonts::Font2, 1);

  ui::buttonHints("LEFT   RESUME", nullptr, 322, &fonts::Font4);
  ui::buttonHints(nullptr, "RIGHT  NEW SESSION", 362, &fonts::Font4);
  M5.Display.endWrite();
}

void drawMain() {
  M5.Display.startWrite();
  ui::clear();

  // Session clock.
  const uint32_t sec = elapsedNow() / 1000;
  char clock[16];
  snprintf(clock, sizeof(clock), "%02u:%02u",
           (unsigned)(sec / 60), (unsigned)(sec % 60));
  ui::bigNumber(clock, 68, g_running ? ui::COL_DIM : ui::COL_WARN, 1);
  if (!g_running) ui::text("PAUSED", 100, ui::COL_WARN, &fonts::Font2, 1);

  // HOME is always the big number, in the same place, whichever mode is live.
  // A layout that moved when you flipped the device would make a glance
  // ambiguous exactly when you need it to be instant.
  char buf[16];
  snprintf(buf, sizeof(buf), "%u", (unsigned)shotsOf(TEAM_HOME));
  ui::bigNumber(buf, 196, ui::COL_TEXT, 3);

  // GoPro link state. Drawn AFTER the big number, deliberately: the number's
  // text box is ~144 px tall and fills its background, so anything drawn
  // first in the band above it is erased (a screenshot caught it eating the
  // middle of this line). Only shown once a link has existed, so a session with no
  // camera stays uncluttered. Amber "GP.." means auto-reconnect is retrying -
  // tags are being lost right now, which is worth seeing. So is amber
  // "GP NOT REC": the link is fine but the camera is not rolling, so every
  // HiLight this period is landing in nothing.
  if (gopro::state() != gopro::OFF) {
    const bool linked = gopro::isReady();
    if (linked || gopro::autoReconnectEnabled()) {
      // "GP PAIR": the camera will not encrypt with us any more. Retrying
      // will not fix it - put the camera in pairing mode (see gopro.h).
      const char* label = gopro::needsPairing() ? "GP PAIR" : "GP..";
      uint16_t    col   = ui::COL_WARN;
      char line[48];
      if (linked) {
        label = "GP";
        col   = ui::COL_SAVE;
        if (gopro::recording() == gopro::REC_ACTIVE)  label = "GP REC";
        if (gopro::recording() == gopro::REC_STOPPED) { label = "GP NOT REC"; col = ui::COL_WARN; }
        // Camera battery and recording time left: the "will it last the
        // game?" check before puck drop. Amber once either is low or the card
        // or temperature has a problem - the alert buzz says SOMETHING got
        // worse, this line says what.
        int n = snprintf(line, sizeof(line), "%s", label);
        const int b = gopro::batteryPct();
        const int32_t vs = gopro::videoSecondsLeft();
        if (b >= 0 && n < (int)sizeof(line)) n += snprintf(line + n, sizeof(line) - n, "  %d%%", b);
        if (vs >= 0 && n < (int)sizeof(line)) {
          n += snprintf(line + n, sizeof(line) - n, "  %ldh%02ld",
                        (long)(vs / 3600), (long)((vs / 60) % 60));
        }
        const char* prob = gopro::healthProblem();
        if (prob[0] && n < (int)sizeof(line)) snprintf(line + n, sizeof(line) - n, "  %s", prob);
        if (gopro::healthLow()) col = ui::COL_WARN;
        label = line;
      }
      // Font4, not Font2: the camera's battery and time left were too small
      // to read in a rink (user, 2026-12-05). Check the band against PAUSED
      // above and the big number below with tools/screenshot.py.
      ui::text(label, 122, col, &fonts::Font4, 1);
    }
  }

  char sv[16], ga[16];
  snprintf(sv, sizeof(sv), "SV %u", (unsigned)g_st.saves[TEAM_HOME]);
  snprintf(ga, sizeof(ga), "GA %u", (unsigned)g_st.goals[TEAM_HOME]);
  M5.Display.setFont(&fonts::Font4);
  M5.Display.setTextSize(1);
  M5.Display.setTextDatum(middle_center);
  M5.Display.setTextColor(ui::COL_SAVE, ui::COL_BG);
  M5.Display.drawString(sv, ui::CX - 74, 286);
  M5.Display.setTextColor(ui::COL_GOAL, ui::COL_BG);
  M5.Display.drawString(ga, ui::CX + 74, 286);

  // Save percentage, but only once it means something. ".000" after one goal
  // looks like information and is not.
  if (shotsOf(TEAM_HOME) >= 5) {
    char pct[16];
    const float p = (float)g_st.saves[TEAM_HOME] / (float)shotsOf(TEAM_HOME);
    const int mil = (int)(p * 1000.0f + 0.5f);
    // Hockey writes this as ".917" and a clean sheet as "1.000" - the leading
    // dot is dropped only at 1.000. Formatting ".%03d" regardless renders a
    // perfect sheet as ".1000", which at a glance reads as .100: the best
    // possible number shown as the worst.
    if (mil >= 1000) snprintf(pct, sizeof(pct), "1.000");
    else             snprintf(pct, sizeof(pct), ".%03d", mil);
    ui::text(pct, 324, ui::COL_ACCENT, &fonts::Font4, 1);
  }

  // Simple mode shows your goalie only - see the note at the top.
  if (g_advanced) {
    // Time of possession. Only the side currently accruing is lit, so a glance
    // confirms the flip actually took - and with the clock paused NEITHER is,
    // because nothing is accruing. Dim by default: this is context for the
    // counts above, not a number to be read mid-play.
    {
      const uint32_t us = possNow(POSS_US), them = possNow(POSS_THEM);
      const uint32_t tot = us + them;
      char pu[16], pt[16];
      if (tot < 1000) {
        // Under a second of play. A percentage here would swing wildly and mean
        // nothing, which is the same mistake as showing ".000" after one goal.
        snprintf(pu, sizeof(pu), "US --");
        snprintf(pt, sizeof(pt), "OPP --");
      } else {
        // Round ONE side and derive the other. Rounding both independently can
        // put 51% next to 50%, which reads as a broken display.
        const unsigned u = (unsigned)(((uint64_t)us * 100 + tot / 2) / tot);
        snprintf(pu, sizeof(pu), "US %u%%", u);
        snprintf(pt, sizeof(pt), "OPP %u%%", 100 - u);
      }
      const uint8_t live = possBucket();
      M5.Display.setFont(&fonts::Font2);
      M5.Display.setTextSize(1);
      M5.Display.setTextDatum(middle_center);
      M5.Display.setTextColor(
          (g_running && live == POSS_US) ? ui::COL_ACCENT : ui::COL_DIM, ui::COL_BG);
      M5.Display.drawString(pu, ui::CX - 62, 350);
      M5.Display.setTextColor(
          (g_running && live == POSS_THEM) ? ui::COL_ACCENT : ui::COL_DIM, ui::COL_BG);
      M5.Display.drawString(pt, ui::CX + 62, 350);
    }

    // Opponent block: always visible, deliberately secondary. Highlighted only
    // while it is the active counter, which is also the state you would see if
    // you flipped up mid-dwell.
    const bool oppActive = (g_team == TEAM_OPP);
    M5.Display.drawFastHLine(ui::CX - 120, 366, 240, 0x2104);

    char opp[48];
    snprintf(opp, sizeof(opp), "OPP %u   %u-%u",
             (unsigned)shotsOf(TEAM_OPP),
             (unsigned)g_st.saves[TEAM_OPP],
             (unsigned)g_st.goals[TEAM_OPP]);
    ui::text(opp, 390, oppActive ? ui::COL_WARN : 0x5AEB, &fonts::Font2, 1);
    if (oppActive) {
      ui::text("ACTIVE - SCREEN DOWN", 414, ui::COL_WARN, &fonts::Font2, 1);
    }
  }

  ui::batteryArc();
  ui::flashRedraw();   // must come last: clear() above would have wiped it
  M5.Display.endWrite();
}

// --- App lifecycle ---------------------------------------------------------

// Once per boot (shots::begin() from setup()). prefs stays open for the life
// of the device: both apps write the session through it.
void ensureLoaded() {
  if (g_loaded) return;
  g_loaded = true;
  prefs.begin("shotcnt", false);
  load();
  // Resume this session's log file if there is one. Without this, stepping out
  // to check the GoPro and coming back would split one game across two CSVs.
  if (prefs.getString("logf", g_logPath, sizeof(g_logPath)) == 0) g_logPath[0] = '\0';
  // ...but not one written by an older build with different columns: rows in
  // the new format under the old header would be misread by anything that
  // parses by column name. Start a fresh file for the rest of the session.
  if (g_logPath[0] && !logfile::headerCurrent(g_logPath)) {
    Serial.printf("[shots] %s has an older column layout - continuing in a new file\n", g_logPath);
    g_logPath[0] = '\0';
    prefs.remove("logf");
  }
}

void onEnter() {
  {
    Preferences sys;
    sys.begin("sys", true);
    g_advanced = sys.getBool("scadv", false);
    sys.end();
  }
  ensureLoaded();
  g_team = TEAM_HOME;
  g_pendingTeam = -1;
  g_possStart = millis();   // possession accrues only while this screen is open
  // Only for a game carried over from before a power-off, and only once.
  g_prompt = (totalShots() > 0) && !g_sessionTouched;
  g_dirty = true;
  g_lastClockDraw = 0;
}

void onLoop() {
  if (g_prompt) {
    if (g_dirty) { drawPrompt(); g_dirty = false; }
    if (M5.BtnA.wasClicked()) {
      g_prompt = false; g_sessionTouched = true; g_dirty = true; ui::buzz(ui::BUZZ_RAMP);
    } else if (M5.BtnB.wasClicked()) {
      resetSession(); g_prompt = false; g_dirty = true; ui::buzz(ui::BUZZ_RAMP);
    }
    return;
  }

  // TAG rows are written by shots::service() from the launcher loop now, so
  // they land whichever app logged the shot.
  if (g_advanced) serviceOrientation();

  // wasClicked() and wasHold() are mutually exclusive states in M5Unified, so
  // a hold never also fires a click. Never use isPressed() to count - it is
  // true every loop iteration and turns one press into hundreds.
  //
  // Hold actions are gated on !navChordActive() because the exit gesture is
  // both buttons held: without the gate, reaching for the launcher would strip
  // a save and a goal off the count on the way out.
  if (M5.BtnA.wasClicked()) addEvent(g_team, EV_SAVE);
  if (M5.BtnB.wasClicked()) addEvent(g_team, EV_GOAL);
  if (!navChordActive()) {
    if (M5.BtnA.wasHold()) removeEvent(g_team, EV_SAVE);
    if (M5.BtnB.wasHold()) removeEvent(g_team, EV_GOAL);
  }

  // Touch is off the counting path by design - only the clock control.
  if (M5.Touch.getCount()) {
    auto t = M5.Touch.getDetail(0);
    if (t.wasPressed() && t.y < 160) togglePause();
  }

  // The GoPro indicator changes from the BLE task, which cannot dirty the
  // screen itself. Without this it would only refresh on the clock tick - and
  // a PAUSED session has no clock tick at all, so "GP NOT REC" between periods
  // is exactly when it would go stale.
  // Camera health is part of the same line, so it goes into the same
  // fingerprint: battery, whole minutes left, and whether anything is wrong.
  static uint32_t s_lastGp = 0xFFFFFFFF;
  const int32_t vs = gopro::videoSecondsLeft();
  const uint32_t gp = (uint32_t)((gopro::isReady() ? 4 : 0) | gopro::recording())
                    | ((uint32_t)(gopro::batteryPct() + 1) << 3)
                    | ((uint32_t)(vs < 0 ? 0 : vs / 60 + 1) << 10)
                    | (gopro::healthProblem()[0] ? 0x80000000u : 0);
  if (gp != s_lastGp) { s_lastGp = gp; g_dirty = true; }

  if (g_dirty) {
    drawMain();
    g_dirty = false;
    g_lastClockDraw = millis();
  } else if (g_running && millis() - g_lastClockDraw >= 1000) {
    // Once a second for the clock. A full redraw flushes the whole 438 KB
    // framebuffer, so never faster than the clock actually changes.
    drawMain();
    g_lastClockDraw = millis();
  }
}

void onExit() {
  // The session clock KEEPS RUNNING: the game goes on in the GoPro app (it
  // used to pause here, back when this was the only screen that counted).
  // Possession, though, is measured only by flipping THIS screen, so its live
  // segment is credited now and accrual stops until the next visit.
  possFlush();
  g_advanced = false;
  g_team = TEAM_HOME;   // the GoPro app always counts your goalie
  save();
}

}  // namespace

// --- Shared session API (shots.h) -------------------------------------------

namespace shots {

void begin() { ensureLoaded(); }
void service() { serviceTagResults(); }

void record(bool goal) {
  ensureLoaded();
  addEvent(TEAM_HOME, goal ? EV_GOAL : EV_SAVE);
}

void undo(bool goal) {
  ensureLoaded();
  removeEvent(TEAM_HOME, goal ? EV_GOAL : EV_SAVE);
}

void newSession() {
  ensureLoaded();
  resetSession();
}

uint16_t saves() { return g_st.saves[TEAM_HOME]; }
uint16_t goals() { return g_st.goals[TEAM_HOME]; }

}  // namespace shots

const App APP_SHOTCOUNTER = {
  "SHOT COUNTER",
  "saves / goals / HiLight",
  ui::COL_SAVE,
  onEnter,
  onLoop,
  onExit,
};
