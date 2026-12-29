#include "draw_prep.h"

/* Skinned palettes made ahead of the draw walk by another core.  Read docs/DRAW_PREP.md before changing anything here. */
#ifdef MELEE_DPREP

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../platforms/vita-hd/src/core3_anim.h"
#include "cobj.h"
#include "jobj.h"

#include <dolphin/os.h>
#include <hsd_native.h>
#include <port/melee_ab.h>

/* Direct-GXM compiles vita_cores.cpp with -DMELEE_HD_BACKEND_GXM=1 even when game_c omits it;
 * query both the compile-time macro and the weak platform helper so 3-core Direct-GXM unlocks MELEE_DPREP reliably. */
extern int melee_cores_dprep_allow_3core(void) __attribute__((weak));

#ifndef MELEE_DPREP_DEFAULT
#define MELEE_DPREP_DEFAULT 1
#endif

#define DP_MAX_JOBS 768u
#define DP_MAX_ROOTS 15u
#define DP_ARENA (320u * 1024u)
#define DP_NONE 0xFFFFu
#define DP_ALIGN(n) (((n) + 31u) & ~31u)
#define DP_LOG_PERIOD 600u

enum { ST_READY = 1, ST_REFUSED = 2, ST_DIRTY = 3 };

/* One draw of a skinned PObj.  Written by the game thread while it draws picture N; read by the worker (and by the game thread) as the plan
 * of picture N + 1, when nobody writes it any more. */
typedef struct DPrepJob {
    HSD_PObj* pobj; /* NULL: gone since */
    HSD_JObj* owner;
    uint32_t hdr[4]; /* the packet's 16 header bytes, as last time */
    uint32_t off;    /* its packet in the arena */
    uint16_t next;   /* the next draw of the same PObj in this list */
    uint8_t count;   /* matrices */
    uint8_t bits;    /* 0: normals, 1: camera, 2: DP_CLEAN, 4..7: root */
} DPrepJob;
#define DP_CLEAN 4u /* the simulation leaves joints of this one dirty: rebuild them before the worker starts */

/* game thread only */
static DPrepJob s_lists[2][DP_MAX_JOBS];
static HSD_JObj* s_roots[2][DP_MAX_ROOTS];
static unsigned s_rec_list;       /* index of the list being recorded; the other one is the plan */
static unsigned s_nrec, s_nrec_roots;
static uint32_t s_rec_bytes;
static unsigned s_valid_to[DP_MAX_ROOTS]; /* per root of the plan: jobs below this index count, the others may have read a joint that was written since */
static uint32_t s_arena_tok, s_arena_epoch;
static int s_direct;              /* the arena lies in the native stream segment (its packets are drawn where they are) */
static int s_arena_dead;
static unsigned s_take;
static unsigned s_take_clean;     /* DP_CLEAN for the record of the draw being taken */
static uint8_t* s_private;
static int s_mode;
static unsigned s_ab_seen;
static HsdDPrepStats s_stats;
static uint32_t s_join_max;       /* since the last log line */
static void (*s_views_fn)(HsdDPrepViews* out);
int g_hsd_dprep_on;
int g_hsd_dprep_live;
uint32_t g_hsd_dprep_topo = 1;

/* Published to the worker: written by the game thread before core3_anim_async() (whose semaphore orders it), constant until the join. */
static HsdDPrepViews s_v;
static MtxPtr s_view_of[2][DP_MAX_ROOTS];
static const DPrepJob* s_plan;
static HSD_JObj* const* s_plan_roots;
static unsigned s_nplan, s_nplan_roots;
static uint8_t* s_arena;
static uint32_t s_seq;            /* picture number; never 0 while drawing */
static struct HsdDPrepScratch* s_scratch;

