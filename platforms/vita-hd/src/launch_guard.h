/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Melee HD Launch Guard / Safe Start (after Galaxy 3.0.4+ port/launch_guard.h, Strikers np_launch_guard.h, NHL nhl_launch_guard.c).
 *
 * ux0:data/melee-hd/launch_guard.txt counts launches that did not get as far as MELEE_LAUNCH_GUARD_CLEAR_FRAMES presented pictures.  At start
 * the count is read and written back plus one; after that many pictures the file is removed.  A close during play therefore never counts (the
 * file is gone by then); a crash or a hang during start-up does.  Previous count 1..2, or L+R held while the game starts, or MELEE_SAFE_START=1 in
 * config.txt: this start is a Safe Start (the optional risky paths below are turned off once, the player is told on the loading screen);
 * 3 or more: the guard gives up (normal start) so no console is trapped.  MELEE_SAFE_START=0 turns the guard off.
 *
 * Safe Start turns off, unless config.txt already sets the key, an empty `KEY=` counting as unset (renderer defaults in the environment are overridden):
 *   GXV_KUBRIDGE=0 (no ku* calls: older kubridge), GXV_VGL_STREAM_CACHED=0, GXV_FAST_TLS=0, GXV_CORE3=0 (nothing on the fourth core),
 *   MELEE_CORE3_ANIM=2 (fighters simulated on the game thread, with the same results as everyone else: online stays in step), GXV_SPLIT=0, GXV_ATOC=0, GXV_HDTEX=0, MELEE_TITLEART=0, MELEE_ARM_MHZ=444 (no overclock).
 * Also off: the background shader compiler (GXV_ASYNC_SHADERS=0: shaders compile when first drawn) and the optional vitaGL paths (precomputed draws,
 * state cache, lazy clear, write-combining and DMA copies, tiled targets, render-target keep/pool, uniform ring in CDRAM, static arena).
 * The shader pack stays on (without it a console with no libshacccg could not draw at all). */
#ifndef MELEE_HD_LAUNCH_GUARD_H
#define MELEE_HD_LAUNCH_GUARD_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define MELEE_LAUNCH_GUARD_CLEAR_FRAMES 300u
#define MELEE_LAUNCH_GUARD_SAFE_MAX 2
#define MELEE_LAUNCH_GUARD_RUNNING_FRAMES 60u   /* pictures after which leaving through the LiveArea is the player's own choice */

enum { MELEE_LAUNCH_NORMAL = 0, MELEE_LAUNCH_SAFE = 1, MELEE_LAUNCH_GAVE_UP = 2, MELEE_LAUNCH_OFF = 3 };

/* The previous launch's count (0 = it reached the pictures or there was none), read once from the file; never writes. */
int melee_launch_guard_previous(void);
/* Pure decision (host-tested): previous count, L+R held at start, config MELEE_SAFE_START (-1 unset, 0 off, 1 force) -> MELEE_LAUNCH_*. */
int melee_launch_guard_decide(int previous, int lr_held, int cfg_safe);
/* At start, after melee_options_load and before any reader of the switches: decides, arms the file (count + 1), applies Safe Start's
 * switches, logs one boot-level line.  lr_held: 1 when L+R (and neither START nor SELECT) is held.  Returns MELEE_LAUNCH_*. */
int melee_launch_guard_begin(int lr_held);
int melee_launch_guard_mode(void);
const char* melee_launch_guard_detail(void);   /* one line for the Safe Start notice: why, and what was turned off */
/* Every picture actually shown (bootui_vita.c melee_bootui_present_filter): after MELEE_LAUNCH_GUARD_CLEAR_FRAMES the file is removed. */
void melee_launch_guard_frame(void);
/* A deliberate exit (the player chose Exit on an error screen, or closed the game): this start did not fail, so the file is removed now and the next
 * start is a normal one.  Not for a crash or a fatal error (those stay counted).  Safe to call more than once or when the guard is off. */
void melee_launch_guard_disarm(void);
/* The system reports the game suspended (PS button).  It disarms like melee_launch_guard_disarm, but only while the game is running: at least
 * MELEE_LAUNCH_GUARD_RUNNING_FRAMES pictures shown and the last one under 2 s ago.  Some consoles send such a report while the game is still
 * starting (before the loading screen is up), and a player also presses PS to leave a start that hangs: both must stay counted (Galaxy 3.2). */
void melee_launch_guard_suspend(void);
/* Around a set-up error screen (no game file, low space, ...): closing the game from the LiveArea while it waits for the player is not a start that failed.
 * 1 = the file is gone while the screen is up, 0 = the player goes on: armed again with the same count. */
void melee_launch_guard_hold(int on);

#ifdef __cplusplus
}
#endif
#endif
