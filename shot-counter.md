# Hockey Goalie Shot Counter — Design

The application this repo exists for. Design rationale plus the current state of the build; the
code lives in `launcher/app_shotcounter.cpp`. See the roadmap at the bottom for what is real.

---

## Decided

| Question | Answer |
|---|---|
| Operator | **A coach or parent on the bench**, bare-handed. Not the goalie on ice. |
| Recorded | **Saves and goals.** Shots and save percentage are derived. |

## What that means

The operator being on the bench removes the glove constraint — capacitive touch works. It does
**not** remove the real constraint, which turns out to be a stronger one:

> **The operator is watching the game, not the device.**

A shot happens, they press, and their eyes never leave the ice. Every design decision below follows
from that. Touch is fine for anything done while *not* watching play — setup, review, export,
correcting a mistake between whistles. It is wrong for the one action performed hundreds of times
with eyes elsewhere, because a touch target you cannot see and cannot feel is a target you miss.

A rink is also cold. Spectators in gloves are normal even on the bench side, and cold fingers on
capacitive glass are unreliable. Buttons keep working.

| Affordance | Consequence for this app |
|---|---|
| Two physical buttons | **The counting interface.** Findable by feel, no visual confirmation needed. |
| Capacitive touch | Available and worth using — but only for setup, review, correction and export. |
| Vibration motor | Confirms a press landed without requiring a glance. Distinct patterns for save vs goal. |
| 468 px round AMOLED | One huge central number, readable at a glance from arm's length. Black costs no power. Corners do not exist. |
| No shutdown hook | The power button is PMIC-wired. Persist on every change or lose the session. |
| 450 mAh battery | A 60-90 minute session is fine; a tournament day is not. Screen management is not optional. |
| RTC + Wi-Fi AP | Timestamped sessions, exportable afterwards over a phone browser. |
| Rear magnet + lanyard hole | Sits on the bench, clips to a bag, or hangs from a lanyard. Held in one hand is the assumed default. |

---

## Core interaction

Two buttons, four actions. **Verified on hardware:** `BtnA` is the **left** button under the thumb
(G2 / KEYA / yellow); `BtnB` is the **right** button under the forefinger (G1 / KEYB / blue).

| Input | Action | Haptic |
|---|---|---|
| `BtnA` click (left / thumb) | **SAVE** — shots +1, saves +1 | one short pulse |
| `BtnB` click (right / forefinger) | **GOAL** — shots +1, goals +1 | two short pulses |
| `BtnA` hold (600 ms) | **REMOVE a save** | one long pulse |
| `BtnB` hold (600 ms) | **REMOVE a goal** | one long pulse |
| **Both buttons held (1 s)** | back to the launcher | ramp pulse |
| Tap upper third | pause / resume the session clock | ramp pulse |

Correction is **per-button rather than a single undo-last**: under game pressure you know *which*
kind you got wrong, not necessarily *when*. Holding the save button removes the most recent save
even if a goal was logged after it.

Notes on why:

- **One press = one event.** No modifier, no confirm step. With eyes on the ice, anything else gets
  mis-entered.
- **A+B for the menu** matches the factory firmware, so anyone who has used the device already
  knows the gesture.
- **Undo is mandatory**, not a nice-to-have. Miscounts are guaranteed; a counter without undo gets
  abandoned after one session.
- **Debounce and rate-limit.** A thumb bouncing twice in 80 ms is one shot. Reject repeats inside
  ~250 ms; log the rejection so the tuning can be checked later.
- Keep the events *symmetric in cost*. If logging a goal is harder than logging a save, the data
  skews.

### Where touch earns its place

Now that the operator is bare-handed, touch is worth building — just never on the critical path:

| Screen | Touch does |
|---|---|
| Pre-session setup | Pick or name the goalie, set period length, start |
| Correction (between whistles) | Tap the last event in a short history strip to delete or retype it — faster and less error-prone than repeated long-press undo |
| End-of-session summary | Scroll shot-rate over time, per-period splits |
| Export | Tap to bring up Wi-Fi AP and the URL |
| Live screen | **Nothing required.** At most, a tap to wake the display from dim. |

