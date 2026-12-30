#!/usr/bin/env bash
# Test main/manifest.c on the PC: a genuine update is accepted, and nothing else. Also
# main/trial_rule.h: which failures send a new version back. And main/update.c,
# which fetches, checks and installs updates and runs the trial (test/update_unit.c).
# And main/vpn.c, the WireGuard tunnel (test/vpn_unit.c), and main/main.c, the start-up
# order (test/main_unit.c), which need libsodium too.
# Uses a throw-away key and tools/publish.py's own signing code.
# So the same manifest text that publishing makes is what the test checks: the
# PC signs as publish.py would, and test/update_test.c reads it with main/manifest.c.
# Also checks how publish.py compares sdkconfig with sdkconfig.defaults, how it
# makes the two keys, and the second signature, `manifest2` (test/update_publish.py).
# Needs OpenSSL 3.5 or later, the first here to have ML-DSA.
# Needs libsodium's headers from a firmware build (managed_components/) and the
# PC's libsodium library (Debian/Ubuntu: libsodium23).
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; l="$here/.."; b="$(mktemp -d)"; trap 'rm -rf "$b"' EXIT
# Publishing signs with ML-DSA-65. Without it these tests can't run, so they fail
# and say so rather than pass with a part left out.
algorithms="$(openssl list -signature-algorithms)"
if [[ $algorithms != *ML-DSA-65* ]]; then
    echo "test/update.sh: $(openssl version) has no ML-DSA-65: install OpenSSL 3.5 or later" >&2; exit 1
