/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host model of the scene loop's wait for the pad sampler (gm_801A4D34 -> lb_80019894 / lb_800195D0 / pc_os_wait_alarm) with the REAL alarm gate
 * (vita_alarm_gate.h) and the REAL pacer (vita_pace_core.h) on a simulated 59.94 Hz display.  The loop is the one that waits (the frame's picture
 * was queued before the next refresh, so VIWaitForRetrace did not have to block and deliver the alarm itself).  Each OSRestoreInterrupts(TRUE) of the
 * loop is one gate call: lb_80019894 (1), lb_800195D0 -> pc_os_deliver (1), and the pace wait's polls (1 per slice of at most 1.5 ms).
 *   old: after the wait wakes nothing but the gate delivers the alarm (1 call in 16);  new: pc_os_wait_alarm delivers it itself. */
#include "vita_alarm_gate.h"
#include "vita_pace_core.h"

#include <stdio.h>
#include <stdlib.h>

static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); ++failures; } } while (0)

typedef struct { uint64_t t; MeleeDisplayClock c; MeleePace p; MeleeAlarmGate g; int queue; uint32_t extra_waits, waits; } Sim;

static uint32_t hw(uint64_t t) { return (uint32_t) (t / MELEE_PACE_REFRESH_US); }
static uint32_t count(Sim* s) { return melee_dclock_update(&s->c, hw(s->t), s->t); }
static void run_alarms(Sim* s) { s->queue += melee_pace_core_due(&s->p, count(s)); }
static void restore(Sim* s) { if (melee_alarm_gate_due(&s->g, 0)) run_alarms(s); }

/* melee_pace_wait_refresh: sleep in slices (poll after each) until the count moves */
static void wait_refresh(Sim* s)
{
    const uint32_t start = count(s);
    for (;;) {
        const uint64_t due = s->c.phase_us + MELEE_PACE_REFRESH_US;
        if (count(s) != start) return;
        if (s->t + 300u < due) {
            uint64_t slice = due - s->t - 300u;
            if (slice > 1500u) slice = 1500u;
            s->t += slice;
            restore(s);                      /* melee_vita_platform_poll */
        } else {
            s->t += 20;                      /* the 0.3 ms spin */
        }
    }
}

static unsigned g_extra, g_late;
static void scene(int fixed, uint64_t work_us, int ticks_wanted, const char* name, double* mean_wait_refreshes, double* speed)
{
    Sim s = { 0 };
    int ticks = 0;
    uint64_t t_first = 0;
    melee_pace_init(&s.p, 1);
    melee_dclock_init(&s.c);
    s.t = 1000;
    (void) count(&s);
    run_alarms(&s);                          /* anchor */
    while (ticks < ticks_wanted) {
        uint32_t waits_here = 0;
        restore(&s);                         /* lb_80019894 */
        while (s.queue == 0) {
            restore(&s);                     /* lb_800195D0 -> pc_os_deliver */
            wait_refresh(&s);
            ++waits_here;
            if (fixed) run_alarms(&s);       /* pc_os_wait_alarm */
            restore(&s);                     /* the next lb_80019894 */
        }
        if (waits_here > 1) s.extra_waits += waits_here - 1;
        s.waits += waits_here;
        if (ticks == 10) t_first = s.t;
        while (s.queue > 0) { --s.queue; ++ticks; s.t += work_us; }
    }
    g_extra = s.extra_waits; g_late = s.p.late;
    *mean_wait_refreshes = (double) s.waits / ticks;
    *speed = (double) (ticks - 10) * MELEE_PACE_REFRESH_US / (double) (s.t - t_first);
    printf("%-34s waits/tick %.3f extra waits %5u  game speed %6.1f%%  (late %u stalls %u)\n", name, *mean_wait_refreshes, s.extra_waits, 100.0 * *speed, s.p.late, s.p.stalls);
}

int main(void)
{
    double w, sp, w2, sp2;
    scene(0, 6000, 3000, "old gate, 6 ms of work per tick", &w, &sp);
    scene(1, 6000, 3000, "new (alarms run at the wake)", &w2, &sp2);
    CHECK(g_extra == 0 && g_late == 0, "new: %u extra waits, %u late deliveries", g_extra, g_late);
    CHECK(sp2 > 0.99 && sp2 < 1.01, "new: game speed %.3f", sp2);
    scene(0, 6000, 3000, "old gate again (counts)", &w, &sp);
    CHECK(g_extra > 300 && g_late > 300, "old gate: expected extra waits and late ticks (%u, %u)", g_extra, g_late);
    scene(0, 12000, 3000, "old gate, 12 ms of work per tick", &w, &sp);
    CHECK(sp < 0.9, "old gate at 12 ms: expected slow motion (%.3f)", sp);
    scene(1, 12000, 3000, "new, 12 ms of work per tick", &w2, &sp2);
    CHECK(g_extra == 0 && sp2 > 0.99, "new at 12 ms: %u extra waits, speed %.3f", g_extra, sp2);
    printf(failures ? "alarm_gate_test: %d FAILURES\n" : "alarm_gate_test: ok\n", failures);
    return failures != 0;
}
