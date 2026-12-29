// GPU memory pools: CDRAM and mapped LPDDR, one big kernel block each, carved by a first-fit offset allocator with coalescing.
#include "gxm_internal.h"
#include "gxm_copy.h"
#if ML_GXM_ON_VITA
#include <psp2/kernel/dmac.h>
#endif
#include <algorithm>
#include <atomic>
#include <cstdlib>
#if !ML_GXM_ON_VITA
#include <thread>
#endif
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif
#include <map>
#include <deque>
#include <vector>

extern "C" void* vgx_mapped_arena_take(size_t* bytes);
extern "C" int melee_cores_fourth_available(void) __attribute__((weak));   // vita/src/vita_cores.cpp: the fourth core was proven

namespace vgx { namespace gxm {
namespace {
struct Pool {
    SceUID uid = -1;
    uint8_t* base = nullptr;
    uint32_t size = 0;
    std::map<uint32_t, uint32_t> freeList;   // offset -> size
    uint32_t used = 0;
};
Pool g_pool[POOL_COUNT];
struct Pending { Mem m; uint64_t frame; };
std::deque<Pending> g_pending;
bool g_up = false;
uint32_t g_cdramFallbacks = 0;                 // CDRAM allocations that did not fit and went to LPDDR (a texture there samples slower; this makes the cause visible)
uint64_t g_cdramFallbackBytes = 0;
struct UsseAllocRec { SceUID uid = -1; void* base = nullptr; bool fragment = false; };
std::vector<UsseAllocRec> g_usse;

bool MakeBlock(Pool& p, const char* name, SceKernelMemBlockType type, uint32_t bytes, uint32_t gran) {
    bytes = (bytes + gran - 1) & ~(gran - 1);
    p.uid = sceKernelAllocMemBlock(name, type, bytes, nullptr);
    if (p.uid < 0) return false;
    void* base = nullptr;
    if (sceKernelGetMemBlockBase(p.uid, &base) < 0 ||
        sceGxmMapMemory(base, bytes, static_cast<SceGxmMemoryAttribFlags>(SCE_GXM_MEMORY_ATTRIB_READ | SCE_GXM_MEMORY_ATTRIB_WRITE)) < 0) {
        sceKernelFreeMemBlock(p.uid);          // a block that was taken but not usable must not stay allocated while the next, smaller request runs
        p.uid = -1;
        return false;
    }
    p.base = static_cast<uint8_t*>(base);
    p.size = bytes;
    p.freeList.clear();
    p.freeList[0] = bytes;
    p.used = 0;
    return true;
}
// Small LPDDR blocks (static vertex / index buffers, draw records) come and go by the hundred per picture where the game rebuilds its meshes. The offset map
// walks every hole from the start for each of them (a tree node per hole, each one a cache miss). So their sizes are rounded to classes (at most 1/8 more) and a
// freed block waits in its class's list for the next one of that size; the map only sees them again when it runs out. GXM_MEMBINS=0: the map alone.
constexpr uint32_t kBinMin = 64, kBinMax = 128u << 10, kBinCount = 96;
std::vector<uint32_t> g_bin[kBinCount];
bool BinsOn() {
    static const bool on = [] { const char* e = ML_TEST_ENV("GXM_MEMBINS"); return !e || std::atoi(e) != 0; }();
    return on;
}
// class c: sizes 64, 72, 80 ... 120, 128, 144 ... (eight steps to the next power of two), each a multiple of 8 -> rounded up to 16
inline uint32_t BinOf(uint32_t size, uint32_t& rounded) {
    if (size < kBinMin) size = kBinMin;
    const uint32_t e = 31u - static_cast<uint32_t>(__builtin_clz(size));          // 2^e <= size
    const uint32_t step = 1u << (e - 3u);
    const uint32_t k = (size - (1u << e) + step - 1u) >> (e - 3u);               // 0..8
    rounded = ((1u << e) + k * step + 15u) & ~15u;
    return (e - 6u) * 8u + k;
}
void Give(Pool& p, uint32_t off, uint32_t size);
void BinsToMap() {
    Pool& p = g_pool[POOL_LPDDR];
    for (uint32_t c = 0; c < kBinCount; ++c) {
        if (g_bin[c].empty()) continue;
        const uint32_t e = 6u + (c >> 3), rounded = ((1u << e) + (c & 7u) * (1u << (e - 3u)) + 15u) & ~15u;
        for (uint32_t off : g_bin[c]) { p.used += rounded; Give(p, off, rounded); }     // (Give takes it off again)
        g_bin[c].clear();
    }
}
bool CarveFrom(Pool& p, size_t size, size_t align, Mem& out, uint8_t kind) {
    if (!p.base) return false;
    if (!size) size = 16;
    if (align < 16) align = 16;
    if ((align & (align - 1)) != 0) return false;
    size = (size + 15) & ~static_cast<size_t>(15);
    for (auto it = p.freeList.begin(); it != p.freeList.end(); ++it) {
        const uint32_t off = it->first, len = it->second;
        const size_t start = (static_cast<size_t>(off) + align - 1) & ~(align - 1);
        if (start + size > static_cast<size_t>(off) + len) continue;
        p.freeList.erase(it);
        if (start > off) p.freeList[off] = static_cast<uint32_t>(start - off);
        if (start + size < static_cast<size_t>(off) + len) p.freeList[static_cast<uint32_t>(start + size)] = static_cast<uint32_t>(static_cast<size_t>(off) + len - (start + size));
        out.ptr = p.base + start;
        out.off = static_cast<uint32_t>(start);
        out.size = static_cast<uint32_t>(size);
        out.pool = kind;
        p.used += static_cast<uint32_t>(size);
        return true;
    }
    return false;
}
void Give(Pool& p, uint32_t off, uint32_t size) {
    p.used -= size;
    auto next = p.freeList.lower_bound(off);
    if (next != p.freeList.begin()) {
        auto prev = std::prev(next);
        if (prev->first + prev->second == off) { off = prev->first; size += prev->second; p.freeList.erase(prev); }
    }
    if (next != p.freeList.end() && off + size == next->first) { size += next->second; p.freeList.erase(next); }
    p.freeList[off] = size;
}
}

// ---- the vertex arenas the GPU reads in place
namespace {
SceUID g_arenaUid = -1;
uint8_t* g_arenaBase = nullptr;
size_t g_arenaEach = 0;
unsigned g_arenaCount = 0, g_arenaTaken = 0;
uint32_t g_arenaRestored = 0;
NoInitBytes g_arenaHeld[kFramesInFlight];       // by frame slot: the arena the slot's picture was drawn from

int ArenaMode() {
    int mode = 0;
    if (const char* e = ML_TEST_ENV("GXM_ARENA")) mode = std::atoi(e);
    return mode;
}
uint8_t* CachedMapped(const char* name, size_t bytes, SceUID& uid, unsigned attr) {
    uid = sceKernelAllocMemBlock(name, SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, bytes, nullptr);
    if (uid < 0) return nullptr;
    void* base = nullptr;
    if (sceKernelGetMemBlockBase(uid, &base) < 0 || !base || sceGxmMapMemory(base, bytes, static_cast<SceGxmMemoryAttribFlags>(attr)) < 0) {
        sceKernelFreeMemBlock(uid);
        uid = -1;
        return nullptr;
    }
    return static_cast<uint8_t*>(base);
}
}
void ArenaInit() {
    if (ArenaMode() <= 0 || g_arenaBase) return;
    if (!G.cfg.cache_flush) { Log("[gxm] vertex arenas in place: no cache write-back call here (kubridge missing or older than 0.3.1): the copy stays"); return; }
    int mb = 4, depth = 3;
    if (const char* e = ML_TEST_ENV("GXM_ARENA_MB")) mb = std::atoi(e);
    if (mb < 1 || mb > 8) mb = 4;
    if (const char* e = std::getenv("MELEE_VGX_QUEUE")) if (*e) depth = std::atoi(e);      // (gx_glue.cpp: default depth=3 picture buffers + front end's own)
    if (depth < 1) depth = 1;
    if (depth > 6) depth = 6;
    const unsigned count = kFramesInFlight + static_cast<unsigned>(depth) + 1u;
    const size_t each = static_cast<size_t>(mb) << 20;
    uint8_t* base = CachedMapped("ml_varena", each * count, g_arenaUid, SCE_GXM_MEMORY_ATTRIB_READ);
#if ML_GXM_ON_VITA
    if (base && reinterpret_cast<uintptr_t>(base) < 0x80000000u) {        // (vgx_draw.cpp BeginVertices takes a lower address for a broken arena)
        sceGxmUnmapMemory(base); sceKernelFreeMemBlock(g_arenaUid); g_arenaUid = -1; base = nullptr;
    }
#endif
    if (!base) { Log("[gxm] vertex arenas in place: %u x %d MB not available: the copy stays", count, mb); return; }
    g_arenaBase = base; g_arenaEach = each; g_arenaCount = count; g_arenaTaken = 0;
    NoInitForeign& r = NoInitForeignRange();
    r.lo = reinterpret_cast<uintptr_t>(base); r.bytes = each * count; r.each = each;
    // Publish all slots in the lock-free atomic bitmask so neither ArenaInit nor ArenaRestore ever touches non-atomic NoInitPendingBlock().
    r.freed.store((1u << count) - 1u, std::memory_order_release);
    for (NoInitBytes& v : g_arenaHeld) {
        v.reserve(each);
    }
    Log("[gxm] vertex arenas in place: %u x %d MB of cached memory at %p, mapped for the GPU", count, mb, static_cast<void*>(base));
}
void ArenaShutdown() {
    if (!g_arenaBase) return;
    // (the front end's buffers may still hold arenas: the block stays with the process; only the GPU lets go of it)
    sceGxmUnmapMemory(g_arenaBase);
    g_arenaCount = 0;
}
bool ArenaOwns(const void* p, size_t bytes) {
    const uintptr_t off = reinterpret_cast<uintptr_t>(p) - reinterpret_cast<uintptr_t>(g_arenaBase);
    const size_t all = g_arenaEach * g_arenaCount;
    return g_arenaCount && off < all && bytes <= all - off;
}
void ArenaFlush(const void* p, size_t bytes) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~static_cast<uintptr_t>(63), e = (reinterpret_cast<uintptr_t>(p) + bytes + 63u) & ~static_cast<uintptr_t>(63);
    G.cfg.cache_flush(reinterpret_cast<const void*>(a), static_cast<uint32_t>(e - a));
}
void ArenaRecycle(NoInitBytes& v, unsigned slot) { v.swap(g_arenaHeld[slot % kFramesInFlight]); }
void ArenaRestore(NoInitBytes& v) {
    NoInitForeign& r = NoInitForeignRange();
    if (!g_arenaCount || !r.freed.load(std::memory_order_acquire) || v.size() > g_arenaEach / 8u * 7u) return;
    NoInitBytes back;
    back.reserve(g_arenaEach);
    if (!ArenaOwns(back.data(), g_arenaEach)) return;            // (somebody else took it)
    v.swap(back);
    ++g_arenaRestored;
}

// ---- the big copy on two cores (GXM_PARCOPY=1; default 0: the back end alone).
// Result on the console, 22 Dec: no gain. mg78 6.30 ms with the helper making 47 % of the pieces, 6.60 ms without: memory is the limit, not the core. Kept as a switch.
// Measured on the console, 22 Dec: 275 - 310 MB/s for one core whatever the destination and the prefetch distance (it waits for the source's cache lines), a
// minigame picture has 2 - 3 MB of vertices: 8 - 11 ms, more than everything else the back end does together. The front end's core has idle time then (it
// waits for the finishing thread half of the picture), so a helper that runs below every renderer thread takes pieces of the same copy. The pieces are taken
// from the END of the source: its last part was written a moment ago and is still in the shared cache; copying forwards would push it out first.
namespace {
constexpr size_t kPiece = 32u << 10, kParMin = 128u << 10;
struct ParJob { uint8_t* dst = nullptr; const uint8_t* src = nullptr; size_t bytes = 0; const uint32_t* want = nullptr; std::atomic<int> next{0}, done{0}; } g_par;   // want: a bit per KB of each piece (null: all of it)
int g_parMode = -1;          // 0 off, 1 on
uint32_t g_parPieces = 0;    // of the pieces, those the helper made (since the last log)
std::atomic<uint32_t> g_parHelped{0};
void ParWork(bool helper) {
    for (;;) {
        const int i = g_par.next.fetch_sub(1, std::memory_order_acq_rel) - 1;
        if (i < 0) return;
        const size_t at = static_cast<size_t>(i) * kPiece;
        const size_t len = std::min(kPiece, g_par.bytes - at);
        const uint32_t want = g_par.want ? g_par.want[i] : ~0u;
        if (want == ~0u) WriteCombineCopy(g_par.dst + at, g_par.src + at, len);
        else for (uint32_t k = 0; k < 32u && k * 1024u < len;) {
            if (!(want >> k & 1u)) { ++k; continue; }
            uint32_t e = k + 1;
            while (e < 32u && (want >> e & 1u)) ++e;
            const size_t a = k * 1024u;
            WriteCombineCopy(g_par.dst + at + a, g_par.src + at + a, std::min<size_t>(e * 1024u, len) - a);
            k = e;
        }
#if ML_GXM_ON_VITA
        __asm__ volatile("dsb" : : : "memory");          // (out of this core's write buffer before anybody hears that the piece is there)
#endif
        if (helper) g_parHelped.fetch_add(1, std::memory_order_relaxed);
        g_par.done.fetch_add(1, std::memory_order_release);
    }
}
#if ML_GXM_ON_VITA
constexpr int kParPrio = 0xA2, kParPrioWaited = 0x9E;     // (the renderer's threads: 0x9F, 0x9E the finishing thread)
SceUID g_parTid = -1, g_parSema = -1;
std::atomic<bool> g_parStop{false};
int ParMain(SceSize, void*) {
    if (melee_cores_fourth_available && melee_cores_fourth_available()) sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), 0x40000 | 0x80000);
    for (;;) {
        sceKernelWaitSema(g_parSema, 1, nullptr);
        if (g_parStop.load(std::memory_order_acquire)) return 0;
        ParWork(true);
    }
}
bool ParStart() {
    g_parStop.store(false);
    g_parSema = sceKernelCreateSema("ml_gxm_copy", 0, 0, 1, nullptr);
    if (g_parSema < 0) return false;
    g_parTid = sceKernelCreateThread("ml_gxm_copy", ParMain, kParPrio, 0x4000, 0, 0x40000, nullptr);
    if (g_parTid >= 0 && sceKernelStartThread(g_parTid, 0, nullptr) >= 0) return true;
    if (g_parTid >= 0) sceKernelDeleteThread(g_parTid);
    sceKernelDeleteSema(g_parSema);
    g_parTid = g_parSema = -1;
    return false;
}
void ParKick() { sceKernelSignalSema(g_parSema, 1); }
void ParJoin(int n) {
    if (g_par.done.load(std::memory_order_acquire) == n) return;
    for (int spin = 0; spin < 2000; ++spin) if (g_par.done.load(std::memory_order_acquire) == n) return;       // (a piece takes 0.1 ms; about 20 us here)
    sceKernelChangeThreadPriority(g_parTid, kParPrioWaited);      // it may have been stopped in the middle of its piece by the thread whose core it borrows
    while (g_par.done.load(std::memory_order_acquire) != n) sceKernelDelayThread(20);
    sceKernelChangeThreadPriority(g_parTid, kParPrio);
}
void ParStop() {
    if (g_parTid < 0) return;
    g_parStop.store(true, std::memory_order_release);
    ParKick();
    sceKernelWaitThreadEnd(g_parTid, nullptr, nullptr);
    sceKernelDeleteThread(g_parTid);
    sceKernelDeleteSema(g_parSema);
    g_parTid = g_parSema = -1;
}
#else
std::thread* g_parThread = nullptr;
std::atomic<int> g_parGo{0};
bool ParStart() { g_parThread = new std::thread([] { for (;;) { while (!g_parGo.load(std::memory_order_acquire)) std::this_thread::yield(); if (g_parGo.exchange(0) == 2) return; ParWork(true); } }); return true; }
void ParKick() { g_parGo.store(1, std::memory_order_release); }
void ParJoin(int n) { while (g_par.done.load(std::memory_order_acquire) != n) std::this_thread::yield(); }
void ParStop() { if (!g_parThread) return; g_parGo.store(2, std::memory_order_release); g_parThread->join(); delete g_parThread; g_parThread = nullptr; }
#endif
}
void BigCopy(void* dst, const void* src, size_t bytes, const uint32_t* want) {         // (render thread only)
    if (g_parMode < 0) {
        const char* e = ML_TEST_ENV("GXM_PARCOPY");
#if ML_GXM_ON_VITA
        g_parMode = e && std::atoi(e) != 0 && ParStart() ? 1 : 0;
#else
        g_parMode = e && std::atoi(e) != 0 && ParStart() ? 1 : 0;
#endif
        Log("[gxm] big copies: %s", g_parMode ? "with a helper on the front end's core" : "the back end alone");
    }
    if (bytes < kParMin && !want) { WriteCombineCopy(dst, src, bytes); return; }
    const int n = static_cast<int>((bytes + kPiece - 1) / kPiece);
    g_par.dst = static_cast<uint8_t*>(dst); g_par.src = static_cast<const uint8_t*>(src); g_par.bytes = bytes; g_par.want = want;
    g_par.done.store(0, std::memory_order_relaxed);
    g_par.next.store(n, std::memory_order_release);
    if (g_parMode && bytes >= kParMin) ParKick();
    ParWork(false);
    ParJoin(n);
    g_parPieces += static_cast<uint32_t>(n);
}
float BigCopyShare() {
    const uint32_t h = g_parHelped.exchange(0, std::memory_order_relaxed), all = g_parPieces;
    g_parPieces = 0;
    return all ? 100.f * static_cast<float>(h) / static_cast<float>(all) : 0.f;
}
static void BigCopyStop() { if (g_parMode > 0) ParStop(); g_parMode = -1; }

