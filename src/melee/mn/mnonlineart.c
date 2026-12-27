/* Online Hub art: see mnonlineart.h. */
#include "mnonlineart.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "types.h"
#include <melee/lb/lbarchive.h>
#include <melee/sc/types.h>
#include <sysdolphin/baselib/aobj.h>
#include <sysdolphin/baselib/archive.h>
#include <sysdolphin/baselib/dobj.h>
#include <sysdolphin/baselib/jobj.h>
#include <sysdolphin/baselib/mobj.h>
#include <sysdolphin/baselib/tobj.h>

struct OaImg {
    HSD_ImageDesc* d;
    void* lut;
    u32 lutfmt, nlut;
    s16 file, slot, dobj, k;
};

#define OA_MAX 4000
static OaImg imgs[OA_MAX];
static int nimg;
static HSD_Archive* arch[2];
static HSD_JObj* roots[96];
static int nroots;
static bool inited;

static void walkTObj(int file, int slot, int dobj, HSD_TObj* t)
{
    int k = 0;
    for (; t != NULL; t = t->next, k++) {
        HSD_Tlut* tl;
        if (t->imagedesc == NULL || nimg >= OA_MAX) continue;
        tl = t->tlut_no != (u8) -1 && t->tluttbl ? t->tluttbl[t->tlut_no] : t->tlut;
        imgs[nimg].d = t->imagedesc;
        imgs[nimg].lut = tl ? tl->lut : NULL;
        imgs[nimg].lutfmt = tl ? (u32) tl->fmt : 0;
        imgs[nimg].nlut = tl ? tl->n_entries : 0;
        imgs[nimg].file = (s16) file; imgs[nimg].slot = (s16) slot; imgs[nimg].dobj = (s16) dobj; imgs[nimg].k = (s16) k;
        nimg++;
    }
}
static void walkJObj(int file, int slot, HSD_JObj* j, int depth)
{
    for (; j != NULL; j = HSD_JObjGetNext(j)) {
        HSD_DObj* d = HSD_JObjGetDObj(j);
        int di = 0;
        for (; d != NULL; d = d->next, di++) {
            if (d->mobj) walkTObj(file, slot, di + depth * 100, d->mobj->tobj);
        }
        walkJObj(file, slot, HSD_JObjGetChild(j), depth + 1);
    }
}

/* the images of texture animations (the stage thumbnails of the stage select are frames of one) */
static void walkAnim(int file, int slot, HSD_MatAnimJoint* mj, int depth, int* ord)
{
    for (; mj != NULL; mj = DP(HSD_MatAnimJoint, mj->next)) {
        HSD_MatAnim* ma = DP(HSD_MatAnim, mj->matanim);
        for (; ma != NULL; ma = DP(HSD_MatAnim, ma->next)) {
            HSD_TexAnim* ta = DP(HSD_TexAnim, ma->texanim);
            for (; ta != NULL; ta = DP(HSD_TexAnim, ta->next)) {
                DiscU32* it = DP(DiscU32, ta->imagetbl);
                DiscU32* lt = DP(DiscU32, ta->tluttbl);
                int i;
                for (i = 0; it && i < ta->n_imagetbl && nimg < OA_MAX; i++) {
                    HSD_ImageDesc* d = DP(HSD_ImageDesc, it[i].v);
                    HSD_TlutDesc* td = (lt && i < ta->n_tluttbl) ? DP(HSD_TlutDesc, lt[i].v) : NULL;
                    if (!d) continue;
                    imgs[nimg].d = d;
                    imgs[nimg].lut = td ? DP(void, td->lut) : NULL;
                    imgs[nimg].lutfmt = td ? (u32) td->fmt : 0;
                    imgs[nimg].nlut = td ? td->n_entries : 0;
                    imgs[nimg].file = (s16) file; imgs[nimg].slot = (s16) slot; imgs[nimg].dobj = (s16) (*ord + 500); imgs[nimg].k = (s16) i;
                    nimg++;
                }
                (*ord)++;
            }
        }
        walkAnim(file, slot, DP(HSD_MatAnimJoint, mj->child), depth + 1, ord);
    }
}

