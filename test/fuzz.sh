#!/usr/bin/env bash
# Coverage-guided fuzzing with libFuzzer: the code that reads what a server or
# network sends. Each target is a file in test/libfuzzer/; the top of each says
# what its input is. Needs clang with libFuzzer (on Debian or Ubuntu: clang and
# libclang-rt-dev); for the manifest, vault and vpn libsodium (see test/update.sh);
# for sshhosts libssh (libssh-dev, or DEBROOT as test/ssh.sh says; without it,
# a run of every target leaves sshhosts out and says so).
#   test/fuzz.sh [SECONDS]                 every target, at the same time, SECONDS each (60)
#   test/fuzz.sh TARGET [SECONDS]          one target
#   test/fuzz.sh TARGET FILE...            these inputs once each: to repeat a crash
# Targets: term manifest clock statusbar target ssid usbkeys rtc vault vpn sshhosts mldsa
# Settings, all optional:
#   FUZZ_OUT=DIR     where a crashing input is saved (crash-*, leak-*, timeout-*); default: here
#   FUZZ_CORPUS=DIR  keep the inputs found in DIR/TARGET, to start from them next time
#   ONLY="A B"       instead of every target, these; what one needs must be there (CI uses this)
#   SKIP="A B"       leave these targets out (a known bug, say)
#   CC=clang-18      another clang
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; l="$here/.."; jobs=()
all=(term manifest clock statusbar target ssid usbkeys rtc vault vpn sshhosts mldsa)
cc="${CC:-clang}"
out="$(mkdir -p "${FUZZ_OUT:-.}" && cd "${FUZZ_OUT:-.}" && pwd)" keep=""
[[ -n "${FUZZ_CORPUS:-}" ]] && keep="$(mkdir -p "$FUZZ_CORPUS" && cd "$FUZZ_CORPUS" && pwd)"
# A folder per run, so that two runs at the same time don't overwrite each other's programs.
b="$(mktemp -d)"; trap 'kill "${jobs[@]}" 2>/dev/null || true; wait 2>/dev/null || true; rm -rf "$b"' EXIT

# Plain char is unsigned on the ESP32-P4 and signed on a PC: test it the way the board has it.
# UBSan may go on after a report only so that it can let the known bugs of
# test/libfuzzer/known-bugs.supp pass: halt_on_error stops it at any other.
flags=(-funsigned-char -O1 -g -Wall -Wno-unused-parameter "-fsanitize=fuzzer,address,undefined" -fsanitize-recover=undefined
       -I"$l/main" -I"$l/components/libvterm/include" -I"$l/components/libvterm/src")
# shellcheck source=test/mldsa_build.sh
source "$here/mldsa_build.sh"
export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1:suppressions=$here/libfuzzer/known-bugs.supp"
# libsodium's headers: from the system (libsodium-dev), or from a firmware build as test/update.sh uses them
na="$l/managed_components/esphome__libsodium" sodium=(-lsodium)
if [[ ! -f /usr/include/sodium.h && -d "$na" ]]; then
    sodium=(-I"$na/port_include" -I"$na/port_include/sodium" -I"$na/libsodium/src/libsodium/include"
            -I"$na/libsodium/src/libsodium/include/sodium" -l:libsodium.so.23)
