#include "pobj.h"

#include <math.h> // IWYU pragma: keep
#include <stdlib.h>
#include <string.h>
#if defined(__ARM_NEON) && defined(TARGET_PC)
#include <arm_neon.h>
#endif
#include <hsd_native.h>

#include "aobj.h"
#include "class.h"
#include "debug.h"
#include "displayfunc.h"
#include "draw_prep.h"
#include "forward.h"
#include "id.h"
#include "jobj.h"
#include "memory.h"
#include "mtx.h"
#include "perf.h"
#include "skin_gpu.h"
#include "skin_worker.h"
#include "state.h"
#include "tobj.h"
#include "util.h"
#include <dolphin/gx.h>
#include <dolphin/mtx.h>
#include <dolphin/os.h>
#include <pc/pc.h>

static void PObjInfoInit(void);

HSD_PObjInfo hsdPObj = { PObjInfoInit };

static HSD_PObjInfo* default_class = NULL;

static f32 (*vertex_buffer)[3] = NULL;
static f32 (*normal_buffer)[3] = NULL;
static u32 vertex_buffer_size = 0;
static u32 normal_buffer_size = 0;

static HSD_VtxDescList* prev_vtxdesclist_array = NULL;
static HSD_VtxDescList* prev_vtxdesc = NULL;

static struct mtx_mark_t {
    void* obj;
    u32 mark;
} mtx_mark[2];

u32 HSD_PObjGetFlags(HSD_PObj* pobj)
{
    if (pobj != NULL) {
        return pobj->flags;
    }
    return 0;
}

void HSD_PObjRemoveAnimByFlags(HSD_PObj* pobj, u32 flags)
{
    if (pobj == NULL) {
        return;
    }

    if (flags & POBJ_ANIM && pobj_type(pobj) == POBJ_SHAPEANIM) {
        HSD_ShapeSet* shape_set = pobj->u.shape_set;
        HSD_AObjRemove(shape_set->aobj);
        shape_set->aobj = NULL;
    }
}

void HSD_PObjRemoveAnimAllByFlags(HSD_PObj* pobj, u32 flags)
{
    HSD_PObj* pp;

    if (pobj == NULL) {
        return;
    }

    for (pp = pobj; pp != NULL; pp = pp->next) {
        HSD_PObjRemoveAnimByFlags(pp, flags);
    }
}

/* PORT: nothing to tell anybody (HSD_AnimAdded, dobj.h): a DObj with a shape animation PObj is never noted as having no animation */
void HSD_PObjAddAnim(HSD_PObj* pobj, HSD_ShapeAnim* shapeanim)
{
    HSD_ShapeSet* st;
    if (pobj == NULL) {
        return;
    }
    HSD_ASSERT(247, pobj_type(pobj) == POBJ_SHAPEANIM && pobj->u.shape_set);
    if (shapeanim == NULL) {
        return;
    }

    st = pobj->u.shape_set;
    if (st->aobj) {
        HSD_AObjRemove(st->aobj);
    }
    st->aobj = HSD_AObjLoadDesc(DP(HSD_AObjDesc, shapeanim->aobjdesc));
}

void HSD_PObjAddAnimAll(HSD_PObj* pobj, HSD_ShapeAnim* shapeanim)
{
    HSD_PObj* po;
    HSD_ShapeAnim* sa;

    if (pobj == NULL || shapeanim == NULL) {
        return;
    }

    for (po = pobj, sa = shapeanim; po != NULL; po = po->next, sa = next_dp(HSD_ShapeAnim, sa))
    {
        HSD_PObjAddAnim(po, sa);
    }
}

void HSD_PObjReqAnimByFlags(HSD_PObj* pobj, f32 startframe, u32 flags)
{
    if (pobj == NULL) {
        return;
    }

    if (flags & POBJ_ANIM && pobj_type(pobj) == POBJ_SHAPEANIM) {
        HSD_AObjReqAnim(pobj->u.shape_set->aobj, startframe);
    }
}

void HSD_PObjReqAnimAllByFlags(HSD_PObj* pobj, f32 startframe, u32 flags)
{
    HSD_PObj* pp;

    if (pobj == NULL) {
        return;
    }

    for (pp = pobj; pp; pp = pp->next) {
        HSD_PObjReqAnimByFlags(pp, startframe, flags);
    }
}

static void ShapeSetSetAnimResult(HSD_ShapeSet* shape_set, u32 type,
                                  HSD_ObjData* val)
{
    if (shape_set->flags & SHAPESET_ADDITIVE) {
        shape_set->blend.bp[type - HSD_A_S_W0] = val->fv;
    } else {
        shape_set->blend.bl = val->fv;
    }
}

static void PObjUpdateFunc(void* obj, int type, HSD_ObjData* val)
{
    HSD_PObj* pobj = HSD_POBJ(obj);
    if (pobj == NULL) {
        return;
    }

    if (pobj_type(pobj) == POBJ_SHAPEANIM) {
        ShapeSetSetAnimResult(pobj->u.shape_set, type, val);
    }
}

void HSD_PObjAnim(HSD_PObj* pobj)
{
    if (pobj != NULL && pobj_type(pobj) == POBJ_SHAPEANIM) {
        HSD_AObjInterpretAnim(pobj->u.shape_set->aobj, pobj, PObjUpdateFunc);
    }
}

void HSD_PObjAnimAll(HSD_PObj* pobj)
{
    HSD_PObj* pp;

    if (pobj != NULL) {
        for (pp = pobj; pp != NULL; pp = pp->next) {
            HSD_PObjAnim(pp);
        }
    }
}

static HSD_Envelope* HSD_EnvelopeAlloc(void)
{
    HSD_Envelope* envelope = hsdAllocMemPiece(sizeof(HSD_Envelope));
    HSD_ASSERT(441, envelope);
    memset(envelope, 0, sizeof(HSD_Envelope));
    return envelope;
}

static void HSD_EnvelopeFree(HSD_Envelope* env)
{
    if (env != NULL) {
        hsdFreeMemPiece(env, sizeof(HSD_Envelope));
    }
}

static void HSD_EnvelopeListFree(HSD_SList* list)
{
    while (list) {
        HSD_Envelope* env = list->data;
        while (env) {
            HSD_Envelope* next = env->next;
            HSD_JObjUnrefThis(env->jobj);
            HSD_EnvelopeFree(env);
            env = next;
        }
        list = HSD_SListRemove(list);
    }
}

static HSD_SList* loadEnvelopeDesc(DiscU32* edesc_p)
{
    HSD_SList* list = NULL;
    HSD_SList** list_p = &list;

    if (edesc_p == NULL) {
        return NULL;
    }

    while (edesc_p->v) {
        HSD_Envelope* envelope = NULL;
        HSD_Envelope** env_p = &envelope;
        HSD_EnvelopeDesc* edesc = DP(HSD_EnvelopeDesc, edesc_p->v);

        while (edesc->joint) {
            *env_p = HSD_EnvelopeAlloc();
            (*env_p)->weight = edesc->weight;
            env_p = &((*env_p)->next);
            edesc++;
        }

        (*list_p) = HSD_SListAlloc();
        (*list_p)->data = envelope;
        list_p = &((*list_p)->next);
        edesc_p++;
    }
    return list;
}

static void HSD_ShapeSetFree(HSD_ShapeSet* shape_set)
{
    if (!shape_set) {
        return;
    }
    hsdFreeMemPiece(shape_set, sizeof(HSD_ShapeSet));
}

static void HSD_ShapeSetRemove(HSD_ShapeSet* shape_set)
{
    if (shape_set == NULL) {
        return;
    }

    if (shape_set->flags & SHAPESET_ADDITIVE) {
        HSD_Free(shape_set->blend.bp);
    }

    HSD_AObjRemove(shape_set->aobj);
    HSD_ShapeSetFree(shape_set);
}

static HSD_ShapeSet* loadShapeSetDesc(HSD_ShapeSetDesc* sdesc)
{
    int i;

    HSD_ShapeSet* shape_set = hsdAllocMemPiece(sizeof(HSD_ShapeSet));
    HSD_ASSERT(498, shape_set);
    memset(shape_set, 0, sizeof(HSD_ShapeSet));
    shape_set->flags = sdesc->flags;
    shape_set->nb_shape = sdesc->nb_shape;
    shape_set->nb_vertex_index = sdesc->nb_vertex_index;
    shape_set->vertex_desc = DP(HSD_VtxDescList, sdesc->vertex_desc);
    shape_set->vertex_idx_list = DP(DiscU32, sdesc->vertex_idx_list);
    shape_set->nb_normal_index = sdesc->nb_normal_index;
    shape_set->normal_desc = DP(HSD_VtxDescList, sdesc->normal_desc);
    shape_set->normal_idx_list = DP(DiscU32, sdesc->normal_idx_list);
    if (shape_set->flags & SHAPESET_ADDITIVE) {
        shape_set->blend.bp =
            (f32*) HSD_MemAlloc(shape_set->nb_shape * sizeof(f32));
        for (i = 0; i < shape_set->nb_shape; i++) {
            shape_set->blend.bp[i] = 0.0f;
        }
    } else {
        shape_set->blend.bl = 0.0f;
    }
    shape_set->aobj = NULL;
    return shape_set;
}

static s32 PObjLoad(HSD_PObj* pobj, HSD_PObjDesc* desc)
{
    pobj->next = HSD_PObjLoadDesc(DP(HSD_PObjDesc, desc->next));
    pobj->verts = DP(HSD_VtxDescList, desc->verts);
    pobj->flags = desc->flags;
    pobj->n_display = desc->n_display;
    pobj->display = DP(u8, desc->display);
    pc_vtx_array_scan(desc);
    switch (pobj_type(pobj)) {
    case POBJ_SHAPEANIM:
        pobj->u.shape_set = loadShapeSetDesc(DP(HSD_ShapeSetDesc, desc->u.shape_set));
        break;

    case POBJ_ENVELOPE:
        pobj->u.envelope_list = loadEnvelopeDesc(DP(DiscU32, desc->u.envelope_p));
        break;

    case POBJ_SKIN:
        break;

    default:
        HSD_Panic(__FILE__, 580, "pobj: unexected type.\n");
    }

    // _HSD_NeedCacheInvalidate(HSD_CACHE_VTX); // NOTE: This does not exist in
    // Melee's sysdolphin, but is a potential optimization

    return 0;
}

HSD_PObj* HSD_PObjLoadDesc(HSD_PObjDesc* pobjdesc)
{
    if (pobjdesc != NULL) {
        HSD_PObj* pobj;
        HSD_ClassInfo* info;

        if (!pobjdesc->class_name ||
            !(info = hsdSearchClassInfo(DP(char, pobjdesc->class_name))))
        {
            pobj = HSD_PObjAlloc();
        } else {
            pobj = hsdNew(info);
            HSD_ASSERT(605, pobj);
        }
        HSD_POBJ_METHOD(pobj)->load(pobj, pobjdesc);
        return pobj;
    } else {
        return NULL;
    }
}

void HSD_PObjRemove(HSD_PObj* pobj)
{
    hsdDelete(pobj);
}

void HSD_PObjRemoveAll(HSD_PObj* pobj)
{
    HSD_PObj* next;

    while (pobj != NULL) {
        next = pobj->next;
        HSD_PObjRemove(pobj);
        pobj = next;
    }
}

HSD_PObjInfo* HSD_PObjGetDefaultClass(void)
{
    return default_class ? default_class : &hsdPObj;
}

void HSD_PObjSetDefaultClass(HSD_PObjInfo* info)
{
    if (info != NULL) {
        HSD_ASSERT(673, hsdIsDescendantOf(info, &hsdPObj));
    }
    default_class = info;
}

HSD_PObj* HSD_PObjAlloc(void)
{
    HSD_PObj* pobj = hsdNew((HSD_ClassInfo*) (HSD_PObjGetDefaultClass()));
    HSD_ASSERT(703, pobj);
    return pobj;
}

void HSD_PObjFree(HSD_PObj* pobj)
{
    if (pobj) {
        HSD_CLASS_METHOD(pobj)->destroy((HSD_Class*) pobj);
    }
}

static void resolveEnvelope(HSD_SList* list, DiscU32* edesc_p)
{
    if (list == NULL || edesc_p == NULL) {
        return;
    }

    for (; list && edesc_p->v; list = list->next, edesc_p++) {
        HSD_Envelope* env = list->data;
        HSD_EnvelopeDesc* edesc = DP(HSD_EnvelopeDesc, edesc_p->v);

        while (env && edesc->joint) {
            HSD_JObjUnrefThis(env->jobj);
            env->jobj = HSD_IDGetData((uintptr_t) DP(HSD_Joint, edesc->joint), NULL);
            HSD_ASSERT(736, env->jobj);
            HSD_JObjRefThis(env->jobj);
            env = env->next;
            edesc++;
        }
    }
}

void HSD_PObjResolveRefs(HSD_PObj* pobj, HSD_PObjDesc* pdesc)
{
    if (!pobj || !pdesc) {
        return;
    }

    switch (pobj_type(pobj)) {
    case POBJ_ENVELOPE:
        resolveEnvelope(pobj->u.envelope_list, DP(DiscU32, pdesc->u.envelope_p));
        break;

    case POBJ_SKIN:
        HSD_JObjUnrefThis(pobj->u.jobj);
        pobj->u.jobj = NULL;
        if (pdesc->u.joint != 0) {
            pobj->u.jobj = HSD_IDGetData((uintptr_t) DP(HSD_Joint, pdesc->u.joint), NULL);
            HSD_ASSERT(0x2FB, pobj->u.jobj);
            HSD_JObjRefThis(pobj->u.jobj);
        }
        break;

    default:
        break;
    }
}

void HSD_PObjResolveRefsAll(HSD_PObj* pobj, HSD_PObjDesc* pdesc)
{
    for (; pobj != NULL && pdesc != NULL;
         pobj = pobj->next, pdesc = DP(HSD_PObjDesc, pdesc->next))
    {
        HSD_PObjResolveRefs(pobj, pdesc);
    }
}

