/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Keep-awake policy (ported from Galaxy's platform/include/port/keep_awake.h, same rules, C and platform-free so tests/keep_awake_test.c runs it).
 *
 * VitaOS silently suspends a foreground app ~15.2-15.5 s after the last real controller press unless the app calls
 * sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT): the whole process stops with no crash dump (Melee HD's watchdog thread stops too).
 * An unattended run (a tester with vitacompanion, screen off) hits that after 15 s: that, not a vblank wait, was the "freeze after screen off".
 * The policy ticks (1 Hz, glue in pace.c) for: an explicit switch or a test run, a movie, the first pictures / boot loading, a shader compile.
 * An offline match holds off auto-suspend for 10 minutes without input.  It NEVER ticks on a fatal-error screen or while Settings is open, and never for an idle player in menus or pause: the console must
 * still sleep for a person. */
#ifndef MELEE_HD_VITA_KEEP_AWAKE_H
#define MELEE_HD_VITA_KEEP_AWAKE_H

#include <stdint.h>

typedef struct MeleeKeepAwakeState {
    int fatal_shown;       /* a fatal-error screen is up: never hold the screen awake */
    int settings_open;     /* the options page is open: normal dim / sleep */
    int flag;              /* MELEE_KEEP_AWAKE=1, or unset with MELEE_BOOT_SCENE / MELEE_DEBUG_VS (a test run); resolved by melee_keep_awake_flag() */
    int in_movie;          /* a movie picture was shown within the last 2 s (and MELEE_MOVIE_AWAKE is not 0) */
    int compile_awake;     /* MELEE_COMPILE_AWAKE (default 1); 0 turns the boot / compile reasons off */
    int boot_loading;      /* boot is still loading */
    int boot_stalled;      /* boot declared hung (stop ticking so the console can sleep) */
    uint64_t frames;       /* pictures presented so far (< 2: the first ones are still arriving) */
    int shader_compiling;  /* a shader is compiling */
    int online_active;     /* active online room / queue / spectate / LAN wait (already idle-capped by caller) */
    int match_active;      /* an offline match is running, not paused (already idle-capped by caller) */
} MeleeKeepAwakeState;

typedef enum { MELEE_KA_NONE = 0, MELEE_KA_FLAG, MELEE_KA_MOVIE, MELEE_KA_BOOT_OR_COMPILE, MELEE_KA_ONLINE, MELEE_KA_MATCH } MeleeKeepAwakeReason;

static inline MeleeKeepAwakeReason melee_keep_awake_reason(const MeleeKeepAwakeState* s)
{
    if (s->fatal_shown || s->settings_open) return MELEE_KA_NONE;
    if (s->flag) return MELEE_KA_FLAG;
    if (s->in_movie) return MELEE_KA_MOVIE;
    if (s->compile_awake && !s->boot_stalled && (s->boot_loading || s->frames < 2u || s->shader_compiling)) return MELEE_KA_BOOT_OR_COMPILE;
    if (s->online_active) return MELEE_KA_ONLINE;
    if (s->match_active) return MELEE_KA_MATCH;   /* (like online: the screen may still dim) */
    return MELEE_KA_NONE;
}

/* 1 = full bright tick (SCE_KERNEL_POWER_TICK_DEFAULT: harness/flag or movie playback);
 * 0 = OLED-safe disable-auto-suspend only (SCE_KERNEL_POWER_TICK_DISABLE_AUTO_SUSPEND: boot/compile/online wait so screen can still dim). */
static inline int melee_keep_awake_full_bright(MeleeKeepAwakeReason r)
{
    return r == MELEE_KA_FLAG || r == MELEE_KA_MOVIE;
}

/* Idle cap for online wait/spectate: returns 1 while online_want is nonzero and idle time has not exceeded cap_us (0 = uncapped). */
static inline int melee_keep_awake_online_wanted(int online_want, uint64_t now_us, uint64_t last_input_us, uint64_t cap_us)
{
    if (!online_want) return 0;
    if (cap_us == 0u) return 1;
    return now_us <= last_input_us || (now_us - last_input_us) < cap_us;
}

/* The flag from the config values (NULL = unset): an explicit 0/1 wins; unset means "on" for a test run (a boot scene or the debug VS shortcut). */
static inline int melee_keep_awake_flag(const char* keep_awake, const char* boot_scene, const char* debug_vs)
{
    if (keep_awake && *keep_awake) return keep_awake[0] != '0';
    return (boot_scene && *boot_scene) || (debug_vs && *debug_vs);
}

#endif