The live screen should stay operable with the buttons alone, so a cold or gloved hand never blocks
counting.

## Screen

Dark background, one dominant number, everything else secondary.

As built:

```
        +---------------------+
       /       12:47           \        session clock, small, top arc
      |        GP REC           |       GoPro link + the camera's own recording state
      |          28             |       SHOTS for the goalie you are tracking -
      |                         |       the number you read from three feet away
      |   SV 25      GA 3       |       saves / goals against
      |        .893             |       save percentage
      |  US 43%     OPP 57%     |       possession, live side lit
      |  ---------------------  |
      |   OPP 12    10-2        |       the other goalie, always visible
       \    [=========--]      /        battery arc (inner rim band)
        +---------------------+
```

- `setTextDatum(middle_center)` and draw everything relative to **(234, 234)** — the verified centre.
- Save percentage only appears once there are enough shots to mean anything — showing `1.000`
  after one save is noise. It appears at 5 shots.
- **Format it the way hockey does: `.917`, and `1.000` for a clean sheet.** The leading dot is
  dropped only at 1.000. Formatting it as `".%03d"` unconditionally renders a perfect save
  percentage as `.1000`, which at a glance reads as `.100` — the best possible number displayed as
  the worst. This shipped and was caught in use.
- Colour is doing real work here: saves green, goals red, and the whole screen flashing briefly on
  each event gives peripheral confirmation without needing to look directly.
- Dim to ~10% after 20 s idle, blank after 60 s, full brightness on any button. A blanked AMOLED
  costs almost nothing.

## Data model

```cpp
enum class EventType : uint8_t { Save = 0, Goal = 1 };

struct Event {
  uint32_t  offsetMs;   // ms since session start
  EventType type;
};                       // 5 bytes packed

struct Session {
  uint32_t id;           // monotonic, from NVS
  uint32_t startEpoch;   // from M5.Rtc
  uint32_t elapsedMs;    // accumulated across pauses
  uint16_t shots, saves, goals;
  bool     running;
};
```

Derived, never stored: `savePct = saves / shots`, shot rate, longest gap.

### Persistence

Two tiers, because they have different failure modes:

1. **Live counters -> NVS (`Preferences`), written on every single event.** Five or six `uint16`s
   plus the session header, in namespace `shotcnt`. This is the crash- and power-cut-proof copy.
   Losing it means losing the session, so it is worth the write. The struct carries a
   `PERSIST_VERSION`; bumping it discards any in-progress session on the next boot, which is the
   intended behaviour but worth warning about before flashing.
2. **Full event log -> one CSV per session on FFat.** Built — see below.

The board's default partition scheme is already `app3M_fat9M_16MB`, giving a **9.9 MB `ffat`
partition** at 0x610000. No change needed. Changing partition layout later wipes the filesystem.

### Session log — the record you sync against video

`logfile.h` / `logfile.cpp`. A CSV per session, created at the **first event** of a session so that
idly opening the app never leaves an empty file behind. The path is kept in NVS alongside the
counters, so leaving the app and coming back appends to the same game; only **NEW SESSION** starts
a new file. Old files are never deleted, including by reset.

```
utc,local,session_clock,session_ms,goalie,event,saves,goals,poss_us_ms,poss_them_ms
2026-08-16T15:08:14Z,2026-08-16 10:08:14,00:17,17918,-,PAUSE,,,7567,10351
2026-08-16T15:08:18Z,2026-08-16 10:08:18,00:17,17918,-,RESUME,,,7567,10351
2026-08-16T15:08:18Z,2026-08-16 10:08:18,00:17,17975,HOME,SAVE,4,1,7567,10408
```

Design rules, each of which was a bug first:

- **The file is closed after every write.** The power button is PMIC-wired, so a session can end at
  any instant with no warning, and a file left open loses its tail.
- **Both UTC and local time on every row.** The RTC stores UTC; video files are stamped in local
  time. The session clock is there too, so a row matches either a camera's timeline or the number
  that was on the screen.