static void collect(int file, const char* name, int nslots)
{
    HSD_Archive* a = lbArchive_LoadArchive(name);
    u8* t;
    StaticModelDesc* md;
    int m;
    arch[file] = a;
    if (!a || a->header.nb_public < 1) return;
    t = (u8*) HSD_ArchiveGetPublicAddress(a, a->symbols + a->public_info[0].symbol);
    if (!t) return;
    md = (StaticModelDesc*) (t + 0x10);
    for (m = 0; m < nslots; m++) {
        HSD_Joint* jt = DP(HSD_Joint, md[m].joint);
        if (jt && nroots < 64) {
            HSD_JObj* j = HSD_JObjLoadJoint(jt);
            roots[nroots++] = j;
            walkJObj(file, m, j, 0);
            {
                int ord = 0;
                walkAnim(file, m, DP(HSD_MatAnimJoint, md[m].matanim_joint), 0, &ord);
            }
        }
    }
}

/* ---- stage thumbnails and name plates: the stage select's own table and animation calls (mnstagesel.c), run on throw-away models ---- */
typedef struct StageRow { u8 x9, stkind; } StageRow;
static const StageRow stage_rows[29] = {
    { 0x00, 0x04 }, { 0x01, 0x0B }, { 0x02, 0x05 }, { 0x03, 0x0C }, { 0x04, 0x0D }, { 0x05, 0x0E }, { 0x08, 0x08 }, { 0x09, 0x10 },
    { 0x0A, 0x02 }, { 0x0B, 0x11 }, { 0x0C, 0x07 }, { 0x0D, 0x16 }, { 0x06, 0x06 }, { 0x07, 0x0F }, { 0x12, 0x09 }, { 0x13, 0x12 },
    { 0x10, 0x0A }, { 0x11, 0x18 }, { 0x0E, 0x03 }, { 0x0F, 0x17 }, { 0x14, 0x13 }, { 0x15, 0x14 }, { 0x16, 0x19 }, { 0x17, 0x1B },
    { 0x18, 0x1F }, { 0x19, 0x20 }, { 0x1A, 0x1C }, { 0x1B, 0x1D }, { 0x1C, 0x1E },
};
static void findPortraits(void);
static OaImg stage_thumb[29], stage_name[29];
static bool stage_thumb_ok[29], stage_name_ok[29];

static void doAnim(HSD_JObj* j, int frame)
{
    HSD_JObjReqAnimAll(j, 0.0F);
    HSD_JObjReqAnimAllByFlags(j, 0x10, (f32) frame);
    HSD_JObjAnimAll(j);
    HSD_ForeachAnim(j, JOBJ_TYPE, TOBJ_MASK, HSD_AObjStopAnim, AOBJ_ARG_AOV, NULL);
}

/* the first texture of `j`'s tree that is at least `minw` wide and palette (ci) or not */
static bool findTex(HSD_JObj* j, bool ci, int minw, OaImg* out)
{
    for (; j != NULL; j = HSD_JObjGetNext(j)) {
        HSD_DObj* d = HSD_JObjGetDObj(j);
        for (; d != NULL; d = d->next) {
            HSD_TObj* t = d->mobj ? d->mobj->tobj : NULL;
            for (; t != NULL; t = t->next) {
                HSD_ImageDesc* id = t->imagedesc;
                bool isci;
                HSD_Tlut* tl;
                if (!id) continue;
                isci = id->format == GX_TF_C4 || id->format == GX_TF_C8 || id->format == GX_TF_C14X2;
                if (isci != ci || id->width < minw) continue;
                tl = t->tlut_no != (u8) -1 && t->tluttbl ? t->tluttbl[t->tlut_no] : t->tlut;
                if (isci && !tl) continue;
                memset(out, 0, sizeof *out);
                out->d = id;
                out->lut = tl ? tl->lut : NULL;
                out->lutfmt = tl ? (u32) tl->fmt : 0;
                out->nlut = tl ? tl->n_entries : 0;
                return true;
            }
        }
        if (findTex(HSD_JObjGetChild(j), ci, minw, out)) return true;
    }
    return false;
}

