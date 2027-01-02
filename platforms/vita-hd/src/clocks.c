/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Boot clocks of Melee HD, ported from Galaxy 3.1.2 (vita/vgx-game/entry.cpp: RequestBootClocksEarly, DeferredArmClockRequest, KeepClocks, NoteArmClockGot,
 * ClockWatchThread, MeasureArmMHz).  The owner's consoles run the 500 MHz overclock (a clock plugin / PSVshell profile); a stock console refuses 500 and gets 444.
 *   - bus 222, GPU 222 and crossbar 166 are requested at once (the 444-class clocks every homebrew may set);
 *   - the ARM request is made by a one-shot thread 1 s into the process (GXV_CLOCK_DEFER=0: at once): a clock plugin applies a title's profile 0.25-0.45 s
 *     after the start, and a request that overlaps it can leave the core at 444 under a lock for the whole run (Galaxy: 1 low launch in 40 with the early
 *     request, 0 in 92 deferred).  The request is made only when the core MEASURES below 470 MHz (no profile, or one that did not apply): 500, then 444 if
 *     500 is refused;
 *   - a low-priority thread compares the clocks the system reports with the ones that were granted every 5 s and asks again for any that fell back to the
 *     defaults after a suspend / resume (GXV_CLOCK_KEEP, default 1: only a clock this game asked for AND got is kept; a plugin's profile is left alone);
 *   - a second low-priority thread measures the real ARM clock every 30 s and logs it when it moved (GXV_CLOCK_WATCH, default 1), because under a profile the
 *     system keeps reporting 444.
 * Switches (config.txt keys or environment): MELEE_ARM_MHZ (default 500; 444 or less = ask for that and nothing higher), GXV_VITA_CLOCKS=0 (touch nothing),
 * GXV_VITA_XBAR (default 166), GXV_CLOCK_DEFER, GXV_CLOCK_KEEP, GXV_CLOCK_WATCH, GXV_STOCK_SIM=1 (test: ask for exactly 444). */
#include "clocks.h"
#include "vita_cores.h"
#include "vita_log.h"
#include "vita_options.h"
#include "vita_suspend_watch.h"
#include "vita_run_end.h"
#include "vita_power_flags.h"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>

#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#ifndef MELEE_HD_TITLE_ID
#define MELEE_HD_TITLE_ID "MLHD00001"
#endif

/* Optional subsystem hooks invoked across sleep/resume (weak so tests or stripped builds link cleanly). */
extern void NpLanOnSuspend(void) __attribute__((weak));
extern void NpLanOnResume(void) __attribute__((weak));
extern void np_vita_radio_suspend(void) __attribute__((weak));
extern void melee_vita_audio_request_reopen(void) __attribute__((weak));
extern void melee_vita_audio_on_app_resume(void) __attribute__((weak));
extern void melee_vita_cores_on_resume(void) __attribute__((weak));
extern void melee_vita_pad_power_suspend(void) __attribute__((weak));   /* pad.c (hd/L-ctrl): stop DS3/DS4 actuators; callback-safe */
extern void melee_vita_card_flush_suspend(void) __attribute__((weak));  /* card.c (hd/L-sys): lock-bounded, log-free save flush before sleep */
extern void melee_vita_gxm_power_suspend(void) __attribute__((weak));   /* vgx_host_gxm_hd.cpp: drain display queue before LiveArea/sleep */
extern void melee_vita_gxm_power_resume(void) __attribute__((weak));    /* vgx_host_gxm_hd.cpp: trigger safe GPU/sync recovery on resume */
extern void melee_vita_fastclock_note_resume(void) __attribute__((weak)); /* lock-free signal to reseed SteadyNow() from Wide across sleep/resume */
extern void melee_launch_guard_suspend(void) __attribute__((weak));      /* launch_guard.c: disarm on APP_SUSPEND once the game is running */
extern int melee_bootui_owned(void) __attribute__((weak));              /* bootui_vita.c: 1 while loading/boot UI owns screen */

static volatile int s_keep_arm, s_keep_bus, s_keep_gpu, s_keep_xbar;   /* the clocks this game asked for and got; 0 = not asked for / refused / left to a profile */
static volatile int s_arm_plugin_masked;                                /* 1 when 500 MHz plugin active while getter reports < 400 (PLT-1 measured wake watch) */
static int s_want_arm = 500;
static volatile int s_clock_keep_enabled;

/* One decrement-and-branch pair is one cycle per iteration on the Cortex-A9, so iterations per microsecond = MHz (Galaxy MeasureArmMHz*).  The best of
 * several laps, because anything that interrupts a lap only makes it look slower. */
static unsigned measure_arm_mhz(int laps, uint32_t iterations)
{
    double best = 0.0;
    int lap;
    for (lap = 0; lap < laps; ++lap) {
        uint32_t n = iterations;
        const uint64_t t0 = sceKernelGetProcessTimeWide();
        uint64_t t1;
        __asm__ volatile(".balign 8\n1: subs %0, %0, #1\n\tbne 1b" : "+r"(n) : : "cc");
        t1 = sceKernelGetProcessTimeWide();
        if (t1 > t0) {
            const double mhz = (double) iterations / (double) (t1 - t0);
            if (mhz > best) best = mhz;
        }
    }
    return (unsigned) (best + 0.5);
}
static unsigned measure_arm_mhz_full(void) { return measure_arm_mhz(3, 2000000u); }   /* ~12 ms: start-up only */
static unsigned measure_arm_mhz_quick(void) { return measure_arm_mhz(4, 250000u); }   /* ~1 ms each lap: cheap enough to repeat while the game runs */

static void note_arm_clock_got(int requested)
{
    const int reported = scePowerGetArmClockFrequency();
    s_keep_arm = reported >= requested ? requested : (reported >= 444 && requested > 444 ? 444 : 0);
}

/* Ask for the configured ARM clock: s_want_arm, then 444 when that is refused (and was above 444). */
static void request_arm(int* arm_rc, int* fallback_rc)
{
    *arm_rc = scePowerSetArmClockFrequency(s_want_arm);
    *fallback_rc = 0;
    if (*arm_rc < 0 && s_want_arm > 444) *fallback_rc = scePowerSetArmClockFrequency(444);
    /* A refused request must never leave the core below 444 (a measurement run that asked for 500 without a fallback ended at 333): read it back, and ask for
     * 444 once more if the system still reports less. */
    if (scePowerGetArmClockFrequency() < 444) *fallback_rc = scePowerSetArmClockFrequency(444);
    note_arm_clock_got(*arm_rc >= 0 ? s_want_arm : 444);
    melee_vita_log_info("clocks: ARM request %d MHz rc=0x%08X, fallback 444 rc=0x%08X; the system now reports %d MHz", s_want_arm, (unsigned) *arm_rc,
                        (unsigned) *fallback_rc, scePowerGetArmClockFrequency());
}

static int cfg_on(const char* key, int fallback) { return melee_cfg_int(key, fallback) != 0; }

/* Non-destructive PSVshellPlus v3 ("PSVS0300") 500/222/222/166 MHz auto-profile (Galaxy 3.2.1 / Strikers v2.2):
 * Strictly gated on PSVshellPlus_Kernel.skprx existing (never on ur0:data/PSVshell/profiles alone),
 * never overwrites an existing profile, writes atomically via .tmp -> rename, and skips under GXV_STOCK_SIM=1. */
static void ensure_psvshell_profile(void)
{
    static const uint8_t k_data[28] = {
        'P', 'S', 'V', 'S', '0', '3', '0', '0',
        0x0b, 0x00, 0x00, 0x00,
        0xf4, 0x01, 0x00, 0x00, /* 500 MHz ARM */
        0xde, 0x00, 0x00, 0x00, /* 222 MHz Bus */
        0xde, 0x00, 0x00, 0x00, /* 222 MHz GPU */
        0xa6, 0x00, 0x00, 0x00, /* 166 MHz Xbar */
    };
    static const char* const k_profile = "ur0:data/PSVshell/profiles/" MELEE_HD_TITLE_ID;
    static const char* const k_bak = "ur0:data/PSVshell/profiles/" MELEE_HD_TITLE_ID ".bak";
    static const char* const k_tmp = "ur0:data/PSVshell/profiles/" MELEE_HD_TITLE_ID ".tmp";
    SceIoStat st;
    SceUID fd;
    int written, closed;

    if (!cfg_on("GXV_PSVSHELL_AUTO", 1)) return;
    if (cfg_on("GXV_STOCK_SIM", 0)) return;
    if (s_want_arm < 500) return;
    if (sceIoGetstat("ur0:tai/PSVshellPlus_Kernel.skprx", &st) < 0 &&
        sceIoGetstat("ux0:tai/PSVshellPlus_Kernel.skprx", &st) < 0) {
        return;
    }
    sceIoMkdir("ur0:data/PSVshell", 0777);
    sceIoMkdir("ur0:data/PSVshell/profiles", 0777);
    if (sceIoGetstat(k_profile, &st) >= 0) {
        melee_vita_log_info("psvshell: existing %s profile preserved", MELEE_HD_TITLE_ID);
        return;
    }
    if (sceIoGetstat(k_bak, &st) >= 0 && sceIoRename(k_bak, k_profile) >= 0) {
        melee_vita_log_boot("psvshell: restored %s profile from .bak", MELEE_HD_TITLE_ID);
        return;
    }
    fd = sceIoOpen(k_tmp, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (fd < 0) return;
    written = (int) sceIoWrite(fd, k_data, sizeof(k_data));
    if (written == (int) sizeof(k_data)) {
        const int sr = sceIoSyncByFd(fd, 0);
        if (sr < 0 && sr != (int) 0x80010016 && sr != (int) 0x80010058 && sr != (int) 0x80010086)
            written = -1;
    }
    closed = sceIoClose(fd);
    if (written == (int) sizeof(k_data) && closed >= 0 && sceIoRename(k_tmp, k_profile) >= 0) {
        melee_vita_log_boot("psvshell: wrote 500/222/222/166 MHz profile (%s)", k_profile);
    } else {
        sceIoRemove(k_tmp);
    }
}

/* Record an existing 500 MHz plugin profile without clobbering it (Strikers v2.2 PLT-1):
 * called only when the ARM core already measures >= 470 MHz.  PSVshell / PSVshellPlus / LOLIcon
 * can report either < 400 MHz OR 444 MHz from scePowerGetArmClockFrequency() while holding 500 MHz,
 * so NEVER arm a 444 getter-floor in s_keep_arm (which would clobber 500 -> 444 across sleep/resume);
 * always leave s_keep_arm = 0 and arm the 3-reading measured post-sleep watch instead. */
static void note_plugin_arm_profile(void)
{
    __atomic_store_n(&s_keep_arm, 0, __ATOMIC_RELEASE);
    __atomic_store_n(&s_arm_plugin_masked, 1, __ATOMIC_RELEASE);
}

static int clock_thread_mask(void)
{
    const int mask = melee_cores_mask(MELEE_ROLE_CLOCK);
    return mask ? mask : 0x60000;
}

static void pin_to_clock_cores(void) { sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), clock_thread_mask()); }

