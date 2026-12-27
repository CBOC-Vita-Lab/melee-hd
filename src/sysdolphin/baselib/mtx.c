#include "mtx.h"

#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#ifdef __ARM_NEON
#include <arm_neon.h>
#endif

#include "debug.h"

#ifndef MELEE_FAST_SRT_TRIG
#if defined(__arm__)
#define MELEE_FAST_SRT_TRIG 1
#else
#define MELEE_FAST_SRT_TRIG 0
#endif
#endif

static inline bool hsd_fast_srt_trig_enabled(void)
{
    static int cached = -1;
    if (cached < 0) {
        const char* e = getenv("MELEE_FAST_SRT_TRIG");
        cached = (e != NULL && e[0] != '\0') ? (e[0] != '0')
                                             : MELEE_FAST_SRT_TRIG;
    }
    return cached != 0;
}

/* Deterministic single-precision sincos with shared Cody-Waite pi/4 reduction
 * and degree-7/8 minimax polynomials (max error < 2e-7 for |x| < 8192). */
static inline void hsd_sincosf(f32 x, f32* s, f32* c)
{
    const f32 DP1 = 0.78515625f;
    const f32 DP2 = 2.4187564849853515625e-4f;
    const f32 DP3 = 3.77489497744594108e-8f;
    u32 u;
    u32 ix;
    u32 orig_neg;
    f32 ax;
    f32 y;
    f32 xr;
    f32 z;
    f32 sp;
    f32 cp;
    f32 sv;
    f32 cv;
    int j;
    int q;
    int s_neg;
    int c_neg;

    memcpy(&u, &x, 4);
    orig_neg = u >> 31;
    ix = u & 0x7fffffffu;
    if (ix >= 0x46000000u) {
        *s = sinf(x);
        *c = cosf(x);
        return;
    }

    u = ix;
    memcpy(&ax, &u, 4);
    j = (int) (ax * 1.27323954473516f);
    j = (j + 1) & ~1;
    y = (f32) j;
    xr = ((ax - y * DP1) - y * DP2) - y * DP3;
    z = xr * xr;

    sp = ((-1.9515295891E-4f * z + 8.3321608736E-3f) * z -
          1.6666654611E-1f) *
             z * xr +
         xr;
    cp = ((2.443315711809948E-005f * z - 1.388731625493765E-003f) * z +
          4.166664568298827E-002f) *
                 z * z -
             0.5f * z +
         1.0f;

    q = (j >> 1) & 3;
    if (q & 1) {
        sv = cp;
        cv = sp;
    } else {
        sv = sp;
        cv = cp;
    }
    s_neg = ((q >> 1) & 1) ^ (int) orig_neg;
    c_neg = (q ^ (q >> 1)) & 1;
    *s = s_neg ? -sv : sv;
    *c = c_neg ? -cv : cv;
}

#define EPSILON 0.0000000001f
#define FLOAT_MIN 1.1754943E-38f

HSD_ObjAllocData HSD_Mtx_804C2310;
HSD_ObjAllocData HSD_Mtx_804C233C;

/// Calculates the determinant of the top 3x3 section of a 3x4 matrix
static inline f32 HSD_CalcDeterminantMatrix3x4(Mtx m)
{
    return m[0][0] * m[1][1] * m[2][2] + m[0][1] * m[1][2] * m[2][0] +
           m[0][2] * m[1][0] * m[2][1] - m[2][0] * m[1][1] * m[0][2] -
           m[1][0] * m[0][1] * m[2][2] - m[0][0] * m[2][1] * m[1][2];
}

