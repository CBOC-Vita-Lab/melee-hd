/* PC / Vita only: Options > HD SETTINGS (see mnhdset.h).
 *
 * Immediate mode, like the online hub's toolkit (mnonlinehub.c on hd/onlineui): every frame the think proc reads the pad and emits rectangles /
 * panels (ui_*) and text (ui_text); a pool of SIS text entries is only touched when its string, place, size or colour changed.  Canvas: the 640x480
 * SIS space of the title screen; the layout is centred on x 320 so it sits right whether or not the menu scene is widened. */

#include "mnhdset.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "forward.h"
#include "inlines.h"
#include "mnmain.h"
#include "mntouch.h"
#include "mnvitatex.h"
#include "mnvitaui.h"
#include "types.h"
#include <dolphin/gx.h>
#include <dolphin/mtx.h>
#include <dolphin/os.h>
#include <dolphin/pad.h>
#include <sysdolphin/baselib/state.h>
#include <sysdolphin/baselib/pobj.h>
#include <melee/gm/gm_1A36.h>
#include <melee/gm/gm_1A3F.h>
#include <melee/gm/gmpause.h>
#include <melee/gm/gmscene.h>
#include <melee/gm/gmvs.h>
#include <melee/gm/types.h>
#include <melee/lb/lbaudio_ax.h>
#include <pc/hdset.h>
#include <sysdolphin/baselib/controller.h>
#include <sysdolphin/baselib/displayfunc.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/gobjgxlink.h>
#include <sysdolphin/baselib/gobjproc.h>
#include <sysdolphin/baselib/gobjplink.h>
#include <sysdolphin/baselib/gobjobject.h>
#include <sysdolphin/baselib/gobjuserdata.h>
#include <sysdolphin/baselib/hsd_3915.h>
#include <sysdolphin/baselib/sislib.h>

#ifdef TARGET_PC

/* Optional per-port pad hooks provided by platforms/vita-hd/src/hdset_pad.c (PS TV P2-P4 pause/bind support);
 * weak so host builds without hdset_pad.c fall back to the P1/global hdset_* hooks cleanly. */
extern bool hdset_pause_select_peek(int port) __attribute__((weak));
extern bool hdset_pause_select_triggered_port(int port) __attribute__((weak));
extern int hdset_map_listen_port(int port) __attribute__((weak));
extern bool hdset_pause_select_held(int port) __attribute__((weak));   /* hdset_pad.c: SELECT held now */
extern void hdset_pause_keys_reset(void) __attribute__((weak));               /* hdset_pad.c: physical L + R + START, Retry on L/R */
extern bool hdset_pause_quit(int port) __attribute__((weak));
extern bool hdset_pause_retry(int port, bool z_pressed) __attribute__((weak));
extern void hdset_pause_menu_overlay(bool on) __attribute__((weak));   /* hdset_pad.c: menu buttons while the page is over a paused match */
extern int melee_vita_pad_get_mapping(int physical_button) __attribute__((weak));
extern void melee_hd_renderer_textures_dirty(void) __attribute__((weak));
extern bool melee_vita_pad_ext_buttons_seen(void) __attribute__((weak)); /* pad.c: L2/R2/L3/R3 exist (PS TV, or a plugin pad on handheld) */
extern int melee_vita_pad_take_notice(void) __attribute__((weak));       /* pad.c: one-time menu message (1 first launch, 2 boot reset) */
extern void melee_vita_pad_stop_all_rumble(void) __attribute__((weak));  /* pad.c: no DS3/DS4 motor left running under the page */
extern int melee_vita_pad_menu_layout_active(void) __attribute__((weak)); /* pad.c: handheld fixed menu buttons active */
extern uint32_t melee_vita_pad_raw_buttons_held_port(int port) __attribute__((weak)); /* pad.c: physical L/R chord even if a shield is unbound/analog-only */
extern uint32_t melee_vita_pad_button_mask(int physical_button) __attribute__((weak));

static bool pauseSelectTriggered(int port)
{
    if (hdset_pause_select_triggered_port != NULL) return hdset_pause_select_triggered_port(port);
    return hdset_pause_select_triggered();
}

static void drainPauseSelect(int port)
{
    if (hdset_pause_select_triggered_port != NULL) (void) hdset_pause_select_triggered_port(port);
}

static int mapListen(int port)
{
    if (hdset_map_listen_port != NULL) return hdset_map_listen_port(port);
    return hdset_map_listen();
}

const char* mnHdSet_Label(MenuKind kind, int selection)
{
    return kind == MENU_KIND_SETTINGS && selection == SEL_SETTINGS_3 ? "HD SETTINGS" : NULL;
}

const char* mnHdSet_Description(MenuKind kind, int selection)
{
    return kind == MENU_KIND_SETTINGS && selection == SEL_SETTINGS_3 ? "Picture, sound and play options." : NULL;
}

/* A one-time line for the menu's description bar (mnmain.c): the first-launch controls tip, the START+SELECT boot reset, or the move of an
 * unchanged old default layout to the new default (pad_mapping.h melee_vita_pad_config_parse). */
const char* mnHdSet_Notice(void)
{
    int n;
    if (melee_vita_pad_take_notice == NULL) return NULL;
    n = melee_vita_pad_take_notice();
    if (n == 1) return hdset_is_pstv() ? "Tip: L2/R2 are analog shields. R1 grabs." : "Tip: Square attacks, L grabs, R shields.";
    if (n == 2) return "Button layout reset to the default.";
    if (n == 3) return "New buttons. Old layout: CLASSIC preset."; /* the old default layout moved to the new one (pad_mapping.h) */
    return NULL;
}

/* ---- palette (mnmain.c's menu colours, the Tips panel's orange) ---------- */
#define RGBA(r, g, b, a) ((GXColor) { r, g, b, a })
#define C_GOLD RGBA(0xFF, 0xD2, 0x50, 0xFF)   /* idle label */
#define C_DARK RGBA(0x28, 0x28, 0x28, 0xFF)   /* hovered label */
#define C_WHITE RGBA(0xFF, 0xFF, 0xFF, 0xFF)
#define C_DIM RGBA(0x78, 0x80, 0x98, 0xFF)
#define C_DIMSEL RGBA(0x80, 0x60, 0x18, 0xFF) /* a row that cannot be used, under the gold cursor */
#define C_GREY RGBA(0xB8, 0xB8, 0xC0, 0xFF)
#define C_ORANGE RGBA(0xF7, 0x94, 0x1D, 0xFF)
#define C_INK RGBA(0x08, 0x0C, 0x24, 0xFF)

enum { A_LEFT, A_CENTER, A_RIGHT, A_COUNT };
#define POOL_L 48
#define POOL_C 48
#define POOL_R 32
#define MAX_PRIMS 320

typedef struct Slot {
    int entry;
    char str[128];
    s16 x, y;
    s16 scale; /* 1/1000 */
    GXColor col;
} Slot;

typedef enum PrimKind { P_RECT, P_PANEL, P_DISC, P_QUAD, P_LINE, P_GRID, P_TRI, P_RING } PrimKind;
typedef struct Prim {
    u8 kind;
    float a, b, c, d; /* RECT/PANEL: x y w h; DISC: cx cy r; QUAD: x y w h; LINE: x0 y0 x1 y1; TRI: cx cy tip; RING: cx cy r segs */
    float e;          /* PANEL: chamfer; QUAD: skew; LINE/RING: width */
    float bw;         /* PANEL: border width; RING: start angle (radians) */
    GXColor c0, c1;
} Prim;

static HSD_Text* tx[A_COUNT];
static Slot pool_l[POOL_L], pool_c[POOL_C], pool_r[POOL_R];
static const int pool_n[A_COUNT] = { POOL_L, POOL_C, POOL_R };
static int cur[A_COUNT], high[A_COUNT];
#define GRID_W 32
#define GRID_H 18
static GXColor grid[GRID_H + 1][GRID_W + 1];
static bool grid_ok;
static Prim prims[MAX_PRIMS];
static int nprim;
static u32 ui_frame;
static HSD_GObj* draw_gobj;
static bool page_open;

static Slot* slots_of(int a) { return a == A_LEFT ? pool_l : a == A_CENTER ? pool_c : pool_r; }

/* Characters the SIS ASCII encoder draws as is (same set as the online hub's). */
static void sanitize(char* dst, size_t cap, const char* src)
{
    size_t i;
    for (i = 0; i + 1 < cap && src[i] != '\0'; i++) {
        unsigned char c = (unsigned char) src[i];
        bool ok = (c >= 1 && c <= 15) /* vitaize glyph control characters (mnvitaui.h) */ || (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c != 0 && strchr(" '\",-.:#!?/+()*@%<>=[]&_", c) != NULL);
        dst[i] = ok ? (char) c : '-';
    }
    dst[i] = '\0';
}

/* ---- primitives ---------------------------------------------------------- */
static Prim* newPrim(int kind)
{
    Prim* p;
    if (nprim >= MAX_PRIMS) return NULL;
    p = &prims[nprim++];
    memset(p, 0, sizeof *p);
    p->kind = (u8) kind;
    return p;
}

static void ui_rectg(float x, float y, float w, float h, GXColor top, GXColor bot)
{
    Prim* p = newPrim(P_RECT);
    if (p) { p->a = x; p->b = y; p->c = w; p->d = h; p->c0 = top; p->c1 = bot; }
}
static void ui_rect(float x, float y, float w, float h, GXColor c) { ui_rectg(x, y, w, h, c, c); }

static void ui_panel(float x, float y, float w, float h, float cham, float bw, GXColor fill, GXColor border)
{
    Prim* p = newPrim(P_PANEL);
    if (p) { p->a = x; p->b = y; p->c = w; p->d = h; p->e = cham; p->bw = bw; p->c0 = fill; p->c1 = border; }
}

static void ui_disc(float cx, float cy, float r, GXColor c)
{
    Prim* p = newPrim(P_DISC);
    if (p) { p->a = cx; p->b = cy; p->c = r; p->c0 = c; }
}

static void ui_quad(float x, float y, float w, float h, float skew, GXColor c)
{
    Prim* p = newPrim(P_QUAD);
    if (p) { p->a = x; p->b = y; p->c = w; p->d = h; p->e = skew; p->c0 = c; }
}

static void ui_grid(float x, float y, float w, float h)
{
    Prim* p = newPrim(P_GRID);
    if (p) { p->a = x; p->b = y; p->c = w; p->d = h; }
}

static void ui_line(float x0, float y0, float x1, float y1, float w, GXColor c)
{
    Prim* p = newPrim(P_LINE);
    if (p) { p->a = x0; p->b = y0; p->c = x1; p->d = y1; p->e = w; p->c0 = c; }
}

/* an arrow head centred on (cx, cy); (tx, ty) is the vector from the centre to the tip, the base is as wide as the arrow is long */
static void ui_arrow(float cx, float cy, float tx, float ty, GXColor c)
{
    Prim* p = newPrim(P_TRI);
    if (p) { p->a = cx; p->b = cy; p->c = tx; p->d = ty; p->c0 = c; }
}

/* closed polygon outline (circle/octagon) centred on (cx, cy) with radius r and `segs` edges */
static void ui_ring(float cx, float cy, float r, int segs, float w, float rot, GXColor c)
{
    Prim* p = newPrim(P_RING);
    if (p) { p->a = cx; p->b = cy; p->c = r; p->d = (float) segs; p->e = w; p->bw = rot; p->c0 = c; }
}

#define NV(x, y, c) do { GXPosition2f32((x), -(y)); GXColor4u8((c).r, (c).g, (c).b, (c).a); } while (0)

static void fillPoly(const float* v, int n, GXColor c)
{
    int i;
    float cx = 0, cy = 0;
    GXBegin(0xA0, 0, (u16) (n + 2)); /* triangle fan around the centre */
    for (i = 0; i < n; i++) { cx += v[i * 2]; cy += v[i * 2 + 1]; }
    cx /= (float) n; cy /= (float) n;
    NV(cx, cy, c);
    for (i = 0; i <= n; i++) NV(v[(i % n) * 2], v[(i % n) * 2 + 1], c);
    GXEnd();
}

static int chamfer8(float* v, float x, float y, float w, float h, float c)
{
    float t[16] = { x + c, y, x + w - c, y, x + w, y + c, x + w, y + h - c,
                    x + w - c, y + h, x + c, y + h, x, y + h - c, x, y + c };
    memcpy(v, t, sizeof t);
    return 8;
}

static void drawPrims(UNUSED HSD_GObj* gobj, int pass)
{
    int i, k;
    if (pass != 2) return;
    hsd_80391A04(1.0f, 1.0f, 1);
    for (i = 0; i < nprim; i++) {
        const Prim* p = &prims[i];
        switch (p->kind) {
        case P_RECT:
            GXBegin(0x80, 0, 4);
            NV(p->a, p->b, p->c0);
            NV(p->a + p->c, p->b, p->c0);
            NV(p->a + p->c, p->b + p->d, p->c1);
            NV(p->a, p->b + p->d, p->c1);
            GXEnd();
            break;
        case P_PANEL: {
            float v[16];
            if (p->bw > 0) { chamfer8(v, p->a, p->b, p->c, p->d, p->e); fillPoly(v, 8, p->c1); }
            chamfer8(v, p->a + p->bw, p->b + p->bw, p->c - 2 * p->bw, p->d - 2 * p->bw, p->e > p->bw ? p->e - p->bw * 0.4f : p->e);
            fillPoly(v, 8, p->c0);
            break;
        }
        case P_DISC: {
            float v[28];
            for (k = 0; k < 14; k++) {
                float a = (float) k * 6.2831853f / 14.0f;
                v[k * 2] = p->a + p->c * cosf(a);
                v[k * 2 + 1] = p->b + p->c * sinf(a);
            }
            fillPoly(v, 14, p->c0);
            break;
        }
        case P_TRI:
            GXBegin(0x90, 0, 3);
            NV(p->a + p->c, p->b + p->d, p->c0);
            NV(p->a - p->c - p->d * 1.3f, p->b - p->d + p->c * 1.3f, p->c0);
            NV(p->a - p->c + p->d * 1.3f, p->b - p->d - p->c * 1.3f, p->c0);
            GXEnd();
            break;
        case P_QUAD:
            GXBegin(0x80, 0, 4);
            NV(p->a + p->e, p->b, p->c0);
            NV(p->a + p->c + p->e, p->b, p->c0);
            NV(p->a + p->c, p->b + p->d, p->c0);
            NV(p->a, p->b + p->d, p->c0);
            GXEnd();
            break;
        case P_GRID: { /* the title-art backdrop: a coarse grid of vertex colours (smooth, one GXBegin per row) */
            int gy, gx;
            for (gy = 0; gy < GRID_H; gy++) {
                GXBegin(0x80, 0, (u16) (4 * GRID_W));
                for (gx = 0; gx < GRID_W; gx++) {
                    float x0 = p->a + p->c * (float) gx / GRID_W, x1 = p->a + p->c * (float) (gx + 1) / GRID_W;
                    float y0 = p->b + p->d * (float) gy / GRID_H, y1 = p->b + p->d * (float) (gy + 1) / GRID_H;
                    GXColor c00 = grid[gy][gx], c10 = grid[gy][gx + 1], c11 = grid[gy + 1][gx + 1], c01 = grid[gy + 1][gx];
                    NV(x0, y0, c00); NV(x1, y0, c10); NV(x1, y1, c11); NV(x0, y1, c01);
                }
                GXEnd();
            }
            break;
        }
        case P_LINE: {
            float dx = p->c - p->a, dy = p->d - p->b, l = sqrtf(dx * dx + dy * dy), nx, ny;
            if (l < 0.01f) break;
            nx = -dy / l * p->e * 0.5f;
            ny = dx / l * p->e * 0.5f;
            GXBegin(0x80, 0, 4);
            NV(p->a + nx, p->b + ny, p->c0);
            NV(p->c + nx, p->d + ny, p->c0);
            NV(p->c - nx, p->d - ny, p->c0);
            NV(p->a - nx, p->b - ny, p->c0);
            GXEnd();
            break;
        }
        case P_RING: {
            int segs = (int) p->d;
            float hw = p->e * 0.5f;
            float r_in = p->c - hw, r_out = p->c + hw;
            if (segs < 3 || p->c < 0.5f) break;
            if (r_in < 0.0f) r_in = 0.0f;
            GXBegin(0x80, 0, (u16) (4 * segs));
            for (k = 0; k < segs; k++) {
                float a0 = p->bw + (float) k * 6.2831853f / (float) segs;
                float a1 = p->bw + (float) (k + 1) * 6.2831853f / (float) segs;
                float c0 = cosf(a0), s0 = sinf(a0);
                float c1 = cosf(a1), s1 = sinf(a1);
                NV(p->a + r_out * c0, p->b + r_out * s0, p->c0);
                NV(p->a + r_out * c1, p->b + r_out * s1, p->c0);
                NV(p->a + r_in * c1, p->b + r_in * s1, p->c0);
                NV(p->a + r_in * c0, p->b + r_in * s0, p->c0);
            }
            GXEnd();
            break;
        }
        }
    }
}

