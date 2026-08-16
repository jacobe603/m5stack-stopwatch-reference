#!/usr/bin/env python3
"""Bridge Claude Code CLI permission prompts to the StopWatch over BLE.

The Claude *desktop* apps speak BLE natively; the CLI does not. This daemon
fills that gap. It holds ONE persistent BLE connection to the device and
answers Claude Code `PreToolUse` hooks over localhost, so approving a tool call
from the device works the same way in a terminal as it does in the desktop app.

No firmware change is needed: this speaks the same Nordic UART protocol the
device already implements for the desktop app.

    Claude Code CLI --(hook, localhost HTTP)--> this daemon --(BLE)--> StopWatch
                    <---- permissionDecision ---            <-- button press --

WHY A DAEMON, AND NOT A SCRIPT PER HOOK CALL
    A BLE scan plus connect costs 2-5 seconds. Doing that on every tool call
    would make Claude Code unusable. The connection is opened once and held.

FAIL SAFE, ALWAYS
    If the device is off, out of range, busy, or you simply do not press
    anything, the hook returns NO DECISION and Claude Code's normal permission
    flow applies unchanged - existing allow rules still work, and anything that
    would normally prompt still prompts.

    It deliberately does NOT return "escalate" in that case. escalate forces a
    permission dialog even for calls the user has already allowlisted, so a
    daemon that happens to be down would start interrupting on every tool call.
    "No answer" must mean "no opinion", never "override the user's own rules".

SETUP
    pip install bleak
    python tools/claude_cli_bridge.py            # leave it running

    Then register the hook - see the settings.json snippet printed by
    `python tools/claude_cli_bridge.py --print-hook`.

ONE LINK AT A TIME
    A BLE peripheral accepts one central. Claude Desktop's Hardware Buddy and
    this daemon cannot both be connected; disconnect one before using the other.
"""

import argparse
import asyncio
import json
import os
import sys
import threading
import time
import uuid
from datetime import datetime
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer

# bleak is imported lazily, inside the daemon path only. --client and
# --print-hook do no Bluetooth at all, and the client runs as a hook on every
# tool call - it must not fail just because the daemon's dependency is missing.
BleakClient = None
BleakScanner = None


def _import_bleak():
    global BleakClient, BleakScanner
    try:
        from bleak import BleakClient as _C, BleakScanner as _S
    except ImportError:
        print("ERROR: bleak is not installed.  pip install bleak", file=sys.stderr)
        raise SystemExit(1)
    BleakClient, BleakScanner = _C, _S

# Nordic UART Service, as implemented by launcher/buddy.cpp.
NUS_SVC = "6e400001-b5a3-f393-e0a9-e50e24dcca9e"
NUS_RX = "6e400002-b5a3-f393-e0a9-e50e24dcca9e"   # daemon -> device (write)
NUS_TX = "6e400003-b5a3-f393-e0a9-e50e24dcca9e"   # device -> daemon (notify)

DEFAULT_PORT = 8787
DEFAULT_TIMEOUT = 45.0        # must stay under the hook's own timeout
SESSION_IDLE_S = 300          # a session is "open" if seen within this window
RUNNING_IDLE_S = 30           # ...and "running" if seen within this one
HEARTBEAT_S = 5.0

# The `entries` transcript feed. Both numbers mirror FEED_MAX / FEED_CHARS in
# launcher/buddy.h - the device truncates anyway, but sending pre-trimmed lines
# keeps the BLE payload short and makes what lands on screen predictable here.
FEED_MAX = 6
FEED_CHARS = 43

# Subscription rate limits (the 5-hour and 7-day windows).
#
# These are NOT available from any API: the Messages API's `usage` is
# per-request tokens, the Admin API covers organization API spend, and
# ~/.claude/stats-cache.json holds activity with no quota field. The only
# place Claude Code surfaces them is the JSON it pipes to a statusLine
# command - so the statusline script exports them here and this daemon
# forwards them to the device. See claude-buddy.md.
RATE_LIMITS_PATH = os.path.join(
    os.path.expanduser("~"), ".claude", "rate-limits.json"
)


def log(msg: str) -> None:
    print(f"[{datetime.now():%H:%M:%S}] {msg}", flush=True)


