/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test for the Vita AX mixer: new (audio_mix.h / audio_render.h) vs the frozen first mixer (ref_mixer.c).
 *   audio_mix_test            equivalence over random voice streams + directed cases, then the speed comparison
 *   audio_mix_test bench-only
 * Every compared frame must be bit-identical in PCM and in every voice's state afterwards. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <math.h>
#include "audio_render.h"
#include "audio_fx.h"

#define ARAM_SIZE 0x100000u
extern u8* ref_aram;
typedef struct RefVoice RefVoice;
extern struct RefVoice { AXVPB voice; int used; s16 previous_sample, current_sample; u32 fraction; u16 predictor_scale; s32 yn1, yn2;
                         u32 loop_address, end_address, current_address; } ref_voices[64];
void ref_render_frame(s16* output);

static VitaVoice g_new[64];
static uint8_t* g_aram;
static VrCtx g_ctx;
static uint32_t g_epoch;
static VrAux g_aux_a, g_aux_b;
static uint64_t g_rng = 0x9e3779b97f4a7c15ull;
static uint32_t rnd(void) { g_rng ^= g_rng << 13; g_rng ^= g_rng >> 7; g_rng ^= g_rng << 17; return (uint32_t) (g_rng >> 16); }
static uint32_t rr(uint32_t n) { return rnd() % n; }

static void sync_ref_from_new(int i)
{
    const VitaVoice* n = &g_new[i];
    ref_voices[i].voice = n->voice;
    ref_voices[i].used = n->used;
    ref_voices[i].previous_sample = n->previous_sample;
    ref_voices[i].current_sample = n->current_sample;
    ref_voices[i].fraction = n->fraction;
    ref_voices[i].predictor_scale = n->predictor_scale;
    ref_voices[i].yn1 = n->yn1;
    ref_voices[i].yn2 = n->yn2;
    ref_voices[i].loop_address = n->loop_address;
    ref_voices[i].end_address = n->end_address;
    ref_voices[i].current_address = n->current_address;
}

