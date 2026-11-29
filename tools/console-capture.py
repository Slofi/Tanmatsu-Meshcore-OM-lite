#!/usr/bin/env python3
"""Capture the Tanmatsu P4 console to a file without resetting the P4.

Usage: tools/console-capture.py <logfile> [minutes] [port]

- DTR and RTS are set False BEFORE the port opens: a DTR pulse resets the P4.
- One reader per port only (two readers split the bytes into garbage).
- Waits up to 60 s for the port to appear (the P4 tty exists only while an app
  runs, not in BadgeLink mode), reopens if the device re-enumerates (reboot),
  and stamps each line with the host wall clock.
"""
import os
import sys
import time

import serial

DEFAULT_PORT = ("/dev/serial/by-id/"
                "usb-Espressif_USB_JTAG_serial_debug_unit_30:ED:A0:E0:F2:91-if00")


def open_port(path):
    s = serial.Serial()
    s.port = path
    s.baudrate = 115200
    s.timeout = 0.5
    s.dtr = False
    s.rts = False
    s.open()
    return s


def main():
    if len(sys.argv) < 2:
        print(__doc__)
        return 2
    log = sys.argv[1]
    minutes = float(sys.argv[2]) if len(sys.argv) > 2 else 60.0
    port = sys.argv[3] if len(sys.argv) > 3 else DEFAULT_PORT
    end = time.time() + minutes * 60
    buf = b""
    with open(log, "ab", buffering=0) as out:
        out.write(f"### capture start {time.strftime('%F %T')} port={port}\n".encode())
        while time.time() < end:
            if not os.path.exists(port):
                time.sleep(0.5)
                continue
            try:
                s = open_port(port)
            except (serial.SerialException, OSError) as e:
                out.write(f"### open failed: {e}\n".encode())
                time.sleep(1)
                continue
            out.write(f"### opened {time.strftime('%T')}\n".encode())
            try:
                while time.time() < end:
                    data = s.read(4096)
                    if not data:
                        continue
                    buf += data
                    while b"\n" in buf:
                        line, buf = buf.split(b"\n", 1)
                        out.write(time.strftime("%T ").encode() + line + b"\n")
            except (serial.SerialException, OSError) as e:
                out.write(f"### port lost {time.strftime('%T')}: {e}\n".encode())
            finally:
                try:
                    s.close()
                except Exception:
                    pass
        if buf:
            out.write(time.strftime("%T ").encode() + buf + b"\n")
        out.write(f"### capture end {time.strftime('%F %T')}\n".encode())
    return 0


if __name__ == "__main__":
    sys.exit(main())