void HSD_MtxInverse(Mtx src, Mtx dest)
{
    Mtx tempMatrix;
    Mtx* m;
    f32 det = HSD_CalcDeterminantMatrix3x4(src);

    if (fabsf_bitwise(det) < EPSILON) {
        MTXIdentity(dest);
        return;
    }

    if (src == dest) {
        MTXCopy(src, tempMatrix);
        m = &tempMatrix;
    } else {
        m = (Mtx*) src;
    }

    det = 1.0f / det;

    dest[0][0] = ((*m)[1][1] * (*m)[2][2] - (*m)[2][1] * (*m)[1][2]) * det;
    dest[0][1] = -((*m)[0][1] * (*m)[2][2] - (*m)[2][1] * (*m)[0][2]) * det;
    dest[0][2] = ((*m)[0][1] * (*m)[1][2] - (*m)[1][1] * (*m)[0][2]) * det;
    dest[1][0] = -((*m)[1][0] * (*m)[2][2] - (*m)[2][0] * (*m)[1][2]) * det;
    dest[1][1] = ((*m)[0][0] * (*m)[2][2] - (*m)[2][0] * (*m)[0][2]) * det;
    dest[1][2] = -((*m)[0][0] * (*m)[1][2] - (*m)[1][0] * (*m)[0][2]) * det;
    dest[2][0] = ((*m)[1][0] * (*m)[2][1] - (*m)[2][0] * (*m)[1][1]) * det;
    dest[2][1] = -((*m)[0][0] * (*m)[2][1] - (*m)[2][0] * (*m)[0][1]) * det;
    dest[2][2] = ((*m)[0][0] * (*m)[1][1] - (*m)[1][0] * (*m)[0][1]) * det;

    dest[0][3] = -(dest[0][2] * src[2][3] -
                   (-dest[0][0] * src[0][3] - dest[0][1] * src[1][3]));
    dest[1][3] = -(dest[1][2] * src[2][3] -
                   (-dest[1][0] * src[0][3] - dest[1][1] * src[1][3]));
    dest[2][3] = -(dest[2][2] * src[2][3] -
                   (-dest[2][0] * src[0][3] - dest[2][1] * src[1][3]));
}

void HSD_MtxInverseConcat(Mtx inv, Mtx src, Mtx dest)
{
    Mtx m;
    f32 det;
    f32 temp1;
    f32 temp2;
    f32 temp3;
    f32 temp4;
    f32 temp5;
    f32 temp6;
    f32 temp7;
    f32 temp8;
    f32 temp9;
    f32 temp10;
    f32 temp11;
    f32 temp12;
    f32 new_var; ///< @todo try to get rid of this

    det = HSD_CalcDeterminantMatrix3x4(inv);

    if (fabsf_bitwise(det) < EPSILON) {
        if (src != dest) {
            MTXCopy(src, dest);
        }
    } else {
        det = 1.0f / det;
        temp1 = ((inv[1][1] * inv[2][2]) - (inv[2][1] * inv[1][2])) * det;
        temp2 = (-((inv[0][1] * inv[2][2]) - (inv[2][1] * inv[0][2]))) * det;
        new_var = inv[1][1];
        temp3 = (-((inv[1][0] * inv[2][2]) - (inv[2][0] * inv[1][2]))) * det;
        temp7 = ((inv[0][1] * inv[1][2]) - (new_var * inv[0][2])) * det;
        temp4 = ((inv[0][0] * inv[2][2]) - (inv[2][0] * inv[0][2])) * det;
        temp8 = (-((inv[0][0] * inv[1][2]) - (inv[1][0] * inv[0][2]))) * det;
        temp5 = ((inv[1][0] * inv[2][1]) - (inv[2][0] * new_var)) * det;
        temp6 = (-((inv[0][0] * inv[2][1]) - (inv[2][0] * inv[0][1]))) * det;
        temp9 = ((inv[0][0] * inv[1][1]) - (inv[1][0] * inv[0][1])) * det;
        temp10 = -((temp7 * inv[2][3]) -
                   (((-temp1) * inv[0][3]) - (temp2 * inv[1][3])));
        temp11 = -((temp8 * inv[2][3]) -
                   (((-temp3) * inv[0][3]) - (temp4 * inv[1][3])));
        temp12 = -((temp9 * inv[2][3]) -
                   (((-temp5) * (new_var = inv[0][3])) - (temp6 * inv[1][3])));

        if (inv == dest || src == dest) {
            m[0][0] =
                temp7 * src[2][0] + (temp1 * src[0][0] + temp2 * src[1][0]);
            m[0][1] =
                temp7 * src[2][1] + (temp1 * src[0][1] + temp2 * src[1][1]);
            m[0][2] =
                temp7 * src[2][2] + (temp1 * src[0][2] + temp2 * src[1][2]);
            m[0][3] = temp7 * src[2][3] +
                      (temp1 * src[0][3] + temp2 * src[1][3]) + temp10;
            m[1][0] =
                temp8 * src[2][0] + (temp3 * src[0][0] + temp4 * src[1][0]);
            m[1][1] =
                temp8 * src[2][1] + (temp3 * src[0][1] + temp4 * src[1][1]);
            m[1][2] =
                temp8 * src[2][2] + (temp3 * src[0][2] + temp4 * src[1][2]);
            m[1][3] = temp8 * src[2][3] +
                      (temp3 * src[0][3] + temp4 * src[1][3]) + temp11;
            m[2][0] =
                temp9 * src[2][0] + (temp5 * src[0][0] + temp6 * src[1][0]);
            m[2][1] =
                temp9 * src[2][1] + (temp5 * src[0][1] + temp6 * src[1][1]);
            m[2][2] =
                temp9 * src[2][2] + (temp5 * src[0][2] + temp6 * src[1][2]);
            m[2][3] = temp9 * src[2][3] +
                      (temp5 * src[0][3] + temp6 * src[1][3]) + temp12;

            MTXCopy(m, dest);
        } else {
            dest[0][0] =
                temp7 * src[2][0] + (temp1 * src[0][0] + temp2 * src[1][0]);
            dest[0][1] =
                temp7 * src[2][1] + (temp1 * src[0][1] + temp2 * src[1][1]);
            dest[0][2] =
                temp7 * src[2][2] + (temp1 * src[0][2] + temp2 * src[1][2]);
            dest[0][3] = temp7 * src[2][3] +
                         (temp1 * src[0][3] + temp2 * src[1][3]) + temp10;
            dest[1][0] =
                temp8 * src[2][0] + (temp3 * src[0][0] + temp4 * src[1][0]);
            dest[1][1] =
                temp8 * src[2][1] + (temp3 * src[0][1] + temp4 * src[1][1]);
            dest[1][2] =
                temp8 * src[2][2] + (temp3 * src[0][2] + temp4 * src[1][2]);
            dest[1][3] = temp8 * src[2][3] +
                         (temp3 * src[0][3] + temp4 * src[1][3]) + temp11;
            dest[2][0] =
                temp9 * src[2][0] + (temp5 * src[0][0] + temp6 * src[1][0]);
            dest[2][1] =
                temp9 * src[2][1] + (temp5 * src[0][1] + temp6 * src[1][1]);
            dest[2][2] =
                temp9 * src[2][2] + (temp5 * src[0][2] + temp6 * src[1][2]);
            dest[2][3] = temp9 * src[2][3] +
                         (temp5 * src[0][3] + temp6 * src[1][3]) + temp12;
        }
    }
}

