/* Host unit test for Vita netplay time-sync pacing (platforms/vita-hd/src/pace.c: melee_pace_net_timesync).
 * Linked against pace.o with a deterministic simulated Vita display clock (59.94 Hz = 16683 us/refresh):
 *   1. Offline (!hdnet_pace_owns_ticks()): zero effect, zero sleep, menu30 unaffected.
 *   2. Active 60 Hz netplay: pc_net_pace_adjust_ns() (+2000 us/frame) yields 1 full hardware refresh per
 *      16683 us of accumulated credit with 0 false late ticks.
 *   3. H1 regression (>600 refreshes / >10 s, past MELEE_PACE_ANCHOR_MAX_REFRESHES): runs 900 ticks with
 *      time-sync active and verifies NO standing phase-offset compounding / FPS collapse; wakes stay tightly
 *      pinned to hardware vblanks with exact target cadence and 0 false late ticks.
 *   4. Clamping: extreme positive (> +2500 us) and negative (< -1500 us) adjustments are clamped safely.
 *   5. Active 30 Hz netplay (div == 2): preserves 2-tick-per-picture cadence cleanly without stalling. */
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host_kernel.h"
#include "vita_cores.h"
#include "vita_options.h"
#include "vita_pace.h"
#include "vita_pace_core.h"

extern uint32_t melee_pace_net_timesync(uint32_t vc);

/* ---- simulated Vita kernel & display clock ---- */
static uint64_t g_now_us = 1000000ull;
static int g_net_active = 0;
static uint64_t g_adj_ns = 0;
static int32_t g_adj_signed_us = 0;
static MeleeOptions g_opts;

unsigned int sceDisplayGetVcount(void) { return (unsigned int)(g_now_us / MELEE_PACE_REFRESH_US); }
int sceDisplayWaitVblankStart(void) {
    uint64_t next = ((g_now_us / MELEE_PACE_REFRESH_US) + 1u) * MELEE_PACE_REFRESH_US;
    g_now_us = next;
    return 0;
}
uint64_t sceKernelGetProcessTimeWide(void) { g_now_us += 10u; return g_now_us; }
int sceKernelDelayThread(SceUInt us) {
    g_now_us += us;
    return 0;
}
SceUID sceKernelCreateThread(const char* name, SceKernelThreadEntry entry, int prio, SceSize stack, SceUInt attr, int cpu, const void* opt) {
    (void)name; (void)entry; (void)prio; (void)stack; (void)attr; (void)cpu; (void)opt;
    return -1; /* no background helper threads in deterministic host test */
}
int sceKernelStartThread(SceUID thid, SceSize arglen, void* argp) { (void)thid; (void)arglen; (void)argp; return -1; }
int sceKernelDeleteThread(SceUID thid) { (void)thid; return 0; }
SceUID sceKernelCreateSema(const char* name, SceUInt attr, int init, int max, void* opt) {
    (void)name; (void)attr; (void)init; (void)max; (void)opt;
    return -1;
}
int sceKernelSignalSema(SceUID id, int count) { (void)id; (void)count; return 0; }
int sceKernelWaitSema(SceUID id, int count, SceUInt* timeout) { (void)id; (void)count; (void)timeout; return 0; }
int sceKernelDeleteSema(SceUID id) { (void)id; return 0; }

unsigned melee_ab_gen = 0;
int melee_cores_fourth_usable(void) { return 1; }
int melee_cores_mask(MeleeRole role) { (void)role; return 0; }
const MeleeOptions* melee_options_get(void) { return &g_opts; }
const char* melee_cfg_get(const char* key) { (void)key; return NULL; }
int melee_cfg_int(const char* key, int fallback) { (void)key; return fallback; }
void melee_vita_log_boot(const char* fmt, ...) { (void)fmt; }
void melee_vita_log_info(const char* fmt, ...) { (void)fmt; }
void melee_vita_platform_poll(void) {}

