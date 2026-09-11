# M5Stack StopWatch — Reference & Applications

Hardware-verified development reference and a working multi-app firmware for the **M5Stack
StopWatch (SKU C152)** — an ESP32-S3R8 with a 1.75" round 466x466 AMOLED (CO5300 over QSPI), two
programmable buttons, touch, IMU, RTC, audio in/out, a vibration motor and a 450 mAh battery.

**This repo exists for two audiences.** If you have one of these devices and want to build something
on it, the reference files below save you the week we spent finding out which parts of the official
documentation are wrong. If you want to develop firmware *with an LLM*, the way this repo is
organised is the point as much as its contents — see
[`llm-development.md`](llm-development.md).

Every fact here was checked against a real device, and anything that wasn't is labelled
**UNVERIFIED** rather than quietly asserted. That distinction did real work: the official
documentation is wrong or misleading on several points, listed further down, and the display is a
different size than its own datasheet says.

The application this grew around is a **hockey goalie shot counter**
([`shot-counter.md`](shot-counter.md)).

## What it looks like

Real device captures, not mock-ups — the panel is a framebuffer in PSRAM, so the firmware can read
its own pixels back over USB ([`tools/screenshot.py`](tools/screenshot.py)). Corners are
transparent because the round glass genuinely has none.

| Launcher | Shot counter | Stopwatch |
|---|---|---|
| ![Launcher](docs/img/launcher.png) | ![Shot counter](docs/img/shot-counter.png) | ![Stopwatch](docs/img/stopwatch.png) |
| Ring shows position in the app list; slide a finger around the rim to move through it | Saves, goals, save percentage and time of possession, all driven by two buttons and a flip | Start/stop, lap, reset |

| Claude buddy | Usage limits | Session logs |
|---|---|---|
| ![Claude buddy](docs/img/claude-buddy.png) | ![Usage limits](docs/img/usage-limits.png) | ![Session logs](docs/img/session-logs.png) |
| Live Claude session state over BLE | 5-hour and 7-day subscription windows | CSV export over Wi-Fi |

## Apps

`launcher/` is one sketch containing an app shell and eight apps. `BtnB` (right) cycles, `BtnA`
(left) opens, **both buttons held** returns to the launcher from anywhere. The launcher's position
ring is also a **dial** — slide a finger around the rim to move through the apps in either
direction, or land on a segment to jump to it. Touch never opens an app; that stays a button.

| App | What it does | Verified |
|---|---|---|
| **Shot counter** | Two goalies selected by screen orientation; save/goal on the buttons, hold to remove; time of possession from the same flip; every shot fires a GoPro HiLight and appends to a session CSV | on device, not yet at a rink |
| **Stopwatch** | Start/stop, lap, reset | yes |
| **Wi-Fi time** | Syncs the RTC from NIST, then shuts the radio down | built, untested |
| **GoPro** | Pair, start recording, camera-confirmed HiLight tagging, recording state read back from the camera | **yes, HERO12 Black** |
| **BLE keyboard** | Types a string from `config.h` into any BLE HID host | **yes, Windows 11** |
| **Claude buddy** | Live Claude session state, a transcript activity feed, and permission prompts answered from the device | **yes, desktop and CLI** |
| **Session logs** | Serves the session CSVs over Wi-Fi so they can be synced against video | **yes, downloaded and checked** |
| **Settings** | Brightness, device info, BLE-keyboard auto-start | yes |

---

## Status

**Verified on hardware, 2026-08-15.** `validate/validate.ino` was compiled, flashed and run on a
real StopWatch, and the launcher apps were exercised on the device. Runtime readout:

```
Board id:  30  (30 == StopWatch)      Chip:       ESP32-S3 rev 2
CPU:       240 MHz, 2 core            Flash:      16777216 bytes
PSRAM:     8388608 bytes              PSRAM free: 7942504 bytes
Heap free: 285512 bytes               ColorDepth: 16  (rgb565)
Default:   468 x 468                  Rotation 0-3: 468 x 468 (all)
Batt:      100%  4170 mV              ExtOutput:  1  (PORT.A 5V)
RTC:       2026-08-15 16:13:16        IMU: bmi270
```

| Confirmed | Detail |
|---|---|
| Board autodetect | `M5.getBoard()` = 30 = `board_M5StopWatch` |
| **Panel is 468 x 468** | Not 466, not 480. Centre is **(234, 234)**. Identical in all four rotations. |
| **Framebuffer ~436 KB** | `M5.begin()` takes 446,104 bytes of PSRAM; 438,048 is the 468x468x2 buffer. 7.9 MB left. |
| **RTC ships correct** | Read the real date and time — no NTP needed for a sane timestamp. |
| Battery, IMU, colour depth | 100% / 4170 mV; `imu_bmi270`; RGB565 |
| **Buttons** | **Left (thumb) = `BtnA`** (G2, KEYA/yellow); **right (forefinger) = `BtnB`** (G1, KEYB/blue). 1:1 with no bounce. |
| **Touch covers the whole panel** | The `x_max = 233` config looked like it would clamp to a quadrant. It does not — taps spanned x 24..452, y 20..462. Single-point, no calibration needed. |
| **Vibration motor works** | `setVibration(200)` for 60 ms is clearly felt. |
| **IMU reads in g, +Z out of the screen** | Face-up: `az = +1.01`, `ax`/`ay` ≈ 0.01-0.05. No axis correction needed. |
| **GoPro BLE control works** | HERO12 Black: pairing, start recording and HiLight tagging all confirmed. The device deliberately cannot *stop* a recording, and reads the camera's own ENCODING status rather than guessing — `REC`/`IDLE` verified tracking the camera on hardware. See `ble.md`. |

