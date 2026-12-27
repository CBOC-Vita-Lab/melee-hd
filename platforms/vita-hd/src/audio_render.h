/* SPDX-License-Identifier: GPL-3.0-or-later */
/* One AX frame (160 samples, 5 ms) in three steps, so the mixer thread holds the game's "interrupt" lock only for the short ones:
 *
 *   begin   (lock held)     run the game's AX callback, copy every running voice into a local snapshot
 *   mix     (NO lock)       decode + interpolate + accumulate from the snapshot and ARAM; the long part (audio_mix.h)
 *   commit  (lock held)     run the aux effects, write each snapshot's stream state back, convert to PCM
 *
 * Why a snapshot is enough: the mixer owns a voice's stream state (address, fraction, ADPCM history, volume, "ended") between begin and commit and
 * the game owns the rest; the game changes the voice only through the AX setters in audio.c, and each setter that touches mixer-owned state bumps
 * the voice's `gen` (or `gen_ve` for the envelope volume) under the lock.  commit writes a voice back only if its generation is unchanged, so a
 * voice the game restarted, reloaded or freed during the mix keeps the game's new state, exactly as if the setter had run before the frame.  Input
 * the mixer only reads (mix levels, ratio, loop / end addresses, ADPCM coefficients) is allowed to be one frame stale, as on the hardware DSP,
 * which applies parameter changes at frame boundaries.
 *
 * Only one render may be between begin and commit with the lock released at a time per context; a second renderer (the game thread's low-ring
 * top-up, which runs begin..commit entirely inside the lock) bumps `epoch`, and a commit that finds the epoch moved discards its frame. */
#ifndef MELEE_VITA_AUDIO_RENDER_H
#define MELEE_VITA_AUDIO_RENDER_H

#include "audio_mix.h"
#include <dolphin/ax.h>
#include <dolphin/axfx.h>
#include <string.h>

#define VR_VOICES 64

typedef struct VitaVoice {
    AXVPB voice;
    uint8_t used;
    int16_t previous_sample;
    int16_t current_sample;
    uint32_t fraction;
    uint16_t predictor_scale;
    int32_t yn1;
    int32_t yn2;
    uint32_t loop_address;
    uint32_t end_address;
    uint32_t current_address;
    uint32_t gen;       /* bumped (under the lock) by every change to mixer-owned stream state */
    uint32_t gen_ve;    /* bumped by a change to pb.ve.currentVolume */
} VitaVoice;

/* Call with the lock held, after any change to the voice's stream state (state, address, fraction, ADPCM history, free / acquire). */
static inline void vr_touch(VitaVoice* v) { ++v->gen; }
static inline void vr_touch_ve(VitaVoice* v) { ++v->gen_ve; }

typedef struct VrSnap {
    uint32_t index;
    uint32_t gen, gen_ve;
    AmixVoice mv;
} VrSnap;

typedef struct VrAux {
    void (*cb)(void*, void*);
    void* ctx;
    int quiet;      /* consecutive frames with a silent input and an output under the floor */
    int hold;       /* frames covering the effect's longest line */
    uint32_t runs;  /* frames the effect ran (stats) */
} VrAux;

typedef struct VrCtx {
    VrSnap snap[VR_VOICES];
    uint32_t count;
    uint32_t epoch;
    int aux_a_on, aux_b_on;
    float mix[AMIX_FRAME * 2] __attribute__((aligned(16)));
    long aux_a[AMIX_FRAME * 2] __attribute__((aligned(16)));     /* L then R */
    long aux_b[AMIX_FRAME * 2] __attribute__((aligned(16)));
} VrCtx;

static inline uint32_t vr_pair(uint16_t high, uint16_t low) { return (uint32_t) high << 16 | low; }
static inline void vr_set_pair(uint16_t* high, uint16_t* low, uint32_t value) { *high = (uint16_t) (value >> 16); *low = (uint16_t) value; }

