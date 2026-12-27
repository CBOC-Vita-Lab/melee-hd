/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Melee HD: Vita stick -> GameCube stick.  Pure integer math (no floats, no libm), so every Vita gives the same answer for the same raw
 * sample: the mapped value is what the game (and, online, the remote machine) sees.  Header-only so the host test (tests/pad_stick_test.c) runs
 * the very code the console runs.
 *
 * Why: Melee clamps the stick at radius 80 (gmmain.c: clamp_stickMax = 80; C-stick the same).  The Vita reports +-127, so a
 * raw throw of 80/127 = 63% already counted as a full push (walk/tilt/tap-jump/dash thresholds all sit under that).  The pipeline here is
 *   1. radial dead zone, then the Vita rim (reach) is stretched to the GameCube's full range: main 80, C-stick 80
 *   2. cardinal notch snap: within `notch` steps (0.8 degrees each) of an axis the other axis is zeroed (crisp dash back, crouch-free tilts)
 *   3. optional octagonal gate: a regular octagon whose corners are the 8 notch directions (default is circular gate = 0 so rim/DI/UCF stay full).
 * Everything is selectable in the options (options.c: stick_*); defaults are the "fighting game" values. */
#ifndef MELEE_VITA_PAD_STICK_H
#define MELEE_VITA_PAD_STICK_H

#include <stdint.h>

typedef struct MeleePadStickCfg {
    uint8_t map;       /* 1 = GameCube range (default), 0 = legacy raw +-127 passthrough */
    uint8_t deadzone;  /* 1..10: radius 4*n raw units (default 3 = 12) */
    uint8_t reach;     /* 1..10: raw radius that counts as full throw, 96+3*n (default 5 = 111) */
    uint8_t notch;     /* 0..10: cardinal snap, 0.8 degrees per step, 0 = off (default 4 = 3.2 degrees) */
    uint8_t gate;      /* 0 = circle (default), 1 = octagon */
} MeleePadStickCfg;

#define MELEE_PAD_STICK_MAIN_RANGE 80
#define MELEE_PAD_STICK_C_RANGE 80

static inline uint32_t melee_pad_isqrt(uint32_t v)
{
    uint32_t r = 0, bit = 1u << 30;
    while (bit > v) bit >>= 2;
    while (bit) {
        if (v >= r + bit) { v -= r + bit; r = (r >> 1) + bit; }
        else r >>= 1;
        bit >>= 2;
    }
    return r;
}

/* x, y: centred raw axes, right/up positive, |value| <= 127.  Writes the GameCube stick (|value| <= range). */
static inline void melee_pad_stick_map(const MeleePadStickCfg* c, int x, int y, int range, int* ox, int* oy)
{
    /* tan(0.8 * n degrees) * 1000, n = 0..10 */
    static const uint16_t k_tan[11] = {0, 14, 28, 42, 56, 70, 84, 98, 112, 126, 141};
    int32_t ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    int32_t reach = 96 + 3 * (int) (c->reach < 1 ? 1 : c->reach > 10 ? 10 : c->reach);
    int32_t dz = 4 * (int) (c->deadzone < 1 ? 1 : c->deadzone > 10 ? 10 : c->deadzone);
    uint32_t r = melee_pad_isqrt((uint32_t) (ax * ax + ay * ay));
    int64_t mq, vx, vy;

    *ox = *oy = 0;
    if ((int32_t) r <= dz || r == 0) return;
    /* magnitude in 1/256 steps, direction kept */
    mq = ((int64_t) ((int32_t) r - dz) * range * 256) / (reach - dz);
    if (mq > (int64_t) range * 256) mq = (int64_t) range * 256;
    vx = ((int64_t) ax * mq) / (int64_t) r;
    vy = ((int64_t) ay * mq) / (int64_t) r;
    if (c->notch) {
        int n = c->notch > 10 ? 10 : c->notch;
        if (vy * 1000 <= vx * k_tan[n]) { vx = mq; vy = 0; }
        else if (vx * 1000 <= vy * k_tan[n]) { vy = mq; vx = 0; }
    }
    if (c->gate) {
        /* edge normals at 22.5 and 67.5 degrees (Q10), apothem = range * cos(22.5) */
        const int64_t C = 946, S = 392;
        int64_t v1 = vx * C + vy * S, v2 = vx * S + vy * C;
        int64_t m = v1 > v2 ? v1 : v2;
        int64_t lim = (int64_t) range * 256 * C;
        if (m > lim) { vx = vx * lim / m; vy = vy * lim / m; }
    }
    {
        int ix = (int) ((vx + 128) >> 8), iy = (int) ((vy + 128) >> 8);
        if (ix > range) ix = range;
        if (iy > range) iy = range;
        *ox = x < 0 ? -ix : ix;
        *oy = y < 0 ? -iy : iy;
    }
}

/* Snapback filter (option stick_snapback, 0 = off, 1..2 = frames it may hold).  When a stick is released it springs through the centre and
 * can report a short weak push the other way (a tilt turn, an accidental dash back).  After a strong push (>= 70% of the range), a weak
 * opposite sample (< 50% of the range, within 3 frames) is reported as neutral, at most `frames` times per release.  A push of 50% or more the
 * other way is a deliberate reversal and passes at once.  State is per stick; operates on the mapped GameCube values. */
