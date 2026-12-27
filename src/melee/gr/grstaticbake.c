#include "grstaticbake.h"

#include <stdlib.h>
#include <string.h>

#include <hsd_native.h>
#include <dolphin/gx.h>
#include <dolphin/mtx.h>
#include <dolphin/os/OSAlloc.h>
#include <dolphin/os/OSCache.h>

#include <melee/cm/camera.h>
#include <melee/ft/ftlib.h>
#include <melee/gr/ground.h>
#include <melee/gr/inlines.h>
#include <melee/gr/stage.h>
#include <melee/gr/types.h>
#include <melee/lb/lbshadow.h>
#include <melee/lb/types.h>

#include <sysdolphin/baselib/cobj.h>
#include <sysdolphin/baselib/displayfunc.h>
#include <sysdolphin/baselib/dobj.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/initialize.h>
#include <sysdolphin/baselib/jobj.h>
#include <sysdolphin/baselib/memory.h>
#include <sysdolphin/baselib/mobj.h>
#include <sysdolphin/baselib/mtx.h>
#include <sysdolphin/baselib/pobj.h>
#include <sysdolphin/baselib/state.h>
#include <sysdolphin/baselib/tobj.h>

#define BAKE_MAX_GOBJS 16
#define BAKE_MAX_VERTS 65535u
#define BAKE_DL_CHUNK_VERTS 65532u /* largest multiple of 3 <= 65535 */

typedef struct BakeVtxLayout {
    u8 has_nrm;      /* 0=none, 1=GX_VA_NRM, 2=GX_VA_NBT */
    u8 nrm_comp_cnt; /* GX_NRM_XYZ / GX_NRM_NBT */
    u8 has_clr0;
    u8 has_clr1;
    u8 tex_mask;     /* bits 0..7 for GX_VA_TEX0..7 */
    u8 tex_st_mask;  /* bits 0..7: 1=GX_TEX_ST, 0=GX_TEX_S */
    u8 attr_count;   /* total GX attributes including POS */
    u8 stride;       /* byte stride in baked vertex buffer */
} BakeVtxLayout;

typedef struct BakeBucketKey {
    u8 pass;             /* 0=OPA, 1=TEXEDGE */
    u8 cull_mode;        /* GX_CULL_NONE / FRONT / BACK */
    u8 has_render_shadow;
    u8 has_nrm_texmtx;
    u32 shadow_tier;     /* quantized/exact float bits of jobj->mtx[1][3] */
    HSD_MObj* mobj;
    BakeVtxLayout layout;
} BakeBucketKey;

typedef struct BakeBucket {
    BakeBucketKey key;
    HSD_JObj* shadow_ref_jobj;
    u8* vtx_buf;         /* HSD_MemAlloc (MEM1) */
    u32 vtx_bytes;
    u32 vtx_count;
    u8* dl_buf;          /* HSD_MemAlloc (MEM1) */
    u32 dl_bytes;
    u32 buf_handle;
    u8 native_uncacheable;
} BakeBucket;

typedef struct BakeBuilderBucket {
    BakeBucketKey key;
    HSD_JObj* shadow_ref_jobj;
    u8* vtx_data;
    u32 vtx_count;
    u32 vtx_cap;
    u16* indices;
    u32 idx_count;
    u32 idx_cap;
    u32* ht;
    u32 ht_cap;
    bool closed;
} BakeBuilderBucket;

typedef struct BakedStageGObj {
    HSD_GObj* gobj;
    u32 gen;
    bool attempted;
    bool baked;
    bool world_space;
    bool has_unbaked[3]; /* 0=OPA, 1=TEXEDGE, 2=XLU */
    BakeBucket* buckets[2];
    u32 bucket_count[2];
    BakeUnbakedNode* unbaked;
    u32 unbaked_count;
    bool unbaked_valid;
} BakedStageGObj;

extern void hsd_MObjFlushUnset(void);

static BakedStageGObj s_baked[BAKE_MAX_GOBJS];
static u32 s_baked_slot_count = 0;
static u32 s_bake_gen = 1;

/* MELEE_STAGE_BAKE=1 (default 0: every stage is drawn as the game draws it).
 * No draw call is saved: a bucket holds one material, a material belongs to one DObj, and no two shapes of a baked map share a bucket
 * (Fountain of Dreams 66 shapes in 66 buckets, Battlefield 28 in 28, Final Destination 6 in 6; Pokemon Stadium's pitch 8 in 8, rock 78 in 78,
 * grass 40 in 40, water 61 in 61; its fire was not counted). What it saves is part of the joint walk on the game thread: 6 % of the fountain's
 * stage draw, 10 % of Battlefield's, by instruction count on the PC harness. It costs that thread the bake (on Stadium in play, at each
 * change), a second copy of the meshes in MEM1, and exactness: the baked shapes are drawn before the others, and a joint the game moves or
 * hides after the bake would stay where it was.
 * Read when a stage loads (grStaticBake_ResetAll), so it can be an MELEE_AB arm; never in between: the shapes a bake replaces are hidden. */
static int s_enabled = -1;

static void grStaticBake_ReadSwitch(void)
{
    const char* e = getenv("MELEE_STAGE_BAKE");
    s_enabled = (e != NULL && e[0] != '\0') ? atoi(e) != 0 : 0;
}

static int grStaticBake_Enabled(void)
{
    if (s_enabled < 0) {
        grStaticBake_ReadSwitch();
    }
    return s_enabled;
}

static int grStaticBake_NativeEnabled(void)
{
    static int cached = -2;
    if (cached == -2) {
        const char* e = getenv("MELEE_STAGE_BAKE_NATIVE");
        cached = (e != NULL && e[0] != '\0') ? atoi(e) : 1;
    }
    return cached != 0;
}

static bool grStaticBake_IsEligible(HSD_GObj* gobj, Ground* gp,
                                    bool* world_space,
                                    HSD_JObj** excl0, HSD_JObj** excl1,
                                    HSD_TObj** excl_tobj)
{
    *excl0 = NULL;
    *excl1 = NULL;
    *excl_tobj = NULL;
    if (gp == NULL || gobj == NULL || gobj->hsd_obj == NULL) {
        return false;
    }
    switch (stage_info.grkind) {
    case Gr_Kind_Battle:
        if (gp->map_id == 6) {
            *world_space = true;
            return true;
        }
        return false;
    case Gr_Kind_Last:
        if (gp->map_id == 3) {
            *world_space = true;
            return true;
        }
        return false;
    case Gr_Kind_Izumi:
        if (gp->map_id == 0 || gp->map_id == 1) {
            *world_space = false;
            return true;
        }
        if (gp->map_id == 3) {
            *world_space = true;
            *excl0 = gp->u.izumi.xD0;
            *excl1 = gp->u.izumi.xD4;
            *excl_tobj = gp->u.izumi.xC4;
            return true;
        }
        if (gp->map_id == 2) {
            *world_space = true;
            *excl0 = gp->u.izumi2.xC4;
            *excl1 = gp->u.izumi2.xC8;
            return true;
        }
        return false;
    case Gr_Kind_PStadium:
        if (gp->map_id == 3 || gp->map_id == 4 || gp->map_id == 5 ||
            gp->map_id == 6 || gp->map_id == 9)
        {
            *world_space = false;
            if (gp->map_id == 9) {
                *excl0 = gp->u.stadium9.xD4_jobj;
            }
            return true;
        }
        return false;
    default:
        return false;
    }
}

static BakedStageGObj* grStaticBake_FindOrAllocSlot(HSD_GObj* gobj)
{
    int i;
    int free_idx = -1;
    for (i = 0; i < BAKE_MAX_GOBJS; i++) {
        if (s_baked[i].gobj == gobj && s_baked[i].gen == s_bake_gen) {
            return &s_baked[i];
        }
        if (free_idx < 0 && s_baked[i].gobj == NULL) {
            free_idx = i;
        }
    }
    if (free_idx >= 0) {
        memset(&s_baked[free_idx], 0, sizeof(s_baked[free_idx]));
        s_baked[free_idx].gobj = gobj;
        s_baked[free_idx].gen = s_bake_gen;
        s_baked_slot_count++;
        return &s_baked[free_idx];
    }
    return NULL;
}

static inline u16 rd_be16(const u8* p)
{
    return (u16) (((u16) p[0] << 8) | (u16) p[1]);
}

static inline u32 rd_be32(const u8* p)
{
    return ((u32) p[0] << 24) | ((u32) p[1] << 16) | ((u32) p[2] << 8) |
           (u32) p[3];
}

static inline f32 rd_bef32(const u8* p)
{
    u32 u = rd_be32(p);
    f32 f;
    memcpy(&f, &u, sizeof(f));
    return f;
}

static f32 decode_comp(const u8* s, GXCompType comp_type, u8 frac)
{
    f32 v;
    switch (comp_type) {
    case GX_U8:
        v = (f32) s[0];
        break;
    case GX_S8:
        v = (f32) ((s8) s[0]);
        break;
    case GX_U16:
        v = (f32) rd_be16(s);
        break;
    case GX_S16:
        v = (f32) ((s16) rd_be16(s));
        break;
    case GX_F32:
    default:
        return rd_bef32(s);
    }
    if (frac != 0) {
        v /= (f32) (1u << frac);
    }
    return v;
}

static void decode_color(const u8* s, GXCompType comp_type, GXCompCnt comp_cnt,
                         u8 out[4])
{
    switch (comp_type) {
    case GX_RGB565: {
        u16 v = rd_be16(s);
        int r = (v >> 11) & 0x1F;
        int g = (v >> 5) & 0x3F;
        int b = v & 0x1F;
        out[0] = (u8) ((r << 3) | (r >> 2));
        out[1] = (u8) ((g << 2) | (g >> 4));
        out[2] = (u8) ((b << 3) | (b >> 2));
        out[3] = 255;
        break;
    }
    case GX_RGB8:
    case GX_RGBX8:
        out[0] = s[0];
        out[1] = s[1];
        out[2] = s[2];
        out[3] = 255;
        break;
    case GX_RGBA4: {
        u16 v = rd_be16(s);
        out[0] = (u8) (((v >> 12) & 0xF) * 17);
        out[1] = (u8) (((v >> 8) & 0xF) * 17);
        out[2] = (u8) (((v >> 4) & 0xF) * 17);
        out[3] = (u8) ((v & 0xF) * 17);
        break;
    }
    case GX_RGBA6: {
        u32 v = ((u32) s[0] << 16) | ((u32) s[1] << 8) | (u32) s[2];
        int r = (int) ((v >> 18) & 0x3F);
        int g = (int) ((v >> 12) & 0x3F);
        int b = (int) ((v >> 6) & 0x3F);
        int a = (int) (v & 0x3F);
        out[0] = (u8) ((r << 2) | (r >> 4));
        out[1] = (u8) ((g << 2) | (g >> 4));
        out[2] = (u8) ((b << 2) | (b >> 4));
        out[3] = (u8) ((a << 2) | (a >> 4));
        break;
    }
    case GX_RGBA8:
    default:
        out[0] = s[0];
        out[1] = s[1];
        out[2] = s[2];
        out[3] = (comp_cnt == GX_CLR_RGBA) ? s[3] : 255;
        break;
    }
}

