"""Copy the shot counter's session CSVs off the StopWatch over USB serial.

    python tools/pulllogs.py --port COM7                # list the files
    python tools/pulllogs.py --port COM7 --latest       # copy the newest one
    python tools/pulllogs.py --port COM7 --all --out logs/
    python tools/pulllogs.py --port COM7 --file /shots-20261120-1530.csv
    python tools/pulllogs.py --port COM7 --ble --stdout # the GoPro link log

The SESSION LOGS app serves the same files over Wi-Fi, but only on the network
in config.h - which a rink does not have. USB needs nothing configured and
works in every app, so it is the export path that always works.

Wire format (launcher/logfile.h):
    LOGLIST           -> "LOGLIST <n>", n lines "<path> <bytes>", "LOGEND"
    LOGCAT <path>     -> "LOGFILE <path> <bytes>", exactly <bytes> bytes, "LOGEND"

DO NOT let pyserial assert DTR/RTS - on this board's native USB-Serial/JTAG
that drops the chip into ROM download mode. Same trap as capture.py and
screenshot.py; both lines are cleared before the port is opened.

The newest file is picked by NAME, not timestamp: sessions are named
/shots-YYYYMMDD-HHMM[-n].csv in local time, so names sort chronologically and
FAT modification times (which this board does not set reliably) are not used.
"""

import argparse
import os
import sys
import time

import serial
from serial.tools import list_ports

LINE_TIMEOUT_S = 5.0


def wait_for_port(port, timeout=15.0):
    deadline = time.time() + timeout
    while time.time() < deadline:
        if any(p.device.upper() == port.upper() for p in list_ports.comports()):
            return True
        time.sleep(0.25)
    return False


def open_port(port):
    ser = serial.Serial()
    ser.port = port
    ser.baudrate = 115200
    ser.timeout = 0.5
    ser.dtr = False
    ser.rts = False
    ser.open()
    return ser


def read_line(ser, deadline):
    line = bytearray()
    while time.time() < deadline:
        b = ser.read(1)
        if not b:
            continue
        if b == b"\n":
            return bytes(line).decode("utf-8", errors="replace").rstrip("\r")
        line += b
    raise RuntimeError("timed out waiting for the device to answer.\n"
                       "  Is the sketch new enough to have LOGLIST/LOGCAT? Is the board in\n"
                       "  download mode (flashing green LED)? Short-press power and retry.")


def wait_for(ser, prefix):
    """Skip ordinary log lines until one starting with `prefix`."""
    deadline = time.time() + LINE_TIMEOUT_S
    while True:
        line = read_line(ser, deadline)
        if line.startswith(prefix):
            return line


def list_files(ser):
    ser.reset_input_buffer()
    ser.write(b"LOGLIST\n")
    head = wait_for(ser, "LOGLIST ")
    files = []
    deadline = time.time() + LINE_TIMEOUT_S
    while True:
        line = read_line(ser, deadline)
        if line == "LOGEND":
            break
        parts = line.rsplit(" ", 1)
        if len(parts) == 2 and parts[0].startswith("/") and parts[1].isdigit():
            files.append((parts[0], int(parts[1])))
        # anything else is a log line from another task; ignore it
    expected = int(head.split()[1])
    if len(files) != expected:
        print("warning: device said %d files, read %d" % (expected, len(files)), file=sys.stderr)
    return sorted(files, key=lambda f: session_key(f[0]))


def session_key(path):
    """Chronological order for /shots-YYYYMMDD-HHMM[-n].csv.

    Plain string order is wrong for the same-minute suffix: "-1530-2.csv"
    sorts BEFORE "-1530.csv" because '-' < '.', which would make --latest
    pick the older file of two sessions started in the same minute.
    """
    stem = path.rsplit(".", 1)[0]
    parts = stem.split("-")
    if len(parts) == 4 and parts[3].isdigit():      # shots, date, time, n
        return ("-".join(parts[:3]), int(parts[3]))
    return (stem, 0)


def fetch(ser, path):
    ser.reset_input_buffer()
    ser.write(("LOGCAT %s\n" % path).encode())
    head = wait_for(ser, "LOGFILE ")
    parts = head.split()
    if parts[1] == "ERR":
        raise RuntimeError("device could not open %s" % path)
    size = int(parts[2])
    data = bytearray()
    last = time.time()
    while len(data) < size:
        chunk = ser.read(size - len(data))
        if chunk:
            data += chunk
            last = time.time()
        elif time.time() - last > LINE_TIMEOUT_S:
            raise RuntimeError("short read: %d of %d bytes" % (len(data), size))
    return bytes(data)


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--port", required=True)
    g = ap.add_mutually_exclusive_group()
    g.add_argument("--latest", action="store_true", help="copy the newest session")
    g.add_argument("--all", action="store_true", help="copy every session")
    g.add_argument("--file", help="copy this path, e.g. /shots-20261120-1530.csv")
    g.add_argument("--ble", action="store_true",
                   help="copy the GoPro link log (/ble.log, and /ble-old.log if present)")
    ap.add_argument("--out", default=".", help="directory to write into (default: here)")
    ap.add_argument("--stdout", action="store_true", help="print the file instead of saving")
    args = ap.parse_args()

    if not wait_for_port(args.port):
        sys.exit("port %s not found" % args.port)
    ser = open_port(args.port)
    try:
        files = list_files(ser)
        # --latest / --all mean SESSIONS; the link log lives beside them.
        sessions = [f for f in files if f[0].startswith("/shots-")]
        if not (args.latest or args.all or args.file or args.ble):
            for path, size in files:
                print("%8d  %s" % (size, path))
            print("%d file(s)" % len(files))
            return
        if args.file:
            wanted = [args.file]
        elif args.ble:
            present = {p for p, _ in files}
            # Old first, so --stdout prints the log in time order.
            wanted = [p for p in ("/ble-old.log", "/ble.log") if p in present]
            if not wanted:
                sys.exit("no link log on the device (it starts with this firmware's first boot)")
        elif args.latest:
            wanted = [sessions[-1][0]] if sessions else []
        else:
            wanted = [p for p, _ in sessions]
        if not wanted:
            sys.exit("no session files on the device")
        os.makedirs(args.out, exist_ok=True)
        for path in wanted:
            data = fetch(ser, path)
            if args.stdout:
                sys.stdout.write(data.decode("utf-8", errors="replace"))
                continue
            dest = os.path.join(args.out, path.lstrip("/"))
            with open(dest, "wb") as f:
                f.write(data)
            print("saved %s (%d bytes)" % (dest, len(data)))
    finally:
        ser.close()


if __name__ == "__main__":
    main()
