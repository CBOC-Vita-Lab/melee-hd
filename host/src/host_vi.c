/* melee_host32: VI layer + frame boundary + per-frame timing log.
 *
 * Melee waits in HSD_VIWaitXFBFlush -> VIWaitForRetrace once per frame, so VIWaitForRetrace is the
 * frame boundary (as in src/pc/vi.c). Here the boundary has no window: it advances the virtual
 * clock, delivers GX draw-done and DVD/ARQ completions, pumps the audio mixer into the null sink,
 * runs the OSAlarms (the pad poll alarm among them) and calls the retrace callbacks.
 *
 * Timing: the "tick" time of frame N is the wall time between the end of boundary N-1 and the
 * start of boundary N, i.e. everything the game does for one frame (game logic, GX calls into the
 * stub/glue, audio mixing excluded - that is timed separately). MELEE_HOST_TIMING=<file> writes one
 * CSV row per frame; a summary (mean, p50, p95, p99, max) is printed at exit.
 */
#define _GNU_SOURCE
#include <dolphin/os.h>
#include <dolphin/pad.h>
#include <dolphin/vi.h>

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "host.h"
#include "pc/pc.h"
#include "SDL3/SDL.h"

bool pc_exit_requested;
SDL_AudioStream* g_host_audio_stream;

void pc_os_run_alarms(void);

static u32 s_retrace_count;
static VIRetraceCallback s_pre_cb, s_post_cb;
static void *s_next_fb, *s_current_fb;
static BOOL s_black;

static u64 now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec;
}
u64 pc_monotonic_ns(void) { return now_ns(); }
u64 pc_sim_period_ns(void) { return 1000000000ull / 60; }
u32 host_frame_count(void) { return s_retrace_count; }

void host_log(const char* fmt, ...) {
    va_list a;
    va_start(a, fmt);
    fputs("[host] ", stderr);
    vfprintf(stderr, fmt, a);
    fputc('\n', stderr);
    va_end(a);
}
void pc_log_line(const char* fmt, ...) {
    va_list a;
    va_start(a, fmt);
    vfprintf(stderr, fmt, a);
    fputc('\n', stderr);
    va_end(a);
}

/* ---- completions ---- */
void host_deliver(void) {
    host_dvd_deliver();
    host_arq_deliver();
}

/* ---- audio null sink: pull 1/60 s of 32 kHz stereo per frame (3.33 AX frames, carried over) ---- */
static unsigned long long s_audio_ns, s_audio_calls;
void host_audio_pump(void) {
    SDL_AudioStream* s = g_host_audio_stream;
    if (!s || !s->cb) return;
    static int carry; /* samples, in 1/60 s remainders (32000 / 60 = 533.33) */
    carry += 32000;
    int samples = carry / 60;
    carry -= samples * 60;
    int bytes = samples * 2 * (int)sizeof(float);
    u64 t0 = now_ns();
    s->cb(s->userdata, s, bytes, bytes);
    s_audio_ns += now_ns() - t0;
    s_audio_calls++;
}

/* ---- timing log ---- */
#define MAXF 200000
static float* s_tick_ms;
static u32 s_ntick;
static FILE* s_csv;
static u64 s_prev_end_ns;
static u32 s_exit_after = (u32)-1;
static int s_inited;
static int s_pace;
static u64 s_pace_next;

static void summary(void);

static void boundary_init(void) {
    s_inited = 1;
    s_tick_ms = (float*)calloc(MAXF, sizeof(float));
    const char* t = getenv("MELEE_HOST_TIMING");
    if (t && t[0]) {
        s_csv = fopen(t, "w");
        if (s_csv) fprintf(s_csv, "frame,tick_ms,gx_calls,draw_calls,disc_kb%s\n", host_gx_csv_columns());
        else fprintf(stderr, "host: cannot write MELEE_HOST_TIMING=%s\n", t);
    }
    const char* e = getenv("MELEE_EXIT_AFTER_FRAMES");
    if (e) s_exit_after = (u32)strtoul(e, NULL, 0);
    s_pace = getenv("MELEE_HOST_PACE") && getenv("MELEE_HOST_PACE")[0] == '1';
    atexit(summary);
}

static int cmpf(const void* a, const void* b) {
    float x = *(const float*)a, y = *(const float*)b;
    return x < y ? -1 : x > y;
}

unsigned long long host_disc_bytes_read(void);
unsigned long long host_gx_total_calls(void);

static void summary(void) {
    static int done;
    if (done || !s_inited) return;
    done = 1;
    host_gx_stats_dump();
    if (s_csv) fclose(s_csv);
    if (s_ntick < 2) {
        host_log("timing: %u frames (no summary)", s_ntick);
        return;
    }
    u32 skip = s_ntick > 120 ? 60 : 0; /* drop the first 60 frames (boot) when there are plenty */
    u32 n = s_ntick - skip;
    float* v = (float*)malloc(n * sizeof(float));
    memcpy(v, s_tick_ms + skip, n * sizeof(float));
    qsort(v, n, sizeof(float), cmpf);
    double sum = 0;
    for (u32 i = 0; i < n; i++) sum += v[i];
    host_log("timing: %u frames (first %u skipped): tick mean %.3f ms  p50 %.3f  p95 %.3f  p99 %.3f  max %.3f ms",
             s_ntick, skip, sum / n, v[n / 2], v[(u32)(n * 0.95)], v[(u32)(n * 0.99)], v[n - 1]);
    host_log("audio: %llu pumps, %.3f ms mean per frame; disc read %llu KB; gx calls %llu",
             s_audio_calls, s_audio_calls ? s_audio_ns / 1e6 / s_audio_calls : 0.0,
             host_disc_bytes_read() / 1024, host_gx_total_calls());
    free(v);
}

