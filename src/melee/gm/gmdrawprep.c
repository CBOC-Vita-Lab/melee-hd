/* What sysdolphin/baselib/draw_prep.c needs from the game before a draw walk: the view matrices fighters are going to be drawn with.
 * Every one is computed by the code the draw runs later, on the same inputs; the draw still compares all twelve floats before it uses a
 * palette made with one, so a wrong guess here costs time and nothing else. */
#include <sysdolphin/baselib/draw_prep.h>

#ifdef MELEE_DPREP
#include <melee/cm/camera.h>
#include <melee/ft/fighter.h>
#include <sysdolphin/baselib/cobj.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/jobj.h>

extern int Camera_GetSkinView(Mtx out);
extern int ftDrawCommon_ShakeView(HSD_GObj* gobj, MtxPtr view, Mtx out);
extern int grIzumi_ReflectView(HSD_GObj* gobj, HSD_CObj** cobj, Mtx view);

static void gmDrawPrep_Views(HsdDPrepViews* v)
{
    HSD_GObj* cam_gobj;
    HSD_GObj* cur;
    int c;

    v->cams = 0;
    v->shakes = 0;
    /* the game camera (0 when no match camera is linked for the walk: menus, movies) */
    if (!Camera_GetSkinView(v->cam[0].view)) {
        return;
    }
    cam_gobj = Camera_80030A50();
    v->cam[0].cobj = cam_gobj->hsd_obj;
    v->cams = 1;
    /* Fountain of Dreams draws the fighters once more, mirrored, before that */
    for (cur = HSD_GObjGXLinkHead[HSD_GObjLibInitData.gx_link_max + 1]; cur != NULL; cur = cur->next_gx) {
        if (grIzumi_ReflectView(cur, &v->cam[1].cobj, v->cam[1].view)) {
            v->cams = 2;
            break;
        }
    }
    /* a fighter in hitlag is drawn with a shaken view */
    for (cur = HSD_GObjPLinkHead[HSD_GOBJ_PLINK_FIGHTER]; cur != NULL && v->shakes < (int) (sizeof(v->shake) / sizeof(v->shake[0])); cur = cur->next) {
        int shaking = 0;
        for (c = 0; c < v->cams; c++) {
            shaking = ftDrawCommon_ShakeView(cur, v->cam[c].view, v->shake[v->shakes].view[c]);
            if (!shaking) {
                break;
            }
        }
        if (shaking) {
            v->shake[v->shakes++].root = cur->hsd_obj;
        }
    }
}

void gmDrawPrep_Init(void)
{
    hsd_dprep_set_views(gmDrawPrep_Views);
}
#else
void gmDrawPrep_Init(void) {}
#endif
