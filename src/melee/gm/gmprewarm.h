#ifndef MELEE_GM_GMPREWARM_H
#define MELEE_GM_GMPREWARM_H

#include <Runtime/platform.h>

/* Match-start prewarm (GXV_PREWARM), see gmprewarm.c.  In the order of a match: */
#ifdef TARGET_PC
void gmPrewarm_Effects(bool items);  /* the effect banks and the item archive are in memory, the stage is not yet (gmvs.c) */
void gmPrewarm_MatchText(void);      /* the HUD archive is in memory (gmvs.c) */
void gmPrewarm_MatchStart(void);     /* the first tick has run, its picture is not drawn yet (gmscene.c) */
#if !defined(MELEE_VITA_RELEASE)
void gmPrewarm_SimCheck(u32 tick);   /* test builds: "[SIMCHECK] tick N: hash" at tick 60 and every 600 */
#endif
#endif

#endif