class Bridge:
    """Owns the BLE link and the protocol conversation."""

    def __init__(self, name_prefix: str, timeout: float):
        self.name_prefix = name_prefix
        self.timeout = timeout
        self.loop: asyncio.AbstractEventLoop | None = None
        self.client: BleakClient | None = None
        self.connected = False

        self._rx = bytearray()
        self._pending: dict[str, asyncio.Future] = {}
        self._write_lock = asyncio.Lock()

        # Session bookkeeping, derived from the hooks we see. The CLI gives us
        # no token counts, so those stay at zero and the device shows "---"
        # rather than a fabricated number.
        self._sessions: dict[str, float] = {}
        self._msg = "idle"
        self._prompt: dict | None = None
        self._feed: list[str] = []      # newest first, like the desktop's

    # --- connection ------------------------------------------------------

    async def run_forever(self):
        self.loop = asyncio.get_running_loop()
        while True:
            try:
                await self._connect_once()
            except Exception as exc:                    # noqa: BLE001
                log(f"BLE error: {exc}")
            self.connected = False
            self.client = None
            await asyncio.sleep(5)

    async def _find_device(self):
        # Match on the service UUID first - names are user-editable and this
        # device also advertises an HID keyboard service.
        dev = await BleakScanner.find_device_by_filter(
            lambda d, ad: (NUS_SVC in [u.lower() for u in (ad.service_uuids or [])])
            or (d.name or "").startswith(self.name_prefix),
            timeout=8.0,
        )
        return dev

    async def _connect_once(self):
        log("scanning...")
        dev = await self._find_device()
        if not dev:
            log(f"no device advertising {NUS_SVC[:8]}... or named {self.name_prefix}*")
            return

        log(f"connecting to {dev.name or dev.address}")
        async with BleakClient(dev) as client:
            self.client = client
            await client.start_notify(NUS_TX, self._on_notify)
            self.connected = True
            log("connected")

            # One-shot on connect: the device sets its RTC from this.
            off = -int(time.timezone if time.daylight == 0 else time.altzone)
            await self._send({"time": [int(time.time()), off]})

            while client.is_connected:
                await self._send_snapshot()
                await asyncio.sleep(HEARTBEAT_S)

        log("disconnected")

    # --- protocol --------------------------------------------------------

    def _on_notify(self, _sender, data: bytearray):
        self._rx.extend(data)
        while b"\n" in self._rx:
            line, _, rest = self._rx.partition(b"\n")
            self._rx = bytearray(rest)
            try:
                msg = json.loads(line.decode("utf-8").strip())
            except (UnicodeDecodeError, json.JSONDecodeError):
                continue
            self._handle(msg)

    def _handle(self, msg: dict):
        if msg.get("cmd") == "permission":
            fut = self._pending.pop(msg.get("id", ""), None)
            if fut and not fut.done():
                fut.set_result(msg.get("decision", ""))
        # Acks are informational; nothing here needs them.

    async def _send(self, obj: dict):
        if not self.client or not self.client.is_connected:
            return
        payload = (json.dumps(obj, separators=(",", ":")) + "\n").encode("utf-8")
        # Chunk to the negotiated MTU. The device reassembles on newline, so
        # splitting mid-object is fine - that is what the protocol expects.
        size = max(20, (getattr(self.client, "mtu_size", 23) or 23) - 3)
        async with self._write_lock:
            for i in range(0, len(payload), size):
                await self.client.write_gatt_char(
                    NUS_RX, payload[i:i + size], response=False
                )

    def _push_feed(self, mark: str, text: str) -> None:
        """Add a line to the transcript feed, newest first.

        `mark` flags the outcome, and deliberately marks only the exceptions:
        an approved call reads exactly like a desktop feed line, while a denial
        or an unanswered prompt stands out. The common case should not be
        decorated - if every line carries a symbol, none of them are read.
        """
        line = f"{datetime.now():%H:%M} {mark}{text}".strip()
        self._feed.insert(0, line[:FEED_CHARS])
        del self._feed[FEED_MAX:]

    @staticmethod
    def _rate_limits() -> dict | None:
        """Read the statusline's rate-limit export, or None if unavailable.

        Missing file is the normal case on a machine where no subscription
        session has rendered a status line yet, and on API-key sessions,
        which carry no `rate_limits` at all. Returns None rather than zeros
        so the device can say "unknown" instead of implying a full quota.
        """
        try:
            with open(RATE_LIMITS_PATH, "r", encoding="utf-8") as fh:
                d = json.load(fh)
        except (OSError, ValueError):
            return None

        captured = d.get("captured_at")
        if not isinstance(captured, (int, float)):
            return None

        now = int(time.time())
        out = {"age": max(0, now - int(captured))}
        for src, dst in (("five_hour", "h5"), ("seven_day", "d7")):
            pct = d.get(f"{src}_pct")
            reset = d.get(f"{src}_resets_at")
            if isinstance(pct, (int, float)):
                out[f"{dst}_pct"] = round(pct)
            if isinstance(reset, (int, float)):
                # Seconds remaining, resolved HERE rather than sending the
                # epoch: this host's clock is the one that agrees with the
                # server's window, so the device never has to be right about
                # the time to show a correct countdown.
                out[f"{dst}_in"] = max(0, int(reset) - now)

        # Only an age and nothing else means the file exists but carried no
        # usable window - not worth sending.
        return out if len(out) > 1 else None

    def _snapshot(self) -> dict:
        now = time.time()
        self._sessions = {k: v for k, v in self._sessions.items()
                          if now - v < SESSION_IDLE_S}
        running = sum(1 for v in self._sessions.values() if now - v < RUNNING_IDLE_S)
        snap = {
            "total": len(self._sessions),
            "running": running,
            "waiting": 1 if self._prompt else 0,
            "msg": self._msg[:60],
            # The CLI exposes no token usage. Reporting zero is honest; the
            # device shows "---" for it rather than inventing a number.
            "tokens": 0,
            "tokens_today": 0,
        }
        # Unlike the token counts, this one the CLI CAN populate honestly: the
        # daemon sees every gated tool call. Omitted entirely when empty, so
        # the device shows its "nothing yet" state rather than a blank list.
        if self._feed:
            snap["entries"] = list(self._feed)
        limits = self._rate_limits()
        if limits:
            snap["limits"] = limits
        if self._prompt:
            snap["prompt"] = self._prompt
        return snap

    async def _send_snapshot(self):
        await self._send(self._snapshot())

    # --- the bit the hook calls -----------------------------------------

    async def ask(self, tool: str, hint: str, session_id: str):
        """Returns 'allow', 'deny', or None for 'no opinion'."""
        self._sessions[session_id or "cli"] = time.time()
        label = f"{tool}: {hint}" if hint else tool

        if not self.connected:
            # Still worth recording. The feed is the history of what Claude has
            # been doing, and it should not have a hole in it covering the time
            # the device happened to be out of range.
            self._push_feed("? ", label)
            return None

        req_id = uuid.uuid4().hex[:12]
        fut: asyncio.Future = self.loop.create_future()
        self._pending[req_id] = fut

        self._prompt = {"id": req_id, "tool": tool, "hint": hint[:90]}
        self._msg = f"approve: {tool}"
        await self._send_snapshot()

        decision = ""   # bound before the try: the finally block reads it, and
                        # an unexpected exception must not turn into a NameError
                        # that hides the real one
        try:
            decision = await asyncio.wait_for(fut, timeout=self.timeout)
        except asyncio.TimeoutError:
            decision = ""
        finally:
            self._pending.pop(req_id, None)
            self._prompt = None
            self._msg = f"{tool}: {hint[:40]}" if hint else tool
            # Record the outcome BEFORE the snapshot goes out, so the message
            # that clears the prompt also carries the new feed line instead of
            # it waiting for the next heartbeat.
            self._push_feed({"once": "", "deny": "x "}.get(decision, "? "), label)
            await self._send_snapshot()

        # The device protocol only defines these two. Anything else - most
        # often a timeout because nobody pressed a button - is no opinion.
        if decision == "once":
            return "allow"
        if decision == "deny":
            return "deny"
        return None

    def note_activity(self, session_id: str, tool: str, hint: str):
        self._sessions[session_id or "cli"] = time.time()
        self._msg = f"{tool}: {hint[:40]}" if hint else tool


