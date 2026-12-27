#ifndef SYSDOLPHIN_BASELIB_SKIN_MATH_H
#define SYSDOLPHIN_BASELIB_SKIN_MATH_H

/* Matrix kernels of the skin worker.  Contract: every function returns the same bits as the original path of
 * SetupEnvelopeModelMtx (pobj.c) would for the same inputs, in a build compiled with -ffp-contract=off.
 *
 * skin_mtx_concat is the platform's own MTXConcat, or, on ARM with NEON, a NEON form of the same sums in the same order
 * (never fused; the product a[r][k]*b[k][c] for all four columns at once).  Which MTXConcat the build links decides the order:
 *   MELEE_SKIN_NEON      aurora's C_MTXConcat (extern/aurora/lib/dolphin/mtx/mtx.c): (0 + p2) + (p0 + p1), lane 3
 *                        a03 + (p2 + (p0 + p1)).  This is what the Vita HD link uses (reports/vita-link.md: "mtx calls go through
 *                        aurora's mtx") and the host harness.  TARGET_VITA implies it.
 *   MELEE_SKIN_NEON_VGX  vgx's C_MTXConcat (vgx/src/sdk/mtx.c): (p0 + p1) + p2, then + a03 on lane 3 only.  The two differ only in
 *                        the sign of an exact zero.
 * Without NEON or without either define the scalar call is used, which is exact by construction.
 *
 * skin_mtx_scaled_add is HSD_MtxScaledAdd (acc = acc + w * t): one multiply, one add per element.
 *
 * NEON flushes denormals to zero, scalar VFP does not (unless FPSCR.FZ is set).  A denormal needs a value below 1.2e-38;
 * verify mode (MELEE_SKIN_WORKER=2) reports it if it ever happens.  Outputs may alias inputs. */
#include <dolphin/mtx.h>

#if defined(__ARM_NEON) && (defined(MELEE_SKIN_NEON) || defined(MELEE_SKIN_NEON_VGX) || defined(TARGET_VITA))
#include <arm_neon.h>
#define SKIN_USE_NEON 1
#else
#define SKIN_USE_NEON 0
#endif
#if SKIN_USE_NEON && defined(MELEE_SKIN_NEON_VGX)
#define SKIN_NEON_VGX_ORDER 1
#else
#define SKIN_NEON_VGX_ORDER 0
#endif

#if SKIN_USE_NEON
static inline void skin_mtx_concat(Mtx a, Mtx b, Mtx out)
{
    const float32x4_t b0 = vld1q_f32(&b[0][0]);
    const float32x4_t b1 = vld1q_f32(&b[1][0]);
    const float32x4_t b2 = vld1q_f32(&b[2][0]);
#if !SKIN_NEON_VGX_ORDER
    /* +0 on lanes 0-2 turns the -0 of a lone product into the +0 that "0 + p2" gives; -0 on lane 3 changes nothing. */
    const float32x4_t zl = { 0.0f, 0.0f, 0.0f, -0.0f };
#endif
    float32x4_t r[3];
    int i;
    /* All inputs are read before the first store, so out may alias a or b. */
    for (i = 0; i < 3; i++) {
        const float32x4_t ar = vld1q_f32(&a[i][0]);
        const float32x4_t p0 = vmulq_n_f32(b0, vgetq_lane_f32(ar, 0));
        const float32x4_t p1 = vmulq_n_f32(b1, vgetq_lane_f32(ar, 1));
        const float32x4_t p2 = vmulq_n_f32(b2, vgetq_lane_f32(ar, 2));
#if SKIN_NEON_VGX_ORDER
        const float32x4_t t = vaddq_f32(vaddq_f32(p0, p1), p2);
#else
        const float32x4_t t = vaddq_f32(vaddq_f32(p2, zl), vaddq_f32(p0, p1));
#endif
        r[i] = vsetq_lane_f32(vgetq_lane_f32(t, 3) + vgetq_lane_f32(ar, 3), t, 3);
    }
    vst1q_f32(&out[0][0], r[0]);
    vst1q_f32(&out[1][0], r[1]);
    vst1q_f32(&out[2][0], r[2]);
}

/* acc = acc + w * t  (HSD_MtxScaledAdd(t, acc, acc, w)) */
static inline void skin_mtx_scaled_add(Mtx t, Mtx acc, float w)
{
    vst1q_f32(&acc[0][0], vaddq_f32(vld1q_f32(&acc[0][0]), vmulq_n_f32(vld1q_f32(&t[0][0]), w)));
    vst1q_f32(&acc[1][0], vaddq_f32(vld1q_f32(&acc[1][0]), vmulq_n_f32(vld1q_f32(&t[1][0]), w)));
    vst1q_f32(&acc[2][0], vaddq_f32(vld1q_f32(&acc[2][0]), vmulq_n_f32(vld1q_f32(&t[2][0]), w)));
}
#else
static inline void skin_mtx_concat(Mtx a, Mtx b, Mtx out)
{
    MTXConcat(a, b, out);
}

static inline void skin_mtx_scaled_add(Mtx t, Mtx acc, float w)
{
    /* Written so GCC at -O3 may vectorise it; with contraction off every element is the same two roundings. */
    int i;
    float* restrict d = &acc[0][0];
    const float* restrict s = &t[0][0];
    for (i = 0; i < 12; i++) {
        d[i] = d[i] + (w * s[i]);
    }
}
#endif

static inline void skin_mtx_zero(Mtx m)
{
    int i;
    float* p = &m[0][0];
    for (i = 0; i < 12; i++) {
        p[i] = 0.0f;
    }
}

static inline void skin_mtx_copy(Mtx src, Mtx dst)
{
    int i;
    const float* s = &src[0][0];
    float* d = &dst[0][0];
    for (i = 0; i < 12; i++) {
        d[i] = s[i];
    }
}

#endif