- **Removals are their own rows** (`SAVE_REMOVED`, `GOAL_REMOVED`), never edits. The log is an
  append-only journal of what happened, corrections included — a row that quietly vanished would be
  impossible to reconcile against video.
- **`RESUME` must be logged when an event auto-starts a stopped clock**, not only on an explicit
  unpause. Without it the file shows two `PAUSE` rows in a row with the session clock inexplicably
  advanced between them.
- **Clock events write empty count fields, not `0,0`.** They belong to no goalie, and zeros make
  the counts look like they reset mid-game to anything plotting them.

Download is over Wi-Fi — the `SESSION LOGS` app (`app_logs.cpp`) joins the network in `config.h`,
serves a file index on port 80, and shows its IP on screen.

Deleting is possible but deliberately awkward: the index links to a **confirm page** rather than
firing a delete, that page is server-rendered rather than a JavaScript dialog (so it works with
scripting off, and no single click anywhere can destroy a game), it offers the download link before
the delete button, and the delete itself is **POST-only** so a link prefetcher cannot trigger it.
Storage is not the reason to delete — a session is a few KB against a 9.9 MB partition, which is
over a thousand games.

One consequence worth knowing: deleting the **active** session's file mid-game leaves the shot
counter holding a path to a file that no longer exists, and `FILE_APPEND` on a missing file silently
*creates* it. `logfile::append()` therefore re-writes the header row when it finds the file gone,
rather than continuing into a CSV whose columns are unnamed.

On boot, if NVS says a session was running, offer **Resume / Discard** rather than silently
starting fresh. A double-press of the power button mid-game must not cost the count.

## Session lifecycle

```
IDLE  --A+B-->  RUNNING  --A+B-->  PAUSED  --A+B-->  RUNNING
                   |                  |
                   +---- long A+B ----+---> SUMMARY --> IDLE
```

The device is called a StopWatch; leaning into that is correct. Track elapsed running time, not
wall-clock, so pauses between drills or between periods do not inflate the shot rate.

---

## Roadmap

| Phase | Deliverable | Status |
|---|---|---|
| 0 | `validate/` — hardware facts confirmed, all 9 open questions closed | **done, verified on device** |
| 1 | `launcher/` app shell + shot counter MVP — save/goal/remove, haptics, big-number display, NVS on every event | **built, on device, lightly tested** |
| 1b | Supporting apps — stopwatch, Wi-Fi/NTP time sync, brightness settings | **built, untested** |
| 1c | GoPro BLE HiLight — every shot tags the moment in the recording | **done, verified on a HERO12** |
| 1d | Launcher grew a BLE keyboard and a Claude buddy — see `ble.md`, `claude-buddy.md` | **done, both verified** |
| 2 | Team modes — separate counters selected by screen orientation | **built; flip-switch and haptics untested on ice** |
| 2b | Time of possession — the same flip splits playing time between the teams | **built, verified against a real session log** |
| 3 | Session lifecycle — explicit stop, end-of-session summary screen, per-period splits | not started |
| 4 | History — per-session CSV on FFat | **done, verified on device** |
| 4b | Review previous sessions **on-device** | not started — files come off over Wi-Fi instead |
| 5 | Export — Wi-Fi serving CSV, file index on port 80 | **done, verified: joins the LAN in `config.h` as a station** |
| 5b | SoftAP export, for a rink with no usable Wi-Fi | not started |
| 6 | Power tuning — measured runtime, dim/blank policy, verify a 90-minute session | not started |

The counter is worth using for a real practice before any of the rest. The things most likely to be
wrong are the haptic vocabulary and whether the number is readable at a glance — only ice time will
tell.

## Team modes — decided and built

Two goalies in one session, with the device's **orientation** selecting which counter is live.

**Face up / face down won**, despite the objection below. The visibility problem is real — you
cannot see the screen face down — so it was answered rather than avoided:

- The haptic vocabulary carries the mode. Switching buzzes a **mirror-image pattern**
  (`BUZZ_MODE_HOME` is LONG-short, `BUZZ_MODE_AWAY` is short-LONG), and every press keeps its usual
  pattern, so face-down counting is confirmed by feel alone.