static int deferred_arm_request(SceSize args, void* argp)
{
    const uint64_t elapsed = sceKernelGetProcessTimeWide();
    unsigned pre;
    int arm = 0, fallback = 0;
    (void) args; (void) argp;
    pin_to_clock_cores();   /* the measuring loops spin for ~12 ms: not on the game's core */
    if (elapsed < 650000u) sceKernelDelayThread((SceUInt) (650000u - elapsed));
    pre = measure_arm_mhz_full();
    if (cfg_on("GXV_STOCK_SIM", 0)) {
        s_want_arm = 444;
        arm = scePowerSetArmClockFrequency(444);
        note_arm_clock_got(444);
        melee_vita_log_boot("clocks: GXV_STOCK_SIM=1: asked for 444 MHz (rc=0x%08X); the ARM core measured %u MHz before and %u MHz now", (unsigned) arm, pre,
                            measure_arm_mhz_quick());
        return sceKernelExitDeleteThread(0);
    }
    if (pre < 470u) {
        request_arm(&arm, &fallback);
    } else {
        note_plugin_arm_profile();
    }
    melee_vita_log_boot("clocks: 650 ms into the process the ARM core measures %u MHz (%s; arm_rc=0x%08X fallback_rc=0x%08X); now %u MHz", pre,
                        pre < 470u ? "asked for the configured clock" : "a profile is in place: no request", (unsigned) arm, (unsigned) fallback,
                        measure_arm_mhz_quick());
    return sceKernelExitDeleteThread(0);
}