// GXM_COPYBENCH=1 (test builds): what each way of handing vertices to the GPU costs on this console, with a source that has left the cache.
void CopyBench() {
#if ML_GXM_ON_VITA && !defined(MELEE_VITA_RELEASE)
    {   // how long the short sleeps in the waiting loops really are (one line at start, about 6 ms)
        double real[4];
        const unsigned ask[4] = {1, 50, 100, 400};
        for (int k = 0; k < 4; ++k) {
            const double t = NowMs();
            for (int i = 0; i < 6; ++i) sceKernelDelayThread(ask[k]);
            real[k] = (NowMs() - t) * 1000.0 / 6.0;
        }
        Log("[gxm] sceKernelDelayThread: 1 us takes %.0f, 50 takes %.0f, 100 takes %.0f, 400 takes %.0f", real[0], real[1], real[2], real[3]);
    }
#endif
    const char* e = ML_TEST_ENV("GXM_COPYBENCH");
    if (!e || std::atoi(e) == 0) return;
#if ML_GXM_ON_VITA
    constexpr size_t kBytes = 2u << 20, kSweep = 4u << 20;
    SceUID uid = -1;
    uint8_t* src = CachedMapped("ml_cpybench", kBytes + kSweep, uid, SCE_GXM_MEMORY_ATTRIB_READ);
    Mem dst, vram;
    if (!src || !MemAlloc(POOL_LPDDR, kBytes, 4096, dst) || !MemAlloc(POOL_CDRAM, kBytes, 4096, vram)) { Log("[copybench] no memory"); return; }
    volatile uint8_t* sweep = src + kBytes;
    unsigned salt = 0;
    auto cold = [&] {
        ++salt;
        for (size_t i = 0; i < kBytes; i += 4) *reinterpret_cast<uint32_t*>(src + i) = static_cast<uint32_t>(i * 2654435761u) + salt;
        for (int k = 0; k < 2; ++k) for (size_t i = 0; i < kSweep; i += 32) sweep[i] = static_cast<uint8_t>(i + k);
    };
    auto run = [&](const char* name, auto fn, uint8_t* check) {
        double best = 1e9, sum = 0.0;
        for (int k = 0; k < 4; ++k) {
            cold();
            const double t = NowMs();
            fn();
            __sync_synchronize();
            const double d = NowMs() - t;
            sum += d;
            if (d < best) best = d;
        }
        const bool same = !check || std::memcmp(check, src, kBytes) == 0;
        Log("[copybench] %-34s 2 MB in %.2f ms best, %.2f ms mean (%.0f MB/s)%s", name, best, sum / 4.0, 2000.0 * 1.048576 / best, same ? "" : "  DATA DIFFERS");
    };
    uint8_t* const d = static_cast<uint8_t*>(dst.ptr);
    uint8_t* const v = static_cast<uint8_t*>(vram.ptr);
    Log("[copybench] source %p (cached), destinations %p (uncached LPDDR), %p (CDRAM)", static_cast<void*>(src), static_cast<void*>(d), static_cast<void*>(v));
    run("old loop -> LPDDR", [&] { WriteCombineCopyEx(d, src, kBytes, 0, 256); }, d);
    run("two lines, 128 ahead -> LPDDR", [&] { WriteCombineCopyEx(d, src, kBytes, 1, 128); }, d);
    run("two lines, 256 ahead -> LPDDR", [&] { WriteCombineCopyEx(d, src, kBytes, 1, 256); }, d);
    run("two lines, 384 ahead -> LPDDR", [&] { WriteCombineCopyEx(d, src, kBytes, 1, 384); }, d);
    run("two lines, 512 ahead -> LPDDR", [&] { WriteCombineCopyEx(d, src, kBytes, 1, 512); }, d);
    run("two lines, 256 ahead -> CDRAM", [&] { WriteCombineCopyEx(v, src, kBytes, 1, 256); }, v);
    run("two cores, from the end -> LPDDR", [&] { BigCopy(d, src, kBytes); }, d);
    run("two cores, from the end -> CDRAM", [&] { BigCopy(v, src, kBytes); }, v);
    Log("[copybench] (the helper made %.0f %% of the last two)", BigCopyShare());
    run("fill only -> LPDDR", [&] { uint8x16_t a = vdupq_n_u8(7); for (size_t i = 0; i < kBytes; i += 64) { vst1q_u8(d + i, a); vst1q_u8(d + i + 16, a); vst1q_u8(d + i + 32, a); vst1q_u8(d + i + 48, a); } }, nullptr);
    { volatile uint32_t sum = 0; run("read only (prefetched)", [&] { uint32_t t = 0; for (size_t i = 0; i < kBytes; i += 32) { __builtin_prefetch(src + i + 256); t += *reinterpret_cast<const uint32_t*>(src + i); } sum = t; }, nullptr); }
    // what streaming finished vertices straight out of the decoder would cost: 4 KB at a time from memory that stays in the first-level cache
    run("4 KB from L1 at a time -> LPDDR", [&] { for (size_t i = 0; i < kBytes; i += 4096) WriteCombineCopy(d + i, src, 4096); }, nullptr);
    run("4 KB from L1, 40 bytes a store -> LPDDR", [&] { for (size_t i = 0; i + 40 <= kBytes; i += 40) std::memcpy(d + i, src + i % 4000, 40); }, nullptr);
    run("4 KB from L1 at a time -> cold cached", [&] { for (size_t i = 0; i < kBytes; i += 4096) WriteCombineCopy(src + 4096 + i, src, 4096); }, nullptr);
    run("memcpy -> LPDDR", [&] { std::memcpy(d, src, kBytes); }, d);
    // the DMA engine only gets spans below 0x81000000 (the rule of the vitaGL builds)
    const uintptr_t hi = std::max(reinterpret_cast<uintptr_t>(src), std::max(reinterpret_cast<uintptr_t>(d), reinterpret_cast<uintptr_t>(v))) + kBytes;
    if (hi <= 0x81000000u) {
        run("sceDmacMemcpy -> LPDDR", [&] { sceDmacMemcpy(d, src, kBytes); }, d);
        run("sceDmacMemcpy -> CDRAM", [&] { sceDmacMemcpy(v, src, kBytes); }, v);
    } else Log("[copybench] sceDmacMemcpy not tried: a span lies above 0x81000000");
    if (G.cfg.cache_flush) run("cache write-back (no copy)", [&] { G.cfg.cache_flush(src, kBytes); }, nullptr);
    else Log("[copybench] no cache write-back call (kubridge missing or older than 0.3.1)");
    MemFreeNow(dst); MemFreeNow(vram);
    sceGxmUnmapMemory(src);
    sceKernelFreeMemBlock(uid);
#endif
}

