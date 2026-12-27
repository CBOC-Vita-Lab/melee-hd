/* Skin worker test, no disc.  Synthetic fighters (skeleton, envelope PObjs of every shape the original path handles) are put
 * through BOTH paths and the matrices the GX would have received (GXLoadPosMtxImm / GXLoadNrmMtxImm / GXLoadTexMtxImm) are
 * compared bit for bit:
 *   original   pobj.c SetupEnvelopeModelMtx with melee_skin_active = 0 (the code is #included below so the static function
 *              is the real one)
 *   worker     the same function with the worker's jobs served (worker thread, game-thread claim, world-only, verify mode)
 * plus the math kernels against reference loops, the fallbacks (dirty joint, rebuilt joint, user matrix changed, hidden part),
 * and a stress run of back-to-back frames.  Build and run: host/tests/run_skin_test.sh
 */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <time.h>
#include <float.h>
#include <math.h>

#include <sysdolphin/baselib/pobj.c> /* the original path */
#include <sysdolphin/baselib/skin_worker.h>
#include <sysdolphin/baselib/dobj.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/skin_math.h>

/* ---- stand-ins for the parts of the game the two paths touch --------------------------------------------------------- */
typedef struct Cap {
    int kind; /* 0 pos, 1 nrm, 2 tex */
    unsigned id;
    float m[12];
} Cap;
static Cap g_cap[256];
static int g_ncap;
static int g_tex_reflection, g_tex_hilight;
static long g_perf;

/* gobj.c globals the worker's walk reads */
HSD_GObjLibInitDataType HSD_GObjLibInitData;
HSD_GObj** HSD_GObjPLinkHead;
u8 HSD_GObj_JObjKind = 7;

HSD_PerfStat HSD_PerfCurrentStat, HSD_PerfLastStat;
static HSD_JObj* g_current;
static HSD_JObj* g_pending_joint;
static Mtx g_pending_mtx;
void HSD_JObjSetCurrent(HSD_JObj* j) { g_current = j; }
HSD_JObj* HSD_JObjGetCurrent(void) { return g_current; }
/* The real one (jobj.c) goes through class methods; this keeps what matters here: the hook, the dirty flag, a rebuilt matrix. */
static HSD_JObj* g_rebuilt[64];
static int g_nrebuilt;
void HSD_JObjSetupMatrixSub(HSD_JObj* j)
{
    melee_skin_joint_hook(j);
    if (g_nrebuilt < 64) g_rebuilt[g_nrebuilt++] = j;
    j->flags &= ~JOBJ_MTX_DIRTY;
    if (j == g_pending_joint) {
        memcpy(j->mtx, g_pending_mtx, sizeof(Mtx));
        g_pending_joint = NULL;
    }
}

static void cap_add(int kind, const void* m, unsigned id)
{
    if (g_ncap < 256) {
        g_cap[g_ncap].kind = kind;
        g_cap[g_ncap].id = id;
        memcpy(g_cap[g_ncap].m, m, 48);
        g_ncap++;
    }
}
void GXLoadPosMtxImm(const void* m, u32 id) { cap_add(0, m, id); }
void GXLoadNrmMtxImm(const void* m, u32 id) { cap_add(1, m, id); }
void GXLoadTexMtxImm(const void* m, u32 id, GXTexMtxType t) { (void) t; cap_add(2, m, id); }
s32 HSD_Index2PosNrmMtx(u32 i) { return 30 + 3 * i; }
GXTexMtx HSD_Index2TexMtx(u32 i) { return (GXTexMtx) (30 + 3 * i); }
void HSD_PerfCountEnvelopeBlending(s32 n) { g_perf += n; }
HSD_TObj* _HSD_TObjGetCurrentByType(HSD_TObj* t, u32 type)
{
    (void) t;
    return (HSD_TObj*) (uintptr_t) (type == TEX_COORD_REFLECTION ? g_tex_reflection : type == TEX_COORD_HILIGHT ? g_tex_hilight : 0);
}

/* ---- random ---------------------------------------------------------------------------------------------------------- */
static uint32_t rs = 0x1234567u;
static uint32_t rnd(void)
{
    rs ^= rs << 13;
    rs ^= rs >> 17;
    rs ^= rs << 5;
    return rs;
}
static float rf(float lo, float hi) { return lo + (hi - lo) * ((float) (rnd() & 0xFFFFFF) / 16777215.0f); }

