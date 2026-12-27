/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Per-port pause SELECT & button-mapping listen helpers for HD Settings on PS TV (ports 0..3; <0 or >=4 = any port). */
#ifndef MELEE_VITA_HDSET_PAD_H
#define MELEE_VITA_HDSET_PAD_H

#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

bool hdset_pause_select_peek(int port);
bool hdset_pause_select_triggered_port(int port);
int hdset_map_listen_port(int port);
bool hdset_pause_select_held(int port);      /* SELECT held now (a SELECT bound to a shield opens the page on release) */
void hdset_pause_keys_reset(void);             /* a pause starts */
bool hdset_pause_quit(int port);               /* handheld: physical L + R + START pressed while paused */
bool hdset_pause_retry(int port, bool z_pressed); /* Z-Retry takes effect now (on L/R: when let go) */
void hdset_pause_menu_overlay(bool on);      /* the page is open over a paused match: the handheld reads the menu buttons */

#ifdef __cplusplus
}
#endif

#endif