/* Ask again for every clock this game asked for and got that the system now reports lower (after a sleep they are back at the console's defaults).
 * Returns 1 when something was below its granted value. */
static int restore_clocks(const char* why, unsigned* logged)
{
    const int keep_arm = __atomic_load_n(&s_keep_arm, __ATOMIC_ACQUIRE);
    const int want_bus = s_keep_bus, want_gpu = s_keep_gpu, want_xbar = s_keep_xbar;
    const int arm = scePowerGetArmClockFrequency(), bus = scePowerGetBusClockFrequency(), gpu = scePowerGetGpuClockFrequency(),
              xbar = scePowerGetGpuXbarClockFrequency();
    const int want_arm = keep_arm;
    if (arm >= want_arm && bus >= want_bus && gpu >= want_gpu && xbar >= want_xbar) return 0;
    if (want_arm > 0 && arm < want_arm) {
        const int req = s_want_arm > want_arm ? s_want_arm : want_arm;
        if (scePowerSetArmClockFrequency(req) < 0 && req > 444) scePowerSetArmClockFrequency(444);
        if (want_arm >= 444 && scePowerGetArmClockFrequency() < 444) scePowerSetArmClockFrequency(444);
    }
    if (bus < want_bus) scePowerSetBusClockFrequency(want_bus);
    if (gpu < want_gpu) scePowerSetGpuClockFrequency(want_gpu);
    if (xbar < want_xbar) scePowerSetGpuXbarClockFrequency(want_xbar);
    if (*logged < 12u) {
        ++*logged;
        melee_vita_log_info("clocks: %s: were CPU %d, bus %d, GPU %d, xbar %d MHz (the game had %d, %d, %d, %d); asked again: now %d, %d, %d, %d",
                            why, arm, bus, gpu, xbar, want_arm, want_bus, want_gpu, want_xbar, scePowerGetArmClockFrequency(),
                            scePowerGetBusClockFrequency(), scePowerGetGpuClockFrequency(), scePowerGetGpuXbarClockFrequency());
    }
    return 1;
}

static unsigned s_restore_logged;

/* An application's clocks can be back at the console's defaults after it slept: compare with what was granted and ask again (Galaxy KeepClocks).  This is
 * the fallback every 5 s; a resume is handled at once by power_thread. */
static int keep_thread(SceSize args, void* argp)
{
    (void) args; (void) argp;
    pin_to_clock_cores();
    for (;;) {
        sceKernelDelayThread(5u * 1000u * 1000u);
        (void) restore_clocks("GXV_CLOCK_KEEP", &s_restore_logged);
    }
    return 0;
}

/* The power callback + silent standby detector (ported from nhl3on3/vita_powerwatch.cpp and Galaxy g314):
 * - Suppresses Sony's initial boot status callback (notifyCount <= 1 or < 2.5 s after registration, e.g. 0x00401000 / 0x00401080)
 *   so AFTER_SYSTEM_RESUME at boot never triggers spurious resume/reopen actions or falsely arms s_saw_suspend.
 * - Tracks genuine system resumes vs plain APP_RESUME (PS-button return) separately: system resume / silent standby (> 3 s wall - proc gap)
 *   bumps resume_epoch & app_resume_epoch, restores clocks, requests audio reopen, reprobes Core 3, and signals online/radio teardown;
 *   plain APP_RESUME bumps app_resume_epoch and arms audio's 150 ms drain-stall watchdog without causing an audio gap.
 * - Callback itself does ONLY lock-free atomics (never stdio/logging inside Sony's ScePower callback). */
