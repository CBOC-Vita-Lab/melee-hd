/* melee_host32: scripted GC pads. PADRead returns the state scripted for the current sample.
 *
 * Script (MELEE_HOST_INPUT="..." or MELEE_HOST_INPUT_FILE=<file>), like Galaxy's PETARI_INPUT but in
 * frames instead of seconds (the pad alarm samples once per frame):
 *     <f>[-<f1>][@<port>]:<item>|<item>...   entries separated by ',' or newlines, '#' comments
 *   <f> first frame, <f1> last frame (default: held 6 frames), port 1..4 (default 1).
 *   items: A B X Y Z L R START UP DOWN LEFT RIGHT (d-pad), SX=<-1..1> SY= CX= CY= (sticks),
 *          LT=<0..1> RT= (analog triggers; L/R also set the digital bit), T=<x>/<y> (a finger on the touch screen, once, 960x544).
 *   n<f>[-<f1>]: frames of the network match instead (0 = its first shared frame), so consoles that started apart press together.
 * Example: MELEE_HOST_INPUT="600:START,660-720:SX=1|A,900@2:B"
 * Port 1 is connected by default; ports named in the script are connected too. Without a script every
 * connected pad is neutral. MELEE_HOST_PORTS=<n> connects the first n ports regardless.
 */
#include <dolphin/pad.h>

#include <ctype.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "host.h"
#include "../../platforms/vita-hd/src/pad_stick.h"

/* MELEE_HOST_VITA_STICKS=1: the script's SX/SY/CX/CY (-1..1) are RAW Vita stick throws (x127) and go through the console's real stick pipeline
 * (pad_stick.h with the default options, or MELEE_HOST_STICK_{DEADZONE,REACH,NOTCH,GATE}); otherwise they are GameCube values (x80), as before. */
static int s_vita_sticks = -1;
static MeleePadStickCfg s_scfg = {1, 3, 5, 4, 1};
static int s_ucf = -1, s_cstick_1p = -1, s_snapback = 0;
static MeleePadSnap s_snap[4][2];

static void host_pad_cfg(void) {
    if (s_vita_sticks >= 0) return;
    const char* e = getenv("MELEE_HOST_VITA_STICKS");
    s_vita_sticks = e && atoi(e) != 0;
    if ((e = getenv("MELEE_HOST_STICK_DEADZONE"))) s_scfg.deadzone = (uint8_t)atoi(e);
    if ((e = getenv("MELEE_HOST_STICK_REACH"))) s_scfg.reach = (uint8_t)atoi(e);
    if ((e = getenv("MELEE_HOST_STICK_NOTCH"))) s_scfg.notch = (uint8_t)atoi(e);
    if ((e = getenv("MELEE_HOST_STICK_GATE"))) s_scfg.gate = (uint8_t)atoi(e);
    if ((e = getenv("MELEE_HOST_STICK_MAP"))) s_scfg.map = (uint8_t)atoi(e);   /* 0 = the old raw +-127 passthrough */
    if ((e = getenv("MELEE_HOST_STICK_SNAPBACK"))) s_snapback = atoi(e);
    e = getenv("MELEE_HOST_UCF");
    s_ucf = e && atoi(e) != 0;
    e = getenv("MELEE_HOST_CSTICK_1P");
    s_cstick_1p = e && atoi(e) != 0;
}

/* The console answers these from the options (options.c); the host from the environment, default off as before.
 * When options.c is linked (melee_host32/64), it owns melee_options_net_lock/unlock; consult it via weak symbols when locked. */
extern int melee_options_net_locked(void) __attribute__((weak));
extern int melee_options_ucf_enabled(void) __attribute__((weak));
bool pc_is_ucf_enabled(void)
{
    host_pad_cfg();
    if (melee_options_net_locked && melee_options_net_locked())
        return melee_options_ucf_enabled && melee_options_ucf_enabled() != 0;
    return s_ucf != 0;
}
bool pc_cstick_in_1p(void) { host_pad_cfg(); return s_cstick_1p != 0; }

typedef struct Ev {
    u32 f0, f1;
    int port;
    u16 buttons;
    s8 sx, sy, cx, cy;
    int rsx, rsy, rcx, rcy; /* raw Vita throws (-127..127) for MELEE_HOST_VITA_STICKS */
    u8 lt, rt;
    int net;
    int has_sx, has_sy, has_cx, has_cy, has_lt, has_rt;
    int touch, tx, ty, touched; /* T=<x>/<y>: a finger there, once (960x544) */
} Ev;

#define MAXEV 4096
static Ev s_ev[MAXEV];
static int s_nev;
static int s_connected[4] = {1, 0, 0, 0};
static u32 s_sample;
static int s_script_loaded;

static s8 stick(double v) {
    if (v > 1) v = 1;
    if (v < -1) v = -1;
    return (s8)(v * 80.0);
}

