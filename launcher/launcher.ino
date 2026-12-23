// M5Stack StopWatch launcher.
//
// A shell that owns the hardware and hands control to one app at a time. Apps
// are a static table (see apps.h) - adding one is a table entry plus a .cpp,
// with no changes to this file beyond the entry itself.
//
// Build/flash:
//   arduino-cli compile --fqbn m5stack:esp32:m5stack_stopwatch launcher
//   arduino-cli upload  --fqbn m5stack:esp32:m5stack_stopwatch -p COM7 launcher
//
// If the screen stays dark, PSRAM is not set to OPI - see build-setup.md.
// If serial is silent and the green LED is flashing, the board is in download
// mode: short-press the power button. See lessons-learned.md.
//
// Navigation:
//   Launcher   BtnB click -> next app     BtnA click -> open
//              rim dial   -> slide a finger around the outer ring to move
//                            through the apps in either direction, or land on
//                            a segment to jump straight to it. NEVER opens.
//   In an app  BOTH BUTTONS HELD          -> back to the launcher

#include <M5Unified.h>
#include <Preferences.h>
#include "apps.h"
#include "ui.h"
#include "gopro.h"
#include "shots.h"
#include "ble_core.h"
#include "logfile.h"

#include <time.h>
#include <math.h>

#if __has_include("config.h")
  #include "config.h"
#endif
#ifndef BLE_DEVICE_NAME
  // The name the GoPro records for this device when it pairs.
  #define BLE_DEVICE_NAME "Goalie StopWatch"
#endif
#ifndef TZ_POSIX
  #define TZ_POSIX "UTC0"
#endif

// --- Registry --------------------------------------------------------------
// Order is the order they appear in the launcher. Shot counter first: it is
// the reason this device exists.
const App* const APPS[] = {
  &APP_SHOTCOUNTER,
  &APP_STOPWATCH,
  &APP_WIFI,
  &APP_GOPRO,
  &APP_LOGS,
  &APP_SETTINGS,
};
constexpr int APP_COUNT = sizeof(APPS) / sizeof(APPS[0]);

int  g_sel     = 0;       // highlighted app in the launcher
int  g_active  = -1;      // index of the running app, -1 = in the launcher
bool g_dirty   = true;
bool g_exitReq = false;

// Chord state. `g_chordLatched` blocks a second exit until both buttons come
// back up, so one long press cannot exit twice.
uint32_t g_chordStart   = 0;
bool     g_chordLatched = false;

Preferences g_sys;

bool navChordActive() {
  return M5.BtnA.isPressed() && M5.BtnB.isPressed();
}

// --- Screenshots ------------------------------------------------------------
// Dump the panel's framebuffer over USB serial on request, so any screen can
// be captured as real pixels without a camera.
//
// Serial rather than the Wi-Fi server on purpose: that server only runs while
// the SESSION LOGS app is open, so it could only ever photograph itself. This
// runs from the launcher loop and therefore works on every screen, in every
// app, with the radio off.
//
// Throughput is fine despite the nominal 115200: this board's Serial is the
// ESP32-S3's native USB-Serial/JTAG, where the baud rate is ignored and the
// link runs at USB full speed. 438 KB moves in about a second.

void sendScreenshot() {
  const int w = M5.Display.width(), h = M5.Display.height();
  // Header first so the host knows the geometry and pixel order rather than
  // hard-coding 468x468 - the panel dimensions are a hardware fact this repo
  // has already had to correct once.
  //
  // BIG-endian, verified by capture: M5GFX keeps the framebuffer in the byte
  // order the CO5300 wants over QSPI, and readRect() hands it back unchanged.
  // Decoding it as little-endian is not obviously broken - it produces a
  // plausible image with wrong colours (green reads as red), which is worse
  // than a crash. The format is named on the wire so the host never guesses.
  // Snapshot the WHOLE framebuffer before sending any of it.
  //
  // Reading row-by-row straight to the wire takes ~1.6 s, and anything that
  // repaints inside that window tears the image: the usage-limits page,
  // which redraws its arcs twice a second, came out with the top half from
  // one frame and the bottom half from the next - 43,000 pixels different
  // between two consecutive captures of a screen that looked static.
  //
  // The copy is 438 KB out of ~7.9 MB free PSRAM and completes in
  // milliseconds, so nothing can change underneath it.
  const size_t px = (size_t)w * h;
  uint16_t* fb = (uint16_t*)ps_malloc(px * sizeof(uint16_t));
  if (!fb) {
    Serial.println("SCREENSHOT ERR nomem");
    return;
  }
  M5.Display.readRect(0, 0, w, h, fb);

  Serial.printf("SCREENSHOT %d %d rgb565be\n", w, h);
  const uint8_t* p = (const uint8_t*)fb;
  size_t left = px * sizeof(uint16_t);
  while (left) {
    const size_t n = (left > 1024) ? 1024 : left;
    Serial.write(p, n);
    p += n;
    left -= n;
  }
  Serial.flush();
  free(fb);
}

