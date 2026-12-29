/* Host regression tests for Melee HD 1.2 community bug fixes & Kongo Cloaking math. */
#include <assert.h>
#include <math.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- 1. GitHub Issue #1 & Reddit SSS sideways shift: Camera_GetSkinView guard ---- */
typedef struct FakeGObj {
    uint16_t classifier;
    uint8_t p_link;
    uint8_t obj_kind;
    void* hsd_obj;
    void (*render_cb)(struct FakeGObj*, intptr_t);
    struct FakeGObj* next_gx;
} FakeGObj;

static void match_cam_render_cb(FakeGObj* g, intptr_t a) { (void) g; (void) a; }
static void sss_cam_render_cb(FakeGObj* g, intptr_t a) { (void) g; (void) a; }

static int skin_view_accepts(FakeGObj* game_cam_gobj, FakeGObj* gx_head)
{
    FakeGObj* cur;
    if (game_cam_gobj == NULL) return 0;
    for (cur = gx_head; cur != NULL; cur = cur->next_gx) {
        if (cur == game_cam_gobj) break;
    }
    if (cur == NULL || game_cam_gobj->hsd_obj == NULL ||
        game_cam_gobj->obj_kind != 1 || game_cam_gobj->classifier != 0x10 ||
        game_cam_gobj->p_link != 0x12 || game_cam_gobj->render_cb != match_cam_render_cb) {
        return 0;
    }
    return 1;
}

static void test_camera_skin_view_guard(void)
{
    int dummy_cobj = 1;
    /* Simulate recycled GObj #1 at exact same address: Stage Select camera */
    FakeGObj slot1;
    memset(&slot1, 0, sizeof slot1);
    slot1.classifier = 2;
    slot1.p_link = 3;
    slot1.obj_kind = 1;
    slot1.hsd_obj = &dummy_cobj;
    slot1.render_cb = sss_cam_render_cb;
    slot1.next_gx = NULL;

    /* Even if game_camera.gobj still points to &slot1 (dangling from Training / Demo),
     * the guard MUST reject the Stage Select camera GObj! */
    assert(skin_view_accepts(&slot1, &slot1) == 0);
    /* Null and unlinked pointers are rejected safely without dereferencing */
    assert(skin_view_accepts(NULL, &slot1) == 0);
    assert(skin_view_accepts((FakeGObj*) (uintptr_t) 0xdeadbeef, &slot1) == 0);

    /* Live match camera IS accepted */
    slot1.classifier = 0x10;
    slot1.p_link = 0x12;
    slot1.render_cb = match_cam_render_cb;
    assert(skin_view_accepts(&slot1, &slot1) == 1);
    printf("camera_skin_view_guard: ok\n");
}

/* ---- 2. Kongo Jungle Cloaking Device tight 320x240 sub-rect & indirect UV math ---- */
enum { GR_KIND_NORMAL = 0, GR_KIND_IZUMI = 0x0C };

static void compute_tight_rect(int grkind, float min_x, float max_x, float min_y, float max_y,
                               uint16_t* ox, uint16_t* oy, uint16_t* ow, uint16_t* oh, int* omip)
{
    *ox = 0; *oy = 0; *ow = 640; *oh = 480; *omip = 1;
    if (grkind == GR_KIND_IZUMI) return;
    min_x -= 48.0f; max_x += 48.0f;
    min_y -= 48.0f; max_y += 48.0f;
    if (min_x < 0.0f) min_x = 0.0f;
    if (max_x > 640.0f) max_x = 640.0f;
    if (min_y < 0.0f) min_y = 0.0f;
    if (max_y > 480.0f) max_y = 480.0f;
    if ((max_x - min_x) <= 316.0f && (max_y - min_y) <= 236.0f) {
        int sx = (int) floorf(0.5f * (min_x + max_x) - 160.0f);
        int sy = (int) floorf(0.5f * (min_y + max_y) - 120.0f);
        if (sx < 0) sx = 0;
        if (sx > 320) sx = 320;
        sx &= ~1;
        if ((float) sx > min_x) { sx = ((int) floorf(min_x)) & ~1; if (sx < 0) sx = 0; }
        if ((float) (sx + 320) < max_x) { sx = ((int) ceilf(max_x) - 320 + 1) & ~1; if (sx > 320) sx = 320; }
        if (sy < 0) sy = 0;
        if (sy > 240) sy = 240;
        sy &= ~1;
        if ((float) sy > min_y) { sy = ((int) floorf(min_y)) & ~1; if (sy < 0) sy = 0; }
        if ((float) (sy + 240) < max_y) { sy = ((int) ceilf(max_y) - 240 + 1) & ~1; if (sy > 240) sy = 240; }
        *ox = (uint16_t) sx;
        *oy = (uint16_t) sy;
        *ow = 320;
        *oh = 240;
        *omip = 0;
    }
}

