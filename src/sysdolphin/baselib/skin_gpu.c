/* Envelope skinning on the GPU: see skin_gpu.h. */
#include "skin_gpu.h"

#ifdef MELEE_SKIN_GPU

#include <float.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "displayfunc.h"
#include "jobj.h"
#include "mobj.h"
#include "tobj.h"
#include "mtx.h"
#include "perf.h"
#include "pobj.h"
#include "util.h"
#include <dolphin/gx.h>
#include <dolphin/mtx.h>

/* gx_port.h (sdk-gx): the stream writers of the side channel. */
extern void __PortGXSkinMode(uint32_t n);
extern void __PortGXSkinSlot(uint32_t row, const float* words, uint32_t n);
extern void __PortGXSkinBone(uint32_t bone, const float* mtx12);

#define PAL_N 64 /* dedicated virtual bone bank XF 0x0800..0x0AFF: bones 0..63 */
#define MAX_POBJ_BONES 21 /* max distinct bones in one PObj (21 * 3 = 63 vec4s in u_pal[0..63]) */

typedef struct PalEntry {
    HSD_JObj* jobj;      /* NULL: free */
    unsigned char kind;  /* 0: view * joint matrix, 1: view * joint matrix * envelope matrix (* right) */
    unsigned stamp;      /* serial of the PObj that used it last */
    Mtx mtx;             /* what was loaded (verify mode) */
} PalEntry;

typedef struct Slot {
    int n;
    HSD_JObj* jobj[4];
    unsigned char kind[4];
    float weight[4];
} Slot;

static struct {
    int mode;           /* -1: not read yet */
    int elide;          /* 1: elide redundant __PortGXSkinMode toggles */
    int hw_mode;        /* skin mode word currently in XF 0x1007 (0, 1, 2, 4) */
    unsigned frame;     /* begin_frame counter */
    unsigned pal_frame; /* the frame the palette was made in */
    unsigned serial;
    int valid;          /* palette ctx below is set */
    int has_right;
    Mtx vmtx, right;
    PalEntry pal[PAL_N];
    MeleeSkinGpuStats st;
    unsigned log_every;
} S = { -1 };

int melee_skin_gpu_enabled(void)
{
    if (S.mode < 0) {
        const char* e = getenv("MELEE_SKIN_GPU");
        S.mode = e != NULL && *e >= '0' && *e <= '2' ? *e - '0' : 0;
        e = getenv("MELEE_SKIN_GPU_ELIDE");
        S.elide = e != NULL && *e ? atoi(e) != 0 : 1;
        e = getenv("MELEE_SKIN_GPU_LOG");
        S.log_every = e != NULL && *e ? (unsigned) strtoul(e, NULL, 10) : 0;
    }
    return S.mode != 0;
}

const MeleeSkinGpuStats* melee_skin_gpu_stats(void)
{
    return &S.st;
}

void melee_skin_gpu_reset_mode(void)
{
    if (S.hw_mode != 0) {
        S.hw_mode = 0;
        __PortGXSkinMode(0);
    }
}

extern HSD_TObj* tobj_head;
extern int _HSD_TObjShadowActive;

/* Returns 1 when a shadow texgen is active (reads GX_PNMTX0, so must fall back to CPU). */
static int has_shadow_texgen(u32 rendermode)
{
    HSD_MObj* mobj = HSD_MObjGetCurrent();
    HSD_TObj* t;
    if ((rendermode & RENDER_SHADOW) != 0) {
        return 0;
    }
    if (_HSD_TObjShadowActive) {
        return 1;
    }
    if (mobj != NULL && (mobj->rendermode & RENDER_SHADOW) && tobj_shadows != NULL) {
        return 1;
    }
    for (t = tobj_head != NULL ? tobj_head : (mobj != NULL ? mobj->tobj : NULL); t != NULL; t = t->next) {
        if ((t->flags & TEX_COORD_MASK) == TEX_COORD_SHADOW) {
            return 1;
        }
    }
    if (mobj != NULL && tobj_head != NULL && mobj->tobj != tobj_head) {
        for (t = mobj->tobj; t != NULL; t = t->next) {
            if ((t->flags & TEX_COORD_MASK) == TEX_COORD_SHADOW) {
                return 1;
            }
        }
    }
    return 0;
}

static void flush_palette(void)
{
    int i;
    for (i = 0; i < PAL_N; i++) {
        S.pal[i].jobj = NULL;
    }
    S.valid = 0;
}

