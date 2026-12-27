#!/usr/bin/env bash
# Runs INSIDE melee-host-arm64 (see the job in reports/p1-onlinenet.md): N melee_host instances play one lockstep match over localhost UDP.
# usage: run_host_netplay.sh <exe> <players> <net-frames> <delay 0|1..6> [specs] [HDNET_SIM string]
# FILLS="00 a5 3c 5a": each instance finds other leftovers in its memory (MELEE_HOST_HEAP_FILL), as consoles with different pasts do.
# Inputs: scripted random pads per instance. Asserts identical per-frame checksums on all instances. Exit 0 = pass.
set -u
EXE=$1; N=$2; FR=$3; DELAY=$4; SPECS=${5:-0}; SIM=${6:-}
T=${HDNET_TEST_DIR:-/out/netplay}; mkdir -p $T; rm -f $T/ck.* $T/log.*
SRC=${SRC:-/src}
FILL=(${FILLS:-})
TOTAL=$((N+SPECS)); PIDS=""
for i in $(seq 0 $((TOTAL-1))); do
  python3 $SRC/platforms/vita-hd/net/tests/gen_pads.py $((i+101)) $((FR+3000)) > $T/pads.$i
  if [ $i -eq 0 ]; then ROLE=host; elif [ $i -lt $N ]; then ROLE=join; else ROLE=spec; fi
  ( [ -n "${FILL[$i]:-}" ] && export MELEE_HOST_HEAP_FILL=${FILL[$i]}
    HDNET_TEST_PLAYERS=$N HDNET_TEST_ROLE=$ROLE HDNET_PORT=$((42100+i)) HDNET_TEST_HOST=127.0.0.1:42100 HDNET_DELAY=$DELAY \
    HDNET_TEST_SPECS=$SPECS HDNET_SIM="$SIM" HDNET_CK_LOG=$T/ck.$i HDNET_RECONNECT_MS=6000 HDNET_NAME=p$i \
    MELEE_HOST_INPUT_FILE=$T/pads.$i MELEE_NO_ATTRACT=1 MELEE_EXIT_AFTER_FRAMES=${EXIT_FRAMES:-$((FR+900))} \
    timeout ${RUN_TIMEOUT:-900} $EXE /disc/GALE01.iso --vs $( [ -n "${STAGE:-}" ] && echo --stage $STAGE ) > $T/log.$i 2>&1; echo $? > $T/rc.$i ) &
  PIDS="$PIDS $!"
  [ $i -eq 0 ] && sleep 1
done
wait $PIDS
bad=0
for i in $(seq 0 $((TOTAL-1))); do
  echo "inst $i rc=$(cat $T/rc.$i) ck_lines=$(wc -l < $T/ck.$i 2>/dev/null) $(grep -c 'DESYNC' $T/log.$i) desync-lines"; grep -E "hdnet: (input delay|session ended|gave up)" $T/log.$i | tail -3
done
for i in $(seq 1 $((TOTAL-1))); do
  python3 - $T/ck.0 $T/ck.$i <<'PY' || bad=1
import sys
a=open(sys.argv[1]).read().split("\n"); b=open(sys.argv[2]).read().split("\n")
n=min(len(a),len(b))-1
d=[i for i in range(n) if a[i]!=b[i]]
print("compare %s vs %s: %d common frames, %s" % (sys.argv[1][-4:], sys.argv[2][-4:], n, "IDENTICAL" if not d else "FIRST DIFF at line %d (%s | %s)" % (d[0]+1,a[d[0]],b[d[0]])))
sys.exit(1 if d or n<200 else 0)
PY
done
[ $bad -eq 0 ] && echo NETPLAY-PASS || echo NETPLAY-FAIL
exit $bad
