/* SPDX-License-Identifier: GPL-3.0-or-later */
/* AXFX effects for the Vita mixer: the reverb on aux A and the delay on aux B that Melee selects (lbaudio_ax.c / HSD_AudioSetAuxType), run on
 * the L/R buses the voices send into.  The algorithm is melee-pc's (4ffec80 and the work before it): a Schroeder reverberator (3 combs with a
 * damping one-pole + 3 all-passes per channel, sized for 32 kHz) over our own heap lines, and a one-line-per-channel delay.  It is not the
 * GameCube DSP's network, as melee-pc's isn't: the SDK reverb's exact topology is not reproduced.
 *
 * Threading: vfx_reverb_run / vfx_delay_run execute under s_fx_lock (the mixer's lock-free step or the game's top-up).
 * Allocations / frees (vfx_reverb_prepare, vfx_reverb_free, vfx_delay_prepare, vfx_delay_free_bufs) run OUTSIDE locks;
 * only the pointer swap / detach runs under AX_LOCKED(FX_LOCKED(...)) so heap operations never block audio-mix. */
#ifndef MELEE_VITA_AUDIO_FX_H
#define MELEE_VITA_AUDIO_FX_H

#include <dolphin/axfx.h>
#include <math.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(__ARM_NEON) || defined(__ARM_NEON__) || defined(__aarch64__)
#include <arm_neon.h>
#define VFX_NEON 1
#endif

#define VFX_RATE 32000
#define VFX_FRAME 160
#define VFX_CHANNELS 2

/* Our own reverb state (the SDK structs' work areas are laid out for the DSP library's 9 / 6 lines; keeping ours apart lets Hi and Std share it). */
typedef struct VfxLine { float* buf; long length; long pos; } VfxLine;
typedef struct VfxReverb {
    const void* owner;                      /* the AXFX_REVERB* this state belongs to; NULL when free */
    VfxLine comb[VFX_CHANNELS][3];
    VfxLine allpass[VFX_CHANNELS][3];
    float comb_coef[VFX_CHANNELS][3];
    float lp[VFX_CHANNELS][3];
    float allpass_coeff, level, damping, crosstalk;
    int ready;
} VfxReverb;

static const long vfx_comb_len[VFX_CHANNELS][3] = { { 1789, 1999, 2333 }, { 1847, 2063, 2399 } };
static const long vfx_allpass_len[VFX_CHANNELS][3] = { { 433, 149, 53 }, { 449, 157, 59 } };

#define VFX_POOL 4
static VfxReverb s_vfx_pool[VFX_POOL];

static VfxReverb* vfx_find(const void* owner, int claim)
{
    int i;
    if (owner == NULL) return NULL;
    for (i = 0; i < VFX_POOL; ++i) if (s_vfx_pool[i].owner == owner) return &s_vfx_pool[i];
    if (!claim) return NULL;
    for (i = 0; i < VFX_POOL; ++i)
        if (s_vfx_pool[i].owner == NULL) { s_vfx_pool[i].owner = owner; return &s_vfx_pool[i]; }
    return NULL;
}

static void vfx_reverb_free(VfxReverb* r)
{
    int c, k;
    for (c = 0; c < VFX_CHANNELS; ++c)
        for (k = 0; k < 3; ++k) {
            free(r->comb[c][k].buf);
            free(r->allpass[c][k].buf);
        }
    memset(r, 0, sizeof(*r));
}

static int vfx_line_alloc(VfxLine* l, long length)
{
    l->buf = (float*) calloc((size_t) length, sizeof(float));
    l->length = length;
    l->pos = 0;
    return l->buf != NULL;
}