/* ---- text ---------------------------------------------------------------- */
static void slotInit(int a)
{
    Slot* s = slots_of(a);
    int i;
    for (i = 0; i < pool_n[a]; i++) {
        GXColor w = C_WHITE;
        s[i].entry = HSD_SisLib_803A6B98(tx[a], 0.0f, 0.0f, "%s", " ");
        HSD_SisLib_803A7548(tx[a], s[i].entry, 0.5f, 0.5f);
        HSD_SisLib_803A74F0(tx[a], s[i].entry, &w);
        strcpy(s[i].str, " ");
        s[i].scale = 500;
        s[i].col = w;
        s[i].x = s[i].y = 0;
    }
}

static bool sameColor(GXColor a, GXColor b) { return a.r == b.r && a.g == b.g && a.b == b.b; }

/* `y` is the top of the glyphs (caps are 28.3 * scale tall). */
static void ui_text(int align, float x, float y, float scale, GXColor col, const char* fmt, ...)
{
    char buf[128], clean[128];
    va_list ap;
    Slot* s;
    int n = cur[align]++;
    s16 sx, sy, ss;

    if (n >= pool_n[align]) return;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    sanitize(clean, sizeof clean, buf);
    s = &slots_of(align)[n];
    sx = (s16) x;
    sy = (s16) (y + 28.3f * scale - 31.5f);
    ss = (s16) (scale * 1000.0f);
    if (strcmp(s->str, clean) != 0) {
        snprintf(s->str, sizeof s->str, "%s", clean);
        HSD_SisLib_803A70A0(tx[align], s->entry, "%s", clean[0] ? clean : " ");
    }
    if (s->x != sx || s->y != sy) { HSD_SisLib_803A746C(tx[align], s->entry, (float) sx, (float) sy); s->x = sx; s->y = sy; }
    if (s->scale != ss) { HSD_SisLib_803A7548(tx[align], s->entry, scale, scale); s->scale = ss; }
    if (!sameColor(s->col, col)) { HSD_SisLib_803A74F0(tx[align], s->entry, &col); s->col = col; }
}

/* The width ui_text gives a string: the font's own margins, as HSD's line measuring does (hsd_3A76.c). */
static float textW(const char* s, float scale)
{
    float w = 0;
    for (; *s; s++) {
        int slot = *s == ' ' ? 0 : melee_vita_ui_font_slot((unsigned char) *s);
        w += slot > 0 ? 34.0f - (float) HSD_SisLib_8040CB00[slot].left - (float) HSD_SisLib_8040CB00[slot].right : 16.0f;
    }
    return w * scale;
}

/* The y of a ui_text line whose capitals are centred on cy. */
static float midY(float cy, float scale) { return cy - 14.15f * scale + 1.3f; }

static void uiBegin(void)
{
    mnTouch_Begin();
    nprim = 0;
    cur[0] = cur[1] = cur[2] = 0;
}

static void uiEnd(void)
{
    int a, i;
    for (a = 0; a < A_COUNT; a++) {
        Slot* s = slots_of(a);
        for (i = cur[a]; i < high[a]; i++) {
            if (strcmp(s[i].str, " ") != 0) { HSD_SisLib_803A70A0(tx[a], s[i].entry, "%s", " "); strcpy(s[i].str, " "); }
        }
        if (cur[a] > high[a]) high[a] = cur[a];
    }
}

#define SCR_R 600.0f

/* ---- button prompts ------------------------------------------------------
 * Prompts are SIS text with vitaize's glyph control characters (mnvitaui.h: melee_vita_ui_format), so they draw the Vita's own button shapes and use
 * the device's wording.  hdsetPrompts() is the one place a prompt row is built. */
static void hdsetPrompts(const char* tmpl)
{
    char buf[128];
    melee_vita_ui_format(buf, (int) sizeof buf, tmpl);
    ui_text(A_RIGHT, SCR_R, 458, 0.44f, C_WHITE, "%s", buf);
    {
        /* a tap on a prompt presses its button; the parts stand three spaces apart, laid out from the right */
        static const struct { const char* t; u32 b; } k[] = { { "{A}", PAD_BUTTON_A }, { "{B}", PAD_BUTTON_B }, { "{X}", PAD_BUTTON_X }, { "{Y}", PAD_BUTTON_Y }, { "{START}", PAD_BUTTON_START } };
        const float gap = textW("   ", 0.44f);
        const char* end = tmpl + strlen(tmpl);
        float x = SCR_R;
        while (end > tmpl) {
            const char* a = end;
            char part[64], shown[80];
            size_t i;
            while (a > tmpl && !(a[-1] == ' ' && a - 2 >= tmpl && a[-2] == ' ')) a--;
            snprintf(part, sizeof part, "%.*s", (int) (end - a), a);
            melee_vita_ui_format(shown, (int) sizeof shown, part);
            {
                const float w = textW(shown, 0.44f);
                for (i = 0; i < sizeof k / sizeof k[0]; i++)
                    if (strncmp(part, k[i].t, strlen(k[i].t)) == 0) mnTouch_Button(x - w - 10.0f, 446, w + 20.0f, 34, k[i].b);
                x -= w + gap;
            }
            end = a;
            while (end > tmpl && end[-1] == ' ') end--;
        }
    }
}

/* ---- the page ------------------------------------------------------------- */
typedef enum RowKind { RK_CHOICE, RK_SCALE, RK_TOGGLE, RK_RESTORE, RK_ACTION, RK_RESTART } RowKind;

typedef struct Row {
    const char* label;
    const char* desc;
    RowKind kind;
    int id;                    /* HdSetId; -2 restore, -3 opens the button layout, -4 apply & restart */
    int lo, hi;                /* value range */
    const char* const* names;  /* CHOICE / TOGGLE: name of value (v - lo) */
    bool restart;              /* read at the next start */
    bool hide_unavail;         /* not listed at all when the platform lacks it (rumble) */
} Row;

static const char* const n_wide[] = { "STANDARD", "WIDE", "WIDE + HUD" };
static const char* const n_onoff[] = { "OFF", "ON" };
static const char* const n_aa[] = { "OFF (1X)", "2X", "4X" };
static const char* const n_aniso[] = { "STANDARD", "HIGH" };
static const char* const n_gate[] = { "ROUND", "OCTAGON" };
static const char* const n_map[] = { "FULL", "MELEE" };
static const char* const n_snap[] = { "OFF", "1 FRAME", "2 FRAMES" };
static const char* const n_perf[] = { "AUTO 60", "MAX QUALITY", "LOW LATENCY" };
static const char* const n_fps[] = { "AUTO", "60 FPS", "30 FPS" };
static const char* const n_zoom[] = {
    "85% (WIDE)", "90%", "95%", "100% (DEFAULT)", "105%", "110%",
    "115%", "120% (CLOSE)", "125%", "130%", "135% (CLOSEST)"
};
static const char* const n_curve[] = { "LINEAR", "SMOOTH", "PRECISE", "FINE" };
static const char* const n_diag[] = { "OFF", "SHIELD DROP", "SD + WAVEDASH" };
static const char* const n_rstick[] = { "SMASH", "TILT" };
static const char* const n_tmode[] = { "ANALOG+CLICK", "DIGITAL ONLY", "ANALOG ONLY" };
static const char* const n_tclick[] = {
    "120", "125", "130", "135", "140", "145", "150", "155", "160", "165", "170", "175 (DEF)",
    "180", "185", "190", "195", "200", "205", "210", "215", "220", "225", "230", "235", "240"
};
static const char* const n_rear[] = { "FAST 1F", "BALANCED 2F", "SAFE 3F" };
static const char* const n_extpad[] = { "AUTO", "MIRROR P1", "OWN PLAYERS" };
static const char* const n_delay[] = { "AUTO", "1 FRAME", "2 FRAMES", "3 FRAMES", "4 FRAMES", "5 FRAMES", "6 FRAMES" };
static const char* const n_sjgrab[] = { "OFF", "GRAB", "JC GRAB" };

#define R_RESTORE { "RESTORE DEFAULTS", "Puts every setting on this page back to its default.", RK_RESTORE, -2, 0, 0, NULL, false, false }

static const Row rows_display[] = {
    { "PERFORMANCE MODE", NULL /* rowDesc: the chosen mode's own line */, RK_CHOICE, HDS_PERF_MODE, 0, 2, n_perf, true, false },
    { "FRAME RATE", NULL, RK_CHOICE, HDS_FRAME_RATE, 0, 2, n_fps, false, false },
    { "WIDESCREEN", "Standard keeps Melee's 4:3 look. Wide fills the screen.", RK_CHOICE, HDS_WIDESCREEN, 0, 2, n_wide, false, false },
    { "CAMERA ZOOM", "How close the camera sits in a match. 100% is the default.", RK_CHOICE, HDS_CAMERA_ZOOM, 0, 10, n_zoom, false, false },
    { "EDGE SMOOTHING", "Smooths jagged edges. 0 is off, 10 is strongest.", RK_SCALE, HDS_EDGE, 0, 10, NULL, false, false },
    { "ANTI-ALIASING", "Smooths edges. 4X is the default, 2X is lighter.", RK_CHOICE, HDS_MSAA, 0, 2, n_aa, true, false },
    { "TEXTURE SHARPNESS", "Keeps floors and walls sharp at a slant.", RK_CHOICE, HDS_ANISO, 1, 2, n_aniso, true, false },
    { "FRAME-TIME DISPLAY", "Shows the frame rate and frame time.", RK_TOGGLE, HDS_FRAMETIME, 0, 1, n_onoff, false, false },
    { "APPLY & RESTART", "Saves display settings and restarts the game now.", RK_RESTART, -4, 0, 0, NULL, false, true },
    R_RESTORE,
};
static const Row rows_audio[] = {
    { "REVERB", "Echo on stages and in the menus.", RK_TOGGLE, HDS_REVERB, 0, 1, n_onoff, false, false },
    R_RESTORE,
};
static const Row rows_gameplay[] = {
    { "UCF", "Universal Controller Fix: reliable dash backs and shield drops.", RK_TOGGLE, HDS_UCF, 0, 1, n_onoff, false, false },
    { "UNLOCK ALL", "Unlock all fighters, stages, modes & Event Matches.", RK_TOGGLE, HDS_UNLOCK_ALL, 0, 1, n_onoff, false, false },
    { "FROZEN STADIUM", "Pokemon Stadium stops changing shape.", RK_TOGGLE, HDS_FROZEN_STADIUM, 0, 1, n_onoff, false, false },
    { "RIGHT STICK IN 1P", "The right stick smashes in 1P modes, as it does in Vs.", RK_TOGGLE, HDS_CSTICK_1P, 0, 1, n_onoff, false, false },
    { "ONLINE DELAY", "Manual input delay for online matches. Auto adapts to ping.", RK_CHOICE, HDS_ONLINE_DELAY, 0, 6, n_delay, false, false },
    { "LOW-LAG QUEUE DRAIN", "Drains stale queued frames to minimize input latency.", RK_TOGGLE, HDS_LOW_LAG_DRAIN, 0, 1, n_onoff, false, false },
    { "SHOW HITBOXES", "Training only: draws hitboxes and hurtboxes. Off at the next start.", RK_TOGGLE, HDS_TRAINING_BOXES, 0, 1, n_onoff, false, false },
    R_RESTORE,
};
static const Row rows_controls[] = {
    { "BUTTON LAYOUT", "See and change which button does what.", RK_ACTION, -3, 0, 0, NULL, false, false },
    { "TAP JUMP", "Tilt Left Stick up to jump. Offline only (always ON online).", RK_TOGGLE, HDS_TAP_JUMP, 0, 1, n_onoff, false, false },
    { "RIGHT STICK", "Ground right stick: Smash or Tilt (air is always aerials). Offline only.", RK_CHOICE, HDS_RSTICK_MODE, 0, 1, n_rstick, false, false },
    { "SHIELD+JUMP GRAB", "Press L/R + X/Y together to Grab (or 1f JC Grab). Keeps wavedash & OOS jump.", RK_CHOICE, HDS_SHIELD_JUMP_GRAB, 0, 2, n_sjgrab, false, false },
    { "STICK RANGE", "Melee: a GameCube stick's range. Full: the raw stick.", RK_CHOICE, HDS_STICK_MAP, 0, 1, n_map, false, false },
    { "STICK DEAD ZONE", "How far the stick moves before it counts.", RK_SCALE, HDS_DEADZONE, 1, 10, NULL, false, false },
    { "STICK REACH", "Lower means a full throw needs less travel.", RK_SCALE, HDS_REACH, 1, 10, NULL, false, false },
    { "STICK CURVE", "Response curve for walks and tilts. Linear is standard.", RK_CHOICE, HDS_STICK_CURVE, 0, 3, n_curve, false, false },
    { "STICK GATE", "Round: full range at every angle. Octagon: GameCube notches.", RK_CHOICE, HDS_GATE, 0, 1, n_gate, false, false },
    { "CARDINAL SNAP", "Pulls near-straight stick angles onto the axis. 0 is off.", RK_SCALE, HDS_NOTCH, 0, 10, NULL, false, false },
    { "DIAGONAL NOTCHES", "Assists GameCube diagonal angles for shield drop and wavedash.", RK_CHOICE, HDS_DIAG_NOTCH, 0, 2, n_diag, false, false },
    { "SNAPBACK FILTER", "Ignores the weak bounce after a stick release.", RK_CHOICE, HDS_SNAPBACK, 0, 2, n_snap, false, false },
    { "C-STICK DEAD ZONE", "How far the Right Stick moves before it counts.", RK_SCALE, HDS_CSTICK_DEADZONE, 1, 10, NULL, false, false },
    { "C-STICK REACH", "Lower means a full Right Stick throw needs less travel.", RK_SCALE, HDS_CSTICK_REACH, 1, 10, NULL, false, false },
    { "TRIGGER MODE", "How analog L2/R2 triggers split light shield and hard press.", RK_CHOICE, HDS_TRIGGER_MODE, 0, 2, n_tmode, false, false },
    { "TRIGGER CLICK", "Analog depth (120-240) where L2/R2 hard press clicks.", RK_CHOICE, HDS_TRIGGER_CLICK, 0, 24, n_tclick, false, false },
    { "LIGHT SHIELD", "How hard the Light Shield button presses.", RK_SCALE, HDS_LIGHTSHIELD, 1, 10, NULL, false, false },
    { "REAR TOUCH SPEED", "Debounce frames for handheld rear touch bindings.", RK_CHOICE, HDS_REAR_SPEED, 0, 2, n_rear, false, true },
    { "EXTRA CONTROLLERS", "How paired Bluetooth pads act on handheld (mirror P1 or P2-P4).", RK_CHOICE, HDS_EXTRA_PADS, 0, 2, n_extpad, false, true },
    { "TOUCH IN MENUS", "Tap menus, fighters and stages. Matches use buttons only.", RK_TOGGLE, HDS_TOUCH, 0, 1, n_onoff, false, true },
    { "VIBRATION", "Controller vibration strength. 0 is off.", RK_SCALE, HDS_RUMBLE, 0, 10, NULL, false, true },
    R_RESTORE,
};

