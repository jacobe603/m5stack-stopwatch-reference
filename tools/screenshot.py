"""Capture the StopWatch's screen as a PNG, over USB serial.

The panel is a framebuffer panel - every draw lands in a 468x468 RGB565 buffer
in PSRAM - so the device can read its own pixels back and stream them out.
These are real device pixels, not a mock-up or a photograph.

    python tools/screenshot.py --port COM5 --out docs/img/shot-counter.png

Capture goes over SERIAL, not the device's Wi-Fi server, because that server
only runs while the SESSION LOGS app is open and could therefore only ever
photograph itself. Serial works on every screen, in every app, radio off.

DO NOT let pyserial assert DTR/RTS on this board. On the ESP32-S3's native
USB-Serial/JTAG those lines drive the boot straps and drop the chip into ROM
download mode instead of talking to the sketch - the same trap documented in
capture.py. Both lines are cleared before the port is opened.

The round display has no physical corners: the glass shows an inscribed circle
of radius ~233. By default the corners are written transparent so the image
matches what a person actually sees; pass --square to keep the raw buffer.

No third-party dependencies beyond pyserial - the PNG is written with zlib and
struct from the standard library.
"""

import argparse
import struct
import sys
import time
import zlib

import serial
from serial.tools import list_ports

TOKEN = b"SCREENSHOT\n"
HEADER_TIMEOUT_S = 5.0