- **The layout never changes.** HOME stays the big number whichever mode is live, so a glance back
  always finds the same thing in the same place.

The rejected alternative, for the record:

| Reading | Mechanism | Why not |
|---|---|---|
| **Rotated 180 degrees** | `ax`/`ay` sign while held upright | Both orientations readable, but the gesture is ambiguous against simply tilting the device while watching play, and it competes with holding it at a natural angle. |

The switch has **hysteresis and a dwell time**: `az >= +0.6` selects HOME, `az <= -0.6` selects OPP,
anything between holds the current mode, and the new attitude must persist for **500 ms** before it
takes. Without both, setting the device on the bench or picking it up moves shots onto the wrong
goalie — and a miscount you did not notice is worse than no count.

## Time of possession

The same flip splits playing time between the teams, so possession costs the operator **no extra
input**:

| Screen | Goalie counted | Puck credited to |
|---|---|---|
| **UP** | HOME — your goalie, under pressure | **OPP** |
| **DOWN** | OPP | **US** |

It accrues only while the session clock runs, so whistles land on neither side. The display shows
both percentages with the **live side lit**, which doubles as confirmation that a flip actually
took; when paused, neither is lit, because nothing is accruing.

Implementation notes that matter:

- Stored as a persisted base plus a live segment, the same shape as `elapsedMs`, so a redraw never
  mutates state to read a current value.
- The live segment must be folded into its bucket **before `g_team` changes**, or the time just
  played is credited to the side taking over.
- One percentage is rounded and the other derived as `100 - u`. Rounding both independently can
  display 51% against 50%, which reads as a broken display.
- The invariant `poss_us_ms + poss_them_ms == session_ms` should hold on every logged row. It is
  the cheapest possible check that the accounting is right, and it held on all 20 rows of the first
  real session.

**The known weakness is the operator, not the code.** Possession only measures the flipping. The
500 ms dwell credits each change of possession to the previous side for up to half a second —
symmetric, so it largely cancels — but a stretch of play where the device is not being turned is
silently credited to whoever was last live. Whether flipping continuously is sustainable while
actually watching a game is unproven; if it is not, the fallback is a button or touch zone for
possession instead of orientation.

---

## Ideas parked deliberately

These are attractive and probably wrong to build first.

**IMU-based automatic shot detection.** The BMI270 could in principle detect puck impact if the
device were mounted on the goal frame or the goalie. In a rink it would also detect the goalie
dropping into butterfly, the post being hit by a stick, a player crashing the net, and the device
being knocked off its mount. A shot counter that over-counts is worse than no shot counter, because
the number looks authoritative. If this gets tried, it should run **alongside** manual counting for
several sessions and be scored against it before it is ever trusted alone.

**Acoustic detection via the MEMS mic.** Same objection, more so. A rink is one of the loudest,
most impulsive acoustic environments there is.

**BLE to a phone.** Feasible — `xuruiray/Stopwatch-Micro` proves BLE HID works on this hardware.
But it turns a self-contained device into a two-device system that must be paired before a practice
starts. Wi-Fi AP export after the session gets the data off with no live dependency.

**Shot location / zone tracking.** Now genuinely plausible, since the operator is bare-handed and a
rink diagram suits a round screen well. But it needs two inputs per shot (outcome, then location)
while watching live play, and the second one arrives after the operator has already looked away.
Worth prototyping only once the basic count is proven in a real game — and probably as a
*post-event* tag applied during a stoppage, not in the moment.

---

## Open questions for the build

1. **How is it held or mounted** — in hand, on a lanyard, magnetically stuck to something on the
   bench? Changes screen rotation and how discoverable the buttons are by feel.
2. ~~**Does the data need to leave the device**, or is reading the number at the end enough?~~
   **Answered: it does.** The driving use is syncing the counts to video, which needs a timestamped
   event log off the device. Built as phases 4 and 5.
3. **One goalie or several?** A session tied to a named goalie needs setup input; an anonymous
   session does not.
4. **Periods.** Does the count need to split by period, or is a session total enough for v1?
