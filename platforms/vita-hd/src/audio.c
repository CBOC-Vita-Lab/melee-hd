/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Vita ARAM/AX backend. Melee drives GameCube AX voices backed by ARAM; this
 * file decodes and mixes those voices into a native SceAudioOut stream. */
#include <stdio.h>
#include "bootui_vita.h"
#include "vita_platform.h"
#include "opening_audio.h"
#include "vita_cores.h"
#include "vita_fpu.h"
#include "vita_log.h"
#include "vita_renderer_link.h"

#include <dolphin/ai.h>
#include <dolphin/os.h>
#include <dolphin/ar.h>
#include <dolphin/ax.h>
#include <dolphin/axfx.h>

#include <psp2/audioout.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include "vita_options.h"
#include "audio_render.h"
#include "audio_fx.h"

/* Threads and locking (read this before touching anything below).
 *
 *  game thread   (core 0)  runs the game; its "interrupts disabled" regions (OSDisableInterrupts) hold s_irq_lock (os.c).  Calls the AX setters,
 *                          ARQ, and the AXFX init / shutdown / register functions, all of them inside AX_LOCKED.  melee_vita_audio_poll() runs
 *                          under the platform poll's lock and only tops the ring up when the mixer thread has fallen behind.
 *  mixer thread  (core 2)  renders AX frames in three steps (audio_render.h): begin and commit take s_irq_lock (try-lock for begin, so it never
 *                          waits for the game; commit retries until it gets it), the long mix step in between holds nothing.  While it holds the
 *                          lock it is "interrupt context": OSDisable/RestoreInterrupts on that thread are no-ops (os.c).
 *  output thread (core 2)  copies from the ring into SceAudioOut grains.  Lock-free: ring read index is its own, the write index is the mixer's.
 *
 * Effects (AXFX reverb / delay, aux buses A and B) and the float -> PCM conversion run in the mixer's lock-free step too, under their own small lock
 * (s_fx_lock): the effects' state (delay lines, the registered callback and context) belongs to the game's AXFX calls, which take s_fx_lock as well, so
 * a shutdown can never free lines under a running effect, and the game's interrupt lock is no longer held for a reverb run (11-12 ms stalls on the console
 * were the mixer thread pre-empted while it held the lock; the lock now covers the game's AX callback, a snapshot and a write-back, nothing else).  The
 * game thread's own top-up takes s_fx_lock with a try: if the mixer is in an effect (it is about to push a frame), the top-up is skipped.
 *
 * Ring writers (mixer commit, game top-up) both hold s_irq_lock, so there is one writer at a time.  The mixer's stream-state write-back is
 * guarded by per-voice generation counters bumped by the setters (vr_touch), and a frame whose epoch moved (the game top-up rendered in the
 * meantime) is thrown away: see audio_render.h. */

#define VITA_AX_VOICES VR_VOICES
#define VITA_ARQ_CAPACITY 512
#define VITA_AX_RATE 32000
#define VITA_AX_FRAME AMIX_FRAME
#define VITA_AUDIO_GRAIN_MAX 1024u
#define VITA_AX_FALLBACK_FRAMES 3
#define VITA_FADE_FRAMES 256u       /* the ramp at an underrun's edges (8 ms at 32 kHz) */

typedef struct VitaArqJob {
    ARQRequest* request;
    u32 type;
    uintptr_t source;
    uintptr_t destination;
    u32 length;
    ARQCallback callback;
} VitaArqJob;

static u8* s_aram;
static u32 s_aram_stack = 0x4000;
static u32* s_aram_lengths;
static u32 s_aram_blocks;
static u32 s_aram_free_blocks;
static VitaArqJob s_arq[VITA_ARQ_CAPACITY];
static u32 s_arq_read;
static u32 s_arq_write;
static VitaVoice s_voices[VITA_AX_VOICES];
static void (*s_ax_callback)(void);
static VrAux s_aux_a, s_aux_b;
static void* (*s_fx_alloc)(size_t);
static void (*s_fx_free)(void*);
static volatile int s_audio_port = -1;
static volatile int s_closing_port = -1;
static volatile u32 s_reopen_req;
static volatile u32 s_app_resume_req;
static volatile u32 s_output_seq;
static volatile int s_reopening;
static volatile u32 s_reopen_done_seq;

extern uint32_t melee_vita_resume_epoch(void) __attribute__((weak));

void melee_vita_audio_request_reopen(void)
{
    __atomic_fetch_add(&s_reopen_req, 1u, __ATOMIC_ACQ_REL);
}

void melee_vita_audio_on_app_resume(void)
{
    __atomic_fetch_add(&s_app_resume_req, 1u, __ATOMIC_ACQ_REL);
}

static int open_audio_port_with_volume(u32 grain)
{
    const int port = sceAudioOutOpenPort(
        SCE_AUDIO_OUT_PORT_TYPE_BGM, (int) grain,
        VITA_AX_RATE, SCE_AUDIO_OUT_MODE_STEREO);
    if (port >= 0) {
        int vol[2] = { SCE_AUDIO_VOLUME_0DB, SCE_AUDIO_VOLUME_0DB };
        sceAudioOutSetVolume(
            port,
            (SceAudioOutChannelFlag) (SCE_AUDIO_VOLUME_FLAG_L_CH | SCE_AUDIO_VOLUME_FLAG_R_CH),
            vol);
    }
    return port;
}

/* Output latency.  The ring holds mixed audio ahead of the output thread; its fill target is the latency we add on top of SceAudioOut's own
 * queue (one grain).  The first Vita build kept 8000 frames (250 ms).  Now: MELEE_AUDIO_LATENCY_MS (config.txt, default 48 ms), raised
 * automatically by one step per underrun event up to MELEE_AUDIO_LATENCY_MAX_MS (default 125 ms) unless MELEE_AUDIO_LATENCY_FIXED=1.  The
 * grain is MELEE_AUDIO_GRAIN frames (default 256 = 8 ms, a multiple of 64; falls back to 512 if the port refuses it). */
#define VITA_RING_FRAMES 16384u
#define VITA_RING_ABS_MAX 8000u
#define VITA_RING_MAX_RENDER 256u
#define VITA_RING_STEP 320u         /* +10 ms per underrun event */
#define VITA_RING_RELAX_STEP 160u   /* -5 ms step back toward configured latency after clean play */
#define VITA_RING_RELAX_FRAMES (30u * VITA_AX_RATE) /* 30 s without an underrun before relaxing */
static s16 s_ring[VITA_RING_FRAMES * 2u];
static volatile u32 s_ring_read;
static volatile u32 s_ring_write;
static volatile u32 s_ring_target = 1536u;      /* frames the mixer keeps queued */
static u32 s_ring_target_base = 1536u;
static u32 s_ring_target_cap = 4000u;
static int s_latency_fixed;
static u32 s_grain = 256u;
static volatile int s_audio_thread_running;
static SceUID s_audio_thread = -1;
static volatile u32 s_audio_underruns;          /* underrun EVENTS (a run of starved grains counts once) after gameplay/menu is ready */
static volatile u32 s_audio_starved_grains;
static volatile int s_audio_primed;
static volatile int s_voice_seen;               /* set once the game starts its first AX voice (boot silence ignored: D1) */
static volatile u32 s_audio_flush_req;
static volatile u32 s_audio_flush_ack;
static _Atomic u32 s_audio_mix_us_pending;
static volatile u32 s_stat_frames, s_stat_discards, s_stat_commit_waits, s_stat_topups;
static volatile u32 s_stat_lock_max_us, s_stat_mix_max_us, s_stat_cb_max_us;
static volatile u32 s_render_epoch;             /* bumped, under the lock, by every committed frame */
static SceUID s_mix_thread = -1;
static volatile SceUID s_mix_sema = -1;         /* signalled by the output thread after every grain it consumed: the ring has room again */
static volatile int s_fx_lock;                  /* effects' state: held by the mixer in its lock-free step and by the game's AXFX calls (never together with the wait for s_irq_lock) */
#ifndef VITA_AUDIO_FX_HOOK
#define VITA_AUDIO_FX_HOOK(held) ((void) 0)    /* tests/vita_audio/audio_lock_test.c watches the lock order through this */
#endif
static int fx_try_lock(void)
{
    if (__atomic_exchange_n(&s_fx_lock, 1, __ATOMIC_ACQUIRE) != 0) return 0;
    VITA_AUDIO_FX_HOOK(1);
    return 1;
}
static void fx_unlock(void) { VITA_AUDIO_FX_HOOK(0); __atomic_store_n(&s_fx_lock, 0, __ATOMIC_RELEASE); }
/* Always acquired AFTER s_irq_lock when both are held (never wait on s_irq_lock while holding s_fx_lock). */
static void fx_lock(void) { while (!fx_try_lock()) sceKernelDelayThread(50u); }
#define FX_LOCKED(...) do { fx_lock(); __VA_ARGS__; fx_unlock(); } while (0)
static volatile u32 s_stat_fx_max_us, s_stat_preempt_max_us, s_stat_fx_skips;
static volatile int s_mix_thread_running;
static VrCtx s_ctx_mixer, s_ctx_game;           /* never shared: the game top-up may run while the mixer is in its lock-free step */

extern void melee_vita_irq_init(SceUID audio_thread);
extern int melee_vita_irq_try_enter_audio(void);
extern void melee_vita_irq_leave_audio(void);
/* AX state is shared with the audio thread's mixer: setters take the
 * "interrupt" lock like the GameCube AX library disables interrupts. */
#define AX_LOCKED(...) do { const BOOL ax_irq = OSDisableInterrupts(); __VA_ARGS__; OSRestoreInterrupts(ax_irq); } while (0)

static u32 cfg_clamp(int value, u32 low, u32 high)
{
    return value < (int) low ? low : value > (int) high ? high : (u32) value;
}