void HSD_ClearVtxDesc(void)
{
    GXClearVtxDesc();
    prev_vtxdesclist_array = 0;
    prev_vtxdesc = 0;
}

static void setupArrayDesc(HSD_VtxDescList* desc_list)
{
    HSD_VtxDescList* desc;

    if (prev_vtxdesclist_array != desc_list) {
        for (desc = desc_list; desc->attr != GX_VA_NULL; desc++) {
            if (desc->attr_type != GX_DIRECT) {
                GXSETARRAY(desc->attr, DP(void, desc->vertex),
                           pc_vtx_array_size(DP(void, desc->vertex)),
                           desc->stride, false);
            }
        }
        prev_vtxdesclist_array = desc_list;
    }
}

static void setupVtxDesc(HSD_PObj* pobj)
{
    HSD_VtxDescList* desc;

    if (prev_vtxdesc != pobj->verts) {
        GXClearVtxDesc();
        for (desc = pobj->verts; desc->attr != GX_VA_NULL; desc++) {
            GXSetVtxDesc(desc->attr, desc->attr_type);
            switch (desc->attr) {
            case GX_VA_PNMTXIDX:
            case GX_VA_TEX0MTXIDX:
            case GX_VA_TEX1MTXIDX:
            case GX_VA_TEX2MTXIDX:
            case GX_VA_TEX3MTXIDX:
            case GX_VA_TEX4MTXIDX:
            case GX_VA_TEX5MTXIDX:
            case GX_VA_TEX6MTXIDX:
            case GX_VA_TEX7MTXIDX:
                break;
            default:
                GXSetVtxAttrFmt(GX_VTXFMT0, desc->attr, desc->comp_cnt,
                                desc->comp_type, desc->frac);
            }
        }
        prev_vtxdesc = pobj->verts;
    }
}

static void setupShapeAnimArrayDesc(HSD_VtxDescList* desc_list)
{
    HSD_VtxDescList* desc;

    for (desc = desc_list; desc->attr != GX_VA_NULL; desc++) {
        if (desc->attr_type != GX_DIRECT) {
            switch (desc->attr) {
            case GX_VA_POS:
            case GX_VA_NRM:
            case GX_VA_NBT:
                break;
            default:
                GXSETARRAY(desc->attr, DP(void, desc->vertex),
                           pc_vtx_array_size(DP(void, desc->vertex)),
                           desc->stride, false);
            }
        }
    }
    prev_vtxdesclist_array = NULL;
}

static void setupShapeAnimVtxDesc(HSD_PObj* pobj)
{
    HSD_VtxDescList* desc;

    GXClearVtxDesc();
    for (desc = pobj->verts; desc->attr != GX_VA_NULL; desc++) {
        switch (desc->attr) {
        case GX_VA_NRM:
        case GX_VA_POS:
        case GX_VA_NBT:
            GXSetVtxDesc(desc->attr, GX_DIRECT);
            GXSetVtxAttrFmt(GX_VTXFMT0, desc->attr, desc->comp_cnt, GX_F32, 0);
            break;

        case GX_VA_PNMTXIDX:
        case GX_VA_TEX0MTXIDX:
        case GX_VA_TEX1MTXIDX:
        case GX_VA_TEX2MTXIDX:
        case GX_VA_TEX3MTXIDX:
        case GX_VA_TEX4MTXIDX:
        case GX_VA_TEX5MTXIDX:
        case GX_VA_TEX6MTXIDX:
        case GX_VA_TEX7MTXIDX:
            GXSetVtxDesc(desc->attr, desc->attr_type);
            break;

        default:
            GXSetVtxDesc(desc->attr, desc->attr_type);
            GXSetVtxAttrFmt(GX_VTXFMT0, desc->attr, desc->comp_cnt,
                            desc->comp_type, desc->frac);
        }
    }
    prev_vtxdesc = NULL;
}

/* Vertex arrays are raw big-endian GX data: decode through Disc* wrappers. */
static inline void decode_u8_xyz(void* src_base, f32 dst[3], int scale)
{
    u8* src = src_base;
    dst[0] = (f32) src[0] / scale;
    dst[1] = (f32) src[1] / scale;
    dst[2] = (f32) src[2] / scale;
}

static inline void decode_s8_xyz(void* src_base, f32 dst[3], int scale)
{
    s8* src = src_base;
    dst[0] = (f32) src[0] / scale;
    dst[1] = (f32) src[1] / scale;
    dst[2] = (f32) src[2] / scale;
}

static inline void decode_u16_xyz(void* src_base, f32 dst[3], int scale)
{
    DiscU16* src = src_base;
    dst[0] = (f32) src[0].v / scale;
    dst[1] = (f32) src[1].v / scale;
    dst[2] = (f32) src[2].v / scale;
}

static inline void decode_s16_xyz(void* src_base, f32 dst[3], int scale)
{
    DiscS16* src = src_base;
    dst[0] = (f32) src[0].v / scale;
    dst[1] = (f32) src[1].v / scale;
    dst[2] = (f32) src[2].v / scale;
}

static inline void decode_f32(void* src_base, f32* dst, int n)
{
    DiscF32* src = src_base;
    int i;
    for (i = 0; i < n; i++) {
        dst[i] = src[i].v;
    }
}

static void get_shape_vertex_xyz(HSD_ShapeSet* shape_set, int shape_id,
                                 int arrayidx, f32 dst[3])
{
    u8* index_array = DP(u8, shape_set->vertex_idx_list[shape_id].v);
    int idx;
    void* src_base;

    if (shape_set->vertex_desc->attr_type == GX_INDEX16) {
        idx = index_array[arrayidx * 2];
        idx = (idx << 8) + index_array[arrayidx * 2 + 1];
    } else {
        idx = index_array[arrayidx];
    }

    HSD_ASSERT(1102, shape_set->vertex_desc->comp_cnt == GX_POS_XYZ);
    src_base = DP(u8, shape_set->vertex_desc->vertex) +
               idx * shape_set->vertex_desc->stride;

    if (shape_set->vertex_desc->comp_type == GX_F32) {
        decode_f32(src_base, dst, 3);
    } else {
        int decimal_point = 1 << shape_set->vertex_desc->frac;
        switch (shape_set->vertex_desc->comp_type) {
        case GX_U8:
            decode_u8_xyz(src_base, dst, decimal_point);
            break;

        case GX_S8:
            decode_s8_xyz(src_base, dst, decimal_point);
            break;

        case GX_U16:
            decode_u16_xyz(src_base, dst, decimal_point);
            break;

        case GX_S16:
            decode_s16_xyz(src_base, dst, decimal_point);
            break;

        default:
            HSD_Panic(__FILE__, 1145, "unexpected vertex type.\n");
        }
    }
}

static void get_shape_normal_xyz(HSD_ShapeSet* shape_set, int shape_id,
                                 int arrayidx, float dst[3])
{
    u8* index_array = DP(u8, shape_set->normal_idx_list[shape_id].v);
    int idx;
    void* src_base;

    if (shape_set->normal_desc->attr_type == GX_INDEX16) {
        idx = index_array[arrayidx * 2];
        idx = (idx << 8) + index_array[arrayidx * 2 + 1];
    } else {
        idx = index_array[arrayidx];
    }

    HSD_ASSERT(1165, shape_set->normal_desc->comp_cnt == GX_NRM_XYZ);
    src_base = DP(u8, shape_set->normal_desc->vertex) +
               idx * shape_set->normal_desc->stride;

    if (shape_set->normal_desc->comp_type == GX_F32) {
        decode_f32(src_base, dst, 3);
    } else {
        int decimal_point = 1 << shape_set->normal_desc->frac;
        switch (shape_set->normal_desc->comp_type) {
        case GX_U8:
            decode_u8_xyz(src_base, dst, decimal_point);
            break;
        case GX_S8:
            decode_s8_xyz(src_base, dst, decimal_point);
            break;
        case GX_U16:
            decode_u16_xyz(src_base, dst, decimal_point);
            break;
        case GX_S16:
            decode_s16_xyz(src_base, dst, decimal_point);
            break;
        default:
            HSD_Panic(__FILE__, 1208, "unexpected normal type.");
        }
    }
}

static void get_shape_nbt_xyz(HSD_ShapeSet* shape_set, int shape_id,
                              int arrayidx, float* dst)
{
    u8* index_array = DP(u8, shape_set->normal_idx_list[shape_id].v);
    int i, idx;
    void* src_base;

    HSD_ASSERT(1221, shape_set->normal_desc->attr == GX_VA_NBT);

    if (shape_set->normal_desc->attr_type == GX_INDEX16) {
        idx = index_array[arrayidx * 2];
        idx = (idx << 8) + index_array[arrayidx * 2 + 1];
    } else {
        idx = index_array[arrayidx];
    }

    HSD_ASSERT(1230, shape_set->normal_desc->comp_cnt == GX_NRM_XYZ);

    src_base = DP(u8, shape_set->normal_desc->vertex) +
               idx * shape_set->normal_desc->stride;

    if (shape_set->normal_desc->comp_type == GX_F32) {
        decode_f32(src_base, dst, 9);
    } else {
        int decimal_point = 1 << shape_set->normal_desc->frac;
        switch (shape_set->normal_desc->comp_type) {
        case GX_U8:
            for (i = 0; i < 9; i++) {
                dst[i] = (float) ((u8*) src_base)[i] / decimal_point;
            }
            break;
        case GX_S8:
            for (i = 0; i < 9; i++) {
                dst[i] = (float) ((s8*) src_base)[i] / decimal_point;
            }
            break;
        case GX_U16:
            for (i = 0; i < 9; i++) {
                dst[i] = (float) ((DiscU16*) src_base)[i].v / decimal_point;
            }
            break;
        case GX_S16:
            for (i = 0; i < 9; i++) {
                dst[i] = (float) ((DiscS16*) src_base)[i].v / decimal_point;
            }
            break;
        default:
            HSD_Panic(__FILE__, 1261, "unexpected normal type.");
        }
    }
}

static void interpretShapeAnimDisplayList(HSD_PObj* pobj, float (*vertex)[3],
                                          float (*normal)[3])
{
    u8* dl = pobj->display;
    int length = pobj->n_display << 5;
    int l;

    for (l = 0; l + 3 < length;) {
        int n = dl[1] << 8 | dl[2];
        int m = 3;
        int i, j;

        if ((dl[0] & GX_OPCODE_MASK) == GX_NOP) {
            break;
        }
        GXBegin((GXPrimitive) (dl[0] & GX_OPCODE_MASK),
                (GXVtxFmt) (dl[0] & GX_VAT_MASK), n);
        for (i = 0; i < n; i++) {
            for (j = 0;; j++) {
                HSD_VtxDescList* desc = &pobj->verts[j];
                if (desc->attr == GX_VA_NULL) {
                    break;
                } else {
                    u16 idx = dl[m++];
                    switch (desc->attr) {
                    case GX_VA_PNMTXIDX:
                    case GX_VA_TEX0MTXIDX:
                    case GX_VA_TEX1MTXIDX:
                    case GX_VA_TEX2MTXIDX:
                    case GX_VA_TEX3MTXIDX:
                    case GX_VA_TEX4MTXIDX:
                    case GX_VA_TEX5MTXIDX:
                    case GX_VA_TEX6MTXIDX:
                    case GX_VA_TEX7MTXIDX:
                        GXTexCoord1u8(idx);
                        break;

                    case GX_VA_POS:
                        if (desc->attr_type == GX_INDEX16) {
                            idx = (idx << 8) | dl[m++];
                        }
                        GXPosition3f32(vertex[idx][0], vertex[idx][1],
                                       vertex[idx][2]);
                        break;

                    case GX_VA_NRM:
                        if (desc->attr_type == GX_INDEX16) {
                            idx = (idx << 8) | dl[m++];
                        }
                        GXNormal3f32(normal[idx][0], normal[idx][1],
                                     normal[idx][2]);
                        break;

                    case GX_VA_NBT:
                        if (desc->attr_type == GX_INDEX16) {
                            idx = (idx << 8) | dl[m++];
                        }
                        idx *= 3;
                        GXNormal3f32(normal[idx + 0][0], normal[idx + 0][1],
                                     normal[idx + 0][2]);
                        GXNormal3f32(normal[idx + 1][0], normal[idx + 1][1],
                                     normal[idx + 1][2]);
                        GXNormal3f32(normal[idx + 2][0], normal[idx + 2][1],
                                     normal[idx + 2][2]);
                        break;

                    case GX_VA_TEX0:
                    case GX_VA_TEX1:
                    case GX_VA_TEX2:
                    case GX_VA_TEX3:
                    case GX_VA_TEX4:
                    case GX_VA_TEX5:
                    case GX_VA_TEX6:
                    case GX_VA_TEX7:
                        if (desc->attr_type == GX_INDEX16) {
                            idx = (idx << 8) | dl[m++];
                            GXTexCoord1x16(idx);
                        } else {
                            GXTexCoord1x8(idx);
                        }
                        break;

                    case GX_VA_CLR0:
                    case GX_VA_CLR1:
                        if (desc->attr_type == GX_INDEX16) {
                            idx = (idx << 8) | dl[m++];
                            GXColor1x16(idx);
                        } else if (desc->attr_type == GX_INDEX8) {
                            GXColor1x8(idx);
                        } else {
                            switch (desc->comp_type) {
                            case GX_RGB565:
                            case GX_RGBA4:
                                GXColor1u16((idx << 8) | dl[m++]);
                                break;
                            case GX_RGB8:
                            case GX_RGBA6:
                                GXColor3u8(idx, dl[m], dl[m + 1]);
                                m += 2;
                                break;
                            case GX_RGBA8:
                            case GX_RGBX8:
                                GXColor4u8(idx, dl[m], dl[m + 1], dl[m + 2]);
                                m += 3;
                                break;
                            }
                        }
                        break;
                    default:
                        if (desc->attr_type == GX_INDEX16) {
                            idx = (idx << 8) | dl[m++];
                        }
                        OSReport("attr(%d) is not supported by sysdolphin\n",
                                 desc->attr);
                        break;
                    }
                }
            }
        }
        GXEnd();
        l += m;
        dl += m;
    }
}

