#!/usr/bin/env python3
"""Drive the cyberdeck over USB serial: type text, wait, print its screen.

    test/deck.py 'info\\r' @2 'ssh demo@test.rebex.net\\r' @8 ?

Each argument is typed as is (\\r Enter, \\x03 Ctrl+C...), except: @N waits N
seconds, ? prints the screen. The screen is always printed at the end.
Needs pyserial (part of the ESP-IDF environment). TAB5_PORT: another port.
"""
import os
import sys
import time

import serial

s = serial.Serial(os.environ.get("TAB5_PORT", "/dev/ttyACM0"), 115200, timeout=0.2)


def screen():
    s.reset_input_buffer()
    s.write(b"\x14")
    buf, end = "", time.time() + 4
    while "--- end" not in buf and time.time() < end:
        buf += s.read(8192).decode(errors="replace")
    lines = [l[1:] for l in buf.replace("\r", "").split("\n") if l.startswith("|")]
    while lines and not lines[-1]:
        lines.pop()
    print("\n".join(lines), "\n" + "-" * 60, flush=True)


for a in sys.argv[1:]:
    if a.startswith("@"):
        time.sleep(float(a[1:]))
    elif a == "?":
        screen()
    else:
        for ch in a.encode().decode("unicode_escape"):
            s.write(ch.encode("latin-1"))
            time.sleep(0.01)
        time.sleep(0.4)
screen()
