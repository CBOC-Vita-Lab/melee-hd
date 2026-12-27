/* Draw prep test (docs/DRAW_PREP.md), no disc.  The REAL draw path of pobj.c (HSD_PObjDisp, native packets), the real draw_prep.c, the real
 * worker of core3_anim.c and the real matrix code draw synthetic fighters.  Every picture is drawn twice: with MELEE_DPREP off and with the
 * worker, from the same joints.  The two packet streams must be the same bytes in the same order.
 *
 * In between the test does what the game does to the trees between and during draw walks: poses, dirty joints that the draw rebuilds, joints
 * dirtied in the middle of a walk, a part hidden or drawn twice, a second camera, shaken views, PObjs that go away, stream segments that
 * change in the middle of a walk.  Build and run: host/tests/run_draw_prep_test.sh [x64|x64-tsan|armhf|all] */
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#include <sysdolphin/baselib/pobj.c> /* the real thing, with its statics */
#include <sysdolphin/baselib/cobj.h>
#include <sysdolphin/baselib/dobj.h>

#include "../../platforms/vita-hd/src/core3_anim.h"

/* ---- the native stream (sdk-gx/port/gx_fifo_gc.c), reduced to what matters here: two segments, tokens, the epoch, the reuse hook --------- */
#define SEG_BYTES (256u * 1024u)
static uint8_t* g_seg[2];
static uint32_t g_segpos[2], g_epoch = 1;
static int g_cur, g_threaded = 1;
static void (*g_seghook)(int);
static uint32_t g_token[4096];
static int g_ntoken;
static uint8_t* g_stream;   /* what the front end would have read: the packets in token order */
static size_t g_nstream;
static int g_switch_at = -1; /* change the segment before the n-th emit of this picture */

static void consume(uint32_t tok)
{
    const uint8_t* p = g_seg[tok >> 31] + (tok & 0x7FFFFFFFu);
    const HsdNativePktHdr* h = (const HsdNativePktHdr*) p;
    if (h->tag != HSDN_DRAW_POBJ) return; /* (a PObj's first draw also uploads its mesh, in whichever run comes first) */
    memcpy(g_stream + g_nstream, p, h->bytes);
    g_nstream += h->bytes;
}
static void consume_all(void)
{
    int i;
    for (i = 0; i < g_ntoken; i++) consume(g_token[i]);
    g_ntoken = 0;
}
static void seg_switch(void)
{
    const int n = g_cur ^ 1;
    if (g_seghook) g_seghook(n);
    consume_all(); /* (gxglue_pipe_acquire: the front end is done with it) */
    memset(g_seg[n], 0xEE, SEG_BYTES); /* whoever still reads or writes there shows */
    g_segpos[n] = 0;
    g_cur = n;
    if (++g_epoch == 0) g_epoch = 1;
}
int __PortGXHsdnMode(void) { return 2; }
int __PortGXHsdnReady(void) { return 1; }
void* __PortGXHsdnAlloc(uint32_t bytes, uint32_t* tok)
{
    uint8_t* p;
    bytes = (bytes + 3u) & ~3u;
    if (g_segpos[g_cur] + bytes > SEG_BYTES) seg_switch();
    p = g_seg[g_cur] + g_segpos[g_cur];
    *tok = ((uint32_t) g_cur << 31) | g_segpos[g_cur];
    g_segpos[g_cur] += bytes;
    return p;
}
static void maybe_switch(void)
{
    if (g_switch_at >= 0 && g_switch_at-- == 0) seg_switch();
}
void __PortGXHsdnEmit(uint32_t tok)
{
    g_token[g_ntoken++] = tok;
    if (g_ntoken == 4096) { printf("token table full\n"); exit(2); }
}
uint32_t __PortGXHsdnEpoch(void) { return g_threaded ? g_epoch : 0; }
void __PortGXHsdnSetSegHook(void (*fn)(int)) { g_seghook = fn; }
int __PortGXHsdnEmitOwn(uint32_t tok, uint32_t bytes, uint32_t epoch, void* pkt, const uint32_t had[4], const uint32_t want[4])
{
    (void) bytes;
    maybe_switch();
    if (epoch != g_epoch) return 0;
    if (memcmp(had, want, 16) != 0) memcpy(pkt, want, 16);
    __PortGXHsdnEmit(tok);
    return 1;
}
uint32_t __PortGXHsdnAllocBufHandle(void) { static uint32_t n; return ++n; }
void __PortGXHsdnFreeBufHandle(uint32_t h) { (void) h; }

