/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Melee HD: the bridge between the in-game HD Settings page (src/melee/mn/mnhdset.c) and the platform's option store
 * (platforms/vita-hd/src/options.c; the host harness builds the same store).  The page edits a copy (begin ... set ... end) that applies live; the
 * settings.bin write is deferred (~0.5 s after the last change, or at end) so a slider sweep is one write. */
#ifndef MELEE_PC_HDSET_H
#define MELEE_PC_HDSET_H

#include <stdbool.h>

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
bool hdset_online(void);                /* an online match is running (the pause-screen entry stays out of it) */
bool hdset_pause_select_triggered(void); /* the SELECT button went down this frame (physical SELECT; on the host the scripted Z) */
bool hdset_locked(HdSetId id);           /* online match holds the room's value (ucf, widescreen) */
void hdset_end(void);                    /* applies and writes settings.bin once if anything changed */
void hdset_tick(void);                   /* once per page frame: writes pending changes ~0.5 s after the last one */
void hdset_flush(void);                  /* write pending changes now */
bool hdset_needs_restart(void);          /* true when any boot-only display setting differs from boot */
bool hdset_edge_live_ready(void);        /* true when edge smoothing can apply live without restart */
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

#ifdef __cplusplus
}
#endif
#endif
