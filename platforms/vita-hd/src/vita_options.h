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
    uint8_t widescreen;      /* 0 = original 73:60 pillarbox, 1 = 16:9 gameplay widening, 2 = 16:9 gameplay + widened HUD (default) */
    uint8_t msaa;            /* 0 off, 1 = 2x (default), 2 = 4x: GXV_RENDER_MSAA at start (EFB-only, see vgx FBO_MSAA) */
    uint8_t aniso;           /* 0 off, 1 = GXV_ANISO 2 (default), 2 = GXV_ANISO 3 (vitaGL's two anisotropic minification filters) */
    uint8_t edge_aa;         /* vgx edge AA at present (GXV_EDGE_AA) */
    uint8_t hud_native;      /* HUD at panel resolution over the 3D (GXV_HUD_NATIVE); 0 = leave the renderer's default (off), 1 = on */
    uint8_t show_fps;        /* frame-time overlay */
    uint8_t frame_skip;      /* 1 (default) keeps game speed: when a refresh is missed, up to 2 game ticks run before the next picture (a picture is
                              * skipped instead of the game slowing down; online the netplay layer owns the ticks either way).  0 = never catch up:
                              * a late frame slows the game down, as on the GameCube.  See vita_pace_core.h melee_pace_core_due. */
    uint8_t disc_preload;    /* 0 off, 1 = preload what a match needs into RAM (default) */
    uint8_t cache_mb;        /* disc RAM cache budget in MiB (0 = default of 48) */
    uint8_t reverb;          /* AXFX reverb on the audio mixer thread (0 off) */
    uint8_t menus_pillar;    /* 0 = menus whose art stays clean are drawn true 16:9 (default), 1 = every menu stays pillarboxed at 73:60 (needs widescreen != 0 to matter) */
    /* Controls (agent "controls", Dec 2026).  Strengths are 1..10 scales.  Gameplay-affecting ones are marked [sync]: online they must be
     * the room's value on every machine (see reports/p1-controls.md), everything else changes only what this machine feeds in. */
    uint8_t ucf;             /* [sync] 1 = UCF (dashback / spot-dodge fixes, ucf code in ftCo_Turn/ftCo_Escape), default 1 */
    uint8_t cstick_1p;       /* 1 = C-stick works in 1P modes too (Classic, Adventure, Training, Events...), default 1; offline-only (VS is unaffected) */
    uint8_t stick_map;       /* 1 = Vita sticks scaled to the GameCube range (main 80, C 80) before Melee's clamp, default 1; 0 = legacy raw +-127 */
    uint8_t stick_deadzone;  /* 1..10 inner dead zone, default 3 (radius 4*n raw units) */
    uint8_t stick_reach;     /* 1..10 raw rim that counts as a full throw, default 5 (radius 96+3*n); lower = easier full throws */
    uint8_t stick_notch;     /* 0..10 cardinal notch snap, 0 off, default 4 (0.8 degrees per step) */
    uint8_t stick_gate;      /* 0 = circular (default, full 80 rim), 1 = octagonal */
    uint8_t lightshield;     /* 1..10 analog L value of the light-shield binding (45..135), default 4 = 75 */
    uint8_t rumble;          /* 0 off, 1..10 strength of the PS TV / Vita TV controller rumble, default 6 */
    uint8_t stick_snapback;  /* 0 = off (default), 1..2 = frames a weak opposite sample after a release is reported as neutral (pad_stick.h) */
    /* HD Settings (mnhdset.c): a zero in an old settings.bin means "the default" (see sanitize) */
    uint8_t edge_str;        /* edge smoothing strength 1..10 (6 = the renderer's own default, threshold 125); edge_aa = 0 turns it off */
    uint8_t unlock_all;      /* everything unlocked (gameplay: synced online) */
    uint8_t frozen_stadium;  /* Pokemon Stadium transformations frozen (gameplay: synced online) */
    uint8_t performance_mode;/* 0 = Auto 60 (Recommended), 1 = Max Quality, 2 = Competitive Low-Lag */
    uint8_t msaa_user;       /* 1 once the player has changed `msaa` from its default (melee_options_set): Max Quality then keeps the player's
                              * choice instead of its own 4x.  Was reserved[0] (zero in every older settings.bin = never changed). hdset.c sets it
                              * when the page changes msaa (the page edits the live store in place, so melee_options_set cannot see the change). */
    uint8_t frame_rate;      /* Frame Rate: 0 = Auto (default; 60 when the fourth core is proven AND the ARM core runs overclocked, else 30), 1 = 60, 2 = 30.
                              * 30 shows every second refresh and still runs 60 game ticks a second (2 ticks a picture): game speed is the same in both
                              * (pace.c melee_pace_target_hz, vita_pace_core.h).  Was reserved[1] (zero in every older settings.bin = Auto). */
    uint8_t camera_zoom;     /* Offline-only optical FOV zoom in percent: 85..135 (5% steps in HD Settings; 0 in older settings.bin = default 100).
                              * Forced to 100% (1.0x) whenever online so simulation/render determinism is untouched.  Was reserved[0]. */
    uint8_t touch_off;       /* 1 = the front touch screen does nothing in the menus.  Was reserved[0] (zero in every older settings.bin = on). */
    uint8_t reserved[3];
} MeleeOptions;

