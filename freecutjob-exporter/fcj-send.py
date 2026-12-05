#!/usr/bin/env python3
"""Send a Freecut Job (.fcj) to the cutter over its USB serial port.

Stand-in for the ESP32 bridge: checks the file, strips the header and
streams the HPGL body at 9600 baud with XON/XOFF flow control.

Before sending: power on the cutter (it homes), make sure the keypad
language is HPGL, and load the mat with Load Paper.

    fcj-send.py star.fcj                # auto-detects the port
    fcj-send.py star.fcj --port /dev/ttyUSB0
"""

from __future__ import annotations

import argparse
import glob
import hashlib
import json
import sys
import time

import serial

STEPS_PER_INCH = 400
MAX_Y = 4800  # carriage travel; Y=0 is the home on the right


def read_job(path: str) -> tuple[dict, bytes]:
    data = open(path, "rb").read()
    head, sep, body = data.partition(b"\n")
    if not sep or not head.startswith(b"FCJ1 ") or not head.rstrip(b"\r").endswith(b";"):
        sys.exit(f"error: {path} is not an FCJ1 file")
    meta = json.loads(head[5:].rstrip(b"\r")[:-1])
    if len(body) != meta["body_bytes"]:
        sys.exit(f"error: body is {len(body)} bytes but the header says {meta['body_bytes']}: file is truncated or edited")
    if "body_sha256" in meta and hashlib.sha256(body).hexdigest() != meta["body_sha256"]:
        sys.exit("error: body checksum does not match the header: file is corrupt or edited")
    return meta, body


def find_port() -> str:
    ports = sorted(glob.glob("/dev/ttyUSB*") + glob.glob("/dev/ttyACM*"))
    if len(ports) != 1:
        found = ", ".join(ports) or "none"
        sys.exit(f"error: can't pick a serial port automatically (found: {found}); pass --port")
    return ports[0]


def main() -> int:
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("job")
    ap.add_argument("--port", help="serial device (default: the only /dev/ttyUSB* or /dev/ttyACM*)")
    ap.add_argument("--baud", type=int, default=9600)
    ap.add_argument("-y", "--yes", action="store_true", help="don't wait for Enter before cutting")
    args = ap.parse_args()

    meta, body = read_job(args.job)
    x0, y0, x1, y1 = meta["bounds"]
    s = STEPS_PER_INCH
    print(f"job       {meta['name']}")
    print(f"size      {(y1-y0)/s:.2f} x {(x1-x0)/s:.2f} in (across x along), "
          f"{(MAX_Y-y1)/s:.2f} in from the left edge, {x0/s:.2f} in from the leading edge")
    print(f"settings  speed {meta['speed']}, pressure {meta['pressure']}; "
          f"cut length {meta['cut_steps']/s:.1f} in")

    port = args.port or find_port()
    if not args.yes:
        input(f"\nMat loaded and machine in HPGL mode? Press Enter to cut on {port}, Ctrl+C to cancel. ")

    ser = serial.Serial()
    ser.port, ser.baudrate, ser.xonxoff, ser.timeout = port, args.baud, True, 1
    ser.dtr = ser.rts = False  # don't twitch the control lines on open
    ser.open()
    try:
        lines = body.splitlines(keepends=True)
        start = time.monotonic()
        tty = sys.stdout.isatty()
        next_pct = 25
        for i, line in enumerate(lines, 1):
            ser.write(line)
            if tty:  # redraw one line in a terminal
                if i % 20 == 0 or i == len(lines):
                    print(f"\rsent {i}/{len(lines)} lines", end="", flush=True)
            elif i * 100 >= next_pct * len(lines):  # plain lines when captured
                print(f"sent {next_pct}% ({i}/{len(lines)} lines)", flush=True)
                next_pct += 25
        ser.flush()  # wait for the OS to drain its buffer; XOFF pauses this too
        print(f"{chr(10) if tty else ''}all data sent in {time.monotonic()-start:.0f} s; "
              "the cutter finishes its queued moves on its own")
    except KeyboardInterrupt:
        print("\nstopped sending. Press Stop on the cutter to abandon the moves it already has.")
        return 130
    finally:
        ser.close()
    return 0


if __name__ == "__main__":
    sys.exit(main())
