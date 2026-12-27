/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Melee HD Vita AX mixer core: ADPCM/PCM decode, SRC interpolation, volume ramp and the stereo accumulate, with no OS, game or SDK dependency so
 * a host test (tests/vita_audio) can compile it as-is and compare it with the original mixer sample by sample.
 *
 * The arithmetic is the same as the first Vita mixer's (which in turn follows the decompiled behaviour of audio.c), operation for operation:
 *   value = ((prev + phase * (cur - prev)) * (1/32768)) * (volume / 32767)      (all float, evaluated in this order)
 *   mix[2i] += value * (vL / 32767),  mix[2i+1] += value * (vR / 32767)
 *   pcm = trunc(mix * 32767) saturated to s16
 * What changed is how it is computed, never what: ADPCM in 32-bit integers when the coefficients allow it (proven exact below, else the 64-bit
 * path), the volume division done only when the volume changes, the decode state in locals, and the accumulate / convert loops in NEON (separate
 * multiply and add, so each lane rounds exactly like the scalar code).  Build with -ffp-contract=off on hosts that have fused multiply-add. */
#ifndef MELEE_VITA_AUDIO_MIX_H
#define MELEE_VITA_AUDIO_MIX_H

#include <stdint.h>
#include <stddef.h>

#if defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(__aarch64__)
#include <arm_neon.h>
#define AMIX_NEON 1
#endif

#define AMIX_FRAME 160
#define AMIX_FMT_ADPCM 0
#define AMIX_FMT_PCM16 10
#define AMIX_FMT_PCM8 25

#define AMIX_INLINE static inline __attribute__((always_inline))

/* One voice as the mixer sees it for one frame.  The first group is read-only input, the second is stream state that the mixer advances and
 * the platform code writes back after the frame (audio.c, "snapshot and commit"). */
typedef struct AmixVoice {
    /* input */
    uint16_t format, loop_flag;
    uint32_t ratio;                 /* 16.16 */
    uint32_t vL, vR;                /* AXPBMIX levels, 0..65535 (the old mixer divides them by 32767) */
    uint32_t vAuxAL, vAuxAR, vAuxBL, vAuxBR;
    int16_t coef[16];               /* a[8][2], host order */
    uint16_t loop_pred_scale;
    int16_t loop_yn1, loop_yn2;
    uint32_t loop_address, end_address;
    int32_t delta;
    uint8_t safe32;                 /* every coefficient pair satisfies |a0| + |a1| <= 32000: the 32-bit ADPCM sum cannot overflow */
    /* state */
    int32_t volume;
    int16_t previous_sample, current_sample;
    uint32_t fraction;
    uint16_t predictor_scale;
    int32_t yn1, yn2;
    uint32_t current_address;       /* nibble address for ADPCM, sample address for PCM */
    uint16_t state;                 /* 0 once the voice has ended */
    /* decode cache, derived from predictor_scale */
    int32_t c0, c1, scale;
} AmixVoice;

/* Call after filling coef[]: decides whether the 32-bit ADPCM path is exact.
 * Worst case sum: |nibble * scale * 2048| <= 8 * 2^15 * 2^11 = 2^29, + 1024, + (|a0| + |a1|) * 2^15 (|yn| <= 2^15) <= 32000 * 32768 = 1.05e9;
 * 2^29 + 1024 + 1.05e9 < 2^31, so no s32 intermediate can overflow and the result equals the 64-bit sum. */
AMIX_INLINE void amix_prepare(AmixVoice* v)
{
    int i;
    v->safe32 = 1;
    for (i = 0; i < 8; ++i) {
        const int32_t a0 = v->coef[i * 2], a1 = v->coef[i * 2 + 1];
        const int32_t s = (a0 < 0 ? -a0 : a0) + (a1 < 0 ? -a1 : a1);
        if (s > 32000) v->safe32 = 0;
    }
}

AMIX_INLINE int16_t amix_clamp_s16(int64_t value)
{
    return value > 32767 ? 32767 : value < -32768 ? -32768 : (int16_t) value;
}

/* The decode state of one voice while a frame is mixed: plain scalars (no arrays), so the compiler keeps them in registers.  The coefficient
 * table stays in the AmixVoice. */
typedef struct AmixDec {
    uint32_t addr, end, loop;
    int32_t yn1, yn2, c0, c1, scale;
    uint16_t pred, state;
    int16_t prev, cur;
    uint32_t fraction;
} AmixDec;

AMIX_INLINE void amix_set_pred(AmixDec* d, const int16_t* coef, uint16_t pred)
{
    const uint32_t k = (pred >> 4) & 7u;
    d->pred = pred;
    d->c0 = coef[k * 2u];
    d->c1 = coef[k * 2u + 1u];
    d->scale = 1 << (pred & 15u);
}