// Reads a line and fires on the exact token. A distinctive word rather than a
// single byte so line noise or a stray keypress in a terminal cannot dump
// 438 KB into the middle of someone's log capture.
void serviceScreenshot() {
  // Room for "LOGCAT " plus a session path ("/shots-YYYYMMDD-HHMM-N.csv").
  static char buf[64];
  static uint8_t n = 0;
  while (Serial.available()) {
    const char c = (char)Serial.read();
    if (c == '\n' || c == '\r') {
      buf[n] = '\0';
      if (strcmp(buf, "SCREENSHOT") == 0) sendScreenshot();
      // Session logs over USB - see tools/pulllogs.py.
      else if (strcmp(buf, "LOGLIST") == 0) logfile::serialList();
      else if (strncmp(buf, "LOGCAT ", 7) == 0) logfile::serialCat(buf + 7);
      // GoPro link state now: saved camera, bond store, key backup.
      else if (strcmp(buf, "BLEINFO") == 0) gopro::serialInfo();
      n = 0;
    } else if (n < sizeof(buf) - 1) {
      buf[n++] = c;
    } else {
      n = 0;   // overlong - cannot be our token, resync on the next newline
    }
  }
}

// --- Rim dial ---------------------------------------------------------------
// The position ring doubles as the control that drives it. A finger anywhere on
// the outer band selects the app whose segment it is over, so sliding around
// the rim moves through the list in either direction and landing on a segment
// jumps straight to it.
//
// The inner disc is deliberately dead. An absolute dial means a touch MOVES the
// selection to wherever it landed, so the region that does that has to be one
// you only reach on purpose - otherwise a thumb resting on the middle of the
// screen silently changes what the open button will launch.

constexpr int DIAL_R_MIN = 140;   // ~60% of the visible radius

// Returns the app index under a touch, or -1 if the touch is off the dial.
int dialIndexFor(int tx, int ty) {
  const float dx = (float)tx - ui::CX, dy = (float)ty - ui::CY;
  if (dx * dx + dy * dy < (float)DIAL_R_MIN * DIAL_R_MIN) return -1;

  // Screen y grows downward, so atan2 already increases clockwise - the same
  // direction fillArc sweeps. Adding 90 puts zero at 12 o'clock, matching the
  // "-90 + i * span" the ring is drawn with, so the maths cannot drift out of
  // step with the picture.
  float deg = atan2f(dy, dx) * 180.0f / (float)M_PI + 90.0f;
  while (deg <    0.0f) deg += 360.0f;
  while (deg >= 360.0f) deg -= 360.0f;
  return (int)(deg * APP_COUNT / 360.0f) % APP_COUNT;
}

void requestExitToLauncher() { g_exitReq = true; }

const App* g_pendingApp = nullptr;
void requestApp(const App* app) { g_pendingApp = app; }

// --- Persistent system settings --------------------------------------------

uint8_t loadBrightness() {
  g_sys.begin("sys", true);
  const uint8_t b = g_sys.getUChar("bright", 160);
  g_sys.end();
  return b;
}

void saveBrightness(uint8_t b) {
  g_sys.begin("sys", false);
  g_sys.putUChar("bright", b);
  g_sys.end();
}

// --- Launcher UI -----------------------------------------------------------

