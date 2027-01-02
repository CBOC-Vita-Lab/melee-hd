/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Melee HD: the bridge between the in-game HD Settings page (src/melee/mn/mnhdset.c) and the platform's option store
 * (platforms/vita-hd/src/options.c; the host harness builds the same store).  The page edits a copy (begin ... set ... end) that applies live; the
 * settings.bin write is deferred (~0.5 s after the last change, or at end) so a slider sweep is one write. */
#ifndef MELEE_PC_HDSET_H
#define MELEE_PC_HDSET_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum HdSetId {
    HDS_WIDESCREEN,     /* 0 standard 73:60, 1 wide, 2 wide + wide HUD */
    HDS_EDGE,           /* edge smoothing: 0 off, 1..10 strength (live when enabled at start) */
    HDS_MSAA,           /* 0 off (1x), 1 = 2x (default), 2 = 4x (restart) */
    HDS_ANISO,          /* 1 standard, 2 high (restart) */
    HDS_FRAMETIME,      /* frame-time display 0/1 (live) */
    HDS_REVERB,         /* 0/1 (live) */
    HDS_UNLOCK_ALL,     /* 0/1 */
    HDS_FROZEN_STADIUM, /* 0/1 */
    HDS_UCF,            /* [sync] 0/1; locked while an online match holds the room's value */
    HDS_CSTICK_1P,      /* 0/1 */
    HDS_STICK_MAP,      /* 0 full +-127, 1 scaled to Melee's range */
    HDS_DEADZONE,       /* 1..10 */
    HDS_REACH,          /* 1..10 */
    HDS_NOTCH,          /* 0..10 */
    HDS_GATE,           /* 0 round, 1 octagon */
    HDS_SNAPBACK,       /* 0..2 */
    HDS_LIGHTSHIELD,    /* 1..10 */
    HDS_RUMBLE,         /* 0..10, only with a rumble-capable controller */
    HDS_PERF_MODE,      /* 0 auto 60, 1 max quality, 2 low latency (restart) */
    HDS_FRAME_RATE,     /* 0 auto (60 with an overclocked 4-core setup, else 30), 1 = 60, 2 = 30 (live; game speed the same in all) */
    HDS_CAMERA_ZOOM,    /* 0..10 -> 85%..135% in 5% steps (3 = 100% default; offline-only, live) */
    HDS_TOUCH,          /* 0/1: the front touch screen works Melee's menus (handheld only, live) */
    /* 1.2 Controls & Online additions */
    HDS_STICK_CURVE,     /* 0 Linear, 1 Smooth, 2 Precise, 3 Fine */
    HDS_DIAG_NOTCH,      /* 0 Off, 1 Shield Drop, 2 SD + Wavedash */
    HDS_CSTICK_DEADZONE, /* 1..10 */
    HDS_CSTICK_REACH,    /* 1..10 */
    HDS_TAP_JUMP,        /* 0 Off, 1 On (default 1; offline-only, forced 1 online) */
    HDS_RSTICK_MODE,     /* 0 Smash (default), 1 Tilt (offline-only, forced 0 online) */
    HDS_TRIGGER_MODE,    /* 0 Analog+Click, 1 Digital Only, 2 Analog Only */
    HDS_TRIGGER_CLICK,   /* 0..24 -> 120..240 in steps of 5 (11 = 175 default) */
    HDS_REAR_SPEED,      /* 0 Fast 1f, 1 Balanced 2f, 2 Safe 3f (maps to 1..3 frames, handheld only) */
    HDS_EXTRA_PADS,      /* 0 Auto, 1 Mirror P1, 2 Own Players (handheld only) */
    HDS_ONLINE_DELAY,    /* 0 Auto, 1..6 fixed frames */
    HDS_LOW_LAG_DRAIN,   /* 0 Off, 1 On (low-lag queue drain) */
    HDS_SHIELD_JUMP_GRAB,/* 0 Off, 1 Grab, 2 JC Grab (pure PADStatus chord; online-safe) */
    HDS_TRAINING_BOXES,   /* 0/1: hitboxes and hurtboxes shown in Training mode; drawing only, for this session (not in settings.bin) */
    HDS_ID_COUNT
} HdSetId;