/* begin, after the AX callback has run: snapshot the running voices.  `epoch` is the renderer-epoch counter read under the lock. */
static inline void vr_snapshot(VrCtx* c, const VitaVoice* voices, uint32_t epoch, int aux_a_on, int aux_b_on)
{
    uint32_t i, n = 0;
    c->epoch = epoch;
    c->aux_a_on = aux_a_on;
    c->aux_b_on = aux_b_on;
    for (i = 0; i < VR_VOICES; ++i) {
        const VitaVoice* v = &voices[i];
        const AXPB* pb = &v->voice.pb;
        AmixVoice* m;
        if (!v->used || pb->state == 0) continue;
        c->snap[n].index = i;
        c->snap[n].gen = v->gen;
        c->snap[n].gen_ve = v->gen_ve;
        m = &c->snap[n].mv;
        m->format = pb->addr.format;
        m->loop_flag = pb->addr.loopFlag;
        m->ratio = vr_pair(pb->src.ratioHi, pb->src.ratioLo);
        m->vL = pb->mix.vL; m->vR = pb->mix.vR;
        m->vAuxAL = pb->mix.vAuxAL; m->vAuxAR = pb->mix.vAuxAR;
        m->vAuxBL = pb->mix.vAuxBL; m->vAuxBR = pb->mix.vAuxBR;
        memcpy(m->coef, pb->adpcm.a, sizeof(m->coef));
        m->loop_pred_scale = pb->adpcmLoop.loop_pred_scale;
        m->loop_yn1 = (int16_t) pb->adpcmLoop.loop_yn1;
        m->loop_yn2 = (int16_t) pb->adpcmLoop.loop_yn2;
        m->loop_address = v->loop_address;
        m->end_address = v->end_address;
        m->delta = pb->ve.currentDelta;
        m->volume = pb->ve.currentVolume;
        m->previous_sample = v->previous_sample;
        m->current_sample = v->current_sample;
        m->fraction = v->fraction;
        m->yn1 = v->yn1;
        m->yn2 = v->yn2;
        m->current_address = v->current_address;
        m->state = pb->state;
        amix_prepare(m);
        m->predictor_scale = v->predictor_scale;
        ++n;
    }
    c->count = n;
}

/* mix: no lock.  Leaves the float stereo mix (and the aux sends) in the context. */
static inline void vr_mix(VrCtx* c, const uint8_t* aram, uint32_t aram_size)
{
    uint32_t i;
    memset(c->mix, 0, sizeof(c->mix));
    if (c->aux_a_on) memset(c->aux_a, 0, sizeof(c->aux_a));
    if (c->aux_b_on) memset(c->aux_b, 0, sizeof(c->aux_b));
    for (i = 0; i < c->count; ++i)
        amix_mix_voice(&c->snap[i].mv, aram, aram_size, c->mix,
                       c->aux_a_on ? c->aux_a : NULL, c->aux_b_on ? c->aux_b : NULL);
}

/* melee-pc's gate: run an effect only while it can still be audible.  -80 dBFS RMS over a frame, as a sum of squares. */
#define VR_QUIET_ENERGY (2.0f * AMIX_FRAME * 1e-8f)
static inline void vr_run_aux(VrAux* bus, long* ch, float* mix)
{
    struct AXFX_BUFFERUPDATE bu;
    static long zero[AMIX_FRAME];
    float energy = 0.0f;
    long input = 0;
    uint32_t i;
    if (bus->cb == NULL || bus->ctx == NULL) return;
#if defined(AMIX_NEON) && (__SIZEOF_LONG__ == 4)
    {
        int32x4_t acc0 = vdupq_n_s32(0), acc1 = vdupq_n_s32(0);
        const int32_t* p = (const int32_t*) ch;
        for (i = 0; i < AMIX_FRAME * 2u; i += 8u) {
            acc0 = vorrq_s32(acc0, vld1q_s32(p + i));
            acc1 = vorrq_s32(acc1, vld1q_s32(p + i + 4u));
        }
        acc0 = vorrq_s32(acc0, acc1);
        {
            const int32x2_t lo = vorr_s32(vget_low_s32(acc0), vget_high_s32(acc0));
            input = (long) (vget_lane_s32(lo, 0) | vget_lane_s32(lo, 1));
        }
    }
#else
    for (i = 0; i < AMIX_FRAME * 2u; ++i) input |= ch[i];
#endif
    if (input == 0 && bus->quiet >= bus->hold) return;
    memset(zero, 0, sizeof(zero));
    bu.left = ch;
    bu.right = ch + AMIX_FRAME;
    bu.surround = zero;
    bus->cb(&bu, bus->ctx);
    ++bus->runs;
#if defined(AMIX_NEON) && (__SIZEOF_LONG__ == 4)
    {
        const float32x4_t v_inv = vdupq_n_f32(1.0f / 32767.0f);
        const int32_t* __restrict__ pl = (const int32_t*) ch;
        const int32_t* __restrict__ pr = (const int32_t*) (ch + AMIX_FRAME);
        if (input != 0) {
            for (i = 0; i < AMIX_FRAME; i += 4u) {
                const float32x4_t fl = vmulq_f32(vcvtq_f32_s32(vld1q_s32(pl + i)), v_inv);
                const float32x4_t fr = vmulq_f32(vcvtq_f32_s32(vld1q_s32(pr + i)), v_inv);
                float32x4x2_t m = vld2q_f32(mix + i * 2u);
                m.val[0] = vaddq_f32(m.val[0], fl);
                m.val[1] = vaddq_f32(m.val[1], fr);
                vst2q_f32(mix + i * 2u, m);
            }
            bus->quiet = 0;
        } else {
            float32x4_t ve = vdupq_n_f32(0.0f);
            for (i = 0; i < AMIX_FRAME; i += 4u) {
                const float32x4_t fl = vmulq_f32(vcvtq_f32_s32(vld1q_s32(pl + i)), v_inv);
                const float32x4_t fr = vmulq_f32(vcvtq_f32_s32(vld1q_s32(pr + i)), v_inv);
                float32x4x2_t m = vld2q_f32(mix + i * 2u);
                m.val[0] = vaddq_f32(m.val[0], fl);
                m.val[1] = vaddq_f32(m.val[1], fr);
                vst2q_f32(mix + i * 2u, m);
                ve = vaddq_f32(ve, vaddq_f32(vmulq_f32(fl, fl), vmulq_f32(fr, fr)));
            }
            {
                const float32x2_t s = vpadd_f32(vget_low_f32(ve), vget_high_f32(ve));
                energy = vget_lane_f32(s, 0) + vget_lane_f32(s, 1);
            }
            bus->quiet = energy >= VR_QUIET_ENERGY ? 0 : bus->quiet + 1;
        }
    }
#else
    if (input != 0) {
        for (i = 0; i < AMIX_FRAME; ++i) {
            mix[i * 2u] += (float) ch[i] * (1.0f / 32767.0f);
            mix[i * 2u + 1u] += (float) ch[AMIX_FRAME + i] * (1.0f / 32767.0f);
        }
        bus->quiet = 0;
    } else {
        for (i = 0; i < AMIX_FRAME; ++i) {
            const float l = (float) ch[i] * (1.0f / 32767.0f);
            const float r = (float) ch[AMIX_FRAME + i] * (1.0f / 32767.0f);
            mix[i * 2u] += l;
            mix[i * 2u + 1u] += r;
            energy += l * l + r * r;
        }
        bus->quiet = energy >= VR_QUIET_ENERGY ? 0 : bus->quiet + 1;
    }
#endif
}

