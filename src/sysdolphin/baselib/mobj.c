#include "jobj.h" /* hsd_simpf (L-simperf) */
#include <stdint.h>
#include <stdlib.h>
#include <dolphin/gx/GXAurora.h>
#include "mobj.h"

#include "matrk.h"

#include <string.h>

#include "aobj.h"
#include "class.h"
#include "debug.h"
#include "lobj.h"
#include "state.h"
#include "tev.h"
#include "texp.h"
#include <hsd_native.h>
#include <port/melee_ab.h>
#include <dolphin/os.h>
#include <dolphin/gx/GXEnum.h>

extern int HSD_TObjComputeTexMtx(HSD_TObj* tobj, float out[12]);

HsdMobjCache* g_hsdn_active_mc = NULL;
HSD_MObj* g_hsdn_active_mobj = NULL;
static const HSD_PEDesc* g_hsdn_active_custom_pe = NULL;

static inline void hsdn_clear_active_mobj(void)
{
    g_hsdn_active_mc = NULL;
    g_hsdn_active_mobj = NULL;
    g_hsdn_active_custom_pe = NULL;
}
uint32_t g_hsdn_lobj_sig = 1;
uint32_t g_hsdn_lobj_amb_rgba = 0xFFFFFFFFu;
uint32_t g_hsdn_lobj_amb_flags = 0u;
uint32_t g_hsdn_lobj_amb_alpha = 0x100u;
uint32_t g_hsdn_cobj_epoch = 1;
uint32_t g_hsdn_fog_epoch = 1;
uint32_t g_hsdn_copytex_epoch = 1;
uint32_t g_hsdn_toon_epoch = 1;
uint32_t g_hsdn_shadow_tex_epoch = 1;
uint8_t g_hsdn_need_raw_sync = 0;
uint8_t g_hsdn_dobj_cacheable = 1;

static HSD_ClassInfo* default_class;
static HSD_MObj* current_mobj;
HSD_TObj* tobj_shadows;
HSD_TObj* tobj_toon;

static void MObjInfoInit(void);
HSD_MObjInfo hsdMObj = { MObjInfoInit };

void HSD_MObjSetCurrent(HSD_MObj* mobj)
{
    current_mobj = mobj;
}

HSD_MObj* HSD_MObjGetCurrent(void)
{
    return current_mobj;
}

void HSD_MObjSetFlags(HSD_MObj* mobj, u32 flags)
{
    if (mobj != NULL) {
        mobj->rendermode |= flags;
    }
}

void HSD_MObjClearFlags(HSD_MObj* mobj, u32 flags)
{
    if (mobj != NULL) {
        mobj->rendermode &= ~flags;
    }
}

void HSD_MObjRemoveAnimByFlags(HSD_MObj* mobj, u32 flags)
{
    if (mobj == NULL) {
        return;
    }

    if (flags & MOBJ_ANIM) {
        HSD_AObjRemove(mobj->aobj);
        mobj->aobj = NULL;
    }
    if (flags & TOBJ_ANIM) {
        HSD_TObjRemoveAnimAll(mobj->tobj);
    }
}

/* PORT: called by HSD_DObjAddAnim only; another caller has to call HSD_AnimAdded() (dobj.h) */
void HSD_MObjAddAnim(HSD_MObj* mobj, HSD_MatAnim* matanim)
{
    if (mobj == NULL) {
        return;
    }

    if (matanim != NULL) {
        if (mobj->aobj != NULL) {
            HSD_AObjRemove(mobj->aobj);
        }
        mobj->aobj = HSD_AObjLoadDesc(DP(HSD_AObjDesc, matanim->aobjdesc));
        HSD_TObjAddAnimAllOwned(mobj->tobj, DP(HSD_TexAnim, matanim->texanim));
    }
}

void HSD_MObjReqAnimByFlags(HSD_MObj* mobj, f32 startframe, u32 flags)
{
    if (mobj == NULL) {
        return;
    }
    if (flags & MOBJ_ANIM) {
        HSD_AObjReqAnim(mobj->aobj, startframe);
    }
    HSD_TObjReqAnimAllByFlags(mobj->tobj, startframe, flags);
}

void HSD_MObjReqAnim(HSD_MObj* mobj, f32 startframe)
{
    HSD_MObjReqAnimByFlags(mobj, startframe, ALL_ANIM);
}

static void MObjUpdateFunc(void* obj, enum_t type, HSD_ObjData* val)
{
    HSD_MObj* mobj = obj;

    if (mobj == NULL) {
        return;
    }

    switch (type) {
    case HSD_A_M_AMBIENT_R:
        HSD_MatSet(mobj->mat, mobj->mat->ambient.r, (u8) (255.0 * val->fv));
        break;
    case HSD_A_M_AMBIENT_G:
        HSD_MatSet(mobj->mat, mobj->mat->ambient.g, (u8) (255.0 * val->fv));
        break;
    case HSD_A_M_AMBIENT_B:
        HSD_MatSet(mobj->mat, mobj->mat->ambient.b, (u8) (255.0 * val->fv));
        break;
    case HSD_A_M_DIFFUSE_R:
        HSD_MatSet(mobj->mat, mobj->mat->diffuse.r, (u8) (255.0 * val->fv));
        break;
    case HSD_A_M_DIFFUSE_G:
        HSD_MatSet(mobj->mat, mobj->mat->diffuse.g, (u8) (255.0 * val->fv));
        break;
    case HSD_A_M_DIFFUSE_B:
        HSD_MatSet(mobj->mat, mobj->mat->diffuse.b, (u8) (255.0 * val->fv));
        break;
    case HSD_A_M_ALPHA:
        HSD_MatSet(mobj->mat, mobj->mat->alpha, 1.0F - val->fv);
        break;
    case HSD_A_M_SPECULAR_R:
        HSD_MatSet(mobj->mat, mobj->mat->specular.r, (u8) (255.0 * val->fv));
        break;
    case HSD_A_M_SPECULAR_G:
        HSD_MatSet(mobj->mat, mobj->mat->specular.g, (u8) (255.0 * val->fv));
        break;
    case HSD_A_M_SPECULAR_B:
        HSD_MatSet(mobj->mat, mobj->mat->specular.b, (u8) (255.0 * val->fv));
        break;
    case HSD_A_M_PE_REF0:
        if (mobj->pe) {
            HSD_MatSet(mobj->pe, mobj->pe->ref0, (u8) (255.0 * val->fv));
        }
        break;
    case HSD_A_M_PE_REF1:
        if (mobj->pe) {
            HSD_MatSet(mobj->pe, mobj->pe->ref1, (u8) (255.0 * val->fv));
        }
        break;
    case HSD_A_M_PE_DSTALPHA:
        if (mobj->pe) {
            HSD_MatSet(mobj->pe, mobj->pe->dst_alpha, (u8) (255.0 * val->fv));
        }
        break;
    }
}

void HSD_MObjAnim(HSD_MObj* mobj)
{
    if (mobj == NULL) {
        return;
    }
    if (hsd_simpf()) {   /* (L-simperf: hints only, see jobj.c) */
        __builtin_prefetch(mobj->tobj);
    }
    HSD_AObjInterpretAnim(mobj->aobj, mobj, MObjUpdateFunc);
    HSD_TObjAnimAll(mobj->tobj);
}

static int MObjLoad(HSD_MObj* mobj, HSD_MObjDesc* desc)
{
    HSD_MaterialDesc* mat = DP(HSD_MaterialDesc, desc->mat);
    mobj->rendermode = desc->rendermode;
    HSD_MatTouch(mobj);
    mobj->tobj = HSD_TObjLoadDesc(DP(HSD_TObjDesc, desc->texdesc));
    mobj->mat = HSD_MaterialAlloc();
    HSD_MatTouch(mobj->mat);
    mobj->mat->ambient = mat->ambient;
    mobj->mat->diffuse = mat->diffuse;
    mobj->mat->specular = mat->specular;
    mobj->mat->alpha = mat->alpha;
    mobj->mat->shininess = mat->shininess;
    mobj->rendermode |= RENDER_TOON;
    if (desc->pedesc != 0) {
        mobj->pe = hsdAllocMemPiece(sizeof(HSD_PEDesc));
        HSD_MatTouch(mobj->pe);
        memcpy(mobj->pe, DP(HSD_PEDesc, desc->pedesc), sizeof(HSD_PEDesc));
    }
    mobj->aobj = NULL;
    return 0;
}

HSD_MObj* HSD_MObjLoadDesc(HSD_MObjDesc* mobjdesc)
{
    if (mobjdesc) {
        HSD_MObj* mobj;
        HSD_ClassInfo* info;

        if (!mobjdesc->class_name ||
            !(info = hsdSearchClassInfo(DP(char, mobjdesc->class_name))))
        {
            mobj = HSD_MObjAlloc();
        } else {
            mobj = hsdNew(info);
            HSD_ASSERT(353, mobj);
        }

        HSD_MOBJ_METHOD(mobj)->load(mobj, mobjdesc);
        HSD_MObjCompileTev(mobj);

        return mobj;
    } else {
        return NULL;
    }
}

/* Counts texture stages requested while building the current tree, so
 * HSD_TExpCompile can tell "no texture asked for" from "texture asked
 * for and then dropped during simplification". */
int pc_texp_tex_requested;

/* Cached once: getenv() scans the whole environment, and these guards sit on
 * per-draw paths where that cost is not acceptable even when the diagnostic
 * is switched off. */
static int pc_dbg(const char* name, int* cache)
{
    if (*cache < 0) {
        *cache = getenv(name) != NULL;
    }
    return *cache;
}