/* ---- stand-ins for the rest of the game -------------------------------------------------------------------------------------------------- */
HsdMobjCache* g_hsdn_active_mc;
struct HSD_MObj* g_hsdn_active_mobj;
uint8_t g_hsdn_need_raw_sync;
static HsdMobjCache g_mc;
extern u32 g_hsdn_jobj_mtx_gen;
u32 g_hsdn_jobj_mtx_gen = 1;
HSD_PerfStat HSD_PerfCurrentStat, HSD_PerfLastStat;
static HSD_JObj* g_current;
static HSD_CObj g_cobj[2];
static HSD_CObj* g_curcam = &g_cobj[0];
HSD_JObj* HSD_JObjGetCurrent(void) { return g_current; }
HSD_CObj* HSD_CObjGetCurrent(void) { return g_curcam; }
unsigned pc_vtx_array_size(const void* p) { (void) p; return 64; }
int melee_cfg_int(const char* key, int fallback) { (void) key; return fallback; }
void OSReport(const char* f, ...) { (void) f; }
volatile unsigned melee_ab_gen = 1;
/* the real one runs the class's make_mtx: here a rebuilt joint gets the matrix the test has put aside for it */
#define NJ 40
typedef struct Joint { HSD_JObj j; Mtx next; } Joint;
void HSD_JObjSetupMatrixSub(HSD_JObj* j)
{
    HSD_JObjSetupMatrix(j->parent);
    hsd_dprep_rebuild_hook(j);
    memcpy(j->mtx, ((Joint*) j)->next, sizeof(Mtx));
    j->flags &= ~JOBJ_MTX_DIRTY;
    g_hsdn_jobj_mtx_gen++;
}
static void mark_dirty(HSD_JObj* j) /* HSD_JObjSetMtxDirtySub for one joint */
{
    hsd_dprep_joint_hook(j);
    j->flags |= JOBJ_MTX_DIRTY;
}

static void mark_tree(HSD_JObj* j) /* the whole of HSD_JObjSetMtxDirtySub */
{
    HSD_JObj* c;
    j->flags |= JOBJ_MTX_DIRTY;
    for (c = j->child; c; c = c->next) mark_tree(c);
}

/* ---- random ------------------------------------------------------------------------------------------------------------------------------- */
static uint32_t rs = 0x2468ACEu;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
static float rf(float lo, float hi) { return lo + (hi - lo) * ((float) (rnd() & 0xFFFFFF) / 16777215.0f); }
static void rand_mtx(Mtx m)
{
    float q[4], n = 0.0f, s = (rnd() % 3) ? 1.0f : rf(0.5f, 2.0f);
    int i;
    for (i = 0; i < 4; i++) { q[i] = rf(-1.0f, 1.0f); n += q[i] * q[i]; }
    n = 1.0f / sqrtf(n);
    for (i = 0; i < 4; i++) q[i] *= n;
    m[0][0] = s * (1 - 2 * (q[2] * q[2] + q[3] * q[3])); m[0][1] = s * 2 * (q[1] * q[2] - q[0] * q[3]); m[0][2] = s * 2 * (q[1] * q[3] + q[0] * q[2]);
    m[1][0] = s * 2 * (q[1] * q[2] + q[0] * q[3]); m[1][1] = s * (1 - 2 * (q[1] * q[1] + q[3] * q[3])); m[1][2] = s * 2 * (q[2] * q[3] - q[0] * q[1]);
    m[2][0] = s * 2 * (q[1] * q[3] - q[0] * q[2]); m[2][1] = s * 2 * (q[2] * q[3] + q[0] * q[1]); m[2][2] = s * (1 - 2 * (q[1] * q[1] + q[2] * q[2]));
    if (rnd() % 5 == 0) { m[1][0] *= 1.5f; m[1][1] *= 1.5f; m[1][2] *= 1.5f; } /* not uniform: the inverse-transpose branch */
    m[0][3] = rf(-50, 50); m[1][3] = rf(-50, 50); m[2][3] = rf(-50, 50);
}
static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); if (fails > 20) exit(1); } } while (0)

