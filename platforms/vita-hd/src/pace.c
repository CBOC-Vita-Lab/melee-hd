/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Vita glue of the strict-60 pacer (policy and numbers in vita_pace_core.h). */
#include "vita_pace.h"
#include "vita_pace_core.h"
#include "vita_keep_awake.h"
#include "vita_options.h"
#include "vita_cores.h"
#include "vita_log.h"
#include "vita_platform.h"
#include "menu_cadence.h"
#include "port/melee_ab.h"
#include <string.h>
#include <stdlib.h>

#include <dolphin/os.h>

#ifdef __vita__
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>
#define MELEE_POWER_TICK(bright) \
    sceKernelPowerTick((bright) ? SCE_KERNEL_POWER_TICK_DEFAULT : SCE_KERNEL_POWER_TICK_DISABLE_AUTO_SUSPEND)
#else
#include "host_kernel.h"
#define MELEE_POWER_TICK(bright) ((void) (bright))
#endif

/* ---- Frame Rate (options.frame_rate: 0 Auto, 1 = 60, 2 = 30) ------------------------------------------------------------------------
 * Auto runs at 60 FPS whenever the ARM core is at least MELEE_FPS_AUTO_MIN_MHZ (420 MHz, covering stock 444 MHz as well as 500 MHz OC).
 * On 500 MHz + 4-core OC consoles (core3 && mhz >= MELEE_FPS_OC_MIN_MHZ), matches stay unconditionally at 60 (stock_tier == 0).
 * On stock 444 MHz / 3-core consoles (stock_tier == 1), light matches (1v1/2P/light 4P) hold 60 FPS while genuinely overloaded 4P matches
 * smoothly step down via adaptive cadence (menu_cadence.h, wider match hysteresis) to an even 30 pictures a second carrying 2 game ticks each
 * (full 60 Hz game speed), resetting to 60 FPS on the next scene.  Underclocked consoles (< 420 MHz) stay at a steady 30.
 * Decided once at boot by a helper thread ~1.5 s in (after clocks.c's deferred clock request), again after each resume from sleep (the
 * fourth core can be lost there and the clock reset); logged at boot level.  The page's setting applies at the next delivery (restart-free). */
#define MELEE_FPS_AUTO_MIN_MHZ 420u   /* stock 444 MHz measures ~442; below 420 (e.g. 333 MHz power-save) stays 30 */
#define MELEE_FPS_OC_MIN_MHZ   470u   /* 500 MHz measures 495-498; clocks.c treats >= 470 as "a profile is in place" too */
extern int melee_cores_fourth_usable(void);   /* vita_cores.cpp */
extern uint32_t melee_vita_resume_epoch(void) __attribute__((weak));     /* clocks.c */
extern uint32_t melee_vita_app_resume_epoch(void) __attribute__((weak)); /* clocks.c: system resume + PS-button APP_RESUME */
static volatile int s_fps_auto_hz;            /* 0 = not decided yet (60 meanwhile), 60 or 30 */
static volatile int s_fps_stock_tier;         /* 1 when !core3 || mhz < MELEE_FPS_OC_MIN_MHZ (stock 444/3-core adaptive 60) */
static volatile int s_fps_forced = -1;        /* test builds: config.txt MELEE_FRAME_RATE=auto|60|30 (-1 = settings.bin) */
static volatile unsigned s_gate_gaps[5];      /* display callback: refreshes between pictures (0: 1, 1: 2, 2: 3, 3: 4+, 4: waits the gate made) */
static volatile unsigned s_gate_lost;         /* pictures set in the same refresh as the one before (that one is never seen) */
static int flip_gate_on(void)   /* display queue thread only */
{
    static int on;
    static unsigned seen;
    if (melee_ab_changed(&seen)) on = melee_cfg_int("MELEE_FLIP_GATE", 1) != 0;
    return on;
}

static uint32_t pace_resume_epoch(void)
{
    if (melee_vita_app_resume_epoch != NULL) return melee_vita_app_resume_epoch();
    if (melee_vita_resume_epoch != NULL) return melee_vita_resume_epoch();
    return 0u;
}

static unsigned fps_measure_mhz(void)
{
    double best = 0.0;
    int lap;
    for (lap = 0; lap < 8; ++lap) {   /* best of 8 (a lap preempted by another thread reads low; the best one wins) (clocks.c measure_arm_mhz: one subs/bne pair is one cycle on the Cortex-A9; the best lap wins) */
        uint32_t n = 500000u;
        const uint64_t t0 = sceKernelGetProcessTimeWide();
        uint64_t t1;
        __asm__ volatile(".balign 8\n1: subs %0, %0, #1\n\tbne 1b" : "+r"(n) : : "cc");
        t1 = sceKernelGetProcessTimeWide();
        if (t1 > t0) {
            const double mhz = 500000.0 / (double) (t1 - t0);
            if (mhz > best) best = mhz;
        }
        sceKernelDelayThread(2000);
    }
    return (unsigned) (best + 0.5);
}

