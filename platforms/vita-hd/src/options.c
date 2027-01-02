/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Options store.  New file for Melee HD; the on-disk pattern (magic, version, temp file then rename) follows pad.c's control-settings.bin. */
#include "port/melee_vgx_defaults.h"
#include "vita_options.h"
#include "vita_paths.h"
#include "vita_io.h"
#include "vita_safe_replace.h"
#include "vita_read3.h"
#include "vita_log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __vita__
#include <psp2/io/fcntl.h>
#endif

#define OPT_MAGIC 0x3150444Du /* 'MDP1' */
#define OPT_VERSION 4u   /* 4: v1.2 48-byte MeleeOptions (v1..v3 were 32 bytes; migrated cleanly below) */
#define OPT_V3_OPTS_BYTES 32u
#define OPT_V3_LEGACY_FIELDS 29u /* offsets 0..28 before v3 reserved[3] */
#define CFG_MAX 48

typedef struct { uint32_t magic, version; MeleeOptions opts; uint32_t check; } OptFile;
typedef struct { uint32_t magic, version; uint8_t opts[OPT_V3_OPTS_BYTES]; uint32_t check; } OptFileV3;
_Static_assert(sizeof(MeleeOptions) == 48, "MeleeOptions v4 is settings.bin's on-disk layout");
_Static_assert(sizeof(OptFileV3) == 44, "v1..v3 settings.bin on-disk size (8 hdr + 32 opts + 4 check)");
_Static_assert(sizeof(OptFile) == 60, "v4 settings.bin on-disk size (8 hdr + 48 opts + 4 check)");

static MeleeOptions s_opts;
static MeleeOptions s_boot_opts;
static int s_loaded;
static int s_cfg_loaded;
static int s_boot_perf = -1;
static int s_boot_edge_aa = -1;
static int s_edge_live_pushed;
static struct { char key[40]; char val[128]; } s_cfg[CFG_MAX];
static int s_cfg_count;

/* Controls options: the defaults of a file written before they existed (version 1) and of a fresh install. */
static void controls_defaults(MeleeOptions* o)
{
    o->ucf = 1;
    o->cstick_1p = 1;
    o->stick_map = 1;
    o->stick_deadzone = 3;
    o->stick_reach = 5;
    o->stick_notch = 4;
    o->stick_gate = 0;
    o->lightshield = 4;
    o->rumble = 6;
}

/* v1.2 (settings.bin v4) defaults: applied on fresh install and when migrating v1..v3 files. */
static void v4_defaults(MeleeOptions* o)
{
    o->stick_curve = 0;
    o->cstick_deadzone = 4;
    o->cstick_reach = 5;
    o->stick_diag_notch = 0;
    o->trigger_mode = 0;
    o->trigger_hard_press = 175;
    o->rear_debounce = 2;
    o->extra_pads = 0;
    o->tap_jump = 1;
    o->rstick_mode = 0;
    o->net_delay = 0;
    o->low_lag_drain = 1;
    o->shield_jump_grab = 0;
    memset(o->reserved, 0, sizeof(o->reserved));
}

void melee_options_defaults(MeleeOptions* o)
{
    memset(o, 0, sizeof(*o));
    o->widescreen = 2;    /* 16:9 with the Wide HUD; menus_pillar 0: the clean menus are 16:9 too */
    o->msaa = 1;          /* 2x: the fixed 960x544 EFB's multisampling (GXV_RENDER_MSAA default 2) */
    o->aniso = 1;
    o->edge_aa = 1;
    o->edge_str = 6;      /* threshold 125 per mille: what the renderer used before this option existed */
    o->hud_native = 0;    /* the renderer's own default (off) until it has had a console round */
    o->frame_skip = 1;
    o->disc_preload = 1;
    o->cache_mb = 48;
    o->reverb = 1;
    o->performance_mode = 0;
    o->camera_zoom = 100;
    controls_defaults(o);
    v4_defaults(o);
}

static uint32_t check_bytes(const uint8_t* p, size_t len, uint32_t version)
{
    uint32_t h = 2166136261u;
    for (size_t i = 0; i < len; ++i) h = (h ^ p[i]) * 16777619u;
    return h ^ version;
}

static uint32_t check_of(const OptFile* f)
{
    return check_bytes((const uint8_t*) &f->opts, sizeof(f->opts), f->version);
}