bool melee_vita_touch_menus(void); /* the player's TOUCH IN MENUS */
void melee_options_load(void);     /* settings.bin (defaults when missing or damaged) and config.txt */
void melee_options_report(void);   /* after the boot screen is up: asks about an unreadable settings file, says that an older copy is used */
const MeleeOptions* melee_options_get(void);
void melee_options_set(const MeleeOptions* value); /* validates, stores, persists atomically (tmp + rename) */
void melee_options_defaults(MeleeOptions* out);

/* [sync] Gameplay options the online layer has to agree on before a match (in the room settings): ucf, widescreen (offscreen bounds, see
 * widescreen.c melee_vita_widescreen_sim_lock), frozen_stadium, and unlock_all.  The online layer calls these when a match starts and ends;
 * offline they do nothing. */
void melee_options_net_lock(int ucf, int widescreen_wide, int frozen_stadium, int unlock_all); /* force the room's values for the match */
void melee_options_net_unlock(void);
int melee_options_ucf_enabled(void);                           /* what pc_is_ucf_enabled() answers (room value while locked) */
int melee_options_frozen_stadium_enabled(void);                /* what pc_is_frozen_stadium_enabled() answers (room value while locked) */
int melee_options_unlock_all_enabled(void);                    /* what pc_is_unlock_all_enabled() answers (room value while locked) */
int melee_options_net_locked(void);                            /* 1 while an online match holds them (the HD Settings page shows them locked) */

/* The player's graphics options as vgx switches: setenv(..., overwrite 0), called by the glue's MeleeGfxDefaults() BEFORE its built-in defaults, so the
 * order of precedence is config.txt / environment, then these options, then the built-in values (which equal the option defaults). */
void melee_options_gfx_env(void);
/* The multisampling the renderer was told to use (GXV_RENDER_MSAA once melee_options_gfx_env ran): 1, 2 or 4.  Max Quality runs 4x unless the
 * player chose a level (msaa_user), so the HD Settings page may show 2x while 4x runs. */
int melee_options_effective_msaa(void);
/* Applies what can change while the game runs (widescreen mode, live edge smoothing, ...); the rest is read at start-up.  Called after every
 * melee_options_set from the HD Settings page and once after the load. */
void melee_options_apply(void);
/* Effective disc RAM cache budget in MiB (honours cache_mb / MELEE_CACHE_MB from config.txt, clamped 0..64). */
int melee_options_cache_mb(void);
/* 1 when the renderer started with edge smoothing armed (not Low Latency and GXV_EDGE_AA != 0), so toggling / tuning applies live without restart. */
int melee_options_edge_live_ready(void);

/* Tester switches: key=value lines in config.txt; the same names also read the environment (host tests).  A Galaxy GXV_* name works too, so a switch
 * written for the shared core_layout.h (GXV_CORE3, GXV_HELPER_CORE ...) is honoured here unchanged. */
const char* melee_cfg_get(const char* key);        /* NULL when unset */
int melee_cfg_int(const char* key, int fallback);
int melee_cfg_in_file(const char* key);            /* 1 when config.txt (or melee_cfg_set) holds a non-empty value: not the environment */
void melee_cfg_set(const char* key, const char* value); /* in memory only (host tests, command line) */
/* Release builds: the config.txt keys a player build accepts (KNOWN-ISSUES.md "Recovery Switches" among them), and the subset it also puts in the
 * environment because their reader uses getenv (an explicit list, no prefixes).  Always compiled, so the host tests can check them. */
int melee_options_release_cfg_allowed(const char* key);
int melee_options_release_cfg_env(const char* key);

#ifdef __cplusplus
}
#endif
#endif