static u32 comp_byte_size(GXCompType comp_type)
{
    switch (comp_type) {
    case GX_U8:
    case GX_S8:
        return 1;
    case GX_U16:
    case GX_S16:
        return 2;
    case GX_F32:
    default:
        return 4;
    }
}

static bool mobj_uses_excluded_tobj(HSD_MObj* mobj, HSD_TObj* excl_tobj)
{
    HSD_TObj* tobj;
    if (excl_tobj == NULL || mobj == NULL) {
        return false;
    }
    for (tobj = mobj->tobj; tobj != NULL; tobj = tobj->next) {
        if (tobj == excl_tobj || tobj->imagedesc == excl_tobj->imagedesc) {
            return true;
        }
    }
    return false;
}

static bool mobj_has_nrm_texmtx(HSD_MObj* mobj)
{
    HSD_TObj* tobj;
    if (mobj == NULL) {
        return false;
    }
    for (tobj = mobj->tobj; tobj != NULL; tobj = tobj->next) {
        u32 coord = tobj->flags & 0xF;
        if (coord == TEX_COORD_REFLECTION || coord == TEX_COORD_HILIGHT) {
            return true;
        }
    }
    return false;
}

static bool analyze_pobj_layout(HSD_PObj* pobj, BakeVtxLayout* out)
{
    HSD_VtxDescList* d;
    u32 stride = 12; /* GX_VA_POS: 3 * f32 */
    u32 attr_count = 1;
    int i;

    memset(out, 0, sizeof(*out));
    if (pobj == NULL || pobj->verts == NULL || pobj->display == NULL ||
        pobj->n_display == 0)
    {
        return false;
    }
    if (pobj_type(pobj) != POBJ_SKIN || pobj->u.jobj != NULL) {
        return false;
    }
    if ((pobj->flags & (POBJ_CULLFRONT | POBJ_CULLBACK)) ==
        (POBJ_CULLFRONT | POBJ_CULLBACK))
    {
        return false;
    }

    for (d = pobj->verts; d->attr != GX_VA_NULL; d++) {
        switch (d->attr) {
        case GX_VA_PNMTXIDX:
            if (d->attr_type != GX_DIRECT) {
                return false;
            }
            break;
        case GX_VA_POS:
            if (d->attr_type != GX_INDEX8 && d->attr_type != GX_INDEX16) {
                return false;
            }
            if (DP(const u8, d->vertex) == NULL) {
                return false;
            }
            if (d->comp_cnt != GX_POS_XYZ && d->comp_cnt != GX_POS_XY) {
                return false;
            }
            break;
        case GX_VA_NRM:
            if (d->attr_type != GX_INDEX8 && d->attr_type != GX_INDEX16) {
                return false;
            }
            if (DP(const u8, d->vertex) == NULL) {
                return false;
            }
            if (d->comp_cnt != GX_NRM_XYZ || out->has_nrm != 0) {
                return false;
            }
            out->has_nrm = 1;
            out->nrm_comp_cnt = (u8) d->comp_cnt;
            break;
        case GX_VA_NBT:
            if (d->attr_type != GX_INDEX8 && d->attr_type != GX_INDEX16) {
                return false;
            }
            if (DP(const u8, d->vertex) == NULL) {
                return false;
            }
            if (out->has_nrm != 0) {
                return false;
            }
            out->has_nrm = 2;
            out->nrm_comp_cnt = (u8) d->comp_cnt;
            break;
        case GX_VA_CLR0:
            if (d->attr_type != GX_INDEX8 && d->attr_type != GX_INDEX16 &&
                d->attr_type != GX_DIRECT)
            {
                return false;
            }
            if (d->attr_type != GX_DIRECT && DP(const u8, d->vertex) == NULL) {
                return false;
            }
            out->has_clr0 = 1;
            break;
        case GX_VA_CLR1:
            if (d->attr_type != GX_INDEX8 && d->attr_type != GX_INDEX16 &&
                d->attr_type != GX_DIRECT)
            {
                return false;
            }
            if (d->attr_type != GX_DIRECT && DP(const u8, d->vertex) == NULL) {
                return false;
            }
            out->has_clr1 = 1;
            break;
        case GX_VA_TEX0:
        case GX_VA_TEX1:
        case GX_VA_TEX2:
        case GX_VA_TEX3:
        case GX_VA_TEX4:
        case GX_VA_TEX5:
        case GX_VA_TEX6:
        case GX_VA_TEX7: {
            int ti = (int) (d->attr - GX_VA_TEX0);
            if (d->attr_type != GX_INDEX8 && d->attr_type != GX_INDEX16 &&
                d->attr_type != GX_DIRECT)
            {
                return false;
            }
            if (d->attr_type != GX_DIRECT && DP(const u8, d->vertex) == NULL) {
                return false;
            }
            if (d->comp_cnt != GX_TEX_ST && d->comp_cnt != GX_TEX_S) {
                return false;
            }
            out->tex_mask |= (u8) (1u << ti);
            if (d->comp_cnt == GX_TEX_ST) {
                out->tex_st_mask |= (u8) (1u << ti);
            }
            break;
        }
        default:
            return false;
        }
    }

    if (out->has_nrm == 1) {
        stride += 12;
        attr_count++;
    } else if (out->has_nrm == 2) {
        stride += 36;
        attr_count++;
    }
    if (out->has_clr0) {
        stride += 4;
        attr_count++;
    }
    if (out->has_clr1) {
        stride += 4;
        attr_count++;
    }
    for (i = 0; i < 8; i++) {
        if (out->tex_mask & (1u << i)) {
            stride += (out->tex_st_mask & (1u << i)) ? 8u : 4u;
            attr_count++;
        }
    }

    if (stride > 255u) {
        return false;
    }
    out->attr_count = (u8) attr_count;
    out->stride = (u8) stride;

    /* Pre-scan display list opcodes: reject non-triangle primitives or non-zero PNMTXIDX. */
    {
        const u8* dl = pobj->display;
        int length = (int) pobj->n_display << 5;
        int l = 0;
        while (l + 3 < length) {
            u8 op = dl[0] & GX_OPCODE_MASK;
            u16 n;
            int m = 3;
            int vi;
            if (op == GX_NOP) {
                break;
            }
            if (op != GX_TRIANGLES && op != GX_TRIANGLESTRIP &&
                op != GX_TRIANGLEFAN && op != GX_QUADS)
            {
                return false;
            }
            n = rd_be16(dl + 1);
            for (vi = 0; vi < (int) n; vi++) {
                for (d = pobj->verts; d->attr != GX_VA_NULL; d++) {
                    if (d->attr == GX_VA_PNMTXIDX) {
                        if (l + m >= length || dl[m++] != 0) {
                            return false;
                        }
                    } else if (d->attr_type == GX_INDEX16) {
                        m += 2;
                    } else if (d->attr_type == GX_INDEX8) {
                        m += 1;
                    } else {
                        /* GX_DIRECT */
                        if (d->attr == GX_VA_CLR0 || d->attr == GX_VA_CLR1) {
                            switch (d->comp_type) {
                            case GX_RGB565:
                            case GX_RGBA4:
                                m += 2;
                                break;
                            case GX_RGB8:
                            case GX_RGBA6:
                                m += 3;
                                break;
                            case GX_RGBA8:
                            case GX_RGBX8:
                            default:
                                m += 4;
                                break;
                            }
                        } else {
                            u32 cnt = (d->comp_cnt == GX_TEX_ST) ? 2u : 1u;
                            m += (int) (cnt * comp_byte_size(d->comp_type));
                        }
                    }
                    if (l + m > length) {
                        return false;
                    }
                }
            }
            l += m;
            dl += m;
        }
    }
    return true;
}

typedef struct BakeBuilder {
    BakeBuilderBucket* buckets;
    u32 count;
    u32 cap;
} BakeBuilder;

static u32 hash_bytes(const u8* data, u32 len)
{
    u32 h = 2166136261u;
    u32 i;
    for (i = 0; i < len; i++) {
        h ^= data[i];
        h *= 16777619u;
    }
    return h;
}

static bool bucket_rehash(BakeBuilderBucket* b, u32 new_cap)
{
    u32* ht = malloc(new_cap * sizeof(u32));
    u32 stride = b->key.layout.stride;
    u32 i;
    if (ht == NULL) {
        return false;
    }
    memset(ht, 0xFF, new_cap * sizeof(u32));
    for (i = 0; i < b->vtx_count; i++) {
        u32 h = hash_bytes(b->vtx_data + i * stride, stride) & (new_cap - 1u);
        while (ht[h] != 0xFFFFFFFFu) {
            h = (h + 1u) & (new_cap - 1u);
        }
        ht[h] = i;
    }
    free(b->ht);
    b->ht = ht;
    b->ht_cap = new_cap;
    return true;
}

static bool bucket_add_vertex(BakeBuilderBucket* b, const u8* vtx, u16* out_idx)
{
    u32 stride = b->key.layout.stride;
    u32 mask;
    u32 h;
    if (b->ht_cap == 0) {
        if (!bucket_rehash(b, 256u)) {
            return false;
        }
    } else if ((b->vtx_count + 1u) * 2u > b->ht_cap) {
        if (!bucket_rehash(b, b->ht_cap * 2u)) {
            return false;
        }
    }
    mask = b->ht_cap - 1u;
    h = hash_bytes(vtx, stride) & mask;
    while (b->ht[h] != 0xFFFFFFFFu) {
        u32 existing = b->ht[h];
        if (memcmp(b->vtx_data + existing * stride, vtx, stride) == 0) {
            *out_idx = (u16) existing;
            return true;
        }
        h = (h + 1u) & mask;
    }
    if (b->vtx_count >= BAKE_MAX_VERTS) {
        return false;
    }
    if (b->vtx_count >= b->vtx_cap) {
        u32 nc = (b->vtx_cap == 0) ? 256u : b->vtx_cap * 2u;
        u8* nv;
        if (nc > BAKE_MAX_VERTS) {
            nc = BAKE_MAX_VERTS;
        }
        nv = realloc(b->vtx_data, nc * stride);
        if (nv == NULL) {
            return false;
        }
        b->vtx_data = nv;
        b->vtx_cap = nc;
    }
    memcpy(b->vtx_data + b->vtx_count * stride, vtx, stride);
    b->ht[h] = b->vtx_count;
    *out_idx = (u16) b->vtx_count;
    b->vtx_count++;
    return true;
}

