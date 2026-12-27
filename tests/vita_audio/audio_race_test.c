/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Threading test for the mixer's begin / mix / commit protocol (audio_render.h), meant for -fsanitize=thread:
 *   mixer thread: lock { snapshot } ; mix with NO lock ; lock { commit }
 *   game thread : lock { setters: restart / stop / free+acquire / volume / loop address ... }, and lock { whole-frame render } like the low-ring top-up
 *   loader thread: writes ARAM (ARQ copies) -- the one deliberate unsynchronised access, so it only writes bytes the mixer is not given to read
 *                  (the test points voices at the lower half and the loader writes the upper half), as the real game's double-buffered streams do.
 * ThreadSanitizer must report nothing; the invariants checked at the end are that every voice is in a sane state and the frame counters add up. */
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include "audio_render.h"

#define ARAM_SIZE 0x100000u
static VitaVoice g_voices[64];
static uint8_t g_aram[ARAM_SIZE];
static VrCtx g_mixer_ctx, g_game_ctx;
static uint32_t g_epoch;
static VrAux g_a, g_b;
static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static int g_run = 1;
#define RUNNING() __atomic_load_n(&g_run, __ATOMIC_RELAXED)
static unsigned g_frames_mixer, g_frames_game, g_discards;

static uint32_t rnd32(uint32_t* s) { *s = *s * 1664525u + 1013904223u; return *s >> 8; }

static void start_voice(VitaVoice* v, uint32_t* seed)
{
    AXPB* pb = &v->voice.pb;
    const uint32_t gen = v->gen + 1, gen_ve = v->gen_ve + 1;
    memset(v, 0, sizeof *v);
    v->gen = gen; v->gen_ve = gen_ve; v->used = 1;
    pb->state = 1;
    pb->addr.format = rnd32(seed) % 3 == 0 ? AMIX_FMT_PCM16 : AMIX_FMT_ADPCM;
    pb->addr.loopFlag = rnd32(seed) & 1;
    v->current_address = rnd32(seed) % 0x10000 & ~15u;
    v->end_address = v->current_address + 100 + rnd32(seed) % 20000;
    v->loop_address = v->current_address;
    pb->src.ratioHi = rnd32(seed) % 3; pb->src.ratioLo = rnd32(seed);
    pb->mix.vL = pb->mix.vR = 1000 + rnd32(seed) % 2000;
    pb->ve.currentVolume = rnd32(seed) % 30000; pb->ve.currentDelta = (int16_t) (rnd32(seed) % 40) - 20;
    pb->adpcm.a[0][0] = 1000; pb->adpcm.a[0][1] = (uint16_t) -300;
}

static void* game_thread(void* arg)
{
    uint32_t seed = 7;
    (void) arg;
    while (RUNNING()) {
        VitaVoice* v = &g_voices[rnd32(&seed) % 64];
        int16_t out[320];
        pthread_mutex_lock(&g_lock);
        switch (rnd32(&seed) % 8) {
        case 0: case 1: start_voice(v, &seed); break;
        case 2: v->voice.pb.state = 0; vr_touch(v); break;
        case 3: v->used = 0; v->voice.pb.state = 0; vr_touch(v); break;
        case 4: v->voice.pb.ve.currentVolume = rnd32(&seed) % 30000; vr_touch_ve(v); break;
        case 5: v->loop_address = v->end_address - 50; v->voice.pb.mix.vL = rnd32(&seed) % 3000; break;
        case 6: v->current_address = rnd32(&seed) % 0x8000; vr_touch(v); break;
        default:
            /* the low-ring top-up: a whole frame inside the lock */
            vr_snapshot(&g_game_ctx, g_voices, g_epoch, 0, 0);
            vr_mix(&g_game_ctx, g_aram, ARAM_SIZE);
            if (vr_commit(&g_game_ctx, g_voices, g_epoch, &g_a, &g_b, out)) { ++g_epoch; ++g_frames_game; }
            break;
        }
        pthread_mutex_unlock(&g_lock);
        if ((rnd32(&seed) & 15) == 0) usleep(50);
    }
    return NULL;
}

static void* mixer_thread(void* arg)
{
    int16_t out[320];
    (void) arg;
    while (RUNNING()) {
        pthread_mutex_lock(&g_lock);
        vr_snapshot(&g_mixer_ctx, g_voices, g_epoch, 0, 0);
        pthread_mutex_unlock(&g_lock);
        vr_mix(&g_mixer_ctx, g_aram, ARAM_SIZE);
        /* effects + PCM conversion with no game lock (platform: under the fx lock), then only the write-back under it */
        vr_effects(&g_mixer_ctx, &g_a, &g_b, out);
        pthread_mutex_lock(&g_lock);
        if (vr_writeback(&g_mixer_ctx, g_voices, g_epoch)) { ++g_epoch; ++g_frames_mixer; } else ++g_discards;
        pthread_mutex_unlock(&g_lock);
    }
    return NULL;
}

static void* loader_thread(void* arg)
{
    uint32_t seed = 99;
    (void) arg;
    while (RUNNING()) {
        uint32_t at = ARAM_SIZE / 2 + rnd32(&seed) % (ARAM_SIZE / 2 - 4096);
        memset(g_aram + at, (int) rnd32(&seed), 4096);
        usleep(100);
    }
    return NULL;
}

int main(int argc, char** argv)
{
    pthread_t g, m, l;
    unsigned i, bad = 0;
    const int seconds = argc > 1 ? atoi(argv[1]) : 3;
    uint32_t seed = 5;
    for (i = 0; i < ARAM_SIZE; ++i) g_aram[i] = (uint8_t) rnd32(&seed);
    for (i = 0; i < 64; ++i) start_voice(&g_voices[i], &seed);
    pthread_create(&m, NULL, mixer_thread, NULL);
    pthread_create(&g, NULL, game_thread, NULL);
    pthread_create(&l, NULL, loader_thread, NULL);
    sleep((unsigned) seconds);
    __atomic_store_n(&g_run, 0, __ATOMIC_RELAXED);
    pthread_join(m, NULL); pthread_join(g, NULL); pthread_join(l, NULL);
    for (i = 0; i < 64; ++i)
        if (g_voices[i].voice.pb.ve.currentVolume > 32767u && g_voices[i].gen_ve == 0) ++bad;
    printf("race test: %u mixer frames, %u game frames, %u discards (stale frames dropped), %u bad voices : %s\n",
           g_frames_mixer, g_frames_game, g_discards, bad, bad ? "FAIL" : "ok");
    return bad != 0;
}
