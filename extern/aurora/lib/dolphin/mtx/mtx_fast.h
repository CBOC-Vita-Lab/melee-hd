/* mtx_fast.h: bit-exact fast paths for aurora's C matrix code on 32-bit ARM (Cortex-A9).
 *
 * Contract: C_MTXConcat returns the same bits as the plain C body in mtx.c for every input: same operations in the same order,
 * one rounding per operation, no fused multiply-add, outputs may alias inputs.
 *
 * MELEE_MTX_FAST selects the implementation (default 3 on 32-bit ARM, 0 elsewhere; use 1 for the bit-exact variant):
 *   0  the original C body
 *   1  scalar VFP, all 24 inputs loaded once, then 72 mul/add and 12 stores (the original reloads inputs for every output and
 *      tests for aliasing).  Exact for every input including denormals, NaN and infinities because it is the same scalar
 *      arithmetic.  Needs no argument about FPSCR.
 *   2  NEON with an input range guard.  NEON flushes denormals and turns NaNs into the default NaN, scalar VFP does not (the
 *      Vita process runs with FPSCR.FZ off), so the kernel first checks that every input is 0 or 2^-40 <= |x| < 2^60 (then no
 *      product or sum can be denormal, overflow or NaN) and otherwise takes mode 1.  Exact for every input.  On the A9 a quad
 *      NEON operation occupies the unit for two cycles, so with the guard this is no faster than mode 1.
 *   3  NEON without the guard (default): fastest (about half the instructions of mode 1).  Deterministic on a given device, and
 *      identical to mode 1 except for denormal inputs/results (flushed to 0) and NaN payloads.
 * MELEE_MTX_NO_ASSERT (default on 32-bit ARM) defines NDEBUG for the matrix library: the asserts only guard NULL pointers and
 * degenerate input and never change a result. */
#ifndef AURORA_MTX_FAST_H
#define AURORA_MTX_FAST_H

#if !defined(MELEE_MTX_NO_ASSERT) && defined(__arm__)
#define MELEE_MTX_NO_ASSERT 1
#endif
#if defined(MELEE_MTX_NO_ASSERT) && !defined(NDEBUG)
#define NDEBUG 1
#endif

#ifndef MELEE_MTX_FAST
#if defined(__arm__)
#define MELEE_MTX_FAST 3
#else
#define MELEE_MTX_FAST 0
#endif
#endif

#if defined(__ARM_NEON) && (MELEE_MTX_FAST >= 2 || defined(MELEE_MTX_BENCH))
#include <arm_neon.h>
#include <dolphin/mtx/GeoTypes.h>
#define MTXN_AVAILABLE 1
#define MTXN_LO_BITS 0x2b800000u /* 2^-40 */
#define MTXN_HI_BITS 0x5d800000u /* 2^60 */

typedef struct { uint32x4_t mn, mx; } mtxn_acc;
/* mn = min(|x|bits - 1) (a zero lane maps to 0xffffffff and never wins), mx = max(|x|bits) */
static inline __attribute__((always_inline)) mtxn_acc mtxn_acc_init(void) {
  mtxn_acc a;
  a.mn = vdupq_n_u32(0xffffffffu);
  a.mx = vdupq_n_u32(0);
  return a;
}
static inline __attribute__((always_inline)) mtxn_acc mtxn_acc_add(mtxn_acc a, float32x4_t v) {
  const uint32x4_t u = vreinterpretq_u32_f32(vabsq_f32(v));
  a.mx = vmaxq_u32(a.mx, u);
  a.mn = vminq_u32(a.mn, vsubq_u32(u, vdupq_n_u32(1)));
  return a;
}
static inline __attribute__((always_inline)) int mtxn_acc_ok(mtxn_acc a) {
  const uint32x4_t c = vandq_u32(vcgeq_u32(a.mn, vdupq_n_u32(MTXN_LO_BITS - 1u)), vcltq_u32(a.mx, vdupq_n_u32(MTXN_HI_BITS)));
  uint32x2_t d = vand_u32(vget_low_u32(c), vget_high_u32(c));
  d = vpmin_u32(d, d);
  return vget_lane_u32(d, 0) != 0;
}

