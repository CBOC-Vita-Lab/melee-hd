/* SPDX-License-Identifier: GPL-3.0-or-later */
#pragma once
/* Boot clocks (500 MHz ARM with a 444 fallback, GPU 222, bus 222, crossbar 166), suspend/resume watcher, and silent standby detector; see clocks.c. */
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif
void melee_clocks_start(void);   /* once, right after melee_options_load() and before melee_cores_init() */
/* Monotonic epochs bumped lock-free on Vita wake from sleep (resume_epoch) and on PS-button/system return (app_resume_epoch). */
uint32_t melee_vita_resume_epoch(void);
uint32_t melee_vita_app_resume_epoch(void);
/* Game-thread poll: dispatches owner-thread suspend/resume notifications (NpLanOnSuspend/NpLanOnResume/np_vita_radio_suspend). */
void melee_vita_power_poll(void);
#ifdef __cplusplus
}
#endif