HSD_TExp* MObjMakeTExp(HSD_MObj* mobj, HSD_TObj* tobj_top, HSD_TExp** list)
{
    pc_texp_tex_requested = 0;
    HSD_TExp *diff, *spec, *ext, *alpha;
    HSD_TExp *exp, *exp_2, *exp_3;
    HSD_TObj *tobj, *tobj_2, *tobj_3, *tobj_4, *toon = NULL;
    u32 done = 0;

    u8 _[20];

    HSD_ASSERT(416, list);
    *list = NULL;
    for (tobj = tobj_top; tobj != NULL; tobj = tobj->next) {
        if (tobj_coord(tobj) == TEX_COORD_TOON) {
            toon = tobj;
        }
    }

    if (mobj->rendermode & RENDER_VERTEX) {
        exp = HSD_TExpTev(list);
        HSD_TExpOrder(exp, NULL, GX_COLOR0A0);
        HSD_TExpColorOp(exp, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_ENABLE);
        HSD_TExpColorIn(exp, HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_0, HSD_TEXP_ZERO,
                        HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_RGB, HSD_TEXP_RAS);
        HSD_TExpAlphaOp(exp, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_ENABLE);
        HSD_TExpAlphaIn(exp, HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_0, HSD_TEXP_ZERO,
                        HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_A, HSD_TEXP_RAS);
        diff = exp;
        alpha = exp;
    } else {
        /* HSD_MATRK-OK: the expression keeps the address to READ the colour at every set-up (HSD_TECnst.val) */
        HSD_TExp* diff_cnst =
            HSD_TExpCnst(&mobj->mat->diffuse, HSD_TE_RGB, HSD_TE_U8, list);
        HSD_TExp* alpha_cnst =
            HSD_TExpCnst(&mobj->mat->alpha, HSD_TE_X, HSD_TE_F32, list);

        exp = HSD_TExpTev(list);
        HSD_TExpColorOp(exp, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_ENABLE);
        HSD_TExpColorIn(exp, HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_0, HSD_TEXP_ZERO,
                        HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_RGB, diff_cnst);
        HSD_TExpAlphaOp(exp, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_ENABLE);
        HSD_TExpAlphaIn(exp, HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_0, HSD_TEXP_ZERO,
                        HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_X, alpha_cnst);
        diff = exp;
        alpha = exp;
    }

    for (tobj_2 = tobj_top; tobj_2 != NULL; tobj_2 = tobj_2->next) {
        if ((tobj_2->flags & (TEX_LIGHTMAP_DIFFUSE | TEX_LIGHTMAP_AMBIENT)) &&
            tobj_2->id != GX_TEXMAP_NULL)
        {
            pc_texp_tex_requested++;
            HSD_TOBJ_METHOD(tobj_2)->make_texp(
                tobj_2, (TEX_LIGHTMAP_DIFFUSE | TEX_LIGHTMAP_AMBIENT), done,
                &diff, &alpha, list);
        }
    }
    done |= (TEX_LIGHTMAP_DIFFUSE | TEX_LIGHTMAP_AMBIENT);
    if (mobj->rendermode & RENDER_DIFFUSE) {
        exp_2 = HSD_TExpTev(list);
        if (toon != NULL) {
            HSD_TExpOrder(exp_2, toon, GX_COLOR0A0);
            HSD_TExpColorOp(exp_2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1,
                            GX_ENABLE);
            HSD_TExpColorIn(exp_2, HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_RGB, diff,
                            HSD_TE_RGB, HSD_TEXP_TEX, HSD_TE_0, HSD_TEXP_ZERO);
        } else {
            HSD_TExpOrder(exp_2, NULL, GX_COLOR0A0);
            HSD_TExpColorOp(exp_2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1,
                            GX_ENABLE);
            HSD_TExpColorIn(exp_2, HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_RGB, diff,
                            HSD_TE_RGB, HSD_TEXP_RAS, HSD_TE_0, HSD_TEXP_ZERO);
        }
        diff = exp_2;
        HSD_TExpAlphaOp(exp_2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1,
                        GX_ENABLE);
        HSD_TExpAlphaIn(exp_2, HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_A, alpha,
                        HSD_TE_A, HSD_TEXP_RAS, HSD_TE_0, HSD_TEXP_ZERO);
        alpha = exp_2;
    }

    if (mobj->rendermode & RENDER_SPECULAR) {
        HSD_TExp* cnst =
            HSD_TExpCnst(&mobj->mat->specular, HSD_TE_RGB, HSD_TE_U8, list);
        exp_3 = HSD_TExpTev(list);
        HSD_TExpColorOp(exp_3, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1,
                        GX_ENABLE);
        HSD_TExpColorIn(exp_3, HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_0,
                        HSD_TEXP_ZERO, HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_RGB,
                        cnst);
        spec = exp_3;

        for (tobj_3 = tobj_top; tobj_3 != NULL; tobj_3 = tobj_3->next) {
            if ((tobj_3->flags & TEX_LIGHTMAP_SPECULAR) &&
                tobj_3->id != GX_TEXMAP_NULL)
            {
                pc_texp_tex_requested++;
                HSD_TOBJ_METHOD(tobj_3)->make_texp(
                    tobj_3, TEX_LIGHTMAP_SPECULAR, done, &spec, &alpha, list);
            }
        }
        done |= TEX_LIGHTMAP_SPECULAR;

        exp_3 = HSD_TExpTev(list);
        HSD_TExpOrder(exp_3, NULL, GX_COLOR1A1);
        HSD_TExpColorOp(exp_3, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1,
                        GX_ENABLE);
        HSD_TExpColorIn(exp_3, HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_RGB, spec,
                        HSD_TE_RGB, HSD_TEXP_RAS, HSD_TE_0, HSD_TEXP_ZERO);
        spec = exp_3;

        exp_3 = HSD_TExpTev(list);
        HSD_TExpColorOp(exp_3, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1,
                        GX_ENABLE);
        HSD_TExpColorIn(exp_3, HSD_TE_RGB, spec, HSD_TE_0, HSD_TEXP_ZERO,
                        HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_RGB, diff);
        diff = exp_3;
    }

    ext = diff;

    for (tobj_4 = tobj_top; tobj_4 != NULL; tobj_4 = tobj_4->next) {
        if ((tobj_4->flags & TEX_LIGHTMAP_EXT) && tobj_4->id != GX_TEXMAP_NULL)
        {
            pc_texp_tex_requested++;
            HSD_TOBJ_METHOD(tobj_4)->make_texp(tobj_4, TEX_LIGHTMAP_EXT, done,
                                               &ext, &alpha, list);
        }
    }

    /* MELEE_TEX_FLAGS=1: a material that has a tobj attached yet requested no
     * texture stage from ANY of the three loops (diffuse/ambient, specular,
     * ext) is one that will draw flat. Must sit after the ext loop, which is
     * the last one that can request. */
    static int c_texflags = -1;
    if (pc_dbg("MELEE_TEX_FLAGS", &c_texflags) && pc_texp_tex_requested == 0 &&
        tobj_top != NULL)
    {
        static unsigned long silent;
        HSD_TObj* t2;
        if (++silent <= 10) {
            OSReport("flat-material #%lu rendermode=%08x\n", silent,
                     mobj->rendermode);
            for (t2 = tobj_top; t2 != NULL; t2 = t2->next) {
                OSReport("   tobj flags=%08x lm=%08x id=%d\n", t2->flags,
                         tobj_lightmap(t2), t2->id);
            }
        }
    }

    if (ext != alpha || HSD_TExpGetType(ext) != HSD_TE_TEV ||
        HSD_TExpGetType(alpha) != HSD_TE_TEV)
    {
        exp_2 = HSD_TExpTev(list);
        HSD_TExpColorOp(exp_2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1,
                        GX_ENABLE);
        HSD_TExpColorIn(exp_2, HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_0,
                        HSD_TEXP_ZERO, HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_RGB,
                        ext);
        HSD_TExpAlphaOp(exp_2, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1,
                        GX_ENABLE);
        HSD_TExpAlphaIn(exp_2, HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_0,
                        HSD_TEXP_ZERO, HSD_TE_0, HSD_TEXP_ZERO, HSD_TE_A,
                        alpha);
        return exp_2;
    }

    return ext;
}

static void lean_tev_evict(HSD_MObj* mobj);
static void hsdn_invalidate_mobj_cache(HSD_MObj* mobj);

void HSD_MObjCompileTev(HSD_MObj* mobj)
{
    HSD_TObj *tobj, **tail;
    HSD_TExp* texp;

    tail = NULL;
    if (mobj != NULL) {
        /* HSD_MATRK-OK: linked for this call only, and the cache is dropped */
        lean_tev_evict(mobj);
        hsdn_invalidate_mobj_cache(mobj);
        if (mobj->tevdesc != NULL) {
            HSD_TExpFreeTevDesc(mobj->tevdesc);
            mobj->tevdesc = NULL;
        }
        if (mobj->texp != NULL) {
            HSD_TExpFreeList(mobj->texp, HSD_TE_ALL, 1);
            mobj->texp = NULL;
        }
        tobj = mobj->tobj;
        if (mobj->rendermode & RENDER_SHADOW) {
            if (tobj_shadows != NULL) {
                tail = &tobj;
                while (*tail != NULL) {
                    tail = &(*tail)->next;
                }
                *tail = tobj_shadows;
            }
        }
        if (mobj->rendermode & RENDER_TOON) {
            if (tobj_toon != NULL && tobj_toon->imagedesc != NULL) {
                tobj_toon->next = tobj;
                tobj = tobj_toon;
            }
        }
        HSD_TObjAssignResources(tobj);
        texp = HSD_MOBJ_METHOD(mobj)->make_texp(mobj, tobj, &mobj->texp);
        HSD_TExpCompile(texp, &mobj->tevdesc, &mobj->texp);
        if (tail != NULL) {
            *tail = NULL;
        }
    }
}

#ifdef MUST_MATCH
#pragma push
#pragma force_active on
static char unused1[] = "hsdIsDescendantOf(info, &hsdMObj)";
#endif

#define LEAN_TEV_CAP 256u

typedef struct {
    HSD_MObj* mobj;
    HSD_TExpTevDesc* tevdesc;
    HSD_TExp* texp;
    u8 has_shadow;
} LeanTevEntry;

static LeanTevEntry s_lean_tev_cache[LEAN_TEV_CAP];
static int s_skip_mobj_unset = -1;
static int s_mobj_unset_pending = 0;

int hsd_MObjSkipUnsetEnabled(void)
{
    if (s_skip_mobj_unset < 0) {
        const char* e = getenv("MELEE_SKIP_MOBJ_UNSET");
        s_skip_mobj_unset = (e != NULL && e[0] == '0') ? 0 : 1;
    }
    return s_skip_mobj_unset;
}

void hsd_MObjMarkSetupDone(void)
{
    s_mobj_unset_pending = 1;
}

void hsd_MObjFlushUnset(void)
{
    hsdn_clear_active_mobj();
    hsd_native_leave_to_raw_gx();
    if (s_mobj_unset_pending) {
        s_mobj_unset_pending = 0;
        HSD_TObjSetup(NULL);
    }
}

#define HSDN_EXT_SETUP_CAP 8u
static HSD_MObjSetupFunc s_hsdn_ext_setups[HSDN_EXT_SETUP_CAP];
static u32 s_hsdn_ext_setup_count = 0;

void hsd_MObjRegisterNativeSetup(HSD_MObjSetupFunc fn)
{
    u32 i;
    if (fn == NULL) {
        return;
    }
    for (i = 0; i < s_hsdn_ext_setup_count; i++) {
        if (s_hsdn_ext_setups[i] == fn) {
            return;
        }
    }
    if (s_hsdn_ext_setup_count < HSDN_EXT_SETUP_CAP) {
        s_hsdn_ext_setups[s_hsdn_ext_setup_count++] = fn;
    }
}

int hsd_MObjIsNativeSetup(HSD_MObjSetupFunc fn)
{
    u32 i;
    if (fn == HSD_MObjSetup) {
        return 1;
    }
    for (i = 0; i < s_hsdn_ext_setup_count; i++) {
        if (s_hsdn_ext_setups[i] == fn) {
            return 1;
        }
    }
    return 0;
}

static LeanTevEntry* lean_tev_slot(HSD_MObj* mobj)
{
    uintptr_t key = (uintptr_t) mobj;
    return &s_lean_tev_cache[((key >> 4) ^ (key >> 12)) & (LEAN_TEV_CAP - 1u)];
}

static void lean_tev_evict(HSD_MObj* mobj)
{
    LeanTevEntry* e = lean_tev_slot(mobj);
    if (e->mobj == mobj) {
        if (e->tevdesc != NULL) {
            HSD_TExpFreeTevDesc(e->tevdesc);
            e->tevdesc = NULL;
        }
        if (e->texp != NULL) {
            HSD_TExpFreeList(e->texp, HSD_TE_ALL, 1);
            e->texp = NULL;
        }
        e->mobj = NULL;
        e->has_shadow = 0;
    }
}

static void lean_tev_setup(HSD_MObj* mobj, HSD_TObj* tobj)
{
    LeanTevEntry* e = lean_tev_slot(mobj);
    u8 has_shadow =
        ((mobj->rendermode & RENDER_SHADOW) && tobj_shadows != NULL) ? 1 : 0;

    if (e->mobj != mobj || e->has_shadow != has_shadow || e->tevdesc == NULL) {
        HSD_TExp* texp;
        u32 saved_mode = mobj->rendermode;
        if (e->tevdesc != NULL) {
            HSD_TExpFreeTevDesc(e->tevdesc);
            e->tevdesc = NULL;
        }
        if (e->texp != NULL) {
            HSD_TExpFreeList(e->texp, HSD_TE_ALL, 1);
            e->texp = NULL;
        }
        e->mobj = mobj;
        e->has_shadow = has_shadow;
        /* Temporarily clear RENDER_SPECULAR so MObjMakeTExp omits the
         * COLOR1A1 specular TEV stages without mutating mobj->rendermode
         * or mobj->tevdesc across frames/reflectors. */
        mobj->rendermode = saved_mode & ~RENDER_SPECULAR;
        texp = HSD_MOBJ_METHOD(mobj)->make_texp(mobj, tobj, &e->texp);
        HSD_TExpCompile(texp, &e->tevdesc, &e->texp);
        mobj->rendermode = saved_mode;
    }
    HSD_ASSERT(624, e->tevdesc);
    HSD_TExpSetupTev(e->tevdesc, e->texp);
}

