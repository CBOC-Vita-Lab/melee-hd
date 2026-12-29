/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Vita & PS TV controls presented through the GameCube PAD API. */
#include <dolphin/pad.h>

#include "pad_vita.h"
#include "pad_stick.h"
#include "pad_latch.h"
#include "vita_options.h"
#include "vita_paths.h"
#include "vita_safe_replace.h"
#include "vita_read3.h"
#include "vita_log.h"

#include <psp2/ctrl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/touch.h>

#include <stdio.h>
#include <string.h>

#define VITA_PAD_CONFIG_PATH MELEE_HD_CONTROLS
#define VITA_PAD_CONFIG_TEMP_PATH MELEE_HD_ROOT "/control-settings.tmp"
/* The file format, its versions (v1..v5) and migrations: pad_mapping.h melee_vita_pad_config_parse_all (host-tested).
 * Written as exactly MELEE_VITA_PAD_CONFIG_BYTES (magic, version 5, 4 ports x 20 buttons = 88 bytes, packed). */

static volatile int s_initialized;
static bool s_is_pstv;
static bool s_pstv_probed;
static bool s_minivitatv;  /* PS TV mode on a handheld (MiniVitaTV): the built-in pad is PHY on a port 1..4 slot and stays player 1 */
static u8 s_slot[PAD_MAX_CONTROLLERS] = { 1, 2, 3, 4 }; /* PS TV: the SceCtrl port each GameCube port reads */
static bool s_any_paired;  /* PS TV: some slot reported a pad (else port 0, the alias of the first pad, stands in while pads wake up) */
/* Atomic packed snapshot of active SceCtrl slots (bits 0..15), paired flags (bits 16..19), any_paired (bit 20), and handheld mirror port (bits 21..24)
 * for lock-free reads inside melee_vita_pad_latch(). */
static volatile uint32_t s_port_snap = 0x00004321u;
static volatile unsigned s_suspend_epoch; /* bumped by melee_vita_pad_power_suspend (power callback) */
static unsigned s_suspend_seen;
static volatile int s_rearm_sampling;     /* set on match entry: next PADRead re-arms SceCtrl analog sampling */
static bool s_was_intercepted;            /* previous poll saw VITA_CTRL_INTERCEPTED_BIT (re-arm on release) */
static uint8_t s_mapping[PAD_MAX_CONTROLLERS][MELEE_VITA_BUTTON_COUNT]; /* per-port layouts (4 ports x 20 buttons): matches */
static uint8_t s_menu_mapping[MELEE_VITA_BUTTON_COUNT];                 /* handheld outside a match (pad_mapping.h) */
static volatile int s_scene_in_match; /* the game's scene loop running is a match's (gmscene.c -> pc_bootui_scene) */
static volatile int s_menu_overlay;   /* HD Settings is open over a paused match (mnhdset.c) */
static uint32_t s_raw_buttons_port[PAD_MAX_CONTROLLERS];
static uint32_t s_raw_buttons_triggered_port[PAD_MAX_CONTROLLERS];
static SceTouchPanelInfo s_touch_panel;
static SceTouchPanelInfo s_back_panel;
static int s_back_ready;
static MeleeVitaRearFilter s_rear_filter;
static int s_rear_listen_polls;                /* > 0: the Button Layout screen is waiting for a press (the panel is read for it) */
static volatile int s_rear_wanted;             /* atomic mirror of whether rear panel should be sampled by melee_vita_pad_latch() */
static uint32_t s_rear_mask;                   /* bits 0..3: TL, TR, BL, BR filtered rear panel zones */
static bool s_port_paired[PAD_MAX_CONTROLLERS]; /* PS TV / Vita TV: a controller is paired to port slot + 1 */
static u8 s_port_type[PAD_MAX_CONTROLLERS];     /* cached SceCtrlPortInfo controller type per GC port */
static unsigned s_port_poll;
static u8 s_motor_cmd[PAD_MAX_CONTROLLERS];
static u8 s_motor_sent[PAD_MAX_CONTROLLERS];
static unsigned s_motor_tick[PAD_MAX_CONTROLLERS];
static unsigned s_motor_frame[PAD_MAX_CONTROLLERS]; /* frames of the current rumble (DS3 low-strength pulse phase) */
static u8 s_motor_small[PAD_MAX_CONTROLLERS];       /* last levels sent */
static u8 s_motor_large[PAD_MAX_CONTROLLERS];
static uint8_t s_motor_port[PAD_MAX_CONTROLLERS];   /* last SceCtrl port driven by each GC port's rumble */
static uint32_t s_raw_edge_port[PAD_MAX_CONTROLLERS]; /* accumulated rising edges (consumed on read by menu_shoulder_edges) */
static uint64_t s_tap_stamp[PAD_MAX_CONTROLLERS];     /* LatchTaps(count=4) newest SceCtrlData.timeStamp per GC port */
static bool s_sh_prev[PAD_MAX_CONTROLLERS];           /* SHORT_HOP rising-edge state per GC port */
static bool s_fh_prev[PAD_MAX_CONTROLLERS];           /* FULL_HOP rising-edge state per GC port */
static uint8_t s_fh_ticks[PAD_MAX_CONTROLLERS];       /* FULL_HOP remaining hold ticks (9 ticks on rising edge, covers Bowser 8f) */
static uint16_t s_jump_held_ticks[PAD_MAX_CONTROLLERS];   /* shield_jump_grab: consecutive ticks jump (X/Y) held */
static uint16_t s_shield_held_ticks[PAD_MAX_CONTROLLERS]; /* shield_jump_grab: consecutive ticks digital shield (L/R) held */
static uint8_t s_jc_grab_pending[PAD_MAX_CONTROLLERS];    /* shield_jump_grab mode 2 (JC Grab): emit PAD_TRIGGER_Z on next tick */
static MeleeVitaPadLiveState s_live_state[PAD_MAX_CONTROLLERS]; /* live telemetry for HD Settings Visualizer */
static bool s_ext_seen;  /* handheld: an external pad (DS3/DS4 plugin) has reported L2/R2/L3/R3 bits a Vita never sends */
static volatile int s_handheld_ext_pad;        /* handheld: external DS3/DS4 mirrored on P1 (preserve L2/R2 apart from L1/R1) */
static volatile uint8_t s_handheld_ext_port;   /* handheld: SceCtrl port index of P1's mirrored external DS3/DS4 */
static volatile uint8_t s_handheld_ext_type;   /* handheld: SceCtrl controller type of P1's mirrored external pad */
static volatile int s_handheld_port_probed;
static unsigned s_handheld_port_poll;
static volatile uint32_t s_handheld_trig_seen; /* atomic prev LTRIGGER|RTRIGGER state for edge-triggered lazy port probe */
static uint8_t s_hh_port_type[5];              /* cached handheld SceCtrlPortInfo.port[0..4] */
static MeleeVitaPadPlanState s_hh_plan;        /* handheld extra controllers (Auto / Mirror P1 / Own Players) */
static MeleeVitaPadPlanOut s_hh_plan_out;
static int s_menu_nav_polls;                   /* > 0: a stepping menu read input lately (melee_vita_pad_menu_nav) */
static const uint8_t* s_hh_last_map;           /* handheld: the mapping of the previous poll */
static int s_hh_last_in_match;
static uint32_t s_hh_stale_bits;               /* handheld: held buttons ignored until released, their meaning changed under them */
static int s_boot_window; /* PADRead polls left in which a held START+SELECT resets the button layout */
static int s_boot_hold;   /* consecutive polls START+SELECT were held */
static int s_notice;      /* MELEE_VITA_PAD_NOTICE_*: a one-time message for the menu (first launch tip, boot reset) */
static MeleePadLatch s_latch; /* Frame Rate 30: sample taken at the odd refresh (pad_latch.h) */
static int s_touch_ready;
static int s_touch_down;
static int s_touch_triggered;
static int s_touch_age; /* PADReads since then: a finger nobody asked for (in a match) does not wait for the next menu */
static int s_touch_x;
static int s_touch_y;

/* Optional weak hook: pumps hdnet_hub P_CLOSING ad-hoc radio teardown cleanly on the game thread even outside the lobby scene. */
extern void hdnet_hub_background_pump(void) __attribute__((weak));
extern bool pc_net_active(void) __attribute__((weak));
extern bool pc_net_deterministic(void) __attribute__((weak));

static bool pad_net_active(void)
{
    return (pc_net_active != NULL && pc_net_active()) ||
           (pc_net_deterministic != NULL && pc_net_deterministic());
}

#define VITA_CTRL_INTERCEPTED_BIT 0x00010000u
#ifndef SCE_CTRL_MODE_ANALOG
#define SCE_CTRL_MODE_ANALOG 1
#endif

/* Arm SceCtrl analog stick sampling (WIDE with fallback to ANALOG so sticks can never stay stuck in DIGITAL mode). */
static void arm_ctrl_sampling(void)
{
    if (sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE) < 0)
        (void) sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG);
    if (sceCtrlSetSamplingModeExt(SCE_CTRL_MODE_ANALOG_WIDE) < 0)
        (void) sceCtrlSetSamplingModeExt(SCE_CTRL_MODE_ANALOG);
}
#define VITA_CONTROLS_TIP_PATH MELEE_HD_ROOT "/controls-tip.seen"
#define VITA_BOOT_RESET_WINDOW 900 /* polls (~15 s) after the first PADRead */
#define VITA_BOOT_RESET_HOLD 30    /* polls (~0.5 s) START+SELECT must be held */
/* Read with the "2" API a Vita's own L/R are L1/R1; L2/R2 (= LTRIGGER/RTRIGGER) and L3/R3 only come from a plugin DS3/DS4. */
#define VITA_HANDHELD_EXT_BITS (SCE_CTRL_L2 | SCE_CTRL_R2 | SCE_CTRL_L3 | SCE_CTRL_R3)

static u8 ctrl_analog_lt(const SceCtrlData* d)
{
#if defined(__vita__) || defined(_PSP2COMMON_CTRL_H_)
    return d->lt;
#else
    (void) d;
    return 0;
#endif
}

static u8 ctrl_analog_rt(const SceCtrlData* d)
{
#if defined(__vita__) || defined(_PSP2COMMON_CTRL_H_)
    return d->rt;
#else
    (void) d;
    return 0;
#endif
}

static const uint32_t s_physical_buttons[MELEE_VITA_BUTTON_COUNT] = {
    SCE_CTRL_CROSS,    /* 0: CROSS */
    SCE_CTRL_CIRCLE,   /* 1: CIRCLE */
    SCE_CTRL_SQUARE,   /* 2: SQUARE */
    SCE_CTRL_TRIANGLE, /* 3: TRIANGLE */
    SCE_CTRL_L1,       /* 4: L / L1 */
    SCE_CTRL_R1,       /* 5: R / R1 */
    SCE_CTRL_SELECT,   /* 6: SELECT */
    SCE_CTRL_START,    /* 7: START */
    SCE_CTRL_L2,       /* 8: L2 */
    SCE_CTRL_R2,       /* 9: R2 */
    SCE_CTRL_L3,       /* 10: L3 */
    SCE_CTRL_R3,       /* 11: R3 */
    0,                 /* 12: rear touch TL */
    0,                 /* 13: rear touch TR */
    0,                 /* 14: rear touch BL */
    0,                 /* 15: rear touch BR */
    SCE_CTRL_UP,       /* 16: D-Up */
    SCE_CTRL_DOWN,     /* 17: D-Down */
    SCE_CTRL_LEFT,     /* 18: D-Left */
    SCE_CTRL_RIGHT,    /* 19: D-Right */
};

static uint32_t phys_mask(int i)
{
    if (i < 0 || i >= MELEE_VITA_BUTTON_COUNT)
        return 0;
    return s_physical_buttons[i];
}

