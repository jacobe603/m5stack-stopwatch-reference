# CLAUDE.md

This file provides guidance to Claude Code (claude.ai/code) when working with code in this repository.

# M5Stack StopWatch — Project Reference

Reference folder for building apps on the **M5Stack StopWatch (SKU C152)** — ESP32-S3R8 driving a
1.75" round AMOLED (466x466, CO5300 over QSPI) with two programmable buttons, touch, IMU, RTC,
audio in/out, a vibration motor and a 450 mAh battery.

**Goal of this repo: a hockey goalie shot counter that HiLights every shot on a GoPro.** See
`shot-counter.md` for the application design. This is the hockey build: the Claude buddy and BLE
keyboard apps were removed on 2026-11-17. Tag `full-launcher-with-buddy-hid` has them.

This file is the entry point. It carries the facts that must never be re-derived. Detail lives in the
files listed at the bottom — read them lazily, when the task needs them.

> **Validation status: VERIFIED ON HARDWARE (2026-08-15).**
> `validate/validate.ino` ran on a real device and closed all nine original open questions — see the
> readout below — including the three that needed physical interaction (touch coverage, button
> identification, IMU axis orientation).
> Everything else is traced to a primary source — the official C152 datasheet PDF (rev 2026-08-11,
> in `docs/`), the M5Stack Arduino core `boards.txt`/variant installed on this machine, or the
> M5GFX / M5Unified source that drives this board. Items still marked **UNVERIFIED** are the ones
> most likely to bite.

---

## Build, flash, verify

`arduino-cli.exe` is installed but **not on PATH**. Prefix a PowerShell session with:

```powershell
$env:PATH = "C:\Program Files\Arduino CLI;$env:PATH"
$env:ARDUINO_DIRECTORIES_USER = "C:\Apps\m5stack\arduino"   # local libraries - see below
```

**Libraries come from `C:\Apps\m5stack\arduino\libraries`, not the OneDrive sketchbook** (since
2026-12-05). The default sketchbook, `OneDrive\Documents\Arduino`, holds 67 libraries as OneDrive
cloud files. Library detection preprocessed sources from all of them through OneDrive's sync
layer plus Defender, at 6-13 s of CPU per file. A cold build had run for 20 minutes without
reaching the compile step. The local folder holds only M5Unified 0.2.19, M5GFX 0.2.26 and
NimBLE-Arduino 2.5.1, copied from the sketchbook. It is not in git; to recreate it, copy those
three folders again. Without the env var a build still works, just slowly, against the OneDrive
copies.

**Adding or removing a file in `launcher/` forces a full rebuild.** `build.options.json` lists the
sketch's files (`additionalFiles`), and any change there makes arduino-cli wipe `.build`. Edits to
existing files rebuild incrementally. So does changing `ARDUINO_DIRECTORIES_USER`, which changes the
libraries folder.

| Task | Command |
|---|---|
| Compile the app | `arduino-cli compile --fqbn m5stack:esp32:m5stack_stopwatch --build-path .build launcher` |
| Compile **and** flash | same, plus `--upload -p COM7` |
| Flash an existing build | `arduino-cli upload --fqbn m5stack:esp32:m5stack_stopwatch -p COM7 launcher` |
| Find the port | `arduino-cli board list` — this machine is **COM7** (`VID_303A&PID_1001`); it was COM5 until 2026-11-17, so if COM7 fails, re-check |
| Read serial | `python tools/capture.py --port COM7 --seconds 20` |
| Pull session CSVs over USB | `python tools/pulllogs.py --port COM7 --latest` (no Wi-Fi needed; no option = list) |
| Read the GoPro link log | `python tools/pulllogs.py --port COM7 --ble --stdout` |
| Hardware validation sketch | same two commands with `validate` in place of `launcher` |