/* Shared while the worker runs. */
static uint32_t s_state[DP_MAX_JOBS] __attribute__((aligned(32))); /* seq << 2 | ST_*: worker stores (release), game thread loads (acquire) */
static uint32_t s_stop __attribute__((aligned(32)));               /* game thread: leave after the job in hand */
static uint32_t s_skip;                                            /* game thread: it has drawn up to here itself, go on after it */
static uint32_t s_done __attribute__((aligned(32)));               /* worker: every job it has finished is below this index */
static uint32_t s_worker_us;                                       /* worker, read after the join */

void hsd_dprep_set_views(void (*fn)(HsdDPrepViews* out))
{
    s_views_fn = fn;
}
const HsdDPrepStats* hsd_dprep_stats(void)
{
    return &s_stats;
}
int hsd_dprep_mode(void)
{
    return s_mode;
}

/* ---- worker ---------------------------------------------------------------------------------------------------------------- */
static void dprep_worker(void* unused)
{
    const uint32_t t0 = core3_anim_now_us();
    const uint32_t tag = s_seq << 2;
    const unsigned n = s_nplan;
    unsigned i;
    (void) unused;
    hsd_PObjPrepStart(s_scratch);
    for (i = 0; i < n; i++) {
        const DPrepJob* job;
        uint8_t* pkt;
        int why = 0, ok;
        const uint32_t skip = __atomic_load_n(&s_skip, __ATOMIC_RELAXED);
        if (i < skip) {
            i = skip;
            if (i >= n) {
                break;
            }
        }
        if (__atomic_load_n(&s_stop, __ATOMIC_RELAXED)) {
            break;
        }
        job = &s_plan[i];
        if (job->pobj == NULL) {
            continue;
        }
        pkt = s_arena + job->off;
        ok = hsd_PObjPrepPalette(s_scratch, job->pobj, job->owner, s_plan_roots[job->bits >> 4], s_view_of[(job->bits >> 1) & 1][job->bits >> 4],
                                 job->count, job->bits & 1, (float*) (pkt + sizeof(HsdNativeDrawPobjPkt)), &why);
        if (ok) {
            memcpy(pkt, job->hdr, sizeof(job->hdr));
        }
        __atomic_store_n(&s_state[i], tag | (ok ? ST_READY : why == 1 ? ST_DIRTY : ST_REFUSED), __ATOMIC_RELEASE);
        __atomic_store_n(&s_done, i + 1u, __ATOMIC_RELEASE);
    }
    s_worker_us = core3_anim_now_us() - t0;
}

/* The worker is out of the trees when this returns; it leaves after the job in hand (one PObj). */
static void dprep_join(void)
{
    const uint32_t t0 = core3_anim_now_us();
    uint32_t dt;
    __atomic_store_n(&s_stop, 1u, __ATOMIC_RELAXED);
    core3_anim_async_join();
    dt = core3_anim_now_us() - t0;
    s_stats.join_us += dt;
    if (dt > s_join_max) {
        s_join_max = dt;
    }
    g_hsd_dprep_live = 0;
    s_stats.worker_us += s_worker_us;
    s_worker_us = 0;
}

/* The stream is about to reuse a segment (gx_fifo_gc.c). */
static void dprep_segment_reused(int seg)
{
    if (s_direct && !s_arena_dead && seg == (int) (s_arena_tok >> 31)) {
        if (g_hsd_dprep_live) {
            dprep_join();
            s_stats.quiesce++;
        }
        s_arena_dead = 1;
    }
}

/* ---- hooks of jobj.c --------------------------------------------------------------------------------------------------------- */
void hsd_dprep_joint_touched(HSD_JObj* jobj, int rebuilt_dirty)
{
    unsigned k;
    if (jobj == NULL) {
        return;
    }
    while (jobj->parent != NULL) {
        jobj = jobj->parent;
    }
    for (k = 0; k < s_nplan_roots; k++) {
        if (s_plan_roots[k] == jobj) {
            /* (acquire: the reads of the jobs below s_done are over before the caller writes the joint) */
            const unsigned to = rebuilt_dirty ? __atomic_load_n(&s_done, __ATOMIC_ACQUIRE) : 0u;
            if (to < s_valid_to[k]) {
                s_valid_to[k] = to;
            }
            return;
        }
    }
}

