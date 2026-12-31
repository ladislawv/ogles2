#!/bin/bash
# Builds the release: ~/ogles2-build-pi3/release/ogles2/ (the tree) and the
# archives ogles2-<version>.lha (users), ogles2-<version>-demos.lha (the
# examples, ready to run), ogles2-<version>-sdk.lha (with the SDK) and
# ogles2-<version>-sdk.zip (the SDK alone). Run inside WSL:
#   bash release/build_release.sh        (into ~/ogles2-build-pi3/release)
#   bash release/build_release.sh dist   (and copies them to release/dist/)
#   bash release/build_release.sh sdl    (also the SDL archive; with dist too)
# The SDL archive, ogles2-<version>-sdl.lha and -sdl.zip, holds SDL2 and SDL3
# with the ogles2 backend (ports/sdl2, ports/sdl3, built here), PiStorm3D's
# MiniGL SDK (SDL links it for its desktop-GL path) and two examples built
# from the SDK as assembled; it unpacks over the SDK archive.
#
# It builds the library, the import libraries (GCC and vbcc) and OGLES2Log,
# compiles the examples' shaders with the offline compiler (host v3dglslc)
# and the examples themselves with the SDK's own Makefile, from the SDK as
# assembled, so the SDK is what is tested. The on-target compiler
# (v3dglslc.stripped) must be the build of the same Mesa as the host one:
# tools/v3dglslc/test/compare_v3dp.sh checks that.
set -eu
REPO=$(cd "$(dirname "$0")/.." && pwd)
HERE=$REPO/release
B=${B:-$HOME/ogles2-build-pi3/m68k}
V=${V:-$HOME/ogles2-build-pi3/v3dglslc}
TC=${TC:-$HOME/amiga-gcc-install}
VBCC=${VBCC:-$HOME/vbcc}
MESA=${MESA:-$HOME/mesa-build/mesa}
LHA=${LHA:-$HOME/tools/bin/lha}
OUT=${OUT:-$HOME/ogles2-build-pi3/release}
PISTORM3D_SDK=${PISTORM3D_SDK:-/mnt/c/- CPP/pistorm3d/SDK}
DIST=0
SDL=0
for a in "$@"; do
    case $a in
    dist) DIST=1 ;;
    sdl) SDL=1 ;;
    *) echo "usage: build_release.sh [dist] [sdl]"; exit 1 ;;
    esac
done

VER=$(sed -n 's/^#define OGLES2_LIB_VERSION *\([0-9]*\).*/\1/p' "$REPO/ogles2/ogles2_internal.h")
REV=$(sed -n 's/^#define OGLES2_LIB_REVISION *\([0-9]*\).*/\1/p' "$REPO/ogles2/ogles2_internal.h")
VERSION=$VER.$REV
# the archives' name: the release (OGLES2_RELEASE), which may be newer than the library's version.revision
RELEASE=$(sed -n 's/^#define OGLES2_RELEASE *"\([^"]*\)".*/\1/p' "$REPO/ogles2/ogles2_internal.h")
RELEASE=${RELEASE:-$VERSION}
R=$OUT/ogles2
echo "ogles2 $RELEASE (library $VERSION) -> $R"

# ---- builds
make -C "$REPO" -j8 B="$B" > /dev/null
make -C "$REPO" B="$B" vbcc > /dev/null
[ -f "$V/v3dglslc.stripped" ] && [ -x "$V/host/v3dglslc" ] || {
    echo "needs $V/v3dglslc.stripped and $V/host/v3dglslc (tools/v3dglslc/build_m68k.sh, build_host.sh)"
    exit 1
}
# The compilers must be built from this tree's compiler sources: 1.4-beta1 shipped a v3dglslc two
# days older than its library, which refused the library's link hints, and every Pi 3 link that
# compiled failed (2026-11-14). The shipped (m68k) build's stamp names the commit it was built
# from: the last commit that changed tools/v3dglslc or v3dp must be in it. The host build has no
# stamp: it must be no older than the m68k one (it compiles the examples' binaries, and
# tools/v3dglslc/test/compare_vc4p.sh holds the two to the same output).
stamp_commit() { strings "$1" | sed -n 's/.*V3DGLSLC-STAMP:[0-9-]* \([0-9a-f]*\).*/\1/p' | head -1; }
C68=$(stamp_commit "$V/v3dglslc.stripped")
LAST=$(git -C "$REPO" log -1 --format=%H -- tools/v3dglslc v3dp)
if [ -z "$C68" ] || ! git -C "$REPO" merge-base --is-ancestor "$LAST" "$C68" 2> /dev/null; then
    echo "the on-target compiler is older than its sources (its stamp ${C68:-none}; the sources' last"
    echo "change ${LAST:0:12}): rebuild with tools/v3dglslc/build_m68k.sh (and build_host.sh)"
    exit 1