bool MemInit(uint32_t cdramMb, uint32_t lpddrMb) {
    if (g_up) return true;
    if (!cdramMb) cdramMb = 104;
    if (!lpddrMb) lpddrMb = 40;
    // CDRAM blocks are 256 KiB granular; the LPDDR block is 4 KiB granular and mapped uncached (CPU writes combine, the GPU reads without a flush).
    // The CDRAM pool is sized from what the system has free right now (this runs after sceGxmInitialize, which took its own share): at most the request, and at
    // least kReserveBytes stay with the system (other CDRAM users: the JPEG / image decoders, the display driver). A request the system still refuses is retried
    // 4 MB smaller, and every step is logged. Below kMinMb the pool is not worth having and init fails.
    constexpr uint32_t kReserveBytes = 15u << 20, kStepBytes = 4u << 20, kMinMb = 32, kGran = 256 * 1024;
    SceKernelFreeMemorySizeInfo fi;
    std::memset(&fi, 0, sizeof fi);
    fi.size = sizeof fi;
    const int fr = sceKernelGetFreeMemorySize(&fi);
    uint32_t want = cdramMb << 20;
    if (fr >= 0 && fi.size_cdram > 0) {
        const uint32_t freeB = static_cast<uint32_t>(fi.size_cdram);
        const uint32_t avail = freeB > kReserveBytes ? ((freeB - kReserveBytes) & ~(kGran - 1)) : 0;
        Log("[gxm] CDRAM free %u KB before the pool; requested %u MB, reserve %u MB left to the system", freeB >> 10, cdramMb, kReserveBytes >> 20);
        if (avail < want) {
            Log("[gxm] CDRAM pool limited by free memory: %u KB instead of %u MB", avail >> 10, cdramMb);
            want = avail;
        }
    } else Log("[gxm] sceKernelGetFreeMemorySize failed (0x%08x): CDRAM pool sized from the request alone", static_cast<unsigned>(fr));
    uint32_t bytes = want;
    while (bytes < (kMinMb << 20) || !MakeBlock(g_pool[POOL_CDRAM], "ml_cdram", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, bytes, kGran)) {
        if (bytes >= (kMinMb << 20)) Log("[gxm] CDRAM block of %u KB failed, trying %u KB", bytes >> 10, (bytes - kStepBytes) >> 10);
        if (bytes < (kMinMb << 20) + kStepBytes) { Log("[gxm] no CDRAM pool of at least %u MB: init fails", kMinMb); return false; }
        bytes = (bytes - kStepBytes) & ~(kGran - 1);
    }
    Log("[gxm] CDRAM pool %u KB (%.1f MB)%s", g_pool[POOL_CDRAM].size >> 10, g_pool[POOL_CDRAM].size / 1048576.0, g_pool[POOL_CDRAM].size < (cdramMb << 20) ? " - smaller than requested" : "");
    if (fr >= 0) {
        std::memset(&fi, 0, sizeof fi);
        fi.size = sizeof fi;
        if (sceKernelGetFreeMemorySize(&fi) >= 0) Log("[gxm] CDRAM free after the pool: %d KB", fi.size_cdram >> 10);
    }
    // (less main memory than expected: a smaller pool, down to the picture rings and a little more; meshes that do not fit then go to video memory)
    while (!MakeBlock(g_pool[POOL_LPDDR], "ml_lpddr", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, lpddrMb << 20, 4096)) {
        Log("[gxm] LPDDR block of %u MB failed", lpddrMb);
        if (lpddrMb < 28u) return false;
        lpddrMb -= 4u;
    }
    g_up = true;
    return true;
}

