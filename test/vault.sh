#!/usr/bin/env bash
# Test main/vault.c on the PC: the passphrase that protects this board's keys.
# Uses the same Argon2 source files as the app (so build that first), and
# compares what they compute with the PC's own libsodium.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; l="$here/.."; b="$(mktemp -d)"; trap 'rm -rf "$b"' EXIT
na="$l/managed_components/esphome__libsodium"; s="$na/libsodium/src/libsodium"; p="$s/crypto_pwhash/argon2"; g="$s/crypto_generichash/blake2b/ref"
# shellcheck disable=SC2054 # the commas belong to -fsanitize
flags=(-O2 -g -fsanitize=address,undefined -fno-sanitize-recover=all -I"$l/main" -I"$l/components/libvterm/include" -I"$na/port_include" -I"$na/port_include/sodium" -I"$s/include" -I"$s/include/sodium" -I"$s")
for f in "$p"/{argon2-core,argon2,argon2-encoding,argon2-fill-block-ref,blake2b-long,pwhash_argon2id}.c "$g"/{blake2b-ref,blake2b-compress-ref,generichash_blake2b}.c; do
    gcc "${flags[@]}" -w -DCONFIGURED=1 -c "$f" -o "$b/$(basename "$f" .c).o" &
done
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
