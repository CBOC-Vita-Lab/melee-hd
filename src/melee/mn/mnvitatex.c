/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Texture inspection / replacement helpers for the Vita UI (host dev tool: MELEE_VITAIZE_TEXDUMP=<dir> writes PPM pictures of every texture of a
 * scanned model; the output is game art and stays on the machine that made it). */
#include "mnvitatex.h"

#ifdef TARGET_PC
#include <stdio.h>
#include <dolphin/os.h>
#include <stdlib.h>
#include <string.h>

#include <sysdolphin/baselib/dobj.h>
#include <sysdolphin/baselib/jobj.h>
#include <sysdolphin/baselib/mobj.h>
#include <sysdolphin/baselib/tobj.h>
#include <sysdolphin/baselib/sislib_font.h>
#include "pc/disc.h"

static void put(u8* px, int x, int y, int w, u8 r, u8 g, u8 b, u8 a)
{
    u8* d = px + ((size_t) y * w + x) * 4;
    d[0] = r; d[1] = g; d[2] = b; d[3] = a;
}

static void c565(u16 v, u8* r, u8* g, u8* b)
{
    *r = (u8) (((v >> 11) & 31) * 255 / 31);
    *g = (u8) (((v >> 5) & 63) * 255 / 63);
    *b = (u8) ((v & 31) * 255 / 31);
}

static void c5a3(u16 v, u8* r, u8* g, u8* b, u8* a)
{
    if (v & 0x8000) {
        *r = (u8) (((v >> 10) & 31) * 255 / 31); *g = (u8) (((v >> 5) & 31) * 255 / 31); *b = (u8) ((v & 31) * 255 / 31); *a = 255;
    } else {
        *a = (u8) (((v >> 12) & 7) * 255 / 7);
        *r = (u8) (((v >> 8) & 15) * 255 / 15); *g = (u8) (((v >> 4) & 15) * 255 / 15); *b = (u8) ((v & 15) * 255 / 15);
    }
}

static u16 rd16(const u8* p) { return (u16) ((p[0] << 8) | p[1]); }

