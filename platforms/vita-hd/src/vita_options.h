/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Melee HD Vita options: the player's persisted settings (settings.bin) and the tester switches (config.txt).
 *
 * The options PAGE itself is game UI rendered inside Melee's native menu system and binds to this store
 * (melee_options_get/set + melee_options_apply) and to the pad mapping API (pad_vita.h). */
#ifndef MELEE_HD_VITA_OPTIONS_H
#define MELEE_HD_VITA_OPTIONS_H

#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MeleeOptions {
    uint8_t widescreen;        /* 0 = original 73:60 pillarbox, 1 = 16:9 gameplay widening, 2 = 16:9 gameplay + widened HUD (default) */
    uint8_t msaa;              /* 0 off, 1 = 2x (default), 2 = 4x: GXV_RENDER_MSAA at start (EFB-only, see vgx FBO_MSAA) */
    uint8_t aniso;             /* 0 off, 1 = GXV_ANISO 2 (default), 2 = GXV_ANISO 3 (vitaGL's two anisotropic minification filters) */
    uint8_t edge_aa;           /* vgx edge AA at present (GXV_EDGE_AA) */
    uint8_t hud_native;        /* HUD at panel resolution over the 3D (GXV_HUD_NATIVE); 0 = leave the renderer's default (off), 1 = on */
    uint8_t show_fps;          /* frame-time overlay */
    uint8_t frame_skip;        /* 1 (default) keeps game speed: when a refresh is missed, up to 2 game ticks run before the next picture */
    uint8_t disc_preload;      /* 0 off, 1 = preload what a match needs into RAM (default) */
    uint8_t cache_mb;          /* disc RAM cache budget in MiB (0 = default of 48) */
    uint8_t reverb;            /* AXFX reverb on the audio mixer thread (0 off) */
    uint8_t menus_pillar;      /* 0 = menus whose art stays clean are drawn true 16:9 (default), 1 = every menu stays pillarboxed at 73:60 */
    /* Controls (Dec 2026).  Strengths are 1..10 scales.  Gameplay-affecting ones are marked [sync]: online they must agree. */
    uint8_t ucf;               /* [sync] 1 = UCF (dashback / spot-dodge fixes, ucf code in ftCo_Turn/ftCo_Escape), default 1 */
    uint8_t cstick_1p;         /* 1 = C-stick works in 1P modes too (Classic, Adventure, Training, Events...), default 1; offline-only */
    uint8_t stick_map;         /* 1 = Vita sticks scaled to the GameCube range (main 80, C 80) before Melee's clamp, default 1; 0 = raw +-127 */
    uint8_t stick_deadzone;    /* 1..10 inner dead zone for main stick, default 3 (radius 4*n raw units) */
    uint8_t stick_reach;       /* 1..10 raw rim for main stick that counts as a full throw, default 5 (radius 96+3*n) */
    uint8_t stick_notch;       /* 0..10 cardinal notch snap, 0 off, default 4 (0.8 degrees per step) */
    uint8_t stick_gate;        /* 0 = circular (default, full 80 rim), 1 = octagonal */
    uint8_t lightshield;       /* 1..10 analog L value of the light-shield binding (45..135), default 4 = 75 */
    uint8_t rumble;            /* 0 off, 1..10 strength of the DS3/DS4 controller rumble, default 6 */
    uint8_t stick_snapback;    /* 0 = off (default), 1..2 = frames a weak opposite sample after a release is reported as neutral */
    /* HD Settings (mnhdset.c): a zero in an old settings.bin means "the default" (see sanitize) */
    uint8_t edge_str;          /* edge smoothing strength 1..10 (6 = the renderer's own default, threshold 125); edge_aa = 0 turns it off */
    uint8_t unlock_all;        /* everything unlocked (gameplay: synced online) */
    uint8_t frozen_stadium;    /* Pokemon Stadium transformations frozen (gameplay: synced online) */
    uint8_t performance_mode;  /* 0 = Auto 60 (Recommended), 1 = Max Quality, 2 = Competitive Low-Lag */
    uint8_t msaa_user;         /* 1 once the player has changed `msaa` from its default */
    uint8_t frame_rate;        /* Frame Rate: 0 = Auto (default), 1 = 60, 2 = 30 */
    uint8_t camera_zoom;       /* Offline-only optical FOV zoom in percent: 85..135 (default 100); forced 100% online */
    uint8_t touch_off;         /* 1 = the front touch screen does nothing in the menus (default 0 = touch on) */
    /* v1.2 (settings.bin v4): Precision controls, multi-pad & netplay options (offsets 29..40) */
    uint8_t stick_curve;       /* 0 = Linear 1.0 (default), 1 = Smooth 1.25, 2 = Precise 1.5, 3 = Fine 1.75 */
    uint8_t cstick_deadzone;   /* 1..10 independent C-stick deadzone, default 4 (radius 16 raw units) */
    uint8_t cstick_reach;      /* 1..10 independent C-stick reach, default 5 (radius 111 raw units) */
    uint8_t stick_diag_notch;  /* 0 = Off (default), 1 = Shield-Drop (+-57,-55), 2 = Shield-Drop + Wavedash (+-76,-24) */
    uint8_t trigger_mode;      /* 0 = Analog+Click (default), 1 = Digital Only (no early analog tech lockout), 2 = Analog Only */
    uint8_t trigger_hard_press;/* 120..240 DS3/DS4 analog hard-press threshold, default 175 */
    uint8_t rear_debounce;     /* 1..3 frames for 4-zone rear touch debounce, default 2 (33.3 ms) */
    uint8_t extra_pads;        /* Handheld Bluetooth pads: 0 = Auto (default), 1 = Mirror P1, 2 = Own Players */
    uint8_t tap_jump;          /* 1 = On (default, Melee vanilla), 0 = Off (offline-only / forced 1 while net-locked) */
    uint8_t rstick_mode;       /* 0 = Smash (default, Melee vanilla), 1 = Tilt (offline-only / forced 0 while online) */
    uint8_t net_delay;         /* Online input delay: 0 = Auto (default), 1..6 = fixed manual delay frames */
    uint8_t low_lag_drain;     /* 1 = Active queue drain in 60 Hz matches (default), 0 = Off */
    uint8_t shield_jump_grab;  /* Pure-PADStatus chord: 0 = Off (default), 1 = Grab (Z), 2 = JC Grab (X then Z next tick) */
    uint8_t reserved[6];
} MeleeOptions;

