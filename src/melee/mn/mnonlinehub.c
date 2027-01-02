/* PC only: the Online Hub (see mnonlinehub.h). Part 1: the toolkit.
 *
 * Everything is immediate mode. A screen's frame function reads the input and
 * then emits rectangles / panels / discs (ui_*) and text (ui_text) for what it
 * wants on screen; the toolkit draws the shapes in the canvas render pass and
 * keeps a pool of SIS text entries that are only touched when their text,
 * position, size or colour changed (as mnonlinelobby.c does), so a steady
 * screen costs a few string compares per frame.
 *
 * Canvas: the 640x480 SIS space of the title screen / lobby (y grows down for
 * text; shapes go through DrawRectangle's negated y). Layout is centred on x
 * 320 so it sits right whether or not the menu scenes are widened. */

#include "mnonlinehub.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "forward.h"
#include "inlines.h"
#include "mnmain.h"
#include "online_client.h"
#include "online_namefilter.h"
#include "mnonlineart.h"
#include "mntouch.h"
#include "types.h"
#include <dolphin/gx.h>
#include <melee/gm/gm_1A36.h>
#include <melee/gm/gmscene.h>
#include <melee/gm/types.h>
#include <melee/lb/lbarchive.h>
#include <melee/lb/lblanguage.h>
#include <melee/sc/types.h>
#include <sysdolphin/baselib/displayfunc.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/gobjgxlink.h>
#include <sysdolphin/baselib/hsd_3915.h>
#include <sysdolphin/baselib/sislib.h>

#ifdef TARGET_PC

/* ---- palette (mnmain.c's menu colours, the Tips panel's orange) --------- */
#define RGBA(r, g, b, a) ((GXColor) { r, g, b, a })
#define C_GOLD RGBA(0xFF, 0xD2, 0x50, 0xFF)  /* idle label (mn_UpdatePcLabels) */
#define C_DARK RGBA(0x28, 0x28, 0x28, 0xFF)  /* hovered label */
#define C_WHITE RGBA(0xFF, 0xFF, 0xFF, 0xFF)
#define C_GREY RGBA(0xB8, 0xB8, 0xC0, 0xFF)
#define C_DIM RGBA(0x78, 0x80, 0x98, 0xFF)
#define C_ORANGE RGBA(0xF7, 0x94, 0x1D, 0xFF) /* Tips panel */
#define C_GREEN RGBA(0x58, 0xE0, 0x70, 0xFF)
#define C_RED RGBA(0xFF, 0x5C, 0x4C, 0xFF)
#define C_YELLOW RGBA(0xFF, 0xE0, 0x40, 0xFF)
#define C_CYAN RGBA(0x78, 0xD8, 0xFF, 0xFF)
#define C_INK RGBA(0x08, 0x0C, 0x24, 0xFF)

enum { A_LEFT, A_CENTER, A_RIGHT, A_COUNT };
#define POOL_L 120
#define POOL_C 56   /* the keyboard alone takes 48 */
#define POOL_R 64
#define MAX_PRIMS 320

typedef struct Slot {
    int entry;
    char str[96];
    s16 x, y;
    s16 scale; /* in 1/1000 */
    GXColor col;
    u8 shown; /* text currently non-empty */
} Slot;

typedef enum PrimKind { P_RECT, P_PANEL, P_DISC, P_QUAD, P_TEX } PrimKind;
typedef struct Prim {
    u8 kind;
    float a, b, c, d; /* RECT/PANEL: x y w h; DISC: cx cy r -; QUAD: x0 x1 y w (skewed) */
    float e;          /* PANEL: chamfer; QUAD: skew */
    float bw;         /* PANEL: border width */
    const OaImg* img; /* TEX: x y w h in a b c d, uv in u0 v0 u1 v1 */
    float u0, v0, u1, v1;
    GXColor c0, c1;
} Prim;

static HSD_Text* tx[A_COUNT];
static Slot pool_l[POOL_L], pool_c[POOL_C], pool_r[POOL_R];
static int pool_n[A_COUNT] = { POOL_L, POOL_C, POOL_R };
static int cur[A_COUNT], high[A_COUNT];
static Prim prims[MAX_PRIMS];
static int nprim;
static float ui_dx;     /* slide-in offset applied to content */
static float ui_alpha = 1.0f;
static u32 ui_frame;
static bool ui_mute;     /* the screen under the keyboard runs, but draws nothing */
static float ui_hole[4]; /* x y w h of the box on top (w 0: none): all text is drawn over all shapes, so the screen's own must stay out of it */

static Slot* slots_of(int a) { return a == A_LEFT ? pool_l : a == A_CENTER ? pool_c : pool_r; }

/* Characters the SIS ASCII encoder draws as is; sanitize() keeps everything a
 * network peer sent inside that set so a stray byte cannot swallow the next
 * character (same rule as mnonlinelobby.c). */
static void sanitize(char* dst, size_t cap, const char* src)
{
    size_t i;
    for (i = 0; i + 1 < cap && src[i] != '\0'; i++) {
        unsigned char c = (unsigned char) src[i];
        bool ok = (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
                  (c != 0 && strchr(" '\",-.:#!?/+()*@%<>=[]&_", c) != NULL);
        dst[i] = ok ? (char) c : '-';
    }
    dst[i] = '\0';
}

/* ---- primitives -------------------------------------------------------- */
static GXColor withAlpha(GXColor c)
{
    c.a = (u8) (c.a * ui_alpha);
    return c;
}

static Prim* newPrim(int kind)
{
    Prim* p;
    if (ui_mute || nprim >= MAX_PRIMS) {
        return NULL;
    }
    p = &prims[nprim++];
    memset(p, 0, sizeof *p);
    p->kind = (u8) kind;
    return p;
}

/* vertical gradient rectangle, top colour to bottom colour */
static void ui_rectg(float x, float y, float w, float h, GXColor top, GXColor bot)
{
    Prim* p = newPrim(P_RECT);
    if (p) {
        p->a = x + ui_dx; p->b = y; p->c = w; p->d = h;
        p->c0 = withAlpha(top); p->c1 = withAlpha(bot);
    }
}
static void ui_rect(float x, float y, float w, float h, GXColor c) { ui_rectg(x, y, w, h, c, c); }

/* chamfered panel with a border: the cut corners of Melee's menu frames */
static void ui_panel(float x, float y, float w, float h, float cham, float bw, GXColor fill, GXColor border)
{
    Prim* p = newPrim(P_PANEL);
    if (p) {
        p->a = x + ui_dx; p->b = y; p->c = w; p->d = h; p->e = cham; p->bw = bw;
        p->c0 = withAlpha(fill); p->c1 = withAlpha(border);
    }
}

static void ui_disc(float cx, float cy, float r, GXColor c)
{
    Prim* p = newPrim(P_DISC);
    if (p) {
        p->a = cx + ui_dx; p->b = cy; p->c = r; p->c0 = withAlpha(c);
    }
}

/* an image of the player's disc (mnonlineart.c); a part of it with (u0,v0)-(u1,v1) */
static void ui_tex(const OaImg* im, float x, float y, float w, float h, float u0, float v0, float u1, float v1, GXColor c)
{
    Prim* p;
    if (im == NULL) return;
    p = newPrim(P_TEX);
    if (p) {
        p->a = x + ui_dx; p->b = y; p->c = w; p->d = h; p->img = im;
        p->u0 = u0; p->v0 = v0; p->u1 = u1; p->v1 = v1; p->c0 = withAlpha(c);
    }
}

/* parallelogram (leaning right by `skew`) */
static void ui_quad(float x, float y, float w, float h, float skew, GXColor c)
{
    Prim* p = newPrim(P_QUAD);
    if (p) {
        p->a = x + ui_dx; p->b = y; p->c = w; p->d = h; p->e = skew; p->c0 = withAlpha(c);
    }
}

#define NV(x, y, c) do { GXPosition2f32((x), -(y)); GXColor4u8((c).r, (c).g, (c).b, (c).a); } while (0)

static void fillPoly(const float* v, int n, GXColor c)
{
    int i;
    GXBegin(0xA0, 0, (u16) (n + 2)); /* triangle fan around vertex 0 */
    {
        float cx = 0, cy = 0;
        for (i = 0; i < n; i++) { cx += v[i * 2]; cy += v[i * 2 + 1]; }
        cx /= (float) n; cy /= (float) n;
        NV(cx, cy, c);
        for (i = 0; i <= n; i++) {
            NV(v[(i % n) * 2], v[(i % n) * 2 + 1], c);
        }
    }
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
    if (pass != 2) {
        return;
    }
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
            if (p->bw > 0) {
                chamfer8(v, p->a, p->b, p->c, p->d, p->e);
                fillPoly(v, 8, p->c1);
            }
            chamfer8(v, p->a + p->bw, p->b + p->bw, p->c - 2 * p->bw, p->d - 2 * p->bw,
                     p->e > p->bw ? p->e - p->bw * 0.4f : p->e);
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
        case P_TEX:
            oaDraw(p->img, p->a, p->b, p->c, p->d, p->u0, p->v0, p->u1, p->v1, p->c0);
            hsd_80391A04(1.0f, 1.0f, 1);
            break;
        case P_QUAD:
            GXBegin(0x80, 0, 4);
            NV(p->a + p->e, p->b, p->c0);
            NV(p->a + p->c + p->e, p->b, p->c0);
            NV(p->a + p->c, p->b + p->d, p->c0);
            NV(p->a, p->b + p->d, p->c0);
            GXEnd();
            break;
        }
    }
}

/* ---- text -------------------------------------------------------------- */
static void slotInit(int a)
{
    Slot* s = slots_of(a);
    int i;
    for (i = 0; i < pool_n[a]; i++) {
        s[i].entry = HSD_SisLib_803A6B98(tx[a], 0.0f, 0.0f, "%s", " ");
        HSD_SisLib_803A7548(tx[a], s[i].entry, 0.5f, 0.5f);
        { GXColor w = C_WHITE; HSD_SisLib_803A74F0(tx[a], s[i].entry, &w); }
        strcpy(s[i].str, " ");
        s[i].scale = 500;
        s[i].col = (GXColor) C_WHITE;
        s[i].x = s[i].y = 0;
    }
}

static bool sameColor(GXColor a, GXColor b) { return a.r == b.r && a.g == b.g && a.b == b.b; }

static float textW(const char* s, float scale);

/* `y` is the top of the glyph cell (32 canvas px at scale 1). */
static void ui_text(int align, float x, float y, float scale, GXColor col, const char* fmt, ...)
{
    char buf[96], clean[96];
    va_list ap;
    Slot* s;
    int n;
    s16 sx, sy, ss;

    if (ui_mute) {
        return;
    }
    if (ui_hole[2] > 0.0f && y + 32.0f * scale > ui_hole[1] && y < ui_hole[1] + ui_hole[3]) {
        float w;
        va_start(ap, fmt);
        vsnprintf(buf, sizeof buf, fmt, ap);
        va_end(ap);
        w = textW(buf, scale);
        if (x + ui_dx + (align == A_LEFT ? w : align == A_CENTER ? w / 2 : 0.0f) > ui_hole[0] &&
            x + ui_dx - (align == A_LEFT ? 0.0f : align == A_CENTER ? w / 2 : w) < ui_hole[0] + ui_hole[2]) {
            return;
        }
    }
    n = cur[align]++;
    if (n >= pool_n[align]) {
        return;
    }
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    sanitize(clean, sizeof clean, buf);
    s = &slots_of(align)[n];
    sx = (s16) (x + ui_dx);
    /* The font draws a glyph line bottom-anchored in a 32 unit box whatever the
     * scale (measured, calib screen): caps are 28.3*scale tall and end at sy+31.5.
     * `y` here is the top of the glyphs, which is what the layouts mean. */
    sy = (s16) (y + 28.3f * scale - 31.5f);
    ss = (s16) (scale * 1000.0f);
    if (strcmp(s->str, clean) != 0) {
        snprintf(s->str, sizeof s->str, "%s", clean);
        HSD_SisLib_803A70A0(tx[align], s->entry, "%s", clean[0] ? clean : " ");
    }
    if (s->x != sx || s->y != sy) {
        HSD_SisLib_803A746C(tx[align], s->entry, (float) sx, (float) sy);
        s->x = sx; s->y = sy;
    }
    if (s->scale != ss) {
        HSD_SisLib_803A7548(tx[align], s->entry, scale, scale);
        s->scale = ss;
    }
    if (!sameColor(s->col, col)) {
        HSD_SisLib_803A74F0(tx[align], s->entry, &col);
        s->col = col;
    }
}

/* a rough width in canvas px for centring/right-aligning things that are not
 * text (prompt discs): the font averages ~0.56 em per glyph */
static float textW(const char* s, float scale) { return (float) strlen(s) * 20.0f * scale; }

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
            if (strcmp(s[i].str, " ") != 0) {
                HSD_SisLib_803A70A0(tx[a], s[i].entry, "%s", " ");
                strcpy(s[i].str, " ");
            }
        }
        if (cur[a] > high[a]) {
            high[a] = cur[a] < pool_n[a] ? cur[a] : pool_n[a];   /* (cur counts the texts that found no slot too) */
        }
    }
}

/* ---- audio ------------------------------------------------------------- */
static void sfxError(void) { lbAudioAx_80024030(3); }

/* ---- tier / character / stage names ------------------------------------ */
static const char* const tier_name[OC_TIERS] = {
    "BRONZE", "SILVER", "GOLD", "PLATINUM", "DIAMOND", "MASTER", "GRANDMASTER",
};
static GXColor tierColor(int tier)
{
    static const GXColor c[OC_TIERS] = {
        { 0xD8, 0x8A, 0x4A, 0xFF }, { 0xCC, 0xD0, 0xDC, 0xFF }, { 0xFF, 0xD8, 0x30, 0xFF },
        { 0x70, 0xE8, 0xD8, 0xFF }, { 0x78, 0xB8, 0xFF, 0xFF }, { 0xC8, 0x80, 0xFF, 0xFF },
        { 0xFF, 0x68, 0x58, 0xFF },
    };
    return tier >= 0 && tier < OC_TIERS ? c[tier] : (GXColor) C_DIM;
}
/* A rank emblem composed from the game's own pieces: the select screen's eagle on a cut-corner shield in the tier colour
 * (division pips under it; a crown of spikes from MASTER up). (x, y) is the top left; the shield is 0.85 w x h. */
static void tierEmblem(float x, float y, float h, int tier, int division)
{
    float w = h * 0.86f, c = h * 0.2f, bw = h > 30 ? 2.0f : 1.0f;
    GXColor tc, hi, lo;
    int i;
    if (tier < 0 || tier >= OC_TIERS) {
        ui_panel(x, y, w, h, c, bw, RGBA(0x10, 0x18, 0x40, 0xC0), RGBA(0x50, 0x60, 0xA0, 0xFF));
        return;
    }
    tc = tierColor(tier);
    hi = RGBA((u8) (tc.r + (255 - tc.r) / 2), (u8) (tc.g + (255 - tc.g) / 2), (u8) (tc.b + (255 - tc.b) / 2), 0xFF);
    lo = RGBA((u8) (tc.r * 6 / 10), (u8) (tc.g * 6 / 10), (u8) (tc.b * 6 / 10), 0xFF);
    if (tier >= OC_MASTER) {
        for (i = 0; i < 3; i++) ui_quad(x + w * 0.12f + (float) i * w * 0.30f, y - h * 0.10f, w * 0.16f, h * 0.12f, -w * 0.05f, hi);
    }
    ui_panel(x, y, w, h, c, bw, RGBA(0x08, 0x0C, 0x28, 0xFF), tc);
    ui_rectg(x + bw + 1, y + c * 0.7f, w - 2 * bw - 2, h - c * 1.9f, hi, lo);
    ui_tex(oaEagle(), x + w * 0.06f, y + h * 0.12f, w * 0.88f, w * 0.88f * 64.0f / 80.0f, 0, 0, 1, 1, RGBA(0x0C, 0x14, 0x38, 0xF0));
    if (tier < OC_MASTER) {
        int n = division > 0 ? division : 1;
        for (i = 0; i < n && i < 4; i++) ui_disc(x + w / 2 + ((float) i - (float) (n - 1) / 2) * h * 0.14f, y + h * 0.80f, h * 0.045f + 0.6f, RGBA(0x0C, 0x14, 0x38, 0xFF));
    }
}

static void tierText(char* out, size_t n, int tier, int division)
{
    if (tier < 0 || tier >= OC_TIERS) {
        snprintf(out, n, "UNRANKED");
    } else if (tier >= OC_MASTER) {
        snprintf(out, n, "%s", tier_name[tier]);
    } else {
        snprintf(out, n, "%s %d", tier_name[tier], division > 0 ? division : 1);
    }
}

/* external character ids (CharacterKind order of the service) */
static const char* const ch_short[26] = {
    "CAPT", "DK", "FOX", "G&W", "KIRBY", "BOWSER", "LINK", "LUIGI", "MARIO", "MARTH", "MEWTWO", "NESS", "PEACH",
    "PIKA", "ICIES", "PUFF", "SAMUS", "YOSHI", "ZELDA", "SHEIK", "FALCO", "YLINK", "DR M", "ROY", "PICHU", "GANON",
};
static const char* chName(int ch) { return ch >= 0 && ch < 26 ? ch_short[ch] : "--"; }
static const char* stageName(int st)
{
    switch (st) {
    case 2: return "FOUNTAIN OF DREAMS";
    case 3: return "POKEMON STADIUM";
    case 8: return "YOSHI'S STORY";
    case 28: return "DREAM LAND";
    case 31: return "BATTLEFIELD";
    case 32: return "FINAL DESTINATION";
    default: return "RANDOM";
    }
}
static const char* const mode_name[OC_MODES] = { "1V1", "TEAMS", "FFA", "TRAINING", "TOURNEY" };
static const char* modeName(int m) { return (m >= 0 && m < OC_MODES) ? mode_name[m] : mode_name[0]; }
static const char* regionName(int bit)
{
    switch (bit) {
    case 1: return "JP"; case 2: return "NA"; case 4: return "EU"; case 8: return "KR";
    case 16: return "OCE"; case 32: return "SA"; default: return "ANY";
    }
}
static GXColor pingColor(int ms) { return ms < 0 ? (GXColor) C_DIM : ms < 60 ? (GXColor) C_GREEN : ms < 110 ? (GXColor) C_YELLOW : (GXColor) C_RED; }

/* a character icon: the character select's own portrait (from the disc at run time) with the short name beside it;
 * the text chip when the disc art is not there */
static void chTagH(float x, float y, float h, int ch, bool dim)
{
    const OaImg* im = oaCharIcon(ch);
    if (im != NULL) {
        ui_tex(im, x, y, h * 64.0f / 56.0f, h, 0, 0, 1, 1, (GXColor) RGBA(0xFF, 0xFF, 0xFF, 0xFF));
        (void) dim;
        return;
    }
    y += 3;
    ui_panel(x, y, 56, 18, 4, 1, RGBA(0x10, 0x18, 0x40, 0xE0), dim ? (GXColor) C_DIM : (GXColor) RGBA(0x90, 0xA8, 0xE8, 0xFF));
    ui_text(A_CENTER, x + 28, y + 2, 0.38f, dim ? (GXColor) C_DIM : (GXColor) C_WHITE, "%s", chName(ch));
}

static void chTag(float x, float y, int ch, bool dim) { chTagH(x, y - 2, 28, ch, dim); }

/* ---- chrome: header, footer, prompts, rows ------------------------------ */
typedef struct Prompt { const char* btn; const char* label; } Prompt;

static GXColor btnColor(const char* b)
{
    switch (b[0]) {
    case 'A': return (GXColor) RGBA(0x30, 0xC0, 0x60, 0xFF);
    case 'B': return (GXColor) RGBA(0xE0, 0x38, 0x38, 0xFF);
    case 'X': case 'Y': return (GXColor) RGBA(0xC8, 0xC8, 0xD0, 0xFF);
    default: return (GXColor) RGBA(0xA8, 0xA8, 0xB4, 0xFF);
    }
}

/* ---- Vita button terms: the ONE place that turns the menus' logical buttons (A B X Y L R START, as the pad code names them) into what the Vita shows ------------ */
/* Weak hooks into mnvitaui.c (live Vita / PS TV pad mapping); absent in standalone host unit tests. */
extern bool melee_vita_ui_action_glyph(int action, int* out) __attribute__((weak));
extern const char* melee_vita_ui_glyph_name(int glyph) __attribute__((weak));
extern const char* melee_vita_ui_action_str(int action) __attribute__((weak));

static int vitaBtnAction(const char* b)
{
    if (b == NULL || b[0] == '\0') return -1;
    if (b[1] == '\0') {
        switch (b[0]) {
        case 'A': return 0; /* VUI_ACT_A */
        case 'B': return 1; /* VUI_ACT_B */
        case 'X': return 2; /* VUI_ACT_X */
        case 'Y': return 3; /* VUI_ACT_Y */
        case 'L': return 4; /* VUI_ACT_L */
        case 'R': return 5; /* VUI_ACT_R */
        case 'Z': return 6; /* VUI_ACT_Z */
        default: return -1;
        }
    }
    if (strcmp(b, "START") == 0) return 7; /* VUI_ACT_START */
    return -1;
}

static int resolveVitaGlyph(const char* b)
{
    int act = vitaBtnAction(b);
    if (act >= 0) {
        if (melee_vita_ui_action_glyph != NULL) {
            int g = -1;
            if (melee_vita_ui_action_glyph(act, &g)) return g;
            return -1;
        }
        if (melee_vita_ui_action_str != NULL) {
            const char* s = melee_vita_ui_action_str(act);
            if (s != NULL && (unsigned char) s[0] >= 1 && (unsigned char) s[0] <= 12)
                return (int) ((unsigned char) s[0] - 1);
        }
        switch (act) {
        case 0: return 0; /* CROSS */
        case 1: return 1; /* CIRCLE */
        case 2: return 2; /* SQUARE */
        case 3: return 3; /* TRIANGLE */
        default: return -1;
        }
    }
    return -1;
}

static bool onlineIsPstv(void);

static const char* vitaGlyphUpperName(int g)
{
    switch (g) {
    case 0: return "CROSS";
    case 1: return "CIRCLE";
    case 2: return "SQUARE";
    case 3: return "TRIANGLE";
    case 4: return melee_vita_ui_glyph_name != NULL ? melee_vita_ui_glyph_name(4) : (onlineIsPstv() ? "L1" : "L");
    case 5: return melee_vita_ui_glyph_name != NULL ? melee_vita_ui_glyph_name(5) : (onlineIsPstv() ? "R1" : "R");
    case 6: return "SELECT";
    case 7: return "START";
    case 8: return melee_vita_ui_glyph_name != NULL ? melee_vita_ui_glyph_name(8) : "L2";
    case 9: return melee_vita_ui_glyph_name != NULL ? melee_vita_ui_glyph_name(9) : "R2";
    case 10: return melee_vita_ui_glyph_name != NULL ? melee_vita_ui_glyph_name(10) : "L3";
    case 11: return melee_vita_ui_glyph_name != NULL ? melee_vita_ui_glyph_name(11) : "R3";
    default: return NULL;
    }
}

static const char* vitaBtnName(const char* b)
{
    if (b == NULL || b[0] == '\0') return "";
    if (strcmp(b, "L/R") == 0) {
        static char lr_buf[16];
        const char* l = vitaBtnName("L");
        const char* r = vitaBtnName("R");
        if (l != NULL && r != NULL && l[0] != '\0' && r[0] != '\0') {
            snprintf(lr_buf, sizeof lr_buf, "%s/%s", l, r);
            return lr_buf;
        }
        return onlineIsPstv() ? "L2/R2" : "L/R";
    }
    int act = vitaBtnAction(b);
    if (act >= 0) {
        int g = resolveVitaGlyph(b);
        if (g >= 0) {
            const char* nm = vitaGlyphUpperName(g);
            if (nm != NULL) return nm;
        }
        if (melee_vita_ui_action_str != NULL) {
            const char* s = melee_vita_ui_action_str(act);
            if (s != NULL && (unsigned char) s[0] >= 0x20 && strcmp(s, "?") != 0)
                return s;
        }
    }
    switch (b[0]) {
    case 'A': return "CROSS";
    case 'B': return "CIRCLE";
    case 'X': return "SQUARE";
    case 'Y': return "TRIANGLE";
    case 'L': return b[1] == '\0' && onlineIsPstv() ? "L2" : b;
    case 'R': return b[1] == '\0' && onlineIsPstv() ? "R2" : b;
    default: return b;
    }
}

/* a PS Vita face button of radius r at (cx, cy): the dark cap with the coloured symbol (cross blue, circle red, square pink, triangle green) */
static void ui_vitaGlyph(float cx, float cy, float r, const char* b)
{
    GXColor cap = RGBA(0x14, 0x18, 0x2C, 0xFF), blue = RGBA(0x6C, 0xA8, 0xFF, 0xFF), red = RGBA(0xFF, 0x58, 0x58, 0xFF), pink = RGBA(0xFF, 0x90, 0xC8, 0xFF), green = RGBA(0x60, 0xE0, 0x90, 0xFF);
    float k = r * 0.52f, t = r * 0.20f + 0.4f;
    int g = resolveVitaGlyph(b);
    ui_disc(cx, cy, r, RGBA(0x70, 0x78, 0x98, 0xFF));
    ui_disc(cx, cy, r - 1.2f, cap);
    switch (g) {
    case 0:   /* cross */
        ui_quad(cx - k - t * 0.5f, cy - k, t, 2 * k, 2 * k, blue);   /* a quad is anchored at its bottom edge and leans by `skew` at the top */
        ui_quad(cx + k - t * 0.5f, cy - k, t, 2 * k, -2 * k, blue);
        break;
    case 1:   /* circle */
        ui_disc(cx, cy, k * 1.05f, red);
        ui_disc(cx, cy, k * 1.05f - t, cap);
        break;
    case 2:   /* square */
        ui_rect(cx - k, cy - k, 2 * k, t, pink); ui_rect(cx - k, cy + k - t, 2 * k, t, pink);
        ui_rect(cx - k, cy - k, t, 2 * k, pink); ui_rect(cx + k - t, cy - k, t, 2 * k, pink);
        break;
    case 3:   /* triangle */
        ui_quad(cx - k * 0.95f, cy - k * 0.95f, t, 1.9f * k, k * 0.95f, green);
        ui_quad(cx + k * 0.95f - t, cy - k * 0.95f, t, 1.9f * k, -k * 0.95f, green);
        ui_rect(cx - k * 0.95f, cy + k * 0.95f - t, 1.9f * k, t, green);
        break;
    default: break;
    }
}

#define SCR_L 40.0f
#define SCR_R 600.0f
#define SCR_W 560.0f

static char notice_line[80]; /* a one-shot line shown in the footer */
static int notice_t;

static void chromeFooter(const char* desc, const Prompt* pr, int n)
{
    float x = SCR_R;
    int i;
    float dx = ui_dx;
    bool is_notice = notice_t > 0 && notice_line[0] != '\0';
    const char* line = is_notice ? notice_line : desc;
    ui_dx = 0;
    ui_rectg(-240, 424, 1120, 56, RGBA(0, 0x04, 0x18, 0xB0), RGBA(0, 0, 0x08, 0xE8));
    ui_rect(-240, 424, 1120, 2, RGBA(0xF7, 0x94, 0x1D, 0xC0));
    if (line != NULL && line[0]) {
        float sc = 0.5f, need = (float) strlen(line) * 22.0f * 0.5f;
        if (need > SCR_W) sc = 0.5f * SCR_W / need;
        ui_text(A_LEFT, SCR_L, 432, sc, is_notice ? (GXColor) C_YELLOW : (GXColor) C_WHITE, "%s", line);
    }
    for (i = n - 1; i >= 0; i--) {
        int g = resolveVitaGlyph(pr[i].btn);
        bool is_face = (g >= 0 && g <= 3);
        const char* pill = is_face ? pr[i].btn : vitaBtnName(pr[i].btn);
        size_t blen = strlen(pill);
        const float right = x;
        float lw = (float) strlen(pr[i].label) * 22.0f * 0.44f;
        float bw = is_face ? 20.0f : (blen <= 1 ? 22.0f : 30.0f + (float) (blen - 2) * 9.0f);
        x -= lw;
        ui_text(A_LEFT, x, 459, 0.44f, C_WHITE, "%s", pr[i].label);
        x -= 6;
        if (!is_face) {
            GXColor pc = btnColor(pill);
            ui_panel(x - bw, 454, bw, 20, 6, 0, pc, pc);
            ui_text(A_CENTER, x - bw / 2, 460, 0.36f, C_DARK, "%s", pill);
            x -= bw + 22;
        } else {
            ui_vitaGlyph(x - 10, 464, 10, pr[i].btn);
            x -= 20 + 22;
        }
        {   /* a tap on a prompt presses its button */
            const char* const b = pr[i].btn;
            const u32 press = strcmp(b, "A") == 0 ? PAD_BUTTON_A : strcmp(b, "B") == 0 ? PAD_BUTTON_B : strcmp(b, "X") == 0 ? PAD_BUTTON_X
                            : strcmp(b, "Y") == 0 ? PAD_BUTTON_Y : strcmp(b, "START") == 0 ? PAD_BUTTON_START : strcmp(b, "L") == 0 ? PAD_TRIGGER_L
                            : strcmp(b, "R") == 0 || strcmp(b, "L/R") == 0 ? PAD_TRIGGER_R : 0;
            if (press != 0) mnTouch_Button(x + 12, 446, right - x - 4, 34, press);
        }
    }
    ui_dx = dx;
}

static void chromeHeader(const char* title, const char* right)
{
    float dx = ui_dx;
    float tw = (float) strlen(title) * 25.0f * 0.9f + 56.0f;
    ui_dx = 0;
    ui_rectg(-240, 0, 1120, 70, RGBA(0, 0x04, 0x18, 0xE8), RGBA(0, 0x04, 0x18, 0x40));
    ui_quad(24, 14, tw, 38, 16, RGBA(0xF7, 0x94, 0x1D, 0xFF));
    ui_quad(24, 14, 10, 38, 16, RGBA(0xFF, 0xE0, 0x80, 0xFF));
    ui_text(A_LEFT, 54, 22, 0.9f, C_INK, "%s", title);
    if (right != NULL && right[0]) {
        ui_text(A_RIGHT, SCR_R, 24, 0.5f, C_GOLD, "%s", right);
    }
    ui_rect(-240, 62, 1120, 2, RGBA(0xF7, 0x94, 0x1D, 0xC0));
    ui_dx = dx;
}

/* one list row: gold on dark when idle, dark on bright gold when hovered */
static void rowBar(float x, float y, float w, float h, bool sel)
{
    mnTouch_Row(x, y - 2, w, h + 4, sel, PAD_BUTTON_A);
    if (sel) {
        float p = 0.5f + 0.5f * sinf((float) ui_frame * 0.14f);
        GXColor top = RGBA((u8) (0xFF), (u8) (0xE8 - 10 * p), (u8) (0x70 - 30 * p), 0xFF);
        GXColor bot = RGBA(0xFF, (u8) (0xB4 + 14 * p), 0x20, 0xFF);
        ui_panel(x - 2, y - 2, w + 4, h + 4, 8, 0, RGBA(0xFF, 0xFF, 0xFF, 0xFF), RGBA(0xFF, 0xFF, 0xFF, 0xFF));
        ui_rectg(x + 2, y + 1, w - 4, h - 2, top, bot);
    } else {
        ui_panel(x, y, w, h, 6, 1, RGBA(0x08, 0x10, 0x38, 0xB8), RGBA(0x40, 0x58, 0xA0, 0xC0));
    }
}