static bool bucket_push_tri(BakeBuilderBucket* b, const u8* v0, const u8* v1,
                            const u8* v2)
{
    u16 i0, i1, i2;
    u32 saved_vcount = b->vtx_count;
    if (!bucket_add_vertex(b, v0, &i0) || !bucket_add_vertex(b, v1, &i1) ||
        !bucket_add_vertex(b, v2, &i2))
    {
        /* Note: if vtx_count rolled over 65535 mid-tri, mark closed and fail so caller opens a new bucket. */
        b->vtx_count = saved_vcount;
        return false;
    }
    if (b->idx_count + 3u > b->idx_cap) {
        u32 nc = (b->idx_cap == 0) ? 512u : b->idx_cap * 2u;
        u16* ni = realloc(b->indices, nc * sizeof(u16));
        if (ni == NULL) {
            return false;
        }
        b->indices = ni;
        b->idx_cap = nc;
    }
    b->indices[b->idx_count++] = i0;
    b->indices[b->idx_count++] = i1;
    b->indices[b->idx_count++] = i2;
    return true;
}

static BakeBuilderBucket* builder_get_bucket(BakeBuilder* bb,
                                             const BakeBucketKey* key,
                                             HSD_JObj* shadow_ref_jobj)
{
    u32 i;
    BakeBuilderBucket* nb;
    for (i = 0; i < bb->count; i++) {
        if (!bb->buckets[i].closed &&
            memcmp(&bb->buckets[i].key, key, sizeof(*key)) == 0 &&
            bb->buckets[i].vtx_count + 3u <= BAKE_MAX_VERTS)
        {
            return &bb->buckets[i];
        }
    }
    if (bb->count >= bb->cap) {
        u32 nc = (bb->cap == 0) ? 32u : bb->cap * 2u;
        BakeBuilderBucket* arr =
            realloc(bb->buckets, nc * sizeof(BakeBuilderBucket));
        if (arr == NULL) {
            return NULL;
        }
        bb->buckets = arr;
        bb->cap = nc;
    }
    nb = &bb->buckets[bb->count++];
    memset(nb, 0, sizeof(*nb));
    nb->key = *key;
    nb->shadow_ref_jobj = shadow_ref_jobj;
    return nb;
}

static void decode_pobj_vertex(HSD_PObj* pobj, const BakeVtxLayout* layout,
                               const u8** dl_cursor, Mtx node_mtx,
                               Mtx nrm_mtx, u8* out_vtx)
{
    const u8* dl = *dl_cursor;
    HSD_VtxDescList* d;
    f32 pos[3] = { 0.0f, 0.0f, 0.0f };
    f32 nrm[3] = { 0.0f, 0.0f, 0.0f };
    f32 nbt[9] = { 0 };
    u8 clr0[4] = { 255, 255, 255, 255 };
    u8 clr1[4] = { 255, 255, 255, 255 };
    f32 tex[8][2];
    int i;
    u32 off = 0;

    memset(tex, 0, sizeof(tex));

    for (d = pobj->verts; d->attr != GX_VA_NULL; d++) {
        u32 idx = 0;
        const u8* src = NULL;
        if (d->attr == GX_VA_PNMTXIDX) {
            dl++;
            continue;
        }
        if (d->attr_type == GX_INDEX16) {
            idx = rd_be16(dl);
            dl += 2;
            src = DP(const u8, d->vertex) + idx * d->stride;
        } else if (d->attr_type == GX_INDEX8) {
            idx = dl[0];
            dl += 1;
            src = DP(const u8, d->vertex) + idx * d->stride;
        } else {
            src = dl;
        }

        switch (d->attr) {
        case GX_VA_POS: {
            u32 cs = comp_byte_size(d->comp_type);
            Vec3 p_in, p_out;
            p_in.x = decode_comp(src, d->comp_type, d->frac);
            p_in.y = decode_comp(src + cs, d->comp_type, d->frac);
            p_in.z = (d->comp_cnt == GX_POS_XYZ)
                         ? decode_comp(src + cs * 2u, d->comp_type, d->frac)
                         : 0.0f;
            PSMTXMultVec(node_mtx, &p_in, &p_out);
            pos[0] = p_out.x;
            pos[1] = p_out.y;
            pos[2] = p_out.z;
            break;
        }
        case GX_VA_NRM: {
            u32 cs = comp_byte_size(d->comp_type);
            Vec3 n_in, n_out;
            n_in.x = decode_comp(src, d->comp_type, d->frac);
            n_in.y = decode_comp(src + cs, d->comp_type, d->frac);
            n_in.z = decode_comp(src + cs * 2u, d->comp_type, d->frac);
            PSMTXMultVecSR(nrm_mtx, &n_in, &n_out);
            nrm[0] = n_out.x;
            nrm[1] = n_out.y;
            nrm[2] = n_out.z;
            break;
        }
        case GX_VA_NBT: {
            u32 cs = comp_byte_size(d->comp_type);
            int k;
            for (k = 0; k < 3; k++) {
                Vec3 v_in, v_out;
                const u8* s = src + (u32) k * 3u * cs;
                v_in.x = decode_comp(s, d->comp_type, d->frac);
                v_in.y = decode_comp(s + cs, d->comp_type, d->frac);
                v_in.z = decode_comp(s + cs * 2u, d->comp_type, d->frac);
                PSMTXMultVecSR(nrm_mtx, &v_in, &v_out);
                nbt[k * 3 + 0] = v_out.x;
                nbt[k * 3 + 1] = v_out.y;
                nbt[k * 3 + 2] = v_out.z;
            }
            break;
        }
        case GX_VA_CLR0:
            decode_color(src, d->comp_type, d->comp_cnt, clr0);
            if (d->attr_type == GX_DIRECT) {
                switch (d->comp_type) {
                case GX_RGB565:
                case GX_RGBA4:
                    dl += 2;
                    break;
                case GX_RGB8:
                case GX_RGBA6:
                    dl += 3;
                    break;
                default:
                    dl += 4;
                    break;
                }
            }
            break;
        case GX_VA_CLR1:
            decode_color(src, d->comp_type, d->comp_cnt, clr1);
            if (d->attr_type == GX_DIRECT) {
                switch (d->comp_type) {
                case GX_RGB565:
                case GX_RGBA4:
                    dl += 2;
                    break;
                case GX_RGB8:
                case GX_RGBA6:
                    dl += 3;
                    break;
                default:
                    dl += 4;
                    break;
                }
            }
            break;
        case GX_VA_TEX0:
        case GX_VA_TEX1:
        case GX_VA_TEX2:
        case GX_VA_TEX3:
        case GX_VA_TEX4:
        case GX_VA_TEX5:
        case GX_VA_TEX6:
        case GX_VA_TEX7: {
            int ti = (int) (d->attr - GX_VA_TEX0);
            u32 cs = comp_byte_size(d->comp_type);
            tex[ti][0] = decode_comp(src, d->comp_type, d->frac);
            tex[ti][1] = (d->comp_cnt == GX_TEX_ST)
                             ? decode_comp(src + cs, d->comp_type, d->frac)
                             : 0.0f;
            if (d->attr_type == GX_DIRECT) {
                u32 cnt = (d->comp_cnt == GX_TEX_ST) ? 2u : 1u;
                dl += cnt * cs;
            }
            break;
        }
        default:
            break;
        }
    }

    *dl_cursor = dl;

    /* Pack into canonical host-endian layout matching layout->stride. */
    memcpy(out_vtx + off, pos, 12);
    off += 12;
    if (layout->has_nrm == 1) {
        memcpy(out_vtx + off, nrm, 12);
        off += 12;
    } else if (layout->has_nrm == 2) {
        memcpy(out_vtx + off, nbt, 36);
        off += 36;
    }
    if (layout->has_clr0) {
        memcpy(out_vtx + off, clr0, 4);
        off += 4;
    }
    if (layout->has_clr1) {
        memcpy(out_vtx + off, clr1, 4);
        off += 4;
    }
    for (i = 0; i < 8; i++) {
        if (layout->tex_mask & (1u << i)) {
            u32 sz = (layout->tex_st_mask & (1u << i)) ? 8u : 4u;
            memcpy(out_vtx + off, tex[i], sz);
            off += sz;
        }
    }
}

static bool bake_pobj_into_builder(BakeBuilder* bb, HSD_PObj* pobj,
                                   const BakeBucketKey* base_key,
                                   HSD_JObj* shadow_ref_jobj,
                                   Mtx node_mtx, Mtx nrm_mtx)
{
    const u8* dl = pobj->display;
    const u8* dl_end = dl + ((u32) pobj->n_display << 5);
    u8* prim_verts = NULL;
    u32 prim_cap = 0;
    u32 stride = base_key->layout.stride;
    BakeBuilderBucket* cur_bucket =
        builder_get_bucket(bb, base_key, shadow_ref_jobj);
    if (cur_bucket == NULL) {
        return false;
    }

    while (dl + 3 < dl_end) {
        u8 op = dl[0] & GX_OPCODE_MASK;
        u16 n;
        u32 vi;
        if (op == GX_NOP) {
            break;
        }
        n = rd_be16(dl + 1);
        dl += 3;
        if ((u32) n > prim_cap) {
            u8* np = realloc(prim_verts, (u32) n * stride);
            if (np == NULL) {
                free(prim_verts);
                return false;
            }
            prim_verts = np;
            prim_cap = n;
        }
        for (vi = 0; vi < n; vi++) {
            decode_pobj_vertex(pobj, &base_key->layout, &dl, node_mtx, nrm_mtx,
                               prim_verts + vi * stride);
        }

        switch (op) {
        case GX_TRIANGLES:
            for (vi = 0; vi + 2u < n; vi += 3u) {
                const u8* v0 = prim_verts + vi * stride;
                const u8* v1 = prim_verts + (vi + 1u) * stride;
                const u8* v2 = prim_verts + (vi + 2u) * stride;
                if (!bucket_push_tri(cur_bucket, v0, v1, v2)) {
                    cur_bucket->closed = true;
                    cur_bucket =
                        builder_get_bucket(bb, base_key, shadow_ref_jobj);
                    if (cur_bucket == NULL ||
                        !bucket_push_tri(cur_bucket, v0, v1, v2))
                    {
                        free(prim_verts);
                        return false;
                    }
                }
            }
            break;
        case GX_TRIANGLESTRIP:
            for (vi = 0; vi + 2u < n; vi++) {
                const u8* v0 =
                    prim_verts + ((vi & 1u) ? (vi + 1u) : vi) * stride;
                const u8* v1 =
                    prim_verts + ((vi & 1u) ? vi : (vi + 1u)) * stride;
                const u8* v2 = prim_verts + (vi + 2u) * stride;
                if (!bucket_push_tri(cur_bucket, v0, v1, v2)) {
                    cur_bucket->closed = true;
                    cur_bucket =
                        builder_get_bucket(bb, base_key, shadow_ref_jobj);
                    if (cur_bucket == NULL ||
                        !bucket_push_tri(cur_bucket, v0, v1, v2))
                    {
                        free(prim_verts);
                        return false;
                    }
                }
            }
            break;
        case GX_TRIANGLEFAN:
            for (vi = 0; vi + 2u < n; vi++) {
                const u8* v0 = prim_verts;
                const u8* v1 = prim_verts + (vi + 1u) * stride;
                const u8* v2 = prim_verts + (vi + 2u) * stride;
                if (!bucket_push_tri(cur_bucket, v0, v1, v2)) {
                    cur_bucket->closed = true;
                    cur_bucket =
                        builder_get_bucket(bb, base_key, shadow_ref_jobj);
                    if (cur_bucket == NULL ||
                        !bucket_push_tri(cur_bucket, v0, v1, v2))
                    {
                        free(prim_verts);
                        return false;
                    }
                }
            }
            break;
        case GX_QUADS:
            for (vi = 0; vi + 3u < n; vi += 4u) {
                const u8* v0 = prim_verts + vi * stride;
                const u8* v1 = prim_verts + (vi + 1u) * stride;
                const u8* v2 = prim_verts + (vi + 2u) * stride;
                const u8* v3 = prim_verts + (vi + 3u) * stride;
                if (!bucket_push_tri(cur_bucket, v0, v1, v2)) {
                    cur_bucket->closed = true;
                    cur_bucket =
                        builder_get_bucket(bb, base_key, shadow_ref_jobj);
                    if (cur_bucket == NULL ||
                        !bucket_push_tri(cur_bucket, v0, v1, v2))
                    {
                        free(prim_verts);
                        return false;
                    }
                }
                if (!bucket_push_tri(cur_bucket, v0, v2, v3)) {
                    cur_bucket->closed = true;
                    cur_bucket =
                        builder_get_bucket(bb, base_key, shadow_ref_jobj);
                    if (cur_bucket == NULL ||
                        !bucket_push_tri(cur_bucket, v0, v2, v3))
                    {
                        free(prim_verts);
                        return false;
                    }
                }
            }
            break;
        default:
            free(prim_verts);
            return false;
        }
    }

    free(prim_verts);
    return true;
}