static void audio_config_init(void)
{
    const u32 ms = cfg_clamp(melee_cfg_int("MELEE_AUDIO_LATENCY_MS", 48), 16, 250);
    const u32 max_ms = cfg_clamp(melee_cfg_int("MELEE_AUDIO_LATENCY_MAX_MS", 125), ms, 250);
    s_ring_target_base = ms * VITA_AX_RATE / 1000u;
    s_ring_target = s_ring_target_base;
    s_ring_target_cap = max_ms * VITA_AX_RATE / 1000u;
    s_latency_fixed = melee_cfg_int("MELEE_AUDIO_LATENCY_FIXED", 0) != 0;
    s_grain = cfg_clamp(melee_cfg_int("MELEE_AUDIO_GRAIN", 256), 128, VITA_AUDIO_GRAIN_MAX) & ~63u;
}

static u32 ring_fill(void)
{
    return __atomic_load_n(&s_ring_write, __ATOMIC_ACQUIRE) -
           __atomic_load_n(&s_ring_read, __ATOMIC_ACQUIRE);
}

static void release_audio_port_direct(int port)
{
    if (port >= 0) {
        /* Release directly without sceAudioOutOutput(port, NULL): after sleep/resume
         * or an output error the OS may have invalidated the port, so draining can hang.
         * Keep s_closing_port published while sceAudioOutReleasePort runs so the resume
         * watchdog / AXQuit can observe a blocked release; clear only our own port via
         * CAS afterwards so a concurrent owner is never clobbered or double-released. */
        int expected = port;
        const int prev = __atomic_exchange_n(&s_closing_port, port, __ATOMIC_ACQ_REL);
        if (prev >= 0 && prev != port) sceAudioOutReleasePort(prev);
        sceAudioOutReleasePort(port);
        (void) __atomic_compare_exchange_n(&s_closing_port, &expected, -1, 0,
                                           __ATOMIC_ACQ_REL, __ATOMIC_RELAXED);
    }
}

static void release_audio_port_drained(int port)
{
    if (port >= 0) {
        /* Clean shutdown path (AXQuit): drain live DMA, while exposing port via
         * s_closing_port so nothing can double-release or deadlock. */
        __atomic_store_n(&s_closing_port, port, __ATOMIC_RELEASE);
        (void) sceAudioOutOutput(port, NULL);
        {
            const int to_close = __atomic_exchange_n(&s_closing_port, -1, __ATOMIC_ACQ_REL);
            if (to_close >= 0) sceAudioOutReleasePort(to_close);
        }
    }
}

static int reopen_audio_port(const char* why, int threaded)
{
    int old;
    int attempt;
    int result = -1;
    if (threaded) __atomic_store_n(&s_reopening, 1, __ATOMIC_RELEASE);
    old = __atomic_exchange_n(&s_audio_port, -1, __ATOMIC_ACQ_REL);
    release_audio_port_direct(old);
    for (attempt = 0; attempt < 3; ++attempt) {
        int fresh;
        if (threaded && !__atomic_load_n(&s_audio_thread_running, __ATOMIC_ACQUIRE))
            goto done;
        sceKernelDelayThread(attempt == 0 ? 20u * 1000u : 50u * 1000u);
        if (threaded && !__atomic_load_n(&s_audio_thread_running, __ATOMIC_ACQUIRE))
            goto done;
        fresh = open_audio_port_with_volume(s_grain);
        if (fresh >= 0) {
            if (threaded && !__atomic_load_n(&s_audio_thread_running, __ATOMIC_ACQUIRE)) {
                release_audio_port_direct(fresh);
                goto done;
            }
            {
                const int prev_port = __atomic_exchange_n(&s_audio_port, fresh, __ATOMIC_ACQ_REL);
                if (prev_port >= 0 && prev_port != fresh) {
                    release_audio_port_direct(prev_port);
                }
            }
            if (threaded && !__atomic_load_n(&s_audio_thread_running, __ATOMIC_ACQUIRE)) {
                release_audio_port_direct(__atomic_exchange_n(&s_audio_port, -1, __ATOMIC_ACQ_REL));
                goto done;
            }
            melee_vita_log_info("[AUDIO] reopened port %d -> %d (%s, attempt %d)",
                                old, fresh, why, attempt + 1);
            result = fresh;
            goto done;
        }
    }
    melee_vita_log_info("[AUDIO] failed to reopen port (%s) after 3 attempts", why);
done:
    if (threaded) {
        __atomic_fetch_add(&s_reopen_done_seq, 1u, __ATOMIC_RELEASE);
        __atomic_store_n(&s_reopening, 0, __ATOMIC_RELEASE);
    }
    return result;
}

static void fade_in_grain(s16* grain, u32 frames)
{
    const u32 n = frames < VITA_FADE_FRAMES ? frames : VITA_FADE_FRAMES;
    u32 i;
    for (i = 0; i < n; ++i) {
        grain[i * 2u] = (s16) ((int) grain[i * 2u] * (int) (i + 1u) / (int) (VITA_FADE_FRAMES + 1u));
        grain[i * 2u + 1u] = (s16) ((int) grain[i * 2u + 1u] * (int) (i + 1u) / (int) (VITA_FADE_FRAMES + 1u));
    }
}

