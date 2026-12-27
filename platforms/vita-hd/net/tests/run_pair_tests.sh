#!/usr/bin/env bash
# Online play security, on the host (ASan + UBSan): online_pair_test.cpp (one key per pair of players, whose address a frame may carry, replay) over the
# in-memory service, then over the real HTTP signaling against pair_service_fake.py; then the hostile-text tests. usage: run_pair_tests.sh [outdir]
set -u
HERE=$(cd "$(dirname "$0")" && pwd); N=$HERE/..; VO=$N/vlink/online; OUT=${1:-/tmp/melee-pair-test}; mkdir -p "$OUT"
F="-g -O1 -w -fsanitize=address,undefined -I$N -I$N/vlink"
gcc -g -O1 -w -c $VO/third_party/monocypher/monocypher.c -o "$OUT/monocypher.o" || exit 1
printf '#include <stdarg.h>\nvoid pc_log_line(const char* f, ...) { (void)f; }\n' > "$OUT/log.c"; gcc -c "$OUT/log.c" -o "$OUT/log.o" || exit 1
O=""
for f in $N/vlink/{vlink,vlink_online,vlink_udp,np_glue,np_https,np_https_sys,np_keyboard_host}.cpp \
         $VO/{np_net,np_hash,np_turn,np_stun,np_peer,np_online,np_fault,np_signal_fake,np_signal_http,np_http,np_http_plain,np_udp_posix,np_upnp,np_natpmp,np_crypto}.cpp \
         $HERE/online_pair_test.cpp; do
  o=$OUT/$(basename $f .cpp).o; g++ -std=gnu++17 $F -c $f -o $o || exit 1; O="$O $o"
done
g++ -fsanitize=address,undefined -o "$OUT/online_pair_test" $O "$OUT/monocypher.o" "$OUT/log.o" -lpthread || exit 1
rc=0
ASAN_OPTIONS=detect_leaks=0 "$OUT/online_pair_test" 2>"$OUT/pair.err" || { tail -3 "$OUT/pair.err"; rc=1; }
port=24611
for m in pair roomkey shared short; do
  python3 "$HERE/pair_service_fake.py" $port $m & srv=$!; sleep 1
  NO_PROXY=127.0.0.1 no_proxy=127.0.0.1 ASAN_OPTIONS=detect_leaks=0 "$OUT/online_pair_test" http $port $m 2>"$OUT/pair_$m.err" || { tail -3 "$OUT/pair_$m.err"; rc=1; }
  kill $srv; wait $srv 2>/dev/null; port=$((port+1))
done
# Hostile text from other consoles and the service: the cleaner and a joining console's name over UDP, then the game's text encoder.
for f in hdnet_core hdnet_auth hdnet_tx_udp; do g++ -std=gnu++17 $F -c $N/$f.cpp -o "$OUT/$f.o" || exit 1; done
g++ -std=gnu++17 $F -c "$HERE/hostile_text_test.cpp" -o "$OUT/hostile_text_test.o" || exit 1
g++ -fsanitize=address,undefined -o "$OUT/hostile_text_test" "$OUT"/{hostile_text_test,hdnet_core,hdnet_auth,hdnet_tx_udp,np_crypto,monocypher,log}.o -lpthread || exit 1
ASAN_OPTIONS=detect_leaks=0 "$OUT/hostile_text_test" || rc=1
bash "$HERE/sis_encode_test.sh" "$OUT/sis" || rc=1
# The online account file on a card that does not always answer
for f in hdnet_hub hdnet_tx_vlink; do g++ -std=gnu++17 $F -c $N/$f.cpp -o "$OUT/$f.o" || exit 1; done
g++ -std=gnu++17 $F -I$N/../../../src -c "$HERE/hdsvc_acct_test.cpp" -o "$OUT/hdsvc_acct_test.o" || exit 1
g++ -fsanitize=address,undefined -o "$OUT/hdsvc_acct_test" "$OUT"/{hdsvc_acct_test,hdnet_core,hdnet_auth,hdnet_tx_udp,hdnet_hub,hdnet_tx_vlink}.o $(echo $O | sed "s#[^ ]*online_pair_test.o##") "$OUT/monocypher.o" -lpthread || exit 1
ASAN_OPTIONS=detect_leaks=0 "$OUT/hdsvc_acct_test" || rc=1
# The lobby's life cycle (a slot filled again, a match with nobody left), several consoles as processes.
g++ -std=gnu++17 $F -c "$HERE/hdnet_lobby_test.cpp" -o "$OUT/hdnet_lobby_test.o" || exit 1
g++ -fsanitize=address,undefined -o "$OUT/hdnet_lobby_test" "$OUT"/{hdnet_lobby_test,hdnet_core,hdnet_auth,hdnet_tx_udp,np_crypto,monocypher,log}.o -lpthread || exit 1
ASAN_OPTIONS=detect_leaks=0 "$OUT/hdnet_lobby_test" || rc=1
[ $rc -eq 0 ] && echo "all online, account, hostile-text and lobby tests passed"
exit $rc
