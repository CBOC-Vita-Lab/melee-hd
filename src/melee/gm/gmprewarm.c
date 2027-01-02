/* Match-start prewarm (GXV_PREWARM; the renderer's half and the hitch report: vgx/vgx/src/vgx_prewarm.h).
 *
 * What a match draws for the first time costs the renderer extra once: a texture is decoded and uploaded, a display list is built (first draw) and
 * made a static buffer (second draw), a program is linked and patched, a render target is made.  Measured on the console (v14, Fountain of Dreams,
 * 4 fighters, back end): 158, 117, 50 and 59 ms for pictures 2, 3, 5 and 7 (stage, HUD, then the fighters as they come in).  The big words are single
 * palette pictures that become 270-350 KiB of RGBA the moment they appear: "GO!" 376x188, "GAME!" 528x144, "TIME!" 528x164.  GXV_PREWARM is a sum of:
 *   1  gmPrewarm_MatchStart: after the match's first tick its picture is drawn twice behind the screen that is still up (the platform draws those
 *      pictures and does not show them), with the fighters visible although the game still hides them; then the renderer gets a bounded time.
 *   2  gmPrewarm_MatchText: the textures of "GO!", "GAME!" and "TIME!" are named to the renderer while the match is still being built.
 *   4  gmPrewarm_Effects / _MatchText: the same for the particle textures of the effect banks and, with items on, the common items' models.
 * Nothing is simulated: no tick runs, no random number is drawn, no object is made; what the walk needs changed (the fighters' hidden bits) is put
 * back before it returns, and a render walk may not change the simulation in this port at all (frame skip, rollback: src/pc/net_snapshot.c
 * pc_net_render_audit).  Naming a texture only reads the archives' descriptors. */
#include "gmprewarm.h"
#ifdef TARGET_PC
#include "pc/pc.h"
#include "pc/compat.h"

#include "gm_unsplit.h"
#include "gmscene.h"
#include "gmvs.h"

#include <melee/ft/fighter.h>
#include <melee/ft/forward.h>
#include <melee/ft/inlines.h>
#include <melee/gm/types.h>
#include <melee/gr/grpstadium.h>
#include <melee/if/if_2F6E.h>
#include <melee/if/types.h>
#include <melee/it/forward.h>
#include <melee/it/it_3F14.h>
#include <melee/it/types.h>
#include <melee/lb/lbshadow.h>
#include <melee/sc/types.h>
#include <sysdolphin/baselib/dobj.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/gobjplink.h>
#include <sysdolphin/baselib/initialize.h>
#include <sysdolphin/baselib/jobj.h>
#include <sysdolphin/baselib/mobj.h>
#include <sysdolphin/baselib/particle.h>
#include <sysdolphin/baselib/psstructs.h>
#include <sysdolphin/baselib/random.h>
#include <sysdolphin/baselib/skin_worker.h>
#include <sysdolphin/baselib/tobj.h>
#include <sysdolphin/baselib/video.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

/* vgx_prewarm.cpp / gx_glue.cpp (sdk-gx/include/gxglue.h); weak: the stub GX build has no renderer */
extern int melee_prewarm_mode(void) __attribute__((weak));
extern void melee_prewarm_hold(int on) __attribute__((weak));
extern void melee_hitch_mark(const char* what) __attribute__((weak));
extern int gxglue_drain_ms(unsigned ms) __attribute__((weak));
extern uint64_t gxglue_frontend_ns(void) __attribute__((weak));
extern uint64_t gxglue_backend_ns(void) __attribute__((weak));
extern void melee_prewarm_report(unsigned waited_ms, int done, unsigned fe_ms,
                                 unsigned be_ms) __attribute__((weak));
#ifndef GXGLUE_H   /* (the console build includes gxglue.h through its GX headers, the host harness does not) */
typedef struct gxglue_texture {
    const void* image;
    const void* tlut;
    float max_lod;
    uint16_t width, height, tlut_entries;
    uint8_t format, wrap_s, wrap_t, min_filt, mag_filt, mipmap, tlut_fmt;
} gxglue_texture;
#endif
extern void gxglue_prewarm_texture(const gxglue_texture* t) __attribute__((weak));

#define PREWARM_PICTURES 1
#define PREWARM_TEXT 2
#define PREWARM_EFFECTS 4

#define PREWARM_MAX_FIGHTERS 16
#define PREWARM_MAX_PICS 8
/* The longest the match waits for the renderer after the prewarm pictures. */
#define PREWARM_WAIT_MS 280
#define PREWARM_MAX_JOINTS 4096
#define PREWARM_MAX_TEXTURES 1024