/* the standard dark panel the info columns sit on */
static void infoPanel(float x, float y, float w, float h)
{
    ui_panel(x, y, w, h, 10, 2, RGBA(0x04, 0x08, 0x24, 0xC8), RGBA(0x58, 0x78, 0xC8, 0xD0));
}

static void spinner(float cx, float cy, float r)
{
    int i;
    for (i = 0; i < 8; i++) {
        float a = (float) i * 0.785398f;
        int age = (int) (ui_frame / 4 + (u32) (8 - i)) % 8;
        u8 v = (u8) (0x40 + (7 - age) * 0x20);
        ui_disc(cx + r * cosf(a), cy + r * sinf(a), 3.0f + (7 - age) * 0.2f, RGBA(0xFF, 0xD2, 0x50, v));
    }
}

static float easeOut(float t) { t = t < 0 ? 0 : t > 1 ? 1 : t; return 1.0f - (1.0f - t) * (1.0f - t); }

#endif /* TARGET_PC */
/* Part 2: navigation, dialogs, toasts and the screens (included by mnonlinehub.c). */
#ifdef TARGET_PC

typedef enum Scr {
    S_HUB, S_QUICK, S_SEARCH, S_ROOMS, S_CREATE, S_LOBBY, S_DIRECT, S_FRIENDS, S_RANKED, S_STRIKE,
    S_BOARDS, S_PROFILE, S_CONNTEST, S_SETTINGS, S_NAME, S_AFTER, S_SPECTATE, S_CALL, S_COUNT
} Scr;

typedef struct MItem {
    const char* label;
    const char* desc;
    char info[28];
    GXColor info_col;
    bool enabled;
} MItem;

static int after_sel, after_t;
static int afterPanel(u32 in);
static Scr nav[8];
static int nav_n;
static u32 scr_t;       /* frames since the current screen was entered */
static bool want_exit;
static u32 in_flags;    /* this frame's MenuInput flags */

/* what a keyboard answer is for */
typedef enum KbWhy { K_NONE, K_NAME, K_ROOMNAME, K_JOINCODE, K_CALLCODE, K_CHAT, K_FRIENDADD, K_STATUS, K_RENAME } KbWhy;
static KbWhy kb_why;
/* what an oc_op() result is for */
typedef enum WaitFor { W_NONE, W_REGISTER, W_CREATE, W_JOIN, W_QUICKROOM, W_FRIENDADD, W_INVITE, W_RENAME, W_DELETE, W_ROOMEDIT, W_FRIENDOP } WaitFor;
static WaitFor wait_for;
static bool wait_just_opened;
static bool wait_cancel_room;
static char wait_msg[40];

/* dialog */
extern void hdnet_game_concede(void) __attribute__((weak));
typedef enum DlgAction { DA_NONE, DA_DELETE, DA_LEAVE, DA_FORFEIT, DA_REMOVE, DA_CREATE_INSTEAD, DA_DISCARD_NAME, DA_UNBLOCK } DlgAction;
static struct {
    bool on, yesno, just_opened;
    char msg[3][64];
    int sel, action;
    char arg[20];
} dlg;
static bool update_modal_shown;

/* toast */
static struct { int t; int age; bool missed; char text[64]; char room[8]; } toast;   /* missed: it came up while a keyboard or a box had the buttons */
static bool prof_other; /* true when S_PROFILE is showing another player */
static char prof_target[20]; /* connect code of the player being viewed when prof_other is true */

static void notice(const char* s) { snprintf(notice_line, sizeof notice_line, "%s", s); notice_t = 240; }

static void wrapTwoLines(const char* src, size_t max_chars, char* l1, size_t cap1, char* l2, size_t cap2)
{
    size_t n, cut;
    l1[0] = 0;
    l2[0] = 0;
    if (!src || !src[0]) return;
    n = strlen(src);
    if (n <= max_chars) {
        snprintf(l1, cap1, "%s", src);
        return;
    }
    cut = max_chars;
    while (cut > max_chars / 3 && src[cut] != ' ') cut--;
    if (src[cut] == ' ') {
        snprintf(l1, cap1, "%.*s", (int) cut, src);
        while (src[cut] == ' ') cut++;
        snprintf(l2, cap2, "%s", src + cut);
    } else {
        snprintf(l1, cap1, "%.*s", (int) max_chars, src);
        snprintf(l2, cap2, "%s", src + max_chars);
    }
}

static void dlgMessage(const char* l1, const char* l2)
{
    memset(&dlg, 0, sizeof dlg);
    dlg.on = true;
    dlg.just_opened = true;
    snprintf(dlg.msg[0], 64, "%s", l1);
    if (l2) snprintf(dlg.msg[1], 64, "%s", l2);
    sfxError();
}
static void dlgConfirm(const char* l1, const char* l2, int action, const char* arg)
{
    memset(&dlg, 0, sizeof dlg);
    dlg.on = true; dlg.yesno = true; dlg.just_opened = true; dlg.sel = 1; dlg.action = action;
    snprintf(dlg.msg[0], 64, "%s", l1);
    if (l2) snprintf(dlg.msg[1], 64, "%s", l2);
    if (arg) snprintf(dlg.arg, sizeof dlg.arg, "%s", arg);
    sfxMove();
}
/* an error sentence of the client in a dialog, wrapped on two lines */
static void dlgError(void)
{
    char l1[64], l2[64];
    wrapTwoLines(oc_error(), 36, l1, sizeof l1, l2, sizeof l2);
    dlgMessage(l1, l2[0] ? l2 : NULL);
}

static void screenEnter(Scr s);
static void go(Scr s)
{
    if (nav_n < 8) nav[nav_n++] = s;
    scr_t = 0;
    screenEnter(s);
    sfxForward();
}
static void back(void)
{
    sfxBack();
    if (nav_n <= 1) {
        want_exit = true;
        return;
    }
    nav_n--;
    scr_t = 0;
    screenEnter(nav[nav_n - 1]);
}
/* leave to the hub from anywhere */
static void goHub(void)
{
    nav_n = 1; nav[0] = S_HUB;
    scr_t = 0;
    screenEnter(S_HUB);
}

/* The Vita user name / IME / PS TV / hdsvc optional hooks (weak so stub/host builds link without them). */
extern const char* hd_ime_username(void) __attribute__((weak));
extern int hd_ime_available(void) __attribute__((weak));
extern void hd_ime_abort(void) __attribute__((weak));
extern void NpOnlineImeAbort(void) __attribute__((weak)); /* the online screens' own system keyboard (np_online_ime_vita.cpp) */
extern bool melee_vita_is_pstv(void) __attribute__((weak));
extern bool hdset_is_pstv(void) __attribute__((weak));
extern void hdsvc_set_region(int region) __attribute__((weak));
extern void hdsvc_clear_set(void) __attribute__((weak));
extern void hdsvc_rooms_poll(int mode, int region, bool open_only) __attribute__((weak));
extern const char* hdsvc_board_code(int idx) __attribute__((weak));
extern const char* hdsvc_match_id(void) __attribute__((weak));
extern bool hdsvc_update_required(void) __attribute__((weak));
extern int hdsvc_friend_added(char* name, int cap) __attribute__((weak));
extern bool hdsvc_room_meta_get(int idx, char* state_out, size_t state_cap, char* ruleset_out, size_t ruleset_cap,
                                char* host_code_out, size_t host_cap, int* rotation_out, bool* items_out, bool* full_out) __attribute__((weak));
extern bool hdsvc_recent_meta_get(int idx, int64_t* last_ms_out, int* games_out, int* age_min_out, bool* is_friend_out) __attribute__((weak));
extern int melee_disc_mod_class(void) __attribute__((weak));

#define MELEE_MOD_STAGE_ 2

static const char* const k_gameplay_mod_notice =
    "Gameplay/stage mods active: remove them from mods/ for Ranked & Quick Join";

static bool gameplayModsActive(void)
{
    return melee_disc_mod_class != NULL && melee_disc_mod_class() >= MELEE_MOD_STAGE_;
}

static bool onlineIsPstv(void)
{
    if (melee_vita_is_pstv != NULL) return melee_vita_is_pstv();
    if (hdset_is_pstv != NULL) return hdset_is_pstv();
    return false;
}

static bool isUpdateRequired(void)
{
    if (hdsvc_update_required != NULL && hdsvc_update_required()) return true;
    if (oc_status()->state == OC_ERROR) {
        const char* e = oc_error();
        if (e && (strstr(e, "update") != NULL || strstr(e, "Update") != NULL || strstr(e, "UPDATE") != NULL)) return true;
    }
    return false;
}

static void showUpdateRequiredModal(void)
{
    const char* e = oc_error();
    char l1[64], l2[64];
    if (e && e[0] && (strstr(e, "update") != NULL || strstr(e, "Update") != NULL || strstr(e, "UPDATE") != NULL)) {
        wrapTwoLines(e, 38, l1, sizeof l1, l2, sizeof l2);
        dlgMessage("UPDATE REQUIRED", l1);
        if (l2[0]) snprintf(dlg.msg[2], 64, "%s", l2);
    } else {
        dlgMessage("UPDATE REQUIRED", "PLEASE UPDATE MELEE HD TO PLAY ONLINE.");
    }
}

static void startKeyboard(KbWhy why, const char* title, const char* initial, int max_len);
static void startWait(WaitFor w, const char* msg)
{
    wait_for = w;
    wait_just_opened = true;
    if (w == W_JOIN || w == W_CREATE || w == W_QUICKROOM) wait_cancel_room = false;
    snprintf(wait_msg, sizeof wait_msg, "%s", msg);
}

static char last_add[24];    /* who the last friend request was for */
static char friend_done[32]; /* said when the friend request being waited for worked */
static void friendWait(const char* msg, const char* done)
{
    snprintf(friend_done, sizeof friend_done, "%s", done);
    startWait(W_FRIENDOP, msg);
}

static void callBegin(const char* code);
static void openOwnProfile(void) { prof_other = false; prof_target[0] = 0; go(S_PROFILE); }
static void openPlayerProfile(const char* code) {
    if (!code || !code[0]) { openOwnProfile(); return; }
    prof_other = true;
    snprintf(prof_target, sizeof prof_target, "%s", code);
    oc_profile_request(code);
    go(S_PROFILE);
}
static bool isAlnumChar(char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z');
}
static void suggestName(char* out, size_t cap)
{
    const char* u = hd_ime_username ? hd_ime_username() : getenv("MELEE_OC_USERNAME");
    size_t n = 0;
    out[0] = 0;
    for (; u && *u && n < 10 && n + 1 < cap; u++) {
        char c = *u;
        if (isAlnumChar(c)) out[n++] = c;
    }
    out[n] = 0;
    if (n < 2 || oc_text_filter(out)) out[0] = 0;
}

static bool validName(const char* s)
{
    size_t n = strlen(s), i;
    int alnum = 0;
    if (n < 2 || n > 10) return false;
    if (!isAlnumChar(s[0]) || !isAlnumChar(s[n - 1])) return false;
    for (i = 0; i < n; i++) {
        char c = s[i];
        if (isAlnumChar(c)) { alnum++; continue; }
        if (c == ' ' || c == '.' || c == '_' || c == '-') {
            if (c == ' ' && i > 0 && s[i - 1] == ' ') return false;
            continue;
        }
        return false;
    }
    return alnum >= 2;
}

static int parseHexByte(const char* s, int* out)
{
    int v = 0, i;
    for (i = 0; i < 2; i++) {
        char c = s[i];
        v <<= 4;
        if (c >= '0' && c <= '9') v |= c - '0';
        else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
        else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
        else return 0;
    }
    *out = v;
    return 1;
}

static bool parseRulesToken(const char* tok, int* ucf, int* wide, int* frozen, int* unlock)
{
    const char* p;
    int u, w, f, l;
    *ucf = 1; *wide = 1; *frozen = 0; *unlock = 0;
    if (!tok || !tok[0]) return false;
    p = strstr(tok, ".r1");
    if (!p || strlen(p) < 11) return false;
    p += 3;
    if (!parseHexByte(p, &u) || !parseHexByte(p + 2, &w) || !parseHexByte(p + 4, &f) || !parseHexByte(p + 6, &l)) return false;
    *ucf = u != 0; *wide = w != 0; *frozen = f != 0; *unlock = l != 0;
    return true;
}

static void formatAge(int age_min, char* out, size_t cap)
{
    if (age_min <= 0) snprintf(out, cap, "JUST NOW");
    else if (age_min < 60) snprintf(out, cap, "%dM AGO", age_min);
    else if (age_min < 60 * 48) snprintf(out, cap, "%dH AGO", (age_min + 30) / 60);
    else snprintf(out, cap, "%dD AGO", age_min / (60 * 24));
}

static int friendOrder(const OcFriend* f)
{
    if (f->presence == OC_IN_ROOM && f->room[0]) return 0;
    if (f->presence == OC_ONLINE || f->presence == OC_SEARCHING) return 1;
    if (f->presence == OC_IN_ROOM || f->presence == OC_IN_MATCH) return 2;
    return 3;
}

static int buildSortedFriends(const OcFriends* f, int* out, int max_n)
{
    int i, j, n = 0;
    if (!f || f->state != OC_READY) return 0;
    for (i = 0; i < f->count && n < max_n; i++) out[n++] = i;
    for (i = 1; i < n; i++) {
        int key = out[i];
        int ko = friendOrder(&f->friends[key]);
        j = i - 1;
        while (j >= 0 && friendOrder(&f->friends[out[j]]) > ko) {
            out[j + 1] = out[j];
            j--;
        }
        out[j + 1] = key;
    }
    return n;
}

static bool isFriendCode(const char* code)
{
    const OcFriends* f = oc_friends();
    int i;
    if (!code || !code[0] || f->state != OC_READY) return false;
    for (i = 0; i < f->count; i++) if (!strcmp(f->friends[i].code, code)) return true;
    return false;
}

static const char* friendRoomCode(const char* code)
{
    const OcFriends* f = oc_friends();
    int i;
    if (!code || !code[0] || f->state != OC_READY) return NULL;
    for (i = 0; i < f->count; i++) {
        if (!strcmp(f->friends[i].code, code) && f->friends[i].room[0]) return f->friends[i].room;
    }
    return NULL;
}

/* The room a friend has invited this player to: the toast is gone after 5 seconds, the invite waits for minutes. */
static const char* inviteRoom(const char* code)
{
    const OcFriends* f = oc_friends();
    int i;
    for (i = 0; f->state == OC_READY && i < f->invite_count; i++) if (!strcmp(f->invites[i].from_code, code) && f->invites[i].room[0]) return f->invites[i].room;
    return NULL;
}

/* A connect code as typed -> "TAG#123": TAG is 2 to 6 letters or digits, then 3 or 4 digits (the service's own rule). Accepts KIRA#482, KIRA-482,
 * KIRA 482 and KIRA # 482. Without a separator only letters followed by exactly 3 digits can be read one way: KIRA482, not ACE1234. */
static bool normalizeConnectInput(const char* raw, char* out, size_t cap)
{
    char tag[12], num[8];
    size_t t = 0, n = 0;
    bool sep = false;
    const char* p = raw;
    if (!raw) return false;
    while (*p == ' ') p++;
    for (; isAlnumChar(*p) && t + 1 < sizeof tag; p++) tag[t++] = (char) (*p >= 'a' && *p <= 'z' ? *p - 32 : *p);
    while (*p == ' ') { p++; sep = true; }
    if (*p == '#' || *p == '-') { p++; sep = true; }
    while (*p == ' ') p++;
    if (sep) {
        for (; *p >= '0' && *p <= '9' && n + 1 < sizeof num; p++) num[n++] = *p;
        while (*p == ' ') p++;
    } else {
        while (n < t && tag[t - 1 - n] >= '0' && tag[t - 1 - n] <= '9') n++;
        if (n != 3) return false;
        memcpy(num, tag + t - n, n);
        t -= n;
    }
    if (*p != 0 || t < 2 || t > 6 || n < 3 || n > 4) return false;
    return snprintf(out, cap, "%.*s#%.*s", (int) t, tag, (int) n, num) < (int) cap;
}

static bool placeDirectCall(const char* code)
{
    if (!code || !code[0]) return false;
    if (gmOnline_HubLaunch(HUB_LAUNCH_CALL, code)) { callBegin(code); return true; }
    dlgMessage("THE CALL COULDN'T BE PLACED.", "CHECK THE CODE AND TRY AGAIN.");
    return false;
}

/* the menu cursor: up/down with wrap and the stock move sound */
static void menuNav(int* sel, int n, u32 in)
{
    if (n <= 0) return;
    if (in & MenuInput_Up) { *sel = (*sel + n - 1) % n; sfxMove(); }
    if (in & MenuInput_Down) { *sel = (*sel + 1) % n; sfxMove(); }
}
static void scrollFix(int* top, int sel, int vis, int n)
{
    if (sel < *top) *top = sel;
    if (sel >= *top + vis) *top = sel - vis + 1;
    if (*top > n - vis) *top = n - vis;
    if (*top < 0) *top = 0;
}

/* Lists of players are re-sorted and replaced by the polls. `shown` is the connect code of the row that was highlighted in the last picture: the cursor
 * goes with that player, and a press for one who is no longer on screen does nothing. */
static void keepPlayer(int* sel, const char* shown, const char* const* codes, int n, u32* in)
{
    int i;
    if (!shown[0]) return;
    for (i = 0; i < n; i++) {
        if (!strcmp(codes[i], shown)) { *sel = i; return; }
    }
    *in &= ~(u32) (MenuInput_Confirm | MenuInput_YButton);
}
static char hub_shown[20], dir_shown[20], fr_shown[20];

/* standard vertical menu */
static void menuDraw(const MItem* it, int n, int sel, float x, float y, float w, float h, float gap)
{
    int i;
    for (i = 0; i < n; i++) {
        float ry = y + (float) i * (h + gap);
        bool s = i == sel;
        bool has_info = it[i].info[0] != 0;
        float lscale = w <= 280.0f ? 0.48f : 0.62f; /* one size for a whole column */
        float iscale = (w <= 280.0f) ? 0.36f : 0.44f;
        GXColor lc = !it[i].enabled ? (GXColor) C_DIM : s ? (GXColor) C_DARK : (GXColor) C_GOLD;
        rowBar(x, ry, w, h, s);
        ui_text(A_LEFT, x + 14, ry + (h - lscale * 28.3f) * 0.5f + 1.3f, lscale, lc, "%s", it[i].label);
        if (has_info) {
            ui_text(A_RIGHT, x + w - 12, ry + (h - iscale * 28.3f) * 0.5f + 1.3f, iscale, s ? (GXColor) C_DARK : it[i].info_col, "%s", it[i].info);
        }
    }
}

/* ======================================================================== */
/* HUB                                                                      */
/* ======================================================================== */
static GXColor presenceColor(int p);
static const char* presenceText(int p, const char* status);

static bool hub_open;
static int hub_sel;
static int hub_pane; /* 0 = main menu, 1 = live discovery (friends & open rooms) */
static int hub_rsel;
static int hub_status_t;
static float cnt_online, cnt_inmatch, cnt_searching, cnt_rooms;

static void easeCount(float* v, int target)
{
    float d = (float) target - *v;
    *v += d * 0.12f + (d > 0 ? 0.5f : d < 0 ? -0.5f : 0);
    if ((d > 0 && *v > (float) target) || (d < 0 && *v < (float) target)) *v = (float) target;
}

static void hubEnter(void)
{
    oc_status_request();
    if (oc_account()->registered) {
        if (oc_friends()->state == OC_IDLE || oc_friends()->state == OC_ERROR) oc_friends_request();
        if (hdsvc_rooms_poll) hdsvc_rooms_poll(-1, 0, false);
        else if (oc_rooms()->state == OC_IDLE) oc_rooms_request(NULL);
    }
    hub_status_t = 0;
    hub_pane = 0;
    hub_rsel = 0;
}

static void hubFormatRoomRules(int idx, const OcRoomSummary* rm, char* out, size_t cap)
{
    char state[16] = "", tok[36] = "", hcode[20] = "";
    int rot = 0, ucf = 1, wide = 1, fs = 0, unlk = 0;
    bool items = false, full = false;
    bool has_tok = false;
    out[0] = 0;
    if (hdsvc_room_meta_get && hdsvc_room_meta_get(idx, state, sizeof state, tok, sizeof tok, hcode, sizeof hcode, &rot, &items, &full)) {
        has_tok = parseRulesToken(tok, &ucf, &wide, &fs, &unlk);
    }
    if (has_tok) {
        if (ucf) strncat(out, "UCF ", cap - strlen(out) - 1);
        if (fs) strncat(out, "FS ", cap - strlen(out) - 1);
        if (!wide) strncat(out, "4:3 ", cap - strlen(out) - 1);
        if (unlk) strncat(out, "UNLK ", cap - strlen(out) - 1);
    } else {
        if (rm->badges & OC_BADGE_UCF) strncat(out, "UCF ", cap - strlen(out) - 1);
        if (rm->badges & OC_BADGE_FROZEN) strncat(out, "FS ", cap - strlen(out) - 1);
    }
    if (items || (rm->badges & OC_BADGE_ITEMS)) strncat(out, "ITEMS ", cap - strlen(out) - 1);
    if (rm->badges & OC_BADGE_TEAMS) strncat(out, "2V2 ", cap - strlen(out) - 1);
    if (rot == OC_ROT_WINNER_STAYS) strncat(out, "WS", cap - strlen(out) - 1);
    else if (rot == OC_ROT_LOSER_ROTATES) strncat(out, "LR", cap - strlen(out) - 1);
    else if (rot == OC_ROT_FREE_QUEUE) strncat(out, "FQ", cap - strlen(out) - 1);
}

