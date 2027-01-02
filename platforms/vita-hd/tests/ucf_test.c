/* UCF (Universal Controller Fix), driven through the game's own functions: tools/test_ucf.c's rule checks, then ftCo_Turn_IASA
 * (dash back, left and right), ftCo_8009980C (spot dodge in shield), the HD Settings switch and the room rule of a networked match. */
#define main ucf_rules_main
#include "../../../tools/test_ucf.c"
#undef main

#include "../net/hdnet_rules.h"

void melee_options_net_lock(int ucf, int widescreen_wide, int frozen_stadium, int unlock_all);
void melee_options_net_unlock(void);
int melee_options_ucf_enabled(void);

/* What the two functions reach in the rest of the game: every other input check says no, the two outcomes are recorded. */
static int dashes, spot_dodges;
static Fighter fighter;
static HSD_GObj gobj;
#define NO(name) bool name(Fighter_GObj* g) { (void) g; return false; }
NO(ftCo_SpecialS_CheckInput)
NO(ftCo_800D68C0)
NO(ftCo_Attack100_CheckInput)
NO(ftCo_Catch_CheckInput)
NO(ftCo_AttackS4_CheckInput)
NO(ftCo_AttackHi4_CheckInput)
NO(ftCo_AttackLw4_CheckInput)
NO(ftCo_AttackS3_CheckInput)
NO(ftCo_AttackHi3_CheckInput)
NO(ftCo_AttackLw3_CheckInput)
NO(ftCo_Attack1_CheckInput)
NO(ftCo_80091A4C)
NO(ftCo_800DE9D8)
NO(ftCo_Jump_CheckInput)
bool ftCo_800DF8E8(Fighter* fp) { (void) fp; return false; }
void ftCo_Dash_Enter(Fighter_GObj* g, int a) { (void) g; (void) a; ++dashes; }
HSD_GObj* Player_GetEntityAtIndex(int slot, int i) { (void) slot; (void) i; return NULL; }
void Fighter_ChangeMotionState(Fighter_GObj* g, FtMotionId msid, MotionFlags flags, float start, float speed, float blend, Fighter_GObj* other)
{
    (void) g; (void) flags; (void) start; (void) speed; (void) blend; (void) other;
    if (msid == ftCo_MS_EscapeN) ++spot_dodges;
}
void ftAnim_8006EBA4(Fighter_GObj* g) { (void) g; }
void ftCommon_8007EBAC(Fighter* fp, u32 a, u32 b) { (void) fp; (void) a; (void) b; }
void ftYs_Init_8012BE3C(Fighter_GObj* g) { (void) g; }

/* A stick sequence from standing, facing `facing`; the script is written as a turn toward -x and mirrored for the other side.
 * Returns the tilt-turn frame that dashed (0: never dashed), -1 for a dash straight out of standing. */
static int turn(const int* script, int n, float facing, bool ucf)
{
    Fighter* fp = &fighter;
    bool in_turn = false;
    int i;
    memset(fp, 0, sizeof *fp);
    memset(ftCo_ucf_raw_x, 0, sizeof ftCo_ucf_raw_x);
    gobj.user_data = fp;
    fp->facing_dir = facing;
    ucf_on = ucf;
    dashes = 0;
    for (i = 0; i < n; i++) {
        feed(fp, facing > 0 ? script[i] : -script[i]);
        if (!in_turn) {
            float const x = fp->input.lstick[0].x;
            if (ABS(x) >= p_ftCommonData->dash_smash_stick_threshold && fp->active_timer.lstick.x < p_ftCommonData->dash_smash_window &&
                x * facing < 0)
                return -1;
            if (x * facing <= p_ftCommonData->x34) { /* ftCo_Turn_Enter_Basic */
                in_turn = true;
                fp->cur_anim_frame = 1.0f;
                fp->mv.co.turn.facing_after = -facing;
                fp->mv.co.turn.frames_to_turn = 1.0f;
            }
        } else {
            fp->cur_anim_frame += 1.0f;
            ftCo_Turn_IASA(&gobj);
            if (dashes) {
                assert(fp->facing_dir == -facing); /* dash back: turned round */
                return (int) fp->cur_anim_frame;
            }
        }
    }
    assert(fp->facing_dir == facing); /* still the first half of the tilt turn */
    return 0;
}

