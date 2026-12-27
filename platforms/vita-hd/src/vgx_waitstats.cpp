// Melee HD: the render thread's GPU / kernel waits, for the vgx back end's "stutter:" and be-split lines (becut).  A trimmed port of Galaxy 3.1.2's
// vita/vgx-game/wait_wrap.cpp (waits only: no shader sentinel, no census hooks).  The back end reads vgxvita_waitStats_v1/_v2 and vgxvita_ringStats_v1 through weak
// references and starts the counting on its own thread (vgxvita_waitStatsStart_v2, at Init).
//
// This file only runs when the link wraps the calls (hd-link.sh in melee/build/hd/becut.patch adds
//   -Wl,--wrap=sceGxmEndScene -Wl,--wrap=sceGxmDisplayQueueAddEntry -Wl,--wrap=sceGxmReserveVertexDefaultUniformBuffer
//   -Wl,--wrap=sceGxmReserveFragmentDefaultUniformBuffer -Wl,--wrap=sceGxmTransferFinish -Wl,--wrap=sceGxmDraw -Wl,--wrap=sceKernelWaitSema
//   -Wl,--wrap=sceKernelDelayThread -Wl,--wrap=sceGxmFinish -Wl,--wrap=sceGxmBeginScene -Wl,--wrap=sceGxmNotificationWait):
// the wrapped references are what pull this object out of libglue.a (the back end's own references are weak), so without the flags nothing here is linked and
// the be-split simply has no wait columns.  Counted only on the thread that called vgxvita_waitStatsStart_*: vitaGL's GPU-timer watcher waits all the time.
//   sceGxmDisplayQueueAddEntry   the swap (blocks when the display queue is full: vsync / GPU behind)
//   sceGxmEndScene               scene end
//   sceGxmReserve*UniformBuffer  vitaGL's uniform ring (waits when the GPU still reads it)
//   sceGxmTransferFinish         texture transfers
//   sceGxmFinish / BeginScene / NotificationWait   a wait for all GPU work / a scene waiting for a slot / fences
//   sceKernelWaitSema / DelayThread   the render thread's own sleeps
#include <psp2/gxm.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <atomic>
#include <cstdint>
#include <type_traits>

namespace {
enum : unsigned {
    kCompiles, kCompileUs, kFinishes, kFinishUs, kSceneUs, kSlowScenes, kFenceUs, kFences, // (v1: out[8]; the compiler entries stay 0 here)
    kEndSceneUs, kEndScenes, kDispUs, kDisps, kResUs, kReserves, kXferUs, kXfers, kSemaUs, kSemas, kDelayUs, kDelays, kDrawUs, kDraws,
    kCount
};
constexpr unsigned kV1 = 8;
std::atomic<int> g_on{0};     // 0 off, 1 waits, 2 also every sceGxmDraw's own time
std::atomic<int> g_thread{-1};
std::atomic<uint32_t> g_lo[kCount], g_hi[kCount]; // 64-bit sums as two 32-bit halves (no 64-bit atomics on the ARM)
void Add(unsigned k, uint64_t v) {
    const uint32_t add = static_cast<uint32_t>(v);
    const uint32_t before = g_lo[k].fetch_add(add, std::memory_order_relaxed);
    uint32_t hi = static_cast<uint32_t>(v >> 32);
    if (static_cast<uint32_t>(before + add) < before) ++hi;
    if (hi) g_hi[k].fetch_add(hi, std::memory_order_relaxed);
}
constexpr uint64_t kSlowUs = 300;   // a call that does not wait takes 1-5 us
uint32_t g_slow[2], g_slowUs[2], g_slowMax[2]; // (0 reserve, 1 draw) written on the render thread only
inline void NoteSlow(unsigned k, uint64_t us) {
    if (us < kSlowUs) return;
    ++g_slow[k]; g_slowUs[k] += static_cast<uint32_t>(us);
    if (us > g_slowMax[k]) g_slowMax[k] = static_cast<uint32_t>(us);
}
inline bool Mine() { return g_on.load(std::memory_order_relaxed) != 0 && sceKernelGetThreadId() == g_thread.load(std::memory_order_relaxed); }
inline uint64_t NowUs() { return sceKernelGetProcessTimeWide(); }
uint64_t Read(unsigned k) {
    uint32_t hi = g_hi[k].load(std::memory_order_relaxed), lo = g_lo[k].load(std::memory_order_relaxed);
    const uint32_t again = g_hi[k].load(std::memory_order_relaxed);
    if (again != hi) { hi = again; lo = g_lo[k].load(std::memory_order_relaxed); } // (a carry in between: read once more)
    return (static_cast<uint64_t>(hi) << 32) | lo;
}
} // namespace

