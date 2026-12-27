/* Material write tracking test (sysdolphin/baselib/matrk.h), no disc.  Two sets of the same materials get the same random writes, through the
 * same setters; one set is drawn with MELEE_MATRK=0 (every draw compares everything), the other with 1.  The packets the front end would get
 * have to be the same.  Then mode 2 has to notice a write that does not call HSD_MatTouch.  The code under test is the real mobj.c.
 * Build and run: host/tests/run_matrk_test.sh */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <sysdolphin/baselib/mobj.c>

/* ---- stand-ins ---------------------------------------------------------------------------------------------------------------------------- */
static uint8_t g_out[2][1 << 20];
static size_t g_nout[2];
static int g_set;             /* which set is being drawn */
static uint32_t g_handle[2];
static uint32_t g_pkt[4096];
static HSD_MObj* g_drawn;
static const HSD_PEDesc* g_drawn_pe;
volatile unsigned melee_ab_gen = 1;
static unsigned g_wrong;
int hsd_simpf_state;
int hsd_simpf_read(void) { return 0; }
void OSReport(const char* f, ...) { if (strstr(f, "WRONG:")) g_wrong++; }
int __PortGXHsdnMode(void) { return 2; }
int __PortGXHsdnReady(void) { return 1; }
void* __PortGXHsdnAlloc(uint32_t b, uint32_t* tok) { *tok = b; memset(g_pkt, 0, sizeof g_pkt); return b <= sizeof g_pkt ? g_pkt : NULL; }
void __PortGXHsdnEmit(uint32_t b) { memcpy(g_out[g_set] + g_nout[g_set], g_pkt, b); g_nout[g_set] += b; }
uint32_t __PortGXHsdnAllocMobjHandle(void) { return ++g_handle[g_set]; }
void __PortGXHsdnFreeMobjHandle(uint32_t h) { (void) h; }
static uint8_t* g_scratch;
int __PortGXHsdnScratchBegin(uint8_t* b, uint32_t cap) { (void) cap; g_scratch = b; return 1; }
#define PUT(x) do { memcpy(g_scratch + n, &(x), sizeof(x)); n += sizeof(x); } while (0)
uint32_t __PortGXHsdnScratchEnd(void) /* the "captured state": everything the material consists of */
{
    uint32_t n = 0, q;
    const HSD_MObj* m = g_drawn;
    HSD_TObj* t;
    PUT(m->mat->ambient); PUT(m->mat->diffuse); PUT(m->mat->specular); PUT(m->mat->alpha); PUT(m->mat->shininess);
    if (g_drawn_pe) PUT(*g_drawn_pe);
    for (t = m->tobj; t; t = t->next) {
        PUT(t->id); PUT(t->src); PUT(t->wrap_s); PUT(t->wrap_t); PUT(t->repeat_s); PUT(t->repeat_t); PUT(t->blending); PUT(t->magFilt);
        q = t->flags & ~TEX_MTX_DIRTY; PUT(q);
        PUT(t->tlut_no);
        q = t->imagedesc->width | t->imagedesc->height << 16; PUT(q);
        q = t->imagedesc->format; PUT(q);
        if (t->tlut) { PUT(t->tlut->fmt); PUT(t->tlut->n_entries); }
        if (t->lod) { float f = t->lod->LODBias; PUT(f); }
        if (t->tev) { PUT(t->tev->konst); PUT(t->tev->tev0); PUT(t->tev->tev1); PUT(t->tev->active); }
    }
    PUT(g_hsdn_lobj_sig);
    return (n + 3) & ~3u;
}
void HSD_StateSaveForScratch(HSD_StateScratchSnap* s) { (void) s; }
void HSD_StateRestoreAfterScratch(const HSD_StateScratchSnap* s) { (void) s; }
void HSD_StateInitTev(void) {}
void HSD_SetMaterialColor(GXColor a, GXColor d, GXColor s, float al) { (void) a; (void) d; (void) s; (void) al; }
void HSD_SetMaterialShininess(float s) { (void) s; }
void HSD_SetupRenderModeWithCustomPE(u32 mode, HSD_PEDesc* pe) { (void) mode; g_drawn_pe = pe; }
void HSD_TObjSetup(HSD_TObj* t) { (void) t; }
void HSD_TObjSetupTextureCoordGen(HSD_TObj* t) { (void) t; }
void HSD_TObjSetupVolatileTev(HSD_TObj* t, u32 m) { (void) t; (void) m; }
void HSD_TExpSetupTev(HSD_TExpTevDesc* d, HSD_TExp* e) { (void) d; (void) e; }
int HSD_LObjGetNbActive(void) { return 0; }
static HSD_TExp* no_texp(HSD_MObj* m, HSD_TObj* t, HSD_TExp** l) { (void) m; (void) t; *l = NULL; return NULL; }
int HSD_TExpCompile(HSD_TExp* t, HSD_TExpTevDesc** d, HSD_TExp** l) { (void) t; (void) l; *d = (void*) 1; return 0; }
void HSD_TExpFreeTevDesc(HSD_TExpTevDesc* d) { (void) d; }
HSD_TExp* HSD_TExpFreeList(HSD_TExp* t, HSD_TExpType k, s32 a) { (void) k; (void) a; return t; }
int HSD_TObjComputeTexMtx(HSD_TObj* t, float out[12]) /* as in tobj.c: a dirty matrix is made first, and that is a write */
{
    if (t->flags & TEX_MTX_DIRTY) {
        HSD_MatTouch(t);
        t->mtx[0][3] = t->translate.x;
        t->flags &= ~TEX_MTX_DIRTY;
    }
    memcpy(out, t->mtx, 48);
    if (tobj_coord(t) == TEX_COORD_HILIGHT) out[0] += (float) g_hsdn_cobj_epoch;
    return 1;
}