/* ---- models --------------------------------------------------------------------------------------------------------------------------------- */
#define NMODEL 4
#define MAXMESH 400
static Joint g_joint[NMODEL][NJ];
typedef struct Mesh { HSD_JObj* owner; HSD_PObj* pobj; int model, twice, hidden, gone; } Mesh;
static Mesh g_mesh[MAXMESH];
static int g_nmesh;
static HSD_VtxDescList g_verts[2];
static uint8_t g_dl[64] __attribute__((aligned(32)));

static HSD_SList* mk_envelopes(int m, int n)
{
    HSD_SList *head = NULL, **tail = &head;
    int i;
    for (i = 0; i < n; i++) {
        HSD_Envelope* e = calloc(1, sizeof(HSD_Envelope));
        HSD_SList* s = calloc(1, sizeof(HSD_SList));
        e->jobj = &g_joint[m][rnd() % NJ].j;
        if (rnd() % 3 == 0) {
            e->weight = 1.0f;
        } else {
            int nb = 2 + rnd() % 3, k;
            float rem = 1.0f;
            HSD_Envelope* cur = e;
            for (k = 0; k < nb; k++) {
                cur->jobj = &g_joint[m][rnd() % NJ].j;
                cur->weight = k == nb - 1 ? rem : rf(0.05f, 0.5f) * rem;
                rem -= cur->weight;
                if (k < nb - 1) { cur->next = calloc(1, sizeof(HSD_Envelope)); cur = cur->next; }
            }
        }
        s->data = e;
        *tail = s;
        tail = &s->next;
    }
    return head;
}
static HSD_PObj* mk_pobj(int m)
{
    HSD_PObj* p = calloc(1, sizeof(HSD_PObj));
    p->parent.class_info = (HSD_ClassInfo*) &hsdPObj;
    p->flags = POBJ_ENVELOPE | (rnd() & 1 ? POBJ_CULLBACK : 0);
    p->verts = g_verts;
    p->n_display = 1;
    p->display = g_dl;
    p->u.envelope_list = mk_envelopes(m, 1 + rnd() % 10);
    return p;
}
static void build_models(void)
{
    int m, i;
    hsdPObj.setup_mtx = PObjSetupMtx;
    g_verts[0].attr = GX_VA_PNMTXIDX;
    g_verts[0].attr_type = GX_DIRECT;
    g_verts[1].attr = GX_VA_NULL;
    g_dl[0] = 0x90; g_dl[1] = 0; g_dl[2] = 3; /* one triangle of one-byte vertices */
    for (m = 0; m < NMODEL; m++) {
        for (i = 0; i < NJ; i++) {
            HSD_JObj* j = &g_joint[m][i].j;
            j->flags = JOBJ_LIGHTING | (i == 0 ? JOBJ_SKELETON_ROOT | JOBJ_SKELETON : i % 3 ? JOBJ_SKELETON : 0);
            j->envelopemtx = calloc(1, sizeof(Mtx));
            rand_mtx(j->mtx);
            rand_mtx(j->envelopemtx);
            j->parent = i ? &g_joint[m][rnd() % i].j : NULL;
            if (i) { j->next = j->parent->child; j->parent->child = j; }
            if (i % 3 != 2) {
                int np = 1 + rnd() % 3, k;
                for (k = 0; k < np; k++) {
                    Mesh* me = &g_mesh[g_nmesh++];
                    me->owner = j;
                    me->model = m;
                    me->pobj = mk_pobj(m);
                    me->twice = rnd() % 20 == 0;
                }
            }
        }
    }
}

/* ---- one picture ------------------------------------------------------------------------------------------------------------------------------- */
static Mtx g_view[2], g_shake[NMODEL][2];
static int g_shaking[NMODEL], g_cams, g_lie; /* g_lie: announce another view than the one drawn with */
static void views(HsdDPrepViews* v)
{
    int m, c;
    v->cams = g_cams;
    for (c = 0; c < g_cams; c++) {
        v->cam[c].cobj = &g_cobj[c];
        memcpy(v->cam[c].view, g_view[c], sizeof(Mtx));
        if (g_lie) v->cam[c].view[1][3] += 1.0f;
    }
    v->shakes = 0;
    for (m = 0; m < NMODEL; m++) {
        if (g_shaking[m]) {
            v->shake[v->shakes].root = &g_joint[m][0].j;
            for (c = 0; c < g_cams; c++) {
                memcpy(v->shake[v->shakes].view[c], g_shake[m][c], sizeof(Mtx));
                if (g_lie) v->shake[v->shakes].view[c][0][3] += 1.0f;
            }
            v->shakes++;
        }
    }
}