# --- hook input helpers --------------------------------------------------

def summarise(tool: str, tool_input: dict) -> str:
    """A one-line hint for a small round screen."""
    if not isinstance(tool_input, dict):
        return ""
    for key in ("command", "file_path", "path", "pattern", "url", "prompt"):
        val = tool_input.get(key)
        if isinstance(val, str) and val:
            return val
    return json.dumps(tool_input, separators=(",", ":"))[:90]


def hook_response(decision, reason: str) -> dict:
    """`decision` of None means "no opinion" - an empty object, so Claude Code
    applies its normal permission flow."""
    if decision is None:
        return {}
    return {
        "hookSpecificOutput": {
            "hookEventName": "PreToolUse",
            "permissionDecision": decision,
            "permissionDecisionReason": reason,
        }
    }


# --- HTTP front end ------------------------------------------------------

class Handler(BaseHTTPRequestHandler):
    bridge: Bridge = None          # set by serve()

    def log_message(self, *_args):
        pass                        # the daemon does its own logging

    def do_POST(self):             # noqa: N802
        length = int(self.headers.get("Content-Length") or 0)
        raw = self.rfile.read(length) if length else b"{}"
        try:
            hook_in = json.loads(raw.decode("utf-8"))
        except (UnicodeDecodeError, json.JSONDecodeError):
            hook_in = {}

        tool = hook_in.get("tool_name", "tool")
        hint = summarise(tool, hook_in.get("tool_input", {}))
        session = hook_in.get("session_id", "")

        try:
            fut = asyncio.run_coroutine_threadsafe(
                self.bridge.ask(tool, hint, session), self.bridge.loop
            )
            # Slightly longer than the bridge's own timeout so the inner
            # timeout is what fires, not this one.
            decision = fut.result(timeout=self.bridge.timeout + 10)
        except Exception as exc:                        # noqa: BLE001
            log(f"ask failed: {exc}")
            decision = None

        reason = {
            "allow": "Approved on the StopWatch",
            "deny": "Denied on the StopWatch",
        }.get(decision, "")
        log(f"{tool}: {decision or 'no opinion'}")

        body = json.dumps(hook_response(decision, reason)).encode("utf-8")
        self.send_response(200)
        self.send_header("Content-Type", "application/json")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


