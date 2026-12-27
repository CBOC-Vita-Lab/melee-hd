/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test of card.c: buffered CARDWrite (one atomic write at close, reads see the buffer, no .gci export for an unchanged save), the
 * completion queue never dropping a callback, and the damaged-index path (H4): rebuilt from the .gci copies in save/export, or read-only with the save
 * files untouched, never an empty index written over the saves.  Each step runs in its own process (card.c keeps its state in statics).
 * Built with -DMELEE_HD_ROOT pointing at a scratch folder.  usage: card_index_test   (the driver runs the steps) */
#include "../src/card.c"

#include <sys/wait.h>

static int s_fail;
#define CHECK(c, what) do { if (!(c)) { fprintf(stderr, "FAIL [%s]: %s (%s:%d)\n", s_step, what, __FILE__, __LINE__); ++s_fail; } } while (0)
static const char* s_step = "";

static u8 s_a[16384], s_b[16384];
static int s_cb_order[200], s_cb_n;
static void cb(s32 chan, s32 result) { (void) result; s_cb_order[s_cb_n++] = chan; }

static int exists(const char* rel) { char p[300]; snprintf(p, sizeof p, "%s/%s", MELEE_HD_SAVE_DIR, rel); return melee_safe_exists(p); }
static int file_is(const char* rel, const u8* data, size_t n)
{
    char p[300];
    u8 buf[16384];
    FILE* f;
    size_t got;
    snprintf(p, sizeof p, "%s/%s", MELEE_HD_SAVE_DIR, rel);
    f = fopen(p, "rb");
    if (!f) return 0;
    got = fread(buf, 1, sizeof buf, f);
    fclose(f);
    return got == n && memcmp(buf, data, n) == 0;
}
static void put_garbage(const char* rel) { char p[300]; FILE* f; snprintf(p, sizeof p, "%s/%s", MELEE_HD_SAVE_DIR, rel); f = fopen(p, "wb"); if (f) { fputs("garbage", f); fclose(f); } }

