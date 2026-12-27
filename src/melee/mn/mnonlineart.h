/* Online Hub art: images of the player's disc (MnSlChr / MnSlMap / ...), found at run time in the menu models the game itself
 * loads. Nothing from the disc is stored anywhere: the textures are read in place from the loaded archives. */
#ifndef MNONLINEART_H
#define MNONLINEART_H

#include <dolphin/gx.h>

typedef struct OaImg OaImg; /* one texture of a loaded menu model */

void oaInit(void);     /* load the archives (once per hub visit) */
void oaShutdown(void); /* free them */

/* images by meaning (NULL when the disc does not have them) */
const OaImg* oaCharIcon(int ch);    /* service character id (CharacterKind order) */
const OaImg* oaStageIcon(int stage); /* external stage id: the stage select thumbnail */
const OaImg* oaStageName(int stage); /* its name plate (white on transparent) */

const OaImg* oaEagle(void);        /* the Smash Bros. eagle (80x64 intensity) */
int oaCount(void);                 /* debug: every collected image */
const OaImg* oaAt(int i);
void oaInfo(const OaImg* im, int* w, int* h, int* fmt, int* slot, int* dobj);

/* Draws the image into the 640x480 canvas pass (inside the hub's drawPrims, after hsd_80391A04). u0..v1 select a part of it. */
void oaDraw(const OaImg* im, float x, float y, float w, float h, float u0, float v0, float u1, float v1, GXColor c);
void oaDump(const char* file);
#endif