static const u16 s_action_buttons[MELEE_VITA_ACTION_COUNT] = {
    PAD_BUTTON_A,      /* 0: A */
    PAD_BUTTON_B,      /* 1: B */
    PAD_BUTTON_X,      /* 2: X */
    PAD_BUTTON_Y,      /* 3: Y */
    PAD_TRIGGER_L,     /* 4: L */
    PAD_TRIGGER_R,     /* 5: R */
    PAD_TRIGGER_Z,     /* 6: Z */
    PAD_BUTTON_START,  /* 7: START */
    0,                 /* 8: LIGHT_SHIELD (analog L only) */
    0,                 /* 9: SHORT_HOP (1-tick X pulse) */
    0,                 /* 10: FULL_HOP (9-tick Y pulse) */
    0,                 /* 11: LIGHT_SHIELD_MOD (modifier on L/R) */
    PAD_BUTTON_UP,     /* 12: DPAD_UP / TAUNT */
    PAD_BUTTON_DOWN,   /* 13: DPAD_DOWN */
    PAD_BUTTON_LEFT,   /* 14: DPAD_LEFT */
    PAD_BUTTON_RIGHT,  /* 15: DPAD_RIGHT */
};

static void pad_config_save(void);

/* How long after a stepping menu's last input read the menu stick ramp stays on (PADReads; a slow frame reads several times). */
#define VITA_MENU_NAV_POLLS 8

_Static_assert(SCE_CTRL_L1 != SCE_CTRL_LTRIGGER && SCE_CTRL_R1 != SCE_CTRL_RTRIGGER, "handheld L2/R2 slots need bits apart from L/R");
_Static_assert(PAD_MAX_CONTROLLERS == 4, "s_port_snap packs 4 controller slots");

static void refresh_rear_wanted(void)
{
    bool const w = s_rear_listen_polls > 0 ||
                   s_mapping[0][MELEE_VITA_BUTTON_REAR_TL] != MELEE_VITA_ACTION_UNBOUND ||
                   s_mapping[0][MELEE_VITA_BUTTON_REAR_TR] != MELEE_VITA_ACTION_UNBOUND ||
                   s_mapping[0][MELEE_VITA_BUTTON_REAR_BL] != MELEE_VITA_ACTION_UNBOUND ||
                   s_mapping[0][MELEE_VITA_BUTTON_REAR_BR] != MELEE_VITA_ACTION_UNBOUND;
    __atomic_store_n(&s_rear_wanted, w ? 1 : 0, __ATOMIC_RELEASE);
}

static void publish_port_snap(void)
{
    uint32_t snap = 0u;
    int i;
    if (s_is_pstv) {
        for (i = 0; i < PAD_MAX_CONTROLLERS; ++i) {
            snap |= ((uint32_t) (s_slot[i] & 0xFu)) << (i * 4);
            if (s_port_paired[i])
                snap |= 1u << (16 + i);
        }
        if (s_any_paired)
            snap |= 1u << 20;
    } else {
        /* Handheld: pack P1 (port 0) + any active P2..P4 (src 1..4) + optional mirror port (bits 21..24). */
        snap |= 0u; /* port 0 for P1 */
        snap |= 1u << 16; /* P1 present */
        for (i = 1; i < PAD_MAX_CONTROLLERS; ++i) {
            if (s_hh_plan_out.src[i] >= 1 && s_hh_plan_out.src[i] <= 4) {
                snap |= ((uint32_t) (s_hh_plan_out.src[i] & 0xFu)) << (i * 4);
                snap |= 1u << (16 + i);
            }
        }
        if (s_hh_plan_out.mirror >= 1 && s_hh_plan_out.mirror <= 4)
            snap |= ((uint32_t) (s_hh_plan_out.mirror & 0xFu)) << 21;
    }
    __atomic_store_n(&s_port_snap, snap, __ATOMIC_RELEASE);
}

/* One file (the live one or its .bak): *result = MELEE_VITA_PAD_CONFIG_* from melee_vita_pad_config_parse_all. */
static int pad_config_load_file(const char* path, uint8_t out[PAD_MAX_CONTROLLERS][MELEE_VITA_BUTTON_COUNT], int* result)
{
    uint8_t data[MELEE_VITA_PAD_CONFIG_BYTES + 1];
    long long size = 0;
    const int r = melee_read3(path, data, sizeof(data), &size);
    *result = MELEE_VITA_PAD_CONFIG_BAD;
    if (r == MELEE_READ_OK)
        *result = melee_vita_pad_config_parse_all(data, size < (long long) sizeof(data) ? (size_t) size : sizeof(data), s_is_pstv, out);
    return r;
}
static int s_pad_unread;   /* the card did not give the layout: it is not written over in this run */

static void pad_config_upgraded(int result)
{
    if (result == MELEE_VITA_PAD_CONFIG_NEW_DEFAULT) {
        melee_vita_log_boot("[PAD] control settings: the old default layout moved to the new default (Brawler); the old one is the Classic preset");
        if (s_notice == MELEE_VITA_PAD_NOTICE_NONE)
            s_notice = MELEE_VITA_PAD_NOTICE_NEW_DEFAULT;
    } else if (result == MELEE_VITA_PAD_CONFIG_UPGRADED) {
        melee_vita_log_boot("[PAD] control settings: your own layout kept (file format updated to v5)");
    }
    if (result != MELEE_VITA_PAD_CONFIG_CURRENT)
        pad_config_save();
}

static void pad_defaults_all_ports(void)
{
    int p;
    for (p = 0; p < PAD_MAX_CONTROLLERS; ++p)
        melee_vita_pad_mapping_defaults_for_device(s_mapping[p], s_is_pstv);
    refresh_rear_wanted();
}

static void pad_config_load(void)
{
    uint8_t mappings[PAD_MAX_CONTROLLERS][MELEE_VITA_BUTTON_COUNT];
    char bak[256];
    int result;

    pad_defaults_all_ports();
    melee_vita_pad_mapping_menu_handheld(s_menu_mapping);
    snprintf(bak, sizeof(bak), "%s.bak", VITA_PAD_CONFIG_PATH);
    {
        int step = 0, asks = 0;
        for (;;) {
            const int r = pad_config_load_file(VITA_PAD_CONFIG_PATH, mappings, &result);
            int r2 = MELEE_READ_OK;
            if (r != MELEE_READ_CANNOT && result != MELEE_VITA_PAD_CONFIG_BAD) {
                memcpy(s_mapping, mappings, sizeof(s_mapping));
                refresh_rear_wanted();
                pad_config_upgraded(result);
                return;
            }
            if (r == MELEE_READ_ABSENT) {   /* a replace that was cut off: the complete .tmp is the newest layout */
                char tmp[256];
                int tmp_result;
                snprintf(tmp, sizeof(tmp), "%s.tmp", VITA_PAD_CONFIG_PATH);
                r2 = pad_config_load_file(tmp, mappings, &tmp_result);
                if (r2 == MELEE_READ_OK && tmp_result != MELEE_VITA_PAD_CONFIG_BAD) {
                    (void) melee_safe_rename(tmp, VITA_PAD_CONFIG_PATH);
                    memcpy(s_mapping, mappings, sizeof(s_mapping));
                    refresh_rear_wanted();
                    pad_config_upgraded(tmp_result);
                    return;
                }
            }
            if (r != MELEE_READ_CANNOT && r2 != MELEE_READ_CANNOT) {
                r2 = pad_config_load_file(bak, mappings, &result);
                if (r2 != MELEE_READ_CANNOT) break;
            }
            if (melee_read3_wait(&step)) continue;
            melee_vita_log_info("[PAD] control settings cannot be read; left as they are");
            if (melee_read3_ask(BUI_ERR_SAVE_READ, VITA_PAD_CONFIG_PATH, &asks)) { step = 0; continue; }
            s_pad_unread = 1;
            return;
        }
    }
    if (result != MELEE_VITA_PAD_CONFIG_BAD) {
        int asks = 0;
        (void) melee_read3_ask(BUI_ERR_SAVE_OLDER, VITA_PAD_CONFIG_PATH, &asks);
        memcpy(s_mapping, mappings, sizeof(s_mapping));
        refresh_rear_wanted();
        melee_vita_log_info("[PAD] restored control settings from .bak");
        if (result == MELEE_VITA_PAD_CONFIG_CURRENT)
            pad_config_save();
        else
            pad_config_upgraded(result);
        return;
    }
    if (melee_safe_exists(VITA_PAD_CONFIG_PATH)) {
        melee_vita_log_info(
            "[PAD] ignored malformed control settings; using defaults");
    } else if (!melee_safe_exists(VITA_CONTROLS_TIP_PATH)) {
        s_notice = MELEE_VITA_PAD_NOTICE_FIRST_LAUNCH; /* no layout saved and the tip never shown: a first start */
    }
}

static void pad_config_save(void)
{
    uint8_t data[MELEE_VITA_PAD_CONFIG_BYTES];
    uint32_t const magic = MELEE_VITA_PAD_CONFIG_MAGIC, version = MELEE_VITA_PAD_CONFIG_VERSION;
    memcpy(data, &magic, 4);
    memcpy(data + 4, &version, 4);
    memcpy(data + 8, s_mapping, sizeof(s_mapping));
    if (s_pad_unread) return;
    if (!melee_safe_write_file(VITA_PAD_CONFIG_PATH, data, sizeof(data))) {
        melee_vita_log_info("[PAD] failed to persist control settings");
    }
}

static MeleePadStickCfg stick_cfg(void)
{
    const MeleeOptions* o = melee_options_get();
    MeleePadStickCfg c;
    c.map = o->stick_map;
    c.deadzone = o->stick_deadzone;
    c.reach = o->stick_reach;
    c.notch = o->stick_notch;
    c.gate = o->stick_gate;
    c.curve = o->stick_curve;
    c.diag_notch = o->stick_diag_notch;
    return c;
}

static MeleePadStickCfg cstick_cfg(const MeleePadStickCfg* main_cfg)
{
    const MeleeOptions* o = melee_options_get();
    MeleePadStickCfg c = *main_cfg;
    c.deadzone = o->cstick_deadzone != 0 ? o->cstick_deadzone : main_cfg->deadzone;
    c.reach = o->cstick_reach != 0 ? o->cstick_reach : main_cfg->reach;
    c.gate = 0;       /* C-stick always uses round gate so diagonal smash flicks reach full 80 radius */
    c.curve = 0;      /* C-stick flicks stay linear */
    c.diag_notch = 0; /* Shield-drop / wavedash notches are main-stick only */
    return c;
}

/* One stick: raw Vita bytes (0..255, y down) -> GameCube s8 pair.  stick_map 0 is the old raw +-127 passthrough. */
static MeleePadSnap s_snap[PAD_MAX_CONTROLLERS][2]; /* [port][0 main, 1 C] */

static void map_stick(const MeleePadStickCfg* c, u8 rx, u8 ry, int range, bool menu_curve, s8* ox, s8* oy, MeleePadSnap* snap)
{
    int x = (int) rx - 128;
    int y = 128 - (int) ry;
    if (x < -127) x = -127;
    if (y > 127) y = 127;
    if (c->map == 0) {
        *ox = (s8) x;
        *oy = (s8) y;
    } else {
        int mx, my;
        if (menu_curve)
            melee_pad_stick_map_menu(c, x, y, range, &mx, &my);
        else
            melee_pad_stick_map(c, x, y, range, &mx, &my);
        if (snap != NULL)
            melee_pad_snap_filter(snap, melee_options_get()->stick_snapback, range, mx, my, &mx, &my);
        *ox = (s8) mx;
        *oy = (s8) my;
    }
}

