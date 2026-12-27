/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test of the pacer and the display clock (src/vita_pace_core.h) against a simulated 59.94 Hz display (which can stop: screen off) and a game
 * with a given cost per tick and picture.  Checks the policy: game speed stays right when frames are missed (ticks are run, pictures dropped),
 * the game clock never runs ahead of the display clock, and nothing depends on the hardware count alone. */
#include "vita_pace_core.h"

#include <stdio.h>
#include <stdlib.h>

static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); ++failures; } } while (0)

typedef struct { uint32_t ticks, pictures, extra_ticks_deliveries, max_ticks_per_picture, refreshes; double seconds; } Result;

/* Display with a panel that is on until `off_from_us` and again from `on_again_us` (0 = never). */
typedef struct { uint64_t off_from_us, on_again_us; } Panel;
static uint32_t hw_count(const Panel* d, uint64_t t)
{
    uint64_t eff = t;
    if (d->off_from_us && t >= d->off_from_us) {
        if (d->on_again_us && t >= d->on_again_us) eff = t - (d->on_again_us - d->off_from_us);   /* the count did not advance while off */
        else eff = d->off_from_us;
    }
    return (uint32_t) (eff / MELEE_PACE_REFRESH_US);
}

/* The game: loop { wait for a sample; run due ticks (tick_us each); draw (draw_us); }.  The wait sleeps to the next refresh of the DISPLAY CLOCK
 * (what pc_os_wait_alarm does: wake when the count moves, at most two refresh times later). */
static Result simulate(int catch_up, uint64_t run_us, uint32_t tick_us, uint32_t (*draw_us)(int), const Panel* panel, const char* name)
{
    MeleePace p;
    MeleeDisplayClock c;
    Result r = { 0 };
    uint64_t t = 1000;                       /* process time, us */
    const uint64_t t_end = t + run_us;
    uint32_t last_out = 0;
    int first = 1;
    melee_pace_init(&p, catch_up);
    melee_dclock_init(&c);
    for (long guard = 0; t < t_end && guard < 10000000; ++guard) {
        const uint32_t vc = melee_dclock_update(&c, hw_count(panel, t), t);
        int due;
        if (!first) CHECK((int32_t) (vc - last_out) >= 0, "display clock went backwards");
        first = 0; last_out = vc;
        due = melee_pace_core_due(&p, vc);
        if (due == 0) {                      /* sleep: to the next refresh, or the 2-refresh bound when the count is not going to move */
            uint64_t next = c.phase_us + MELEE_PACE_REFRESH_US;
            if (next <= t) next = t + 500;
            if (next - t > 2u * MELEE_PACE_REFRESH_US) next = t + 2u * MELEE_PACE_REFRESH_US;
            t = next;
            continue;
        }
        if (due > 1) ++r.extra_ticks_deliveries;
        if ((uint32_t) due > r.max_ticks_per_picture) r.max_ticks_per_picture = (uint32_t) due;
        r.ticks += (uint32_t) due;
        t += (uint64_t) due * tick_us + draw_us((int) r.pictures);
        ++r.pictures;
    }
    r.seconds = (double) (t - 1000) / 1e6;
    r.refreshes = (uint32_t) ((t - 1000) / MELEE_PACE_REFRESH_US);
    printf("%-40s ticks %6u pictures %6u (%.1f fps) max/pic %u late %u stalls %u dropped %u -> game speed %.1f%%\n", name, r.ticks, r.pictures,
           r.pictures / r.seconds, r.max_ticks_per_picture, p.late, p.stalls, p.dropped, 100.0 * r.ticks / (r.seconds * 1e6 / MELEE_PACE_REFRESH_US));
    CHECK(r.ticks <= r.refreshes + 3u, "game clock ran ahead of the display clock: ticks %u refreshes %u", r.ticks, r.refreshes);
    return r;
}

static double fabs_d_(double x) { return x < 0 ? -x : x; }
static double speed(const Result* r) { return (double) r->ticks * MELEE_PACE_REFRESH_US / (r->seconds * 1e6); }

