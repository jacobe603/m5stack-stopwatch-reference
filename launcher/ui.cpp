#include "ui.h"

namespace ui {

// --- Haptics ---------------------------------------------------------------
//
// A pattern is a list of millisecond durations alternating on/off, starting
// with on. Played by a small non-blocking state machine driven from
// buzzService().

namespace {

constexpr uint8_t LEVEL = 200;   // verified as clearly felt in the hand

const uint16_t PAT_TICK[]   = { 45 };
const uint16_t PAT_DOUBLE[] = { 40, 70, 40 };
const uint16_t PAT_LONG[]   = { 220 };
const uint16_t PAT_RAMP[]   = { 25, 45, 25, 45, 60 };

// Mode switches are mirror images of each other, so which one you felt is
// unambiguous even with the screen face down.
const uint16_t PAT_MODE_HOME[] = { 170, 90, 55 };   // LONG then short
const uint16_t PAT_MODE_AWAY[] = { 55, 90, 170 };   // short then LONG

// Deliberately insistent and unlike anything else: this only fires when
// something the operator relies on has stopped working.
const uint16_t PAT_ALERT[] = { 130, 70, 130, 70, 130 };

const uint16_t* g_pat    = nullptr;
uint8_t         g_patLen = 0;
uint8_t         g_step   = 0;
uint32_t        g_next   = 0;

uint16_t g_flashColor = 0;
uint32_t g_flashUntil = 0;

void startStep() {
  if (g_step >= g_patLen) {
    M5.Power.setVibration(0);
    g_pat = nullptr;
    return;
  }
  // Even steps are "on", odd steps are the gaps between pulses.
  M5.Power.setVibration((g_step % 2 == 0) ? LEVEL : 0);
  g_next = millis() + g_pat[g_step];
}

}  // namespace

void buzz(Buzz pattern) {
  switch (pattern) {
    case BUZZ_TICK:   g_pat = PAT_TICK;   g_patLen = 1; break;
    case BUZZ_DOUBLE: g_pat = PAT_DOUBLE; g_patLen = 3; break;
    case BUZZ_LONG:   g_pat = PAT_LONG;   g_patLen = 1; break;
    case BUZZ_RAMP:   g_pat = PAT_RAMP;   g_patLen = 5; break;
    case BUZZ_MODE_HOME: g_pat = PAT_MODE_HOME; g_patLen = 3; break;
    case BUZZ_MODE_AWAY: g_pat = PAT_MODE_AWAY; g_patLen = 3; break;
    case BUZZ_ALERT:     g_pat = PAT_ALERT;     g_patLen = 5; break;
    default:          buzzStop(); return;
  }
  g_step = 0;
  startStep();
}

void buzzService() {
  if (!g_pat) return;
  if ((int32_t)(millis() - g_next) < 0) return;
  g_step++;
  startStep();
}

void buzzStop() {
  M5.Power.setVibration(0);
  g_pat = nullptr;
}

// --- Drawing ---------------------------------------------------------------

void clear(uint16_t color) {
  M5.Display.fillScreen(color);
}

void text(const char* s, int y, uint16_t color, const lgfx::IFont* font, uint8_t size) {
  M5.Display.setFont(font);
  M5.Display.setTextSize(size);
  M5.Display.setTextDatum(middle_center);
  M5.Display.setTextColor(color, COL_BG);
  M5.Display.drawString(s, CX, y);
}

void buttonHints(const char* left, const char* right, int y, const lgfx::IFont* font) {
  const bool hasL = left && left[0];
  const bool hasR = right && right[0];
  if (!hasL && !hasR) return;
  if (!hasR) { text(left,  y, COL_BTN_A, font, 1); return; }
  if (!hasL) { text(right, y, COL_BTN_B, font, 1); return; }

  M5.Display.setFont(font);
  M5.Display.setTextSize(1);
  constexpr int GAP = 20;   // px between the two labels
  const int wl = M5.Display.textWidth(left);
  const int wr = M5.Display.textWidth(right);
  const int x0 = CX - (wl + GAP + wr) / 2;
  M5.Display.setTextDatum(middle_left);
  M5.Display.setTextColor(COL_BTN_A, COL_BG);
  M5.Display.drawString(left, x0, y);
  M5.Display.setTextColor(COL_BTN_B, COL_BG);
  M5.Display.drawString(right, x0 + wl + GAP, y);
}

namespace {
// Draws s centred on angle `centreDeg` (clockwise from 12 o'clock) along the
// circle of radius RIM_TEXT_R, reading clockwise, each glyph rotated to the
// tangent. Glyphs are rendered into a small sprite and rotated onto the
// framebuffer with black as the transparent key, so neighbours never erase
// each other.
void arcText(const char* s, float centreDeg, uint16_t color, const lgfx::IFont* font) {
  static M5Canvas glyph(&M5.Display);
  constexpr int G = 40;   // sprite side; Font4 glyphs are 26 px tall
  if (!glyph.getBuffer()) {
    glyph.setColorDepth(16);
    if (!glyph.createSprite(G, G)) return;
  }
  glyph.setFont(font);
  glyph.setTextSize(1);
  glyph.setTextDatum(middle_center);
  glyph.setTextColor(color);

  M5.Display.setFont(font);
  M5.Display.setTextSize(1);
  const float r = (float)RIM_TEXT_R;
  const float total = (float)M5.Display.textWidth(s);
  float along = -total / 2.0f;   // arc length from the centre angle, px

  char one[2] = {0, 0};
  for (const char* p = s; *p; ++p) {
    one[0] = *p;
    const float w = (float)M5.Display.textWidth(one);
    const float deg = centreDeg + (along + w / 2.0f) / r * 57.29578f;
    along += w;
    if (*p == ' ') continue;
    const float rad = deg / 57.29578f;
    const float x = CX + r * sinf(rad);
    const float y = CY - r * cosf(rad);
    glyph.fillSprite(TFT_BLACK);
    glyph.drawString(one, G / 2, G / 2);
    glyph.pushRotateZoomWithAA(&M5.Display, x, y, deg, 1.0f, 1.0f, (uint16_t)TFT_BLACK);
  }
}
}  // namespace

void rimHints(const char* left, const char* right, const lgfx::IFont* font) {
  if (left && left[0])   arcText(left,  RIM_LEFT_DEG,  COL_BTN_A, font);
  if (right && right[0]) arcText(right, RIM_RIGHT_DEG, COL_BTN_B, font);
}

void bigNumber(const char* s, int y, uint16_t color, uint8_t size) {
  // Font7 is the 48px seven-segment face: digits, colon, period, minus only.
  text(s, y, color, &fonts::Font7, size);
}

void ring(float frac, uint16_t color, int thickness) {
  if (frac < 0) frac = 0;
  if (frac > 1) frac = 1;
  // fillArc angles are degrees clockwise with 0 at 3 o'clock, so start at -90
  // to begin at 12 o'clock.
  const int a0 = -90;
  const int a1 = -90 + (int)(360.0f * frac);
  if (a1 <= a0) return;
  M5.Display.fillArc(CX, CY, R - thickness, R - 2, a0, a1, color);
}

void flash(uint16_t color) {
  g_flashColor = color;
  g_flashUntil = millis() + 140;
  M5.Display.fillArc(CX, CY, FLASH_R0, FLASH_R1, 0, 360, color);
}

void flashService() {
  if (!g_flashUntil) return;
  if ((int32_t)(millis() - g_flashUntil) < 0) return;
  g_flashUntil = 0;
  // Only the flash band. The battery arc lives further in and is not touched.
  M5.Display.fillArc(CX, CY, FLASH_R0, FLASH_R1, 0, 360, COL_BG);
}

bool flashActive() { return g_flashUntil != 0; }

void flashRedraw() {
  if (g_flashUntil) {
    M5.Display.fillArc(CX, CY, FLASH_R0, FLASH_R1, 0, 360, g_flashColor);
  }
}

void batteryArc() {
  const int pct = M5.Power.getBatteryLevel();

  // Muted grey while there is plenty left; only earns colour when it matters.
  uint16_t c = 0x4A69;              // dim grey-blue
  if (pct < 40) c = COL_WARN;       // amber
  if (pct < 15) c = COL_GOAL;       // red

  // Bottom quarter of the rim: 45..135 degrees (clockwise from 3 o'clock).
  const int a0 = 45;
  const int span = 90;
  M5.Display.fillArc(CX, CY, BATT_R0, BATT_R1, a0, a0 + span, 0x18E3);
  if (pct > 0) {
    M5.Display.fillArc(CX, CY, BATT_R0, BATT_R1, a0, a0 + (span * pct) / 100, c);
  }
}

}  // namespace ui
