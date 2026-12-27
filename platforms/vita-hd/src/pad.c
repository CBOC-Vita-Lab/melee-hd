/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Vita controls presented through the GameCube PAD API. */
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
/* The file format, its versions and the move to the Brawler default: pad_mapping.h melee_vita_pad_config_parse (host-tested).  Written as
 * exactly MELEE_VITA_PAD_CONFIG_BYTES (magic, version, 14 buttons, no struct padding). */

static volatile int s_initialized;
static bool s_is_pstv;
static bool s_pstv_probed;
static bool s_minivitatv;  /* PS TV mode on a handheld (MiniVitaTV): the built-in pad is PHY on a port 1..4 slot and stays player 1 */
static u8 s_slot[PAD_MAX_CONTROLLERS] = { 1, 2, 3, 4 }; /* PS TV: the SceCtrl port each GameCube port reads */
static bool s_any_paired;  /* PS TV: some slot reported a pad (else port 0, the alias of the first pad, stands in while pads wake up) */
/* Atomic packed snapshot of s_slot[0..3] (bits 0..15), s_port_paired[0..3] (bits 16..19), and s_any_paired (bit 20)
 * for lock-free reads inside melee_vita_pad_latch(). */
static volatile uint32_t s_port_snap = 0x00004321u;
static volatile unsigned s_suspend_epoch; /* bumped by melee_vita_pad_power_suspend (power callback) */
static unsigned s_suspend_seen;
static uint8_t s_mapping[MELEE_VITA_BUTTON_COUNT];      /* the player's layout: matches */
static uint8_t s_menu_mapping[MELEE_VITA_BUTTON_COUNT]; /* handheld outside a match (pad_mapping.h melee_vita_pad_mapping_menu_handheld) */
static volatile int s_scene_in_match; /* the game's scene loop running is a match's (gmscene.c -> pc_bootui_scene) */
static volatile int s_menu_overlay;   /* HD Settings is open over a paused match (mnhdset.c) */
static uint32_t s_raw_buttons_port[PAD_MAX_CONTROLLERS];
static uint32_t s_raw_buttons_triggered_port[PAD_MAX_CONTROLLERS];
static SceTouchPanelInfo s_touch_panel;
static SceTouchPanelInfo s_back_panel;
static int s_back_ready;
static MeleeVitaRearFilter s_rear_filter;
static int s_rear_listen_polls;                /* > 0: the Button Layout screen is waiting for a press (the panel is read for it) */
static uint32_t s_rear_mask; /* bit 0 = left half of the rear panel touched, bit 1 = right half */
static bool s_port_paired[PAD_MAX_CONTROLLERS]; /* PS TV / Vita TV: a controller is paired to port slot + 1 */
static u8 s_port_type[PAD_MAX_CONTROLLERS]; /* cached SceCtrlPortInfo.port[s_slot[i]] controller type (e.g. SCE_CTRL_TYPE_DS3 / DS4) */
static unsigned s_port_poll;
static u8 s_motor_cmd[PAD_MAX_CONTROLLERS];
static u8 s_motor_sent[PAD_MAX_CONTROLLERS];
static unsigned s_motor_tick[PAD_MAX_CONTROLLERS];
static unsigned s_motor_frame[PAD_MAX_CONTROLLERS]; /* frames of the current rumble (DS3 low-strength pulse phase) */
static u8 s_motor_small[PAD_MAX_CONTROLLERS];       /* last levels sent */
static u8 s_motor_large[PAD_MAX_CONTROLLERS];
static uint8_t s_motor_hh_port;                     /* last SceCtrl port driven by handheld ds3vita/ds4vita rumble */
static uint32_t s_raw_edge_port[PAD_MAX_CONTROLLERS]; /* accumulated rising edges (consumed on read by menu_shoulder_edges) */
static bool s_ext_seen;  /* handheld: an external pad (DS3/DS4 plugin) has reported L2/R2/L3/R3 bits a Vita never sends */
static volatile int s_handheld_ext_pad;        /* handheld: external DS3/DS4/virtual pad paired (preserve L2/R2 apart from L1/R1) */
static volatile uint8_t s_handheld_ext_port;   /* handheld: SceCtrl port index of paired external DS3/DS4 */
static volatile uint8_t s_handheld_ext_type;   /* handheld: SceCtrl controller type of paired external pad */
static volatile int s_handheld_port_probed;
static unsigned s_handheld_port_poll;
static volatile uint32_t s_handheld_trig_seen; /* atomic prev LTRIGGER|RTRIGGER state for edge-triggered lazy port probe */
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

#define VITA_PSTV_TRIG_DEADZONE 16u
#define VITA_PSTV_TRIG_HARD_PRESS 220u
#define VITA_PSTV_TRIG_DIGITAL_ACT 64u
#define VITA_PSTV_TRIG_ANALOG_MAX 140u /* Melee clamp_analogLRMax / scale_analogLR (gmmain.c) */
#define VITA_CTRL_INTERCEPTED_BIT 0x00010000u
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
    SCE_CTRL_CROSS,
    SCE_CTRL_CIRCLE,
    SCE_CTRL_SQUARE,
    SCE_CTRL_TRIANGLE,
    SCE_CTRL_L1,
    SCE_CTRL_R1,
    SCE_CTRL_SELECT,
    SCE_CTRL_START,
    SCE_CTRL_L2,
    SCE_CTRL_R2,
    SCE_CTRL_L3,
    SCE_CTRL_R3,
    0, /* rear touch left half (not a SceCtrl button) */
    0, /* rear touch right half */
};

/* The SceCtrl bit of a physical button.  Both devices are read with Ext2 (sceCtrlPeekBufferPositiveExt2), where the
 * Vita's own L/R report as L1/R1 (vitasdk psp2common/ctrl.h), so one table serves both: on a handheld, L2/R2/L3/R3 only fire for a plugin DS3/DS4. */
static uint32_t phys_mask(int i)
{
    if (i < 0 || i >= MELEE_VITA_BUTTON_COUNT)
        return 0;
    return s_physical_buttons[i];
}

