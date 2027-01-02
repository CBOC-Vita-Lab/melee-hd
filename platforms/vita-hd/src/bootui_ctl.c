/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Controller of the boot / loading / error screens: see bootui_ctl.h. */
#include "bootui_ctl.h"

#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define BOOTUI_STALL_AFTER_GL_S 4.0   /* stall_after_s once vitaGL has presented progress pictures of its own */

enum { ST_OFF = 0, ST_BOOT, ST_FADEOUT, ST_WATCH, ST_STALL, ST_STALL_OUT, ST_ERROR };

static const BootUiOps* g_ops;
static BootUiConfig g_cfg;
static uint32_t* g_px;
static BootUiProgress g_prog;
static atomic_int g_state;                 /* ST_* ; written by the tick thread (and bootui_ctl_error / init) */
static atomic_int g_owned;                 /* the display is ours: game pictures are dropped */
static atomic_int g_req_stage;
static atomic_uint g_req_frac_bits;        /* float, bit pattern */
static atomic_int g_req_frac_set;
static atomic_uint g_shaders;
static atomic_int g_ready_req;
static atomic_int g_in_match;
static atomic_int g_gl_presenting;         /* 1 once vitaGL owns the display queue: shader progress runs on GL render thread */
static atomic_uint_fast64_t g_last_pic_us;
static atomic_int g_pic_after_stall;
static atomic_uint g_frames;
static atomic_int g_err_pending;           /* set by bootui_ctl_error, consumed on tick thread so fadeout never overwrites an error */
static atomic_int g_shutdown;
static atomic_int g_shaders_expected, g_no_pack;
static char g_step_text[48];               /* under g_lock */
static uint64_t g_step_us;                 /* when it was set (under g_lock): a step text older than a couple of seconds is not about this wait */
static atomic_flag g_lock = ATOMIC_FLAG_INIT;

/* error request */
static int g_err, g_err_continue, g_err_result = -1;
static double g_err_timeout_s;
static char g_err_detail[160];
static int g_err_internal;                 /* the error screen came from the tick thread (the stuck screen): nobody waits for its result */

/* tick-thread state */
static double g_boot_s, g_state_s, g_last_tick_s, g_last_power_s, g_files_s = -1.0, g_stall_s;
static unsigned g_shaders_at_stall;
static int g_state_before = ST_OFF;
static int g_full_valid, g_last_fade = -1, g_last_mode = -1;
/* progress watch (tick thread only): the last moment anything moved - a step began, a shader was compiled, a file was read, a picture was drawn */
static double g_act_s, g_last_compile_s;
static int g_seen_stage = -1, g_seen_cache_done = -1, g_slow_logged, g_seen_frac;
static unsigned g_seen_shaders;

#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#endif

extern uint32_t melee_vita_resume_epoch(void) __attribute__((weak));
static uint32_t g_seen_resume_epoch;

static void lock(void)
{
    while (atomic_flag_test_and_set_explicit(&g_lock, memory_order_acquire)) {
#ifdef __vita__
        sceKernelDelayThread(100u);
#endif
    }
}
static void unlock(void) { atomic_flag_clear_explicit(&g_lock, memory_order_release); }

static void logf_(const char* fmt, double a, double b)
{
    char line[200];
    if (!g_ops || !g_ops->log) return;
    snprintf(line, sizeof line, fmt, a, b);
    g_ops->log(line);
}

void bootui_ctl_defaults(BootUiConfig* c)
{
    c->hint_after_s = 90.0;
    c->stall_after_s = 1.0;
    c->min_show_s = 0.6;
    c->cache_wait_s = 10.0;
    c->shaders_expected = 120;
    c->compile_awake = 1;
    c->stalls = 1;
    c->slow_note_s = 45.0;
    c->stuck_after_s = 240.0;
    c->stuck_answer_s = 600.0;
}

static uint64_t now_us(void) { return (uint64_t) (g_ops->now_s() * 1e6); }

