// GoPro remote AND game logger - one app for the whole workflow.
//
// Every shot the goalie faces becomes a HiLight in the recording, and the
// session CSV says which ones were goals. Since 2026-12-05 this screen counts
// on its own (user: "I just want to use the one app for the full workflow"):
// the two buttons log a SAVE or a GOAL for your goalie through the same
// session as the shot counter (shots.h) - same counts, same CSV, same undo.
// The shot counter is still there for the opponent's goalie, possession and
// a big number to read.
//
// Controls:
//   Not connected this power-on:
//     either click -> connect. The device does not connect at power-on (that
//                     woke a powered-off camera every time), so this press is
//                     how every period starts.
//     RIGHT hold   -> forget the camera (needed before pairing a different one)
//   Connected, camera NOT recording:
//     either click -> START recording
//   Camera recording:
//     LEFT click   -> SAVE  (counted, HiLighted, logged)
//     RIGHT click  -> GOAL  (counted, HiLighted, logged)
//   Connected, or link dropped mid-game:
//     LEFT hold    -> undo the last save
//     RIGHT hold   -> undo the last goal
//   Touch held 2 s, camera not recording -> NEW GAME (counts to 0, next shot
//                     opens a new CSV; the old one stays)
//   Both held      -> exit to launcher
//
// A LINK THAT DROPS MID-GAME KEEPS COUNTING. Once a link has existed this
// power-on, a click is a shot even while the device reconnects: the shot is
// logged "no-link" with the alert buzz, so it is never lost and never mistaken
// for a tagged one. Turning a click into "connect" there would silently drop
// the shot.
//
// Undo replaced "LEFT hold = disconnect". Switching the camera off ends the
// link and stops auto-reconnect (gopro.cpp, 0x213), which is what disconnect
// was for.
//
// WHY THERE IS NO STOP. This screen used to toggle recording from a local
// flag that was never synced with the camera, and a tap sent STOP whenever
// that flag disagreed with reality. Losing a period of video to a mis-tap is
// not a fair trade, so the device can only ever start. Stop on the camera.
//
// CONFIRMATION COMES FROM THE CAMERA. A save or goal buzzes on the press (the
// count is safe in NVS by then). Whether the HiLight landed is the camera's
// answer: a tag it refused on every retry, or never answered, buzzes
// BUZZ_ALERT and says so on screen.
//
// To pair, the camera must be in pairing mode:
//   HERO11: Preferences -> Connections -> Connect Device -> Quik App
// The camera only accepts new pairings while that screen is up.

#include "apps.h"
#include "ui.h"
#include "gopro.h"
#include "shots.h"