void hdset_begin(void);                  /* copy the current options into the page's edit copy */
int hdset_get(HdSetId id);
void hdset_set(HdSetId id, int value);   /* applies live while editing; settings.bin is written once (hdset_tick / hdset_end) */
bool hdset_available(HdSetId id);        /* false: the platform has no such setting yet (the page shows the row dimmed) */
int hdset_default(HdSetId id);           /* the shipped default of a setting */
void hdset_restore(HdSetId id);          /* Restore Defaults for one row (also clears the 'player chose a multisampling level' flag) */
bool hdset_save_busy(void);              /* a memory card (save data) write is in flight: the page does not open meanwhile */
bool hdset_frametime_on(void);           /* the saved option, read every frame by the overlay */
bool hdset_training_boxes(void);         /* HDS_TRAINING_BOXES, read by the fighter and item draw in Training mode */
bool hdset_online(void);                /* an online match is running (the pause-screen entry stays out of it) */
bool hdset_pause_select_triggered(void); /* the SELECT button went down this frame (physical SELECT; on the host the scripted Z) */
bool hdset_locked(HdSetId id);           /* online match holds the room's value (ucf, widescreen) */
void hdset_end(void);                    /* applies and writes settings.bin once if anything changed */
void hdset_cancel(void);                 /* reverts live changes back to hdset_begin() snapshot without saving */
void hdset_tick(void);                   /* once per page frame: writes pending changes ~0.5 s after the last one */
void hdset_flush(void);                  /* write pending changes now */
bool hdset_needs_restart(void);          /* true when any boot-only display setting differs from boot */
bool hdset_edge_live_ready(void);        /* true when edge smoothing can apply live without restart */
bool hdset_edge_blocked_by_msaa(void);   /* true under Direct-GXM when MSAA 2x/4x suppresses edge smoothing */
bool hdset_is_pstv(void);                /* true when running on PlayStation TV / Vita TV */
int hdset_frame_rate_auto_hz(void);      /* what Frame Rate AUTO runs on this console now: 60 or 30 (host: 60) */

/* Button layout (the controls agent's pad mapping, platforms/vita-hd/src/pad_vita.h; the host harness has a small stand-in).  `action` is
 * MELEE_VITA_ACTION_* (0 A, 1 B, 2 X, 3 Y, 4 L, 5 R, 6 Z, 7 START, 8 light shield); `phys` MELEE_VITA_BUTTON_* (0..13, 12/13 the rear halves). */
int hdset_map_get(int action);                 /* physical button of an action, -1 unbound */
bool hdset_map_assign(int action, int phys);   /* false: refused (a required action would be left without a button) */
void hdset_map_unbind(int action);             /* only the light shield */
void hdset_map_reset(void);
int hdset_map_listen(void);                    /* the physical button (or rear half) pressed since the last call, -1 none */
const char* hdset_map_phys_name(int phys);
bool hdset_rumble_capable(void);

/* Layout presets (one press applies a whole layout; tables in platforms/vita-hd/src/pad_mapping.h).  The lists differ on handheld and PS TV. */
int hdset_map_preset_count(void);
const char* hdset_map_preset_name(int preset);
const char* hdset_map_preset_desc(int preset);
int hdset_map_preset_phys(int preset, int action); /* the physical button of an action in a preset, -1 unbound */
bool hdset_map_preset_apply(int preset);           /* false: refused, or no pad layer (host harness) */
int hdset_map_preset_current(void);                /* the preset the live layout equals, -1 custom */

/* 1.2 Controls & Smash Mechanics bridge hooks (Agent 3 integration contract). */
int pc_hdset_get_tap_jump(void);    /* 1 = on (Melee standard), 0 = off (offline only; forced 1 during online/deterministic play) */
int pc_hdset_get_rstick_mode(void); /* 0 = Smash (Melee standard), 1 = Tilt (offline only; forced 0 during online/deterministic play) */

typedef struct PcHdLivePad {
    int8_t raw_x;
    int8_t raw_y;
    int8_t map_x;
    int8_t map_y;
    int8_t raw_cx;
    int8_t raw_cy;
    int8_t map_cx;
    int8_t map_cy;
    uint8_t raw_lt;
    uint8_t raw_rt;
    uint8_t map_lt;
    uint8_t map_rt;
    bool has_ext_pad;
    uint32_t buttons_mask;
} PcHdLivePad;

bool pc_hdset_live_pad_state(PcHdLivePad* out);              /* live raw/mapped stick & trigger sample for port 0; false if unavailable */
bool pc_hdset_live_pad_state_port(int port, PcHdLivePad* out);
bool pc_hdset_restart_app(void);                             /* saves settings and relaunches app0:eboot.bin on Vita; false on host */

/* 1.2 Expanded button layout & per-port PS TV mapping bridge (fall back to global v1.1 APIs until Agent 3's v5 pad layer is linked). */
int hdset_map_get_port(int port, int action);
int hdset_map_get_phys_port(int port, int phys); /* action bound to physical button `phys` on `port`, -1 unbound */
bool hdset_map_assign_port(int port, int action, int phys);
void hdset_map_unbind_port(int port, int action);
void hdset_map_reset_port(int port);
bool hdset_map_preset_apply_port(int port, int preset);
int hdset_map_preset_current_port(int port);
bool hdset_map_per_port_supported(void);
bool hdset_ext_pad_active(void);
int hdset_map_action_count(void); /* 9 in v1.1, 12 in v1.2 (+ SHORT HOP, FULL HOP, LS MOD) */
int hdset_map_phys_count(void);   /* 14 in v1.1, 20 in v1.2 (+ REAR BL/BR + D-PAD U/D/L/R) */
const char* hdset_map_phys_name_ex(int phys);

#ifdef __cplusplus
}
#endif
#endif
