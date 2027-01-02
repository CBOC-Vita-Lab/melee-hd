#!/bin/sh
# Host tests of the platform layer: strict-60 pacer, disc layer (ISO vs cooked), cook tool, core table.  No VitaSDK, no game data needed.
# usage: tests/run_tests.sh      (needs gcc, python3; the core test also needs g++)
set -e
cd "$(dirname "$0")/.."
REPO=$(cd ../.. && pwd)
T=${TMPDIR:-/tmp}/melee-hd-vita-tests.$$
mkdir -p "$T"
trap 'rm -rf "$T"' EXIT
CF="-O1 -g -Wall -Wextra -Wno-unused-parameter -Wno-unused-function -Wno-sign-compare -Itests/stubs -Isrc"
echo "== pace"
gcc $CF tests/pace_test.c -o "$T/pace_test"
"$T/pace_test"
echo "== menu30 (menu_cadence.h: a steady 30 for screens outside a match that cannot hold 60)"
gcc $CF tests/menu_cadence_test.c -o "$T/menu_cadence_test"
"$T/menu_cadence_test"
echo "== alarm gate and the scene loop wait"
gcc $CF tests/alarm_gate_test.c -o "$T/alarm_gate_test"
"$T/alarm_gate_test"
echo "== present governor (display queue lag)"
gcc $CF tests/lag_test.c -o "$T/lag_test"
"$T/lag_test"
echo "== pad stick pipeline + mapping"
gcc $CF tests/pad_stick_test.c -lm -o "$T/pad_stick_test"
"$T/pad_stick_test" > /dev/null
echo "== pad.c on a fake controller (matches, menus, pause overlay, PS TV)"
gcc $CF -I"$REPO/extern/aurora/include" -I"$REPO/src" -DTARGET_PC=1 -include stdint.h -include stdbool.h -include dolphin/types.h tests/pad_runtime_test.c tests/stubs/log_stub.c -o "$T/pad_runtime_test"
"$T/pad_runtime_test"
echo "== rumble: the game's motor commands reach the pad the right way round (0 stop, 1 rumble, 2 stop hard)"
gcc $CF -I"$REPO/extern/aurora/include" -I"$REPO/src" -DTARGET_PC=1 -include stdint.h -include stdbool.h -include dolphin/types.h tests/rumble_cmd_test.c tests/stubs/log_stub.c -o "$T/rumble_cmd_test"
"$T/rumble_cmd_test"
echo "== display queue thread (4 KiB stack): no files, logs or printf"
python3 -I tests/test_display_thread.py
echo "== Frame Rate 30 input latch"
gcc $CF tests/pad_latch_test.c -lpthread -o "$T/pad_latch_test"
"$T/pad_latch_test"
echo "== keep-awake policy"
gcc $CF tests/keep_awake_test.c -o "$T/keep_awake_test"
"$T/keep_awake_test"
gcc $CF tests/suspend_watch_test.c -o "$T/suspend_watch_test"
gcc $CF tests/power_flags_test.c -o "$T/power_flags_test"
"$T/power_flags_test"
gcc $CF -Wno-unused-variable -ffunction-sections -Wl,--gc-sections tests/power_net_test.c -o "$T/power_net_test"
"$T/power_net_test"
"$T/suspend_watch_test"
# The body font of the screens is generated (git-ignored): made here when the tree has none, and never skipped.
if [ ! -f src/bootui_font.inc ]; then
    FONT=${MELEE_BOOT_FONT:-/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf}
    echo "== making src/bootui_font.inc from $FONT"
    if ! python3 -I build-hd/make_boot_font.py "$FONT" "$T/bootui_font.inc"; then
        echo "FAIL: src/bootui_font.inc is missing and cannot be made (needs Pillow and DejaVuSans.ttf; set MELEE_BOOT_FONT=<path to it>)" >&2
        exit 1
    fi
    mv "$T/bootui_font.inc" src/bootui_font.inc
