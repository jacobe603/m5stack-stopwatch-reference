# Build Setup — M5Stack StopWatch

Four supported paths. **Arduino + M5Unified is the recommended one for this project** — the
StopWatch is fully supported in M5Unified/M5GFX, which means display, touch, buttons, IMU, RTC,
audio, battery and the vibration motor all work through one API.

---

## Current state of this machine (checked 2026-08-15)

| Tool | Status |
|---|---|
| `arduino-cli` | **1.5.2-rc.1**, installed at `C:\Program Files\Arduino CLI\arduino-cli.exe` — **not on PATH** |
| m5stack:esp32 core | **3.3.8** (latest) at `C:\Users\jacob\AppData\Local\Arduino15\packages\m5stack\hardware\esp32\3.3.8` |
| M5Stack board manager URL | already in `C:\Users\jacob\AppData\Local\Arduino15\arduino-cli.yaml` |
| M5Unified / M5GFX | **0.2.19 / 0.2.26 installed** (both latest) |
| NimBLE-Arduino | **2.5.1** — BLE for the GoPro central, HID keyboard and Claude buddy |
| ArduinoJson | **7.4.3** — parses the Claude desktop protocol |
| pyserial / bleak | for `tools/capture.py` and `tools/claude_cli_bridge.py` |
| Sketchbook | `C:\Users\jacob\OneDrive\Documents\Arduino` (note: **OneDrive**, not plain `Documents`) |
| PlatformIO | not installed |
| ESP-IDF | not installed |
| Python | 3.13.5 |

Everything needed is present from the PaperS3 work. The only snag is that `arduino-cli.exe` is not
on PATH, so prefix a session with:

```powershell
$env:PATH = "C:\Program Files\Arduino CLI;$env:PATH"
```

or add it permanently via System Properties -> Environment Variables.

Both sketches compile clean against this toolchain:

| Sketch | Size | Of 3 MB app partition |
|---|---|---|
| `validate/` | 556,447 bytes | 17% |
| `launcher/` | 1,385,907 bytes | 44% (Wi-Fi + BLE + JSON linked in) |

---

## Path 1 — Arduino CLI (recommended)

### Install

Get `arduino-cli` from <https://arduino.github.io/arduino-cli/latest/installation/> and put it on
PATH (scoop, winget, or just drop the exe in a folder you add to PATH).

```bash
arduino-cli config add board_manager.additional_urls \
  https://static-cdn.m5stack.com/resource/arduino/package_m5stack_index.json
arduino-cli core update-index
arduino-cli core install m5stack:esp32      # already at 3.3.8 here
arduino-cli lib install M5Unified           # pulls M5GFX automatically
arduino-cli lib install NimBLE-Arduino      # GoPro, HID keyboard, Claude buddy
arduino-cli lib install ArduinoJson         # Claude desktop protocol
```

`validate/` needs only M5Unified. `launcher/` needs all three.

`M5Unified` bundles `M5PM1_Class` and `M5IOE1_Class` (`src/utility/power/M5PM1_Class.hpp`,
`src/utility/M5IOE1_Class.hpp`). **You do not need the standalone `M5PM1` / `M5IOE1` Arduino
libraries** that the official docs list — those are only for driving the chips directly, outside
M5Unified.

### Build and flash

```bash
arduino-cli compile --fqbn m5stack:esp32:m5stack_stopwatch validate
arduino-cli upload  --fqbn m5stack:esp32:m5stack_stopwatch -p COM6 validate
arduino-cli monitor -p COM6 -c baudrate=115200
```

Replace `COM6` with whatever the board enumerates as — find it with `arduino-cli board list`.

### Board options

The defaults are correct. `arduino-cli` takes the **first** entry of each board menu, which gives:

| Menu | Default | Right? |
|---|---|---|
| PSRAM | **OPI PSRAM** | Yes — mandatory, see below |
| FlashMode | QIO 80MHz | Yes |
| FlashSize | 16MB | Yes |
| USB CDC On Boot | enabled (`cdc_on_boot=1`) | Yes |
| USB Mode | Hardware CDC and JTAG (`usb_mode=1`) | Yes |
| Partition Scheme | **`app3M_fat9M_16MB`** | 3 MB app / 9.9 MB FATFS. Already the right choice; see below. |

To be explicit (or to fix a wrong IDE setting), spell it out:

