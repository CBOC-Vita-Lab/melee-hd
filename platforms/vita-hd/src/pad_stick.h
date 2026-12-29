/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Melee HD: Vita stick -> GameCube stick & DS3/DS4 trigger evaluation.  Pure integer math (no floats, no libm), so every Vita gives the
 * same answer for the same raw sample: the mapped value is what the game (and, online, the remote machine) sees.  Header-only so the host
 * test (tests/pad_stick_test.c) runs the very code the console runs.
 *
 * Pipeline:
 *   1. radial dead zone, then stretch Vita rim (`reach`) to GameCube full range (main 80, C-stick 80)
 *   2. optional power response curve (`curve`: 0=Linear 1.0, 1=Smooth 1.25, 2=Precise 1.5, 3=Fine 1.75) via pure integer Q12 LUT
 *   3. cardinal notch snap: within `notch` steps (0.8 degrees each) of an axis the other axis is zeroed
 *   4. optional octagonal gate: regular octagon whose corners are the 8 notch directions (default circular = 0 so rim/DI/UCF stay full)
 *   5. optional downward diagonal notches (`diag_notch`: 1=Shield-Drop ±57,-55; 2=+Wavedash ±76,-24) near full rim, preserving full 80 rim. */
#ifndef MELEE_VITA_PAD_STICK_H
#define MELEE_VITA_PAD_STICK_H

#include <stdbool.h>
#include <stdint.h>

typedef struct MeleePadStickCfg {
    uint8_t map;        /* 1 = GameCube range (default), 0 = legacy raw +-127 passthrough */
    uint8_t deadzone;   /* 1..10: radius 4*n raw units (default 3 = 12; C-stick default 4 = 16) */
    uint8_t reach;      /* 1..10: raw radius that counts as full throw, 96+3*n (default 5 = 111) */
    uint8_t notch;      /* 0..10: cardinal snap, 0.8 degrees per step, 0 = off (default 4 = 3.2 degrees) */
    uint8_t gate;       /* 0 = circle (default), 1 = octagon */
    uint8_t curve;      /* 0 = Linear 1.0 (default), 1 = Smooth 1.25, 2 = Precise 1.5, 3 = Fine 1.75 */
    uint8_t diag_notch; /* 0 = Off (default), 1 = Shield-Drop (+-57,-55), 2 = Shield-Drop + Wavedash (+-76,-24) */
} MeleePadStickCfg;

#define MELEE_PAD_STICK_MAIN_RANGE 80
#define MELEE_PAD_STICK_C_RANGE 80

/* Pure integer Q12 power curve lookup tables: round(4096 * (i / 256)^p) for i = 0..256.
 * Guaranteed monotonically non-decreasing, lut[0] == 0, lut[256] == 4096 (exact 0 at deadzone, exact full range at rim). */
