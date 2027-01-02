// gx_glue.cpp - drives the vgx front end and GL back end from the Dolphin GX SDK's FIFO bytes, independent of any game.
// The generic core it uses: vgx/vgx/src/*.cpp (except vgx_backend_null.cpp) + vgx/vgx/host/vgx_host_egl.cpp. Pattern from
// Galaxy's tests/bloom_fast_gl_{main,gx}.cpp (the synchronous in-process driver) and platform/src/gx/vgx_galaxy.cpp (Resolve,
// PE hooks, display-copy hook), reduced to what a game without Galaxy's pacing/thread machinery needs.
#include "gxglue.h"
#include "hsd_native.h"
#include "vgx_state.h"
#include "vgx_cmd.h"
#include "vgx_hle.h"
#include "vgx_guestmem.h"
#include "vgx_hdtex.h"      // vgx::hdtex::Install (HD texture packs)
#include "vgx_menu60.h"     // vgx::menu60::g_flatNow (flat 2D menu detection for low-latency queue depth)
#include "vgx_prewarm.h"   // vgx::PrewarmTexture
#include "vgx_twocore.h"   // vgx::two::On (GXV_FE_TWOCORE: FeMain hands the front end whole runs of the published stream)

#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <vector>
#include <pthread.h>

#include "port/vita_fastclock.h"   // (port::NapUs)
#include "gx_free_slots.h"         // (the empty frame buffers, newest or oldest first)
#include "port/melee_ab.h"
#include "port/vita_lwcond.h"      // (port::LwMutex / LwCond: native on the console, std:: elsewhere)
#include "vgx_arena.h"
#include "../../vgx/include/port/melee_ab.h" // (GXV_GLUE_DEPTH as a MELEE_AB arm)
#ifdef __vita__
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#endif

extern "C" void port_log(const char* format, ...) __attribute__((weak));   // the platform log (the console build has it; the host harness may not)

#if defined(MELEE_FETWO)
// GXV_FE_TWOCORE: vgx's second front-end instance (vgx_twocore_b*.cpp, namespace vgxb) is only REFERENCED WEAKLY by the player's side
// (vgx_twocore_impl.h), and a weak reference never pulls a member out of the static archive: the first console build linked without it and logged
// "fetwo: this build has no second instance of the front end".  Galaxy pulls it with --require-defined at its link; here the glue (always linked)
// holds strong references, so any link line works.  -DMELEE_FETWO=1: melee/build/hd/fetwo.patch (gen_ninja.py), sdk-gx/CMakeLists.txt for the host.
extern "C" void vgx2_b_thread_main(void);
extern "C" void vgx2_b_picture_state(const void*, uint32_t, const void*, uint32_t, uint64_t);
extern "C" int vgx2_b_state_objs(void*);
extern "C" const void* const gxglue_fetwo_keep[] __attribute__((used)) = {
    reinterpret_cast<const void*>(&vgx2_b_thread_main), reinterpret_cast<const void*>(&vgx2_b_picture_state), reinterpret_cast<const void*>(&vgx2_b_state_objs)};
#endif

extern "C" void __PortGXFifoFlush(void);
extern "C" void (*__PortGXCopyHook)(void);                          // gx_fifo_gc.c: called by GXCopyDisp (game thread) before it writes the copy
extern "C" int __PortGXFifoMarker(uint32_t kind, uint32_t payload);   // gx_fifo_gc.c: a marker in the stream (0: no linked FIFO to write it into)

extern "C" volatile uint32_t __PortGXPIRegs[0x400], __PortGXCPRegs[0x400], __PortGXPERegs[0x400], __PortGXMEMRegs[0x400];
volatile uint32_t __PortGXPIRegs[0x400], __PortGXCPRegs[0x400], __PortGXPERegs[0x400], __PortGXMEMRegs[0x400];

static std::atomic<uint64_t> gBackNs{0};   // (the back end's thread in the threaded pipeline, the game's otherwise)
// GXGLUE_DUMP and GXV_LOG, read once.  The console's newlib getenv walks the whole environment (several hundred GXV_* names once config.txt has
// forwarded them) with strncmp and takes the environment lock: about 2 us a call on the Cortex-A9 (Galaxy TECHNICAL.md, GXV_ENVCACHE), and
// Resolve() runs for every texture bind, palette load, array sync and display list.  gxglue_init() reads GXGLUE_DUMP (Resolve is not reached before
// it); LogEnabled() reads GXV_LOG on its first call (it is called from the vgx code before gxglue_init, and the answer never changes after the
// config has been loaded).  Relaxed atomics: no guard variable, so no `dmb` on the ARM.
static std::atomic<int> gDump{0};
namespace vgx {
bool LogEnabled() {
    static std::atomic<int> v{-1};
    int x = v.load(std::memory_order_relaxed);
    if (__builtin_expect(x < 0, 0)) { x = std::getenv("GXV_LOG") != nullptr ? 1 : 0; v.store(x, std::memory_order_relaxed); }
    return x != 0;
}
void SubmitToBackend(CmdBuf& b) {
    if (gDump.load(std::memory_order_relaxed)) {
        for (size_t i = 0; i < b.cmds.size(); ++i) {
            const Cmd& c = b.cmds[i];
            if (c.type == CMD_DRAW) {
                const DrawRec& d = b.draws[c.arg];
                std::fprintf(stderr, "  %3u draw: %u idx, ex %d,%d %dx%d, blend %u zt %u tex %u\n", static_cast<unsigned>(i), d.idxCount, d.exX, d.exY, d.exW, d.exH, d.rs.blend, d.rs.depthTest, d.texMask ? d.tex[0].texId : 0u);
            } else std::fprintf(stderr, "  %3u command %u\n", static_cast<unsigned>(i), static_cast<unsigned>(c.type));
        }
    }
    const auto t0 = port::SteadyNow();
    backend::Execute(b);
    gBackNs.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(port::SteadyNow() - t0).count()), std::memory_order_relaxed);
}
} // namespace vgx

extern "C" void gxglue_fatal(const char* msg) {
    std::fprintf(stderr, "gxglue: fatal: %s\n", msg);
    std::abort();
}

