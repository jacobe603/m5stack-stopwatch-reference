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
// Controls (identical in both modes):
//   BtnA (left / thumb)        click -> SAVE   hold -> REMOVE a save
//   BtnB (right / forefinger)  click -> GOAL   hold -> REMOVE a goal
//   Both buttons held                          -> exit to launcher
//   Touch upper third                          -> pause / resume the clock

#include "apps.h"
#include "ui.h"
#include "gopro.h"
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

struct Persist {
  uint8_t  version;
  uint16_t saves[2];
  uint16_t goals[2];
  uint32_t elapsedMs;
  uint8_t  logN[2];
  uint8_t  log[2][MAX_LOG];
};

constexpr uint8_t PERSIST_VERSION = 2;

Preferences prefs;
Persist  g_st{};
uint8_t  g_team = TEAM_HOME;

bool     g_running   = false;
uint32_t g_runStart  = 0;

bool     g_prompt = false;
bool     g_dirty  = true;
uint32_t g_lastClockDraw = 0;

int8_t   g_pendingTeam  = -1;
uint32_t g_pendingSince = 0;
uint32_t g_lastOrient   = 0;

inline uint16_t shotsOf(uint8_t t) { return g_st.saves[t] + g_st.goals[t]; }
inline uint16_t totalShots() { return shotsOf(0) + shotsOf(1); }

uint32_t elapsedNow() {
  return g_running ? g_st.elapsedMs + (millis() - g_runStart) : g_st.elapsedMs;
}

// --- Persistence -----------------------------------------------------------
// Written on every single event. A session is 150-odd bytes; NVS wear
// levelling on a 16 MB part handles thousands of writes a day without concern.
// Losing a count because we batched writes would be far worse.

void save() {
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

void resetSession() {
  g_st = Persist{};
  g_st.version = PERSIST_VERSION;
  g_running = false;
  prefs.clear();
  save();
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
  }
}

void addEvent(uint8_t type) {
  ensureRunning();
  if (type == EV_SAVE) g_st.saves[g_team]++; else g_st.goals[g_team]++;
  logEvent(g_team, type);
  save();

  // Mark the moment in the GoPro recording. Every shot gets a tag, so the
  // video becomes navigable shot by shot rather than something to scrub.
  //
  // Ordering matters: the count is persisted BEFORE the tag is attempted. BLE
  // is best-effort and must never be able to cost a count - if the write
  // blocks, fails, or the camera is asleep, the number on screen is already
  // safe in NVS.
  if (gopro::isReady()) gopro::hilight();

  ui::buzz(type == EV_SAVE ? ui::BUZZ_TICK : ui::BUZZ_DOUBLE);
  ui::flash(type == EV_SAVE ? ui::COL_SAVE : ui::COL_GOAL);
  g_dirty = true;
}

// Removes the most recent event OF THE GIVEN TYPE for the active team, so
// holding the save button takes back a save even if a goal was logged after.
void removeEvent(uint8_t type) {
  uint16_t& counter = (type == EV_SAVE) ? g_st.saves[g_team] : g_st.goals[g_team];
  if (counter == 0) {
    ui::buzz(ui::BUZZ_LONG);   // nothing to remove - still confirm the press
    return;
  }
  counter--;

  uint8_t& n = g_st.logN[g_team];
  for (int i = (int)n - 1; i >= 0; i--) {
    if (g_st.log[g_team][i] == type) {
      memmove(&g_st.log[g_team][i], &g_st.log[g_team][i + 1], n - i - 1);
      n--;
      break;
    }
  }

  save();
  ui::buzz(ui::BUZZ_LONG);
  ui::flash(ui::COL_WARN);
  g_dirty = true;
}

