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
    /* Rear touch panel halves (appended: the first 12 indices never change).  Off by default; a held grip touches the back panel. */
    MELEE_VITA_BUTTON_REAR_LEFT,
    MELEE_VITA_BUTTON_REAR_RIGHT,
    MELEE_VITA_BUTTON_COUNT,
} MeleeVitaPhysicalButton;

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
    MELEE_VITA_ACTION_LIGHT_SHIELD,
    MELEE_VITA_ACTION_COUNT,
} MeleeVitaPadAction;

#define MELEE_VITA_ACTION_UNBOUND UINT8_MAX
#define MELEE_VITA_LEGACY_BUTTON_COUNT 8
#define MELEE_VITA_V2_BUTTON_COUNT 12
/* Actions that every valid mapping binds exactly once; the ones after them are optional. One of the two jumps (X, Y) may be left out too, so that a
 * handheld, whose eight buttons are all taken, has room for the light shield without the rear touch panel. */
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
        MELEE_VITA_ACTION_UNBOUND,
        MELEE_VITA_ACTION_UNBOUND,
    };
    int i;
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i)
        mapping[i] = defaults[i];
}

/* Handheld PS Vita defaults ("Brawler", Dec 2026; the style of PlayStation All-Stars on the Vita): Square attacks, Circle specials, Cross and
 * Triangle jump, R shields, L grabs.  The GameCube L shield sits on SELECT (a Melee player needs one digital shield, R; L is still there for
 * the quit combo L + R + A + START and for anyone who wants it).  In a paused match a SELECT tap still opens HD Settings (mnhdset.c).
 * L2/R2/L3/R3 exist only on a plugin pad and the rear panel is brushed by a normal grip, so all of them start unbound.  The menus do not use
 * this layout: see melee_vita_pad_mapping_menu_handheld. */
static inline void melee_vita_pad_mapping_defaults_handheld(
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT])
{
    static const uint8_t defaults[MELEE_VITA_BUTTON_COUNT] = {
        MELEE_VITA_ACTION_X,       /* Cross    -> X (Jump) */
        MELEE_VITA_ACTION_B,       /* Circle   -> B (Special) */
        MELEE_VITA_ACTION_A,       /* Square   -> A (Attack) */
        MELEE_VITA_ACTION_Y,       /* Triangle -> Y (Jump) */
        MELEE_VITA_ACTION_Z,       /* L        -> Z (Grab) */
        MELEE_VITA_ACTION_R,       /* R        -> R (Shield) */
        MELEE_VITA_ACTION_L,       /* SELECT   -> L (Shield; HD Settings from pause on a tap) */
        MELEE_VITA_ACTION_START,   /* START    -> START (Pause) */
        MELEE_VITA_ACTION_UNBOUND, /* L2 */
        MELEE_VITA_ACTION_UNBOUND, /* R2 */
        MELEE_VITA_ACTION_UNBOUND, /* L3 */
        MELEE_VITA_ACTION_UNBOUND, /* R3 */
        MELEE_VITA_ACTION_UNBOUND, /* Rear Left (opt-in) */
        MELEE_VITA_ACTION_UNBOUND, /* Rear Right (opt-in) */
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
        MELEE_VITA_ACTION_A,       /* Cross  -> A (Attack) */
        MELEE_VITA_ACTION_B,       /* Circle -> B (Special) */
        MELEE_VITA_ACTION_X,       /* Square -> X (Jump) */
        MELEE_VITA_ACTION_Y,       /* Triangle -> Y (Jump) */
        MELEE_VITA_ACTION_L,       /* L      -> L (Shield) */
        MELEE_VITA_ACTION_R,       /* R      -> R (Shield) */
        MELEE_VITA_ACTION_Z,       /* SELECT -> Z (Grab) */
        MELEE_VITA_ACTION_START,   /* START  -> START (Pause) */
        MELEE_VITA_ACTION_UNBOUND, /* L2 */
        MELEE_VITA_ACTION_UNBOUND, /* R2 */
        MELEE_VITA_ACTION_UNBOUND, /* L3 */
        MELEE_VITA_ACTION_UNBOUND, /* R3 */
        MELEE_VITA_ACTION_UNBOUND, /* Rear Left */
        MELEE_VITA_ACTION_UNBOUND, /* Rear Right */
    };
    int i;
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i)
        mapping[i] = classic[i];
}