// ------------------------------------------------------------------------------------------------ memory regions
namespace {
struct Region { uint8_t* host; uint32_t size, phys, own; }; // own: the bytes from host on that find() gives this region (autoMap's windows reach further)
constexpr int kMaxRegions = 256;
static_assert(kMaxRegions <= 256, "4-entry MRU packs region indices into uint8_t");
constexpr uint32_t kPhysLimit = 64u << 20;   // the registers' 21-bit (address >> 5) fields
Region sReg[kMaxRegions];
int sRegN;
std::atomic<int> sRegPub{0};   // regions the front end's thread may look at (release / acquire with add())
std::atomic<uint32_t> sResMru{0x03020100u};  // 4-entry MRU packed as bytes (0 = newest)
uint32_t sPhysNext = 0x00010000;             // 0 stays "no image"
bool sAuto;
Region* sLast;
bool sGuestBanks = true;

const Region* ResolveRegion(uint32_t addr, int n) {
    if (__builtin_expect(n <= 0, 0)) return nullptr;
    const uint32_t mru = sResMru.load(std::memory_order_relaxed);
    const uint8_t i0 = static_cast<uint8_t>(mru);
    if (__builtin_expect(i0 < n && addr - sReg[i0].phys < sReg[i0].size, 1)) return &sReg[i0];
    const uint8_t i1 = static_cast<uint8_t>(mru >> 8);
    if (i1 < n && addr - sReg[i1].phys < sReg[i1].size) {
        sResMru.store((mru & 0xFFFF0000u) | (static_cast<uint32_t>(i0) << 8) | i1, std::memory_order_relaxed);
        return &sReg[i1];
    }
    const uint8_t i2 = static_cast<uint8_t>(mru >> 16);
    if (i2 < n && addr - sReg[i2].phys < sReg[i2].size) {
        sResMru.store((mru & 0xFF000000u) | (static_cast<uint32_t>(i1) << 16) | (static_cast<uint32_t>(i0) << 8) | i2, std::memory_order_relaxed);
        return &sReg[i2];
    }
    const uint8_t i3 = static_cast<uint8_t>(mru >> 24);
    if (i3 < n && addr - sReg[i3].phys < sReg[i3].size) {
        sResMru.store((static_cast<uint32_t>(i2) << 24) | (static_cast<uint32_t>(i1) << 16) | (static_cast<uint32_t>(i0) << 8) | i3, std::memory_order_relaxed);
        return &sReg[i3];
    }
    // add() allocates phys monotonically from sPhysNext, so sReg[0..n-1] is sorted by phys ascending.
    int lo = 0, hi = n;
    while (lo < hi) {
        const int mid = lo + ((hi - lo) >> 1);
        if (sReg[mid].phys <= addr) lo = mid + 1;
        else hi = mid;
    }
    const int idx = lo - 1;
    if (idx >= 0) {
        const uint32_t off = addr - sReg[idx].phys;
        if (off < sReg[idx].size) {
            sResMru.store(((mru << 8) & 0xFFFFFF00u) | static_cast<uint32_t>(idx), std::memory_order_relaxed);
            return &sReg[idx];
        }
    }
    return nullptr;
}

Region* find(uintptr_t p) {
    if (sLast && p - reinterpret_cast<uintptr_t>(sLast->host) < sLast->own) return sLast;
    for (int i = 0; i < sRegN; ++i)
        if (p - reinterpret_cast<uintptr_t>(sReg[i].host) < sReg[i].own) return sLast = &sReg[i];
    return nullptr;
}
uint32_t add(void* host, uint32_t size, bool track, uint32_t own = 0) {
    if (sRegN >= kMaxRegions || !size) return 0xFFFFFFFFu;
    const uint32_t phys = (sPhysNext + 31u) & ~31u;
    if (phys + size > kPhysLimit) return 0xFFFFFFFFu;
    sReg[sRegN++] = Region{static_cast<uint8_t*>(host), size, phys, own ? own : size};
    sRegPub.store(sRegN, std::memory_order_release);
    sPhysNext = phys + ((size + 0xFFFu) & ~0xFFFu);
    if (track && sGuestBanks) vgx::hle::RegisterGuestRam(host, own ? own : size);
    return phys;
}
// Not registered: map a window (1 MiB aligned) around the pointer, clipped against neighbours. What GX is told reaches 256 KiB further: a texture or an array that starts
// just before the window's end was cut there, and vgx then draws without it (a letter of HSD_SisLib_FontAtlas missing in the menus, or not, by where the linker put it).
Region* autoMap(uintptr_t p) {
    uintptr_t lo = p & ~uintptr_t(0xFFFFF), hi = lo + 0x100000;
    for (int i = 0; i < sRegN; ++i) {
        const uintptr_t a = reinterpret_cast<uintptr_t>(sReg[i].host), b = a + sReg[i].own;
        if (a < hi && b > lo) { if (b <= p) lo = b > lo ? b : lo; else hi = a < hi ? a : hi; }
    }
    const uint32_t own = static_cast<uint32_t>(hi - lo);
    if (add(reinterpret_cast<void*>(lo), own + 0x40000u, true, own) == 0xFFFFFFFFu && add(reinterpret_cast<void*>(lo), own, true) == 0xFFFFFFFFu) return nullptr;
    sLast = &sReg[sRegN - 1];
#if !defined(MELEE_VITA_RELEASE)
    if (port_log) port_log("gxglue: window %d at %p, %u KiB of the logical space left", sRegN, reinterpret_cast<void*>(lo), (kPhysLimit - sPhysNext) >> 10);
#endif
    return sLast;
}
// 4 KiB page bitmap over logical physical space (64 MiB -> 16384 pages = 2 KiB) tracking pages ever passed to port_host_to_phys.
// Any freed block with no touched pages was never referenced by GX (e.g. audio / DVD / decode buffers) and needs no WaitFeIdle().
constexpr uint32_t kGxTouchShift = 12u;
constexpr uint32_t kGxTouchPages = kPhysLimit >> kGxTouchShift;
static_assert((kGxTouchPages & 63u) == 0 && (kGxTouchPages >> 6) == 256u, "64 MiB / 4 KiB / 64 = 256 words");
uint64_t sGxTouchedPages[kGxTouchPages >> 6];

inline void MarkGxTouchedPhys(uint32_t phys) {
    const uint32_t pg = phys >> kGxTouchShift;
    if (pg < kGxTouchPages) {
        const uint64_t bit = 1ull << (pg & 63u);
        uint64_t& word = sGxTouchedPages[pg >> 6];
        if (__builtin_expect((word & bit) == 0, 0)) word |= bit;
    }
}

inline void MarkGxTouchedHost(const void* p) {
    if (!p) return;
    Region* r = find(reinterpret_cast<uintptr_t>(p));
    if (r) MarkGxTouchedPhys(r->phys + static_cast<uint32_t>(reinterpret_cast<const uint8_t*>(p) - r->host));
}

bool RangeTouchedByGx(const void* p, size_t n) {
    if (!p || !n) return false;
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    const uintptr_t b = (a + n > a) ? (a + n) : ~uintptr_t(0);
    for (int i = 0; i < sRegN; ++i) {
        const uintptr_t rLo = reinterpret_cast<uintptr_t>(sReg[i].host);
        const uintptr_t rHi = rLo + sReg[i].own;
        if (b <= rLo || a >= rHi) continue;
        const uintptr_t lo = a > rLo ? a : rLo;
        const uintptr_t hi = b < rHi ? b : rHi;
        const uint32_t physLo = sReg[i].phys + static_cast<uint32_t>(lo - rLo);
        const uint32_t physHi = sReg[i].phys + static_cast<uint32_t>(hi - rLo);
        const uint32_t pg0 = physLo >> kGxTouchShift;
        uint32_t pg1 = (physHi - 1u) >> kGxTouchShift;
        if (pg1 >= kGxTouchPages) pg1 = kGxTouchPages - 1u;
        if (pg0 > pg1) continue;
        const uint32_t w0 = pg0 >> 6, w1 = pg1 >> 6;
        if (w0 == w1) {
            const uint32_t cnt = pg1 - pg0 + 1u;
            const uint64_t mask = (cnt == 64u) ? ~0ull : (((1ull << cnt) - 1ull) << (pg0 & 63u));
            if (sGxTouchedPages[w0] & mask) return true;
        } else {
            if (sGxTouchedPages[w0] & (~0ull << (pg0 & 63u))) return true;
            for (uint32_t w = w0 + 1u; w < w1; ++w) {
                if (sGxTouchedPages[w]) return true;
            }
            const uint32_t tailBits = (pg1 & 63u) + 1u;
            const uint64_t lastMask = (tailBits == 64u) ? ~0ull : ((1ull << tailBits) - 1ull);
            if (sGxTouchedPages[w1] & lastMask) return true;
        }
    }
    return false;
}

void ClearRangeTouchedByGx(const void* p, size_t n) {
    if (!p || !n) return;
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    const uintptr_t b = (a + n > a) ? (a + n) : ~uintptr_t(0);
    for (int i = 0; i < sRegN; ++i) {
        const uintptr_t rLo = reinterpret_cast<uintptr_t>(sReg[i].host);
        const uintptr_t rHi = rLo + sReg[i].own;
        if (b <= rLo || a >= rHi) continue;
        const uintptr_t lo = a > rLo ? a : rLo;
        const uintptr_t hi = b < rHi ? b : rHi;
        const uint32_t physLo = sReg[i].phys + static_cast<uint32_t>(lo - rLo);
        const uint32_t physHi = sReg[i].phys + static_cast<uint32_t>(hi - rLo);
        // Only clear strictly interior 4 KiB pages so partial boundary pages shared with live neighbors stay conservative.
        const uint32_t pg0 = (physLo + 4095u) >> kGxTouchShift;
        uint32_t pg1Excl = physHi >> kGxTouchShift;
        if (pg1Excl > kGxTouchPages) pg1Excl = kGxTouchPages;
        if (pg0 >= pg1Excl) continue;
        const uint32_t pg1 = pg1Excl - 1u;
        const uint32_t w0 = pg0 >> 6, w1 = pg1 >> 6;
        if (w0 == w1) {
            const uint32_t cnt = pg1 - pg0 + 1u;
            const uint64_t mask = (cnt == 64u) ? ~0ull : (((1ull << cnt) - 1ull) << (pg0 & 63u));
            sGxTouchedPages[w0] &= ~mask;
        } else {
            sGxTouchedPages[w0] &= ~(~0ull << (pg0 & 63u));
            for (uint32_t w = w0 + 1u; w < w1; ++w) sGxTouchedPages[w] = 0;
            const uint32_t tailBits = (pg1 & 63u) + 1u;
            const uint64_t lastMask = (tailBits == 64u) ? ~0ull : ((1ull << tailBits) - 1ull);
            sGxTouchedPages[w1] &= ~lastMask;
        }
    }
}
} // namespace

extern "C" uint32_t gxglue_add_region(void* host, uint32_t size) { return add(host, size, true); }

extern "C" uint32_t port_host_to_phys(const void* p) {
    if (!p) return 0;
    Region* r = find(reinterpret_cast<uintptr_t>(p));
    if (!r && sAuto) r = autoMap(reinterpret_cast<uintptr_t>(p));
    if (!r) {
        std::fprintf(stderr, "gxglue: pointer %p given to GX is in no registered region (gxglue_add_region / auto_regions)\n", p);
        std::abort();
    }
    const uint32_t phys = r->phys + static_cast<uint32_t>(reinterpret_cast<const uint8_t*>(p) - r->host);
    MarkGxTouchedPhys(phys);
    return phys;
}
extern "C" void* port_phys_to_host(uint32_t phys) {
    const int n = sRegPub.load(std::memory_order_acquire);
    const Region* r = ResolveRegion(phys, n);
    return r ? r->host + (phys - r->phys) : nullptr;
}