typedef struct BakePendingClear {
    HSD_JObj* jobj;
    u32 clear_mask;
} BakePendingClear;

typedef struct BakeWalkCtx {
    Ground* gp;
    HSD_JObj* root_jobj;
    HSD_JObj* excl0;
    HSD_JObj* excl1;
    HSD_TObj* excl_tobj;
    bool world_space;
    Mtx inv_root_mtx;
    BakeBuilder* bb;
    bool has_unbaked[3];
    BakeUnbakedNode* unbaked;
    u32 unbaked_count;
    u32 unbaked_cap;
    bool unbaked_oom;
    HSD_DObj** hide_dobjs;
    u32 hide_dobj_count;
    u32 hide_dobj_cap;
    BakePendingClear* clear_jobjs;
    u32 clear_jobj_count;
    u32 clear_jobj_cap;
    bool failed;
} BakeWalkCtx;

static bool record_hide_dobj(BakeWalkCtx* ctx, HSD_DObj* dobj)
{
    if (ctx->hide_dobj_count >= ctx->hide_dobj_cap) {
        u32 nc = (ctx->hide_dobj_cap == 0) ? 32u : ctx->hide_dobj_cap * 2u;
        HSD_DObj** arr = realloc(ctx->hide_dobjs, nc * sizeof(HSD_DObj*));
        if (arr == NULL) {
            return false;
        }
        ctx->hide_dobjs = arr;
        ctx->hide_dobj_cap = nc;
    }
    ctx->hide_dobjs[ctx->hide_dobj_count++] = dobj;
    return true;
}

static bool record_clear_jobj(BakeWalkCtx* ctx, HSD_JObj* jobj, u32 clear_mask)
{
    if (clear_mask == 0) {
        return true;
    }
    if (ctx->clear_jobj_count >= ctx->clear_jobj_cap) {
        u32 nc = (ctx->clear_jobj_cap == 0) ? 32u : ctx->clear_jobj_cap * 2u;
        BakePendingClear* arr =
            realloc(ctx->clear_jobjs, nc * sizeof(BakePendingClear));
        if (arr == NULL) {
            return false;
        }
        ctx->clear_jobjs = arr;
        ctx->clear_jobj_cap = nc;
    }
    ctx->clear_jobjs[ctx->clear_jobj_count].jobj = jobj;
    ctx->clear_jobjs[ctx->clear_jobj_count].clear_mask = clear_mask;
    ctx->clear_jobj_count++;
    return true;
}

static void record_unbaked(BakeWalkCtx* ctx, HSD_JObj* jobj, u8 is_subtree,
                           u8 pass_mask)
{
    if (pass_mask == 0) {
        return;
    }
    if (pass_mask & 1u) {
        ctx->has_unbaked[0] = true;
    }
    if (pass_mask & 2u) {
        ctx->has_unbaked[1] = true;
    }
    if (pass_mask & 4u) {
        ctx->has_unbaked[2] = true;
    }
    if (ctx->unbaked_oom) {
        return;
    }
    if (ctx->unbaked_count >= ctx->unbaked_cap) {
        u32 nc = (ctx->unbaked_cap == 0) ? 16u : ctx->unbaked_cap * 2u;
        BakeUnbakedNode* arr =
            realloc(ctx->unbaked, nc * sizeof(BakeUnbakedNode));
        if (arr == NULL) {
            ctx->unbaked_oom = true;
            return;
        }
        ctx->unbaked = arr;
        ctx->unbaked_cap = nc;
    }
    ctx->unbaked[ctx->unbaked_count].jobj = jobj;
    ctx->unbaked[ctx->unbaked_count].is_subtree = is_subtree;
    ctx->unbaked[ctx->unbaked_count].pass_mask = pass_mask;
    ctx->unbaked_count++;
}

static u8 jobj_self_pass_mask(const HSD_JObj* jobj)
{
    u8 m = 0;
    if (jobj->flags & JOBJ_OPA) {
        m |= 1u;
    }
    if (jobj->flags & JOBJ_TEXEDGE) {
        m |= 2u;
    }
    if (jobj->flags & JOBJ_XLU) {
        m |= 4u;
    }
    return m;
}

static u8 jobj_child_root_mask(const HSD_JObj* jobj, u8 active_root_mask)
{
    u8 m = 0;
    if (jobj->flags & JOBJ_ROOT_OPA) {
        m |= 1u;
    }
    if (jobj->flags & JOBJ_ROOT_TEXEDGE) {
        m |= 2u;
    }
    if (jobj->flags & JOBJ_ROOT_XLU) {
        m |= 4u;
    }
    return (u8) (m & active_root_mask);
}

static void walk_and_bake(BakeWalkCtx* ctx, HSD_JObj* jobj, u8 active_root_mask)
{
    HSD_JObj* child;
    bool skip_self = false;
    u8 child_root_mask;

    if (jobj == NULL || ctx->failed) {
        return;
    }
    if (jobj == ctx->excl0 || jobj == ctx->excl1) {
        record_unbaked(ctx, jobj, 1, active_root_mask);
        return;
    }

    HSD_JObjSetupMatrix(jobj);

    if (jobj->flags & JOBJ_INSTANCE) {
        if ((jobj->flags & JOBJ_HIDDEN) == 0) {
            record_unbaked(ctx, jobj, 1, active_root_mask);
        }
        return;
    }

    if ((jobj->flags & (JOBJ_BILLBOARD_FIELD | JOBJ_USER_DEF_MTX |
                        JOBJ_SKELETON | JOBJ_SKELETON_ROOT)) != 0)
    {
        record_unbaked(ctx, jobj, 1, active_root_mask);
        return;
    }
    if (!ctx->world_space && jobj != ctx->root_jobj &&
        jobj->aobj != NULL && jobj->aobj->fobj != NULL)
    {
        record_unbaked(ctx, jobj, 1, active_root_mask);
        return;
    }
    if (ctx->world_space && jobj->aobj != NULL && jobj->aobj->fobj != NULL) {
        if (jobj != ctx->root_jobj) {
            record_unbaked(ctx, jobj, 1, active_root_mask);
            return;
        }
        skip_self = true;
    }

    if (jobj->flags & JOBJ_HIDDEN) {
        skip_self = true;
    }

    if (!union_type_dobj(jobj)) {
        skip_self = true;
    }

    if (skip_self) {
        u8 self_mask = (u8) (active_root_mask & jobj_self_pass_mask(jobj));
        if (union_type_ptcl(jobj) || union_type_dobj(jobj)) {
            record_unbaked(ctx, jobj, 0, self_mask);
        }
    } else {
        u8 node_mask = 0;

        if ((jobj->flags & (JOBJ_OPA | JOBJ_TEXEDGE)) != 0) {
            Mtx node_mtx;
            Mtx nrm_mtx;
            HSD_DObj* dobj;
            bool rem_opa = false;
            bool rem_texedge = false;

            if (ctx->world_space) {
                PSMTXCopy(jobj->mtx, node_mtx);
            } else if (jobj == ctx->root_jobj) {
                PSMTXIdentity(node_mtx);
            } else {
                PSMTXConcat(ctx->inv_root_mtx, jobj->mtx, node_mtx);
            }
            HSD_MtxInverseTranspose(node_mtx, nrm_mtx);

            for (dobj = jobj->u.dobj; dobj != NULL; dobj = dobj->next) {
                bool is_opa;
                bool is_texedge;
                bool is_xlu;
                bool can_bake_dobj = true;
                HSD_PObj* p;

                is_opa = (dobj->flags & (HSD_TRSP_OPA << DOBJ_TRSP_SHIFT)) != 0;
                is_texedge =
                    (dobj->flags & (HSD_TRSP_TEXEDGE << DOBJ_TRSP_SHIFT)) != 0;
                is_xlu = (dobj->flags & (HSD_TRSP_XLU << DOBJ_TRSP_SHIFT)) != 0;
                if (dobj->flags & DOBJ_HIDDEN) {
                    /* Preserve parent JObj pass flags so a DObj hidden at bake
                     * time can still render if stage code unhides it later. */
                    if (is_opa) {
                        rem_opa = true;
                    }
                    if (is_texedge) {
                        rem_texedge = true;
                    }
                    continue;
                }

                if ((!is_opa && !is_texedge) || is_xlu || dobj->mobj == NULL ||
                    ((jobj->flags & JOBJ_SPECULAR) &&
                     (dobj->mobj->rendermode & RENDER_SPECULAR)) ||
                    mobj_uses_excluded_tobj(dobj->mobj, ctx->excl_tobj))
                {
                    can_bake_dobj = false;
                } else {
                    for (p = dobj->pobj; p != NULL; p = p->next) {
                        BakeVtxLayout layout;
                        if (!analyze_pobj_layout(p, &layout)) {
                            can_bake_dobj = false;
                            break;
                        }
                    }
                }

                if (!can_bake_dobj) {
                    if (is_opa) {
                        rem_opa = true;
                    }
                    if (is_texedge) {
                        rem_texedge = true;
                    }
                    continue;
                }

                for (p = dobj->pobj; p != NULL; p = p->next) {
                    BakeBucketKey key;
                    u32 cull_bits = p->flags & (POBJ_CULLFRONT | POBJ_CULLBACK);
                    memset(&key, 0, sizeof(key));
                    if (!analyze_pobj_layout(p, &key.layout)) {
                        continue;
                    }
                    key.pass = is_opa ? 0 : 1;
                    key.cull_mode = (cull_bits == POBJ_CULLFRONT)
                                        ? GX_CULL_FRONT
                                        : (cull_bits == POBJ_CULLBACK)
                                              ? GX_CULL_BACK
                                              : GX_CULL_NONE;
                    key.has_render_shadow =
                        (ctx->gp->x10_flags.b5 != 0 &&
                         (dobj->mobj->rendermode & RENDER_SHADOW) != 0)
                            ? 1
                            : 0;
                    key.has_nrm_texmtx =
                        mobj_has_nrm_texmtx(dobj->mobj) ? 1 : 0;
                    if (key.has_render_shadow) {
                        u32 ybits = 0;
                        f32 jy = jobj->mtx[1][3];
                        memcpy(&ybits, &jy, sizeof(ybits));
                        key.shadow_tier = ybits;
                    }
                    key.mobj = dobj->mobj;

                    if (!bake_pobj_into_builder(
                            ctx->bb, p, &key,
                            key.has_render_shadow ? jobj : NULL, node_mtx,
                            nrm_mtx))
                    {
                        ctx->failed = true;
                        return;
                    }
                }

                /* Defer hiding baked DObj until MEM1/alloc succeeds. */
                if (!record_hide_dobj(ctx, dobj)) {
                    ctx->failed = true;
                    return;
                }
            }

            {
                u32 clear_mask = 0;
                if (!rem_opa) {
                    clear_mask |= JOBJ_OPA;
                } else if (active_root_mask & 1u) {
                    node_mask |= 1u;
                }
                if (!rem_texedge) {
                    clear_mask |= JOBJ_TEXEDGE;
                } else if (active_root_mask & 2u) {
                    node_mask |= 2u;
                }
                if (!record_clear_jobj(ctx, jobj, clear_mask)) {
                    ctx->failed = true;
                    return;
                }
            }
        }

        if ((active_root_mask & 4u) && (jobj->flags & JOBJ_XLU)) {
            node_mask |= 4u;
        }
        record_unbaked(ctx, jobj, 0, node_mask);
    }

    child_root_mask = jobj_child_root_mask(jobj, active_root_mask);
    if (child_root_mask != 0) {
        for (child = jobj->child; child != NULL; child = child->next) {
            walk_and_bake(ctx, child, child_root_mask);
            if (ctx->failed) {
                return;
            }
        }
    }
}

