/* SPDX-License-Identifier: Unlicense */
/* Melee HD: a steady 30 for screens (and stock-clock overloaded 4P matches) that cannot hold 60 (menu30, Dec 2026).
 *
 * Outside a match (the game's scene loop says so: gmscene.c -> pc_bootui_scene(in_match)), a screen that misses refreshes (the results screen:
 * ~45 fps, the renderer's per-draw CPU work for four fighters' models) is shown at an even 30 (pace.c's Frame Rate 30 cadence: two game ticks a
 * picture, game speed unchanged) instead of an uneven 40-50, for the rest of that scene. Each new scene starts at 60 and is measured again: a
 * screen that holds 60 stays at 60. The title and the stage select start at 30: their layers of fog cost the GPU 17 to 18 ms at 960x544, so measuring
 * them again each time only showed two uneven seconds first. On 500 MHz + 4-core OC consoles (allow_match == 0), matches are never touched; on stock
 * 444 MHz / 3-core consoles (allow_match != 0), matches are also measured with wider hysteresis (settle 90, window 60, slow_max 10) so 1v1/2P/light 4P
 * stay locked 60 while genuinely overloaded 4P matches step smoothly to an even 30 and reset to 60 on the next scene. Online sessions (hdnet owns
 * the ticks), HD Settings, and explicit Frame Rate 60/30 are never touched.
 *
 * Measure: the display callback's refresh count between pictures. After settle pictures of a scene (its load and fade), windows of window
 * pictures; a window with at least slow_max pictures that stayed 2 or 3 refreshes (a missed refresh, not a load stall of 4 or more) caps the
 * scene at 30. Pure: the state below and pure inline helpers (tests/menu_cadence_test.c). */
#ifndef MELEE_MENU_CADENCE_H
#define MELEE_MENU_CADENCE_H
#include <stdint.h>

enum {
    MELEE_MENU30_SETTLE = 45,
    MELEE_MENU30_WINDOW = 60,
    MELEE_MENU30_SLOW_MAX = 5,
    MELEE_MENU30_MATCH_SETTLE = 90,
    MELEE_MENU30_MATCH_WINDOW = 60,
    MELEE_MENU30_MATCH_SLOW_MAX = 10
};

typedef struct MeleeMenuCadence {
    int in_match;        /* the scene loop running is a match's */
    int capped;          /* this scene shows at 30 */
    uint32_t pics;       /* pictures shown in this scene */
    uint32_t win_pics, win_slow;
    uint32_t last_vc;
    int have_vc;
    uint32_t scenes_capped, scenes;   /* totals for the log */
} MeleeMenuCadence;

static inline void melee_menu30_reset(MeleeMenuCadence* c)
{
    c->capped = 0;
    c->pics = c->win_pics = c->win_slow = 0;
    c->have_vc = 0;
}

/* kind: 1 a match, 2 a screen known not to hold 60 (the title, the stage select), 0 any other */
static inline void melee_menu30_scene(MeleeMenuCadence* c, int kind)
{
    c->in_match = kind == 1;
    melee_menu30_reset(c);
    ++c->scenes;
    if (kind == 2) { c->capped = 1; ++c->scenes_capped; }
}

/* A picture set for display at refresh count vc. Returns 1 when this picture capped the scene.
 * When allow_match != 0 (stock 444 MHz / 3-core adaptive 60), matches are also measured with wider hysteresis
 * (settle=90, window=60, slow_max=10) so 1v1/2P/light 4P stay locked 60 FPS while genuinely overloaded 4P matches
 * smoothly step to even 30 FPS (full 60 Hz game speed) and reset to 60 FPS on the next scene. */
static inline int melee_menu30_picture_ex(MeleeMenuCadence* c, uint32_t vc, int allow_match)
{
    uint32_t gap = 0;
    const uint32_t settle = c->in_match ? MELEE_MENU30_MATCH_SETTLE : MELEE_MENU30_SETTLE;
    const uint32_t window = c->in_match ? MELEE_MENU30_MATCH_WINDOW : MELEE_MENU30_WINDOW;
    const uint32_t slow_max = c->in_match ? MELEE_MENU30_MATCH_SLOW_MAX : MELEE_MENU30_SLOW_MAX;
    if (c->have_vc) gap = vc - c->last_vc;
    c->last_vc = vc;
    c->have_vc = 1;
    if ((c->in_match && !allow_match) || c->capped) return 0;
    if (++c->pics <= settle) return 0;
    ++c->win_pics;
    if (gap == 2 || gap == 3) ++c->win_slow;
    if (c->win_pics < window) return 0;
    if (c->win_slow >= slow_max) { c->capped = 1; ++c->scenes_capped; return 1; }
    c->win_pics = c->win_slow = 0;
    return 0;
}

static inline int melee_menu30_picture(MeleeMenuCadence* c, uint32_t vc)
{
    return melee_menu30_picture_ex(c, vc, 0);
}

static inline int melee_menu30_cap_hz(const MeleeMenuCadence* c) { return c->capped ? 30 : 60; }
#endif