namespace {
const uint8_t* Resolve(uint32_t addr, uint32_t* avail) {
    *avail = 0;
    addr &= 0x3FFFFFFFu;
    if (__builtin_expect(gDump.load(std::memory_order_relaxed) != 0, 0)) std::fprintf(stderr, "resolve %08x\n", addr);
    const int n = sRegPub.load(std::memory_order_acquire);   // (the front end's thread: the regions the game thread has published)
    const Region* r = ResolveRegion(addr, n);
    if (!r) return nullptr;
    const uint32_t off = addr - r->phys;
    *avail = r->size - off;
    return r->host + off;
}

// ------------------------------------------------------------------------------------------------ array byte order
std::atomic<uint8_t> sArrayLE[16];   // (written by the front end at the marker, or by the game thread when no FIFO is linked)
extern "C" uint8_t __PortGXShLive;
static uint8_t sArraySent[16];   // fecut: 0 unknown, 1 big, 2 little: what the stream last carried (the register shadow forgets it with everything else)
extern "C" void gxglue_array_le_forget(void) { std::memset(sArraySent, 0, sizeof sArraySent); }
static bool ArrayLeSkipSame() {
    static std::atomic<int> v{-1};
    int x = v.load(std::memory_order_relaxed);
    if (__builtin_expect(x < 0, 0)) {
        const char* e = std::getenv("MELEE_GX_ARRAYLE_SAME");
        x = !(e && *e && std::atoi(e) == 0) ? 1 : 0;
        v.store(x, std::memory_order_relaxed);
    }
    return x != 0;
}
bool ArrayLE(int n) { return sArrayLE[n & 15].load(std::memory_order_relaxed) != 0; }

// ------------------------------------------------------------------------------------------------ the pipeline's mode
// MELEE_VGX_THREADS: 0 the front end and back end run inline on the game thread (inside GXFlush, as before); 1 the game thread only writes the
// FIFO: the front end runs on its own thread, the back end on a third, the interrupts the stream raises (PE finish / token) are delivered to the
// game thread when it waits for them or at the platform's interrupt points; 2 as 1, but every GXFlush waits for the front end and delivers the
// interrupts there (the order of events of mode 0, with the back end still on its own thread): same pictures as mode 0, for tests.
// Default: 1 on the console, 0 elsewhere.
int sMode = -1;
int Mode() {
    if (sMode < 0) {
#if defined(__VGX_VITA__) || defined(__vita__)
        long v = 1;
#else
        long v = 0;
#endif
        if (const char* e = std::getenv("MELEE_VGX_THREADS")) if (*e) v = std::strtol(e, nullptr, 0);
        sMode = v <= 0 ? 0 : v >= 2 ? 2 : 1;
    }
    return sMode;
}
bool Threaded() { return Mode() != 0; }

port::LwMutex& sMtx = *new port::LwMutex("gxglue_m");      // (never destroyed: the threads may still wait on them when the process exits)
port::LwCond& sCvGame = *new port::LwCond(sMtx, "gxglue_c");  // (the game thread's waits: ring space, the segment, the tail, events, the drain; and the main thread at the back end's start)
// GXV_GLUE_SPLITCV (default 1; 0: one condition variable for every wait, as before): a wake-up goes to the thread that waits for what changed, not to all three.
static bool SplitCv() { const char* e = std::getenv("GXV_GLUE_SPLITCV"); return !(e && *e && std::atoi(e) == 0); }
port::LwCond& sCvFe = SplitCv() ? *new port::LwCond(sMtx, "gxglue_fe") : sCvGame;     // the front end waits for published chunks
port::LwCond& sCvBe = SplitCv() ? *new port::LwCond(sMtx, "gxglue_be") : sCvGame;     // the back end waits for frames
port::LwCond& sCvFree = SplitCv() ? *new port::LwCond(sMtx, "gxglue_fr") : sCvGame;   // the front end waits for an empty buffer

// GXV_GLUE_SPSC (default 1; 0: fallback to sMtx + split CVs): lock-free SPSC rings for the 3 hot channels
// (Core 0->2 chunk ring, Core 2->0 IRQ event ring, Core 2<->1 frame job / free buffer rings).
bool SpscOn() {
    static std::atomic<int> v{-1};
    int x = v.load(std::memory_order_relaxed);
    if (__builtin_expect(x < 0, 0)) {
        const char* e = std::getenv("GXV_GLUE_SPSC");
        x = (e && *e && std::atoi(e) == 0) ? 0 : 1;
        v.store(x, std::memory_order_relaxed);
    }
    return x != 0;
}

struct SpscWake {
    alignas(64) std::atomic<uint32_t> sleeping{0};
    port::LwMutex mtx{"gxglue_wm"};
    port::LwCond cv{mtx, "gxglue_wc"};
#ifdef __vita__
    SceUID sem = -1;
    void Init(const char* name) { if (sem < 0) sem = sceKernelCreateSema(name, 0, 0, 1, nullptr); }
#else
    void Init(const char*) {}
#endif
    void WakeIfSleeping() {
        std::atomic_thread_fence(std::memory_order_seq_cst);
        if (sleeping.load(std::memory_order_relaxed)) {
#ifdef __vita__
            if (sem >= 0) { sceKernelSignalSema(sem, 1); return; }
#endif
            std::lock_guard<port::LwMutex> lk(mtx);
            cv.notify_all();
        }
    }
    void ForceWake() {
#ifdef __vita__
        if (sem >= 0) { sceKernelSignalSema(sem, 1); return; }
#endif
        std::lock_guard<port::LwMutex> lk(mtx);
        cv.notify_all();
    }
    template <class Pred>
    void WaitMs(uint32_t ms, Pred ready) {
        if (ready()) return;
        sleeping.store(1, std::memory_order_seq_cst);
        if (!ready()) {
#ifdef __vita__
            if (sem >= 0) {
                SceUInt to = ms * 1000u;
                sceKernelWaitSema(sem, 1, &to);
            } else
#endif
            {
                std::unique_lock<port::LwMutex> lk(mtx);
                if (!ready()) cv.wait_for(lk, std::chrono::milliseconds(ms));
            }
        }
        sleeping.store(0, std::memory_order_relaxed);
    }
};
SpscWake* sWakeGame = new SpscWake();
SpscWake* sWakeFe = new SpscWake();
SpscWake* sWakeBe = new SpscWake();
SpscWake* sWakeFree = new SpscWake();
std::atomic<bool> sStopAt{false};

void (*sThreadInit)(int role) = nullptr;                    // (the host's placement: role 0 front end, 1 back end)

// ------------------------------------------------------------------------------------------------ interrupts
gxglue_irq_handler sIrq[0x20];
void Raise(int irq) { if (sIrq[irq]) sIrq[irq](static_cast<int16_t>(irq), nullptr); }

// Threaded: the front end queues what the stream raised (in the stream's order); the game thread runs the handlers.
struct Evt { uint16_t irq, token; uint8_t interrupt; };
std::deque<Evt> sEvtQ;             // (under sMtx when GXV_GLUE_SPSC=0)
std::atomic<uint32_t> sEvtPending{0};
constexpr uint32_t kEvtRing = 1024;
Evt sEvtRing[kEvtRing];
alignas(64) std::atomic<uint32_t> sEvtHead{0};
alignas(64) std::atomic<uint32_t> sEvtTail{0};

void PushEvt(uint16_t irq, uint16_t token, bool interrupt) {
    if (SpscOn()) {
        const uint32_t h = sEvtHead.load(std::memory_order_relaxed);
        while (h - sEvtTail.load(std::memory_order_acquire) >= kEvtRing) {
            if (sStopAt.load(std::memory_order_acquire)) return;
            sWakeGame->ForceWake();
            port::NapUs(50);
        }
        sEvtRing[h & (kEvtRing - 1)] = Evt{irq, token, static_cast<uint8_t>(interrupt)};
        sEvtHead.store(h + 1u, std::memory_order_release);
        sWakeGame->WakeIfSleeping();
        return;
    }
    std::unique_lock<port::LwMutex> lk(sMtx);
    sEvtQ.push_back(Evt{irq, token, static_cast<uint8_t>(interrupt)});
    sEvtPending.store(static_cast<uint32_t>(sEvtQ.size()), std::memory_order_release);
    sCvGame.notify_all();
}
void PeFinish() { if (Threaded()) PushEvt(0x13, 0, true); else Raise(0x13); }
void PeToken(uint16_t token, bool interrupt) {
    if (Threaded()) { PushEvt(0x12, token, interrupt); return; }
    reinterpret_cast<volatile uint16_t*>(__PortGXPERegs)[7] = token;
    if (interrupt) Raise(0x12);
}

// ------------------------------------------------------------------------------------------------ frames / capture
bool sCapWanted;                       // (inline: a picture is wanted from the next display copy)
std::string* sCapPath;
std::atomic<uint64_t> sFrames{0};
std::vector<uint8_t> sLastFrame;
int sLastW, sLastH;
std::atomic<uint64_t> sFeNs{0}, sBytes{0};
std::deque<std::string> sCapQueue;     // (under sMtx) screenshot requests the game made, in order; each has a marker in the stream
std::string* sFeCap = nullptr;         // (under sMtx) threaded: the request the front end has reached; the next picture it hands over carries it

void WritePng(const char* path, const uint8_t* rgba, int w, int h);

// What the game thread knew about a picture when it wrote the display copy (gxglue_tag_picture): the platform's per-picture facts (the widescreen
// shape, a movie overlay) that the back end's present hook needs about THIS picture, not about whatever the game is doing by then.
struct Tag { uint32_t flags = 0; void* ptr = nullptr; };
std::deque<Tag> sTagQ;                 // (under sMtx) tags the game wrote, in order; each has a marker in the stream
Tag sFeTag;                            // the tag the front end has reached (front end thread; inline: the game's); the picture it hands over takes it
Tag sBeTag;                            // the tag of the picture the back end is drawing (back end thread only; inline: unused)
struct Range { const void* p; size_t n; };
std::deque<Range> sFreeQ;              // (under sMtx) heap frees the game made, in order; each has a marker in the stream
std::deque<gxglue_texture> sTexQ;      // (under sMtx) textures named ahead of their first draw (gxglue_prewarm_texture), in order; each has a marker in the stream

// A frame buffer on its way to the back end (threaded).
struct Job { vgx::CmdBuf* buf; std::string* cap; Tag tag; };
std::vector<vgx::CmdBuf*> sFree;       // (under sMtx when GXV_GLUE_SPSC=0) empty buffers the front end may take
std::deque<Job> sJobs;                 // (under sMtx when GXV_GLUE_SPSC=0) frames waiting for the back end
constexpr uint32_t kJobRing = 8;       // depth <= 6 < 8
gxglue::FreeSlots<vgx::CmdBuf, kJobRing> sFreeSlots;   // (counted by sFreeHead / sFreeTail)
port::AbKnob sFreeLifo("MELEE_VGX_FREE_LIFO", 0);      // 1: take the buffer the back end finished last (gx_free_slots.h)
Job sJobRing[kJobRing];
alignas(64) std::atomic<uint32_t> sFreeHead{0};
alignas(64) std::atomic<uint32_t> sFreeTail{0};
alignas(64) std::atomic<uint32_t> sJobHead{0};
alignas(64) std::atomic<uint32_t> sJobTail{0};
alignas(64) std::atomic<bool> sBeBusyAt{false};
std::atomic<bool> sBeStartedAt{false};
bool sBeBusy, sStop;
bool sBeStarted, sBeOk;
uint64_t sBeFrames;

bool sTagCheck;                        // gxglue_tag_selftest: every picture's tag must arrive with that picture, in order
uint32_t sTagExpect, sTagBad;

// Writes the picture the back end just drew (threaded: on the back end's thread; inline: on the game's).
void KeepPicture(std::string* cap) {
    if (sTagCheck) {
        const Tag& t = Threaded() ? sBeTag : sFeTag;
        if (t.flags != ++sTagExpect) { if (++sTagBad <= 5) std::fprintf(stderr, "gxglue: TAG MISMATCH: picture %u carries tag %u\n", sTagExpect, t.flags); sTagExpect = t.flags; }
    }
    int w = 0, h = 0;
    const std::vector<uint8_t>& px = vgx::backend::LastDisplayCopy(w, h);
    if (w > 0 && h > 0) { sLastFrame = px; sLastW = w; sLastH = h; }
    if (cap && w > 0 && h > 0) {
        std::vector<uint8_t> o(px);
        for (size_t i = 3; i < o.size(); i += 4) o[i] = 255;
        WritePng(cap->c_str(), o.data(), w, h);
    }
}

extern "C" int melee_pace_target_hz(void) __attribute__((weak));   // platforms/vita-hd/src/pace.c: 30 when 30 FPS / Results / 3-core 30 Hz
extern "C" bool pc_net_active(void) __attribute__((weak));         // platforms/vita-hd/net/hdnet_game.c: true during active lockstep netplay
static std::atomic<int> sLowLatOverride{-1};                       // -1 = auto (flat menus / 30 Hz), 0 = force off, 1 = force on

extern "C" void melee_gxglue_set_low_latency_depth(int low_lat) {
    sLowLatOverride.store(low_lat < 0 ? -1 : (low_lat != 0 ? 1 : 0), std::memory_order_relaxed);
}

bool LowLatencyDepth() {
    const int ov = sLowLatOverride.load(std::memory_order_relaxed);
    if (ov >= 0) return ov != 0;
    static std::atomic<int> sEnabled{-1};
    int en = sEnabled.load(std::memory_order_relaxed);
    if (__builtin_expect(en < 0, 0)) {
        const char* e = std::getenv("MELEE_VGX_LOWLAT_MENU");
        en = (!e || !*e || std::atoi(e) != 0) ? 1 : 0;
        sEnabled.store(en, std::memory_order_relaxed);
    }
    if (!en) return false;
    if (vgx::menu60::g_flatNow.load(std::memory_order_relaxed)) return true;
    if (melee_pace_target_hz && melee_pace_target_hz() == 30) return true;
    return false;
}

// Pictures between the two ends: at most `inFlight` (the one the back end draws and those waiting, the new one included). The pool of
// frame buffers already bounds it (MELEE_VGX_QUEUE, default 3); flat menus, 30 Hz, and active netplay (v1.2) cap to 2 to remove 1 frame
// (+16.7 ms) of standing render-pipeline lag while preserving FE/BE overlap.  GXV_GLUE_DEPTH=2..7 (default 0: not set) overrides 60 Hz play.
uint32_t DepthCap(bool lowLat) {
    static port::AbKnob k("GXV_GLUE_DEPTH", 0); // (front end thread only)
    const int v = k.get();
    if (v >= 2 && v < static_cast<int>(kJobRing)) {
        const uint32_t cap = static_cast<uint32_t>(v);
        return lowLat && cap > 2u ? 2u : cap;
    }
    if (lowLat) return 2u;
    if (pc_net_active && pc_net_active()) return 2u;
    return kJobRing;
}

#if !defined(MELEE_VITA_RELEASE)
// How deep the queue really runs, for the console log: the depth each picture was handed over at (1 = the back end was idle), a line every
// 600 pictures, and how often the front end had to wait for room.
void CountDepth(size_t depth, uint32_t cap, bool waited) {
    static uint32_t n, waits, hist[kJobRing + 1];
    ++hist[depth < kJobRing ? depth : kJobRing];
    waits += waited ? 1u : 0u;
    if (++n < 600) return;
    char line[200];
    std::snprintf(line, sizeof line, "[glue] queue depth at hand-over, %u pictures: 1:%u 2:%u 3:%u 4:%u 5+:%u; waited for room %u (cap %u)", n, hist[1], hist[2], hist[3], hist[4],
                  hist[5] + hist[6] + hist[7] + hist[8], waits, cap);
    vgx::VisfixLog(line);
    n = waits = 0;
    std::memset(hist, 0, sizeof hist);
}
#else
inline void CountDepth(size_t, uint32_t, bool) {}
#endif

void FrameSink(vgx::CmdBuf& buf) {
    const bool lowLat = LowLatencyDepth();
    if (SpscOn()) {
        const uint32_t ft = sFreeTail.load(std::memory_order_relaxed);
        const uint32_t jh = sJobHead.load(std::memory_order_relaxed);
        const uint32_t maxInFlight = DepthCap(lowLat);
        bool waited = false;
        // In low-latency mode (flat menus or 30 FPS), cap in-flight jobs to 2 (1 executing on BE + at most 1 ready in sJobRing)
        // so FE/BE overlap stays intact without stalling before BP 0x45 (PeFinish) while eliminating 3+ frame standing lag.
        while (((jh - sJobTail.load(std::memory_order_acquire)) >= maxInFlight ||
                sFreeHead.load(std::memory_order_acquire) == ft) &&
               !sStopAt.load(std::memory_order_acquire)) {
            waited = true;
            sWakeFree->WaitMs(2, [ft, jh, maxInFlight] {
                return ((jh - sJobTail.load(std::memory_order_acquire)) < maxInFlight &&
                        sFreeHead.load(std::memory_order_acquire) != ft) ||
                       sStopAt.load(std::memory_order_acquire);
            });
        }
        if (sStopAt.load(std::memory_order_acquire)) return;
        vgx::CmdBuf* b = sFreeSlots.Take(sFreeLifo.get() != 0);
        sFreeTail.store(ft + 1u, std::memory_order_release);
        std::swap(*b, buf);
        const Job j{b, sFeCap, sFeTag};
        sFeCap = nullptr;
        sFeTag = Tag();
        sJobRing[jh & (kJobRing - 1)] = j;
        sJobHead.store(jh + 1u, std::memory_order_release);
        CountDepth(jh + 1u - sJobTail.load(std::memory_order_acquire), maxInFlight, waited);
        sWakeBe->WakeIfSleeping();
        return;
    }
    std::unique_lock<port::LwMutex> lk(sMtx);
    const uint32_t maxInFlight = DepthCap(lowLat);
    bool waited = false;
    while ((sFree.empty() || sJobs.size() >= maxInFlight) && !sStop) { waited = true; sCvFree.wait_for(lk, std::chrono::milliseconds(2)); }
    if (sStop) return;
    vgx::CmdBuf* b = sFree.back();
    sFree.pop_back();
    std::swap(*b, buf);
    Job j{b, sFeCap, sFeTag};
    sFeCap = nullptr;
    sFeTag = Tag();
    sJobs.push_back(j);
    CountDepth(sJobs.size(), maxInFlight, waited);
    sCvBe.notify_all();
}

extern "C" void port_autoq_front_picture(void) __attribute__((weak));

void DisplayCopy() {
    vgx::FrontPresent(false, nullptr);   // (threaded: hands the picture to FrameSink; inline: presents it, with sFeTag)
    sFrames.fetch_add(1, std::memory_order_relaxed);
    if (Threaded()) {
        if (port_autoq_front_picture) port_autoq_front_picture();
        return;
    }
    int w = 0, h = 0;
    vgx::backend::LastDisplayCopy(w, h);
    KeepPicture(sCapWanted ? sCapPath : nullptr);
    sFeTag = Tag();
    if (sCapWanted && w > 0 && h > 0) {
        sCapWanted = false;
        vgx::backend::RequestCapture(false);
    }
}

// The host's ordered metadata (GuestHooks::hostMarker), on the front end's thread. op 0: a vertex array's byte order; op 1: a screenshot request;
// op 2: the picture tag of the display copy that follows; op 3: a heap block was freed (its cache entries are stale from here on).
void HostMarker(uint32_t payload) {
    const uint32_t op = (payload >> 8) & 0xFF, arg = payload & 0xFF;
    if (op == 0) {
        // (fecut, MELEE_GX_ARRAYLE_SAME=0 restores the old behaviour: the arrays are re-synced only when the byte order of the array really changed)
        const uint8_t le = static_cast<uint8_t>((arg >> 4) & 1);
        const bool changed = sArrayLE[arg & 15].load(std::memory_order_relaxed) != le;
        sArrayLE[arg & 15].store(le, std::memory_order_relaxed);
        if (changed || !ArrayLeSkipSame()) vgx::g.cpArrayStale |= static_cast<uint16_t>(1u << (arg & 15));
    } else if (op == 2) {
        std::unique_lock<port::LwMutex> lk(sMtx);
        if (sTagQ.empty()) return;
        sFeTag = sTagQ.front();
        sTagQ.pop_front();
    } else if (op == 3) {
        Range r;
        {
            std::unique_lock<port::LwMutex> lk(sMtx);
            if (sFreeQ.empty()) return;
            r = sFreeQ.front();
            sFreeQ.pop_front();
        }
        vgx::hle::NotifyGuestWrite(r.p, static_cast<uint32_t>(r.n > 0xFFFFFFF0u ? 0xFFFFFFF0u : r.n));
    } else if (op == 4) {
        gxglue_texture t;
        {
            std::unique_lock<port::LwMutex> lk(sMtx);
            if (sTexQ.empty()) return;
            t = sTexQ.front();
            sTexQ.pop_front();
        }
        vgx::TexObj o{};
        o.data = t.image;
        o.width = t.width;
        o.height = t.height;
        o.format = t.format;
        o.wrapS = t.wrap_s;
        o.wrapT = t.wrap_t;
        o.minFilter = t.min_filt;      // (GXTexFilter's values, as the registers' decode gives them)
        o.magFilter = t.mag_filt;
        o.maxLod = t.max_lod;
        o.mipmap = t.mipmap && t.min_filt >= 2 && t.max_lod >= 1.0f ? 1 : 0;
        vgx::PrewarmTexture(o, static_cast<const uint8_t*>(t.tlut), t.tlut_fmt, ((t.tlut_entries + 15u) / 16u) * 32u);
    } else if (op == 1) {
        std::unique_lock<port::LwMutex> lk(sMtx);
        if (sCapQueue.empty()) return;
        std::string path = sCapQueue.front();
        sCapQueue.pop_front();
        if (Threaded()) {
            delete sFeCap;
            sFeCap = new std::string(path);
        } else {
            delete sCapPath;
            sCapPath = new std::string(path);
            sCapWanted = true;
            lk.unlock();
            vgx::backend::RequestCapture(true);
        }
    }
}

// minimal PNG writer (stored deflate blocks: no zlib needed)
uint32_t crcT[256];
uint32_t crc32(uint32_t c, const uint8_t* p, size_t n) {
    if (!crcT[1]) for (uint32_t i = 0; i < 256; ++i) { uint32_t v = i; for (int k = 0; k < 8; ++k) v = v & 1 ? 0xEDB88320u ^ (v >> 1) : v >> 1; crcT[i] = v; }
    c = ~c;
    while (n--) c = crcT[(c ^ *p++) & 255] ^ (c >> 8);
    return ~c;
}
void put32(std::vector<uint8_t>& v, uint32_t x) { for (int i = 3; i >= 0; --i) v.push_back(uint8_t(x >> (i * 8))); }
void chunk(FILE* f, const char* type, const std::vector<uint8_t>& d) {
    std::vector<uint8_t> b; put32(b, uint32_t(d.size()));
    b.insert(b.end(), type, type + 4); b.insert(b.end(), d.begin(), d.end());
    put32(b, crc32(0, b.data() + 4, b.size() - 4));
    std::fwrite(b.data(), 1, b.size(), f);
}
void WritePng(const char* path, const uint8_t* rgba, int w, int h) {
    FILE* f = std::fopen(path, "wb");
    if (!f) return;
    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    std::fwrite(sig, 1, 8, f);
    std::vector<uint8_t> ihdr; put32(ihdr, w); put32(ihdr, h);
    ihdr.insert(ihdr.end(), {8, 6, 0, 0, 0});
    chunk(f, "IHDR", ihdr);
    std::vector<uint8_t> raw;
    for (int y = 0; y < h; ++y) { raw.push_back(0); raw.insert(raw.end(), rgba + size_t(y) * w * 4, rgba + size_t(y + 1) * w * 4); }
    std::vector<uint8_t> z = {0x78, 0x01};
    uint32_t a = 1, b = 0;
    for (uint8_t c : raw) { a = (a + c) % 65521; b = (b + a) % 65521; }
    for (size_t o = 0; o < raw.size(); o += 65535) {
        const size_t n = raw.size() - o < 65535 ? raw.size() - o : 65535;
        z.push_back(o + n >= raw.size());
        z.push_back(n & 255); z.push_back(n >> 8); z.push_back(~n & 255); z.push_back((~n >> 8) & 255);
        z.insert(z.end(), raw.begin() + o, raw.begin() + o + n);
    }
    put32(z, (b << 16) | a);
    chunk(f, "IDAT", z);
    chunk(f, "IEND", {});
    std::fclose(f);
}
} // namespace

