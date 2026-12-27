#!/bin/sh
# Host test for the Vita AX mixer (platforms/vita-hd/src/audio_mix.h, audio_render.h, audio_fx.h) against the frozen first mixer (ref_mixer.c).
#   tests/vita_audio/run.sh [bench-only]        equivalence + speed;   exit status 0 = every compared frame bit-identical
# Needs only a C compiler.  -ffp-contract=off keeps aarch64 hosts from fusing multiply-adds (the Vita's VFPv3 has no fused ops); the other flags are
# the platform's.  On an aarch64 host this also exercises the NEON loops that the Vita build uses.
set -e
cd "$(dirname "$0")"
R=../..
S=$R/src/sdk_include
OUT=${OUT:-/tmp/audio_mix_test}
${CC:-cc} -O2 -ffp-contract=off -fno-strict-aliasing -fwrapv -fsigned-char -Wall -Wextra -Wno-unused-parameter -Wno-unused-function \
    -I$R/platforms/vita-hd/src -I$S -I$S/dolphin audio_mix_test.c ref_mixer.c -o "$OUT" -lm
"$OUT" "$@" || exit 1
# Threading protocol test (begin / mix / commit with setters and a second renderer): ThreadSanitizer where the toolchain has it.
SAN=-fsanitize=thread
echo 'int main(void){return 0;}' > "$OUT.san.c"
${CC:-cc} $SAN "$OUT.san.c" -o "$OUT.san" 2>/dev/null || SAN=
${CC:-cc} -O1 -g $SAN -ffp-contract=off -fno-strict-aliasing -fwrapv -fsigned-char -Wall -Wextra -Wno-unused-parameter -Wno-unused-function \
    -I$R/platforms/vita-hd/src -I$S -I$S/dolphin audio_race_test.c -o "$OUT.race" -lm -lpthread
"$OUT.race" 3
echo "(race test built with: ${SAN:-no sanitizer})"
# The real audio.c against pthread stand-ins (lock order, no deadlock, ARQ overflow, top-ups against the mixer thread).
if ${CC:-cc} -O1 -g $SAN -fsigned-char -fno-strict-aliasing -fwrapv -w -include dolphin/gx/GXEnum.h -I$R/platforms/vita-hd/tests/stubs \
    -I$R/platforms/vita-hd/src -I$S -I$R/src -I$R/include audio_lock_test.c -o "$OUT.lock" -lpthread -lm; then
    if [ -n "$SAN" ] && command -v setarch >/dev/null 2>&1; then
        TSAN_OPTIONS="suppressions=$PWD/tsan.supp" setarch "$(uname -m)" -R "$OUT.lock"
    else
        TSAN_OPTIONS="suppressions=$PWD/tsan.supp" "$OUT.lock"
    fi
else
    echo "audio lock test: FAIL (build)"; exit 1
fi
# NEON vs scalar (32-bit ARM, the Vita's CPU) when the cross compiler and qemu are installed: the NEON loops, including the effects' which a
# 64-bit host compiles out, must give the same bits as the plain C.
ARMCC=${ARMCC:-arm-linux-gnueabihf-gcc}
if command -v "$ARMCC" >/dev/null 2>&1 && command -v qemu-arm >/dev/null 2>&1; then
    for fpu in neon vfpv3-d16; do
        $ARMCC -static -O2 -mcpu=cortex-a9 -mfpu=$fpu -marm -ffp-contract=off -fno-strict-aliasing -fwrapv -fsigned-char -Wall -Wno-unused-function -Wno-unused-parameter \
            -I$R/platforms/vita-hd/src -I$S -I$S/dolphin neon_eq_test.c -o "$OUT.$fpu" -lm
        qemu-arm -cpu cortex-a9 "$OUT.$fpu" > "$OUT.$fpu.txt"
    done
    if cmp -s "$OUT.neon.txt" "$OUT.vfpv3-d16.txt"; then echo "NEON == scalar (ARM): ok"; else
        echo "NEON != scalar (ARM): FAIL"; diff "$OUT.neon.txt" "$OUT.vfpv3-d16.txt"; exit 1; fi
else
    echo "(NEON vs scalar skipped: no $ARMCC / qemu-arm)"
fi
