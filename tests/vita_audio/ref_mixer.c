/* SPDX-License-Identifier: GPL-3.0-or-later */
/* FROZEN COPY of the first Vita mixer (platforms/vita-hd/src/audio.c at hd-main 5efa43d: next_sample, mix_voice, render_audio_frame's mix and
 * convert), kept only as the reference the host test compares the new mixer against.  Do not "improve" it. */
#include <dolphin/ax.h>
#include <string.h>
#include <stdint.h>
typedef int GXBool;
#define GX_TRUE 1
#define GX_FALSE 0
#define VITA_AX_FRAME 160
#define VITA_AX_VOICES 64
#define AX_FORMAT_ADPCM 0
#define AX_FORMAT_PCM16 10
#define AX_FORMAT_PCM8 25
#ifndef MELEE_VITA_ARAM_SIZE
#define MELEE_VITA_ARAM_SIZE 0x100000u
#endif
typedef struct RefVoice {
    AXVPB voice;
    GXBool used;
    s16 previous_sample;
    s16 current_sample;
    u32 fraction;
    u16 predictor_scale;
    s32 yn1;
    s32 yn2;
    u32 loop_address;
    u32 end_address;
    u32 current_address;
} RefVoice;
u8* ref_aram;
RefVoice ref_voices[VITA_AX_VOICES];
static u32 pair(u16 high, u16 low) { return (u32) high << 16 | low; }
static void set_pair(u16* high, u16* low, u32 value)
{ *high = (u16) (value >> 16); *low = (u16) value; }
#define s_aram ref_aram
#define VitaVoice RefVoice
static s16 clamp_s16(s64 value)
{
    return value > 32767 ? 32767 : value < -32768 ? -32768 : (s16) value;
}

static GXBool next_sample(VitaVoice* voice, s16* output)
{
    AXPB* pb = &voice->voice.pb;
    const u16 format = pb->addr.format;
    if (pb->state == 0 || s_aram == NULL) return GX_FALSE;
    switch (format) {
    case AX_FORMAT_ADPCM: {
        if ((voice->current_address & 15u) == 0) {
            if ((voice->current_address >> 1) + 2u > MELEE_VITA_ARAM_SIZE)
                return GX_FALSE;
            voice->predictor_scale = s_aram[voice->current_address >> 1];
            voice->current_address += 2u;
        }
        if ((voice->current_address >> 1) >= MELEE_VITA_ARAM_SIZE)
            return GX_FALSE;
        const u8 byte = s_aram[voice->current_address >> 1];
        s32 nibble = (voice->current_address & 1u) ? byte & 15u : byte >> 4;
        const u32 coefficient = (voice->predictor_scale >> 4) & 7u;
        const s32 scale = 1 << (voice->predictor_scale & 15u);
        if (nibble >= 8) nibble -= 16;
        const s64 decoded = (s64) nibble * scale * 2048 + 1024 +
            (s64) (s16) pb->adpcm.a[coefficient][0] * voice->yn1 +
            (s64) (s16) pb->adpcm.a[coefficient][1] * voice->yn2;
        const s16 sample = clamp_s16(decoded >> 11);
        voice->yn2 = voice->yn1;
        voice->yn1 = sample;
        *output = sample;
        break;
    }
    case AX_FORMAT_PCM16: {
        if (voice->current_address >= MELEE_VITA_ARAM_SIZE / 2u)
            return GX_FALSE;
        const u8* sample = s_aram + voice->current_address * 2u;
        *output = (s16) ((u16) sample[0] << 8 | sample[1]);
        break;
    }
    case AX_FORMAT_PCM8:
        if (voice->current_address >= MELEE_VITA_ARAM_SIZE) return GX_FALSE;
        *output = (s16) ((s8) s_aram[voice->current_address] * 256);
        break;
    default:
        return GX_FALSE;
    }
    if (voice->current_address == voice->end_address) {
        if (pb->addr.loopFlag != 0) {
            voice->current_address = voice->loop_address;
            if (format == AX_FORMAT_ADPCM) {
                voice->predictor_scale = pb->adpcmLoop.loop_pred_scale;
                voice->yn1 = (s16) pb->adpcmLoop.loop_yn1;
                voice->yn2 = (s16) pb->adpcmLoop.loop_yn2;
            }
        } else {
            pb->state = 0;
        }
    } else {
        ++voice->current_address;
    }
    return GX_TRUE;
}

static void mix_voice(VitaVoice* voice, float* mix)
{
    AXPB* pb = &voice->voice.pb;
    const u32 ratio = pair(pb->src.ratioHi, pb->src.ratioLo);
    s32 volume = pb->ve.currentVolume;
    const s32 delta = pb->ve.currentDelta;
    const float left = pb->mix.vL / 32767.0f;
    const float right = pb->mix.vR / 32767.0f;
    u32 sample;
    for (sample = 0; sample < VITA_AX_FRAME; ++sample) {
        voice->fraction += ratio;
        while (voice->fraction >= 0x10000u) {
            s16 decoded;
            if (!next_sample(voice, &decoded)) {
                pb->state = 0;
                set_pair(&pb->addr.currentAddressHi,
                         &pb->addr.currentAddressLo, voice->current_address);
                pb->ve.currentVolume = (u16) volume;
                return;
            }
            voice->previous_sample = voice->current_sample;
            voice->current_sample = decoded;
            voice->fraction -= 0x10000u;
        }
        const float phase = voice->fraction * (1.0f / 65536.0f);
        const float value = ((float) voice->previous_sample + phase *
            (float) (voice->current_sample - voice->previous_sample)) *
            (1.0f / 32768.0f) * ((float) volume / 32767.0f);
        mix[sample * 2u] += value * left;
        mix[sample * 2u + 1u] += value * right;
        volume += delta;
        if (volume < 0) volume = 0;
        else if (volume > 32767) volume = 32767;
    }
    pb->ve.currentVolume = (u16) volume;
    set_pair(&pb->addr.currentAddressHi, &pb->addr.currentAddressLo,
             voice->current_address);
}


void ref_render_frame(s16* output)
{
    float mix[VITA_AX_FRAME * 2] = { 0 };
    u32 i;
    for (i = 0; i < VITA_AX_VOICES; ++i) {
        if (ref_voices[i].used && ref_voices[i].voice.pb.state != 0)
            mix_voice(&ref_voices[i], mix);
    }
    for (i = 0; i < VITA_AX_FRAME * 2u; ++i) {
        float value = mix[i] * 32767.0f;
        output[i] = value > 32767.0f ? 32767 :
                    value < -32768.0f ? -32768 : (s16) value;
    }
}
