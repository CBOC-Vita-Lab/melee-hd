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
#include "pad_vita.h"

#include <stdlib.h>
#include <string.h>

#ifdef __vita__
#include <psp2/appmgr.h>
#include <psp2/kernel/sysmem.h>
#endif

#ifndef PAD_TRIGGER_R
#define PAD_TRIGGER_R 0x0020
#endif
#ifndef PAD_TRIGGER_L
#define PAD_TRIGGER_L 0x0040
#endif

static MeleeOptions s_edit;
static MeleeOptions s_orig;
static MeleeOptions s_boot_opts;
static bool s_boot_captured;
static bool s_editing;
static bool s_dirty;      /* the live options differ from settings.bin: written once, after a quiet spell or when the page closes */
static int s_quiet;       /* hdset_tick frames since the last change */
static bool s_delay_changed;
static unsigned char s_flushed_delay;
static bool s_in_flush;
#define HDSET_SAVE_AFTER_FRAMES 30 /* ~0.5 s */

/* Weak platform hooks for netcode / display drain / pad telemetry / restart integration. */
extern bool pc_net_active(void) __attribute__((weak));
extern bool pc_net_deterministic(void) __attribute__((weak));
extern void pc_net_set_manual_delay(int frames) __attribute__((weak));
extern void oc_set_input_delay(int delay) __attribute__((weak));
extern int oc_input_delay(void) __attribute__((weak));
extern void melee_vita_set_low_lag_drain(int on) __attribute__((weak));
extern bool melee_vita_pad_get_live_state(int port, MeleeVitaPadLiveState* out) __attribute__((weak));
extern bool melee_vita_pad_ext_buttons_seen(void) __attribute__((weak));
extern int melee_vita_card_flush(void) __attribute__((weak));
extern void melee_vita_pad_stop_all_rumble(void) __attribute__((weak));
extern void melee_launch_guard_disarm(void) __attribute__((weak));
extern void melee_vita_log_stop(void) __attribute__((weak));
extern void melee_keep_awake_set_settings_open(int on) __attribute__((weak)); /* pace.c */

static int trigger_click_to_idx(int raw)
{
    int idx;
    if (raw < 120) raw = 120;
    if (raw > 240) raw = 240;
    idx = (raw - 120 + 2) / 5;
    return idx < 0 ? 0 : idx > 24 ? 24 : idx;
}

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
    bool sync_delay;
    int delay_val;
    if (s_in_flush) return;
    if (!s_dirty && !s_delay_changed) return;
    s_in_flush = true;
    sync_delay = s_delay_changed || (s_editing && s_edit.net_delay != s_orig.net_delay);
    delay_val = (int) (s_editing ? s_edit.net_delay : melee_options_get()->net_delay);
    s_dirty = false;
    s_delay_changed = false;
    melee_options_set(melee_options_get()); /* one .bak-safe write of the live options (sanitized as ever) */
    if (s_editing) {
        s_edit = *melee_options_get();
        s_orig = s_edit;
    }
    s_flushed_delay = melee_options_get()->net_delay;
    if (sync_delay && oc_set_input_delay != NULL) {
        oc_set_input_delay(delay_val);
    }
    s_in_flush = false;
}

void hdset_cancel(void)
{
    if (s_editing) {
        MeleeOptions* live = (MeleeOptions*) melee_options_get();
        *live = s_orig;
        melee_options_apply();
        s_edit = s_orig;
        s_flushed_delay = s_orig.net_delay;
    }
    s_dirty = false;
    s_quiet = 0;
    s_editing = false;
    s_delay_changed = false;
    if (melee_keep_awake_set_settings_open != NULL) melee_keep_awake_set_settings_open(0);
}

void hdset_tick(void)
{
    if (s_dirty && ++s_quiet >= HDSET_SAVE_AFTER_FRAMES) hdset_flush();
}