def wait_for_port(port, timeout=15.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if any(p.device.upper() == port.upper() for p in list_ports.comports()):
            return True
        time.sleep(0.25)
    return False


def open_port(port, baud):
    """Open without touching DTR/RTS - see the module docstring."""
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = baud
    ser.timeout = 1.0
    ser.dtr = False
    ser.rts = False
    ser.open()
    return ser


def read_header(ser):
    """Scan output until the SCREENSHOT header line, skipping ordinary logs.

    Returns (width, height, fmt). The device sends its real dimensions and
    pixel order rather than us assuming - both have been wrong in this
    project's docs before, so the wire format carries them.
    """
    deadline = time.time() + HEADER_TIMEOUT_S
    line = bytearray()
    while time.time() < deadline:
        b = ser.read(1)
        if not b:
            continue
        if b == b"\n":
            text = bytes(line).decode("utf-8", errors="replace").strip()
            line.clear()
            parts = text.split()
            if len(parts) >= 4 and parts[0] == "SCREENSHOT":
                if parts[3] not in ("rgb565le", "rgb565be"):
                    raise RuntimeError("unexpected pixel format: %s" % parts[3])
                return int(parts[1]), int(parts[2]), parts[3]
        else:
            line += b
            if len(line) > 400:
                line.clear()
    raise RuntimeError(
        "no SCREENSHOT header within %.0fs.\n"
        "  The sketch may predate screenshot support, or the board may be in\n"
        "  ROM download mode (flashing green LED) - short-press the power\n"
        "  button and retry." % HEADER_TIMEOUT_S
    )


def read_exact(ser, n, stall_s=8.0, progress=False):
    """Read exactly n bytes, giving up only on a genuine stall.

    Bounded by silence rather than by a total deadline: reading the panel row
    by row is not always fast, and a fixed budget turns "slower than I
    guessed" into an indistinguishable failure. If bytes are still arriving,
    keep going; if nothing arrives for `stall_s`, something is actually wrong.
    """
    buf = bytearray()
    last_progress = time.time()
    started = last_progress
    while len(buf) < n:
        chunk = ser.read(n - len(buf))
        if chunk:
            buf += chunk
            last_progress = time.time()
            if progress:
                pct = 100 * len(buf) // n
                print("\r  %3d%%  (%d/%d bytes)" % (pct, len(buf), n),
                      end="", file=sys.stderr, flush=True)
        elif time.time() - last_progress > stall_s:
            break
    if progress:
        print("", file=sys.stderr)
    if len(buf) != n:
        raise RuntimeError(
            "short read: got %d of %d bytes after %.1fs (stalled %.1fs).\n"
            "  Another task may be writing to the same serial port mid-dump -\n"
            "  the BLE callbacks log to Serial from their own task, so a live\n"
            "  Claude buddy link can interleave text into the pixel stream."
            % (len(buf), n, time.time() - started, stall_s)
        )
    return bytes(buf)


# RGB565 -> 8-bit lookup tables. Built once; a per-pixel shift/multiply in
# Python costs seconds over 219k pixels.
_R5 = [(i * 255) // 31 for i in range(32)]
_G6 = [(i * 255) // 63 for i in range(64)]


def to_rgba_rows(data, w, h, circle, big_endian):
    """RGB565 -> list of RGBA scanlines.

    Byte order comes from the device's header, never assumed: this panel's
    framebuffer is big-endian, and decoding it the other way yields a
    perfectly plausible picture with the red and green channels wrong.
    """
    cx = cy = (w - 1) / 2.0
    r = min(w, h) / 2.0
    r2 = r * r
    rows = []
    for y in range(h):
        base = y * w * 2
        out = bytearray()
        dy = y - cy
        dy2 = dy * dy
        for x in range(w):
            b0 = data[base + 2 * x]
            b1 = data[base + 2 * x + 1]
            v = (b0 << 8) | b1 if big_endian else b0 | (b1 << 8)
            out += bytes((_R5[(v >> 11) & 0x1F], _G6[(v >> 5) & 0x3F], _R5[v & 0x1F]))
            if circle:
                dx = x - cx
                out += b"\xff" if (dx * dx + dy2) <= r2 else b"\x00"
            else:
                out += b"\xff"
        rows.append(bytes(out))
    return rows


def write_png(path, w, h, rows):
    """Minimal RGBA PNG writer (colour type 6), stdlib only."""
    raw = b"".join(b"\x00" + row for row in rows)   # filter byte 0 per scanline

    def chunk(tag, payload):
        body = tag + payload
        return (
            struct.pack(">I", len(payload))
            + body
            + struct.pack(">I", zlib.crc32(body) & 0xFFFFFFFF)
        )

    png = b"\x89PNG\r\n\x1a\n"
    png += chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 6, 0, 0, 0))
    png += chunk(b"IDAT", zlib.compress(raw, 9))
    png += chunk(b"IEND", b"")
    with open(path, "wb") as fh:
        fh.write(png)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True, help="e.g. COM5")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--out", default="screenshot.png")
    ap.add_argument(
        "--square",
        action="store_true",
        help="keep the raw square buffer; by default the corners, which the "
             "round glass does not physically show, are made transparent",
    )
    args = ap.parse_args()

    if not wait_for_port(args.port):
        print("ERROR: %s never appeared" % args.port, file=sys.stderr)
        return 1

    try:
        ser = open_port(args.port, args.baud)
    except serial.SerialException as exc:
        print("ERROR: could not open %s: %s" % (args.port, exc), file=sys.stderr)
        return 1

    try:
        ser.reset_input_buffer()
        ser.write(TOKEN)
        ser.flush()

        w, h, fmt = read_header(ser)
        t0 = time.time()
        data = read_exact(ser, w * h * 2, progress=True)
        print("  read %d bytes in %.1fs" % (len(data), time.time() - t0),
              file=sys.stderr)
    except (RuntimeError, serial.SerialException) as exc:
        print("ERROR: %s" % exc, file=sys.stderr)
        return 2
    finally:
        ser.close()

    rows = to_rgba_rows(data, w, h, circle=not args.square,
                        big_endian=(fmt == "rgb565be"))
    write_png(args.out, w, h, rows)
    print("saved %s (%dx%d, %s)" % (args.out, w, h, fmt))
    return 0


if __name__ == "__main__":
    sys.exit(main())