static void fps_decide(const char* when, int upgrade_only)
{
    int core3 = melee_cores_fourth_usable();
    unsigned mhz = fps_measure_mhz();
    const char* forced = "";
    int hz, stock_tier;
    const int prev_hz = __atomic_load_n(&s_fps_auto_hz, __ATOMIC_ACQUIRE);
    const int prev_stock = __atomic_load_n(&s_fps_stock_tier, __ATOMIC_ACQUIRE);
#ifndef MELEE_VITA_RELEASE
    /* test builds: MELEE_FPS_AUTO_TEST=3core444 | 3core500 | 4core444 | 4core500 replaces what Auto sees (PSVshell keeps the owner's console at 500) */
    {
        const char* t = melee_cfg_get("MELEE_FPS_AUTO_TEST");
        if (t && (t[0] == '3' || t[0] == '4') && !strncmp(t + 1, "core", 4)) {
            core3 = t[0] == '4';
            mhz = (unsigned) atoi(t + 5);
            forced = " (MELEE_FPS_AUTO_TEST)";
        }
    }
#endif
    stock_tier = (!core3 || mhz < MELEE_FPS_OC_MIN_MHZ) ? 1 : 0;
    hz = (mhz >= MELEE_FPS_AUTO_MIN_MHZ) ? 60 : 30;
    const int upgraded_hz = (prev_hz == 30 && hz == 60);
    const int upgraded_tier = (prev_stock && !stock_tier);
    if (upgrade_only && !upgraded_hz && !(hz == 60 && upgraded_tier)) return;
    if (hz != prev_hz || stock_tier != prev_stock || when[0] == 'b')
        melee_vita_log_boot("[FPS] Auto frame rate %s: %d (fourth core %s, ARM core %u MHz%s%s)%s; setting: %s", when, hz, core3 ? "usable" : "not usable", mhz,
                            mhz >= MELEE_FPS_OC_MIN_MHZ ? "" : ", not overclocked", forced,
                            hz == 60 ? (stock_tier ? ": stock 444/3-core adaptive 60" : "") :
                                       ": 30 pictures a second, 2 game ticks each (game speed unchanged)",
                            s_fps_forced >= 0 ? "config.txt MELEE_FRAME_RATE" :
                            melee_options_get()->frame_rate == 1 ? "60" : melee_options_get()->frame_rate == 2 ? "30" : "Auto");
    __atomic_store_n(&s_fps_stock_tier, stock_tier, __ATOMIC_RELEASE);
    __atomic_store_n(&s_fps_auto_hz, hz, __ATOMIC_RELEASE);
    if (upgraded_hz || upgraded_tier)
        melee_pace_reset_menu30();
}

extern void melee_vita_pad_latch(void) __attribute__((weak));   /* pad.c: Frame Rate 30 input latch */

/* Frame Rate 30 input latch thread.  The sample for the first tick of a delivery has to be taken at the in-between (odd) refresh, i.e. 16.7 ms
 * before the delivery.  Taking it from the game thread's clock poll was late whenever the game was still drawing at that refresh (~25 ms old
 * instead of 16.7).  This tiny thread waits for the vblank itself, so the sample lands right after the odd refresh whatever the game is doing.
 * At 60 (div != 2) it only wakes 4 times a second to look; it never waits on, or is waited on by, the game thread (pad_latch.h is try-lock only).
 * The pacer fields are read racily (aligned ints, atomic loads): a wrong guess costs one latch (the reader then peeks fresh, as at 60). */
static int latch_thread(SceSize args, void* argp);
static SceUID s_latch_sema = -1;
static void latch_wake(void)
{
    if (s_latch_sema >= 0)
        (void) sceKernelSignalSema(s_latch_sema, 1);
}

static int fps_thread(SceSize args, void* argp)
{
    uint32_t epoch, epoch0;
    (void) args; (void) argp;
    {
        const uint64_t now = sceKernelGetProcessTimeWide();
        if (now < 1500000u) sceKernelDelayThread((SceUInt) (1500000u - now));   /* after clocks.c's deferred request (1 s) */
    }
    epoch0 = pace_resume_epoch();
    fps_decide("at boot", 0);
    /* The first answer can be 30 or stock adaptive 60 only because the clock request or the fourth core had not settled 1.5 s in (loading is busy):
     * look again at ~6 s and ~20 s after boot.  Upgrades only; skipped when a resume already re-decided or full OC 60 is already active. */
    {
        static const uint64_t recheck_us[2] = { 6000000u, 20000000u };
        static const char* const recheck_name[2] = { "at boot (recheck 6 s)", "at boot (recheck 20 s)" };
        int k;
        for (k = 0; k < 2; ++k) {
            const uint64_t now = sceKernelGetProcessTimeWide();
            if (__atomic_load_n(&s_fps_auto_hz, __ATOMIC_ACQUIRE) == 60 &&
                !__atomic_load_n(&s_fps_stock_tier, __ATOMIC_ACQUIRE)) break;
            if (now < recheck_us[k]) sceKernelDelayThread((SceUInt) (recheck_us[k] - now));
            if (pace_resume_epoch() != epoch0 ||
                (__atomic_load_n(&s_fps_auto_hz, __ATOMIC_ACQUIRE) == 60 &&
                 !__atomic_load_n(&s_fps_stock_tier, __ATOMIC_ACQUIRE))) break;
            fps_decide(recheck_name[k], 1);
        }
    }
    epoch = epoch0;   /* a resume during the re-checks is handled by the loop below */
    for (;;) {
        sceKernelDelayThread(1000000u);
        if (pace_resume_epoch() != epoch) {
            int s;
            epoch = pace_resume_epoch();
            /* Wait >= 6.0 s after resume so clocks.c finishes its PLT-1 +4.5 s retry and vita_cores.cpp
             * finishes re-probing Core 3 before we decide (prevents premature Auto 60 -> 30 downgrade).
             * Sleep in 250 ms slices so another resume restarts the grace window immediately. */
            for (s = 0; s < 24 && pace_resume_epoch() == epoch; ++s)
                sceKernelDelayThread(250000u);
            if (pace_resume_epoch() != epoch) continue;
            fps_decide("after resume", 0);
            for (s = 0; s < 10 && pace_resume_epoch() == epoch; ++s)
                sceKernelDelayThread(250000u);
            if (pace_resume_epoch() == epoch) fps_decide("after resume (recheck)", 0);
        }
    }
    return 0;
}

