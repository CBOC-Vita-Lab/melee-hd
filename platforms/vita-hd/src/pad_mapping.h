/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef MELEE_VITA_PAD_MAPPING_H
#define MELEE_VITA_PAD_MAPPING_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>

typedef enum MeleeVitaPhysicalButton {
    MELEE_VITA_BUTTON_CROSS = 0,
    MELEE_VITA_BUTTON_CIRCLE,
    MELEE_VITA_BUTTON_SQUARE,
    MELEE_VITA_BUTTON_TRIANGLE,
    MELEE_VITA_BUTTON_L,
    MELEE_VITA_BUTTON_R,
    MELEE_VITA_BUTTON_SELECT,
    MELEE_VITA_BUTTON_START,
    MELEE_VITA_BUTTON_L2,
    MELEE_VITA_BUTTON_R2,
    MELEE_VITA_BUTTON_L3,
    MELEE_VITA_BUTTON_R3,
    /* Rear touch panel 4-quadrant zones (indices 0..11 never change; 12/13 keep legacy REAR_LEFT/REAR_RIGHT aliases).
     * Supports Hori L2/R2/L3/R3 grips and finger taps. Off by default; a held grip touches the back panel. */
    MELEE_VITA_BUTTON_REAR_TL = 12,
    MELEE_VITA_BUTTON_REAR_TR = 13,
    MELEE_VITA_BUTTON_REAR_BL = 14,
    MELEE_VITA_BUTTON_REAR_BR = 15,
    /* Remappable D-pad in matches (defaults to Taunt / GC D-pad directions; always GC D-pad in menus). */
    MELEE_VITA_BUTTON_D_UP = 16,
    MELEE_VITA_BUTTON_D_DOWN = 17,
    MELEE_VITA_BUTTON_D_LEFT = 18,
    MELEE_VITA_BUTTON_D_RIGHT = 19,
    MELEE_VITA_BUTTON_COUNT = 20,
} MeleeVitaPhysicalButton;

/* Legacy v3/v4 rear-half aliases (indices 12 and 13). */
#define MELEE_VITA_BUTTON_REAR_LEFT  MELEE_VITA_BUTTON_REAR_TL
#define MELEE_VITA_BUTTON_REAR_RIGHT MELEE_VITA_BUTTON_REAR_TR

typedef enum MeleeVitaPadAction {
    MELEE_VITA_ACTION_A = 0,
    MELEE_VITA_ACTION_B,
    MELEE_VITA_ACTION_X,
    MELEE_VITA_ACTION_Y,
    MELEE_VITA_ACTION_L,
    MELEE_VITA_ACTION_R,
    MELEE_VITA_ACTION_Z,
    MELEE_VITA_ACTION_START,
    /* Optional (may stay unbound): analog light shield.  Reports an analog L of "light shield strength" without the digital L bit. */
    MELEE_VITA_ACTION_LIGHT_SHIELD = 8,
    /* Pure-PADStatus v1.2 actions (100% online-safe): */
    MELEE_VITA_ACTION_SHORT_HOP = 9,         /* Emits X for exactly 1 sim tick on rising edge then releases */
    MELEE_VITA_ACTION_FULL_HOP = 10,         /* Holds Y for 9 sim ticks on rising edge (reliable full-hop for all characters incl. Bowser 8f) */
    MELEE_VITA_ACTION_LIGHT_SHIELD_MOD = 11, /* Held alongside L or R: converts hard shield to Light Shield (analog, no digital click) */
    MELEE_VITA_ACTION_DPAD_UP = 12,          /* GC D-pad Up (Taunt in matches) */
    MELEE_VITA_ACTION_DPAD_DOWN = 13,        /* GC D-pad Down */
    MELEE_VITA_ACTION_DPAD_LEFT = 14,        /* GC D-pad Left */
    MELEE_VITA_ACTION_DPAD_RIGHT = 15,       /* GC D-pad Right */
    MELEE_VITA_ACTION_COUNT = 16,
} MeleeVitaPadAction;

#define MELEE_VITA_ACTION_TAUNT MELEE_VITA_ACTION_DPAD_UP

#define MELEE_VITA_ACTION_UNBOUND UINT8_MAX
#define MELEE_VITA_LEGACY_BUTTON_COUNT 8
#define MELEE_VITA_V2_BUTTON_COUNT 12
#define MELEE_VITA_V3_BUTTON_COUNT 14
#define MELEE_VITA_PAD_PORTS 4
/* Actions before LIGHT_SHIELD are required (at least one of X/Y for jump, and at least one of L/R for shield; A, B, Z, START each >= 1).
 * Duplicate bindings are allowed for any action; all actions >= LIGHT_SHIELD are optional. */
#define MELEE_VITA_ACTION_REQUIRED_COUNT MELEE_VITA_ACTION_LIGHT_SHIELD

static inline void melee_vita_pad_mapping_defaults(
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT])
{
    static const uint8_t defaults[MELEE_VITA_BUTTON_COUNT] = {
        MELEE_VITA_ACTION_A,
        MELEE_VITA_ACTION_B,
        MELEE_VITA_ACTION_X,
        MELEE_VITA_ACTION_Y,
        MELEE_VITA_ACTION_L,
        MELEE_VITA_ACTION_R,
        MELEE_VITA_ACTION_Z,
        MELEE_VITA_ACTION_START,
        MELEE_VITA_ACTION_LIGHT_SHIELD, /* L2: legacy combined default (kept for pad_stick_test & v1/v2 migration) */
        MELEE_VITA_ACTION_UNBOUND,
        MELEE_VITA_ACTION_UNBOUND,
        MELEE_VITA_ACTION_UNBOUND,
        MELEE_VITA_ACTION_UNBOUND,      /* Rear TL */
        MELEE_VITA_ACTION_UNBOUND,      /* Rear TR */
        MELEE_VITA_ACTION_UNBOUND,      /* Rear BL */
        MELEE_VITA_ACTION_UNBOUND,      /* Rear BR */
        MELEE_VITA_ACTION_DPAD_UP,      /* D-Up -> Taunt */
        MELEE_VITA_ACTION_DPAD_DOWN,    /* D-Down */
        MELEE_VITA_ACTION_DPAD_LEFT,    /* D-Left */
        MELEE_VITA_ACTION_DPAD_RIGHT,   /* D-Right */
    };
    int i;
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i)
        mapping[i] = defaults[i];
}

