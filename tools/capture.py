"""Capture serial output from the StopWatch for a bounded time and print it.

The StopWatch uses the ESP32-S3 native USB-Serial/JTAG, so the COM port
disappears and re-enumerates across a reset. This script waits for the port to
appear, opens it, and reads for a fixed number of seconds.

Usage:
    python tools/capture.py --port COM7 --seconds 20
    python tools/capture.py --port COM7 --seconds 20 --out capture.txt

DO NOT use --reset on this board. On the ESP32-S3 native USB-Serial/JTAG,
toggling DTR/RTS drives the boot straps and drops the chip into ROM download
mode (green LED flashing) instead of restarting the app. Once there, nothing
you send over USB gets it out - esptool's "hard reset via RTS pin" puts it
straight back. The only reliable recovery is a SHORT PRESS OF THE POWER BUTTON.

The flag is kept only because it is the correct behaviour on boards with a
CP210x/CH340 USB-UART bridge, which this one does not have.
"""

import argparse
import sys
import time

import serial
from serial.tools import list_ports


def wait_for_port(port, timeout=15.0):
    """Block until `port` shows up in the device list."""
    deadline = time.time() + timeout
    while time.time() < deadline:
        if any(p.device.upper() == port.upper() for p in list_ports.comports()):
            return True
        time.sleep(0.25)
    return False


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--port", required=True, help="e.g. COM7")
    ap.add_argument("--baud", type=int, default=115200)
    ap.add_argument("--seconds", type=float, default=20.0)
    ap.add_argument("--out", default=None, help="also write the capture to this file")
    ap.add_argument("--reset", action="store_true",
                    help="DANGER on this board: pulses DTR/RTS, which drops the "
                         "ESP32-S3 USB-Serial/JTAG into download mode instead of "
                         "restarting. Short-press the power button instead.")
    args = ap.parse_args()

    if args.reset:
        print("WARNING: --reset drives DTR/RTS. On the StopWatch's native "
              "USB-Serial/JTAG that enters ROM download mode (green LED "
              "flashing), not an app restart. Short-press the power button "
              "to recover.", file=sys.stderr)

    if not wait_for_port(args.port):
        print("ERROR: %s never appeared" % args.port, file=sys.stderr)
        return 1

    # CRITICAL: pyserial asserts DTR and RTS when it opens a port. On this
    # board's native USB-Serial/JTAG those lines request the ROM bootloader, so
    # merely opening the port the normal way kicks the chip into download mode
    # and you capture nothing. Build the port unopened, clear both lines, then
    # open.
    ser = serial.Serial()
    ser.port = args.port
    ser.baudrate = args.baud
    ser.timeout = 0.2
    ser.dtr = False
    ser.rts = False
    try:
        ser.open()
    except serial.SerialException as exc:
        print("ERROR: could not open %s: %s" % (args.port, exc), file=sys.stderr)
        return 1

    if args.reset:
        # Classic esp32 auto-reset wiggle. Harmless on USB-Serial/JTAG.
        ser.setDTR(False)
        ser.setRTS(True)
        time.sleep(0.1)
        ser.setRTS(False)
        time.sleep(0.1)

    ser.reset_input_buffer()

    chunks = []
    deadline = time.time() + args.seconds

    # Survive the port vanishing. This board's USB-Serial/JTAG is provided by
    # the ESP32-S3 itself, so a reset takes the COM port down with it and any
    # held handle dies. That matters because the interesting output is the boot
    # banner, which only exists if you are already capturing when the board
    # restarts. So: on a drop, wait for the port to come back and carry on
    # until the time budget runs out.
    while time.time() < deadline:
        try:
            data = ser.read(4096)
        except (serial.SerialException, OSError):
            print("\n[port dropped - waiting for it to come back]", file=sys.stderr)
            try:
                ser.close()
            except Exception:
                pass
            if not wait_for_port(args.port, timeout=max(0.0, deadline - time.time())):
                break
            try:
                ser.open()
                ser.reset_input_buffer()
            except (serial.SerialException, OSError):
                break
            continue

        if data:
            text = data.decode("utf-8", errors="replace")
            chunks.append(text)
            sys.stdout.write(text)
            sys.stdout.flush()

    try:
        ser.close()
    except Exception:
        pass

    if args.out:
        with open(args.out, "w", encoding="utf-8") as fh:
            fh.write("".join(chunks))
        print("\n[saved to %s]" % args.out)

    if not chunks:
        print("\n[no data received]\n"
              "  Two very different causes, so check which one this is:\n"
              "  1. The sketch is RUNNING NORMALLY and simply has nothing to say.\n"
              "     The launcher prints only from setup(), so a board that booted\n"
              "     before you attached is silent forever. Restart it while this\n"
              "     script is running - the capture now survives the port drop.\n"
              "  2. The board is in ROM download mode - FLASHING GREEN LED. Uploads\n"
              "     still succeed there, which makes it look like the sketch is fine\n"
              "     when it never runs. Fix: SHORT-PRESS THE POWER BUTTON.\n"
              "  Do not use --reset; it puts the board back into download mode.",
              file=sys.stderr)
        return 2
    return 0


if __name__ == "__main__":
    sys.exit(main())
