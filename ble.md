# Bluetooth Low Energy

The ESP32-S3 has **BLE 5 and no Bluetooth Classic**. Confirmed from the silicon itself:

```
Features: Wi-Fi, BT 5 (LE), Dual Core + LP Core, 240MHz, Embedded PSRAM 8MB
```

M5Stack's spec page lists only "2.4GHz Wi-Fi" and never mentions Bluetooth at all. That is an
omission in their documentation. There is no BR/EDR radio, so **A2DP, SPP and Bluetooth Classic
HID are permanently unavailable** — no library will fix that.

**Stack: NimBLE-Arduino 2.5.1.** Roughly half the flash and RAM of Bluedroid, which matters here:
the launcher is 43% of the 3 MB app partition with Wi-Fi and BLE both linked in.

> **NimBLE 2.x is not API-compatible with 1.x.** Most tutorials online are 1.x. In 2.x, scan
> callbacks are `NimBLEScanCallbacks` with `onResult(const NimBLEAdvertisedDevice*)`, results come
> from `getResults(durationMs, false)`, and `onDisconnect` takes a reason code. Check signatures
> against the installed headers rather than trusting a blog post.

---

## GoPro — the reason this exists

> **VERIFIED ON HARDWARE 2026-08-15** against a HERO12 Black. Record start/stop both worked, and
> pressing HiLight made the camera display "HiLight" on its own screen mid-recording. That
> on-camera indicator is the camera acknowledging the command, which is the proof that matters —
> the unencrypted failure mode produces no camera-side reaction at all.

**Goal: mark the moment.** Press a button, and the current instant is tagged in the recording. For
hockey that turns every shot the goalie faces into a navigable marker instead of something you
scrub for afterwards.

Implemented in `launcher/gopro.cpp` (transport) and `launcher/app_gopro.cpp` (UI).

### The trap that costs an evening

> **The GoPro accepts an unencrypted connection, lets you discover services, lets you write to the
> command characteristic — and silently ignores every command.** The write returns success. Nothing
> happens.

The camera requires a **bonded, encrypted** link. NimBLE must be told to bond *before* connecting,
and `secureConnection()` called *after*:

```cpp
NimBLEDevice::setSecurityAuth(true, false, true);            // bonding, no MITM, secure connections
NimBLEDevice::setSecurityIOCap(BLE_HS_IO_NO_INPUT_OUTPUT);   // "just works" pairing
// ...
client->connect(device);
client->secureConnection();      // <-- skip this and commands are ignored
```

