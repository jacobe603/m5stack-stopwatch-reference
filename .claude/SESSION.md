# Handoff — StopWatch hockey build (GoPro hardening) — 2026-11-20

## State
GoPro roadmap items 1, 2, 3, 7.2 and 7.4 are built (shot-counter.md, "GoPro improvements"): camera
battery/time/card on screen with alerts, per-shot tag results in the CSV (tag_id + tag columns),
no-link alert, reconnect at power-on to the saved camera only, persistent disconnect, stale-key
classification. tools/pulllogs.py copies CSVs over USB. Camera is a HERO11 Black, not a HERO12.
Committed through 41c0008; device is flashed with that build.

## Next action
Build a USB `SETTIME` serial command plus a host tool (user decided 2026-11-20). The RTC reads
year 2000, so CSV wall-clock columns are wrong. Pattern: the LOGLIST/LOGCAT handler in
launcher.ino serviceScreenshot() and tools/pulllogs.py. Mind the clock traps in CLAUDE.md: the RTC
stores UTC, and TZ must be set AFTER setSystemTimeFromRtc().

## Open for the user
- Investigate camera drain while linked and idle (~0.5-1%/min). Suspect the 3 s keep-alive keeps
  it awake. Logged as an open question in shot-counter.md, item 3.
- Not yet seen on device: "covered" rule (fast presses -> tick, no alert), battery 10% alert,
  real camera-forgot-us recovery (needs camera Reset Connections, which unpairs the phone too),
  Settings advanced-shot-counter toggle.

## Landmines
- capture.py can survive TaskStop and keep COM7 locked ("Access is denied"). Kill it via
  Get-CimInstance Win32_Process ... | Invoke-CimMethod -MethodName Terminate (outside the sandbox),
  then wait ~2 s. taskkill reports "no running instance" while the handle is still held.
- The capture misses boot lines if started after the flash/reboot. Start it, then short-press power.
- Reconnecting WAKES a powered-off HERO11. To test "no-link", press save in the ~20 s window after
  the link-lost buzz.
- The phone's Quik app can hold the camera, and then the device scans 50+ devices and sees no GoPro.
- Under heavy logging (GOPRO_PROBE 1) USB serial drops characters. Cross-check counts.
- Session clock (session_ms) goes backwards across a device power-off. The running segment since
  the last save is lost (pre-existing, not fixed).
