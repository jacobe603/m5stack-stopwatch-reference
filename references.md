# References

Annotated. Checked **2026-08-15**.

---

## Official M5Stack — StopWatch (C152)

| Link | What it is | Worth reading? |
|---|---|---|
| <https://docs.m5stack.com/en/core/StopWatch> | Product page: specs, pin map, links, PlatformIO config | **Yes.** The pin map and the PlatformIO block at the bottom are the primary source for most of `hardware-specs.md`. Same content as `docs/StopWatch-C152-datasheet.pdf`. |
| <https://docs.m5stack.com/en/arduino/stopwatch/program> | Arduino quick start | Thin. Confirms the board is called `M5StopWatch` in the board manager and documents download mode. No FQBN, no board settings. |
| <https://docs.m5stack.com/en/arduino/stopwatch/button> | Button example | Small but concrete. |
| <https://docs.m5stack.com/en/arduino/stopwatch/rtc> | RTC example | Small but concrete. |
| <https://docs.m5stack.com/en/guide/display_device/stopwatch/usage> | Factory firmware user guide | Useful as **UX prior art**: hold A+B for the menu, swipe to switch apps, swipe down from the top edge for battery. Tells you what gestures users of this device will already expect. |
| <https://docs.m5stack.com/en/guide/restore_factory/stopwatch> | Restoring factory firmware | Read before you overwrite anything. Restoration is via M5Burner. |
| <https://docs.m5stack.com/en/uiflow2/stopwatch/program> | UIFlow2 quick start | Only if you want the MicroPython path. |
| <https://shop.m5stack.com/products/m5stack-stopwatch-dev-kit-esp32-s3> | Store page | Marketing specs; occasionally has details the docs miss. |

## Official M5Stack — code

| Link | What it is | Worth reading? |
|---|---|---|
| <https://github.com/m5stack/M5StopWatch-UserDemo> | **Factory firmware source.** ESP-IDF v5.5.4, `fetch_repos.py` + `idf.py build`. | **Yes, as ground truth.** When you need to know how M5 themselves drive a peripheral, this is the answer. Not a good base for an Arduino project. |
| <https://github.com/m5stack/M5Unified> | The library you will actually use | The StopWatch cases in `src/M5Unified.cpp` and `src/utility/Power_Class.cpp` are more accurate than any doc page. |
| <https://github.com/m5stack/M5GFX> | Display library | `src/M5GFX.cpp` autodetect block for `board_M5StopWatch` contains the whole panel/touch/bus configuration. |
| <https://github.com/m5stack/M5PM1> | Standalone PMIC library | Only if you need PMIC registers M5Unified does not expose. **Already vendored inside M5Unified** — do not add it to `lib_deps` alongside. |
| <https://github.com/m5stack/M5IOE1> | Standalone IO expander library | Same caveat. |
| <https://github.com/m5stack/M5_Hardware> | Mechanical/structure files | For enclosures, mounts, straps. Relevant if the counter gets strapped to a net or a goalie's arm. |

## Community

| Link | What it is | Worth reading? |
|---|---|---|
| <https://github.com/xuruiray/Stopwatch-Micro> | Third-party firmware: LVGL UI + BLE HID, ESP-IDF v5.5.4 | **Yes.** Proof that BLE HID works on this device, plus a clean `main/hal/` layout. Its README claims a joystick and arc slider — those are its own UI widgets and the Codex Micro peripheral set, **not** StopWatch hardware. Do not take its hardware list at face value. |
| <https://openelab.io/blogs/learn/m5stack-stopwatch-guide-features-specs-use-cases-and-getting-started> | Third-party review/guide | Overview only. |

## Datasheets

| Component | Where |
|---|---|
| ESP32-S3 | <https://www.espressif.com/en/support/documents/technical-documents> |
| CO5300 (display driver) | No public datasheet found. `Panel_CO5300` in M5GFX/LovyanGFX is the practical reference. Also used by the LilyGO T-Watch-Ultra. |
| CST820B (touch) | Hynitron. Driven by LovyanGFX's `Touch_CST816S`. |
| BMI270 (IMU) | <https://www.bosch-sensortec.com/products/motion-sensors/imus/bmi270/> |
| RX8130CE (RTC) | Epson. Linked from the M5 product page. |
| ES8311 (audio codec) | Everest Semiconductor. Linked from the M5 product page. |
| AW8737A (speaker amp) | Awinic. |
| M5PM1 / M5IOE1 | M5Stack in-house. Documented only via <https://docs.m5stack.com> "StopWatch M5PM1 & M5IOE1 Power Management" and the libraries above. |

## Local files

| File | Note |
|---|---|
| `docs/StopWatch-C152-datasheet.pdf` | Official product page saved as PDF, **rev 2026-08-11**. 12 pages; pages 8-10 carry the pin map, EXT bus, M5PM1 and M5IOE1 tables. |
| `info.txt` | The original link list this repo started from. Superseded by this file. |

## Installed toolchain paths on this machine

| Thing | Path |
|---|---|
| Arduino data dir | `C:\Users\jacob\AppData\Local\Arduino15` |
| m5stack:esp32 core 3.3.8 | `...\Arduino15\packages\m5stack\hardware\esp32\3.3.8` |
| `boards.txt` StopWatch block | line ~7992 of that core's `boards.txt` |
| Variant header | `...\3.3.8\variants\m5stack_stopwatch\pins_arduino.h` |
| Board manager URL | `https://static-cdn.m5stack.com/resource/arduino/package_m5stack_index.json` |

## Sibling project

`C:\Apps\m5stack\paperS3` — same documentation conventions, for the M5PaperS3. Its
`build-setup.md` troubleshooting section covers USB CDC and `esptool` quirks that apply to any
ESP32-S3 M5 board, this one included.