#define pobj_min(x, y) (x < y ? x : y)

static void drawShapeAnim(HSD_PObj* pobj)
{
    HSD_ShapeSet* shape_set = pobj->u.shape_set;
    f32 blend;
    int shape_id, i;
    int blend_nbt = 0;

    if (vertex_buffer_size == 0) {
        vertex_buffer_size = HSD_DEFAULT_MAX_SHAPE_VERTICES;
        vertex_buffer = HSD_MemAlloc(vertex_buffer_size * sizeof(f32[3]));
    }
    HSD_ASSERT(1407, vertex_buffer_size >= shape_set->nb_vertex_index);
    if (shape_set->normal_desc && normal_buffer_size == 0) {
        normal_buffer_size = HSD_DEFAULT_MAX_SHAPE_NORMALS;
        normal_buffer = HSD_MemAlloc(normal_buffer_size * sizeof(f32[3]));
    }

    if (shape_set->normal_desc) {
        if (shape_set->normal_desc->attr == GX_VA_NRM) {
            HSD_ASSERT(1416, normal_buffer_size >= shape_set->nb_normal_index);
            blend_nbt = 0;
        } else {
            HSD_ASSERT(1419, normal_buffer_size >= shape_set->nb_normal_index * 3);
            blend_nbt = 1;
        }
    }

    if (shape_set->flags & SHAPESET_AVERAGE) {
        blend = shape_set->blend.bl;
        shape_id = pobj_min(MAX(0, (int) blend), shape_set->nb_shape - 1);
        blend = pobj_min(MAX(0.0, blend - (f32) shape_id), 1.0f);
        for (i = 0; i < shape_set->nb_vertex_index; i++) {
            f32 s0[3], s1[3];

            get_shape_vertex_xyz(shape_set, shape_id, i, s0);
            get_shape_vertex_xyz(
                shape_set, pobj_min(shape_id + 1, shape_set->nb_shape - 1), i,
                s1);
            vertex_buffer[i][0] = (s1[0] - s0[0]) * blend + s0[0];
            vertex_buffer[i][1] = (s1[1] - s0[1]) * blend + s0[1];
            vertex_buffer[i][2] = (s1[2] - s0[2]) * blend + s0[2];
        }
        if (shape_set->nb_normal_index) {
            if (blend_nbt) {
                for (i = 0; i < shape_set->nb_normal_index; i++) {
                    f32 s0[9], s1[9];
                    int j, idx = i * 3;

                    get_shape_nbt_xyz(shape_set, shape_id, i, s0);
                    get_shape_nbt_xyz(
                        shape_set,
                        pobj_min(shape_id + 1, shape_set->nb_shape - 1), i,
                        s1);
                    for (j = 0; j < 9; j++) {
                        normal_buffer[idx][j] =
                            (s1[j] - s0[j]) * blend + s0[j];
                    }
                }
            } else {
                for (i = 0; i < shape_set->nb_normal_index; i++) {
                    f32 s0[3], s1[3];

                    get_shape_normal_xyz(shape_set, shape_id, i, s0);
                    get_shape_normal_xyz(
                        shape_set,
                        pobj_min(shape_id + 1, shape_set->nb_shape - 1), i,
                        s1);
                    normal_buffer[i][0] = (s1[0] - s0[0]) * blend + s0[0];
                    normal_buffer[i][1] = (s1[1] - s0[1]) * blend + s0[1];
                    normal_buffer[i][2] = (s1[2] - s0[2]) * blend + s0[2];
                }
            }
        }
    } else {
        int j;
        f32* blend_bp;
        blend_bp = shape_set->blend.bp;
        for (i = 0; i < shape_set->nb_vertex_index; i++) {
            get_shape_vertex_xyz(shape_set, 0, i, vertex_buffer[i]);
            for (j = 0; j < shape_set->nb_shape; j++) {
                f32 b = MAX(0.0, blend_bp[j]);
                f32 s[3];

                get_shape_vertex_xyz(shape_set, j + 1, i, s);
                vertex_buffer[i][0] += s[0] * b;
                vertex_buffer[i][1] += s[1] * b;
                vertex_buffer[i][2] += s[2] * b;
            }
        }
        if (shape_set->nb_normal_index) {
            if (blend_nbt) {
                for (i = 0; i < shape_set->nb_normal_index; i++) {
                    s32 idx = i * 3;
                    get_shape_nbt_xyz(shape_set, 0, i, normal_buffer[idx]);
                    for (j = 0; j < shape_set->nb_shape; j++) {
                        f32 b = MAX(0.0, blend_bp[j]);
                        f32 s[9];
                        int k;

                        get_shape_nbt_xyz(shape_set, j + 1, i, s);
                        for (k = 0; k < 9; k++) {
                            normal_buffer[idx][k] += s[k] * b;
                        }
                    }
                }
            } else {
                for (i = 0; i < shape_set->nb_normal_index; i++) {
                    get_shape_normal_xyz(shape_set, 0, i, normal_buffer[i]);
                    for (j = 0; j < shape_set->nb_shape; j++) {
                        f32 b = MAX(0.0, blend_bp[j]);
                        f32 s[3];

                        get_shape_normal_xyz(shape_set, j + 1, i, s);
                        normal_buffer[i][0] += s[0] * b;
                        normal_buffer[i][1] += s[1] * b;
                        normal_buffer[i][2] += s[2] * b;
                    }
                }
            }
        }
    }
    interpretShapeAnimDisplayList(pobj, vertex_buffer, normal_buffer);
}

void HSD_PObjClearMtxMark(void* obj, u32 mark)
{
    int i;

    for (i = 0; i < 2; i++) {
        mtx_mark[i].obj = obj;
        mtx_mark[i].mark = mark;
    }
}

void HSD_PObjSetMtxMark(int idx, void* obj, u32 mark)
{
    if (idx < 0 || 2 <= idx) {
        return;
    }

    mtx_mark[idx].obj = obj;
    mtx_mark[idx].mark = mark;
}

void HSD_PObjGetMtxMark(int idx, void** obj, u32* mark)
{
    HSD_ASSERT(1655, obj);
    HSD_ASSERT(1656, mark);

    if (idx < 0 || 2 <= idx) {
        *obj = NULL;
        *mark = 0;
    } else {
        *obj = mtx_mark[idx].obj;
        *mark = mtx_mark[idx].mark;
    }
}