enum {
    kPowerSuspendMask = SCE_POWER_CB_SYSTEM_SUSPEND | SCE_POWER_CB_APP_SUSPEND |
                        SCE_POWER_CB_THERMAL_SUSPEND | SCE_POWER_CB_LOW_BATTERY_SUSPEND,
    kPowerSysResumeExplicitMask = SCE_POWER_CB_SYSTEM_RESUMING | SCE_POWER_CB_SYSTEM_RESUME,
    kPowerAppResumeMask = SCE_POWER_CB_APP_RESUME | SCE_POWER_CB_APP_RESUMING,
    kPowerExplicitResumeMask = kPowerSysResumeExplicitMask | kPowerAppResumeMask
};

static volatile unsigned s_power_flags;
static volatile uint64_t s_reg_proc_us;
static volatile uint64_t s_cb_proc_us;
static volatile int s_saw_suspend;
static volatile uint32_t s_resume_epoch;
static volatile uint32_t s_app_resume_epoch;
static volatile uint32_t s_cb_gen;
static volatile unsigned s_suspend_flags;   /* the last counted suspend report */
static volatile int s_doubtful;             /* it left the picture on (vita_power_flags.h) and nothing has answered it yet */
static volatile uint32_t s_sys_resume_gen;
static volatile uint32_t s_net_sleep_gen;   /* resumes the power callback reported: the only ones that end network play */
static volatile uint32_t s_app_resume_gen;
static volatile uint32_t s_suspend_gen;
static volatile uint32_t s_net_suspend_gen; /* of those, the ones that are no charging-state change (vita_power_flags.h): they end network play */
static int s_gxm_suspended;   /* power thread only (the callback runs inside its wait) */
static uint32_t s_poll_seen_suspend;
static uint32_t s_poll_seen_sys_resume;

uint32_t melee_vita_resume_epoch(void)
{
    return __atomic_load_n(&s_resume_epoch, __ATOMIC_ACQUIRE);
}

uint32_t melee_vita_app_resume_epoch(void)
{
    return __atomic_load_n(&s_app_resume_epoch, __ATOMIC_ACQUIRE);
}

void melee_vita_power_poll(void)
{
    const uint32_t cur_susp = __atomic_load_n(&s_net_suspend_gen, __ATOMIC_ACQUIRE);
    const uint32_t cur_res = __atomic_load_n(&s_net_sleep_gen, __ATOMIC_ACQUIRE);
    if (cur_susp != s_poll_seen_suspend) {
        s_poll_seen_suspend = cur_susp;
        if (cur_res == s_poll_seen_sys_resume && NpLanOnSuspend != NULL) {
            NpLanOnSuspend();
        }
    }
    if (cur_res != s_poll_seen_sys_resume) {
        s_poll_seen_sys_resume = cur_res;
        if (np_vita_radio_suspend != NULL) np_vita_radio_suspend();
        if (NpLanOnResume != NULL) NpLanOnResume();
    }
}

static uint64_t wall_us(void)
{
    struct timespec ts;
    ts.tv_sec = 0;
    ts.tv_nsec = 0;
    clock_gettime(CLOCK_REALTIME, &ts);
    return (uint64_t) ts.tv_sec * 1000000ull + (uint64_t) (ts.tv_nsec / 1000);
}