fi
[ "$V/host/v3dglslc" -nt "$V/v3dglslc.stripped" ] || [ "$(stat -c %Y "$V/host/v3dglslc")" -ge "$(($(stat -c %Y "$V/v3dglslc.stripped") - 3600))" ] ||
    { echo "the host compiler is older than the on-target one: rebuild it (tools/v3dglslc/build_host.sh)"; exit 1; }
git -C "$REPO" diff --quiet HEAD -- tools/v3dglslc v3dp ||
    { echo "uncommitted changes in tools/v3dglslc or v3dp: commit them, then build the compilers"; exit 1; }

rm -rf "$R" "$OUT/ogles2-$RELEASE.lha" "$OUT/work"
mkdir -p "$R"/{Libs,C,Examples,SDK/include,SDK/lib,SDK/doc,SDK/examples,licences/Mesa} "$OUT/work"

# Text files: LF line ends and ASCII, as AmigaOS's tools expect.
text() { # source destination
    sed 's/\r$//' "$1" > "$2"
    if LC_ALL=C grep -nP '[^\x00-\x7F]' "$2"; then echo "non-ASCII in $1"; exit 1; fi
}

# ---- the user's part
text "$HERE/ReadMe" "$R/ReadMe"
text "$HERE/Install-ogles2" "$R/Install-ogles2"
cp "$B/ogles2.library" "$R/Libs/"
cp "$V/v3dglslc.stripped" "$R/Libs/v3dglslc"
chmod 755 "$R/Libs/v3dglslc" # a program: some unarchivers make Unix's x AmigaDOS's e (as the examples, 1.3.2)
cp "$B/cmd/OGLES2Log" "$R/C/"
$TC/bin/m68k-amigaos-strip "$R/C/OGLES2Log"