/* style: 0 random everything (incl. extreme), 1 realistic music/sfx mix */
static void randomize_voice(int i, int style)
{
    VitaVoice* v = &g_new[i];
    AXPB* pb = &v->voice.pb;
    uint32_t fmt_pick = rr(100), k;
    uint32_t span;
    const int quiet = style == 2;       /* style 2 = realistic but low levels, so the sum stays well below saturation and every LSB shows */
    if (quiet) style = 1;
    memset(v, 0, sizeof(*v));
    v->voice.index = (u32) i;
    v->used = 1;
    pb->state = rr(20) ? 1 : 0;
    pb->addr.format = style == 1 ? (fmt_pick < 85 ? AMIX_FMT_ADPCM : fmt_pick < 95 ? AMIX_FMT_PCM16 : AMIX_FMT_PCM8)
                                 : (fmt_pick < 55 ? AMIX_FMT_ADPCM : fmt_pick < 75 ? AMIX_FMT_PCM16 : fmt_pick < 95 ? AMIX_FMT_PCM8 : 3);
    pb->addr.loopFlag = rr(2);
    span = style == 1 ? (rr(3) ? 20000 + rr(200000) : 100 + rr(400)) : 1 + rr(rr(3) == 0 ? 2000 : 60000);
    {
        uint32_t scale = pb->addr.format == AMIX_FMT_ADPCM ? 2u : 1u;   /* nibbles / samples per ARAM byte, roughly */
        uint32_t cur = rr(style == 0 && rr(25) == 0 ? ARAM_SIZE * 2u * scale + 64u : ARAM_SIZE * scale - 4096u);
        if (pb->addr.format == AMIX_FMT_ADPCM) cur &= ~15u;                    /* start on a frame header, like real streams */
        if (style == 0 && rr(4) == 0 && pb->addr.format == AMIX_FMT_ADPCM) cur += 2u + rr(14);
        v->current_address = cur;
        v->end_address = cur + span;
        v->loop_address = cur + rr(span + 1u);
        if (pb->addr.format == AMIX_FMT_ADPCM) v->loop_address = (v->loop_address & ~15u) + (rr(2) ? 2u : 0u);
    }
    vr_set_pair(&pb->addr.currentAddressHi, &pb->addr.currentAddressLo, v->current_address);
    vr_set_pair(&pb->addr.loopAddressHi, &pb->addr.loopAddressLo, v->loop_address);
    vr_set_pair(&pb->addr.endAddressHi, &pb->addr.endAddressLo, v->end_address);
    {
        uint32_t ratio = style == 1 ? 0x4000u + rr(0x2c000u) : (rr(8) == 0 ? rr(0x500000u) : rr(8) == 0 ? 0u : 0x2000u + rr(0x30000u));
        pb->src.ratioHi = ratio >> 16; pb->src.ratioLo = ratio;
        v->fraction = rr(0x10000);
        pb->src.currentAddressFrac = (u16) v->fraction;
    }
    for (k = 0; k < 8; ++k) {
        if (style == 0 && rr(6) == 0) {      /* extreme: exercises the 64-bit ADPCM path */
            pb->adpcm.a[k][0] = (u16) rnd(); pb->adpcm.a[k][1] = (u16) rnd();
        } else {
            pb->adpcm.a[k][0] = (u16) (s16) ((int) rr(16000) - 4000);
            pb->adpcm.a[k][1] = (u16) (s16) ((int) rr(12000) - 8000);
        }
    }
    v->predictor_scale = rr(256);
    v->yn1 = (s16) rnd(); v->yn2 = (s16) rnd();
    pb->adpcmLoop.loop_pred_scale = rr(256);
    pb->adpcmLoop.loop_yn1 = (u16) rnd(); pb->adpcmLoop.loop_yn2 = (u16) rnd();
    v->previous_sample = (s16) rnd(); v->current_sample = (s16) rnd();
    pb->mix.vL = quiet ? rr(1200) : style == 1 ? rr(30000) : rr(65536); pb->mix.vR = quiet ? rr(1200) : style == 1 ? rr(30000) : rr(65536);
    pb->mix.vAuxAL = rr(4) ? 0 : rr(20000); pb->mix.vAuxAR = pb->mix.vAuxAL;
    pb->mix.vAuxBL = rr(6) ? 0 : rr(20000); pb->mix.vAuxBR = pb->mix.vAuxBL;
    pb->ve.currentVolume = style == 1 ? rr(32768) : (rr(10) == 0 ? rr(65536) : rr(32768));
    pb->ve.currentDelta = rr(3) == 0 ? (s16) ((int) rr(4000) - 2000) : 0;
    if (style == 1 && rr(8) == 0) pb->ve.currentDelta = (s16) ((int) rr(200) - 100);
    ++v->gen; ++v->gen_ve;
}

static int compare_state(int frame, const char* what)
{
    int i, bad = 0;
    for (i = 0; i < 64; ++i) {
        const VitaVoice* n = &g_new[i];
        const struct RefVoice* r = &ref_voices[i];
        if (n->voice.pb.state != r->voice.pb.state || n->voice.pb.ve.currentVolume != r->voice.pb.ve.currentVolume ||
            n->voice.pb.addr.currentAddressHi != r->voice.pb.addr.currentAddressHi ||
            n->voice.pb.addr.currentAddressLo != r->voice.pb.addr.currentAddressLo ||
            n->previous_sample != r->previous_sample || n->current_sample != r->current_sample || n->fraction != r->fraction ||
            n->predictor_scale != r->predictor_scale || n->yn1 != r->yn1 || n->yn2 != r->yn2 || n->current_address != r->current_address) {
            if (!bad) printf("MISMATCH %s frame %d voice %d state\n", what, frame, i);
            bad = 1;
        }
    }
    return bad;
}

