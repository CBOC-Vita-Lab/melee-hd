/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Vita UI vocabulary: device terms, button names read from the live pad mapping, and button glyphs.
 * Nothing here ships or stores game data: glyph pictures are original shapes generated at run time. */
#ifndef MN_VITA_UI_H
#define MN_VITA_UI_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Device terms (short, functional wording of our own). */
typedef enum MeleeVitaTerm {
    VUI_TERM_DEVICE,        /* "PS Vita" */
    VUI_TERM_SAVE_DATA,     /* "save data" */
    VUI_TERM_SAVE_DATA_CAP, /* "Save data" */
    VUI_TERM_VIBRATION,     /* "Vibration" (the system's own word) */
    VUI_TERM_CONTROLLER,    /* "controller" */
    VUI_TERM_LEFT_STICK,    /* "Left Stick" */
    VUI_TERM_RIGHT_STICK,   /* "Right Stick" */
    VUI_TERM_DPAD,          /* "D-pad" */
    VUI_TERM_COUNT
} MeleeVitaTerm;

/* Glyphs: the Vita physical buttons plus the sticks and d-pad. */
typedef enum MeleeVitaGlyph {
    VUI_GLYPH_CROSS = 0, /* values 0..11 equal MeleeVitaPhysicalButton */
    VUI_GLYPH_CIRCLE,
    VUI_GLYPH_SQUARE,
    VUI_GLYPH_TRIANGLE,
    VUI_GLYPH_L,
    VUI_GLYPH_R,
    VUI_GLYPH_SELECT,
    VUI_GLYPH_START,
    VUI_GLYPH_L2,
    VUI_GLYPH_R2,
    VUI_GLYPH_L3,
    VUI_GLYPH_R3,
    VUI_GLYPH_LSTICK,
    VUI_GLYPH_RSTICK,
    VUI_GLYPH_DPAD,
    VUI_GLYPH_COUNT
} MeleeVitaGlyph;

const char* melee_vita_ui_term(MeleeVitaTerm term);

/* Name of a Vita button ("X" style ASCII: "Cross", "Circle", "Square", "Triangle", "L", "R", "Select", "Start", ...). */
const char* melee_vita_ui_glyph_name(MeleeVitaGlyph glyph);

/* The Vita glyph that currently triggers a game action (MELEE_VITA_ACTION_* from pad_mapping.h: A, B, X, Y, L, R, Z, START), read live:
 * on a handheld outside a match that is the fixed menu buttons (Cross = A, Circle = B; pad_mapping.h melee_vita_pad_mapping_menu_handheld),
 * in a match the player's layout.  Returns false when the action is unbound.  Prompts for menu input use this. */
bool melee_vita_ui_action_glyph(int action, MeleeVitaGlyph* out);
/* The player's layout, wherever it is shown (how-to-play rows, the pause screen's quit/retry plates, trophy texts): gameplay buttons. */
bool melee_vita_ui_play_action_glyph(int action, MeleeVitaGlyph* out);

/* Same, but for the common call sites that hold a GameCube PAD_BUTTON_* mask bit. */
bool melee_vita_ui_pad_button_glyph(unsigned pad_button_mask, MeleeVitaGlyph* out);

/* Glyphs inside ASCII text.  Every text call that goes through the game's ASCII-to-SIS encoder (HSD_SisLib_803A6B98 "printf" text,
 * HSD_SisLib_803A70A0) understands the control characters returned by these two functions and draws the Vita button there (or, for the
 * buttons without a picture, START and SELECT, their name).  Example:
 *     HSD_SisLib_803A6B98(text, x, y, "%s Confirm   %s Back", melee_vita_ui_action_str(VUI_ACT_A), melee_vita_ui_action_str(VUI_ACT_B));
 * The action form reads the live mapping on every call, so a remap changes every prompt. */
const char* melee_vita_ui_glyph_str(MeleeVitaGlyph glyph);
const char* melee_vita_ui_action_str(int action); /* VUI_ACT_* */
const char* melee_vita_ui_play_action_str(int action); /* VUI_ACT_*, the player's layout (melee_vita_ui_play_action_glyph) */

/* Game actions as the pad layer numbers them (same values as MELEE_VITA_ACTION_* in pad_mapping.h). */
enum { VUI_ACT_A = 0, VUI_ACT_B, VUI_ACT_X, VUI_ACT_Y, VUI_ACT_L, VUI_ACT_R, VUI_ACT_Z, VUI_ACT_START };

/* Raw 32x32 I4 picture (512 bytes, intensity = alpha, like the game's font glyphs) for drawing a glyph as a quad with your own GX state; NULL if unknown. */
const unsigned char* melee_vita_ui_glyph_i4(MeleeVitaGlyph glyph);
int melee_vita_ui_glyph_slot(MeleeVitaGlyph glyph); /* font atlas slot holding it, 0 when the glyph is shown as a word */

/* Template form: "{A}" "{B}" "{X}" "{Y}" "{Z}" "{L}" "{R}" "{START}" are game actions (live mapping); "{CROSS}" "{CIRCLE}" "{SQUARE}" "{TRIANGLE}" "{SELECT}"
 * "{L1}" "{R1}" "{LSTICK}" "{RSTICK}" "{DPAD}" fixed Vita buttons; "{SAVE}" "{Save}" "{VIB}" "{DEV}" terms.  Writes ASCII with glyph control
 * characters into out; returns the length. */
int melee_vita_ui_format(char* out, int cap, const char* tmpl);

/* Encoder hooks (used by hsd_3A64.c and the SIS binder; not for other callers). */
const unsigned char* melee_vita_ui_prepare(unsigned char* tmp, int cap, const unsigned char* ascii);
int melee_vita_ui_glyph_code(int control_char); /* atlas slot for a control character, 0 if none */
/* Called when a SIS string is bound: when (font symbol, message id) has a Vita wording, returns an encoded replacement (static buffer), else NULL. */
const unsigned char* melee_vita_ui_text_override(const char* symbol, int idx, const unsigned char* original);

int melee_vita_ui_font_slot(int ascii_char); /* atlas slot drawing that character, 0 if none */
void melee_vita_ui_init(void);             /* repaints the glyph font slots; idempotent */
bool melee_vita_ui_rumble_available(void); /* a rumble-capable controller (PS TV DS3/DS4) is connected */

#ifdef __cplusplus
}
#endif
#endif