/* Handheld PS Vita defaults ("Brawler", Dec 2026; the style of PlayStation All-Stars on the Vita): Square attacks, Circle specials, Cross and
 * Triangle jump, R shields, L grabs.  The GameCube L shield sits on SELECT (players may now unbind SELECT via the L/R twin rule and free it
 * for HD Settings / Short Hop / Light Shield, while L + R + A + START and physical L + R + START still quit).  In a paused match a SELECT tap
 * still opens HD Settings (mnhdset.c).  L2/R2/L3/R3 exist only on a plugin pad and the rear panel starts unbound. */
static inline void melee_vita_pad_mapping_defaults_handheld(
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT])
{
    static const uint8_t defaults[MELEE_VITA_BUTTON_COUNT] = {
        MELEE_VITA_ACTION_X,          /* Cross    -> X (Jump) */
        MELEE_VITA_ACTION_B,          /* Circle   -> B (Special) */
        MELEE_VITA_ACTION_A,          /* Square   -> A (Attack) */
        MELEE_VITA_ACTION_Y,          /* Triangle -> Y (Jump) */
        MELEE_VITA_ACTION_Z,          /* L        -> Z (Grab) */
        MELEE_VITA_ACTION_R,          /* R        -> R (Shield) */
        MELEE_VITA_ACTION_L,          /* SELECT   -> L (Shield; can be unbound via L/R twin rule) */
        MELEE_VITA_ACTION_START,      /* START    -> START (Pause) */
        MELEE_VITA_ACTION_UNBOUND,    /* L2 */
        MELEE_VITA_ACTION_UNBOUND,    /* R2 */
        MELEE_VITA_ACTION_UNBOUND,    /* L3 */
        MELEE_VITA_ACTION_UNBOUND,    /* R3 */
        MELEE_VITA_ACTION_UNBOUND,    /* Rear TL (opt-in) */
        MELEE_VITA_ACTION_UNBOUND,    /* Rear TR (opt-in) */
        MELEE_VITA_ACTION_UNBOUND,    /* Rear BL (opt-in) */
        MELEE_VITA_ACTION_UNBOUND,    /* Rear BR (opt-in) */
        MELEE_VITA_ACTION_DPAD_UP,    /* D-Up -> Taunt */
        MELEE_VITA_ACTION_DPAD_DOWN,  /* D-Down */
        MELEE_VITA_ACTION_DPAD_LEFT,  /* D-Left */
        MELEE_VITA_ACTION_DPAD_RIGHT, /* D-Right */
    };
    int i;
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i)
        mapping[i] = defaults[i];
}

/* The handheld default until Dec 2026, now the "Classic" preset (GameCube style): Cross attacks, Square/Triangle jump, L/R shield, SELECT grabs. */
static inline void melee_vita_pad_mapping_classic_handheld(
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT])
{
    static const uint8_t classic[MELEE_VITA_BUTTON_COUNT] = {
        MELEE_VITA_ACTION_A,          /* Cross    -> A (Attack) */
        MELEE_VITA_ACTION_B,          /* Circle   -> B (Special) */
        MELEE_VITA_ACTION_X,          /* Square   -> X (Jump) */
        MELEE_VITA_ACTION_Y,          /* Triangle -> Y (Jump) */
        MELEE_VITA_ACTION_L,          /* L        -> L (Shield) */
        MELEE_VITA_ACTION_R,          /* R        -> R (Shield) */
        MELEE_VITA_ACTION_Z,          /* SELECT   -> Z (Grab) */
        MELEE_VITA_ACTION_START,      /* START    -> START (Pause) */
        MELEE_VITA_ACTION_UNBOUND,    /* L2 */
        MELEE_VITA_ACTION_UNBOUND,    /* R2 */
        MELEE_VITA_ACTION_UNBOUND,    /* L3 */
        MELEE_VITA_ACTION_UNBOUND,    /* R3 */
        MELEE_VITA_ACTION_UNBOUND,    /* Rear TL */
        MELEE_VITA_ACTION_UNBOUND,    /* Rear TR */
        MELEE_VITA_ACTION_UNBOUND,    /* Rear BL */
        MELEE_VITA_ACTION_UNBOUND,    /* Rear BR */
        MELEE_VITA_ACTION_DPAD_UP,    /* D-Up -> Taunt */
        MELEE_VITA_ACTION_DPAD_DOWN,  /* D-Down */
        MELEE_VITA_ACTION_DPAD_LEFT,  /* D-Left */
        MELEE_VITA_ACTION_DPAD_RIGHT, /* D-Right */
    };
    int i;
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i)
        mapping[i] = classic[i];
}

/* What a handheld's buttons do outside a match (menus, character and stage select, results, the HD Settings pages, also over a paused
 * match), whatever the player's layout: Cross confirms (A), Circle goes back (B), Square/Triangle are X/Y, L/R the GameCube L/R (page tabs),
 * SELECT is Z, START is START, D-pad is GC D-pad; nothing on L2-R3 or the rear panel. */
static inline void melee_vita_pad_mapping_menu_handheld(
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT])
{
    melee_vita_pad_mapping_classic_handheld(mapping);
}

/* Bit i set: physical button i gives another action in `to` than in `from`, and gives one (pad.c drop_stale_buttons). */
static inline uint32_t melee_vita_pad_mapping_changed(
    const uint8_t from[MELEE_VITA_BUTTON_COUNT], const uint8_t to[MELEE_VITA_BUTTON_COUNT])
{
    uint32_t changed = 0;
    int i;
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i)
        if (to[i] != MELEE_VITA_ACTION_UNBOUND && from[i] != to[i])
            changed |= 1u << i;
    return changed;
}

/* PS TV / Vita TV (DS3/DS4) defaults: L2/R2 are full analog L/R triggers, R1 is Grab (GameCube Z position),
 * L1 is one-tap Light Shield, and SELECT stays dedicated to Pause -> HD Settings (zero Z-Retry conflict). */