extern "C" {
void vgxvita_waitStatsStart_v1(int on) {
    g_thread.store(sceKernelGetThreadId(), std::memory_order_relaxed);
    g_on.store(on ? 1 : 0, std::memory_order_relaxed);
}
void vgxvita_waitStatsStart_v2(int mode) {
    g_thread.store(sceKernelGetThreadId(), std::memory_order_relaxed);
    g_on.store(mode < 0 ? 0 : (mode > 2 ? 2 : mode), std::memory_order_relaxed);
}
void vgxvita_waitStats_v1(uint64_t out[8]) { for (unsigned k = 0; k < kV1; ++k) out[k] = Read(k); }
unsigned vgxvita_waitStats_v2(uint64_t* out, unsigned n) {
    const unsigned m = n < kCount ? n : static_cast<unsigned>(kCount);
    for (unsigned k = 0; k < m; ++k) out[k] = Read(k);
    return m;
}
void vgxvita_ringStats_v1(uint32_t out[6], int reset) {
    out[0] = g_slow[0]; out[1] = g_slowUs[0]; out[2] = g_slowMax[0]; out[3] = g_slow[1]; out[4] = g_slowUs[1]; out[5] = g_slowMax[1];
    if (reset) { g_slow[0] = g_slow[1] = g_slowUs[0] = g_slowUs[1] = g_slowMax[0] = g_slowMax[1] = 0; }
}

decltype(sceGxmEndScene) __real_sceGxmEndScene;
decltype(sceGxmDisplayQueueAddEntry) __real_sceGxmDisplayQueueAddEntry;
decltype(sceGxmReserveVertexDefaultUniformBuffer) __real_sceGxmReserveVertexDefaultUniformBuffer;
decltype(sceGxmReserveFragmentDefaultUniformBuffer) __real_sceGxmReserveFragmentDefaultUniformBuffer;
decltype(sceGxmTransferFinish) __real_sceGxmTransferFinish;
decltype(sceGxmDraw) __real_sceGxmDraw;
decltype(sceKernelWaitSema) __real_sceKernelWaitSema;
decltype(sceKernelDelayThread) __real_sceKernelDelayThread;
decltype(sceGxmFinish) __real_sceGxmFinish;
decltype(sceGxmBeginScene) __real_sceGxmBeginScene;
decltype(sceGxmNotificationWait) __real_sceGxmNotificationWait;

int __wrap_sceGxmEndScene(SceGxmContext* c, const SceGxmNotification* v, const SceGxmNotification* f) {
    if (!Mine()) return __real_sceGxmEndScene(c, v, f);
    const uint64_t t0 = NowUs();
    const int r = __real_sceGxmEndScene(c, v, f);
    Add(kEndScenes, 1); Add(kEndSceneUs, NowUs() - t0);
    return r;
}
int __wrap_sceGxmDisplayQueueAddEntry(SceGxmSyncObject* oldBuffer, SceGxmSyncObject* newBuffer, const void* callbackData) {
    if (!Mine()) return __real_sceGxmDisplayQueueAddEntry(oldBuffer, newBuffer, callbackData);
    const uint64_t t0 = NowUs();
    const int r = __real_sceGxmDisplayQueueAddEntry(oldBuffer, newBuffer, callbackData);
    Add(kDisps, 1); Add(kDispUs, NowUs() - t0);
    return r;
}
int __wrap_sceGxmReserveVertexDefaultUniformBuffer(SceGxmContext* c, void** buffer) {
    if (!Mine()) return __real_sceGxmReserveVertexDefaultUniformBuffer(c, buffer);
    const uint64_t t0 = NowUs();
    const int r = __real_sceGxmReserveVertexDefaultUniformBuffer(c, buffer);
    { const uint64_t d = NowUs() - t0; Add(kReserves, 1); Add(kResUs, d); NoteSlow(0, d); }
    return r;
}
int __wrap_sceGxmReserveFragmentDefaultUniformBuffer(SceGxmContext* c, void** buffer) {
    if (!Mine()) return __real_sceGxmReserveFragmentDefaultUniformBuffer(c, buffer);
    const uint64_t t0 = NowUs();
    const int r = __real_sceGxmReserveFragmentDefaultUniformBuffer(c, buffer);
    { const uint64_t d = NowUs() - t0; Add(kReserves, 1); Add(kResUs, d); NoteSlow(0, d); }
    return r;
}
int __wrap_sceGxmTransferFinish(void) {
    if (!Mine()) return __real_sceGxmTransferFinish();
    const uint64_t t0 = NowUs();
    const int r = __real_sceGxmTransferFinish();
    Add(kXfers, 1); Add(kXferUs, NowUs() - t0);
    return r;
}
int __wrap_sceGxmDraw(SceGxmContext* c, SceGxmPrimitiveType t, SceGxmIndexFormat f, const void* idx, unsigned int n) {
    if (g_on.load(std::memory_order_relaxed) < 2 || !Mine()) return __real_sceGxmDraw(c, t, f, idx, n);
    const uint64_t t0 = NowUs();
    const int r = __real_sceGxmDraw(c, t, f, idx, n);
    { const uint64_t d = NowUs() - t0; Add(kDraws, 1); Add(kDrawUs, d); NoteSlow(1, d); }
    return r;
}
int __wrap_sceKernelWaitSema(SceUID sema, int need, unsigned int* timeout) {
    if (!Mine()) return __real_sceKernelWaitSema(sema, need, timeout);
    const uint64_t t0 = NowUs();
    const int r = __real_sceKernelWaitSema(sema, need, timeout);
    Add(kSemas, 1); Add(kSemaUs, NowUs() - t0);
    return r;
}
int __wrap_sceKernelDelayThread(SceUInt usec) {
    if (!Mine()) return __real_sceKernelDelayThread(usec);
    const uint64_t t0 = NowUs();
    const int r = __real_sceKernelDelayThread(usec);
    Add(kDelays, 1); Add(kDelayUs, NowUs() - t0);
    return r;
}
void __wrap_sceGxmFinish(SceGxmContext* context) {
    if (!Mine()) { __real_sceGxmFinish(context); return; }
    const uint64_t t0 = NowUs();
    __real_sceGxmFinish(context);
    Add(kFinishes, 1); Add(kFinishUs, NowUs() - t0);
}
int __wrap_sceGxmBeginScene(SceGxmContext* context, unsigned int flags, const SceGxmRenderTarget* target, const SceGxmValidRegion* region,
                            SceGxmSyncObject* vertexSync, SceGxmSyncObject* fragmentSync, const SceGxmColorSurface* color,
                            const SceGxmDepthStencilSurface* depth) {
    if (!Mine()) return __real_sceGxmBeginScene(context, flags, target, region, vertexSync, fragmentSync, color, depth);
    const uint64_t t0 = NowUs();
    const int result = __real_sceGxmBeginScene(context, flags, target, region, vertexSync, fragmentSync, color, depth);
    const uint64_t us = NowUs() - t0;
    Add(kSceneUs, us);
    if (us >= 1000) Add(kSlowScenes, 1);
    return result;
}
int __wrap_sceGxmNotificationWait(const SceGxmNotification* notification) {
    if (!Mine()) return __real_sceGxmNotificationWait(notification);
    const uint64_t t0 = NowUs();
    const int result = __real_sceGxmNotificationWait(notification);
    Add(kFences, 1); Add(kFenceUs, NowUs() - t0);
    return result;
}
}