void hdset_begin(void)
{
    if (!s_boot_captured) {
        s_boot_opts = *melee_options_get();
        s_boot_captured = true;
    }
    s_orig = *melee_options_get();
    if (oc_input_delay != NULL) {
        int d = oc_input_delay();
        if (d >= 0 && d <= 6) s_orig.net_delay = (unsigned char) d;
    }
    s_edit = s_orig;
    s_flushed_delay = s_orig.net_delay;
    s_delay_changed = false;
    s_dirty = false;
    s_quiet = 0;
    s_editing = true;
    if (melee_keep_awake_set_settings_open != NULL) melee_keep_awake_set_settings_open(1);
}

extern int melee_options_net_locked(void); /* options.c: an online match holds synced gameplay rules */

static bool net_rules_enforced(void)
{
    return melee_options_net_locked() != 0 ||
           (pc_net_active != NULL && pc_net_active()) ||
           (pc_net_deterministic != NULL && pc_net_deterministic());
}

bool hdset_available(HdSetId id)
{
    if (id == HDS_TOUCH || id == HDS_REAR_SPEED || id == HDS_EXTRA_PADS) return !hdset_is_pstv(); /* handheld only */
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

bool hdset_online(void) { return net_rules_enforced(); }

static unsigned char s_training_boxes; /* not a saved option: off again at the next start */
bool hdset_training_boxes(void) { return s_training_boxes != 0; }

bool hdset_locked(HdSetId id)
{
    return (id == HDS_UCF || id == HDS_WIDESCREEN || id == HDS_FROZEN_STADIUM || id == HDS_UNLOCK_ALL ||
            id == HDS_CAMERA_ZOOM || id == HDS_TAP_JUMP || id == HDS_RSTICK_MODE || id == HDS_ONLINE_DELAY) &&
           net_rules_enforced();
}

static unsigned char effective_msaa(const MeleeOptions* o)
{
    if (o->msaa_user) return o->msaa;
    if (o->performance_mode == 1 || (o->performance_mode == 0 && o->msaa == 1 && melee_options_auto_4x_on())) return 2; /* where each scene starts */
    return o->msaa;
}

int hdset_get(HdSetId id)
{
    const MeleeOptions* o = s_editing ? &s_edit : melee_options_get();
    if (id == HDS_TRAINING_BOXES) return s_training_boxes;
    switch (id) {
    case HDS_WIDESCREEN: return o->widescreen;
    case HDS_EDGE: return o->edge_aa ? o->edge_str : 0;
    case HDS_MSAA: return effective_msaa(o); /* what is used: 4x in Auto 60 and Max Quality until the player picks a level */
    case HDS_ANISO: return o->aniso < 1 ? 1 : o->aniso;
    case HDS_FRAMETIME: return o->show_fps;
    case HDS_REVERB: return o->reverb;
    case HDS_UNLOCK_ALL: return o->unlock_all;
    case HDS_FROZEN_STADIUM: return o->frozen_stadium;
    case HDS_UCF: return o->ucf;
    case HDS_CSTICK_1P: return o->cstick_1p;
    case HDS_STICK_MAP: return o->stick_map;
    case HDS_DEADZONE: return o->stick_deadzone;
    case HDS_REACH: return o->stick_reach;
    case HDS_NOTCH: return o->stick_notch;
    case HDS_GATE: return o->stick_gate;
    case HDS_SNAPBACK: return o->stick_snapback;
    case HDS_LIGHTSHIELD: return o->lightshield;
    case HDS_RUMBLE: return o->rumble;
    case HDS_PERF_MODE: return o->performance_mode;
    case HDS_FRAME_RATE: return o->frame_rate;
    case HDS_TOUCH: return !o->touch_off;
    case HDS_CAMERA_ZOOM: {
        int z = o->camera_zoom;
        int idx;
        if (z == 0) z = 100;
        if (z < 85) z = 85;
        if (z > 135) z = 135;
        idx = (z - 85 + 2) / 5;
        return idx < 0 ? 0 : idx > 10 ? 10 : idx;
    }
    case HDS_STICK_CURVE: return o->stick_curve;
    case HDS_DIAG_NOTCH: return o->stick_diag_notch;
    case HDS_CSTICK_DEADZONE: return o->cstick_deadzone;
    case HDS_CSTICK_REACH: return o->cstick_reach;
    case HDS_TAP_JUMP: return o->tap_jump != 0 ? 1 : 0;
    case HDS_RSTICK_MODE: return o->rstick_mode == 1 ? 1 : 0;
    case HDS_TRIGGER_MODE: return o->trigger_mode;
    case HDS_TRIGGER_CLICK: return trigger_click_to_idx(o->trigger_hard_press);
    case HDS_REAR_SPEED: {
        int f = o->rear_debounce;
        if (f < 1) f = 1;
        if (f > 3) f = 3;
        return f - 1; /* 1..3 frames -> UI 0..2 */
    }
    case HDS_EXTRA_PADS: return o->extra_pads;
    case HDS_ONLINE_DELAY: return o->net_delay;
    case HDS_LOW_LAG_DRAIN: return o->low_lag_drain != 0 ? 1 : 0;
    case HDS_SHIELD_JUMP_GRAB: return o->shield_jump_grab;
    default: return 0;
    }
}

void hdset_set(HdSetId id, int v)
{
    MeleeOptions prev;
    if (id == HDS_TRAINING_BOXES) {
        s_training_boxes = v != 0;
        return;
    }
    if (!s_editing) {
        s_edit = *melee_options_get();
        if (!s_dirty) s_flushed_delay = s_edit.net_delay;
    }
    prev = s_edit;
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
    case HDS_STICK_CURVE: s_edit.stick_curve = (unsigned char) (v < 0 ? 0 : v > 3 ? 3 : v); break;
    case HDS_DIAG_NOTCH: s_edit.stick_diag_notch = (unsigned char) (v < 0 ? 0 : v > 2 ? 2 : v); break;
    case HDS_CSTICK_DEADZONE: s_edit.cstick_deadzone = (unsigned char) (v < 1 ? 1 : v > 10 ? 10 : v); break;
    case HDS_CSTICK_REACH: s_edit.cstick_reach = (unsigned char) (v < 1 ? 1 : v > 10 ? 10 : v); break;
    case HDS_TAP_JUMP: s_edit.tap_jump = (unsigned char) (v != 0 ? 1 : 0); break;
    case HDS_RSTICK_MODE: s_edit.rstick_mode = (unsigned char) (v == 1 ? 1 : 0); break;
    case HDS_TRIGGER_MODE: s_edit.trigger_mode = (unsigned char) (v < 0 ? 0 : v > 2 ? 2 : v); break;
    case HDS_TRIGGER_CLICK: {
        int idx = v < 0 ? 0 : v > 24 ? 24 : v;
        s_edit.trigger_hard_press = (unsigned char) (120 + idx * 5);
        break;
    }
    case HDS_REAR_SPEED: {
        int idx = v < 0 ? 0 : v > 2 ? 2 : v;
        s_edit.rear_debounce = (unsigned char) (idx + 1);
        break;
    }
    case HDS_EXTRA_PADS: s_edit.extra_pads = (unsigned char) (v < 0 ? 0 : v > 2 ? 2 : v); break;
    case HDS_ONLINE_DELAY: {
        int d = v < 0 ? 0 : v > 6 ? 6 : v;
        s_edit.net_delay = (unsigned char) d;
        s_delay_changed = (s_edit.net_delay != s_flushed_delay);
        break;
    }
    case HDS_LOW_LAG_DRAIN:
        s_edit.low_lag_drain = (unsigned char) (v != 0 ? 1 : 0);
        if (melee_vita_set_low_lag_drain != NULL) melee_vita_set_low_lag_drain(s_edit.low_lag_drain);
        break;
    case HDS_SHIELD_JUMP_GRAB: s_edit.shield_jump_grab = (unsigned char) (v < 0 ? 0 : v > 2 ? 2 : v); break;
    default: break;
    }
    if (memcmp(&s_edit, &prev, sizeof(s_edit)) != 0) live_apply();
}