/* NEON concat in aurora's order: m[i][j] = (0 + a[i][2]*b[2][j]) + ((a[i][0]*b[0][j]) + (a[i][1]*b[1][j])), lane 3:
 * a[i][3] + (a[i][2]*b[2][3] + ((a[i][0]*b[0][3]) + (a[i][1]*b[1][3]))).  The +0 on lanes 0-2 turns the -0 of a lone product
 * into the +0 that "0 + p2" gives; the -0 on lane 3 changes nothing.  Lanes 0-2 of t are never -0 (+0 + -0 = +0, x + -x = +0),
 * so adding the +0 of the masked a[i][3] vector to them is the identity.  Returns 0 (nothing written) if the guard fails. */
static inline __attribute__((always_inline)) int mtxn_concat(const float (*a)[4], const float (*b)[4], float (*out)[4], int guarded) {
  const float32x4_t zl = {0.0f, 0.0f, 0.0f, -0.0f};
  const uint32x4_t m3 = {0u, 0u, 0u, 0xffffffffu};
  const float32x4_t b0 = vld1q_f32(&b[0][0]), b1 = vld1q_f32(&b[1][0]), b2 = vld1q_f32(&b[2][0]);
  const float32x4_t a0 = vld1q_f32(&a[0][0]), a1 = vld1q_f32(&a[1][0]), a2 = vld1q_f32(&a[2][0]);
  float32x4_t r0, r1, r2, t;
  if (guarded) {
    mtxn_acc g = mtxn_acc_init();
    g = mtxn_acc_add(g, a0); g = mtxn_acc_add(g, a1); g = mtxn_acc_add(g, a2);
    g = mtxn_acc_add(g, b0); g = mtxn_acc_add(g, b1); g = mtxn_acc_add(g, b2);
    if (!mtxn_acc_ok(g)) {
      return 0;
    }
  }
#define MTXN_ROW(r, ar) \
  t = vaddq_f32(vaddq_f32(vmulq_lane_f32(b2, vget_high_f32(ar), 0), zl), \
                vaddq_f32(vmulq_lane_f32(b0, vget_low_f32(ar), 0), vmulq_lane_f32(b1, vget_low_f32(ar), 1))); \
  r = vaddq_f32(t, vreinterpretq_f32_u32(vandq_u32(vreinterpretq_u32_f32(ar), m3)))
  MTXN_ROW(r0, a0);
  MTXN_ROW(r1, a1);
  MTXN_ROW(r2, a2);
#undef MTXN_ROW
  vst1q_f32(&out[0][0], r0);
  vst1q_f32(&out[1][0], r1);
  vst1q_f32(&out[2][0], r2);
  return 1;
}

static inline __attribute__((always_inline)) int mtxn_multvec_array_impl(
    const float (*m)[4], const Vec* srcBase, Vec* dstBase, u32 count, int has_trans, int guarded) {
  const float32x4_t m0 = vld1q_f32(&m[0][0]);
  const float32x4_t m1 = vld1q_f32(&m[1][0]);
  const float32x4_t m2 = vld1q_f32(&m[2][0]);
  float32x4x2_t t01;
  float32x2_t m2_lo, m2_hi;
  float32x4_t c0, c1, c2, c3;
  u32 i;
  if (guarded) {
    mtxn_acc g = mtxn_acc_init();
    g = mtxn_acc_add(g, m0);
    g = mtxn_acc_add(g, m1);
    g = mtxn_acc_add(g, m2);
    for (i = 0; i < count; i++) {
      const float32x4_t v = {srcBase[i].x, srcBase[i].y, srcBase[i].z, 0.0f};
      g = mtxn_acc_add(g, v);
    }
    if (!mtxn_acc_ok(g)) {
      return 0;
    }
  }
  t01 = vtrnq_f32(m0, m1);
  m2_lo = vget_low_f32(m2);
  m2_hi = vget_high_f32(m2);
  c0 = vcombine_f32(vget_low_f32(t01.val[0]), m2_lo);
  c1 = vcombine_f32(vget_low_f32(t01.val[1]), vdup_lane_f32(m2_lo, 1));
  c2 = vcombine_f32(vget_high_f32(t01.val[0]), m2_hi);
  c3 = has_trans ? vcombine_f32(vget_high_f32(t01.val[1]), vdup_lane_f32(m2_hi, 1)) : vdupq_n_f32(0.0f);
  for (i = 0; i < count; i++) {
    const float vx = srcBase[i].x, vy = srcBase[i].y, vz = srcBase[i].z;
    const float32x4_t s01 = vaddq_f32(vmulq_n_f32(c0, vx), vmulq_n_f32(c1, vy));
    const float32x4_t s012 = vaddq_f32(vmulq_n_f32(c2, vz), s01);
    const float32x4_t res = has_trans ? vaddq_f32(c3, s012) : s012;
    vst1_f32(&dstBase[i].x, vget_low_f32(res));
    vst1q_lane_f32(&dstBase[i].z, res, 2);
  }
  return 1;
}
#endif