static void render_new(int16_t* out)
{
    vr_snapshot(&g_ctx, g_new, g_epoch, 0, 0);
    vr_mix(&g_ctx, g_aram, ARAM_SIZE);
    if (!vr_commit(&g_ctx, g_new, g_epoch, &g_aux_a, &g_aux_b, out)) { printf("unexpected discard\n"); exit(2); }
    ++g_epoch;
}

static int run_equivalence(int style, int frames, int voices_n, uint64_t seed, const char* name)
{
    int f, i, bad = 0;
    int16_t a[320], b[320];
    uint32_t nonzero = 0, ended = 0, total = 0;
    g_rng = seed;
    for (i = 0; i < (int) ARAM_SIZE; ++i) g_aram[i] = (uint8_t) rnd();
    memcpy(ref_aram, g_aram, ARAM_SIZE);
    for (i = 0; i < 64; ++i) { if (i < voices_n) randomize_voice(i, style); else memset(&g_new[i], 0, sizeof(g_new[i])); sync_ref_from_new(i); }
    for (f = 0; f < frames && !bad; ++f) {
        /* the game touching voices between frames, applied identically to both worlds */
        if (rr(3) == 0) { i = (int) rr((uint32_t) voices_n); randomize_voice(i, style); sync_ref_from_new(i); }
        if (rr(7) == 0) { i = (int) rr((uint32_t) voices_n); g_new[i].voice.pb.state = rr(2); vr_touch(&g_new[i]); sync_ref_from_new(i); }
        ref_render_frame(a);
        render_new(b);
        total += 320;
        for (i = 0; i < 320; ++i) { nonzero += a[i] != 0; if (a[i] != b[i]) { printf("MISMATCH %s frame %d sample %d: ref %d new %d\n", name, f, i, a[i], b[i]); bad = 1; break; } }
        if (!bad) bad = compare_state(f, name);
        for (i = 0; i < voices_n; ++i) ended += ref_voices[i].voice.pb.state == 0;
    }
    printf("%-34s frames=%d voices=%d samples=%u nonzero=%.0f%% voice-ended-frames=%u : %s\n", name, f, voices_n, total, total ? 100.0 * nonzero / total : 0.0, ended, bad ? "FAIL" : "identical");
    return bad;
}

