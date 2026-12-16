// Shared UI + haptic helpers for the round 468x468 AMOLED.
//
// All geometry constants here are hardware-verified (2026-08-15): the drawing
// surface is 468x468 in every rotation, and only the inscribed circle is
// physically present. See display-api.md.

#pragma once

#include <M5Unified.h>

namespace ui {

// --- Verified geometry -----------------------------------------------------
constexpr int W  = 468;   // M5.Display.width(), measured
constexpr int CX = 234;   // W / 2
constexpr int CY = 234;
constexpr int R  = 233;   // visible radius

// Largest axis-aligned square that fits inside the circle (side = 2R/sqrt2).
constexpr int SAFE_X0 = 69;
constexpr int SAFE_Y0 = 69;
constexpr int SAFE_W  = 330;

// Touch targets must clear a fingertip. The panel is ~10.5 px/mm, so a finger
// contact patch is 80-100 px wide - never draw a tap target smaller than this.
constexpr int MIN_TOUCH = 60;

// --- Palette ---------------------------------------------------------------
// Dark by default: on AMOLED an unlit pixel costs nothing, and this device has
// a 450 mAh battery. Bright accents, black ground.
constexpr uint16_t COL_BG     = TFT_BLACK;
constexpr uint16_t COL_TEXT   = TFT_WHITE;
constexpr uint16_t COL_DIM    = 0x7BEF;  // mid grey
constexpr uint16_t COL_SAVE   = 0x07E0;  // green
constexpr uint16_t COL_GOAL   = 0xF800;  // red
constexpr uint16_t COL_ACCENT = 0x05BF;  // cyan
constexpr uint16_t COL_WARN   = 0xFD20;  // amber

// --- Physical button colours ------------------------------------------------
// THE one place the on-screen button colours are defined. The keys are
// coloured on the device: LEFT (BtnA, G2, KEYA) is marigold, RIGHT (BtnB, G1,
// KEYB) periwinkle. Any text that tells you which button to press is drawn in
// that button's colour, so it matches the key under your finger - use
// buttonHints() below rather than ui::text() with a colour of your own, and a
// change here reaches every app. The words LEFT / RIGHT stay in the text too,
// so a hint never depends on colour alone - except in rimHints(), where the
// label's position beside its key says which button.
constexpr uint16_t COL_BTN_A = 0xED04;  // marigold   #EAA221 - LEFT button
constexpr uint16_t COL_BTN_B = 0x8CDF;  // periwinkle #8F99FB - RIGHT button

// --- Haptics ---------------------------------------------------------------
// The vibration motor is verified working (M5IOE1 PWM1 on IO9). It is the only
// feedback channel that reads without looking at the screen, so every logged
// event confirms through it. All of this is non-blocking - never delay() in an
// input handler.

// The haptic vocabulary is a real interface, not decoration: when the device
// is face down the operator cannot see the screen at all, so these patterns
// are the ONLY channel telling them what happened. Keep them distinguishable
// by feel, not just different in code.
enum Buzz : uint8_t {
  BUZZ_NONE = 0,
  BUZZ_TICK,       // one short        - a save was counted
  BUZZ_DOUBLE,     // two short        - a goal was counted
  BUZZ_LONG,       // one long         - something was removed
  BUZZ_RAMP,       // accelerating     - navigation
  BUZZ_MODE_HOME,  // LONG-short       - switched to the primary goalie
  BUZZ_MODE_AWAY,  // short-LONG       - switched to the opposing goalie
  BUZZ_ALERT,      // three insistent  - something broke (GoPro link lost)
};

void buzz(Buzz pattern);
void buzzService();   // call every loop
void buzzStop();

// --- Drawing helpers -------------------------------------------------------
void clear(uint16_t color = COL_BG);

// Centred text using the middle_center datum. `size` multiplies the font.
void text(const char* s, int y, uint16_t color, const lgfx::IFont* font, uint8_t size = 1);

// A button-hint line: the left button's label in COL_BTN_A, the right's in
// COL_BTN_B, centred as a pair on row y. Pass nullptr (or "") for either side
// to draw a one-button hint, centred on its own. Labels name the button
// ("LEFT DIMMER", "HOLD RIGHT = FORGET").
void buttonHints(const char* left, const char* right, int y,
                 const lgfx::IFont* font = &fonts::Font2);

// Button labels curved along the rim, each centred on the clock position of
// its key: left label at RIM_LEFT_DEG, right at RIM_RIGHT_DEG (degrees
// clockwise from 12 o'clock). The position says which button, so the labels
// drop the words LEFT / RIGHT ("SAVE / HOLD UNDO"). nullptr or "" skips a side.
// The glyph band is RIM_TEXT_R +/- ~8 px (Font2): inside the flash ring, and the
// battery arc is at the bottom of the rim, away from both labels.
constexpr float RIM_LEFT_DEG  = -38.0f;   // next to the left key, a little past 11 o'clock
constexpr float RIM_RIGHT_DEG =  38.0f;   // mirror of the left: the keys are symmetric about 12
constexpr int   RIM_TEXT_R    = R - 26;   // glyph centre line, 207; FLASH_R0 is R - 14
void rimHints(const char* left, const char* right,
              const lgfx::IFont* font = &fonts::Font2);

// Big 7-segment numerals (digits, colon, period and minus only).
void bigNumber(const char* s, int y, uint16_t color, uint8_t size = 3);

// Ring around the rim, `frac` of 0..1 filled clockwise from 12 o'clock.
void ring(float frac, uint16_t color, int thickness = 10);

// --- Rim bands -------------------------------------------------------------
// The flash ring and the battery arc MUST occupy disjoint radial bands. They
// used to overlap, so expiring the flash painted black over the battery arc
// and the bottom of the rim blinked out until the next full redraw.
constexpr int FLASH_R0 = R - 14;   // outer band: event confirmation
constexpr int FLASH_R1 = R - 2;
constexpr int BATT_R0  = R - 24;   // inner band: battery, never touched by flash
constexpr int BATT_R1  = R - 18;

// Rim pulse for event confirmation - visible in peripheral vision without
// obscuring the number being read. Draws immediately, then decays.
void flash(uint16_t color);
void flashService();
bool flashActive();

// Re-draw the flash ring if it is still live. Call at the END of a full screen
// redraw, otherwise clearing the screen wipes a flash that has not expired.
void flashRedraw();

// Battery arc across the bottom of the rim. Deliberately muted when healthy -
// a status indicator that is bright when nothing is wrong trains you to ignore
// it, and here it also competes with the save/goal colour vocabulary.
void batteryArc();

}  // namespace ui