/* The shield's spot-dodge check with the stick at (x, y), held sideways for a while. */
static bool spot_dodge(float x, float y, float cstick_y, u32 floor_flags, bool ucf)
{
    Fighter* fp = &fighter;
    memset(fp, 0, sizeof *fp);
    gobj.user_data = fp;
    fp->input.lstick[0].x = x;
    fp->input.lstick[0].y = y;
    fp->input.cstick[0].y = cstick_y;
    fp->active_timer.lstick.x = 5;
    fp->coll_data.floor.flags = floor_flags;
    ucf_on = ucf;
    spot_dodges = 0;
    if (cstick_y < 0) { /* the C-stick reaches the dodge through ftCo_800DF8E8, stubbed here: only the UCF veto is asked */
        return !(ucf && ftCo_UcfBlocksSpotDodge(fp));
    }
    return ftCo_8009980C(&gobj) && spot_dodges == 1;
}

#define TURN(f, u, ...) turn(SCRIPT(__VA_ARGS__), f, u)

int main(void)
{
    int i, x, y, dropped = 0;
    assert(ucf_rules_main() == 0); /* also fills p_ftCommonData with the retail values */

    for (i = 0; i < 2; i++) {
        float const f = i ? -1.0f : 1.0f;
        /* fast flick with one in-between poll: vanilla tilt-turns, UCF dashes on turn frame 2 */
        assert(TURN(f, false, 0, 0, -50, -80, -80) == 0);
        assert(TURN(f, true, 0, 0, -50, -80, -80) == 2);
        /* clean flick: the dash comes out either way */
        assert(TURN(f, false, 0, 0, -80) == -1 && TURN(f, true, 0, 0, -80) == -1);
        /* slow tilt turn and a tilt held part way: unchanged */
        assert(TURN(f, false, 0, -30, -50, -80, -80) == 0 && TURN(f, true, 0, -30, -50, -80, -80) == 0);
        assert(TURN(f, false, 0, -30, -30, -30, -30) == 0 && TURN(f, true, 0, -30, -30, -30, -30) == 0);
    }

    /* spot dodge: straight down (and down past -0.8 on the rim) still dodges with UCF on, platform or not */
    for (i = 0; i < 2; i++) {
        u32 const fl = i ? LINE_FLAG_PLATFORM : 0;
        assert(spot_dodge(0.0f, -1.0f, 0.0f, fl, true) && spot_dodge(0.0f, -0.7125f, 0.0f, fl, true));
        assert(spot_dodge(0.5f, -0.85f, 0.0f, fl, true));
    }
    assert(spot_dodge(0.7f, -0.7125f, -0.9f, LINE_FLAG_PLATFORM, true)); /* C-stick */
    assert(spot_dodge(0.7f, -0.7f, 0.0f, 0, true));                      /* rim, solid floor */

    /* shield drop range: every stick position a GameCube pad can report in the lower half.  UCF on only ever takes a spot dodge away,
     * only on a platform, only on the rim and only above -0.8; the switch off is the disc's rule everywhere. */
    for (x = -80; x <= 80; x++) {
        for (y = -80; y <= 0; y++) {
            float const fx = x / 80.0f, fy = y / 80.0f;
            bool off, on;
            if (x * x + y * y > 80 * 80) continue;
            off = spot_dodge(fx, fy, 0.0f, LINE_FLAG_PLATFORM, false);
            on = spot_dodge(fx, fy, 0.0f, LINE_FLAG_PLATFORM, true);
            assert(off == (fy <= p_ftCommonData->x314));
            assert(!on || off);
            assert(spot_dodge(fx, fy, 0.0f, 0, true) == off);
            if (off && !on) {
                assert(fy > -0.8f && (ABS(x) + 2) * (ABS(x) + 2) + (ABS(y) + 2) * (ABS(y) + 2) > 80 * 80);
                ++dropped;
            }
        }
    }
    assert(dropped > 0);
    assert(!spot_dodge(57 / 80.0f, -56 / 80.0f, 0.0f, LINE_FLAG_PLATFORM, true));  /* the classic rim positions */
    assert(!spot_dodge(-57 / 80.0f, -56 / 80.0f, 0.0f, LINE_FLAG_PLATFORM, true));

    /* the switch: on by default; a networked match follows the room, whatever this console has, and gives the choice back after */
    assert(melee_options_ucf_enabled() == 1);
    melee_options_net_lock(0, 1, 1, 1);
    assert(melee_options_ucf_enabled() == 0);
    melee_options_net_unlock();
    assert(melee_options_ucf_enabled() == 1);
    {   /* the room carries it, and two sides that disagree cannot share a match fingerprint */
        HdnetRules a, b, c;
        char token[32];
        hdnet_rules_default(&a);
        b = a;
        b.ucf = 0;
        assert(a.ucf == 1 && hdnet_rules_fp(1234u, &a) != hdnet_rules_fp(1234u, &b));
        assert(hdnet_rules_encode(&b, "custom", token, (int) sizeof token) && hdnet_rules_parse(token, &c) && c.ucf == 0);
    }
    printf("PASS: UCF in the game's turn and shield code (%d rim positions drop instead of dodging)\n", dropped);
    return 0;
}