/* Decode level 0 of a GX texture to RGBA8; lut may be NULL for non-indexed formats. */
static u8* decode(const u8* d, int w, int h, int fmt, const u8* lut, int lutfmt)
{
    u8* out = (u8*) calloc((size_t) w * h, 4);
    int bw, bh, bpp, tx, ty, x, y;
    size_t off = 0;
    if (!out) return NULL;
    switch (fmt) {
    case 0: case 8: bw = 8; bh = 8; bpp = 4; break;
    case 1: case 2: case 9: bw = 8; bh = 4; bpp = 8; break;
    case 3: case 4: case 5: case 10: bw = 4; bh = 4; bpp = 16; break;
    case 6: bw = 4; bh = 4; bpp = 32; break;
    case 14: bw = 8; bh = 8; bpp = 4; break;
    default: free(out); return NULL;
    }
    for (ty = 0; ty < (h + bh - 1) / bh; ty++) {
        for (tx = 0; tx < (w + bw - 1) / bw; tx++) {
            if (fmt == 14) {
                int sub;
                for (sub = 0; sub < 4; sub++) {
                    const u8* b = d + off + sub * 8;
                    u16 c0 = rd16(b), c1 = rd16(b + 2);
                    u8 col[4][4];
                    int i;
                    c565(c0, &col[0][0], &col[0][1], &col[0][2]); col[0][3] = 255;
                    c565(c1, &col[1][0], &col[1][1], &col[1][2]); col[1][3] = 255;
                    if (c0 > c1) {
                        for (i = 0; i < 3; i++) { col[2][i] = (u8) ((2 * col[0][i] + col[1][i]) / 3); col[3][i] = (u8) ((col[0][i] + 2 * col[1][i]) / 3); }
                        col[2][3] = col[3][3] = 255;
                    } else {
                        for (i = 0; i < 3; i++) col[2][i] = (u8) ((col[0][i] + col[1][i]) / 2);
                        col[2][3] = 255; col[3][0] = col[3][1] = col[3][2] = col[3][3] = 0;
                    }
                    for (y = 0; y < 4; y++)
                        for (x = 0; x < 4; x++) {
                            int idx = (b[4 + y] >> (6 - 2 * x)) & 3;
                            int px = tx * 8 + (sub & 1) * 4 + x, py = ty * 8 + (sub >> 1) * 4 + y;
                            if (px < w && py < h) put(out, px, py, w, col[idx][0], col[idx][1], col[idx][2], col[idx][3]);
                        }
                }
                off += 32;
                continue;
            }
            for (y = 0; y < bh; y++) {
                for (x = 0; x < bw; x++) {
                    int px = tx * bw + x, py = ty * bh + y;
                    u8 r = 0, g = 0, b = 0, a = 255;
                    const u8* t = d + off;
                    if (fmt == 6) {
                        size_t o = (size_t) (y * 4 + x) * 2;
                        a = t[o]; r = t[o + 1]; g = t[32 + o]; b = t[32 + o + 1];
                    } else if (bpp == 4) {
                        int v = t[(y * bw + x) / 2];
                        v = (x & 1) ? (v & 15) : (v >> 4);
                        if (fmt == 0) { r = g = b = a = (u8) (v * 17); }
                        else if (lut) {
                            if (lutfmt == 0) { r = g = b = lut[v * 2 + 1]; a = lut[v * 2]; }
                            else if (lutfmt == 1) c565(rd16(lut + v * 2), &r, &g, &b);
                            else c5a3(rd16(lut + v * 2), &r, &g, &b, &a);
                        }
                    } else if (bpp == 8) {
                        int v = t[y * bw + x];
                        if (fmt == 1) { r = g = b = a = (u8) v; }
                        else if (fmt == 2) { a = (u8) ((v >> 4) * 17); r = g = b = (u8) ((v & 15) * 17); }
                        else if (lut) {
                            if (lutfmt == 0) { r = g = b = lut[v * 2 + 1]; a = lut[v * 2]; }
                            else if (lutfmt == 1) c565(rd16(lut + v * 2), &r, &g, &b);
                            else c5a3(rd16(lut + v * 2), &r, &g, &b, &a);
                        }
                    } else if (bpp == 16) {
                        u16 v = rd16(t + (y * 4 + x) * 2);
                        if (fmt == 3) { a = (u8) (v >> 8); r = g = b = (u8) (v & 255); }
                        else if (fmt == 4) c565(v, &r, &g, &b);
                        else c5a3(v, &r, &g, &b, &a);
                    }
                    if (px < w && py < h) put(out, px, py, w, r, g, b, a);
                }
            }
            off += (size_t) bw * bh * bpp / 8;
        }
    }
    return out;
}

static int s_count;

static void dump_img(const char* dir, const char* tag, const char* kind, HSD_TObj* t, HSD_ImageDesc* im)
{
    char path[512];
    FILE* f;
    u8* rgba;
    int w, h, fmt, i;
    const u8* data;
    const u8* lut = NULL;
    int lutfmt = 0;
    if (im == NULL) return;
    w = im->width; h = im->height; fmt = (int) im->format;
    data = (const u8*) DP(u8, im->image_ptr);
    if (t && t->tlut) { lut = (const u8*) t->tlut->lut; lutfmt = (int) t->tlut->fmt; }
    rgba = decode(data, w, h, fmt, lut, lutfmt);
    snprintf(path, sizeof path, "%s/%s_%03d_%s_%dx%d_f%d.ppm", dir, tag, s_count++, kind, w, h, fmt);
    if (!rgba) { OSReport("vitaize tex: %s undecodable (fmt %d)\n", path, fmt); return; }
    f = fopen(path, "wb");
    if (f) {
        fprintf(f, "P6\n%d %d\n255\n", w, h);
        for (i = 0; i < w * h; i++) {
            const u8* p = rgba + i * 4;
            int bg = (((i % w) / 8 + (i / w) / 8) & 1) ? 96 : 64;
            u8 rgb[3];
            rgb[0] = (u8) ((p[0] * p[3] + bg * (255 - p[3])) / 255);
            rgb[1] = (u8) ((p[1] * p[3] + bg * (255 - p[3])) / 255);
            rgb[2] = (u8) ((p[2] * p[3] + bg * (255 - p[3])) / 255);
            fwrite(rgb, 1, 3, f);
        }
        fclose(f);
    }
    {
        unsigned hh = 2166136261u;
        size_t n = (size_t) w * h * (fmt == 0 || fmt == 8 || fmt == 14 ? 1 : fmt == 6 ? 4 : (fmt == 1 || fmt == 2 || fmt == 9) ? 1 : 2) / ((fmt == 0 || fmt == 8 || fmt == 14) ? 2 : 1), q;
        for (q = 0; q < n; q++) hh = (hh ^ data[q]) * 16777619u;
        OSReport("vitaize tex: %s fnv=%08x\n", path, hh);
    }
    free(rgba);
}

