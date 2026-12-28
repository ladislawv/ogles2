#!/bin/bash
# vc4core's render lists against the order Linux gives them, on the PC
# (rcl_check.c).
#   bash tests/pi3/rcl/build.sh [-v]
set -eu
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
OUT=${OUT:-$HOME/ogles2-build-pi3/pi3}
mkdir -p "$OUT"
gcc -O2 -Wall -Wextra -std=gnu99 "-I$REPO/vc4core/include" "-I$REPO/vc4core" -o "$OUT/rcl_check" "$HERE/rcl_check.c" \
    "$REPO/vc4core/job.c" "$REPO/vc4core/cl.c"
"$OUT/rcl_check" "$@"