/* Fetch the next source sample for format `fmt` (a compile-time constant at every call site, so each format gets its own loop).  `safe32` is
 * hoisted as a compile-time constant for ADPCM so the inner nibble loop has no per-sample 32/64 branch.  Returns 0 when the voice cannot continue:
 * address outside ARAM (also: no ARAM, which is aram_size 0), unknown format, or already ended. */
AMIX_INLINE int amix_pull(AmixDec* d, const AmixVoice* v, int fmt, int safe32, const uint8_t* aram, uint32_t aram_size, int16_t* output)
{
    if (d->state == 0) return 0;
    switch (fmt) {
    case AMIX_FMT_ADPCM: {
        uint32_t addr = d->addr;
        int32_t nibble;
        uint8_t byte;
        int16_t sample;
        if ((addr & 15u) == 0) {
            if ((addr >> 1) + 2u > aram_size) return 0;
            amix_set_pred(d, v->coef, aram[addr >> 1]);
            addr += 2u;
            d->addr = addr;
        }
        if ((addr >> 1) >= aram_size) return 0;
        byte = aram[addr >> 1];
        nibble = (addr & 1u) ? (int32_t) (byte & 15u) : (int32_t) (byte >> 4);
        if (nibble >= 8) nibble -= 16;
        if (safe32) {
            const int32_t decoded = (nibble * d->scale * 2048 + 1024 + d->c0 * d->yn1 + d->c1 * d->yn2) >> 11;
            sample = (int16_t) (decoded > 32767 ? 32767 : decoded < -32768 ? -32768 : decoded);
        } else {
            const int64_t decoded = (int64_t) nibble * d->scale * 2048 + 1024 +
                (int64_t) d->c0 * d->yn1 + (int64_t) d->c1 * d->yn2;
            sample = amix_clamp_s16(decoded >> 11);
        }
        d->yn2 = d->yn1;
        d->yn1 = sample;
        *output = sample;
        break;
    }
    case AMIX_FMT_PCM16: {
        const uint8_t* p;
        if (d->addr >= aram_size / 2u) return 0;
        p = aram + d->addr * 2u;
        *output = (int16_t) ((uint16_t) p[0] << 8 | p[1]);
        break;
    }
    case AMIX_FMT_PCM8:
        if (d->addr >= aram_size) return 0;
        *output = (int16_t) ((int8_t) aram[d->addr] * 256);
        break;
    default:
        return 0;
    }
    if (d->addr == d->end) {
        if (v->loop_flag != 0) {
            d->addr = d->loop;
            if (fmt == AMIX_FMT_ADPCM) {
                amix_set_pred(d, v->coef, v->loop_pred_scale);
                d->yn1 = v->loop_yn1;
                d->yn2 = v->loop_yn2;
            }
        } else {
            d->state = 0;
        }
    } else {
        ++d->addr;
    }
    return 1;
}

/* mix[2i] += value[i] * left; mix[2i+1] += value[i] * right */
AMIX_INLINE void amix_accumulate(float* mix, const float* value, uint32_t n, float left, float right)
{
    uint32_t i = 0;
#ifdef AMIX_NEON
    {
        const float32x4_t vl = vdupq_n_f32(left), vr = vdupq_n_f32(right);
        for (; i + 4u <= n; i += 4u) {
            const float32x4_t v = vld1q_f32(value + i);
            float32x4x2_t m = vld2q_f32(mix + i * 2u);
            m.val[0] = vaddq_f32(m.val[0], vmulq_f32(v, vl));
            m.val[1] = vaddq_f32(m.val[1], vmulq_f32(v, vr));
            vst2q_f32(mix + i * 2u, m);
        }
    }
#endif
    for (; i < n; ++i) {
        mix[i * 2u] += value[i] * left;
        mix[i * 2u + 1u] += value[i] * right;
    }
}

/* Aux sends (reverb / delay buses): the same value, scaled by the voice's aux levels into 32-bit sample buses (L at [0..159], R at [160..319]).
 * Same arithmetic as melee-pc's mixer: (long) (value * level * 32767). */