void hsd_dprep_tree_touched(void)
{
    dprep_join();
    memset(s_valid_to, 0, sizeof(s_valid_to));
    s_stats.quiesce++;
}

/* ---- once a picture ------------------------------------------------------------------------------------------------------------ */
void hsd_dprep_forget(void)
{
    if (g_hsd_dprep_live) {
        dprep_join();
    }
    s_nrec = s_nplan = 0;
    s_nrec_roots = s_nplan_roots = 0;
    s_rec_bytes = 0;
    s_seq += 2; /* every PObj's reference is out of date now */
}

static void dprep_read_mode(void)
{
    int m = MELEE_DPREP_DEFAULT;
#ifdef MELEE_VITA_RELEASE
    {   /* (Safe Start or the recovery switch in config.txt) */
        const char* e = getenv("MELEE_DPREP");
        if (e != NULL && *e == '0') {
            m = HSD_DPREP_OFF;
        }
    }
#else
    const char* e = getenv("MELEE_DPREP");
    if (e != NULL && *e >= '0' && *e <= '3') {
        m = *e - '0';
    }
#endif
    if (m != HSD_DPREP_OFF && !core3_anim_enabled()) {
        m = HSD_DPREP_OFF; /* Safe Start and core3_anim=0: no worker at all */
    }
    if (m != s_mode) {
        hsd_dprep_forget();
    }
    s_mode = m;
}

static void dprep_log(void)
{
#ifndef MELEE_VITA_RELEASE
    static HsdDPrepStats last;
    static uint32_t pics;
    if (++pics % DP_LOG_PERIOD == 0u) {
        HsdDPrepStats d;
        const uint32_t* a = (const uint32_t*) &s_stats;
        const uint32_t* b = (const uint32_t*) &last;
        uint32_t* o = (uint32_t*) &d;
        unsigned i;
        char line[384];
        for (i = 0; i < sizeof(d) / 4; i++) {
            o[i] = a[i] - b[i];
        }
        last = s_stats;
        if (d.pictures != 0) {
            snprintf(line, sizeof(line),
                     "[dprep] mode %d, %u pictures, per 100: jobs %u served %u (copied %u patched %u) late %u stale %u view %u refused %u (dirty %u) cleaned %u "
                     "unplanned %u; worker %u us/picture, wait %u us/picture (max %u), stopped %u, verify %u bad %u",
                     s_mode, (unsigned) d.pictures, (unsigned) (d.jobs * 100ull / d.pictures), (unsigned) (d.served * 100ull / d.pictures),
                     (unsigned) (d.copied * 100ull / d.pictures), (unsigned) (d.patched * 100ull / d.pictures),
                     (unsigned) (d.late * 100ull / d.pictures), (unsigned) (d.stale * 100ull / d.pictures),
                     (unsigned) (d.view * 100ull / d.pictures), (unsigned) (d.declined * 100ull / d.pictures),
                     (unsigned) (d.dirty * 100ull / d.pictures), (unsigned) (d.cleaned * 100ull / d.pictures), (unsigned) (d.unplanned * 100ull / d.pictures),
                     (unsigned) (d.worker_us / d.pictures), (unsigned) (d.join_us / d.pictures), (unsigned) s_join_max, (unsigned) d.quiesce, (unsigned) d.verify_cmp, (unsigned) d.verify_bad);
            OSReport("%s\n", line);
            s_join_max = 0;
        }
    }
#endif
}