fi
# libssh's headers: from the system (libssh-dev), or unpacked as test/ssh.sh says
ssh_root=""; [[ -f "${DEBROOT:-}/usr/include/libssh/libssh.h" ]] && ssh_root="${DEBROOT:-}"
have_libssh() { [[ -f "$ssh_root/usr/include/libssh/libssh.h" ]]; }
build() {
    local t="$1"
    case "$t" in
    term)
        # libvterm is someone else's code: its warnings are not ours to fix here.
        "$cc" "${flags[@]}" -w -c "$l"/components/libvterm/src/*.c
        "$cc" "${flags[@]}" -DFONT_DIR="\"$l/main/fonts\"" "$here/libfuzzer/term.c" "$l/main/render.c" ./*.o -o "$b/term"
        rm -f ./*.o ;;
    manifest)
        # Without the sanitizers, or signing every input would leave few of them:
        # the library has a target of its own, mldsa, with them.
        build_mldsa "$PWD" "$cc" -funsigned-char -O2
        "$cc" "${flags[@]}" "${mldsa_inc[@]}" "$here/libfuzzer/manifest.c" "$l/main/manifest.c" verify/*.o signer/*.o \
            "${sodium[@]}" -o "$b/manifest" ;;
    clock) "$cc" "${flags[@]}" "$here/libfuzzer/clock.c" "$l/main/clock_rule.c" -o "$b/clock" ;;
    statusbar) "$cc" "${flags[@]}" "$here/libfuzzer/statusbar.c" "$l/main/statusbar.c" "$l/main/render.c" -o "$b/statusbar" ;;
    target) "$cc" "${flags[@]}" "$here/libfuzzer/target.c" -o "$b/target" ;;
    ssid) "$cc" "${flags[@]}" "$here/libfuzzer/ssid.c" -o "$b/ssid" ;;
    usbkeys) "$cc" "${flags[@]}" "$here/libfuzzer/usbkeys.c" "$l/main/usbkeys.c" -o "$b/usbkeys" ;;
    rtc) "$cc" "${flags[@]}" -I"$l/components/rx8130" "$here/libfuzzer/rtc.c" "$l/components/rx8130/rx8130_decode.c" -o "$b/rtc" ;;
    # These two include the file of main/ they test, to reach its static functions and variables.
    vault) "$cc" "${flags[@]}" "$here/libfuzzer/vault.c" "${sodium[@]}" -o "$b/vault" ;;
    vpn) "$cc" "${flags[@]}" -I"$here/stubs" "$here/libfuzzer/vpn.c" "$here/stubs/stubs.c" "${sodium[@]}" -o "$b/vpn" ;;
    # ssh.c too; the server's key comes from the target (--wrap), not from a server.
    sshhosts)
        have_libssh || { echo "sshhosts needs libssh's headers: libssh-dev, or DEBROOT (see test/ssh.sh)" >&2; exit 2; }
        "$cc" "${flags[@]}" -I"$ssh_root/usr/include" "$here/libfuzzer/sshhosts.c" -l:libssh.so.4 \
            -Wl,--wrap=ssh_get_server_publickey -o "$b/sshhosts" ;;
    mldsa)
        "$cc" "${flags[@]}" -I"$l/components/mldsa/include" -I"$l/components/mldsa" -I"$l/components/mldsa/mldsa" \
            -DLIBFUZZER_DIR="\"$here/libfuzzer\"" "$here/libfuzzer/mldsa.c" "$l/components/mldsa/mldsa_verify.c" \
            "$l"/components/mldsa/mldsa/src/*.c "$l"/components/mldsa/mldsa/src/fips202/*.c -o "$b/mldsa" ;;
    *) echo "no such target: $t (there are: ${all[*]})" >&2; exit 2 ;;
    esac
}

# The longest input each target is given: enough for what it reads.
max_len() { case "$1" in term) echo 16384 ;; manifest) echo 4400 ;; vault | mldsa) echo 4096 ;; *) echo 512 ;; esac; }

# One target for $2 seconds. Its log goes to $b/$1.log; a failing input to $out.
run() {
    local t="$1" secs="$2" corpus="$b/corpus/$1" opts=()
    [[ -n "$keep" ]] && corpus="$keep/$t"
    mkdir -p "$corpus"
    [[ -f "$here/libfuzzer/$t.dict" ]] && opts+=(-dict="$here/libfuzzer/$t.dict")
    # New inputs go into the first folder; the seeds in the second are only read.
    "$b/$t" -max_total_time="$secs" -timeout=10 -max_len="$(max_len "$t")" -print_final_stats=1 \
        -artifact_prefix="$out/" "${opts[@]}" "$corpus" "$here/libfuzzer/corpus/$t" >"$b/$t.log" 2>&1 || return 1
    if [[ -n "$keep" ]]; then # keep only the inputs that add something, so it doesn't grow without end
        mkdir -p "$b/min/$t"
        "$b/$t" -merge=1 -max_len="$(max_len "$t")" "$b/min/$t" "$corpus" >"$b/$t.merge.log" 2>&1 || { cat "$b/$t.merge.log" >>"$b/$t.log"; return 1; }
        rm -rf "$corpus" && mv "$b/min/$t" "$corpus"
    fi
}

# libFuzzer's last status line: how many runs, and how much code was reached (cov: edges, ft: features)
summary() { grep -E '^#[0-9]+[[:space:]]+DONE' "$b/$1.log" | tail -1 | sed -E 's/[[:space:]]+exec\/s.*//; s/^#([0-9]+)[[:space:]]+DONE[[:space:]]+/\1 runs, /'; }

