/* PC / Vita only: the touch screen in Melee's menus (see mntouch.h). */
#include "mntouch.h"

#ifdef TARGET_PC

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <melee/lb/lbvector.h>
#include <sysdolphin/baselib/cobj.h>
#include "pc/pc.h"

extern bool melee_vita_pad_touch_triggered(int* x, int* y) __attribute__((weak)); /* pad.c: a new finger, 960x544 */
extern bool melee_vita_touch_menus(void) __attribute__((weak));                   /* options.c: HD Settings, TOUCH IN MENUS */
extern bool pc_net_stats(int* ping_ms, int* delay_frames, unsigned* rollbacks);

typedef enum Kind { K_ROW, K_TAB, K_BUTTON } Kind;
typedef struct Spot {
    float x, y, w, h;
    float hx, hw;   /* where a finger counts: the whole width, or a part of a row */
    u8 kind, sel;
    u16 press;
} Spot;
#define MAX_SPOTS 96

/* The game thread fills `build` and reads the pads, both on the same thread. */
static Spot build[MAX_SPOTS], shown[MAX_SPOTS];
static int n_build, n_shown, shown_age;
static bool built;

static struct {
    bool on;
    Spot to;        /* the tapped thing, by its place */
    int gap;        /* samples to leave empty after a press */
    int wait;       /* samples until the last press counts as lost */
    int steps, lost;
    Spot from;      /* the selected thing when the last press went out */
} walk;

/* One entry a game tick, one taken a pad sample: at Frame Rate 30 two samples are read, then two ticks run. */
static struct { s8 sx, sy; u16 press; } drive[4];
static int n_drive;
static bool tap_on;
static float tap_x, tap_y;
static int own_age = 99; /* samples since a free-cursor screen asked for taps */
static bool pad_busy;
static u32 any_press; /* mnTouch_Anywhere */
static int any_age = 99;

static bool enabled(void) { return melee_vita_pad_touch_triggered != NULL && (melee_vita_touch_menus == NULL || melee_vita_touch_menus()); }

int mnTouch_Delay(void)
{
    int ping, delay = 0;
    if (!pc_net_stats(&ping, &delay, NULL)) delay = 0;
    if (delay < 0) delay = 0;
    if (delay > 20) delay = 20;
    return 1 + delay;
}

void mnTouch_Begin(void)
{
    n_build = 0;
    built = true;
}

static void add(int kind, float x, float y, float w, float h, bool sel, u32 press)
{
    Spot* s;
    if (n_build >= MAX_SPOTS) return;
    s = &build[n_build++];
    s->x = s->hx = x; s->y = y; s->w = s->hw = w; s->h = h;
    s->kind = (u8) kind;
    s->sel = sel;
    s->press = (u16) press;
}

void mnTouch_Row(float x, float y, float w, float h, bool selected, u32 press) { add(K_ROW, x, y, w, h, selected, press); }
void mnTouch_RowPart(float x, float w, u32 press)
{
    if (n_build == 0 || n_build >= MAX_SPOTS) return;
    build[n_build] = build[n_build - 1];
    build[n_build].hx = x;
    build[n_build].hw = w;
    build[n_build].press = (u16) press;
    n_build++;
}
void mnTouch_Tab(float x, float y, float w, float h, bool selected) { add(K_TAB, x, y, w, h, selected, 0); }
void mnTouch_Button(float x, float y, float w, float h, u32 press) { add(K_BUTTON, x, y, w, h, false, press); }

void mnTouch_BackTab(void)
{
    if (built) return;
    mnTouch_Begin();
    mnTouch_Button(-20.0f, 14.0f, 430.0f, 62.0f, PAD_BUTTON_B);
}

void mnTouch_Anywhere(u32 press)
{
    any_press = press;
    any_age = 0;
}

bool mnTouch_TakeTap(float* x, float* y)
{
    own_age = 0;
    if (!tap_on) return false;
    tap_on = false;
    *x = tap_x;
    *y = tap_y;
    return true;
}

void mnTouch_Drive(int stick_x, int stick_y, u32 press)
{
    if (n_drive == 4) memmove(drive, drive + 1, sizeof drive[0] * (size_t) --n_drive);
    drive[n_drive].sx = (s8) stick_x;
    drive[n_drive].sy = (s8) stick_y;
    drive[n_drive].press = (u16) press;
    n_drive++;
}

bool mnTouch_PadBusy(void) { return pad_busy; }

/* ---- places ---- */
bool mnTouch_ToCanvas(HSD_CObj* cobj, float wx, float wy, float wz, float* x, float* y)
{
    Vec3 p = { wx, wy, wz }, s = { 0, 0, 0 };
    if (cobj == NULL || lbVector_WorldToScreen(cobj, &p, &s, 0) == NULL) return false;
    if (!(s.x > -4000.0f && s.x < 4000.0f && s.y > -4000.0f && s.y < 4000.0f)) return false;
    *x = s.x;
    *y = s.y;
    return true;
}

