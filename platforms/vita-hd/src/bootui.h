/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Melee HD boot / loading / error screens: the portable part (pixels only, no Vita or host calls), so the host harness draws the very same
 * pictures the console shows.  Design after the Galaxy and Strikers ports' loading screens (composed in cached memory, a bar that never stands
 * still and never goes back, a slow-start hint, one picture for every screen); the picture is made at run time from the banner of the player's own
 * disc (opening.bnr) and nothing of the game is stored here or in the package.  Vita side: bootui_vita.c.  Docs: docs/BOOTUI.md. */
#ifndef MELEE_HD_BOOTUI_H
#define MELEE_HD_BOOTUI_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define BOOTUI_W 960
#define BOOTUI_H 544

typedef enum BootUiErr {
    BUI_ERR_NONE = 0,
    BUI_ERR_NO_DISC,        /* no disc image / game folder found */
    BUI_ERR_BAD_DISC,       /* a file is there but it is not a Melee disc image */
    BUI_ERR_WRONG_REV,      /* GALE01 but not revision 2 (v1.02) */
    BUI_ERR_SAVE,           /* the save folder cannot be written */
    BUI_ERR_NO_AUDIO,       /* the sound output could not be opened */
    BUI_ERR_NO_COMPILER,    /* libshacccg.suprx missing and no shader pack: graphics cannot be prepared */
    BUI_ERR_OUT_OF_MEMORY,
    BUI_ERR_FATAL,          /* anything else that stops the game (detail line = the game's message) */
    BUI_ERR_SAVE_DAMAGED,   /* the save index is damaged and could not be rebuilt: play without saving, the files are kept */
    BUI_ERR_LOW_SPACE,      /* ux0: is nearly full: saving still works but may fail */
    BUI_ERR_DISC_READ,      /* the game disc image stopped reading during play (SD2Vita / memory card / damaged copy) */
    BUI_ERR_SAFE_START,     /* a notice, not an error: this start is a Safe Start (launch_guard.h) */
    BUI_ERR_STUCK,          /* the start-up has made no progress for minutes: keep waiting or exit */
    BUI_ERR_SAVE_READ,      /* the card does not give a save or settings file: try again or exit, nothing is changed */
    BUI_ERR_SAVE_OLDER,     /* a save or settings file is damaged or missing: told before the copy from the save before it is used */
    BUI_ERR_COUNT
} BootUiErr;

/* The boot stages the progress bar walks through. */
typedef enum BootUiStage {
    BUI_STAGE_START = 0,
    BUI_STAGE_DISC,         /* checking and mounting the disc image */
    BUI_STAGE_GRAPHICS,     /* vitaGL */
    BUI_STAGE_PACK,         /* loading the shader pack */
    BUI_STAGE_SHADERS,      /* compiling shaders the pack does not have (first start only; a stage with no weight unless it happens) */
    BUI_STAGE_GAME,         /* the game's own start-up */
    BUI_STAGE_FILES,        /* disc-cache warm-up: menu and fighter data, with a real file count */
    BUI_STAGE_READY,
    BUI_STAGE_COUNT
} BootUiStage;

/* ---- progress model (pure) ---- */
typedef struct BootUiProgress {
    float base, cap, tau;   /* where the bar is anchored, where this stage ends, how fast it creeps there (s) */
    float edge[BUI_STAGE_COUNT + 1];   /* where each stage starts (edge[COUNT] = 1): weighted by the measured seconds of a typical start (bootui.c k_weight) */
    float c_base;           /* the bar's value when the compile began */
    int compiling;          /* shaders are being compiled: the bar follows the compile count (from c_base to 97 %) until the compile is done */
    double anchor_s;
    float shown;            /* eased value, never decreasing */
    double shown_s;
    int stage;
    int finished;
} BootUiProgress;

void bootui_progress_init(BootUiProgress* p, double now_s);
void bootui_progress_stage(BootUiProgress* p, double now_s, int stage);                 /* a stage begins: anchors the bar at the end of the previous one */
void bootui_progress_fraction(BootUiProgress* p, double now_s, float f);                /* an honest fraction of the current stage (0..1) lifts the target */
void bootui_progress_finish(BootUiProgress* p, double now_s);
void bootui_progress_compiling(BootUiProgress* p, double now_s);
void bootui_progress_compile_done(BootUiProgress* p, double now_s);                     /* no new shader for a while: the steps still to come share the rest of the bar */                        /* the first shader miss: give the compile its share of the bar */
float bootui_progress_value(BootUiProgress* p, double now_s);                          /* 0..1, monotonic */
const char* bootui_stage_label(int stage);                                              /* the step in words: "Checking game disc...", ... */
float bootui_stage_weight(int stage);                                                   /* typical seconds of the stage on a start with a good shader pack (tests, docs) */

/* ---- art ---- */
/* The disc's opening.bnr (GameCube banner, "BNR1"/"BNR2": 96x32 RGB5A3 at +0x20).  Returns 1 when it decoded; a failed or absent banner leaves the
 * plain text title. */
int bootui_set_banner(const uint8_t* file, uint32_t size);
int bootui_has_banner(void);
/* The player's own title-screen backdrop (title.rgba 960x544 RGBA or fallback 480x272 RGBA; dim(row) = brightness 0..256 for screen row 0..543,
 * NULL = full 256 brightness): used instead of the banner picture when present.  The pixels are copied. */
int bootui_set_backdrop(const uint8_t* rgba, int w, int h, unsigned (*dim)(unsigned row));
int bootui_has_backdrop(void);

/* ---- one picture ---- */
typedef struct BootUiModel {
    int mode;                   /* 0 loading screen, 1 error screen */
    double t;                   /* seconds, drives the glint / indeterminate bar */
    float progress;             /* 0..1 (shown as a percentage, 99 at most until it is 1), or < 0: indeterminate (a stall: the length of the wait is not known) */
    const char* label;          /* the current step, in words, above the bar (left) */
    const char* sub;            /* optional second line (dim) under the bar: counts, elapsed time */
    int hint;                   /* show the slow-start hint */
    const char* hint_text;      /* the hint's words (NULL: bootui_slow_hint) */
    int fade;                   /* 0 none .. 255 black (fade in / out of the whole picture) */
    int err;                    /* BootUiErr for mode 1 */
    const char* detail;         /* error detail line (a path, the game's message) */
    int can_continue;           /* error screens: [X] continue is offered besides [O] exit */
} BootUiModel;

/* Draws the whole picture (BOOTUI_W x BOOTUI_H, 0xAABBGGRR) into px (the cached part is built on the first call). */
void bootui_compose(uint32_t* px, const BootUiModel* m);
/* Same, but only the part that moves (bar, labels, hint): `px` must already hold a bootui_compose picture of the same screen.  Returns the y range. */
void bootui_compose_bar(uint32_t* px, const BootUiModel* m, int* y0, int* y1);

/* The screen's text, for tests and the console log. */
const char* bootui_err_title(int err);
const char* bootui_err_body(int err);                  /* '|' separates lines */
const char* bootui_slow_hint(void);

#ifdef __cplusplus
}
#endif
#endif
