// BLE keyboard - types a stored string into whatever has focus.
//
// The motivating use is entering a username at a Windows sign-in screen.
// Read the caveat at the top of hid.h before depending on that: Windows does
// not have the BLE stack running at the sign-in screen after a REBOOT, only
// after a sign-out or a lock. This is a Windows limitation, not a bug here.
//
// Controls:
//   BtnA click -> type HID_TEXT
//   BtnA hold  -> type HID_TEXT then Enter
//   BtnB click -> start / stop advertising
//   BtnB hold  -> forget bonds (re-pair from scratch)
//   Both held  -> exit to launcher
//
// Auto-start on boot is a setting, toggled in the Settings app, so the
// keyboard can be live before you ever open this screen.

#include "apps.h"
#include "ui.h"
#include "hid.h"
#include <NimBLEDevice.h>
#include <Preferences.h>

#if __has_include("config.h")
  #include "config.h"
#endif

#ifndef HID_TEXT
  #define HID_TEXT ""
#endif

namespace {

bool     g_dirty = true;
uint32_t g_lastDraw = 0;
char     g_toast[32] = "";
uint32_t g_toastUntil = 0;

void toast(const char* s) {
  snprintf(g_toast, sizeof(g_toast), "%s", s);
  g_toastUntil = millis() + 1500;
  g_dirty = true;
}

bool configured() { return HID_TEXT[0] != '\0'; }

void draw() {
  M5.Display.startWrite();
  ui::clear();

  ui::text("BLE KEYBOARD", 76, ui::COL_DIM, &fonts::Font2, 1);

  const bool conn = hid::isConnected();
  const bool adv  = hid::isRunning();
  const char* headline = conn ? "CONNECTED" : (adv ? "ADVERTISING" : "OFF");
  ui::text(headline, 126,
           conn ? ui::COL_SAVE : (adv ? ui::COL_WARN : ui::COL_DIM),
           &fonts::Font4, 1);

  if (!configured()) {
    ui::text("HID_TEXT not set", 186, ui::COL_GOAL, &fonts::Font2, 1);
    ui::text("add it to config.h", 210, 0x39C7, &fonts::Font2, 1);
  } else {
    // Show what will be typed. This is a username, not a secret - if it were
    // a secret it should not be on a screen or in firmware.
    ui::text("types:", 182, 0x39C7, &fonts::Font2, 1);
    ui::text(HID_TEXT, 212, ui::COL_TEXT, &fonts::Font4, 1);
  }

  if (!conn) {
    ui::text("pair from Windows:", 262, 0x39C7, &fonts::Font2, 1);
    ui::text("Settings > Bluetooth", 284, 0x39C7, &fonts::Font2, 1);
    ui::text("Add device > Bluetooth", 306, 0x39C7, &fonts::Font2, 1);
  }

  if (g_toastUntil && millis() < g_toastUntil) {
    ui::text(g_toast, 340, ui::COL_ACCENT, &fonts::Font4, 1);
  }

  ui::text(conn ? "LEFT TYPE   RIGHT STOP" : "LEFT TYPE   RIGHT START", 380, 0x39C7,
           &fonts::Font2, 1);

  ui::batteryArc();
  ui::flashRedraw();
  M5.Display.endWrite();
}

void onEnter() {
  if (!hid::isRunning()) hid::begin();
  g_dirty = true;
  g_lastDraw = 0;
  g_toastUntil = 0;
}

void onLoop() {
  if (M5.BtnA.wasClicked()) {
    if (!configured()) {
      toast("no HID_TEXT");
      ui::buzz(ui::BUZZ_LONG);
    } else if (hid::typeText(HID_TEXT)) {
      toast("typed");
      ui::buzz(ui::BUZZ_TICK);
      ui::flash(ui::COL_ACCENT);
    } else {
      toast("not connected");
      ui::buzz(ui::BUZZ_LONG);
    }
  }

  if (M5.BtnB.wasClicked()) {
    if (hid::isRunning()) {
      hid::end();
      toast("stopped");
    } else {
      hid::begin();
      toast("advertising");
    }
    ui::buzz(ui::BUZZ_TICK);
    g_dirty = true;
  }

  // Gated on the exit chord - see apps.h.
  if (!navChordActive()) {
    if (M5.BtnA.wasHold()) {
      if (configured() && hid::typeText(HID_TEXT)) {
        hid::pressEnter();
        toast("typed + enter");
        ui::buzz(ui::BUZZ_DOUBLE);
      } else {
        toast("not connected");
        ui::buzz(ui::BUZZ_LONG);
      }
    }
    if (M5.BtnB.wasHold()) {
      hid::end();
      NimBLEDevice::deleteAllBonds();
      toast("bonds cleared");
      ui::buzz(ui::BUZZ_LONG);
      g_dirty = true;
    }
  }

  if (g_dirty || millis() - g_lastDraw >= 400) {
    draw();
    g_dirty = false;
    g_lastDraw = millis();
  }
}

void onExit() {
  // Deliberately left running. The whole point is to be available without
  // this screen open - the Settings toggle controls whether it starts at boot,
  // and BtnB here stops it explicitly.
}

}  // namespace

const App APP_HID = {
  "BLE KEYBOARD",
  "type a stored string",
  ui::COL_ACCENT,
  onEnter,
  onLoop,
  onExit,
};