static void sanitize(MeleeOptions* o)
{
    if (o->widescreen > 2) o->widescreen = 2;
    if (o->menus_pillar > 1) o->menus_pillar = 0;
    if (o->msaa > 2) o->msaa = 1;
    if (o->aniso > 2) o->aniso = 1;
    if (o->edge_str == 0) o->edge_str = 6;
    if (o->edge_str > 10) o->edge_str = 10;
    if (o->unlock_all > 1) o->unlock_all = 0;
    if (o->frozen_stadium > 1) o->frozen_stadium = 0;
    if (o->performance_mode > 2) o->performance_mode = 0;
    if (o->edge_aa > 1) o->edge_aa = 1;
    if (o->hud_native > 1) o->hud_native = 1;
    if (o->show_fps > 1) o->show_fps = 0;
    if (o->frame_skip > 1) o->frame_skip = 1;
    if (o->disc_preload > 1) o->disc_preload = 1;
    if (o->cache_mb == 0) o->cache_mb = 48;
    /* The disc cache is malloc'd from the 160 MiB newlib heap (main.c) that also holds MEM1 (24), ARAM (16), vgx's arenas, the skin worker and the
     * movie buffers; 160 here could take all of it.  64 MiB leaves about 55 MiB for the rest (memory budget: reports/p1-vglconfig.md). */
    if (o->cache_mb > 64) o->cache_mb = 64;
    if (o->reverb > 1) o->reverb = 1;
    if (o->ucf > 1) o->ucf = 1;
    if (o->cstick_1p > 1) o->cstick_1p = 1;
    if (o->stick_map > 1) o->stick_map = 1;
    if (o->stick_deadzone < 1 || o->stick_deadzone > 10) o->stick_deadzone = 3;
    if (o->stick_reach < 1 || o->stick_reach > 10) o->stick_reach = 5;
    if (o->stick_notch > 10) o->stick_notch = 4;
    if (o->stick_gate > 1) o->stick_gate = 0;
    if (o->lightshield < 1 || o->lightshield > 10) o->lightshield = 4;
    if (o->rumble > 10) o->rumble = 6;
    if (o->stick_snapback > 2) o->stick_snapback = 0;
    if (o->msaa_user > 1) o->msaa_user = 1;
    if (o->touch_off > 1) o->touch_off = 0;
    if (o->frame_rate > 2) o->frame_rate = 0;
    if (o->camera_zoom == 0) o->camera_zoom = 100;
    if (o->camera_zoom < 85) o->camera_zoom = 85;
    if (o->camera_zoom > 135) o->camera_zoom = 135;
    /* v1.2 (settings.bin v4) sanitization */
    if (o->stick_curve > 3) o->stick_curve = 0;
    if (o->cstick_deadzone < 1 || o->cstick_deadzone > 10) o->cstick_deadzone = 4;
    if (o->cstick_reach < 1 || o->cstick_reach > 10) o->cstick_reach = 5;
    if (o->stick_diag_notch > 2) o->stick_diag_notch = 0;
    if (o->trigger_mode > 2) o->trigger_mode = 0;
    if (o->trigger_hard_press == 0) o->trigger_hard_press = 175;
    if (o->trigger_hard_press < 120) o->trigger_hard_press = 120;
    if (o->trigger_hard_press > 240) o->trigger_hard_press = 240;
    if (o->rear_debounce == 0) o->rear_debounce = 2;
    if (o->rear_debounce > 3) o->rear_debounce = 3;
    if (o->extra_pads > 2) o->extra_pads = 0;
    if (o->tap_jump > 1) o->tap_jump = 1;
    if (o->rstick_mode > 1) o->rstick_mode = 0;
    if (o->net_delay > 6) o->net_delay = 6;
    if (o->low_lag_drain > 1) o->low_lag_drain = 1;
    if (o->shield_jump_grab > 2) o->shield_jump_grab = 0;
}

/* HD Settings: the edge smoothing strength 1..10 in per mille (lower = more edges smoothed); 6 is the default (125 FXAA fallback, 100 fast present). */
static const short k_edge_threshold[10] = { 250, 220, 190, 160, 140, 125, 110, 95, 80, 65 };
static const short k_fast_edge_threshold[10] = { 225, 195, 170, 145, 120, 100, 80, 60, 40, 20 };

static int effective_perf_mode(const MeleeOptions* o)
{
    int m = o->performance_mode;
    const char* e = melee_cfg_get("MELEE_PERF_MODE");
    if (!e) e = melee_cfg_get("MELEE_PERFORMANCE_MODE");
    if (e && *e) {
        char* end = NULL;
        long v = strtol(e, &end, 10);
        if (end && !*end && v >= 0 && v <= 2) m = (int) v;
    }
    return (m >= 0 && m <= 2) ? m : 0;
}

/* Auto 60 (Recommended): its vgx switches, in one place so the mode can be swapped as a whole after the console A/B (Dec 2026).
 * Today: a fixed native 960x544 with AutoQ off (no GPU timer thread; Edge Smoothing + the player's MSAA kept in menus and matches).
 * The render SIZE must never change at run time (a size change was a visible stutter on the console); effect step-downs are allowed.
 * If AutoQ is ever switched on here (e.g. the pre-4814510 locked-rung block: GXV_AUTOQ=1, GXV_AUTOQ_MIN = START = MAX = 6 / 9 / 10 for
 * MSAA off / 2x / 4x, GXV_RUNG_PREBUILD=0, EDGESTEP=1, FXSTEP=3, OVERLOAD=1, RECOVER=1, BUDGET_MS=15), GXV_RENDER_SIZE must NOT be set:
 * the controller returns at once when a fixed size is given (vgx_backend_gl.cpp AutoQualityInit, "off: GXV_RENDER_SIZE fixes the picture"),
 * and GXV_WIDE_RUNGS / GXV_ANAMORPHIC are pointless there (they only reshape rungs below 960x544, which a locked rung never reaches). */
