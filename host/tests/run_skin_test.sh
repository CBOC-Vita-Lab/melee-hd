#!/bin/sh
# Skin worker test (no disc).  Usage: host/tests/run_skin_test.sh [x64|x64-tsan|armhf|all]   (default all)
# x64: scalar kernels.  armhf: Cortex-A9 NEON hard-float under qemu-arm, three builds: scalar kernels, NEON kernels in aurora's order
# (-DMELEE_SKIN_NEON=1; TARGET_VITA implies it) and NEON kernels in vgx's order (-DMELEE_SKIN_NEON_VGX=1).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$HERE/../.." && pwd)
OUT=${SKIN_TEST_OUT:-${TMPDIR:-/tmp}/skin_test}
mkdir -p "$OUT"
WHAT=${1:-all}
COMMON="-DMELEE_HOST32=1 -DMELEE_PC=1 -DTARGET_PC=1 -O2 -std=gnu11 -w -fno-strict-aliasing -fwrapv -ffp-contract=off -fno-fast-math \
 -ftrivial-auto-var-init=zero -fsigned-char -fexec-charset=CP932 -include $R/src/pc/compat.h \
 -I$R/extern/aurora/include -I$R/src -I$R/src/sdk_include -I$R/src/sysdolphin/baselib"
AUR=$R/extern/aurora/lib/dolphin/mtx
SRCS="$HERE/skin_worker_test.c $R/src/sysdolphin/baselib/skin_worker.c $R/src/sysdolphin/baselib/displayfunc.c $R/src/sysdolphin/baselib/mtx.c \
 $AUR/mtx.c $AUR/mtxvec.c $AUR/vec.c $AUR/mtx44.c $AUR/quat.c"
build_run() { # name cc flags run-prefix
    name=$1; cc=$2; flags=$3; runner=$4
    echo "== $name"
    $cc $COMMON $flags $SRCS -o "$OUT/skin_test_$name" -lm -lpthread -no-pie -Wl,--unresolved-symbols=ignore-all
    $runner "$OUT/skin_test_$name"
}
case $WHAT in x64|all) build_run x64 gcc "-fPIC -g" "" ;; esac
case $WHAT in x64-tsan|all) build_run x64-tsan gcc "-fPIC -g -fsanitize=thread" "" ;; esac
ARM="-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -fPIC"
QEMU="qemu-arm -L /usr/arm-linux-gnueabihf"
case $WHAT in armhf|all) build_run armhf-scalar arm-linux-gnueabihf-gcc "$ARM" "$QEMU" ;; esac
case $WHAT in armhf|all) build_run armhf-neon arm-linux-gnueabihf-gcc "$ARM -DMELEE_SKIN_NEON=1" "$QEMU" ;; esac
case $WHAT in armhf|all) build_run armhf-neon-vgx arm-linux-gnueabihf-gcc "$ARM -DMELEE_SKIN_NEON_VGX=1" "$QEMU" ;; esac
