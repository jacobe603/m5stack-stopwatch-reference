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

> **VERIFIED ON HARDWARE 2026-08-15** against a HERO11 Black. Record start/stop both worked, and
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

> **HERO11:** Preferences -> Connections -> Connect Device -> GoPro Quik App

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

> **`gopro.cpp` deliberately does not implement Set Shutter OFF.** The bytes are listed here for
> completeness; the firmware has no constant for them. The device is worn on the wrist of someone
> being shot at, and a mis-tap that stops the camera costs the rest of the period. Set Shutter is
> explicit on/off rather than a toggle, so a build that only ever sends `03 01 01 01` cannot stop a
> recording no matter how wrong it is about the camera's state. Stopping is done on the camera.

Responses arrive as notifications on the Command Response characteristic, also TLV:
`[len][command id][status]`, where **status 0 means success**. Subscribe to it — a non-zero status
is the only way to learn that a well-formed command was rejected.

#### That notification is the only confirmation a HiLight was taken

`writeValue()` returning true means the BLE stack got an ATT acknowledgement. It says nothing about
the camera, which is the whole point of the "proves nothing" table in `lessons-learned.md`. So the
device does not confirm a tag when it sends one - `gopro::hilight()` sets `ACK_PENDING`, and the
buzz, the rim flash and the `TAGS n` counter all wait for the camera's `[len][18][status]` reply:

| Result | Meaning | Feedback |
|---|---|---|
| `ACK_OK` | camera accepted the tag | `BUZZ_TICK` + cyan flash, `TAGS` increments |
| `ACK_REJECTED` | camera answered non-zero | `BUZZ_ALERT` + red flash, status byte shown |
| `ACK_TIMEOUT` | no answer within 2 s, or the link dropped | `BUZZ_ALERT` + red flash |

The round trip is tens of milliseconds, so waiting costs nothing perceptible and buys the
difference between "we sent something" and "the camera took it".

**Confirmation is counted, not state-edged.** Two quick taps run `PENDING -> OK -> PENDING -> OK`,
and a poll that lands mid-sequence can miss an entire transition - two tags, one buzz. The UI
watches `hilightsConfirmed()` increase instead, which cannot lose one.

`TAGS n` on the GoPro screen is the count the **camera** confirmed since the app started - it
deliberately survives a reconnect, because a link dropping mid-game must not zero the number. If the footage
afterwards contains fewer HiLights than that, the camera deduped or dropped them and the device is
not the problem - that is the point of showing the number.

### Query: what the camera is actually doing

The device does not guess whether the camera is recording - it asks, once, and is told thereafter.
This matters because the old screen kept a local `g_recording` flag that was never synced with
anything, and a wrong flag plus a toggle is how you stop a recording by accident.

IDs from `.../models/constants/constants.py` (`QueryCmdId`) and `.../constants/statuses.py`
(`StatusId`):

| Name | Value |
|---|---|
| `REG_STATUS_VAL_UPDATE` | `0x53` |
| `UNREG_STATUS_VAL_UPDATE` | `0x73` |
| `STATUS_VAL_PUSH` (async) | `0x93` |
| `StatusId.ENCODING` ("recording right now") | `10` |
| `StatusId.BUSY` | `8` |

Register once, on the **Query** characteristic (`b5f90076`), after the link is secured:

```
02 53 0A        // [len][REG_STATUS_VAL_UPDATE][ENCODING]
```

The camera replies immediately with the current value and then **pushes every change unprompted**,
so there is no polling and no keep-alive cost. Both arrive as notifications on the **Query
Response** characteristic (`b5f90077`):

```
05 53 00 0A 01 01     // reply to the registration: ENCODING = 1
05 93 00 0A 01 00     // later, unsolicited: ENCODING = 0 (stopped)
 ^  ^  ^  ^  ^  ^
 |  |  |  |  |  value
 |  |  |  |  value length
 |  |  |  status id
 |  |  status (0 == ok)
 |  query id
 packet header
```

#### The packet header is not a length byte