static const u16 s_action_buttons[MELEE_VITA_ACTION_COUNT] = {
    PAD_BUTTON_A,
    PAD_BUTTON_B,
    PAD_BUTTON_X,
    PAD_BUTTON_Y,
    PAD_TRIGGER_L,
    PAD_TRIGGER_R,
    PAD_TRIGGER_Z,
    PAD_BUTTON_START,
    0, /* light shield: analog only (see fill_status) */
};

static void pad_config_save(void);

/* How long after a stepping menu's last input read the menu stick ramp stays on (PADReads; a slow frame reads several times). */
#define VITA_MENU_NAV_POLLS 8

_Static_assert(SCE_CTRL_L1 != SCE_CTRL_LTRIGGER && SCE_CTRL_R1 != SCE_CTRL_RTRIGGER, "handheld L2/R2 slots need bits apart from L/R");
_Static_assert(PAD_MAX_CONTROLLERS == 4, "s_port_snap packs 4 controller slots");

static void publish_port_snap(void)
{
    uint32_t snap = 0u;
    int i;
    for (i = 0; i < PAD_MAX_CONTROLLERS; ++i) {
        snap |= ((uint32_t) (s_slot[i] & 0xFu)) << (i * 4);
        if (s_port_paired[i])
            snap |= 1u << (16 + i);
    }
    if (s_any_paired)
        snap |= 1u << 20;
    __atomic_store_n(&s_port_snap, snap, __ATOMIC_RELEASE);
}

/* One file (the live one or its .bak): *result = MELEE_VITA_PAD_CONFIG_* from melee_vita_pad_config_parse, the layout in out.
 * Returns MELEE_READ_OK / ABSENT / CANNOT: only bytes that were read are judged. */
static int pad_config_load_file(const char* path, uint8_t out[MELEE_VITA_BUTTON_COUNT], int* result)
{
    uint8_t data[MELEE_VITA_PAD_CONFIG_BYTES_PADDED + 1];
    long long size = 0;
    const int r = melee_read3(path, data, sizeof(data), &size); /* one byte more than the largest file: a longer file is refused */
    *result = MELEE_VITA_PAD_CONFIG_BAD;
    if (r == MELEE_READ_OK)
        *result = melee_vita_pad_config_parse(data, size < (long long) sizeof(data) ? (size_t) size : sizeof(data), s_is_pstv, out);
    return r;
}
static int s_pad_unread;   /* the card did not give the layout: it is not written over in this run */

/* An older file was read: write it back as the current version (once), and say what happened to the layout. */
static void pad_config_upgraded(int result)
{
    if (result == MELEE_VITA_PAD_CONFIG_NEW_DEFAULT) {
        melee_vita_log_boot("[PAD] control settings: the old default layout moved to the new default (Brawler); the old one is the Classic preset");
        if (s_notice == MELEE_VITA_PAD_NOTICE_NONE)
            s_notice = MELEE_VITA_PAD_NOTICE_NEW_DEFAULT;
    } else if (result == MELEE_VITA_PAD_CONFIG_UPGRADED) {
        melee_vita_log_boot("[PAD] control settings: your own layout kept (file format updated)");
    }
    if (result != MELEE_VITA_PAD_CONFIG_CURRENT)
        pad_config_save();
}

static void pad_config_load(void)
{
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT];
    char bak[256];
    int result;

    melee_vita_pad_mapping_defaults_for_device(s_mapping, s_is_pstv);
    melee_vita_pad_mapping_menu_handheld(s_menu_mapping);
    snprintf(bak, sizeof(bak), "%s.bak", VITA_PAD_CONFIG_PATH);
    {
        int step = 0, asks = 0;
        for (;;) {
            const int r = pad_config_load_file(VITA_PAD_CONFIG_PATH, mapping, &result);
            int r2 = MELEE_READ_OK;
            if (r != MELEE_READ_CANNOT && result != MELEE_VITA_PAD_CONFIG_BAD) {
                memcpy(s_mapping, mapping, sizeof(s_mapping));
                pad_config_upgraded(result);
                return;
            }
            if (r == MELEE_READ_ABSENT) {   /* a replace that was cut off: the complete .tmp is the newest layout */
                char tmp[256];
                int tmp_result;
                snprintf(tmp, sizeof(tmp), "%s.tmp", VITA_PAD_CONFIG_PATH);
                r2 = pad_config_load_file(tmp, mapping, &tmp_result);
                if (r2 == MELEE_READ_OK && tmp_result != MELEE_VITA_PAD_CONFIG_BAD) {
                    (void) melee_safe_rename(tmp, VITA_PAD_CONFIG_PATH);
                    memcpy(s_mapping, mapping, sizeof(s_mapping));
                    pad_config_upgraded(tmp_result);
                    return;
                }
            }
            if (r != MELEE_READ_CANNOT && r2 != MELEE_READ_CANNOT) {
                r2 = pad_config_load_file(bak, mapping, &result);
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
        memcpy(s_mapping, mapping, sizeof(s_mapping));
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
    memcpy(data + 8, s_mapping, MELEE_VITA_BUTTON_COUNT);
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
        melee_pad_snap_filter(snap, melee_options_get()->stick_snapback, range, mx, my, &mx, &my);
        *ox = (s8) mx;
        *oy = (s8) my;
    }
}

/* Rear panel halves as two optional buttons (MELEE_VITA_BUTTON_REAR_*).  A held grip touches the back, so they are unbound by default, and the
 * panel is not even read unless one is bound or the Button Layout screen is waiting for a press (pad_mapping.h: edge zones and debounce). */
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
            mask |= melee_vita_rear_half((int) touch.report[n].x - s_back_panel.minDispX,
                                         (int) touch.report[n].y - s_back_panel.minDispY, width, height);
    }
    return mask;
}

static void update_rear(void)
{
    bool const wanted = s_rear_listen_polls > 0 || s_mapping[MELEE_VITA_BUTTON_REAR_LEFT] != MELEE_VITA_ACTION_UNBOUND ||
                        s_mapping[MELEE_VITA_BUTTON_REAR_RIGHT] != MELEE_VITA_ACTION_UNBOUND;
    if (s_rear_listen_polls > 0)
        --s_rear_listen_polls;
    if (!s_back_ready || !wanted) {
        s_rear_filter.live = false;
        s_rear_mask = 0;
        return;
    }
    s_rear_mask = melee_vita_rear_filter(&s_rear_filter, read_rear_mask());
}

