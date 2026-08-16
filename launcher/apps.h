// App framework for the StopWatch launcher.
//
// An app is four functions and some metadata. No virtual dispatch, no dynamic
// allocation - the whole registry is a static table in launcher.ino, so adding
// an app is one entry plus one .cpp file.
//
// Contract:
//   onEnter()  called once when the app becomes active. Draw your full screen.
//   onLoop()   called every iteration while active. M5.update() has already
//              run, so button and touch state is fresh. Must not block.
//   onExit()   called once when leaving. Persist anything not already saved.
//
// --- Navigation is owned by the launcher, not by apps ----------------------
//
// Returning to the launcher is BOTH BUTTONS HELD TOGETHER. This matches the
// factory firmware ("press and hold Button A and Button B at the same time to
// enter the main menu"), so anyone who has used the device already knows it,
// and it leaves BOTH single-button holds free for app use.
//
// The catch: while the chord is being formed, each button also crosses its own
// hold threshold and would fire the app's hold action. Apps MUST therefore
// gate every hold action on navChordActive():
//
//     if (M5.BtnA.wasHold() && !navChordActive()) removeSave();
//
// Convention across apps:
//   BtnA click -> primary action      BtnA hold -> undo the primary action
//   BtnB click -> secondary action    BtnB hold -> undo the secondary action

#pragma once

#include <M5Unified.h>

struct App {
  const char* name;
  const char* subtitle;
  uint16_t    color;
  void (*onEnter)();
  void (*onLoop)();
  void (*onExit)();
};

// Per-button hold threshold. Longer than M5Unified's 500 ms default so that a
// deliberate hold is distinct from a slow click.
constexpr uint32_t HOLD_MS = 600;

// How long BOTH buttons must be held together to leave an app. Must exceed
// HOLD_MS so the chord is reachable after the individual holds have fired.
constexpr uint32_t EXIT_CHORD_MS = 1000;

// True while both buttons are physically down. Apps gate their hold actions on
// this so forming the exit chord does not also trigger an app action.
bool navChordActive();

// Lets an app ask to be closed programmatically.
void requestExitToLauncher();

// Force the launcher to open a specific app, from anywhere. Used when
// something time-critical arrives in the background - a Claude permission
// prompt blocks a session until it is answered, so it must interrupt whatever
// is on screen rather than wait to be found.
void requestApp(const App* app);

// --- Registered apps -------------------------------------------------------
extern const App APP_SHOTCOUNTER;
extern const App APP_STOPWATCH;
extern const App APP_WIFI;
extern const App APP_GOPRO;
extern const App APP_HID;
extern const App APP_BUDDY;
extern const App APP_LOGS;
extern const App APP_SETTINGS;
