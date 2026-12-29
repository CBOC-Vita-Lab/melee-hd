/* SPDX-License-Identifier: GPL-3.0-or-later */
/* HD Settings: the button layout half of the bridge (src/pc/hdset.h), over the controls pad mapping (pad_vita.h).  Vita build only: the
 * host harness has a small stand-in in host_options_glue.c. */
#include <pc/hdset.h>
#include "hdset_pad.h"
#include "pad_vita.h"
#include "pad_mapping.h"

static const char* const k_names[MELEE_VITA_BUTTON_COUNT] = {
    "CROSS", "CIRCLE", "SQUARE", "TRIANGLE", "L", "R", "SELECT", "START",
    "L2", "R2", "L3", "R3",
    "REAR TL", "REAR TR", "REAR BL", "REAR BR",
    "D-UP", "D-DOWN", "D-LEFT", "D-RIGHT",
};

static const char* const k_action_names[MELEE_VITA_ACTION_COUNT] = {
    "ATTACK (A)", "SPECIAL (B)", "JUMP (X)", "JUMP (Y)",
    "SHIELD (L)", "SHIELD (R)", "GRAB (Z)", "PAUSE (START)",
    "LIGHT SHIELD", "SHORT HOP", "FULL HOP", "L-SHIELD MOD",
    "TAUNT (UP)", "D-PAD DOWN", "D-PAD LEFT", "D-PAD RIGHT",
};

static int norm_port(int port) { return (port >= 0 && port < MELEE_VITA_PAD_PORTS) ? port : 0; }

int hdset_map_get_port(int port, int action) { return melee_vita_pad_get_physical_button_for_action_port(norm_port(port), action); }
int hdset_map_get(int action) { return hdset_map_get_port(0, action); }

int hdset_map_get_phys_port(int port, int phys) { return melee_vita_pad_get_mapping_port(norm_port(port), phys); }

bool hdset_map_assign_port(int port, int action, int phys) { return melee_vita_pad_set_mapping_port(norm_port(port), phys, action); }
bool hdset_map_assign(int action, int phys) { return hdset_map_assign_port(0, action, phys); }

bool hdset_map_bind_port(int port, int phys, int action) { return melee_vita_pad_bind_mapping_port(norm_port(port), phys, action); }
bool hdset_map_clear_phys_port(int port, int phys) { return melee_vita_pad_clear_mapping_port(norm_port(port), phys); }

void hdset_map_unbind_port(int port, int action)
{
    int const np = norm_port(port);
    int p;
    /* Clear all physical slots carrying `action` while the layout stays valid. */
    for (p = 0; p < MELEE_VITA_BUTTON_COUNT; ++p) {
        if (melee_vita_pad_get_mapping_port(np, p) == action)
            (void) melee_vita_pad_clear_mapping_port(np, p);
    }
}
void hdset_map_unbind(int action) { hdset_map_unbind_port(0, action); }

void hdset_map_reset_port(int port) { melee_vita_pad_reset_mapping_port(norm_port(port)); }
void hdset_map_reset(void) { hdset_map_reset_port(0); }

bool hdset_map_preset_apply_port(int port, int preset)
{
    uint8_t m[MELEE_VITA_BUTTON_COUNT];
    bool const use_tv = melee_vita_is_pstv() || melee_vita_pad_ext_buttons_seen();
    if (!melee_vita_pad_preset_mapping(m, use_tv, preset))
        return false;
    return melee_vita_pad_set_all_mapping_port(norm_port(port), m);
}

int hdset_map_preset_current_port(int port)
{
    uint8_t m[MELEE_VITA_BUTTON_COUNT];
    bool const use_tv = melee_vita_is_pstv() || melee_vita_pad_ext_buttons_seen();
    int const np = norm_port(port);
    int i;
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i) {
        int const a = melee_vita_pad_get_mapping_port(np, i);
        m[i] = a < 0 ? MELEE_VITA_ACTION_UNBOUND : (uint8_t) a;
    }
    return melee_vita_pad_preset_match(m, use_tv);
}