void bootui_ctl_init(const BootUiOps* ops, const BootUiConfig* cfg)
{
    g_ops = ops;
    g_cfg = *cfg;
    if (!g_px) g_px = (uint32_t*) malloc((size_t) BOOTUI_W * BOOTUI_H * 4u);
    g_boot_s = ops->now_s();
    bootui_progress_init(&g_prog, g_boot_s);
    g_last_tick_s = g_state_s = g_boot_s;
    g_last_power_s = -10.0;
    g_files_s = -1.0;
    g_state_before = ST_OFF;
    atomic_store(&g_req_stage, 0);
    atomic_store(&g_req_frac_set, 0);
    atomic_store(&g_shaders, 0);
    atomic_store(&g_ready_req, 0);
    atomic_store(&g_in_match, 0);
    atomic_store(&g_gl_presenting, 0);
    atomic_store(&g_pic_after_stall, 0);
    atomic_store(&g_err_pending, 0);
    atomic_store(&g_shutdown, 0);
    atomic_store(&g_shaders_expected, cfg->shaders_expected);
    atomic_store(&g_no_pack, 0);
    g_step_text[0] = 0;
    g_err_internal = 0;
    g_full_valid = 0;
    g_last_fade = -1;
    g_last_mode = -1;
    g_act_s = g_last_compile_s = g_boot_s;
    g_seen_stage = -1; g_seen_cache_done = -1; g_slow_logged = 0; g_seen_frac = 0; g_seen_shaders = 0;
    g_seen_resume_epoch = melee_vita_resume_epoch ? melee_vita_resume_epoch() : 0u;
    atomic_store(&g_last_pic_us, now_us());
    atomic_store(&g_owned, 1);
    atomic_store(&g_state, g_px ? ST_BOOT : ST_OFF);
    if (!g_px) atomic_store(&g_owned, 0);
}

void bootui_ctl_stage(int stage)
{
    int cur = atomic_load(&g_req_stage);
    while (stage > cur && !atomic_compare_exchange_weak(&g_req_stage, &cur, stage)) { }
}

void bootui_ctl_fraction(float f)
{
    unsigned bits;
    memcpy(&bits, &f, sizeof bits);
    atomic_store(&g_req_frac_bits, bits);
    atomic_store(&g_req_frac_set, 1);
}

void bootui_ctl_shader_compiled(unsigned total) { atomic_store(&g_shaders, total); }
void bootui_ctl_shaders_expected(int n) { if (n > 0) atomic_store(&g_shaders_expected, n); }
void bootui_ctl_no_pack(void) { atomic_store(&g_no_pack, 1); }
void bootui_ctl_step_text(const char* text)
{
    lock();
    snprintf(g_step_text, sizeof g_step_text, "%s", text ? text : "");
    g_step_us = g_ops ? now_us() : 0u;
    unlock();
}
void bootui_ctl_game_ready(void) { atomic_store(&g_ready_req, 1); }
void bootui_ctl_scene(int in_match) { atomic_store(&g_in_match, in_match); }
void bootui_ctl_set_gl_presenting(int on) { atomic_store(&g_gl_presenting, on ? 1 : 0); }
void bootui_ctl_note_progress_frame(void)
{
    if (g_ops && atomic_load(&g_state) != ST_OFF) atomic_store(&g_last_pic_us, now_us());
}
int bootui_ctl_owned(void) { return atomic_load(&g_owned); }
int bootui_ctl_active(void) { return atomic_load(&g_state) != ST_OFF; }
unsigned bootui_ctl_frames_shown(void) { return atomic_load(&g_frames); }

int bootui_ctl_present_filter(void)
{
    const int st = atomic_load(&g_state);
    if (st == ST_OFF) return 0;
    atomic_store(&g_last_pic_us, now_us());
    if (st == ST_STALL) atomic_store(&g_pic_after_stall, 1);   /* the game is drawing again: the loading screen fades out */
    return atomic_load(&g_owned);
}

int bootui_ctl_error(int err, const char* detail, int can_continue, double timeout_s)
{
    static atomic_int s_asking;   /* one question at a time: a second thread (disc reader, game thread) would take the first one's answer for its own */
    int r;
    if (!g_ops || !g_px || atomic_load(&g_shutdown)) return 0;
    while (atomic_exchange(&s_asking, 1)) {
        if (atomic_load(&g_shutdown)) return 0;
        g_ops->sleep_ms(20);
    }
    lock();
    g_err = err; g_err_continue = can_continue; g_err_result = -1; g_err_timeout_s = timeout_s; g_err_internal = 0;
    snprintf(g_err_detail, sizeof g_err_detail, "%s", detail ? detail : "");
    atomic_store(&g_owned, 1);
    atomic_store(&g_err_pending, 1);           /* tick thread transitions safely into ST_ERROR; fadeout cannot overwrite it */
    unlock();
    for (;;) {
        lock(); r = g_err_result; unlock();
        if (r >= 0) break;
        if (atomic_load(&g_shutdown)) { r = 0; break; }
        g_ops->sleep_ms(20);
    }
    atomic_store(&s_asking, 0);
    return r;
}