static void fps_start(void)
{
    static int started;
    SceUID t;
    if (started) return;
    started = 1;
#ifndef MELEE_VITA_RELEASE
    {
        const char* f = melee_cfg_get("MELEE_FRAME_RATE");
        if (f) s_fps_forced = !strcmp(f, "60") ? 1 : !strcmp(f, "30") ? 2 : !strcmp(f, "auto") ? 0 : -1;
    }
#endif
    /* helper cores, above the renderer threads so the ~4 ms of measuring laps are not preempted (they would read low) */
    t = sceKernelCreateThread("melee_fps_auto", fps_thread, 0x10000100 - 30, 0x10000, 0, melee_cores_mask(MELEE_ROLE_HELPER), NULL);
    if (t >= 0 && sceKernelStartThread(t, 0, NULL) < 0) sceKernelDeleteThread(t);
}

int melee_pace_auto_hz(void) { const int hz = __atomic_load_n(&s_fps_auto_hz, __ATOMIC_ACQUIRE); return hz ? hz : 60; }

/* menu30 (menu_cadence.h): screens (and stock 444/3-core overloaded 4P matches) that cannot hold 60 show at an even 30 for the rest of
 * the scene (Auto only; never online, never inside HD Settings or Online Hub, never forced 60/30, and never OC 500 MHz + 4-core matches).
 * The scene loop says which scene runs (melee_pace_scene, any thread); the display callback measures and decides. */
extern int hdnet_pace_owns_ticks(void) __attribute__((weak));
extern int hdnet_hub_keep_awake(void) __attribute__((weak));
extern int hdnet_hub_state(void) __attribute__((weak));
extern void melee_pace_on_30hz_change(int is_30hz) __attribute__((weak));
static MeleeMenuCadence s_menu30;
static volatile uint32_t s_menu30_seq, s_menu30_seen;
static volatile uint32_t s_menu30_reset_seq, s_menu30_reset_seen;
static volatile int s_menu30_kind, s_menu30_cap, s_menu30_settings_open;
static int menu30_on(void)
{
    static int on = -1;
    if (on < 0) {
        on = 1;
#ifndef MELEE_VITA_RELEASE
        on = melee_cfg_int("MELEE_MENU30", 1) != 0;
#endif
    }
    return on;
}
static int menu30_suppressed(void)
{
    if (hdnet_pace_owns_ticks && hdnet_pace_owns_ticks()) return 1;
    if (hdnet_hub_keep_awake && hdnet_hub_keep_awake()) return 1;
    if (hdnet_hub_state && hdnet_hub_state() != 0) return 1;
    if (__atomic_load_n(&s_menu30_settings_open, __ATOMIC_ACQUIRE)) return 1;
    return 0;
}
void melee_pace_reset_menu30(void)
{
    __atomic_store_n(&s_menu30_cap, 0, __ATOMIC_RELEASE);
    __atomic_add_fetch(&s_menu30_reset_seq, 1u, __ATOMIC_RELEASE);
}
void melee_pace_scene(int kind)
{
    __atomic_store_n(&s_menu30_kind, kind, __ATOMIC_RELAXED);
    __atomic_store_n(&s_menu30_cap, kind == 2 && menu30_on(), __ATOMIC_RELEASE);
    __atomic_add_fetch(&s_menu30_seq, 1u, __ATOMIC_RELEASE);
}

int melee_pace_target_hz(void)
{
    const int fr = s_fps_forced >= 0 ? s_fps_forced : melee_options_get()->frame_rate;
    if (fr == 1) return 60;
    if (fr == 2) return 30;
    if (__atomic_load_n(&s_fps_auto_hz, __ATOMIC_ACQUIRE) == 30) return 30;
    if (__atomic_load_n(&s_menu30_cap, __ATOMIC_ACQUIRE) && !menu30_suppressed()) return 30;
    return 60;
}

/* vitaGL's display callback (vglSetDisplayCallback: the display queue thread, just BEFORE sceDisplaySetFrameBuf(NEXTFRAME)).  At 30, a picture
 * may not be set before two refreshes have passed since the last one was set: the last one shows from (its count + 1), this one from (now + 1),
 * so now >= last + 2 keeps every picture on screen for two refreshes, whatever its own timing.  Bounded (40 ms) so a panel that stopped scanning
 * never holds the queue. */