static void auto60_env(const MeleeOptions* o)
{
    (void) o;
    setenv("GXV_RENDER_SIZE", "960x544", 0);
    setenv("GXV_HUD_NATIVE", "1", 0);
    setenv("GXV_SHARPEN_CAS", "1", 0);
    setenv("GXV_AUTOQ", "0", 0);
#ifdef MELEE_HD_BACKEND_GXM
    /* Direct-GXM: hardware 2x/4x MSAA resolves in-tile directly to the display surface (0 ms present pass).
     * Keep EdgeAA for MSAA=Off (1x) or explicit GXV_EDGE_WITH_MSAA=1 override. */
    setenv("GXV_EDGE_WITH_MSAA", "0", 0);
#else
    setenv("GXV_EDGE_WITH_MSAA", "1", 0);
#endif
    setenv("MELEE_COSMETIC_DYN_30HZ", "0", 0);
    setenv("MELEE_REFRACT_GHOST", "0", 0);
    setenv("MELEE_4P_LEAN_SPEC", "0", 0);
}

/* Max Quality: what makes it differ from Auto 60 is (a) 4x multisampling unless the player picked a multisampling level of their own in
 * HD Settings (msaa_user: an explicit choice is never overridden) and (b) nothing may ever step down at run time (AutoQ off, fixed size),
 * so it is heavier on the GPU but steady.  Everything else is the full-quality set. */
static void max_quality_env(const MeleeOptions* o)
{
    setenv("GXV_RENDER_SIZE", "960x544", 0);
    setenv("GXV_HUD_NATIVE", "1", 0);
    setenv("GXV_SHARPEN_CAS", "1", 0);
    setenv("GXV_AUTOQ", "0", 0);
#ifdef MELEE_HD_BACKEND_GXM
    setenv("GXV_EDGE_WITH_MSAA", "0", 0);
#else
    setenv("GXV_EDGE_WITH_MSAA", "1", 0);
#endif
    setenv("MELEE_COSMETIC_DYN_30HZ", "0", 0);
    setenv("MELEE_REFRACT_GHOST", "0", 0);
    setenv("MELEE_4P_LEAN_SPEC", "0", 0);
    if (!o->msaa_user) setenv("GXV_RENDER_MSAA", "4", 0);   /* before the generic line below, which uses overwrite 0 */
}

/* The multisampling the renderer will really use (GXV_RENDER_MSAA after melee_options_gfx_env): 1, 2 or 4. */
int melee_options_effective_msaa(void)
{
    const char* v = getenv("GXV_RENDER_MSAA");
    const int s = v && *v ? atoi(v) : 2;
    return s >= 4 ? 4 : s >= 2 ? 2 : 1;
}

/* 4x multisampling in Auto 60: scenes start at 4x and go to 2x where that could cost the 60 (gxm/gxm_msaa_policy.h). Measured on a console with 1.4:
 * about 15 % more GPU time, 60 pictures a second on every stage tried with four CPUs and items on Very High. config.txt: MELEE_AUTO_4X=0 turns it off. */
#ifndef MELEE_AUTO_4X_DEFAULT
#define MELEE_AUTO_4X_DEFAULT 1
#endif
static int s_texture_pack;
void melee_options_note_texture_pack(int on) { s_texture_pack = on != 0; }   /* (HD textures need the memory 4x takes: 2x with them) */
int melee_options_auto_4x_on(void) { return !s_texture_pack && melee_cfg_int("MELEE_AUTO_4X", MELEE_AUTO_4X_DEFAULT) != 0; }
int melee_options_auto_4x(void)
{
    const MeleeOptions* o = melee_options_get();
    return effective_perf_mode(o) == 0 && melee_options_effective_msaa() == 2 && !o->msaa_user &&     /* (2x picked in HD Settings is 2x) */
           melee_options_auto_4x_on();
}

/* ml_gxm_set_autoq's argument: 1 = Auto 60 (4x only where it cannot cost the 60), 2 = Max Quality at 4x (held unless the scene is too heavy), 0 = the level is fixed. */
int melee_options_msaa_rules(void)
{
    const int perf = effective_perf_mode(melee_options_get()), ms = melee_options_effective_msaa();
    return perf == 0 && ms >= 2 ? 1 : perf == 1 && ms == 4 ? 2 : 0;
}

