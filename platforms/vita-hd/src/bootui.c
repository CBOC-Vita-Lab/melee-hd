/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Melee HD boot / loading / error screens, portable part: see bootui.h. */
#include "bootui.h"

#include <math.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef __vita__
#include <psp2/kernel/threadmgr.h>
#endif

typedef struct LoadingGlyph {
    int w, h, xo, yo, adv;
    unsigned off;
} LoadingGlyph;

#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wunused-const-variable"
#endif
#include "../../../vgx/vgx/vita/loading_font.inc"
#include "bootui_font.inc"   /* body text, 18 px (build-hd/make_boot_font.py) */
#if defined(__GNUC__) || defined(__clang__)
#pragma GCC diagnostic pop
#endif

/* The shared Vita UI vocabulary (hd/vitaize, src/melee/mn/mnvitaui.h): weak, so that this file builds and runs before it is merged and on the host. */
#ifndef BOOTUI_NO_WEAK_UI
const char* melee_vita_ui_term(int term) __attribute__((weak));                 /* VUI_TERM_* */
#else
#define melee_vita_ui_term 0
#endif
enum { UI_TERM_DEVICE = 0, UI_TERM_SAVE_DATA = 1, UI_TERM_SAVE_DATA_CAP = 2 };   /* MeleeVitaTerm */

#define W BOOTUI_W
#define H BOOTUI_H

#define RGBA(r, g, b, a) ((uint32_t) (r) | ((uint32_t) (g) << 8) | ((uint32_t) (b) << 16) | ((uint32_t) (a) << 24))

/* ---------------------------------------------------------------- progress model */
/* The bar is a sum of weighted steps.  k_weight is the typical length in seconds of each step on a start with a good shader pack, as the boot
 * timeline of the console logs ("[boot-t]" lines, docs/BOOTUI.md) measures it: the bar's share of a step is its share of the whole start, so
 * the percentage moves at a steady rate.  Inside a step the bar creeps toward the step's end (tau = the step's own length) and an honest
 * fraction (files read) lifts it.  A step that is skipped (a pack is there: no compiling) has no share. */
static const float k_weight[BUI_STAGE_COUNT] = {   /* seconds, from the console's boot timeline with the early disc preload (docs/BOOTUI.md) */
    0.4f,   /* START    */
    0.4f,   /* DISC     */
    2.0f,   /* GRAPHICS */
    0.6f,   /* PACK     */
    0.0f,   /* SHADERS  (compile overlay, see bootui_progress_compiling) */
    0.6f,   /* GAME     */
    1.0f,   /* FILES    */
    0.2f,   /* READY    */
};

float bootui_stage_weight(int stage) { return stage >= 0 && stage < BUI_STAGE_COUNT ? k_weight[stage] : 0.f; }

/* edges from `from` to the end, filling [start, 1] in proportion to the weights */
static void layout(BootUiProgress* p, int from, float start)
{
    float total = 0.f, at = start;
    int s;
    for (s = from; s < BUI_STAGE_COUNT; ++s) total += k_weight[s];
    for (s = from; s < BUI_STAGE_COUNT; ++s) {
        p->edge[s] = at;
        at += total > 0.f ? (1.f - start) * k_weight[s] / total : 0.f;
    }
    p->edge[BUI_STAGE_COUNT] = 1.f;
}

static float target_at(const BootUiProgress* p, double now)
{
    const double dt = now > p->anchor_s ? now - p->anchor_s : 0.0;
    return p->base + (p->cap - p->base) * (float) (1.0 - exp(-dt / (p->tau > 0.01f ? p->tau : 0.01f)));
}

/* anchor the creep of stage s at `base` (never below the stage's own start) */
static void anchor(BootUiProgress* p, double now_s, int s, float base)
{
    const float end = p->edge[s + 1];
    const float len = k_weight[s];
    p->base = base > p->edge[s] ? base : p->edge[s];
    p->cap = p->edge[s] + (end - p->edge[s]) * 0.92f;   /* a step never fills its whole share on its own: its end is the next step's start */
    if (p->cap < p->base) p->cap = p->base;
    p->tau = (len > 0.1f ? len : 0.1f) * 0.7f;
    p->anchor_s = now_s;
}

void bootui_progress_init(BootUiProgress* p, double now_s)
{
    memset(p, 0, sizeof *p);
    layout(p, 0, 0.f);
    anchor(p, now_s, 0, 0.f);
    p->shown_s = now_s;
}

void bootui_progress_stage(BootUiProgress* p, double now_s, int stage)
{
    float reached;
    if (stage < 0 || stage >= BUI_STAGE_COUNT || stage < p->stage || p->finished) return;
    reached = target_at(p, now_s);
    if (stage != p->stage && reached > p->edge[stage]) layout(p, stage, reached);     /* an earlier step crept further than its share: the rest is re-spread over what is left */
    p->stage = stage;
    if (!p->compiling) anchor(p, now_s, stage, reached);
}

void bootui_progress_fraction(BootUiProgress* p, double now_s, float f)
{
    float want, reached;
    if (p->finished) return;
    if (f < 0.f) f = 0.f;
    if (f > 1.f) f = 1.f;
    if (p->compiling) {   /* the compile estimate: from where the bar was when the first shader missed, to 97 % */
        want = p->c_base + (0.97f - p->c_base) * f;
    } else {
        want = p->edge[p->stage] + (p->edge[p->stage + 1] - p->edge[p->stage]) * f * 0.98f;
    }
    reached = target_at(p, now_s);
    if (want <= reached) return;
    p->base = want;
    p->cap = p->compiling ? (want > 0.97f ? want : 0.97f) : (p->edge[p->stage + 1] > want ? p->edge[p->stage + 1] : want);
    p->anchor_s = now_s;
}

void bootui_progress_compiling(BootUiProgress* p, double now_s)
{
    if (p->finished || p->compiling) return;
    p->c_base = bootui_progress_value(p, now_s);
    p->compiling = 1;
    p->base = p->c_base;
    p->cap = p->c_base + (0.97f - p->c_base) * 0.15f;   /* creeps a little until the first count lifts it */
    p->tau = 20.f;
    p->anchor_s = now_s;
}

void bootui_progress_compile_done(BootUiProgress* p, double now_s)
{
    float v;
    if (p->finished || !p->compiling) return;
    v = bootui_progress_value(p, now_s);
    p->compiling = 0;
    layout(p, p->stage, v);                 /* what is left of the bar is shared by the steps still to come */
    anchor(p, now_s, p->stage, v);
}

void bootui_progress_finish(BootUiProgress* p, double now_s)
{
    if (p->finished) return;
    /* full at once: the screen fades out 0.1 s after this, too soon for an eased bar to arrive (it left the screen at about 70 %) */
    p->base = p->cap = p->shown = 1.f; p->anchor_s = p->shown_s = now_s; p->finished = 1;
}

float bootui_progress_value(BootUiProgress* p, double now_s)
{
    const float t = target_at(p, now_s);
    const double dt = now_s - p->shown_s;
    if (dt > 0.0) {
        const float k = 1.f - (float) exp(-dt / 0.15);      /* the bar follows its target with a short ease: no jumps */
        if (t > p->shown) p->shown += (t - p->shown) * k;
        p->shown_s = now_s;
    }
    if (p->finished && p->shown > 0.995f) p->shown = 1.f;
    if (p->shown > 1.f) p->shown = 1.f;
    return p->shown;
}

const char* bootui_stage_label(int stage)
{
    switch (stage) {
        case BUI_STAGE_START: return "Starting Melee HD...";
        case BUI_STAGE_DISC: return "Checking the game disc image...";
        case BUI_STAGE_GRAPHICS: return "Starting graphics...";
        case BUI_STAGE_PACK: return "Loading shaders...";
        case BUI_STAGE_SHADERS: return "Preparing shaders (first start)...";
        case BUI_STAGE_GAME: return "Starting the game...";
        case BUI_STAGE_FILES: return "Loading menus and fighters...";
        default: return "Almost ready...";
    }
}