void hsd_dprep_begin(void)
{
    unsigned c, r, k;
    uint32_t bytes;
    int allow_3core;

    g_hsd_dprep_on = 0;
    if (melee_ab_changed(&s_ab_seen)) {
        dprep_read_mode();
    }
    /* On a console without the fourth core (asked every picture: a resume may take it away or give it back) the worker would share the renderer's
     * cores: on Direct-GXM Core 1 (vgx-back) has ample headroom so MELEE_DPREP runs on 3-core too; on GL only when asked for (3). */
#ifdef MELEE_HD_BACKEND_GXM
    allow_3core = 1;
#else
    allow_3core = (melee_cores_dprep_allow_3core != NULL && melee_cores_dprep_allow_3core() != 0);
#endif
    if (s_mode == HSD_DPREP_OFF || s_views_fn == NULL || !hsd_native_p2_active() ||
        (s_mode != HSD_DPREP_FORCE && !allow_3core && !core3_anim_on_own_core())) {
        return;
    }
    dprep_log();

    s_seq++;
    s_plan = s_lists[s_rec_list];
    s_plan_roots = s_roots[s_rec_list];
    s_nplan = s_nrec;
    s_nplan_roots = s_nrec_roots;
    bytes = s_rec_bytes;
    s_rec_list ^= 1u;
    s_nrec = s_nrec_roots = 0;
    s_rec_bytes = 0;

    s_v.cams = s_v.shakes = 0;
    s_views_fn(&s_v);
    if (s_v.cams <= 0) {
        s_nplan = 0;
        return;
    }
    g_hsd_dprep_on = 1;
    if (s_nplan == 0) {
        return;
    }

    for (c = 0; c < 2; c++) {
        for (r = 0; r < s_nplan_roots; r++) {
            /* (a camera that is not there this time: any view will do, the draw compares it) */
            const unsigned cam = c < (unsigned) s_v.cams ? c : 0;
            s_view_of[c][r] = s_v.cam[cam].view;
            for (k = 0; k < (unsigned) s_v.shakes; k++) {
                if (s_v.shake[k].root == s_plan_roots[r]) {
                    s_view_of[c][r] = s_v.shake[k].view[cam];
                }
            }
        }
    }

    /* What the draw of these parts would rebuild first is rebuilt now, before anybody else reads it. */
    for (k = 0; k < s_nplan; k++) {
        DPrepJob* job = &s_lists[s_rec_list ^ 1u][k];
        if ((job->bits & DP_CLEAN) && job->pobj != NULL) {
            const int n = hsd_PObjPrepClean(job->pobj, job->owner);
            if (n == 0) {
                /* (not needed any more, or an earlier job of the list cleans the same joints: that one keeps the flag) */
                job->bits &= (uint8_t) ~DP_CLEAN;
            }
            s_stats.cleaned += (uint32_t) n;
        }
    }

    s_arena = NULL;
    s_direct = 0;
    s_arena_dead = 0;
    if (__PortGXHsdnEpoch != NULL && __PortGXHsdnEpoch() != 0) {
        uint8_t* p = (uint8_t*) __PortGXHsdnAlloc(bytes + 32u, &s_arena_tok);
        if (p != NULL) {
            const uint32_t pad = (uint32_t) (-(uintptr_t) p) & 31u;
            s_arena = p + pad;
            s_arena_tok += pad;
            s_arena_epoch = __PortGXHsdnEpoch();
            s_direct = 1;
        }
    }
    if (s_arena == NULL) {
        if (s_private == NULL) {
            s_private = (uint8_t*) malloc(DP_ARENA + 32u);
        }
        if (s_private == NULL) {
            s_nplan = 0;
            return;
        }
        s_arena = s_private + ((uint32_t) (-(uintptr_t) s_private) & 31u);
    }
    if (s_scratch == NULL) {
        s_scratch = hsd_PObjPrepScratch();
    }
    __atomic_store_n(&s_stop, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&s_skip, 0u, __ATOMIC_RELAXED);
    __atomic_store_n(&s_done, 0u, __ATOMIC_RELAXED);
    for (r = 0; r < DP_MAX_ROOTS; r++) {
        s_valid_to[r] = DP_NONE;
    }
    if (s_scratch == NULL || !core3_anim_async(dprep_worker, NULL)) {
        s_nplan = 0;
        return;
    }
    if (s_direct) {
        __PortGXHsdnSetSegHook(dprep_segment_reused);
    }
    g_hsd_dprep_live = 1;
    s_stats.pictures++;
    s_stats.jobs += s_nplan;
}