typedef struct DirtyEvent { int at, model, joint; } DirtyEvent; /* before mesh `at` of the walk: dirty that joint */
static DirtyEvent g_ev[8];
static int g_nev, g_pause_us;

static void draw_all(void)
{
    int c, i, k, e, n = 0;
    for (c = g_cams - 1; c >= 0; c--) { /* (the reflection first, as in the game) */
        g_curcam = &g_cobj[c];
        for (i = 0; i < g_nmesh; i++, n++) {
            Mesh* me = &g_mesh[i];
            MtxPtr v = g_shaking[me->model] ? g_shake[me->model][c] : g_view[c];
            Mtx pmtx;
            for (e = 0; e < g_nev; e++) {
                if (g_ev[e].at == n) mark_dirty(&g_joint[g_ev[e].model][g_ev[e].joint].j);
            }
            if (me->hidden || me->gone) continue;
            if (c == 1 && i % 3) continue; /* (another set of parts in the reflection) */
            if (g_pause_us && i % 40 == 0) usleep(g_pause_us);
            g_mc.mobj_handle = 1 + (uint32_t) (i + (rnd() % 64 == 0)); /* now and then another material than last time */
            g_hsdn_active_mc = &g_mc;
            g_current = me->owner;
            HSD_JObjSetupMatrix(me->owner);
            MTXConcat(v, me->owner->mtx, pmtx);
            for (k = 0; k <= me->twice; k++) HSD_PObjDisp(me->pobj, v, pmtx, i % 7 == 0 ? 0x4000000u : 0u);
        }
    }
}

static void joints_save(Joint* o) { memcpy(o, g_joint, sizeof(g_joint)); }
static void joints_load(const Joint* o) { memcpy(g_joint, o, sizeof(g_joint)); }

static uint8_t *s_a, *s_b;
static Joint s_joints[NMODEL * NJ];
static unsigned long g_packets;

static void picture(int f, const char* what)
{
    const uint32_t seed = rs;
    size_t na;
    int sw = g_switch_at;
    joints_save(s_joints);

    /* the original path (the plan of the other path is not touched: g_hsd_dprep_on is 0) */
    g_switch_at = -1;
    g_nstream = 0; g_stream = s_a;
    draw_all();
    consume_all();
    na = g_nstream;

    joints_load(s_joints);
    g_hsdn_jobj_mtx_gen++;
    rs = seed;
    g_switch_at = sw;
    g_nstream = 0; g_stream = s_b;
    hsd_dprep_begin();
    draw_all();
    hsd_dprep_end();
    consume_all();
    CHECK(na == g_nstream && memcmp(s_a, s_b, na) == 0, "%s, picture %d: the streams differ (%zu / %zu bytes)", what, f, na, g_nstream);
    CHECK(!g_hsd_dprep_live, "still live");
    g_packets += (unsigned long) g_nmesh;
}

static void pose(int all) /* what a simulation tick leaves: new matrices, clean */
{
    int m, i;
    g_hsdn_jobj_mtx_gen++;
    for (m = 0; m < NMODEL; m++)
        for (i = 0; i < NJ; i++) {
            if (all || rnd() % 4 == 0) rand_mtx(g_joint[m][i].j.mtx);
            rand_mtx(g_joint[m][i].next);
        }
    for (i = 0; i < 2; i++) rand_mtx(g_view[i]);
    for (m = 0; m < NMODEL; m++) {
        g_shaking[m] = rnd() % 5 == 0;
        for (i = 0; i < 2; i++) { Mtx t; PSMTXIdentity(t); t[0][3] = 0.3f; t[1][3] = -0.2f; PSMTXConcat(g_view[i], t, g_shake[m][i]); }
    }
}