/* 4-zone rear touch panel (MELEE_VITA_BUTTON_REAR_TL..REAR_BR).  Panel is not read unless a quadrant is bound or "press to bind" listens. */
static uint32_t read_rear_mask(void)
{
    SceTouchData touch;
    int const width = s_back_panel.maxDispX - s_back_panel.minDispX;
    int const height = s_back_panel.maxDispY - s_back_panel.minDispY;
    uint32_t mask = 0;
    int n;
    memset(&touch, 0, sizeof(touch));
    if (sceTouchPeek(SCE_TOUCH_PORT_BACK, &touch, 1) >= 1) {
        for (n = 0; n < (int) touch.reportNum && n < 8; ++n)
            mask |= melee_vita_rear_quadrant((int) touch.report[n].x - s_back_panel.minDispX,
                                             (int) touch.report[n].y - s_back_panel.minDispY, width, height);
    }
    return mask;
}

static void update_rear(bool use_latched, uint32_t latched_raw)
{
    bool const wanted = s_rear_listen_polls > 0 ||
                        s_mapping[0][MELEE_VITA_BUTTON_REAR_TL] != MELEE_VITA_ACTION_UNBOUND ||
                        s_mapping[0][MELEE_VITA_BUTTON_REAR_TR] != MELEE_VITA_ACTION_UNBOUND ||
                        s_mapping[0][MELEE_VITA_BUTTON_REAR_BL] != MELEE_VITA_ACTION_UNBOUND ||
                        s_mapping[0][MELEE_VITA_BUTTON_REAR_BR] != MELEE_VITA_ACTION_UNBOUND;
    if (s_rear_listen_polls > 0)
        --s_rear_listen_polls;
    refresh_rear_wanted();
    if (!s_back_ready || !wanted) {
        s_rear_filter.live = false;
        s_rear_mask = 0;
        return;
    }
    s_rear_mask = melee_vita_rear_filter_ex(
        &s_rear_filter, use_latched ? latched_raw : read_rear_mask(), (int) melee_options_get()->rear_debounce);
}

static void update_touch(bool use_latched_rear, uint32_t latched_rear)
{
    SceTouchData buf[8], touch;
    static uint64_t last_stamp;
    int down, n, k;

    /* A PS TV has no touchscreen or rear touch panel (both stay not ready); a handheld in PS TV mode (MiniVitaTV) keeps them. */
    if (!s_touch_ready && !s_back_ready)
        return;
    update_rear(use_latched_rear, latched_rear);
    if (!s_touch_ready)
        return;
    /* The last few samples: at Frame Rate 30 a quick tap can come and go between two reads. */
    memset(buf, 0, sizeof(buf));
    n = sceTouchPeek(SCE_TOUCH_PORT_FRONT, buf, 8);
    if (n < 1) {
        s_touch_down = 0;
        return;
    }
    if (n > 8) n = 8;
    touch = buf[0];
    for (k = 1; k < n; ++k)
        if (buf[k].timeStamp > touch.timeStamp) touch = buf[k];
    if (touch.reportNum == 0 && !s_touch_down && last_stamp != 0) {
        uint64_t const newest = touch.timeStamp;
        for (k = 0; k < n; ++k)
            if (buf[k].reportNum > 0 && buf[k].timeStamp > last_stamp) touch = buf[k];
        last_stamp = newest;
    } else {
        last_stamp = touch.timeStamp;
    }
    down = touch.reportNum > 0;
    if (s_touch_triggered && ++s_touch_age > 12)
        s_touch_triggered = 0;
    if (down && !s_touch_down) {
        int const width =
            s_touch_panel.maxDispX - s_touch_panel.minDispX;
        int const height =
            s_touch_panel.maxDispY - s_touch_panel.minDispY;
        if (width > 0 && height > 0) {
            s_touch_x =
                ((int) touch.report[0].x - s_touch_panel.minDispX) * 960 /
                width;
            s_touch_y =
                ((int) touch.report[0].y - s_touch_panel.minDispY) * 544 /
                height;
            if (s_touch_x < 0)
                s_touch_x = 0;
            if (s_touch_x > 959)
                s_touch_x = 959;
            if (s_touch_y < 0)
                s_touch_y = 0;
            if (s_touch_y > 543)
                s_touch_y = 543;
            s_touch_triggered = 1;
            s_touch_age = 0;
        }
    }
    s_touch_down = down;
}

bool melee_vita_is_pstv(void)
{
    if (!s_pstv_probed) {
        s_is_pstv = sceKernelIsPSVitaTV() > 0;
        s_pstv_probed = true;
    }
    return s_is_pstv;
}

/* Real external controller check: excludes unpaired, built-in physical (PHY), and virtual (VIRT) ports. */
static inline bool is_real_ext_ctrl(uint8_t t)
{
    return t != SCE_CTRL_TYPE_UNPAIRED &&
           t != SCE_CTRL_TYPE_PHY &&
           t != SCE_CTRL_TYPE_VIRT;
}

static inline bool ctrl_type_can_rumble(uint8_t t)
{
    return t == SCE_CTRL_TYPE_DS3 || t == SCE_CTRL_TYPE_DS4;
}

static bool handheld_refresh_ext_pad(void)
{
    SceCtrlPortInfo info;
    int i;
    int ext = 0;
    uint8_t ext_port = 0u;
    uint8_t ext_type = SCE_CTRL_TYPE_UNPAIRED;
    memset(&info, 0, sizeof(info));
    if (sceCtrlGetControllerPortInfo(&info) >= 0) {
        memcpy(s_hh_port_type, info.port, sizeof(s_hh_port_type));
        if (is_real_ext_ctrl(info.port[0])) {
            ext = 1;
            ext_port = 0u;
            ext_type = info.port[0];
        }
        for (i = 1; i <= PAD_MAX_CONTROLLERS; ++i) {
            if (is_real_ext_ctrl(info.port[i])) {
                ext = 1;
                if (!ctrl_type_can_rumble(ext_type) || ctrl_type_can_rumble(info.port[i])) {
                    ext_port = (uint8_t) i;
                    ext_type = info.port[i];
                }
                if (ctrl_type_can_rumble(info.port[i])) {
                    break;
                }
            }
        }
    }
    __atomic_store_n(&s_handheld_ext_port, ext_port, __ATOMIC_RELEASE);
    __atomic_store_n(&s_handheld_ext_type, ext_type, __ATOMIC_RELEASE);
    __atomic_store_n(&s_handheld_ext_pad, ext, __ATOMIC_RELEASE);
    __atomic_store_n(&s_handheld_port_probed, 1, __ATOMIC_RELEASE);
    return ext != 0;
}

static void reset_port_runtime_state(int port)
{
    if (port < 0 || port >= PAD_MAX_CONTROLLERS)
        return;
    s_raw_buttons_port[port] = 0;
    s_raw_buttons_triggered_port[port] = 0;
    s_raw_edge_port[port] = 0;
    s_tap_stamp[port] = 0;
    s_sh_prev[port] = false;
    s_fh_prev[port] = false;
    s_fh_ticks[port] = 0;
    s_jump_held_ticks[port] = 0;
    s_shield_held_ticks[port] = 0;
    s_jc_grab_pending[port] = 0;
    memset(&s_snap[port], 0, sizeof(s_snap[port]));
    memset(&s_live_state[port], 0, sizeof(s_live_state[port]));
}

BOOL PADInit(void)
{
    if (!__atomic_load_n(&s_initialized, __ATOMIC_ACQUIRE)) {
        bool real_tv;
        int i;
        s_is_pstv = sceKernelIsPSVitaTV() > 0;
        s_pstv_probed = true;
        /* MiniVitaTV puts a handheld in PS TV mode: still a Vita by model, with its touch panels. */
        real_tv = s_is_pstv && sceKernelGetModelForCDialog() == SCE_KERNEL_MODEL_VITATV;
        s_minivitatv = s_is_pstv && !real_tv;
        if (s_minivitatv)
            melee_vita_log_info("[PAD] PS TV mode on a handheld (MiniVitaTV): the built-in pad stays player 1");
        arm_ctrl_sampling();
        s_was_intercepted = false;
        __atomic_store_n(&s_rearm_sampling, 0, __ATOMIC_RELEASE);
        melee_vita_pad_plan_reset(&s_hh_plan);
        memset(&s_hh_plan_out, 0, sizeof(s_hh_plan_out));
        s_hh_plan_out.src[0] = 0;
        for (i = 1; i < PAD_MAX_CONTROLLERS; ++i)
            s_hh_plan_out.src[i] = -1;
        s_hh_plan_out.mirror = -1;
        for (i = 0; i < PAD_MAX_CONTROLLERS; ++i)
            reset_port_runtime_state(i);
        if (!s_is_pstv)
            (void) handheld_refresh_ext_pad();
        s_touch_ready =
            !real_tv &&
            sceTouchSetSamplingState(
                SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START) >= 0 &&
            sceTouchGetPanelInfo(
                SCE_TOUCH_PORT_FRONT, &s_touch_panel) >= 0;
        /* The rear panel exists on the Vita 1000/2000 only (a PS TV has none; the calls then fail and rear touch stays off). */
        s_back_ready =
            !real_tv &&
            sceTouchSetSamplingState(
                SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START) >= 0 &&
            sceTouchGetPanelInfo(
                SCE_TOUCH_PORT_BACK, &s_back_panel) >= 0;
        pad_config_load();
        {
            int const preset = melee_vita_pad_preset_match(s_mapping[0], s_is_pstv);
            melee_vita_log_boot("[PAD] button layout: %s (%s)", preset >= 0 ? melee_vita_pad_preset_name(s_is_pstv, preset) : "CUSTOM",
                                s_is_pstv ? "PS TV" : "handheld; menus: Cross confirms, Circle backs out");
        }
        s_boot_window = VITA_BOOT_RESET_WINDOW;
        publish_port_snap();
        __atomic_store_n(&s_initialized, 1, __ATOMIC_RELEASE);
    }
    return TRUE;
}

/* Drive rumble for one GC port onto a target SceCtrl port (if rumble-capable). */
static void drive_port_rumble(int gc_port, int target_ctrl_port, uint8_t target_type, unsigned strength)
{
    SceCtrlActuator act;
    bool const can_rumble = target_ctrl_port >= 0 && ctrl_type_can_rumble(target_type);
    bool const want = s_motor_cmd[gc_port] == PAD_MOTOR_RUMBLE && strength != 0u && can_rumble;   /* (2 is "stop hard", what the game sends while idle) */
    memset(&act, 0, sizeof(act));
    if (want) {
        u8 small_motor, large_motor;
        melee_vita_pad_rumble_level(strength, target_type == SCE_CTRL_TYPE_DS3, s_motor_frame[gc_port]++, &small_motor, &large_motor);
        if (s_motor_sent[gc_port] && s_motor_port[gc_port] == (uint8_t) target_ctrl_port &&
            small_motor == s_motor_small[gc_port] && large_motor == s_motor_large[gc_port] &&
            ++s_motor_tick[gc_port] < 20u)
            return;
        if (s_motor_sent[gc_port] && s_motor_port[gc_port] != (uint8_t) target_ctrl_port)
            sceCtrlSetActuator(s_motor_port[gc_port], &act);
        act.small = small_motor;
        act.large = large_motor;
        s_motor_small[gc_port] = small_motor;
        s_motor_large[gc_port] = large_motor;
        s_motor_sent[gc_port] = 1u;
        s_motor_port[gc_port] = (uint8_t) target_ctrl_port;
        s_motor_tick[gc_port] = 0u;
        sceCtrlSetActuator(target_ctrl_port, &act);
    } else {
        s_motor_frame[gc_port] = 0u;
        if (s_motor_sent[gc_port]) {
            s_motor_sent[gc_port] = 0u;
            s_motor_small[gc_port] = s_motor_large[gc_port] = 0u;
            sceCtrlSetActuator(s_motor_port[gc_port], &act);
        }
    }
}