static int step(const char* name)
{
    CARDFileInfo fi;
    u8 back[16384];
    s_step = name;
    for (size_t i = 0; i < sizeof s_a; ++i) { s_a[i] = (u8) (i * 7u + 3u); s_b[i] = (u8) (i * 13u + 1u); }
    if (!strcmp(name, "create")) {
        CARDInit("GALE", "01");
        CHECK(!s_read_only && exists("card.index"), "a new card gets an index");
        CHECK(CARDCreate(0, "SuperSmashTest", 16384, &fi) == CARD_RESULT_READY, "create");
        CHECK(CARDWrite(&fi, s_a, 8192, 0) == CARD_RESULT_READY && CARDWrite(&fi, s_a + 8192, 8192, 8192) == CARD_RESULT_READY, "two chunk writes");
        CHECK(!file_is("slot-000.dat", s_a, 16384), "nothing reaches the file before the close (buffered)");
        CHECK(melee_vita_card_busy(), "a buffered save counts as busy");
        CHECK(CARDRead(&fi, back, 16384, 0) == CARD_RESULT_READY && memcmp(back, s_a, 16384) == 0, "a read before the close sees the buffered writes");
        CHECK(CARDClose(&fi) == CARD_RESULT_READY, "close");
        CHECK(file_is("slot-000.dat", s_a, 16384) && !exists("slot-000.dat.tmp"), "the close writes the file once, no .tmp left");
        CHECK(!exists("export/SuperSmashTest.gci") && !melee_vita_card_busy(), "the close does not write the mirror yet (Melee closes once per block)");
        melee_vita_card_poll();
        CHECK(!exists("export/SuperSmashTest.gci"), "nor does a poll right after it");
        CHECK(melee_vita_card_flush() == 0 && exists("export/SuperSmashTest.gci"), "a changed save is exported, nothing in flight");
        /* completions: 100 queued without a poll are all delivered, in order */
        for (int i = 0; i < 100; ++i) CARDCheckAsync(0, cb), s_completions[(s_completion_write + s_completion_cap - 1u) % s_completion_cap].channel = i;
        melee_vita_card_poll();
        CHECK(s_cb_n == 100, "no completion dropped (ring grows)");
        for (int i = 0; i < s_cb_n; ++i) if (s_cb_order[i] != i) { CHECK(0, "completions in order"); break; }
    } else if (!strcmp(name, "unchanged")) {
        CARDInit("GALE", "01");
        CHECK(CARDOpen(0, "SuperSmashTest", &fi) == CARD_RESULT_READY, "open");
        CHECK(CARDWrite(&fi, s_a, 16384, 0) == CARD_RESULT_READY && CARDClose(&fi) == CARD_RESULT_READY, "write the same bytes");
        CHECK(melee_vita_card_flush() == 0 && !exists("export/SuperSmashTest.gci"), "an unchanged save is not exported again");
        CHECK(CARDOpen(0, "SuperSmashTest", &fi) == CARD_RESULT_READY && CARDWrite(&fi, s_b, 8192, 0) == CARD_RESULT_READY, "a real change");
        melee_vita_card_flush();
        {
            u8 want[16384];
            memcpy(want, s_b, 8192);
            memcpy(want + 8192, s_a + 8192, 8192);
            CHECK(file_is("slot-000.dat", want, 16384) && !melee_vita_card_busy(), "flush writes a buffered save");
        }
        CHECK(CARDWrite(&fi, s_a, 8192, 0) == CARD_RESULT_READY && CARDClose(&fi) == CARD_RESULT_READY && file_is("slot-000.dat", s_a, 16384),
              "and the file is back to A after the next close");
        {
            /* the delayed mirror is written by the poll once the delay is over */
            char gci[300];
            snprintf(gci, sizeof gci, "%s/export/SuperSmashTest.gci", MELEE_HD_SAVE_DIR);
            (void) remove(gci);
            usleep(1600000);
            melee_vita_card_poll();
            CHECK(exists("export/SuperSmashTest.gci"), "the poll writes the mirror after the delay");
        }
    } else if (!strcmp(name, "rebuild")) {
        CARDInit("GALE", "01");
        CHECK(!s_read_only, "a damaged index with a matching export is rebuilt");
        CHECK(exists("card.index.bad-0") && exists("card.index"), "the damaged index is kept aside and a new one written");
        CHECK(CARDOpen(0, "SuperSmashTest", &fi) == CARD_RESULT_READY && CARDRead(&fi, back, 16384, 0) == CARD_RESULT_READY && memcmp(back, s_a, 16384) == 0,
              "the save is found by name with its data");
    } else if (!strcmp(name, "readonly")) {
        CARDInit("GALE", "01");
        CHECK(s_read_only && !CARDProbe(0) && CARDMount(0, NULL, NULL) == CARD_RESULT_NOCARD, "no matching export: the card is read-only (reported missing)");
        CHECK(file_is("slot-000.dat", s_a, 16384), "the save file is untouched");
        CHECK(!exists("card.index") && exists("card.index.bad-1"), "no empty index was written over it; the damaged one kept aside");
    } else if (!strcmp(name, "second")) {   /* a second save after the copy of the index was made */
        CARDInit("GALE", "01");
        CHECK(CARDCreate(0, "Snapshot", 8192, &fi) == CARD_RESULT_READY && CARDWrite(&fi, s_b, 8192, 0) == CARD_RESULT_READY && CARDClose(&fi) == CARD_RESULT_READY, "second save");
        CHECK(melee_vita_card_flush() == 0 && file_is("slot-001.dat", s_b, 8192), "in slot 1");
    } else if (!strcmp(name, "older")) {
        CARDInit("GALE", "01");
        CHECK(!s_read_only, "older index: the card works");
        CHECK(CARDOpen(0, "SuperSmashTest", &fi) == CARD_RESULT_READY && CARDClose(&fi) == CARD_RESULT_READY, "the first save is there");
        CHECK(CARDOpen(0, "Snapshot", &fi) == CARD_RESULT_READY && CARDRead(&fi, back, 8192, 0) == CARD_RESULT_READY && memcmp(back, s_b, 8192) == 0,
              "and so is the save the older index did not know");
    } else if (!strcmp(name, "orphan")) {
        CARDInit("GALE", "01");
        CHECK(!s_read_only && CARDOpen(0, "SuperSmashTest", &fi) == CARD_RESULT_READY && CARDClose(&fi) == CARD_RESULT_READY, "older index used, first save there");
        CHECK(!exists("slot-001.dat") && file_is("slot-001.dat.bad-0", s_b, 8192), "the save nobody can name is kept aside");
        CHECK(CARDCreate(0, "Another", 8192, &fi) == CARD_RESULT_READY && CARDWrite(&fi, s_a, 8192, 0) == CARD_RESULT_READY && CARDClose(&fi) == CARD_RESULT_READY, "a new save");
        CHECK(file_is("slot-001.dat.bad-0", s_b, 8192), "does not write over it");
    } else if (!strcmp(name, "fresh")) {
        CARDInit("GALE", "01");
        CHECK(!s_read_only && exists("card.index"), "no index and no saves: a new empty card");
    } else {
        fprintf(stderr, "unknown step %s\n", name);
        return 2;
    }
    return s_fail ? 1 : 0;
}