void melee_pace_display_gate(void)
{
    static uint32_t last_vc;
    static uint64_t last_set_us;
    static int have;
    const int raw_vc = sceDisplayGetVcount();
    uint32_t vc;
    if (raw_vc < 0) return;
    vc = (uint32_t) raw_vc;
    if (have) {
        int32_t gap = (int32_t) (vc - last_vc);
        const int hz30 = melee_pace_target_hz() == 30;
        const uint64_t t0 = sceKernelGetProcessTimeWide();
        const int32_t want = hz30 ? 2 : (flip_gate_on() && melee_flip_should_wait(vc, last_vc, t0, last_set_us)) ? 1 : 0;
        if (gap >= 0 && gap < want) {
            ++s_gate_gaps[4];
            while (gap < want && sceKernelGetProcessTimeWide() - t0 < 40000u) {
                int next_vc;
                sceKernelDelayThread(500);
                next_vc = sceDisplayGetVcount();
                if (next_vc < 0) break;
                vc = (uint32_t) next_vc;
                gap = (int32_t) (vc - last_vc);
            }
        }
        if (gap == 0) ++s_gate_lost;
        ++s_gate_gaps[gap <= 1 ? 0 : gap == 2 ? 1 : gap == 3 ? 2 : 3];
    }
    last_vc = vc;
    last_set_us = sceKernelGetProcessTimeWide();
    have = 1;
    if (menu30_on()) {
        static uint32_t s_menu30_resume_epoch;
        const uint32_t rep = pace_resume_epoch();
        const uint32_t seq = __atomic_load_n(&s_menu30_seq, __ATOMIC_ACQUIRE);
        const uint32_t rseq = __atomic_load_n(&s_menu30_reset_seq, __ATOMIC_ACQUIRE);
        const int fr = s_fps_forced >= 0 ? s_fps_forced : melee_options_get()->frame_rate;
        const int auto_30 = __atomic_load_n(&s_fps_auto_hz, __ATOMIC_ACQUIRE) == 30;
        if (rep != s_menu30_resume_epoch) {
            s_menu30_resume_epoch = rep;
            melee_menu30_reset(&s_menu30);
            __atomic_store_n(&s_menu30_cap, 0, __ATOMIC_RELEASE);
        }
        if (seq != s_menu30_seen) {
            s_menu30_seen = seq;
            s_menu30_reset_seen = rseq;
            melee_menu30_scene(&s_menu30, __atomic_load_n(&s_menu30_kind, __ATOMIC_RELAXED));
            __atomic_store_n(&s_menu30_cap, s_menu30.capped, __ATOMIC_RELEASE);
        } else if (rseq != s_menu30_reset_seen) {
            s_menu30_reset_seen = rseq;
            melee_menu30_reset(&s_menu30);
            __atomic_store_n(&s_menu30_cap, 0, __ATOMIC_RELEASE);
        }
        if (menu30_suppressed() || fr != 0 || auto_30) {
            melee_menu30_reset(&s_menu30);
            __atomic_store_n(&s_menu30_cap, 0, __ATOMIC_RELEASE);
        } else {
            const int allow_match = __atomic_load_n(&s_fps_stock_tier, __ATOMIC_ACQUIRE) != 0;
            if (s_menu30.in_match && !allow_match && s_menu30.capped) {
                melee_menu30_reset(&s_menu30);
                __atomic_store_n(&s_menu30_cap, 0, __ATOMIC_RELEASE);
            } else if (melee_menu30_picture_ex(&s_menu30, vc, allow_match) &&
                       seq == __atomic_load_n(&s_menu30_seq, __ATOMIC_ACQUIRE) &&
                       rseq == __atomic_load_n(&s_menu30_reset_seq, __ATOMIC_ACQUIRE) &&
                       !menu30_suppressed()) {
                __atomic_store_n(&s_menu30_cap, 1, __ATOMIC_RELEASE);
                latch_wake();
                melee_vita_log_info("[PACE] menu30: this %s missed %u of %u refreshes: shown at an even 30 until the next scene (scene %u, %u capped so far)",
                                    s_menu30.in_match ? "match" : "screen",
                                    s_menu30.win_slow, s_menu30.win_pics, s_menu30.scenes, s_menu30.scenes_capped);
            }
        }
    }
}

static inline uint32_t read_hw_vcount(uint32_t fallback)
{
    const int v = sceDisplayGetVcount();
    return v >= 0 ? (uint32_t) v : fallback;
}

#define MAX_CLOCKS 4
static struct { const void* key; MeleePace pace; } s_clock[MAX_CLOCKS]; /* one pacer per frame-clock alarm; the first one (the pad sampler) may catch up */
static int s_ready;
static MeleeDisplayClock s_display;   /* the hardware refresh count, kept going by wall time while the panel is off (vita_pace_core.h) */
static int s_present_synced;
static int64_t s_net_pace_accum_us;

/* ---- keep-awake glue (policy: vita_keep_awake.h) ---------------------------------------------------------------------------------- */
extern uint32_t melee_vita_pad_raw_buttons_held_port(int port) __attribute__((weak));

static MeleeKeepAwakeState s_ka = { .compile_awake = 1 };
static int s_ka_ready, s_movie_awake = 1, s_online_awake = 1;
static volatile uint64_t s_match_at_us;      /* process time of the last unpaused offline match frame (0 = none) */
#define MELEE_MATCH_IDLE_CAP_US (600ull * 1000000ull)        /* 10 min without input: a match left alone may sleep */
static uint64_t s_online_idle_cap_us = 600ull * 1000000ull; /* 10 min default idle cap for online queue/room/spectate */
#define MELEE_MOVIE_IDLE_CAP_US (240ull * 1000000ull)        /* 4 min user-input recency gate on unattended movie / Title Screen attract loop */
static volatile uint64_t s_online_last_input_us;
static volatile uint64_t s_last_user_input_us;
static volatile uint64_t s_last_input_poll_us;
static volatile uint32_t s_ka_resume_epoch;
static volatile uint64_t s_movie_at_us;      /* process time of the last movie picture (0 = none) */
static volatile uint32_t s_frames_presented;
static volatile uint64_t s_last_tick_us;
static volatile unsigned s_ka_said;