/* ---------------------------------------------------------------- pixels */
static atomic_flag s_art_lock = ATOMIC_FLAG_INIT;
static uint32_t* s_bg;                 /* the loading screen's still picture, built once */
static uint32_t* s_logo;               /* the banner, 96x32 RGBA (0xAABBGGRR), or NULL */
static int s_bg_dirty = 1;
static uint8_t* s_back;                /* RGB copy of the title-art backdrop (960x544 or 480x272), or NULL */
static int s_back_w, s_back_h;
static uint16_t s_back_dim[BOOTUI_H];  /* per-row brightness 0..256 */

static void art_lock(void)
{
    while (atomic_flag_test_and_set_explicit(&s_art_lock, memory_order_acquire)) {
#ifdef __vita__
        sceKernelDelayThread(100u);
#endif
    }
}
static void art_unlock(void) { atomic_flag_clear_explicit(&s_art_lock, memory_order_release); }

int bootui_has_backdrop(void)
{
    int has;
    art_lock();
    has = s_back != NULL;
    art_unlock();
    return has;
}

/* A title captured in the Standard (4:3) picture has a black bar on each side: the loading screen would show the bars.  They are filled with a soft,
 * darker, enlarged copy of the picture (as the home-screen pictures do it), and the picture's edges melt into it.  b: RGB, w x h. */
#define SOFT_W 96
#define SOFT_H 54
static int column_black(const uint8_t* b, int w, int h, int x)
{
    int y;
    for (y = 0; y < h; y += 2) {
        const uint8_t* p = b + ((size_t) y * (size_t) w + (size_t) x) * 3u;
        if (p[0] > 12 || p[1] > 12 || p[2] > 12) return 0;
    }
    return 1;
}
static void fill_side_bars(uint8_t* b, int w, int h)
{
    int l = 0, r = 0, i, x, y, k, pass, pw, feather;
    uint8_t* s;
    while (l < w / 3 && column_black(b, w, h, l)) ++l;
    while (r < w / 3 && column_black(b, w, h, w - 1 - r)) ++r;
    if (l < w / 10 || r < w / 10 || l >= w / 3 || r >= w / 3) return;   /* a full-width capture (or an all-black one) */
    pw = w - l - r;
    s = (uint8_t*) malloc((size_t) SOFT_W * SOFT_H * 3u * 2u);
    if (!s) return;
    /* the picture, zoomed until it covers the whole width, as small box averages; then three 5x5 boxes */
    {
        const float zoom = (float) w / (float) pw;
        const float cw = (float) pw / SOFT_W, ch = (float) h / zoom / SOFT_H, top = ((float) h - (float) h / zoom) * .5f;
        uint8_t* t = s + (size_t) SOFT_W * SOFT_H * 3u;
        for (y = 0; y < SOFT_H; ++y) {
            for (x = 0; x < SOFT_W; ++x) {
                const int x0 = l + (int) ((float) x * cw), y0 = (int) (top + (float) y * ch);
                const int x1 = x0 + ((int) cw > 1 ? (int) cw : 1), y1 = y0 + ((int) ch > 1 ? (int) ch : 1);
                unsigned c[3] = { 0, 0, 0 }, n = 0;
                int u, v;
                for (v = y0; v < y1 && v < h; ++v)
                    for (u = x0; u < x1 && u < w - r; ++u, ++n)
                        for (k = 0; k < 3; ++k) c[k] += b[((size_t) v * (size_t) w + (size_t) u) * 3u + (size_t) k];
                for (k = 0; k < 3; ++k) t[(y * SOFT_W + x) * 3 + k] = (uint8_t) (n ? c[k] / n : 0u);
            }
        }
        for (pass = 0; pass < 3; ++pass) {   /* from t to s and back; the last one leaves three quarters of the brightness */
            const uint8_t* from = pass & 1 ? s : t;
            uint8_t* to = pass & 1 ? t : s;
            for (i = 0; i < SOFT_W * SOFT_H * 3; ++i) {
                unsigned c = 0;
                int u, v;
                x = i / 3 % SOFT_W; y = i / 3 / SOFT_W; k = i % 3;
                for (v = y - 2; v <= y + 2; ++v)
                    for (u = x - 2; u <= x + 2; ++u)
                        c += from[((v < 0 ? 0 : v >= SOFT_H ? SOFT_H - 1 : v) * SOFT_W + (u < 0 ? 0 : u >= SOFT_W ? SOFT_W - 1 : u)) * 3 + k];
                to[i] = (uint8_t) (pass == 2 ? c * 3u / 100u : c / 25u);
            }
        }
    }
    feather = w / 30;
    for (y = 0; y < h; ++y) {
        const float fy = ((float) y + .5f) * SOFT_H / (float) h - .5f;
        const int ya = fy < 0.f ? 0 : (int) fy, yb = ya + 1 < SOFT_H ? ya + 1 : ya;
        const float ay = fy < 0.f ? 0.f : fy - (float) ya;
        for (x = 0; x < w; ++x) {
            const int in = x < w / 2 ? x - l : w - 1 - r - x;   /* columns inside the picture */
            uint8_t* p = b + ((size_t) y * (size_t) w + (size_t) x) * 3u;
            float fx, ax, m;
            int xa, xb;
            if (in >= feather) { x = w - 1 - r - feather; continue; }   /* on to the right edge */
            fx = ((float) x + .5f) * SOFT_W / (float) w - .5f;
            xa = fx < 0.f ? 0 : (int) fx; xb = xa + 1 < SOFT_W ? xa + 1 : xa;
            ax = fx < 0.f ? 0.f : fx - (float) xa;
            m = in < 0 ? 0.f : (float) (in + 1) / (float) (feather + 1);
            for (k = 0; k < 3; ++k) {
                const float t0 = s[(ya * SOFT_W + xa) * 3 + k] * (1.f - ax) + s[(ya * SOFT_W + xb) * 3 + k] * ax;
                const float t1 = s[(yb * SOFT_W + xa) * 3 + k] * (1.f - ax) + s[(yb * SOFT_W + xb) * 3 + k] * ax;
                p[k] = (uint8_t) ((t0 * (1.f - ay) + t1 * ay) * (1.f - m) + (float) p[k] * m + .5f);
            }
        }
    }
    free(s);
}

int bootui_set_backdrop(const uint8_t* rgba, int w, int h, unsigned (*dim)(unsigned row))
{
    int i;
    uint8_t* b;
    if (!rgba || w < 8 || h < 8 || w > 1920 || h > 1088) return 0;
    b = (uint8_t*) malloc((size_t) w * (size_t) h * 3u);
    if (!b) return 0;
    for (i = 0; i < w * h; ++i) {
        b[i * 3] = rgba[i * 4];
        b[i * 3 + 1] = rgba[i * 4 + 1];
        b[i * 3 + 2] = rgba[i * 4 + 2];
    }
    fill_side_bars(b, w, h);
    art_lock();
    for (i = 0; i < BOOTUI_H; ++i) {
        const unsigned d = dim ? dim((unsigned) i) : 256u;
        s_back_dim[i] = (uint16_t) (d > 256u ? 256u : d);
    }
    free(s_back);
    s_back = b; s_back_w = w; s_back_h = h;
    s_bg_dirty = 1;
    art_unlock();
    return 1;
}

static inline float clampf(float v, float lo, float hi) { return v < lo ? lo : v > hi ? hi : v; }

