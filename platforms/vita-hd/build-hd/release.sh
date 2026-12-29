#!/usr/bin/env bash
# The Melee HD release VPK.   usage: release.sh [<name>]   (default name: release-<VERSION>)
# Pins the release set on top of run-hd.sh (same environment for paths: MELEE_HD_ROOT, MELEE_HD_DEPS, MELEE_HD_PGO, MELEE_HD_OUT, ...):
#   TC_PLAYER=1        -DMELEE_VITA_RELEASE=1: no test logging, no exit trace, config.txt limited to the release allowlist
#   HD_RELEASE=1       a missing shader pack, a failed tools/check_release_elf.py or a ku* call outside the guard stops the build
#   TC_PGO=use / TC_VGX_PGO=use   the on-Vita profiles in $MELEE_HD_PGO (gcc/ and vgx.profdata; BUILDING-VITA.md section 5)
#   HD_LDEXTRA=""      no test-build link wraps
#   title "Melee HD", APP_VER from VERSION (hd-link.sh), shader pack $MELEE_HD_SHADERPACK -> app0:shaderpack/melee-hd.vsp
# The result: $MELEE_HD_OUT/<name>/Melee-HD-Vita.vpk (+ eboot.bin, melee_hd.elf, melee_hd.map, ku_refs.txt, SHA256SUMS).
set -euo pipefail
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=${MELEE_HD_ROOT:-$(cd "$HERE/../../.." && pwd)}
VER=$(head -n1 "$ROOT/VERSION" | tr -d '\r\n ')
NAME=${1:-release-$VER}
PGO=${MELEE_HD_PGO:-$ROOT/build-vita-pgo}
HD_BACKEND=${HD_BACKEND:-gxm}
PACK_EXT=gxp
[ "$HD_BACKEND" = "gl" ] && PACK_EXT=vsp
PACK=${MELEE_HD_SHADERPACK:-$PGO/../build-vita-shaderpack/melee-hd.$PACK_EXT}
if [ -n "${TC_PGO-use}" ] && { [ ! -d "$PGO/gcc" ] || [ ! -f "$PGO/vgx.profdata" ]; }; then
  echo "release.sh: no PGO data in $PGO (gcc/ and vgx.profdata); TC_PGO= TC_VGX_PGO= builds without"; exit 2
fi
[ -f "$PACK" ] || { echo "release.sh: no shader pack at $PACK (MELEE_HD_SHADERPACK; docs/SHADERPACK.md)"; exit 2; }
# The pack is read from the build folder's mount: stage it there for the run (release/ is ignored by git).
mkdir -p "$HERE/release"
cp -f "$PACK" "$HERE/release/melee-hd.$PACK_EXT"
export HD_BACKEND TC_PLAYER=1 HD_RELEASE=1 HD_LDEXTRA=""
export TC_PGO=${TC_PGO-use} TC_PGO_DIR=${TC_PGO_DIR:-/profile/gcc} TC_VGX_PGO=${TC_VGX_PGO-use} TC_VGX_PROFDATA=${TC_VGX_PROFDATA:-/profile/vgx.profdata}
export HD_SHADERPACK="/build/release/melee-hd.$PACK_EXT"
echo "release.sh: Melee HD $VER -> $NAME (PGO gcc=$TC_PGO vgx=$TC_VGX_PGO, pack $(sha256sum "$PACK" | cut -c1-16))"
exec bash "$HERE/run-hd.sh" all "$NAME"
