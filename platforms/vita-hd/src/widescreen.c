/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Vita implementation of the PC widescreen contract.
 *
 * Mirrors src/pc/widescreen.c: scenes that support widescreen (gameplay) map
 * the logical 640x480 framebuffer onto the whole 960x544 screen and the game
 * widens its SCREEN-pass projections by pc_widescreen_scale(); every other
 * scene is shown at Melee's original 73:60 display aspect, pillarboxed. */
#include <pc/widescreen.h>
#include <pc/pc.h>
#include "vita_options.h"

#include <math.h>
#include <melee/gm/forward.h>
#include <sysdolphin/baselib/cobj.h>
#include <sysdolphin/baselib/initialize.h>
#include <sysdolphin/baselib/tobj.h>

/* GameCube NTSC pixels are 73:80, so Melee's 640x480 picture is 73:60. */
#define ORIGINAL_ASPECT (73.0f / 60.0f)
#define VITA_ASPECT (960.0f / 544.0f)

static int s_mode = 1;

/* Melee HD: the player's Options value (0 off, 1 gameplay widening, 2 widening + widened HUD); called once after the options load. */
void melee_vita_widescreen_apply_options(void)
{
    const int mode = (int) melee_options_get()->widescreen;
    s_mode = (mode >= 0 && mode <= 2) ? mode : 1;
}
static bool s_supported;
/* Set when a projection was widened since the last present: the picture of that frame is a true 16:9 one.  It is the frame's own fact (what
 * pc_widescreen_scale() handed to the cameras while it was drawn), so a scene change can never present one picture with the other shape. */
static int s_frame_wide;

void pc_widescreen_set_mode(int mode)
{
    s_mode = mode >= 0 && mode <= 2 ? mode : 1;
    s_frame_wide = 0;
}

void pc_widescreen_set_scene(bool supported)
{
    /* A scene change drops the latch: widening asked for by the leaving scene's last update must not tag the first picture of the new one. */
    if (s_supported != supported) s_frame_wide = 0;
    s_supported = supported;
}

/* 1 when the picture being finished was drawn with widened projections (full 960x544), 0 when it is the original 73:60 picture (pillarboxed).
 * Reads and clears the latch.  The game thread calls it once per display copy (vgx_host_vita_hd.cpp CopyHook, from GXCopyDisp) and the answer travels
 * with the picture to the present hook on the back end thread, which is a frame or two behind. */
int melee_vita_present_is_wide(void)
{
    const int wide = s_frame_wide;
    s_frame_wide = 0;
    return wide;
}

void pc_widescreen_update(void) {}

/* Non-gameplay scenes drawn true 16:9 (Options: widescreen on, menus_pillar off).
 * The credits (GS_STAFFROLL) stay 73:60: their cockpit frame is 4:3 art, which
 * widened ends in two straight cuts with the aiming crosshair running outside it. */
bool pc_widescreen_menu_wide(int scene_kind)
{
    if (melee_options_get()->menus_pillar) return false;
    switch (scene_kind) {
    case GS_TITLE:
    case GS_MENU:
    case GS_CSS:
    case GS_SSS:
    case GS_PRIZE_INTERFACE:
    case GS_ONLINE_LOBBY:
    case GS_RESULTS:
    case GS_MOVIE_OPENING:
    case GS_MOVIE_HOWTO:
    case GS_MOVIE_END:
    case GS_MOVIE_OMAKE15:
    case GS_INTRO_EASY:
    case GS_INTRO_NORMAL:
    case GS_INTRO_ALLSTAR:
    case GS_CUTSCENE_LUIGI:
    case GS_CUTSCENE_BRINSTAR:
    case GS_CUTSCENE_EXPLOSION:
    case GS_CUTSCENE_3KIRBYS:
    case GS_CUTSCENE_GIANTKIRBY:
    case GS_CUTSCENE_STARFOX:
    case GS_CUTSCENE_FZERO:
    case GS_CUTSCENE_METAL:
    case GS_CUTSCENE_BOWSERTOY:
    case GS_CUTSCENE_GIGATRANSFORM:
    case GS_CUTSCENE_GIGADEFEATED:
    case GS_REGEND_TOYFALL:
    case GS_REGEND_CONGRATS:
    case GS_GAMEOVER:
    case GS_COMING_SOON:
    case GS_APPROACH:
    case GS_TOY_GALLERY:
    case GS_TOY_LOTTERY:
    case GS_TOY_COLLECTION:
    case GS_TOU_SETUP:
    case GS_TOU_BRACKET:
    case GS_TOU_ALT:
    case GS_MEMCARD:
    case GS_PROG_SCAN:
    case GS_DEBUG_MENU:
        return true;
    default:
        return false;
    }
}