void melee_keep_awake_note_movie(void) { __atomic_store_n(&s_movie_at_us, sceKernelGetProcessTimeWide(), __ATOMIC_RELEASE); }
void melee_keep_awake_note_match(void) { __atomic_store_n(&s_match_at_us, sceKernelGetProcessTimeWide(), __ATOMIC_RELEASE); }
void melee_keep_awake_note_frame(void) { __atomic_fetch_add(&s_frames_presented, 1u, __ATOMIC_RELAXED); }   /* (the back end thread presents) */
void melee_keep_awake_set_fatal(int on) { __atomic_store_n(&s_ka.fatal_shown, on, __ATOMIC_RELEASE); }
void melee_keep_awake_set_settings_open(int on)
{
    int const flag = on ? 1 : 0;
    __atomic_store_n(&s_ka.settings_open, flag, __ATOMIC_RELEASE);
    __atomic_store_n(&s_menu30_settings_open, flag, __ATOMIC_RELEASE);
    if (flag)
        melee_pace_reset_menu30();
}

static int keep_awake_real_input_now(void)
{
    if (melee_vita_pad_raw_buttons_held_port != NULL &&
        (melee_vita_pad_raw_buttons_held_port(-1) & 0x0000FFFFu) != 0u) {
        return 1;
    }
#ifdef __vita__
    {
        SceCtrlData pad;
        memset(&pad, 0, sizeof(pad));
        if (sceCtrlPeekBufferPositive(0, &pad, 1) > 0) {
            if ((pad.buttons & 0x0000FFFFu) != 0u) return 1;
            if (pad.lx < 88u || pad.lx > 168u || pad.ly < 88u || pad.ly > 168u ||
                pad.rx < 88u || pad.rx > 168u || pad.ry < 88u || pad.ry > 168u) {
                return 1;
            }
        }
    }
#endif
    return 0;
}

/* Called at every display-count read (game thread) and every 2 s by the watchdog thread (test builds): 1 Hz sceKernelPowerTick while the policy says so. */
void melee_keep_awake_service(uint64_t now)
{
    MeleeKeepAwakeState st;
    MeleeKeepAwakeReason why;
    uint64_t movie_at, last_tick;
    int online_want;
    if (!__atomic_load_n(&s_ka_ready, __ATOMIC_ACQUIRE)) {
        int cap_s = melee_cfg_int("MELEE_ONLINE_IDLE_CAP_S", 600);
        if (cap_s < 0) cap_s = 0;
        if (cap_s > 86400) cap_s = 86400;
        s_ka.flag = melee_keep_awake_flag(melee_cfg_get("MELEE_KEEP_AWAKE"), melee_cfg_get("MELEE_BOOT_SCENE"), melee_cfg_get("MELEE_DEBUG_VS"));
        s_ka.compile_awake = melee_cfg_int("MELEE_COMPILE_AWAKE", 1) != 0;
        s_movie_awake = melee_cfg_int("MELEE_MOVIE_AWAKE", 1) != 0;
        s_online_awake = melee_cfg_int("MELEE_ONLINE_AWAKE", 1) != 0;
        s_online_idle_cap_us = (uint64_t) cap_s * 1000000ull;
        __atomic_store_n(&s_online_last_input_us, now, __ATOMIC_RELEASE);
        __atomic_store_n(&s_last_user_input_us, now, __ATOMIC_RELEASE);
        __atomic_store_n(&s_last_input_poll_us, now, __ATOMIC_RELEASE);
        __atomic_store_n(&s_ka_resume_epoch, pace_resume_epoch(), __ATOMIC_RELEASE);
        __atomic_store_n(&s_ka_ready, 1, __ATOMIC_RELEASE);
        if (s_ka.flag) melee_vita_log_info("[KEEPAWAKE] on for the whole run (MELEE_KEEP_AWAKE, or a test boot switch): the console will not dim or sleep without a press");
    }
    {
        const uint32_t rep = pace_resume_epoch();
        if (rep != __atomic_load_n(&s_ka_resume_epoch, __ATOMIC_ACQUIRE)) {
            __atomic_store_n(&s_ka_resume_epoch, rep, __ATOMIC_RELEASE);
            __atomic_store_n(&s_last_user_input_us, now, __ATOMIC_RELEASE);
            __atomic_store_n(&s_online_last_input_us, now, __ATOMIC_RELEASE);
        } else {
            const uint64_t last_poll = __atomic_load_n(&s_last_input_poll_us, __ATOMIC_ACQUIRE);
            if (now < last_poll || now - last_poll >= 250000ull) {
                __atomic_store_n(&s_last_input_poll_us, now, __ATOMIC_RELEASE);
                if (keep_awake_real_input_now()) {
                    __atomic_store_n(&s_last_user_input_us, now, __ATOMIC_RELEASE);
                }
            }
        }
    }
    st = s_ka;
    st.fatal_shown = __atomic_load_n(&s_ka.fatal_shown, __ATOMIC_ACQUIRE);
    st.settings_open = __atomic_load_n(&s_ka.settings_open, __ATOMIC_ACQUIRE);
    movie_at = __atomic_load_n(&s_movie_at_us, __ATOMIC_ACQUIRE);
    {
        const uint64_t last_in = __atomic_load_n(&s_last_user_input_us, __ATOMIC_ACQUIRE);
        const int movie_recent = (now <= last_in) || ((now - last_in) < MELEE_MOVIE_IDLE_CAP_US);
        st.in_movie = s_movie_awake && movie_recent && movie_at != 0u && now >= movie_at && now - movie_at < 2000000u;
    }
    st.frames = __atomic_load_n(&s_frames_presented, __ATOMIC_RELAXED);
    online_want = s_online_awake && hdnet_hub_keep_awake != NULL && hdnet_hub_keep_awake() != 0;
    if (online_want) {
        uint64_t last_in = __atomic_load_n(&s_online_last_input_us, __ATOMIC_ACQUIRE);
        if (last_in == 0u || keep_awake_real_input_now()) {
            last_in = now;
            __atomic_store_n(&s_online_last_input_us, now, __ATOMIC_RELEASE);
            __atomic_store_n(&s_last_user_input_us, now, __ATOMIC_RELEASE);
        }
        st.online_active = melee_keep_awake_online_wanted(1, now, last_in, s_online_idle_cap_us);
    } else {
        st.online_active = 0;
        __atomic_store_n(&s_online_last_input_us, now, __ATOMIC_RELEASE);
    }
    {
        const uint64_t match_at = __atomic_load_n(&s_match_at_us, __ATOMIC_ACQUIRE);
        const int running = match_at != 0u && now >= match_at && now - match_at < 2000000u;
        st.match_active = running && melee_keep_awake_online_wanted(1, now, __atomic_load_n(&s_last_user_input_us, __ATOMIC_ACQUIRE), MELEE_MATCH_IDLE_CAP_US);
    }
    why = melee_keep_awake_reason(&st);
    last_tick = __atomic_load_n(&s_last_tick_us, __ATOMIC_ACQUIRE);
    if (why != MELEE_KA_NONE && (now < last_tick || now - last_tick >= 1000000u)) {
        const int bright = melee_keep_awake_full_bright(why);
        const unsigned bit = 1u << (unsigned) why;
        __atomic_store_n(&s_last_tick_us, now, __ATOMIC_RELEASE);
        MELEE_POWER_TICK(bright);
        if ((__atomic_fetch_or(&s_ka_said, bit, __ATOMIC_ACQ_REL) & bit) == 0u) {
            melee_vita_log_info("[KEEPAWAKE] ticking (reason %d, %s)", (int) why,
                                bright ? "DEFAULT" : "DISABLE_AUTO_SUSPEND");
        }
    }
}

