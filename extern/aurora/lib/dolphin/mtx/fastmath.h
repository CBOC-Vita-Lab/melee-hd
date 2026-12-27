/* fastmath.h: bit-exact fast replacements for fmaf() and ppc_rsqrte() on CPUs without a hardware fused multiply-add
 * (Cortex-A9).  Every function returns the same bits as the original it replaces for EVERY input (see host/tests/fastmath_test.c;
 * ppc_rsqrte is verified over all 2^32 float bit patterns).  Out-of-range inputs fall back to the original. */
#ifndef MELEE_FASTMATH_H
#define MELEE_FASTMATH_H
#include <math.h>
#include <stdint.h>
#include <string.h>

#define FM_INLINE static inline __attribute__((always_inline))

/* RSQRTE_TABLE entries >> 24 (all entries are multiples of 2^24): mantissa52 = (base + dec*low11) << 24 */
static const int32_t fm_rsq_base[32] = {111124480,99803136,89432064,79888384,71073792,62898176,55279616,48168960,41500672,35241984,29343744,23781376,18513920,13524992,8790016,4284416,268337152,252329984,237666304,224165888,211697664,200130560,189366272,179306496,169885696,161038336,152698880,144818176,137379840,130318336,123617280,117243904};
static const int32_t fm_rsq_dec[32] = {-5536,-5068,-4660,-4308,-3996,-3720,-3476,-3256,-3056,-2880,-2720,-2572,-2436,-2316,-2200,-2092,-7824,-7168,-6592,-6088,-5648,-5264,-4912,-4600,-4328,-4072,-3848,-3640,-3448,-3272,-3112,-2968};

/* Exact fmaf(a, b, c) = RN24(a*b + c).  The double product of two floats is exact (48 bits).  The sum is rounded to double and
 * its error recovered with TwoSum.  Rounding that double to float can differ from the single rounding of the true sum only when
 * the double sits exactly on a float midpoint (low 29 mantissa bits == 1000..0) and the true sum does not; then the double is
 * nudged one ulp toward the error (round-to-odd), which makes the float conversion pick the right neighbour.
 * Sums outside 2^-100 <= |s| < 2^100 (zero, denormal, huge, inf, NaN) use the library fmaf. */
FM_INLINE float fm_fmaf(float a, float b, float c)
{
    double p = (double)a * (double)b;
    double s = p + (double)c;
    double bb = s - p;
    double e = (p - (s - bb)) + ((double)c - bb);
    uint64_t u;
    uint32_t hi;
    memcpy(&u, &s, 8);
    hi = (uint32_t)(u >> 32) & 0x7fffffffu;
    if (__builtin_expect(hi - 0x39b00000u < 0x46300000u - 0x39b00000u, 1)) {
        if (__builtin_expect(((uint32_t)u & 0x1fffffffu) == 0x10000000u && e != 0.0, 0)) {
            u += ((e > 0.0) == (s > 0.0)) ? 1 : (uint64_t)-1;
            memcpy(&s, &u, 8);
        }
        return (float)s;
    }
    return fmaf(a, b, c);
}

/* ppc_rsqrte(x) of ppc_math.h, for 2^-60 <= x < 2^60 (positive normal floats, no overflow in the Newton step); computes the
 * table estimate with integer math and replaces the fmaf by an exact double subtraction (3 - n0*x lies within [2^0, 2^2) and its
 * 48-bit product needs < 53 bits there, so the double result is exact and converts to float with a single rounding).
 * *ok = 0 means "out of range, use the original". */
FM_INLINE float fm_ppc_rsqrte_fast(float x, int* ok)
{
    uint32_t u, e8, m23, key, idx, low, hi, lo;
    int32_t m28;
    uint64_t rb;
    double r, rr, y;
    float n0, n1, t;
    memcpy(&u, &x, 4);
    e8 = u >> 23;                                  /* sign bit set => e8 >= 256 */
    if (__builtin_expect(e8 - 67u >= 121u, 0)) { *ok = 0; return 0.0f; }   /* 67..187 = 2^-60 .. 2^60 */
    m23 = u & 0x7fffffu;
    key = ((e8 & 1u) << 15) | (m23 >> 8);
    idx = key >> 11;
    low = key & 0x7ffu;
    m28 = fm_rsq_base[idx] + fm_rsq_dec[idx] * (int32_t)low;
    hi = (((2172u - e8) >> 1) << 20) | ((uint32_t)m28 >> 8);
    lo = ((uint32_t)m28 & 0xffu) << 24;
    rb = ((uint64_t)hi << 32) | lo;
    memcpy(&r, &rb, 8);
    rr = r * r;
    n0 = (float)rr;
    n1 = (float)(r * 0.5);
    y = 3.0 - (double)n0 * (double)x;
    t = (float)y;
    *ok = 1;
    return t * n1;
}
#endif