/* Rumble (DS3 / DS4 only: a Vita handheld built-in PHY controller has no motor, including under MiniVitaTV).
 * Works on PS TV (ports 1..4) and on handheld for P1's mirrored DS3/DS4 AND any P2..P4 DS3/DS4 via ds34vita! */
static void apply_rumble(void)
{
    const unsigned strength = melee_options_get()->rumble;
    int i;
    if (s_is_pstv) {
        for (i = 0; i < PAD_MAX_CONTROLLERS; ++i) {
            int const tp = s_port_paired[i] ? (int) s_slot[i] : -1;
            drive_port_rumble(i, tp, s_port_paired[i] ? s_port_type[i] : SCE_CTRL_TYPE_UNPAIRED, strength);
        }
        return;
    }
    /* Handheld P1: mirrored external DS3/DS4 (or direct ext on port 0). */
    {
        int tp = -1;
        uint8_t tt = SCE_CTRL_TYPE_UNPAIRED;
        if (s_hh_plan_out.mirror >= 1 && s_hh_plan_out.mirror <= 4) {
            tp = s_hh_plan_out.mirror;
            tt = s_hh_port_type[tp];
        } else if (is_real_ext_ctrl(s_hh_port_type[0])) {
            tp = 0;
            tt = s_hh_port_type[0];
        }
        drive_port_rumble(0, tp, tt, strength);
    }
    /* Handheld P2..P4: independent Bluetooth DS3/DS4 controllers! */
    for (i = 1; i < PAD_MAX_CONTROLLERS; ++i) {
        int const tp = (s_hh_plan_out.src[i] >= 1 && s_hh_plan_out.src[i] <= 4) ? (int) s_hh_plan_out.src[i] : -1;
        uint8_t const tt = tp >= 1 ? s_hh_port_type[tp] : SCE_CTRL_TYPE_UNPAIRED;
        drive_port_rumble(i, tp, tt, strength);
    }
}

/* Stop every DS3/DS4 motor now (game thread: HD Settings, exit). */
void melee_vita_pad_stop_all_rumble(void)
{
    int i;
    for (i = 0; i < PAD_MAX_CONTROLLERS; ++i) {
        if (s_motor_sent[i]) {
            SceCtrlActuator act;
            memset(&act, 0, sizeof(act));
            sceCtrlSetActuator(s_motor_port[i], &act);
        }
        s_motor_sent[i] = 0u;
        s_motor_small[i] = s_motor_large[i] = 0u;
        s_motor_frame[i] = 0u;
    }
}

/* Power suspend (Strikers 2.2 D22-12): a DS3/DS4 otherwise keeps buzzing through sleep.  Safe inside the power callback. */
void melee_vita_pad_power_suspend(void)
{
    int p;
    SceCtrlActuator act;
    memset(&act, 0, sizeof(act));
    if (s_is_pstv) {
        for (p = 1; p <= PAD_MAX_CONTROLLERS; ++p)
            sceCtrlSetActuator(p, &act);
    } else {
        for (p = 1; p <= PAD_MAX_CONTROLLERS; ++p) {
            if (ctrl_type_can_rumble(s_hh_port_type[p]))
                sceCtrlSetActuator(p, &act);
        }
        if (__atomic_load_n(&s_handheld_ext_pad, __ATOMIC_ACQUIRE) != 0 &&
            ctrl_type_can_rumble(__atomic_load_n(&s_handheld_ext_type, __ATOMIC_ACQUIRE))) {
            sceCtrlSetActuator(__atomic_load_n(&s_handheld_ext_port, __ATOMIC_ACQUIRE), &act);
        }
    }
    __atomic_fetch_add(&s_suspend_epoch, 1u, __ATOMIC_RELEASE);
}

void PADControlMotor(u32 channel, u32 command)
{
    if (channel < PAD_MAX_CONTROLLERS)
        s_motor_cmd[channel] = (u8) command;
}

static bool physical_pressed(int i, const SceCtrlData* vita)
{
    uint32_t const physical_button = phys_mask(i);
    if (i >= MELEE_VITA_BUTTON_REAR_TL && i <= MELEE_VITA_BUTTON_REAR_BR)
        return (s_rear_mask & (1u << (i - MELEE_VITA_BUTTON_REAR_TL))) != 0u;
    return physical_button != 0u && (vita->buttons & physical_button) != 0u;
}

/* Hold START+SELECT while the game starts: resets all 4 ports' button layouts back to this device's defaults. */
static void boot_reset_check(void)
{
    uint32_t const both = SCE_CTRL_START | SCE_CTRL_SELECT;
    bool held = false;
    int i;
    if (s_boot_window <= 0)
        return;
    --s_boot_window;
    for (i = 0; i < PAD_MAX_CONTROLLERS; ++i)
        if ((s_raw_buttons_port[i] & both) == both)
            held = true;
    if (!held) {
        s_boot_hold = 0;
        return;
    }
    if (++s_boot_hold < VITA_BOOT_RESET_HOLD)
        return;
    s_boot_window = 0;
    pad_defaults_all_ports();
    pad_config_save();
    s_notice = MELEE_VITA_PAD_NOTICE_BOOT_RESET;
    melee_vita_log_info("[PAD] START+SELECT held at start: button layout reset to the %s defaults", s_is_pstv ? "PS TV" : "handheld");
}

/* GC status for one controller from a Vita/PS TV controller sample. */
static void fill_status(PADStatus* status, const SceCtrlData* vita, bool player1, int port, const uint8_t* map, bool ext_pad, bool menu_layout)
{
    const MeleeOptions* o = melee_options_get();
    const MeleePadStickCfg cfg = stick_cfg();
    const MeleePadStickCfg c_cfg = cstick_cfg(&cfg);
    /* The short ramp is only for menus that step through rows (melee_vita_pad_menu_nav). */
    bool const menu_stick = player1 && s_menu_nav_polls > 0 && melee_vita_pad_menu_layout_active() && !s_scene_in_match && !pad_net_active();
    /* Remappable D-pad applies in matches; outside a match (or in HD Settings overlay) D-pad stays GC D-pad for safe navigation. */
    bool const dpad_custom = s_scene_in_match && !s_menu_overlay && !menu_layout;
    u8 const ls_val = melee_pad_light_shield_value(o->lightshield);
    int i;
    bool light_shield = false;
    bool ls_mod_held = false;
    bool sh_down = false;
    bool fh_down = false;

    status->err = PAD_ERR_NONE;
    map_stick(&cfg, vita->lx, vita->ly, MELEE_PAD_STICK_MAIN_RANGE, menu_stick, &status->stickX, &status->stickY, &s_snap[port][0]);
    map_stick(&c_cfg, vita->rx, vita->ry, MELEE_PAD_STICK_C_RANGE, false, &status->substickX, &status->substickY, &s_snap[port][1]);

    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i) {
        u16 action_button;
        uint8_t action;
        /* Rear touch panel belongs strictly to player 1's handheld (never skip D-pad slots 16..19!). */
        if (!player1 && i >= MELEE_VITA_BUTTON_REAR_TL && i <= MELEE_VITA_BUTTON_REAR_BR)
            continue;
        /* Menus / pause overlay: D-pad always navigates as GC D-pad. */
        if (!dpad_custom && i >= MELEE_VITA_BUTTON_D_UP && i <= MELEE_VITA_BUTTON_D_RIGHT) {
            if (physical_pressed(i, vita))
                status->button |= s_action_buttons[MELEE_VITA_ACTION_DPAD_UP + (i - MELEE_VITA_BUTTON_D_UP)];
            continue;
        }
        action = map[i];
        if (action >= MELEE_VITA_ACTION_COUNT)
            continue;

        /* DS3/DS4 analog L2/R2 triggers (PS TV, or external DS3/DS4 on handheld): configurable trigger_mode + trigger_hard_press. */
        if (ext_pad && (i == MELEE_VITA_BUTTON_L2 || i == MELEE_VITA_BUTTON_R2)) {
            u8 const raw_trig = (i == MELEE_VITA_BUTTON_L2) ? ctrl_analog_lt(vita) : ctrl_analog_rt(vita);
            bool const digital_bit = physical_pressed(i, vita);
            if (action == MELEE_VITA_ACTION_L || action == MELEE_VITA_ACTION_R) {
                u8* const trig_dst = (action == MELEE_VITA_ACTION_L) ? &status->triggerLeft : &status->triggerRight;
                u16 const trig_bit = (action == MELEE_VITA_ACTION_L) ? PAD_TRIGGER_L : PAD_TRIGGER_R;
                bool trig_dig = false;
                u8 trig_ana = 0u;
                melee_pad_eval_trigger(raw_trig, digital_bit, (int) o->trigger_mode, (int) o->trigger_hard_press, ls_val, &trig_dig, &trig_ana);
                if (trig_dig)
                    status->button |= trig_bit;
                if (*trig_dst < trig_ana)
                    *trig_dst = trig_ana;
                continue;
            }
            if (action == MELEE_VITA_ACTION_LIGHT_SHIELD) {
                if (raw_trig > MELEE_VITA_TRIG_DEADZONE || (raw_trig == 0u && digital_bit))
                    light_shield = true;
                continue;
            }
            if (raw_trig > 0u ? (raw_trig < MELEE_VITA_TRIG_DIGITAL_ACT) : !digital_bit)
                continue;
        } else {
            if (!physical_pressed(i, vita))
                continue;
            if (action == MELEE_VITA_ACTION_LIGHT_SHIELD) {
                light_shield = true;
                continue;
            }
        }

        if (action == MELEE_VITA_ACTION_SHORT_HOP) {
            sh_down = true;
            continue;
        }
        if (action == MELEE_VITA_ACTION_FULL_HOP) {
            fh_down = true;
            continue;
        }
        if (action == MELEE_VITA_ACTION_LIGHT_SHIELD_MOD) {
            ls_mod_held = true;
            continue;
        }

        action_button = s_action_buttons[action];
        status->button |= action_button;
        if (action_button == PAD_BUTTON_A)
            status->analogA = 255;
        if (action_button == PAD_BUTTON_B)
            status->analogB = 255;
        if (action_button == PAD_TRIGGER_L)
            status->triggerLeft = 255;
        if (action_button == PAD_TRIGGER_R)
            status->triggerRight = 255;
    }

    /* SHORT_HOP: emits X for exactly 1 sim tick on rising edge, then releases even while held. */
    if (sh_down && !s_sh_prev[port])
        status->button |= PAD_BUTTON_X;
    s_sh_prev[port] = sh_down;

    /* FULL_HOP: holds Y for 9 sim ticks on rising edge (covers Bowser 8f jumpsquat; stays held if physically held past 9 ticks). */
    if (fh_down && !s_fh_prev[port])
        s_fh_ticks[port] = 9u;
    s_fh_prev[port] = fh_down;
    if (s_fh_ticks[port] > 0u) {
        status->button |= PAD_BUTTON_Y;
        --s_fh_ticks[port];
    } else if (fh_down) {
        status->button |= PAD_BUTTON_Y;
    }

    /* LIGHT_SHIELD_MOD: when held alongside L or R, converts hard shield into analog Light Shield (no digital click). */
    if (ls_mod_held &&
        ((status->button & (PAD_TRIGGER_L | PAD_TRIGGER_R)) != 0u || status->triggerLeft > 0u || status->triggerRight > 0u))
    {
        status->button &= (u16) ~(PAD_TRIGGER_L | PAD_TRIGGER_R);
        status->triggerRight = 0u;
        status->triggerLeft = ls_val;
    }

    /* Standalone LIGHT_SHIELD binding: analog L without digital click. */
    if (light_shield) {
        if (status->triggerLeft < ls_val)
            status->triggerLeft = ls_val;
    }

    /* Shield + Jump -> Grab / JC Grab chord (in-match only, pure PADStatus, 100% online-safe):
     *   - Never interferes with Wavedashing (Jump held >= 2 ticks before Shield rises -> normal shield/airdodge)
     *   - Never interferes with Jump OOS (Shield held >= 2 ticks before Jump rises -> normal OOS jump)
     *   - Triggers only on tight 0..1 frame chord (same-frame rise, or 1-frame stagger). */
    if (dpad_custom && o->shield_jump_grab != 0u) {
        bool const raw_jump = (status->button & (PAD_BUTTON_X | PAD_BUTTON_Y)) != 0u;
        bool const raw_shield = (status->button & (PAD_TRIGGER_L | PAD_TRIGGER_R)) != 0u;
        bool const jump_rise = raw_jump && s_jump_held_ticks[port] == 0u;
        bool const shield_rise = raw_shield && s_shield_held_ticks[port] == 0u;
        if (s_jc_grab_pending[port] != 0u) {
            s_jc_grab_pending[port] = 0u;
            status->button &= (u16) ~(PAD_BUTTON_X | PAD_BUTTON_Y | PAD_TRIGGER_L | PAD_TRIGGER_R);
            status->triggerLeft = 0u;
            status->triggerRight = 0u;
            status->button |= PAD_TRIGGER_Z;
        } else if (jump_rise && shield_rise) {
            if (o->shield_jump_grab == 2u) {
                /* JC Grab: emit Jump (X) without shield on tick T, then Z on tick T+1 (1-frame JC grab). */
                status->button &= (u16) ~(PAD_TRIGGER_L | PAD_TRIGGER_R);
                status->triggerLeft = 0u;
                status->triggerRight = 0u;
                status->button |= PAD_BUTTON_X;
                s_jc_grab_pending[port] = 1u;
            } else {
                /* Grab: emit Z cleanly on tick T. */
                status->button &= (u16) ~(PAD_BUTTON_X | PAD_BUTTON_Y | PAD_TRIGGER_L | PAD_TRIGGER_R);
                status->triggerLeft = 0u;
                status->triggerRight = 0u;
                status->button |= PAD_TRIGGER_Z;
            }
        } else if ((shield_rise && s_jump_held_ticks[port] == 1u) ||
                   (jump_rise && s_shield_held_ticks[port] == 1u)) {
            /* 1-frame stagger chord (frame-1 JC grab or tight shield->jump chord): emit Z cleanly. */
            status->button &= (u16) ~(PAD_BUTTON_X | PAD_BUTTON_Y | PAD_TRIGGER_L | PAD_TRIGGER_R);
            status->triggerLeft = 0u;
            status->triggerRight = 0u;
            status->button |= PAD_TRIGGER_Z;
        }
        if (raw_jump) {
            if (s_jump_held_ticks[port] < 0xFFFFu) ++s_jump_held_ticks[port];
        } else {
            s_jump_held_ticks[port] = 0u;
        }
        if (raw_shield) {
            if (s_shield_held_ticks[port] < 0xFFFFu) ++s_shield_held_ticks[port];
        } else {
            s_shield_held_ticks[port] = 0u;
        }
    } else {
        s_jump_held_ticks[port] = 0u;
        s_shield_held_ticks[port] = 0u;
        s_jc_grab_pending[port] = 0u;
    }

    /* Populate live telemetry for HD Settings Stick & Trigger Visualizer. */
    {
        MeleeVitaPadLiveState* ls = &s_live_state[port];
        int rx = (int) vita->lx - 128, ry = 128 - (int) vita->ly;
        int rcx = (int) vita->rx - 128, rcy = 128 - (int) vita->ry;
        if (rx < -127) rx = -127;
        if (ry > 127) ry = 127;
        if (rcx < -127) rcx = -127;
        if (rcy > 127) rcy = 127;
        ls->raw_x = (int8_t) rx;
        ls->raw_y = (int8_t) ry;
        ls->raw_cx = (int8_t) rcx;
        ls->raw_cy = (int8_t) rcy;
        if (menu_stick) {
            s8 mx = 0, my = 0;
            map_stick(&cfg, vita->lx, vita->ly, MELEE_PAD_STICK_MAIN_RANGE, false, &mx, &my, NULL);
            ls->mapped_x = mx;
            ls->mapped_y = my;
        } else {
            ls->mapped_x = status->stickX;
            ls->mapped_y = status->stickY;
        }
        ls->mapped_cx = status->substickX;
        ls->mapped_cy = status->substickY;
        ls->raw_lt = ctrl_analog_lt(vita);
        ls->raw_rt = ctrl_analog_rt(vita);
        ls->analog_l = status->triggerLeft;
        ls->analog_r = status->triggerRight;
        ls->digital_l = (status->button & PAD_TRIGGER_L) != 0u ? 1u : 0u;
        ls->digital_r = (status->button & PAD_TRIGGER_R) != 0u ? 1u : 0u;
        /* Handheld menu overlay unbinds L2/R2 in s_menu_mapping; still show live analog L2/R2 response in Visualizer. */
        if (ext_pad && menu_layout && (ls->raw_lt > 0u || ls->raw_rt > 0u)) {
            bool dl = false, dr = false;
            u8 al = 0u, ar = 0u;
            melee_pad_eval_trigger(ls->raw_lt, (vita->buttons & SCE_CTRL_L2) != 0u, (int) o->trigger_mode, (int) o->trigger_hard_press, ls_val, &dl, &al);
            melee_pad_eval_trigger(ls->raw_rt, (vita->buttons & SCE_CTRL_R2) != 0u, (int) o->trigger_mode, (int) o->trigger_hard_press, ls_val, &dr, &ar);
            if (al > ls->analog_l) ls->analog_l = al;
            if (ar > ls->analog_r) ls->analog_r = ar;
            if (dl) ls->digital_l = 1u;
            if (dr) ls->digital_r = 1u;
        }
        ls->ext_pad = ext_pad ? 1u : 0u;
        ls->connected = 1u;
        ls->rear_mask = player1 ? s_rear_mask : 0u;
    }
}