**Always pass `--build-path .build`** (gitignored). Measured on this machine, 2026-08-16: a cold
build of `launcher/` takes **451 s**, an incremental no-op rebuild in the same path **39 s**. Without
it every compile is a cold one, because `arduino-cli`'s default temp build directory is not reused
across invocations. Budget for the cold build the first time after a clean, and batch edits rather
than recompiling to check each one.

**There is no test suite, and there cannot be a useful one off-device.** Verification is: compile,
flash, run, read the serial capture — then physically press the thing. Anything involving buttons,
touch, the IMU or haptics is only "verified" once a person has confirmed it on the device.

**You can, however, see the screen.** `python tools/screenshot.py --port COM7 --out x.png` pulls the
panel's framebuffer over USB and writes a PNG — real pixels, no camera. Use it to check layout
yourself instead of asking whether text overlaps: three text collisions in one app were found
this way. The person still has to navigate to the screen you want. Two traps it already cost:
the framebuffer is **big-endian** (decoding it wrong yields a plausible image with red and green
swapped), and a screen that repaints while the read runs can tear — capture twice and compare if a
result looks odd.

**Use `tools/capture.py`, never `arduino-cli monitor`.** pyserial and `arduino-cli monitor` assert
DTR/RTS on open, which on this board's native USB-Serial/JTAG requests the ROM bootloader: the
sketch stops and serial goes silent, and *attaching the monitor is what caused it*. `capture.py`
clears `dtr`/`rts` before opening. Never pass its `--reset` flag. If the board goes quiet with a
flashing green LED it is in download mode — **short-press the power button**; nothing sent over USB
gets it out, and uploads still succeed there, so a successful flash proves nothing.

Board-menu defaults are all correct (OPI PSRAM, QIO 80 MHz, 16 MB, CDC on boot,
`app3M_fat9M_16MB` = 3 MB app / 9.9 MB FATFS). Do not pass board options unless correcting a wrong
IDE setting. Libraries: **M5Unified 0.2.19** (pulls M5GFX 0.2.26) and **NimBLE-Arduino 2.5.1**
— `validate/` needs only the first. (ArduinoJson was for the Claude buddy and is no longer used.) Never add `M5PM1` / `M5IOE1`; both are
vendored inside M5Unified and adding them invites duplicate symbols.

### `launcher/config.h` is gitignored

Wi-Fi credentials, the POSIX TZ rule, and the optional `BLE_DEVICE_NAME` live there; copy
`config.h.example` to create it. The sketch compiles without it (`#if __has_include("config.h")`),
so a fresh clone builds and the Wi-Fi app just reports "not configured".

---

## Code architecture — `launcher/`

One Arduino sketch: a shell, a shared services layer, and six apps.

**The game session is shared** by the shot counter and the GoPro app (`shots.h`, implemented in
`app_shotcounter.cpp`). The GoPro app alone is enough for a game: LEFT = SAVE and RIGHT = GOAL while
recording, holding undoes, and both write the same CSV. See `shot-counter.md`, "The GoPro app logs
the game too".

**The app shell — `apps.h` + `launcher.ino`.** An app is a `struct App`: metadata plus three
function pointers, `onEnter` / `onLoop` / `onExit`. No virtual dispatch, no dynamic allocation —
the registry is the static `APPS[]` table in `launcher.ino`, so adding an app is one table entry
plus one `.cpp` defining `extern const App APP_X`. `onLoop` runs after `M5.update()` (button and
touch state is fresh) and must not block.

**The launcher owns `loop()` and runs background services regardless of which app is open.**
`gopro::service()` (keep-alive, auto-reconnect) is driven from the launcher, not from the GoPro
app, so the link survives app switching and the shot counter never touches BLE plumbing. It
exposes one-shot `take*Event()` accessors (link lost, HiLight failed) that the launcher turns into
alert haptics.