void togglePause() {
  if (g_running) {
    g_st.elapsedMs += millis() - g_runStart;
    g_running = false;
  } else {
    g_runStart = millis();
    g_running = true;
  }
  save();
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
  snprintf(buf, sizeof(buf), "%u", (unsigned)totalShots());
  ui::bigNumber(buf, 205, ui::COL_TEXT, 2);
  ui::text("SHOTS RECORDED", 262, ui::COL_DIM, &fonts::Font2, 1);

  ui::text("LEFT   RESUME", 322, ui::COL_SAVE, &fonts::Font4, 1);
  ui::text("RIGHT  NEW SESSION", 362, ui::COL_GOAL, &fonts::Font4, 1);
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
  if (!g_running) ui::text("PAUSED", 104, ui::COL_WARN, &fonts::Font2, 1);

  // GoPro link state. Only shown once a link has existed, so a session with no
  // camera stays uncluttered. Amber "GP.." means auto-reconnect is retrying -
  // tags are being lost right now, which is worth seeing.
  if (gopro::state() != gopro::OFF) {
    const bool linked = gopro::isReady();
    if (linked || gopro::autoReconnectEnabled()) {
      ui::text(linked ? "GP" : "GP..", 132,
               linked ? ui::COL_SAVE : ui::COL_WARN, &fonts::Font2, 1);
    }
  }

  // HOME is always the big number, in the same place, whichever mode is live.
  // A layout that moved when you flipped the device would make a glance
  // ambiguous exactly when you need it to be instant.
  char buf[16];
  snprintf(buf, sizeof(buf), "%u", (unsigned)shotsOf(TEAM_HOME));
  ui::bigNumber(buf, 196, ui::COL_TEXT, 3);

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
    snprintf(pct, sizeof(pct), ".%03d", (int)(p * 1000.0f + 0.5f));
    ui::text(pct, 324, ui::COL_ACCENT, &fonts::Font4, 1);
  }

  // Opponent block: always visible, deliberately secondary. Highlighted only
  // while it is the active counter, which is also the state you would see if
  // you flipped up mid-dwell.
  const bool oppActive = (g_team == TEAM_OPP);
  M5.Display.drawFastHLine(ui::CX - 120, 362, 240, 0x2104);

  char opp[48];
  snprintf(opp, sizeof(opp), "OPP %u   %u-%u",
           (unsigned)shotsOf(TEAM_OPP),
           (unsigned)g_st.saves[TEAM_OPP],
           (unsigned)g_st.goals[TEAM_OPP]);
  ui::text(opp, 390, oppActive ? ui::COL_WARN : 0x5AEB, &fonts::Font2, 1);
  if (oppActive) {
    ui::text("ACTIVE - SCREEN DOWN", 414, ui::COL_WARN, &fonts::Font2, 1);
  }

  ui::batteryArc();
  ui::flashRedraw();   // must come last: clear() above would have wiped it
  M5.Display.endWrite();
}

// --- App lifecycle ---------------------------------------------------------

void onEnter() {
  prefs.begin("shotcnt", false);
  load();
  g_team = TEAM_HOME;
  g_pendingTeam = -1;
  g_prompt = (totalShots() > 0);
  g_dirty = true;
  g_lastClockDraw = 0;
}

void onLoop() {
  if (g_prompt) {
    if (g_dirty) { drawPrompt(); g_dirty = false; }
    if (M5.BtnA.wasClicked()) {
      g_prompt = false; g_dirty = true; ui::buzz(ui::BUZZ_RAMP);
    } else if (M5.BtnB.wasClicked()) {
      resetSession(); g_prompt = false; g_dirty = true; ui::buzz(ui::BUZZ_RAMP);
    }
    return;
  }

  serviceOrientation();

  // wasClicked() and wasHold() are mutually exclusive states in M5Unified, so
  // a hold never also fires a click. Never use isPressed() to count - it is
  // true every loop iteration and turns one press into hundreds.
  //
  // Hold actions are gated on !navChordActive() because the exit gesture is
  // both buttons held: without the gate, reaching for the launcher would strip
  // a save and a goal off the count on the way out.
  if (M5.BtnA.wasClicked()) addEvent(EV_SAVE);
  if (M5.BtnB.wasClicked()) addEvent(EV_GOAL);
  if (!navChordActive()) {
    if (M5.BtnA.wasHold()) removeEvent(EV_SAVE);
    if (M5.BtnB.wasHold()) removeEvent(EV_GOAL);
  }

  // Touch is off the counting path by design - only the clock control.
  if (M5.Touch.getCount()) {
    auto t = M5.Touch.getDetail(0);
    if (t.wasPressed() && t.y < 160) togglePause();
  }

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
  if (g_running) {
    g_st.elapsedMs += millis() - g_runStart;
    g_running = false;
  }
  save();
  prefs.end();
}

}  // namespace

const App APP_SHOTCOUNTER = {
  "SHOT COUNTER",
  "two goalies, flip to switch",
  ui::COL_SAVE,
  onEnter,
  onLoop,
  onExit,
};