static void update_touch(void)
{
    SceTouchData buf[8], touch;
    static uint64_t last_stamp;
    int down, n, k;

    /* A PS TV has no touchscreen or rear touch panel (both stay not ready); a handheld in PS TV mode (MiniVitaTV) keeps them. */
    if (!s_touch_ready && !s_back_ready)
        return;
    update_rear();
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

/* Handheld (!s_is_pstv): check whether any real external DS3/DS4 controller is paired via plugin (ds3vita/ds4vita).
 * Exclude unpaired, built-in physical (PHY), and virtual (VIRT) ports so handheld LTRIGGER/RTRIGGER shoulder normalization
 * is never disabled by a virtual port (e.g. reVita/MiniVitaTV helpers). */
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

BOOL PADInit(void)
{
    if (!__atomic_load_n(&s_initialized, __ATOMIC_ACQUIRE)) {
        bool real_tv;
        s_is_pstv = sceKernelIsPSVitaTV() > 0;
        s_pstv_probed = true;
        /* MiniVitaTV puts a handheld in PS TV mode: still a Vita by model (Galaxy 3.1.1 input.cpp isVitaTvModel), with its touch panels. */
        real_tv = s_is_pstv && sceKernelGetModelForCDialog() == SCE_KERNEL_MODEL_VITATV;
        s_minivitatv = s_is_pstv && !real_tv;
        if (s_minivitatv)
            melee_vita_log_info("[PAD] PS TV mode on a handheld (MiniVitaTV): the built-in pad stays player 1");
        sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
        sceCtrlSetSamplingModeExt(SCE_CTRL_MODE_ANALOG_WIDE);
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
            sceTouchGetPanelInfo(SCE_TOUCH_PORT_BACK, &s_back_panel) >= 0;
        pad_config_load();
        {
            int const preset = melee_vita_pad_preset_match(s_mapping, s_is_pstv);
            melee_vita_log_boot("[PAD] button layout: %s (%s)", preset >= 0 ? melee_vita_pad_preset_name(s_is_pstv, preset) : "CUSTOM",
                                s_is_pstv ? "PS TV" : "handheld; menus: Cross confirms, Circle backs out");
        }
        s_boot_window = VITA_BOOT_RESET_WINDOW;
        publish_port_snap();
        __atomic_store_n(&s_initialized, 1, __ATOMIC_RELEASE);
    }
    return TRUE;
}

/* Rumble (DS3 / DS4 only: a Vita handheld built-in PHY controller has no motor, including under MiniVitaTV).
 * Works on PS TV (ports 1..4) and on handheld with a paired ds3vita/ds4vita external DS3/DS4 controller.
 * The game asks per GameCube port: 0 hard stop, 1 stop, 2 rumble.  Strength 1..10 from the options (0 = off); levels per pad type
 * in pad_mapping.h (melee_vita_pad_rumble_level: DS4 linear, DS3 low strengths as small-motor pulses).  A command goes out when the
 * levels change, and is re-sent every 20 frames while it lasts because pads time a rumble command out. */
static void apply_rumble(void)
{
    const unsigned strength = melee_options_get()->rumble;
    int i;
    if (s_is_pstv) {
        for (i = 0; i < PAD_MAX_CONTROLLERS; ++i) {
            SceCtrlActuator act;
            bool const can_rumble = s_port_paired[i] && ctrl_type_can_rumble(s_port_type[i]);
            bool const want = s_motor_cmd[i] == 2u && strength != 0u && can_rumble;
            memset(&act, 0, sizeof(act));
            if (want) {
                u8 small_motor, large_motor;
                melee_vita_pad_rumble_level(strength, s_port_type[i] == SCE_CTRL_TYPE_DS3, s_motor_frame[i]++, &small_motor, &large_motor);
                if (s_motor_sent[i] && small_motor == s_motor_small[i] && large_motor == s_motor_large[i] && ++s_motor_tick[i] < 20u)
                    continue;
                act.small = small_motor;
                act.large = large_motor;
                s_motor_small[i] = small_motor;
                s_motor_large[i] = large_motor;
                s_motor_sent[i] = 1u;
                s_motor_tick[i] = 0u;
                sceCtrlSetActuator(s_slot[i], &act);
            } else {
                s_motor_frame[i] = 0u;
                if (s_motor_sent[i]) {
                    s_motor_sent[i] = 0u;
                    s_motor_small[i] = s_motor_large[i] = 0u;
                    sceCtrlSetActuator(s_slot[i], &act);
                }
            }
        }
        return;
    }
    {
        SceCtrlActuator act;
        const int ext = __atomic_load_n(&s_handheld_ext_pad, __ATOMIC_ACQUIRE);
        const uint8_t ext_type = __atomic_load_n(&s_handheld_ext_type, __ATOMIC_ACQUIRE);
        const uint8_t ext_port = __atomic_load_n(&s_handheld_ext_port, __ATOMIC_ACQUIRE);
        bool const want = s_motor_cmd[0] == 2u && strength != 0u && ext != 0 && ctrl_type_can_rumble(ext_type);
        memset(&act, 0, sizeof(act));
        if (want) {
            u8 small_motor, large_motor;
            melee_vita_pad_rumble_level(strength, ext_type == SCE_CTRL_TYPE_DS3, s_motor_frame[0]++, &small_motor, &large_motor);
            if (s_motor_sent[0] && s_motor_hh_port == ext_port && small_motor == s_motor_small[0] &&
                large_motor == s_motor_large[0] && ++s_motor_tick[0] < 20u)
                return;
            if (s_motor_sent[0] && s_motor_hh_port != ext_port)
                sceCtrlSetActuator(s_motor_hh_port, &act);
            act.small = small_motor;
            act.large = large_motor;
            s_motor_small[0] = small_motor;
            s_motor_large[0] = large_motor;
            s_motor_sent[0] = 1u;
            s_motor_hh_port = ext_port;
            s_motor_tick[0] = 0u;
            sceCtrlSetActuator(ext_port, &act);
        } else {
            s_motor_frame[0] = 0u;
            if (s_motor_sent[0]) {
                s_motor_sent[0] = 0u;
                s_motor_small[0] = s_motor_large[0] = 0u;
                sceCtrlSetActuator(s_motor_hh_port, &act);
            }
        }
    }
}

/* Stop every DS3/DS4 motor now (game thread: HD Settings, exit). */
void melee_vita_pad_stop_all_rumble(void)
{
    int i;
    if (s_is_pstv) {
        for (i = 0; i < PAD_MAX_CONTROLLERS; ++i) {
            if (s_motor_sent[i]) {
                SceCtrlActuator act;
                memset(&act, 0, sizeof(act));
                sceCtrlSetActuator(s_slot[i], &act);
            }
            s_motor_sent[i] = 0u;
            s_motor_small[i] = s_motor_large[i] = 0u;
            s_motor_frame[i] = 0u;
        }
        return;
    }
    if (s_motor_sent[0]) {
        SceCtrlActuator act;
        memset(&act, 0, sizeof(act));
        sceCtrlSetActuator(s_motor_hh_port, &act);
    }
    s_motor_sent[0] = 0u;
    s_motor_small[0] = s_motor_large[0] = 0u;
    s_motor_frame[0] = 0u;
}

/* Power suspend (Strikers 2.2 D22-12): a DS3/DS4 otherwise keeps buzzing through sleep.  Safe inside the power callback: only actuator
 * syscalls and a counter, no stdio, no locks; the next PADRead drops the cached motor state and re-arms sampling (resume refresh). */
void melee_vita_pad_power_suspend(void)
{
    int p;
    SceCtrlActuator act;
    memset(&act, 0, sizeof(act));
    if (s_is_pstv) {
        for (p = 1; p <= PAD_MAX_CONTROLLERS; ++p)
            sceCtrlSetActuator(p, &act);
    } else if (__atomic_load_n(&s_handheld_ext_pad, __ATOMIC_ACQUIRE) != 0 &&
               ctrl_type_can_rumble(__atomic_load_n(&s_handheld_ext_type, __ATOMIC_ACQUIRE))) {
        sceCtrlSetActuator(__atomic_load_n(&s_handheld_ext_port, __ATOMIC_ACQUIRE), &act);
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
    if (i == MELEE_VITA_BUTTON_REAR_LEFT)
        return (s_rear_mask & 1u) != 0u;
    if (i == MELEE_VITA_BUTTON_REAR_RIGHT)
        return (s_rear_mask & 2u) != 0u;
    return physical_button != 0 && (vita->buttons & physical_button) != 0;
}

/* Hold START+SELECT while the game starts: the button layout goes back to this device's defaults (a layout that left no way to
 * navigate can always be undone).  Only in the first ~15 s of polling, and only after a ~0.5 s hold. */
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
    melee_vita_pad_mapping_defaults_for_device(s_mapping, s_is_pstv);
    pad_config_save();
    s_notice = MELEE_VITA_PAD_NOTICE_BOOT_RESET;
    melee_vita_log_info("[PAD] START+SELECT held at start: button layout reset to the %s defaults", s_is_pstv ? "PS TV" : "handheld");
}

/* GC status for one controller from a Vita/PS TV controller sample. */
static void fill_status(PADStatus* status, const SceCtrlData* vita, bool player1, int port, const uint8_t* map)
{
    const MeleePadStickCfg cfg = stick_cfg();
    MeleePadStickCfg c_cfg = cfg;
    /* The short ramp is only for menus that step through rows (they say so, melee_vita_pad_menu_nav).  Screens that move something with the
     * stick (character and stage select cursors, credits, trophies) keep the match's full ramp. */
    bool const menu_stick = player1 && s_menu_nav_polls > 0 && melee_vita_pad_menu_layout_active() && !s_scene_in_match && !pad_net_active();
    int i;
    bool light_shield = false;
    c_cfg.gate = 0; /* C-stick always uses round gate so diagonal smash flicks reach full 80 radius */
    status->err = PAD_ERR_NONE;
    map_stick(&cfg, vita->lx, vita->ly, MELEE_PAD_STICK_MAIN_RANGE, menu_stick, &status->stickX, &status->stickY, &s_snap[port][0]);
    map_stick(&c_cfg, vita->rx, vita->ry, MELEE_PAD_STICK_C_RANGE, false, &status->substickX, &status->substickY, &s_snap[port][1]);

    if (vita->buttons & SCE_CTRL_LEFT) status->button |= PAD_BUTTON_LEFT;
    if (vita->buttons & SCE_CTRL_RIGHT) status->button |= PAD_BUTTON_RIGHT;
    if (vita->buttons & SCE_CTRL_DOWN) status->button |= PAD_BUTTON_DOWN;
    if (vita->buttons & SCE_CTRL_UP) status->button |= PAD_BUTTON_UP;
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i) {
        u16 action_button;
        /* the rear panel belongs to player 1's handheld */
        if (!player1 && i >= MELEE_VITA_BUTTON_REAR_LEFT)
            continue;
        if (map[i] >= MELEE_VITA_ACTION_COUNT)
            continue;
        /* DS3/DS4 analog L2/R2 triggers (PS TV, or handheld with ds3vita/ds4vita external pad): emit smooth GameCube analog
         * gradients (0..254) without the digital click bit until hard-press threshold, then 255 + PAD_TRIGGER_L/R. */
        if ((s_is_pstv || __atomic_load_n(&s_handheld_ext_pad, __ATOMIC_ACQUIRE) != 0) &&
            (i == MELEE_VITA_BUTTON_L2 || i == MELEE_VITA_BUTTON_R2)) {
            u8 const raw_trig = (i == MELEE_VITA_BUTTON_L2) ? ctrl_analog_lt(vita) : ctrl_analog_rt(vita);
            bool const digital_bit = physical_pressed(i, vita);
            uint8_t const action = map[i];
            if (action == MELEE_VITA_ACTION_L || action == MELEE_VITA_ACTION_R) {
                u8* const trig_dst = (action == MELEE_VITA_ACTION_L) ? &status->triggerLeft : &status->triggerRight;
                u16 const trig_bit = (action == MELEE_VITA_ACTION_L) ? PAD_TRIGGER_L : PAD_TRIGGER_R;
                if (raw_trig > 0u) {
                    if (raw_trig >= VITA_PSTV_TRIG_HARD_PRESS) {
                        status->button |= trig_bit;
                        *trig_dst = 255;
                    } else if (raw_trig > VITA_PSTV_TRIG_DEADZONE) {
                        /* Scale DS3/DS4 travel (DEADZONE..HARD_PRESS) across Melee's full analog
                         * trigger range (1..140) for smooth light-shielding before hard-press click. */
                        unsigned const span = VITA_PSTV_TRIG_HARD_PRESS - VITA_PSTV_TRIG_DEADZONE;
                        unsigned const scaled =
                            ((unsigned) (raw_trig - VITA_PSTV_TRIG_DEADZONE) * VITA_PSTV_TRIG_ANALOG_MAX +
                             span / 2u) /
                            span;
                        u8 const analog_val = scaled == 0u ? 1u
                            : (scaled > VITA_PSTV_TRIG_ANALOG_MAX ? (u8) VITA_PSTV_TRIG_ANALOG_MAX : (u8) scaled);
                        if (*trig_dst < analog_val)
                            *trig_dst = analog_val;
                    }
                } else if (digital_bit) {
                    /* Digital-only controller fallback (no analog lt/rt reported). */
                    status->button |= trig_bit;
                    *trig_dst = 255;
                }
                continue;
            }
            if (action == MELEE_VITA_ACTION_LIGHT_SHIELD) {
                if (raw_trig > VITA_PSTV_TRIG_DEADZONE || (raw_trig == 0u && digital_bit))
                    light_shield = true;
                continue;
            }
            if (raw_trig > 0u ? (raw_trig < VITA_PSTV_TRIG_DIGITAL_ACT) : !digital_bit)
                continue;
        } else {
            if (!physical_pressed(i, vita))
                continue;
            if (map[i] == MELEE_VITA_ACTION_LIGHT_SHIELD) {
                light_shield = true;
                continue;
            }
        }
        action_button = s_action_buttons[map[i]];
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
    /* Analog light shield: an L value without the digital bit, as a half-pressed GameCube trigger reports it. */
    if (light_shield) {
        u8 const value = melee_pad_light_shield_value(melee_options_get()->lightshield);
        if (status->triggerLeft < value)
            status->triggerLeft = value;
    }
}

/* Handheld: the mapping changes under the player's fingers when a match ends (results) and when a menu opens or closes over a pause.  A button
 * held across that would turn into another GameCube button and count as a new press: the jump held at "GAME!" confirms the results screen,
 * the jump held into the Training pause picks the lit row.  Such a button does nothing until it is let go.  Not at a match start (menus ->
 * the player's layout): a button held through loading is meant for the match.  The raw state (SELECT, edges) is not affected. */
static void drop_stale_buttons(SceCtrlData* vita, const uint8_t* map)
{
    int const in_match = s_scene_in_match;
    if (s_hh_last_map != NULL && map != s_hh_last_map && !(map == s_mapping && !s_hh_last_in_match)) {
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

/* PS TV / Vita TV: which of the four port slots has a pad paired (refreshed every ~100 ms or immediately on error).  GameCube port n reads
 * slot n+1, except in MiniVitaTV mode, where the built-in pad (PHY on some slot, port 0 the virtual alias) is swapped onto GameCube port 0
 * so the handheld stays player 1 when a DS3/DS4 pairs (Galaxy 3.1.1). */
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
            /* a pad moved to another GameCube port: stop its motor and forget its edges */
            if (s_motor_sent[i]) {
                SceCtrlActuator act;
                memset(&act, 0, sizeof(act));
                sceCtrlSetActuator(s_slot[i], &act);
                s_motor_sent[i] = 0u;
            }
            s_raw_buttons_port[i] = 0;
            s_raw_edge_port[i] = 0;
            s_slot[i] = slot[i];
        }
        s_port_type[i] = info.port[slot[i]];
        s_port_paired[i] = info.port[slot[i]] != SCE_CTRL_TYPE_UNPAIRED;
        if (s_port_paired[i])
            s_any_paired = true;
    }
    publish_port_snap();
}