This is exactly what stalled another ESP32-S3 user in
[gopro/OpenGoPro discussion #894](https://github.com/gopro/OpenGoPro/discussions/894): *"The trick
was that I needed to use BLE security during my connection to the GoPro."* Their commands worked
fine from Windows and from LightBlue on iPhone, which is what makes it so confusing — the protocol
is right, the link is wrong.

### Pairing mode

The camera only accepts a **new** pairing while its pairing screen is open:

> **HERO12:** Preferences -> Connections -> Connect Device -> GoPro Quik App

Once bonded, NimBLE stores the bond in NVS and reconnects without the camera being in pairing mode
again. If pairing gets into a bad state, `forgetBonds()` (hold `BtnB` in the GoPro app) clears the
device side; you may also need to clear the camera's paired-device list.

### UUIDs

Taken from GoPro's own SDK
(`demos/python/sdk_wireless_camera_control/open_gopro/models/constants/uuids.py`), not from a blog:

| Name | UUID |
|---|---|
| Control and Query **service** | `0000fea6-0000-1000-8000-00805f9b34fb` |
| Command | `b5f90072-aa8d-11e3-9046-0002a5d5c51b` |
| Command Response | `b5f90073-aa8d-11e3-9046-0002a5d5c51b` |
| Settings | `b5f90074-aa8d-11e3-9046-0002a5d5c51b` |
| Settings Response | `b5f90075-aa8d-11e3-9046-0002a5d5c51b` |
| Query | `b5f90076-aa8d-11e3-9046-0002a5d5c51b` |
| Query Response | `b5f90077-aa8d-11e3-9046-0002a5d5c51b` |

All GoPro characteristics follow `b5f9{XXXX}-aa8d-11e3-9046-0002a5d5c51b`.

### Command format (TLV)

```
[payload length][command id][param length][param bytes...]
```

Command IDs from `.../models/constants/constants.py`:

| Command | ID | Bytes to write to the Command characteristic |
|---|---|---|
| **Tag HiLight** | `0x18` | `01 18` |
| Set Shutter ON (record) | `0x01` | `03 01 01 01` |
| Set Shutter OFF (stop) | `0x01` | `03 01 01 00` |
| Sleep | `0x05` | `01 05` |
| Get Hardware Info | `0x3C` | `01 3C` |
| Load Preset | `0x40` | — |
| Reboot | `0x11` | `01 11` |

Responses arrive as notifications on the Command Response characteristic, also TLV:
`[len][command id][status]`, where **status 0 means success**. Subscribe to it — a non-zero status
is the only way to learn that a well-formed command was rejected.

### Keep-alive

The camera drops an idle BLE link. The documented keep-alive is a **write of setting 91 (`LED`)
with value 66** to the *Settings* characteristic:

```
03 5B 01 42        // every ~3 seconds
```

It looks like an LED change and is not — Open GoPro's own `KeepAlive` operation is literally
`executeSetting(SettingId.LED, 66)`. Do not try to interpret it.

### Discovery

GoPro advertises the `FEA6` service UUID. `gopro.cpp` matches on that **or** a name beginning with
`GoPro`, because some models put the service UUID only in the scan response.

### Blocking

`getResults()` blocks for the whole scan duration. On this device that would freeze the haptics and
the screen, so the scan/connect/bond/discover sequence runs in its own FreeRTOS task and the UI
polls a state variable. Any BLE work with a multi-second worst case needs the same treatment.

---

## The other devices

Honest assessment of each, since only the GoPro case has a clear payoff.

### Windows 11 laptop — easy and genuinely useful

Windows has good BLE **HID** support. The StopWatch can advertise as a BLE keyboard and type into
whatever has focus. That makes it a two-button macro pad: a clicker for presentations, a hotkey for
OBS scene switching or clip-marking, a shutter trigger.

`Stopwatch-Micro` already proves BLE HID works on this exact hardware. NimBLE-Arduino ships HID
support (`NimBLEHIDDevice`, and the `HIDKeyboardTypes.h` header is already in the library).

**Best pairing with this project:** if you record hockey to a laptop rather than a GoPro, a HiLight
becomes a keystroke that marks the clip in your recording software.

### Android phone — useful, more work

Two routes:

- **BLE HID.** Android accepts BLE keyboards. Same code as the Windows case, zero app development.
  A keypress can trigger the camera shutter in most camera apps (volume-key mapping).
- **Custom GATT service.** The StopWatch advertises shot counts; a phone app reads them live. Full
  flexibility, but you have to write the Android app.

For live shot data on a phone, HID is a dead end and GATT is the real answer — which means an app,
which is a bigger project than the counter itself.

### Garmin Fenix 7 — possible, awkward

The Fenix will **not** connect to arbitrary BLE peripherals on its own. The supported path is a
**Connect IQ** app or data field using the `Toybox.BluetoothLowEnergy` API, which can act as a
central and talk to a custom GATT service.

So: the StopWatch would be a **peripheral** exposing shot counts, and you would write a Connect IQ
watch app in Monkey C to display them. That is a real, documented capability — and a second
codebase in a language used nowhere else in this project.

Worth it only if reading counts on the wrist is a genuine requirement. Glancing at the StopWatch is
cheaper.

### Summary

| Device | Role for StopWatch | Effort | Payoff |
|---|---|---|---|
| **GoPro HERO12** | central -> camera | **done** | **High — HiLight tagging is the whole point** |
| Windows 11 | peripheral (BLE HID) | Low | Medium — keystroke marks clips, macro pad |
| Android | peripheral (HID or GATT) | Low / High | Low / Medium |
| Garmin Fenix 7 | peripheral (GATT) + Connect IQ app | High | Low |

---

## Coexistence with Wi-Fi

Both share the single 2.4 GHz radio and time-slice it. It works, but throughput and power suffer on
both sides. In this project they never need to be simultaneous: Wi-Fi is used once to set the
clock, BLE is used during a session.

The GoPro app calls `gopro::end()` on exit **only if it never connected** — a live link is kept so
the shot counter can tag through it. That is a deliberate exception to the "radio down when
leaving" rule, and it is the one place battery is traded for function.

---

## HiLight on every shot — wired in

The shot counter now tags the moment on **every** save and goal:

```cpp
save();                                    // count persisted FIRST
if (gopro::isReady()) gopro::hilight();    // then best-effort tag
```

**Ordering is deliberate.** The count reaches NVS before the tag is attempted, so a blocked write,
a sleeping camera or a dropped link can never cost a count. BLE is best-effort; the number on
screen is not.

### Link management

`gopro::service()` runs in the **launcher** loop, not inside an app, so the link survives switching
apps and the shot counter never touches BLE plumbing. It does two jobs:

- **Keep-alive** every 3 s while connected.
- **Auto-reconnect** every 20 s when the link is down — but only after a link has succeeded once,
  and never after an explicit disconnect (otherwise the disconnect button would appear broken).

Reconnects skip the scan entirely by remembering the camera's address: a direct connect is a second
or two instead of eight, and does not spend battery listening on all three advertising channels.
It falls back to a full scan if the direct attempt fails.

### Losing the link is a haptic event

When an established link drops, the launcher fires **`BUZZ_ALERT`** — three insistent pulses, unlike
any other pattern in the vocabulary. This exists because the failure is otherwise invisible:
tagging silently stops, counting carries on as normal, and you would discover the gap only when
reviewing the video.

The shot counter also shows a small link indicator under the clock: **`GP`** in green when linked,
amber **`GP..`** while auto-reconnect is retrying. It only appears once a camera has been paired, so
a session without a camera stays uncluttered.

### Verified

Pairing, bonding, record start/stop, HiLight and keep-alive all confirmed on a HERO12 Black. The
camera shows "HiLight" on screen for each tag, so the operator gets independent confirmation from
the camera as well as the haptic from the StopWatch.

### Still open

- **Tag volume.** Every shot means a busy game could produce 200+ HiLights in one file. If that
  proves unwieldy in Quik, the fallback is goals-always plus a save-tagging toggle in Settings.
- **Camera sleep.** Auto-reconnect handles it, but the camera also has to be recording for a tag to
  land. A HiLight sent while idle is accepted and goes nowhere.
