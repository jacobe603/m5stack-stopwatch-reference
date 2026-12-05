# Handoff — StopWatch hockey build (GoPro link + one-app workflow) — 2026-12-05

## State
Pushed to GitHub through 7866b1c; the device runs that build. Today, after a mid-game link failure
(fixed at the rink by Reset Connections + re-pair, cause unrecorded):
- `/ble.log` link log on FFat (`pulllogs.py --ble --stdout`), serial `BLEINFO`.
- No connect at power-on; a button press connects. Camera power-button off (0x213) does not
  auto-reconnect; 0x208 (battery pulled, out of range) does.
- Key backup/restore, saved-name fallback for an address change, "pairing mode" prompt after 3
  refused attempts, Get Hardware Info readiness poll.
- Device clock set from the camera (0x10) on every link: RTC year-2000 problem solved.
- GoPro app logs the game itself (shots.h): LEFT=SAVE, RIGHT=GOAL while recording, hold=undo,
  touch-hold 2 s (not recording) = new game. Shot counter shares the same session/CSV.
- CSV columns added: boot, sent_ms, shot; TAG and *_REMOVED rows name their shot.
- HiLight pacing + retry (1000 ms spacing): every shot gets its own marker.
- Button hints in the keys' colours (ui::COL_BTN_A/B, ui::buttonHints).
- Build uses local libraries (ARDUINO_DIRECTORIES_USER=C:\Apps\m5stack\arduino).

## Next action
None queued. The user builds their own video software that pairs CSV TAG rows with the MP4's
HiLights (contract: shot-counter.md, "Matching tags to footage"). Offered, not done: check the
MP4 `moov/udta/HMMT` layout against a real HERO11 clip + its CSV (needs the user to copy a clip).

## Open for the user
- Defender exclusion for `%LOCALAPPDATA%\Arduino15` (admin PowerShell): compilers ran at ~40% CPU.
  Cold build 743 s, incremental build+flash 43 s.
- Camera reports UTC offset -300 with DST in December (wrong for US Central); the device ignores
  it and uses the camera's local time. Fix in Quik only if the camera's displayed time is wrong.
- Camera drain while linked and idle (~0.5-1 %/min) still unmeasured (shot-counter.md item 3).

## Not yet seen on device
- The recovery paths: needsPairing prompt via refused streak, key-backup restore, ADDRESS CHANGED
  name fallback. All are logged in /ble.log when they fire - read it after any link trouble.
- GoPro app counting while a dropped link reconnects ("no-link" + alert).
- Whether the camera's auto power-off / low-battery shutdown also ends with 0x213 (then the
  device would not auto-reconnect - the alert buzz still fires).
- One unexplained refusal: a HiLight 1.0 s after the first tag of a recording (tag 2,
  shots-20261205-1213). Retried and confirmed; may be a camera rule near recording start.

## Landmines
- Build env: `$env:ARDUINO_DIRECTORIES_USER = "C:\Apps\m5stack\arduino"` (CLAUDE.md). Adding or
  removing a file in launcher/ wipes .build (full rebuild, ~12 min).
- Piping arduino-cli through Select-String buffers all output until it exits - a long build looks
  dead. Check progress from .build/*.o and cc1plus processes instead.
- Bash `rm` here is aliased to `rm -i` and hangs on its prompt: use `rm -f`.
- A user hook blocks Bash heredocs containing a double backslash; write scripts to a file.
- Reconnecting WAKES a powered-off HERO11 (it still advertises); a battery-less one is silent.
- capture.py can keep COM7 locked after TaskStop; terminate it via Win32_Process.
- Session clock (session_ms) loses the running segment across a device power-off (pre-existing).
