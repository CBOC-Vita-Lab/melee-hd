#include "skin_worker.h"

#ifdef MELEE_SKIN_WORKER

#include <float.h>
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__unix__) && !defined(__vita__) && !defined(__EMSCRIPTEN__)
#define SKIN_HAVE_PTHREAD 1
#include <pthread.h>
#include <semaphore.h>
#include <time.h>
#else
#define SKIN_HAVE_PTHREAD 0
#endif

#include "displayfunc.h"
#include "dobj.h"
#include "gobj.h"
#include "jobj.h"
#include "list.h"
#include "mtx.h"
#include "pobj.h"
#include "skin_math.h"

#include <dolphin/mtx.h>

/* ---- limits (sized for 4 fighters + items with 3x the observed 146 envelope PObjs per frame) --------------------------- */
#define SKIN_MAX_JOBS 640
#define SKIN_MAX_JOINTS 1536
#define SKIN_MAX_CONTRIB 8192
#define SKIN_MAX_MTX 10
#define SKIN_JHASH 4096 /* power of two, > 2 * SKIN_MAX_JOINTS */
#define SKIN_PHASH 2048 /* power of two, > 2 * SKIN_MAX_JOBS */
#define SKIN_SPIN_LIMIT_US 30
#define SKIN_RING_WAIT_US 2000
#define SKIN_LOG_PERIOD 600

enum { SKIN_PENDING = 0, SKIN_WORKING = 1, SKIN_MAIN = 2, SKIN_DONE = 3 };
enum { RIGHT_NONE = 0, RIGHT_INV_ENV = 1, RIGHT_INV_CONCAT = 2, RIGHT_INV_CONCAT_ENV = 3 };

/* ---- the snapshot the worker reads ----------------------------------------------------------------------------------- */
typedef struct SkinJoint {
    HSD_JObj* jobj; /* identity only, never dereferenced by the worker */
    Mtx mtx;
    Mtx env;
    unsigned char has_env;
    unsigned char user_def; /* JOBJ_USER_DEF_MTX: the game writes mtx directly, so the draw re-compares the bits */
    unsigned char stale;    /* matrix rebuilt after the snapshot (game thread only) */
    unsigned char pad;
} SkinJoint;

typedef struct SkinContrib {
    unsigned short joint;
    unsigned short pad;
    float weight;
} SkinContrib;

typedef struct SkinJob {
    HSD_PObj* pobj; /* identity only */
    HSD_JObj* owner;
    unsigned short owner_joint, skel_joint;
    unsigned short contrib_first, contrib_n;
    unsigned char right_kind;
    unsigned char count;
    unsigned char single[SKIN_MAX_MTX]; /* envelope is the one-joint form (weight >= 1 - FLT_EPSILON) */
    unsigned char n[SKIN_MAX_MTX];      /* contributions of envelope i */
    unsigned char perf[SKIN_MAX_MTX];   /* HSD_PerfCountEnvelopeBlending argument */
    /* Everything above is written by the game thread before the slot is submitted; everything from has_pos on is written
     * by whoever blends the job (the worker, or the game thread when it claims the job). */
    int state;
    unsigned char has_pos; /* pos/nrm hold view * w for the slot's published view */
    Mtx w[SKIN_MAX_MTX];
    Mtx pos[SKIN_MAX_MTX];
    Mtx nrm[SKIN_MAX_MTX];
} SkinJob;

typedef struct SkinHashJ {
    HSD_JObj* jobj;
    unsigned epoch;
    unsigned idx;
} SkinHashJ;
typedef struct SkinHashP {
    HSD_PObj* pobj;
    HSD_JObj* owner;
    unsigned epoch;
    unsigned idx;
} SkinHashP;

typedef struct SkinCtx {
    int busy; /* 1 from submit until the worker is done with this slot (atomic) */
    int abort;
    int view_ok;
    unsigned epoch;
    unsigned n_jobs, n_joints, n_contrib;
    unsigned long long worker_us;
    Mtx view;
    SkinJob* jobs;
    SkinJoint* joints;
    SkinContrib* contrib;
    SkinHashJ* jhash;
    SkinHashP* phash;
} SkinCtx;