static inline uint16_t melee_pad_curve_lut(int curve, int u256)
{
    static const uint16_t k_curve[3][257] = {
        /* 1: Smooth 1.25 */
        {
               0,    4,   10,   16,   23,   30,   38,   46,   54,   62,   71,   80,   89,   99,  108,  118,
             128,  138,  148,  159,  169,  180,  191,  201,  212,  224,  235,  246,  258,  269,  281,  293,
             304,  316,  328,  341,  353,  365,  377,  390,  402,  415,  428,  440,  453,  466,  479,  492,
             505,  519,  532,  545,  559,  572,  586,  599,  613,  626,  640,  654,  668,  682,  696,  710,
             724,  738,  752,  767,  781,  795,  810,  824,  839,  854,  868,  883,  898,  912,  927,  942,
             957,  972,  987, 1002, 1017, 1032, 1048, 1063, 1078, 1093, 1109, 1124, 1140, 1155, 1171, 1186,
            1202, 1218, 1233, 1249, 1265, 1281, 1297, 1313, 1328, 1344, 1360, 1377, 1393, 1409, 1425, 1441,
            1457, 1474, 1490, 1506, 1523, 1539, 1556, 1572, 1589, 1605, 1622, 1638, 1655, 1672, 1689, 1705,
            1722, 1739, 1756, 1773, 1790, 1807, 1824, 1841, 1858, 1875, 1892, 1909, 1926, 1943, 1961, 1978,
            1995, 2013, 2030, 2047, 2065, 2082, 2100, 2117, 2135, 2152, 2170, 2188, 2205, 2223, 2241, 2258,
            2276, 2294, 2312, 2330, 2348, 2365, 2383, 2401, 2419, 2437, 2455, 2473, 2492, 2510, 2528, 2546,
            2564, 2582, 2601, 2619, 2637, 2656, 2674, 2692, 2711, 2729, 2748, 2766, 2785, 2803, 2822, 2840,
            2859, 2877, 2896, 2915, 2933, 2952, 2971, 2990, 3008, 3027, 3046, 3065, 3084, 3103, 3122, 3141,
            3160, 3179, 3198, 3217, 3236, 3255, 3274, 3293, 3312, 3331, 3351, 3370, 3389, 3408, 3428, 3447,
            3466, 3486, 3505, 3524, 3544, 3563, 3583, 3602, 3622, 3641, 3661, 3680, 3700, 3720, 3739, 3759,
            3779, 3798, 3818, 3838, 3857, 3877, 3897, 3917, 3937, 3956, 3976, 3996, 4016, 4036, 4056, 4076,
            4096,
        },
        /* 2: Precise 1.50 */
        {
               0,    1,    3,    5,    8,   11,   15,   19,   23,   27,   32,   36,   42,   47,   52,   58,
              64,   70,   76,   83,   89,   96,  103,  110,  118,  125,  133,  140,  148,  156,  164,  173,
             181,  190,  198,  207,  216,  225,  234,  244,  253,  263,  272,  282,  292,  302,  312,  322,
             333,  343,  354,  364,  375,  386,  397,  408,  419,  430,  442,  453,  465,  476,  488,  500,
             512,  524,  536,  548,  561,  573,  586,  598,  611,  624,  637,  650,  663,  676,  689,  702,
             716,  729,  743,  756,  770,  784,  798,  811,  826,  840,  854,  868,  882,  897,  911,  926,
             941,  955,  970,  985, 1000, 1015, 1030, 1045, 1061, 1076, 1091, 1107, 1122, 1138, 1154, 1169,
            1185, 1201, 1217, 1233, 1249, 1266, 1282, 1298, 1315, 1331, 1348, 1364, 1381, 1398, 1414, 1431,
            1448, 1465, 1482, 1499, 1517, 1534, 1551, 1569, 1586, 1604, 1621, 1639, 1657, 1674, 1692, 1710,
            1728, 1746, 1764, 1782, 1800, 1819, 1837, 1856, 1874, 1893, 1911, 1930, 1948, 1967, 1986, 2005,
            2024, 2043, 2062, 2081, 2100, 2119, 2139, 2158, 2178, 2197, 2217, 2236, 2256, 2275, 2295, 2315,
            2335, 2355, 2375, 2395, 2415, 2435, 2455, 2476, 2496, 2516, 2537, 2557, 2578, 2598, 2619, 2640,
            2660, 2681, 2702, 2723, 2744, 2765, 2786, 2807, 2828, 2850, 2871, 2892, 2914, 2935, 2957, 2978,
            3000, 3021, 3043, 3065, 3087, 3109, 3131, 3153, 3175, 3197, 3219, 3241, 3263, 3285, 3308, 3330,
            3353, 3375, 3398, 3420, 3443, 3465, 3488, 3511, 3534, 3557, 3580, 3602, 3626, 3649, 3672, 3695,
            3718, 3741, 3765, 3788, 3811, 3835, 3858, 3882, 3906, 3929, 3953, 3977, 4000, 4024, 4048, 4072,
            4096,
        },
        /* 3: Fine 1.75 */
        {
               0,    0,    1,    2,    3,    4,    6,    8,   10,   12,   14,   17,   19,   22,   25,   29,
              32,   36,   39,   43,   47,   52,   56,   60,   65,   70,   75,   80,   85,   91,   96,  102,
             108,  114,  120,  126,  132,  139,  145,  152,  159,  166,  173,  181,  188,  195,  203,  211,
             219,  227,  235,  243,  252,  260,  269,  278,  287,  296,  305,  314,  323,  333,  342,  352,
             362,  372,  382,  392,  403,  413,  424,  434,  445,  456,  467,  478,  489,  500,  512,  523,
             535,  547,  559,  571,  583,  595,  607,  620,  632,  645,  657,  670,  683,  696,  709,  723,
             736,  750,  763,  777,  791,  804,  818,  833,  847,  861,  875,  890,  905,  919,  934,  949,
             964,  979,  994, 1010, 1025, 1041, 1056, 1072, 1088, 1104, 1120, 1136, 1152, 1168, 1185, 1201,
            1218, 1234, 1251, 1268, 1285, 1302, 1319, 1337, 1354, 1372, 1389, 1407, 1425, 1442, 1460, 1478,
            1496, 1515, 1533, 1551, 1570, 1589, 1607, 1626, 1645, 1664, 1683, 1702, 1722, 1741, 1760, 1780,
            1799, 1819, 1839, 1859, 1879, 1899, 1919, 1940, 1960, 1980, 2001, 2022, 2042, 2063, 2084, 2105,
            2126, 2147, 2169, 2190, 2211, 2233, 2255, 2276, 2298, 2320, 2342, 2364, 2386, 2409, 2431, 2453,
            2476, 2498, 2521, 2544, 2567, 2590, 2613, 2636, 2659, 2682, 2706, 2729, 2753, 2777, 2800, 2824,
            2848, 2872, 2896, 2920, 2945, 2969, 2993, 3018, 3043, 3067, 3092, 3117, 3142, 3167, 3192, 3217,
            3242, 3268, 3293, 3319, 3344, 3370, 3396, 3422, 3448, 3474, 3500, 3526, 3553, 3579, 3605, 3632,
            3659, 3685, 3712, 3739, 3766, 3793, 3820, 3847, 3875, 3902, 3929, 3957, 3985, 4012, 4040, 4068,
            4096,
        },
    };
    if (u256 <= 0) return 0u;
    if (u256 >= 256) return 4096u;
    if (curve < 1 || curve > 3) return (uint16_t) (u256 << 4);
    return k_curve[curve - 1][u256];
}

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
    int ix, iy;

    *ox = *oy = 0;
    if ((int32_t) r <= dz || r == 0) return;

    /* Magnitude in 1/256 steps (0..range*256), with optional power response curve (curve == 0 stays bit-identical to linear). */
    if (c->curve >= 1 && c->curve <= 3) {
        int32_t u256 = (int32_t) (((int64_t) ((int32_t) r - dz) * 256) / (reach - dz));
        if (u256 > 256) u256 = 256;
        if (u256 < 0) u256 = 0;
        mq = ((int64_t) range * 256 * (int64_t) melee_pad_curve_lut(c->curve, u256) + 2048) >> 12;
    } else {
        mq = ((int64_t) ((int32_t) r - dz) * range * 256) / (reach - dz);
    }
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

    ix = (int) ((vx + 128) >> 8);
    iy = (int) ((vy + 128) >> 8);
    if (ix > range) ix = range;
    if (iy > range) iy = range;

    /* Downward diagonal notch snapping (main stick only, near rim >= 87.5% throw, preserves full 80 cardinal rim for UCF):
     *   - diag_notch >= 1: Shield-Drop notch (±57, -55 -> y=-0.6875, strictly above vanilla -0.7000 spotdodge and on UCF rim)
     *   - diag_notch >= 2: Low-angle Wavedash notch (±76, -24) for downward angles ~12..23 deg (cleanly clear of cardinal notch <= 8 deg). */
    if (c->diag_notch && y < 0 && ax > 0 && mq >= ((int64_t) range * 256 * 7) / 8) {
        if (ay * 1000 >= ax * 869 && ay * 1000 <= ax * 1540) {
            ix = (57 * range + 40) / 80;
            iy = (55 * range + 40) / 80;
        } else if (c->diag_notch >= 2 && ay * 1000 >= ax * 213 && ay * 1000 <= ax * 424) {
            ix = (76 * range + 40) / 80;
            iy = (24 * range + 40) / 80;
        }
    }

    *ox = x < 0 ? -ix : ix;
    *oy = y < 0 ? -iy : iy;
}

