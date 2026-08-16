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
//   BtnA click -> HiLight tag  (or connect, when not linked)
//   BtnB click -> start / stop recording
//   BtnA hold  -> disconnect
//   BtnB hold  -> forget bonds (needed before re-pairing a camera)
//   Both held  -> exit to launcher
//
// To pair, the camera must be in pairing mode:
//   HERO12: Preferences -> Connections -> Connect Device -> Quik App
// The camera only accepts new pairings while that screen is up.

#include "apps.h"
#include "ui.h"
#include "gopro.h"

namespace {

bool     g_recording = false;
bool     g_dirty     = true;
uint32_t g_lastDraw  = 0;
char     g_toast[32] = "";
uint32_t g_toastUntil = 0;

void toast(const char* s) {
  snprintf(g_toast, sizeof(g_toast), "%s", s);
  g_toastUntil = millis() + 1500;
  g_dirty = true;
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

  if (st == gopro::READY) {
    // Recording state is the thing you most need to confirm at a glance.
    ui::text(g_recording ? "REC" : "IDLE", 232,
             g_recording ? ui::COL_GOAL : ui::COL_DIM, &fonts::Font7, 2);
  } else {
    ui::text("put camera in", 210, 0x39C7, &fonts::Font2, 1);
    ui::text("pairing mode first", 234, 0x39C7, &fonts::Font2, 1);
    ui::text("Connections >", 262, 0x39C7, &fonts::Font2, 1);
    ui::text("Connect Device", 284, 0x39C7, &fonts::Font2, 1);
  }

  if (g_toastUntil && millis() < g_toastUntil) {
    ui::text(g_toast, 320, ui::COL_ACCENT, &fonts::Font4, 1);
  } else if (gopro::lastError()[0]) {
    ui::text(gopro::lastError(), 320, ui::COL_GOAL, &fonts::Font2, 1);
  }

  if (st == gopro::READY) {
    ui::text("LEFT HILIGHT  RIGHT REC", 372, 0x39C7, &fonts::Font2, 1);
  } else {
    ui::text("LEFT CONNECT  RIGHT FORGET", 372, 0x39C7, &fonts::Font2, 1);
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
}

void onLoop() {
  gopro::service();

  const gopro::State st = gopro::state();
  const bool busy = (st == gopro::SCANNING || st == gopro::CONNECTING ||
                     st == gopro::SECURING);

  if (!busy) {
    if (M5.BtnA.wasClicked()) {
      if (st == gopro::READY) {
        if (gopro::hilight()) {
          toast("HILIGHT");
          ui::buzz(ui::BUZZ_TICK);
          ui::flash(ui::COL_ACCENT);
        } else {
          toast("send failed");
          ui::buzz(ui::BUZZ_LONG);
        }
      } else {
        gopro::connect();
        ui::buzz(ui::BUZZ_TICK);
        g_dirty = true;
      }
    }

    if (M5.BtnB.wasClicked() && st == gopro::READY) {
      const bool want = !g_recording;
      if (gopro::shutter(want)) {
        g_recording = want;
        toast(want ? "RECORDING" : "STOPPED");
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
  if (!gopro::isReady()) gopro::end();
}

}  // namespace

const App APP_GOPRO = {
  "GOPRO",
  "hilight / record",
  ui::COL_ACCENT,
  onEnter,
  onLoop,
  onExit,
};
