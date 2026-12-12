# Lessons Learned

A running log of things discovered by actually doing the work, newest session last. Facts that
generalise get promoted into `CLAUDE.md`, `build-setup.md` or `hardware-specs.md`; this file keeps
the narrative and the dead ends, which is what saves time on the next attempt.

---

## 2026-08-15 — first contact with the hardware

### Toolchain was already there, in non-obvious places

| Thing | Where it actually was |
|---|---|
| `arduino-cli` 1.5.2-rc.1 | `C:\Program Files\Arduino CLI\arduino-cli.exe` — **installed but not on PATH** |
| Sketchbook / libraries | `%USERPROFILE%\OneDrive\Documents\Arduino` — **OneDrive-redirected**, so plain `Documents\Arduino` does not exist |
| m5stack:esp32 3.3.8 | `%LOCALAPPDATA%\Arduino15\packages\m5stack\hardware\esp32\3.3.8` |
| M5Unified 0.2.19 / M5GFX 0.2.26 | already installed, both latest |
| esptool 5.2.0 | `%LOCALAPPDATA%\Arduino15\packages\m5stack\tools\esptool_py\5.2.0\esptool.exe` |

`pyserial` was **not** installed and had to be added (`python -m pip install pyserial`).

Checking `Get-Command arduino-cli` alone gives a false negative. Search `C:\Program Files` too.

### The partition scheme is not what boards.txt implies

`boards.txt` carries `m5stack_stopwatch.build.partitions=default` and
`upload.maximum_size=1310720`, which reads as a 1.25 MB app partition. **It is not.** The
`PartitionScheme` menu lists `app3M_fat9M_16MB` first, so that is the effective default:

```
Sketch uses 556451 bytes (17%) of program storage space. Maximum is 3145728 bytes.
```

3 MB app + 9.9 MB FATFS out of the box. Confirmed by `arduino-cli board details` (checkmark on
`app3M_fat9M_16MB`) and by the compile output. Corrected in `build-setup.md`.

Generalisable rule: **never infer an Arduino board default from a base property.** The first entry
of each `menu.*` block wins. Read `board details`, or just compile and look at the reported maximum.

### Silicon confirmed by esptool, before any sketch ran

```
Chip type:          ESP32-S3 (QFN56) (revision v0.2)
Features:           Wi-Fi, BT 5 (LE), Dual Core + LP Core, 240MHz, Embedded PSRAM 8MB (AP_3v3)
Crystal frequency:  40MHz
USB mode:           USB-Serial/JTAG
```

Settles three things without needing the validation sketch to run:

- **8 MB embedded PSRAM** confirmed — consistent with the ESP32-S3**R8** part number and with the
  OPI requirement.
- **BT 5 (LE) is present.** The M5 spec page lists Wi-Fi only. BLE is available; Bluetooth Classic
  is not (the S3 has no BR/EDR radio). The README correction stands.
- Native **USB-Serial/JTAG**, no UART bridge chip — which is the root of the next problem.

`esptool ... chip-id` or `... run` is a cheap way to read silicon facts on a board whose firmware
will not boot. The MAC address is also printed there if you ever need it for BLE work.

### The trap that cost the session: download mode is sticky and invisible

**Symptom:** every `arduino-cli upload` succeeded and verified (`Hash of data verified`), the COM
port was rock-stable across 24 polls over 12 s (so: no crash loop), and **serial returned exactly
zero bytes** — through `pyserial`, through `arduino-cli monitor`, across multiple reflashes.

It looks exactly like a broken sketch or a broken USB stack. It is neither.

**Cause:** the board was sitting in **ROM download mode the whole time**, indicated by a
**flashing green LED**. In that state:

- Uploads work perfectly — that is the *point* of download mode. Success proves nothing.
- The application never executes, so there is nothing to print.
- The USB-Serial/JTAG device stays enumerated and stable, so port-presence checks look healthy.

**What does not get you out** (all tried, all failed):

| Attempt | Result |
|---|---|
| `arduino-cli upload` (ends with `Hard resetting via RTS pin...`) | back into download mode |
| `esptool --after hard-reset run` | back into download mode |
| pyserial DTR/RTS toggle (`capture.py --reset`) | **causes** it — see below |

On a board with a CP210x/CH340 UART bridge, DTR/RTS drive EN and GPIO0 to produce a normal reset.
On the ESP32-S3's **native USB-Serial/JTAG**, the same lines are interpreted by the on-chip bridge
as a request to enter the ROM bootloader. So every "reset" over USB re-arms download mode.