#ifdef __ARM_NEON
static inline float32x4_t hsd_neon_yzx(float32x4_t v)
{
    float32x2_t lo = vget_low_f32(v);
    float32x2_t hi = vget_high_f32(v);
    return vcombine_f32(vext_f32(lo, hi, 1), lo);
}
#endif

void HSD_MtxInverseTranspose(Mtx src, Mtx dest)
{
#ifdef __ARM_NEON
    const float32x4_t r0 = vld1q_f32(&src[0][0]);
    const float32x4_t r1 = vld1q_f32(&src[1][0]);
    const float32x4_t r2 = vld1q_f32(&src[2][0]);
    const float32x4_t r0_yzx = hsd_neon_yzx(r0);
    const float32x4_t r1_yzx = hsd_neon_yzx(r1);
    const float32x4_t r2_yzx = hsd_neon_yzx(r2);
    float32x4_t c0 =
        hsd_neon_yzx(vsubq_f32(vmulq_f32(r1, r2_yzx), vmulq_f32(r1_yzx, r2)));
    float32x4_t c1 =
        hsd_neon_yzx(vsubq_f32(vmulq_f32(r2, r0_yzx), vmulq_f32(r2_yzx, r0)));
    float32x4_t c2 =
        hsd_neon_yzx(vsubq_f32(vmulq_f32(r0, r1_yzx), vmulq_f32(r0_yzx, r1)));
    const float32x4_t prod = vmulq_f32(r0, c0);
    const f32 det = (vgetq_lane_f32(prod, 0) + vgetq_lane_f32(prod, 1)) +
                    vgetq_lane_f32(prod, 2);
    if (fabsf_bitwise(det) < EPSILON) {
        if (src != dest) {
            MTXCopy(src, dest);
        }
        return;
    } else {
        const f32 inv_det = 1.0f / det;
        const uint32x4_t mask3 = { 0xffffffffu, 0xffffffffu, 0xffffffffu, 0u };
        c0 = vreinterpretq_f32_u32(
            vandq_u32(vreinterpretq_u32_f32(vmulq_n_f32(c0, inv_det)), mask3));
        c1 = vreinterpretq_f32_u32(
            vandq_u32(vreinterpretq_u32_f32(vmulq_n_f32(c1, inv_det)), mask3));
        c2 = vreinterpretq_f32_u32(
            vandq_u32(vreinterpretq_u32_f32(vmulq_n_f32(c2, inv_det)), mask3));
        vst1q_f32(&dest[0][0], c0);
        vst1q_f32(&dest[1][0], c1);
        vst1q_f32(&dest[2][0], c2);
    }
#else
    Mtx* m;
    Mtx tempMatrix;
    f32 det = HSD_CalcDeterminantMatrix3x4(src);

    m = (Mtx*) src;

    if (fabsf_bitwise(det) < EPSILON) {
        if (*m != dest) {
            MTXCopy(*m, dest);
        }
    } else {
        if (*m == dest) {
            MTXCopy(*m, tempMatrix);
            m = &tempMatrix;
        }

        det = 1.0f / det;

        // This needs to be in a different order than in HSD_MtxInverse for
        // some reason
        dest[0][0] =
            (((*m)[1][1] * (*m)[2][2]) - ((*m)[2][1] * (*m)[1][2])) * det;
        dest[1][0] =
            -(((*m)[0][1] * (*m)[2][2]) - ((*m)[2][1] * (*m)[0][2])) * det;
        dest[2][0] =
            (((*m)[0][1] * (*m)[1][2]) - ((*m)[1][1] * (*m)[0][2])) * det;
        dest[0][1] =
            -(((*m)[1][0] * (*m)[2][2]) - ((*m)[2][0] * (*m)[1][2])) * det;
        dest[1][1] =
            (((*m)[0][0] * (*m)[2][2]) - ((*m)[2][0] * (*m)[0][2])) * det;
        dest[2][1] =
            -(((*m)[0][0] * (*m)[1][2]) - ((*m)[1][0] * (*m)[0][2])) * det;
        dest[0][2] =
            (((*m)[1][0] * (*m)[2][1]) - ((*m)[2][0] * (*m)[1][1])) * det;
        dest[1][2] =
            -(((*m)[0][0] * (*m)[2][1]) - ((*m)[2][0] * (*m)[0][1])) * det;
        dest[2][2] =
            (((*m)[0][0] * (*m)[1][1]) - ((*m)[1][0] * (*m)[0][1])) * det;
        dest[0][3] = 0;
        dest[1][3] = 0;
        dest[2][3] = 0;
    }
#endif
}