// ------------------------------------------------------------------------------------------------ the threaded pipeline
// game thread --(chunks of the FIFO)--> front end thread --(frame buffers)--> back end thread
namespace {
constexpr uint32_t kSegSize = 2u << 20;      // two segments, as much as the inline staging FIFO (4 MiB)
constexpr uint32_t kRing = 1024;             // chunks in flight (a chunk is at most 32 KiB, see gx_fifo_gc.c)
uint8_t* sSeg[2];
struct Chunk { const uint8_t* p; uint32_t n; uint32_t seg; bool reset; };   // reset: no data; the front end drops the cut command it holds (GXAbortFrame)
Chunk sChunks[kRing];
uint32_t sChHead, sChTail;                   // (under sMtx when GXV_GLUE_SPSC=0)
uint32_t sSegPending[2];                     // (under sMtx when GXV_GLUE_SPSC=0) published chunks of the segment the front end has not finished
bool sFeBusy;
alignas(64) std::atomic<uint32_t> sChHeadAt{0};
alignas(64) std::atomic<uint32_t> sChTailAt{0};
alignas(64) std::atomic<uint32_t> sSegProd[2]{};
alignas(64) std::atomic<uint32_t> sSegCons[2]{};
alignas(64) std::atomic<bool> sFeBusyAt{false};
int sRenderW, sRenderH;
uint64_t sGameWaitNs;                        // game thread: time waiting for a segment / the front end (counted for the log)
int64_t sLastLogNs;
bool sInDeliver;                             // game thread
#ifdef __vita__
SceUID sGameThread = -1;                     // the thread that called gxglue_init: the only one that runs interrupt handlers
int (*sOnGameThread)(void) = nullptr;        // the platform's test (a thread-register token on the console; the main thread there is not a pthread of the library's making)
bool OnGameThread() { return sOnGameThread ? sOnGameThread() != 0 : (sceKernelGetThreadId() == sGameThread); }
#else
pthread_t sGameThread;                       // the thread that called gxglue_init: the only one that runs interrupt handlers
int (*sOnGameThread)(void) = nullptr;        // the platform's test (a thread-register token on the console; the main thread there is not a pthread of the library's making)
bool OnGameThread() { return sOnGameThread ? sOnGameThread() != 0 : pthread_equal(pthread_self(), sGameThread) != 0; }
#endif

int64_t NowNs() {
    return std::chrono::duration_cast<std::chrono::nanoseconds>(port::SteadyNow().time_since_epoch()).count();
}

// GXV_FE_TWOCORE (vgx_twocore.h): B decodes ahead of this thread in the bytes the game has published, in the memory they were written to, so the front end
// (the "player") is handed everything published and contiguous in one ProcessStream call instead of one chunk, and a command cut by the end of what was
// published stays where it is (`left`) instead of being copied to `carry`, which would be other memory than the picture's and end B's picture
// (vgx2_twocore Published: p outside the picture).  The leftover's segment keeps one extra pending count until the next call has it, so the game cannot
// recycle the segment under it (the game recycles a segment only after filling the other one; the chunk that completes the command is published first).
// Off (GXV_FE_TWOCORE=0): the path below is the one before, chunk by chunk with `carry`.
void* FeMain(void*) {
    if (sThreadInit) sThreadInit(0);
    std::vector<uint8_t> carry;     // the start of a command that was cut by the end of a chunk
    struct Left { const uint8_t* p; size_t n; uint32_t seg; } left{nullptr, 0, 0};   // (two-core input) the cut command's start, in the staging memory; its segment's count is held
    // (test knob, off by default: GXV_FE_LAG_US=n makes the front end start each run n us late, so that the game's output piles up the way it
    // does on the console, where the front end is the slow side.  The host's front end is fast, so B (vgx2_twocore) has nothing to decode ahead of.)
    static std::atomic<long> sLagUsCache{-1};
    long sLagUs = sLagUsCache.load(std::memory_order_relaxed);
    if (__builtin_expect(sLagUs < 0, 0)) {
        const char* e = std::getenv("GXV_FE_LAG_US");
        const long parsed = e ? std::atol(e) : 0L;
        sLagUs = parsed > 0 ? parsed : 0L;
        sLagUsCache.store(sLagUs, std::memory_order_relaxed);
    }
    const bool spsc = SpscOn();
    for (;;) {
        if (sLagUs > 0) port::NapUs(static_cast<unsigned>(sLagUs));
        Chunk c;
        const uint8_t* runP = nullptr;  // (two-core input) the run: [runP, runP + runN), k chunks of the ring (and `left` before them)
        size_t runN = 0;
        uint32_t k = 1;
        bool hadLeft = false;
        uint32_t spscTail = 0;
        if (spsc) {
            spscTail = sChTailAt.load(std::memory_order_relaxed);
            uint32_t head = sChHeadAt.load(std::memory_order_acquire);
            while (head == spscTail && !sStopAt.load(std::memory_order_acquire)) {
                sWakeFe->WaitMs(2, [spscTail] { return sChHeadAt.load(std::memory_order_acquire) != spscTail || sStopAt.load(std::memory_order_acquire); });
                head = sChHeadAt.load(std::memory_order_acquire);
            }
            if (sStopAt.load(std::memory_order_acquire)) return nullptr;
            c = sChunks[spscTail & (kRing - 1)];
            sFeBusyAt.store(true, std::memory_order_relaxed);
            if (c.reset) {
                if (left.n) {
                    sSegCons[left.seg].store(sSegCons[left.seg].load(std::memory_order_relaxed) + 1u, std::memory_order_release);
                    left.n = 0;
                    sWakeGame->WakeIfSleeping();
                }
            } else if (carry.empty() && vgx::two::On()) {
                const uint8_t* endP = c.p + c.n;
                runP = c.p;
                if (left.n) {
                    if (left.p + left.n == c.p && left.seg == c.seg) { runP = left.p; hadLeft = true; }
                    else {
                        carry.assign(left.p, left.p + left.n);
                        sSegCons[left.seg].store(sSegCons[left.seg].load(std::memory_order_relaxed) + 1u, std::memory_order_release);
                        left.n = 0;
                        runP = nullptr;
                        sWakeGame->WakeIfSleeping();
                    }
                }
                if (runP) {
                    while (spscTail + k < head) {
                        const Chunk& d = sChunks[(spscTail + k) & (kRing - 1)];
                        if (d.reset || d.seg != c.seg || d.p != endP) break;
                        endP += d.n;
                        ++k;
                    }
                    runN = static_cast<size_t>(endP - runP);
                }
            }
        } else {
            std::unique_lock<port::LwMutex> lk(sMtx);
            while (sChHead == sChTail && !sStop) sCvFe.wait_for(lk, std::chrono::milliseconds(2));
            if (sStop) return nullptr;
            c = sChunks[sChTail % kRing];
            sFeBusy = true;
            if (c.reset) {
                if (left.n) { --sSegPending[left.seg]; left.n = 0; sCvGame.notify_all(); }
            } else if (carry.empty() && vgx::two::On()) {
                const uint8_t* endP = c.p + c.n;
                runP = c.p;
                if (left.n) {
                    if (left.p + left.n == c.p && left.seg == c.seg) { runP = left.p; hadLeft = true; }
                    else { carry.assign(left.p, left.p + left.n); --sSegPending[left.seg]; left.n = 0; runP = nullptr; sCvGame.notify_all(); }   // (another segment: copied, as before)
                }
                if (runP) {
                    while (sChTail + k < sChHead) {
                        const Chunk& d = sChunks[(sChTail + k) % kRing];
                        if (d.reset || d.seg != c.seg || d.p != endP) break;
                        endP += d.n;
                        ++k;
                    }
                    runN = static_cast<size_t>(endP - runP);
                }
            }
        }
        const auto t0 = port::SteadyNow();
        if (runP) {
            // ---- the run, in place
            size_t usedAll = 0;
            while (usedAll < runN) {
                const size_t used = vgx::ProcessStream(runP + usedAll, static_cast<uint32_t>(runN - usedAll), false);
                if (!used) break;
                usedAll += used;
            }
            sFeNs.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(port::SteadyNow() - t0).count()), std::memory_order_relaxed);
            if (spsc) {
                uint32_t rel = k + (hadLeft ? 1u : 0u);
                if (usedAll < runN) { left = Left{runP + usedAll, runN - usedAll, c.seg}; --rel; }
                else left.n = 0;
                if (rel) sSegCons[c.seg].store(sSegCons[c.seg].load(std::memory_order_relaxed) + rel, std::memory_order_release);
                sFeBusyAt.store(false, std::memory_order_release);
                sChTailAt.store(spscTail + k, std::memory_order_release);
                sWakeGame->WakeIfSleeping();
                continue;
            }
            std::unique_lock<port::LwMutex> lk(sMtx);
            if (usedAll < runN) { left = Left{runP + usedAll, runN - usedAll, c.seg}; ++sSegPending[c.seg]; }   // (held until the next call has it)
            else left.n = 0;
            if (hadLeft) --sSegPending[c.seg];                                                                   // (the old hold: its bytes were part of this run)
            sChTail += k;
            sSegPending[c.seg] -= k;
            sFeBusy = false;
            sCvGame.notify_all();
            continue;
        }
        if (c.reset) carry.clear();
        const uint8_t* p = c.p;
        size_t n = c.n;
        if (!carry.empty()) {           // (rare: a chunk ended inside a command)
            carry.insert(carry.end(), p, p + n);
            p = carry.data();
            n = carry.size();
        }
        size_t usedAll = 0;
        while (usedAll < n) {
            const size_t used = vgx::ProcessStream(p + usedAll, static_cast<uint32_t>(n - usedAll), false);
            if (!used) break;
            usedAll += used;
        }
        if (usedAll < n) {
            if (p == carry.data()) { std::memmove(carry.data(), carry.data() + usedAll, n - usedAll); carry.resize(n - usedAll); }
            else carry.assign(p + usedAll, p + n);
        } else {
            carry.clear();
        }
        sFeNs.fetch_add(static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(port::SteadyNow() - t0).count()), std::memory_order_relaxed);
        if (spsc) {
            if (!c.reset) sSegCons[c.seg].store(sSegCons[c.seg].load(std::memory_order_relaxed) + 1u, std::memory_order_release);
            sFeBusyAt.store(false, std::memory_order_release);
            sChTailAt.store(spscTail + 1u, std::memory_order_release);
            sWakeGame->WakeIfSleeping();
        } else {
            std::unique_lock<port::LwMutex> lk(sMtx);
            ++sChTail;
            if (!c.reset) --sSegPending[c.seg];
            sFeBusy = false;
            sCvGame.notify_all();
        }
    }
}

