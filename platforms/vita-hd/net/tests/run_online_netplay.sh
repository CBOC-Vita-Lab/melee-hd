#!/usr/bin/env bash
# Runs INSIDE melee-host-arm64: N melee_host instances start a lockstep match THROUGH THE SERVICE (a local copy of the server, HDSVC_URL), play it over the
# vendored net stack (STUN -> signaling -> hole punch on localhost) and report the result.
# usage: run_online_netplay.sh <exe> <players> <net-frames> <flow quick|room> [specs]
# Needs HDSVC_URL (http://host.docker.internal:PORT). Asserts identical per-frame checksums on all instances. Exit 0 = pass.
set -u
EXE=$1; N=$2; FR=$3; FLOW=$4; SPECS=${5:-0}
T=${HDNET_TEST_DIR:-/out/online}; mkdir -p $T; rm -rf $T/ck.* $T/log.* $T/acct.* $T/room.txt $T/rc.*
SRC=${SRC:-/src}
MYIP=$(hostname -i | awk '{print $1}')   # the service refuses loopback endpoints: the container's own address stands in for the public one
python3 $SRC/platforms/vita-hd/net/tests/stun_responder.py 3478 $MYIP & STUN=$!
sleep 0.5
TOTAL=$((N+SPECS)); PIDS=""
for i in $(seq 0 $((TOTAL-1))); do
  python3 $SRC/platforms/vita-hd/net/tests/gen_pads.py $((i+101)) $((FR+3000)) > $T/pads.$i
  mkdir -p $T/acct.$i
  if [ $i -eq 0 ]; then ROLE=host; elif [ $i -lt $N ]; then ROLE=join; else ROLE=spec; fi
  ( HDSVC_TRACE=1 HDNET_TEST_ONLINE=1 HDNET_TEST_FLOW=$FLOW HDNET_TEST_ROOMFILE=$T/room.txt MELEE_ONLINE_DIR=$T/acct.$i \
    MLH_NET_STUN=$MYIP:3478 MLH_NET_LOCAL_IP=$MYIP MLH_LAN_MODE=online \
    HDNET_TEST_PLAYERS=$N HDNET_TEST_ROLE=$ROLE HDNET_TEST_SPECS=$SPECS HDNET_DELAY=${DELAY:-0} HDNET_CK_LOG=$T/ck.$i HDNET_RECONNECT_MS=6000 HDNET_NAME=${NAMEPFX:-T$RANDOM}p$i \
    MELEE_HOST_INPUT_FILE=$T/pads.$i MELEE_NO_ATTRACT=1 MELEE_EXIT_AFTER_FRAMES=${EXIT_FRAMES:-$((FR+900))} \
    timeout ${RUN_TIMEOUT:-600} $EXE /disc/GALE01.iso --vs > $T/log.$i 2>&1; echo $? > $T/rc.$i ) &
  PIDS="$PIDS $!"
  sleep 1
done
wait $PIDS
kill $STUN 2>/dev/null
bad=0
for i in $(seq 0 $((TOTAL-1))); do
  echo "inst $i rc=$(cat $T/rc.$i) ck_lines=$(wc -l < $T/ck.$i 2>/dev/null) desync=$(grep -c DESYNC $T/log.$i)"
  grep -E "hdnet online test|hdnet hub|result of match" $T/log.$i | tail -6
done
for i in $(seq 1 $((N-1))); do
  python3 - $T/ck.0 $T/ck.$i <<'PY' || bad=1
import sys
a=open(sys.argv[1]).read().split("\n"); b=open(sys.argv[2]).read().split("\n")
n=min(len(a),len(b))-1
d=[i for i in range(n) if a[i]!=b[i]]
print("compare %s vs %s: %d common frames, %s" % (sys.argv[1][-4:], sys.argv[2][-4:], n, "IDENTICAL" if not d else "FIRST DIFF at line %d" % (d[0]+1)))
sys.exit(1 if d or n<200 else 0)
PY
done
[ $bad -eq 0 ] && echo ONLINE-NETPLAY-PASS || echo ONLINE-NETPLAY-FAIL
exit $bad
