/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Vita stand-ins for PC-port-only features pulled in from upstream (PC
 * preferences, OGG music streaming, the host file cache and widescreen HUD).
 * The Vita build defines TARGET_PC for the shared code, so these hooks are
 * compiled in; each one reports "feature off" so the vanilla path runs. */
#include "vita_options.h"

#include <stdbool.h>
#include <stddef.h>

bool pc_is_free_camera_enabled(void) { return false; }
bool pc_is_unlock_all_enabled(void) { return melee_options_unlock_all_enabled() != 0; }
bool pc_is_frozen_stadium_enabled(void) { return melee_options_frozen_stadium_enabled() != 0; }
/* HUD mode 1 = widened HUD (Options: widescreen 2) */
int pc_get_hud_mode(void) { return melee_options_get()->widescreen == 2 ? 1 : 0; }
extern bool pc_net_deterministic(void) __attribute__((weak));

float pc_get_camera_zoom(void)
{
    int z;
    if (melee_options_net_locked() != 0 ||
        (pc_net_deterministic != NULL && pc_net_deterministic())) {
        return 1.0f;
    }
    z = (int) melee_options_get()->camera_zoom;
    if (z == 0) z = 100;
    if (z < 85) z = 85;
    if (z > 135) z = 135;
    return (float) z / 100.0f;
}

bool pc_music_stream_open(const char* track_stem)
{
    (void) track_stem;
    return false;
}
void pc_music_stream_stop(void) {}
void pc_music_stream_set_volume(float vol) { (void) vol; }
bool pc_music_stream_is_playing(void) { return false; }

