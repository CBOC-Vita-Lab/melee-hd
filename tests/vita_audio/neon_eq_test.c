/* SPDX-License-Identifier: GPL-3.0-or-later */
/* NEON vs scalar equality for the Vita mixer and effects.  The file is built twice for 32-bit ARM (-mfpu=neon and -mfpu=vfpv3-d16), each
 * binary prints one hash per group over the same pseudo-random inputs, and run.sh compares the two printouts.  long is 32 bits there, as on
 * the Vita, so the NEON paths that are compiled out on a 64-bit host (effects, gate) run too.  FZ is on, as in the Vita build. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "audio_render.h"
#include "audio_fx.h"

/* audio_fx.h needs the SDK callback names only; the gate test calls them through these. */
void AXFXDelayCallback(struct AXFX_BUFFERUPDATE* u, struct AXFX_DELAY* d) { vfx_delay_run(d, u->left, u->right); }

#define ARAM_SIZE 0x40000u
static uint8_t g_aram[ARAM_SIZE];
static uint64_t g_rng;
static uint32_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return (uint32_t) (g_rng >> 16); }
static uint64_t g_h;
static void hash(const void* p, size_t n)
{
    const uint8_t* b = p;
    while (n--) g_h = (g_h ^ *b++) * 0x100000001b3ull;
}
static void group(const char* name) { printf("%-12s %016llx\n", name, (unsigned long long) g_h); g_h = 0xcbf29ce484222325ull; }

static void voices(void)
{
    static const uint16_t formats[4] = { AMIX_FMT_ADPCM, AMIX_FMT_PCM16, AMIX_FMT_PCM8, 3 };
    float mix[AMIX_FRAME * 2] __attribute__((aligned(16)));
    static long a[AMIX_FRAME * 2] __attribute__((aligned(16))), b[AMIX_FRAME * 2] __attribute__((aligned(16)));
    int16_t pcm[AMIX_FRAME * 2];
    int it, v, i;
    for (it = 0; it < 250; ++it) {
        const int loud = it % 5 == 0;       /* loud frames saturate the output and the sends */
        memset(mix, 0, sizeof(mix)); memset(a, 0, sizeof(a)); memset(b, 0, sizeof(b));
        for (v = 0; v < 8; ++v) {
            AmixVoice m;
            uint32_t cur = (rnd() % (ARAM_SIZE / 2u)) & ~15u;
            memset(&m, 0, sizeof(m));
            m.format = formats[rnd() % 4u];
            m.loop_flag = rnd() & 1u;
            m.ratio = rnd() % 0x40000u;
            m.vL = rnd() % (loud ? 65536u : 8000u); m.vR = rnd() % 4 ? rnd() % 32768u : 0;
            m.vAuxAL = rnd() % (loud ? 65536u : 4000u); m.vAuxAR = rnd() % 32768u;
            m.vAuxBL = rnd() % 4 ? 0 : rnd() % 32768u; m.vAuxBR = m.vAuxBL;
            for (i = 0; i < 16; ++i) m.coef[i] = (int16_t) (rnd() % 8192u) - 4096;
            m.current_address = cur; m.end_address = cur + 1u + rnd() % 2000u; m.loop_address = (cur + rnd() % 64u) & ~15u;
            m.volume = rnd() % 32768; m.delta = rnd() % 3 ? 0 : (int32_t) (rnd() % 400u) - 200;
            m.state = 1; m.fraction = rnd() & 0xffffu;
            m.previous_sample = (int16_t) rnd(); m.current_sample = (int16_t) rnd();
            amix_prepare(&m);
            amix_mix_voice(&m, g_aram, ARAM_SIZE, mix, a, b);
            hash(&m.current_address, sizeof(m.current_address)); hash(&m.volume, sizeof(m.volume)); hash(&m.fraction, sizeof(m.fraction));
        }
        amix_finalize(mix, pcm);
        hash(mix, sizeof(mix)); hash(a, sizeof(a)); hash(b, sizeof(b)); hash(pcm, sizeof(pcm));
    }
    group("voices");
}

static void fill(long* l, long* r, int kind)
{
    int i;
    for (i = 0; i < AMIX_FRAME; ++i) {
        l[i] = kind == 0 ? 0 : kind == 1 ? (long) (rnd() % 60000u) - 30000 : (long) rnd();
        r[i] = kind == 0 ? 0 : kind == 1 ? (long) (rnd() % 60000u) - 30000 : (long) rnd();
    }
}

static void reverb(void)
{
    static long ch[AMIX_FRAME * 2] __attribute__((aligned(16)));
    VfxReverb r;
    int cfg, f;
    for (cfg = 0; cfg < 2; ++cfg) {
        memset(&r, 0, sizeof(r));
        if (!vfx_reverb_prepare(&r, &r, 0.5f, cfg ? 0.8f : 0.35f, 1.5f, 0.4f, cfg ? 0.3f : 0.0f)) exit(2);
        for (f = 0; f < 600; ++f) {        /* input, then a long tail that decays into the denormal range */
            fill(ch, ch + AMIX_FRAME, f < 40 ? 1 : f == 300 ? 2 : 0);
            vfx_reverb_run(&r, ch, ch + AMIX_FRAME);
            hash(ch, sizeof(ch));
        }
        vfx_reverb_free(&r);
    }
    group("reverb");
}

static void delay_and_gate(void)
{
    static long ch[AMIX_FRAME * 2] __attribute__((aligned(16)));
    static float mix[AMIX_FRAME * 2] __attribute__((aligned(16)));
    int cfg, f, i;
    for (cfg = 0; cfg < 6; ++cfg) {
        struct AXFX_DELAY d;
        VrAux bus;
        memset(&d, 0, sizeof(d)); memset(&bus, 0, sizeof(bus));
        for (i = 0; i < 3; ++i) {
            d.delay[i] = 1u + rnd() % 40u;
            d.feedback[i] = cfg == 5 ? 130u : cfg == 4 ? 100u : rnd() % 101u;
            d.output[i] = rnd() % 101u;
        }
        if (!vfx_delay_init(&d)) exit(2);
        bus.cb = (void (*)(void*, void*)) AXFXDelayCallback; bus.ctx = &d; bus.hold = 10;
        for (f = 0; f < 300; ++f) {
            memset(mix, 0, sizeof(mix));
            fill(ch, ch + AMIX_FRAME, f % 50 < 5 ? (cfg < 2 ? 2 : 1) : 0);
            vr_run_aux(&bus, ch, mix);
            hash(ch, sizeof(ch)); hash(mix, sizeof(mix)); hash(&bus.quiet, sizeof(bus.quiet)); hash(&bus.runs, sizeof(bus.runs));
        }
        vfx_delay_free(&d);
    }
    group("delay+gate");
}

int main(void)
{
    uint32_t i;
#if defined(__arm__)
    uint32_t fpscr;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(fpscr));
    fpscr |= (1u << 24) | (1u << 25);
    __asm__ volatile("vmsr fpscr, %0" : : "r"(fpscr));
#endif
    g_rng = 0x243f6a8885a308d3ull;
    g_h = 0xcbf29ce484222325ull;
    for (i = 0; i < ARAM_SIZE; ++i) g_aram[i] = (uint8_t) rnd();
    voices();
    reverb();
    delay_and_gate();
    return 0;
}