**`ui.h` / `ui.cpp` — drawing and haptic vocabulary.** Verified geometry constants, the dark
AMOLED palette, and a **non-blocking** buzz state machine serviced from the main loop (never
`delay()` in an input handler). Two rules that were bugs first: the flash ring (`FLASH_R0/R1`) and
the battery arc (`BATT_R0/R1`) must occupy **disjoint radial bands**, and any full-screen redraw
must end with `ui::flashRedraw()` or it erases a still-live flash. The haptic patterns are a real
interface — face-down operation has no screen — so keep them distinguishable *by feel*.

**`ble_core.h` — the NimBLE stack lifecycle.** The only BLE user is the GoPro link, a central;
the device runs no GATT server and never advertises. The stack is still **reference counted**
(up on the first `acquire()`, down on the last `release()`) so a second BLE user can be added
without either tearing it down under the other. `blecore::setName()` must run before the first
`acquire()`; the name is baked in at `init()`. If you ever add a BLE *peripheral* back, read
`ble_core.h` at tag `full-launcher-with-buddy-hid` first: it records three rules (register GATT
before the server starts, one owner for the server callbacks, the 31-byte advertisement) that
each failed intermittently when violated.

**Persistence is NVS via `Preferences`,** in three namespaces:
- `sys`: brightness, and `scadv` (the advanced shot counter toggle)
- `shotcnt`: a versioned `Persist` struct plus the active log path
- `gopro`: the saved camera's address and name, a backup of our bond key records (`bk_our`,
  `bk_peer`), and the camera's last firmware/serial. The device does **not** connect at power-on
  (since 2026-12-05) — a button press in the GoPro app does. `forgetBonds()` clears the namespace.
- `gplog`: the boot counter that numbers lines in the link log.

**The GoPro link log is `/ble.log` on FFat** (`gopro::linkLog()`, rotated to `/ble-old.log` at
128 KB): boots with reset reason, every connect attempt, scan candidates, encryption errors, bond
store changes, disconnect reasons, and the camera's firmware/serial per link. Read it FIRST when a
link misbehaved: `python tools/pulllogs.py --port COM7 --ble --stdout`. Serial `BLEINFO` prints
the link state now.

The shot counter writes on
**every single event** — the power button is PMIC-wired, so there is no shutdown callback to save
from. Changing `Persist` means bumping `PERSIST_VERSION`, which **discards any in-progress session**
on the next boot; warn before flashing such a build.

**`logfile.*` — session CSVs on the 9.9 MB `ffat` partition,** mounted at boot in `setup()` (a
virgin partition needs formatting, and that cost must not land on the first save of a game). One
file per session, closed after every write. `app_logs.cpp` serves them over Wi-Fi. Rows carry both
UTC and local time: the RTC stores UTC, video files are stamped local.

**The device clock is set from the GoPro on every link** (2026-12-05, `gopro.cpp`
`readCameraClock()`): command `0x10` Get Local Date Time. The camera's LOCAL time is converted to
UTC through the device's own `TZ_POSIX`, and the RTC is written on the loop task. So the CSV's
`local` column and the camera's file timestamps come from one clock. It only changes the clock when
they differ by 2 s or more. Every reading goes into `/ble.log` with the raw bytes. **Verified on the
HERO11 on 2026-12-05:** the reply was `0A 07EA 0C 05 0B 05 29 FED4 01` = length byte, then
2026-12-05 11:05:41, then a big-endian UTC offset of -300 min with DST=1. That offset is WRONG for
December in US Central (it should be -360, no DST), but the local time matched the PC to the
second. Use the camera's local time; never trust its offset.

**Two clock traps, both of which shipped and corrupted timestamps.** `setenv("TZ",…)` + `tzset()`
must come **after** `M5.Rtc.setSystemTimeFromRtc()` — that function forces `TZ=GMT0` and restores
the old value without calling `tzset()`, so setting TZ first silently does nothing. And never infer
an NTP sync succeeded from the clock "looking recent"; the system clock is seeded from the RTC, so
a wrong RTC passes that test instantly. Ask `esp_sntp_get_sync_status()`. See `lessons-learned.md`.