static void scan(const char* dir, const char* tag, HSD_JObj* j, int depth)
{
    for (; j != NULL; j = HSD_JObjGetNext(j)) {
        HSD_DObj* d;
        for (d = HSD_JObjGetDObj(j); d != NULL; d = d->next) {
            HSD_TObj* t = d->mobj ? d->mobj->tobj : NULL;
            for (; t != NULL; t = t->next) {
                int n;
                dump_img(dir, tag, "t", t, t->imagedesc);
                for (n = 0; t->imagetbl != NULL && n < (int) t->n_imagetbl; n++)
                    dump_img(dir, tag, "tbl", t, (HSD_ImageDesc*) DP(HSD_ImageDesc, t->imagetbl[n].v));
            }
        }
        scan(dir, tag, HSD_JObjGetChild(j), depth + 1);
        if (depth == 0) break;
    }
}

void melee_vita_tex_scan(HSD_JObj* root, const char* tag)
{
    const char* dir = getenv("MELEE_VITAIZE_TEXDUMP");
    if (dir == NULL || root == NULL) return;
    scan(dir, tag, root, 0);
}

/* ---- run-time repaint of GameCube button art in UI textures --------------------------------------------------------------------- */
#include "mnvitaui.h"

extern int melee_vita_pad_get_physical_button_for_action(int action) __attribute__((weak));
extern bool melee_vita_pad_is_handheld(void) __attribute__((weak)); /* pad.c */

typedef struct Cov { int w, h; u8 v[64][176]; } Cov; /* 8-bit coverage canvas */

static void cov_glyph(Cov* c, MeleeVitaGlyph g, int x0, int y0, int size)
{
    const u8* src = melee_vita_ui_glyph_i4(g);
    int x, y, sx, sy;
    if (!src) return;
    for (y = 0; y < size; y++) {
        for (x = 0; x < size; x++) {
            int acc = 0, n = 0;
            for (sy = y * 32 / size; sy < (y + 1) * 32 / size || sy == y * 32 / size; sy++)
                for (sx = x * 32 / size; sx < (x + 1) * 32 / size || sx == x * 32 / size; sx++) {
                    int tile = (sy / 8) * 4 + sx / 8, in = (sy % 8) * 8 + sx % 8;
                    int b = src[tile * 32 + in / 2];
                    acc += (in & 1) ? (b & 15) : (b >> 4);
                    n++;
                }
            if (x0 + x >= 0 && x0 + x < c->w && y0 + y >= 0 && y0 + y < c->h) {
                int v = acc * 255 / (15 * n);
                if (v > c->v[y0 + y][x0 + x]) c->v[y0 + y][x0 + x] = (u8) v;
            }
        }
    }
}