typedef struct Page {
    const char* name;
    const Row* rows;
    int count;
} Page;

static const Page pages[] = {
    { "DISPLAY", rows_display, (int) (sizeof rows_display / sizeof rows_display[0]) },
    { "AUDIO", rows_audio, (int) (sizeof rows_audio / sizeof rows_audio[0]) },
    { "GAMEPLAY", rows_gameplay, (int) (sizeof rows_gameplay / sizeof rows_gameplay[0]) },
    { "CONTROLS", rows_controls, (int) (sizeof rows_controls / sizeof rows_controls[0]) },
};
#define PAGE_COUNT 4
#define VIS_ROWS 6

typedef enum Screen { SCR_PAGE, SCR_LAYOUT } Screen;
static int screen, page_sel, row_sel, row_top;
static int vis[32], nvis; /* row indices of the current page that are listed (hidden ones skipped) */
static bool restore_arm;     /* 2-step confirm for RESTORE DEFAULTS on all tabs */
static bool restart_arm;     /* 2-step confirm for APPLY & RESTART */
static const char* restart_msg; /* temporary host note when restart isn't supported */
static bool pause_map_dirty; /* remapped while paused -> re-patch GmPause button plates on close */

/* Handheld: L2/R2/L3/R3 exist only on an external DS3/DS4 (plugin) that has reported them.
 * D-pad slots (16..19) and 4-zone rear touch (12..15) follow hdset_map_phys_count(). */
static bool physUsableOnDevice(int ph, bool pstv)
{
    int const nphys = hdset_map_phys_count();
    if (ph < 0 || ph >= nphys) return false;
    if (ph >= 16) return true; /* D-pad slots */
    if (pstv) return ph < 12;
    if (ph >= 12) return ph < (nphys >= 16 ? 16 : 14);
    return ph < 8 || hdset_ext_pad_active();
}

/* Restore Defaults never turns Unlock All off: it is a one-time choice about the save, not a page setting to undo. */
static bool restoreSkips(int id) { return id == HDS_UNLOCK_ALL; }

static bool in_match; /* the page is the pause-screen overlay of a running offline match */
static bool rowAvailable(const Row* r)
{
    if (r->kind == RK_RESTART) return hdset_needs_restart();
    if (r->id == HDS_TRAINING_BOXES && !(in_match && gm_GetCurrentGameMode() == GM_TRAINING)) return false; /* listed on a Training pause only */
    return r->kind == RK_RESTORE || r->kind == RK_ACTION || (r->id >= 0 && hdset_available((HdSetId) r->id));
}
/* In a match the sim-side rows (everything under GAMEPLAY, and the widescreen camera) belong to the Options menu: changing them would change the sim. */
static bool matchOnly(int id)
{
    return in_match && (id == HDS_UCF || id == HDS_UNLOCK_ALL || id == HDS_FROZEN_STADIUM || id == HDS_CSTICK_1P || id == HDS_WIDESCREEN);
}
static bool idLocked(int id) { return id >= 0 && (hdset_locked((HdSetId) id) || matchOnly(id)); }
static bool rowLocked(const Row* r) { return idLocked(r->id); }
static bool lowLatencyForcedOff(int id) { return (id == HDS_MSAA || id == HDS_EDGE) && hdset_get(HDS_PERF_MODE) == 2; }
static bool edgeBlockedByMsaa(int id) { return id == HDS_EDGE && !lowLatencyForcedOff(id) && hdset_edge_blocked_by_msaa(); }
static bool stickFullDisabled(int id)
{
    return (id == HDS_DEADZONE || id == HDS_REACH || id == HDS_STICK_CURVE || id == HDS_GATE ||
            id == HDS_NOTCH || id == HDS_DIAG_NOTCH || id == HDS_SNAPBACK ||
            id == HDS_CSTICK_DEADZONE || id == HDS_CSTICK_REACH) &&
           hdset_get(HDS_STICK_MAP) == 0;
}
static bool triggerClickDisabled(int id)
{
    int m = hdset_get(HDS_TRIGGER_MODE);
    return id == HDS_TRIGGER_CLICK && (m == 1 || m == 2);
}
static bool lightShieldUnbound(int id)
{
    if (id != HDS_LIGHTSHIELD) return false;
    return !physUsableOnDevice(hdset_map_get(8), hdset_is_pstv());
}
static bool rowDisabled(const Row* r)
{
    return rowLocked(r) || lowLatencyForcedOff(r->id) || edgeBlockedByMsaa(r->id) || stickFullDisabled(r->id) ||
           triggerClickDisabled(r->id) || lightShieldUnbound(r->id);
}

static bool rowShowsVisualizer(int id)
{
    switch (id) {
    case HDS_STICK_MAP:
    case HDS_DEADZONE:
    case HDS_REACH:
    case HDS_STICK_CURVE:
    case HDS_GATE:
    case HDS_NOTCH:
    case HDS_DIAG_NOTCH:
    case HDS_SNAPBACK:
    case HDS_CSTICK_DEADZONE:
    case HDS_CSTICK_REACH:
    case HDS_RSTICK_MODE:
    case HDS_TRIGGER_MODE:
    case HDS_TRIGGER_CLICK:
    case HDS_LIGHTSHIELD:
        return true;
    default:
        return false;
    }
}

static bool rowUsesRightStick(int id)
{
    return id == HDS_CSTICK_DEADZONE || id == HDS_CSTICK_REACH || id == HDS_RSTICK_MODE;
}

static void listRows(const Page* pg)
{
    int i;
    nvis = 0;
    for (i = 0; i < pg->count && nvis < (int) (sizeof vis / sizeof vis[0]); i++)
        if (!(pg->rows[i].hide_unavail && !rowAvailable(&pg->rows[i]))) vis[nvis++] = i;
    if (row_sel >= nvis) row_sel = nvis - 1;
    if (row_sel < 0) row_sel = 0;
}

/* The help line: a few rows describe the choice that is set, one short line each. */
static const char* rowDesc(const Row* r)
{
    static const char* const perf[] = { "Full 960x544 with your picture settings. Recommended.", "Every effect on, 4X unless you pick a level. Heavier.",
                                        "Least input lag. Anti-aliasing and Edge Smoothing off." };
    static const char* const fps[] = { "60 FPS when steady; smooth 30 in heavy scenes on stock clocks.", "Always aims for 60.", "A steady 30. The game runs at full speed." };
    if (r->id == HDS_PERF_MODE) return perf[hdset_get(HDS_PERF_MODE) % 3];
    if (r->id == HDS_FRAME_RATE) return fps[hdset_get(HDS_FRAME_RATE) % 3];
    return r->desc;
}

static int rowGet(const Row* r) { return r->id >= 0 ? hdset_get((HdSetId) r->id) : r->lo; }

/* one value step: toggles and choices wrap, scales, camera zoom and trigger click stop at their ends on Left/Right */
static bool rowStep(const Row* r, int dir, bool wrap)
{
    int v, n;
    bool clamp_ends;
    if (r->id < 0 || !rowAvailable(r) || rowDisabled(r)) return false;
    v = rowGet(r);
    n = v + dir;
    clamp_ends = (r->kind == RK_SCALE) || (r->id == HDS_CAMERA_ZOOM) || (r->id == HDS_TRIGGER_CLICK);
    if (n < r->lo) n = wrap || !clamp_ends ? r->hi : r->lo;
    if (n > r->hi) n = wrap || !clamp_ends ? r->lo : r->hi;
    if (n == v) return false;
    hdset_set((HdSetId) r->id, n);
    return true;
}

#define SCR_L 40.0f
#define SCR_W 560.0f
#define VIZ_LIST_W 342.0f
#define ROW_Y0 124.0f
#define ROW_DY 44.0f

static void backdrop(void)
{
    if (in_match) { ui_rect(-240, 0, 1120, 480, RGBA(0x00, 0x04, 0x14, 0xE0)); return; } /* the paused match shows faintly behind */
    if (grid_ok) ui_grid(-160, 0, 960, 480);
    ui_rect(-240, 0, 1120, 480, RGBA(0x00, 0x04, 0x14, grid_ok ? 0x70 : 0xD8));
}

static void chromeHeader(const char* right)
{
    const char* title = "HD SETTINGS";
    float tw = (float) strlen(title) * 25.0f * 0.9f + 56.0f;
    ui_rectg(-240, 0, 1120, 70, RGBA(0, 0x04, 0x18, 0xE8), RGBA(0, 0x04, 0x18, 0x40));
    ui_quad(24, 14, tw, 38, 16, C_ORANGE);
    ui_quad(24, 14, 10, 38, 16, RGBA(0xFF, 0xE0, 0x80, 0xFF));
    ui_text(A_LEFT, 54, 22, 0.9f, C_INK, "%s", title);
    if (right && right[0]) ui_text(A_RIGHT, SCR_R, 24, 0.5f, C_GOLD, "%s", right);
    ui_rect(-240, 62, 1120, 2, RGBA(0xF7, 0x94, 0x1D, 0xC0));
}

static void chromeFooter(const char* desc, const char* note, const char* prompts)
{
    ui_rectg(-240, 424, 1120, 56, RGBA(0, 0x04, 0x18, 0xB0), RGBA(0, 0, 0x08, 0xE8));
    ui_rect(-240, 424, 1120, 2, RGBA(0xF7, 0x94, 0x1D, 0xC0));
    if (desc && desc[0]) {
        const float w50 = textW(desc, 0.50f), sc = w50 > SCR_W ? 0.50f * SCR_W / w50 : 0.50f;
        if (sc >= 0.40f) {
            ui_text(A_LEFT, SCR_L, 432, sc, C_WHITE, "%s", desc);
        } else {
            /* two lines, broken at the last space that fits the first */
            char l1[96];
            size_t n = 0, k;
            for (k = 1; desc[k] != '\0' && k < sizeof l1; k++) {
                if (desc[k] != ' ') continue;
                memcpy(l1, desc, k);
                l1[k] = '\0';
                if (textW(l1, 0.40f) > SCR_W) break;
                n = k;
            }
            memcpy(l1, desc, n);
            l1[n] = '\0';
            while (desc[n] == ' ') n++;
            ui_text(A_LEFT, SCR_L, 428, 0.40f, C_WHITE, "%s", l1);
            ui_text(A_LEFT, SCR_L, 442, 0.40f, C_WHITE, "%s", desc + n);
        }
    }
    if (note) ui_text(A_LEFT, SCR_L, 402, 0.40f, C_GOLD, "%s", note);
    hdsetPrompts(prompts);
}

static void tabs(void)
{
    float x = 92.0f, tw = 108.0f; /* centred on x 320 */
    int i;
    char b[16];
    bool const pstv = hdset_is_pstv(); /* PS TV: L1/R1 switch tabs (mn_80229624); a soft L2/R2 pull does not */
    melee_vita_ui_format(b, (int) sizeof b, pstv ? "{L1}" : "{L}");
    ui_text(A_CENTER, 66, midY(92, 0.66f), 0.66f, C_WHITE, "%s", b);
    for (i = 0; i < PAGE_COUNT; i++) {
        bool on = i == page_sel;
        float tx0 = x + (float) i * (tw + 8);
        if (on) {
            ui_panel(tx0 - 2, 76, tw + 4, 32, 8, 0, RGBA(0xFF, 0xFF, 0xFF, 0xFF), RGBA(0xFF, 0xFF, 0xFF, 0xFF));
            ui_rectg(tx0 + 2, 79, tw - 4, 26, RGBA(0xFF, 0xE8, 0x70, 0xFF), RGBA(0xFF, 0xBE, 0x28, 0xFF));
        } else {
            ui_panel(tx0, 78, tw, 28, 6, 1, RGBA(0x08, 0x10, 0x38, 0xB8), RGBA(0x40, 0x58, 0xA0, 0xC0));
        }
        mnTouch_Tab(tx0, 72, tw, 38, on);
        ui_text(A_CENTER, tx0 + tw / 2, midY(92, 0.46f), 0.46f, on ? (GXColor) C_DARK : (GXColor) C_GOLD, "%s", pages[i].name);
    }
    melee_vita_ui_format(b, (int) sizeof b, pstv ? "{R1}" : "{R}");
    ui_text(A_CENTER, 574, midY(92, 0.66f), 0.66f, C_WHITE, "%s", b);
}

static void drawValue(const Row* r, float y, bool sel, float row_w, bool compact)
{
    bool avail = rowAvailable(r), locked = rowLocked(r);
    bool forcedOff = lowLatencyForcedOff(r->id), edgeMsaaOff = edgeBlockedByMsaa(r->id);
    bool stickOff = stickFullDisabled(r->id);
    bool clickOff = triggerClickDisabled(r->id);
    bool lsUnbound = lightShieldUnbound(r->id);
    bool dis = locked || forcedOff || edgeMsaaOff || stickOff || clickOff || lsUnbound;
    int v = rowGet(r);
    GXColor dim = sel ? (GXColor) C_DIMSEL : (GXColor) C_DIM;
    GXColor tc = !avail || dis ? dim : sel ? (GXColor) C_DARK : (GXColor) C_WHITE;
    float rx = SCR_L + row_w - (compact ? 18.0f : 22.0f);
    float vsc = compact ? 0.40f : 0.50f;
    if (r->kind == RK_RESTORE || r->kind == RK_RESTART) return;
    if (r->kind == RK_ACTION) { ui_text(A_RIGHT, rx, midY(y + 18, vsc), vsc, sel ? (GXColor) C_DARK : (GXColor) C_WHITE, "OPEN"); return; }
    if (!avail) { ui_text(A_RIGHT, rx, midY(y + 18, compact ? 0.38f : 0.46f), compact ? 0.38f : 0.46f, dim, "NOT AVAILABLE"); return; }
    if (forcedOff) { ui_text(A_RIGHT, rx, midY(y + 18, compact ? 0.38f : 0.46f), compact ? 0.38f : 0.46f, dim, "FORCED OFF"); return; }
    if (edgeMsaaOff) { ui_text(A_RIGHT, rx, midY(y + 18, compact ? 0.38f : 0.46f), compact ? 0.38f : 0.46f, dim, "OFF (MSAA)"); return; }
    if (clickOff) { ui_text(A_RIGHT, rx, midY(y + 18, compact ? 0.38f : 0.46f), compact ? 0.38f : 0.46f, dim, hdset_get(HDS_TRIGGER_MODE) == 1 ? "DIGITAL ONLY" : "ANALOG ONLY"); return; }
    if (lsUnbound) { ui_text(A_RIGHT, rx, midY(y + 18, compact ? 0.36f : 0.44f), compact ? 0.36f : 0.44f, dim, compact ? "UNBOUND" : "BIND A BUTTON FIRST"); return; }
    if (r->kind == RK_SCALE) {
        int k;
        float pitch = compact ? 10.0f : 15.0f;
        float bw = compact ? 7.5f : 11.0f;
        float bx = rx - 10.0f * pitch - (compact ? 24.0f : 34.0f);
        for (k = 0; k < 10; k++) {
            bool lit = k < v;
            GXColor on = dis ? RGBA(0x50, 0x58, 0x70, 0xFF) : sel ? RGBA(0x28, 0x28, 0x28, 0xFF) : RGBA(0xFF, 0xD2, 0x50, 0xFF);
            GXColor off = dis ? RGBA(0x24, 0x2C, 0x44, 0xFF) : sel ? RGBA(0xA0, 0x7C, 0x20, 0xFF) : RGBA(0x30, 0x40, 0x78, 0xFF);
            ui_rect(bx + (float) k * pitch, y + 9, bw, 18, lit ? on : off);
        }
        ui_text(A_RIGHT, rx, midY(y + 18, compact ? 0.38f : 0.46f), compact ? 0.38f : 0.46f, tc, v == 0 ? "OFF" : "%d", v);
    } else {
        const char* nm = locked ? (matchOnly(r->id) ? "OPTIONS ONLY" : "LOCKED ONLINE")
                                : (r->id == HDS_FRAME_RATE && v == 0) ? (hdset_frame_rate_auto_hz() == 30 ? "AUTO (30)" : "AUTO (60)")
                                : (v >= r->lo && v <= r->hi ? r->names[v - r->lo] : "?");
        ui_text(A_RIGHT, rx, midY(y + 18, vsc), vsc, tc, "%s", nm);
        if (sel && !dis) {
            ui_arrow(rx - textW(nm, vsc) - 9, y + 18, -3.5f, 0, tc);
            ui_arrow(rx + 9, y + 18, 3.5f, 0, tc);
        }
    }
}