static int power_callback(int notify_id, int count, int arg, void* common)
{
    const uint64_t now_p = (uint64_t) sceKernelGetProcessTimeWide();
    const uint64_t reg_p = __atomic_load_n(&s_reg_proc_us, __ATOMIC_ACQUIRE);
    const unsigned flags = (unsigned) arg;
    const int explicit_resume = (flags & (unsigned) kPowerExplicitResumeMask) != 0u;
    const int in_boot_grace =
        (count <= 1) || (reg_p != 0u && now_p >= reg_p && (now_p - reg_p) < 2500000ull);
    int has_suspend, has_after_resume, has_sys_resume_explicit, has_app_resume;
    int genuine_sys_resume, genuine_app_resume;
    (void) notify_id;
    (void) common;

    __atomic_fetch_or(&s_power_flags, flags, __ATOMIC_ACQ_REL);
    if (in_boot_grace && !explicit_resume) {
        /* A suspend reported alone can look like the boot status message (count 1): still write a buffered save and stop rumble (both are
         * nothing to do at boot).  The picture is left alone. */
        if ((flags & (unsigned) kPowerSuspendMask) != 0u && (flags & (unsigned) SCE_POWER_CB_AFTER_SYSTEM_RESUME) == 0u) {
            if (melee_vita_pad_power_suspend) melee_vita_pad_power_suspend();
            if (melee_vita_card_flush_suspend) melee_vita_card_flush_suspend();
        }
        return 0;
    }

    has_suspend = (flags & (unsigned) kPowerSuspendMask) != 0u;
    has_after_resume = (flags & (unsigned) SCE_POWER_CB_AFTER_SYSTEM_RESUME) != 0u;
    has_sys_resume_explicit = (flags & (unsigned) kPowerSysResumeExplicitMask) != 0u;
    has_app_resume = melee_power_app_resume(flags, s_gxm_suspended);

    if (has_suspend && !explicit_resume && !has_after_resume) {
        const int doubtful = melee_power_doubtful_suspend(flags);
        if (!doubtful) __atomic_store_n(&s_saw_suspend, 1, __ATOMIC_RELEASE);
        __atomic_store_n(&s_suspend_flags, flags, __ATOMIC_RELEASE);
        __atomic_store_n(&s_doubtful, doubtful, __ATOMIC_RELEASE);
        __atomic_fetch_add(&s_suspend_gen, 1u, __ATOMIC_ACQ_REL);
        if (melee_vita_pad_power_suspend) melee_vita_pad_power_suspend();   /* no rumble running through sleep */
        if (melee_vita_card_flush_suspend) melee_vita_card_flush_suspend();
        if (!doubtful) {
            __atomic_fetch_add(&s_net_suspend_gen, 1u, __ATOMIC_ACQ_REL);
            if (melee_vita_gxm_power_suspend) melee_vita_gxm_power_suspend();
            s_gxm_suspended = 1;
        }
    }

    genuine_sys_resume =
        has_sys_resume_explicit ||
        (has_after_resume && !has_suspend && __atomic_load_n(&s_saw_suspend, __ATOMIC_ACQUIRE) != 0);
    genuine_app_resume = !genuine_sys_resume && has_app_resume;

    if (genuine_sys_resume || genuine_app_resume) {
        if (melee_vita_fastclock_note_resume != NULL) melee_vita_fastclock_note_resume();
        if (melee_vita_gxm_power_resume != NULL) melee_vita_gxm_power_resume();
        s_gxm_suspended = 0;
        __atomic_store_n(&s_doubtful, 0, __ATOMIC_RELEASE);
    }

    if (genuine_sys_resume) {
        const uint64_t prev_p = __atomic_exchange_n(&s_cb_proc_us, now_p, __ATOMIC_ACQ_REL);
        __atomic_fetch_add(&s_resume_epoch, 1u, __ATOMIC_ACQ_REL);
        __atomic_fetch_add(&s_app_resume_epoch, 1u, __ATOMIC_ACQ_REL);
        __atomic_fetch_add(&s_cb_gen, 1u, __ATOMIC_ACQ_REL);
        if ((flags & (unsigned) (SCE_POWER_CB_SYSTEM_RESUME | SCE_POWER_CB_AFTER_SYSTEM_RESUME)) != 0u) {
            __atomic_store_n(&s_saw_suspend, 0, __ATOMIC_RELEASE);
        }
        /* Coalesce multi-phase resume callbacks (RESUMING / RESUME / AFTER_SYSTEM_RESUME) within 1.5 s. */
        if (prev_p == 0u || (now_p >= prev_p && (now_p - prev_p) > 1500000ull)) {
            __atomic_fetch_add(&s_sys_resume_gen, 1u, __ATOMIC_ACQ_REL);
            __atomic_fetch_add(&s_net_sleep_gen, 1u, __ATOMIC_ACQ_REL);
            if (melee_vita_audio_request_reopen != NULL) melee_vita_audio_request_reopen();
        }
    } else if (genuine_app_resume && (flags & (unsigned) SCE_POWER_CB_APP_RESUME) != 0u) {
        /* (APP_RESUMING alone resumes the picture above but is not counted as a return) */
        __atomic_store_n(&s_saw_suspend, 0, __ATOMIC_RELEASE);
        __atomic_fetch_add(&s_app_resume_epoch, 1u, __ATOMIC_ACQ_REL);
        __atomic_fetch_add(&s_app_resume_gen, 1u, __ATOMIC_ACQ_REL);
        if (melee_vita_audio_on_app_resume != NULL) melee_vita_audio_on_app_resume();
    }
    return 0;
}