/* Directed: a setter that changes a voice between snapshot and commit must win over the mixer's write-back. */
static int run_gen_test(void)
{
    int16_t out[320];
    int bad = 0;
    uint32_t restart_addr = 0x4000;
    g_rng = 77;
    memset(g_new, 0, sizeof(g_new));
    randomize_voice(0, 1); randomize_voice(1, 1); randomize_voice(2, 1);
    g_new[0].voice.pb.state = g_new[1].voice.pb.state = g_new[2].voice.pb.state = 1;
    g_new[0].voice.pb.addr.format = g_new[1].voice.pb.addr.format = g_new[2].voice.pb.addr.format = AMIX_FMT_PCM16;
    g_new[0].voice.pb.addr.loopFlag = g_new[1].voice.pb.addr.loopFlag = g_new[2].voice.pb.addr.loopFlag = 1;
    g_new[0].current_address = 100; g_new[0].end_address = 100000; g_new[0].loop_address = 100;
    g_new[1].current_address = 200; g_new[1].end_address = 100000; g_new[1].loop_address = 200;
    g_new[2].current_address = 300; g_new[2].end_address = 100000; g_new[2].loop_address = 300;
    g_new[0].voice.pb.src.ratioHi = 1; g_new[0].voice.pb.src.ratioLo = 0;
    g_new[1].voice.pb.src.ratioHi = 1; g_new[1].voice.pb.src.ratioLo = 0;
    g_new[2].voice.pb.src.ratioHi = 1; g_new[2].voice.pb.src.ratioLo = 0;
    g_new[0].fraction = g_new[1].fraction = g_new[2].fraction = 0;
    vr_snapshot(&g_ctx, g_new, g_epoch, 0, 0);
    vr_mix(&g_ctx, g_aram, ARAM_SIZE);
    /* game, between mix and commit: restart voice 0 (Addr), stop voice 1 (state), change voice 2's envelope volume */
    g_new[0].current_address = restart_addr; vr_touch(&g_new[0]);
    g_new[1].voice.pb.state = 0; vr_touch(&g_new[1]);
    g_new[2].voice.pb.ve.currentVolume = 1234; vr_touch_ve(&g_new[2]);
    if (!vr_commit(&g_ctx, g_new, g_epoch, &g_aux_a, &g_aux_b, out)) bad = 1;
    ++g_epoch;
    if (g_new[0].current_address != restart_addr) { printf("gen test: restarted voice was overwritten\n"); bad = 1; }
    if (g_new[1].voice.pb.state != 0) { printf("gen test: stopped voice was resurrected\n"); bad = 1; }
    if (g_new[2].voice.pb.ve.currentVolume != 1234) { printf("gen test: envelope volume overwritten\n"); bad = 1; }
    if (g_new[2].current_address != 300 + 160) { printf("gen test: voice 2 address not advanced (%u)\n", g_new[2].current_address); bad = 1; }
    /* a second renderer between begin and commit discards the frame and leaves state untouched */
    vr_snapshot(&g_ctx, g_new, g_epoch, 0, 0);
    vr_mix(&g_ctx, g_aram, ARAM_SIZE);
    ++g_epoch;
    {
        const uint32_t before = g_new[2].current_address;
        if (vr_commit(&g_ctx, g_new, g_epoch, &g_aux_a, &g_aux_b, out)) { printf("gen test: stale frame was committed\n"); bad = 1; }
        if (g_new[2].current_address != before) { printf("gen test: discarded frame changed state\n"); bad = 1; }
    }
    printf("%-34s : %s\n", "gen/epoch (setter during mix)", bad ? "FAIL" : "ok");
    return bad;
}


/* AXFX smoke test (new feature, no reference): an impulse into aux A through the reverb comes out as a decaying tail, nothing goes non-finite,
 * the gate switches the effect off once the tail is gone and a later send wakes it, and with sends at zero the dry mix is untouched. */
static struct AXFX_REVERBSTD g_rev;
static void rev_cb(void* update, void* ctx) { AXFXReverbStdCallback((struct AXFX_BUFFERUPDATE*) update, (struct AXFX_REVERBSTD*) ctx); }
void AXFXReverbStdCallback(struct AXFX_BUFFERUPDATE* update, struct AXFX_REVERBSTD* rev)
{
    VfxReverb* r = vfx_find(rev, 0);
    if (r != NULL) vfx_reverb_run(r, update->left, update->right);
}
static int run_fx_test(void)
{
    VrAux bus;
    long ch[AMIX_FRAME * 2];
    float mix[AMIX_FRAME * 2];
    VfxReverb* r = vfx_find(&g_rev, 1);
    int f, bad = 0;
    double early = 0, late = 0, peak_energy = 0;
    uint32_t runs_after_silence;
    g_rev.coloration = 0.4f; g_rev.mix = 0.5f; g_rev.time = 2.0f; g_rev.damping = 0.3f;
    if (!r || !vfx_reverb_init(r, g_rev.coloration, g_rev.mix, g_rev.time, g_rev.damping, 0.0f)) { printf("fx: init failed\n"); return 1; }
    memset(&bus, 0, sizeof bus);
    bus.cb = rev_cb; bus.ctx = &g_rev; bus.hold = 21;
    for (f = 0; f < 32000 / AMIX_FRAME * 8; ++f) {          /* 8 seconds */
        int i;
        memset(ch, 0, sizeof ch); memset(mix, 0, sizeof mix);
        if (f == 0) { ch[0] = 20000; ch[AMIX_FRAME] = 20000; }
        vr_run_aux(&bus, ch, mix);
        for (i = 0; i < AMIX_FRAME * 2; ++i) {
            if (!isfinite(mix[i])) { printf("fx: non-finite output\n"); bad = 1; }
            if (f < 40) early += (double) mix[i] * mix[i]; else if (f >= 32000 / AMIX_FRAME * 5) late += (double) mix[i] * mix[i];
            if ((double) mix[i] * mix[i] > peak_energy) peak_energy = (double) mix[i] * mix[i];
        }
    }
    runs_after_silence = bus.runs;
    if (early < 1e-6) { printf("fx: no tail (early %g)\n", early); bad = 1; }
    if (late > early * 1e-4) { printf("fx: tail did not decay (early %g late %g)\n", early, late); bad = 1; }
    if (runs_after_silence >= (uint32_t) (32000 / AMIX_FRAME * 8)) { printf("fx: gate never closed (%u runs)\n", runs_after_silence); bad = 1; }
    memset(ch, 0, sizeof ch); ch[3] = 9000; memset(mix, 0, sizeof mix);
    vr_run_aux(&bus, ch, mix);
    if (bus.runs != runs_after_silence + 1) { printf("fx: gate did not reopen on a send\n"); bad = 1; }
    vfx_reverb_free(r);
    printf("%-34s runs=%u of %d frames : %s\n", "reverb (impulse, gate, decay)", runs_after_silence, 32000 / AMIX_FRAME * 8, bad ? "FAIL" : "ok");
    return bad;
}

