/* SPDX-License-Identifier: GPL-3.0-or-later */
/* pad.c itself against a fake SceCtrl: matches, menus, pause overlay, PS TV, 4-zone rear touch + 30 Hz latch,
 * Short Hop / Full Hop / Light Shield Mod, remappable D-pad, C-stick, triggers, multi-sample LatchTaps,
 * handheld Extra Controllers (Auto / Mirror P1 / Own Players), per-port PS TV layouts, and live telemetry. */
#define _PSP2COMMON_CTRL_H_ 1
#define SCE_KERNEL_MODEL_VITATV 0x20000
int sceKernelGetModelForCDialog(void);

#include <stdlib.h>
#include <stdio.h>

#include "../src/pad.c"
void melee_pad_script(PADStatus* st) { (void) st; } /* pad_script.c: test builds only */
int melee_pad_script_touch(int* x, int* y) { (void) x; (void) y; return 0; }
static bool f_touch_menus = true;
bool melee_vita_touch_menus(void) { return f_touch_menus; }
static int f_mntouch_clobber;
void mnTouch_Pads(PADStatus* st)
{
    /* When f_mntouch_clobber is armed, verify pad.c isolates matches from Touch in Menus! */
    if (f_mntouch_clobber && st->err == PAD_ERR_NONE) {
        st->stickX = 0;
        st->stickY = 0;
        st->button = 0;
    }
}
#include "../src/hdset_pad.c"

static SceCtrlData f_pad[6];
static SceCtrlData f_pad_hist[6][4];
static int f_pad_hist_n[6]; /* > 0: return multi-sample buffer for this port */
static uint8_t f_type[5];
static int f_pstv;
static uint64_t f_now;
static MeleeOptions f_opts;
static int f_sampling_mode;
static int f_sampling_mode_ext;
static int f_sampling_calls;
static int f_sampling_ext_calls;
static int f_reject_wide;      /* simulate plugin/fw rejecting ANALOG_WIDE -> must fall back to ANALOG */
static int f_reject_multi_ext2; /* simulate plugin failing Ext2 when count > 1 -> must fall back to count == 1 */

int sceKernelGetModelForCDialog(void) { return f_pstv ? SCE_KERNEL_MODEL_VITATV : 0; }
int sceKernelIsPSVitaTV(void) { return f_pstv; }
uint64_t sceKernelGetProcessTimeWide(void) { return f_now += 16667; }
int sceKernelDelayThread(SceUInt us) { (void) us; return 0; }
int sceCtrlSetSamplingMode(int m)
{
    ++f_sampling_calls;
    if (f_reject_wide && m == SCE_CTRL_MODE_ANALOG_WIDE) return -1;
    f_sampling_mode = m;
    return 0;
}
int sceCtrlSetSamplingModeExt(int m)
{
    ++f_sampling_ext_calls;
    if (f_reject_wide && m == SCE_CTRL_MODE_ANALOG_WIDE) return -1;
    f_sampling_mode_ext = m;
    return 0;
}
static int peek(int port, SceCtrlData* d, int n)
{
    if (port < 0 || port >= 6 || n <= 0) return 0;
    if (f_pad_hist_n[port] > 0) {
        int const cnt = f_pad_hist_n[port] < n ? f_pad_hist_n[port] : n;
        memcpy(d, f_pad_hist[port], sizeof(*d) * (size_t) cnt);
        return cnt;
    }
    *d = f_pad[port];
    return 1;
}
int sceCtrlPeekBufferPositive(int p, SceCtrlData* d, int n) { return peek(p, d, n); }
int sceCtrlPeekBufferPositive2(int p, SceCtrlData* d, int n) { return peek(p, d, n); }
int sceCtrlPeekBufferPositiveExt2(int p, SceCtrlData* d, int n)
{
    if (f_reject_multi_ext2 && n > 1) return -1;
    return peek(p, d, n);
}
int sceCtrlSetActuator(int p, const SceCtrlActuator* a) { (void) p; (void) a; return 0; }
int sceCtrlGetControllerPortInfo(SceCtrlPortInfo* i) { memcpy(i->port, f_type, sizeof(f_type)); return 0; }
static int f_back_reads;          /* sceTouchPeek calls on the rear panel */
static int f_back_x = -1, f_back_y; /* one finger on it, or -1 */
static int f_front;               /* the screen's own panel answers */
static SceTouchData f_front_buf[8];
static int f_front_n;
int sceTouchSetSamplingState(int a, int b) { (void) b; return a == SCE_TOUCH_PORT_BACK || f_front ? 0 : -1; }
int sceTouchGetPanelInfo(int a, SceTouchPanelInfo* p)
{
    if (a != SCE_TOUCH_PORT_BACK && !f_front) return -1;
    memset(p, 0, sizeof(*p));
    p->maxDispX = 1919;
    p->minDispY = a == SCE_TOUCH_PORT_BACK ? 108 : 0;
    p->maxDispY = a == SCE_TOUCH_PORT_BACK ? 889 : 1087;
    return 0;
}
int sceTouchPeek(int a, SceTouchData* d, unsigned n)
{
    if (a != SCE_TOUCH_PORT_BACK) {
        if (!f_front || (int) n < f_front_n) return 0;
        memcpy(d, f_front_buf, sizeof(*d) * (size_t) f_front_n);
        return f_front_n;
    }
    ++f_back_reads;
    memset(d, 0, sizeof(*d));
    if (f_back_x >= 0) {
        d->reportNum = 1;
        d->report[0].x = (int16_t) f_back_x;
        d->report[0].y = (int16_t) f_back_y;
    }
    return 1;
}
const MeleeOptions* melee_options_get(void) { return &f_opts; }
static int f_ucf = 1;
int melee_options_ucf_enabled(void) { return f_ucf; }

