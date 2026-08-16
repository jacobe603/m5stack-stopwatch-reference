# Claude Hardware Buddy

The StopWatch as a physical companion for **Claude Code / Cowork Desktop**: live session state on
the round screen, and permission prompts answered with the two buttons.

Implemented in `launcher/buddy.cpp` (protocol) and `launcher/app_buddy.cpp` (screen).

---

## Which protocol this implements, and why

Two projects exist in this space:

| Project | What it is | Used here? |
|---|---|---|
| [anthropics/claude-desktop-buddy](https://github.com/anthropics/claude-desktop-buddy) | **Official.** The Bluetooth API built into the Claude desktop apps. Reference implementation plus `REFERENCE.md`, the wire spec. | **Yes** |
| [Panmax/m5stack-claude-code-buddy](https://github.com/Panmax/m5stack-claude-code-buddy) | Third-party. A custom GATT service plus a Python `PreToolUse` hook that shells out over BLE. | No |

The official route is better on every axis: **no Python hook, no `settings.json` edit, no host-side
process**. The desktop app itself is the peer, it auto-reconnects, and it sends far richer data —
session counts, token totals, transcript lines — where the third-party protocol carries only a tool
name and a detail string.

The third-party project is still worth reading; its UI shape (`BtnA` switch, `BtnB` confirm) is
sensible on a two-button device. But there is no reason to run a Python shim when the desktop app
speaks BLE natively.

## Enabling it (it is off by default)

In Claude for Windows or macOS:

1. **Help -> Troubleshooting -> Enable Developer Mode**
2. **Developer -> Open Hardware Buddy...**
3. **Connect**, and pick the device from the scan list.

After the first pairing the bridge auto-reconnects in the background; the window is only needed for
pairing, stats, or the folder drop target.

> The BLE API is available **only in developer mode**. It is aimed at makers and is explicitly not a
> supported product feature, so it can change.

## Transport

Nordic UART Service, newline-delimited UTF-8 JSON:

| | UUID |
|---|---|
| Service | `6e400001-b5a3-f393-e0a9-e50e24dcca9e` |
| RX (desktop -> device, write) | `6e400002-b5a3-f393-e0a9-e50e24dcca9e` |
| TX (device -> desktop, notify) | `6e400003-b5a3-f393-e0a9-e50e24dcca9e` |

### Two requirements that are easy to miss

**1. The advertised name must start with `Claude`.** The desktop's device picker filters the scan
list on that prefix. NimBLE has a single global device name shared with the HID keyboard, so
`HID_DEVICE_NAME` in `config.h` has to satisfy both — the default is now `"Claude StopWatch"`.

**2. Lines fragment at the MTU boundary.** Both ends must accumulate bytes until a `
` before
parsing. A parser that assumes one BLE write equals one JSON object works in testing and breaks on
the first long line. `buddy.cpp` keeps a reassembly buffer and drops anything over 2 KB rather than
truncating it into invalid JSON.

## What the device does with the protocol

| Message | Handling |
|---|---|
| Heartbeat snapshot | Parsed into `buddy::Snapshot` — total / running / waiting sessions, `msg`, token counts |
| `entries` array | **The transcript feed** — recent lines, newest first. Shown on its own page |
| `prompt` object | Raises a permission prompt; **the launcher force-switches to the buddy screen** |
| `{"time":[epoch,offset]}` | **Sets the RTC.** Free authoritative time on connect, no Wi-Fi needed |
| `{"cmd":"status"}` | Acked with battery, uptime, free heap, and approve/deny counts |
| `{"cmd":"name"}` / `{"cmd":"owner"}` | Stored and acked |
| `{"cmd":"unpair"}` | Erases NimBLE bonds and acks |
| `{"evt":"turn"}` | Ignored — one-shot content, not state worth showing on a 468 px circle |
| Folder push (`char_begin`) | **Declined by not acking.** The desktop times out and reports failure, which is the intended way to opt out. |

The time sync is a genuinely nice side effect: plugging the device into a Claude desktop session
sets its clock correctly, which the Wi-Fi app otherwise exists to do.

### What the protocol offers that this does not use

Checked against `REFERENCE.md` on 2026-08-16, so it is a deliberate list rather than an oversight:

| Feature | Why not |
|---|---|
| `{"evt":"turn"}` — `role` plus the turn's `content[]` | One-shot prose, dropped by the desktop above 4 KB. With `entries` now on screen there is a "what just happened" page available if it turns out to be wanted; the feed covers most of the value for a fraction of the screen. |
| Folder push — `char_begin` / `file` / `chunk` / `file_end` / `char_end`, max 1.8 MB | Its purpose is pushing character/sprite art to a desktop-pet display, which this device is not. **The original objection — nowhere to put it — is now void**, since the log work added a 9.9 MB FFat partition. If it is ever implemented, the spec requires rejecting `..` and absolute paths in `file.path`. |
| `stats.vel` / `nap` / `lvl` in the status ack | Pet-state metrics from the reference firmware. Nothing here maps to them, and inventing values would be worse than omitting them. |
| `bat.mA` | `getBatteryCurrent()` has no M5PM1 case in M5Unified 0.2.19 and returns 0. The protocol reads negative mA as charging, so a hard 0 claims "not charging" rather than "unknown". The spec allows omitting fields you do not have. |
| `{"ack":"<cmd>","ok":false,"error":"..."}` | Every ack sent is `ok:true`. Nothing currently fails in a way the desktop could act on, but a command that is silently not honoured should say so. |
| `"sec": true` | Not implemented — see the security section below. Reported honestly as `false`. |

## Interaction

The launcher **force-switches to this screen when a prompt arrives**, from whatever app is open, and
fires the `BUZZ_ALERT` pattern. A prompt nobody sees is a session sitting blocked until it times out,
so this is the one case where an app is allowed to interrupt.

| State | `BtnA` | `BtnB` |
|---|---|---|
| Prompt showing | **ALLOW ONCE** | **DENY** |
| Idle | start / stop the service | next page (hold: stop) |

Three idle pages, cycled with `BtnB`:

- **STATUS** — connection state, session counts, the desktop's `msg` summary.
- **ACTIVITY** — token counters, large.
- **ACTIVITY FEED** — the snapshot's `entries`: recent transcript lines, newest first. The only
  page that says what Claude is *doing* rather than how much of it there has been.

The feed is **left-aligned**, unlike every other screen here. Its lines start with a timestamp, and
left alignment puts those in a column you can scan; six ragged centred log lines would be harder to
read, not prettier. That alignment is also what sets the 43-character limit — Font2 from `x = 78`
runs out of circle at about there. Truncating a feed line is cheap, unlike a permission hint, where
the dangerous part is at the end.

Age is shown by **fading**, newest in cyan down to near-black, so the current line is findable
without reading any of them. The feed is replaced only when `entries` is actually present in a
snapshot: a keepalive that omits the key leaves the last known lines up rather than blanking the
page every 10 s.

### Subscription rate limits — not in the protocol, but reachable

The 5-hour and 7-day windows **are** on the device (the `USAGE LIMITS` page), and they do not come
from this protocol. Where they come from is worth writing down, because it is not obvious and there
is no API for it:

| Source | Has quota? |
|---|---|
| This BLE protocol | **No.** Verified field by field against `REFERENCE.md`. |
| Messages API `usage` | No — per-request token counts. |
| Admin API usage report | No — organization *API* spend, not a subscription window. |
| `~/.claude/stats-cache.json` | No — daily activity and token totals, no quota field. |
| **The statusLine JSON payload** | **Yes.** |

Claude Code pipes a JSON object to a `statusLine` command on stdin, and for Claude.ai subscription
sessions it carries:

```json
"rate_limits": {
  "five_hour": { "used_percentage": 14.0, "resets_at": 1786906200 },
  "seven_day": { "used_percentage": 4,    "resets_at": 1787382000 }
}
```

Absent entirely on API-key sessions. The chain to the device is therefore:

```
statusline script  ->  ~/.claude/rate-limits.json  ->  claude_cli_bridge.py  ->  BLE "limits"
```

Three design points, each of which is the reason it works:

- **The script writes a file rather than POSTing.** It runs on *every prompt render*; a network call
  there would put the daemon's availability on the critical path of drawing the user's prompt.
  Temp-then-move, so a reader cannot catch a half-written file.
- **The daemon resolves `resets_at` into seconds-remaining**, because the host's clock is the one
  that agrees with the server's window. The device counts down locally from receipt and never needs
  its own RTC to be right.
- **Staleness is shown, not hidden.** The status line only runs while a session is rendering, so an
  idle machine freezes these numbers. Past 15 minutes the page greys out and says so.

### There are no usage limits in this protocol

Worth stating plainly, because it is the obvious thing to want from a desk display. The snapshot
carries **no quota, limit, remaining, reset time or percentage**. The only usage-adjacent fields are:

| Field | What it actually is |
|---|---|
| `tokens` | Cumulative **output** tokens since the desktop app started |
| `tokens_today` | Output tokens since local midnight, persisted across restarts |

These are **output tokens only** — no input, no cache — and `tokens` resets whenever the desktop app
restarts. Claude's usage limits are computed differently and reset on their own schedule, so a
rising `tokens_today` says "you have been busy" and cannot say "you are near a limit".

The screen is therefore labelled **ACTIVITY**, with "output only - not a quota" printed on it. Real
usage limits live in `/usage` or the desktop UI and never cross the BLE link, so no hardware buddy
can show them.

Deliberately **not** the cycle-then-confirm selector the third-party project uses. One button each
is faster and cannot be mis-selected from a stale mental model.

### The two-decision limit is the protocol, not the device

**Claude's desktop prompt often shows three or four options** — allow once, always allow, reject,
reject-and-explain. **The BLE API carries only two:**

```json
{"cmd":"permission","id":"req_abc123","decision":"once"}
{"cmd":"permission","id":"req_abc123","decision":"deny"}
```

Anthropic's own reference firmware sends exactly these two and nothing else (`src/main.cpp`). The
snapshot also carries only `prompt.tool` and `prompt.hint`, so **the device is never told how many
options the desktop offered, or what they were.**

Consequences worth internalising:

- "Always allow" and "reject with feedback" are **unreachable from any hardware buddy**, not just
  this one. They are desktop-only.
- A four-option prompt answered from the device collapses to approve-this-once or reject. If you
  wanted one of the other two, use the desktop.
- The prompt screen says "more options on desktop" so this is visible at decision time rather than
  discovered afterwards.

The permission screen wraps the `hint` across up to three lines rather than truncating it. The
difference between `rm -rf /tmp/foo` and `rm -rf /` is at the end of the string, and truncating is
how you approve the wrong thing.

## Security — the honest position

The reference recommends requiring **LE Secure Connections bonding** with DisplayOnly IO capability,
so the desktop prompts for a 6-digit passkey the device shows. Transcript snippets and tool-call
hints flow over this link; unencrypted, they are sniffable by anyone in radio range.

**The reference implementation does enforce it** — `ble_bridge.cpp` marks the NUS characteristics
and the TX CCCD `ESP_GATT_PERM_*_ENCRYPTED`, which forces pairing on first GATT access.

**This implementation does not yet, and reports `"sec": false` accordingly.** The reason is
architectural: NimBLE's IO capability is **global**, and this device is also a BLE HID keyboard (which
pairs Just Works with Windows) and a GoPro central. Switching to DisplayOnly to satisfy the buddy
would change pairing behaviour for both of the others.

The device is on a desk next to the machine it is paired with, so the exposure is small — but it is
real, and `sec: false` says so rather than claiming otherwise. Resolving it properly means
per-service security requirements, which is a NimBLE configuration problem worth solving before
anyone treats this as more than a maker toy.


---

## Claude Code CLI — `tools/claude_cli_bridge.py`

**The desktop BLE bridge does not see CLI sessions.** It reports what the desktop app knows about;
Claude Code in a terminal is a separate process with no BLE bridge of its own. If the CLI is your
main use of Claude, the buddy app alone will show you nothing.

The gap is closed host-side, with **no firmware change** — the daemon speaks the same Nordic UART
protocol the device already implements for the desktop.

```
Claude Code CLI --(PreToolUse hook, localhost)--> daemon --(BLE)--> StopWatch
                <-------- permissionDecision -----        <-- button press --
```

### Why a daemon and not a script per hook

A BLE scan plus connect costs 2-5 seconds. Running that on **every tool call** would make Claude
Code unusable — this is the main flaw in the per-hook-process approach the third-party project
takes. The daemon opens the link once and holds it; the hook only talks to localhost.

### It fails safe, always

If the device is off, out of range, already claimed by Claude Desktop, or you simply do not press
anything, the hook returns **`escalate`** and you get Claude Code's normal terminal prompt.

**Measured: 172 ms to escalate with no device present.** It never blocks a session and never
silently approves. That property matters more than the feature — a permission bridge that can hang
your terminal is worse than no bridge.

### Setup

```bash
pip install bleak
python tools/claude_cli_bridge.py            # leave running
python tools/claude_cli_bridge.py --print-hook   # prints the settings.json block
```

Open the **CLAUDE BUDDY** app on the device first — the NUS service only advertises while it is
running.

Register the hook in `~/.claude/settings.json`. **Start with `"matcher": "Bash"`** and widen it once
you trust it: matching every tool means a button press for every file read.

Two hook forms are provided. `type: "http"` posts straight to the daemon with no process spawn at
all and is the one to prefer; `type: "command"` runs the same script in `--client` mode as a
fallback if the HTTP contract behaves differently than expected. The client mode does no Bluetooth
and does not import bleak, so it cannot fail because of a missing dependency on the hook path.

### Verified end to end, 2026-08-15

Through real Claude Code tool calls, not a synthetic probe:

| Button | Daemon log | Claude Code |
|---|---|---|
| LEFT | `Bash: allow` | command ran, output returned |
| RIGHT | `Bash: deny` | **blocked** - `Denied on the StopWatch` |
| (device absent) | `Bash: no opinion` | proceeded normally |

The deny path is the half that matters, and it genuinely blocks: Claude Code surfaced the
`permissionDecisionReason` string and never executed the command.

### Feed verified over the CLI bridge, 2026-08-16

Re-run through real Claude Code `Bash` calls with the daemon as the peer. Allow and deny both
behaved as above, and the `entries` feed rendered correctly on the device — newest at top, fading
with age.

**Not yet distinguished: the timeout marker.** `ask()` returns `None` both when the 45 s timeout
expires *and* when the daemon has no BLE link, and both write the same `?` line. The two mean very
different things — "you did not answer" versus "the device was never asked" — so a `?` in the feed
is currently ambiguous. The daemon's own log does separate them, but the device cannot. Worth
splitting into two markers if the feed is ever relied on rather than glanced at.

Connection after the GATT fix: `connecting` -> `connected` in two seconds, **first attempt, zero
characteristic-not-found errors**, against two failures before success beforehand.

### Decision mapping

| Device | Hook output |
|---|---|
| `BtnA` -> `once` | `permissionDecision: "allow"` |
| `BtnB` -> `deny` | `permissionDecision: "deny"` |
| timeout / no device / daemon down | no decision (`{}`) - normal permission flow |

The current hook schema is `hookSpecificOutput.permissionDecision`, **not** the flat
`{"decision": ...}` the third-party project emits — that format is outdated and would be ignored.

### What the device shows for CLI sessions

Sessions are inferred from the hooks themselves: `total` counts session IDs seen in the last five
minutes, `running` those seen in the last thirty seconds, `waiting` is 1 while a prompt is open.

**Token counters stay at zero, deliberately.** The CLI hook payload carries no token usage, so the
ACTIVITY page shows `---` rather than a number synthesised from tool-call counts. A fabricated
figure on a screen labelled "output tokens" would be worse than an empty one.

**The feed, by contrast, the CLI *can* fill honestly** — the daemon sees every gated tool call, so
it sends `entries` too:

```
10:46 Edit: file4.ts
10:46 ? Read: src/main.cpp        unanswered - timed out, or device absent
10:44 x Bash: rm -rf /tmp/foo     denied on the device
10:43 Bash: git push              approved
```

Markers flag **only the exceptions**, so an approved call reads exactly like a desktop feed line. If
every line carried a symbol none of them would get read. `FEED_MAX` and `FEED_CHARS` in the daemon
mirror the constants in `buddy.h`; the device truncates anyway, but pre-trimming keeps the BLE
payload short — a full six-line snapshot is 232 bytes, well inside the device's 2 KB line limit and
chunked to the MTU on the way out.

The outcome is pushed **before** the snapshot that clears the prompt, so the feed updates in the
same message rather than waiting up to 5 s for the next heartbeat. Calls seen while the device is
disconnected are still recorded: the feed is a history of what Claude has been doing, and it should
not have a hole in it covering the time the device was out of range.

### Two bugs found by actually using it

**1. `Characteristic 6e400003-... was not found!`, intermittently.** The host connected, discovery
succeeded, and the NUS characteristic was simply absent - then a retry or two later it worked.

Cause: **NimBLE will not register a GATT service added after `NimBLEServer::start()`.** Both
peripherals used to build their services lazily in `begin()`, so whether the buddy service existed
depended on which app the user happened to open first, and whether the HID keyboard had already
started the server.

Fix: services no longer build themselves. Each peripheral registers a **builder** at boot
(`hid::registerGatt()`, `buddy::registerGatt()`), and `blecore::acquire()` runs every builder and
starts the server **once**. Advertising, not registration, is what controls visibility.

Generalisable: **anything a GATT server exposes must exist before the server starts.** A lazily
added service produces a failure that is remote-side, intermittent, and ordering-dependent - about
the worst combination to debug from the device end, because the device itself looks fine.

**1b. Adding this app silently killed the BLE keyboard.** `NimBLEServer` holds one callbacks
pointer and `setCallbacks()` replaces it; `hid.cpp` and `buddy.cpp` both called it, and buddy's
builder runs second. Windows could see, connect to and bond with the keyboard while
`hid::isConnected()` stayed false forever. `blecore` now owns the server callbacks and fans out to
registered handlers — the same registry pattern as the GATT builders above. Full write-up in
`ble.md`.

**2. The buttons were labelled A and B.** The screen said `A ALLOW ONCE` / `B DENY`, but the device
has no A or B written on it - it has a left button and a right button. The first live test approved
nothing and denied a `git push`, because "A" was read as "the first one I reached".

Every on-screen hint across all six apps now says **LEFT** and **RIGHT**. Label controls with what
the user can see, not with what the code calls them.

### One link at a time

A BLE peripheral accepts one central. **Claude Desktop's Hardware Buddy and this daemon cannot both
be connected.** Disconnect one before using the other; the daemon will simply keep scanning and the
hook will keep escalating until the device is free.