/* Handheld: drop buttons whose meaning changed across a menu <-> match transition until released. */
static void drop_stale_buttons(SceCtrlData* vita, const uint8_t* map)
{
    int const in_match = s_scene_in_match;
    if (s_hh_last_map != NULL && map != s_hh_last_map && !(map == s_mapping[0] && !s_hh_last_in_match)) {
        uint32_t const changed = melee_vita_pad_mapping_changed(s_hh_last_map, map);
        int i;
        for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i)
            if ((changed & (1u << i)) != 0u)
                s_hh_stale_bits |= vita->buttons & phys_mask(i);
    }
    s_hh_last_map = map;
    s_hh_last_in_match = in_match;
    s_hh_stale_bits &= vita->buttons;
    vita->buttons &= ~s_hh_stale_bits;
}

/* PS TV / Vita TV: refresh which port slots (1..4) have paired controllers. */
static void refresh_paired_ports(bool force)
{
    SceCtrlPortInfo info;
    u8 slot[PAD_MAX_CONTROLLERS] = { 1, 2, 3, 4 };
    int i;
    if (!s_is_pstv)
        return;
    if (!force && (s_port_poll++ % 6u) != 0u)
        return;
    memset(&info, 0, sizeof(info));
    if (sceCtrlGetControllerPortInfo(&info) < 0)
        return;
    if (s_minivitatv && info.port[0] == SCE_CTRL_TYPE_VIRT) {
        for (i = 2; i <= PAD_MAX_CONTROLLERS; ++i) {
            if (info.port[i] == SCE_CTRL_TYPE_PHY && info.port[1] != SCE_CTRL_TYPE_PHY) {
                slot[0] = (u8) i;
                slot[i - 1] = 1;
                break;
            }
        }
    }
    s_any_paired = false;
    for (i = 0; i < PAD_MAX_CONTROLLERS; ++i) {
        if (slot[i] != s_slot[i]) {
            if (s_motor_sent[i]) {
                SceCtrlActuator act;
                memset(&act, 0, sizeof(act));
                sceCtrlSetActuator(s_motor_port[i], &act);
                s_motor_sent[i] = 0u;
            }
            reset_port_runtime_state(i);
            s_slot[i] = slot[i];
        }
        s_port_type[i] = info.port[slot[i]];
        s_port_paired[i] = info.port[slot[i]] != SCE_CTRL_TYPE_UNPAIRED;
        if (s_port_paired[i])
            s_any_paired = true;
    }
    publish_port_snap();
}

/* After a power suspend: forget cached motors/tap history, re-arm sampling and touch, re-read ports. */
static void resume_refresh(void)
{
    int i;
    s_suspend_seen = __atomic_load_n(&s_suspend_epoch, __ATOMIC_ACQUIRE);
    for (i = 0; i < PAD_MAX_CONTROLLERS; ++i) {
        s_motor_sent[i] = 0u;
        s_motor_small[i] = s_motor_large[i] = 0u;
        s_motor_frame[i] = 0u;
        reset_port_runtime_state(i);
    }
    arm_ctrl_sampling();
    s_was_intercepted = false;
    __atomic_store_n(&s_rearm_sampling, 0, __ATOMIC_RELEASE);
    if (!s_is_pstv)
        (void) handheld_refresh_ext_pad();
    if (s_touch_ready)
        sceTouchSetSamplingState(SCE_TOUCH_PORT_FRONT, SCE_TOUCH_SAMPLING_STATE_START);
    if (s_back_ready) {
        sceTouchSetSamplingState(SCE_TOUCH_PORT_BACK, SCE_TOUCH_SAMPLING_STATE_START);
        s_rear_filter.live = false;
    }
    refresh_paired_ports(true);
}

/* Multi-sample peek (up to 4 SceCtrlData samples) with Strikers-style LatchTaps(count=4).
 * When `handheld_p0` is true, normalizes Vita shoulders when no external pad is mirrored on P1 and falls back to Positive if Ext2 fails. */