static void hubFrame(u32 in)
{
    static const char* const label[] = { "QUICK JOIN", "ROOMS", "DIRECT CONNECT", "FRIENDS", "RANKED", "LEADERBOARDS", "PROFILE", "SETTINGS" };
    static const char* const desc[] = {
        "Jump into a match. One button.",
        "Browse public rooms or make your own.",
        "Private rooms, Connect Codes, Same Wi-Fi (LAN) & Nearby ad hoc.",
        "See who is online. Join, call or invite friends.",
        "Rated best-of-three sets with stage strike.",
        "Season ladder, daily, all-time and solo boards.",
        "Your rank, record, mains and match history.",
        "Name, region, connection, input delay and more.",
    };
    static const Scr dest[] = { S_QUICK, S_ROOMS, S_DIRECT, S_FRIENDS, S_RANKED, S_BOARDS, S_PROFILE, S_SETTINGS };
    const OcStatus* st = oc_status();
    const OcFriends* fr = oc_friends();
    const OcRooms* rms = oc_rooms();
    const OcAccount* ac = oc_account();
    MItem it[8];
    int sorted_fr[OC_MAX_FRIENDS];
    int n_sorted_fr = 0, online_fr = 0;
    int top_rm[3];
    int n_top_rm = 0;
    int fr_rows = 0, rm_rows = 0, r_total = 0;
    int i;
    char buf[64];
    bool maint = st->state == OC_READY && st->maintenance;
    bool upd_req = isUpdateRequired();
    bool svc_offline = st->state == OC_ERROR && !upd_req;
    bool can_right = ac->registered && !maint && !svc_offline && !upd_req;
    Prompt pr_left[] = { { "A", "SELECT" }, { ">", "LIVE LIST" }, { "B", "BACK" } };
    Prompt pr_left_off[] = { { "A", "SELECT" }, { "B", "BACK" } };
    Prompt pr_right[] = { { "A", "JOIN/CALL" }, { "X", "ALL ROOMS" }, { "<", "MENU" } };

    /* B17: poll status/live-list every 60 s (was 20 s) and only while the hub screen is actually active. */
    if (hub_open && !want_exit && nav_n > 0 && nav[nav_n - 1] == S_HUB && kb_why == K_NONE && wait_for == W_NONE && !dlg.on && ++hub_status_t >= 60 * 60) {
        hub_status_t = 0;
        oc_status_request();
        if (ac->registered && !maint && !upd_req) {
            if (fr->state == OC_IDLE || fr->state == OC_ERROR) oc_friends_request();
            if (hdsvc_rooms_poll) hdsvc_rooms_poll(-1, 0, false);
        }
    }

    if (fr->state == OC_READY) {
        n_sorted_fr = buildSortedFriends(fr, sorted_fr, OC_MAX_FRIENDS);
        for (i = 0; i < fr->count; i++) if (fr->friends[i].presence != OC_OFFLINE) online_fr++;
    }
    if (rms->state == OC_READY) {
        for (i = 0; i < rms->count && n_top_rm < 3; i++) {
            if (rms->rows[i].compatible && rms->rows[i].joinable) top_rm[n_top_rm++] = i;
        }
        for (i = 0; i < rms->count && n_top_rm < 3; i++) {
            int j; bool seen = false;
            for (j = 0; j < n_top_rm; j++) if (top_rm[j] == i) seen = true;
            if (!seen && rms->rows[i].compatible) top_rm[n_top_rm++] = i;
        }
    }
    fr_rows = n_sorted_fr > 0 ? (n_sorted_fr < 3 ? n_sorted_fr : 3) : 1;
    rm_rows = n_top_rm > 0 ? n_top_rm : 1;
    r_total = fr_rows + rm_rows;
    if (!can_right) hub_pane = 0;
    if (hub_rsel >= r_total) hub_rsel = r_total > 0 ? r_total - 1 : 0;
    if (hub_pane == 1) {
        const char* codes[3];
        for (i = 0; i < fr_rows && n_sorted_fr > 0; i++) codes[i] = fr->friends[sorted_fr[i]].code;
        keepPlayer(&hub_rsel, hub_shown, codes, n_sorted_fr > 0 ? fr_rows : 0, &in);
    }
    hub_shown[0] = 0;

    for (i = 0; i < 8; i++) {
        bool local_ok = (i == 2 || i == 7);
        memset(&it[i], 0, sizeof it[i]);
        it[i].label = label[i]; it[i].desc = desc[i]; it[i].enabled = true; it[i].info_col = (GXColor) C_GREY;
        if (maint && !local_ok) {
            it[i].enabled = false;
            snprintf(it[i].info, sizeof it[i].info, "PAUSED");
            it[i].info_col = (GXColor) C_RED;
        } else if (upd_req && !local_ok) {
            it[i].enabled = false;
            snprintf(it[i].info, sizeof it[i].info, "UPDATE");
            it[i].info_col = (GXColor) C_RED;
        } else if (svc_offline && !local_ok) {
            it[i].enabled = false;
            snprintf(it[i].info, sizeof it[i].info, "OFFLINE");
            it[i].info_col = (GXColor) C_RED;
        } else if (!ac->registered && !local_ok) {
            snprintf(it[i].info, sizeof it[i].info, "SIGN IN");
            it[i].info_col = (GXColor) C_DIM;
        }
    }
    if (maint || svc_offline || upd_req || !ac->registered) {
        snprintf(it[2].info, sizeof it[2].info, "LOCAL");
        it[2].info_col = (GXColor) C_GREEN;
    }
    if (st->state == OC_READY && !maint && !upd_req && ac->registered) {
        int qall = st->searching_ranked + st->searching_unranked + st->searching_ffa;
        if (qall > 0) snprintf(it[0].info, sizeof it[0].info, "%d QUEUED", qall);
        snprintf(it[1].info, sizeof it[1].info, "%d PUBLIC", st->rooms_public);
        if (st->searching_ranked > 0) { snprintf(it[4].info, sizeof it[4].info, "%d IN Q", st->searching_ranked); it[4].info_col = (GXColor) C_YELLOW; }
    }
    if (fr->state == OC_READY && !maint && !upd_req && ac->registered) {
        if (fr->invite_count) { snprintf(it[3].info, sizeof it[3].info, "%d INVITE%s", fr->invite_count, fr->invite_count > 1 ? "S" : ""); it[3].info_col = (GXColor) C_YELLOW; }
        else if (online_fr) { snprintf(it[3].info, sizeof it[3].info, "%d ONLINE", online_fr); it[3].info_col = (GXColor) C_GREEN; }
    }
    snprintf(it[7].info, sizeof it[7].info, "%s", regionName(ac->region));

    if (hub_pane == 0) {
        if ((in & MenuInput_Right) && can_right) { hub_pane = 1; sfxMove(); }
        else if ((in & MenuInput_XButton) && !ac->registered && !maint && !upd_req && !svc_offline) { go(S_NAME); }
        else if (in & MenuInput_Confirm) {
            bool local_ok = (hub_sel == 2 || hub_sel == 7);
            if (!it[hub_sel].enabled) {
                if (upd_req) {
                    showUpdateRequiredModal();
                } else if (svc_offline) {
                    sfxError();
                    notice("CANNOT REACH SERVICE - USE DIRECT CONNECT FOR LAN OR NEARBY");
                    oc_status_request();
                } else {
                    sfxError();
                    notice(st->message[0] ? st->message : "SERVICE PAUSED - USE DIRECT CONNECT FOR LAN OR NEARBY");
                }
            } else if (!ac->registered && !local_ok) { go(S_NAME); }
            else if (dest[hub_sel] == S_PROFILE) { openOwnProfile(); }
            else { go(dest[hub_sel]); }
        } else if (in & MenuInput_Back) back();
        else menuNav(&hub_sel, 8, in);
    } else {
        menuNav(&hub_rsel, r_total, in);
        if (in & (MenuInput_Left | MenuInput_Back)) { hub_pane = 0; sfxMove(); }
        else if (in & MenuInput_XButton) { go(S_ROOMS); }
        else if (in & MenuInput_Confirm) {
            if (hub_rsel < fr_rows) {
                if (n_sorted_fr == 0) { go(S_FRIENDS); }
                else {
                    const OcFriend* fx = &fr->friends[sorted_fr[hub_rsel]];
                    if (fx->room[0]) { oc_room_join(fx->room, false); startWait(W_JOIN, "JOINING THEIR ROOM"); }
                    else if (fx->presence != OC_OFFLINE) { placeDirectCall(fx->code); }
                    else { openPlayerProfile(fx->code); }
                }
            } else {
                int ri = hub_rsel - fr_rows;
                if (n_top_rm == 0) { go(S_CREATE); }
                else {
                    const OcRoomSummary* rm = &rms->rows[top_rm[ri]];
                    if (rm->compatible && rm->joinable) { oc_room_join(rm->code, false); startWait(W_JOIN, "JOINING THE ROOM"); }
                    else { go(S_ROOMS); }
                }
            }
        }
    }

    snprintf(buf, sizeof buf, "%s", ac->registered ? ac->code : "OFFLINE / LOCAL");
    chromeHeader("ONLINE", buf);

    /* Top LIVE NOW banner */
    ui_panel(32, 66, 576, 28, 7, 1, RGBA(0x06, 0x0C, 0x2C, 0xE0), (maint || svc_offline || upd_req) ? (GXColor) C_RED : (GXColor) RGBA(0xF7, 0x94, 0x1D, 0xD0));
    if (upd_req) {
        ui_disc(46, 80, 5, C_RED);
        ui_text(A_LEFT, 58, 73, 0.42f, C_RED, "UPDATE REQUIRED");
        ui_text(A_LEFT, 224, 74, 0.36f, C_GREY, "UPDATE MELEE HD FOR ONLINE - LAN / NEARBY READY");
    } else if (st->state == OC_READY) {
        easeCount(&cnt_online, st->online); easeCount(&cnt_inmatch, st->in_match);
        easeCount(&cnt_searching, st->searching_ranked + st->searching_unranked + st->searching_ffa);
        easeCount(&cnt_rooms, st->rooms_public);   /* rooms anyone can join: what the list shows (rooms_open also counts private and matchmade ones) */
        if (maint) {
            ui_disc(46, 80, 5, C_RED);
            ui_text(A_LEFT, 58, 73, 0.42f, C_RED, "MAINTENANCE");
            ui_text(A_LEFT, 186, 73, 0.40f, C_WHITE, "DIRECT CONNECT (LAN / NEARBY) STILL WORKS");
        } else {
            ui_disc(46, 80, 5, C_GREEN);
            ui_text(A_LEFT, 58, 73, 0.42f, C_ORANGE, "LIVE");
            ui_text(A_LEFT, 108, 74, 0.40f, C_WHITE, "%d ONLINE", (int) cnt_online);
            ui_text(A_LEFT, 208, 74, 0.40f, C_GOLD, "%d SEARCHING", (int) cnt_searching);
            ui_text(A_LEFT, 350, 74, 0.40f, C_CYAN, "%d IN MATCH", (int) cnt_inmatch);
            ui_text(A_RIGHT, 598, 74, 0.40f, C_GREEN, "%d PUBLIC ROOM%s", (int) cnt_rooms, (int) cnt_rooms == 1 ? "" : "S");
        }
    } else if (svc_offline) {
        const char* err = oc_error();
        const char* reason = (err && err[0]) ? err : "CANNOT REACH SERVICE - LAN / NEARBY READY";
        float avail = 446.0f, sc = 0.38f, need = (float) strlen(reason) * 20.0f * sc;
        if (need > avail) sc = sc * avail / need;
        if (sc < 0.28f) sc = 0.28f;
        ui_disc(46, 80, 5, C_RED);
        ui_text(A_LEFT, 58, 73, 0.42f, C_RED, "OFFLINE");
        ui_text(A_LEFT, 146, 74, sc, C_GREY, "%.78s", reason);
    } else {
        spinner(48, 80, 6);
        ui_text(A_LEFT, 66, 73, 0.42f, C_GREY, "CHECKING ONLINE SERVICE...");
    }

    /* Left main menu */
    menuDraw(it, 8, hub_pane == 0 ? hub_sel : -1, 32, 100, 254, 34, 5);

    /* Right live discovery panel */
    if (!ac->registered) {
        infoPanel(296, 100, 308, 312);
        ui_text(A_CENTER, 450, 120, 0.52f, C_ORANGE, "MELEE HD ONLINE");
        ui_rect(316, 148, 268, 2, RGBA(0xF7, 0x94, 0x1D, 0x90));
        ui_text(A_CENTER, 450, 166, 0.44f, C_WHITE, "NO ONLINE NAME YET");
        ui_text(A_CENTER, 450, 192, 0.38f, C_GREY, "REGISTER A FREE NAME TO PLAY");
        ui_text(A_CENTER, 450, 210, 0.38f, C_GREY, "RANKED, ROOMS & FRIENDS ONLINE.");
        if (!maint && !svc_offline && !upd_req) {
            ui_panel(316, 238, 268, 34, 6, 1, RGBA(0xF7, 0x94, 0x1D, 0xE0), C_GOLD);
            ui_text(A_CENTER, 450, 250, 0.42f, C_INK, "PRESS %s TO SIGN IN", vitaBtnName("X"));
        } else if (svc_offline) {
            ui_text(A_CENTER, 450, 242, 0.38f, C_RED, "CANNOT REACH SERVICE");
            ui_text(A_CENTER, 450, 262, 0.32f, C_GREY, "%.36s", oc_error());
        }
        ui_rect(316, 294, 268, 1, RGBA(0x58, 0x78, 0xC8, 0xA0));
        ui_text(A_CENTER, 450, 310, 0.44f, C_GREEN, "LOCAL PLAY NEEDS NO ACCOUNT");
        ui_text(A_CENTER, 450, 334, 0.38f, C_GREY, "SELECT DIRECT CONNECT FOR");
        ui_text(A_CENTER, 450, 352, 0.38f, C_GREY, "SAME WI-FI (LAN) OR NEARBY.");
        if (st->state == OC_READY && !maint) {
            ui_text(A_CENTER, 450, 384, 0.36f, C_DIM, "%d SEARCHING  -  %d PUBLIC ROOMS", st->searching_ranked + st->searching_unranked + st->searching_ffa, st->rooms_public);
        }
    } else {
        /* Top half: ONLINE FRIENDS */
        infoPanel(296, 100, 308, 152);
        ui_text(A_LEFT, 310, 107, 0.40f, C_ORANGE, "ONLINE FRIENDS (%d)", online_fr);
        if (hub_pane == 1) ui_text(A_RIGHT, 594, 107, 0.34f, C_YELLOW, "%s: JOIN/CALL", vitaBtnName("A"));
        else ui_text(A_RIGHT, 594, 107, 0.34f, C_DIM, "RIGHT: FOCUS");
        if (fr->state == OC_LOADING || fr->state == OC_IDLE) {
            spinner(450, 182, 14);
        } else if (n_sorted_fr == 0) {
            bool s = hub_pane == 1 && hub_rsel == 0;
            rowBar(308, 148, 284, 34, s);
            ui_text(A_CENTER, 450, 157, 0.42f, s ? (GXColor) C_DARK : (GXColor) C_GREY, "NO FRIENDS YET - ADD ONE");
        } else {
            for (i = 0; i < fr_rows; i++) {
                const OcFriend* fx = &fr->friends[sorted_fr[i]];
                float y = 128 + (float) i * 39;
                bool s = hub_pane == 1 && hub_rsel == i;
                bool joinable = fx->room[0] != 0;
                if (s) snprintf(hub_shown, sizeof hub_shown, "%s", fx->code);
                rowBar(308, y, 284, 34, s);
                ui_disc(320, y + 17, 5, presenceColor(fx->presence));
                ui_text(A_LEFT, 332, y + 3, 0.46f, s ? (GXColor) C_DARK : (GXColor) C_WHITE, "%.10s", fx->name);
                ui_text(A_LEFT, 332, y + 19, 0.31f, s ? (GXColor) C_DARK : (joinable ? (GXColor) C_GREEN : presenceColor(fx->presence)),
                        "%.32s", joinable ? "OPEN ROOM" : presenceText(fx->presence, fx->status));
                if (joinable) {
                    ui_text(A_RIGHT, 584, y + 9, 0.42f, s ? (GXColor) C_DARK : (GXColor) C_GREEN, "JOIN");
                } else if (fx->presence != OC_OFFLINE) {
                    ui_text(A_RIGHT, 584, y + 9, 0.42f, s ? (GXColor) C_DARK : (GXColor) C_CYAN, "CALL");
                } else {
                    ui_text(A_RIGHT, 584, y + 10, 0.34f, s ? (GXColor) C_DARK : (GXColor) C_DIM, "OFFLINE");
                }
            }
        }

        /* Bottom half: OPEN ROOMS */
        infoPanel(296, 258, 308, 154);
        ui_text(A_LEFT, 310, 265, 0.40f, C_ORANGE, "OPEN ROOMS (%d)", rms->state == OC_READY ? rms->total : (st->state == OC_READY ? st->rooms_public : 0));
        ui_text(A_RIGHT, 594, 265, 0.34f, C_DIM, "%s: BROWSE ALL", vitaBtnName("X"));
        if (rms->state == OC_LOADING || rms->state == OC_IDLE) {
            spinner(450, 340, 14);
        } else if (n_top_rm == 0) {
            bool s = hub_pane == 1 && hub_rsel == fr_rows;
            rowBar(308, 308, 284, 34, s);
            ui_text(A_CENTER, 450, 317, 0.42f, s ? (GXColor) C_DARK : (GXColor) C_GREY, "NO OPEN ROOMS - CREATE ONE");
        } else {
            for (i = 0; i < rm_rows; i++) {
                int ridx = top_rm[i];
                const OcRoomSummary* rm = &rms->rows[ridx];
                float y = 286 + (float) i * 39;
                bool s = hub_pane == 1 && hub_rsel == fr_rows + i;
                char rstr[36];
                hubFormatRoomRules(ridx, rm, rstr, sizeof rstr);
                rowBar(308, y, 284, 34, s);
                ui_text(A_LEFT, 316, y + 3, 0.44f, s ? (GXColor) C_DARK : (GXColor) C_GOLD, "%.11s", rm->name);
                ui_text(A_LEFT, 316, y + 19, 0.30f, s ? (GXColor) C_DARK : (GXColor) C_DIM, "%.8s  %s  %.14s", rm->host, modeName(rm->mode), rstr);
                ui_text(A_RIGHT, 536, y + 9, 0.40f, s ? (GXColor) C_DARK : (GXColor) C_WHITE, "%d/%d", rm->players, rm->max_players);
                ui_text(A_RIGHT, 584, y + 9, 0.40f, s ? (GXColor) C_DARK : (rm->joinable ? (GXColor) C_GREEN : (GXColor) C_RED), rm->joinable ? "JOIN" : "FULL");
            }
        }
    }

    {
        const char* foot = desc[hub_sel];
        if (hub_pane == 1) {
            if (hub_rsel < fr_rows) foot = n_sorted_fr > 0 ? "Press Confirm to Join their room or place a Direct Call." : "Open Friends to add players by Connect Code.";
            else foot = n_top_rm > 0 ? "Press Confirm to jump straight into this public room." : "No open rooms right now. Press Confirm to create one.";
        }
        if (hub_pane == 1) chromeFooter(foot, pr_right, 3);
        else if (can_right) chromeFooter(foot, pr_left, 3);
        else chromeFooter(foot, pr_left_off, 2);
    }
}

/* ======================================================================== */
/* QUICK JOIN + SEARCH                                                      */
/* ======================================================================== */
static int quick_sel;
static int search_kind;     /* OcQueueMode, or 100 = open room */
static int search_phase;    /* 0 queued, 1 found (hold), */
static int search_found_t;
static bool search_ranked_flow;

static void quickEnter(void) { oc_status_request(); }

static void startSearch(int mode, bool ranked)
{
    if (gameplayModsActive()) {
        sfxError();
        notice(k_gameplay_mod_notice);
        return;
    }
    search_kind = mode;
    search_ranked_flow = ranked;
    search_phase = 0;
    search_found_t = 0;
    oc_queue_start(mode);
    go(S_SEARCH);
}

static void quickFrame(u32 in)
{
    static const char* const label[] = { "UNRANKED 1V1", "CASUAL FFA", "OPEN ROOM" };
    static const char* const desc[] = {
        "Skill matched 1v1. Competitive rules, stocks, no items.",
        "Fast 2-4 player free for all. Items and all stages.",
        "Drop into the best open public room for you.",
    };
    const OcStatus* st = oc_status();
    MItem it[3];
    Prompt pr[] = { { "A", "SELECT" }, { "B", "BACK" } };
    int i;
    for (i = 0; i < 3; i++) { memset(&it[i], 0, sizeof it[i]); it[i].label = label[i]; it[i].enabled = true; it[i].info_col = (GXColor) C_GREY; }
    if (st->state == OC_READY) {
        snprintf(it[0].info, sizeof it[0].info, "%d SEARCHING", st->searching_unranked);
        snprintf(it[1].info, sizeof it[1].info, "%d SEARCHING", st->searching_ffa);
        snprintf(it[2].info, sizeof it[2].info, "%d PUBLIC", st->rooms_public);
    }
    if (gameplayModsActive()) {
        for (i = 0; i < 3; i++) {
            snprintf(it[i].info, sizeof it[i].info, "MODS ACTIVE");
            it[i].info_col = (GXColor) C_YELLOW;
        }
    }
    if (wait_for == W_QUICKROOM) goto draw;
    if (in & MenuInput_Confirm) {
        if (quick_sel == 2) {
            if (gameplayModsActive()) { sfxError(); notice(k_gameplay_mod_notice); }
            else { oc_room_quick(-1); startWait(W_QUICKROOM, "FINDING A ROOM"); }
        } else {
            startSearch(quick_sel == 0 ? OC_Q_UNRANKED : OC_Q_FFA, false);
        }
    } else if (in & MenuInput_Back) back();
    menuNav(&quick_sel, 3, in);
draw:
    chromeHeader("QUICK JOIN", oc_account()->code);
    menuDraw(it, 3, quick_sel, 120, 110, 400, 56, 12);
    ui_text(A_CENTER, 320, 330, 0.46f, C_GREY, "RULES  4 STOCKS   8 MIN   NO ITEMS   UCF ON");
    ui_text(A_CENTER, 320, 352, 0.40f, C_DIM, "CASUAL FFA AND OPEN ROOMS USE THE ROOM'S OWN RULES");
    chromeFooter(desc[quick_sel], pr, 2);
}

static int ranked_launched_game;   /* the game number of the ranked set that was launched last */
static char ranked_launched_match[32]; /* B19: match_id of the launched game so a replayed game (new match_id, same game) launches cleanly */

static void searchFrame(u32 in)
{
    const OcQueue* q = oc_queue();
    char buf[48];
    Prompt pr[] = { { "B", "CANCEL" } };
    Prompt pr_back[] = { { "B", "BACK" } };
    Prompt pr_retry[] = { { "A", "RETRY" }, { "B", "BACK" } };
    Prompt pr_again[] = { { "A", "SEARCH AGAIN" }, { "B", "BACK" } };
    Prompt pr2[] = { { "A", "CONTINUE" } };
    const char* title = search_kind == OC_Q_RANKED ? "RANKED" : search_kind == OC_Q_FFA ? "CASUAL FFA" : "UNRANKED 1V1";
    int secs = q->waited_sec;

    chromeHeader(title, oc_account()->code);
    infoPanel(110, 100, 420, 270);
    if (q->matched) {
        search_phase = 1;
        search_found_t++;
        ui_text(A_CENTER, 320, 130, 0.5f, C_ORANGE, "MATCH FOUND");
        if (search_kind == OC_Q_FFA) ui_text(A_CENTER, 320, 176, 1.0f, C_WHITE, "FFA ROOM READY");
        else ui_text(A_CENTER, 320, 176, 1.0f, C_WHITE, "%s", q->opponent);
        ui_text(A_CENTER, 320, 236, 0.5f, C_GREY, search_kind == OC_Q_RANKED ? "BEST OF 3. STAGE STRIKE NEXT." : "CONNECTING...");
        ui_disc(320, 300, 5 + (float) (search_found_t % 20) * 0.4f, RGBA(0xFF, 0xD2, 0x50, 0xFF));
        chromeFooter(NULL, pr2, 0);
        if (search_found_t > 100 || (in & MenuInput_Confirm)) {
            if (search_kind == OC_Q_RANKED) {
                ranked_launched_game = 0;
                ranked_launched_match[0] = 0;
                oc_queue_cancel(); nav_n--; go(S_STRIKE);
            } else {
                /* both sides launch from "matched" (the room is made with both in it); the hub hands over to the connection screen after this frame */
                if (!gmOnline_HubLaunch(search_kind == OC_Q_FFA ? HUB_LAUNCH_FFA : HUB_LAUNCH_UNRANKED, NULL)) {
                    oc_queue_cancel();
                    if (gameplayModsActive()) {
                        notice(k_gameplay_mod_notice);
                        dlgMessage("GAMEPLAY / STAGE MODS ACTIVE.", "REMOVE THEM FROM MODS/ FOR RANKED & QUICK JOIN.");
                    } else {
                        dlgMessage("THE MATCH COULDN'T START.", "TRY AGAIN IN A MOMENT.");
                    }
                    goHub();
                } else {
                    oc_queue_cancel();
                }
            }
        }
        return;
    }
    if (q->cooldown_sec > 0) {
        ui_text(A_CENTER, 320, 190, 0.7f, C_RED, "QUEUE COOLDOWN");
        ui_text(A_CENTER, 320, 240, 0.5f, C_GREY, "TRY AGAIN IN %d:%02d", q->cooldown_sec / 60, q->cooldown_sec % 60);
        chromeFooter(NULL, pr_back, 1);
    } else if (q->state == OC_ERROR) {
        char l1[96], l2[96];
        wrapTwoLines(oc_error(), 38, l1, sizeof l1, l2, sizeof l2);
        ui_text(A_CENTER, 320, 158, 0.62f, C_RED, "SEARCH FAILED");
        ui_text(A_CENTER, 320, 210, 0.40f, C_WHITE, "%s", l1);
        if (l2[0]) ui_text(A_CENTER, 320, 234, 0.40f, C_WHITE, "%s", l2);
        ui_text(A_CENTER, 320, 286, 0.42f, C_GOLD, "PRESS %s TO RETRY", vitaBtnName("A"));
        chromeFooter(NULL, pr_retry, 2);
        if (in & MenuInput_Confirm) {
            if (gameplayModsActive()) { sfxError(); notice(k_gameplay_mod_notice); }
            else { oc_queue_start(search_kind); sfxForward(); }
        }
    } else if (q->state == OC_IDLE) {
        ui_text(A_CENTER, 320, 178, 0.62f, C_ORANGE, "SEARCH ENDED");
        ui_text(A_CENTER, 320, 232, 0.42f, C_WHITE, "SEARCH ENDED - PRESS %s TO SEARCH AGAIN", vitaBtnName("A"));
        chromeFooter(NULL, pr_again, 2);
        if (in & MenuInput_Confirm) {
            if (gameplayModsActive()) { sfxError(); notice(k_gameplay_mod_notice); }
            else { oc_queue_start(search_kind); sfxForward(); }
        }
    } else {
        const OcStatus* st = oc_status();
        ui_text(A_CENTER, 320, 124, 0.5f, C_ORANGE, "SEARCHING");
        spinner(320, 200, 26);
        snprintf(buf, sizeof buf, "%d:%02d", secs / 60, secs % 60);
        ui_text(A_CENTER, 320, 246, 1.0f, C_WHITE, "%s", buf);
        ui_text(A_CENTER, 320, 294, 0.46f, C_GREY, "%d %s SEARCHING", q->searching, q->searching == 1 ? "PLAYER" : "PLAYERS");
        ui_text(A_CENTER, 320, 318, 0.4f, q->widened ? (GXColor) C_YELLOW : (GXColor) C_DIM, q->widened ? "SEARCHING ALL REGIONS" : "NEARBY REGIONS FIRST");
        if (st && st->state == OC_READY) {
            int o1 = search_kind == OC_Q_RANKED ? st->searching_unranked : st->searching_ranked;
            const char* n1 = search_kind == OC_Q_RANKED ? "UNRANKED" : "RANKED";
            int o2 = search_kind == OC_Q_FFA ? st->searching_unranked : st->searching_ffa;
            const char* n2 = search_kind == OC_Q_FFA ? "UNRANKED" : "FFA";
            if (o1 > 0 || o2 > 0) {
                ui_text(A_CENTER, 320, 342, 0.36f, C_CYAN, "OTHER QUEUES: %s %d  -  %s %d", n1, o1, n2, o2);
            }
        }
        chromeFooter(search_kind == OC_Q_RANKED ? "Ranked sets are rated. Leaving after a match is found counts as a dodge." : NULL, pr, 1);
    }
    if (in & MenuInput_Back) { oc_queue_cancel(); back(); }
}

#endif
/* Part 3: rooms, create room, room lobby, direct connect. */
#ifdef TARGET_PC

/* ======================================================================== */
/* ROOMS                                                                    */
/* ======================================================================== */
static int rooms_sel, rooms_top, rooms_refresh_t;
static char rooms_sel_code[8];
static OcRoomFilter rooms_filter = { -1, 0, false };

static void roomsEnter(void)
{
    rooms_sel = rooms_top = 0;
    rooms_refresh_t = 0;
    rooms_sel_code[0] = 0;
    oc_rooms_request(&rooms_filter);
}

static void roomsFrame(u32 in)
{
    const OcRooms* r = oc_rooms();
    Prompt pr[] = { { "A", "JOIN" }, { "X", "CREATE" }, { "L/R", "FILTER" }, { "B", "BACK" } };
    Prompt pr_err[] = { { "A", "RETRY" }, { "B", "BACK" } };
    char buf[48], foot[96] = "";
    int i, vis = 7;
    const float row_h = 36, y0 = 126;
    bool sel_vanished = false;

    if (++rooms_refresh_t >= 60 * 9) {
        rooms_refresh_t = 0;
        if (hdsvc_rooms_poll) hdsvc_rooms_poll(rooms_filter.mode, rooms_filter.region, rooms_filter.open_only);
        else if (r->state != OC_LOADING) oc_rooms_request(&rooms_filter);
    }
    if (r->state == OC_READY && r->count > 0) {
        /* C56: follow the selected room by code across background refreshes so a resort never joins the wrong room. */
        if (rooms_sel_code[0] != '\0') {
            int found = -1;
            for (i = 0; i < r->count; i++) {
                if (strcmp(r->rows[i].code, rooms_sel_code) == 0) { found = i; break; }
            }
            if (found >= 0) rooms_sel = found;
            else sel_vanished = true;
        }
        if (rooms_sel >= r->count) rooms_sel = r->count - 1;
        menuNav(&rooms_sel, r->count, in);
        scrollFix(&rooms_top, rooms_sel, vis, r->count);
        if (!sel_vanished || (in & (MenuInput_Up | MenuInput_Down))) {
            snprintf(rooms_sel_code, sizeof rooms_sel_code, "%s", r->rows[rooms_sel].code);
            if (in & (MenuInput_Up | MenuInput_Down)) sel_vanished = false;
        }
    } else if (r->state == OC_READY && r->count == 0) {
        rooms_sel = rooms_top = 0;
        rooms_sel_code[0] = 0;
    }
    if (in & (MenuInput_LTrigger | MenuInput_RTrigger)) {
        rooms_filter.mode += (in & MenuInput_RTrigger) ? 1 : -1;
        if (rooms_filter.mode >= OC_MODES) rooms_filter.mode = -1;
        if (rooms_filter.mode < -1) rooms_filter.mode = OC_MODES - 1;
        sfxMove();
        roomsEnter();
    }
    if (in & MenuInput_StartButton) { sfxForward(); roomsEnter(); }
    if (in & MenuInput_XButton) go(S_CREATE);
    else if (in & MenuInput_Back) back();
    else if ((in & MenuInput_Confirm) && r->state == OC_ERROR) {
        sfxForward();
        roomsEnter();
    } else if ((in & MenuInput_Confirm) && r->state == OC_READY && r->count > 0) {
        if (sel_vanished) {
            snprintf(rooms_sel_code, sizeof rooms_sel_code, "%s", r->rows[rooms_sel].code);
            sfxError();
            notice("THAT ROOM IS NO LONGER AVAILABLE");
        } else {
            const OcRoomSummary* rm = &r->rows[rooms_sel];
            if (!rm->compatible) { dlgMessage("THAT ROOM RUNS A DIFFERENT VERSION.", "UPDATE BOTH CONSOLES TO PLAY."); }
            else if (!rm->joinable) { dlgMessage("THAT ROOM IS FULL OR IN GAME.", "PICK ANOTHER ROOM OR CREATE ONE."); }
            else { oc_room_join(rm->code, false); startWait(W_JOIN, "JOINING THE ROOM"); }
        }
    }

    chromeHeader("ROOMS", oc_account()->code);
    /* filter chips */
    ui_text(A_LEFT, SCR_L, 76, 0.42f, C_GREY, "MODE");
    ui_text(A_LEFT, SCR_L + 46, 76, 0.42f, C_GOLD, "%s", rooms_filter.mode < 0 ? "ALL" : modeName(rooms_filter.mode));
    ui_text(A_LEFT, 190, 76, 0.36f, C_DIM, "FROM %s  -  AUTO REFRESH", regionName(oc_account()->region));
    ui_text(A_RIGHT, SCR_R, 76, 0.42f, C_GREY, "%d ROOMS", r->state == OC_READY ? r->total : 0);
    infoPanel(SCR_L - 8, 98, SCR_W + 16, 318);
    ui_text(A_LEFT, SCR_L + 8, 106, 0.38f, C_DIM, "ROOM");
    ui_text(A_LEFT, 222, 106, 0.38f, C_DIM, "MODE");
    ui_text(A_LEFT, 308, 106, 0.38f, C_DIM, "PLAYERS");
    ui_text(A_LEFT, 386, 106, 0.38f, C_DIM, "RULES");
    ui_text(A_RIGHT, SCR_R - 8, 106, 0.38f, C_DIM, "PING");

    if (r->state == OC_LOADING || r->state == OC_IDLE) {
        spinner(320, 250, 20);
    } else if (r->state == OC_ERROR) {
        char l1[96], l2[96];
        wrapTwoLines(oc_error(), 46, l1, sizeof l1, l2, sizeof l2);
        ui_text(A_CENTER, 320, 206, 0.52f, C_RED, "COULDN'T LOAD THE ROOMS");
        ui_text(A_CENTER, 320, 238, 0.38f, C_GREY, "%s", l1);
        if (l2[0]) ui_text(A_CENTER, 320, 258, 0.38f, C_GREY, "%s", l2);
        ui_text(A_CENTER, 320, 290, 0.42f, C_GOLD, "PRESS %s TO RETRY", vitaBtnName("A"));
    } else if (r->count == 0) {
        ui_text(A_CENTER, 320, 214, 0.6f, C_WHITE, "NO OPEN ROOMS");
        ui_text(A_CENTER, 320, 246, 0.44f, C_GREY, "BE THE FIRST. PRESS %s TO CREATE ONE.", vitaBtnName("X"));
    } else {
        for (i = 0; i < vis && rooms_top + i < r->count; i++) {
            int idx = rooms_top + i;
            const OcRoomSummary* rm = &r->rows[idx];
            float y = y0 + (float) i * (row_h + 4);
            bool s = idx == rooms_sel;
            char ststr[16] = "", tok[36] = "", hcode[20] = "", rstr[40];
            int rot = 0;
            bool items = false, full = rm->players >= rm->max_players;
            bool live = false;
            GXColor c = s ? (GXColor) C_DARK : !rm->compatible ? (GXColor) C_DIM : rm->joinable ? (GXColor) C_GOLD : (GXColor) C_GREY;
            GXColor c2 = s ? (GXColor) C_DARK : (GXColor) C_WHITE;
            if (hdsvc_room_meta_get) hdsvc_room_meta_get(idx, ststr, sizeof ststr, tok, sizeof tok, hcode, sizeof hcode, &rot, &items, &full);
            live = strcmp(ststr, "started") == 0;
            hubFormatRoomRules(idx, rm, rstr, sizeof rstr);
            rowBar(SCR_L, y, SCR_W, row_h, s);
            ui_text(A_LEFT, SCR_L + 8, y + 4, 0.48f, c, "%.13s", rm->name);
            ui_text(A_LEFT, SCR_L + 8, y + 23, 0.30f, s ? (GXColor) C_DARK : (GXColor) C_DIM, "%.10s  %s%s", rm->host, regionName(rm->region), live ? "  LIVE" : "");
            ui_text(A_LEFT, 222, y + 11, 0.41f, c2, "%s", modeName(rm->mode));
            snprintf(buf, sizeof buf, "%d/%d", rm->players, rm->max_players);
            ui_text(A_LEFT, 308, y + 10, 0.44f, full ? (s ? (GXColor) C_DARK : (GXColor) C_RED) : live ? (s ? (GXColor) C_DARK : (GXColor) C_ORANGE) : c2,
                    "%s", full ? "FULL" : buf);
            if (!rm->compatible) ui_text(A_LEFT, 386, y + 11, 0.38f, s ? (GXColor) C_DARK : (GXColor) C_RED, "OTHER VERSION");
            else ui_text(A_LEFT, 386, y + 11, 0.35f, s ? (GXColor) C_DARK : (GXColor) C_GREY, "%.18s", rstr);
            if (rm->ping_ms >= 0) ui_text(A_RIGHT, SCR_R - 8, y + 10, 0.44f, s ? (GXColor) C_DARK : pingColor(rm->ping_ms), "%d MS", rm->ping_ms);
            else ui_text(A_RIGHT, SCR_R - 8, y + 10, 0.44f, s ? (GXColor) C_DARK : (GXColor) C_DIM, "--");
            if (s) {
                snprintf(foot, sizeof foot, "HOST: %s%s%s  -  %s  -  %s",
                         rm->host, hcode[0] ? " (" : "", hcode[0] ? hcode : "",
                         live ? "IN GAME" : full ? "FULL" : "OPEN",
                         rstr[0] ? rstr : "STANDARD RULES");
                if (hcode[0]) {
                    snprintf(foot, sizeof foot, "HOST: %s (%s)  %s  %s", rm->host, hcode, live ? "IN GAME" : full ? "FULL" : "OPEN", rstr);
                }
            }
        }
        if (r->count > vis) {
            float th = 280.0f * (float) vis / (float) r->count;
            float ty = 126.0f + (280.0f - th) * (float) rooms_top / (float) (r->count - vis);
            ui_rect(SCR_R + 6, 126, 3, 280, RGBA(0x30, 0x40, 0x80, 0x90));
            ui_rect(SCR_R + 6, ty, 3, th, C_ORANGE);
        }
    }
    if (r->state == OC_ERROR) chromeFooter(NULL, pr_err, 2);
    else chromeFooter(foot[0] ? foot : NULL, pr, 4);
}

/* ======================================================================== */
/* CREATE ROOM                                                              */
/* ======================================================================== */
static OcRoomCreate cr;
static bool cr_edit, cr_edit_req; /* the host changes the settings of the room (L at the room lobby) */
static int cr_sel;
static int cr_preset;
static const char* const cr_presets[] = { "FRIENDLIES", "HANDWARMERS", "1V1 COMP", "CASUAL FFA", "WINNER STAYS", "DOUBLES", "CUSTOM NAME" };
static char cr_custom[24];
static const char* const rotation_name[] = { "NONE", "WINNER STAYS", "LOSER ROTATES", "FREE QUEUE" };
static const char* const vis_name[] = { "PUBLIC", "PRIVATE (CODE)", "FRIENDS ONLY" };
static const char* const rules_name[] = { "COMPETITIVE", "CASUAL", "2V2 TEAMS", "CUSTOM" };

static void createEnter(void)
{
    memset(&cr, 0, sizeof cr);
    cr.visibility = OC_PUBLIC; cr.mode = OC_MODE_1V1; cr.max_players = 2; cr.max_spectators = 0;
    cr.ruleset = 0; cr.badges = OC_BADGE_UCF | OC_BADGE_FROZEN | OC_BADGE_STOCKS;
    cr_sel = 0; cr_preset = 0; cr_custom[0] = 0;
    cr_edit = false;
    if (cr_edit_req) {
        const OcRoomView* rv = oc_room();
        cr_edit_req = false;
        cr_edit = true;
        cr.visibility = rv->visibility; cr.mode = rv->mode; cr.max_players = rv->max_players; cr.max_spectators = 0;
        cr.rotation = rv->rotation; cr.badges = rv->badges;
        if (strncmp(rv->ruleset_token, "competitive", 11) == 0) cr.ruleset = 0;
        else if (strncmp(rv->ruleset_token, "casual", 6) == 0) cr.ruleset = 1;
        else if (strncmp(rv->ruleset_token, "teams", 5) == 0) cr.ruleset = 2;
        else cr.ruleset = 3;
        cr_preset = 6;
        snprintf(cr_custom, sizeof cr_custom, "%.20s", rv->name);
    }
}