/* 3x5 pixel letters/digits for buttons that have no picture (START, SELECT, REAR L/R, etc.) and '+'. */
static const u8 k_font_alpha[26][5] = {
    { 2, 5, 7, 5, 5 }, /* A */ { 6, 5, 6, 5, 6 }, /* B */ { 7, 4, 4, 4, 7 }, /* C */ { 6, 5, 5, 5, 6 }, /* D */
    { 7, 4, 6, 4, 7 }, /* E */ { 7, 4, 6, 4, 4 }, /* F */ { 7, 4, 5, 5, 7 }, /* G */ { 5, 5, 7, 5, 5 }, /* H */
    { 7, 2, 2, 2, 7 }, /* I */ { 1, 1, 1, 5, 7 }, /* J */ { 5, 5, 6, 5, 5 }, /* K */ { 4, 4, 4, 4, 7 }, /* L */
    { 5, 7, 7, 5, 5 }, /* M */ { 6, 5, 5, 5, 5 }, /* N */ { 7, 5, 5, 5, 7 }, /* O */ { 7, 5, 7, 4, 4 }, /* P */
    { 7, 5, 5, 7, 1 }, /* Q */ { 6, 5, 6, 5, 5 }, /* R */ { 7, 4, 7, 1, 7 }, /* S */ { 7, 2, 2, 2, 2 }, /* T */
    { 5, 5, 5, 5, 7 }, /* U */ { 5, 5, 5, 5, 2 }, /* V */ { 5, 5, 7, 7, 5 }, /* W */ { 5, 5, 2, 5, 5 }, /* X */
    { 5, 5, 2, 2, 2 }, /* Y */ { 7, 1, 2, 4, 7 }, /* Z */
};
static const u8 k_font_digit[10][5] = {
    { 7, 5, 5, 5, 7 }, /* 0 */ { 2, 6, 2, 2, 7 }, /* 1 */ { 7, 1, 7, 4, 7 }, /* 2 */ { 7, 1, 7, 1, 7 }, /* 3 */
    { 5, 5, 7, 1, 1 }, /* 4 */ { 7, 4, 7, 1, 7 }, /* 5 */ { 7, 4, 7, 5, 7 }, /* 6 */ { 7, 1, 1, 2, 2 }, /* 7 */
    { 7, 5, 7, 5, 7 }, /* 8 */ { 7, 5, 7, 1, 7 }, /* 9 */
};
static const u8 k_font_sym[3][5] = {
    { 0, 2, 7, 2, 0 }, /* + */ { 0, 0, 7, 0, 0 }, /* - */ { 1, 1, 2, 4, 4 }, /* / */
};

static const u8* font_glyph_3x5(char ch)
{
    if (ch >= 'a' && ch <= 'z') ch = (char) (ch - 32);
    if (ch >= 'A' && ch <= 'Z') return k_font_alpha[ch - 'A'];
    if (ch >= '0' && ch <= '9') return k_font_digit[ch - '0'];
    if (ch == '+') return k_font_sym[0];
    if (ch == '-') return k_font_sym[1];
    if (ch == '/') return k_font_sym[2];
    return NULL;
}

static int cov_word(Cov* c, const char* w, int x0, int y0, int scale, int draw)
{
    int x = x0;
    for (; *w; w++) {
        const u8* rows;
        if (*w == ' ') {
            x += 2 * scale;
            continue;
        }
        rows = font_glyph_3x5(*w);
        if (rows != NULL && draw) {
            int r, q, a, b;
            for (r = 0; r < 5; r++)
                for (q = 0; q < 3; q++)
                    if (rows[r] & (4 >> q))
                        for (a = 0; a < scale; a++)
                            for (b = 0; b < scale; b++) {
                                int px = x + q * scale + b, py = y0 + r * scale + a;
                                if (px >= 0 && px < c->w && py >= 0 && py < c->h) c->v[py][px] = 255;
                            }
        }
        x += 3 * scale + scale;
    }
    return x > x0 ? x - x0 - scale : 0;
}

static bool glyph_has_art(MeleeVitaGlyph g)
{
    return g != VUI_GLYPH_SELECT && g != VUI_GLYPH_START && melee_vita_ui_glyph_i4(g) != NULL;
}

static int item_width(MeleeVitaGlyph g, int size)
{
    Cov dummy;
    if (glyph_has_art(g)) return size;
    dummy.w = dummy.h = 0;
    return cov_word(&dummy, melee_vita_ui_glyph_name(g), 0, 0, 2, 0);
}

static void cov_item(Cov* c, MeleeVitaGlyph g, int x, int y, int size)
{
    if (glyph_has_art(g)) {
        cov_glyph(c, g, x, y, size);
    } else {
        cov_word(c, melee_vita_ui_glyph_name(g), x, y + (size - 10) / 2, 2, 1);
    }
}

