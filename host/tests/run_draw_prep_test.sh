#!/bin/sh
# Draw prep test (docs/DRAW_PREP.md; no disc).  Usage: host/tests/run_draw_prep_test.sh [x64|x64-tsan|armhf|all]   (default x64)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$HERE/../.." && pwd)
OUT=${DPREP_TEST_OUT:-${TMPDIR:-/tmp}/draw_prep_test}
mkdir -p "$OUT"
WHAT=${1:-x64}
COMMON="-DMELEE_HOST32=1 -DMELEE_PC=1 -DTARGET_PC=1 -DMELEE_NO_SKIN_WORKER -std=gnu11 -w -fno-strict-aliasing -fwrapv -ffp-contract=off -fno-fast-math \
 -ftrivial-auto-var-init=zero -fsigned-char -fexec-charset=CP932 -include $R/src/pc/compat.h \
 -I$R/extern/aurora/include -I$R/src -I$R/src/sdk_include -I$R/sdk-gx/include -I$R/vgx/include -I$R/src/sysdolphin/baselib"
AUR=$R/extern/aurora/lib/dolphin/mtx
SRCS="$HERE/draw_prep_test.c $R/src/sysdolphin/baselib/draw_prep.c $R/src/sysdolphin/baselib/displayfunc.c $R/src/sysdolphin/baselib/mtx.c \
 $R/platforms/vita-hd/src/core3_anim.c $AUR/mtx.c $AUR/mtxvec.c $AUR/vec.c $AUR/mtx44.c $AUR/quat.c"
build_run() { # name cc flags run-prefix
    echo "== draw prep, $1"
    $2 $COMMON $3 $SRCS -o "$OUT/draw_prep_test_$1" -lm -lpthread -no-pie -Wl,--unresolved-symbols=ignore-all
    $4 "$OUT/draw_prep_test_$1"
}
case $WHAT in x64|all) build_run x64 gcc "-O2 -fPIC -g" "" ;; esac
# (draw_prep_tsan.supp names the one race the design allows, by its writer)
case $WHAT in x64-tsan|all) TSAN_OPTIONS="suppressions=$HERE/draw_prep_tsan.supp print_suppressions=1 ${TSAN_OPTIONS:-}" DPREP_TEST_N=${DPREP_TEST_N:-10} build_run x64-tsan gcc "-O1 -fPIC -g -fsanitize=thread" "" ;; esac
case $WHAT in armhf|all) DPREP_TEST_N=${DPREP_TEST_N:-10} build_run armhf arm-linux-gnueabihf-gcc "-O2 -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -fPIC" "qemu-arm -L /usr/arm-linux-gnueabihf" ;; esac
