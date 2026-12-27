#!/bin/sh
# Math fast-path tests.  Usage: host/tests/mathfast/run_mathfast_test.sh [all|exact|fast|rsqrte|err]   (needs arm-linux-gnueabihf-gcc + qemu-arm)
#  exact: MELEE_MTX_FAST=1 MELEE_VEC_FAST=0 -> every function bit-identical to the original C in ref/ (randomised + edge cases, NaNs compare equal)
#  fast : defaults (NEON concat unguarded, vsqrt/vdiv vectors) -> concat identical except denormal/NaN lanes, vector functions within a few ulp
#  rsqrte: fastmath.h ppc_rsqrte over all 2^32 floats and fmaf over 2e8 random triples (x86-64, ~25 s)
#  err  : sin/cos fast path error vs the exact pc_sinf/pc_cosf (x86-64)
set -e
HERE=$(cd "$(dirname "$0")" && pwd); R=$(cd "$HERE/../../.." && pwd)
OUT=${MATHFAST_OUT:-${TMPDIR:-/tmp}/mathfast_test}; mkdir -p "$OUT"
WHAT=${1:-all}; N=${N:-1000000}
AUR=$R/extern/aurora/lib/dolphin/mtx
INC="-I$R/extern/aurora/include -w -O2 -ffp-contract=off -fno-fast-math"
ARM="arm-linux-gnueabihf-gcc -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard"
QEMU="qemu-arm -L /usr/arm-linux-gnueabihf"
build_arm() { # name flags...
    name=$1; shift; d=$OUT/$name; mkdir -p $d
    for f in mtx mtxvec vec; do
        $ARM $INC -DMELEE_MTX_FAST=0 -DMELEE_VEC_FAST=0 -DMELEE_NO_FASTMATH -DNDEBUG -I$HERE/ref -c $HERE/ref/$f.c -o $d/ref_$f.o
        arm-linux-gnueabihf-nm --defined-only $d/ref_$f.o | awk '$2=="T"||$2=="t"{print $3" ref_"$3}' > $d/syms_$f.txt
        arm-linux-gnueabihf-objcopy --redefine-syms=$d/syms_$f.txt $d/ref_$f.o
        $ARM $INC "$@" -I$AUR -c $AUR/$f.c -o $d/new_$f.o
    done
    $ARM $INC -c $HERE/mtxtest.c -o $d/test.o; $ARM $INC -c $HERE/vecerr.c -o $d/vecerr.o
    $ARM $d/test.o $d/ref_*.o $d/new_*.o -lm -o $d/mtxtest
    $ARM $d/vecerr.o $d/ref_*.o $d/new_*.o -lm -o $d/vecerr
}
case $WHAT in exact|all) echo "== exact build (must show 0 mismatches)"; build_arm exact -DMELEE_MTX_FAST=1 -DMELEE_VEC_FAST=0; $QEMU $OUT/exact/mtxtest $N;
  echo "== NEON guarded build (MELEE_MTX_FAST=2, also exact)"; build_arm guard -DMELEE_MTX_FAST=2 -DMELEE_VEC_FAST=0; $QEMU $OUT/guard/mtxtest $N ;; esac
case $WHAT in fast|all) echo "== default (fast) build: mismatches only in denormal/NaN lanes, vector error in ulp"; build_arm fast; $QEMU $OUT/fast/mtxtest $N || true; $QEMU $OUT/fast/vecerr ;; esac
case $WHAT in rsqrte|all) gcc -O2 -ffp-contract=off -I$R/extern/aurora/include -I$AUR -o $OUT/rsq $HERE/fastmath_rsqrte_test.c -lm; $OUT/rsq 0 0xffffffff
  gcc -O2 -ffp-contract=off -I$R/extern/aurora/include -I$AUR -o $OUT/fma $HERE/fastmath_fmaf_test.c -lm; $OUT/fma 200000000 ;; esac
case $WHAT in err|all) L=$R/src/pc/libm; gcc -O2 -ffp-contract=off -DMELEE_FAST_TRIG=0 -I$L -o $OUT/errtest $HERE/errtest.c $L/pc_sinf.c $L/pc_cosf.c $L/pc_sindf.c $L/pc_cosdf.c $L/pc_rem_pio2f.c $L/pc_rem_pio2_large.c -lm; $OUT/errtest ;; esac
