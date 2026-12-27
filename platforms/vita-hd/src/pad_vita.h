/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MELEE_VITA_PAD_VITA_H
#define MELEE_VITA_PAD_VITA_H

#include "pad_mapping.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

bool melee_vita_is_pstv(void);
void melee_vita_pad_latch(void);                      /* Frame Rate 30: sample the pads now; the next delivery's first PADRead serves it (pad_latch.h) */
uint32_t melee_vita_pad_peek_raw_buttons_triggered_port(int port);
uint32_t melee_vita_pad_raw_buttons_triggered_port(int port);
uint32_t melee_vita_pad_raw_buttons_held_port(int port);
uint32_t melee_vita_pad_raw_buttons_triggered(void);
uint32_t melee_vita_pad_raw_buttons_held(void);
uint32_t melee_vita_pad_button_mask(int physical_button);
uint32_t melee_vita_pad_menu_shoulder_edges(int port); /* PS TV menus: bit 0 L1, bit 1 R1 went down at the latest poll (port <0/>=4: any) */
bool melee_vita_pad_ext_buttons_seen(void);           /* L2/R2/L3/R3 exist: PS TV, or a handheld whose plugin pad reported them */
bool melee_vita_pad_set_all_mapping(const uint8_t mapping[MELEE_VITA_BUTTON_COUNT]); /* whole layout (preset), one write */
/* NEW_DEFAULT: an older control-settings.bin held the old handheld default and now holds the Brawler default (pad_mapping.h). */
enum { MELEE_VITA_PAD_NOTICE_NONE = 0, MELEE_VITA_PAD_NOTICE_FIRST_LAUNCH = 1, MELEE_VITA_PAD_NOTICE_BOOT_RESET = 2, MELEE_VITA_PAD_NOTICE_NEW_DEFAULT = 3 };
int melee_vita_pad_take_notice(void);
void melee_vita_pad_stop_all_rumble(void);            /* game thread: stop every DS3/DS4 motor now */
void melee_vita_pad_power_suspend(void);              /* power callback safe: stop motors; next PADRead re-arms the pads */                 /* the one-time menu message (MELEE_VITA_PAD_NOTICE_*), cleared when taken */
bool melee_vita_pad_touch_triggered(int* x, int* y);
int melee_vita_pad_get_mapping(int physical_button);
int melee_vita_pad_get_physical_button_for_action(int action);
int melee_vita_pad_physical_button_from_raw(uint32_t raw_buttons);
/* Menus versus matches (handheld; PS TV always uses the layout): pad.c */
void melee_vita_pad_scene(int in_match);                 /* gmscene.c via pc_bootui_scene: 1 while a match's scene loop runs */
void melee_vita_pad_menu_overlay(int on);                /* mnhdset.c: HD Settings open over a paused match (menu buttons there) */
int melee_vita_pad_menu_layout_active(void);             /* 1 when the handheld reads the menu buttons (Cross = A, Circle = B) */
int melee_vita_pad_get_active_physical_button_for_action(int action); /* the button giving an action now (menu buttons or layout) */
bool melee_vita_pad_set_mapping(int physical_button, int action);
void melee_vita_pad_reset_mapping(void);
bool melee_vita_pad_clear_mapping(int physical_button); /* unbind a button holding the optional light shield */
bool melee_vita_pad_is_handheld(void);                    /* a Vita's own buttons are player 1 (also MiniVitaTV) */
uint32_t melee_vita_pad_rear_touch_mask(void);           /* bit 0 left half, bit 1 right half of the rear panel (for "press to bind") */
int melee_vita_pad_rumble_capable(void);         /* 1 only with a paired PS TV / Vita TV DS3 / DS4 */
bool pc_cstick_in_1p(void);     /* C-stick in 1P modes (fighter.c) */

#ifdef __cplusplus
}
#endif

#endif