static int power_thread(SceSize args, void* argp)
{
    static const unsigned retry_ms[4] = { 500u, 1500u, 3000u, 4500u };
    int cb, rc;
    unsigned logged = 0;
    int retry = 4;                      /* index into retry_ms of the next look; 4 = none pending */
    unsigned waited_ms = 0;
    unsigned wake_low_run = 0;
    unsigned wake_measured_tries = 0;
    unsigned measured_restore_logs = 0;
    uint64_t resume_at_us = 0;
    uint64_t last_wall, last_proc;
    uint32_t seen_cb_gen, seen_sys_resume_gen, seen_app_resume_gen;
    MeleeSuspendWatch suspend_watch = { 0u, 0u };
    uint32_t seen_suspend_gen, away_epoch = 0u;
    uint64_t away_wall = 0u;
    unsigned away_lines = 0u;
    int away = 0;
    (void) args; (void) argp;
    pin_to_clock_cores();
    cb = sceKernelCreateCallback("melee_power", 0, power_callback, NULL);
    __atomic_store_n(&s_reg_proc_us, (uint64_t) sceKernelGetProcessTimeWide(), __ATOMIC_RELEASE);
    rc = cb >= 0 ? scePowerRegisterCallback(cb) : cb;
    if (rc < 0 && cb >= 0) sceKernelDeleteCallback(cb);
    melee_vita_log_info("clocks: power callback 0x%08X, registered 0x%08X (sleep/resume & silent standby watcher active)", (unsigned) cb, (unsigned) rc);
    last_wall = wall_us();
    last_proc = (uint64_t) sceKernelGetProcessTimeWide();
    seen_cb_gen = __atomic_load_n(&s_cb_gen, __ATOMIC_ACQUIRE);
    seen_sys_resume_gen = __atomic_load_n(&s_sys_resume_gen, __ATOMIC_ACQUIRE);
    seen_app_resume_gen = __atomic_load_n(&s_app_resume_gen, __ATOMIC_ACQUIRE);
    seen_suspend_gen = __atomic_load_n(&s_suspend_gen, __ATOMIC_ACQUIRE);
    for (;;) {
        unsigned flags;
        uint32_t cur_cb_gen, cur_sys_gen, cur_app_gen;
        uint64_t now_wall, now_proc, last_cb_p;
        int cb_resumed, cb_handled, did_sys_resume = 0;
        int64_t dw, dp;

        sceKernelDelayThreadCB(100u * 1000u);   /* (the callback runs inside this wait) */

        flags = __atomic_exchange_n(&s_power_flags, 0u, __ATOMIC_ACQ_REL);
        cur_cb_gen = __atomic_load_n(&s_cb_gen, __ATOMIC_ACQUIRE);
        cb_resumed = (cur_cb_gen != seen_cb_gen);
        seen_cb_gen = cur_cb_gen;

        if (flags != 0u) {
            melee_vita_log_info("power: cb flags=0x%08X resume_epoch=%u app_epoch=%u",
                                flags,
                                (unsigned) __atomic_load_n(&s_resume_epoch, __ATOMIC_ACQUIRE),
                                (unsigned) __atomic_load_n(&s_app_resume_epoch, __ATOMIC_ACQUIRE));
            if ((flags & (unsigned) SCE_POWER_CB_APP_SUSPEND) != 0u &&
                melee_launch_guard_suspend != NULL &&
                (melee_bootui_owned == NULL || !melee_bootui_owned())) {
                melee_launch_guard_suspend();
            }
        }

        /* Detect silent VitaOS standby/auto-suspend via wall-clock vs process-clock gap (> 3 s). */
        now_wall = wall_us();
        now_proc = (uint64_t) sceKernelGetProcessTimeWide();
        last_cb_p = __atomic_load_n(&s_cb_proc_us, __ATOMIC_ACQUIRE);
        cb_handled = cb_resumed ||
                     (last_cb_p != 0u && now_proc >= last_cb_p && (now_proc - last_cb_p) < 2000000ull);
        dw = (int64_t) (now_wall - last_wall);
        dp = (int64_t) (now_proc - last_proc);
        if (dw > 0 && dw - dp > 3000000ll) {
            if (melee_vita_fastclock_note_resume != NULL) melee_vita_fastclock_note_resume();
            if (cb_handled) {
                melee_vita_log_info("power: standby gap wall=%u ms proc=%u ms already handled by cb (epoch=%u)",
                                    (unsigned) (dw / 1000), (unsigned) (dp / 1000),
                                    (unsigned) __atomic_load_n(&s_resume_epoch, __ATOMIC_ACQUIRE));
            } else {
                const uint32_t epoch = __atomic_fetch_add(&s_resume_epoch, 1u, __ATOMIC_ACQ_REL) + 1u;
                __atomic_store_n(&s_saw_suspend, 0, __ATOMIC_RELEASE);
                __atomic_fetch_add(&s_app_resume_epoch, 1u, __ATOMIC_ACQ_REL);
                /* (s_net_sleep_gen is not moved: seen by the wall clock alone this may be the console setting its clock, as it does when the Wi-Fi comes
                 * up, and that must not end a network match.  After a real sleep without a callback the dead sockets and the peers' silence end it.) */
                __atomic_fetch_add(&s_sys_resume_gen, 1u, __ATOMIC_ACQ_REL);
                melee_vita_log_info("power: detected silent standby gap wall=%u ms proc=%u ms (epoch=%u)",
                                    (unsigned) (dw / 1000), (unsigned) (dp / 1000), (unsigned) epoch);
                if (melee_vita_pad_power_suspend != NULL) melee_vita_pad_power_suspend();
                if (melee_vita_audio_request_reopen != NULL) melee_vita_audio_request_reopen();
                if (melee_vita_gxm_power_resume != NULL) melee_vita_gxm_power_resume();
                s_gxm_suspended = 0;
            }
        }
        last_wall = now_wall;
        last_proc = now_proc;

        /* Kept in release logs (vita_run_end.h).  Not for the boot status message: the callback does not count it. */
        {
            const uint32_t suspend_gen = __atomic_load_n(&s_suspend_gen, __ATOMIC_ACQUIRE);
            if (suspend_gen != seen_suspend_gen) {
                seen_suspend_gen = suspend_gen;
                if (away_lines < 32u) {
                    SceKernelFreeMemorySizeInfo mem;
                    memset(&mem, 0, sizeof mem);
                    mem.size = sizeof mem;
                    (void) sceKernelGetFreeMemorySize(&mem);
                    ++away_lines;
                    away = 1;
                    away_wall = now_wall;
                    away_epoch = __atomic_load_n(&s_app_resume_epoch, __ATOMIC_ACQUIRE);
                    melee_vita_log_boot(MELEE_LOG_AWAY " (message 0x%08X%s; free memory: main %d KiB, video %d KiB, contiguous %d KiB)",
                                        __atomic_load_n(&s_suspend_flags, __ATOMIC_ACQUIRE),
                                        __atomic_load_n(&s_doubtful, __ATOMIC_ACQUIRE) ? ", on external power: the picture is left on" : "",
                                        mem.size_user / 1024, mem.size_cdram / 1024, mem.size_phycont / 1024);
                }
            }
            if (away && __atomic_load_n(&s_app_resume_epoch, __ATOMIC_ACQUIRE) != away_epoch) {
                away = 0;
                melee_vita_log_boot(MELEE_LOG_BACK " after %u s", (unsigned) ((now_wall - away_wall + 500000ull) / 1000000ull));
            }
        }

        if (melee_suspend_watch_tick(&suspend_watch, s_gxm_suspended || __atomic_load_n(&s_doubtful, __ATOMIC_ACQUIRE),
                                     __atomic_load_n(&s_suspend_gen, __ATOMIC_ACQUIRE))) {
            away = 0;
            melee_vita_log_boot(MELEE_LOG_KEPT " %u turns after it went away: still running", MELEE_SUSPEND_STALE_TICKS);
            __atomic_store_n(&s_doubtful, 0, __ATOMIC_RELEASE);
            if (s_gxm_suspended) {
                s_gxm_suspended = 0;
                if (melee_vita_gxm_power_resume != NULL) melee_vita_gxm_power_resume();
            }
        }

        cur_sys_gen = __atomic_load_n(&s_sys_resume_gen, __ATOMIC_ACQUIRE);
        if (cur_sys_gen != seen_sys_resume_gen) {
            seen_sys_resume_gen = cur_sys_gen;
            did_sys_resume = 1;
            if (__atomic_load_n(&s_clock_keep_enabled, __ATOMIC_ACQUIRE)) {
                (void) restore_clocks("resume", &logged);
                if (resume_at_us == 0u || now_proc - resume_at_us > 5000000ull)
                    wake_measured_tries = 0u;
                resume_at_us = now_proc;
                wake_low_run = 0u;
                retry = 0;
                waited_ms = 0;
            }
            if (melee_vita_cores_on_resume != NULL) melee_vita_cores_on_resume();
        }

        cur_app_gen = __atomic_load_n(&s_app_resume_gen, __ATOMIC_ACQUIRE);
        if (cur_app_gen != seen_app_resume_gen) {
            seen_app_resume_gen = cur_app_gen;
            if (!did_sys_resume && __atomic_load_n(&s_clock_keep_enabled, __ATOMIC_ACQUIRE)) {
                (void) restore_clocks("app resume", &logged);
                if (resume_at_us == 0u || now_proc - resume_at_us > 5000000ull)
                    wake_measured_tries = 0u;
                resume_at_us = now_proc;
                wake_low_run = 0u;
                retry = 0;
                waited_ms = 0;
            }
        }

        if (!did_sys_resume && retry < 4 && __atomic_load_n(&s_clock_keep_enabled, __ATOMIC_ACQUIRE)) {
            waited_ms += 100u;
            if (waited_ms >= retry_ms[retry]) {
                const int completed = retry;
                ++retry;
                /* PLT-1 (Strikers v2.2): when a 500 MHz clock plugin masks the getter (< 400 MHz),
                 * require 3 consecutive measured readings < 350 MHz at 1500/3000/4500 ms before
                 * requesting 500 MHz (with 444 fallback), so PSVshellPlus 500 MHz is never clobbered. */
                if (completed >= 1 && completed <= 3 &&
                    __atomic_load_n(&s_keep_arm, __ATOMIC_ACQUIRE) == 0 &&
                    __atomic_load_n(&s_arm_plugin_masked, __ATOMIC_ACQUIRE) != 0 &&
                    wake_measured_tries < 2u) {
                    const unsigned mhz = measure_arm_mhz_quick();
                    if (mhz > 0u) {
                        if (mhz < 350u) {
                            if (++wake_low_run >= 3u) {
                                int rc1, rc2 = 0;
                                wake_low_run = 0u;
                                ++wake_measured_tries;
                                rc1 = scePowerSetArmClockFrequency(s_want_arm);
                                if (rc1 < 0 && s_want_arm > 444)
                                    rc2 = scePowerSetArmClockFrequency(444);
                                if (measured_restore_logs < 8u) {
                                    ++measured_restore_logs;
                                    melee_vita_log_boot("clocks: post-resume ARM measured %u MHz 3 times; requested %d rc=0x%08X fallback 444 rc=0x%08X",
                                                        mhz, s_want_arm, (unsigned) rc1, (unsigned) rc2);
                                }
                            }
                        } else {
                            wake_low_run = 0u;
                        }
                    }
                }
                (void) restore_clocks("after resume", &logged);
            }
        }
    }
    return 0;
}

