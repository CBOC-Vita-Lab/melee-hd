/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Melee HD title art: the game makes its own bubble, LiveArea and loading/Settings pictures from the player's own title screen.
 * The package ships only original placeholder art; nothing from the game is in it.  See title_art_core.h (pictures) and title_art.cpp (worker).
 *
 * Switch MELEE_TITLEART (config.txt or environment): 0 off (no capture, no pictures), 1 (default) capture once and make the pictures,
 * 2 a new capture at every start.  Files: ux0:data/melee-hd/art/{title.rgba, backdrop.rgba, title.ver}; the pictures go to
 * ur0:appmeta/<TITLE_ID>/ (icon0.png and livearea/contents/{bg0,startup}.png; the shell shows them after the next home-screen refresh). */
#ifndef MELEE_HD_TITLE_ART_H
#define MELEE_HD_TITLE_ART_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* GameSceneKind of the title scene ("PRESS START"): GS_TITLE in src/melee/gm/forward.h. */
#define MELEE_TITLE_ART_SCENE_TITLE 0

/* Called by the game thread whenever a scene is entered (platforms/vita-hd/src/file_cache_hooks.c, on pc_file_cache_mark("scene", kind)).
 * The first call starts the worker (a low-priority thread); entering the title scene arms the capture, leaving it disarms.  Cheap, never blocks. */
void melee_title_art_scene(int scene_kind);

/* Start the worker without waiting for a scene (idempotent). */
void melee_title_art_start(void);

/* Another part of the game (a boot or error overlay that covers the display) says the display is not the game's picture: no capture while it is up. */
void melee_title_art_set_blocked(int blocked);

/* The player's own backdrop for the loading and Settings screens: kBackdrop 480x272 opaque RGBA bytes (R, G, B, 255), made from the title
 * capture.  Returns NULL until a capture exists (the first start): the caller keeps its first-boot picture (the disc banner, or plain
 * colour).  The buffer is owned by this module and stays valid until the next capture replaces it (a few seconds after the first title
 * screen); copy it if you need it longer.  Thread-safe.  Draw it dimmed: melee_title_art_backdrop_dim(row) gives the brightness (0..256)
 * for screen row 0..543 that keeps light text readable (the Settings backdrop's values). */
const uint8_t* melee_title_art_backdrop(int* width, int* height);
unsigned melee_title_art_backdrop_dim(unsigned screen_row);

/* 1 once the capture has been made (this or an earlier start). */
int melee_title_art_ready(void);

#ifdef __cplusplus
}
#endif
#endif