/* ---- state ----------------------------------------------------------------------------------------------------------- */
static SkinCtx s_ring[2];
static unsigned s_submitted; /* slots handed to the worker; slot of sequence k is s_ring[k & 1] */
static unsigned s_processed;
static SkinCtx* s_cur;      /* slot of the frame being drawn, NULL when the frame has no usable jobs */
static unsigned s_epoch_ctr;
static unsigned s_frame_no;
static int s_mode = -1;     /* -1: not read yet */
static unsigned s_plinks = 0u;
static int (*s_view_provider)(Mtx out);
static void (*s_log_sink)(const char* line);
static MeleeSkinThreadOps s_ops;
static int s_ops_set;
static int s_thread_started;
static int s_thread_failed;
static MeleeSkinStats s_stats;
static SkinJob s_scratch_job; /* private blend when the worker is mid-job */
static SkinJob* s_verify_job;
static int s_verify_pos_ok;
static HSD_PObj* s_verify_pobj;
static HSD_JObj* s_verify_owner;
static unsigned s_verify_logged;

volatile int melee_skin_active;

extern int Camera_GetSkinView(Mtx out);

static void skin_log(const char* fmt, ...)
{
    char line[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (s_log_sink != NULL) {
        s_log_sink(line);
    } else {
        fprintf(stderr, "%s\n", line);
    }
}

/* ---- default thread ops (host harness) -------------------------------------------------------------------------------- */
#if SKIN_HAVE_PTHREAD
static sem_t s_sem;
static pthread_t s_pth;
static void (*s_pth_entry)(void*);
static void* s_pth_arg;

static void* pth_main(void* unused)
{
    (void) unused;
    s_pth_entry(s_pth_arg);
    return NULL;
}
static int pth_start(void (*entry)(void*), void* arg)
{
    if (sem_init(&s_sem, 0, 0) != 0) {
        return -1;
    }
    s_pth_entry = entry;
    s_pth_arg = arg;
    if (pthread_create(&s_pth, NULL, pth_main, NULL) != 0) {
        return -1;
    }
    pthread_detach(s_pth);
    return 0;
}
static int pth_sleep(void)
{
    while (sem_wait(&s_sem) != 0) {
    }
    return 1;
}
static void pth_wake(void)
{
    sem_post(&s_sem);
}
static uint64_t pth_now(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000000u + (uint64_t) ts.tv_nsec / 1000u;
}
static const MeleeSkinThreadOps s_pthread_ops = { pth_start, pth_sleep, pth_wake, pth_now };
#endif

void melee_skin_set_thread_ops(const MeleeSkinThreadOps* ops)
{
    if (ops != NULL && !s_thread_started) {
        s_ops = *ops;
        s_ops_set = 1;
    }
}
void melee_skin_set_log(void (*sink)(const char* line))
{
    s_log_sink = sink;
}
void melee_skin_set_view_provider(int (*fn)(Mtx out))
{
    s_view_provider = fn;
}
void melee_skin_set_plink_mask(unsigned mask)
{
    s_plinks = mask;
}
void melee_skin_set_mode(int mode)
{
    s_mode = mode < 0 || mode > 2 ? 0 : mode;
}

static void skin_read_env(void)
{
    if (s_mode < 0) {
        const char* e = getenv("MELEE_SKIN_WORKER");
        s_mode = e != NULL && *e >= '0' && *e <= '2' ? *e - '0' : 0;
    }
}

static void skin_default_plinks(void)
{
    const char* e = getenv("MELEE_SKIN_PLINKS");
    s_plinks = e != NULL && *e ? (unsigned) strtoul(e, NULL, 16) : (1u << 8);
    if (s_plinks == 0u) {
        s_plinks = 1u << 8;
    }
}

int melee_skin_mode(void)
{
    if (s_mode < 0) {
        skin_read_env();
    }
    return s_mode;
}

const MeleeSkinStats* melee_skin_stats(void)
{
    return &s_stats;
}
void melee_skin_stats_reset(void)
{
    memset(&s_stats, 0, sizeof(s_stats));
}

/* ---- hashing ----------------------------------------------------------------------------------------------------------- */
static inline unsigned hash_ptr(const void* a)
{
    unsigned h = (unsigned) (uintptr_t) a * 0x9E3779B1u;
    return h ^ (h >> 15);
}
static inline unsigned hash_pair(const void* a, const void* b)
{
    unsigned h = (unsigned) (uintptr_t) a * 0x9E3779B1u ^ (unsigned) (uintptr_t) b * 0x85EBCA6Bu;
    return h ^ (h >> 15);
}

/* ---- recently drawn parts (fighters hide and show DObjs while they draw; see docs) ------------------------------------- */
#define SKIN_MISS_SIZE 1024
typedef struct SkinMiss {
    HSD_PObj* pobj;
    HSD_JObj* owner;
    unsigned frame;
} SkinMiss;
static SkinMiss s_missed[SKIN_MISS_SIZE];

static void skin_note_drawn(HSD_PObj* pobj, HSD_JObj* owner)
{
    unsigned h = hash_pair(pobj, owner) & (SKIN_MISS_SIZE - 1);
    SkinMiss* victim = NULL;
    int probe;
    for (probe = 0; probe < 8; probe++) {
        SkinMiss* m = &s_missed[(h + probe) & (SKIN_MISS_SIZE - 1)];
        if (m->pobj == pobj && m->owner == owner) {
            m->frame = s_frame_no;
            return;
        }
        if (victim == NULL || m->frame < victim->frame) {
            victim = m;
        }
    }
    victim->pobj = pobj;
    victim->owner = owner;
    victim->frame = s_frame_no;
}

static int skin_drawn_recently(HSD_PObj* pobj, HSD_JObj* owner)
{
    unsigned h = hash_pair(pobj, owner) & (SKIN_MISS_SIZE - 1);
    int probe;
    for (probe = 0; probe < 8; probe++) {
        const SkinMiss* m = &s_missed[(h + probe) & (SKIN_MISS_SIZE - 1)];
        if (m->pobj == pobj && m->owner == owner) {
            return s_frame_no - m->frame <= 2u;
        }
    }
    return 0;
}

/* ---- slot memory ------------------------------------------------------------------------------------------------------- */
static int skin_alloc_ctx(SkinCtx* c)
{
    c->jobs = (SkinJob*) calloc(SKIN_MAX_JOBS, sizeof(SkinJob));
    c->joints = (SkinJoint*) calloc(SKIN_MAX_JOINTS, sizeof(SkinJoint));
    c->contrib = (SkinContrib*) calloc(SKIN_MAX_CONTRIB, sizeof(SkinContrib));
    c->jhash = (SkinHashJ*) calloc(SKIN_JHASH, sizeof(SkinHashJ));
    c->phash = (SkinHashP*) calloc(SKIN_PHASH, sizeof(SkinHashP));
    return c->jobs && c->joints && c->contrib && c->jhash && c->phash;
}

/* ---- snapshot (game thread) --------------------------------------------------------------------------------------------- */
static int skin_joint_find(SkinCtx* c, HSD_JObj* jobj)
{
    unsigned h = hash_ptr(jobj) & (SKIN_JHASH - 1);
    while (c->jhash[h].epoch == c->epoch) {
        if (c->jhash[h].jobj == jobj) {
            return (int) c->jhash[h].idx;
        }
        h = (h + 1) & (SKIN_JHASH - 1);
    }
    return -1;
}

/* Index of the joint's snapshot, taking it if needed.  The original draw calls HSD_JObjSetupMatrix on every joint it reads,
 * so doing it here changes nothing but when. */
static int skin_joint_snap(SkinCtx* c, HSD_JObj* jobj)
{
    unsigned h = hash_ptr(jobj) & (SKIN_JHASH - 1);
    SkinJoint* j;
    while (c->jhash[h].epoch == c->epoch) {
        if (c->jhash[h].jobj == jobj) {
            return (int) c->jhash[h].idx;
        }
        h = (h + 1) & (SKIN_JHASH - 1);
    }
    if (c->n_joints >= SKIN_MAX_JOINTS) {
        return -1;
    }
    HSD_JObjSetupMatrix(jobj);
    j = &c->joints[c->n_joints];
    j->jobj = jobj;
    memcpy(j->mtx, jobj->mtx, sizeof(Mtx));
    j->has_env = jobj->envelopemtx != NULL;
    if (j->has_env) {
        memcpy(j->env, jobj->envelopemtx, sizeof(Mtx));
    }
    j->user_def = (jobj->flags & JOBJ_USER_DEF_MTX) != 0;
    j->stale = 0;
    c->jhash[h].jobj = jobj;
    c->jhash[h].epoch = c->epoch;
    c->jhash[h].idx = c->n_joints;
    return (int) c->n_joints++;
}

/* Describes one envelope PObj as a job.  Returns 0 (job not queued, the draw takes the original path) when anything the
 * original path would assert on or that does not fit is met. */
static int skin_build_job(SkinCtx* c, SkinJob* job, HSD_PObj* pobj, HSD_JObj* owner)
{
    HSD_SList* list;
    const unsigned contrib0 = c->n_contrib;
    int idx;
    int oi, xi = 0;

    memset(job->single, 0, sizeof(job->single));
    memset(job->n, 0, sizeof(job->n));
    memset(job->perf, 0, sizeof(job->perf));
    job->pobj = pobj;
    job->owner = owner;
    job->state = SKIN_PENDING;
    job->skel_joint = 0;
    job->has_pos = 0;

    /* _HSD_mkEnvelopeModelNodeMtx(owner) */
    if (owner->flags & JOBJ_SKELETON_ROOT) {
        job->right_kind = RIGHT_NONE;
    } else {
        HSD_JObj* x = HSD_JObjFindSkeleton(owner);
        if (x == NULL) {
            return 0;
        }
        xi = skin_joint_snap(c, x);
        if (xi < 0) {
            return 0;
        }
        if (x == owner) {
            job->right_kind = RIGHT_INV_ENV;
            if (!c->joints[xi].has_env) {
                return 0;
            }
        } else if (x->flags & JOBJ_SKELETON_ROOT) {
            job->right_kind = RIGHT_INV_CONCAT;
        } else {
            job->right_kind = RIGHT_INV_CONCAT_ENV;
            if (!c->joints[xi].has_env) {
                return 0;
            }
        }
        job->skel_joint = (unsigned short) xi;
    }
    oi = skin_joint_snap(c, owner);
    if (oi < 0) {
        return 0;
    }
    job->owner_joint = (unsigned short) oi;

    for (idx = 0, list = pobj->u.envelope_list; idx < SKIN_MAX_MTX && list; idx++, list = list->next) {
        HSD_Envelope* env = list->data;
        if (env == NULL || env->jobj == NULL) {
            goto fail;
        }
        if (env->weight >= (1.0f - FLT_EPSILON)) {
            int ji = skin_joint_snap(c, env->jobj);
            if (ji < 0 || c->n_contrib >= SKIN_MAX_CONTRIB) {
                goto fail;
            }
            if (job->right_kind != RIGHT_NONE && !c->joints[ji].has_env) {
                goto fail;
            }
            c->contrib[c->n_contrib].joint = (unsigned short) ji;
            c->contrib[c->n_contrib].weight = env->weight;
            c->n_contrib++;
            job->single[idx] = 1;
            job->n[idx] = 1;
        } else {
            int n = 0;
            for (; env != NULL; env = env->next) {
                int ji;
                if (env->jobj == NULL || c->n_contrib >= SKIN_MAX_CONTRIB || n >= 255) {
                    goto fail;
                }
                ji = skin_joint_snap(c, env->jobj);
                if (ji < 0 || !c->joints[ji].has_env) {
                    goto fail;
                }
                c->contrib[c->n_contrib].joint = (unsigned short) ji;
                c->contrib[c->n_contrib].weight = env->weight;
                c->n_contrib++;
                n++;
            }
            job->n[idx] = (unsigned char) n;
            job->perf[idx] = (unsigned char) n;
        }
    }
    job->count = (unsigned char) idx;
    job->contrib_first = (unsigned short) contrib0;
    job->contrib_n = (unsigned short) (c->n_contrib - contrib0);
    return idx > 0;
fail:
    c->n_contrib = contrib0;
    return 0;
}

/* ---- the math (worker or game thread; reads only the snapshot) ----------------------------------------------------------- */
static void skin_compute_world(const SkinCtx* c, const SkinJob* job, Mtx* w)
{
    Mtx rmtx;
    MtxPtr right = NULL;
    const SkinContrib* k = &c->contrib[job->contrib_first];
    int i;

    switch (job->right_kind) {
    case RIGHT_INV_ENV:
        skin_mtx_zero(rmtx);
        MTXInverse((MtxPtr) c->joints[job->skel_joint].env, rmtx);
        right = rmtx;
        break;
    case RIGHT_INV_CONCAT:
        skin_mtx_zero(rmtx);
        HSD_MtxInverseConcat((MtxPtr) c->joints[job->skel_joint].mtx, (MtxPtr) c->joints[job->owner_joint].mtx, rmtx);
        right = rmtx;
        break;
    case RIGHT_INV_CONCAT_ENV: {
        Mtx n;
        const SkinJoint* x = &c->joints[job->skel_joint];
        skin_mtx_concat((MtxPtr) x->mtx, (MtxPtr) x->env, n);
        skin_mtx_zero(rmtx);
        HSD_MtxInverseConcat(n, (MtxPtr) c->joints[job->owner_joint].mtx, rmtx);
        right = rmtx;
        break;
    }
    default:
        break;
    }

    for (i = 0; i < job->count; i++) {
        Mtx acc;
        MtxPtr mtxp;
        if (job->single[i]) {
            const SkinJoint* jt = &c->joints[k->joint];
            k++;
            if (right != NULL) {
                skin_mtx_concat((MtxPtr) jt->mtx, (MtxPtr) jt->env, acc);
                mtxp = acc;
            } else {
                mtxp = (MtxPtr) jt->mtx;
            }
        } else {
            int n;
            skin_mtx_zero(acc);
            for (n = job->n[i]; n > 0; n--, k++) {
                Mtx tmp;
                const SkinJoint* jt = &c->joints[k->joint];
                skin_mtx_concat((MtxPtr) jt->mtx, (MtxPtr) jt->env, tmp);
                skin_mtx_scaled_add(tmp, acc, k->weight);
            }
            mtxp = acc;
        }
        if (right != NULL) {
            skin_mtx_concat(mtxp, right, w[i]);
        } else {
            skin_mtx_copy(mtxp, w[i]);
        }
    }
}

static void skin_apply_view(MtxPtr view, Mtx* w, Mtx* pos, Mtx* nrm, int count)
{
    int i;
    for (i = 0; i < count; i++) {
        skin_mtx_concat(view, w[i], pos[i]);
        HSD_MtxInverseTranspose(pos[i], nrm[i]);
    }
}

static void skin_compute_job(SkinCtx* c, SkinJob* job)
{
    skin_compute_world(c, job, job->w);
    if (c->view_ok) {
        skin_apply_view(c->view, job->w, job->pos, job->nrm, job->count);
        job->has_pos = 1;
    }
}

/* ---- worker -------------------------------------------------------------------------------------------------------------- */
static void skin_run_slot(SkinCtx* c)
{
    const uint64_t t0 = s_ops.now_us();
    unsigned i;
    for (i = 0; i < c->n_jobs; i++) {
        SkinJob* job = &c->jobs[i];
        int expected = SKIN_PENDING;
        if (__atomic_load_n(&c->abort, __ATOMIC_ACQUIRE)) {
            break;
        }
        if (!__atomic_compare_exchange_n(&job->state, &expected, SKIN_WORKING, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            continue;
        }
        skin_compute_job(c, job);
        __atomic_store_n(&job->state, SKIN_DONE, __ATOMIC_RELEASE);
    }
    c->worker_us = s_ops.now_us() - t0;
}

static void skin_worker_main(void* unused)
{
    (void) unused;
    while (s_ops.sleep()) {
        for (;;) {
            const unsigned want = __atomic_load_n(&s_submitted, __ATOMIC_ACQUIRE);
            const unsigned have = s_processed;
            SkinCtx* c;
            if (have == want) {
                break;
            }
            c = &s_ring[have & 1u];
            skin_run_slot(c);
            s_processed = have + 1u;
            __atomic_store_n(&c->busy, 0, __ATOMIC_RELEASE);
        }
    }
}

static int skin_start_thread(void)
{
    if (s_thread_started) {
        return 1;
    }
    if (s_thread_failed) {
        return 0;
    }
    if (!s_ops_set) {
#if SKIN_HAVE_PTHREAD
        s_ops = s_pthread_ops;
        s_ops_set = 1;
#else
        s_thread_failed = 1;
        return 0;
#endif
    }
    if (!skin_alloc_ctx(&s_ring[0]) || !skin_alloc_ctx(&s_ring[1]) || s_ops.start(skin_worker_main, NULL) != 0) {
        s_thread_failed = 1;
        skin_log("skin: worker not started, running the original path");
        return 0;
    }
    s_thread_started = 1;
    return 1;
}

/* ---- prepass (game thread) ----------------------------------------------------------------------------------------------- */
static void skin_add_jobj(SkinCtx* c, HSD_JObj* jobj)
{
    HSD_DObj* dobj;
    HSD_PObj* pobj;

    if (!union_type_dobj(jobj) || (jobj->flags & JOBJ_HIDDEN)) {
        return;
    }
    for (dobj = jobj->u.dobj; dobj; dobj = dobj->next) {
        const int hidden = (dobj->flags & DOBJ_HIDDEN) != 0;
        for (pobj = dobj->pobj; pobj; pobj = pobj->next) {
            unsigned h;
            if (pobj_type(pobj) != POBJ_ENVELOPE || pobj->u.envelope_list == NULL || c->n_jobs >= SKIN_MAX_JOBS) {
                continue;
            }
            if (hidden && !skin_drawn_recently(pobj, jobj)) {
                continue;
            }
            h = hash_pair(pobj, jobj) & (SKIN_PHASH - 1);
            while (c->phash[h].epoch == c->epoch) {
                if (c->phash[h].pobj == pobj && c->phash[h].owner == jobj) {
                    break;
                }
                h = (h + 1) & (SKIN_PHASH - 1);
            }
            if (c->phash[h].epoch == c->epoch) {
                continue; /* already queued */
            }
            if (!skin_build_job(c, &c->jobs[c->n_jobs], pobj, jobj)) {
                continue;
            }
            c->phash[h].pobj = pobj;
            c->phash[h].owner = jobj;
            c->phash[h].idx = c->n_jobs;
            c->phash[h].epoch = c->epoch;
            c->n_jobs++;
        }
    }
}

static void skin_walk(SkinCtx* c, HSD_JObj* jobj)
{
    for (; jobj != NULL; jobj = jobj->next) {
        HSD_JObjSetupMatrix(jobj);
        skin_add_jobj(c, jobj);
        if (jobj->child != NULL) {
            skin_walk(c, jobj->child);
        }
    }
}

void melee_skin_begin_frame(void)
{
    SkinCtx* c;
    unsigned link;

    s_cur = NULL;
    melee_skin_active = 0;
    s_frame_no++;
    if (s_plinks == 0u) {
        skin_default_plinks();
    }
    if (melee_skin_mode() == MELEE_SKIN_OFF) {
        return;
    }
    if (!skin_start_thread()) {
        s_stats.skipped_frames++;
        return;
    }
    c = &s_ring[s_submitted & 1u];
    if (__atomic_load_n(&c->busy, __ATOMIC_ACQUIRE)) {
        /* Its job set from two frames ago is still being worked on: the worker is starved.  Wait a little, then skip. */
        const uint64_t t0 = s_ops.now_us();
        while (__atomic_load_n(&c->busy, __ATOMIC_ACQUIRE)) {
            if (s_ops.now_us() - t0 > SKIN_RING_WAIT_US) {
                s_stats.skipped_frames++;
                return;
            }
        }
    }
    s_stats.worker_us += c->worker_us; /* the previous use of this slot is finished */
    c->worker_us = 0;
    c->abort = 0;
    c->n_jobs = c->n_joints = c->n_contrib = 0;
    if (++s_epoch_ctr == 0u) {
        s_epoch_ctr = 1u;
        int r;
        for (r = 0; r < 2; r++) {
            memset(s_ring[r].jhash, 0, SKIN_JHASH * sizeof(SkinHashJ));
            memset(s_ring[r].phash, 0, SKIN_PHASH * sizeof(SkinHashP));
        }
        memset(s_missed, 0, sizeof(s_missed));
    }
    c->epoch = s_epoch_ctr;

    /* The camera's view first: the jobs apply it themselves. */
    c->view_ok = 0;
    {
        int (*provider)(Mtx) = s_view_provider != NULL ? s_view_provider : Camera_GetSkinView;
        if (provider(c->view)) {
            c->view_ok = 1;
            s_stats.view_published++;
        }
    }

    for (link = 0; link < 32u && link <= HSD_GObjLibInitData.p_link_max; link++) {
        HSD_GObj* gobj;
        if (!(s_plinks & (1u << link))) {
            continue;
        }
        for (gobj = HSD_GObjPLinkHead[link]; gobj != NULL; gobj = gobj->next) {
            if (gobj->obj_kind == HSD_GObj_JObjKind && gobj->hsd_obj != NULL) {
                skin_walk(c, (HSD_JObj*) gobj->hsd_obj);
            }
        }
    }

    if (c->n_jobs == 0u) {
        return;
    }
    s_stats.frames++;
    s_stats.jobs += c->n_jobs;
    __atomic_store_n(&c->busy, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&s_submitted, s_submitted + 1u, __ATOMIC_RELEASE);
    s_cur = c;
    melee_skin_active = 1;
    s_ops.wake();
}

void melee_skin_end_frame(void)
{
    SkinCtx* c = s_cur;
    melee_skin_active = 0;
    s_cur = NULL;
    s_verify_job = NULL;
    if (c != NULL) {
        /* Whatever the worker has not started is not needed any more.  The slot is not waited for: it is only reused the
         * frame after next, and the worker never touches live game memory. */
        __atomic_store_n(&c->abort, 1, __ATOMIC_RELEASE);
    }
    if (melee_skin_mode() != MELEE_SKIN_OFF && s_frame_no % SKIN_LOG_PERIOD == 0u) {
        const MeleeSkinStats* s = &s_stats;
        skin_log("skin[%d]: frames %u jobs %u hit pos %u world %u (worker %u main %u spin %u) miss %u stale %u skip %u view %u"
                 " worker %u us/frame verify %u/%u bad %u",
                 s_mode, s->frames, s->jobs, s->hit_pos, s->hit_world, s->done_by_worker, s->done_by_main, s->spin_timeout,
                 s->miss_not_queued, s->miss_stale, s->skipped_frames, s->view_published,
                 s->frames ? (unsigned) (s->worker_us / s->frames) : 0u, s->verify_cmp - s->verify_bad, s->verify_cmp, s->verify_bad);
    }
}

/* ---- draw side (game thread) --------------------------------------------------------------------------------------------- */
void melee_skin_note_joint_recalc(HSD_JObj* jobj)
{
    SkinCtx* c = s_cur;
    int i;
    if (c == NULL) {
        return;
    }
    i = skin_joint_find(c, jobj);
    if (i >= 0) {
        c->joints[i].stale = 1;
    }
}

static int skin_inputs_unchanged(const SkinCtx* c, const SkinJob* job)
{
    const SkinContrib* k = &c->contrib[job->contrib_first];
    unsigned dep;
    for (dep = 0; dep < 2u + job->contrib_n; dep++) {
        const unsigned ji = dep == 0u ? job->owner_joint : dep == 1u ? job->skel_joint : k[dep - 2u].joint;
        const SkinJoint* j = &c->joints[ji];
        if (dep == 1u && job->right_kind == RIGHT_NONE) {
            continue;
        }
        if (j->stale || HSD_JObjMtxIsDirty(j->jobj)) {
            return 0;
        }
        if (j->user_def && memcmp(j->mtx, j->jobj->mtx, sizeof(Mtx)) != 0) {
            return 0;
        }
    }
    return 1;
}

/* Bounded wait for a job the worker is in the middle of. */
static int skin_spin_while_working(SkinJob* job)
{
    const uint64_t t0 = s_ops.now_us();
    unsigned spins = 0;
    while (__atomic_load_n(&job->state, __ATOMIC_ACQUIRE) == SKIN_WORKING) {
        if ((++spins & 15u) == 0u && s_ops.now_us() - t0 > SKIN_SPIN_LIMIT_US) {
            return 0;
        }
    }
    return 1;
}

int melee_skin_lookup(HSD_PObj* pobj, HSD_JObj* owner, MtxPtr vmtx, MeleeSkinHit* out)
{
    SkinCtx* c = s_cur;
    SkinJob* job;
    unsigned h;
    int state;
    int verify;

    s_verify_job = NULL;
    if (c == NULL) {
        return 0;
    }
    h = hash_pair(pobj, owner) & (SKIN_PHASH - 1);
    for (;;) {
        if (c->phash[h].epoch != c->epoch) {
            s_stats.miss_not_queued++;
            skin_note_drawn(pobj, owner);
            return 0;
        }
        if (c->phash[h].pobj == pobj && c->phash[h].owner == owner) {
            break;
        }
        h = (h + 1) & (SKIN_PHASH - 1);
    }
    job = &c->jobs[c->phash[h].idx];
    skin_note_drawn(pobj, owner); /* keeps a part that is hidden at prepass time queued while it is being drawn */

    if (!skin_inputs_unchanged(c, job)) {
        s_stats.miss_stale++;
        return 0;
    }
    verify = s_mode == MELEE_SKIN_VERIFY;

    state = __atomic_load_n(&job->state, __ATOMIC_ACQUIRE);
    out->count = job->count;
    out->perf = job->perf;
    if (state == SKIN_PENDING) {
        int expected = SKIN_PENDING;
        if (__atomic_compare_exchange_n(&job->state, &expected, SKIN_MAIN, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            /* The worker has not reached it: blend here from the snapshot.  The caller applies the view (verify mode
             * computes it too, to have something to compare). */
            if (verify) {
                skin_compute_job(c, job);
            } else {
                skin_compute_world(c, job, job->w);
            }
            __atomic_store_n(&job->state, SKIN_DONE, __ATOMIC_RELEASE);
            s_stats.done_by_main++;
            goto done;
        }
        state = expected;
    }
    if (state == SKIN_WORKING && !skin_spin_while_working(job)) {
        s_stats.spin_timeout++;
        s_stats.hit_world++;
        memcpy(&s_scratch_job, job, offsetof(SkinJob, state)); /* the inputs only: the worker is writing the outputs */
        skin_compute_world(c, &s_scratch_job, s_scratch_job.w);
        out->world = (const Mtx*) s_scratch_job.w;
        out->pos = out->nrm = NULL;
        return 1;
    }
    s_stats.done_by_worker++;
done:
    out->world = (const Mtx*) job->w;
    if (job->has_pos && memcmp(c->view, vmtx, sizeof(Mtx)) == 0) {
        out->pos = (const Mtx*) job->pos;
        out->nrm = (const Mtx*) job->nrm;
        s_stats.hit_pos++;
        s_verify_pos_ok = 1;
    } else {
        out->pos = out->nrm = NULL;
        s_stats.hit_world++;
        s_verify_pos_ok = 0;
        if (verify) {
            s_stats.verify_view_skip++;
        }
    }
    if (verify) {
        s_verify_job = job;
        s_verify_pobj = pobj;
        s_verify_owner = owner;
    }
    return 1;
}

int melee_skin_verify_pending(void)
{
    return s_verify_job != NULL;
}

static void skin_verify_compare(const char* what, int idx, const float* a, const float* b)
{
    int i;
    s_stats.verify_cmp++;
    if (memcmp(a, b, sizeof(Mtx)) == 0) {
        return;
    }
    s_stats.verify_bad++;
    if (s_verify_logged++ < 32u) {
        for (i = 0; i < 12; i++) {
            uint32_t x, y;
            memcpy(&x, &a[i], 4);
            memcpy(&y, &b[i], 4);
            if (x != y) {
                skin_log("skin VERIFY MISMATCH %s pobj=%p owner=%p mtx=%d elem=%d original=%08x worker=%08x", what,
                         (void*) s_verify_pobj, (void*) s_verify_owner, idx, i, (unsigned) x, (unsigned) y);
                break;
            }
        }
    }
}

void melee_skin_verify(int idx, MtxPtr pos, MtxPtr nrm)
{
    const SkinJob* job = s_verify_job;
    if (job == NULL || !s_verify_pos_ok || idx < 0 || idx >= job->count) {
        return;
    }
    skin_verify_compare("pos", idx, &pos[0][0], &job->pos[idx][0][0]);
    if (nrm != NULL) {
        skin_verify_compare("nrm", idx, &nrm[0][0], &job->nrm[idx][0][0]);
    }
}

#endif /* MELEE_SKIN_WORKER */