bool melee_vita_touch_menus(void); /* the player's TOUCH IN MENUS */
void melee_options_load(void);     /* settings.bin (defaults when missing or damaged) and config.txt */
void melee_options_report(void);   /* after the boot screen is up: asks about an unreadable settings file, says that an older copy is used */
const MeleeOptions* melee_options_get(void);
void melee_options_set(const MeleeOptions* value); /* validates, stores, persists atomically (tmp + rename) */
void melee_options_defaults(MeleeOptions* out);

/* [sync] Gameplay options the online layer has to agree on before a match (in the room settings): ucf, widescreen, frozen_stadium, unlock_all. */
void melee_options_net_lock(int ucf, int widescreen_wide, int frozen_stadium, int unlock_all); /* force the room's values for the match */
void melee_options_net_unlock(void);
int melee_options_ucf_enabled(void);            /* what pc_is_ucf_enabled() answers (room value while locked) */
int melee_options_frozen_stadium_enabled(void); /* what pc_is_frozen_stadium_enabled() answers (room value while locked) */
int melee_options_unlock_all_enabled(void);     /* what pc_is_unlock_all_enabled() answers (room value while locked) */
int melee_options_net_locked(void);             /* 1 while an online match holds them (the HD Settings page shows them locked) */

/* v1.2 Controls, Gameplay & Netplay option getters */
int melee_options_stick_curve(void);        /* 0..3 (default 0) */
int melee_options_cstick_deadzone(void);    /* 1..10 (default 4) */
int melee_options_cstick_reach(void);       /* 1..10 (default 5) */
int melee_options_stick_diag_notch(void);   /* 0..2 (default 0) */
int melee_options_trigger_mode(void);       /* 0..2 (default 0) */
int melee_options_trigger_hard_press(void); /* 120..240 (default 175) */
int melee_options_rear_debounce(void);      /* 1..3 (default 2) */
int melee_options_extra_pads(void);         /* 0..2 (default 0) */
int melee_options_tap_jump(void);           /* 1=On, 0=Off (forced 1 while net-locked for determinism) */
int melee_options_rstick_mode(void);        /* 0=Smash, 1=Tilt (forced 0 while online/net-locked for determinism) */
int melee_options_net_delay(void);          /* 0=Auto, 1..6=fixed manual delay frames */
void melee_options_sync_net_delay(int delay); /* clamp 0..6, persist settings.bin only if changed */
int melee_options_low_lag_drain(void);      /* 1=On (default), 0=Off */
int melee_options_shield_jump_grab(void);   /* 0=Off (default), 1=Grab, 2=JC Grab (pure-PADStatus, online-safe) */

/* The player's graphics options as vgx switches: setenv(..., overwrite 0). */
void melee_options_gfx_env(void);
int melee_options_effective_msaa(void);
int melee_options_msaa_rules(void);   /* 0 fixed, 1 Auto 60, 2 Max Quality at 4x */
int melee_options_auto_4x(void);      /* 1 = Auto 60 starts scenes at 4x */
int melee_options_auto_4x_on(void);   /* ... unless config.txt or an HD texture pack says no */
void melee_options_note_texture_pack(int on);
void melee_options_apply(void);
/* Effective disc RAM cache budget in MiB (honours cache_mb / MELEE_CACHE_MB from config.txt, clamped 0..64). */
int melee_options_cache_mb(void);
int melee_options_edge_live_ready(void);

/* Tester switches: key=value lines in config.txt; the same names also read the environment (host tests). */
const char* melee_cfg_get(const char* key);
int melee_cfg_int(const char* key, int fallback);
int melee_cfg_in_file(const char* key);
void melee_cfg_set(const char* key, const char* value);
int melee_options_release_cfg_allowed(const char* key);
int melee_options_release_cfg_env(const char* key);

#ifdef __cplusplus
}
#endif
#endif
