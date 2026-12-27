#include "fobj.h"

#include <string.h>

#include "debug.h"
#include "jobj.h"
#include "mtx.h"
#include "robj.h"
#include "spline.h"

#ifdef TARGET_PC
__attribute__((weak)) extern bool pc_net_deterministic(void);
#endif

HSD_ObjAllocData fobj_alloc_data;

HSD_ObjAllocData* HSD_FObjGetAllocData(void)
{
    return &fobj_alloc_data;
}

void HSD_FObjInitAllocData(void)
{
    HSD_ObjAllocInit(HSD_FObjGetAllocData(), sizeof(HSD_FObj), 4);
}

void HSD_FObjRemove(HSD_FObj* fobj)
{
    if (!fobj) {
        return;
    }

    HSD_FObjFree(fobj);
}

void HSD_FObjRemoveAll(HSD_FObj* fobj)
{
    if (fobj == NULL) {
        return;
    }
    HSD_FObjRemoveAll(fobj->next);
    HSD_FObjRemove(fobj);
}

u32 HSD_FObjSetState(HSD_FObj* fobj, u32 state)
{
    if (fobj) {
        fobj->flags = (state & 0xF) | (fobj->flags & 0xF0);
    }
    return state;
}

u32 HSD_FObjGetState(HSD_FObj* fobj)
{
    if (!fobj) {
        return 0;
    }
    return fobj->flags & 0xF;
}

static inline void HSD_FObjReqAnim(HSD_FObj* fobj, f32 startframe)
{
    if (fobj == NULL) {
        return;
    }

    fobj->ad = fobj->ad_head;
    fobj->time = (f32) fobj->startframe + startframe;
    fobj->op = 0;
    fobj->op_intrp = 0;
    fobj->flags &= ~0x40;
    fobj->nb_pack = 0;
    fobj->fterm = 0;
    fobj->p0 = 0.f;
    fobj->p1 = 0.f;
    fobj->d0 = 0.f;
    fobj->d1 = 0.f;
    HSD_FObjSetState(fobj, 1);
}

void HSD_FObjReqAnimAll(HSD_FObj* fobj, f32 startframe)
{
    HSD_FObj* fp;

    if (fobj == NULL) {
        return;
    }

    for (fp = fobj; fp != NULL; fp = fp->next) {
        HSD_FObjReqAnim(fp, startframe);
    }
}

static inline void FObj_FlushKeyData(HSD_FObj* fobj, void* obj,
                                     HSD_ObjUpdateFunc obj_update, f32 rate)
{
    if (fobj->op_intrp == HSD_A_OP_KEY) {
        HSD_FObjInterpretAnim(fobj, obj, obj_update, rate);
    }
}

void HSD_FObjStopAnim(HSD_FObj* fobj, void* obj, HSD_ObjUpdateFunc obj_update,
                      f32 rate)
{
    if (fobj == NULL) {
        return;
    }

    FObj_FlushKeyData(fobj, obj, obj_update, rate);
    HSD_FObjSetState(fobj, 0);
}

void HSD_FObjStopAnimAll(HSD_FObj* fobj, void* obj,
                         HSD_ObjUpdateFunc obj_update, f32 rate)
{
    for (; fobj != NULL; fobj = fobj->next) {
        HSD_FObjStopAnim(fobj, obj, obj_update, rate);
    }
}

union parseFloat_u {
    f32 f;
    u32 d;
};

/* 1 / 2^k for k = 0..31 (entry 31 is negative: the original divided by (s32) (1 << 31)). Multiplying by a power of two
 * is exact, so numer * kInvPow2[k] has the same bits as numer / (1 << k). */
static const f32 kInvPow2[32] = {
    0x1p0f,   0x1p-1f,  0x1p-2f,  0x1p-3f,  0x1p-4f,  0x1p-5f,  0x1p-6f,  0x1p-7f,
    0x1p-8f,  0x1p-9f,  0x1p-10f, 0x1p-11f, 0x1p-12f, 0x1p-13f, 0x1p-14f, 0x1p-15f,
    0x1p-16f, 0x1p-17f, 0x1p-18f, 0x1p-19f, 0x1p-20f, 0x1p-21f, 0x1p-22f, 0x1p-23f,
    0x1p-24f, 0x1p-25f, 0x1p-26f, 0x1p-27f, 0x1p-28f, 0x1p-29f, 0x1p-30f, -0x1p-31f,
};

