#!/usr/bin/env bash
# Build and run the PC tests: the terminal, keymap and renderer are
# plain C, so they can be checked without the board.
#   test/run.sh                                  unit tests
#   test/run.sh fuzz [SECONDS [SEED]]            hostile terminal output, with memory checks
#   test/run.sh shot OUT.png CMD...              a command as the Tab5 would show it
#     (FONT=10x20|12x24|16x32, SECS=seconds to run, KEYS=text to type)
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; l="$here/.."; b="${TMPDIR:-/tmp}/tab5-cyberdeck-test"; mkdir -p "$b"
gcc -O2 -g -Wall -Wno-unused-parameter -Wno-maybe-uninitialized -I"$l/main" -I"$l/components/libvterm/include" -I"$l/components/libvterm/src" \
    "$here/host_test.c" "$l"/main/{term,render,keymap}.c "$l"/components/libvterm/src/*.c -lutil -lpthread -lm -o "$b/host_test"
if [[ "${1:-}" == fuzz ]]; then
    gcc -O1 -g -w -fsanitize=address,undefined -fno-sanitize-recover=all -I"$l/main" -I"$l/components/libvterm/include" -I"$l/components/libvterm/src" \
        "$here/fuzz.c" "$l"/main/{term,render}.c "$l"/components/libvterm/src/*.c -lpthread -lm -o "$b/fuzz"
    seed="${3:-$RANDOM}"; jobs=()
    for i in 0 1 2 3; do "$b/fuzz" $((seed + i)) "${2:-20}" "$l/main/fonts/term10x20.bin" & jobs+=($!); done
    for j in "${jobs[@]}"; do wait "$j"; done
elif [[ "${1:-}" == shot ]]; then
    out="$2"; shift 2; f="${FONT:-12x24}"; w="${f%x*}"; h="${f#*x}"
    "$b/host_test" run "$b/out.ppm" "$((720 / h - 1))x$((1280 / w))" "$l/main/fonts/term$f.bin" "${SECS:-3}" "${KEYS:-}" "$@"
    uv run -q --with pillow python3 -c "import sys;from PIL import Image;Image.open(sys.argv[1]).save(sys.argv[2])" "$b/out.ppm" "$out"
else
    "$b/host_test" unit
fi
