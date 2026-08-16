// Claude Hardware Buddy - the official Claude desktop BLE protocol.
//
// Implements the wire protocol documented at
// https://github.com/anthropics/claude-desktop-buddy (REFERENCE.md), so the
// StopWatch shows live Claude Code / Cowork session state and can answer
// permission prompts from the device.
//
// Transport is the Nordic UART Service with newline-delimited UTF-8 JSON:
//
//   Service  6e400001-b5a3-f393-e0a9-e50e24dcca9e
//   RX (W)   6e400002-...   desktop -> device
//   TX (N)   6e400003-...   device  -> desktop
//
// TWO THINGS THE PROTOCOL REQUIRES THAT ARE EASY TO MISS:
//
//   1. The advertised name MUST START WITH "Claude" or the desktop's device
//      picker filters it out. NimBLE has one global name, so HID_DEVICE_NAME
//      in config.h has to satisfy this too - the default is "Claude StopWatch".
//
//   2. Notifications fragment at the MTU boundary. Both ends must accumulate
//      bytes until a '\n' before parsing. A parser that assumes one write is
//      one JSON object will work in testing and fail on the first long line.
//
// Enabling it on the desktop side (it is off by default):
//   Help -> Troubleshooting -> Enable Developer Mode
//   Developer -> Open Hardware Buddy... -> Connect

#pragma once

#include <stdint.h>

namespace buddy {

// Registers the GATT builder with blecore. Call once at boot, BEFORE anything
// brings the BLE stack up - see the GATT note in ble_core.h.
void registerGatt();

void begin();
void end();
bool isRunning();
bool isConnected();

// --- Live session state, from the heartbeat snapshot -----------------------
// The desktop sends a snapshot whenever something changes, plus a keepalive
// every 10 s. No snapshot for ~30 s means the link is stale.

// The transcript feed: `entries` in the snapshot, NEWEST FIRST, lines like
// "10:42 git push". Copied into fixed storage rather than kept as pointers,
// because the JsonDocument they arrive in dies with the BLE callback while the
// draw loop reads them later, on another task.
//
// FEED_CHARS is set by the screen, not the protocol: left-aligned Font2 from
// x=78 runs out of circle at about 43 characters. A feed line is already a
// summary, so truncating one is cheap - unlike a permission hint, where the
// dangerous part is at the end.
constexpr int FEED_MAX   = 6;
constexpr int FEED_CHARS = 44;

struct Snapshot {
  int  total       = 0;   // all sessions
  int  running     = 0;   // actively generating
  int  waiting     = 0;   // blocked on a permission prompt
  long tokens      = 0;   // output tokens since the desktop app started
  long tokensToday = 0;   // output tokens since local midnight
  char msg[64]     = "";  // one-line summary, sized for a small display
  int  feedN       = 0;   // entries actually held
  char feed[FEED_MAX][FEED_CHARS] = {};

  // --- Subscription rate limits: the 5-hour and 7-day windows -------------
  // From the CLI bridge ONLY. The desktop protocol carries no quota data,
  // and no API exposes these - Claude Code surfaces them only in the JSON it
  // pipes to a statusLine command, which the statusline script exports and
  // tools/claude_cli_bridge.py forwards. See claude-buddy.md.
  //
  // -1 means unknown, so the screen can say so instead of implying a full
  // quota. The countdowns are seconds-remaining AS OF `limitsAt`, resolved
  // host-side: the device counts down locally from receipt and never needs
  // its own clock to be correct for these to read right.
  int      h5Pct = -1, d7Pct = -1;
  long     h5In  = -1, d7In  = -1;
  long     limitsAge = -1;   // how old the host's reading already was
  uint32_t limitsAt  = 0;    // millis() at receipt
};

const Snapshot& snapshot();
bool     isStale();         // no snapshot for ~30 s
uint32_t lastSnapshotMs();

// --- Permission prompts ----------------------------------------------------
bool        hasPrompt();
const char* promptTool();   // e.g. "Bash"
const char* promptHint();   // e.g. "rm -rf /tmp/foo"

// Answer the pending prompt. The protocol only defines "once" and "deny".
void allowOnce();
void deny();

// One-shot, consumed by the launcher: a prompt just arrived, so switch to the
// buddy screen from whatever app is open. A prompt you never see is a prompt
// that blocks the session until it times out.
bool takeNewPromptEvent();

// Call from the launcher loop.
void service();

}  // namespace buddy