/* The effects and the PCM conversion need no game lock, only the effects' own state (the caller holds the fx lock, audio.c): they run in the mixer's
 * lock-free step.  They only read the voices' mix and write c->mix and `output`, so they may run before the epoch is known to be current; the caller
 * checks the epoch first to avoid advancing an effect for a frame that will be thrown away. */
static inline void vr_effects(VrCtx* c, VrAux* aux_a, VrAux* aux_b, int16_t* output)
{
    if (c->aux_a_on) vr_run_aux(aux_a, c->aux_a, c->mix);
    if (c->aux_b_on) vr_run_aux(aux_b, c->aux_b, c->mix);
    amix_finalize(c->mix, output);
}

/* commit, lock held: the stream state goes back to the voices that were not touched by the game in the meantime.  Returns 0 if the frame must be
 * discarded (another renderer ran in between). */
static inline int vr_writeback(VrCtx* c, VitaVoice* voices, uint32_t epoch_now)
{
    uint32_t i;
    if (c->epoch != epoch_now) return 0;
    for (i = 0; i < c->count; ++i) {
        VrSnap* s = &c->snap[i];
        VitaVoice* v = &voices[s->index];
        AXPB* pb = &v->voice.pb;
        if (v->gen == s->gen) {
            v->previous_sample = s->mv.previous_sample;
            v->current_sample = s->mv.current_sample;
            v->fraction = s->mv.fraction;
            v->predictor_scale = s->mv.predictor_scale;
            v->yn1 = s->mv.yn1;
            v->yn2 = s->mv.yn2;
            v->current_address = s->mv.current_address;
            vr_set_pair(&pb->addr.currentAddressHi, &pb->addr.currentAddressLo, s->mv.current_address);
            if (s->mv.state == 0) pb->state = 0;
        }
        if (v->gen_ve == s->gen_ve) pb->ve.currentVolume = (uint16_t) s->mv.volume;
    }
    return 1;
}

/* All of it in one call, lock held (the game's top-up, the tests, the frozen reference comparison): returns 1 and writes `output` (160 stereo s16),
 * or 0 if the frame was discarded. */
static inline int vr_commit(VrCtx* c, VitaVoice* voices, uint32_t epoch_now, VrAux* aux_a, VrAux* aux_b, int16_t* output)
{
    if (c->epoch != epoch_now) return 0;
    vr_effects(c, aux_a, aux_b, output);
    return vr_writeback(c, voices, epoch_now);
}

#endif