static inline f32 calcVal(f32 x, f32 y)
{
    if (fabsf_bitwise(x) <= FLOAT_MIN) {
        if (y >= 0) {
            return M_PI / 2;
        } else {
            return -M_PI / 2;
        }
    } else {
        return atan2f(y, x);
    }
}

void HSD_MtxGetRotation(Mtx m, Vec3* vec)
{
    f32 length0;
    f32 length1;
    f32 length2;
    f32 testVal_1;
    f32 val_01;

    length0 = sqrtf(m[0][0] * m[0][0] + m[1][0] * m[1][0] + m[2][0] * m[2][0]);
    if (!(length0 < FLOAT_MIN)) {
        length1 =
            sqrtf(m[0][1] * m[0][1] + m[1][1] * m[1][1] + m[2][1] * m[2][1]);
        if (!(length1 < FLOAT_MIN)) {
            length2 = sqrtf(m[0][2] * m[0][2] + m[1][2] * m[1][2] +
                            m[2][2] * m[2][2]);
            if (!(length2 < FLOAT_MIN)) {
                testVal_1 = -m[2][0];
                testVal_1 /= length0;

                if (testVal_1 >= 1.0f) {
                    val_01 = M_PI / 2;
                } else if (testVal_1 <= -1) {
                    val_01 = -M_PI / 2;
                } else {
                    val_01 = asinf(testVal_1);
                }

                vec->y = val_01;

                if (cosf(vec->y) >= FLOAT_MIN) {
                    f32 testVal_2_pre = m[2][2] / length2;
                    f32 testVal_3_pre = m[2][1] / length1;

                    vec->x = calcVal(testVal_2_pre, testVal_3_pre);
                    vec->z = calcVal(m[0][0], m[1][0]);
                    return;
                }

                vec->x = calcVal(m[1][1], m[0][1]);
                vec->z = 0;
                return;
            }
        }
    }

    vec->x = 0;
    vec->y = 0;
    vec->z = 0;
}