/* Restore Defaults for one row: the default value, and for multisampling also "not chosen by the player" (the mode's own 4x applies again). */
void hdset_restore(HdSetId id)
{
    hdset_set(id, hdset_default(id));
    if (id == HDS_MSAA && s_editing && s_edit.msaa_user) {
        MeleeOptions d;
        melee_options_defaults(&d);
        s_edit.msaa = d.msaa;      /* (hdset_default gives the level in use, 4x) */
        s_edit.msaa_user = 0;
        live_apply();
    }
}

int hdset_default(HdSetId id)
{
    MeleeOptions d;
    MeleeOptions save = s_edit;
    bool was_editing = s_editing;
    int v;
    if (id == HDS_TRAINING_BOXES) return 0;
    melee_options_defaults(&d);
    s_edit = d;
    s_editing = true;
    v = hdset_get(id);
    s_edit = save;
    s_editing = was_editing;
    return v;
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

bool hdset_edge_blocked_by_msaa(void)
{
#ifdef MELEE_HD_BACKEND_GXM
    const MeleeOptions* cur = s_editing ? &s_edit : melee_options_get();
    const char* ov = getenv("GXV_EDGE_WITH_MSAA");
    if (cur->performance_mode == 2) return false;
    if (effective_msaa(cur) == 0) return false;
    if (ov != NULL && strcmp(ov, "1") == 0) return false;
    return true;
#else
    return false;
#endif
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
        if (!melee_options_edge_live_ready() && cur->edge_aa != 0 && !hdset_edge_blocked_by_msaa()) return true;
    }
    return false;
}

