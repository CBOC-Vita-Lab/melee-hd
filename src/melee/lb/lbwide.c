#include "lbwide.h"

#ifdef TARGET_PC
#include "pc/widescreen.h"
#include <melee/lb/lbspdisplay.h>
#include <sysdolphin/baselib/dobj.h>
#include <sysdolphin/baselib/jobj.h>
#include <sysdolphin/baselib/matrk.h>
#include <sysdolphin/baselib/mobj.h>
#include <sysdolphin/baselib/pobj.h>
#include <sysdolphin/baselib/tobj.h>

f32 lbWide_Scale(void)
{
    return pc_widescreen_view_scale();
}

void lbWide_JointInit(LbWideJoint* w, HSD_JObj* root, int idx, f32 kx, f32 ky, f32 kt, f32 pivot)
{
    w->jobj = NULL;
    w->seen = false;
    if (root == NULL || idx < 0 || lbWide_Scale() <= 1.0f) {
        return;
    }
    lb_80011E24(root, &w->jobj, idx, -1);
    w->kx = kx;
    w->ky = ky;
    w->kt = kt;
    w->pivot = pivot;
    lbWide_JointUpdate(w);
}

void lbWide_ParkedInit(LbWideJoint* w, HSD_JObj* root, int idx, f32 parked, f32 further, f32 pivot)
{
    lbWide_JointInit(w, root, idx, 1.0f, 1.0f, (further - pivot) / (parked - pivot), pivot);
}

void lbWide_JointUpdate(LbWideJoint* w)
{
    HSD_JObj* jobj = w->jobj;
    Vec3 scale, pos;

    if (jobj == NULL) {
        return;
    }
    HSD_JObjGetScale(jobj, &scale);
    HSD_JObjGetTranslation(jobj, &pos);
    if (w->seen && scale.x == w->sx && scale.y == w->sy && pos.x == w->tx) {
        return;
    }
    if (!w->seen || scale.x != w->sx) {
        w->sx = scale.x * w->kx;
        HSD_JObjSetScaleX(jobj, w->sx);
    }
    if (!w->seen || scale.y != w->sy) {
        w->sy = scale.y * w->ky;
        HSD_JObjSetScaleY(jobj, w->sy);
    }
    if (!w->seen || pos.x != w->tx) {
        w->tx = w->pivot + (pos.x - w->pivot) * w->kt;
        HSD_JObjSetTranslateX(jobj, w->tx);
    }
    w->seen = true;
}

void lbWide_TexRepeat(HSD_JObj* root, int idx, f32 k)
{
    HSD_JObj* jobj = NULL;
    HSD_DObj* dobj;
    HSD_TObj* tobj;

    if (root == NULL || lbWide_Scale() <= 1.0f) {
        return;
    }
    lb_80011E24(root, &jobj, idx, -1);
    if (jobj == NULL || (jobj->flags & (JOBJ_PTCL | JOBJ_SPLINE))) {
        return;
    }
    for (dobj = jobj->u.dobj; dobj != NULL; dobj = dobj->next) {
        if (dobj->mobj == NULL) {
            continue;
        }
        for (tobj = dobj->mobj->tobj; tobj != NULL; tobj = tobj->next) {
            HSD_MatTouch(tobj);
            tobj->scale.x /= k;
        }
    }
}

/* ---- vertices: big-endian disc data, read and written a component at a time */

static int comp_size(int type)
{
    return type <= GX_S8 ? 1 : type <= GX_S16 ? 2 : 4;
}

static f32 comp_get(const u8* p, int type, int frac)
{
    union {
        u32 u;
        f32 f;
    } w;
    f32 one = (f32) (1 << frac);
    switch (type) {
    case GX_U8:
        return p[0] / one;
    case GX_S8:
        return (s8) p[0] / one;
    case GX_U16:
        return ((p[0] << 8) | p[1]) / one;
    case GX_S16:
        return (s16) ((p[0] << 8) | p[1]) / one;
    default:
        w.u = ((u32) p[0] << 24) | ((u32) p[1] << 16) | ((u32) p[2] << 8) | p[3];
        return w.f;
    }
}