void* BeMain(void*) {
    if (sThreadInit) sThreadInit(1);
    bool ok = vgx::host::CreateContext();
    if (ok) ok = vgx::backend::Init(sRenderW, sRenderH);
    const bool spsc = SpscOn();
    if (spsc) {
        sBeOk = ok;
        sBeStartedAt.store(true, std::memory_order_release);
        sWakeGame->WakeIfSleeping();
    } else {
        std::unique_lock<port::LwMutex> lk(sMtx);
        sBeStarted = true;
        sBeOk = ok;
        sCvGame.notify_all();
    }
    if (!ok) return nullptr;
    for (;;) {
        Job j;
        uint32_t jt = 0;
        if (spsc) {
            jt = sJobTail.load(std::memory_order_relaxed);
            while (sJobHead.load(std::memory_order_acquire) == jt && !sStopAt.load(std::memory_order_acquire)) {
                sWakeBe->WaitMs(2, [jt] { return sJobHead.load(std::memory_order_acquire) != jt || sStopAt.load(std::memory_order_acquire); });
            }
            if (sStopAt.load(std::memory_order_acquire)) return nullptr;
            sBeBusyAt.store(true, std::memory_order_release);
            j = sJobRing[jt & (kJobRing - 1)];
        } else {
            std::unique_lock<port::LwMutex> lk(sMtx);
            while (sJobs.empty() && !sStop) sCvBe.wait_for(lk, std::chrono::milliseconds(2));
            if (sStop) return nullptr;
            j = sJobs.front();
            sBeBusy = true;
        }
        if (j.cap) vgx::backend::RequestCapture(true);
        sBeTag = j.tag;
        vgx::SubmitToBackend(*j.buf);                // (counts the back end's time)
        KeepPicture(j.cap);
        sBeTag = Tag();
        if (j.cap) { vgx::backend::RequestCapture(false); delete j.cap; }
        j.buf->clear();
        if (spsc) {
            const uint32_t fh = sFreeHead.load(std::memory_order_relaxed);
            sFreeSlots.Put(j.buf);
            sFreeHead.store(fh + 1u, std::memory_order_release);
            ++sBeFrames;
            sBeBusyAt.store(false, std::memory_order_release);
            sJobTail.store(jt + 1u, std::memory_order_release);
            sWakeFree->WakeIfSleeping();
            sWakeGame->WakeIfSleeping();
        } else {
            std::unique_lock<port::LwMutex> lk(sMtx);
            sJobs.pop_front();
            sFree.push_back(j.buf);
            ++sBeFrames;
            sBeBusy = false;
            sCvFree.notify_all(); sCvGame.notify_all();
        }
    }
}

pthread_t sFeT, sBeT;
bool sFeMade, sBeMade;
bool StartThread(void* (*fn)(void*), size_t stack) {
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, stack);
    pthread_t t;
    const int rc = pthread_create(&t, &attr, fn, nullptr);
    pthread_attr_destroy(&attr);
    if (rc != 0) return false;
    if (fn == &FeMain) { sFeT = t; sFeMade = true; } else { sBeT = t; sBeMade = true; }
    return true;
}

