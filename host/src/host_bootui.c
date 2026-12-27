/* Host harness: the boot / loading / error screens as pictures (MELEE_HOST_BOOTUI_SHOTS=<dir> or --bootui-shots <dir>), made by the very code the console runs
 * (platforms/vita-hd/src/bootui.c) with the banner read from the disc that is open.  Writes PPM files and returns; no game runs. */
#include <dolphin/dvd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bootui.h"
#include "host.h"

static void save(const char* dir, const char* name, const uint32_t* px) {
    char path[512];
    snprintf(path, sizeof path, "%s/%s.ppm", dir, name);
    FILE* f = fopen(path, "wb");
    if (!f) { fprintf(stderr, "bootui shots: cannot write %s\n", path); return; }
    fprintf(f, "P6\n%d %d\n255\n", BOOTUI_W, BOOTUI_H);
    for (int i = 0; i < BOOTUI_W * BOOTUI_H; i++) {
        unsigned char c[3] = { (unsigned char)(px[i] & 255), (unsigned char)((px[i] >> 8) & 255), (unsigned char)((px[i] >> 16) & 255) };
        fwrite(c, 1, 3, f);
    }
    fclose(f);
}

void host_bootui_shots(const char* dir) {
    static unsigned char bnr[0x2000];
    DVDFileInfo fi;
    uint32_t* px = malloc((size_t)BOOTUI_W * BOOTUI_H * 4);
    if (!px) return;
    if (DVDOpen("opening.bnr", &fi)) {
        int n = fi.length < sizeof bnr ? (int)fi.length : (int)sizeof bnr;
        if (DVDReadPrio(&fi, bnr, (n + 31) & ~31, 0, 2) >= 0) fprintf(stderr, "bootui shots: banner %s (%d bytes)\n", bootui_set_banner(bnr, (uint32_t)n) ? "decoded" : "NOT usable", n);
        DVDClose(&fi);
    } else fprintf(stderr, "bootui shots: no opening.bnr on this disc: plain title\n");
    BootUiModel m;
    memset(&m, 0, sizeof m);
    m.t = 1.0; m.progress = 0.08f; m.label = bootui_stage_label(BUI_STAGE_GRAPHICS);
    bootui_compose(px, &m); save(dir, "load-graphics", px);
    m.progress = 0.46f; m.label = bootui_stage_label(BUI_STAGE_SHADERS); m.sub = "38 shaders compiled";
    bootui_compose(px, &m); save(dir, "load-shaders", px);
    m.progress = 0.93f; m.label = bootui_stage_label(BUI_STAGE_FILES); m.sub = NULL; m.hint = 1;
    bootui_compose(px, &m); save(dir, "load-hint", px);
    m.progress = -1.f; m.label = "Loading"; m.hint = 0; m.t = 0.7;
    bootui_compose(px, &m); save(dir, "stall-loading", px);
    m.progress = 1.f; m.label = "Ready"; m.fade = 128;
    bootui_compose(px, &m); save(dir, "fade-out", px);
    for (int e = 1; e < BUI_ERR_COUNT; e++) {
        char name[32];
        memset(&m, 0, sizeof m);
        m.mode = 1; m.err = e;
        m.can_continue = (e == BUI_ERR_SAVE || e == BUI_ERR_NO_AUDIO || e == BUI_ERR_WRONG_REV || e == BUI_ERR_NO_COMPILER);
        m.detail = e == BUI_ERR_FATAL ? "unable to allocate 25165824-byte MEM1 arena" : e == BUI_ERR_WRONG_REV ? "game ID GALE01, revision 0 (need 2)" : e == BUI_ERR_BAD_DISC ? "found game ID GALP01 in ux0:data/melee-hd/GALE01.iso" : NULL;
        bootui_compose(px, &m);
        snprintf(name, sizeof name, "error-%d-%s", e, e == 1 ? "nodisc" : e == 2 ? "baddisc" : e == 3 ? "wrongrev" : e == 4 ? "save" : e == 5 ? "audio" : e == 6 ? "compiler" : e == 7 ? "memory" : "fatal");
        save(dir, name, px);
    }
    free(px);
}
