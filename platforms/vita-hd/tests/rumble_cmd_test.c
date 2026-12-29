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
static int A[64][3],nA; int sceCtrlSetActuator(int p, const SceCtrlActuator* a) { if(nA<64){A[nA][0]=p;A[nA][1]=a->small;A[nA][2]=a->large;} nA++; return 0; }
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
int melee_options_ucf_enabled(void) { return 1; }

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

/* The game's motor commands (dolphin/pad.h) must reach the DS3/DS4 the right way round. */
static void polls(int n) { while (n-- > 0) PADRead(st); }
int main(void)
{
    memset(&f_opts, 0, sizeof f_opts);
    f_opts.stick_map = 1; f_opts.stick_deadzone = 3; f_opts.stick_reach = 5; f_opts.rumble = 6; f_opts.rear_debounce = 2; f_opts.trigger_hard_press = 175;
    neutral(); f_pstv = 1; f_type[0] = SCE_CTRL_TYPE_VIRT; f_type[1] = SCE_CTRL_TYPE_DS4;
    PADInit();
    nA = 0; PADControlMotor(0, PAD_MOTOR_STOP_HARD); polls(120); CHECK(nA == 0, "idle (STOP_HARD) drives the motor: %d calls, first %d/%d", nA, A[0][1], A[0][2]);
    nA = 0; PADControlMotor(0, PAD_MOTOR_STOP); polls(120); CHECK(nA == 0 || A[nA-1][2] == 0, "STOP drives the motor");
    nA = 0; PADControlMotor(0, PAD_MOTOR_RUMBLE); polls(41); CHECK(nA == 3 && A[0][2] == 150, "RUMBLE: %d calls, large %d", nA, A[0][2]);
    nA = 0; PADControlMotor(0, PAD_MOTOR_STOP_HARD); polls(41); CHECK(nA == 1 && A[0][2] == 0, "stop after a rumble: %d calls, large %d", nA, A[0][2]);
    printf("rumble_cmd_test: %d failure(s)\n", fails); return fails != 0;
}