/* Write coverage into an IA4 texture region: white fill with a dark halo (like the game's own icons). */
static void write_ia4(u8* data, int w, int h, const Cov* c, int x0, int y0, int x1, int y1)
{
    int pw = (w + 7) & ~7, x, y, dx, dy;
    for (y = y0; y < y1 && y < h; y++) {
        for (x = x0; x < x1 && x < w; x++) {
            int cv = c->v[y][x], halo = cv;
            int ia, off;
            for (dy = -1; dy <= 1; dy++)
                for (dx = -1; dx <= 1; dx++) {
                    int yy = y + dy, xx = x + dx;
                    if (yy >= 0 && yy < c->h && xx >= 0 && xx < c->w && c->v[yy][xx] > halo) halo = c->v[yy][xx];
                }
            {
                int a = (halo * 15 + 127) / 255, inten = halo ? (cv * 15 + halo / 2) / halo : 0;
                ia = (a << 4) | inten;
            }
            off = ((y / 4) * (pw / 8) + x / 8) * 32 + (y % 4) * 8 + (x % 8);
            data[off] = (u8) ia;
        }
    }
}


/* Draw ASCII text with the game's own font glyphs (cell height ch) into the canvas; returns the width.  embolden adds one pixel of weight. */
static int cov_text(Cov* c, const char* text, int x0, int y0, int ch, int embolden, int draw)
{
    int x = x0, i;
    for (i = 0; text[i]; i++) {
        int slot = melee_vita_ui_font_slot(text[i]);
        int gx, gy, l, r, adv;
        if (!slot) { x += ch / 3; continue; }
        l = HSD_SisLib_8040CB00[slot].left;
        r = HSD_SisLib_8040CB00[slot].right;
        adv = (32 - l - r) * ch / 32 + 1;
        for (gy = 0; draw && gy < ch; gy++) {
            for (gx = 0; gx < adv; gx++) {
                int sx = l + gx * 32 / ch, sy = gy * 32 / ch, tile = (sy / 8) * 4 + sx / 8, in = (sy % 8) * 8 + sx % 8;
                int b = HSD_SisLib_FontAtlas[slot].data[tile * 32 + in / 2];
                int v = ((in & 1) ? (b & 15) : (b >> 4)) * 255 / 15;
                int px = x + gx, py = y0 + gy;
                if (px >= 0 && px < c->w && py >= 0 && py < c->h && v > c->v[py][px]) c->v[py][px] = (u8) v;
                if (embolden && px + 1 < c->w && py >= 0 && py < c->h && v > c->v[py][px + 1]) c->v[py][px + 1] = (u8) v;
            }
        }
        x += adv;
    }
    return x - x0;
}

/* Write coverage into an I4 texture (intensity = alpha), no halo. */
static void write_i4(u8* data, int w, int h, const Cov* c)
{
    int pw = (w + 7) & ~7, x, y;
    for (y = 0; y < h; y++) {
        for (x = 0; x < w; x++) {
            int v = (y < c->h && x < c->w) ? (c->v[y][x] * 15 + 127) / 255 : 0;
            int off = ((y / 8) * (pw / 8) + x / 8) * 32 + (y % 8) * 4 + (x % 8) / 2;
            data[off] = (u8) ((x & 1) ? ((data[off] & 0xF0) | v) : ((data[off] & 0x0F) | (v << 4)));
        }
    }
}

static void patch_snap_img(HSD_ImageDesc* im, int in_arrows)
{
    static Cov c;
    int w = im->width, h = im->height, fmt = (int) im->format;
    u8* data = (u8*) DP(u8, im->image_ptr);
    MeleeVitaGlyph g;
    memset(&c, 0, sizeof c);
    c.w = w > 176 ? 176 : w; c.h = h > 64 ? 64 : h;
    if (fmt == 0 && w == 128 && h == 28) { /* "NINTENDO GAMECUBE" card logo */
        int tw = cov_text(&c, "SAVE DATA", 0, 0, 22, 1, 0);
        cov_text(&c, "SAVE DATA", (w - tw) / 2, 3, 22, 1, 1);
        write_i4(data, w, h, &c);
    } else if (fmt == 0 && w == 80 && h == 16) { /* "SLOT" */
        int tw = cov_text(&c, "SAVE DATA", 0, 0, 14, 1, 0);
        cov_text(&c, "SAVE DATA", (w - tw) / 2, 1, 14, 1, 1);
        write_i4(data, w, h, &c);
    } else if (fmt == 0 && in_arrows && ((w == 8 && h == 16) || (w == 16 && h == 16))) { /* slot letters A / B: no slots on the Vita */
        write_i4(data, w, h, &c);
    } else if (fmt == 0 && w == 160 && h == 56) { /* "Select new photo location. A Confirm B Cancel" */
        int x, y0 = 32;
        MeleeVitaGlyph ga, gb;
        cov_text(&c, "Select save location.", 4, 4, 17, 0, 1);
        x = 4;
        if (melee_vita_ui_action_glyph(VUI_ACT_A, &ga)) { cov_item(&c, ga, x, y0, 18); x += item_width(ga, 18) + 3; }
        x += cov_text(&c, "Confirm", x, y0 + 1, 15, 0, 1) + 10;
        if (melee_vita_ui_action_glyph(VUI_ACT_B, &gb)) { cov_item(&c, gb, x, y0, 18); x += item_width(gb, 18) + 3; }
        cov_text(&c, "Cancel", x, y0 + 1, 15, 0, 1);
        write_i4(data, w, h, &c);
    } else if (fmt == 2 && w == 24 && h == 20) { /* L / R page hint */
        MeleeVitaGlyph gl, gr;
        if (melee_vita_ui_action_glyph(VUI_ACT_L, &gl) && melee_vita_ui_action_glyph(VUI_ACT_R, &gr)) {
            cov_item(&c, gl, 4, 1, 9);
            cov_item(&c, gr, 4, 10, 9);
            write_ia4(data, w, h, &c, 0, 0, w, h);
        }
    }
    (void) g;
}