static void crApplyRules(void)
{
    if (cr.ruleset == 0) { cr.mode = OC_MODE_1V1; cr.max_players = 2; cr.badges = OC_BADGE_UCF | OC_BADGE_FROZEN | OC_BADGE_STOCKS; }
    else if (cr.ruleset == 1) { cr.mode = OC_MODE_FFA; cr.max_players = 4; cr.badges = OC_BADGE_ITEMS; }
    else if (cr.ruleset == 2) { cr.mode = OC_MODE_TEAMS; cr.max_players = 4; cr.badges = OC_BADGE_TEAMS | OC_BADGE_STOCKS; }
    if (cr.max_players < 3) cr.rotation = OC_ROT_NONE;
}

static void crSyncModePlayers(bool mode_changed)
{
    if (mode_changed) {
        if (cr.mode == OC_MODE_1V1) { cr.max_players = 2; cr.badges &= ~OC_BADGE_TEAMS; }
        else if (cr.mode == OC_MODE_TEAMS) { cr.max_players = 4; cr.badges |= OC_BADGE_TEAMS; }
        else if (cr.mode == OC_MODE_TRAINING) { cr.max_players = 2; cr.badges &= ~OC_BADGE_TEAMS; }
        else { if (cr.max_players < 3) cr.max_players = 4; cr.badges &= ~OC_BADGE_TEAMS; }
    } else {
        if (cr.max_players == 2) {
            if (cr.mode == OC_MODE_TEAMS || cr.mode == OC_MODE_FFA) cr.mode = OC_MODE_1V1;
            cr.badges &= ~OC_BADGE_TEAMS;
        } else if (cr.max_players == 3) {
            if (cr.mode == OC_MODE_1V1 || cr.mode == OC_MODE_TEAMS || cr.mode == OC_MODE_TRAINING) cr.mode = OC_MODE_FFA;
            cr.badges &= ~OC_BADGE_TEAMS;
        } else {
            if (cr.mode == OC_MODE_1V1 || cr.mode == OC_MODE_TRAINING) cr.mode = OC_MODE_FFA;
        }
    }
    if (cr.max_players < 3) cr.rotation = OC_ROT_NONE;
    cr.ruleset = 3;
}

static void createFrame(u32 in)
{
    /* B16: spectators disabled in UI for v1.0 (cr.max_spectators always 0). */
    static const char* const label_edit[] = { "ROOM NAME", "VISIBILITY", "RULES", "MODE", "PLAYERS", "ROTATION", "SAVE SETTINGS" };
    static const char* const label_new[] = { "ROOM NAME", "VISIBILITY", "RULES", "MODE", "PLAYERS", "ROTATION", "CREATE ROOM" };
    const char* const* label = cr_edit ? label_edit : label_new;
    static const char* const desc[] = {
        "Pick a name. Choose CUSTOM NAME to type one.",
        "Public rooms are listed. Private rooms need the code.",
        "Competitive 1v1 (UCF + Frozen Stadium), casual FFA, 2v2 teams or custom.",
        "Match mode: 1V1 (2P), FFA (2-4P), TEAMS (4P), TRAINING or TOURNEY.",
        "How many fighters (2 to 4). Mode adjusts automatically.",
        "For 3-4 player rooms: who plays after each game.",
        "Open the room and wait for players. (In a room: save the new settings.)",
    };
    Prompt pr[] = { { "A", "SELECT" }, { "<>", "CHANGE" }, { "B", "BACK" } };
    int dir = (in & MenuInput_Right) ? 1 : (in & MenuInput_Left) ? -1 : 0;
    char vals[7][28];
    int i;
    bool locked_row;

    if (cr_sel >= 7) cr_sel = 6;
    menuNav(&cr_sel, 7, in);
    locked_row = cr_edit && (cr_sel == 2 || cr_sel == 3 || cr_sel == 4);
    if ((in & MenuInput_Confirm) && cr_sel > 0 && cr_sel < 6) {
        if (locked_row) sfxError();
        else dir = 1;
    }
    if (dir) {
        if (locked_row) {
            sfxError();
        } else {
            sfxMove();
            switch (cr_sel) {
            case 0: cr_preset = (cr_preset + 7 + dir) % 7; break;
            case 1: cr.visibility = (cr.visibility + 3 + dir) % 3; break;
            case 2: cr.ruleset = (cr.ruleset + 4 + dir) % 4; crApplyRules(); break;
            case 3: cr.mode = (cr.mode + OC_MODES + dir) % OC_MODES; crSyncModePlayers(true); break;
            case 4:
                cr.max_players += dir;
                if (cr.max_players < 2) cr.max_players = 4;
                if (cr.max_players > 4) cr.max_players = 2;
                crSyncModePlayers(false);
                break;
            case 5: if (cr.max_players >= 3) cr.rotation = (cr.rotation + 4 + dir) % 4; else sfxError(); break;
            }
        }
    }
    if (in & MenuInput_Confirm) {
        if (cr_sel == 0 && cr_preset == 6) startKeyboard(K_ROOMNAME, "ROOM NAME", cr_custom, 20);
        else if (cr_sel == 6) {
            cr.max_spectators = 0;
            snprintf(cr.name, sizeof cr.name, "%s", cr_preset == 6 ? cr_custom : cr_presets[cr_preset]);
            if (cr_edit) {
                oc_room_update(&cr);
                startWait(W_ROOMEDIT, "SAVING THE SETTINGS");
            } else {
                oc_room_create(&cr);
                startWait(W_CREATE, "CREATING THE ROOM");
            }
        }
    } else if (in & MenuInput_Back) back();

    snprintf(vals[0], 28, "%s", cr_preset == 6 ? (cr_custom[0] ? cr_custom : "TYPE A NAME") : cr_presets[cr_preset]);
    snprintf(vals[1], 28, "%s", vis_name[cr.visibility]);
    snprintf(vals[2], 28, "%s%s", rules_name[cr.ruleset], cr_edit ? " (LOCKED)" : "");
    snprintf(vals[3], 28, "%s%s", modeName(cr.mode), cr_edit ? " (LOCKED)" : "");
    snprintf(vals[4], 28, "%d%s", cr.max_players, cr_edit ? " (LOCKED)" : "");
    snprintf(vals[5], 28, "%s", cr.max_players >= 3 ? rotation_name[cr.rotation] : "ONLY 3-4 PLAYERS");
    vals[6][0] = 0;
    chromeHeader(cr_edit ? "ROOM SETTINGS" : "CREATE ROOM", oc_account()->code);
    for (i = 0; i < 7; i++) {
        float y = 84 + (float) i * 44;
        bool s = i == cr_sel;
        bool lk = cr_edit && (i == 2 || i == 3 || i == 4);
        rowBar(SCR_L + 20, y, 520, 36, s);
        ui_text(A_LEFT, SCR_L + 40, y + 8, 0.52f, lk ? (s ? (GXColor) C_DARK : (GXColor) C_DIM) : s ? (GXColor) C_DARK : (GXColor) C_GOLD, "%s", label[i]);
        if (i < 6) {
            GXColor vc = s ? (GXColor) C_DARK : (lk || (i == 5 && cr.max_players < 3)) ? (GXColor) C_DIM : (GXColor) C_WHITE;
            ui_text(A_CENTER, 440, y + 8, 0.50f, vc, "%s", vals[i]);
            if (s && !lk) { ui_text(A_CENTER, 318, y + 8, 0.50f, C_DARK, "<"); ui_text(A_CENTER, 562, y + 8, 0.50f, C_DARK, ">"); }
        }
    }
    chromeFooter(locked_row ? "Rules, Mode and Players cannot be changed after a room is created." : desc[cr_sel], pr, 3);
}

/* ======================================================================== */
/* ROOM LOBBY                                                               */
/* ======================================================================== */
static int lobby_sel;
static int lobby_menu; /* 0 none, 1 member menu */
static int lobby_msel;
static int lobby_menu_slot;
static char lobby_menu_code[20];

static bool lobby_watched;
static void lobbyEnter(void) { lobby_sel = 0; lobby_menu = 0; lobby_menu_slot = -1; lobby_menu_code[0] = 0; lobby_watched = false; }
static void spectateEnter(void);

static void lobbyFrame(u32 in)
{
    const OcRoomView* rv = oc_room();
    Prompt pr_host[] = { { "START", "BEGIN" }, { "L", "SETTINGS" }, { "R", "INVITE" }, { "X", "CHAT" }, { "Y", "MEMBER" }, { "B", "LEAVE" } };
    Prompt pr_guest[] = { { "R", "INVITE" }, { "X", "CHAT" }, { "Y", "MEMBER" }, { "B", "LEAVE" } };
    Prompt pr_spec[] = { { "X", "CHAT" }, { "B", "LEAVE" } };
    bool spec = false;
    int i, n, pcnt = 0, scnt = 0;
    int r_ucf = 1, r_wide = 1, r_fs = 0, r_unlk = 0;
    char buf[48], rules_line[96];
    bool host = rv->you_host;
    static const char* const mm[] = { "MUTE / UNMUTE", "BLOCK", "KICK", "CANCEL" };
    int mm_n = host ? 4 : 2;

    if (rv->state != OC_READY) { goHub(); return; }
    for (i = 0; i < rv->member_count; i++) {
        if (rv->members[i].spectator) scnt++;
        else pcnt++;
        if (rv->members[i].you && rv->members[i].spectator) spec = true;
    }
    if (rv->member_count <= 0) lobby_sel = 0;
    else if (lobby_sel >= rv->member_count) lobby_sel = rv->member_count - 1;
    if (spec && !lobby_watched && oc_spectate()->state == OC_READY && oc_spectate()->live) { lobby_watched = true; go(S_SPECTATE); return; }
    if (lobby_menu) {
        int ti = -1;
        if (!spec && rv->member_count > 0) {
            for (i = 0; i < rv->member_count; i++) {
                if (!rv->members[i].you && rv->members[i].slot == lobby_menu_slot &&
                    (!lobby_menu_code[0] || strcmp(rv->members[i].code, lobby_menu_code) == 0)) {
                    ti = i;
                    break;
                }
            }
        }
        if (ti < 0) {
            lobby_menu = 0;
            lobby_menu_slot = -1;
            lobby_menu_code[0] = 0;
        } else {
            const OcMember* m = &rv->members[ti];
            lobby_sel = ti;
            if (lobby_msel >= mm_n) lobby_msel = mm_n - 1;
            menuNav(&lobby_msel, mm_n, in);
            if (in & MenuInput_Back) { lobby_menu = 0; lobby_menu_slot = -1; lobby_menu_code[0] = 0; }
            else if (in & MenuInput_Confirm) {
                int act = lobby_msel;
                if (act == 0) oc_room_mute(m->slot, !m->muted);
                else if (act == 1) { oc_room_block(m->slot); }
                else if (act == 2 && host) oc_room_kick(m->slot);
                lobby_menu = 0; lobby_menu_slot = -1; lobby_menu_code[0] = 0;
                sfxForward();
            }
        }
    } else {
        menuNav(&lobby_sel, rv->member_count, in);
        if (in & MenuInput_XButton) startKeyboard(K_CHAT, "CHAT", "", 80);
        else if ((in & MenuInput_LTrigger) && host) { cr_edit_req = true; go(S_CREATE); }
        else if ((in & MenuInput_RTrigger) && !spec) go(S_FRIENDS);   /* INVITE TO MY ROOM is in their menu */
        else if ((in & MenuInput_YButton) && rv->member_count > 0 && lobby_sel >= 0 && lobby_sel < rv->member_count && !rv->members[lobby_sel].you && !spec) {
            lobby_menu = 1;
            lobby_msel = 0;
            lobby_menu_slot = rv->members[lobby_sel].slot;
            snprintf(lobby_menu_code, sizeof lobby_menu_code, "%s", rv->members[lobby_sel].code);
            sfxForward();
        }
        else if ((in & MenuInput_YButton) && spec && oc_spectate()->state == OC_READY) { lobby_watched = true; go(S_SPECTATE); }
        else if (in & MenuInput_Back) dlgConfirm("LEAVE THE ROOM?", NULL, DA_LEAVE, NULL);
        else if ((in & MenuInput_StartButton) && host) {
            if (rv->member_count < 2 || pcnt < 2) {
                sfxError();
                notice("NEED AT LEAST 2 PLAYERS");
            } else {
                oc_room_start();
                gmOnline_HubLaunch(HUB_LAUNCH_ROOM, rv->code);
            }
        }
    }

    chromeHeader(rv->name, NULL);
    /* room code plate */
    if (rv->visibility != OC_PUBLIC) {
        ui_text(A_RIGHT, SCR_R, 24, 0.5f, C_GOLD, "CODE  %s", rv->code);
    } else {
        ui_text(A_RIGHT, SCR_R, 24, 0.5f, C_GOLD, "%s  %s", modeName(rv->mode), rv->code);
    }
    /* active room rules strip */
    parseRulesToken(rv->ruleset_token, &r_ucf, &r_wide, &r_fs, &r_unlk);
    if (!strstr(rv->ruleset_token, ".r1") && (rv->badges & OC_BADGE_FROZEN)) r_fs = 1;
    ui_panel(SCR_L - 8, 68, SCR_W + 16, 22, 6, 1, RGBA(0x06, 0x0E, 0x30, 0xDC), RGBA(0xF7, 0x94, 0x1D, 0xA0));
    snprintf(rules_line, sizeof rules_line, "RULES: UCF %s  FS %s  %s  UNLK %s  ITEMS %s  ROT %s",
             r_ucf ? "ON" : "OFF",
             r_fs ? "ON" : "OFF",
             r_wide ? "16:9" : "4:3",
             r_unlk ? "ON" : "OFF",
             (rv->badges & OC_BADGE_ITEMS) ? "ON" : "OFF",
             rv->rotation == OC_ROT_WINNER_STAYS ? "WIN" : rv->rotation == OC_ROT_LOSER_ROTATES ? "LOSE" : rv->rotation == OC_ROT_FREE_QUEUE ? "FREE" : "NONE");
    ui_text(A_LEFT, SCR_L + 4, 73, 0.34f, C_GOLD, "%s", rules_line);

    infoPanel(SCR_L - 8, 94, SCR_W + 16, 180);
    if (rv->max_spectators > 0) {
        ui_text(A_LEFT, SCR_L + 8, 99, 0.38f, C_DIM, "PLAYERS %d/%d   WATCH %d/%d", pcnt, rv->max_players, scnt, rv->max_spectators);
    } else {
        ui_text(A_LEFT, SCR_L + 8, 99, 0.38f, C_DIM, "PLAYERS %d/%d", pcnt, rv->max_players);
    }
    ui_text(A_RIGHT, SCR_R - 8, 99, 0.38f, rv->p2p ? (GXColor) C_GREEN : (GXColor) C_YELLOW, "%s  RTT %d MS  JITTER %d", rv->p2p ? "DIRECT" : "RELAY", rv->rtt_ms, rv->jitter_ms);
    n = rv->member_count;
    for (i = 0; i < n && i < 6; i++) {
        const OcMember* m = &rv->members[i];
        float y = 117 + (float) i * 25;
        bool s = i == lobby_sel;
        GXColor c = s ? (GXColor) C_DARK : m->you ? (GXColor) C_YELLOW : (GXColor) C_WHITE;
        rowBar(SCR_L, y, SCR_W, 23, s);
        if (m->spectator) ui_text(A_LEFT, SCR_L + 10, y + 5, 0.34f, s ? (GXColor) C_DARK : (GXColor) C_CYAN, "WATCH");
        else ui_text(A_LEFT, SCR_L + 10, y + 2, 0.48f, c, "P%d", m->slot + 1);
        ui_text(A_LEFT, SCR_L + 44, y + 2, 0.48f, c, "%.12s", m->name);
        if (m->host) ui_text(A_LEFT, SCR_L + 190, y + 5, 0.35f, s ? (GXColor) C_DARK : (GXColor) C_ORANGE, "HOST");
        if (m->muted) ui_text(A_LEFT, SCR_L + 232, y + 5, 0.35f, s ? (GXColor) C_DARK : (GXColor) C_RED, "MUTED");
        chTagH(SCR_L + 292, y + 1, 21, m->ch, false);
        if (m->ready) ui_text(A_LEFT, SCR_L + 358, y + 3, 0.42f, s ? (GXColor) C_DARK : (GXColor) C_GREEN, "READY");
        snprintf(buf, sizeof buf, "%d MS", m->ping_ms);
        if (!m->you && !m->host) ui_text(A_RIGHT, SCR_R - 10, y + 3, 0.42f, s ? (GXColor) C_DARK : pingColor(m->link ? 120 : m->ping_ms), "%s", m->link == 1 ? "SLOW" : m->ping_ms >= 0 ? buf : "--");
        else if (m->host && !m->you) ui_text(A_RIGHT, SCR_R - 10, y + 3, 0.42f, s ? (GXColor) C_DARK : pingColor(m->ping_ms), "%s", m->ping_ms > 0 ? buf : "--");
    }
    /* chat */
    infoPanel(SCR_L - 8, 280, SCR_W + 16, 136);
    ui_text(A_LEFT, SCR_L + 8, 286, 0.38f, C_DIM, "ROOM CHAT");
    for (i = 0; i < rv->chat_count && i < 5; i++) {
        const OcChatLine* l = &rv->chat[rv->chat_count - (rv->chat_count < 5 ? rv->chat_count : 5) + i];
        float y = 304 + (float) i * 21;
        if (l->system) ui_text(A_LEFT, SCR_L + 8, y, 0.42f, C_DIM, "%s", l->text);
        else { ui_text(A_LEFT, SCR_L + 8, y, 0.42f, C_GOLD, "%.10s", l->name); ui_text(A_LEFT, SCR_L + 112, y, 0.42f, C_WHITE, "%.44s", l->text); }
    }
    if (lobby_menu) {
        infoPanel(380, 130, 200, 20 + (float) mm_n * 34);
        for (i = 0; i < mm_n; i++) {
            bool s = i == lobby_msel;
            rowBar(390, 140 + (float) i * 34, 180, 28, s);
            ui_text(A_LEFT, 402, 144 + (float) i * 34, 0.46f, s ? (GXColor) C_DARK : (GXColor) C_GOLD, "%s", mm[i]);
        }
    }
    if (rv->starting) ui_text(A_CENTER, 320, 220, 1.0f, C_WHITE, "STARTING IN %d", rv->countdown_sec);
    {
        char fdesc[96];
        if (spec) snprintf(fdesc, sizeof fdesc, "You are watching. %s opens the live match view.", vitaBtnName("Y"));
        else if (host) snprintf(fdesc, sizeof fdesc, "You are the host. %s begins. %s changes the room settings.", vitaBtnName("START"), vitaBtnName("L"));
        else snprintf(fdesc, sizeof fdesc, "Wait for the host to start. Pick your character after.");
        chromeFooter(fdesc, spec ? pr_spec : host ? pr_host : pr_guest, spec ? 2 : host ? 6 : 4);
    }
}

/* ======================================================================== */
/* DIRECT CONNECT                                                           */
/* ======================================================================== */
static int dir_sel, dir_pane, dir_csel, dir_ctop;

typedef struct QuickContact {
    char name[16];
    char code[20];
    char sub[32];
    char room[8];
    int presence;
    bool is_recent;
} QuickContact;

static void directEnter(void)
{
    const OcStatus* st = oc_status();
    const OcAccount* ac = oc_account();
    bool online_ok = ac->registered && !(st->state == OC_READY && st->maintenance) && st->state != OC_ERROR;
    dir_pane = 0;
    dir_csel = dir_ctop = 0;
    dir_shown[0] = 0;
    dir_sel = online_ok ? 0 : 3; /* offline / maintenance: land directly on SAME WI-FI (LAN) */
    if (online_ok && (oc_friends()->state == OC_IDLE || oc_friends()->state == OC_ERROR)) {
        oc_friends_request();
    }
}

static int buildQuickContacts(QuickContact* out, int max_n)
{
    const OcFriends* f = oc_friends();
    int sorted[OC_MAX_FRIENDS];
    int nf, i, j, n = 0;
    if (f->state != OC_READY) return 0;
    nf = buildSortedFriends(f, sorted, OC_MAX_FRIENDS);
    for (i = 0; i < nf && n < max_n; i++) {
        const OcFriend* fx = &f->friends[sorted[i]];
        QuickContact* q = &out[n++];
        memset(q, 0, sizeof *q);
        snprintf(q->name, sizeof q->name, "%s", fx->name);
        snprintf(q->code, sizeof q->code, "%s", fx->code);
        snprintf(q->room, sizeof q->room, "%s", fx->room);
        q->presence = fx->presence;
        snprintf(q->sub, sizeof q->sub, "%s", fx->room[0] ? "OPEN ROOM" : presenceText(fx->presence, fx->status));
    }
    for (i = 0; i < f->recent_count && n < max_n; i++) {
        const OcFriend* rx = &f->recent[i];
        bool dup = false;
        int games = 0, age_min = 0;
        bool is_fr = false;
        int64_t lms = 0;
        char ago[16] = "";
        for (j = 0; j < n; j++) if (!strcmp(out[j].code, rx->code)) { dup = true; break; }
        if (dup) continue;
        QuickContact* q = &out[n++];
        memset(q, 0, sizeof *q);
        snprintf(q->name, sizeof q->name, "%s", rx->name);
        snprintf(q->code, sizeof q->code, "%s", rx->code);
        q->presence = OC_OFFLINE;
        q->is_recent = true;
        if (hdsvc_recent_meta_get && hdsvc_recent_meta_get(i, &lms, &games, &age_min, &is_fr) && games > 0) {
            formatAge(age_min, ago, sizeof ago);
            snprintf(q->sub, sizeof q->sub, "RECENT %dG - %s", games, ago);
        } else {
            snprintf(q->sub, sizeof q->sub, "RECENT OPPONENT");
        }
    }
    return n;
}

static void directFrame(u32 in)
{
    static const char* const label[] = { "HOST PRIVATE ROOM", "JOIN ROOM CODE", "CALL CONNECT CODE", "SAME WI-FI (LAN)", "NEARBY (NO WI-FI)" };
    static const char* const desc[] = {
        "Make a private room for 2-4 players. Share the 6-char code.",
        "Type the 6-character room code a friend gave you.",
        "Challenge someone by connect code (spaces ok: KIRA 482).",
        "Find players on this Wi-Fi network. Lowest lag, no internet needed.",
        "Two Vitas side by side, no router and no internet (ad hoc).",
    };
    const OcAccount* ac = oc_account();
    const OcStatus* st = oc_status();
    bool maint = st->state == OC_READY && st->maintenance;
    bool svc_offline = st->state == OC_ERROR;
    bool online_ok = ac->registered && !maint && !svc_offline;
    bool pstv = onlineIsPstv();
    QuickContact contacts[24];
    int n_contacts = online_ok ? buildQuickContacts(contacts, 24) : 0;
    MItem it[5];
    Prompt pr_l[] = { { "A", "SELECT" }, { ">", "QUICK CALL" }, { "B", "BACK" } };
    Prompt pr_lo[] = { { "A", "SELECT" }, { "B", "BACK" } };
    Prompt pr_r[] = { { "A", "CALL / JOIN" }, { "Y", "CALL" }, { "<", "OPTIONS" } };
    int i, vis = 7;

    if (!online_ok || n_contacts == 0) dir_pane = 0;
    if (dir_csel >= n_contacts && n_contacts > 0) dir_csel = n_contacts - 1;
    if (dir_pane == 1) {
        const char* codes[24];
        for (i = 0; i < n_contacts; i++) codes[i] = contacts[i].code;
        keepPlayer(&dir_csel, dir_shown, codes, n_contacts, &in);
    }
    dir_shown[0] = 0;

    for (i = 0; i < 5; i++) {
        bool local_ok = (i >= 3);
        memset(&it[i], 0, sizeof it[i]);
        it[i].label = label[i];
        it[i].enabled = local_ok || !maint;
        it[i].info_col = (GXColor) C_GREY;
        if (i == 4 && pstv) {
            it[i].enabled = false;
            snprintf(it[i].info, sizeof it[i].info, "VITA ONLY");
            it[i].info_col = (GXColor) C_DIM;
        } else if (!local_ok && maint) { snprintf(it[i].info, sizeof it[i].info, "OFFLINE"); it[i].info_col = (GXColor) C_RED; }
        else if (!local_ok && !ac->registered) { snprintf(it[i].info, sizeof it[i].info, "SIGN IN"); it[i].info_col = (GXColor) C_DIM; }
        else if (local_ok) { snprintf(it[i].info, sizeof it[i].info, "LOCAL"); it[i].info_col = (GXColor) C_GREEN; }
    }

    if (dir_pane == 0) {
        menuNav(&dir_sel, 5, in);
        if ((in & MenuInput_Right) && online_ok && n_contacts > 0) { dir_pane = 1; sfxMove(); }
        else if (in & MenuInput_Confirm) {
            if (dir_sel < 3 && maint) { sfxError(); notice("SERVICE IN MAINTENANCE - USE LAN OR NEARBY"); }
            else if (dir_sel < 3 && !ac->registered) { go(S_NAME); }
            else if (dir_sel == 0) {
                createEnter(); cr.visibility = OC_PRIVATE_CODE; cr.mode = OC_MODE_FFA; cr.max_players = 4; cr.ruleset = 3; cr.max_spectators = 0;
                snprintf(cr.name, sizeof cr.name, "PRIVATE ROOM");
                oc_room_create(&cr);
                startWait(W_CREATE, "CREATING THE ROOM");
            } else if (dir_sel == 1) startKeyboard(K_JOINCODE, "ROOM CODE", "", 7);
            else if (dir_sel == 2) startKeyboard(K_CALLCODE, "CONNECT CODE", "", 18);
            else if (dir_sel == 4 && pstv) { sfxError(); notice("NEARBY (AD HOC) IS ONLY AVAILABLE ON PS VITA"); }
            else if (!gmOnline_HubLaunch(dir_sel == 4 ? HUB_LAUNCH_NEARBY : HUB_LAUNCH_LAN, NULL)) notice(dir_sel == 4 ? "NEARBY PLAY IS NOT AVAILABLE HERE" : "LAN PLAY IS NOT AVAILABLE HERE");
        } else if (in & MenuInput_Back) back();
    } else {
        menuNav(&dir_csel, n_contacts, in);
        scrollFix(&dir_ctop, dir_csel, vis, n_contacts);
        if (in & (MenuInput_Left | MenuInput_Back)) { dir_pane = 0; sfxMove(); }
        else if (in & MenuInput_YButton) {
            placeDirectCall(contacts[dir_csel].code);
        } else if (in & MenuInput_Confirm) {
            const QuickContact* c = &contacts[dir_csel];
            if (c->room[0]) { oc_room_join(c->room, false); startWait(W_JOIN, "JOINING THEIR ROOM"); }
            else { placeDirectCall(c->code); }
        }
    }

    chromeHeader("DIRECT CONNECT", ac->registered ? ac->code : "LOCAL PLAY");
    menuDraw(it, 5, dir_pane == 0 ? dir_sel : -1, 36, 78, 272, 38, 6);
    infoPanel(36, 304, 272, 108);
    ui_text(A_CENTER, 172, 314, 0.38f, C_DIM, "YOUR CONNECT CODE");
    ui_text(A_CENTER, 172, 336, ac->registered ? 0.82f : 0.46f, ac->registered ? (GXColor) C_WHITE : (GXColor) C_DIM, "%s", ac->registered ? ac->code : "NOT REGISTERED");
    ui_text(A_CENTER, 172, 378, 0.33f, C_GREY, ac->registered ? "FRIENDS CAN CALL YOU ANYTIME" : "LAN & NEARBY NEED NO ACCOUNT");

    /* Right column: QUICK CALL (Friends & Recent Opponents) */
    infoPanel(320, 78, 284, 334);
    ui_text(A_LEFT, 334, 86, 0.42f, C_ORANGE, "QUICK CALL");
    ui_text(A_RIGHT, 594, 88, 0.32f, C_DIM, "FRIENDS & RECENT");
    ui_rect(334, 108, 256, 1, RGBA(0xF7, 0x94, 0x1D, 0x90));
    if (!online_ok) {
        ui_text(A_CENTER, 462, 196, 0.46f, C_GREEN, "LOCAL PLAY READY");
        ui_text(A_CENTER, 462, 224, 0.36f, C_GREY, "USE SAME WI-FI (LAN) OR");
        ui_text(A_CENTER, 462, 244, 0.36f, C_GREY, "NEARBY (NO WI-FI) ON THE LEFT.");
    } else if (n_contacts == 0) {
        ui_text(A_CENTER, 462, 210, 0.44f, C_GREY, "NO FRIENDS OR RECENT YET");
        ui_text(A_CENTER, 462, 238, 0.36f, C_DIM, "ADD FRIENDS OR PLAY A MATCH");
        ui_text(A_CENTER, 462, 256, 0.36f, C_DIM, "FOR 1-BUTTON QUICK CALLS.");
    } else {
        for (i = 0; i < vis && dir_ctop + i < n_contacts; i++) {
            const QuickContact* c = &contacts[dir_ctop + i];
            float y = 116 + (float) i * 41;
            bool s = dir_pane == 1 && (dir_ctop + i == dir_csel);
            if (s) snprintf(dir_shown, sizeof dir_shown, "%s", c->code);
            rowBar(332, y, 260, 36, s);
            ui_disc(344, y + 18, 5, c->is_recent ? (GXColor) C_CYAN : presenceColor(c->presence));
            ui_text(A_LEFT, 356, y + 4, 0.46f, s ? (GXColor) C_DARK : (GXColor) C_WHITE, "%.10s", c->name);
            ui_text(A_LEFT, 356, y + 21, 0.30f, s ? (GXColor) C_DARK : (c->room[0] ? (GXColor) C_GREEN : (GXColor) C_DIM), "%.20s", c->sub);
            ui_text(A_RIGHT, 584, y + 10, 0.40f, s ? (GXColor) C_DARK : (c->room[0] ? (GXColor) C_GREEN : (GXColor) C_CYAN), c->room[0] ? "JOIN" : "CALL");
        }
    }
    if (dir_pane == 1) {
        char qdesc[96];
        snprintf(qdesc, sizeof qdesc, "1-press Quick Call: Confirm joins open room or calls directly. %s always calls.", vitaBtnName("Y"));
        chromeFooter(qdesc, pr_r, 3);
    }
    else if (dir_sel == 4 && pstv) chromeFooter("PlayStation TV has no Ad-Hoc Wi-Fi. Use Same Wi-Fi (LAN) instead.", online_ok && n_contacts > 0 ? pr_l : pr_lo, online_ok && n_contacts > 0 ? 3 : 2);
    else if (online_ok && n_contacts > 0) chromeFooter(desc[dir_sel], pr_l, 3);
    else chromeFooter(desc[dir_sel], pr_lo, 2);
}

/* ======================================================================== */
/* CALL A CONNECT CODE (the netplay layer takes the call through gmOnline_HubLaunch)                                       */
/* ======================================================================== */
static char call_code[20];
static int call_t;

static void callBegin(const char* code)
{
    snprintf(call_code, sizeof call_code, "%s", code);
    call_t = 0;
    go(S_CALL);
}