static void rand_mtx(Mtx m)
{
    /* rotation from a random normalised quaternion, scale, translation: what joint matrices look like */
    float q[4], n = 0.0f, s = rf(0.5f, 2.0f);
    int i;
    for (i = 0; i < 4; i++) { q[i] = rf(-1.0f, 1.0f); n += q[i] * q[i]; }
    n = 1.0f / sqrtf(n);
    for (i = 0; i < 4; i++) q[i] *= n;
    m[0][0] = s * (1 - 2 * (q[2] * q[2] + q[3] * q[3])); m[0][1] = s * 2 * (q[1] * q[2] - q[0] * q[3]); m[0][2] = s * 2 * (q[1] * q[3] + q[0] * q[2]);
    m[1][0] = s * 2 * (q[1] * q[2] + q[0] * q[3]); m[1][1] = s * (1 - 2 * (q[1] * q[1] + q[3] * q[3])); m[1][2] = s * 2 * (q[2] * q[3] - q[0] * q[1]);
    m[2][0] = s * 2 * (q[1] * q[3] - q[0] * q[2]); m[2][1] = s * 2 * (q[2] * q[3] + q[0] * q[1]); m[2][2] = s * (1 - 2 * (q[1] * q[1] + q[2] * q[2]));
    m[0][3] = rf(-50, 50); m[1][3] = rf(-50, 50); m[2][3] = rf(-50, 50);
}
static void rand_axis(Mtx m) /* axis-aligned bones: exact 0, +-1 entries, so products of -0 and sums of zeros occur */
{
    static const int perm[6][3] = { {0,1,2}, {0,2,1}, {1,0,2}, {1,2,0}, {2,0,1}, {2,1,0} };
    const int* pm = perm[rnd() % 6];
    int r, c;
    for (r = 0; r < 3; r++) {
        for (c = 0; c < 4; c++) m[r][c] = 0.0f;
        m[r][pm[r]] = (rnd() & 1) ? 1.0f : -1.0f;
        m[r][3] = (rnd() % 3) ? 0.0f : (float) (int) rf(-5, 5);
    }
}
static void rand_bone(Mtx m) { if (rnd() % 4 == 0) rand_axis(m); else rand_mtx(m); }
static void rand_raw(float* p) /* anything: zeros, negative zeros, wild magnitudes */
{
    int i;
    for (i = 0; i < 12; i++) {
        switch (rnd() % 8) {
        case 0: p[i] = 0.0f; break;
        case 1: p[i] = -0.0f; break;
        case 2: p[i] = rf(-1e-3f, 1e-3f); break;
        case 3: p[i] = rf(-1e6f, 1e6f); break;
        default: p[i] = rf(-3.0f, 3.0f); break;
        }
    }
}

static int fails;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* ---- 1. kernels ------------------------------------------------------------------------------------------------------ */
/* Reference loops copied from vgx/src/sdk/mtx.c (the Vita build's C_MTXConcat; scalar branch) and from aurora's C_MTXConcat. */
static void ref_vgx_concat(Mtx a, Mtx b, Mtx ab)
{
    Mtx t;
    for (int r = 0; r < 3; r++) {
        t[r][0] = a[r][0] * b[0][0] + a[r][1] * b[1][0] + a[r][2] * b[2][0];
        t[r][1] = a[r][0] * b[0][1] + a[r][1] * b[1][1] + a[r][2] * b[2][1];
        t[r][2] = a[r][0] * b[0][2] + a[r][1] * b[1][2] + a[r][2] * b[2][2];
        t[r][3] = a[r][0] * b[0][3] + a[r][1] * b[1][3] + a[r][2] * b[2][3] + a[r][3];
    }
    memcpy(ab, t, sizeof(Mtx));
}