void MemShutdown() {
    BigCopyStop();
    ArenaShutdown();
    if (g_cdramFallbacks) Log("[gxm] %u allocations (%llu KB) did not fit in CDRAM and were placed in LPDDR this run", g_cdramFallbacks, static_cast<unsigned long long>(g_cdramFallbackBytes >> 10));
    g_cdramFallbacks = 0; g_cdramFallbackBytes = 0;
    for (Pool& p : g_pool) {
        if (p.base) { sceGxmUnmapMemory(p.base); sceKernelFreeMemBlock(p.uid); }
        p = Pool{};
    }
    for (const UsseAllocRec& rec : g_usse) {
#if ML_GXM_ON_VITA
        if (rec.base) {
            if (rec.fragment) sceGxmUnmapFragmentUsseMemory(rec.base);
            else sceGxmUnmapVertexUsseMemory(rec.base);
        }
#endif
        if (rec.uid >= 0) sceKernelFreeMemBlock(rec.uid);
    }
    g_usse.clear();
    g_pending.clear();
    for (std::vector<uint32_t>& b : g_bin) b.clear();
    g_up = false;
}

static bool TakeBinned(size_t size, size_t align, Mem& out) {
    uint32_t rounded = 0;
    const uint32_t c = BinOf(static_cast<uint32_t>(size), rounded);
    Pool& p = g_pool[POOL_LPDDR];
    if (!g_bin[c].empty()) {
        const uint32_t off = g_bin[c].back();
        g_bin[c].pop_back();
        out.ptr = p.base + off; out.off = off; out.size = rounded; out.pool = POOL_LPDDR; out.bin = static_cast<uint8_t>(c + 1u);
        p.used += rounded;
        return true;
    }
    if (!CarveFrom(p, rounded, align, out, POOL_LPDDR)) return false;
    out.bin = static_cast<uint8_t>(c + 1u);
    return true;
}
static void GiveBack(const Mem& m) {
    if (m.bin) { g_pool[POOL_LPDDR].used -= m.size; g_bin[m.bin - 1u].push_back(m.off); }
    else Give(g_pool[m.pool], m.off, m.size);
}