/* Snapback filter (option stick_snapback, 0 = off, 1..2 = frames it may hold). */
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

/* ---- DS3/DS4 Trigger Evaluation (PS TV & Handheld + ds34vita) ---------------------------------------------------------------------------
 * Modes:
 *   0 = Analog+Click (default): smooth analog 1..140 across DEADZONE..hard_press, then digital click + 255 at >= hard_press
 *   1 = Digital Only: instant digital click + 255 at low travel (>= DIGITAL_ACT = 64), ZERO analog below threshold (no early 20f tech lockout!)
 *   2 = Analog Only: smooth analog 1..140 light-shield only, NEVER sets digital click bit.
 * `hard_press`: configurable 120..240 (default 175). */
enum {
    MELEE_VITA_TRIG_ANALOG_CLICK = 0,
    MELEE_VITA_TRIG_DIGITAL_ONLY = 1,
    MELEE_VITA_TRIG_ANALOG_ONLY = 2,
};

#define MELEE_VITA_TRIG_DEADZONE 16u
#define MELEE_VITA_TRIG_DIGITAL_ACT 64u
#define MELEE_VITA_TRIG_ANALOG_MAX 140u /* Melee clamp_analogLRMax / scale_analogLR (gmmain.c) */
#define MELEE_VITA_TRIG_HARD_PRESS_MIN 120u
#define MELEE_VITA_TRIG_HARD_PRESS_MAX 240u
#define MELEE_VITA_TRIG_HARD_PRESS_DEFAULT 175u

