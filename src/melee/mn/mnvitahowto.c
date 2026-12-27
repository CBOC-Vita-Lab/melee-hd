/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Controls page for the Vita: every button name and picture comes from the live pad mapping (mnvitaui.h). */
#include "mnvitahowto.h"

#ifdef TARGET_PC
#include "mnvitaui.h"
#include "pc/region.h"

#include <stdio.h>
#include <string.h>

#include <dolphin/gx.h>
#include <melee/lb/lbarchive.h>
#include <melee/lb/lblanguage.h>
#include <sysdolphin/baselib/gobj.h>
#include <sysdolphin/baselib/hsd_3915.h>
#include <sysdolphin/baselib/gobjgxlink.h>
#include <sysdolphin/baselib/gobjplink.h>
#include <sysdolphin/baselib/gobjobject.h>
#include <sysdolphin/baselib/sislib.h>

static HSD_Text* s_text;
static HSD_GObj* s_backdrop;
static u32 s_ctx_gen;
static int s_ctx_id = -1;
static int s_frames;

static bool ctx_is_valid(void)
{
    return s_ctx_id >= 0 && s_ctx_gen == HSD_SisLib_GetGen() &&
           HSD_SisLib_804D797C != NULL;
}

static void line(float x, float y, float scale, const GXColor* color, const char* fmt, ...) __attribute__((format(printf, 5, 6)));

#include <stdarg.h>
static void line(float x, float y, float scale, const GXColor* color, const char* fmt, ...)
{
    char buf[120];
    int e;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    e = HSD_SisLib_803A6B98(s_text, x, y, "%s", buf);
    HSD_SisLib_803A7548(s_text, e, scale, scale);
    HSD_SisLib_803A74F0(s_text, e, (GXColor*) color);
}

/* Dark full-screen panel with a gold rule under the title, on the SIS canvas camera (same setup as the online lobby panel). */
static void drawBackdrop(HSD_GObj* gobj, int pass)
{
    static GXColor bg = { 0x08, 0x0C, 0x20, 0xFF };
    static GXColor rule = { 0xFF, 0xE0, 0x60, 0xC0 };
    (void) gobj;
    if (pass != 2) return;
    hsd_80391A04(1.0f, 1.0f, 1);
    DrawRectangle(-240.0f, -480.0f, 1120.0f, 480.0f, &bg);
    DrawRectangle(48.0f, -118.0f, 544.0f, 3.0f, &rule);
}

void mnVitaHowTo_Create(void)
{
    static const GXColor white = { 0xFF, 0xFF, 0xFF, 0xFF };
    static const GXColor gold = { 0xFF, 0xE0, 0x60, 0xFF };
    static const GXColor dim = { 0xC0, 0xC8, 0xD8, 0xFF };
    float y;
    if (!ctx_is_valid()) {
        s_text = NULL;
        s_backdrop = NULL;
        s_ctx_id = -1;
    } else if (s_text != NULL || s_backdrop != NULL) {
        mnVitaHowTo_Destroy();
    }
    if (HSD_SisLib_804D1124[0] == NULL) {
        if (lbLang_IsSavedLanguageUS()) {
            HSD_SisLib_803A62A0(0, "SdMenu.usd", "SIS_MenuData");
        } else {
            HSD_SisLib_803A62A0(0, "SdMenu.dat", "SIS_MenuData");
        }
    }
    if (!ctx_is_valid()) {
        s_ctx_id = HSD_SisLib_803A611C(0, NULL, 9, 0xD, 0, 0xE, 0, 0x13);
        s_ctx_gen = HSD_SisLib_GetGen();
    }
    s_backdrop = GObj_Create(9, 0xD, 0);
    if (s_backdrop != NULL) {
        GObj_SetupGXLink(s_backdrop, (GObj_RenderFunc) drawBackdrop, 0xE, 0);
    }
    s_text = HSD_SisLib_803A6754(0, s_ctx_id);
    if (s_text == NULL) {
        s_frames = 0;
        return;
    }
    s_text->default_kerning = 1;
    s_frames = 0;
    line(48.0f, 44.0f, 1.0f, &white, "HOW TO PLAY");
    line(48.0f, 84.0f, 0.5f, &dim, "%s controls", melee_vita_ui_term(VUI_TERM_DEVICE));
    y = 132.0f;
#define ROW(label, ...)                                                       \
    do {                                                                      \
        char left_[64];                                                       \
        unsigned char prep_[96];                                              \
        const unsigned char* disp_;                                           \
        size_t len_;                                                          \
        float sc_ = 0.9f;                                                     \
        snprintf(left_, sizeof left_, __VA_ARGS__);                           \
        disp_ = melee_vita_ui_prepare(prep_, (int) sizeof prep_,              \
                                      (const unsigned char*) left_);          \
        len_ = strlen((const char*) disp_);                                   \
        if (pc_region_pal || len_ > 6) {                                      \
            sc_ = 0.58f;                                                      \
            if (len_ > 14) sc_ = 0.58f * 14.0f / (float) len_;                \
        }                                                                     \
        line(64.0f, y - (sc_ - 0.6f) * 20.0f, sc_, &gold, "%s", left_);       \
        line(232.0f, y, 0.6f, &white, "%s", label);                           \
        y += 31.0f;                                                           \
    } while (0)
    ROW("Move, run, crouch, jump up", "%s", melee_vita_ui_glyph_str(VUI_GLYPH_LSTICK));
    ROW("Attack. Tilt a stick to smash", "%s", melee_vita_ui_play_action_str(VUI_ACT_A));
    ROW("Special move", "%s", melee_vita_ui_play_action_str(VUI_ACT_B));
    ROW("Jump", "%s %s", melee_vita_ui_play_action_str(VUI_ACT_X), melee_vita_ui_play_action_str(VUI_ACT_Y));
    ROW("Shield. Hold and tilt to dodge", "%s %s", melee_vita_ui_play_action_str(VUI_ACT_L), melee_vita_ui_play_action_str(VUI_ACT_R));
    ROW("Grab", "%s", melee_vita_ui_play_action_str(VUI_ACT_Z));
    ROW("Smash attack", "%s", melee_vita_ui_glyph_str(VUI_GLYPH_RSTICK));
    ROW("Taunt", "%s", melee_vita_ui_glyph_str(VUI_GLYPH_DPAD));
    ROW("Pause", "%s", melee_vita_ui_play_action_str(VUI_ACT_START));
#undef ROW
    line(48.0f, 416.0f, 0.45f, &gold, "Remap controls in OPTIONS > HD SETTINGS or Pause SELECT.");
    line(48.0f, 446.0f, 0.5f, &dim, "Press %s to return", melee_vita_ui_action_str(VUI_ACT_A));
}

int mnVitaHowTo_Frames(void)
{
    return ++s_frames;
}

void mnVitaHowTo_Destroy(void)
{
    if (!ctx_is_valid()) {
        s_text = NULL;
        s_backdrop = NULL;
        s_ctx_id = -1;
        return;
    }
    if (s_text != NULL) { HSD_SisLib_803A5CC4(s_text); s_text = NULL; }
    if (s_backdrop != NULL) { HSD_GObjFree(s_backdrop); s_backdrop = NULL; }
}
#else
void mnVitaHowTo_Create(void) {}
int mnVitaHowTo_Frames(void) { return 0; }
void mnVitaHowTo_Destroy(void) {}
#endif
