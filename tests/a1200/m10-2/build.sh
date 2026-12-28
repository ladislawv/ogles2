#!/bin/bash
# Fills the ogles2-m10-2 package directory ($1): the CPU's loops by
# themselves (docs/PI3_PLAN.md 11.3, step 3), each test compiled with the
# library's source file in it and the library's flags. Called by
# ../build_package.sh.
set -eu
PKG=$1
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
TC=${TC:-$HOME/amiga-gcc-install}
mkdir -p "$PKG/bin" "$PKG/libs" # libs/: p5_run.sh puts the library there; not used
for p in memcheck convbench texelcheck; do
    "$TC/bin/m68k-amigaos-gcc" -std=gnu99 -O2 -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing \
        -mcpu=68020 -m68881 -fbbb=abcfhilmnprsz0 -mcrt=clib2 -I"$REPO/include" -I"$REPO/ogles2" \
        "$REPO/tests/perf/$p.c" -o "$PKG/bin/$p"
done