static void patch_snap_walk(HSD_JObj* j, int in_arrows, int depth)
{
    for (; j != NULL; j = HSD_JObjGetNext(j)) {
        HSD_DObj* d;
        for (d = HSD_JObjGetDObj(j); d != NULL; d = d->next) {
            HSD_TObj* t = d->mobj ? d->mobj->tobj : NULL;
            for (; t != NULL; t = t->next)
                if (t->imagedesc != NULL) patch_snap_img(t->imagedesc, in_arrows);
        }
        patch_snap_walk(HSD_JObjGetChild(j), in_arrows, depth + 1);
        if (depth == 0) break;
    }
}

/* Snapshots (memory card) screen: the card pictures say save data, the prompts show the live Vita buttons. in_arrows: the slot-plate tree. */
void melee_vita_tex_patch_snap(HSD_JObj* root, int in_arrows)
{
    melee_vita_ui_init();
    patch_snap_walk(root, in_arrows, 0);
}

typedef struct PlateItem {
    bool has_glyph;
    MeleeVitaGlyph g;
    const char* word;
    const char* compact_word;
} PlateItem;

static bool play_action_plate_item(int action, PlateItem* out)
{
    if (melee_vita_ui_play_action_glyph(action, &out->g)) {
        out->has_glyph = true;
        out->word = NULL;
        out->compact_word = NULL;
        return true;
    }
    if (melee_vita_pad_get_physical_button_for_action != NULL) {
        int phys = melee_vita_pad_get_physical_button_for_action(action);
        if (phys == 12) {
            out->has_glyph = false;
            out->word = "REAR L";
            out->compact_word = "RL";
            return true;
        }
        if (phys == 13) {
            out->has_glyph = false;
            out->word = "REAR R";
            out->compact_word = "RR";
            return true;
        }
    }
    return false;
}

/* One item of the quit-combo plate: the glyph, or its name in the plate's small capitals ("SEL"/"RL"/"RR" when the plate is tight). */
static int combo_item(Cov* c, const PlateItem* it, int x, int size, int compact, int draw)
{
    if (!it->has_glyph) {
        const char* label = compact ? it->compact_word : it->word;
        return cov_word(c, label, x, 3 + (16 - 10) / 2, 2, draw);
    }
    if (compact && it->g == VUI_GLYPH_SELECT) return cov_word(c, "SEL", x, 3 + (16 - 10) / 2, 2, draw);
    if (glyph_has_art(it->g)) {
        if (draw) cov_glyph(c, it->g, x, 3 + (16 - size) / 2, size);
        return size;
    }
    if (draw) cov_item(c, it->g, x, 3, 16);
    return item_width(it->g, 16);
}

