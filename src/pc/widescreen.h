/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
#include <stdbool.h>
#ifdef __cplusplus
extern "C" {
#endif
/* Opt-out flag for cameras whose projection box IS the screen rectangle and
 * whose job is to cover the whole frame (full-screen overlays). A HUD camera
 * is geometrically identical to one of these, so only intent separates them:
 * the HUD deliberately keeps its original layout and does NOT set this, while an
 * overlay that must reach both edges does.
 *
 * Bit 29 is free in HSD_CObj::flags -- 0, 1, 30 and 31 are taken, and CObjLoad
 * only ever reseeds the low bits from the disc desc, so a bit set after
 * HSD_CObjLoadDesc survives. */
#define PC_COBJ_FILL_FRAME (1u << 29)

struct HSD_CObj;
struct HSD_ImageDesc;

void pc_widescreen_set_mode(int mode);
void pc_widescreen_set_scene(bool supported);
void pc_widescreen_update(void);
/* Whether the non-gameplay scene kind `scene_kind` (GameSceneKind) is also drawn widened.  Off for every menu/results/cutscene scene
 * unless asked for (host experiments: MELEE_WIDE_SCENES=<comma list of scene kinds | all>). */
bool pc_widescreen_menu_wide(int scene_kind);
float pc_widescreen_scale(void);

/* Horizontal widening of the VISIBLE gameplay area (1.0 = the original 73:60 picture), independent of the render pass.  The camera's
 * world-to-screen queries (Camera_80030BBC) keep GameCube semantics, i.e. they describe the 640x480 picture; a fighter standing in the
 * 16:9 wings projects outside it and was treated as offscreen (offscreen damage, magnifier bubble, edge arrow, draw cull) while clearly
 * visible.  Visual consumers (culling, arrows) use pc_widescreen_view_scale(); anything that decides SIMULATION state (the once-per-second
 * offscreen damage tick) uses pc_widescreen_sim_scale(), which online play pins to the room's setting on every machine. */
float pc_widescreen_view_scale(void);
float pc_widescreen_sim_scale(void);

/* The horizontal scale setupNormalCamera actually divided this camera's
 * projection by. Anything that has to agree with the submitted matrix --
 * erase rects, projected-texture matrices, EFB copy rects -- must ask for it
 * here rather than calling pc_widescreen_scale() directly, so the fill-frame
 * opt-out stays in one place. */
float pc_widescreen_cobj_scale(struct HSD_CObj* cobj);

/* Horizontal offset for anchoring HUD elements when Wide HUD mode is active.
 * Returns 0 in Classic (4:3) mode or when widescreen is not active. */
float pc_widescreen_hud_offset(void);

/* Helper functions for anchoring HUD elements in widescreen (16:9).
 * Return original_x untouched when Wide HUD is not active or scale <= 1.0. */
float pc_widescreen_hud_player_x(int player_idx, int total_players, float original_x);
float pc_widescreen_hud_timer_x(float original_x);

/* Scale one projection edge pair about `center` -- the widening is a scale
 * about the camera's horizontal centre, not about the world origin. */
static inline void pc_widescreen_widen(float scale, float center, float* lo, float* hi) {
    *lo = center + (*lo - center) * scale;
    *hi = center + (*hi - center) * scale;
}

/* EFB -> texture copy of content drawn through a widened SCREEN-pass camera.
 * That camera's image sits in the centred 1/s of its viewport, so the picture
 * the game declared (idesc->width x idesc->height) is the source rect
 * contracted about `center_x` by the same factor. `center_x` is in logical
 * framebuffer pixels: the horizontal centre of the viewport that drew the
 * content. Identical to HSD_ImageDescCopyFromEFB at scale 1. */
void pc_widescreen_copy_efb(
    struct HSD_ImageDesc* idesc, int origx, int origy, float center_x, int clear);
#ifdef __cplusplus
}
#endif
