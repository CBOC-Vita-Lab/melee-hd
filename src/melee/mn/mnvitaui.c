/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Vita UI vocabulary: see mnvitaui.h.  Glyph art is generated here (original shapes, 4-bit intensity like the game's own font glyphs);
 * wording is our own.  No game text or picture is stored in this file. */
#include "mnvitaui.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <Runtime/platform.h>
#include "pc/region.h"
#include <sysdolphin/baselib/sislib.h>
#include <sysdolphin/baselib/sislib_font.h>

/* Mirrors of platforms/vita-hd/src/pad_mapping.h (MeleePadAction / MeleeVitaPhysicalButton); the mapping itself is read live. */
enum { ACT_A = 0, ACT_B, ACT_X, ACT_Y, ACT_L, ACT_R, ACT_Z, ACT_START, ACT_COUNT };

/* Provided by platforms/vita-hd/src/pad.c on the console; weak so the host harness (no Vita pad layer) uses the default mapping. */
extern int melee_vita_pad_get_physical_button_for_action(int action) __attribute__((weak));
/* The button giving an action right now: on a handheld the fixed menu buttons outside a match (Cross = A), the layout in a match. */
extern int melee_vita_pad_get_active_physical_button_for_action(int action) __attribute__((weak));
/* Optional: nonzero when a rumble-capable controller (PS TV DS3/DS4) drives a port. */
extern int melee_vita_pad_rumble_capable(void) __attribute__((weak));
/* Optional: true when running on PlayStation TV / Vita TV. */
extern bool melee_vita_is_pstv(void) __attribute__((weak));
extern bool hdset_is_pstv(void) __attribute__((weak));

static bool ui_is_pstv(void)
{
    if (melee_vita_is_pstv != NULL) return melee_vita_is_pstv();
    if (hdset_is_pstv != NULL) return hdset_is_pstv();
    {
        const char* e = getenv("MELEE_VITAIZE_PSTV");
        if (e == NULL || e[0] == '\0') e = getenv("MELEE_HOST_PSTV");
        return e != NULL && e[0] == '1';
    }
}

static const char* const k_terms[VUI_TERM_COUNT] = {
    "PS Vita", "save data", "Save data", "Vibration", "controller", "Left Stick", "Right Stick", "D-pad",
};

const char* melee_vita_ui_term(MeleeVitaTerm term)
{
    if (term == VUI_TERM_DEVICE && ui_is_pstv()) return "PS TV";
    return (unsigned) term < VUI_TERM_COUNT ? k_terms[term] : "";
}

static const char* const k_glyph_names[VUI_GLYPH_COUNT] = {
    "Cross", "Circle", "Square", "Triangle", "L", "R", "SELECT", "START", "L2", "R2", "L3", "R3", "Left Stick", "Right Stick", "D-pad",
};

const char* melee_vita_ui_glyph_name(MeleeVitaGlyph g)
{
    if (ui_is_pstv()) {
        if (g == VUI_GLYPH_L) return "L1";
        if (g == VUI_GLYPH_R) return "R1";
    }
    return (unsigned) g < VUI_GLYPH_COUNT ? k_glyph_names[g] : "";
}

/* Text being bound that describes gameplay (trophy texts: "press the A Button" means the attack button): the layout's buttons, not the
 * menu's.  Set only around one text rewrite (melee_vita_ui_text_override). */
static bool s_play_text;

static bool phys_glyph(int phys, MeleeVitaGlyph* out)
{
    if (phys < 0 || phys >= VUI_GLYPH_R3 + 1) return false;
    *out = (MeleeVitaGlyph) phys;
    return true;
}

/* The player's layout (what an action is in a match). */
bool melee_vita_ui_play_action_glyph(int action, MeleeVitaGlyph* out)
{
    /* host harness (no pad layer): the handheld default, Brawler: A=Square B=Circle X=Cross Y=Triangle L=SELECT R=R Z=L START=START */
    static const int dflt[ACT_COUNT] = { VUI_GLYPH_SQUARE, VUI_GLYPH_CIRCLE, VUI_GLYPH_CROSS, VUI_GLYPH_TRIANGLE,
                                         VUI_GLYPH_SELECT, VUI_GLYPH_R, VUI_GLYPH_L, VUI_GLYPH_START };
    if (action < 0 || action >= ACT_COUNT) return false;
    return phys_glyph(melee_vita_pad_get_physical_button_for_action != NULL ? melee_vita_pad_get_physical_button_for_action(action)
                                                                            : dflt[action], out);
}

/* What the buttons do right now: the menu buttons in a menu (handheld), the layout in a match. */
bool melee_vita_ui_action_glyph(int action, MeleeVitaGlyph* out)
{
    int phys;
    if (action < 0 || action >= ACT_COUNT) return false;
    if (s_play_text) return melee_vita_ui_play_action_glyph(action, out);
    if (melee_vita_pad_get_active_physical_button_for_action != NULL) {
        phys = melee_vita_pad_get_active_physical_button_for_action(action);
    } else if (melee_vita_pad_get_physical_button_for_action != NULL) {
        phys = melee_vita_pad_get_physical_button_for_action(action);
    } else {
        /* host harness: the handheld menu buttons: A=Cross B=Circle X=Square Y=Triangle L=L R=R Z=SELECT START=START */
        static const int dflt[ACT_COUNT] = { VUI_GLYPH_CROSS, VUI_GLYPH_CIRCLE, VUI_GLYPH_SQUARE, VUI_GLYPH_TRIANGLE,
                                             VUI_GLYPH_L, VUI_GLYPH_R, VUI_GLYPH_SELECT, VUI_GLYPH_START };
        phys = dflt[action];
    }
    return phys_glyph(phys, out);
}

bool melee_vita_ui_pad_button_glyph(unsigned mask, MeleeVitaGlyph* out)
{
    switch (mask) {
    case 0x0100: return melee_vita_ui_action_glyph(ACT_A, out);     /* PAD_BUTTON_A */
    case 0x0200: return melee_vita_ui_action_glyph(ACT_B, out);     /* PAD_BUTTON_B */
    case 0x0400: return melee_vita_ui_action_glyph(ACT_X, out);     /* PAD_BUTTON_X */
    case 0x0800: return melee_vita_ui_action_glyph(ACT_Y, out);     /* PAD_BUTTON_Y */
    case 0x1000: return melee_vita_ui_action_glyph(ACT_START, out); /* PAD_BUTTON_START */
    case 0x0010: return melee_vita_ui_action_glyph(ACT_Z, out);     /* PAD_TRIGGER_Z */
    case 0x0020: return melee_vita_ui_action_glyph(ACT_R, out);     /* PAD_TRIGGER_R */
    case 0x0040: return melee_vita_ui_action_glyph(ACT_L, out);     /* PAD_TRIGGER_L */
    default: return false;
    }
}

bool melee_vita_ui_rumble_available(void)
{
    if (melee_vita_pad_rumble_capable != NULL) return melee_vita_pad_rumble_capable() != 0;
    {
        const char* e = getenv("MELEE_VITAIZE_RUMBLE"); /* host tests */
        return e != NULL && e[0] == '1';
    }
}

/* ---- glyph art -------------------------------------------------------------------------------------------------------------- */

#define GLYPH_PX 32
#define GLYPH_BYTES 512 /* 32x32 I4, 8x8 tiles, like the game's font atlas */

/* Font atlas entries (indices into the font's Shift-JIS table) that no English text table uses (single kanji only the Japanese credits could
 * use); chosen from a dump of every USA SIS table (see the vitaize report).  0 = no picture, the button is written as a word. */
static const int k_lut[VUI_GLYPH_COUNT] = { 264, 265, 267, 268, 269, 270, 0, 0, 272, 273, 274, 275, 277, 278, 279 };
static int s_slot[VUI_GLYPH_COUNT];
static u8 s_glyph_i4[VUI_GLYPH_COUNT][GLYPH_BYTES];
static bool s_inited;

typedef struct Seg { float x0, y0, x1, y1; } Seg;

static float seg_dist(float px, float py, const Seg* s)
{
    float dx = s->x1 - s->x0, dy = s->y1 - s->y0;
    float t = ((px - s->x0) * dx + (py - s->y0) * dy) / (dx * dx + dy * dy + 1e-6f);
    float cx, cy;
    if (t < 0) t = 0;
    if (t > 1) t = 1;
    cx = s->x0 + t * dx;
    cy = s->y0 + t * dy;
    return sqrtf((px - cx) * (px - cx) + (py - cy) * (py - cy));
}

static float strokes_dist(float px, float py, const Seg* s, int n)
{
    float best = 1e9f;
    int i;
    for (i = 0; i < n; i++) {
        float d = seg_dist(px, py, &s[i]);
        if (d < best) best = d;
    }
    return best;
}

/* Letter L and R as stroke lists in a box centred on (cx, cy) of height h. */
static int letter_segs(char letter, float cx, float cy, float h, Seg* out)
{
    float w = h * 0.62f, l = cx - w * 0.5f, r = cx + w * 0.5f, t = cy - h * 0.5f, b = cy + h * 0.5f;
    int n = 0;
    if (letter == 'L') {
        out[n++] = (Seg){ l, t, l, b };
        out[n++] = (Seg){ l, b, r, b };
    } else { /* R */
        float mid = cy - h * 0.02f;
        out[n++] = (Seg){ l, t, l, b };
        out[n++] = (Seg){ l, t, r - w * 0.2f, t };
        out[n++] = (Seg){ r - w * 0.2f, t, r, t + h * 0.14f };
        out[n++] = (Seg){ r, t + h * 0.14f, r, mid - h * 0.12f };
        out[n++] = (Seg){ r, mid - h * 0.12f, r - w * 0.2f, mid };
        out[n++] = (Seg){ r - w * 0.2f, mid, l, mid };
        out[n++] = (Seg){ l + w * 0.45f, mid, r, b };
    }
    return n;
}

/* Digits 1, 2, 3 as stroke lists in a box centred on (cx, cy) of height h. */
static int digit_segs(char digit, float cx, float cy, float h, Seg* out)
{
    float w = h * 0.56f, l = cx - w * 0.5f, r = cx + w * 0.5f, t = cy - h * 0.5f, b = cy + h * 0.5f;
    int n = 0;
    if (digit == '1') {
        float sx = cx + w * 0.08f;
        out[n++] = (Seg){ sx, t, sx, b };
        out[n++] = (Seg){ l + w * 0.08f, t + h * 0.26f, sx, t };
        out[n++] = (Seg){ l, b, r, b };
    } else if (digit == '2') {
        out[n++] = (Seg){ l, t + h * 0.18f, l + w * 0.22f, t };
        out[n++] = (Seg){ l + w * 0.22f, t, r - w * 0.22f, t };
        out[n++] = (Seg){ r - w * 0.22f, t, r, t + h * 0.18f };
        out[n++] = (Seg){ r, t + h * 0.18f, r, t + h * 0.36f };
        out[n++] = (Seg){ r, t + h * 0.36f, l, b };
        out[n++] = (Seg){ l, b, r, b };
    } else if (digit == '3') {
        out[n++] = (Seg){ l, t, r - w * 0.18f, t };
        out[n++] = (Seg){ r - w * 0.18f, t, r, t + h * 0.15f };
        out[n++] = (Seg){ r, t + h * 0.15f, r, cy - h * 0.12f };
        out[n++] = (Seg){ r, cy - h * 0.12f, r - w * 0.18f, cy };
        out[n++] = (Seg){ l + w * 0.22f, cy, r - w * 0.18f, cy };
        out[n++] = (Seg){ r - w * 0.18f, cy, r, cy + h * 0.12f };
        out[n++] = (Seg){ r, cy + h * 0.12f, r, b - h * 0.15f };
        out[n++] = (Seg){ r, b - h * 0.15f, r - w * 0.18f, b };
        out[n++] = (Seg){ r - w * 0.18f, b, l, b };
    }
    return n;
}

/* Coverage 0..1 of glyph g at (x, y) in 0..32 space. */
static float glyph_inside(MeleeVitaGlyph g, float x, float y)
{
    const float c = 16.0f, th = 1.7f; /* half stroke */
    Seg seg[20];
    int n;
    float dx = x - c, dy = y - c, d = sqrtf(dx * dx + dy * dy);
    switch (g) {
    case VUI_GLYPH_CROSS:
        seg[0] = (Seg){ 8.5f, 8.5f, 23.5f, 23.5f };
        seg[1] = (Seg){ 23.5f, 8.5f, 8.5f, 23.5f };
        return strokes_dist(x, y, seg, 2) < th + 0.4f;
    case VUI_GLYPH_CIRCLE:
        return fabsf(d - 9.5f) < th + 0.3f;
    case VUI_GLYPH_SQUARE:
        return (fabsf(dx) < 9.5f + th && fabsf(dy) < 9.5f + th) && !(fabsf(dx) < 9.5f - th && fabsf(dy) < 9.5f - th);
    case VUI_GLYPH_TRIANGLE:
        seg[0] = (Seg){ 16.0f, 6.0f, 25.5f, 23.0f };
        seg[1] = (Seg){ 25.5f, 23.0f, 6.5f, 23.0f };
        seg[2] = (Seg){ 6.5f, 23.0f, 16.0f, 6.0f };
        return strokes_dist(x, y, seg, 3) < th + 0.2f;
    case VUI_GLYPH_L:
    case VUI_GLYPH_R:
    case VUI_GLYPH_L2:
    case VUI_GLYPH_R2:
    case VUI_GLYPH_L3:
    case VUI_GLYPH_R3: {
        char letter = (g == VUI_GLYPH_L || g == VUI_GLYPH_L2 || g == VUI_GLYPH_L3) ? 'L' : 'R';
        char digit = (g == VUI_GLYPH_L2 || g == VUI_GLYPH_R2) ? '2'
                   : (g == VUI_GLYPH_L3 || g == VUI_GLYPH_R3) ? '3'
                   : ui_is_pstv() ? '1' : '\0';
        if (g == VUI_GLYPH_L3 || g == VUI_GLYPH_R3) {
            /* stick click (L3/R3): solid circular cap with L3/R3 cut out */
            if (d > 12.5f) return 0;
        } else {
            /* shoulder / trigger key: filled rounded bar with label cut out */
            float hw = digit ? 13.5f : 12.5f;
            float hh = (digit == '2') ? 9.5f : (digit ? 9.0f : 8.5f);
            float rr = (digit == '2') ? 4.5f : 4.0f;
            float qx = fabsf(dx) - (hw - rr), qy = fabsf(dy) - (hh - rr);
            float sd = sqrtf((qx > 0 ? qx : 0) * (qx > 0 ? qx : 0) + (qy > 0 ? qy : 0) * (qy > 0 ? qy : 0)) + (qx > qy ? (qx < 0 ? qx : 0) : (qy < 0 ? qy : 0)) - rr;
            if (sd > 0) return 0;
        }
        if (digit != '\0') {
            float ch = 9.0f;
            float cut = 1.05f;
            n = letter_segs(letter, c - 4.6f, c, ch, seg);
            n += digit_segs(digit, c + 4.6f, c, ch, seg + n);
            return strokes_dist(x, y, seg, n) >= cut;
        }
        n = letter_segs(letter, c, c, 10.0f, seg);
        return strokes_dist(x, y, seg, n) >= 1.5f;
    }
    case VUI_GLYPH_LSTICK:
    case VUI_GLYPH_RSTICK: {
        if (fabsf(d - 11.0f) < 1.6f) return 1;
        n = letter_segs(g == VUI_GLYPH_LSTICK ? 'L' : 'R', c, c, 11.0f, seg);
        return strokes_dist(x, y, seg, n) < 1.35f;
    }
    case VUI_GLYPH_DPAD: {
        float ax = fabsf(dx), ay = fabsf(dy);
        float arm = 4.2f, len = 12.5f;
        if (ax < arm && ay < len) return 1;
        if (ay < arm && ax < len) return 1;
        return 0;
    }
    default:
        return 0;
    }
}

static void paint_glyph(MeleeVitaGlyph g, u8* out)
{
    int px, py, sx, sy;
    memset(out, 0, GLYPH_BYTES);
    for (py = 0; py < GLYPH_PX; py++) {
        for (px = 0; px < GLYPH_PX; px++) {
            int hit = 0, level, tile, in, off;
            for (sy = 0; sy < 4; sy++)
                for (sx = 0; sx < 4; sx++)
                    hit += glyph_inside(g, px + (sx + 0.5f) / 4.0f, py + (sy + 0.5f) / 4.0f) ? 1 : 0;
            level = (hit * 15 + 8) / 16;
            tile = (py / 8) * 4 + (px / 8);
            in = (py % 8) * 8 + (px % 8);
            off = tile * 32 + in / 2;
            out[off] = (u8) ((in & 1) ? (out[off] | level) : (out[off] | (level << 4)));
        }
    }
}

void melee_vita_ui_init(void)
{
    int g;
    if (s_inited) return;
    s_inited = true;
    for (g = 0; g < VUI_GLYPH_COUNT; g++) {
        paint_glyph((MeleeVitaGlyph) g, s_glyph_i4[g]);
        s_slot[g] = 0;
        if (k_lut[g] > 0 && !pc_region_pal) {
            int slot = (((int) HSD_SisLib_8040C680[k_lut[g]].hi << 8) | HSD_SisLib_8040C680[k_lut[g]].lo) - 0x2000;
            if (slot > 0 && slot < (int) HSD_SISLIB_FONT_GLYPHS) {
                s_slot[g] = slot;
                memcpy(HSD_SisLib_FontAtlas[slot].data, s_glyph_i4[g], GLYPH_BYTES);
                /* margins: nearly the full 32 px cell */
                HSD_SisLib_8040CB00[slot].left = 2;
                HSD_SisLib_8040CB00[slot].right = 2;
            }
        }
    }
}

const unsigned char* melee_vita_ui_glyph_i4(MeleeVitaGlyph g)
{
    melee_vita_ui_init();
    return (unsigned) g < VUI_GLYPH_COUNT ? s_glyph_i4[g] : NULL;
}

int melee_vita_ui_glyph_slot(MeleeVitaGlyph g)
{
    melee_vita_ui_init();
    return (unsigned) g < VUI_GLYPH_COUNT ? s_slot[g] : 0;
}

/* One-byte stand-ins for glyphs inside ASCII strings (control characters 1..VUI_GLYPH_COUNT), understood by the game's ASCII-to-SIS encoder. */
const char* melee_vita_ui_glyph_str(MeleeVitaGlyph g)
{
    static const char s[VUI_GLYPH_COUNT][2] = { {1,0},{2,0},{3,0},{4,0},{5,0},{6,0},{7,0},{8,0},{9,0},{10,0},{11,0},{12,0},{13,0},{14,0},{15,0} };
    return (unsigned) g < VUI_GLYPH_COUNT ? s[g] : "";
}

static const char* action_str(int action, bool play)
{
    MeleeVitaGlyph g;
    if (play ? melee_vita_ui_play_action_glyph(action, &g) : melee_vita_ui_action_glyph(action, &g)) return melee_vita_ui_glyph_str(g);
    if (melee_vita_pad_get_physical_button_for_action != NULL) {
        int phys = (!play && melee_vita_pad_get_active_physical_button_for_action != NULL)
                       ? melee_vita_pad_get_active_physical_button_for_action(action)
                       : melee_vita_pad_get_physical_button_for_action(action);
        if (phys == 12) return "REAR L";
        if (phys == 13) return "REAR R";
    }
    return "?";
}

const char* melee_vita_ui_action_str(int action) { return action_str(action, s_play_text); }
const char* melee_vita_ui_play_action_str(int action) { return action_str(action, true); }

/* ---- control characters in ASCII strings ---------------------------------------------------------------------------------------- */

int melee_vita_ui_glyph_code(int c)
{
    if (c < 1 || c > VUI_GLYPH_COUNT) return 0;
    return melee_vita_ui_glyph_slot((MeleeVitaGlyph) (c - 1));
}

/* Replace control characters whose glyph has no picture by the button's name; returns the string to encode (tmp, or the input if nothing changed). */
const unsigned char* melee_vita_ui_prepare(unsigned char* tmp, int cap, const unsigned char* a)
{
    const unsigned char* p;
    int n = 0, changed = 0;
    for (p = a; *p; p++)
        if (*p >= 1 && *p <= VUI_GLYPH_COUNT && melee_vita_ui_glyph_code(*p) == 0) { changed = 1; break; }
    if (!changed) return a;
    for (p = a; *p && n < cap - 1; p++) {
        if (*p >= 1 && *p <= VUI_GLYPH_COUNT && melee_vita_ui_glyph_code(*p) == 0) {
            const char* name = melee_vita_ui_glyph_name((MeleeVitaGlyph) (*p - 1));
            while (*name && n < cap - 1) tmp[n++] = (unsigned char) *name++;
        } else {
            tmp[n++] = *p;
        }
    }
    tmp[n] = 0;
    return tmp;
}

/* ---- ASCII <-> SIS glyph codes ---------------------------------------------------------------------------------------------- */

static int ascii_sjis(int c)
{
    if (c == ' ') return 0x8140;
    if (c >= '0' && c <= '9') return 0x824F + (c - '0');
    if (c >= 'A' && c <= 'Z') return 0x8260 + (c - 'A');
    if (c >= 'a' && c <= 'z') return 0x8281 + (c - 'a');
    switch (c) {
    case ',': return 0x8143; case '.': return 0x8144; case ':': return 0x8146; case '?': return 0x8148; case '!': return 0x8149;
    case '\'': return 0x8166; case '"': return 0x8168; case '-': return 0x817C; case '/': return 0x815E; case '(': return 0x8169;
    case ')': return 0x816A; case '+': return 0x817B; case '&': return 0x8195; case '%': return 0x8193; case '#': return 0x8194;
    }
    return 0;
}

/* Glyph code (0x20xx) of an ASCII char or Vita glyph control character; 0 when the font has none. */
static int char_code(int c)
{
    int sj, i;
    if (c >= 1 && c <= VUI_GLYPH_COUNT) {
        int slot = melee_vita_ui_glyph_code(c);
        return slot ? 0x2000 + slot : 0;
    }
    sj = ascii_sjis(c);
    if (!sj) return 0;
    for (i = 0; i < (int) HSD_SISLIB_FONT_GLYPHS; i++)
        if (lbl_8040C8C0[i].lead == (sj >> 8) && lbl_8040C8C0[i].trail == (sj & 0xFF))
            return (HSD_SisLib_8040C680[i].hi << 8) | HSD_SisLib_8040C680[i].lo;
    return 0;
}

static int emit_text(unsigned char* out, int cap, const char* text)
{
    int n = 0;
    for (; *text; text++) {
        int code;
        if (*text == '\n') { if (n + 1 > cap) break; out[n++] = 3; continue; }
        code = char_code((unsigned char) *text);
        if (!code || n + 2 > cap) continue;
        out[n++] = (unsigned char) (code >> 8);
        out[n++] = (unsigned char) code;
    }
    return n;
}

/* ---- templates -------------------------------------------------------------------------------------------------------------- */

int melee_vita_ui_format(char* out, int cap, const char* t)
{
    static const struct { const char* tok; int kind; int arg; } k_tok[] = {
        { "A", 0, VUI_ACT_A }, { "B", 0, VUI_ACT_B }, { "X", 0, VUI_ACT_X }, { "Y", 0, VUI_ACT_Y }, { "Z", 0, VUI_ACT_Z },
        { "L", 0, VUI_ACT_L }, { "R", 0, VUI_ACT_R }, { "START", 0, VUI_ACT_START },
        { "CROSS", 1, VUI_GLYPH_CROSS }, { "CIRCLE", 1, VUI_GLYPH_CIRCLE }, { "SQUARE", 1, VUI_GLYPH_SQUARE },
        { "TRIANGLE", 1, VUI_GLYPH_TRIANGLE }, { "SELECT", 1, VUI_GLYPH_SELECT }, { "L1", 1, VUI_GLYPH_L }, { "R1", 1, VUI_GLYPH_R },
        { "LSTICK", 1, VUI_GLYPH_LSTICK }, { "RSTICK", 1, VUI_GLYPH_RSTICK }, { "DPAD", 1, VUI_GLYPH_DPAD },
        { "SAVE", 2, VUI_TERM_SAVE_DATA }, { "Save", 2, VUI_TERM_SAVE_DATA_CAP }, { "VIB", 2, VUI_TERM_VIBRATION }, { "DEV", 2, VUI_TERM_DEVICE },
        { "LS", 2, VUI_TERM_LEFT_STICK }, { "RS", 2, VUI_TERM_RIGHT_STICK }, { "PAD", 2, VUI_TERM_DPAD },
    };
    int n = 0;
    while (*t && n < cap - 1) {
        if (*t == '{') {
            const char* e = strchr(t, '}');
            size_t len = e ? (size_t) (e - t - 1) : 0;
            size_t i;
            const char* rep = NULL;
            for (i = 0; e && i < sizeof k_tok / sizeof k_tok[0]; i++) {
                if (strlen(k_tok[i].tok) == len && strncmp(k_tok[i].tok, t + 1, len) == 0) {
                    rep = k_tok[i].kind == 0 ? melee_vita_ui_action_str(k_tok[i].arg)
                        : k_tok[i].kind == 1 ? melee_vita_ui_glyph_str((MeleeVitaGlyph) k_tok[i].arg)
                                             : melee_vita_ui_term((MeleeVitaTerm) k_tok[i].arg);
                    break;
                }
            }
            if (rep) {
                while (*rep && n < cap - 1) out[n++] = *rep++;
                t = e + 1;
                continue;
            }
        }
        out[n++] = *t++;
    }
    out[n] = 0;
    return n;
}

/* ---- text overrides --------------------------------------------------------------------------------------------------------- */

/* Whole-message replacements (by font symbol and message id), our own wording.  "{...}" templates are expanded when the message is bound,
 * so they follow the live mapping.  '\n' starts a new line.  Message boxes keep the original's leading and trailing control codes. */
typedef struct WholeOverride { const char* symbol; int idx; const char* text; } WholeOverride;
static const WholeOverride k_whole[] = {
#include "mnvitaui_text.inc"
};

/* Phrase substitutions applied inside every bound message (trophy tips, rule help, ...). */
typedef struct Phrase { const char* find; const char* repl; } Phrase;
static const Phrase k_phrases[] = {
    { "Control Stick", "{LS}" }, { "control stick", "{LS}" }, { "C Stick", "{RS}" }, { "C-Stick", "{RS}" },
    { "+Control Pad", "{PAD}" }, { "Control Pad", "{PAD}" },
    { "A or B Button", "{A} or {B}" }, { "A and B Buttons", "{A} and {B}" }, { "L & R Buttons", "{L} & {R}" }, { "L and R Buttons", "{L} and {R}" },
    { "A Button", "{A}" }, { "B Button", "{B}" }, { "X Button", "{X}" }, { "Y Button", "{Y}" }, { "Z Button", "{Z}" },
    { "L Button", "{L}" }, { "R Button", "{R}" }, { "START/PAUSE", "{START}" }, { "START Button", "{START}" }, { "Start Button", "{START}" },
    { "the Memory Card in Slot A", "the {SAVE}" }, { "the Memory Card", "the {SAVE}" }, { "Memory Card in Slot A", "{SAVE}" }, { "Memory Card", "{Save}" },
    { "Rumble", "{VIB}" }, { "rumble", "vibration" },
};
#define NUM_PHRASES ((int) (sizeof k_phrases / sizeof k_phrases[0]))

typedef struct Tok { int code; int start, end; } Tok;

/* Length in bytes of the SIS element at p (0 = end of string). */
static int el_len(const unsigned char* p)
{
    unsigned char op = *p;
    if (op >= 0x20) return 2;
    switch (op) {
    case 0: return 0;
    case 6: case 7: case 8: case 9: case 10: case 14: return 5;
    case 12: return 4;
    case 5: return 3;
    default: return 1;
    }
}

#define MAX_TOKS 700
#define SPACE_CODE 0x20E3

/* Rewrite one string; returns a malloc'd copy when something changed, NULL otherwise.  Unknown (pointer) ops 8/9 end the scan. */
static unsigned char* rewrite(const unsigned char* src)
{
    static Tok toks[MAX_TOKS];
    int nt = 0, len = 0, i, pass;
    unsigned char* buf = NULL;
    const unsigned char* p = src;
    int space_code = char_code(' ');
    if (!space_code) return NULL;
    while (*p && nt < MAX_TOKS - 1) {
        int l = el_len(p), code = -1;
        if (*p >= 0x20) code = (p[0] << 8) | p[1];
        else if (*p == 3) code = space_code;
        else if (*p == 8 || *p == 9) return NULL;
        if (code >= 0) {
            if (code == space_code && nt > 0 && toks[nt - 1].code == space_code) toks[nt - 1].end = (int) (p - src) + l;
            else { toks[nt].code = code; toks[nt].start = (int) (p - src); toks[nt].end = (int) (p - src) + l; nt++; }
        }
        p += l;
    }
    len = (int) (p - src);
    for (pass = 0; pass < 1; pass++) {
        int pos = 0, outn = 0, cap = len * 3 + 256;
        for (i = 0; i < nt;) {
            int k, hit = -1, mlen = 0;
            for (k = 0; k < NUM_PHRASES && hit < 0; k++) {
                const char* f = k_phrases[k].find;
                int j = 0, ti = i, ok = 1;
                for (; f[j]; j++, ti++) {
                    int c = char_code((unsigned char) f[j]);
                    if (ti >= nt || !c || toks[ti].code != c) { ok = 0; break; }
                }
                if (ok) { hit = k; mlen = ti - i; }
            }
            if (hit < 0) { i++; continue; }
            if (!buf) buf = (unsigned char*) malloc((size_t) cap);
            if (!buf) return NULL;
            {
                char fmt[64], rep[64];
                int ss = toks[i].start, se = toks[i + mlen - 1].end, q;
                memcpy(buf + outn, src + pos, (size_t) (ss - pos)); outn += ss - pos;
                {
                    /* "Save data" keeps its capital only at the start of a sentence */
                    const char* repl = k_phrases[hit].repl;
                    if (strcmp(repl, "{Save}") == 0) {
                        int j = i - 1, sentence_start;
                        while (j >= 0 && toks[j].code == space_code) j--;
                        sentence_start = j < 0 || toks[j].code == char_code('.') || toks[j].code == char_code('!') || toks[j].code == char_code('?');
                        if (!sentence_start) repl = "{SAVE}";
                    }
                    melee_vita_ui_format(fmt, sizeof fmt, repl);
                }
                {
                    unsigned char tmp[96];
                    const unsigned char* pr = melee_vita_ui_prepare(tmp, sizeof tmp, (const unsigned char*) fmt);
                    memcpy(rep, pr, strlen((const char*) pr) + 1);
                }
                outn += emit_text(buf + outn, cap - outn - 8, rep);
                /* keep paired control codes that sat inside the replaced span (never the line breaks) */
                for (q = ss; q < se;) {
                    int l = el_len(src + q);
                    if (src[q] < 0x20 && src[q] != 3 && l > 0) { memcpy(buf + outn, src + q, (size_t) l); outn += l; }
                    q += l > 0 ? l : 1;
                }
                pos = se;
            }
            i += mlen;
        }
        if (buf) { memcpy(buf + outn, src + pos, (size_t) (len - pos)); outn += len - pos; buf[outn] = 0; }
    }
    return buf;
}

/* Whole-message form: keep the original's leading control codes (up to the first glyph or line break) and trailing ones, swap the text. */
static unsigned char* replace_whole(const unsigned char* src, const char* tmpl)
{
    const unsigned char* p = src;
    const unsigned char* first = NULL;
    const unsigned char* last_end = NULL;
    unsigned char* buf;
    char fmt[512];
    unsigned char tmp[640];
    const unsigned char* pr;
    int n = 0, cap;
    while (*p) {
        int l = el_len(p);
        if (*p >= 0x20 || *p == 3) { if (!first) first = p; last_end = p + l; }
        if (*p == 8 || *p == 9) break;
        p += l > 0 ? l : 1;
    }
    if (!first) first = last_end = p;
    melee_vita_ui_format(fmt, sizeof fmt, tmpl);
    pr = melee_vita_ui_prepare(tmp, sizeof tmp, (const unsigned char*) fmt);
    cap = (int) strlen((const char*) pr) * 2 + (int) (p - src) + 16;
    buf = (unsigned char*) malloc((size_t) cap);
    if (!buf) return NULL;
    memcpy(buf, src, (size_t) (first - src)); n = (int) (first - src);
    n += emit_text(buf + n, cap - n - 2, (const char*) pr);
    { int tail = (int) (p - last_end); memcpy(buf + n, last_end, (size_t) tail); n += tail; }
    buf[n] = 0;
    return buf;
}

typedef struct CacheEnt { const unsigned char* src; unsigned char* out; unsigned mapkey; } CacheEnt;
#define CACHE_N 1024
static CacheEnt s_cache[CACHE_N];

/* Mapping-dependent text must be rebuilt after a remap. */
static unsigned map_key(void)
{
    unsigned k = 0;
    int a;
    for (a = 0; a < 8; a++) {
        MeleeVitaGlyph g;
        k = k * 31u + (melee_vita_ui_action_glyph(a, &g) ? (unsigned) g + 1u : 0u);
    }
    return k;
}

const unsigned char* melee_vita_ui_text_override(const char* symbol, int idx, const unsigned char* src)
{
    unsigned h, mk;
    CacheEnt* e;
    const WholeOverride* w = NULL;
    unsigned char* out;
    size_t i;
    if (src == NULL || symbol == NULL) return src;
    melee_vita_ui_init();
    if (idx == 154 && strcmp(symbol, "SIS_MenuData") == 0 && getenv("MELEE_VITAIZE_DEMO") != NULL) {
        static unsigned char* demo; /* host test: one help line showing every glyph */
        if (!demo) demo = replace_whole(src, "{A}{B}{X}{Y}{Z}{L}{R}{START} {CROSS}{CIRCLE}{SQUARE}{TRIANGLE}{L1}{R1}{LSTICK}{RSTICK}{DPAD}{SELECT}");
        if (demo) return demo;
    }
    /* trophy texts describe moves: their "A Button" is the attack button of the layout, also in the trophy menus */
    s_play_text = strstr(symbol, "Toy") != NULL;
    mk = map_key() ^ (s_play_text ? 0x9E3779B9u : 0u);
    h = (unsigned) (((uintptr_t) src >> 2) * 2654435761u) % CACHE_N;
    for (i = 0; i < 8; i++) {
        e = &s_cache[(h + i) % CACHE_N];
        if (e->src == src && e->mapkey == mk) { s_play_text = false; return e->out ? e->out : src; }
        if (e->src == NULL || e->mapkey != mk) break;
    }
    e = &s_cache[(h + i) % CACHE_N];
    for (i = 0; i < sizeof k_whole / sizeof k_whole[0]; i++)
        if (k_whole[i].idx == idx && strcmp(k_whole[i].symbol, symbol) == 0) { w = &k_whole[i]; break; }
    out = w ? replace_whole(src, w->text) : rewrite(src);
    s_play_text = false;
    if (e->out) { /* an older mapping's copy is dropped; text bound earlier keeps using it until rebound, so it is leaked on purpose */ }
    e->src = src; e->out = out; e->mapkey = mk;
    return out ? out : src;
}

/* Font atlas slot of an ASCII character (0 if none); lets texture repainting draw text with the game's own glyphs. */
int melee_vita_ui_font_slot(int c)
{
    int code = char_code(c);
    return code >= 0x2000 && code < 0x4000 ? code - 0x2000 : 0;
}