void melee_skin_gpu_begin_frame(void)
{
    melee_skin_gpu_reset_mode();
    S.frame++;
    S.st.frames++;
    if (S.log_every != 0 && S.st.frames % S.log_every == 0) {
        const MeleeSkinGpuStats* s = &S.st;
        fprintf(stderr,
                "skingpu: frames %u pobjs %u gpu %u (fallback: proj %u texmtx %u shadow %u slots %u bones %u) bone loads %u hits %u flush %u slots %u verify %u/%u\n",
                s->frames, s->pobjs, s->gpu, s->fb_proj, s->fb_texmtx, s->fb_shadow, s->fb_slots, s->fb_bones, s->bone_loads, s->bone_hits, s->flushes,
                s->slot_writes, s->verify_bad, s->verify_cmp);
        fprintf(stderr, "skingpu: joints/PObj");
        {
            int i;
            for (i = 0; i <= 16; i++) {
                fprintf(stderr, " %d:%u", i, s->bones_hist[i]);
            }
            fprintf(stderr, " | joints/slot");
            for (i = 1; i <= 4; i++) {
                fprintf(stderr, " %d:%u", i, s->slot_hist[i]);
            }
            fprintf(stderr, "\n");
        }
    }
}

static int has_texmtx_idx(const HSD_PObj* pobj)
{
    const HSD_VtxDescList* d;
    for (d = pobj->verts; d != NULL && d->attr != GX_VA_NULL; d++) {
        if (d->attr >= GX_VA_TEX0MTXIDX && d->attr <= GX_VA_TEX7MTXIDX) {
            return 1;
        }
    }
    return 0;
}

/* The bone matrix the original path would have blended into the slot, with the view applied. */
static void make_bone(HSD_JObj* j, int kind, int has_right, MtxPtr vmtx, Mtx out)
{
    Mtx t, u;
    HSD_JObjSetupMatrix(j);
    if (kind == 0) {
        MTXConcat(vmtx, j->mtx, out);
        return;
    }
    MTXConcat(j->mtx, j->envelopemtx, t);
    if (has_right) {
        MTXConcat(t, S.right, u);
        MTXConcat(vmtx, u, out);
    } else {
        MTXConcat(vmtx, t, out);
    }
}

