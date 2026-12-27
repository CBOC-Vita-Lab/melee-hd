/* SPDX-License-Identifier: GPL-3.0-or-later */
/* HD Settings bridge (src/pc/hdset.h) over the option store.  Shared by the Vita build and the host harness. */
#if defined(__has_include)
#if __has_include(<pc/hdset.h>)
#include <pc/hdset.h>
#else
#include "../../../src/pc/hdset.h"
#endif
#else
#include <pc/hdset.h>
#endif
#include "vita_options.h"
#include "pad_mapping.h"

#include <stdlib.h>
#include <string.h>

#ifdef __vita__
#include <psp2/kernel/sysmem.h>
#endif

static MeleeOptions s_edit;
static MeleeOptions s_orig;
static MeleeOptions s_boot_opts;
static bool s_boot_captured;
static bool s_editing;
static bool s_dirty;      /* the live options differ from settings.bin: written once, after a quiet spell or when the page closes */
static int s_quiet;       /* hdset_tick frames since the last change */
#define HDSET_SAVE_AFTER_FRAMES 30 /* ~0.5 s */

/* Apply the edit copy to the live option store without touching the memory card (a slider sweep is many steps; each used to be a synced
 * write).  The store's own setter is the one that writes, so the live copy is updated in place here and hdset_flush() writes it once.
 * The page only produces in-range values, so the store's sanitize pass has nothing to clamp meanwhile. */
static void live_apply(void)
{
    MeleeOptions* live = (MeleeOptions*) melee_options_get();
    *live = s_edit;
    melee_options_apply();
    s_dirty = true;
    s_quiet = 0;
}

void hdset_flush(void)
{
    if (!s_dirty) return;
    s_dirty = false;
    melee_options_set(melee_options_get()); /* one .bak-safe write of the live options (sanitized as ever) */
    if (s_editing) {
        s_edit = *melee_options_get();
        s_orig = s_edit;
    }
}

void hdset_tick(void)
{
    if (s_dirty && ++s_quiet >= HDSET_SAVE_AFTER_FRAMES) hdset_flush();
}

extern void melee_keep_awake_set_settings_open(int on) __attribute__((weak)); /* pace.c */

void hdset_begin(void)
{
    if (!s_boot_captured) {
        s_boot_opts = *melee_options_get();
        s_boot_captured = true;
    }
    s_orig = *melee_options_get();
    s_edit = s_orig;
    s_editing = true;
    if (melee_keep_awake_set_settings_open != NULL) melee_keep_awake_set_settings_open(1);
}

extern int melee_options_net_locked(void); /* options.c: an online match holds synced gameplay rules */

bool hdset_available(HdSetId id)
{
    if (id == HDS_TOUCH) return !hdset_is_pstv(); /* a PS TV has no touch screen */
    return id == HDS_RUMBLE ? hdset_rumble_capable() : true;
}

extern int melee_vita_card_busy(void) __attribute__((weak)); /* card.c */

bool hdset_save_busy(void)
{
    return melee_vita_card_busy != 0 && melee_vita_card_busy() != 0;
}

bool hdset_frametime_on(void)
{
    return melee_options_get()->show_fps != 0;
}

bool hdset_online(void) { return melee_options_net_locked() != 0; }

bool hdset_locked(HdSetId id)
{
    return (id == HDS_UCF || id == HDS_WIDESCREEN || id == HDS_FROZEN_STADIUM || id == HDS_UNLOCK_ALL || id == HDS_CAMERA_ZOOM) &&
           melee_options_net_locked() != 0;
}

static unsigned char effective_msaa(const MeleeOptions* o)
{
    return (o->performance_mode == 1 && !o->msaa_user) ? 2 : o->msaa;
}