static inline void melee_vita_pad_mapping_defaults_pstv(
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT])
{
    static const uint8_t defaults[MELEE_VITA_BUTTON_COUNT] = {
        MELEE_VITA_ACTION_A,            /* Cross    -> A (Attack) */
        MELEE_VITA_ACTION_B,            /* Circle   -> B (Special) */
        MELEE_VITA_ACTION_X,            /* Square   -> X (Jump) */
        MELEE_VITA_ACTION_Y,            /* Triangle -> Y (Jump) */
        MELEE_VITA_ACTION_LIGHT_SHIELD, /* L1       -> Fixed Light Shield (strength 1..10) */
        MELEE_VITA_ACTION_Z,            /* R1       -> Z (Grab) */
        MELEE_VITA_ACTION_UNBOUND,      /* SELECT   -> Pause HD Settings */
        MELEE_VITA_ACTION_START,        /* START    -> START (Pause) */
        MELEE_VITA_ACTION_L,            /* L2       -> Analog L Shield + digital click */
        MELEE_VITA_ACTION_R,            /* R2       -> Analog R Shield + digital click */
        MELEE_VITA_ACTION_UNBOUND,      /* L3 */
        MELEE_VITA_ACTION_UNBOUND,      /* R3 */
        MELEE_VITA_ACTION_UNBOUND,      /* Rear TL */
        MELEE_VITA_ACTION_UNBOUND,      /* Rear TR */
        MELEE_VITA_ACTION_UNBOUND,      /* Rear BL */
        MELEE_VITA_ACTION_UNBOUND,      /* Rear BR */
        MELEE_VITA_ACTION_DPAD_UP,      /* D-Up -> Taunt */
        MELEE_VITA_ACTION_DPAD_DOWN,    /* D-Down */
        MELEE_VITA_ACTION_DPAD_LEFT,    /* D-Left */
        MELEE_VITA_ACTION_DPAD_RIGHT,   /* D-Right */
    };
    int i;
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i)
        mapping[i] = defaults[i];
}

static inline void melee_vita_pad_mapping_defaults_for_device(
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT], bool is_pstv)
{
    if (is_pstv)
        melee_vita_pad_mapping_defaults_pstv(mapping);
    else
        melee_vita_pad_mapping_defaults_handheld(mapping);
}

/* Validates a layout:
 *   - Every bound action must be in [0, MELEE_VITA_ACTION_COUNT) (UNBOUND allowed).
 *   - Duplicate bindings (multiple physical buttons mapped to the same action) ARE allowed!
 *   - Required: A, B, Z, START, at least one of (X, Y), and at least one of (L, R). */
static inline bool melee_vita_pad_mapping_valid(
    const uint8_t mapping[MELEE_VITA_BUTTON_COUNT])
{
    uint32_t seen = 0;
    int i;
    if (mapping == NULL)
        return false;
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i) {
        uint8_t const action = mapping[i];
        if (action == MELEE_VITA_ACTION_UNBOUND)
            continue;
        if (action >= MELEE_VITA_ACTION_COUNT)
            return false;
        seen |= 1u << action;
    }
    /* X/Y jump twin rule: at least one of X or Y satisfies both. */
    if ((seen & ((1u << MELEE_VITA_ACTION_X) | (1u << MELEE_VITA_ACTION_Y))) != 0u)
        seen |= (1u << MELEE_VITA_ACTION_X) | (1u << MELEE_VITA_ACTION_Y);
    /* L/R shield twin rule: at least one of L or R satisfies both (so players can unbind the second shield & free SELECT). */
    if ((seen & ((1u << MELEE_VITA_ACTION_L) | (1u << MELEE_VITA_ACTION_R))) != 0u)
        seen |= (1u << MELEE_VITA_ACTION_L) | (1u << MELEE_VITA_ACTION_R);
    return (seen & ((1u << MELEE_VITA_ACTION_REQUIRED_COUNT) - 1u)) ==
           (1u << MELEE_VITA_ACTION_REQUIRED_COUNT) - 1u;
}

/* True if clearing physical_button leaves the layout valid. */
static inline bool melee_vita_pad_slot_may_clear(
    const uint8_t mapping[MELEE_VITA_BUTTON_COUNT], int physical_button)
{
    uint8_t tmp[MELEE_VITA_BUTTON_COUNT];
    if (mapping == NULL || physical_button < 0 || physical_button >= MELEE_VITA_BUTTON_COUNT)
        return false;
    if (mapping[physical_button] == MELEE_VITA_ACTION_UNBOUND)
        return true;
    memcpy(tmp, mapping, sizeof(tmp));
    tmp[physical_button] = MELEE_VITA_ACTION_UNBOUND;
    return melee_vita_pad_mapping_valid(tmp);
}

/* True if one copy of `action` may be dropped without breaking required-action coverage (optional action, duplicate copy,
 * or one half of the X/Y jump pair or L/R shield pair while its twin is bound). */
static inline bool melee_vita_pad_action_may_go(
    const uint8_t mapping[MELEE_VITA_BUTTON_COUNT], uint8_t action)
{
    uint8_t twin = MELEE_VITA_ACTION_UNBOUND;
    int i, count = 0;
    if (mapping == NULL)
        return false;
    if (action == MELEE_VITA_ACTION_UNBOUND || action >= MELEE_VITA_ACTION_REQUIRED_COUNT)
        return true;
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i)
        if (mapping[i] == action)
            ++count;
    if (count >= 2)
        return true;
    if (action == MELEE_VITA_ACTION_X) twin = MELEE_VITA_ACTION_Y;
    else if (action == MELEE_VITA_ACTION_Y) twin = MELEE_VITA_ACTION_X;
    else if (action == MELEE_VITA_ACTION_L) twin = MELEE_VITA_ACTION_R;
    else if (action == MELEE_VITA_ACTION_R) twin = MELEE_VITA_ACTION_L;
    else return false;
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i)
        if (mapping[i] == twin)
            return true;
    return false;
}

/* Swap-style assign (used by action-centric UI): if `action` is already bound elsewhere, swaps `physical_button` with its
 * first existing slot and clears any additional duplicate slots holding `action` (e.g. moving Z off REAR GRAB clears both
 * REAR_TR and REAR_BR). Intentional duplicates use melee_vita_pad_mapping_bind(). */
