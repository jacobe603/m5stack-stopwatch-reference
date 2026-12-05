// GoPro BLE remote.
//
// The point of this app is HiLight tagging: press a button, and the current
// moment is marked in the recording so it can be found instantly afterwards.
// Applied to hockey, that means every shot the goalie faces becomes a
// navigable marker in the video instead of something you scrub for.
//
// This screen is the standalone proof that pairing and commands work. Once it
// is trusted, the shot counter calls gopro::hilight() directly on save/goal
// and this app becomes the place you pair and check the link.
//
// Controls:
//   EITHER click, not linked -> connect. The device does not connect at
//                 power-on (that woke a powered-off camera every time), so this
//                 press is how every period starts.
//   BtnA click -> HiLight tag
//   BtnB click -> HiLight tag while the camera is recording, otherwise START
//   BtnA hold  -> disconnect
//   BtnB hold  -> forget bonds (needed before re-pairing a camera)
//   Both held  -> exit to launcher
//
// ONCE THE CAMERA IS ROLLING, EITHER BUTTON TAGS. Tagging is the thing you do
// under pressure, without looking, with a puck coming at you - so it must not
// depend on picking the right button. The only moment the two buttons differ
// is before recording starts, which is the one moment you are not busy.
//
// WHY THERE IS NO STOP. This screen used to toggle recording from a local
// flag that was never synced with the camera: it was not reset on entry and
// survived link drops, so whenever it disagreed with reality - because the
// camera had been started on its own shutter button, say - a tap sent STOP.
// Losing a period of video to a mis-tap is not a fair trade for the
// convenience of stopping from your wrist, so the device can now only ever
// start. Stop on the camera.
//
// CONFIRMATION COMES FROM THE CAMERA. Tapping used to buzz immediately on
// writeValue() returning true, which proves only that the BLE stack accepted
// the bytes - the camera can and does ignore commands. The buzz and the rim
// flash now wait for the camera's own command response (tens of ms), so what
// you feel means "the camera took the tag", not "we sent something". A tag
// that is rejected or unanswered buzzes BUZZ_ALERT instead, and the confirmed
// count on screen is the number to compare against the tags in the footage.
//
// The screen also no longer guesses. It registers for the camera's ENCODING
// status and shows what the CAMERA reports; when the camera has not said
// anything yet it says so, rather than showing a red REC it cannot vouch for.
//
// To pair, the camera must be in pairing mode:
//   HERO11: Preferences -> Connections -> Connect Device -> Quik App
// The camera only accepts new pairings while that screen is up.

#include "apps.h"
#include "ui.h"
#include "gopro.h"

namespace {

bool     g_dirty      = true;
uint32_t g_lastDraw   = 0;
char     g_toast[32]  = "";
uint32_t g_toastUntil = 0;

// Only ever used while the camera's own state is UNKNOWN, to say what we did
// rather than what we think happened. 0 = nothing sent this session.
uint32_t g_startSentAt = 0;

// Edge detection on the CONFIRMED COUNT, not on the ack state. Tapping twice
// quickly goes PENDING -> OK -> PENDING -> OK, and a state-based edge can miss
// the middle of that entirely if a poll lands between the two - two tags, one
// buzz. Counting what the camera confirmed cannot miss one.
uint32_t g_lastOk = 0;

// One implementation, two callers - the whole point of the change is that the
// buttons cannot diverge in behaviour.
void tagHilight();
void pollHilightAck();

void toast(const char* s) {
  snprintf(g_toast, sizeof(g_toast), "%s", s);
  g_toastUntil = millis() + 1500;
  g_dirty = true;
}

// Send only. The feedback happens in pollHilightAck() when the camera answers,
// because feedback before the answer would be a claim we cannot support.
void tagHilight() {
  if (!gopro::hilight()) {
    toast("send failed");
    ui::buzz(ui::BUZZ_LONG);
  }
  g_dirty = true;
}

// Turn the camera's answers into haptics and flashes - one per answer.
void pollHilightAck() {
  const uint32_t ok = gopro::hilightsConfirmed();
  if (ok != g_lastOk) {
    const bool gained = ok > g_lastOk;   // a reset is not a tag
    g_lastOk = ok;
    if (gained) {
      toast("HILIGHT OK");
      ui::buzz(ui::BUZZ_TICK);
      ui::flash(ui::COL_ACCENT);
    }
  }

  // Consuming the event here is also what stops the launcher turning the same
  // failure into a second alert buzz - this screen already explains it.
  if (gopro::takeHilightFailEvent()) {
    // Check the status byte, not the ack state: a second tag sent in the
    // meantime has already moved the state on, but the byte is still the
    // reason this one failed.
    if (gopro::hilightAckStatus() != 0) {
      char msg[32];
      snprintf(msg, sizeof(msg), "REJECTED (%u)", (unsigned)gopro::hilightAckStatus());
      toast(msg);
    } else {
      toast("NO REPLY");
    }
    ui::buzz(ui::BUZZ_ALERT);
    ui::flash(ui::COL_GOAL);
  }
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

  // Camera health, spelled out - this is the screen you look at before the
  // game, so it can afford words the shot counter's GP line cannot.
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
    // Font4 and white, not Font2 grey: read at arm's length in a rink, this was
    // too small to see (user, 2026-12-05).
    ui::text(h, 184, gopro::healthLow() ? ui::COL_WARN : ui::COL_TEXT, &fonts::Font4, 1);
  }