```bash
arduino-cli compile \
  --fqbn "m5stack:esp32:m5stack_stopwatch:PSRAM=opi,FlashMode=qio,FlashSize=16M" \
  validate
```

### The one setting you must not get wrong

**PSRAM must be OPI.** M5GFX compiles the entire StopWatch panel + touch setup inside
`#if defined(CONFIG_SPIRAM_MODE_OCT)`. With PSRAM off or set to QSPI you get a silent failure —
board autodetects, logs `M5StopWatch need OPI-PSRAM enabled`, and the screen stays dark. In Arduino
IDE this is **Tools -> PSRAM -> "OPI PSRAM"**.

Note that `boards.txt` carries `m5stack_stopwatch.build.psram_type=qspi` as a base property. It is
overridden by the menu, but it means a config that omits the PSRAM menu entirely (some
`arduino-cli` invocations, some IDE upgrade paths) can silently land on QSPI. If the display is
dark, check this first.

### Partition scheme

**The default is already good, and it is not what `boards.txt` first suggests.** The base property
reads `m5stack_stopwatch.build.partitions=default` and `upload.maximum_size=1310720`, but the
`PartitionScheme` menu lists **`app3M_fat9M_16MB` first**, so that is what actually gets used —
confirmed by `arduino-cli board details` (checkmark) and by a real compile reporting
`Maximum is 3145728 bytes`.

So out of the box you get **3 MB app + 9.9 MB FATFS**, not the 1.2 MB the base property implies.
That is plenty for a UI with fonts and sound, and it leaves a large FATFS volume for session logs.

Useful alternatives (from `boards.txt` 3.3.8):

| Value | Label |
|---|---|
| `app3M_fat9M_16MB` | 16M Flash (3MB APP/9.9MB FATFS) — **default** |
| `fatflash` | 16M Flash (2MB APP/12.5MB FATFS) |
| `huge_app` | Huge APP (3MB No OTA/1MB SPIFFS) |
| `min_spiffs` | Minimal SPIFFS (1.9MB APP with OTA/190KB SPIFFS) |
| `default` | Default 4MB with spiffs (1.2MB APP/1.5MB SPIFFS) |

Run `arduino-cli board details --fqbn m5stack:esp32:m5stack_stopwatch` for the full list.

**Changing partition scheme wipes the filesystem.** Pick one before you start storing session data,
not after.

---

## Path 2 — PlatformIO

The official docs give this config **verbatim** (datasheet page 12). Note it does *not* use an
M5-specific board — it borrows `esp32s3box` and fixes up the memory settings by hand:

```ini
[env:m5stack-stopwatch]
platform = espressif32 @ 6.12.0
board = esp32s3box
framework = arduino
board_build.partitions = default_16MB.csv
board_upload.flash_size = 16MB
board_upload.maximum_size = 16777216
board_build.arduino.memory_type = qio_opi
monitor_speed = 115200
build_flags =
   -DESP32S3
   -DBOARD_HAS_PSRAM
   -DCORE_DEBUG_LEVEL=5
   -DARDUINO_USB_CDC_ON_BOOT=1
   -DARDUINO_USB_MODE=1
lib_deps =
   M5Unified = https://github.com/m5stack/M5Unified
   M5GFX = https://github.com/m5stack/M5GFX
   M5PM1 = https://github.com/m5stack/M5PM1
   M5IOE1 = https://github.com/m5stack/M5IOE1
```

Comments on it:

- `board_build.arduino.memory_type = qio_opi` is the PlatformIO spelling of the OPI PSRAM
  requirement. Same trap as above.
- `platform = espressif32 @ 6.12.0` pins an Arduino-ESP32 2.x-era platform. If you want the
  3.x core (which is what `m5stack:esp32 3.3.8` is), use `pioarduino` instead of the stock
  `espressif32` platform. **UNVERIFIED** which one M5 actually tested against.
- The `M5PM1` / `M5IOE1` entries are redundant when you use M5Unified (they are already vendored
  inside it) and can cause duplicate-symbol grief. Drop them unless you need the chips directly.
- `board = esp32s3box` means `pins_arduino.h` will be the ESP32-S3-BOX's, not the StopWatch's.
  Any code that relies on the `SDA`/`SCL`/`G39`-style constants from the M5 variant will not
  compile or will silently get wrong pins. Use `M5.In_I2C` / `M5.Ex_I2C` and literal GPIO numbers.

Given all of that, the Arduino CLI path is cleaner for this project.

---

## Path 3 — ESP-IDF