static uint32_t draw_fast(int i) { (void) i; return 6000; }
static uint32_t draw_slow1(int i) { (void) i; return 17500; }          /* every picture 1.05 refreshes */
static uint32_t draw_mid(int i) { (void) i; return 11000; }
static uint32_t draw_spike(int i) { return (i % 100) == 50 ? 40000 : 6000; }   /* one 40 ms spike per 100 */
static uint32_t draw_stall(int i) { return (i % 300) == 150 ? 200000 : 6000; } /* a 200 ms stall per 300 */
static uint32_t draw_cpu_bound(int i) { (void) i; return 26000; }      /* 1.56 refreshes */
static uint32_t draw_hopeless(int i) { (void) i; return 60000; }       /* 3.6 refreshes + tick: more than a batch can repay */

#define SECS(n) ((uint64_t) (n) * 1000000u)

/* P9: the wake-up after the refresh.  A game that is sometimes late notices the count up to a turn late; the next wait must still end close to
 * the next real vblank (pace.c melee_pace_wait_refresh: slices of at most 1.5 ms toward phase + refresh - 0.3 ms, then polls).  The panel's real
 * period (16683.35 us) differs from MELEE_PACE_REFRESH_US so the anchor has to keep re-pinning. */
static unsigned wake_latency_run(int old_way, double* mean)
{
    const double P = 16683.35;
    MeleeDisplayClock c;
    uint64_t t = 5000;
    unsigned turns = 0, n = 0, worst = 0, seed = 12345;
    int did_wait = 0;
    double sum = 0;
    melee_dclock_init(&c);
    while (turns < 20000) {
        const uint32_t hw = (uint32_t) ((double) t / P);
        const uint32_t before = c.out;
        uint32_t work;
        if (old_way) { c.anchored = 0; c.quiet_us = 0; }   /* the phase from when the count was noticed (before P9) */
        (void) melee_dclock_update(&c, hw, t);
        if (c.out == before) {                     /* wait like pace.c: sleep slices toward phase + refresh - SPIN_US, then poll every 20 us */
            const uint64_t due = c.phase_us + MELEE_PACE_REFRESH_US;
            if (t + MELEE_PACE_SPIN_US < due) { uint64_t sl = due - t - MELEE_PACE_SPIN_US; if (sl > 1500u) sl = 1500u; t += sl + 400u; }   /* +400: the kernel's wake-up (Vita: ~0.4 ms) */
            else t += 20u;
            did_wait = 1;
            continue;
        }
        if (turns > 100 && did_wait && c.out - before == 1u) {   /* woke for this refresh: latency to the real vblank */
            const unsigned lat = (unsigned) ((double) t - (double) hw * P);
            sum += lat; ++n;
            if (lat > worst) worst = lat;
        }
        did_wait = 0;
        ++turns;
        seed = seed * 1103515245u + 12345u;
        work = 12000u + (seed >> 16) % 6000u;      /* 12..18 ms: about a third of the turns overrun */
        t += work;
    }
    *mean = n ? sum / n : 0;
    return worst;
}

static void wake_latency_test(void)
{
    double m_new, m_old;
    const unsigned w_new = wake_latency_run(0, &m_new), w_old = wake_latency_run(1, &m_old);
    printf("wake latency after a refresh: vblank phase mean %.0f us worst %u us; noticed-time phase (old) mean %.0f us worst %u us\n", m_new, w_new, m_old, w_old);
    CHECK(w_new <= 400u, "woke %u us after the refresh", w_new);
}

/* The display queue: picture k finishes on the GPU at k * refresh + phase +- jitter (a vsync-locked pipeline); the callback thread takes the pictures
 * one at a time, may wait for the next refresh (the flip gate), then sets the picture (NEXTFRAME: it replaces one set earlier in the same refresh).
 * `hitch_at`: that picture and the three after it all finish together, four refreshes late. */