static int audio_output_thread(SceSize args, void* argp)
{
    /* SceAudioOut DMA reads the submitted buffer while sceAudioOutOutput blocks on the previous one;
     * rotate three aligned buffers so we never overwrite a grain currently in hardware DMA. */
    static s16 grains[3][VITA_AUDIO_GRAIN_MAX * 2] __attribute__((aligned(64)));
    u32 grain_idx = 0u;
    int starved = 0;
    int fade_in = 0;
    int port_fade_in = 0;
    s16 last_out_l = 0, last_out_r = 0;
    u32 seen_reopen = __atomic_load_n(&s_reopen_req, __ATOMIC_ACQUIRE);
    uint32_t seen_resume_epoch = melee_vita_resume_epoch != NULL ? melee_vita_resume_epoch() : 0u;
    u32 consec_errors = 0u;
    u32 retry_cooldown = 0u;
    u64 resume_cooldown_until = 0ull;
    u32 clean_frames = 0u;
    (void) args;
    (void) argp;
    melee_cores_place_self(MELEE_ROLE_AUDIO_OUT);
    while (__atomic_load_n(&s_audio_thread_running, __ATOMIC_ACQUIRE)) {
        const u32 want = s_grain;
        s16* const grain = grains[grain_idx];
        u32 available, take, read, i;
        int port;
        int do_fade_in = 0;
        int in_resume_cooldown;
        const u32 cur_reopen = __atomic_load_n(&s_reopen_req, __ATOMIC_ACQUIRE);
        const u64 now_us = sceKernelGetProcessTimeWide();
        grain_idx = (grain_idx + 1u == 3u) ? 0u : grain_idx + 1u;
        if (resume_cooldown_until != 0ull && now_us >= resume_cooldown_until) {
            resume_cooldown_until = 0ull;
            if (__atomic_load_n(&s_audio_port, __ATOMIC_ACQUIRE) >= 0) {
                /* Swallow duplicate staggered resume notices from the same wake cycle (Strikers D22-6). */
                seen_reopen = __atomic_load_n(&s_reopen_req, __ATOMIC_ACQUIRE);
                if (melee_vita_resume_epoch != NULL) seen_resume_epoch = melee_vita_resume_epoch();
            }
        }
        in_resume_cooldown = (resume_cooldown_until != 0ull);
        if (cur_reopen != seen_reopen &&
            (!in_resume_cooldown || __atomic_load_n(&s_audio_port, __ATOMIC_ACQUIRE) < 0)) {
            if (reopen_audio_port("resume", 1) >= 0) {
                resume_cooldown_until = sceKernelGetProcessTimeWide() + 1000000ull;
            }
            seen_reopen = __atomic_load_n(&s_reopen_req, __ATOMIC_ACQUIRE);
            if (melee_vita_resume_epoch != NULL) seen_resume_epoch = melee_vita_resume_epoch();
            consec_errors = 0u;
            retry_cooldown = 0u;
            fade_in = 0;
            port_fade_in = 1;
            last_out_l = 0;
            last_out_r = 0;
            if (!__atomic_load_n(&s_audio_thread_running, __ATOMIC_ACQUIRE)) break;
        } else if (!in_resume_cooldown && melee_vita_resume_epoch != NULL) {
            const uint32_t cur_epoch = melee_vita_resume_epoch();
            if (cur_epoch != seen_resume_epoch) {
                seen_resume_epoch = cur_epoch;
                port = __atomic_load_n(&s_audio_port, __ATOMIC_ACQUIRE);
                if (port < 0 || sceAudioOutGetRestSample(port) < 0) {
                    if (reopen_audio_port("resume rest probe", 1) >= 0) {
                        resume_cooldown_until = sceKernelGetProcessTimeWide() + 1000000ull;
                    }
                    seen_reopen = __atomic_load_n(&s_reopen_req, __ATOMIC_ACQUIRE);
                    consec_errors = 0u;
                    retry_cooldown = 0u;
                    fade_in = 0;
                    port_fade_in = 1;
                    last_out_l = 0;
                    last_out_r = 0;
                    if (!__atomic_load_n(&s_audio_thread_running, __ATOMIC_ACQUIRE)) break;
                }
            }
        }
        in_resume_cooldown = (resume_cooldown_until != 0ull);
        {
            const u32 flush_req = __atomic_load_n(&s_audio_flush_req, __ATOMIC_ACQUIRE);
            if (flush_req != __atomic_load_n(&s_audio_flush_ack, __ATOMIC_RELAXED)) {
                const u32 write = __atomic_load_n(&s_ring_write, __ATOMIC_ACQUIRE);
                __atomic_store_n(&s_ring_read, write, __ATOMIC_RELEASE);
                /* The refill after a flush is not an underrun. */
                __atomic_store_n(&s_audio_primed, 0, __ATOMIC_RELEASE);
                starved = 0;
                /* Publish ack AFTER s_ring_read / s_audio_primed update so melee_vita_audio_flush() never races ahead. */
                __atomic_store_n(&s_audio_flush_ack, flush_req, __ATOMIC_RELEASE);
            }
        }
        available = ring_fill();
        take = available < want ? available : want;
        read = __atomic_load_n(&s_ring_read, __ATOMIC_ACQUIRE);
        if (take != 0) {
            const u32 slot = read % VITA_RING_FRAMES;
            const u32 first = VITA_RING_FRAMES - slot < take ? VITA_RING_FRAMES - slot : take;
            memcpy(grain, s_ring + slot * 2u, first * 2u * sizeof(s16));
            if (first < take) memcpy(grain + first * 2u, s_ring, (take - first) * 2u * sizeof(s16));
            if (fade_in) {
                do_fade_in = 1;
                fade_in = 0;
            }
        }
        if (take < want) {
            /* Not enough audio: ramp the last sample down to zero over a few frames instead of cutting to zero (the cut was an audible pop). */
            const s16 last_l = take != 0 ? grain[(take - 1u) * 2u] : last_out_l;
            const s16 last_r = take != 0 ? grain[(take - 1u) * 2u + 1u] : last_out_r;
            /* The ramp always finishes inside this grain (the remainder is a multiple of gcd(160, grain) frames, at least 32 at the
             * default grain): cut off part way, the next grain's fade-in from zero stepped down from what was left, a click. */
            const u32 ramp = want - take < VITA_FADE_FRAMES ? want - take : VITA_FADE_FRAMES;
            for (i = take; i < want; ++i) {
                const u32 k = i - take;
                if (k < ramp) {
                    grain[i * 2u] = (s16) ((int) last_l * (int) (ramp - k) / (int) (ramp + 1u));
                    grain[i * 2u + 1u] = (s16) ((int) last_r * (int) (ramp - k) / (int) (ramp + 1u));
                } else {
                    grain[i * 2u] = 0;
                    grain[i * 2u + 1u] = 0;
                }
            }
            fade_in = 1;
            clean_frames = 0u;
            /* Ignore boot-time underruns while the loading screen owns the display or
             * before the game has started an AX voice so latency stays at 48 ms (D1). */
            if (__atomic_load_n(&s_audio_primed, __ATOMIC_ACQUIRE) &&
                __atomic_load_n(&s_voice_seen, __ATOMIC_ACQUIRE) &&
                !melee_bootui_owned()) {
                ++s_audio_starved_grains;
                if (!starved) {
                    /* A new underrun event: count it once, and (unless pinned or resuming) buy more headroom. */
                    ++s_audio_underruns;
                    if (!s_latency_fixed && !in_resume_cooldown && s_ring_target < s_ring_target_cap) {
                        u32 target = s_ring_target + VITA_RING_STEP;
                        if (target > s_ring_target_cap) target = s_ring_target_cap;
                        s_ring_target = target;
                    }
                }
                starved = 1;
            }
        } else {
            starved = 0;
            if (__atomic_load_n(&s_voice_seen, __ATOMIC_ACQUIRE) && !melee_bootui_owned()) {
                __atomic_store_n(&s_audio_primed, 1, __ATOMIC_RELEASE);
                if (!s_latency_fixed && s_ring_target > s_ring_target_base) {
                    clean_frames += want;
                    if (clean_frames >= VITA_RING_RELAX_FRAMES) {
                        u32 target = s_ring_target > s_ring_target_base + VITA_RING_RELAX_STEP
                                         ? s_ring_target - VITA_RING_RELAX_STEP
                                         : s_ring_target_base;
                        s_ring_target = target;
                        clean_frames = 0u;
                    }
                }
            }
        }
        __atomic_add_fetch(&s_ring_read, take, __ATOMIC_RELEASE);
        last_out_l = grain[(want - 1u) * 2u];
        last_out_r = grain[(want - 1u) * 2u + 1u];
        {
            const SceUID sema = __atomic_load_n(&s_mix_sema, __ATOMIC_ACQUIRE);
            if (sema >= 0 && (take != 0 || ring_fill() + VITA_AX_FRAME <= s_ring_target))
                sceKernelSignalSema(sema, 1);   /* the ring has room: wake the mixer (max count 1: extra signals fail harmlessly) */
        }
        /* Two different fade-ins.  After an underrun only the AX audio stopped, so only it ramps back up: the movie's track, mixed in next,
         * carries on and must not dip.  After a port reopen everything was silent, so the finished grain ramps. */
        if (do_fade_in) fade_in_grain(grain, want);
        melee_vita_opening_audio_mix(grain, want);
        if (port_fade_in) {
            fade_in_grain(grain, want);
            port_fade_in = 0;
        }
        port = __atomic_load_n(&s_audio_port, __ATOMIC_ACQUIRE);
        if (port >= 0) {
            const int rc = sceAudioOutOutput(port, grain);
            if (rc < 0) {
                if (!__atomic_load_n(&s_audio_thread_running, __ATOMIC_ACQUIRE)) break;
                ++consec_errors;
                if (consec_errors >= 3u ||
                    __atomic_load_n(&s_audio_port, __ATOMIC_ACQUIRE) < 0 ||
                    sceAudioOutGetRestSample(port) < 0) {
                    melee_vita_log_info("[AUDIO] sceAudioOutOutput failed (rc=0x%08X, streak=%u); reopening",
                                        (unsigned) rc, consec_errors);
                    port = reopen_audio_port("output error", 1);
                    consec_errors = 0u;
                    retry_cooldown = 0u;
                    fade_in = 0;
                    port_fade_in = 1;
                    last_out_l = 0;
                    last_out_r = 0;
                    if (port < 0) sceKernelDelayThread(50u * 1000u);
                }
            } else {
                consec_errors = 0u;
                retry_cooldown = 0u;
                __atomic_fetch_add(&s_output_seq, 1u, __ATOMIC_RELEASE);
            }
        } else {
            sceKernelDelayThread(20u * 1000u);
            if (++retry_cooldown >= 25u) {
                retry_cooldown = 0u;
                if (reopen_audio_port("retry", 1) >= 0) {
                    fade_in = 0;
                    port_fade_in = 1;
                    last_out_l = 0;
                    last_out_r = 0;
                }
            }
        }
    }
    return 0;
}

/* ---- rendering ---------------------------------------------------------- */

static u32 elapsed_us(u64 since) { return (u32) (sceKernelGetProcessTimeWide() - since); }
static void stat_max(volatile u32* slot, u32 value) { if (value > *slot) *slot = value; }

/* Effects are on only while the Reverb option is on and a callback is registered (lock held). */
static int aux_wanted(const VrAux* bus)
{
    return bus->cb != NULL && bus->ctx != NULL && melee_options_get()->reverb != 0;
}

static u32 s_first_voice_info[3];
static volatile int s_first_voice_pending;
static void audio_log_first_voice(void)
{
    if (__atomic_exchange_n(&s_first_voice_pending, 0, __ATOMIC_ACQ_REL))
        melee_vita_log_info("[AUDIO] first AX voice: format=%u ratio=%u volume=%u", s_first_voice_info[0], s_first_voice_info[1], s_first_voice_info[2]);
}

/* Step 1 (lock held): the game's AX callback, then the snapshot. */
static void render_begin(VrCtx* ctx)
{
    static u8 logged_running_voice;
    u32 i;
    const u64 started = sceKernelGetProcessTimeWide();
    if (s_ax_callback != NULL) s_ax_callback();
    stat_max(&s_stat_cb_max_us, elapsed_us(started));
    if (!logged_running_voice) {
        for (i = 0; i < VITA_AX_VOICES; ++i) {
            const VitaVoice* v = &s_voices[i];
            if (v->used && v->voice.pb.state != 0) {
                /* logged later by audio_log_stats, outside the lock: a log line is a card write (test builds flush the first 2048 lines), and
                 * writing it here held the game's interrupt lock for 10-19 ms in round 34 (the first [AUDIO] line's lockmax/preempt) */
                s_first_voice_info[0] = v->voice.pb.addr.format;
                s_first_voice_info[1] = vr_pair(v->voice.pb.src.ratioHi, v->voice.pb.src.ratioLo);
                s_first_voice_info[2] = v->voice.pb.ve.currentVolume;
                __atomic_store_n(&s_first_voice_pending, 1, __ATOMIC_RELEASE);
                __atomic_store_n(&s_voice_seen, 1, __ATOMIC_RELEASE);
                logged_running_voice = 1;
                break;
            }
        }
    }
    vr_snapshot(ctx, s_voices, s_render_epoch, aux_wanted(&s_aux_a), aux_wanted(&s_aux_b));
}

/* Step 3 (s_irq_lock and s_fx_lock held): effects, write-back, PCM.  Returns 1 if `output` holds a frame. */
static int render_commit_fx_locked(VrCtx* ctx, s16* output)
{
    int ok;
    if (ctx->epoch != s_render_epoch) { ++s_stat_discards; return 0; }
    vr_effects(ctx, &s_aux_a, &s_aux_b, output);
    ok = vr_writeback(ctx, s_voices, s_render_epoch);
    if (ok) ++s_render_epoch; else ++s_stat_discards;
    return ok;
}

/* Step 3 (lock held): effects, write-back, PCM.  Returns 1 if `output` holds a frame. */
static int render_commit(VrCtx* ctx, s16* output)
{
    int ok;
    if (ctx->epoch != s_render_epoch) { ++s_stat_discards; return 0; }
    fx_lock();
    vr_effects(ctx, &s_aux_a, &s_aux_b, output);
    fx_unlock();
    ok = vr_writeback(ctx, s_voices, s_render_epoch);
    if (ok) ++s_render_epoch; else ++s_stat_discards;
    return ok;
}

