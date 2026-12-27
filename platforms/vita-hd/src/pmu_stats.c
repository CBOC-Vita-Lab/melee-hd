/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Where the cycles of the game / front end / back end threads go, from the Cortex-A9's own counters (test builds; MELEE_PMU=1, off by default).
 *
 * The SDK's ScePerf library counts six events per thread.  Whether a retail console lets a game use it is not known: every call is checked, and the
 * first refusal is logged with its code and ends it.  The library is a weak import (-lScePerf_stub_weak on the link line); without it this says so.
 * Each window (4 s, below the counters' 32-bit range at 500 MHz) gives one "[PMU]" line per thread: the share of its running time stalled on
 *   d$    data cache misses              (0x61)
 *   dtlb  page walks for data            (0x83: main TLB miss, data side)
 *   itlb  page walks for code            (0x82: main TLB miss, instruction side)
 *   i$    instruction cache misses       (0x60)
 *   wr    a full store buffer            (0x81)
 * and the data lines refilled per second (0x03).  dtlb + itlb is the most that larger pages can give back. */
#include <stdint.h>
#include <string.h>

void melee_pmu_start(void);
void melee_pmu_note_thread(const char* name);   /* called by a thread about itself (vgx front end / back end), any time */

#if defined(__vita__) && !defined(MELEE_VITA_RELEASE)

#include "vita_log.h"
#include "vita_options.h"

#include <stdio.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/perf.h>
#include <psp2/sysmodule.h>

#pragma weak scePerfArmPmonReset
#pragma weak scePerfArmPmonSelectEvent
#pragma weak scePerfArmPmonStart
#pragma weak scePerfArmPmonStop
#pragma weak scePerfArmPmonGetCounterValue

#define PMU_COUNTERS 6
#define PMU_THREADS 3
#define PMU_WINDOW_US 4000000u
static const uint8_t kEvent[PMU_COUNTERS] = {
    SCE_PERF_ARM_PMON_DCACHE_STALL, SCE_PERF_ARM_PMON_DATA_MAINTLB_STALL, SCE_PERF_ARM_PMON_INST_MAINTLB_STALL,
    SCE_PERF_ARM_PMON_ICACHE_STALL, SCE_PERF_ARM_PMON_WRITE_STALL, SCE_PERF_ARM_PMON_DCACHE_MISS,
};
static struct { char name[8]; volatile int tid; int armed; uint64_t run0; } s_thr[PMU_THREADS];
static volatile int s_count;

void melee_pmu_note_thread(const char* name)
{
    const int i = __atomic_fetch_add(&s_count, 1, __ATOMIC_ACQ_REL);
    if (i >= PMU_THREADS) return;
    snprintf(s_thr[i].name, sizeof s_thr[i].name, "%s", name);
    __atomic_store_n(&s_thr[i].tid, sceKernelGetThreadId(), __ATOMIC_RELEASE);
}

/* A linked import is code the system wrote: a jump (movw / movt / bx r12) or a kernel call (mov(w) r12 / svc / bx lr).  See kubridge_guard.cpp. */
static int linked(const void* fn)
{
    const volatile uint32_t* w = (const volatile uint32_t*) ((uintptr_t) fn & ~(uintptr_t) 3);
    if (w == NULL) return 0;
    if ((w[0] & 0xFFF0F000u) == 0xE300C000u && (w[1] & 0xFFF0F000u) == 0xE340C000u && w[2] == 0xE12FFF1Cu) return 1;
    return ((w[0] & 0xFFF0F000u) == 0xE300C000u || (w[0] & 0xFFFFF000u) == 0xE3A0C000u) && w[1] == 0xEF000000u && w[2] == 0xE12FFF1Eu;
}

static uint64_t run_us(int tid)
{
    SceKernelThreadInfo info;
    memset(&info, 0, sizeof info);
    info.size = sizeof info;
    return sceKernelGetThreadInfo(tid, &info) < 0 ? 0 : (uint64_t) info.runClocks;
}

static int arm(int i)
{
    const int tid = s_thr[i].tid;
    unsigned c;
    int rc = scePerfArmPmonReset(tid);
    for (c = 0; rc >= 0 && c < PMU_COUNTERS; ++c) rc = scePerfArmPmonSelectEvent(tid, c, kEvent[c]);
    if (rc >= 0) rc = scePerfArmPmonStart(tid);
    if (rc >= 0) { s_thr[i].armed = 1; s_thr[i].run0 = run_us(tid); }
    return rc;
}

static double mhz(void)
{
    uint32_t n = 250000u;
    double best = 1.0;
    int lap;
    for (lap = 0; lap < 3; ++lap) {
        const uint64_t t0 = sceKernelGetProcessTimeWide();
        uint64_t t1;
        n = 250000u;
        __asm__ volatile(".balign 8\n1: subs %0, %0, #1\n\tbne 1b" : "+r"(n) : : "cc");
        t1 = sceKernelGetProcessTimeWide();
        if (t1 > t0 && 250000.0 / (double) (t1 - t0) > best) best = 250000.0 / (double) (t1 - t0);
    }
    return best;
}

static int pmu_main(SceSize args, void* argp)
{
    int i, c;
    (void) args;
    (void) argp;
    for (;;) {
        const double m = mhz();
        const int have = s_count < PMU_THREADS ? s_count : PMU_THREADS;
        for (i = 0; i < have; ++i) {
            if (s_thr[i].tid <= 0) continue;
            if (s_thr[i].armed) {
                const uint64_t run = run_us(s_thr[i].tid);
                const double cyc = (double) (run - s_thr[i].run0) * m;
                uint32_t v[PMU_COUNTERS] = { 0 };
                int rc = 0;
                scePerfArmPmonStop(s_thr[i].tid);
                for (c = 0; rc >= 0 && c < PMU_COUNTERS; ++c) rc = scePerfArmPmonGetCounterValue(s_thr[i].tid, (SceUInt32) c, &v[c]);
                if (rc >= 0 && cyc > 1e6)
                    melee_vita_log_boot("[PMU] %-4s run %u ms: stalled d$ %.1f%%, dtlb %.1f%%, itlb %.1f%%, i$ %.1f%%, wr %.1f%%; refills %.2f M", s_thr[i].name,
                                        (unsigned) ((run - s_thr[i].run0) / 1000u), 100.0 * v[0] / cyc, 100.0 * v[1] / cyc, 100.0 * v[2] / cyc, 100.0 * v[3] / cyc, 100.0 * v[4] / cyc, v[5] / 1e6);
                s_thr[i].armed = 0;
            }
            {
                const int rc = arm(i);
                if (rc < 0) {
                    melee_vita_log_boot("[PMU] %s: refused (0x%08X): no counters on this console", s_thr[i].name, (unsigned) rc);
                    return sceKernelExitDeleteThread(0);
                }
            }
        }
        sceKernelDelayThread(PMU_WINDOW_US);
    }
}

void melee_pmu_start(void)
{
    static int done;
    int rc;
    if (done || melee_cfg_int("MELEE_PMU", 0) == 0) return;
    done = 1;
    if (!&scePerfArmPmonReset || !&scePerfArmPmonSelectEvent || !&scePerfArmPmonStart || !&scePerfArmPmonStop || !&scePerfArmPmonGetCounterValue) {
        melee_vita_log_boot("[PMU] not part of this link (no ScePerf stub)");
        return;
    }
    rc = sceSysmoduleLoadModule(SCE_SYSMODULE_PERF);
    if (rc < 0 || !linked((const void*) &scePerfArmPmonReset) || !linked((const void*) &scePerfArmPmonSelectEvent) || !linked((const void*) &scePerfArmPmonStart) ||
        !linked((const void*) &scePerfArmPmonStop) || !linked((const void*) &scePerfArmPmonGetCounterValue)) {
        const uint32_t* w = (const uint32_t*) ((uintptr_t) &scePerfArmPmonReset & ~(uintptr_t) 3);
        melee_vita_log_boot("[PMU] ScePerf is not available (load 0x%08X, import %08X %08X %08X)", (unsigned) rc, (unsigned) w[0], (unsigned) w[1], (unsigned) w[2]);
        return;
    }
    melee_pmu_note_thread("game");
    {
        const SceUID t = sceKernelCreateThread("melee_pmu", pmu_main, 0x10000100 + 30, 16 * 1024, 0, 0x70000, NULL);
        if (t >= 0) sceKernelStartThread(t, 0, NULL);
        melee_vita_log_boot("[PMU] counting (thread 0x%08X)", (unsigned) t);
    }
}

#else

void melee_pmu_start(void) {}
void melee_pmu_note_thread(const char* name) { (void) name; }

#endif
