/* Test builds only: scripted presses, so that a console can walk through screens without a hand on it (config.txt).
 *   MELEE_PAD0=<f>[-<f1>]:<item>|<item>...,<next entry>...   MELEE_PAD1=... up to MELEE_PAD39 (a line of config.txt holds 127 characters)
 * <f> = sixtieths of a second since the first PADRead, n<f> = frames of the network match (0 = its first shared frame). An entry without <f1> is held for 6.
 * Items: A B X Y Z L R START UP DOWN LEFT RIGHT, SX=<-1..1> SY=, T=<x>/<y> a finger there, once (960x544) (the script language of host/src/host_pad.c). Added to what the player presses. */
#ifndef MELEE_VITA_RELEASE
#include <dolphin/pad.h>
#include <psp2/kernel/processmgr.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "vita_log.h"

typedef struct Ev { uint32_t f0, f1; uint16_t buttons; int8_t sx, sy; bool net; int16_t tx, ty; bool touched; } Ev;
#define MAXEV 512
static Ev s_ev[MAXEV];
static int s_n = -1;
static uint64_t s_t0;
extern int32_t hdnet_frame(void) __attribute__((weak));

static const struct { const char* n; uint16_t b; } k_buttons[] = {
    {"A", PAD_BUTTON_A}, {"B", PAD_BUTTON_B}, {"X", PAD_BUTTON_X}, {"Y", PAD_BUTTON_Y},
    {"Z", PAD_TRIGGER_Z}, {"L", PAD_TRIGGER_L}, {"R", PAD_TRIGGER_R}, {"START", PAD_BUTTON_START},
    {"UP", PAD_BUTTON_UP}, {"DOWN", PAD_BUTTON_DOWN}, {"LEFT", PAD_BUTTON_LEFT}, {"RIGHT", PAD_BUTTON_RIGHT},
};

static void parse(char* p)
{
    char *save = NULL, *tok;
    for (tok = strtok_r(p, ",", &save); tok != NULL && s_n < MAXEV; tok = strtok_r(NULL, ",", &save)) {
        char *colon = strchr(tok, ':'), *dash, *s2 = NULL, *it;
        Ev e;
        unsigned i;
        if (colon == NULL) continue;
        *colon = 0;
        memset(&e, 0, sizeof e);
        e.tx = -1;
        if (*tok == 'n') { e.net = true; tok++; }
        dash = strchr(tok, '-');
        e.f0 = (uint32_t) strtoul(tok, NULL, 10);
        e.f1 = dash != NULL ? (uint32_t) strtoul(dash + 1, NULL, 10) : e.f0 + 5;
        for (it = strtok_r(colon + 1, "|", &s2); it != NULL; it = strtok_r(NULL, "|", &s2)) {
            if (strncmp(it, "SX=", 3) == 0) e.sx = (int8_t) (atof(it + 3) * 80.0);
            else if (strncmp(it, "SY=", 3) == 0) e.sy = (int8_t) (atof(it + 3) * 80.0);
            else if (strncmp(it, "T=", 2) == 0) { e.tx = (int16_t) atoi(it + 2); e.ty = strchr(it, '/') != NULL ? (int16_t) atoi(strchr(it, '/') + 1) : 0; }
            else for (i = 0; i < sizeof k_buttons / sizeof *k_buttons; i++) if (strcmp(it, k_buttons[i].n) == 0) e.buttons |= k_buttons[i].b;
        }
        s_ev[s_n++] = e;
    }
}

static int s_tx = -1, s_ty;

int melee_pad_script_touch(int* x, int* y)
{
    if (s_tx < 0) return 0;
    *x = s_tx;
    *y = s_ty;
    s_tx = -1;
    return 1;
}

void melee_pad_script(PADStatus* st)
{
    int i;
    uint32_t f;
    int32_t nf;
    if (s_n < 0) {
        s_n = 0;
        for (i = 0; i < 40; i++) {
            char name[16], buf[160];
            const char* v;
            snprintf(name, sizeof name, "MELEE_PAD%d", i);
            v = getenv(name);
            if (v == NULL) continue;
            snprintf(buf, sizeof buf, "%s", v);
            parse(buf);
        }
        s_t0 = sceKernelGetProcessTimeWide();
        if (s_n > 0) melee_vita_log_info("[PAD] script: %d entries", s_n);
    }
    if (s_n == 0) return;
    f = (uint32_t) ((sceKernelGetProcessTimeWide() - s_t0) * 60u / 1000000u);
    nf = hdnet_frame != NULL ? hdnet_frame() : -1;
    for (i = 0; i < s_n; i++) {
        Ev* e = &s_ev[i];
        if (e->net ? (nf < 0 || (uint32_t) nf < e->f0 || (uint32_t) nf > e->f1) : (f < e->f0 || f > e->f1)) continue;
        st->err = PAD_ERR_NONE;
        st->button |= e->buttons;
        if (e->tx >= 0 && !e->touched) { e->touched = true; s_tx = e->tx; s_ty = e->ty; }
        if (e->sx != 0) st->stickX = e->sx;
        if (e->sy != 0) st->stickY = e->sy;
    }
}
#endif