targets=("${all[@]}") secs=60
if [[ -n "${ONLY:-}" ]]; then
    read -r -a targets <<<"$ONLY"
    for t in "${targets[@]}"; do [[ " ${all[*]} " == *" $t "* ]] || { echo "no such target: $t (there are: ${all[*]})" >&2; exit 2; }; done
fi
if ! have_libssh && [[ -z "${ONLY:-}" ]] && [[ $# -eq 0 || "$1" =~ ^[0-9]+$ ]]; then
    echo "skip sshhosts: no libssh headers (libssh-dev, or DEBROOT as in test/ssh.sh)"
    SKIP="${SKIP:-} sshhosts"
fi
if [[ $# -gt 0 && "$1" =~ ^[0-9]+$ ]]; then secs="$1"
elif [[ $# -gt 0 ]]; then
    targets=("$1"); shift
    if [[ $# -gt 0 && ! "$1" =~ ^[0-9]+$ ]]; then # inputs to repeat
        files=(); for f in "$@"; do files+=("$(cd "$(dirname "$f")" && pwd)/$(basename "$f")"); done
        (cd "$b" && build "${targets[0]}")
        export UBSAN_OPTIONS="halt_on_error=1:print_stacktrace=1" # a known bug, too, when you ask for it
        rc=0; "$b/${targets[0]}" -max_len="$(max_len "${targets[0]}")" "${files[@]}" || rc=$?
        exit "$rc"
    fi
    secs="${1:-60}"
fi

failed=0
for t in "${targets[@]}"; do
    if [[ " ${SKIP:-} " == *" $t "* ]]; then echo "skip $t"; continue; fi
    (cd "$b" && mkdir -p "build-$t" && cd "build-$t" && build "$t") & jobs+=($!)
done
for j in "${jobs[@]}"; do wait "$j" || failed=1; done
jobs=(); [[ "$failed" -eq 0 ]] || { echo "FAIL a target can't be built (see above)"; exit 1; }
for t in "${targets[@]}"; do
    [[ " ${SKIP:-} " == *" $t "* ]] && continue
    run "$t" "$secs" & jobs+=($!)
done
# Wait for all, also after a failure: the folder must stay until the last one has ended.
i=0
for t in "${targets[@]}"; do
    [[ " ${SKIP:-} " == *" $t "* ]] && continue
    if wait "${jobs[$i]}"; then
        echo "ok   $t: $(summary "$t")"
    else
        failed=1
        echo "FAIL $t:"
        grep -vE '^#[0-9]+[[:space:]]+(NEW|REDUCE|pulse|RELOAD)' "$b/$t.log" | tail -n 40 # what went wrong, without the progress
        f="$(sed -n 's/.*Test unit written to //p' "$b/$t.log" | tail -1)"
        echo "repeat it: test/fuzz.sh $t ${f:-FILE}"
    fi
    i=$((i + 1))
done
jobs=(); exit "$failed"
