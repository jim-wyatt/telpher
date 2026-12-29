#!/usr/bin/env bash
# Run the jobs of .github/workflows/ci.yml in podman, the way GitHub runs them.
#   tools/ci-local.sh [lint] [unit] [firmware] [pc-tests] [site]     (default: all, in this order)
# Work happens in copies of the tracked and new files (WORK, default: ~/.cache/telpher-ci-local, on disk: a firmware build needs more room than a RAM disk /tmp may have), so the
# working tree stays clean. The firmware job leaves libsodium-src there for pc-tests. Needs podman
# and the images espressif/idf:v6.1.1, ubuntu:24.04 and ubuntu:26.04; "lint" needs actionlint.
# The commands are copied from ci.yml by hand: change both together.
# Why: a failing CI job can be tried again here in minutes, without a push. podman runs
# each job in a throwaway container (like Docker, without a background service).
# shellcheck disable=SC2016 # the commands in single quotes run inside the container
set -euo pipefail
here="$(cd "$(dirname "$0")" && pwd)"; top="$here/.."
work="${WORK:-${XDG_CACHE_HOME:-$HOME/.cache}/telpher-ci-local}"; jobs=("$@"); [[ $# -gt 0 ]] || jobs=(lint unit firmware pc-tests site)
mkdir -p "$work/artifact"
fresh() { # a clean copy of the sources in $work/src/$1
    rm -rf "${work:?}/src/$1"; mkdir -p "$work/src/$1"
    (cd "$top" && git ls-files -co --exclude-standard -z | tar --null -T - -cf -) | tar -xf - -C "$work/src/$1"
}
box() { # image, folder, script: runs the script in the folder of the copy, as root in the container
    podman run --rm --network=host -v "$work/src/$2:/w" -v "$work/artifact:/artifact" -w /w --entrypoint bash "$1" -ec "$3"
}
# The jobs: lint checks the workflow files; unit runs the PC tests and a short fuzz run;
# firmware builds the app in Espressif's own image; pc-tests are the slower tests that need
# libssh and the libsodium the firmware build downloaded; site builds and checks the web page.
for j in "${jobs[@]}"; do
    start=$SECONDS; echo "=== $j"
    case "$j" in
    lint) (cd "$top" && actionlint) ;;
    unit)
        fresh unit
        box ubuntu:24.04 unit 'apt-get update -qq && apt-get install -y -qq gcc libc6-dev python3 >/dev/null
            test/run.sh; seed=12345; echo "fuzz seed: $seed"; test/run.sh fuzz 20 "$seed"' ;;
    firmware)
        fresh firmware; rm -rf "$work/artifact"; mkdir -p "$work/artifact"
        box espressif/idf:v6.1.1 firmware 'export IDF_CCACHE_ENABLE=0 HOME=/tmp
            git config --global --add safe.directory /w   # the copy has no history: make one, to see changes
            git init -q && git add -A && git -c user.name=ci -c user.email=ci@example.com commit -qm base
            . "$IDF_PATH/export.sh" && idf.py build
            stat -c "%s %n" build/telpher.bin build/bootloader/bootloader.bin
            git diff --exit-code -- dependencies.lock
            cp -r managed_components/esphome__libsodium /artifact/libsodium-src' ;;
    pc-tests)
        [[ -d "$work/artifact/libsodium-src" ]] || { echo "run the firmware job first"; exit 1; }
        fresh pc-tests; mkdir -p "$work/src/pc-tests/managed_components"
        cp -R "$work/artifact/libsodium-src" "$work/src/pc-tests/managed_components/esphome__libsodium"
        box ubuntu:26.04 pc-tests 'apt-get update -qq
            apt-get install -y -qq --no-install-recommends gcc libc6-dev python3 ca-certificates libssh-dev libsodium23 openssh-server openssl tmux >/dev/null
            mkdir -p /run/sshd; unset USER
            test/update.sh && test/vault.sh && test/mldsa.sh && test/ssh.sh' ;;
    site)
        fresh site
        box ubuntu:24.04 site 'apt-get update -qq && apt-get install -y -qq python3 curl ca-certificates >/dev/null
            curl -LsSf https://astral.sh/uv/install.sh | sh >/dev/null; export PATH=$HOME/.local/bin:$PATH
            uv run site/build.py && python3 site/check.py && python3 site/demo/check_casts.py' ;;
    *) echo "unknown job: $j"; exit 1 ;;
    esac
    echo "=== $j: ok, $((SECONDS - start)) s"
done
