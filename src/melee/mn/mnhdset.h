#ifndef MELEE_MN_MNHDSET_H
#define MELEE_MN_MNHDSET_H

#include "forward.h"

#include <stdbool.h>

#include <sysdolphin/baselib/forward.h>

/* PC / Vita only: Options > HD SETTINGS, the Melee HD settings page (display, audio, gameplay, controls).
 *
 * It lives in the Options menu's formerly hidden fourth slot (SEL_SETTINGS_3) and is drawn the way Melee's own menus are: the game's SIS font, the
 * cut-corner panels and gold cursor bars of mnmain.c, the menu sounds, and the main menu backdrop that is already on screen.  Nothing is shipped:
 * the font and every colour come from the player's own disc at run time.  The values live in the platform's option store (src/pc/hdset.h). */

/* Label and description of the Options row (mnmain.c's literal-label hook); NULL for any other row. */
const char* mnHdSet_Label(MenuKind kind, int selection);
const char* mnHdSet_Description(MenuKind kind, int selection);

/* Enter the page from the Options menu (called by its think proc, which then frees itself). */
void mnHdSet_Enter(void);

/* The pause-screen entry (gmvs.c): while an offline match is paused, SELECT opens the page as an overlay.  PauseTick runs once per paused frame and
 * returns true when the overlay used the frame (the pause screen's own unpause check is then skipped); PauseBlocksZ keeps SELECT (mapped to Z by
 * default) from also triggering a retry; PauseEnd is called when the match resumes or ends. */
bool mnHdSet_PauseTick(int port);
bool mnHdSet_PauseBlocksZ(int port);
bool mnHdSet_PauseOpen(void);
bool mnHdSet_PauseQuitChord(int port);              /* handheld: physical L + R + START pressed (quit) */
bool mnHdSet_PauseRetry(int port, bool z_pressed); /* Z-Retry, delayed to the release when Z is on L or R */
void mnHdSet_PauseEnd(void);

/* Draws the frame-time display when the option is on; called by video.c before a picture's display copy. */
void mnHdSet_FrameTimeOverlay(void);

#endif
