/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The power messages: charging-state changes are not suspends, real ones still are (vita_power_flags.h). */
#include "vita_power_flags.h"
#include <assert.h>
#include <stdio.h>

int main(void)
{
    /* the charger's pair (the first also seen at start-up in the console's logs) */
    assert(melee_power_doubtful_suspend(0x00401000u));
    assert(!melee_power_app_resume(0x00801000u, 0));
    assert(!melee_power_app_resume(0x00001000u, 0));
    /* PS button on battery, and sleep with the charger in */
    assert(!melee_power_doubtful_suspend(0x00400000u));
    assert(!melee_power_doubtful_suspend(0x00500000u));
    assert(!melee_power_doubtful_suspend((unsigned) (SCE_POWER_CB_APP_SUSPEND | SCE_POWER_CB_SYSTEM_SUSPEND | SCE_POWER_CB_POWER_ONLINE)));
    assert(!melee_power_doubtful_suspend((unsigned) (SCE_POWER_CB_SYSTEM_SUSPEND | SCE_POWER_CB_POWER_ONLINE)));
    /* the return */
    assert(melee_power_app_resume(0x00200000u, 0));
    assert(melee_power_app_resume(0x00201000u, 0));
    assert(melee_power_app_resume(0x00800000u, 0));
    assert(melee_power_app_resume(0x00801000u, 1));   /* a picture that is off comes back on it */
    printf("power flags: charger messages ignored, real suspends and returns kept: OK\n");
    return 0;
}
