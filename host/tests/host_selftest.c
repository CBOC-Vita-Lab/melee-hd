/* melee_host32 self-test: exercises the host services without the game or a disc.
 * Builds a synthetic extracted-disc folder, then checks DVD path lookup (case-insensitive, locale
 * fallback), async reads with deferred callbacks, the virtual clock, the pad script, ARQ delivery
 * and the frame boundary. Run: qemu-arm -L /usr/arm-linux-gnueabihf ./melee_host32_selftest */
#include <dolphin/ar.h>
#include <dolphin/arq.h>
#include <dolphin/dvd.h>
#include <dolphin/os.h>
#include <dolphin/pad.h>
#include <dolphin/vi.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "host.h"

static int fails;
#define CHECK(c) do { if (!(c)) { printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static int dvd_cb_n, dvd_cb_res, arq_cb_n, vi_pre, vi_post;
static void on_dvd(s32 r, DVDFileInfo* f) { (void)f; dvd_cb_n++; dvd_cb_res = r; }
static void on_arq(ARQRequest* r) { (void)r; arq_cb_n++; }
static void pre(u32 n) { (void)n; vi_pre++; }
static void post(u32 n) { (void)n; vi_post++; }

int main(void) {
    char dir[] = "/tmp/hostselftestXXXXXX";
    if (!mkdtemp(dir)) return 1;
    char p[512];
    snprintf(p, sizeof p, "%s/files", dir); mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/files/sub", dir); mkdir(p, 0755);
    snprintf(p, sizeof p, "%s/files/PlCo.dat", dir);
    FILE* f = fopen(p, "wb"); for (int i = 0; i < 1000; i++) fputc(i & 0xFF, f); fclose(f);
    snprintf(p, sizeof p, "%s/files/sub/Other.ukd", dir);
    f = fopen(p, "wb"); fputs("pal", f); fclose(f);

    setenv("MELEE_HOST_INPUT", "3-4:A|SX=1,10@2:START", 1);
    OSInit();
    CHECK(OSBaseAddress != 0 && OSBaseAddress < 0xFFFFFFFFu);
    CHECK(host_disc_open(dir) == 0);

    s32 e = DVDConvertPathToEntrynum("/plco.DAT");
    CHECK(e > 0);
    CHECK(DVDConvertPathToEntrynum("/nothere.dat") == -1);
    CHECK(DVDConvertPathToEntrynum("/sub/Other.usd") == -1);
    aurora_dvd_set_locale_extension("ukd");
    CHECK(DVDConvertPathToEntrynum("/sub/Other.usd") > 0);

    DVDFileInfo fi;
    CHECK(DVDFastOpen(e, &fi) && fi.length == 1000);
    u8* buf = OSAllocFromArenaLo(2048, 32);
    memset(buf, 0, 2048);
    CHECK(DVDReadAsyncPrio(&fi, buf, 64, 10, on_dvd, 2));
    CHECK(dvd_cb_n == 0);                 /* the callback is deferred */
    CHECK(fi.cb.state == DVD_STATE_BUSY);
    host_deliver();
    CHECK(dvd_cb_n == 1 && dvd_cb_res == 64 && fi.cb.state == DVD_STATE_END);
    CHECK(buf[0] == 10 && buf[63] == 73);

    /* ARQ: copy at post, callback deferred */
    u32 stack[16];
    ARInit(stack, 16);
    u32 aram = ARAlloc(0x400);
    static ARQRequest req;
    ARQPostRequest(&req, 0, ARAM_DIR_MRAM_TO_ARAM, 0, (uintptr_t)buf, aram, 64, on_arq);
    CHECK(arq_cb_n == 0);
    host_deliver();
    CHECK(arq_cb_n == 1 && aurora_aram_base()[aram + 5] == 15);

    /* virtual clock + frame boundary */
    OSTime t0 = OSGetTime();
    VISetPreRetraceCallback(pre);
    VISetPostRetraceCallback(post);
    for (int i = 0; i < 6; i++) VIWaitForRetrace();
    CHECK(vi_pre == 6 && vi_post == 6);
    CHECK(VIGetRetraceCount() == 6);
    OSTime dt = OSGetTime() - t0;
    CHECK(OSTicksToMilliseconds(dt) >= 99 && OSTicksToMilliseconds(dt) <= 101); /* 6 frames = 100 ms */

    /* pad script: samples 3..4 have A + stick on port 1, port 2 pressed START at 10 */
    PADInit();
    PADStatus st[4];
    int a_frames = 0, start2 = 0;
    for (int i = 0; i < 12; i++) {
        PADRead(st);
        if (i >= 3 && i <= 4) { CHECK((st[0].button & PAD_BUTTON_A) && st[0].stickX == 80); a_frames++; }
        else CHECK(!(st[0].button & PAD_BUTTON_A));
        if (st[1].button & PAD_BUTTON_START) start2++;
        CHECK(st[1].err == 0 && st[2].err == PAD_ERR_NO_CONTROLLER);
    }
    CHECK(a_frames == 2 && start2 == 2);

    printf(fails ? "host_selftest: %d FAILED\n" : "host_selftest: all passed\n", fails);
    return fails != 0;
}
