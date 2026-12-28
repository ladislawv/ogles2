#!/bin/bash
# A library to compare on the A1200 (docs/PI3_PLAN.md 11.1): the tree of a
# revision, or the working tree, built as 1.99, so that OGLES2Open takes it
# from beside a program before the one installed, without the synchronous log.
# In WSL:
#   bash tools/perf/lib99.sh v1.5-beta3 ref      a tag or commit
#   bash tools/perf/lib99.sh WORK new            the files as they are now
# The result: $AB/<name>.library (AB: ~/ogles2-build-pi3/ab), its release
# string "<name> <revision>", which the benchmarks print with it; its headers
# and libogles2.a in $AB/<name>-b. EXTRA: more CFLAGS (OGLES2_LOG_SYNC=1 in
# the environment: the synchronous log).
set -eu
REPO=$(cd "$(dirname "$0")/../.." && pwd)
AB=${AB:-$HOME/ogles2-build-pi3/ab}
rev=$1
name=$2
S=$AB/$name-src
B=$AB/$name-b
rm -rf "$S"
mkdir -p "$S"
cd "$REPO"
git config --global --get-all safe.directory 2> /dev/null | grep -qxF "$REPO" || export GIT_CONFIG_COUNT=1 GIT_CONFIG_KEY_0=safe.directory GIT_CONFIG_VALUE_0="$REPO"
DIRS="Makefile gen include ogles2 v3dcore vc4core v3dp client cmd tools/check_fpconv.py"
if [ "$rev" = WORK ]; then
    what=work-$(git rev-parse --short HEAD)
    tar -cf - $DIRS | tar -xf - -C "$S"
else
    what=$(git rev-parse --short "$rev^{commit}")
    git archive "$rev" $DIRS | tar -xf - -C "$S"
fi
H=$S/ogles2/ogles2_internal.h
sed -i -E "s/^(#define OGLES2_LIB_REVISION) .*/\1 99/; s/^(#define OGLES2_RELEASE) .*/\1 \"$name $what\"/" "$H"
grep -q 'OGLES2_LIB_REVISION 99' "$H" && grep -q "\"$name $what\"" "$H"
make -C "$S" -j"$(nproc)" B="$B" EXTRA_CFLAGS="${OGLES2_LOG_SYNC:+-DOGLES2_LOG_SYNC} ${EXTRA:-}" \
    "$B/ogles2.library" "$B/libogles2.a" > "$AB/$name.log" 2>&1 || { grep -v lang_reloc "$AB/$name.log" | tail -20; exit 1; }
grep -E 'warning|error' "$AB/$name.log" || true
cp "$B/ogles2.library" "$AB/$name.library"
echo "$AB/$name.library: $(stat -c %s "$AB/$name.library") bytes, $name $what"