  if (st == gopro::READY) {
    // Recording state is the thing you most need to confirm at a glance - so
    // it must be the camera's answer or an admission that we have none. Font4
    // rather than Font7: the 7-segment font has no letters in it.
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
          ui::text(sent, 256, ui::COL_DIM, &fonts::Font2, 1);
        } else {
          ui::text("camera has not reported", 256, ui::COL_DIM, &fonts::Font2, 1);
        }
        break;
    }
  } else if (gopro::needsPairing()) {
    // Not a range or power problem - the camera refused our key, so retrying
    // as-is will never work. The fix is on the camera; once it is in pairing
    // mode the background reconnect pairs fresh on its next attempt.
    // Pairing mode, NOT Reset Connections: that also unpairs the phone, and
    // pairing mode is enough for the next attempt to pair fresh.
    ui::text("camera is refusing this device", 210, ui::COL_WARN, &fonts::Font2, 1);
    ui::text("put camera in pairing mode", 234, 0x39C7, &fonts::Font2, 1);
    ui::text("Connections >", 262, 0x39C7, &fonts::Font2, 1);
    ui::text("Connect Device", 284, 0x39C7, &fonts::Font2, 1);
  } else if (gopro::hasSavedCamera() && !gopro::autoReconnectEnabled() &&
             st != gopro::SCANNING && st != gopro::CONNECTING && st != gopro::SECURING) {
    // Known camera, not connected this power-on (or disconnected by hand).
    // Nothing happens until a button is pressed: connecting wakes the camera.
    ui::text("turn the camera on, then", 210, 0x39C7, &fonts::Font2, 1);
    ui::text("press a button to connect", 234, 0x39C7, &fonts::Font2, 1);
  } else if (gopro::autoReconnectEnabled()) {
    // A camera we already know: no pairing mode needed, just a camera that is
    // on and in range. Saying "pairing mode" here sends you to the wrong menu.
    ui::text("reconnecting automatically", 210, 0x39C7, &fonts::Font2, 1);
    ui::text("turn the camera on", 234, 0x39C7, &fonts::Font2, 1);
  } else {
    ui::text("put camera in", 210, 0x39C7, &fonts::Font2, 1);
    ui::text("pairing mode first", 234, 0x39C7, &fonts::Font2, 1);
    ui::text("Connections >", 262, 0x39C7, &fonts::Font2, 1);
    ui::text("Connect Device", 284, 0x39C7, &fonts::Font2, 1);
  }

  // The count of tags the CAMERA confirmed on this link. This is the number to
  // check against the footage - if the camera shows fewer, it deduped them and
  // the device is not at fault.
  if (st == gopro::READY) {
    char tags[24];
    snprintf(tags, sizeof(tags), "TAGS %u", (unsigned)gopro::hilightsConfirmed());
    ui::text(tags, 288, ui::COL_ACCENT, &fonts::Font4, 1);
    if (gopro::hilightAck() == gopro::ACK_PENDING) {
      ui::text("waiting for camera", 314, ui::COL_DIM, &fonts::Font2, 1);
    }
  }

  if (g_toastUntil && millis() < g_toastUntil) {
    ui::text(g_toast, 342, ui::COL_ACCENT, &fonts::Font4, 1);
  } else if (gopro::lastError()[0]) {
    ui::text(gopro::lastError(), 342, ui::COL_GOAL, &fonts::Font2, 1);
  } else if (gopro::healthProblem()[0]) {
    ui::text(gopro::healthProblem(), 342, ui::COL_WARN, &fonts::Font4, 1);
  }

  if (st == gopro::READY) {
    if (gopro::recording() == gopro::REC_ACTIVE) {
      ui::buttonHints("LEFT HILIGHT", "RIGHT HILIGHT", 372);   // either one tags
    } else {
      ui::buttonHints("LEFT HILIGHT", "RIGHT START", 372);
    }
  } else {
    ui::buttonHints("LEFT CONNECT", "RIGHT CONNECT / HOLD FORGET", 372);
  }

  ui::batteryArc();
  ui::flashRedraw();
  M5.Display.endWrite();
}

