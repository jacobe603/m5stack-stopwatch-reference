// The game session, shared by the SHOT COUNTER and GOPRO apps.
//
// One set of counts, one session CSV, one undo list - whichever app logged
// the shot. The GoPro app is meant to be enough for a whole game (user,
// 2026-12-05): LEFT = SAVE, RIGHT = GOAL while the camera records, both
// HiLighted. The shot counter adds the opponent's goalie, possession and the
// big display on top of the same session.
//
// Implemented in app_shotcounter.cpp, next to the state it owns.

#pragma once

#include <stdint.h>

namespace shots {

// Call once from setup(), after FFat is mounted and gopro::bootLog(): loads
// the session from NVS and finds its CSV.
void begin();

// Call from the launcher loop, every iteration, in any app: writes the
// camera's answers to tags as TAG rows. If only the shot counter did this,
// shots logged from the GoPro app would never get their answers recorded.
void service();

// Your goalie (HOME). Counts, persists, HiLights, logs and buzzes exactly as a
// press in the shot counter does.
void record(bool goal);
void undo(bool goal);      // removes the latest save (or goal), logged as a row

// Zeroes the counts and starts a new CSV at the next shot. The old CSV stays.
void newSession();

uint16_t saves();
uint16_t goals();

}  // namespace shots