static_assert(std::is_same_v<decltype(&__wrap_sceGxmFinish), decltype(&sceGxmFinish)>);
static_assert(std::is_same_v<decltype(&__wrap_sceGxmBeginScene), decltype(&sceGxmBeginScene)>);
static_assert(std::is_same_v<decltype(&__wrap_sceGxmNotificationWait), decltype(&sceGxmNotificationWait)>);
static_assert(std::is_same_v<decltype(&__wrap_sceGxmEndScene), decltype(&sceGxmEndScene)>);
static_assert(std::is_same_v<decltype(&__wrap_sceGxmDisplayQueueAddEntry), decltype(&sceGxmDisplayQueueAddEntry)>);
static_assert(std::is_same_v<decltype(&__wrap_sceGxmReserveVertexDefaultUniformBuffer), decltype(&sceGxmReserveVertexDefaultUniformBuffer)>);
static_assert(std::is_same_v<decltype(&__wrap_sceGxmReserveFragmentDefaultUniformBuffer), decltype(&sceGxmReserveFragmentDefaultUniformBuffer)>);
static_assert(std::is_same_v<decltype(&__wrap_sceGxmTransferFinish), decltype(&sceGxmTransferFinish)>);
static_assert(std::is_same_v<decltype(&__wrap_sceGxmDraw), decltype(&sceGxmDraw)>);
static_assert(std::is_same_v<decltype(&__wrap_sceKernelWaitSema), decltype(&sceKernelWaitSema)>);
static_assert(std::is_same_v<decltype(&__wrap_sceKernelDelayThread), decltype(&sceKernelDelayThread)>);
