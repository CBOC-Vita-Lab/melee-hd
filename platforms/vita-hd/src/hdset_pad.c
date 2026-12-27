/* SPDX-License-Identifier: GPL-3.0-or-later */
/* HD Settings: the button layout half of the bridge (src/pc/hdset.h), over the controls agent's pad mapping (pad_vita.h).  Vita build only: the
 * host harness has a small stand-in in host_options_glue.c. */
#include <pc/hdset.h>
#include "hdset_pad.h"
#include "pad_vita.h"
#include "pad_mapping.h"

static const char* const k_names[14] = {
    "CROSS", "CIRCLE", "SQUARE", "TRIANGLE", "L", "R", "SELECT", "START", "L2", "R2", "L3", "R3", "REAR LEFT", "REAR RIGHT",
};

int hdset_map_get(int action) { return melee_vita_pad_get_physical_button_for_action(action); }
bool hdset_map_assign(int action, int phys) { return melee_vita_pad_set_mapping(phys, action); }
void hdset_map_unbind(int action)
{
    int p = melee_vita_pad_get_physical_button_for_action(action);
    if (p >= 0) melee_vita_pad_clear_mapping(p);
}
void hdset_map_reset(void) { melee_vita_pad_reset_mapping(); }
const char* hdset_map_phys_name(int phys)
{
    if (melee_vita_is_pstv()) {
        if (phys == MELEE_VITA_BUTTON_L) return "L1";
        if (phys == MELEE_VITA_BUTTON_R) return "R1";
    }
    return phys >= 0 && phys < 14 ? k_names[phys] : "?";
}

bool hdset_pause_select_peek(int port)
{
    uint32_t const mask = melee_vita_pad_button_mask(MELEE_VITA_BUTTON_SELECT);
    return mask != 0u && (melee_vita_pad_peek_raw_buttons_triggered_port(port) & mask) != 0u;
}

bool hdset_pause_select_triggered_port(int port)
{
    uint32_t const mask = melee_vita_pad_button_mask(MELEE_VITA_BUTTON_SELECT);
    return mask != 0u && (melee_vita_pad_raw_buttons_triggered_port(port) & mask) != 0u;
}

bool hdset_pause_select_triggered(void) { return hdset_pause_select_triggered_port(0); }

/* SELECT held now (port <0 or >=4: any port): a SELECT that holds a shield opens HD Settings when it is let go (mnhdset.c). */
bool hdset_pause_select_held(int port)
{
    uint32_t const mask = melee_vita_pad_button_mask(MELEE_VITA_BUTTON_SELECT);
    return mask != 0u && (melee_vita_pad_raw_buttons_held_port(port) & mask) != 0u;
}

/* The paused match on a handheld: physical L + R + START quits, Z-Retry on L or R waits for the release (pad_mapping.h).  Raw buttons of the
 * pausing port; on a PS TV (no built-in buttons) nothing changes. */
static MeleeVitaPauseKeys s_pause_keys;

static void pause_physical(int port, bool* l, bool* r, bool* start)
{
    uint32_t const held = melee_vita_pad_raw_buttons_held_port(port);
    *l = (held & melee_vita_pad_button_mask(MELEE_VITA_BUTTON_L)) != 0u;
    *r = (held & melee_vita_pad_button_mask(MELEE_VITA_BUTTON_R)) != 0u;
    *start = (held & melee_vita_pad_button_mask(MELEE_VITA_BUTTON_START)) != 0u;
}

void hdset_pause_keys_reset(void) { melee_vita_pause_keys_reset(&s_pause_keys); }

bool hdset_pause_quit(int port)
{
    bool l, r, start;
    if (!melee_vita_pad_is_handheld())
        return false;
    pause_physical(port, &l, &r, &start);
    return melee_vita_pause_quit(&s_pause_keys, l, r, start);
}

bool hdset_pause_retry(int port, bool z_pressed)
{
    bool l, r, start;
    int const z = melee_vita_pad_get_physical_button_for_action(MELEE_VITA_ACTION_Z);
    bool const shoulder = melee_vita_pad_is_handheld() && (z == MELEE_VITA_BUTTON_L || z == MELEE_VITA_BUTTON_R);
    pause_physical(port, &l, &r, &start);
    return melee_vita_pause_retry(&s_pause_keys, z_pressed, shoulder, z == MELEE_VITA_BUTTON_L ? l : r,
                                  start || (z == MELEE_VITA_BUTTON_L ? r : l));
}

/* HD Settings open over a paused match: the menu buttons there (Cross confirms, Circle backs out), the layout again when it closes. */
void hdset_pause_menu_overlay(bool on) { melee_vita_pad_menu_overlay(on ? 1 : 0); }
bool hdset_rumble_capable(void) { return melee_vita_pad_rumble_capable() != 0; }

/* The button (or rear half) that went down since the last call: the face/shoulder/system buttons through the pad layer's raw triggers, the rear
 * panel by watching its two halves (handheld Vita P1 only). */
int hdset_map_listen_port(int port)
{
    static uint32_t prev_rear;
    uint32_t const raw = melee_vita_pad_raw_buttons_triggered_port(port);
    bool const allow_rear = !melee_vita_is_pstv() && (port <= 0 || port >= 4);
    uint32_t rear = allow_rear ? melee_vita_pad_rear_touch_mask() : 0u;
    uint32_t const fresh = rear & ~prev_rear;
    if (allow_rear) prev_rear = rear;
    if (raw) {
        int p = melee_vita_pad_physical_button_from_raw(raw);
        if (p >= 0) return p;
    }
    if (allow_rear) {
        if (fresh & 1u) return 12;
        if (fresh & 2u) return 13;
    }
    return -1;
}

int hdset_map_listen(void) { return hdset_map_listen_port(0); }