static HSD_JObj* loadAnimModel(const StaticModelDesc* m)
{
    HSD_JObj* j = HSD_JObjLoadJoint(DP(HSD_Joint, m->joint));
    if (j == NULL) return NULL;
    HSD_JObjAddAnimAll(j, DP(HSD_AnimJoint, m->animjoint), DP(HSD_MatAnimJoint, m->matanim_joint), DP(HSD_ShapeAnimJoint, m->shapeanim_joint));
    if (nroots < 96) roots[nroots++] = j;
    return j;
}

static void resolveStages(void)
{
    HSD_Archive* a = arch[1];
    u8* t;
    StaticModelDesc* md; /* 0 icon_large 1 icon_random 2 icon_special 3 stage_name 4 icon_stacked */
    int i;
    memset(stage_thumb_ok, 0, sizeof stage_thumb_ok);
    memset(stage_name_ok, 0, sizeof stage_name_ok);
    if (!a || a->header.nb_public < 1) return;
    t = (u8*) HSD_ArchiveGetPublicAddress(a, a->symbols + a->public_info[0].symbol);
    if (!t) return;
    md = (StaticModelDesc*) (t + 0x10);
    for (i = 0; i < 29; i++) {
        int x9 = stage_rows[i].x9;
        HSD_JObj* j = loadAnimModel(&md[3]);
        if (j) {
            doAnim(j, 20 * x9);
            stage_name_ok[i] = findTex(j, false, 100, &stage_name[i]);
        }
        if (i < 22) {
            j = loadAnimModel(&md[4]);
            if (j) {
                HSD_JObj* sub = (i % 2 == 0) ? (j->child ? j->child->next : NULL) : j->child;
                if (sub) {
                    HSD_JObjReqAnimAllByFlags(sub, 0x10, (f32) (x9 / 2 + 2));
                    HSD_JObjAnimAll(j);
                    HSD_ForeachAnim(j, JOBJ_TYPE, TOBJ_MASK, HSD_AObjStopAnim, AOBJ_ARG_AOV, NULL);
                    stage_thumb_ok[i] = findTex(sub, true, 40, &stage_thumb[i]);
                }
            }
        } else if (i < 24) {
            j = loadAnimModel(&md[0]);
            if (j) { doAnim(j, x9 - 0x14); stage_thumb_ok[i] = findTex(j, true, 40, &stage_thumb[i]); }
        } else {
            j = loadAnimModel(&md[2]);
            if (j) { doAnim(j, x9 - 0x16); stage_thumb_ok[i] = findTex(j, true, 40, &stage_thumb[i]); }
        }
    }
}

static int stageRow(int st)
{
    int i;
    for (i = 0; i < 29; i++) if (stage_rows[i].stkind == st) return i;
    return -1;
}
const OaImg* oaStageIcon(int st) { int i = stageRow(st); return i >= 0 && stage_thumb_ok[i] ? &stage_thumb[i] : NULL; }
const OaImg* oaStageName(int st) { int i = stageRow(st); return i >= 0 && stage_name_ok[i] ? &stage_name[i] : NULL; }

void oaInit(void)
{
    if (inited) return;
    inited = true;
    nimg = 0; nroots = 0;
    collect(0, "MnSlChr.usd", 9);
    collect(1, "MnSlMap.usd", 12);
    findPortraits();
    resolveStages();
}

void oaShutdown(void)
{
    int i;
    if (!inited) return;
    for (i = 0; i < nroots; i++) HSD_JObjRemoveAll(roots[i]);
    nroots = nimg = 0;
    inited = false;
}

int oaCount(void) { return nimg; }
const OaImg* oaAt(int i) { return i >= 0 && i < nimg ? &imgs[i] : NULL; }
void oaInfo(const OaImg* im, int* w, int* h, int* fmt, int* slot, int* dobj)
{
    *w = im->d->width; *h = im->d->height; *fmt = (int) im->d->format;
    *slot = im->file * 100 + im->slot; *dobj = im->dobj * 10 + im->k;
}