static int s_mode;                       /* this match's GXV_PREWARM */
static int s_named, s_joints;            /* textures named, joints walked for this match */
static u32 s_named_bytes;
static void* s_seen_bank[65];            /* the particle banks named for this match */

static int env_int(const char* name, int def, int lo, int hi)
{
    const char* e = getenv(name);
    const int v = e != NULL && *e != 0 ? atoi(e) : def;
    return v < lo ? lo : v > hi ? hi : v;
}

static void mark(const char* what)
{
    if (melee_hitch_mark != NULL) {
        melee_hitch_mark(what);
    }
}

static int mode(void)
{
    return melee_prewarm_mode != NULL ? melee_prewarm_mode() : 0;
}

/* ---- naming textures ---- */
static bool is_ci(u32 fmt) { return fmt == GX_TF_C4 || fmt == GX_TF_C8; }

static void name_texture(const gxglue_texture* t)
{
    if (t->image == NULL || t->width == 0 || t->height == 0 || t->width > 1024 || t->height > 1024 || s_named >= PREWARM_MAX_TEXTURES) {
        return;
    }
    if (t->format > GX_TF_CMPR || t->format == GX_TF_C14X2 || (is_ci(t->format) && (t->tlut == NULL || t->tlut_entries == 0))) {
        return;
    }
    ++s_named;
    s_named_bytes += GXGetTexBufferSize(t->width, t->height, t->format, GX_FALSE, 0);
    gxglue_prewarm_texture(t);
}

/* The textures of one model's descriptor tree, as HSD_TObjSetup would bind them. */
static void name_joint(const HSD_Joint* joint)
{
    for (; joint != NULL && s_joints < PREWARM_MAX_JOINTS; joint = DP(HSD_Joint, joint->next)) {
        ++s_joints;
        if (!(joint->flags & (JOBJ_PTCL | JOBJ_SPLINE))) {
            const HSD_DObjDesc* dobj;
            int n = 0;
            for (dobj = DP(HSD_DObjDesc, joint->u.dobjdesc); dobj != NULL && n < 256; dobj = DP(HSD_DObjDesc, dobj->next), n++) {
                const HSD_MObjDesc* mobj = DP(HSD_MObjDesc, dobj->mobjdesc);
                const HSD_TObjDesc* tobj = mobj != NULL ? DP(HSD_TObjDesc, mobj->texdesc) : NULL;
                int m = 0;
                for (; tobj != NULL && m < 8; tobj = DP(HSD_TObjDesc, tobj->next), m++) {
                    const HSD_ImageDesc* img = DP(HSD_ImageDesc, tobj->imagedesc);
                    const HSD_TlutDesc* lut = DP(HSD_TlutDesc, tobj->tlutdesc);
                    const HSD_TexLODDesc* lod = DP(HSD_TexLODDesc, tobj->lod);
                    gxglue_texture t;
                    if (img == NULL) {
                        continue;
                    }
                    memset(&t, 0, sizeof t);
                    t.image = DP(void, img->image_ptr);
                    t.width = img->width;
                    t.height = img->height;
                    t.format = (u8) img->format;
                    t.wrap_s = (u8) tobj->wrap_s;
                    t.wrap_t = (u8) tobj->wrap_t;
                    t.mipmap = img->mipmap != 0;
                    t.max_lod = img->maxLOD;
                    t.min_filt = (u8) (lod != NULL ? lod->minFilt : GX_LIN_MIP_LIN);
                    t.mag_filt = (u8) tobj->magFilt;
                    if (!t.mipmap && t.min_filt > GX_LINEAR) {
                        t.min_filt = GX_LINEAR;
                    }
                    if (lut != NULL) {
                        t.tlut = DP(void, lut->lut);
                        t.tlut_fmt = (u8) lut->fmt;
                        t.tlut_entries = lut->n_entries;
                    }
                    name_texture(&t);
                }
            }
        }
        if (!(joint->flags & JOBJ_INSTANCE)) {   /* (an instance's child is another part of the tree) */
            name_joint(DP(HSD_Joint, joint->child));
        }
    }
}