---

## Critical facts

| Fact | Value |
|---|---|
| SoC | ESP32-S3R8, Xtensa LX7 dual-core, 240 MHz |
| Flash | 16 MB |
| PSRAM | 8 MB, **Octal (OPI)** — mandatory, see below |
| Panel | CO5300, 1.75" round AMOLED, **466x466**, QSPI, RGB565 |
| Touch | CST820B, I2C `0x15` (driven by M5GFX's `Touch_CST816S`) |
| Buttons | 2 programmable (G2 = KEYA/yellow, G1 = KEYB/blue) + power button (PMIC-managed) |
| IMU | BMI270, I2C `0x68` |
| RTC | **RX8130CE**, I2C `0x32` — *not* the BM8563/PCF8563 used on most M5 gear |
| Audio | ES8311 codec `0x18`, MEMS mic, AW8737A amp, 8 ohm 1 W speaker |
| Haptics | Vibration motor on M5IOE1 IO9, PWM @ 2 kHz |
| PMIC | M5PM1, I2C `0x6E` |
| IO expander | M5IOE1, I2C `0x4F` |
| Battery | 450 mAh, charge current 185 mA default / 425 mA selectable |
| Library | **M5Unified** (>= 0.2.19) + **M5GFX** (>= 0.2.26) |
| Arduino FQBN | `m5stack:esp32:m5stack_stopwatch` (package `m5stack`, **not** stock Espressif) |

### OPI PSRAM is mandatory — the display will not come up without it

M5GFX guards StopWatch panel initialization behind a compile-time check
(`M5GFX.cpp`, `board_M5StopWatch` branch):

```
#if !(defined(CONFIG_ESP32S3_SPIRAM_SUPPORT))
  ESP_LOGE(LIBRARY_NAME, "M5StopWatch need OPI-PSRAM enabled");
#elif !defined (CONFIG_SPIRAM_MODE_OCT)
  ESP_LOGE(LIBRARY_NAME, "M5StopWatch need OPI-PSRAM enabled");
#else
  ... entire panel + touch setup ...
#endif
```

If PSRAM is off or set to QSPI, the whole init block is compiled out: the board autodetects, logs
the error, and you get **no display and no touch** — not a crash, just a dark screen. In PlatformIO
that is `board_build.arduino.memory_type = qio_opi`. In Arduino IDE it is the **PSRAM: "OPI PSRAM"**
board menu entry (the first entry, so `arduino-cli` picks it by default — but the base property in
`boards.txt` is `psram_type=qspi`, so **never select "QSPI PSRAM" by hand**).

### The panel is a framebuffer panel, not a direct-write panel

`M5GFX::init` wraps `Panel_StopWatch` in a `Panel_AMOLED_Framebuffer` with `setAutoDisplay(true)`.
Every draw call lands in a **~438 KB RGB565 buffer in PSRAM** (468 x 468 x 2), which is then pushed
to the panel. Consequences:

- Drawing is cheap; *pushing* is the cost. Batch your drawing.
- You do not need your own `M5Canvas` for flicker-free updates — you already have one.
- Budget PSRAM accordingly before allocating large buffers of your own.

### Round screen: the drawing surface is 468 x 468, and corners do not exist

**Verified on hardware:** `M5.Display.width()` and `.height()` both return **468**, in every
rotation. M5GFX sets `panel_width = panel_height = 468` with `offset_x = 6` against a 480x480
memory window, and programs the Tear Effect line to `0x1D2` (466) — the glass shows 466.

Draw against a **468 x 468 square whose centre is (234, 234)**, and treat only the inscribed
**circle of radius ~233** as visible. Anything in the corners of the bounding square is lost with
no warning. Layout radially — arcs, rings and centred text — not in rectangles.

```cpp
constexpr int W = 468, CX = 234, CY = 234, R = 233;
// Largest square that fits inside the circle: side = 2R/sqrt(2) ~= 329
constexpr int SAFE_X0 = 69, SAFE_Y0 = 69, SAFE_W = 330, SAFE_H = 330;
```

### The power button is not a GPIO

Short press = power on / reset. **Double press quickly = power off.** It is wired to the M5PM1, not
to the ESP32, so you cannot read it and you cannot stop the user powering the device down mid-count.
Anything that must survive shutdown has to be in NVS (`Preferences`) **at the moment it changes**.

Only `M5.BtnA` (G2, KEYA, yellow) and `M5.BtnB` (G1, KEYB, blue) are readable, both active-low
plain GPIO inputs.

### Do not connect a battery to the pin labelled BAT

Official erratum on the datasheet's first page: on some batches the rear-bus pin **silkscreened
`BAT` is actually `5V IN`**, an input for external 5 V supply. Connecting a lithium cell there is a
hardware-destroying mistake. It is pin 14 of the EXT 2.54 bus — see `hardware-specs.md`.

### Entering download mode

**Hold the power button ~2 seconds until the internal green LED lights, then release.** Unlike the
PaperS3 this is the documented, expected procedure for this board.

---

## Minimal working sketch

```cpp
#include <M5Unified.h>

void setup() {
  auto cfg = M5.config();
  M5.begin(cfg);

  M5.Display.setTextColor(TFT_WHITE, TFT_BLACK);
  M5.Display.setTextDatum(middle_center);
  M5.Display.setTextSize(3);
  M5.Display.drawString("Hello StopWatch", 234, 234);   // 468/2
}

void loop() {
  M5.update();
  if (M5.BtnA.wasPressed()) M5.Power.setVibration(180);
  if (M5.BtnA.wasReleased()) M5.Power.setVibration(0);
}
```

## Verified hardware readout — 2026-08-15

```
Board id:  30  (30 == StopWatch)      Chip:       ESP32-S3 rev 2
CPU:       240 MHz, 2 core            Flash:      16777216 bytes
PSRAM:     8388608 bytes              PSRAM free: 7942504 bytes
Heap free: 285512 bytes               ColorDepth: 16  (rgb565)
Default:   468 x 468                  Rotation 0-3: 468 x 468 (all)
Batt:      100%  4170 mV  chg=1       ExtOutput:  1  (PORT.A 5V)
RTC:       2026-08-15 16:13:16        RTC enable: 1
IMU:       enabled=1 type=6 (bmi270)
```

Settled by this run:

| Finding | Detail |
|---|---|
| **Autodetect works** | `M5.getBoard()` = 30 = `board_M5StopWatch`. |
| **The panel is 468 x 468** | Not 466, not 480. `width()`/`height()` both return **468**, so the centre by `width()/2` is **(234, 234)**. Rotation does not change dimensions — it is a square. |
| **Framebuffer costs ~436 KB PSRAM** | 8388608 - 7942504 = 446,104 bytes used at `M5.begin()`; 468 x 468 x 2 = 438,048 of that is the framebuffer. Prediction confirmed. 7.9 MB PSRAM still free. |
| **Colour depth is RGB565** | `getColorDepth()` = 16. |
| **The RTC ships correct** | Read `2026-08-15 16:13:16` — the real date. Unlike the PaperS3, which boots at year 2077. Usable immediately, no NTP needed to get a sane timestamp. |
| **Battery reads sanely** | 100% at 4170 mV. |
| **`isCharging()` flickers when full** | Returned `1` then `0` seconds apart at 4170/4164 mV. Charge termination cycling. **Debounce it**; do not treat a single read as truth. |
| **IMU is live** | `imu_t` 6 = `imu_bmi270`. |
| **PORT.A 5V is ON after `M5.begin()`** | `getExtOutput()` = 1. Earlier assumption that it defaults off was wrong. |

### Buttons — physical mapping confirmed

| Physical position | M5Unified | GPIO | Datasheet label |
|---|---|---|---|
| **Left (thumb)** | `M5.BtnA` | G2 | KEYA (yellow) |
| **Right (forefinger)** | `M5.BtnB` | G1 | KEYB (blue) |

Verified by pressing each and reading the serial log. No bounce or ghost presses — M5Unified's
debounce is sufficient on its own.

### Touch covers the whole panel — the `233` raw range is a red herring

M5GFX configures the CST816S with `x_max = y_max = 233`, exactly half of 466, which looked like it
would clamp input to one quadrant. **It does not.** Tapping the four edge targets returned:

| Target drawn at | Reported |
|---|---|
| (234, 26) north | (246, 20) |
| (234, 442) south | (240, 462) |
| (26, 234) west | (24, 247) |
| (442, 234) east | (452, 244) |

X spans **24..452**, Y spans **20..462** — the full surface. Errors of 5-20 px are well inside a
fingertip contact patch (the panel is ~10.5 px/mm), so **no calibration is needed**.

Touch is **single-point**: `id` was always 0. Do not design two-finger gestures.

### Haptics and IMU — both confirmed

**The vibration motor works.** A buzz is clearly felt on `BtnA` at `setVibration(200)` for 60 ms.
This is the eyes-off feedback channel the shot counter's interaction design depends on.

**The IMU reads correctly, in units of g.** Lying flat on its back (screen up):

```
ax = 0.01..0.05     ay = 0.01..0.05     az = +1.01
```

So **+Z points out through the screen face**, and gravity registers as `az = +1` when face up,
`az = -1` when face down. Values are **g, not m/s²**. Despite there being no axis-remap entry for
this board in `IMU_Class.cpp`, the raw BMI270 axes land in a sane orientation — no correction
needed.

Useful consequences: `az < -0.8` is a reliable "face down" test (good for blank-the-screen), and
the magnitude `sqrt(ax²+ay²+az²)` deviating from 1.0 indicates real acceleration rather than tilt.

## Open questions

**None outstanding.** All nine questions from the first pass are closed. The hardware is
characterised; remaining unknowns are measurements rather than facts — see `power-management.md`
for the battery-runtime figures, which are still arithmetic rather than metered.

## Files in this folder

| File | Contents |
|---|---|
| `hardware-specs.md` | Full specs, complete pin map, I2C map, M5PM1 / M5IOE1 rails, EXT bus |
| `build-setup.md` | Arduino CLI/IDE, PlatformIO, ESP-IDF, UIFlow2, download mode, troubleshooting |
| `display-api.md` | CO5300 + M5GFX: framebuffer model, round-screen geometry, touch, brightness |
| `power-management.md` | M5PM1, battery, charge current, vibration motor, rails, runtime budget |
| `audio.md` | ES8311 codec, speaker, microphone, I2S routing, `M5.Speaker` / `M5.Mic` |
| `wireless.md` | Wi-Fi, BLE overview, SoftAP, NTP, and the UTC-in-RTC time model |
| `ble.md` | BLE in depth: GoPro control protocol, NimBLE 2.x, and the other target devices |
| `shot-counter.md` | The goalie shot counter: requirements, input design, data model, roadmap |
| `lessons-learned.md` | Running log of what actually bit us, and why |
| `llm-development.md` | How this repo is structured for LLM-assisted firmware work, and why |
| `references.md` | Annotated links: official docs, datasheets, protocols, community projects |
| `README.md` | Public-facing overview: apps, verified status, known gaps |
| `launcher/` | **The application.** App shell + shot counter, stopwatch, Wi-Fi time, GoPro, session logs, settings |
| `validate/` | Hardware validation sketch — run this first on a new device |
| `tools/capture.py` | Bounded serial capture that does not trip download mode |
| `tools/screenshot.py` | Framebuffer → PNG over USB serial; works on any screen, in any app |
| `tools/pulllogs.py` | Session CSVs over USB serial (`LOGLIST` / `LOGCAT`); works in any app, no Wi-Fi |
| `docs/StopWatch-C152-datasheet.pdf` | Official product datasheet, rev 2026-08-11 |

## Built-in peripheral coverage

The goal is that this repo understands **everything built into the device**. External sensors and
auxiliary GPIO are deliberately out of scope for now.

| Subsystem | Documented in | Verified on hardware | Used by an app |
|---|---|---|---|
| Display (CO5300 AMOLED) | `display-api.md` | Yes | Yes |
| Touch (CST820B) | `display-api.md` | Yes | Yes |
| Buttons (G1 / G2) | `hardware-specs.md` | Yes | Yes |
| Vibration motor | `power-management.md` | Yes | Yes |
| Battery / PMIC (M5PM1) | `power-management.md` | Yes | Yes |
| RTC (RX8130CE) | `wireless.md` | Yes | Yes |
| IMU (BMI270) | this file | Yes | **Yes** — shot counter team switch |
| Wi-Fi | `wireless.md` | Radio confirmed; app untested | Yes |
| BLE central (GoPro) | `ble.md` | **Yes — HERO11 verified end to end** | Yes (HiLight on every shot) |
| BLE peripheral (HID keyboard) | `ble.md` | **Yes — Windows 11 verified** | Removed from the hockey build |
| BLE peripheral (Claude buddy) | tag `full-launcher-with-buddy-hid` | **Yes — desktop + CLI, allow and deny** | Removed from the hockey build |
| FFat storage (9.9 MB) | `shot-counter.md` | **Yes — session CSVs written and downloaded** | Yes (session logs) |
| Speaker + AW8737A amp | `audio.md` | **No** | No |
| Microphone | `audio.md` | **No** | No |
| IO expander (M5IOE1) | `hardware-specs.md` | Indirectly | Via M5Unified |
| Green LED | — | n/a | **Not addressable.** PMIC-owned download-mode indicator; `_setup_led()` in M5Unified has no case for this board. |

## App control conventions

Set by the launcher, followed by every app:

| Gesture | Meaning |
|---|---|
| `BtnA` click (left / thumb) | primary action |
| `BtnA` hold | undo the primary action |
| `BtnB` click (right / forefinger) | secondary action |
| `BtnB` hold | undo the secondary action |
| **Both buttons held ~1 s** | **back to the launcher** |

**On-screen button hints use the keys' own colours:** LEFT is marigold (`ui::COL_BTN_A`), RIGHT
periwinkle (`ui::COL_BTN_B`), defined once in `ui.h`. Draw any "which button does what" line with
`ui::buttonHints(left, right, y)`, never `ui::text()` with a colour picked locally, so a change in
`ui.h` reaches every app. Keep the words LEFT / RIGHT in the label, so a hint never depends on
colour alone.

**Exception, the GoPro app (2026-12-16): `ui::rimHints(left, right)`** curves each label along the
rim beside its key, at `RIM_LEFT_DEG` / `RIM_RIGHT_DEG` (-38 / +38 degrees from 12 o'clock; the
keys are symmetric about the vertical axis). Position says which button, so those labels drop
LEFT / RIGHT. Font2, glyphs rotated with `pushRotateZoomWithAA` (plain rotation breaks thin
strokes). The other apps still use `buttonHints()`; moving them over is open.

Both-buttons-to-exit matches the factory firmware, so it is already familiar. It has one
consequence apps must respect: forming the chord also crosses each button's individual hold
threshold, so **every hold action must be gated on `!navChordActive()`** or reaching for the
launcher will fire it. See `apps.h`.

## Conventions used here

- Every pin number, version bound, and config value carries its source.
- Anything not confirmed against a primary source is marked **UNVERIFIED**.
- Research date: **2026-08-15**, against m5stack:esp32 **3.3.8**, M5Unified **0.2.19**,
  M5GFX **0.2.26**. Library versions move; re-check bounds before trusting them.