/* ---- Live Stick & Trigger Visualizer (Controls tab) ----------------------- */
static int clampI(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

static void drawStickTriggerVisualizer(const Row* cr, int port)
{
    PcHdLivePad lp;
    int p = (port >= 0 && port < 4) ? port : 0;
    bool cstick = rowUsesRightStick(cr->id);
    bool full_range = hdset_get(HDS_STICK_MAP) == 0;
    int dz_step = hdset_get(cstick ? HDS_CSTICK_DEADZONE : HDS_DEADZONE);
    int gate = hdset_get(HDS_GATE);
    int notch = hdset_get(HDS_NOTCH);
    int diag = hdset_get(HDS_DIAG_NOTCH);
    int ls_str = hdset_get(HDS_LIGHTSHIELD);
    int tclick_val = 120 + hdset_get(HDS_TRIGGER_CLICK) * 5;
    int tmode = hdset_get(HDS_TRIGGER_MODE);

    const float px = 392.0f, py = 124.0f, pw = 208.0f, ph = 260.0f;
    const float cx = px + pw * 0.5f, cy = 216.0f, R = 64.0f;

    int raw_x, raw_y, map_x, map_y;
    float rxf, ryf, mxf, myf;
    int lt, rt;

    if (!pc_hdset_live_pad_state_port(p, &lp)) {
        const HSD_PadStatus* st = &HSD_PadMasterStatus[p];
        memset(&lp, 0, sizeof lp);
        lp.map_x = st->stickX;
        lp.map_y = st->stickY;
        lp.raw_x = (int8_t) clampI((int) st->stickX * 127 / 80, -127, 127);
        lp.raw_y = (int8_t) clampI((int) st->stickY * 127 / 80, -127, 127);
        lp.map_cx = st->subStickX;
        lp.map_cy = st->subStickY;
        lp.raw_cx = (int8_t) clampI((int) st->subStickX * 127 / 80, -127, 127);
        lp.raw_cy = (int8_t) clampI((int) st->subStickY * 127 / 80, -127, 127);
        lp.map_lt = st->analogL;
        lp.map_rt = st->analogR;
        lp.raw_lt = st->analogL;
        lp.raw_rt = st->analogR;
        lp.has_ext_pad = hdset_ext_pad_active();
        lp.buttons_mask = st->button;
    }

    raw_x = cstick ? lp.raw_cx : lp.raw_x;
    raw_y = cstick ? lp.raw_cy : lp.raw_y;
    map_x = cstick ? lp.map_cx : lp.map_x;
    map_y = cstick ? lp.map_cy : lp.map_y;
    lt = lp.raw_lt;
    rt = lp.raw_rt;

    /* Panel backdrop & title */
    ui_panel(px, py, pw, ph, 10, 1.5f, RGBA(0x06, 0x0C, 0x28, 0xEC), RGBA(0x58, 0x74, 0xC0, 0xE0));
    ui_text(A_CENTER, cx, midY(138, 0.34f), 0.34f, C_GOLD, cstick ? "RIGHT STICK LIVE" : "LEFT STICK LIVE");

    /* Subtle dark disc backing */
    ui_disc(cx, cy, R, RGBA(0x0B, 0x12, 0x36, 0xFF));

    /* Crosshair axes */
    ui_line(cx - R, cy, cx + R, cy, 1.0f, RGBA(0x34, 0x44, 0x78, 0xB0));
    ui_line(cx, cy - R, cx, cy + R, 1.0f, RGBA(0x34, 0x44, 0x78, 0xB0));

    /* Melee walk/tilt ring (~28.75%) and dash/smash ring (80%) */
    ui_ring(cx, cy, R * 0.2875f, 20, 1.0f, 0.0f, RGBA(0x40, 0x58, 0x98, 0x90));
    ui_ring(cx, cy, R * 0.80f, 24, 1.2f, 0.0f, RGBA(0xD8, 0x88, 0x30, 0xA0));

    /* Deadzone ring (scales directly with deadzone 1..10 -> 4*n / 127) */
    if (!full_range) {
        float dz_r = (float) (4 * dz_step) / 127.0f * R;
        if (dz_r >= 2.0f) {
            ui_ring(cx, cy, dz_r, 18, 1.4f, 0.0f, RGBA(0xF0, 0x58, 0x58, 0xC8));
        }
    }

    /* Outer +-80 circle */
    ui_ring(cx, cy, R, 28, 1.8f, 0.0f, RGBA(0x88, 0xA2, 0xEC, 0xFF));

    /* Optional Octagon gate outline on Left Stick only (Right/C-Stick always uses Round Gate) */
    if (!full_range && !cstick && gate == 1) {
        ui_ring(cx, cy, R, 8, 1.8f, 0.0f, RGBA(0xFF, 0xD2, 0x50, 0xE8));
    }

    /* Cardinal notch ticks (width hints cardinal snap strength) */
    if (!full_range && !cstick && notch > 0) {
        float tick = 5.0f + (float) notch * 0.4f;
        GXColor nc = RGBA(0xFF, 0xD2, 0x50, 0xD0);
        ui_line(cx - R - 2.0f, cy, cx - R + tick, cy, 2.0f, nc);
        ui_line(cx + R - tick, cy, cx + R + 2.0f, cy, 2.0f, nc);
        ui_line(cx, cy - R - 2.0f, cx, cy - R + tick, 2.0f, nc);
        ui_line(cx, cy + R - tick, cx, cy + R + 2.0f, 2.0f, nc);
    }

    /* Diagonal notch ticks (Shield Drop +-45 deg lower, + Wavedash +-17 deg lower) */
    if (!full_range && !cstick && diag > 0) {
        static const float k_sd_ang[2] = { 0.785398f, 2.356194f };  /* +45 deg, +135 deg (down-right, down-left in canvas Y+) */
        static const float k_wd_ang[2] = { 0.296706f, 2.844887f };  /* +17 deg, +163 deg */
        int k;
        GXColor sc = RGBA(0x40, 0xE8, 0xFF, 0xE0);
        for (k = 0; k < 2; k++) {
            float ca = cosf(k_sd_ang[k]), sa = sinf(k_sd_ang[k]);
            ui_line(cx + (R - 7.0f) * ca, cy + (R - 7.0f) * sa, cx + (R + 3.0f) * ca, cy + (R + 3.0f) * sa, 2.0f, sc);
        }
        if (diag >= 2) {
            GXColor wc = RGBA(0x80, 0xFF, 0x90, 0xE0);
            for (k = 0; k < 2; k++) {
                float ca = cosf(k_wd_ang[k]), sa = sinf(k_wd_ang[k]);
                ui_line(cx + (R - 7.0f) * ca, cy + (R - 7.0f) * sa, cx + (R + 3.0f) * ca, cy + (R + 3.0f) * sa, 2.0f, wc);
            }
        }
    }

    /* Raw stick ghost dot (gray) + mapped stick crosshair/dot (bright cyan-green) */
    rxf = (float) raw_x / 127.0f;
    ryf = (float) raw_y / 127.0f;
    mxf = (float) map_x / 80.0f;
    myf = (float) map_y / 80.0f;
    {
        float rmag = sqrtf(rxf * rxf + ryf * ryf);
        float mmag = sqrtf(mxf * mxf + myf * myf);
        float rx_pos, ry_pos, mx_pos, my_pos;
        if (rmag > 1.08f) { rxf *= 1.08f / rmag; ryf *= 1.08f / rmag; }
        if (mmag > 1.08f) { mxf *= 1.08f / mmag; myf *= 1.08f / mmag; }
        rx_pos = cx + rxf * R;
        ry_pos = cy - ryf * R;
        mx_pos = cx + mxf * R;
        my_pos = cy - myf * R;
        if (fabsf(mx_pos - rx_pos) > 1.5f || fabsf(my_pos - ry_pos) > 1.5f) {
            ui_line(rx_pos, ry_pos, mx_pos, my_pos, 1.5f, RGBA(0x90, 0xA0, 0xC8, 0x90));
        }
        ui_disc(rx_pos, ry_pos, 3.8f, RGBA(0x98, 0xA0, 0xB8, 0xB8));
        ui_line(mx_pos - 7.0f, my_pos, mx_pos + 7.0f, my_pos, 1.5f, RGBA(0x40, 0xFF, 0xDC, 0xFF));
        ui_line(mx_pos, my_pos - 7.0f, mx_pos, my_pos + 7.0f, 1.5f, RGBA(0x40, 0xFF, 0xDC, 0xFF));
        ui_disc(mx_pos, my_pos, 4.2f, RGBA(0x40, 0xFF, 0xB8, 0xFF));
    }

    /* Live mapped numeric readout (-1.00 .. +1.00) */
    {
        int x100 = clampI(map_x * 100 / 80, -159, 159);
        int y100 = clampI(map_y * 100 / 80, -159, 159);
        ui_text(A_CENTER, cx, midY(294, 0.30f), 0.30f, C_WHITE, "X:%c%d.%02d  Y:%c%d.%02d",
                x100 < 0 ? '-' : '+', abs(x100) / 100, abs(x100) % 100,
                y100 < 0 ? '-' : '+', abs(y100) / 100, abs(y100) % 100);
    }

    /* L / R Trigger analog fill bars (physical raw pull vs Hard Press Click & Light Shield ticks) */
    ui_text(A_CENTER, cx, midY(314, 0.30f), 0.30f, C_GOLD, "TRIGGERS (CLICK:%d)", tclick_val);
    {
        const float bx = px + 26.0f, bw = 136.0f, bh = 13.0f;
        const float ls_x = bx + bw * (float) (45 + (ls_str - 1) * 10) / 255.0f;
        const float clk_x = bx + bw * (float) tclick_val / 255.0f;
        int ti;
        for (ti = 0; ti < 2; ti++) {
            float by = ti == 0 ? 326.0f : 350.0f;
            int val = ti == 0 ? lt : rt;
            bool clicked = (lp.buttons_mask & (ti == 0 ? PAD_TRIGGER_L : PAD_TRIGGER_R)) != 0;
            float fw = bw * (float) clampI(val, 0, 255) / 255.0f;
            ui_text(A_LEFT, px + 10.0f, midY(by + bh * 0.5f, 0.32f), 0.32f, clicked ? (GXColor) C_GOLD : (GXColor) C_WHITE, ti == 0 ? "L" : "R");
            ui_rect(bx, by, bw, bh, RGBA(0x14, 0x1E, 0x48, 0xFF));
            if (fw >= 1.0f) {
                ui_rect(bx, by + 1.0f, fw, bh - 2.0f, clicked ? RGBA(0xFF, 0xD2, 0x50, 0xFF) : RGBA(0x40, 0xD8, 0xFF, 0xFF));
            }
            /* Light Shield strength tick (sky blue) */
            ui_rect(ls_x - 0.75f, by - 1.0f, 1.5f, bh + 2.0f, RGBA(0x60, 0xB8, 0xFF, 0xB8));
            /* Hard Press Click threshold tick (bright orange-red; shown in Analog+Click mode) */
            if (tmode == 0) {
                ui_rect(clk_x - 1.0f, by - 2.5f, 2.0f, bh + 5.0f, RGBA(0xFF, 0x64, 0x30, 0xFF));
            }
            ui_text(A_RIGHT, px + pw - 8.0f, midY(by + bh * 0.5f, 0.28f), 0.28f, C_GREY, "%d", val);
        }
    }
}

/* ---- the button layout screen --------------------------------------------- */
typedef struct MapAct { const char* key; const char* what; int action; } MapAct;
static const MapAct map_acts[] = {
    { "A", "ATTACK", 0 }, { "B", "SPECIAL", 1 }, { "X", "JUMP", 2 }, { "Y", "JUMP", 3 }, { "L", "SHIELD", 4 },
    { "R", "SHIELD", 5 }, { "Z", "GRAB", 6 }, { "START", "PAUSE", 7 }, { "LS", "LIGHT SHIELD", 8 },
    { "SH", "SHORT HOP", 9 }, { "FH", "FULL HOP", 10 }, { "MOD", "LS MOD", 11 },
};
#define MAP_ACTS_MAX 12
#define MAP_VIS_ROWS 9
static int map_sel, map_top, listen_t, map_flash;
static const char* map_msg;
static int preset_sel = -1; /* >= 0: choosing a layout preset (the picture and list preview it) */
static int listen_guard;    /* frames of ignored menu input after a bind: the held button may now be another GameCube button */
static int map_port;        /* the port editing the layout (P1..P4 on PS TV / multi-pad) */

static char map_note[96]; /* map_msg text that names buttons */

static int mapActCount(void)
{
    int n = hdset_map_action_count();
    if (n < 9) n = 9;
    if (n > MAP_ACTS_MAX) n = MAP_ACTS_MAX;
    return n;
}

static int mapGetLive(int action)
{
    return hdset_map_per_port_supported() ? hdset_map_get_port(map_port, action) : hdset_map_get(action);
}

static bool mapAssignLive(int action, int phys)
{
    return hdset_map_per_port_supported() ? hdset_map_assign_port(map_port, action, phys) : hdset_map_assign(action, phys);
}

static void mapUnbindLive(int action)
{
    if (hdset_map_per_port_supported()) hdset_map_unbind_port(map_port, action);
    else hdset_map_unbind(action);
}

static bool mapPresetApplyLive(int preset)
{
    return hdset_map_per_port_supported() ? hdset_map_preset_apply_port(map_port, preset) : hdset_map_preset_apply(preset);
}

static int mapPresetCurrentLive(void)
{
    return hdset_map_per_port_supported() ? hdset_map_preset_current_port(map_port) : hdset_map_preset_current();
}

static const char* mapPhysName(int phys)
{
    return hdset_map_phys_name_ex(phys);
}

/* "ATTACK (A)", "PAUSE", "LIGHT SHIELD", "SHORT HOP": as the rows call them */
static const char* mapActName(int i, char* out, size_t cap)
{
    if (map_acts[i].action < 7) snprintf(out, cap, "%s (%s)", map_acts[i].what, map_acts[i].key);
    else snprintf(out, cap, "%s", map_acts[i].what);
    return out;
}

/* Puts action row `sel` on physical button `phys` and says what happened: a taken button swaps, and the action that moved is named. */
static bool mapBind(int sel, int phys)
{
    char a[24], b[24];
    int i, other = -1;
    int const nacts = mapActCount();
    int const old = mapGetLive(map_acts[sel].action);
    for (i = 0; i < nacts; i++)
        if (i != sel && mapGetLive(map_acts[i].action) == phys) other = i;
    mapActName(sel, a, sizeof a);
    if (!mapAssignLive(map_acts[sel].action, phys)) {
        if (other >= 0) snprintf(map_note, sizeof map_note, "%s is %s. Use a free button or one of the two jumps.", mapPhysName(phys), mapActName(other, b, sizeof b));
        else snprintf(map_note, sizeof map_note, "%s cannot be used here.", mapPhysName(phys));
        map_msg = map_note;
        return false;
    }
    if (other >= 0 && old >= 0) snprintf(map_note, sizeof map_note, "Swapped: %s is now %s.", mapPhysName(old), mapActName(other, b, sizeof b));
    else if (other >= 0) snprintf(map_note, sizeof map_note, "%s is now %s. %s is off.", mapPhysName(phys), a, mapActName(other, b, sizeof b));
    else snprintf(map_note, sizeof map_note, "%s is now %s.", mapPhysName(phys), a);
    map_msg = map_note;
    return true;
}

/* the layout shown: the live one, or the preset being chosen */
static int mapGet(int action) { return preset_sel >= 0 ? hdset_map_preset_phys(preset_sel, action) : mapGetLive(action); }

/* action bound to physical slot `phys` in the layout shown (reveals duplicate bindings on the diagram) */
static int mapGetPhys(int phys)
{
    int a, nacts = mapActCount();
    if (preset_sel < 0) {
        int act = hdset_map_get_phys_port(map_port, phys);
        if (act >= 0) return act;
        /* fallback when pad layer only provides action->phys lookup */
        if (melee_vita_pad_get_mapping != NULL) return -1;
    }
    for (a = 0; a < nacts; a++)
        if (mapGet(map_acts[a].action) == phys) return map_acts[a].action;
    return -1;
}

static int mapActIndex(int action)
{
    int a, nacts = mapActCount();
    for (a = 0; a < nacts; a++)
        if (map_acts[a].action == action) return a;
    return -1;
}

/* Optional actions (8+: light shield, short hop, full hop, ls mod) or twin jump (X/Y) / twin shield (L/R) when the twin is still bound. */
static bool mapCanUnbind(int act_id)
{
    if (act_id >= 8) return true;
    if (act_id == 2 || act_id == 3) return mapGetLive(act_id == 2 ? 3 : 2) >= 0;
    if (act_id == 4 || act_id == 5) return mapGetLive(act_id == 4 ? 5 : 4) >= 0;
    return false;
}

/* an action sits on physical button `phys` in the layout shown */
static bool mapActOn(int phys)
{
    return mapGetPhys(phys) >= 0;
}

/* a Vita drawn from plain shapes (no logo, no brand): where each physical button sits, in canvas px */
typedef struct PhysPos { float x, y; } PhysPos;
static const PhysPos phys_pos[20] = {
    { 568, 244 }, { 587, 225 }, { 549, 225 }, { 568, 206 }, /* 0..3: cross circle square triangle */
    { 392, 178 }, { 548, 178 },                             /* 4..5: L R */
    { 510, 317 }, { 556, 317 },                             /* 6..7: select start (under the right stick) */
    { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 },                 /* 8..11: L2 R2 L3 R3 */
    { 400, 346 }, { 540, 346 },                             /* 12..13: rear left/TL, rear right/TR */
    { 400, 374 }, { 540, 374 },                             /* 14..15: rear BL, rear BR (4-zone) */
    { 366, 213 }, { 366, 232 }, { 356, 222.5f }, { 376, 222.5f }, /* 16..19: D-UP, D-DOWN, D-LEFT, D-RIGHT */
};

/* PS TV / DS3 / DS4 controller layout (plain geometric shapes, no logo/brand) */
static const PhysPos pstv_pos[20] = {
    { 564, 250 }, { 583, 231 }, { 545, 231 }, { 564, 212 }, /* 0..3: cross circle square triangle */
    { 396, 164 }, { 550, 164 },                             /* 4..5: L1 R1 */
    { 446, 232 }, { 500, 232 },                             /* 6..7: select start */
    { 396, 133 }, { 550, 133 },                             /* 8..9: L2 R2 */
    { 406, 353 }, { 540, 353 },                             /* 10..11: L3 R3 badge boxes (sticks at 432/514, 282) */
    { 0, 0 }, { 0, 0 }, { 0, 0 }, { 0, 0 },                 /* 12..15: rear touch (handheld only) */
    { 379, 218 }, { 379, 240 }, { 368, 229 }, { 390, 229 }, /* 16..19: D-UP, D-DOWN, D-LEFT, D-RIGHT */
};

static void pstvPicture(float ox, int hi_phys)
{
    int i, p;
    int const nphys = hdset_map_phys_count();
    float pulse = 0.5f + 0.5f * sinf((float) ui_frame * 0.18f);
    GXColor edge = RGBA(0x8C, 0xA0, 0xE8, 0xFF), body = RGBA(0x10, 0x16, 0x3C, 0xF0), gold = RGBA(0xFF, 0xD2, 0x50, 0xFF);
    static const char* const trig_lbl[4] = { "L1", "R1", "L2", "R2" };
    static const int trig_phys[4] = { 4, 5, 8, 9 };
    /* gamepad body & grips */
    ui_panel(ox + 344, 282, 54, 46, 14, 2, body, edge);
    ui_panel(ox + 548, 282, 54, 46, 14, 2, body, edge);
    ui_panel(ox + 344, 184, 258, 126, 26, 2, body, edge);
    ui_text(A_CENTER, ox + 473, midY(196, 0.30f), 0.30f, C_DIM, hdset_is_pstv() ? "PS TV PAD" : "DS3 / DS4 PAD");
    /* d-pad (highlights individual arm when D-pad slot 16..19 is focused) */
    ui_rect(ox + 368, 226, 22, 6, edge);
    ui_rect(ox + 376, 218, 6, 22, edge);
    if (hi_phys == 16) ui_rect(ox + 375, 216, 8, 11, gold);
    else if (hi_phys == 17) ui_rect(ox + 375, 231, 8, 11, gold);
    else if (hi_phys == 18) ui_rect(ox + 366, 225, 11, 8, gold);
    else if (hi_phys == 19) ui_rect(ox + 381, 225, 11, 8, gold);
    /* L2/R2 and L1/R1 triggers */
    for (i = 0; i < 4; i++) {
        int ph = trig_phys[i];
        bool h = hi_phys == ph;
        float cx = ox + pstv_pos[ph].x, cy = pstv_pos[ph].y;
        float hh = ph >= 8 ? 26.0f : 24.0f;
        ui_panel(cx - 44.0f, cy - hh * 0.5f, 88.0f, hh, 7, 1,
                 h ? gold : (GXColor) RGBA(0x20, 0x28, 0x58, 0xFF), h ? gold : edge);
        ui_text(A_LEFT, cx - 36.0f, midY(cy, 0.28f), 0.28f, h ? (GXColor) C_DARK : (GXColor) C_DIM, "%s", trig_lbl[i]);
    }
    /* analog sticks (highlight rim for L3/R3) */
    ui_disc(ox + 432, 282, 16, hi_phys == 10 ? gold : (GXColor) RGBA(0x38, 0x48, 0x88, 0xFF));
    ui_disc(ox + 432, 282, 12, RGBA(0x18, 0x20, 0x48, 0xFF));
    ui_text(A_CENTER, ox + 432, midY(282, 0.26f), 0.26f, hi_phys == 10 ? gold : (GXColor) C_DIM, "L3");
    ui_disc(ox + 514, 282, 16, hi_phys == 11 ? gold : (GXColor) RGBA(0x38, 0x48, 0x88, 0xFF));
    ui_disc(ox + 514, 282, 12, RGBA(0x18, 0x20, 0x48, 0xFF));
    ui_text(A_CENTER, ox + 514, midY(282, 0.26f), 0.26f, hi_phys == 11 ? gold : (GXColor) C_DIM, "R3");
    /* L3/R3 badge boxes below the controller (in place of handheld rear touch) */
    for (i = 10; i < 12; i++) {
        bool h = hi_phys == i;
        ui_panel(ox + pstv_pos[i].x - 62, 338, 124, 30, 8, 1,
                 h ? RGBA(0x60, 0x50, 0x10, 0xFF) : RGBA(0x08, 0x10, 0x38, 0xB8),
                 h ? gold : RGBA(0x40, 0x58, 0xA0, 0xC0));
        ui_text(A_CENTER, ox + pstv_pos[i].x, midY(mapActOn(i) ? 347 : 353, 0.28f), 0.28f, h ? gold : (GXColor) C_DIM, i == 10 ? "L3 STICK" : "R3 STICK");
    }
    /* face buttons & select/start */
    for (i = 0; i < 8; i++) {
        if (i == 4 || i == 5) continue;
        {
            float x = ox + pstv_pos[i].x, y = pstv_pos[i].y;
            bool h = hi_phys == i;
            if (i < 4) {
                ui_disc(x, y, 10.5f, h ? gold : (GXColor) RGBA(0x70, 0x80, 0xC8, 0xFF));
                ui_disc(x, y, 8.5f, RGBA(0x18, 0x1C, 0x3C, 0xFF));
            } else {
                ui_panel(x - 21, y - 8, 42, 16, 5, 1,
                         h ? RGBA(0x60, 0x50, 0x10, 0xFF) : RGBA(0x20, 0x28, 0x58, 0xFF), h ? gold : edge);
            }
        }
    }
    /* live mapped Melee actions on every PS TV / DS3 / DS4 physical slot (0..11 and D-pad 16..19; shows duplicate bindings) */
    for (p = 0; p < nphys && p < 20; p++) {
        int act, a;
        if (p >= 12 && p < 16) continue;
        act = mapGetPhys(p);
        a = mapActIndex(act);
        if (a < 0) continue;
        {
            float x = ox + pstv_pos[p].x, y = pstv_pos[p].y;
            bool sel = a == map_sel && preset_sel < 0;
            GXColor c = sel ? (GXColor) gold : (GXColor) C_WHITE;
            if (p < 4) ui_text(A_CENTER, x, midY(y, 0.30f), 0.30f, c, "%s", map_acts[a].key);
            else if (p == 4 || p == 5 || p == 8 || p == 9)
                ui_text(A_RIGHT, x + 36.0f, midY(y, 0.30f), 0.30f, sel ? (GXColor) C_DARK : (GXColor) C_WHITE, "%s", map_acts[a].key);
            else if (p < 8) ui_text(A_CENTER, x, midY(y, 0.28f), 0.28f, c, "%s", map_acts[a].key);
            else if (p < 12) ui_text(A_CENTER, x, midY(360, 0.28f), 0.28f, c, "%s", map_acts[a].key);
            else ui_text(A_CENTER, x, midY(y, 0.24f), 0.24f, sel ? (GXColor) C_DARK : (GXColor) C_GOLD, "%s", map_acts[a].key);
        }
    }
    if (hi_phys >= 0 && hi_phys < 4) ui_disc(ox + pstv_pos[hi_phys].x, pstv_pos[hi_phys].y, 12.5f + 1.5f * pulse, RGBA(0xFF, 0xD2, 0x50, 0x70));
}

static void vitaPicture(float ox, int hi_phys)
{
    int i, p;
    int const nphys = hdset_map_phys_count();
    bool const rear4 = nphys >= 16;
    float pulse;
    GXColor edge, body, gold;
    if (hdset_is_pstv() || hdset_ext_pad_active()) { pstvPicture(ox, hi_phys); return; }
    pulse = 0.5f + 0.5f * sinf((float) ui_frame * 0.18f);
    edge = RGBA(0x8C, 0xA0, 0xE8, 0xFF);
    body = RGBA(0x10, 0x16, 0x3C, 0xF0);
    gold = RGBA(0xFF, 0xD2, 0x50, 0xFF);
    /* body, screen, shoulders, sticks, d-pad */
    ui_panel(ox + 335, 190, 270, 142, 34, 2, body, edge);
    ui_panel(ox + 392, 200, 156, 88, 6, 1, RGBA(0x04, 0x08, 0x20, 0xFF), RGBA(0x50, 0x60, 0xA0, 0xFF));
    ui_panel(ox + 350, 168, 84, 18, 8, 1, RGBA(0x20, 0x28, 0x58, 0xFF), edge);
    ui_panel(ox + 506, 168, 84, 18, 8, 1, RGBA(0x20, 0x28, 0x58, 0xFF), edge);
    ui_disc(ox + 366, 280, 14, RGBA(0x20, 0x28, 0x58, 0xFF));
    ui_disc(ox + 366, 280, 9, RGBA(0x08, 0x0C, 0x28, 0xFF));
    ui_disc(ox + 574, 292, 14, RGBA(0x20, 0x28, 0x58, 0xFF));
    ui_disc(ox + 574, 292, 9, RGBA(0x08, 0x0C, 0x28, 0xFF));
    ui_rect(ox + 357, 220, 18, 5, edge); ui_rect(ox + 363.5f, 213, 5, 19, edge);
    if (hi_phys == 16) ui_rect(ox + 362.5f, 212, 7, 9, gold);
    else if (hi_phys == 17) ui_rect(ox + 362.5f, 224, 7, 9, gold);
    else if (hi_phys == 18) ui_rect(ox + 356, 219, 9, 7, gold);
    else if (hi_phys == 19) ui_rect(ox + 367, 219, 9, 7, gold);
    ui_text(A_CENTER, ox + 470, midY(244, 0.34f), 0.34f, C_DIM, "SCREEN");
    /* rear touch zones: 4-zone grid (REAR TL/TR/BL/BR) in v1.2, or 2-zone (REAR LEFT/RIGHT) in v1.1 */
    if (rear4) {
        static const char* const rlbl[4] = { "REAR TL", "REAR TR", "REAR BL", "REAR BR" };
        for (i = 0; i < 4; i++) {
            int ph = 12 + i;
            bool h = hi_phys == ph;
            float rx = ox + ((i & 1) ? 540.0f : 400.0f);
            float ry = (i < 2) ? 336.0f : 364.0f;
            ui_panel(rx - 62, ry, 124, 24, 6, 1,
                     h ? RGBA(0x60, 0x50, 0x10, 0xFF) : RGBA(0x08, 0x10, 0x38, 0xB8),
                     h ? gold : RGBA(0x40, 0x58, 0xA0, 0xC0));
            ui_text(A_LEFT, rx - 54, midY(ry + 12, 0.26f), 0.26f, h ? gold : (GXColor) C_DIM, "%s", rlbl[i]);
        }
    } else {
        for (i = 12; i < 14; i++) {
            bool h = hi_phys == i;
            ui_panel(ox + phys_pos[i].x - 62, 338, 124, 30, 8, 1, h ? RGBA(0x60, 0x50, 0x10, 0xFF) : RGBA(0x08, 0x10, 0x38, 0xB8), h ? gold : RGBA(0x40, 0x58, 0xA0, 0xC0));
            ui_text(A_CENTER, ox + phys_pos[i].x, midY(mapActOn(i) ? 347 : 353, 0.30f), 0.30f, C_DIM, i == 12 ? "REAR LEFT" : "REAR RIGHT");
        }
    }
    /* the buttons */
    for (i = 0; i < 8; i++) {
        float x = ox + phys_pos[i].x, y = phys_pos[i].y;
        bool h = hi_phys == i;
        if (i < 4) {
            ui_disc(x, y, 10.5f, h ? gold : (GXColor) RGBA(0x70, 0x80, 0xC8, 0xFF));
            ui_disc(x, y, 8.5f, RGBA(0x18, 0x1C, 0x3C, 0xFF));
        } else if (i < 6) {
            if (h) ui_panel(ox + phys_pos[i].x - 42, 166, 84, 22, 9, 0, gold, gold);
        } else {
            ui_panel(x - 21, y - 7, 42, 14, 5, 1, h ? RGBA(0x60, 0x50, 0x10, 0xFF) : RGBA(0x20, 0x28, 0x58, 0xFF), h ? gold : edge);
        }
    }
    /* the live mapping: inspect every physical slot 0..19 so duplicate bindings are always visible */
    for (p = 0; p < nphys && p < 20; p++) {
        int act, a;
        if ((p >= 8 && p < 12) || (!rear4 && p >= 14 && p < 16)) continue;
        act = mapGetPhys(p);
        a = mapActIndex(act);
        if (a < 0) continue;
        {
            float x = ox + phys_pos[p].x, y = phys_pos[p].y;
            bool sel = a == map_sel && preset_sel < 0;
            GXColor c = sel ? (GXColor) gold : (GXColor) C_WHITE;
            if (p < 4) ui_text(A_CENTER, x, midY(y, 0.30f), 0.30f, c, "%s", map_acts[a].key);
            else if (p < 6) ui_text(A_CENTER, x, midY(177, 0.32f), 0.32f, sel ? (GXColor) C_DARK : (GXColor) C_WHITE, "%s", map_acts[a].key);
            else if (p < 8) ui_text(A_CENTER, x, midY(y, 0.28f), 0.28f, c, "%s", map_acts[a].key);
            else if (p < 16) {
                if (rear4) {
                    int ri = p - 12;
                    float rx = ox + ((ri & 1) ? 540.0f : 400.0f);
                    float ry = (ri < 2) ? 348.0f : 376.0f;
                    ui_text(A_RIGHT, rx + 54, midY(ry, 0.28f), 0.28f, c, "%s", map_acts[a].key);
                } else {
                    ui_text(A_CENTER, x, midY(360, 0.28f), 0.28f, c, "%s", map_acts[a].key);
                }
            } else {
                ui_text(A_CENTER, x, midY(y, 0.24f), 0.24f, sel ? (GXColor) C_DARK : (GXColor) C_GOLD, "%s", map_acts[a].key);
            }
        }
    }
    if (hi_phys >= 0 && hi_phys < 4) ui_disc(ox + phys_pos[hi_phys].x, phys_pos[hi_phys].y, 12.5f + 1.5f * pulse, RGBA(0xFF, 0xD2, 0x50, 0x70));
}

static void layoutFrame(u32 in, int port)
{
    int i;
    bool pstv = hdset_is_pstv();
    bool ext_pic = pstv || hdset_ext_pad_active();
    bool multi_port = pstv || hdset_map_per_port_supported();
    int const nacts = mapActCount();
    int raw_sel_phys;
    int sel_phys;
    int const npre = hdset_map_preset_count();
    char hdr[32];

    if (map_sel >= nacts) map_sel = nacts - 1;
    if (map_sel < 0) map_sel = 0;
    if (map_sel < map_top) map_top = map_sel;
    if (map_sel >= map_top + MAP_VIS_ROWS) map_top = map_sel - MAP_VIS_ROWS + 1;
    if (map_top < 0) map_top = 0;

    raw_sel_phys = mapGet(map_acts[map_sel].action);
    sel_phys = physUsableOnDevice(raw_sel_phys, pstv) ? raw_sel_phys : -1;

    backdrop();
    if (multi_port) snprintf(hdr, sizeof hdr, "P%d BUTTON LAYOUT", (map_port >= 0 && map_port < 4 ? map_port : 0) + 1);
    else snprintf(hdr, sizeof hdr, "BUTTON LAYOUT");
    chromeHeader(hdr);
    ui_text(A_LEFT, SCR_L, 76, 0.4f, C_GOLD, "ACTION");
    ui_text(A_RIGHT, 330, 76, 0.4f, C_GOLD, "BUTTON");
    if (multi_port) {
        char ptmpl[64], pbuf[64];
        snprintf(ptmpl, sizeof ptmpl, "PORT: P%d   ({L1}/{R1} SWITCH)", (map_port >= 0 && map_port < 4 ? map_port : 0) + 1);
        melee_vita_ui_format(pbuf, (int) sizeof pbuf, ptmpl);
        ui_text(A_RIGHT, SCR_R, 78, 0.34f, C_WHITE, "%s", pbuf);
    }
    for (i = map_top; i < nacts && i < map_top + MAP_VIS_ROWS; i++) {
        char act[24];
        float y = 100.0f + (float) (i - map_top) * 34.0f;
        bool sel = i == map_sel && preset_sel < 0;
        int raw_ph = mapGet(map_acts[i].action);
        int ph = physUsableOnDevice(raw_ph, pstv) ? raw_ph : -1;
        if (sel) {
            GXColor top = RGBA(0xFF, 0xE8, 0x70, 0xFF), bot = RGBA(0xFF, 0xB4, 0x20, 0xFF);
            ui_panel(SCR_L - 2, y - 2, 296, 32, 8, 0, RGBA(0xFF, 0xFF, 0xFF, 0xFF), RGBA(0xFF, 0xFF, 0xFF, 0xFF));
            ui_rectg(SCR_L + 2, y + 1, 288, 26, top, bot);
        } else {
            ui_panel(SCR_L, y, 292, 28, 6, 1, RGBA(0x08, 0x10, 0x38, 0xB8), RGBA(0x40, 0x58, 0xA0, 0xC0));
        }
        /* the action's name first, its Melee letter after it: "ATTACK (A)" */
        ui_text(A_LEFT, SCR_L + 12, midY(y + 14, 0.42f), 0.42f, sel ? (GXColor) C_DARK : (GXColor) C_GOLD, "%s", mapActName(i, act, sizeof act));
        mnTouch_Row(SCR_L, y - 3, 292, 34, sel, PAD_BUTTON_A);
        if (sel && listen_t > 0) ui_text(A_RIGHT, 318, midY(y + 14, 0.42f), 0.42f, C_DARK, "PRESS A BUTTON");
        else ui_text(A_RIGHT, 318, midY(y + 14, 0.42f), 0.42f, sel ? (GXColor) C_DARK : (GXColor) C_WHITE, "%s", ph >= 0 ? mapPhysName(ph) : "NOT SET");
    }
    if (map_top > 0) ui_arrow(186, 92, 0, -4, C_GOLD);
    if (map_top + MAP_VIS_ROWS < nacts) ui_arrow(186, 408, 0, 4, C_GOLD);
    vitaPicture(ext_pic ? 0 : 8, preset_sel >= 0 ? -1 : sel_phys);
    {
        char def_desc[96], name[24];
        const char* desc = map_msg ? map_msg : def_desc;
        int act_id = map_acts[map_sel].action;
        const char* tmpl = act_id < 8   ? "Press {A}, then the new button. A taken button swaps."
                         : act_id == 8  ? (ext_pic ? "One-button light shield. A soft L2/R2 pull does it too."
                                                   : "Optional. Needs a free button: rear touch zones are free.")
                         : act_id == 9  ? "Optional one-button Short Hop macro."
                         : act_id == 10 ? "Optional one-button Full Hop macro."
                                        : "Hold with L or R to turn hard shield into Light Shield.";
        const char* prompts;
        melee_vita_ui_format(def_desc, (int) sizeof def_desc, tmpl);
        if (preset_sel >= 0) {
            ui_text(A_CENTER, 474, midY(394, 0.38f), 0.38f, C_GOLD, "PRESET %d/%d: %s", preset_sel + 1, npre, hdset_map_preset_name(preset_sel));
            desc = hdset_map_preset_desc(preset_sel);
            prompts = "{DPAD} CHOOSE   {A} APPLY   {B} BACK";
        } else if (listen_t > 0) {
            snprintf(def_desc, sizeof def_desc, "Press the new button for %s.", mapActName(map_sel, name, sizeof name));
            desc = def_desc;
            prompts = (act_id == 7 && map_port == 0) ? "WAIT TO CANCEL" : "{START}: CANCEL";
        } else {
            /* optional actions (8+) and twin Jump (X/Y) or Shield (L/R) when the twin is still bound may be cleared */
            prompts = mapCanUnbind(act_id) && raw_sel_phys >= 0 ? "{DPAD} SELECT   {A} SET   {X} CLEAR   {Y} PRESETS   {B} BACK"
                                                                : "{DPAD} SELECT   {A} SET   {Y} PRESETS/RESET   {B} BACK";
        }
        chromeFooter(desc, NULL, prompts);
    }
    /* input */
    if (listen_guard > 0) { listen_guard--; in = 0; }
    if (listen_t > 0) {
        /* The pressed button comes first: B's own button (Circle by default) binds like any other; START (unless START is what is being
         * bound; whichever button holds START) and the 8 s timeout cancel.  Back (or P1 Back/START when listening on P2-P4) cancels cleanly. */
        int listen_port = multi_port ? map_port : port;
        int pr = mapListen(listen_port);
        int cancel_phys = (melee_vita_pad_menu_layout_active != NULL && melee_vita_pad_menu_layout_active())
                              ? 7 /* MELEE_VITA_BUTTON_START */
                              : mapGetLive(7);
        listen_t--;
        if (pr >= 0 && pr == cancel_phys && map_acts[map_sel].action != 7) { listen_t = 0; listen_guard = 4; map_msg = "Nothing changed."; sfxBack(); return; }
        if (pr >= 0) {
            if (mapBind(map_sel, pr)) {
                if (in_match) pause_map_dirty = true;
                sfxForward();
            } else {
                lbAudioAx_80024030(3);
            }
            listen_t = 0;
            listen_guard = 4;
            return;
        }
        if ((in & MenuInput_Back) || ((in & MenuInput_StartButton) && (map_acts[map_sel].action != 7 || listen_port != 0))) {
            listen_t = 0;
            listen_guard = 4;
            map_msg = "Nothing changed.";
            sfxBack();
            return;
        }
        if (listen_t == 0) map_msg = "No button pressed. Nothing changed.";
        return;
    }
    if (preset_sel >= 0) {
        if (in & MenuInput_Back) { preset_sel = -1; map_msg = NULL; sfxBack(); }
        else if (in & (MenuInput_Left | MenuInput_Up)) { preset_sel = (preset_sel + npre - 1) % npre; sfxMove(); }
        else if (in & (MenuInput_Right | MenuInput_Down | MenuInput_YButton)) { preset_sel = (preset_sel + 1) % npre; sfxMove(); }
        else if (in & MenuInput_Confirm) {
            if (mapPresetApplyLive(preset_sel)) {
                map_msg = "Layout applied.";
                if (in_match) pause_map_dirty = true;
                sfxForward();
            } else {
                map_msg = "That layout could not be applied here.";
                lbAudioAx_80024030(3);
            }
            preset_sel = -1;
            listen_guard = 4;
        }
        return;
    }
    if (in & MenuInput_Back) { screen = SCR_PAGE; map_msg = NULL; sfxBack(); }
    else if (multi_port && (in & MenuInput_LTrigger)) { map_port = (map_port + 3) % 4; map_msg = NULL; sfxMove(); }
    else if (multi_port && (in & MenuInput_RTrigger)) { map_port = (map_port + 1) % 4; map_msg = NULL; sfxMove(); }
    else if (in & MenuInput_Up) { map_sel = (map_sel + nacts - 1) % nacts; map_msg = NULL; sfxMove(); }
    else if (in & MenuInput_Down) { map_sel = (map_sel + 1) % nacts; map_msg = NULL; sfxMove(); }
    else if (in & MenuInput_Confirm) { listen_t = 60 * 8; (void) mapListen(multi_port ? map_port : port); map_msg = NULL; sfxForward(); }
    else if (in & MenuInput_XButton) {
        if (mapCanUnbind(map_acts[map_sel].action) && raw_sel_phys >= 0) {
            char name[24];
            mapUnbindLive(map_acts[map_sel].action);
            snprintf(map_note, sizeof map_note, "%s is not set.", mapActName(map_sel, name, sizeof name));
            map_msg = map_note;
            if (in_match) pause_map_dirty = true;
            sfxForward();
        } else {
            map_msg = "Required action (keep at least one Jump and one Shield).";
            lbAudioAx_80024030(3);
        }
    } else if (in & MenuInput_YButton) {
        /* presets (Default is the old Reset): start at the one after the live layout's */
        int const cur_pre = mapPresetCurrentLive();
        if (npre > 0) {
            preset_sel = cur_pre >= 0 ? (cur_pre + 1) % npre : 0;
            map_msg = NULL;
            sfxForward();
        }
    }
    (void) map_flash;
}

static void triggerRestartAction(void)
{
    if (!restart_arm) {
        restart_arm = true;
        restart_msg = NULL;
        sfxMove();
        return;
    }
    restart_arm = false;
    sfxForward();
    if (!pc_hdset_restart_app()) {
        restart_msg = "SETTINGS SAVED - RESTART APP TO APPLY";
    }
}

static void pageFrame(u32 in, int port)
{
    const Page* pg = &pages[page_sel];
    int i, ri;
    float pulse = 0.5f + 0.5f * sinf((float) ui_frame * 0.14f);
    const Row* cr;
    bool show_viz;
    float row_w, arrow_cx;

    listRows(pg);
    if (row_sel < row_top) row_top = row_sel;
    if (row_sel >= row_top + VIS_ROWS) row_top = row_sel - VIS_ROWS + 1;
    cr = &pg->rows[vis[row_sel]];
    show_viz = (page_sel == 3) && rowShowsVisualizer(cr->id);
    row_w = show_viz ? VIZ_LIST_W : SCR_W;
    arrow_cx = SCR_L + row_w * 0.5f;

    backdrop();
    chromeHeader("OPTIONS");
    tabs();
    for (i = row_top; i < nvis && i < row_top + VIS_ROWS; i++) {
        const Row* r = &pg->rows[vis[i]];
        float y = ROW_Y0 + (float) (i - row_top) * ROW_DY;
        bool sel = i == row_sel;
        bool avail = rowAvailable(r) && !rowDisabled(r);
        float lsc = show_viz ? 0.42f : 0.52f;
        float lx = SCR_L + (show_viz ? 12.0f : 20.0f);
        if (sel) {
            GXColor top = RGBA(0xFF, (u8) (0xE8 - 10 * pulse), (u8) (0x70 - 30 * pulse), 0xFF);
            GXColor bot = RGBA(0xFF, (u8) (0xB4 + 14 * pulse), 0x20, 0xFF);
            ui_panel(SCR_L - 2, y - 2, row_w + 4, 40, 8, 0, RGBA(0xFF, 0xFF, 0xFF, 0xFF), RGBA(0xFF, 0xFF, 0xFF, 0xFF));
            ui_rectg(SCR_L + 2, y + 1, row_w - 4, 34, top, bot);
        } else if (r->kind == RK_RESTART) {
            ui_panel(SCR_L, y, row_w, 36, 6, 1.5f, RGBA(0x30, 0x18, 0x06, 0xD8), C_ORANGE);
        } else {
            ui_panel(SCR_L, y, row_w, 36, 6, 1, RGBA(0x08, 0x10, 0x38, 0xB8), RGBA(0x40, 0x58, 0xA0, 0xC0));
        }
        if (r->kind == RK_RESTORE) {
            const char* rlbl = (sel && restore_arm) ? "PRESS CONFIRM AGAIN TO RESET" : r->label;
            ui_text(A_CENTER, arrow_cx, midY(y + 18, lsc), lsc, sel ? (GXColor) C_DARK : (GXColor) C_GREY, "%s", rlbl);
        } else if (r->kind == RK_RESTART) {
            const char* rlbl = (sel && restart_arm) ? "PRESS CONFIRM AGAIN TO RESTART" : r->label;
            ui_text(A_CENTER, arrow_cx, midY(y + 18, lsc), lsc, sel ? (GXColor) C_DARK : (GXColor) C_ORANGE, "%s", rlbl);
        } else {
            ui_text(A_LEFT, lx, midY(y + 18, lsc), lsc, !avail ? (sel ? (GXColor) C_DIMSEL : (GXColor) C_DIM) : sel ? (GXColor) C_DARK : (GXColor) C_GOLD, "%s", r->label);
        }
        drawValue(r, y, sel, row_w, show_viz);
        /* the name selects, the value changes: a slider by its left and right half, a choice back on its left and on (around) on its right */
        mnTouch_Row(SCR_L, y - 3, row_w, ROW_DY, sel, (r->kind == RK_ACTION || r->kind == RK_RESTORE || r->kind == RK_RESTART) ? PAD_BUTTON_A : 0);
        if (avail && r->kind == RK_TOGGLE) {
            float tx0 = SCR_L + row_w * 0.64f;
            mnTouch_RowPart(tx0, SCR_L + row_w - tx0, PAD_BUTTON_A);
        } else if (avail && (r->kind == RK_SCALE || r->kind == RK_CHOICE)) {
            float tx0 = SCR_L + row_w * 0.58f;
            float tw = (SCR_L + row_w - tx0) * 0.5f;
            mnTouch_RowPart(tx0, tw, PAD_BUTTON_LEFT);
            mnTouch_RowPart(tx0 + tw, tw, r->kind == RK_SCALE ? PAD_BUTTON_RIGHT : PAD_BUTTON_A);
        }
    }
    if (row_top > 0) ui_arrow(arrow_cx, 114, 0, -4, C_GOLD);              /* more above */
    if (row_top + VIS_ROWS < nvis) ui_arrow(arrow_cx, 388, 0, 4, C_GOLD); /* more below (above note at y=398) */
    if (show_viz) drawStickTriggerVisualizer(cr, port);
    {
        const char* desc;
        const char* note;
        const char* prompts;
        char desc_buf[96];
        char note_buf[96];
        bool needs_rst = hdset_needs_restart();
        if (rowLocked(cr)) desc = matchOnly(cr->id) ? "Change this from the Options menu, not during a match."
                                : cr->id == HDS_CAMERA_ZOOM ? "Always 100% in online matches."
                                : (cr->id == HDS_TAP_JUMP || cr->id == HDS_RSTICK_MODE) ? "Forced to Melee standard during online matches."
                                : cr->id == HDS_ONLINE_DELAY ? "Locked during an active online match."
                                                             : "Set by the room for this online match.";
        else if (lowLatencyForcedOff(cr->id)) desc = "Performance Mode is Low Latency: this stays off.";
        else if (edgeBlockedByMsaa(cr->id)) desc = "Hardware MSAA is active (0 ms display). Set Anti-Aliasing to Off to use Edge Smoothing.";
        else if (stickFullDisabled(cr->id)) desc = "Set Stick Range to MELEE to use this.";
        else if (triggerClickDisabled(cr->id))
            desc = hdset_get(HDS_TRIGGER_MODE) == 1 ? "Trigger Mode is Digital Only: any pull hard-presses."
                                                    : "Trigger Mode is Analog Only: hard-press click is off.";
        else if (lightShieldUnbound(cr->id))
            desc = (hdset_is_pstv() || hdset_ext_pad_active()) ? "Set a Light Shield button first. A soft L2/R2 pull works too."
                                                               : "Set a Light Shield button in Button Layout first.";
        else if (cr->kind == RK_RESTORE && restore_arm) {
            if (page_sel == 3 && hdset_map_per_port_supported()) {
                int const mp = (map_port >= 0 && map_port < 4) ? map_port : 0;
                snprintf(desc_buf, sizeof desc_buf, "Press confirm again to reset controls and P%d button layout.", mp + 1);
                desc = desc_buf;
            } else {
                desc = page_sel == 3 ? "Press confirm again to reset all controls and button layout."
                     : page_sel == 2 ? "Press confirm again to reset this page. Unlock All is kept."
                                     : "Press confirm again to reset all settings on this page.";
            }
        } else if (restart_arm)
            desc = "Saves all changes and relaunches Melee HD now.";
        else desc = rowDesc(cr);

        if (restart_msg != NULL) {
            note = restart_msg;
        } else if (restart_arm) {
            melee_vita_ui_format(note_buf, (int) sizeof note_buf, "PRESS {START} AGAIN TO APPLY & RESTART   ({B} CANCEL)");
            note = note_buf;
        } else if (needs_rst) {
            melee_vita_ui_format(note_buf, (int) sizeof note_buf, "RESTART NEEDED - PRESS {START} TO APPLY & RESTART");
            note = note_buf;
        } else if (cr->restart || (cr->id == HDS_EDGE && !hdset_edge_live_ready() && !lowLatencyForcedOff(cr->id) && !edgeBlockedByMsaa(cr->id))) {
            note = "TAKES EFFECT AT THE NEXT START";
        } else if (pages[page_sel].rows == rows_audio) {
            note = "MUSIC AND EFFECTS BALANCE: OPTIONS > SOUND"; /* the game's own slider: no second one here */
        } else {
            note = NULL;
        }

        if (restart_arm) prompts = "{START} RESTART NOW   {B} CANCEL";
        else if (cr->kind == RK_RESTART) prompts = "{A} APPLY & RESTART   {B} BACK";
        else if (cr->kind == RK_ACTION) prompts = needs_rst ? "{A} OPEN   {START} RESTART   {B} BACK" : "{DPAD} SELECT   {A} OPEN   {B} BACK";
        else if (cr->kind == RK_RESTORE) prompts = restore_arm ? "{A} CONFIRM RESET   {B} BACK" : "{DPAD} SELECT   {A} RESET   {B} BACK";
        else if (!rowAvailable(cr) || rowDisabled(cr)) prompts = needs_rst ? "{DPAD} SELECT   {START} RESTART   {B} BACK" : "{DPAD} SELECT   {B} BACK";
        else if (cr->kind == RK_SCALE) prompts = needs_rst ? "{DPAD} ADJUST   {START} RESTART   {B} BACK" : "{DPAD} SELECT/ADJUST   {B} BACK";
        else prompts = needs_rst ? "{DPAD} ADJUST   {START} RESTART   {B} BACK" : "{DPAD} SELECT/ADJUST   {A} CHANGE   {B} BACK";

        chromeFooter(desc, note, prompts);
    }
    (void) ri;

    if (hdset_needs_restart() && (in & MenuInput_StartButton)) {
        restore_arm = false;
        triggerRestartAction();
        return;
    }

    if (in & MenuInput_LTrigger) { page_sel = (page_sel + PAGE_COUNT - 1) % PAGE_COUNT; row_sel = 0; row_top = 0; restore_arm = false; restart_arm = false; restart_msg = NULL; sfxMove(); }
    else if (in & MenuInput_RTrigger) { page_sel = (page_sel + 1) % PAGE_COUNT; row_sel = 0; row_top = 0; restore_arm = false; restart_arm = false; restart_msg = NULL; sfxMove(); }
    else if (in & MenuInput_Up) { row_sel = (row_sel + nvis - 1) % nvis; restore_arm = false; restart_arm = false; restart_msg = NULL; sfxMove(); }
    else if (in & MenuInput_Down) { row_sel = (row_sel + 1) % nvis; restore_arm = false; restart_arm = false; restart_msg = NULL; sfxMove(); }
    else if (in & MenuInput_Left) { restore_arm = false; restart_arm = false; restart_msg = NULL; if (rowStep(cr, -1, false)) sfxMove(); }
    else if (in & MenuInput_Right) { restore_arm = false; restart_arm = false; restart_msg = NULL; if (rowStep(cr, 1, false)) sfxMove(); }
    else if (in & MenuInput_Confirm) {
        if (cr->kind == RK_RESTART) {
            restore_arm = false;
            triggerRestartAction();
        } else if (cr->kind == RK_RESTORE) {
            restart_arm = false;
            restart_msg = NULL;
            if (!restore_arm) {
                restore_arm = true;
                sfxMove();
            } else {
                int k;
                restore_arm = false;
                for (k = 0; k < pg->count; k++) {
                    const Row* r = &pg->rows[k];
                    if (r->id >= 0 && !restoreSkips(r->id) && hdset_available((HdSetId) r->id) && !idLocked(r->id))
                        hdset_restore((HdSetId) r->id);
                }
                if (page_sel == 3) {
                    if (hdset_map_per_port_supported()) hdset_map_reset_port(map_port);
                    else hdset_map_reset();
                    if (in_match) pause_map_dirty = true;
                }
                sfxForward();
            }
        } else if (cr->kind == RK_ACTION) {
            restore_arm = false; restart_arm = false; restart_msg = NULL;
            screen = SCR_LAYOUT; map_sel = 0; map_top = 0; listen_t = 0; listen_guard = 0; preset_sel = -1; map_msg = NULL;
            /* the port that opened it edits (PS TV: switchable P1..P4 with L1/R1) */
            map_port = port >= 0 && port < 4 ? port : (int) mn_802295AC();
            sfxForward();
        } else if (rowAvailable(cr) && !rowDisabled(cr) && cr->kind != RK_SCALE) { restore_arm = false; restart_arm = false; restart_msg = NULL; rowStep(cr, 1, true); sfxForward(); }
        else lbAudioAx_80024030(3);
    }
}


/* ---- frame-time display ----------------------------------------------------
 * Called by HSD_VICopyEFB2XFBPtr just before a picture's display copy (video.c, TARGET_PC): draws "FPS nn  mm.m" in the top left corner with plain
 * seven-segment quads (no font, so it works in every scene, including the ones that have no text canvas).  Off unless the option is on. */
static u64 ft_last;
static float ft_ms = 16.7f;

static void ftSetup(void)
{
    Mtx44 pm;
    Mtx mv;
    MTXOrtho(pm, 0.0f, -480.0f, 0.0f, 640.0f, 0.0f, 1.0f);
    GXSetProjection(pm, GX_ORTHOGRAPHIC);
    GXSetViewport(0.0f, 0.0f, 640.0f, 480.0f, 0.0f, 1.0f);
    GXSetScissor(0, 0, 640, 480);
    MTXIdentity(mv);
    HSD_ClearVtxDesc();
    GXSetCurrentMtx(0);
    GXLoadPosMtxImm(mv, 0);
    HSD_SetupRenderMode(0x68000002);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_TEX_S, GX_RGBA6, 0);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_TEX_ST, GX_RGBA8, 0);
    GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
    GXSetVtxDesc(GX_VA_CLR0, GX_DIRECT);
    HSD_StateSetCullMode(0);
}