static int vfx_reverb_prepare(VfxReverb* r, const void* owner, float coloration, float mix, float time, float damping, float crosstalk)
{
    int c, k;
    memset(r, 0, sizeof(*r));
    r->owner = owner;
    for (c = 0; c < VFX_CHANNELS; ++c)
        for (k = 0; k < 3; ++k)
            if (!vfx_line_alloc(&r->comb[c][k], vfx_comb_len[c][k]) || !vfx_line_alloc(&r->allpass[c][k], vfx_allpass_len[c][k])) {
                vfx_reverb_free(r);
                return 0;
            }
    if (time < 0.01f) time = 0.01f;
    for (c = 0; c < VFX_CHANNELS; ++c)
        for (k = 0; k < 3; ++k)
            r->comb_coef[c][k] = powf(10.0f, -3.0f * (float) vfx_comb_len[c][k] / (time * VFX_RATE));   /* -60 dB after `time` seconds */
    r->allpass_coeff = coloration;
    r->level = mix;
    r->damping = damping;
    r->crosstalk = crosstalk;
    r->owner = owner;
    r->ready = 1;
    return 1;
}

static void vfx_reverb_swap(VfxReverb* slot, const VfxReverb* next, VfxReverb* old_out)
{
    if (old_out != NULL) *old_out = *slot;
    *slot = *next;
}

static void vfx_reverb_detach(VfxReverb* slot, VfxReverb* old_out)
{
    if (old_out != NULL) *old_out = *slot;
    memset(slot, 0, sizeof(*slot));
}

static int vfx_reverb_init(VfxReverb* r, float coloration, float mix, float time, float damping, float crosstalk)
{
    const void* owner = r->owner;
    VfxReverb next;
    vfx_reverb_free(r);
    if (!vfx_reverb_prepare(&next, owner, coloration, mix, time, damping, crosstalk))
        return 0;
    *r = next;
    return 1;
}

static void vfx_reverb_comb_ch(VfxReverb* r, float* __restrict__ in_ch, int c, float damp, float om_damp)
{
    float* const b0 = r->comb[c][0].buf; const long len0 = r->comb[c][0].length; long pos0 = r->comb[c][0].pos;
    float* const b1 = r->comb[c][1].buf; const long len1 = r->comb[c][1].length; long pos1 = r->comb[c][1].pos;
    float* const b2 = r->comb[c][2].buf; const long len2 = r->comb[c][2].length; long pos2 = r->comb[c][2].pos;
    const float c0 = r->comb_coef[c][0], c1 = r->comb_coef[c][1], c2 = r->comb_coef[c][2];
    const float one_third = 1.0f / 3.0f;
    float lp0 = r->lp[c][0], lp1 = r->lp[c][1], lp2 = r->lp[c][2];
    long rem = VFX_FRAME, off = 0;
    while (rem > 0) {
        const long r0 = len0 - pos0, r1 = len1 - pos1, r2 = len2 - pos2;
        long m = rem, j;
        float* __restrict__ p0 = b0 + pos0;
        float* __restrict__ p1 = b1 + pos1;
        float* __restrict__ p2 = b2 + pos2;
        float* __restrict__ py = in_ch + off;
        if (r0 < m) m = r0;
        if (r1 < m) m = r1;
        if (r2 < m) m = r2;
        for (j = 0; j < m; ++j) {
            const float x_in = py[j];
            const float out0 = p0[j];
            const float out1 = p1[j];
            const float out2 = p2[j];
            lp0 = out0 * om_damp + lp0 * damp;
            p0[j] = x_in + lp0 * c0;
            lp1 = out1 * om_damp + lp1 * damp;
            p1[j] = x_in + lp1 * c1;
            lp2 = out2 * om_damp + lp2 * damp;
            p2[j] = x_in + lp2 * c2;
            py[j] = (out0 + out1 + out2) * one_third;
        }
        pos0 += m; if (pos0 >= len0) pos0 = 0;
        pos1 += m; if (pos1 >= len1) pos1 = 0;
        pos2 += m; if (pos2 >= len2) pos2 = 0;
        off += m;
        rem -= m;
    }
    r->comb[c][0].pos = pos0;
    r->comb[c][1].pos = pos1;
    r->comb[c][2].pos = pos2;
    r->lp[c][0] = lp0;
    r->lp[c][1] = lp1;
    r->lp[c][2] = lp2;
}