static inline void blend(uint32_t* px, int x, int y, uint32_t c, int a)   /* c: RGB bytes, a: 0..255 */
{
    uint32_t d, r, g, b;
    if ((unsigned) x >= (unsigned) W || (unsigned) y >= (unsigned) H || a <= 0) return;
    if (a >= 255) { px[y * W + x] = (c & 0x00FFFFFFu) | 0xFF000000u; return; }
    d = px[y * W + x];
    r = ((c & 255u) * (uint32_t) a + (d & 255u) * (uint32_t) (255 - a)) / 255u;
    g = (((c >> 8) & 255u) * (uint32_t) a + ((d >> 8) & 255u) * (uint32_t) (255 - a)) / 255u;
    b = (((c >> 16) & 255u) * (uint32_t) a + ((d >> 16) & 255u) * (uint32_t) (255 - a)) / 255u;
    px[y * W + x] = RGBA(r, g, b, 255u);
}

static void fill_rect(uint32_t* px, int x0, int y0, int x1, int y1, uint32_t c, int a)
{
    int x, y;
    for (y = y0 < 0 ? 0 : y0; y < y1 && y < H; ++y)
        for (x = x0 < 0 ? 0 : x0; x < x1 && x < W; ++x) blend(px, x, y, c, a);
}

static void fill_circle(uint32_t* px, float cx, float cy, float r, uint32_t c, int a)
{
    int x, y;
    for (y = (int) (cy - r - 1.f); y <= (int) (cy + r + 1.f); ++y)
        for (x = (int) (cx - r - 1.f); x <= (int) (cx + r + 1.f); ++x) {
            const float d = sqrtf(((float) x + .5f - cx) * ((float) x + .5f - cx) + ((float) y + .5f - cy) * ((float) y + .5f - cy)) - r;
            const float cov = clampf(.5f - d, 0.f, 1.f);
            if (cov > 0.f) blend(px, x, y, c, (int) (cov * (float) a));
        }
}

static void ring(uint32_t* px, float cx, float cy, float r, float w, uint32_t c, int a)
{
    int x, y;
    for (y = (int) (cy - r - w - 1.f); y <= (int) (cy + r + w + 1.f); ++y)
        for (x = (int) (cx - r - w - 1.f); x <= (int) (cx + r + w + 1.f); ++x) {
            const float d = fabsf(sqrtf(((float) x + .5f - cx) * ((float) x + .5f - cx) + ((float) y + .5f - cy) * ((float) y + .5f - cy)) - r) - w * .5f;
            const float cov = clampf(.5f - d, 0.f, 1.f);
            if (cov > 0.f) blend(px, x, y, c, (int) (cov * (float) a));
        }
}

static void line(uint32_t* px, float x0, float y0, float x1, float y1, float w, uint32_t c, int a)
{
    const float dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;
    int x, y;
    for (y = (int) (fminf(y0, y1) - w - 1.f); y <= (int) (fmaxf(y0, y1) + w + 1.f); ++y)
        for (x = (int) (fminf(x0, x1) - w - 1.f); x <= (int) (fmaxf(x0, x1) + w + 1.f); ++x) {
            const float px_ = (float) x + .5f - x0, py_ = (float) y + .5f - y0;
            const float t = len2 > 0.f ? clampf((px_ * dx + py_ * dy) / len2, 0.f, 1.f) : 0.f;
            const float ex = px_ - t * dx, ey = py_ - t * dy;
            const float d = sqrtf(ex * ex + ey * ey) - w * .5f;
            const float cov = clampf(.5f - d, 0.f, 1.f);
            if (cov > 0.f) blend(px, x, y, c, (int) (cov * (float) a));
        }
}

static void draw_feathered_rule(uint32_t* px, int cx, int y, int half_w, int h, uint32_t c, int a)
{
    int dx, dy;
    if (half_w <= 0 || h <= 0) return;
    for (dy = 0; dy < h; ++dy) {
        for (dx = -half_w; dx <= half_w; ++dx) {
            const float u = 1.f - fabsf((float) dx) / (float) half_w;
            const float s = u * u * (3.f - 2.f * u);
            blend(px, cx + dx, y + dy, c, (int) ((float) a * s));
        }
    }
}

/* ---- text: 8-bit anti-aliased proportional DejaVu Sans (loading_font.inc: 22px Bold + 14px Regular) */
typedef struct BootFont {
    const LoadingGlyph* glyphs;
    const unsigned char* data;
    int height;
} BootFont;

static const BootFont kFontMed = { kMedGlyphs, kMedData, 27 };
static const BootFont kFontBody = { kBodyGlyphs, kBodyData, 21 };

static inline int font_char_idx(unsigned char ch)
{
    if (ch < 32u) return -1;
    if (ch <= 126u) return (int) (ch - 32u);
    return (int) ('?' - 32);
}

static int font_measure_n(const BootFont* f, const char* s, size_t n)
{
    int w = 0;
    size_t i;
    if (!s) return 0;
    for (i = 0; i < n && s[i]; ++i) {
        const int idx = font_char_idx((unsigned char) s[i]);
        if (idx >= 0) w += f->glyphs[idx].adv;
    }
    return w;
}

static int font_measure(const BootFont* f, const char* s)
{
    return s ? font_measure_n(f, s, strlen(s)) : 0;
}

static void font_draw_pass(uint32_t* px, const BootFont* f, int x, int y, const char* s, size_t n, uint32_t c, int a)
{
    size_t i;
    int cx = x;
    if (!s || a <= 0) return;
    for (i = 0; i < n && s[i]; ++i) {
        const int idx = font_char_idx((unsigned char) s[i]);
        const LoadingGlyph* g;
        int gy, gx;
        if (idx < 0) continue;
        g = &f->glyphs[idx];
        for (gy = 0; gy < g->h; ++gy) {
            const int py = y + g->yo + gy;
            if ((unsigned) py >= (unsigned) H) continue;
            for (gx = 0; gx < g->w; ++gx) {
                const unsigned ga = f->data[g->off + (unsigned) (gy * g->w + gx)];
                if (ga) blend(px, cx + g->xo + gx, py, c, (int) ((ga * (unsigned) a + 127u) / 255u));
            }
        }
        cx += g->adv;
    }
}

static void font_draw_n(uint32_t* px, const BootFont* f, int x, int y, const char* s, size_t n, uint32_t c, int a, int shadow)
{
    if (!s || n == 0u) return;
    if (shadow) font_draw_pass(px, f, x + 1, y + 1, s, n, RGBA(0, 0, 0, 0), (a * 190) / 255);
    font_draw_pass(px, f, x, y, s, n, c, a);
}

static void font_draw(uint32_t* px, const BootFont* f, int x, int y, const char* s, uint32_t c, int a, int shadow)
{
    if (s) font_draw_n(px, f, x, y, s, strlen(s), c, a, shadow);
}

static void font_draw_center(uint32_t* px, const BootFont* f, int cx, int y, const char* s, uint32_t c, int a, int shadow)
{
    if (!s) return;
    {
        const size_t n = strlen(s);
        font_draw_n(px, f, cx - font_measure_n(f, s, n) / 2, y, s, n, c, a, shadow);
    }
}

/* Pixel-accurate centered word wrap (returns number of lines rendered). */
static int font_draw_wrapped_center(uint32_t* px, const BootFont* f, int cx, int y, int max_w, int line_h, int max_lines,
                                    const char* s, uint32_t c, int a, int shadow)
{
    const char* p = s;
    int lines = 0;
    if (!s || max_w <= 0 || max_lines <= 0) return 0;
    while (*p && lines < max_lines) {
        const char *q = p, *last_sp = NULL, *end;
        int w = 0;
        size_t len;
        while (*p == ' ') ++p;
        if (!*p) break;
        q = p;
        while (*q) {
            const int idx = font_char_idx((unsigned char) *q);
            const int adv = idx >= 0 ? f->glyphs[idx].adv : 0;
            if (*q == ' ' && q > p) last_sp = q;
            if (w + adv > max_w) break;
            w += adv;
            ++q;
        }
        if (*q == '\0') {
            end = q;
        } else if (last_sp && last_sp > p) {
            end = last_sp;
        } else {
            end = q > p ? q : p + 1;
        }
        while (end > p && end[-1] == ' ') --end;
        len = (size_t) (end - p);
        if (len > 0u) {
            const int lw = font_measure_n(f, p, len);
            font_draw_n(px, f, cx - lw / 2, y + lines * line_h, p, len, c, a, shadow);
            ++lines;
        }
        p = (*q == '\0') ? q : ((last_sp && last_sp > p) ? last_sp + 1 : end);
    }
    return lines;
}

