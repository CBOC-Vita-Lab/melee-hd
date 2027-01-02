/* SPDX-License-Identifier: GPL-3.0-or-later */
/* What a power callback message means (clocks.c).  The one oddity, as in nhl3on3's vita_powerwatch.cpp: on external power (charger, USB, a PS TV)
 * a change of the charging state is reported with APP_SUSPEND (0x00401000) and APP_RESUMING (0x00801000) although nothing was suspended.  A PS-button
 * press on external power may look the same as the first, so it cannot be told apart: the picture is left on for it (a suspended process shows nothing
 * anyway, and its return is still handled), and the harmless precautions (save written, rumble off) are taken all the same.  tests/power_flags_test.c. */
#ifndef MELEE_HD_VITA_POWER_FLAGS_H
#define MELEE_HD_VITA_POWER_FLAGS_H

#include <psp2/power.h>

/* A suspend report on which only external power says nothing real has to be happening. */
static inline int melee_power_doubtful_suspend(unsigned flags)
{
    const unsigned real = (unsigned) SCE_POWER_CB_SYSTEM_SUSPEND | (unsigned) SCE_POWER_CB_THERMAL_SUSPEND | (unsigned) SCE_POWER_CB_LOW_BATTERY_SUSPEND;
    return (flags & (unsigned) SCE_POWER_CB_APP_SUSPEND) != 0u && (flags & (unsigned) SCE_POWER_CB_POWER_ONLINE) != 0u && (flags & real) == 0u;
}

/* An app-resume report to act on.  APP_RESUMING alone on external power is a charging-state change, unless the picture is off and waiting. */
static inline int melee_power_app_resume(unsigned flags, int picture_suspended)
{
    if ((flags & (unsigned) SCE_POWER_CB_APP_RESUME) != 0u) return 1;
    if ((flags & (unsigned) SCE_POWER_CB_APP_RESUMING) == 0u) return 0;
    return (flags & (unsigned) SCE_POWER_CB_POWER_ONLINE) == 0u || picture_suspended;
}

#endif
