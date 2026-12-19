#!/usr/bin/env bash
# Test main/manifest.c on the PC: a genuine update is accepted, and nothing else. Also
# main/trial_rule.h: which failures send a new version back.
# Uses a throw-away key and tools/publish.py's own signing code.
# So the same manifest text that publishing makes is what the test checks: the
# PC signs as publish.py would, and test/update_test.c reads it with main/manifest.c.
# Needs libsodium's headers from a firmware build (managed_components/) and the
# PC's libsodium library (Debian/Ubuntu: libsodium23).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; l="$here/.."; b="$(mktemp -d)"; trap 'rm -rf "$b"' EXIT
na="$l/managed_components/esphome__libsodium"
# Plain char is unsigned on the ESP32-P4 and signed on a PC: test it the way the board has it.
gcc -funsigned-char -O1 -g -Wall -Wextra -fsanitize=address,undefined -I"$l/main" -I"$na/port_include" -I"$na/port_include/sodium" \
    -I"$na/libsodium/src/libsodium/include" -I"$na/libsodium/src/libsodium/include/sodium" \
    "$here/update_test.c" "$l/main/manifest.c" -l:libsodium.so.23 -o "$b/t"
openssl genpkey -algorithm ed25519 -out "$b/key"; openssl genpkey -algorithm ed25519 -out "$b/other"
openssl pkey -in "$b/key" -pubout -outform DER | tail -c 32 > "$b/pub"
python3 - "$l/tools" "$b" <<'P'
import pathlib, sys
sys.path.insert(0, sys.argv[1]); import publish
b = pathlib.Path(sys.argv[2]); publish.CONFIG = b
for out, key in (("good", "key"), ("forged", "other")):
    (b / out).write_bytes(publish.signed_manifest(b"x" * 5000, "20261218.204512", "fix the status bar", b / key))
P
"$b/t" "$b/pub" "$b/good" "$b/forged"