static void ftRect(float x, float y, float w, float h, GXColor c)
{
    GXBegin(0x80, 0, 4);
    NV(x, y, c); NV(x + w, y, c); NV(x + w, y + h, c); NV(x, y + h, c);
    GXEnd();
}

/* segments a b c d e f g = bits 0..6 */
static float ftGlyph(char ch, float x, float y, GXColor c)
{
    static const u8 seg[] = { 0x3F, 0x06, 0x5B, 0x4F, 0x66, 0x6D, 0x7D, 0x07, 0x7F, 0x6F };
    u8 m = 0;
    const float w = 9.0f, h = 8.0f, t = 2.5f;
    if (ch >= '0' && ch <= '9') m = seg[ch - '0'];
    else if (ch == 'F') m = 0x71;
    else if (ch == 'P') m = 0x73;
    else if (ch == 'S') m = 0x6D;
    else if (ch == '.') { ftRect(x + 1, y + 2 * h - t, t, t, c); return 5; }
    else return 8;
    if (m & 0x01) ftRect(x, y, w, t, c);
    if (m & 0x02) ftRect(x + w - t, y, t, h, c);
    if (m & 0x04) ftRect(x + w - t, y + h, t, h, c);
    if (m & 0x08) ftRect(x, y + 2 * h - t, w, t, c);
    if (m & 0x10) ftRect(x, y + h, t, h, c);
    if (m & 0x20) ftRect(x, y, t, h, c);
    if (m & 0x40) ftRect(x, y + h - t * 0.5f, w, t, c);
    return w + 4;
}