void MObjSetupTev(HSD_MObj* mobj, HSD_TObj* tobj, u32 arg2)
{
    if ((mobj->rendermode & RENDER_SPECULAR) && !(arg2 & RENDER_SPECULAR)) {
        lean_tev_setup(mobj, tobj);
    } else {
        HSD_ASSERT(624, mobj->tevdesc);
        HSD_TExpSetupTev(mobj->tevdesc, mobj->texp);
    }
    HSD_TObjSetupVolatileTev(tobj, arg2);
}

static void MObjSetupBodyWithModeAndPE(HSD_MObj* mobj, u32 rendermode,
                                       const HSD_PEDesc* custom_pe)
{
    HSD_TObj *tobj, **tail;

    s_mobj_unset_pending = 0;
    HSD_StateInitTev();
    HSD_SetMaterialColor(mobj->mat->ambient, mobj->mat->diffuse,
                         mobj->mat->specular, mobj->mat->alpha);
    if (rendermode & RENDER_SPECULAR) {
        HSD_SetMaterialShininess(mobj->mat->shininess);
    }

    /* HSD_MATRK-OK: linked for this set-up only; the material's own chain is put back at the end, tobj_toon is in no material's chain */
    tobj = mobj->tobj;
    tail = NULL;

    if ((rendermode & RENDER_SHADOW) && tobj_shadows != NULL) {
        tail = &tobj;
        while (*tail != NULL) {
            tail = &(*tail)->next;
        }
        *tail = tobj_shadows;
    }
    if ((rendermode & RENDER_TOON) && tobj_toon != NULL &&
        tobj_toon->imagedesc != NULL)
    {
        tobj_toon->next = tobj;
        tobj = tobj_toon;
    }
    /* MELEE_MOBJ_MARK=1: tag the following draws with whether this
     * material had a texture, so aurora can report untextured draws that
     * came from a material that DID have one. The marker travels in the
     * GX FIFO, so it stays ordered across the command-processor thread. */
    static int c_mobjmark = -1;
    if (pc_dbg("MELEE_MOBJ_MARK", &c_mobjmark)) {
        GXInsertDebugMarker(tobj != NULL ? "1" : "2");
    }
    HSD_TObjSetup(tobj);
    HSD_TObjSetupTextureCoordGen(tobj);
    HSD_MOBJ_METHOD(mobj)->setup_tev(mobj, tobj, rendermode);
    HSD_SetupRenderModeWithCustomPE(
        rendermode, custom_pe != NULL ? (HSD_PEDesc*) custom_pe : mobj->pe);
    if (tail != NULL) {
        *tail = NULL;
    }
}

static void MObjSetupBodyWithMode(HSD_MObj* mobj, u32 rendermode)
{
    MObjSetupBodyWithModeAndPE(mobj, rendermode, NULL);
}

static void MObjSetupBody(HSD_MObj* mobj, u32 rendermode)
{
    (void) rendermode;
    MObjSetupBodyWithMode(mobj, mobj->rendermode);
}

/* hsdnative (sdk-gx/port/gx_fifo_gc.c, MELEE_HSD_NATIVE): the state this material writes is captured, kept as an immutable list in a pool and called
 * by one command; the front end replays what it already resolved. The SDK side is absent in the stub build: the weak symbols are then null. */
#if defined(__GNUC__)
extern int __PortGXRecBegin(const void* key) __attribute__((weak));
extern void __PortGXRecEnd(const void* key) __attribute__((weak));
#define HSDN_BEGIN(k) (__PortGXRecBegin != NULL && __PortGXRecBegin(k))
#define HSDN_END(k) __PortGXRecEnd(k)
#else
#define HSDN_BEGIN(k) 0
#define HSDN_END(k) ((void) 0)
#endif

static inline uint32_t hsdn_pack_gxcolor(GXColor c)
{
    return ((uint32_t) c.r << 24) | ((uint32_t) c.g << 16) |
           ((uint32_t) c.b << 8) | (uint32_t) c.a;
}

static inline uint32_t hsdn_pack_mat_rgba(const HSD_Material* m)
{
    u8 a = (u8) (255.0 * m->alpha);
    return ((uint32_t) m->diffuse.r << 24) | ((uint32_t) m->diffuse.g << 16) |
           ((uint32_t) m->diffuse.b << 8) | (uint32_t) a;
}

static inline uint32_t hsdn_compute_chan_amb_rgba(GXColor mat_ambient)
{
    uint32_t aa;
    if (g_hsdn_lobj_amb_flags & 4u) {
        uint32_t la = g_hsdn_lobj_amb_rgba;
        uint32_t ma = hsdn_pack_gxcolor(mat_ambient);
        /* x / 255 for x <= 255 * 255 as (x * 0x8081) >> 23: identical for every such x (checked exhaustively), and no
         * library division call on the Cortex-A9 (no hardware divide); L-simperf. */
        u8 rr = (u8) (((((ma >> 24) & 0xFFu) * ((la >> 24) & 0xFFu)) * 0x8081u) >> 23);
        u8 gg = (u8) (((((ma >> 16) & 0xFFu) * ((la >> 16) & 0xFFu)) * 0x8081u) >> 23);
        u8 bb = (u8) (((((ma >> 8) & 0xFFu) * ((la >> 8) & 0xFFu)) * 0x8081u) >> 23);
        aa = (((ma & 0xFFu) * (la & 0xFFu)) * 0x8081u) >> 23;
        if (g_hsdn_lobj_amb_alpha <= 0xFFu) {
            aa = g_hsdn_lobj_amb_alpha;
        }
        return ((uint32_t) rr << 24) | ((uint32_t) gg << 16) |
               ((uint32_t) bb << 8) | aa;
    }
    aa = (g_hsdn_lobj_amb_alpha <= 0xFFu) ? g_hsdn_lobj_amb_alpha : 0xFFu;
    return aa;
}

static int hsdn_patch_amb_enabled(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char* e = getenv("MELEE_HSDN_PATCH_AMB");
        cached = (e != NULL && e[0] == '0') ? 0 : 1;
    }
    return cached;
}

static int hsdn_patch_tev_enabled(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char* e = getenv("MELEE_HSDN_PATCH_TEV");
        cached = (e != NULL && e[0] == '0') ? 0 : 1;
    }
    return cached;
}

static HSD_TExp* hsdn_get_active_texp(HSD_MObj* mobj, u32 rendermode,
                                      int* out_ok)
{
    *out_ok = 0;
    if (HSD_MOBJ_METHOD(mobj)->setup_tev != MObjSetupTev) {
        return NULL;
    }
    if ((mobj->rendermode & RENDER_SPECULAR) && !(rendermode & RENDER_SPECULAR))
    {
        LeanTevEntry* e = lean_tev_slot(mobj);
        u8 has_shadow =
            ((mobj->rendermode & RENDER_SHADOW) && tobj_shadows != NULL) ? 1 : 0;
        if (e->mobj != mobj || e->has_shadow != has_shadow || e->tevdesc == NULL)
        {
            return NULL;
        }
        *out_ok = 1;
        return e->texp;
    }
    if (mobj->tevdesc == NULL) {
        return NULL;
    }
    *out_ok = 1;
    return mobj->texp;
}

static void hsdn_eval_texp_regs(HSD_TExp* texp, uint32_t out_rgba[7],
                                uint8_t* out_mask)
{
    GXColor reg[8] = { { 0 } };
    uint32_t changed = 0;
    int i;
    HSD_TECnst* clist = (texp != NULL) ? &texp->cnst : NULL;

    while (clist != NULL) {
        if (clist->type == HSD_TE_CNST && clist->reg < 8) {
            changed |= (1u << clist->reg);
            if (clist->comp == HSD_TE_RGB) {
                switch (clist->ctype) {
                case HSD_TE_U8: {
                    GXColor col = *(GXColor*) clist->val;
                    col.a = reg[clist->reg].a;
                    reg[clist->reg] = col;
                    break;
                }
                case HSD_TE_U32: {
                    u32* ptr = (u32*) clist->val;
                    reg[clist->reg].r = (u8) (ptr[0] < 0x100 ? ptr[0] : 0xFF);
                    reg[clist->reg].g = (u8) (ptr[1] < 0x100 ? ptr[1] : 0xFF);
                    reg[clist->reg].b = (u8) (ptr[2] < 0x100 ? ptr[2] : 0xFF);
                    break;
                }
                default: {
                    int r, g, b;
                    switch (clist->ctype) {
                    case HSD_TE_U16: {
                        u16* ptr = (u16*) clist->val;
                        r = ptr[0];
                        g = ptr[1];
                        b = ptr[2];
                        break;
                    }
                    case HSD_TE_F32: {
                        f32* ptr = (f32*) clist->val;
                        r = (int) (0xFF * ptr[0]);
                        g = (int) (0xFF * ptr[1]);
                        b = (int) (0xFF * ptr[2]);
                        break;
                    }
                    default: {
                        f64* ptr = (f64*) clist->val;
                        r = (int) (0xFF * ptr[0]);
                        g = (int) (0xFF * ptr[1]);
                        b = (int) (0xFF * ptr[2]);
                        break;
                    }
                    }
                    reg[clist->reg].r =
                        (u8) (r > 0xFF ? 0xFF : r < 0 ? 0 : r);
                    reg[clist->reg].g =
                        (u8) (g > 0xFF ? 0xFF : g < 0 ? 0 : g);
                    reg[clist->reg].b =
                        (u8) (b > 0xFF ? 0xFF : b < 0 ? 0 : b);
                    break;
                }
                }
            } else {
                int x;
                u8 val;
                switch (clist->ctype) {
                case HSD_TE_U8:
                    x = *(u8*) clist->val;
                    val = (u8) x;
                    break;
                case HSD_TE_U16:
                    x = *(u16*) clist->val;
                    val = (u8) (x > 0xFF ? 0xFF : x < 0 ? 0 : x);
                    break;
                case HSD_TE_U32:
                    x = (int) *(u32*) clist->val;
                    val = (u8) (x > 0xFF ? 0xFF : x < 0 ? 0 : x);
                    break;
                case HSD_TE_F32:
                    x = (int) (0xFF * *(f32*) clist->val);
                    val = (u8) (x > 0xFF ? 0xFF : x < 0 ? 0 : x);
                    break;
                default:
                    x = (int) (0xFF * *(f64*) clist->val);
                    val = (u8) (x > 0xFF ? 0xFF : x < 0 ? 0 : x);
                    break;
                }
                if (clist->reg < 4) {
                    switch (clist->idx) {
                    case 0:
                        reg[clist->reg].r = val;
                        break;
                    case 1:
                        reg[clist->reg].g = val;
                        break;
                    case 2:
                        reg[clist->reg].b = val;
                        break;
                    default:
                        reg[clist->reg].a = val;
                        break;
                    }
                } else if (clist->idx == 3) {
                    reg[clist->reg].a = val;
                } else {
                    reg[clist->reg].r = val;
                    reg[clist->reg].g = val;
                    reg[clist->reg].b = val;
                }
            }
        }
        clist = (clist->next != NULL) ? &clist->next->cnst : NULL;
    }

    *out_mask = (uint8_t) (changed & 0x7Fu);
    for (i = 0; i < 7; i++) {
        out_rgba[i] = (changed & (1u << i)) ? hsdn_pack_gxcolor(reg[i]) : 0u;
    }
}