fi
echo "== boot / loading / error screens (controller, simulated clock)"
gcc $CF -c src/bootui.c -o "$T/bootui.o"
gcc $CF tests/bootui_ctl_test.c src/bootui_ctl.c "$T/bootui.o" -lm -o "$T/bootui_ctl_test"
"$T/bootui_ctl_test" >/dev/null
echo "== loading progress (weighted steps, percentage, compile overlay) and the no-progress watch"
gcc $CF tests/bootui_load_test.c src/bootui_ctl.c "$T/bootui.o" -lm -o "$T/bootui_load_test"
"$T/bootui_load_test"
echo "== cook tool self-test"
python3 -I tools/cook_melee.py --self-test
echo "== disc layer"
python3 -I - "$T" <<'PY'
import sys, importlib.util
spec = importlib.util.spec_from_file_location("cook", "tools/cook_melee.py"); m = importlib.util.module_from_spec(spec); spec.loader.exec_module(m)
t = sys.argv[1]
m.make_fake_iso(t + "/fake.iso")
m.cook(t + "/fake.iso", t + "/cooked")
m.cook(t + "/fake.iso", t + "/flat", flat=True)
PY
gcc $CF -I"$REPO/vgx/include" tests/disc_test.c src/disc.c src/disc_cache.c src/options.c tests/stubs/log_stub.c -lpthread -o "$T/disc_test"
"$T/disc_test" "$T/fake.iso" "$T/cooked" "$T/flat"
echo "== DevCom queue with the RAM-cache DVD->ARAM fast path (the game's devcom.c)"
gcc -O1 -g -std=gnu11 -fpermissive -w -fsigned-char -DMELEE_HOST32=1 -DMELEE_PC=1 -DTARGET_PC=1 -include "$REPO/src/pc/compat.h" -I"$REPO/extern/aurora/include" \
    -I"$REPO/src" -I"$REPO/src/sdk_include" -I"$REPO/sdk-gx/include" tests/devcom_test.c -ffunction-sections -Wl,--gc-sections -o "$T/devcom_test"
"$T/devcom_test"
echo "== UCF: dash back and shield drop in the game's own code, the switch, the room rule"
gcc -O1 -g -std=gnu11 -fpermissive -w -fsigned-char -DMELEE_HOST32=1 -DMELEE_PC=1 -DTARGET_PC=1 -include "$REPO/src/pc/compat.h" -I"$REPO/extern/aurora/include" \
    -I"$REPO/src" -I"$REPO/src/sdk_include" -I"$REPO/sdk-gx/include" -ffunction-sections -c tests/ucf_test.c -o "$T/ucf_test.o"
gcc $CF -I"$REPO/vgx/include" -DMELEE_HD_ROOT="\"$T/ucfroot\"" -c src/options.c -o "$T/ucf_options.o"
gcc $CF -c tests/stubs/log_stub.c -o "$T/ucf_log_stub.o"
gcc "$T/ucf_test.o" "$T/ucf_options.o" "$T/ucf_log_stub.o" -Wl,--gc-sections -o "$T/ucf_test"
"$T/ucf_test"
echo "== results screen: a player's camera leaves out only fighters it cannot see (gm_1798.c)"
gcc -O1 -g -std=gnu11 -fpermissive -w -fsigned-char -DMELEE_HOST32=1 -DMELEE_PC=1 -DTARGET_PC=1 -include "$REPO/src/pc/compat.h" -I"$REPO/extern/aurora/include" \
    -I"$REPO/src" -I"$REPO/src/sdk_include" -I"$REPO/sdk-gx/include" -ffunction-sections -Wl,--gc-sections tests/results_view_test.c -lm -o "$T/results_view_test"
"$T/results_view_test"
echo "== multisampling per scene: Auto 60's steps, Max Quality's 4x"
g++ -O1 -std=c++17 -Wall -Wextra tests/msaa_policy_test.cpp -o "$T/msaa_policy_test"
"$T/msaa_policy_test"
echo "== shader pack tool, present shaders (Edge Smoothing: five plain reads, no branch)"
python3 -I tests/test_gxm_pack.py 2> "$T/gxm_pack.log" || { cat "$T/gxm_pack.log"; exit 1; }
echo "== release config.txt allow-list (KNOWN-ISSUES.md Recovery Switches), Max Quality / Auto 60 switches"
mkdir -p "$T/optroot"
gcc $CF -I"$REPO/vgx/include" -DMELEE_OPTIONS_FORCE_RELEASE_CFG -DMELEE_HD_ROOT="\"$T/optroot\"" -DMELEE_OPTIONS_CONFIG_PATH="\"$T/optroot/config.txt\"" \
    tests/options_release_test.c src/options.c tests/stubs/log_stub.c -o "$T/options_release_test"