static int fails;
#define CHECK(c, ...) do { if (!(c)) { ++fails; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static PADStatus st[PAD_MAX_CONTROLLERS];
static u16 rd(uint32_t buttons) { f_pad[0].buttons = buttons; PADRead(st); return st[0].button; }
static void neutral(void)
{
    int i;
    for (i = 0; i < 6; ++i) {
        memset(&f_pad[i], 0, sizeof(f_pad[i]));
        f_pad[i].lx = f_pad[i].ly = f_pad[i].rx = f_pad[i].ry = 128;
        f_pad_hist_n[i] = 0;
    }
}

int main(void)
{
    int i;
    memset(&f_opts, 0, sizeof f_opts);
    f_opts.stick_map = 1; f_opts.stick_deadzone = 3; f_opts.stick_reach = 5; f_opts.stick_notch = 4; f_opts.lightshield = 4;
    f_opts.cstick_deadzone = 4; f_opts.cstick_reach = 5; f_opts.trigger_hard_press = 175; f_opts.rear_debounce = 2;
    neutral();
    f_type[0] = SCE_CTRL_TYPE_PHY;
    PADInit();

    /* 1. First-run verification (missing settings.bin & missing control-settings.bin):
     *    Analog stick, C-stick, D-pad, face/shoulder buttons, sampling mode arming, and match touch isolation MUST work on launch #1! */
    CHECK(f_sampling_mode == SCE_CTRL_MODE_ANALOG_WIDE && f_sampling_mode_ext == SCE_CTRL_MODE_ANALOG_WIDE,
          "PADInit arms ANALOG_WIDE: %d %d", f_sampling_mode, f_sampling_mode_ext);
    CHECK(melee_vita_pad_action_count() == MELEE_VITA_ACTION_COUNT && melee_vita_pad_phys_count() == MELEE_VITA_BUTTON_COUNT,
          "runtime action/phys counts exported");
    {
        /* M5: First scene entry (even menus = 0!) MUST re-arm SceCtrl analog sampling on launch #1 */
        int calls_before = f_sampling_calls;
        melee_vita_pad_scene(0);
        PADRead(st);
        CHECK(f_sampling_calls > calls_before, "first menu entry re-arms SceCtrl analog sampling");
        calls_before = f_sampling_calls;
        melee_vita_pad_scene(1);
        f_mntouch_clobber = 1; /* verify mnTouch_Pads can NEVER clobber stick/D-pad during a match */
        f_pad[0].lx = 128 + 111; f_pad[0].ly = 128;
        f_pad[0].rx = 128;       f_pad[0].ry = 128 - 111;
        f_pad[0].buttons = SCE_CTRL_LEFT | SCE_CTRL_SQUARE;
        PADRead(st);
        CHECK(f_sampling_calls > calls_before, "entering a match re-arms SceCtrl analog sampling");
        CHECK(st[0].err == PAD_ERR_NONE && st[0].stickX == 80 && st[0].stickY == 0,
              "first-run in-match left stick reads cleanly: (%d,%d)", st[0].stickX, st[0].stickY);
        CHECK(st[0].substickX == 0 && st[0].substickY == 80,
              "first-run in-match C-stick reads cleanly: (%d,%d)", st[0].substickX, st[0].substickY);
        CHECK(st[0].button == (PAD_BUTTON_LEFT | PAD_BUTTON_A),
              "first-run in-match D-pad + Attack read cleanly (and mnTouch isolated): %x", st[0].button);
        /* Returning from VITA_CTRL_INTERCEPTED_BIT (PS button / LiveArea / system dialog) MUST re-arm analog sampling */
        calls_before = f_sampling_calls;
        f_pad[0].buttons = VITA_CTRL_INTERCEPTED_BIT;
        PADRead(st);
        f_pad[0].buttons = 0;
        PADRead(st);
        CHECK(f_sampling_calls > calls_before, "exiting VITA_CTRL_INTERCEPTED_BIT re-arms SceCtrl analog sampling");
        /* Explicit dialog teardown re-arm (e.g. sceImeDialogTerm / sceNetCheckDialogTerm) MUST re-arm even without INTERCEPTED_BIT */
        f_sampling_mode = 0; f_sampling_mode_ext = 0;
        calls_before = f_sampling_calls;
        melee_vita_pad_rearm_sampling();
        PADRead(st);
        CHECK(f_sampling_calls > calls_before && f_sampling_mode == SCE_CTRL_MODE_ANALOG_WIDE && f_sampling_mode_ext == SCE_CTRL_MODE_ANALOG_WIDE,
              "melee_vita_pad_rearm_sampling re-arms ANALOG_WIDE on next PADRead: %d %d", f_sampling_mode, f_sampling_mode_ext);
        /* Drain remaining re-arm window (3 polls total) and confirm normal polling stops calling sceCtrlSetSamplingMode */
        PADRead(st);
        PADRead(st);
        calls_before = f_sampling_calls;
        PADRead(st);
        CHECK(f_sampling_calls == calls_before, "re-arm window settles cleanly to 0 extra syscalls");
        /* Fallback: if ANALOG_WIDE is rejected, falls back to SCE_CTRL_MODE_ANALOG instead of staying DIGITAL! */
        f_reject_wide = 1;
        f_sampling_mode = 0; f_sampling_mode_ext = 0;
        arm_ctrl_sampling();
        CHECK(f_sampling_mode == SCE_CTRL_MODE_ANALOG && f_sampling_mode_ext == SCE_CTRL_MODE_ANALOG,
              "ANALOG_WIDE rejection falls back to SCE_CTRL_MODE_ANALOG: %d %d", f_sampling_mode, f_sampling_mode_ext);
        f_reject_wide = 0;
        arm_ctrl_sampling();
        /* Fallback: if plugin rejects Ext2 count > 1, read_port_multi falls back cleanly to count == 1! */
        f_reject_multi_ext2 = 1;
        f_pad[0].lx = 128 - 111; f_pad[0].ly = 128; f_pad[0].buttons = SCE_CTRL_RIGHT;
        PADRead(st);
        CHECK(st[0].err == PAD_ERR_NONE && st[0].stickX == -80 && st[0].button == PAD_BUTTON_RIGHT,
              "Ext2 count>1 failure falls back to count=1 cleanly: err=%d sx=%d btn=%x", st[0].err, st[0].stickX, st[0].button);
        f_reject_multi_ext2 = 0;
        f_mntouch_clobber = 0;
        neutral();
    }

    /* 1b. Match, Default (Brawler) layout */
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
    CHECK(rd(SCE_CTRL_UP) == PAD_BUTTON_UP, "D-Up defaults to Taunt/Up");

    /* 2. 4-zone rear panel: unread while unbound, resting finger ignored, debounce=2 (default), debounce=1, 4 quadrants, 30 Hz latch */
    f_back_x = 1300; f_back_y = 300; /* TR */
    for (i = 0; i < 6; ++i)
        CHECK(rd(0) == 0, "unbound rear must do nothing");
    CHECK(f_back_reads == 0, "unbound rear panel read %d times", f_back_reads);

    s_mapping[0][MELEE_VITA_BUTTON_L] = MELEE_VITA_ACTION_UNBOUND;
    s_mapping[0][MELEE_VITA_BUTTON_REAR_TR] = MELEE_VITA_ACTION_Z;
    s_mapping[0][MELEE_VITA_BUTTON_REAR_BL] = MELEE_VITA_ACTION_LIGHT_SHIELD;
    refresh_rear_wanted();
    /* Resting finger at TR ignored until lifted */
    for (i = 0; i < 5; ++i)
        CHECK(rd(0) == 0, "resting finger must not grab");
    f_back_x = -1; rd(0); rd(0);
    /* Default debounce = 2: 1st read 0, 2nd read fires Z! */
    f_back_x = 1300; f_back_y = 300; /* TR */
    CHECK(rd(0) == 0, "debounce=2: 1st read silent");
    CHECK(rd(0) == PAD_TRIGGER_Z, "debounce=2: 2nd read grabs");
    f_back_x = -1;
    CHECK(rd(0) == PAD_TRIGGER_Z, "1 empty read keeps held");
    CHECK(rd(0) == 0, "2nd empty releases");
    /* Debounce = 1: BL fires Light Shield on 1st read (16.7 ms)! */
    f_opts.rear_debounce = 1;
    f_back_x = 600; f_back_y = 700; /* BL (panel Y 108..889, mid=498) */
    CHECK(rd(0) == 0 && st[0].triggerLeft == melee_pad_light_shield_value(4), "debounce=1 BL light shield: %u", st[0].triggerLeft);
    f_back_x = -1; rd(0); rd(0);
    /* 30 Hz rear touch latch inside melee_vita_pad_latch()! */
    f_opts.rear_debounce = 2;
    f_back_x = 1300; f_back_y = 300; /* TR held at odd refresh */
    melee_vita_pad_latch(); /* latches TR raw mask */
    f_back_x = 1300; f_back_y = 300; /* still held at delivery */
    CHECK(rd(0) == 0, "30 Hz tick 0 consumes odd-refresh rear latch (on=1)");
    CHECK(rd(0) == PAD_TRIGGER_Z, "30 Hz tick 1 reads fresh rear (on=2 -> fires!)");
    f_back_x = -1; rd(0); rd(0);
    /* Grip edges ignored */
    f_back_x = 1850; f_back_y = 300;
    for (i = 0; i < 6; ++i) CHECK(rd(0) == 0, "right grip edge ignored");
    f_back_x = 1300; f_back_y = 860;
    for (i = 0; i < 6; ++i) CHECK(rd(0) == 0, "bottom edge ignored");
    f_back_x = -1;
    melee_vita_pad_reset_mapping();
    f_back_reads = 0;
    rd(0);
    CHECK(f_back_reads == 0, "unread after reset");
    (void) hdset_map_listen_port(0);
    rd(0);
    CHECK(f_back_reads == 1, "listening reads the panel");

    /* 3. SHORT_HOP (1-tick X pulse), FULL_HOP (6-tick Y pulse), LIGHT_SHIELD_MOD, and remappable D-pad */
    {
        melee_vita_pad_reset_mapping();
        CHECK(melee_vita_pad_bind_mapping(MELEE_VITA_BUTTON_D_UP, MELEE_VITA_ACTION_SHORT_HOP), "bind D_UP=SHORT_HOP");
        CHECK(melee_vita_pad_bind_mapping(MELEE_VITA_BUTTON_D_DOWN, MELEE_VITA_ACTION_FULL_HOP), "bind D_DOWN=FULL_HOP");
        CHECK(melee_vita_pad_bind_mapping(MELEE_VITA_BUTTON_SELECT, MELEE_VITA_ACTION_LIGHT_SHIELD_MOD), "bind SELECT=LIGHT_SHIELD_MOD (L/R twin rule!)");
        melee_vita_pad_scene(1);
        rd(0);

        /* SHORT_HOP held 4 ticks: emits PAD_BUTTON_X ONLY on tick 0 */
        CHECK(rd(SCE_CTRL_UP) == PAD_BUTTON_X, "SHORT_HOP tick 0 emits X");
        CHECK(rd(SCE_CTRL_UP) == 0, "SHORT_HOP tick 1 releases even while held");
        CHECK(rd(SCE_CTRL_UP) == 0, "SHORT_HOP tick 2 stays released");
        CHECK(rd(0) == 0, "SHORT_HOP release");
        CHECK(rd(SCE_CTRL_UP) == PAD_BUTTON_X, "SHORT_HOP re-press fires 1 tick again");
        CHECK(rd(0) == 0, "SHORT_HOP clean");

        /* FULL_HOP quick 1-tick tap: holds PAD_BUTTON_Y for EXACTLY 9 ticks (0..8, covers Bowser 8f jumpsquat), then 0 on tick 9 */
        CHECK(rd(SCE_CTRL_DOWN) == PAD_BUTTON_Y, "FULL_HOP tick 0");
        for (i = 1; i < 9; ++i)
            CHECK(rd(0) == PAD_BUTTON_Y, "FULL_HOP tick %d stays held after release", i);
        CHECK(rd(0) == 0, "FULL_HOP tick 9 releases cleanly");

        /* LIGHT_SHIELD_MOD: alone -> 0; held with R shield -> clears PAD_TRIGGER_R, sets analog triggerLeft */
        CHECK(rd(SCE_CTRL_SELECT) == 0 && st[0].triggerLeft == 0 && st[0].triggerRight == 0, "LS_MOD alone does nothing");
        CHECK(rd(SCE_CTRL_SELECT | SCE_CTRL_R1) == 0 &&
              st[0].triggerLeft == melee_pad_light_shield_value(4) &&
              st[0].triggerRight == 0,
              "LS_MOD + R converts hard shield to light shield: btn=%x L=%u R=%u",
              st[0].button, st[0].triggerLeft, st[0].triggerRight);
        rd(0);

        /* Outside match (menus): D-Up reverts to standard GC PAD_BUTTON_UP for safe menu navigation! */
        melee_vita_pad_scene(0);
        rd(0);
        CHECK(rd(SCE_CTRL_UP) == PAD_BUTTON_UP, "D-Up navigates menus even when remapped in match");
        melee_vita_pad_scene(1);
        melee_vita_pad_reset_mapping();
    }

    /* 3b. Shield + Jump -> Grab / JC Grab chord (u/jsalv24: Classic dual-shield L/R layout) */
    {
        CHECK(hdset_map_preset_apply_port(0, MELEE_VITA_PRESET_HANDHELD_CLASSIC), "Classic dual-shield preset");
        /* Classic: Square = X (Jump), L1 = L (Shield), R1 = R (Shield) */
        melee_vita_pad_scene(1);
        rd(0);

        /* Mode 0 (Off): same-frame R+X emits both R and X, zero grab */
        f_opts.shield_jump_grab = 0;
        CHECK(rd(SCE_CTRL_R1 | SCE_CTRL_SQUARE) == (PAD_TRIGGER_R | PAD_BUTTON_X), "SJG off: normal R+X");
        rd(0);

        /* Mode 1 (GRAB): same-frame R+X -> Z cleanly */
        f_opts.shield_jump_grab = 1;
        CHECK(rd(SCE_CTRL_R1 | SCE_CTRL_SQUARE) == PAD_TRIGGER_Z && st[0].triggerLeft == 0 && st[0].triggerRight == 0,
              "SJG mode 1 same-frame R+X -> Z: btn=%x L=%u R=%u", st[0].button, st[0].triggerLeft, st[0].triggerRight);
        rd(0);

        /* Mode 1: Wavedash (X tick 0, X tick 1, X+R tick 2) -> ZERO grab, normal R shield/airdodge! */
        CHECK(rd(SCE_CTRL_SQUARE) == PAD_BUTTON_X, "SJG wavedash2 tick 0 X");
        CHECK(rd(SCE_CTRL_SQUARE) == PAD_BUTTON_X, "SJG wavedash2 tick 1 X");
        CHECK(rd(SCE_CTRL_SQUARE | SCE_CTRL_R1) == (PAD_BUTTON_X | PAD_TRIGGER_R) && st[0].triggerRight == 255,
              "SJG wavedash2 tick 2 R normal: btn=%x", st[0].button);
        rd(0);

        /* Mode 1: Wavedash (X tick 0, release ticks 1..2, R tick 3) -> ZERO grab, normal R! */
        CHECK(rd(SCE_CTRL_SQUARE) == PAD_BUTTON_X, "SJG wavedash3 tick 0 X");
        CHECK(rd(0) == 0, "SJG wavedash3 tick 1");
        CHECK(rd(0) == 0, "SJG wavedash3 tick 2");
        CHECK(rd(SCE_CTRL_R1) == PAD_TRIGGER_R && st[0].triggerRight == 255, "SJG wavedash3 tick 3 R normal: %x", st[0].button);
        rd(0);

        /* Mode 1: Jump OOS (L held ticks 0..2, L+X tick 3) -> ZERO grab, normal OOS jump! */
        CHECK(rd(SCE_CTRL_L1) == PAD_TRIGGER_L, "SJG OOS tick 0 L");
        CHECK(rd(SCE_CTRL_L1) == PAD_TRIGGER_L, "SJG OOS tick 1 L");
        CHECK(rd(SCE_CTRL_L1) == PAD_TRIGGER_L, "SJG OOS tick 2 L");
        CHECK(rd(SCE_CTRL_L1 | SCE_CTRL_SQUARE) == (PAD_TRIGGER_L | PAD_BUTTON_X),
              "SJG OOS tick 3 jump normal: %x", st[0].button);
        rd(0);

        /* Mode 1: 1-frame stagger X tick 0 + R tick 1 -> Z! */
        CHECK(rd(SCE_CTRL_SQUARE) == PAD_BUTTON_X, "SJG stagger X->R tick 0 X");
        CHECK(rd(SCE_CTRL_SQUARE | SCE_CTRL_R1) == PAD_TRIGGER_Z && st[0].triggerRight == 0,
              "SJG stagger X->R tick 1 -> Z: %x", st[0].button);
        rd(0);

        /* Mode 1: 1-frame stagger L tick 0 + X tick 1 -> Z! */
        CHECK(rd(SCE_CTRL_L1) == PAD_TRIGGER_L, "SJG stagger L->X tick 0 L");
        CHECK(rd(SCE_CTRL_L1 | SCE_CTRL_SQUARE) == PAD_TRIGGER_Z && st[0].triggerLeft == 0,
              "SJG stagger L->X tick 1 -> Z: %x", st[0].button);
        rd(0);

        /* Mode 2 (JC GRAB): same-frame R+X -> tick 0 X (no shield), tick 1 Z! */
        f_opts.shield_jump_grab = 2;
        CHECK(rd(SCE_CTRL_R1 | SCE_CTRL_SQUARE) == PAD_BUTTON_X && st[0].triggerRight == 0,
              "SJG mode 2 JC Grab tick 0 -> X: btn=%x R=%u", st[0].button, st[0].triggerRight);
        CHECK(rd(0) == PAD_TRIGGER_Z && st[0].triggerRight == 0,
              "SJG mode 2 JC Grab tick 1 (after release) -> Z: %x", st[0].button);
        rd(0);
        /* Mode 2 while chord stays held on tick 1: tick 0 X, tick 1 Z (clean, no X/R leak) */
        CHECK(rd(SCE_CTRL_R1 | SCE_CTRL_SQUARE) == PAD_BUTTON_X, "SJG mode 2 held tick 0 -> X");
        CHECK(rd(SCE_CTRL_R1 | SCE_CTRL_SQUARE) == PAD_TRIGGER_Z && st[0].triggerRight == 0,
              "SJG mode 2 held tick 1 -> Z: %x", st[0].button);
        rd(0);
        /* Mode 2: 1-frame stagger X tick 0 + R tick 1 -> Z */
        CHECK(rd(SCE_CTRL_SQUARE) == PAD_BUTTON_X, "SJG mode 2 stagger tick 0 -> X");
        CHECK(rd(SCE_CTRL_R1) == PAD_TRIGGER_Z, "SJG mode 2 stagger tick 1 -> Z: %x", st[0].button);
        rd(0);
        /* Mode 2: Wavedash still never grabs */
        CHECK(rd(SCE_CTRL_SQUARE) == PAD_BUTTON_X, "SJG mode 2 wd tick 0");
        CHECK(rd(SCE_CTRL_SQUARE) == PAD_BUTTON_X, "SJG mode 2 wd tick 1");
        CHECK(rd(SCE_CTRL_SQUARE | SCE_CTRL_R1) == (PAD_BUTTON_X | PAD_TRIGGER_R), "SJG mode 2 wd tick 2 normal R");
        rd(0);

        f_opts.shield_jump_grab = 0;
        melee_vita_pad_reset_mapping();
    }

    /* 4. Independent C-stick deadzone vs main stick deadzone + Live Telemetry */
    {
        MeleeVitaPadLiveState ls;
        neutral();
        melee_vita_pad_scene(1);
        f_opts.stick_deadzone = 3;  /* 12 raw */
        f_opts.cstick_deadzone = 6; /* 24 raw */
        f_pad[0].lx = 128 + 20; f_pad[0].ly = 128; /* main > 12 -> moves */
        f_pad[0].rx = 128 + 20; f_pad[0].ry = 128; /* C <= 24 -> zero! */
        PADRead(st);
        CHECK(st[0].stickX > 0 && st[0].substickX == 0, "independent C-stick dz: main=%d c=%d", st[0].stickX, st[0].substickX);
        CHECK(melee_vita_pad_get_live_state(0, &ls), "live telemetry connected");
        CHECK(ls.connected == 1 && ls.raw_x == 20 && ls.mapped_x == st[0].stickX && ls.raw_cx == 20 && ls.mapped_cx == 0,
              "live telemetry values: raw=(%d,%d) map=(%d,%d) c=(%d->%d)", ls.raw_x, ls.raw_y, ls.mapped_x, ls.mapped_y, ls.raw_cx, ls.mapped_cx);
        f_opts.cstick_deadzone = 4;
        neutral();
    }

    /* 5. Multi-sample LatchTaps(count=4): catches a 1-frame tap in sample #1 and does not duplicate on next tick */
    {
        neutral();
        melee_vita_pad_scene(1);
        /* Baseline sample at t=500000 */
        f_pad_hist_n[0] = 1;
        f_pad_hist[0][0] = f_pad[0]; f_pad_hist[0][0].timeStamp = 500000u; f_pad_hist[0][0].buttons = 0u;
        PADRead(st);
        CHECK(st[0].button == 0, "LatchTaps baseline");
        /* Buffer of 3 samples: tap SQUARE arrived at 516667 and released by newest 533333 */
        f_pad_hist_n[0] = 3;
        f_pad_hist[0][0] = f_pad[0]; f_pad_hist[0][0].timeStamp = 533333u; f_pad_hist[0][0].buttons = 0u;
        f_pad_hist[0][1] = f_pad[0]; f_pad_hist[0][1].timeStamp = 516667u; f_pad_hist[0][1].buttons = SCE_CTRL_SQUARE;
        f_pad_hist[0][2] = f_pad[0]; f_pad_hist[0][2].timeStamp = 500000u; f_pad_hist[0][2].buttons = 0u;
        PADRead(st);
        CHECK(st[0].button == PAD_BUTTON_A, "LatchTaps caught 1-frame tap: %x", st[0].button);
        /* Immediate catch-up tick reading same buffer must NOT duplicate */
        PADRead(st);
        CHECK(st[0].button == 0, "LatchTaps did not duplicate on catch-up tick: %x", st[0].button);
        f_pad_hist_n[0] = 0;
        neutral();
    }

    /* 6. Handheld Extra Controllers (Mirror P1 vs Own Players) */
    {
        neutral();
        melee_vita_pad_scene(1);
        f_type[0] = SCE_CTRL_TYPE_PHY;
        f_type[1] = SCE_CTRL_TYPE_DS4;
        f_type[2] = SCE_CTRL_TYPE_DS3;
        s_handheld_port_poll = 0; /* force refresh on next PADRead */
        /* Mirror P1: port 1 mirrors P1 (L2 analog flows to P1), port 2 becomes P2 */
        f_opts.extra_pads = MELEE_VITA_EXTRA_PADS_MIRROR;
        f_pad[0].buttons = SCE_CTRL_SQUARE;
        f_pad[1].lt = 120; /* mirrored onto P1 */
        f_pad[2].buttons = SCE_CTRL_SQUARE; /* P2 */
        PADRead(st);
        CHECK(st[0].err == PAD_ERR_NONE && st[0].button == PAD_BUTTON_A, "Mirror P1: Vita Square attacks");
        CHECK(st[1].err == PAD_ERR_NONE && st[1].button == PAD_BUTTON_A, "Mirror P1: 2nd BT pad is P2");
        CHECK(st[2].err == PAD_ERR_NO_CONTROLLER, "Mirror P1: P3 empty");
        CHECK(melee_vita_pad_rumble_capable() == 1, "Handheld + DS3/DS4 rumble capable");

        /* Own Players: port 1 becomes P2, port 2 becomes P3! */
        f_opts.extra_pads = MELEE_VITA_EXTRA_PADS_OWN;
        f_pad[0].buttons = SCE_CTRL_SQUARE;
        f_pad[1].buttons = SCE_CTRL_CIRCLE;
        f_pad[2].buttons = SCE_CTRL_CROSS;
        PADRead(st);
        CHECK(st[0].err == PAD_ERR_NONE && st[0].button == PAD_BUTTON_A, "Own Players: P1 handheld");
        CHECK(st[1].err == PAD_ERR_NONE && st[1].button == PAD_BUTTON_B, "Own Players: P2 BT port 1");
        CHECK(st[2].err == PAD_ERR_NONE && st[2].button == PAD_BUTTON_X, "Own Players: P3 BT port 2");
        f_type[1] = SCE_CTRL_TYPE_UNPAIRED; f_type[2] = SCE_CTRL_TYPE_UNPAIRED;
        s_handheld_port_poll = 0;
        f_opts.extra_pads = MELEE_VITA_EXTRA_PADS_AUTO;
        neutral();
        s_ext_seen = true;
        PADRead(st);
        CHECK(!melee_vita_pad_ext_buttons_seen(), "BT pad disconnect clears ext_buttons_seen");
    }

    /* 7. Pause quit/retry, stale button drop, menu overlay, menu stick, front touch, intercepted */
    melee_vita_pad_scene(1);
    hdset_pause_keys_reset();
    rd(SCE_CTRL_START); CHECK(!hdset_pause_quit(0), "the START that paused");
    rd(0); CHECK(!hdset_pause_quit(0), "nothing held");
    rd(SCE_CTRL_L1 | SCE_CTRL_R1); CHECK(!hdset_pause_quit(0), "L+R alone");
    rd(SCE_CTRL_L1 | SCE_CTRL_R1 | SCE_CTRL_START); CHECK(hdset_pause_quit(0), "L+R+START quits");
    rd(SCE_CTRL_CROSS);
    melee_vita_pad_scene(0);
    CHECK(rd(SCE_CTRL_CROSS) == 0, "held jump must not confirm");
    CHECK(rd(0) == 0, "released");
    CHECK(rd(SCE_CTRL_CROSS) == PAD_BUTTON_A, "fresh Cross confirms");
    CHECK(rd(SCE_CTRL_SQUARE | VITA_CTRL_INTERCEPTED_BIT) == 0, "intercepted input is neutral");

    /* 8. PS TV: per-port layouts, trigger modes (Analog+Click / Digital Only / Analog Only), live telemetry, unplug */
    neutral();
    f_pstv = 1;
    s_initialized = 0;
    s_hh_last_map = NULL;
    memset(f_type, 0, sizeof(f_type));
    f_type[1] = SCE_CTRL_TYPE_DS4; f_type[2] = SCE_CTRL_TYPE_DS3;
    PADInit();
    melee_vita_pad_scene(1);
    /* Give Port 1 (P2) Swapped Face preset while Port 0 (P1) keeps PS TV Default! */
    CHECK(hdset_map_preset_apply_port(1, MELEE_VITA_PRESET_PSTV_GAMECUBE), "PS TV per-port preset on P2");
    for (i = 0; i < 8; ++i) PADRead(st);
    f_pad[1].buttons = SCE_CTRL_SQUARE; /* P1 Default: Square = X */
    f_pad[2].buttons = SCE_CTRL_SQUARE; /* P2 Swapped Face: Square = B */
    f_pad[2].lt = 120;
    f_opts.trigger_mode = MELEE_VITA_TRIG_ANALOG_CLICK;
    f_opts.trigger_hard_press = 175;
    PADRead(st);
    CHECK(st[0].button == PAD_BUTTON_X && st[1].button == PAD_BUTTON_B, "PS TV per-port layouts: p1=%x p2=%x", st[0].button, st[1].button);
    CHECK(st[1].triggerLeft > 1 && st[1].triggerLeft < 140, "half L2 is light shield: %d", st[1].triggerLeft);
    /* Digital Only trigger mode: raw 63 -> 0, raw 64 -> digital + 255 */
    f_opts.trigger_mode = MELEE_VITA_TRIG_DIGITAL_ONLY;
    f_pad[1].buttons = 0; f_pad[1].lt = 63;
    PADRead(st);
    CHECK((st[0].button & PAD_TRIGGER_L) == 0 && st[0].triggerLeft == 0, "Digital Only 63 zero analog");
    f_pad[1].lt = 64;
    PADRead(st);
    CHECK((st[0].button & PAD_TRIGGER_L) != 0 && st[0].triggerLeft == 255, "Digital Only 64 instant click");
    /* Analog Only trigger mode: raw 255 -> 140 analog, NO digital click */
    f_opts.trigger_mode = MELEE_VITA_TRIG_ANALOG_ONLY;
    f_pad[1].lt = 255;
    PADRead(st);
    CHECK((st[0].button & PAD_TRIGGER_L) == 0 && st[0].triggerLeft == 140, "Analog Only 255 no click: btn=%x L=%u", st[0].button, st[0].triggerLeft);
    {
        MeleeVitaPadLiveState ls;
        CHECK(hdset_pad_get_live_state(0, &ls) && ls.ext_pad == 1 && ls.raw_lt == 255 && ls.analog_l == 140 && ls.digital_l == 0,
              "PS TV live telemetry trigger state");
    }
    /* H1: PS TV match-quit works via physical L1+R1+START AND L2+R2+START even in Analog Only trigger mode! */
    hdset_pause_keys_reset();
    f_pad[1].buttons = 0; PADRead(st); CHECK(!hdset_pause_quit(0), "PS TV pause idle");
    f_pad[1].buttons = SCE_CTRL_L1 | SCE_CTRL_R1; PADRead(st); CHECK(!hdset_pause_quit(0), "PS TV L1+R1 alone");
    f_pad[1].buttons = SCE_CTRL_L1 | SCE_CTRL_R1 | SCE_CTRL_START; PADRead(st); CHECK(hdset_pause_quit(0), "PS TV L1+R1+START quits");
    hdset_pause_keys_reset();
    f_pad[1].buttons = 0; PADRead(st); (void) hdset_pause_quit(0);
    f_pad[1].buttons = SCE_CTRL_L2 | SCE_CTRL_R2 | SCE_CTRL_START; PADRead(st); CHECK(hdset_pause_quit(0), "PS TV L2+R2+START quits");
    f_type[2] = SCE_CTRL_TYPE_UNPAIRED;
    for (i = 0; i < 8; ++i) PADRead(st);
    CHECK(st[1].err == PAD_ERR_NO_CONTROLLER && st[1].button == 0, "unplugged pad leaves");

    /* UCF is read by the game only: the pad samples, which are what a networked match sends, are the same bytes with it on or off */
    {
        static PADStatus sent[2][17 * 17][PAD_MAX_CONTROLLERS];
        int pass, k, j;
        f_type[2] = SCE_CTRL_TYPE_DS4;
        for (pass = 0; pass < 2; ++pass) {
            f_ucf = pass == 0;
            neutral();
            for (k = 0; k < 8; ++k) PADRead(st);
            for (k = 0; k < 17; ++k)
                for (j = 0; j < 17; ++j) {
                    f_pad[1].lx = (unsigned char) (k * 255 / 16);
                    f_pad[1].ly = (unsigned char) (j * 255 / 16);
                    f_pad[1].buttons = (j & 4) ? SCE_CTRL_L2 : 0;
                    memset(st, 0, sizeof st);
                    PADRead(st);
                    memcpy(sent[pass][k * 17 + j], st, sizeof st);
                }
        }
        CHECK(memcmp(sent[0], sent[1], sizeof sent[0]) == 0, "UCF on/off changes the pad sample");
        CHECK(sent[0][0][0].stickX != 0 || sent[0][0][0].stickY != 0, "the sweep reaches port 1");
        f_ucf = 1;
    }

    printf("pad runtime: %s (%d failures)\n", fails ? "FAILED" : "all passed", fails);
    return fails != 0;
}