namespace {

bool     g_dirty      = true;
uint32_t g_lastDraw   = 0;
char     g_toast[32]  = "";
uint32_t g_toastUntil = 0;

// Only ever used while the camera's own state is UNKNOWN, to say what we did
// rather than what we think happened. 0 = nothing sent this session.
uint32_t g_startSentAt = 0;

// Edge detection on the CONFIRMED COUNT, not on the ack state. Two quick tags
// go PENDING -> OK -> PENDING -> OK, and a state-based edge can miss the middle.
uint32_t g_lastOk = 0;

// Touch-and-hold for NEW GAME.
constexpr uint32_t NEW_GAME_HOLD_MS = 2000;
uint32_t g_touchStart = 0;
bool     g_touchFired = false;

void toast(const char* s) {
  snprintf(g_toast, sizeof(g_toast), "%s", s);
  g_toastUntil = millis() + 1500;
  g_dirty = true;
}

// A game is under way once a link has existed this power-on: connected now,
// or reconnecting by itself after a drop. From then on, clicks are shots.
bool inGame() {
  return gopro::isReady() || gopro::autoReconnectEnabled();
}

bool recording() {
  return gopro::isReady() && gopro::recording() == gopro::REC_ACTIVE;
}

// The camera's answers, as feedback. The save/goal buzz already happened on
// the press; this adds what the camera said.
void pollHilightAck() {
  const uint32_t ok = gopro::hilightsConfirmed();
  if (ok != g_lastOk) {
    const bool gained = ok > g_lastOk;   // a reset is not a tag
    g_lastOk = ok;
    if (gained) {
      toast("HILIGHT OK");
      ui::flash(ui::COL_ACCENT);
    }
  }

  // Consuming the event here is also what stops the launcher turning the same
  // failure into a second alert buzz - this screen already explains it.
  if (gopro::takeHilightFailEvent()) {
    if (gopro::hilightAckStatus() != 0) {
      char msg[32];
      snprintf(msg, sizeof(msg), "NO HILIGHT (%u)", (unsigned)gopro::hilightAckStatus());
      toast(msg);
    } else {
      toast("NO HILIGHT - NO REPLY");
    }
    ui::buzz(ui::BUZZ_ALERT);
    ui::flash(ui::COL_GOAL);
  }
}

void drawCounts(int y) {
  char sv[16], ga[16];
  snprintf(sv, sizeof(sv), "SV %u", (unsigned)shots::saves());
  snprintf(ga, sizeof(ga), "GA %u", (unsigned)shots::goals());
  M5.Display.setFont(&fonts::Font4);
  M5.Display.setTextSize(1);
  M5.Display.setTextDatum(middle_center);
  M5.Display.setTextColor(ui::COL_SAVE, ui::COL_BG);
  M5.Display.drawString(sv, ui::CX - 64, y);
  M5.Display.setTextColor(ui::COL_GOAL, ui::COL_BG);
  M5.Display.drawString(ga, ui::CX + 64, y);
}

// Instruction text: Font4 in light grey. Font2 in 0x39C7 was too small and
// too dark to read at arm's length (user, 2026-12-16). Lines 32 px apart from
// y = 200, so a four-line block ends at 296, clear of the toast at 342.
constexpr uint16_t COL_HELP = 0xC618;   // light grey
void help(int line, const char* s, uint16_t colour = COL_HELP) {
  ui::text(s, 200 + 32 * line, colour, &fonts::Font4, 1);
}

void draw() {
  M5.Display.startWrite();
  ui::clear();

  ui::text("GOPRO", 76, ui::COL_DIM, &fonts::Font2, 1);

  const gopro::State st = gopro::state();
  uint16_t colour = ui::COL_DIM;
  if (st == gopro::READY)  colour = ui::COL_SAVE;
  if (st == gopro::FAILED) colour = ui::COL_GOAL;
  if (st == gopro::SCANNING || st == gopro::CONNECTING || st == gopro::SECURING) {
    colour = ui::COL_WARN;
  }
  ui::text(gopro::stateText(), 122, colour, &fonts::Font4, 1);

  if (gopro::peerName()[0]) {
    ui::text(gopro::peerName(), 158, ui::COL_DIM, &fonts::Font2, 1);
  }

  // Camera health, spelled out. Font4 and white: read at arm's length in a
  // rink, Font2 grey was too small to see (user, 2026-12-05).
  if (st == gopro::READY) {
    char h[48];
    int n = 0;
    const int b = gopro::batteryPct();
    const int32_t vs = gopro::videoSecondsLeft();
    if (b >= 0) n += snprintf(h + n, sizeof(h) - n, "BATT %d%%", b);
    else        n += snprintf(h + n, sizeof(h) - n, "BATT --");
    if (vs >= 0) {
      n += snprintf(h + n, sizeof(h) - n, "   %ldh%02ldm LEFT",
                    (long)(vs / 3600), (long)((vs / 60) % 60));
    } else {
      n += snprintf(h + n, sizeof(h) - n, "   --h--m LEFT");
    }
    ui::text(h, 184, gopro::healthLow() ? ui::COL_WARN : ui::COL_TEXT, &fonts::Font4, 1);
  }

  bool showCounts = inGame();
  if (st == gopro::READY) {
    // Recording state is the thing you most need to confirm at a glance - so
    // it must be the camera's answer or an admission that we have none.
    switch (gopro::recording()) {
      case gopro::REC_ACTIVE:
        ui::text("REC", 232, ui::COL_GOAL, &fonts::Font4, 2);
        break;
      case gopro::REC_STOPPED:
        ui::text("IDLE", 232, ui::COL_DIM, &fonts::Font4, 2);
        break;
      default:
        ui::text("REC ?", 224, ui::COL_WARN, &fonts::Font4, 1);
        if (g_startSentAt) {
          char sent[32];
          snprintf(sent, sizeof(sent), "START sent %us ago",
                   (unsigned)((millis() - g_startSentAt) / 1000));
          ui::text(sent, 252, ui::COL_DIM, &fonts::Font2, 1);
        } else {
          ui::text("camera has not reported", 252, ui::COL_DIM, &fonts::Font2, 1);
        }
        break;
    }
  } else if (gopro::swapWaitSeconds() > 0) {
    // The camera just switched off. Pulling the battery now is what leaves its
    // Bluetooth dead after the swap (see g_camOffAt in gopro.cpp).
    char s[8];
    snprintf(s, sizeof(s), "%d", gopro::swapWaitSeconds());
    help(0, "don't pull the battery yet", ui::COL_WARN);
    ui::text(s, 262, ui::COL_WARN, &fonts::Font4, 2);
    showCounts = false;
  } else if (gopro::swapWaitSeconds() == 0) {
    help(0, "OK to swap the battery", ui::COL_SAVE);
    help(1, "then camera on, and press");
    showCounts = shots::saves() + shots::goals() > 0;   // the game so far
  } else if (gopro::needsPairing()) {
    // The camera refused our key; retrying as-is will never work. Pairing
    // mode, NOT Reset Connections (that also unpairs the phone).
    help(0, "camera is refusing this device", ui::COL_WARN);
    help(1, "put camera in pairing mode");
    help(2, "Connections >");
    help(3, "Connect Device");
    showCounts = false;   // no room, and the pairing steps matter more
  } else if (gopro::cameraSilent() && st != gopro::SCANNING && st != gopro::CONNECTING &&
             st != gopro::SECURING) {
    // Two attempts heard no GoPro at all. Reproduced 2026-12-12: after a
    // battery pull the HERO11's Bluetooth stays OFF while its menu still says
    // Wireless Connections On - silent even in pairing mode, to the PC as
    // well. A plain restart, menu untouched, brought it back with the pairing
    // intact (2026-12-23, 2 of 2); toggling WITHOUT a restart did not
    // (2026-12-20). Not Forget, not a re-pair.
    help(0, "not heard - on camera:", ui::COL_WARN);
    help(1, "power off, wait 10 s,");
    help(2, "power on, wait 30 s,");
    help(3, "then press a button");
    showCounts = false;
  } else if (gopro::hasSavedCamera() && !gopro::autoReconnectEnabled() &&
             st != gopro::SCANNING && st != gopro::CONNECTING && st != gopro::SECURING) {
    // Known camera, not connected this power-on. Nothing happens until a
    // button is pressed: connecting wakes the camera.
    help(0, "turn the camera on, then");
    help(1, "press a button to connect");
    showCounts = shots::saves() + shots::goals() > 0;   // the game so far
  } else if (gopro::autoReconnectEnabled()) {
    // Mid-game drop. Presses still count - say so, or nobody will trust it.
    help(0, "reconnecting automatically", ui::COL_WARN);
    help(1, "shots still count (no HiLight)");
  } else if (gopro::hasSavedCamera()) {
    // Connecting to the camera we already paired with: no pairing steps
    // needed, it only has to be on and in range.
    help(0, "connecting to the camera");
    help(1, "keep it on and nearby");
    showCounts = shots::saves() + shots::goals() > 0;   // the game so far
  } else {
    help(0, "put camera in");
    help(1, "pairing mode first");
    help(2, "Connections >");
    help(3, "Connect Device");
    showCounts = false;
  }

  if (showCounts) drawCounts(288);

  // One small status line: tags still in flight, or how to start a new game.
  if (st == gopro::READY && gopro::hilightAck() == gopro::ACK_PENDING) {
    ui::text("waiting for camera", 314, ui::COL_DIM, &fonts::Font2, 1);
  } else if (!recording() && showCounts) {
    ui::text("hold screen 2 s = new game", 314, ui::COL_DIM, &fonts::Font2, 1);
  }

  if (g_toastUntil && millis() < g_toastUntil) {
    ui::text(g_toast, 342, ui::COL_ACCENT, &fonts::Font4, 1);
  } else if (gopro::lastError()[0]) {
    ui::text(gopro::lastError(), 342, ui::COL_GOAL, &fonts::Font2, 1);
  } else if (gopro::healthProblem()[0]) {
    ui::text(gopro::healthProblem(), 342, ui::COL_WARN, &fonts::Font4, 1);
  }

  if (recording() || (inGame() && st != gopro::READY)) {
    ui::rimHints("SAVE / HOLD UNDO", "GOAL / HOLD UNDO");
  } else if (st == gopro::READY) {
    ui::rimHints("START", "START");
  } else {
    ui::rimHints("CONNECT", "CONNECT / HOLD FORGET");
  }

  ui::batteryArc();
  ui::flashRedraw();
  M5.Display.endWrite();
}

void startCamera() {
  // Start only - if the camera's state is merely unknown we still send START,
  // because sending it twice is harmless and never sending it loses the
  // recording.
  if (gopro::startRecording()) {
    g_startSentAt = millis();
    toast("START SENT");
    ui::buzz(ui::BUZZ_DOUBLE);
  } else {
    toast("send failed");
    ui::buzz(ui::BUZZ_LONG);
  }
}

void serviceNewGameTouch() {
  if (!M5.Touch.getCount()) {
    g_touchStart = 0;
    g_touchFired = false;
    return;
  }
  const auto t = M5.Touch.getDetail(0);
  if (!t.isPressed()) return;
  if (!g_touchStart) { g_touchStart = millis(); return; }
  // Never while the camera is rolling: a resting palm mid-game must not be
  // able to zero the count.
  if (g_touchFired || recording() || millis() - g_touchStart < NEW_GAME_HOLD_MS) return;
  g_touchFired = true;
  shots::newSession();
  toast("NEW GAME");
  ui::buzz(ui::BUZZ_RAMP);
}

void onEnter() {
  gopro::begin();
  g_dirty = true;
  g_lastDraw = 0;
  g_toastUntil = 0;
  g_startSentAt = 0;   // never carry a claim across a visit to another app
  g_lastOk = gopro::hilightsConfirmed();   // do not re-announce older tags
  g_touchStart = 0;
  g_touchFired = false;
}

void onLoop() {
  gopro::service();
  pollHilightAck();

  const gopro::State st = gopro::state();
  const bool busy = (st == gopro::SCANNING || st == gopro::CONNECTING ||
                     st == gopro::SECURING);
  const bool aClick = M5.BtnA.wasClicked();
  const bool bClick = M5.BtnB.wasClicked();

  if (recording() || (inGame() && st != gopro::READY)) {
    // Counting - including while a dropped link reconnects (busy or not):
    // the shot is logged "no-link" and buzzes the alert, never lost.
    if (aClick) shots::record(false);
    if (bClick) shots::record(true);
    if (aClick || bClick) g_dirty = true;
  } else if (st == gopro::READY) {
    if (aClick || bClick) { startCamera(); g_dirty = true; }
  } else if (!busy && (aClick || bClick)) {
    // Not connected this power-on: either button connects.
    gopro::connect();
    ui::buzz(ui::BUZZ_TICK);
    g_dirty = true;
  }

  // Holds. Gated on the exit chord - see apps.h.
  if (!navChordActive()) {
    const bool aHold = M5.BtnA.wasHold();
    const bool bHold = M5.BtnB.wasHold();
    if (inGame()) {
      // undo() buzzes LONG either way; only claim a removal that happened.
      if (aHold) { const bool any = shots::saves() > 0; shots::undo(false); if (any) toast("SAVE REMOVED"); }
      if (bHold) { const bool any = shots::goals() > 0; shots::undo(true);  if (any) toast("GOAL REMOVED"); }
    } else if (bHold && !busy) {
      gopro::forgetBonds();
      toast("camera forgotten");
      ui::buzz(ui::BUZZ_LONG);
    }
  }

  serviceNewGameTouch();

  // 4 Hz: fast enough to track connection state changes driven by the worker
  // task, slow enough not to spend the session flushing the framebuffer.
  if (g_dirty || millis() - g_lastDraw >= 250) {
    draw();
    g_dirty = false;
    g_lastDraw = millis();
  }
}

void onExit() {
  // Leave the link up if connected - the shot counter will want it - and keep
  // the stack up while auto-reconnect is armed. Free the radio only if we
  // never got anywhere.
  if (!gopro::isReady() && !gopro::autoReconnectEnabled()) gopro::end();
}

}  // namespace

const App APP_GOPRO = {
  "GOPRO",
  "saves / goals / hilight",
  ui::COL_ACCENT,
  onEnter,
  onLoop,
  onExit,
};
