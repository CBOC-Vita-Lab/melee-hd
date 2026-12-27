#!/usr/bin/env bash
# Builds the prebuilt libraries Melee HD's Vita link needs (platforms/vita-hd/build-hd/hd-link.sh, MELEE_HD_DEPS of run-hd.sh):
#   lib/libvitaGL.a + include/vitaGL.h   upstream vitaGL at the pinned commit + dependencies/vitagl/patches (LGPL: dependencies/vitagl/UPSTREAM.txt)
#   lib/libvitashark.a, lib/libSceShaccCgExt.a   pinned upstream sources, unmodified
#   lib/libmathneon.a, lib/libtaihen_stub.a, lib/libkubridge_stub_weak.a   copied from the VitaSDK installation (vdpm packages math-neon, taihen, kubridge)
#
# usage: tools/build_vita_deps.sh [<out dir>]      (default: <repo>/build-vita-deps)
# Needs VitaSDK (VITASDK, default /opt/vitasdk; GCC 15.2.0), git, make, cmake, ninja.  Runs anywhere VitaSDK does, e.g. inside VITA_BUILD_IMAGE:
#   docker run --rm -v "$PWD:/src" -v vitasdk:/opt/vitasdk -w /src "$VITA_BUILD_IMAGE" tools/build_vita_deps.sh /src/build-vita-deps
set -euo pipefail
ROOT=$(cd "$(dirname "$0")/.." && pwd)
OUT=${1:-$ROOT/build-vita-deps}
export VITASDK=${VITASDK:-/opt/vitasdk}
export PATH=$VITASDK/bin:$PATH
WORK=${DEPS_WORK:-$(mktemp -d)}
VGL_REPO=https://github.com/Rinnegatamante/vitaGL.git
VGL_BASE=$(sed -n 's/^Base: *\([0-9a-f]\{40\}\).*/\1/p' "$ROOT/dependencies/vitagl/UPSTREAM.txt")
SHARK_REPO=https://github.com/Rinnegatamante/vitaShaRK.git; SHARK_REV=df24065e65098b2d1ac533760109ad4367573f28
CGEXT_REPO=https://github.com/bythos14/SceShaccCgExt.git; CGEXT_REV=fb0e9d338525b067f3679ab33571323336493cca
[ -n "$VGL_BASE" ] || { echo "build_vita_deps: no Base commit in dependencies/vitagl/UPSTREAM.txt"; exit 2; }
mkdir -p "$OUT/lib" "$OUT/include"

checkout() {   # <repo url> <commit> <dir>
  rm -rf "$3"; git init -q "$3"
  git -C "$3" fetch -q --depth 1 "$1" "$2"
  git -C "$3" checkout -q --detach FETCH_HEAD
  echo "$(basename "$3"): $(git -C "$3" rev-parse HEAD)"
}

# vitaShaRK and SceShaccCgExt come first: vitaGL includes their headers (from $OUT/include)
# ---- vitaShaRK (unmodified) ----
checkout "$SHARK_REPO" "$SHARK_REV" "$WORK/vitaShaRK"
make -C "$WORK/vitaShaRK" -j4 CFLAGS='-std=gnu11 -Wl,-q -O2 -ffast-math -mtune=cortex-a9 -mfpu=neon -ftree-vectorize'
cp "$WORK/vitaShaRK/libvitashark.a" "$OUT/lib/"
cp "$WORK/vitaShaRK/source/vitashark.h" "$OUT/include/"

# ---- SceShaccCgExt (unmodified) ----
checkout "$CGEXT_REPO" "$CGEXT_REV" "$WORK/SceShaccCgExt"
cmake -S "$WORK/SceShaccCgExt" -B "$WORK/SceShaccCgExt/build" -G Ninja -DCMAKE_BUILD_TYPE=Release -DCMAKE_C_STANDARD=11 \
  -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake" -DCMAKE_INSTALL_PREFIX="$WORK/cgext-install"
cmake --build "$WORK/SceShaccCgExt/build" --target install --parallel 4
find "$WORK/cgext-install" -name 'libSceShaccCgExt.a' -exec cp {} "$OUT/lib/" \;
find "$WORK/cgext-install" -name 'shacccg_ext.h' -exec cp {} "$OUT/include/" \;

# ---- vitaGL ----
checkout "$VGL_REPO" "$VGL_BASE" "$WORK/vitaGL"
for p in "$ROOT"/dependencies/vitagl/patches/*.patch; do
  echo "apply $(basename "$p")"
  git -C "$WORK/vitaGL" apply --whitespace=nowarn "$p"
done
bash "$ROOT/dependencies/vitagl/build_vitagl.sh" "$WORK/vitaGL" "$OUT" "$ROOT"

# ---- from the VitaSDK installation ----
for l in libmathneon.a libtaihen_stub.a libkubridge_stub_weak.a; do
  f=$(find "$VITASDK/arm-vita-eabi/lib" -name "$l" | head -1)
  [ -n "$f" ] || { echo "build_vita_deps: $l is not in $VITASDK (install the vdpm package: math-neon / taihen / kubridge)"; exit 2; }
  cp "$f" "$OUT/lib/"
done
ls -l "$OUT/lib"
echo "deps in $OUT (MELEE_HD_DEPS=$OUT for platforms/vita-hd/build-hd/run-hd.sh)"