"$T/options_release_test" "$REPO/KNOWN-ISSUES.md" "$T/optroot/config.txt"
echo "== crash-safe file replace: recovery prefers a complete .tmp over .bak"
mkdir -p "$T/safe"
gcc $CF tests/safe_replace_test.c -o "$T/safe_replace_test"
"$T/safe_replace_test" "$T/safe"
echo "== memory card: buffered writes, completion queue, damaged index (rebuild / read-only)"
CARD_CF="-DTARGET_PC=1 -DMELEE_PC=1 -I../../sdk-gx/include -I$REPO/vgx/include -I$REPO/extern/aurora/include -I$REPO/src -I$REPO/src/sdk_include -include game_compat/vita_compat.h"
gcc $CF $CARD_CF -DMELEE_HD_ROOT="\"/tmp/mhd-card.$$\"" tests/card_index_test.c tests/stubs/log_stub.c -o "$T/card_index_test"
"$T/card_index_test"
echo "== memory card: power loss, I/O errors and a full card at every step (the console's sceIo path)"
gcc $CF $CARD_CF -w -DMELEE_HD_ROOT="\"/tmp/mhd-fault.$$\"" tests/card_fault_test.c tests/stubs/log_stub.c -o "$T/card_fault_test"
echo "== memory card and settings: a card that does not give a file (three answers, ask the player, tell before an older copy)"
gcc $CF $CARD_CF -w -DMELEE_HD_ROOT="\"/tmp/mhd-readfail.$$\"" tests/card_read_fail_test.c tests/stubs/log_stub.c -o "$T/card_read_fail_test"
"$T/card_read_fail_test"
gcc $CF -I"$REPO/vgx/include" -DMELEE_HD_ROOT="\"/tmp/mhd-optfail.$$\"" -DMELEE_OPTIONS_CONFIG_PATH="\"/tmp/mhd-optfail.$$/config.txt\"" tests/options_read_fail_test.c tests/stubs/log_stub.c -o "$T/options_read_fail_test"
"$T/options_read_fail_test"
"$T/card_fault_test"
echo "== log: buffered, written outside the lock, reopened after a dead file"
gcc $CF -DMELEE_HD_ROOT="\"/tmp/mhd-log.$$\"" tests/log_test.c src/vita_log.c -lpthread -o "$T/log_test"
"$T/log_test"
echo "== launch guard / Safe Start"
gcc $CF -I"$REPO/vgx/include" -DMELEE_HD_ROOT="\"/tmp/mhd-guard.$$\"" tests/launch_guard_test.c src/launch_guard.c src/options.c tests/stubs/log_stub.c -o "$T/launch_guard_test"
"$T/launch_guard_test"
echo "== core table"
for f in tests/cores_test.cpp tests/host_kernel.cpp src/vita_cores.cpp; do g++ -std=gnu++17 $CF -I"$REPO/vgx/include" -c $f -o "$T/$(basename $f).o"; done
gcc $CF -I"$REPO/vgx/include" -c src/options.c -o "$T/options.o"
gcc $CF -c tests/stubs/log_stub.c -o "$T/log_stub.o"
g++ "$T"/cores_test.cpp.o "$T"/host_kernel.cpp.o "$T"/vita_cores.cpp.o "$T"/options.o "$T"/log_stub.o -lpthread -o "$T/cores_test"
"$T/cores_test"
echo "== back end: uniform images made on the helper core (GXV_BE_PREP)"
g++ -std=gnu++20 -O2 -w -I"$REPO/vgx/vgx/src" -I"$REPO/vgx/vgx/third_party" -isystem "$REPO/vgx/include" tests/be_prep_test.cpp -lpthread -o "$T/be_prep_test"
"$T/be_prep_test"
echo "== title art (pipeline, worker against a fake console, PNG decode)"
g++ -std=gnu++17 $CF -Wno-deprecated-declarations -I"$REPO/vgx/include" tests/title_art_test.cpp -o "$T/title_art_test"
mkdir -p "$T/art"
TITLEART_DUMP="$T/art" "$T/title_art_test"
python3 -I - "$T/art" <<'PY'
import sys, zlib, struct
for name, size in (("bg0", (840, 500)), ("startup", (280, 158)), ("icon0", (128, 128))):
    d = open(sys.argv[1] + "/" + name + ".png", "rb").read()
    assert d[:8] == b"\x89PNG\r\n\x1a\n"
    i, idat, hdr = 8, b"", None
    while i < len(d):
        n, = struct.unpack(">I", d[i:i+4]); t = d[i+4:i+8]; body = d[i+8:i+8+n]
        assert zlib.crc32(t + body) & 0xffffffff == struct.unpack(">I", d[i+8+n:i+12+n])[0], "chunk crc"
        if t == b"IHDR": hdr = struct.unpack(">IIBB", body[:10])
        if t == b"IDAT": idat += body
        i += 12 + n
    assert hdr == size + (8, 3), (name, hdr)
    assert len(zlib.decompress(idat)) == (size[0] + 1) * size[1]