/// These parameters may not be right
void HSD_MtxGetTranslate(Mtx mat, Vec3* vec)
{
    vec->x = mat[0][3];
    vec->y = mat[1][3];
    vec->z = mat[2][3];
}

void HSD_MtxGetScale(Mtx arg0, Vec3* arg1)
{
    f64 scale;

    u8 _[8];

    Vec3 vec1;
    Vec3 vec2;
    Vec3 vec3;
    Vec3 vec4;

    vec1.x = arg0[0][0];
    vec1.y = arg0[1][0];
    vec1.z = arg0[2][0];

    arg1->x = VECMag(&vec1);
    VECNormalize(&vec1, &vec1);

    vec2.x = arg0[0][1];
    vec2.y = arg0[1][1];
    vec2.z = arg0[2][1];

    VECScale(&vec1, &vec4, VECDotProduct(&vec1, &vec2));
    VECSubtract(&vec2, &vec4, &vec2);
    arg1->y = VECMag(&vec2);
    VECNormalize(&vec2, &vec2);

    vec3.x = arg0[0][2];
    vec3.y = arg0[1][2];
    vec3.z = arg0[2][2];

    VECScale(&vec2, &vec4, VECDotProduct(&vec2, &vec3));
    VECSubtract(&vec3, &vec4, &vec3);
    VECScale(&vec1, &vec4, VECDotProduct(&vec1, &vec3));
    VECSubtract(&vec3, &vec4, &vec3);
    arg1->z = VECMag(&vec3);
    VECNormalize(&vec3, &vec3);
    VECCrossProduct(&vec2, &vec3, &vec4);

    if (VECDotProduct(&vec1, &vec4) < 0.0) {
        scale = -1.0;
        arg1->x *= scale;
        arg1->y *= scale;
        arg1->z *= scale;
    }
}

void HSD_MkRotationMtx(Mtx arg0, Vec3* arg1)
{
    f32 sinX;
    f32 cosX;
    f32 sinY;
    f32 cosY;
    f32 sinZ;
    f32 cosZ;
    f32 temp1;
    f32 temp2;

    /* sinf/cosf, not hsd_sincosf: simulation callers (DamageIce, lb_020A) read this. */
    sinX = sinf(arg1->x);
    cosX = cosf(arg1->x);
    sinY = sinf(arg1->y);
    cosY = cosf(arg1->y);
    sinZ = sinf(arg1->z);
    cosZ = cosf(arg1->z);

    temp1 = sinX * sinY;
    arg0[0][0] = cosY * cosZ;
    arg0[1][0] = cosY * sinZ;
    arg0[2][0] = -sinY;
    temp2 = cosX * sinY;
    arg0[0][1] = (cosZ * temp1) - (cosX * sinZ);
    arg0[1][1] = (sinZ * temp1) + (cosX * cosZ);
    arg0[2][1] = sinX * cosY;
    arg0[0][2] = (cosZ * temp2) + (sinX * sinZ);
    arg0[1][2] = (sinZ * temp2) - (sinX * cosZ);
    arg0[2][2] = cosX * cosY;
    arg0[0][3] = 0;
    arg0[1][3] = 0;
    arg0[2][3] = 0;
}

void HSD_MtxQuat(Mtx arg0, Quaternion* arg1)
{
    MTXQuat(arg0, arg1);
}

