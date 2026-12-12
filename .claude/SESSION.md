# Handoff — StopWatch hockey build (GoPro link) — 2026-12-12

## State
Pushed to GitHub through 446686f; the device runs that build. Today's session diagnosed the
2026-12-05 afternoon link failure (`/ble.log` boots 14-15) and reproduced it on the bench:
- **Cause:** after a battery pull the HERO11's Bluetooth radio stays OFF while its menu says
  Wireless Connections On. Silent even in pairing mode, with the phone off, and to the PC's own
  Bluetooth (bleak scan) - that second receiver is what proved the camera, not the device.
- **Field fix:** camera Connections > Wireless Connections Off, then On, restart camera, press
  connect. Came back at the SAME address with the existing bond (no Forget, no re-pair).
- The Dec 5 address change (`e7:fc:...` -> `ef:52:...`) most likely came from the recovery done on
  the camera that day, not the battery pull. ble.md / lessons-learned.md corrected accordingly.

Built and verified on device today:
- "camera not heard at all" screen after 2 attempts hearing no GoPro (`gopro::cameraSilent()`),
  giving the Wireless Connections Off/On fix. Verified: hint fired, screen seen by the user.
- Saved camera name derived from the serial ("GoPro 6763"); it had been saved as the bare address.
  Verified in /ble.log.
- Adoption by serial: on a button press, a GoPro at another address is tried and kept only if its
  full serial matches NVS `gopro/serial`; mismatch -> `NOT OUR CAMERA`, bond deleted, address
  skipped this power-on. Advert hints (pairing bit, last-4 serial, ID hash) rank candidates; layout
  from GoPro's `GpBleAdvertisement.kt` (ble.md, "What the advertisement carries").
- Failed scans log `adv:` lines for GoPros and `near` lines for any device >= -60 dBm.
- HiLights confirmed working after all changes (user tagged shots).

## Next action
None queued.

## Open for the user
- Camera clock is ~11 h off since the battery pull (read 00:11 at 11:05 local). The device copies
  the camera's time, so CSV time columns are off by the same amount. Fix: connect the camera to
  GoPro Quik on the phone. Then check the next link's `clock:` line in /ble.log.
- Defender exclusion for `%LOCALAPPDATA%\Arduino15` (admin PowerShell) - still open from 12-05.
- Camera drain while linked and idle still unmeasured (shot-counter.md item 3).

## Not yet seen on device
- Adoption by serial (`ADDRESS CHANGED: camera serial ... - adopted` / `NOT OUR CAMERA`). Fires
  only if the camera's address changes, e.g. after Reset Connections. Pairing mode + one press,
  no Forget, should recover it - read /ble.log afterwards.
- Whether this HERO11's advert ID hash decodes as text (serial middle 6 digits) - the next `adv:`
  line answers it. Not seen yet because every connect today took the direct path.
- From 12-05, still unseen: needsPairing prompt via refused streak, key-backup restore.
- Whether the Wireless Connections radio-off state also follows the camera's own low-battery
  shutdown, or only a battery pull.

## Landmines
- Build env: `$env:ARDUINO_DIRECTORIES_USER = "C:\Apps\m5stack\arduino"` (CLAUDE.md). Adding or
  removing a file in launcher/ wipes .build (full rebuild).
- `tools/capture.py` running in the background holds COM7: pulllogs.py fails (exit 1, no output)
  until it ends. Read the capture's output file instead.
- PC-side BLE scan: `bleak` is installed; the PC's Bluetooth must be on in Windows Settings
  (bleak says "radio is not powered on" otherwise). Script pattern: BleakScanner.discover(
  return_adv=True), look for service 0000fea6-... or a "GoPro" name.
- Open GoPro docs site renders client-side; its BLE pages 404 to fetchers. Read the spec source
  with `gh api repos/gopro/OpenGoPro/contents/<path>` instead.
- Bash `rm` is aliased to `rm -i`: use `rm -f`. A user hook blocks heredocs with a double
  backslash; write scripts to a file.
- Reconnecting WAKES a powered-off HERO11 (it still advertises) - but not after a battery pull
  left its radio off (above).
- The first double-press of the device's power button does not always power it off (12-05 log:
  still logging after the user thought it was off).
