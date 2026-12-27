#!/bin/sh
# Material write tracking test (no disc): host/tests/run_matrk_test.sh        (the audit of the writers: tools/matrk/audit.sh <outdir>)
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
R=$(cd "$HERE/../.." && pwd)
OUT=${MATRK_TEST_OUT:-${TMPDIR:-/tmp}/matrk_test}
mkdir -p "$OUT"
gcc -DMELEE_HOST32=1 -DMELEE_PC=1 -DTARGET_PC=1 -O1 -g -std=gnu11 -w -fno-strict-aliasing -fwrapv -fsigned-char -ftrivial-auto-var-init=zero \
    -include "$R/src/pc/compat.h" -I"$R/extern/aurora/include" -I"$R/src" -I"$R/src/sdk_include" -I"$R/sdk-gx/include" -I"$R/vgx/include" \
    -I"$R/src/sysdolphin/baselib" "$HERE/matrk_test.c" -o "$OUT/matrk_test" -lm -no-pie -fPIC -Wl,--unresolved-symbols=ignore-all
"$OUT/matrk_test"