static int cmp_builder_bucket(const void* a, const void* b)
{
    const BakeBuilderBucket* ba = (const BakeBuilderBucket*) a;
    const BakeBuilderBucket* bb = (const BakeBuilderBucket*) b;
    if (ba->key.pass != bb->key.pass) {
        return (int) ba->key.pass - (int) bb->key.pass;
    }
    if (ba->key.has_render_shadow != bb->key.has_render_shadow) {
        return (int) ba->key.has_render_shadow - (int) bb->key.has_render_shadow;
    }
    if (ba->key.shadow_tier != bb->key.shadow_tier) {
        return (ba->key.shadow_tier < bb->key.shadow_tier) ? -1 : 1;
    }
    if (ba->key.mobj != bb->key.mobj) {
        return ((uintptr_t) ba->key.mobj < (uintptr_t) bb->key.mobj) ? -1 : 1;
    }
    if (ba->key.cull_mode != bb->key.cull_mode) {
        return (int) ba->key.cull_mode - (int) bb->key.cull_mode;
    }
    return memcmp(&ba->key.layout, &bb->key.layout, sizeof(BakeVtxLayout));
}

static u32 build_dl_size(u32 idx_count, u32 attr_count)
{
    u32 chunks = (idx_count + BAKE_DL_CHUNK_VERTS - 1u) / BAKE_DL_CHUNK_VERTS;
    u32 raw = chunks * 3u + idx_count * attr_count * 2u;
    return (raw + 31u) & ~31u;
}

static void fill_dl_bytes(const BakeBuilderBucket* src, u8* dl, u32 dl_bytes)
{
    u32 pos = 0;
    u32 off = 0;
    u32 attr_count = src->key.layout.attr_count;
    while (pos < src->idx_count) {
        u32 chunk = src->idx_count - pos;
        u32 i;
        if (chunk > BAKE_DL_CHUNK_VERTS) {
            chunk = BAKE_DL_CHUNK_VERTS;
        }
        dl[off++] = (u8) (GX_TRIANGLES | GX_VTXFMT0);
        dl[off++] = (u8) (chunk >> 8);
        dl[off++] = (u8) (chunk & 0xFFu);
        for (i = 0; i < chunk; i++) {
            u16 idx = src->indices[pos + i];
            u8 hi = (u8) (idx >> 8);
            u8 lo = (u8) (idx & 0xFFu);
            u32 a;
            for (a = 0; a < attr_count; a++) {
                dl[off++] = hi;
                dl[off++] = lo;
            }
        }
        pos += chunk;
    }
    if (off < dl_bytes) {
        memset(dl + off, GX_NOP, dl_bytes - off);
    }
}

static void free_builder(BakeBuilder* bb)
{
    u32 i;
    for (i = 0; i < bb->count; i++) {
        free(bb->buckets[i].vtx_data);
        free(bb->buckets[i].indices);
        free(bb->buckets[i].ht);
    }
    free(bb->buckets);
    bb->buckets = NULL;
    bb->count = 0;
    bb->cap = 0;
}

static void grStaticBake_TryBake(BakedStageGObj* slot, HSD_GObj* gobj)
{
    Ground* gp;
    HSD_JObj* root_jobj;
    HSD_JObj* excl0 = NULL;
    HSD_JObj* excl1 = NULL;
    HSD_TObj* excl_tobj = NULL;
    bool world_space = true;
    BakeWalkCtx ctx;
    BakeBuilder bb;
    u32 total_mem1 = 0;
    u32 i;
    s32 free_heap;

    if (slot == NULL || gobj == NULL || slot->baked) {
        return;
    }
    gp = GET_GROUND(gobj);
    root_jobj = GET_JOBJ(gobj);
    slot->attempted = true;
    if (!grStaticBake_IsEligible(gobj, gp, &world_space, &excl0, &excl1,
                                 &excl_tobj))
    {
        return;
    }

    memset(&bb, 0, sizeof(bb));
    memset(&ctx, 0, sizeof(ctx));
    ctx.gp = gp;
    ctx.root_jobj = root_jobj;
    ctx.excl0 = excl0;
    ctx.excl1 = excl1;
    ctx.excl_tobj = excl_tobj;
    ctx.world_space = world_space;
    ctx.bb = &bb;

    HSD_JObjSetupMatrix(root_jobj);
    if (!world_space) {
        PSMTXInverse(root_jobj->mtx, ctx.inv_root_mtx);
    }

    /* walk_and_bake records pending DObj/JObj flag mutations without mutating
     * live stage geometry until MEM1 checks and all allocations succeed. */
    walk_and_bake(&ctx, root_jobj, 0x7u);
    if (ctx.failed || bb.count == 0) {
        free(ctx.unbaked);
        free(ctx.hide_dobjs);
        free(ctx.clear_jobjs);
        free_builder(&bb);
        return;
    }

    for (i = 0; i < bb.count; i++) {
        u32 vbytes =
            (bb.buckets[i].vtx_count * bb.buckets[i].key.layout.stride + 31u) &
            ~31u;
        u32 dbytes = build_dl_size(bb.buckets[i].idx_count,
                                   bb.buckets[i].key.layout.attr_count);
        total_mem1 += vbytes + dbytes + 64u;
    }

    free_heap = OSCheckHeap(HSD_GetHeap());
    if (free_heap >= 0 && (u32) free_heap < total_mem1 + 512u * 1024u) {
        free(ctx.unbaked);
        free(ctx.hide_dobjs);
        free(ctx.clear_jobjs);
        free_builder(&bb);
        return;
    }

    qsort(bb.buckets, bb.count, sizeof(BakeBuilderBucket), cmp_builder_bucket);

    for (i = 0; i < bb.count; i++) {
        int pass = bb.buckets[i].key.pass;
        slot->bucket_count[pass]++;
    }
    for (i = 0; i < 2; i++) {
        if (slot->bucket_count[i] > 0) {
            slot->buckets[i] =
                calloc(slot->bucket_count[i], sizeof(BakeBucket));
            if (slot->buckets[i] == NULL) {
                free(slot->buckets[0]);
                free(slot->buckets[1]);
                slot->buckets[0] = slot->buckets[1] = NULL;
                slot->bucket_count[0] = slot->bucket_count[1] = 0;
                free(ctx.unbaked);
                free(ctx.hide_dobjs);
                free(ctx.clear_jobjs);
                free_builder(&bb);
                return;
            }
        }
    }

    {
        u32 idx_in_pass[2] = { 0, 0 };
        bool alloc_ok = true;
        for (i = 0; i < bb.count; i++) {
            BakeBuilderBucket* src = &bb.buckets[i];
            int pass = src->key.pass;
            BakeBucket* dst = &slot->buckets[pass][idx_in_pass[pass]++];
            u32 vbytes =
                (src->vtx_count * src->key.layout.stride + 31u) & ~31u;
            u32 dbytes =
                build_dl_size(src->idx_count, src->key.layout.attr_count);

            dst->key = src->key;
            dst->shadow_ref_jobj = src->shadow_ref_jobj;
            dst->vtx_count = src->vtx_count;
            dst->vtx_bytes = vbytes;
            dst->dl_bytes = dbytes;
            dst->vtx_buf = HSD_MemAlloc((ssize_t) vbytes);
            dst->dl_buf = HSD_MemAlloc((ssize_t) dbytes);
            if (dst->vtx_buf == NULL || dst->dl_buf == NULL) {
                alloc_ok = false;
                break;
            }

            memcpy(dst->vtx_buf, src->vtx_data,
                   src->vtx_count * src->key.layout.stride);
            if (src->vtx_count * src->key.layout.stride < vbytes) {
                memset(dst->vtx_buf + src->vtx_count * src->key.layout.stride,
                       0, vbytes - src->vtx_count * src->key.layout.stride);
            }
            fill_dl_bytes(src, dst->dl_buf, dbytes);

            DCStoreRange(dst->vtx_buf, vbytes);
            DCStoreRange(dst->dl_buf, dbytes);
        }
        if (!alloc_ok) {
            int p;
            for (p = 0; p < 2; p++) {
                u32 b;
                for (b = 0; b < slot->bucket_count[p]; b++) {
                    BakeBucket* bk = &slot->buckets[p][b];
                    if (bk->vtx_buf != NULL) {
                        HSD_Free(bk->vtx_buf);
                    }
                    if (bk->dl_buf != NULL) {
                        HSD_Free(bk->dl_buf);
                    }
                }
                free(slot->buckets[p]);
                slot->buckets[p] = NULL;
                slot->bucket_count[p] = 0;
            }
            free(ctx.unbaked);
            free(ctx.hide_dobjs);
            free(ctx.clear_jobjs);
            free_builder(&bb);
            return;
        }
    }

    for (i = 0; i < ctx.hide_dobj_count; i++) {
        ctx.hide_dobjs[i]->flags |= DOBJ_HIDDEN;
    }
    for (i = 0; i < ctx.clear_jobj_count; i++) {
        ctx.clear_jobjs[i].jobj->flags &= ~ctx.clear_jobjs[i].clear_mask;
    }
    free(ctx.hide_dobjs);
    free(ctx.clear_jobjs);

    slot->world_space = world_space;
    slot->has_unbaked[0] = ctx.has_unbaked[0];
    slot->has_unbaked[1] = ctx.has_unbaked[1];
    slot->has_unbaked[2] = ctx.has_unbaked[2];
    if (!ctx.unbaked_oom) {
        slot->unbaked = ctx.unbaked;
        slot->unbaked_count = ctx.unbaked_count;
        slot->unbaked_valid = true;
    } else {
        free(ctx.unbaked);
        slot->unbaked = NULL;
        slot->unbaked_count = 0;
        slot->unbaked_valid = false;
    }
    slot->baked = true;
    free_builder(&bb);
}