static double now_s(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec * 1e-9; }

/* How long the game's interrupt lock is held per frame, new vs old: old = the whole frame; new = snapshot + commit (the mix in between is unlocked). */
static void phase_bench(int voices_n, int frames)
{
    int i, f;
    int16_t out[320];
    double snap = 0, mixt = 0, commit = 0, t;
    g_rng = 777;
    for (i = 0; i < (int) ARAM_SIZE; ++i) g_aram[i] = (uint8_t) rnd();
    for (i = 0; i < 64; ++i) {
        if (i < voices_n) { randomize_voice(i, 1); g_new[i].voice.pb.state = 1; g_new[i].voice.pb.addr.loopFlag = 1; g_new[i].end_address = g_new[i].current_address + 60000;
                            if (g_new[i].voice.pb.addr.format == AMIX_FMT_ADPCM) { g_new[i].end_address &= ~15u; g_new[i].end_address += 15; } g_new[i].loop_address = g_new[i].current_address & ~15u; }
        else memset(&g_new[i], 0, sizeof(g_new[i]));
    }
    for (f = 0; f < frames; ++f) {
        t = now_s(); vr_snapshot(&g_ctx, g_new, g_epoch, 0, 0); snap += now_s() - t;
        t = now_s(); vr_mix(&g_ctx, g_aram, ARAM_SIZE); mixt += now_s() - t;
        t = now_s(); vr_commit(&g_ctx, g_new, g_epoch, &g_aux_a, &g_aux_b, out); commit += now_s() - t;
        ++g_epoch;
    }
    printf("lock-held per frame, %2d voices: snapshot %5.2f us + commit %5.2f us = %5.2f us locked; mix %7.2f us unlocked  (old code: %7.2f us locked)\n",
           voices_n, snap / frames * 1e6, commit / frames * 1e6, (snap + commit) / frames * 1e6, mixt / frames * 1e6, (snap + commit + mixt) / frames * 1e6);
}