**All nine open questions are closed.** The hardware is characterised. What remains unmeasured is
battery runtime — the figures in [`power-management.md`](power-management.md) are arithmetic, not
metered.

Everything not measured is traced to a primary source — the official C152 datasheet
([`docs/`](docs/), rev **2026-08-11**), `boards.txt` and the board variant from
**m5stack:esp32 3.3.8**, and the **M5GFX 0.2.26** / **M5Unified 0.2.19** source that drives this
board. Items marked **UNVERIFIED** are the ones most likely to be wrong.

## Quick start

```bash
arduino-cli config add board_manager.additional_urls \
  https://static-cdn.m5stack.com/resource/arduino/package_m5stack_index.json
arduino-cli core update-index
arduino-cli core install m5stack:esp32
arduino-cli lib install M5Unified          # pulls M5GFX automatically
arduino-cli lib install NimBLE-Arduino     # only needed for launcher/
arduino-cli lib install ArduinoJson        # only needed for launcher/
```

**Run [`validate/`](validate/) first on a new device.** It prints a full hardware readout and is how
every "verified" claim in this repo was established — if your numbers differ from the ones below,
trust yours and tell us.

```bash
arduino-cli compile --fqbn m5stack:esp32:m5stack_stopwatch --build-path .build validate
arduino-cli upload  --fqbn m5stack:esp32:m5stack_stopwatch -p COM5 validate
python tools/capture.py --port COM5 --seconds 20
```

Replace `COM5` with whatever `arduino-cli board list` reports. Use
[`tools/capture.py`](tools/capture.py) rather than `arduino-cli monitor` — see the serial trap
below. Pass `--build-path` to keep a warm build cache: a cold build of `launcher/` takes about
450 s, an incremental one about 40 s.

**FQBN:** `m5stack:esp32:m5stack_stopwatch` (board menu name `M5StopWatch`) — present in core
3.3.8, and **not** in the stock Espressif core.

**Board defaults are all correct** — OPI PSRAM, QIO 80 MHz, 16 MB, CDC-on-boot, hwcdc, and a
`app3M_fat9M_16MB` partition giving 3 MB app + 9.9 MB FATFS. No board-menu changes needed.

**Download mode:** hold the power button ~2 s until the internal green LED lights, then release.
The device enumerates as `VID_303A&PID_1001` (Espressif USB-Serial/JTAG) — on this machine, COM5.

## Five things that will cost you an evening

**Opening the serial port can silently stop the board.** This is the one that cost the most time.
The ESP32-S3 provides its own USB-Serial/JTAG, and on it DTR/RTS are interpreted as *enter the ROM
bootloader* — not as a reset. pyserial asserts both when it opens a port, so **attaching a monitor
is enough to park the device in download mode**, where uploads still succeed and verify, the COM
port stays rock-stable, and the sketch never runs. It looks exactly like broken firmware. Look for
a **flashing green LED**; the only way out is a **short press of the power button** — nothing sent
over USB will do it. `tools/capture.py` clears both lines before opening so it cannot cause this.

**PSRAM must be OPI.** M5GFX compiles the entire StopWatch display and touch setup inside
`#if defined(CONFIG_SPIRAM_MODE_OCT)`. Get it wrong and the board boots, autodetects, logs
`M5StopWatch need OPI-PSRAM enabled`, and shows **nothing** — no crash, just a dark screen.
`boards.txt` even carries a stale `psram_type=qspi` base property, overridden by the (correctly
defaulted) PSRAM menu. In PlatformIO: `board_build.arduino.memory_type = qio_opi`.

**The pin silkscreened `BAT` is actually `5V IN`.** Official erratum on page 2 of the datasheet, on
some batches. It is pin 14 of the rear expansion bus. Connecting a lithium cell there destroys the
board.

**The power button is not a GPIO.** Short press powers on, *double press powers off*, and it is
wired to the M5PM1 rather than the ESP32. Your firmware gets no shutdown notification and cannot
block it. Persist anything you care about to NVS at the moment it changes.

**The screen is a circle, not a square.** M5GFX configures 468x468 with a 6-pixel X offset over a
480x480 memory window; the panel shows 466. Corners of the bounding box do not physically exist.
Lay out radially from **(234, 234)**.

## Corrections to the official docs