extern void gxglue_wait_fe_idle(void) __attribute__((weak));

u32 grStaticBake_GetLiveSlotCount(void)
{
    return s_baked_slot_count;
}

#define BAKE_PENDING_FREE_CAP 128u
static u32 s_pending_free[BAKE_PENDING_FREE_CAP];
static u32 s_pending_free_head = 0;
static u32 s_pending_free_count = 0;

static bool bake_try_emit_free_native_handle(u32 handle, bool allow_flush,
                                             bool* had_native,
                                             u32* freed_handles)
{
    uint32_t tok = 0;
    HsdNativeBufFreePkt* pkt;

    if (handle == 0) {
        return true;
    }
    if (!hsd_native_p2_active() || __PortGXHsdnAlloc == NULL ||
        __PortGXHsdnEmit == NULL)
    {
        return false;
    }
    pkt = (HsdNativeBufFreePkt*) __PortGXHsdnAlloc(sizeof(HsdNativeBufFreePkt),
                                                   &tok);
    if (pkt == NULL && allow_flush) {
        GXFlush();
        pkt = (HsdNativeBufFreePkt*) __PortGXHsdnAlloc(
            sizeof(HsdNativeBufFreePkt), &tok);
    }
    if (pkt == NULL) {
        return false;
    }
    pkt->hdr.tag = HSDN_BUF_FREE;
    pkt->hdr.flags = 0;
    pkt->hdr.bytes = (uint16_t) sizeof(HsdNativeBufFreePkt);
    pkt->buf_handle = handle;
    __PortGXHsdnEmit(tok);
    if (had_native != NULL) {
        *had_native = true;
    }
    if (freed_handles != NULL) {
        (*freed_handles)++;
    }
    if (__PortGXHsdnFreeBufHandle != NULL) {
        __PortGXHsdnFreeBufHandle(handle);
    }
    return true;
}

static void bake_queue_pending_free(u32 handle)
{
    u32 tail;
    if (handle == 0 || s_pending_free_count >= BAKE_PENDING_FREE_CAP) {
        return;
    }
    tail = (s_pending_free_head + s_pending_free_count) %
           BAKE_PENDING_FREE_CAP;
    s_pending_free[tail] = handle;
    s_pending_free_count++;
}

static void bake_drain_pending_frees(bool allow_flush, bool* had_native,
                                     u32* freed_handles)
{
    while (s_pending_free_count > 0) {
        u32 handle = s_pending_free[s_pending_free_head];
        if (!bake_try_emit_free_native_handle(handle, allow_flush, had_native,
                                              freed_handles))
        {
            break;
        }
        s_pending_free_head =
            (s_pending_free_head + 1u) % BAKE_PENDING_FREE_CAP;
        s_pending_free_count--;
    }
}

static void bake_free_native_handle(u32 handle, bool* had_native,
                                    u32* freed_handles)
{
    if (handle == 0) {
        return;
    }
    if (s_pending_free_count > 0) {
        bake_drain_pending_frees(true, had_native, freed_handles);
    }
    if (s_pending_free_count == 0 &&
        bake_try_emit_free_native_handle(handle, true, had_native,
                                         freed_handles))
    {
        return;
    }
    bake_queue_pending_free(handle);
}

void grStaticBake_ResetAll(void)
{
    static int s_reset_log = -1;
    int i;
    bool had_native = false;
    u32 freed_slots = 0;
    u32 freed_handles = 0;

    if (s_pending_free_count > 0) {
        bake_drain_pending_frees(true, &had_native, &freed_handles);
    }

    for (i = 0; i < BAKE_MAX_GOBJS; i++) {
        if (s_baked[i].gobj != NULL || s_baked[i].buckets[0] != NULL ||
            s_baked[i].buckets[1] != NULL || s_baked[i].unbaked != NULL)
        {
            int p;
            freed_slots++;
            for (p = 0; p < 2; p++) {
                u32 b;
                for (b = 0; b < s_baked[i].bucket_count[p]; b++) {
                    BakeBucket* bk = &s_baked[i].buckets[p][b];
                    if (bk->buf_handle != 0) {
                        bake_free_native_handle(bk->buf_handle, &had_native,
                                                &freed_handles);
                        bk->buf_handle = 0;
                    }
                }
                /* Do NOT HSD_Free vtx_buf/dl_buf: the scene heap is gone or
                 * about to be destroyed by lbHeap_80015900. */
                free(s_baked[i].buckets[p]);
            }
            free(s_baked[i].unbaked);
            memset(&s_baked[i], 0, sizeof(s_baked[i]));
        }
    }
    s_baked_slot_count = 0;
    grStaticBake_ReadSwitch();
    s_bake_gen++;
    if (s_bake_gen == 0) {
        s_bake_gen = 1;
    }
    if (had_native || (s_pending_free_count > 0 && hsd_native_p2_active())) {
        GXFlush();
        if (gxglue_wait_fe_idle != NULL) {
            gxglue_wait_fe_idle();
        }
        if (s_pending_free_count > 0) {
            bool retried = false;
            bake_drain_pending_frees(true, &retried, &freed_handles);
            if (retried) {
                GXFlush();
                if (gxglue_wait_fe_idle != NULL) {
                    gxglue_wait_fe_idle();
                }
            }
        }
    }

    if (s_reset_log < 0) {
        const char* e = getenv("MELEE_HSDN_RESET_LOG");
        s_reset_log = (e != NULL && e[0] != '\0' && e[0] != '0') ? 1 : 0;
    }
    if (s_reset_log && freed_slots > 0) {
        OSReport("[grStaticBake] reset all: freed slots=%u handles=%u rem=%u\n",
                 freed_slots, freed_handles, s_baked_slot_count);
    }
}

void grStaticBake_OnStageStart(void)
{
    int i;
    /* This runs at "GO!" (gmvs.c fn_8016B7F8), when the stage has been drawn, and so baked, since the first picture of the match. The bakes stay:
     * dropping them here lost the meshes for good, because the shapes they replace are marked hidden and a second bake finds nothing left to take.
     * Slots of an earlier stage are gone already (Ground_801BFFB0, lbHeap_80015900) and a map object that goes frees its own (grStaticBake_FreeGObj). */
    if (!grStaticBake_Enabled()) {
        return;
    }
    for (i = 0; i < 11; i++) {
        HSD_GObj* gobj = Ground_GetMapGObj(i);
        if (gobj != NULL && gobj->hsd_obj != NULL) {
            Ground* gp = GET_GROUND(gobj);
            bool ws = true;
            HSD_JObj *e0 = NULL, *e1 = NULL;
            HSD_TObj* et = NULL;
            if (grStaticBake_IsEligible(gobj, gp, &ws, &e0, &e1, &et)) {
                BakedStageGObj* slot = grStaticBake_FindOrAllocSlot(gobj);
                if (slot != NULL && !slot->attempted) {
                    grStaticBake_TryBake(slot, gobj);
                }
            }
        }
    }
}

void grStaticBake_FreeGObj(HSD_GObj* gobj)
{
    int i;
    if (gobj == NULL) {
        return;
    }
    for (i = 0; i < BAKE_MAX_GOBJS; i++) {
        if (s_baked[i].gobj == gobj && s_baked[i].gen == s_bake_gen) {
            int p;
            bool had_native = false;
            for (p = 0; p < 2; p++) {
                u32 b;
                for (b = 0; b < s_baked[i].bucket_count[p]; b++) {
                    BakeBucket* bk = &s_baked[i].buckets[p][b];
                    if (bk->buf_handle != 0) {
                        bake_free_native_handle(bk->buf_handle, &had_native,
                                                NULL);
                        bk->buf_handle = 0;
                    }
                }
            }
            if (had_native) {
                GXFlush();
                if (gxglue_wait_fe_idle != NULL) {
                    gxglue_wait_fe_idle();
                }
            }
            for (p = 0; p < 2; p++) {
                u32 b;
                for (b = 0; b < s_baked[i].bucket_count[p]; b++) {
                    BakeBucket* bk = &s_baked[i].buckets[p][b];
                    if (bk->vtx_buf != NULL) {
                        HSD_Free(bk->vtx_buf);
                    }
                    if (bk->dl_buf != NULL) {
                        HSD_Free(bk->dl_buf);
                    }
                }
                free(s_baked[i].buckets[p]);
            }
            free(s_baked[i].unbaked);
            memset(&s_baked[i], 0, sizeof(s_baked[i]));
            if (s_baked_slot_count > 0) {
                s_baked_slot_count--;
            }
            return;
        }
    }
}

bool grStaticBake_HasUnbaked(HSD_GObj* gobj, intptr_t code)
{
    int i;
    if (gobj == NULL || code < 0 || code > 2) {
        return true;
    }
    for (i = 0; i < BAKE_MAX_GOBJS; i++) {
        if (s_baked[i].gobj == gobj && s_baked[i].gen == s_bake_gen) {
            if (!s_baked[i].baked) {
                return true;
            }
            return s_baked[i].has_unbaked[code];
        }
    }
    return true;
}

bool grStaticBake_GetUnbaked(HSD_GObj* gobj, intptr_t code,
                             const BakeUnbakedNode** out_nodes, u32* out_count)
{
    int i;
    if (gobj == NULL || out_nodes == NULL || out_count == NULL || code < 0 ||
        code > 2)
    {
        return false;
    }
    for (i = 0; i < BAKE_MAX_GOBJS; i++) {
        if (s_baked[i].gobj == gobj && s_baked[i].gen == s_bake_gen) {
            if (!s_baked[i].baked || !s_baked[i].unbaked_valid) {
                return false;
            }
            *out_nodes = s_baked[i].unbaked;
            *out_count = s_baked[i].unbaked_count;
            return true;
        }
    }
    return false;
}