static inline bool melee_vita_pad_mapping_assign(
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT], int physical_button, int action)
{
    uint8_t tmp[MELEE_VITA_BUTTON_COUNT];
    int other, k;
    uint8_t previous;
    if (!melee_vita_pad_mapping_valid(mapping) ||
        physical_button < 0 || physical_button >= MELEE_VITA_BUTTON_COUNT ||
        action < 0 || action >= MELEE_VITA_ACTION_COUNT)
    {
        return false;
    }
    memcpy(tmp, mapping, sizeof(tmp));
    previous = tmp[physical_button];
    if (previous == action) {
        for (k = 0; k < MELEE_VITA_BUTTON_COUNT; ++k)
            if (k != physical_button && tmp[k] == action)
                tmp[k] = MELEE_VITA_ACTION_UNBOUND;
        if (melee_vita_pad_mapping_valid(tmp))
            memcpy(mapping, tmp, sizeof(tmp));
        return true;
    }
    for (other = 0; other < MELEE_VITA_BUTTON_COUNT; ++other) {
        if (tmp[other] == action)
            break;
    }
    if (other == MELEE_VITA_BUTTON_COUNT) {
        if (!melee_vita_pad_slot_may_clear(tmp, physical_button))
            return false;
        tmp[physical_button] = (uint8_t) action;
        if (!melee_vita_pad_mapping_valid(tmp))
            return false;
        memcpy(mapping, tmp, sizeof(tmp));
        return true;
    }
    tmp[other] = previous;
    tmp[physical_button] = (uint8_t) action;
    for (k = other + 1; k < MELEE_VITA_BUTTON_COUNT; ++k) {
        if (k != physical_button && tmp[k] == action)
            tmp[k] = MELEE_VITA_ACTION_UNBOUND;
    }
    if (!melee_vita_pad_mapping_valid(tmp))
        return false;
    memcpy(mapping, tmp, sizeof(tmp));
    return true;
}

/* Direct bind (allows duplicate action bindings and MELEE_VITA_ACTION_UNBOUND): sets mapping[physical_button] = action
 * without disturbing other slots, succeeding whenever the resulting layout remains valid. */
static inline bool melee_vita_pad_mapping_bind(
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT], int physical_button, int action)
{
    uint8_t tmp[MELEE_VITA_BUTTON_COUNT];
    if (mapping == NULL || !melee_vita_pad_mapping_valid(mapping) ||
        physical_button < 0 || physical_button >= MELEE_VITA_BUTTON_COUNT)
        return false;
    if (action != MELEE_VITA_ACTION_UNBOUND && (action < 0 || action >= MELEE_VITA_ACTION_COUNT))
        return false;
    memcpy(tmp, mapping, sizeof(tmp));
    tmp[physical_button] = (uint8_t) action;
    if (!melee_vita_pad_mapping_valid(tmp))
        return false;
    mapping[physical_button] = (uint8_t) action;
    return true;
}

/* Unbind a physical button whenever doing so leaves the layout valid (optional actions, second jump X/Y, second shield L/R,
 * or duplicate copies of required actions). */
static inline bool melee_vita_pad_mapping_clear(
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT], int physical_button)
{
    if (!melee_vita_pad_slot_may_clear(mapping, physical_button))
        return false;
    mapping[physical_button] = MELEE_VITA_ACTION_UNBOUND;
    return true;
}

/* Version 3 / 4 stored 14 slots: 0..11 front buttons + 12 Rear Left + 13 Rear Right.
 * Migrates Rear Left -> both Rear TL & Rear BL, and Rear Right -> both Rear TR & Rear BR (preserving full half-panel feel
 * via duplicate bindings), and sets D-pad slots 16..19 to default GC D-pad actions. */
static inline bool melee_vita_pad_mapping_migrate_v4(
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT],
    const uint8_t v4[MELEE_VITA_V3_BUTTON_COUNT])
{
    int i;
    if (mapping == NULL || v4 == NULL)
        return false;
    melee_vita_pad_mapping_defaults(mapping);
    for (i = 0; i < MELEE_VITA_V2_BUTTON_COUNT; ++i)
        mapping[i] = v4[i];
    mapping[MELEE_VITA_BUTTON_REAR_TL] = v4[12];
    mapping[MELEE_VITA_BUTTON_REAR_BL] = v4[12];
    mapping[MELEE_VITA_BUTTON_REAR_TR] = v4[13];
    mapping[MELEE_VITA_BUTTON_REAR_BR] = v4[13];
    return melee_vita_pad_mapping_valid(mapping);
}

/* Version 2 stored the 12 front-panel buttons. */
static inline bool melee_vita_pad_mapping_migrate_v2(
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT],
    const uint8_t v2[MELEE_VITA_V2_BUTTON_COUNT])
{
    int i;
    if (mapping == NULL || v2 == NULL)
        return false;
    melee_vita_pad_mapping_defaults(mapping);
    for (i = 0; i < MELEE_VITA_V2_BUTTON_COUNT; ++i)
        mapping[i] = v2[i];
    return melee_vita_pad_mapping_valid(mapping);
}

static inline bool melee_vita_pad_mapping_migrate_v1(
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT],
    const uint8_t legacy[MELEE_VITA_LEGACY_BUTTON_COUNT])
{
    int i;
    if (mapping == NULL || legacy == NULL)
        return false;
    melee_vita_pad_mapping_defaults(mapping);
    for (i = 0; i < MELEE_VITA_LEGACY_BUTTON_COUNT; ++i)
        mapping[i] = legacy[i];
    return melee_vita_pad_mapping_valid(mapping);
}

/* ---- rear touch panel (4-quadrant zones + configurable debounce) ---------------------------------------------------------------------------
 * The hands holding a Vita rest on the back of it, so a bound rear quadrant only counts a touch that is well inside the panel (not near the
 * side or top and bottom edges, where the gripping fingers are), stays there for `on_reads` (1..3, default 2 = 33.3 ms), and was not already
 * there when the panel started being read.
 * Zone bits: bit 0 = TL, bit 1 = TR, bit 2 = BL, bit 3 = BR. */
#define MELEE_VITA_REAR_ZONE_COUNT 4
#define MELEE_VITA_REAR_EDGE_X_PCT 20
#define MELEE_VITA_REAR_EDGE_Y_PCT 10
#define MELEE_VITA_REAR_ON_READS 2
#define MELEE_VITA_REAR_OFF_READS 2

/* One contact, relative to the panel (w x h): bit 0 TL, bit 1 TR, bit 2 BL, bit 3 BR, 0 in the edge zones. */
static inline uint32_t melee_vita_rear_quadrant(int x, int y, int w, int h)
{
    int const mx = w * MELEE_VITA_REAR_EDGE_X_PCT / 100;
    int const my = h * MELEE_VITA_REAR_EDGE_Y_PCT / 100;
    int col, row;
    if (w <= 0 || h <= 0 || x < mx || x >= w - mx || y < my || y >= h - my)
        return 0u;
    col = x * 2 < w ? 0 : 1;
    row = y * 2 < h ? 0 : 1;
    return 1u << (row * 2 + col);
}