/* What a handheld's buttons do outside a match (menus, character and stage select, results, the HD Settings pages, also over a paused
 * match), whatever the player's layout: Cross confirms (A), Circle goes back (B), Square/Triangle are X/Y, L/R the GameCube L/R (page tabs),
 * SELECT is Z, START is START; nothing on L2-R3 or the rear panel.  A match uses the player's layout (pad.c fill_status).  PS TV menus keep
 * the layout (its defaults already confirm with Cross). */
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
        MELEE_VITA_ACTION_UNBOUND,      /* Rear Left */
        MELEE_VITA_ACTION_UNBOUND,      /* Rear Right */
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

static inline bool melee_vita_pad_mapping_valid(
    const uint8_t mapping[MELEE_VITA_BUTTON_COUNT])
{
    uint32_t seen = 0;
    int i;
    if (mapping == NULL)
        return false;
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i) {
        uint8_t const action = mapping[i];
        uint32_t bit;
        if (action == MELEE_VITA_ACTION_UNBOUND)
            continue;
        if (action >= MELEE_VITA_ACTION_COUNT)
            return false;
        bit = 1u << action;
        if ((seen & bit) != 0u)
            return false;
        seen |= bit;
    }
    if ((seen & ((1u << MELEE_VITA_ACTION_X) | (1u << MELEE_VITA_ACTION_Y))) != 0u)
        seen |= (1u << MELEE_VITA_ACTION_X) | (1u << MELEE_VITA_ACTION_Y);
    return (seen & ((1u << MELEE_VITA_ACTION_REQUIRED_COUNT) - 1u)) ==
           (1u << MELEE_VITA_ACTION_REQUIRED_COUNT) - 1u;
}

/* What a button holds may make room for an action that is on no button: nothing, the light shield, or a jump while the other one is bound. */
static inline bool melee_vita_pad_action_may_go(
    const uint8_t mapping[MELEE_VITA_BUTTON_COUNT], uint8_t action)
{
    uint8_t twin;
    int i;
    if (action == MELEE_VITA_ACTION_UNBOUND || action >= MELEE_VITA_ACTION_REQUIRED_COUNT)
        return true;
    if (action != MELEE_VITA_ACTION_X && action != MELEE_VITA_ACTION_Y)
        return false;
    twin = action == MELEE_VITA_ACTION_X ? MELEE_VITA_ACTION_Y : MELEE_VITA_ACTION_X;
    for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i)
        if (mapping[i] == twin)
            return true;
    return false;
}

static inline bool melee_vita_pad_mapping_assign(
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT], int physical_button, int action)
{
    int other;
    uint8_t previous;
    if (!melee_vita_pad_mapping_valid(mapping) ||
        physical_button < 0 || physical_button >= MELEE_VITA_BUTTON_COUNT ||
        action < 0 || action >= MELEE_VITA_ACTION_COUNT)
    {
        return false;
    }
    previous = mapping[physical_button];
    if (previous == action)
        return true;
    for (other = 0; other < MELEE_VITA_BUTTON_COUNT; ++other) {
        if (mapping[other] == action)
            break;
    }
    if (other == MELEE_VITA_BUTTON_COUNT) {
        /* An action on no button (light shield, a jump that was given up) takes a free button or the second jump's; what is needed never goes. */
        if (!melee_vita_pad_action_may_go(mapping, previous))
            return false;
        mapping[physical_button] = (uint8_t) action;
        return melee_vita_pad_mapping_valid(mapping);
    }
    mapping[other] = previous;
    mapping[physical_button] = (uint8_t) action;
    return melee_vita_pad_mapping_valid(mapping);
}

/* Unbind a button that holds an optional action (the light shield).  Required actions can only be swapped. */
static inline bool melee_vita_pad_mapping_clear(
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT], int physical_button)
{
    if (physical_button < 0 || physical_button >= MELEE_VITA_BUTTON_COUNT ||
        mapping[physical_button] < MELEE_VITA_ACTION_REQUIRED_COUNT)
        return false;
    mapping[physical_button] = MELEE_VITA_ACTION_UNBOUND;
    return true;
}

