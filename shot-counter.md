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

```
        +---------------------+
       /      12 : 47          \        session clock, small, top arc
      |                         |
      |          28             |       SHOTS - the number you read
      |         shots           |       from three feet away
      |                         |
      |   25 SV      3 GA       |       saves / goals against
      |      .893               |       save percentage
       \    [=========--]      /        battery ring or shot-rate arc
        +---------------------+
```

- `setTextDatum(middle_center)` and draw everything relative to **(234, 234)** — the verified centre.
- Save percentage only appears once there are enough shots to mean anything — showing `1.000`
  after one save is noise.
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
   plus the session header. This is the crash- and power-cut-proof copy. Losing it means losing the
   session, so it is worth the write.
2. **Full event log -> a file per session on LittleFS/FFat.** 200 events is about 1 KB. Needed for
   any post-hoc analysis (shot rate over time, streaks, period splits). Not needed for correctness.

The default partition scheme leaves only ~1.5 MB of SPIFFS; if session history matters, move to
`app3M_fat9M_16MB` early — changing partition layout later wipes the filesystem.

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
| 3 | Session lifecycle — explicit stop, end-of-session summary screen, per-period splits | not started |
| 4 | History — per-session files on FATFS, review previous sessions on-device | not started |
| 5 | Export — Wi-Fi SoftAP serving CSV at `192.168.4.1`, the pattern the factory firmware uses | not started |
| 6 | Power tuning — measured runtime, dim/blank policy, verify a 90-minute session | not started |

The counter is worth using for a real practice before any of the rest. The things most likely to be
wrong are the haptic vocabulary and whether the number is readable at a glance — only ice time will
tell.

## Team modes — open design question

The intent: track **two goalies** in one session — your son's team and the opposition's — with the
device's **orientation** selecting which counter is live.

This is a good idea and the IMU supports it cleanly (`az = +1.01` face up, verified; `az < -0.8` is
a reliable face-down test). But "up" and "down" have two very different readings, and they lead to
different implementations:

| Reading | Mechanism | Problem |
|---|---|---|
| **Face up / face down** | `az` sign | **You cannot see the screen when it is face down.** You would be counting blind for one of the two teams. |
| **Rotated 180 degrees** | `ax` or `ay` sign while held upright | Both orientations are readable; the display flips with the device. Physically a natural "flip it over to switch sides" gesture. |

The second reading is the one that works while watching a game. The first has a fundamental
visibility problem that no amount of implementation care fixes.

Either way the data model is the same — two independent `{saves, goals}` pairs plus a live team
selector — and the switch itself needs **hysteresis and a dwell time** (say, held past the
threshold for 1 s) so that setting the device down or picking it up does not silently change which
team is being counted. Switching teams must also give a **distinct haptic**, because a silent
switch means shots landing on the wrong goalie without the operator noticing.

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
2. **Does the data need to leave the device**, or is reading the number at the end enough? Phase 4
   is only worth building if the answer is the former.
3. **One goalie or several?** A session tied to a named goalie needs setup input; an anonymous
   session does not.
4. **Periods.** Does the count need to split by period, or is a session total enough for v1?