**The only reliable recovery is physical: short-press the power button.**

### And the sting in the tail: opening the port is enough to cause it

`serial.Serial(port, baud)` **asserts DTR and RTS as part of opening the port** — that is pyserial's
default behaviour on Windows, not something you have to ask for. On a UART-bridge board it is
harmless. Here it means *merely connecting a serial monitor re-arms download mode*, with no
`--reset` flag involved.

So the failure is self-sustaining: the board is in download mode, you attach a monitor to find out
why it is silent, and attaching the monitor keeps it there.

The fix is to build the port object unopened, clear both lines, and only then open it:

```python
ser = serial.Serial()          # NOT serial.Serial(port, baud) - that opens immediately
ser.port = args.port
ser.baudrate = args.baud
ser.timeout = 0.2
ser.dtr = False                # must be set BEFORE open()
ser.rts = False
ser.open()
```

`tools/capture.py` now does this. Note it only stops the tool *causing* the problem — it cannot get
a board out of download mode once it is there. Nothing over USB can.

Three things changed as a result:

1. `tools/capture.py` clears DTR/RTS before opening, warns loudly on `--reset`, and its no-data
   message names download mode and the flashing green LED as the first thing to check.
2. Before concluding "the sketch is broken", **look at the LED**. Flashing green means the sketch
   was never given a chance to run.
3. Treat any USB serial tool as suspect until you know what it does to DTR/RTS on open. That
   includes `arduino-cli monitor`, which also returned zero bytes here.

### Method note

The single most useful diagnostic was polling the COM port for 12 s to rule out a boot loop —
a stable port plus zero bytes narrows the field to "app not running" or "app running, serial
dead", which is a two-way split instead of an open-ended hunt. The screen state (or LED) then
resolves it in one observation. Worth reaching for that pair early rather than reflashing again.

### Resolution: the power button fixed it in one press

A single short press of the red power button booted the app. The screen filled with the validation
readout and serial started flowing immediately, with **no change to the sketch and no reflash**.
The firmware had been correct since the first upload; only the boot state was wrong.

Cost of this trap, honestly accounted: three reflashes, two failed reset strategies, one tool bug,
and a boot-loop investigation — all of it avoidable by looking at the LED first.

### What the first successful run settled

Six of nine open questions closed. Full readout in `CLAUDE.md`; the ones that changed a
documented assumption:

| Was documented as | Reality |
|---|---|
| "466 x 466, centre (233, 233)" | **468 x 468, centre (234, 234)**, identical in all four rotations |
| "PORT.A 5V is off by default" | **Already on** after `M5.begin()` — `getExtOutput()` = 1 |
| "framebuffer ~438 KB" (predicted) | **446,104 bytes** total for `M5.begin()`, of which 438,048 is the framebuffer. Prediction held. |
| "RTC probably ships as garbage, like the PaperS3's year 2077" | **Reads the correct real date and time.** No NTP needed for a sane timestamp. |

And one new gotcha found by reading the numbers rather than the code:

**`isCharging()` flickers.** Three samples seconds apart on a full battery gave `1`, `0`, `0` at
4170/4164/4168 mV — charge-termination cycling at the top of the CV curve. It reads M5PM1 GPIO2
with no filtering, so a charging icon bound straight to it will strobe. Debounce over 1-2 s.

### Method note

The single most useful diagnostic was polling the COM port for 12 s to rule out a boot loop —
a stable port plus zero bytes narrows the field to "app not running" or "app running, serial
dead", which is a two-way split instead of an open-ended hunt. **But the LED would have answered it
faster.** On a board with a status LED and a documented boot-mode indication, read the physical
state before instrumenting the software.

### Interactive tests need the capture running first

Two rounds of button and touch testing produced nothing, because the sketch prints events **as they
happen** and the captures were started afterwards. Obvious in hindsight; easy to repeat.

The fix that worked: start the capture as a **background task** with a 75 s window, then ask for the
interaction. The user acts while the capture is live, and the transcript is waiting when it closes.

The better fix, for next time: **latch state into the periodic summary** rather than only printing
on the event — a button-press counter and a last-touch coordinate in the 5-second dump would have
made all of this timing-independent. Worth building into the launcher's diagnostics screen.

### Touch findings, and a bug the log exposed

Touch works, and the thing that looked broken is not:

