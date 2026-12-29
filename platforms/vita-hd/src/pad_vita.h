/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MELEE_VITA_PAD_VITA_H
#define MELEE_VITA_PAD_VITA_H

#include "pad_mapping.h"

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct MeleeVitaPadLiveState {
    int8_t raw_x, raw_y;         /* Centred raw left stick (-127..127, right/up positive) */
    int8_t mapped_x, mapped_y;   /* Mapped GameCube main stick (-80..80, or +-127 when stick_map==0) */
    int8_t raw_cx, raw_cy;       /* Centred raw right stick (-127..127, right/up positive) */
    int8_t mapped_cx, mapped_cy; /* Mapped GameCube C-stick (-80..80, or +-127 when stick_map==0) */
    uint8_t raw_lt, raw_rt;      /* Raw DS3/DS4 analog triggers (0..255) */
    uint8_t analog_l, analog_r;  /* Mapped GameCube analog triggers (0..255) */
    uint8_t digital_l, digital_r;/* 1 if GC PAD_TRIGGER_L / PAD_TRIGGER_R digital click is active */
    uint8_t ext_pad;             /* 1 if an external DS3/DS4 controller is connected on this port (or PS TV) */
    uint8_t connected;           /* 1 if this port currently has a connected controller */
    uint32_t rear_mask;          /* Current filtered 4-zone rear touch mask (bits 0..3: TL, TR, BL, BR; P1 only) */
} MeleeVitaPadLiveState;

bool melee_vita_is_pstv(void);
void melee_vita_pad_latch(void);                      /* Frame Rate 30: sample pads + rear touch now; next delivery's first PADRead serves it */
uint32_t melee_vita_pad_peek_raw_buttons_triggered_port(int port);
uint32_t melee_vita_pad_raw_buttons_triggered_port(int port);
uint32_t melee_vita_pad_raw_buttons_held_port(int port);
uint32_t melee_vita_pad_raw_buttons_triggered(void);
uint32_t melee_vita_pad_raw_buttons_held(void);
uint32_t melee_vita_pad_button_mask(int physical_button);
uint32_t melee_vita_pad_menu_shoulder_edges(int port); /* PS TV menus: bit 0 L1, bit 1 R1 went down at the latest poll (port <0/>=4: any) */
bool melee_vita_pad_ext_buttons_seen(void);           /* L2/R2/L3/R3 exist: PS TV, or a handheld whose plugin pad reported them */
bool melee_vita_pad_set_all_mapping(const uint8_t mapping[MELEE_VITA_BUTTON_COUNT]); /* whole layout (preset) for P1, one write */
bool melee_vita_pad_set_all_mapping_port(int port, const uint8_t mapping[MELEE_VITA_BUTTON_COUNT]); /* per-port whole layout (0..3) */
/* NEW_DEFAULT: an older control-settings.bin held the old handheld default and now holds the Brawler default (pad_mapping.h). */
enum { MELEE_VITA_PAD_NOTICE_NONE = 0, MELEE_VITA_PAD_NOTICE_FIRST_LAUNCH = 1, MELEE_VITA_PAD_NOTICE_BOOT_RESET = 2, MELEE_VITA_PAD_NOTICE_NEW_DEFAULT = 3 };
int melee_vita_pad_take_notice(void);
void melee_vita_pad_stop_all_rumble(void);            /* game thread: stop every DS3/DS4 motor now */
void melee_vita_pad_power_suspend(void);              /* power callback safe: stop motors; next PADRead re-arms the pads */
void melee_vita_pad_rearm_sampling(void);             /* dialog/thread safe: next PADRead polls re-arm SceCtrl analog sampling */
bool melee_vita_pad_touch_triggered(int* x, int* y);
int melee_vita_pad_get_mapping(int physical_button);
int melee_vita_pad_get_mapping_port(int port, int physical_button);
int melee_vita_pad_get_physical_button_for_action(int action);
int melee_vita_pad_get_physical_button_for_action_port(int port, int action);
int melee_vita_pad_physical_button_from_raw(uint32_t raw_buttons);
/* Menus versus matches (handheld; PS TV always uses the layout): pad.c */
void melee_vita_pad_scene(int in_match);                 /* gmscene.c via pc_bootui_scene: 1 while a match's scene loop runs */
void melee_vita_pad_menu_overlay(int on);                /* mnhdset.c: HD Settings open over a paused match (menu buttons there) */
int melee_vita_pad_menu_layout_active(void);             /* 1 when the handheld reads the menu buttons (Cross = A, Circle = B) */
int melee_vita_pad_get_active_physical_button_for_action(int action); /* the button giving an action now (menu buttons or layout) */
bool melee_vita_pad_set_mapping(int physical_button, int action);
bool melee_vita_pad_set_mapping_port(int port, int physical_button, int action);
bool melee_vita_pad_bind_mapping(int physical_button, int action);           /* direct bind allowing duplicates & UNBOUND */
bool melee_vita_pad_bind_mapping_port(int port, int physical_button, int action);
void melee_vita_pad_reset_mapping(void);
void melee_vita_pad_reset_mapping_port(int port);
bool melee_vita_pad_clear_mapping(int physical_button); /* unbind any slot whose removal leaves the layout valid */
bool melee_vita_pad_clear_mapping_port(int port, int physical_button);
bool melee_vita_pad_is_handheld(void);                  /* a Vita's own buttons are player 1 (also MiniVitaTV) */
uint32_t melee_vita_pad_rear_touch_mask(void);          /* bits 0..3: TL, TR, BL, BR of the rear panel (for "press to bind") */
int melee_vita_pad_rumble_capable(void);                /* 1 when any paired DS3 / DS4 can rumble (PS TV or handheld + ds34vita) */
bool melee_vita_pad_get_live_state(int port, MeleeVitaPadLiveState* out); /* live telemetry for HD Settings Stick & Trigger Visualizer */
int melee_vita_pad_action_count(void);                  /* runtime MELEE_VITA_ACTION_COUNT for UI alignment */
int melee_vita_pad_phys_count(void);                    /* runtime MELEE_VITA_BUTTON_COUNT for UI alignment */
bool pc_cstick_in_1p(void);                             /* C-stick in 1P modes (fighter.c) */

#ifdef __cplusplus
}
#endif

#endif