static void callFrame(u32 in)
{
    Prompt pr[] = { { "B", "CANCEL" } };
    call_t++;
    if (oc_op() == OC_ERROR) { dlgError(); back(); return; }   /* no such player, a block, a limit: the service's own sentence */
    chromeHeader("CALLING", oc_account()->code);
    infoPanel(120, 130, 400, 190);
    ui_text(A_CENTER, 320, 150, 0.42f, C_DIM, "CALLING");
    ui_text(A_CENTER, 320, 176, 1.0f, C_WHITE, "%.18s", call_code);
    spinner(320, 250, 18);
    ui_text(A_CENTER, 320, 284, 0.4f, C_GREY, "WAITING FOR THEM TO ANSWER");
    if ((in & MenuInput_Back) || call_t > 60 * 45) {
        gmOnline_HubLaunch(HUB_LAUNCH_CALL, NULL); /* NULL = hang up */
        if (oc_room()->state != OC_READY && oc_op() == OC_LOADING) wait_cancel_room = true; /* the call's room is still on its way: leave it when it comes */
        if (call_t > 60 * 45) notice("NO ANSWER");
        back();
        return;
    }
    chromeFooter("The call connects as soon as they accept.", pr, 1);
}

/* ======================================================================== */
/* SPECTATOR VIEW: the match a spectator of the room is watching                                                           */
/* ======================================================================== */
static void spectateEnter(void) {}

static void spectateFrame(u32 in)
{
    const OcSpectate* sp = oc_spectate();
    const OcRoomView* rv = oc_room();
    Prompt pr_live[] = { { "B", "BACK" } };
    Prompt pr_wait[] = { { "X", "CHAT" }, { "B", "BACK" } };
    bool can_chat = sp->state == OC_READY && !sp->live;
    int i, k;
    if (can_chat && (in & MenuInput_XButton)) startKeyboard(K_CHAT, "CHAT", "", 80);
    else if (in & MenuInput_Back) { back(); return; }
    chromeHeader("WATCHING", NULL);
    ui_text(A_RIGHT, SCR_R, 24, 0.5f, C_GOLD, "%.18s", rv->name);
    if (sp->state != OC_READY) { spinner(320, 240, 22); chromeFooter(NULL, pr_live, 1); return; }
    /* the stage */
    infoPanel(SCR_L - 8, 78, 300, 250);
    if (oaStageIcon(sp->stage) != NULL) {
        ui_rect(SCR_L + 12, 92, 262, 190, RGBA(0, 0, 0, 0xFF));
        ui_tex(oaStageIcon(sp->stage), SCR_L + 14, 94, 258, 186, 0, 0, 1, 1, (GXColor) RGBA(0xFF, 0xFF, 0xFF, 0xFF));
    } else {
        ui_rectg(SCR_L + 12, 92, 262, 190, RGBA(0x30, 0x58, 0xA0, 0xFF), RGBA(0x08, 0x10, 0x30, 0xFF));
    }
    if (oaStageName(sp->stage) != NULL) ui_tex(oaStageName(sp->stage), SCR_L + 40, 284, 200, 50, 0, 0, 1, 1, (GXColor) RGBA(0xFF, 0xFF, 0xFF, 0xFF));
    else ui_text(A_CENTER, SCR_L + 142, 290, 0.5f, C_WHITE, "%s", stageName(sp->stage));
    /* the two fighters */
    for (i = 0; i < 2; i++) {
        float y = 78 + (float) i * 96;
        infoPanel(350, y, 250, 86);
        chTagH(360, y + 8, 56, sp->ch[i], false);
        ui_text(A_LEFT, 436, y + 8, 0.6f, i == 0 ? (GXColor) C_YELLOW : (GXColor) C_CYAN, "%.12s", sp->name[i]);
        ui_text(A_LEFT, 436, y + 38, 0.36f, C_DIM, "STOCKS");
        for (k = 0; k < 4; k++) ui_disc(442 + (float) k * 20 + 36, y + 66, 7, k < sp->stocks[i] ? (GXColor) C_ORANGE : (GXColor) RGBA(0x20, 0x30, 0x70, 0xFF));
    }
    infoPanel(350, 270, 250, 58);
    ui_text(A_CENTER, 475, 278, 0.44f, C_WHITE, "GAME %d     %d - %d", sp->game, sp->wins[0], sp->wins[1]);
    ui_text(A_CENTER, 475, 302, 0.34f, C_GREY, "%d WATCHING", sp->spectators);
    if (!sp->live && rv->chat_count > 0) {
        infoPanel(SCR_L - 8, 336, SCR_W + 16, 76);
        ui_text(A_LEFT, SCR_L + 8, 342, 0.34f, C_DIM, "LOBBY CHAT");
        {
            int show = rv->chat_count < 2 ? rv->chat_count : 2;
            for (i = 0; i < show; i++) {
                const OcChatLine* l = &rv->chat[rv->chat_count - show + i];
                float cy = 360 + (float) i * 22;
                if (l->system) ui_text(A_LEFT, SCR_L + 8, cy, 0.40f, C_DIM, "%s", l->text);
                else { ui_text(A_LEFT, SCR_L + 8, cy, 0.40f, C_GOLD, "%.10s", l->name); ui_text(A_LEFT, SCR_L + 112, cy, 0.40f, C_WHITE, "%.44s", l->text); }
            }
        }
    } else if (sp->live) {
        ui_text(A_RIGHT, SCR_R, 350, 0.38f, C_DIM, "%d SEC BEHIND LIVE", sp->delay_sec);
    }
    chromeFooter(sp->live ? "Match in progress. Lobby chat resumes between games." : "Waiting for the next game.", can_chat ? pr_wait : pr_live, can_chat ? 2 : 1);
}

#endif
/* Part 4: friends, ranked, stage strike, leaderboards, profile, connection test, settings, name entry. */
#ifdef TARGET_PC

/* ======================================================================== */
/* FRIENDS                                                                  */
/* ======================================================================== */
static int fr_tab, fr_sel, fr_top, fr_menu, fr_msel;
static int fr_menu_tab;
static char fr_menu_code[20];
static char fr_menu_name[16];
static int fr_mact, fr_mrow; /* the menu action (FA_*) and row under the cursor in the last picture: the menu's rows change with the friend */
static char fr_hint[48];

enum {
    FA_JOIN = 1, FA_CALL, FA_INVITE, FA_PROFILE, FA_REMOVE, FA_BLOCK,
    FA_ACCEPT, FA_DECLINE, FA_ADD, FA_UNBLOCK
};

static void friendsEnter(void) { fr_tab = 0; fr_sel = fr_top = 0; fr_menu = 0; fr_menu_code[0] = 0; fr_menu_name[0] = 0; fr_mact = 0; fr_shown[0] = 0; oc_friends_request(); }

static GXColor presenceColor(int p)
{
    switch (p) {
    case OC_ONLINE: return (GXColor) C_GREEN;
    case OC_SEARCHING: return (GXColor) C_YELLOW;
    case OC_IN_ROOM: return (GXColor) C_CYAN;
    case OC_IN_MATCH: return (GXColor) C_ORANGE;
    default: return (GXColor) C_DIM;
    }
}
static const char* presenceText(int p, const char* status)
{
    switch (p) {
    case OC_ONLINE: return status[0] ? status : "IN MENU";
    case OC_SEARCHING: return "SEARCHING";
    case OC_IN_ROOM: return status[0] ? status : "IN A ROOM";
    case OC_IN_MATCH: return "IN A MATCH";
    default: return "OFFLINE";
    }
}

/* The player on row `idx` (a raw index) of a friends tab. */
static const OcFriend* friendAt(const OcFriends* f, int tab, int idx)
{
    return tab == 0 ? &f->friends[idx] : tab == 1 ? &f->requests[idx] : tab == 2 ? &f->recent[idx] : &f->blocked[idx];
}

static int buildFriendMenu(int tab, const OcFriend* fx, bool is_fr, int* acts, const char** labels)
{
    int mn = 0;
    bool in_room = oc_room()->state == OC_READY;
    if (tab == 3) {
        acts[mn] = FA_UNBLOCK; labels[mn++] = "UNBLOCK";
    } else if (tab == 1) {
        acts[mn] = FA_ACCEPT;  labels[mn++] = "ACCEPT";
        acts[mn] = FA_DECLINE; labels[mn++] = "DECLINE";
        acts[mn] = FA_BLOCK;   labels[mn++] = "BLOCK";
    } else if (tab == 2) {
        if (!in_room) { acts[mn] = FA_CALL; labels[mn++] = "CALL PLAYER"; }
        if (!is_fr) { acts[mn] = FA_ADD; labels[mn++] = "ADD FRIEND"; }
        acts[mn] = FA_PROFILE; labels[mn++] = "PROFILE";
        acts[mn] = FA_BLOCK;   labels[mn++] = "BLOCK";
    } else {
        if (!in_room && inviteRoom(fx->code)) { acts[mn] = FA_JOIN; labels[mn++] = "ACCEPT INVITE"; }
        else if (!in_room && fx->room[0]) { acts[mn] = FA_JOIN; labels[mn++] = "JOIN THEIR ROOM"; }
        if (!in_room) { acts[mn] = FA_CALL; labels[mn++] = "CALL FRIEND"; }
        if (in_room) { acts[mn] = FA_INVITE; labels[mn++] = "INVITE TO MY ROOM"; }
        acts[mn] = FA_PROFILE; labels[mn++] = "PROFILE";
        acts[mn] = FA_REMOVE;  labels[mn++] = "REMOVE";
        acts[mn] = FA_BLOCK;   labels[mn++] = "BLOCK";
    }
    return mn;
}

static void friendsFrame(u32 in)
{
    const OcFriends* f = oc_friends();
    static const char* const tabs[] = { "FRIENDS", "REQUESTS", "RECENT", "BLOCKED" };
    int sorted_idx[OC_MAX_FRIENDS];
    int n = 0, i, vis = 7;
    Prompt pr[] = { { "A", "OPTIONS" }, { "X", "ADD" }, { "Y", "STATUS" }, { "L/R", "TAB" }, { "B", "BACK" } };
    Prompt pr_err[] = { { "A", "RETRY" }, { "B", "BACK" } };
    char hdr[28];
    const OcFriend* menu_fx = NULL;
    int menu_raw = -1;
    bool menu_vanished = false;

    if (f->state == OC_READY) {
        if (fr_tab == 0) { n = buildSortedFriends(f, sorted_idx, OC_MAX_FRIENDS); }
        else if (fr_tab == 1) { n = f->request_count; }
        else if (fr_tab == 2) { n = f->recent_count; }
        else { n = f->blocked_count; }
    }
    if (fr_sel >= n && n > 0) fr_sel = n - 1;
    if (n == 0) { fr_sel = fr_top = 0; fr_menu = 0; fr_menu_code[0] = 0; fr_menu_name[0] = 0; }
    if (!fr_menu && f->state == OC_READY) {
        const char* codes[OC_MAX_BLOCKED > OC_MAX_FRIENDS ? OC_MAX_BLOCKED : OC_MAX_FRIENDS];
        for (i = 0; i < n; i++) codes[i] = friendAt(f, fr_tab, fr_tab == 0 ? sorted_idx[i] : i)->code;
        keepPlayer(&fr_sel, fr_shown, codes, n, &in);
    }
    fr_shown[0] = 0;

    /* C56: resolve open friend menu target by code (never by volatile sorted index). */
    if (fr_menu) {
        if (f->state != OC_READY || fr_tab != fr_menu_tab || !fr_menu_code[0]) {
            fr_menu = 0; fr_menu_code[0] = 0; fr_menu_name[0] = 0;
            menu_vanished = true;
        } else {
            for (i = 0; i < n; i++) {
                int ridx = fr_tab == 0 ? sorted_idx[i] : i;
                const OcFriend* cand = friendAt(f, fr_tab, ridx);
                if (strcmp(cand->code, fr_menu_code) == 0) {
                    menu_fx = cand;
                    menu_raw = ridx;
                    fr_sel = i;
                    snprintf(fr_menu_name, sizeof fr_menu_name, "%s", cand->name);
                    break;
                }
            }
            if (menu_fx == NULL) {
                fr_menu = 0; fr_menu_code[0] = 0; fr_menu_name[0] = 0;
                menu_vanished = true;
            }
        }
    }

    if (fr_menu && menu_fx != NULL) {
        const OcFriend* fx = menu_fx;
        int raw_idx = menu_raw;
        bool rec_is_fr = false;
        int acts[6];
        const char* labels[6];
        int mn;
        if (fr_tab == 2) {
            int64_t lms = 0; int games = 0, age = 0;
            if (!hdsvc_recent_meta_get || !hdsvc_recent_meta_get(raw_idx, &lms, &games, &age, &rec_is_fr)) rec_is_fr = isFriendCode(fx->code);
        }
        mn = buildFriendMenu(fr_tab, fx, rec_is_fr, acts, labels);
        if (fr_msel >= mn) { fr_msel = mn - 1; fr_mrow = fr_msel; }
        if (fr_mact && fr_msel == fr_mrow && acts[fr_msel] != fr_mact) { /* another action took the cursor's row */
            for (i = 0; i < mn && acts[i] != fr_mact; i++) {}
            if (i < mn) fr_msel = i;
            else in &= ~(u32) MenuInput_Confirm; /* it is gone: do not press what took its place */
        }
        menuNav(&fr_msel, mn, in);
        if (in & MenuInput_Back) { fr_menu = 0; fr_menu_code[0] = 0; fr_menu_name[0] = 0; }
        else if (in & MenuInput_Confirm) {
            int act = acts[fr_msel];
            fr_menu = 0;
            fr_menu_code[0] = 0;
            fr_menu_name[0] = 0;
            sfxForward();
            switch (act) {
            case FA_JOIN:    oc_room_join(inviteRoom(fx->code) ? inviteRoom(fx->code) : fx->room, false); startWait(W_JOIN, "JOINING THEIR ROOM"); break;
            case FA_CALL:    placeDirectCall(fx->code); break;
            case FA_INVITE:  oc_friend_invite(fx->code); startWait(W_INVITE, "SENDING INVITE"); break;
            case FA_PROFILE: openPlayerProfile(fx->code); return;
            case FA_REMOVE:  dlgConfirm("REMOVE THIS FRIEND?", fx->name, DA_REMOVE, fx->code); break;
            case FA_BLOCK:   oc_friend_block(fx->code); friendWait("BLOCKING THE PLAYER", "PLAYER BLOCKED"); break;
            case FA_ACCEPT:  oc_friend_accept(fx->code); friendWait("ACCEPTING THE REQUEST", "FRIEND REQUEST ACCEPTED"); break;
            case FA_DECLINE: oc_friend_decline(fx->code); friendWait("DECLINING THE REQUEST", "REQUEST DECLINED"); break;
            case FA_UNBLOCK: oc_friend_unblock(fx->code); friendWait("UNBLOCKING THE PLAYER", "PLAYER UNBLOCKED"); break;
            case FA_ADD:     snprintf(last_add, sizeof last_add, "%s", fx->code); oc_friend_add(fx->code); startWait(W_FRIENDADD, "SENDING THE REQUEST"); break;
            default: break;
            }
        }
    } else if (!menu_vanished) {
        if (n > 0) { menuNav(&fr_sel, n, in); scrollFix(&fr_top, fr_sel, vis, n); }
        if (in & MenuInput_RTrigger) { fr_tab = (fr_tab + 1) % 4; fr_sel = fr_top = 0; sfxMove(); }
        if (in & MenuInput_LTrigger) { fr_tab = (fr_tab + 3) % 4; fr_sel = fr_top = 0; sfxMove(); }
        if (in & MenuInput_XButton) startKeyboard(K_FRIENDADD, "FRIEND'S CODE", "", 18);
        else if (in & MenuInput_YButton) startKeyboard(K_STATUS, "YOUR STATUS", "", 40);
        else if (in & MenuInput_Back) back();
        else if ((in & MenuInput_Confirm) && f->state == OC_ERROR) {
            sfxForward();
            oc_friends_request();
        } else if ((in & MenuInput_Confirm) && n > 0) {
            int raw_idx = fr_tab == 0 ? sorted_idx[fr_sel] : fr_sel;
            const OcFriend* fx = friendAt(f, fr_tab, raw_idx);
            fr_menu = 1;
            fr_msel = 0;
            fr_mact = 0;
            fr_menu_tab = fr_tab;
            snprintf(fr_menu_code, sizeof fr_menu_code, "%s", fx->code);
            snprintf(fr_menu_name, sizeof fr_menu_name, "%s", fx->name);
            menu_fx = fx;
            menu_raw = raw_idx;
            sfxForward();
        }
    }

    chromeHeader("FRIENDS", oc_account()->code);
    for (i = 0; i < 4; i++) {
        float x = SCR_L + (float) i * 104;
        bool s = i == fr_tab;
        mnTouch_Tab(x, 68, 100, 36, s);
        ui_panel(x, 74, 100, 24, 8, s ? 0 : 1, s ? (GXColor) C_ORANGE : (GXColor) RGBA(0x08, 0x10, 0x38, 0xB8), RGBA(0x40, 0x58, 0xA0, 0xC0));
        snprintf(hdr, sizeof hdr, "%s", tabs[i]);
        if (i == 1 && f->state == OC_READY && f->request_count) snprintf(hdr, sizeof hdr, "REQUESTS %d", f->request_count);
        ui_text(A_CENTER, x + 50, 79, 0.40f, s ? (GXColor) C_INK : (GXColor) C_GOLD, "%s", hdr);
    }
    if (f->state == OC_READY && f->invite_count) {
        ui_text(A_RIGHT, SCR_R, 80, 0.42f, C_YELLOW, "%d INVITE%s", f->invite_count, f->invite_count > 1 ? "S" : "");
    }
    infoPanel(SCR_L - 8, 104, SCR_W + 16, 312);
    if (f->state != OC_READY) {
        if (f->state == OC_ERROR) {
            char l1[96], l2[96];
            wrapTwoLines(oc_error(), 46, l1, sizeof l1, l2, sizeof l2);
            ui_text(A_CENTER, 320, 210, 0.52f, C_RED, "COULDN'T LOAD YOUR FRIENDS");
            ui_text(A_CENTER, 320, 242, 0.38f, C_GREY, "%s", l1);
            if (l2[0]) ui_text(A_CENTER, 320, 262, 0.38f, C_GREY, "%s", l2);
            ui_text(A_CENTER, 320, 294, 0.42f, C_GOLD, "PRESS %s TO RETRY", vitaBtnName("A"));
        } else spinner(320, 250, 20);
    } else if (n == 0) {
        ui_text(A_CENTER, 320, 220, 0.6f, C_WHITE, fr_tab == 0 ? "NO FRIENDS YET" : fr_tab == 1 ? "NO REQUESTS" : fr_tab == 2 ? "NOBODY RECENTLY" : "NOBODY BLOCKED");
        ui_text(A_CENTER, 320, 250, 0.42f, C_GREY, "%s", fr_tab == 0 ? (snprintf(fr_hint, sizeof fr_hint, "PRESS %s TO ADD ONE BY CONNECT CODE.", vitaBtnName("X")), fr_hint) : fr_tab == 1 ? "PLAYERS WHO ADD YOU SHOW UP HERE." : fr_tab == 2 ? "PLAY A MATCH AND THEY SHOW UP HERE." : "PLAYERS YOU BLOCK SHOW UP HERE.");
    } else {
        for (i = 0; i < vis && fr_top + i < n; i++) {
            int row = fr_top + i;
            int raw_idx = fr_tab == 0 ? sorted_idx[row] : row;
            const OcFriend* fx = friendAt(f, fr_tab, raw_idx);
            float y = 112 + (float) i * 42;
            bool s = row == fr_sel;
            if (s) snprintf(fr_shown, sizeof fr_shown, "%s", fx->code);
            rowBar(SCR_L, y, SCR_W, 38, s);
            ui_disc(SCR_L + 18, y + 19, 6, fr_tab == 0 ? presenceColor(fx->presence) : fr_tab == 2 ? (GXColor) C_CYAN : fr_tab == 3 ? (GXColor) C_DIM : (GXColor) C_YELLOW);
            ui_text(A_LEFT, SCR_L + 36, y + 3, 0.55f, s ? (GXColor) C_DARK : (GXColor) C_GOLD, "%.12s", fx->name);
            if (fr_tab == 0) {
                ui_text(A_LEFT, SCR_L + 36, y + 22, 0.34f, s ? (GXColor) C_DARK : presenceColor(fx->presence), "%s", presenceText(fx->presence, fx->status));
                if (inviteRoom(fx->code)) {
                    ui_text(A_RIGHT, SCR_R - 14, y + 11, 0.44f, s ? (GXColor) C_DARK : (GXColor) C_YELLOW, "INVITED YOU");
                } else if (fx->room[0]) {
                    ui_text(A_RIGHT, SCR_R - 14, y + 11, 0.44f, s ? (GXColor) C_DARK : (GXColor) C_GREEN, "JOINABLE");
                } else if (fx->tier >= 0) {
                    char t[24]; tierText(t, sizeof t, fx->tier, 1);
                    ui_text(A_RIGHT, SCR_R - 14, y + 11, 0.44f, s ? (GXColor) C_DARK : tierColor(fx->tier), "%s", t);
                }
            } else if (fr_tab == 2) {
                int64_t lms = 0; int games = 0, age = 0; bool is_fr = false;
                char ago[16] = "";
                if (hdsvc_recent_meta_get && hdsvc_recent_meta_get(raw_idx, &lms, &games, &age, &is_fr) && games > 0) {
                    formatAge(age, ago, sizeof ago);
                    ui_text(A_LEFT, SCR_L + 36, y + 22, 0.34f, s ? (GXColor) C_DARK : (GXColor) C_DIM, "%s  -  %d GAME%s  -  %s", fx->code, games, games == 1 ? "" : "S", ago);
                } else {
                    is_fr = isFriendCode(fx->code);
                    ui_text(A_LEFT, SCR_L + 36, y + 22, 0.34f, s ? (GXColor) C_DARK : (GXColor) C_DIM, "%s", fx->code);
                }
                if (is_fr) ui_text(A_RIGHT, SCR_R - 14, y + 11, 0.40f, s ? (GXColor) C_DARK : (GXColor) C_GREEN, "FRIEND");
            } else {
                ui_text(A_LEFT, SCR_L + 36, y + 22, 0.34f, s ? (GXColor) C_DARK : (GXColor) C_DIM, "%s", fx->code);
            }
        }
    }
    if (f->state == OC_READY && fr_tab < 2 && f->sent_count > 0 && n < vis) {   /* requests nobody has answered yet */
        char who[80] = "";
        for (i = 0; i < f->sent_count && i < 4; i++) snprintf(who + strlen(who), sizeof who - strlen(who), "%s%.10s", i ? ", " : "", f->sent[i]);
        if (f->sent_count > 4) snprintf(who + strlen(who), sizeof who - strlen(who), " +%d", f->sent_count - 4);
        ui_text(A_CENTER, 320, 394, 0.38f, C_DIM, "WAITING FOR AN ANSWER: %s", who);
    }
    if (fr_menu && menu_fx != NULL) {
        const OcFriend* fx = menu_fx;
        int raw_idx = menu_raw;
        bool rec_is_fr = false;
        int acts[6];
        const char* labels[6];
        int mn;
        float my = 112;
        if (fr_tab == 2) {
            int64_t lms = 0; int games = 0, age = 0;
            if (!hdsvc_recent_meta_get || !hdsvc_recent_meta_get(raw_idx, &lms, &games, &age, &rec_is_fr)) rec_is_fr = isFriendCode(fx->code);
        }
        mn = buildFriendMenu(fr_tab, fx, rec_is_fr, acts, labels);
        if (fr_msel >= mn) fr_msel = mn - 1;
        fr_mrow = fr_msel;
        fr_mact = acts[fr_msel];
        infoPanel(340, my, 240, 44 + (float) mn * 34);
        ui_text(A_LEFT, 354, my + 10, 0.42f, C_ORANGE, "%.14s", fx->name);
        for (i = 0; i < mn; i++) {
            bool s = i == fr_msel;
            rowBar(350, my + 34 + (float) i * 34, 220, 28, s);
            ui_text(A_LEFT, 362, my + 38 + (float) i * 34, 0.46f, s ? (GXColor) C_DARK : (GXColor) C_GOLD, "%s", labels[i]);
        }
    }
    if (f->state == OC_ERROR) chromeFooter(NULL, pr_err, 2);
    else chromeFooter(NULL, pr, 5);
}

/* ======================================================================== */
/* RANKED                                                                   */
/* ======================================================================== */
static int ranked_sel;
static int ranked_status_t;

static void rankedEnter(void) { ranked_sel = 0; ranked_status_t = 0; oc_profile_request(NULL); oc_status_request(); }

static void rankedFrame(u32 in)
{
    const OcProfile* p = oc_profile();
    const OcStatus* st = oc_status();
    Prompt pr[] = { { "A", "FIND A SET" }, { "B", "BACK" } };
    Prompt pr_err[] = { { "A", "RETRY" }, { "B", "BACK" } };
    char t[32];
    int i;

    if (hub_open && !want_exit && nav_n > 0 && nav[nav_n - 1] == S_RANKED && !dlg.on && wait_for == W_NONE && kb_why == K_NONE && ++ranked_status_t >= 60 * 60) {
        ranked_status_t = 0;
        oc_status_request();
    }
    if (in & MenuInput_Confirm) {
        if (p->state == OC_ERROR) { oc_profile_request(NULL); oc_status_request(); sfxForward(); }
        else if (p->state == OC_READY && p->cooldown_sec > 0) sfxError();
        else startSearch(OC_Q_RANKED, true);
    } else if (in & MenuInput_Back) back();

    chromeHeader("RANKED", oc_account()->code);
    infoPanel(SCR_L - 8, 80, 330, 250);
    if (p->state == OC_ERROR) {
        ui_text(A_CENTER, 190, 178, 0.48f, C_RED, "COULDN'T LOAD YOUR RANK");
        ui_text(A_CENTER, 190, 206, 0.34f, C_GREY, "%.34s", oc_error());
        ui_text(A_CENTER, 190, 232, 0.38f, C_GOLD, "PRESS %s TO RETRY", vitaBtnName("A"));
    } else if (p->state != OC_READY) { spinner(190, 200, 20); }
    else {
        tierText(t, sizeof t, p->tier, p->division);
        ui_text(A_LEFT, SCR_L + 12, 92, 0.42f, C_DIM, "YOUR RANK");
        ui_text(A_LEFT, SCR_L + 12, 112, 0.8f, tierColor(p->tier), "%s", t);
        tierEmblem(SCR_L + 248, 92, 74, p->tier, p->division);
        if (p->placed) {
            ui_text(A_LEFT, SCR_L + 12, 156, 0.7f, C_WHITE, "%d", p->rating);
            ui_text(A_LEFT, SCR_L + 100, 166, 0.4f, C_GREY, "RATING");
            if (p->next_tier_rating) {
                float f = (float) (p->rating - (p->next_tier_rating - 150)) / 150.0f;
                ui_rect(SCR_L + 12, 198, 290, 8, RGBA(0x20, 0x30, 0x70, 0xC0));
                ui_rect(SCR_L + 12, 198, 290 * (f < 0 ? 0 : f > 1 ? 1 : f), 8, tierColor(p->tier));
                ui_text(A_LEFT, SCR_L + 12, 210, 0.36f, C_DIM, "%d TO NEXT TIER", p->next_tier_rating - p->rating);
            }
        } else {
            ui_text(A_LEFT, SCR_L + 12, 160, 0.5f, C_WHITE, "PLACEMENT SETS: %d LEFT", p->placements_left);
            for (i = 0; i < 5; i++) ui_disc(SCR_L + 20 + (float) i * 26, 206, 8, i < 5 - p->placements_left ? (GXColor) C_GOLD : (GXColor) RGBA(0x20, 0x30, 0x70, 0xFF));
        }
        ui_text(A_LEFT, SCR_L + 12, 252, 0.46f, C_GREY, "SET RECORD");
        ui_text(A_RIGHT, SCR_L + 302, 252, 0.46f, C_WHITE, "%d - %d", p->wins, p->losses);
        ui_text(A_LEFT, SCR_L + 12, 278, 0.46f, C_GREY, "WIN STREAK");
        ui_text(A_RIGHT, SCR_L + 302, 278, 0.46f, p->streak >= 3 ? (GXColor) C_YELLOW : (GXColor) C_WHITE, "%d", p->streak);
        ui_text(A_LEFT, SCR_L + 12, 304, 0.46f, C_GREY, "PEAK");
        ui_text(A_RIGHT, SCR_L + 302, 304, 0.46f, C_WHITE, "%d", p->peak);
    }
    /* rules + live queue activity card */
    infoPanel(390, 80, 210, 250);
    ui_text(A_LEFT, 404, 90, 0.44f, C_ORANGE, "HOW IT WORKS");
    ui_text(A_LEFT, 404, 114, 0.38f, C_WHITE, "BEST OF 3 SETS");
    ui_text(A_LEFT, 404, 134, 0.38f, C_WHITE, "STAGE STRIKE 1-2-1");
    ui_text(A_LEFT, 404, 154, 0.38f, C_WHITE, "4 STOCKS, 8 MIN, UCF");
    ui_text(A_LEFT, 404, 174, 0.38f, C_WHITE, "LOSER COUNTERPICKS");
    ui_rect(404, 198, 182, 1, RGBA(0xF7, 0x94, 0x1D, 0x90));
    ui_text(A_LEFT, 404, 206, 0.42f, C_ORANGE, "LIVE QUEUE");
    if (st->state == OC_READY) {
        ui_text(A_LEFT, 404, 230, 0.40f, C_GOLD, "RANKED QUEUE");
        ui_text(A_RIGHT, 586, 230, 0.44f, st->searching_ranked > 0 ? (GXColor) C_GREEN : (GXColor) C_GREY, "%d", st->searching_ranked);
        ui_text(A_LEFT, 404, 252, 0.40f, C_GOLD, "IN MATCH");
        ui_text(A_RIGHT, 586, 252, 0.44f, C_CYAN, "%d", st->in_match);
        ui_text(A_LEFT, 404, 274, 0.40f, C_GOLD, "ONLINE NOW");
        ui_text(A_RIGHT, 586, 274, 0.44f, C_WHITE, "%d", st->online);
    } else {
        ui_text(A_LEFT, 404, 240, 0.36f, C_DIM, "CHECKING ACTIVITY...");
    }
    ui_text(A_LEFT, 404, 304, 0.32f, C_DIM, "LEAVING EARLY: COOLDOWN.");
    /* the big button */
    {
        bool cool = p->state == OC_READY && p->cooldown_sec > 0;
        bool mod_blk = p->state != OC_ERROR && !cool && gameplayModsActive();
        rowBar(SCR_L + 60, 350, 440, 48, !cool && !mod_blk);
        ui_text(A_CENTER, 320, 365, 0.72f, (cool || mod_blk) ? (GXColor) C_DIM : (GXColor) C_DARK, "%s",
                p->state == OC_ERROR ? "RETRY" : cool ? "COOLING DOWN" : mod_blk ? "MODS ACTIVE" : "FIND A RANKED SET");
        if (cool) ui_text(A_CENTER, 320, 404, 0.4f, C_RED, "TRY AGAIN IN %d:%02d", p->cooldown_sec / 60, p->cooldown_sec % 60);
        else if (mod_blk) ui_text(A_CENTER, 320, 404, 0.36f, C_YELLOW, "REMOVE GAMEPLAY / STAGE MODS FROM MODS/ FOR RANKED");
    }
    chromeFooter(NULL, p->state == OC_ERROR ? pr_err : pr, 2);
}