void mnHdSet_FrameTimeOverlay(void)
{
    char line[24];
    int fps, i;
    float x = 14.0f;
    GXColor col;
    u64 now;
    if (!hdset_frametime_on()) { ft_last = 0; return; }
    now = OSGetTime();
    if (ft_last != 0 && now > ft_last) {
        float ms = (float) (now - ft_last) * 1000.0f / (float) OS_TIMER_CLOCK;
        if (ms > 0.5f && ms < 1000.0f) ft_ms += (ms - ft_ms) * 0.1f;
    }
    ft_last = now;
    fps = (int) (1000.0f / ft_ms + 0.5f);
    snprintf(line, sizeof line, "FPS %d  %d.%d", fps, (int) ft_ms, (int) (ft_ms * 10.0f) % 10);
    col = fps >= 58 ? (GXColor) RGBA(0x70, 0xFF, 0x90, 0xFF) : fps >= 45 ? (GXColor) RGBA(0xFF, 0xE0, 0x50, 0xFF) : (GXColor) RGBA(0xFF, 0x70, 0x60, 0xFF);
    ftSetup();
    ftRect(6, 6, (float) strlen(line) * 13.0f + 14.0f, 28, RGBA(0, 0, 0, 0xB0));
    for (i = 0; line[i]; i++) x += ftGlyph(line[i], x, 12.0f, col);
}