void drawLauncher() {
  const App* a = APPS[g_sel];

  M5.Display.startWrite();
  ui::clear();

  // Position ring: one segment per app, current one lit. On a round screen
  // this reads better than a scrollbar.
  for (int i = 0; i < APP_COUNT; i++) {
    const int span = 360 / APP_COUNT;
    const int a0 = -90 + i * span + 3;
    const int a1 = -90 + (i + 1) * span - 3;
    M5.Display.fillArc(ui::CX, ui::CY, ui::FLASH_R0, ui::FLASH_R1, a0, a1,
                       (i == g_sel) ? a->color : 0x2104);
  }

  ui::text(a->name, 200, a->color, &fonts::Font4, 1);
  ui::text(a->subtitle, 244, ui::COL_DIM, &fonts::Font2, 1);

  char pos[16];
  snprintf(pos, sizeof(pos), "%d / %d", g_sel + 1, APP_COUNT);
  ui::text(pos, 300, 0x39C7, &fonts::Font2, 1);

  ui::buttonHints("LEFT OPEN", "RIGHT NEXT", 350);
  ui::text("OR SLIDE THE RIM", 374, 0x2124, &fonts::Font2, 1);

  ui::batteryArc();
  M5.Display.endWrite();
}

void enterApp(int idx) {
  g_active = idx;
  g_exitReq = false;
  ui::buzz(ui::BUZZ_RAMP);
  if (APPS[idx]->onEnter) APPS[idx]->onEnter();
}

void leaveApp() {
  if (g_active >= 0 && APPS[g_active]->onExit) APPS[g_active]->onExit();
  g_active = -1;
  g_exitReq = false;
  g_dirty = true;
  ui::buzz(ui::BUZZ_RAMP);
}

// --- Arduino entry points --------------------------------------------------

void setup() {
  auto cfg = M5.config();
  M5.begin(cfg);

  Serial.begin(115200);
  delay(2000);   // USB CDC needs time to enumerate before the first write

  Serial.println();
  Serial.println("===== StopWatch launcher =====");
  Serial.printf("Board id:   %d (30 == StopWatch)\n", (int)M5.getBoard());
  Serial.printf("Display:    %d x %d\n", M5.Display.width(), M5.Display.height());
  Serial.printf("PSRAM free: %u bytes\n", ESP.getFreePsram());
  Serial.printf("Apps:       %d\n", APP_COUNT);

  // PORT.A's 5 V boost is ON after M5.begin() - measured, not assumed. Nothing
  // is plugged into it, so switch it off rather than run the boost converter
  // all session on a 450 mAh cell.
  M5.Power.setExtOutput(false);

  M5.BtnA.setHoldThresh(HOLD_MS);
  M5.BtnB.setHoldThresh(HOLD_MS);

  // The RTC is treated as UTC throughout; local time comes from the POSIX TZ
  // rule applied at display time, so DST is handled without a re-sync.
  //
  M5.Rtc.setSystemTimeFromRtc();

  // The TZ rule is installed HERE, and the order is not negotiable.
  //
  // Two reasons it has to be at boot at all: configTzTime() in the Wi-Fi app
  // sets TZ as a side effect, so without this, local time silently equals UTC
  // on any boot where you have not run a sync.
  //
  // And it has to come AFTER setSystemTimeFromRtc(), because that function
  // forces TZ=GMT0 so mktime() reads the RTC as UTC, then restores the old
  // value WITHOUT calling tzset() again (M5Unified RTC_Class.cpp) - so the C
  // library goes on using GMT0 no matter what the variable says. Setting TZ
  // before that call looks correct and does nothing.
  setenv("TZ", TZ_POSIX, 1);
  tzset();

  // Mount the log filesystem at boot. A virgin ffat partition has to be
  // formatted on first use, and that cost must not land on the first save of a
  // game - which is where a lazy mount would put it.
  Serial.printf("FFat:       %s\n", logfile::begin() ? "mounted" : "UNAVAILABLE");

  // Print the clock at boot. Session logs are only as useful as their
  // timestamps, and a wrong RTC is invisible until you open a CSV and find it
  // stamped decades away - so surface it where it gets noticed.
  {
    const time_t now = time(nullptr);
    struct tm lt;
    localtime_r(&now, &lt);
    char when[32];
    strftime(when, sizeof(when), "%Y-%m-%d %H:%M:%S", &lt);
    Serial.printf("Clock:      %s local%s\n", when,
                  (lt.tm_year + 1900 < 2020 || lt.tm_year + 1900 > 2040)
                      ? "   <-- IMPLAUSIBLE, run the WI-FI TIME app" : "");
  }

  M5.Display.setBrightness(loadBrightness());

  // Set the BLE name before anything can bring the stack up - it is baked in
  // at init() and cannot be changed afterwards.
  blecore::setName(BLE_DEVICE_NAME);

  // Boot line in /ble.log (boot number, reset reason, saved camera). No
  // connect: the device used to reconnect at power-on, which woke a
  // powered-off camera on every power-up. Connecting is a button press in the
  // GoPro app now (2026-12-05).
  gopro::bootLog();

  // The game session is shared by the shot counter and the GoPro app, so it
  // is loaded here rather than when one of them opens (shots.h).
  shots::begin();

  // Boot straight into the GoPro app rather than the launcher: pairing and
  // starting the camera is the first thing done at the rink, and one press
  // there connects. loop() performs the switch.
  requestApp(&APP_GOPRO);
}