const char* hdset_map_phys_name(int phys)
{
    if (melee_vita_is_pstv()) {
        if (phys == MELEE_VITA_BUTTON_L) return "L1";
        if (phys == MELEE_VITA_BUTTON_R) return "R1";
    }
    return phys >= 0 && phys < MELEE_VITA_BUTTON_COUNT ? k_names[phys] : "?";
}

const char* hdset_map_action_name(int action)
{
    if (action == MELEE_VITA_ACTION_UNBOUND) return "UNBOUND";
    return action >= 0 && action < MELEE_VITA_ACTION_COUNT ? k_action_names[action] : "?";
}

bool hdset_pad_get_live_state(int port, MeleeVitaPadLiveState* out)
{
    return melee_vita_pad_get_live_state(norm_port(port), out);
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

/* The paused match on a handheld: physical L + R + START quits, Z-Retry on L or R waits for the release (pad_mapping.h). */
static MeleeVitaPauseKeys s_pause_keys;

static void pause_physical(int port, bool* l, bool* r, bool* start)
{
    uint32_t const held = melee_vita_pad_raw_buttons_held_port(port);
    *l = (held & melee_vita_pad_button_mask(MELEE_VITA_BUTTON_L)) != 0u;
    *r = (held & melee_vita_pad_button_mask(MELEE_VITA_BUTTON_R)) != 0u;
    *start = (held & melee_vita_pad_button_mask(MELEE_VITA_BUTTON_START)) != 0u;
}

void hdset_pause_keys_reset(void) { melee_vita_pause_keys_reset(&s_pause_keys); }

/* Physical L1+R1+START or L2+R2+START quits from pause on BOTH handheld and PS TV (prevents match-quit softlock
 * when one shield is unbound or PS TV Trigger Mode is Analog Only). */
bool hdset_pause_quit(int port)
{
    uint32_t const held = melee_vita_pad_raw_buttons_held_port(port);
    bool const l1 = (held & melee_vita_pad_button_mask(MELEE_VITA_BUTTON_L)) != 0u;
    bool const r1 = (held & melee_vita_pad_button_mask(MELEE_VITA_BUTTON_R)) != 0u;
    bool const l2 = (held & melee_vita_pad_button_mask(MELEE_VITA_BUTTON_L2)) != 0u;
    bool const r2 = (held & melee_vita_pad_button_mask(MELEE_VITA_BUTTON_R2)) != 0u;
    bool const both_sh = (l1 && r1) || (l2 && r2);
    bool const start = (held & melee_vita_pad_button_mask(MELEE_VITA_BUTTON_START)) != 0u;
    return melee_vita_pause_quit(&s_pause_keys, both_sh, both_sh, start);
}

bool hdset_pause_retry(int port, bool z_pressed)
{
    bool l, r, start;
    int const z = melee_vita_pad_get_physical_button_for_action_port(norm_port(port), MELEE_VITA_ACTION_Z);
    bool const shoulder = melee_vita_pad_is_handheld() && (z == MELEE_VITA_BUTTON_L || z == MELEE_VITA_BUTTON_R);
    pause_physical(port, &l, &r, &start);
    return melee_vita_pause_retry(&s_pause_keys, z_pressed, shoulder, z == MELEE_VITA_BUTTON_L ? l : r,
                                  start || (z == MELEE_VITA_BUTTON_L ? r : l));
}

/* HD Settings open over a paused match: the menu buttons there (Cross confirms, Circle backs out), the layout again when it closes. */
void hdset_pause_menu_overlay(bool on) { melee_vita_pad_menu_overlay(on ? 1 : 0); }
bool hdset_rumble_capable(void) { return melee_vita_pad_rumble_capable() != 0; }

/* The button (face/shoulder/system/D-pad or 4-zone rear quadrant) that went down since the last call. */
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
    if (allow_rear && fresh != 0u) {
        int q;
        for (q = 0; q < MELEE_VITA_REAR_ZONE_COUNT; ++q) {
            if ((fresh & (1u << q)) != 0u)
                return MELEE_VITA_BUTTON_REAR_TL + q;
        }
    }
    return -1;
}

int hdset_map_listen(void) { return hdset_map_listen_port(0); }
