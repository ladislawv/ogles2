#!/bin/bash
# Fills the ogles2-m11-1 package directory ($1): the extensions of
# docs/PI3_PLAN.md 11.3 step 7 (m11_ext). The sync-logging library. Called by
# ../build_package.sh.
# LIB=<a library>: that one instead of the one built here (p5_run.sh's LIB).
set -eu
PKG=$1
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
B=${B:-$HOME/ogles2-build-pi3/m68k-sync}
make -C "$REPO" -j8 B="$B" EXTRA_CFLAGS=-DOGLES2_LOG_SYNC > /dev/null
mkdir -p "$PKG/bin/libs" "$PKG/libs"
cp "${LIB:-$B/ogles2.library}" "$PKG/libs/ogles2.library"
cp "${LIB:-$B/ogles2.library}" "$PKG/bin/libs/ogles2.library" # OGLES2Open: before an older installed one
cp "$B/tests/m11_ext" "$B/cmd/OGLES2Log" "$PKG/bin/"