static const struct { const char* n; u16 b; } k_buttons[] = {
    {"A", PAD_BUTTON_A}, {"B", PAD_BUTTON_B}, {"X", PAD_BUTTON_X}, {"Y", PAD_BUTTON_Y},
    {"Z", PAD_TRIGGER_Z}, {"L", PAD_TRIGGER_L}, {"R", PAD_TRIGGER_R}, {"START", PAD_BUTTON_START},
    {"UP", PAD_BUTTON_UP}, {"DOWN", PAD_BUTTON_DOWN}, {"LEFT", PAD_BUTTON_LEFT}, {"RIGHT", PAD_BUTTON_RIGHT},
};

static void parse(char* spec) {
    char* save = NULL;
    for (char* tok = strtok_r(spec, ",\n", &save); tok && s_nev < MAXEV; tok = strtok_r(NULL, ",\n", &save)) {
        while (isspace((unsigned char)*tok)) tok++;
        if (*tok == '#' || !*tok) continue;
        char* colon = strchr(tok, ':');
        if (!colon) {
            fprintf(stderr, "host input: bad entry '%s' (want <frame>[-<frame>][@<port>]:<items>)\n", tok);
            continue;
        }
        *colon = 0;
        Ev e;
        memset(&e, 0, sizeof e);
        e.port = 0;
        char* at = strchr(tok, '@');
        if (at) {
            *at = 0;
            e.port = atoi(at + 1) - 1;
            if (e.port < 0 || e.port > 3) e.port = 0;
        }
        if (*tok == 'n') { e.net = 1; tok++; }
        char* dash = strchr(tok, '-');
        e.f0 = (u32)strtoul(tok, NULL, 10);
        e.f1 = dash ? (u32)strtoul(dash + 1, NULL, 10) : e.f0 + 5;
        char* s2 = NULL;
        for (char* it = strtok_r(colon + 1, "|", &s2); it; it = strtok_r(NULL, "|", &s2)) {
            while (isspace((unsigned char)*it)) it++;
            if (!strncmp(it, "SX=", 3)) e.has_sx = 1, e.sx = stick(atof(it + 3)), e.rsx = (int)(atof(it + 3) * 127.0);
            else if (!strncmp(it, "SY=", 3)) e.has_sy = 1, e.sy = stick(atof(it + 3)), e.rsy = (int)(atof(it + 3) * 127.0);
            else if (!strncmp(it, "CX=", 3)) e.has_cx = 1, e.cx = stick(atof(it + 3)), e.rcx = (int)(atof(it + 3) * 127.0);
            else if (!strncmp(it, "CY=", 3)) e.has_cy = 1, e.cy = stick(atof(it + 3)), e.rcy = (int)(atof(it + 3) * 127.0);
            else if (!strncmp(it, "T=", 2)) e.touch = 1, e.tx = atoi(it + 2), e.ty = strchr(it, '/') ? atoi(strchr(it, '/') + 1) : 0;
            else if (!strncmp(it, "LT=", 3)) e.has_lt = 1, e.lt = (u8)(atof(it + 3) * 255.0);
            else if (!strncmp(it, "RT=", 3)) e.has_rt = 1, e.rt = (u8)(atof(it + 3) * 255.0);
            else {
                int found = 0;
                for (unsigned i = 0; i < sizeof k_buttons / sizeof *k_buttons; i++) {
                    if (!strcasecmp(it, k_buttons[i].n)) { e.buttons |= k_buttons[i].b; found = 1; }
                }
                if (!found) fprintf(stderr, "host input: unknown item '%s'\n", it);
            }
        }
        if (e.has_lt && e.lt > 150) e.buttons |= PAD_TRIGGER_L;
        if (e.has_rt && e.rt > 150) e.buttons |= PAD_TRIGGER_R;
        s_connected[e.port] = 1;
        s_ev[s_nev++] = e;
    }
}

void host_pad_init_script(void) {
    if (s_script_loaded) return;
    s_script_loaded = 1;
    const char* f = getenv("MELEE_HOST_INPUT_FILE");
    if (f && f[0]) {
        FILE* fp = fopen(f, "rb");
        if (!fp) {
            fprintf(stderr, "host input: cannot open MELEE_HOST_INPUT_FILE=%s\n", f);
        } else {
            static char buf[1 << 16];
            size_t n = fread(buf, 1, sizeof buf - 1, fp);
            buf[n] = 0;
            fclose(fp);
            /* strip comments to end of line */
            for (char* p = buf; *p; p++) if (*p == '#') while (*p && *p != '\n') *p++ = ' ';
            parse(buf);
        }
    }
    const char* s = getenv("MELEE_HOST_INPUT");
    if (s && s[0]) {
        char* copy = strdup(s);
        parse(copy);
        free(copy);
    }
    const char* p = getenv("MELEE_HOST_PORTS");
    if (p) {
        int n = atoi(p);
        for (int i = 0; i < 4; i++) s_connected[i] = i < n;
    }
    host_log("pad: %d scripted events, ports connected: %d%d%d%d", s_nev, s_connected[0], s_connected[1], s_connected[2], s_connected[3]);
}