#if MELEE_MTX_FAST >= 1 || defined(MELEE_MTX_BENCH)
#include <dolphin/mtx/GeoTypes.h>

static inline __attribute__((always_inline)) void mtxs_multvec(const float (*m)[4], const Vec* src, Vec* dst) {
  const float vx = src->x, vy = src->y, vz = src->z;
  dst->x = m[0][3] + ((m[0][2] * vz) + ((m[0][0] * vx) + (m[0][1] * vy)));
  dst->y = m[1][3] + ((m[1][2] * vz) + ((m[1][0] * vx) + (m[1][1] * vy)));
  dst->z = m[2][3] + ((m[2][2] * vz) + ((m[2][0] * vx) + (m[2][1] * vy)));
}

static inline __attribute__((always_inline)) void mtxs_multvec_sr(const float (*m)[4], const Vec* src, Vec* dst) {
  const float vx = src->x, vy = src->y, vz = src->z;
  dst->x = (m[0][2] * vz) + ((m[0][0] * vx) + (m[0][1] * vy));
  dst->y = (m[1][2] * vz) + ((m[1][0] * vx) + (m[1][1] * vy));
  dst->z = (m[2][2] * vz) + ((m[2][0] * vx) + (m[2][1] * vy));
}
/* Scalar concat with every input in a local first (all reads before all writes, so out may alias a or b). */
static inline __attribute__((always_inline)) void mtxs_concat(const float (*a)[4], const float (*b)[4], float (*m)[4]) {
  const float b00 = b[0][0], b01 = b[0][1], b02 = b[0][2], b03 = b[0][3];
  const float b10 = b[1][0], b11 = b[1][1], b12 = b[1][2], b13 = b[1][3];
  const float b20 = b[2][0], b21 = b[2][1], b22 = b[2][2], b23 = b[2][3];
  const float a00 = a[0][0], a01 = a[0][1], a02 = a[0][2], a03 = a[0][3];
  const float a10 = a[1][0], a11 = a[1][1], a12 = a[1][2], a13 = a[1][3];
  const float a20 = a[2][0], a21 = a[2][1], a22 = a[2][2], a23 = a[2][3];
  m[0][0] = 0 + a02 * b20 + ((a00 * b00) + (a01 * b10));
  m[0][1] = 0 + a02 * b21 + ((a00 * b01) + (a01 * b11));
  m[0][2] = 0 + a02 * b22 + ((a00 * b02) + (a01 * b12));
  m[0][3] = a03 + (a02 * b23 + (a00 * b03 + (a01 * b13)));
  m[1][0] = 0 + a12 * b20 + ((a10 * b00) + (a11 * b10));
  m[1][1] = 0 + a12 * b21 + ((a10 * b01) + (a11 * b11));
  m[1][2] = 0 + a12 * b22 + ((a10 * b02) + (a11 * b12));
  m[1][3] = a13 + (a12 * b23 + (a10 * b03 + (a11 * b13)));
  m[2][0] = 0 + a22 * b20 + ((a20 * b00) + (a21 * b10));
  m[2][1] = 0 + a22 * b21 + ((a20 * b01) + (a21 * b11));
  m[2][2] = 0 + a22 * b22 + ((a20 * b02) + (a21 * b12));
  m[2][3] = a23 + (a22 * b23 + (a20 * b03 + (a21 * b13)));
}
#endif
#endif