static void vfx_reverb_allpass_ch(VfxReverb* r, const float* __restrict__ in_ch, long* __restrict__ ch, int c, float ap, float wet)
{
    float* const ab0 = r->allpass[c][0].buf; const long al0 = r->allpass[c][0].length; long ap0 = r->allpass[c][0].pos;
    float* const ab1 = r->allpass[c][1].buf; const long al1 = r->allpass[c][1].length; long ap1 = r->allpass[c][1].pos;
    float* const ab2 = r->allpass[c][2].buf; const long al2 = r->allpass[c][2].length; long ap2 = r->allpass[c][2].pos;
#ifdef VFX_NEON
    const float32x4_t v_ap = vdupq_n_f32(ap);
    const float32x4_t v_wet = vdupq_n_f32(wet);
#endif
    long rem = VFX_FRAME, off = 0;
    while (rem > 0) {
        const long r0 = al0 - ap0, r1 = al1 - ap1, r2 = al2 - ap2;
        long m = rem, j = 0;
        float* __restrict__ p0 = ab0 + ap0;
        float* __restrict__ p1 = ab1 + ap1;
        float* __restrict__ p2 = ab2 + ap2;
        const float* __restrict__ py = in_ch + off;
        long* __restrict__ pch = ch + off;
        if (r0 < m) m = r0;
        if (r1 < m) m = r1;
        if (r2 < m) m = r2;
#ifdef VFX_NEON
        for (; j + 4 <= m; j += 4) {
            const float32x4_t out0 = vld1q_f32(p0 + j);
            const float32x4_t out1 = vld1q_f32(p1 + j);
            const float32x4_t out2 = vld1q_f32(p2 + j);
            float32x4_t y = vld1q_f32(py + j);
            float32x4_t v = vaddq_f32(y, vmulq_f32(v_ap, out0));
            vst1q_f32(p0 + j, v);
            y = vsubq_f32(out0, vmulq_f32(v_ap, v));
            v = vaddq_f32(y, vmulq_f32(v_ap, out1));
            vst1q_f32(p1 + j, v);
            y = vsubq_f32(out1, vmulq_f32(v_ap, v));
            v = vaddq_f32(y, vmulq_f32(v_ap, out2));
            vst1q_f32(p2 + j, v);
            y = vsubq_f32(out2, vmulq_f32(v_ap, v));
#if __SIZEOF_LONG__ == 4
            vst1q_s32((int32_t*) (pch + j), vcvtq_s32_f32(vmulq_f32(y, v_wet)));
#else
            {
                int32_t tmp[4];
                vst1q_s32(tmp, vcvtq_s32_f32(vmulq_f32(y, v_wet)));
                pch[j] = tmp[0]; pch[j + 1] = tmp[1]; pch[j + 2] = tmp[2]; pch[j + 3] = tmp[3];
            }
#endif
        }
#endif
        for (; j < m; ++j) {
            const float out0 = p0[j];
            const float out1 = p1[j];
            const float out2 = p2[j];
            float y = py[j];
            float v = y + ap * out0;
            p0[j] = v;
            y = out0 - ap * v;
            v = y + ap * out1;
            p1[j] = v;
            y = out1 - ap * v;
            v = y + ap * out2;
            p2[j] = v;
            y = out2 - ap * v;
            pch[j] = (long) (y * wet);
        }
        ap0 += m; if (ap0 >= al0) ap0 = 0;
        ap1 += m; if (ap1 >= al1) ap1 = 0;
        ap2 += m; if (ap2 >= al2) ap2 = 0;
        off += m;
        rem -= m;
    }
    r->allpass[c][0].pos = ap0;
    r->allpass[c][1].pos = ap1;
    r->allpass[c][2].pos = ap2;
}