static void comp_set(u8* p, int type, int frac, f32 v)
{
    static const f32 lim[4][2] = { { 0.0f, 255.0f }, { -128.0f, 127.0f }, { 0.0f, 65535.0f }, { -32768.0f, 32767.0f } };
    union {
        u32 u;
        f32 f;
    } w;
    int i;

    if (type >= GX_F32) {
        w.f = v;
        p[0] = w.u >> 24;
        p[1] = w.u >> 16;
        p[2] = w.u >> 8;
        p[3] = w.u;
        return;
    }
    v *= (f32) (1 << frac);
    if (v < lim[type][0]) {
        v = lim[type][0];
    }
    if (v > lim[type][1]) {
        v = lim[type][1];
    }
    i = (int) v;
    if (type <= GX_S8) {
        p[0] = (u8) i;
    } else {
        p[0] = (u8) (i >> 8);
        p[1] = (u8) i;
    }
}

static int attr_size(HSD_VtxDescList* v)
{
    static const u8 clr[6] = { 2, 3, 4, 2, 3, 4 };
    int attr = (int) v->attr;
    int type = (int) v->attr_type;

    if (type == GX_NONE) {
        return 0;
    }
    if (type == GX_INDEX8 || attr <= GX_VA_TEX7MTXIDX) {
        return 1;
    }
    if (type == GX_INDEX16) {
        return 2;
    }
    if (attr == GX_VA_CLR0 || attr == GX_VA_CLR1) {
        return clr[(int) v->comp_type % 6];
    }
    return -1;   /* other direct data does not occur in these files */
}

static void extend_pobj(HSD_PObj* pobj, f32 lo, f32 new_lo, f32 hi, f32 new_hi)
{
    HSD_VtxDescList* v;
    HSD_VtxDescList* pos = NULL;
    int vtx_size = 0, pos_off = 0;
    const u8* p;
    const u8* end;
    u8* base;

    for (v = pobj->verts; v != NULL && (int) v->attr != GX_VA_NULL; v++) {
        int size = attr_size(v);
        if (size < 0) {
            return;
        }
        if ((int) v->attr == GX_VA_POS) {
            if ((int) v->attr_type != GX_INDEX8 && (int) v->attr_type != GX_INDEX16) {
                return;
            }
            pos = v;
            pos_off = vtx_size;
        }
        vtx_size += size;
    }
    if (pos == NULL) {
        return;
    }
    base = DP(u8, pos->vertex);
    p = pobj->display;
    end = p + 32 * pobj->n_display;
    while (p + 3 <= end && p[0] != 0) {
        int n = (p[1] << 8) | p[2];
        for (p += 3; n > 0 && p + vtx_size <= end; n--, p += vtx_size) {
            int idx = (int) pos->attr_type == GX_INDEX8 ? p[pos_off] : (p[pos_off] << 8) | p[pos_off + 1];
            u8* c = base + idx * pos->stride;
            f32 x = comp_get(c, (int) pos->comp_type, pos->frac);
            if (x <= lo && x > new_lo) {
                comp_set(c, (int) pos->comp_type, pos->frac, new_lo);
            } else if (x >= hi && x < new_hi) {
                comp_set(c, (int) pos->comp_type, pos->frac, new_hi);
            }
        }
    }
}

void lbWide_ExtendShape(HSD_JObj* root, int idx, f32 lo, f32 new_lo, f32 hi, f32 new_hi)
{
    HSD_JObj* jobj = NULL;
    HSD_DObj* dobj;
    HSD_PObj* pobj;

    if (root == NULL || lbWide_Scale() <= 1.0f) {
        return;
    }
    lb_80011E24(root, &jobj, idx, -1);
    if (jobj == NULL || (jobj->flags & (JOBJ_PTCL | JOBJ_SPLINE))) {
        return;
    }
    for (dobj = jobj->u.dobj; dobj != NULL; dobj = dobj->next) {
        for (pobj = dobj->pobj; pobj != NULL; pobj = pobj->next) {
            extend_pobj(pobj, lo, new_lo, hi, new_hi);
        }
    }
}
#endif