| Claim | Reality |
|---|---|
| `lib_deps` should include `M5PM1` and `M5IOE1` | Both classes are **already vendored inside M5Unified** (`src/utility/power/M5PM1_Class.hpp`, `src/utility/M5IOE1_Class.hpp`). Adding the standalone libraries is redundant and invites duplicate symbols. |
| PlatformIO `board = esp32s3box` | Works, but you inherit the ESP32-S3-BOX's `pins_arduino.h`, not the StopWatch variant. The Arduino CLI path with `m5stack:esp32:m5stack_stopwatch` gets the right variant. |
| Pin map lists "PORT_A: G10, G11" | It does not say which is SDA. `pins_arduino.h` says `SCL=10, SDA=11`; M5Unified's own table says `EX SCL=11, EX SDA=10`. **They disagree.** Use `M5.Ex_I2C` and let the library decide. |
| Display is 466x466 | True as shipped glass, but M5GFX drives it as **468x468 with `offset_x = 6`**. Confirm at runtime before hard-coding layout. |
| Board specs list Wi-Fi only | The ESP32-S3 has BLE, and a third-party firmware ships working BLE HID on this device. No Bluetooth Classic — the S3 has no BR/EDR radio. |

## Repo contents

| File | Contents |
|---|---|
| [`CLAUDE.md`](CLAUDE.md) | Condensed entry point — critical facts, traps, open questions |
| [`hardware-specs.md`](hardware-specs.md) | Full specs, complete pin map, I2C map, M5PM1/M5IOE1 rails, EXT bus |
| [`build-setup.md`](build-setup.md) | Arduino CLI/IDE, PlatformIO, ESP-IDF, UIFlow2, download mode, troubleshooting |
| [`display-api.md`](display-api.md) | CO5300 + M5GFX: framebuffer model, round-screen geometry, touch, brightness |
| [`power-management.md`](power-management.md) | M5PM1, battery, charge current, vibration motor, runtime budget |
| [`audio.md`](audio.md) | ES8311 codec, speaker, microphone, I2S routing |
| [`wireless.md`](wireless.md) | Wi-Fi, SoftAP, NTP, and the UTC-in-RTC time model |
| [`ble.md`](ble.md) | BLE in depth: the GoPro control protocol and other target devices |
| [`shot-counter.md`](shot-counter.md) | The goalie shot counter: interaction design, data model, roadmap |
| [`lessons-learned.md`](lessons-learned.md) | Running log of what actually bit us, and why |
| [`references.md`](references.md) | Annotated links: official docs, datasheets, community projects |
| [`launcher/`](launcher/) | **The application** — app shell, shot counter, stopwatch, GoPro, Wi-Fi, settings |
| [`validate/`](validate/) | Hardware validation sketch — **run this first on a new device** |
| [`llm-development.md`](llm-development.md) | **How this repo is built for LLM-assisted firmware work**, and why |
| [`tools/capture.py`](tools/capture.py) | Bounded serial capture that does not trip download mode, and survives a reset |
| [`tools/screenshot.py`](tools/screenshot.py) | Pulls the panel's framebuffer over USB and writes a PNG — real pixels, no camera |
| [`tools/claude_cli_bridge.py`](tools/claude_cli_bridge.py) | Bridges Claude Code CLI permission prompts to the device over BLE |
| [`docs/`](docs/) | Official C152 datasheet PDF |

## The shot counter, in one paragraph

Operated by a coach or parent on the bench, recording **saves and goals for two goalies**. The
operator is watching the game, not the device, so the **two physical buttons plus the vibration
motor do the counting**: left logs a save, right logs a goal, holding either takes one back, and
each event confirms with a distinct haptic pattern so it works without a glance. **Flipping the
device face-down switches to the opposing goalie** — a deliberately eyes-free mode where a
mirror-image buzz tells you which counter is live. That same flip splits **time of possession**
between the teams at no extra cost to the operator. Every shot also fires a **GoPro HiLight**, so
the video becomes navigable shot by shot, and appends a row to a **timestamped session CSV** that
you pull off over Wi-Fi to reconcile the counts against that video. Counters reach NVS on every
single press, because the power button is PMIC-wired and the firmware gets no shutdown warning.
Full design in [`shot-counter.md`](shot-counter.md).

## Known gaps

Stated plainly rather than left for someone to discover:

- **The shot counter has never been used at a rink.** Everything else follows from an assumption
  about how it will be operated under game pressure.
- **Possession measures the flipping, not the play.** It assumes the operator turns the device on
  every change of possession — a continuous job, unlike counting shots. If that proves unsustainable
  while actually watching a game, the input needs to move off orientation.
- **Log export needs infrastructure Wi-Fi.** The `SESSION LOGS` app joins the network in `config.h`
  as a station, so files come off after the game, not at the rink. A SoftAP mode would fix that and
  is not built.
- **Battery runtime is arithmetic, never measured.** The figures in
  [`power-management.md`](power-management.md) are estimates, and less trustworthy now that BLE can
  run continuously for the Claude buddy.
- **The Claude buddy link is unencrypted** and reports `"sec": false` honestly. Transcript snippets
  and tool-call hints cross it in the clear. Fixing it needs per-service security, because NimBLE's
  IO capability is global and changing it would alter pairing for the keyboard and the GoPro.
- **Speaker and microphone are documented but never run.** See [`audio.md`](audio.md).

## License

MIT — see [`LICENSE`](LICENSE).
