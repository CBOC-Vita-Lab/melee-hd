/* SPDX-License-Identifier: GPL-3.0-or-later */
#include "compat.h"
#include "widescreen.h"
#include "pc.h"
#include <math.h>
#include <stdlib.h>
#include <string.h>
#include <dolphin/gx/GXAurora.h>
#include <sysdolphin/baselib/cobj.h>
#include <sysdolphin/baselib/initialize.h>
#include <sysdolphin/baselib/tobj.h>

/* Widescreen is a framebuffer-shape change, not a viewport trick: Aurora sizes
 * the content framebuffer to the presented aspect and letterboxes it inside the
 * window, so logical 640x480 always maps onto the whole framebuffer with no
 * offset. Every mapping Aurora derives from that -- viewports, scissors and EFB
 * copy regions -- therefore stays consistent, and the only thing the game has to
 * do is divide the submitted horizontal projection term by the same factor. */

/* Melee renders to a 640x480 framebuffer on GameCube. Due to NTSC analog line
 * timings and sample rate (ITU-R BT.601 / SMPTE 170M), the GameCube video
 * interface has a non-square pixel aspect ratio (PAR) of 73:80 (~0.9125).
 * The effective display aspect ratio (DAR) is therefore (640/480) * (73/80)
 * = 73:60 (~1.2167, or 584x480 at 1x). Displaying Melee at 4:3 (1.3333) results
 * in an image stretched horizontally by ~9.6%. Dolphin (since 4.0-7138) and
 * Slippi emulate this hardware PAR, presenting Melee at 73:60.
 *
 * For 16:9 widescreen, the FOV scale is (16/9) / (73/60) = 320/219 (~1.4612),
 * matching the canonical Melee widescreen Gecko code / Slippi ASM. */
#define ORIGINAL_ASPECT (73.0f / 60.0f)

static int s_mode;
static bool s_supported;

static float pc_widescreen_target(void) {
    u32 width, height;
    if (!s_mode || !s_supported)
        return ORIGINAL_ASPECT;
    if (s_mode == 1)
        return 16.0f / 9.0f;
    AuroraGetWindowSize(&width, &height);
    if (!width || !height)
        return ORIGINAL_ASPECT;
    return fmaxf(ORIGINAL_ASPECT, (float)width / height);
}

bool pc_widescreen_menu_wide(int scene_kind) {
    static int parsed;
    static unsigned long long mask;
    if (!parsed) {
        const char* e = getenv("MELEE_WIDE_SCENES");
        parsed = 1;
        if (e && !strcmp(e, "all")) {
            mask = ~0ull;
        } else if (e) {
            while (*e) {
                char* end;
                long v = strtol(e, &end, 0);
                if (end == e) break;
                if (v >= 0 && v < 64) mask |= 1ull << v;
                e = *end ? end + 1 : end;
            }
        }
    }
    return scene_kind >= 0 && scene_kind < 64 && (mask >> scene_kind & 1);
}

void pc_widescreen_set_mode(int mode) {
    s_mode = mode >= 0 && mode <= 2 ? mode : 0;
    AuroraSetViewportPolicy(AURORA_VIEWPORT_STRETCH);
    pc_widescreen_update();
}

void pc_widescreen_set_scene(bool supported) {
    s_supported = supported;
    pc_widescreen_update();
}

void pc_widescreen_update(void) {
    AuroraSetPresentationAspect(pc_widescreen_target());
}

/* Derived from the framebuffer actually in use, so geometry stays consistent
 * while a requested aspect change is still working its way through. */
float pc_widescreen_scale(void) {
    u32 width, height;
    if (HSD_GetCurrentRenderPass() != HSD_RP_SCREEN)
        return 1;
    AuroraGetRenderSize(&width, &height);
    if (!width || !height)
        return 1;
    return fmaxf(1.0f, ((float)width / height) / ORIGINAL_ASPECT);
}