void melee_options_gfx_env(void)
{
    const MeleeOptions* o = melee_options_get();
    const int perf = effective_perf_mode(o);
    char buf[16];

    if (perf == 2) {
        /* Competitive Low-Lag: 960x544 1x + Direct Display (0 ms present), MELEE_LAG_GOV=2, MELEE_ASYNC_XFB=1 */
        setenv("GXV_RENDER_SIZE", "960x544", 0);
        setenv("GXV_RENDER_MSAA", "1", 0);
        setenv("GXV_EDGE_AA", "0", 0);
        setenv("GXV_EDGE_AA_NATIVE", "0", 0);
        setenv("GXV_DIRECT_DISPLAY", "1", 0);
        setenv("MELEE_LAG_GOV", "2", 0);
        setenv("MELEE_ASYNC_XFB", "1", 0);
        setenv("GXV_AUTOQ", "0", 0);
    } else if (perf == 1) {
        max_quality_env(o);
    } else {
        auto60_env(o);
    }

    setenv("GXV_RENDER_MSAA", o->msaa == 0 ? "1" : o->msaa == 1 ? "2" : "4", 0);
    setenv("GXV_EDGE_AA", o->edge_aa ? "1" : "0", 0);
    {
        const int idx = (o->edge_str >= 1 && o->edge_str <= 10 ? o->edge_str : 6) - 1;
        snprintf(buf, sizeof(buf), "%d", k_edge_threshold[idx]);
        setenv("GXV_EDGE_AA_THRESHOLD", buf, 0);
        snprintf(buf, sizeof(buf), "%d", k_fast_edge_threshold[idx]);
        setenv("GXV_PRESENT_FAST_EDGE", buf, 0);
    }
    setenv("GXV_ANISO", o->aniso == 0 ? "0" : o->aniso == 1 ? "2" : "3", 0);
    /* menu60 / fogcut (vgx_menu60.h, Dec 2026): flat screens (the menus: all-blended 2D layers) are classified, and their HSD draws that cannot reach
     * the fog get a fragment shader without the fog (exact: the same picture; ~40 % of the main menu's GPU time was the fog's per-pixel code). */
    setenv("GXV_MENU60", "4", 0);   /* bit 2: classify flat menu screens (no picture change); bit 0 (no edge smoothing on them) is a picture cut */
    setenv("GXV_FOGCUT", "3", 0);   /* 3: the menus' fog and colours as one cheap formula (at most 2/255 from the full one); 1: leave the fog out only where it adds nothing; 2 drops it from whole menu screens: haze gone, a hard seam */
    if (o->hud_native) setenv("GXV_HUD_NATIVE", "1", 0);
    {
        const char* ea = getenv("GXV_EDGE_AA");
        s_boot_perf = perf;
        s_boot_edge_aa = (ea && atoi(ea) != 0) ? 1 : 0;
    }
    /* one boot-level line (release logs keep it): the mode and what it resolved to */
    melee_vita_log_boot("[options] mode %s: render %s, MSAA %dx%s, edge smoothing %s, AutoQ %s, frame skip %s", perf == 2 ? "Low-Lag" : perf == 1 ? "Max Quality" : "Auto 60",
                        getenv("GXV_RENDER_SIZE") ? getenv("GXV_RENDER_SIZE") : "auto", melee_options_effective_msaa(),
                        perf == 1 && !o->msaa_user ? " (Max Quality default)" : "", s_boot_edge_aa ? "on" : "off",
                        getenv("GXV_AUTOQ") && atoi(getenv("GXV_AUTOQ")) != 0 ? "on" : "off", o->frame_skip ? "catch-up (keeps game speed)" : "off (slowdown)");
}

static int cfg_cache_mb_override(int* out)
{
    const char* v = melee_cfg_get("MELEE_CACHE_MB");
    if (!v) v = melee_cfg_get("cache_mb");
    if (!v || !*v) return 0;
    {
        char* end = NULL;
        long n = strtol(v, &end, 10);
        if (!end || end == v) return 0;
        while (*end == ' ' || *end == '\t') ++end;
        if (*end != '\0') return 0;
        if (n < 0) n = 0;
        if (n > 64) n = 64;
        *out = (int) n;
        return 1;
    }
}

int melee_options_cache_mb(void)
{
    int cfg_mb = 0;
    const MeleeOptions* o = melee_options_get();
    if (cfg_cache_mb_override(&cfg_mb)) return cfg_mb;
    return (int) o->cache_mb;
}

int melee_options_edge_live_ready(void)
{
    if (s_boot_edge_aa >= 0) return s_boot_perf != 2 && s_boot_edge_aa != 0;
    (void) melee_options_get();
    return s_boot_opts.performance_mode != 2 && s_boot_opts.edge_aa != 0;
}

void melee_cfg_set(const char* key, const char* value)
{
    for (int i = 0; i < s_cfg_count; ++i)
        if (!strcmp(s_cfg[i].key, key)) { snprintf(s_cfg[i].val, sizeof(s_cfg[i].val), "%s", value); return; }
    if (s_cfg_count >= CFG_MAX) return;
    snprintf(s_cfg[s_cfg_count].key, sizeof(s_cfg[0].key), "%s", key);
    snprintf(s_cfg[s_cfg_count].val, sizeof(s_cfg[0].val), "%s", value);
    ++s_cfg_count;
}

int melee_cfg_in_file(const char* key)
{
    for (int i = 0; i < s_cfg_count; ++i)
        if (!strcmp(s_cfg[i].key, key) && s_cfg[i].val[0] != '\0') return 1;
    return 0;
}

const char* melee_cfg_get(const char* key)
{
    /* an empty `KEY=` line counts as unset (Galaxy lesson): the environment / the default applies */
    for (int i = 0; i < s_cfg_count; ++i)
        if (!strcmp(s_cfg[i].key, key) && s_cfg[i].val[0] != '\0') return s_cfg[i].val;
    const char* e = getenv(key);
    return e && *e ? e : NULL;
}

int melee_cfg_int(const char* key, int fallback)
{
    const char* v = melee_cfg_get(key);
    if (!v || !*v) return fallback;
    char* end = NULL;
    long n = strtol(v, &end, 10);
    return end && end != v && !*end ? (int) n : fallback;
}

/* Retail player builds allow only safe user-facing config.txt keys so stray tester switches
 * (MELEE_DEBUG_VS, MELEE_EXIT_AFTER_FRAMES, MELEE_BOOT_SCENE, most GXV_*, sim overrides) cannot hijack play.
 * Every key documented in KNOWN-ISSUES.md "Recovery Switches" must be here (tests/options_release_test.c checks it).
 * Gameplay/simulation switches stay OUT on purpose (core3_anim, core3_dyn, fpu_fz, ...): a release build's simulation is the tested one. */
