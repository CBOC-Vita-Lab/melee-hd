/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Core 3 parallel fighter animation & matrix evaluation worker. */
#include "core3_anim.h"
#include "vita_options.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __vita__
#include "vita_cores.h"
#include "vita_fpu.h"
#include "vita_log.h"
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#else
#include <pthread.h>
#include <time.h>
#endif

/* Game-side replay hooks (jobj.c, aobj.c, mtx.c). */
extern void HSD_JObjReplayDeferredEvent(uint8_t kind, void* jobj, uint32_t type, int32_t iv, float fv);
extern void HSD_AObjInvokeCallBacksNow(void);
extern void HSD_VecFree(void* arg0);

/* Worker stack. The worker runs fighter animation (ftAnim_8006E9B4 -> AObj/FObj interpolation, JObj updates),
 * HSD_JObjSetupMatrixTree (recursive over the bone tree), hitbox positions (ftColl_8007AE80) and cloth/hair dynamics
 * (ftCo_8009E0A8 -> lb_00F9.c), with the decomp's PAD_STACK frames; it was created with 32 KiB. Galaxy keeps >= 128 KiB
 * for its workers; 256 KiB leaves headroom for the deepest tree recursion (60+ bones) at a cost of 224 KiB of RAM. */
#define CORE3_WORKER_STACK (256 * 1024)
/* Inline queue sizes. Host hash matrix (tools/simhash, 36 stage x fighter-group combos incl. ICs, Kirby, Peach, Mewtwo, items,
 * 2400-3000 frames each, 1v1 and 4P): at most 1 deferred event and 39 vec frees per fighter per batch. 128/128 keep a margin and save
 * ~0.3 MiB against the old 1024/1024; anything beyond spills to heap chunks (never dropped). */
#define CORE3_ANIM_MAX_EVENTS 128
#define CORE3_ANIM_MAX_VEC_FREE 128

typedef struct Core3AnimEvent {
    uint8_t kind;
    uint32_t type;
    void* jobj;
    int32_t iv;
    float fv;
} Core3AnimEvent;

/* Queue growth: the inline arrays hold every event a fighter has ever produced in one batch (host matrix high-water: see
 * core3_anim_get_stats / [CORE3_ANIM] stats). Past them, events spill into heap chunks owned by the fighter's context, so
 * nothing is ever dropped and the replay order is unchanged (inline array first, then the chunks in order). The heap is
 * newlib malloc, which the game's other threads (vgx front/back end, audio) already share, i.e. it is locked.
 * Only an allocation failure drops an event; that is counted (g_core3_anim_overflows) and logged once. */
#define CORE3_SPILL_EVENTS 256
#define CORE3_SPILL_VEC_FREE 256

typedef struct Core3EventSpill {
    struct Core3EventSpill* next;
    uint32_t n;
    Core3AnimEvent ev[CORE3_SPILL_EVENTS];
} Core3EventSpill;

typedef struct Core3VecFreeSpill {
    struct Core3VecFreeSpill* next;
    uint32_t n;
    void* vec[CORE3_SPILL_VEC_FREE];
} Core3VecFreeSpill;

typedef struct Core3FighterCtx {
    int32_t aobj_no_anim;
    int32_t aobj_anim;
    uint16_t n_events;
    uint16_t n_vec_free;
    uint16_t event_overflow;
    uint16_t vec_free_overflow;
    uint32_t n_spilled_events;
    uint32_t n_spilled_vec_free;
    Core3EventSpill* ev_spill_head;
    Core3EventSpill* ev_spill_tail;
    Core3VecFreeSpill* vf_spill_head;
    Core3VecFreeSpill* vf_spill_tail;
    Core3AnimEvent events[CORE3_ANIM_MAX_EVENTS];
    void* vec_free[CORE3_ANIM_MAX_VEC_FREE];
} Core3FighterCtx;

volatile int g_core3_anim_active = 0;
uint32_t g_core3_anim_overflows = 0;
static uint32_t s_stat_max_events = 0;
static uint32_t s_stat_max_vec_free = 0;
static uint32_t s_stat_spills = 0;
static uint32_t s_stat_batches = 0;

