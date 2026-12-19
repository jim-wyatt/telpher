#!/usr/bin/env bash
# Makes the recordings for the minisite again: site/casts/{vim,tmux}-{10x20,12x24,16x32}.json
#   site/demo/record.sh
# Every program runs in an empty environment and an empty home, in a folder
# "demo" holding only a copy of main/render.c, so nothing about this machine
# can get into a recording. The six recordings run at the same time; they
# share nothing (own folder, own tmux socket, own build folder).
# How: test/run.sh cast runs the program in a pseudo terminal through
# test/host_test.c, which records every change of the screen as JSON.
# Needs vim and tmux. Afterwards run site/demo/check_casts.py, which looks for
# anything private in the frames, and `uv run site/build.py` to see them.
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; root="$here/../.."
out="$root/site/casts"; mkdir -p "$out"
T="$(mktemp -d)"; export TMPDIR="$T"
# shellcheck disable=SC2154 # s is the loop variable inside the trap
trap 'for s in "$T"/*/tmux.sock; do [[ -S $s ]] && tmux -S "$s" kill-server 2>/dev/null || true; done; rm -rf "$T"' EXIT

vim_cmd=(vim -u NONE -N -n -c 'syntax on' -c 'set nowrap background=dark number hlsearch incsearch ruler' render.c)
vim_pane="vim -u NONE -N -n -R -c 'syntax on' -c 'set nowrap' -c 'set background=dark number hlsearch incsearch ruler' render.c"
# Keys. {ms} waits. The first second is the start of the program.
# vim: look around, search, a small edit, undo, back to the top.
vim_keys=$'{900}jjjjjj{500}/find\r{1100}n{900}n{900}:5\r{500}A // LE\e{1100}u{1200}gg{400}:noh\r\x0c'
# tmux: commands in the shell on the left, then (C-b o) the file on the right.
tmux_keys=$'ls\r{900}grep -n \'rd16(d\' *.c\r{1300}\x02o{600}/find\r{1000}n{800}\x04{900}\x04{900}gg{800}:noh\r\x0c'

record() { # scene size
    local scene="$1" size="$2" w="$T/$1-$2"
    mkdir -p "$w/demo" "$w/home" "$w/tmp"; cp "$root/main/render.c" "$w/demo/"
    local -a e=(env -i TERM=xterm-256color COLORTERM=truecolor LANG=C.UTF-8 HOME="$w/home" PATH=/usr/bin:/bin)
    local -a cmd keys secs
    if [[ $scene == vim ]]; then
        cmd=("${e[@]}" "${vim_cmd[@]}"); keys="$vim_keys"; secs=12
    else
        cmd=("${e[@]}" tmux -S "$w/tmux.sock" -f "$here/tmux.conf" new-session -s demo -c "$w/demo" \;
             split-window -h -l 55% -c "$w/demo" "$vim_pane" \; select-pane -t 0)
        keys="$tmux_keys"; secs=12
    fi
    # TMPDIR per job: run.sh builds into it, and two builds in one folder would collide
    (cd "$w/demo" && TMPDIR="$w/tmp" FONT="$size" SECS="$secs" FPS=12 KEYS="$keys" "$root/test/run.sh" cast "$w/$scene-$size.json" "${cmd[@]}")
    [[ -S $w/tmux.sock ]] && tmux -S "$w/tmux.sock" kill-server 2>/dev/null || true
    mv "$w/$scene-$size.json" "$out/"
}

pids=()
for scene in vim tmux; do for size in 10x20 12x24 16x32; do record $scene $size & pids+=($!); done; done
fail=0; for p in "${pids[@]}"; do wait "$p" || fail=1; done
exit $fail