/* After a power suspend: motors were stopped in the callback; forget what was sent, re-arm sampling and touch, re-read the ports. */
static void resume_refresh(void)
{
    int i;
    s_suspend_seen = __atomic_load_n(&s_suspend_epoch, __ATOMIC_ACQUIRE);
    for (i = 0; i < PAD_MAX_CONTROLLERS; ++i) {
        s_motor_sent[i] = 0u;
        s_motor_small[i] = s_motor_large[i] = 0u;
        s_motor_frame[i] = 0u;
        s_raw_buttons_port[i] = 0;
        s_raw_edge_port[i] = 0;
    }
    sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
    sceCtrlSetSamplingModeExt(SCE_CTRL_MODE_ANALOG_WIDE);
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

/* Handheld read (also the latch): Ext2 maps the Vita's own L/R to L1/R1 and exposes a plugin DS3/DS4's L2/R2/L3/R3 apart
 * (vitasdk psp2common/ctrl.h).  If Ext2 returns <= 0, fall back to the plain Positive read and remap LTRIGGER/RTRIGGER -> L1/R1.
 * Belt-and-suspenders: when no external pad is paired (pure handheld), always fold (LTRIGGER|L1) -> L1 and (RTRIGGER|R1) -> R1
 * and clear LTRIGGER|RTRIGGER so handheld Grab/Shield can never fail and s_ext_seen / L2 / R2 are never falsely tripped. */
static int read_handheld(SceCtrlData* vita)
{
    int read;
    bool used_fallback = false;
    bool ext_pad = false;
    uint32_t raw_before = 0u;
    memset(vita, 0, sizeof(*vita));
    read = sceCtrlPeekBufferPositiveExt2(0, vita, 1);
    if (read <= 0) {
        used_fallback = true;
        memset(vita, 0, sizeof(*vita));
        read = sceCtrlPeekBufferPositive(0, vita, 1);
        if (read >= 1) {
            raw_before = vita->buttons;
            vita->buttons = melee_pad_handheld_normalize_shoulders(
                raw_before, 0, SCE_CTRL_LTRIGGER, SCE_CTRL_RTRIGGER, SCE_CTRL_L1, SCE_CTRL_R1);
        }
    } else {
        uint32_t const trig_bits = vita->buttons & (uint32_t) (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER);
        uint32_t const prev_trig = __atomic_exchange_n(&s_handheld_trig_seen, trig_bits, __ATOMIC_RELAXED);
        raw_before = vita->buttons;
        if (!__atomic_load_n(&s_handheld_port_probed, __ATOMIC_ACQUIRE) || (trig_bits & ~prev_trig) != 0u) {
            ext_pad = handheld_refresh_ext_pad();
        } else {
            ext_pad = __atomic_load_n(&s_handheld_ext_pad, __ATOMIC_ACQUIRE) != 0;
        }
        vita->buttons = melee_pad_handheld_normalize_shoulders(
            raw_before, ext_pad ? 1 : 0, SCE_CTRL_LTRIGGER, SCE_CTRL_RTRIGGER, SCE_CTRL_L1, SCE_CTRL_R1);
    }
#ifndef MELEE_VITA_RELEASE
    if (read >= 1) {
        static volatile int s_hh_sh_logged;
        uint32_t const sh_bits = raw_before & (uint32_t) (SCE_CTRL_LTRIGGER | SCE_CTRL_RTRIGGER | SCE_CTRL_L1 | SCE_CTRL_R1);
        if (sh_bits != 0u && __atomic_exchange_n(&s_hh_sh_logged, 1, __ATOMIC_RELAXED) == 0) {
            melee_vita_log_info("[PAD] handheld first shoulder bits: api=%s raw=0x%08x norm=0x%08x ext_pad=%d",
                                used_fallback ? "Positive(fallback)" : "PositiveExt2",
                                raw_before, vita->buttons, ext_pad ? 1 : 0);
        }
    }
#endif
    return read;
}

extern void mnTouch_Pads(PADStatus* st); /* src/melee/mn/mntouch.c: what a tap in a menu presses */
#ifndef MELEE_VITA_RELEASE
extern void melee_pad_script(PADStatus* st);
extern int melee_pad_script_touch(int* x, int* y);
#endif

/* A latched port sample as a SceCtrlData (the rest of the struct is unused by fill_status). */
static void latch_to_ctrl(const MeleePadLatchPort* lp, SceCtrlData* d)
{
    memset(d, 0, sizeof(*d));
    d->buttons = lp->buttons;
    d->lx = lp->lx; d->ly = lp->ly; d->rx = lp->rx; d->ry = lp->ry;
#if defined(__vita__) || defined(_PSP2COMMON_CTRL_H_)
    d->lt = lp->lt; d->rt = lp->rt;
#endif
}

u32 PADRead(PADStatus* status)
{
    SceCtrlData vita;
    MeleePadLatch latch;
    int latch_got;
    int read;
    int i;
    if (!__atomic_load_n(&s_initialized, __ATOMIC_ACQUIRE)) PADInit();
    memset(status, 0, sizeof(*status) * PAD_MAX_CONTROLLERS);
    for (i = 0; i < PAD_MAX_CONTROLLERS; ++i)
        status[i].err = PAD_ERR_NO_CONTROLLER;
    if (s_suspend_seen != __atomic_load_n(&s_suspend_epoch, __ATOMIC_ACQUIRE))
        resume_refresh();

    /* Frame Rate 30: the first read of a delivery serves the sample latched at the odd refresh (pad_latch.h); at 60 nothing is ever latched. */
    latch_got = melee_pad_latch_take(&s_latch, sceKernelGetProcessTimeWide(), &latch);
    update_touch();
    if (s_is_pstv) {
        /* Couch play: ports 1..4 (DS3 / DS4) drive GameCube ports 0..3 with one Ext2 syscall per paired pad.
         * Ext2 with sceCtrlSetSamplingModeExt(ANALOG_WIDE) carries sticks, L1/R1/L2/R2/L3/R3, and analog lt/rt together. */
        refresh_paired_ports(false);
        for (i = 0; i < PAD_MAX_CONTROLLERS; ++i) {
            SceCtrlData sample;
            /* While no slot reports a pad yet (a DS3/DS4 still waking up right after power-on), port 0 (the alias of the first pad)
             * drives player 1 so the boot never ignores the controller (Galaxy 3.1.1). */
            bool const alias0 = i == 0 && !s_any_paired;
            if (!s_port_paired[i] && !alias0) {
                s_raw_buttons_port[i] = 0;
                s_raw_buttons_triggered_port[i] = 0;
                s_raw_edge_port[i] = 0;
                memset(&s_snap[i], 0, sizeof(s_snap[i]));
                status[i].err = PAD_ERR_NO_CONTROLLER;
                continue;
            }
            memset(&sample, 0, sizeof(sample));
            if (latch_got && latch.port[i].present) {
                latch_to_ctrl(&latch.port[i], &sample);   /* the odd refresh's sample (Frame Rate 30, first tick of the delivery) */
            } else if (sceCtrlPeekBufferPositiveExt2(alias0 ? 0 : s_slot[i], &sample, 1) < 1) {
                if (!alias0)
                    refresh_paired_ports(true);
                s_raw_buttons_port[i] = 0;
                s_raw_buttons_triggered_port[i] = 0;
                s_raw_edge_port[i] = 0;
                memset(&s_snap[i], 0, sizeof(s_snap[i]));
                status[i].err = PAD_ERR_NO_CONTROLLER;
                continue;
            }
            if ((sample.buttons & VITA_CTRL_INTERCEPTED_BIT) != 0u) {
                /* Common dialog / IME / system overlay owns input: keep controller connected but neutral. */
                sample.buttons = 0;
                sample.lx = sample.ly = sample.rx = sample.ry = 128;
#if defined(__vita__) || defined(_PSP2COMMON_CTRL_H_)
                sample.lt = sample.rt = 0;
#endif
            }
            {
                uint32_t const rising = melee_pad_edge_accumulate(&s_raw_edge_port[i], &s_raw_buttons_port[i], sample.buttons);
                s_raw_buttons_triggered_port[i] |= rising;
            }
            fill_status(&status[i], &sample, i == 0, i, s_mapping);
        }
    } else {
        if ((s_handheld_port_poll++ % 60u) == 0u)
            (void) handheld_refresh_ext_pad();
        read = latch_got && latch.port[0].present ? (latch_to_ctrl(&latch.port[0], &vita), 1) : read_handheld(&vita);
        if (read < 1) {
            s_raw_buttons_port[0] = 0;
            s_raw_buttons_triggered_port[0] = 0;
            s_raw_edge_port[0] = 0;
            status[0].err = PAD_ERR_NOT_READY;
        } else {
            if ((vita.buttons & VITA_CTRL_INTERCEPTED_BIT) != 0u) {
                vita.buttons = 0;
                vita.lx = vita.ly = vita.rx = vita.ry = 128;
#if defined(__vita__) || defined(_PSP2COMMON_CTRL_H_)
                vita.lt = vita.rt = 0;
#endif
            }
            if ((vita.buttons & VITA_HANDHELD_EXT_BITS) != 0u && !s_ext_seen) {
                s_ext_seen = true;
                melee_vita_log_info("[PAD] external pad buttons seen (L2/R2/L3/R3 can be bound)");
            }
            {
                uint32_t const rising = melee_pad_edge_accumulate(&s_raw_edge_port[0], &s_raw_buttons_port[0], vita.buttons);
                s_raw_buttons_triggered_port[0] |= rising;
            }
            /* handheld: the menu buttons outside a match (Cross confirms, Circle backs out), the player's layout in a match */
            {
                const uint8_t* const map = melee_vita_pad_menu_layout_active() ? s_menu_mapping : s_mapping;
                drop_stale_buttons(&vita, map);
                fill_status(&status[0], &vita, true, 0, map);
            }
        }
        for (i = 1; i < PAD_MAX_CONTROLLERS; ++i) {
            s_raw_buttons_port[i] = 0;
            s_raw_buttons_triggered_port[i] = 0;
            s_raw_edge_port[i] = 0;
        }
    }
#ifndef MELEE_VITA_RELEASE
    {
        int x, y;
        melee_pad_script(&status[0]); /* pad_script.c: presses from config.txt */
        if (melee_pad_script_touch(&x, &y)) { s_touch_x = x; s_touch_y = y; s_touch_triggered = 1; s_touch_age = 0; }
    }
#endif
    mnTouch_Pads(&status[0]);
    if (s_menu_nav_polls > 0)
        --s_menu_nav_polls;
    boot_reset_check();
    apply_rumble();
    if (hdnet_hub_background_pump != NULL)
        hdnet_hub_background_pump();
    return 0;
}

/* Frame Rate 30 (pace.c, once per odd refresh, on the game thread's clock poll; safe from any thread: it only reads the controllers through
 * syscalls and publishes through the try-lock in pad_latch.h).  Takes the raw sample the second tick of the previous picture would otherwise miss. */
void melee_vita_pad_latch(void)
{
    MeleePadLatchPort ports[MELEE_PAD_LATCH_PORTS];
    SceCtrlData d;
    int i;
    memset(ports, 0, sizeof(ports));
    if (!__atomic_load_n(&s_initialized, __ATOMIC_ACQUIRE))
        return;
    if (s_is_pstv) {
        uint32_t const snap = __atomic_load_n(&s_port_snap, __ATOMIC_ACQUIRE);
        bool const any_paired = (snap & (1u << 20)) != 0u;
        for (i = 0; i < PAD_MAX_CONTROLLERS; ++i) {
            bool const paired = (snap & (1u << (16 + i))) != 0u;
            u8 const slot = (u8) ((snap >> (i * 4)) & 0xFu);
            bool const alias0 = i == 0 && !any_paired;
            if (!paired && !alias0)
                continue;
            memset(&d, 0, sizeof(d));
            if (sceCtrlPeekBufferPositiveExt2(alias0 ? 0 : slot, &d, 1) < 1)
                continue;   /* not present: PADRead peeks (and handles the failure) itself */
            ports[i].present = 1;
            ports[i].buttons = d.buttons;
            ports[i].lx = d.lx; ports[i].ly = d.ly; ports[i].rx = d.rx; ports[i].ry = d.ry;
#if defined(__vita__) || defined(_PSP2COMMON_CTRL_H_)
            ports[i].lt = d.lt; ports[i].rt = d.rt;
#endif
        }
    } else if (read_handheld(&d) >= 1) {
        ports[0].present = 1;
        ports[0].buttons = d.buttons;
        ports[0].lx = d.lx; ports[0].ly = d.ly; ports[0].rx = d.rx; ports[0].ry = d.ry;
#if defined(__vita__) || defined(_PSP2COMMON_CTRL_H_)
        ports[0].lt = d.lt; ports[0].rt = d.rt;
#endif
    }
    (void) melee_pad_latch_store(&s_latch, sceKernelGetProcessTimeWide(), ports, 0, 0u); /* the rear panel is read by PADRead only */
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

/* Menus on PS TV: L1 / R1 went down at the latest poll (bit 0 / bit 1), for tab switching (mnmain.c mn_80229624).  The GameCube L/R the
 * menus read come from L2/R2 there and need a hard pull; L1/R1 hold Light Shield / Z in a match, which menus never read.  A shoulder that is
 * itself bound to L or R is left out (the GameCube trigger already reports it).  Handheld: 0 (L/R are the GameCube L/R). */
uint32_t melee_vita_pad_menu_shoulder_edges(int port)
{
    uint32_t const sh_mask = (uint32_t) (SCE_CTRL_L1 | SCE_CTRL_R1);
    uint32_t edge = 0, out = 0;
    int i;
    if (!s_is_pstv)
        return 0;
    if (port >= 0 && port < PAD_MAX_CONTROLLERS)
        edge = melee_pad_edge_consume(&s_raw_edge_port[port], sh_mask);
    else
        for (i = 0; i < PAD_MAX_CONTROLLERS; ++i)
            edge |= melee_pad_edge_consume(&s_raw_edge_port[i], sh_mask);
    if ((edge & SCE_CTRL_L1) != 0u && s_mapping[MELEE_VITA_BUTTON_L] != MELEE_VITA_ACTION_L && s_mapping[MELEE_VITA_BUTTON_L] != MELEE_VITA_ACTION_R)
        out |= 1u;
    if ((edge & SCE_CTRL_R1) != 0u && s_mapping[MELEE_VITA_BUTTON_R] != MELEE_VITA_ACTION_L && s_mapping[MELEE_VITA_BUTTON_R] != MELEE_VITA_ACTION_R)
        out |= 2u;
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

int melee_vita_pad_get_mapping(int physical_button)
{
    if (physical_button < 0 || physical_button >= MELEE_VITA_BUTTON_COUNT)
        return -1;
    return s_mapping[physical_button];
}

int melee_vita_pad_get_physical_button_for_action(int action)
{
    int physical_button;
    if (action < 0 || action >= MELEE_VITA_ACTION_COUNT)
        return -1;
    for (physical_button = 0;
         physical_button < MELEE_VITA_BUTTON_COUNT; ++physical_button)
    {
        if (s_mapping[physical_button] == action)
            return physical_button;
    }
    return -1;
}

/* Menus versus matches (handheld).  gmscene.c tells us when a match's scene loop starts and ends (pc_bootui_scene, bootui_vita.c), and
 * mnhdset.c when HD Settings opens and closes over a paused match.  Outside a match, and on that page, the handheld reads the fixed menu
 * buttons (s_menu_mapping: Cross = A, Circle = B, ...); in a match, the paused match included, the player's layout.  PS TV always uses the
 * layout.  Plain volatile flags, written by the game thread and read by PADRead: a stale read costs one poll at a scene change. */
void melee_vita_pad_scene(int in_match)
{
    int const was = s_scene_in_match;
    s_scene_in_match = in_match ? 1 : 0;
    s_menu_overlay = 0; /* a scene starts or ends: no page is open over a pause any more */
    memset(s_raw_edge_port, 0, sizeof(s_raw_edge_port));
    if (was != s_scene_in_match && !s_is_pstv)
        melee_vita_log_info("[PAD] %s: %s", in_match ? "match" : "menus", in_match ? "the player's layout" : "menu buttons (Cross = A, Circle = B)");
}

void melee_vita_pad_menu_overlay(int on)
{
    int const next = on ? 1 : 0;
    if (next != s_menu_overlay) {
        memset(s_raw_edge_port, 0, sizeof(s_raw_edge_port));
        if (!s_is_pstv)
            melee_vita_log_info("[PAD] pause menu overlay %s", next ? "opened: menu buttons" : "closed: the player's layout");
    }
    s_menu_overlay = next;
}

/* A menu that steps through rows read its input (mnmain.c mn_80229624): use the short stick ramp for the next few polls. */
void melee_vita_pad_menu_nav(void)
{
    s_menu_nav_polls = VITA_MENU_NAV_POLLS;
}

int melee_vita_pad_menu_layout_active(void)
{
    return !melee_vita_is_pstv() && (!s_scene_in_match || s_menu_overlay);
}

/* The physical button that gives an action right now (the menu buttons in a menu, the layout in a match): on-screen prompts. */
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
    for (physical_button = 0;
         physical_button < MELEE_VITA_BUTTON_COUNT; ++physical_button)
    {
        uint32_t const mask = phys_mask(physical_button);
        if (mask != 0u && (raw_buttons & mask) != 0u)
            return physical_button;
    }
    return -1;
}

bool melee_vita_pad_set_mapping(int physical_button, int action)
{
    if (!melee_vita_pad_mapping_assign(s_mapping, physical_button, action))
        return false;
    pad_config_save();
    return true;
}

void melee_vita_pad_reset_mapping(void)
{
    melee_vita_pad_mapping_defaults_for_device(s_mapping, s_is_pstv);
    pad_config_save();
}

/* A whole layout (a preset) at once: one write. */
bool melee_vita_pad_set_all_mapping(const uint8_t mapping[MELEE_VITA_BUTTON_COUNT])
{
    if (mapping == NULL || !melee_vita_pad_mapping_valid(mapping))
        return false;
    memcpy(s_mapping, mapping, sizeof(s_mapping));
    pad_config_save();
    return true;
}

/* The one-time menu message (first-launch controls tip, or the START+SELECT boot reset); taking it clears it, and taking the tip marks it
 * seen on the memory card so it shows once. */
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

/* UCF (dashback / spot-dodge rules): the option, or the room's value while an online match runs. */
bool pc_is_ucf_enabled(void)
{
    return melee_options_ucf_enabled() != 0;
}

/* C-stick in 1P modes (fighter.c): offline-only convenience, the option. */
bool pc_cstick_in_1p(void)
{
    return melee_options_get()->cstick_1p != 0;
}

bool melee_vita_pad_clear_mapping(int physical_button)
{
    if (!melee_vita_pad_mapping_clear(s_mapping, physical_button))
        return false;
    pad_config_save();
    return true;
}

/* True only when a paired DS3/DS4 controller can rumble (PS TV / MiniVitaTV with DS3/DS4, never built-in PHY;
 * or handheld with a paired ds3vita/ds4vita DS3/DS4 controller). */
int melee_vita_pad_rumble_capable(void)
{
    int i;
    if (s_is_pstv) {
        for (i = 0; i < PAD_MAX_CONTROLLERS; ++i)
            if (s_port_paired[i] && ctrl_type_can_rumble(s_port_type[i]))
                return 1;
        return 0;
    }
    return __atomic_load_n(&s_handheld_ext_pad, __ATOMIC_ACQUIRE) != 0 &&
           ctrl_type_can_rumble(__atomic_load_n(&s_handheld_ext_type, __ATOMIC_ACQUIRE)) ? 1 : 0;
}

uint32_t melee_vita_pad_rear_touch_mask(void)
{
    s_rear_listen_polls = VITA_MENU_NAV_POLLS; /* only "press to bind" asks: read the panel while it does */
    return s_rear_mask;
}

/* The built-in buttons of a Vita are player 1 (also PS TV mode on a handheld): the pause menu's physical L + R + START. */
bool melee_vita_pad_is_handheld(void)
{
    return !melee_vita_is_pstv() || s_minivitatv;
}