int hdnet_pace_owns_ticks(void) { return g_net_active; }
uint64_t pc_net_pace_adjust_ns(void) { return g_adj_ns; }
int32_t pc_net_pace_adjust_signed_us(void) { return g_adj_signed_us; }

static void advance_to_next_vblank(uint32_t* last_vc) {
    uint32_t vc = melee_pace_refresh_count();
    while ((int32_t)(vc - *last_vc) < 1) {
        melee_pace_wait_refresh();
        vc = melee_pace_refresh_count();
    }
    *last_vc = vc;
}

int main(void) {
    memset(&g_opts, 0, sizeof g_opts);
    g_opts.frame_rate = 1; /* 60 Hz */
    g_opts.frame_skip = 1;

    int dummy_alarm = 1;
    melee_pace_init_runtime();
    melee_pace_clock_register(&dummy_alarm);
    uint32_t last_vc = melee_pace_refresh_count();
    (void)melee_pace_samples_due(&dummy_alarm);

    /* 1. Offline: zero effect even if pc_net_pace_adjust_ns returns 2 ms */
    g_net_active = 0;
    g_adj_ns = 2000000ull;
    advance_to_next_vblank(&last_vc);
    uint64_t before = g_now_us;
    uint32_t vc_out = melee_pace_net_timesync(last_vc);
    if (vc_out != last_vc || g_now_us != before) {
        fprintf(stderr, "FAIL: offline timesync modified pacing (vc %u->%u dt=%llu)\n",
                last_vc, vc_out, (unsigned long long)(g_now_us - before));
        return 1;
    }
    (void)melee_pace_samples_due(&dummy_alarm);
    printf("pace_timesync offline: ok\n");

    /* 2. Active 60 Hz netplay: +2000 us/frame yields 1 refresh cleanly per 16683 us credit */
    g_net_active = 1;
    g_adj_ns = 2000000ull; /* +2000 us */
    g_adj_signed_us = 0;
    unsigned late_before = melee_pace_late_total();
    uint32_t start_vc = last_vc;
    for (int f = 0; f < 30; f++) {
        advance_to_next_vblank(&last_vc);
        last_vc = melee_pace_net_timesync(last_vc);
        int due = melee_pace_samples_due(&dummy_alarm);
        if (due != 1) {
            fprintf(stderr, "FAIL: 60Hz netplay frame %d delivered %d ticks (expected 1)\n", f, due);
            return 2;
        }
        g_now_us += 4000u; /* 4 ms game + render work */
    }
    uint32_t refreshes_used = last_vc - start_vc;
    /* 30 frames * 2000 us = 60000 us -> floor(60000 / 16683) = 3 absorbed refreshes -> 33 refreshes for 30 ticks! */
    if (refreshes_used < 33 || refreshes_used > 34) {
        fprintf(stderr, "FAIL: 60Hz +2ms/frame expected 33 refreshes for 30 ticks, got %u\n", refreshes_used);
        return 3;
    }
    if (melee_pace_late_total() != late_before) {
        fprintf(stderr, "FAIL: deliberate time-sync yield counted as late (%u -> %u)\n", late_before, melee_pace_late_total());
        return 4;
    }
    printf("pace_timesync 60hz_slowdown: ok (30 ticks over %u refreshes, 0 late)\n", refreshes_used);

    /* 3. H1 regression: >600 refreshes (>10 s, past MELEE_PACE_ANCHOR_MAX_REFRESHES).
     *    Must NOT compound phase offsets into 25-30 ms frames; wakes stay tightly pinned to vblank. */
    g_net_active = 0;
    (void)melee_pace_net_timesync(last_vc); /* reset credit */
    g_net_active = 1;
    g_adj_ns = 1000000ull; /* +1000 us/frame = ~17.683 ms/tick */
    g_adj_signed_us = 0;
    late_before = melee_pace_late_total();
    uint32_t h1_start_vc = last_vc;
    uint64_t h1_start_us = g_now_us;
    uint64_t max_vblank_offset = 0;
    for (int f = 0; f < 900; f++) {
        advance_to_next_vblank(&last_vc);
        last_vc = melee_pace_net_timesync(last_vc);
        /* Measure how far past the vblank edge we woke: must stay tightly pinned (< 500 us)! */
        uint64_t vblank_offset = g_now_us % MELEE_PACE_REFRESH_US;
        if (vblank_offset > max_vblank_offset) max_vblank_offset = vblank_offset;
        int due = melee_pace_samples_due(&dummy_alarm);
        if (due != 1) {
            fprintf(stderr, "FAIL: H1 frame %d delivered %d ticks (expected 1)\n", f, due);
            return 5;
        }
        g_now_us += 6000u; /* 6 ms game + render work */
    }
    uint32_t h1_ref = last_vc - h1_start_vc;
    uint64_t h1_avg_us = (g_now_us - h1_start_us) / 900u;
    /* Expected yields: floor(900 * 1000 / 16683) = 53 -> 953 refreshes, avg ~17666 us (never 25-30 ms!). */
    if (h1_ref < 952 || h1_ref > 955 || h1_avg_us > 18500 || max_vblank_offset > 500) {
        fprintf(stderr, "FAIL: H1 >600 refreshes runaway/drift (ref=%u avg=%llu us max_vb_off=%llu us)\n",
                h1_ref, (unsigned long long)h1_avg_us, (unsigned long long)max_vblank_offset);
        return 6;
    }
    if (melee_pace_late_total() != late_before) {
        fprintf(stderr, "FAIL: H1 counted %u false late frames\n", melee_pace_late_total() - late_before);
        return 7;
    }
    printf("pace_timesync h1_over_600_refreshes: ok (900 ticks over %u refreshes, avg %llu us, max vblank off %llu us)\n",
           h1_ref, (unsigned long long)h1_avg_us, (unsigned long long)max_vblank_offset);

    /* 4. Clamping: extreme +50 ms capped at +2500 us/frame (takes 7 frames to yield 1 refresh, not 1);
     *    extreme -9 ms capped at -1500 us/frame and credit never goes negative. */
    g_net_active = 0;
    (void)melee_pace_net_timesync(last_vc); /* reset credit to 0 */
    g_net_active = 1;
    g_adj_ns = 50000000ull; /* 50 ms -> must clamp to +2500 us/frame */
    g_adj_signed_us = 0;
    int yield_at = -1;
    for (int f = 1; f <= 10; f++) {
        advance_to_next_vblank(&last_vc);
        uint32_t before_vc = last_vc;
        last_vc = melee_pace_net_timesync(last_vc);
        (void)melee_pace_samples_due(&dummy_alarm);
        if (last_vc > before_vc) { yield_at = f; break; }
    }
    /* ceil(16683 / 2500) = 7 */
    if (yield_at != 7) {
        fprintf(stderr, "FAIL: positive clamp yielded at frame %d (expected 7 for +2500 us cap)\n", yield_at);
        return 8;
    }

    /* Reset credit, add 5 * 2500 = 12500 us, apply 1 frame of -9000 us (clamps to -1500 -> 11000 us),
     * then feed +2500 us frames: must take 3 more frames (11000+7500=18500 >= 16683), NOT 2! */
    g_net_active = 0;
    (void)melee_pace_net_timesync(last_vc);
    g_net_active = 1;
    g_adj_ns = 2500000ull;
    g_adj_signed_us = 0;
    for (int f = 0; f < 5; f++) {
        advance_to_next_vblank(&last_vc);
        last_vc = melee_pace_net_timesync(last_vc);
        (void)melee_pace_samples_due(&dummy_alarm);
    }
    g_adj_ns = 0;
    g_adj_signed_us = -9000; /* clamps to -1500 -> 11000 us */
    advance_to_next_vblank(&last_vc);
    last_vc = melee_pace_net_timesync(last_vc);
    (void)melee_pace_samples_due(&dummy_alarm);

    g_adj_ns = 2500000ull;
    g_adj_signed_us = 0;
    int yield_after_neg = -1;
    for (int f = 1; f <= 5; f++) {
        advance_to_next_vblank(&last_vc);
        uint32_t before_vc = last_vc;
        last_vc = melee_pace_net_timesync(last_vc);
        (void)melee_pace_samples_due(&dummy_alarm);
        if (last_vc > before_vc) { yield_after_neg = f; break; }
    }
    if (yield_after_neg != 3) {
        fprintf(stderr, "FAIL: negative clamp yielded after %d frames (expected 3)\n", yield_after_neg);
        return 9;
    }

    /* Repeated negative adjustments must floor at 0 (never negative) */
    g_adj_ns = 0;
    g_adj_signed_us = -9000;
    for (int f = 0; f < 20; f++) {
        advance_to_next_vblank(&last_vc);
        last_vc = melee_pace_net_timesync(last_vc);
        (void)melee_pace_samples_due(&dummy_alarm);
    }
    g_adj_ns = 2500000ull;
    g_adj_signed_us = 0;
    int yield_from_zero = -1;
    for (int f = 1; f <= 10; f++) {
        advance_to_next_vblank(&last_vc);
        uint32_t before_vc = last_vc;
        last_vc = melee_pace_net_timesync(last_vc);
        (void)melee_pace_samples_due(&dummy_alarm);
        if (last_vc > before_vc) { yield_from_zero = f; break; }
    }
    if (yield_from_zero != 7) {
        fprintf(stderr, "FAIL: floor-at-0 yielded at frame %d (expected 7)\n", yield_from_zero);
        return 10;
    }
    printf("pace_timesync clamping: ok (+2500 cap -> 7f, -1500 cap -> 3f, floor=0 -> 7f)\n");

    /* 5. Active 30 Hz netplay (div == 2): preserves 2-tick-per-picture cadence cleanly */
    g_net_active = 0;
    (void)melee_pace_net_timesync(last_vc);
    g_net_active = 1;
    g_opts.frame_rate = 2; /* 30 Hz */
    g_adj_ns = 2500000ull; /* +2500 us per picture */
    int pics30 = 0, ticks30 = 0;
    uint32_t start30 = last_vc;
    for (int p = 0; p < 16; p++) {
        advance_to_next_vblank(&last_vc);
        last_vc = melee_pace_net_timesync(last_vc);
        int due = melee_pace_samples_due(&dummy_alarm);
        if (due == 0) {
            advance_to_next_vblank(&last_vc);
            due = melee_pace_samples_due(&dummy_alarm);
        }
        if (due != 2) {
            fprintf(stderr, "FAIL: 30Hz netplay picture %d delivered %d ticks (expected 2)\n", p, due);
            return 11;
        }
        pics30++;
        ticks30 += due;
        g_now_us += 6000u;
    }
    uint32_t ref30 = last_vc - start30;
    if (ticks30 != 32 || ref30 < 34 || ref30 > 35) {
        fprintf(stderr, "FAIL: 30Hz netplay expected 32 ticks over 34 refreshes, got %d over %u\n", ticks30, ref30);
        return 12;
    }
    printf("pace_timesync 30hz_cadence: ok (%d pics, %d ticks over %u refreshes)\n", pics30, ticks30, ref30);

    /* 6. menu30 stays suppressed during netplay, works again offline */
    g_opts.frame_rate = 0; /* Auto */
    melee_pace_scene(2); /* forced menu30 scene */
    if (melee_pace_target_hz() != 60) {
        fprintf(stderr, "FAIL: menu30 was NOT suppressed during netplay\n");
        return 13;
    }
    g_net_active = 0;
    if (melee_pace_target_hz() != 30) {
        fprintf(stderr, "FAIL: menu30 did not work offline\n");
        return 14;
    }
    printf("pace_timesync menu30: ok\n");
    printf("all pace_timesync tests passed\n");
    return 0;
}
