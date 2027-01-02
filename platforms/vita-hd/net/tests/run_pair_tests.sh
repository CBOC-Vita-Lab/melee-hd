#!/usr/bin/env bash
# Online play security, on the host (ASan + UBSan): online_pair_test.cpp (one key per pair of players, whose address a frame may carry, replay) over the
# in-memory service, then over the real HTTP signaling against pair_service_fake.py; then the hostile-text tests. usage: run_pair_tests.sh [outdir]
set -u
HERE=$(cd "$(dirname "$0")" && pwd); N="$HERE/.."; VO="$N/vlink/online"; OUT="${1:-/tmp/melee-pair-test}"; mkdir -p "$OUT"
F=(-g -O1 -w -fsanitize=address,undefined "-I$N" "-I$N/vlink")
gcc -g -O1 -w -c "$VO/third_party/monocypher/monocypher.c" -o "$OUT/monocypher.o" || exit 1
printf '#include <stdarg.h>\nvoid pc_log_line(const char* f, ...) { (void)f; }\n' > "$OUT/log.c"; gcc -c "$OUT/log.c" -o "$OUT/log.o" || exit 1
O=()
for f in "$N"/vlink/{vlink,vlink_online,vlink_udp,np_glue,np_https,np_https_sys,np_keyboard_host}.cpp \
         "$VO"/{np_net,np_hash,np_turn,np_stun,np_peer,np_online,np_fault,np_signal_fake,np_signal_http,np_http,np_http_plain,np_udp_posix,np_upnp,np_natpmp,np_crypto}.cpp \
         "$HERE/online_pair_test.cpp"; do
  o="$OUT/$(basename "$f" .cpp).o"; g++ -std=gnu++17 "${F[@]}" -c "$f" -o "$o" || exit 1; O+=("$o")
done
g++ -fsanitize=address,undefined -o "$OUT/online_pair_test" "${O[@]}" "$OUT/monocypher.o" "$OUT/log.o" -lpthread || exit 1
rc=0
ASAN_OPTIONS=detect_leaks=0 "$OUT/online_pair_test" 2>"$OUT/pair.err" || { tail -3 "$OUT/pair.err"; rc=1; }
port=24611
for m in pair roomkey shared short; do
  python3 "$HERE/pair_service_fake.py" $port $m & srv=$!; sleep 1
  NO_PROXY=127.0.0.1 no_proxy=127.0.0.1 ASAN_OPTIONS=detect_leaks=0 "$OUT/online_pair_test" http $port $m 2>"$OUT/pair_$m.err" || { tail -3 "$OUT/pair_$m.err"; rc=1; }
  kill $srv; wait $srv 2>/dev/null; port=$((port+1))
