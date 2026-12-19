#!/usr/bin/env python3
"""Refuse a commit that holds words from a private list.

The list is one word per line (empty lines and lines starting with # are
skipped) and lives OUTSIDE the repository: ~/.config/tab5/private-words, or
the file named in TAB5_PRIVATE_WORDS. Without the file the check passes, so
contributors need nothing.

  private_words.py FILE...          check the content of these files
  private_words.py --message FILE   check a commit message (commit-msg stage)

Matching ignores case. The word that matched is never printed, only the
place: the list would end up in terminal logs and CI output otherwise.

How it fits: .pre-commit-config.yaml runs this as the hooks "private-words"
(on the files of a commit) and "private-words-message" (on its message). It
backs up the rule in CLAUDE.md that this public repository holds no
addresses, network names or other personal details. gitleaks, another hook,
looks for keys and passwords.
"""

import os
import sys
from pathlib import Path

DEFAULT = "~/.config/tab5/private-words"


def load_words():
    """The private words as lowercase bytes, or None if there is no list."""
    path = Path(os.environ.get("TAB5_PRIVATE_WORDS") or DEFAULT).expanduser()
    if not path.is_file():
        print(f"private-words: no list at {path.name}, check skipped")
        return None
    words = []
    for line in path.read_text(encoding="utf-8", errors="replace").splitlines():
        line = line.strip().lower()
        if line and not line.startswith("#"):
            words.append(line.encode())
    return words


def check_text(label, data, words):
    """Print one line per place with a hit; return how many."""
    hits = 0
    for number, line in enumerate(data.lower().splitlines(), 1):
        if any(w in line for w in words):
            print(f"{label}:{number}: contains a word from the private list")
            hits += 1
    return hits


def main(argv):
    """Checks the files (or the commit message); 1 if any held a private word, else 0."""
    message = argv[:1] == ["--message"]
    paths = argv[1:] if message else argv
    words = load_words()
    if not words:
        return 0
    hits = 0
    for name in paths:
        try:
            data = Path(name).read_bytes()
        except OSError:
            continue  # deleted or unreadable: nothing to scan
        if b"\0" in data[:8192]:
            continue  # binary
        if message:  # git drops the lines that start with #, so they don't count
            data = b"\n".join(l for l in data.splitlines() if not l.startswith(b"#"))
        label = "commit message" if message else name
        # A file name can give the secret away as well: it is then not printed.
        if not message and any(w in name.lower().encode() for w in words):
            print("a file name contains a word from the private list (name not shown)")
            hits += 1
            label = "(file with a private name)"
        hits += check_text(label, data, words)
    return 1 if hits else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv[1:]))