static PObjSetupFlag GetSetupFlags(HSD_JObj* jobj, u32 rendermode)
{
    PObjSetupFlag flags = SETUP_NONE;
    if (!(rendermode & 0x4000000)) {
        if (jobj->flags & JOBJ_LIGHTING) {
            flags |= SETUP_NORMAL;
        }

        if (_HSD_TObjGetCurrentByType(NULL, TEX_COORD_REFLECTION)) {
            flags |= SETUP_NORMAL | SETUP_REFLECTION;
        }

        if (_HSD_TObjGetCurrentByType(NULL, TEX_COORD_HILIGHT)) {
            flags |= SETUP_NORMAL | SETUP_HIGHLIGHT;
        }
    }

    return flags;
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

#define POBJ_NRM_CACHE_SIZE 16u

typedef struct PObjNrmEnt {
    uint8_t valid;
    float src[9];
    float nrm[9];
} PObjNrmEnt;
static PObjNrmEnt s_pobj_nrm_cache[POBJ_NRM_CACHE_SIZE];

static inline unsigned pobj_nrm_cache_idx(MtxPtr pmtx)
{
    u32 r0[3], r1[3], r2[3];
    u32 h;
    memcpy(r0, &pmtx[0][0], sizeof(r0));
    memcpy(r1, &pmtx[1][0], sizeof(r1));
    memcpy(r2, &pmtx[2][0], sizeof(r2));
    h = (r0[0] ^ r1[2]) + ((r1[1] ^ r2[0]) << 5) + ((r2[2] ^ r0[1]) << 11) +
        r0[2] + r1[0] + r2[1];
    h *= 2654435761u;
    return (unsigned) (h >> 28);
}

static int s_nrm_branchy = -1; /* MELEE_DRAWOPT bit 16 clear: the original test chain (host proof) */
static int nrm_branchy_read(void)
{
    int b = 0;
#ifndef MELEE_VITA_RELEASE
    const char* e = getenv("MELEE_DRAWOPT");
    if (e != NULL && e[0] != '\0') {
        b = !(strtoul(e, NULL, 0) & 16u);
    }
#endif
    s_nrm_branchy = b;
    return b;
}
/* cache: POBJ_NRM_CACHE_SIZE entries, one set per thread (draw_prep.c's worker brings its own) */
static inline void pobj_compute_nrm_3x3_in(PObjNrmEnt* cache, MtxPtr pmtx, float out9[9])
{
    const float m00 = pmtx[0][0], m01 = pmtx[0][1], m02 = pmtx[0][2];
    const float m10 = pmtx[1][0], m11 = pmtx[1][1], m12 = pmtx[1][2];
    const float m20 = pmtx[2][0], m21 = pmtx[2][1], m22 = pmtx[2][2];
    const unsigned slot = pobj_nrm_cache_idx(pmtx);

    if (cache[slot].valid &&
        hsd_words_eq(cache[slot].src, &pmtx[0][0], 3) &&
        hsd_words_eq(cache[slot].src + 3, &pmtx[1][0], 3) &&
        hsd_words_eq(cache[slot].src + 6, &pmtx[2][0], 3))
    {
        memcpy(out9, cache[slot].nrm, 9 * sizeof(float));
        return;
    }

    {
#if defined(__ARM_NEON) && defined(TARGET_PC)
        /* Render-only NEON dot products: strictly IEEE-matching (a*x + b*y) + c*z via vmulq_f32 + vpadd_f32 + vadd_f32 (no FMA). */
        const float32x4_t r0 = vld1q_f32(&pmtx[0][0]);
        const float32x4_t r1 = vld1q_f32(&pmtx[1][0]);
        const float32x4_t r2 = vld1q_f32(&pmtx[2][0]);
        const float32x4_t p00 = vmulq_f32(r0, r0);
        const float32x4_t p11 = vmulq_f32(r1, r1);
        const float32x4_t p22 = vmulq_f32(r2, r2);
        const float32x4_t p01 = vmulq_f32(r0, r1);
        const float32x4_t p02 = vmulq_f32(r0, r2);
        const float32x4_t p12 = vmulq_f32(r1, r2);
        const float32x2_t res01 = vadd_f32(
            vpadd_f32(vget_low_f32(p00), vget_low_f32(p11)),
            vtrn_f32(vget_high_f32(p00), vget_high_f32(p11)).val[0]);
        const float32x2_t res2d = vadd_f32(
            vpadd_f32(vget_low_f32(p22), vget_low_f32(p01)),
            vtrn_f32(vget_high_f32(p22), vget_high_f32(p01)).val[0]);
        const float32x2_t resdd = vadd_f32(
            vpadd_f32(vget_low_f32(p02), vget_low_f32(p12)),
            vtrn_f32(vget_high_f32(p02), vget_high_f32(p12)).val[0]);
        const float l0 = vget_lane_f32(res01, 0);
        const float l1 = vget_lane_f32(res01, 1);
        const float l2 = vget_lane_f32(res2d, 0);
        const float d01 = vget_lane_f32(res2d, 1);
        const float d02 = vget_lane_f32(resdd, 0);
        const float d12 = vget_lane_f32(resdd, 1);
#else
        const float l0 = m00 * m00 + m01 * m01 + m02 * m02;
        const float l1 = m10 * m10 + m11 * m11 + m12 * m12;
        const float l2 = m20 * m20 + m21 * m21 + m22 * m22;
        const float d01 = m00 * m10 + m01 * m11 + m02 * m12;
        const float d02 = m00 * m20 + m01 * m21 + m02 * m22;
        const float d12 = m10 * m20 + m11 * m21 + m12 * m22;
#endif
        /* (L-simperf: the six tests are evaluated together, without a branch per test; same values, same answer.
         *  s_nrm_branchy (MELEE_DRAWOPT bit 16 clear) keeps the original chain for the host proof.) */
        int ortho;
        if (__builtin_expect(!(s_nrm_branchy >= 0 ? s_nrm_branchy : nrm_branchy_read()), 1)) {
            ortho = (fabsf(l0 - 1.0f) < 1e-5f) & (fabsf(l1 - 1.0f) < 1e-5f) & (fabsf(l2 - 1.0f) < 1e-5f) &
                    (fabsf(d01) < 1e-5f) & (fabsf(d02) < 1e-5f) & (fabsf(d12) < 1e-5f);
        } else {
            ortho = fabsf(l0 - 1.0f) < 1e-5f && fabsf(l1 - 1.0f) < 1e-5f && fabsf(l2 - 1.0f) < 1e-5f &&
                    fabsf(d01) < 1e-5f && fabsf(d02) < 1e-5f && fabsf(d12) < 1e-5f;
        }
        if (ortho)
        {
            out9[0] = m00; out9[1] = m01; out9[2] = m02;
            out9[3] = m10; out9[4] = m11; out9[5] = m12;
            out9[6] = m20; out9[7] = m21; out9[8] = m22;
        } else if (l0 > 1e-6f &&
                   fabsf(l0 - l1) < 1e-5f * l0 && fabsf(l0 - l2) < 1e-5f * l0 &&
                   fabsf(d01) < 1e-5f * l0 && fabsf(d02) < 1e-5f * l0 &&
                   fabsf(d12) < 1e-5f * l0)
        {
            const float inv_l0 = 1.0f / l0;
#if defined(__ARM_NEON) && defined(TARGET_PC)
            const float32x4_t vinv = vdupq_n_f32(inv_l0);
            const float32x4_t o0 = vmulq_f32(r0, vinv);
            const float32x4_t o1 = vmulq_f32(r1, vinv);
            const float32x4_t o2 = vmulq_f32(r2, vinv);
            vst1_f32(out9 + 0, vget_low_f32(o0)); out9[2] = vgetq_lane_f32(o0, 2);
            vst1_f32(out9 + 3, vget_low_f32(o1)); out9[5] = vgetq_lane_f32(o1, 2);
            vst1_f32(out9 + 6, vget_low_f32(o2)); out9[8] = vgetq_lane_f32(o2, 2);
#else
            out9[0] = m00 * inv_l0; out9[1] = m01 * inv_l0; out9[2] = m02 * inv_l0;
            out9[3] = m10 * inv_l0; out9[4] = m11 * inv_l0; out9[5] = m12 * inv_l0;
            out9[6] = m20 * inv_l0; out9[7] = m21 * inv_l0; out9[8] = m22 * inv_l0;
#endif
        } else {
            Mtx n;
            HSD_MtxInverseTranspose(pmtx, n);
            out9[0] = n[0][0]; out9[1] = n[0][1]; out9[2] = n[0][2];
            out9[3] = n[1][0]; out9[4] = n[1][1]; out9[5] = n[1][2];
            out9[6] = n[2][0]; out9[7] = n[2][1]; out9[8] = n[2][2];
        }
    }

    cache[slot].src[0] = m00; cache[slot].src[1] = m01; cache[slot].src[2] = m02;
    cache[slot].src[3] = m10; cache[slot].src[4] = m11; cache[slot].src[5] = m12;
    cache[slot].src[6] = m20; cache[slot].src[7] = m21; cache[slot].src[8] = m22;
    memcpy(cache[slot].nrm, out9, 9 * sizeof(float));
    cache[slot].valid = 1;
}

static inline void pobj_compute_nrm_3x3(MtxPtr pmtx, float out9[9])
{
    pobj_compute_nrm_3x3_in(s_pobj_nrm_cache, pmtx, out9);
}

static inline void pobj_compute_nrm_mtx(MtxPtr pmtx, Mtx n)
{
    float n9[9];
    pobj_compute_nrm_3x3(pmtx, n9);
    n[0][0] = n9[0]; n[0][1] = n9[1]; n[0][2] = n9[2]; n[0][3] = 0.0f;
    n[1][0] = n9[3]; n[1][1] = n9[4]; n[1][2] = n9[5]; n[1][3] = 0.0f;
    n[2][0] = n9[6]; n[2][1] = n9[7]; n[2][2] = n9[8]; n[2][3] = 0.0f;
}

static void SetupRigidModelMtx(HSD_PObj* pobj, Mtx vmtx, Mtx pmtx,
                               u32 rendermode)
{
    HSD_JObj* jobj;
    Mtx n;
    PObjSetupFlag flags;

    jobj = HSD_JObjGetCurrent();

    {
        void* obj;
        u32 mark;

        HSD_PObjGetMtxMark(0, &obj, &mark);
        if (obj == jobj && mark == HSD_MTX_RIGID) {
            return;
        }
        HSD_PObjSetMtxMark(0, jobj, HSD_MTX_RIGID);
    }

    GXSetCurrentMtx(GX_PNMTX0);
    GXLoadPosMtxImm(pmtx, GX_PNMTX0);
    HSD_PerfCountMtxLoad();

    flags = GetSetupFlags(jobj, rendermode);

    if (flags & SETUP_NORMAL) {
        pobj_compute_nrm_mtx(pmtx, n);
        if (jobj->flags & JOBJ_LIGHTING) {
            GXLoadNrmMtxImm(n, GX_PNMTX0);
            HSD_PerfCountMtxLoad();
        }
        if (flags & SETUP_NORMAL_PROJECTION) {
            GXLoadTexMtxImm(n, GX_TEXMTX0, GX_MTX3x4);
            HSD_PerfCountMtxLoad();
        }
    }
}

static void SetupSharedVtxModelMtx(HSD_PObj* pobj, Mtx vmtx, Mtx pmtx,
                                   u32 rendermode)
{
    HSD_JObj* jobj;
    Mtx n0, n1, m;
    PObjSetupFlag flags = SETUP_NONE;

    jobj = HSD_JObjGetCurrent();
    {
        void* obj;
        u32 mark;

        HSD_PObjGetMtxMark(0, &obj, &mark);
        if (obj != jobj && mark != HSD_MTX_RIGID) {
            flags |= SETUP_JOINT0;
        }

        HSD_PObjGetMtxMark(1, &obj, &mark);
        if (obj != pobj->u.jobj && mark != HSD_MTX_RIGID) {
            flags |= SETUP_JOINT1;
        }
    }

    if (flags == SETUP_NONE) {
        return;
    }

    flags |= GetSetupFlags(jobj, rendermode);

#ifdef MUST_MATCH
    if (flags | SETUP_JOINT0)
#endif
    {
        GXSetCurrentMtx(GX_PNMTX0);
        GXLoadPosMtxImm(pmtx, GX_PNMTX0);
        HSD_PerfCountMtxLoad();

        if (flags & SETUP_NORMAL) {
            pobj_compute_nrm_mtx(pmtx, n0);
            if (jobj->flags & 0x80) {
                GXLoadNrmMtxImm(n0, GX_PNMTX0);
                HSD_PerfCountMtxLoad();
            }
            if (flags & SETUP_NORMAL_PROJECTION) {
                GXLoadTexMtxImm(n0, GX_TEXMTX0, GX_MTX3x4);
                HSD_PerfCountMtxLoad();
            }
        }
    }
#ifdef MUST_MATCH
    if (flags | SETUP_JOINT1)
#endif
    {
        ///@todo Unused stack
        u8 _[4];
        HSD_JObjSetupMatrix(pobj->u.jobj);
        PSMTXConcat(vmtx, pobj->u.jobj->mtx, m);
        GXLoadPosMtxImm(m, GX_PNMTX1);
        HSD_PerfCountMtxLoad();

        if (flags & SETUP_NORMAL) {
            pobj_compute_nrm_mtx(m, n1);
            if (jobj->flags & 0x80) {
                GXLoadNrmMtxImm(n1, GX_PNMTX1);
                HSD_PerfCountMtxLoad();
            }
            if (flags & SETUP_NORMAL_PROJECTION) {
                GXLoadTexMtxImm(n1, GX_TEXMTX1, GX_MTX3x4);
                HSD_PerfCountMtxLoad();
            }
        }
    }
}

/* PORT (L-simperf): draw-walk savings, all render-only (they feed GX matrix loads / native draw packets, never the simulation)
 * and bit-exact (same MTXConcat on the same inputs).  MELEE_DRAWOPT=<mask> (test builds; default 2|4|16, see pobj_drawopt) for on-console A/B:
 *   1 = joint skinning products memoised per draw: an envelope joint's jobj->mtx x envelopemtx is the same for every PObj of the model
 *       that it skins (a fighter's ~80 joints feed ~3000 products a picture); the memo entry is used only when the joint's matrix bits
 *       and its envelopemtx pointer equal what the product was made from, within one picture (HSD_StartRender bumps the epoch);
 *   2 = HSD_PerfCountEnvelopeBlending is not called from the envelope paths (the env_blend statistics are never read);
 *   4 = displayfunc.c prefetches a DObj's material, texture, cache and shape lines together before drawing it (hints only);
 *   8 = a skinned PObj drawn again in the same picture (Fountain of Dreams draws every fighter twice: reflection and main pass)
 *       reuses its blended world matrices when every joint they were made from is clean and has the same matrix bits as then
 *       (a per-picture snapshot of the joints; the old reuse test, one global joint-rebuild counter, never held between the passes). */
#include <stdint.h>
enum { DRAWOPT_JPROD = 1, DRAWOPT_NOPERF = 2, DRAWOPT_PF = 4, DRAWOPT_ENVSNAP = 8, DRAWOPT_NRM = 16, DRAWOPT_ALL = 31 };
static unsigned s_drawopt = 0;
static inline unsigned pobj_drawopt(void)
{
    if (__builtin_expect(s_drawopt == 0, 0)) {
        /* default: the measured wins only (seeded FoD 4P + items A/B, round-simperf rsp5): no perf counters, DObj prefetch,
         * branch-free normal test. The joint-product memo (1) and the redraw snapshot (8) measured no gain on the console
         * (the memo's table misses cost what the products saved; FoD's two fighter passes never share joint matrices). */
        unsigned m = DRAWOPT_NOPERF | DRAWOPT_PF | DRAWOPT_NRM;
#ifndef MELEE_VITA_RELEASE
        const char* e = getenv("MELEE_DRAWOPT");
        if (e != NULL && e[0] != '\0') {
            m = (unsigned) strtoul(e, NULL, 0) & DRAWOPT_ALL;
        }
#endif
        s_drawopt = m | 0x80000000u;
    }
    return s_drawopt;
}
#define JPROD_BITS 9
typedef struct JProdEnt {
    HSD_JObj* j;
    MtxPtr env;
    u32 epoch;
    u32 pad;
    float src[12];
    float prod[12];
} JProdEnt;
static JProdEnt s_jprod[1u << JPROD_BITS];
static u32 s_jprod_epoch = 1;
u32 hsd_pobj_jprod_stats[3]; /* lookups, hits, (unused) */
void hsd_pobj_draw_epoch(void)
{
    if (++s_jprod_epoch == 0u) {
        s_jprod_epoch = 1u;
    }
}
/* tmp receives the product when it is computed; the returned matrix is either tmp or the memo's copy (never written by the caller). */
static inline MtxPtr pobj_joint_product(HSD_JObj* jp, MtxPtr tmp)
{
    if (pobj_drawopt() & DRAWOPT_JPROD) {
        JProdEnt* e = &s_jprod[((u32) (uintptr_t) jp * 2654435761u) >> (32 - JPROD_BITS)];
        hsd_pobj_jprod_stats[0]++;
        if (e->j == jp && e->epoch == s_jprod_epoch && e->env == jp->envelopemtx &&
            hsd_words_eq(e->src, &jp->mtx[0][0], 12))
        {
            hsd_pobj_jprod_stats[1]++;
            return (MtxPtr) e->prod;
        }
        MTXConcat(jp->mtx, jp->envelopemtx, tmp);
        e->j = jp;
        e->env = jp->envelopemtx;
        e->epoch = s_jprod_epoch;
        memcpy(e->src, &jp->mtx[0][0], sizeof(e->src));
        memcpy(e->prod, &tmp[0][0], sizeof(e->prod));
        return tmp;
    }
    MTXConcat(jp->mtx, jp->envelopemtx, tmp);
    return tmp;
}
#ifndef TARGET_VITA
/* Host proof (MELEE_HOST_ENVHASH=1): FNV-1a over every envelope matrix the draw walk produces, printed at exit, so
 * MELEE_DRAWOPT=0 and the default can be compared bit for bit on the same run script. */
#include <stdio.h>
static int s_envhash_on = -1;
static unsigned long long s_envhash = 1469598103934665603ull, s_envhash_n;
static void envhash_exit(void)
{
    fprintf(stderr, "[envhash] %llu matrices, hash %016llx\n", s_envhash_n, s_envhash);
}
static inline void pobj_envhash(const void* p, size_t n)
{
    if (s_envhash_on < 0) {
        s_envhash_on = getenv("MELEE_HOST_ENVHASH") != NULL;
        if (s_envhash_on) atexit(envhash_exit);
    }
    if (s_envhash_on) {
        const unsigned char* b = (const unsigned char*) p;
        size_t i;
        for (i = 0; i < n; i++) { s_envhash ^= b[i]; s_envhash *= 1099511628211ull; }
        s_envhash_n++;
    }
}
#else
#define pobj_envhash(p, n) ((void) 0)
#endif
typedef struct EnvSnap {
    HSD_JObj* j;
    float m[12];
} EnvSnap;
#define ENVSNAP_CAP 4096u
static EnvSnap s_envsnap[ENVSNAP_CAP];
static u32 s_envsnap_used, s_envsnap_epoch;
u32 hsd_pobj_envsnap_stats[3]; /* tries, hits, fills */
static inline int envsnap_valid(u32 epoch, u32 off, u32 n)
{
    u32 i;
    if (epoch != s_jprod_epoch || s_envsnap_epoch != s_jprod_epoch || off + n > s_envsnap_used) {
        return 0;
    }
    for (i = 0; i < n; i++) {
        const EnvSnap* e = &s_envsnap[off + i];
        if (HSD_JObjMtxIsDirty(e->j) || !hsd_words_eq(e->m, &e->j->mtx[0][0], 12)) {
            return 0;
        }
    }
    return 1;
}
/* (fill side: called for every joint the blend reads, after its HSD_JObjSetupMatrix; *ok goes 0 when the arena is full) */
static inline void envsnap_add(HSD_JObj* jp, int* ok)
{
    if (*ok) {
        if (s_envsnap_used < ENVSNAP_CAP) {
            EnvSnap* e = &s_envsnap[s_envsnap_used++];
            e->j = jp;
            memcpy(e->m, &jp->mtx[0][0], sizeof(e->m));
        } else {
            *ok = 0;
        }
    }
}

unsigned hsd_drawopt(void)
{
    return pobj_drawopt();
}
static inline void pobj_perf_env(s32 n)
{
    if (!(pobj_drawopt() & DRAWOPT_NOPERF)) {
        HSD_PerfCountEnvelopeBlending(n);
    }
}

static void SetupEnvelopeModelMtx(HSD_PObj* pobj, Mtx vmtx, Mtx pmtx,
                                  u32 rendermode)
{
    HSD_JObj* jobj;
    HSD_SList* list;
    int MtxIdx = 0;
    MtxPtr right;
    Mtx mtx;
    PObjSetupFlag flags = SETUP_NONE;
#ifdef MELEE_SKIN_WORKER
    int skin_verify = 0;
#endif

    jobj = HSD_JObjGetCurrent();
    HSD_PObjClearMtxMark(NULL, HSD_MTX_ENVELOPE);
    flags = GetSetupFlags(jobj, rendermode);
#ifdef MELEE_SKIN_GPU
    /* Skinning on the GPU (skin_gpu.h): the bone matrices and a slot table go to the renderer instead of the blended matrices.  The draw that
     * follows is closed by melee_skin_gpu_end() in HSD_PObjDisp.  Normal projection (reflection / highlight texgens) stays on the original path. */
    if (melee_skin_gpu_enabled()) {
        if (flags & SETUP_NORMAL_PROJECTION) {
            melee_skin_gpu_note_projection();
        } else if (melee_skin_gpu_setup(pobj, jobj, vmtx, rendermode)) {
            return;
        }
    }
#endif
#ifdef MELEE_SKIN_WORKER
    /* Blended ahead of time on the skin worker (docs/SKIN_WORKER.md).  Anything not queued, or whose joints changed since
     * the snapshot, falls through to the original path below.  Mode 2 (verify) falls through too and compares. */
    if (melee_skin_active) {
        MeleeSkinHit hit;
        if (melee_skin_lookup(pobj, jobj, vmtx, &hit)) {
            if (melee_skin_verify_pending()) {
                skin_verify = 1;
            } else {
                for (MtxIdx = 0; MtxIdx < hit.count; MtxIdx++) {
                    Mtx pos_tmp, nrm_tmp;
                    MtxPtr pos_p, nrm_p;
                    s32 mtx_no = HSD_Index2PosNrmMtx(MtxIdx);

                    HSD_PerfCountEnvelopeBlending(hit.perf[MtxIdx]);
                    if (hit.pos != NULL) {
                        pos_p = (MtxPtr) hit.pos[MtxIdx];
                    } else {
                        MTXConcat(vmtx, (MtxPtr) hit.world[MtxIdx], pos_tmp);
                        pos_p = pos_tmp;
                    }
                    GXLoadPosMtxImm(pos_p, mtx_no);
                    HSD_PerfCountMtxLoad();

                    if (flags & SETUP_NORMAL) {
                        if (hit.nrm != NULL) {
                            nrm_p = (MtxPtr) hit.nrm[MtxIdx];
                        } else {
                            HSD_MtxInverseTranspose(pos_p, nrm_tmp);
                            nrm_p = nrm_tmp;
                        }
                        if (jobj->flags & JOBJ_LIGHTING) {
                            GXLoadNrmMtxImm(nrm_p, mtx_no);
                            HSD_PerfCountMtxLoad();
                        }
                        if (flags & SETUP_NORMAL_PROJECTION) {
                            GXLoadTexMtxImm(nrm_p, HSD_Index2TexMtx(MtxIdx), GX_MTX3x4);
                            HSD_PerfCountMtxLoad();
                        }
                    }
                }
                return;
            }
        }
    }
#endif
    right = _HSD_mkEnvelopeModelNodeMtx(jobj, mtx);

    for (MtxIdx = 0, list = pobj->u.envelope_list; MtxIdx < 10 && list;
         MtxIdx++, list = list->next)
    {
        Mtx mtx, tmp;
        MtxPtr mtxp;
        HSD_Envelope* envelope = list->data;
        s32 mtx_no = HSD_Index2PosNrmMtx(MtxIdx);
        int perf = 0;

        HSD_ASSERT(1872, envelope);
        if (envelope->weight >= (1.0f - FLT_EPSILON)) {
            HSD_JObjSetupMatrix(envelope->jobj);
            if (right) {
                MtxPtr pr = pobj_joint_product(envelope->jobj, mtx);
                if (pr != mtx) {
                    memcpy(mtx, pr, sizeof(Mtx));
                }
                mtxp = mtx;
            } else {
                mtxp = envelope->jobj->mtx;
            }
        } else {
            mtx[0][0] = mtx[0][1] = mtx[0][2] = mtx[0][3] = mtx[1][0] =
                mtx[1][1] = mtx[1][2] = mtx[1][3] = mtx[2][0] = mtx[2][1] =
                    mtx[2][2] = mtx[2][3] = 0.0f;
            while (envelope) {
                HSD_JObj* jp;

                HSD_ASSERT(1892, envelope->jobj);
                jp = envelope->jobj;
                HSD_JObjSetupMatrix(jp);
                HSD_ASSERT(1895, jp->mtx);
                HSD_ASSERT(1896, jp->envelopemtx);

                HSD_MtxScaledAdd(pobj_joint_product(jp, tmp), mtx, mtx, envelope->weight);
                perf++;
                envelope = envelope->next;
            }
            mtxp = mtx;
        }
        pobj_perf_env(perf);
        if (right) {
            MTXConcat(mtxp, right, mtx);
        }
        MTXConcat(vmtx, mtxp, tmp);
        pobj_envhash(tmp, sizeof(Mtx));
        GXLoadPosMtxImm(tmp, mtx_no);
        HSD_PerfCountMtxLoad();

        if (flags & SETUP_NORMAL) {
            HSD_MtxInverseTranspose(tmp, mtx);
            if (jobj->flags & JOBJ_LIGHTING) {
                GXLoadNrmMtxImm(mtx, mtx_no);
                HSD_PerfCountMtxLoad();
            }
            if (flags & SETUP_NORMAL_PROJECTION) {
                GXLoadTexMtxImm(mtx, HSD_Index2TexMtx(MtxIdx), GX_MTX3x4);
                HSD_PerfCountMtxLoad();
            }
        }
#ifdef MELEE_SKIN_WORKER
        if (skin_verify) {
            melee_skin_verify(MtxIdx, tmp, (flags & SETUP_NORMAL) ? mtx : NULL);
        }
#endif
    }
}

static void PObjSetupMtx(HSD_PObj* pobj, Mtx vmtx, Mtx pmtx, u32 rendermode)
{
    switch (pobj_type(pobj)) {
    case POBJ_SKIN:
#ifdef MELEE_SKIN_GPU
        melee_skin_gpu_reset_mode();
#endif
        if (!pobj->u.jobj) {
            SetupRigidModelMtx(pobj, vmtx, pmtx, rendermode);
        } else {
            SetupSharedVtxModelMtx(pobj, vmtx, pmtx, rendermode);
        }
        break;
    case POBJ_SHAPEANIM:
#ifdef MELEE_SKIN_GPU
        melee_skin_gpu_reset_mode();
#endif
        SetupRigidModelMtx(pobj, vmtx, pmtx, rendermode);
        break;
    case POBJ_ENVELOPE:
        SetupEnvelopeModelMtx(pobj, vmtx, pmtx, rendermode);
        break;
    }
}

static void PObjDispSimplePrimitive(HSD_PObj* pobj, u32 rendermode)
{
    setupArrayDesc(pobj->verts);
    setupVtxDesc(pobj);

    GXCallDisplayList(pobj->display, pobj->n_display << 5);
}

static void PObjDispShapeAnim(HSD_PObj* pobj, u32 rendermode)
{
    setupShapeAnimArrayDesc(pobj->verts);
    setupShapeAnimVtxDesc(pobj);

    HSD_ASSERT(0x7B1, pobj->u.shape_set);
    drawShapeAnim(pobj);
}

static uint32_t hsdn_gx_comp_size(u8 comp_type)
{
    switch (comp_type) {
    case GX_U8:
    case GX_S8:
        return 1u;
    case GX_U16:
    case GX_S16:
        return 2u;
    case GX_F32:
        return 4u;
    default:
        return 4u;
    }
}

static uint32_t hsdn_gx_clr_size(u8 comp_type)
{
    switch (comp_type) {
    case GX_RGB565:
    case GX_RGBA4:
        return 2u;
    case GX_RGB8:
    case GX_RGBA6:
        return 3u;
    case GX_RGBX8:
    case GX_RGBA8:
    default:
        return 4u;
    }
}

static uint32_t hsdn_direct_attr_bytes(const HSD_VtxDescList* d)
{
    switch (d->attr) {
    case GX_VA_PNMTXIDX:
    case GX_VA_TEX0MTXIDX:
    case GX_VA_TEX1MTXIDX:
    case GX_VA_TEX2MTXIDX:
    case GX_VA_TEX3MTXIDX:
    case GX_VA_TEX4MTXIDX:
    case GX_VA_TEX5MTXIDX:
    case GX_VA_TEX6MTXIDX:
    case GX_VA_TEX7MTXIDX:
        return 1u;
    case GX_VA_POS:
        return (d->comp_cnt == GX_POS_XY ? 2u : 3u) * hsdn_gx_comp_size((u8) d->comp_type);
    case GX_VA_NRM:
        return (d->comp_cnt == GX_NRM_XYZ ? 3u : 9u) * hsdn_gx_comp_size((u8) d->comp_type);
    case GX_VA_NBT:
        return 9u * hsdn_gx_comp_size((u8) d->comp_type);
    case GX_VA_CLR0:
    case GX_VA_CLR1:
        return hsdn_gx_clr_size((u8) d->comp_type);
    case GX_VA_TEX0:
    case GX_VA_TEX1:
    case GX_VA_TEX2:
    case GX_VA_TEX3:
    case GX_VA_TEX4:
    case GX_VA_TEX5:
    case GX_VA_TEX6:
    case GX_VA_TEX7:
        return (d->comp_cnt == GX_TEX_S ? 1u : 2u) * hsdn_gx_comp_size((u8) d->comp_type);
    default:
        return 0u;
    }
}

typedef struct HsdPobjCacheEx {
    HsdPobjCache base;
#ifdef MELEE_DPREP
    HsdDPrepRef dp; /* (next to base: the draw reads both) */
#endif
    u32 env_mtx_gen;
    u8 env_count;
    u8 env_has_right;
    float env_right[12];
    float env_world[HSDN_MAX_PAL_MTX][12];
    u32 env_epoch;     /* L-simperf: picture whose joint snapshot (s_envsnap[env_snap_off ..]) env_world was made from; 0 = none */
    u32 env_snap_off;
    u32 env_snap_n;
    HSD_PObj* owner;
    struct HsdPobjCacheEx* prev;
    struct HsdPobjCacheEx* next;
} HsdPobjCacheEx;

static HsdPobjCacheEx* s_hsdn_pobj_list = NULL;
static uint32_t s_hsdn_pobj_live_count = 0;

static void hsdn_pobj_list_add(HsdPobjCacheEx* ex, HSD_PObj* owner)
{
    ex->owner = owner;
    ex->prev = NULL;
    ex->next = s_hsdn_pobj_list;
    if (s_hsdn_pobj_list != NULL) {
        s_hsdn_pobj_list->prev = ex;
    }
    s_hsdn_pobj_list = ex;
    s_hsdn_pobj_live_count++;
}

static void hsdn_pobj_list_remove(HsdPobjCacheEx* ex)
{
    if (ex->prev != NULL) {
        ex->prev->next = ex->next;
    } else if (s_hsdn_pobj_list == ex) {
        s_hsdn_pobj_list = ex->next;
    }
    if (ex->next != NULL) {
        ex->next->prev = ex->prev;
    }
    ex->prev = NULL;
    ex->next = NULL;
    ex->owner = NULL;
    if (s_hsdn_pobj_live_count > 0) {
        s_hsdn_pobj_live_count--;
    }
}

static int hsdn_pobj_release_entry(HsdPobjCacheEx* ex, int clear_owner,
                                   uint32_t* out_freed_handles)
{
    HsdPobjCache* pc = &ex->base;
    if (clear_owner && ex->owner != NULL) {
        ex->owner->native_cache = NULL;
    }
    ex->owner = NULL;
    if (pc->buf_handle != 0) {
        if (hsd_native_p2_active()) {
            uint32_t tok = 0;
            HsdNativeBufFreePkt* pkt =
                (HsdNativeBufFreePkt*) __PortGXHsdnAlloc(sizeof(HsdNativeBufFreePkt), &tok);
            if (pkt != NULL) {
                pkt->hdr.tag = HSDN_BUF_FREE;
                pkt->hdr.flags = 0;
                pkt->hdr.bytes = (uint16_t) sizeof(HsdNativeBufFreePkt);
                pkt->buf_handle = pc->buf_handle;
                __PortGXHsdnEmit(tok);
                if (__PortGXHsdnFreeBufHandle != NULL) {
                    __PortGXHsdnFreeBufHandle(pc->buf_handle);
                }
                pc->buf_handle = 0;
                pc->valid = 0;
                if (out_freed_handles != NULL) {
                    (*out_freed_handles)++;
                }
            } else {
                return 1;
            }
        } else {
            return 1;
        }
    }
    return 0;
}

uint32_t HSD_PObjNativeGetLiveCount(void)
{
    return s_hsdn_pobj_live_count;
}

void HSD_PObjNativeInvalidateAll(void)
{
    HsdPobjCacheEx* cur = s_hsdn_pobj_list;
    while (cur != NULL) {
        cur->base.valid = 0;
        cur = cur->next;
    }
}

uint32_t HSD_PObjNativeResetAll(int clear_owner, uint32_t* out_freed_handles)
{
    HsdPobjCacheEx* cur = s_hsdn_pobj_list;
    uint32_t freed_blocks = 0;
    uint32_t freed_handles = 0;
#ifdef MELEE_DPREP
    hsd_dprep_forget();
#endif
    while (cur != NULL) {
        HsdPobjCacheEx* next = cur->next;
        if (!hsdn_pobj_release_entry(cur, clear_owner, &freed_handles)) {
            hsdn_pobj_list_remove(cur);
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

static int hsdn_env_cache_enabled(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char* e = getenv("MELEE_HSDN_ENV_CACHE");
        cached = (e != NULL && e[0] == '0') ? 0 : 1;
    }
    return cached;
}

static void hsdn_pobj_release_cache(HSD_PObj* pobj)
{
    HsdPobjCacheEx* ex = (HsdPobjCacheEx*) pobj->native_cache;
    if (!ex) return;
#ifdef MELEE_DPREP
    hsd_dprep_release(&ex->dp, pobj);
#endif
    pobj->native_cache = NULL;
    if (!hsdn_pobj_release_entry(ex, 0, NULL)) {
        hsdn_pobj_list_remove(ex);
        free(ex);
    }
}

static HsdPobjCache* hsdn_pobj_ensure_buf(HSD_PObj* pobj)
{
    HsdPobjCache* pc;
    HSD_VtxDescList* desc;
    HsdNativeAttrDesc attrs[HSDN_MAX_POBJ_ATTRS];
    uint32_t n_attrs = 0;
    uint32_t stream_bytes = 0;
    uint16_t vcd_mtx_mask = 0;
    uint8_t has_nbt = 0, has_nrm = 0;
    uint32_t dl_bytes;
    const uint8_t* dl;
    uint32_t pos = 0;
    int any_draw = 0;

    if (!pobj || !pobj->verts || !pobj->display || pobj->n_display == 0) return NULL;
    if (pobj_type(pobj) == POBJ_SHAPEANIM) return NULL;

    pc = pobj->native_cache;
    if (pc != NULL && pc->uncacheable) return NULL;

    dl_bytes = (uint32_t) pobj->n_display << 5;
    if (pc != NULL && pc->valid) {
        if (pc->verts_ptr == pobj->verts && pc->dl_ptr == pobj->display && pc->dl_bytes == dl_bytes) {
            return pc;
        }
        {
            extern void gxglue_wait_fe_idle(void) __attribute__((weak));
            hsdn_pobj_release_cache(pobj);
            if (gxglue_wait_fe_idle != NULL) gxglue_wait_fe_idle();
        }
        pc = NULL;
    }

    if (pc == NULL) {
        HsdPobjCacheEx* ex = (HsdPobjCacheEx*) calloc(1, sizeof(HsdPobjCacheEx));
        if (!ex) return NULL;
        hsdn_pobj_list_add(ex, pobj);
        pc = &ex->base;
        pobj->native_cache = pc;
    }

    for (desc = pobj->verts; desc->attr != GX_VA_NULL; desc++) {
        HsdNativeAttrDesc* a;
        uint32_t abytes = 0;
        if (n_attrs >= HSDN_MAX_POBJ_ATTRS) {
            pc->uncacheable = 1;
            return NULL;
        }
        a = &attrs[n_attrs++];
        a->attr = (uint8_t) desc->attr;
        a->attr_type = (uint8_t) desc->attr_type;
        a->comp_cnt = (uint8_t) desc->comp_cnt;
        a->comp_type = (uint8_t) desc->comp_type;
        a->frac = (uint8_t) desc->frac;
        a->stride = (uint8_t) desc->stride;
        a->is_le = 0;
        a->pad = 0;
        if (desc->attr_type != GX_DIRECT && desc->attr_type != GX_INDEX8 &&
            desc->attr_type != GX_INDEX16)
        {
            continue;
        }
        if (desc->attr == GX_VA_NBT && desc->comp_cnt == GX_NRM_NBT3) {
            pc->uncacheable = 1;
            return NULL;
        }
        if (desc->attr_type == GX_DIRECT) {
            uint32_t sz = hsdn_direct_attr_bytes(desc);
            if (sz == 0) { pc->uncacheable = 1; return NULL; }
            stream_bytes += sz;
            a->data_ptr = 0;
            a->array_bytes = 0;
        } else if (desc->attr_type == GX_INDEX8) {
            void* vp = DP(void, desc->vertex);
            stream_bytes += 1u;
            a->data_ptr = (uint64_t) (uintptr_t) vp;
            abytes = (uint32_t) pc_vtx_array_size(vp);
            a->array_bytes = abytes;
        } else {
            void* vp = DP(void, desc->vertex);
            stream_bytes += 2u;
            a->data_ptr = (uint64_t) (uintptr_t) vp;
            abytes = (uint32_t) pc_vtx_array_size(vp);
            a->array_bytes = abytes;
        }
        if (desc->attr >= GX_VA_PNMTXIDX && desc->attr <= GX_VA_TEX7MTXIDX) {
            vcd_mtx_mask |= (uint16_t) (1u << (desc->attr - GX_VA_PNMTXIDX));
        }
        if (desc->attr == GX_VA_NBT) {
            has_nbt = 1;
            has_nrm = 1;
        } else if (desc->attr == GX_VA_NRM) {
            has_nrm = 1;
        }
    }

    if (stream_bytes == 0 || n_attrs == 0) {
        pc->uncacheable = 1;
        return NULL;
    }

    /* Pre-validate display list: only triangle-producing VTXFMT0 draws are cached;
     * lines / points (e.g. FoD stars) and custom commands stay on raw GX cleanly. */
    dl = pobj->display;
    while (pos < dl_bytes) {
        uint8_t op = dl[pos++];
        uint32_t cnt;
        if (op == 0x00) continue;
        if ((op & 7u) != 0 || (op != 0x80u && op != 0x90u && op != 0x98u && op != 0xA0u)) {
            pc->uncacheable = 1;
            return NULL;
        }
        if (dl_bytes - pos < 2u) { pc->uncacheable = 1; return NULL; }
        cnt = ((uint32_t) dl[pos] << 8) | dl[pos + 1];
        pos += 2u;
        if (dl_bytes - pos < cnt * stream_bytes) { pc->uncacheable = 1; return NULL; }
        pos += cnt * stream_bytes;
        any_draw = 1;
    }
    if (!any_draw) {
        pc->uncacheable = 1;
        return NULL;
    }

    pc->buf_handle = __PortGXHsdnAllocBufHandle();
    {
        uint32_t total_bytes = (uint32_t) sizeof(HsdNativeBufUploadPkt) +
                               n_attrs * (uint32_t) sizeof(HsdNativeAttrDesc);
        uint32_t tok = 0;
        HsdNativeBufUploadPkt* pkt = (HsdNativeBufUploadPkt*) __PortGXHsdnAlloc(total_bytes, &tok);
        if (!pkt) {
            __PortGXHsdnFreeBufHandle(pc->buf_handle);
            pc->buf_handle = 0;
            pc->uncacheable = 1;
            return NULL;
        }
        pkt->hdr.tag = HSDN_BUF_UPLOAD;
        pkt->hdr.flags = 0;
        pkt->hdr.bytes = (uint16_t) total_bytes;
        pkt->buf_handle = pc->buf_handle;
        pkt->dl_ptr = (uint64_t) (uintptr_t) dl;
        pkt->dl_bytes = dl_bytes;
        pkt->vcd_mtx_mask = vcd_mtx_mask;
        pkt->n_attrs = (uint8_t) n_attrs;
        pkt->max_mtx_row = 0;
        pkt->has_nbt = has_nbt;
        pkt->has_nrm = has_nrm;
        pkt->pad[0] = pkt->pad[1] = 0;
        memcpy(pkt + 1, attrs, (size_t) n_attrs * sizeof(HsdNativeAttrDesc));
        __PortGXHsdnEmit(tok);
    }

    pc->verts_ptr = pobj->verts;
    pc->dl_ptr = pobj->display;
    pc->dl_bytes = dl_bytes;
    pc->flags = pobj->flags;
    pc->has_nbt = has_nbt;
    pc->has_nrm = has_nrm;
    pc->valid = 1;
    return pc;
}

int hsd_PObjListHasCacheable(HSD_PObj* pobj)
{
    HSD_PObj* p;
    for (p = pobj; p != NULL; p = p->next) {
        HsdPobjCache* pc = (HsdPobjCache*) p->native_cache;
        if (pc != NULL) {
            if (pc->valid) return 1;
            if (pc->uncacheable) continue;
        }
        if (!p->verts || !p->display || p->n_display == 0) continue;
        if (pobj_type(p) == POBJ_SHAPEANIM) continue;
        {
            HSD_VtxDescList* desc;
            int nbt3 = 0;
            for (desc = p->verts; desc->attr != GX_VA_NULL; desc++) {
                if (desc->attr == GX_VA_NBT && desc->comp_cnt == GX_NRM_NBT3 &&
                    (desc->attr_type == GX_DIRECT || desc->attr_type == GX_INDEX8 ||
                     desc->attr_type == GX_INDEX16))
                {
                    nbt3 = 1;
                    break;
                }
            }
            if (!nbt3) return 1;
        }
    }
    return 0;
}

static HsdNativeDrawPobjPkt* hsdn_build_envelope_pal(
    HSD_PObj* pobj, HsdPobjCache* pc, Mtx vmtx, u32 rendermode,
    uint8_t has_nrm_tex, uint8_t* out_pal_cnt, uint8_t* out_has_nrm,
    uint32_t* out_tok, uint32_t* out_total_bytes)
{
    HSD_JObj* jobj = HSD_JObjGetCurrent();
    HSD_SList* list;
    int MtxIdx = 0;
    MtxPtr right;
    Mtx mtx;
    int need_nrm = (!(rendermode & 0x4000000) && ((jobj->flags & JOBJ_LIGHTING) || has_nrm_tex));
    int count = 0;
    HsdPobjCacheEx* ex = (HsdPobjCacheEx*) pc;
    HsdNativeDrawPobjPkt* pkt;
    float* out_pos_nrm;
    uint32_t total_bytes;

    HSD_PObjClearMtxMark(NULL, HSD_MTX_ENVELOPE);
#ifdef MELEE_SKIN_WORKER
    if (melee_skin_active) {
        MeleeSkinHit hit;
        if (melee_skin_lookup(pobj, jobj, vmtx, &hit)) {
            if (melee_skin_verify_pending()) {
                return NULL; /* fall back to standard setup_mtx for skin_verify */
            }
            count = hit.count > (int) HSDN_MAX_PAL_MTX ? (int) HSDN_MAX_PAL_MTX : hit.count;
            if (count <= 0) {
                return NULL;
            }
            total_bytes = (uint32_t) sizeof(HsdNativeDrawPobjPkt) +
                          (uint32_t) count * (12u + (need_nrm ? 9u : 0u)) * (uint32_t) sizeof(float);
            pkt = (HsdNativeDrawPobjPkt*) __PortGXHsdnAlloc(total_bytes, out_tok);
            if (pkt == NULL) {
                return NULL;
            }
            out_pos_nrm = (float*) (pkt + 1);
            for (MtxIdx = 0; MtxIdx < count; MtxIdx++) {
                HSD_PerfCountEnvelopeBlending(hit.perf[MtxIdx]);
                if (hit.pos != NULL) {
                    memcpy(out_pos_nrm + MtxIdx * 12, hit.pos[MtxIdx], 12 * sizeof(float));
                } else {
                    MTXConcat(vmtx, (MtxPtr) hit.world[MtxIdx], (MtxPtr) (out_pos_nrm + MtxIdx * 12));
                }
            }
            if (need_nrm) {
                float* nrm_base = out_pos_nrm + count * 12;
                for (MtxIdx = 0; MtxIdx < count; MtxIdx++) {
                    Mtx nrm_tmp;
                    MtxPtr nrm_p;
                    if (hit.nrm != NULL) {
                        nrm_p = (MtxPtr) hit.nrm[MtxIdx];
                    } else {
                        HSD_MtxInverseTranspose((MtxPtr) (out_pos_nrm + MtxIdx * 12), nrm_tmp);
                        nrm_p = nrm_tmp;
                    }
                    nrm_base[MtxIdx * 9 + 0] = nrm_p[0][0]; nrm_base[MtxIdx * 9 + 1] = nrm_p[0][1]; nrm_base[MtxIdx * 9 + 2] = nrm_p[0][2];
                    nrm_base[MtxIdx * 9 + 3] = nrm_p[1][0]; nrm_base[MtxIdx * 9 + 4] = nrm_p[1][1]; nrm_base[MtxIdx * 9 + 5] = nrm_p[1][2];
                    nrm_base[MtxIdx * 9 + 6] = nrm_p[2][0]; nrm_base[MtxIdx * 9 + 7] = nrm_p[2][1]; nrm_base[MtxIdx * 9 + 8] = nrm_p[2][2];
                }
            }
            *out_pal_cnt = (uint8_t) count;
            *out_has_nrm = (uint8_t) (need_nrm ? 1 : 0);
            *out_total_bytes = total_bytes;
            return pkt;
        }
    }
#endif

    for (list = pobj->u.envelope_list; count < (int) HSDN_MAX_PAL_MTX && list; count++, list = list->next) {
    }
    if (count == 0) {
        return NULL;
    }
    right = _HSD_mkEnvelopeModelNodeMtx(jobj, mtx);
    total_bytes = (uint32_t) sizeof(HsdNativeDrawPobjPkt) +
                  (uint32_t) count * (12u + (need_nrm ? 9u : 0u)) * (uint32_t) sizeof(float);
    pkt = (HsdNativeDrawPobjPkt*) __PortGXHsdnAlloc(total_bytes, out_tok);
    if (pkt == NULL) {
        return NULL;
    }
    out_pos_nrm = (float*) (pkt + 1);
    if (ex != NULL && (pobj_drawopt() & DRAWOPT_ENVSNAP) && ex->env_epoch != 0 &&
        ex->env_count == (u8) count &&
        ex->env_has_right == (u8) (right != NULL ? 1 : 0) &&
        (right == NULL || hsd_words_eq(ex->env_right, right, 12)))
    {
        hsd_pobj_envsnap_stats[0]++;
        if (envsnap_valid(ex->env_epoch, ex->env_snap_off, ex->env_snap_n)) {
            /* (L-simperf: the same outputs as the reuse below, from the same env_world) */
            float* nrm_base = out_pos_nrm + count * 12;
            hsd_pobj_envsnap_stats[1]++;
            for (MtxIdx = 0; MtxIdx < count; MtxIdx++) {
                MtxPtr dst_mtx = (MtxPtr) (out_pos_nrm + MtxIdx * 12);
                MTXConcat(vmtx, (MtxPtr) ex->env_world[MtxIdx], dst_mtx);
                pobj_envhash(dst_mtx, sizeof(Mtx));
                if (need_nrm) {
                    pobj_compute_nrm_3x3(dst_mtx, nrm_base + MtxIdx * 9);
                    pobj_envhash(nrm_base + MtxIdx * 9, 9 * sizeof(float));
                }
            }
            *out_pal_cnt = (uint8_t) count;
            *out_has_nrm = (uint8_t) (need_nrm ? 1 : 0);
            *out_total_bytes = total_bytes;
            return pkt;
        }
    }
    if (ex != NULL && hsdn_env_cache_enabled() && ex->env_mtx_gen != 0 &&
        ex->env_mtx_gen == g_hsdn_jobj_mtx_gen &&
        ex->env_count == (u8) count &&
        ex->env_has_right == (u8) (right != NULL ? 1 : 0) &&
        (right == NULL || hsd_words_eq(ex->env_right, right, 12)))
    {
        int clean = 1;
        for (MtxIdx = 0, list = pobj->u.envelope_list; MtxIdx < count && list;
             MtxIdx++, list = list->next)
        {
            HSD_Envelope* envelope = list->data;
            HSD_ASSERT(1872, envelope);
            if (envelope->weight >= (1.0f - FLT_EPSILON)) {
                if (envelope->jobj == NULL ||
                    (envelope->jobj->flags & (JOBJ_MTX_DIRTY | JOBJ_USER_DEF_MTX)))
                {
                    clean = 0;
                    break;
                }
            } else {
                while (envelope) {
                    if (envelope->jobj == NULL ||
                        (envelope->jobj->flags & (JOBJ_MTX_DIRTY | JOBJ_USER_DEF_MTX)))
                    {
                        clean = 0;
                        break;
                    }
                    envelope = envelope->next;
                }
                if (!clean) {
                    break;
                }
            }
        }
        if (clean) {
            float* nrm_base = out_pos_nrm + count * 12;
            for (MtxIdx = 0; MtxIdx < count; MtxIdx++) {
                MtxPtr dst_mtx = (MtxPtr) (out_pos_nrm + MtxIdx * 12);
                MTXConcat(vmtx, (MtxPtr) ex->env_world[MtxIdx], dst_mtx);
                pobj_envhash(dst_mtx, sizeof(Mtx));
                if (need_nrm) {
                    pobj_compute_nrm_3x3(dst_mtx, nrm_base + MtxIdx * 9);
                    pobj_envhash(nrm_base + MtxIdx * 9, 9 * sizeof(float));
                }
            }
            *out_pal_cnt = (uint8_t) count;
            *out_has_nrm = (uint8_t) (need_nrm ? 1 : 0);
            *out_total_bytes = total_bytes;
            return pkt;
        }
    }
    {
        float* nrm_base = out_pos_nrm + count * 12;
        int snap_ok = ex != NULL && (pobj_drawopt() & DRAWOPT_ENVSNAP);
        u32 snap_off;
        if (snap_ok && s_envsnap_epoch != s_jprod_epoch) {
            s_envsnap_epoch = s_jprod_epoch;
            s_envsnap_used = 0;
        }
        snap_off = s_envsnap_used;
        for (MtxIdx = 0, list = pobj->u.envelope_list; MtxIdx < count && list; MtxIdx++, list = list->next) {
            Mtx emtx, tmp;
            MtxPtr mtxp;
            MtxPtr dst_mtx = (MtxPtr) (out_pos_nrm + MtxIdx * 12);
            HSD_Envelope* envelope = list->data;
            int perf = 0;

            HSD_ASSERT(1872, envelope);
            if (envelope->weight >= (1.0f - FLT_EPSILON)) {
                HSD_JObjSetupMatrix(envelope->jobj);
                envsnap_add(envelope->jobj, &snap_ok);
                if (right) {
                    MtxPtr pr = pobj_joint_product(envelope->jobj, emtx);
                    if (pr != emtx) {
                        memcpy(emtx, pr, sizeof(Mtx));
                    }
                    mtxp = emtx;
                } else {
                    mtxp = envelope->jobj->mtx;
                }
            } else {
                memset(emtx, 0, sizeof(emtx));
                while (envelope) {
                    HSD_JObj* jp = envelope->jobj;
                    HSD_ASSERT(1892, jp);
                    HSD_JObjSetupMatrix(jp);
                    envsnap_add(jp, &snap_ok);
                    HSD_ASSERT(1895, jp->mtx);
                    HSD_ASSERT(1896, jp->envelopemtx);
                    HSD_MtxScaledAdd(pobj_joint_product(jp, tmp), emtx, emtx, envelope->weight);
                    perf++;
                    envelope = envelope->next;
                }
                mtxp = emtx;
            }
            pobj_perf_env(perf);
            if (right) {
                MTXConcat(mtxp, right, emtx);
            }
            if (ex != NULL) {
                memcpy(ex->env_world[MtxIdx], mtxp, 12 * sizeof(float));
            }
            MTXConcat(vmtx, mtxp, dst_mtx);
            pobj_envhash(dst_mtx, sizeof(Mtx));
            if (need_nrm) {
                pobj_compute_nrm_3x3(dst_mtx, nrm_base + MtxIdx * 9);
                pobj_envhash(nrm_base + MtxIdx * 9, 9 * sizeof(float));
            }
        }
        if (ex != NULL) {
            if (snap_ok) {
                ex->env_epoch = s_jprod_epoch;
                ex->env_snap_off = snap_off;
                ex->env_snap_n = s_envsnap_used - snap_off;
                hsd_pobj_envsnap_stats[2]++;
            } else {
                ex->env_epoch = 0;
            }
        }
    }
    if (ex != NULL) {
        ex->env_mtx_gen = g_hsdn_jobj_mtx_gen;
        ex->env_count = (u8) count;
        ex->env_has_right = (u8) (right != NULL ? 1 : 0);
        if (right != NULL) {
            memcpy(ex->env_right, right, sizeof(ex->env_right));
        }
    }
    *out_pal_cnt = (uint8_t) count;
    *out_has_nrm = (uint8_t) (need_nrm ? 1 : 0);
    *out_total_bytes = total_bytes;
    return pkt;
}

#ifdef MELEE_DPREP
/* The palette of one skinned PObj for another core (draw_prep.c): what the last block of hsdn_build_envelope_pal writes, from the same calls on
 * the same operands in the same order, but READING the trees only.  Where the draw would first rebuild a joint (dirty), or where the result
 * could depend on something the game thread may still write (JOBJ_USER_DEF_MTX) or that jobj.c would not report for this model (a joint of
 * another tree), it refuses.  Runs on the worker: no globals but the scratch it is given. */
#define PREP_MEMO 64u
struct HsdDPrepScratch {
    PObjNrmEnt nrm[POBJ_NRM_CACHE_SIZE];
    struct {
        HSD_JObj* jobj;
        HSD_JObj* root;
    } memo[PREP_MEMO];       /* joint -> top of its tree, this picture */
    HSD_JObj* right_owner;   /* _HSD_mkEnvelopeModelNodeMtx(right_owner), this picture */
    int right_has;
    Mtx right;
};

struct HsdDPrepScratch* hsd_PObjPrepScratch(void)
{
    if (s_nrm_branchy < 0) {
        (void) nrm_branchy_read(); /* (read here, so that the worker only ever loads it) */
    }
    return (struct HsdDPrepScratch*) calloc(1, sizeof(struct HsdDPrepScratch));
}

void hsd_PObjPrepStart(struct HsdDPrepScratch* s)
{
    memset(s->memo, 0, sizeof(s->memo));
    s->right_owner = NULL;
}

/* The draw reads one matrix without rebuilding it: _HSD_mkEnvelopeModelNodeMtx takes the skeleton node above the owner as it is.  With a clean
 * owner under a dirty skeleton node the result depends on whether another part's draw has rebuilt that node before, so it must not be rebuilt
 * earlier than the draw does.  0 if `jobj` is the skeleton node of a clean joint.  (Marking a joint dirty marks everything below it, so in
 * practice there is none; joints that do not follow their parent could be.) */
static int prep_no_clean_owner(const HSD_JObj* jobj)
{
    const HSD_JObj* c;
    if (jobj->flags & JOBJ_INSTANCE) {
        return 1;
    }
    for (c = jobj->child; c != NULL; c = c->next) {
        if (c->flags & (JOBJ_SKELETON | JOBJ_SKELETON_ROOT)) {
            continue; /* its own skeleton node, and that of what is below it */
        }
        if (!HSD_JObjMtxIsDirty((HSD_JObj*) c) || !prep_no_clean_owner(c)) {
            return 0;
        }
    }
    return 1;
}

static int prep_clean_joint(HSD_JObj* jobj)
{
    const HSD_JObj* up;
    if (!HSD_JObjMtxIsDirty(jobj)) {
        return 0;
    }
    for (up = jobj; up != NULL && HSD_JObjMtxIsDirty((HSD_JObj*) up); up = up->parent) { /* (a rebuild rebuilds the dirty parents first) */
        if (!prep_no_clean_owner(up) || up->robj != NULL || (up->aobj != NULL && up->aobj->hsd_obj != NULL)) {
            return 0; /* (a constraint or a path reads joints elsewhere: leave the order alone) */
        }
    }
    HSD_JObjSetupMatrix(jobj);
    return 1;
}

int hsd_PObjPrepClean(HSD_PObj* pobj, HSD_JObj* owner)
{
    HSD_SList* list;
    int i, n;
    if (pobj_type(pobj) != POBJ_ENVELOPE) {
        return 0;
    }
    n = prep_clean_joint(owner);
    for (i = 0, list = pobj->u.envelope_list; i < (int) HSDN_MAX_PAL_MTX && list; i++, list = list->next) {
        HSD_Envelope* envelope = list->data;
        const int single = envelope != NULL && envelope->weight >= (1.0f - FLT_EPSILON);
        for (; envelope != NULL; envelope = envelope->next) {
            if (envelope->jobj != NULL) {
                n += prep_clean_joint(envelope->jobj);
            }
            if (single) {
                break;
            }
        }
    }
    return n;
}

static inline HSD_JObj* prep_root(struct HsdDPrepScratch* s, HSD_JObj* jobj)
{
    const unsigned k = (((u32) (uintptr_t) jobj >> 3) * 2654435761u) >> 26;
    HSD_JObj* top;
    if (s->memo[k].jobj == jobj) {
        return s->memo[k].root;
    }
    for (top = jobj; top->parent != NULL; top = top->parent) {
    }
    s->memo[k].jobj = jobj;
    s->memo[k].root = top;
    return top;
}

static inline int prep_joint(struct HsdDPrepScratch* s, HSD_JObj* jobj, HSD_JObj* root, int* why)
{
    u32 flags;
    if (jobj == NULL) {
        *why = 2;
        return 0;
    }
    flags = __atomic_load_n(&jobj->flags, __ATOMIC_RELAXED);
    if (flags & (JOBJ_MTX_DIRTY | JOBJ_USER_DEF_MTX)) {
        *why = (flags & JOBJ_USER_DEF_MTX) ? 2 : 1;
        return 0;
    }
    if (prep_root(s, jobj) != root) {
        *why = 2;
        return 0;
    }
    return 1;
}

int hsd_PObjPrepPalette(struct HsdDPrepScratch* s, const HSD_PObj* pobj, HSD_JObj* owner, HSD_JObj* root, MtxPtr vmtx, int count, int need_nrm,
                        float* out, int* why)
{
    HSD_SList* list;
    MtxPtr right;
    float* nrm_base = out + count * 12;
    int MtxIdx;

    if (pobj_type(pobj) != POBJ_ENVELOPE || !prep_joint(s, owner, root, why)) {
        *why = *why != 0 ? *why : 2;
        return 0;
    }
    if (s->right_owner != owner) {
        s->right_has = 0;
        if (!(owner->flags & JOBJ_SKELETON_ROOT)) {
            HSD_JObj* x = HSD_JObjFindSkeleton(owner);
            if (!prep_joint(s, x, root, why)) {
                return 0;
            }
            if (x->envelopemtx == NULL && (x == owner || !(x->flags & JOBJ_SKELETON_ROOT))) {
                *why = 2;
                return 0;
            }
            s->right_has = _HSD_mkEnvelopeModelNodeMtx(owner, s->right) != NULL;
        }
        s->right_owner = owner;
    }
    right = s->right_has ? s->right : NULL;

    for (MtxIdx = 0, list = pobj->u.envelope_list; MtxIdx < count && list; MtxIdx++, list = list->next) {
        Mtx emtx, tmp;
        MtxPtr mtxp;
        MtxPtr dst_mtx = (MtxPtr) (out + MtxIdx * 12);
        HSD_Envelope* envelope = list->data;

        if (envelope == NULL) {
            *why = 2;
            return 0;
        }
        if (envelope->weight >= (1.0f - FLT_EPSILON)) {
            if (!prep_joint(s, envelope->jobj, root, why)) {
                return 0;
            }
            if (right) {
                if (envelope->jobj->envelopemtx == NULL) {
                    *why = 2;
                    return 0;
                }
                MTXConcat(envelope->jobj->mtx, envelope->jobj->envelopemtx, emtx);
                mtxp = emtx;
            } else {
                mtxp = envelope->jobj->mtx;
            }
        } else {
            memset(emtx, 0, sizeof(emtx));
            while (envelope) {
                HSD_JObj* jp = envelope->jobj;
                if (!prep_joint(s, jp, root, why)) {
                    return 0;
                }
                if (jp->envelopemtx == NULL) {
                    *why = 2;
                    return 0;
                }
                MTXConcat(jp->mtx, jp->envelopemtx, tmp);
                HSD_MtxScaledAdd(tmp, emtx, emtx, envelope->weight);
                envelope = envelope->next;
            }
            mtxp = emtx;
        }
        if (right) {
            MTXConcat(mtxp, right, emtx);
        }
        MTXConcat(vmtx, mtxp, dst_mtx);
        if (need_nrm) {
            pobj_compute_nrm_3x3_in(s->nrm, dst_mtx, nrm_base + MtxIdx * 9);
        }
    }
    if (MtxIdx != count || (list != NULL && count < (int) HSDN_MAX_PAL_MTX)) {
        *why = 2; /* not the list this job was made for */
        return 0;
    }
    return 1;
}

static inline void dprep_header(uint32_t out[4], const HsdNativeDrawPobjPkt* h)
{
    memcpy(out, h, 16);
}
_Static_assert(sizeof(HsdNativeDrawPobjPkt) == 16, "draw_prep.c copies the 16 header bytes");

/* Draws the PObj with the packet the worker made.  0: not possible, draw it the original way. */
static int hsdn_draw_prepared(HSD_PObj* pobj, HsdPobjCacheEx* ex, HSD_JObj* jobj, MtxPtr vmtx, uint8_t need_nrm, uint8_t has_nrm_tex, uint8_t gx_cull,
                              const void** out_verify)
{
    HsdNativeDrawPobjPkt h;
    uint32_t hdr[4];
    const void* ready = NULL;
    int count = 0;

    *out_verify = NULL;
    if (!hsd_dprep_take(&ex->dp, pobj, jobj, vmtx, need_nrm, &ready, &count)) {
        return 0;
    }
    if (hsd_dprep_mode() == HSD_DPREP_VERIFY) {
        *out_verify = ready;
        return 0;
    }
    h.hdr.tag = HSDN_DRAW_POBJ;
    h.hdr.flags = (uint8_t) ((need_nrm ? HSDN_DRAW_FLAG_HAS_NRM : 0) | (has_nrm_tex ? HSDN_DRAW_FLAG_HAS_NRM_TEX : 0));
    h.hdr.bytes = (uint16_t) (sizeof(HsdNativeDrawPobjPkt) + (uint32_t) count * (12u + (need_nrm ? 9u : 0u)) * sizeof(float));
    h.mobj_handle = g_hsdn_active_mc->mobj_handle;
    h.buf_handle = ex->base.buf_handle;
    h.cull = gx_cull;
    h.mtx_mode = HSDN_MTX_PALETTE;
    h.pal_count = (uint8_t) count;
    h.pad = 0;
    dprep_header(hdr, &h);
#ifndef TARGET_VITA
    if (s_envhash_on != 0) { /* (host proof: the same matrices in the same order as the original path hashes) */
        const float* m = (const float*) ((const char*) ready + 16);
        int i;
        for (i = 0; i < count; i++) {
            pobj_envhash(m + i * 12, sizeof(Mtx));
            if (need_nrm) {
                pobj_envhash(m + count * 12 + i * 9, 9 * sizeof(float));
            }
        }
    }
#endif
    if (!hsd_dprep_emit(hdr)) {
        return 0;
    }
    HSD_PObjClearMtxMark(NULL, HSD_MTX_ENVELOPE);
    hsd_dprep_note(&ex->dp, pobj, jobj, count, need_nrm, hdr);
    g_hsdn_need_raw_sync = 1;
    return 1;
}
#endif

static void (*s_hsdn_std_setup_mtx)(HSD_PObj*, Mtx, Mtx, u32) = NULL;
static HSD_PObjStdMtxPred s_hsdn_std_setup_pred = NULL;

void hsd_PObjRegisterStandardSetupMtx(
    void (*fn)(HSD_PObj* pobj, Mtx vmtx, Mtx pmtx, u32 rendermode),
    HSD_PObjStdMtxPred pred)
{
    s_hsdn_std_setup_mtx = fn;
    s_hsdn_std_setup_pred = pred;
}

static inline int hsd_pobj_uses_std_setup_mtx(const HSD_PObj* pobj)
{
    void (*fn)(HSD_PObj*, Mtx, Mtx, u32) = HSD_POBJ_METHOD(pobj)->setup_mtx;
    if (fn == PObjSetupMtx) {
        return 1;
    }
    if (fn == s_hsdn_std_setup_mtx && s_hsdn_std_setup_pred != NULL &&
        s_hsdn_std_setup_pred())
    {
        return 1;
    }
    return 0;
}

void HSD_PObjDisp(HSD_PObj* pobj, Mtx vmtx, Mtx pmtx, u32 rendermode)
{
    uint8_t gx_cull;
    switch (pobj->flags & (POBJ_CULLFRONT | POBJ_CULLBACK)) {
    case 0x0:
        gx_cull = GX_CULL_NONE;
        break;
    case POBJ_CULLFRONT:
        gx_cull = GX_CULL_FRONT;
        break;
    case POBJ_CULLBACK:
        gx_cull = GX_CULL_BACK;
        break;
    case POBJ_CULLFRONT | POBJ_CULLBACK:
        return;
    default:
        return;
    }

    if (hsd_native_p2_active()) {
        HsdPobjCache* pc = hsdn_pobj_ensure_buf(pobj);
        if (pc != NULL) {
            if (g_hsdn_active_mc != NULL) {
                uint8_t mtx_mode = HSDN_MTX_FROM_G;
                uint8_t pal_cnt = 0;
                uint8_t has_nrm = 0;
                uint8_t has_nrm_tex = (uint8_t) (!(rendermode & 0x4000000) && g_hsdn_active_mc->has_nrm_tex);
                uint32_t tok = 0;
                uint32_t total_bytes = 0;
                HsdNativeDrawPobjPkt* pkt = NULL;
#ifdef MELEE_DPREP
                HSD_JObj* prep_owner = NULL; /* set: a skinned draw to record for the next picture */
                const void* prep_verify = NULL;
#endif

                if (hsd_pobj_uses_std_setup_mtx(pobj)) {
                    HSD_JObj* jobj = HSD_JObjGetCurrent();
                    uint8_t need_nrm = (uint8_t) (!(rendermode & 0x4000000) &&
                                                  ((jobj->flags & JOBJ_LIGHTING) || has_nrm_tex));
                    if (pobj_type(pobj) == POBJ_SKIN && !pobj->u.jobj) {
                        mtx_mode = HSDN_MTX_RIGID;
                        pal_cnt = 1;
                        has_nrm = need_nrm;
                        HSD_PObjClearMtxMark(NULL, HSD_MTX_ENVELOPE);
                        total_bytes = (uint32_t) sizeof(HsdNativeDrawPobjPkt) +
                                      (12u + (has_nrm ? 9u : 0u)) * (uint32_t) sizeof(float);
                        pkt = (HsdNativeDrawPobjPkt*) __PortGXHsdnAlloc(total_bytes, &tok);
                        if (pkt != NULL) {
                            float* dst = (float*) (pkt + 1);
                            memcpy(dst, pmtx, 12 * sizeof(float));
                            if (has_nrm) {
                                pobj_compute_nrm_3x3(pmtx, dst + 12);
                            }
                        }
                    } else if (pobj_type(pobj) == POBJ_SKIN && pobj->u.jobj != NULL) {
                        mtx_mode = HSDN_MTX_PALETTE;
                        pal_cnt = 2;
                        has_nrm = need_nrm;
                        HSD_JObjSetupMatrix(pobj->u.jobj);
                        HSD_PObjClearMtxMark(NULL, HSD_MTX_ENVELOPE);
                        total_bytes = (uint32_t) sizeof(HsdNativeDrawPobjPkt) +
                                      2u * (12u + (has_nrm ? 9u : 0u)) * (uint32_t) sizeof(float);
                        pkt = (HsdNativeDrawPobjPkt*) __PortGXHsdnAlloc(total_bytes, &tok);
                        if (pkt != NULL) {
                            float* dst = (float*) (pkt + 1);
                            memcpy(dst, pmtx, 12 * sizeof(float));
                            PSMTXConcat(vmtx, pobj->u.jobj->mtx, (MtxPtr) (dst + 12));
                            if (has_nrm) {
                                float* nb = dst + 24;
                                pobj_compute_nrm_3x3(pmtx, nb);
                                pobj_compute_nrm_3x3((MtxPtr) (dst + 12), nb + 9);
                            }
                        }
                    } else if (pobj_type(pobj) == POBJ_ENVELOPE) {
#ifdef MELEE_DPREP
                        if (g_hsd_dprep_on) {
                            if (hsdn_draw_prepared(pobj, (HsdPobjCacheEx*) pc, jobj, vmtx, need_nrm, has_nrm_tex, gx_cull, &prep_verify)) {
                                return;
                            }
                            prep_owner = jobj;
                        }
#endif
                        pkt = hsdn_build_envelope_pal(pobj, pc, vmtx, rendermode,
                                                      has_nrm_tex, &pal_cnt,
                                                      &has_nrm, &tok, &total_bytes);
                        if (pkt != NULL) {
                            mtx_mode = HSDN_MTX_PALETTE;
                        }
                    }
                }

                if (pkt != NULL) {
                    pkt->hdr.tag = HSDN_DRAW_POBJ;
                    pkt->hdr.flags = (uint8_t) ((has_nrm ? HSDN_DRAW_FLAG_HAS_NRM : 0) |
                                                (has_nrm_tex ? HSDN_DRAW_FLAG_HAS_NRM_TEX : 0));
                    pkt->hdr.bytes = (uint16_t) total_bytes;
                    pkt->mobj_handle = g_hsdn_active_mc->mobj_handle;
                    pkt->buf_handle = pc->buf_handle;
                    pkt->cull = gx_cull;
                    pkt->mtx_mode = mtx_mode;
                    pkt->pal_count = pal_cnt;
                    pkt->pad = 0;
#ifdef MELEE_DPREP
                    if (prep_owner != NULL) {
                        uint32_t hdr[4];
                        dprep_header(hdr, pkt);
                        hsd_dprep_note(&((HsdPobjCacheEx*) pc)->dp, pobj, prep_owner, pal_cnt, has_nrm, hdr);
                        if (prep_verify != NULL) {
                            hsd_dprep_verify(pkt, prep_verify, total_bytes, pobj);
                        }
                    }
#endif
                    __PortGXHsdnEmit(tok);
                    g_hsdn_need_raw_sync = 1;
                    return;
                }
                /* Custom setup_mtx or skin_verify: materialize MObj and draw static PObj via RAW_MAT */
                HSD_MObjNativeMaterializeRaw(g_hsdn_active_mobj, rendermode);
            } else if (g_hsdn_active_mc != NULL) {
                HSD_MObjNativeMaterializeRaw(g_hsdn_active_mobj, rendermode);
            }

            /* Raw/subclass MObj (ftMObj, it_mobj, gr_mobj, shadow, or materialized):
             * setup_mtx writes GX matrices into FIFO, then HSDN_DRAW_POBJ_RAW_MAT bypasses
             * GXSetArray / GXSetVtxDesc / GXCallDisplayList / vgx_dlcache. */
            HSD_POBJ_METHOD(pobj)->setup_mtx(pobj, vmtx, pmtx, rendermode);
            if (__PortGXHsdnFlushDirty != NULL) {
                __PortGXHsdnFlushDirty();
            }
            {
                uint32_t tok = 0;
                HsdNativeDrawRawMatPkt* pkt =
                    (HsdNativeDrawRawMatPkt*) __PortGXHsdnAlloc(sizeof(HsdNativeDrawRawMatPkt), &tok);
                if (pkt != NULL) {
                    pkt->hdr.tag = HSDN_DRAW_POBJ_RAW_MAT;
                    pkt->hdr.flags = 0;
                    pkt->hdr.bytes = (uint16_t) sizeof(HsdNativeDrawRawMatPkt);
                    pkt->buf_handle = pc->buf_handle;
                    pkt->cull = gx_cull;
                    pkt->pad[0] = pkt->pad[1] = pkt->pad[2] = 0;
                    __PortGXHsdnEmit(tok);
                    g_hsdn_need_raw_sync = 1;
#ifdef MELEE_SKIN_GPU
                    melee_skin_gpu_end();
#endif
                    return;
                }
            }
        }
    }

    if (g_hsdn_active_mc != NULL) {
        HSD_MObjNativeMaterializeRaw(g_hsdn_active_mobj, rendermode);
    }
    hsd_native_leave_to_raw_gx();

    HSD_StateSetCullMode(gx_cull);
    HSD_POBJ_METHOD(pobj)->setup_mtx(pobj, vmtx, pmtx, rendermode);
    if (pobj_type(pobj) == POBJ_SHAPEANIM) {
        PObjDispShapeAnim(pobj, rendermode);
    } else {
        PObjDispSimplePrimitive(pobj, rendermode);
    }
#ifdef MELEE_SKIN_GPU
    melee_skin_gpu_end();
#endif
}

static void PObjRelease(HSD_Class* o)
{
    HSD_PObj* pobj = HSD_POBJ(o);

    hsdn_pobj_release_cache(pobj);

    switch (pobj_type(pobj)) {
    case POBJ_SHAPEANIM:
        HSD_ShapeSetRemove(pobj->u.shape_set);
        break;
    case POBJ_ENVELOPE:
        HSD_EnvelopeListFree(pobj->u.envelope_list);
        break;
    case POBJ_SKIN:
        HSD_JObjUnrefThis(pobj->u.jobj);
        break;
    default:
        break;
    }
    HSD_PARENT_INFO(&hsdPObj)->release(o);
}

static void PObjAmnesia(HSD_ClassInfo* info)
{
    if (info == HSD_CLASS_INFO(default_class)) {
        default_class = NULL;
    }
    if (info == HSD_CLASS_INFO(&hsdPObj)) {
        vertex_buffer = NULL;
        vertex_buffer_size = 0;
        normal_buffer = NULL;
        normal_buffer_size = 0;
        prev_vtxdesclist_array = NULL;
        prev_vtxdesc = NULL;
        HSD_PObjNativeResetAll(0, NULL);
    }
    HSD_PARENT_INFO(&hsdPObj)->amnesia(info);
}

static void PObjInfoInit(void)
{
    hsdInitClassInfo(HSD_CLASS_INFO(&hsdPObj), HSD_CLASS_INFO(&hsdClass),
                     "sysdolphin_base_library", "hsd_pobj",
                     sizeof(HSD_PObjInfo), sizeof(HSD_PObj));
    HSD_CLASS_INFO(&hsdPObj)->release = PObjRelease;
    HSD_CLASS_INFO(&hsdPObj)->amnesia = PObjAmnesia;
    HSD_POBJ_INFO(&hsdPObj)->disp = HSD_PObjDisp;
    HSD_POBJ_INFO(&hsdPObj)->setup_mtx = PObjSetupMtx;
    HSD_POBJ_INFO(&hsdPObj)->load = PObjLoad;
}
