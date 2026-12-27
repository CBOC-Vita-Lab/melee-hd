#!/usr/bin/env bash
# The game's ASCII -> SIS text encoder (HSD_SisLib_803A67EC, the only way a name reaches the screen) on 2 million hostile strings, built from the real
# source and font tables with ASan: every byte it writes is a kerning opcode or a glyph from the font's table, and the output fits the caller's buffer.
# usage: sis_encode_test.sh [outdir]
set -eu
HERE=$(cd "$(dirname "$0")" && pwd); B=$HERE/../../../../src/sysdolphin/baselib; OUT=${1:-/tmp/melee-sis-test}; mkdir -p "$OUT"
{
cat <<'C'
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#define TARGET_PC 1
#define ARRAY_SIZE(a) (sizeof(a) / sizeof((a)[0]))
typedef uint8_t u8; typedef uint32_t u32; typedef int32_t s32;
typedef struct { u8 hi, lo; } SisGlyphCode;
typedef struct { u8 lead, trail; } SjisChar;
static int pc_region_pal;
static u8 HSD_SisLib_FontAtlas[287];
static int melee_vita_ui_glyph_code(int c) { (void) c; return 0; }
static const unsigned char* melee_vita_ui_prepare(unsigned char* t, int n, const unsigned char* s) { (void) t; (void) n; return s; }
C
sed -n '/^SisGlyphCode HSD_SisLib_8040C680\[288\]/,/^};/p;/^SjisChar lbl_8040C8C0\[288\]/,/^};/p' "$B/hsd_3A76.c"
sed -n '/^static void sisBeginLine/,/^int HSD_SisLib_803A6B98/p' "$B/hsd_3A64.c" | sed '$d'
cat <<'C'
static int is_glyph(u8 hi, u8 lo) {
    for (size_t i = 0; i < ARRAY_SIZE(HSD_SisLib_8040C680); i++) if (HSD_SisLib_8040C680[i].hi == hi && HSD_SisLib_8040C680[i].lo == lo) return 1;
    return 0;
}
int main(void) {
    u32 x = 1;
    for (int round = 0; round < 2000000; round++) {
        u8 in[128], out[128 * 7 + 2];
        int len = round % 128;
        for (int i = 0; i < len; i++) { x ^= x << 13; x ^= x >> 17; x ^= x << 5; in[i] = (round & 1) ? (u8) (x % 34) : (u8) x; if (!in[i]) in[i] = 1; }
        in[len] = 0;
        int n = HSD_SisLib_803A67EC(out, in);
        if (n < 0 || n >= (int) sizeof out || out[n]) { puts("sis_encode_test: FAIL length"); return 1; }
        for (int i = 0; i < n;) {
            if (out[i] == 0x0B) i += 1;
            else if (out[i] == 0x0A && i + 5 <= n && out[i + 1] == 0xF4 && !out[i + 2] && !out[i + 3] && !out[i + 4]) i += 5;
            else if (i + 2 <= n && is_glyph(out[i], out[i + 1])) i += 2;
            else { printf("sis_encode_test: FAIL byte %02x at %d (round %d)\n", out[i], i, round); return 1; }
        }
    }
    puts("sis_encode_test: all passed");
    return 0;
}
C
} > "$OUT/sis_encode_test.c"
gcc -g -O2 -w -fsanitize=address,undefined "$OUT/sis_encode_test.c" -o "$OUT/sis_encode_test"
ASAN_OPTIONS=detect_leaks=0 "$OUT/sis_encode_test"