static void test_kernels(void)
{
    long n_aur_diff = 0, n_aur_diff_nonzero = 0;
    long i;
    for (i = 0; i < 400000; i++) {
        Mtx a, b, r_skin, r_vgx, r_aur, acc1, acc2, t;
        float w = rf(-2.0f, 2.0f);
        int k, ok;
        if (i & 1) { rand_raw(&a[0][0]); rand_raw(&b[0][0]); } else { rand_mtx(a); rand_mtx(b); }
        skin_mtx_concat(a, b, r_skin);
        ref_vgx_concat(a, b, r_vgx);
        C_MTXConcat(a, b, r_aur);
#if SKIN_NEON_VGX_ORDER
        CHECK(memcmp(r_skin, r_vgx, 48) == 0, "NEON (vgx order) concat differs from the vgx scalar loop (iteration %ld)", i);
#else
        CHECK(memcmp(r_skin, r_aur, 48) == 0, "skin_mtx_concat differs from the platform MTXConcat = aurora (iteration %ld)", i);
#endif
        ok = memcmp(r_vgx, r_aur, 48) == 0;
        if (!ok) {
            n_aur_diff++;
            for (k = 0; k < 12; k++) {
                float x = ((float*) r_vgx)[k], y = ((float*) r_aur)[k];
                if (memcmp(&x, &y, 4) != 0 && !(x == 0.0f && y == 0.0f)) { n_aur_diff_nonzero++; break; }
            }
        }
        /* aliasing: out == a, out == b */
        memcpy(t, a, 48); skin_mtx_concat(t, b, t); CHECK(memcmp(t, r_skin, 48) == 0, "concat out==a");
        memcpy(t, b, 48); skin_mtx_concat(a, t, t); CHECK(memcmp(t, r_skin, 48) == 0, "concat out==b");
        /* scaled add vs HSD_MtxScaledAdd */
        rand_raw(&acc1[0][0]); memcpy(acc2, acc1, 48);
        HSD_MtxScaledAdd(a, acc1, acc1, w);
        skin_mtx_scaled_add(a, acc2, w);
        CHECK(memcmp(acc1, acc2, 48) == 0, "scaled add differs (iteration %ld)", i);
        if (fails > 20) break;
    }
    printf("kernels: 400000 random pairs (half with zeros/-0/1e6/1e-3 mixes), NEON=%d%s\n", SKIN_USE_NEON, SKIN_NEON_VGX_ORDER ? " (vgx order)" : SKIN_USE_NEON ? " (aurora order)" : "");
    printf("  info: aurora C_MTXConcat vs vgx loop differ in %ld pairs, %ld of them by more than the sign of a zero\n", n_aur_diff, n_aur_diff_nonzero);
}

/* ---- 2. synthetic fighters -------------------------------------------------------------------------------------------- */
#define NMODEL 4
#define NJ 36
typedef struct Mesh { HSD_JObj* owner; HSD_PObj* pobj; HSD_DObj* dobj; } Mesh;
static Mesh g_mesh[NMODEL * 80];
static int g_nmesh;
static HSD_JObj* g_joint[NMODEL][NJ];
static HSD_GObj g_gobj[NMODEL];
static HSD_GObj* g_plink[64];

