#include "if_2F6E.h"

#include "if_2F72.h"
#include "ifall.h"
#include "types.h"
#include <melee/gm/gmvs.h>
#include <melee/gm/types.h>
#include <melee/lb/lb_00B0.h>
#include <melee/lb/lbarchive.h>
#include <melee/lb/lbaudio_ax.h>
#include <melee/lb/lbspdisplay.h>
#include <melee/lb/lbwide.h>
#include <melee/sc/types.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/gobjgxlink.h>
#include <sysdolphin/baselib/gobjobject.h>
#include <sysdolphin/baselib/gobjplink.h>
#include <sysdolphin/baselib/gobjproc.h>
#include <sysdolphin/baselib/jobj.h>

/* 3F9628 */ Element_803F9628 ifStatus_803F9628[8] = {
    { NULL, 0, if_802F74D0, 0x7C860, 8, 0, { 0 }, 0, NULL, NULL, 0, 0 },
    { NULL, 0, if_802F73C4, 0xC351, 0, 0, { 0 }, 0, NULL, NULL, 0, 0 },
    { NULL, 0, if_802F74D0, 0x7C85E, 0, 0, { 0 }, 0, NULL, NULL, 0, 0 },
    { NULL, 0, if_802F73C4, 0x7C85D, 0, 0, { 0 }, 0, NULL, NULL, 0, 0 },
    { NULL, 0, if_802F73C4, 0x7C857, 10, 0, { 0 }, 0, NULL, NULL, 0, 0 },
    { NULL, 0, if_802F74D0, 0x7C855, 8, 0, { 0 }, 0, NULL, NULL, 0, 0 },
    { NULL, 0, if_802F74D0, 0x9C48, 0, 0, { 0 }, 0, NULL, NULL, 0, 0 },
    { NULL, 0, if_802F74D0, 0x9C46, 0, 0, { 0 }, 0, NULL, NULL, 0, 0 },
};

#ifdef TARGET_PC
/* 16:9: the lines of the banners run from edge to edge and wait outside; kept in the same place relative to the edges of the wider picture. */
enum { BANNER_WIDE_JOINTS = 3 };
static struct BannerWide {
    HSD_GObj* gobj;
    LbWideJoint w[BANNER_WIDE_JOINTS];
} banner_wide[8];

static void banner_wide_init(int idx, HSD_GObj* gobj, HSD_JObj* jobj)
{
    static const struct {
        u8 banner, joint;
        bool longer;
    } lines[] = {
        { 0, 4, true }, { 0, 5, true }, { 0, 6, true },   /* Time!: two lines and the glint before them */
        { 1, 4, false }, { 1, 5, false },                 /* the two streaks that bring a split title together */
        { 6, 2, true },                                   /* Failure: one line */
    };
    struct BannerWide* b = &banner_wide[idx];
    f32 s = lbWide_Scale();
    int i, n = 0;

    /* a banner of an earlier match may have had an object at this address: its joints are gone */
    for (i = 0; i < (int) ARRAY_SIZE(banner_wide); i++) {
        if (banner_wide[i].gobj == gobj) {
            banner_wide[i].gobj = NULL;
        }
    }
    memzero(b, sizeof(*b));
    b->gobj = gobj;
    for (i = 0; i < (int) ARRAY_SIZE(lines); i++) {
        if (lines[i].banner == idx) {
            lbWide_JointInit(&b->w[n++], jobj, lines[i].joint, lines[i].longer ? s : 1.0f, 1.0f, s, 0.0f);
        }
    }
}

/// After the animation of the tick.
void ifStatus_BannerWiden(HSD_GObj* gobj)
{
    int i, k;

    for (i = 0; i < (int) ARRAY_SIZE(banner_wide); i++) {
        if (banner_wide[i].gobj == gobj) {
            for (k = 0; k < BANNER_WIDE_JOINTS; k++) {
                lbWide_JointUpdate(&banner_wide[i].w[k]);
            }
        }
    }
}
#endif