/* All three steps with s_irq_lock and s_fx_lock held throughout (Core 0 ring top-up). */
static int render_audio_frame_fx_locked(s16* output)
{
    render_begin(&s_ctx_game);
    vr_mix(&s_ctx_game, s_aram, MELEE_VITA_ARAM_SIZE);
    return render_commit_fx_locked(&s_ctx_game, output);
}

/* All three steps with the lock held throughout (single-threaded fallback). */
static int render_audio_frame(s16* output)
{
    render_begin(&s_ctx_game);
    vr_mix(&s_ctx_game, s_aram, MELEE_VITA_ARAM_SIZE);
    return render_commit(&s_ctx_game, output);
}

static void ring_push(const s16* frame)
{
    const u32 write = __atomic_load_n(&s_ring_write, __ATOMIC_ACQUIRE);
    const u32 slot = write % VITA_RING_FRAMES;
    const u32 first = VITA_RING_FRAMES - slot < VITA_AX_FRAME ? VITA_RING_FRAMES - slot : VITA_AX_FRAME;
    memcpy(s_ring + slot * 2u, frame, first * 2u * sizeof(s16));
    if (first < VITA_AX_FRAME) memcpy(s_ring, frame + first * 2u, (VITA_AX_FRAME - first) * 2u * sizeof(s16));
    __atomic_add_fetch(&s_ring_write, VITA_AX_FRAME, __ATOMIC_RELEASE);
}

/* The effects' lock: mixer acquires s_fx_lock after committing under s_irq_lock and drops s_irq_lock before running vr_effects + ring_push. */

#ifndef MELEE_VITA_RELEASE
/* CPU time the calling thread has used, in microseconds (0 when the kernel does not say): wall - cpu across a step is the time the thread was kept off its core. */
static u64 thread_cpu_us(void)
{
    SceKernelThreadInfo info;
    memset(&info, 0, sizeof(info));
    info.size = sizeof(info);
    return sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) < 0 ? 0u : (u64) info.runClocks;
}
#endif

/* Game thread, lock held: top the ring up to `target` (at most max_frames frames).  Returns the frames rendered. */
static u32 mix_ahead_locked(u32 target, u32 max_frames)
{
    static s16 ax_frame[VITA_AX_FRAME * 2] __attribute__((aligned(64)));
    const int threaded = s_mix_thread >= 0 &&
                         __atomic_load_n(&s_mix_thread_running, __ATOMIC_ACQUIRE) != 0;
    u32 rendered = 0;
    if (ring_fill() + VITA_AX_FRAME > target || max_frames == 0u) return 0;
    if (threaded) {
        /* Core 2 mixer is active: if it holds s_fx_lock it is already running effects
         * and pushing a fresh frame to s_ring, so bail immediately instead of spinning
         * on blocking fx_lock() while Core 0 holds s_irq_lock. */
        if (!fx_try_lock()) {
            ++s_stat_fx_skips;
            return 0;
        }
    } else {
        fx_lock();
    }
    while (ring_fill() + VITA_AX_FRAME <= target && rendered < max_frames) {
        if (render_audio_frame_fx_locked(ax_frame)) ring_push(ax_frame);
        ++rendered;
    }
    fx_unlock();
    return rendered;
}

/* Mixer thread: take the lock without ever waiting for the game in step 1 (the game may be waiting on something we own), but do wait in step 3
 * (a few microseconds of game critical section, or a longer one such as the DVD poll).  Gives up if the thread is being shut down. */
static int enter_audio_blocking(void)
{
    while (!melee_vita_irq_try_enter_audio()) {
        if (!__atomic_load_n(&s_mix_thread_running, __ATOMIC_ACQUIRE)) return 0;
        ++s_stat_commit_waits;
        sceKernelDelayThread(100u);
    }
    return 1;
}

/* Mixer thread: returns the frames rendered; *blocked is set when the game held the lock for the begin step (retry soon) as opposed to a full ring. */
static u32 mix_ahead_thread(u32 target, u32 max_frames, int* blocked)
{
    static s16 ax_frame[VITA_AX_FRAME * 2] __attribute__((aligned(64)));
    u32 rendered = 0;
    *blocked = 0;
    while (ring_fill() + VITA_AX_FRAME <= target && rendered < max_frames) {
        u64 t0, t1, t2, t4;
        u32 held;
#ifndef MELEE_VITA_RELEASE
        u64 cpu0, cpu1;
        u32 lost = 0;
#endif
        int ok;
#ifndef MELEE_VITA_RELEASE
        cpu0 = thread_cpu_us();
#endif
        if (!melee_vita_irq_try_enter_audio()) { *blocked = 1; break; }
        t0 = sceKernelGetProcessTimeWide();
        render_begin(&s_ctx_mixer);
        melee_vita_irq_leave_audio();
        t1 = sceKernelGetProcessTimeWide();
#ifndef MELEE_VITA_RELEASE
        cpu1 = thread_cpu_us();
#endif
        held = (u32) (t1 - t0);
        if (__atomic_load_n(&s_first_voice_pending, __ATOMIC_ACQUIRE)) audio_log_first_voice();   /* a card write: never under the lock */
#ifndef MELEE_VITA_RELEASE
        if (held > 1000u && cpu1 >= cpu0) lost = (u32) ((t1 - t0) > (cpu1 - cpu0) ? (t1 - t0) - (cpu1 - cpu0) : 0);
#endif
        vr_mix(&s_ctx_mixer, s_aram, MELEE_VITA_ARAM_SIZE);
        t2 = sceKernelGetProcessTimeWide();
        stat_max(&s_stat_mix_max_us, (u32) (t2 - t1));
        if (s_ctx_mixer.epoch != __atomic_load_n(&s_render_epoch, __ATOMIC_ACQUIRE)) {
            __atomic_add_fetch(&s_stat_discards, 1u, __ATOMIC_RELAXED);
            ++rendered;
            continue;
        }
        if (!enter_audio_blocking()) break;
        t4 = sceKernelGetProcessTimeWide();
#ifndef MELEE_VITA_RELEASE
        cpu0 = thread_cpu_us();
#endif
        ok = vr_writeback(&s_ctx_mixer, s_voices, s_render_epoch);
        if (ok) {
            ++s_render_epoch;
            fx_lock();
        } else {
            ++s_stat_discards;
        }
        melee_vita_irq_leave_audio();
        {
            const u64 t5 = sceKernelGetProcessTimeWide();
            held += (u32) (t5 - t4);
#ifndef MELEE_VITA_RELEASE
            if (t5 - t4 > 1000u) {
                cpu1 = thread_cpu_us();
                if (cpu1 >= cpu0 && (t5 - t4) > (cpu1 - cpu0)) lost += (u32) ((t5 - t4) - (cpu1 - cpu0));
            }
#endif
        }
        stat_max(&s_stat_lock_max_us, held);
#ifndef MELEE_VITA_RELEASE
        stat_max(&s_stat_preempt_max_us, lost);
#endif
        if (!ok) {
            ++rendered;
            continue;
        }
        /* effects, PCM conversion, and ring push run outside s_irq_lock; committed under s_fx_lock so order matches epoch */
        {
            const u64 tfx0 = sceKernelGetProcessTimeWide();
            vr_effects(&s_ctx_mixer, &s_aux_a, &s_aux_b, ax_frame);
            ring_push(ax_frame);
            fx_unlock();
            stat_max(&s_stat_fx_max_us, (u32) (sceKernelGetProcessTimeWide() - tfx0));
        }
        ++s_stat_frames;
        atomic_fetch_add_explicit(&s_audio_mix_us_pending,
                                  (u32) (sceKernelGetProcessTimeWide() - t0),
                                  memory_order_relaxed);
        ++rendered;
    }
    return rendered;
}

/* Mixer thread.  c2db118 mixed on the output thread itself, up to
 * the whole 250 ms target before handing SceAudioOut its next grain; after
 * a ring flush (scene changes, e.g. entering character select) that starved
 * the hardware queue and crackled.  Mixing on its own thread, a few frames
 * at a time, keeps the output thread free to feed the hardware.  With the ring full it sleeps on a semaphore that the output thread signals after
 * each grain (no 1 ms polling); when the game holds the lock it retries after 200 us.  Placement: see melee_cores (cores 1+2 by default). */
#define VITA_MIX_BATCH 4u
static int audio_mix_thread(SceSize args, void* argp)
{
    (void) args;
    (void) argp;
    melee_fpu_thread_init();
    melee_cores_place_self(MELEE_ROLE_AUDIO_MIX);
    while (__atomic_load_n(&s_mix_thread_running, __ATOMIC_ACQUIRE)) {
        int blocked;
        const u32 rendered = mix_ahead_thread(s_ring_target, VITA_MIX_BATCH, &blocked);
        if (rendered == 0u) {
            if (blocked || s_mix_sema < 0) {
                /* the game is in a critical section */
                sceKernelDelayThread(blocked ? 200u : 1000u);
            } else {
                /* ring full: wait for the next grain to be consumed (the timeout keeps the shutdown flag and a changed target noticed) */
                SceUInt timeout = 20000u;
                sceKernelWaitSema(s_mix_sema, 1, &timeout);
            }
        }
    }
    return 0;
}

static u16 from_be16(u16 value) { return __builtin_bswap16(value); }
static u32 pair(u16 high, u16 low) { return vr_pair(high, low); }
static void set_pair(u16* high, u16* low, u32 value) { vr_set_pair(high, low, value); }

u8* aurora_aram_base(void) { return s_aram; }
void* ARGetStorageAddress(void) { return s_aram; }
u32 ARGetSize(void) { return MELEE_VITA_ARAM_SIZE; }
BOOL ARCheckInit(void) { return s_aram != NULL; }

u32 ARInit(u32* stack_index_addr, u32 num_entries)
{
    if (s_aram == NULL) s_aram = calloc(1, MELEE_VITA_ARAM_SIZE);
    s_aram_stack = 0x4000;
    s_aram_lengths = stack_index_addr;
    s_aram_blocks = num_entries;
    s_aram_free_blocks = num_entries;
    return s_aram != NULL ? s_aram_stack : 0;
}