void hdset_end(void)
{
    if (s_editing && memcmp(&s_edit, &s_orig, sizeof(s_edit)) != 0) live_apply();
    hdset_flush();
    s_editing = false;
    if (melee_keep_awake_set_settings_open != NULL) melee_keep_awake_set_settings_open(0);
}

/* ---- 1.2 Smash Mechanics, Live Pad State & Restart bridge ---- */
int pc_hdset_get_tap_jump(void)
{
    if (net_rules_enforced()) return 1;
    return melee_options_tap_jump() != 0 ? 1 : 0;
}

int pc_hdset_get_rstick_mode(void)
{
    if (net_rules_enforced()) return 0;
    return melee_options_rstick_mode() == 1 ? 1 : 0;
}

bool pc_hdset_live_pad_state_port(int port, PcHdLivePad* out)
{
    if (out == NULL) return false;
    memset(out, 0, sizeof(*out));
    if (melee_vita_pad_get_live_state != NULL) {
        MeleeVitaPadLiveState st;
        memset(&st, 0, sizeof(st));
        if (melee_vita_pad_get_live_state(port, &st)) {
            out->raw_x = st.raw_x;
            out->raw_y = st.raw_y;
            out->map_x = st.mapped_x;
            out->map_y = st.mapped_y;
            out->raw_cx = st.raw_cx;
            out->raw_cy = st.raw_cy;
            out->map_cx = st.mapped_cx;
            out->map_cy = st.mapped_cy;
            out->raw_lt = st.raw_lt;
            out->raw_rt = st.raw_rt;
            out->map_lt = st.analog_l;
            out->map_rt = st.analog_r;
            out->has_ext_pad = st.ext_pad != 0;
            out->buttons_mask = (st.digital_l ? PAD_TRIGGER_L : 0u) | (st.digital_r ? PAD_TRIGGER_R : 0u);
            return true;
        }
    }
    out->has_ext_pad = hdset_ext_pad_active();
    return false;
}

bool pc_hdset_live_pad_state(PcHdLivePad* out)
{
    return pc_hdset_live_pad_state_port(0, out);
}

