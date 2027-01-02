/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test of launch_guard.c: the decision table, the armed file, Safe Start's switches (config wins, `KEY=` counts as unset), the clear after
 * MELEE_LAUNCH_GUARD_CLEAR_FRAMES pictures.  Each case runs in its own process (the guard keeps statics).  Built with -DMELEE_HD_ROOT. */
#include "launch_guard.h"
#include "vita_options.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int s_fail;
extern uint64_t melee_launch_guard_test_us;
#define CHECK(c, what) do { if (!(c)) { fprintf(stderr, "FAIL: %s (%s:%d)\n", what, __FILE__, __LINE__); ++s_fail; } } while (0)

static int read_count(void)
{
    FILE* f = fopen(MELEE_HD_ROOT "/launch_guard.txt", "r");
    int v = -1;
    if (!f) return -1;
    if (fscanf(f, "%d", &v) != 1) v = -2;
    fclose(f);
    return v;
}
static void put(const char* name, const char* text)
{
    FILE* f = fopen(name, "w");
    if (f) { fputs(text, f); fclose(f); }
}

static int run_case(const char* c)
{
    if (!strcmp(c, "fresh")) {
        melee_options_load();
        CHECK(melee_launch_guard_begin(0) == MELEE_LAUNCH_NORMAL && read_count() == 1, "first start: normal, armed with 1");
        CHECK(getenv("GXV_KUBRIDGE") == NULL, "a normal start changes no switch");
        for (unsigned i = 0; i < MELEE_LAUNCH_GUARD_CLEAR_FRAMES - 1u; ++i) melee_launch_guard_frame();
        CHECK(read_count() == 1, "still armed before the last picture");
        melee_launch_guard_frame();
        CHECK(read_count() == -1, "cleared after the pictures");
    } else if (!strcmp(c, "after-crash")) {
        put(MELEE_HD_ROOT "/launch_guard.txt", "1\n");
        put(MELEE_HD_ROOT "/config.txt", "GXV_HDTEX=1\nGXV_ATOC=\n");
        melee_options_load();
        CHECK(melee_launch_guard_begin(0) == MELEE_LAUNCH_SAFE && read_count() == 2, "one unfinished start: Safe Start, armed with 2");
        CHECK(getenv("GXV_KUBRIDGE") && !strcmp(getenv("GXV_KUBRIDGE"), "0") && getenv("MELEE_CORE3_ANIM") && !strcmp(getenv("MELEE_CORE3_ANIM"), "2") &&
                  melee_cfg_int("MELEE_ARM_MHZ", 500) == 444 && melee_cfg_int("GXV_CORE3", 1) == 0 &&
                  getenv("GXV_ASYNC_SHADERS") && !strcmp(getenv("GXV_ASYNC_SHADERS"), "0"), "Safe Start switches are set");
        CHECK(melee_cfg_int("GXV_HDTEX", 0) == 1, "a key config.txt sets is kept");
        CHECK(getenv("GXV_ATOC") && !strcmp(getenv("GXV_ATOC"), "0"), "an empty KEY= counts as unset");
        CHECK(melee_launch_guard_detail()[0] != '\0', "a notice line");
    } else if (!strcmp(c, "gave-up")) {
        put(MELEE_HD_ROOT "/launch_guard.txt", "3\n");
        melee_options_load();
        CHECK(melee_launch_guard_begin(0) == MELEE_LAUNCH_GAVE_UP && getenv("GXV_KUBRIDGE") == NULL, "three unfinished starts: give up, normal switches");
    } else if (!strcmp(c, "lr")) {
        melee_options_load();
        CHECK(melee_launch_guard_begin(1) == MELEE_LAUNCH_SAFE, "L+R held: Safe Start");
    } else if (!strcmp(c, "lr-bypass")) {
        static const char k_cfg[] = "MELEE_MODS=1\nGXV_HDTEX=1\n";
        char buf[64];
        size_t nread = 0;
        FILE* f;
        put(MELEE_HD_ROOT "/config.txt", k_cfg);
        melee_options_load();
        CHECK(melee_launch_guard_begin(1) == MELEE_LAUNCH_SAFE, "L+R held with explicit config.txt: Safe Start");
        CHECK(melee_cfg_int("MELEE_MODS", 1) == 0, "L+R bypasses explicit MELEE_MODS=1 in memory");
        CHECK(melee_cfg_int("GXV_HDTEX", 1) == 0, "L+R bypasses explicit GXV_HDTEX=1 in memory");
        CHECK(getenv("GXV_HDTEX") != NULL && !strcmp(getenv("GXV_HDTEX"), "0"), "L+R sets GXV_HDTEX=0 in env");
        CHECK(getenv("MELEE_MODS") != NULL && !strcmp(getenv("MELEE_MODS"), "0"), "L+R sets MELEE_MODS=0 in env");
        CHECK(melee_launch_guard_detail()[0] != '\0', "L+R detail line populated");
        f = fopen(MELEE_HD_ROOT "/config.txt", "rb");
        CHECK(f != NULL, "config.txt still exists on disk");
        if (f != NULL) {
            nread = fread(buf, 1, sizeof buf - 1, f);
            buf[nread] = '\0';
            fclose(f);
        }
        CHECK(nread == sizeof(k_cfg) - 1 && memcmp(buf, k_cfg, sizeof(k_cfg) - 1) == 0, "config.txt on disk is byte-for-byte unchanged");
    } else if (!strcmp(c, "off")) {
        put(MELEE_HD_ROOT "/launch_guard.txt", "2\n");
        put(MELEE_HD_ROOT "/config.txt", "MELEE_SAFE_START=0\n");
        melee_options_load();
        CHECK(melee_launch_guard_begin(1) == MELEE_LAUNCH_OFF && read_count() == 2, "MELEE_SAFE_START=0: no guard, file left alone");
    } else if (!strcmp(c, "disarm")) {
        put(MELEE_HD_ROOT "/launch_guard.txt", "1\n");
        melee_options_load();
        CHECK(melee_launch_guard_begin(0) == MELEE_LAUNCH_SAFE && read_count() == 2, "armed");
        melee_launch_guard_disarm();
        CHECK(read_count() == -1, "a deliberate exit removes the file: the next start is normal");
        melee_launch_guard_disarm();
        for (unsigned i = 0; i < MELEE_LAUNCH_GUARD_CLEAR_FRAMES; ++i) melee_launch_guard_frame();
        CHECK(read_count() == -1, "disarmed twice and pictures afterwards change nothing");
    } else if (!strcmp(c, "hold")) {
        melee_options_load();
        CHECK(melee_launch_guard_begin(0) == MELEE_LAUNCH_NORMAL && read_count() == 1, "armed");
        melee_launch_guard_hold(1);
        CHECK(read_count() == -1, "an error screen is up: closing the game now does not count");
        melee_launch_guard_hold(0);
        CHECK(read_count() == 1, "the player went on: armed again with the same count");
        melee_launch_guard_hold(1);
        melee_launch_guard_disarm();
        melee_launch_guard_hold(0);
        CHECK(read_count() == -1, "the player left: not armed again");
    } else if (!strcmp(c, "disarm-off")) {
        put(MELEE_HD_ROOT "/launch_guard.txt", "2\n");
        put(MELEE_HD_ROOT "/config.txt", "MELEE_SAFE_START=0\n");
        melee_options_load();
        CHECK(melee_launch_guard_begin(0) == MELEE_LAUNCH_OFF, "guard off");
        melee_launch_guard_disarm();
        CHECK(read_count() == 2, "guard off: disarm leaves the file alone");
    } else if (!strcmp(c, "suspend")) {
        melee_options_load();
        CHECK(melee_launch_guard_begin(0) == MELEE_LAUNCH_NORMAL && read_count() == 1, "armed");
        melee_launch_guard_suspend();
        CHECK(read_count() == 1, "a suspend report before any picture (the console's own at boot) leaves the guard armed");
        melee_launch_guard_test_us = 1000000u;
        for (unsigned i = 0; i < MELEE_LAUNCH_GUARD_RUNNING_FRAMES - 1u; ++i) melee_launch_guard_frame();
        melee_launch_guard_suspend();
        CHECK(read_count() == 1, "not running yet");
        melee_launch_guard_frame();
        melee_launch_guard_test_us += 5000000u;
        melee_launch_guard_suspend();
        CHECK(read_count() == 1, "PS pressed on a start that has stopped showing pictures: still counted");
        melee_launch_guard_frame();
        melee_launch_guard_test_us += 100000u;
        melee_launch_guard_suspend();
        CHECK(read_count() == -1, "PS pressed while the game runs: not a failed start");
    } else if (!strcmp(c, "table")) {
        CHECK(melee_launch_guard_decide(0, 0, -1) == MELEE_LAUNCH_NORMAL && melee_launch_guard_decide(1, 0, -1) == MELEE_LAUNCH_SAFE &&
                  melee_launch_guard_decide(2, 0, -1) == MELEE_LAUNCH_SAFE && melee_launch_guard_decide(3, 0, -1) == MELEE_LAUNCH_GAVE_UP &&
                  melee_launch_guard_decide(0, 1, -1) == MELEE_LAUNCH_SAFE && melee_launch_guard_decide(5, 1, -1) == MELEE_LAUNCH_SAFE &&
                  melee_launch_guard_decide(0, 0, 1) == MELEE_LAUNCH_SAFE && melee_launch_guard_decide(1, 1, 0) == MELEE_LAUNCH_OFF,
              "decision table");
    } else {
        return 2;
    }
    return s_fail ? 1 : 0;
}

int main(int argc, char** argv)
{
    static const char* const cases[] = { "table", "fresh", "after-crash", "gave-up", "lr", "lr-bypass", "off", "disarm", "hold", "disarm-off", "suspend" };
    char cmd[512];
    int ok = 1;
    if (argc >= 2) return run_case(argv[1]);
    for (size_t i = 0; i < sizeof cases / sizeof cases[0]; ++i) {
        snprintf(cmd, sizeof cmd, "rm -rf '%s' && mkdir -p '%s' && env -u GXV_KUBRIDGE -u GXV_HDTEX -u MELEE_MODS '%s' %s", MELEE_HD_ROOT, MELEE_HD_ROOT, argv[0], cases[i]);
        if (system(cmd) != 0) { fprintf(stderr, "launch guard case %s failed\n", cases[i]); ok = 0; }
    }
    snprintf(cmd, sizeof cmd, "rm -rf '%s'", MELEE_HD_ROOT);
    if (system(cmd) != 0) ok = 0;
    if (!ok) return 1;
    printf("launch guard: decision, arming, Safe Start switches, clear OK\n");
    return 0;
}
