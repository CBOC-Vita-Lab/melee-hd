// Melee HD (L-gxm, 18 Dec 2026): GXV_BE_WARM, a helper core that reads the command buffer's draw records and uniform arena just ahead
// of the vgx back end (core 1), so that the back end finds those lines in the shared L2 / another core's L1 instead of main memory.
// The render-thread sampler (GXV_SAMPLER) showed the back end stalled on exactly these first touches (the uniform shadow copy alone was
// ~16 % of its time, at ~270 cycles a 32-byte line). The data were written by the front end on core 2 a picture earlier.
//
//   GXV_BE_WARM=<affinity mask> (default 0 = off), e.g. 0x80000 = core 3 (with CapUnlocker), 0x40000 = core 2. The helper runs at a
//   low priority, only reads (one load a line, PLD a few lines ahead), and gives up as soon as the next picture's buffer is handed in.
// Reads only: nothing it does changes what the back end draws. Off: one getenv at the first picture.
#include <psp2/kernel/threadmgr.h>
#include <psp2/kernel/processmgr.h>
#include <atomic>
#include <cstdint>
#include <cstdlib>
#include <cstdio>

extern "C" void port_log_summary(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

namespace {
std::atomic<uint32_t> g_gen{0};
const uint8_t* volatile g_a = nullptr;
const uint8_t* volatile g_b = nullptr;
volatile uint32_t g_aBytes = 0, g_bBytes = 0;
SceUID g_sema = -1;
int g_state = -1; // -1 not read yet, 0 off, 1 on
uint32_t g_kicks = 0, g_done = 0, g_abandoned = 0;
uint64_t g_lines = 0;
volatile uint32_t g_sink = 0;

int WarmMain(SceSize, void*) {
    for (;;) {
        if (sceKernelWaitSema(g_sema, 1, nullptr) < 0) return 0;
        const uint32_t gen = g_gen.load(std::memory_order_acquire);
        const uint8_t* a = g_a;
        const uint8_t* b = g_b;
        const uint32_t aL = g_aBytes >> 5, bL = g_bBytes >> 5;
        if (!a && !b) continue;
        // the two streams, interleaved in proportion (both are in about the order the back end reads them)
        uint32_t i = 0, j = 0, sum = 0, n = 0;
        bool abandoned = false;
        while (i < aL || j < bL) {
            const bool takeA = j >= bL || (i < aL && static_cast<uint64_t>(i) * bL <= static_cast<uint64_t>(j) * aL);
            const uint8_t* p = takeA ? a + (static_cast<uintptr_t>(i++) << 5) : b + (static_cast<uintptr_t>(j++) << 5);
            __builtin_prefetch(p + 8 * 32);
            sum += *reinterpret_cast<const volatile uint32_t*>(p);
            if ((++n & 63u) == 0 && g_gen.load(std::memory_order_relaxed) != gen) { abandoned = true; break; }
        }
        g_sink = sum;
        g_lines += n;
        if (abandoned) ++g_abandoned; else ++g_done;
    }
}
bool Start() {
    const char* e = getenv("GXV_BE_WARM");
    const long mask = e && *e ? strtol(e, nullptr, 0) : 0;
    if (mask <= 0) return false;
    g_sema = sceKernelCreateSema("melee_bewarm", 0, 0, 1, nullptr);
    if (g_sema < 0) { port_log_summary("be-warm: no semaphore (0x%08x): off", static_cast<unsigned>(g_sema)); return false; }
    // priority 0xA0: below the game's threads, so it only uses idle time on its core
    const SceUID t = sceKernelCreateThread("melee_bewarm", WarmMain, 0xA0, 64 * 1024, 0, static_cast<int>(mask), nullptr);
    if (t < 0 || sceKernelStartThread(t, 0, nullptr) < 0) {
        port_log_summary("be-warm: thread did not start (0x%08x): off", static_cast<unsigned>(t));
        if (t >= 0) sceKernelDeleteThread(t);
        sceKernelDeleteSema(g_sema);
        g_sema = -1;
        return false;
    }
    port_log_summary("be-warm: GXV_BE_WARM=0x%lx: a helper reads each command buffer's draw records and uniform arena ahead of the back end", mask);
    return true;
}
} // namespace

// The back end, at the start of executing a command buffer (vgx_backend_gl.cpp ExecuteFrame): a = the draw records, b = the uniform arena.
extern "C" void vgx_gxm_warm_kick(const void* a, uint32_t aBytes, const void* b, uint32_t bBytes) {
    if (__builtin_expect(g_state == 0, 1)) return;
    if (g_state < 0) { g_state = Start() ? 1 : 0; if (!g_state) return; }
    g_a = static_cast<const uint8_t*>(a);
    g_aBytes = aBytes;
    g_b = static_cast<const uint8_t*>(b);
    g_bBytes = bBytes;
    g_gen.fetch_add(1, std::memory_order_release);
    sceKernelSignalSema(g_sema, 1);
    if ((++g_kicks % 600u) == 0)
        port_log_summary("be-warm: %u buffers, %u read through, %u overtaken by the next, %llu lines", g_kicks, g_done, g_abandoned, static_cast<unsigned long long>(g_lines));
}