u32 ARAlloc(u32 length)
{
    u32 result;
    length = (length + 31u) & ~31u;
    if (s_aram == NULL || s_aram_free_blocks == 0 ||
        length > MELEE_VITA_ARAM_SIZE - s_aram_stack) return 0;
    result = s_aram_stack;
    s_aram_stack += length;
    if (s_aram_lengths != NULL)
        s_aram_lengths[s_aram_blocks - s_aram_free_blocks] = length;
    --s_aram_free_blocks;
    return result;
}

u32 ARFree(u32* length)
{
    u32 released = 0;
    if (s_aram_free_blocks < s_aram_blocks && s_aram_lengths != NULL) {
        released = s_aram_lengths[s_aram_blocks - s_aram_free_blocks - 1u];
        if (released <= s_aram_stack - 0x4000u) s_aram_stack -= released;
        ++s_aram_free_blocks;
    }
    if (length != NULL) *length = released;
    return s_aram_stack;
}

static void arq_exec_job(const VitaArqJob* job)
{
    if (job->length != 0u) {
        if (job->type == ARAM_DIR_MRAM_TO_ARAM) {
            if (s_aram != NULL && job->destination < MELEE_VITA_ARAM_SIZE &&
                job->length <= MELEE_VITA_ARAM_SIZE - job->destination)
                memcpy(s_aram + job->destination, (const void*) job->source,
                       job->length);
        } else if (s_aram != NULL && job->source < MELEE_VITA_ARAM_SIZE &&
                   job->length <= MELEE_VITA_ARAM_SIZE - job->source) {
            memcpy((void*) job->destination, s_aram + job->source, job->length);
            melee_hd_renderer_notify_write((void*) job->destination, job->length);
        }
    }
    if (job->callback != NULL) job->callback(job->request);
}

void ARQInit(void)
{
    AX_LOCKED({
        __atomic_store_n(&s_arq_read, 0u, __ATOMIC_RELEASE);
        __atomic_store_n(&s_arq_write, 0u, __ATOMIC_RELEASE);
    });
}

void ARQPostRequest(ARQRequest* request, uintptr_t owner, u32 type,
                    u32 priority, uintptr_t source, uintptr_t destination,
                    u32 length, ARQCallback callback)
{
    if (request == NULL) return;
    request->next = NULL;
    request->owner = owner;
    request->type = type;
    request->priority = priority;
    request->source = source;
    request->dest = destination;
    request->length = length;
    request->callback = callback;
    AX_LOCKED({
        /* Never drop a request if the ring fills: drain oldest job(s) synchronously in FIFO order
         * under s_irq_lock (same lock poll_arq runs under, so zero deadlock risk with audio-mix). */
        while (((s_arq_write + 1u) % VITA_ARQ_CAPACITY) == s_arq_read) {
            VitaArqJob oldest = s_arq[s_arq_read];
            __atomic_store_n(&s_arq_read, (s_arq_read + 1u) % VITA_ARQ_CAPACITY, __ATOMIC_RELEASE);
            arq_exec_job(&oldest);
        }
        s_arq[s_arq_write] = (VitaArqJob) {
            request, type, source, destination, length, callback
        };
        __atomic_store_n(&s_arq_write, (s_arq_write + 1u) % VITA_ARQ_CAPACITY, __ATOMIC_RELEASE);
    });
}

static void poll_arq(void)
{
    while (s_arq_read != s_arq_write) {
        VitaArqJob job = s_arq[s_arq_read];
        __atomic_store_n(&s_arq_read, (s_arq_read + 1u) % VITA_ARQ_CAPACITY, __ATOMIC_RELEASE);
        arq_exec_job(&job);
    }
}

void AXInit(void)
{
    u32 i;
    AX_LOCKED({
        memset(s_voices, 0, sizeof(s_voices));
        for (i = 0; i < VITA_AX_VOICES; ++i) s_voices[i].voice.index = i;
        ++s_render_epoch;       /* a frame the mixer is in the middle of belongs to the old voice table */
    });
    if (__atomic_load_n(&s_audio_port, __ATOMIC_ACQUIRE) < 0) {
        int port;
        audio_config_init();
        port = open_audio_port_with_volume(s_grain);
        if (port < 0 && s_grain != 512u) {
            melee_vita_log_info("[AUDIO] grain %u refused (%d), retrying 512", s_grain, port);
            s_grain = 512u;
            port = open_audio_port_with_volume(s_grain);
        }
        __atomic_store_n(&s_audio_port, port, __ATOMIC_RELEASE);
        if (port < 0) {
            char detail[64];
            snprintf(detail, sizeof detail, "sceAudioOutOpenPort: 0x%08X", (unsigned) port);
            (void) melee_bootui_error(BUI_ERR_NO_AUDIO, detail, 1);   /* a clear screen; continuing means playing without sound */
        }
        melee_vita_log_info("[AUDIO] SceAudioOut port result: %d grain=%u latency=%u ms (cap %u ms%s) reverb=%u",
                            port, s_grain, s_ring_target * 1000u / VITA_AX_RATE,
                            s_ring_target_cap * 1000u / VITA_AX_RATE, s_latency_fixed ? ", fixed" : "",
                            (unsigned) melee_options_get()->reverb);
        if (port >= 0 && s_audio_thread < 0) {
            s_audio_thread_running = 1;
            s_audio_thread = sceKernelCreateThread(
                "melee audio out", audio_output_thread, melee_cores_priority(MELEE_ROLE_AUDIO_OUT),
                0x10000, 0, melee_cores_mask(MELEE_ROLE_AUDIO_OUT), NULL);
            if (s_audio_thread >= 0) {
                s_mix_thread_running = 1;
                __atomic_store_n(&s_mix_sema,
                                 sceKernelCreateSema("melee audio mix", 0, 0, 1, NULL),
                                 __ATOMIC_RELEASE);
                s_mix_thread = sceKernelCreateThread(
                    "melee audio mix", audio_mix_thread, melee_cores_priority(MELEE_ROLE_AUDIO_MIX),
                    0x20000, 0, melee_cores_mask(MELEE_ROLE_AUDIO_MIX), NULL);
                if (s_mix_thread >= 0) {
                    melee_vita_irq_init(s_mix_thread);
                    if (sceKernelStartThread(s_mix_thread, 0, NULL) < 0) {
                        SceUID sema;
                        sceKernelDeleteThread(s_mix_thread);
                        s_mix_thread = -1;
                        __atomic_store_n(&s_mix_thread_running, 0, __ATOMIC_RELEASE);
                        melee_vita_irq_init(-1);
                        sema = __atomic_exchange_n(&s_mix_sema, -1, __ATOMIC_ACQ_REL);
                        if (sema >= 0) sceKernelDeleteSema(sema);
                    }
                } else {
                    SceUID sema = __atomic_exchange_n(&s_mix_sema, -1, __ATOMIC_ACQ_REL);
                    if (sema >= 0) sceKernelDeleteSema(sema);
                    __atomic_store_n(&s_mix_thread_running, 0, __ATOMIC_RELEASE);
                }
                if (sceKernelStartThread(s_audio_thread, 0, NULL) < 0) {
                    SceUID sema;
                    sceKernelDeleteThread(s_audio_thread);
                    s_audio_thread = -1;
                    __atomic_store_n(&s_audio_thread_running, 0, __ATOMIC_RELEASE);
                    if (s_mix_thread >= 0) {
                        __atomic_store_n(&s_mix_thread_running, 0, __ATOMIC_RELEASE);
                        sema = __atomic_load_n(&s_mix_sema, __ATOMIC_ACQUIRE);
                        if (sema >= 0) sceKernelSignalSema(sema, 1);
                        sceKernelWaitThreadEnd(s_mix_thread, NULL, NULL);
                        sceKernelDeleteThread(s_mix_thread);
                        s_mix_thread = -1;
                        melee_vita_irq_init(-1);
                    }
                    sema = __atomic_exchange_n(&s_mix_sema, -1, __ATOMIC_ACQ_REL);
                    if (sema >= 0) sceKernelDeleteSema(sema);
                }
            } else {
                __atomic_store_n(&s_audio_thread_running, 0, __ATOMIC_RELEASE);
            }
            melee_vita_log_info("[AUDIO] output thread=%d mix thread=%d",
                                s_audio_thread, s_mix_thread);
        }
    }
}

void AXQuit(void)
{
    int port;
    SceUID sema;
    if (s_mix_thread >= 0) {
        __atomic_store_n(&s_mix_thread_running, 0, __ATOMIC_RELEASE);
        sema = __atomic_load_n(&s_mix_sema, __ATOMIC_ACQUIRE);
        if (sema >= 0) sceKernelSignalSema(sema, 1);
        sceKernelWaitThreadEnd(s_mix_thread, NULL, NULL);
        sceKernelDeleteThread(s_mix_thread);
        s_mix_thread = -1;
    }
    if (s_audio_thread >= 0) {
        SceUInt timeout = 1000u * 1000u;
        int rc;
        __atomic_store_n(&s_audio_thread_running, 0, __ATOMIC_RELEASE);
        rc = sceKernelWaitThreadEnd(s_audio_thread, NULL, &timeout);
        if (rc < 0) {
            const int stuck = __atomic_exchange_n(&s_audio_port, -1, __ATOMIC_ACQ_REL);
            const int closing = __atomic_exchange_n(&s_closing_port, -1, __ATOMIC_ACQ_REL);
            if (stuck >= 0) sceAudioOutReleasePort(stuck);
            if (closing >= 0 && closing != stuck) sceAudioOutReleasePort(closing);
            timeout = 1000u * 1000u;
            rc = sceKernelWaitThreadEnd(s_audio_thread, NULL, &timeout);
        }
        if (rc >= 0) sceKernelDeleteThread(s_audio_thread);
        s_audio_thread = -1;
    }
    /* Delete s_mix_sema AFTER both mix and output threads have exited so neither can touch it,
     * and even if s_mix_thread was never started. */
    sema = __atomic_exchange_n(&s_mix_sema, -1, __ATOMIC_ACQ_REL);
    if (sema >= 0) sceKernelDeleteSema(sema);
    port = __atomic_exchange_n(&s_audio_port, -1, __ATOMIC_ACQ_REL);
    release_audio_port_drained(port);
}

