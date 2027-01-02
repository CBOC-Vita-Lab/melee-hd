#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Places that read game-built values through a view with the GameCube's byte or bit order, or the reverse.

Compiles the real definitions of Struct2070, UnkFlagStruct and the coin's flag bits, shows what the old reads give and what the new ones give,
and checks that each corrected read is behind melee_game_fixes() (networked matches use it only when every console has it: 1.0 to 1.3 have the
old one, and it decides results).
"""
import re
import subprocess
import sys
import tempfile
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]


def read(rel):
    return (ROOT / rel).read_text(encoding="utf-8", errors="replace")


def block(text, head):
    start = text.index(head)
    i = text.index("{", start)
    depth = 0
    while True:
        depth += {"{": 1, "}": -1}.get(text[i], 0)
        i += 1
        if depth == 0:
            return text[start:text.index(";", i) + 1]


struct2070 = block(read("src/melee/ft/types.h"), "union DISC_STRUCT Struct2070 {")
flags = block(read("src/melee/gm/types.h"), "typedef union DISC_STRUCT UnkFlagStruct {")
vec = block(read("src/pc/disc.h"), "typedef struct DISC_STRUCT {\n    float x, y, z;")
presets = re.search(r"grPs_803B7F8C = \{ \{(.*?)\} \};", read("src/melee/gr/grpstadium.c"), re.S).group(1)
x3 = block(read("src/melee/gm/types.h"), "union MatchPlayerData_x3 {")
coin_bits = "".join(re.findall(r".*unsigned char xDEC_b[0-7] : 1;.*\n", read("src/melee/it/itCommonItems.h"))[:8])

program = """#include <stdio.h>
#include <string.h>
typedef unsigned char u8; typedef signed char s8; typedef unsigned short u16; typedef short s16; typedef unsigned int u32; typedef int s32;
#define DISC_STRUCT __attribute__((scalar_storage_order("big-endian")))
%s
%s
struct coin_native { %s };
%s
union u8vec4 { struct { u8 r, g, b, a; } color; u32 packed; };
%s data;
int main(void) {
    int value = 0x240063, fail = 0; /* move ID 0x63 in the low byte */
    union Struct2070 punned, assigned;
    UnkFlagStruct w; struct coin_native r;
    memcpy(&punned, &value, sizeof value);
    assigned.x2070_int = value;
    printf("move ID: old read 0x%%02X, new read 0x%%02X\\n", punned.x0.x2073, assigned.x0.x2073);
    fail |= punned.x0.x2073 != 0 || assigned.x0.x2073 != 0x63;
    w.byte = 0; w.x0.b0 = 1; memcpy(&r, &w, 1);
    printf("coin flag b0 set by the coin: xDEC_b0 reads %%d, x18.x0.b0 reads %%d\\n", r.xDEC_b0, w.x0.b0);
    fail |= r.xDEC_b0 != 0 || w.x0.b0 != 1;

    /* Pokemon Stadium's screen: a preset {0, 0, 0, height} read as one word */
    union u8vec4 preset[4] = { %s };
    printf("stadium name height: old read %%u, new read %%u\\n", preset[0].packed, preset[0].color.a);
    fail |= preset[0].packed != 0x50000000u || preset[0].color.a != 0x50;
    /* match-end bonus: `x3 & 1` is not x3_b7 here */
    union MatchPlayerData_x3 m; m.x3 = 0; m.x0.x3_b0 = 1;
    printf("standings: costume 1, no flag: x3 & 1 = %%d, x3_b7 = %%d\\n", m.x3 & 1, m.x0.x3_b7);
    fail |= (m.x3 & 1) != 1 || m.x0.x3_b7 != 0;
    /* tournament camera: a big-endian record read through a native pointer */
    static DiscVec3 home = { 320.0f, -240.0f, 415.6922f };
    float raw[3]; memcpy(raw, &home, sizeof raw);
    printf("camera home z: old read %%g, new read %%g\\n", raw[2], home.z);
    fail |= raw[2] == 415.6922f || home.z != 415.6922f;
    return fail;
}
""" % (struct2070, flags, coin_bits, x3 + ";" if not x3.rstrip().endswith(";") else x3, vec, presets)

with tempfile.TemporaryDirectory() as tmp:
    src, exe = Path(tmp) / "views.c", Path(tmp) / "views"
    src.write_text(program)
    subprocess.run(["gcc", "-O2", "-w", str(src), "-o", str(exe)], check=True)
    rc = subprocess.run([str(exe)]).returncode

# The old readings must not come back: a file-scope disc record seen through a native pointer, a flag union's raw byte masked, the packed preset.
for path in sorted((ROOT / "src/melee").rglob("*.c")):
    text = path.read_text(encoding="utf-8", errors="replace")
    for name in re.findall(r"^(?:/\*[^*\n]*\*/ )?(?:static )?HSD_[A-Za-z]*Desc (\w+) = \{", text, re.M):
        for m in re.finditer(r"\(\s*(?:Vec3?|Vec4|Quaternion|f32|float|s32|u32)\s*\*\s*\)\s*&\s*%s\." % name, text):
            print(f"disc views: {path.name}: native pointer into the disc record {name}")
            rc = 1
masks = [len(re.findall(r"x3_u\.x3\s*&", path.read_text(encoding="utf-8", errors="replace"))) for path in (ROOT / "src/melee").rglob("*.c")]
if sum(masks) != 1:  # the one left is the networked match's
    print(f"disc views: {sum(masks)} mask(s) of x3_u.x3, expected 1 (online)")
    rc = 1
if not re.search(r"#ifdef TARGET_PC(?:(?!#else).)*?colors\.entries\[player_num\]\.color\.a;\s*#else", read("src/melee/gr/grpstadium.c"), re.S):
    print("disc views: grpstadium.c reads the height preset as a word again")
    rc = 1

gated = {"src/melee/ft/ft_0892.c": 1, "src/melee/pl/pltrick.c": 2, "src/melee/ft/ft_07C6.c": 1,
         "src/melee/gm/gm_16F1.c": 1}
for rel, want in gated.items():
    got = len(re.findall(r"if \(melee_game_fixes\(\)\)|if \(!melee_game_fixes\(\) \|\|", read(rel)))
    if got != want:
        print(f"disc views: {rel}: {got} gate(s), expected {want}")
        rc = 1
print("disc views:", "ok" if rc == 0 else "FAIL")
sys.exit(rc)