static int s_enabled = -1;
static int s_inline = 0;   /* MELEE_CORE3_ANIM=2 (Safe Start), or the worker could not start: the same steps in the same order, all on the game thread */
static int s_dyn_enabled = -1;
static int s_started = 0;
static int s_start_failed = 0;

static Core3FighterCtx s_ctxs[CORE3_ANIM_MAX_FIGHTERS];

/* Batch job descriptor shared between Core 0 and the worker across barriers. */
static void* const* s_job_items = NULL;
static int s_job_begin = 0;
static int s_job_end = 0;
static Core3AnimItemFn s_job_fn = NULL;
/* The plain job (core3_anim_async): set by the game thread before the wake, cleared by it after the join. */
static void (*s_async_fn)(void*) = NULL;
static void* s_async_arg = NULL;
static int s_async_out = 0;   /* game thread only */

#ifdef __vita__
static SceUID s_thread = -1;
static SceUID s_wake_sema = -1;
static SceUID s_done_sema = -1;
static volatile uintptr_t s_worker_token = 0;
static Core3FighterCtx* volatile s_main_ctx = NULL;
static Core3FighterCtx* volatile s_worker_ctx = NULL;

static inline uintptr_t core3_thread_token(void)
{
    uintptr_t token;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(token));
    return token;
}

static inline Core3FighterCtx* current_ctx(void)
{
    if (core3_thread_token() == s_worker_token) {
        return s_worker_ctx;
    }
    return s_main_ctx;
}

static inline void set_current_ctx(Core3FighterCtx* ctx, int is_worker)
{
    if (is_worker) {
        s_worker_ctx = ctx;
    } else {
        s_main_ctx = ctx;
    }
}

static int core3_anim_worker_main(SceSize args, void* argp)
{
    (void) args;
    (void) argp;

    /* Role SKIN: cores 1+2 by default, Core 3 when proven (core3_skin=1).
     * melee_cores_place_self also calls melee_fpu_thread_init(); call it
     * explicitly too so FPSCR FZ=1 + DN=1 is always guaranteed. */
    melee_cores_place_self(MELEE_ROLE_SKIN);
    melee_fpu_thread_init();
    s_worker_token = core3_thread_token();
    __atomic_thread_fence(__ATOMIC_RELEASE);
    sceKernelSignalSema(s_done_sema, 1);

    for (;;) {
        if (sceKernelWaitSema(s_wake_sema, 1, NULL) < 0) {
            break;
        }
        __atomic_thread_fence(__ATOMIC_ACQUIRE);
        if (s_async_fn != NULL) {
            s_async_fn(s_async_arg);
        } else {
            void* const* items = s_job_items;
            const int begin = s_job_begin;
            const int end = s_job_end;
            const Core3AnimItemFn fn = s_job_fn;
            int i;
            for (i = begin; i < end; i++) {
                set_current_ctx(&s_ctxs[i], 1);
                fn(items[i]);
            }
            set_current_ctx(NULL, 1);
        }
        __atomic_thread_fence(__ATOMIC_RELEASE);
        sceKernelSignalSema(s_done_sema, 1);
    }
    return sceKernelExitDeleteThread(0);
}

static void destroy_worker_semas(void)
{
    if (s_wake_sema >= 0) {
        sceKernelDeleteSema(s_wake_sema);
        s_wake_sema = -1;
    }
    if (s_done_sema >= 0) {
        sceKernelDeleteSema(s_done_sema);
        s_done_sema = -1;
    }
}

