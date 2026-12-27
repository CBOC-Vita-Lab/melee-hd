#ifndef SYSDOLPHIN_BASELIB_SPLINE_H
#define SYSDOLPHIN_BASELIB_SPLINE_H

#include <dat_macros.h>

#include <dolphin/mtx.h>

/* On-disc (reached from HSD_Joint.u.spline / stage data). */
typedef struct DISC_STRUCT HSD_Spline {
    /*  +0 */ u8 type;
    /*  +2 */ s16 numcv;
    /*  +4 */ f32 tension;
    DISC_PTR(DiscVec3) cv DAT_COUNT(numcv + 2 * (type != 0));
    /*  +C */ f32 totalLength;
    DISC_PTR(DiscF32) segLength DAT_COUNT(numcv);
    DISC_PTR(DiscF32) segPoly DAT_COUNT(numcv - 1); /* f32[numcv-1][5] */
} HSD_Spline;
DISC_ASSERT_SIZE(HSD_Spline, 0x18);

/* Cubic Hermite basis; inline so the keyframe evaluator in fobj.c needs no call. Same operations in the same order as before. */
static inline f32 splGetHelmite(f32 fterm, f32 time, f32 p0, f32 p1, f32 d0, f32 d1)
{
    f32 _1_T2 = time * time;
    f32 t2 = fterm * fterm;
    f32 t2_T = _1_T2 * fterm;
    f32 t3_T2 = t2 * (_1_T2 * time);
    f32 _2t3_T3 = 2.0f * t3_T2 * fterm;
    f32 _3t2_T2 = 3.0f * _1_T2 * t2;

    return (d1 * (t3_T2 - t2_T)) +
           ((d0 * (time + ((t3_T2 - t2_T) - t2_T))) + ((p0 * (1.0f + (_2t3_T3 - _3t2_T2))) + (p1 * (-_2t3_T3 + _3t2_T2))));
}
void splGetSplinePoint(Vec3*, HSD_Spline*, f32);
f32 splArcLengthGetParameter(HSD_Spline*, f32);
void splArcLengthPoint(Vec3*, HSD_Spline*, f32);

#endif