static int shown_picture(const BootUiModel* m)
{
    if (g_full_valid && m->mode == 0 && g_last_mode == 0 && m->fade == 0 && g_last_fade == 0) {
        bootui_compose_bar(g_px, m, NULL, NULL);
    } else {
        bootui_compose(g_px, m);
    }
    g_last_mode = m->mode;
    g_last_fade = m->fade;
    g_full_valid = (m->mode == 0 && m->fade == 0);
    g_ops->show(g_px);
    atomic_fetch_add(&g_frames, 1u);
    return 1;
}

#define BOOTUI_KEEP_AWAKE_MAX_S 300.0   /* 5 minutes: stop ticking if the same loading/stall screen hangs so OLED/battery can sleep */

static void keep_awake(double now, double elapsed_s)
{
    if (elapsed_s > BOOTUI_KEEP_AWAKE_MAX_S) return;
    if (g_cfg.compile_awake && g_ops->power_tick && now - g_last_power_s >= 1.0) { g_last_power_s = now; g_ops->power_tick(); }
}

static void fmt_clock(char* out, size_t cap, double sec)
{
    const unsigned t = sec < 0.0 ? 0u : (unsigned) sec;
    snprintf(out, cap, "%u:%02u", t / 60u, t % 60u);
}

/* the boot screen's words: the step in words (left of the bar), the detail under it, the slow-start hint */
static void model_for_boot(BootUiModel* m, double now, int stage_for_label)
{
    static char sub[96];
    const unsigned shaders = atomic_load(&g_shaders);
    const double idle = now - g_act_s;
    int done = 0, total = 0;
    memset(m, 0, sizeof *m);
    m->t = now - g_boot_s;
    m->progress = bootui_progress_value(&g_prog, now);
    m->label = bootui_stage_label(stage_for_label);
    if (g_prog.compiling) {
        m->label = bootui_stage_label(BUI_STAGE_SHADERS);
        snprintf(sub, sizeof sub, "%u shaders compiled so far", shaders);
        m->sub = sub;
    } else if (stage_for_label == BUI_STAGE_FILES && g_ops->cache_counts) {
        g_ops->cache_counts(&done, &total);
        if (total > 0) { snprintf(sub, sizeof sub, "%d of %d files", done, total); m->sub = sub; }
    }
    if (g_cfg.slow_note_s > 0.0 && idle >= g_cfg.slow_note_s) {   /* nothing moved for a while: say so, with the time, so that a long wait does not look like a freeze */
        char c1[16], c2[16];
        fmt_clock(c1, sizeof c1, idle);
        fmt_clock(c2, sizeof c2, now - g_boot_s);
        snprintf(sub, sizeof sub, "Waiting... %s without progress (%s since start)", c1, c2);
        m->sub = sub;
        m->hint = 1;
        m->hint_text = "This is taking longer than usual. The details are in ux0:data/melee-hd/melee-hd.log.";
    }
    if (!m->hint && atomic_load(&g_no_pack) && stage_for_label >= BUI_STAGE_PACK) {   /* said at once: this start has no shader pack, it will take a few minutes */
        m->hint = 1;
        m->hint_text = "No shader pack for this version: the first start compiles shaders (a few minutes). Later starts are quick.";
    }
    if ((now - g_boot_s) >= g_cfg.hint_after_s && g_prog.compiling) { m->hint = 1; m->hint_text = NULL; }   /* the slow-start hint is about shader compiling */
}

static void raise_stuck(double now, double idle, const char* where)
{
    char d[160];
    snprintf(d, sizeof d, "no progress for %.0f s at: %s", idle, where);
    logf_("[bootui] STUCK: no progress for %.0f s: showing the \"not getting anywhere\" screen (%.0f)", idle, now - g_boot_s);
    lock();
    g_err = BUI_ERR_STUCK; g_err_continue = 1; g_err_result = -1; g_err_timeout_s = g_cfg.stuck_answer_s > 0.0 ? g_cfg.stuck_answer_s : 600.0; g_err_internal = 1;
    snprintf(g_err_detail, sizeof g_err_detail, "%s", d);
    unlock();
    atomic_store(&g_err_pending, 1);
    g_act_s = now;        /* if the player keeps waiting, the clock starts again */
}