/* ---- the banner */
int bootui_has_banner(void)
{
    int has;
    art_lock();
    has = s_logo != NULL;
    art_unlock();
    return has;
}

int bootui_set_banner(const uint8_t* f, uint32_t size)
{
    int tx, ty, i;
    uint32_t* img;
    if (!f || size < 0x20 + 96 * 32 * 2 || (memcmp(f, "BNR1", 4) != 0 && memcmp(f, "BNR2", 4) != 0)) return 0;
    img = (uint32_t*) malloc(96 * 32 * sizeof(uint32_t));
    if (!img) return 0;
    f += 0x20;
    for (ty = 0; ty < 8; ++ty)
        for (tx = 0; tx < 24; ++tx)
            for (i = 0; i < 16; ++i) {
                const uint32_t v = ((uint32_t) f[0] << 8) | f[1];
                uint32_t r, g, b, a;
                const int x = tx * 4 + (i & 3), y = ty * 4 + (i >> 2);
                f += 2;
                if (v & 0x8000u) { r = ((v >> 10) & 31u) * 255u / 31u; g = ((v >> 5) & 31u) * 255u / 31u; b = (v & 31u) * 255u / 31u; a = 255u; }
                else { a = ((v >> 12) & 7u) * 255u / 7u; r = ((v >> 8) & 15u) * 17u; g = ((v >> 4) & 15u) * 17u; b = (v & 15u) * 17u; }
                img[y * 96 + x] = RGBA(r, g, b, a);
            }
    art_lock();
    free(s_logo);
    s_logo = img;
    s_bg_dirty = 1;
    art_unlock();
    return 1;
}

static uint32_t logo_texel(int x, int y)
{
    if (x < 0) x = 0;
    if (x > 95) x = 95;
    if (y < 0) y = 0;
    if (y > 31) y = 31;
    return s_logo[y * 96 + x];
}

/* Rounded metallic/glass badge card (SDF anti-aliased with soft drop shadow and top-lit rim). */
static void draw_glass_card(uint32_t* px, int x0, int y0, int x1, int y1, float r)
{
    const float cx = (float) (x0 + x1) * .5f, cy = (float) (y0 + y1) * .5f;
    const float hx = (float) (x1 - x0) * .5f - r, hy = (float) (y1 - y0) * .5f - r;
    int x, y;
    for (y = y0 - 6; y <= y1 + 10; ++y) {
        for (x = x0 - 6; x <= x1 + 6; ++x) {
            const float sx = fmaxf(fabsf((float) x + .5f - cx) - hx, 0.f);
            const float sy = fmaxf(fabsf((float) y + .5f - (cy + 4.f)) - hy, 0.f);
            const float sd = sqrtf(sx * sx + sy * sy) - r;
            if (sd > 0.f && sd < 8.f) {
                const float sh = (1.f - sd / 8.f);
                blend(px, x, y, RGBA(0, 2, 8, 0), (int) (sh * sh * 110.f));
            }
        }
    }
    for (y = y0 - 2; y <= y1 + 2; ++y) {
        const float vt = clampf((float) (y - y0) / (float) (y1 - y0), 0.f, 1.f);
        for (x = x0 - 2; x <= x1 + 2; ++x) {
            const float dx = fmaxf(fabsf((float) x + .5f - cx) - hx, 0.f);
            const float dy = fmaxf(fabsf((float) y + .5f - cy) - hy, 0.f);
            const float d = sqrtf(dx * dx + dy * dy) - r;
            const float cov = clampf(.5f - d, 0.f, 1.f);
            const float edge = clampf(.75f - fabsf(d + .5f), 0.f, 1.f);
            if (cov > 0.f) {
                const int fr = (int) (14.f - 7.f * vt), fg = (int) (22.f - 11.f * vt), fb = (int) (44.f - 20.f * vt);
                blend(px, x, y, RGBA(fr, fg, fb, 0), (int) (cov * 195.f));
            }
            if (edge > 0.f) {
                const float rim_a = 155.f - 65.f * vt;
                blend(px, x, y, RGBA(176, 206, 248, 0), (int) (edge * rim_a));
            }
        }
    }
}

/* Crisp 2x-3x opening.bnr inside a subtle metallic/glass badge frame (never blown up 6x). */
static void draw_logo_badge(uint32_t* px, int cx, int y0, int sc)
{
    const int w = 96 * sc, h = 32 * sc;
    const int x0 = cx - w / 2;
    const int pad_x = 12, pad_y = 10;
    const float ir = 5.f;
    const float icx = (float) x0 + (float) w * .5f, icy = (float) y0 + (float) h * .5f;
    const float ihx = (float) w * .5f - ir, ihy = (float) h * .5f - ir;
    int x, y;
    if (!s_logo) return;
    draw_glass_card(px, x0 - pad_x, y0 - pad_y, x0 + w + pad_x, y0 + h + pad_y, 12.f);
    for (y = 0; y < h; ++y)
        for (x = 0; x < w; ++x) {
            const float fx = ((float) x + .5f) / (float) sc - .5f, fy = ((float) y + .5f) / (float) sc - .5f;
            const int ix = (int) floorf(fx), iy = (int) floorf(fy);
            const float ax = fx - (float) ix, ay = fy - (float) iy;
            float acc[4] = { 0, 0, 0, 0 };
            int k;
            float rdx, rdy, cov;
            for (k = 0; k < 4; ++k) {
                const uint32_t t = logo_texel(ix + (k & 1), iy + (k >> 1));
                const float wgt = ((k & 1) ? ax : 1.f - ax) * ((k >> 1) ? ay : 1.f - ay);
                const float a = (float) (t >> 24) / 255.f;
                acc[0] += wgt * a * (float) (t & 255u); acc[1] += wgt * a * (float) ((t >> 8) & 255u);
                acc[2] += wgt * a * (float) ((t >> 16) & 255u); acc[3] += wgt * a;
            }
            rdx = fmaxf(fabsf((float) (x0 + x) + .5f - icx) - ihx, 0.f);
            rdy = fmaxf(fabsf((float) (y0 + y) + .5f - icy) - ihy, 0.f);
            cov = clampf(.5f - (sqrtf(rdx * rdx + rdy * rdy) - ir), 0.f, 1.f);
            if (acc[3] > 0.001f && cov > 0.f)
                blend(px, x0 + x, y0 + y, RGBA((int) (acc[0] / acc[3]), (int) (acc[1] / acc[3]), (int) (acc[2] / acc[3]), 0),
                      (int) (acc[3] * cov * 255.f));
        }
}

/* ---- Vita button glyphs.  The shared vocabulary's own 32x32 picture (melee_vita_ui_glyph_i4) paints into the game's font atlas and needs the disc's
 * fonts loaded, which these screens come before, so they draw the same two shapes themselves (cross: blue, circle: red, PS-style plate). */
static void draw_button(uint32_t* px, int cx, int cy, int which)   /* 0 cross, 1 circle */
{
    fill_circle(px, (float) cx, (float) cy, 17.f, RGBA(18, 24, 40, 0), 235);
    ring(px, (float) cx, (float) cy, 16.f, 2.f, RGBA(220, 228, 245, 0), 235);
    if (which == 0) {
        const uint32_t c = RGBA(120, 170, 255, 0);
        line(px, (float) cx - 7.f, (float) cy - 7.f, (float) cx + 7.f, (float) cy + 7.f, 3.f, c, 255);
        line(px, (float) cx + 7.f, (float) cy - 7.f, (float) cx - 7.f, (float) cy + 7.f, 3.f, c, 255);
    } else {
        ring(px, (float) cx, (float) cy, 7.5f, 3.f, RGBA(255, 110, 110, 0), 255);
    }
}