HOOK_SNIPPET = """\
Add to ~/.claude/settings.json (merge with any existing "hooks" block).

Start with a narrow matcher - Bash only - and widen it once you trust it.
Matching every tool means a button press for every file read.

{
  "hooks": {
    "PreToolUse": [
      {
        "matcher": "Bash",
        "hooks": [
          {
            "type": "http",
            "url": "http://127.0.0.1:%(port)d/pretooluse",
            "timeout": 60,
            "statusMessage": "Waiting for StopWatch..."
          }
        ]
      }
    ]
  }
}

If the http hook type does not behave as expected, use the command form
instead, which shells out to this same script in --client mode:

          {
            "type": "command",
            "command": "python %(script)s --client --port %(port)d",
            "timeout": 60
          }
"""


def run_client(port: int) -> int:
    """`command`-hook fallback: forward stdin to the daemon, print the reply."""
    import urllib.error
    import urllib.request

    raw = sys.stdin.read().encode("utf-8")
    req = urllib.request.Request(
        f"http://127.0.0.1:{port}/pretooluse",
        data=raw,
        headers={"Content-Type": "application/json"},
    )
    try:
        with urllib.request.urlopen(req, timeout=60) as resp:
            sys.stdout.write(resp.read().decode("utf-8"))
    except Exception:                                   # noqa: BLE001
        # Daemon down: emit no decision so the normal permission flow applies.
        # Emphatically not "escalate", which would override allow rules and
        # nag on every tool call whenever this daemon is not running.
        sys.stdout.write("{}")
    return 0


def serve(bridge: Bridge, port: int):
    Handler.bridge = bridge
    httpd = ThreadingHTTPServer(("127.0.0.1", port), Handler)
    threading.Thread(target=httpd.serve_forever, daemon=True).start()
    log(f"listening on http://127.0.0.1:{port}/pretooluse")


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--port", type=int, default=DEFAULT_PORT)
    ap.add_argument("--name-prefix", default="Claude",
                    help="advertised-name prefix to match (default: Claude)")
    ap.add_argument("--timeout", type=float, default=DEFAULT_TIMEOUT,
                    help="seconds to wait for a button press before escalating")
    ap.add_argument("--client", action="store_true",
                    help="one-shot mode for a 'command' hook; forwards stdin")
    ap.add_argument("--print-hook", action="store_true",
                    help="print the settings.json snippet and exit")
    args = ap.parse_args()

    if args.print_hook:
        print(HOOK_SNIPPET % {"port": args.port,
                              "script": str(__file__).replace("\\", "/")})
        return 0
    if args.client:
        return run_client(args.port)

    _import_bleak()
    bridge = Bridge(args.name_prefix, args.timeout)

    async def amain():
        serve(bridge, args.port)
        await bridge.run_forever()

    try:
        asyncio.run(amain())
    except KeyboardInterrupt:
        log("stopped")
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