typedef struct HsdTobjDescSnapshot {
    void* tlut_lut;
    u16 tlut_n_entries;
    u16 tlut_fmt;
    u16 img_width;
    u16 img_height;
    u32 img_format;
    u8 img_mipmap;
} HsdTobjDescSnapshot;

#define HSDN_MOBJ_CACHE_SLOTS 4u

typedef struct HsdMobjCacheEx {
    HsdMobjCache base;
    HsdTobjDescSnapshot tobj_desc[HSDN_MAX_MOBJ_TOBJ];
    u8 custom_pe_tag;
} HsdMobjCacheEx;

/* What the last complete check of this material found unchanged, in one place (matrk.h; MELEE_MATRK).  While `sum` is still the sum of the
 * counters of every object that check read, and the few globals it read are the same, checking again would give the same answer: slot `mc` is
 * right as it is.  Set only after a check that needed no patch. */
#define HSDN_KNOWN_MAX 28u
typedef struct HsdMobjKnown {
    HsdMobjCache* mc; /* NULL: nothing known */
    uint32_t sum;
    uint32_t rendermode;
    uint32_t lobj_sig;
    uint32_t amb_rgba, amb_flags, amb_alpha;
    uint32_t cobj_epoch;
    float shininess;
    uint32_t custom_pe[3]; /* a caller's own HSD_PEDesc is not tracked: its bytes */
    u8 custom_pe_tag;
    u8 has_custom_pe;
    u8 needs_cobj; /* has a highlight / shadow texture: its matrix depends on the camera */
    u8 n;
    u16 bucket[HSDN_KNOWN_MAX];
} HsdMobjKnown;

typedef struct HsdMobjCacheMulti {
    HsdMobjKnown known; /* (first: the only part an unchanged material touches) */
    HsdMobjCacheEx slots[HSDN_MOBJ_CACHE_SLOTS];
    u8 lru_order[HSDN_MOBJ_CACHE_SLOTS];
    u8 lru_init;
    HSD_MObj* owner;
    struct HsdMobjCacheMulti* prev;
    struct HsdMobjCacheMulti* next;
} HsdMobjCacheMulti;

static HsdMobjCacheMulti* s_hsdn_mobj_list = NULL;
static uint32_t s_hsdn_mobj_live_count = 0;

static void hsdn_mobj_list_add(HsdMobjCacheMulti* multi, HSD_MObj* owner)
{
    multi->owner = owner;
    multi->prev = NULL;
    multi->next = s_hsdn_mobj_list;
    if (s_hsdn_mobj_list != NULL) {
        s_hsdn_mobj_list->prev = multi;
    }
    s_hsdn_mobj_list = multi;
    s_hsdn_mobj_live_count++;
}

static void hsdn_mobj_list_remove(HsdMobjCacheMulti* multi)
{
    if (multi->prev != NULL) {
        multi->prev->next = multi->next;
    } else if (s_hsdn_mobj_list == multi) {
        s_hsdn_mobj_list = multi->next;
    }
    if (multi->next != NULL) {
        multi->next->prev = multi->prev;
    }
    multi->prev = NULL;
    multi->next = NULL;
    multi->owner = NULL;
    if (s_hsdn_mobj_live_count > 0) {
        s_hsdn_mobj_live_count--;
    }
}

static int hsdn_mobj_release_handles(HsdMobjCacheMulti* multi, int clear_owner,
                                     uint32_t* out_freed_handles)
{
    u32 i;
    int pending = 0;
    multi->known.mc = NULL;
    if (clear_owner && multi->owner != NULL) {
        multi->owner->native_cache = NULL;
    }
    multi->owner = NULL;
    for (i = 0; i < HSDN_MOBJ_CACHE_SLOTS; i++) {
        HsdMobjCache* mc = &multi->slots[i].base;
        if (g_hsdn_active_mc == mc) {
            hsdn_clear_active_mobj();
        }
        if (mc->mobj_handle != 0) {
            if (hsd_native_p2_active()) {
                uint32_t tok = 0;
                HsdNativeMobjFreePkt* pkt =
                    (HsdNativeMobjFreePkt*) __PortGXHsdnAlloc(
                        sizeof(HsdNativeMobjFreePkt), &tok);
                if (pkt != NULL) {
                    pkt->hdr.tag = HSDN_MOBJ_FREE;
                    pkt->hdr.flags = 0;
                    pkt->hdr.bytes =
                        (uint16_t) sizeof(HsdNativeMobjFreePkt);
                    pkt->mobj_handle = mc->mobj_handle;
                    __PortGXHsdnEmit(tok);
                    if (__PortGXHsdnFreeMobjHandle != NULL) {
                        __PortGXHsdnFreeMobjHandle(mc->mobj_handle);
                    }
                    mc->mobj_handle = 0;
                    mc->valid = 0;
                    if (out_freed_handles != NULL) {
                        (*out_freed_handles)++;
                    }
                } else {
                    pending = 1;
                }
            } else {
                pending = 1;
            }
        }
    }
    return pending;
}

uint32_t HSD_MObjNativeGetLiveCount(void)
{
    return s_hsdn_mobj_live_count;
}

/* PORT: blocks whose owner MObj is gone but whose vgx handle could not be released yet (no packet space, or the native
 * path inactive) stay on the list as "pending" (owner == NULL). HSD_MObjNativeResetAll retries them at every scene reset;
 * HSD_MObjNativeReapPending then force-frees what is still left: after the vgx scene-reset sentinel was emitted and the
 * front end drained (vgx_was_reset), every vgx mobj entry is gone, so the handle ids go back to the allocator too; with the
 * native path inactive nothing can be emitted, so the block is freed and its id is retired (never reused, no aliasing;
 * the vgx entry dies at the next sentinel). Returns the blocks freed. */
static uint32_t s_hsdn_mobj_reaped_total;

uint32_t HSD_MObjNativeGetPendingCount(void)
{
    uint32_t n = 0;
    HsdMobjCacheMulti* cur;
    for (cur = s_hsdn_mobj_list; cur != NULL; cur = cur->next) {
        if (cur->owner == NULL) {
            n++;
        }
    }
    return n;
}

uint32_t HSD_MObjNativeGetReapedTotal(void)
{
    return s_hsdn_mobj_reaped_total;
}

uint32_t HSD_MObjNativeReapPending(int vgx_was_reset)
{
    HsdMobjCacheMulti* cur = s_hsdn_mobj_list;
    uint32_t reaped = 0;
    int can_free = vgx_was_reset || !hsd_native_p2_active();
    if (!can_free) {
        return 0;
    }
    while (cur != NULL) {
        HsdMobjCacheMulti* next = cur->next;
        if (cur->owner == NULL) {
            u32 i;
            for (i = 0; i < HSDN_MOBJ_CACHE_SLOTS; i++) {
                HsdMobjCache* mc = &cur->slots[i].base;
                if (g_hsdn_active_mc == mc) {
                    hsdn_clear_active_mobj();
                }
                if (mc->mobj_handle != 0) {
                    if (vgx_was_reset && __PortGXHsdnFreeMobjHandle != NULL) {
                        __PortGXHsdnFreeMobjHandle(mc->mobj_handle);
                    }
                    mc->mobj_handle = 0;
                    mc->valid = 0;
                }
            }
            hsdn_mobj_list_remove(cur);
            free(cur);
            reaped++;
        }
        cur = next;
    }
    s_hsdn_mobj_reaped_total += reaped;
    return reaped;
}

uint32_t HSD_MObjNativeResetAll(int clear_owner, uint32_t* out_freed_handles)
{
    HsdMobjCacheMulti* cur = s_hsdn_mobj_list;
    uint32_t freed_blocks = 0;
    uint32_t freed_handles = 0;
    hsdn_clear_active_mobj();
    while (cur != NULL) {
        HsdMobjCacheMulti* next = cur->next;
        if (!hsdn_mobj_release_handles(cur, clear_owner, &freed_handles)) {
            hsdn_mobj_list_remove(cur);
            free(cur);
            freed_blocks++;
        }
        cur = next;
    }
    if (out_freed_handles != NULL) {
        *out_freed_handles = freed_handles;
    }
    return freed_blocks;
}

static inline void hsdn_lru_init_if_needed(HsdMobjCacheMulti* multi)
{
    if (!multi->lru_init) {
        u32 i;
        for (i = 0; i < HSDN_MOBJ_CACHE_SLOTS; i++) {
            multi->lru_order[i] = (u8) i;
        }
        multi->lru_init = 1;
    }
}

static inline void hsdn_lru_touch(HsdMobjCacheMulti* multi, u32 slot_idx)
{
    u32 pos = 0;
    hsdn_lru_init_if_needed(multi);
    while (pos < HSDN_MOBJ_CACHE_SLOTS && multi->lru_order[pos] != slot_idx) {
        pos++;
    }
    if (pos >= HSDN_MOBJ_CACHE_SLOTS) {
        pos = HSDN_MOBJ_CACHE_SLOTS - 1u;
    }
    while (pos > 0) {
        multi->lru_order[pos] = multi->lru_order[pos - 1u];
        pos--;
    }
    multi->lru_order[0] = (u8) slot_idx;
}

static void hsdn_invalidate_mobj_cache(HSD_MObj* mobj)
{
    if (mobj->native_cache != NULL) {
        HsdMobjCacheMulti* multi = (HsdMobjCacheMulti*) mobj->native_cache;
        u32 i;
        multi->known.mc = NULL;
        for (i = 0; i < HSDN_MOBJ_CACHE_SLOTS; i++) {
            multi->slots[i].base.valid = 0;
            if (g_hsdn_active_mc == &multi->slots[i].base) {
                hsdn_clear_active_mobj();
            }
        }
    }
}

