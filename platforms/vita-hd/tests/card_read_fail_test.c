/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A card that does not give a file (just woken, loose SD2Vita, no memory) is not a damaged save and not a missing one: card.c and options.c must leave
 * every file as it was, try again, ask the player, and use an older copy only after saying so.  Reads are made to fail through vita_read3.h's test hook.
 * Each start of the game is a forked process.  usage: built by run_tests.sh with MELEE_HD_ROOT in /tmp. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include "vita_platform.h"
#include "bootui.h"
#include "bootui_vita.h"

static int s_asked_read, s_asked_older, s_answer = 1, s_heal_after;
static const char* s_fail;   /* substring of the paths that fail */
static int s_fail_left;      /* how many more opens of them fail */

int melee_vita_test_read_fail(const char* path)
{
    if (s_fail == NULL || s_fail_left == 0 || strstr(path, s_fail) == NULL) return 0;
    --s_fail_left;
    return 1;
}
void melee_vita_test_sleep(unsigned ms) { (void) ms; }
static int test_ask(int err, const char* detail, int can_continue)
{
    (void) detail; (void) can_continue;
    if (err == BUI_ERR_SAVE_OLDER) ++s_asked_older;
    else if (err == BUI_ERR_SAVE_READ && ++s_asked_read == s_heal_after) s_fail_left = 0;
    if (!s_answer) _exit(7);   /* Exit */
    return 1;
}
#define melee_bootui_error test_ask
#include "../src/card.c"

#define SZ (2u * 8192u)
#define SAVE MELEE_HD_ROOT "/save"
#define CHECK(x) do { if (!(x)) { printf("FAIL line %d: %s\n", __LINE__, #x); exit(1); } } while (0)

static int sh(const char* cmd) { return system(cmd); }
static void keep(void) { CHECK(sh("rm -rf '" MELEE_HD_ROOT ".keep' && cp -a '" SAVE "' '" MELEE_HD_ROOT ".keep'") == 0); }
static void restore(void) { CHECK(sh("rm -rf '" SAVE "' && cp -a '" MELEE_HD_ROOT ".keep' '" SAVE "'") == 0); }
static int unchanged(void) { return sh("diff -r -x export '" SAVE "' '" MELEE_HD_ROOT ".keep' >/dev/null") == 0; }

static int start(void (*fn)(void))
{
    int st = 0;
    const pid_t pid = fork();
    if (pid == 0) { fn(); exit(0); }
    CHECK(pid > 0 && waitpid(pid, &st, 0) == pid && WIFEXITED(st));
    return WEXITSTATUS(st);
}

static void write_save(int value)
{
    static u8 data[SZ];
    CARDFileInfo fi;
    memset(data, value, sizeof data);
    CARDInit("GALE", "01");
    if (CARDOpen(0, "MeleeMain", &fi) != CARD_RESULT_READY) CHECK(CARDCreate(0, "MeleeMain", SZ, &fi) == CARD_RESULT_READY);
    CHECK(CARDWrite(&fi, data, SZ, 0) == CARD_RESULT_READY && CARDClose(&fi) == CARD_RESULT_READY);
    CHECK(CARDCreate(0, value == 1 ? "First" : "Second", 8192, &fi) == CARD_RESULT_READY);   /* the index changes too */
}
static void first(void) { write_save(1); }
static void second(void) { write_save(2); }
/* the console keeps the replaced file as .bak; the POSIX branch of the replace does not, so the test does */
static void make_baks(void) { CHECK(sh("cd '" SAVE "' && cp card.index card.index.bak && cp slot-000.dat slot-000.dat.bak") == 0); }

/* the newest save: value 2, and the index has "Second" */
static void expect_newest(void)
{
    static u8 data[SZ];
    CARDFileInfo fi;
    CHECK(CARDOpen(0, "Second", &fi) == CARD_RESULT_READY);
    CHECK(CARDOpen(0, "MeleeMain", &fi) == CARD_RESULT_READY);
    CHECK(CARDRead(&fi, data, SZ, 0) == CARD_RESULT_READY && data[0] == 2 && data[SZ - 1] == 2);
}