static AXVPB* AXAcquireVoice_unlocked(u32 priority, void (*callback)(void*), u32 user_context)
{
    VitaVoice* selected = NULL;
    u32 i, gen, gen_ve;
    for (i = 0; i < VITA_AX_VOICES; ++i) {
        if (!s_voices[i].used) { selected = &s_voices[i]; break; }
    }
    if (selected == NULL) {
        for (i = 0; i < VITA_AX_VOICES; ++i) {
            if ((u32) s_voices[i].voice.priority < priority &&
                (selected == NULL || s_voices[i].voice.priority < selected->voice.priority))
                selected = &s_voices[i];
        }
    }
    if (selected == NULL) return NULL;
    if (selected->used && selected->voice.callback != NULL)
        selected->voice.callback(&selected->voice);
    i = selected->voice.index;
    gen = selected->gen + 1u;
    gen_ve = selected->gen_ve + 1u;
    memset(selected, 0, sizeof(*selected));
    selected->gen = gen;
    selected->gen_ve = gen_ve;
    selected->used = GX_TRUE;
    selected->voice.index = i;
    selected->voice.priority = (int) priority;
    selected->voice.callback = callback;
    selected->voice.userContext = user_context;
    return &selected->voice;
}
AXVPB* AXAcquireVoice(u32 priority, void (*callback)(void*), u32 user_context)
{
    AXVPB* result;
    AX_LOCKED(result = AXAcquireVoice_unlocked(priority, callback, user_context));
    return result;
}


static void AXFreeVoice_unlocked(AXVPB* voice)
{
    if (voice == NULL) return;
    ((VitaVoice*) voice)->used = GX_FALSE;
    voice->pb.state = 0;
    vr_touch((VitaVoice*) voice);
}
void AXFreeVoice(AXVPB* voice)
{
    AX_LOCKED(AXFreeVoice_unlocked(voice));
}


void AXRegisterCallback(void (*callback)(void)) { s_ax_callback = callback; }
/* The effect's longest line in frames, so the gate knows how long a silent bus must stay silent before the effect can be skipped. */
static int fx_longest_path(void (*cb)(void*, void*), void* ctx)
{
    int longest = 0, c, k;
    if (cb == NULL || ctx == NULL) return 0;
    for (c = 0; c < VFX_CHANNELS; ++c) {
        int n = (int) vfx_comb_len[c][2];
        if ((void*) cb == (void*) AXFXDelayCallback) {
            n = (int) ((struct AXFX_DELAY*) ctx)->currentSize[c];
        } else {
            for (k = 0; k < 3; ++k) n += (int) vfx_allpass_len[c][k];
        }
        if (n > longest) longest = n;
    }
    return longest;
}

static void aux_register(VrAux* bus, void (*callback)(void*, void*), void* context)
{
    AX_LOCKED(FX_LOCKED({
        bus->cb = callback;
        bus->ctx = context;
        bus->quiet = 0;
        bus->hold = callback != NULL ? fx_longest_path(callback, context) / (int) VITA_AX_FRAME + 1 : 0;
    }));
}
void AXRegisterAuxACallback(void (*callback)(void*, void*), void* context)
{ aux_register(&s_aux_a, callback, context); }
void AXRegisterAuxBCallback(void (*callback)(void*, void*), void* context)
{ aux_register(&s_aux_b, callback, context); }

/* Voice setters.  Every one runs under the lock (so it never lands in the middle of the mixer's begin / commit steps) and the ones that write
 * mixer-owned stream state also bump the voice's generation, which stops an in-flight frame from overwriting the new state (audio_render.h).
 * The mixer only reads the rest (priority, mix levels, ratio, loop / end addresses, ADPCM coefficients and loop state, envelope delta): a change
 * to those lands in the next frame at the latest. */
void AXSetVoicePriority(AXVPB* p, u32 v) { if (p) AX_LOCKED(p->priority = (int) v); }
void AXSetVoiceState(AXVPB* p, u16 v) { if (p) AX_LOCKED({ p->pb.state = v; vr_touch((VitaVoice*) p); }); }
void AXSetVoiceMix(AXVPB* p, AXPBMIX* v) { if (p && v) AX_LOCKED(p->pb.mix = *v); }
void AXSetVoiceItdOn(AXVPB* p) { if (p) AX_LOCKED(p->pb.itd.flag = 1); }
void AXSetVoiceItdTarget(AXVPB* p, u16 l, u16 r)
{ if (p) AX_LOCKED({ p->pb.itd.targetShiftL = l; p->pb.itd.targetShiftR = r; }); }
void AXSetVoiceVe(AXVPB* p, AXPBVE* v) { if (p && v) AX_LOCKED({ p->pb.ve = *v; vr_touch_ve((VitaVoice*) p); }); }
void AXSetVoiceVeDelta(AXVPB* p, s16 v) { if (p) AX_LOCKED(p->pb.ve.currentDelta = v); }
static void AXSetVoiceAdpcm_unlocked(AXVPB* p, AXPBADPCM* value)
{
    VitaVoice* voice = (VitaVoice*) p;
    u32 i;
    if (p == NULL || value == NULL) return;
    for (i = 0; i < 8; ++i) {
        p->pb.adpcm.a[i][0] = from_be16(value->a[i][0]);
        p->pb.adpcm.a[i][1] = from_be16(value->a[i][1]);
    }
    p->pb.adpcm.gain = from_be16(value->gain);
    p->pb.adpcm.pred_scale = from_be16(value->pred_scale);
    p->pb.adpcm.yn1 = from_be16(value->yn1);
    p->pb.adpcm.yn2 = from_be16(value->yn2);
    voice->predictor_scale = p->pb.adpcm.pred_scale;
    voice->yn1 = (s16) p->pb.adpcm.yn1;
    voice->yn2 = (s16) p->pb.adpcm.yn2;
    vr_touch(voice);
}
void AXSetVoiceAdpcm(AXVPB* p, AXPBADPCM* value)
{
    AX_LOCKED(AXSetVoiceAdpcm_unlocked(p, value));
}

static void AXSetVoiceAdpcmLoop_unlocked(AXVPB* p, AXPBADPCMLOOP* value)
{
    if (p == NULL || value == NULL) return;
    p->pb.adpcmLoop.loop_pred_scale = from_be16(value->loop_pred_scale);
    p->pb.adpcmLoop.loop_yn1 = from_be16(value->loop_yn1);
    p->pb.adpcmLoop.loop_yn2 = from_be16(value->loop_yn2);
}
void AXSetVoiceAdpcmLoop(AXVPB* p, AXPBADPCMLOOP* value)
{
    AX_LOCKED(AXSetVoiceAdpcmLoop_unlocked(p, value));
}

static void AXSetVoiceSrc_unlocked(AXVPB* p, AXPBSRC* value)
{
    VitaVoice* voice = (VitaVoice*) p;
    if (p == NULL || value == NULL) return;
    p->pb.src = *value;
    voice->fraction = value->currentAddressFrac;
    vr_touch(voice);
}
void AXSetVoiceSrc(AXVPB* p, AXPBSRC* value)
{
    AX_LOCKED(AXSetVoiceSrc_unlocked(p, value));
}

void AXSetVoiceSrcRatio(AXVPB* p, float ratio)
{
    if (p) {
        const u32 fixed = (u32) (ratio * 65536.0f);
        AX_LOCKED({ p->pb.src.ratioHi = fixed >> 16; p->pb.src.ratioLo = fixed; });
    }
}

static void AXSetVoiceAddr_unlocked(AXVPB* p, AXPBADDR* value)
{
    VitaVoice* voice = (VitaVoice*) p;
    if (p == NULL || value == NULL) return;
    p->pb.addr.loopFlag = from_be16(value->loopFlag);
    p->pb.addr.format = from_be16(value->format);
    p->pb.addr.loopAddressHi = from_be16(value->loopAddressHi);
    p->pb.addr.loopAddressLo = from_be16(value->loopAddressLo);
    p->pb.addr.endAddressHi = from_be16(value->endAddressHi);
    p->pb.addr.endAddressLo = from_be16(value->endAddressLo);
    p->pb.addr.currentAddressHi = from_be16(value->currentAddressHi);
    p->pb.addr.currentAddressLo = from_be16(value->currentAddressLo);
    voice->loop_address = pair(p->pb.addr.loopAddressHi,
                               p->pb.addr.loopAddressLo);
    voice->end_address = pair(p->pb.addr.endAddressHi,
                              p->pb.addr.endAddressLo);
    voice->current_address = pair(p->pb.addr.currentAddressHi,
                                  p->pb.addr.currentAddressLo);
    voice->fraction = 0;
    voice->previous_sample = 0;
    voice->current_sample = 0;
    vr_touch(voice);
}
void AXSetVoiceAddr(AXVPB* p, AXPBADDR* value)
{
    AX_LOCKED(AXSetVoiceAddr_unlocked(p, value));
}