static void hsdn_fill_mobj_cache_meta(HSD_MObj* mobj, u32 rendermode,
                                      const HSD_PEDesc* custom_pe,
                                      u8 custom_pe_tag, HsdMobjCache* mc)
{
    HsdMobjCacheEx* ex = (HsdMobjCacheEx*) mc;
    const HSD_PEDesc* eff_pe = custom_pe != NULL ? custom_pe : mobj->pe;
    HSD_TObj* t;
    uint32_t n = 0;
    ex->custom_pe_tag = custom_pe_tag;
    mc->rendermode = rendermode;
    mc->lobj_sig = g_hsdn_lobj_sig;
    mc->toon_epoch = g_hsdn_toon_epoch;
    mc->cobj_epoch = g_hsdn_cobj_epoch;
    mc->has_toon = (u8) ((rendermode & RENDER_TOON) && tobj_toon != NULL &&
                         tobj_toon->imagedesc != NULL);
    mc->pe_ptr = (void*) eff_pe;
    if (eff_pe != NULL) {
        mc->pe_flags = eff_pe->flags;
        mc->pe_type = eff_pe->type;
        mc->pe_src_factor = eff_pe->src_factor;
        mc->pe_dst_factor = eff_pe->dst_factor;
        mc->pe_logic_op = eff_pe->logic_op;
        mc->pe_z_comp = eff_pe->z_comp;
        mc->pe_alpha_comp0 = eff_pe->alpha_comp0;
        mc->pe_alpha_op = eff_pe->alpha_op;
        mc->pe_alpha_comp1 = eff_pe->alpha_comp1;
        mc->pe_ref0 = eff_pe->ref0;
        mc->pe_ref1 = eff_pe->ref1;
        mc->pe_dst_alpha = eff_pe->dst_alpha;
    }
    mc->mat_specular_rgba = hsdn_pack_gxcolor(mobj->mat->specular);
    mc->mat_ambient_rgba = hsdn_pack_gxcolor(mobj->mat->ambient);
    mc->lobj_amb_rgba = g_hsdn_lobj_amb_rgba;
    mc->last_mat_rgba = hsdn_pack_mat_rgba(mobj->mat);
    mc->last_amb_rgba = hsdn_compute_chan_amb_rgba(mobj->mat->ambient);
    mc->has_nrm_tex = 0;
    mc->has_hilight_or_shadow = 0;

    for (t = mobj->tobj; t != NULL && n < HSDN_MAX_MOBJ_TOBJ; t = t->next, n++) {
        HsdTobjCacheEntry* e = &mc->tobj[n];
        HsdTobjDescSnapshot* d = &ex->tobj_desc[n];
        uint32_t coord = tobj_coord(t);
        e->tobj = t;
        e->imagedesc = t->imagedesc;
        e->image_ptr = t->imagedesc ? (void*) (uintptr_t) t->imagedesc->image_ptr : NULL;
        e->tlut = t->tlut;
        e->tlut_no = t->tlut_no;
        if (t->tlut != NULL) {
            d->tlut_lut = t->tlut->lut;
            d->tlut_n_entries = t->tlut->n_entries;
            d->tlut_fmt = (u16) t->tlut->fmt;
        } else {
            d->tlut_lut = NULL;
            d->tlut_n_entries = 0;
            d->tlut_fmt = 0;
        }
        if (t->imagedesc != NULL) {
            d->img_width = t->imagedesc->width;
            d->img_height = t->imagedesc->height;
            d->img_format = (u32) t->imagedesc->format;
            d->img_mipmap = (u8) t->imagedesc->mipmap;
        } else {
            d->img_width = 0;
            d->img_height = 0;
            d->img_format = 0;
            d->img_mipmap = 0;
        }
        e->lod = t->lod;
        e->tev = t->tev;
        e->lod_bias = t->lod ? t->lod->LODBias : 0.0f;
        e->blending = t->blending;
        e->flags_static = t->flags & ~TEX_MTX_DIRTY;
        e->id = t->id;
        e->src = t->src;
        e->wrap_s = t->wrap_s;
        e->wrap_t = t->wrap_t;
        e->repeat_s = t->repeat_s;
        e->repeat_t = t->repeat_t;
        e->mag_filt = t->magFilt;
        e->mtx_id = t->mtxid;
        e->coord = t->coord;
        if (t->tev != NULL) {
            e->tev_active = t->tev->active;
            e->tev_konst = hsdn_pack_gxcolor(t->tev->konst);
            e->tev_0 = hsdn_pack_gxcolor(t->tev->tev0);
            e->tev_1 = hsdn_pack_gxcolor(t->tev->tev1);
        } else {
            e->tev_active = 0;
            e->tev_konst = e->tev_0 = e->tev_1 = 0;
        }
        e->is_hilight_or_shadow = (u8) (coord == TEX_COORD_HILIGHT || coord == TEX_COORD_SHADOW);
        e->is_post = (u8) (t->mtxid >= 64u);
        if (coord == TEX_COORD_REFLECTION || coord == TEX_COORD_HILIGHT) {
            mc->has_nrm_tex = 1;
        }
        if (e->is_hilight_or_shadow) {
            mc->has_hilight_or_shadow = 1;
        }
        memcpy(e->last_mtx, t->mtx, sizeof(e->last_mtx));
    }
    mc->n_tobj = (u8) n;
}

/* PORT (L-simperf): equality of 4-byte-aligned float data word by word, without the library call GCC emits on ARM for these
 * compares (11 calls inside HSD_PObjDisp alone). Same answer as the byte compare for every input. */
static inline int hsd_words_eq(const void* a, const void* b, unsigned n)
{
    const u32* x = (const u32*) a;
    const u32* y = (const u32*) b;
    u32 d = 0;
    unsigned i;
    for (i = 0; i < n; i++) {
        d |= x[i] ^ y[i];
    }
    return d == 0;
}

static int hsdn_check_mobj_cache(HSD_MObj* mobj, u32 rendermode,
                                 const HSD_PEDesc* custom_pe, u8 custom_pe_tag,
                                 HsdMobjCache* mc, int* out_patch_scratch,
                                 int* out_patch_texmtx, int* out_patch_pe,
                                 int* out_patch_amb, int* out_patch_mat,
                                 int* out_patch_tev)
{
    const HsdMobjCacheEx* ex = (const HsdMobjCacheEx*) mc;
    const HSD_PEDesc* eff_pe = custom_pe != NULL ? custom_pe : mobj->pe;
    HSD_TObj* t;
    uint32_t n = 0;
    u8 has_toon;
    uint32_t mat_rgba;

    *out_patch_scratch = 0;
    *out_patch_texmtx = 0;
    *out_patch_pe = 0;
    *out_patch_amb = 0;
    *out_patch_mat = 0;
    *out_patch_tev = 0;

    if (!mc->valid) return 0;
    if (ex->custom_pe_tag != custom_pe_tag) return 0;
    if (mc->rendermode != rendermode) return 0;
    if (mc->lobj_sig != g_hsdn_lobj_sig) return 0;
    has_toon = (u8) ((rendermode & RENDER_TOON) && tobj_toon != NULL &&
                     tobj_toon->imagedesc != NULL);
    if (has_toon != mc->has_toon) return 0;
    if (has_toon && mc->toon_epoch != g_hsdn_toon_epoch) return 0;
    if (mc->pe_ptr != (void*) eff_pe) return 0;
    if (eff_pe != NULL) {
        if (mc->pe_flags != eff_pe->flags || mc->pe_type != eff_pe->type ||
            mc->pe_src_factor != eff_pe->src_factor ||
            mc->pe_dst_factor != eff_pe->dst_factor ||
            mc->pe_logic_op != eff_pe->logic_op ||
            mc->pe_z_comp != eff_pe->z_comp ||
            mc->pe_alpha_comp0 != eff_pe->alpha_comp0 ||
            mc->pe_alpha_op != eff_pe->alpha_op ||
            mc->pe_alpha_comp1 != eff_pe->alpha_comp1)
        {
            return 0;
        }
        if (mc->pe_ref0 != eff_pe->ref0 || mc->pe_ref1 != eff_pe->ref1 ||
            mc->pe_dst_alpha != eff_pe->dst_alpha)
        {
            *out_patch_pe = 1;
        }
    }
    if ((rendermode & RENDER_SPECULAR) &&
        mc->mat_specular_rgba != hsdn_pack_gxcolor(mobj->mat->specular))
    {
        if (hsdn_patch_tev_enabled()) {
            *out_patch_tev = 1;
        } else {
            *out_patch_scratch = 1;
        }
    }
    mat_rgba = hsdn_pack_mat_rgba(mobj->mat);
    if (mat_rgba != mc->last_mat_rgba) {
        if (rendermode & RENDER_VERTEX) {
            *out_patch_mat = 1;
        } else if (hsdn_patch_tev_enabled()) {
            *out_patch_tev = 1;
        } else {
            *out_patch_scratch = 1;
        }
    }
    if ((rendermode & 7u) == 4u) {
        uint32_t eff_amb = hsdn_compute_chan_amb_rgba(mobj->mat->ambient);
        if (eff_amb != mc->last_amb_rgba) {
            if (hsdn_patch_amb_enabled()) {
                *out_patch_amb = 1;
            } else {
                *out_patch_scratch = 1;
            }
        }
    }

    for (t = mobj->tobj; t != NULL; t = t->next, n++) {
        const HsdTobjCacheEntry* e;
        const HsdTobjDescSnapshot* d;
        if (n >= mc->n_tobj) return 0;
        e = &mc->tobj[n];
        d = &ex->tobj_desc[n];
        if (e->tobj != t || e->imagedesc != t->imagedesc) return 0;
        if (t->imagedesc != NULL &&
            (t->imagedesc->width != d->img_width ||
             t->imagedesc->height != d->img_height ||
             (u32) t->imagedesc->format != d->img_format ||
             (u8) t->imagedesc->mipmap != d->img_mipmap))
        {
            return 0;
        }
        if ((t->imagedesc ? (void*) (uintptr_t) t->imagedesc->image_ptr : NULL) != e->image_ptr) return 0;
        if (e->tlut != t->tlut || e->tlut_no != t->tlut_no) return 0;
        if ((t->tlut ? t->tlut->lut : NULL) != d->tlut_lut) return 0;
        if (t->tlut != NULL &&
            (t->tlut->n_entries != d->tlut_n_entries ||
             (u16) t->tlut->fmt != d->tlut_fmt))
        {
            return 0;
        }
        if ((t->flags & ~TEX_MTX_DIRTY) != e->flags_static) return 0;
        if (e->id != t->id || e->src != t->src ||
            e->wrap_s != t->wrap_s || e->wrap_t != t->wrap_t ||
            e->repeat_s != t->repeat_s || e->repeat_t != t->repeat_t ||
            e->mag_filt != t->magFilt ||
            e->lod != t->lod || e->tev != t->tev)
        {
            return 0;
        }
        if (t->lod && t->lod->LODBias != e->lod_bias) return 0;
        if (t->blending != e->blending) {
            if (hsdn_patch_tev_enabled()) {
                *out_patch_tev = 1;
            } else {
                *out_patch_scratch = 1;
            }
        }
        if (t->tev != NULL) {
            if (t->tev->active != e->tev_active) {
                *out_patch_scratch = 1;
            } else if (hsdn_pack_gxcolor(t->tev->konst) != e->tev_konst ||
                       hsdn_pack_gxcolor(t->tev->tev0) != e->tev_0 ||
                       hsdn_pack_gxcolor(t->tev->tev1) != e->tev_1)
            {
                if (hsdn_patch_tev_enabled()) {
                    *out_patch_tev = 1;
                } else {
                    *out_patch_scratch = 1;
                }
            }
        }
        if ((t->flags & TEX_MTX_DIRTY) ||
            !hsd_words_eq(e->last_mtx, t->mtx, sizeof(e->last_mtx) / 4) ||
            (e->is_hilight_or_shadow && mc->cobj_epoch != g_hsdn_cobj_epoch))
        {
            *out_patch_texmtx = 1;
        }
    }
    if (n != mc->n_tobj) return 0;
    return 1;
}

static void hsdn_sync_specular_lights(f32 shininess)
{
    int i;
    int max = HSD_LObjGetNbActive();
    for (i = 0; i < max; i++) {
        HSD_LObj* lobj = HSD_LObjGetActiveByIndex(i);
        if (lobj != NULL && lobj->spec_id != GX_LIGHT_NULL &&
            ((lobj->flags & LOBJ_SPEC_DIRTY) || lobj->shininess != shininess))
        {
            HSD_LObjSetup(lobj, lobj->color, shininess);
        }
    }
}

void HSD_MObjNativeMaterializeRaw(HSD_MObj* mobj, u32 rendermode)
{
    u32 eff = mobj != NULL ? mobj->rendermode : rendermode;
    const HSD_PEDesc* custom_pe = NULL;
    if (g_hsdn_active_mc != NULL && g_hsdn_active_mc->valid) {
        eff = g_hsdn_active_mc->rendermode;
        custom_pe = g_hsdn_active_custom_pe;
    } else if (mobj != NULL && mobj->native_cache != NULL) {
        HsdMobjCacheMulti* multi = (HsdMobjCacheMulti*) mobj->native_cache;
        u32 mru_idx = multi->lru_init ? (u32) multi->lru_order[0] : 0u;
        HsdMobjCache* mru;
        if (mru_idx >= HSDN_MOBJ_CACHE_SLOTS) {
            mru_idx = 0u;
        }
        mru = &multi->slots[mru_idx].base;
        if (mru->valid) {
            eff = mru->rendermode;
        } else {
            u32 i;
            for (i = 0; i < HSDN_MOBJ_CACHE_SLOTS; i++) {
                if (multi->slots[i].base.valid) {
                    eff = multi->slots[i].base.rendermode;
                    break;
                }
            }
        }
    }
    hsdn_clear_active_mobj();
    hsd_native_leave_to_raw_gx();
    if (mobj != NULL) {
        MObjSetupBodyWithModeAndPE(mobj, eff, custom_pe);
    }
}