/* Legacy 2-half classifier (bit 0 left half, bit 1 right half, 0 in the edge zones). */
static inline uint32_t melee_vita_rear_half(int x, int y, int w, int h)
{
    int const mx = w * MELEE_VITA_REAR_EDGE_X_PCT / 100, my = h * MELEE_VITA_REAR_EDGE_Y_PCT / 100;
    if (w <= 0 || h <= 0 || x < mx || x >= w - mx || y < my || y >= h - my)
        return 0u;
    return x * 2 < w ? 1u : 2u;
}

typedef struct MeleeVitaRearFilter {
    bool live;        /* false: the next read is the first one */
    uint32_t blocked; /* zones touched since the first read: ignored until lifted */
    uint32_t mask;    /* what is reported (bits 0..3: TL, TR, BL, BR) */
    uint8_t on[MELEE_VITA_REAR_ZONE_COUNT], off[MELEE_VITA_REAR_ZONE_COUNT];
} MeleeVitaRearFilter;

static inline uint32_t melee_vita_rear_filter_ex(MeleeVitaRearFilter* f, uint32_t touched, int on_reads)
{
    int i;
    uint8_t const req_on = (uint8_t) (on_reads < 1 ? MELEE_VITA_REAR_ON_READS : on_reads > 3 ? 3 : on_reads);
    if (!f->live) {
        memset(f, 0, sizeof(*f));
        f->live = true;
        f->blocked = touched;
    }
    f->blocked &= touched;
    touched &= ~f->blocked;
    for (i = 0; i < MELEE_VITA_REAR_ZONE_COUNT; ++i) {
        if ((touched & (1u << i)) != 0u) {
            f->off[i] = 0;
            if (f->on[i] < req_on)
                ++f->on[i];
            if (f->on[i] >= req_on)
                f->mask |= 1u << i;
        } else {
            f->on[i] = 0;
            if (f->off[i] < MELEE_VITA_REAR_OFF_READS)
                ++f->off[i];
            if (f->off[i] >= MELEE_VITA_REAR_OFF_READS)
                f->mask &= ~(1u << i);
        }
    }
    return f->mask;
}

static inline uint32_t melee_vita_rear_filter(MeleeVitaRearFilter* f, uint32_t touched)
{
    return melee_vita_rear_filter_ex(f, touched, MELEE_VITA_REAR_ON_READS);
}

/* ---- the paused match on a handheld -------------------------------------------------------------------------------------------------------
 * Physical L + R held and START pressed quits, whatever the layout (the layout's own L + R + A + START works too, gmvs.c).  Only a START
 * pressed after the pause menu is up counts, and if L and R were both held when it came up (shield and grab) one of them must be let go first. */
typedef struct MeleeVitaPauseKeys {
    bool armed;         /* L and R were not both held at some point of this pause */
    bool prev_start;    /* START held at the previous paused frame */
    bool retry_pending; /* Z (retry) pressed on L or R: retries when let go alone */
} MeleeVitaPauseKeys;

static inline void melee_vita_pause_keys_reset(MeleeVitaPauseKeys* k)
{
    k->armed = false;
    k->prev_start = true;
    k->retry_pending = false;
}

static inline bool melee_vita_pause_quit(MeleeVitaPauseKeys* k, bool l, bool r, bool start)
{
    bool fire;
    if (!(l && r))
        k->armed = true;
    fire = k->armed && l && r && start && !k->prev_start;
    k->prev_start = start;
    return fire;
}

/* Retry in Events / Home-Run / Multi-Man is Z.  With Z on L or R (the quit chord's buttons) a press must not retry before the chord can be
 * completed, so it retries when that button is let go, unless the other shoulder or START was pressed meanwhile.  Z elsewhere: at once. */
static inline bool melee_vita_pause_retry(MeleeVitaPauseKeys* k, bool z_pressed, bool z_on_shoulder, bool z_held, bool other_held)
{
    if (!z_on_shoulder) {
        k->retry_pending = false;
        return z_pressed;
    }
    if (z_pressed)
        k->retry_pending = true;
    if (other_held)
        k->retry_pending = false;
    if (k->retry_pending && !z_held) {
        k->retry_pending = false;
        return true;
    }
    return false;
}

/* ---- control-settings.bin --------------------------------------------------------------------------------------------------------------------
 * magic, version (native u32s), then layouts:
 *   - version 1: 8 buttons (16 B)
 *   - version 2: 12 buttons (20 B)
 *   - version 3 & 4: 14 buttons (22 B, or 24 B with legacy 2-byte struct padding)
 *   - version 5 (v1.2): 4 per-port layouts x 20 buttons (88 B, packed: no padding).
 * Migrating v1..v4 cleanly preserves every player-chosen layout (expanding v4 Rear Left/Right -> TL+BL / TR+BR, adding default D-pad slots,
 * and initializing ports 1..3 to port 0's layout). Only v1..v3 files holding an unchanged old handheld default move to Brawler. */
#define MELEE_VITA_PAD_CONFIG_MAGIC 0x31435056u
#define MELEE_VITA_PAD_CONFIG_VERSION 5u
#define MELEE_VITA_CTRL_VERSION MELEE_VITA_PAD_CONFIG_VERSION
#define MELEE_VITA_PAD_CONFIG_BYTES (8u + MELEE_VITA_PAD_PORTS * MELEE_VITA_BUTTON_COUNT) /* 88 bytes (packed) */
#define MELEE_VITA_V3_CONFIG_BYTES (8u + MELEE_VITA_V3_BUTTON_COUNT)                      /* 22 bytes */
#define MELEE_VITA_V3_CONFIG_BYTES_PADDED (MELEE_VITA_V3_CONFIG_BYTES + 2u)               /* 24 bytes */
#define MELEE_VITA_PAD_CONFIG_BYTES_PADDED MELEE_VITA_PAD_CONFIG_BYTES

/* The layouts a handheld stored before the Brawler default without the player choosing them (v1..v3 only): Classic or Classic + L2 light shield. */
static inline bool melee_vita_pad_mapping_is_old_handheld_default(
    const uint8_t mapping[MELEE_VITA_BUTTON_COUNT])
{
    uint8_t classic[MELEE_VITA_BUTTON_COUNT], combined[MELEE_VITA_BUTTON_COUNT];
    int i;
    bool same_classic = true, same_combined = true;
    melee_vita_pad_mapping_classic_handheld(classic);
    melee_vita_pad_mapping_defaults(combined);
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i) {
        if (mapping[i] != classic[i]) same_classic = false;
        if (mapping[i] != combined[i]) same_combined = false;
    }
    return same_classic || same_combined;
}