/* The real clock, every 30 s, logged when it moved by more than 15 MHz twice in a row (and the first time). */
static int watch_thread(SceSize args, void* argp)
{
    unsigned last = 0, pending = 0;
    (void) args; (void) argp;
    pin_to_clock_cores();
    for (;;) {
        unsigned mhz = 0;
        int i;
        sceKernelDelayThread(last ? 30u * 1000u * 1000u : 20u * 1000u * 1000u);
        for (i = 0; i < 8; ++i) {
            const unsigned m = measure_arm_mhz_quick();
            if (m > mhz) mhz = m;
            sceKernelDelayThread(250u * 1000u);
        }
        {
            const int moved = !last || mhz > last + 15u || mhz + 15u < last;
            if (moved && (!last || (pending && (pending > mhz ? pending - mhz : mhz - pending) <= 15u))) {
                melee_vita_log_info("clocks: the ARM core measures %u MHz now (system reports %d)", mhz, scePowerGetArmClockFrequency());
                last = mhz;
                pending = 0;
            } else {
                pending = moved ? mhz : 0;
            }
        }
    }
    return 0;
}

static void start_thread_stack(const char* name, SceKernelThreadEntry entry, int prio, SceSize stack)
{
    const SceUID t = sceKernelCreateThread(name, entry, prio, stack, 0, clock_thread_mask(), NULL);
    if (t >= 0 && sceKernelStartThread(t, 0, NULL) < 0) sceKernelDeleteThread(t);
}