void HSD_MObjNativeInvalidateAll(void)
{
    hsdn_clear_active_mobj();
}

static int hsdn_spec_enabled(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char* e = getenv("MELEE_HSDN_SPEC");
        cached = (e != NULL && e[0] == '0') ? 0 : 1;
    }
    return cached;
}

static u32 hsdn_mobj_slot_count(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char* e = getenv("MELEE_HSDN_MOBJ_SLOTS");
        if (e != NULL && e[0] != '\0') {
            int v = atoi(e);
            if (v < 1) {
                v = 1;
            }
            if (v > (int) HSDN_MOBJ_CACHE_SLOTS) {
                v = (int) HSDN_MOBJ_CACHE_SLOTS;
            }
            cached = v;
        } else {
            cached = (int) HSDN_MOBJ_CACHE_SLOTS;
        }
    }
    return (u32) cached;
}

u32 hsd_mobj_try_stats[2]; /* L-simperf (MELEE_SIMPROF): native set-up calls, cache slots checked */

/* ---- material write tracking (matrk.h) ---- */
#ifndef MELEE_MATRK_DEFAULT
#define MELEE_MATRK_DEFAULT 1
#endif
uint32_t g_hsd_matrk[1u << HSD_MATRK_BITS];
uint32_t g_hsd_matrk_all;
static struct {
    uint32_t calls, known, checked, bad;
} s_matrk_stats;

/* MELEE_MATRK: 0 = compare everything at every draw, 1 = trust the tracking, 2 = trust nothing: compare as well and report a difference */
int g_hsd_matrk_mode = MELEE_MATRK_DEFAULT;

void hsd_matrk_begin(void)
{
#ifndef MELEE_VITA_RELEASE
    static u32 pics;
    static unsigned seen;
    if (melee_ab_changed(&seen)) {
        const char* e = getenv("MELEE_MATRK");
        g_hsd_matrk_mode = e != NULL && *e >= '0' && *e <= '2' ? *e - '0' : MELEE_MATRK_DEFAULT;
        memset(&s_matrk_stats, 0, sizeof(s_matrk_stats));
        pics = 0;
    }
    if (++pics % 600u == 0u) {
        if (s_matrk_stats.calls != 0 && g_hsd_matrk_mode != 0) {
            OSReport("[matrk] mode %d, per 100 pictures: material set-ups %u, known unchanged %u; compared as well %u, WRONG %u\n", g_hsd_matrk_mode,
                     s_matrk_stats.calls / 6u, s_matrk_stats.known / 6u, s_matrk_stats.checked, s_matrk_stats.bad);
        }
        memset(&s_matrk_stats, 0, sizeof(s_matrk_stats));
    }
#else
    static int read;
    if (!read) { /* a release build's environment only holds what the launch guard and the allowed config.txt keys put there */
        const char* e = getenv("MELEE_MATRK");
        read = 1;
        if (e != NULL && *e == '0') {
            g_hsd_matrk_mode = 0;
        }
    }
#endif
}

static inline uint32_t matrk_sum(const HsdMobjKnown* k)
{
    uint32_t sum = g_hsd_matrk_all;
    unsigned i;
    for (i = 0; i < k->n; i++) {
        sum += g_hsd_matrk[k->bucket[i]];
    }
    return sum;
}

static inline int matrk_known(const HsdMobjKnown* k, u32 rendermode, const HSD_PEDesc* custom_pe, u8 custom_pe_tag)
{
    if (k->mc == NULL || k->rendermode != rendermode || k->custom_pe_tag != custom_pe_tag || k->has_custom_pe != (custom_pe != NULL) ||
        k->lobj_sig != g_hsdn_lobj_sig)
    {
        return 0;
    }
    if ((rendermode & 7u) == 4u &&
        (k->amb_rgba != g_hsdn_lobj_amb_rgba || k->amb_flags != g_hsdn_lobj_amb_flags || k->amb_alpha != g_hsdn_lobj_amb_alpha))
    {
        return 0;
    }
    if (k->needs_cobj && k->cobj_epoch != g_hsdn_cobj_epoch) {
        return 0;
    }
    if (custom_pe != NULL && !hsd_words_eq(k->custom_pe, custom_pe, 3)) {
        return 0;
    }
    if ((rendermode & RENDER_TOON) && tobj_toon != NULL && tobj_toon->imagedesc != NULL) {
        return 0; /* (toon texture on: the complete check knows its epoch) */
    }
    return k->sum == matrk_sum(k);
}

/* The complete check has just found slot mc right without any patch. */
static void matrk_learn(HsdMobjKnown* k, HSD_MObj* mobj, HsdMobjCache* mc, u32 rendermode, const HSD_PEDesc* custom_pe, u8 custom_pe_tag)
{
    HSD_TObj* t;
    unsigned n = 0;
    k->mc = NULL;
    if (mc->has_toon) {
        return;
    }
#define MATRK_ADD(obj)                                                                                                                     \
    do {                                                                                                                                   \
        const void* matrk_o = (obj);                                                                                                       \
        if (matrk_o != NULL) {                                                                                                             \
            if (n >= HSDN_KNOWN_MAX) {                                                                                                     \
                return;                                                                                                                    \
            }                                                                                                                              \
            k->bucket[n++] = (u16) HSD_MatBucket(matrk_o);                                                                                 \
        }                                                                                                                                  \
    } while (0)
    MATRK_ADD(mobj);
    MATRK_ADD(mobj->mat);
    if (custom_pe == NULL) {
        MATRK_ADD(mobj->pe);
    }
    for (t = mobj->tobj; t != NULL; t = t->next) {
        MATRK_ADD(t);
        MATRK_ADD(t->imagedesc);
        MATRK_ADD(t->tlut);
        MATRK_ADD(t->lod);
        MATRK_ADD(t->tev);
    }
#undef MATRK_ADD
    k->n = (u8) n;
    k->rendermode = rendermode;
    k->lobj_sig = g_hsdn_lobj_sig;
    k->amb_rgba = g_hsdn_lobj_amb_rgba;
    k->amb_flags = g_hsdn_lobj_amb_flags;
    k->amb_alpha = g_hsdn_lobj_amb_alpha;
    k->cobj_epoch = g_hsdn_cobj_epoch;
    k->needs_cobj = mc->has_hilight_or_shadow;
    k->shininess = mobj->mat->shininess;
    k->custom_pe_tag = custom_pe_tag;
    k->has_custom_pe = custom_pe != NULL;
    if (custom_pe != NULL) {
        memcpy(k->custom_pe, custom_pe, sizeof(k->custom_pe));
    }
    k->sum = matrk_sum(k);
    k->mc = mc;
}
_Static_assert(sizeof(HSD_PEDesc) == 12, "HsdMobjKnown.custom_pe");