void HSD_MtxSRT(Mtx m, Vec3* vec1, Vec3* vec2, Vec3* vec3, Vec3* vec4)
{
    f32 vec1x_2;
    f32 vec1y_2;
    f32 vec1z_2;
    f32 vec1x_1;
    f32 vec1y_1;
    f32 vec1z_1;
    f32 vec1x;
    f32 vec1y;
    f32 vec1z;

    f32 sinX;
    f32 cosX;
    f32 sinY;
    f32 cosY;
    f32 sinZ;
    f32 cosZ;

    if (hsd_fast_srt_trig_enabled()) {
        hsd_sincosf(vec2->x, &sinX, &cosX);
        hsd_sincosf(vec2->y, &sinY, &cosY);
        hsd_sincosf(vec2->z, &sinZ, &cosZ);
    } else {
        sinX = sinf(vec2->x);
        cosX = cosf(vec2->x);
        sinY = sinf(vec2->y);
        cosY = cosf(vec2->y);
        sinZ = sinf(vec2->z);
        cosZ = cosf(vec2->z);
    }

    vec1x_2 = vec1x_1 = vec1x = vec1->x;
    vec1y_2 = vec1y_1 = vec1y = vec1->y;
    vec1z_2 = vec1z_1 = vec1z = vec1->z;

    if (vec4 != NULL) {
        f32 temp1 = 1.0 / vec4->x;
        f32 temp2 = 1.0 / vec4->y;
        f32 temp3 = 1.0 / vec4->z;

        vec1y_2 *= vec4->y * temp1;
        vec1z_2 *= vec4->z * temp1;
        vec1x_1 *= vec4->x * temp2;
        vec1z_1 *= vec4->z * temp2;
        vec1x *= vec4->x * temp3;
        vec1y *= vec4->y * temp3;
    }

    m[0][0] = cosZ * (vec1x_2 * cosY);
    m[1][0] = sinZ * (vec1x_1 * cosY);
    m[2][0] = -vec1x * sinY;
    m[0][1] = vec1y_2 * ((cosZ * (sinX * sinY)) - (cosX * sinZ));
    m[1][1] = vec1y_1 * ((sinZ * (sinX * sinY)) + (cosX * cosZ));
    m[2][1] = cosY * (vec1y * sinX);
    m[0][2] = vec1z_2 * ((cosZ * (cosX * sinY)) + (sinX * sinZ));
    m[1][2] = vec1z_1 * ((sinZ * (cosX * sinY)) - (sinX * cosZ));
    m[2][2] = cosY * (vec1z * cosX);
    m[0][3] = vec3->x;
    m[1][3] = vec3->y;
    m[2][3] = vec3->z;
}

void HSD_MtxSRTQuat(Mtx arg0, Vec3* arg1, Quaternion* arg2, Vec3* arg3,
                    Vec3* arg4)
{
    /* The closed form of the original scale * [parent scale] * quat * inverse
     * parent scale * translate chain.  The chain's "0 + product" terms never
     * leave a -0, so every element adds +0.0f: atan2 and friends in the
     * simulation tell -0 and +0 apart. */
    const f32 qx = arg2->x;
    const f32 qy = arg2->y;
    const f32 qz = arg2->z;
    const f32 qw = arg2->w;
    const f32 s =
        2.0f / ((qw * qw) + ((qz * qz) + ((qx * qx) + (qy * qy))));
    const f32 xs = qx * s;
    const f32 ys = qy * s;
    const f32 zs = qz * s;
    const f32 wx = qw * xs;
    const f32 wy = qw * ys;
    const f32 wz = qw * zs;
    const f32 xx = qx * xs;
    const f32 xy = qx * ys;
    const f32 xz = qx * zs;
    const f32 yy = qy * ys;
    const f32 yz = qy * zs;
    const f32 zz = qz * zs;
    const f32 r00 = 1.0f - (yy + zz);
    const f32 r01 = xy - wz;
    const f32 r02 = xz + wy;
    const f32 r10 = xy + wz;
    const f32 r11 = 1.0f - (xx + zz);
    const f32 r12 = yz - wx;
    const f32 r20 = xz - wy;
    const f32 r21 = yz + wx;
    const f32 r22 = 1.0f - (xx + yy);
    const f32 tx = arg3->x + 0.0f;
    const f32 ty = arg3->y + 0.0f;
    const f32 tz = arg3->z + 0.0f;

    if (arg4 == NULL) {
        const f32 sx = arg1->x;
        const f32 sy = arg1->y;
        const f32 sz = arg1->z;
        arg0[0][0] = r00 * sx + 0.0f;
        arg0[0][1] = r01 * sy + 0.0f;
        arg0[0][2] = r02 * sz + 0.0f;
        arg0[0][3] = tx;
        arg0[1][0] = r10 * sx + 0.0f;
        arg0[1][1] = r11 * sy + 0.0f;
        arg0[1][2] = r12 * sz + 0.0f;
        arg0[1][3] = ty;
        arg0[2][0] = r20 * sx + 0.0f;
        arg0[2][1] = r21 * sy + 0.0f;
        arg0[2][2] = r22 * sz + 0.0f;
        arg0[2][3] = tz;
    } else {
        const f32 sx = arg4->x * arg1->x;
        const f32 sy = arg4->y * arg1->y;
        const f32 sz = arg4->z * arg1->z;
        const f32 inv_px = (f32) (1.0 / arg4->x);
        const f32 inv_py = (f32) (1.0 / arg4->y);
        const f32 inv_pz = (f32) (1.0 / arg4->z);
        arg0[0][0] = inv_px * (r00 * sx) + 0.0f;
        arg0[0][1] = inv_px * (r01 * sy) + 0.0f;
        arg0[0][2] = inv_px * (r02 * sz) + 0.0f;
        arg0[0][3] = tx;
        arg0[1][0] = inv_py * (r10 * sx) + 0.0f;
        arg0[1][1] = inv_py * (r11 * sy) + 0.0f;
        arg0[1][2] = inv_py * (r12 * sz) + 0.0f;
        arg0[1][3] = ty;
        arg0[2][0] = inv_pz * (r20 * sx) + 0.0f;
        arg0[2][1] = inv_pz * (r21 * sy) + 0.0f;
        arg0[2][2] = inv_pz * (r22 * sz) + 0.0f;
        arg0[2][3] = tz;
    }
}

