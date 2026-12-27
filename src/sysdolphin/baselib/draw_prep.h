#ifndef SYSDOLPHIN_BASELIB_DRAW_PREP_H
#define SYSDOLPHIN_BASELIB_DRAW_PREP_H

/* Skinned models' matrix palettes made ahead of the draw walk by another core (MELEE_DPREP).  Design, hand-over and proof: docs/DRAW_PREP.md.
 *
 *   game thread                                       worker (core 3's fighter worker, idle during the draw)
 *   hsd_dprep_begin(): last picture's draw list is
 *     this picture's plan; publishes the cameras and   for each job of the plan: read the joints and the envelope list in the
 *     wakes the worker                                   HSD tree, write the finished HSDN_DRAW_POBJ packet, state[i] = ready
 *   draw walk: per envelope PObj hsd_dprep_take():
 *     ready and nothing changed -> emit its token
 *     otherwise                 -> the original code, at once (never waits)
 *   hsd_dprep_end(): the worker has left the tree before the next simulation tick
 *
 * The game thread builds no job snapshots: the plan is the list of (PObj, owner) pairs it drew last time, kept while drawing.  The worker only
 * READS game objects.  It works from what the simulation left, so a result counts only if no joint of that model was rebuilt or marked dirty
 * since begin (or only after it was finished): jobj.c reports every such write and every tree edit through the hooks below. */
#include <stdint.h>

#include <dolphin/mtx.h>
#include <sysdolphin/baselib/forward.h>
#include <sysdolphin/baselib/jobj.h>

#if (defined(TARGET_VITA) || defined(MELEE_HOST32)) && !defined(MELEE_NO_DPREP)
#define MELEE_DPREP 1
#endif

#ifdef MELEE_DPREP
enum { HSD_DPREP_OFF = 0, HSD_DPREP_ON = 1, HSD_DPREP_VERIFY = 2, HSD_DPREP_FORCE = 3 };

/* Kept in the PObj's native cache (pobj.c): where the PObj stands in the plan and in the list being recorded.  Zeroed at allocation. */
typedef struct HsdDPrepRef {
    uint32_t rec_seq;    /* picture it was recorded in last */
    uint32_t plan_seq;   /* picture plan_idx belongs to */
    uint16_t rec_first, rec_last;
    uint16_t plan_idx;   /* the plan's next job for this PObj (one drawn twice has two) */
    uint16_t pad;
    HSD_JObj* root;      /* top of the owner's tree, valid while topo is current */
    HSD_JObj* root_of;
    uint32_t topo;
} HsdDPrepRef;

typedef struct HsdDPrepStats {
    uint32_t pictures;   /* pictures with a plan */
    uint32_t jobs;       /* jobs planned */
    uint32_t served;     /* packets the worker made and the draw used as they are */
    uint32_t copied;     /* the same, copied (stream segment changed since, or no threaded stream) */
    uint32_t patched;    /* served ones whose header words had to be corrected */
    uint32_t late;       /* the worker had not finished the job: original path */
    uint32_t stale;      /* a joint of the model was written during the walk: original path */
    uint32_t view;       /* the draw's view was not the published one: original path */
    uint32_t declined;   /* the worker refused the job (dirty joint, user matrix, joints of two trees, changed list) */
    uint32_t dirty;      /* ... of those, because a joint was dirty when the walk began */
    uint32_t cleaned;    /* joints rebuilt at begin for draws that were refused for a dirty joint last time (hair, capes: dirty after every tick) */
    uint32_t unplanned;  /* drawn, not in the plan */
    uint32_t quiesce;    /* the worker had to be stopped in the middle of a walk (tree edit, segment reuse) */
    uint32_t verify_cmp, verify_bad;
    uint32_t worker_us;  /* worker time, summed over the pictures */
    uint32_t join_us;    /* time the game thread waited for it at the end of the walk (or at a stop), summed */
} HsdDPrepStats;

/* ---- game thread, once a picture (gmscene.c) ---- */
void hsd_dprep_begin(void);
void hsd_dprep_end(void);
/* The game state was replaced under the renderer (rollback): forget the plan. */
void hsd_dprep_forget(void);

/* ---- game thread, per envelope PObj (pobj.c) ---- */
extern int g_hsd_dprep_on;     /* this picture records (and maybe serves) */
/* Looks the PObj up in the plan.  1: *out is the finished packet of *count matrices (mode VERIFY: to be compared).  0: draw it the original way.
 * Call once per draw, before hsd_dprep_note(). */
