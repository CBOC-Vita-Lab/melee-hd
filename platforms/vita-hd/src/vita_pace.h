/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MELEE_HD_VITA_PACE_H
#define MELEE_HD_VITA_PACE_H
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Policy and numbers: vita_pace_core.h.  Used by os.c (alarms), vi.c and the scene loop's pc_os_wait_alarm hook. */
void melee_pace_init_runtime(void);

/* A frame-clock alarm (a periodic alarm of about 1/60 s: the pad sampler, lbmthp's stream clock) is delivered by refresh count.  os.c registers
 * it when it is set, releases it when it is cancelled, and asks how many times to call its handler at each pass over the alarm list. */
int melee_pace_alarm_is_frame_clock(long long period_ticks);
void melee_pace_clock_register(const void* alarm);
void melee_pace_clock_release(const void* alarm);
int melee_pace_samples_due(const void* alarm);   /* 0 = the display has not moved; 1 on time; 2..3 when ticks were missed (frame_skip) */

/* The display clock: the hardware refresh count while it moves, kept going by wall time while it does not (screen off).  Never blocks. */
unsigned melee_pace_refresh_count(void);
int melee_pace_display_stalled(void);   /* 1 while the hardware count is not moving: a present would only queue behind a panel that is not scanning */

/* The scene loop's idle hook (pc_os_wait_alarm, gmscene.c): wait for the next refresh instead of spinning the game's core. */
void melee_pace_wait_refresh(void);

/* The renderer's present blocks on the vblank (vitaGL swap interval 1): informational, shows up in the log line. */
void melee_pace_set_present_synced(int synced);

/* Keep-awake (vita_keep_awake.h): 1 Hz sceKernelPowerTick for test runs, movies and boot; never on a fatal screen or in Settings. */
void melee_keep_awake_service(uint64_t now_us);
void melee_keep_awake_note_movie(void);   /* a movie picture is being shown */
void melee_keep_awake_note_frame(void);   /* a picture was presented */
void melee_keep_awake_set_fatal(int on);
void melee_keep_awake_set_settings_open(int on);

/* Frame Rate (options.frame_rate; vita_pace_core.h part 3): 60 or 30 now; what Auto decided (60 until it has); the display callback's 30 Hz gate. */
int melee_pace_target_hz(void);
int melee_pace_auto_hz(void);
void melee_pace_display_gate(void);
/* menu30: the game's scene loop begins a scene or ends one (0); pace.c, menu_cadence.h. */
void melee_pace_scene(int kind);   /* 1 a match, 2 the title or the stage select (at 30 from the first picture), 0 any other screen */
int melee_pace_is_30hz(void);
void melee_pace_reset_menu30(void);

unsigned melee_pace_late_total(void);
unsigned melee_pace_dropped_total(void);   /* pictures not drawn because the missed ticks were run instead */
unsigned melee_pace_stalls_total(void);

#ifdef __cplusplus
}
#endif
#endif