int melee_options_release_cfg_allowed(const char* key)
{
    static const char* const k_allow[] = {
        "cache_mb",
        "MELEE_CACHE_MB",
        "disc_root",
        "MELEE_PERF_MODE",
        "MELEE_PERFORMANCE_MODE",
        "MELEE_AUDIO_LATENCY_MS",
        "MELEE_AUDIO_LATENCY_MAX_MS",
        "MELEE_AUDIO_LATENCY_FIXED",
        "MELEE_AUDIO_GRAIN",
        "MELEE_ARM_MHZ",
        "MELEE_AUTO_4X",            /* options.c (melee_cfg_int): 4x smoothing in Auto 60: 0 = never, 1 = on */
        "MELEE_VITA_BUFFERS",
        "MELEE_TITLEART",
        "MELEE_BOOTUI",
        "MELEE_BOOT_HINT",
        "MELEE_KEEP_AWAKE",
        "MELEE_FLIP_GATE",          /* pace.c (melee_cfg_int): 1 = at most one new picture per refresh */
        "MELEE_MOVIE_AWAKE",
        "MELEE_ONLINE_AWAKE",
        "MELEE_ONLINE_IDLE_CAP_S",
        "MELEE_COMPILE_AWAKE",
        /* recovery switches (KNOWN-ISSUES.md): the fourth core, HD textures, clocks, the shader pack */
        "core3",                    /* vita_cores.cpp (melee_cfg_get): 0 = nothing on the fourth core, no probe */
        "GXV_CORE3",                /* same, Galaxy's name; also read by core_layout.h ReadSwitches through melee_cfg_get */
        "GXV_HDTEX",                /* vgx_hdtex.cpp reads getenv: put in the environment below */
        "GXV_VITA_CLOCKS",          /* clocks.c (melee_cfg_int): 0 = no clock requests at all */
        "GXV_CLOCK_KEEP",           /* clocks.c: 0 = do not re-apply the clocks after a resume */
        "GXV_PSVSHELL_AUTO",        /* clocks.c: 0 = do not auto-create a PSVshellPlus 500 MHz profile */
        "MELEE_SHADERPACK_OFF",     /* vgx_shaderpack_hd.cpp (melee_cfg_int) */
        "MELEE_SHADERPACK_MERGE",
        "GXV_ASYNC_SHADERS",        /* vgx_backend_gl.cpp (getenv): 1 = background shader worker, 0 = synchronous blocking compiles */
        "GXV_MISS_STANDIN",         /* vgx_backend_gl.cpp (getenv): 0 = skip waiting draws, 1 = look-alike, 2 = look-alike + opaque map pieces */
        "GXV_BE_PREP",              /* vgx_be_prep.inc (getenv): 0 = the fourth core does not prepare draws for the render thread */
        "GXV_FE_FAST",              /* vgx_fe_fast.inc (getenv): 0 = the front end makes every draw anew in every picture */
        "MELEE_DPREP",              /* draw_prep.c (getenv): 0 = fighters' matrices are not prepared on the fourth core */
        "GXV_NO_PLAY_COMPILE_STOP", /* vgx_backend_gl.cpp (getenv): 1 = defer in-play uncached compiles off the render thread, 0 = legacy blocking */
        "MELEE_SAFE_START",         /* launch_guard.c: 1 = this start is a Safe Start, 0 = no launch guard */
        "MELEE_MODS",               /* disc.c: 0 = skip scanning mods/ and overlay/ (Safe Start / manual bypass) */
    };
    if (key == NULL) return 0;
    for (size_t i = 0; i < sizeof(k_allow) / sizeof(k_allow[0]); ++i)
        if (strcmp(key, k_allow[i]) == 0) return 1;
    return 0;
}

/* The allowed keys that a release build also puts in the environment, because their reader uses getenv() (vgx) rather than melee_cfg_get.
 * An explicit list, never a prefix: the release environment holds exactly these.  (The others are answered from the config table by
 * melee_cfg_get, which also falls back to getenv.) */
int melee_options_release_cfg_env(const char* key)
{
    static const char* const k_env[] = {
        "GXV_HDTEX",
        "GXV_BE_PREP",
        "GXV_FE_FAST",
        "MELEE_DPREP",
        "GXV_CORE3",
        "GXV_VITA_CLOCKS",
        "GXV_CLOCK_KEEP",
        "MELEE_SHADERPACK_OFF",
        "MELEE_SHADERPACK_MERGE",
        "GXV_ASYNC_SHADERS",
        "GXV_MISS_STANDIN",
        "GXV_NO_PLAY_COMPILE_STOP",
    };
    if (key == NULL || !melee_options_release_cfg_allowed(key)) return 0;
    for (size_t i = 0; i < sizeof(k_env) / sizeof(k_env[0]); ++i)
        if (strcmp(key, k_env[i]) == 0) return 1;
    return 0;
}

/* The config.txt reader's mode: release (allow-list + explicit environment list) or test (every key; MELEE_* / GXV_* / MLH_* to the environment).
 * MELEE_OPTIONS_FORCE_RELEASE_CFG lets the host test run the release path in a test build. */
#if (defined(MELEE_VITA_RELEASE) && !defined(MELEE_VITA_RENDER_TRACE)) || defined(MELEE_OPTIONS_FORCE_RELEASE_CFG)
#define MELEE_OPTIONS_RELEASE_CFG 1
#else
#define MELEE_OPTIONS_RELEASE_CFG 0
#endif