BOOL PADInit(void) { host_pad_init_script(); return TRUE; }
BOOL PADReset(u32 mask) { (void)mask; return TRUE; }
BOOL PADRecalibrate(u32 mask) { (void)mask; return TRUE; }
void PADSetSpec(u32 spec) { (void)spec; }
void PADSetAnalogMode(u32 mode) { (void)mode; }
void PADControlMotor(u32 chan, u32 cmd) { (void)chan; (void)cmd; }
void PADControlAllMotors(const u32* cmd) { (void)cmd; }
void PADClamp(PADStatus* st) { (void)st; }
void PADClampCircle(PADStatus* st) { (void)st; }

/* MELEE_HOST_MONKEY=<seed>: random pads (host_tour.c); a script's items are added on top */
int host_monkey_pad(int port, u32 sample, PADStatus* st) __attribute__((weak));
int32_t hdnet_frame(void) __attribute__((weak));

/* mntouch.c and the title: a scripted finger */
static int s_touch, s_touch_x, s_touch_y;
bool melee_vita_pad_touch_triggered(int* x, int* y) {
    if (!s_touch) return false;
    s_touch = 0;
    *x = s_touch_x;
    *y = s_touch_y;
    return true;
}
extern void mnTouch_Pads(PADStatus* st);

u32 PADRead(PADStatus* status) {
    host_pad_cfg();
    u32 f = s_sample++;
    for (int port = 0; port < 4; port++) {
        PADStatus* st = &status[port];
        memset(st, 0, sizeof *st);
        if (!s_connected[port]) {
            st->err = PAD_ERR_NO_CONTROLLER;
            continue;
        }
        if (host_monkey_pad) host_monkey_pad(port, f, st);
        for (int i = 0; i < s_nev; i++) {
            Ev* e = &s_ev[i];
            if (e->port != port) continue;
            if (e->net) { int32_t nf = hdnet_frame ? hdnet_frame() : -1; if (nf < 0 || (u32)nf < e->f0 || (u32)nf > e->f1) continue; }
            else if (f < e->f0 || f > e->f1) continue;
            st->button |= e->buttons;
            if (e->touch && !e->touched) { e->touched = 1; s_touch = 1; s_touch_x = e->tx; s_touch_y = e->ty; fprintf(stderr, "[touch] %u: %d,%d\n", f, e->tx, e->ty); }
            if (e->has_sx) st->stickX = e->sx;
            if (e->has_sy) st->stickY = e->sy;
            if (e->has_cx) st->substickX = e->cx;
            if (e->has_cy) st->substickY = e->cy;
            if (s_vita_sticks) {
                int mx, my;
                if (e->has_sx || e->has_sy) {
                    if (!s_scfg.map) { mx = e->rsx; my = e->rsy; }
                    else melee_pad_stick_map(&s_scfg, e->rsx, e->rsy, MELEE_PAD_STICK_MAIN_RANGE, &mx, &my);
                    st->stickX = (s8)mx; st->stickY = (s8)my;
                }
                if (e->has_cx || e->has_cy) {
                    if (!s_scfg.map) { mx = e->rcx; my = e->rcy; }
                    else melee_pad_stick_map(&s_scfg, e->rcx, e->rcy, MELEE_PAD_STICK_C_RANGE, &mx, &my);
                    st->substickX = (s8)mx; st->substickY = (s8)my;
                }
            }
            if (e->has_lt) st->triggerLeft = e->lt;
            if (e->has_rt) st->triggerRight = e->rt;
        }
        if (s_vita_sticks && s_scfg.map) {   /* the console's snapback filter sees every frame, neutral ones included */
            int fx, fy;
            melee_pad_snap_filter(&s_snap[port][0], s_snapback, MELEE_PAD_STICK_MAIN_RANGE, st->stickX, st->stickY, &fx, &fy);
            st->stickX = (s8)fx; st->stickY = (s8)fy;
            melee_pad_snap_filter(&s_snap[port][1], s_snapback, MELEE_PAD_STICK_C_RANGE, st->substickX, st->substickY, &fx, &fy);
            st->substickX = (s8)fx; st->substickY = (s8)fy;
        }
        if ((st->button & PAD_TRIGGER_L) && !st->triggerLeft) st->triggerLeft = 255;
        if ((st->button & PAD_TRIGGER_R) && !st->triggerRight) st->triggerRight = 255;
    }
    if (s_connected[0]) mnTouch_Pads(&status[0]);
    return 0;
}