done
# Hostile text from other consoles and the service: the cleaner and a joining console's name over UDP, then the game's text encoder.
for f in hdnet_core hdnet_auth hdnet_tx_udp; do g++ -std=gnu++17 "${F[@]}" -c "$N/$f.cpp" -o "$OUT/$f.o" || exit 1; done
g++ -std=gnu++17 "${F[@]}" -c "$HERE/hostile_text_test.cpp" -o "$OUT/hostile_text_test.o" || exit 1
g++ -fsanitize=address,undefined -o "$OUT/hostile_text_test" "$OUT"/{hostile_text_test,hdnet_core,hdnet_auth,hdnet_tx_udp,np_crypto,monocypher,log}.o -lpthread || exit 1
ASAN_OPTIONS=detect_leaks=0 "$OUT/hostile_text_test" || rc=1
bash "$HERE/sis_encode_test.sh" "$OUT/sis" || rc=1
# The online account file on a card that does not always answer
for f in hdnet_hub hdnet_tx_vlink; do g++ -std=gnu++17 "${F[@]}" -c "$N/$f.cpp" -o "$OUT/$f.o" || exit 1; done
g++ -std=gnu++17 "${F[@]}" "-I$N/../../../src" -c "$HERE/hdsvc_acct_test.cpp" -o "$OUT/hdsvc_acct_test.o" || exit 1
O_NO_PAIR=()
for o in "${O[@]}"; do [[ "$o" == *online_pair_test.o ]] || O_NO_PAIR+=("$o"); done
g++ -fsanitize=address,undefined -o "$OUT/hdsvc_acct_test" "$OUT"/{hdsvc_acct_test,hdnet_core,hdnet_auth,hdnet_tx_udp,hdnet_hub,hdnet_tx_vlink}.o "${O_NO_PAIR[@]}" "$OUT/monocypher.o" -lpthread || exit 1
ASAN_OPTIONS=detect_leaks=0 "$OUT/hdsvc_acct_test" || rc=1
# HD Settings <-> Online Settings Input Delay persistence & cold-start account safety
DELAY_ROOT="$OUT/hdset-delay-root"
rm -rf "$DELAY_ROOT"; mkdir -p "$DELAY_ROOT"
HDSET_CF=(-std=gnu11 -g -O1 -w -fsanitize=address,undefined "-I$N/../tests/stubs" "-I$N/../src" "-I$N/../../../vgx/include" "-I$N/../../../src" "-DMELEE_HD_ROOT=\"$DELAY_ROOT\"" "-DMELEE_OPTIONS_CONFIG_PATH=\"$DELAY_ROOT/config.txt\"")
gcc "${HDSET_CF[@]}" -c "$N/../src/options.c" -o "$OUT/hdset_options.o" || exit 1
gcc "${HDSET_CF[@]}" -c "$N/../src/hdset.c" -o "$OUT/hdset_bridge.o" || exit 1
gcc "${HDSET_CF[@]}" -c "$N/../tests/stubs/log_stub.c" -o "$OUT/hdset_log_stub.o" || exit 1
g++ -std=gnu++17 "${F[@]}" "-I$N/../../../src" "-I$N/../src" "-DTEST_HD_ROOT=\"$DELAY_ROOT\"" -c "$HERE/hdset_delay_test.cpp" -o "$OUT/hdset_delay_test.o" || exit 1
g++ -fsanitize=address,undefined -o "$OUT/hdset_delay_test" "$OUT"/{hdset_delay_test,hdset_options,hdset_bridge,hdset_log_stub,hdnet_core,hdnet_auth,hdnet_tx_udp,hdnet_hub,hdnet_tx_vlink}.o "${O_NO_PAIR[@]}" "$OUT/monocypher.o" -lpthread || exit 1
ASAN_OPTIONS=detect_leaks=0 "$OUT/hdset_delay_test" || rc=1
# The lobby's life cycle (a slot filled again, a match with nobody left), several consoles as processes.
g++ -std=gnu++17 "${F[@]}" -c "$HERE/hdnet_lobby_test.cpp" -o "$OUT/hdnet_lobby_test.o" || exit 1
g++ -fsanitize=address,undefined -o "$OUT/hdnet_lobby_test" "$OUT"/{hdnet_lobby_test,hdnet_core,hdnet_auth,hdnet_tx_udp,np_crypto,monocypher,log}.o -lpthread || exit 1
ASAN_OPTIONS=detect_leaks=0 "$OUT/hdnet_lobby_test" || rc=1
# The Wi-Fi link watch: a short drop is waited out in a match, not outside one.
g++ -std=gnu++17 "${F[@]}" "$HERE/linkwatch_test.cpp" -o "$OUT/linkwatch_test" || exit 1
"$OUT/linkwatch_test" || rc=1
# v1.2 netcode core: auto-delay hysteresis & step-down without pad_idle, spike rejection, manual delay, LAN flood & 64-entry ban ring, time-sync.
g++ -std=gnu++17 "${F[@]}" -c "$HERE/hdnet_v12_core_test.cpp" -o "$OUT/hdnet_v12_core_test.o" || exit 1
g++ -fsanitize=address,undefined -o "$OUT/hdnet_v12_core_test" "$OUT"/{hdnet_v12_core_test,hdnet_core,hdnet_auth,hdnet_tx_udp,np_crypto,monocypher,log}.o -lpthread || exit 1
ASAN_OPTIONS=detect_leaks=0 "$OUT/hdnet_v12_core_test" || rc=1
# v1.2 Vita frame pacer time-sync integration (60 Hz slowdown, clamping, 30 Hz cadence, offline zero-effect, menu30)
PACE_INC=("-I$N/../tests/stubs" "-I$N/../src" "-I$N/../../../vgx/include" "-I$N/../../../extern/aurora/include" "-I$N/../../../src" "-I$N/../../../src/sdk_include")
gcc -std=gnu11 -g -O1 -w -fsanitize=address,undefined -DTARGET_PC=1 -include stdint.h -include stdbool.h -include dolphin/types.h "${PACE_INC[@]}" -c "$N/../src/pace.c" -o "$OUT/pace.o" || exit 1
gcc -std=gnu11 -g -O1 -w -fsanitize=address,undefined -DTARGET_PC=1 -include stdint.h -include stdbool.h -include dolphin/types.h "${PACE_INC[@]}" -c "$HERE/pace_timesync_test.c" -o "$OUT/pace_timesync_test.o" || exit 1
gcc -fsanitize=address,undefined -o "$OUT/pace_timesync_test" "$OUT/pace.o" "$OUT/pace_timesync_test.o" || exit 1
ASAN_OPTIONS=detect_leaks=0 "$OUT/pace_timesync_test" || rc=1
[ $rc -eq 0 ] && echo "all online, account, hdset-delay, hostile-text, lobby, v1.2 core and pace timesync tests passed"
exit $rc