static int ensure_worker_started(void)
{
    if (s_started) return 1;
    if (s_start_failed) return 0;

    s_wake_sema = sceKernelCreateSema("melee_c3anim_w", 0, 0, 1, NULL);
    s_done_sema = sceKernelCreateSema("melee_c3anim_d", 0, 0, 1, NULL);
    if (s_wake_sema < 0 || s_done_sema < 0) {
        destroy_worker_semas();
        s_start_failed = 1;
        return 0;
    }

    s_thread = sceKernelCreateThread("melee_core3_anim", core3_anim_worker_main,
                                     melee_cores_priority(MELEE_ROLE_SKIN), CORE3_WORKER_STACK, 0,
                                     melee_cores_mask(MELEE_ROLE_SKIN), NULL);
    if (s_thread < 0) {
        destroy_worker_semas();
        s_start_failed = 1;
        return 0;
    }
    if (sceKernelStartThread(s_thread, 0, NULL) < 0) {
        sceKernelDeleteThread(s_thread);
        s_thread = -1;
        destroy_worker_semas();
        s_start_failed = 1;
        melee_vita_log_boot("[CORE3_ANIM] fighter worker could not start: fighters one after another");
        return 0;
    }
    /* Wait for worker startup handshake so s_worker_token is published. */
    sceKernelWaitSema(s_done_sema, 1, NULL);
    s_started = 1;
    melee_vita_log_boot("[CORE3_ANIM] fighter worker started (core3=%d, stack %u KiB)", melee_cores_fourth_available(),
                        (unsigned) (CORE3_WORKER_STACK / 1024));
    return 1;
}

static void dispatch_worker(void)
{
    __atomic_thread_fence(__ATOMIC_RELEASE);
    sceKernelSignalSema(s_wake_sema, 1);
}

static void wait_worker(void)
{
    sceKernelWaitSema(s_done_sema, 1, NULL);
    __atomic_thread_fence(__ATOMIC_ACQUIRE);
}

#else /* Host POSIX (pthread) */

static pthread_t s_pth;
static pthread_mutex_t s_mtx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t s_wake_cond = PTHREAD_COND_INITIALIZER;
static pthread_cond_t s_done_cond = PTHREAD_COND_INITIALIZER;
static int s_job_pending = 0;
static _Thread_local Core3FighterCtx* t_ctx = NULL;

static void core3_host_fpu_init(void)
{
#if defined(__aarch64__)
    if (getenv("MELEE_HOST_FZ")) {
        unsigned long long v;
        __asm__ volatile("mrs %0, fpcr" : "=r"(v));
        v |= (1ull << 24) | (1ull << 25);
        __asm__ volatile("msr fpcr, %0" : : "r"(v));
    }
#elif defined(__arm__)
    if (getenv("MELEE_HOST_FZ")) {
        uint32_t v;
        __asm__ volatile("vmrs %0, fpscr" : "=r"(v));
        v |= (1u << 24) | (1u << 25);
        __asm__ volatile("vmsr fpscr, %0" : : "r"(v));
    }
#endif
}

static inline Core3FighterCtx* current_ctx(void)
{
    return t_ctx;
}

static inline void set_current_ctx(Core3FighterCtx* ctx, int is_worker)
{
    (void) is_worker;
    t_ctx = ctx;
}

static void* core3_anim_pthread_main(void* unused)
{
    (void) unused;
    core3_host_fpu_init();

    pthread_mutex_lock(&s_mtx);
    for (;;) {
        while (!s_job_pending) {
            pthread_cond_wait(&s_wake_cond, &s_mtx);
        }
        void* const* items = s_job_items;
        const int begin = s_job_begin;
        const int end = s_job_end;
        const Core3AnimItemFn fn = s_job_fn;
        void (*const async_fn)(void*) = s_async_fn;
        void* const async_arg = s_async_arg;
        pthread_mutex_unlock(&s_mtx);

        if (async_fn != NULL) {
            async_fn(async_arg);
        } else {
            for (int i = begin; i < end; i++) {
                set_current_ctx(&s_ctxs[i], 1);
                fn(items[i]);
            }
            set_current_ctx(NULL, 1);
        }

        pthread_mutex_lock(&s_mtx);
        s_job_pending = 0;
        pthread_cond_signal(&s_done_cond);
    }
    return NULL;
}

static int ensure_worker_started(void)
{
    if (s_started) return 1;
    if (s_start_failed) return 0;

    {
        pthread_attr_t attr;
        int rc;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, CORE3_WORKER_STACK);
        rc = pthread_create(&s_pth, &attr, core3_anim_pthread_main, NULL);
        pthread_attr_destroy(&attr);
        if (rc != 0) {
            s_start_failed = 1;
            return 0;
        }
    }
    pthread_detach(s_pth);
    s_started = 1;
    return 1;
}