static int run(const char* self, const char* name)
{
    char cmd[600];
    snprintf(cmd, sizeof cmd, "'%s' step %s", self, name);
    return system(cmd) == 0;
}

int main(int argc, char** argv)
{
    char cmd[600];
    int ok = 1;
    if (argc >= 3 && !strcmp(argv[1], "step")) return step(argv[2]);
    snprintf(cmd, sizeof cmd, "rm -rf '%s' && mkdir -p '%s'", MELEE_HD_ROOT, MELEE_HD_ROOT);
    if (system(cmd) != 0) return 2;
    ok &= run(argv[0], "create");
    snprintf(cmd, sizeof cmd, "mv '%s/export/SuperSmashTest.gci' '%s/keep.gci'", MELEE_HD_SAVE_DIR, MELEE_HD_ROOT); ok &= system(cmd) == 0;
    ok &= run(argv[0], "unchanged");
    snprintf(cmd, sizeof cmd, "rm -f '%s/export/'*.gci; cp '%s/keep.gci' '%s/export/SuperSmashTest.gci' && printf garbage > '%s/card.index' && printf garbage > '%s/card.index.bak'",
             MELEE_HD_SAVE_DIR, MELEE_HD_ROOT, MELEE_HD_SAVE_DIR, MELEE_HD_SAVE_DIR, MELEE_HD_SAVE_DIR); ok &= system(cmd) == 0;
    ok &= run(argv[0], "rebuild");
    snprintf(cmd, sizeof cmd, "rm -f '%s/export/'*.gci '%s/card.index.bak' && printf garbage > '%s/card.index'", MELEE_HD_SAVE_DIR, MELEE_HD_SAVE_DIR, MELEE_HD_SAVE_DIR);
    ok &= system(cmd) == 0;
    ok &= run(argv[0], "readonly");
    snprintf(cmd, sizeof cmd, "rm -rf '%s' && mkdir -p '%s'", MELEE_HD_ROOT, MELEE_HD_ROOT); ok &= system(cmd) == 0;
    ok &= run(argv[0], "fresh");
    /* the index is damaged and its .bak is older than the newest save */
    ok &= run(argv[0], "create");
    snprintf(cmd, sizeof cmd, "cp '%s/card.index' '%s/old.index'", MELEE_HD_SAVE_DIR, MELEE_HD_ROOT); ok &= system(cmd) == 0;
    ok &= run(argv[0], "second");
    snprintf(cmd, sizeof cmd, "cp '%s/old.index' '%s/card.index.bak' && printf garbage > '%s/card.index'", MELEE_HD_ROOT, MELEE_HD_SAVE_DIR, MELEE_HD_SAVE_DIR); ok &= system(cmd) == 0;
    ok &= run(argv[0], "older");
    snprintf(cmd, sizeof cmd, "rm -f '%s/export/Snapshot.gci'; cp '%s/old.index' '%s/card.index.bak' && printf garbage > '%s/card.index'",
             MELEE_HD_SAVE_DIR, MELEE_HD_ROOT, MELEE_HD_SAVE_DIR, MELEE_HD_SAVE_DIR); ok &= system(cmd) == 0;
    ok &= run(argv[0], "orphan");
    (void) put_garbage;
    if (!ok) { fprintf(stderr, "card_index_test: FAILED (files kept in %s)\n", MELEE_HD_ROOT); return 1; }
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", MELEE_HD_ROOT);
    if (system(cmd) != 0) return 1;
    printf("card: buffered writes, completion queue, index rebuild / read-only OK\n");
    return 0;
}
