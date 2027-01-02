/* Host test of menu_cadence.h (menu30): a 45 fps menu caps at 30 after its settle + one window; a 60 fps menu never does; load stalls do not count;
 * one slow second alone does not cap (the results screen's entry); a match is never capped with a fourth core and 500 MHz; a new scene starts at 60 again. */
#include "menu_cadence.h"
#include <stdio.h>
#include <stdlib.h>
#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); exit(1); } } while (0)
static uint32_t run(MeleeMenuCadence* c, uint32_t vc, int n, const int* gaps, int ng, int* capped_at)
{
    int i;
    for (i = 0; i < n; ++i) { vc += (uint32_t) gaps[i % ng]; if (melee_menu30_picture(c, vc) && capped_at) *capped_at = i; }
    return vc;
}
static uint32_t run_ex(MeleeMenuCadence* c, uint32_t vc, int n, const int* gaps, int ng, int allow_match, int* capped_at)
{
    int i;
    for (i = 0; i < n; ++i) { vc += (uint32_t) gaps[i % ng]; if (melee_menu30_picture_ex(c, vc, allow_match) && capped_at) *capped_at = i; }
    return vc;
}
/* a window with `slow` pictures of its 60 that stayed two refreshes */
static void fill(int* win, int slow)
{
    int i;
    for (i = 0; i < 60; ++i) win[i] = i < slow ? 2 : 1;
}
int main(void)
{
    MeleeMenuCadence c = {0};
    static const int g60[] = {1}, g45[] = {1, 1, 2}, gload[] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 9}, g58[] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2};
    static const int g51[] = {2, 1, 1, 1, 1, 1}; /* 10 missed refreshes per 60-picture window */
    int g9of60[60], win[60];
    int i, k, at = -1;
    uint32_t vc = 1000;
    for (i = 0; i < 60; ++i) g9of60[i] = (i < 9) ? 2 : 1;
    melee_menu30_scene(&c, 0);
    vc = run(&c, vc, 3000, g60, 1, &at);
    CHECK(!c.capped && melee_menu30_cap_hz(&c) == 60, "60 fps menu stays at 60");
    vc = run(&c, vc, 1000, gload, 10, &at);
    CHECK(!c.capped, "load stalls (gaps of 9) do not cap");
    vc = run(&c, vc, 2000, g58, 30, &at);
    CHECK(!c.capped, "one missed refresh in 30 (58 fps) does not cap");
    melee_menu30_scene(&c, 0);
    at = -1;
    vc = run(&c, vc, 400, g45, 3, &at);
    CHECK(c.capped && melee_menu30_cap_hz(&c) == 30, "45 fps screen caps at 30");
    CHECK(at > 0 && at <= MELEE_MENU30_SETTLE + MELEE_MENU30_WINDOW, "it caps within settle + one window");

    /* The results screen as the console showed it (1.2's logs): 5 to 7 missed refreshes in the first window, 1 or 2 a second after that. It stays at 60. */
    for (k = 5; k <= 14; ++k) {
        melee_menu30_scene(&c, 0);
        at = -1;
        vc = run(&c, vc, MELEE_MENU30_SETTLE, g45, 3, &at);
        fill(win, k);
        vc = run(&c, vc, 60, win, 60, &at);
        fill(win, 2);
        vc = run(&c, vc, 6000, win, 60, &at);
        CHECK(!c.capped && at == -1, "one slow second as a screen opens, then 58 fps: stays at 60");
        /* ... and one slow second every now and then is no reason either */
        fill(win, k);
        vc = run(&c, vc, 60, win, 60, &at);
        fill(win, 4);
        vc = run(&c, vc, 60, win, 60, &at);
        fill(win, k);
        vc = run(&c, vc, 60, win, 60, &at);
        CHECK(!c.capped && at == -1, "slow windows that are not neighbours do not cap");
        /* a second slow one right after it is */
        vc = run(&c, vc, 60, win, 60, &at);
        CHECK(c.capped && at == 59, "two slow windows in a row cap");
    }
    /* a screen that holds 50-55 is capped one window later than before, a worse one as soon as before */
    melee_menu30_scene(&c, 0);
    at = -1;
    fill(win, 5);
    vc = run(&c, vc, 400, win, 60, &at);
    CHECK(c.capped && at == MELEE_MENU30_SETTLE + 2 * MELEE_MENU30_WINDOW - 1, "55 fps caps at settle + two windows");
    melee_menu30_scene(&c, 0);
    at = -1;
    fill(win, MELEE_MENU30_BAD_MAX);
    vc = run(&c, vc, 400, win, 60, &at);
    CHECK(c.capped && at == MELEE_MENU30_SETTLE + MELEE_MENU30_WINDOW - 1, "48 fps caps at settle + one window");
    /* what the last scene measured does not count against the next one */
    melee_menu30_scene(&c, 0);
    fill(win, 7);
    vc = run(&c, vc, MELEE_MENU30_SETTLE + 60, win, 60, &at);
    melee_menu30_scene(&c, 0);
    at = -1;
    vc = run(&c, vc, MELEE_MENU30_SETTLE, g60, 1, &at);
    vc = run(&c, vc, 60, win, 60, &at);
    CHECK(!c.capped && at == -1, "a slow window of the scene before does not count");

    melee_menu30_scene(&c, 1);
    vc = run(&c, vc, 2000, g45, 3, &at);
    CHECK(!c.capped && melee_menu30_cap_hz(&c) == 60, "a match is never capped when allow_match=0");
    melee_menu30_scene(&c, 0);
    CHECK(melee_menu30_cap_hz(&c) == 60, "a new scene starts at 60");
    melee_menu30_scene(&c, 2);
    CHECK(melee_menu30_cap_hz(&c) == 30 && melee_menu30_picture(&c, vc) == 0, "the title is at 30 from its first picture");
    melee_menu30_scene(&c, 0);
    CHECK(melee_menu30_cap_hz(&c) == 60, "the menu after it starts at 60");

    /* Stock 444 MHz / 3-core adaptive match 60 (allow_match=1, settle=90, window=60, slow_max=10, bad_max=20) */
    melee_menu30_scene(&c, 1);
    at = -1;
    vc = run_ex(&c, vc, MELEE_MENU30_MATCH_SETTLE, g45, 3, 1, &at);
    CHECK(!c.capped && at == -1 && melee_menu30_cap_hz(&c) == 60, "match settle=90 ignores initial slow pictures");
    vc = run_ex(&c, vc, 300, g9of60, 60, 1, &at);
    CHECK(!c.capped && at == -1 && melee_menu30_cap_hz(&c) == 60, "9 missed refreshes per 60 stays at 60 in match");
    melee_menu30_scene(&c, 1);
    at = -1;
    vc = run_ex(&c, vc, 300, g51, 6, 1, &at);
    CHECK(c.capped && melee_menu30_cap_hz(&c) == 30, "10 missed refreshes per 60 caps match at 30");
    CHECK(at == MELEE_MENU30_MATCH_SETTLE + 2 * MELEE_MENU30_MATCH_WINDOW - 1, "50 fps caps a match at settle + two windows");
    melee_menu30_scene(&c, 1);
    at = -1;
    vc = run_ex(&c, vc, 300, g45, 3, 1, &at);
    CHECK(c.capped && at == MELEE_MENU30_MATCH_SETTLE + MELEE_MENU30_MATCH_WINDOW - 1, "45 fps caps a match at settle + one window");
    melee_menu30_scene(&c, 1);
    at = -1;
    vc = run_ex(&c, vc, MELEE_MENU30_MATCH_SETTLE, g60, 1, 1, &at);
    for (i = 0; i < 20; ++i) {
        fill(win, 19);
        vc = run_ex(&c, vc, 60, win, 60, 1, &at);
        fill(win, 2);
        vc = run_ex(&c, vc, 120, win, 60, 1, &at);
    }
    CHECK(!c.capped && at == -1, "a heavy second now and then does not cost a match its 60");
    melee_menu30_scene(&c, 1);
    CHECK(!c.capped && melee_menu30_cap_hz(&c) == 60, "next match resets to 60");
    printf("menu_cadence: ok (%u scenes, %u capped)\n", c.scenes, c.scenes_capped);
    return 0;
}