/* ---- the title-art backdrop (titleart's generated picture, blurred into a grid of vertex colours; none until the first capture) ---------------- */
extern const unsigned char* melee_title_art_backdrop(int* width, int* height) __attribute__((weak));
extern unsigned melee_title_art_backdrop_dim(unsigned screen_row) __attribute__((weak));

static void buildBackdrop(void)
{
    int w = 0, h = 0, gx, gy;
    const unsigned char* px;
    grid_ok = false;
    if (!melee_title_art_backdrop) return;
    px = melee_title_art_backdrop(&w, &h);
    if (!px || w < GRID_W || h < GRID_H) return;
    for (gy = 0; gy <= GRID_H; gy++) {
        for (gx = 0; gx <= GRID_W; gx++) {
            int x0 = gx * (w - 1) / GRID_W, y0 = gy * (h - 1) / GRID_H, dx, dy, n = 0;
            unsigned r = 0, g = 0, b = 0, dim = melee_title_art_backdrop_dim ? melee_title_art_backdrop_dim((unsigned) (gy * 543 / GRID_H)) : 96;
            for (dy = -2; dy <= 2; dy++)
                for (dx = -2; dx <= 2; dx++) {
                    int sx = x0 + dx * (w / (GRID_W * 4)), sy = y0 + dy * (h / (GRID_H * 4));
                    const unsigned char* q;
                    if (sx < 0) sx = 0; if (sx >= w) sx = w - 1; if (sy < 0) sy = 0; if (sy >= h) sy = h - 1;
                    q = px + ((size_t) sy * (size_t) w + (size_t) sx) * 4;
                    r += q[0]; g += q[1]; b += q[2]; n++;
                }
            grid[gy][gx] = (GXColor) { (u8) (r / n * dim / 256), (u8) (g / n * dim / 256), (u8) (b / n * dim / 256), 0xFF };
        }
    }
    grid_ok = true;
}

/* ---- scene plumbing ------------------------------------------------------ */
static u32 ctx_gen; /* the SIS list generation this page's canvas was made in. Not the list's head pointer: the next scene's list usually starts at the same address, and
                     * the old id then named a canvas the new list does not have (a crash at the first pause of the second match) */
static bool ctx_made;
static int ctx_id;

static void uiInit(void)
{
    int a;
    if (!ctx_made || ctx_gen != HSD_SisLib_GetGen() || HSD_SisLib_804D797C == NULL) {
        /* Ortho 640x480 canvas drawn after the menu camera (render prio 0x13), as gmtitle.c's build stamp and the online lobby. */
        ctx_id = HSD_SisLib_803A611C(0, NULL, 9, 0xD, 0, 0xE, 0, 0x13);
        ctx_gen = HSD_SisLib_GetGen();
        ctx_made = true;
    }
    draw_gobj = GObj_Create(9, 0xD, 0);
    GObj_SetupGXLink(draw_gobj, (GObj_RenderFunc) drawPrims, 0xE, 0);
    for (a = 0; a < A_COUNT; a++) {
        tx[a] = HSD_SisLib_803A6754(0, ctx_id);
        tx[a]->default_kerning = 1;
        tx[a]->default_alignment = (u8) a;
        high[a] = 0;
        cur[a] = 0;
        slotInit(a);
    }
    nprim = 0;
    ui_frame = 0;
}

static void uiFree(void)
{
    int a;
    for (a = 0; a < A_COUNT; a++) {
        if (tx[a] != NULL) { HSD_SisLib_803A5CC4(tx[a]); tx[a] = NULL; }
    }
    if (draw_gobj != NULL) { HSD_GObjFree(draw_gobj); draw_gobj = NULL; }
}