/* Version 2 stored the 12 front-panel buttons. */
static inline bool melee_vita_pad_mapping_migrate_v2(
    uint8_t mapping[MELEE_VITA_BUTTON_COUNT],
    const uint8_t v2[MELEE_VITA_V2_BUTTON_COUNT])
{
    int i;
    if (v2 == NULL)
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
    if (legacy == NULL)
        return false;
    melee_vita_pad_mapping_defaults(mapping);
    for (i = 0; i < MELEE_VITA_LEGACY_BUTTON_COUNT; ++i)
        mapping[i] = legacy[i];
    return melee_vita_pad_mapping_valid(mapping);
}

/* ---- rear touch panel ---------------------------------------------------------------------------------------------------------------------
 * The hands holding a Vita rest on the back of it, so a bound rear half only counts a touch that is well inside the panel (not near the side or
 * top and bottom edges, where the gripping fingers are), stays there for a few reads, and was not already there when the panel started being read. */
#define MELEE_VITA_REAR_EDGE_X_PCT 20
#define MELEE_VITA_REAR_EDGE_Y_PCT 10
#define MELEE_VITA_REAR_ON_READS 3
#define MELEE_VITA_REAR_OFF_READS 2

/* One contact, relative to the panel (w x h): bit 0 left half, bit 1 right half, 0 in the edge zones. */
static inline uint32_t melee_vita_rear_half(int x, int y, int w, int h)
{
    int const mx = w * MELEE_VITA_REAR_EDGE_X_PCT / 100, my = h * MELEE_VITA_REAR_EDGE_Y_PCT / 100;
    if (w <= 0 || h <= 0 || x < mx || x >= w - mx || y < my || y >= h - my)
        return 0;
    return x * 2 < w ? 1u : 2u;
}

typedef struct MeleeVitaRearFilter {
    bool live;       /* false: the next read is the first one */
    uint32_t blocked; /* halves touched since the first read: ignored until lifted */
    uint32_t mask;    /* what is reported */
    uint8_t on[2], off[2];
} MeleeVitaRearFilter;

