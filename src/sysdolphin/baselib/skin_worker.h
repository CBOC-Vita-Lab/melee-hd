#ifndef SYSDOLPHIN_BASELIB_SKIN_WORKER_H
#define SYSDOLPHIN_BASELIB_SKIN_WORKER_H

/* Envelope (skin) matrix blending off the game thread.  Design, threading and fallbacks: docs/SKIN_WORKER.md.
 *
 * Frame protocol (game thread):
 *   melee_skin_begin_frame()   before the draw walk: sets up every skinned model's joints, snapshots what the jobs read,
 *                              publishes the camera's view matrix, queues one job per envelope PObj and wakes the worker
 *   ... draw walk ...          HSD_PObjDisp -> SetupEnvelopeModelMtx asks melee_skin_lookup() for each envelope PObj
 *   melee_skin_end_frame()     after the draw walk
 * The worker only ever reads the snapshot, never live game objects, so the game thread may keep changing joints while it runs.
 * A job whose joints changed after the snapshot is not used (the draw takes the original path). */
#include <dolphin/mtx.h>
#include <sysdolphin/baselib/forward.h>

#include "skin_worker_ops.h"

#if defined(TARGET_PC) && !defined(MELEE_NO_SKIN_WORKER)
#define MELEE_SKIN_WORKER 1

enum {
    MELEE_SKIN_OFF = 0,
    MELEE_SKIN_ON = 1,
    MELEE_SKIN_VERIFY = 2,
};

typedef struct MeleeSkinHit {
    int count;         /* envelope matrices of the PObj (<= 10) */
    const Mtx* world;  /* blended model-to-world matrices (always valid on a hit) */
    const Mtx* pos;    /* view * world, or NULL when the draw's view differs from the published one */
    const Mtx* nrm;    /* inverse transpose of pos (valid with pos) */
    const unsigned char* perf; /* HSD_PerfCountEnvelopeBlending argument per matrix */
} MeleeSkinHit;

typedef struct MeleeSkinStats {
    unsigned frames;          /* frames with a submitted job set */
    unsigned jobs;            /* jobs queued */
    unsigned hit_pos;         /* lookups served with view-applied matrices (pos/nrm from the worker) */
    unsigned hit_world;       /* lookups served with world matrices only (view differed or no view) */
    unsigned done_by_worker;  /* hits whose blend was done by the worker */
    unsigned done_by_main;    /* hits the game thread blended itself from the snapshot (job not started) */
    unsigned spin_timeout;    /* worker was mid-job and did not finish in time; blended privately */
    unsigned miss_not_queued; /* envelope PObj drawn that had no job */
    unsigned miss_stale;      /* job's joints changed after the snapshot */
    unsigned skipped_frames;  /* frames without a worker (ring slot still busy, queue overflow, no thread) */
    unsigned view_published;  /* frames in which the camera view could be predicted */
    unsigned verify_cmp;      /* verify mode: matrices compared */
    unsigned verify_bad;      /* verify mode: matrices that differ in any bit */
    unsigned verify_view_skip;/* verify mode: lookups whose view differed (pos not comparable) */
    unsigned long long worker_us; /* time the worker spent blending, summed over frames */
} MeleeSkinStats;

/* Game thread */
void melee_skin_begin_frame(void);
void melee_skin_end_frame(void);
int melee_skin_mode(void);
/* 1 = hit, *out filled (valid until melee_skin_end_frame).  vmtx is the view matrix the draw uses. */
int melee_skin_lookup(HSD_PObj* pobj, HSD_JObj* owner, MtxPtr vmtx, MeleeSkinHit* out);
/* Verify mode: the original path hands over the matrices it computed for envelope matrix idx of the PObj of the last lookup.
 * nrm may be NULL (the draw does not use normals). */
void melee_skin_verify(int idx, MtxPtr pos, MtxPtr nrm);
/* 1 when the last lookup was a verify-mode hit (the caller must run the original path and report to melee_skin_verify). */
int melee_skin_verify_pending(void);

const MeleeSkinStats* melee_skin_stats(void);
void melee_skin_stats_reset(void);

/* Camera view used to pre-apply the view matrix: returns 1 and the view of the camera that draws the fighters.  Default:
 * Camera_GetSkinView (cm/camera.c).  Tests replace it. */
void melee_skin_set_view_provider(int (*fn)(Mtx out));
/* GObj p_link bit mask of the models to pre-blend: bit n = p_link n.  Default 1<<8 (fighters).  MELEE_SKIN_PLINKS=<hex> too. */
void melee_skin_set_plink_mask(unsigned mask);

/* Hook of HSD_JObjSetupMatrixSub: a joint's matrix is being rebuilt. */
extern volatile int melee_skin_active;
void melee_skin_note_joint_recalc(HSD_JObj* jobj);
static inline void melee_skin_joint_hook(HSD_JObj* jobj)
{
    if (melee_skin_active) {
        melee_skin_note_joint_recalc(jobj);
    }
}
#endif /* TARGET_PC */

#endif