void onEnter() {
  gopro::begin();
  g_dirty = true;
  g_lastDraw = 0;
  g_toastUntil = 0;
  g_startSentAt = 0;   // never carry a claim across a visit to another app
  g_lastOk = gopro::hilightsConfirmed();   // do not re-announce older tags
}

void onLoop() {
  gopro::service();
  pollHilightAck();

  const gopro::State st = gopro::state();
  const bool busy = (st == gopro::SCANNING || st == gopro::CONNECTING ||
                     st == gopro::SECURING);

  if (!busy) {
    if (st != gopro::READY) {
      // Not linked: EITHER button connects. One press, whichever is under the
      // thumb - this is how every period starts now.
      if (M5.BtnA.wasClicked() || M5.BtnB.wasClicked()) {
        gopro::connect();
        ui::buzz(ui::BUZZ_TICK);
        g_dirty = true;
      }
    } else if (M5.BtnA.wasClicked()) {
      tagHilight();
    }

    if (M5.BtnB.wasClicked() && st == gopro::READY) {
      // While the camera is rolling this button IS the HiLight button, same as
      // the left one. There is nothing else worth doing to a running camera
      // from here, and a wrong guess about which button to press costs a tag.
      //
      // Before that, it starts. Start only - if the camera's state is merely
      // unknown we still send START, because sending it twice is harmless and
      // never sending it loses the recording.
      if (gopro::recording() == gopro::REC_ACTIVE) {
        tagHilight();
      } else if (gopro::startRecording()) {
        g_startSentAt = millis();
        toast("START SENT");
        ui::buzz(ui::BUZZ_DOUBLE);
      } else {
        toast("send failed");
        ui::buzz(ui::BUZZ_LONG);
      }
      g_dirty = true;
    }

    // Gated on the exit chord - see apps.h.
    if (!navChordActive()) {
      if (M5.BtnA.wasHold()) {
        gopro::disconnect();
        toast("disconnected");
        ui::buzz(ui::BUZZ_LONG);
      }
      if (M5.BtnB.wasHold() && st != gopro::READY) {
        gopro::forgetBonds();
        toast("bonds cleared");
        ui::buzz(ui::BUZZ_LONG);
      }
    }
  }

  // 4 Hz: fast enough to track connection state changes driven by the worker
  // task, slow enough not to spend the session flushing the framebuffer.
  if (g_dirty || millis() - g_lastDraw >= 250) {
    draw();
    g_dirty = false;
    g_lastDraw = millis();
  }
}

void onExit() {
  // Leave the link up ONLY if connected - the shot counter will want it. But
  // free the radio entirely if we never got anywhere.
  // ...unless auto-reconnect is armed (a saved camera at power-on, or a link
  // that dropped): tearing the stack down here would silently stop it trying,
  // and leaving this screen is exactly what you do next.
  if (!gopro::isReady() && !gopro::autoReconnectEnabled()) gopro::end();
}

}  // namespace

const App APP_GOPRO = {
  "GOPRO",
  "hilight / start rec",
  ui::COL_ACCENT,
  onEnter,
  onLoop,
  onExit,
};