static f32 parseFloat(u8** pos, u8 frac)
{
    union parseFloat_u u;
    f32 numer;

    if (frac == HSD_A_FRAC_FLOAT) {
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ == __ORDER_LITTLE_ENDIAN__
        memcpy(&u.d, *pos, 4);
        *pos += 4;
#else
        u.d = (s32) ((*pos)++)[0];
        u.d |= ((*pos)++)[0] << 8;
        u.d |= ((*pos)++)[0] << 16;
        u.d |= (u32) ((*pos)++)[0] << 24;
#endif
        return u.f;
    }

    switch (frac & 0xE0) {
    case HSD_A_FRAC_S8:
        numer = (s8) (*pos)[0];
        *pos += 1;
        break;
    case HSD_A_FRAC_U8:
        numer = (*pos)[0];
        *pos += 1;
        break;
    case HSD_A_FRAC_S16:
        numer = (s16) (((u16) (*pos)[1] << 8) | (*pos)[0]);
        *pos += 2;
        break;
    case HSD_A_FRAC_U16:
        numer = ((*pos)[1] << 8) | (*pos)[0];
        *pos += 2;
        break;
    default:
        return 0.0f;
    }
    return numer * kInvPow2[frac & 0x1F];
}

static u8 parseOpCode(u8** curr_parse)
{
    return (**curr_parse) & 0xF;
}

static u32 parsePackInfo(u8** adp)
{
    u8 d;
    u32 nb_pack;
    s32 shift;

    d = *(*adp)++;
    nb_pack = ((d >> 4) & 7) + 1;
    shift = 3;
    if (!(d & 0x80)) {
        return nb_pack;
    }
    do {
        d = *(*adp)++;
        nb_pack += (d & 0x7F) << shift;
        shift += 7;
    } while (d & 0x80);
    return nb_pack;
}

static void FObjLaunchKeyData(HSD_FObj* fobj)
{
    if ((fobj->flags & 0x40) != 0) {
        fobj->op_intrp = fobj->op;
        fobj->flags &= ~0x40;
        fobj->flags |= 0x80;
        fobj->p0 = fobj->p1;
    }
}

static s32 parseWait(u8** adp)
{
    u8 d;
    s32 wait = 0;
    s32 shift = 0;

    do {
        d = *(*adp)++;
        wait |= (d & 0x7f) << shift;
        shift += 7;
    } while (d & 0x80);

    return wait;
}

#define INV_FTERM_1(n) (f32)(1.0 / (f64) (n))
#define INV_FTERM_8(b)                                                        \
    INV_FTERM_1((b) + 0), INV_FTERM_1((b) + 1), INV_FTERM_1((b) + 2),         \
        INV_FTERM_1((b) + 3), INV_FTERM_1((b) + 4), INV_FTERM_1((b) + 5),     \
        INV_FTERM_1((b) + 6), INV_FTERM_1((b) + 7)
#define INV_FTERM_64(b)                                                       \
    INV_FTERM_8((b) + 0), INV_FTERM_8((b) + 8), INV_FTERM_8((b) + 16),        \
        INV_FTERM_8((b) + 24), INV_FTERM_8((b) + 32), INV_FTERM_8((b) + 40),  \
        INV_FTERM_8((b) + 48), INV_FTERM_8((b) + 56)

static const f32 kInvFterm[257] = {
    0.0f,
    INV_FTERM_64(1),
    INV_FTERM_64(65),
    INV_FTERM_64(129),
    INV_FTERM_64(193),
};

static u32 FObjLoadWait(HSD_FObj* fobj)
{
    u32 st = HSD_FObjGetState(fobj);
    HSD_ASSERT(0x16C, st == FOBJ_LOAD_WAIT);

    if ((unsigned) (fobj->ad - fobj->ad_head) >= fobj->length) {
        return 6;
    } else {
        u16 fterm = parseWait(&fobj->ad);
        fobj->fterm = fterm;
        fobj->inv_fterm = fterm <= 256 ? kInvFterm[fterm]
                                       : (f32) (1.0 / (f64) fterm);
        fobj->flags |= 0x20;
        return HSD_FObjSetState(fobj, 2);
    }
}

static u32 FObjAnimCON(HSD_FObj* fobj)
{
    u32 st = HSD_FObjGetState(fobj);
    HSD_ASSERT(0x17F, st == FOBJ_LOAD_DATA0 || st == FOBJ_LOAD_DATA);

    fobj->p0 = fobj->p1;
    fobj->p1 = parseFloat(&fobj->ad, fobj->frac_value);
    if (fobj->op_intrp != 5) {
        fobj->d0 = fobj->d1;
        fobj->d1 = 0.0F;
    }

    return HSD_FObjSetState(fobj, st == FOBJ_LOAD_DATA0 ? 3 : 4);
}