static void patch_combo(HSD_ImageDesc* im)
{
    static Cov c;
    static const int acts[4] = { VUI_ACT_L, VUI_ACT_R, VUI_ACT_A, VUI_ACT_START };
    PlateItem items[4];
    int i, n, x, total = 0, plus = 7, size = 16, compact = 0, w = im->width, h = im->height;
    u8* data = (u8*) DP(u8, im->image_ptr);
    memset(&c, 0, sizeof c);
    c.w = w; c.h = h > 64 ? 64 : h;
    if (melee_vita_pad_is_handheld != NULL && melee_vita_pad_is_handheld()) {
        /* a Vita's own buttons: physical L + R + START, whatever the layout (mnhdset.c mnHdSet_PauseQuitChord) */
        static const MeleeVitaGlyph phys[3] = { VUI_GLYPH_L, VUI_GLYPH_R, VUI_GLYPH_START };
        for (n = 0; n < 3; n++) {
            items[n].has_glyph = true;
            items[n].g = phys[n];
            items[n].word = items[n].compact_word = NULL;
        }
    } else {
        for (n = 0; n < 4; n++)
            if (!play_action_plate_item(acts[n], &items[n])) return; /* the quit combo: the layout's buttons */
    }
    /* two word buttons (the Default layout: SELECT + R + Square + START, or REAR L/R) do not fit the 112 px the plate shows: "SEL"/"RL"/"RR", 14 px glyphs, tighter "+" */
    for (;;) {
        total = 0;
        for (i = 0; i < n; i++) total += combo_item(&c, &items[i], 0, size, compact, 0);
        total += (n - 1) * plus;
        if (total <= w - 12 || compact) break;
        compact = 1; size = 14; plus = 6;
    }
    x = (w - total) / 2;
    for (i = 0; i < n; i++) {
        x += combo_item(&c, &items[i], x, size, compact, 1);
        if (i < n - 1) { cov_word(&c, "+", x + (plus - 6) / 2 + (compact ? 0 : 1), 6, 2, 1); x += plus; }
    }
    write_ia4(data, w, h, &c, 6, 1, w - 6, 20);
}

static void patch_retry(HSD_ImageDesc* im)
{
    static Cov c;
    PlateItem item;
    int w = im->width, h = im->height, size = 16;
    u8* data = (u8*) DP(u8, im->image_ptr);
    memset(&c, 0, sizeof c);
    c.w = w; c.h = h > 64 ? 64 : h;
    if (!play_action_plate_item(VUI_ACT_Z, &item)) return; /* Z-Retry: the layout's Z */
    if (item.has_glyph) {
        cov_item(&c, item.g, (w - item_width(item.g, size)) / 2, 3, size);
    } else {
        int tw = cov_word(&c, item.word, 0, 0, 2, 0);
        const char* label = (tw <= w - 12) ? item.word : item.compact_word;
        tw = cov_word(&c, label, 0, 0, 2, 0);
        cov_word(&c, label, (w - tw) / 2, 3 + (size - 10) / 2, 2, 1);
    }
    write_ia4(data, w, h, &c, 6, 1, w - 6, 20);
}

static void patch_walk(HSD_JObj* j, int depth)
{
    for (; j != NULL; j = HSD_JObjGetNext(j)) {
        HSD_DObj* d;
        for (d = HSD_JObjGetDObj(j); d != NULL; d = d->next) {
            HSD_TObj* t = d->mobj ? d->mobj->tobj : NULL;
            for (; t != NULL; t = t->next) {
                HSD_ImageDesc* im = t->imagedesc;
                if (im != NULL && (int) im->format == 2) {
                    if (im->width == 124 && im->height == 36) patch_combo(im);
                    else if (im->width == 80 && im->height == 36) patch_retry(im);
                }
            }
        }
        patch_walk(HSD_JObjGetChild(j), depth + 1);
        if (depth == 0) break;
    }
}


/* Options-menu label "Rumble" -> "Vibration" (only shown with a rumble-capable controller).  Matched by an FNV-1a hash of the 176x30 IA4 image
 * data, so no game data is stored here; filled from the host texture log (MELEE_VITAIZE_TEXDUMP prints fnv=). */
static const unsigned k_rumble_label_hash[] = { 0x020c2e03u };

static unsigned fnv_bytes(const u8* d, size_t n)
{
    unsigned h = 2166136261u;
    size_t i;
    for (i = 0; i < n; i++) h = (h ^ d[i]) * 16777619u;
    return h;
}

