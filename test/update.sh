#!/usr/bin/env bash
# Test main/manifest.c on the PC: a genuine update is accepted, and nothing else. Also
# main/trial_rule.h: which failures send a new version back. And main/update.c,
# which fetches, checks and installs updates and runs the trial (test/update_unit.c).
# And main/vpn.c, the WireGuard tunnel (test/vpn_unit.c), and main/main.c, the start-up
# order (test/main_unit.c), which need libsodium too.
# Uses a throw-away key and tools/publish.py's own signing code.
# So the same manifest text that publishing makes is what the test checks: the
# PC signs as publish.py would, and test/update_test.c reads it with main/manifest.c.
# Also checks how publish.py compares sdkconfig with sdkconfig.defaults.
# Needs libsodium's headers from a firmware build (managed_components/) and the
# PC's libsodium library (Debian/Ubuntu: libsodium23).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; l="$here/.."; b="$(mktemp -d)"; trap 'rm -rf "$b"' EXIT
na="$l/managed_components/esphome__libsodium"
sodium=(-I"$na/port_include" -I"$na/port_include/sodium" -I"$na/libsodium/src/libsodium/include" -I"$na/libsodium/src/libsodium/include/sodium")
# Plain char is unsigned on the ESP32-P4 and signed on a PC: test it the way the board has it.
cc=(gcc -funsigned-char -O1 -g -Wall -Wextra "-fsanitize=address,undefined")
"${cc[@]}" -I"$l/main" "${sodium[@]}" "$here/update_test.c" "$l/main/manifest.c" -l:libsodium.so.23 -o "$b/t"
openssl genpkey -algorithm ed25519 -out "$b/key"; openssl genpkey -algorithm ed25519 -out "$b/other"
openssl pkey -in "$b/key" -pubout -outform DER | tail -c 32 > "$b/pub"
openssl pkey -in "$b/key" -outform DER | tail -c 32 > "$b/seed" # the private half, for update_unit.c to sign with
mkdir "$b/key.h"
python3 - "$l/tools" "$b" <<'P'
import pathlib, sys
sys.path.insert(0, sys.argv[1]); import publish
b = pathlib.Path(sys.argv[2]); publish.CONFIG = b
for out, key in (("good", "key"), ("forged", "other")):
    (b / out).write_bytes(publish.signed_manifest(b"x" * 5000, "20261218.204512", "fix the status bar", b / key))
# update_unit.c: the header publish.py would write for this key, an image of 70000
# bytes whose first line is its version (the test's stand-in for ESP-IDF's app
# description), and the manifest publish.py signs for it
publish.HEADER = b / "key.h/update_key.h"; publish.write_header((b / "pub").read_bytes())
image = b"IMG 20261219.093000\n" + bytes((i * 7 + i // 251) & 255 for i in range(70000 - 20))
(b / "new.img").write_bytes(image)
(b / "new.man").write_bytes(publish.signed_manifest(image, "20261219.093000", "faster screen", b / "key"))
# publish.py refuses an sdkconfig that is older than sdkconfig.defaults, or that
# doesn't carry out one of its lines (a value, a "not set", an option ESP-IDF dropped)
import os
publish.SDKCONFIG, publish.DEFAULTS = b / "sdkconfig", b / "sdkconfig.defaults"
publish.DEFAULTS.write_text("# a comment\nCONFIG_A=y\nCONFIG_S=\"x=y\"\n# CONFIG_B is not set\n")
publish.check_sdkconfig()  # no sdkconfig yet: the build makes it
def refused(sdkconfig, mtime=2000):
    publish.SDKCONFIG.write_text(sdkconfig); os.utime(publish.DEFAULTS, (1000, 1000)); os.utime(publish.SDKCONFIG, (mtime, mtime))
    try:
        publish.check_sdkconfig()
    except SystemExit as e:
        return str(e)
good = "CONFIG_A=y\nCONFIG_S=\"x=y\"\n# CONFIG_B is not set\nCONFIG_C=1\n"
assert refused(good) is None
assert "older" in refused(good, mtime=500)
assert "CONFIG_A=y" in refused(good.replace("CONFIG_A=y", "# CONFIG_A is not set"))
assert "CONFIG_A=y" in refused(good.replace("CONFIG_A=y\n", ""))
assert "CONFIG_S" in refused(good.replace("x=y", "x"))
assert "CONFIG_B" in refused(good.replace("# CONFIG_B is not set", "CONFIG_B=y"))
assert publish.sdkconfig_differences("CONFIG_A=y\nCONFIG_GONE=y\n", good) == ["CONFIG_GONE=y"]
# the ESP-IDF version the log records, from where esp_app_desc_t has it
assert publish.idf_version(bytes(144) + b"v6.1.1" + bytes(26)) == "v6.1.1"
P
"$b/t" "$b/pub" "$b/good" "$b/forged"
# update.c includes "update_key.h". A quoted #include looks in the file's own
# folder first, main/, where a real key may be. -I- turns that off: then the
# only one found is the throw-away key's (gcc's note that the option is old is
# left out). The second build has no key, as a checkout without update_key.h.
inc=(-I"$b/key.h" -I"$here/stubs" -I"$l/main" "${sodium[@]}")
for v in key nokey; do
    def=(); [[ $v == key ]] && def=(-DTELPHER_UPDATE_KEY=1)
    "${cc[@]}" -Wno-unused-parameter "${def[@]}" -I"$b/key.h" -I- "${inc[@]:1}" -c "$l/main/update.c" -o "$b/$v.o" 2> >(grep -v "obsolete option .-I-" >&2)
    "${cc[@]}" -fno-sanitize-recover=all -Wno-unused-parameter "${inc[@]}" "$here/update_unit.c" "$here/stubs/stubs.c" \
        "$l/main/manifest.c" "$b/$v.o" -l:libsodium.so.23 -o "$b/u-$v"
done
"$b/u-key" "$b"
"$b/u-nokey" "$b" nokey
"${cc[@]}" -fno-sanitize-recover=all -Wno-unused-parameter -I"$here/stubs" -I"$l/main" "${sodium[@]}" "$here/vpn_unit.c" "$here/stubs/stubs.c" \
    "$l/main/vpn.c" -l:libsodium.so.23 -o "$b/vpn"
"$b/vpn"
# main.c: the start-up order. The linker hands its two libsodium calls to the test first.
"${cc[@]}" -fno-sanitize-recover=all -Wno-unused-parameter -I"$here/stubs" -I"$l/main" "${sodium[@]}" "$here/main_unit.c" "$here/stubs/stubs.c" \
    "$l/main/main.c" -Wl,--wrap=sodium_init,--wrap=randombytes_set_implementation -l:libsodium.so.23 -o "$b/main"
"$b/main"