void AXSetVoiceLoop(AXVPB* p, u16 value) { if (p) AX_LOCKED(p->pb.addr.loopFlag = value); }
void AXSetVoiceLoopAddr(AXVPB* p, u32 value)
{ if (p) AX_LOCKED({ ((VitaVoice*) p)->loop_address = value; set_pair(&p->pb.addr.loopAddressHi, &p->pb.addr.loopAddressLo, value); }); }
void AXSetVoiceEndAddr(AXVPB* p, u32 value)
{ if (p) AX_LOCKED({ ((VitaVoice*) p)->end_address = value; set_pair(&p->pb.addr.endAddressHi, &p->pb.addr.endAddressLo, value); }); }
void AXSetVoiceCurrentAddr(AXVPB* p, u32 value)
{ if (p) AX_LOCKED({ ((VitaVoice*) p)->current_address = value; set_pair(&p->pb.addr.currentAddressHi, &p->pb.addr.currentAddressLo, value); vr_touch((VitaVoice*) p); }); }

/* Rate-limited audio line for the console log: one line every ~10 s while the mixer is running, plus one at once when the underrun count moves.
 * Fields: ring = frames queued now, target = the mixer's fill target (ms, grows by itself after underruns), underruns = events since boot,
 * starved = grains of silence, topups = ring top-ups done by the game thread (the mixer thread fell behind), discards = frames dropped because
 * the game top-up rendered in the same slot, lockmax = longest time the mixer held the game's interrupt lock for one frame (callback + snapshot + write-back),
 * cb = longest AX callback, mix = longest lock-free mix step, fx = longest effects + PCM step (lock-free), preempt = the longest time the mixer was
 * kept off its core while it held the game's lock (wall minus thread CPU time: a lockmax that is mostly preempt is the OS's doing, not the code's),
 * fxskips = game top-ups that went out dry because the mixer was inside an effect, waits = commit lock retries. */
static void audio_log_stats(void)
{
    static u64 last_us;
    static u32 last_underruns;
    const u64 now = sceKernelGetProcessTimeWide();
    const u32 underruns = s_audio_underruns;
    if (underruns == last_underruns && now - last_us < 10000000u) return;
    if (s_stat_frames == 0u && underruns == last_underruns) return;
    last_us = now;
    last_underruns = underruns;
    melee_vita_log_info(
        "[AUDIO] ring=%u target=%ums underruns=%u starved=%u topups=%u discards=%u frames=%u lockmax=%uus cb=%uus mix=%uus fx=%uus preempt=%uus fxskips=%u waits=%u",
        ring_fill(), s_ring_target * 1000u / VITA_AX_RATE, underruns, s_audio_starved_grains, s_stat_topups,
        s_stat_discards, s_stat_frames, s_stat_lock_max_us, s_stat_cb_max_us, s_stat_mix_max_us, s_stat_fx_max_us, s_stat_preempt_max_us,
        s_stat_fx_skips, s_stat_commit_waits);
    s_stat_lock_max_us = s_stat_cb_max_us = s_stat_mix_max_us = s_stat_fx_max_us = s_stat_preempt_max_us = 0u;
}

/* 1 while an ARQ request waits for poll_arq (the disc waits' spin loops look at this to skip their sleep when the poll will do work). */
int melee_vita_audio_arq_busy(void)
{
    return __atomic_load_n(&s_arq_read, __ATOMIC_ACQUIRE) !=
           __atomic_load_n(&s_arq_write, __ATOMIC_ACQUIRE);
}

void melee_vita_audio_poll(void)
{
    static s16 output[VITA_AUDIO_GRAIN_MAX * 2] __attribute__((aligned(64)));
    static s16 ax_frame[VITA_AX_FRAME * 2] __attribute__((aligned(64)));
    static u32 ax_frame_offset = VITA_AX_FRAME;
    static u32 s_seen_app_resume, s_seen_reopen_poll, s_watch_seq, s_watch_reopen_seq;
    static u32 s_watch_grace_us = 150000u;
    static u64 s_watch_start_us;
    static int s_watch_active, s_watch_reopen_extended;
    static u32 s_st_seen_reopen, s_st_consec_errors;
    static uint32_t s_st_seen_epoch;
    u32 sample;
    int port;
    poll_arq();
    if (s_audio_thread >= 0) {
        /* Drain-stall watchdog after APP_RESUME / SYSTEM_RESUME (Galaxy a73a3870):
         * if audio_output_thread stays blocked inside sceAudioOutOutput with no progress for 150 ms
         * (350 ms post-reopen grace, 500 ms bounded ceiling while a reopen is in flight), release any
         * stuck/closing port FIRST to unblock it, then request a clean reopen. Normal PS-button
         * returns advance s_output_seq within one grain (~8 ms) and stay completely gapless. */
        const u32 app_r = __atomic_load_n(&s_app_resume_req, __ATOMIC_ACQUIRE);
        const u32 sys_r = __atomic_load_n(&s_reopen_req, __ATOMIC_ACQUIRE);
        const u64 now = sceKernelGetProcessTimeWide();
        if (app_r != s_seen_app_resume || sys_r != s_seen_reopen_poll) {
            const int is_sys = (sys_r != s_seen_reopen_poll);
            s_seen_app_resume = app_r;
            s_seen_reopen_poll = sys_r;
            if (!s_watch_active) {
                s_watch_active = 1;
                s_watch_reopen_extended = 0;
                s_watch_start_us = now;
                s_watch_seq = __atomic_load_n(&s_output_seq, __ATOMIC_ACQUIRE);
                s_watch_reopen_seq = __atomic_load_n(&s_reopen_done_seq, __ATOMIC_ACQUIRE);
                s_watch_grace_us = is_sys ? 350000u : 150000u;
            } else if (is_sys) {
                s_watch_start_us = now;
                s_watch_grace_us = 350000u;
                s_watch_reopen_extended = 0;
            }
        }
        if (s_watch_active) {
            const int reopening = __atomic_load_n(&s_reopening, __ATOMIC_ACQUIRE);
            const u32 cur_reopen_done = __atomic_load_n(&s_reopen_done_seq, __ATOMIC_ACQUIRE);
            if (__atomic_load_n(&s_output_seq, __ATOMIC_ACQUIRE) != s_watch_seq) {
                s_watch_active = 0;
                s_watch_reopen_extended = 0;
            } else if (cur_reopen_done != s_watch_reopen_seq) {
                s_watch_start_us = now;
                s_watch_reopen_seq = cur_reopen_done;
                s_watch_grace_us = 350000u;
                s_watch_reopen_extended = 0;
            } else if (reopening != 0 && !s_watch_reopen_extended) {
                /* Grant a single bounded 500 ms ceiling for reopen_audio_port() instead of
                 * suppressing the watchdog forever if a port call stalls. */
                s_watch_reopen_extended = 1;
                s_watch_start_us = now;
                s_watch_grace_us = 500000u;
            } else if (now >= s_watch_start_us && (now - s_watch_start_us) >= (u64) s_watch_grace_us) {
                const int stuck = __atomic_exchange_n(&s_audio_port, -1, __ATOMIC_ACQ_REL);
                const int closing = __atomic_exchange_n(&s_closing_port, -1, __ATOMIC_ACQ_REL);
                s_watch_active = 0;
                s_watch_reopen_extended = 0;
                melee_vita_log_info("[AUDIO] output thread stalled >=%u ms after resume; releasing port %d (closing=%d) to recover",
                                    (unsigned) (s_watch_grace_us / 1000u), stuck, closing);
                /* Release stuck/closing port BEFORE signalling s_reopen_req so the output thread unblocks cleanly. */
                if (stuck >= 0) sceAudioOutReleasePort(stuck);
                if (closing >= 0 && closing != stuck) sceAudioOutReleasePort(closing);
                __atomic_fetch_add(&s_reopen_req, 1u, __ATOMIC_ACQ_REL);
                s_seen_reopen_poll = __atomic_load_n(&s_reopen_req, __ATOMIC_ACQUIRE);
            }
        }
    }
    if (s_audio_thread >= 0 && s_mix_thread < 0) {
        /* No mixer thread: mix here as before (the caller holds the
         * "interrupt" lock). */
        const u64 started = sceKernelGetProcessTimeWide();
        mix_ahead_locked(s_ring_target, VITA_RING_MAX_RENDER);
        atomic_fetch_add_explicit(&s_audio_mix_us_pending,
                                  (u32) (sceKernelGetProcessTimeWide() - started),
                                  memory_order_relaxed);
    } else if (s_audio_thread >= 0) {
        /* The mixer thread cannot run while the game holds the "interrupt"
         * lock.  If the ring is running low (a long critical section, or the
         * mixer starved of CPU), top it up here: the caller holds the lock,
         * so this is safe, and it keeps the output from running dry. */
        const u32 low = s_ring_target / 3u > 480u ? s_ring_target / 3u : 480u;
        if (ring_fill() < low) {
            const u64 started = sceKernelGetProcessTimeWide();
            ++s_stat_topups;
            mix_ahead_locked(low + VITA_AX_FRAME * 4u, VITA_RING_MAX_RENDER);
            atomic_fetch_add_explicit(&s_audio_mix_us_pending,
                                      (u32) (sceKernelGetProcessTimeWide() - started),
                                      memory_order_relaxed);
        }
    }
    if (s_audio_thread >= 0) {
        const u32 mixed = atomic_exchange_explicit(&s_audio_mix_us_pending, 0u,
                                                   memory_order_acq_rel);
        {
            extern void melee_vita_prof_add(int zone, u64 us);
            melee_vita_prof_add(10 /* audio_mix */, mixed);
        }
        audio_log_stats();
    } else if ((port = __atomic_load_n(&s_audio_port, __ATOMIC_ACQUIRE)) >= 0) {
        const u32 grain = s_grain;
        const u32 cur_reopen = __atomic_load_n(&s_reopen_req, __ATOMIC_ACQUIRE);
        if (cur_reopen != s_st_seen_reopen) {
            s_st_seen_reopen = cur_reopen;
            if (melee_vita_resume_epoch != NULL) s_st_seen_epoch = melee_vita_resume_epoch();
            port = reopen_audio_port("resume (single-thread)", 0);
            s_st_consec_errors = 0u;
        } else if (melee_vita_resume_epoch != NULL) {
            const uint32_t cur_epoch = melee_vita_resume_epoch();
            if (cur_epoch != s_st_seen_epoch) {
                s_st_seen_epoch = cur_epoch;
                if (sceAudioOutGetRestSample(port) < 0) {
                    port = reopen_audio_port("resume rest probe (single-thread)", 0);
                    s_st_consec_errors = 0u;
                }
            }
        }
        for (sample = 0; sample < grain; ++sample) {
            if (ax_frame_offset == VITA_AX_FRAME) {
                if (!render_audio_frame(ax_frame)) memset(ax_frame, 0, sizeof(ax_frame));
                ax_frame_offset = 0;
            }
            output[sample * 2u] = ax_frame[ax_frame_offset * 2u];
            output[sample * 2u + 1u] = ax_frame[ax_frame_offset * 2u + 1u];
            ++ax_frame_offset;
        }
        if (port >= 0) {
            const int rc = sceAudioOutOutput(port, output);
            if (rc < 0) {
                ++s_st_consec_errors;
                if (s_st_consec_errors >= 3u || sceAudioOutGetRestSample(port) < 0) {
                    melee_vita_log_info("[AUDIO] single-thread sceAudioOutOutput failed (rc=0x%08X, streak=%u); reopening",
                                        (unsigned) rc, s_st_consec_errors);
                    (void) reopen_audio_port("output error (single-thread)", 0);
                    s_st_consec_errors = 0u;
                }
            } else {
                s_st_consec_errors = 0u;
            }
        }
    } else {
        for (sample = 0; sample < VITA_AX_FALLBACK_FRAMES; ++sample)
            if (s_ax_callback != NULL) s_ax_callback();
    }
}

