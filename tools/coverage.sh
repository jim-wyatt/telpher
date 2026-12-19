#!/usr/bin/env bash
# Runs the PC tests (test/run.sh, update.sh, vault.sh, ssh.sh) with coverage and
# prints how much of main/ (and the clock chip's plain-C part) they run, per file,
# and in all: lines and branches (each way an if, && or ?: can go). With a
# folder, also writes an HTML report there:
#
#   tools/coverage.sh [HTML-DIR]
#
# It fails (after the report) when fewer than 98% of the lines or 80% of the
# branches run, so that CI notices a drop. Raise the floor as coverage grows.
#
# The tests stay as they are: a gcc wrapper put first in PATH adds --coverage and
# sends the coverage files to one folder of their own, because the tests build
# in temporary folders that they remove at the end. ssh.sh needs what it always
# needs (libssh, OpenSSH server, tmux; DEBROOT where those are unpacked).
set -euo pipefail
here="$(cd "$(dirname "$0")/.." && pwd)"
cov="$(mktemp -d)"; trap 'rm -rf "$cov"' EXIT
mkdir "$cov/bin" "$cov/data"
real="$(command -v gcc)"
# A prefix per compiler call: the same file built twice with other flags must not
# share coverage files. Without UBSan, which the tests otherwise use: it adds a
# hidden check to many lines, and gcov would count each as a branch of the
# source (some 900 that no test could take). AddressSanitizer stays: its checks
# come after gcov's and are not counted, and some tests need it.
cat >"$cov/bin/gcc" <<EOF
#!/bin/sh
exec "$real" --coverage -dumpdir "$cov/data/\$(date +%s%N)-\$\$-" "\$@" -fno-sanitize=undefined
EOF
chmod +x "$cov/bin/gcc"
PATH="$cov/bin:$PATH"
"$here/test/run.sh"
"$here/test/update.sh"
"$here/test/vault.sh"
"$here/test/ssh.sh"
html=()
if [[ -n "${1:-}" ]]; then mkdir -p "$1"; html=(--html-details "$1/index.html"); fi
uvx gcovr@8.4 --root "$here" --filter "$here/main/" --filter "$here/components/rx8130/" --txt - --txt-summary \
  --fail-under-line 98 --fail-under-branch 80 "${html[@]}" "$cov/data"