void bootui_ctl_tick(void)
{
    BootUiModel m;
    const double now = g_ops->now_s();
    int st;
    const double gap = now - g_last_tick_s;
    g_last_tick_s = now;
    if (atomic_load(&g_shutdown)) return;
    if (atomic_exchange(&g_err_pending, 0)) {
        const int prev = atomic_load(&g_state);
        if (prev != ST_ERROR) g_state_before = prev;
        atomic_store(&g_owned, 1);
        atomic_store(&g_state, ST_ERROR);
        g_state_s = -1.0;
    }
    st = atomic_load(&g_state);
    if (st == ST_OFF) return;
    if (gap > 0.5) {
        /* This thread was not running (the app was in the background, or the console asleep): that time counts neither towards "no progress"
         * nor towards an error screen's answer timeout, whose default can be Exit. */
        g_act_s = g_act_s + gap < now ? g_act_s + gap : now;
        if (st == ST_ERROR && g_state_s >= 0.0) g_state_s = g_state_s + gap < now ? g_state_s + gap : now;
    }
    if (melee_vita_resume_epoch) {
        const uint32_t ep = melee_vita_resume_epoch();
        if (ep != g_seen_resume_epoch) {
            g_seen_resume_epoch = ep;
            atomic_store(&g_last_pic_us, now_us());
            g_act_s = now;
            if (st == ST_WATCH) return;
        }
    }

    if (st == ST_BOOT || st == ST_FADEOUT) {
        int stage = atomic_load(&g_req_stage);
        unsigned shaders = atomic_load(&g_shaders);
        if (stage > g_prog.stage) bootui_progress_stage(&g_prog, now, stage);
        if (g_prog.stage != g_seen_stage) {   /* the boot timeline: when each step began (also in the console log) */
            char line[160];
            g_seen_stage = g_prog.stage;
            g_act_s = now; g_slow_logged = 0;
            snprintf(line, sizeof line, "[boot-t] +%.0f ms: step %d begins: %s (bar %.0f%%)", (now - g_boot_s) * 1000.0, g_prog.stage, bootui_stage_label(g_prog.stage), g_prog.shown * 100.0);
            if (g_ops->log) g_ops->log(line);
        }
        if (shaders != g_seen_shaders) {   /* a shader was compiled just now: the compile overlay (re)starts */
            g_seen_shaders = shaders; g_act_s = now; g_last_compile_s = now; g_slow_logged = 0;
            if (!g_prog.compiling && !g_prog.finished) bootui_progress_compiling(&g_prog, now);
        }
        if (g_prog.compiling) {
            const unsigned expect = (unsigned) atomic_load(&g_shaders_expected);
            bootui_progress_fraction(&g_prog, now, (float) shaders / (float) (shaders + expect / 2u + 1u) * 1.2f);   /* an estimate: never reaches 1 */
            if (now - g_last_compile_s > 4.0) { bootui_progress_compile_done(&g_prog, now); logf_("[bootui] shader compiling paused at +%.0f ms (%.0f shaders)", (now - g_boot_s) * 1000.0, (double) shaders); }
        }
        if (g_ops->cache_counts) {
            int d = 0, t = 0;
            g_ops->cache_counts(&d, &t);
            if (d != g_seen_cache_done) { g_seen_cache_done = d; g_act_s = now; g_slow_logged = 0; }
        }
        if (atomic_exchange(&g_req_frac_set, 0)) {
            unsigned bits = atomic_load(&g_req_frac_bits);
            float f;
            memcpy(&f, &bits, sizeof f);
            bootui_progress_fraction(&g_prog, now, f);
            g_act_s = now; g_slow_logged = 0;
        }
        if (st == ST_BOOT && !g_slow_logged && g_cfg.slow_note_s > 0.0 && now - g_act_s >= g_cfg.slow_note_s) {
            char line[160];
            g_slow_logged = 1;
            snprintf(line, sizeof line, "[bootui] no progress for %.0f s at step %d (%s), shaders compiled %u", now - g_act_s, g_prog.stage, bootui_stage_label(g_prog.stage), shaders);
            if (g_ops->log) g_ops->log(line);
        }
        if (st == ST_BOOT && g_cfg.stuck_after_s > 0.0 && now - g_act_s >= g_cfg.stuck_after_s && !atomic_load(&g_err_pending))
            raise_stuck(now, now - g_act_s, bootui_stage_label(g_prog.stage));
        if (st == ST_BOOT && atomic_load(&g_ready_req)) {
            float cf = g_ops->cache_fraction ? g_ops->cache_fraction() : -1.f;
            if (g_prog.stage < BUI_STAGE_FILES) { bootui_progress_stage(&g_prog, now, BUI_STAGE_FILES); g_files_s = now; }
            if (cf >= 0.f) bootui_progress_fraction(&g_prog, now, cf);
            if (cf < 0.f || now - g_files_s >= g_cfg.cache_wait_s) {
                bootui_progress_finish(&g_prog, now);
                atomic_store(&g_state, ST_FADEOUT);
                g_state_s = now;
                logf_("[bootui] boot screen: the game is ready, fading out at +%.0f ms (cache waited %.1f s)", (now - g_boot_s) * 1000.0, g_files_s >= 0 ? now - g_files_s : 0.0);
            }
        }
        keep_awake(now, now - g_boot_s);
        model_for_boot(&m, now, g_prog.stage);
        if (atomic_load(&g_state) == ST_FADEOUT) {
            const double since = now - g_state_s;
            const double hold = 0.0, fade = 0.10;
            if (since > hold) m.fade = (int) (255.0 * (since - hold) / fade);
            if (m.fade >= 255) {
                int expected = ST_FADEOUT, done = 0;
                m.fade = 255;
                shown_picture(&m);                           /* the last picture: black; the game's pictures follow */
                lock();
                if (!atomic_load(&g_err_pending) &&
                    atomic_compare_exchange_strong(&g_state, &expected, g_cfg.stalls ? ST_WATCH : ST_OFF)) {
                    atomic_store(&g_owned, 0);
                    done = 1;
                }
                unlock();
                if (done) {
                    atomic_store(&g_last_pic_us, now_us());
                    logf_("[bootui] boot screen done at +%.0f ms", (now - g_boot_s) * 1000.0, 0.0);
                }
                return;
            }
        }
        if (g_prog.finished) { m.label = "Ready"; m.sub = NULL; m.hint = 0; }   /* also on the fading pictures */
        shown_picture(&m);
        return;
    }

    if (st == ST_WATCH) {
        const uint64_t now_u = now_us();
        const uint64_t last_u = atomic_load(&g_last_pic_us);
        const double age = now_u >= last_u ? (double) (now_u - last_u) / 1e6 : 0.0;
        if (gap > 0.5) { atomic_store(&g_last_pic_us, now_u); return; }   /* this thread was asleep (suspend / resume): not a stall */
        /* Once the render thread has drawn its own shader-progress pictures, wait longer: one long compile between two of them must not
         * bring this screen up over that one.  (A real stall still gets a loading screen for the rest of the session.) */
        const double limit = atomic_load(&g_gl_presenting) && g_cfg.stall_after_s < BOOTUI_STALL_AFTER_GL_S ? BOOTUI_STALL_AFTER_GL_S : g_cfg.stall_after_s;
        if (age >= limit && !atomic_load(&g_in_match)) {
            atomic_store(&g_pic_after_stall, 0);
            g_shaders_at_stall = atomic_load(&g_shaders);
            g_act_s = now; g_seen_shaders = g_shaders_at_stall;
            g_state_s = g_stall_s = now;
            atomic_store(&g_owned, 1);
            atomic_store(&g_state, ST_STALL);
            logf_("[bootui] stall screen: no picture for %.1f s (no match running)", age, 0.0);
        }
        return;
    }

    if (st == ST_STALL || st == ST_STALL_OUT) {
        const double since = now - g_state_s;
        memset(&m, 0, sizeof m);
        m.t = since;
        m.progress = -1.f;
        {
            static char sub[96];
            char step[48];
            const unsigned sh = atomic_load(&g_shaders);
            if (sh != g_seen_shaders) { g_seen_shaders = sh; g_act_s = now; }
            lock();
            {
                const uint64_t step_now = now_us();
                snprintf(step, sizeof step, "%s",
                         (step_now >= g_step_us && (step_now - g_step_us) < 2500000u) ? g_step_text : "");
            }
            unlock();
            if (sh != g_shaders_at_stall) {
                const unsigned delta = sh >= g_shaders_at_stall ? (sh - g_shaders_at_stall) : sh;
                snprintf(sub, sizeof sub, delta == 1u ? "1 shader prepared" : "%u shaders prepared", delta);
                m.label = "Preparing graphics...";
                m.sub = sub;
            } else {
                static char lab[56];
                snprintf(lab, sizeof lab, "%s", step[0] ? step : "Loading...");
                m.label = lab;
                if (since >= 6.0) { char c[16]; fmt_clock(c, sizeof c, since); snprintf(sub, sizeof sub, "%s", c); m.sub = sub; }   /* a long wait shows how long */
            }
            if (st == ST_STALL && g_cfg.stuck_after_s > 0.0 && now - g_act_s >= g_cfg.stuck_after_s && !atomic_load(&g_err_pending))
                raise_stuck(now, now - g_act_s, "loading screen (the game shows no picture)");
        }
        keep_awake(now, now - g_stall_s);
        if (st == ST_STALL) {
            if (since < 0.12) m.fade = (int) (255.0 * (1.0 - since / 0.12));            /* fade in from the dark: no hard cut */
            if (atomic_load(&g_pic_after_stall) && since >= g_cfg.min_show_s) {
                int expected = ST_STALL;
                if (atomic_compare_exchange_strong(&g_state, &expected, ST_STALL_OUT)) g_state_s = now;
            }
        } else {
            m.fade = (int) (255.0 * since / 0.15);
            if (m.fade >= 255) {
                int expected = ST_STALL_OUT, done = 0;
                m.fade = 255;
                shown_picture(&m);
                lock();
                if (!atomic_load(&g_err_pending) &&
                    atomic_compare_exchange_strong(&g_state, &expected, ST_WATCH)) {
                    atomic_store(&g_owned, 0);
                    done = 1;
                }
                unlock();
                if (done) {
                    atomic_store(&g_last_pic_us, now_us());
                    logf_("[bootui] stall screen done after %.1f s", now - g_stall_s, 0.0);
                    bootui_ctl_step_text(NULL);
                }
                return;
            }
        }
        shown_picture(&m);
        return;
    }

    if (st == ST_ERROR) {
        int b;
        if (g_state_s < 0.0) { g_state_s = now; if (g_ops->set_fatal) g_ops->set_fatal(1); }
        memset(&m, 0, sizeof m);
        m.mode = 1;
        lock();
        m.err = g_err; m.can_continue = g_err_continue; m.detail = g_err_detail;
        unlock();
        m.t = now - g_state_s;
        if (now - g_state_s < 0.25) m.fade = (int) (255.0 * (1.0 - (now - g_state_s) / 0.25));
        shown_picture(&m);
        b = g_ops->buttons ? g_ops->buttons() : 0;
        int timed_out = 0;
        if (g_err_timeout_s > 0.0 && now - g_state_s > g_err_timeout_s) { b = g_err_continue ? 1 : 2; timed_out = 1; }   /* nobody there: the default answer */
        if (now - g_state_s > 0.5 && b) {
            const int cont = g_err_continue ? (b & 1) != 0 : 0;
            lock(); g_err_result = cont ? (timed_out ? BOOTUI_CONTINUE_TIMED_OUT : 1) : 0; unlock();
            if (g_ops->set_fatal) g_ops->set_fatal(0);
            if (g_err_internal) {      /* the stuck screen: nobody is waiting for the answer */
                g_err_internal = 0;
                g_act_s = now;
                if (!cont && g_ops->abort_boot) g_ops->abort_boot("start-up made no progress; the player chose Exit");
            }
            /* a continue returns to the loading screen: the boot goes on where it was */
            if (cont) {
                atomic_store(&g_state, g_state_before == ST_OFF ? ST_WATCH : g_state_before);
                if (g_state_before != ST_BOOT && g_state_before != ST_FADEOUT &&
                    g_state_before != ST_STALL && g_state_before != ST_STALL_OUT) {
                    atomic_store(&g_owned, 0);
                    atomic_store(&g_last_pic_us, now_us());
                } else {
                    g_state_s = now;
                }
            }
        }
    }
}

void bootui_ctl_shutdown(void)
{
    atomic_store(&g_shutdown, 1);
    atomic_store(&g_err_pending, 0);
    atomic_store(&g_state, ST_OFF);
    atomic_store(&g_owned, 0);
    atomic_store(&g_gl_presenting, 0);
    g_full_valid = 0;
    g_last_fade = -1;
    g_last_mode = -1;
}