/* ---------------------------------------------------------------- the still picture */
static void build_title_backdrop(uint32_t* px)   /* full-res 960x544 1:1 copy or crisp bilinear fallback */
{
    int x, y;
    if (s_back_w == W && s_back_h == H) {
        for (y = 0; y < H; ++y) {
            const uint32_t d = (uint32_t) s_back_dim[y];
            const uint8_t* src = s_back + (size_t) y * (size_t) W * 3u;
            uint32_t* dst = px + (size_t) y * (size_t) W;
            if (d >= 256u) {
                for (x = 0; x < W; ++x) dst[x] = RGBA(src[x * 3], src[x * 3 + 1], src[x * 3 + 2], 255u);
            } else {
                for (x = 0; x < W; ++x) {
                    const uint32_t r = ((uint32_t) src[x * 3] * d + 128u) >> 8;
                    const uint32_t g = ((uint32_t) src[x * 3 + 1] * d + 128u) >> 8;
                    const uint32_t b = ((uint32_t) src[x * 3 + 2] * d + 128u) >> 8;
                    dst[x] = RGBA(r, g, b, 255u);
                }
            }
        }
        return;
    }
    for (y = 0; y < H; ++y) {
        const float fy = ((float) y + .5f) * (float) s_back_h / (float) H - .5f;
        const int y0 = (int) floorf(fy);
        const float ay = fy - (float) y0;
        const int ya = y0 < 0 ? 0 : y0, yb = y0 + 1 >= s_back_h ? s_back_h - 1 : y0 + 1;
        const float dim = (float) s_back_dim[y] / 256.f;
        for (x = 0; x < W; ++x) {
            const float fx = ((float) x + .5f) * (float) s_back_w / (float) W - .5f;
            const int x0 = (int) floorf(fx);
            const float ax = fx - (float) x0;
            const int xa = x0 < 0 ? 0 : x0, xb = x0 + 1 >= s_back_w ? s_back_w - 1 : x0 + 1;
            const uint8_t *p00 = s_back + ((size_t) ya * (size_t) s_back_w + (size_t) xa) * 3u;
            const uint8_t *p10 = s_back + ((size_t) ya * (size_t) s_back_w + (size_t) xb) * 3u;
            const uint8_t *p01 = s_back + ((size_t) yb * (size_t) s_back_w + (size_t) xa) * 3u;
            const uint8_t *p11 = s_back + ((size_t) yb * (size_t) s_back_w + (size_t) xb) * 3u;
            uint32_t c[3];
            int k;
            for (k = 0; k < 3; ++k) {
                const float v = (p00[k] * (1.f - ax) + p10[k] * ax) * (1.f - ay) + (p01[k] * (1.f - ax) + p11[k] * ax) * ay;
                c[k] = (uint32_t) clampf(v * dim + .5f, 0.f, 255.f);
            }
            px[y * W + x] = RGBA(c[0], c[1], c[2], 255u);
        }
    }
}

/* Deep midnight-indigo radial gradient with subtle top/bottom vignette (first-boot native Melee aesthetic). */
static void build_native_gradient(uint32_t* px)
{
    int x, y;
    for (y = 0; y < H; ++y) {
        const float v = (float) y / (float) H;
        const float dy = ((float) y - 220.f) / 310.f;
        const float edge_v = fabsf(v - .44f) * 2.f;
        const float v_vig = clampf(1.f - edge_v * edge_v * .32f, .62f, 1.f);
        for (x = 0; x < W; ++x) {
            const float dx = ((float) x - 480.f) / 520.f;
            const float dist = sqrtf(dx * dx + dy * dy);
            const float glow = clampf(1.f - dist, 0.f, 1.f);
            const float g2 = glow * glow;
            const float h_vig = clampf(1.f - dx * dx * .36f, .60f, 1.f);
            const float vign = v_vig * h_vig;
            const float r = (10.f + (3.f - 10.f) * v + 22.f * g2) * vign;
            const float g = (15.f + (6.f - 15.f) * v + 38.f * g2) * vign;
            const float b = (38.f + (16.f - 38.f) * v + 86.f * g2) * vign;
            px[y * W + x] = RGBA((int) clampf(r, 0.f, 255.f), (int) clampf(g, 0.f, 255.f), (int) clampf(b, 0.f, 255.f), 255u);
        }
    }
}

static void build_backdrop(uint32_t* px)
{
    if (s_back) { build_title_backdrop(px); return; }
    build_native_gradient(px);
}

/* The title capture has the game's own "PRESS START" and copyright lines exactly where the bar and its words go: from FROST_Y0 down
 * the picture turns soft (easing in down to FROST_Y1), so they read as background and ours as the only text.  Built once with the still picture. */
#define FROST_Y0 340
#define FROST_Y1 390
#define FROST_R 7
static void blur_line(uint32_t* dst, const uint32_t* src, int n, int dstep, int sstep)
{
    unsigned r = 0, g = 0, b = 0;
    int i;
    for (i = -FROST_R; i <= FROST_R; ++i) {
        const uint32_t c = src[(i < 0 ? 0 : i >= n ? n - 1 : i) * sstep];
        r += c & 255u; g += (c >> 8) & 255u; b += (c >> 16) & 255u;
    }
    for (i = 0; i < n; ++i) {
        const uint32_t in = src[(i + FROST_R + 1 >= n ? n - 1 : i + FROST_R + 1) * sstep], out = src[(i - FROST_R < 0 ? 0 : i - FROST_R) * sstep];
        dst[i * dstep] = RGBA(r / (2 * FROST_R + 1), g / (2 * FROST_R + 1), b / (2 * FROST_R + 1), 255u);
        r += (in & 255u) - (out & 255u); g += ((in >> 8) & 255u) - ((out >> 8) & 255u); b += ((in >> 16) & 255u) - ((out >> 16) & 255u);
    }
}

static void frost_bottom(uint32_t* px)
{
    const int rows = H - FROST_Y0;
    uint32_t* a = (uint32_t*) malloc((size_t) W * (size_t) rows * 8u);
    uint32_t* b;
    int x, y, pass;
    if (!a) return;
    b = a + (size_t) W * (size_t) rows;
    memcpy(a, px + (size_t) FROST_Y0 * W, (size_t) W * (size_t) rows * 4u);
    for (pass = 0; pass < 2; ++pass) {
        for (y = 0; y < rows; ++y) blur_line(b + (size_t) y * W, a + (size_t) y * W, W, 1, 1);
        for (x = 0; x < W; ++x) blur_line(a + x, b + x, rows, W, W);
    }
    for (y = 0; y < rows; ++y) {
        const int k = y >= FROST_Y1 - FROST_Y0 ? 255 : y * 255 / (FROST_Y1 - FROST_Y0);
        for (x = 0; x < W; ++x) blend(px, x, FROST_Y0 + y, a[(size_t) y * W + x], k);
    }
    free(a);
}

static void build_loading_bg(uint32_t* px)
{
    build_backdrop(px);
    if (s_back) { frost_bottom(px); return; }   /* the title capture carries the Melee logo, crisp above the bar */
    if (s_logo) {
        font_draw_center(px, &kFontMed, W / 2, 126, "SUPER SMASH BROS. MELEE HD", RGBA(242, 247, 255, 0), 255, 1);
        draw_feathered_rule(px, W / 2, 162, 220, 2, RGBA(130, 178, 245, 0), 140);
        draw_logo_badge(px, W / 2, 192, 3);
    } else {
        font_draw_center(px, &kFontMed, W / 2, 196, "SUPER SMASH BROS. MELEE HD", RGBA(242, 247, 255, 0), 255, 1);
        draw_feathered_rule(px, W / 2, 234, 220, 2, RGBA(130, 178, 245, 0), 140);
    }
}