static void bind_bucket_vtx_desc(const BakeVtxLayout* layout)
{
    int i;
    GXClearVtxDesc();
    GXSetVtxDesc(GX_VA_POS, GX_INDEX16);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);

    if (layout->has_nrm == 1) {
        GXSetVtxDesc(GX_VA_NRM, GX_INDEX16);
        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, layout->nrm_comp_cnt, GX_F32, 0);
    } else if (layout->has_nrm == 2) {
        GXSetVtxDesc(GX_VA_NBT, GX_INDEX16);
        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_NBT, layout->nrm_comp_cnt, GX_F32, 0);
    }
    if (layout->has_clr0) {
        GXSetVtxDesc(GX_VA_CLR0, GX_INDEX16);
        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    }
    if (layout->has_clr1) {
        GXSetVtxDesc(GX_VA_CLR1, GX_INDEX16);
        GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR1, GX_CLR_RGBA, GX_RGBA8, 0);
    }
    for (i = 0; i < 8; i++) {
        if (layout->tex_mask & (1u << i)) {
            GXAttr attr = (GXAttr) (GX_VA_TEX0 + i);
            GXCompCnt cnt =
                (layout->tex_st_mask & (1u << i)) ? GX_TEX_ST : GX_TEX_S;
            GXSetVtxDesc(attr, GX_INDEX16);
            GXSetVtxAttrFmt(GX_VTXFMT0, attr, cnt, GX_F32, 0);
        }
    }
}

static void bind_bucket_arrays(const BakeBucket* bk)
{
    const BakeVtxLayout* layout = &bk->key.layout;
    u32 stride = layout->stride;
    u32 off = 0;
    int i;

    GXSETARRAY(GX_VA_POS, bk->vtx_buf + off, bk->vtx_bytes - off, (u8) stride,
               true);
    off += 12;
    if (layout->has_nrm == 1) {
        GXSETARRAY(GX_VA_NRM, bk->vtx_buf + off, bk->vtx_bytes - off,
                   (u8) stride, true);
        off += 12;
    } else if (layout->has_nrm == 2) {
        GXSETARRAY(GX_VA_NBT, bk->vtx_buf + off, bk->vtx_bytes - off,
                   (u8) stride, true);
        off += 36;
    }
    if (layout->has_clr0) {
        GXSETARRAY(GX_VA_CLR0, bk->vtx_buf + off, bk->vtx_bytes - off,
                   (u8) stride, true);
        off += 4;
    }
    if (layout->has_clr1) {
        GXSETARRAY(GX_VA_CLR1, bk->vtx_buf + off, bk->vtx_bytes - off,
                   (u8) stride, true);
        off += 4;
    }
    for (i = 0; i < 8; i++) {
        if (layout->tex_mask & (1u << i)) {
            GXAttr attr = (GXAttr) (GX_VA_TEX0 + i);
            u32 sz = (layout->tex_st_mask & (1u << i)) ? 8u : 4u;
            GXSETARRAY(attr, bk->vtx_buf + off, bk->vtx_bytes - off,
                       (u8) stride, true);
            off += sz;
        }
    }
}

static u32 bake_ensure_native_buf(BakeBucket* bk)
{
    const BakeVtxLayout* layout = &bk->key.layout;
    u32 stride = layout->stride;
    u32 off = 0;
    HsdNativeAttrDesc attrs[HSDN_MAX_POBJ_ATTRS];
    u32 n_attrs = 0;
    u8 has_nbt = 0;
    u8 has_nrm = 0;
    int i;
    u32 h;
    u32 total_bytes;
    u32 tok = 0;
    HsdNativeBufUploadPkt* pkt;

    if (bk == NULL) {
        return 0;
    }
    if (bk->buf_handle != 0) {
        return bk->buf_handle;
    }
    if (bk->native_uncacheable) {
        return 0;
    }
    if (bk->vtx_buf == NULL || bk->vtx_bytes == 0 || bk->dl_buf == NULL ||
        bk->dl_bytes == 0 || bk->vtx_count == 0 ||
        __PortGXHsdnAllocBufHandle == NULL || __PortGXHsdnAlloc == NULL ||
        __PortGXHsdnEmit == NULL)
    {
        bk->native_uncacheable = 1;
        return 0;
    }

#define BAKE_ADD_ATTR(gx_attr, gx_cnt, gx_type, sz_bytes)              \
    do {                                                               \
        HsdNativeAttrDesc* a;                                          \
        if (n_attrs >= HSDN_MAX_POBJ_ATTRS) {                          \
            bk->native_uncacheable = 1;                                \
            return 0;                                                  \
        }                                                              \
        a = &attrs[n_attrs++];                                         \
        a->data_ptr = (uint64_t) (uintptr_t) (bk->vtx_buf + off);      \
        a->array_bytes = bk->vtx_bytes - off;                          \
        a->attr = (uint8_t) (gx_attr);                                 \
        a->attr_type = GX_INDEX16;                                     \
        a->comp_cnt = (uint8_t) (gx_cnt);                              \
        a->comp_type = (uint8_t) (gx_type);                            \
        a->frac = 0;                                                   \
        a->stride = (uint8_t) stride;                                  \
        a->is_le = 1;                                                  \
        a->pad = 0;                                                    \
        off += (sz_bytes);                                             \
    } while (0)

    BAKE_ADD_ATTR(GX_VA_POS, GX_POS_XYZ, GX_F32, 12u);
    if (layout->has_nrm == 1) {
        BAKE_ADD_ATTR(GX_VA_NRM, layout->nrm_comp_cnt, GX_F32, 12u);
        has_nrm = 1;
    } else if (layout->has_nrm == 2) {
        BAKE_ADD_ATTR(GX_VA_NBT, GX_NRM_NBT, GX_F32, 36u);
        has_nbt = 1;
        has_nrm = 1;
    }
    if (layout->has_clr0) {
        BAKE_ADD_ATTR(GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 4u);
    }
    if (layout->has_clr1) {
        BAKE_ADD_ATTR(GX_VA_CLR1, GX_CLR_RGBA, GX_RGBA8, 4u);
    }
    for (i = 0; i < 8; i++) {
        if (layout->tex_mask & (1u << i)) {
            u32 sz = (layout->tex_st_mask & (1u << i)) ? 8u : 4u;
            GXCompCnt cnt =
                (layout->tex_st_mask & (1u << i)) ? GX_TEX_ST : GX_TEX_S;
            BAKE_ADD_ATTR((GXAttr) (GX_VA_TEX0 + i), cnt, GX_F32, sz);
        }
    }
#undef BAKE_ADD_ATTR

    h = __PortGXHsdnAllocBufHandle();
    if (h == 0) {
        return 0;
    }
    total_bytes = (u32) sizeof(HsdNativeBufUploadPkt) +
                  n_attrs * (u32) sizeof(HsdNativeAttrDesc);
    pkt = (HsdNativeBufUploadPkt*) __PortGXHsdnAlloc(total_bytes, &tok);
    if (pkt == NULL) {
        if (__PortGXHsdnFreeBufHandle != NULL) {
            __PortGXHsdnFreeBufHandle(h);
        }
        return 0;
    }
    pkt->hdr.tag = HSDN_BUF_UPLOAD;
    pkt->hdr.flags = 0;
    pkt->hdr.bytes = (uint16_t) total_bytes;
    pkt->buf_handle = h;
    pkt->dl_ptr = (uint64_t) (uintptr_t) bk->dl_buf;
    pkt->dl_bytes = bk->dl_bytes;
    pkt->vcd_mtx_mask = 0;
    pkt->n_attrs = (uint8_t) n_attrs;
    pkt->max_mtx_row = 0;
    pkt->has_nbt = has_nbt;
    pkt->has_nrm = has_nrm;
    pkt->pad[0] = pkt->pad[1] = 0;
    memcpy(pkt + 1, attrs, (size_t) n_attrs * sizeof(HsdNativeAttrDesc));
    __PortGXHsdnEmit(tok);

    bk->buf_handle = h;
    return h;
}