static void latch_start(void)
{
    static int started;
    SceUID t;
    if (started) return;
    started = 1;
    s_latch_sema = sceKernelCreateSema("melee_pad_latch_wake", 0, 0, 1, NULL);
    /* above the game and render threads (smaller number), runs a few hundred microseconds per picture at 30 and sleeps otherwise */
    t = sceKernelCreateThread("melee_pad_latch", latch_thread, 0x10000100 - 50, 0x10000, 0, melee_cores_mask(MELEE_ROLE_HELPER), NULL);
    if (t < 0 || sceKernelStartThread(t, 0, NULL) < 0) {
        if (t >= 0) sceKernelDeleteThread(t);
        if (s_latch_sema >= 0) {
            sceKernelDeleteSema(s_latch_sema);
            s_latch_sema = -1;
        }
    }
}

static int latch_thread(SceSize args, void* argp)
{
    (void) args; (void) argp;
    for (;;) {
        MeleePace snap;
        int raw_hw;
        uint32_t hw;
        if (!melee_vita_pad_latch || __atomic_load_n(&s_clock[0].pace.div, __ATOMIC_ACQUIRE) < 2) {
            if (s_latch_sema >= 0) {
                SceUInt timeout = 250000u; /* 60 Hz idle: latch_wake() signals a change to 30 at once */
                (void) sceKernelWaitSema(s_latch_sema, 1, &timeout);
            } else {
                sceKernelDelayThread(16000u);   /* no semaphore: a 30 Hz change is only seen by polling */
            }
            continue;
        }
        sceDisplayWaitVblankStart();
        raw_hw = sceDisplayGetVcount();
        if (raw_hw < 0) {
            sceKernelDelayThread(2000u);
            continue;
        }
        hw = (uint32_t) raw_hw;
        snap.div = __atomic_load_n(&s_clock[0].pace.div, __ATOMIC_RELAXED);
        snap.started = __atomic_load_n(&s_clock[0].pace.started, __ATOMIC_RELAXED);
        snap.last_vc = __atomic_load_n(&s_clock[0].pace.last_vc, __ATOMIC_RELAXED);
        if (melee_pace_latch_due(&snap, hw, (int32_t) (__atomic_load_n(&s_display.out, __ATOMIC_RELAXED) - __atomic_load_n(&s_display.last_hw, __ATOMIC_RELAXED)),
                                 __atomic_load_n(&s_display.dead, __ATOMIC_ACQUIRE)))
            melee_vita_pad_latch();
    }
    return 0;
}

void melee_pace_init_runtime(void)
{
    fps_start();
    latch_start();
    memset(s_clock, 0, sizeof(s_clock));
    melee_dclock_init(&s_display);
    (void) melee_dclock_update(&s_display, read_hw_vcount(0u), sceKernelGetProcessTimeWide());
    s_net_pace_accum_us = 0;
    s_ready = 1;
}

void melee_pace_set_present_synced(int synced) { s_present_synced = synced; }

unsigned melee_pace_refresh_count(void)
{
    const uint64_t now = sceKernelGetProcessTimeWide();
    const uint32_t before = (uint32_t) __atomic_load_n(&s_display.dead, __ATOMIC_ACQUIRE);
    uint32_t vc;
    if (!s_ready) melee_pace_init_runtime();
    vc = melee_dclock_update(&s_display, read_hw_vcount(s_display.last_hw), now);
    if (!before && __atomic_load_n(&s_display.dead, __ATOMIC_ACQUIRE))
        melee_vita_log_info("[PACE] display count stopped (screen off / suspended?): counting by wall time (episode %u)", s_display.dead_episodes);
    else if (before && !__atomic_load_n(&s_display.dead, __ATOMIC_ACQUIRE))
        melee_vita_log_info("[PACE] display count is moving again (%u counts were made up)", s_display.made_up_total);
    melee_keep_awake_service(now);
    return vc;
}