static int read_port_multi(int ctrl_port, bool handheld_p0, bool has_ext_pad, uint64_t* last_stamp, SceCtrlData* out)
{
    SceCtrlData pads[MELEE_PAD_TAP_SAMPLES];
    uint32_t btns[MELEE_PAD_TAP_SAMPLES];
    uint64_t stamps[MELEE_PAD_TAP_SAMPLES];
    int got, n, k, newest = 0;
    bool used_fallback = false;
    uint32_t raw_before = 0u;

    memset(pads, 0, sizeof(pads));
    memset(out, 0, sizeof(*out));
    got = sceCtrlPeekBufferPositiveExt2(ctrl_port, pads, MELEE_PAD_TAP_SAMPLES);
    if (got <= 0) {
        memset(pads, 0, sizeof(pads));
        got = sceCtrlPeekBufferPositiveExt2(ctrl_port, pads, 1);
    }
    if (got <= 0 && handheld_p0) {
        used_fallback = true;
        memset(pads, 0, sizeof(pads));
        got = sceCtrlPeekBufferPositive(ctrl_port, pads, MELEE_PAD_TAP_SAMPLES);
        if (got <= 0) {
            memset(pads, 0, sizeof(pads));
            got = sceCtrlPeekBufferPositive(ctrl_port, pads, 1);
        }
    }
    if (got <= 0) {
        if (last_stamp != NULL) *last_stamp = 0u;
        return 0;
    }
    n = got > MELEE_PAD_TAP_SAMPLES ? MELEE_PAD_TAP_SAMPLES : got;
    if (handheld_p0 && !used_fallback) {
        /* Lazy port probe when LTRIGGER|RTRIGGER rises on handheld port 0. */
        int newest_raw = 0;
        for (k = 1; k < n; ++k)
            if (pads[k].timeStamp > pads[newest_raw].timeStamp) newest_raw = k;
        {
            uint32_t const trig_bits = pads[newest_raw].buttons & (uint32_t) (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER);
            uint32_t const prev_trig = __atomic_exchange_n(&s_handheld_trig_seen, trig_bits, __ATOMIC_RELAXED);
            if (!__atomic_load_n(&s_handheld_port_probed, __ATOMIC_ACQUIRE) || (trig_bits & ~prev_trig) != 0u) {
                (void) handheld_refresh_ext_pad();
                has_ext_pad = (s_hh_plan_out.mirror >= 1) || is_real_ext_ctrl(s_hh_port_type[0]);
            }
        }
    }
    for (k = 0; k < n; ++k) {
        uint32_t b = pads[k].buttons;
        if ((b & VITA_CTRL_INTERCEPTED_BIT) != 0u) {
            btns[k] = 0u;
        } else if (handheld_p0) {
            btns[k] = melee_pad_handheld_normalize_shoulders(
                b, (!used_fallback && has_ext_pad) ? 1 : 0,
                SCE_CTRL_LTRIGGER, SCE_CTRL_RTRIGGER, SCE_CTRL_L1, SCE_CTRL_R1);
        } else {
            btns[k] = b;
        }
        stamps[k] = pads[k].timeStamp;
    }
    {
        uint32_t const merged = melee_pad_latch_taps(btns, stamps, n, last_stamp, MELEE_PAD_TAP_MAX_GAP_US, &newest);
        raw_before = pads[newest].buttons;
        *out = pads[newest];
        if ((pads[newest].buttons & VITA_CTRL_INTERCEPTED_BIT) == 0u)
            out->buttons = merged;
    }
#ifndef MELEE_VITA_RELEASE
    if (handheld_p0) {
        static volatile int s_hh_sh_logged;
        uint32_t const sh_bits = raw_before & (uint32_t) (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_L1 | SCE_CTRL_R1);
        if (sh_bits != 0u && __atomic_exchange_n(&s_hh_sh_logged, 1, __ATOMIC_RELAXED) == 0) {
            melee_vita_log_info("[PAD] handheld first shoulder bits: api=%s raw=0x%08x norm=0x%08x ext_pad=%d",
                                used_fallback ? "Positive(fallback)" : "PositiveExt2",
                                raw_before, out->buttons, has_ext_pad ? 1 : 0);
        }
    }
#else
    (void) raw_before;
#endif
    return n;
}

/* Single-sample handheld read for the odd-vblank latch thread (lock-free, does not mutate s_tap_stamp). */
static int read_handheld_single(SceCtrlData* vita, bool has_ext_pad)
{
    int read;
    memset(vita, 0, sizeof(*vita));
    read = sceCtrlPeekBufferPositiveExt2(0, vita, 1);
    if (read <= 0) {
        memset(vita, 0, sizeof(*vita));
        read = sceCtrlPeekBufferPositive(0, vita, 1);
        if (read >= 1) {
            vita->buttons = melee_pad_handheld_normalize_shoulders(
                vita->buttons, 0, SCE_CTRL_LTRIGGER, SCE_CTRL_RTRIGGER, SCE_CTRL_L1, SCE_CTRL_R1);
        }
    } else {
        vita->buttons = melee_pad_handheld_normalize_shoulders(
            vita->buttons, has_ext_pad ? 1 : 0, SCE_CTRL_LTRIGGER, SCE_CTRL_RTRIGGER, SCE_CTRL_L1, SCE_CTRL_R1);
    }
    return read;
}

extern void mnTouch_Pads(PADStatus* st); /* src/melee/mn/mntouch.c: what a tap in a menu presses */
#ifndef MELEE_VITA_RELEASE
extern void melee_pad_script(PADStatus* st);
extern int melee_pad_script_touch(int* x, int* y);
#endif

static void latch_to_ctrl(const MeleePadLatchPort* lp, SceCtrlData* d)
{
    memset(d, 0, sizeof(*d));
    d->timeStamp = lp->timestamp;
    d->buttons = lp->buttons;
    d->lx = lp->lx; d->ly = lp->ly; d->rx = lp->rx; d->ry = lp->ry;
#if defined(__vita__) || defined(_PSP2COMMON_CTRL_H_)
    d->lt = lp->lt; d->rt = lp->rt;
#endif
}

static bool neutralize_intercepted(SceCtrlData* s)
{
    if ((s->buttons & VITA_CTRL_INTERCEPTED_BIT) != 0u) {
        s->buttons = 0;
        s->lx = s->ly = s->rx = s->ry = 128;
#if defined(__vita__) || defined(_PSP2COMMON_CTRL_H_)
        s->lt = s->rt = 0;
#endif
        return true;
    }
    return false;
}