/* ======================================================================== */
/* STAGE STRIKE / COUNTERPICK                                               */
/* ======================================================================== */
static int strike_sel;
static int strike_t;
static int ready_t;
static char launched_room[8];       /* the room whose start press was launched from (guests) */
static bool resume_set;             /* open on the ranked set's stage pick (a ranked set goes on after a game) */
void mnOnlineHub_ResumeSet(bool on) { resume_set = on; if (!on) { ranked_launched_game = 0; ranked_launched_match[0] = 0; } }

static bool rankedStillCounting(const OcSet* s)
{
    const char* cur_mid = hdsvc_match_id ? hdsvc_match_id() : NULL;
    if (ranked_launched_match[0] != '\0') {
        if (cur_mid && cur_mid[0] != '\0') return strcmp(cur_mid, ranked_launched_match) == 0;
        return ranked_launched_game > 0 && s->game == ranked_launched_game;
    }
    return ranked_launched_game > 0 && s->game == ranked_launched_game;
}

static void strikeEnter(void) { strike_sel = 0; strike_t = 0; ready_t = 0; (void) oc_set(); }

static void splitName(const char* n, char* a, char* b)
{
    const char* sp = strrchr(n, ' ');
    a[0] = b[0] = 0;
    if (sp && strlen(n) > 9) { snprintf(a, 20, "%.*s", (int) (sp - n), n); snprintf(b, 20, "%s", sp + 1); }
    else snprintf(a, 20, "%s", n);
}

static void leaveCompletedSet(bool to_ranked)
{
    oc_room_leave();
    if (hdsvc_clear_set) hdsvc_clear_set();
    ranked_launched_game = 0;
    ranked_launched_match[0] = 0;
    sfxForward();
    goHub();
    if (to_ranked) go(S_RANKED);
}

static void strikeFrame(u32 in)
{
    const OcSet* s = oc_set();
    const OcRoomView* rv = oc_room();
    Prompt pr[] = { { "<>", "MOVE" }, { "A", "STRIKE" }, { "B", "FORFEIT" } };
    Prompt pr_wait[] = { { "B", "FORFEIT" } };
    Prompt pr_done[] = { { "A", "BACK TO RANKED" }, { "B", "HUB" } };
    Prompt pr_hub[] = { { "A", "HUB" }, { "B", "BACK" } };
    Prompt pr2[] = { { "A", "OK" } };
    int i, n = s->pool_n;
    bool pick = s->phase == OC_SET_PICK;

    strike_t++;
    chromeHeader(s->state == OC_READY && s->phase == OC_SET_DONE ? "SET COMPLETE" : pick ? "PICK A STAGE" : "STAGE STRIKE", oc_account()->code);
    if (s->state != OC_READY) {
        if (rv->state != OC_READY) {
            infoPanel(110, 130, 420, 180);
            ui_text(A_CENTER, 320, 160, 0.6f, C_ORANGE, "SET ENDED");
            ui_text(A_CENTER, 320, 212, 0.44f, C_GREY, "THE RANKED ROOM CLOSED.");
            ui_text(A_CENTER, 320, 250, 0.42f, C_WHITE, "CHECK YOUR PROFILE FOR RESULTS.");
            chromeFooter(NULL, pr_hub, 2);
            if (in & (MenuInput_Confirm | MenuInput_Back)) leaveCompletedSet(false);
            return;
        }
        spinner(320, 240, 22);
        ui_text(A_CENTER, 320, 280, 0.42f, C_GREY, "SYNCING SET STATE...");
        chromeFooter(NULL, pr_wait, 1);
        if (in & MenuInput_Back) dlgConfirm("LEAVE THIS RANKED SET?", "LEAVING MAY COST RATING AND ADD A COOLDOWN.", DA_FORFEIT, NULL);
        return;
    }
    if (s->phase == OC_SET_DONE) {
        bool draw = s->wins[0] == s->wins[1];
        infoPanel(100, 110, 440, 224);
        ui_text(A_CENTER, 320, 128, 0.52f, C_ORANGE, "RANKED SET COMPLETE");
        ui_text(A_CENTER, 320, 174, 1.0f, draw ? (GXColor) C_YELLOW : s->you_won_set ? (GXColor) C_GREEN : (GXColor) C_RED,
                draw ? "NO CONTEST" : s->you_won_set ? "YOU WIN" : "YOU LOSE");
        ui_text(A_CENTER, 320, 230, 0.62f, C_WHITE, "%d - %d  VS %s", s->wins[0], s->wins[1], s->opponent[0] ? s->opponent : "OPPONENT");
        if (s->rating_change) {
            ui_text(A_CENTER, 320, 276, 0.54f, s->rating_change > 0 ? (GXColor) C_GREEN : (GXColor) C_RED, "RATING %+d", s->rating_change);
        } else if (!draw) {
            ui_text(A_CENTER, 320, 276, 0.44f, C_GREY, "RESULT RECORDED");
        }
        chromeFooter("Press Confirm to queue Ranked again, or Back to return to the Hub.", pr_done, 2);
        if (in & MenuInput_Confirm) leaveCompletedSet(true);
        else if (in & MenuInput_Back) leaveCompletedSet(false);
        return;
    }
    if (s->phase == OC_SET_READY && rankedStillCounting(s)) {
        if (rv->state != OC_READY) {
            infoPanel(110, 130, 420, 180);
            ui_text(A_CENTER, 320, 160, 0.6f, C_ORANGE, "SET ENDED");
            ui_text(A_CENTER, 320, 212, 0.44f, C_GREY, "THE MATCH RESULT HAS SETTLED.");
            chromeFooter(NULL, pr_hub, 2);
            if (in & (MenuInput_Confirm | MenuInput_Back)) leaveCompletedSet(false);
            return;
        }
        /* the game just played: the service is still settling its result (both sides reported); the pick for the next game comes next */
        ui_text(A_CENTER, 320, 220, 0.5f, C_ORANGE, "GAME %d IS BEING COUNTED", s->game);
        spinner(320, 280, 18);
        chromeFooter("Waiting for the service to verify the game result.", pr_wait, 1);
        if (in & MenuInput_Back) dlgConfirm("LEAVE THIS RANKED SET?", "LEAVING MAY COST RATING AND ADD A COOLDOWN.", DA_FORFEIT, NULL);
        return;
    }
    if (s->phase == OC_SET_READY) {
        infoPanel(110, 120, 420, 200);
        ui_text(A_CENTER, 320, 140, 0.5f, C_ORANGE, "GAME %d", s->game);
        if (oaStageIcon(s->stage) != NULL) {
            ui_rect(110 + 28, 158, 136, 118, RGBA(0, 0, 0, 0xFF));
            ui_tex(oaStageIcon(s->stage), 110 + 30, 160, 132, 114, 0, 0, 1, 1, (GXColor) RGBA(0xFF, 0xFF, 0xFF, 0xFF));
            if (oaStageName(s->stage) != NULL) ui_tex(oaStageName(s->stage), 320, 170, 190, 47.5f, 0, 0, 1, 1, (GXColor) RGBA(0xFF, 0xFF, 0xFF, 0xFF));
            else ui_text(A_LEFT, 320, 180, 0.6f, C_WHITE, "%s", stageName(s->stage));
            ui_text(A_LEFT, 328, 240, 0.5f, C_GREY, "VS %s", s->opponent);
        } else {
            ui_text(A_CENTER, 320, 180, 0.9f, C_WHITE, "%s", stageName(s->stage));
            ui_text(A_CENTER, 320, 240, 0.5f, C_GREY, "VS %s", s->opponent);
        }
        chromeFooter("The stage is set. Pick your character next.", pr2, 1);
        /* both players launch when the stage is set (A, or on its own after a moment); the transport waits for the other side */
        if ((in & MenuInput_Confirm) || ++ready_t > 90) {
            const char* cur_mid = hdsvc_match_id ? hdsvc_match_id() : NULL;
            ranked_launched_game = s->game;
            snprintf(ranked_launched_match, sizeof ranked_launched_match, "%s", cur_mid ? cur_mid : "");
            ready_t = 0;
            if (!gmOnline_HubLaunch(HUB_LAUNCH_RANKED, NULL)) {
                ranked_launched_game = 0;
                ranked_launched_match[0] = 0;
                if (gameplayModsActive()) {
                    goHub();
                    notice(k_gameplay_mod_notice);
                    dlgMessage("GAMEPLAY / STAGE MODS ACTIVE.", "REMOVE THEM FROM MODS/ FOR RANKED & QUICK JOIN.");
                } else {
                    dlgMessage("THE SET COULDN'T START.", "TRY AGAIN IN A MOMENT.");
                }
            }
        }
        return;
    }
    if (in & MenuInput_Back) {
        dlgConfirm("FORFEIT THIS RANKED SET?", "LEAVING COSTS RATING AND ADDS A COOLDOWN.", DA_FORFEIT, NULL);
    }
    {
        int bans = 0;
        for (i = 0; i < n; i++) if (s->banned[i]) bans++;
        ui_text(A_LEFT, SCR_L, 76, 0.5f, C_WHITE, "GAME %d", s->game);
        ui_text(A_LEFT, SCR_L + 80, 76, 0.5f, C_GREY, "%d - %d  VS %s", s->wins[0], s->wins[1], s->opponent);
        ui_text(A_RIGHT, SCR_R, 76, 0.5f, s->deadline_sec < 15 ? (GXColor) C_RED : (GXColor) C_GOLD, "%d:%02d", s->deadline_sec / 60, s->deadline_sec % 60);
        ui_text(A_CENTER, 320, 104, 0.6f, s->your_turn ? (GXColor) C_YELLOW : (GXColor) C_GREY,
                s->your_turn ? (pick ? "YOUR PICK" : "YOUR TURN: STRIKE A STAGE") : "%s IS CHOOSING...", s->your_turn ? "" : s->opponent);
        if (s->your_turn && n > 0) {
            if (strike_sel >= n) strike_sel = 0;
            if (in & MenuInput_Left) { do { strike_sel = (strike_sel + n - 1) % n; } while (s->banned[strike_sel] && bans < n - 1); sfxMove(); }
            if (in & MenuInput_Right) { do { strike_sel = (strike_sel + 1) % n; } while (s->banned[strike_sel] && bans < n - 1); sfxMove(); }
            if ((in & MenuInput_Confirm) && !s->banned[strike_sel]) {
                if (pick) oc_set_pick(s->pool[strike_sel]); else oc_set_strike(s->pool[strike_sel]);
                sfxForward();
            }
        }
        for (i = 0; i < n; i++) {
            float w = 100, g = 10, x0 = 320 - ((float) n * w + (float) (n - 1) * g) / 2, x = x0 + (float) i * (w + g), y = 150;
            bool sel = s->your_turn && i == strike_sel;
            char l1[20], l2[20];
            GXColor hue = RGBA((u8) (0x30 + i * 23), (u8) (0x58 + (i * 41) % 60), (u8) (0xA0 - i * 12), 0xFF);
            splitName(stageName(s->pool[i]), l1, l2);
            ui_panel(x - (sel ? 3 : 0), y - (sel ? 3 : 0), w + (sel ? 6 : 0), 170 + (sel ? 6 : 0), 10, 2, RGBA(0x04, 0x08, 0x24, 0xE0), sel ? (GXColor) C_YELLOW : (GXColor) RGBA(0x58, 0x78, 0xC8, 0xD0));
            if (oaStageIcon(s->pool[i]) != NULL) {
                ui_rect(x + 5, y + 9, w - 10, 79, RGBA(0, 0, 0, 0xFF));
                ui_tex(oaStageIcon(s->pool[i]), x + 6, y + 10, w - 12, 77, 0, 0, 1, 1,
                       s->banned[i] ? (GXColor) RGBA(0x50, 0x50, 0x58, 0xFF) : (GXColor) RGBA(0xFF, 0xFF, 0xFF, 0xFF));
            } else {
                ui_rectg(x + 6, y + 8, w - 12, 90, s->banned[i] ? (GXColor) RGBA(0x28, 0x28, 0x30, 0xFF) : hue, RGBA(0x08, 0x10, 0x30, 0xFF));
            }
            if (oaStageName(s->pool[i]) != NULL) {
                ui_tex(oaStageName(s->pool[i]), x + 3, y + 98, w - 6, (w - 6) * 56.0f / 224.0f, 0, 0, 1, 1,
                       s->banned[i] ? (GXColor) C_DIM : (GXColor) RGBA(0xFF, 0xFF, 0xFF, 0xFF));
            } else {
                ui_text(A_CENTER, x + w / 2, y + 108, 0.4f, s->banned[i] ? (GXColor) C_DIM : (GXColor) C_WHITE, "%s", l1);
                if (l2[0]) ui_text(A_CENTER, x + w / 2, y + 126, 0.4f, s->banned[i] ? (GXColor) C_DIM : (GXColor) C_WHITE, "%s", l2);
            }
            if (s->banned[i]) ui_text(A_CENTER, x + w / 2, y + 36, 1.4f, C_RED, "X");
        }
        ui_text(A_CENTER, 320, 350, 0.4f, C_DIM, "%s", pick ? "THE LOSER OF THE LAST GAME PICKS" : "STARTER STRIKES 1, YOU STRIKE 2, STARTER STRIKES 1");
    }
    if (pick) pr[1].label = "PICK";
    chromeFooter(NULL, s->your_turn ? pr : pr_wait, s->your_turn ? 3 : 1);
}

/* ======================================================================== */
/* LEADERBOARDS                                                             */
/* ======================================================================== */
static int bd_kind, bd_sel, bd_top, bd_ch;
static const char* const bd_name[OC_BOARDS] = { "SEASON", "AROUND ME", "FRIENDS", "DAILY", "WEEKLY", "ALL-TIME", "BREAK THE TARGETS", "HOME-RUN CONTEST" };

static void boardsRequest(void)
{
    bool solo = bd_kind == OC_BOARD_TARGETS || bd_kind == OC_BOARD_HOMERUN;
    bd_sel = bd_top = 0;
    oc_board_request(bd_kind, solo ? bd_ch : -1);
}
static int bd_season;
static void boardsEnter(void) { bd_kind = OC_BOARD_SEASON; bd_ch = 2; bd_season = 0; oc_board_season(0); boardsRequest(); }

static void boardsFrame(u32 in)
{
    const OcBoard* b = oc_board();
    bool solo = bd_kind == OC_BOARD_TARGETS || bd_kind == OC_BOARD_HOMERUN;
    bool ladder = bd_kind == OC_BOARD_SEASON || bd_kind == OC_BOARD_AROUND || bd_kind == OC_BOARD_FRIENDS;
    bool can_open = false;
    const char* sel_code = NULL;
    int i, vis = 9;

    if (ladder && (in & MenuInput_YButton) && oc_board_seasons() > 0) {
        bd_season = (bd_season + 1) % (oc_board_seasons() + 1);
        oc_board_season(bd_season);
        sfxMove(); boardsRequest();
    }
    if (in & MenuInput_RTrigger) { bd_kind = (bd_kind + 1) % OC_BOARDS; sfxMove(); boardsRequest(); }
    if (in & MenuInput_LTrigger) { bd_kind = (bd_kind + OC_BOARDS - 1) % OC_BOARDS; sfxMove(); boardsRequest(); }
    if (solo && (in & MenuInput_XButton)) { bd_ch = (bd_ch + 1) % 26; sfxMove(); boardsRequest(); }
    if (b->state == OC_READY && b->count > 0) {
        if (bd_sel >= b->count) bd_sel = b->count - 1;
        menuNav(&bd_sel, b->count, in);
        scrollFix(&bd_top, bd_sel, vis, b->count);
        sel_code = hdsvc_board_code ? hdsvc_board_code(bd_sel) : NULL;
        can_open = b->rows[bd_sel].me || (sel_code != NULL && sel_code[0] != '\0');
    }
    if (in & MenuInput_Confirm) {
        if (b->state == OC_ERROR) {
            sfxForward();
            boardsRequest();
        } else if (b->state == OC_READY && b->count > 0) {
            if (b->rows[bd_sel].me) { openOwnProfile(); return; }
            else if (sel_code != NULL && sel_code[0]) { openPlayerProfile(sel_code); return; }
            else { sfxError(); notice("PROFILES ARE NOT LINKED ON ARCHIVED / ALL-TIME BOARDS"); }
        }
    } else if (in & MenuInput_Back) back();

    chromeHeader("LEADERBOARDS", oc_account()->code);
    if (b->state == OC_READY && b->my_rank > 0) {
        if (solo && b->my_value > 0) {
            if (bd_kind == OC_BOARD_TARGETS) ui_text(A_LEFT, SCR_L, 76, 0.42f, C_YELLOW, "YOUR RANK #%d (%d.%02d)", b->my_rank, b->my_value / 1000, (b->my_value % 1000) / 10);
            else ui_text(A_LEFT, SCR_L, 76, 0.42f, C_YELLOW, "YOUR RANK #%d (%d.%d FT)", b->my_rank, b->my_value / 10, b->my_value % 10);
        } else {
            ui_text(A_LEFT, SCR_L, 76, 0.44f, C_YELLOW, "YOUR RANK #%d", b->my_rank);
        }
    } else if (b->state == OC_READY && (bd_kind == OC_BOARD_SEASON || bd_kind == OC_BOARD_AROUND)) {
        ui_text(A_LEFT, SCR_L, 76, 0.38f, C_DIM, "YOUR RANK: UNPLACED");
    }
    ui_text(A_CENTER, 320, 74, 0.62f, C_GOLD, "< %s >", bd_name[bd_kind]);
    if (solo) ui_text(A_RIGHT, SCR_R, 76, 0.44f, C_CYAN, "%s", chName(bd_ch));
    else if (b->state == OC_READY && b->season) ui_text(A_RIGHT, SCR_R, 76, 0.4f, bd_season ? (GXColor) C_YELLOW : (GXColor) C_DIM, bd_season ? "SEASON %d  PAST" : "SEASON %d", b->season);
    infoPanel(SCR_L - 8, 104, SCR_W + 16, 312);
    ui_text(A_LEFT, SCR_L + 8, 110, 0.36f, C_DIM, "RANK");
    ui_text(A_LEFT, SCR_L + 108, 110, 0.36f, C_DIM, "PLAYER");
    if (solo) ui_text(A_RIGHT, SCR_R - 12, 110, 0.36f, C_DIM, "%s", bd_kind == OC_BOARD_TARGETS ? "TIME" : "DISTANCE");
    else if (bd_kind == OC_BOARD_DAILY || bd_kind == OC_BOARD_WEEKLY) ui_text(A_RIGHT, SCR_R - 12, 110, 0.36f, C_DIM, "SETS WON");
    else { ui_text(A_LEFT, 346, 110, 0.36f, C_DIM, "TIER"); ui_text(A_RIGHT, 504, 110, 0.36f, C_DIM, "RATING"); ui_text(A_RIGHT, SCR_R - 12, 110, 0.36f, C_DIM, "W-L"); }
    if (b->state != OC_READY) {
        if (b->state == OC_ERROR) {
            char l1[96], l2[96];
            wrapTwoLines(oc_error(), 46, l1, sizeof l1, l2, sizeof l2);
            ui_text(A_CENTER, 320, 210, 0.52f, C_RED, "COULDN'T LOAD THE BOARD");
            ui_text(A_CENTER, 320, 242, 0.38f, C_GREY, "%s", l1);
            if (l2[0]) ui_text(A_CENTER, 320, 262, 0.38f, C_GREY, "%s", l2);
            ui_text(A_CENTER, 320, 294, 0.42f, C_GOLD, "PRESS %s TO RETRY", vitaBtnName("A"));
        } else spinner(320, 260, 20);
    } else if (b->count == 0) {
        ui_text(A_CENTER, 320, 250, 0.5f, C_GREY, "NOBODY HERE YET");
    } else {
        for (i = 0; i < vis && bd_top + i < b->count; i++) {
            const OcBoardRow* r = &b->rows[bd_top + i];
            float y = 126 + (float) i * 31;
            bool s = bd_top + i == bd_sel;
            GXColor c = s ? (GXColor) C_DARK : r->me ? (GXColor) C_YELLOW : r->friend ? (GXColor) C_CYAN : (GXColor) C_WHITE;
            if (r->me && !s) ui_panel(SCR_L, y, SCR_W, 28, 6, 1, RGBA(0x50, 0x40, 0x08, 0xC0), RGBA(0xFF, 0xD2, 0x50, 0xC0));
            else rowBar(SCR_L, y, SCR_W, 28, s);
            ui_text(A_LEFT, SCR_L + 8, y + 4, 0.52f, r->rank <= 3 && !s ? (GXColor) C_GOLD : c, "%d", r->rank);
            chTagH(SCR_L + 44, y + 1, 26, r->ch, s);
            ui_text(A_LEFT, SCR_L + 108, y + 4, 0.52f, c, "%.12s", r->name);
            if (solo) {
                if (bd_kind == OC_BOARD_TARGETS) ui_text(A_RIGHT, SCR_R - 12, y + 4, 0.52f, c, "%d.%02d", r->value / 1000, (r->value % 1000) / 10);
                else ui_text(A_RIGHT, SCR_R - 12, y + 4, 0.52f, c, "%d.%d FT", r->value / 10, r->value % 10);
            } else if (bd_kind == OC_BOARD_DAILY || bd_kind == OC_BOARD_WEEKLY) {
                ui_text(A_RIGHT, SCR_R - 12, y + 4, 0.52f, c, "%d", r->value);
            } else {
                char t[24]; tierText(t, sizeof t, r->tier, 1);
                tierEmblem(336, y + 3, 22, r->tier, 1);
                ui_text(A_LEFT, 360, y + 6, 0.4f, s ? (GXColor) C_DARK : tierColor(r->tier), "%s", t);
                ui_text(A_RIGHT, 504, y + 4, 0.52f, c, "%d", r->rating);
                ui_text(A_RIGHT, SCR_R - 12, y + 6, 0.42f, s ? (GXColor) C_DARK : (GXColor) C_GREY, "%d-%d", r->wins, r->losses);
            }
        }
        if (b->count > vis) {
            float th = 280.0f * (float) vis / (float) b->count;
            float ty = 126.0f + (280.0f - th) * (float) bd_top / (float) (b->count - vis);
            ui_rect(SCR_R + 6, 126, 3, 280, RGBA(0x30, 0x40, 0x80, 0x90));
            ui_rect(SCR_R + 6, ty, 3, th, C_ORANGE);
        }
    }
    {
        Prompt pr_out[4];
        int pn = 0;
        if (b->state == OC_ERROR) { pr_out[pn].btn = "A"; pr_out[pn].label = "RETRY"; pn++; }
        else if (can_open) { pr_out[pn].btn = "A"; pr_out[pn].label = "PROFILE"; pn++; }
        pr_out[pn].btn = "L/R"; pr_out[pn].label = "BOARD"; pn++;
        if (b->state != OC_ERROR && solo) { pr_out[pn].btn = "X"; pr_out[pn].label = "CHAR"; pn++; }
        else if (b->state != OC_ERROR && ladder && oc_board_seasons() > 0) { pr_out[pn].btn = "Y"; pr_out[pn].label = "SEASON"; pn++; }
        pr_out[pn].btn = "B"; pr_out[pn].label = "BACK"; pn++;
        chromeFooter(can_open ? "Press Confirm to view player profile, add friend or place a Direct Call." : NULL, pr_out, pn);
    }
}

/* ======================================================================== */
/* PROFILE                                                                  */
/* ======================================================================== */
static void profileEnter(void)
{
    if (!prof_other) {
        oc_profile_request(NULL);
        oc_matches_request();
    }
}

static void profileFrame(u32 in)
{
    const OcProfile* p = oc_profile();
    const OcMatches* m = oc_matches();
    bool is_other = prof_other && p->state == OC_READY && strcmp(p->code, oc_account()->code) != 0;
    bool is_fr = is_other && isFriendCode(p->code);
    const char* froom = is_other ? friendRoomCode(p->code) : NULL;
    bool prof_err = p->state == OC_ERROR || (!prof_other && m->state == OC_ERROR);
    Prompt pr_out[4];
    int pn = 0;
    char t[32];
    int i;

    if (in & MenuInput_Back) { prof_other = false; prof_target[0] = 0; back(); return; }
    if (prof_err && (in & MenuInput_Confirm)) {
        if (p->state == OC_ERROR) oc_profile_request(prof_other && prof_target[0] ? prof_target : NULL);
        if (!prof_other && m->state == OC_ERROR) oc_matches_request();
        sfxForward();
    } else if (is_other) {
        if ((in & MenuInput_Confirm) && froom != NULL) { oc_room_join(froom, false); startWait(W_JOIN, "JOINING THEIR ROOM"); }
        else if ((in & MenuInput_XButton) && !is_fr && p->code[0]) { oc_friend_add(p->code); startWait(W_FRIENDADD, "SENDING THE REQUEST"); }
        else if ((in & MenuInput_YButton) && p->code[0]) { placeDirectCall(p->code); }
    }
    if (!prof_other && p->state == OC_IDLE) oc_profile_request(NULL);
    chromeHeader(is_other ? "PLAYER PROFILE" : "PROFILE", oc_account()->code);
    infoPanel(SCR_L - 8, 78, 270, 338);
    if (p->state == OC_ERROR) {
        ui_text(A_CENTER, 167, 212, 0.46f, C_RED, "COULDN'T LOAD PROFILE");
        ui_text(A_CENTER, 167, 240, 0.34f, C_GREY, "%.30s", oc_error());
        ui_text(A_CENTER, 167, 266, 0.38f, C_GOLD, "PRESS %s TO RETRY", vitaBtnName("A"));
    } else if (p->state != OC_READY) { spinner(167, 240, 20); }
    else {
        tierText(t, sizeof t, p->tier, p->division);
        ui_text(A_LEFT, SCR_L + 8, 88, 0.7f, C_WHITE, "%.12s", p->name);
        tierEmblem(SCR_L + 216, 86, 44, p->tier, p->division);
        ui_text(A_LEFT, SCR_L + 8, 120, 0.44f, C_DIM, "%s   %s", p->code, regionName(p->region));
        ui_rect(SCR_L + 8, 146, 246, 2, RGBA(0xF7, 0x94, 0x1D, 0x90));
        ui_text(A_LEFT, SCR_L + 8, 156, 0.7f, tierColor(p->tier), "%s", t);
        if (p->placed) ui_text(A_RIGHT, SCR_L + 254, 162, 0.56f, C_WHITE, "%d", p->rating);
        else ui_text(A_RIGHT, SCR_L + 254, 164, 0.4f, C_GREY, "%d PLACEMENTS LEFT", p->placements_left);
        ui_text(A_LEFT, SCR_L + 8, 200, 0.44f, C_GREY, "SETS"); ui_text(A_RIGHT, SCR_L + 254, 200, 0.44f, C_WHITE, "%d - %d", p->wins, p->losses);
        ui_text(A_LEFT, SCR_L + 8, 224, 0.44f, C_GREY, "THIS SEASON"); ui_text(A_RIGHT, SCR_L + 254, 224, 0.44f, C_WHITE, "%d - %d", p->season_wins, p->season_losses);
        ui_text(A_LEFT, SCR_L + 8, 248, 0.44f, C_GREY, "STREAK"); ui_text(A_RIGHT, SCR_L + 254, 248, 0.44f, C_WHITE, "%d  (BEST %d)", p->streak, p->best_streak);
        ui_text(A_LEFT, SCR_L + 8, 284, 0.44f, C_ORANGE, "MAINS");
        for (i = 0; i < 3; i++) {
            float y = 306 + (float) i * 34;
            if (p->mains[i].ch < 0) continue;
            chTagH(SCR_L + 8, y + 1, 30, p->mains[i].ch, false);
            ui_text(A_LEFT, SCR_L + 72, y + 2, 0.44f, C_WHITE, "%d%% USED", p->mains[i].usage_pct);
            ui_text(A_RIGHT, SCR_L + 254, y + 2, 0.44f, p->mains[i].win_pct >= 50 ? (GXColor) C_GREEN : (GXColor) C_GREY, "%d%% WIN", p->mains[i].win_pct);
            ui_rect(SCR_L + 72, y + 24, 182, 3, RGBA(0x20, 0x30, 0x70, 0xC0));
            ui_rect(SCR_L + 72, y + 24, 182.0f * (float) p->mains[i].usage_pct / 100.0f, 3, C_ORANGE);
        }
    }
    infoPanel(326, 78, 274, 338);
    if (prof_other) {
        ui_text(A_LEFT, 340, 88, 0.44f, C_ORANGE, "HEAD TO HEAD");
        if (p->state == OC_ERROR) {
            ui_text(A_CENTER, 463, 224, 0.44f, C_RED, "UNAVAILABLE");
            ui_text(A_CENTER, 463, 250, 0.36f, C_GREY, "PRESS %s TO RETRY", vitaBtnName("A"));
        } else if (p->state != OC_READY) {
            spinner(463, 240, 20);
        } else {
            int tot = p->h2h_wins + p->h2h_losses;
            ui_text(A_CENTER, 463, 128, 0.42f, C_GREY, "YOUR RECORD VS %.12s", p->name);
            ui_text(A_CENTER, 463, 158, 1.1f, tot == 0 ? (GXColor) C_DIM : p->h2h_wins >= p->h2h_losses ? (GXColor) C_GREEN : (GXColor) C_RED,
                    "%d - %d", p->h2h_wins, p->h2h_losses);
            if (tot > 0) {
                int pct = (p->h2h_wins * 100) / tot;
                ui_rect(352, 212, 222, 8, RGBA(0xA0, 0x38, 0x38, 0xD0));
                ui_rect(352, 212, 222.0f * (float) p->h2h_wins / (float) tot, 8, C_GREEN);
                ui_text(A_CENTER, 463, 228, 0.40f, C_WHITE, "%d%% WIN RATE (%d GAMES)", pct, tot);
            } else {
                ui_text(A_CENTER, 463, 218, 0.40f, C_DIM, "NO VERIFIED GAMES YET");
            }
            ui_rect(344, 266, 238, 1, RGBA(0x58, 0x78, 0xC8, 0xA0));
            ui_text(A_LEFT, 344, 280, 0.42f, C_ORANGE, "ACTIONS");
            if (froom != NULL) ui_text(A_LEFT, 344, 306, 0.40f, C_GREEN, "%s: JOIN THEIR OPEN ROOM", vitaBtnName("A"));
            ui_text(A_LEFT, 344, froom != NULL ? 330 : 308, 0.40f, C_CYAN, "%s: DIRECT CALL", vitaBtnName("Y"));
            if (is_fr) ui_text(A_LEFT, 344, froom != NULL ? 354 : 332, 0.40f, C_GREEN, "ALREADY ON YOUR FRIENDS LIST");
            else ui_text(A_LEFT, 344, froom != NULL ? 354 : 332, 0.40f, C_GOLD, "%s: ADD AS FRIEND", vitaBtnName("X"));
        }
    } else {
        ui_text(A_LEFT, 340, 88, 0.44f, C_ORANGE, "RECENT MATCHES");
        if (m->state == OC_ERROR) {
            ui_text(A_CENTER, 463, 218, 0.44f, C_RED, "COULDN'T LOAD MATCHES");
            ui_text(A_CENTER, 463, 246, 0.36f, C_GOLD, "PRESS %s TO RETRY", vitaBtnName("A"));
        } else if (m->state != OC_READY) spinner(463, 240, 20);
        else if (m->count == 0) ui_text(A_CENTER, 463, 230, 0.44f, C_GREY, "NO MATCHES YET");
        else for (i = 0; i < 8 && i < m->count; i++) {
            const OcMatch* mt = &m->rows[i];
            float y = 114 + (float) i * 37;
            char ago[16];
            formatAge(mt->age_min, ago, sizeof ago);
            ui_panel(334, y, 258, 33, 6, 1, RGBA(0x08, 0x10, 0x38, 0xB8), mt->result == 1 ? (GXColor) RGBA(0x30, 0xA0, 0x50, 0xC0) : (GXColor) RGBA(0xA0, 0x40, 0x40, 0xC0));
            ui_text(A_LEFT, 344, y + 7, 0.5f, mt->result == 1 ? (GXColor) C_GREEN : (GXColor) C_RED, "%s", mt->result == 1 ? "W" : "L");
            ui_text(A_LEFT, 366, y + 3, 0.44f, C_WHITE, "%.9s", mt->opp_name);
            {
                char on[48];
                size_t n;
                snprintf(on, sizeof on, "%s ON %s", chName(mt->opp_ch), stageName(mt->stage));
                n = strlen(on);
                ui_text(A_LEFT, 366, y + 19, n > 24 ? 0.3f * 24.0f / (float) n : 0.3f, C_DIM, "%s", on);
            }
            if (mt->rating_change) ui_text(A_RIGHT, 584, y + 3, 0.44f, mt->rating_change > 0 ? (GXColor) C_GREEN : (GXColor) C_RED, "%+d", mt->rating_change);
            ui_text(A_RIGHT, 584, y + 19, 0.3f, C_DIM, "%s", ago);
        }
    }
    if (prof_err) {
        pr_out[pn].btn = "A"; pr_out[pn].label = "RETRY"; pn++;
    } else if (is_other) {
        if (froom != NULL) { pr_out[pn].btn = "A"; pr_out[pn].label = "JOIN"; pn++; }
        if (!is_fr) { pr_out[pn].btn = "X"; pr_out[pn].label = "ADD FRIEND"; pn++; }
        pr_out[pn].btn = "Y"; pr_out[pn].label = "CALL"; pn++;
    }
    pr_out[pn].btn = "B"; pr_out[pn].label = "BACK"; pn++;
    chromeFooter(NULL, pr_out, pn);
}