// Delivers what the stream raised to the interrupt handlers, on the calling (game) thread. Handlers may raise nothing themselves.
int DeliverEvents() {
    if (sInDeliver) return 0;
    int done = 0;
    sInDeliver = true;
    if (SpscOn()) {
        uint32_t tail = sEvtTail.load(std::memory_order_relaxed);
        for (;;) {
            const uint32_t head = sEvtHead.load(std::memory_order_acquire);
            if (tail == head) break;
            const Evt e = sEvtRing[tail & (kEvtRing - 1)];
            ++tail;
            sEvtTail.store(tail, std::memory_order_release);
            if (e.irq == 0x12) reinterpret_cast<volatile uint16_t*>(__PortGXPERegs)[7] = e.token;
            if (e.irq != 0x12 || e.interrupt) Raise(e.irq);
            ++done;
        }
        sInDeliver = false;
        return done;
    }
    for (;;) {
        Evt e;
        {
            std::unique_lock<port::LwMutex> lk(sMtx);
            if (sEvtQ.empty()) { sEvtPending.store(0, std::memory_order_release); break; }
            e = sEvtQ.front();
            sEvtQ.pop_front();
            sEvtPending.store(static_cast<uint32_t>(sEvtQ.size()), std::memory_order_release);
        }
        if (e.irq == 0x12) reinterpret_cast<volatile uint16_t*>(__PortGXPERegs)[7] = e.token;
        if (e.irq != 0x12 || e.interrupt) Raise(e.irq);
        ++done;
    }
    sInDeliver = false;
    return done;
}

// Waits (game thread) until the front end has parsed everything published.
void WaitFeIdle() {
    if (SpscOn()) {
        auto idle = [] {
            return sChHeadAt.load(std::memory_order_acquire) == sChTailAt.load(std::memory_order_acquire) &&
                   !sFeBusyAt.load(std::memory_order_acquire);
        };
        if (idle()) return;
        const int64_t t0 = NowNs();
        while (!idle()) sWakeGame->WaitMs(2, idle);
        sGameWaitNs += static_cast<uint64_t>(NowNs() - t0);
        return;
    }
    const int64_t t0 = NowNs();
    {
        std::unique_lock<port::LwMutex> lk(sMtx);
        while (sChHead != sChTail || sFeBusy) sCvGame.wait_for(lk, std::chrono::milliseconds(2));
    }
    sGameWaitNs += static_cast<uint64_t>(NowNs() - t0);
}
} // namespace

extern "C" int gxglue_threaded(void) { return Threaded() ? 1 : 0; }
extern "C" uint8_t* gxglue_pipe_segment(int i) { return sSeg[i & 1]; }
extern "C" uint32_t gxglue_pipe_segment_size(void) { return kSegSize; }

static uint8_t* sHsdnSeg[2] = {nullptr, nullptr};
extern "C" void gxglue_hsdn_set_segments(uint8_t* s0, uint8_t* s1) {
    sHsdnSeg[0] = s0;
    sHsdnSeg[1] = s1;
    vgx::hsdn::SetSegments(s0, s1);
}

// The game thread is about to write into segment `seg`: the front end must be done with what it held before.
extern "C" void gxglue_pipe_acquire(int seg) {
    if (SpscOn()) {
        const uint32_t s = static_cast<uint32_t>(seg & 1);
        const uint32_t prod = sSegProd[s].load(std::memory_order_relaxed);
        if (sSegCons[s].load(std::memory_order_acquire) == prod) return;
        const int64_t t0 = NowNs();
        while (sSegCons[s].load(std::memory_order_acquire) != prod) {
            sWakeGame->WaitMs(2, [s, prod] { return sSegCons[s].load(std::memory_order_acquire) == prod; });
        }
        sGameWaitNs += static_cast<uint64_t>(NowNs() - t0);
        return;
    }
    const int64_t t0 = NowNs();
    bool waited = false;
    {
        std::unique_lock<port::LwMutex> lk(sMtx);
        while (sSegPending[seg & 1]) { waited = true; sCvGame.wait_for(lk, std::chrono::milliseconds(2)); }
    }
    if (waited) sGameWaitNs += static_cast<uint64_t>(NowNs() - t0);
}

// Bytes [from, to) of segment `seg` are the front end's now.
extern "C" void gxglue_pipe_publish(int seg, uint32_t from, uint32_t to) {
    if (SpscOn()) {
        const uint32_t s = static_cast<uint32_t>(seg & 1);
        const uint32_t h = sChHeadAt.load(std::memory_order_relaxed);
        while (h - sChTailAt.load(std::memory_order_acquire) >= kRing) {
            sWakeGame->WaitMs(2, [h] { return h - sChTailAt.load(std::memory_order_acquire) < kRing; });
        }
        sChunks[h & (kRing - 1)] = Chunk{sSeg[s] + from, to - from, s, false};
        sSegProd[s].store(sSegProd[s].load(std::memory_order_relaxed) + 1u, std::memory_order_relaxed);
        sChHeadAt.store(h + 1u, std::memory_order_release);
        sBytes.fetch_add(to - from, std::memory_order_relaxed);
        sWakeFe->WakeIfSleeping();
        return;
    }
    std::unique_lock<port::LwMutex> lk(sMtx);
    while (sChHead - sChTail >= kRing) sCvGame.wait_for(lk, std::chrono::milliseconds(2));
    sChunks[sChHead++ % kRing] = Chunk{sSeg[seg & 1] + from, to - from, static_cast<uint32_t>(seg & 1), false};
    ++sSegPending[seg & 1];
    sBytes.fetch_add(to - from, std::memory_order_relaxed);
    sCvFe.notify_all();
}

// GXAbortFrame threw the unpublished tail away: what the front end holds of a command that was cut at the end of the last chunk is not part of the stream now.
extern "C" void gxglue_pipe_reset(void) {
    if (SpscOn()) {
        const uint32_t h = sChHeadAt.load(std::memory_order_relaxed);
        while (h - sChTailAt.load(std::memory_order_acquire) >= kRing) {
            sWakeGame->WaitMs(2, [h] { return h - sChTailAt.load(std::memory_order_acquire) < kRing; });
        }
        sChunks[h & (kRing - 1)] = Chunk{nullptr, 0, 0, true};
        sChHeadAt.store(h + 1u, std::memory_order_release);
        sWakeFe->WakeIfSleeping();
        return;
    }
    std::unique_lock<port::LwMutex> lk(sMtx);
    while (sChHead - sChTail >= kRing) sCvGame.wait_for(lk, std::chrono::milliseconds(2));
    sChunks[sChHead++ % kRing] = Chunk{nullptr, 0, 0, true};
    sCvFe.notify_all();
}

// GXFlush's end (everything written was published). Mode 2: the order of events of the inline mode.
extern "C" void gxglue_pipe_flushed(void) {
    if (Mode() == 2) {
        WaitFeIdle();
        DeliverEvents();
    }
}

// Explicit front-end drain before freeing dynamic vertex/display-list memory (e.g. grStaticBake_FreeGObj) in Mode 1.
extern "C" void gxglue_wait_fe_idle(void) {
    if (!Threaded() || !OnGameThread()) return;
    __PortGXFifoFlush();
    WaitFeIdle();
}

// Pacing for hosts with no display clock (the host harness runs a virtual one, so the game would run frames far ahead of a slow front end and skip their
// drawing): wait until the front end has parsed everything the game published (the frame's draw-done is then delivered at this boundary, as a console's retrace would find it).
extern "C" void gxglue_pace(void) {
    if (!Threaded()) return;
    if (SpscOn()) {
        const uint32_t target = sChHeadAt.load(std::memory_order_relaxed);
        if (static_cast<int32_t>(sChTailAt.load(std::memory_order_acquire) - target) >= 0) return;
        const int64_t t0 = NowNs();
        while (static_cast<int32_t>(sChTailAt.load(std::memory_order_acquire) - target) < 0) {
            sWakeGame->WaitMs(2, [target] { return static_cast<int32_t>(sChTailAt.load(std::memory_order_acquire) - target) >= 0; });
        }
        sGameWaitNs += static_cast<uint64_t>(NowNs() - t0);
        return;
    }
    uint32_t target;
    {
        std::unique_lock<port::LwMutex> lk(sMtx);
        target = sChHead;
    }
    const int64_t t0 = NowNs();
    {
        std::unique_lock<port::LwMutex> lk(sMtx);
        while (static_cast<int32_t>(sChTail - target) < 0) sCvGame.wait_for(lk, std::chrono::milliseconds(2));
    }
    sGameWaitNs += static_cast<uint64_t>(NowNs() - t0);
}

extern "C" void gxglue_deliver(void) {
    if (SpscOn()) {
        if (__builtin_expect(sEvtHead.load(std::memory_order_relaxed) == sEvtTail.load(std::memory_order_relaxed), 1)) return;
        if (OnGameThread()) DeliverEvents();
        return;
    }
    if (sEvtPending.load(std::memory_order_acquire) && OnGameThread()) DeliverEvents();
}

// OSSleepThread's replacement while the game waits for an interrupt (GXWaitDrawDone): returns after the handlers of the events that came ran.
extern "C" void gxglue_irq_wait(void) {
    const int64_t t0 = NowNs();
    int64_t lastNote = t0;
    const bool spsc = SpscOn();
    for (;;) {
        if (DeliverEvents()) break;
        if (spsc) {
            sWakeGame->WaitMs(2, [] { return sEvtHead.load(std::memory_order_acquire) != sEvtTail.load(std::memory_order_relaxed); });
        } else {
            std::unique_lock<port::LwMutex> lk(sMtx);
            if (sEvtQ.empty()) sCvGame.wait_for(lk, std::chrono::milliseconds(2));
        }
        const int64_t now = NowNs();
        if (now - lastNote > 5000000000ll) {
            lastNote = now;
            if (spsc) {
                std::fprintf(stderr, "gxglue: the game has waited %.0f s for a GX interrupt (front end busy %d, chunks %u, jobs %u)\n", (now - t0) / 1e9,
                             sFeBusyAt.load(std::memory_order_relaxed) ? 1 : 0,
                             sChHeadAt.load(std::memory_order_relaxed) - sChTailAt.load(std::memory_order_relaxed),
                             sJobHead.load(std::memory_order_relaxed) - sJobTail.load(std::memory_order_relaxed));
            } else {
                std::unique_lock<port::LwMutex> lk(sMtx);
                std::fprintf(stderr, "gxglue: the game has waited %.0f s for a GX interrupt (front end busy %d, chunks %u, jobs %u)\n", (now - t0) / 1e9, sFeBusy ? 1 : 0, sChHead - sChTail, static_cast<unsigned>(sJobs.size()));
            }
        }
    }
    sGameWaitNs += static_cast<uint64_t>(NowNs() - t0);
}

// What gxglue_drain_ms would still wait for (a report only: read without a lock in the mutex build).
extern "C" void gxglue_busy(unsigned* chunks, int* fe, unsigned* jobs, int* be) {
    if (SpscOn()) {
        *chunks = sChHeadAt.load(std::memory_order_acquire) - sChTailAt.load(std::memory_order_acquire);
        *fe = sFeBusyAt.load(std::memory_order_acquire) ? 1 : 0;
        *jobs = sJobHead.load(std::memory_order_acquire) - sJobTail.load(std::memory_order_acquire);
        *be = sBeBusyAt.load(std::memory_order_acquire) ? 1 : 0;
        return;
    }
    std::unique_lock<port::LwMutex> lk(sMtx);
    *chunks = sChHead - sChTail; *fe = sFeBusy ? 1 : 0; *jobs = static_cast<unsigned>(sJobs.size()); *be = sBeBusy ? 1 : 0;
}