#ifndef MELEE_OPTIONS_CONFIG_PATH
#define MELEE_OPTIONS_CONFIG_PATH MELEE_HD_CONFIG_TXT
#endif

static void load_config_txt(void)
{
    FILE* f = fopen(MELEE_OPTIONS_CONFIG_PATH, "r");
    char line[256];
    if (!f) return;
    s_cfg_loaded = 1;
    while (fgets(line, sizeof(line), f)) {
        char* eq;
        char* nl = strpbrk(line, "\r\n");
        if (!nl && !feof(f)) {
            int ch;
            while ((ch = fgetc(f)) != EOF && ch != '\n') {}
            continue;
        }
        if (nl) *nl = 0;
        if (line[0] == '#' || line[0] == '\0') continue;
        eq = strchr(line, '=');
        if (!eq || eq == line) continue;
        *eq = 0;
#if MELEE_OPTIONS_RELEASE_CFG
        if (!melee_options_release_cfg_allowed(line)) continue;
        melee_cfg_set(line, eq + 1);
        if (melee_options_release_cfg_env(line) && eq[1] != '\0') setenv(line, eq + 1, 1);   /* `KEY=` = unset */
#else
        melee_cfg_set(line, eq + 1);
        /* MELEE_* keys are also the game's own getenv switches (GXV_* / GXM_* the renderer's, MLH_* the net layer's):
         * the console has no environment, so a test config.txt provides it */
        if ((!strncmp(line, "MELEE_", 6) || !strncmp(line, "GXV_", 4) || !strncmp(line, "GXM_", 4) || !strncmp(line, "MLH_", 4) || !strncmp(line, "HDNET_", 6) || !strncmp(line, "HDSVC_", 6)) && eq[1] != '\0')   /* `KEY=` = unset */
            setenv(line, eq + 1, 1);
        if (!strcmp(line, "MELEE_HTTPS_SELFTEST"))
            setenv("MLH_NET_SELFTEST", eq + 1, 0);
#endif
    }
    fclose(f);
}

/* env_wrap.cpp (envcache): defined only when the link line has the getenv/setenv/unsetenv/putenv wraps; a weak reference does not pull it in otherwise */
extern void melee_envcache_report(char* out, unsigned size) __attribute__((weak));

#define OPT_DAMAGED 2   /* beside MELEE_READ_OK / ABSENT / CANNOT */
static int s_unread;       /* the card did not give settings.bin: nothing is written until it was read */
static int s_older;        /* the settings come from .bak: the player is told (melee_options_report) */
static int s_restore_bak;   /* settings.bin is missing and s_opts came from .bak */

static int load_options_file(const char* path, MeleeOptions* dst)
{
    uint8_t raw[sizeof(OptFile)];
    uint32_t magic = 0, version = 0;
    long long size = 0;
    const int r = melee_read3(path, raw, sizeof(raw), &size);
    if (r != MELEE_READ_OK) return r;
    if (size < (long long) sizeof(OptFileV3)) return OPT_DAMAGED;
    memcpy(&magic, raw, 4);
    memcpy(&version, raw + 4, 4);
    if (magic != OPT_MAGIC) return OPT_DAMAGED;
    if (version == OPT_VERSION) {
        OptFile f;
        if (size < (long long) sizeof(OptFile)) return OPT_DAMAGED;
        memcpy(&f, raw, sizeof(f));
        if (f.check != check_of(&f)) return OPT_DAMAGED;
        *dst = f.opts;
        return MELEE_READ_OK;
    }
    if (version == 3u || version == 2u || version == 1u) {
        OptFileV3 f3;
        memcpy(&f3, raw, sizeof(f3));
        if (f3.check != check_bytes(f3.opts, sizeof(f3.opts), f3.version)) return OPT_DAMAGED;
        melee_options_defaults(dst);
        memcpy(dst, f3.opts, OPT_V3_LEGACY_FIELDS);
        v4_defaults(dst);
        if (version == 2u) {
            /* v1.0.0's settings.bin: msaa_user did not exist (zero byte); keep player's MSAA as explicit choice. */
            dst->msaa_user = 1;
        } else if (version == 1u) {
            /* settings.bin v1 (before controls options): keep what it holds, controls take defaults. */
            controls_defaults(dst);
            dst->msaa_user = 1;
        }
        return MELEE_READ_OK;
    }
    return OPT_DAMAGED;
}

/* Fills s_opts (which holds the defaults) from settings.bin, a complete .tmp (newer) or .bak.  MELEE_READ_CANNOT changes nothing, on the card or in s_opts. */
static int read_settings(void)
{
    char tmp[sizeof(MELEE_HD_SETTINGS) + 8], bak[sizeof(MELEE_HD_SETTINGS) + 8];
    MeleeOptions main_o, tmp_o, bak_o;
    int p, t, b, step = 0;
    snprintf(tmp, sizeof(tmp), "%s.tmp", MELEE_HD_SETTINGS);
    snprintf(bak, sizeof(bak), "%s.bak", MELEE_HD_SETTINGS);
    for (;;) {
        p = load_options_file(MELEE_HD_SETTINGS, &main_o);
        if (p == MELEE_READ_OK) { s_opts = main_o; return MELEE_READ_OK; }
        t = load_options_file(tmp, &tmp_o);
        b = load_options_file(bak, &bak_o);
        if (p != MELEE_READ_CANNOT && t != MELEE_READ_CANNOT && b != MELEE_READ_CANNOT) break;
        if (!melee_read3_wait(&step)) return MELEE_READ_CANNOT;
    }
    if (t == MELEE_READ_OK) {
        s_opts = tmp_o;
        if (p == MELEE_READ_ABSENT) (void) melee_safe_rename(tmp, MELEE_HD_SETTINGS);
        melee_vita_log_warn("options: restored %s from an interrupted save (.tmp)", MELEE_HD_SETTINGS);
    } else if (b == MELEE_READ_OK) {
        s_opts = bak_o;
        s_older = 1;
        s_restore_bak = p == MELEE_READ_ABSENT;   /* put in place after the player has said yes: Exit leaves the files as they are */
        melee_vita_log_warn("options: restored %s from its backup (.bak)", MELEE_HD_SETTINGS);
    }
    return MELEE_READ_OK;
}