static u32 FObjAnimLinear(HSD_FObj* fobj)
{
    u32 st = HSD_FObjGetState(fobj);
    HSD_ASSERT(0x193, st == FOBJ_LOAD_DATA0 || st == FOBJ_LOAD_DATA);

    fobj->p0 = fobj->p1;
    fobj->p1 = parseFloat(&fobj->ad, fobj->frac_value);
    if (fobj->op_intrp != 5) {
        fobj->d0 = fobj->d1;
        fobj->d1 = 0.0F;
    }

    return HSD_FObjSetState(fobj, st == FOBJ_LOAD_DATA0 ? 3 : 4);
}

static u32 FObjAnimSPL0(HSD_FObj* fobj)
{
    u32 st = HSD_FObjGetState(fobj);
    HSD_ASSERT(0x1A7, st == FOBJ_LOAD_DATA0 || st == FOBJ_LOAD_DATA);

    fobj->p0 = fobj->p1;
    fobj->d0 = fobj->d1;
    fobj->p1 = parseFloat(&fobj->ad, fobj->frac_value);
    fobj->d1 = 0.0F;

    return HSD_FObjSetState(fobj, st == FOBJ_LOAD_DATA0 ? 3 : 4);
}

static u32 FObjAnimSPL(HSD_FObj* fobj)
{
    u32 st = HSD_FObjGetState(fobj);
    HSD_ASSERT(0x1B9, st == FOBJ_LOAD_DATA0 || st == FOBJ_LOAD_DATA);

    fobj->p0 = fobj->p1;
    fobj->p1 = parseFloat(&fobj->ad, fobj->frac_value);
    fobj->d0 = fobj->d1;
    fobj->d1 = parseFloat(&fobj->ad, fobj->frac_slope);

    return HSD_FObjSetState(fobj, st == FOBJ_LOAD_DATA0 ? 3 : 4);
}

static u32 FObjAnimSLP(HSD_FObj* fobj)
{
    u32 st = HSD_FObjGetState(fobj);
    HSD_ASSERT(0x1CC, st == FOBJ_LOAD_DATA0 || st == FOBJ_LOAD_DATA);

    fobj->d0 = fobj->d1;
    fobj->d1 = parseFloat(&fobj->ad, fobj->frac_slope);

    return HSD_FObjGetState(fobj);
}

static u32 FObjAnimKey(HSD_FObj* fobj)
{
    u32 st = HSD_FObjGetState(fobj);
    HSD_ASSERT(0x1E9, st == FOBJ_LOAD_DATA0 || st == FOBJ_LOAD_DATA);

    FObjLaunchKeyData(fobj);
    fobj->p1 = parseFloat(&fobj->ad, fobj->frac_value);
    fobj->flags |= 0x40;

    return HSD_FObjSetState(fobj, st == FOBJ_LOAD_DATA0 ? 3 : 4);
}

static inline u32 FObjLoadData(HSD_FObj* fobj)
{
    if ((unsigned) (fobj->ad - fobj->ad_head) >= fobj->length) {
        return 6;
    } else {
        fobj->op_intrp = fobj->op;
        if (fobj->nb_pack == 0) {
            fobj->op = parseOpCode(&fobj->ad);
            fobj->nb_pack = parsePackInfo(&fobj->ad);
        }

        fobj->nb_pack -= 1;

        switch (fobj->op) {
        case HSD_A_OP_CON:
            return FObjAnimCON(fobj);

        case HSD_A_OP_LIN:
            return FObjAnimLinear(fobj);

        case HSD_A_OP_SPL0:
            return FObjAnimSPL0(fobj);

        case HSD_A_OP_SPL:
            return FObjAnimSPL(fobj);

        case HSD_A_OP_SLP:
            return FObjAnimSLP(fobj);

        case HSD_A_OP_KEY:
            return FObjAnimKey(fobj);

        default:
            return 0;
        }
    }
}

