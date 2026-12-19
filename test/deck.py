#!/usr/bin/env python3
"""Drive Telpher over USB serial: type text, wait, print its screen.

    test/deck.py 'info\\r' @2 'ssh demo@test.rebex.net\\r' @8 ?

Each argument is typed as is (\\r Enter, \\x03 Ctrl+C...), except: @N waits N
seconds, ? prints the screen. The screen is always printed at the end.
Needs pyserial (part of the ESP-IDF environment). TAB5_PORT: another port.

How it fits: the Tab5's USB port shows up on the PC as a serial port, the same
one `idf.py monitor` uses. main/keyboard.c reads what arrives there as if it
were typed on the keyboard, and answers the byte Ctrl+T (0x14) with the
screen's text, one line per row with "|" in front, between "--- screen" and
"--- end". This works only while "typing over USB" is on and the screen is not
locked, and it is for testing on your own board: see CLAUDE.md.
"""
import os
import sys
import time

import serial

s = serial.Serial(os.environ.get("TAB5_PORT", "/dev/ttyACM0"), 115200, timeout=0.2)


def screen():
    """Asks the Tab5 for its screen (Ctrl+T) and prints the rows, without the empty ones at the end."""
    s.reset_input_buffer()
    s.write(b"\x14")
    buf, end = "", time.time() + 4
    while "--- end" not in buf and time.time() < end:
        buf += s.read(8192).decode(errors="replace")
    lines = [l[1:] for l in buf.replace("\r", "").split("\n") if l.startswith("|")]
    status = [l for l in buf.replace("\r", "").split("\n") if l.startswith("--- status ")]
    while lines and not lines[-1]:
        lines.pop()
    print("\n".join(lines), "\n" + "-" * 60, flush=True)
    if status:  # the status bar, each piece in [ ] (newer firmware only)
        print("status:", status[-1][len("--- status ") :], flush=True)


for a in sys.argv[1:]:
    if a.startswith("@"):
        time.sleep(float(a[1:]))
    elif a == "?":
        screen()
    else:
        # Slowly, a character at a time: the Tab5 reads them as key presses.
        for ch in a.encode().decode("unicode_escape"):
            s.write(ch.encode("latin-1"))
            time.sleep(0.01)
        time.sleep(0.4)
screen()