/* Called by the present hook, which runs on the renderer's back end thread.  The display clock is a state machine only the game thread may step
 * (it calls melee_pace_refresh_count constantly, also by wall time while the panel is off), so the flag it decided is only read here (atomically).
 * That flag is not enough on its own: the game thread can be blocked in GXWaitDrawDone for the very picture this hook is about to present, and then
 * nobody steps the clock, the flag stays 0 while the panel is off and the swap blocks the back end for good.  So the hook also looks at the
 * hardware count itself (a read-only call, safe on any thread): the same count at two presents more than two refresh times apart means no scan-out. */
int melee_pace_display_stalled(void)
{
    static uint32_t seen_vc;           /* back end thread only */
    static uint64_t seen_us;
    static int seen_valid;
    const uint64_t now = sceKernelGetProcessTimeWide();
    const uint32_t vc = read_hw_vcount(seen_valid ? seen_vc : 0u);
    if (__atomic_load_n(&s_display.dead, __ATOMIC_ACQUIRE)) { seen_valid = 0; return 1; }
    if (!seen_valid || vc != seen_vc) {
        seen_valid = 1;
        seen_vc = vc;
        seen_us = now;
        return 0;
    }
    return now >= seen_us && now - seen_us >= (uint64_t) MELEE_PACE_DISPLAY_DEAD_REFRESHES * MELEE_PACE_REFRESH_US;
}

/* options.frame_skip, or (test builds only) config.txt MELEE_FRAME_SKIP=0/1 to measure either pacing without touching settings.bin. */
static int pace_frame_skip(void)
{
#ifndef MELEE_VITA_RELEASE
    static int s_fs_cfg = -2;
    if (s_fs_cfg == -2) {
        const char* v = melee_cfg_get("MELEE_FRAME_SKIP");
        s_fs_cfg = (v && (v[0] == '0' || v[0] == '1') && v[1] == 0) ? v[0] - '0' : -1;
        if (s_fs_cfg >= 0) melee_vita_log_info("[PACE] frame skip %d from config.txt MELEE_FRAME_SKIP (settings.bin says %d)", s_fs_cfg, (int) melee_options_get()->frame_skip);
    }
    if (s_fs_cfg >= 0) return s_fs_cfg;
#endif
    return melee_options_get()->frame_skip != 0;
}

static int slot_of(const void* key, int create)
{
    int i, free_slot = -1;
    for (i = 0; i < MAX_CLOCKS; ++i) {
        if (s_clock[i].key == key) return i;
        if (!s_clock[i].key && free_slot < 0) free_slot = i;
    }
    if (!create || free_slot < 0) return -1;
    s_clock[free_slot].key = key;
    melee_pace_init(&s_clock[free_slot].pace, free_slot == 0 ? pace_frame_skip() : 0);
    s_clock[free_slot].pace.last_vc = 0;
    return free_slot;
}

void melee_pace_clock_register(const void* alarm)
{
    if (!s_ready) melee_pace_init_runtime();
    (void) slot_of(alarm, 1);
}

void melee_pace_clock_release(const void* alarm)
{
    const int i = slot_of(alarm, 0);
    if (i >= 0) s_clock[i].key = NULL;
}

extern void port_autoq_game_begin(void) __attribute__((weak));
extern void port_autoq_game_work_done(void) __attribute__((weak));
static int s_autoq_turn_active = 0;

/* Online play (platforms/vita-hd/net): while a lockstep match runs, the netplay layer owns tick pacing.  A late refresh must NOT queue catch-up ticks
 * (the lockstep tick waits for confirmed remote inputs and the engine's own time sync stalls the console that is ahead); it takes one sample and
 * re-anchors, like options.frame_skip = 0.  Weak: builds without hdnet pace as before. */
extern int hdnet_pace_owns_ticks(void) __attribute__((weak));
extern uint64_t pc_net_pace_adjust_ns(void) __attribute__((weak));
extern int32_t pc_net_pace_adjust_signed_us(void) __attribute__((weak));

int melee_pace_samples_due(const void* alarm)
{
    int i, n, net_owns;
    if (!s_ready) melee_pace_init_runtime();
    i = slot_of(alarm, 1);
    if (i < 0) return 0;
    net_owns = (hdnet_pace_owns_ticks && hdnet_pace_owns_ticks()) ? 1 : 0;
    if (i == 0) {
        const int div = melee_pace_target_hz() == 30 ? 2 : 1;
        s_clock[0].pace.catch_up = net_owns ? 0 : pace_frame_skip();
        if (div != s_clock[0].pace.div) {
            melee_vita_log_info("[PACE] frame rate %d (%d game tick%s a picture)", div == 2 ? 30 : 60, div, div == 2 ? "s" : "");
            __atomic_store_n(&s_clock[0].pace.div, div, __ATOMIC_RELEASE);
            if (div >= 2)
                latch_wake();
            if (melee_pace_on_30hz_change != NULL)
                melee_pace_on_30hz_change(div >= 2 ? 1 : 0);
        }
    }
    {
        const uint32_t vc = melee_pace_refresh_count();
        n = melee_pace_core_due(&s_clock[i].pace, vc);
    }
    if (i == 0 && n > 0 && !net_owns && port_autoq_game_begin && !s_autoq_turn_active) {
        s_autoq_turn_active = 1;
        port_autoq_game_begin();
    }
#ifndef MELEE_VITA_RELEASE
    if (i == 0 && n > 0 && (s_clock[0].pace.deliveries % 600u) == 0)
        melee_vita_log_info("[PACE] frame=%u ticks=%u on_time=%u late=%u (max %u refreshes) stalls=%u caught_up=%u display_dead=%u made_up=%u%s "
                            "vc=%u hz=%d gaps=%u/%u/%u/%u gated=%u lost=%u",
                            s_clock[0].pace.deliveries, s_clock[0].pace.samples, s_clock[0].pace.on_time, s_clock[0].pace.late,
                            s_clock[0].pace.max_late_refreshes, s_clock[0].pace.stalls, s_clock[0].pace.caught_up, s_display.dead_episodes,
                            s_display.made_up_total, s_present_synced ? " present-synced" : "", s_display.out, s_clock[0].pace.div == 2 ? 30 : 60,
                            s_gate_gaps[0], s_gate_gaps[1], s_gate_gaps[2], s_gate_gaps[3], s_gate_gaps[4], s_gate_lost);
#endif
    return n;
}

