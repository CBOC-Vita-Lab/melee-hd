/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Launch Guard / Safe Start: see launch_guard.h. */
#include "launch_guard.h"
#include "vita_options.h"
#include "vita_paths.h"
#include "vita_io.h"
#include "vita_log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifdef __vita__
#include <psp2/kernel/processmgr.h>
#define GUARD_NOW_US() ((uint64_t) sceKernelGetProcessTimeWide())
#else
uint64_t melee_launch_guard_test_us;   /* tests/launch_guard_test.c sets the time */
#define GUARD_NOW_US() (melee_launch_guard_test_us)
#endif

#ifndef MELEE_HD_LAUNCH_GUARD_FILE
#define MELEE_HD_LAUNCH_GUARD_FILE MELEE_HD_ROOT "/launch_guard.txt"
#endif

static int s_previous = -1;
static int s_mode = MELEE_LAUNCH_NORMAL;
static volatile int s_armed;
static int s_count, s_held; /* the count this start wrote; held: an error screen is waiting for the player */
static unsigned s_frames;
static uint64_t s_last_frame_us; /* when the last picture was shown, while armed */
static char s_detail[200];

static const char* const k_safe[][2] = {
    { "GXV_KUBRIDGE", "0" },     { "GXV_VGL_STREAM_CACHED", "0" }, { "GXV_FAST_TLS", "0" },       { "GXV_CORE3", "0" },
    { "MELEE_CORE3_ANIM", "2" }, { "GXV_SPLIT", "0" },             { "GXV_ATOC", "0" },           { "GXV_HDTEX", "0" },
    { "MELEE_TITLEART", "0" },   { "MELEE_ARM_MHZ", "444" },       { "GXV_VGL_LOADFROM", "0" },   { "GXV_BE_UPF", "0" },
    { "GXV_BE_PLANPF", "0" },    { "GXV_LATEDIRECT_MEMO", "0" },
    /* (Galaxy 3.2 / 3.2.3 Safe Mode list) the background shader compiler and the optional vitaGL paths */
    { "GXV_ASYNC_SHADERS", "0" },   { "GXV_MISS_STANDIN", "0" },    { "GXV_VGL_PRECOMP", "0" },    { "GXV_VGL_STATE_CACHE", "0" },
    { "GXV_VGL_LAZYCLEAR", "0" },   { "GXV_VGL_WRCOPY", "0" },      { "GXV_VGL_TEXCOPY_DMA", "0" },{ "GXV_VGL_TILED_RT", "0" },
    { "GXV_VGL_TILED_DEPTH", "0" }, { "GXV_VGL_FBO_KEEP", "0" },    { "GXV_VGL_RT_POOL", "0" },    { "GXV_VGL_RING_MEM_CDRAM", "0" },
    { "GXV_STATIC_ARENA", "0" },
    /* 1.0: work moved to the fourth core, the pictures drawn before a match, the menus' folded fog */
    { "GXV_BE_PREP", "0" }, { "MELEE_DPREP", "0" }, { "MELEE_MATRK", "0" }, { "GXV_PREWARM", "0" }, { "GXV_FOGCUT", "1" },
    /* 1.0: draws kept from picture to picture, the tables behind them in drawing order */
    { "GXV_FE_FAST", "0" }, { "GXV_FE_ORDER", "0" },
    /* 1.2: drop-in mods/ and overlay/ folder bypass so corrupt mods never trap the console */
    { "MELEE_MODS", "0" },
};

int melee_launch_guard_previous(void)
{
    if (s_previous < 0) {
        char text[32];
        FILE* f = fopen(MELEE_HD_LAUNCH_GUARD_FILE, "r");
        s_previous = 0;
        if (f != NULL) {
            if (fgets(text, sizeof text, f) != NULL) {
                const long v = strtol(text, NULL, 10);
                s_previous = v < 0 ? 0 : v > 99 ? 99 : (int) v;
            }
            fclose(f);
        }
    }
    return s_previous;
}

int melee_launch_guard_decide(int previous, int lr_held, int cfg_safe)
{
    if (cfg_safe == 0) return MELEE_LAUNCH_OFF;
    if (cfg_safe == 1 || lr_held) return MELEE_LAUNCH_SAFE;
    if (previous <= 0) return MELEE_LAUNCH_NORMAL;
    return previous <= MELEE_LAUNCH_GUARD_SAFE_MAX ? MELEE_LAUNCH_SAFE : MELEE_LAUNCH_GAVE_UP;
}

static void write_count(int count)
{
    char text[16];
    const int n = snprintf(text, sizeof text, "%d\n", count);
    FILE* f;
    mio_mkdir(MELEE_HD_ROOT);
    f = fopen(MELEE_HD_LAUNCH_GUARD_FILE, "w");
    if (f == NULL) return;
    if (n > 0) fwrite(text, 1, (size_t) n, f);
    fclose(f);
}