static void patch_label(HSD_ImageDesc* im, const char* text)
{
    static Cov c;
    int w = im->width, h = im->height, x, total = 0, i;
    u8* data = (u8*) DP(u8, im->image_ptr);
    const int ch = 26;
    memset(&c, 0, sizeof c);
    c.w = w; c.h = h > 64 ? 64 : h;
    for (i = 0; text[i]; i++) {
        int slot = melee_vita_ui_font_slot(text[i]);
        total += slot ? (32 - HSD_SisLib_8040CB00[slot].left - HSD_SisLib_8040CB00[slot].right) * ch / 32 + 1 : ch / 3;
    }
    x = (w - total) / 2;
    for (i = 0; text[i]; i++) {
        int slot = melee_vita_ui_font_slot(text[i]);
        int gx, gy, l, r, adv;
        if (!slot) { x += ch / 3; continue; }
        l = HSD_SisLib_8040CB00[slot].left;
        r = HSD_SisLib_8040CB00[slot].right;
        adv = (32 - l - r) * ch / 32 + 1;
        for (gy = 0; gy < ch; gy++) {
            for (gx = 0; gx < adv; gx++) {
                int sx = l + gx * 32 / ch, sy = gy * 32 / ch, tile = (sy / 8) * 4 + sx / 8, in = (sy % 8) * 8 + sx % 8;
                int b = HSD_SisLib_FontAtlas[slot].data[tile * 32 + in / 2];
                int v = ((in & 1) ? (b & 15) : (b >> 4)) * 255 / 15;
                int px = x + gx, py = 2 + gy;
                if (px >= 0 && px < w && py < c.h && v > c.v[py][px]) c.v[py][px] = (u8) v;
                if (px + 1 < w && py < c.h && v > c.v[py][px + 1]) c.v[py][px + 1] = (u8) v; /* the label font is heavier than the menu font */
            }
        }
        x += adv;
    }
    write_ia4(data, w, h, &c, 0, 0, w, h);
}

static void patch_options_img(HSD_ImageDesc* im)
{
    size_t k;
    unsigned hh;
    if (im == NULL || im->width != 176 || im->height != 30 || (int) im->format != 2) return;
    hh = fnv_bytes((const u8*) DP(u8, im->image_ptr), 176 * 30);
    for (k = 0; k < sizeof k_rumble_label_hash / sizeof k_rumble_label_hash[0]; k++)
        if (hh != 0 && k_rumble_label_hash[k] == hh) patch_label(im, "Vibration");
}

static void patch_options_walk(HSD_JObj* j, int depth)
{
    for (; j != NULL; j = HSD_JObjGetNext(j)) {
        HSD_DObj* d;
        for (d = HSD_JObjGetDObj(j); d != NULL; d = d->next) {
            HSD_TObj* t = d->mobj ? d->mobj->tobj : NULL;
            for (; t != NULL; t = t->next) {
                int n;
                patch_options_img(t->imagedesc);
                for (n = 0; t->imagetbl != NULL && n < (int) t->n_imagetbl; n++)
                    patch_options_img((HSD_ImageDesc*) DP(HSD_ImageDesc, t->imagetbl[n].v));
            }
        }
        patch_options_walk(HSD_JObjGetChild(j), depth + 1);
        if (depth == 0) break;
    }
}

/* Options menu item labels: "Rumble" reads "Vibration" when a rumble-capable controller makes the entry visible. */
void melee_vita_tex_patch_options(HSD_JObj* root)
{
    melee_vita_ui_init();
    if (!melee_vita_ui_rumble_available()) return;
    patch_options_walk(root, 0);
}

/* Pause overlay (GmPause): the quit combination and Z retry plates show the live Vita buttons. */
void melee_vita_tex_patch_pause(HSD_JObj* root)
{
    melee_vita_ui_init();
    patch_walk(root, 0);
}
#else
void melee_vita_tex_patch_pause(HSD_JObj* root) { (void) root; }
void melee_vita_tex_patch_snap(HSD_JObj* root, int in_arrows) { (void) root; (void) in_arrows; }
void melee_vita_tex_patch_options(HSD_JObj* root) { (void) root; }
void melee_vita_tex_scan(HSD_JObj* root, const char* tag) { (void) root; (void) tag; }
#endif
