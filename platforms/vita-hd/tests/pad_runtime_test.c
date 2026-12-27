/* SPDX-License-Identifier: GPL-3.0-or-later */
/* pad.c itself against a fake SceCtrl: what the game reads for each button, in matches, menus and over a pause. */
#define _PSP2COMMON_CTRL_H_ 1
#define SCE_KERNEL_MODEL_VITATV 0x20000
int sceKernelGetModelForCDialog(void);

#include "../src/pad.c"
void melee_pad_script(PADStatus* st) { (void) st; } /* pad_script.c: test builds only */
int melee_pad_script_touch(int* x, int* y) { (void) x; (void) y; return 0; }
static bool f_touch_menus = true;
bool melee_vita_touch_menus(void) { return f_touch_menus; }
void mnTouch_Pads(PADStatus* st) { (void) st; } /* mntouch.c has its own checks */
#include "../src/hdset_pad.c"

#include <stdio.h>

static SceCtrlData f_pad[6];
static uint8_t f_type[5];
static int f_pstv;
static uint64_t f_now;
static MeleeOptions f_opts;

int sceKernelGetModelForCDialog(void) { return f_pstv ? SCE_KERNEL_MODEL_VITATV : 0; }
int sceKernelIsPSVitaTV(void) { return f_pstv; }
uint64_t sceKernelGetProcessTimeWide(void) { return f_now += 16667; }
int sceKernelDelayThread(SceUInt us) { (void) us; return 0; }
int sceCtrlSetSamplingMode(int m) { (void) m; return 0; }
int sceCtrlSetSamplingModeExt(int m) { (void) m; return 0; }
static int peek(int port, SceCtrlData* d) { *d = f_pad[port]; return 1; }
int sceCtrlPeekBufferPositive(int p, SceCtrlData* d, int n) { (void) n; return peek(p, d); }
int sceCtrlPeekBufferPositive2(int p, SceCtrlData* d, int n) { (void) n; return peek(p, d); }
int sceCtrlPeekBufferPositiveExt2(int p, SceCtrlData* d, int n) { (void) n; return peek(p, d); }
int sceCtrlSetActuator(int p, const SceCtrlActuator* a) { (void) p; (void) a; return 0; }
int sceCtrlGetControllerPortInfo(SceCtrlPortInfo* i) { memcpy(i->port, f_type, sizeof(f_type)); return 0; }
static int f_back_reads;          /* sceTouchPeek calls on the rear panel */
static int f_back_x = -1, f_back_y; /* one finger on it, or -1 */
static int f_front;               /* the screen's own panel answers */
static SceTouchData f_front_buf[8];
static int f_front_n;
int sceTouchSetSamplingState(int a, int b) { (void) b; return a == SCE_TOUCH_PORT_BACK || f_front ? 0 : -1; }
int sceTouchGetPanelInfo(int a, SceTouchPanelInfo* p) { if (a != SCE_TOUCH_PORT_BACK && !f_front) return -1; memset(p, 0, sizeof(*p)); p->maxDispX = 1919; p->minDispY = a == SCE_TOUCH_PORT_BACK ? 108 : 0; p->maxDispY = a == SCE_TOUCH_PORT_BACK ? 889 : 1087; return 0; }
int sceTouchPeek(int a, SceTouchData* d, unsigned n)
{
    (void) n;
    if (a != SCE_TOUCH_PORT_BACK) {
        if (!f_front || (int) n < f_front_n) return 0;
        memcpy(d, f_front_buf, sizeof(*d) * (size_t) f_front_n);
        return f_front_n;
    }
    ++f_back_reads;
    memset(d, 0, sizeof(*d));
    if (f_back_x >= 0) { d->reportNum = 1; d->report[0].x = (int16_t) f_back_x; d->report[0].y = (int16_t) f_back_y; }
    return 1;
}
const MeleeOptions* melee_options_get(void) { return &f_opts; }
int melee_options_ucf_enabled(void) { return 1; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { ++fails; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static PADStatus st[PAD_MAX_CONTROLLERS];
static u16 rd(uint32_t buttons) { f_pad[0].buttons = buttons; PADRead(st); return st[0].button; }
static void neutral(void) { int i; for (i = 0; i < 6; ++i) { memset(&f_pad[i], 0, sizeof(f_pad[i])); f_pad[i].lx = f_pad[i].ly = f_pad[i].rx = f_pad[i].ry = 128; } }

int main(void)
{
    int i;
    f_opts.stick_map = 1; f_opts.stick_deadzone = 3; f_opts.stick_reach = 5; f_opts.stick_notch = 4; f_opts.lightshield = 4;
    neutral();
    f_type[0] = SCE_CTRL_TYPE_PHY;
    PADInit();

    /* a match, Default layout */
    melee_vita_pad_scene(1);
    rd(0);
    CHECK(rd(SCE_CTRL_SQUARE) == PAD_BUTTON_A, "Square attacks");
    CHECK(rd(SCE_CTRL_CROSS) == PAD_BUTTON_X, "Cross jumps");
    CHECK(rd(SCE_CTRL_TRIANGLE) == PAD_BUTTON_Y, "Triangle jumps");
    CHECK(rd(SCE_CTRL_CIRCLE) == PAD_BUTTON_B, "Circle special");
    CHECK(rd(SCE_CTRL_L1) == PAD_TRIGGER_Z, "L grabs");
    CHECK(rd(SCE_CTRL_R1) == PAD_TRIGGER_R && st[0].triggerRight == 255, "R shields");
    CHECK(rd(SCE_CTRL_SELECT) == PAD_TRIGGER_L, "SELECT shields");
    CHECK(rd(SCE_CTRL_START) == PAD_BUTTON_START, "START");
    CHECK(rd(SCE_CTRL_LTRIGGER) == PAD_TRIGGER_Z, "L reported as LTRIGGER still grabs");

    /* rear panel: never read while nothing is bound to it, even with a hand on it */
    f_back_x = 1300; f_back_y = 500;
    for (i = 0; i < 10; ++i)
        CHECK(rd(0) == 0, "unbound rear must do nothing");
    CHECK(f_back_reads == 0, "unbound rear panel read %d times", f_back_reads);

    /* bound (right half = grab): a finger already there is ignored until lifted, the grip edges never count, a short brush does not */
    s_mapping[MELEE_VITA_BUTTON_L] = MELEE_VITA_ACTION_UNBOUND;
    s_mapping[MELEE_VITA_BUTTON_REAR_RIGHT] = MELEE_VITA_ACTION_Z;
    for (i = 0; i < 10; ++i)
        CHECK(rd(0) == 0, "resting finger must not grab");
    f_back_x = -1; rd(0); rd(0);
    f_back_x = 1300;
    CHECK(rd(0) == 0 && rd(0) == 0, "debounce");
    CHECK(rd(0) == PAD_TRIGGER_Z, "third read grabs");
    f_back_x = -1;
    CHECK(rd(0) == PAD_TRIGGER_Z, "one empty read keeps it");
    CHECK(rd(0) == 0, "released");
    f_back_x = 1850;
    for (i = 0; i < 10; ++i)
        CHECK(rd(0) == 0, "right grip edge ignored");
    f_back_x = 1300; f_back_y = 860;
    for (i = 0; i < 10; ++i)
        CHECK(rd(0) == 0, "bottom edge ignored");
    f_back_y = 500; f_back_x = -1;
    melee_vita_pad_reset_mapping();
    f_back_reads = 0;
    rd(0);
    CHECK(f_back_reads == 0, "read after unbinding");
    (void) hdset_map_listen_port(0); /* "press to bind" */
    rd(0);
    CHECK(f_back_reads == 1, "listening reads the panel");

    /* paused: physical L + R + START */
    hdset_pause_keys_reset();
    rd(SCE_CTRL_START);
    CHECK(!hdset_pause_quit(0), "the START that paused");
    rd(0);
    CHECK(!hdset_pause_quit(0), "nothing held");
    rd(SCE_CTRL_L1 | SCE_CTRL_R1);
    CHECK(!hdset_pause_quit(0), "L+R alone");
    rd(SCE_CTRL_L1 | SCE_CTRL_R1 | SCE_CTRL_START);
    CHECK(hdset_pause_quit(0), "L+R+START quits");
    hdset_pause_keys_reset();
    rd(SCE_CTRL_L1 | SCE_CTRL_R1);
    CHECK(!hdset_pause_quit(0), "held when pausing");
    rd(SCE_CTRL_L1 | SCE_CTRL_R1 | SCE_CTRL_START);
    CHECK(!hdset_pause_quit(0), "shield and grab held into the pause must not quit");
    rd(SCE_CTRL_R1);
    CHECK(!hdset_pause_quit(0), "let one go");
    rd(SCE_CTRL_L1 | SCE_CTRL_R1 | SCE_CTRL_CROSS | SCE_CTRL_START);
    CHECK(hdset_pause_quit(0), "L+R+Cross+START");

    /* paused: Retry is Z on L */
    hdset_pause_keys_reset();
    rd(SCE_CTRL_L1);
    CHECK(!hdset_pause_retry(0, true), "not on the press");
    rd(0);
    CHECK(hdset_pause_retry(0, false), "on the release");
    CHECK(!hdset_pause_retry(0, false), "once");
    rd(SCE_CTRL_L1);
    CHECK(!hdset_pause_retry(0, true), "L of the chord");
    rd(SCE_CTRL_L1 | SCE_CTRL_R1);
    CHECK(!hdset_pause_retry(0, false), "R joins");
    rd(0);
    CHECK(!hdset_pause_retry(0, false), "the chord never retries");
    rd(SCE_CTRL_R1);
    CHECK(!hdset_pause_retry(0, false), "R first");
    rd(SCE_CTRL_L1 | SCE_CTRL_R1);
    CHECK(!hdset_pause_retry(0, true), "then L");
    rd(0);
    CHECK(!hdset_pause_retry(0, false), "still no retry");

    /* jump held as the match ends: no confirm on the results screen until it is let go */
    rd(SCE_CTRL_CROSS);
    melee_vita_pad_scene(0);
    CHECK(rd(SCE_CTRL_CROSS) == 0, "held jump must not confirm");
    CHECK(rd(SCE_CTRL_CROSS) == 0, "still held");
    CHECK(rd(0) == 0, "released");
    CHECK(rd(SCE_CTRL_CROSS) == PAD_BUTTON_A, "fresh Cross confirms");
    CHECK(rd(SCE_CTRL_CIRCLE) == PAD_BUTTON_B, "Circle backs");
    CHECK(rd(SCE_CTRL_SQUARE) == PAD_BUTTON_X && rd(SCE_CTRL_SELECT) == PAD_TRIGGER_Z, "menu Square/SELECT");

    /* a button held into a match keeps working (holding Attack through the loading screen) */
    rd(SCE_CTRL_SQUARE);
    melee_vita_pad_scene(1);
    CHECK(rd(SCE_CTRL_SQUARE) == PAD_BUTTON_A, "held into the match");

    /* overlay over a pause */
    rd(SCE_CTRL_CROSS);
    melee_vita_pad_menu_overlay(1);
    CHECK(rd(SCE_CTRL_CROSS) == 0, "held jump must not pick a row");
    CHECK(rd(SCE_CTRL_CROSS | SCE_CTRL_CIRCLE) == PAD_BUTTON_B, "others work meanwhile");
    rd(0);
    CHECK(rd(SCE_CTRL_CROSS) == PAD_BUTTON_A, "Cross confirms in the overlay");
    melee_vita_pad_menu_overlay(0);
    CHECK(rd(SCE_CTRL_CROSS) == 0, "held confirm must not jump on close");
    rd(0);
    CHECK(rd(SCE_CTRL_CROSS) == PAD_BUTTON_X, "Cross jumps again");

    /* sticks: the short ramp only while a stepping menu reads input */
    neutral();
    melee_vita_pad_scene(0);
    f_pad[0].lx = 128 + 60;
    PADRead(st);
    CHECK(st[0].stickX > 30 && st[0].stickX < 50, "cursor screens keep the full ramp: %d", st[0].stickX);
    melee_vita_pad_menu_nav();
    PADRead(st);
    CHECK(st[0].stickX == 80, "stepping menu: short ramp: %d", st[0].stickX);
    for (i = 0; i < VITA_MENU_NAV_POLLS; ++i)
        PADRead(st);
    CHECK(st[0].stickX < 50, "ramp back after the menu stops reading: %d", st[0].stickX);
    melee_vita_pad_scene(1);
    melee_vita_pad_menu_nav();
    PADRead(st);
    CHECK(st[0].stickX < 50, "never in a match: %d", st[0].stickX);

    /* the touch screen: one tap is told once, a quick one is not missed, an unused one goes stale */
    {
        int x = 0, y = 0, k;
        uint64_t t = 1000;
        neutral();
        f_front = 1;
        s_initialized = 0;
        PADInit();
#define FRONT(kk, on, px, py) do { memset(&f_front_buf[kk], 0, sizeof(f_front_buf[kk])); f_front_buf[kk].timeStamp = ++t; f_front_buf[kk].reportNum = (on); f_front_buf[kk].report[0].x = (int16_t) (px); f_front_buf[kk].report[0].y = (int16_t) (py); } while (0)
        f_front_n = 1;
        FRONT(0, 0, 0, 0);
        PADRead(st);
        CHECK(!melee_vita_pad_touch_triggered(&x, &y), "no finger, no tap");
        FRONT(0, 1, 960, 544);
        PADRead(st);
        CHECK(melee_vita_pad_touch_triggered(&x, &y) && abs(x - 480) <= 1 && abs(y - 272) <= 1, "tap in the middle: %d %d", x, y);
        FRONT(0, 1, 960, 544);
        PADRead(st);
        CHECK(!melee_vita_pad_touch_triggered(&x, &y), "a finger that stays is one tap");
        FRONT(0, 0, 0, 0);
        PADRead(st);
        f_front_n = 4; /* came and went between two reads */
        FRONT(0, 0, 0, 0); FRONT(1, 1, 200, 100); FRONT(2, 1, 200, 100); FRONT(3, 0, 0, 0);
        PADRead(st);
        CHECK(melee_vita_pad_touch_triggered(&x, &y) && abs(x - 100) <= 1 && abs(y - 50) <= 1, "quick tap: %d %d", x, y);
        f_front_n = 1;
        FRONT(0, 0, 0, 0);
        PADRead(st);
        CHECK(!melee_vita_pad_touch_triggered(&x, &y), "a quick tap is told once");
        FRONT(0, 1, 10, 10);
        PADRead(st);
        for (k = 0; k < 14; ++k) { FRONT(0, 0, 0, 0); PADRead(st); }
        CHECK(!melee_vita_pad_touch_triggered(&x, &y), "a tap nobody asked for goes stale");
        f_touch_menus = false;
        FRONT(0, 1, 10, 10);
        PADRead(st);
        CHECK(!melee_vita_pad_touch_triggered(&x, &y), "TOUCH IN MENUS off");
        f_touch_menus = true;
        CHECK(st[0].button == 0 && st[0].stickX == 0, "a finger on the screen is no button in pad.c");
        f_front = 0;
        neutral();
    }

    /* system overlay owns the input */
    CHECK(rd(SCE_CTRL_SQUARE | VITA_CTRL_INTERCEPTED_BIT) == 0, "intercepted input is neutral");

    /* PS TV: two pads, then one leaves */
    neutral();
    f_pstv = 1;
    s_initialized = 0;
    s_hh_last_map = NULL;
    memset(f_type, 0, sizeof(f_type));
    f_type[1] = SCE_CTRL_TYPE_DS4; f_type[2] = SCE_CTRL_TYPE_DS3;
    PADInit();
    melee_vita_pad_scene(1);
    for (i = 0; i < 8; ++i)
        PADRead(st);
    f_pad[1].buttons = SCE_CTRL_CROSS;
    f_pad[2].buttons = SCE_CTRL_R1;
    f_pad[2].lt = 120;
    PADRead(st);
    CHECK(st[0].button == PAD_BUTTON_A && st[1].button == PAD_TRIGGER_Z, "PS TV p1/p2 %x %x", st[0].button, st[1].button);
    CHECK(st[1].triggerLeft > 1 && st[1].triggerLeft < 140, "half L2 is a light shield: %d", st[1].triggerLeft);
    CHECK(st[2].err == PAD_ERR_NO_CONTROLLER && st[3].err == PAD_ERR_NO_CONTROLLER, "empty ports");
    f_type[2] = SCE_CTRL_TYPE_UNPAIRED;
    for (i = 0; i < 8; ++i)
        PADRead(st);
    CHECK(st[1].err == PAD_ERR_NO_CONTROLLER && st[1].button == 0, "unplugged pad leaves");

    printf("pad runtime: %s (%d failures)\n", fails ? "FAILED" : "all passed", fails);
    return fails != 0;
}
