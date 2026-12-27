/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Model of the threaded renderer's tail (game -> queue of finished pictures -> back end -> swap -> display queue -> panel) on a virtual clock of
 * 59.94 Hz refreshes, with the REAL governor policy (vita_lag_core.h).  Latency = refreshes from the pad sample of a picture to the refresh that
 * scans it out.  The game samples at a refresh, has its picture ready `game_us` later (it blocks while the queue is full); the back end draws a
 * picture in `be_us` (a hitch makes some pictures cost more) and swaps; a swap waits while two pictures already wait for the panel (vitaGL triple
 * buffering, vsync off in the swap); the panel scans the oldest waiting picture at each refresh.  `pending` handed to the governor = pictures
 * waiting for the panel (swaps minus the display callback's takes).  Latency is reported in steady state before the hitch and over the last 100
 * refreshes of the run (long after it). */
#include "vita_lag_core.h"
#include "vita_pace_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); ++failures; } } while (0)

#define T MELEE_PACE_REFRESH_US
#define MAXQ 8
typedef struct { double input_t, scan_t; } Pic;
typedef struct { double steady, after_peak, last100; unsigned shown, dropped; } Out;

static int g_total = 600;                    /* refreshes of a run */
static uint32_t g_gpu_us, g_gpu_jitter_us;   /* a swapped picture can be scanned out this long after its swap, give or take the jitter (0: at once) */
static uint32_t g_rng = 1;
static double gpu_time(void)
{
    if (!g_gpu_us) return 0;
    g_rng = g_rng * 1664525u + 1013904223u;
    return (double) g_gpu_us + (double) ((g_rng >> 8) % (2u * g_gpu_jitter_us + 1u)) - (double) g_gpu_jitter_us;
}

static Out run_miss(int governor, int miss_at_refresh, int depth, int disp, uint32_t game_us, uint32_t be_us, uint32_t present_us, int hitch_at, uint32_t hitch_us, int hitches, const char* name)
{
    Pic q[MAXQ]; int qn = 0;                 /* finished pictures (the one being drawn stays in until done) */
    Pic dq[4]; int dn = 0;                   /* pictures waiting for the panel */
    MeleeLagGov gov; Out o = { 0 };
    double t = 0, next_sample = 0, ready = 0, input_t = 0; int sampled = 0;
    double done_at = 0; Pic bp = { 0 }; int busy = 0, swapping = 0, bn = 0;
    double ss = 0, sa = 0, sl = 0; unsigned ns = 0, nl = 0;
    long long vb = 1; int refresh = 0; int missed = 0;
    const int total = g_total;
    melee_lag_init(&gov);
    while (refresh < total) {
        const double tv = (double) vb * T;
        for (; t < tv; t += 100) {
            if (!sampled && t >= next_sample) { sampled = 1; input_t = t; ready = t + game_us; }
            if (sampled && t >= ready && qn < depth) { q[qn++] = (Pic){ input_t, 0 }; sampled = 0; next_sample = (double) ((long long) (t / T) + 1) * T; }
            if (!busy && qn > 0) {
                const int hitch = hitches && bn >= hitch_at && bn < hitch_at + hitches;
                busy = 1; swapping = 0; bp = q[0]; done_at = t + (hitch ? hitch_us : be_us); ++bn;
            }
            if (busy && !swapping && t >= done_at) {
                if (governor && melee_lag_should_drop(&gov, (uint32_t) (dn + missed), 1)) {   /* given up: skipped before the swap */
                    memmove(q, q + 1, sizeof(Pic) * (size_t) (qn - 1)); --qn; busy = 0; ++o.dropped;
                    (void) present_us;
                } else swapping = 1;
            }
            if (busy && swapping && dn < disp - 1) {                                /* a free display buffer: the swap returns */
                bp.scan_t = t + gpu_time(); dq[dn++] = bp;
                memmove(q, q + 1, sizeof(Pic) * (size_t) (qn - 1)); --qn; busy = 0; swapping = 0;
            }
        }
        t = tv; ++vb; ++refresh;
        if (refresh == miss_at_refresh) missed = 1;   /* one display callback never comes: swaps - takes stays one too high */
        if (dn > 0 && dq[0].scan_t <= tv) {
            const double lat = (tv - dq[0].input_t) / T;
            memmove(dq, dq + 1, sizeof(Pic) * (size_t) (dn - 1)); --dn; ++o.shown;
            if (refresh > 60 && refresh <= hitch_at + 20) { ss += lat; ++ns; }
            if (refresh > hitch_at + 20 && lat > o.after_peak) o.after_peak = lat;
            if (refresh > total - 100) { sl += lat; ++nl; }
        }
    }
    o.steady = ns ? ss / ns : 0; o.last100 = nl ? sl / nl : 0; (void) sa;
    printf("%-52s steady %.2f  worst after %.2f  last 100: %.2f   shown %u dropped %u\n", name, o.steady, o.after_peak, o.last100, o.shown, o.dropped);
    return o;
}

static Out run(int governor, int depth, int disp, uint32_t game_us, uint32_t be_us, uint32_t present_us, int hitch_at, uint32_t hitch_us, int hitches, const char* name)
{
    return run_miss(governor, -1, depth, disp, game_us, be_us, present_us, hitch_at, hitch_us, hitches, name);
}

int main(void)
{
    Out a, b;
    printf("(latency = refreshes from the pad sample to the refresh that shows its picture; game 7 ms, back end 11 ms)\n");
    a = run(0, 3, 3, 7000, 11000, 3000, 200, 70000, 1, "queue 3, 3 buffers: one 70 ms hitch, old");
    b = run(1, 3, 3, 7000, 11000, 3000, 200, 70000, 1, "queue 3, 3 buffers: one 70 ms hitch, governor");
    CHECK(a.last100 > a.steady + 1.5, "the model must show the trap (old: %.2f vs %.2f)", a.last100, a.steady);
    CHECK(b.last100 <= b.steady + 0.3, "governor: lag must be back to steady (%.2f vs %.2f)", b.last100, b.steady);
    CHECK(b.dropped >= 1 && b.dropped <= 4, "governor dropped %u pictures for one hitch", b.dropped);
    a = run(0, 3, 3, 7000, 11000, 3000, 200, 140000, 1, "queue 3, 3 buffers: one 140 ms hitch, old");
    b = run(1, 3, 3, 7000, 11000, 3000, 200, 140000, 1, "queue 3, 3 buffers: one 140 ms hitch, governor");
    CHECK(b.last100 <= b.steady + 0.3, "governor after the 140 ms hitch (%.2f vs %.2f)", b.last100, b.steady);
    a = run(0, 3, 3, 7000, 11000, 3000, 200, 70000, 6, "queue 3, 3 buffers: six slow pictures (70 ms), old");
    b = run(1, 3, 3, 7000, 11000, 3000, 200, 70000, 6, "queue 3, 3 buffers: six slow pictures (70 ms), governor");
    CHECK(b.last100 <= b.steady + 0.3, "governor after a long slow patch (%.2f vs %.2f)", b.last100, b.steady);
    /* a back end that is the limit (the console's 24 fps): nothing may be dropped, nothing may change */
    a = run(0, 3, 3, 7000, 35000, 3000, 9999, 0, 0, "back end bound, 35 ms a picture: old");
    b = run(1, 3, 3, 7000, 35000, 3000, 9999, 0, 0, "back end bound, 35 ms a picture: governor");
    CHECK(b.dropped == 0 && b.shown == a.shown, "back-end bound: dropped %u, shown %u vs %u", b.dropped, b.shown, a.shown);
    /* steady 60 fps, healthy: nothing to drop */
    a = run(0, 3, 3, 7000, 16000, 3000, 9999, 0, 0, "back end 16 ms: old");
    b = run(1, 3, 3, 7000, 16000, 3000, 9999, 0, 0, "back end 16 ms: governor");
    CHECK(b.dropped == 0 && b.shown == a.shown, "healthy: dropped %u", b.dropped);
    /* the other settings the tester may use */
    run(0, 2, 3, 7000, 11000, 3000, 200, 70000, 1, "queue 2, 3 buffers: 70 ms hitch, old");
    run(1, 2, 3, 7000, 11000, 3000, 200, 70000, 1, "queue 2, 3 buffers: 70 ms hitch, governor");
    run(0, 3, 2, 7000, 11000, 3000, 200, 70000, 1, "queue 3, 2 buffers (MELEE_VITA_BUFFERS=2): hitch, old");
    run(1, 3, 2, 7000, 11000, 3000, 200, 70000, 1, "queue 3, 2 buffers: hitch, governor");
    /* a missed display callback must not make a healthy pipeline look queued: nothing may be given up, steady latency unchanged */
    a = run_miss(0, 100, 3, 3, 7000, 11000, 3000, 9999, 0, 0, "healthy 11 ms, one callback missed at refresh 100: old");
    b = run_miss(1, 100, 3, 3, 7000, 11000, 3000, 9999, 0, 0, "healthy 11 ms, one callback missed at refresh 100: governor");
    CHECK(b.dropped <= MELEE_LAG_GHOST_DROPS && b.dropped == 3, "missed callback: %u pictures given up (want exactly %u, then the count is written off)", b.dropped, MELEE_LAG_GHOST_DROPS);
    b = run_miss(1, 100, 3, 3, 7000, 11000, 3000, 200, 70000, 1, "70 ms hitch after a missed callback: governor");
    CHECK(b.last100 <= b.steady + 0.3 && b.dropped <= 6, "hitch after a missed callback: %.2f vs %.2f, dropped %u", b.last100, b.steady, b.dropped);
    /* pictures that finish on the GPU close to the refresh's edge, for ten minutes: the waiting picture is the slack that hides it, not lag */
    g_total = 36000; g_gpu_us = 4600; g_gpu_jitter_us = 900;
    a = run(0, 3, 3, 7000, 5000, 3000, 9999, 0, 0, "jitter at the edge, 10 minutes: no governor");
    b = run(1, 3, 3, 7000, 5000, 3000, 9999, 0, 0, "jitter at the edge, 10 minutes: governor");
    CHECK(a.shown + 8 >= 36000, "the slack hides the jitter when nothing is given up: shown %u", a.shown);
    CHECK(b.dropped <= 16 && b.shown + 40 >= a.shown, "jitter: %u pictures given up in ten minutes, shown %u", b.dropped, b.shown);
    g_gpu_us = 0;
    /* 20 s after a single hitch the lag is still gone */
    g_total = 1300;
    b = run(1, 3, 3, 7000, 11000, 3000, 200, 70000, 1, "20 s after a hitch: governor");
    CHECK(b.last100 <= b.steady + 0.3 && b.dropped <= 4, "%.2f vs %.2f, dropped %u", b.last100, b.steady, b.dropped);
    printf(failures ? "lag_test: %d FAILURES\n" : "lag_test: ok\n", failures);
    return failures != 0;
}
