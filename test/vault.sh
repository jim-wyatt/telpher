#!/usr/bin/env bash
# Test main/vault.c on the PC: the passphrase that protects this board's keys.
# Uses the same Argon2 source files as the app (so build that first), and
# compares what they compute with the PC's own libsodium.
# Argon2id turns a passphrase into a key, and is made slow and memory-hungry on
# purpose, so that guessing passphrases is expensive. It comes from libsodium's
# sources; components/argon2 builds only that part for the app.
# The checks themselves are in test/vault_test.c.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; l="$here/.."; b="$(mktemp -d)"; trap 'rm -rf "$b"' EXIT
na="$l/managed_components/esphome__libsodium"; s="$na/libsodium/src/libsodium"; p="$s/crypto_pwhash/argon2"; g="$s/crypto_generichash/blake2b/ref"
# shellcheck disable=SC2054 # the commas belong to -fsanitize
flags=(-O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all -I"$l/main" -I"$l/components/libvterm/include" -I"$na/port_include" -I"$na/port_include/sodium" -I"$s/include" -I"$s/include/sodium" -I"$s")
# The app's build wipes Argon2's work area (components/argon2/CMakeLists.txt): the same change here
grep -q 'context.flags     = ARGON2_DEFAULT_FLAGS;' "$p/argon2.c" || { echo "FAIL argon2.c has changed: components/argon2 needs the same look again"; exit 1; }
sed 's/context.flags     = ARGON2_DEFAULT_FLAGS;/context.flags     = ARGON2_DEFAULT_FLAGS | ARGON2_FLAG_CLEAR_MEMORY;/' "$p/argon2.c" > "$b/argon2_wiping.c"
grep -q ARGON2_FLAG_CLEAR_MEMORY "$b/argon2_wiping.c"
for f in "$p"/{argon2-core,argon2-encoding,argon2-fill-block-ref,blake2b-long,pwhash_argon2id}.c "$g"/{blake2b-ref,blake2b-compress-ref,generichash_blake2b}.c; do
    gcc "${flags[@]}" -w -DCONFIGURED=1 -c "$f" -o "$b/$(basename "$f" .c).o" &
done
gcc "${flags[@]}" -w -DCONFIGURED=1 -I"$p" -c "$b/argon2_wiping.c" -o "$b/argon2_wiping.o" &
gcc "${flags[@]}" -Wall -Wextra -Wno-unused-parameter -c "$here/vault_test.c" -o "$b/vault_test.o"
wait
gcc -fsanitize=address,undefined "$b"/*.o -l:libsodium.so.23 -lpthread -o "$b/t"
ours="$("$b/t" "correct horse")"
theirs="$(python3 - <<'P'
import ctypes
s = ctypes.CDLL("libsodium.so.23"); s.sodium_init()
k = ctypes.create_string_buffer(32)
assert s.crypto_pwhash_argon2id(k, ctypes.c_ulonglong(32), b"correct horse", ctypes.c_ulonglong(13), b"s" * 16, ctypes.c_ulonglong(2), ctypes.c_size_t(16 << 20), 2) == 0
print(k.raw.hex())
P
)"
[[ ${#ours} == 64 && "$ours" == "$theirs" ]] || { echo "FAIL Argon2: $ours, libsodium says $theirs"; exit 1; }
echo "ok   our Argon2 computes what libsodium does"
"$b/t"