enum {
    MELEE_VITA_PAD_CONFIG_BAD = 0,     /* not a usable file: the caller keeps the device defaults */
    MELEE_VITA_PAD_CONFIG_CURRENT,     /* version 5, used as stored */
    MELEE_VITA_PAD_CONFIG_UPGRADED,    /* an older version (v1..v4), the player's layout kept (write it back as version 5) */
    MELEE_VITA_PAD_CONFIG_NEW_DEFAULT, /* a v1..v3 file holding the old handheld default: now the Brawler default (write it back) */
};

/* Parses a whole control-settings.bin into all 4 per-port layouts (len = exact file size). */
static inline int melee_vita_pad_config_parse_all(
    const uint8_t* data, size_t len, bool is_pstv,
    uint8_t mappings[MELEE_VITA_PAD_PORTS][MELEE_VITA_BUTTON_COUNT])
{
    uint32_t magic, version;
    uint8_t m0[MELEE_VITA_BUTTON_COUNT];
    bool ok = false;
    int p;
    if (data == NULL || mappings == NULL || len < 8u)
        return MELEE_VITA_PAD_CONFIG_BAD;
    memcpy(&magic, data, 4);
    memcpy(&version, data + 4, 4);
    if (magic != MELEE_VITA_PAD_CONFIG_MAGIC)
        return MELEE_VITA_PAD_CONFIG_BAD;
    if (version == MELEE_VITA_PAD_CONFIG_VERSION && len == MELEE_VITA_PAD_CONFIG_BYTES) {
        uint8_t tmp[MELEE_VITA_PAD_PORTS][MELEE_VITA_BUTTON_COUNT];
        for (p = 0; p < MELEE_VITA_PAD_PORTS; ++p) {
            memcpy(tmp[p], data + 8u + (size_t) p * MELEE_VITA_BUTTON_COUNT, MELEE_VITA_BUTTON_COUNT);
            if (!melee_vita_pad_mapping_valid(tmp[p]))
                return MELEE_VITA_PAD_CONFIG_BAD;
        }
        memcpy(mappings, tmp, sizeof(tmp));
        return MELEE_VITA_PAD_CONFIG_CURRENT;
    }
    if ((version == 4u || version == 3u) &&
        (len == MELEE_VITA_V3_CONFIG_BYTES || len == MELEE_VITA_V3_CONFIG_BYTES_PADDED))
    {
        ok = melee_vita_pad_mapping_migrate_v4(m0, data + 8);
    } else if (version == 2u && len == 8u + MELEE_VITA_V2_BUTTON_COUNT) {
        ok = melee_vita_pad_mapping_migrate_v2(m0, data + 8);
    } else if (version == 1u && len == 8u + MELEE_VITA_LEGACY_BUTTON_COUNT) {
        ok = melee_vita_pad_mapping_migrate_v1(m0, data + 8);
    }
    if (!ok)
        return MELEE_VITA_PAD_CONFIG_BAD;
    if (version < 4u && !is_pstv && melee_vita_pad_mapping_is_old_handheld_default(m0)) {
        melee_vita_pad_mapping_defaults_handheld(m0);
        for (p = 0; p < MELEE_VITA_PAD_PORTS; ++p)
            memcpy(mappings[p], m0, sizeof(m0));
        return MELEE_VITA_PAD_CONFIG_NEW_DEFAULT;
    }
    for (p = 0; p < MELEE_VITA_PAD_PORTS; ++p)
        memcpy(mappings[p], m0, sizeof(m0));
    return MELEE_VITA_PAD_CONFIG_UPGRADED;
}

/* Single-port convenience wrapper around melee_vita_pad_config_parse_all (returns port 0's layout). */
static inline int melee_vita_pad_config_parse(
    const uint8_t* data, size_t len, bool is_pstv, uint8_t mapping[MELEE_VITA_BUTTON_COUNT])
{
    uint8_t all[MELEE_VITA_PAD_PORTS][MELEE_VITA_BUTTON_COUNT];
    int const r = melee_vita_pad_config_parse_all(data, len, is_pstv, all);
    if (r != MELEE_VITA_PAD_CONFIG_BAD && mapping != NULL)
        memcpy(mapping, all[0], MELEE_VITA_BUTTON_COUNT);
    return r;
}

/* ---- layout presets (HD Settings > Controls > Button Layout) ------------------------------------------------------------------------------ */
enum {
    MELEE_VITA_PRESET_HANDHELD_DEFAULT = 0, /* Brawler: Square = A, Cross = X, L = Z (grab), R = R shield, SELECT = L shield */
    MELEE_VITA_PRESET_HANDHELD_CLASSIC,     /* the old default: Cross = A, Square = X, L/R shield, SELECT = Z */
    MELEE_VITA_PRESET_HANDHELD_COMPETITIVE, /* Classic face buttons; R = Z (grab), L = shield, SELECT = R shield */
    MELEE_VITA_PRESET_HANDHELD_REAR_Z,      /* Classic face buttons and shoulders; rear right half (TR+BR) = Z (grab); SELECT free */
    MELEE_VITA_PRESET_HANDHELD_COUNT,
};
enum {
    MELEE_VITA_PRESET_PSTV_DEFAULT = 0,
    MELEE_VITA_PRESET_PSTV_GAMECUBE, /* Square = B, Circle = X (swapped face buttons); triggers as the default */
    MELEE_VITA_PRESET_PSTV_COUNT,
};

static inline int melee_vita_pad_preset_count(bool is_pstv)
{
    return is_pstv ? MELEE_VITA_PRESET_PSTV_COUNT : MELEE_VITA_PRESET_HANDHELD_COUNT;
}

/* Names and one-line descriptions use only the characters the in-game SIS font draws. */
static inline const char* melee_vita_pad_preset_name(bool is_pstv, int preset)
{
    static const char* const hh[MELEE_VITA_PRESET_HANDHELD_COUNT] = { "DEFAULT", "CLASSIC", "COMPETITIVE", "REAR GRAB" };
    static const char* const tv[MELEE_VITA_PRESET_PSTV_COUNT] = { "DEFAULT", "SWAPPED FACE" };
    if (preset < 0 || preset >= melee_vita_pad_preset_count(is_pstv))
        return "?";
    return is_pstv ? tv[preset] : hh[preset];
}