AMIX_INLINE void amix_send(long* bus, const float* value, uint32_t n, float left, float right)
{
    uint32_t i = 0;
#ifdef AMIX_NEON
    {
        /* (value * level) * 32767, two multiplies in the scalar code's order: folding level * 32767 into one factor rounds differently and put
         * the reverb send one unit off the scalar path on some samples (tests/vita_audio/neon_eq_test.c). */
        const float32x4_t vl = vdupq_n_f32(left), vr = vdupq_n_f32(right), k = vdupq_n_f32(32767.0f);
        for (; i + 4u <= n; i += 4u) {
            const float32x4_t v = vld1q_f32(value + i);
            const int32x4_t sl = vcvtq_s32_f32(vmulq_f32(vmulq_f32(v, vl), k));
            const int32x4_t sr = vcvtq_s32_f32(vmulq_f32(vmulq_f32(v, vr), k));
#if defined(__arm__)
            int32_t* bl = (int32_t*) (bus + i);
            int32_t* br = (int32_t*) (bus + AMIX_FRAME + i);
            vst1q_s32(bl, vaddq_s32(vld1q_s32(bl), sl));
            vst1q_s32(br, vaddq_s32(vld1q_s32(br), sr));
#else
            int64_t* bl = (int64_t*) (bus + i);
            int64_t* br = (int64_t*) (bus + AMIX_FRAME + i);
            vst1q_s64(bl, vaddq_s64(vld1q_s64(bl), vmovl_s32(vget_low_s32(sl))));
            vst1q_s64(bl + 2, vaddq_s64(vld1q_s64(bl + 2), vmovl_s32(vget_high_s32(sl))));
            vst1q_s64(br, vaddq_s64(vld1q_s64(br), vmovl_s32(vget_low_s32(sr))));
            vst1q_s64(br + 2, vaddq_s64(vld1q_s64(br + 2), vmovl_s32(vget_high_s32(sr))));
#endif
        }
    }
#endif
    for (; i < n; ++i) {
        bus[i] += (long) (value[i] * left * 32767.0f);
        bus[AMIX_FRAME + i] += (long) (value[i] * right * 32767.0f);
    }
}

/* Fast silent advance: advances ADPCM/PCM decode state and envelope volume identically to amix_run without any float interpolation. */
AMIX_INLINE void amix_advance_silent(AmixDec* d, const AmixVoice* v, int fmt, int safe32,
                                     const uint8_t* aram, uint32_t aram_size, int32_t* volume_io)
{
    const uint32_t ratio = v->ratio;
    const int32_t delta = v->delta;
    int32_t volume = *volume_io;
    uint32_t n;
    for (n = 0; n < AMIX_FRAME; ++n) {
        d->fraction += ratio;
        while (d->fraction >= 0x10000u) {
            int16_t decoded;
            if (!amix_pull(d, v, fmt, safe32, aram, aram_size, &decoded)) {
                d->state = 0;
                goto stopped;
            }
            d->prev = d->cur;
            d->cur = decoded;
            d->fraction -= 0x10000u;
        }
        volume += delta;
        if (volume < 0) volume = 0;
        else if (volume > 32767) volume = 32767;
    }
stopped:
    *volume_io = volume;
}

/* Resample one frame of the voice into value[] for format `fmt`; returns the number of samples produced (< AMIX_FRAME when the voice ended or
 * failed mid-frame, in which case d->state is 0).  Replaces per-sample float division with exact double-precision reciprocal multiply
 * (bit-identical to ((float)volume / 32767.0f) * (1.0f / 32768.0f) for all volume in 0..65535), and skips interpolation on zero-volume samples. */
AMIX_INLINE uint32_t amix_run(AmixDec* d, const AmixVoice* v, int fmt, int safe32,
                              const uint8_t* aram, uint32_t aram_size,
                              float* value, int32_t* volume_io)
{
    const uint32_t ratio = v->ratio;
    const int32_t delta = v->delta;
    int32_t volume = *volume_io;
    int32_t gain_volume = volume;
    float gain_value = (float) ((double) volume * (1.0 / (32768.0 * 32767.0)));
    uint32_t n;
    for (n = 0; n < AMIX_FRAME; ++n) {
        d->fraction += ratio;
        while (d->fraction >= 0x10000u) {
            int16_t decoded;
            if (!amix_pull(d, v, fmt, safe32, aram, aram_size, &decoded)) {
                d->state = 0;
                goto stopped;
            }
            d->prev = d->cur;
            d->cur = decoded;
            d->fraction -= 0x10000u;
        }
        if (volume == 0) {
            value[n] = 0.0f;
        } else {
            const float phase = d->fraction * (1.0f / 65536.0f);
            const float diff = (float) (d->cur - d->prev);
            if (volume != gain_volume) {
                gain_volume = volume;
                gain_value = (float) ((double) volume * (1.0 / (32768.0 * 32767.0)));
            }
            value[n] = ((float) d->prev + phase * diff) * gain_value;
        }
        volume += delta;
        if (volume < 0) volume = 0;
        else if (volume > 32767) volume = 32767;
    }
stopped:
    *volume_io = volume;
    return n;
}

/* Mix one voice into mix[320] (interleaved L/R floats).  aux_a / aux_b may be NULL; each is 2 * AMIX_FRAME longs.
 * Updates the state half of *v; returns with v->state == 0 when the voice ended. */
