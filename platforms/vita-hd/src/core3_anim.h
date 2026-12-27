/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Core 3 parallel fighter animation & matrix evaluation (fork-join).
 *
 * When >= 2 fighters are active and MELEE_CORE3_ANIM != 0 (default 1), Core 0
 * snapshots eligible fighters and dispatches half [N/2 .. N-1] to the dedicated
 * Core 3 worker thread while Core 0 evaluates [0 .. N/2 - 1]. After join, all
 * deferred AObj end callbacks, JObj update callbacks (ufc/0x28/0x29/0x2A), and
 * HSD_VecFree calls are replayed on Core 0 in strict fighter order [0 .. N-1]
 * for 100% bit-exact determinism. */
#ifndef MELEE_HD_CORE3_ANIM_H
#define MELEE_HD_CORE3_ANIM_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    CORE3_EVT_AOBJ_ENDCB = 1,
    CORE3_EVT_UFC_INT = 2,
    CORE3_EVT_UFC_FLOAT = 3,
    CORE3_EVT_DPTCL = 4,
    CORE3_EVT_JSOUND = 5,
    CORE3_EVT_PTCLTGT = 6,
};

#define CORE3_ANIM_MAX_FIGHTERS 16

typedef void (*Core3AnimItemFn)(void* item);

/* Non-zero ONLY during the parallel fork-join section on Core 0 and Core 3. */
extern volatile int g_core3_anim_active;
extern uint32_t g_core3_anim_overflows;

/* Runtime switch: MELEE_CORE3_ANIM (default 1; 0 disables) or config.txt core3_anim. */
int core3_anim_enabled(void);

/* Runtime switch: MELEE_CORE3_DYN (default 1 when core3_anim_enabled() != 0; 0 disables)
 * or config.txt core3_dyn. */
int core3_dyn_enabled(void);

/* Execute fn(items[i]) for i in 0..count-1 in parallel: Core 0 runs [0..mid-1],
 * Core 3 worker runs [mid..count-1], then Core 0 waits for join and replays all
 * deferred events and HSD_VecFree calls in strict 0..count-1 order.
 * Returns 1 if parallel batch ran, 0 if disabled/unavailable/count < 2. */
int core3_anim_run_batch(void** items, int count, Core3AnimItemFn fn);

/* Same as core3_anim_run_batch with an explicit split_idx: Core 0 runs [0..split_idx-1]
 * and Core 3 runs [split_idx..count-1]. Requires 1 <= split_idx < count. */
int core3_anim_run_split_batch(void** items, int count, int split_idx, Core3AnimItemFn fn);

/* One plain job on the same worker, outside the batches above (draw_prep.c: during the draw walk the worker has nothing to do).
 * async: hands fn(arg) over and returns at once; 0 = no worker (nothing will run). async_join: waits until it has returned (no-op without one).
 * A batch started while a job is out joins it first. Game thread only. fn must not use the deferral hooks below. */
int core3_anim_async(void (*fn)(void* arg), void* arg);
void core3_anim_async_join(void);
/* 1 = the worker has a core of its own (Vita: the proven fourth core), so an async job takes no time from another thread. */
int core3_anim_on_own_core(void);
/* Microseconds, any thread. */
uint32_t core3_anim_now_us(void);

/* Queue high-water marks since boot (per fighter per batch), batches that spilled past the inline queues into heap
 * chunks (nothing dropped), events dropped because that allocation failed, and batches run. For the soak/hash logs. */
void core3_anim_get_stats(uint32_t* max_events, uint32_t* max_vec_free, uint32_t* spills, uint32_t* drops,
                          uint32_t* batches);

/* Slow-path hooks (called only when g_core3_anim_active != 0). */
int core3_anim_aobj_init_slow(void);
int core3_anim_aobj_note_slow(int is_no_anim);
int core3_anim_aobj_invoke_slow(void);
int core3_anim_defer_event_slow(uint8_t kind, void* jobj, uint32_t type, int32_t iv, float fv);
int core3_anim_defer_vec_free_slow(void* vec);

static inline int core3_anim_aobj_init(void)
{
    if (__builtin_expect(g_core3_anim_active, 0)) {
        return core3_anim_aobj_init_slow();
    }
    return 0;
}

static inline int core3_anim_aobj_note(int is_no_anim)
{
    if (__builtin_expect(g_core3_anim_active, 0)) {
        return core3_anim_aobj_note_slow(is_no_anim);
    }
    return 0;
}

static inline int core3_anim_aobj_invoke(void)
{
    if (__builtin_expect(g_core3_anim_active, 0)) {
        return core3_anim_aobj_invoke_slow();
    }
    return 0;
}

static inline int core3_anim_defer_event(uint8_t kind, void* jobj, uint32_t type, int32_t iv, float fv)
{
    if (__builtin_expect(g_core3_anim_active, 0)) {
        return core3_anim_defer_event_slow(kind, jobj, type, iv, fv);
    }
    return 0;
}

static inline int core3_anim_defer_vec_free(void* vec)
{
    if (__builtin_expect(g_core3_anim_active, 0)) {
        return core3_anim_defer_vec_free_slow(vec);
    }
    return 0;
}

#ifdef __cplusplus
}
#endif

#endif
