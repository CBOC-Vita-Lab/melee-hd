/* Host test of menu_cadence.h (menu30): a 45 fps menu caps at 30 after its settle + one window; a 60 fps menu never does; load stalls do not count;
 * a match is never capped; a new scene starts at 60 again. */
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
int main(void)
{
    MeleeMenuCadence c = {0};
    static const int g60[] = {1}, g45[] = {1, 1, 2}, gload[] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 9}, g58[] = {1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 1, 2};
    int at = -1;
    uint32_t vc = 1000;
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
    melee_menu30_scene(&c, 1);
    vc = run(&c, vc, 2000, g45, 3, &at);
    CHECK(!c.capped && melee_menu30_cap_hz(&c) == 60, "a match is never capped");
    melee_menu30_scene(&c, 0);
    CHECK(melee_menu30_cap_hz(&c) == 60, "a new scene starts at 60");
    melee_menu30_scene(&c, 2);
    CHECK(melee_menu30_cap_hz(&c) == 30 && melee_menu30_picture(&c, vc) == 0, "the title is at 30 from its first picture");
    melee_menu30_scene(&c, 0);
    CHECK(melee_menu30_cap_hz(&c) == 60, "the menu after it starts at 60");
    printf("menu_cadence: ok (%u scenes, %u capped)\n", c.scenes, c.scenes_capped);
    return 0;
}