int hdset_get(HdSetId id)
{
    switch (id) {
    case HDS_WIDESCREEN: return s_edit.widescreen;
    case HDS_EDGE: return s_edit.edge_aa ? s_edit.edge_str : 0;
    case HDS_MSAA: return effective_msaa(&s_edit); /* what is used: Max Quality is 4x until the player picks a level */
    case HDS_ANISO: return s_edit.aniso < 1 ? 1 : s_edit.aniso;
    case HDS_FRAMETIME: return s_edit.show_fps;
    case HDS_REVERB: return s_edit.reverb;
    case HDS_UNLOCK_ALL: return s_edit.unlock_all;
    case HDS_FROZEN_STADIUM: return s_edit.frozen_stadium;
    case HDS_UCF: return s_edit.ucf;
    case HDS_CSTICK_1P: return s_edit.cstick_1p;
    case HDS_STICK_MAP: return s_edit.stick_map;
    case HDS_DEADZONE: return s_edit.stick_deadzone;
    case HDS_REACH: return s_edit.stick_reach;
    case HDS_NOTCH: return s_edit.stick_notch;
    case HDS_GATE: return s_edit.stick_gate;
    case HDS_SNAPBACK: return s_edit.stick_snapback;
    case HDS_LIGHTSHIELD: return s_edit.lightshield;
    case HDS_RUMBLE: return s_edit.rumble;
    case HDS_PERF_MODE: return s_edit.performance_mode;
    case HDS_FRAME_RATE: return s_edit.frame_rate;
    case HDS_TOUCH: return !s_edit.touch_off;
    case HDS_CAMERA_ZOOM: {
        int z = s_edit.camera_zoom;
        int idx;
        if (z == 0) z = 100;
        if (z < 85) z = 85;
        if (z > 135) z = 135;
        idx = (z - 85 + 2) / 5;
        return idx < 0 ? 0 : idx > 10 ? 10 : idx;
    }
    default: return 0;
    }
}

void hdset_set(HdSetId id, int v)
{
    MeleeOptions prev = s_edit;
    switch (id) {
    case HDS_WIDESCREEN: s_edit.widescreen = (unsigned char) v; break;
    case HDS_EDGE:
        s_edit.edge_aa = v > 0;
        if (v > 0) s_edit.edge_str = (unsigned char) v;
        break;
    case HDS_MSAA: s_edit.msaa = (unsigned char) v; s_edit.msaa_user = 1; break; /* the player's own level: Max Quality keeps it (hdset_restore clears it) */
    case HDS_ANISO: s_edit.aniso = (unsigned char) v; break;
    case HDS_FRAMETIME: s_edit.show_fps = (unsigned char) v; break;
    case HDS_REVERB: s_edit.reverb = (unsigned char) v; break;
    case HDS_UNLOCK_ALL: s_edit.unlock_all = (unsigned char) v; break;
    case HDS_FROZEN_STADIUM: s_edit.frozen_stadium = (unsigned char) v; break;
    case HDS_UCF: s_edit.ucf = (unsigned char) v; break;
    case HDS_CSTICK_1P: s_edit.cstick_1p = (unsigned char) v; break;
    case HDS_STICK_MAP: s_edit.stick_map = (unsigned char) v; break;
    case HDS_DEADZONE: s_edit.stick_deadzone = (unsigned char) v; break;
    case HDS_REACH: s_edit.stick_reach = (unsigned char) v; break;
    case HDS_NOTCH: s_edit.stick_notch = (unsigned char) v; break;
    case HDS_GATE: s_edit.stick_gate = (unsigned char) v; break;
    case HDS_SNAPBACK: s_edit.stick_snapback = (unsigned char) v; break;
    case HDS_LIGHTSHIELD: s_edit.lightshield = (unsigned char) v; break;
    case HDS_RUMBLE: s_edit.rumble = (unsigned char) v; break;
    case HDS_PERF_MODE: s_edit.performance_mode = (unsigned char) v; break;
    case HDS_FRAME_RATE: s_edit.frame_rate = (unsigned char) v; break;
    case HDS_TOUCH: s_edit.touch_off = v == 0; break;
    case HDS_CAMERA_ZOOM: {
        int idx = v < 0 ? 0 : v > 10 ? 10 : v;
        s_edit.camera_zoom = (unsigned char) (85 + idx * 5);
        break;
    }
    default: break;
    }
    if (s_editing && memcmp(&s_edit, &prev, sizeof(s_edit)) != 0) live_apply();
}

/* Restore Defaults for one row: the default value, and for multisampling also "not chosen by the player" (Max Quality's 4x applies again). */
void hdset_restore(HdSetId id)
{
    hdset_set(id, hdset_default(id));
    if (id == HDS_MSAA && s_editing && s_edit.msaa_user) {
        s_edit.msaa_user = 0;
        live_apply();
    }
}

