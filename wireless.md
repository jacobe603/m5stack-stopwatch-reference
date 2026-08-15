# Wireless — Wi-Fi, BLE, and network time

**Status: partially verified.** The radio capabilities below are confirmed from the silicon
(`esptool` readout on the real device). The application patterns are written but not yet run.

---

## What the radio actually is

`esptool` reports, from the device itself:

```
Features: Wi-Fi, BT 5 (LE), Dual Core + LP Core, 240MHz, Embedded PSRAM 8MB
```

| Capability | Available? |
|---|---|
| Wi-Fi 802.11 b/g/n, **2.4 GHz only** | Yes |
| Wi-Fi station (client) | Yes |
| Wi-Fi SoftAP | Yes — the factory firmware uses this for badge upload at `192.168.4.1` |
| **Bluetooth Low Energy (BLE 5)** | **Yes** |
| **Bluetooth Classic / BR-EDR / A2DP / SPP** | **No** — the ESP32-S3 has no Classic radio at all |

The M5Stack spec page lists **only "2.4GHz Wi-Fi"** and never mentions Bluetooth. That is an
omission in their documentation, not a limitation of the hardware: BLE is present and works. A
third-party firmware (`xuruiray/Stopwatch-Micro`) ships a working **BLE HID** build on this exact
board.

### The 5 GHz trap

There is no 5 GHz radio. A 5 GHz-only SSID will never appear in a scan and will never connect, no
matter how correct the password is. On a modern router that broadcasts both bands under one name
this usually just works, but on a split-SSID setup you must target the 2.4 GHz name explicitly.

---

## Network time — the design used in this repo

`launcher/app_wifi.cpp` syncs the RTC from **NIST**. The architectural decision worth understanding:

> **The RTC stores UTC. Local time is derived at display time from a POSIX TZ rule.**

Why this rather than storing local time directly:

- The ESP32 has **no timezone database**, but it does understand **POSIX TZ rules**, which encode
  the daylight-saving transitions themselves (`CST6CDT,M3.2.0,M11.1.0` = "central, DST from the
  2nd Sunday in March to the 1st Sunday in November").
- So DST is handled **correctly year-round with no re-sync and nothing to go stale**.
- If the RTC held local time instead, every DST transition would silently put the clock an hour out
  until someone noticed and re-synced.

Anything that persists a timestamp should persist **UTC** and convert for display.

### The flow

```cpp
// At boot, in launcher.ino:
M5.Rtc.setSystemTimeFromRtc();      // RTC (UTC) -> system clock

// In the Wi-Fi app, on demand:
WiFi.mode(WIFI_STA);
WiFi.begin(WIFI_SSID, WIFI_PASS);
// ...once connected:
configTzTime(TZ_POSIX, "time.nist.gov", "pool.ntp.org");   // TZ rule + SNTP in one call
// ...once time(nullptr) > 1600000000, SNTP has answered:
time_t now = time(nullptr);
struct tm utc; gmtime_r(&now, &utc);
M5.Rtc.setDateTime(&utc);           // write UTC back to the RTC
WiFi.mode(WIFI_OFF);                // radio down immediately
```

`configTzTime()` installs the timezone rule and starts SNTP in one call — this is the function to
use, not `configTime()`, which takes fixed offsets and cannot express DST.

### Detecting a successful sync

There is no clean "SNTP done" callback in the Arduino layer. The idiom is to poll `time(nullptr)`
and wait for it to exceed a sentinel well past the epoch default:

```cpp
if (time(nullptr) > 1600000000) { /* synced (that is Sept 2020) */ }
```

### About time.nist.gov

NIST asks clients to use the round-robin name `time.nist.gov` rather than a specific host, and to
poll **no more than once every 4 seconds** per address. This app syncs on an explicit button press
and then shuts the radio off, so it is well inside any reasonable use.

The RX8130CE keeps time through a full power cut (the PaperS3 lesson: RTCs survive; `RTC_DATA_ATTR`
does not), so this is a rare operation, not a per-boot one.

---

## Power — the reason Wi-Fi is off by default

The radio is the largest current draw available on this board, against a **450 mAh** battery.
Rough figures, **not metered on this device**:

| State | Approximate draw |
|---|---|
| Wi-Fi off | 0 |
| Wi-Fi connected, idle | +80-120 mA |
| Wi-Fi transmitting | +150-250 mA peaks |

A shot counter session is 60-90 minutes. Leaving the radio up for it would be a large fraction of
the budget for no benefit. Hence the rule used throughout this repo:

**Wi-Fi comes up on an explicit user action, does one job, and goes straight back down.**
`app_wifi.cpp` calls `WiFi.mode(WIFI_OFF)` immediately after a successful sync, on failure, and in
`onExit()`.

Also note `WiFi.persistent(false)` — without it, the ESP32 writes credentials to NVS on every
`begin()`, which is pointless flash wear when the credentials are compiled in.

---

## Bluetooth Low Energy — not yet built

BLE is available and proven on this hardware. It is **not implemented in this repo yet**; this
section is the groundwork.

### Which stack

| Option | Notes |
|---|---|
| **NimBLE-Arduino** | Recommended. Roughly **half the flash and RAM** of Bluedroid. The standard choice on ESP32 now. |
| Bluedroid (`BLEDevice.h`, bundled with the core) | Works, no extra install, but heavy. The launcher is already 36% of the app partition with Wi-Fi alone. |

### Plausible uses here, in order of usefulness

1. **BLE HID keyboard/media control.** Proven on this device by `Stopwatch-Micro`. The StopWatch
   becomes a two-button remote — a presenter clicker, a shutter release, a scoreboard trigger.
2. **Custom GATT service to export session data.** A phone app reads shot counts live. More
   flexible than Wi-Fi export and much cheaper on power than bringing up a full IP stack.
3. **BLE beacon / proximity.** Low value here.

### The argument against BLE for the shot counter specifically

It converts a self-contained device into a two-device system that must be paired before a practice
starts. When the pairing fails in a cold rink with gloves on, you have no counter. **Wi-Fi export
after the session, or simply reading the number off the screen, has no live dependency.**

BLE is worth building as its own app — because the device has the capability and this repo aims to
cover everything built in — not as a dependency of the counter.

### Coexistence

Wi-Fi and BLE share the single 2.4 GHz radio and time-slice it. Running both at once works but
costs throughput and power on both. For this project they should never need to be simultaneous.

---

## Wi-Fi SoftAP — the export path, not yet built

The factory firmware demonstrates the pattern: the device raises an AP named `M5StopWatch-xxxx`,
the user joins it from a phone, and a page at `192.168.4.1` handles the transfer (badge images, in
the factory case).

The same shape is the natural Phase 4 export for session data — serve a CSV from the device with no
router, no internet, and no app to install. `WebServer` from the ESP32 core is sufficient; nothing
extra needs installing.

Note that an AP is **not** cheaper than station mode. It is the right choice because it needs no
infrastructure at a rink, not because it saves power.

---

## Credentials

`launcher/config.h` holds SSID, password and TZ rule. It is **gitignored** and must never be
committed. `launcher/config.h.example` is the template, and carries a table of POSIX TZ strings for
common zones.

The sketch **compiles without `config.h`** — the guard is `#if __has_include("config.h")` plus
fallback `#define`s — so a fresh clone builds and runs, and the Wi-Fi app simply reports
`NO CONFIG`. Nothing else in the launcher depends on the network.