/* Once the error screen exists (main.c): tell the player about a settings file that could not be read, or an older one that is in use. */
void melee_options_report(void)
{
    int asks = 0;
    while (s_unread) {
        if (!melee_read3_ask(BUI_ERR_SAVE_READ, MELEE_HD_SETTINGS, &asks)) return;   /* (defaults for this run; the file stays) */
        melee_options_defaults(&s_opts);
        if (read_settings() == MELEE_READ_OK) {
            int cfg_mb = 0;
            s_unread = 0;
            sanitize(&s_opts);
            /* RISK 7 recovery: if config.txt was also unreadable at boot, re-load it now so cache_mb and recovery switches take effect. */
            if (!s_cfg_loaded) load_config_txt();
            if (cfg_cache_mb_override(&cfg_mb)) {
                melee_vita_log_info("disc cache: config.txt override cache_mb=%d MiB after settings recovery (runtime only; settings.bin untouched)", cfg_mb);
            } else {
                melee_vita_log_info("disc cache: recovered settings.bin cache_mb=%u MiB", (unsigned) s_opts.cache_mb);
            }
            s_boot_opts = s_opts;
        }
    }
    if (s_older) {
        s_older = 0;
        asks = 0;
        if (melee_read3_ask(BUI_ERR_SAVE_OLDER, MELEE_HD_SETTINGS, &asks) && s_restore_bak && mio_size(MELEE_HD_SETTINGS) < 0) {
            char bak[sizeof(MELEE_HD_SETTINGS) + 8];
            snprintf(bak, sizeof(bak), "%s.bak", MELEE_HD_SETTINGS);
            (void) melee_safe_rename(bak, MELEE_HD_SETTINGS);
        }
        s_restore_bak = 0;
    }
}

void melee_options_load(void)
{
    /* Once per process.  main(), melee_vita_platform_init() and DVDInit() each called this: the second and third calls re-read config.txt and re-ran
     * setenv() (flushing the getenv cache: envcache 60 -> 119 -> 191 entries) after the renderer threads were already reading the environment. */
    if (s_loaded) return;
    melee_options_defaults(&s_opts);
    mio_mkdir(MELEE_HD_ROOT);
    s_unread = read_settings() == MELEE_READ_CANNOT;
    if (s_unread) melee_vita_log_err("options: %s cannot be read; defaults for now, the file is left as it is", MELEE_HD_SETTINGS);
    sanitize(&s_opts);
    load_config_txt();
    {
        int cfg_mb = 0;
        if (cfg_cache_mb_override(&cfg_mb)) {
            melee_vita_log_info("disc cache: config.txt override cache_mb=%d MiB (runtime only; settings.bin untouched)", cfg_mb);
        }
    }
    s_boot_opts = s_opts;
    /* Galaxy 3.1.2's generic vgx speed switches (vgx/include/port/melee_vgx_defaults.h): setenv(..., 0), so config.txt's GXV_* lines win; MELEE_VGX_DEFAULTS=0 = none */
    melee_vgx_defaults();
    melee_vita_log_info("vgx defaults: MELEE_VGX_DEFAULTS=%s (groups: 1 front end, 2 back end, 4 shadow/EFB, 8 Vita GL, 16, 32, 256; default 319)", getenv("MELEE_VGX_DEFAULTS") ? getenv("MELEE_VGX_DEFAULTS") : "unset");
    /* Galaxy 3.1.2 ships GXV_ENVCACHE=1 (getenv answered from a table while the environment is unchanged); it acts only with the link wraps (env_wrap.cpp).
     * config.txt's own GXV_ENVCACHE=0 wins. */
    setenv("GXV_ENVCACHE", "1", 0);
    if (melee_envcache_report) {
        char line[160];
        melee_envcache_report(line, sizeof(line));
        melee_vita_log_info("%s", line);
    }
    s_loaded = 1;
}

/* the platform's live hooks (widescreen.c; vgx_backend_gl/gxm live edge AA; netcode delay & drain — weak so unit tests link) */
extern void pc_widescreen_set_mode(int mode);
extern void vgx_set_edge_aa_live(int on, int strength_1_to_10) __attribute__((weak));
extern void pc_net_set_manual_delay(int frames) __attribute__((weak));
extern void melee_vita_set_low_lag_drain(int on) __attribute__((weak));