/* ======================================================================== */
/* CONNECTION TEST                                                          */
/* ======================================================================== */
static void conntestEnter(void) { oc_conntest_start(); }

static void conntestFrame(u32 in)
{
    /* C54: display only the 4 measured steps (omit unmeasured NAT TYPE / PORT MAPPING) and wrap verdict cleanly inside panel. */
    static const int shown[4] = { OC_CT_WIFI, OC_CT_CLOCK, OC_CT_SERVER, OC_CT_RELAY };
    static const char* const label[4] = { "WI-FI", "CONSOLE CLOCK", "MELEE.PSVITA.DEV", "RELAY SERVER" };
    const OcConnTest* c = oc_conntest();
    Prompt pr[] = { { "A", "TEST AGAIN" }, { "B", "BACK" } };
    int i;
    if (in & MenuInput_Back) back();
    else if ((in & MenuInput_Confirm) && c->done) { oc_conntest_start(); sfxForward(); }
    chromeHeader("CONNECTION TEST", NULL);
    infoPanel(100, 86, 440, 224);
    for (i = 0; i < 4; i++) {
        int idx = shown[i];
        float y = 104 + (float) i * 48;
        int s = c->step[idx];
        GXColor ic = s == OC_STEP_OK ? (GXColor) C_GREEN : s == OC_STEP_WARN ? (GXColor) C_YELLOW : s == OC_STEP_FAIL ? (GXColor) C_RED : (GXColor) C_DIM;
        ui_panel(116, y, 408, 36, 6, 1, RGBA(0x08, 0x10, 0x38, 0xB8), RGBA(0x40, 0x58, 0xA0, 0xC0));
        if (s == OC_STEP_RUN) spinner(138, y + 18, 7);
        else ui_disc(138, y + 18, 7, ic);
        ui_text(A_LEFT, 158, y + 8, 0.50f, s == OC_STEP_WAIT ? (GXColor) C_DIM : (GXColor) C_GOLD, "%s", label[i]);
        if (s >= OC_STEP_OK) ui_text(A_RIGHT, 510, y + 10, 0.40f, ic, "%.24s", c->detail[idx]);
    }
    if (c->done) {
        char v1[96], v2[96];
        float sc1 = 0.40f, sc2 = 0.40f, need;
        wrapTwoLines(c->verdict, 42, v1, sizeof v1, v2, sizeof v2);
        need = (float) strlen(v1) * 20.0f * sc1;
        if (need > 416.0f) sc1 = sc1 * 416.0f / need;
        need = (float) strlen(v2) * 20.0f * sc2;
        if (need > 416.0f) sc2 = sc2 * 416.0f / need;
        infoPanel(100, 326, 440, 74);
        if (v2[0]) {
            ui_text(A_CENTER, 320, 342, sc1, C_WHITE, "%s", v1);
            ui_text(A_CENTER, 320, 368, sc2, C_WHITE, "%s", v2);
        } else {
            ui_text(A_CENTER, 320, 354, sc1, C_WHITE, "%s", v1);
        }
    }
    chromeFooter(NULL, pr, c->done ? 2 : 1);
    (void) pr;
}

/* ======================================================================== */
/* SETTINGS                                                                 */
/* ======================================================================== */
static int set_sel;
static const int region_list[6] = { 1, 2, 4, 8, 16, 32 };

static void settingsFrame(u32 in)
{
    /* A33: hide non-functional SAVE REPLAYS row for v1.0. */
    static const char* const label[] = { "DISPLAY NAME", "REGION", "CONNECTION", "INPUT DELAY", "PING DISPLAY", "CONNECTION TEST", "DELETE ONLINE ACCOUNT" };
    static const char* const desc[] = {
        "Change your name (2-10 chars). You can do this once a day.",
        "Your matchmaking region and room ping reference (JP/NA/EU/KR/OCE/SA).",
        "AUTO connects directly when it can. RELAY ONLY hides your address.",
        "AUTO adapts to the connection. Higher is safer on slow links.",
        "Show player names, ping and delay in the corner during a match.",
        "Check Wi-Fi, clock, the service and the relay.",
        "Remove your name, code, rank and friends from the service.",
    };
    static const int delays[] = { 0, 1, 2, 3, 4, 5, 6 };
    const OcAccount* ac = oc_account();
    Prompt pr[] = { { "A", "SELECT" }, { "<>", "CHANGE" }, { "B", "BACK" } };
    int i, dir = (in & MenuInput_Right) ? 1 : (in & MenuInput_Left) ? -1 : 0, di = 0, ri = 1;
    char v[7][24];

    for (i = 0; i < 7; i++) if (delays[i] == ac->input_delay) di = i;
    for (i = 0; i < 6; i++) if (region_list[i] == ac->region) ri = i;
    if (set_sel >= 7) set_sel = 6;
    menuNav(&set_sel, 7, in);
    if (in & MenuInput_Confirm) dir = dir ? dir : (set_sel == 0 || set_sel >= 5) ? 0 : 1;
    if (dir && set_sel == 1) {
        int nr = region_list[(ri + 6 + dir) % 6];
        if (hdsvc_set_region) hdsvc_set_region(nr);
        sfxMove();
    }
    if (dir && set_sel == 2) { oc_set_relay_only(!ac->relay_only); sfxMove(); }
    if (dir && set_sel == 3) { oc_set_input_delay(delays[(di + 7 + dir) % 7]); sfxMove(); }
    if (dir && set_sel == 4) { oc_set_ping_hud(!ac->ping_hud); sfxMove(); }
    if (in & MenuInput_Confirm) {
        if (set_sel == 0) {
            if (!ac->registered) go(S_NAME);
            else if (ac->rename_allowed_ms > 0) {
                int64_t sec = (ac->rename_allowed_ms + 999) / 1000;
                int hrs = (int) (sec / 3600);
                int mins = (int) ((sec % 3600) / 60);
                char l2[64];
                if (hrs >= 24) snprintf(l2, sizeof l2, "TRY AGAIN IN %dD %dH.", hrs / 24, hrs % 24);
                else if (hrs > 0) snprintf(l2, sizeof l2, "TRY AGAIN IN %dH %dM.", hrs, mins);
                else snprintf(l2, sizeof l2, "TRY AGAIN IN %dM %dS.", mins, (int) (sec % 60));
                dlgMessage("YOU CAN RENAME ONCE EVERY 24 HOURS.", l2);
            } else startKeyboard(K_RENAME, "NEW DISPLAY NAME", ac->name, 10);
        } else if (set_sel == 5) go(S_CONNTEST);
        else if (set_sel == 6) {
            if (!ac->registered) sfxError();
            else dlgConfirm("DELETE YOUR ONLINE ACCOUNT?", "YOUR RANK AND FRIENDS ARE REMOVED.", DA_DELETE, NULL);
        }
    } else if (in & MenuInput_Back) back();

    snprintf(v[0], 24, "%s", ac->registered ? ac->name : "REGISTER NAME");
    snprintf(v[1], 24, "%s", regionName(ac->region));
    snprintf(v[2], 24, "%s", ac->relay_only ? "RELAY ONLY" : "AUTO");
    if (ac->input_delay) snprintf(v[3], 24, "%d FRAMES", ac->input_delay); else snprintf(v[3], 24, "AUTO");
    snprintf(v[4], 24, "%s", ac->ping_hud ? "ON" : "OFF");
    v[5][0] = v[6][0] = 0;
    chromeHeader("ONLINE SETTINGS", ac->registered ? ac->code : "OFFLINE");
    for (i = 0; i < 7; i++) {
        float y = 84 + (float) i * 44;
        bool s = i == set_sel;
        bool dim_del = (i == 6 && !ac->registered);
        rowBar(SCR_L + 20, y, 520, 36, s);
        ui_text(A_LEFT, SCR_L + 40, y + 8, 0.52f, dim_del ? (GXColor) C_DIM : i == 6 ? (s ? (GXColor) C_DARK : (GXColor) C_RED) : s ? (GXColor) C_DARK : (GXColor) C_GOLD, "%s", label[i]);
        if (v[i][0]) ui_text(A_RIGHT, SCR_R - 30, y + 8, 0.52f, s ? (GXColor) C_DARK : (GXColor) C_WHITE, "%s", v[i]);
    }
    chromeFooter(desc[set_sel], pr, 3);
}

/* ======================================================================== */
/* FIRST-RUN NAME ENTRY                                                     */
/* ======================================================================== */
static char name_pick[16];
static int name_phase; /* 0 ask, 1 registered */

static void nameEnter(void) { name_pick[0] = 0; name_phase = 0; }

static void nameFrame(u32 in)
{
    const OcAccount* ac = oc_account();
    Prompt pr[] = { { "A", "TYPE NAME" }, { "L/R", "REGION" }, { "X", "LOCAL PLAY" }, { "B", "BACK" } };
    Prompt pr2[] = { { "A", "CONTINUE" } };
    int i, ri = 1;
    for (i = 0; i < 6; i++) if (region_list[i] == ac->region) ri = i;
    chromeHeader("WELCOME ONLINE", NULL);
    infoPanel(64, 74, 512, 342);
    if (name_phase == 1 && ac->registered) {
        ui_text(A_CENTER, 320, 112, 0.5f, C_ORANGE, "YOU'RE IN!");
        ui_text(A_CENTER, 320, 160, 0.46f, C_GREY, "YOUR CONNECT CODE");
        ui_text(A_CENTER, 320, 190, 1.2f, C_WHITE, "%s", ac->code);
        ui_text(A_CENTER, 320, 256, 0.42f, C_GREY, "FRIENDS USE THIS TO FIND YOU.");
        ui_text(A_CENTER, 320, 278, 0.42f, C_GREY, "YOU CAN RENAME ONCE A DAY IN SETTINGS.");
        chromeFooter(NULL, pr2, 1);
        if (in & MenuInput_Confirm) { notice("WELCOME, GOOD LUCK OUT THERE"); goHub(); sfxForward(); }
        return;
    }
    ui_text(A_CENTER, 320, 86, 0.5f, C_ORANGE, "CHOOSE YOUR NAME");
    ui_text(A_CENTER, 320, 114, 0.38f, C_GREY, "EVERYONE ONLINE SEES IT. 2-10 CHARS (A-Z 0-9 . _ -).");
    ui_panel(150, 140, 340, 52, 8, 2, RGBA(0x00, 0x00, 0x10, 0xE0), RGBA(0xF7, 0x94, 0x1D, 0xFF));
    if (name_pick[0]) ui_text(A_CENTER, 320, 148, 0.85f, C_WHITE, "%s", name_pick);
    else ui_text(A_CENTER, 320, 154, 0.58f, ((ui_frame / 30) & 1) ? (GXColor) C_DIM : (GXColor) C_GREY, "PRESS %s", vitaBtnName("A"));
    ui_text(A_CENTER, 320, 204, 0.46f, C_GOLD, "REGION:  < %s >", regionName(ac->region));
    /* B27: first-use online IP / privacy notice. */
    ui_rect(90, 232, 460, 1, RGBA(0x58, 0x78, 0xC8, 0xA0));
    ui_text(A_CENTER, 320, 240, 0.38f, C_ORANGE, "PRIVACY & ONLINE NOTICE");
    ui_text(A_CENTER, 320, 262, 0.35f, C_WHITE, "P2P MATCHES SHARE YOUR IP ADDRESS WITH OPPONENTS");
    ui_text(A_CENTER, 320, 280, 0.35f, C_GREY, "(ENABLE RELAY ONLY IN ONLINE SETTINGS TO HIDE IT).");
    ui_text(A_CENTER, 320, 302, 0.35f, C_GREY, "MELEE.PSVITA.DEV STORES YOUR NAME, RANK & MATCH RESULTS");
    ui_text(A_CENTER, 320, 320, 0.35f, C_DIM, "(USE DELETE ONLINE ACCOUNT IN SETTINGS TO REMOVE THEM).");
    ui_text(A_CENTER, 320, 346, 0.35f, C_DIM, "NAMES ARE CHECKED. KEEP IT FRIENDLY.");
    ui_text(A_CENTER, 320, 374, 0.36f, C_GREEN, "PRESS %s FOR OFFLINE LAN / NEARBY PLAY", vitaBtnName("X"));
    if (wait_for != W_REGISTER) {
        mnTouch_Button(150, 140, 340, 52, PAD_BUTTON_A);
        mnTouch_Button(110, 366, 420, 30, PAD_BUTTON_X);
    }
    chromeFooter(NULL, pr, 4);
    if (wait_for == W_REGISTER) return;
    if (in & (MenuInput_LTrigger | MenuInput_RTrigger)) {
        int dir = (in & MenuInput_RTrigger) ? 1 : -1;
        if (hdsvc_set_region) hdsvc_set_region(region_list[(ri + 6 + dir) % 6]);
        sfxMove();
    } else if (in & MenuInput_XButton) {
        go(S_DIRECT);
    } else if (in & MenuInput_Confirm) {
        if (!name_pick[0]) suggestName(name_pick, sizeof name_pick);
        startKeyboard(K_NAME, "DISPLAY NAME", name_pick, 10);
    } else if (in & MenuInput_Back) {
        back();
    }
}

#endif
/* Part 5: overlays, dispatch, scene entry points, the results-screen panel. */
#ifdef TARGET_PC

static void screenEnter(Scr s)
{
    switch (s) {
    case S_HUB: hubEnter(); break;
    case S_QUICK: quickEnter(); break;
    case S_ROOMS: roomsEnter(); break;
    case S_CREATE: createEnter(); break;
    case S_LOBBY: lobbyEnter(); break;
    case S_DIRECT: directEnter(); break;
    case S_FRIENDS: friendsEnter(); break;
    case S_RANKED: rankedEnter(); break;
    case S_STRIKE: strikeEnter(); break;
    case S_BOARDS: boardsEnter(); break;
    case S_PROFILE: profileEnter(); break;
    case S_CONNTEST: conntestEnter(); break;
    case S_NAME: nameEnter(); break;
    default: break;
    }
}

static void screenFrame(Scr s, u32 in)
{
    switch (s) {
    case S_HUB: hubFrame(in); break;
    case S_QUICK: quickFrame(in); break;
    case S_SEARCH: searchFrame(in); break;
    case S_ROOMS: roomsFrame(in); break;
    case S_CREATE: createFrame(in); break;
    case S_LOBBY: lobbyFrame(in); break;
    case S_DIRECT: directFrame(in); break;
    case S_FRIENDS: friendsFrame(in); break;
    case S_RANKED: rankedFrame(in); break;
    case S_STRIKE: strikeFrame(in); break;
    case S_BOARDS: boardsFrame(in); break;
    case S_PROFILE: profileFrame(in); break;
    case S_CONNTEST: conntestFrame(in); break;
    case S_SETTINGS: settingsFrame(in); break;
    case S_NAME: nameFrame(in); break;
    case S_SPECTATE: spectateFrame(in); break;
    case S_CALL: callFrame(in); break;
    case S_AFTER: after_t++; chromeHeader("RESULTS", NULL); afterPanel(in); break;
    default: break;
    }
}

/* ---- overlays ---------------------------------------------------------- */
static void drawModalFrame(float x, float y, float w, float h)
{
    float dx = ui_dx;
    ui_dx = 0;
    ui_rect(-240, 0, 1120, 480, RGBA(0, 0, 0x10, 0x98));
    ui_panel(x, y, w, h, 12, 3, RGBA(0x10, 0x0A, 0x04, 0xF2), RGBA(0xF7, 0x94, 0x1D, 0xFF)); /* the Tips panel */
    ui_dx = dx;
}

static void drawWaiting(void)
{
    /* D98: show cancel hint so players are never stuck waiting on a slow/dead request. */
    drawModalFrame(150, 182, 340, 116);
    spinner(188, 228, 14);
    ui_text(A_LEFT, 218, 218, 0.48f, C_WHITE, "%s", wait_msg);
    ui_text(A_CENTER, 320, 266, 0.36f, C_GREY, "PRESS %s TO CANCEL", vitaBtnName("B"));
}

/* ---- the keyboard -------------------------------------------------------
 * Text entry drawn and driven by the game itself, with the buttons or a finger. 1.2 and 1.3 depended on the console's system keyboard alone: it was not in
 * the program, and the prompt waited for it for ever. The system keyboard is now an extra ("VITA KEYBOARD"); every way out of it leads back here. */
extern int hd_ime_open(const char* title, const char* initial, int max_chars, int kind) __attribute__((weak));
extern int hd_ime_poll(char* out, int cap) __attribute__((weak));

typedef enum KbKind { KB_NAME, KB_CODE, KB_TEXT } KbKind;   /* a display name; a room or connect code (capitals only); free text */
enum { KBF_CANCEL, KBF_SHIFT, KBF_SYMBOLS, KBF_SPACE, KBF_DELETE, KBF_DONE, KBF_COUNT };
enum { KB_ROW_FN = 4, KB_ROW_SYSTEM = 5 };
#define KB_X 10.0f
#define KB_Y 142.0f
#define KB_PITCH_X 62.0f
#define KB_PITCH_Y 50.0f
#define KB_KEY_W 58.0f
#define KB_KEY_H 46.0f

static struct {
    KbKind kind;
    char title[32], text[84];
    int max, row, col, fn;
    bool upper, auto_lower, symbols, just_opened;
    bool sys, sys_abort;   /* the console's own keyboard is up; told to go away */
    int sys_t;
} kb;

static const char* const kb_keys[2][4] = {
    { "1234567890", "QWERTYUIOP", "ASDFGHJKL#", "ZXCVBNM.-_" },
    { "1234567890", "!?.,:'\"-_/", "#@&%+=*()<", "[]>       " },
};
static const struct { const char* label; float x, w; } kb_fn[KBF_COUNT] = {
    { "CANCEL", 10, 92 }, { "SHIFT", 106, 86 }, { "#+=", 196, 86 }, { "SPACE", 286, 146 }, { "DELETE", 436, 92 }, { "DONE", 532, 98 },
};

static bool kbAllows(char c)
{
    if (isAlnumChar(c)) return true;
    if (c == 0) return false;
    switch (kb.kind) {
    case KB_NAME: return strchr(" ._-", c) != NULL;
    case KB_CODE: return strchr(" #-", c) != NULL;
    default: return strchr(" '\",-.:#!?/+()*@%<>=[]&_", c) != NULL;   /* what the game's font draws (sanitize) */
    }
}
static char kbKeyAt(int row, int col)
{
    char c = kb_keys[kb.symbols][row][col];
    if (c == ' ' || !kbAllows(c)) return 0;
    if (c >= 'A' && c <= 'Z' && !kb.upper) c = (char) (c + 32);
    return c;
}
static bool kbFnEnabled(int f) { return f == KBF_SHIFT ? kb.kind != KB_CODE && !kb.symbols : f == KBF_SYMBOLS ? kb.kind == KB_TEXT : true; }
static bool kbHasSystem(void) { return hd_ime_open != NULL && hd_ime_poll != NULL; }

static void kbOpen(KbKind kind, const char* title, const char* initial, int max_len)
{
    memset(&kb, 0, sizeof kb);
    kb.kind = kind;
    kb.max = max_len < 1 ? 1 : max_len > (int) sizeof kb.text - 1 ? (int) sizeof kb.text - 1 : max_len;
    snprintf(kb.title, sizeof kb.title, "%s", title);
    snprintf(kb.text, sizeof kb.text, "%.*s", kb.max, initial ? initial : "");
    kb.upper = kind == KB_CODE || !kb.text[0];
    kb.auto_lower = kind != KB_CODE;
    kb.row = 1;
    kb.just_opened = true;
}
static void kbType(char c)
{
    size_t n = strlen(kb.text);
    if (c == 0 || !kbAllows(c) || (int) n >= kb.max || (c == ' ' && n == 0)) { sfxError(); return; }
    kb.text[n] = c;
    kb.text[n + 1] = 0;
    if (c >= 'A' && c <= 'Z' && kb.auto_lower) { kb.upper = false; kb.auto_lower = false; }   /* one capital, then small letters, until SHIFT says otherwise */
    sfxMove();
}
static void kbDelete(void)
{
    size_t n = strlen(kb.text);
    if (n == 0) return;
    do n--; while (n > 0 && ((unsigned char) kb.text[n] & 0xC0) == 0x80);   /* a whole character the system keyboard left here */
    kb.text[n] = 0;
    if (n == 0 && kb.kind != KB_CODE) kb.upper = kb.auto_lower = true;
    sfxMove();
}
static void kbSystem(void)
{
    if (!kbHasSystem() || (hd_ime_available != NULL && !hd_ime_available()) || hd_ime_open(kb.title, kb.text, kb.max, kb.kind == KB_TEXT) != 0) {
        sfxError();
        notice("THE VITA KEYBOARD IS NOT AVAILABLE");
        return;
    }
    kb.sys = true;
    kb.sys_abort = false;
    kb.sys_t = 0;
    sfxForward();
}
/* 0 = still typing, 1 = done, -1 = cancelled */
static int kbFunction(int f)
{
    if (!kbFnEnabled(f)) { sfxError(); return 0; }
    switch (f) {
    case KBF_CANCEL: sfxBack(); return -1;
    case KBF_SHIFT: kb.upper = !kb.upper; kb.auto_lower = false; sfxMove(); break;
    case KBF_SYMBOLS: kb.symbols = !kb.symbols; sfxMove(); break;
    case KBF_SPACE: kbType(' '); break;
    case KBF_DELETE: kbDelete(); break;
    case KBF_DONE: return 1;
    default: break;
    }
    return 0;
}
/* the usable key of the row nearest to a place on it */
static void kbSettle(float x)
{
    float best = 1e9f;
    int i;
    if (kb.row == KB_ROW_SYSTEM) return;
    for (i = 0; i < (kb.row == KB_ROW_FN ? KBF_COUNT : 10); i++) {
        float cx = kb.row == KB_ROW_FN ? kb_fn[i].x + kb_fn[i].w / 2 : KB_X + (float) i * KB_PITCH_X + KB_KEY_W / 2;
        float d = cx > x ? cx - x : x - cx;
        if (kb.row == KB_ROW_FN ? !kbFnEnabled(i) : kbKeyAt(kb.row, i) == 0) continue;
        if (d < best) { best = d; if (kb.row == KB_ROW_FN) kb.fn = i; else kb.col = i; }
    }
}
static float kbCursorX(void)
{
    return kb.row == KB_ROW_SYSTEM ? 540.0f : kb.row == KB_ROW_FN ? kb_fn[kb.fn].x + kb_fn[kb.fn].w / 2 : KB_X + (float) kb.col * KB_PITCH_X + KB_KEY_W / 2;
}
static void kbMove(int dx, int dy)
{
    if (dy != 0) {
        const float x = kbCursorX();
        const int rows = kbHasSystem() ? 6 : 5;
        kb.row = (kb.row + dy + rows) % rows;
        kbSettle(x);
    } else if (kb.row != KB_ROW_SYSTEM) {
        const int n = kb.row == KB_ROW_FN ? KBF_COUNT : 10;
        int i, at = kb.row == KB_ROW_FN ? kb.fn : kb.col;
        for (i = 0; i < n; i++) {
            at = (at + dx + n) % n;
            if (kb.row == KB_ROW_FN ? kbFnEnabled(at) : kbKeyAt(kb.row, at) != 0) break;
        }
        if (kb.row == KB_ROW_FN) kb.fn = at; else kb.col = at;
    }
    sfxMove();
}
static int kbPress(void)
{
    if (kb.row == KB_ROW_SYSTEM) { kbSystem(); return 0; }
    if (kb.row == KB_ROW_FN) return kbFunction(kb.fn);
    kbType(kbKeyAt(kb.row, kb.col));
    return 0;
}
/* a finger: the key under it is selected and pressed (the gaps belong to the nearest key) */
static int kbTap(float x, float y)
{
    if (y >= 76 && y < 136) {
        if (kbHasSystem() && x >= 440) { kb.row = KB_ROW_SYSTEM; return kbPress(); }
        return 0;
    }
    if (y < KB_Y - 4 || y >= KB_Y + 5 * KB_PITCH_Y + 6) return 0;
    kb.row = (int) ((y - (KB_Y - 2)) / KB_PITCH_Y);
    if (kb.row < 0) kb.row = 0;
    if (kb.row > KB_ROW_FN) kb.row = KB_ROW_FN;
    if (kb.row == KB_ROW_FN) {
        int i;
        kb.fn = KBF_COUNT - 1;
        for (i = 0; i < KBF_COUNT; i++) if (x < kb_fn[i].x + kb_fn[i].w + 2) { kb.fn = i; break; }
    } else {
        int c = (int) ((x - (KB_X - 2)) / KB_PITCH_X);
        int const was = kb.col;
        if (x < KB_X - 2) c = 0;
        if (c > 9) c = 9;
        kb.col = c;
        if (kbKeyAt(kb.row, c) == 0) { kb.col = was; kbSettle(x); return 0; }   /* an empty place */
    }
    return kbPress();
}
static void kbKeyBox(float x, float y, float w, float h, bool sel, bool on)
{
    if (sel) {
        ui_rect(x - 2, y - 2, w + 4, h + 4, C_WHITE);
        ui_rectg(x + 1, y + 1, w - 2, h - 2, RGBA(0xFF, 0xE0, 0x60, 0xFF), RGBA(0xFF, 0xB8, 0x20, 0xFF));
    } else ui_panel(x, y, w, h, 6, 1, on ? (GXColor) RGBA(0x10, 0x1C, 0x50, 0xF0) : (GXColor) RGBA(0x08, 0x0C, 0x24, 0xB0), on ? (GXColor) RGBA(0x50, 0x6C, 0xB8, 0xE0) : (GXColor) RGBA(0x28, 0x34, 0x60, 0x80));
}
static void kbDraw(void)
{
    static const Prompt pr[] = { { "A", "TYPE" }, { "X", "DELETE" }, { "Y", "SPACE" }, { "START", "DONE" }, { "B", "CANCEL" } };
    char count[16];
    size_t n = strlen(kb.text);
    const char* tail = n > 52 ? kb.text + n - 52 : kb.text;
    int r, c;
    ui_rect(-240, 0, 1120, 480, RGBA(0, 0, 0x10, 0xC0));
    snprintf(count, sizeof count, "%d/%d", (int) n, kb.max);
    if (toast.t > 0) { ui_hole[0] = 90; ui_hole[1] = 0; ui_hole[2] = 460; ui_hole[3] = 66; }   /* toastFrame shows a message up here */
    chromeHeader(kb.title, count);
    ui_hole[2] = 0.0f;
    {
        const float fw = kbHasSystem() ? 420.0f : 620.0f;
        const float sc = n > 20 ? 0.46f : 0.8f;
        ui_panel(KB_X, 82, fw, 48, 8, 2, RGBA(0x00, 0x00, 0x10, 0xF0), C_ORANGE);
        ui_text(A_LEFT, KB_X + 14, n > 20 ? 98 : 92, sc, C_WHITE, "%s%s", tail, ((ui_frame / 20) & 1) ? "_" : "");
        if (kbHasSystem()) {
            const bool s = kb.row == KB_ROW_SYSTEM;
            kbKeyBox(440, 82, 190, 48, s, true);
            ui_text(A_CENTER, 535, 99, 0.44f, s ? (GXColor) C_DARK : (GXColor) C_GOLD, "VITA KEYBOARD");
        }
    }
    for (r = 0; r < 4; r++) {
        for (c = 0; c < 10; c++) {
            const float x = KB_X + (float) c * KB_PITCH_X, y = KB_Y + (float) r * KB_PITCH_Y;
            const char k = kbKeyAt(r, c), raw = kb_keys[kb.symbols][r][c];
            const bool s = kb.row == r && kb.col == c && k != 0;
            if (raw == ' ') continue;
            kbKeyBox(x, y, KB_KEY_W, KB_KEY_H, s, k != 0);
            ui_text(A_CENTER, x + KB_KEY_W / 2, y + 13, 0.72f, k == 0 ? (GXColor) C_DIM : s ? (GXColor) C_DARK : (GXColor) C_WHITE, "%c", k ? k : raw);
        }
    }
    for (c = 0; c < KBF_COUNT; c++) {
        const float y = KB_Y + 4 * KB_PITCH_Y;
        const bool s = kb.row == KB_ROW_FN && kb.fn == c, on = kbFnEnabled(c);
        const bool lit = (c == KBF_SHIFT && kb.upper && kb.kind != KB_CODE && !kb.symbols);
        kbKeyBox(kb_fn[c].x, y, kb_fn[c].w, KB_KEY_H, s, on);
        ui_text(A_CENTER, kb_fn[c].x + kb_fn[c].w / 2, y + 16, 0.46f, !on ? (GXColor) C_DIM : s ? (GXColor) C_DARK : lit ? (GXColor) C_GREEN : (GXColor) C_GOLD,
                "%s", c == KBF_SYMBOLS && kb.symbols ? "ABC" : kb_fn[c].label);
    }
    chromeFooter(kb.kind == KB_TEXT ? "L: CAPITALS   R: SYMBOLS" : kb.kind == KB_NAME ? "L: CAPITALS" : NULL, pr, 5);
    mnTouch_Begin();   /* no spots: the finger is read as a place (kbTap) */
}
static void kbDrawSystem(void)
{
    drawModalFrame(130, 190, 380, 100);
    ui_text(A_CENTER, 320, 214, 0.5f, C_WHITE, "TYPE ON THE VITA KEYBOARD");
    ui_text(A_CENTER, 320, 250, 0.38f, C_GREY, "NOTHING THERE? PRESS %s", vitaBtnName("B"));
}
/* one frame of typing: 0 = still open, 1 = done (kb.text), -1 = cancelled */
static int kbFrame(u32 in)
{
    float tx_, ty_;
    const bool tapped = mnTouch_TakeTap(&tx_, &ty_);
    int r = 0;
    if (kb.just_opened) {   /* the press that opened it is still in `in` */
        kb.just_opened = false;
        return 0;
    }
    if (kb.sys) {
        char buf[sizeof kb.text] = "";
        r = hd_ime_poll(buf, sizeof buf);
        kb.sys_t++;
        if (r == 0) {
            if ((in & MenuInput_Back) && !kb.sys_abort) { kb.sys_abort = true; kb.sys_t = 0; if (hd_ime_abort != NULL) hd_ime_abort(); sfxBack(); }
            if (!kb.sys_abort || kb.sys_t < 60) { kbDrawSystem(); return 0; }   /* it gets a second to close; then this keyboard goes on without it */
        }
        kb.sys = false;
        if (r > 0 && !kb.sys_abort) { snprintf(kb.text, sizeof kb.text, "%s", buf); return 1; }
        if (r < 0 && !kb.sys_abort && kb.sys_t <= 2) { sfxError(); notice("THE VITA KEYBOARD IS NOT AVAILABLE"); }
        kbDraw();
        return 0;
    }
    if (in & MenuInput_StartButton) r = 1;
    else if (in & MenuInput_Back) { sfxBack(); r = -1; }
    else if (tapped) r = kbTap(tx_, ty_);
    else if (in & (MenuInput_Confirm | MenuInput_AButton)) r = kbPress();
    else if (gm_801A36C0(4) & PAD_BUTTON_X) kbDelete();   /* goes on while it is held, like a direction */
    else if (in & MenuInput_YButton) kbType(' ');
    else if (in & MenuInput_LTrigger) r = kbFunction(KBF_SHIFT);
    else if (in & MenuInput_RTrigger) r = kbFunction(KBF_SYMBOLS);
    else if (in & (MenuInput_Up | MenuInput_Down)) kbMove(0, (in & MenuInput_Up) ? -1 : 1);
    else if (in & (MenuInput_Left | MenuInput_Right)) kbMove((in & MenuInput_Left) ? -1 : 1, 0);
    if (kb.row < KB_ROW_FN ? kbKeyAt(kb.row, kb.col) == 0 : kb.row == KB_ROW_FN && !kbFnEnabled(kb.fn)) kbSettle(kbCursorX());   /* never on a key that does nothing (the other page, a tap on a grey one) */
    if (r == 0 && !kb.sys) kbDraw();
    return r;
}