# ---- licences (LICENSE and the Khronos/third-party notices may hold UTF-8)
sed 's/\r$//' "$REPO/LICENSE" > "$R/LICENSE"
for f in "$REPO"/licences/*; do sed 's/\r$//' "$f" > "$R/licences/$(basename "$f")"; done
cp "$MESA/docs/license.rst" "$R/licences/Mesa/license.txt"
for l in MIT Apache-2.0 BSL-1.0; do cp "$MESA/licenses/$l" "$R/licences/Mesa/$l.txt"; done
cat > "$R/licences/Mesa/ReadMe" <<'EOF'
LIBS:v3dglslc is Mesa's GLSL compiler and V3D back end (Mesa 74b6971 with the
patches in the ogles2 source, tools/v3dglslc/patches). The Mesa files it is
built from are MIT (MIT.txt; license.txt is Mesa's own summary); header-only
parts of Mesa's util library carry Apache-2.0 or BSL-1.0 alternatives, whose
texts are here too.
EOF

# ---- SDK: headers (the repository's and the generated ones), import libraries
cp -r "$REPO/include/." "$R/SDK/include/"
cp -r "$B/gen/include/." "$R/SDK/include/"
find "$R/SDK/include" -type f -name '*.h' -exec sed -i 's/\r$//' {} +
cp "$B/libogles2.a" "$R/SDK/lib/"
cp "$B/vbcc/ogles2.lib" "$R/SDK/lib/"
# Autodoc: a form feed before each entry
sed 's/\r$//' "$HERE/ogles2.doc" | awk 'NR > 1 && /^ogles2\.library\/[^ ]+ +ogles2\.library\// {printf "\f"} {print}' \
    > "$R/SDK/doc/ogles2.doc"
text "$HERE/GettingStarted.txt" "$R/SDK/doc/GettingStarted.txt"
for f in Makefile wbstart.h triangle.c triangle_shaders.h cube.c cube_shaders.h boingocean.c boingocean_shaders.h; do
    text "$HERE/examples/$f" "$R/SDK/examples/$f"
done
# Boing 2026: a project of its own (its shaders' sources in shaders/)
B26=$HERE/examples/boing2026
mkdir -p "$R/SDK/examples/boing2026/shaders" "$R/SDK/examples/boing2026/tools"
for f in Makefile ReadMe.txt boing2026.c boing2026_shaders.h tools/embed_shaders.py; do
    text "$B26/$f" "$R/SDK/examples/boing2026/$f"
done
for f in "$B26"/shaders/*; do text "$f" "$R/SDK/examples/boing2026/shaders/$(basename "$f")"; done

# ---- the examples' shader binaries: the GLSL byte for byte as the programs
# pass it, compiled by the offline compiler, named by hash
W=$OUT/work
gcc -O2 -o "$W/emit" "$HERE/emit_shaders.c"
mkdir -p "$W/src" "$W/v3dp"
(cd "$W/src" && ../emit)
for p in triangle cube boingocean blit height sky; do
    "$V/host/v3dglslc" -o "$W/v3dp" "$W/src/$p.vert" "$W/src/$p.frag" > "$W/v3dglslc-$p.txt" 2>&1 || {
        cat "$W/v3dglslc-$p.txt"; exit 1; }
done
python3 "$REPO/v3dp/v3dp_hashname.py" "$W"/v3dp/*.v3dp
mkdir -p "$R/Examples/shaders"
cp "$W"/v3dp/*.v3dp "$R/Examples/shaders/"
# Boing 2026's, from its shaders/ as shipped in the SDK (its header embeds the
# same bytes); its shadow map is a depth texture, so some come with a .v3dw.
rm -rf "$W/v3dp-b26" && mkdir -p "$W/v3dp-b26"
(cd "$R/SDK/examples/boing2026/shaders" && "$V/host/v3dglslc" -o "$W/v3dp-b26" \
    ball.vert ball.frag room.vert room.frag screen.vert blur.frag screen.vert composite.frag \
    shadow.vert shadow.frag flare.vert flare.frag > "$W/v3dglslc-b26.txt" 2>&1) || { cat "$W/v3dglslc-b26.txt"; exit 1; }
python3 "$REPO/v3dp/v3dp_hashname.py" "$W"/v3dp-b26/*
cp "$W"/v3dp-b26/* "$R/Examples/shaders/"
# The Pi 3's (.vc4p, docs/PI3_PLAN.md): each program with the variants of every draw state the
# examples were seen to use (probe R's keys, release/examples/vc4keys/<hash>.keys, recorded with
# the examples on the A1200: release/vc4keys.py), so on a Pi 3 they too run without the compiler.
# A program compiled once to learn its hash, then with its keys; one without keys stops the build.
vc4() { # directory of the sources, vertex shader, fragment shader
    local t=$W/vc4tmp h k
    rm -rf "$t" "$t-k" && mkdir -p "$t" "$t-k"
    (cd "$1" && "$V/host/v3dglslc" -g 21 -o "$t" "$2" "$3") > "$W/vc4-$2-$3.txt" 2>&1 || { cat "$W/vc4-$2-$3.txt"; exit 1; }
    h=$(python3 "$REPO/v3dp/v3dp_hashname.py" "$t"/*.vc4p | sed -n 's/.* -> \([0-9a-f]*\)\.vc4p$/\1/p')
    k=$HERE/examples/vc4keys/$h.keys
    [ -n "$h" ] && [ -f "$k" ] || { echo "no Pi 3 keys for $2 + $3 ($h): run the examples with probe R (release/vc4keys.py)"; exit 1; }
    (cd "$1" && "$V/host/v3dglslc" -g 21 -k "$k" -o "$t-k" "$2" "$3") >> "$W/vc4-$2-$3.txt" 2>&1 || { cat "$W/vc4-$2-$3.txt"; exit 1; }
    python3 "$REPO/v3dp/v3dp_hashname.py" "$t-k"/*.vc4p > /dev/null
    cp "$t-k/$h.vc4p" "$R/Examples/shaders/"
}
for p in triangle cube boingocean blit height sky; do
    vc4 "$W/src" "$p.vert" "$p.frag"
done
for vf in ball.vert:ball.frag room.vert:room.frag screen.vert:blur.frag screen.vert:composite.frag \
          shadow.vert:shadow.frag flare.vert:flare.frag; do
    vc4 "$R/SDK/examples/boing2026/shaders" "${vf%%:*}" "${vf##*:}"
done
echo "examples' Pi 3 binaries: $(ls "$R"/Examples/shaders/*.vc4p | wc -l), each with its draws' keys"
# Every shader's record (.v3ds) beside them: with v3dglslc installed, a
# shader without one starts the compiler at glCompileShader, binaries or
# not (1.3 shipped none: the examples started it after every boot).
python3 "$REPO/v3dp/v3ds_record.py" "$R/Examples/shaders" "$W"/src/*.vert "$W"/src/*.frag \
    "$R"/SDK/examples/boing2026/shaders/* > "$W/v3ds.txt"

# ---- the examples, built from the SDK as shipped (GCC; vbcc to check)
cp -r "$R/SDK/." "$W/sdk/"
make -C "$W/sdk/examples" CC="$TC/bin/m68k-amigaos-gcc" > "$W/examples-gcc.txt"
for p in triangle cube boingocean; do
    $TC/bin/m68k-amigaos-strip -o "$R/Examples/$p" "$W/sdk/examples/$p" && chmod 755 "$R/Examples/$p"
done
# Boing 2026: GCC only (its sound calls BeginIO through GCC's inline assembly)
make -C "$W/sdk/examples/boing2026" CC="$TC/bin/m68k-amigaos-gcc" boing2026 >> "$W/examples-gcc.txt"
$TC/bin/m68k-amigaos-strip -o "$R/Examples/boing2026" "$W/sdk/examples/boing2026/boing2026" && chmod 755 "$R/Examples/boing2026"
text "$B26/ReadMe.txt" "$R/Examples/boing2026.txt"
# Workbench icons (drawn by make_icons.py): the programs read their ToolTypes (examples/wbstart.h)
python3 "$HERE/make_icons.py" examples "$R/Examples"
python3 "$HERE/make_icons.py" drawer "$R" Examples
mkdir -p "$W/sdk-vbcc" && cp -r "$R/SDK/." "$W/sdk-vbcc/"
PATH=$VBCC/bin:$PATH VBCC=$VBCC make -C "$W/sdk-vbcc/examples" vbcc \
    VC="$VBCC/bin/vc +aos68k" VCFLAGS="-c99 -cpu=68020 -fpu=68881 -O1 -I$TC/m68k-amigaos/ndk-include" \
    > "$W/examples-vbcc.txt"
echo "examples: GCC and vbcc builds ok"

# ---- the archives
#   ogles2-<v>.lha      for users: library, compiler, installer, examples
#   ogles2-<v>-demos.lha the examples alone with the library, nothing to install
#   ogles2-<v>-sdk.lha  the same with SDK/
#   ogles2-<v>-sdk.zip  SDK/ alone (with the licences), for cross development on a PC
# LhA archives: lh5, which every Amiga LhA/LZX/UnArc version reads.
rm -f "$OUT"/ogles2-$RELEASE*.lha "$OUT"/ogles2-$RELEASE*.zip
(cd "$OUT" && $LHA -ao5q "ogles2-$RELEASE-sdk.lha" ogles2)
rm -rf "$W/user" && mkdir -p "$W/user" && cp -r "$R" "$W/user/" && rm -rf "$W/user/ogles2/SDK"
(cd "$W/user" && $LHA -ao5q "$OUT/ogles2-$RELEASE.lha" ogles2)
# The demos alone, ready to run where they are unpacked: the examples, their
# shaders' binaries for both Pis, the library in libs/ (OGLES2Open looks
# there when LIBS: has none), a ReadMe of their own, the licences.
DM=$W/demos/ogles2-demos
rm -rf "$W/demos" && mkdir -p "$DM/libs"
cp -r "$R/Examples/." "$DM/"
cp "$R/Libs/ogles2.library" "$DM/libs/"
sed "s/@RELEASE@/$RELEASE/g" "$HERE/ReadMe-Demos" > "$W/ReadMe-Demos"
text "$W/ReadMe-Demos" "$DM/ReadMe"
cp -r "$R/LICENSE" "$R/licences" "$DM/"
python3 "$HERE/make_icons.py" demos "$DM"
python3 "$HERE/make_icons.py" drawer "$W/demos" ogles2-demos
(cd "$W/demos" && $LHA -ao5q "$OUT/ogles2-$RELEASE-demos.lha" ogles2-demos ogles2-demos.info)
S=$W/zip/ogles2-sdk-$RELEASE
rm -rf "$W/zip" && mkdir -p "$S" && cp -r "$R/SDK/." "$S/" && cp -r "$R/LICENSE" "$R/licences" "$S/"
python3 - "$W/zip" "ogles2-sdk-$RELEASE" "$OUT/ogles2-$RELEASE-sdk.zip" <<'EOF'
import os, sys, zipfile
base, top, out = sys.argv[1:]
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for d, dirs, files in os.walk(os.path.join(base, top)):
        dirs.sort()
        for f in sorted(files):
            p = os.path.join(d, f)
            z.write(p, os.path.relpath(p, base))
EOF
(cd "$OUT" && $LHA -l "ogles2-$RELEASE.lha" | tail -3)
ls -l "$OUT"/ogles2-$RELEASE*.lha "$OUT"/ogles2-$RELEASE*.zip
(cd "$OUT" && sha256sum ogles2-$RELEASE*.lha ogles2-$RELEASE*.zip)

# ---- "sdl": the SDL archive (unpacks over the SDK archive: the drawers merge)
#   ogles2-<v>-sdl.lha  ogles2/SDK/{SDL2,SDL3,MiniGL,doc/SDL.md,examples-sdl},
#                       ogles2/Examples/SDL, ogles2/licences, ogles2/ReadMe-SDL
#   ogles2-<v>-sdl.zip  the SDK part alone, under ogles2-sdk-<v>/ as the SDK zip
if [ $SDL = 1 ]; then
    B="$B" PISTORM3D_SDK="$PISTORM3D_SDK" bash "$REPO/ports/sdl2/build.sh" > "$W/sdl2-build.txt" 2>&1 ||
        { tail -20 "$W/sdl2-build.txt"; exit 1; }
    B="$B" PISTORM3D_SDK="$PISTORM3D_SDK" bash "$REPO/ports/sdl3/build.sh" > "$W/sdl3-build.txt" 2>&1 ||
        { tail -20 "$W/sdl3-build.txt"; exit 1; }
    L2=${SDL68K_SRC:-$HOME/sdl2-msn}/libSDL2-amigaos3-main
    L3=${SDL3_68K_SRC:-$HOME/sdl3-msn}/SDL3
    RS=$OUT/sdl/ogles2
    rm -rf "$OUT/sdl"
    mkdir -p "$RS"/SDK/{SDL2/include/SDL2,SDL2/lib,SDL3/include/SDL3,SDL3/lib,MiniGL,doc,examples-sdl}         "$RS/Examples/SDL" "$RS/licences"
    text "$HERE/ReadMe-SDL" "$RS/ReadMe-SDL"
    # Headers: SDL's public ones (its build configuration for AmigaOS 3 among them).
    cp "$L2"/include/*.h "$RS/SDK/SDL2/include/SDL2/"
    cp "$L3"/include/SDL3/*.h "$RS/SDK/SDL3/include/SDL3/"
    find "$RS/SDK/SDL2" "$RS/SDK/SDL3" -type f -name '*.h' -exec sed -i 's/\r$//' {} +
    cp "$B"/sdl2/libSDL2.a "$B"/sdl2/libSDL2_test.a "$RS/SDK/SDL2/lib/"
    cp "$B"/sdl3/libSDL3.a "$B"/sdl3/libSDL3_test.a "$RS/SDK/SDL3/lib/"
    # PiStorm3D's MiniGL SDK, its layout kept (its headers reach ../../../backend/).
    cp -r "$PISTORM3D_SDK/." "$RS/SDK/MiniGL/"
    text "$REPO/docs/SDL.md" "$RS/SDK/doc/SDL.md"
    for f in Makefile sdl2_sprites.c sdl3_gles2.c; do
        text "$HERE/examples-sdl/$f" "$RS/SDK/examples-sdl/$f"
    done
    sed 's/\r$//' "$L2/LICENSE" > "$RS/licences/SDL2-LICENSE.txt"
    sed 's/\r$//' "$L3/LICENSE.txt" > "$RS/licences/SDL3-LICENSE.txt"
    for f in License_MiniGL_Library.txt License_V3D_ThirdParty.txt; do
        sed 's/\r$//' "$REPO/licences/$f" > "$RS/licences/$f"
    done
    sed 's/\r$//' "$REPO/LICENSE" > "$RS/LICENSE"
    # The examples, built from the ogles2 SDK and this archive's SDK together.
    rm -rf "$W/sdk-sdl" && mkdir -p "$W/sdk-sdl" && cp -r "$R/SDK/." "$RS/SDK/." "$W/sdk-sdl/"
    make -C "$W/sdk-sdl/examples-sdl" CC="$TC/bin/m68k-amigaos-gcc" > "$W/examples-sdl.txt" 2>&1 ||
        { grep -v lang_reloc "$W/examples-sdl.txt" | tail -20; exit 1; } # the linker traces relocations on stderr
    for p in sdl2_sprites sdl3_gles2; do
        $TC/bin/m68k-amigaos-strip -o "$RS/Examples/SDL/$p" "$W/sdk-sdl/examples-sdl/$p" && chmod 755 "$RS/Examples/SDL/$p"
    done
    echo "SDL examples: built"
    rm -f "$OUT"/ogles2-$RELEASE-sdl.lha "$OUT"/ogles2-$RELEASE-sdl.zip
    (cd "$OUT/sdl" && $LHA -ao5q "$OUT/ogles2-$RELEASE-sdl.lha" ogles2)
    SZ=$W/zip-sdl/ogles2-sdk-$RELEASE
    rm -rf "$W/zip-sdl" && mkdir -p "$SZ" && cp -r "$RS/SDK/." "$SZ/" && cp -r "$RS/LICENSE" "$RS/licences" "$SZ/"
    text "$HERE/ReadMe-SDL" "$SZ/ReadMe-SDL"
    python3 - "$W/zip-sdl" "ogles2-sdk-$RELEASE" "$OUT/ogles2-$RELEASE-sdl.zip" <<'PYEOF'
import os, sys, zipfile
base, top, out = sys.argv[1:]
with zipfile.ZipFile(out, "w", zipfile.ZIP_DEFLATED, compresslevel=9) as z:
    for d, dirs, files in os.walk(os.path.join(base, top)):
        dirs.sort()
        for f in sorted(files):
            p = os.path.join(d, f)
            z.write(p, os.path.relpath(p, base))
PYEOF
    ls -l "$OUT"/ogles2-$RELEASE-sdl.lha "$OUT"/ogles2-$RELEASE-sdl.zip
fi

# ---- "dist": the archives into the repository (release/dist/), for those
# who develop on Windows without WSL's build output at hand. Only on request:
# each copy is a new 10 MB in the repository's history.
# Only the current release's: older ones are in their tags (1.3.3's, the Pi
# 4's reference: git show v1.3.3:release/dist/ogles2-1.3.3.lha).
if [ $DIST = 1 ]; then
    rm -f "$HERE"/dist/ogles2-*.lha "$HERE"/dist/ogles2-*.zip
    mkdir -p "$HERE/dist"
    cp "$OUT"/ogles2-$RELEASE*.lha "$OUT"/ogles2-$RELEASE*.zip "$HERE/dist/"
    (cd "$HERE/dist" && sha256sum ogles2-*.lha ogles2-*.zip > SHA256SUMS)
    echo "copied to $HERE/dist"
fi