AMIX_INLINE void amix_mix_voice(AmixVoice* v, const uint8_t* aram, uint32_t aram_size, float* mix, long* aux_a, long* aux_b)
{
    float value[AMIX_FRAME];
    AmixDec d;
    int32_t volume = v->volume;
    const int has_main = (v->vL != 0u || v->vR != 0u);
    const int has_aux_a = (aux_a != NULL && (v->vAuxAL != 0u || v->vAuxAR != 0u));
    const int has_aux_b = (aux_b != NULL && (v->vAuxBL != 0u || v->vAuxBR != 0u));
    const int silent = (!has_main && !has_aux_a && !has_aux_b) || (volume == 0 && v->delta <= 0);
    uint32_t n;
    if (aram == NULL) aram_size = 0;
    d.addr = v->current_address; d.end = v->end_address; d.loop = v->loop_address;
    d.yn1 = v->yn1; d.yn2 = v->yn2; d.pred = v->predictor_scale; d.state = v->state;
    d.prev = v->previous_sample; d.cur = v->current_sample; d.fraction = v->fraction;
    amix_set_pred(&d, v->coef, v->predictor_scale);
    if (silent) {
        switch (v->format) {
        case AMIX_FMT_ADPCM:
            if (v->safe32) amix_advance_silent(&d, v, AMIX_FMT_ADPCM, 1, aram, aram_size, &volume);
            else amix_advance_silent(&d, v, AMIX_FMT_ADPCM, 0, aram, aram_size, &volume);
            break;
        case AMIX_FMT_PCM16: amix_advance_silent(&d, v, AMIX_FMT_PCM16, 1, aram, aram_size, &volume); break;
        case AMIX_FMT_PCM8:  amix_advance_silent(&d, v, AMIX_FMT_PCM8,  1, aram, aram_size, &volume); break;
        default:             amix_advance_silent(&d, v, -1,             1, aram, aram_size, &volume); break;
        }
        v->current_address = d.addr; v->yn1 = d.yn1; v->yn2 = d.yn2; v->predictor_scale = d.pred; v->state = d.state;
        v->previous_sample = d.prev; v->current_sample = d.cur; v->fraction = d.fraction; v->volume = volume;
        return;
    }
    switch (v->format) {
    case AMIX_FMT_ADPCM:
        n = v->safe32 ? amix_run(&d, v, AMIX_FMT_ADPCM, 1, aram, aram_size, value, &volume)
                      : amix_run(&d, v, AMIX_FMT_ADPCM, 0, aram, aram_size, value, &volume);
        break;
    case AMIX_FMT_PCM16: n = amix_run(&d, v, AMIX_FMT_PCM16, 1, aram, aram_size, value, &volume); break;
    case AMIX_FMT_PCM8:  n = amix_run(&d, v, AMIX_FMT_PCM8,  1, aram, aram_size, value, &volume); break;
    default:             n = amix_run(&d, v, -1,             1, aram, aram_size, value, &volume); break;
    }
    v->current_address = d.addr; v->yn1 = d.yn1; v->yn2 = d.yn2; v->predictor_scale = d.pred; v->state = d.state;
    v->previous_sample = d.prev; v->current_sample = d.cur; v->fraction = d.fraction; v->volume = volume;
    /* A voice with no L/R level adds exact zeros, which cannot change a PCM sample, so the accumulate is skipped (the decode above still runs:
     * ADPCM history and addresses must advance). */
    if (has_main) amix_accumulate(mix, value, n, v->vL / 32767.0f, v->vR / 32767.0f);
    if (has_aux_a) amix_send(aux_a, value, n, v->vAuxAL / 32767.0f, v->vAuxAR / 32767.0f);
    if (has_aux_b) amix_send(aux_b, value, n, v->vAuxBL / 32767.0f, v->vAuxBR / 32767.0f);
}

/* Float mix to 16-bit PCM: trunc(mix * 32767), saturated. */
AMIX_INLINE void amix_finalize(const float* mix, int16_t* output)
{
    uint32_t i = 0;
#ifdef AMIX_NEON
    {
        const float32x4_t k = vdupq_n_f32(32767.0f);
        for (; i + 8u <= AMIX_FRAME * 2u; i += 8u) {
            const int32x4_t lo = vcvtq_s32_f32(vmulq_f32(vld1q_f32(mix + i), k));
            const int32x4_t hi = vcvtq_s32_f32(vmulq_f32(vld1q_f32(mix + i + 4u), k));
            vst1q_s16(output + i, vcombine_s16(vqmovn_s32(lo), vqmovn_s32(hi)));
        }
    }
#endif
    for (; i < AMIX_FRAME * 2u; ++i) {
        const float value = mix[i] * 32767.0f;
        output[i] = value > 32767.0f ? 32767 : value < -32768.0f ? -32768 : (int16_t) value;
    }
}

#endif
