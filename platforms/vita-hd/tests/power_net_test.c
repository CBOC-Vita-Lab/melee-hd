/* SPDX-License-Identifier: GPL-3.0-or-later */
/* clocks.c's own power callback and game-thread poll: plugging the charger in (or a full battery) does not end a network match; the PS button and
 * sleep still do. */
#include <assert.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#define __asm__            /* the clock measurement's ARM loop: not used here */
#define volatile(...)
#include "../src/clocks.c"

SceUInt64 sceKernelGetProcessTimeWide(void) { static uint64_t t = 5000000; return t += 1000000; }
static int s_left, s_back, s_picture_off;
void NpLanOnSuspend(void) { ++s_left; }
void NpLanOnResume(void) { ++s_back; }
void melee_vita_gxm_power_suspend(void) { ++s_picture_off; }

static void message(unsigned flags)
{
    power_callback(0, 2, (int) flags, NULL);
    melee_vita_power_poll();
}

int main(void)
{
    message(0x00401000u);      /* the charger's pair */
    message(0x00801000u);
    assert(s_left == 0 && s_back == 0 && s_picture_off == 0);
    message(0x00400000u);      /* the PS button on battery */
    assert(s_left == 1 && s_picture_off == 1);
    message(0x00200000u);
    assert(s_left == 1 && s_back == 0);
    message((unsigned) SCE_POWER_CB_SYSTEM_SUSPEND | 0x00001000u);      /* sleep with the charger in */
    assert(s_left == 2);
    message((unsigned) SCE_POWER_CB_SYSTEM_RESUME | 0x00001000u);
    assert(s_back == 1);
    printf("power and network play: a charging-state change ends nothing, the PS button and sleep do: OK\n");
    return 0;
}