/* Whether the Options ask for widening at all (0: every scene is the original 73:60 picture).  Only gameplay scenes widen their
 * projections; every other picture is presented pillarboxed (melee_vita_present_is_wide). */
int melee_vita_widescreen_active(void)
{
    return s_mode != 0;
}

/* Horizontal widening of gameplay cameras, independent of the render pass so
 * game logic (on-screen tests, HUD placement) can match what is drawn. */
float melee_vita_widescreen_view_scale(void)
{
    return s_mode != 0 && s_supported ? VITA_ASPECT / ORIGINAL_ASPECT : 1.0f;
}

float pc_widescreen_view_scale(void)
{
    return melee_vita_widescreen_view_scale();
}

/* Online: the widening that decides offscreen damage must be the same on every machine, so the online layer pins it to the room setting for
 * the length of a match (1 = 16:9 bounds, 0 = the original 73:60 bounds) and releases it (-1) afterwards.  Offline it follows the local option. */
static int s_sim_lock = -1;

void melee_vita_widescreen_sim_lock(int wide)
{
    s_sim_lock = wide < 0 ? -1 : (wide != 0);
}

float pc_widescreen_sim_scale(void)
{
    if (s_sim_lock >= 0) return s_sim_lock ? VITA_ASPECT / ORIGINAL_ASPECT : 1.0f;
    return melee_vita_widescreen_view_scale();
}

float pc_widescreen_scale(void)
{
    if (s_mode == 0 || !s_supported) return 1.0f;
    if (HSD_GetCurrentRenderPass() != HSD_RP_SCREEN) return 1.0f;
    s_frame_wide = 1;
    return VITA_ASPECT / ORIGINAL_ASPECT;
}

float pc_widescreen_cobj_scale(struct HSD_CObj* cobj)
{
    if (cobj != NULL && (HSD_CObjGetFlags(cobj) & PC_COBJ_FILL_FRAME)) {
        if (s_mode != 0 && s_supported && HSD_GetCurrentRenderPass() == HSD_RP_SCREEN)
            s_frame_wide = 1;
        return 1.0f;
    }
    return pc_widescreen_scale();
}

float pc_widescreen_hud_offset(void)
{
    float scale;
    if (pc_get_hud_mode() != 1) return 0.0f;
    scale = melee_vita_widescreen_view_scale();
    return scale <= 1.0f ? 0.0f : (scale - 1.0f) * 320.0f;
}

#define PC_HUD_WORLD_SCALE 0.09125f

float pc_widescreen_hud_timer_x(float original_x)
{
    const float offset = pc_widescreen_hud_offset();
    return offset <= 0.0f ? original_x : original_x + offset * PC_HUD_WORLD_SCALE;
}

float pc_widescreen_hud_player_x(int player_idx, int total_players, float original_x)
{
    const float offset = pc_widescreen_hud_offset();
    float t;
    if (offset <= 0.0f || total_players <= 1 || player_idx < 0 || player_idx >= total_players)
        return original_x;
    t = -1.0f + 2.0f * (float) player_idx / (float) (total_players - 1);
    return original_x + t * (offset * PC_HUD_WORLD_SCALE);
}

void pc_widescreen_copy_efb(struct HSD_ImageDesc* image, int origin_x,
                            int origin_y, float center_x, int clear)
{
    float scale, left, right;
    u16 width;
    if (image == NULL) return;
    scale = pc_widescreen_scale();
    if (scale <= 1.0f) {
        HSD_ImageDescCopyFromEFB(image, origin_x, origin_y, clear, true);
        return;
    }
    left = (float) origin_x;
    right = origin_x + image->width;
    pc_widescreen_widen(1.0f / scale, center_x, &left, &right);
    width = image->width;
    image->width = (u16) lroundf(right - left);
    HSD_ImageDescCopyFromEFB(image, (u16) lroundf(left), (u16) origin_y, clear, true);
    image->width = width;
}