static void startKeyboard(KbWhy why, const char* title, const char* initial, int max_len)
{
    kb_why = why;
    kbOpen(why == K_NAME || why == K_RENAME ? KB_NAME : why == K_JOINCODE || why == K_CALLCODE || why == K_FRIENDADD ? KB_CODE : KB_TEXT, title, initial, max_len);
}

static bool dlgFrame(u32 in)
{
    float y = 160, h = 160;
    int i;
    if (!dlg.on) return false;
    /* B1: swallow all input on the frame a confirmation/alert modal opens so the opening press never self-dismisses it. */
    if (dlg.just_opened) {
        dlg.just_opened = false;
        in = 0;
    }
    drawModalFrame(120, y, 400, h);
    for (i = 0; i < 3; i++) {
        if (dlg.msg[i][0]) {
            float sc = 0.48f, need = (float) strlen(dlg.msg[i]) * 20.0f * sc;
            if (need > 372.0f) sc = sc * 372.0f / need;
            if (sc < 0.32f) sc = 0.32f;
            ui_text(A_CENTER, 320, y + 26 + (float) i * 24, sc, i == 0 ? (GXColor) C_WHITE : (GXColor) C_GREY, "%s", dlg.msg[i]);
        }
    }
    if (dlg.yesno) {
        for (i = 0; i < 2; i++) {
            float x = 190 + (float) i * 140;
            bool s = dlg.sel == i;
            {
                float dx = ui_dx; ui_dx = 0;
                rowBar(x, y + h - 52, 120, 34, s);
                ui_dx = dx;
            }
            ui_text(A_CENTER, x + 60, y + h - 44, 0.56f, s ? (GXColor) C_DARK : (GXColor) C_GOLD, "%s", i == 0 ? "YES" : "NO");
        }
        if (in & (MenuInput_Left | MenuInput_Right)) { dlg.sel = 1 - dlg.sel; sfxMove(); }
        if (in & MenuInput_Back) { dlg.on = false; sfxBack(); }
        else if (in & MenuInput_Confirm) {
            bool yes = dlg.sel == 0;
            dlg.on = false;
            if (yes) {
                sfxForward();
                switch (dlg.action) {
                case DA_DELETE: oc_delete_account(); startWait(W_DELETE, "DELETING YOUR ACCOUNT"); break;
                case DA_FORFEIT:   /* a deliberate, confirmed quit of a ranked set: report a concede and leave with {"forfeit":true} */
                case DA_LEAVE:
                    if (dlg.action == DA_FORFEIT && hdnet_game_concede) hdnet_game_concede();
                    else oc_room_leave();
                    if (hdsvc_clear_set) hdsvc_clear_set();
                    ranked_launched_game = 0;
                    ranked_launched_match[0] = 0;
                    if (nav_n > 0 && nav[nav_n - 1] == S_STRIKE) goHub();
                    else back();
                    break;
                case DA_REMOVE: oc_friend_remove(dlg.arg); friendWait("REMOVING THE FRIEND", "FRIEND REMOVED"); break;
                case DA_CREATE_INSTEAD: go(S_CREATE); break;
                case DA_UNBLOCK: oc_friend_unblock(dlg.arg); friendWait("UNBLOCKING THE PLAYER", "PLAYER UNBLOCKED"); break;
                default: break;
                }
            } else sfxBack();
        }
    } else {
        float dx = ui_dx; ui_dx = 0;
        rowBar(260, y + h - 52, 120, 34, true);
        ui_dx = dx;
        ui_text(A_CENTER, 320, y + h - 44, 0.56f, C_DARK, "OK");
        if (in & (MenuInput_Confirm | MenuInput_Back)) { dlg.on = false; sfxBack(); }
    }
    return true;
}

/* `busy`: a keyboard, a box or a wait has the buttons, so START does not answer. The message then says what to do first, stays off the
 * keyboard's keys, and comes up once more when the player is free (for two minutes: an invite waits that long). */
static bool toastFrame(u32 in_raw, bool busy)
{
    char text[64], room[8];
    float k;
    if (oc_toast_take(text, sizeof text, room)) {
        snprintf(toast.text, sizeof toast.text, "%s", text);
        snprintf(toast.room, sizeof toast.room, "%s", room);
        toast.t = 300;
        toast.age = 0;
        toast.missed = false;
        sfxForward();
    }
    if (toast.missed && ++toast.age > 7200) toast.missed = false;
    if (!busy && toast.missed) {
        toast.missed = false;
        if (oc_room()->state == OC_READY && strcmp(oc_room()->code, toast.room) == 0) toast.t = 0;   /* already there */
        else toast.t = toast.t > 20 ? 271 : 300;   /* still on the screen: it only stays longer */
    }
    if (toast.t <= 0) return false;
    if (busy && toast.room[0]) toast.missed = true;
    toast.t--;
    k = easeOut(toast.t > 270 ? (float) (300 - toast.t) / 30.0f : toast.t < 20 ? (float) toast.t / 20.0f : 1.0f);
    {
        const bool calling = strstr(toast.text, "calling") != NULL;
        float dx = ui_dx, y = kb_why != K_NONE ? 16 - (1 - k) * 70 : 368 + (1 - k) * 70;   /* (the keys go down to 390) */
        ui_dx = 0;
        ui_panel(90, y, 460, 46, 10, 2, RGBA(0x18, 0x0E, 0x04, 0xF0), C_ORANGE);
        ui_quad(100, y + 9, 28, 28, 8, C_ORANGE);
        ui_text(A_CENTER, 116, y + 12, 0.7f, C_INK, "!");
        ui_text(A_LEFT, 142, y + 6, 0.46f, C_WHITE, "%.36s", toast.text);
        if (!toast.room[0]) ui_text(A_LEFT, 142, y + 28, 0.34f, C_GOLD, "");
        else if (busy) ui_text(A_LEFT, 142, y + 28, 0.34f, C_GOLD, "%s", kb_why != K_NONE ? (calling ? "FINISH TYPING TO ANSWER" : "FINISH TYPING TO JOIN") : wait_for != W_NONE ? "ONE MOMENT" : calling ? "CLOSE THIS BOX TO ANSWER" : "CLOSE THIS BOX TO JOIN");
        else ui_text(A_LEFT, 142, y + 28, 0.34f, C_GOLD, calling ? "PRESS %s TO ANSWER" : "PRESS %s TO JOIN", vitaBtnName("START"));
        ui_dx = dx;
    }
    if (!busy && (in_raw & MenuInput_StartButton) && toast.room[0] && wait_for == W_NONE) {
        oc_queue_cancel();
        if (nav_n > 1 && nav[nav_n - 1] == S_SEARCH) nav_n--;
        oc_room_join(toast.room, false);
        startWait(W_JOIN, "JOINING THE ROOM");
        toast.t = 0;
        return true;
    }
    return false;
}

/* the player finished typing (r > 0) or gave up */
static void keyboardAnswer(int r)
{
    char buf[sizeof kb.text];
    {
        KbWhy why = kb_why;
        kb_why = K_NONE;
        if (r < 0) return;
        snprintf(buf, sizeof buf, "%s", kb.text);
        /* trim */
        while (buf[0] == ' ') memmove(buf, buf + 1, strlen(buf));
        while (buf[0] && buf[strlen(buf) - 1] == ' ') buf[strlen(buf) - 1] = 0;
        if (!buf[0] && why != K_ROOMNAME && why != K_STATUS) return;   /* an empty answer is a cancel, never a request (a status can be cleared) */
        switch (why) {
        case K_NAME:
        case K_RENAME:
        case K_ROOMNAME:
        case K_CHAT:
            if (buf[0] && oc_text_filter(buf)) {
                dlgMessage(why == K_CHAT ? "THAT MESSAGE CAN'T BE SENT." : "THAT NAME ISN'T ALLOWED.", "PLEASE CHOOSE SOMETHING ELSE.");
                if (why == K_NAME) snprintf(name_pick, sizeof name_pick, "%s", "");
                return;
            }
            break;
        default: break;
        }
        switch (why) {
        case K_NAME:
            if (!validName(buf)) { dlgMessage("NAMES ARE 2 TO 10 CHARACTERS.", "LETTERS, NUMBERS, SPACE, . _ - ONLY."); snprintf(name_pick, sizeof name_pick, "%.10s", buf); break; }
            snprintf(name_pick, sizeof name_pick, "%.10s", buf);
            oc_register(buf);
            startWait(W_REGISTER, "CREATING YOUR ACCOUNT");
            break;
        case K_RENAME:
            if (!validName(buf)) { dlgMessage("NAMES ARE 2 TO 10 CHARACTERS.", "LETTERS, NUMBERS, SPACE, . _ - ONLY."); break; }
            oc_rename(buf);
            startWait(W_RENAME, "CHANGING YOUR NAME");
            break;
        case K_ROOMNAME:
            snprintf(cr_custom, sizeof cr_custom, "%.20s", buf);
            break;
        case K_JOINCODE: {
            char c[8]; int n = 0; size_t i;
            for (i = 0; buf[i] && n < 6; i++) {
                char ch = buf[i];
                if (ch >= 'a' && ch <= 'z') ch = (char) (ch - 32);
                if ((ch >= '0' && ch <= '9') || (ch >= 'A' && ch <= 'Z')) c[n++] = ch;
            }
            if (n != 6) { dlgMessage("A ROOM CODE HAS 6 CHARACTERS.", "LIKE K7Q-M4D."); break; }
            snprintf(buf, sizeof buf, "%.3s-%.3s", c, c + 3);
            oc_room_join(buf, false);
            startWait(W_JOIN, "LOOKING FOR THE ROOM");
            break;
        }
        case K_CALLCODE: {
            char norm[24];
            if (!normalizeConnectInput(buf, norm, sizeof norm)) { dlgMessage("A CONNECT CODE LOOKS LIKE KIRA#482.", "SPACES ARE OK (LIKE KIRA 482)."); break; }
            placeDirectCall(norm);
            break;
        }
        case K_CHAT:
            if (buf[0]) oc_room_chat_send(buf);
            break;
        case K_FRIENDADD: {
            char norm[24];
            if (!normalizeConnectInput(buf, norm, sizeof norm)) { dlgMessage("A CONNECT CODE LOOKS LIKE KIRA#482.", "SPACES ARE OK (LIKE KIRA 482)."); break; }
            snprintf(last_add, sizeof last_add, "%s", norm);
            oc_friend_add(norm);
            startWait(W_FRIENDADD, "SENDING THE REQUEST");
            break;
        }
        case K_STATUS:
            oc_friend_set_status(buf);
            notice(buf[0] ? "STATUS UPDATED" : "STATUS CLEARED");
            break;
        default: break;
        }
    }
}

static void handleWait(void)
{
    OcState s;
    if (wait_for == W_NONE) return;
    s = oc_op();
    if (s == OC_LOADING) return;
    {
        WaitFor w = wait_for;
        wait_for = W_NONE;
        if (s == OC_ERROR) {
            if (w == W_QUICKROOM && strstr(oc_error(), "no open room") != NULL) {
                dlgConfirm("NO OPEN ROOM RIGHT NOW.", "CREATE ONE INSTEAD?", DA_CREATE_INSTEAD, NULL);
            } else if (w == W_FRIENDADD && last_add[0] && strstr(oc_error(), "unblock first") != NULL) {
                dlgConfirm("YOU BLOCKED THIS PLAYER.", "UNBLOCK THEM?", DA_UNBLOCK, last_add);
            } else {
                dlgError();
            }
            return;
        }
        switch (w) {
        case W_REGISTER: name_phase = 1; sfxForward(); break;
        case W_CREATE: case W_JOIN: case W_QUICKROOM:
            if (oc_room()->state == OC_READY) {
                if (nav[nav_n - 1] != S_LOBBY) go(S_LOBBY);
            } else if (w == W_QUICKROOM) {
                dlgConfirm("NO OPEN ROOM RIGHT NOW.", "CREATE ONE INSTEAD?", DA_CREATE_INSTEAD, NULL);
            }
            break;
        case W_FRIENDADD: {
            char name[16] = "", text[48];
            if (hdsvc_friend_added && hdsvc_friend_added(name, sizeof name) == 1) { /* they had asked first, or were a friend already */
                snprintf(text, sizeof text, "YOU AND %s ARE FRIENDS", name);
                notice(text);
            } else notice("FRIEND REQUEST SENT");
            oc_friends_request();
            break;
        }
        case W_FRIENDOP: notice(friend_done); break;
        case W_INVITE:
            if (nav_n > 1 && nav[nav_n - 1] == S_FRIENDS && nav[nav_n - 2] == S_LOBBY) back();   /* to the room, where they will show up */
            notice("INVITE SENT");
            break;
        case W_RENAME: notice("YOUR NAME WAS CHANGED"); break;
        case W_ROOMEDIT: notice("ROOM SETTINGS SAVED"); back(); break;
        case W_DELETE: notice("YOUR ACCOUNT WAS DELETED"); goHub(); break;
        default: break;
        }
    }
}

/* ---- the scene entry points ------------------------------------------- */

static void uiInit(void)
{
    int a, i;
    void* unused = NULL;
    (void) unused;
    HSD_SisLib_803A611C(0, NULL, 9, 0xD, 0, 0xE, 0, 0x13);
    {
        HSD_GObj* g = GObj_Create(9, 0xD, 0);
        GObj_SetupGXLink(g, (GObj_RenderFunc) drawPrims, 0xE, 0);
    }
    for (a = 0; a < A_COUNT; a++) {
        tx[a] = HSD_SisLib_803A6754(0, 0);
        tx[a]->default_kerning = 1;
        tx[a]->default_alignment = (u8) a;
        high[a] = 0;
        cur[a] = 0;
        slotInit(a);
    }
    (void) i;
    nprim = 0;
    ui_frame = 0;
}

static Scr screenByName(const char* n)
{
    static const struct { const char* n; Scr s; } t[] = {
        { "quick", S_QUICK }, { "search", S_SEARCH }, { "rooms", S_ROOMS }, { "create", S_CREATE }, { "lobby", S_LOBBY },
        { "direct", S_DIRECT }, { "friends", S_FRIENDS }, { "ranked", S_RANKED }, { "strike", S_STRIKE },
        { "boards", S_BOARDS }, { "profile", S_PROFILE }, { "conntest", S_CONNTEST }, { "settings", S_SETTINGS }, { "after", S_AFTER }, { "spectate", S_SPECTATE }, { "call", S_CALL },
    };
    size_t i;
    for (i = 0; i < sizeof t / sizeof t[0]; i++) if (!strcmp(t[i].n, n)) return t[i].s;
    return S_HUB;
}

void mnOnlineHub_Create(void)
{
    const char* start = getenv("MELEE_ONLINEUI_SCREEN");
    mnOnlineLobby_CreateBackdrop();
    oaInit();
    if (getenv("MELEE_OA_DUMP")) oaDump(getenv("MELEE_OA_DUMP"));
    uiInit();
    want_exit = false;
    kb_why = K_NONE; memset(&kb, 0, sizeof kb); wait_for = W_NONE; wait_just_opened = false; wait_cancel_room = false;
    memset(&dlg, 0, sizeof dlg);
    update_modal_shown = false;
    toast.t = 0; toast.missed = false; notice_t = 0; hub_sel = 0;
    hub_pane = 0; hub_rsel = 0; prof_other = false; prof_target[0] = 0;
    quick_sel = dir_sel = set_sel = 0;
    nav_n = 1; nav[0] = S_HUB;
    scr_t = 0;
    launched_room[0] = 0;
    if (!resume_set) { ranked_launched_game = 0; ranked_launched_match[0] = 0; }
    hub_open = true;
    cnt_online = cnt_inmatch = cnt_searching = cnt_rooms = 0;
    {
        char nb[80];
        if (oc_notice_take(nb, sizeof nb)) notice(nb);
    }
    screenEnter(S_HUB);
    if (resume_set && (oc_room()->state == OC_READY || (oc_set()->state == OC_READY && oc_set()->phase == OC_SET_DONE))) {
        resume_set = false;
        nav[nav_n++] = S_STRIKE;   /* the next game of the ranked set, or the Set Complete results screen */
        screenEnter(S_STRIKE);
        return;
    }
    resume_set = false;
    if (start && start[0]) {
        Scr s = screenByName(start);
        if (!strcmp(start, "lobby")) { oc_room_create(NULL); startWait(W_CREATE, "CREATING THE ROOM"); }
        else if (s == S_SEARCH) { startSearch(!strcmp(start, "search") && getenv("MELEE_OC_FAST") ? OC_Q_UNRANKED : OC_Q_RANKED, false); }
        else if (s != S_HUB) { nav[nav_n++] = s; screenEnter(s); }
    }
}

/* debug: MELEE_OA_PAGE=<n> shows the n-th page of every image the art module found */
static void artPage(int page)
{
    int i, n = oaCount();
    int big = getenv("MELEE_OA_BIG") != NULL;
    ui_rect(-240, 0, 1120, 480, RGBA(0x20, 0x20, 0x30, 0xFF));
    for (i = 0; i < (big ? 12 : 40); i++) {
        int idx = big ? page + i : page * 40 + i, w, h, f, sl, d;
        float x = big ? 8 + (float) (i % 4) * 156 : 8 + (float) (i % 8) * 78, y = big ? 8 + (float) (i / 4) * 150 : 8 + (float) (i / 8) * 94, sc;
        const OaImg* im = oaAt(idx);
        if (idx >= n || !im) break;
        oaInfo(im, &w, &h, &f, &sl, &d);
        sc = (big ? 150.0f : 74.0f) / (float) w;
        if (sc * (float) h > (big ? 118.0f : 60.0f)) sc = (big ? 118.0f : 60.0f) / (float) h;
        ui_rect(x, y, big ? 150 : 74, big ? 118 : 62, RGBA(0x60, 0x20, 0x60, 0xFF));
        ui_tex(im, x, y, (float) w * sc, (float) h * sc, 0, 0, 1, 1, (GXColor) RGBA(0xFF, 0xFF, 0xFF, 0xFF));
        ui_text(A_LEFT, x, y + (big ? 120 : 62), 0.3f, C_WHITE, "%d", idx); (void) sl; (void) d;
        (void) f;
    }
}

/* Launches that nobody pressed a button for. Guests of a room start when the host's start press reaches them (oc_room()->starting); the caller of a CALL
 * starts the room as soon as the callee has joined it (the callee launches like any guest). Returns true when a launch was taken. */
static bool autoLaunch(void)
{
    const OcRoomView* rv = oc_room();
    if (rv->state != OC_READY || wait_for != W_NONE || wait_cancel_room) return false;
    if (rv->starting && !rv->you_host && strcmp(rv->code, launched_room) != 0) {
        if (gmOnline_HubLaunch(HUB_LAUNCH_ROOM, rv->code)) { snprintf(launched_room, sizeof launched_room, "%s", rv->code); return true; }
        return false;
    }
    if (nav_n > 0 && nav[nav_n - 1] == S_CALL && rv->you_host && rv->member_count >= 2) {
        char code[8];
        snprintf(code, sizeof code, "%s", rv->code);
        oc_room_start();
        if (gmOnline_HubLaunch(HUB_LAUNCH_ROOM, code)) return true;
    }
    return false;
}

void mnOnlineHub_Frame(void)
{
    u32 in, raw, toast_in;
    bool modal;
    float k;
    if (!hub_open || tx[0] == NULL) return;
    oc_tick();
    /* If the user cancelled a room join/create/quickroom while the request was in flight, leave as soon as the late reply lands. */
    if (wait_cancel_room) {
        if (oc_room()->state == OC_READY) {
            oc_room_leave();
            wait_cancel_room = false;
        } else if (oc_op() != OC_LOADING) {
            wait_cancel_room = false;
        }
    }
    {
        char nb[80];
        if (oc_notice_take(nb, sizeof nb)) notice(nb);
    }
    if (autoLaunch()) return;   /* the hand-over to the connection screen happens after this call; nothing is drawn or kept open */
    ui_frame++;
    scr_t++;
    raw = mn_80229624(4);
    in = raw;
    if (notice_t > 0) notice_t--;
    handleWait();
    /* C62: show one clear UPDATE REQUIRED modal when HTTP 426 / update_required is received. */
    if (!update_modal_shown && !dlg.on && wait_for == W_NONE && kb_why == K_NONE && isUpdateRequired()) {
        update_modal_shown = true;
        showUpdateRequiredModal();
    }
    modal = (kb_why != K_NONE || wait_for != W_NONE || dlg.on);
    if (modal) in = 0;
    toast_in = modal ? 0 : raw;
    /* D41: zero `in` completely when START fires an active toast so PAD_CONFIRM cannot double-fire the row underneath. */
    if (!modal && toast.t > 0 && toast.room[0] && (raw & MenuInput_StartButton)) {
        in = 0;
    }
    uiBegin();
    k = easeOut((float) scr_t / 9.0f);
    ui_dx = (1.0f - k) * 28.0f;
    ui_alpha = 0.35f + 0.65f * k;
    ui_mute = kb_why != K_NONE;
    ui_hole[2] = 0.0f;
    if (dlg.on) { ui_hole[0] = 120; ui_hole[1] = 160; ui_hole[2] = 400; ui_hole[3] = 160; }               /* dlgFrame */
    else if (wait_for != W_NONE) { ui_hole[0] = 150; ui_hole[1] = 182; ui_hole[2] = 340; ui_hole[3] = 116; }   /* drawWaiting */
    else if (toast.t > 0) { ui_hole[0] = 90; ui_hole[1] = 368; ui_hole[2] = 460; ui_hole[3] = 46; }           /* toastFrame */
    if (nav_n > 0) screenFrame(nav[nav_n - 1], in);
    ui_mute = false;
    ui_hole[2] = 0.0f;
    ui_dx = 0;
    ui_alpha = 1.0f;
    if (modal) mnTouch_Begin(); /* only the dialog's own buttons take a finger */
    if (dlg.on) {
        dlgFrame(raw);
        toast_in = 0;
    } else if (wait_for != W_NONE) {
        /* D98: allow Circle/B to cancel wait boxes (swallowing frame-0 opening input, ignoring any late response). */
        if (wait_just_opened) {
            wait_just_opened = false;
            drawWaiting();
        } else if (raw & MenuInput_Back) {
            WaitFor cancelled = wait_for;
            wait_for = W_NONE;
            if (cancelled == W_JOIN || cancelled == W_CREATE || cancelled == W_QUICKROOM) {
                if (oc_room()->state == OC_READY) {
                    oc_room_leave();
                    wait_cancel_room = false;
                } else {
                    wait_cancel_room = true;
                }
            }
            sfxBack();
            notice("CANCELLED");
        } else {
            drawWaiting();
        }
        toast_in = 0;
    } else if (kb_why != K_NONE) {
        int const r = kbFrame(raw);
        if (r != 0) keyboardAnswer(r);
        toast_in = 0;
    }
    toastFrame(toast_in, kb_why != K_NONE || wait_for != W_NONE || dlg.on);
    if (getenv("MELEE_OA_PAGE")) artPage(atoi(getenv("MELEE_OA_PAGE")));
    uiEnd();
}

bool mnOnlineHub_WantsExit(void) { return want_exit; }

void mnOnlineHub_Destroy(void)
{
    int a;
    if (hd_ime_abort != NULL) hd_ime_abort();
    /* the hub can leave under an open keyboard (the host starts the match while a guest is typing a chat line) */
    if (kb_why != K_NONE && NpOnlineImeAbort != NULL) NpOnlineImeAbort();
    kb_why = K_NONE;
    hub_open = false;
    oaShutdown();
    for (a = 0; a < A_COUNT; a++) {
        if (tx[a] != NULL) { HSD_SisLib_803A5CC4(tx[a]); tx[a] = NULL; }
    }
    mnOnlineLobby_Destroy();
}

#ifndef MNONLINE_NO_WEAK_LAUNCH
/* weak default: the netplay layer replaces this to start the real session */
__attribute__((weak)) bool gmOnline_HubLaunch(int what, const char* arg)
{
    (void) what; (void) arg;
    return false;
}
#endif

/* ---- results-screen panel: REMATCH / SWITCH CHARACTER / NEW OPPONENT ------ */
static bool after_open;

void mnOnlineAfter_Create(void)
{
    mnOnlineLobby_CreateBackdrop();
    uiInit();
    oaInit();
    after_sel = 0; after_t = 0;
    after_open = true;
}

/* the screen after an online match: the hub's chrome, the opponent and the three answers */
static int afterPanel(u32 in)
{
    static const char* const label[] = { "REMATCH", "SWITCH CHARACTER", "NEW OPPONENT" };
    static const char* const help[] = { "Same players, same rules. Both of you must ask.", "Back to the character select.", "Leave this match and find someone else." };
    const OcRematch* r = oc_after();
    Prompt pr[] = { { "<>", "MOVE" }, { "A", "CHOOSE" }, { "B", "LEAVE" }, { "Y", "ADD FRIEND" } };
    Prompt pr_wait[] = { { "B", "LEAVE" } };
    int i;
    float k = easeOut((float) after_t / 10.0f);
    float dy = 24.0f * (1.0f - k);

    if (in & MenuInput_Back) {
        oc_after_choose(OC_AFTER_NEW);
        sfxBack();
    } else if (r->mine == OC_AFTER_NONE) {
        menuNav(&after_sel, 3, in);
        if (in & MenuInput_Confirm) { oc_after_choose(after_sel + 1); sfxForward(); }
        if ((in & MenuInput_YButton) && r->can_add_friend) { oc_after_add_friend(); sfxForward(); }
    }
    ui_alpha = 0.3f + 0.7f * k;
    infoPanel(130, 100 + dy, 380, 258);
    ui_text(A_CENTER, 320, 112 + dy, 0.5f, C_ORANGE, "MATCH OVER");
    ui_text(A_CENTER, 320, 142 + dy, 0.8f, C_WHITE, "VS %.12s", r->opponent);
    ui_rect(150, 186 + dy, 340, 2, RGBA(0xF7, 0x94, 0x1D, 0x90));
    for (i = 0; i < 3; i++) {
        float y = 200 + dy + (float) i * 38;
        bool s = i == after_sel && r->mine == OC_AFTER_NONE;
        bool chosen = r->mine == i + 1;
        rowBar(160, y, 320, 32, s || chosen);
        ui_text(A_CENTER, 320, y + 6, 0.6f, (s || chosen) ? (GXColor) C_DARK : (GXColor) C_GOLD, "%s", label[i]);
        if (i == 0 && r->theirs == OC_AFTER_REMATCH) ui_text(A_RIGHT, 470, y + 11, 0.3f, (s || chosen) ? (GXColor) C_DARK : (GXColor) C_GREEN, "%.8s WANTS ONE", r->opponent);
    }
    if (r->mine != OC_AFTER_NONE) ui_text(A_CENTER, 320, 322 + dy, 0.42f, C_WHITE, "WAITING FOR %.10s...", r->opponent);
    else if (r->opponent_left) ui_text(A_CENTER, 320, 322 + dy, 0.42f, C_RED, "%.10s LEFT", r->opponent);
    else if (r->can_add_friend) ui_text(A_CENTER, 320, 322 + dy, 0.40f, C_CYAN, "%s: ADD %.10s AS A FRIEND", vitaBtnName("Y"), r->opponent);
    ui_alpha = 1.0f;
    if (r->mine != OC_AFTER_NONE) chromeFooter(NULL, pr_wait, 1);
    else chromeFooter(help[after_sel], pr, r->can_add_friend ? 4 : 3);
    return r->mine;
}

int mnOnlineAfter_Frame(void)
{
    int result;
    if (!after_open || tx[0] == NULL) return 0;
    oc_tick();
    ui_frame++;
    after_t++;
    uiBegin();
    ui_dx = 0;
    chromeHeader("RESULTS", NULL);
    result = afterPanel(mn_80229624(4));
    uiEnd();
    return result;
}

void mnOnlineAfter_Destroy(void)
{
    int a;
    after_open = false;
    oaShutdown();
    for (a = 0; a < A_COUNT; a++) if (tx[a] != NULL) { HSD_SisLib_803A5CC4(tx[a]); tx[a] = NULL; }
    mnOnlineLobby_Destroy();
}

#else
void mnOnlineHub_Create(void) {}
void mnOnlineHub_Frame(void) {}
void mnOnlineHub_Destroy(void) {}
bool gmOnline_HubLaunch(int what, const char* arg) { (void) what; (void) arg; return false; }
void mnOnlineAfter_Create(void) {}
int mnOnlineAfter_Frame(void) { return 0; }
void mnOnlineAfter_Destroy(void) {}
#endif