void ifStatus_802F6EA4(int arg0, int arg1, int arg2, int arg3, IfStatusCb arg4,
                       IfStatusCb arg5)
{
    HSD_GObj* gobj;
    HSD_JObj* jobj;

    if (arg0 == 8) {
        if (arg4 != NULL) {
            arg4(-1);
        }
        if (arg5 != NULL) {
            arg5(-1);
        }
        if (arg1 >= 0) {
            lbAudioAx_800237A8(arg1, 0x7F, 0x40);
        }
        if (arg1 >= 0) {
            lbAudioAx_800237A8(arg2, 0x7F, 0x40);
        }
    } else {
        Element_803F9628* e;
        e = &ifStatus_803F9628[arg0];
        e->x20 = arg1;
        e->x24 = arg2;
        e->x11 = arg3;
        if (e->x0 != NULL) {
            HSD_GObjFree(e->x0);
        }
        gobj = GObj_Create(0xE, 0xE, 0);
        jobj = HSD_JObjLoadJoint(DP(HSD_Joint, e->x14->joint));
        lb_80011C18(jobj, 0x08000000);
        HSD_GObjObject_80390A70(gobj, HSD_GObj_JObjKind, jobj);
        GObj_SetupGXLink(gobj, HSD_GObj_JObjCallback, 0xB, 0);
        if (e->x8 != NULL) {
            HSD_GObj_SetupProc(gobj, e->x8, 0);
        }
        lb_8000C0E8(jobj, 0, e->x14);
        HSD_JObjReqAnimAll(jobj, 0.0f);
        HSD_JObjAnimAll(jobj);
#ifdef TARGET_PC
        banner_wide_init(arg0, gobj, jobj);
#endif
        e->x12.x0 = 0;
        e->x12.x1 = 0;
        e->x12.x2 = 0;
        e->x0 = gobj;
        e->x18 = arg4;
        e->x1C = arg5;
    }
}

void ifStatus_802F7034(IfStatusCb arg0)
{
    VsSceneController* big_thing;
    int a;
    int b;
    int c;
    u8 unkB;
    u8 mr;

    big_thing = gmVs_GetSceneController();
    if (big_thing->state.unk_10 != 0) {
        a = big_thing->state.unk_10 - 1;
    } else {
        a = -1;
    }
    if (big_thing->state.unk_14 != 0) {
        b = big_thing->state.unk_14 - 1;
    } else {
        b = -1;
    }
    if (big_thing->state.unk_18 != 0) {
        c = big_thing->state.unk_18;
    } else {
        c = 0;
    }

    unkB = big_thing->state.unk_B;
    if (unkB != 0) {
        ifStatus_802F6EA4(unkB - 1, a, b, c, arg0, NULL);
        return;
    }
    mr = big_thing->state.match_result;
    if (mr == OUTCOME_TIMEOUT) {
        ifStatus_802F6EA4(0, a, b, c, arg0, NULL);
        return;
    }
    if (big_thing->start.x5_1) {
        if (mr == OUTCOME_UNK_1P_BONUS_STAGE_END) {
            ifStatus_802F6EA4(7, a, b, c, arg0, NULL);
            return;
        }
        ifStatus_802F6EA4(6, a, b, c, arg0, NULL);
        return;
    }
    ifStatus_802F6EA4(5, a, b, c, arg0, NULL);
}

void ifStatus_802F7134(void)
{
    u8 _[8];
    HSD_Archive** archive;
    DiscU32* volatile models; /* DynamicModelDesc*[] */
    int i;

    for (i = 0; i < 8; i++) {
        ifStatus_803F9628[i].x0 = NULL;
        ifStatus_803F9628[i].x4 = 0;
    }

    archive = ifAll_GetArchive();
    lbArchive_LoadSections(*archive, (DynamicModelDesc***) &models,
                           "ScInfCnt_scene_models", 0);

    for (i = 0; i < 8; i++) {
        ifStatus_803F9628[i].x14 = DP(DynamicModelDesc, models[i].v);
    }
}

/// free
void ifStatus_802F7220(void)
{
    s32 i;
    for (i = 0; i < 8; i++) {
        if (ifStatus_803F9628[i].x0 != NULL) {
            HSD_GObjFree(ifStatus_803F9628[i].x0);
            ifStatus_803F9628[i].x0 = NULL;
        }
    }
}