static HSD_JObj* mk_jobj(u32 flags)
{
    HSD_JObj* j = calloc(1, sizeof(HSD_JObj));
    j->flags = flags;
    j->envelopemtx = calloc(1, sizeof(Mtx));
    rand_mtx(j->mtx);
    rand_mtx(j->envelopemtx);
    return j;
}
static HSD_SList* mk_envelopes(HSD_JObj** joints, int nj, int n)
{
    HSD_SList *head = NULL, **tail = &head;
    int i;
    for (i = 0; i < n; i++) {
        HSD_Envelope* e = calloc(1, sizeof(HSD_Envelope));
        HSD_SList* s = calloc(1, sizeof(HSD_SList));
        int mode = rnd() % 5;
        e->jobj = joints[rnd() % nj];
        if (mode == 0) { e->weight = 1.0f; }
        else if (mode == 1) { e->weight = 1.0f - FLT_EPSILON; }               /* boundary of the one-joint form */
        else if (mode == 2) { e->weight = 1.0f - 2.0f * FLT_EPSILON; }        /* just under: blend of a single entry */
        else {
            int nb = 2 + rnd() % 3, k;
            float rem = 1.0f;
            HSD_Envelope* cur = e;
            for (k = 0; k < nb; k++) {
                cur->jobj = joints[rnd() % nj];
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

static void build_models(void)
{
    int m, i;
    HSD_GObjLibInitData.p_link_max = 63;
    HSD_GObjPLinkHead = g_plink;
    for (m = 0; m < NMODEL; m++) {
        HSD_JObj* root = mk_jobj(JOBJ_SKELETON_ROOT | JOBJ_SKELETON | JOBJ_LIGHTING);
        HSD_JObj* last_child = NULL;
        g_joint[m][0] = root;
        for (i = 1; i < NJ; i++) {
            /* a bone tree: parent is an earlier joint; every third joint is a plain (non skeleton) node */
            HSD_JObj* parent = g_joint[m][rnd() % i];
            HSD_JObj* j = mk_jobj((i % 3 ? JOBJ_SKELETON : 0) | JOBJ_LIGHTING);
            HSD_JObj** link = &parent->child;
            j->parent = parent;
            while (*link) link = &(*link)->next;
            *link = j;
            g_joint[m][i] = j;
        }
        (void) last_child;
        for (i = 0; i < NJ; i++) {
            /* meshes on a third of the joints (all four owner kinds occur: root, skeleton joint, plain node under root, plain node under a bone) */
            if (i % 3 != 2) {
                int np = 1 + rnd() % 3, k;
                HSD_DObj *dhead = NULL, **dt = &dhead;
                for (k = 0; k < np; k++) {
                    HSD_DObj* d = calloc(1, sizeof(HSD_DObj));
                    HSD_PObj* p = calloc(1, sizeof(HSD_PObj));
                    p->flags = POBJ_ENVELOPE;
                    p->u.envelope_list = mk_envelopes(g_joint[m], NJ, 1 + rnd() % 10);
                    d->pobj = p;
                    *dt = d;
                    dt = &d->next;
                    g_mesh[g_nmesh].owner = g_joint[m][i];
                    g_mesh[g_nmesh].pobj = p;
                    g_mesh[g_nmesh].dobj = d;
                    g_nmesh++;
                }
                g_joint[m][i]->u.dobj = dhead;
            }
        }
        g_gobj[m].obj_kind = HSD_GObj_JObjKind;
        g_gobj[m].hsd_obj = root;
        g_gobj[m].p_link = 8;
        g_gobj[m].next = m + 1 < NMODEL ? &g_gobj[m + 1] : NULL;
    }
    g_plink[8] = &g_gobj[0];
}

static void shake_joints(int all)
{
    int m, i;
    for (m = 0; m < NMODEL; m++) {
        for (i = 0; i < NJ; i++) {
            if (all || (rnd() & 3) == 0) rand_bone(g_joint[m][i]->mtx);
            if ((all && (rnd() % 8) == 0) || (!all && (rnd() % 16) == 0)) rand_bone(g_joint[m][i]->envelopemtx);
        }
    }
}

static Mtx g_view;
static int g_view_ok;
static int view_provider(Mtx out)
{
    if (!g_view_ok) return 0;
    memcpy(out, g_view, 48);
    return 1;
}

static int run_original(Mesh* me, MtxPtr vmtx, u32 rendermode, Cap* out)
{
    int saved = melee_skin_active;
    int n;
    melee_skin_active = 0;
    g_ncap = 0;
    g_perf = 0;
    g_nrebuilt = 0;
    HSD_JObjSetCurrent(me->owner);
    SetupEnvelopeModelMtx(me->pobj, vmtx, NULL, rendermode);
    melee_skin_active = saved;
    /* In the game the original path only runs while the frame is active, so a rebuild it does reaches the hook; replay that. */
    while (g_nrebuilt > 0) melee_skin_note_joint_recalc(g_rebuilt[--g_nrebuilt]);
    memcpy(out, g_cap, sizeof(Cap) * g_ncap);
    n = g_ncap;
    return n;
}

static long g_perf_orig;
static int run_worker(Mesh* me, MtxPtr vmtx, u32 rendermode, Cap* out)
{
    HSD_JObjSetCurrent(me->owner);
    g_ncap = 0;
    g_perf = 0;
    SetupEnvelopeModelMtx(me->pobj, vmtx, NULL, rendermode);
    g_nrebuilt = 0;
    memcpy(out, g_cap, sizeof(Cap) * g_ncap);
    return g_ncap;
}

static int same(Cap* a, int na, Cap* b, int nb)
{
    int i;
    if (na != nb) return 0;
    for (i = 0; i < na; i++) {
        if (a[i].kind != b[i].kind || a[i].id != b[i].id || memcmp(a[i].m, b[i].m, 48) != 0) return 0;
    }
    return 1;
}

/* One frame: begin, then every mesh through both paths. */
static void frame_compare(int frame, int delay_us, int expect_hits, long* compared)
{
    Cap A[256], B[256];
    int i;
    const MeleeSkinStats* st = melee_skin_stats();
    unsigned base_pos = st->hit_pos, base_world = st->hit_world, base_miss = st->miss_not_queued + st->miss_stale;
    melee_skin_begin_frame();
    if (delay_us) usleep(delay_us);
    for (i = 0; i < g_nmesh; i++) {
        Mesh* me = &g_mesh[i];
        const u32 mode = (rnd() & 1) ? 0 : 0x4000000; /* second: no normals */
        MtxPtr vm = (frame % 4 == 3) ? (MtxPtr) NULL : g_view;
        Mtx other;
        int na, nb;
        if (!vm) { rand_mtx(other); vm = other; }
        g_tex_reflection = (rnd() % 4) == 0;
        g_tex_hilight = (rnd() % 6) == 0;
        na = run_original(me, vm, mode, A);
        long perfA = g_perf;
        nb = run_worker(me, vm, mode, B);
        CHECK(same(A, na, B, nb), "frame %d mesh %d: matrices differ (%d vs %d loads)", frame, i, na, nb);
        CHECK(na > 0, "no loads");
        if (!(melee_skin_mode() == MELEE_SKIN_VERIFY)) CHECK(perfA == g_perf, "frame %d mesh %d: perf count differs %ld vs %ld", frame, i, perfA, g_perf);
        (*compared)++;
    }
    melee_skin_end_frame();
    if (expect_hits) {
        unsigned hits = (st->hit_pos - base_pos) + (st->hit_world - base_world);
        unsigned miss = st->miss_not_queued + st->miss_stale - base_miss;
        CHECK(hits >= (unsigned) g_nmesh / 2 && miss <= (unsigned) g_nmesh / 2, "frame %d: only %u hits / %u misses of %d", frame, hits, miss, g_nmesh);
    }
}

int main(void)
{
    long compared = 0;
    int f;
    unsigned s_main_before;
    (void) s_main_before;
    test_kernels();

    build_models();
    melee_skin_set_view_provider(view_provider);
    melee_skin_set_mode(MELEE_SKIN_ON);
    melee_skin_set_plink_mask(1u << 8);
    {
        int kinds[4] = {0, 0, 0, 0}, i;
        for (i = 0; i < g_nmesh; i++) {
            HSD_JObj* o = g_mesh[i].owner;
            HSD_JObj* x = HSD_JObjFindSkeleton(o);
            kinds[o->flags & JOBJ_SKELETON_ROOT ? 0 : x == o ? 1 : (x->flags & JOBJ_SKELETON_ROOT) ? 2 : 3]++;
        }
        printf("models: %d, envelope PObjs: %d (owner kinds: root %d, skeleton joint %d, node under root %d, node under bone %d)\n", NMODEL, g_nmesh, kinds[0], kinds[1], kinds[2], kinds[3]);
        CHECK(kinds[0] && kinds[1] && kinds[2] && kinds[3], "an owner kind is not covered");
    }

    /* A: worker serves everything; view published (pos/nrm from the worker when the draw's view matches) */
    for (f = 0; f < 60; f++) {
        shake_joints(1);
        rand_mtx(g_view);
        g_view_ok = f % 5 != 4;
        frame_compare(f, f % 3 == 0 ? 4000 : (f % 3 == 1 ? 0 : 300), 0, &compared);
    }
    {
        const MeleeSkinStats* s = melee_skin_stats();
        printf("A (worker on): compared %ld PObj setups; hit pos %u world %u (by worker %u, by game thread %u, spin timeouts %u), misses %u, view published %u, worker %llu us total\n",
               compared, s->hit_pos, s->hit_world, s->done_by_worker, s->done_by_main, s->spin_timeout, s->miss_not_queued + s->miss_stale, s->view_published, s->worker_us);
        CHECK(s->hit_pos > 0 && s->hit_world > 0 && s->done_by_worker > 0 && s->done_by_main > 0, "paths not all exercised");
    }

    /* B: verify mode: the original is used, the worker's result is compared inside melee_skin_verify */
    melee_skin_stats_reset();
    melee_skin_set_mode(MELEE_SKIN_VERIFY);
    for (f = 0; f < 40; f++) {
        shake_joints(1);
        rand_mtx(g_view);
        g_view_ok = 1;
        frame_compare(100 + f, f % 2 ? 3000 : 0, 0, &compared);
    }
    {
        const MeleeSkinStats* s = melee_skin_stats();
        printf("B (verify): compared %u matrices, %u differ\n", s->verify_cmp, s->verify_bad);
        CHECK(s->verify_cmp > 1000 && s->verify_bad == 0, "verify found %u bad of %u", s->verify_bad, s->verify_cmp);
    }

    /* C: fallbacks.  After the prepass, change joints and check the dependent meshes (and only those) fall back and still match. */
    melee_skin_set_mode(MELEE_SKIN_ON);
    melee_skin_stats_reset();
    {
        int round, i;
        for (round = 0; round < 4; round++) {
            Cap A[256], B[256];
            HSD_JObj* victim = g_joint[0][1 + rnd() % (NJ - 1)];
            unsigned stale_before;
            shake_joints(1);
            rand_mtx(g_view);
            g_view_ok = 1;
            if (round == 2) {
                victim->flags |= JOBJ_USER_DEF_MTX; /* snapshotted as a user matrix: its bits are re-compared at the draw */
            }
            melee_skin_begin_frame();
            usleep(3000);
            stale_before = melee_skin_stats()->miss_stale;
            if (round == 0) {
                /* the game rotates the joint: dirty flag set, matrix rebuilt by the first SetupMatrix that sees it */
                g_pending_joint = victim;
                rand_mtx(g_pending_mtx);
                victim->flags |= JOBJ_MTX_DIRTY;
            } else if (round == 1) {
                /* matrix rebuilt right after the snapshot, flag already clear again: only the hook knows */
                rand_mtx(victim->mtx);
                melee_skin_joint_hook(victim);
            } else if (round == 2) {
                rand_mtx(victim->mtx); /* written directly, no dirty flag */
            }
            for (i = 0; i < g_nmesh; i++) {
                int na, nb;
                g_tex_reflection = g_tex_hilight = 0;
                na = run_original(&g_mesh[i], g_view, 0, A);
                nb = run_worker(&g_mesh[i], g_view, 0, B);
                CHECK(same(A, na, B, nb), "round %d mesh %d differs after the joint changed", round, i);
            }
            melee_skin_end_frame();
            victim->flags &= ~(JOBJ_MTX_DIRTY | JOBJ_USER_DEF_MTX);
            g_pending_joint = NULL;
            if (round < 3) {
                /* If any mesh uses the joint, the change must have produced at least one fallback (rounds 0-2). */
                int used = 0;
                for (i = 0; i < g_nmesh; i++) {
                    HSD_SList* l;
                    for (l = g_mesh[i].pobj->u.envelope_list; l; l = l->next) {
                        HSD_Envelope* e;
                        for (e = l->data; e; e = e->next) used |= e->jobj == victim;
                    }
                    used |= g_mesh[i].owner == victim;
                }
                if (used) CHECK(melee_skin_stats()->miss_stale > stale_before, "round %d: used joint changed but no fallback happened", round);
            }
        }
        printf("C (fallbacks): stale misses %u; every mesh matched the original path\n", melee_skin_stats()->miss_stale);
    }

    /* D: back-to-back frames, no waiting, joints changing only a little: stresses the ring (two slots) and the claim race */
    melee_skin_stats_reset();
    {
        long c0 = compared;
        for (f = 0; f < 600; f++) {
            if (f % 16 == 0) shake_joints(1); else shake_joints(0);
            rand_mtx(g_view);
            g_view_ok = 1;
            frame_compare(1000 + f, 0, 0, &compared);
        }
        const MeleeSkinStats* s = melee_skin_stats();
        printf("D (stress, 600 frames): compared %ld; hit pos %u world %u (worker %u, main %u, spin timeouts %u), skipped frames %u\n",
               compared - c0, s->hit_pos, s->hit_world, s->done_by_worker, s->done_by_main, s->spin_timeout, s->skipped_frames);
    }

    /* Bench (SKIN_BENCH=1): game-thread time of the matrix setup of all meshes, original path vs worker.  Host CPU numbers only. */
    if (getenv("SKIN_BENCH")) {
        struct timespec t0, t1;
        double orig = 0, work = 0, pre = 0;
        const int N = 400;
        Cap tmp[256];
        int i;
        melee_skin_stats_reset();
        for (f = 0; f < N; f++) {
            shake_joints(1); rand_mtx(g_view); g_view_ok = 1;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            melee_skin_active = 0;
            for (i = 0; i < g_nmesh; i++) { HSD_JObjSetCurrent(g_mesh[i].owner); g_ncap = 0; SetupEnvelopeModelMtx(g_mesh[i].pobj, g_view, NULL, 0); }
            clock_gettime(CLOCK_MONOTONIC, &t1);
            orig += (t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3;
            clock_gettime(CLOCK_MONOTONIC, &t0);
            melee_skin_begin_frame();
            clock_gettime(CLOCK_MONOTONIC, &t1);
            pre += (t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3;
            usleep(1500); /* the game's logic-to-draw gap: the worker finishes in it */
            clock_gettime(CLOCK_MONOTONIC, &t0);
            for (i = 0; i < g_nmesh; i++) { HSD_JObjSetCurrent(g_mesh[i].owner); g_ncap = 0; SetupEnvelopeModelMtx(g_mesh[i].pobj, g_view, NULL, 0); }
            melee_skin_end_frame();
            clock_gettime(CLOCK_MONOTONIC, &t1);
            work += (t1.tv_sec - t0.tv_sec) * 1e6 + (t1.tv_nsec - t0.tv_nsec) / 1e3;
        }
        (void) tmp;
        printf("bench (host CPU, %d meshes/frame, %d frames): original %.1f us/frame; worker: prepass %.1f + draw-time lookups %.1f = %.1f us/frame on the game thread; worker thread %.1f us/frame\n",
               g_nmesh, N, orig / N, pre / N, work / N, (pre + work) / N, (double) melee_skin_stats()->worker_us / N);
    }

    /* E: hidden parts: queued only after they were drawn in the last frames */
    melee_skin_stats_reset();
    {
        Mesh* me = &g_mesh[3];
        int i;
        me->dobj->flags |= DOBJ_HIDDEN;
        for (i = 0; i < 4; i++) { melee_skin_begin_frame(); melee_skin_end_frame(); } /* age the "drawn recently" memory */
        melee_skin_stats_reset();
        for (i = 0; i < 4; i++) {
            Cap A[256], B[256];
            int na, nb;
            shake_joints(1); rand_mtx(g_view); g_view_ok = 1;
            melee_skin_begin_frame();
            usleep(2000);
            na = run_original(me, g_view, 0, A);
            nb = run_worker(me, g_view, 0, B);
            CHECK(same(A, na, B, nb), "hidden part differs");
            melee_skin_end_frame();
            if (i == 0) CHECK(melee_skin_stats()->miss_not_queued == 1, "hidden part should miss the first time (%u)", melee_skin_stats()->miss_not_queued);
        }
        CHECK(melee_skin_stats()->miss_not_queued == 1, "hidden part still missing after being drawn (%u misses)", melee_skin_stats()->miss_not_queued);
        me->dobj->flags &= ~DOBJ_HIDDEN;
    }

    /* F: mode 0 leaves everything on the original path */
    melee_skin_set_mode(MELEE_SKIN_OFF);
    melee_skin_stats_reset();
    {
        Cap A[256], B[256];
        int na, nb;
        melee_skin_begin_frame();
        CHECK(!melee_skin_active, "active in mode 0");
        na = run_original(&g_mesh[0], g_view, 0, A);
        nb = run_worker(&g_mesh[0], g_view, 0, B);
        CHECK(same(A, na, B, nb), "mode 0 differs");
        melee_skin_end_frame();
        CHECK(melee_skin_stats()->frames == 0, "mode 0 queued jobs");
    }

    printf(fails ? "SKIN TEST FAILED (%d)\n" : "SKIN TEST PASSED\n", fails);
    return fails != 0;
}