int hsd_MObjTryNativeSetupWithCustomPE(HSD_MObj* mobj, u32 rendermode,
                                        const HSD_PEDesc* custom_pe,
                                        u8 custom_pe_tag)
{
    static int c_mobjmark = -1;
    if (g_hsdn_dobj_cacheable && hsd_native_p2_active() &&
        mobj != NULL && mobj->mat != NULL &&
        !(rendermode & RENDER_SHADOW) &&
        (!(rendermode & RENDER_SPECULAR) || hsdn_spec_enabled()) &&
        !pc_dbg("MELEE_MOBJ_MARK", &c_mobjmark))
    {
        HsdMobjCacheMulti* multi = (HsdMobjCacheMulti*) mobj->native_cache;
        if (multi == NULL) {
            multi = (HsdMobjCacheMulti*) calloc(1, sizeof(HsdMobjCacheMulti));
            if (multi != NULL) {
                hsdn_mobj_list_add(multi, mobj);
                mobj->native_cache = (HsdMobjCache*) multi;
            }
        }
        if (multi != NULL) {
            u32 slot_count = hsdn_mobj_slot_count();
            u32 attempt;
            u32 target_idx;
            HsdMobjCache* mc = NULL;
            int patch_scratch = 0, patch_texmtx = 0, patch_pe = 0,
                patch_amb = 0, patch_mat = 0, patch_tev = 0;
            const int matrk = g_hsd_matrk_mode;
#ifndef MELEE_VITA_RELEASE
            s_matrk_stats.calls++;
#endif
            if (matrk != 0 && matrk_known(&multi->known, rendermode, custom_pe, custom_pe_tag)) {
                HsdMobjCache* km = multi->known.mc;
                int right = 1;
                if (matrk == 2) {
                    right = hsdn_check_mobj_cache(mobj, rendermode, custom_pe, custom_pe_tag, km, &patch_scratch, &patch_texmtx, &patch_pe,
                                                  &patch_amb, &patch_mat, &patch_tev) &&
                            !(patch_scratch | patch_texmtx | patch_pe | patch_amb | patch_mat | patch_tev) &&
                            multi->known.shininess == mobj->mat->shininess && multi->lru_order[0] == (u8) ((HsdMobjCacheEx*) km - multi->slots);
#ifndef MELEE_VITA_RELEASE
                    s_matrk_stats.checked++;
                    if (!right && s_matrk_stats.bad++ < 16u) {
                        OSReport("[matrk] WRONG: mobj %p mode %x: slot %d, scratch %d texmtx %d pe %d amb %d mat %d tev %d\n", (void*) mobj,
                                 (unsigned) rendermode, (int) ((HsdMobjCacheEx*) km - multi->slots), patch_scratch, patch_texmtx, patch_pe,
                                 patch_amb, patch_mat, patch_tev);
                    }
#endif
                }
                if (right) {
                    if (rendermode & RENDER_SPECULAR) {
                        hsdn_sync_specular_lights(multi->known.shininess);
                    }
#ifndef MELEE_VITA_RELEASE
                    s_matrk_stats.known++;
#endif
                    /* (the slot is the most recently used one already: it was put there when it was learnt) */
                    g_hsdn_active_mc = km;
                    g_hsdn_active_mobj = mobj;
                    g_hsdn_active_custom_pe = custom_pe;
                    return 1;
                }
            }
            multi->known.mc = NULL;
            hsdn_lru_init_if_needed(multi);
            if (rendermode & RENDER_SPECULAR) {
                hsdn_sync_specular_lights(mobj->mat->shininess);
            }
#ifndef MELEE_VITA_RELEASE
            hsd_mobj_try_stats[0]++;
#endif
            for (attempt = 0; attempt < slot_count; attempt++) {
                u32 idx = (slot_count > 1u)
                              ? (u32) multi->lru_order[attempt]
                              : 0u;
                HsdMobjCache* cand;
#ifndef MELEE_VITA_RELEASE
                hsd_mobj_try_stats[1]++;
#endif
                if (idx >= slot_count) {
                    idx = attempt;
                }
                cand = &multi->slots[idx].base;
                if (!cand->failed &&
                    hsdn_check_mobj_cache(mobj, rendermode, custom_pe,
                                          custom_pe_tag, cand, &patch_scratch,
                                          &patch_texmtx, &patch_pe, &patch_amb,
                                          &patch_mat, &patch_tev))
                {
                    HSD_TExp* tev_texp = NULL;
                    const int unchanged = !(patch_scratch | patch_texmtx | patch_pe | patch_amb | patch_mat | patch_tev);
                    if (!patch_scratch && patch_tev) {
                        int texp_ok = 0;
                        tev_texp =
                            hsdn_get_active_texp(mobj, rendermode, &texp_ok);
                        if (!texp_ok) {
                            patch_scratch = 1;
                            patch_tev = 0;
                        }
                    }
                    if (patch_scratch) {
                        uint8_t scratch[4096];
                        uint32_t slen = 0;
                        HSD_StateScratchSnap snap;
                        int saved_unset = s_mobj_unset_pending;
                        HSD_StateSaveForScratch(&snap);
                        if (__PortGXHsdnScratchBegin(scratch, sizeof(scratch))) {
                            MObjSetupBodyWithModeAndPE(mobj, rendermode,
                                                       custom_pe);
                            slen = __PortGXHsdnScratchEnd();
                        }
                        HSD_StateRestoreAfterScratch(&snap);
                        s_mobj_unset_pending = saved_unset;
                        if (slen > 0) {
                            uint32_t total_bytes =
                                (uint32_t) sizeof(HsdNativeMobjPatchScratchPkt) +
                                slen;
                            uint32_t tok = 0;
                            HsdNativeMobjPatchScratchPkt* pkt =
                                (HsdNativeMobjPatchScratchPkt*)
                                    __PortGXHsdnAlloc(total_bytes, &tok);
                            if (pkt != NULL) {
                                pkt->hdr.tag = HSDN_MOBJ_PATCH_SCRATCH;
                                pkt->hdr.flags = 0;
                                pkt->hdr.bytes = (uint16_t) total_bytes;
                                pkt->mobj_handle = cand->mobj_handle;
                                pkt->scratch_bytes = slen;
                                memcpy(pkt + 1, scratch, slen);
                                __PortGXHsdnEmit(tok);
                                hsdn_fill_mobj_cache_meta(mobj, rendermode,
                                                          custom_pe,
                                                          custom_pe_tag, cand);
                                patch_texmtx = 0;
                                patch_pe = 0;
                                patch_amb = 0;
                                patch_mat = 0;
                                patch_tev = 0;
                            } else {
                                cand->failed = 1;
                                cand->valid = 0;
                                return 0;
                            }
                        } else {
                            cand->failed = 1;
                            cand->valid = 0;
                            return 0;
                        }
                    }
                    if (patch_tev) {
                        uint32_t rgba[7];
                        uint8_t reg_mask = 0;
                        HSD_TObj* t;
                        uint32_t i;
                        hsdn_eval_texp_regs(tev_texp, rgba, &reg_mask);
                        cand->mat_specular_rgba =
                            hsdn_pack_gxcolor(mobj->mat->specular);
                        cand->last_mat_rgba = hsdn_pack_mat_rgba(mobj->mat);
                        for (i = 0, t = mobj->tobj;
                             i < cand->n_tobj && t != NULL;
                             i++, t = t->next)
                        {
                            HsdTobjCacheEntry* e = &cand->tobj[i];
                            e->blending = t->blending;
                            if (t->tev != NULL) {
                                e->tev_konst = hsdn_pack_gxcolor(t->tev->konst);
                                e->tev_0 = hsdn_pack_gxcolor(t->tev->tev0);
                                e->tev_1 = hsdn_pack_gxcolor(t->tev->tev1);
                            }
                        }
                        if (reg_mask != 0) {
                            uint32_t tok = 0;
                            HsdNativeMobjPatchTevPkt* pkt =
                                (HsdNativeMobjPatchTevPkt*) __PortGXHsdnAlloc(
                                    sizeof(HsdNativeMobjPatchTevPkt), &tok);
                            if (pkt != NULL) {
                                pkt->hdr.tag = HSDN_MOBJ_PATCH_TEV;
                                pkt->hdr.flags = 0;
                                pkt->hdr.bytes = (uint16_t) sizeof(
                                    HsdNativeMobjPatchTevPkt);
                                pkt->mobj_handle = cand->mobj_handle;
                                pkt->reg_mask = reg_mask;
                                pkt->pad[0] = pkt->pad[1] = pkt->pad[2] = 0;
                                memcpy(pkt->rgba, rgba, sizeof(pkt->rgba));
                                __PortGXHsdnEmit(tok);
                            } else {
                                cand->failed = 1;
                                cand->valid = 0;
                                return 0;
                            }
                        }
                    }
                    if (patch_mat || patch_pe || patch_amb) {
                        uint32_t tok = 0;
                        HsdNativeMobjPatchPkt* pkt =
                            (HsdNativeMobjPatchPkt*) __PortGXHsdnAlloc(
                                sizeof(HsdNativeMobjPatchPkt), &tok);
                        if (pkt != NULL) {
                            const HSD_PEDesc* eff_pe =
                                custom_pe != NULL ? custom_pe : mobj->pe;
                            uint8_t fl = 0;
                            uint32_t packed_mat = 0;
                            uint32_t packed_amb = 0;
                            if (patch_mat) {
                                packed_mat = hsdn_pack_mat_rgba(mobj->mat);
                                fl |= HSDN_PATCH_MAT_COL;
                                cand->last_mat_rgba = packed_mat;
                            }
                            if (patch_pe && eff_pe != NULL) {
                                fl |= HSDN_PATCH_PE_MISC;
                                cand->pe_ref0 = eff_pe->ref0;
                                cand->pe_ref1 = eff_pe->ref1;
                                cand->pe_dst_alpha = eff_pe->dst_alpha;
                                pkt->ref0 = eff_pe->ref0;
                                pkt->ref1 = eff_pe->ref1;
                                pkt->dst_alpha = eff_pe->dst_alpha;
                            } else {
                                pkt->ref0 = pkt->ref1 = pkt->dst_alpha = 0;
                            }
                            if (patch_amb) {
                                packed_amb = hsdn_compute_chan_amb_rgba(
                                    mobj->mat->ambient);
                                fl |= HSDN_PATCH_AMB_COL;
                                cand->mat_ambient_rgba =
                                    hsdn_pack_gxcolor(mobj->mat->ambient);
                                cand->lobj_amb_rgba = g_hsdn_lobj_amb_rgba;
                                cand->last_amb_rgba = packed_amb;
                            }
                            pkt->hdr.tag = HSDN_MOBJ_PATCH;
                            pkt->hdr.flags = fl;
                            pkt->hdr.bytes =
                                (uint16_t) sizeof(HsdNativeMobjPatchPkt);
                            pkt->mobj_handle = cand->mobj_handle;
                            pkt->mat_rgba = packed_mat;
                            pkt->amb_rgba = packed_amb;
                            pkt->n_texmtx = 0;
                            __PortGXHsdnEmit(tok);
                        }
                    }
                    if (patch_texmtx) {
                        HsdNativeMobjPatchTexMtx items[HSDN_MAX_MOBJ_TOBJ];
                        uint8_t count = 0;
                        uint32_t i;
                        HSD_TObj* t = mobj->tobj;
                        for (i = 0; i < cand->n_tobj && t != NULL;
                             i++, t = t->next)
                        {
                            HsdTobjCacheEntry* e = &cand->tobj[i];
                            if ((t->flags & TEX_MTX_DIRTY) ||
                                !hsd_words_eq(e->last_mtx, t->mtx, sizeof(e->last_mtx) / 4) ||
                                (e->is_hilight_or_shadow &&
                                 cand->cobj_epoch != g_hsdn_cobj_epoch))
                            {
                                float mtx[12];
                                if (HSD_TObjComputeTexMtx(t, mtx)) {
                                    items[count].slot = (uint8_t) i;
                                    items[count].mtx_id = (uint8_t) e->mtx_id;
                                    items[count].is_post = e->is_post;
                                    items[count].pad = 0;
                                    memcpy(items[count].mtx, mtx, sizeof(mtx));
                                    memcpy(e->last_mtx, t->mtx,
                                           sizeof(e->last_mtx));
                                    count++;
                                }
                            }
                        }
                        cand->cobj_epoch = g_hsdn_cobj_epoch;
                        if (count > 0) {
                            uint32_t total_bytes =
                                (uint32_t) sizeof(HsdNativeMobjPatchPkt) +
                                (uint32_t) count *
                                    (uint32_t) sizeof(HsdNativeMobjPatchTexMtx);
                            uint32_t tok = 0;
                            HsdNativeMobjPatchPkt* pkt =
                                (HsdNativeMobjPatchPkt*) __PortGXHsdnAlloc(
                                    total_bytes, &tok);
                            if (pkt != NULL) {
                                pkt->hdr.tag = HSDN_MOBJ_PATCH;
                                pkt->hdr.flags = HSDN_PATCH_TEXMTX;
                                pkt->hdr.bytes = (uint16_t) total_bytes;
                                pkt->mobj_handle = cand->mobj_handle;
                                pkt->mat_rgba = 0;
                                pkt->amb_rgba = 0;
                                pkt->ref0 = 0;
                                pkt->ref1 = 0;
                                pkt->dst_alpha = 0;
                                pkt->n_texmtx = count;
                                memcpy(pkt + 1, items,
                                       (size_t) count *
                                           sizeof(HsdNativeMobjPatchTexMtx));
                                __PortGXHsdnEmit(tok);
                            }
                        }
                    }
                    hsdn_lru_touch(multi, idx);
                    if (matrk != 0 && unchanged) {
                        matrk_learn(&multi->known, mobj, cand, rendermode, custom_pe, custom_pe_tag);
                    }
                    g_hsdn_active_mc = cand;
                    g_hsdn_active_mobj = mobj;
                    g_hsdn_active_custom_pe = custom_pe;
                    return 1;
                }
            }

            /* Cache miss across all slots: choose unused slot first, else evict LRU */
            target_idx = 0u;
            if (slot_count > 1u) {
                u32 i;
                int found = 0;
                for (i = 0; i < slot_count; i++) {
                    if (!multi->slots[i].base.valid &&
                        !multi->slots[i].base.failed)
                    {
                        target_idx = i;
                        found = 1;
                        break;
                    }
                }
                if (!found) {
                    for (i = HSDN_MOBJ_CACHE_SLOTS; i > 0; i--) {
                        u32 cand_idx = multi->lru_order[i - 1u];
                        if (cand_idx < slot_count) {
                            target_idx = cand_idx;
                            if (!multi->slots[cand_idx].base.failed) {
                                break;
                            }
                        }
                    }
                }
            }
            mc = &multi->slots[target_idx].base;
            if (!mc->failed) {
                uint8_t scratch[4096];
                uint32_t slen = 0;
                uint32_t tobj_cnt = 0;
                HSD_TObj* t;
                for (t = mobj->tobj; t != NULL; t = t->next) tobj_cnt++;
                if (tobj_cnt <= HSDN_MAX_MOBJ_TOBJ) {
                    HSD_StateScratchSnap snap;
                    int saved_unset = s_mobj_unset_pending;
                    HSD_StateSaveForScratch(&snap);
                    if (__PortGXHsdnScratchBegin(scratch, sizeof(scratch))) {
                        MObjSetupBodyWithModeAndPE(mobj, rendermode, custom_pe);
                        slen = __PortGXHsdnScratchEnd();
                    }
                    HSD_StateRestoreAfterScratch(&snap);
                    s_mobj_unset_pending = saved_unset;
                }
                if (slen == 0) {
                    mc->valid = 0;
                    mc->failed = 1;
                } else {
                    uint32_t meta_bytes, total_bytes, tok = 0;
                    HsdNativeMobjRegPkt* pkt;
                    uint8_t* dst;
                    uint32_t i = 0;
                    if (mc->mobj_handle == 0) {
                        mc->mobj_handle = __PortGXHsdnAllocMobjHandle();
                    }
                    if (mc->mobj_handle == 0) {
                        mc->valid = 0;
                        mc->failed = 1;
                    } else {
                        hsdn_fill_mobj_cache_meta(mobj, rendermode, custom_pe,
                                                  custom_pe_tag, mc);
                        meta_bytes = (mc->n_tobj * 2u + 3u) & ~3u;
                        total_bytes = (uint32_t) sizeof(HsdNativeMobjRegPkt) +
                                      meta_bytes + slen;
                        pkt = (HsdNativeMobjRegPkt*) __PortGXHsdnAlloc(
                            total_bytes, &tok);
                        if (pkt != NULL) {
                            pkt->hdr.tag = HSDN_MOBJ_REGISTER;
                            pkt->hdr.flags = 0;
                            pkt->hdr.bytes = (uint16_t) total_bytes;
                            pkt->mobj_handle = mc->mobj_handle;
                            pkt->scratch_bytes = slen;
                            pkt->mat_rgba = mc->last_mat_rgba;
                            pkt->amb_rgba = mc->mat_ambient_rgba;
                            pkt->n_tobj = mc->n_tobj;
                            dst = (uint8_t*) (pkt + 1);
                            if (meta_bytes) memset(dst, 0, meta_bytes);
                            for (i = 0; i < mc->n_tobj; i++) {
                                dst[i] = (uint8_t) mc->tobj[i].mtx_id;
                                dst[mc->n_tobj + i] = mc->tobj[i].is_post;
                            }
                            memcpy(dst + meta_bytes, scratch, slen);
                            __PortGXHsdnEmit(tok);
                            mc->valid = 1;
                            hsdn_lru_touch(multi, target_idx);
                            g_hsdn_active_mc = mc;
                            g_hsdn_active_mobj = mobj;
                            g_hsdn_active_custom_pe = custom_pe;
                            return 1;
                        }
                        mc->valid = 0;
                        mc->failed = 1;
                    }
                }
            }
        }
    }
    return 0;
}

