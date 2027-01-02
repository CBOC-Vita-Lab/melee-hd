#!/usr/bin/env bash
# The Online Hub's screens and its keyboard, on the host (ASan + UBSan): mnonline_gold_fix_test.c includes mnonlinehub.c itself.  usage: run_hub_test.sh [outdir]
set -u
HERE=$(cd "$(dirname "$0")" && pwd); ROOT=$(cd "$HERE/../../../.." && pwd); OUT="${1:-/tmp/melee-hub-test}"; mkdir -p "$OUT"
gcc -g -O1 -w -std=gnu11 -fpermissive -fno-strict-aliasing -fwrapv -fsigned-char -fexec-charset=CP932 -fsanitize=address,undefined -fno-sanitize-recover=undefined \
  -DMELEE_HOST32=1 -DMELEE_HOST_GXSDK=1 -DMELEE_PC=1 -DTARGET_PC=1 \
  "-I$ROOT/extern/aurora/include" "-I$ROOT/src" "-I$ROOT/src/sdk_include" "-I$ROOT/sdk-gx/include" "-I$ROOT/vgx/include" -include "$ROOT/src/pc/compat.h" \
  "$HERE/mnonline_gold_fix_test.c" -o "$OUT/hub_test" -lm || exit 1
ASAN_OPTIONS=detect_leaks=0 "$OUT/hub_test" > "$OUT/hub.log" 2>&1; rc=$?
grep -E "^FAIL|runtime error|ERROR: Address" "$OUT/hub.log"; tail -1 "$OUT/hub.log"
exit $rc
