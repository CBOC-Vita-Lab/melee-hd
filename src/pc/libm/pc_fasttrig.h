/* pc_fasttrig.h: single-precision sin/cos for the Vita build (MELEE_FAST_TRIG=1, default on 32-bit ARM).
 * The exact versions (pc_sinf.c / pc_cosf.c, FreeBSD msun with a double-precision kernel) stay in the same files and are used
 * when MELEE_FAST_TRIG=0 and for |x| >= 8192, NaN and Inf.  This one is Cephes' sinf/cosf: Cody-Waite reduction in float with
 * three pi/4 constants, then a degree-7/6 minimax polynomial; pure float mul/add (no fma, no tables, no state), so it is
 * deterministic.  Measured error vs the exact functions: see reports/p1-mathfast.md (about 1 ulp, <= 6e-8 absolute). */
#ifndef PC_FASTTRIG_H
#define PC_FASTTRIG_H
#include <stdint.h>
#include <string.h>

#ifndef MELEE_FAST_TRIG
#define MELEE_FAST_TRIG 0 /* opt-in: on a Cortex-A9 it needs ~20% MORE instructions than the exact path (which is already cheap),
                           * so there is no evidence of a gain; time it on the device with melee_mtx_bench() first */
#endif

static inline float pc_fast_sincos_core(float x, int want_cos)
{
    const float DP1 = 0.78515625f, DP2 = 2.4187564849853515625e-4f, DP3 = 3.77489497744594108e-8f;
    float y, z, r;
    uint32_t u;
    int j, sign = 0;
    memcpy(&u, &x, 4);
    if (u & 0x80000000u) { x = -x; sign = !want_cos; }          /* cos is even */
    j = (int)(x * 1.27323954473516f);                            /* x * 4/pi, truncated (x >= 0) */
    j = (j + 1) & ~1;                                            /* round to an even octant */
    y = (float)j;
    j &= 7;
    if (j > 3) { j -= 4; sign = !sign; }
    if (want_cos) { if (j > 1) sign = !sign; }
    x = ((x - y * DP1) - y * DP2) - y * DP3;
    z = x * x;
    if (want_cos ? (j == 0 || j == 3) : (j == 1 || j == 2)) {
        /* cos polynomial */
        r = ((2.443315711809948E-005f * z - 1.388731625493765E-003f) * z + 4.166664568298827E-002f) * z * z - 0.5f * z + 1.0f;
    } else {
        r = ((-1.9515295891E-4f * z + 8.3321608736E-3f) * z - 1.6666654611E-1f) * z * x + x;
    }
    return sign ? -r : r;
}
#endif
