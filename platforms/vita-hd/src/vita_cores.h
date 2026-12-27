/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Thread placement for Melee HD on the PS Vita: one table (see docs/CORES.md), used by every thread of the platform layer and by the
 * renderer's host (vgx front end / back end ask for their role here instead of choosing a core themselves).
 *
 *   core 0  game thread (the decomp's melee_main loop, HSD, GX FIFO writes) and nothing else with real work
 *   core 1  vgx back end: vitaGL submit / GXM, the render thread
 *   core 2  vgx front end: FIFO parse, state, display-list cache, vertex decode
 *   core 3  (CapUnlocker, only when proven) audio mixer + audio output, THP / movie decode; the disc reader only when asked for (config.txt)
 *   no core 3: the same threads share cores 1+2 ("helpers") at priorities that keep them out of the render path's way.
 * Policy lives in vgx/include/port/core_layout.h (Galaxy 3.1.2, Unlicense); this file only adds Melee's roles. */
#ifndef MELEE_HD_VITA_CORES_H
#define MELEE_HD_VITA_CORES_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum MeleeRole {
    MELEE_ROLE_GAME = 0,       /* main thread */
    MELEE_ROLE_VGX_FRONT,      /* vgx front end (GX FIFO parse) */
    MELEE_ROLE_VGX_BACK,       /* vgx back end (vitaGL submit, present) */
    MELEE_ROLE_VGX_FINISH,     /* vgx front end finishing thread (GXV_SPLIT); core 3 only with core3_split=1 */
    MELEE_ROLE_AUDIO_MIX,      /* AX voice mixer */
    MELEE_ROLE_AUDIO_OUT,      /* SceAudioOut feeder */
    MELEE_ROLE_DVD,            /* disc reader + RAM cache preloader */
    MELEE_ROLE_MOVIE_READ,     /* MTH/THP packet reader */
    MELEE_ROLE_MOVIE_DECODE,   /* hardware JPEG / THP decode worker */
    MELEE_ROLE_CLOCK,          /* tiny high-priority clocks (retrace clock, pad poll) */
    MELEE_ROLE_HELPER,         /* everything else (card IO, logging) */
    MELEE_ROLE_SKIN,           /* envelope/skin matrix worker (src/sysdolphin/baselib/skin_worker.c): ~0.1-1 ms bursts per frame, due before the draw */
    MELEE_ROLE_VGX_FE2,        /* vgx's second front-end worker "B" (GXV_FE_TWOCORE=1|2): core by config fe2_core=3|2|1 (default 3, the fourth core), below every other thread */
    MELEE_ROLE_COUNT
} MeleeRole;

/* Once, early in main (before any thread of the table is created).  Reads config.txt switches, does NOT probe core 3 yet. */
void melee_cores_init(void);

/* The affinity mask for sceKernelCreateThread (user cores only: 0x10000 core0, 0x20000 core1, 0x40000 core2) and the priority to create it
 * with (relative, 0x10000100 + offset; lower is more urgent).  A thread whose role may use core 3 calls melee_cores_place_self first thing. */
int melee_cores_mask(MeleeRole role);
int melee_cores_priority(MeleeRole role);
/* config.txt prio_<role> (absolute 0x40..0xBF, test builds), 0 when unset: for threads that set their priority after they start (vgx threads). */
int melee_cores_priority_override(MeleeRole role);

/* Called by the thread itself at its start.  Roles that use the fourth core ask for it (one proof per process, cached); the call keeps the
 * core only when the kernel accepted it AND the mask reads back (port::cores::PlaceOnSystemCore), otherwise the thread goes back to
 * melee_cores_mask(role).  Returns the mask the thread has afterwards (0 = left as created). */
int melee_cores_place_self(MeleeRole role);

/* 1 once the probe proved the fourth core; 0 before the probe or when not available.  The probe runs on first use by a role that wants it. */
int melee_cores_fourth_available(void);
/* 1 when the fourth core is proven usable, running the probe now when no role has run it yet (blocks for the probe: up to ~1 s on a launch that
 * keeps the core busy); 0 when it is not, or nothing may use it (core3=0, GXV_STOCK_SIM).  For the Frame Rate's Auto decision (pace.c). */
int melee_cores_fourth_usable(void);
/* Whether a role will ask for the fourth core (switch on), proven or not.  For logs and tests. */
int melee_cores_role_wants_core3(MeleeRole role);
const char* melee_cores_role_name(MeleeRole role);
/* One line per role into the log: "role mask prio core3". */
void melee_cores_log_table(void (*emit)(const char* line));
/* Post-resume reprobe (called by clocks.c on genuine system wake): verifies Core 3 is still available and moves any pinned Core 3 threads back to their fallback masks if VitaOS reclaimed it. */
void melee_vita_cores_on_resume(void);

#ifdef __cplusplus
}
#endif
#endif
