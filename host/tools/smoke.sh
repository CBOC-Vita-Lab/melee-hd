#!/bin/sh
# Disc-free smoke tests of the built host variants. usage: host/tools/smoke.sh [OUT]   (default <repo>/../melee-hd-build-host)
# Each variant: selftest (host services), fake-folder-disc boot (must reach the game's own startup and stop at the first missing
# file: "no memory card" printed, devcom assert), and for the GX SDK variants the synthetic scene through the game ABI.
ROOT=$(cd "$(dirname "$0")/../.." && pwd)
OUT=${1:-${OUT:-$ROOT/../melee-hd-build-host}}
T=${TMPDIR:-/tmp}/melee_host_smoke.$$
mkdir -p "$T/disc/files" "$T/disc/sys"; echo x > "$T/disc/files/dummy.bin"
QEMU="qemu-arm -L /usr/arm-linux-gnueabihf"
fail=0
check() { if [ "$2" = 0 ]; then echo "PASS  $1"; else echo "FAIL  $1"; fail=1; fi; }
for d in "$OUT"/*/; do
    v=$(basename "$d"); run=""; case $v in arm-*) run=$QEMU;; esac
    [ -x "$d/melee_host32_selftest" ] || continue
    $run "$d/melee_host32_selftest" >"$T/st.log" 2>&1; check "$v selftest" $?
    exe=$(ls "$d"/melee_host64* "$d"/melee_host32 "$d"/melee_host32_gx 2>/dev/null | grep -v selftest | head -1)
    $run "$exe" "$T/disc" --frames 10 >"$T/boot.log" 2>&1
    grep -q "no memory card" "$T/boot.log" && grep -q "devcom.c" "$T/boot.log"; check "$v fake-disc boot (game startup, stops at first missing file)" $?
    if [ -x "$d/melee_host_gx_scene" ]; then
        $run "$d/melee_host_gx_scene" "$T/scene.png" >"$T/scene.log" 2>&1; check "$v gx scene (token 0x1235, draw-done callbacks)" $?
        [ -s "$T/scene.png" ] && { cmp -s "$T/scene.png" "$ROOT/sdk-gx/test/out/gx_synth.png"; check "$v gx scene PNG identical to sdk-gx/test/out/gx_synth.png" $?; }
    fi
done
rm -rf "$T"; exit $fail
