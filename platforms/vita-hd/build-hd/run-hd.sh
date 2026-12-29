#!/usr/bin/env bash
# Vita build of Melee HD in Docker (host side).   usage: run-hd.sh [all|build|link|gen|sh ...] [<name>]
#   all  (default): compile + link + VPK into $MELEE_HD_OUT/<name>  (name default: hd-local)
#   build         : compile only;  link: link + VPK from the last build;  gen: write build.ninja only;  sh "<cmd>": a shell in the container
#
# Environment (defaults in brackets):
#   VITA_BUILD_IMAGE   Docker image with clang/ld.lld (ThinLTO for vgx), ninja, python3, git   [melee-hd-vita-build:latest]
#   VITASDK_MOUNT      what is mounted read-only at /opt/vitasdk: a host folder or a Docker volume name (VitaSDK, GCC 15.2.0)   [vitasdk]
#   MELEE_HD_ROOT      the melee-hd checkout (mounted read-only at /src)   [three folders above this script]
#   MELEE_HD_DEPS      folder with lib/libvitaGL.a, libvitashark.a, libSceShaccCgExt.a, libmathneon.a, libtaihen_stub.a,
#                      libkubridge_stub_weak.a and include/vitaGL.h (tools/build_vita_deps.sh makes it)   [$MELEE_HD_ROOT/build-vita-deps]
#   MELEE_HD_TLS       mbedTLS for the Vita (include/, lib/libmbed*.a); optional   [$MELEE_HD_DEPS/tls]
#   MELEE_HD_OUT       results (one folder per <name>)   [$MELEE_HD_ROOT/build-vita-out]
#   MELEE_HD_PGO       PGO data: gcc/ (unpack_gcov.py) and vgx.profdata (release.sh)   [$MELEE_HD_ROOT/build-vita-pgo]
#   MELEE_HD_VOLUME    Docker volume for objects (incremental builds)   [melee-hd-work]
#   HD_LDEXTRA         extra link flags; test builds default to the exit-trace wraps (set it empty for none; release drops them)
# Every TC_* / MELEE_* / HD_* switch of gen_ninja.py and hd-link.sh is passed through (release.sh pins the release set).
set -uo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=${MELEE_HD_ROOT:-$(cd "$HERE/../../.." && pwd)}
IMAGE=${VITA_BUILD_IMAGE:-melee-hd-vita-build:latest}
SDK=${VITASDK_MOUNT:-vitasdk}
DEPS=${MELEE_HD_DEPS:-$ROOT/build-vita-deps}
TLS=${MELEE_HD_TLS:-$DEPS/tls}
OUT=${MELEE_HD_OUT:-$ROOT/build-vita-out}
PGO=${MELEE_HD_PGO:-$ROOT/build-vita-pgo}
VOL=${MELEE_HD_VOLUME:-melee-hd-work}
CMD=${1:-all}; [ $# -gt 0 ] && shift
NAME=${1:-hd-local}
HD_BACKEND=${HD_BACKEND:-gxm}
[ -d "$ROOT/platforms/vita-hd" ] || { echo "run-hd.sh: not a melee-hd checkout: $ROOT"; exit 2; }
if [ "$HD_BACKEND" = "gxm" ]; then
  [ -f "$DEPS/lib/libvitashark.a" ] || { echo "run-hd.sh: no $DEPS/lib/libvitashark.a (tools/build_vita_deps.sh, or set MELEE_HD_DEPS)"; exit 2; }
else
  [ -f "$DEPS/lib/libvitaGL.a" ] || { echo "run-hd.sh: no $DEPS/lib/libvitaGL.a (tools/build_vita_deps.sh, or set MELEE_HD_DEPS)"; exit 2; }
fi
mkdir -p "$OUT" "$PGO" "$TLS"
docker volume create "$VOL" >/dev/null
ENVS=(-e "HD_BACKEND=$HD_BACKEND")
for v in HD_STUB UNDEF_N MELEE_FETWO MELEE_O3_TUS MELEE_NOINIT_OFF VGX_SLIM_MELEE TC_RELEASE TC_PLAYER TC_NOTRAP TC_NOTS TC_LTO TC_VGX_THINLTO TC_OPT \
         TC_O3_GROUPS TC_PGO TC_PGO_DIR TC_PGO_GROUPS TC_VGX_PGO TC_VGX_PROFDATA TC_XFLAGS TC_CXXFLAGS TC_VGX_NDEBUG TC_LDFLAGS TC_WARN \
         TC_NEON_MEMOPS HD_HOT_ORDER \
         HD_RELEASE HD_SHADERPACK HD_KU_VERIFY HD_VGL_LIB HD_STDIO_GUARD MELEE_VERSION TITLE_ID PLAT_SKIP; do
  ENVS+=(-e "$v")
done
case "$CMD" in build|gen|sh) ARGS=("$@") ;; *) ARGS=("$NAME") ;; esac
_DEF_LDEXTRA="-Wl,--wrap=sceKernelExitProcess -Wl,--wrap=abort -Wl,--wrap=__assert_func -Wl,--wrap=exit"
[ "$HD_BACKEND" = "gl" ] && _DEF_LDEXTRA="$_DEF_LDEXTRA -Wl,--wrap=vglSwapBuffers"
exec docker run --rm \
  -e HD_LDEXTRA="${HD_LDEXTRA-$_DEF_LDEXTRA}" \
  -e HD_EXTRA="-I/tls/include ${HD_EXTRA:-}" -e PCSUP="${PCSUP-src/pc/misc.c,src/pc/region.c,src/pc/stb_vorbis.c,src/pc/net_sfx.c}" "${ENVS[@]}" \
  -v "$ROOT:/src:ro" -v "$SDK:/opt/vitasdk:ro" -v "$DEPS:/vdeps:ro" -v "$TLS:/tls:ro" -v "$VOL:/work" -v "$HERE:/build:ro" -v "$OUT:/out" \
  -v "$PGO:/profile:ro" "$IMAGE" bash /build/hd-inner.sh "$CMD" "${ARGS[@]}"