static int g_bench_which;   /* 0 both, 1 ref only, 2 new only (instruction counting with callgrind) */
static void bench(int voices_n, int frames, const char* name)
{
    int16_t a[320], b[320];
    int i, f, rep;
    double best_ref = 1e9, best_new = 1e9;
    uint64_t sum_a = 0, sum_b = 0;
    for (rep = 0; rep < (g_bench_which ? 1 : 3); ++rep) {
        double t0, t1, t2;
        g_rng = 12345;
        for (i = 0; i < (int) ARAM_SIZE; ++i) g_aram[i] = (uint8_t) rnd();
        memcpy(ref_aram, g_aram, ARAM_SIZE);
        for (i = 0; i < 64; ++i) {
            if (i < voices_n) {
                randomize_voice(i, 1);
                g_new[i].voice.pb.state = 1;
                g_new[i].voice.pb.addr.loopFlag = 1;
                g_new[i].end_address = g_new[i].current_address + 60000; g_new[i].loop_address = g_new[i].current_address;
                if (g_new[i].voice.pb.addr.format == AMIX_FMT_ADPCM) { g_new[i].end_address &= ~15u; g_new[i].end_address += 15; }
                vr_set_pair(&g_new[i].voice.pb.addr.endAddressHi, &g_new[i].voice.pb.addr.endAddressLo, g_new[i].end_address);
                g_new[i].voice.pb.ve.currentDelta = 0;
            } else memset(&g_new[i], 0, sizeof(g_new[i]));
            sync_ref_from_new(i);
        }
        t0 = now_s();
        for (f = 0; f < frames && g_bench_which != 2; ++f) { ref_render_frame(a); sum_a += (uint64_t) (uint16_t) a[f % 320]; }
        t1 = now_s();
        for (f = 0; f < frames && g_bench_which != 1; ++f) { render_new(b); sum_b += (uint64_t) (uint16_t) b[f % 320]; }
        t2 = now_s();
        if (t1 - t0 < best_ref) best_ref = t1 - t0;
        if (t2 - t1 < best_new) best_new = t2 - t1;
    }
    printf("bench %-22s ref %7.2f us/frame   new %7.2f us/frame   speedup %.2fx   (checksums %s)\n", name,
           best_ref / frames * 1e6, best_new / frames * 1e6, best_ref / best_new, sum_a == sum_b ? "match" : "DIFFER");
}

int main(int argc, char** argv)
{
    int bad = 0, bench_only = argc > 1 && !strcmp(argv[1], "bench-only");
    g_aram = (uint8_t*) malloc(ARAM_SIZE);
    ref_aram = (uint8_t*) malloc(ARAM_SIZE);
    if (argc > 1 && !strcmp(argv[1], "count-ref")) { g_bench_which = 1; bench(24, 200, "count"); return 0; }
    if (argc > 1 && !strcmp(argv[1], "count-new")) { g_bench_which = 2; bench(24, 200, "count"); return 0; }
    if (!bench_only) {
        bad |= run_equivalence(0, 3000, 64, 1, "random, 64 voices, extremes");
        bad |= run_equivalence(0, 3000, 16, 2, "random, 16 voices, extremes");
        bad |= run_equivalence(0, 3000, 3, 3, "random, 3 voices (ends, loops)");
        bad |= run_equivalence(1, 3000, 24, 4, "realistic, 24 voices");
        bad |= run_equivalence(1, 3000, 64, 5, "realistic, 64 voices");
        bad |= run_equivalence(2, 3000, 24, 6, "quiet realistic, 24 voices");
        bad |= run_equivalence(2, 3000, 64, 7, "quiet realistic, 64 voices");
        { int s; for (s = 0; s < 40; ++s) { char n[48]; snprintf(n, sizeof n, "random seed %d", s + 100); bad |= run_equivalence(s % 3, 300, 8 + s, 100 + s, n); } }
        bad |= run_gen_test();
        bad |= run_fx_test();
        printf("%s\n", bad ? "RESULT: FAIL" : "RESULT: PASS (all identical)");
    }
    phase_bench(8, 4000); phase_bench(24, 3000); phase_bench(64, 2000);
    bench(8, 4000, "8 voices");
    bench(24, 3000, "24 voices (busy match)");
    bench(48, 2000, "48 voices");
    return bad;
}