int hsd_MObjTryNativeSetupWithMode(HSD_MObj* mobj, u32 rendermode)
{
    return hsd_MObjTryNativeSetupWithCustomPE(mobj, rendermode, NULL, 0);
}

int hsd_MObjTryNativeSetup(HSD_MObj* mobj, u32 rendermode)
{
    return hsd_MObjTryNativeSetupWithMode(
        mobj, mobj != NULL ? mobj->rendermode : rendermode);
}

void HSD_MObjSetup(HSD_MObj* mobj, u32 rendermode)
{
    if (mobj != NULL && HSD_MOBJ_METHOD(mobj)->setup == HSD_MObjSetup &&
        hsd_MObjTryNativeSetup(mobj, rendermode))
    {
        return;
    }

    hsdn_clear_active_mobj();
    hsd_native_leave_to_raw_gx();
    {
        const int rec = HSDN_BEGIN(mobj);
        MObjSetupBody(mobj, rendermode);
        if (rec) {
            HSDN_END(mobj);
        }
    }
}

void HSD_MObjUnset(HSD_MObj* mobj, u32 rendermode)
{
    s_mobj_unset_pending = 0;
    if (g_hsdn_active_mc != NULL) {
        hsdn_clear_active_mobj();
        return;
    }
    {
        const int rec = HSDN_BEGIN((const char*) mobj + 1);
        HSD_TObjSetup(NULL);
        if (rec) {
            HSDN_END((const char*) mobj + 1);
        }
    }
}

static HSD_TObjDesc tobj_toon_desc = { 0,
                                       0,
                                       GX_TEXMAP7,
                                       GX_TG_COLOR0,
                                       { 0.0F, 0.0F, 0.0F },
                                       { 0.0F, 0.0F, 0.0F },
                                       { 0.0F, 0.0F, 0.0F },
                                       GX_CLAMP,
                                       GX_CLAMP,
                                       0,
                                       0,
                                       TEX_COORD_TOON,
                                       1.0F,
                                       GX_LINEAR,
                                       0,
                                       0,
                                       0 };

static HSD_ImageDesc* s_hsdn_last_toon_desc = NULL;
static void* s_hsdn_last_toon_img_ptr = NULL;
static u16 s_hsdn_last_toon_w = 0;
static u16 s_hsdn_last_toon_h = 0;
static u32 s_hsdn_last_toon_fmt = 0;
static u8 s_hsdn_last_toon_mip = 0;

void HSD_MObjSetToonTextureImage(HSD_ImageDesc* imagedesc)
{
    if (imagedesc != NULL) {
        void* img_ptr = (void*) (uintptr_t) imagedesc->image_ptr;
        if (imagedesc != s_hsdn_last_toon_desc ||
            img_ptr != s_hsdn_last_toon_img_ptr ||
            imagedesc->width != s_hsdn_last_toon_w ||
            imagedesc->height != s_hsdn_last_toon_h ||
            (u32) imagedesc->format != s_hsdn_last_toon_fmt ||
            (u8) imagedesc->mipmap != s_hsdn_last_toon_mip)
        {
            g_hsdn_toon_epoch++;
            s_hsdn_last_toon_desc = imagedesc;
            s_hsdn_last_toon_img_ptr = img_ptr;
            s_hsdn_last_toon_w = imagedesc->width;
            s_hsdn_last_toon_h = imagedesc->height;
            s_hsdn_last_toon_fmt = (u32) imagedesc->format;
            s_hsdn_last_toon_mip = (u8) imagedesc->mipmap;
        }
    }
    if (tobj_toon == NULL) {
        DP_SET(tobj_toon_desc.imagedesc, imagedesc);
        tobj_toon = HSD_TObjLoadDesc(&tobj_toon_desc);
        HSD_ASSERTREPORT(0x2F8, tobj_toon, "cannot allocate tobj for toon.");
    }
    HSD_MatTouch(tobj_toon);
    tobj_toon->imagedesc = imagedesc;
}

void HSD_MObjSetDiffuseColor(HSD_MObj* mobj, u8 r, u8 g, u8 b)
{
    HSD_MatTouch(mobj->mat);
    mobj->mat->diffuse.r = r;
    mobj->mat->diffuse.g = g;
    mobj->mat->diffuse.b = b;
}

void HSD_MObjSetAlpha(HSD_MObj* mobj, f32 alpha)
{
    HSD_MatSet(mobj->mat, mobj->mat->alpha, alpha);
}

HSD_TObj* HSD_MObjGetTObj(HSD_MObj* mobj)
{
    if (mobj == NULL) {
        return NULL;
    }
    return mobj->tobj;
}

void HSD_MObjRemove(HSD_MObj* mobj)
{
    if (mobj != NULL) {
        HSD_CLASS_METHOD(mobj)->release((HSD_Class*) mobj);
        HSD_CLASS_METHOD(mobj)->destroy((HSD_Class*) mobj);
    }
}

HSD_MObj* HSD_MObjAlloc(void)
{
    HSD_MObj* mobj =
        hsdNew(default_class != NULL ? default_class : &hsdMObj.parent);
    HSD_ASSERT(915, mobj);
    return mobj;
}

HSD_Material* HSD_MaterialAlloc(void)
{
    HSD_Material* mat = hsdAllocMemPiece(sizeof(HSD_Material));
    HSD_ASSERT(943, mat);
    memset(mat, 0, sizeof(HSD_Material));
    HSD_MatTouch(mat);
    mat->alpha = 1.0F;
    return mat;
}

void HSD_MObjAddShadowTexture(HSD_TObj* tobj)
{
    HSD_TObj* cur;
    g_hsdn_shadow_tex_epoch++;
    HSD_ASSERT(990, tobj);
    for (cur = tobj_shadows; cur != NULL; cur = cur->next) {
        if (cur == tobj) {
            return;
        }
    }
    HSD_MatTouch(tobj);
    tobj->next = tobj_shadows;
    tobj_shadows = tobj;
}

#ifdef MUST_MATCH
#pragma push
#pragma force_active on
static char unused2[] = "mobj->rendermode&RENDER_SPECULAR";
#pragma pop
#endif

void HSD_MObjDeleteShadowTexture(HSD_TObj* tobj)
{
    g_hsdn_shadow_tex_epoch++;
    if (tobj != NULL) {
        HSD_TObj** cur = &tobj_shadows;
        while (*cur != NULL) {
            if (*cur == tobj) {
                HSD_MatTouch(tobj); /* (*cur is tobj_shadows or the next field of another shadow texture: in no material's chain) */
                *cur = tobj->next;
                tobj->next = NULL;
                return;
            }
            cur = &(*cur)->next;
        }
    } else {
        HSD_TObj* next;
        for (next = NULL; tobj_shadows != NULL; tobj_shadows = next) {
            next = tobj_shadows->next;
            HSD_MatTouch(tobj_shadows);
            tobj_shadows->next = NULL;
        }
    }
}

static void MObjRelease(HSD_Class* o)
{
    HSD_MObj* mobj = HSD_MOBJ(o);

    lean_tev_evict(mobj);
    if (mobj->native_cache != NULL) {
        HsdMobjCacheMulti* multi = (HsdMobjCacheMulti*) mobj->native_cache;
        mobj->native_cache = NULL;
        if (!hsdn_mobj_release_handles(multi, 0, NULL)) {
            hsdn_mobj_list_remove(multi);
            free(multi);
        }
    }
    HSD_AObjRemove(mobj->aobj);
    hsdFreeMemPiece(mobj->mat, sizeof(HSD_Material));
    HSD_TObjRemoveAll(mobj->tobj);

    if (mobj->tevdesc != NULL) {
        HSD_TExpFreeTevDesc(mobj->tevdesc);
    }
    if (mobj->texp != NULL) {
        HSD_TExpFreeList(mobj->texp, HSD_TE_ALL, 1);
    }
    if (mobj->pe != NULL) {
        hsdFreeMemPiece(mobj->pe, sizeof(HSD_PEDesc));
    }
    HSD_PARENT_INFO(&hsdMObj)->release(o);
}

static void MObjAmnesia(HSD_ClassInfo* info)
{
    if (info == HSD_CLASS_INFO(default_class)) {
        default_class = NULL;
    }
    if (info == HSD_CLASS_INFO(&hsdMObj)) {
        tobj_toon = NULL;
        tobj_shadows = NULL;
        s_hsdn_last_toon_desc = NULL;
        s_hsdn_last_toon_img_ptr = NULL;
        s_hsdn_last_toon_w = 0;
        s_hsdn_last_toon_h = 0;
        s_hsdn_last_toon_fmt = 0;
        s_hsdn_last_toon_mip = 0;
        g_hsdn_toon_epoch++;
        memset(s_lean_tev_cache, 0, sizeof(s_lean_tev_cache));
        s_mobj_unset_pending = 0;
        HSD_MObjNativeResetAll(0, NULL);
    }
    HSD_PARENT_INFO(&hsdMObj)->amnesia(info);
}

static void MObjInfoInit(void)
{
    hsdInitClassInfo(HSD_CLASS_INFO(&hsdMObj), HSD_CLASS_INFO(&hsdClass),
                     "sysdolphin_base_library", "hsd_mobj",
                     sizeof(HSD_MObjInfo), sizeof(HSD_MObj));

    HSD_CLASS_INFO(&hsdMObj)->release = MObjRelease;
    HSD_CLASS_INFO(&hsdMObj)->amnesia = MObjAmnesia;
    HSD_MOBJ_INFO(&hsdMObj)->setup = HSD_MObjSetup;
    HSD_MOBJ_INFO(&hsdMObj)->unset = HSD_MObjUnset;
    HSD_MOBJ_INFO(&hsdMObj)->load = MObjLoad;
    HSD_MOBJ_INFO(&hsdMObj)->make_texp = MObjMakeTExp;
    HSD_MOBJ_INFO(&hsdMObj)->setup_tev = MObjSetupTev;
}