static inline const char* melee_vita_pad_preset_desc(bool is_pstv, int preset)
{
    static const char* const hh[MELEE_VITA_PRESET_HANDHELD_COUNT] = {
        "Square attacks, Cross/Triangle jump, L grabs, R shields.",
        "Cross attacks, Square/Triangle jump, L/R shield, SELECT grabs.",
        "Cross attacks, Square/Triangle jump, R grabs, L/SELECT shield.",
        "Cross attacks, L/R shield, rear right half grabs.",
    };
    static const char* const tv[MELEE_VITA_PRESET_PSTV_COUNT] = {
        "L2/R2 analog shield, R1 grabs, L1 light shield, SELECT free.",
        "Square is B and Circle is X. Triggers as Default.",
    };
    if (preset < 0 || preset >= melee_vita_pad_preset_count(is_pstv))
        return "";
    return is_pstv ? tv[preset] : hh[preset];
}

static inline bool melee_vita_pad_preset_mapping(
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT], bool is_pstv, int preset)
{
    if (preset < 0 || preset >= melee_vita_pad_preset_count(is_pstv))
        return false;
    melee_vita_pad_mapping_defaults_for_device(mapping, is_pstv);
    /* the handheld presets after Default are built on the Classic layout (Cross attacks) */
    if (!is_pstv && preset != MELEE_VITA_PRESET_HANDHELD_DEFAULT)
        melee_vita_pad_mapping_classic_handheld(mapping);
    if (is_pstv) {
        if (preset == MELEE_VITA_PRESET_PSTV_GAMECUBE) {
            mapping[MELEE_VITA_BUTTON_SQUARE] = MELEE_VITA_ACTION_B;
            mapping[MELEE_VITA_BUTTON_CIRCLE] = MELEE_VITA_ACTION_X;
        }
    } else if (preset == MELEE_VITA_PRESET_HANDHELD_COMPETITIVE) {
        mapping[MELEE_VITA_BUTTON_R] = MELEE_VITA_ACTION_Z;
        mapping[MELEE_VITA_BUTTON_SELECT] = MELEE_VITA_ACTION_R;
    } else if (preset == MELEE_VITA_PRESET_HANDHELD_REAR_Z) {
        mapping[MELEE_VITA_BUTTON_SELECT] = MELEE_VITA_ACTION_UNBOUND;
        mapping[MELEE_VITA_BUTTON_REAR_TR] = MELEE_VITA_ACTION_Z;
        mapping[MELEE_VITA_BUTTON_REAR_BR] = MELEE_VITA_ACTION_Z;
    }
    return melee_vita_pad_mapping_valid(mapping);
}

/* The preset a layout is exactly equal to, or -1 (a custom layout). */
static inline int melee_vita_pad_preset_match(
    const uint8_t mapping[MELEE_VITA_BUTTON_COUNT], bool is_pstv)
{
    uint8_t p[MELEE_VITA_BUTTON_COUNT];
    int k, i;
    for (k = 0; k < melee_vita_pad_preset_count(is_pstv); ++k) {
        if (!melee_vita_pad_preset_mapping(p, is_pstv, k))
            continue;
        for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i)
            if (p[i] != mapping[i])
                break;
        if (i == MELEE_VITA_BUTTON_COUNT)
            return k;
    }
    return -1;
}

/* ---- Handheld Extra Controllers multi-pad routing (ported from MP5 pad_plan_core & Strikers np_vita_multipad) -----------------------------
 * On a handheld Vita (!is_pstv), Bluetooth controllers paired via plugins (ds34vita, etc.) show up on SceCtrl ports 1..4:
 *   - MELEE_VITA_EXTRA_PADS_AUTO (0): watches the first paired BT pad's face/D-pad/Start/Select bits against port 0. While merged (ds34vita
 *     default), it mirrors P1 (L2/R2 analog triggers & rumble for P1 without creating a ghost P2); if 2 distinct presses appear on the BT pad
 *     without showing up on port 0 within 4 frames, Auto promotes it to P2. Additional BT pads always become P2..P4.
 *   - MELEE_VITA_EXTRA_PADS_MIRROR (1): forces first paired BT pad to mirror P1; additional BT pads become P2..P4.
 *   - MELEE_VITA_EXTRA_PADS_OWN (2): every paired BT pad on ports 1..4 is its own player (P2..P4); Vita built-in stays P1.
 * Slot stability (Strikers SelectSlots): still-connected P2..P4 keep their GC port index so disconnecting one pad never hijacks another. */
enum {
    MELEE_VITA_EXTRA_PADS_AUTO = 0,
    MELEE_VITA_EXTRA_PADS_MIRROR = 1,
    MELEE_VITA_EXTRA_PADS_OWN = 2,
};

#define MELEE_VITA_PLAN_DETECT_MASK (0x00000001u | 0x00000008u | 0x000000F0u | 0x0000F000u)
#define MELEE_VITA_PLAN_PENDING_FRAMES 4
#define MELEE_VITA_PLAN_SEPARATE_HITS 2

typedef struct MeleeVitaPadPlanState {
    int watched_port;       /* first paired external port being observed in Auto mode */
    uint32_t prev_buttons;  /* watched port's masked buttons on previous frame */
    uint32_t pending;       /* rising bits seen on watched port not yet echoed on port 0 */
    uint8_t age[32];        /* frames each pending bit stayed held without echo on port 0 */
    int sep_hits;           /* separate press verdicts accumulated */
    uint8_t separate_learned;
    int8_t prev_src[MELEE_VITA_PAD_PORTS]; /* previous frame's GC channel -> SceCtrl port (-1 = none) */
    int last_mode;          /* last MELEE_VITA_EXTRA_PADS_* mode (mode change resets slot order cleanly) */
    uint8_t initialized;
} MeleeVitaPadPlanState;

typedef struct MeleeVitaPadPlanOut {
    int8_t src[MELEE_VITA_PAD_PORTS]; /* GC port 0..3 -> SceCtrl port 0..4, or -1 if disconnected */
    int8_t mirror;                    /* handheld: SceCtrl port 1..4 merged into P1 (analog triggers & rumble), or -1 */
    uint8_t separate_learned;         /* 1 when Auto decided the first BT pad is its own player */
} MeleeVitaPadPlanOut;

