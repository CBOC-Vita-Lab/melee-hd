/* SPDX-License-Identifier: GPL-3.0-or-later */
/* A suspend report that no resume report follows must not stop the picture for good: while the GXM layer is told "suspended", no picture is
 * queued (PrePresentCb drops them all).  The power thread (clocks.c) counts its own 100 ms turns here, not the clock, so time in which the
 * process is frozen does not count: after MELEE_SUSPEND_STALE_TICKS turns it has clearly been running again and presenting is switched back on.
 * Tested by tests/suspend_watch_test.c. */
#ifndef MELEE_HD_VITA_SUSPEND_WATCH_H
#define MELEE_HD_VITA_SUSPEND_WATCH_H

#include <stdint.h>

#define MELEE_SUSPEND_STALE_TICKS 50u   /* 5 s of running */

typedef struct MeleeSuspendWatch {
    uint32_t seen_gen;   /* the suspend report being counted */
    uint32_t ticks;
} MeleeSuspendWatch;

/* 1 once: the caller reports the resume that never came. */
static inline int melee_suspend_watch_tick(MeleeSuspendWatch* w, int suspended, uint32_t suspend_gen)
{
    if (!suspended || suspend_gen != w->seen_gen) {
        w->seen_gen = suspend_gen;
        w->ticks = 0u;
        if (!suspended) return 0;
    }
    if (++w->ticks < MELEE_SUSPEND_STALE_TICKS) return 0;
    w->ticks = 0u;
    return 1;
}

#endif