bool mnTouch_ToWorld(HSD_CObj* cobj, float wz, float x, float y, float* wx, float* wy)
{
    float ox, oy, ax, ay, bx, by, det, dx, dy;
    /* the menus' cameras look straight at the page: a plane of it maps to the picture without perspective */
    if (!mnTouch_ToCanvas(cobj, 0, 0, wz, &ox, &oy) || !mnTouch_ToCanvas(cobj, 10, 0, wz, &ax, &ay) || !mnTouch_ToCanvas(cobj, 0, 10, wz, &bx, &by)) return false;
    ax = (ax - ox) * 0.1f; ay = (ay - oy) * 0.1f;
    bx = (bx - ox) * 0.1f; by = (by - oy) * 0.1f;
    det = ax * by - ay * bx;
    if (fabsf(det) < 1e-3f) return false;
    dx = x - ox;
    dy = y - oy;
    *wx = (dx * by - dy * bx) / det;
    *wy = (dy * ax - dx * ay) / det;
    return true;
}

/* ---- steps for a free cursor ---- */
void mnTouch_PlanClear(MnTouchPlan* p) { memset(p, 0, sizeof *p); }

void mnTouch_PlanAdd(MnTouchPlan* p, int kind, int mode, float x, float y, u32 press)
{
    MnTouchStep* s;
    if (p->n >= (int) (sizeof p->step / sizeof p->step[0])) return;
    s = &p->step[p->n++];
    s->kind = (u8) kind;
    s->mode = (u8) mode;
    s->press = (u16) press;
    s->x = x;
    s->y = y;
}

bool mnTouch_PlanActive(const MnTouchPlan* p) { return p->at < p->n; }
int mnTouch_PlanMode(const MnTouchPlan* p) { return p->at < p->n && p->step[p->at].kind == MNT_GLIDE ? p->step[p->at].mode : -1; }

static void planNext(MnTouchPlan* p)
{
    p->at++;
    p->t = 0;
    p->still = 0;
    memset(p->sent, 0, sizeof p->sent);
}

void mnTouch_PlanRun(MnTouchPlan* p, float x, float y, float (*stick_for)(float want, float* stick), bool per_axis)
{
    const int delay = mnTouch_Delay();
    MnTouchStep* s;
    if (p->at >= p->n) return;
    s = &p->step[p->at];
    p->t++;
#ifndef MELEE_VITA_RELEASE
    {
        static int dbg = -1;
        if (dbg < 0) dbg = getenv("MELEE_TOUCH_LOG") != NULL;
        if (dbg) pc_log_line("touch: step %d/%d kind %d mode %d t %d at %.2f %.2f to %.2f %.2f still %d queue %d", p->at, p->n, s->kind, s->mode, p->t, x, y, s->x, s->y, p->still, n_drive);
    }
#endif
    switch (s->kind) {
    case MNT_PRESS:
        /* one sample down; then time for the press to arrive and take effect before the next step looks at the screen */
        mnTouch_Drive(0, 0, p->t == 1 ? s->press : 0);
        if (p->t >= delay + 4) planNext(p);
        return;
    case MNT_HOLD:
        mnTouch_Drive(0, 0, p->t <= 60 + delay ? s->press : 0);
        if (p->t > 60 + 2 * delay) planNext(p);
        return;
    default: break;
    }
    {
        /* what is still on its way: the last `delay` steps sent, and those no pad sample has taken yet */
        float px = x, py = y, dx, dy, d, sx = 0, sy = 0, mx = 0, my = 0;
        int i;
        for (i = 1; i <= delay + n_drive && i < 24; i++) {
            px += p->sent[(p->sent_at + 24 - i) % 24][0];
            py += p->sent[(p->sent_at + 24 - i) % 24][1];
        }
        dx = s->x - px;
        dy = s->y - py;
        d = sqrtf(dx * dx + dy * dy);
        if (d < 0.3f) {
            if (fabsf(s->x - x) < 0.6f && fabsf(s->y - y) < 0.6f && ++p->still > 1) {
                mnTouch_Drive(0, 0, 0);
                planNext(p);
                return;
            }
        } else if (per_axis) {
            p->still = 0;
            if (fabsf(dx) > 0.2f) { mx = stick_for(0.6f * fabsf(dx), &sx); if (dx < 0) { mx = -mx; sx = -sx; } }
            if (fabsf(dy) > 0.2f) { my = stick_for(0.6f * fabsf(dy), &sy); if (dy < 0) { my = -my; sy = -sy; } }
        } else {
            float r;
            const float m = stick_for(0.6f * d, &r); /* a little short each time: it settles even when the delay is guessed wrong */
            p->still = 0;
            sx = r * dx / d; sy = r * dy / d;
            mx = m * dx / d; my = m * dy / d;
        }
        mnTouch_Drive((int) lrintf(sx), (int) lrintf(sy), 0);
        p->sent[p->sent_at][0] = mx;
        p->sent[p->sent_at][1] = my;
        p->sent_at = (p->sent_at + 1) % 24;
        if (p->t > 300) mnTouch_PlanClear(p); /* something is in the way */
    }
}

/* ---- the pad side ---- */
static bool sameSpot(const Spot* a, const Spot* b) { return a->kind == b->kind && fabsf(a->x - b->x) < 3.0f && fabsf(a->y - b->y) < 3.0f && fabsf(a->h - b->h) < 6.0f; }

