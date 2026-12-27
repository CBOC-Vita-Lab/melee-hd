#!/usr/bin/env bash
# SPDX-License-Identifier: LGPL-2.1-or-later (build recipe for the LGPL vitaGL library; the patches carry vitaGL's own licence)
# Builds Melee HD's libvitaGL.a from a patched vitaGL tree (dependencies/vitagl/UPSTREAM.txt: upstream commit + patches/).
# This is the exact define set and flag set of the libvitaGL.a that Melee HD v1.x links.
#
# usage: build_vitagl.sh <patched vitaGL tree> <output prefix> [<repo root>]
#   <patched vitaGL tree>  upstream vitaGL at the pinned commit with patches/*.patch applied (tools/build_vita_deps.sh does both)
#   <output prefix>        receives lib/libvitaGL.a and include/vitaGL.h
#   <repo root>            melee-hd checkout (default: two levels above this script); vgx_shader_reader.h comes from vgx/vgx/vita
# Needs VitaSDK (VITASDK, default /opt/vitasdk) with GCC 15.2.0 and math-neon's math_neon.h (vdpm package math-neon; or put it in <output prefix>/include).
# Writes <output prefix>/include/vgl_build_id.h (HD_VGL_BUILD_ID: the first 16 hex digits of the library's sha256).
set -euo pipefail
SDK=${VITASDK:-/opt/vitasdk}
HERE=$(cd "$(dirname "$0")" && pwd)
TREE=$(cd "$1" && pwd)
OUT=$2
ROOT=${3:-$(cd "$HERE/../.." && pwd)}
SRC="$TREE/source"
OBJ=${VGL_OBJ_DIR:-$TREE/obj-melee}
CC="$SDK/bin/arm-vita-eabi-gcc -std=gnu17"
CXX="$SDK/bin/arm-vita-eabi-g++"
AR="$SDK/bin/arm-vita-eabi-ar"
EXTRA_INC="$ROOT/vgx/vgx/vita"   # vgx_shader_reader.h (GXV_SHADER_CACHE_READER)
[ -f "$EXTRA_INC/vgx_shader_reader.h" ] || { echo "vgx_shader_reader.h not found under $EXTRA_INC (pass the repo root)"; exit 2; }

# The vgl312 define set: no HAVE_SHARK_LOG / LOG_ERRORS; LAZY_CLEAR + GXM_STATE_CACHE + the speed hacks. Keep SKIP_ERROR_HANDLING / NO_DEBUG off.
DEFS="-DHAVE_SHADER_CACHE -DSTORE_DEPTH_STENCIL -DSKIP_SPLASHSCREEN -DSTRICT_DRAW_COMPLIANCE -DDEPTH_HINT -DUNIFORM_PINGPONG -DALIGNED_POOL
  -DGPU_TIMERS -DANISO_SWITCH -DFBO_MSAA -DDEPTH_SAMPLE -DMASK_SKIP -DMASK_KEEP -DCOLOR_LOAD_FROM -DDRAW_SPEEDHACK -DINDICES_SPEEDHACK
  -DSAMPLERS_SPEEDHACK -DGXM_STATE_CACHE -DLAZY_CLEAR -DHAVE_SCRATCH_MEMORY -DGXV_SHADER_CACHE_READER -DVP23_F16_FAST -DVP23_DS_LEAKFIX
  -DVP24_NATIVE_COLOR -DVP24_RT_LASTFRAME -DVP26_VALID_REGION -DVP26_SKIP_COLOR -DVP26_LOADFROM_INIT -DVP26_SURFACE_RETRY -DVP27_DISPLAY_MODE
  -DVP28_DIRECT_DISPLAY -DVP29_SLOW24 -DVP31_FINISH_NOSCENE"
DEFS=$(echo $DEFS)
COMMON_FLAGS="-O3 -ffast-math -mcpu=cortex-a9 -mtune=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb -mfp16-format=ieee -ffunction-sections -fdata-sections -fomit-frame-pointer -munaligned-access -fno-semantic-interposition $DEFS"
CFLAGS="$COMMON_FLAGS -fno-unwind-tables -fno-asynchronous-unwind-tables -Wno-incompatible-pointer-types"
CXXFLAGS="$COMMON_FLAGS -std=gnu++17 -fno-sized-deallocation"

rm -rf "$OBJ"
mkdir -p "$OBJ" "$OUT/lib" "$OUT/include"
cd "$SRC"
srcs=$(find . \( -name '*.c' -o -name '*.cpp' \) | sed 's|^\./||' | sort)
echo "Building libvitaGL.a: $(echo "$srcs" | wc -l) sources"
MK="$OBJ/Makefile.build"
{
  echo "ALL_OBJS :="
  for s in $srcs; do
    o="$OBJ/$(echo "$s" | tr '/' '_' | sed 's/\.cpp$/.o/; s/\.c$/.o/')"
    echo "ALL_OBJS += $o"
    echo "$o: $SRC/$s"
    case "$s" in
      *.cpp) printf '\t%s\n' "$CXX $CXXFLAGS -I. -Iutils -I$EXTRA_INC -I$OUT/include -c \$< -o \$@" ;;
      *)     printf '\t%s\n' "$CC $CFLAGS -I. -Iutils -I$EXTRA_INC -I$OUT/include -c \$< -o \$@" ;;
    esac
  done
  echo "all: \$(ALL_OBJS)"
} > "$MK"
make -j"${JOBS:-4}" -f "$MK" all
rm -f "$OUT/lib/libvitaGL.a"
"$AR" rcs "$OUT/lib/libvitaGL.a" "$OBJ"/*.o
cp "$SRC/vitaGL.h" "$OUT/include/vitaGL.h"
# The build id of this exact library: vgx keys its shader cache folder with it (vgl_build_id.h, found through __has_include).
printf '#pragma once\n#define HD_VGL_BUILD_ID "%s"\n' "$(sha256sum "$OUT/lib/libvitaGL.a" | cut -c1-16)" > "$OUT/include/vgl_build_id.h"
echo "Built $OUT/lib/libvitaGL.a ($(wc -c < "$OUT/lib/libvitaGL.a") bytes, $(ls "$OBJ"/*.o | wc -l) objects)"