- **The `x_max = y_max = 233` config does not clamp input.** Coordinates spanned x 24..452,
  y 20..462 — the full panel. Accuracy is within a fingertip (the panel is ~10.5 px/mm, so a
  fingertip is 80-100 px wide; the 5-20 px errors are noise by comparison). No calibration needed.
- **Single touch confirmed** — `id` was 0 on all 2,942 samples.

That sample count is itself the finding. **Four taps generated 2,942 log lines**, because the
sketch tested `t.wasPressed() || t.isPressed()` and `isPressed()` is true on every loop iteration
while the finger is down. Harmless in a diagnostic; **fatal in a shot counter**, where it would
turn one press into hundreds of shots. Fixed in `validate.ino`.

Rule going forward: **count discrete events with `wasPressed()`. Reserve `isPressed()` for
drag and hold tracking.** Same applies to `M5.BtnA`/`BtnB`.

### Buttons

Left (thumb) = `BtnA` = G2 = KEYA/yellow. Right (forefinger) = `BtnB` = G1 = KEYB/blue.
Presses logged 1:1 with no bounce or ghosting, so M5Unified's debounce needs no help.

Note the page-cycling confusion this caused: `BtnB` cycles pages, so pressing it three times
returns to where it started, and touches were being ignored because the device was not on the touch
page. **Diagnostic UIs should show which page they are on in the serial output**, not just on
screen.

---

## 2026-08-15 (later) — first launcher build

`launcher/` compiled and ran first try: app framework, shot counter, stopwatch. 574 KB, 18% of the
3 MB partition. But it shipped with a drawing bug that is worth recording because it is a whole
*class* of bug on this display.

### Overlapping rim bands: the flash erased the battery arc

**Symptom:** registering a shot turned the whole rim green, then the bottom section of the rim
blinked out and reappeared up to a second later.

**Cause:** two independent rim elements were drawn in overlapping radial bands.

| Element | Band as first written |
|---|---|
| Event flash ring | `R-18 .. R-2` |
| Battery arc | `R-12 .. R-4` |

The battery arc sat *inside* the flash band. Clearing the expired flash painted `COL_BG` over the
whole band, taking the battery arc with it, and nothing redrew until the next full screen redraw.

**Fix:** give each rim element a disjoint band, declared as named constants in `ui.h` rather than
as magic numbers at each call site:

```cpp
constexpr int FLASH_R0 = R - 14, FLASH_R1 = R - 2;   // outer
constexpr int BATT_R0  = R - 24, BATT_R1  = R - 18;  // inner, never overlapped
```

**Generalisable rule:** on a round display the rim is prime real estate and several unrelated
indicators end up there. **Allocate radial bands centrally and never let two elements share one.**
Anything that erases by repainting its own band will otherwise destroy its neighbours.

### Full redraws wipe transient overlays

Second, related bug in the same feature. The flash was drawn immediately (for instant feedback),
but the app's `drawMain()` starts with `fillScreen()`, so a redraw triggered in the same loop
iteration erased the flash before it was ever seen at full duration.

**Fix:** transient overlays must be re-asserted at the END of every full redraw —
`ui::flashRedraw()` is called last in each app's draw function, after the battery arc.

The general shape: with a framebuffer panel there is no "overlay layer". Anything drawn outside the
normal redraw path is one `fillScreen()` away from vanishing. Either fold it into the redraw, or
re-apply it after.

### A status indicator that is bright when nothing is wrong is a bug too

The battery arc was `COL_SAVE` green at full charge — the same green the shot counter uses to
confirm a save. It read as a permanent "shot registered" light. Now muted grey-blue when healthy,
amber under 40%, red under 15%.

**Rule:** indicators earn colour by demanding attention. Reserve the app's semantic colours
(save green, goal red) for events, and keep ambient status desaturated.


---

## 2026-08-15 (later still) — GoPro BLE

### The failure mode that proves nothing

The GoPro accepts an **unencrypted** BLE connection, allows service discovery, allows writes to the
command characteristic, and then **silently ignores every command**. Writes report success.

That means the obvious sanity checks are all worthless as evidence:

| Observation | Proves the link works? |
|---|---|
| Scan finds the camera | No |
| Connect succeeds | No |
| Service and characteristic discovery succeed | No |
| `writeValue()` returns true | **No** |
| The device's own screen says "sent" | **No** |
| **The camera visibly reacts** (starts recording, shows "HiLight") | **Yes** |