static void verify_uv_and_ind(uint16_t sx, uint16_t sy, uint16_t sw, uint16_t sh, int mip,
                              float sample_px, float sample_py)
{
    const float u0 = (float) sx / 640.0f;
    const float du = (float) sw / 640.0f;
    const float v0 = (float) sy / 480.0f;
    const float dv = (float) sh / 480.0f;
    const float scaleS = 0.5f / du;
    const float scaleT = -0.5f / dv;
    const float transS = (0.5f - u0) / du;
    const float transT = (0.5f - v0) / dv;

    /* NDC corresponding to EFB pixel (sample_px, sample_py) */
    const float x_ndc = (sample_px / 640.0f) * 2.0f - 1.0f;
    const float y_ndc = 1.0f - (sample_py / 480.0f) * 2.0f;
    const float u_sub = scaleS * x_ndc + transS;
    const float v_sub = scaleT * y_ndc + transT;
    const float expected_u = (sample_px - (float) sx) / (float) sw;
    const float expected_v = (sample_py - (float) sy) / (float) sh;
    assert(fabsf(u_sub - expected_u) < 1e-5f);
    assert(fabsf(v_sub - expected_v) < 1e-5f);
    assert(u_sub >= -1e-5f && u_sub <= 1.0f + 1e-5f);
    assert(v_sub >= -1e-5f && v_sub <= 1.0f + 1e-5f);

    /* Indirect texture screen-space displacement MUST equal GameCube's exact -1/320, -1/240 */
    const int dstW = mip ? sw / 2 : sw;
    const int dstH = mip ? sh / 2 : sh;
    assert(dstW == 320 && dstH == 240); /* fixed copy target: zero FBO reallocation */
    const int ind_exp = (mip == 0) ? 2 : 1;
    const float screen_du = du * (-0.5f * (float) (1 << ind_exp)) / (float) dstW;
    const float screen_dv = dv * (-0.5f * (float) (1 << ind_exp)) / (float) dstH;
    assert(fabsf(screen_du - (-1.0f / 320.0f)) < 1e-6f);
    assert(fabsf(screen_dv - (-1.0f / 240.0f)) < 1e-6f);
}

static void test_refract_subrect_math(void)
{
    uint16_t sx, sy, sw, sh;
    int mip;

    /* 1. Centered cloaked fighter (+48 px margin fits within 320x240) */
    compute_tight_rect(GR_KIND_NORMAL, 260, 380, 180, 300, &sx, &sy, &sw, &sh, &mip);
    assert(mip == 0 && sw == 320 && sh == 240);
    assert(sx <= 212 && sx + 320 >= 428 && sy <= 132 && sy + 240 >= 348);
    verify_uv_and_ind(sx, sy, sw, sh, mip, 320.0f, 240.0f);
    verify_uv_and_ind(sx, sy, sw, sh, mip, 260.0f, 180.0f);
    verify_uv_and_ind(sx, sy, sw, sh, mip, 380.0f, 300.0f);

    /* 2. Far-left edge fighter */
    compute_tight_rect(GR_KIND_NORMAL, 5, 90, 10, 110, &sx, &sy, &sw, &sh, &mip);
    assert(mip == 0 && sx == 0 && sy == 0 && sw == 320 && sh == 240);
    verify_uv_and_ind(sx, sy, sw, sh, mip, 5.0f, 10.0f);

    /* 3. Far-right bottom corner fighter */
    compute_tight_rect(GR_KIND_NORMAL, 540, 635, 370, 475, &sx, &sy, &sw, &sh, &mip);
    assert(mip == 0 && sx == 320 && sy == 240 && sw == 320 && sh == 240);
    verify_uv_and_ind(sx, sy, sw, sh, mip, 635.0f, 475.0f);

    /* 4. Off-screen / boundary-straddling cloaked fighter */
    compute_tight_rect(GR_KIND_NORMAL, -120, -50, 200, 260, &sx, &sy, &sw, &sh, &mip);
    assert(mip == 0 && sx == 0 && sw == 320 && sh == 240);
    verify_uv_and_ind(sx, sy, sw, sh, mip, 0.0f, 230.0f);
    compute_tight_rect(GR_KIND_NORMAL, 700, 760, 200, 260, &sx, &sy, &sw, &sh, &mip);
    assert(mip == 0 && sx == 320 && sw == 320 && sh == 240);
    verify_uv_and_ind(sx, sy, sw, sh, mip, 640.0f, 230.0f);

    /* 5. Two cloaked fighters on opposite sides -> fallback to 640x480 mip=1 into same 320x240 target */
    compute_tight_rect(GR_KIND_NORMAL, 80, 560, 150, 310, &sx, &sy, &sw, &sh, &mip);
    assert(mip == 1 && sx == 0 && sy == 0 && sw == 640 && sh == 480);
    verify_uv_and_ind(sx, sy, sw, sh, mip, 80.0f, 150.0f);
    verify_uv_and_ind(sx, sy, sw, sh, mip, 560.0f, 310.0f);

    /* 6. Fountain of Dreams (Gr_Kind_Izumi) -> always uses 640x480 mip=1 into same 320x240 target */
    compute_tight_rect(GR_KIND_IZUMI, 260, 380, 180, 300, &sx, &sy, &sw, &sh, &mip);
    assert(mip == 1 && sx == 0 && sy == 0 && sw == 640 && sh == 480);
    verify_uv_and_ind(sx, sy, sw, sh, mip, 320.0f, 240.0f);

    printf("refract_subrect_math: ok\n");
}