bool MemAlloc(PoolKind pool, size_t size, size_t align, Mem& out) {
    out.bin = 0;
    if (pool == POOL_LPDDR) {
        if (size && size <= kBinMax && align <= 16u && BinsOn() && TakeBinned(size, align, out)) return true;
        if (CarveFrom(g_pool[POOL_LPDDR], size, align, out, POOL_LPDDR)) return true;
        BinsToMap();                                  // what waits in the lists may be the room that is missing
    }
    if (CarveFrom(g_pool[pool], size, align, out, pool)) return true;
    if (pool == POOL_CDRAM) {
        bool ok = CarveFrom(g_pool[POOL_LPDDR], size, align, out, POOL_LPDDR);
        if (!ok) {
            BinsToMap();
            ok = CarveFrom(g_pool[POOL_LPDDR], size, align, out, POOL_LPDDR);
        }
        if (ok) {
            ++g_cdramFallbacks; g_cdramFallbackBytes += size;
            if (g_cdramFallbacks <= 8 || (g_cdramFallbacks & 63u) == 0)
                Log("[gxm] CDRAM full: %u KB placed in LPDDR instead (fallback #%u; CDRAM free %u KB, largest block %u KB)", static_cast<unsigned>(size >> 10), g_cdramFallbacks,
                    static_cast<unsigned>((g_pool[POOL_CDRAM].size - g_pool[POOL_CDRAM].used) >> 10), MemLargestFreeKb(POOL_CDRAM));
            return true;
        }
    }
    return false;
}