bool pc_hdset_restart_app(void)
{
    hdset_end();
    if (melee_vita_card_flush != NULL) (void) melee_vita_card_flush();
    if (melee_vita_pad_stop_all_rumble != NULL) melee_vita_pad_stop_all_rumble();
    if (melee_launch_guard_disarm != NULL) melee_launch_guard_disarm();
    if (melee_vita_log_stop != NULL) melee_vita_log_stop();
#ifdef __vita__
    sceAppMgrLoadExec("app0:eboot.bin", NULL, NULL);
    return true;
#else
    return false;
#endif
}

/* ---- button layout presets & 1.2 per-port hooks (tables in pad_mapping.h; the layout itself lives in pad.c) ---- */
extern bool melee_vita_pad_set_all_mapping(const uint8_t mapping[MELEE_VITA_BUTTON_COUNT]) __attribute__((weak));
extern int melee_vita_pad_get_mapping(int physical_button) __attribute__((weak));
extern int melee_vita_pad_get_physical_button_for_action_port(int port, int action) __attribute__((weak));
extern bool melee_vita_pad_set_mapping_port(int port, int phys, int action) __attribute__((weak));
extern bool melee_vita_pad_clear_mapping_port(int port, int phys) __attribute__((weak));
extern void melee_vita_pad_reset_mapping_port(int port) __attribute__((weak));
extern bool melee_vita_pad_set_all_mapping_port(int port, const uint8_t mapping[MELEE_VITA_BUTTON_COUNT]) __attribute__((weak));
extern int melee_vita_pad_get_mapping_port(int port, int phys) __attribute__((weak));
extern int melee_vita_pad_action_count(void) __attribute__((weak));
extern int melee_vita_pad_phys_count(void) __attribute__((weak));

__attribute__((weak)) bool hdset_ext_pad_active(void)
{
    if (hdset_is_pstv()) return true;
    return melee_vita_pad_ext_buttons_seen != NULL && melee_vita_pad_ext_buttons_seen();
}

static bool use_pstv_presets(void)
{
    return hdset_is_pstv() || hdset_ext_pad_active();
}

int hdset_map_preset_count(void) { return melee_vita_pad_preset_count(use_pstv_presets()); }
const char* hdset_map_preset_name(int preset) { return melee_vita_pad_preset_name(use_pstv_presets(), preset); }
const char* hdset_map_preset_desc(int preset) { return melee_vita_pad_preset_desc(use_pstv_presets(), preset); }

int hdset_map_preset_phys(int preset, int action)
{
    uint8_t m[MELEE_VITA_BUTTON_COUNT];
    int i;
    if (!melee_vita_pad_preset_mapping(m, use_pstv_presets(), preset)) return -1;
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; i++)
        if (m[i] == action) return i;
    return -1;
}

bool hdset_map_preset_apply(int preset)
{
    uint8_t m[MELEE_VITA_BUTTON_COUNT];
    if (melee_vita_pad_set_all_mapping == NULL || !melee_vita_pad_preset_mapping(m, use_pstv_presets(), preset)) return false;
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
    return melee_vita_pad_preset_match(m, use_pstv_presets());
}

/* Weak fallbacks so platforms/vita-hd/src/hdset_pad.c can provide strong Vita implementations without duplicate symbols,
 * while host builds and unit tests still link cleanly. */
__attribute__((weak)) bool hdset_map_per_port_supported(void)
{
    return melee_vita_pad_get_physical_button_for_action_port != NULL &&
           melee_vita_pad_set_mapping_port != NULL;
}

__attribute__((weak)) int hdset_map_action_count(void)
{
    if (melee_vita_pad_action_count != NULL) {
        int n = melee_vita_pad_action_count();
        if (n >= 9 && n <= 12) return n;
    }
    return MELEE_VITA_ACTION_COUNT;
}