unsigned long long host_mem1_hash(void);
void host_state_tick(unsigned frame);
static u32 s_memhash_every;

__attribute__((weak)) void host_gx_prepare_exit(void);   // (the SDK GX host: stops the renderer's threads)
static void leave(void) {
    if (host_gx_prepare_exit) host_gx_prepare_exit();
    exit(0);
}

/* the boot timeline lives in host_main.c; the test programs that link only this file get a no-op */
__attribute__((weak)) void host_boot_mark(const char* name) { (void)name; }

void pc_frame_boundary(void) {
    if (!s_inited) boundary_init();
    if (!s_memhash_every) {
        const char* mh = getenv("MELEE_HOST_MEMHASH");
        s_memhash_every = mh ? (u32)strtoul(mh, NULL, 0) : (u32)-1;
    }
    if (s_memhash_every != (u32)-1 && s_retrace_count % s_memhash_every == 0)
        host_log("memhash f%u %016llx", s_retrace_count, host_mem1_hash());
    u64 t_in = now_ns();
    if (s_prev_end_ns && s_retrace_count < MAXF) {
        float tick = (float)((t_in - s_prev_end_ns) / 1e6);
        s_tick_ms[s_ntick++] = tick;
        if (s_csv) {
            static unsigned long long last_calls;
            unsigned long long c = host_gx_total_calls();
            char extra[128];
            extra[0] = 0;
            host_gx_csv_row(extra, sizeof extra);
            fprintf(s_csv, "%u,%.4f,%llu,%llu,%llu%s\n", s_retrace_count, tick,
                    c - last_calls, host_gx_draw_calls(), host_disc_bytes_read() / 1024, extra);
            last_calls = c;
        }
    }
    host_gx_stats_frame();
    host_state_tick(s_retrace_count);

    if (s_exit_after != (u32)-1 && s_retrace_count >= s_exit_after) {
        host_log("MELEE_EXIT_AFTER_FRAMES: reached frame %u, exiting", s_retrace_count);
        leave();
    }
    if (pc_exit_requested) leave();

    s_retrace_count++;
    host_gx_frame_boundary(s_retrace_count);
    if (s_retrace_count == 1 || s_retrace_count == 2 || s_retrace_count == 60 || s_retrace_count == 300 || s_retrace_count == 600) {
        char what[48];
        snprintf(what, sizeof what, "picture %u presented (%llu KB read from the disc)", s_retrace_count, host_disc_bytes_read() / 1024);
        host_boot_mark(what);
    }
    if (host_clock_is_virtual()) host_clock_set_min((s64)s_retrace_count * (OS_TIMER_CLOCK / 60));
    host_gx_deliver_drawdone();
    host_audio_pump();
    host_deliver();
    pc_os_run_alarms();
    if (s_pre_cb) s_pre_cb(s_retrace_count);
    s_current_fb = s_next_fb;
    if (s_post_cb) s_post_cb(s_retrace_count);

    if (s_pace) {
        u64 now = now_ns();
        if (!s_pace_next) s_pace_next = now;
        s_pace_next += pc_sim_period_ns();
        if (s_pace_next > now) {
            struct timespec ts = {(time_t)((s_pace_next - now) / 1000000000ull), (long)((s_pace_next - now) % 1000000000ull)};
            nanosleep(&ts, NULL);
        } else if (now - s_pace_next > 100000000ull) {
            s_pace_next = now;
        }
    }
    s_prev_end_ns = now_ns();
}

void host_wait_alarm_hook(void) {
    /* The game spins in lb_80019894/lb_800195D0 until the 60 Hz pad alarm has queued a sample. */
    if (host_clock_is_virtual()) {
        host_clock_advance(OS_TIMER_CLOCK / 1000); /* 1 ms of virtual time per spin */
    } else {
        struct timespec ts = {0, 200000};
        nanosleep(&ts, NULL);
    }
    host_deliver();
    pc_os_run_alarms();
}

void VIInit(void) {}
void VIConfigure(const GXRenderModeObj* rm) { (void)rm; }
void VIConfigurePan(u16 a, u16 b, u16 c, u16 d) { (void)a; (void)b; (void)c; (void)d; }
void VIFlush(void) {}
extern void hdnet_chat_frame(void) __attribute__((weak));   /* the online quick chat (platforms/vita-hd/net/hdnet_game.c), once per frame */
void VIWaitForRetrace(void) { pc_frame_boundary(); if (hdnet_chat_frame != NULL) hdnet_chat_frame(); }
u32 VIGetRetraceCount(void) { return s_retrace_count; }
u32 VIGetNextField(void) { return s_retrace_count & 1; }
u32 VIGetDTVStatus(void) { return 0; }
u32 VIGetTvFormat(void) { return 0; /* VI_NTSC */ }
void* VIGetCurrentFrameBuffer(void) { return s_current_fb; }
void* VIGetNextFrameBuffer(void) { return s_next_fb; }
void VISetNextFrameBuffer(void* fb) { s_next_fb = fb; }
void VISetBlack(BOOL b) { s_black = b; }
VIRetraceCallback VISetPreRetraceCallback(VIRetraceCallback cb) { VIRetraceCallback o = s_pre_cb; s_pre_cb = cb; return o; }
VIRetraceCallback VISetPostRetraceCallback(VIRetraceCallback cb) { VIRetraceCallback o = s_post_cb; s_post_cb = cb; return o; }
u16 VIPadFrameBufferWidth(u16 w) { return (u16)((w + 15) & ~15); }
