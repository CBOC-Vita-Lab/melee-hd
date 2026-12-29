/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Test builds: a low-priority thread that logs, every 2 s, whether the game is moving - retraces, presented frames (vglSwapBuffers,
 * counted through -Wl,--wrap=vglSwapBuffers), DVD reads since the last line, and the game thread's state (running / waiting on what,
 * CPU time used).  A boot that hangs with a black screen then shows where it stands.  Off in release builds. */
#include "vita_cores.h"
#include "vita_log.h"
#include "vita_options.h"
#include "vita_pace.h"
#include <psp2/kernel/processmgr.h>

#include <psp2/kernel/threadmgr.h>

#if !(defined(MELEE_VITA_RELEASE) && !defined(MELEE_VITA_RENDER_TRACE))
unsigned int VIGetRetraceCount(void);   /* u32 in the SDK headers (not included here) */
void melee_vita_dvd_log_stats(const char* phase);
void melee_vita_os_irq_state(int* depth, int* delivering);
void melee_vita_os_log_yield_stats(void);
extern void melee_hitch_poll(void) __attribute__((weak));
unsigned long long gxglue_frontend_ns(void);
unsigned long long gxglue_backend_ns(void);
unsigned long long gxglue_stream_bytes(void);
unsigned long long gxglue_frames(void);

static volatile unsigned s_swaps;
static SceUID s_game_thread = -1;

void melee_vita_watchdog_note_swap(void)
{
    __atomic_add_fetch(&s_swaps, 1u, __ATOMIC_RELAXED);
}

#ifndef MELEE_HD_BACKEND_GXM
void __real_vglSwapBuffers(unsigned char has_commondialog);
void __wrap_vglSwapBuffers(unsigned char has_commondialog)
{
    melee_vita_watchdog_note_swap();
    __real_vglSwapBuffers(has_commondialog);
}
#endif

static int watchdog_main(SceSize args, void* argp)
{
    (void) args;
    (void) argp;
    /* MELEE_WATCHDOG_DUMP=<s> (config.txt): when neither a retrace nor a frame happened for that many seconds, crash this thread on
     * purpose so the system writes a core dump with every thread's registers (ux0:data/psp2core-*.psp2dmp): where the game is stuck. */
    const unsigned dump_after = (unsigned) melee_cfg_int("MELEE_WATCHDOG_DUMP", 0);
    unsigned last_progress = 0, still = 0;
    for (unsigned tick = 1;; ++tick) {
        SceKernelThreadInfo info;
        sceKernelDelayThread(2 * 1000 * 1000);
        melee_keep_awake_service(sceKernelGetProcessTimeWide());   /* a game thread stuck in a load must not let VitaOS suspend an unattended run */
        {
            const unsigned progress = VIGetRetraceCount() + s_swaps;
            still = progress == last_progress ? still + 2u : 0u;
            last_progress = progress;
            if (dump_after != 0 && still >= dump_after) {
                melee_vita_log_info("FATAL [WATCHDOG] no retrace or frame for %us: crashing the watchdog thread for a core dump", still);
                melee_vita_log_stop();
                *(volatile unsigned*) 0x4 = 0xDEAD;
            }
        }
        info.size = sizeof(info);
        int st = s_game_thread >= 0 ? sceKernelGetThreadInfo(s_game_thread, &info) : -1;
        melee_vita_log_info("[WATCHDOG] t=%us retraces=%u swaps=%u game: status=0x%X waitType=0x%X waitId=0x%X runClocks=%llu cpu=%d",
                            tick * 2u, VIGetRetraceCount(), (unsigned) s_swaps, st >= 0 ? (unsigned) info.status : 0u,
                            st >= 0 ? (unsigned) info.waitType : 0u, st >= 0 ? (unsigned) info.waitId : 0u,
                            st >= 0 ? (unsigned long long) info.runClocks : 0ull, st >= 0 ? info.currentCpuId : -1);
        { int d = 0, dl = 0; melee_vita_os_irq_state(&d, &dl); melee_vita_log_info("[WATCHDOG] irq depth %d, alarms delivering %d", d, dl); }
        {
            /* renderer cost per GX frame over the last 2 s (front end = FIFO parse/state/decode, back end = vitaGL submission) */
            static unsigned long long pfe, pbe, pby, pfr; static unsigned prt, psw;
            const unsigned long long fe = gxglue_frontend_ns(), be = gxglue_backend_ns(), by = gxglue_stream_bytes(), fr = gxglue_frames();
            const unsigned rt = VIGetRetraceCount(), sw = s_swaps;
            const unsigned long long dfr = fr > pfr ? fr - pfr : 1;
            melee_vita_log_info("[WATCHDOG] per GX frame: fe %.2f ms, be %.2f ms, fifo %llu KiB; %llu GX frames, %u swaps, %u retraces in 2 s",
                                (double) (fe - pfe) / 1e6 / (double) dfr, (double) (be - pbe) / 1e6 / (double) dfr, (by - pby) / 1024ull / dfr,
                                fr - pfr, sw - psw, rt - prt);
            pfe = fe; pbe = be; pby = by; pfr = fr; prt = rt; psw = sw;
        }
        {   /* a card operation that waits for its completion is delivered by melee_vita_card_poll: is it being called, is one waiting? */
            extern int melee_vita_card_busy(void); extern unsigned melee_vita_card_poll_count(void);
            melee_vita_log_info("[WATCHDOG] card: completions/saves waiting %d, polls so far %u", melee_vita_card_busy(), melee_vita_card_poll_count());
        }
        melee_vita_os_log_yield_stats();
        if (melee_hitch_poll != NULL) melee_hitch_poll();   /* vgx_prewarm.cpp: the [HITCH] lines (MELEE_HITCH) */
        melee_vita_dvd_log_stats("watchdog");
        melee_vita_log_flush();   /* ordinary lines are only buffered by the threads that print them */
    }
    return 0;
}

void melee_vita_watchdog_start(void)
{
    s_game_thread = sceKernelGetThreadId();
    SceUID t = sceKernelCreateThread("melee_watchdog", watchdog_main, 0x10000100 + 20, 64 * 1024, 0,
                                     melee_cores_mask(MELEE_ROLE_HELPER), NULL);
    if (t >= 0) {
        if (sceKernelStartThread(t, 0, NULL) < 0) {
            sceKernelDeleteThread(t);
            t = -1;
        }
    }
    melee_vita_log_info("[WATCHDOG] started (0x%X), game thread 0x%X", (unsigned) t, (unsigned) s_game_thread);
}
#else
void melee_vita_watchdog_start(void) {}
#endif