static inline void melee_vita_pad_plan_reset(MeleeVitaPadPlanState* st)
{
    int i;
    if (st == NULL) return;
    memset(st, 0, sizeof(*st));
    for (i = 0; i < MELEE_VITA_PAD_PORTS; ++i)
        st->prev_src[i] = -1;
    st->last_mode = -1;
    st->initialized = 1;
}

static inline void melee_vita_pad_plan_reset_watch(MeleeVitaPadPlanState* st)
{
    st->watched_port = 0;
    st->prev_buttons = 0u;
    st->pending = 0u;
    memset(st->age, 0, sizeof(st->age));
    st->sep_hits = 0;
    st->separate_learned = 0;
}

/* Pure handheld extra-pad routing step.
 * `ext_paired[1..4]` = 1 when SceCtrl port p is a real external controller (not UNPAIRED, not PHY, not VIRT).
 * `buttons[0..4]` = raw SceCtrl buttons for port 0..4 on this poll (0 when absent/unpolled). */
static inline void melee_vita_pad_plan_step_handheld(
    MeleeVitaPadPlanState* st,
    int mode,
    const uint8_t ext_paired[5],
    const uint32_t buttons[5],
    MeleeVitaPadPlanOut* out)
{
    int ch, port, first = -1, mirror = -1;
    uint8_t used[5] = { 1, 0, 0, 0, 0 };
    if (!st->initialized || (st->last_mode >= 0 && st->last_mode != mode))
        melee_vita_pad_plan_reset(st);
    st->last_mode = mode;
    for (ch = 0; ch < MELEE_VITA_PAD_PORTS; ++ch)
        out->src[ch] = -1;
    out->mirror = -1;
    out->separate_learned = 0;
    out->src[0] = 0; /* Handheld built-in pad is always Player 1 */

    for (port = 1; port <= 4; ++port) {
        if (ext_paired[port]) {
            first = port;
            break;
        }
    }
    if (first < 0) {
        melee_vita_pad_plan_reset_watch(st);
        for (ch = 0; ch < MELEE_VITA_PAD_PORTS; ++ch)
            st->prev_src[ch] = out->src[ch];
        return;
    }

    if (mode == MELEE_VITA_EXTRA_PADS_MIRROR) {
        mirror = first;
    } else if (mode == MELEE_VITA_EXTRA_PADS_AUTO) {
        uint32_t const pad = buttons[first] & MELEE_VITA_PLAN_DETECT_MASK;
        uint32_t const p0 = buttons[0] & MELEE_VITA_PLAN_DETECT_MASK;
        uint32_t edge;
        int bit;
        if (st->watched_port != first) {
            melee_vita_pad_plan_reset_watch(st);
            st->watched_port = first;
        }
        edge = pad & ~st->prev_buttons;
        st->prev_buttons = pad;
        st->pending |= edge;
        for (bit = 0; bit < 32; ++bit) {
            uint32_t const b = 1u << bit;
            if ((st->pending & b) == 0u)
                continue;
            if ((p0 & b) != 0u) {
                st->pending &= ~b;
                st->age[bit] = 0;
            } else if ((pad & b) == 0u) {
                st->pending &= ~b;
                st->age[bit] = 0;
            } else if (++st->age[bit] >= MELEE_VITA_PLAN_PENDING_FRAMES) {
                st->pending &= ~b;
                st->age[bit] = 0;
                if (++st->sep_hits >= MELEE_VITA_PLAN_SEPARATE_HITS)
                    st->separate_learned = 1;
            }
        }
        if (!st->separate_learned)
            mirror = first;
        out->separate_learned = st->separate_learned;
    } else {
        /* MELEE_VITA_EXTRA_PADS_OWN: no mirror; all paired BT pads become P2..P4 */
        melee_vita_pad_plan_reset_watch(st);
    }

    if (mirror >= 1 && mirror <= 4)
        used[mirror] = 1;

    /* Preserve previous P2..P4 assignments for still-connected non-mirrored ports (slot stability). */
    for (ch = 1; ch < MELEE_VITA_PAD_PORTS; ++ch) {
        int const p = st->prev_src[ch];
        if (p >= 1 && p <= 4 && !used[p] && ext_paired[p]) {
            out->src[ch] = (int8_t) p;
            used[p] = 1;
        }
    }
    /* Fill remaining free P2..P4 channels in port order. */
    for (port = 1; port <= 4; ++port) {
        if (used[port] || !ext_paired[port])
            continue;
        for (ch = 1; ch < MELEE_VITA_PAD_PORTS; ++ch) {
            if (out->src[ch] < 0) {
                out->src[ch] = (int8_t) port;
                used[port] = 1;
                break;
            }
        }
    }
    out->mirror = (int8_t) mirror;
    for (ch = 0; ch < MELEE_VITA_PAD_PORTS; ++ch)
        st->prev_src[ch] = out->src[ch];
}

/* ---- rumble level (PS TV DS3 / DS4) -------------------------------------------------------------------------------------------------------
 * strength 0..10 from the options.  A DualShock 4 takes 0..255 on both motors (linear).  A DualShock 3's small motor is on/off and its large
 * motor does not spin below ~0x40, so a linear level gives nothing at strength 1-2: there strength 1 pulses the small motor (3 frames of 8) and
 * strength 2 holds it on; from 3 up the small motor stays on and the large one follows the level.  `frame` counts frames of this rumble. */
#define MELEE_VITA_RUMBLE_PULSE_PERIOD 8u
#define MELEE_VITA_RUMBLE_PULSE_ON 3u
static inline void melee_vita_pad_rumble_level(
    unsigned strength, bool ds3, unsigned frame, uint8_t* small_motor, uint8_t* large_motor)
{
    unsigned const level = strength > 10u ? 250u : strength * 25u;
    *small_motor = 0;
    *large_motor = 0;
    if (strength == 0u)
        return;
    if (!ds3) {
        *small_motor = (uint8_t) level;
        *large_motor = (uint8_t) level;
        return;
    }
    if (strength == 1u) {
        *small_motor = (frame % MELEE_VITA_RUMBLE_PULSE_PERIOD) < MELEE_VITA_RUMBLE_PULSE_ON ? 1u : 0u;
        return;
    }
    *small_motor = 1u;
    if (strength >= 3u)
        *large_motor = (uint8_t) level;
}

#endif