static void dispatch_worker(void)
{
    pthread_mutex_lock(&s_mtx);
    s_job_pending = 1;
    pthread_cond_signal(&s_wake_cond);
    pthread_mutex_unlock(&s_mtx);
}

static void wait_worker(void)
{
    pthread_mutex_lock(&s_mtx);
    while (s_job_pending) {
        pthread_cond_wait(&s_done_cond, &s_mtx);
    }
    pthread_mutex_unlock(&s_mtx);
}

#endif /* __vita__ */

static void core3_log_once(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
static void core3_log_once(const char* fmt, ...)
{
    char buf[192];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
#ifdef __vita__
    melee_vita_log_boot("%s", buf);
#else
    fprintf(stderr, "%s\n", buf);
#endif
}

static void core3_replay_event(const Core3AnimEvent* e)
{
    if (e->kind == CORE3_EVT_AOBJ_ENDCB) {
        HSD_AObjInvokeCallBacksNow();
    } else {
        HSD_JObjReplayDeferredEvent(e->kind, e->jobj, e->type, e->iv, e->fv);
    }
}

void core3_anim_get_stats(uint32_t* max_events, uint32_t* max_vec_free, uint32_t* spills,
                          uint32_t* drops, uint32_t* batches)
{
    if (max_events) *max_events = s_stat_max_events;
    if (max_vec_free) *max_vec_free = s_stat_max_vec_free;
    if (spills) *spills = s_stat_spills;
    if (drops) *drops = g_core3_anim_overflows;
    if (batches) *batches = s_stat_batches;
}

int core3_anim_enabled(void)
{
    if (s_enabled < 0) {
        int def_val = melee_cfg_int("core3_anim", 1);
        def_val = melee_cfg_int("MELEE_CORE3_ANIM", def_val);
        s_enabled = def_val != 0 ? 1 : 0;
        s_inline = def_val == 2;
#ifdef __vita__
        /* Safe Start (launch_guard.c) setenv()s MELEE_CORE3_ANIM=0; melee_cfg_get falls back to getenv in every build, so it
         * reaches this switch in release too. */
        if (!s_enabled) {
            melee_vita_log_boot("[CORE3_ANIM] off (MELEE_CORE3_ANIM / core3_anim = 0): serial fighter path");
        } else if (s_inline) {
            melee_vita_log_boot("[CORE3_ANIM] no worker thread (MELEE_CORE3_ANIM=2): fighters one after another, same results");
        }
#endif
    }
    return s_enabled;
}

int core3_dyn_enabled(void)
{
    if (!core3_anim_enabled()) {
        return 0;
    }
    if (s_dyn_enabled < 0) {
        int def_val = melee_cfg_int("core3_dyn", 1);
        s_dyn_enabled = melee_cfg_int("MELEE_CORE3_DYN", def_val) != 0 ? 1 : 0;
    }
    return s_dyn_enabled;
}

int core3_anim_run_split_batch(void** items, int count, int split_idx, Core3AnimItemFn fn)
{
    int i, worker;

    if (count < 2 || count > CORE3_ANIM_MAX_FIGHTERS ||
        split_idx < 1 || split_idx >= count || !core3_anim_enabled())
    {
        return 0;
    }
    /* Without a worker the batch still runs, only on this thread: the plain serial path (enabled = 0) is not bit-identical to it in a few rare
     * cases (Nana falling asleep), and every console in an online match has to compute the same. */
    worker = !s_inline && ensure_worker_started();
    if (!worker) split_idx = count;
    core3_anim_async_join();

    for (i = 0; i < count; i++) {
        s_ctxs[i].aobj_no_anim = 0;
        s_ctxs[i].aobj_anim = 0;
        s_ctxs[i].n_events = 0;
        s_ctxs[i].n_vec_free = 0;
        s_ctxs[i].event_overflow = 0;
        s_ctxs[i].vec_free_overflow = 0;
        s_ctxs[i].n_spilled_events = 0;
        s_ctxs[i].n_spilled_vec_free = 0;
        s_ctxs[i].ev_spill_head = s_ctxs[i].ev_spill_tail = NULL;
        s_ctxs[i].vf_spill_head = s_ctxs[i].vf_spill_tail = NULL;
    }
    s_stat_batches++;

    s_job_items = items;
    s_job_begin = split_idx;
    s_job_end = count;
    s_job_fn = fn;

    __atomic_store_n(&g_core3_anim_active, 1, __ATOMIC_RELEASE);
    if (worker) dispatch_worker();

    for (i = 0; i < split_idx; i++) {
        set_current_ctx(&s_ctxs[i], 0);
        fn(items[i]);
    }
    set_current_ctx(NULL, 0);

    if (worker) wait_worker();
    __atomic_store_n(&g_core3_anim_active, 0, __ATOMIC_RELEASE);

    /* Replay all deferred callbacks and vec frees on Core 0 in exact 0..count-1 order. */
    for (i = 0; i < count; i++) {
        Core3FighterCtx* ctx = &s_ctxs[i];
        uint16_t j;
        uint32_t tot_ev = (uint32_t) ctx->n_events + ctx->n_spilled_events;
        uint32_t tot_vf = (uint32_t) ctx->n_vec_free + ctx->n_spilled_vec_free;
        if (tot_ev > s_stat_max_events) s_stat_max_events = tot_ev;
        if (tot_vf > s_stat_max_vec_free) s_stat_max_vec_free = tot_vf;
        if (ctx->ev_spill_head != NULL || ctx->vf_spill_head != NULL) {
            static int s_spill_warned = 0;
            s_stat_spills++;
            if (!s_spill_warned) {
                s_spill_warned = 1;
                core3_log_once("[CORE3_ANIM] queue spilled to heap (fighter %d: events=%u vec_free=%u); nothing dropped",
                               i, (unsigned) tot_ev, (unsigned) tot_vf);
            }
        }
        if (ctx->event_overflow || ctx->vec_free_overflow) {
            static int s_overflow_warned = 0;
            g_core3_anim_overflows +=
                (uint32_t) ctx->event_overflow + (uint32_t) ctx->vec_free_overflow;
            if (!s_overflow_warned) {
                s_overflow_warned = 1;
                core3_log_once("[CORE3_ANIM] OUT OF MEMORY: dropped events=%u vec_free=%u",
                               (unsigned) ctx->event_overflow, (unsigned) ctx->vec_free_overflow);
            }
#if !defined(MELEE_VITA_RELEASE) && !defined(__vita__)
            if (getenv("MELEE_CORE3_STRICT")) {
                abort();
            }
#endif
        }
        for (j = 0; j < ctx->n_events; j++) {
            core3_replay_event(&ctx->events[j]);
        }
        {
            Core3EventSpill* c = ctx->ev_spill_head;
            while (c != NULL) {
                Core3EventSpill* next = c->next;
                uint32_t k;
                for (k = 0; k < c->n; k++) {
                    core3_replay_event(&c->ev[k]);
                }
                free(c);
                c = next;
            }
            ctx->ev_spill_head = ctx->ev_spill_tail = NULL;
        }
        for (j = 0; j < ctx->n_vec_free; j++) {
            HSD_VecFree(ctx->vec_free[j]);
        }
        {
            Core3VecFreeSpill* c = ctx->vf_spill_head;
            while (c != NULL) {
                Core3VecFreeSpill* next = c->next;
                uint32_t k;
                for (k = 0; k < c->n; k++) {
                    HSD_VecFree(c->vec[k]);
                }
                free(c);
                c = next;
            }
            ctx->vf_spill_head = ctx->vf_spill_tail = NULL;
        }
    }

    return 1;
}

int core3_anim_async(void (*fn)(void* arg), void* arg)
{
    if (fn == NULL || !core3_anim_enabled() || s_inline || !ensure_worker_started()) {
        return 0;
    }
    core3_anim_async_join();
    s_async_fn = fn;
    s_async_arg = arg;
    s_async_out = 1;
    dispatch_worker();
    return 1;
}

void core3_anim_async_join(void)
{
    if (!s_async_out) {
        return;
    }
    wait_worker();
    s_async_fn = NULL;
    s_async_out = 0;
}

int core3_anim_on_own_core(void)
{
#ifdef __vita__
    return melee_cores_fourth_available();
#else
    return 1;
#endif
}

uint32_t core3_anim_now_us(void)
{
#ifdef __vita__
    return (uint32_t) sceKernelGetProcessTimeWide();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint32_t) ts.tv_sec * 1000000u + (uint32_t) (ts.tv_nsec / 1000);
#endif
}