static inline bool FObjEvalAnim(HSD_FObj* fobj, HSD_ObjData* fobjdata)
{
    f32 phi_f0;

    switch (fobj->op_intrp) {
    case HSD_A_OP_KEY:
        if (fobj->flags & 0x80) {
            fobjdata->fv = fobj->p0;
            fobj->flags &= 0xFFFFFF7F;
        } else {
            return false;
        }
        break;
    case HSD_A_OP_CON:
        if (fobj->time >= fobj->fterm) {
            phi_f0 = fobj->p1;
        } else {
            phi_f0 = fobj->p0;
        }
        fobjdata->fv = phi_f0;
        break;
    case HSD_A_OP_LIN:
        if (fobj->flags & 0x20) {
            fobj->flags = fobj->flags & 0xFFFFFFDF;
            if (fobj->fterm != 0) {
                u16 fterm = fobj->fterm;
#ifdef TARGET_PC
                if ((fterm & (fterm - 1)) != 0 &&
                    pc_net_deterministic != NULL && pc_net_deterministic())
                {
                    fobj->d0 = (fobj->p1 - fobj->p0) / fterm;
                } else
#endif
                {
                    fobj->d0 = (fobj->p1 - fobj->p0) * fobj->inv_fterm;
                }
            } else {
                fobj->d0 = 0;
                fobj->p0 = fobj->p1;
            }
        }
        fobjdata->fv = fobj->d0 * fobj->time + fobj->p0;
        break;
    case HSD_A_OP_SPL0:
    case HSD_A_OP_SPL:
    case HSD_A_OP_SLP:
        if (fobj->fterm != 0) {
            fobjdata->fv =
                splGetHelmite(fobj->inv_fterm, fobj->time, fobj->p0,
                              fobj->p1, fobj->d0, fobj->d1);
        } else {
            fobjdata->fv = fobj->p1;
        }
        break;
    default:
        break;
    }
    return true;
}

static inline void FObjUpdateJObj(HSD_FObj* fobj, HSD_JObj* jobj, bool* dirty)
{
    HSD_ObjData fobjdata = { 0 };
    if (!FObjEvalAnim(fobj, &fobjdata)) {
        return;
    }
    switch (fobj->obj_type) {
    case HSD_A_J_ROTX:
        if (jobj->flags & JOBJ_JOINT1) {
            HSD_RObj* robj = HSD_RObjGetByType(jobj->robj, REFTYPE_IKHINT, 0);
            if (robj != NULL) {
                robj->u.ik_hint.rotate_x = fobjdata.fv;
            }
        }
        HSD_ASSERT(640, !(jobj->flags & JOBJ_USE_QUATERNION));
        jobj->rotate.x = fobjdata.fv;
        *dirty = true;
        break;
    case HSD_A_J_ROTY:
        HSD_ASSERT(661, !(jobj->flags & JOBJ_USE_QUATERNION));
        jobj->rotate.y = fobjdata.fv;
        *dirty = true;
        break;
    case HSD_A_J_ROTZ:
        HSD_ASSERT(682, !(jobj->flags & JOBJ_USE_QUATERNION));
        jobj->rotate.z = fobjdata.fv;
        *dirty = true;
        break;
    case HSD_A_J_TRAX:
        jobj->translate.x = fobjdata.fv;
        *dirty = true;
        break;
    case HSD_A_J_TRAY:
        jobj->translate.y = fobjdata.fv;
        *dirty = true;
        break;
    case HSD_A_J_TRAZ:
        jobj->translate.z = fobjdata.fv;
        *dirty = true;
        break;
    case HSD_A_J_SCAX:
        if (fabsf_bitwise(fobjdata.fv) < 1e-3F) {
            fobjdata.fv = 1e-3F;
        }
        jobj->scale.x = fobjdata.fv;
        *dirty = true;
        break;
    case HSD_A_J_SCAY:
        if (fabsf_bitwise(fobjdata.fv) < 1e-3F) {
            fobjdata.fv = 1e-3F;
        }
        jobj->scale.y = fobjdata.fv;
        *dirty = true;
        break;
    case HSD_A_J_SCAZ:
        if (fabsf_bitwise(fobjdata.fv) < 1e-3F) {
            fobjdata.fv = 1e-3F;
        }
        jobj->scale.z = fobjdata.fv;
        *dirty = true;
        break;
    default:
        if (*dirty) {
            if (!(jobj->flags & JOBJ_MTX_INDEP_SRT)) {
                HSD_JObjSetMtxDirty(jobj);
            }
            *dirty = false;
        }
        JObjUpdateFunc(jobj, fobj->obj_type, &fobjdata);
        break;
    }
}

void FObjUpdateAnim(HSD_FObj* fobj, void* obj, HSD_ObjUpdateFunc obj_update)
{
    HSD_ObjData fobjdata = { 0 };

    if (obj_update == NULL) {
        return;
    }
    if (!FObjEvalAnim(fobj, &fobjdata)) {
        return;
    }
    obj_update(obj, fobj->obj_type, &fobjdata);
}

