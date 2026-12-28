#!/bin/bash
# Fills the ogles2-perf-1 package directory ($1): the benchmarks of
# tests/perf (drawbench, apibench, texfirst, meshfirst) twice, bin/a beside
# library A and bin/b beside library B, both built as 1.99 by
# tools/perf/lib99.sh (LIB_A, LIB_B: names or paths; default ref and new).
# The programs are linked against A's libogles2.a, the older one's: they run
# on both. Called by ../build_package.sh.
set -eu
PKG=$1
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
AB=${AB:-$HOME/ogles2-build-pi3/ab}
TC=${TC:-$HOME/amiga-gcc-install}
LIB_A=${LIB_A:-ref}
LIB_B=${LIB_B:-new}
SDK=$AB/${SDK_OF:-ref}-b
mkdir -p "$PKG/libs"
for x in a b; do
    l=$LIB_A
    [ $x = b ] && l=$LIB_B
    [ -f "$l" ] || l=$AB/$l.library
    mkdir -p "$PKG/bin/$x/libs"
    cp "$l" "$PKG/bin/$x/libs/ogles2.library"
done
for p in drawbench apibench texfirst meshfirst; do
    "$TC/bin/m68k-amigaos-gcc" -std=gnu99 -O2 -mcpu=68020 -m68881 -fbbb=abcfhilmnprsz0 -mcrt=clib2 -fno-builtin -Wall \
        -I"$REPO/include" -I"$SDK/gen/include" "$REPO/tests/perf/$p.c" -L"$SDK" -logles2 -o "$PKG/bin/a/$p"
    cp "$PKG/bin/a/$p" "$PKG/bin/b/"
done