void melee_options_apply(void)
{
    pc_widescreen_set_mode(s_opts.widescreen);
    if (vgx_set_edge_aa_live && melee_options_edge_live_ready()) {
        if (s_edge_live_pushed || s_opts.edge_aa != s_boot_opts.edge_aa || s_opts.edge_str != s_boot_opts.edge_str) {
            vgx_set_edge_aa_live(s_opts.edge_aa ? 1 : 0, (int) s_opts.edge_str);
            s_edge_live_pushed = 1;
        }
    }
    if (pc_net_set_manual_delay != NULL) pc_net_set_manual_delay((int) s_opts.net_delay);
    if (melee_vita_set_low_lag_drain != NULL) melee_vita_set_low_lag_drain(s_opts.low_lag_drain != 0 ? 1 : 0);
}

const MeleeOptions* melee_options_get(void)
{
    if (!s_loaded) melee_options_load();
    return &s_opts;
}

void melee_options_set(const MeleeOptions* value)
{
    OptFile f;
    const uint8_t prev_msaa = s_opts.msaa, prev_msaa_user = s_opts.msaa_user;
    s_opts = *value;
    /* The player's own multisampling choice (Max Quality keeps it).  HD Settings copies the whole struct, so the stored flag comes back as
     * it was; the first change of msaa sets it; a struct with the flag cleared by a defaults reset (melee_options_defaults) clears it. */
    s_opts.msaa_user = value->msaa_user ? 1 : (value->msaa != prev_msaa && !prev_msaa_user) ? 1 : 0;
    sanitize(&s_opts);
    memset(&f, 0, sizeof(f));
    f.magic = OPT_MAGIC;
    f.version = OPT_VERSION;
    f.opts = s_opts;
    f.check = check_of(&f);
    mio_mkdir(MELEE_HD_ROOT);
    if (s_unread) return;   /* defaults plus one change must not replace the settings nobody could read */
    (void) melee_safe_write_file(MELEE_HD_SETTINGS, &f, sizeof(f));
}

/* Online: the room's gameplay options replace the local ones for the length of a match (never written to settings.bin). */
static int s_net_lock = 0, s_net_ucf = 1, s_net_frozen_stadium = 0, s_net_unlock_all = 0;
extern void melee_vita_widescreen_sim_lock(int wide) __attribute__((weak)); /* widescreen.c; absent in the platform host tests */

void melee_options_net_lock(int ucf, int widescreen_wide, int frozen_stadium, int unlock_all)
{
    s_net_lock = 1;
    s_net_ucf = ucf != 0;
    s_net_frozen_stadium = frozen_stadium != 0;
    s_net_unlock_all = unlock_all != 0;
    if (melee_vita_widescreen_sim_lock) melee_vita_widescreen_sim_lock(widescreen_wide != 0);
}

void melee_options_net_unlock(void)
{
    s_net_lock = 0;
    if (melee_vita_widescreen_sim_lock) melee_vita_widescreen_sim_lock(-1);
}

int melee_options_net_locked(void)
{
    return s_net_lock;
}

bool melee_vita_touch_menus(void) { return melee_options_get()->touch_off == 0; }

int melee_options_ucf_enabled(void)
{
    return s_net_lock ? s_net_ucf : melee_options_get()->ucf != 0;
}

int melee_options_frozen_stadium_enabled(void)
{
    return s_net_lock ? s_net_frozen_stadium : melee_options_get()->frozen_stadium != 0;
}

int melee_options_unlock_all_enabled(void)
{
    return s_net_lock ? s_net_unlock_all : melee_options_get()->unlock_all != 0;
}

extern bool pc_net_active(void) __attribute__((weak));
extern bool pc_net_deterministic(void) __attribute__((weak));

static int options_net_active(void)
{
    return s_net_lock != 0 ||
           (pc_net_active != NULL && pc_net_active()) ||
           (pc_net_deterministic != NULL && pc_net_deterministic());
}

int melee_options_stick_curve(void) { return (int) melee_options_get()->stick_curve; }
int melee_options_cstick_deadzone(void) { return (int) melee_options_get()->cstick_deadzone; }
int melee_options_cstick_reach(void) { return (int) melee_options_get()->cstick_reach; }
int melee_options_stick_diag_notch(void) { return (int) melee_options_get()->stick_diag_notch; }
int melee_options_trigger_mode(void) { return (int) melee_options_get()->trigger_mode; }
int melee_options_trigger_hard_press(void) { return (int) melee_options_get()->trigger_hard_press; }
int melee_options_rear_debounce(void) { return (int) melee_options_get()->rear_debounce; }
int melee_options_extra_pads(void) { return (int) melee_options_get()->extra_pads; }
int melee_options_tap_jump(void) { return options_net_active() ? 1 : (melee_options_get()->tap_jump != 0); }
int melee_options_rstick_mode(void) { return options_net_active() ? 0 : (int) melee_options_get()->rstick_mode; }
int melee_options_net_delay(void) { return (int) melee_options_get()->net_delay; }
void melee_options_sync_net_delay(int delay)
{
    MeleeOptions next;
    if (delay < 0) delay = 0;
    if (delay > 6) delay = 6;
    next = *melee_options_get();
    if (next.net_delay == (uint8_t) delay) return;
    next.net_delay = (uint8_t) delay;
    melee_options_set(&next);
}
int melee_options_low_lag_drain(void) { return melee_options_get()->low_lag_drain != 0; }
int melee_options_shield_jump_grab(void) { return (int) melee_options_get()->shield_jump_grab; }
