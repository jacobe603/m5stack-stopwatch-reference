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

(Example from 2026-08; the header has since gained `tag_id,tag,boot,sent_ms` — see "Matching tags
to footage" below.)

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

### The GoPro app logs the game too (2026-12-05)

The user wants one app for the whole workflow. The GoPro app counts through the same session as
this one (`shots.h`: same counts, CSV and undo), for your goalie only. While the camera records,
LEFT = SAVE and RIGHT = GOAL, both HiLighted, and holding either button undoes. A HiLight is
always a shot; the CSV says which were goals. The user's video software lets them re-flag a shot as
a plain highlight. A link that drops mid-game keeps counting (`no-link`, with the alert). New game:
hold a finger on the GoPro screen for 2 s while the camera is not recording. Consequences here:

- The session loads once at boot (`shots::begin()`), not on entering this app.
- TAG rows are written from the launcher loop (`shots::service()`), so they land whichever app is
  open.
- Leaving this app no longer pauses the session clock. Possession accrues only while this screen is
  open, because only this screen is flipped.
- The resume / new-session question is asked once, for a game carried over from before a power-off.

### Matching tags to footage — the contract for video software

Added 2026-12-05. The user writes their own video software and wants goals and saves told apart on
the timeline. A HiLight carries **no payload**: the camera stores only a time. So the meaning lives
in this CSV, and the software pairs CSV tags with the HiLights in the MP4.

Current header:

```
utc,local,session_clock,session_ms,goalie,event,saves,goals,poss_us_ms,poss_them_ms,tag_id,tag,boot,sent_ms,shot
```

**The short version for the software:** every `TAG` row with `tag=confirmed` is one HiLight in the
footage, and the row itself says what it marks (`goalie`, `shot` = SAVE/GOAL, `sent_ms`). Then drop
any marker whose `tag_id` appears on a `SAVE_REMOVED`/`GOAL_REMOVED` row: those shots were undone,
but their HiLights stay in the video.

- **`shot`.** SAVE or GOAL on every row about a shot: the shot row, its `TAG` row and a removal.
  Empty on clock rows.
- **Removals name their shot.** A `*_REMOVED` row carries the undone shot's `tag_id` and `sent_ms`.
  The link comes from a RAM list of the last 16 shots, so an undo after a StopWatch power-off,
  of a shot from before it, writes an empty `tag_id`. In that case fall back to the latest
  un-removed shot of that `shot` type for that `goalie`, which is the rule the counter itself uses.

- **`tag_id`, `tag`.** A `SAVE`/`GOAL` row says how its tag left the device (`sent`, `no-link`,
  `send-failed`). A later `TAG` row with the same `tag_id` gives the camera's answer: `confirmed`
  (one HiLight in the video), `rejected-N` (refused on every retry), or `timeout` (no marker).
  `covered` appears only in files from before 2026-12-05.
- **Every shot gets its own marker (since 2026-12-05).** The camera refuses a HiLight within ~0.75 s
  of the last one it received. The device now holds a too-soon tag and sends it once the spacing
  allows, retrying a refusal, for up to 4 sends or 4 s from the press (`gopro.cpp`, "HiLight
  pacing and retry"). In a scramble, a marker can land up to a few seconds after the press.
- **`boot`, `sent_ms`.** On a `SAVE`/`GOAL` row, `sent_ms` is device `millis()` at the **press**. On
  its `TAG` row it is when the HiLight **that landed** was sent: the marker's position. The two
  differ only when the tag waited for the camera. Match gaps using the `TAG` rows. An untagged shot
  (`no-link`) carries the time it was logged, so it can still be placed between tagged neighbours. Clock rows leave it empty. `millis()`
  restarts at every power-on and one session spans several power-ons, so **gaps are only valid
  between rows with the same `boot`**. `session_ms` is not usable for this, because it stops while
  the game clock is paused.
- **Pairing.** Take the `confirmed` tags in order and the HiLights in order. Order alone breaks when
  the counts differ, for example after a HiLight from the camera's own button. So align on the gaps:
  consecutive `sent_ms` differences against consecutive HiLight differences. BLE adds a roughly
  constant tens of ms, so gaps should agree within ~100 ms.
- **In the MP4 (UNVERIFIED for the HERO11).** A box at `moov/udta/HMMT` holds a big-endian uint32
  count, then that many big-endian uint32 millisecond offsets from the start of **that file** (at most
  100). Sources: a 2016 VLC patch and the `gopro-hilight-extract` npm package. Check it against a real
  HERO11 file before relying on it. A long recording is split into several files (chapters), so add
  the earlier chapters' durations to get a recording-wide time.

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
| 1c | GoPro BLE HiLight — every shot tags the moment in the recording | **done, verified on a HERO11** |
| 1d | Launcher grew a BLE keyboard and a Claude buddy | **removed 2026-11-17** for the hockey build; tag `full-launcher-with-buddy-hid` |
| 2 | Team modes — separate counters selected by screen orientation | **built; flip-switch and haptics untested on ice** |
| 2b | Time of possession — the same flip splits playing time between the teams | **built, verified against a real session log** |
| 3 | Session lifecycle — explicit stop, end-of-session summary screen, per-period splits | not started |
| 4 | History — per-session CSV on FFat | **done, verified on device** |
| 4b | Review previous sessions **on-device** | not started — files come off over Wi-Fi instead |
| 5 | Export — Wi-Fi serving CSV, file index on port 80 | **done, verified: joins the LAN in `config.h` as a station** |
| 5b | SoftAP export, for a rink with no usable Wi-Fi | not started; **USB export works anywhere**: `tools/pulllogs.py` (2026-11-20) |
| 6 | Power tuning — measured runtime, dim/blank policy, verify a 90-minute session | not started |
| 7 | GoPro hardening — camera battery + card space, tag-or-alert, auto-connect at boot, reconnect robustness + regression checklist. See "GoPro improvements — planned" | **built 2026-11-20:** items 1 (camera health), 2 (tag-or-alert, tag columns), 3 (reconnect at power-on), 7.2 (stale-key classification), 7.4 (saved camera only); 7.1 logging to serial; items 4-6, 7.5-7.7 not started |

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

## GoPro improvements — planned

Written up 2026-11-17, not built. Ordered by the owner's priority, not by size. The theme: today
every shot is tagged *if nothing went wrong*, and several failure modes are silent.

### 1. Camera battery and card space on the shot counter — BUILT 2026-11-20

The "will it last the game?" check before puck drop, and a warning before it runs out mid-period.

**Built:**
- The packet accumulator went in first. Status IDs 70, 35 and 33 (plus 6 and 85, overheating and
  cold) are **verified on the HERO11**; see `ble.md`, "Camera health".
- The shot counter's `GP` line reads e.g. `GP REC  73%  2h38`, with a card or temperature problem
  appended (`CARD FULL`, `HOT`, `COLD`). It turns amber when anything is low.
- The GoPro screen spells out `BATT 73%   2h38m LEFT`.
- `BUZZ_ALERT` fires from the launcher, so in any app, when:
  - battery reaches **20%**, then **10%**
  - video time reaches **20 min**, then **5 min**
  - any card problem, overheating, or too cold

  Each level buzzes once. It re-arms only when the condition clears (battery back to 25%, time back
  to 25 min), not on a reconnect.

Remaining *video time* beats remaining space: it is in the unit you actually care about.

**Verified on device:** values on both screens match the camera. The `GP` line was screenshot-checked
in its worst case, paused with the longest label. **Not yet felt:** the alert buzzes themselves.
Nothing has crossed a threshold. The thresholds are a first guess for a game and are constants
at the top of `gopro.cpp`.

### 2. A shot that cannot be tagged must not be silent — BUILT 2026-11-20

Before, `addEvent()` sent a HiLight only `if (gopro::isReady())`. With the link down, the shot got
the normal save/goal buzz, no marker, and no alert.

**Built and verified on device:**
- **Alert on an untaggable shot.** A shot taken while a camera is saved, auto-reconnect is armed,
  and the link is down buzzes `BUZZ_ALERT` *instead of* the save/goal pattern. It is logged
  `no-link`. With no camera saved, or after a deliberate disconnect, it logs `no-link` silently.
- **Two CSV columns, `tag_id` and `tag`.** The SAVE/GOAL row records how the tag left the device:
  `sent`, `no-link` or `send-failed`. The camera's answer follows as a `TAG` row with the same
  `tag_id`: `confirmed`, `covered`, `rejected-N` or `timeout`. Join on `tag_id`.
- **Per-tag matching.** `gopro.cpp` keeps a FIFO of tags in flight. The camera answers in order,
  so each answer resolves the oldest pending tag, and two quick shots cannot be confused.
- **Old CSV layout.** A session file with the old 10-column header is not appended to. The rest of
  the session continues in a new file.
- **`covered`.** The HERO11 refuses a HiLight sent within ~0.6-0.8 s of the last one it accepted
  (measured: 250 and 550 ms rejected; 812 and 1200 ms confirmed). A refusal within 1 s of a
  confirmed tag is logged `covered` and does **not** alert, because that marker already lands on
  the rebound. **Built, not yet felt on device.**

**Seen in a real CSV:** the camera answered in 110-200 ms. A `no-link` save and goal were logged
while the camera was off.

The original plan, for reference:

- **Alert buzz** when a shot cannot be tagged because the link is down — only if a camera has been
  paired, so a session without a camera stays quiet.
- **Tag-result column in the session CSV**: `confirmed` / `rejected` / `timeout` / `no-link`. The
  CSV exists to be reconciled against the video, so it should say which shots have no marker and
  must be found by hand. The ack resolves tens of ms after the row is written, so either update
  the row afterwards or write the result on a follow-up row. Changes the CSV format; does **not**
  touch `Persist`, so no `PERSIST_VERSION` bump.

### 3. Reconnect to the paired camera at power-on — BUILT 2026-11-20

Before, auto-reconnect turned on only after a successful link *in the current boot*, and the peer
address was held in RAM only. After any power cycle, including an accidental double-press of the
power button mid-game, nothing was tagged until someone opened the GoPro app and connected.

**Built:**
- **Saved camera.** NVS namespace `gopro` holds `addr`, `type` and `name`. It is written on a
  successful link, only when something changed, and cleared by `forgetBonds()`.
- **Connect at power-on: REMOVED 2026-12-05.** The user asked for this after the link failed
  mid-game: connecting wakes a powered-off camera, so every StopWatch power-up switched the camera
  on. Now `setup()` only writes a boot line to `/ble.log`. A press of either button in the GoPro
  app connects. After a link has succeeded, a drop still reconnects automatically every 20 s
  until disconnect or power-off, **except when the camera ended the link itself** (`0x213`: its
  power button, or sleep). Then the device waits for a button press, because reconnecting would
  turn the camera back on (seen in `/ble.log` on 2026-12-05). The alert buzz still fires either way,
  because a camera that shuts itself down (battery, heat) also ends the link with `0x213`.
- **The GoPro app no longer calls `end()` on exit while auto-reconnect is armed.** Leaving the
  screen used to stop reconnect attempts silently, including after a mid-game drop.
- **Not-connected screen.** It says "reconnecting automatically / turn the camera on" instead of
  the pairing-mode instructions.
- **Explicit disconnect.** "Left hold" (disconnect) still stops attempts until the next power-on.
  "Right hold" (forget) is the only thing that drops the saved camera.

**Verified on device:** a reboot with the camera on loaded the saved camera and linked by direct
connect, with no button press. With the camera off, the device retried every 20 s, then linked on
the next attempt after the camera came back.

**Caught during testing:** for a moment after the camera powers on, it reports card **BUSY (4)** and
**0 s** of video left. That buzzed a card alert and a "5 minutes left" alert on every camera
power-on. BUSY now means "not known yet", and video time counts only while the card reports OK.
See `lessons-learned.md`.

**Reconnecting wakes the camera.** A powered-off HERO11 keeps BLE listening, and the device's
connect turns it back on (seen 2026-11-20). At the rink that is a feature, because a camera
switched off by accident comes back. It also means the camera cannot be left off while the
device is on. The persisted "paused" flag that handled this at boot is gone (2026-12-05), along with
connect-at-power-on. Hold left still stops in-session auto-reconnect.

**Open question:** while linked and idle, the camera battery fell about 0.6% a minute (65% to 57%
in 13 min). That is faster than while recording earlier. It may be the 3 s keep-alive holding the
camera awake, or the camera's own screen or Wi-Fi. Measure before a long warm-up depends on it.

### 4. Feel "camera not recording"

The shot counter already shows amber `GP NOT REC`, which helps nobody face down or watching the
ice. Buzz an alert when the camera goes from recording to stopped during a session (battery, full
card, overheating), and when the first shot of a session is logged while the camera is not rolling.

### 5. Start recording from the shot counter

Avoids switching to the GoPro app to press start. Undecided between (a) auto-send Start when a
session begins and the camera reports stopped, and (b) a deliberate gesture such as a touch on the
`GP` label. **Stop stays impossible from the device** either way — see `gopro.h`.

### 6. Launcher order

Move GoPro to second, right after the shot counter. Consider booting straight into the shot
counter instead of the launcher.

### 7. Connection robustness — "I have to reset the camera and re-pair"

**The symptom (owner, 2026-11-17):** sometimes the device cannot reconnect until every connection
is reset on the camera and the two are paired again. The goal is a link that comes back on its own
at every new game and after every camera reboot, including a battery pull or swap.

**What re-pairing fixes.** Bonding leaves a key on both sides. If only one side loses its key, they
can no longer encrypt, and the GoPro ignores commands on an unencrypted link (`gopro.h`). A fresh
pair on both sides is the only thing that clears it — hence the workaround. The code has these
ways to get there:

- **The device keeps only 3 bonds** (`CONFIG_BT_NIMBLE_MAX_BONDS 3` in NimBLE-Arduino's
  `nimconfig.h`; bonds persist in NVS, `CONFIG_BT_NIMBLE_NVS_PERSIST 1`). When full, NimBLE
  silently evicts the oldest (`ble_store_util_status_rr`). Until 2026-11-17 the BLE keyboard and
  the Claude buddy bonded every Windows PC and Claude client into the same 3 slots, so the GoPro's
  key could be evicted while the camera kept its own: the camera then refuses a fresh pair outside
  pairing mode. **Probably the main historical cause, and removing those apps should remove it.**
  Confirm before assuming it is fixed.
- **`forgetBonds()` calls `deleteAllBonds()`**, not just the camera's bond.
- **The reverse case is not recovered.** If the camera loses its key (camera reset, or a phone
  pairing replaced ours), `secureConnection()` fails, the device shows "pairing failed - forget
  bonds and retry", and auto-reconnect retries the same stale key forever.

**Fixes, in order:**

1. **Log why it failed — do this first.** Today the disconnect reason only reaches the GoPro
   screen, the pairing failure code is discarded (`onAuthenticationComplete` only checks
   `isEncrypted()`), and the address tried is never shown. Log all three to serial and the GoPro
   screen, ideally also to a small FFat file so a failure at the rink can be read afterwards. The
   next failure then says which case below it is, instead of guessing.
   **Serial part done 2026-11-20:** `[gopro]` lines log the disconnect reason, the
   `secureConnection()` error, the auth result (encrypted / bonded / key size, on-air and identity
   address), and every GoPro heard in a scan. Still to do: the FFat file, and the GoPro screen.
2. **Recover from a stale key.** When encryption fails because the key is missing, delete *only
   that camera's* bond (`NimBLEDevice::deleteBond(addr)`) and pair fresh once. The camera may
   still need to be in pairing mode for that attempt, but the device stops looping on a key that
   cannot work. Make `forgetBonds()` per-camera the same way.
   **Built 2026-11-20.** NimBLE already handles the textbook case. On `0x206` (PIN/key missing)
   it deletes the bond itself and retries as a fresh pairing (`NimBLEClient.cpp`, ENC_CHANGE).
   `gopro.cpp` classifies what is left:
   - `0x206`, `0x23D` (MIC failure: deletes this camera's bond only) and `0x5xx` (the camera
     refused pairing) mean **"camera forgot us"**. The GoPro screen says to put the camera in
     pairing mode, and the shot counter shows `GP PAIR`.
   - Anything else is **transient**: the bond is kept, and the device retries.

   A real `0x208` timeout mid-secure (camera powering off) was correctly classed as transient. The
   forgotten-key path is **not yet seen on device**: testing it needs the camera's Reset
   Connections, which also unpairs the phone. `forgetBonds()` still deletes all bonds. With the
   GoPro as the only BLE user, that is what "forget" should do.
3. **Reconnect at power-on** — item 3 above. **Done 2026-11-20.**
4. **Reconnect only to your own camera.** **Done 2026-11-20:** once a camera is saved, the scan
   accepts only that address and logs any other GoPro as "not the saved camera". The scan path connects to *the first GoPro it hears*
   (FEA6 service or a "GoPro" name prefix). At a rink with other parents' GoPros that can be the
   wrong camera, the pair fails, and it looks exactly like this symptom. Once bonded, match the
   stored identity only; use the name match only when pairing a new camera.
5. **Handle the camera's address changing.** `g_peerAddr` is whatever address the camera used last
   time. If the camera uses a rotating private address, the direct connect after a camera reboot
   or battery swap fails and falls back to a full scan (6 s + 8 s per attempt). Store and connect
   by the bonded identity address so the fast path survives a reboot.
   **Answered for the HERO11, 2026-11-20: it does not rotate.** It uses a static random address
   (on-air == identity, the same after a device reboot and a fresh scan). **But it can change:**
   on 2026-12-05 it came back at a new address after a recovery on the camera. **Built 2026-12-12:**
   a button press adopts a GoPro at a new address if its full serial matches (`ble.md`, "Adopting a
   camera at a new address"). A battery pull alone keeps the address but can leave the camera's
   Bluetooth off: the fix is Wireless Connections Off/On (`ble.md`).
6. **Retry faster after a drop.** `RECONNECT_INTERVAL_MS` is 20 s, so shots during that gap go
   untagged. Back off instead: about 2 s, 5 s, then 20 s.
7. **Check for a "pairing finished" message — UNVERIFIED.** Open GoPro may define a pairing-finish
   message the client sends after first pairing so the camera keeps it as a trusted device. The
   device does not send one. Confirm it exists in GoPro's spec, and whether it matters, before
   building on it.

**Regression checklist — run on the device after any change to `gopro.cpp` or `ble_core.cpp`.**
There is no off-device test for this. Each step ends with a logged shot that must give a
**camera-confirmed** tag (not just a buzz), with no camera-side reset and no re-pair:

| # | Scenario |
|---|---|
| 1 | Device reboot (short-press power) |
| 2 | Device powered off mid-session (double-press) and back on |
| 3 | Camera powered off and on |
| 4 | Camera battery pulled and swapped |
| 5 | Camera auto-sleeps, then wakes |
| 6 | Walk out of BLE range and back |
| 7 | Phone's GoPro Quik app connected at the same time |
| 8 | A second GoPro powered on nearby, in and out of pairing mode |
| 9 | Device left off overnight, first connect of the next day (the "new game" case) |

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