fi
export HOME="$b/home" # no key of yours is read or written
# shellcheck source=test/mldsa_build.sh
source "$here/mldsa_build.sh"
na="$l/managed_components/esphome__libsodium"
sodium=(-I"$na/port_include" -I"$na/port_include/sodium" -I"$na/libsodium/src/libsodium/include" -I"$na/libsodium/src/libsodium/include/sodium")
# Plain char is unsigned on the ESP32-P4 and signed on a PC: test it the way the board has it.
cc=(gcc -funsigned-char -O1 -g -Wall -Wextra "-fsanitize=address,undefined")
build_mldsa "$b/mldsa" "${cc[@]}"
mldsa=("$b"/mldsa/verify/*.o "$b"/mldsa/signer/*.o)
"${cc[@]}" -I"$l/main" "${mldsa_inc[@]}" "${sodium[@]}" "$here/update_test.c" "$l/main/manifest.c" "${mldsa[@]}" \
    -l:libsodium.so.23 -o "$b/t"
openssl genpkey -algorithm ed25519 -out "$b/key"; openssl genpkey -algorithm ed25519 -out "$b/other"
openssl pkey -in "$b/key" -pubout -outform DER | tail -c 32 > "$b/pub"
openssl pkey -in "$b/key" -outform DER | tail -c 32 > "$b/seed" # the private half, for update_unit.c to sign with
# The ML-DSA key from a seed of ours, so that update_unit.c can make the same one
head -c 32 /dev/urandom > "$b/seed-pq"
openssl genpkey -algorithm ML-DSA-65 -pkeyopt "hexseed:$(od -An -tx1 "$b/seed-pq" | tr -d ' \n')" -out "$b/key-pq"
openssl pkey -in "$b/key-pq" -pubout -outform DER | tail -c 1952 > "$b/pub-pq"
mkdir "$b/key.h"
python3 - "$l/tools" "$b" <<'P'
import pathlib, sys
sys.path.insert(0, sys.argv[1]); import publish
b = pathlib.Path(sys.argv[2]); publish.CONFIG = b
for out, key in (("good", "key"), ("forged", "other")):
    (b / out).write_bytes(publish.signed_manifest(b"x" * 5000, "20261218.204512", "fix the status bar", b / key))
    (b / (out + "2")).write_bytes(publish.signed_manifest2((b / out).read_bytes(), b / "key-pq"))
# update_unit.c: the headers publish.py would write for these keys, an image of 70000
# bytes whose first line is its version (the test's stand-in for ESP-IDF's app
# description), and the two manifests publish.py signs for it
publish.HEADER = b / "key.h/update_key.h"; publish.write_header((b / "pub").read_bytes())
publish.HEADER_PQ = b / "key.h/update_key_pq.h"; publish.write_header_pq((b / "pub-pq").read_bytes())
image = b"IMG 20261219.093000\n" + bytes((i * 7 + i // 251) & 255 for i in range(70000 - 20))
(b / "new.img").write_bytes(image)
(b / "new.man").write_bytes(publish.signed_manifest(image, "20261219.093000", "faster screen", b / "key"))
(b / "new.man2").write_bytes(publish.signed_manifest2((b / "new.man").read_bytes(), b / "key-pq"))
# publish.py refuses an sdkconfig that doesn't carry out one of the lines of
# sdkconfig.defaults (a value, a "not set", an option ESP-IDF dropped)
publish.SDKCONFIG, publish.DEFAULTS = b / "sdkconfig", b / "sdkconfig.defaults"
publish.DEFAULTS.write_text("# a comment\nCONFIG_A=y\nCONFIG_S=\"x=y\"\n# CONFIG_B is not set\n")
publish.check_sdkconfig()  # no sdkconfig yet: the build makes it
def refused(sdkconfig):
    publish.SDKCONFIG.write_text(sdkconfig)
    try:
        publish.check_sdkconfig()
    except SystemExit as e:
        return str(e)
good = "CONFIG_A=y\nCONFIG_S=\"x=y\"\n# CONFIG_B is not set\nCONFIG_C=1\n"
assert refused(good) is None
assert "CONFIG_A=y" in refused(good.replace("CONFIG_A=y", "# CONFIG_A is not set"))
assert "CONFIG_A=y" in refused(good.replace("CONFIG_A=y\n", ""))
assert "CONFIG_S" in refused(good.replace("x=y", "x"))
assert "CONFIG_B" in refused(good.replace("# CONFIG_B is not set", "CONFIG_B=y"))
assert publish.sdkconfig_differences("CONFIG_A=y\nCONFIG_GONE=y\n", good) == ["CONFIG_GONE=y"]
# the ESP-IDF version the log records, from where esp_app_desc_t has it
assert publish.idf_version(bytes(144) + b"v6.1.1" + bytes(26)) == "v6.1.1"
P
"$b/t" "$b/pub" "$b/pub-pq" "$b/good2" "$b/good" "$b/forged2"
# The keys and the three published files, with publish.py itself
q="$b/pq"; mkdir "$q"
HOME="$q/home" python3 "$here/update_publish.py" "$l/tools" "$q"
# Both are what the Tab5's code accepts: manifest2 to install, manifest in the trial
openssl pkey -pubin -in "$q/pub-pq" -pubout -outform DER | tail -c 1952 > "$q/pub-pq.raw"
"$b/t" "$q/pub" "$q/pub-pq.raw" "$q/out/manifest2" "$q/out/manifest" "$q/forged2"
# manifest2, checked with openssl alone: manifest byte for byte, then the signature
m="$q/out/manifest"; m2="$q/out/manifest2"; n="$(stat -c %s "$m")"
cmp -n "$n" "$m" "$m2"
[[ $(stat -c %s "$m2") -eq $((n + 3309)) ]]
tail -c 3309 "$m2" > "$q/sig"
verify() { # message, signature, [context]
    local opt=(); [[ -n ${3:-} ]] && opt=(-pkeyopt "context-string:$3")
    openssl pkeyutl -verify -rawin -pubin -inkey "$q/pub-pq" "${opt[@]}" -in "$1" -sigfile "$2" >/dev/null 2>&1
}
flip() { python3 -c 'import sys; d = bytearray(open(sys.argv[1], "rb").read()); d[int(sys.argv[3])] ^= 1; open(sys.argv[2], "wb").write(d)' "$@"; }
flip "$m" "$q/m.bit" 30; flip "$q/sig" "$q/sig.bit" 1000
verify "$m" "$q/sig" telpher-update-pq-1 || { echo "FAIL openssl refuses the genuine ML-DSA signature"; exit 1; }
for bad in "$m $q/sig telpher-update-pq-2" "$m $q/sig" "$q/m.bit $q/sig telpher-update-pq-1" "$m $q/sig.bit telpher-update-pq-1"; do
    read -r -a args <<< "$bad"
    if verify "${args[@]}"; then echo "FAIL openssl accepts: $bad"; exit 1; fi
done
echo "ok   openssl: manifest2's signature holds with its context only, and not with a bit changed"
# update.c includes "update_key.h" and "update_key_pq.h". A quoted #include looks
# in the file's own folder first, main/, where real keys may be. -I- turns that
# off: then the only ones found are the throw-away keys' (gcc's note that the
# option is old is left out). The second build has no keys, as a checkout
# without the two files. With only one of them it must not compile.
inc=(-I"$b/key.h" -I"$here/stubs" -I"$l/main" "${mldsa_inc[@]}" "${sodium[@]}")
for v in key nokey; do
    def=(); [[ $v == key ]] && def=(-DTELPHER_UPDATE_KEY=1 -DTELPHER_UPDATE_KEY_PQ=1)
    "${cc[@]}" -Wno-unused-parameter "${def[@]}" -I"$b/key.h" -I- "${inc[@]:1}" -c "$l/main/update.c" -o "$b/$v.o" 2> >(grep -v "obsolete option .-I-" >&2)
    "${cc[@]}" -fno-sanitize-recover=all -Wno-unused-parameter "${inc[@]}" "$here/update_unit.c" "$here/stubs/stubs.c" \
        "$l/main/manifest.c" "$b/$v.o" "${mldsa[@]}" -l:libsodium.so.23 -o "$b/u-$v"
done
for one in TELPHER_UPDATE_KEY TELPHER_UPDATE_KEY_PQ; do
    if "${cc[@]}" -w "-D$one=1" -I"$b/key.h" -I- "${inc[@]:1}" -c "$l/main/update.c" -o "$b/one.o" 2> "$b/one.err"; then
        echo "FAIL update.c compiles with one key of two ($one)"; exit 1
    fi
    grep -q 'Only one of main/update_key.h and main/update_key_pq.h' "$b/one.err" || { cat "$b/one.err"; echo "FAIL $one alone: another error"; exit 1; }
done
echo "ok   update.c: no build with one key of two"
"$b/u-key" "$b"
"$b/u-nokey" "$b" nokey
"${cc[@]}" -fno-sanitize-recover=all -Wno-unused-parameter -I"$here/stubs" -I"$l/main" "${sodium[@]}" "$here/vpn_unit.c" "$here/stubs/stubs.c" \
    "$l/main/vpn.c" -l:libsodium.so.23 -o "$b/vpn"
"$b/vpn"
# main.c: the start-up order. The linker hands its two libsodium calls to the test first.
"${cc[@]}" -fno-sanitize-recover=all -Wno-unused-parameter -I"$here/stubs" -I"$l/main" "${sodium[@]}" "$here/main_unit.c" "$here/stubs/stubs.c" \
    "$l/main/main.c" -Wl,--wrap=sodium_init,--wrap=randombytes_set_implementation -l:libsodium.so.23 -o "$b/main"
"$b/main"