/* ---- sleek bottom gradient scrim + anti-aliased SDF rounded capsule bar */
#define BAR_Y0 370
#define BAR_Y1 H
#define TRK_W 540
#define TRK_X ((W - TRK_W) / 2)
#define TRK_Y 458
#define TRK_H 16
#define BAR_PANEL_W 620
#define HINT_MAX_W (BAR_PANEL_W - 48)

static void draw_bottom_scrim(uint32_t* px)
{
    int y, x;
    for (y = BAR_Y0; y < BAR_Y1; ++y) {
        int a;
        if (y < 455) {
            const float t = (float) (y - BAR_Y0) / (float) (455 - BAR_Y0);
            const float s = t * t * (3.f - 2.f * t);
            a = (int) (148.f * s + .5f);
        } else {
            const float t = (float) (y - 455) / (float) (BAR_Y1 - 455);
            a = 148 + (int) (48.f * t + .5f);
        }
        if (a <= 0) continue;
        if (a > 255) a = 255;
        {
            const uint32_t ua = (uint32_t) a, inv = 256u - ua;
            const uint32_t sr = 4u * ua, sg = 7u * ua, sb = 16u * ua;
            uint32_t* row = px + (size_t) y * (size_t) W;
            for (x = 0; x < W; ++x) {
                const uint32_t d = row[x];
                const uint32_t r = ((d & 255u) * inv + sr) >> 8;
                const uint32_t g = (((d >> 8) & 255u) * inv + sg) >> 8;
                const uint32_t b = (((d >> 16) & 255u) * inv + sb) >> 8;
                row[x] = RGBA(r, g, b, 255u);
            }
        }
    }
}

static inline float capsule_sdf(float px, float py, float cx, float cy, float half_w, float r)
{
    const float hx = half_w > r ? (half_w - r) : 0.f;
    const float dx = fmaxf(fabsf(px - cx) - hx, 0.f);
    const float dy = py - cy;
    return sqrtf(dx * dx + dy * dy) - r;
}

const char* bootui_slow_hint(void)
{
    return "Still working. The first start takes a few minutes while graphics are prepared; later starts are quick.";
}

/* The bottom scrim, SDF capsule bar, labels, and pixel-wrapped hint over a copy of the still picture. */
static void draw_bar_part(uint32_t* px, const BootUiModel* m)
{
    const float r = (float) TRK_H * .5f;
    const float cx = (float) TRK_X + (float) TRK_W * .5f;
    const float cy = (float) TRK_Y + r;
    const float ix0 = (float) (TRK_X + 2);
    const float iw = (float) (TRK_W - 4);
    const float ir = r - 2.f;
    int x, y;
    draw_bottom_scrim(px);
    /* capsule track: subtle dark glass track with soft drop shadow and 1px top-lit rim */
    for (y = TRK_Y - 2; y < TRK_Y + TRK_H + 4; ++y) {
        const float py = (float) y + .5f;
        const float vt = clampf((py - (float) TRK_Y) / (float) TRK_H, 0.f, 1.f);
        for (x = TRK_X - 2; x < TRK_X + TRK_W + 2; ++x) {
            const float fpx = (float) x + .5f;
            const float d = capsule_sdf(fpx, py, cx, cy, (float) TRK_W * .5f, r);
            const float ds = capsule_sdf(fpx, py - 1.5f, cx, cy, (float) TRK_W * .5f, r);
            const float cov = clampf(.5f - d, 0.f, 1.f);
            const float edge = clampf(.6f - fabsf(d + .5f), 0.f, 1.f);
            if (d > 0.f && ds < 2.2f) {
                const float sh = clampf(1.f - fmaxf(ds, 0.f) / 2.2f, 0.f, 1.f);
                blend(px, x, y, RGBA(0, 2, 8, 0), (int) (sh * 95.f));
            }
            if (cov > 0.f) {
                const int tr = (int) (6.f + 5.f * vt), tg = (int) (10.f + 7.f * vt), tb = (int) (20.f + 12.f * vt);
                blend(px, x, y, RGBA(tr, tg, tb, 0), (int) (cov * 218.f));
            }
            if (edge > 0.f) {
                const float rim_a = 155.f - 65.f * vt;
                blend(px, x, y, RGBA(180, 212, 250, 0), (int) (edge * rim_a));
            }
        }
    }
    /* capsule fill (inset 2 px, clipped cleanly inside the inner track capsule) */
    if (m->progress >= 0.f) {
        const float fill_w = iw * clampf(m->progress, 0.f, 1.f);
        if (fill_w >= 1.f) {
            const float fcx = ix0 + fill_w * .5f;
            const float fr = fminf(ir, fill_w * .5f);
            const float glint = fmodf((float) m->t * 0.42f, 1.85f) * (float) (TRK_W + 140) - 70.f;
            const int x_end = (int) ceilf(ix0 + fill_w) + 1;
            const int x_lim = x_end < TRK_X + TRK_W - 1 ? x_end : TRK_X + TRK_W - 1;
            for (y = TRK_Y + 1; y < TRK_Y + TRK_H - 1; ++y) {
                const float py = (float) y + .5f;
                const float ny = clampf((py - cy) / ir, -1.f, 1.f);
                const float gloss = ny < 0.f ? (1.f + (-ny) * .16f) : (1.f - ny * .24f);
                const float spec_top = ny < -.15f ? ((-ny - .15f) / .85f) * .22f : 0.f;
                for (x = TRK_X + 1; x < x_lim; ++x) {
                    const float fpx = (float) x + .5f;
                    const float d_trk = capsule_sdf(fpx, py, cx, cy, iw * .5f, ir);
                    const float d_fil = capsule_sdf(fpx, py, fcx, cy, fill_w * .5f, fr);
                    const float cov = fminf(clampf(.5f - d_trk, 0.f, 1.f), clampf(.5f - d_fil, 0.f, 1.f));
                    float u, rr, gg, bb, gdist;
                    if (cov <= 0.f) continue;
                    u = clampf((fpx - ix0) / iw, 0.f, 1.f);
                    if (u < .65f) {
                        const float k = u / .65f;
                        rr = 58.f + (108.f - 58.f) * k;
                        gg = 148.f + (218.f - 148.f) * k;
                        bb = 255.f;
                    } else {
                        const float k = (u - .65f) / .35f;
                        rr = 108.f + (255.f - 108.f) * k;
                        gg = 218.f + (216.f - 218.f) * k;
                        bb = 255.f + (118.f - 255.f) * k;
                    }
                    rr = rr * gloss + (255.f - rr * gloss) * spec_top;
                    gg = gg * gloss + (255.f - gg * gloss) * spec_top;
                    bb = bb * gloss + (255.f - bb * gloss) * spec_top;
                    gdist = fabsf((fpx - (float) TRK_X) - glint) / 52.f;
                    if (gdist < 1.f) {
                        const float k = .5f * (1.f + cosf(gdist * 3.14159265f)) * .48f;
                        rr += (255.f - rr) * k;
                        gg += (255.f - gg) * k;
                        bb += (255.f - bb) * k;
                    }
                    blend(px, x, y, RGBA((int) clampf(rr, 0.f, 255.f), (int) clampf(gg, 0.f, 255.f), (int) clampf(bb, 0.f, 255.f), 0),
                          (int) (cov * 255.f));
                }
            }
        }
    } else {
        /* Indeterminate mode: smooth cosine-eased rounded capsule pill clipped cleanly inside the capsule track. */
        const float pos = .5f - .5f * cosf((float) m->t * 2.4f);
        const float seg = 148.f;
        const float x0 = ix0 + pos * (iw - seg);
        const float pcx = x0 + seg * .5f;
        int xs = (int) floorf(x0) - 1;
        int xe = (int) ceilf(x0 + seg) + 1;
        if (xs < TRK_X + 1) xs = TRK_X + 1;
        if (xe > TRK_X + TRK_W - 1) xe = TRK_X + TRK_W - 1;
        for (y = TRK_Y + 1; y < TRK_Y + TRK_H - 1; ++y) {
            const float py = (float) y + .5f;
            const float ny = clampf((py - cy) / ir, -1.f, 1.f);
            const float gloss = ny < 0.f ? (1.f + (-ny) * .16f) : (1.f - ny * .24f);
            const float spec_top = ny < -.15f ? ((-ny - .15f) / .85f) * .22f : 0.f;
            for (x = xs; x < xe; ++x) {
                const float fpx = (float) x + .5f;
                const float d_trk = capsule_sdf(fpx, py, cx, cy, iw * .5f, ir);
                const float d_pil = capsule_sdf(fpx, py, pcx, cy, seg * .5f, ir);
                const float cov = fminf(clampf(.5f - d_trk, 0.f, 1.f), clampf(.5f - d_pil, 0.f, 1.f));
                float u, center_glow, rr, gg, bb;
                if (cov <= 0.f) continue;
                u = clampf((fpx - x0) / seg, 0.f, 1.f);
                center_glow = sinf(u * 3.14159265f);
                rr = (74.f + 92.f * center_glow) * gloss;
                gg = (168.f + 68.f * center_glow) * gloss;
                bb = 255.f * gloss;
                rr += (255.f - rr) * spec_top;
                gg += (255.f - gg) * spec_top;
                bb += (255.f - bb) * spec_top;
                blend(px, x, y, RGBA((int) clampf(rr, 0.f, 255.f), (int) clampf(gg, 0.f, 255.f), (int) clampf(bb, 0.f, 255.f), 0),
                      (int) (cov * 245.f));
            }
        }
    }
    /* Crisp anti-aliased status label centered above the bar, with right-aligned percentage when determinate. */
    {
        int pct_x = TRK_X + TRK_W;
        if (m->progress >= 0.f) {
            char pc[8];
            int v = m->progress >= 0.995f ? 100 : (int) (clampf(m->progress, 0.f, 1.f) * 100.f);
            int pw;
            if (v < 0) v = 0;
            if (v > 99 && m->progress < 0.995f) v = 99;
            if (v > 100) v = 100;
            snprintf(pc, sizeof pc, "%d%%", v);
            pw = font_measure(&kFontMed, pc);
            pct_x = TRK_X + TRK_W - pw;
            font_draw(px, &kFontMed, pct_x, 424, pc, RGBA(208, 236, 255, 0), 255, 1);
        }
        if (m->label && m->label[0]) {
            const int lw = font_measure(&kFontMed, m->label);
            int lx = (W - lw) / 2;
            if (m->progress >= 0.f && lx + lw + 16 > pct_x) {
                lx = pct_x - 16 - lw;
                if (lx < TRK_X) lx = TRK_X;
            }
            font_draw(px, &kFontMed, lx, 424, m->label, RGBA(244, 248, 255, 0), 255, 1);
        }
    }
    if (m->sub && m->sub[0])
        font_draw_center(px, &kFontBody, W / 2, 480, m->sub, RGBA(186, 204, 234, 0), 255, 1);
    if (m->hint) {
        const char* h = m->hint_text ? m->hint_text : bootui_slow_hint();
        const int hint_y = (m->sub && m->sub[0]) ? 501 : 482;
        font_draw_wrapped_center(px, &kFontBody, W / 2, hint_y, HINT_MAX_W, 21, 2, h, RGBA(255, 214, 128, 0), 255, 1);
    }
}