typedef struct { unsigned lost, repeats; uint64_t late_end; } Flips;
static Flips flips(int gate, int phase_us, int jitter_us, int hitch_at)
{
    const uint64_t R = MELEE_PACE_REFRESH_US;
    Flips f = { 0, 0, 0 };
    uint64_t ret = 0, last_set = 0;
    uint32_t last_vc = 0, seed = 7;
    for (int k = 10; k < 1210; ++k) {
        uint64_t done, t;
        uint32_t vc;
        seed = seed * 1103515245u + 12345u;
        done = (uint64_t) k * R + (uint64_t) phase_us + (uint64_t) (jitter_us ? (int) ((seed >> 16) % (2u * jitter_us + 1u)) - jitter_us : 0);
        if (hitch_at && k >= hitch_at && k < hitch_at + 4) done = (uint64_t) (hitch_at + 4) * R + (uint64_t) phase_us;
        t = done > ret ? done : ret + 50;             /* 50 us: the queue hands over the next entry */
        vc = (uint32_t) (t / R);
        if (gate && last_set && melee_flip_should_wait(vc, last_vc, t, last_set)) { vc = vc + 1; t = (uint64_t) vc * R + 300; }
        if (last_set) {
            if (vc == last_vc) ++f.lost;
            else if (vc - last_vc > 1) f.repeats += vc - last_vc - 1;
        }
        last_vc = vc;
        last_set = ret = t;
        if (k >= 1200 && t - done > f.late_end) f.late_end = t - done;
    }
    return f;
}

static void flip_gate_test(void)
{
    Flips off = flips(0, 0, 1500, 0), on = flips(1, 0, 1500, 0);
    printf("flip on the vblank +-1.5 ms: gate off %u lost / %u repeated, gate on %u / %u\n", off.lost, off.repeats, on.lost, on.repeats);
    CHECK(off.lost > 100 && off.repeats > 100, "the model must show the fault without the gate (%u/%u)", off.lost, off.repeats);
    CHECK(on.lost == 0 && on.repeats <= 1, "gate: %u lost, %u repeated", on.lost, on.repeats);
    CHECK(on.late_end <= 1800, "gate: a flip waits only as long as the jitter (%llu us)", (unsigned long long) on.late_end);
    off = flips(0, 8000, 1500, 0); on = flips(1, 8000, 1500, 0);
    CHECK(on.lost == off.lost && on.repeats == off.repeats && on.late_end == 0, "gate must do nothing away from the vblank (%llu us)", (unsigned long long) on.late_end);
    on = flips(1, 8000, 0, 600);   /* a hitch with a burst of four pictures: the queue drains, no standing latency */
    CHECK(on.late_end == 0, "after a burst the pictures must be set as soon as they are done (%llu us late)", (unsigned long long) on.late_end);
    on = flips(1, 0, 1500, 600);
    CHECK(on.late_end <= 1800, "burst on the vblank: latency must come back (%llu us)", (unsigned long long) on.late_end);
}

