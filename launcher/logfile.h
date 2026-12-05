// Session event log on FATFS - the record you sync against video.
//
// One CSV per session on the 9.9 MB `ffat` partition (the app3M_fat9M_16MB
// table this board builds with by default). Rows are appended as events
// happen, and THE FILE IS CLOSED AFTER EVERY WRITE: the power button is
// PMIC-wired, so a session can end at any instant with no warning, and a file
// left open would lose its tail. Same reasoning as the counters going to NVS
// on every press.
//
// Long filenames are safe here - m5stack esp32 3.3.8 builds FATFS with
// CONFIG_FATFS_LFN_STACK=y and CONFIG_FATFS_MAX_LFN=255 - so each file is
// named for the local time the session started.
//
// TIMESTAMPS, which is the whole point of this file existing:
//   Every row carries BOTH a UTC instant and local wall-clock time, because
//   the RTC stores UTC (see app_wifi.cpp) while video files are stamped in
//   local time. It also carries the session clock, so a row can be matched
//   either to a camera's timeline or to the number that was on the screen.

#pragma once

#include <stddef.h>
#include <stdint.h>

namespace logfile {

// Mounts FFat, formatting the partition if it has never been used. Idempotent.
// Call once at boot: a virgin partition takes real time to format, and that
// cost must not land on the first save of a game.
bool begin();
bool mounted();

struct Event {
  const char* type;      // SAVE, GOAL, SAVE_REMOVED, GOAL_REMOVED, START, PAUSE, RESUME
  const char* goalie;    // HOME, OPP, or "-" when the event belongs to neither
  uint32_t    sessionMs; // session clock at the moment of the event
  // That goalie's running totals AFTER the event. NEGATIVE means "not
  // applicable" and writes an empty CSV field - a clock event belongs to no
  // goalie, and writing 0,0 for it makes the counts look like they reset
  // mid-game to anything that plots them.
  int32_t     sv, ga;
  uint32_t    possUsMs;  // possession split so far, both sides
  uint32_t    possThemMs;
  // GoPro HiLight bookkeeping, so the CSV says which shots have NO marker in
  // the video and must be found by hand. A shot row carries the tag's id and
  // how it left the device ("sent", "no-link", "send-failed"); the camera's
  // answer arrives tens of ms later as its own TAG row with the same id
  // ("confirmed", "rejected", "timeout"). 0 / "" (or nullptr) = no tag, and
  // writes empty fields.
  uint32_t    tagId;
  const char* tag;
  // Device time, for matching tags to the HiLights in the footage by their
  // GAPS (see shot-counter.md, "Matching tags to footage"). sent_ms is millis()
  // when the HiLight was sent - on the shot row and on its TAG row alike - or,
  // for an untagged shot (no-link), when the shot was logged. 0 = empty: clock
  // rows carry none. millis() restarts at every power-on, so `boot` says which
  // power-on it counts from; gaps are only meaningful within one boot.
  uint32_t    sentMs;
  uint32_t    boot;
  // SAVE or GOAL on every row about a shot - the shot itself, its TAG row and
  // a removal - so a confirmed TAG row alone says what its HiLight marks,
  // without joining back to the shot row. "" / nullptr on clock rows.
  const char* shot;
};

// Creates a file named for the current local time, writes the header row, and
// returns the path. Returns "" if the filesystem is unavailable.
const char* startSession();

// Appends one row. Opens and closes the file per call - see the note above.
bool append(const char* path, const Event& e);

// True if the file starts with this build's header row - or does not exist
// (append() will create it with the right one). False means it was written by
// a build with different columns and must not be appended to.
bool headerCurrent(const char* path);

// --- Browsing, for the LOGS app --------------------------------------------
int    fileCount();
size_t bytesUsed();
size_t bytesTotal();

// --- USB serial export, for tools/pulllogs.py -------------------------------
// LOGLIST     -> "LOGLIST <n>\n", n lines "<path> <bytes>\n", "LOGEND\n"
// LOGCAT path -> "LOGFILE <path> <bytes>\n", exactly <bytes> bytes, "\nLOGEND\n"
//                (or "LOGFILE ERR <path>\nLOGEND\n")
void serialList();
void serialCat(const char* path);

}  // namespace logfile