/* Sleep toward the next refresh in slices of at most 1.5 ms (so disc / audio / card completions still get polled), then spin on the count
 * for the last MELEE_PACE_SPIN_US (0.6 ms).  Returns when the count moved or after two refresh times (the count is the display clock: it keeps going by wall time when
 * the panel is off, so this is a bound, not the normal way out). */
void melee_pace_wait_refresh(void)
{
    if (s_autoq_turn_active && port_autoq_game_work_done) {
        s_autoq_turn_active = 0;
        if (!(hdnet_pace_owns_ticks && hdnet_pace_owns_ticks()))
            port_autoq_game_work_done();
    }
    const uint32_t start = melee_pace_refresh_count();
    const uint64_t t0 = sceKernelGetProcessTimeWide();
    for (;;) {
        const uint64_t now = sceKernelGetProcessTimeWide();
        const uint64_t due = s_display.phase_us + MELEE_PACE_REFRESH_US;
        if (melee_pace_refresh_count() != start || (now >= t0 && now - t0 > 2u * MELEE_PACE_REFRESH_US)) return;
        /* (a sceKernelDelayThread wakes ~0.4 ms late at best on the Vita, so the sleep stops 0.6 ms short of the refresh and the rest is polled) */
        if (now + MELEE_PACE_SPIN_US < due) {
            uint64_t slice = due - now - MELEE_PACE_SPIN_US;
            if (slice > 1500u) slice = 1500u;
            sceKernelDelayThread((SceUInt) slice);
            melee_vita_platform_poll();
        }
    }
}

/* Netplay time-sync pacing (v1.2): called from VIWaitForRetrace() right after the hardware refresh increments, before
 * alarms deliver the next tick.  Zero effect offline.  When a network match is active, accumulates pc_net_pace_adjust_ns()
 * (clamped safely to [-1500, +2500] us per frame) purely as a fractional credit and yields 1 full hardware refresh
 * whenever credit reaches MELEE_PACE_REFRESH_US.  Keeping VIWaitForRetrace pinned tightly to hardware vblanks (no standing
 * post-vblank sleep offset) ensures the display clock anchor continuously refreshes even past MELEE_PACE_ANCHOR_MAX_REFRESHES
 * (>10 s) while eliminating clock-drift stalls at both 60 Hz and 30 Hz without breaking display cadence or menu30. */
uint32_t melee_pace_net_timesync(uint32_t vc)
{
    const int net_owns = (hdnet_pace_owns_ticks && hdnet_pace_owns_ticks()) ? 1 : 0;
    int64_t adj_us = 0;
    if (!net_owns) {
        s_net_pace_accum_us = 0;
        return vc;
    }
    if (pc_net_pace_adjust_ns != NULL) {
        uint64_t ns = pc_net_pace_adjust_ns();
        adj_us = (int64_t) (ns / 1000ull);
    }
    if (adj_us == 0 && pc_net_pace_adjust_signed_us != NULL) {
        adj_us = (int64_t) pc_net_pace_adjust_signed_us();
    }
    if (adj_us > 2500) adj_us = 2500;
    if (adj_us < -1500) adj_us = -1500;

    s_net_pace_accum_us += adj_us;
    if (s_net_pace_accum_us < 0) s_net_pace_accum_us = 0;
    if (s_net_pace_accum_us > (int64_t) (2u * MELEE_PACE_REFRESH_US))
        s_net_pace_accum_us = (int64_t) (2u * MELEE_PACE_REFRESH_US);

    if (s_net_pace_accum_us >= (int64_t) MELEE_PACE_REFRESH_US) {
        int i;
        s_net_pace_accum_us -= (int64_t) MELEE_PACE_REFRESH_US;
        melee_pace_wait_refresh();
        vc = melee_pace_refresh_count();
        for (i = 0; i < MAX_CLOCKS; ++i) {
            if (s_clock[i].key != NULL && s_clock[i].pace.started && (int32_t) (vc - s_clock[i].pace.last_vc) > 1) {
                s_clock[i].pace.last_vc += 1u;
            }
        }
    }
    return vc;
}

int melee_pace_is_30hz(void) { return __atomic_load_n(&s_clock[0].pace.div, __ATOMIC_ACQUIRE) >= 2 ? 1 : 0; }
unsigned melee_pace_late_total(void) { return s_clock[0].pace.late; }
unsigned melee_pace_dropped_total(void) { return s_clock[0].pace.dropped; }
unsigned melee_pace_stalls_total(void) { return s_clock[0].pace.stalls; }

int melee_pace_alarm_is_frame_clock(long long period_ticks)
{
    /* the pad sampler (lb_80019... PADSetSamplingRate/OSSetPeriodicAlarm, lb_0195.c) and lbmthp's 1/60 s stream alarm */
    const long long sixty = OS_TIMER_CLOCK / 60;
    return period_ticks > sixty * 90 / 100 && period_ticks < sixty * 110 / 100;
}