typedef struct MeleePadSnap {
    int8_t rx, ry;   /* last strong vector */
    uint8_t age;     /* frames since it (0 = none) */
    uint8_t left;    /* suppressions still allowed */
} MeleePadSnap;

static inline void melee_pad_snap_filter(MeleePadSnap* st, int frames, int range, int x, int y, int* ox, int* oy)
{
    int32_t m2 = x * x + y * y;
    int32_t strong = (range * 7 / 10) * (range * 7 / 10), weak = (range / 2) * (range / 2);
    *ox = x; *oy = y;
    if (frames <= 0) { st->age = 0; return; }
    if (m2 >= strong) {
        st->rx = (int8_t) x; st->ry = (int8_t) y; st->age = 1; st->left = (uint8_t) (frames > 2 ? 2 : frames);
        return;
    }
    if (st->age == 0) return;
    if (++st->age > 4) { st->age = 0; return; }
    if (x * st->rx + y * st->ry < 0) {
        if (m2 < weak && m2 > 0 && st->left) {
            st->left--;
            *ox = *oy = 0;
            return;
        }
        if (m2 >= weak) st->age = 0;   /* a real push the other way */
    }
}

/* Light shield: the analog L value for a light-shield binding (1..10 -> 45..135; the digital L bit is NOT set, as on a half-pressed trigger). */
static inline uint8_t melee_pad_light_shield_value(int strength)
{
    int s = strength < 1 ? 1 : strength > 10 ? 10 : strength;
    return (uint8_t) (45 + (s - 1) * 10);
}

/* Handheld offline menu stick map: Melee's HSD_PadADConvertCheck1 uses adc_th = 30 (out of 80), which with the in-match deadzone (12)
 * and reach (111) needs ~44% Vita thumbstick throw just to step 1 menu row.  Outside a match (never in-match, never online), keep the
 * user's exact deadzone (12 at default 3, guaranteeing exact 0 output in Credits GS_STAFFROLL and Trophy camera) and shorten only the
 * ramp to 48 raw units (reach = dz + 48, clamped to 127): rest jitter <= dz stays exact 0, while menu stepping triggers at raw = 30 (~27% throw). */
static inline void melee_pad_stick_map_menu(const MeleePadStickCfg* c, int x, int y, int range, int* ox, int* oy)
{
    static const uint16_t k_tan[11] = {0, 14, 28, 42, 56, 70, 84, 98, 112, 126, 141};
    int32_t ax = x < 0 ? -x : x, ay = y < 0 ? -y : y;
    int32_t raw_dz = 4 * (int) (c->deadzone < 1 ? 1 : c->deadzone > 10 ? 10 : c->deadzone);
    int32_t dz = raw_dz;
    int32_t reach = dz + 48;
    uint32_t r = melee_pad_isqrt((uint32_t) (ax * ax + ay * ay));
    int64_t mq, vx, vy;
    if (reach > 127) reach = 127;

    *ox = *oy = 0;
    if ((int32_t) r <= dz || r == 0) return;
    mq = ((int64_t) ((int32_t) r - dz) * range * 256) / (reach - dz);
    if (mq > (int64_t) range * 256) mq = (int64_t) range * 256;
    vx = ((int64_t) ax * mq) / (int64_t) r;
    vy = ((int64_t) ay * mq) / (int64_t) r;
    if (c->notch) {
        int n = c->notch > 10 ? 10 : c->notch;
        if (vy * 1000 <= vx * k_tan[n]) { vx = mq; vy = 0; }
        else if (vx * 1000 <= vy * k_tan[n]) { vy = mq; vx = 0; }
    }
    {
        int ix = (int) ((vx + 128) >> 8), iy = (int) ((vy + 128) >> 8);
        if (ix > range) ix = range;
        if (iy > range) iy = range;
        *ox = x < 0 ? -ix : ix;
        *oy = y < 0 ? -iy : iy;
    }
}

/* Handheld shoulder normalization: when no external DS3/DS4 pad is paired (pure handheld), fold (LTRIGGER|L1) -> L1 and
 * (RTRIGGER|R1) -> R1 and clear LTRIGGER|RTRIGGER so handheld Grab/Shield work regardless of firmware/plugin and never trip L2/R2.
 * When an external pad IS paired, preserve distinct L1/L2/R1/R2 bits. */
static inline uint32_t melee_pad_handheld_normalize_shoulders(
    uint32_t buttons, int has_ext_pad,
    uint32_t ltrig, uint32_t rtrig, uint32_t l1, uint32_t r1)
{
    if (has_ext_pad)
        return buttons;
    return (buttons & ~(ltrig | rtrig)) |
           ((buttons & (ltrig | l1)) ? l1 : 0u) |
           ((buttons & (rtrig | r1)) ? r1 : 0u);
}

/* Rising-edge accumulator + consume-on-read (used for s_raw_edge_port so back-to-back 30 Hz polls neither drop nor double-fire edges). */
static inline uint32_t melee_pad_edge_accumulate(uint32_t* accum, uint32_t* prev, uint32_t raw)
{
    uint32_t const rising = raw & ~(*prev);
    *accum |= rising;
    *prev = raw;
    return rising;
}

static inline uint32_t melee_pad_edge_consume(uint32_t* accum, uint32_t mask)
{
    uint32_t const got = (*accum) & mask;
    *accum &= ~mask;
    return got;
}

#endif
