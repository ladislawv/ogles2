#!/bin/bash
# Fills the ogles2-m10-2 package directory ($1): the CPU's loops by
# themselves (docs/PI3_PLAN.md 11.3, steps 3 and 5), each test compiled with the
# library's source file in it and the library's flags. Called by
# ../build_package.sh.
set -eu
PKG=$1
HERE=$(cd "$(dirname "$0")" && pwd)
REPO=$(cd "$HERE/../../.." && pwd)
TC=${TC:-$HOME/amiga-gcc-install}
B=${B:-$HOME/ogles2-build-pi3/m68k}
make -C "$REPO" -j8 B="$B" "$B/libogles2.a" > /dev/null # the generated headers
mkdir -p "$PKG/bin" "$PKG/libs" # libs/: p5_run.sh puts the library there; not used
CC=("$TC/bin/m68k-amigaos-gcc" -std=gnu99 -O2 -Wall -Wextra -Wno-unused-parameter -fno-strict-aliasing
    -mcpu=68020 -m68881 -fbbb=abcfhilmnprsz0 -mcrt=clib2 "-I$REPO/include" "-I$REPO/ogles2")
for p in memcheck convbench texelcheck; do
    "${CC[@]}" "$REPO/tests/perf/$p.c" -o "$PKG/bin/$p"
done
# the Pi 3's (step 5): its backend's files, with the library's headers
VC4=("-I$B/gen/include" "-I$B/gen/ogles2" "-I$REPO/v3dcore/include" "-I$REPO/vc4core/include" "-I$REPO/vc4core")
"${CC[@]}" "${VC4[@]}" "$REPO/tests/perf/vc4tile.c" "$REPO/vc4core/tiling.c" "$REPO/ogles2/convert.c" \
    "$REPO/ogles2/texels.c" "$REPO/ogles2/etc1.c" "$REPO/ogles2/vc4/s3tc.c" "$REPO/ogles2/vc4/key_vc4.c" -o "$PKG/bin/vc4tile"
"${CC[@]}" "${VC4[@]}" "$REPO/tests/perf/vc4uniforms.c" "$REPO/ogles2/convert.c" \
    "$REPO/ogles2/vc4/program_vc4.c" -o "$PKG/bin/vc4uniforms"