void loop() {
  M5.update();
  ui::buzzService();
  ui::flashService();
  serviceScreenshot();   // works in every app; see tools/screenshot.py

  // GoPro keep-alive and auto-reconnect run here rather than inside an app,
  // so the link survives switching apps and the shot counter never has to
  // care about BLE plumbing.
  gopro::service();
  shots::service();   // the camera's answer to each tag, as a CSV row - any app
  if (gopro::takeLinkLostEvent()) ui::buzz(ui::BUZZ_ALERT);
  if (gopro::takeSwapReadyEvent()) ui::buzz(ui::BUZZ_RAMP);   // battery may come out
  // Camera battery, recording time, card or temperature just got worse. Felt
  // in any app, because the person counting shots is not reading the GoPro
  // screen; the shot counter's GP line says which one it was.
  if (gopro::takeHealthAlertEvent()) ui::buzz(ui::BUZZ_ALERT);

  if (g_pendingApp) {
    const App* want = g_pendingApp;
    g_pendingApp = nullptr;
    for (int i = 0; i < APP_COUNT; i++) {
      if (APPS[i] != want) continue;
      if (g_active == i) break;          // already there
      if (g_active >= 0) leaveApp();
      g_sel = i;
      enterApp(i);
      return;
    }
  }

  if (g_active < 0) {
    // --- Launcher ---
    if (M5.BtnB.wasClicked()) {
      g_sel = (g_sel + 1) % APP_COUNT;
      ui::buzz(ui::BUZZ_TICK);
      g_dirty = true;
    }
    if (M5.BtnA.wasClicked()) {
      enterApp(g_sel);
      return;
    }
    if (M5.Touch.getCount()) {
      auto t = M5.Touch.getDetail(0);
      // isPressed(), not wasPressed(): the selection has to track the finger
      // for the whole drag, not just where it first landed.
      if (t.isPressed()) {
        const int idx = dialIndexFor(t.x, t.y);
        // Touch only ever CHANGES the highlight - it never launches. Opening
        // an app is a deliberate button press, so a stray touch while the
        // device is being picked up cannot drop you into an app.
        if (idx >= 0 && idx != g_sel) {
          g_sel = idx;
          ui::buzz(ui::BUZZ_TICK);   // one tick per app crossed, so the list
          g_dirty = true;            // can be felt going by without looking
        }
      }
    }
    if (g_dirty) { drawLauncher(); g_dirty = false; }
    return;
  }

  // --- Inside an app ---
  // Exit is both buttons held. Apps gate their own hold actions on
  // navChordActive() so forming the chord does not also fire them.
  if (navChordActive()) {
    if (!g_chordLatched) {
      if (g_chordStart == 0) {
        g_chordStart = millis();
      } else if (millis() - g_chordStart >= EXIT_CHORD_MS) {
        g_chordLatched = true;
        g_chordStart = 0;
        leaveApp();
        return;
      }
    }
  } else {
    g_chordStart = 0;
    // Only clear the latch once BOTH buttons are up, so the tail of the chord
    // release cannot start a new one.
    if (!M5.BtnA.isPressed() && !M5.BtnB.isPressed()) g_chordLatched = false;
  }

  if (g_exitReq) {
    leaveApp();
    return;
  }

  if (APPS[g_active]->onLoop) APPS[g_active]->onLoop();

  // AFTER the app, deliberately. A HiLight the camera did not confirm is a
  // shot with no marker in the video, and during a game that must be felt at
  // the time rather than discovered in the edit. But the event is one-shot, so
  // consuming it before dispatching the app would starve the GoPro screen of
  // the only thing it needs to show WHY the tag failed. The app gets first
  // refusal; this catches everything it does not handle.
  if (gopro::takeHilightFailEvent()) ui::buzz(ui::BUZZ_ALERT);
}
