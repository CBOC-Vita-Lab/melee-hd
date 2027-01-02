/* The results screen's cameras leave out a fighter they cannot see (gm_1798.c gmResult_FighterOutOfView), and only such a fighter: whatever it leaves out has
 * no point within reach of a joint inside the picture; what stands in the picture, reaches into it, or is not known yet is drawn. */
#include "../../../src/melee/gm/gm_1798.c"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); exit(1); } } while (0)

/* (src/pc/compat.h sends the game's trigonometry to its own library) */
float pc_tanf(float x) { return __builtin_tanf(x); }
float pc_sinf(float x) { return __builtin_sinf(x); }
float pc_cosf(float x) { return __builtin_cosf(x); }

static HSD_CObj cam;
static int drawn_with_camera;
HSD_CObj* HSD_CObjGetCurrent(void) { return &cam; }
MtxPtr HSD_CObjGetViewingMtxPtr(HSD_CObj* c) { return c->view_mtx; }
float HSD_CObjGetFov(HSD_CObj* c) { return c->projection_param.perspective.fov; }
void Camera_800313E0(HSD_GObj* g, u64 prios) { (void) prios; drawn_with_camera = gmResult_DrawCamera == g->hsd_obj; }

enum { JOINTS = 40 };
static HSD_JObj joint[JOINTS];
static HSD_GObj fighter, camera;

static float rnd(float lo, float hi) { return lo + (hi - lo) * (float) rand() / (float) RAND_MAX; }

/* the cameras of this screen look straight along -z */
static void look_from(float x, float y, float z, float fov)
{
    memset(&cam, 0, sizeof cam);
    cam.projection_type = PROJ_PERSPECTIVE;
    cam.projection_param.perspective.fov = fov;
    cam.view_mtx[0][0] = cam.view_mtx[1][1] = cam.view_mtx[2][2] = 1.0F;
    cam.view_mtx[0][3] = -x;
    cam.view_mtx[1][3] = -y;
    cam.view_mtx[2][3] = -z;
}

/* a model of `h` units standing at y; joint 0 is the root, the others hang in chains below it */
static void stand(float y, float h, float scale)
{
    int i;
    memset(joint, 0, sizeof joint);
    for (i = 0; i < JOINTS; ++i) {
        joint[i].mtx[0][0] = joint[i].mtx[1][1] = joint[i].mtx[2][2] = scale;
        joint[i].mtx[0][3] = rnd(-15.0F, 15.0F);
        joint[i].mtx[1][3] = y + rnd(0.0F, h);
        joint[i].mtx[2][3] = -100.0F + rnd(-15.0F, 15.0F);
    }
    joint[0].mtx[1][3] = y;
    joint[0].child = &joint[1];
    for (i = 1; i < JOINTS; ++i) {
        joint[i].parent = &joint[i - 1];
        if (i + 1 < JOINTS) {
            if (rand() % 3 != 0) joint[i].child = &joint[i + 1]; else joint[i].next = &joint[i + 1];
        }
    }
    fighter.hsd_obj = &joint[0];
}

/* does any point within `reach` of a joint lie between the top and the bottom of the picture? */
static bool may_show(float reach)
{
    const float t = tanf(0.5F * cam.projection_param.perspective.fov * 0.01745329252F);
    int i, k;
    for (i = 1; i < JOINTS; ++i)
        for (k = 0; k < 60; ++k) {
            const float a = rnd(0.0F, 6.2831853F), b = rnd(-1.5707963F, 1.5707963F), r = k < 40 ? reach : rnd(0.0F, reach);
            const float y = joint[i].mtx[1][3] + r * sinf(b) + cam.view_mtx[1][3];
            const float z = joint[i].mtx[2][3] + r * cosf(b) * sinf(a) + cam.view_mtx[2][3];
            if (z < 0.0F && fabsf(y) <= -z * t) return true;
        }
    return false;
}

static bool out_of_view(void)
{
    gmResult_SeenCount = 0; /* (a camera starts to draw) */
    return gmResult_FighterOutOfView(&fighter);
}

int main(void)
{
    int n, own = 0, left_out = 0, kept = 0;
    camera.hsd_obj = &cam;
    srand(1798);

    /* without one of these cameras nothing is ever left out (matches, character select, trophies) */
    look_from(0.0F, 100.0F, 132.0F, 20.0F);
    stand(400.0F, 30.0F, 1.8F);
    CHECK(!out_of_view(), "no results camera: drawn");
    gmResult_DrawWorld(&camera);
    CHECK(drawn_with_camera && gmResult_DrawCamera == NULL, "the camera counts while it draws, and not after");

    gmResult_DrawCamera = &cam;
    CHECK(out_of_view(), "a fighter 300 units up is left out");
    joint[7].mtx[1][3] = 110.0F;
    CHECK(gmResult_FighterOutOfView(&fighter), "the answer holds while the camera draws (a model is never half drawn)");
    joint[7].mtx[1][3] = 400.0F;
    joint[0].flags |= JOBJ_MTX_DIRTY;
    CHECK(!out_of_view(), "a fighter that was just moved is drawn");
    joint[0].flags = 0;
    joint[7].mtx[1][3] = 110.0F;
    CHECK(!out_of_view(), "one joint in the picture is enough");
    cam.projection_type = PROJ_ORTHO;
    stand(400.0F, 30.0F, 1.8F);
    CHECK(!out_of_view(), "another kind of camera: drawn");

    for (n = 0; n < 4000; ++n) {
        const int slot = rand() % 4, other = rand() % 4;
        const float h = rnd(8.0F, 60.0F), scale = rnd(0.4F, 2.2F);
        look_from(rnd(-20.0F, 20.0F), 100.0F * (float) (slot + 1) + rnd(-15.0F, 30.0F), rnd(12.0F, 400.0F), 20.0F);
        stand(100.0F * (float) (other + 1), h, scale);
        if (out_of_view()) {
            ++left_out;
            CHECK(!may_show(RESULT_SKIN_REACH * scale), "what is left out cannot show");
        } else if (slot != other) ++kept;
        else ++own;
    }
    CHECK(left_out > 1000 && own > 500, "both answers were tried");
    printf("results screen: ok (%d left out, %d neighbours within reach drawn, %d own)\n", left_out, kept, own);
    return 0;
}
