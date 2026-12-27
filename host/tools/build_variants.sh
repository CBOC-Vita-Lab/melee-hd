#!/bin/sh
# Build the host harness variants (each in its own build dir under $OUT, default <repo>/../melee-hd-build-host):
#   x64-stub   native x86-64, counting stub GX                      -> melee_host64
#   x64-gx     native x86-64, retail GX SDK -> vgx GL (Mesa/EGL)    -> melee_host64_gx   (+ melee_host_gx_scene)
#   arm-stub   armhf (qemu), counting stub GX                       -> melee_host32
#   arm-gx     armhf (qemu), retail GX SDK -> vgx null back end     -> melee_host32_gx   (+ melee_host_gx_scene)
# usage: host/tools/build_variants.sh [x64-stub|x64-gx|arm-stub|arm-gx|all]...
set -e
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${OUT:-$ROOT/../melee-hd-build-host}
mk() { # name, extra cmake args
    name=$1; shift
    cmake -S "$ROOT/host" -B "$OUT/$name" -G Ninja "$@" >/dev/null
    ninja -C "$OUT/$name"
}
[ $# -eq 0 ] && set -- all
for v in "$@"; do
    case $v in
    x64-stub) mk x64-stub ;;
    x64-gx)   mk x64-gx -DMELEE_HOST_GX=sdk -DMELEE_HOST_GX_BACKEND=gl ;;
    arm-stub) mk arm-stub -DCMAKE_TOOLCHAIN_FILE="$ROOT/host/toolchain-armhf-gcc.cmake" ;;
    arm-gx)   mk arm-gx -DCMAKE_TOOLCHAIN_FILE="$ROOT/host/toolchain-armhf-gcc.cmake" -DMELEE_HOST_GX=sdk -DMELEE_HOST_GX_BACKEND=null ;;
    all) "$0" x64-stub x64-gx arm-stub arm-gx ;;
    *) echo "unknown variant $v" >&2; exit 2 ;;
    esac
done