void MemFreeNow(Mem& m) {
    if (!m.ptr) return;
    GiveBack(m);
    m = Mem{};
}

void MemFreeLater(Mem& m) {
    if (!m.ptr) return;
    g_pending.push_back({m, G.frame});
    m = Mem{};
}

void MemCollect(uint64_t completedFrame) {
    while (!g_pending.empty() && g_pending.front().frame + kFreeLag <= completedFrame) {
        Mem m = g_pending.front().m;
        g_pending.pop_front();
        GiveBack(m);
    }
}

void MemStats(uint32_t& cdramUsedKb, uint32_t& lpddrUsedKb, uint32_t& cdramFreeKb) {
    cdramUsedKb = g_pool[POOL_CDRAM].used >> 10;
    lpddrUsedKb = g_pool[POOL_LPDDR].used >> 10;
    cdramFreeKb = (g_pool[POOL_CDRAM].size - g_pool[POOL_CDRAM].used) >> 10;
}

uint32_t MemLargestFreeKb(PoolKind pool) {
    uint32_t best = 0;
    for (const auto& kv : g_pool[pool].freeList) if (kv.second > best) best = kv.second;
    return best >> 10;
}

void* UsseAlloc(bool fragment, uint32_t size, uint32_t& offset) {
    // Prefer CDRAM (256 KiB alignment) to reduce LPDDR bandwidth and SGX543 instruction fetch latency, falling back to uncached LPDDR if CDRAM fails.
    const struct { SceKernelMemBlockType type; uint32_t align; const char* tag; } kTries[] = {
        {SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, 256u * 1024u, "CDRAM"},
        {SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE, 4096u, "LPDDR"},
    };
    for (const auto& t : kTries) {
        const uint32_t allocSize = (size + t.align - 1u) & ~(t.align - 1u);
        SceUID uid = sceKernelAllocMemBlock(fragment ? "ml_fusse" : "ml_vusse", t.type, allocSize, nullptr);
        if (uid < 0) continue;
        void* base = nullptr;
        if (sceKernelGetMemBlockBase(uid, &base) < 0 || !base) {
            sceKernelFreeMemBlock(uid);
            continue;
        }
        const int r = fragment ? sceGxmMapFragmentUsseMemory(base, allocSize, &offset) : sceGxmMapVertexUsseMemory(base, allocSize, &offset);
        if (r < 0) {
            sceKernelFreeMemBlock(uid);
            continue;
        }
        g_usse.push_back(UsseAllocRec{uid, base, fragment});
        Log("[gxm] %s USSE %u KB in %s", fragment ? "fragment" : "vertex", allocSize >> 10, t.tag);
        return base;
    }
    return nullptr;
}

} }

// One arena for a frame buffer of the front end, or nothing (vgx_arena.h ReserveMapped).
// Pops atomically from NoInitForeignRange().freed so front-end ReserveMapped and render-thread ArenaRestore never collide.
extern "C" void* vgx_mapped_arena_take(size_t* bytes) {
    using namespace vgx::gxm;
    if (!g_arenaCount || !g_arenaBase) return nullptr;
    vgx::NoInitForeign& r = vgx::NoInitForeignRange();
    for (uint32_t m = r.freed.load(std::memory_order_acquire); m;) {
        const uint32_t bit = m & (0u - m);
        if (r.freed.compare_exchange_weak(m, m & ~bit, std::memory_order_acq_rel, std::memory_order_acquire)) {
            if (bytes) *bytes = g_arenaEach;
            return g_arenaBase + g_arenaEach * static_cast<uint32_t>(__builtin_ctz(bit));
        }
    }
    return nullptr;
}