int hsd_dprep_take(HsdDPrepRef* ref, HSD_PObj* pobj, HSD_JObj* owner, MtxPtr vmtx, int need_nrm, const void** out, int* count);
/* Puts the packet of the last successful take into the stream; hdr = the 16 header bytes this draw needs.  0: could not (draw the original way). */
int hsd_dprep_emit(const uint32_t hdr[4]);
/* Records the draw for the next picture's plan. */
void hsd_dprep_note(HsdDPrepRef* ref, HSD_PObj* pobj, HSD_JObj* owner, int count, int need_nrm, const uint32_t hdr[4]);
/* The PObj goes away. */
void hsd_dprep_release(HsdDPrepRef* ref, HSD_PObj* pobj);
int hsd_dprep_mode(void);
void hsd_dprep_verify(const void* want, const void* got, uint32_t bytes, HSD_PObj* pobj);
const HsdDPrepStats* hsd_dprep_stats(void);

/* ---- hooks of jobj.c ----
 * joint_hook: a joint is about to be marked dirty or to change a flag a palette depends on: nothing made for its model counts any more.
 * rebuild_hook: a joint's matrix is about to be rebuilt.  If it was dirty, no finished job has read it (the worker refuses a dirty joint), so
 * what is finished still counts; what is not may read it while it is written and does not.
 * tree_hook: a tree is about to change shape or lose a node: the worker has to be out of all of them. */
extern int g_hsd_dprep_live;   /* the worker may be reading the trees; only the game thread writes and reads it */
extern uint32_t g_hsd_dprep_topo;
void hsd_dprep_joint_touched(HSD_JObj* jobj, int rebuilt_dirty);
void hsd_dprep_tree_touched(void);
static inline void hsd_dprep_joint_hook(HSD_JObj* jobj)
{
    if (__builtin_expect(g_hsd_dprep_live, 0)) {
        hsd_dprep_joint_touched(jobj, 0);
    }
}
static inline void hsd_dprep_rebuild_hook(HSD_JObj* jobj)
{
    if (__builtin_expect(g_hsd_dprep_live, 0)) {
        hsd_dprep_joint_touched(jobj, (jobj->flags & JOBJ_MTX_DIRTY) != 0);
    }
}
static inline void hsd_dprep_tree_hook(void)
{
    g_hsd_dprep_topo++;
    if (__builtin_expect(g_hsd_dprep_live, 0)) {
        hsd_dprep_tree_touched();
    }
}

/* ---- what the game tells it at begin (gm/gmdrawprep.c; tests replace it) ---- */
typedef struct HsdDPrepViews {
    int cams;
    struct {
        HSD_CObj* cobj;
        Mtx view;
    } cam[2];                  /* cameras whose view matrix is already known */
    int shakes;
    struct {
        HSD_JObj* root;        /* model drawn with a shake offset */
        Mtx view[2];           /* its view for each camera */
    } shake[8];
} HsdDPrepViews;
void hsd_dprep_set_views(void (*fn)(HsdDPrepViews* out));

/* ---- the kernel (pobj.c): the palette of one envelope PObj, only reading the trees. out = count * 12 position floats, then count * 9 normal
 * floats. Returns 0 when a joint is not clean (*why = 1), or anything else keeps it from being exactly what the draw would make (2). */
struct HsdDPrepScratch;
/* Game thread, before the worker starts: rebuilds the dirty joints this PObj's draw would rebuild.  Returns how many. */
int hsd_PObjPrepClean(HSD_PObj* pobj, HSD_JObj* owner);
struct HsdDPrepScratch* hsd_PObjPrepScratch(void);   /* game thread, once */
void hsd_PObjPrepStart(struct HsdDPrepScratch* s);     /* worker, at the start of a picture */
int hsd_PObjPrepPalette(struct HsdDPrepScratch* s, const HSD_PObj* pobj, HSD_JObj* owner, HSD_JObj* root, MtxPtr vmtx, int count, int need_nrm,
                        float* out, int* why);
#else
#define hsd_dprep_joint_hook(jobj) ((void) 0)
#define hsd_dprep_rebuild_hook(jobj) ((void) 0)
#define hsd_dprep_tree_hook() ((void) 0)
#endif

#endif