static void one_bad_index_open(void)
{
    s_fail = "card.index"; s_fail_left = 1;
    CARDInit("GALE", "01");
    CHECK(s_asked_read == 0 && s_asked_older == 0);
    expect_newest();
}
static void index_exit(void)
{
    s_fail = "card.index"; s_fail_left = -1; s_answer = 0;
    CARDInit("GALE", "01");
    CHECK(!"the player chose Exit");
}
static void index_heals(void)
{
    s_fail = "card.index"; s_fail_left = -1; s_heal_after = 2;
    CARDInit("GALE", "01");
    CHECK(s_asked_read == 2 && s_asked_older == 0);
    expect_newest();
}
static void index_never(void)
{
    CARDFileInfo fi;
    s_fail = "card.index"; s_fail_left = -1;
    CARDInit("GALE", "01");
    CHECK(s_asked_read > 0 && s_asked_older == 0);
    CHECK(CARDProbe(0) == FALSE && CARDCreate(0, "New", 8192, &fi) == CARD_RESULT_NOCARD);
}
static void bad_slot_read(void)
{
    static u8 data[SZ];
    CARDFileInfo fi;
    CARDInit("GALE", "01");
    CHECK(CARDOpen(0, "MeleeMain", &fi) == CARD_RESULT_READY);
    /* a damaged (short) file is an error at once, with no question; an intact one reads */
    CHECK(truncate(SAVE "/slot-000.dat", 100) == 0);
    CHECK(CARDRead(&fi, data, SZ, 0) == CARD_RESULT_IOERROR && s_asked_read == 0);
}
static void damaged_index(void)
{
    CARDFileInfo fi;
    CARDInit("GALE", "01");
    CHECK(s_asked_older == 1);
    CHECK(CARDOpen(0, "MeleeMain", &fi) == CARD_RESULT_READY);
}
static void damaged_stays(void)
{
    CARDFileInfo fi;
    CARDInit("GALE", "01");
    CHECK(CARDCreate(0, "New", 8192, &fi) == CARD_RESULT_NOCARD);
}
static void older_slot_exit(void) { s_answer = 0; CARDInit("GALE", "01"); CHECK(!"the player chose Exit"); }
static void older_slot(void)
{
    static u8 data[SZ];
    CARDFileInfo fi;
    CARDInit("GALE", "01");
    CHECK(s_asked_older == 1);
    CHECK(CARDOpen(0, "MeleeMain", &fi) == CARD_RESULT_READY);
    CHECK(CARDRead(&fi, data, SZ, 0) == CARD_RESULT_READY && data[0] == 1);
}

int main(void)
{
    CHECK(sh("rm -rf '" MELEE_HD_ROOT "' '" MELEE_HD_ROOT ".keep' && mkdir -p '" MELEE_HD_ROOT "'") == 0);
    CHECK(start(first) == 0);
    make_baks();
    CHECK(start(second) == 0);
    keep();

    CHECK(start(one_bad_index_open) == 0); CHECK(unchanged());
    CHECK(start(index_exit) == 7);         CHECK(unchanged());
    CHECK(start(index_heals) == 0);        CHECK(unchanged());
    CHECK(start(index_never) == 0);        CHECK(unchanged());
    CHECK(start(bad_slot_read) == 0);
    restore();

    CHECK(sh("printf junk > '" SAVE "/card.index'") == 0);
    CHECK(start(damaged_index) == 0);
    CHECK(sh("ls '" SAVE "'/card.index.bad-0 >/dev/null") == 0);
    restore();

    CHECK(sh("cd '" SAVE "' && test -f slot-000.dat.bak && rm slot-000.dat") == 0);
    keep();
    CHECK(start(older_slot_exit) == 7); CHECK(unchanged());
    CHECK(start(older_slot) == 0);

    /* a damaged index that cannot be moved aside (every .bad-N name is taken) stays as it is: nothing is removed or written over it */
    CHECK(sh("printf junk > '" SAVE "/card.index' && cd '" SAVE "' && i=0; while [ $i -lt 100 ]; do : > card.index.bad-$i; i=$((i+1)); done") == 0);
    keep();
    CHECK(start(damaged_stays) == 0); CHECK(unchanged());

    CHECK(sh("rm -rf '" MELEE_HD_ROOT "' '" MELEE_HD_ROOT ".keep'") == 0);
    printf("card: an unreadable card changes nothing, asks, and tells before an older save is used: OK\n");
    return 0;
}
