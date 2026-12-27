/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Native Vita controls page, shown in place of the GameCube How to Play movie (whose controller art cannot be adapted). */
#ifndef MN_VITA_HOWTO_H
#define MN_VITA_HOWTO_H
#ifdef __cplusplus
extern "C" {
#endif
void mnVitaHowTo_Create(void); /* builds the page on a 640x480 SIS canvas; the caller owns the scene */
void mnVitaHowTo_Destroy(void);
int mnVitaHowTo_Frames(void);  /* frames the page has been up */
#ifdef __cplusplus
}
#endif
#endif