int melee_skin_gpu_setup(HSD_PObj* pobj, HSD_JObj* jobj, MtxPtr vmtx, u32 rendermode)
{
    Slot slots[10];
    HSD_JObj* ujobj[MAX_POBJ_BONES];
    unsigned char ukind[MAX_POBJ_BONES];
    int uentry[MAX_POBJ_BONES];
    int nslots = 0, nu = 0, maxn = 1, i, k;
    HSD_SList* list;
    MtxPtr right;
    Mtx rightbuf;
    int has_right;

    S.st.pobjs++;
    if (has_texmtx_idx(pobj)) {
        melee_skin_gpu_reset_mode();
        S.st.fb_texmtx++;
        return 0;
    }
    if (has_shadow_texgen(rendermode)) {
        melee_skin_gpu_reset_mode();
        S.st.fb_shadow++;
        return 0;
    }

    /* the envelope's structure: slots, their joints and weights */
    for (list = pobj->u.envelope_list; nslots < 10 && list != NULL; nslots++, list = list->next) {
        HSD_Envelope* env = list->data;
        Slot* s = &slots[nslots];
        if (env == NULL || env->jobj == NULL || env->jobj->envelopemtx == NULL) {
            goto fallback_slots;
        }
        s->n = 0;
        if (env->weight >= (1.0f - FLT_EPSILON)) {
            s->n = 1;
            s->jobj[0] = env->jobj;
            s->weight[0] = 1.0f;
        } else {
            for (; env != NULL; env = env->next) {
                if (s->n >= 4 || env->jobj == NULL || env->jobj->envelopemtx == NULL) {
                    goto fallback_slots;
                }
                s->jobj[s->n] = env->jobj;
                s->weight[s->n] = env->weight;
                s->n++;
            }
        }
        if (s->n > maxn) {
            maxn = s->n;
        }
        if (s->n == 1 && s->weight[0] < (1.0f - FLT_EPSILON) && maxn < 2) {
            maxn = 2;
        }
    }
    /* none, more than ten (the original path stops at ten), or past slot 8 (HSD_Index2PosNrmMtx panics there) */
    if (nslots == 0 || nslots > 9 || list != NULL) {
        goto fallback_slots;
    }

    /* the view-dependent part of the palette */
    right = _HSD_mkEnvelopeModelNodeMtx(jobj, rightbuf);
    has_right = right != NULL;
    for (i = 0; i < nslots; i++) {
        for (k = 0; k < slots[i].n; k++) {
            slots[i].kind[k] = (unsigned char) (has_right || slots[i].n > 1 || slots[i].weight[0] < (1.0f - FLT_EPSILON) ? 1 : 0);
        }
    }
    /* distinct bones */
    for (i = 0; i < nslots; i++) {
        for (k = 0; k < slots[i].n; k++) {
            int u;
            for (u = 0; u < nu; u++) {
                if (ujobj[u] == slots[i].jobj[k] && ukind[u] == slots[i].kind[k]) {
                    break;
                }
            }
            if (u == nu) {
                if (nu >= MAX_POBJ_BONES) {
                    melee_skin_gpu_reset_mode();
                    S.st.fb_bones++;
                    return 0;
                }
                ujobj[nu] = slots[i].jobj[k];
                ukind[nu] = slots[i].kind[k];
                nu++;
            }
        }
    }
    S.st.bones_hist[nu < 16 ? nu : 16]++;

    /* the palette: valid only for this frame, view and right matrix */
    if (S.valid && (S.pal_frame != S.frame || S.has_right != has_right || memcmp(S.vmtx, vmtx, sizeof(Mtx)) != 0
                    || (has_right && memcmp(S.right, right, sizeof(Mtx)) != 0))) {
        flush_palette();
        S.st.flushes++;
    }
    if (!S.valid) {
        memcpy(S.vmtx, vmtx, sizeof(Mtx));
        S.has_right = has_right;
        if (has_right) {
            memcpy(S.right, right, sizeof(Mtx));
        }
        S.pal_frame = S.frame;
        S.valid = 1;
    }

    /* find the bones already in the 64-entry virtual bone table */
    S.serial++;
    for (i = 0; i < nu; i++) {
        int e;
        uentry[i] = -1;
        for (e = 0; e < PAL_N; e++) {
            if (S.pal[e].jobj == ujobj[i] && S.pal[e].kind == ukind[i]) {
                uentry[i] = e;
                S.pal[e].stamp = S.serial;
                S.st.bone_hits++;
                if (S.mode == 2) {
                    Mtx m;
                    make_bone(ujobj[i], ukind[i], has_right, vmtx, m);
                    S.st.verify_cmp++;
                    if (memcmp(m, S.pal[e].mtx, sizeof(Mtx)) != 0) {
                        S.st.verify_bad++;
                    }
                }
                break;
            }
        }
    }
    for (i = 0; i < nu; i++) {
        int e, best = -1;
        Mtx m;
        if (uentry[i] >= 0) {
            continue;
        }
        for (e = 0; e < PAL_N; e++) { /* a free entry, else the least recently used one this PObj does not use */
            if (S.pal[e].stamp == S.serial) {
                continue;
            }
            if (S.pal[e].jobj == NULL) {
                best = e;
                break;
            }
            if (best < 0 || (int) (S.pal[e].stamp - S.pal[best].stamp) < 0) {
                best = e;
            }
        }
        if (best < 0) {
            melee_skin_gpu_reset_mode();
            S.st.fb_bones++;
            return 0;
        }
        S.pal[best].jobj = ujobj[i];
        S.pal[best].kind = ukind[i];
        S.pal[best].stamp = S.serial;
        make_bone(ujobj[i], ukind[i], has_right, vmtx, m);
        memcpy(S.pal[best].mtx, m, sizeof(Mtx));
        __PortGXSkinBone((uint32_t) best, (const float*) m);
        HSD_PerfCountMtxLoad();
        S.st.bone_loads++;
        uentry[i] = best;
    }

    /* the slot table and the mode word (elided when unchanged) */
    {
        const uint32_t mode = maxn <= 1 ? 1u : (maxn == 2 ? 2u : 4u);
        const uint32_t words = mode == 1 ? 1u : (mode == 2 ? 3u : 5u);
        if (S.hw_mode != (int) mode) {
            S.hw_mode = (int) mode;
            __PortGXSkinMode(mode);
        }
        for (i = 0; i < nslots; i++) {
            float w[5] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };
            unsigned bone[4] = { 0, 0, 0, 0 };
            unsigned packed = 0;
            for (k = 0; k < slots[i].n; k++) {
                int u;
                for (u = 0; u < nu; u++) {
                    if (ujobj[u] == slots[i].jobj[k] && ukind[u] == slots[i].kind[k]) {
                        break;
                    }
                }
                bone[k] = (unsigned) uentry[u];
                if (mode > 1) {
                    w[1 + k] = slots[i].weight[k];
                }
            }
            for (k = slots[i].n; k < 4; k++) { /* unused entries name the slot's first bone (weight 0): every row the shader reads is a real bone */
                bone[k] = bone[0];
            }
            for (k = 0; k < (int) mode; k++) {
                packed |= bone[k] << (6 * k);
            }
            w[0] = (float) packed;
            __PortGXSkinSlot((uint32_t) HSD_Index2PosNrmMtx((u32) i), w, words);
            S.st.slot_hist[slots[i].n]++;
            S.st.slot_writes++;
        }
        S.st.gpu++;
        return (int) mode;
    }

fallback_slots:
    melee_skin_gpu_reset_mode();
    S.st.fb_slots++;
    return 0;
}

void melee_skin_gpu_note_projection(void)
{
    melee_skin_gpu_reset_mode();
    S.st.pobjs++;
    S.st.fb_proj++;
}

void melee_skin_gpu_end(void)
{
    if (!S.elide) {
        melee_skin_gpu_reset_mode();
    }
}

#endif