void hsd_dprep_end(void)
{
    if (g_hsd_dprep_live) {
        dprep_join();
    }
    if (s_direct) {
        __PortGXHsdnSetSegHook(NULL);
        s_direct = 0;
    }
    g_hsd_dprep_on = 0;
    s_nplan = 0;
}

/* ---- per PObj --------------------------------------------------------------------------------------------------------------------- */
static inline int words_eq(const void* a, const void* b, unsigned n)
{
    const uint32_t* x = (const uint32_t*) a;
    const uint32_t* y = (const uint32_t*) b;
    uint32_t d = 0;
    unsigned i;
    for (i = 0; i < n; i++) {
        d |= x[i] ^ y[i];
    }
    return d == 0;
}

int hsd_dprep_take(HsdDPrepRef* ref, HSD_PObj* pobj, HSD_JObj* owner, MtxPtr vmtx, int need_nrm, const void** out, int* count)
{
    const DPrepJob* job;
    unsigned idx, root;
    uint32_t st;

    if (ref->plan_seq == s_seq) {
        idx = ref->plan_idx;
    } else {
        idx = ref->rec_seq == s_seq - 1u ? ref->rec_first : DP_NONE;
        ref->plan_seq = s_seq;
        ref->plan_idx = DP_NONE;
    }
    s_take_clean = 0;
    if (idx >= s_nplan) {
        s_stats.unplanned++;
        return 0;
    }
    job = &s_plan[idx];
    ref->plan_idx = job->next;
    if (job->pobj != pobj || job->owner != owner || (job->bits & 1) != (need_nrm != 0)) {
        s_stats.unplanned++;
        return 0;
    }
    s_take_clean = job->bits & DP_CLEAN;
    root = job->bits >> 4;
    if (s_arena_dead || idx >= s_valid_to[root]) {
        s_stats.stale++;
        return 0;
    }
    if (!words_eq(s_view_of[(job->bits >> 1) & 1][root], vmtx, 12)) {
        s_stats.view++;
        return 0;
    }
    st = __atomic_load_n(&s_state[idx], __ATOMIC_ACQUIRE);
    if ((st >> 2) != (s_seq & 0x3FFFFFFFu)) {
        s_stats.late++;
        /* The worker goes on ahead of the draw: with the next job if it is in the middle of this one (it is done with both before this thread has
         * drawn this one the long way), otherwise with the one after the next. */
        __atomic_store_n(&s_skip, idx + (__atomic_load_n(&s_done, __ATOMIC_RELAXED) == idx ? 1u : 2u), __ATOMIC_RELAXED);
        return 0;
    }
    if ((st & 3u) != ST_READY) {
        s_stats.declined++;
        if ((st & 3u) == ST_DIRTY) {
            s_stats.dirty++;
            s_take_clean = DP_CLEAN;
        }
        return 0;
    }
    s_take = idx;
    *out = s_arena + job->off;
    *count = job->count;
    return 1;
}

int hsd_dprep_emit(const uint32_t hdr[4])
{
    const DPrepJob* job = &s_plan[s_take];
    uint8_t* src = s_arena + job->off;
    const uint32_t bytes = hdr[0] >> 16;

    if (s_direct && __PortGXHsdnEmitOwn(s_arena_tok + job->off, bytes, s_arena_epoch, src, job->hdr, hdr)) {
        s_stats.served++;
        s_stats.patched += !words_eq(job->hdr, hdr, 4);
        return 1;
    }
    {
        uint32_t tok = 0;
        uint32_t* pkt = (uint32_t*) __PortGXHsdnAlloc(bytes, &tok);
        if (pkt == NULL || s_arena_dead) { /* (the allocation itself may have recycled the arena's segment) */
            return 0;
        }
        memcpy(pkt, hdr, 16);
        memcpy(pkt + 4, src + 16, bytes - 16u);
        __PortGXHsdnEmit(tok);
        s_stats.served++;
        s_stats.copied++;
    }
    return 1;
}