Command responses are short enough that treating byte 0 as a plain length works, but the real
framing (OpenGoPro's `Response.accumulate()`) is:

| Bit 7 | Bits 6-5 | Meaning |
|---|---|---|
| 1 | - | **Continuation** packet: drop byte 0, append the rest |
| 0 | `00` | General: length is `b0 & 0x1F` |
| 0 | `01` | Extended 13-bit: length is `((b0 & 0x1F) << 8) | b1` |
| 0 | `10` | Extended 16-bit: length is `(b1 << 8) | b2` |

`gopro.cpp` implements this accumulator (`accumulate()`, one per response characteristic) since
2026-11-20. Verified on the HERO11: a get-all-settings reply (269 bytes) and a register-all-statuses
reply (363 bytes) each arrived as **one General-13 header packet followed by 14-17 continuation
packets of 20 bytes**, and both reassembled correctly. The continuation counter in the low nibble
(`80`, `81`, ... `8F`, then wrapping back to `80`) is ignored, as it is in OpenGoPro. Note the
camera kept to 20-byte packets even with an MTU of 256 negotiated.

A failed registration is not an error condition: `gopro::recording()` simply stays `REC_UNKNOWN`,
and the UI says so instead of inventing a state.

### Camera health — verified 2026-11-20

Registered together with ENCODING in one write, `07 53 0A 46 23 21 06 55`. IDs from `StatusId` in
OpenGoPro's `statuses.py`; values read on a **HERO11 Black, firmware H22.01.02.32.70**, beside the
camera's own screen:

| ID | Status | Width | Read | Camera showed |
|---|---|---|---|---|
| 70 | `INTERNAL_BATTERY_PERCENTAGE` | 1 | 77 | 78% a minute earlier |
| 35 | `REMAINING_VIDEO_TIME` (s) | 4 | 9538 | "2h:38m" |
| 33 | `PRIMARY_STORAGE` (0 OK, 1 full, 2 removed, 3 format error, 4 busy, 8 swapped) | 1 | 0 | — |
| 6 / 85 | `OVERHEATING` / `COLD` | 1 | 0 / 0 | — |
| 58 | `ACTIVE_HILIGHTS` (in the current file) | 1 | 1, 2 ... 6 | — |
| 54 / 117 | SD remaining / SD capacity, **kB** | **8** | 86.7 GB / 125 GB | — |

What the camera **pushes** (from a probe that registered every status, then recorded and tagged):

- **70** only when it changes - about 1% per 3 minutes while recording.
- **35 was never pushed** during a 5-minute recording, so `gopro.cpp` also asks for it every 30 s
  (`03 13 0D 23`). Registering it still delivers the first value at connect. **The answer is frozen
  while recording too** (2026-12-23), so 13 is asked for with it and subtracted; before that the
  20 / 5 minute alerts could not fire mid-recording.
- **10 (ENCODING)** and **8 (BUSY)** immediately on start and stop.
- **13, 14 and 54 once a second while recording.** Not registered by the app for that reason.
- **58 on every HiLight, in the same second as the command ack**, and it **resets to 0 when the
  recording stops**: it counts tags in the current video file, not in the session. An independent
  confirmation of each tag, kept in reserve for the tag-result column (`shot-counter.md`, item 2).
- Some values are 8 bytes wide (54, 117), and "not applicable" is all-ones (34 read `0xFFFFFFFF`).
  Parse integers as big-endian up to 8 bytes.

Get-all requests, useful for the next probe: a Get or Register query with **no ids** means "all of
them" - `01 13` (all statuses), `01 12` (all settings), `01 53` (register all), and `01 3C` on the
*Command* characteristic for hardware info (model 58 = HERO11 Black, firmware, serial, AP SSID).
`#define GOPRO_PROBE 1` in `gopro.cpp` sends all four at link-up and hex-dumps the replies; at that
volume the USB serial drops characters, so read values id by id rather than trusting every line.

### Address and bond

The HERO11 uses a **static random address** (`da:8d:...`, type 1, top two bits set): the on-air and
identity addresses were identical, and it came back the same after a device reboot and a full scan.
It does not rotate, so a direct reconnect by address survives a camera reboot.

**But it is not permanent.** On 2026-12-05 the saved camera was `e7:fc:c2:02:64:51` ("GoPro 6763"),
not `da:8d:...`. Between the two dates the link failed mid-game and was fixed by Reset Connections
on the camera plus a re-pair. Either the reset or a battery pull gave the camera a new address. A
static random address may legally change at power-up. Until 2026-12-05 the scan accepted only the
saved address, so an address change alone locked the device out. The scan now also accepts the
saved **name** at a new address, and logs `ADDRESS CHANGED`.

**Battery pull and power button do NOT change it (verified 2026-12-05, `/ble.log` boots 2-3).** A
link that ended in `0x208` with the camera then silent in a scan (0 GoPros heard: a powered-off
HERO11 still advertises, a battery-less one does not) came back at the same `e7:fc:...`. So did a
power-button off (`0x213`). The camera serial and firmware matched on every link, and no key was
deleted. That leaves the camera's Reset Connections as what moved the address, which fits it
generating a new identity. The cause of the mid-game failure itself is still unknown; the log is
there to catch the next one.

### After a battery pull the HERO11's Bluetooth can stay off (reproduced 2026-12-12)

**2026-12-05 afternoon (`/ble.log` boots 14-15):** after a 31-minute game the user stopped the
video, switched the camera off, pulled and replaced its battery, then switched on camera and device.
Four button-press attempts over 1.5 min each failed the direct connect (err 13, timeout) and heard
**zero GoPros** among 214-239 devices. After Forget plus whatever was done on the camera (not
recorded), it turned up in pairing mode at a **new address** `ef:52:11:51:84:88` with **no name**
in its advert, same serial `C3471325486763`.

**2026-12-12, on the bench, the same thing reproduced:** battery out and back in, camera on, and
the device heard no GoPro: not at the saved address, not at a new one, not in pairing mode (Connect
Device > GoPro Quik App), not with the phone switched off. A diagnostic logged every device stronger
than -60 dBm: only a Windows PC and two Tile trackers. **The PC's own Bluetooth (bleak, 15 s scan)
heard no GoPro either**, so the device was not at fault. The camera menu showed Wireless Connections
**On**. Turning it **Off, then On, and restarting the camera** fixed it: the next press connected
direct to the **same address with the existing bond** (`bonded before=1`, 251 ms).

So a battery pull does not change the address or drop the bond; it can leave the camera's radio off
behind a menu that says On. The Dec 5 address change most likely came from the recovery done on the
camera that day. **Field fix: Connections > Wireless Connections Off, then On** (and restart the
camera). Not Forget, not Reset Connections. The device shows this after 2 attempts that hear no
GoPro at all. The battery pull also seems to reset the camera clock: it read 00:11 at 11:05 local
on 2026-12-12, and the device copies the camera's time (fix the camera clock via Quik).

The serial-based adoption below stays: an address change is still possible (Reset Connections
causes one), and the name fallback cannot catch it when the advert carries no name.

**2026-12-20, at a game (`/ble.log` boots 32-36), and the restart matters.** Camera switched off,
battery swapped, device restarted: two completed scans heard 0 GoPros among 222 and 232 devices.
The user toggled Wireless Connections with the camera running and it **did not help**. Turning it
Off, power-cycling the camera, then turning it On did (order from the user's recollection): the
next press connected direct, same address, existing bond, 251 ms. So the field fix is **Off,
restart the camera, On**. The help screen had not appeared, because the silent-attempt count was in
RAM and the device was restarted between attempts; it is now kept in NVS (`gopro/silent`).

**2026-12-22, reproduced on the bench and fixed with those steps.** After a battery pull the menu
said On, while the device and a PC scan (bleak, 24 devices) both heard no GoPro. Off, power-cycle,
On, wait, press: linked on the first press, same address and bond. The camera clock was wrong again
(it read 2026-12-20 12:15 at 2026-12-22 17:40), so check the camera's date after a battery pull. The
help screen was seen on the device; the count surviving a device restart is **not yet tested**.

**2026-12-23, likely cause and a simpler fix (watch log plus a PC scan running throughout).** After
power-off the camera goes on advertising with the awake bit clear, so the PC shows how long the
battery stayed in:

| Swap | Power-off to battery out | Camera heard afterwards |
|---|---|---|
| Card in, after an 11 min recording | ~2 s | **No** |
| Card in, after a 3 min recording | ~5 s | **No** |
| Card in, after a 1 min recording | ~37 s | Yes, linked in 0.7 s |
| No card, no recording (2 timed) | ~3-4 s | Yes |

So the likely trigger is pulling the battery while the camera is still finishing after a recording.
One good long-wait swap is not proof, and the 2026-12-12 bench failure had no recording just before
it. In the failed state the camera was slow to power off, and a **plain restart with the wireless
menu untouched** brought it back both times. **Field routine: power off, wait 30 s, swap; if it is
not heard, restart the camera.** The device counts the 30 s down after a 0x213 and buzzes at the
end (`gopro::swapWaitSeconds()`). bleak on Windows reports a vanished device once more with
rssi -127 a minute later: that is not an advert.

### Adopting a camera at a new address (2026-12-12)

On a button press, if the saved camera is not heard but another GoPro is, `gopro.cpp` connects to
the best candidate and reads Get Hardware Info. It keeps the camera **only if the full serial
matches** the saved one (NVS `gopro/serial`). Only then does it save the address, back up the key,
drop the old address's bond and log `ADDRESS CHANGED: camera serial ... - adopted`. On a mismatch
it logs `NOT OUR CAMERA`, deletes its bond for that camera, and skips that address for the rest of
the power-on. Candidates rank by advert identity hint, then pairing-mode bit, then RSSI. A
candidate whose advert contradicts the saved serial is never tried. Auto-reconnect adopts only when
the advert already matches our serial digits, so it never pairs with another parent's camera
mid-game. The saved name is now built from the serial ("GoPro " + last 4), never from the advert.

After 2 attempts that hear no GoPro at all, the screen says so and gives the Wireless Connections
Off/On fix (above). If the camera does come back at a new address, pairing mode is enough: Forget
is no longer needed first.

Each failed scan also logs every non-GoPro device stronger than -60 dBm as a `near` line, so a
camera advertising in a form the filter misses would show up.

### What the advertisement carries

From GoPro's own parser, `demos/kotlin/kmp_sdk/.../bleCommunicator/GpBleAdvertisement.kt` in
github.com/gopro/OpenGoPro (read 2026-12-12; the docs site renders client-side and its BLE pages
404 to a fetcher). Manufacturer data, after the 2-byte company ID:

| Byte | Meaning |
|---|---|
| 0 | schema version |
| 1 | status: bit0 processor awake, bit1 Wi-Fi AP on, **bit2 pairing mode**, bit3 central role, bit4 new media |
| 2 | camera ID: 58 = HERO11 (serial prefix `C347`), 55 C344, 57 C346, 60 C349, 62 C350, 64 C352, 65 C353 |
| 3 | capabilities |
| 5-10 | "ID hash". GoPro decodes it as the serial's middle 6 characters *when it is text*; their own test vector is binary, so treat a match as a hint |
| 11 | media offload status |

FEA6 service data, in the scan response: bytes 0-3 part of the AP MAC, **bytes 4-7 the serial's last
4 characters** in ASCII. A serial is `C347` + 6 + 4: `C3471325486763` = `C347` `132548` `6763`.
Every GoPro candidate's manufacturer bytes and decoded fields are logged as an `adv:` line in
`/ble.log`. **Not yet seen on device:** whether this HERO11's ID hash is text, and whether it
survives an address change.

**NimBLE deletes our key on its own.** When the camera answers encryption with 0x206 (key missing),
`NimBLEClient.cpp` (ENC_CHANGE) deletes our bond and retries as a fresh pairing, and `gopro.cpp`
does the same on 0x23D. If the camera only answered that way for a moment, it still holds its key
and we no longer hold ours, so it refuses to pair until it is in pairing mode. `gopro.cpp` keeps a
copy of our key records in NVS and restores it once after such a deletion (see "Key backup").

**GoPro's own reconnect bug.** OpenGoPro issue #476 (open, "requires firmware changes"): after a
power cycle, a HERO12 (and one HERO9 report) ignored a bonded client until the camera was put back
in pairing mode. The device counts attempts where the camera was seen but refused. After 3 in a
row it shows "put camera in pairing mode". Pairing mode is the fix, not Reset Connections, which
also unpairs the phone. The bond from earlier
sessions still encrypted (`enc=1 bonded=1 keysize=16`) with the camera **not** in pairing mode.
`gopro.cpp` logs all of this, plus the disconnect reason, to serial on every connect.

**A powered-off HERO11 still listens, and a connect wakes it.** After the camera was switched
off, it kept advertising `FEA6` with no name. The device's next reconnect turned it back on.
That is why an explicit disconnect persists across reboots (`shot-counter.md`, item 3).

**HiLight spacing.** The camera answers `18 01` (status 1) to a HiLight sent less than about
0.6-0.8 s after the last one it accepted. `gopro.cpp` logs such a refusal within 1 s of a
confirmed tag as `ACK_COVERED`, without an alert.

The camera is saved in NVS (`gopro` namespace) and reconnected at power-on. Once one is saved, the
scan path accepts only that address. See `shot-counter.md`, item 3.

**Health values lie for a moment after the camera powers on.** The first registration reply after
a camera power-on carried `33 = 4` (BUSY) and `35 = 0`. A moment later it carried `33 = 0` and
`35 = 9467`. `gopro.cpp` therefore treats BUSY as unknown, and trusts 35 only while 33 is 0.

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

### Windows 11 laptop — BUILT AND VERIFIED (`launcher/hid.cpp`, `app_hid.cpp`)

The StopWatch advertises as a BLE keyboard and types a string stored in `config.h` as `HID_TEXT`.

#### The limitation that matters most

> **A BLE keyboard does not work at the Windows sign-in screen after a reboot.**

Windows does not bring the Bluetooth LE stack and its bonding data up early enough for the logon
desktop on a cold boot. What actually works:

| Situation | BLE keyboard usable? |
|---|---|
| Reboot -> sign-in screen | **No** |
| Sign out -> sign-in screen | Usually yes — the stack is already running |
| Lock (Win+L) -> lock screen | Usually yes |
| Anywhere inside a session | Yes |

This is a Windows platform behaviour, not something the firmware can fix, and no amount of
auto-start on the device side changes it — the device advertises fine, Windows simply is not
listening yet.

**A USB HID device would work at the sign-in screen.** The obstacle is that this board's USB port is
the native USB-Serial/JTAG peripheral used for flashing and serial; turning it into a USB HID gadget
means giving that up, and the ESP32-S3 cannot present both on the same port.

So treat this as: **a lock-screen helper and an in-session macro key**, not a substitute for typing
your username after a reboot.

#### Implementation notes

- Standard boot-protocol keyboard report map: 8-byte input report
  `[modifiers][reserved][key1..key6]`, report ID 1.
- Appearance is set to `0x03C1` (HID keyboard) so Windows shows the right icon and treats it as a
  keyboard rather than a generic peripheral.
- **Every key press must be followed by a release report.** Sending only the press leaves the host
  repeating that character forever.
- A ~12 ms inter-key delay: hosts drop keys sent faster than they poll, and a login field that
  silently loses characters is worse than a slow one.
- Pairing is Just Works (`BLE_HS_IO_NO_INPUT_OUTPUT`). **Verified: Windows 11 accepts this for a
  BLE HID keyboard** and does not demand a passkey.
- **The advertised name must be set explicitly.** NimBLE puts the device name in the GAP service,
  but that is not what a host reads while scanning. Without `adv->setName()`, Windows falls back to
  a generic name derived from the appearance value - literally "keyboard". Cost an entire
  re-pair to discover.

#### Storing text in firmware

`HID_TEXT` is compiled into the binary. Anyone holding the device can recover it from a flash dump,
and the device will type it to any host it is bonded with on a button press.

**A username is a reasonable thing to store this way. A password is not.** This is a
saves-you-typing convenience, never a secret store.

#### Sharing the radio with the GoPro

The GoPro integration is a BLE **central**; the keyboard is a BLE **peripheral**. NimBLE supports
both at once, but `NimBLEDevice::init()`/`deinit()` are global — closing the GoPro app would
otherwise tear the stack down under an active keyboard link.

`ble_core.cpp` reference-counts the stack: it comes up on the first `acquire()` and only goes down
on the last `release()`. Both subsystems go through it, and the shared security policy is applied
once, there.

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
| **GoPro HERO11** | central -> camera | **done** | **High — HiLight tagging is the whole point** |
| **Windows 11** | peripheral (BLE HID) | **done** | Medium — lock screen and in-session macro, **not** post-reboot sign-in |
| Android | peripheral (HID or GATT) | Low / High | Low / Medium |
| Garmin Fenix 7 | peripheral (GATT) + Connect IQ app | High | Low |

---

## Coexistence of the three BLE users — read this before adding a fourth

One NimBLE stack serves a central (GoPro) and two peripherals (HID keyboard, Claude buddy).
`launcher/ble_core.*` owns everything global about it, because **every one of these is a singleton
that silently breaks when two owners assume it is theirs.** Three have already bitten:

| Global | Symptom when shared carelessly | Rule |
|---|---|---|
| `NimBLEDevice::init()` / `deinit()` | Closing one app tears the stack out from under another's live link | Reference counted: up on first `acquire()`, down on last `release()` |
| The GATT database | Peer connects, discovery succeeds, characteristic simply absent — intermittently, depending on which app opened first | Every service registers a **builder** at boot; `acquire()` runs them all and starts the server **once** |
| **The server callbacks** | The host connects and one peripheral never notices — it reports "not connected" forever while the link is plainly up | `blecore` owns the single `NimBLEServerCallbacks`; everyone else registers a `ConnHandler` and gets fanned out to |

The third one is the newest and was the nastiest to spot. `NimBLEServer` holds exactly **one**
callbacks pointer and `setCallbacks()` **replaces** it rather than chaining. Both `hid.cpp` and
`buddy.cpp` called it on the same server; `setup()` registers HID first, so buddy's builder ran
second and took the slot. The result was a keyboard that could be seen, connected to and bonded by
Windows while `hid::isConnected()` stayed false and `typeText()` bailed at its first check.

What made it hard: **everything externally observable was healthy.** Advertising, the GATT database,
pairing, and the Windows-side connection all worked. Only the device's own knowledge of the
connection was lost, and it had been latent since the buddy was added — the keyboard was verified on
Windows in the commit *before* it.

`blecore` now installs its callbacks **before** running the builders, so any future peripheral that
calls `setCallbacks()` itself breaks loudly rather than silently. Re-advertising after a disconnect
also moved there: both peripherals were doing it, each guarded on its own `g_running`, so a
disconnect while the *other* app was open left the device advertising nothing.

Generalisable, and worth stating once: **a global you can only set, not add to, needs exactly one
owner and a registry for everyone else.** The GATT builders and the connection handlers are the same
pattern applied twice, and a fourth BLE user should reach for it a third time rather than calling a
NimBLE setter directly.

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

Pairing, bonding, record start/stop, HiLight and keep-alive all confirmed on a HERO11 Black. The
camera shows "HiLight" on screen for each tag, so the operator gets independent confirmation from
the camera as well as the haptic from the StopWatch.

### Still open

- **Tag volume.** Every shot means a busy game could produce 200+ HiLights in one file. If that
  proves unwieldy in Quik, the fallback is goals-always plus a save-tagging toggle in Settings.
- **Camera sleep.** Auto-reconnect handles it, but the camera also has to be recording for a tag to
  land. A HiLight sent while idle is accepted and goes nowhere.