print("title art PNGs decode")
PY
g++ -std=gnu++17 -Itests/stubs_titleart $CF -Wno-deprecated-declarations -I"$REPO/vgx/include" tests/title_art_runtime_test.cpp -o "$T/title_art_runtime_test"
for m in disabled enabled-start titleart-off-in-worker first-run write-once package-update same-size-update old-picture-version no-backdrop force no-livearea-folder leaves-title blocked unsettled not-a-title unsupported-format tear both-denied appmeta-denied app-denied low-heap title-id title-id-invalid title-id-failed corrupt-capture; do "$T/title_art_runtime_test" $m; done
echo "== memory tools (page-size report, native packet ring)"
gcc $CF tests/membench_test.c src/bigpages.c -o "$T/membench_test"
"$T/membench_test"
g++ -std=gnu++17 $CF tests/mem_ring_test.cpp -lpthread -o "$T/mem_ring_test"
"$T/mem_ring_test"
echo "== kubridge guard (Mode A + Mode B stubs-as-data)"
g++ -std=gnu++17 $CF -lpthread tests/kubridge_guard_test.cpp -o "$T/kubridge_guard_test_a"
"$T/kubridge_guard_test_a"
g++ -std=gnu++17 $CF -DSTUBS_AS_DATA -c tests/kubridge_guard_test.cpp -o "$T/kubridge_guard_test_b.o"
g++ -std=gnu++17 $CF -DSTUBS_DATA_ONLY -c tests/kubridge_guard_test.cpp -o "$T/kubridge_guard_stubs_b.o"
g++ "$T/kubridge_guard_test_b.o" "$T/kubridge_guard_stubs_b.o" -lpthread -o "$T/kubridge_guard_test_b"
"$T/kubridge_guard_test_b"
echo "== compiled-shader cache record layouts (glCompileShader's, and the background worker's with its bindings block)"
g++ -std=gnu++17 $CF -I"$REPO/vgx/vgx/vita" -I"$REPO/vgx/vgx/third_party" -I"$REPO/vgx/include" tests/shader_record_test.cpp -o "$T/shader_record_test"
"$T/shader_record_test"
echo "== per-stage picture settings (4x smoothing only where there is room, changed only between matches)"
g++ -std=c++17 -I"$REPO/vgx/vgx/src" -I"$REPO/vgx/include" "$REPO/vgx/vgx/tests/stagelook_test.cpp" -o "$T/stagelook_test"
"$T/stagelook_test"
echo "== menu colours folded into one formula"
g++ -O1 -w -std=gnu++20 -I"$REPO/vgx/vgx/src" -I"$REPO/vgx/vgx/third_party" -I"$REPO/vgx/include" "$REPO/vgx/tests/vgx_tevfold.cpp" "$REPO/vgx/vgx/src/vgx_shadergen.cpp" -o "$T/vgx_tevfold"
GXV_FS_HALF=1 "$T/vgx_tevfold"
echo "== front end: uniform blocks kept by content, tables in drawing order (GXV_FE_KEEP, GXV_FE_ORDER)"
g++ -O2 -std=gnu++17 -I"$REPO/vgx/vgx/src" "$REPO/vgx/tests/vgx_fe_keep.cpp" -o "$T/vgx_fe_keep"
"$T/vgx_fe_keep"
echo "== v1.2 community bug fixes & Kongo Cloaking sub-rect math"
gcc $CF tests/v12_bugs_test.c -lm -o "$T/v12_bugs_test"
"$T/v12_bugs_test"
echo "== PS TV per-port Restore Defaults & Edge Smoothing MSAA gating"
mkdir -p "$T/pstvroot"
gcc $CF -DMELEE_HD_BACKEND_GXM=1 -DMELEE_HD_ROOT="\"$T/pstvroot\"" -I"$REPO/vgx/include" -I"$REPO/extern/aurora/include" -I"$REPO/src" -DTARGET_PC=1 \
    -include stdint.h -include stdbool.h -include dolphin/types.h \
    tests/hdset_pstv_restore_test.c src/hdset.c src/options.c tests/stubs/log_stub.c -o "$T/hdset_pstv_restore_test"
"$T/hdset_pstv_restore_test"
echo "== flags: no GameCube-order view of a native bit field"
python3 -I tests/test_flag_views.py
echo "== disc views: move ID and Coin Battle flags read right, offline or when every console agreed"
python3 -I tests/test_disc_views.py
echo "== a queued sound effect counts as playing"
python3 -I tests/test_queued_sfx.py
echo "== online screens: every stand-in function has a real one; the screens and the keyboard"
python3 -I tests/test_online_stub.py
bash net/tests/run_hub_test.sh "$T/hub"
echo "all host tests passed"