int hdset_default(HdSetId id)
{
    MeleeOptions d;
    int keep;
    melee_options_defaults(&d);
    keep = hdset_get(id);
    {
        MeleeOptions save = s_edit;
        int v;
        s_edit = d;
        v = hdset_get(id);
        s_edit = save;
        (void) keep;
        return v;
    }
}

extern int melee_pace_auto_hz(void) __attribute__((weak)); /* pace.c (absent in the host harness: 60) */

int hdset_frame_rate_auto_hz(void) { return melee_pace_auto_hz != NULL ? melee_pace_auto_hz() : 60; }

extern bool melee_vita_is_pstv(void) __attribute__((weak)); /* optional platform hook */

bool hdset_is_pstv(void)
{
    if (melee_vita_is_pstv != 0) return melee_vita_is_pstv();
#ifdef __vita__
    {
        static int s_pstv = -1;
        if (s_pstv < 0) s_pstv = sceKernelIsPSVitaTV() > 0 ? 1 : 0;
        return s_pstv != 0;
    }
#else
    {
        const char* e = getenv("MELEE_HOST_PSTV");
        if (!e || !*e) e = getenv("MELEE_VITAIZE_PSTV");
        return e != NULL && e[0] == '1';
    }
#endif
}

bool hdset_edge_live_ready(void)
{
    return melee_options_edge_live_ready() != 0;
}

bool hdset_needs_restart(void)
{
    const MeleeOptions* cur;
    if (!s_boot_captured) {
        s_boot_opts = *melee_options_get();
        s_boot_captured = true;
    }
    cur = s_editing ? &s_edit : melee_options_get();
    if (cur->performance_mode != s_boot_opts.performance_mode) return true;
    if (cur->aniso != s_boot_opts.aniso) return true;
    if (cur->performance_mode != 2) {
        if (effective_msaa(cur) != effective_msaa(&s_boot_opts)) return true;
        if (!melee_options_edge_live_ready() && cur->edge_aa != 0) return true;
    }
    return false;
}

void hdset_end(void)
{
    if (memcmp(&s_edit, &s_orig, sizeof(s_edit)) != 0) live_apply();
    hdset_flush();
    s_editing = false;
    if (melee_keep_awake_set_settings_open != NULL) melee_keep_awake_set_settings_open(0);
}

/* ---- button layout presets (tables in pad_mapping.h; the layout itself lives in the pad layer, pad.c) ---- */
extern bool melee_vita_pad_set_all_mapping(const uint8_t mapping[MELEE_VITA_BUTTON_COUNT]) __attribute__((weak));
extern int melee_vita_pad_get_mapping(int physical_button) __attribute__((weak));

int hdset_map_preset_count(void) { return melee_vita_pad_preset_count(hdset_is_pstv()); }
const char* hdset_map_preset_name(int preset) { return melee_vita_pad_preset_name(hdset_is_pstv(), preset); }
const char* hdset_map_preset_desc(int preset) { return melee_vita_pad_preset_desc(hdset_is_pstv(), preset); }

int hdset_map_preset_phys(int preset, int action)
{
    uint8_t m[MELEE_VITA_BUTTON_COUNT];
    int i;
    if (!melee_vita_pad_preset_mapping(m, hdset_is_pstv(), preset)) return -1;
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; i++)
        if (m[i] == action) return i;
    return -1;
}

bool hdset_map_preset_apply(int preset)
{
    uint8_t m[MELEE_VITA_BUTTON_COUNT];
    if (melee_vita_pad_set_all_mapping == NULL || !melee_vita_pad_preset_mapping(m, hdset_is_pstv(), preset)) return false;
    return melee_vita_pad_set_all_mapping(m);
}

int hdset_map_preset_current(void)
{
    uint8_t m[MELEE_VITA_BUTTON_COUNT];
    int i;
    if (melee_vita_pad_get_mapping == NULL) return -1;
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; i++) {
        int const a = melee_vita_pad_get_mapping(i);
        m[i] = a < 0 ? MELEE_VITA_ACTION_UNBOUND : (uint8_t) a;
    }
    return melee_vita_pad_preset_match(m, hdset_is_pstv());
}