/// might be a fakematch?
void HSD_MtxScaledAdd(Mtx arg0, Mtx arg1, Mtx arg2, f32 arg3)
{
#ifdef __ARM_NEON
    const float32x4_t a0_0 = vld1q_f32(&arg0[0][0]);
    const float32x4_t a0_1 = vld1q_f32(&arg0[1][0]);
    const float32x4_t a0_2 = vld1q_f32(&arg0[2][0]);
    const float32x4_t a1_0 = vld1q_f32(&arg1[0][0]);
    const float32x4_t a1_1 = vld1q_f32(&arg1[1][0]);
    const float32x4_t a1_2 = vld1q_f32(&arg1[2][0]);
    const float32x4_t r0 = vmlaq_n_f32(a1_0, a0_0, arg3);
    const float32x4_t r1 = vmlaq_n_f32(a1_1, a0_1, arg3);
    const float32x4_t r2 = vmlaq_n_f32(a1_2, a0_2, arg3);
    vst1q_f32(&arg2[0][0], r0);
    vst1q_f32(&arg2[1][0], r1);
    vst1q_f32(&arg2[2][0], r2);
#else
    f32* arr0 = (&arg0[0][0]);
    f32* arr1 = (&arg1[0][0]);
    f32* arr2 = (&arg2[0][0]);

    *arr2++ = *arr1++ + (arg3 * *arr0++);
    *arr2++ = *arr1++ + (arg3 * *arr0++);
    *arr2++ = *arr1++ + (arg3 * *arr0++);
    *arr2++ = *arr1++ + (arg3 * *arr0++);

    *arr2++ = *arr1++ + (arg3 * *arr0++);
    *arr2++ = *arr1++ + (arg3 * *arr0++);
    *arr2++ = *arr1++ + (arg3 * *arr0++);
    *arr2++ = *arr1++ + (arg3 * *arr0++);

    *arr2++ = *arr1++ + (arg3 * *arr0++);
    *arr2++ = *arr1++ + (arg3 * *arr0++);
    *arr2++ = *arr1++ + (arg3 * *arr0++);
    *arr2++ = *arr1++ + (arg3 * *arr0++);
#endif
}

void* HSD_VecAlloc(void)
{
    void* vec = HSD_ObjAlloc(&HSD_Mtx_804C2310);

    HSD_ASSERT(0x335, vec);

    return vec;
}

void HSD_VecFree(void* arg0)
{
    if (arg0 != NULL) {
        HSD_ObjFree(&HSD_Mtx_804C2310, arg0);
    }
}

void* HSD_MtxAlloc(void)
{
    void* mtx;

    mtx = HSD_ObjAlloc(&HSD_Mtx_804C233C);
    HSD_ASSERT(0x354, mtx);
    return mtx;
}

void HSD_MtxFree(void* arg0)
{
    if (arg0 != NULL) {
        HSD_ObjFree(&HSD_Mtx_804C233C, arg0);
    }
}

HSD_ObjAllocData* HSD_VecGetAllocData(void)
{
    return &HSD_Mtx_804C2310;
}

void HSD_VecInitAllocData(void)
{
    HSD_ObjAllocInit(HSD_VecGetAllocData(), sizeof(Vec), 4);
}

HSD_ObjAllocData* HSD_MtxGetAllocData(void)
{
    return &HSD_Mtx_804C233C;
}

void HSD_MtxInitAllocData(void)
{
    HSD_ObjAllocInit(HSD_MtxGetAllocData(), sizeof(Mtx), 4);
}