int core3_anim_run_batch(void** items, int count, Core3AnimItemFn fn)
{
    return core3_anim_run_split_batch(items, count, count / 2, fn);
}

static void core3_push_event(Core3FighterCtx* ctx, uint8_t kind, void* jobj, uint32_t type, int32_t iv,
                             float fv)
{
    Core3AnimEvent* e;
    if (ctx->n_events < CORE3_ANIM_MAX_EVENTS) {
        e = &ctx->events[ctx->n_events++];
    } else {
        if (ctx->ev_spill_tail == NULL || ctx->ev_spill_tail->n >= CORE3_SPILL_EVENTS) {
            Core3EventSpill* c = (Core3EventSpill*) malloc(sizeof(Core3EventSpill));
            if (c == NULL) {
                ctx->event_overflow++;
                return;
            }
            c->next = NULL;
            c->n = 0;
            if (ctx->ev_spill_tail != NULL) {
                ctx->ev_spill_tail->next = c;
            } else {
                ctx->ev_spill_head = c;
            }
            ctx->ev_spill_tail = c;
        }
        e = &ctx->ev_spill_tail->ev[ctx->ev_spill_tail->n++];
        ctx->n_spilled_events++;
    }
    e->kind = kind;
    e->type = type;
    e->jobj = jobj;
    e->iv = iv;
    e->fv = fv;
}