// Waits until the front end and the back end have finished everything the game wrote (tests, shutdown).
// gxglue_drain_ms: the same, for at most `ms`; 1 when everything is finished (GXV_PREWARM: the match's first tick waits for its prewarm pictures, bounded).
extern "C" int gxglue_drain_ms(unsigned ms) {
    const bool spsc = SpscOn();
    if (!Threaded() || !(spsc ? sBeStartedAt.load(std::memory_order_acquire) : sBeStarted)) return 1;
    if (OnGameThread()) __PortGXFifoFlush();   // (what the game wrote and has not published; another thread must not touch the game's write pointer)
    const int64_t t0 = NowNs();
    if (spsc) {
        auto drained = [] {
            return sChHeadAt.load(std::memory_order_acquire) == sChTailAt.load(std::memory_order_acquire) &&
                   !sFeBusyAt.load(std::memory_order_acquire) &&
                   sJobHead.load(std::memory_order_acquire) == sJobTail.load(std::memory_order_acquire) &&
                   !sBeBusyAt.load(std::memory_order_acquire);
        };
        while (!drained()) {
            if (NowNs() - t0 >= static_cast<int64_t>(ms) * 1000000ll) return 0;
            sWakeGame->WaitMs(2, drained);
        }
        return 1;
    }
    std::unique_lock<port::LwMutex> lk(sMtx);
    while (sChHead != sChTail || sFeBusy || !sJobs.empty() || sBeBusy) {
        if (NowNs() - t0 >= static_cast<int64_t>(ms) * 1000000ll) return 0;
        sCvGame.wait_for(lk, std::chrono::milliseconds(2));
    }
    return 1;
}
extern "C" void gxglue_drain(void) { if (!gxglue_drain_ms(30000)) std::fprintf(stderr, "gxglue: drain gave up after 30 s\n"); }
extern "C" void gxglue_set_thread_init(void (*fn)(int role)) { sThreadInit = fn; }
extern "C" void gxglue_set_game_thread_check(int (*fn)(void)) { sOnGameThread = fn; }
extern "C" void gxglue_set_copy_hook(void (*fn)(void)) { __PortGXCopyHook = fn; }
extern "C" int gxglue_tag_selftest(int on) { if (on >= 0) sTagCheck = on != 0; return static_cast<int>(sTagBad); }

// The display copy's tag. The platform's copy hook (game thread, called by GXCopyDisp before it writes the copy) says what is true of the picture
// being finished; the facts travel in the stream with the copy and reach the back end's present hook with the picture (gxglue_picture_tag).
extern "C" void gxglue_tag_picture(uint32_t flags, void* ptr) {
    {
        std::unique_lock<port::LwMutex> lk(sMtx);
        sTagQ.push_back(Tag{flags, ptr});
    }
    if (!__PortGXFifoMarker(200, 2u << 8)) {   // (no linked FIFO: nothing to tag)
        std::unique_lock<port::LwMutex> lk(sMtx);
        sTagQ.pop_back();
    }
}
// The tag of the picture being presented (the present hook's thread).
extern "C" void gxglue_picture_tag(uint32_t* flags, void** ptr) {
    const Tag& t = Threaded() ? sBeTag : sFeTag;
    if (flags) *flags = t.flags;
    if (ptr) *ptr = t.ptr;
}

// A heap block was freed: what vgx cached of it is stale. The front end may still be parsing a picture that read it, so the notification takes its
// place in the stream (it must not re-validate an entry after the free); a big block (an archive, a scene's data) waits for the parser instead.
extern "C" void gxglue_notify_free(const void* p, size_t n) {
    if (!Threaded() || !OnGameThread()) { gxglue_notify_write(p, n); return; }
    if (!RangeTouchedByGx(p, n)) return;  // never referenced by GX (e.g. audio / DVD / decode buffer): no WaitFeIdle() or stream marker needed
    if (n >= (256u << 10)) {
        __PortGXFifoFlush();
        WaitFeIdle();
        gxglue_notify_write(p, n);
        ClearRangeTouchedByGx(p, n);
        return;
    }
    {
        std::unique_lock<port::LwMutex> lk(sMtx);
        sFreeQ.push_back(Range{p, n});
    }
    if (!__PortGXFifoMarker(200, 3u << 8)) {
        {
            std::unique_lock<port::LwMutex> lk(sMtx);
            sFreeQ.pop_back();
        }
        gxglue_notify_write(p, n);
    }
}
extern "C" void gxglue_prewarm_texture(const gxglue_texture* t) {
    if (!t || !t->image) return;
    if (OnGameThread()) {
        MarkGxTouchedHost(t->image);
        MarkGxTouchedHost(t->tlut);
    }
    {
        std::unique_lock<port::LwMutex> lk(sMtx);
        sTexQ.push_back(*t);
    }
    if (!__PortGXFifoMarker(200, 4u << 8)) {   // (no linked FIFO: its first draw makes it)
        std::unique_lock<port::LwMutex> lk(sMtx);
        sTexQ.pop_back();
    }
}
extern "C" uint64_t gxglue_game_wait_ns(void) { return sGameWaitNs; }

// ------------------------------------------------------------------------------------------------ the inline path
extern "C" size_t gxglue_consume(const uint8_t* data, size_t len) {
    const auto t0 = port::SteadyNow();
    const uint64_t back0 = gBackNs.load(std::memory_order_relaxed);
    const size_t used = vgx::ProcessStream(data, static_cast<uint32_t>(len), false);
    // (a display copy inside the stream runs the back end inline: its time is counted apart)
    const uint64_t ns = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(port::SteadyNow() - t0).count());
    const uint64_t be = gBackNs.load(std::memory_order_relaxed) - back0;
    sFeNs.fetch_add(ns > be ? ns - be : 0, std::memory_order_relaxed);
    sBytes.fetch_add(used, std::memory_order_relaxed);
    return used;
}

// ------------------------------------------------------------------------------------------------ public API
// Melee HD's picture-quality defaults for vgx: a fixed render size (960x544) turns the quality ladder off, so everything the ladder would have
// chosen is set here, once, before vgx reads its switches.  Each is a default only (setenv without overwrite): config.txt / the environment win.
// One line per feature (docs: reports/p1-gfx.md).
extern "C" void melee_options_gfx_env(void) __attribute__((weak));   // platforms/vita-hd/src/options.c: the player's graphics options (HD Settings)
static void MeleeGfxDefaults() {
    // The player's options first (setenv without overwrite: config.txt / the environment still win), then the built-in defaults below, which equal the
    // options' own defaults.
    if (melee_options_gfx_env) melee_options_gfx_env();
    static const char* const kDefaults[][2] = {
        {"GXV_RENDER_MSAA", "2"},      // EFB 2x multisampling, fixed (EFB only; offscreen copies stay single-sampled)
        {"GXV_EDGE_WITH_MSAA", "1"},   // run whole-picture edge smoothing on 2x MSAA EFB as well (HD Settings 1-10 slider)
        {"GXV_SHADOW_SCALE_X100", "200"}, // full crisp 2x HD fighter/item shadow passes
        {"GXV_EDGE_AA", "1"},          // whole-picture edge smoothing at the present
        {"GXV_EDGE_AA_NATIVE", "1"},   // ... also when the picture is shown 1:1 (960x544)
        {"GXV_FIX_LINES", "1"},        // GX_POINTS / lines as quads of GX's size (Fountain's star particles: the console drew them as big flat squares)
        {"GXV_POINT_SIZE", "1"},       // static point runs (cached display lists of GX_POINTS: Fountain's star model) get a vertex shader that writes gl_PointSize / PSIZE (GX's size, in render pixels)
        {"GXV_FIX_LINES_DL", "2"},     // cached lists holding lines are not kept (drawn widened); bit 0 = the same for points (the fallback of GXV_POINT_SIZE), 0 = none
        {"GXV_REFLECT_SCALE_X100", "400"}, // the tiniest isolated passes (Fountain's 80x60 water reflection) drawn at 4x the render scale (480x272), not 2x; up to 800
        {"GXV_REFLECT_LINEAR", "1"},   // ... and always read with bilinear filtering
        {"GXV_PRESENT_FAST", "1"},
        {"GXV_PRESENT_FAST_EDGE", "100"}, // default fast-present edge threshold (HD Settings strength 6)
        {"GXV_AUTOMIP", "1"},          // mip chains for textures the game declares without mips (stage floors and far surfaces stop shimmering)
        {"GXV_LA88_MIPS", "1"},        // ... also for I4 / I8 / IA4 / IA8 (gated: the back end's probe)
        {"GXV_ANISO", "2"},            // anisotropic filtering (vitaGL ANISO_SWITCH), ...
        {"GXV_VGL_ANISO_SCOPE", "1"},  // ... only on opaque depth-writing draws (floors, walls), not on blended particles
        {"GXV_ANISO_MINSIZE", "64"},   // ... and not on textures under 64 texels a side
        {"GXV_ATOC", "1"},             // alpha-to-coverage for alpha-tested cut-outs on the multisampled EFB (probe-gated: the hard test where the GL refuses)     // the one-pass present (edge5): cheapest good-looking smoothing, HUD redrawn plainly
    };
    for (const auto& kv : kDefaults) setenv(kv[0], kv[1], 0);
}

#if !defined(__vita__)
static void StopAtExit();
#endif

namespace vgx { void VisfixLog(const char* line); }
// visfix: one log line (log.txt on the console) with the switches that decide how the console draws differently from the host harness: the console writes
// only GXV_* lines of config.txt into the environment, everything else is a vgx default ("-" = not set, the code's own default applies: GXV_SPLIT is on
// for the console, GXV_UNI_SHADOW / GXV_UNI_SMALL come from melee_vgx_defaults group 8).
static void LogVisfixSwitches(const gxglue_config& c) {
    static const char* const kNames[] = {"GXV_SPLIT", "GXV_UNI_SHADOW", "GXV_UNI_SMALL", "GXV_RIGIDMERGE", "GXV_TEXBAKE", "GXV_DYNCULL", "GXV_CORNERPASS", "GXV_HOIST_GRID",
                                         "GXV_PASSHOIST", "GXV_RENDER_MSAA", "GXV_EDGE_AA", "GXV_VGL_TILED_RT", "GXV_VGL_TILED_DEPTH", "GXV_FIX_LINES", "GXV_FIX_LINES_DL", "GXV_POINT_SIZE",
                                         "GXV_SMALLPASS_SCALE_X100", "GXV_REFLECT_SCALE_X100", "GXV_REFLECT_LINEAR", "GXV_DROP_POINTS"};
    char line[480];
    int n = std::snprintf(line, sizeof line, "visfix: render %dx%d, caches %s;", c.render_width, c.render_height, c.hash_always ? "hash_always (no static lists)" : "write-tracked (static lists on)");
    for (const char* k : kNames) {
        const char* v = std::getenv(k);
        if (n < static_cast<int>(sizeof line) - 40) n += std::snprintf(line + n, sizeof line - static_cast<size_t>(n), " %s=%s", k + 4, v && *v ? v : "-");
    }
    vgx::VisfixLog(line);
}