static void apply_fade(uint32_t* px, int fade)
{
    int i;
    const uint32_t k = (uint32_t) (255 - (fade < 0 ? 0 : fade > 255 ? 255 : fade));
    if (fade <= 0) return;
    for (i = 0; i < W * H; ++i) {
        const uint32_t d = px[i];
        px[i] = RGBA(((d & 255u) * k) / 255u, (((d >> 8) & 255u) * k) / 255u, (((d >> 16) & 255u) * k) / 255u, 255u);
    }
}

/* ---------------------------------------------------------------- error screens */
static const char* term(int id, const char* fallback)
{
    const char* t = melee_vita_ui_term ? melee_vita_ui_term(id) : NULL;
    return t && t[0] ? t : fallback;
}

const char* bootui_err_title(int err)
{
    switch (err) {
        case BUI_ERR_NO_DISC: return "Game disc image not found";
        case BUI_ERR_BAD_DISC: return "This disc image cannot be used";
        case BUI_ERR_WRONG_REV: return "Wrong version of the game disc";
        case BUI_ERR_SAVE: return "Save data problem";
        case BUI_ERR_NO_AUDIO: return "Sound could not start";
        case BUI_ERR_NO_COMPILER: return "Shader compiler not installed";
        case BUI_ERR_OUT_OF_MEMORY: return "Out of memory";
        case BUI_ERR_SAVE_DAMAGED: return "Save data could not be read";
        case BUI_ERR_LOW_SPACE: return "Memory card almost full";
        case BUI_ERR_DISC_READ: return "The game disc image cannot be read";
        case BUI_ERR_SAFE_START: return "Safe Start";
        case BUI_ERR_STUCK: return "Melee HD is not getting anywhere";
        case BUI_ERR_SAVE_READ: return "Save data cannot be read right now";
        case BUI_ERR_SAVE_OLDER: return "An older copy will be used";
        default: return "Melee HD has stopped";
    }
}