/* ---- materials ------------------------------------------------------------------------------------------------------------------------------- */
static uint32_t rs = 99;
static uint32_t rnd(void) { rs ^= rs << 13; rs ^= rs >> 17; rs ^= rs << 5; return rs; }
#define NM 60
static HSD_MObj* g_m[2][NM];
static HSD_ImageDesc* g_img[2][NM * 2];
static HSD_ImageDesc* new_image(void) { HSD_ImageDesc* d = calloc(1, sizeof *d); d->width = 32; d->height = 32; d->format = rnd() % 6; return d; }

/* Both sets lie at the same offsets of a 1 MiB block and draw_set() empties the table below, because mobj.c's lean TEV cache is indexed by the
 * material's address: which materials push each other out of it (a scratch patch instead of a TEV patch) must not differ between the sets. */
static char* g_block[2];
static HSD_MObj* new_mobj(int set, int i)
{
    HSD_MObj* m = (HSD_MObj*) (g_block[set] + i * 2064);
    HSD_TObj** at = (HSD_TObj**) &m->tobj;
    int n = rnd() % 4;
    m->parent.class_info = (HSD_ClassInfo*) &hsdMObj;
    m->mat = calloc(1, sizeof *m->mat);
    m->mat->alpha = 1.0f;
    m->tevdesc = (void*) 1;
    m->rendermode = RENDER_TOON | (rnd() % 8) | (rnd() % 3 == 0 ? RENDER_SPECULAR : 0);
    if (rnd() % 2) m->pe = calloc(1, sizeof *m->pe);
    while (n-- > 0) {
        HSD_TObj* t = calloc(1, sizeof *t);
        t->imagedesc = g_img[set][rnd() % (NM * 2)]; /* shared between materials */
        t->flags = (rnd() % 5 == 0 ? TEX_COORD_HILIGHT : TEX_COORD_UV) | TEX_MTX_DIRTY;
        if (rnd() % 2) t->tlut = calloc(1, sizeof *t->tlut);
        if (rnd() % 2) t->lod = calloc(1, sizeof *t->lod);
        if (rnd() % 2) t->tev = calloc(1, sizeof *t->tev);
        *at = t;
        at = (HSD_TObj**) &t->next;
    }
    return m;
}

static void one_write(int set, uint32_t r) /* the same r does the same thing to either set */
{
    HSD_MObj* m = g_m[set][r % NM];
    HSD_TObj* t = m->tobj;
    HSD_ObjData v;
    const int kind = (r >> 8) % 24;
    if (t != NULL && t->next != NULL && (r >> 14 & 1)) t = t->next;
    v.fv = (float) (r >> 16 & 7) / 8.0f;
    if (t == NULL && kind >= 8) return;
    switch (kind) {
    case 0: HSD_MObjSetAlpha(m, v.fv); break;
    case 1: HSD_MObjSetDiffuseColor(m, r >> 16, r >> 17, r >> 18); break;
    case 2: MObjUpdateFunc(m, HSD_A_M_AMBIENT_R, &v); break;
    case 3: MObjUpdateFunc(m, HSD_A_M_SPECULAR_G, &v); break;
    case 4: MObjUpdateFunc(m, HSD_A_M_PE_REF0, &v); break;
    case 5: MObjUpdateFunc(m, HSD_A_M_ALPHA, &v); break;
    case 6: if (m->pe) { HSD_MatTouch(m->pe); m->pe->z_comp = r >> 16 & 7; } break;
    case 7: hsdn_invalidate_mobj_cache(m); break;
    case 8: HSD_MatSet(t, t->blending, v.fv); break;
    case 9: HSD_MatTouch(t); t->translate.x = v.fv; t->flags |= TEX_MTX_DIRTY; break;
    case 10: HSD_MatSet(t, t->imagedesc, g_img[set][(r >> 16) % (NM * 2)]); break;
    case 11: HSD_MatTouch(t->imagedesc); t->imagedesc->width = 8 + (r >> 16 & 3) * 8; break;
    case 12: HSD_MatSet(t, t->tlut_no, r >> 16 & 3); break;
    case 13: if (t->tlut) { HSD_MatTouch(t->tlut); t->tlut->n_entries = r >> 16 & 255; } break;
    case 14: if (t->lod) HSD_MatSet(t->lod, t->lod->LODBias, v.fv); break;
    case 15: if (t->tev) HSD_MatSet(t->tev, t->tev->konst.g, (u8) (r >> 16)); break;
    case 16: if (t->tev) { HSD_MatTouch(t->tev); t->tev->active = r >> 16 & 3; } break;
    case 17: HSD_MatTouch(t); t->wrap_s = r >> 16 & 1; break;
    case 18: HSD_MatTouch(t); t->mtx[1][2] = v.fv; break;
    case 19: HSD_MatTouch(t); t->flags ^= 1u << 20; break;
    case 20: HSD_MatSet(t, t->imagedesc, t->imagedesc); break; /* no change */
    default: break;
    }
}

