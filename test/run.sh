#!/usr/bin/env bash
# Build and run the PC tests: the terminal, keymap and renderer are
# plain C, so they can be checked without the board.
#   test/run.sh                                  unit tests
#   test/run.sh fuzz [SECONDS [SEED]]            hostile terminal output, with memory checks
#   test/run.sh shot OUT.png CMD...              a command as the Tab5 would show it
#     (FONT=10x20|12x24|16x32, SECS=seconds to run, KEYS=text to type)
#   test/run.sh cast OUT.json CMD...             the same as a recording, to play back on a web page
#     (also FPS=1..60, default 15. Here {500} in KEYS waits 500 ms, for example
#     KEYS=$'ihello{800}\e:q!\r'; a literal {3} is written {{0}3}.
#     The format is described in host_test.c)
# The PC's gcc builds the same main/*.c files the app uses (no ESP-IDF needed);
# test/host_test.c stands in for the screen and keyboard. shell.c, net.c, keyboard.c, touch.c,
# ping.c, voice.c, wifi_ui.c, board.c and screen.c, which call ESP-IDF, build with the stand-ins in test/stubs; the
# test/*_unit.c and shell_test.c fake the rest of the app (net_unit.c also the Wi-Fi chip and
# the networks around it, keyboard_unit.c the keyboard and the USB cable, board_unit.c the settings
# store in flash, screen_unit.c the panel). seams_test.c is the other way round: the real keyboard.c,
# shell.c, ssh.c and term.c together, run as tasks by a small scheduler, for bugs where they meet.
# The fuzz build adds -fsanitize=address,undefined (AddressSanitizer, UBSan): the program then stops
# at the first bad memory access or undefined behaviour, which on the board
# could go unnoticed. Four fuzz runs, with seeds SEED to SEED+3, use the CPU's cores.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; l="$here/.."; jobs=()
# A folder per run, so that two runs at the same time don't overwrite each other's programs.
b="$(mktemp -d)"; trap 'kill "${jobs[@]}" 2>/dev/null || true; wait 2>/dev/null || true; rm -rf "$b"' EXIT
# Plain char is unsigned on the ESP32-P4 and signed on a PC: test it the way the board has it.
gcc -funsigned-char -O2 -g -Wall -Wno-unused-parameter -Wno-maybe-uninitialized -I"$l/main" -I"$l/components/libvterm/include" -I"$l/components/libvterm/src" \
    -I"$l/components/rx8130" "$here/host_test.c" "$l"/main/{term,render,keymap,clock_rule,statusbar,gesture,usbkeys,talk}.c "$l/components/rx8130/rx8130_decode.c" \
    "$l"/components/libvterm/src/*.c -lutil -lpthread -lm -o "$b/host_test"
if [[ "${1:-}" == fuzz ]]; then
    gcc -funsigned-char -O1 -g -w -fsanitize=address,undefined -fno-sanitize-recover=all -I"$l/main" -I"$l/components/libvterm/include" -I"$l/components/libvterm/src" \
        "$here/fuzz.c" "$l"/main/{term,render}.c "$l"/components/libvterm/src/*.c -lpthread -lm -o "$b/fuzz"
    seed="${3:-$RANDOM}"; failed=0
    for i in 0 1 2 3; do "$b/fuzz" $((seed + i)) "${2:-20}" "$l/main/fonts/term10x20.bin" & jobs+=($!); done
    # wait for all four, also after a failure: the folder must stay until the last one has ended
    for j in "${jobs[@]}"; do wait "$j" || failed=1; done
    jobs=(); exit "$failed"
elif [[ "${1:-}" == shot ]]; then
    out="$2"; shift 2; f="${FONT:-12x24}"; w="${f%x*}"; h="${f#*x}"
    "$b/host_test" run "$b/out.ppm" "$((720 / h - 1))x$((1280 / w))" "$l/main/fonts/term$f.bin" "${SECS:-3}" "${KEYS:-}" "$@"
    uv run -q --with pillow python3 -c "import sys;from PIL import Image;Image.open(sys.argv[1]).save(sys.argv[2])" "$b/out.ppm" "$out"
elif [[ "${1:-}" == cast ]]; then
    out="$2"; shift 2; f="${FONT:-12x24}"; w="${f%x*}"; h="${f#*x}"
    "$b/host_test" cast "$out" "$((720 / h - 1))x$((1280 / w))" "$l/main/fonts/term$f.bin" "${SECS:-3}" "${KEYS:-}" "${FPS:-15}" "$@"
else
    "$b/host_test" unit
    gcc -funsigned-char -O1 -g -Wall -Wno-unused-parameter -fsanitize=address,undefined -fno-sanitize-recover=all -I"$here/stubs" -I"$l/main" \
        "$here/shell_test.c" "$here/stubs/stubs.c" "$l"/main/{shell,clock_rule}.c -lm -o "$b/shell_test"
    "$b/shell_test"
    gcc -funsigned-char -O1 -g -Wall -Wno-unused-parameter -fsanitize=address,undefined -fno-sanitize-recover=all -I"$here/stubs" -I"$l/main" \
        "$here/net_unit.c" "$here/stubs/stubs.c" "$l"/main/{net,clock_rule}.c -o "$b/net_unit"
    "$b/net_unit"
    unit=(gcc -funsigned-char -O1 -g -Wall -Wno-unused-parameter "-fsanitize=address,undefined" -fno-sanitize-recover=all -I"$here/stubs" -I"$l/main")
    "${unit[@]}" "$here/keyboard_unit.c" "$here/stubs/stubs.c" "$l"/main/{keyboard,keymap,usbkeys}.c -o "$b/keyboard_unit"
    "$b/keyboard_unit"
    "${unit[@]}" "$here/touch_unit.c" "$here/stubs/stubs.c" "$l"/main/{touch,gesture}.c -o "$b/touch_unit"
    "$b/touch_unit"
    "${unit[@]}" "$here/ping_unit.c" "$here/stubs/stubs.c" "$l/main/ping.c" -o "$b/ping_unit"
    "$b/ping_unit"
    "${unit[@]}" "$here/voice_unit.c" "$here/stubs/stubs.c" "$l"/main/voice.c -o "$b/voice_unit"
    "$b/voice_unit"
    "${unit[@]}" "$here/battery_unit.c" "$l/main/battery_rule.c" -lm -o "$b/battery_unit"
    "$b/battery_unit"
    "${unit[@]}" -I"$l/components/ina226/include" -I"$l/components/rx8130/include" "$here/board_unit.c" "$here/stubs/stubs.c" \
        "$l"/main/{board,battery_rule}.c -lm -o "$b/board_unit"
    "$b/board_unit"
    # FONT_DIR: the test builds the fonts in as the firmware does. --wrap=time: the status
    # bar's clock is the test's.
    "${unit[@]}" -DFONT_DIR="\"$l/main/fonts\"" "$here/screen_unit.c" "$here/stubs/stubs.c" "$l"/main/{screen,render,statusbar}.c \
        -Wl,--wrap=time -o "$b/screen_unit"
    "$b/screen_unit"
    # The Wi-Fi screen prints into the real terminal. libvterm is Neovim's code:
    # built once, without our warnings, as the fuzz build does.
    mkdir "$b/vterm"
    (cd "$b/vterm" && gcc -funsigned-char -O1 -g -w "-fsanitize=address,undefined" -fno-sanitize-recover=all -I"$l/components/libvterm/include" \
        -I"$l/components/libvterm/src" -c "$l"/components/libvterm/src/*.c)
    "${unit[@]}" -I"$l/components/libvterm/include" "$here/wifi_unit.c" "$l"/main/{wifi_ui,statusbar,term,render}.c "$b"/vterm/*.o \
        -lpthread -lm -o "$b/wifi_unit"
    "$b/wifi_unit"
    # The scheduler sits under the stubs' queues and delays (--wrap), and gives ssh.c the
    # stubs' clock; term_write is wrapped to keep what the console showed.
    "${unit[@]}" -I"$l/components/libvterm/include" "$here/seams_test.c" "$here/stubs/stubs.c" \
        "$l"/main/{keyboard,keymap,usbkeys,shell,clock_rule,ssh,term,talk}.c "$b"/vterm/*.o -lpthread -lm \
        -Wl,--wrap=xQueueSend,--wrap=xQueueReceive,--wrap=vTaskDelay,--wrap=xTaskCreate,--wrap=clock_gettime,--wrap=term_write \
        -o "$b/seams_test"
    "$b/seams_test"
fi