Only the last line is proof, because only the camera can confirm it acted. This was found *before*
writing code by reading [gopro/OpenGoPro discussion #894](https://github.com/gopro/OpenGoPro/discussions/894),
where an ESP32-S3 user hit exactly this and their commands worked from Windows and iPhone.

**Generalisable rule:** when integrating with a device you do not control, decide in advance what
observation would constitute proof, and make sure it is something *the other device* does. Local
success codes are not evidence about a remote peer.

Fix: `setSecurityAuth(true, false, true)` before connecting, `secureConnection()` after. Both
connect paths (direct-by-address and scan) funnel through one `secureAndDiscover()` so the step
cannot be skipped on one of them.

### Verified 2026-09-11 on a HERO11 Black

The ENCODING status readback works: starting and stopping the camera on its own body moved the
device's display between `REC` and `IDLE` without being asked. The registration reply carries the
current value, so entering the app while already recording shows `REC` immediately rather than
waiting for the next change.

### Verified 2026-08-15 on a HERO11 Black

Record start and stop both worked, and HiLight made the camera display "HiLight" on its own screen
mid-recording. Pairing, bonding, keep-alive and reconnect all confirmed.

### Design note: best-effort integrations need an ordering rule

The shot counter persists the count to NVS **before** attempting the BLE tag. A failed, blocked or
ignored tag can never cost a count. Stated as a rule: **when a reliable local action and an
unreliable remote one happen together, commit the local one first.**

The corollary is that a silent remote failure must become visible some other way — hence
`BUZZ_ALERT` on link loss and the `GP` / `GP..` indicator. Without those, tagging stops and
counting carries on looking perfectly normal.


---

## 2026-08-15 (evening) — BLE peripherals, and two bugs only real use could find

### A BLE advertisement is 31 bytes, and overflow fails silently

Advertising the Claude buddy service never worked until the payload was measured:

| Item | Bytes |
|---|---|
| Flags | 3 |
| 128-bit NUS service UUID | 18 |
| 18-character device name | 20 |
| **Total** | **41** |

Ten over, so advertising did not start and no host could see the device. It had *looked* like a
name problem, because lengthening the name is what pushed it over.

Fix: service UUIDs in the advertisement, **name in the scan response** - a second, separate 31-byte
budget. Advertising is now built centrally in `ble_core.cpp` so two peripherals share one coherent
payload (29 of 31) instead of overwriting each other's.

**Rule: budget advertising bytes explicitly.** 128-bit UUIDs are expensive; names are expensive;
you cannot have much of both in one packet.

### GATT services must exist before the server starts

Symptom: the host connects, discovery succeeds, and the characteristic is **absent** -
`Characteristic 6e400003-... was not found!` - intermittently, clearing after a retry or two.

Cause: services were built lazily in each peripheral's `begin()`. NimBLE does not register a
service added after `NimBLEServer::start()`, so whether it worked depended on which app opened
first.

Fix: peripherals register a *builder* at boot; `blecore::acquire()` runs them all and starts the
server once.

**The general shape is worth remembering:** a lazily registered GATT service fails *remotely*,
*intermittently*, and *depending on startup order*. From the device side everything looks healthy.
Build the whole database up front and let advertising decide what is visible.

### Label controls with what the user can see

The permission screen said `A ALLOW ONCE` / `B DENY`. The device has no A or B printed on it - it
has a left button and a right button. The first live test came back `deny` on a `git push`, because
"A" got read as "the first one I reached".

Nothing was wrong with the mapping. The label was wrong. All six apps now say **LEFT** and
**RIGHT**.

This is the second time the A/B naming has cost time - the first was the `validate` sketch's page
cycling. Internal names leaking onto a physical device's screen is a recurring bug, not a one-off.

### The fail-safe proved itself in production, unplanned

While the CLI hook was live and the device was disconnected, the daemon logged three real entries:

```
[20:04:57] Bash: no opinion
[20:06:15] Bash: no opinion
[20:07:09] Bash: no opinion
```

Those were this session's own Bash calls. The bridge was down, and Claude Code carried on
completely normally - which is exactly the designed behaviour, observed by accident rather than by
test.

It also surfaced a consequence worth planning for: **a global hook applies to the session doing the
development.** With the device connected, every build command would have blocked on a button press.
Stop the daemon while working on the thing the daemon depends on.

---

## 2026-08-16 — possession, session logs, and two clock bugs that hid each other

### A success test that cannot fail is not a test

The Wi-Fi time app decided NTP had replied by asking whether the clock now read later than 2020:

```cpp
const time_t now = time(nullptr);
if (now > 1600000000) {   // "anything past 2020 means SNTP replaced the default"
```

That reasoning holds only if the clock starts at the 1970 epoch. It does not — `setup()` seeds the
system clock **from the RTC**. A device whose RTC read **2092** passed the test on the first loop
iteration: the app immediately wrote the bogus time straight back into the RTC, buzzed, displayed
`TIME SET`, and powered the radio down having never sent a packet.

So the app that exists to fix the clock was the thing corrupting it, and it reported success every
time. It went unnoticed because nothing downstream used the timestamp until the session log did.

The fix is to ask the component that actually knows:

```cpp
#include <esp_sntp.h>
if (esp_sntp_get_sync_status() == SNTP_SYNC_STATUS_COMPLETED) { ... }
```

Two general lessons, the second more valuable than the first:

- **Never infer that an operation succeeded from a side effect that could already be true.** A
  proxy for success that is satisfied by the failure state is worse than no check.
- **A failure path that has never been observed is not known to work.** The correct sync had never
  been seen to fail, so the timeout branch — `no NTP reply` — had never once executed.

### `setSystemTimeFromRtc()` leaves the timezone set to GMT0

Session log rows came out with `local` identical to `utc`. The TZ rule was being installed at boot,
before `M5.Rtc.setSystemTimeFromRtc()`. That function (M5Unified `RTC_Class.cpp:193-202`) forces
`TZ=GMT0` so `mktime()` reads the RTC as UTC, then restores the previous value:

```cpp
char *oldtz = getenv("TZ");
setenv("TZ", "GMT0", 1);
tzset();
now.tv_sec = mktime(&t_st);
if (oldtz) { setenv("TZ", oldtz, 1); }   // <-- no tzset() after this
```

It never calls `tzset()` again, so the C library keeps using the GMT0 it last computed no matter
what the environment variable now says. (The saved `oldtz` pointer is also into the environment
that `setenv` just rewrote, which is its own problem.)

**Install TZ after `setSystemTimeFromRtc()`, never before.** Setting it before looks correct, reads
correctly, and does nothing.

Worth noting how this compounded with the bug above: a wrong clock and a wrong timezone are hard to
tell apart from one bad timestamp, and fixing either alone still leaves the log wrong. What
separated them was arithmetic — once local read 21:25 against a UTC of 03:25, the offset was
exactly 6 h, which is correct CST, proving the timezone was fine and the date was not.

### A log with no RESUME row cannot be reconciled

The counter deliberately auto-starts its clock on the first event, because requiring an explicit
start is friction that gets forgotten. That path did not log anything, so a real session produced:

```
21:26:33  PAUSE   27623
21:26:36  SAVE    27627
21:26:40  PAUSE   31794     <-- 4.2 s of session clock elapsed since the save
```

Two `PAUSE` rows in a row, the clock advanced between them, and nothing saying when play restarted.
**Every state transition needs a row, including the ones that happen as a side effect of something
else.** Implicit state changes are exactly the ones a log has to make explicit.

### Zero is not the same as not-applicable

`PAUSE` rows were written with `saves=0,goals=0` because the fields had to hold something. Those
events belong to no goalie, so anything plotting saves over time would see the count crash to zero
mid-game and recover. Non-shot rows now write **empty fields**. In a CSV, blank means "no value";
`0` is a claim.

### Check an invariant instead of eyeballing the data

Possession is split between two buckets that only accrue while the clock runs, which makes
`poss_us_ms + poss_them_ms == session_ms` true on every row by construction. Verifying that on all
20 rows of the first real session — including rows where the device was flipped mid-interval, where
the split was 2260/960 ms of a 3220 ms gap — proved the accounting in a way that reading numbers
never would.

### `capture.py` now survives the port disappearing

The board provides its own USB-Serial/JTAG, so a reset takes the COM port down and any held handle
dies. Since the launcher prints only from `setup()`, the interesting output exists **only** if you
are already capturing when the board restarts — which the tool could not do. It now waits for the
port to come back and carries on until its time budget expires.

The old "no data received" message assumed one cause (ROM download mode) when there are two, and
the second is far more common: **the sketch is running fine and simply has nothing to say.**

---

## 2026-08-16 (later) — a setter that replaces, and a feature we argued for but never used

### The third singleton: `setCallbacks()` replaces, it does not chain

The BLE keyboard stopped working, with a symptom that pointed everywhere except the cause: Windows
saw the device, connected, and bonded, while the device's own keyboard app said "not connected" and
typed nothing.

`NimBLEServer` holds exactly **one** callbacks pointer. `hid.cpp` and `buddy.cpp` both called
`setCallbacks()` on the same server, and `setup()` registers HID first, so buddy's builder ran
second and took the slot. Only `buddy::onConnect` ever fired; `hid::g_connected` stayed false, and
`typeText()` returns at its first check.

What made it expensive to find is that **everything externally observable was healthy** —
advertising, the GATT database, pairing, and the host-side connection all worked. Only the device's
private knowledge of the link was lost. It had also been latent since the buddy was added: the
keyboard was verified on Windows in the commit *before* the one that broke it, so "it used to work"
pointed at the wrong change.

This is the **third** time a NimBLE global has been quietly claimed by two owners in this project:

1. `init()`/`deinit()` — one app tearing the stack out from under another's live link
2. the GATT database — services added after `start()` never register
3. the server callbacks — the second owner silently disables the first

All three have the same shape and the same fix, which is now worth stating as a rule rather than
rediscovering a fourth time:

> **A global you can only *set*, never *add to*, needs exactly one owner and a registry for
> everyone else.**

`blecore` now installs its callbacks **before** running the GATT builders, so a future peripheral
that calls `setCallbacks()` itself breaks loudly instead of silently. Re-advertising after a
disconnect moved there too — both peripherals were doing it, each guarded on its own `g_running`,
so a disconnect while the *other* app was open left the device advertising nothing.

### We chose the protocol for a feature we then never read

`claude-buddy.md` argued for the official Anthropic protocol over the third-party one partly because
it "sends far richer data — session counts, token totals, **transcript lines**". The transcript
lines are the `entries` array in every heartbeat. `handleLine()` never parsed it, `Snapshot` had no
field for it, and the doc's own message table did not list it. The feature was in the sales pitch
and not in the build.

Nobody noticed because the two counters that *were* implemented looked like a finished screen.
**A partial implementation of a rich source looks exactly like a complete implementation of a poor
one**, from the outside and from the code.

Worth doing periodically: re-read the spec you integrated against and diff it, field by field,
against what you actually parse. Doing that here also produced an explicit list of what is skipped
and why, which is more useful than the silence that preceded it.

### The framebuffer is big-endian, and decoding it wrong looks fine

The first screenshot came back as a perfectly clean, perfectly plausible
image — correct layout, correct text, sharp edges — with the colours wrong.
The launcher's selected ring segment rendered **red** when it is drawn in
`COL_SAVE` (green), and the near-black unlit segments rendered **green**.

Byte-swap the constants and it falls out immediately:

| Drawn | As bytes | Read little-endian | Renders as |
|---|---|---|---|
| `0x07E0` green | `E0 07` | `0xE007` | red |
| `0x2104` near-black | `04 21` | `0x0421` | green |

**M5GFX keeps the framebuffer in the byte order the CO5300 wants over QSPI —
big-endian — and `readRect()` hands it back unchanged.** Nothing in the API
says so, and nothing fails if you get it wrong.

That is the part worth remembering: a channel-order bug does not crash, does
not warn, and does not look corrupted. It produces a *believable* picture.
Had the first capture been of a mostly-white screen, or of anything without a
known-colour element in it, it would have shipped. It was caught only because
the launcher happens to draw one segment in a colour the code names out loud,
so the expected value was checkable rather than a matter of taste.

The fix was not to hardcode the swap: the device now **names the pixel order
on the wire** (`SCREENSHOT 468 468 rgb565be`) and the host decodes what it is
told, the same reason the header carries the dimensions rather than assuming
468 x 468 — a number this repo has already had to correct once.

### State that only updates on events has to be seeded when you start listening

Turning the buddy off and on left it showing `ADVERTISING` while a host was plainly connected.
`end()` zeroed `g_connected` and `begin()` assumed it was starting from disconnected — but the
connection had already happened, so **no `onConnect` would ever fire again to correct it**. The link
count was sitting in `blecore` the whole time, unread.

The general shape: an observer that subscribes *after* the fact sees only future transitions, so it
must read current state once at subscribe time. Anything derived purely from edges is wrong until
the next edge, and if the next edge never comes it is wrong forever.

The same off/on cycle hid a worse one. `end()` nulled `g_tx`/`g_rx` on the reasoning that
"blecore rebuilds these on the next acquire()" — true **only** when the stack actually went down.
While another BLE user holds it up, `acquire()` returns at `if (g_refs++ > 0) return;` and runs no
builders at all, so the characteristics were never rebuilt and the buddy went permanently mute with
no recovery short of a reboot. `hid.cpp` had it identically.

A comment that states a postcondition — "these get rebuilt" — is worth checking against the code
that supposedly provides it. This one was accurate for the single-user case it was written in and
silently false the moment a second BLE user existed.

### A local mirror of remote state is a liability, not a convenience

The GoPro screen kept `g_recording` as its idea of whether the camera was rolling, and `BtnB` sent
the opposite of it. The flag was set only by our own button, never reset on entering the app, and
survived link drops and auto-reconnects — so it was wrong in every case the user did not personally
cause: camera started on its own shutter button, camera stopped when a card filled, or simply a
previous visit to the screen. And its one consumer was a **toggle**, which converts "slightly out
of date" into "stops the recording you are in the middle of".

Two separate fixes, and both were needed:

- **Ask, do not mirror.** The camera will tell you. Register once for `StatusId.ENCODING` on the
  Query characteristic and it pushes every change unprompted. `gopro::recording()` is now the
  camera's answer or `REC_UNKNOWN` — there is no third option where we make something up. The UI
  renders the unknown honestly rather than picking the friendlier-looking guess.
- **Make the dangerous direction unrepresentable.** Set Shutter is explicit on/off, not a toggle,
  so a build that never emits `03 01 01 00` cannot stop a recording however confused it gets.
  `TLV_SHUTTER_OFF` was deleted rather than left unused behind a condition, because a constant that
  exists is a constant the next edit can reach.

**Rule:** if the authoritative copy of a fact lives on another device, either subscribe to it or
admit you do not have it. And when being wrong is asymmetric — a missed start costs one button
press, a spurious stop costs a period of video — do not defend the dangerous direction with a
condition. Remove it from the program.

---

## 2026-11-20 — asking the camera everything, and a number that erases its neighbours

### Ask for everything once before choosing what to subscribe to

The camera health statuses were planned from a list of candidate IDs. Instead of registering the
three candidates and hoping, a throwaway probe build asked for **all** of them: a Get or Register
query with no ids returns every value the camera has (`01 13`, `01 12`, `01 53`, and `01 3C` for
hardware info). Ten minutes of recording and tagging with that build answered questions the plan
had not thought to ask:

- **35 (video time left) is never pushed**, so subscribing alone would have shown a value frozen
  at connect time for the whole game. It is polled now.
- **13, 14 and 54 are pushed once a second while recording.** Registering everything, the obvious
  lazy design, would have meant constant traffic all game.
- **58 counts HiLights and resets when recording stops.** It is a second, independent confirmation
  of every tag, which was not on anyone's list.
- **The camera was a HERO11, not the HERO12 the docs had claimed for three months.** The hardware
  info reply said so.

**Rule:** before designing around a protocol's push behaviour, dump the whole surface once on real
hardware and watch it while doing the real task. The spec says what exists, not what gets pushed
or when.

### USB serial drops characters when the BLE task prints a lot

The probe printed every packet and every parsed value from the NimBLE callback. At hundreds of
lines a second the HWCDC transmit buffer overflowed and **characters went missing mid-line**
(`[g   0x13 ST   10`). The BLE data itself was intact: the parsed ids still ran in order. But a
watch filter keyed on exact text missed two of six HiLight pushes, and the count looked like it
had jumped from 2 to 5.

**Rule:** when serial output is heavy, cross-check counts against a second source (here the command
acks) before believing a gap. Log only what you will read: the production build logs changes only.

### A big number's text box erases whatever was drawn before it

`ui::bigNumber()` at size 3 draws with a background colour, so it fills a box about 144 px tall,
much taller than the digits look. The `GP` line sat inside that box above the digit and was drawn
**first**, so every redraw wiped its middle. The short old label `GP NOT REC` had been losing its
middle the same way whenever a count was two digits wide, and nobody noticed. A screenshot
showed `GP N ... 2h38` the first time the line got longer.

**Rule:** a filled-background text call owns its whole box, not just its glyphs. Draw neighbours
after it, or keep them outside the box, and screenshot the worst case (longest label, widest
number, paused).

### A device that has just woken up reports nonsense for a moment

Reconnect-at-power-on worked first time. The first time the camera itself was switched off and on,
it buzzed two alerts, card and "5 minutes left", for a camera that was perfectly fine. Its first
status reply after powering on said card **BUSY** and **0 s** of video left. A moment later it said
OK and 2h37m. The alert logic believed the first answer, and every camera power-on in a game would
have buzzed.

Item 1 was tested by connecting to a camera that had been on for a while, so the startup values
never came up. Item 3 made a camera powering on mid-session a normal event, and that is when they
appeared.

**Rule:** a remote device's first report after it boots is a transitional state, not a reading.
Map the transitional codes (BUSY here) to "unknown". Gate dependent values on the state that makes
them meaningful: video time means nothing until the card is OK. Before trusting an alert path,
test it across the other side's reboot as well as your own.

### Reconnecting to a camera turns it on

Auto-reconnect was built to bring the link back after a drop. Its first real test showed it also
**wakes a camera that was switched off**: the HERO11 keeps BLE listening while off, and a connect
powers it up. That is good during a game. Outside one it meant the camera could not be left off
while the device was on, and every device power-up switched it on.

**Rule:** before automating a connection, find out what connecting does to the other side. The
fix was not to stop reconnecting. It was to make "leave it alone" an explicit, persistent state
(disconnect survives a reboot) rather than something a reboot silently undoes.

### The camera rate-limits HiLights, and a rejection is not always a lost tag

Fast presses got `rejected-1` and an alert buzz. The session CSV supplied the timing: rejected at
250 and 550 ms after an accepted tag, confirmed at 812 and 1200 ms. A refusal that close to a
confirmed tag loses nothing, because that marker is already on the play. So it is now logged
`covered` without an alert.

**Rule:** an error code says what the other side did, not whether anything was lost. Decide what
an alert means for the user ("a shot has no marker"), then map codes to it, using measured timing
from a log rather than a guess.

### The log found a clock problem nobody was looking for

The first session CSV pulled over USB was named `shots-20000411-...`: the RTC had been reset to
2000 some time since the August validation. Counting and HiLights do not care, but every wall-clock
column in the log is wrong for reconciling against video. Nothing on screen shows the year.

**Rule:** look at the real output file, not just the serial log of the code that writes it. Fix
with the WI-FI TIME app. A USB `SETTIME` command would avoid needing the configured network.

### A failure at the rink left no trace, because every diagnostic went to serial

The link failed during a game (2026-12). Resetting the camera's connections and re-pairing fixed
it, but nothing recorded why. `gopro.cpp` printed disconnect reasons, encryption error codes and
scan candidates, all to `Serial`, and nobody has a laptop on the bench. The saved camera's address
had also changed (`da:8d:...` became `e7:fc:...`). The scan accepted only the saved address, so an
address change alone was enough to lock the device out of its own camera.

**Rule:** anything that can fail away from the desk writes its diagnostics to flash, not only to
serial (`/ble.log`, `pulllogs.py --ble`). And a "stable" identifier from one test is a hypothesis.
Keep a second key to match on (the camera's name), and log loudly when the first one moves.

### The second key was the wrong one too

The log paid off on the same day: after a battery swap the camera went silent, and came back at a
new address with **no name** in its advert after a recovery on the camera (`ble.md`). The name
fallback added that morning could not fire. The device had also saved the bare address as the
camera's "name", which disabled the fallback for good. The "refusing, use pairing mode" prompt
never showed either: it counted only attempts where the camera was heard, and this was silence. The
only identifier that held was the **serial**, which the device already stored.

**Rule:** match on what the device itself proves after connecting (the serial), not on what an
advert may or may not carry. A fallback that accepts an unverified candidate must verify before it
saves anything. And give silence its own advice: "is it on?" is wrong when it is on.

### The first explanation for the silence was wrong too, and a second receiver settled it

The first reading of the Dec 5 log was "the battery swap changed the camera's address". On
2026-12-12 the failure reproduced on the bench. Pairing mode didn't help, the phone switched off
didn't help, and only a scan from the **PC's** Bluetooth, which also heard no GoPro, proved the
camera itself was silent. The fix was the camera's Wireless Connections toggle, Off then On, while
the menu claimed it was already On. Address and bond were unchanged.

**Rule:** when one radio hears nothing, ask a second, independent radio before changing code on
either side. And reproduce the field failure on the bench before writing up its cause.
