/* SPDX-License-Identifier: Unlicense */
/* Melee HD: a steady 30 for the screens outside a match that cannot hold 60 (menu30, Dec 2026).
 *
 * Outside a match (the game's scene loop says so: gmscene.c -> pc_bootui_scene(in_match)), a screen that misses refreshes (the results screen:
 * ~45 fps, the renderer's per-draw CPU work for four fighters' models) is shown at an even 30 (pace.c's Frame Rate 30 cadence: two game ticks a
 * picture, game speed unchanged) instead of an uneven 40-50, for the rest of that scene. Each new scene starts at 60 and is measured again: a
 * screen that holds 60 stays at 60. The title and the stage select start at 30: their layers of fog cost the GPU 17 to 18 ms at 960x544, so measuring
 * them again each time only showed two uneven seconds first. Matches are never touched, nor is an online session (hdnet owns the ticks), nor a player's Frame Rate 30.
 *
 * Measure: the display callback's refresh count between pictures. After kSettle pictures of a scene (its load and fade), windows of kWindow
 * pictures; a window with at least kSlowMax pictures that stayed 2 or 3 refreshes (a missed refresh, not a load stall of 4 or more) caps the
 * scene at 30. Pure: the state below and two functions (tests/menu_cadence_test.c). */
#ifndef MELEE_MENU_CADENCE_H
#define MELEE_MENU_CADENCE_H
#include <stdint.h>

enum { MELEE_MENU30_SETTLE = 45, MELEE_MENU30_WINDOW = 60, MELEE_MENU30_SLOW_MAX = 5 };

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

/* A picture set for display at refresh count vc. Returns 1 when this picture capped the scene. */
static inline int melee_menu30_picture(MeleeMenuCadence* c, uint32_t vc)
{
    uint32_t gap = 0;
    if (c->have_vc) gap = vc - c->last_vc;
    c->last_vc = vc;
    c->have_vc = 1;
    if (c->in_match || c->capped) return 0;
    if (++c->pics <= MELEE_MENU30_SETTLE) return 0;
    ++c->win_pics;
    if (gap == 2 || gap == 3) ++c->win_slow;
    if (c->win_pics < MELEE_MENU30_WINDOW) return 0;
    if (c->win_slow >= MELEE_MENU30_SLOW_MAX) { c->capped = 1; ++c->scenes_capped; return 1; }
    c->win_pics = c->win_slow = 0;
    return 0;
}

static inline int melee_menu30_cap_hz(const MeleeMenuCadence* c) { return (!c->in_match && c->capped) ? 30 : 60; }
#endif