static void vfx_reverb_run(VfxReverb* r, long* left, long* right)
{
    long* chan[VFX_CHANNELS];
    float in[VFX_CHANNELS][VFX_FRAME] __attribute__((aligned(16)));
    const float ap = r->allpass_coeff, wet = r->level, xtalk = r->crosstalk;
    float damp = r->damping, om_damp;
    int c, i;
    chan[0] = left; chan[1] = right;
    if (!r->ready) return;
    if (damp < 0.0f) damp = 0.0f; else if (damp > 0.95f) damp = 0.95f;
    om_damp = 1.0f - damp;
#if defined(VFX_NEON) && (__SIZEOF_LONG__ == 4)
    if (xtalk > 0.0f) {
        const float32x4_t vx = vdupq_n_f32(xtalk);
        for (i = 0; i < VFX_FRAME; i += 4) {
            const float32x4_t fl = vcvtq_f32_s32(vld1q_s32((const int32_t*) (left + i)));
            const float32x4_t fr = vcvtq_f32_s32(vld1q_s32((const int32_t*) (right + i)));
            vst1q_f32(in[0] + i, vaddq_f32(fl, vmulq_f32(vx, fr)));
            vst1q_f32(in[1] + i, vaddq_f32(fr, vmulq_f32(vx, fl)));
        }
    } else {
        for (i = 0; i < VFX_FRAME; i += 4) {
            vst1q_f32(in[0] + i, vcvtq_f32_s32(vld1q_s32((const int32_t*) (left + i))));
            vst1q_f32(in[1] + i, vcvtq_f32_s32(vld1q_s32((const int32_t*) (right + i))));
        }
    }
#else
    if (xtalk > 0.0f) {
        for (i = 0; i < VFX_FRAME; ++i) {
            const float l = (float) left[i];
            const float rr = (float) right[i];
            in[0][i] = l + xtalk * rr;
            in[1][i] = rr + xtalk * l;
        }
    } else {
        for (i = 0; i < VFX_FRAME; ++i) {
            in[0][i] = (float) left[i];
            in[1][i] = (float) right[i];
        }
    }
#endif
    for (c = 0; c < VFX_CHANNELS; ++c) {
        vfx_reverb_comb_ch(r, in[c], c, damp, om_damp);
        vfx_reverb_allpass_ch(r, in[c], chan[c], c, ap, wet);
    }
}

/* ---- delay (aux B): one circular line per channel; delay[] in ms, feedback[] / output[] in percent ---- */
typedef struct VfxDelayBufs {
    long* lines[3];
    uint32_t sizes[3];
} VfxDelayBufs;

static void vfx_delay_free_bufs(VfxDelayBufs* bufs)
{
    int i;
    if (bufs == NULL) return;
    for (i = 0; i < 3; ++i) {
        free(bufs->lines[i]);
        bufs->lines[i] = NULL;
        bufs->sizes[i] = 0;
    }
}

static int vfx_delay_prepare(const struct AXFX_DELAY* d, VfxDelayBufs* bufs)
{
    int i;
    memset(bufs, 0, sizeof(*bufs));
    for (i = 0; i < VFX_CHANNELS; ++i) {
        uint32_t n = d->delay[i] * (VFX_RATE / 1000u);
        if (n == 0) n = 1;
        bufs->lines[i] = (long*) calloc(n, sizeof(long));
        if (bufs->lines[i] == NULL) {
            vfx_delay_free_bufs(bufs);
            return 0;
        }
        bufs->sizes[i] = n;
    }
    return 1;
}

static void vfx_delay_install(struct AXFX_DELAY* d, const VfxDelayBufs* next, VfxDelayBufs* old_out)
{
    long** lines[3];
    int i;
    lines[0] = &d->left; lines[1] = &d->right; lines[2] = &d->sur;
    if (old_out != NULL) {
        for (i = 0; i < 3; ++i) {
            old_out->lines[i] = *lines[i];
            old_out->sizes[i] = d->currentSize[i];
        }
    }
    for (i = 0; i < 3; ++i) {
        *lines[i] = next->lines[i];
        d->currentSize[i] = next->sizes[i];
        d->currentPos[i] = 0;
    }
    for (i = 0; i < VFX_CHANNELS; ++i) {
        d->currentFeedback[i] = d->feedback[i];
        d->currentOutput[i] = d->output[i];
    }
}

static void vfx_delay_detach(struct AXFX_DELAY* d, VfxDelayBufs* old_out)
{
    long** lines[3];
    int i;
    lines[0] = &d->left; lines[1] = &d->right; lines[2] = &d->sur;
    for (i = 0; i < 3; ++i) {
        if (old_out != NULL) {
            old_out->lines[i] = *lines[i];
            old_out->sizes[i] = d->currentSize[i];
        }
        *lines[i] = NULL;
        d->currentSize[i] = 0;
        d->currentPos[i] = 0;
    }
}

