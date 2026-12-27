/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Controller of the boot / loading / error screens: who owns the display, the progress, the stall detector, the hand-off back to the game.
 * Portable (the display, clock and buttons come in through BootUiOps) so the host tests drive the very logic the console runs. */
#ifndef MELEE_HD_BOOTUI_CTL_H
#define MELEE_HD_BOOTUI_CTL_H

#include "bootui.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct BootUiOps {
    double (*now_s)(void);                    /* process seconds */
    void (*show)(const uint32_t* px);         /* put a finished 960x544 picture on the display (and wait for it: one picture per vblank) */
    int (*buttons)(void);                     /* buttons that went down since the last call: bit 0 cross, bit 1 circle */
    void (*sleep_ms)(unsigned ms);
    void (*power_tick)(void);                 /* keep-awake tick (called at most once a second, only while a loading picture is up) */
    void (*set_fatal)(int on);                /* an error screen is up: the keep-awake policy must not hold the console awake */
    float (*cache_fraction)(void);            /* disc-cache warm-up: 0..1, or < 0 when idle / unknown */
    void (*log)(const char* line);
    void (*cache_counts)(int* done, int* total);   /* optional: the warm-up's files read / queued so far (for "12 of 24 files") */
    void (*abort_boot)(const char* why);      /* optional: the player chose Exit on the "not getting anywhere" screen (ends the process) */
} BootUiOps;

typedef struct BootUiConfig {
    double hint_after_s;       /* the slow-start hint (default 90, as the Galaxy port) */
    double stall_after_s;      /* a stretch without a game picture that shows the loading screen again (default 1.0) */
    double min_show_s;         /* a stall screen stays at least this long (default 0.6) */
    double cache_wait_s;       /* the longest the end of the boot waits for the disc-cache warm-up (default 10) */
    int shaders_expected;      /* the first start's shader count (bar estimate; the bar never reaches its end on an estimate) */
    int compile_awake;         /* hold the console awake while a loading picture is up */
    int stalls;                /* 0: no loading screen after the boot (MELEE_BOOTUI_STALL=0) */
    double slow_note_s;        /* no progress at all for this long: the screen says so and keeps counting (default 45) */
    double stuck_after_s;      /* no progress at all for this long: the "not getting anywhere" screen (default 240; 0 = never) */
    double stuck_answer_s;     /* that screen's default answer (keep waiting) after this long with nobody there (default 600; an unattended test run: a few seconds) */
} BootUiConfig;

void bootui_ctl_defaults(BootUiConfig* c);
void bootui_ctl_init(const BootUiOps* ops, const BootUiConfig* cfg);   /* the boot screen is up from here (owned) */

/* ---- calls from the game / platform threads ---- */
void bootui_ctl_stage(int stage);                  /* BUI_STAGE_*: never backwards */
void bootui_ctl_fraction(float f);                 /* honest fraction of the current stage */
void bootui_ctl_shader_compiled(unsigned total);   /* a shader was compiled (not in a pack): how many so far */
void bootui_ctl_shaders_expected(int n);           /* how many the bar should expect (a start with no usable pack needs many more than one with a pack) */
void bootui_ctl_no_pack(void);                      /* no usable shader pack: say so from the start (this start compiles shaders)  */
void bootui_ctl_step_text(const char* text);       /* what a loading screen after the boot is waiting for ("Preparing stage..."); NULL clears */
void bootui_ctl_game_ready(void);                  /* the game is running pictures of its own: finish the boot screen (bar to the end, fade, hand over) */
void bootui_ctl_scene(int in_match);               /* 1 while a match's frame loop runs: no stall screens then */
void bootui_ctl_set_gl_presenting(int on);         /* 1 once vitaGL owns the display queue: avoids direct sceDisplaySetFrameBuf mid-session collisions */
void bootui_ctl_note_progress_frame(void);         /* vitaGL render-thread progress screen presented a frame: keeps stall timer quiet */
int bootui_ctl_present_filter(void);               /* called for every game picture: 1 = the loading screen owns the display, drop this picture */
int bootui_ctl_owned(void);                        /* the loading screen is (still) on the display */

/* A modal error screen (any thread; returns when a button was pressed): 1 = continue chosen, 0 = exit. */
#define BOOTUI_CONTINUE_TIMED_OUT 2   /* "continue" that nobody pressed: the timeout gave it */
/* 0 = exit; non-zero = continue (1 = a button, BOOTUI_CONTINUE_TIMED_OUT).  timeout_s > 0: gives up after that long (an unattended run): continue if offered, else exit */
int bootui_ctl_error(int err, const char* detail, int can_continue, double timeout_s);

/* ---- the screen's own thread (or a test) ---- */
void bootui_ctl_tick(void);                        /* one step; call every ~16-33 ms while bootui_ctl_active() */
int bootui_ctl_active(void);
void bootui_ctl_shutdown(void);
unsigned bootui_ctl_frames_shown(void);

#ifdef __cplusplus
}
#endif
#endif