Both known StopWatch firmwares use **ESP-IDF v5.5.4**:

- `m5stack/M5StopWatch-UserDemo` — the factory firmware
- `xuruiray/Stopwatch-Micro` — a third-party LVGL + BLE HID firmware

Both use the same M5 template layout:

```bash
python3 ./fetch_repos.py          # pulls pinned deps listed in repos.json
idf.py build
idf.py -p COM6 flash monitor
```

Worth reading `M5StopWatch-UserDemo/main/` when you need to know how M5 themselves drive a
peripheral — it is the ground truth for the factory behaviour. Not worth adopting as the build
system for this project unless you specifically want LVGL.

---

## Path 4 — UIFlow2 / MicroPython

Supported. Flash the UIFlow2 firmware with **M5Burner**, then program in blocks or MicroPython at
<https://uiflow2.m5stack.com>. Good for a quick sanity check that the hardware works before you
have a toolchain; not the path for this project.

---

## Entering download mode

**Connect USB-C, press and hold the power button for about 2 seconds until the internal green LED
lights up, then release.** The device is now waiting for a flash.

This is the officially documented procedure for this board (datasheet page 5) — unlike the PaperS3,
where manually forcing download mode causes problems. `arduino-cli upload` will normally reset the
board into download mode by itself over USB-Serial/JTAG; use the manual method when it does not.

## Power on / off

| Action | Gesture |
|---|---|
| Power on / reset | Short press the power button once |
| Power off | **Press the power button twice quickly** |

The power button is wired to the M5PM1, not to the ESP32. Your firmware cannot read it, block it,
or run a shutdown handler. Persist state to NVS as it changes, not at exit.

---

## Serial

USB CDC on boot is enabled by default (`ARDUINO_USB_CDC_ON_BOOT=1`, `ARDUINO_USB_MODE=1`), so
`Serial` is the native USB-Serial/JTAG device — no UART bridge chip. Two consequences:

- The COM port disappears and reappears across a reset. Monitors that hold the handle will drop.
- Give USB CDC ~2 s to enumerate after boot before your first `Serial.println`, or you lose it.
  `validate/validate.ino` does this.

The rear-bus UART0 (G43/G44) is an alternative, but it is behind the MUX (M5IOE1 IO1) and shares
pins with USB D+/D-. Default MUX state is UART.

**Avoid `Serial.setTxTimeoutMs(0)`** — it makes HWCDC discard data instead of blocking, which loses
output silently. (Learned the hard way on the PaperS3; same USB stack.)

---

## Troubleshooting

| Symptom | Likely cause |
|---|---|
| **Upload succeeds and verifies, but serial is completely silent** | **The board is in ROM download mode — look for a flashing green LED.** Uploads work fine there, so success proves nothing. Nothing over USB gets it out; **short-press the power button**. See `lessons-learned.md`. |
| Attaching a serial monitor seems to *cause* the silence | pyserial (and `arduino-cli monitor`) assert DTR/RTS on open, which on this board's native USB-Serial/JTAG requests the ROM bootloader. Clear `dtr`/`rts` before `open()` — `tools/capture.py` does. |
| Sketch runs, screen stays dark | **PSRAM not set to OPI.** Check the build log for `M5StopWatch need OPI-PSRAM enabled`. |
| `M5.getBoard()` returns something other than 30 | Autodetect failed — usually an I2C problem on G47/G48, or a library too old. |
| No touch, display fine | Same OPI issue (touch is inside the same `#if` block), or touch reset via M5IOE1 IO4 did not run. |
| No COM port at all | Not in download mode. Hold power ~2 s for the green LED. |
| Port present, no serial output | Waiting less than ~2 s after boot before printing; or a monitor attached before enumeration. |
| Grove sensor on PORT.A dead | 5 V rail is off — `M5.Power.setExtOutput(true)`. Then try swapping SDA/SCL (see the conflict in `hardware-specs.md`). |
| Duplicate symbols / odd link errors in PlatformIO | `M5PM1` / `M5IOE1` listed in `lib_deps` alongside M5Unified. Remove them. |
| Sketch too big | `default` partition = 1.31 MB app. Switch partition scheme; you have 16 MB. |

## Factory firmware

The factory demo is recoverable — **M5Burner** carries the StopWatch firmware, and the source is at
<https://github.com/m5stack/M5StopWatch-UserDemo>. There is no need to back up flash before you
start experimenting.