__attribute__((weak)) int hdset_map_phys_count(void)
{
    if (melee_vita_pad_phys_count != NULL) {
        int n = melee_vita_pad_phys_count();
        if (n >= MELEE_VITA_BUTTON_COUNT && n <= 20) return n;
    }
    return MELEE_VITA_BUTTON_COUNT;
}

__attribute__((weak)) int hdset_map_get_phys_port(int port, int phys)
{
    if (melee_vita_pad_get_mapping_port != NULL) {
        return melee_vita_pad_get_mapping_port(port, phys);
    }
    if (melee_vita_pad_get_mapping != NULL) {
        return melee_vita_pad_get_mapping(phys);
    }
    return -1;
}

__attribute__((weak)) int hdset_map_get_port(int port, int action)
{
    if (melee_vita_pad_get_physical_button_for_action_port != NULL) {
        return melee_vita_pad_get_physical_button_for_action_port(port, action);
    }
    if (melee_vita_pad_get_mapping != NULL) {
        int i, n = hdset_map_phys_count();
        if (n > MELEE_VITA_BUTTON_COUNT) n = MELEE_VITA_BUTTON_COUNT;
        for (i = 0; i < n; i++) {
            if (melee_vita_pad_get_mapping(i) == action) return i;
        }
    }
    return -1;
}

__attribute__((weak)) bool hdset_map_assign_port(int port, int action, int phys)
{
    if (melee_vita_pad_set_mapping_port != NULL) {
        return melee_vita_pad_set_mapping_port(port, phys, action);
    }
    return false;
}

__attribute__((weak)) void hdset_map_unbind_port(int port, int action)
{
    if (melee_vita_pad_clear_mapping_port != NULL) {
        int p = hdset_map_get_port(port, action);
        if (p >= 0) (void) melee_vita_pad_clear_mapping_port(port, p);
    }
}

__attribute__((weak)) void hdset_map_reset_port(int port)
{
    if (melee_vita_pad_reset_mapping_port != NULL) {
        melee_vita_pad_reset_mapping_port(port);
    }
}

__attribute__((weak)) bool hdset_map_preset_apply_port(int port, int preset)
{
    uint8_t m[MELEE_VITA_BUTTON_COUNT];
    if (melee_vita_pad_set_all_mapping_port != NULL &&
        melee_vita_pad_preset_mapping(m, use_pstv_presets(), preset))
    {
        return melee_vita_pad_set_all_mapping_port(port, m);
    }
    return hdset_map_preset_apply(preset);
}

__attribute__((weak)) int hdset_map_preset_current_port(int port)
{
    if (melee_vita_pad_get_mapping_port != NULL) {
        uint8_t m[MELEE_VITA_BUTTON_COUNT];
        int i;
        for (i = 0; i < MELEE_VITA_BUTTON_COUNT; i++) {
            int const a = melee_vita_pad_get_mapping_port(port, i);
            m[i] = a < 0 ? MELEE_VITA_ACTION_UNBOUND : (uint8_t) a;
        }
        return melee_vita_pad_preset_match(m, use_pstv_presets());
    }
    return hdset_map_preset_current();
}

__attribute__((weak)) const char* hdset_map_phys_name_ex(int phys)
{
    static const char* const k_names[20] = {
        "CROSS", "CIRCLE", "SQUARE", "TRIANGLE", "L", "R", "SELECT", "START",
        "L2", "R2", "L3", "R3", "REAR LEFT", "REAR RIGHT",
        "REAR BL", "REAR BR", "D-UP", "D-DOWN", "D-LEFT", "D-RIGHT",
    };
    if (use_pstv_presets()) {
        if (phys == MELEE_VITA_BUTTON_L) return "L1";
        if (phys == MELEE_VITA_BUTTON_R) return "R1";
    }
    if (hdset_map_phys_count() >= 16) {
        if (phys == 12) return "REAR TL";
        if (phys == 13) return "REAR TR";
    }
    return phys >= 0 && phys < 20 ? k_names[phys] : "?";
}