/* The character select\'s portraits (64x56, name plate included), in the select screen\'s own order. */
static const OaImg* portrait[25];
static int portrait_n;
static void findPortraits(void)
{
    int i;
    portrait_n = 0;
    for (i = 0; i < nimg && portrait_n < 25; i++) {
        const OaImg* im = &imgs[i];
        if (im->file == 0 && im->slot == 3 && im->dobj < 500 && im->d->width == 64 && im->d->height == 56 && im->d->format == GX_TF_C8) portrait[portrait_n++] = im;
    }
}
/* The Smash Bros. eagle of the select screen\'s door panels (80x64, intensity): the centre of the rank emblems. */
const OaImg* oaEagle(void)
{
    int i;
    for (i = 0; i < nimg; i++) {
        const OaImg* im = &imgs[i];
        if (im->file == 0 && im->slot == 3 && im->dobj < 500 && im->d->width == 80 && im->d->height == 64 && im->d->format == GX_TF_I4) return im;
    }
    return NULL;
}

const OaImg* oaCharIcon(int ch)
{
    /* service character id (CharacterKind order) -> portrait */
    static const signed char map[26] = { 12, 11, 13, 23, 16, 8, 19, 7, 6, 24, 22, 14, 9, 20, 15, 21, 17, 10, 18, 18, 2, 3, 0, 5, 4, 1 };
    if (ch < 0 || ch >= 26 || portrait_n < 25) return NULL;
    return portrait[map[ch]];
}

void oaDraw(const OaImg* im, float x, float y, float w, float h, float u0, float v0, float u1, float v1, GXColor c)
{
    HSD_ImageDesc* d = im->d;
    GXTexObj to;
    GXTlutObj lo;
    void* data = DP(void, d->image_ptr);
    if (!data) return;
    switch (d->format) {
    case GX_TF_C4: case GX_TF_C8: case GX_TF_C14X2:
        if (!im->lut) return;
        GXInitTlutObj(&lo, im->lut, (GXTlutFmt) im->lutfmt, (u16) im->nlut);
        GXLoadTlut(&lo, GX_TLUT0);
        GXInitTexObjCI(&to, data, d->width, d->height, d->format, GX_CLAMP, GX_CLAMP, GX_FALSE, GX_TLUT0);
        break;
    default:
        GXInitTexObj(&to, data, d->width, d->height, d->format, GX_CLAMP, GX_CLAMP, GX_FALSE);
        break;
    }
    GXInitTexObjLOD(&to, GX_LINEAR, GX_LINEAR, 0.0f, 0.0f, 0.0f, GX_FALSE, GX_FALSE, GX_ANISO_1);
    GXLoadTexObj(&to, GX_TEXMAP0);
    GXSetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    GXSetNumTexGens(1);
    GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GXSetNumTevStages(1);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
    GXSetTevOp(GX_TEVSTAGE0, GX_MODULATE);
    GXBegin(0x80, 0, 4);
#define TV(px, py, u, v) do { GXPosition2f32((px), -(py)); GXColor4u8(c.r, c.g, c.b, c.a); GXTexCoord2f32((u), (v)); } while (0)
    TV(x, y, u0, v0);
    TV(x + w, y, u1, v0);
    TV(x + w, y + h, u1, v1);
    TV(x, y + h, u0, v1);
#undef TV
    GXEnd();
    GXSetVtxDesc(GX_VA_TEX0, GX_NONE);
    GXSetNumTexGens(0);
    GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
    GXSetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
}

void oaDump(const char* file)
{
    int i;
    (void) file;
    oaInit();
    for (i = 0; i < nimg; i++) {
        int w, h, f, s, d;
        oaInfo(&imgs[i], &w, &h, &f, &s, &d);
        fprintf(stderr, "[oadump] %d slot=%d d=%d %dx%d fmt=%d\n", i, s, d, w, h, f);
    }
}