/* ---- 3. P1 3-4P Online slot pruning on SSS -> VS ---- */
enum { PKIND_HUMAN = 0, PKIND_CPU = 1, PKIND_NA = 3 };

static void prune_absent_on_enter_vs(uint8_t slot_type[4], const uint8_t team[4],
                                     int is_teams, const int present[4])
{
    int active_fighters = 0;
    uint8_t team_mask = 0;
    int distinct_teams = 0;
    for (int i = 0; i < 4; ++i) {
        uint8_t kind = slot_type[i];
        if (kind == PKIND_HUMAN && !present[i]) {
            kind = PKIND_NA;
        }
        if (kind != PKIND_NA) {
            active_fighters++;
            if (team[i] < 8 && (team_mask & (1u << team[i])) == 0) {
                team_mask |= (uint8_t) (1u << team[i]);
                distinct_teams++;
            }
        }
    }
    if (active_fighters >= 2 && (!is_teams || distinct_teams >= 2)) {
        for (int i = 0; i < 4; ++i) {
            if (slot_type[i] == PKIND_HUMAN && !present[i]) {
                slot_type[i] = PKIND_NA;
            }
        }
    }
}

static void test_online_slot_prune(void)
{
    const uint8_t ffa_teams[4] = { 0, 1, 2, 0 };
    /* 1. 3P FFA + 1 CPU: P2 leaves during SSS -> P2 excluded, P0/P1 stay Human, P3 CPU stays CPU */
    {
        uint8_t slots[4] = { PKIND_HUMAN, PKIND_HUMAN, PKIND_HUMAN, PKIND_CPU };
        const int present[4] = { 1, 1, 0, 0 };
        prune_absent_on_enter_vs(slots, ffa_teams, 0, present);
        assert(slots[0] == PKIND_HUMAN && slots[1] == PKIND_HUMAN &&
               slots[2] == PKIND_NA && slots[3] == PKIND_CPU);
    }
    /* 2. 2P FFA: only 1 survivor left -> skip pruning rather than launching a 1-fighter match */
    {
        uint8_t slots[4] = { PKIND_HUMAN, PKIND_HUMAN, PKIND_NA, PKIND_NA };
        const int present[4] = { 1, 0, 0, 0 };
        prune_absent_on_enter_vs(slots, ffa_teams, 0, present);
        assert(slots[0] == PKIND_HUMAN && slots[1] == PKIND_HUMAN);
    }
    /* 3. 2v1 Team Battle (P0+P1 Red vs P2 Blue): P2 leaves -> 2v0 degenerate -> skip pruning */
    {
        uint8_t slots[4] = { PKIND_HUMAN, PKIND_HUMAN, PKIND_HUMAN, PKIND_NA };
        const uint8_t teams[4] = { 0, 0, 1, 0 };
        const int present[4] = { 1, 1, 0, 0 };
        prune_absent_on_enter_vs(slots, teams, 1, present);
        assert(slots[0] == PKIND_HUMAN && slots[1] == PKIND_HUMAN && slots[2] == PKIND_HUMAN);
    }
    /* 4. 2v2 Team Battle (P0+P1 Red vs P2+P3 Blue): P3 leaves -> legal 2v1 -> prune P3 */
    {
        uint8_t slots[4] = { PKIND_HUMAN, PKIND_HUMAN, PKIND_HUMAN, PKIND_HUMAN };
        const uint8_t teams[4] = { 0, 0, 1, 1 };
        const int present[4] = { 1, 1, 1, 0 };
        prune_absent_on_enter_vs(slots, teams, 1, present);
        assert(slots[0] == PKIND_HUMAN && slots[1] == PKIND_HUMAN &&
               slots[2] == PKIND_HUMAN && slots[3] == PKIND_NA);
    }
    printf("online_slot_prune: ok\n");
}

int main(void)
{
    test_camera_skin_view_guard();
    test_refract_subrect_math();
    test_online_slot_prune();
    return 0;
}