/* Host harness / PC: the widening of the framebuffer in use, whatever the render pass (pc_widescreen_scale() answers 1 outside the SCREEN pass). */
float pc_widescreen_view_scale(void) {
    u32 width, height;
    if (!s_mode || !s_supported)
        return 1;
    AuroraGetRenderSize(&width, &height);
    if (!width || !height)
        return 1;
    return fmaxf(1.0f, ((float)width / height) / ORIGINAL_ASPECT);
}

static int s_sim_lock = -1;
/* Online play pins the simulation's widening to the room's setting (1 = 16:9 offscreen bounds, 0 = the original). */
void melee_vita_widescreen_sim_lock(int wide) {
    s_sim_lock = wide < 0 ? -1 : (wide != 0);
}

float pc_widescreen_sim_scale(void) {
    if (s_sim_lock >= 0)
        return s_sim_lock ? (16.0f / 9.0f) / ORIGINAL_ASPECT : 1.0f;
    {   /* host harness: a console whose own setting is wide, without a render size */
        const char* role = getenv("HDNET_TEST_ROLE");
        const char* e = NULL;
        if (role && role[0] == 'h') e = getenv("MELEE_HOST_SIM_WIDE_HOST");
        else if (role && role[0] == 'j') e = getenv("MELEE_HOST_SIM_WIDE_JOIN");
        if (!e) e = getenv("MELEE_HOST_SIM_WIDE");
        if (e && atoi(e) != 0)
            return (16.0f / 9.0f) / ORIGINAL_ASPECT;
    }
    return pc_widescreen_view_scale();
}

float pc_widescreen_cobj_scale(struct HSD_CObj* cobj) {
    if (cobj != NULL && (HSD_CObjGetFlags(cobj) & PC_COBJ_FILL_FRAME)) {
        return 1;
    }
    return pc_widescreen_scale();
}

float pc_widescreen_hud_offset(void) {
    if (pc_get_hud_mode() != 1) {
        return 0.0f;
    }
    float scale = pc_widescreen_scale();
    if (scale <= 1.0f) {
        return 0.0f;
    }
    return (scale - 1.0f) * 320.0f;
}

/* Melee's HUD projection uses a fixed perspective camera (FOV 41.539 deg, distance 64.0)
 * where 1 logical pixel at z=0 corresponds to 0.1 * (73/80) = 0.09125 world units
 * (GameCube NTSC PAR 73:80, matching ifmagnify.c). */
#define PC_HUD_WORLD_SCALE 0.09125f

float pc_widescreen_hud_timer_x(float original_x) {
    float offset = pc_widescreen_hud_offset();
    if (offset <= 0.0f) {
        return original_x;
    }
    return original_x + offset * PC_HUD_WORLD_SCALE;
}

float pc_widescreen_hud_player_x(int player_idx, int total_players, float original_x) {
    float offset = pc_widescreen_hud_offset();
    if (offset <= 0.0f || total_players <= 1 || player_idx < 0 || player_idx >= total_players) {
        return original_x;
    }
    float t = -1.0f + 2.0f * (float)player_idx / (float)(total_players - 1);
    return original_x + t * (offset * PC_HUD_WORLD_SCALE);
}

void pc_widescreen_copy_efb(
    struct HSD_ImageDesc* idesc, int origx, int origy, float center_x, int clear) {
    float scale, left, right;
    u16 width;

    if (idesc == NULL) {
        return;
    }

    scale = pc_widescreen_scale();
    if (scale <= 1.0f) {
        HSD_ImageDescCopyFromEFB(idesc, origx, origy, clear, true);
        return;
    }

    left = origx;
    right = origx + idesc->width;
    pc_widescreen_widen(1.0f / scale, center_x, &left, &right);

    /* Borrowing idesc->width for the call keeps src == dst, which is what
     * makes Aurora resolve the mapped rect 1:1 instead of resampling it: the
     * copy comes back at the region's true physical size with the 4:3 aspect
     * the model's UVs expect. The declared width is restored immediately;
     * nothing else reads it between these two lines. */
    /* HSD_MATRK-OK: put back before anything can compare it */
    width = idesc->width;
    idesc->width = (u16)lroundf(right - left);
    HSD_ImageDescCopyFromEFB(idesc, (u16)lroundf(left), (u16)origy, clear, true);
    idesc->width = width;
}
