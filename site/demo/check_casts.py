#!/usr/bin/env python3
"""Replays every frame of site/casts/*.json: checks size and privacy.

  python3 site/demo/check_casts.py [-v] [FILE...]    (-v prints some frames as text)
Standard library only.

The recordings are made on somebody's own computer (site/demo/record.sh), and
anything that was on that screen for a moment ends up on the public web page.
So every frame is rebuilt as text and searched for this computer's user and
host name, home folder, e-mail-like text and IP addresses. A recording must
also stay small and last 10 to 14.5 seconds. CI's job "site" runs this.
"""
import getpass
import gzip
import json
import re
import socket
import subprocess
import sys
from pathlib import Path

root = Path(__file__).resolve().parent.parent
files = [Path(a) for a in sys.argv[1:] if a != "-v"] or sorted((root / "casts").glob("*.json"))
verbose = "-v" in sys.argv
# What would give away the machine the recording was made on.
words = {subprocess.run(["whoami"], capture_output=True, text=True).stdout.strip(),
         subprocess.run(["hostname"], capture_output=True, text=True).stdout.strip(),
         getpass.getuser(), socket.gethostname(), str(Path.home()), "/tmp", "/home", "wsl", "microsoft"}  # noqa: S108 words to look for, not a file
words = {w.lower() for w in words if w}
mail = re.compile(r"[\w.+-]+@[\w.-]+")
ip = re.compile(r"\b\d{1,3}(\.\d{1,3}){3}\b|[0-9a-f]{0,4}(:[0-9a-f]{0,4}){3,}")
bad = 0

def screens(d):
    """Yields (ms, rows of text) for every frame: each frame only has the cells that changed."""
    rows, cols = d["rows"], d["cols"]
    g = [[" "] * cols for _ in range(rows)]
    for ms, _cur, cells in d["frames"]:
        for r, c, t, _fg, _bgc, _a in cells:
            for i, ch in enumerate(t): g[r][c + i] = ch
        yield ms, ["".join(x) for x in g]

for f in files:
    raw = f.read_bytes()
    d = json.loads(raw)
    gz = len(gzip.compress(raw, 9))
    problems = []
    if len(raw) > 100_000 or gz > 20_000: problems.append("too big")
    if not 10_000 <= d["ms"] <= 14_500: problems.append(f"length {d['ms']} ms")
    chars, last, n = set(), None, 0
    for ms, s in screens(d):
        n += 1; last = s
        text = "\n".join(s)
        chars |= set(text)
        low = text.lower()
        for w in words:
            if w in low: problems.append(f"{ms} ms: contains {w!r}")
        for m in mail.findall(text):
            if m != "user@host" and not m.startswith("user@host"): problems.append(f"{ms} ms: mail {m!r}")
        if ip.search(text): problems.append(f"{ms} ms: address {ip.search(text).group()!r}")
        if verbose and n in (1, ) : pass
    if len(set(map(len, last))) != 1 or len(last) != d["rows"]: problems.append("size")
    print(f"{f.name}: {d['cols']}x{d['rows']} font {d['font']} {len(d['frames'])} frames {d['ms']} ms raw {len(raw)} gz {gz}",
          "OK" if not problems else problems[:5])
    bad += bool(problems)
    if verbose:
        print("\n".join(l.rstrip() for l in last).rstrip()); print("-" * 20)
    f.with_suffix(".chars").write_text("") if False else None
    print("   non-ASCII:", "".join(sorted(c for c in chars if ord(c) > 126)) or "none")
sys.exit(1 if bad else 0)