extern "C" int gxglue_init(const gxglue_config* cfg) {
    gxglue_config c{};
    if (cfg) c = *cfg;
#ifdef __vita__
    sGameThread = sceKernelGetThreadId();
#else
    sGameThread = pthread_self();
#endif
    const char* aqEnv = std::getenv("GXV_AUTOQ");
    const bool autoqOn = aqEnv && std::atoi(aqEnv) == 1;
    if ((c.render_width > 0 && c.render_height > 0) || autoqOn) MeleeGfxDefaults();
#ifdef MELEE_HD_BACKEND_GXM
    // Direct-GXM: default vertex arena floor to 2 MiB instead of Galaxy's 6 MiB (reclaiming ~16 MiB heap while
    // still growing softly via VtxTryRoom if ever exceeded; explicit GXV_ARENA_KIB env/config still overrides).
    setenv("GXV_ARENA_KIB", "2048", 0);
#endif
    sAuto = c.auto_regions != 0;
    gDump.store(std::getenv("GXGLUE_DUMP") != nullptr ? 1 : 0, std::memory_order_relaxed);
    sGuestBanks = !c.hash_always;
    if (Threaded()) {
        // The back end's thread makes the context and the back end (the thread that does it is the one that draws).
        const bool spsc = SpscOn();
        if (spsc) {
            sWakeGame->Init("gxglue_gm");
            sWakeFe->Init("gxglue_fe");
            sWakeBe->Init("gxglue_be");
            sWakeFree->Init("gxglue_fr");
        }
        sRenderW = c.render_width;
        sRenderH = c.render_height;
        const vgx::arena::Floors& floors = vgx::arena::Get();
#ifdef MELEE_HD_BACKEND_GXM
        long depth = 2;   // Direct-GXM: 2 frame buffers save heap + 1 frame standing latency while keeping FE/BE overlap
#else
        long depth = 3;   // (console: 3 frame buffers 25.6 fps vs 2 24.4, Fountain 4P with the finisher on the fourth core)
#endif
        if (const char* e = std::getenv("MELEE_VGX_QUEUE")) if (*e) depth = std::strtol(e, nullptr, 0);
        if (depth < 1) depth = 1;
        if (depth > 6) depth = 6;
        for (long i = 0; i < depth; ++i) {
            vgx::CmdBuf* b = new vgx::CmdBuf();
            vgx::arena::Reserve(*b, floors);
            if (spsc) sFreeSlots.Put(b);
            else sFree.push_back(b);
        }
        if (spsc) sFreeHead.store(static_cast<uint32_t>(depth), std::memory_order_release);
        vgx::arena::Reserve(vgx::Pending(), floors);
        sSeg[0] = static_cast<uint8_t*>(std::malloc(2u * kSegSize));
        if (!sSeg[0]) return 3;
        sSeg[1] = sSeg[0] + kSegSize;
        if (!StartThread(&BeMain, 4u << 20)) return 1;
        if (spsc) {
            while (!sBeStartedAt.load(std::memory_order_acquire)) {
                sWakeGame->WaitMs(20, [] { return sBeStartedAt.load(std::memory_order_acquire); });
            }
        } else {
            std::unique_lock<port::LwMutex> lk(sMtx);
            while (!sBeStarted) sCvGame.wait_for(lk, std::chrono::milliseconds(20));
        }
        if (!sBeOk) return 1;
    } else {
        if (!vgx::host::CreateContext()) return 1;
        if (!vgx::backend::Init(c.render_width, c.render_height)) return 2;
    }
    vgx::ResetState();
    vgx::hsdn::Reset();
    vgx::hsdn::SetSegments(sHsdnSeg[0], sHsdnSeg[1]);
    vgx::GuestHooks h;
    h.arrayLE = &ArrayLE; h.resolve = &Resolve; h.peFinish = &PeFinish; h.peToken = &PeToken; h.displayCopy = &DisplayCopy; h.hostMarker = &HostMarker;
    vgx::SetGuestHooks(h);
    vgx::hdtex::Install(port_log ? &port_log : nullptr);   // HD texture pack (ux0:data/melee-hd/textures): nothing happens without the folder
    LogVisfixSwitches(c);
    if (c.render_width > 0 && c.render_height > 0) {
        vgx::SetPointRenderScale(std::sqrt(static_cast<float>(c.render_width) / static_cast<float>(c.efb_width ? c.efb_width : 640) * static_cast<float>(c.render_height) / static_cast<float>(c.efb_height ? c.efb_height : 480)));
    } else if (autoqOn) {
        int qw = 960, qh = 544, qs = 1;
        vgx::backend::QualityRungSize(qw, qh, qs);
        if (qw <= 0 || qh <= 0) { qw = 960; qh = 544; }
        vgx::SetPointRenderScale(std::sqrt(static_cast<float>(qw) / static_cast<float>(c.efb_width ? c.efb_width : 640) * static_cast<float>(qh) / static_cast<float>(c.efb_height ? c.efb_height : 480)));
    }
    vgx::g.efbW = static_cast<uint16_t>(c.efb_width ? c.efb_width : 640);
    vgx::g.efbH = static_cast<uint16_t>(c.efb_height ? c.efb_height : 456);
    vgx::QueueSetTarget();
    if (Threaded()) {
        vgx::SetFrameSink(&FrameSink);
        if (!StartThread(&FeMain, 2u << 20)) return 1;
#if !defined(__vita__)
        std::atexit(&StopAtExit);
#endif
    }
    return 0;
}
#if !defined(__vita__)
// Process exit on a host: the threads end first, so that nothing of the pipeline runs while the C library destroys the statics the front end
// still uses (a function-local static of vgx that was built after this was registered is destroyed before an atexit handler of ours runs, so
// the host calls gxglue_shutdown() itself ahead of exit(); the atexit hook is only the fallback).
static void StopAtExit() {
    const bool spsc = SpscOn();
    if (!Threaded() || !(spsc ? sBeStartedAt.load(std::memory_order_acquire) : sBeStarted)) return;
    gxglue_drain();
    if (spsc) {
        sStopAt.store(true, std::memory_order_release);
        sWakeFe->ForceWake();
        sWakeBe->ForceWake();
        sWakeFree->ForceWake();
        sWakeGame->ForceWake();
    } else {
        std::unique_lock<port::LwMutex> lk(sMtx);
        sStop = true;
        sCvFe.notify_all(); sCvBe.notify_all(); sCvFree.notify_all(); sCvGame.notify_all();
    }
    if (sFeMade) pthread_join(sFeT, nullptr);
    if (sBeMade) pthread_join(sBeT, nullptr);
    sFeMade = sBeMade = false;
    sBeStarted = false;
    sBeStartedAt.store(false, std::memory_order_release);
}
#endif
extern "C" void gxglue_shutdown(void) {
    gxglue_drain();
#if !defined(__vita__)
    StopAtExit();
#endif
}
extern "C" void gxglue_set_array_le(int cp_array_index, int little_endian) {
    cp_array_index &= 15;
    // In the stream, so that the front end applies it between the same two commands as the game wrote it, whichever thread it runs on.
    // fecut: a marker that repeats what the front end was last told for this array says nothing new (MELEE_GX_ARRAYLE_SAME=0: always send)
    const uint8_t want = little_endian ? 2 : 1;
    if (sArraySent[cp_array_index] == want && ArrayLeSkipSame() && __PortGXShLive) return;
    if (__PortGXFifoMarker(200, static_cast<uint32_t>(cp_array_index | (little_endian ? 16 : 0)))) { sArraySent[cp_array_index] = want; return; }
    sArraySent[cp_array_index] = 0;
    // (no linked FIFO to write it into, a display list being recorded: out of band, as before)
    sArrayLE[cp_array_index].store(little_endian ? 1 : 0, std::memory_order_relaxed);
    if (!Threaded()) vgx::g.cpArrayStale |= static_cast<uint16_t>(1u << cp_array_index);
}
extern "C" void gxglue_set_all_arrays_le(int little_endian) { for (int i = 0; i < 16; ++i) gxglue_set_array_le(i, little_endian); }
extern "C" void __PortGXShDlWrite(const void* p, size_t n);
extern "C" void gxglue_notify_write(const void* p, size_t n) {
    __PortGXShDlWrite(p, n); vgx::hle::NotifyGuestWrite(p, static_cast<uint32_t>(n > 0xFFFFFFF0u ? 0xFFFFFFF0u : n)); }
extern "C" void gxglue_invalidate_all(void) { for (int i = 0; i < sRegN; ++i) vgx::hle::NotifyGuestWrite(sReg[i].host, sReg[i].size); }
extern "C" void gxglue_irq_register(int irq, gxglue_irq_handler fn) { if (irq >= 0 && irq < 0x20) sIrq[irq] = fn; }
extern "C" void gxglue_request_png(const char* path) {
    {
        std::unique_lock<port::LwMutex> lk(sMtx);
        sCapQueue.push_back(path);
    }
    if (!__PortGXFifoMarker(200, 1u << 8)) HostMarker(1u << 8);   // (the same, outside the stream when none is linked)
}
extern "C" uint64_t gxglue_frames(void) { return sFrames.load(std::memory_order_relaxed); }
extern "C" int gxglue_last_frame(const uint8_t** px, int* w, int* h) { gxglue_drain(); if (sLastFrame.empty()) return 0; *px = sLastFrame.data(); *w = sLastW; *h = sLastH; return 1; }
extern "C" uint64_t gxglue_frontend_ns(void) { return sFeNs.load(std::memory_order_relaxed); }
extern "C" uint64_t gxglue_stream_bytes(void) { return sBytes.load(std::memory_order_relaxed); }
extern "C" uint64_t gxglue_backend_ns(void) { return gBackNs.load(std::memory_order_relaxed); }
extern "C" void gxglue_reset_stats(void) { sFeNs = 0; sBytes = 0; gBackNs = 0; }

extern "C" uint32_t __PortGXPeekARGB(uint16_t, uint16_t) { return 0xFFFFFFFFu; }  // no read-back: "fully visible", as Galaxy's vgx path
extern "C" uint32_t __PortGXPeekZ(uint16_t, uint16_t) { return 0x00FFFFFFu; }

// (GXV_FE_TWOCORE: vgx's second worker asks, at a byte-order marker, whether the table already holds the value; vgx_state.cpp, kind 200 op 0)
extern "C" int vgx2_host_array_le(int index) { return sArrayLE[index & 15].load(std::memory_order_relaxed) != 0 ? 1 : 0; }

// (fecut: the game's register shadow, gx_fifo_gc.c: the display lists the front end found writing registers, and a line for log.txt)
namespace vgx { uint32_t DlStateSeen(); void SetHsdStateListPool(const void* p, uint32_t n); void VisfixLog(const char* line); }
extern "C" void gxglue_set_statelist_pool(const void* p, uint32_t n) { vgx::SetHsdStateListPool(p, n); }
extern "C" uint32_t gxglue_dl_state_seen(void) { return vgx::DlStateSeen(); }
extern "C" void gxglue_log_line(const char* line) { vgx::VisfixLog(line); }
