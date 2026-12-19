#!/usr/bin/env bash
# The staged lines of the C files given must follow .clang-format, as CI's
# "format" job checks for a pull request: only changed lines, so nobody has
# to reformat a whole file. clang-format 18 comes from the hook's own
# environment (the clang-format wheel), the version CI uses.
set -euo pipefail
[ "$#" -eq 0 ] && exit 0
out=$(git clang-format --binary clang-format --staged --diff -- "$@") || true
case "$out" in
    "" | "no modified files to format" | "clang-format did not modify any files") exit 0 ;;
esac
echo "$out"
echo "These staged lines are not formatted as .clang-format says."
echo "Fix them by hand, or let clang-format do it: git clang-format --staged (then git add)."
exit 1