const char* bootui_err_body(int err)
{
    static char buf[640];
    const char* dev = term(UI_TERM_DEVICE, "PS Vita");
    const char* save = term(UI_TERM_SAVE_DATA, "save data");
    switch (err) {
        case BUI_ERR_NO_DISC:
            snprintf(buf, sizeof buf, "Melee HD runs from your own copy of Super Smash Bros. Melee|(NTSC-U, version 1.02, game ID GALE01).||Copy GALE01.iso or the extracted game/ folder to your %s at|ux0:data/melee-hd/ (or uma0: / imc0: on PS TV / USB),|then start Melee HD again.", dev);
            break;
        case BUI_ERR_BAD_DISC:
            snprintf(buf, sizeof buf, "The game disc image cannot be used (wrong game, incomplete copy,|or damaged file table). Melee HD needs a complete NTSC-U v1.02|GALE01.iso or extracted game/ folder; please copy it again.");
            break;
        case BUI_ERR_WRONG_REV:
            snprintf(buf, sizeof buf, "This image is Melee, but not version 1.02 (NTSC-U, revision 2).|Other versions are NOT SUPPORTED: they can show wrong graphics, crash,|or lose %s, and problems on them will not be fixed.|You can still try it at your own risk.", save);
            break;
        case BUI_ERR_SAVE:
            snprintf(buf, sizeof buf, "Melee HD cannot write its %s to ux0:data/melee-hd.|Free some space on the Vita memory card or check that it is not locked.|You can still play, but nothing will be saved.", save);
            break;
        case BUI_ERR_NO_AUDIO:
            snprintf(buf, sizeof buf, "The %s did not give Melee HD a sound output.|Close other applications that play sound, or restart the console.|You can still play without sound.", dev);
            break;
        case BUI_ERR_NO_COMPILER:
            snprintf(buf, sizeof buf, "libshacccg.suprx is not installed on this %s.|Some graphics may be missing without libshacccg.suprx.|Put it in ur0:data to enable runtime shader compilation,|or choose Continue to play with the precompiled shader pack.", dev);
            break;
        case BUI_ERR_OUT_OF_MEMORY:
            snprintf(buf, sizeof buf, "Melee HD ran out of memory.|Close other applications and start the game again.|If it keeps happening, set cache_mb=24 in ux0:data/melee-hd/config.txt.");
            break;
        case BUI_ERR_SAVE_DAMAGED:
            snprintf(buf, sizeof buf, "The %s index in ux0:data/melee-hd/save is damaged and could not be|rebuilt. Your %s files have NOT been deleted (the damaged index was|renamed to card.index.bad-N). You can play now without saving; send|melee-hd.log if this repeats.", save, save);
            break;
        case BUI_ERR_LOW_SPACE:
            snprintf(buf, sizeof buf, "ux0: is almost full. Melee HD can still save, but a save, the|shader cache or the log may fail to write. Free some space on the|%s's memory card (at least 64 MB is recommended).", dev);
            break;
        case BUI_ERR_DISC_READ:
            snprintf(buf, sizeof buf, "Melee HD could not read the game disc image several times in a row.|If you use an SD2Vita or USB storage, check that the card is seated|and working; otherwise copy GALE01.iso (or the game/ folder) again.|The details are in ux0:data/melee-hd/melee-hd.log.");
            break;
        case BUI_ERR_SAFE_START:
            snprintf(buf, sizeof buf, "This start uses Safe Start: optional speed-ups and extras are off|until the game is closed (it may run slower). The next start is normal.|If the game only works this way, send ux0:data/melee-hd/melee-hd.log.crash.|Hold L+R while starting Melee HD to use Safe Start again.");
            break;
        case BUI_ERR_STUCK:
            snprintf(buf, sizeof buf, "Start-up has stopped moving.|Check that the game disc image is on a working Vita memory card and that|the %s has enough battery, then try again. If it keeps happening,|send ux0:data/melee-hd/melee-hd.log (the line below says where it stood).", dev);
            break;
        case BUI_ERR_SAVE_READ:
            snprintf(buf, sizeof buf, "The memory card did not give Melee HD a file in ux0:data/melee-hd.|Nothing has been changed. If you use an SD2Vita, check that the card|is seated, wait a moment and try again.|The details are in ux0:data/melee-hd/melee-hd.log.");
            break;
        case BUI_ERR_SAVE_OLDER:
            snprintf(buf, sizeof buf, "A %s or settings file is damaged or missing.|Melee HD will use the copy from the save before it, so your latest|change may be gone. Choose Exit to keep the files as they are now.", save);
            break;
        default:
            snprintf(buf, sizeof buf, "The game hit a fatal error and cannot continue.|The details are in ux0:data/melee-hd/melee-hd.log|(or melee-hd.log.prev after restarting). Send that file if it recurs.");
            break;
    }
    return buf;
}

static const char* continue_label(int err)
{
    switch (err) {
        case BUI_ERR_SAVE: return "Play without saving";
        case BUI_ERR_NO_AUDIO: return "Continue without sound";
        case BUI_ERR_WRONG_REV: return "Try anyway (unsupported)";
        case BUI_ERR_NO_COMPILER: return "Continue";
        case BUI_ERR_SAVE_DAMAGED: return "Play without saving";
        case BUI_ERR_LOW_SPACE: return "Continue";
        case BUI_ERR_DISC_READ: return "Try again";
        case BUI_ERR_SAFE_START: return "Start";
        case BUI_ERR_STUCK: return "Keep waiting";
        case BUI_ERR_SAVE_READ: return "Try again";
        case BUI_ERR_SAVE_OLDER: return "Use the older copy";
        default: return "Continue";
    }
}

static void draw_error(uint32_t* px, const BootUiModel* m)
{
    char body[640], *p, *e;
    int y;
    const int accent_fatal = m->err == BUI_ERR_FATAL || m->err == BUI_ERR_OUT_OF_MEMORY;
    build_backdrop(px);
    if (s_back) fill_rect(px, 0, 0, W, H, RGBA(5, 8, 18, 0), 205);   /* keep error text crisp over full-brightness title art */
    if (s_logo) draw_logo_badge(px, W / 2, 32, 3);
    else font_draw_center(px, &kFontMed, W / 2, 66, "SUPER SMASH BROS. MELEE HD", RGBA(242, 247, 255, 0), 255, 1);
    /* a thin feathered accent rule and the title */
    draw_feathered_rule(px, W / 2, 152, 300, 2, accent_fatal ? RGBA(255, 110, 100, 0) : RGBA(255, 196, 70, 0), 220);
    font_draw_center(px, &kFontMed, W / 2, 168, bootui_err_title(m->err),
                     accent_fatal ? RGBA(255, 134, 124, 0) : RGBA(255, 210, 96, 0), 255, 1);
    snprintf(body, sizeof body, "%s", bootui_err_body(m->err));
    y = 216;
    for (p = body;;) {
        e = strchr(p, '|');
        if (e) *e = 0;
        if (*p) {
            const int lines = font_draw_wrapped_center(px, &kFontBody, W / 2, y, W - 100, 26, 4, p, RGBA(226, 233, 248, 0), 255, 1);
            y += (lines > 0 ? lines : 1) * 26;
        } else {
            y += 12;
        }
        if (!e) break;
        p = e + 1;
    }
    if (m->detail && m->detail[0]) {
        char d[144];
        snprintf(d, sizeof d, "%.140s", m->detail);
        font_draw_wrapped_center(px, &kFontBody, W / 2, y + 10, W - 100, 24, 2, d, RGBA(136, 208, 255, 0), 255, 1);
    }
    /* the prompt row: [X] ...   [O] Exit */
    if (m->can_continue) {
        const char* a = continue_label(m->err);
        const int wa = 42 + font_measure(&kFontMed, a), wb = 42 + font_measure(&kFontMed, "Exit"), gap = 56;
        const int x0 = (W - (wa + gap + wb)) / 2;
        draw_button(px, x0 + 17, 498, 0);
        font_draw(px, &kFontMed, x0 + 42, 485, a, RGBA(242, 246, 255, 0), 255, 1);
        draw_button(px, x0 + wa + gap + 17, 498, 1);
        font_draw(px, &kFontMed, x0 + wa + gap + 42, 485, "Exit", RGBA(242, 246, 255, 0), 255, 1);
    } else {
        const int w = 42 + font_measure(&kFontMed, "Exit"), x0 = (W - w) / 2;
        draw_button(px, x0 + 17, 498, 0);
        font_draw(px, &kFontMed, x0 + 42, 485, "Exit", RGBA(242, 246, 255, 0), 255, 1);
    }
}

/* ---------------------------------------------------------------- compose */
static void compose_locked(uint32_t* px, const BootUiModel* m)
{
    if (m->mode == 1) { draw_error(px, m); apply_fade(px, m->fade); return; }
    if (!s_bg) { s_bg = (uint32_t*) malloc((size_t) W * (size_t) H * 4u); s_bg_dirty = 1; }
    if (s_bg && s_bg_dirty) { build_loading_bg(s_bg); s_bg_dirty = 0; }
    if (s_bg) memcpy(px, s_bg, (size_t) W * (size_t) H * 4u); else build_loading_bg(px);
    draw_bar_part(px, m);
    apply_fade(px, m->fade);
}

void bootui_compose(uint32_t* px, const BootUiModel* m)
{
    art_lock();
    compose_locked(px, m);
    art_unlock();
}

void bootui_compose_bar(uint32_t* px, const BootUiModel* m, int* y0, int* y1)
{
    const int a = BAR_Y0, b = BAR_Y1;
    if (y0) *y0 = a;
    if (y1) *y1 = b;
    art_lock();
    if (!s_bg || s_bg_dirty || m->mode != 0) {
        compose_locked(px, m);
        art_unlock();
        if (y0) *y0 = 0;
        if (y1) *y1 = H;
        return;
    }
    memcpy(px + (size_t) a * (size_t) W, s_bg + (size_t) a * (size_t) W, (size_t) (b - a) * (size_t) W * 4u);
    draw_bar_part(px, m);
    if (m->fade > 0) {
        apply_fade(px, m->fade);
        if (y0) *y0 = 0;
        if (y1) *y1 = H;
    }
    art_unlock();
}
