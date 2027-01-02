/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Truth table of the keep-awake policy (src/vita_keep_awake.h), after Galaxy's tests/keep_awake_test.cpp. */
#include "vita_keep_awake.h"

#include <stdio.h>

static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); ++failures; } } while (0)

int main(void)
{
    const uint64_t frames[] = { 0u, 1u, 2u, 120u };
    unsigned checked = 0;
    for (int fatal = 0; fatal <= 1; ++fatal)
    for (int settings = 0; settings <= 1; ++settings)
    for (int flag = 0; flag <= 1; ++flag)
    for (int movie = 0; movie <= 1; ++movie)
    for (int cawake = 0; cawake <= 1; ++cawake)
    for (int boot = 0; boot <= 1; ++boot)
    for (int stalled = 0; stalled <= 1; ++stalled)
    for (int compiling = 0; compiling <= 1; ++compiling)
    for (int online = 0; online <= 1; ++online)
    for (int match = 0; match <= 1; ++match)
    for (unsigned fi = 0; fi < 4; ++fi) {
        MeleeKeepAwakeState s = { 0 };
        MeleeKeepAwakeReason r;
        s.fatal_shown = fatal; s.settings_open = settings; s.flag = flag; s.in_movie = movie; s.compile_awake = cawake;
        s.boot_loading = boot; s.boot_stalled = stalled; s.shader_compiling = compiling; s.online_active = online; s.match_active = match; s.frames = frames[fi];
        r = melee_keep_awake_reason(&s);
        ++checked;
        if (fatal || settings) CHECK(r == MELEE_KA_NONE, "fatal/settings must never keep the screen awake");
        else if (flag) CHECK(r == MELEE_KA_FLAG, "flag");
        else if (movie) CHECK(r == MELEE_KA_MOVIE, "movie");
        else if (cawake && !stalled && (boot || frames[fi] < 2u || compiling)) CHECK(r == MELEE_KA_BOOT_OR_COMPILE, "boot or compile");
        else if (online) CHECK(r == MELEE_KA_ONLINE, "online");
        else if (match) CHECK(r == MELEE_KA_MATCH, "match");
        else CHECK(r == MELEE_KA_NONE, "an idle player must be allowed to dim and sleep (fatal %d settings %d flag %d movie %d cawake %d boot %d stalled %d comp %d on %d f %u)",
                   fatal, settings, flag, movie, cawake, boot, stalled, compiling, online, (unsigned) frames[fi]);
    }
    /* OLED-safe tick mode: boot/compile and online wait only disable auto-suspend; flag and movie keep screen bright */
    CHECK(melee_keep_awake_full_bright(MELEE_KA_FLAG) == 1, "flag ticks full bright");
    CHECK(melee_keep_awake_full_bright(MELEE_KA_MOVIE) == 1, "movie ticks full bright");
    CHECK(melee_keep_awake_full_bright(MELEE_KA_BOOT_OR_COMPILE) == 0, "boot/compile uses DISABLE_AUTO_SUSPEND");
    CHECK(melee_keep_awake_full_bright(MELEE_KA_ONLINE) == 0, "online wait uses DISABLE_AUTO_SUSPEND");
    CHECK(melee_keep_awake_full_bright(MELEE_KA_MATCH) == 0, "a match uses DISABLE_AUTO_SUSPEND");
    /* idle cap for online wait */
    CHECK(melee_keep_awake_online_wanted(0, 100u, 100u, 600u) == 0, "inactive online never wants tick");
    CHECK(melee_keep_awake_online_wanted(1, 500u, 100u, 600u) == 1, "within idle cap");
    CHECK(melee_keep_awake_online_wanted(1, 700u, 100u, 600u) == 0, "at/past idle cap stops ticking");
    CHECK(melee_keep_awake_online_wanted(1, 999999u, 100u, 0u) == 1, "cap 0 means uncapped");
    /* normal play: nothing set, enough frames: never ticks */
    { MeleeKeepAwakeState s = { 0 }; s.compile_awake = 1; s.frames = 100000; CHECK(melee_keep_awake_reason(&s) == MELEE_KA_NONE, "idle normal play must not tick"); }
    /* the config flag: explicit wins, unset follows test switches */
    CHECK(melee_keep_awake_flag(NULL, NULL, NULL) == 0, "nothing set: off");
    CHECK(melee_keep_awake_flag("1", NULL, NULL) == 1, "explicit on");
    CHECK(melee_keep_awake_flag("0", "vs", "1") == 0, "explicit off beats a test switch");
    CHECK(melee_keep_awake_flag(NULL, "vs", NULL) == 1, "MELEE_BOOT_SCENE is a test run");
    CHECK(melee_keep_awake_flag(NULL, NULL, "cpu") == 1, "MELEE_DEBUG_VS is a test run");
    CHECK(melee_keep_awake_flag("", NULL, NULL) == 0 && melee_keep_awake_flag("", "x", NULL) == 1, "empty value counts as unset");
    if (failures) printf("keep_awake_test: %d FAILURES\n", failures); else printf("keep_awake_test: ok (%u combinations)\n", checked);
    return failures != 0;
}