bool grStaticBake_Draw(HSD_GObj* gobj, intptr_t code, bool* shadow_synced)
{
    Ground* gp;
    BakedStageGObj* slot;
    bool ws;
    HSD_JObj *e0, *e1;
    HSD_TObj* et;
    u32 pass;
    u32 count;
    u32 i;
    HSD_CObj* cobj;
    MtxPtr vmtx;
    Mtx pmtx;
    Mtx nrm_mtx;
    HSD_MObj* cur_mobj = NULL;
    BakeVtxLayout cur_layout;
    bool have_layout = false;
    u8* cur_vtx_buf = NULL;
    u32 cur_shadow_tier = 0;
    bool have_shadow_tier = false;
    bool use_native;

    if (s_pending_free_count > 0) {
        bake_drain_pending_frees(false, NULL, NULL);
    }

    if (gobj == NULL || !grStaticBake_Enabled()) {
        return false;
    }
    gp = GET_GROUND(gobj);
    if (!grStaticBake_IsEligible(gobj, gp, &ws, &e0, &e1, &et)) {
        return false;
    }
    slot = grStaticBake_FindOrAllocSlot(gobj);
    if (slot == NULL) {
        return false;
    }
    if (!slot->attempted) {
        grStaticBake_TryBake(slot, gobj);
    }
    if (!slot->baked) {
        return false;
    }
    if (code != 0 && code != 1) {
        return true;
    }
    pass = (u32) code;
    count = slot->bucket_count[pass];
    if (count == 0) {
        return true;
    }

    cobj = HSD_CObjGetCurrent();
    if (cobj == NULL) {
        return true;
    }
    vmtx = HSD_CObjGetViewingMtxPtrDirect(cobj);
    if (slot->world_space) {
        PSMTXCopy(vmtx, pmtx);
    } else {
        HSD_JObj* root_jobj = GET_JOBJ(gobj);
        if (root_jobj == NULL) {
            return true;
        }
        HSD_JObjSetupMatrix(root_jobj);
        PSMTXConcat(vmtx, root_jobj->mtx, pmtx);
    }
    HSD_MtxInverseTranspose(pmtx, nrm_mtx);

    if (gp->x10_flags.b5 == 0 && (shadow_synced == NULL || !*shadow_synced) &&
        HSD_GObjPLinkHead != NULL)
    {
        HSD_GObj* fighter;
        for (fighter = HSD_GObjPLinkHead[HSD_GOBJ_PLINK_FIGHTER];
             fighter != NULL; fighter = fighter->next)
        {
            LbShadow* shadow = ftLib_GetShadow(fighter);
            if (shadow == NULL) {
                continue;
            }
            shadow->x0_b4 = 0;
            lbShadow_8000EEE0(fighter);
        }
        if (shadow_synced != NULL) {
            *shadow_synced = true;
        }
    }

    use_native = hsd_native_p2_active() && grStaticBake_NativeEnabled();
    if (use_native) {
        extern uint8_t g_hsdn_dobj_cacheable;
        uint8_t prev_cacheable = g_hsdn_dobj_cacheable;
        float rigid_mtx[21];
        bool raw_mtx_loaded = false;
        bool raw_texmtx_loaded = false;
        bool used_raw_gx = false;

        g_hsdn_dobj_cacheable = 1;
        hsd_MObjFlushUnset();

        memcpy(rigid_mtx, pmtx, 12 * sizeof(float));
        rigid_mtx[12] = nrm_mtx[0][0];
        rigid_mtx[13] = nrm_mtx[0][1];
        rigid_mtx[14] = nrm_mtx[0][2];
        rigid_mtx[15] = nrm_mtx[1][0];
        rigid_mtx[16] = nrm_mtx[1][1];
        rigid_mtx[17] = nrm_mtx[1][2];
        rigid_mtx[18] = nrm_mtx[2][0];
        rigid_mtx[19] = nrm_mtx[2][1];
        rigid_mtx[20] = nrm_mtx[2][2];

        for (i = 0; i < count; i++) {
            BakeBucket* bk = &slot->buckets[pass][i];
            u32 buf_h;

            if (gp->x10_flags.b5 != 0 && bk->key.has_render_shadow &&
                bk->shadow_ref_jobj != NULL && HSD_GObjPLinkHead != NULL &&
                (!have_shadow_tier || cur_shadow_tier != bk->key.shadow_tier))
            {
                HSD_GObj* cur;
                Vec3 fighter_pos;
                bool changed = false;
                for (cur = HSD_GObjPLinkHead[HSD_GOBJ_PLINK_FIGHTER]; cur != NULL;
                     cur = cur->next)
                {
                    LbShadow* shadow = ftLib_GetShadow(cur);
                    bool want_b4;
                    if (shadow == NULL) {
                        continue;
                    }
                    ftLib_GetPos(cur, &fighter_pos);
                    want_b4 = !(Camera_80030B24() ||
                                (stage_info.on_check_shadow_render != NULL &&
                                 stage_info.on_check_shadow_render(
                                     &fighter_pos, -1, bk->shadow_ref_jobj)));
                    if (shadow->x0_b4 != want_b4) {
                        shadow->x0_b4 = want_b4;
                        changed = true;
                    }
                }
                if (shadow_synced == NULL || !*shadow_synced || changed) {
                    lbShadow_8000EFEC();
                    if (shadow_synced != NULL) {
                        *shadow_synced = true;
                    }
                }
                cur_shadow_tier = bk->key.shadow_tier;
                have_shadow_tier = true;
            }

            if (bk->key.mobj != cur_mobj) {
                if (cur_mobj != NULL) {
                    HSD_MObjUnset(cur_mobj, 0);
                }
                cur_mobj = bk->key.mobj;
                HSD_MObjSetCurrent(cur_mobj);
                HSD_MObjSetup(cur_mobj, 0);
                raw_texmtx_loaded = false;
            }

            buf_h = bake_ensure_native_buf(bk);
            if (buf_h != 0 && g_hsdn_active_mc != NULL &&
                __PortGXHsdnAlloc != NULL && __PortGXHsdnEmit != NULL)
            {
                uint8_t has_nrm_tex = (uint8_t) ((g_hsdn_active_mc->has_nrm_tex ||
                                                  bk->key.has_nrm_texmtx) ? 1 : 0);
                uint8_t has_nrm = (uint8_t) ((bk->key.layout.has_nrm != 0 ||
                                              has_nrm_tex) ? 1 : 0);
                uint32_t n_floats = 12u + (has_nrm ? 9u : 0u);
                uint32_t total_bytes = (uint32_t) sizeof(HsdNativeDrawPobjPkt) +
                                       n_floats * (uint32_t) sizeof(float);
                uint32_t tok = 0;
                HsdNativeDrawPobjPkt* pkt =
                    (HsdNativeDrawPobjPkt*) __PortGXHsdnAlloc(total_bytes, &tok);
                if (pkt != NULL) {
                    pkt->hdr.tag = HSDN_DRAW_POBJ;
                    pkt->hdr.flags = (uint8_t) (
                        (has_nrm ? HSDN_DRAW_FLAG_HAS_NRM : 0) |
                        (has_nrm_tex ? HSDN_DRAW_FLAG_HAS_NRM_TEX : 0));
                    pkt->hdr.bytes = (uint16_t) total_bytes;
                    pkt->mobj_handle = g_hsdn_active_mc->mobj_handle;
                    pkt->buf_handle = buf_h;
                    pkt->cull = bk->key.cull_mode;
                    pkt->mtx_mode = HSDN_MTX_RIGID;
                    pkt->pal_count = 1;
                    pkt->pad = 0;
                    memcpy(pkt + 1, rigid_mtx, n_floats * sizeof(float));
                    __PortGXHsdnEmit(tok);
                    g_hsdn_need_raw_sync = 1;
                    continue;
                }
                HSD_MObjNativeMaterializeRaw(g_hsdn_active_mobj, 0);
                raw_texmtx_loaded = false;
            }

            if (g_hsdn_active_mc != NULL) {
                HSD_MObjNativeMaterializeRaw(g_hsdn_active_mobj, 0);
                raw_texmtx_loaded = false;
            }
            if (!raw_mtx_loaded) {
                GXSetCurrentMtx(GX_PNMTX0);
                GXLoadPosMtxImm(pmtx, GX_PNMTX0);
                GXLoadNrmMtxImm(nrm_mtx, GX_PNMTX0);
                raw_mtx_loaded = true;
            }
            if (bk->key.has_nrm_texmtx && !raw_texmtx_loaded) {
                GXLoadTexMtxImm(nrm_mtx, GX_TEXMTX0, GX_MTX3x4);
                raw_texmtx_loaded = true;
            }

            if (buf_h != 0 && g_hsdn_active_mc == NULL &&
                __PortGXHsdnAlloc != NULL && __PortGXHsdnEmit != NULL)
            {
                uint32_t tok = 0;
                HsdNativeDrawRawMatPkt* pkt;
                if (__PortGXHsdnFlushDirty != NULL) {
                    __PortGXHsdnFlushDirty();
                }
                pkt = (HsdNativeDrawRawMatPkt*) __PortGXHsdnAlloc(
                    sizeof(HsdNativeDrawRawMatPkt), &tok);
                if (pkt != NULL) {
                    pkt->hdr.tag = HSDN_DRAW_POBJ_RAW_MAT;
                    pkt->hdr.flags = 0;
                    pkt->hdr.bytes = (uint16_t) sizeof(HsdNativeDrawRawMatPkt);
                    pkt->buf_handle = buf_h;
                    pkt->cull = bk->key.cull_mode;
                    pkt->pad[0] = pkt->pad[1] = pkt->pad[2] = 0;
                    __PortGXHsdnEmit(tok);
                    g_hsdn_need_raw_sync = 1;
                    continue;
                }
            }

            hsd_native_leave_to_raw_gx();
            HSD_StateSetCullMode((GXCullMode) bk->key.cull_mode);

            if (!have_layout ||
                memcmp(&cur_layout, &bk->key.layout, sizeof(BakeVtxLayout)) != 0)
            {
                bind_bucket_vtx_desc(&bk->key.layout);
                cur_layout = bk->key.layout;
                have_layout = true;
                cur_vtx_buf = NULL;
            }
            if (bk->vtx_buf != cur_vtx_buf) {
                bind_bucket_arrays(bk);
                cur_vtx_buf = bk->vtx_buf;
            }

            GXCallDisplayList(bk->dl_buf, bk->dl_bytes);
            used_raw_gx = true;
        }

        if (cur_mobj != NULL) {
            HSD_MObjUnset(cur_mobj, 0);
            HSD_MObjSetCurrent(NULL);
        }
        if (used_raw_gx || raw_mtx_loaded) {
            HSD_StateInvalidate(HSD_STATE_PRIMITIVE | HSD_STATE_VTX_ATTR |
                                HSD_STATE_TEX_COORD_GEN);
        }
        g_hsdn_dobj_cacheable = prev_cacheable;
    } else {
        extern uint8_t g_hsdn_dobj_cacheable;
        uint8_t prev_cacheable = g_hsdn_dobj_cacheable;
        g_hsdn_dobj_cacheable = 0;
        hsd_MObjFlushUnset();
        hsd_native_leave_to_raw_gx();
        if (hsd_native_p2_active()) {
            HSD_StateInvalidate(-1);
        }
        GXSetCurrentMtx(GX_PNMTX0);
        GXLoadPosMtxImm(pmtx, GX_PNMTX0);
        GXLoadNrmMtxImm(nrm_mtx, GX_PNMTX0);
        HSD_ClearVtxDesc();

        for (i = 0; i < count; i++) {
            BakeBucket* bk = &slot->buckets[pass][i];

            if (gp->x10_flags.b5 != 0 && bk->key.has_render_shadow &&
                bk->shadow_ref_jobj != NULL && HSD_GObjPLinkHead != NULL &&
                (!have_shadow_tier || cur_shadow_tier != bk->key.shadow_tier))
            {
                HSD_GObj* cur;
                Vec3 fighter_pos;
                bool changed = false;
                for (cur = HSD_GObjPLinkHead[HSD_GOBJ_PLINK_FIGHTER]; cur != NULL;
                     cur = cur->next)
                {
                    LbShadow* shadow = ftLib_GetShadow(cur);
                    bool want_b4;
                    if (shadow == NULL) {
                        continue;
                    }
                    ftLib_GetPos(cur, &fighter_pos);
                    want_b4 = !(Camera_80030B24() ||
                                (stage_info.on_check_shadow_render != NULL &&
                                 stage_info.on_check_shadow_render(
                                     &fighter_pos, -1, bk->shadow_ref_jobj)));
                    if (shadow->x0_b4 != want_b4) {
                        shadow->x0_b4 = want_b4;
                        changed = true;
                    }
                }
                if (shadow_synced == NULL || !*shadow_synced || changed) {
                    lbShadow_8000EFEC();
                    if (shadow_synced != NULL) {
                        *shadow_synced = true;
                    }
                }
                cur_shadow_tier = bk->key.shadow_tier;
                have_shadow_tier = true;
            }

            if (bk->key.mobj != cur_mobj) {
                if (cur_mobj != NULL) {
                    HSD_MObjUnset(cur_mobj, 0);
                }
                cur_mobj = bk->key.mobj;
                HSD_MObjSetCurrent(cur_mobj);
                HSD_MObjSetup(cur_mobj, 0);
                if (bk->key.has_nrm_texmtx) {
                    GXLoadTexMtxImm(nrm_mtx, GX_TEXMTX0, GX_MTX3x4);
                }
            }
            HSD_StateSetCullMode((GXCullMode) bk->key.cull_mode);

            if (!have_layout ||
                memcmp(&cur_layout, &bk->key.layout, sizeof(BakeVtxLayout)) != 0)
            {
                bind_bucket_vtx_desc(&bk->key.layout);
                cur_layout = bk->key.layout;
                have_layout = true;
                cur_vtx_buf = NULL;
            }
            if (bk->vtx_buf != cur_vtx_buf) {
                bind_bucket_arrays(bk);
                cur_vtx_buf = bk->vtx_buf;
            }

            GXCallDisplayList(bk->dl_buf, bk->dl_bytes);
        }

        if (cur_mobj != NULL) {
            HSD_MObjUnset(cur_mobj, 0);
            HSD_MObjSetCurrent(NULL);
        }
        HSD_ClearVtxDesc();
        g_hsdn_dobj_cacheable = prev_cacheable;
    }
    return true;
}