int main(void)
{
    const Panel on = { 0, 0 };
    Result r;
    /* 1. on time: exactly one tick per picture, speed 100%, with or without catch-up */
    r = simulate(1, SECS(50), 3000, draw_fast, &on, "on time (9 ms/frame), catch-up");
    CHECK(r.ticks == r.pictures && r.max_ticks_per_picture == 1, "an on-time game must tick once per picture");
    r = simulate(0, SECS(50), 3000, draw_fast, &on, "on time, no catch-up");
    CHECK(r.ticks == r.pictures && r.max_ticks_per_picture == 1, "an on-time game must tick once per picture");

    /* 2. never slow motion: a game that is always a little late keeps 100% speed (frames dropped), catch-up bounded to MAX_BATCH */
    r = simulate(1, SECS(50), 3000, draw_slow1, &on, "always 1.2 refresh/frame, catch-up");
    CHECK(speed(&r) > 0.99, "game speed %.3f: slow motion with catch-up on", speed(&r));
    CHECK(r.max_ticks_per_picture <= MELEE_PACE_MAX_BATCH, "batch > MAX_BATCH");
    CHECK(r.pictures < r.ticks, "no picture was dropped");
    r = simulate(1, SECS(50), 3000, draw_cpu_bound, &on, "cpu-bound 1.7 refresh/frame, catch-up");
    CHECK(speed(&r) > 0.99, "game speed %.3f: slow motion with catch-up on", speed(&r));
    CHECK(r.max_ticks_per_picture <= MELEE_PACE_MAX_BATCH, "batch > MAX_BATCH");
    {   /* the same game with catch-up off slows down like a GameCube would */
        Result off = simulate(0, SECS(50), 3000, draw_cpu_bound, &on, "cpu-bound, catch-up off (slowdown)");
        CHECK(off.max_ticks_per_picture == 1, "catch-up off must never run two ticks per picture");
        CHECK(speed(&off) < 0.7, "catch-up off should slow down (%.3f)", speed(&off));
    }
    /* a game that cannot keep up even with batches: speed drops, but the backlog is bounded (forgiven), never a spiral */
    r = simulate(1, SECS(50), 3000, draw_hopeless, &on, "hopeless 3.8 refresh/frame");
    CHECK(r.max_ticks_per_picture <= MELEE_PACE_MAX_BATCH, "batch > MAX_BATCH");

    /* 3. isolated spike: the missed ticks are run, speed stays 100% */
    r = simulate(1, SECS(100), 3000, draw_spike, &on, "40 ms spike every 100, catch-up");
    CHECK(speed(&r) > 0.995, "spike cost game time (%.4f)", speed(&r));
    CHECK(r.max_ticks_per_picture <= MELEE_PACE_MAX_BATCH, "batch > MAX_BATCH");

    /* 4. stall (200 ms): forgiven, no fast-forward burst */
    r = simulate(1, SECS(100), 3000, draw_stall, &on, "200 ms stall every 300");
    CHECK(r.max_ticks_per_picture <= MELEE_PACE_MAX_BATCH, "burst after a stall");

    /* 5. mid-cost game */
    r = simulate(1, SECS(50), 3000, draw_mid, &on, "14 ms/frame");
    CHECK(r.ticks == r.pictures, "14 ms frame lost ticks");

    /* 6. SCREEN OFF: the hardware count stops at 10 s and never returns.  The game keeps running at the right speed, bounded waits only. */
    {
        const Panel off = { SECS(10), 0 };
        r = simulate(1, SECS(300), 3000, draw_fast, &off, "screen off at 10 s for 290 s");
        CHECK(fabs_d_(speed(&r) - 1.0) < 0.01, "screen off: game speed %.4f, not 1.0", speed(&r));
        CHECK(r.pictures > 17000, "screen off: the game froze (%u pictures)", r.pictures);
    }
    /* 7. screen off 10 s..40 s, then on again: speed right across the transitions, display clock monotonic (checked in simulate) */
    {
        const Panel off_on = { SECS(10), SECS(40) };
        r = simulate(1, SECS(120), 3000, draw_fast, &off_on, "screen off 10-40 s, then on");
        CHECK(fabs_d_(speed(&r) - 1.0) < 0.01, "off/on: game speed %.4f", speed(&r));
        r = simulate(1, SECS(120), 3000, draw_cpu_bound, &off_on, "screen off 10-40 s, cpu-bound");
        CHECK(speed(&r) > 0.98, "off/on cpu-bound: game speed %.4f", speed(&r));
    }
    /* 8. display clock unit checks */
    {
        MeleeDisplayClock c;
        uint64_t t = 5000;
        uint32_t v0, v;
        melee_dclock_init(&c);
        v0 = melee_dclock_update(&c, 100, t);
        CHECK(v0 == 100, "first update must take the hardware count");
        t += MELEE_PACE_REFRESH_US;
        CHECK(melee_dclock_update(&c, 101, t) == 101 && !c.dead, "follow the hardware");
        t += MELEE_PACE_REFRESH_US + 100;                     /* 1 refresh without a change: not dead yet (the game may just have been quick) */
        CHECK(melee_dclock_update(&c, 101, t) == 101 && !c.dead, "one refresh without change is not a dead display");
        t += MELEE_PACE_REFRESH_US;                           /* 2 refreshes: dead, one count per refresh from here */
        v = melee_dclock_update(&c, 101, t);
        CHECK(c.dead && v == 103, "dead display: clock %u (want 103)", v);
        t += MELEE_PACE_REFRESH_US;
        CHECK(melee_dclock_update(&c, 101, t) == 104, "made-up counts must go on by wall time");
        /* the hardware wakes up: its first counts are absorbed by the ones made up */
        t += 100;
        CHECK(melee_dclock_update(&c, 102, t) == 104 && !c.dead, "hardware resume must not jump the clock (made-up counts absorb it)");
        t += MELEE_PACE_REFRESH_US;
        CHECK(melee_dclock_update(&c, 103, t) == 105, "after the first count the clock follows the hardware 1:1");
        /* a suspend: the hardware count jumps by 5000: the clock follows, the pacer treats it as a stall */
        t += 90000000u;
        v = melee_dclock_update(&c, 5103, t);
        CHECK(v == 105 + 5000, "a jump of the hardware count is followed (%u)", v);
    }
    /* 9. pure function: display that has not moved delivers nothing; wrap-around of the 32-bit count */
    {
        MeleePace p;
        melee_pace_init(&p, 1);
        CHECK(melee_pace_core_due(&p, 0xFFFFFFFEu) == 0, "first call must anchor");
        CHECK(melee_pace_core_due(&p, 0xFFFFFFFEu) == 0, "same refresh delivers");
        CHECK(melee_pace_core_due(&p, 0xFFFFFFFFu) == 1, "next refresh must deliver 1");
        CHECK(melee_pace_core_due(&p, 0x00000001u) == 2, "two refreshes late must deliver 2 (wrap)");
        CHECK(melee_pace_core_due(&p, 0x00000005u) == MELEE_PACE_MAX_BATCH, "four refreshes late must deliver MAX_BATCH");
        CHECK(melee_pace_core_due(&p, 0x00000006u) == 1, "what the batch could not carry is forgiven: only the new refresh");
        CHECK(melee_pace_core_due(&p, 0x00000100u) == 1, "a stall delivers 1 and forgives the rest");
        CHECK(melee_pace_core_due(&p, 0x00000101u) == 1, "after a stall nothing is owed");
    }
    /* 10. Frame Rate 30 (div 2): a delivery every second refresh carrying two ticks; late: up to 2 * MAX_BATCH, grid continues; stall: two;
     *     over a long run with a steady display, ticks == refreshes (game speed unchanged) and every delivery is exactly two refreshes apart. */
    {
        MeleePace p;
        uint32_t vc, ticks = 0, prev = 0;
        int bad_gap = 0, n;
        melee_pace_init(&p, 1);
        p.div = 2;
        CHECK(melee_pace_core_due(&p, 100) == 0, "div 2: first call anchors");
        CHECK(melee_pace_core_due(&p, 101) == 0, "div 2: one refresh is not due");
        CHECK(melee_pace_core_due(&p, 102) == 2, "div 2: two refreshes deliver two ticks");
        CHECK(melee_pace_core_due(&p, 103) == 0, "div 2: odd refresh after a delivery is not due");
        CHECK(melee_pace_core_due(&p, 105) == 3, "div 2: one refresh late delivers three ticks (speed kept)");
        CHECK(melee_pace_core_due(&p, 107) == 2, "div 2: the grid continues from the late delivery");
        CHECK(melee_pace_core_due(&p, 112) == MELEE_PACE_MAX_BATCH + 1, "div 2: five refreshes late: capped at MAX_BATCH + 1 = 3");
        CHECK(melee_pace_core_due(&p, 116) == MELEE_PACE_MAX_BATCH + 1, "div 2: four refreshes: still 3, never 4");
        CHECK(melee_pace_core_due(&p, 200) == 2, "div 2: a stall delivers two and forgives the rest");
        melee_pace_init(&p, 1);
        p.div = 2;
        (void) melee_pace_core_due(&p, 1000);
        for (vc = 1001; vc <= 1000 + 3600; ++vc) {
            n = melee_pace_core_due(&p, vc);
            if (n) {
                if (prev && vc - prev != 2) ++bad_gap;
                prev = vc;
                ticks += (uint32_t) n;
                CHECK(n == 2, "div 2 steady: every delivery carries two ticks (%d)", n);
            }
        }
        CHECK(ticks == 3600 && bad_gap == 0, "div 2 steady: 3600 ticks in 3600 refreshes, even gaps (ticks %u, uneven %d)", ticks, bad_gap);
        /* switching 60 -> 30 -> 60 at run time keeps the tick count equal to the refreshes */
        melee_pace_init(&p, 1);
        (void) melee_pace_core_due(&p, 0);
        ticks = 0;
        for (vc = 1; vc <= 600; ++vc) {
            p.div = (vc / 100) % 2 ? 2 : 1;
            ticks += (uint32_t) melee_pace_core_due(&p, vc);
        }
        CHECK(ticks >= 599 && ticks <= 600, "60/30 switches keep game speed (ticks %u of 600)", ticks);
    }
    wake_latency_test();
    flip_gate_test();
    printf(failures ? "pace_test: %d FAILURES\n" : "pace_test: ok\n", failures);
    return failures != 0;
}