/* The particle textures of the effect banks loaded so far (psdisp.c binds them raw: one image a pose, linear, no mip levels). */
static void name_particles(void)
{
    int bank;
    for (bank = 0; bank < 65; bank++) {
        const DiscU32* groups = psTexGroupArray[bank];
        int g, count;
        if (groups == NULL || s_seen_bank[bank] == (void*) groups) {
            continue;
        }
        s_seen_bank[bank] = (void*) groups;
        count = (int) groups[-1].v;   /* (psInitDataBankLoad: the bank's first word) */
        if (count < 0 || count > 512) {
            continue;
        }
        for (g = 0; g < count; g++) {
            const HSD_PSTexGroup* grp = DP(HSD_PSTexGroup, groups[g].v);
            const DiscU32* table;
            u32 k, pals;
            if (grp == NULL || grp->num == 0 || grp->num > 64) {
                continue;
            }
            table = (const DiscU32*) grp->texTable;
            pals = (grp->palflag & 1) ? 1 : (grp->palnum != 0 ? grp->palnum : grp->num);
            for (k = 0; k < grp->num; k++) {
                gxglue_texture t;
                memset(&t, 0, sizeof t);
                t.image = DP(void, table[k].v);
                t.width = (uint16_t) (grp->width > 1024 ? 0 : grp->width);
                t.height = (uint16_t) (grp->height > 1024 ? 0 : grp->height);
                t.format = (u8) grp->fmt;
                t.wrap_s = t.wrap_t = GX_CLAMP;
                t.min_filt = t.mag_filt = GX_LINEAR;
                if (is_ci(grp->fmt)) {
                    t.tlut = DP(void, table[grp->num + (k < pals ? k : 0)].v);
                    t.tlut_fmt = (u8) grp->tlutfmt;
                    t.tlut_entries = grp->fmt == GX_TF_C4 ? 16 : 256;
                }
                name_texture(&t);
            }
        }
    }
}

void gmPrewarm_Effects(bool items)
{
    int i;
    s_mode = gxglue_prewarm_texture != NULL ? mode() : 0;
    s_named = s_joints = 0;
    s_named_bytes = 0;
    memset(s_seen_bank, 0, sizeof s_seen_bank);
    if (!(s_mode & PREWARM_EFFECTS)) {
        return;
    }
    name_particles();
    for (i = 0; items && it_804D6D24 != NULL && i < It_Kind_Kuriboh; i++) {
        const Article* article = DP(Article, it_804D6D24[i].v);
        const ItemModelDesc* model = article != NULL ? DP(ItemModelDesc, article->x10_modelDesc) : NULL;
        if (model != NULL) {
            name_joint(DP(HSD_Joint, model->x0_joint));
        }
    }
    GXFlush();   /* (the front end is idle while the stage is read: it decodes them now) */
}

void gmPrewarm_MatchText(void)
{
    /* ifStatus_803F9628: 4 "GO!" (gmvs.c fn_8016B7F8, when "READY" has gone), then what ends a match (if_2F6E.c ifStatus_802F7034): 5 "GAME!" or, in the
     * one-player modes, 6; 0 "TIME!".  What shows from the first picture on ("READY", "SUDDEN DEATH") is in the prewarm pictures. */
    const u8 texts[] = { 4, (u8) (gmVs_GetSceneController()->start.x5_1 ? 6 : 5), 0 };
    int i;
    if (gxglue_prewarm_texture == NULL || !(s_mode & (PREWARM_TEXT | PREWARM_EFFECTS))) {
        return;
    }
    if (s_mode & PREWARM_TEXT) {
        for (i = 0; i < (int) sizeof texts; i++) {
            const DynamicModelDesc* model = ifStatus_803F9628[texts[i]].x14;
            if (model != NULL) {
                name_joint(DP(HSD_Joint, model->joint));
            }
        }
    }
    if (s_mode & PREWARM_EFFECTS) {
        name_particles();   /* (the fighters' own banks) */
    }
    GXFlush();
#if !defined(MELEE_VITA_RELEASE)
    OSReport("[HITCH] prewarm: %d textures named while the match loads (%u KiB)\n", s_named, (unsigned) (s_named_bytes >> 10));
#endif
}

/* ---- the prewarm pictures ---- */
/* One picture, as the scene loop draws it (gmscene.c), handed to the renderer without the display's pacing. */
static void draw_picture(void)
{
    GXInvalidateVtxCache();
    GXInvalidateTexAll();
    HSD_TObjCacheInvalidate();
    HSD_StartRender(HSD_RP_SCREEN);
#ifdef MELEE_SKIN_WORKER
    melee_skin_begin_frame();
#endif
    HSD_GObj_80390FC0();
#ifdef MELEE_SKIN_WORKER
    melee_skin_end_frame();
#endif
    HSD_Init_803755A8();
    HSD_VICopyEFB2XFBPtr(HSD_VIGetVIStatus(), HSD_VIGetXFBPtr(0),
                         HSD_RP_SCREEN);
    GXFlush();
}