static void start_thread(const char* name, SceKernelThreadEntry entry, int prio)
{
    start_thread_stack(name, entry, prio, 0x10000);
}

void melee_clocks_start(void)
{
    int arm = 0, fallback = 0, bus, gpu, xbar, xbar_request;
    unsigned pre;
    const char* mode;
    int deferred = 0;
    const int clocks_on = cfg_on("GXV_VITA_CLOCKS", 1);
    const int keep_on = clocks_on && cfg_on("GXV_CLOCK_KEEP", 1);
    __atomic_store_n(&s_clock_keep_enabled, keep_on, __ATOMIC_RELEASE);
    if (!clocks_on) {
        melee_vita_log_boot("clocks: requests disabled (GXV_VITA_CLOCKS=0); reported CPU=%d bus=%d GPU=%d xbar=%d MHz", scePowerGetArmClockFrequency(),
                            scePowerGetBusClockFrequency(), scePowerGetGpuClockFrequency(), scePowerGetGpuXbarClockFrequency());
        start_thread_stack("melee_clockpower", power_thread, 191, 0x10000);
        return;
    }
    s_want_arm = melee_cfg_int("MELEE_ARM_MHZ", 500);
    if (s_want_arm < 111) s_want_arm = 444;
    if (s_want_arm > 500) s_want_arm = 500;
    ensure_psvshell_profile();
    bus = scePowerSetBusClockFrequency(222);
    gpu = scePowerSetGpuClockFrequency(222);
    xbar_request = melee_cfg_int("GXV_VITA_XBAR", 166);
    xbar = scePowerSetGpuXbarClockFrequency(xbar_request);
    s_keep_bus = bus >= 0 && scePowerGetBusClockFrequency() >= 222 ? 222 : 0;
    s_keep_gpu = gpu >= 0 && scePowerGetGpuClockFrequency() >= 222 ? 222 : 0;
    s_keep_xbar = xbar >= 0 && scePowerGetGpuXbarClockFrequency() >= xbar_request ? xbar_request : 0;
    pre = measure_arm_mhz_quick();
    if (cfg_on("GXV_CLOCK_DEFER", 1)) {
        const SceUID t = sceKernelCreateThread("melee_clockreq", deferred_arm_request, 0x10000100, 0x10000, 0, clock_thread_mask(), NULL);
        if (t >= 0) {
            if (sceKernelStartThread(t, 0, NULL) >= 0) deferred = 1;
            else sceKernelDeleteThread(t);
        }
    }
    if (deferred) {
        mode = "deferred (650 ms)";
    } else if (cfg_on("GXV_STOCK_SIM", 0)) {
        s_want_arm = 444;
        arm = scePowerSetArmClockFrequency(444);
        note_arm_clock_got(444);
        mode = "immediate (444, GXV_STOCK_SIM)";
    } else if (pre < 470u) {
        request_arm(&arm, &fallback);
        mode = "immediate";
    } else {
        note_plugin_arm_profile();
        mode = "none (the core already runs fast)";
    }
    melee_vita_log_boot("clocks: early boot; CPU request=%s (%d MHz, fallback 444) arm_rc=0x%08X fallback_rc=0x%08X; bus 222 rc=0x%08X; GPU 222 rc=0x%08X; xbar %d rc=0x%08X; "
                        "reported CPU=%d bus=%d GPU=%d xbar=%d MHz; the ARM core measures %u MHz",
                        mode, s_want_arm, (unsigned) arm, (unsigned) fallback, (unsigned) bus, (unsigned) gpu, xbar_request, (unsigned) xbar,
                        scePowerGetArmClockFrequency(), scePowerGetBusClockFrequency(), scePowerGetGpuClockFrequency(), scePowerGetGpuXbarClockFrequency(), pre);
    if (keep_on) {
        start_thread("melee_clockkeep", keep_thread, 191);
    }
    start_thread_stack("melee_clockpower", power_thread, 191, 0x10000);
#ifdef MELEE_VITA_RELEASE
    /* (P9) the watcher only logs, and release builds compile melee_vita_log_info out: its 8 x ~2 ms measuring spins every 30 s would be for nothing */
    if (cfg_on("GXV_CLOCK_WATCH", 0)) start_thread("melee_clockwatch", watch_thread, 191);
#else
    if (cfg_on("GXV_CLOCK_WATCH", 1)) start_thread("melee_clockwatch", watch_thread, 191);
#endif
}
