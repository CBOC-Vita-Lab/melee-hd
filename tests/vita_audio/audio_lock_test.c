/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The real platforms/vita-hd/src/audio.c on the host, with pthread stand-ins for the kernel: the mixer and output threads run against a game
 * thread that plays voices, changes effects, holds the "interrupt" lock for long stretches (forcing ring top-ups) and finally quits.
 * Checks: lock order (the interrupt lock is never waited for while the effects' lock is held), the threads finish (no deadlock), and audio
 * comes out.  Built with ThreadSanitizer by run.sh where the toolchain has it. */
#include <pthread.h>
#include <sched.h>
#include <stdarg.h>
#include <time.h>
#include <unistd.h>

static __thread int t_holds_fx, t_irq_depth, t_irq_audio;
static int g_order_fail;
#define VITA_AUDIO_FX_HOOK(held) (t_holds_fx = (held))
#include "audio.c"

#define CHECK(c, m) do { if (!(c)) { printf("FAIL: %s\n", m); exit(1); } } while (0)

/* ---- "interrupt" lock, as platforms/vita-hd/src/os.c ---------------------- */
static pthread_mutex_t g_irq = PTHREAD_MUTEX_INITIALIZER;
static void irq_order(void) { if (t_holds_fx) __atomic_store_n(&g_order_fail, 1, __ATOMIC_RELAXED); }
void melee_vita_irq_init(SceUID t) { (void) t; }
int melee_vita_irq_try_enter_audio(void)
{
    irq_order();        /* even a try while holding fx is the wrong order: the commit step loops on this */
    if (pthread_mutex_trylock(&g_irq) != 0) return 0;
    t_irq_audio = 1;
    return 1;
}
void melee_vita_irq_leave_audio(void) { t_irq_audio = 0; pthread_mutex_unlock(&g_irq); }
BOOL OSDisableInterrupts(void)
{
    BOOL enabled;
    if (t_irq_audio) return FALSE;
    enabled = t_irq_depth == 0;
    if (enabled) { irq_order(); pthread_mutex_lock(&g_irq); }
    ++t_irq_depth;
    return enabled;
}
BOOL OSRestoreInterrupts(BOOL enabled)
{
    if (t_irq_audio) return FALSE;
    if (enabled) { t_irq_depth = 0; pthread_mutex_unlock(&g_irq); }
    else if (t_irq_depth > 1) --t_irq_depth;
    return TRUE;
}

/* ---- kernel stand-ins ----------------------------------------------------- */
uint64_t sceKernelGetProcessTimeWide(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000000u + (uint64_t) ts.tv_nsec / 1000u;
}
int sceKernelDelayThread(SceUInt us) { usleep(us); return 0; }
static struct { pthread_t th; SceKernelThreadEntry fn; int used, started; } g_threads[8];
SceUID sceKernelCreateThread(const char* n, SceKernelThreadEntry fn, int p, SceSize s, SceUInt a, int c, const void* o)
{
    int i;
    (void) n; (void) p; (void) s; (void) a; (void) c; (void) o;
    for (i = 1; i < 8; ++i) if (!g_threads[i].used) { g_threads[i].used = 1; g_threads[i].fn = fn; return i; }
    return -1;
}
static void* thread_main(void* p) { g_threads[(intptr_t) p].fn(0, NULL); return NULL; }
int sceKernelStartThread(SceUID id, SceSize s, void* a)
{
    (void) s; (void) a;
    g_threads[id].started = 1;
    return pthread_create(&g_threads[id].th, NULL, thread_main, (void*) (intptr_t) id) ? -1 : 0;
}
int sceKernelWaitThreadEnd(SceUID id, int* st, SceUInt* to)
{
    (void) st; (void) to;
    if (g_threads[id].started) { pthread_join(g_threads[id].th, NULL); g_threads[id].started = 0; }
    return 0;
}
int sceKernelDeleteThread(SceUID id) { g_threads[id].used = 0; return 0; }
SceUID sceKernelGetThreadId(void) { return 1; }
int sceKernelGetThreadInfo(SceUID id, SceKernelThreadInfo* i) { (void) id; (void) i; return -1; }
static pthread_mutex_t g_sm = PTHREAD_MUTEX_INITIALIZER;
static int g_signals;
SceUID sceKernelCreateSema(const char* n, SceUInt a, int i, int m, void* o) { (void) n; (void) a; (void) i; (void) m; (void) o; return 7; }
int sceKernelDeleteSema(SceUID id) { (void) id; return 0; }
int sceKernelSignalSema(SceUID id, int n) { (void) id; (void) n; pthread_mutex_lock(&g_sm); g_signals = 1; pthread_mutex_unlock(&g_sm); return 0; }
int sceKernelWaitSema(SceUID id, int n, SceUInt* to)
{
    SceUInt waited = 0;
    (void) id; (void) n;
    for (;;) {
        int got;
        pthread_mutex_lock(&g_sm); got = g_signals; g_signals = 0; pthread_mutex_unlock(&g_sm);
        if (got || (to != NULL && waited >= *to)) return got ? 0 : -1;
        usleep(200); waited += 200;
    }
}
static unsigned long g_grains, g_loud;
int sceAudioOutOpenPort(int a, int b, int c, int d) { (void) a; (void) b; (void) c; (void) d; return 3; }
int sceAudioOutOutput(int port, const void* buf)
{
    const int16_t* p = buf;
    int i;
    (void) port;
    if (p != NULL) {
        for (i = 0; i < 512; ++i) if (p[i] > 100 || p[i] < -100) { ++g_loud; break; }
        ++g_grains;
    }
    usleep(2000);       /* a grain is 8 ms on the console: four times real time here */
    return 0;
}
int sceAudioOutReleasePort(int p) { (void) p; return 0; }
int sceAudioOutSetVolume(int p, SceAudioOutChannelFlag f, int* v) { (void) p; (void) f; (void) v; return 0; }
int sceAudioOutGetRestSample(int p) { (void) p; return 0; }

/* ---- platform stand-ins --------------------------------------------------- */
int melee_fpu_fz;
int melee_cfg_int(const char* k, int d) { (void) k; return d; }
static MeleeOptions g_opt;
const MeleeOptions* melee_options_get(void) { g_opt.reverb = 1; return &g_opt; }
int melee_cores_place_self(MeleeRole r) { (void) r; return 0; }
int melee_cores_mask(MeleeRole r) { (void) r; return 0; }
int melee_cores_priority(MeleeRole r) { (void) r; return 0; }
void melee_vita_opening_audio_mix(int16_t* o, uint32_t n) { (void) o; (void) n; }
void melee_vita_log_info(const char* f, ...) { (void) f; }
void melee_hd_renderer_notify_write(const void* p, size_t n) { (void) p; (void) n; }
void melee_vita_prof_add(int z, u64 us) { (void) z; (void) us; }

/* ---- the game ------------------------------------------------------------- */
static unsigned g_callbacks;
static void ax_callback(void) { ++g_callbacks; }
static void arq_done(ARQRequest* r) { r->owner = 0; }

static uint16_t be(uint16_t v) { return (uint16_t) (v >> 8 | v << 8); }
static AXVPB* play(uint32_t start_nibble)
{
    AXVPB* v = AXAcquireVoice(10, NULL, 0);
    AXPBADDR a;
    AXPBMIX m;
    AXPBVE ve;
    AXPBADPCM ad;
    AXPBSRC src;
    CHECK(v != NULL, "voice");
    memset(&a, 0, sizeof(a)); memset(&m, 0, sizeof(m)); memset(&ve, 0, sizeof(ve)); memset(&ad, 0, sizeof(ad)); memset(&src, 0, sizeof(src));
    a.loopFlag = be(1); a.format = be(AMIX_FMT_PCM16);
    a.currentAddressLo = be((uint16_t) start_nibble); a.loopAddressLo = be((uint16_t) start_nibble); a.endAddressLo = be((uint16_t) (start_nibble + 4000));
    m.vL = m.vR = 4000; m.vAuxAL = m.vAuxAR = 3000; m.vAuxBL = m.vAuxBR = 2000;
    ve.currentVolume = 20000;
    src.ratioHi = 1;
    AXSetVoiceAddr(v, &a); AXSetVoiceAdpcm(v, &ad); AXSetVoiceSrc(v, &src); AXSetVoiceMix(v, &m); AXSetVoiceVe(v, &ve);
    AXSetVoiceState(v, 1);
    return v;
}

static int g_done;
static void* watchdog(void* p)
{
    int i;
    (void) p;
    for (i = 0; i < 1200 && !__atomic_load_n(&g_done, __ATOMIC_ACQUIRE); ++i) usleep(50000);
    if (!__atomic_load_n(&g_done, __ATOMIC_ACQUIRE)) { printf("FAIL: deadlock (60 s)\n"); _exit(1); }
    return NULL;
}

int main(void)
{
    static u8 main_ram[0x10000];
    static ARQRequest req[600];
    struct AXFX_REVERBHI rev;
    struct AXFX_DELAY del;
    AXVPB* v[8];
    pthread_t wd;
    int i, frame;
    pthread_create(&wd, NULL, watchdog, NULL);
    ARInit(NULL, 0);
    for (i = 0; i < 0x10000; ++i) main_ram[i] = (u8) ((i * 37) ^ (i >> 7));
    AXRegisterCallback(ax_callback);
    AXInit();
    memset(&rev, 0, sizeof(rev)); rev.coloration = 0.5f; rev.mix = 0.5f; rev.time = 1.0f; rev.damping = 0.5f; rev.crosstalk = 0.2f;
    memset(&del, 0, sizeof(del)); for (i = 0; i < 3; ++i) { del.delay[i] = 50; del.feedback[i] = 40; del.output[i] = 50; }
    CHECK(AXFXReverbHiInit(&rev) == 1, "reverb init");
    CHECK(AXFXDelayInit(&del) == 1, "delay init");
    AXRegisterAuxACallback((void (*)(void*, void*)) AXFXReverbHiCallback, &rev);
    AXRegisterAuxBCallback((void (*)(void*, void*)) AXFXDelayCallback, &del);
    /* more ARQ posts than the ring holds: none may be lost */
    for (i = 0; i < 600; ++i) { req[i].owner = 1; ARQPostRequest(&req[i], 1, ARAM_DIR_MRAM_TO_ARAM, 0, (uintptr_t) main_ram, 0x8000, 0x8000, arq_done); req[i].owner = req[i].owner ? 1 : 0; }
    { const BOOL e = OSDisableInterrupts(); melee_vita_audio_poll(); OSRestoreInterrupts(e); }
    CHECK(!melee_vita_audio_arq_busy(), "arq drained");
    for (i = 0; i < 8; ++i) v[i] = play(0x4000 + i * 100);
    for (frame = 0; frame < 600; ++frame) {
        const BOOL e = OSDisableInterrupts();
        melee_vita_audio_poll();
        if (frame % 40 == 0) usleep(120000);            /* a long critical section: the ring runs low, the next poll tops it up */
        OSRestoreInterrupts(e);
        AXSetVoiceSrcRatio(v[frame & 7], 0.5f + (float) (frame % 5) * 0.25f);
        AXSetVoiceCurrentAddr(v[(frame + 3) & 7], 0x4000 + (u32) (frame & 7) * 100);
        if (frame % 97 == 50) { AXFXReverbHiSettings(&rev); AXFXDelaySettings(&del); }
        if (frame % 151 == 75) { AXFreeVoice(v[frame & 7]); v[frame & 7] = play(0x4000); }
        usleep(1000);
    }
    AXRegisterAuxACallback(NULL, NULL);
    AXRegisterAuxBCallback(NULL, NULL);
    AXFXReverbHiShutdown(&rev);
    AXFXDelayShutdown(&del);
    melee_vita_audio_shutdown();
    __atomic_store_n(&g_done, 1, __ATOMIC_RELEASE);
    pthread_join(wd, NULL);
    CHECK(!g_order_fail, "lock order: the interrupt lock was taken while the effects' lock was held");
    CHECK(g_grains > 100 && g_loud > 100, "no audio came out");
    CHECK(s_stat_frames > 0 && s_stat_topups > 0, "mixer frames and game top-ups must both have happened");
    printf("lock test: %lu grains, %u mixer frames, %u top-ups, %u discards, %u fx skips, %u underruns, %u callbacks : ok\n",
           g_grains, s_stat_frames, s_stat_topups, s_stat_discards, s_stat_fx_skips, s_audio_underruns, g_callbacks);
    return 0;
}