static void vfx_delay_free(struct AXFX_DELAY* d)
{
    VfxDelayBufs old;
    vfx_delay_detach(d, &old);
    vfx_delay_free_bufs(&old);
}

static int vfx_delay_init(struct AXFX_DELAY* d)
{
    VfxDelayBufs next;
    if (!vfx_delay_prepare(d, &next)) {
        VfxDelayBufs empty;
        memset(&empty, 0, sizeof(empty));
        vfx_delay_install(d, &empty, NULL);
        return 0;
    }
    vfx_delay_install(d, &next, NULL);
    return 1;
}

#if defined(VFX_NEON) && (__SIZEOF_LONG__ == 4)
static inline int32x4_t vfx_s32_div100(int32x4_t x)
{
    const int32x2_t v_magic = vdup_n_s32(1374389535); /* ceil(2^37 / 100) */
    const int32x2_t q_lo = vshrn_n_s64(vshrq_n_s64(vmull_s32(vget_low_s32(x), v_magic), 5), 32);
    const int32x2_t q_hi = vshrn_n_s64(vshrq_n_s64(vmull_s32(vget_high_s32(x), v_magic), 5), 32);
    return vsubq_s32(vcombine_s32(q_lo, q_hi), vshrq_n_s32(x, 31));
}
#endif

static void vfx_delay_run(struct AXFX_DELAY* d, long* left, long* right)
{
    long* chan[VFX_CHANNELS];
    long* line[VFX_CHANNELS];
    int c;
    chan[0] = left; chan[1] = right;
    line[0] = d->left; line[1] = d->right;
    for (c = 0; c < VFX_CHANNELS; ++c) {
        uint32_t size = d->currentSize[c], pos = d->currentPos[c];
        const int64_t fb = (int64_t) (int32_t) d->currentFeedback[c];
        const int64_t og = (int64_t) (int32_t) d->currentOutput[c];
        long* const line_buf = line[c];
        long* const ch_buf = chan[c];
        uint32_t rem = VFX_FRAME, off = 0;
        if (line_buf == NULL || size == 0) continue;
        if (pos >= size) pos %= size;
        while (rem > 0) {
            uint32_t m = size - pos;
            uint32_t j = 0;
            long* __restrict__ p = line_buf + pos;
            long* __restrict__ pch = ch_buf + off;
            if (m > rem) m = rem;
#if defined(VFX_NEON) && (__SIZEOF_LONG__ == 4)
            if (fb >= -100 && fb <= 100 && og >= -100 && og <= 100) {
                const int32x4_t v_fb = vdupq_n_s32((int32_t) fb);
                const int32x4_t v_og = vdupq_n_s32((int32_t) og);
                const int32x4_t v_100 = vdupq_n_s32(100);
                for (; j + 4u <= m; j += 4u) {
                    const int32x4_t tap = vld1q_s32((const int32_t*) (p + j));
                    const int32x4_t x = vld1q_s32((const int32_t*) (pch + j));
                    const int32x4_t q = vfx_s32_div100(tap);
                    const int32x4_t r = vmlsq_s32(tap, q, v_100);
                    const int32x4_t div_fb = vaddq_s32(vmulq_s32(q, v_fb), vfx_s32_div100(vmulq_s32(r, v_fb)));
                    const int32x4_t div_og = vaddq_s32(vmulq_s32(q, v_og), vfx_s32_div100(vmulq_s32(r, v_og)));
                    vst1q_s32((int32_t*) (p + j), vaddq_s32(x, div_fb));
                    vst1q_s32((int32_t*) (pch + j), div_og);
                }
            }
#endif
            for (; j < m; ++j) {
                const int64_t tap = (int64_t) p[j];
                p[j] = (long) ((int64_t) pch[j] + tap * fb / 100);
                pch[j] = (long) (tap * og / 100);
            }
            pos += m;
            if (pos >= size) pos = 0;
            off += m;
            rem -= m;
        }
        d->currentPos[c] = pos;
    }
}

#endif