u32 PADRead(PADStatus* status)
{
    MeleePadLatch latch;
    int latch_got;
    int i;
    bool any_intercepted = false;
    if (!__atomic_load_n(&s_initialized, __ATOMIC_ACQUIRE)) PADInit();
    memset(status, 0, sizeof(*status) * PAD_MAX_CONTROLLERS);
    for (i = 0; i < PAD_MAX_CONTROLLERS; ++i)
        status[i].err = PAD_ERR_NO_CONTROLLER;
    if (s_suspend_seen != __atomic_load_n(&s_suspend_epoch, __ATOMIC_ACQUIRE))
        resume_refresh();
    else {
        int rearm = __atomic_load_n(&s_rearm_sampling, __ATOMIC_ACQUIRE);
        if (rearm > 0) {
            __atomic_compare_exchange_n(&s_rearm_sampling, &rearm, rearm - 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
            arm_ctrl_sampling();
        }
    }

    /* Frame Rate 30: first read of a delivery serves the sample latched at the odd refresh (pad_latch.h, including rear touch). */
    latch_got = melee_pad_latch_take(&s_latch, sceKernelGetProcessTimeWide(), &latch);
    update_touch(latch_got && latch.rear_present, latch.rear_mask);

    if (s_is_pstv) {
        /* Couch play: ports 1..4 (DS3 / DS4) drive GameCube ports 0..3 with per-port layouts and LatchTaps(count=4). */
        refresh_paired_ports(false);
        for (i = 0; i < PAD_MAX_CONTROLLERS; ++i) {
            SceCtrlData sample;
            bool const alias0 = i == 0 && !s_any_paired;
            if (!s_port_paired[i] && !alias0) {
                reset_port_runtime_state(i);
                status[i].err = PAD_ERR_NO_CONTROLLER;
                continue;
            }
            memset(&sample, 0, sizeof(sample));
            if (latch_got && latch.port[i].present) {
                latch_to_ctrl(&latch.port[i], &sample);
                if (latch.port[i].timestamp != 0u)
                    s_tap_stamp[i] = latch.port[i].timestamp;
            } else if (read_port_multi(alias0 ? 0 : s_slot[i], false, true, &s_tap_stamp[i], &sample) < 1) {
                if (!alias0)
                    refresh_paired_ports(true);
                reset_port_runtime_state(i);
                status[i].err = PAD_ERR_NO_CONTROLLER;
                continue;
            }
            if (neutralize_intercepted(&sample))
                any_intercepted = true;
            {
                uint32_t const rising = melee_pad_edge_accumulate(&s_raw_edge_port[i], &s_raw_buttons_port[i], sample.buttons);
                s_raw_buttons_triggered_port[i] |= rising;
            }
            fill_status(&status[i], &sample, i == 0, i, s_mapping[i], true, false);
        }
    } else {
        /* Handheld Vita + optional Bluetooth DS3/DS4 controllers (extra_pads: Auto / Mirror P1 / Own Players). */
        uint8_t ext_paired[5] = { 0, 0, 0, 0, 0 };
        uint32_t hh_btns[5] = { 0, 0, 0, 0, 0 };
        SceCtrlData ext_samples[5];
        uint8_t ext_read_ok[5] = { 0, 0, 0, 0, 0 };
        bool any_ext_ports = false;
        SceCtrlData vita;
        int read;

        if ((s_handheld_port_poll++ % 60u) == 0u)
            (void) handheld_refresh_ext_pad();

        for (i = 1; i <= PAD_MAX_CONTROLLERS; ++i) {
            if (is_real_ext_ctrl(s_hh_port_type[i])) {
                ext_paired[i] = 1;
                any_ext_ports = true;
            }
        }

        /* Read Player 1 (built-in port 0; if a mirror BT pad is active, shoulder normalization keeps L2/R2 distinct). */
        {
            bool const p1_has_ext = (s_hh_plan_out.mirror >= 1) || is_real_ext_ctrl(s_hh_port_type[0]);
            if (latch_got && latch.port[0].present) {
                latch_to_ctrl(&latch.port[0], &vita);
                if (latch.port[0].timestamp != 0u)
                    s_tap_stamp[0] = latch.port[0].timestamp;
                read = 1;
            } else {
                read = read_port_multi(0, true, p1_has_ext, &s_tap_stamp[0], &vita);
            }
        }

        if (read >= 1) {
            if (neutralize_intercepted(&vita))
                any_intercepted = true;
            hh_btns[0] = vita.buttons;
        }

        /* If any external BT pads are paired on ports 1..4, sample them and step the multi-pad planner. */
        if (any_ext_ports) {
            MeleeVitaPadPlanOut prev_plan = s_hh_plan_out;
            memset(ext_samples, 0, sizeof(ext_samples));
            for (i = 1; i <= PAD_MAX_CONTROLLERS; ++i) {
                if (!ext_paired[i]) continue;
                /* Check if this SceCtrl port is assigned to a P2..P4 channel with a latch or tap history. */
                int ch, owner = -1;
                for (ch = 1; ch < PAD_MAX_CONTROLLERS; ++ch) {
                    if (prev_plan.src[ch] == i) { owner = ch; break; }
                }
                if (owner >= 1 && latch_got && latch.port[owner].present) {
                    latch_to_ctrl(&latch.port[owner], &ext_samples[i]);
                    if (latch.port[owner].timestamp != 0u)
                        s_tap_stamp[owner] = latch.port[owner].timestamp;
                    ext_read_ok[i] = 1;
                } else {
                    uint64_t* stamp_ptr = (owner >= 1) ? &s_tap_stamp[owner] : NULL;
                    if (read_port_multi(i, false, true, stamp_ptr, &ext_samples[i]) >= 1)
                        ext_read_ok[i] = 1;
                }
                if (ext_read_ok[i]) {
                    if (neutralize_intercepted(&ext_samples[i]))
                        any_intercepted = true;
                    hh_btns[i] = ext_samples[i].buttons;
                }
            }
            melee_vita_pad_plan_step_handheld(
                &s_hh_plan, (int) melee_options_get()->extra_pads, ext_paired, hh_btns, &s_hh_plan_out);
            /* Update P1 mirror external-pad state for rumble, shoulder normalization & telemetry. */
            if (s_hh_plan_out.mirror >= 1 && s_hh_plan_out.mirror <= 4) {
                int const mp = s_hh_plan_out.mirror;
                __atomic_store_n(&s_handheld_ext_port, (uint8_t) mp, __ATOMIC_RELEASE);
                __atomic_store_n(&s_handheld_ext_type, s_hh_port_type[mp], __ATOMIC_RELEASE);
                __atomic_store_n(&s_handheld_ext_pad, 1, __ATOMIC_RELEASE);
                if (read >= 1 && ext_read_ok[mp]) {
                    /* Merge mirrored DS3/DS4 L2/R2/L3/R3 and analog lt/rt onto P1 if port 0 didn't already carry them. */
                    vita.buttons |= (ext_samples[mp].buttons & VITA_HANDHELD_EXT_BITS);
#if defined(__vita__) || defined(_PSP2COMMON_CTRL_H_)
                    if (vita.lt < ext_samples[mp].lt) vita.lt = ext_samples[mp].lt;
                    if (vita.rt < ext_samples[mp].rt) vita.rt = ext_samples[mp].rt;
#endif
                }
            } else {
                int const p0_ext = is_real_ext_ctrl(s_hh_port_type[0]) ? 1 : 0;
                __atomic_store_n(&s_handheld_ext_port, 0u, __ATOMIC_RELEASE);
                __atomic_store_n(&s_handheld_ext_type, p0_ext ? s_hh_port_type[0] : (uint8_t) SCE_CTRL_TYPE_UNPAIRED, __ATOMIC_RELEASE);
                __atomic_store_n(&s_handheld_ext_pad, p0_ext, __ATOMIC_RELEASE);
            }
            /* If any P2..P4 slot changed its assigned SceCtrl port, reset that GC port's state. */
            for (i = 1; i < PAD_MAX_CONTROLLERS; ++i) {
                if (s_hh_plan_out.src[i] != prev_plan.src[i])
                    reset_port_runtime_state(i);
            }
            publish_port_snap();
        } else {
            bool changed = (s_hh_plan_out.mirror != -1);
            for (i = 1; i < PAD_MAX_CONTROLLERS; ++i)
                if (s_hh_plan_out.src[i] != -1) changed = true;
            if (!is_real_ext_ctrl(s_hh_port_type[0]))
                s_ext_seen = false; /* handheld BT pad disconnected: return to handheld presets cleanly */
            if (changed) {
                melee_vita_pad_plan_step_handheld(
                    &s_hh_plan, (int) melee_options_get()->extra_pads, ext_paired, hh_btns, &s_hh_plan_out);
                publish_port_snap();
            }
        }

        /* Fill Player 1 (GC port 0). */
        if (read < 1) {
            reset_port_runtime_state(0);
            status[0].err = PAD_ERR_NOT_READY;
        } else {
            bool const p1_ext = (s_hh_plan_out.mirror >= 1) || is_real_ext_ctrl(s_hh_port_type[0]);
            bool const menu_active = melee_vita_pad_menu_layout_active() != 0;
            const uint8_t* const map = menu_active ? s_menu_mapping : s_mapping[0];
            if ((vita.buttons & VITA_HANDHELD_EXT_BITS) != 0u && !s_ext_seen) {
                s_ext_seen = true;
                melee_vita_log_info("[PAD] external pad buttons seen (L2/R2/L3/R3 can be bound)");
            }
            {
                uint32_t const rising = melee_pad_edge_accumulate(&s_raw_edge_port[0], &s_raw_buttons_port[0], vita.buttons);
                s_raw_buttons_triggered_port[0] |= rising;
            }
            drop_stale_buttons(&vita, map);
            fill_status(&status[0], &vita, true, 0, map, p1_ext, menu_active);
        }

        /* Fill Players 2..4 (GC ports 1..3) when extra Bluetooth pads are routed as their own players! */
        for (i = 1; i < PAD_MAX_CONTROLLERS; ++i) {
            int const sp = s_hh_plan_out.src[i];
            if (sp >= 1 && sp <= 4 && ext_read_ok[sp]) {
                uint32_t const rising = melee_pad_edge_accumulate(&s_raw_edge_port[i], &s_raw_buttons_port[i], ext_samples[sp].buttons);
                s_raw_buttons_triggered_port[i] |= rising;
                fill_status(&status[i], &ext_samples[sp], false, i, s_mapping[i], true, false);
            } else {
                reset_port_runtime_state(i);
                status[i].err = PAD_ERR_NO_CONTROLLER;
            }
        }
    }
#ifndef MELEE_VITA_RELEASE
    {
        int x, y;
        melee_pad_script(&status[0]); /* pad_script.c: presses from config.txt */
        if (melee_pad_script_touch(&x, &y)) { s_touch_x = x; s_touch_y = y; s_touch_triggered = 1; s_touch_age = 0; }
    }
#endif
    /* If a system overlay / PS-button / Common Dialog just released input control, re-arm SceCtrl analog sampling immediately. */
    if (s_was_intercepted && !any_intercepted)
        arm_ctrl_sampling();
    s_was_intercepted = any_intercepted;
    if (s_scene_in_match && !s_menu_overlay) {
        /* Never allow Touch in Menus to touch or overwrite stick/D-pad/buttons during a match;
         * pass a disconnected stub so mnTouch_Pads immediately clears any pending menu walk/drive state. */
        PADStatus no_touch;
        memset(&no_touch, 0, sizeof(no_touch));
        no_touch.err = PAD_ERR_NO_CONTROLLER;
        mnTouch_Pads(&no_touch);
    } else {
        mnTouch_Pads(&status[0]);
    }
    if (s_menu_nav_polls > 0)
        --s_menu_nav_polls;
    boot_reset_check();
    apply_rumble();
    if (hdnet_hub_background_pump != NULL)
        hdnet_hub_background_pump();
    return 0;
}

/* Frame Rate 30 (pace.c, once per odd refresh; safe from any thread: only syscalls + atomic snapshot + try-lock).
 * Samples all active controllers AND the 4-zone rear touch panel (when bound/listening) so 30 Hz gets true 60 Hz rear touch debounce! */
void melee_vita_pad_latch(void)
{
    MeleePadLatchPort ports[MELEE_PAD_LATCH_PORTS];
    SceCtrlData d;
    int i;
    int rear_present = 0;
    uint32_t rear_mask = 0u;
    uint32_t const snap = __atomic_load_n(&s_port_snap, __ATOMIC_ACQUIRE);

    memset(ports, 0, sizeof(ports));
    if (!__atomic_load_n(&s_initialized, __ATOMIC_ACQUIRE))
        return;

    if (s_is_pstv) {
        bool const any_paired = (snap & (1u << 20)) != 0u;
        for (i = 0; i < PAD_MAX_CONTROLLERS; ++i) {
            bool const paired = (snap & (1u << (16 + i))) != 0u;
            u8 const slot = (u8) ((snap >> (i * 4)) & 0xFu);
            bool const alias0 = i == 0 && !any_paired;
            if (!paired && !alias0)
                continue;
            memset(&d, 0, sizeof(d));
            if (sceCtrlPeekBufferPositiveExt2(alias0 ? 0 : slot, &d, 1) < 1)
                continue;
            ports[i].present = 1;
            ports[i].timestamp = d.timeStamp;
            ports[i].buttons = d.buttons;
            ports[i].lx = d.lx; ports[i].ly = d.ly; ports[i].rx = d.rx; ports[i].ry = d.ry;
#if defined(__vita__) || defined(_PSP2COMMON_CTRL_H_)
            ports[i].lt = d.lt; ports[i].rt = d.rt;
#endif
        }
    } else {
        u8 const mirror = (u8) ((snap >> 21) & 0xFu);
        bool const p1_ext = mirror >= 1u || __atomic_load_n(&s_handheld_ext_pad, __ATOMIC_ACQUIRE) != 0;
        if (read_handheld_single(&d, p1_ext) >= 1) {
            ports[0].present = 1;
            ports[0].timestamp = d.timeStamp;
            ports[0].buttons = d.buttons;
            ports[0].lx = d.lx; ports[0].ly = d.ly; ports[0].rx = d.rx; ports[0].ry = d.ry;
#if defined(__vita__) || defined(_PSP2COMMON_CTRL_H_)
            ports[0].lt = d.lt; ports[0].rt = d.rt;
#endif
            if (mirror >= 1u && mirror <= 4u) {
                SceCtrlData md;
                memset(&md, 0, sizeof(md));
                if (sceCtrlPeekBufferPositiveExt2(mirror, &md, 1) >= 1 && (md.buttons & VITA_CTRL_INTERCEPTED_BIT) == 0u) {
                    ports[0].buttons |= (md.buttons & VITA_HANDHELD_EXT_BITS);
#if defined(__vita__) || defined(_PSP2COMMON_CTRL_H_)
                    if (ports[0].lt < md.lt) ports[0].lt = md.lt;
                    if (ports[0].rt < md.rt) ports[0].rt = md.rt;
#endif
                }
            }
        }
        for (i = 1; i < PAD_MAX_CONTROLLERS; ++i) {
            bool const paired = (snap & (1u << (16 + i))) != 0u;
            u8 const slot = (u8) ((snap >> (i * 4)) & 0xFu);
            if (!paired || slot < 1u || slot > 4u)
                continue;
            memset(&d, 0, sizeof(d));
            if (sceCtrlPeekBufferPositiveExt2(slot, &d, 1) < 1)
                continue;
            ports[i].present = 1;
            ports[i].timestamp = d.timeStamp;
            ports[i].buttons = d.buttons;
            ports[i].lx = d.lx; ports[i].ly = d.ly; ports[i].rx = d.rx; ports[i].ry = d.ry;
#if defined(__vita__) || defined(_PSP2COMMON_CTRL_H_)
            ports[i].lt = d.lt; ports[i].rt = d.rt;
#endif
        }
    }

    if (s_back_ready && __atomic_load_n(&s_rear_wanted, __ATOMIC_ACQUIRE) != 0) {
        rear_present = 1;
        rear_mask = read_rear_mask();
    }
    (void) melee_pad_latch_store(&s_latch, sceKernelGetProcessTimeWide(), ports, rear_present, rear_mask);
}

uint32_t melee_vita_pad_peek_raw_buttons_triggered_port(int port)
{
    if (port >= 0 && port < PAD_MAX_CONTROLLERS)
        return s_raw_buttons_triggered_port[port];
    return s_raw_buttons_triggered_port[0] | s_raw_buttons_triggered_port[1] |
           s_raw_buttons_triggered_port[2] | s_raw_buttons_triggered_port[3];
}

uint32_t melee_vita_pad_raw_buttons_triggered_port(int port)
{
    if (port >= 0 && port < PAD_MAX_CONTROLLERS) {
        uint32_t const buttons = s_raw_buttons_triggered_port[port];
        s_raw_buttons_triggered_port[port] = 0;
        return buttons;
    }
    {
        uint32_t buttons = 0;
        int i;
        for (i = 0; i < PAD_MAX_CONTROLLERS; ++i) {
            buttons |= s_raw_buttons_triggered_port[i];
            s_raw_buttons_triggered_port[i] = 0;
        }
        return buttons;
    }
}

uint32_t melee_vita_pad_raw_buttons_held_port(int port)
{
    if (port >= 0 && port < PAD_MAX_CONTROLLERS)
        return s_raw_buttons_port[port];
    return s_raw_buttons_port[0] | s_raw_buttons_port[1] |
           s_raw_buttons_port[2] | s_raw_buttons_port[3];
}

uint32_t melee_vita_pad_raw_buttons_triggered(void)
{
    return melee_vita_pad_raw_buttons_triggered_port(0);
}

uint32_t melee_vita_pad_raw_buttons_held(void)
{
    return s_raw_buttons_port[0];
}

uint32_t melee_vita_pad_button_mask(int physical_button)
{
    (void) melee_vita_is_pstv();
    return phys_mask(physical_button);
}

/* Menus on PS TV: L1 / R1 went down at the latest poll (bit 0 / bit 1), for tab switching (mnmain.c mn_80229624). */
uint32_t melee_vita_pad_menu_shoulder_edges(int port)
{
    uint32_t const sh_mask = (uint32_t) (SCE_CTRL_L1 | SCE_CTRL_R1);
    uint32_t out = 0;
    int i, p_lo, p_hi;
    if (!s_is_pstv)
        return 0;
    if (port >= 0 && port < PAD_MAX_CONTROLLERS) {
        p_lo = port;
        p_hi = port + 1;
    } else {
        p_lo = 0;
        p_hi = PAD_MAX_CONTROLLERS;
    }
    for (i = p_lo; i < p_hi; ++i) {
        uint32_t const edge = melee_pad_edge_consume(&s_raw_edge_port[i], sh_mask);
        if ((edge & SCE_CTRL_L1) != 0u && s_mapping[i][MELEE_VITA_BUTTON_L] != MELEE_VITA_ACTION_L &&
            s_mapping[i][MELEE_VITA_BUTTON_L] != MELEE_VITA_ACTION_R)
            out |= 1u;
        if ((edge & SCE_CTRL_R1) != 0u && s_mapping[i][MELEE_VITA_BUTTON_R] != MELEE_VITA_ACTION_L &&
            s_mapping[i][MELEE_VITA_BUTTON_R] != MELEE_VITA_ACTION_R)
            out |= 2u;
    }
    return out;
}

bool melee_vita_pad_ext_buttons_seen(void)
{
    return s_is_pstv || s_ext_seen;
}

bool melee_vita_pad_touch_triggered(int* x, int* y)
{
    if (!melee_vita_touch_menus()) s_touch_triggered = 0;
    if (!s_touch_triggered || x == NULL || y == NULL)
        return false;
    *x = s_touch_x;
    *y = s_touch_y;
    s_touch_triggered = 0;
    return true;
}

int melee_vita_pad_get_mapping_port(int port, int physical_button)
{
    if (port < 0 || port >= PAD_MAX_CONTROLLERS || physical_button < 0 || physical_button >= MELEE_VITA_BUTTON_COUNT)
        return -1;
    return s_mapping[port][physical_button];
}

int melee_vita_pad_get_mapping(int physical_button)
{
    return melee_vita_pad_get_mapping_port(0, physical_button);
}

int melee_vita_pad_get_physical_button_for_action_port(int port, int action)
{
    int physical_button;
    if (port < 0 || port >= PAD_MAX_CONTROLLERS || action < 0 || action >= MELEE_VITA_ACTION_COUNT)
        return -1;
    for (physical_button = 0; physical_button < MELEE_VITA_BUTTON_COUNT; ++physical_button) {
        if (s_mapping[port][physical_button] == action)
            return physical_button;
    }
    return -1;
}

int melee_vita_pad_get_physical_button_for_action(int action)
{
    return melee_vita_pad_get_physical_button_for_action_port(0, action);
}

void melee_vita_pad_scene(int in_match)
{
    static bool s_scene_seen;
    int const was = s_scene_in_match;
    int i;
    s_scene_in_match = in_match ? 1 : 0;
    s_menu_overlay = 0;
    memset(s_raw_edge_port, 0, sizeof(s_raw_edge_port));
    for (i = 0; i < PAD_MAX_CONTROLLERS; ++i) {
        s_sh_prev[i] = false;
        s_fh_prev[i] = false;
        s_fh_ticks[i] = 0;
        s_jump_held_ticks[i] = 0;
        s_shield_held_ticks[i] = 0;
        s_jc_grab_pending[i] = 0;
    }
    /* Re-arm SceCtrl analog sampling on first scene entry (menus OR match) AND on any scene transition (first-run hardening). */
    if (!s_scene_seen || was != s_scene_in_match) {
        s_scene_seen = true;
        if (s_scene_in_match)
            s_hh_stale_bits = 0;
        __atomic_store_n(&s_rearm_sampling, 1, __ATOMIC_RELEASE);
        if (was != s_scene_in_match && !s_is_pstv)
            melee_vita_log_info("[PAD] %s: %s", in_match ? "match" : "menus", in_match ? "the player's layout" : "menu buttons (Cross = A, Circle = B)");
    }
}

void melee_vita_pad_rearm_sampling(void)
{
    /* Re-arm across the next 3 polls so analog sticks recover even if VitaOS finishes dialog input teardown 1-2 frames after Term(). */
    __atomic_store_n(&s_rearm_sampling, 3, __ATOMIC_RELEASE);
}

void melee_vita_pad_menu_overlay(int on)
{
    int const next = on ? 1 : 0;
    if (next != s_menu_overlay) {
        int i;
        memset(s_raw_edge_port, 0, sizeof(s_raw_edge_port));
        for (i = 0; i < PAD_MAX_CONTROLLERS; ++i) {
            s_sh_prev[i] = false;
            s_fh_prev[i] = false;
            s_fh_ticks[i] = 0;
        }
        if (!s_is_pstv)
            melee_vita_log_info("[PAD] pause menu overlay %s", next ? "opened: menu buttons" : "closed: the player's layout");
    }
    s_menu_overlay = next;
}

void melee_vita_pad_menu_nav(void)
{
    s_menu_nav_polls = VITA_MENU_NAV_POLLS;
}

int melee_vita_pad_menu_layout_active(void)
{
    return !melee_vita_is_pstv() && (!s_scene_in_match || s_menu_overlay);
}

int melee_vita_pad_get_active_physical_button_for_action(int action)
{
    int physical_button;
    const uint8_t* map;
    if (action < 0 || action >= MELEE_VITA_ACTION_COUNT)
        return -1;
    if (!melee_vita_pad_menu_layout_active())
        return melee_vita_pad_get_physical_button_for_action(action);
    if (s_menu_mapping[MELEE_VITA_BUTTON_START] != MELEE_VITA_ACTION_START)
        melee_vita_pad_mapping_menu_handheld(s_menu_mapping); /* before PADInit */
    map = s_menu_mapping;
    for (physical_button = 0; physical_button < MELEE_VITA_BUTTON_COUNT; ++physical_button)
        if (map[physical_button] == action)
            return physical_button;
    return -1;
}

int melee_vita_pad_physical_button_from_raw(uint32_t raw_buttons)
{
    int physical_button;
    for (physical_button = 0; physical_button < MELEE_VITA_BUTTON_COUNT; ++physical_button) {
        uint32_t const mask = phys_mask(physical_button);
        if (mask != 0u && (raw_buttons & mask) != 0u)
            return physical_button;
    }
    return -1;
}

bool melee_vita_pad_set_mapping_port(int port, int physical_button, int action)
{
    if (port < 0 || port >= PAD_MAX_CONTROLLERS)
        return false;
    if (!melee_vita_pad_mapping_assign(s_mapping[port], physical_button, action))
        return false;
    if (port == 0) refresh_rear_wanted();
    pad_config_save();
    return true;
}

bool melee_vita_pad_set_mapping(int physical_button, int action)
{
    return melee_vita_pad_set_mapping_port(0, physical_button, action);
}

bool melee_vita_pad_bind_mapping_port(int port, int physical_button, int action)
{
    if (port < 0 || port >= PAD_MAX_CONTROLLERS)
        return false;
    if (!melee_vita_pad_mapping_bind(s_mapping[port], physical_button, action))
        return false;
    if (port == 0) refresh_rear_wanted();
    pad_config_save();
    return true;
}

bool melee_vita_pad_bind_mapping(int physical_button, int action)
{
    return melee_vita_pad_bind_mapping_port(0, physical_button, action);
}

void melee_vita_pad_reset_mapping_port(int port)
{
    if (port < 0 || port >= PAD_MAX_CONTROLLERS)
        return;
    melee_vita_pad_mapping_defaults_for_device(s_mapping[port], s_is_pstv);
    if (port == 0) refresh_rear_wanted();
    pad_config_save();
}

void melee_vita_pad_reset_mapping(void)
{
    melee_vita_pad_reset_mapping_port(0);
}

bool melee_vita_pad_set_all_mapping_port(int port, const uint8_t mapping[MELEE_VITA_BUTTON_COUNT])
{
    if (port < 0 || port >= PAD_MAX_CONTROLLERS || mapping == NULL || !melee_vita_pad_mapping_valid(mapping))
        return false;
    memcpy(s_mapping[port], mapping, sizeof(s_mapping[port]));
    if (port == 0) refresh_rear_wanted();
    pad_config_save();
    return true;
}

bool melee_vita_pad_set_all_mapping(const uint8_t mapping[MELEE_VITA_BUTTON_COUNT])
{
    return melee_vita_pad_set_all_mapping_port(0, mapping);
}

int melee_vita_pad_take_notice(void)
{
    int const n = s_notice;
    s_notice = MELEE_VITA_PAD_NOTICE_NONE;
    if (n == MELEE_VITA_PAD_NOTICE_FIRST_LAUNCH) {
        static const char seen = '1';
        if (!melee_safe_write_file(VITA_CONTROLS_TIP_PATH, &seen, 1))
            melee_vita_log_info("[PAD] could not mark the controls tip as seen");
    }
    return n;
}

BOOL PADReset(u32 mask) { (void) mask; return TRUE; }
BOOL PADRecalibrate(u32 mask) { (void) mask; return TRUE; }
void PADClamp(PADStatus* status) { (void) status; }
void PADClampCircle(PADStatus* status) { (void) status; }
void PADSetSpec(u32 spec) { (void) spec; }
void PADSetAnalogMode(u32 mode) { (void) mode; }
void PADSetSamplingRate(u32 milliseconds) { (void) milliseconds; }

void PADControlAllMotors(const u32* commands)
{
    int i;
    if (commands == NULL)
        return;
    for (i = 0; i < PAD_MAX_CONTROLLERS; ++i)
        PADControlMotor((u32) i, commands[i]);
}

bool pc_is_ucf_enabled(void)
{
    return melee_options_ucf_enabled() != 0;
}

bool pc_cstick_in_1p(void)
{
    return melee_options_get()->cstick_1p != 0;
}

bool melee_vita_pad_clear_mapping_port(int port, int physical_button)
{
    if (port < 0 || port >= PAD_MAX_CONTROLLERS)
        return false;
    if (!melee_vita_pad_mapping_clear(s_mapping[port], physical_button))
        return false;
    if (port == 0) refresh_rear_wanted();
    pad_config_save();
    return true;
}

bool melee_vita_pad_clear_mapping(int physical_button)
{
    return melee_vita_pad_clear_mapping_port(0, physical_button);
}

int melee_vita_pad_rumble_capable(void)
{
    int i;
    if (s_is_pstv) {
        for (i = 0; i < PAD_MAX_CONTROLLERS; ++i)
            if (s_port_paired[i] && ctrl_type_can_rumble(s_port_type[i]))
                return 1;
        return 0;
    }
    if (__atomic_load_n(&s_handheld_ext_pad, __ATOMIC_ACQUIRE) != 0 &&
        ctrl_type_can_rumble(__atomic_load_n(&s_handheld_ext_type, __ATOMIC_ACQUIRE)))
        return 1;
    for (i = 1; i < PAD_MAX_CONTROLLERS; ++i) {
        int const sp = s_hh_plan_out.src[i];
        if (sp >= 1 && sp <= 4 && ctrl_type_can_rumble(s_hh_port_type[sp]))
            return 1;
    }
    return 0;
}

uint32_t melee_vita_pad_rear_touch_mask(void)
{
    s_rear_listen_polls = VITA_MENU_NAV_POLLS; /* only "press to bind" asks: read the panel while it does */
    refresh_rear_wanted();
    return s_rear_mask;
}

bool melee_vita_pad_get_live_state(int port, MeleeVitaPadLiveState* out)
{
    int const p = (port >= 0 && port < PAD_MAX_CONTROLLERS) ? port : 0;
    if (out == NULL)
        return false;
    *out = s_live_state[p];
    return out->connected != 0u;
}

int melee_vita_pad_action_count(void) { return MELEE_VITA_ACTION_COUNT; }
int melee_vita_pad_phys_count(void) { return MELEE_VITA_BUTTON_COUNT; }

bool melee_vita_pad_is_handheld(void)
{
    return !melee_vita_is_pstv() || s_minivitatv;
}