static const Spot* spotAt(float x, float y)
{
    int i;
    for (i = n_shown - 1; i >= 0; i--) {
        const Spot* s = &shown[i];
        if (x >= s->hx && x < s->hx + s->hw && y >= s->y && y < s->y + s->h) return s;
    }
    return NULL;
}

/* The selected thing of that kind, in the same column when there is one. */
static const Spot* selectedOf(const Spot* to)
{
    const Spot* any = NULL;
    int i;
    for (i = 0; i < n_shown; i++) {
        const Spot* s = &shown[i];
        if (s->kind != to->kind || !s->sel) continue;
        if (fabsf(s->x - to->x) < 24.0f) return s;
        any = s;
    }
    return any;
}

static u32 walkSample(void)
{
    const Spot* now;
    u32 press;
    int i;
    if (!walk.on) return 0;
    if (walk.gap > 0) { walk.gap--; return 0; }
    if (n_shown == 0) { walk.on = false; return 0; }
    now = selectedOf(&walk.to);
    if (now == NULL) { walk.on = false; return 0; }
    /* the thing itself: its selected look may be a little larger */
    if (now->x < walk.to.x + 24.0f && now->x > walk.to.x - 24.0f && fabsf((now->y + now->h * 0.5f) - (walk.to.y + walk.to.h * 0.5f)) < 4.0f) {
        walk.on = false;
        return walk.to.press;
    }
    for (i = 0; i < n_shown && !sameSpot(&shown[i], &walk.to); i++) {}
    if (i == n_shown) { walk.on = false; return 0; } /* another page */
    if (walk.wait > 0 && sameSpot(now, &walk.from)) {
        if (--walk.wait > 0) return 0;
        if (++walk.lost > 5) { walk.on = false; return 0; }
        return 0;
    }
    if (++walk.steps > 40) { walk.on = false; return 0; }
    if (walk.to.kind == K_TAB) press = walk.to.x > now->x ? PAD_TRIGGER_R : PAD_TRIGGER_L;
    else if (fabsf(now->x - walk.to.x) >= 24.0f) press = walk.to.x > now->x ? PAD_BUTTON_RIGHT : PAD_BUTTON_LEFT;
    else press = walk.to.y > now->y ? PAD_BUTTON_DOWN : PAD_BUTTON_UP;
    walk.from = *now;
    walk.gap = 1;
    walk.wait = 8 + 2 * mnTouch_Delay();
    return press;
}

void mnTouch_Pads(PADStatus* st)
{
    static u32 last;
    u32 press = 0;
    int tx, ty;

    if (built) {
        memcpy(shown, build, sizeof(Spot) * (size_t) n_build);
        n_shown = n_build;
        shown_age = 0;
        built = false;
    } else if (shown_age < 100 && ++shown_age > 4) {
        n_shown = 0; /* the screen that listed these is gone */
    }
    if (own_age < 99) own_age++;
    if (any_age < 99) any_age++;
    pad_busy = st->err == PAD_ERR_NONE && (st->button != 0 || abs(st->stickX) > 30 || abs(st->stickY) > 30);
    if (!enabled() || st->err != PAD_ERR_NONE) {
        walk.on = tap_on = false;
        n_drive = 0;
        last = 0;
        return;
    }
    if (pad_busy) {
        walk.on = tap_on = false;
        n_drive = 0;
    }
    /* A finger on a screen without spots stays where it is: the title and the opening ask for it themselves. */
    if ((n_shown > 0 || own_age <= 4 || any_age <= 4) && melee_vita_pad_touch_triggered(&tx, &ty) && !pad_busy) {
        /* 960x544 to the menus' 640x480: a GameCube picture is 73:60, so 640 wide is 662 of the screen's pixels */
        const float x = 320.0f + ((float) tx - 480.0f) * (640.0f / (544.0f * 73.0f / 60.0f)), y = (float) ty * (480.0f / 544.0f);
        const Spot* s;
        walk.on = false;
        if (n_shown == 0 && own_age > 4) {
            press = any_press;
        } else if (n_shown == 0) {
            tap_on = true;
            tap_x = x;
            tap_y = y;
        } else if ((s = spotAt(x, y)) != NULL) {
            if (s->kind == K_BUTTON) press = s->press;
            else {
                memset(&walk, 0, sizeof walk);
                walk.on = true;
                walk.to = *s;
            }
        }
    }
    if (press == 0) press = walkSample();
    if (own_age > 4) {
        tap_on = false;
        n_drive = 0;
        press &= ~last; /* a press needs a sample without it before the next one */
    } else if (n_drive > 0) {
        if (drive[0].sx != 0 || drive[0].sy != 0) { st->stickX = drive[0].sx; st->stickY = drive[0].sy; }
        press |= drive[0].press;
        memmove(drive, drive + 1, sizeof drive[0] * (size_t) --n_drive);
    }
    last = press;
    st->button |= (u16) press;
    if (press & PAD_TRIGGER_L) st->triggerLeft = 255;
    if (press & PAD_TRIGGER_R) st->triggerRight = 255;
}

#endif
