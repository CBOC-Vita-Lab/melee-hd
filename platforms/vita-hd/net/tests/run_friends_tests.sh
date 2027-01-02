#!/usr/bin/env bash
# Friends and direct connect by code on the host (ASan + UBSan): the client's views with canned answers, and, given a checkout of the online service
# (node >= 22.5, curl), three clients adding, inviting and calling each other through its local copy. usage: run_friends_tests.sh [outdir] [service-dir]
set -u
HERE=$(cd "$(dirname "$0")" && pwd); N="$HERE/.."; VO="$N/vlink/online"; OUT="${1:-/tmp/melee-friends-test}"; SRV="${2:-}"; mkdir -p "$OUT"; export MELEE_ONLINE_DIR="$OUT"
F=(-g -O1 -w -fsanitize=address,undefined "-I$N" "-I$N/vlink")
gcc -g -O1 -w -c "$VO/third_party/monocypher/monocypher.c" -o "$OUT/monocypher.o" || exit 1
O=()
for f in "$N"/{hdnet_core,hdnet_auth,hdnet_tx_udp,hdnet_hub,hdnet_tx_vlink}.cpp "$N"/vlink/{vlink,vlink_online,vlink_udp,np_glue,np_https,np_https_sys,np_keyboard_host}.cpp \
         "$VO"/{np_net,np_hash,np_turn,np_stun,np_peer,np_online,np_fault,np_signal_fake,np_signal_http,np_http,np_http_plain,np_udp_posix,np_upnp,np_natpmp,np_crypto}.cpp \
         "$HERE/hdsvc_friends_test.cpp"; do
  o="$OUT/$(basename "$f" .cpp).o"; g++ -std=gnu++17 "${F[@]}" "-I$N/../../../src" -c "$f" -o "$o" || exit 1; O+=("$o")
done
g++ -fsanitize=address,undefined -o "$OUT/hdsvc_friends_test" "${O[@]}" "$OUT/monocypher.o" -lpthread || exit 1
export ASAN_OPTIONS=detect_leaks=0 NO_PROXY=127.0.0.1 no_proxy=127.0.0.1
rc=0
timeout 60 "$OUT/hdsvc_friends_test" || rc=1
if [ -n "$SRV" ]; then
  port=${PORT:-24690}; D="$OUT/meet"; rm -rf "$D"; mkdir -p "$D"
  FRIENDS_MAX=1 timeout 300 node "$SRV/fake/server.mjs" --http-port $port --https-port $((port+1)) > "$OUT/server.log" 2>&1 & srv=$!
  sleep 2
  pids=()
  for role in c b a; do
    timeout 240 "$OUT/hdsvc_friends_test" "http://127.0.0.1:$port" "$D" $role > "$OUT/$role.log" 2>&1 & pids+=($!)
  done
  for p in "${pids[@]}"; do wait $p || rc=1; done
  kill $srv 2>/dev/null; wait $srv 2>/dev/null
  cat "$OUT"/{a,b,c}.log
fi
[ $rc -eq 0 ] && echo "all friends tests passed"
exit $rc
