/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Debug tool: MELEE_VITAIZE_DUMP=<file> writes every string of the game's SIS text tables to <file> (host runs only; the output is game text
 * and must stay on the machine that made it, never committed).  Used to find the message ids that carry GameCube device wording. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <Runtime/platform.h>
#include <melee/lb/lbarchive.h>
#include <sysdolphin/baselib/sislib.h>
#include <sysdolphin/baselib/sislib_font.h>
#include <sysdolphin/baselib/archive.h>
#include "pc/disc.h"
#include "pc/region.h"
#include "pc/pc.h"
#include "mnvitaui.h"

#ifdef TARGET_PC
static int sjis_to_ascii(u8 hi, u8 lo)
{
    if (hi == 0x82) {
        if (lo >= 0x4F && lo <= 0x58) return '0' + (lo - 0x4F);
        if (lo >= 0x60 && lo <= 0x79) return 'A' + (lo - 0x60);
        if (lo >= 0x81 && lo <= 0x9A) return 'a' + (lo - 0x81);
    }
    if (hi == 0x81) {
        switch (lo) {
        case 0x40: return ' ';
        case 0x43: return ',';
        case 0x44: return '.';
        case 0x46: return ':';
        case 0x48: return '?';
        case 0x49: return '!';
        case 0x66: return '\'';
        case 0x68: return '"';
        case 0x7C: return '-';
        case 0x5E: return '/';
        case 0x94: return '#';
        case 0x95: return '&';
        case 0x69: return '(';
        case 0x6A: return ')';
        case 0x7B: return '+';
        case 0x93: return '%';
        case 0x51: return '_';
        case 0x81: return '=';
        }
    }
    return 0;
}

static void decode(FILE* f, const u8* p)
{
    int n = 0;
    while (*p && n < 600) {
        u8 op = *p;
        if (op >= 0x20) {
            u16 code = (u16) ((p[0] << 8) | p[1]);
            int i, ch = 0;
            p += 2;
            for (i = 0; i < (int) HSD_SISLIB_FONT_GLYPHS; i++) {
                if (((HSD_SisLib_8040C680[i].hi << 8) | HSD_SisLib_8040C680[i].lo) == code) {
                    ch = sjis_to_ascii(lbl_8040C8C0[i].lead, lbl_8040C8C0[i].trail);
                    if (!ch) fprintf(f, "<g%d>", i);
                    break;
                }
            }
            if (ch) fputc(ch, f);
            else if (i == (int) HSD_SISLIB_FONT_GLYPHS) fprintf(f, "<c%04x>", code);
            n++;
            continue;
        }
        switch (op) {
        case 3: fputc('\\', f); fputc('n', f); p++; break;
        case 6: case 7: case 8: case 9: case 10: case 14: p += 5; break;
        case 12: p += 4; break;
        case 5: p += 3; break;
        case 1: case 2: case 4: p++; break;
        default: p++; break; /* single-byte controls */
        }
    }
}

static void dump_table(FILE* f, const char* archive, const char* symbol)
{
    HSD_Archive* a = lbArchive_LoadArchive(archive);
    DiscU32* table;
    int i;
    if (a == NULL) { fprintf(f, "# %s: cannot open\n", archive); return; }
    table = (DiscU32*) HSD_ArchiveGetPublicAs(SIS, a, symbol);
    if (table == NULL) { fprintf(f, "# %s/%s: no symbol\n", archive, symbol); return; }
    for (i = 0; i < 4096; i++) {
        uintptr_t addr;
        if (table[i].v == 0) break;
        addr = (uintptr_t) DP(u8, table[i].v);
        if (addr - OSBaseAddress >= PC_MEM1_SIZE) break;
        fprintf(f, "%s|%s|%d|", archive, symbol, i);
        decode(f, (const u8*) addr);
        fputc('\n', f);
        {
            char sym[64];
            size_t sl;
            const u8* ov;
            snprintf(sym, sizeof sym, "%s", symbol);
            sl = strlen(sym);
            if (sl > 2 && strcmp(sym + sl - 2, "_E") == 0) sym[sl - 2] = 0;
            ov = melee_vita_ui_text_override(sym, i, (const u8*) addr);
            if (ov != (const u8*) addr) {
                fprintf(f, "%s|%s|%d=>|", archive, symbol, i);
                decode(f, ov);
                fputc('\n', f);
            }
        }
    }
}

void melee_vitaize_dump_sis(void)
{
    static const char* const tabs[][2] = {
        {"SdMenu.usd", "SIS_MenuData"}, {"SdMsgBox.usd", "SIS_MessageData"}, {"SdDec.usd", "SIS_DecisionData"},
        {"SdTrain.usd", "SIS_TrainingData"}, {"SdSlChr.usd", "SIS_SelCharData"}, {"SdRst.usd", "SIS_ResultData"},
        {"SdProge.usd", "SIS_ProgeData"}, {"SdClr.usd", "SIS_ClearData"}, {"SdPrize.usd", "SIS_PrizeData"},
        {"SdIntro.dat", "SIS_IntroData"}, {"SdVsCam.dat", "SIS_VsCameraData"}, {"SdStRoll.dat", "SIS_StRollData"},
        {"SdToy.usd", "SIS_ToyData_E"}, {"SdToyExp.usd", "SIS_ToyDataExp_E"},
    };
    const char* path = getenv("MELEE_VITAIZE_DUMP");
    FILE* f;
    size_t i;
    if (path == NULL || (f = fopen(path, "w")) == NULL) return;
    for (i = 0; i < sizeof tabs / sizeof tabs[0]; i++) dump_table(f, tabs[i][0], tabs[i][1]);
    fclose(f);
}
#else
void melee_vitaize_dump_sis(void) {}
#endif