int melee_launch_guard_begin(int lr_held)
{
    const char* cfg = melee_cfg_get("MELEE_SAFE_START");   /* (melee_cfg_get: an empty value counts as unset) */
    const int cfg_safe = cfg ? (atoi(cfg) != 0 ? 1 : 0) : -1;
    const int previous = melee_launch_guard_previous();
    char applied[640] = "", kept[640] = "";
    size_t i;
    s_mode = melee_launch_guard_decide(previous, lr_held, cfg_safe);
    if (s_mode != MELEE_LAUNCH_OFF) {
        s_count = previous < 99 ? previous + 1 : 99;
        write_count(s_count);   /* armed: removed after the first pictures */
        __atomic_store_n(&s_armed, 1, __ATOMIC_RELEASE);
    }
    if (s_mode == MELEE_LAUNCH_SAFE) {
        for (i = 0; i < sizeof k_safe / sizeof k_safe[0]; ++i) {
            /* Only the player's config.txt keeps a key during automatic Safe Start.  The environment does not:
             * melee_vgx_defaults() has already put its own values there (GXV_ASYNC_SHADERS=1 among them), and Safe Start
             * has to win over those.  When the player explicitly holds L+R at boot (emergency Safe Start), MELEE_MODS and
             * GXV_HDTEX are ALWAYS bypassed in memory (config.txt on disk is never rewritten) so a broken mod or HD
             * texture pack cannot trap the console. */
            const int force_bypass = lr_held != 0 &&
                                     (strcmp(k_safe[i][0], "MELEE_MODS") == 0 || strcmp(k_safe[i][0], "GXV_HDTEX") == 0);
            char* list = (!force_bypass && melee_cfg_in_file(k_safe[i][0])) ? kept : applied;
            const size_t have = strlen(list);
            if (list == applied) {
                if (force_bypass) melee_cfg_set(k_safe[i][0], k_safe[i][1]);
                setenv(k_safe[i][0], k_safe[i][1], 1);
            }
            if (have + 1u < sizeof applied)
                snprintf(list + have, sizeof applied - have, "%s%s", have ? " " : "", k_safe[i][0]);
        }
        snprintf(s_detail, sizeof s_detail, "%s; off this time: HD textures, mods, fourth core, kubridge, overclock (444 MHz) and more",
                 lr_held ? "L+R held at start (mods & HD textures bypassed)"
                         : cfg_safe == 1 ? "MELEE_SAFE_START=1 in config.txt"
                                         : "the last start did not finish");
    }
    melee_vita_log_boot("[guard] launch guard: previous unfinished starts %d, L+R %s, MELEE_SAFE_START %s -> %s%s%s%s%s", previous, lr_held ? "held" : "no",
                        cfg ? cfg : "unset",
                        s_mode == MELEE_LAUNCH_SAFE ? "SAFE START" : s_mode == MELEE_LAUNCH_GAVE_UP ? "normal (gave up after repeated failures)"
                                                     : s_mode == MELEE_LAUNCH_OFF ? "guard off" : "normal",
                        applied[0] ? "; set: " : "", applied, kept[0] ? "; kept from config.txt: " : "", kept);
    return s_mode;
}

int melee_launch_guard_mode(void) { return s_mode; }
const char* melee_launch_guard_detail(void) { return s_detail; }

void melee_launch_guard_frame(void)
{
    if (!__atomic_load_n(&s_armed, __ATOMIC_ACQUIRE)) return;
    __atomic_store_n(&s_last_frame_us, GUARD_NOW_US(), __ATOMIC_RELAXED);
    if (__atomic_add_fetch(&s_frames, 1u, __ATOMIC_RELAXED) != MELEE_LAUNCH_GUARD_CLEAR_FRAMES) return;
    if (!__atomic_exchange_n(&s_armed, 0, __ATOMIC_ACQ_REL)) return;
    remove(MELEE_HD_LAUNCH_GUARD_FILE);   /* one small syscall, once */
    melee_vita_log_boot("[guard] %u pictures shown: this start counts as good", MELEE_LAUNCH_GUARD_CLEAR_FRAMES);
}

void melee_launch_guard_hold(int on)
{
    if (on) {
        if (!__atomic_exchange_n(&s_armed, 0, __ATOMIC_ACQ_REL)) return;
        s_held = 1;
        remove(MELEE_HD_LAUNCH_GUARD_FILE);
    } else if (s_held) {
        s_held = 0;
        write_count(s_count);
        __atomic_store_n(&s_armed, 1, __ATOMIC_RELEASE);
    }
}

void melee_launch_guard_suspend(void)
{
    const uint64_t last = __atomic_load_n(&s_last_frame_us, __ATOMIC_RELAXED);
    if (__atomic_load_n(&s_frames, __ATOMIC_RELAXED) < MELEE_LAUNCH_GUARD_RUNNING_FRAMES) return;
    if (GUARD_NOW_US() - last > 2000000u) return;
    melee_launch_guard_disarm();
}

void melee_launch_guard_disarm(void)
{
    s_held = 0;
    if (!__atomic_exchange_n(&s_armed, 0, __ATOMIC_ACQ_REL)) return;
    remove(MELEE_HD_LAUNCH_GUARD_FILE);
    melee_vita_log_boot("[guard] deliberate exit: this start is not counted as unfinished");
}