static inline void melee_pad_eval_trigger(
    uint8_t raw_trig, bool digital_bit, int trigger_mode, int hard_press, uint8_t lightshield_val,
    bool* out_digital, uint8_t* out_analog)
{
    unsigned const hp = hard_press <= 0 ? MELEE_VITA_TRIG_HARD_PRESS_DEFAULT
                      : (unsigned) hard_press < MELEE_VITA_TRIG_HARD_PRESS_MIN ? MELEE_VITA_TRIG_HARD_PRESS_MIN
                      : (unsigned) hard_press > MELEE_VITA_TRIG_HARD_PRESS_MAX ? MELEE_VITA_TRIG_HARD_PRESS_MAX
                      : (unsigned) hard_press;
    *out_digital = false;
    *out_analog = 0u;

    if (trigger_mode == MELEE_VITA_TRIG_DIGITAL_ONLY) {
        if (raw_trig > 0u ? (raw_trig >= MELEE_VITA_TRIG_DIGITAL_ACT) : digital_bit) {
            *out_digital = true;
            *out_analog = 255u;
        }
        return;
    }

    if (trigger_mode == MELEE_VITA_TRIG_ANALOG_ONLY) {
        if (raw_trig > MELEE_VITA_TRIG_DEADZONE) {
            if (raw_trig >= hp) {
                *out_analog = (uint8_t) MELEE_VITA_TRIG_ANALOG_MAX;
            } else {
                unsigned const span = hp - MELEE_VITA_TRIG_DEADZONE;
                unsigned const scaled =
                    ((unsigned) (raw_trig - MELEE_VITA_TRIG_DEADZONE) * MELEE_VITA_TRIG_ANALOG_MAX + span / 2u) / span;
                *out_analog = scaled == 0u ? 1u
                            : (scaled > MELEE_VITA_TRIG_ANALOG_MAX ? (uint8_t) MELEE_VITA_TRIG_ANALOG_MAX : (uint8_t) scaled);
            }
        } else if (raw_trig == 0u && digital_bit) {
            *out_analog = lightshield_val;
        }
        return;
    }

    /* Default: MELEE_VITA_TRIG_ANALOG_CLICK */
    if (raw_trig > 0u) {
        if (raw_trig >= hp) {
            *out_digital = true;
            *out_analog = 255u;
        } else if (raw_trig > MELEE_VITA_TRIG_DEADZONE) {
            unsigned const span = hp - MELEE_VITA_TRIG_DEADZONE;
            unsigned const scaled =
                ((unsigned) (raw_trig - MELEE_VITA_TRIG_DEADZONE) * MELEE_VITA_TRIG_ANALOG_MAX + span / 2u) / span;
            *out_analog = scaled == 0u ? 1u
                        : (scaled > MELEE_VITA_TRIG_ANALOG_MAX ? (uint8_t) MELEE_VITA_TRIG_ANALOG_MAX : (uint8_t) scaled);
        }
    } else if (digital_bit) {
        /* Digital-only controller fallback (no analog lt/rt reported). */
        *out_digital = true;
        *out_analog = 255u;
    }
}

/* Handheld offline menu stick map: keeps user deadzone (12 at default 3, guaranteeing exact 0 output in Credits/Trophy camera)
 * and shortens only the ramp to 48 raw units so menu stepping triggers cleanly at ~27% throw. */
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

/* Handheld shoulder normalization: when no external DS3/DS4 pad is mirrored onto P1, fold (LTRIGGER|L1) -> L1 and
 * (RTRIGGER|R1) -> R1 and clear LTRIGGER|RTRIGGER so handheld Grab/Shield work regardless of firmware/plugin and never trip L2/R2.
 * When an external pad IS mirrored onto P1, preserve distinct L1/L2/R1/R2 bits. */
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