static void draw_set(int set, uint32_t seed)
{
    static const HSD_PEDesc refl = { .flags = 0x38, .src_factor = 4, .dst_factor = 5, .z_comp = 3 };
    uint32_t save = rs;
    int i;
    rs = seed;
    g_set = set;
    memset(s_lean_tev_cache, 0, sizeof s_lean_tev_cache);
    for (i = 0; i < NM; i++) {
        const uint32_t r = rnd();
        const uint32_t mode = g_m[set][i]->rendermode & ((r & 15) == 0 ? ~(uint32_t) RENDER_SPECULAR : ~0u);
        uint32_t used;
        g_drawn = g_m[set][i];
        g_hsdn_active_mc = NULL;
        if ((r >> 4 & 15) == 0) used = hsd_MObjTryNativeSetupWithCustomPE(g_drawn, mode, &refl, 1);
        else used = hsd_MObjTryNativeSetupWithMode(g_drawn, mode);
        used = used ? g_hsdn_active_mc->mobj_handle : 0; /* the slot the draw would name */
        memcpy(g_out[set] + g_nout[set], &used, 4);
        g_nout[set] += 4;
    }
    rs = save;
}

static void mode(const char* m) { setenv("MELEE_MATRK", m, 1); melee_ab_gen++; hsd_matrk_begin(); }

int main(void)
{
    int f, i, set, fails = 0;
    unsigned long known = 0, calls = 0;
    HSD_MOBJ_INFO(&hsdMObj)->setup_tev = MObjSetupTev;
    HSD_MOBJ_INFO(&hsdMObj)->make_texp = no_texp;
    for (set = 0; set < 2; set++) {
        rs = 4711;
        g_block[set] = aligned_alloc(1 << 20, 1 << 20);
        memset(g_block[set], 0, 1 << 20);
        for (i = 0; i < NM * 2; i++) g_img[set][i] = new_image();
        for (i = 0; i < NM; i++) g_m[set][i] = new_mobj(set, i);
    }
    for (f = 0; f < 20000 && !fails; f++) {
        const uint32_t seed = rnd() | 1;
        const int n = rnd() % 4 == 0 ? rnd() % 12 : rnd() % 2;
        for (i = 0; i < n; i++) {
            const uint32_t r = rnd();
            for (set = 0; set < 2; set++) one_write(set, r);
        }
        if (rnd() % 40 == 0) g_hsdn_lobj_sig = 1 + rnd() % 3;
        if (rnd() % 30 == 0) { g_hsdn_lobj_amb_rgba = rnd() | 0xFF; g_hsdn_lobj_amb_flags = rnd() & 4; }
        if (rnd() % 10 == 0) g_hsdn_cobj_epoch++;
        if (rnd() % 500 == 0) HSD_MatTouchAll();
        g_nout[0] = g_nout[1] = 0;
        mode("0");
        draw_set(0, seed);
        mode(getenv("MATRK_TEST_CONTROL") ? "0" : f % 5 == 4 ? "2" : "1");
        draw_set(1, seed);
        known += s_matrk_stats.known;
        calls += s_matrk_stats.calls;
        if (g_nout[0] != g_nout[1] || memcmp(g_out[0], g_out[1], g_nout[0]) != 0) {
            printf("FAIL: picture %d: %zu / %zu bytes, packets differ\n", f, g_nout[0], g_nout[1]);
            fails++;
        }
    }
    if (g_wrong) { printf("FAIL: mode 2 reported %u differences\n", g_wrong); fails++; }
    if (known < calls / 3 && getenv("MATRK_TEST_CONTROL") == NULL) { printf("FAIL: only %lu of %lu recognised\n", known, calls); fails++; }
    printf("matrk: %d pictures of %d materials, %lu of %lu set-ups recognised as unchanged, packets %s\n", f, NM, known, calls, fails ? "DIFFER" : "identical");
    /* a writer that forgets the call: mode 2 has to say so and to draw it right all the same */
    mode("2");
    draw_set(1, 7);
    draw_set(1, 7);
    draw_set(1, 7);
    g_wrong = 0;
    for (i = 0; i < NM; i++) g_m[1][i]->mat->diffuse.r ^= 0x55;
    draw_set(1, 7);
    if (g_wrong == 0) { printf("FAIL: an untracked write was not reported\n"); fails++; }
    printf("untracked writes reported by mode 2: %u\n%s\n", g_wrong, fails ? "FAILED" : "matrk: ok");
    return fails != 0;
}