void melee_vita_audio_flush(void)
{
    SceUID sema;
    u64 start_us;
    u32 target;
    if (s_audio_thread < 0 || !__atomic_load_n(&s_audio_thread_running, __ATOMIC_ACQUIRE)) return;
    target = __atomic_add_fetch(&s_audio_flush_req, 1u, __ATOMIC_ACQ_REL);
    start_us = sceKernelGetProcessTimeWide();
    while ((s32) (__atomic_load_n(&s_audio_flush_ack, __ATOMIC_ACQUIRE) - target) < 0) {
        if (!__atomic_load_n(&s_audio_thread_running, __ATOMIC_ACQUIRE) ||
            (sceKernelGetProcessTimeWide() - start_us) >= 250000ull) {
            break;
        }
        sceKernelDelayThread(100u);
    }
    sema = __atomic_load_n(&s_mix_sema, __ATOMIC_ACQUIRE);
    if (sema >= 0) sceKernelSignalSema(sema, 1);
}

void melee_vita_audio_shutdown(void)
{
    AXQuit();
    free(s_aram);
    s_aram = NULL;
}

void AIInit(u8* stack) { (void) stack; }
void AISetDSPSampleRate(u32 rate) { (void) rate; }
void AISetStreamVolLeft(u8 volume) { (void) volume; }
void AISetStreamVolRight(u8 volume) { (void) volume; }

void AXFXSetHooks(void* (*alloc_hook)(size_t), void (*free_hook)(void*))
{ s_fx_alloc = alloc_hook; s_fx_free = free_hook; (void) s_fx_alloc; (void) s_fx_free; }

/* AXFX: reverb (Std and Hi) and delay run in the mixer's lock-free step under s_fx_lock (audio_fx.h); chorus is not selected by Melee and passes its bus through.
 * Init / Shutdown take s_fx_lock (and the interrupt lock) so a running frame never sees freed lines.  Lines come from the C heap, not the game's AXFX hooks: the
 * game's heap is the GameCube's few-hundred-KB block and these lines are sized for 32 kHz on our own terms. */
static void fx_refresh_bus_gate(const void* ctx)
{
    if (ctx == NULL) return;
    if (s_aux_a.ctx == ctx) {
        s_aux_a.quiet = 0;
        s_aux_a.hold = s_aux_a.cb != NULL ? fx_longest_path(s_aux_a.cb, s_aux_a.ctx) / (int) VITA_AX_FRAME + 1 : 0;
    }
    if (s_aux_b.ctx == ctx) {
        s_aux_b.quiet = 0;
        s_aux_b.hold = s_aux_b.cb != NULL ? fx_longest_path(s_aux_b.cb, s_aux_b.ctx) / (int) VITA_AX_FRAME + 1 : 0;
    }
}

static int reverb_install(const void* rev, float coloration, float mix, float time, float damping, float crosstalk, int refresh_gate)
{
    VfxReverb next;
    VfxReverb old;
    int installed = 0;
    if (rev == NULL) return 0;
    memset(&old, 0, sizeof(old));
    /* Allocate delay lines outside AX_LOCKED / FX_LOCKED so heap ops never stall audio-mix. */
    if (!vfx_reverb_prepare(&next, rev, coloration, mix, time, damping, crosstalk))
        return 0;
    AX_LOCKED(FX_LOCKED({
        VfxReverb* r = vfx_find(rev, 1);
        if (r != NULL) {
            vfx_reverb_swap(r, &next, &old);
            installed = 1;
        }
        if (refresh_gate) fx_refresh_bus_gate(rev);
    }));
    if (installed) vfx_reverb_free(&old);
    else vfx_reverb_free(&next);
    return installed;
}

static void reverb_shutdown(const void* rev)
{
    VfxReverb old;
    int had = 0;
    if (rev == NULL) return;
    memset(&old, 0, sizeof(old));
    AX_LOCKED(FX_LOCKED({
        VfxReverb* r = vfx_find(rev, 0);
        if (r != NULL) {
            vfx_reverb_detach(r, &old);
            had = 1;
        }
    }));
    if (had) vfx_reverb_free(&old);
}

int AXFXReverbStdInit(struct AXFX_REVERBSTD* rev)
{
    if (rev == NULL) return 0;
    return reverb_install(rev, rev->coloration, rev->mix, rev->time, rev->damping, 0.0f, 0);
}
int AXFXReverbStdShutdown(struct AXFX_REVERBSTD* rev)
{
    reverb_shutdown(rev);
    return 1;
}
int AXFXReverbStdSettings(struct AXFX_REVERBSTD* rev)
{
    if (rev == NULL) return 0;
    return reverb_install(rev, rev->coloration, rev->mix, rev->time, rev->damping, 0.0f, 1);
}
void AXFXReverbStdCallback(struct AXFX_BUFFERUPDATE* update, struct AXFX_REVERBSTD* rev)
{
    VfxReverb* r;
    if (update == NULL || rev == NULL) return;
    r = vfx_find(rev, 0);       /* runs with s_fx_lock held (the mixer's effect step, or the game's top-up) */
    if (r != NULL && !rev->tempDisableFX) vfx_reverb_run(r, update->left, update->right);
}

int AXFXReverbHiInit(struct AXFX_REVERBHI* rev)
{
    if (rev == NULL) return 0;
    return reverb_install(rev, rev->coloration, rev->mix, rev->time, rev->damping, rev->crosstalk, 0);
}
int AXFXReverbHiShutdown(struct AXFX_REVERBHI* rev)
{
    reverb_shutdown(rev);
    return 1;
}
int AXFXReverbHiSettings(struct AXFX_REVERBHI* rev)
{
    if (rev == NULL) return 0;
    return reverb_install(rev, rev->coloration, rev->mix, rev->time, rev->damping, rev->crosstalk, 1);
}
void AXFXReverbHiCallback(struct AXFX_BUFFERUPDATE* update, struct AXFX_REVERBHI* rev)
{
    VfxReverb* r;
    if (update == NULL || rev == NULL) return;
    r = vfx_find(rev, 0);
    if (r != NULL && !rev->tempDisableFX) vfx_reverb_run(r, update->left, update->right);
}

int AXFXDelayInit(struct AXFX_DELAY* d)
{
    VfxDelayBufs next;
    if (d == NULL) return 0;
    if (!vfx_delay_prepare(d, &next)) {
        VfxDelayBufs empty;
        memset(&empty, 0, sizeof(empty));
        AX_LOCKED(FX_LOCKED(vfx_delay_install(d, &empty, NULL)));
        return 0;
    }
    AX_LOCKED(FX_LOCKED(vfx_delay_install(d, &next, NULL)));
    return 1;
}
int AXFXDelayShutdown(struct AXFX_DELAY* d)
{
    VfxDelayBufs old;
    if (d == NULL) return 1;
    memset(&old, 0, sizeof(old));
    AX_LOCKED(FX_LOCKED(vfx_delay_detach(d, &old)));
    vfx_delay_free_bufs(&old);
    return 1;
}
int AXFXDelaySettings(struct AXFX_DELAY* d)
{
    VfxDelayBufs next;
    VfxDelayBufs old;
    int ok;
    if (d == NULL) return 0;
    memset(&old, 0, sizeof(old));
    ok = vfx_delay_prepare(d, &next);
    if (!ok) memset(&next, 0, sizeof(next));
    AX_LOCKED(FX_LOCKED({
        vfx_delay_install(d, &next, &old);
        fx_refresh_bus_gate(d);
    }));
    vfx_delay_free_bufs(&old);
    return ok;
}
void AXFXDelayCallback(struct AXFX_BUFFERUPDATE* update, struct AXFX_DELAY* d)
{
    if (update == NULL || d == NULL) return;
    vfx_delay_run(d, update->left, update->right);
}

int AXFXChorusInit(struct AXFX_CHORUS* c) { (void) c; return 1; }
int AXFXChorusShutdown(struct AXFX_CHORUS* c) { (void) c; return 1; }
int AXFXChorusSettings(struct AXFX_CHORUS* c) { (void) c; return 1; }
void AXFXChorusCallback(struct AXFX_BUFFERUPDATE* update, struct AXFX_CHORUS* c) { (void) update; (void) c; }
