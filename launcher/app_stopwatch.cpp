// Stopwatch - the app the device is named after, and the second app in the
// registry so that app switching is exercised by something real rather than a
// stub.
//
// Controls:
//   BtnA (left / thumb)        click -> start / stop    hold -> reset
//   BtnB (right / forefinger)  click -> lap             hold -> clear laps
//   Both buttons held                                   -> exit to launcher

#include "apps.h"
#include "ui.h"

namespace {

bool     g_running   = false;
uint32_t g_elapsedMs = 0;
uint32_t g_runStart  = 0;

uint32_t g_lapMs   = 0;    // most recent lap split
uint16_t g_lapNum  = 0;

bool     g_dirty = true;
uint32_t g_lastDraw = 0;

uint32_t elapsedNow() {
  return g_running ? g_elapsedMs + (millis() - g_runStart) : g_elapsedMs;
}

void startStop() {
  if (g_running) {
    g_elapsedMs += millis() - g_runStart;
    g_running = false;
  } else {
    g_runStart = millis();
    g_running = true;
  }
  ui::buzz(ui::BUZZ_TICK);
  g_dirty = true;
}

void reset() {
  g_running = false;
  g_elapsedMs = 0;
  g_lapMs = 0;
  g_lapNum = 0;
  ui::buzz(ui::BUZZ_LONG);
  g_dirty = true;
}

void lap() {
  if (!g_running && g_elapsedMs == 0) return;
  g_lapMs = elapsedNow();
  g_lapNum++;
  ui::buzz(ui::BUZZ_DOUBLE);
  ui::flash(ui::COL_ACCENT);
  g_dirty = true;
}

void formatTime(char* out, size_t n, uint32_t ms) {
  const uint32_t totalCs = ms / 10;
  snprintf(out, n, "%02u:%02u.%02u",
           (unsigned)(totalCs / 6000),
           (unsigned)((totalCs / 100) % 60),
           (unsigned)(totalCs % 100));
}

void draw() {
  M5.Display.startWrite();
  ui::clear();

  ui::text("STOPWATCH", 92, ui::COL_DIM, &fonts::Font2, 1);

  char buf[24];
  formatTime(buf, sizeof(buf), elapsedNow());
  // MM:SS.CC is 8 glyphs - size 2 keeps it inside the circle at this width.
  ui::bigNumber(buf, 210, g_running ? ui::COL_TEXT : ui::COL_DIM, 2);

  if (g_lapNum) {
    char lapbuf[24];
    formatTime(lapbuf, sizeof(lapbuf), g_lapMs);
    char label[32];
    snprintf(label, sizeof(label), "LAP %u", (unsigned)g_lapNum);
    ui::text(label, 300, ui::COL_ACCENT, &fonts::Font2, 1);
    ui::bigNumber(lapbuf, 340, ui::COL_ACCENT, 1);
  } else {
    ui::text("LEFT START/STOP  RIGHT LAP", 320, 0x39C7, &fonts::Font2, 1);
    ui::text("HOLD LEFT TO RESET", 350, 0x39C7, &fonts::Font2, 1);
  }

  ui::batteryArc();
  ui::flashRedraw();   // must come last: clear() above would have wiped it
  M5.Display.endWrite();
}

void onEnter() {
  g_dirty = true;
  g_lastDraw = 0;
}

void onLoop() {
  if (M5.BtnA.wasClicked()) startStop();
  if (M5.BtnB.wasClicked()) lap();

  // Gated on the exit chord - see apps.h.
  if (!navChordActive()) {
    if (M5.BtnA.wasHold()) reset();
    if (M5.BtnB.wasHold()) { g_lapNum = 0; g_lapMs = 0; ui::buzz(ui::BUZZ_LONG); g_dirty = true; }
  }

  // 10 Hz while running: fast enough that centiseconds look alive, slow enough
  // that the framebuffer flush is not the dominant cost.
  const uint32_t interval = g_running ? 100 : 250;
  if (g_dirty || millis() - g_lastDraw >= interval) {
    draw();
    g_dirty = false;
    g_lastDraw = millis();
  }
}

void onExit() {
  // Deliberately keeps running state in RAM - a stopwatch that silently
  // resurrects an old session is more confusing than one that starts clean.
}

}  // namespace

const App APP_STOPWATCH = {
  "STOPWATCH",
  "start / lap / reset",
  ui::COL_ACCENT,
  onEnter,
  onLoop,
  onExit,
};