static inline void FObjInterpretAnimCore(HSD_FObj* fobj, void* obj,
                                         HSD_ObjUpdateFunc obj_update,
                                         f32 rate, bool is_jobj, bool* dirty)
{
    f32 fterm;
    u32 state;

    if (fobj == NULL) {
        return;
    }
    state = fobj->flags & 0xF;
    if (state == 0) {
        return;
    }
    fobj->time += rate;
    if (fobj->time < 0.0) {
        return;
    }
    if (state == 5) {
        if (!(fobj->fterm <= fobj->time)) {
            if (is_jobj) {
                FObjUpdateJObj(fobj, (HSD_JObj*) obj, dirty);
            } else {
                FObjUpdateAnim(fobj, obj, obj_update);
            }
            return;
        }
        state = 3;
        fterm = fobj->fterm;
        fobj->time -= fobj->fterm;
        HSD_FObjSetState(fobj, state);
    } else {
        fterm = 0.0F;
    }
    {
        for (;;) {
            switch (state) {
            case 6: {
                fobj->time += fterm;
                FObjLaunchKeyData(fobj);
                if (is_jobj) {
                    FObjUpdateJObj(fobj, (HSD_JObj*) obj, dirty);
                } else {
                    FObjUpdateAnim(fobj, obj, obj_update);
                }
                return;
            }
            case 1:
            case 2: {
                state = FObjLoadData(fobj);
                break;
            }
            case 3: {
                if ((fobj->flags & 0x80) != 0) {
                    if (is_jobj) {
                        FObjUpdateJObj(fobj, (HSD_JObj*) obj, dirty);
                    } else {
                        FObjUpdateAnim(fobj, obj, obj_update);
                    }
                }
                state = FObjLoadWait(fobj);
                break;
            }
            case 4: {
                if (fobj->fterm <= fobj->time) {
                    u8 _[8];
                    state =
#ifdef MUST_MATCH
                        state =
#endif
                            3;

                    fterm = fobj->fterm;
                    fobj->time -= fobj->fterm;
                    HSD_FObjSetState(fobj, state);
                    break;
                }
                if (is_jobj) {
                    FObjUpdateJObj(fobj, (HSD_JObj*) obj, dirty);
                } else {
                    FObjUpdateAnim(fobj, obj, obj_update);
                }
                state =
#ifdef MUST_MATCH
                    state =
#endif
                        5;
                HSD_FObjSetState(fobj, state);
                return;
            }
            case 5: {
                state =
#ifdef MUST_MATCH
                    state =
#endif
                        4;
                HSD_FObjSetState(fobj, state);
                break;
            }
            case 0:
                return;
            }
        }
    }
}

void HSD_FObjInterpretAnim(HSD_FObj* fobj, void* obj,
                           HSD_ObjUpdateFunc obj_update, f32 rate)
{
    FObjInterpretAnimCore(fobj, obj, obj_update, rate, false, NULL);
}

void HSD_FObjInterpretAnimAll(void* fobj, void* obj,
                              HSD_ObjUpdateFunc obj_update, f32 rate)
{
    HSD_FObj* fobjNew = (HSD_FObj*) fobj;
    if (obj_update == JObjUpdateFunc && obj != NULL) {
        HSD_JObj* jobj = (HSD_JObj*) obj;
        bool dirty = false;
        while (fobjNew != NULL) {
            FObjInterpretAnimCore(fobjNew, jobj, JObjUpdateFunc, rate, true,
                                  &dirty);
            fobjNew = fobjNew->next;
        }
        if (dirty && !(jobj->flags & JOBJ_MTX_INDEP_SRT)) {
            HSD_JObjSetMtxDirty(jobj);
        }
        return;
    }
    while (fobjNew != NULL) {
        FObjInterpretAnimCore(fobjNew, obj, obj_update, rate, false, NULL);
        fobjNew = fobjNew->next;
    }
}

HSD_FObj* HSD_FObjLoadDesc(HSD_FObjDesc* desc)
{
    if (desc != NULL) {
        HSD_FObj* fobj = HSD_FObjAlloc();
        fobj->next = HSD_FObjLoadDesc(DP(HSD_FObjDesc, desc->next));
        fobj->startframe = desc->startframe;
        fobj->obj_type = desc->type;
        fobj->frac_value = desc->frac_value;
        fobj->frac_slope = desc->frac_slope;
        fobj->ad_head = DP(u8, desc->ad);
        fobj->length = desc->length;
        fobj->flags = 0;
        return fobj;
    }
    return NULL;
}

HSD_FObj* HSD_FObjAlloc(void)
{
    HSD_FObj* new = HSD_ObjAlloc(HSD_FObjGetAllocData());
    HSD_ASSERT(0x2F3, new);
    memset(new, 0, sizeof(HSD_FObj));
    return new;
}

void HSD_FObjFree(HSD_FObj* fobj)
{
    HSD_ObjFree(HSD_FObjGetAllocData(), fobj);
}