int core3_anim_aobj_init_slow(void)
{
    Core3FighterCtx* ctx = current_ctx();
    if (ctx == NULL) return 0;
    ctx->aobj_no_anim = 0;
    ctx->aobj_anim = 0;
    return 1;
}

int core3_anim_aobj_note_slow(int is_no_anim)
{
    Core3FighterCtx* ctx = current_ctx();
    if (ctx == NULL) return 0;
    if (is_no_anim) {
        ctx->aobj_no_anim += 1;
    } else {
        ctx->aobj_anim += 1;
    }
    return 1;
}

int core3_anim_aobj_invoke_slow(void)
{
    Core3FighterCtx* ctx = current_ctx();
    if (ctx == NULL) return 0;
    if (ctx->aobj_no_anim != 0 && ctx->aobj_anim == 0) {
        core3_push_event(ctx, CORE3_EVT_AOBJ_ENDCB, NULL, 0, 0, 0.0f);
    }
    return 1;
}

int core3_anim_defer_event_slow(uint8_t kind, void* jobj, uint32_t type, int32_t iv, float fv)
{
    Core3FighterCtx* ctx = current_ctx();
    if (ctx == NULL) return 0;
    core3_push_event(ctx, kind, jobj, type, iv, fv);
    return 1;
}

int core3_anim_defer_vec_free_slow(void* vec)
{
    Core3FighterCtx* ctx = current_ctx();
    if (ctx == NULL) return 0;
    if (ctx->n_vec_free < CORE3_ANIM_MAX_VEC_FREE) {
        ctx->vec_free[ctx->n_vec_free++] = vec;
        return 1;
    }
    if (ctx->vf_spill_tail == NULL || ctx->vf_spill_tail->n >= CORE3_SPILL_VEC_FREE) {
        Core3VecFreeSpill* c = (Core3VecFreeSpill*) malloc(sizeof(Core3VecFreeSpill));
        if (c == NULL) {
            ctx->vec_free_overflow++;
            return 1;
        }
        c->next = NULL;
        c->n = 0;
        if (ctx->vf_spill_tail != NULL) {
            ctx->vf_spill_tail->next = c;
        } else {
            ctx->vf_spill_head = c;
        }
        ctx->vf_spill_tail = c;
    }
    ctx->vf_spill_tail->vec[ctx->vf_spill_tail->n++] = vec;
    ctx->n_spilled_vec_free++;
    return 1;
}