static inline uint32_t melee_vita_rear_filter(MeleeVitaRearFilter* f, uint32_t touched)
{
    int i;
    if (!f->live) {
        memset(f, 0, sizeof(*f));
        f->live = true;
        f->blocked = touched;
    }
    f->blocked &= touched;
    touched &= ~f->blocked;
    for (i = 0; i < 2; ++i) {
        if ((touched & (1u << i)) != 0u) {
            f->off[i] = 0;
            if (f->on[i] < MELEE_VITA_REAR_ON_READS)
                ++f->on[i];
            if (f->on[i] >= MELEE_VITA_REAR_ON_READS)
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
 * completed, so it retries when that button is let go, unless the other shoulder or START was pressed meanwhile.  Z elsewhere: at once.
 * z_pressed: the game saw Z go down this frame.  z_held: the physical shoulder Z is on.  other_held: the other shoulder or START. */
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
 * magic, version (native u32s), then the layout: version 1 holds 8 buttons, version 2 12, versions 3 and 4 all 14.  Version 4 (Dec 2026) has
 * the same bytes as 3; it marks a file written after the handheld default became Brawler.  An older file whose layout is one the game itself
 * wrote as the handheld default (the player never changed it) moves to the new default; any other layout is kept exactly. */
#define MELEE_VITA_PAD_CONFIG_MAGIC 0x31435056u
#define MELEE_VITA_PAD_CONFIG_VERSION 4u
#define MELEE_VITA_PAD_CONFIG_BYTES (8u + MELEE_VITA_BUTTON_COUNT) /* what the game writes (packed: no padding) */
/* Versions 3 and 4 may also be 24 bytes: until Dec 2026 pad.c wrote sizeof() of a {u32, u32, u8[14]} struct, which has 2 bytes of tail
 * padding, and then refused its own file on the next start (it wanted exactly 22).  Those files are read now (the padding ignored). */
#define MELEE_VITA_PAD_CONFIG_BYTES_PADDED (MELEE_VITA_PAD_CONFIG_BYTES + 2u)

/* The layouts a handheld stored before the Brawler default without the player choosing them: the Classic layout (the handheld default of
 * 4814510 onward) and the combined default of the first controls release (Classic + light shield on L2, what migrate_v1/v2 fill in, and what
 * a reset wrote then).  Neither has anything the player picked. */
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
    MELEE_VITA_PAD_CONFIG_BAD = 0,       /* not a usable file: the caller keeps the device defaults */
    MELEE_VITA_PAD_CONFIG_CURRENT,       /* version 4, used as stored */
    MELEE_VITA_PAD_CONFIG_UPGRADED,      /* an older version, the player's layout kept (write it back as version 4) */
    MELEE_VITA_PAD_CONFIG_NEW_DEFAULT,   /* an older version holding the old handheld default: now the Brawler default (write it back) */
};

/* Parses a whole control-settings.bin (len = the file's size; a file of the wrong size is refused, as before). */
static inline int melee_vita_pad_config_parse(
    const uint8_t* data, size_t len, bool is_pstv, uint8_t mapping[MELEE_VITA_BUTTON_COUNT])
{
    uint32_t magic, version;
    uint8_t m[MELEE_VITA_BUTTON_COUNT];
    bool ok;
    int i;
    if (data == NULL || mapping == NULL || len < 8u)
        return MELEE_VITA_PAD_CONFIG_BAD;
    memcpy(&magic, data, 4);
    memcpy(&version, data + 4, 4);
    if (magic != MELEE_VITA_PAD_CONFIG_MAGIC)
        return MELEE_VITA_PAD_CONFIG_BAD;
    if ((version == 4u || version == 3u) && (len == MELEE_VITA_PAD_CONFIG_BYTES || len == MELEE_VITA_PAD_CONFIG_BYTES_PADDED)) {
        for (i = 0; i < MELEE_VITA_BUTTON_COUNT; ++i)
            m[i] = data[8 + i];
        ok = melee_vita_pad_mapping_valid(m);
    } else if (version == 2u && len == 8u + MELEE_VITA_V2_BUTTON_COUNT) {
        ok = melee_vita_pad_mapping_migrate_v2(m, data + 8);
    } else if (version == 1u && len == 8u + MELEE_VITA_LEGACY_BUTTON_COUNT) {
        ok = melee_vita_pad_mapping_migrate_v1(m, data + 8);
    } else {
        ok = false;
    }
    if (!ok)
        return MELEE_VITA_PAD_CONFIG_BAD;
    if (version == MELEE_VITA_PAD_CONFIG_VERSION) {
        memcpy(mapping, m, sizeof(m));
        return MELEE_VITA_PAD_CONFIG_CURRENT;
    }
    if (!is_pstv && melee_vita_pad_mapping_is_old_handheld_default(m)) {
        melee_vita_pad_mapping_defaults_handheld(mapping);
        return MELEE_VITA_PAD_CONFIG_NEW_DEFAULT;
    }
    memcpy(mapping, m, sizeof(m));
    return MELEE_VITA_PAD_CONFIG_UPGRADED;
}

/* ---- layout presets (HD Settings > Controls > Button Layout) ------------------------------------------------------------------------------
 * One press applies a whole layout; it is stored in control-settings.bin like any hand-made layout (no format change).  Handheld and PS TV
 * have their own lists, because a handheld has no L2/R2/L3/R3 and a PS TV pad has no rear touch panel. */
enum {
    MELEE_VITA_PRESET_HANDHELD_DEFAULT = 0, /* Brawler: Square = A, Cross = X, L = Z (grab), R = R shield, SELECT = L shield */
    MELEE_VITA_PRESET_HANDHELD_CLASSIC,     /* the old default: Cross = A, Square = X, L/R shield, SELECT = Z */
    MELEE_VITA_PRESET_HANDHELD_COMPETITIVE, /* Classic face buttons; R = Z (grab), L = shield, SELECT = R shield */
    MELEE_VITA_PRESET_HANDHELD_REAR_Z,      /* Classic face buttons and shoulders; rear right half = Z (grab); SELECT left free */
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

/* Names and one-line descriptions use only the characters the in-game SIS font draws (letters, digits, " '\",-.:#!?/+()*@%<>=[]&_"). */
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
        mapping[MELEE_VITA_BUTTON_REAR_RIGHT] = MELEE_VITA_ACTION_Z;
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