/// @brief HD Settings think (the page's input and drawing, one frame)
static void mnHdSet_Think(HSD_GObj* gp)
{
    u32 in;
    if (screen == SCR_LAYOUT && listen_t > 0 && (hdset_is_pstv() || hdset_map_per_port_supported()) &&
        map_port >= 0 && map_port < 4)
    {
        in = mn_80229624((u32) map_port);
        if (map_port != 0) {
            /* Always allow P1 Back/START to cancel when listening on an unconnected P2-P4 port. */
            in |= mn_80229624(0) & (MenuInput_Back | MenuInput_StartButton);
        }
    } else {
        in = mn_80229624(4);
    }
    mn_804A04F0.buttons = in;
    if (!page_open) return;
    if (screen == SCR_PAGE && (in & MenuInput_Back)) {
        if (restart_arm) {
            restart_arm = false;
            restart_msg = NULL;
            sfxBack();
            in &= ~MenuInput_Back;
        } else {
            sfxBack();
            page_open = false;
            restore_arm = false;
            restart_arm = false;
            restart_msg = NULL;
            hdset_end();
            uiFree();
            mn_804A04F0.entering_menu = 0;
            mn_80229894(MENU_KIND_SETTINGS, SEL_SETTINGS_3, 3);
            return;
        }
    }
    hdset_tick();
    ui_frame++;
    uiBegin();
    if (screen == SCR_LAYOUT) layoutFrame(in, map_port);
    else pageFrame(in, 4);
    uiEnd();
    (void) gp;
}

void mnHdSet_Enter(void)
{
    HSD_GObjProc* proc;
    in_match = false;
    mn_804D6BC8.cooldown = 5;
    mn_804A04F0.prev_menu = mn_804A04F0.cur_menu;
    mn_804A04F0.cur_menu = MENU_KIND_22;
    mn_804A04F0.hovered_selection = 0;
    hdset_begin();
    page_sel = 0;
    row_sel = 0;
    row_top = 0;
    restore_arm = false;
    restart_arm = false;
    restart_msg = NULL;
    pause_map_dirty = false;
    preset_sel = -1;
    listen_t = 0;
    map_port = 0;
    screen = SCR_PAGE;
    buildBackdrop();
    uiInit();
    page_open = true;
    proc = HSD_GObj_SetupProc(GObj_Create(0, 1, 0x80), mnHdSet_Think, 0);
    proc->flags_3 = HSD_GObj_804D783C;
}

/* ---- the pause-screen entry ------------------------------------------------
 * While a match is paused offline, SELECT (the physical button, whatever it is mapped to) opens this same page over the pause screen.  Driven from
 * gm_DoUnpauseChecksAndRoutine (gmvs.c) once per paused frame, so nothing here runs inside the sim: no gobj proc, no sim state is read or written.
 * The pause screen's own input stays untouched, and leaving returns to it exactly as it was.  The canvas and draw object live for the whole pause
 * (they hold the small hint while the page is closed) and are dropped when the match resumes or ends. */
static bool ps_live;       /* canvas + draw object exist for this pause */
static u32 ps_gen; /* the SIS list generation the pause canvas belongs to */
static bool s_pause_select_latched; /* SELECT consumed by PauseBlocksZ() before PauseTick() on the same frame */
static bool s_pause_just_closed;    /* 1-frame guard so Training menu does not read the closing frame */

/* Active GameCube action currently bound to physical SELECT during this pause screen.
 * Training pause enables s_menu_mapping on handheld (gm_1884.c -> melee_vita_pad_menu_overlay(1)),
 * where physical SELECT is mapped to Z (action 6) rather than the player's match layout (e.g. L in Brawler). */
static int pauseActiveSelectAction(void)
{
    if (melee_vita_pad_menu_layout_active != NULL && melee_vita_pad_menu_layout_active())
        return 6; /* s_menu_mapping (handheld fixed menu buttons): SELECT -> MELEE_VITA_ACTION_Z */
    if (melee_vita_pad_get_mapping != NULL)
        return melee_vita_pad_get_mapping(6); /* MELEE_VITA_BUTTON_SELECT */
    if (hdset_map_get(4) == 6) return 4;
    if (hdset_map_get(5) == 6) return 5;
    if (hdset_map_get(6) == 6) return 6;
    return -1;
}

/* True when Z-Retry is active (Events / Home-Run / Multi-Man) and physical SELECT is bound to Z:
 * SELECT alone triggers Z-Retry, while L+R+SELECT opens HD Settings. */
static bool pauseRetryClaimsSelect(void)
{
    const VsSceneController* vs = gmVs_GetSceneController();
    if (vs == NULL || !vs->start.x3_2) return false;
    return pauseActiveSelectAction() == 6; /* MELEE_VITA_ACTION_Z */
}

/* SELECT holds a shield (the Default layout's GameCube L; Competitive's R).  Then a SELECT tap opens HD Settings when it is let go, and a
 * SELECT held with the rest of the quit combo (L + R + A + START) opens nothing: hold SELECT + R + Square, then START, as on a GameCube. */
static bool pauseSelectIsShield(void)
{
    const int a = pauseActiveSelectAction();
    return a == 4 || a == 5; /* MELEE_VITA_ACTION_L / _R */
}

/* The pauser holds another button of the quit combo (the other shield, A or START), in the GameCube buttons of the layout. */
static bool pauseQuitRestHeld(int port)
{
    const bool select_is_l = pauseActiveSelectAction() == 4;
    const u64 other = select_is_l ? PAD_TRIGGER_R : PAD_TRIGGER_L;
    if (port < 0 || port >= 4) return false;
    return (gm_GetButtonsPressed((u8) port) & (other | PAD_BUTTON_A | PAD_BUTTON_START)) != 0;
}

static int s_sel_tap; /* SELECT-as-shield: 0 idle, 1 pressed alone so far (opens on release), 2 used for the quit combo (opens nothing) */

static void pauseOverlay(bool on)
{
    if (hdset_pause_menu_overlay != NULL) hdset_pause_menu_overlay(on);
}

static bool pauseChordHeld(int port)
{
    const u64 lr = PAD_TRIGGER_L | PAD_TRIGGER_R;
    if (port < 0 || port >= 4) return false;
    if ((gm_GetButtonsPressed((u8) port) & lr) == lr) return true;
    /* Also accept physical shoulder chord (L/L1 or L2 + R/R1 or R2) so L+R+SELECT works even if one shield is unbound or Analog Only. */
    if (melee_vita_pad_raw_buttons_held_port != NULL && melee_vita_pad_button_mask != NULL) {
        u32 const held = melee_vita_pad_raw_buttons_held_port(port);
        u32 const l1 = melee_vita_pad_button_mask(4); /* L / L1 */
        u32 const r1 = melee_vita_pad_button_mask(5); /* R / R1 */
        u32 const l2 = melee_vita_pad_button_mask(8); /* L2 */
        u32 const r2 = melee_vita_pad_button_mask(9); /* R2 */
        bool const l_down = (l1 != 0 && (held & l1) != 0) || (l2 != 0 && (held & l2) != 0);
        bool const r_down = (r1 != 0 && (held & r1) != 0) || (r2 != 0 && (held & r2) != 0);
        if (l_down && r_down) return true;
    }
    return false;
}

static void repatchPausePlates(void)
{
    HSD_GObj* g;
    if (HSD_GObjPLinkHead == NULL) return;
    for (g = HSD_GObjPLinkHead[2]; g != NULL; g = g->next) {
        HSD_GObjProc* pr;
        if (g->classifier != 0xEU || g->obj_kind != HSD_GObj_JObjKind || g->hsd_obj == NULL) continue;
        for (pr = g->proc; pr != NULL; pr = pr->child) {
            if (pr->on_invoke == fn_801A0E34) {
                melee_vita_tex_patch_pause((HSD_JObj*) g->hsd_obj);
                GXInvalidateTexAll();
                if (melee_hd_renderer_textures_dirty != NULL) melee_hd_renderer_textures_dirty();
                return;
            }
        }
    }
}

static void psStart(int port)
{
    uiInit();
    ps_live = true;
    ps_gen = HSD_SisLib_GetGen();
    /* Discard any SELECT edge latched before pause UI became active (A4). */
    drainPauseSelect(port);
    s_pause_select_latched = false;
    s_sel_tap = 0;
}

void mnHdSet_PauseEnd(void)
{
    if (ps_live) {
        if (ps_gen == HSD_SisLib_GetGen()) uiFree(); /* same scene's canvas list: still ours to free */
        else { draw_gobj = NULL; tx[0] = tx[1] = tx[2] = NULL; }
        ps_live = false;
    }
    if (page_open && in_match) { page_open = false; hdset_end(); pauseOverlay(false); }
    in_match = false;
    s_sel_tap = 0;
    if (hdset_pause_keys_reset != NULL) hdset_pause_keys_reset(); /* also each frame of the pause-in lockout (gmvs.c) */
    restore_arm = false;
    restart_arm = false;
    restart_msg = NULL;
    pause_map_dirty = false;
    s_pause_select_latched = false;
    s_pause_just_closed = false;
    drainPauseSelect(-1);
}

bool mnHdSet_PauseOpen(void)
{
    return (page_open && in_match) || s_pause_just_closed;
}

bool mnHdSet_PauseBlocksZ(int port)
{
    if (page_open && in_match) return true;
    if (!ps_live) return false;
    if (pauseSelectIsShield()) return false; /* Z is not on SELECT: nothing for SELECT to take from Z-Retry */
    if (!hdset_online()) {
        if (pauseRetryClaimsSelect() && !pauseChordHeld(port)) return false;
        if (s_pause_select_latched) return true;
        if (hdset_pause_select_peek != NULL) {
            if (hdset_pause_select_peek(port)) return true;
        } else if (pauseSelectTriggered(port)) {
            s_pause_select_latched = true;
            return true;
        }
    }
    return false;
}

/* gmvs.c, once per paused frame after the lockout: the handheld's physical L + R + START (quit, whatever the layout). */
bool mnHdSet_PauseQuitChord(int port)
{
    if (hdset_online() || hdset_pause_quit == NULL) return false;
    if (page_open && in_match) { /* START pressed on the page is not a fresh press once it closes */
        if (hdset_pause_keys_reset != NULL) hdset_pause_keys_reset();
        return false;
    }
    return hdset_pause_quit(port);
}

/* gmvs.c, the retry check of a paused 1P match: whether Z (retry) takes effect now. */
bool mnHdSet_PauseRetry(int port, bool z_pressed)
{
    if (z_pressed && mnHdSet_PauseBlocksZ(port)) z_pressed = false; /* SELECT opens HD Settings, it must not also retry */
    if (page_open && in_match) {
        if (hdset_pause_keys_reset != NULL) hdset_pause_keys_reset();
        return false;
    }
    return hdset_pause_retry != NULL ? hdset_pause_retry(port, z_pressed) : z_pressed;
}

/* Returns true when the overlay took this paused frame (so the pause screen's own unpause check must not run). */
bool mnHdSet_PauseTick(int port)
{
    u32 in;
    bool select_trig;
    bool just_started = false;
    s_pause_just_closed = false;
    if (hdset_online()) { s_pause_select_latched = false; return false; }
    if (ps_live && ps_gen != HSD_SisLib_GetGen()) { draw_gobj = NULL; tx[0] = tx[1] = tx[2] = NULL; ps_live = false; }
    if (!ps_live) { psStart(port); just_started = true; }
    if (!(page_open && in_match)) {
        bool retry_claims = pauseRetryClaimsSelect();
        bool open_now;
        if (just_started) {
            select_trig = false;
            s_pause_select_latched = false;
            s_sel_tap = 0;
        } else {
            select_trig = s_pause_select_latched || pauseSelectTriggered(port);
            s_pause_select_latched = false;
        }
        if (pauseSelectIsShield() && hdset_pause_select_held != NULL) {
            if (select_trig && s_sel_tap == 0) s_sel_tap = 1;
            if (s_sel_tap == 1 && pauseQuitRestHeld(port)) s_sel_tap = 2;
            open_now = false;
            if (s_sel_tap != 0 && !hdset_pause_select_held(port)) {
                open_now = s_sel_tap == 1;
                s_sel_tap = 0;
            }
        } else {
            s_sel_tap = 0;
            open_now = select_trig && (!retry_claims || pauseChordHeld(port));
        }
        if (open_now && !hdset_save_busy()) {
            in_match = true;
            pauseOverlay(true);
            mn_804D6BC8.cooldown = 0;
            if (melee_vita_pad_stop_all_rumble != NULL) melee_vita_pad_stop_all_rumble();
            hdset_begin();
            page_sel = 0; row_sel = 0; row_top = 0; restore_arm = false; restart_arm = false; restart_msg = NULL; pause_map_dirty = false; screen = SCR_PAGE;
            preset_sel = -1; listen_t = 0; map_port = port;
            buildBackdrop();
            page_open = true;
            sfxForward();
            return true;
        }
        /* the hint, in Melee's lettering */
        ui_frame++;
        uiBegin();
        {
            char b[64];
            if (retry_claims) {
                melee_vita_ui_format(b, (int) sizeof b, "{L}+{R}+{SELECT}: HD SETTINGS");
                ui_panel(370, 438, 250, 26, 6, 1, RGBA(0x08, 0x10, 0x38, 0xB0), RGBA(0x40, 0x58, 0xA0, 0xC0));
                ui_text(A_CENTER, 495, midY(451, 0.4f), 0.4f, C_WHITE, "%s", b);
            } else {
                melee_vita_ui_format(b, (int) sizeof b, "{SELECT}: HD SETTINGS");
                ui_panel(430, 438, 190, 26, 6, 1, RGBA(0x08, 0x10, 0x38, 0xB0), RGBA(0x40, 0x58, 0xA0, 0xC0));
                ui_text(A_CENTER, 525, midY(451, 0.4f), 0.4f, C_WHITE, "%s", b);
            }
        }
        uiEnd();
        return false;
    }
    s_pause_select_latched = false;
    if (screen == SCR_PAGE) drainPauseSelect(port); /* ignore SELECT presses while open so closing never re-opens */
    in = mn_80229624((u32) port);
    if (screen == SCR_PAGE && (in & MenuInput_Back)) {
        if (restart_arm) {
            restart_arm = false;
            restart_msg = NULL;
            sfxBack();
            in &= ~MenuInput_Back;
        } else {
            sfxBack();
            page_open = false;
            in_match = false;
            pauseOverlay(false);
            restore_arm = false;
            restart_arm = false;
            restart_msg = NULL;
            s_pause_just_closed = true;
            drainPauseSelect(port);
            hdset_end();
            if (pause_map_dirty) {
                pause_map_dirty = false;
                repatchPausePlates();
            }
            uiBegin(); uiEnd(); nprim = 0; /* blank the page; the hint returns next frame */
            return true;
        }
    }
    hdset_tick();
    ui_frame++;
    uiBegin();
    if (screen == SCR_LAYOUT) layoutFrame(in, port);
    else pageFrame(in, port);
    uiEnd();
    return true;
}

#else /* !TARGET_PC */
void mnHdSet_FrameTimeOverlay(void) {}
const char* mnHdSet_Label(MenuKind kind, int selection) { (void) kind; (void) selection; return NULL; }
const char* mnHdSet_Description(MenuKind kind, int selection) { (void) kind; (void) selection; return NULL; }
const char* mnHdSet_Notice(void) { return NULL; }
void mnHdSet_Enter(void) {}
void mnHdSet_PauseEnd(void) {}
bool mnHdSet_PauseOpen(void) { return false; }
bool mnHdSet_PauseBlocksZ(int port) { (void) port; return false; }
bool mnHdSet_PauseQuitChord(int port) { (void) port; return false; }
bool mnHdSet_PauseRetry(int port, bool z_pressed) { (void) port; return z_pressed; }
bool mnHdSet_PauseTick(int port) { (void) port; return false; }
#endif