void gmPrewarm_MatchStart(void)
{
    struct {
        Fighter* fp;
        u8 invisible, b5;
    } hidden[PREWARM_MAX_FIGHTERS];
    HSD_GObj* gobj;
    int n_hidden = 0, i, pics;

    if (!(mode() & PREWARM_PICTURES) || melee_prewarm_hold == NULL ||
        HSD_VIGetNbXFB() < 2)
    {
        return;
    }
    pics = env_int("MELEE_PREWARM_PICS", 2, 0, PREWARM_MAX_PICS);
    if (pics == 0) {
        return;
    }

    for (gobj = HSD_GObjPLinkHead[HSD_GOBJ_PLINK_FIGHTER];
         gobj != NULL && n_hidden < PREWARM_MAX_FIGHTERS; gobj = gobj->next)
    {
        Fighter* fp;
        if (gobj->classifier != HSD_GOBJ_CLASS_FIGHTER) {
            continue;
        }
        fp = GET_FIGHTER(gobj);
        hidden[n_hidden].fp = fp;
        hidden[n_hidden].invisible = fp->invisible;
        hidden[n_hidden].b5 = fp->x221E_b5;
        ++n_hidden;
        fp->invisible = false;
        fp->x221E_b5 = false;
    }

    mark("prewarm begins");
    {   /* What is drawn in turns, one part a picture, goes on as if these pictures had not been: the match looks the same with and without them. */
        const u32 shadow_turn = lbShadow_Pictures();
        const u32 text_turn = grStadium_TextPictures();
        melee_prewarm_hold(1);
        for (i = 0; i < pics; i++) {
            draw_picture();
        }
        melee_prewarm_hold(0);
        lbShadow_SetPictures(shadow_turn);
        grStadium_SetTextPictures(text_turn);
    }
    mark("prewarm drawn");

    for (i = 0; i < n_hidden; i++) {
        hidden[i].fp->invisible = hidden[i].invisible;
        hidden[i].fp->x221E_b5 = hidden[i].b5;
    }

    /* The renderer finishes them on its own threads.  The match goes on when it has, so that its pictures can come at full rate; the wait is bounded
     * (online the other console waits for this one's next tick), and the disc and the sound are served meanwhile.  The pacer forgives the pause: it
     * owes at most one extra tick afterwards (vita_pace_core.h). */
    if (gxglue_drain_ms != NULL) {
        const int cap = env_int("MELEE_PREWARM_WAIT_MS", PREWARM_WAIT_MS, 0,
                                1000);
        const u64 t0 = pc_monotonic_ns();
        const u64 fe0 = gxglue_frontend_ns != NULL ? gxglue_frontend_ns() : 0;
        const u64 be0 = gxglue_backend_ns != NULL ? gxglue_backend_ns() : 0;
        int done;
        while (!(done = gxglue_drain_ms(4)) &&
               pc_monotonic_ns() - t0 < (u64) cap * 1000000u)
        {
            pc_os_yield();
        }
        if (melee_prewarm_report != NULL) {
            const u64 fe = gxglue_frontend_ns != NULL ? gxglue_frontend_ns() : 0;
            const u64 be = gxglue_backend_ns != NULL ? gxglue_backend_ns() : 0;
            melee_prewarm_report((unsigned) ((pc_monotonic_ns() - t0) / 1000000u),
                                 done, (unsigned) ((fe - fe0) / 1000000u),
                                 (unsigned) ((be - be0) / 1000000u));
        }
    }
    mark("prewarm done");
}

/* ---- the same match, whatever the switches: test builds print a fingerprint of the simulation, to be compared between MELEE_AB arms ---- */
#if !defined(MELEE_VITA_RELEASE)
static u32 fold(u32 h, const void* p, size_t n)
{
    const u8* b = p;
    while (n--) {
        h = (h ^ *b++) * 16777619u;
    }
    return h;
}

void gmPrewarm_SimCheck(u32 tick)
{
    HSD_GObj* gobj;
    u32 h = 2166136261u;
    if (tick != 60 && (tick == 0 || tick % 600 != 0)) {
        return;
    }
    for (gobj = HSD_GObjPLinkHead[HSD_GOBJ_PLINK_FIGHTER]; gobj != NULL;
         gobj = gobj->next)
    {
        const Fighter* fp;
        if (gobj->classifier != HSD_GOBJ_CLASS_FIGHTER) {
            continue;
        }
        fp = GET_FIGHTER(gobj);
        h = fold(h, &fp->cur_pos, sizeof fp->cur_pos);
        h = fold(h, &fp->self_vel, sizeof fp->self_vel);
        h = fold(h, &fp->facing_dir, sizeof fp->facing_dir);
        h = fold(h, &fp->motion_id, sizeof fp->motion_id);
        h = fold(h, &fp->dmg.x1830_percent, sizeof fp->dmg.x1830_percent);
    }
    h = fold(h, HSD_RandSeedPtr, sizeof *HSD_RandSeedPtr);
    OSReport("[SIMCHECK] tick %u: %08x\n", (unsigned) tick, (unsigned) h);
}
#endif
#endif