void hsd_dprep_note(HsdDPrepRef* ref, HSD_PObj* pobj, HSD_JObj* owner, int count, int need_nrm, const uint32_t hdr[4])
{
    const HSD_CObj* cur = HSD_CObjGetCurrent();
    HSD_JObj** roots = s_roots[s_rec_list];
    const uint32_t bytes = DP_ALIGN(hdr[0] >> 16);
    DPrepJob* job;
    unsigned cam, r;

    for (cam = 0; cam < (unsigned) s_v.cams; cam++) {
        if (s_v.cam[cam].cobj == cur) {
            break;
        }
    }
    if (cam >= (unsigned) s_v.cams || s_nrec >= DP_MAX_JOBS || s_rec_bytes + bytes > DP_ARENA) {
        return;
    }
    if (ref->root_of != owner || ref->topo != g_hsd_dprep_topo) {
        HSD_JObj* top = owner;
        while (top->parent != NULL) {
            top = top->parent;
        }
        ref->root = top;
        ref->root_of = owner;
        ref->topo = g_hsd_dprep_topo;
    }
    for (r = s_nrec_roots; r > 0 && roots[r - 1] != ref->root; r--) {
    }
    if (r == 0) {
        if (s_nrec_roots >= DP_MAX_ROOTS) {
            return;
        }
        roots[s_nrec_roots++] = ref->root;
        r = s_nrec_roots;
    }
    job = &s_lists[s_rec_list][s_nrec];
    job->pobj = pobj;
    job->owner = owner;
    memcpy(job->hdr, hdr, sizeof(job->hdr));
    job->off = s_rec_bytes;
    job->next = DP_NONE;
    job->count = (uint8_t) count;
    job->bits = (uint8_t) ((need_nrm != 0) | (cam << 1) | s_take_clean | ((r - 1u) << 4));
    if (ref->rec_seq == s_seq) {
        s_lists[s_rec_list][ref->rec_last].next = (uint16_t) s_nrec;
    } else {
        ref->rec_seq = s_seq;
        ref->rec_first = (uint16_t) s_nrec;
    }
    ref->rec_last = (uint16_t) s_nrec;
    s_nrec++;
    s_rec_bytes += bytes;
}

void hsd_dprep_release(HsdDPrepRef* ref, HSD_PObj* pobj)
{
    if (g_hsd_dprep_live) {
        hsd_dprep_tree_touched();
    }
    if (ref->rec_seq == s_seq) {
        unsigned i = ref->rec_first;
        while (i < s_nrec) {
            DPrepJob* job = &s_lists[s_rec_list][i];
            if (job->pobj != pobj) {
                break;
            }
            i = job->next;
            job->pobj = NULL;
        }
    }
    ref->rec_seq = ref->plan_seq = 0;
}

void hsd_dprep_verify(const void* want, const void* got, uint32_t bytes, HSD_PObj* pobj)
{
    if (s_arena_dead) {
        return;
    }
    s_stats.verify_cmp++;
    /* the matrices only: the header is written by the draw */
    if (memcmp((const char*) want + 16, (const char*) got + 16, bytes - 16u) != 0) {
        if (s_stats.verify_bad++ < 16u) {
            char line[128];
            const uint32_t* a = (const uint32_t*) want;
            const uint32_t* b = (const uint32_t*) got;
            unsigned i = 4;
            while (i < bytes / 4u - 1u && a[i] == b[i]) {
                i++;
            }
            snprintf(line, sizeof(line), "[dprep] VERIFY MISMATCH pobj %p word %u of %u: draw %08x worker %08x", (void*) pobj, i - 4u,
                     (unsigned) (bytes / 4u - 4u), (unsigned) a[i], (unsigned) b[i]);
            OSReport("%s\n", line);
        }
    }
}

#endif /* MELEE_DPREP */