static HsdDPrepStats s_last;
static void report(const char* what)
{
    const HsdDPrepStats* s = hsd_dprep_stats();
    printf("%-34s pictures %4u jobs %6u served %6u copied %6u patched %5u late %5u stale %5u view %5u refused %5u (dirty %5u) unplanned %5u stopped %3u cleaned %4u\n",
           what, s->pictures - s_last.pictures, s->jobs - s_last.jobs, s->served - s_last.served, s->copied - s_last.copied, s->patched - s_last.patched,
           s->late - s_last.late, s->stale - s_last.stale, s->view - s_last.view, s->declined - s_last.declined, s->dirty - s_last.dirty,
           s->unplanned - s_last.unplanned, s->quiesce - s_last.quiesce, s->cleaned - s_last.cleaned);
    s_last = *s;
}
#define D(field) (hsd_dprep_stats()->field - s_last.field)

int main(void)
{
    const int n_env = getenv("DPREP_TEST_N") ? atoi(getenv("DPREP_TEST_N")) : 200;
    const int N = n_env < 4 ? 4 : n_env;
    int f, i;
    for (i = 0; i < 2; i++) g_seg[i] = aligned_alloc(32, SEG_BYTES);
    s_a = malloc(8u << 20);
    s_b = malloc(8u << 20);
    build_models();
    hsd_dprep_set_views(views);
    g_mc.has_nrm_tex = 0;
    printf("%d models, %d skinned PObjs\n", NMODEL, g_nmesh);

    /* 0. off: nothing starts */
    setenv("MELEE_DPREP", "0", 1);
    g_cams = 1;
    for (f = 0; f < 5; f++) { pose(1); picture(f, "off"); }
    CHECK(hsd_dprep_stats()->pictures == 0, "switched off, but it ran");

    setenv("MELEE_DPREP", "1", 1);
    melee_ab_gen++;
    /* 1. clean joints, the worker given time: almost everything is served from its own packets */
    g_pause_us = 1500;
    for (f = 0; f < N; f++) { pose(f & 1); picture(f, "clean"); }
    CHECK(D(served) > 0, "nothing served"); /* (how many depends on how busy this computer is; the streams must not) */
    CHECK(D(stale) == 0 && D(view) == 0 && D(declined) == 0, "refused without a reason");
    report("clean, worker ahead");
    /* 2. back to back: the draw overtakes the worker */
    g_pause_us = 0;
    for (f = 0; f < 10 * N; f++) { pose(f & 1); picture(f, "race"); }
    report("race");
    /* 3. two cameras */
    g_cams = 2;
    for (f = 0; f < 4 * N; f++) { pose(1); g_pause_us = f % 4 ? 0 : 500; picture(f, "two cameras"); }
    CHECK(D(served) > 0 && D(view) <= (unsigned) g_nmesh, "second camera"); /* (only the picture it appears in was planned without it) */
    report("two cameras");
    /* 4. joints dirty when the walk begins, joints dirtied during it (the draw rebuilds them with a new matrix) */
    for (f = 0; f < 10 * N; f++) {
        pose(1);
        g_pause_us = f % 5 ? 0 : 300;
        for (i = rnd() % 4; i > 0; i--) g_joint[rnd() % NMODEL][rnd() % NJ].j.flags |= JOBJ_MTX_DIRTY;
        g_nev = rnd() % 4;
        for (i = 0; i < g_nev; i++) { g_ev[i].at = rnd() % (g_nmesh * g_cams); g_ev[i].model = rnd() % NMODEL; g_ev[i].joint = rnd() % NJ; }
        picture(f, "dirty joints");
        for (i = 0; i < NMODEL * NJ; i++) g_joint[0][i].j.flags &= ~JOBJ_MTX_DIRTY;
    }
    CHECK(D(stale) > 0 && D(dirty) > 0 && D(served) > 0, "dirty joints: stale %u dirty %u", D(stale), D(dirty));
    g_nev = 0;
    report("dirty joints");
    /* 4b. dirty joints the simulation left, worker ahead: only the jobs that read one are lost */
    g_pause_us = 1500;
    for (f = 0; f < N; f++) {
        pose(1);
        for (i = 0; i < 3; i++) g_joint[rnd() % NMODEL][rnd() % NJ].j.flags |= JOBJ_MTX_DIRTY;
        picture(f, "left dirty");
        for (i = 0; i < NMODEL * NJ; i++) g_joint[0][i].j.flags &= ~JOBJ_MTX_DIRTY;
    }
    CHECK(D(dirty) > 0 && D(served) > 0, "left dirty: dirty %u served %u", D(dirty), D(served));
    report("left dirty, worker ahead");
    /* 4c. the same joints every time, like hair and capes after each tick: cleaned before the hand-over, so nothing is refused any more */
    for (f = 0; f < N + 3; f++) {
        pose(1);
        for (i = 0; i < NMODEL; i++) { mark_tree(&g_joint[i][7].j); mark_tree(&g_joint[i][8].j); }
        if (f == 3) report("hair (first pictures)");
        picture(f, "hair");
        for (i = 0; i < NMODEL * NJ; i++) g_joint[0][i].j.flags &= ~JOBJ_MTX_DIRTY;
    }
    CHECK(D(declined) == 0 && D(stale) == 0 && D(cleaned) > 0, "hair: refused %u stale %u cleaned %u", D(declined), D(stale), D(cleaned));
    report("hair");
    /* 5. parts hidden and shown, PObjs released and replaced (between and, as the draw would see it, during pictures) */
    for (f = 0; f < 4 * N; f++) {
        pose(1);
        for (i = 0; i < 6; i++) g_mesh[rnd() % g_nmesh].hidden ^= 1;
        if (f % 3 == 0) {
            Mesh* me = &g_mesh[rnd() % g_nmesh];
            hsdn_pobj_release_cache(me->pobj);
            memset(me->pobj, 0xDD, sizeof(HSD_PObj)); /* its memory is anybody's now */
            me->pobj = mk_pobj(me->model);
        }
        g_pause_us = f % 4 ? 0 : 300;
        picture(f, "parts");
    }
    report("parts hidden, PObjs replaced");
    /* 6. wrong view announced: never used */
    g_lie = 1;
    g_pause_us = 0;
    for (f = 0; f < N; f++) { pose(1); picture(f, "wrong view"); }
    CHECK(D(served) == 0, "served with a wrong view");
    g_lie = 0;
    report("wrong view");
    /* 7. the stream changes its segment in the middle of a walk, once or (small segments) several times */
    for (f = 0; f < 4 * N; f++) {
        pose(1);
        g_pause_us = f % 4 ? 0 : 300;
        if (f % 2) g_switch_at = rnd() % (g_nmesh * 2);
        picture(f, "segment change");
    }
    g_switch_at = -1;
    CHECK(D(copied) > 0, "no copy after a segment change");
    report("segment changes");
    /* 8. no threaded stream: private arena, always copied */
    g_threaded = 0;
    for (f = 0; f < N; f++) { pose(1); g_pause_us = 300; picture(f, "copy"); }
    CHECK(D(copied) == D(served) && D(served) > 0, "copy mode");
    g_threaded = 1;
    report("copied packets");
    /* 9. verify mode: the draw compares, nothing is served */
    setenv("MELEE_DPREP", "2", 1);
    melee_ab_gen++;
    for (f = 0; f < N; f++) { pose(1); picture(f, "verify"); }
    CHECK(hsd_dprep_stats()->verify_cmp > 0 && hsd_dprep_stats()->verify_bad == 0, "verify: %u compared, %u bad", hsd_dprep_stats()->verify_cmp,
          hsd_dprep_stats()->verify_bad);
    report("verify");
    printf("verify mode: %u palettes compared, %u different\n", hsd_dprep_stats()->verify_cmp, hsd_dprep_stats()->verify_bad);

    if (getenv("DPREP_BENCH")) {
        struct timespec t0, t1;
        int mode;
        g_cams = 1;
        for (mode = 0; mode < 2; mode++) {
            double us;
            setenv("MELEE_DPREP", mode ? "1" : "0", 1);
            melee_ab_gen++;
            g_stream = s_b;
            us = 0;
            for (f = 0; f < 400; f++) {
                pose(1);
                g_nstream = 0;
                hsd_dprep_begin();
                usleep(1500); /* the stage is drawn meanwhile */
                clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t0);
                draw_all();
                clock_gettime(CLOCK_THREAD_CPUTIME_ID, &t1);
                hsd_dprep_end();
                consume_all();
                us += (t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3;
            }
            printf("bench: MELEE_DPREP=%d: %.1f us of CPU time a picture on the drawing thread for %d PObjs\n", mode, us / 400, g_nmesh);
        }
    }
    printf("%s: %lu packets\n", fails ? "FAILED" : "draw prep: all streams identical", g_packets);
    return fails != 0;
}
