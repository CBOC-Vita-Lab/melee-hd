// Host shim for <SDL3/SDL.h>: only the audio-stream subset src/pc/audio.c uses, as a null sink.
// There is no device. The host pumps the registered pull callback once per game frame
// (host_audio_pump in host_vi.c), so the AX frame callback and the mixer run on the game thread,
// deterministically, in step with the simulation.
#pragma once
#include <stdbool.h>
#include <stdint.h>
#include <stdlib.h>
#include "SDL_timer.h"
#ifdef __cplusplus
extern "C" {
#endif
#define SDLCALL
typedef uint32_t SDL_AudioFormat;
#define SDL_AUDIO_F32 0x8120u
#define SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK 0xFFFFFFFFu
#define SDL_INIT_AUDIO 0x10u
typedef struct SDL_AudioSpec {
    SDL_AudioFormat format;
    int channels;
    int freq;
} SDL_AudioSpec;
typedef struct SDL_AudioStream SDL_AudioStream;
typedef void (*SDL_AudioStreamCallback)(void* userdata, SDL_AudioStream* stream, int additional_amount, int total_amount);
struct SDL_AudioStream {
    SDL_AudioStreamCallback cb;
    void* userdata;
    SDL_AudioSpec spec;
    float gain;
    uint64_t bytes_in;
};
static inline bool SDL_InitSubSystem(uint32_t flags) { (void)flags; return true; }
static inline const char* SDL_GetError(void) { return "null sink"; }
extern SDL_AudioStream* g_host_audio_stream; /* host_vi.c */
static inline SDL_AudioStream* SDL_OpenAudioDeviceStream(uint32_t dev, const SDL_AudioSpec* spec,
    SDL_AudioStreamCallback cb, void* userdata) {
    (void)dev;
    SDL_AudioStream* s = (SDL_AudioStream*)calloc(1, sizeof *s);
    s->cb = cb;
    s->userdata = userdata;
    s->spec = *spec;
    s->gain = 1.0f;
    g_host_audio_stream = s;
    return s;
}
static inline bool SDL_SetAudioStreamGain(SDL_AudioStream* s, float g) { s->gain = g; return true; }
static inline bool SDL_ResumeAudioStreamDevice(SDL_AudioStream* s) { (void)s; return true; }
static inline void SDL_DestroyAudioStream(SDL_AudioStream* s) { if (g_host_audio_stream == s) g_host_audio_stream = 0; free(s); }
static inline bool SDL_PutAudioStreamData(SDL_AudioStream* s, const void* buf, int len) { (void)buf; s->bytes_in += (uint64_t)len; return true; }
static inline int SDL_GetAudioStreamQueued(SDL_AudioStream* s) { (void)s; return 0; }
#ifdef __cplusplus
}
#endif
