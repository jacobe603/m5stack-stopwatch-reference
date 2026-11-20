// Settings - screen brightness, plus a read-only view of device state.
//
// Brightness matters more than it looks on this device. The panel is AMOLED on
// a 450 mAh cell, so brightness is the single biggest lever on session
// runtime, and it is the setting most likely to need changing between a dim
// rink and a bright one.
//
// Controls:
//   BtnA (left / thumb)        click -> brightness down   hold -> minimum
//   BtnB (right / forefinger)  click -> brightness up     hold -> maximum
//   Tap the lower third                                   -> toggle advanced shot counter
//   Both buttons held                                     -> exit to launcher
//
// The toggle is on touch rather than a button because both buttons are
// already spoken for here, and this is a settings screen operated bare-handed
// while looking at it - exactly where touch belongs.
//
// ADVANCED SHOT COUNTER (sys/scadv, default OFF) turns on the second goalie,
// flip-to-switch and time of possession. Off, the shot counter records saves
// and goals on your own goalie only. See app_shotcounter.cpp.

#include "apps.h"
#include "ui.h"
#include <Preferences.h>

namespace {

constexpr uint8_t STEP    = 15;
constexpr uint8_t BR_MIN  = 10;    // never 0 - a black screen looks like a crash
constexpr uint8_t BR_MAX  = 255;

uint8_t g_bright  = 160;
bool    g_scAdv   = false;
bool    g_dirty   = true;
uint32_t g_lastDraw = 0;

void persist() {
  Preferences p;
  p.begin("sys", false);
  p.putUChar("bright", g_bright);
  p.putBool("scadv", g_scAdv);
  p.end();
}

// Read by the shot counter when it opens, so it takes effect on next entry.
void toggleAdvanced() {
  g_scAdv = !g_scAdv;
  persist();
  ui::buzz(g_scAdv ? ui::BUZZ_DOUBLE : ui::BUZZ_TICK);
  g_dirty = true;
}

void apply(uint8_t b) {
  if (b < BR_MIN) b = BR_MIN;
  if (b > BR_MAX) b = BR_MAX;
  g_bright = b;
  M5.Display.setBrightness(g_bright);
  persist();
  ui::buzz(ui::BUZZ_TICK);
  g_dirty = true;
}

void draw() {
  M5.Display.startWrite();
  ui::clear();

  ui::text("SETTINGS", 78, ui::COL_DIM, &fonts::Font2, 1);
  ui::text("BRIGHTNESS", 122, ui::COL_TEXT, &fonts::Font4, 1);

  char buf[16];
  snprintf(buf, sizeof(buf), "%u", (unsigned)((g_bright * 100 + 127) / 255));
  ui::bigNumber(buf, 196, ui::COL_ACCENT, 2);
  ui::text("percent", 246, ui::COL_DIM, &fonts::Font2, 1);

  // Brightness as a ring, which doubles as a live preview of the setting.
  ui::ring((float)g_bright / 255.0f, ui::COL_ACCENT, 10);

  // Device state worth seeing without a serial cable.
  char line[48];
  const int pct = M5.Power.getBatteryLevel();
  snprintf(line, sizeof(line), "BATT %d%%   %d mV", pct, M5.Power.getBatteryVoltage());
  ui::text(line, 302, ui::COL_DIM, &fonts::Font2, 1);

  // RTC is stored as UTC; show local time via the configured TZ rule.
  time_t now = time(nullptr);
  struct tm lt;
  localtime_r(&now, &lt);
  snprintf(line, sizeof(line), "%04d-%02d-%02d  %02d:%02d",
           lt.tm_year + 1900, lt.tm_mon + 1, lt.tm_mday, lt.tm_hour, lt.tm_min);
  ui::text(line, 328, ui::COL_DIM, &fonts::Font2, 1);

  // Advanced shot counter state, and the touch target that toggles it.
  M5.Display.drawFastHLine(ui::CX - 110, 352, 220, 0x2104);
  ui::text(g_scAdv ? "ADVANCED SHOT COUNTER: ON" : "ADVANCED SHOT COUNTER: OFF",
           372, g_scAdv ? ui::COL_SAVE : 0x5AEB, &fonts::Font2, 1);
  ui::text("tap here to change", 394, 0x39C7, &fonts::Font2, 1);

  ui::text("LEFT DIMMER  RIGHT BRIGHTER", 268, 0x39C7, &fonts::Font2, 1);

  ui::batteryArc();
  ui::flashRedraw();
  M5.Display.endWrite();
}

void onEnter() {
  Preferences p;
  p.begin("sys", true);
  g_bright  = p.getUChar("bright", 160);
  g_scAdv   = p.getBool("scadv", false);
  p.end();
  g_dirty = true;
}

void onLoop() {
  if (M5.BtnA.wasClicked()) apply(g_bright > STEP + BR_MIN ? g_bright - STEP : BR_MIN);
  if (M5.BtnB.wasClicked()) apply(g_bright + STEP > BR_MAX ? BR_MAX : g_bright + STEP);

  if (!navChordActive()) {
    if (M5.BtnA.wasHold()) apply(BR_MIN);
    if (M5.BtnB.wasHold()) apply(BR_MAX);
  }

  if (M5.Touch.getCount()) {
    auto t = M5.Touch.getDetail(0);
    if (t.wasPressed() && t.y > 340) toggleAdvanced();
  }

  // Refresh once a second so the clock and battery stay current.
  if (g_dirty || millis() - g_lastDraw >= 1000) {
    draw();
    g_dirty = false;
    g_lastDraw = millis();
  }
}

void onExit() {
  persist();
}

}  // namespace

const App APP_SETTINGS = {
  "SETTINGS",
  "brightness / info",
  ui::COL_DIM,
  onEnter,
  onLoop,
  onExit,
};
