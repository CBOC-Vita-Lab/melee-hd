// GXM core: initialisation, context, shader patcher, display buffers and the display queue (60 Hz), the EFB render target (MSAA 2x resolved on store),
// offscreen colour surfaces for EFB copies, scenes, the per-frame dynamic ring and the frame-in-flight fences.
#include "gxm_test_env.h"
#include "gxm_internal.h"
#include "gxm_msaa_policy.h"
#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <psp2/common_dialog.h>

namespace vgx { namespace gxm {

void PerfAutoQEnable(bool on);
Globals G;

namespace {
constexpr int kMaxScenesPerRt = 8;              // retail sceGxmCreateRenderTarget limit (SCE_GXM_MAX_SCENES_PER_RENDERTARGET)
inline int DispStridePx() { return (G.dispW + 63) & ~63; }   // multiple of 64 pixels for sceDisplaySetFrameBuf (960 for 960x544, matching E.stride)
struct DispCb { void* addr; };
struct Display {
    Mem mem[3];
    SceGxmColorSurface cs[3];
    SceGxmSyncObject* sync[3] = {};
    SceGxmSyncObject* requeueSync[2] = {};
    int requeueIdx = 0;
    SceGxmSyncObject* frontSync = nullptr;
    SceGxmRenderTarget* rt = nullptr;
    SceGxmDepthStencilSurface ds;
    Mem depthMem;
    int count = 3, back = 0, front = 0;
    void* lastQueued = nullptr;
} D;
struct Efb {
    Mem colorMem, depthMem;
    SceGxmColorSurface cs;
    SceGxmDepthStencilSurface ds;
    SceGxmTexture tex;
    SceGxmSyncObject* sync = nullptr;
    int w = 640, h = 480;       // guest EFB size (rect / viewport coordinates)
    int stride = 0;             // pixels per row of the colour buffer
    int depthStride = 0;        // pixels per row of the depth buffer (for depth copy helpers)
    bool depthTiled = false;
    bool everBegun = false;
    bool fromDisplay = false;   // colorMem came from the display ring (direct presentation) and no scene has waited for its sync object yet: the panel may still read it
} E;
Mem g_passDepthMem;
SceGxmDepthStencilSurface g_passDs;
struct Frame {
    Mem ring;
    uint32_t used = 0;
    volatile uint32_t* notifMem = nullptr;
    SceGxmNotification notif{};
    uint64_t value = 0;
    uint32_t notifVal = 0;
    const volatile uint32_t* lastWord = nullptr;   // the notification of the newest scene submitted in this slot: when it reads lastVal the GPU is done with the slot's ring
    uint32_t lastVal = 0;
    bool pending = false;
} F[kFramesInFlight];
unsigned g_slot = 0;
bool g_efbHold = true;            // GXM_EFBHOLD=0: only the scene that is presented waits for the panel (older behaviour)
bool g_fenceAll = true;           // GXM_FENCEALL=0: only a presented picture is fenced (older behaviour)
bool g_efbDepthStored = false;    // the open EFB scene stores its depth (and with it the scissor mask)
bool g_sceneOpen = false;
bool g_efbScene = false;
bool g_sceneHasDepth = false;
bool g_efbSyncWanted = false;
bool g_efbSyncArmed = false;
bool g_gxmInit = false;
void* g_ctxHostMem = nullptr;
SceneKind g_kind = SK_EFB;
Mem g_notifBlock;
volatile uint32_t* g_notifBase = nullptr;
uint32_t g_ownWord = 0, g_ownVal = 0;
constexpr unsigned kOwnWordBase = 324, kOwnWords = 128;
volatile uint32_t* OwnWord(uint32_t& v) {      // a notification word for a scene nobody else watches (perf off)
    volatile uint32_t* w = g_notifBase + kOwnWordBase + (g_ownWord++ % kOwnWords);
    v = ++g_ownVal | 0x40000000u;
    *w = 0;
    return w;
}
void FrameNote(const volatile uint32_t* w, uint32_t v) { Frame& f = F[g_slot]; f.lastWord = w; f.lastVal = v; f.value = G.frame; f.pending = true; }
float g_gpuWaitMs = 0.f;
uint32_t g_waitFence = 0, g_waitFenceUs = 0, g_waitFenceMaxUs = 0, g_waitIdle = 0, g_waitIdleUs = 0;   // tk_prof: MlGxmWait (render thread writes, the sampler reads)
uint64_t g_lastCompleted = 0;
bool g_nullDepth = true;                    // offscreen copy targets get no depth surface (falls back to the display's when the GPU refuses a scene without)
// render targets: one per (size, multisample); GXM budgets `scenesPerFrame` scenes per render target per frame, so a picture with more scenes of one size
// (many copies) takes extra render targets of that size instead of failing sceGxmBeginScene
struct RtSet { std::vector<SceGxmRenderTarget*> rt; uint16_t used = 0; uint16_t scenes = 8; uint16_t notedScene = 0; uint8_t noted = 0; };
std::map<uint64_t, RtSet> g_rtBySize;
bool g_rtWarming = false;         // CoreRtWarm: made ahead, not (yet) used by the scene

bool g_autoqOn = false;
int g_wantMsaa = SCE_GXM_MULTISAMPLE_NONE;
bool g_tier4x = false;            // over a 2x picture: the EFB depth is sized for 4x, scenes may use it (gxm_msaa_policy.h)
int g_pinMsaa = 0;                // test builds: GXM_MSAA_PIN=1|2|4: this level in every scene, whatever it costs (to measure)
bool g_abMsaa = false;            // test builds: GXM_MSAA_AB=1: 2x and 4x in turn, one "[gxm-perf]" line each (it names the level): lines side by side are 4x's cost
MsaaPolicy g_policy;
uint32_t g_sceneId = 0;           // the game's scene (MsaaMatchId / MsaaScreenId), written by the game thread
uint32_t g_patchBufSize = 0, g_patchFragSize = 0;
bool g_nextSurfaceCpuRead = false;
bool g_nextSurfaceRepeat = false;
bool g_validRegionOn = true;
bool g_validRegionSet = false;
int g_vrXMin = 0, g_vrYMin = 0, g_vrXMax = 0, g_vrYMax = 0;
std::atomic<bool> g_powerSuspended{false};
std::atomic<uint32_t> g_powerSuspendGen{0};
std::atomic<uint32_t> g_powerResumeGen{0};
std::atomic<bool> g_r8Disabled{false};
uint32_t g_seenPowerSuspendGen = 0;
uint32_t g_seenPowerResumeGen = 0;
uint64_t g_dialogCachedFrame = ~0ull;
bool g_dialogCachedOn = false;

}  // namespace
void SurfaceSetNextCpuRead(bool cpuRead) { g_nextSurfaceCpuRead = cpuRead; }
bool SurfaceNextCpuRead() { return g_nextSurfaceCpuRead; }
// The copy about to be made is sampled with GX_REPEAT (the GB8 warp ramps of m520 and m535): linear and tiled textures can only clamp, so a
// power-of-two copy of that kind is rendered twiddled. GXM_SWIZCOPY=0: the older linear / tiled surface.
void SurfaceSetNextRepeat(bool repeat) {
    static const bool on = [] { const char* e = ML_TEST_ENV("GXM_SWIZCOPY"); return !e || std::atoi(e) != 0; }();
    g_nextSurfaceRepeat = on && repeat;
}
bool SurfaceWantsSwizzled(int w, int h, bool cpuRead) {
    return g_nextSurfaceRepeat && !cpuRead && w >= 8 && h >= 8 && w <= 1024 && h <= 1024 && (w & (w - 1)) == 0 && (h & (h - 1)) == 0;
}
// Optional platform hook (pace.c, weak): 1 while the panel is not scanning out (screen off / suspend).
extern "C" int melee_pace_display_stalled(void) __attribute__((weak));
// When the panel let go of a display buffer. The GPU holds a scene that draws into a buffer still queued or on screen (its sync object); that wait is not
// GPU work, and PerfPoll takes it out of the GPU time (GXM_GPUHOLD=0: counts it as before). GXM frees the previous buffer when DisplayCb returns.
namespace {
struct FreedAt { std::atomic<const void*> buf{nullptr}; std::atomic<uint32_t> us{0}; } g_bufFree[8];
const void* g_cbPrev = nullptr;
unsigned g_bufFreeNext = 0;
struct NoteBufFree {              // runs when DisplayCb returns, whichever way
    const void* shown;
    ~NoteBufFree() {
        const void* old = g_cbPrev;
        g_cbPrev = shown;
        if (!old || old == shown) return;
        const uint32_t now = static_cast<uint32_t>(sceKernelGetSystemTimeWide());
        for (FreedAt& b : g_bufFree) if (b.buf.load(std::memory_order_relaxed) == old) { b.us.store(now, std::memory_order_release); return; }
        FreedAt& b = g_bufFree[g_bufFreeNext++ % 8u];
        b.buf.store(nullptr, std::memory_order_relaxed);
        b.us.store(now, std::memory_order_relaxed);
        b.buf.store(old, std::memory_order_release);
    }
};
const void* g_sceneHeldBuf = nullptr;      // the display buffer the open scene waits for (nullptr: it waits for none)
}
// ms (NowMs scale) at which `buf` was last let go; 0 = not known
double BufFreeMs(const void* buf) {
    for (const FreedAt& b : g_bufFree)
        if (b.buf.load(std::memory_order_acquire) == buf) {
            const uint32_t us = b.us.load(std::memory_order_acquire);
            const int64_t now = static_cast<int64_t>(sceKernelGetSystemTimeWide());
            const uint32_t ago = static_cast<uint32_t>(now) - us;
            return ago < 10000000u ? static_cast<double>(now - static_cast<int64_t>(ago)) / 1000.0 : 0.0;
        }
    return 0.0;
}
static const void* volatile g_lastShown = nullptr;
extern "C" const void* ml_gxm_last_shown(int* w, int* h, int* stridePx) {
    const void* a = g_lastShown;
    if (a) { *w = G.dispW; *h = G.dispH; *stridePx = DispStridePx(); }
    return a;
}
namespace {
DispCb MakeCb(void* addr) { return DispCb{addr}; }
int g_setFbError = 0;            // sceDisplaySetFrameBuf's last error: set by the display queue's thread, logged by the render thread
void ReportSetFbError() {        // render thread
    static bool logged = false;
    const int e = __atomic_load_n(&g_setFbError, __ATOMIC_RELAXED);
    if (e < 0 && !logged) { logged = true; Log("[gxm] sceDisplaySetFrameBuf failed 0x%08x", static_cast<unsigned>(e)); }
}
// The display queue's thread: the system's, with a 4 KiB stack. No files, no logs, no printf here or in anything it calls (tests/test_display_thread.py).
void DisplayCb(const void* data) {
    const DispCb* cb = static_cast<const DispCb*>(data);
    PerfPoll();                                                  // the display entry runs when the picture's scenes are done: a free look at the GPU's progress
    if (!cb || !cb->addr) return;
    const NoteBufFree noteFree{cb->addr};
    g_lastShown = cb->addr;
    if (melee_pace_display_stalled && melee_pace_display_stalled()) {
        sceKernelDelayThread(16u * 1000u);                       // screen off: no SetFrameBuf, no vblank wait; the picture is dropped, the frame still completes
        return;
    }
    if (G.cfg.present_filter && G.cfg.present_filter()) {        // the boot screen still owns the display: the picture is rendered but not shown
        if (G.cfg.vsync_interval > 0) sceDisplayWaitVblankStartMulti(G.cfg.vsync_interval);
        return;
    }
    // Melee's display-taken callback (melee_pace_display_gate for 30 Hz hold / flip gate + lag governor g_taken + hitch monitor).
    if (G.cfg.display_taken_cb) G.cfg.display_taken_cb(cb->addr);
    const int stride = DispStridePx();
    if (G.cfg.display_hook) G.cfg.display_hook(cb->addr, G.dispW, G.dispH, stride);
    SceDisplayFrameBuf fb;
    std::memset(&fb, 0, sizeof fb);
    fb.size = sizeof fb;
    fb.base = const_cast<void*>(cb->addr);
    fb.pitch = stride;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    fb.width = G.dispW;
    fb.height = G.dispH;
    const int dr = sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    if (dr < 0) __atomic_store_n(&g_setFbError, dr, __ATOMIC_RELAXED);
    if (G.cfg.vsync_interval > 0) sceDisplayWaitVblankStartMulti(G.cfg.vsync_interval);
}
void* HostAlloc(void*, unsigned int size) { return std::malloc(size); }
void HostFree(void*, void* p) { std::free(p); }

SceGxmRenderTarget* RtCreate(int w, int h, SceGxmMultisampleMode ms, int scenes, int* actualScenes = nullptr) {
    if (scenes < 1) scenes = 1;
    if (scenes > kMaxScenesPerRt) scenes = kMaxScenesPerRt;
    SceGxmRenderTargetParams p;
    std::memset(&p, 0, sizeof p);
    p.flags = 0;
    p.width = static_cast<uint16_t>(w);
    p.height = static_cast<uint16_t>(h);
    p.multisampleMode = ms;
    p.multisampleLocations = 0;
    p.driverMemBlock = -1;
    for (int s = scenes; s >= 1; s = (s > 1) ? (s / 2) : 0) {
        p.scenesPerFrame = static_cast<uint16_t>(s);
        SceGxmRenderTarget* rt = nullptr;
        const int r = sceGxmCreateRenderTarget(&p, &rt);
        if (r >= 0 && rt) {
            if (s != scenes) Log("[gxm] sceGxmCreateRenderTarget(%dx%d, msaa=%d): OOM retry succeeded with scenes=%d (requested %d)", w, h, static_cast<int>(ms), s, scenes);
            if (actualScenes) *actualScenes = s;
            return rt;
        }
        Log("[gxm] sceGxmCreateRenderTarget(%dx%d, msaa=%d, scenes=%d) failed: 0x%08x", w, h, static_cast<int>(ms), s, static_cast<unsigned>(r));
    }
    return nullptr;
}
void RtDestroySet(RtSet& s) {
    for (size_t i = 0; i < s.rt.size(); ++i) {
        SceGxmRenderTarget* rt = s.rt[i];
        if (!rt) continue;
        bool dup = false;
        for (size_t j = 0; j < i; ++j) if (s.rt[j] == rt) { dup = true; break; }
        if (!dup) sceGxmDestroyRenderTarget(rt);
    }
    s.rt.clear();
    s.used = 0;
}
// the render target for the next scene of this size in this picture (instance 0 until its scene budget is used up)
SceGxmRenderTarget* RtAcquire(int w, int h, SceGxmMultisampleMode ms, int scenes, bool countScene = true) {
    if (w <= 0 || h <= 0) return nullptr;
    if (scenes < 1) scenes = 1;
    if (scenes > kMaxScenesPerRt) scenes = kMaxScenesPerRt;
    const uint64_t key = (static_cast<uint64_t>(static_cast<uint16_t>(w)) << 32) |
                         (static_cast<uint64_t>(static_cast<uint16_t>(h)) << 16) |
                         static_cast<uint64_t>(ms);
    RtSet& s = g_rtBySize[key];
    if (s.rt.empty()) s.scenes = static_cast<uint16_t>(scenes);
    const unsigned per = static_cast<unsigned>(s.scenes > 2 ? s.scenes - 1 : 1);
    unsigned inst = countScene ? (s.used / per) : 0u;
    if (inst >= 8u) inst = 7u;
    if (s.rt.size() <= inst) s.rt.resize(inst + 1u, nullptr);
    if (countScene) ++s.used;
    if (!g_rtWarming && (s.notedScene != g_warmSerial || inst >= s.noted)) {       // (for the list of what to make while the scene loads)
        s.noted = static_cast<uint8_t>(s.notedScene == g_warmSerial ? std::max<unsigned>(s.noted, inst + 1u) : inst + 1u);
        s.notedScene = g_warmSerial;
        WarmNoteRt(w, h, inst + 1u, w == G.rtW && h == G.rtH && ms != SCE_GXM_MULTISAMPLE_NONE);
    }
    if (!s.rt[inst]) {
        int actual = static_cast<int>(s.scenes);
        const double tr = NowMs();
        s.rt[inst] = RtCreate(w, h, ms, actual, &actual);
        const double took = NowMs() - tr;
        ++PC.rtMade; if (g_cpuSplit) PC.ph[CP_RT] += took;
        if (G.up) Log("[gxm] render target %dx%d (%dx, no. %u) made in %.1f ms", w, h, ms == SCE_GXM_MULTISAMPLE_4X ? 4 : ms == SCE_GXM_MULTISAMPLE_2X ? 2 : 1, inst + 1u, took);
        if (inst == 0 && s.rt[inst] && actual < static_cast<int>(s.scenes)) s.scenes = static_cast<uint16_t>(actual);
    }
    if (!s.rt[inst] && inst && !s.rt.empty()) s.rt[inst] = s.rt[0];
    return s.rt[inst];
}
void RtResetBudgets() { for (auto& kv : g_rtBySize) kv.second.used = 0; }
// (re)describes depth memory for the current G.msaa; the memory must be large enough for it
int InitDepth(SceGxmDepthStencilSurface& ds, void* ptr, int w, int h) {
    const int aw = (w + SCE_GXM_TILE_SIZEX - 1) & ~(SCE_GXM_TILE_SIZEX - 1);
#if ML_GXM_ON_VITA
    const bool tiled = (w & 31) == 0 && (h & 31) == 0;
    const SceGxmDepthStencilSurfaceType dsType = tiled ? SCE_GXM_DEPTH_STENCIL_SURFACE_TILED : SCE_GXM_DEPTH_STENCIL_SURFACE_LINEAR;
#else
    (void)h;
    const bool tiled = false;
    const SceGxmDepthStencilSurfaceType dsType = SCE_GXM_DEPTH_STENCIL_SURFACE_LINEAR;
#endif
    const int stride = G.msaa == SCE_GXM_MULTISAMPLE_4X ? aw * 2 : aw;
    const int r = sceGxmDepthStencilSurfaceInit(&ds, SCE_GXM_DEPTH_STENCIL_FORMAT_DF32M, dsType, stride, ptr, nullptr);
    if (r >= 0 && &ds == &E.ds) {
        E.depthStride = stride;
        E.depthTiled = tiled;
    }
    return r;
}
bool MakeDepth(Mem& mem, SceGxmDepthStencilSurface& ds, int w, int h) {
    const int aw = (w + SCE_GXM_TILE_SIZEX - 1) & ~(SCE_GXM_TILE_SIZEX - 1);
    const int ah = (h + SCE_GXM_TILE_SIZEY - 1) & ~(SCE_GXM_TILE_SIZEY - 1);
    uint32_t samples = static_cast<uint32_t>(aw) * ah;
    const SceGxmMultisampleMode room = (g_tier4x && &mem == &E.depthMem) ? SCE_GXM_MULTISAMPLE_4X : G.msaa;   // sized for the largest mode it will hold
    if (room == SCE_GXM_MULTISAMPLE_2X) samples *= 2;
    else if (room == SCE_GXM_MULTISAMPLE_4X) samples *= 4;
    const size_t bytes = static_cast<size_t>(samples) * 4;
    if (!MemAlloc(POOL_CDRAM, bytes, SCE_GXM_DEPTHSTENCIL_SURFACE_ALIGNMENT, mem) || mem.pool != POOL_CDRAM) {
        Log("[gxm] MakeDepth(%dx%d, msaa=%dx): CDRAM alloc %u KB failed", w, h, MsaaActive(), static_cast<unsigned>(bytes >> 10));
        MemFreeNow(mem);
        return false;
    }
    // mask-update bit set to 1 as vitaGL does for depth buffers that are stored (0x80 per byte)
    std::memset(mem.ptr, 0x80, bytes);
    const int r = InitDepth(ds, mem.ptr, w, h);
    if (r < 0) {
        Log("[gxm] MakeDepth(%dx%d, msaa=%dx): sceGxmDepthStencilSurfaceInit failed 0x%08x", w, h, MsaaActive(), static_cast<unsigned>(r));
        MemFreeNow(mem);
        return false;
    }
    return true;
}

// ---- sizes of the fixed surfaces, for the MSAA gate (KiB of CDRAM, with the pool's 1 MiB rounding of colour buffers)
uint32_t RoundMb(size_t bytes) { return static_cast<uint32_t>(((bytes + 0xFFFFF) & ~static_cast<size_t>(0xFFFFF)) >> 10); }
uint32_t FixedSurfacesKb(SceGxmMultisampleMode ms, int count) {
    const size_t aw = (G.dispW + 31) & ~31, ah = (G.dispH + 31) & ~31;
    const size_t rw = (G.rtW + 31) & ~31, rh = (G.rtH + 31) & ~31;
    const unsigned samples = ms == SCE_GXM_MULTISAMPLE_4X ? 4 : ms == SCE_GXM_MULTISAMPLE_2X ? 2 : 1;
    uint32_t kb = count * RoundMb(static_cast<size_t>(DispStridePx()) * G.dispH * 4);   // display buffers
    kb += static_cast<uint32_t>(aw * ah * 4 >> 10);                                  // display depth
    kb += RoundMb(static_cast<size_t>((G.rtW + 7) & ~7) * G.rtH * 4);               // EFB colour
    kb += static_cast<uint32_t>(rw * rh * samples * 4 >> 10);                        // EFB depth
    kb += RoundMb(static_cast<size_t>((G.rtW + 7) & ~7) * G.rtH * 4);               // the spare colour buffer a swap needs while the old one is a texture
    return kb;
}
bool EfbAlloc() {      // EFB colour + depth for the current G.msaa; frees what it took when it fails
    const int aw8 = (G.rtW + 7) & ~7;
    const size_t cbytes = (static_cast<size_t>(aw8) * G.rtH * 4 + 0xFFFFF) & ~static_cast<size_t>(0xFFFFF);
    if (!MemAlloc(POOL_CDRAM, cbytes, 4096, E.colorMem) || E.colorMem.pool != POOL_CDRAM) {
        Log("[gxm] EfbAlloc(%dx%d, msaa=%dx): color MemAlloc %u KB failed", G.rtW, G.rtH, MsaaActive(), static_cast<unsigned>(cbytes >> 10));
        MemFreeNow(E.colorMem);
        return false;
    }
    std::memset(E.colorMem.ptr, 0, static_cast<size_t>(aw8) * G.rtH * 4);
    const int cr = sceGxmColorSurfaceInit(&E.cs, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR,
                                          G.msaa == SCE_GXM_MULTISAMPLE_NONE ? SCE_GXM_COLOR_SURFACE_SCALE_NONE : SCE_GXM_COLOR_SURFACE_SCALE_MSAA_DOWNSCALE,
                                          SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, G.rtW, G.rtH, aw8, E.colorMem.ptr);
    if (cr < 0) {
        Log("[gxm] EfbAlloc(%dx%d, msaa=%dx): sceGxmColorSurfaceInit failed 0x%08x", G.rtW, G.rtH, MsaaActive(), static_cast<unsigned>(cr));
        MemFreeNow(E.colorMem);
        return false;
    }
    const int tr = sceGxmTextureInitLinear(&E.tex, E.colorMem.ptr, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, G.rtW, G.rtH, 0);
    if (tr < 0) {
        Log("[gxm] EfbAlloc(%dx%d, msaa=%dx): sceGxmTextureInitLinear failed 0x%08x", G.rtW, G.rtH, MsaaActive(), static_cast<unsigned>(tr));
        MemFreeNow(E.colorMem);
        return false;
    }
    E.stride = aw8;
    if (!MakeDepth(E.depthMem, E.ds, G.rtW, G.rtH)) { MemFreeNow(E.colorMem); return false; }
    SceGxmRenderTarget* probe = RtAcquire(G.rtW, G.rtH, G.msaa, kMaxScenesPerRt);     // creates it now: a render target that cannot be made must fail here, not mid-game
    RtResetBudgets();
    if (!probe) {
        Log("[gxm] EfbAlloc(%dx%d, msaa=%dx): RtAcquire(scenes=%d) failed", G.rtW, G.rtH, MsaaActive(), kMaxScenesPerRt);
        MemFreeNow(E.colorMem); MemFreeNow(E.depthMem);
        return false;
    }
    return true;
}
void CoreCleanupResources() {
    for (auto& kv : g_rtBySize) RtDestroySet(kv.second);
    g_rtBySize.clear();
    if (D.rt) { sceGxmDestroyRenderTarget(D.rt); D.rt = nullptr; }
    if (G.patcher) { sceGxmShaderPatcherDestroy(G.patcher); G.patcher = nullptr; }
    if (G.ctx) { sceGxmDestroyContext(G.ctx); G.ctx = nullptr; }
    std::free(g_ctxHostMem); g_ctxHostMem = nullptr;
    for (int i = 0; i < 3; ++i) if (D.sync[i]) { sceGxmSyncObjectDestroy(D.sync[i]); D.sync[i] = nullptr; }
    for (int i = 0; i < 2; ++i) if (D.requeueSync[i]) { sceGxmSyncObjectDestroy(D.requeueSync[i]); D.requeueSync[i] = nullptr; }
    if (E.sync) { sceGxmSyncObjectDestroy(E.sync); E.sync = nullptr; }
    D.frontSync = nullptr; D.lastQueued = nullptr; D.front = 0; D.back = 0; D.requeueIdx = 0;
    E.everBegun = false;
    for (unsigned i = 0; i < kFramesInFlight; ++i) { F[i].notifMem = nullptr; F[i].pending = false; F[i].used = 0; }
    g_notifBase = nullptr;
    g_sceneOpen = false; g_efbScene = false; g_efbSyncWanted = false; g_efbSyncArmed = false; g_validRegionSet = false;
    if (g_passDepthMem) MemFreeNow(g_passDepthMem);
    if (g_gxmInit) { sceGxmTerminate(); g_gxmInit = false; }
    MemShutdown();
    G.up = false;
}
} // namespace

void Log(const char* fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (G.cfg.log) G.cfg.log(line);
    else std::fprintf(stderr, "%s\n", line);
}
double NowMs() { return static_cast<double>(sceKernelGetSystemTimeWide()) / 1000.0; }
PerfCounters PC;
bool g_cpuSplit = false;
DrawProf g_drawProf;
uint32_t g_totalSwaps = 0, g_totalCopies = 0;
int MsaaMax() { return g_policy.maxLevel; }   // the most the scenes of this run can get; 1: multisampling is off for good
int MsaaActive() { return G.msaa == SCE_GXM_MULTISAMPLE_4X ? 4 : G.msaa == SCE_GXM_MULTISAMPLE_2X ? 2 : 1; }

bool CoreInit(const MlGxmConfig& cfg) {
    G.cfg = cfg;
    G.dispW = cfg.display_width ? cfg.display_width : 960;
    G.dispH = cfg.display_height ? cfg.display_height : 544;
    G.rtW = cfg.render_width ? cfg.render_width : G.dispW;
    G.rtH = cfg.render_height ? cfg.render_height : G.dispH;
    G.msaa = cfg.msaa >= 4 ? SCE_GXM_MULTISAMPLE_4X : cfg.msaa == 2 ? SCE_GXM_MULTISAMPLE_2X : SCE_GXM_MULTISAMPLE_NONE;
    G.dispRect[0] = 0; G.dispRect[1] = 0; G.dispRect[2] = G.dispW; G.dispRect[3] = G.dispH;
    D.count = cfg.display_buffers == 2 ? 2 : 3;
    if (const char* e = ML_TEST_ENV("GXM_NODEPTH")) g_nullDepth = std::atoi(e) != 0;
    g_validRegionOn = true;
    if (const char* e = ML_TEST_ENV("GXM_VALID_REGION")) g_validRegionOn = std::atoi(e) != 0;
    g_validRegionSet = false;
    g_r8Disabled.store(false, std::memory_order_release);
    if (const char* e = ML_TEST_ENV("GXM_EFBHOLD")) g_efbHold = std::atoi(e) != 0;
    if (const char* e = ML_TEST_ENV("GXM_FENCEALL")) g_fenceAll = std::atoi(e) != 0;
    E.fromDisplay = false;

    PerfInit(cfg);

    SceGxmInitializeParams ip;
    std::memset(&ip, 0, sizeof ip);
    ip.flags = 0;
    ip.displayQueueMaxPendingCount = static_cast<uint32_t>(D.count - 1);
    ip.displayQueueCallback = DisplayCb;
    ip.displayQueueCallbackDataSize = sizeof(DispCb);
    ip.parameterBufferSize = (cfg.param_buffer_mb ? cfg.param_buffer_mb : 16u) << 20;
    if (sceGxmInitialize(&ip) < 0) return false;
    g_gxmInit = true;

    if (!MemInit(cfg.cdram_mb, cfg.lpddr_mb)) { CoreCleanupResources(); return false; }

    // ---- VRAM headroom gate: MSAA costs a second sample plane of depth (+2.1 MB at 2x) and, more to the point, the pool the textures live in must stay big enough
    // (a pool the system granted smaller than asked, a bubble with less memory). Below the headroom MSAA is dropped before anything is allocated.
    g_tier4x = false; g_pinMsaa = 0; g_abMsaa = false;
    if (G.msaa != SCE_GXM_MULTISAMPLE_NONE) {
        uint32_t usedKb, lpKb, freeKb;
        MemStats(usedKb, lpKb, freeKb);
        const uint32_t headroomKb = (cfg.min_texture_headroom_mb ? cfg.min_texture_headroom_mb : 40u) << 10;
        uint32_t fixedKb = FixedSurfacesKb(G.msaa, D.count) + 10u * 1024u;       // + ~8 copy targets of 640x480 (1.2 MB each)
        if (G.msaa == SCE_GXM_MULTISAMPLE_4X && freeKb < fixedKb + headroomKb) {   // no room for 4x: 2x, if that fits
            Log("[gxm] MSAA gate: CDRAM free %u KB < fixed surfaces %u KB + texture headroom %u KB: 4x -> 2x", freeKb, fixedKb, headroomKb);
            G.msaa = SCE_GXM_MULTISAMPLE_2X;
            fixedKb = FixedSurfacesKb(G.msaa, D.count) + 10u * 1024u;
        }
        if (freeKb < fixedKb + headroomKb) {
            Log("[gxm] MSAA gate: CDRAM free %u KB < fixed surfaces %u KB + texture headroom %u KB: MSAA off", freeKb, fixedKb, headroomKb);
            G.msaa = SCE_GXM_MULTISAMPLE_NONE;
        } else Log("[gxm] MSAA gate: CDRAM free %u KB, fixed surfaces %u KB, headroom %u KB left for textures: MSAA %dx", freeKb, fixedKb, freeKb - fixedKb, MsaaActive());
        // Auto 60's 4x (MlGxmConfig::tier_4x, gxm_msaa_policy.h): 4 MB more depth, and room for a scene's programs twice. GXM_4X=0|1 (test builds): without / with it.
        if (const char* e = ML_TEST_ENV("GXM_MSAA_PIN")) g_pinMsaa = std::atoi(e);
        if (const char* e = ML_TEST_ENV("GXM_MSAA_AB")) g_abMsaa = std::atoi(e) != 0;
        const char* x4 = ML_TEST_ENV("GXM_4X");
        const bool want4x = G.msaa == SCE_GXM_MULTISAMPLE_2X && (x4 ? std::atoi(x4) != 0 : cfg.tier_4x != 0 || g_pinMsaa == 4 || g_abMsaa);
        g_tier4x = want4x && freeKb >= FixedSurfacesKb(SCE_GXM_MULTISAMPLE_4X, D.count) + 10u * 1024u + headroomKb;
        if (want4x && !g_tier4x) Log("[gxm-msaa] no 4x tier: CDRAM free %u KB is too little for the 4x depth plus the texture headroom", freeKb);
        const bool can4x = g_tier4x || G.msaa == SCE_GXM_MULTISAMPLE_4X;
        if (g_pinMsaa != 1 && g_pinMsaa != 2 && !(g_pinMsaa == 4 && can4x)) g_pinMsaa = 0;
        if (!can4x) g_abMsaa = false;
    }

    // ---- context: rings. The vertex / fragment rings hold the default uniform buffers of every draw of the frames in flight; they go to CDRAM (the GPU reads them
    // there without the LPDDR round trip) and are sized from what a picture really reserved on an earlier run (gxm_sizing.txt), falling back to LPDDR if the system refuses.
    const uint32_t vdmSize = SCE_GXM_DEFAULT_VDM_RING_BUFFER_SIZE;
    uint32_t vtxKb = cfg.vertex_ring_kb ? cfg.vertex_ring_kb : (PerfSizingKb(true) ? PerfSizingKb(true) : 4096u);
    uint32_t frgKb = cfg.fragment_ring_kb ? cfg.fragment_ring_kb : (PerfSizingKb(false) ? PerfSizingKb(false) : 2048u);
    const uint32_t usseSize = SCE_GXM_DEFAULT_FRAGMENT_USSE_RING_BUFFER_SIZE;
    Mem vdm, vtx, frg;
    uint32_t usseOff = 0;
    void* usse = UsseAlloc(true, usseSize, usseOff);
    if (!usse || !MemAlloc(POOL_LPDDR, vdmSize, 4096, vdm)) { CoreCleanupResources(); return false; }
    bool ctxOk = false;
    for (int attempt = cfg.uniform_ring_cdram == 2 ? 1 : 0; attempt < 2 && !ctxOk; ++attempt) {
        const bool cd = attempt == 0;
        MemFreeNow(vtx); MemFreeNow(frg);
        if (!MemAlloc(cd ? POOL_CDRAM : POOL_LPDDR, static_cast<size_t>(vtxKb) << 10, 4096, vtx) || !MemAlloc(cd ? POOL_CDRAM : POOL_LPDDR, static_cast<size_t>(frgKb) << 10, 4096, frg)) continue;
        SceGxmContextParams cp;
        std::memset(&cp, 0, sizeof cp);
        cp.hostMem = std::malloc(SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE);
        if (!cp.hostMem) continue;
        cp.hostMemSize = SCE_GXM_MINIMUM_CONTEXT_HOST_MEM_SIZE;
        cp.vdmRingBufferMem = vdm.ptr;
        cp.vdmRingBufferMemSize = vdmSize;
        cp.vertexRingBufferMem = vtx.ptr;
        cp.vertexRingBufferMemSize = static_cast<uint32_t>(vtxKb) << 10;
        cp.fragmentRingBufferMem = frg.ptr;
        cp.fragmentRingBufferMemSize = static_cast<uint32_t>(frgKb) << 10;
        cp.fragmentUsseRingBufferMem = usse;
        cp.fragmentUsseRingBufferMemSize = usseSize;
        cp.fragmentUsseRingBufferOffset = usseOff;
        if (sceGxmCreateContext(&cp, &G.ctx) >= 0) {
            ctxOk = true;
            g_ctxHostMem = cp.hostMem;
            Log("[gxm] uniform rings: vertex %u KB, fragment %u KB in %s", vtxKb, frgKb, vtx.pool == POOL_CDRAM ? "CDRAM" : "LPDDR");
        } else { Log("[gxm] sceGxmCreateContext failed with the rings in %s", cd ? "CDRAM" : "LPDDR"); std::free(cp.hostMem); }
    }
    if (!ctxOk) { CoreCleanupResources(); return false; }
    sceGxmSetWClampEnable(G.ctx, SCE_GXM_WCLAMP_MODE_DISABLED);

    // shader patcher
    {
        // with 4x, every fragment program of the scene picture is patched twice (4x and 2x; they are never released): twice the room for them
        const bool twice = g_tier4x || G.msaa == SCE_GXM_MULTISAMPLE_4X;
        const uint32_t bufSize = twice ? 2u << 20 : 1u << 20, vSize = 2u << 20, fSize = twice ? 4u << 20 : 2u << 20;
        g_patchBufSize = bufSize; g_patchFragSize = fSize;
        Mem buf;
        uint32_t vOff = 0, fOff = 0;
        void* vMem = UsseAlloc(false, vSize, vOff);
        void* fMem = UsseAlloc(true, fSize, fOff);
        if (!MemAlloc(POOL_LPDDR, bufSize, 4, buf) || !vMem || !fMem) { CoreCleanupResources(); return false; }
        SceGxmShaderPatcherParams sp;
        std::memset(&sp, 0, sizeof sp);
        sp.hostAllocCallback = HostAlloc;
        sp.hostFreeCallback = HostFree;
        sp.bufferMem = buf.ptr;
        sp.bufferMemSize = bufSize;
        sp.vertexUsseMem = vMem;
        sp.vertexUsseMemSize = vSize;
        sp.vertexUsseOffset = vOff;
        sp.fragmentUsseMem = fMem;
        sp.fragmentUsseMemSize = fSize;
        sp.fragmentUsseOffset = fOff;
        if (sceGxmShaderPatcherCreate(&sp, &G.patcher) < 0) { CoreCleanupResources(); return false; }
    }

    // display buffers (3 x 960x544 A8B8G8R8, 2.0 MB -> 3 MB each, cleared to black) + their depth (needed for a scene) + sync objects
    const int dStride = DispStridePx();
    for (int i = 0; i < D.count; ++i) {
        if (!MemAlloc(POOL_CDRAM, (static_cast<size_t>(dStride) * G.dispH * 4 + 0xFFFFF) & ~static_cast<size_t>(0xFFFFF), 4096, D.mem[i])) { CoreCleanupResources(); return false; }
        std::memset(D.mem[i].ptr, 0, static_cast<size_t>(dStride) * G.dispH * 4);
        if (sceGxmColorSurfaceInit(&D.cs[i], SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                   SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, G.dispW, G.dispH, dStride, D.mem[i].ptr) < 0) { CoreCleanupResources(); return false; }
        if (sceGxmSyncObjectCreate(&D.sync[i]) < 0) { CoreCleanupResources(); return false; }
    }
    for (int i = 0; i < 2; ++i) if (sceGxmSyncObjectCreate(&D.requeueSync[i]) < 0) { CoreCleanupResources(); return false; }
    D.frontSync = D.sync[0];
    if (sceGxmSyncObjectCreate(&E.sync) < 0) { CoreCleanupResources(); return false; }
    {
        // the display scene is not multisampled: its own depth surface (also the fallback depth of offscreen scenes) and render target
        const SceGxmMultisampleMode keep = G.msaa;
        G.msaa = SCE_GXM_MULTISAMPLE_NONE;
        const bool ok = MakeDepth(D.depthMem, D.ds, G.dispW, G.dispH);
        G.msaa = keep;
        if (!ok) { CoreCleanupResources(); return false; }
        D.rt = RtCreate(G.dispW, G.dispH, SCE_GXM_MULTISAMPLE_NONE, 4);
        if (!D.rt) { CoreCleanupResources(); return false; }
    }
    // EFB colour (A8B8G8R8, stored resolved), its depth and render target; if the MSAA surfaces do not fit after all, one clean retry without MSAA
    bool efbOk = EfbAlloc();
    if (!efbOk && g_tier4x) { g_tier4x = false; efbOk = EfbAlloc(); }   // the 4x-sized depth did not fit: the usual one
    if (!efbOk && G.msaa == SCE_GXM_MULTISAMPLE_4X) {
        Log("[gxm] EFB with MSAA 4x did not fit in CDRAM: 2x");
        G.msaa = SCE_GXM_MULTISAMPLE_2X;
        efbOk = EfbAlloc();
    }
    if (!efbOk) {
        if (G.msaa == SCE_GXM_MULTISAMPLE_NONE) { CoreCleanupResources(); return false; }
        Log("[gxm] EFB with MSAA %dx did not fit in CDRAM: MSAA off", MsaaActive());
        G.msaa = SCE_GXM_MULTISAMPLE_NONE;
        if (!EfbAlloc()) { CoreCleanupResources(); return false; }
    }
    if (g_tier4x) g_tier4x = RtAcquire(G.rtW, G.rtH, SCE_GXM_MULTISAMPLE_4X, kMaxScenesPerRt) != nullptr;   // the other levels' render targets are made now, not in the middle of the game
    if (G.msaa == SCE_GXM_MULTISAMPLE_4X) RtAcquire(G.rtW, G.rtH, SCE_GXM_MULTISAMPLE_2X, kMaxScenesPerRt);
    if (G.msaa != SCE_GXM_MULTISAMPLE_NONE) RtAcquire(G.rtW, G.rtH, SCE_GXM_MULTISAMPLE_NONE, kMaxScenesPerRt);
    RtResetBudgets();
    g_policy = MsaaPolicy{};
    g_policy.maxLevel = g_tier4x || G.msaa == SCE_GXM_MULTISAMPLE_4X ? 4 : G.msaa == SCE_GXM_MULTISAMPLE_2X ? 2 : 1;   // (the depth memory is sized for this)
    // frame ring + notifications: retail sceGxmGetNotificationRegion() is 512 words (2 KiB) and word 0 is reserved by SceGxm.
    // Layout (words 1..451, strictly within 512): [1..3] frame fences, [4..67] 64 readback words, [68..323] 256 perf words, [324..451] 128 words of scenes nobody else watches.
#if ML_GXM_ON_VITA
    g_notifBase = reinterpret_cast<volatile uint32_t*>(sceGxmGetNotificationRegion());
    if (!g_notifBase) { CoreCleanupResources(); return false; }
    for (unsigned k = 1u; k < kOwnWordBase + kOwnWords; ++k) g_notifBase[k] = 0u;
#else
    if (!MemAlloc(POOL_LPDDR, 4096, 4096, g_notifBlock)) { CoreCleanupResources(); return false; }
    std::memset(g_notifBlock.ptr, 0, 4096);
    g_notifBase = reinterpret_cast<volatile uint32_t*>(g_notifBlock.ptr);
#endif
    const uint32_t dynMb = cfg.dyn_vertex_mb ? cfg.dyn_vertex_mb : 6u;
    for (unsigned i = 0; i < kFramesInFlight; ++i) {
        // GXM_RING_CDRAM=1: the pictures' vertices in video memory (the copy into it measured 12 % faster; 18 MB of the texture pool)
        static const bool vram = [] { const char* e = ML_TEST_ENV("GXM_RING_CDRAM"); return e && std::atoi(e) != 0; }();
        if (i == 0 && vram) Log("[gxm] vertex rings in video memory");
        if (!MemAlloc(vram ? POOL_CDRAM : POOL_LPDDR, static_cast<size_t>(dynMb) << 20, 4096, F[i].ring)) { CoreCleanupResources(); return false; }
        F[i].notifMem = g_notifBase + 1u + i;
    }
    ArenaInit();
    CopyBench();
    G.up = true;
    g_autoqOn = false;                        // (ml_gxm_set_autoq turns the rules on)
    if (g_tier4x) Log("[gxm] 4x MSAA tier on%s", g_pinMsaa || g_abMsaa ? " (PINNED for a measurement)" : "");
    __atomic_store_n(&g_wantMsaa, static_cast<int>(G.msaa), __ATOMIC_RELEASE);
    PerfAutoQEnable(g_autoqOn);
    PerfWatchStart();
    Log("[gxm] up: %dx%d render, %dx%d display, MSAA %dx, %u display buffers", G.rtW, G.rtH, G.dispW, G.dispH, MsaaActive(), D.count);
    return true;
}

namespace {
// Auto 60's results, a small text file beside the others. Written at a scene change (the game is loading), only when something is new.
std::string g_msaaPath;
void MsaaLoad() {
    g_msaaPath.clear();
    if (!G.cfg.shader_cache_path) return;
    g_msaaPath = G.cfg.shader_cache_path;
    const size_t slash = g_msaaPath.find_last_of("/:");
    g_msaaPath = (slash == std::string::npos ? std::string() : g_msaaPath.substr(0, slash + 1)) + "gxm_msaa.txt";
    FILE* f = std::fopen(g_msaaPath.c_str(), "rb");
    if (!f) return;
    std::string t(8192, '\0');
    t.resize(std::fread(&t[0], 1, t.size(), f));
    std::fclose(f);
    Log("[gxm-msaa] results of earlier runs %s", g_policy.read(t.c_str()) ? "read" : "dropped (another version)");
}
void MsaaSave() {
    if (!g_policy.dirty || g_policy.quality || g_msaaPath.empty()) return;
    g_policy.dirty = false;
    std::string t(8192, '\0');
    PerfHold(true);
    t.resize(g_policy.text(&t[0], t.size()));
    PerfHold(false);
    FILE* f = std::fopen(g_msaaPath.c_str(), "wb");
    if (!f) { g_msaaPath.clear(); return; }                  // (no card: not asked again)
    std::fwrite(t.data(), 1, t.size(), f);
    std::fclose(f);
}
}
void CoreShutdown() {
    if (!G.up) return;
    WaitIdle();
    PerfSizingSave();
    PerfShutdown();
    if (g_autoqOn) { g_policy.leave(); MsaaSave(); }
    g_autoqOn = false;
    __atomic_store_n(&g_wantMsaa, static_cast<int>(SCE_GXM_MULTISAMPLE_NONE), __ATOMIC_RELEASE);
    for (auto& kv : g_rtBySize) RtDestroySet(kv.second);
    g_rtBySize.clear();
    if (D.rt) { sceGxmDestroyRenderTarget(D.rt); D.rt = nullptr; }
    if (G.patcher) { sceGxmShaderPatcherDestroy(G.patcher); G.patcher = nullptr; }
    if (G.ctx) { sceGxmDestroyContext(G.ctx); G.ctx = nullptr; }
    std::free(g_ctxHostMem); g_ctxHostMem = nullptr;
    for (int i = 0; i < D.count; ++i) if (D.sync[i]) { sceGxmSyncObjectDestroy(D.sync[i]); D.sync[i] = nullptr; }
    for (int i = 0; i < 2; ++i) if (D.requeueSync[i]) { sceGxmSyncObjectDestroy(D.requeueSync[i]); D.requeueSync[i] = nullptr; }
    if (E.sync) { sceGxmSyncObjectDestroy(E.sync); E.sync = nullptr; }
    D.frontSync = nullptr; D.lastQueued = nullptr;
    if (g_passDepthMem) MemFreeNow(g_passDepthMem);
    if (g_gxmInit) { sceGxmTerminate(); g_gxmInit = false; }
    MemShutdown();
    G.up = false;
}

// perf words sit at words [68..323] inside the 512-word notification region (leaving word 0 untouched for SceGxm)
volatile uint32_t* PerfWordBase() { return g_notifBase + 68u; }
unsigned PerfWordCount() { return 256; }
volatile uint32_t* PerfVtxWordBase() { return g_notifBase + kOwnWordBase + kOwnWords; }      // 56 of the 60 words left of 512: the vertex half of a scene (gxm_perf.cpp)

namespace {
inline int SamplesOf(SceGxmMultisampleMode m) { return m == SCE_GXM_MULTISAMPLE_4X ? 4 : m == SCE_GXM_MULTISAMPLE_2X ? 2 : 1; }
inline SceGxmMultisampleMode ModeOf(int samples) { return samples >= 4 ? SCE_GXM_MULTISAMPLE_4X : samples == 2 ? SCE_GXM_MULTISAMPLE_2X : SCE_GXM_MULTISAMPLE_NONE; }
float g_stepMs = 0.f;             // what the policy saw when it asked for the last step (log only)
}
// One measured picture (PerfPoll, under its lock, any thread): the policy says which level the scene should have; CoreBeginFrame makes the step.
void CoreAutoQStep(float gpuMs, int samples, unsigned splits) {
    if (!g_autoqOn) return;
    const float fast = g_policy.fast;
    const int before = g_policy.level, want = g_policy.picture(gpuMs, samples, static_cast<float>(splits));
    if (want == before) return;
    g_stepMs = fast;
    __atomic_store_n(&g_wantMsaa, static_cast<int>(ModeOf(want)), __ATOMIC_RELEASE);
}

void CoreSceneChanged(uint32_t id) { __atomic_store_n(&g_sceneId, id, __ATOMIC_RELEASE); }      // (game thread)

namespace {
// The shader patcher must have room for a scene's programs at another level: a refused program drops its draws.
bool PatcherRoom(bool down) {
#if ML_GXM_ON_VITA
    return sceGxmShaderPatcherGetFragmentUsseMemAllocated(G.patcher) < g_patchFragSize / 16u * (down ? 15u : 12u) &&
           sceGxmShaderPatcherGetBufferMemAllocated(G.patcher) < g_patchBufSize / 16u * (down ? 15u : 12u);
#else
    (void)down;
    return true;
#endif
}
// As many render targets of the new mode as the old one has needed, made now (at the scene change), not in the middle of a later picture.
void RtMatch(int w, int h, SceGxmMultisampleMode from, SceGxmMultisampleMode to) {
    const auto key = [&](SceGxmMultisampleMode ms) {
        return (static_cast<uint64_t>(static_cast<uint16_t>(w)) << 32) | (static_cast<uint64_t>(static_cast<uint16_t>(h)) << 16) | static_cast<uint64_t>(ms);
    };
    const size_t n = g_rtBySize[key(from)].rt.size();
    for (unsigned i = 0; i < 8u * kMaxScenesPerRt && g_rtBySize[key(to)].rt.size() < n; ++i) RtAcquire(w, h, to, kMaxScenesPerRt);
    RtResetBudgets();
}
// Another multisample mode for the EFB without touching its memory: the colour buffer holds the resolved picture whatever the mode (nothing flashes),
// the depth memory was sized at start for the largest mode, the render targets stay (no allocation, no sceGxmDestroyRenderTarget stall).
// Nothing waits for the GPU: pictures in flight took their copies of the surface descriptions at sceGxmBeginScene, scenes run in order, and no scene of the
// new level loads what the old one left in the depth memory. GXM_MSAA_IDLE=1: the older full stop (up to three refreshes) at every step.
int PinnedMsaa() { return g_abMsaa ? (PerfLines() & 1u ? 4 : 2) : g_pinMsaa; }      // (test builds)
bool SetMsaa(SceGxmMultisampleMode want) {
    static const bool idle = [] { const char* e = ML_TEST_ENV("GXM_MSAA_IDLE"); return e && std::atoi(e) != 0; }();
    if (idle) WaitIdle();
    const SceGxmMultisampleMode prev = G.msaa;
    auto describe = [](SceGxmMultisampleMode ms) {
        G.msaa = ms;
        const bool ok = RtAcquire(G.rtW, G.rtH, ms, kMaxScenesPerRt) && InitDepth(E.ds, E.depthMem.ptr, G.rtW, G.rtH) >= 0 &&
                        sceGxmColorSurfaceInit(&E.cs, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR,
                                               ms == SCE_GXM_MULTISAMPLE_NONE ? SCE_GXM_COLOR_SURFACE_SCALE_NONE : SCE_GXM_COLOR_SURFACE_SCALE_MSAA_DOWNSCALE,
                                               SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, G.rtW, G.rtH, E.stride, E.colorMem.ptr) >= 0;
        RtResetBudgets();
        return ok;
    };
    const bool ok = describe(want);
    if (ok) RtMatch(G.rtW, G.rtH, prev, want);
    if (!ok && !describe(prev)) Log("[gxm-autoq] EFB restore at %dx failed", MsaaActive());
    EfbDepthLost();
    return ok;
}
} // namespace

static void SceneMsaaStep() {
    const int pin = PinnedMsaa();
    if (g_sceneOpen || !(g_autoqOn || pin || G.msaa == SCE_GXM_MULTISAMPLE_4X)) return;      // (4x with the rules just switched off still goes back)
    bool atOnce = !g_autoqOn;
    if (g_autoqOn) {
        const uint32_t scene = __atomic_load_n(&g_sceneId, __ATOMIC_ACQUIRE);
        if (scene && scene != g_policy.cur) {                 // the level a scene starts with: gxm_msaa_policy.h
            PerfHold(true);                                   // (completions reach the policy from other threads)
            const float peak = g_policy.peak, pred = g_policy.peakPred;
            const int measured = g_policy.measured, left = g_policy.level;
            const uint32_t was = g_policy.cur;
            const int start = g_policy.enter(scene);
            __atomic_store_n(&g_wantMsaa, static_cast<int>(ModeOf(start)), __ATOMIC_RELEASE);
            PerfHold(false);
            atOnce = true;                                    // (a load: the new scene brings its own programs anyway)
            Log("[gxm-msaa] scene %08x starts at %dx (the scene left, %08x: %dx, %d pictures measured, worst stretch %.1f ms, at 4x %.1f ms)", static_cast<unsigned>(scene), start,
                static_cast<unsigned>(was), left, measured, peak, pred);
            MsaaSave();
        }
    }
    if (pin) __atomic_store_n(&g_wantMsaa, static_cast<int>(ModeOf(pin)), __ATOMIC_RELEASE);
    const SceGxmMultisampleMode want = static_cast<SceGxmMultisampleMode>(__atomic_load_n(&g_wantMsaa, __ATOMIC_ACQUIRE));
    if (want == G.msaa) return;
    // (nothing to prepare: a program of a 4x picture is patched for 2x at the same moment, MsaaTwin)
    const int fromX = MsaaActive(), toX = SamplesOf(want);
    const bool room = PatcherRoom(toX < fromX);
    const double t0 = NowMs();
    if (!room || !SetMsaa(want)) {
        PerfHold(true);
        if (room && want == SCE_GXM_MULTISAMPLE_4X) { g_tier4x = false; g_policy.maxLevel = 2; }       // (the surfaces refused: not asked again in this run)
        g_policy.refused(MsaaActive());
        PerfHold(false);
        Log("[gxm-autoq] MSAA %dx -> %dx refused (%s): staying at %dx", fromX, toX, room ? "surface" : "no room for the programs", MsaaActive());
        __atomic_store_n(&g_wantMsaa, static_cast<int>(G.msaa), __ATOMIC_RELEASE);
    } else if (atOnce) Log("[gxm-autoq] MSAA %dx -> %dx (scene start), %.1f ms", fromX, toX, NowMs() - t0);
    else Log("[gxm-autoq] MSAA %dx -> %dx in scene %08x (GPU %.1f ms at %dx: over the 60 pictures a second budget; step %.1f ms)", fromX, toX, static_cast<unsigned>(g_policy.cur), g_stepMs, fromX, NowMs() - t0);
}
void CoreIdleScene() {
    if (g_autoqOn && __atomic_load_n(&g_sceneId, __ATOMIC_ACQUIRE) != g_policy.cur) SceneMsaaStep();
}
bool CorePatcherRoom() { return PatcherRoom(false); }
bool CoreRtWarm(int w, int h, unsigned count, bool efb) {
    const SceGxmMultisampleMode ms = efb ? G.msaa : SCE_GXM_MULTISAMPLE_NONE;
    const uint32_t was = PC.rtMade;
    const RtSet& s = g_rtBySize[(static_cast<uint64_t>(static_cast<uint16_t>(w)) << 32) | (static_cast<uint64_t>(static_cast<uint16_t>(h)) << 16) | static_cast<uint64_t>(ms)];
    g_rtWarming = true;
    for (unsigned i = 0; i < 8u * kMaxScenesPerRt && PC.rtMade == was; ++i) {
        if (s.rt.size() >= count) break;
        RtAcquire(w, h, ms, efb ? kMaxScenesPerRt : 8);
    }
    g_rtWarming = false;
    RtResetBudgets();
    return PC.rtMade != was && s.rt.back() != nullptr;      // (rtMade counts a refused one too: "made" for that one would have the caller ask for ever)
}
// Bounded 50 us backoff fence wait + 2-second watchdog guard -> sceGxmFinish recovery.
// Optional hardware IRQ blocking via sceGxmNotificationWait (GXM_NOTIFY_WAIT=1, opt-in for lab/benchmarking):
// Vita's sceGxmNotificationWait has NO timeout and would hang forever on a GPU hang or lost suspend notification,
// so production builds default to bounded polling + watchdog (and never enter NotificationWait while suspended).
bool WaitNotificationIrq(const volatile uint32_t* word, uint32_t expected, const char* what) {
    if (!word || *word == expected) return true;
#if ML_GXM_ON_VITA
    static int s_useNotifyWait = -1;
    if (s_useNotifyWait < 0) {
        const char* e = ML_TEST_ENV("GXM_NOTIFY_WAIT");
        s_useNotifyWait = (e && std::atoi(e) != 0) ? 1 : 0;
    }
    if (s_useNotifyWait && g_notifBase && !CoreIsPowerSuspended()) {
        SceGxmNotification n;
        n.address = const_cast<volatile unsigned int*>(reinterpret_cast<const volatile unsigned int*>(word));
        n.value = expected;
        const int r = sceGxmNotificationWait(&n);
        if (r < 0) {
            Log("[gxm] sceGxmNotificationWait(%s) = 0x%08x; falling back to 50us poll", what ? what : "fence", static_cast<unsigned>(r));
            s_useNotifyWait = 0;
        }
    }
#else
    (void)what;
#endif
    int spins = 0;
    while (*word != expected) {
        sceKernelDelayThread(50);
        PerfPoll();
        if (++spins > 40000) {
            Log("[gxm] %s fence timed out; sceGxmFinish", what ? what : "frame");
            sceGxmFinish(G.ctx);
            return false;
        }
    }
    return true;
}

bool CoreIsPowerSuspended() { return g_powerSuspended.load(std::memory_order_acquire); }

void CoreBeginFrame() {
    // Handle PS Home / LiveArea suspend-resume cleanly on the render thread: drain GPU & display queue once
    // per suspend or resume edge, clear stale in-flight fences/syncs, and re-invalidate GXM pipeline state.
    // Note: g_powerSuspended stays true until ml_gxm_on_power_resume() clears it.
    const uint32_t susGen = g_powerSuspendGen.load(std::memory_order_acquire);
    const uint32_t resGen = g_powerResumeGen.load(std::memory_order_acquire);
    if (susGen != g_seenPowerSuspendGen || resGen != g_seenPowerResumeGen) {
        const bool resumed = (resGen != g_seenPowerResumeGen);
        g_seenPowerSuspendGen = susGen;
        g_seenPowerResumeGen = resGen;
        WaitIdle();
        for (unsigned i = 0; i < kFramesInFlight; ++i) F[i].pending = false;
        E.fromDisplay = false;
        EfbDepthLost();
        InvalidateState();
        Log("[gxm] power/LiveArea %s drain complete (sus=%u res=%u)",
            resumed ? "resume" : "suspend", static_cast<unsigned>(susGen), static_cast<unsigned>(resGen));
    }
    SceneMsaaStep();
    ++G.frame;
    g_slot = static_cast<unsigned>(G.frame % kFramesInFlight);
    Frame& f = F[g_slot];
    PerfPoll();
    if (f.pending) {                         // the frame that used this slot kFramesInFlight pictures ago must be done with the ring
        const double t0 = NowMs();
        WaitNotificationIrq(f.lastWord, f.lastVal, "frame");
        g_gpuWaitMs = static_cast<float>(NowMs() - t0);
        { const uint32_t us = static_cast<uint32_t>(g_gpuWaitMs * 1000.f); ++g_waitFence; g_waitFenceUs += us; if (us > g_waitFenceMaxUs) g_waitFenceMaxUs = us; }
        f.pending = false;
        g_lastCompleted = f.value;
        PerfPoll();
    } else g_gpuWaitMs = 0.f;
    f.used = 0;
    MemCollect(G.frame > kFramesInFlight ? G.frame - 1 : 0);
    RtResetBudgets();
}

uint8_t* RingAlloc(size_t bytes, size_t align, uint32_t& gpuOffset) {
    Frame& f = F[g_slot];
    uint32_t at = (f.used + static_cast<uint32_t>(align) - 1) & ~(static_cast<uint32_t>(align) - 1);
    if (at + bytes > f.ring.size) return nullptr;
    f.used = at + static_cast<uint32_t>(bytes);
    gpuOffset = at;
    return static_cast<uint8_t*>(f.ring.ptr) + at;
}
void* RingBase() { return F[g_slot].ring.ptr; }
unsigned FrameSlot() { return g_slot; }

bool SceneOpen() { return g_sceneOpen; }
bool SceneIsEfb() { return g_sceneOpen && g_efbScene; }
bool SceneHasDepth() { return g_sceneOpen && g_sceneHasDepth; }

void SceneSetDisplayEligible(bool on) { g_efbSyncWanted = on; }
void SceneSetValidRegion(int xMin, int yMin, int xMax, int yMax) {
    g_vrXMin = xMin; g_vrYMin = yMin; g_vrXMax = xMax; g_vrYMax = yMax;
    g_validRegionSet = true;
}
void SceneClearValidRegion() { g_validRegionSet = false; }

const void* SceneHeldBuf() { return g_sceneHeldBuf; }
namespace { struct SceneTimer { CpuPhase p; double t0 = CpT(); ~SceneTimer() { CpAdd(p, t0); } }; }
bool SceneBegin(bool loadDepth, bool storeDepth) {
    const SceneTimer timer{CP_SCENE_BEGIN};
    if (g_sceneOpen) { Log("[gxm] SceneBegin while scene open; ending previous"); SceneEnd(false); }
    const bool useSync = g_efbSyncWanted && E.sync && E.colorMem && E.stride == DispStridePx() && G.rtW == G.dispW && G.rtH == G.dispH && E.colorMem.size == D.mem[0].size;
    // The first scene in a buffer that comes from the display ring waits for the panel to let go of it, whatever the scene is for: a picture with EFB copies draws
    // several scenes before the one that is presented, and with a full display queue the buffer can still be on the screen then.
    SceGxmSyncObject* const so = (useSync || (g_efbHold && E.fromDisplay)) ? E.sync : nullptr;
    // (colour is always loaded and stored by the tile engine - never a colour load skip, retail GXM refuses it (0x805B0000); only depth/stencil have force-load / force-store switches)
    sceGxmDepthStencilSurfaceSetForceLoadMode(&E.ds, loadDepth ? SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED : SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
    sceGxmDepthStencilSurfaceSetForceStoreMode(&E.ds, storeDepth ? SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED : SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED);
    SceGxmRenderTarget* rt = RtAcquire(G.rtW, G.rtH, G.msaa, kMaxScenesPerRt);
#if ML_GXM_ON_VITA
    SceGxmValidRegion vr{};
    const SceGxmValidRegion* vrPtr = nullptr;
    if (g_validRegionOn && g_validRegionSet && !useSync && G.rtW > 0 && G.rtH > 0) {
        const int x1 = std::min(G.rtW - 1, std::max(0, g_vrXMax) | 31);
        const int y1 = std::min(G.rtH - 1, std::max(0, g_vrYMax) | 31);
        if (g_vrXMax >= 0 && g_vrYMax >= 0 && (x1 < G.rtW - 1 || y1 < G.rtH - 1)) {
            vr.xMax = static_cast<uint32_t>(x1);
            vr.yMax = static_cast<uint32_t>(y1);
            vrPtr = &vr;
        }
    }
    g_validRegionSet = false;
    int r = rt ? sceGxmBeginScene(G.ctx, 0, rt, vrPtr, nullptr, so, &E.cs, &E.ds) : -1;
    if (r < 0 && vrPtr) {
        Log("[gxm] sceGxmBeginScene(EFB, validRegion 0,0..%u,%u) failed 0x%08x; disabling validRegion",
            vr.xMax, vr.yMax, static_cast<unsigned>(r));
        g_validRegionOn = false;
        r = sceGxmBeginScene(G.ctx, 0, rt, nullptr, nullptr, so, &E.cs, &E.ds);
    }
#else
    g_validRegionSet = false;
    const int r = rt ? sceGxmBeginScene(G.ctx, 0, rt, nullptr, nullptr, so, &E.cs, &E.ds) : -1;
#endif
    g_efbSyncWanted = false;
    if (r < 0) { Log("[gxm] sceGxmBeginScene(EFB) failed 0x%08x", static_cast<unsigned>(r)); g_efbSyncArmed = false; return false; }
    g_sceneOpen = true;
    g_efbScene = true;
    g_sceneHasDepth = true;
    if (so) E.fromDisplay = false;            // (the picture's later scenes run after this one)
    g_efbDepthStored = storeDepth;
    g_efbSyncArmed = useSync;
    g_sceneHeldBuf = so ? E.colorMem.ptr : nullptr;
    g_kind = SK_EFB;
    E.everBegun = true;
    ++PC.scenes; ++PC.scenesEfb;
    if (loadDepth) ++PC.depthLoads;
    if (storeDepth) ++PC.depthStores;
    InvalidateState();
    ScissorMaskBegin();
    return true;
}

void SceneEnd(bool finalOfFrame) {
    if (!g_sceneOpen) return;
    const SceneTimer timer{CP_SCENE_END};
    if (g_sceneHasDepth) {
        if (g_efbScene && !g_efbDepthStored) ScissorMaskBegin(); else ScissorMaskRestore();       // the depth memory keeps the mask: it must not carry a restricted one into a later scene (nothing is kept when depth is not stored)
    }
    if (finalOfFrame) {
        Frame& f = F[g_slot];
        f.value = G.frame;
        f.notifVal = static_cast<uint32_t>(G.frame);
        if (!f.notifVal) f.notifVal = 1u;
        *f.notifMem = 0;
        f.notif.address = f.notifMem;
        f.notif.value = f.notifVal;
        SceGxmNotification vn;
        uint32_t vv = 0;
        volatile uint32_t* const vw = PerfVtxWord(vv);
        vn.address = vw; vn.value = vv;
        const int er = sceGxmEndScene(G.ctx, vw ? &vn : nullptr, &f.notif);
        if (er < 0) {
            Log("[gxm] sceGxmEndScene(final) failed 0x%08x; draining GPU", static_cast<unsigned>(er));
            const int er2 = sceGxmEndScene(G.ctx, nullptr, nullptr);
            if (er2 < 0) Log("[gxm] sceGxmEndScene(final fallback) failed 0x%08x", static_cast<unsigned>(er2));
            sceGxmFinish(G.ctx);
        } else {
            FrameNote(f.notifMem, f.notifVal);
            PerfSceneSubmitted(g_kind, true, f.notifMem, f.notifVal, vw, vv);
        }
    } else {
        uint32_t expect = 0;
        volatile uint32_t* w = PerfNoteWord(expect);
        const bool perf = w != nullptr;
        if (!w && g_fenceAll) w = OwnWord(expect);
        if (w) {
            SceGxmNotification n;
            n.address = w; n.value = expect;
            SceGxmNotification vn;
            uint32_t vv = 0;
            volatile uint32_t* const vw = perf ? PerfVtxWord(vv) : nullptr;
            vn.address = vw; vn.value = vv;
            const int er = sceGxmEndScene(G.ctx, vw ? &vn : nullptr, &n);
            if (er < 0) {
                Log("[gxm] sceGxmEndScene(mid) failed 0x%08x; draining GPU", static_cast<unsigned>(er));
                const int er2 = sceGxmEndScene(G.ctx, nullptr, nullptr);
                if (er2 < 0) Log("[gxm] sceGxmEndScene(mid fallback) failed 0x%08x", static_cast<unsigned>(er2));
                sceGxmFinish(G.ctx);
            } else {
                if (g_fenceAll) FrameNote(w, expect);    // a picture that is not presented (or continues after the present) must be waited for too before its ring is written again
                if (perf) PerfSceneSubmitted(g_kind, false, w, expect, vw, vv);
            }
        } else {
            const int er = sceGxmEndScene(G.ctx, nullptr, nullptr);
            if (er < 0) Log("[gxm] sceGxmEndScene(mid) failed 0x%08x", static_cast<unsigned>(er));
        }
    }
    g_sceneOpen = false;
    g_efbScene = false;
    g_sceneHasDepth = false;
    g_efbSyncArmed = false;
    g_efbSyncWanted = false;
}

// readback1: 64 readback notification words at [4..67] inside the 512-word notification region
volatile uint32_t* ReadbackWord(unsigned i) { return g_notifBase + 4u + (i & 63u); }
bool SceneEndNotify(volatile uint32_t* word, uint32_t value) {
    if (!g_sceneOpen || !word || !value) return false;
    const SceneTimer timer{CP_SCENE_END};
    if (g_sceneHasDepth) ScissorMaskRestore();
    *word = 0;
    SceGxmNotification n;
    n.address = word; n.value = value;
    const int er = sceGxmEndScene(G.ctx, nullptr, &n);
    if (er < 0) {
        Log("[gxm] sceGxmEndScene(notify) failed 0x%08x; draining GPU", static_cast<unsigned>(er));
        const int er2 = sceGxmEndScene(G.ctx, nullptr, nullptr);
        if (er2 < 0) Log("[gxm] sceGxmEndScene(notify fallback) failed 0x%08x", static_cast<unsigned>(er2));
        sceGxmFinish(G.ctx);
        g_sceneOpen = false;
        g_efbScene = false;
        g_sceneHasDepth = false;
        g_efbSyncArmed = false;
        g_efbSyncWanted = false;
        return false;
    }
    if (g_fenceAll) FrameNote(word, value);
    g_sceneOpen = false;
    g_efbScene = false;
    g_sceneHasDepth = false;
    g_efbSyncArmed = false;
    g_efbSyncWanted = false;
    return true;
}

bool SurfaceR8Supported() { return !g_r8Disabled.load(std::memory_order_acquire); }

bool SurfaceCreateEx(Surface& s, int w, int h, bool cpuRead, bool display, bool clear, bool r8 = false) {
    if (w <= 0 || h <= 0) return false;
    if (r8 && g_r8Disabled.load(std::memory_order_acquire)) return false;
#if ML_GXM_ON_VITA
    const bool tiled = !cpuRead && !display && (w & 31) == 0 && (h & 31) == 0 && w >= 32 && h >= 32 && w <= 4096 && h <= 4096;
#else
    (void)cpuRead; (void)display;
    const bool tiled = false;
#endif
    const int aw = tiled ? ((w + 31) & ~31) : (r8 ? ((w + 15) & ~15) : ((w + 7) & ~7));
    const int ah = tiled ? ((h + 31) & ~31) : h;
    const uint32_t bpp = r8 ? 1u : 4u;
    const size_t bytes = (static_cast<size_t>(aw) * ah * bpp + 255u) & ~static_cast<size_t>(255u);
    if (!MemAlloc(POOL_CDRAM, bytes, 256, s.mem)) return false;
    if (clear) std::memset(s.mem.ptr, 0, bytes);
    const SceGxmColorFormat cfmt = r8 ? SCE_GXM_COLOR_FORMAT_U8_R : SCE_GXM_COLOR_FORMAT_A8B8G8R8;
    const SceGxmTextureFormat tfmt = r8 ? SCE_GXM_TEXTURE_FORMAT_U8_RRRR : SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
    s.swizzled = false;
    s.r8 = false;
    int csRc = 0, texRc = 0;
#if ML_GXM_ON_VITA
    // (a twiddled surface has no padding for these sizes: aw == w, so the bytes above hold it; a refusal falls through to linear / tiled)
    if (!display && SurfaceWantsSwizzled(w, h, cpuRead))
        s.swizzled = sceGxmColorSurfaceInit(&s.cs, cfmt, SCE_GXM_COLOR_SURFACE_SWIZZLED, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                            SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, w, h, w, s.mem.ptr) >= 0 &&
                     sceGxmTextureInitSwizzled(&s.tex, s.mem.ptr, tfmt, w, h, 0) >= 0;
    bool initOk = s.swizzled;
    if (!initOk) {
        if (tiled) {
            csRc = sceGxmColorSurfaceInit(&s.cs, cfmt, SCE_GXM_COLOR_SURFACE_TILED, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                          SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, w, h, aw, s.mem.ptr);
            if (csRc >= 0) texRc = sceGxmTextureInitTiled(&s.tex, s.mem.ptr, tfmt, w, h, 0);
        } else {
            csRc = sceGxmColorSurfaceInit(&s.cs, cfmt, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                          SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, w, h, aw, s.mem.ptr);
            if (csRc >= 0) {
                texRc = (aw != ((w + 7) & ~7))
                    ? sceGxmTextureInitLinearStrided(&s.tex, s.mem.ptr, tfmt, w, h, static_cast<unsigned int>(aw * bpp))
                    : sceGxmTextureInitLinear(&s.tex, s.mem.ptr, tfmt, w, h, 0);
            }
        }
        initOk = (csRc >= 0 && texRc >= 0);
    }
#else
    csRc = sceGxmColorSurfaceInit(&s.cs, cfmt, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                                  SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, w, h, aw, s.mem.ptr);
    if (csRc >= 0) texRc = sceGxmTextureInitLinear(&s.tex, s.mem.ptr, tfmt, w, h, 0);
    const bool initOk = (csRc >= 0 && texRc >= 0);
#endif
    if (!initOk) {
        static uint8_t loggedMask = 0;
        const uint8_t bit = static_cast<uint8_t>(1u << ((r8 ? 2u : 0u) | (csRc < 0 ? 0u : 1u)));
        if (!(loggedMask & bit)) {
            loggedMask |= bit;
            Log("[gxm] SurfaceCreateEx(%dx%d, stride=%d, tiled=%d, r8=%d): %s failed 0x%08x%s",
                w, h, aw, tiled ? 1 : 0, r8 ? 1 : 0,
                csRc < 0 ? "sceGxmColorSurfaceInit" : "sceGxmTextureInit",
                static_cast<unsigned>(csRc < 0 ? csRc : texRc),
                r8 ? "; disabling direct R8 shadow pass" : "");
        }
        if (r8) g_r8Disabled.store(true, std::memory_order_release);
        MemFreeNow(s.mem);
        return false;
    }
    s.rt = RtAcquire(w, h, SCE_GXM_MULTISAMPLE_NONE, 8, false);   // ensures a render target exists without consuming a scene budget slot
    if (!s.rt) {
        MemFreeNow(s.mem);
        return false;
    }
    s.w = w; s.h = h; s.stride = aw;
    s.r8 = r8;
    return true;
}
bool SurfaceCreate(Surface& s, int w, int h) {
    return SurfaceCreateEx(s, w, h, g_nextSurfaceCpuRead, false, true);
}
void SurfaceDestroy(Surface& s) { MemFreeLater(s.mem); s.rt = nullptr; }

bool SceneBeginSurface(Surface& s) {
    const SceneTimer timer{CP_SCENE_BEGIN};
    if (g_sceneOpen) { Log("[gxm] SceneBeginSurface while scene open; ending previous"); SceneEnd(false); }
    // A copy target needs no depth: the scene is one textured quad drawn with depth test off. GXM takes a scene without a depth surface; should the GPU ever
    // refuse that, the display's depth surface (no load, no store) stands in and the switch is turned off for good.
    SceGxmRenderTarget* rt = RtAcquire(s.w, s.h, SCE_GXM_MULTISAMPLE_NONE, 8);
    if (!rt) { Log("[gxm] no render target for surface %dx%d", s.w, s.h); return false; }
    int r = -1;
    bool hasDepth = false;
    if (g_nullDepth) {
        r = sceGxmBeginScene(G.ctx, 0, rt, nullptr, nullptr, nullptr, &s.cs, nullptr);
        if (r < 0) { Log("[gxm] sceGxmBeginScene without depth failed 0x%08x: copy targets get a depth surface from now on", static_cast<unsigned>(r)); g_nullDepth = false; }
        else ++PC.copyNoDepth;
    }
    if (r < 0) {
        sceGxmDepthStencilSurfaceSetForceLoadMode(&D.ds, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
        sceGxmDepthStencilSurfaceSetForceStoreMode(&D.ds, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED);
        r = sceGxmBeginScene(G.ctx, 0, rt, nullptr, nullptr, nullptr, &s.cs, &D.ds);
        if (r >= 0) hasDepth = true;
    }
    if (r < 0) { Log("[gxm] sceGxmBeginScene(surface %dx%d) failed 0x%08x", s.w, s.h, static_cast<unsigned>(r)); return false; }
    g_sceneOpen = true;
    g_efbScene = false;
    g_sceneHasDepth = hasDepth;
    g_efbSyncArmed = false;
    g_kind = SK_COPY;
    g_sceneHeldBuf = nullptr;
    ++PC.scenes; ++PC.scenesCopy;
    InvalidateState();
    if (hasDepth) ScissorMaskBegin();
    return true;
}

bool SceneBeginSurfaceDepth(Surface& s, bool loadDepth, bool storeDepth) {
    const SceneTimer timer{CP_SCENE_BEGIN};
    if (g_sceneOpen) { Log("[gxm] SceneBeginSurfaceDepth while scene open; ending previous"); SceneEnd(false); }
    SceGxmRenderTarget* rt = RtAcquire(s.w, s.h, SCE_GXM_MULTISAMPLE_NONE, 8);
    if (!rt) { Log("[gxm] no render target for pass surface %dx%d", s.w, s.h); return false; }
    const int aw = (s.w + SCE_GXM_TILE_SIZEX - 1) & ~(SCE_GXM_TILE_SIZEX - 1);
    const int ah = (s.h + SCE_GXM_TILE_SIZEY - 1) & ~(SCE_GXM_TILE_SIZEY - 1);
    const size_t needBytes = static_cast<size_t>(aw) * ah * 4u;
    SceGxmDepthStencilSurface* dsPtr = &D.ds;
    if (!g_passDepthMem || g_passDepthMem.size < needBytes) {
        const size_t allocBytes = std::max<size_t>(needBytes, static_cast<size_t>((G.dispW + 31) & ~31) * ((G.dispH + 31) & ~31) * 4u);
        Mem fresh;
        if (MemAlloc(POOL_CDRAM, allocBytes, SCE_GXM_DEPTHSTENCIL_SURFACE_ALIGNMENT, fresh)) {
            std::memset(fresh.ptr, 0x80, allocBytes);
            if (g_passDepthMem) MemFreeLater(g_passDepthMem);
            g_passDepthMem = fresh;
        }
    }
    if (g_passDepthMem && g_passDepthMem.size >= needBytes) {
        if (sceGxmDepthStencilSurfaceInit(&g_passDs, SCE_GXM_DEPTH_STENCIL_FORMAT_DF32M, SCE_GXM_DEPTH_STENCIL_SURFACE_LINEAR, aw, g_passDepthMem.ptr, nullptr) >= 0)
            dsPtr = &g_passDs;
    }
    sceGxmDepthStencilSurfaceSetForceLoadMode(dsPtr, loadDepth ? SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_ENABLED : SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
    sceGxmDepthStencilSurfaceSetForceStoreMode(dsPtr, storeDepth ? SCE_GXM_DEPTH_STENCIL_FORCE_STORE_ENABLED : SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED);
    const int r = sceGxmBeginScene(G.ctx, 0, rt, nullptr, nullptr, nullptr, &s.cs, dsPtr);
    if (r < 0) { Log("[gxm] sceGxmBeginScene(pass %dx%d) failed 0x%08x", s.w, s.h, static_cast<unsigned>(r)); return false; }
    g_sceneOpen = true;
    g_efbScene = false;
    g_sceneHasDepth = true;
    g_efbSyncArmed = false;
    g_kind = SK_COPY;
    g_sceneHeldBuf = nullptr;
    ++PC.scenes; ++PC.scenesCopy;
    InvalidateState();
    ScissorMaskBegin();
    return true;
}

bool EfbSpareFits() { return MemLargestFreeKb(POOL_CDRAM) * 1024ull >= E.colorMem.size; }

bool EfbSwapColorTo(Surface& out) {
    if (!E.colorMem || g_sceneOpen) return false;
    Mem fresh;
    if (!MemAlloc(POOL_CDRAM, E.colorMem.size, 4096, fresh)) return false;
    if (fresh.pool != POOL_CDRAM) { MemFreeNow(fresh); return false; }      // never an EFB in LPDDR
    SceGxmColorSurface outCs, newEcs;
    SceGxmTexture outTex, newEtex;
    if (sceGxmColorSurfaceInit(&outCs, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                               SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, G.rtW, G.rtH, E.stride, E.colorMem.ptr) < 0 ||
        sceGxmTextureInitLinear(&outTex, E.colorMem.ptr, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, G.rtW, G.rtH, 0) < 0 ||
        sceGxmColorSurfaceInit(&newEcs, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR,
                               G.msaa == SCE_GXM_MULTISAMPLE_NONE ? SCE_GXM_COLOR_SURFACE_SCALE_NONE : SCE_GXM_COLOR_SURFACE_SCALE_MSAA_DOWNSCALE,
                               SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, G.rtW, G.rtH, E.stride, fresh.ptr) < 0 ||
        sceGxmTextureInitLinear(&newEtex, fresh.ptr, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, G.rtW, G.rtH, 0) < 0) {
        MemFreeNow(fresh);
        return false;
    }
    out.mem = E.colorMem;                                                        // the finished picture stays where it is: it becomes the copy's texture
    out.w = G.rtW; out.h = G.rtH; out.stride = E.stride;
    out.cs = outCs; out.tex = outTex;
    out.rt = nullptr; out.sync = nullptr;
    E.fromDisplay = false;
    E.colorMem = fresh;                                                          // the EFB continues in a fresh buffer (contents undefined: the caller cleared it or will)
    E.cs = newEcs; E.tex = newEtex;
    return true;
}

void DisplayBegin() {
    if (g_sceneOpen) { Log("[gxm] DisplayBegin while scene open; ending previous"); SceneEnd(false); }
    const int next = (D.back + 1) % D.count;
    sceGxmDepthStencilSurfaceSetForceLoadMode(&D.ds, SCE_GXM_DEPTH_STENCIL_FORCE_LOAD_DISABLED);
    sceGxmDepthStencilSurfaceSetForceStoreMode(&D.ds, SCE_GXM_DEPTH_STENCIL_FORCE_STORE_DISABLED);
    const int r = D.rt ? sceGxmBeginScene(G.ctx, 0, D.rt, nullptr, nullptr, D.sync[next], &D.cs[next], &D.ds) : -1;
    if (r < 0) {
        Log("[gxm] sceGxmBeginScene(display) failed 0x%08x", static_cast<unsigned>(r));
        g_sceneOpen = false;
        return;
    }
    D.back = next;
    g_sceneOpen = true;
    g_efbScene = false;
    g_sceneHasDepth = true;
    g_efbSyncArmed = false;
    g_kind = SK_DISPLAY;
    g_sceneHeldBuf = D.mem[next].ptr;
    ++PC.scenes; ++PC.scenesDisplay;
    InvalidateState();
    ScissorMaskBegin();
}

// System dialogs (VLink radio NetCheck + Online Hub IME keyboard): cached once per frame so DisplayCanDirectPresent
// and DisplayEndAndQueue never invoke np_vita_radio_dialog_render() twice in the same picture.
extern "C" void np_vita_radio_dialog_render(void) __attribute__((weak));
extern "C" bool np_vita_radio_dialog_active(void) __attribute__((weak));
extern "C" int hd_ime_swap_mode(void) __attribute__((weak));
static bool AnyCommonDialogActive() {
    if (g_dialogCachedFrame != G.frame) {
        g_dialogCachedFrame = G.frame;
        if (np_vita_radio_dialog_render) np_vita_radio_dialog_render();
        const bool imeOn = hd_ime_swap_mode && hd_ime_swap_mode() != 0;
        const bool radioOn = np_vita_radio_dialog_active && np_vita_radio_dialog_active();
        g_dialogCachedOn = imeOn || radioOn;
    }
    return g_dialogCachedOn;
}
void DisplayEndAndQueue() {
    if (!g_sceneOpen) return;
    const bool dialogOn = AnyCommonDialogActive();
    SceneEnd(true);
    if (CoreIsPowerSuspended()) return;   // never queue display entries while suspended
    if (dialogOn) {
        SceCommonDialogUpdateParam up;
        std::memset(&up, 0, sizeof up);
        up.renderTarget.colorFormat = SCE_GXM_COLOR_FORMAT_A8B8G8R8;
        up.renderTarget.surfaceType = SCE_GXM_COLOR_SURFACE_LINEAR;
        up.renderTarget.width = G.dispW;
        up.renderTarget.height = G.dispH;
        up.renderTarget.strideInPixels = DispStridePx();
        up.renderTarget.colorSurfaceData = D.mem[D.back].ptr;
        up.renderTarget.depthSurfaceData = D.depthMem.ptr;
        up.displaySyncObject = D.sync[D.back];
        sceCommonDialogUpdate(&up);
    }
    DispCb cb = MakeCb(D.mem[D.back].ptr);
    const int hr = sceGxmPadHeartbeat(&D.cs[D.back], D.sync[D.back]);
    if (hr < 0) Log("[gxm] sceGxmPadHeartbeat(display) failed 0x%08x", static_cast<unsigned>(hr));
    ReportSetFbError();
    const int qr = sceGxmDisplayQueueAddEntry(D.frontSync, D.sync[D.back], &cb);
    if (qr < 0) {
        Log("[gxm] sceGxmDisplayQueueAddEntry(display) failed 0x%08x", static_cast<unsigned>(qr));
        return;
    }
    D.front = D.back;
    D.frontSync = D.sync[D.back];
    D.lastQueued = D.mem[D.back].ptr;
    ++G.presented;
}

bool DisplayCanDirectPresent() {
    if (!G.up || !g_sceneOpen || !g_efbScene || !g_efbSyncArmed || CoreIsPowerSuspended()) return false;
    if (!E.colorMem || !E.sync || E.stride != DispStridePx() || G.rtW != G.dispW || G.rtH != G.dispH) return false;
    if (E.colorMem.size != D.mem[0].size) return false;
    if (AnyCommonDialogActive()) return false;
    return true;
}

void DisplayPresentEfbDirect() {
    if (CoreIsPowerSuspended()) return;
    const int dStride = DispStridePx();
    const int idx = (D.back + 1) % D.count;
    SceGxmColorSurface newDcs, newEcs;
    SceGxmTexture newEtex;
    if (sceGxmColorSurfaceInit(&newDcs, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR, SCE_GXM_COLOR_SURFACE_SCALE_NONE,
                               SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, G.dispW, G.dispH, dStride, E.colorMem.ptr) < 0 ||
        sceGxmColorSurfaceInit(&newEcs, SCE_GXM_COLOR_FORMAT_A8B8G8R8, SCE_GXM_COLOR_SURFACE_LINEAR,
                               G.msaa == SCE_GXM_MULTISAMPLE_NONE ? SCE_GXM_COLOR_SURFACE_SCALE_NONE : SCE_GXM_COLOR_SURFACE_SCALE_MSAA_DOWNSCALE,
                               SCE_GXM_OUTPUT_REGISTER_SIZE_32BIT, G.rtW, G.rtH, E.stride, D.mem[idx].ptr) < 0 ||
        sceGxmTextureInitLinear(&newEtex, D.mem[idx].ptr, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, G.rtW, G.rtH, 0) < 0) {
        Log("[gxm] DisplayPresentEfbDirect: surface/texture init failed");
        return;
    }
    DispCb cb = MakeCb(E.colorMem.ptr);
    const int hr = sceGxmPadHeartbeat(&newDcs, E.sync);
    if (hr < 0) Log("[gxm] sceGxmPadHeartbeat(direct) failed 0x%08x", static_cast<unsigned>(hr));
    const int qr = sceGxmDisplayQueueAddEntry(D.frontSync, E.sync, &cb);
    if (qr < 0) {
        Log("[gxm] sceGxmDisplayQueueAddEntry(direct) failed 0x%08x", static_cast<unsigned>(qr));
        return;
    }
    D.back = idx;
    std::swap(E.colorMem, D.mem[idx]);
    std::swap(E.sync, D.sync[idx]);
    E.fromDisplay = true;
    D.cs[idx] = newDcs;
    E.cs = newEcs;
    E.tex = newEtex;
    D.front = idx;
    D.frontSync = D.sync[idx];
    D.lastQueued = D.mem[idx].ptr;
    ++G.presented;
}

void DisplayRequeueLast() {
    if (!G.up || !D.lastQueued || g_sceneOpen || CoreIsPowerSuspended()) return;
    SceGxmSyncObject* nextSync = D.requeueSync[D.requeueIdx];
    if (!nextSync || nextSync == D.frontSync) return;
    DispCb cb{D.lastQueued};
    const int qr = sceGxmDisplayQueueAddEntry(D.frontSync, nextSync, &cb);
    if (qr < 0) {
        Log("[gxm] sceGxmDisplayQueueAddEntry(requeue) failed 0x%08x", static_cast<unsigned>(qr));
        return;
    }
    // the buffer stays on the screen under the new sync object (its old one is released when this entry has run): a scene that later draws into it must wait for this one
    std::swap(D.sync[D.front], D.requeueSync[D.requeueIdx]);
    D.requeueIdx ^= 1;
    D.frontSync = nextSync;
}

void WaitIdle() {
    const double t0 = NowMs();
    if (g_sceneOpen) SceneEnd(false);
    sceGxmFinish(G.ctx);
    sceGxmDisplayQueueFinish();
    PerfPoll();
    ++g_waitIdle; g_waitIdleUs += static_cast<uint32_t>((NowMs() - t0) * 1000.0);
}

SceGxmColorSurface* EfbColor() { return &E.cs; }
const SceGxmTexture* EfbTexture() { return &E.tex; }
const SceGxmDepthStencilSurface* EfbDepthSurface() { return &E.ds; }
const void* EfbDepthPtr() { return E.depthMem.ptr; }
int EfbDepthStride() { return E.depthStride; }
bool EfbDepthTiled() { return E.depthTiled; }
int EfbW() { return E.w; }
int EfbH() { return E.h; }
void EfbCreate(int w, int h) { E.w = w; E.h = h; }
void NoteDrawCounts(uint32_t draws, uint32_t skipped) { PC.draws += draws; PC.drawsSkipped += skipped; }

void CoreInfo(MlGxmInfo& o) {
    o.frames_presented = G.presented;
    o.draws_last_frame = PC.draws;
    o.scenes_last_frame = PC.scenes;
    o.draws_skipped_last_frame = PC.drawsSkipped;
    uint32_t freeKb;
    MemStats(o.cdram_used_kb, o.lpddr_used_kb, freeKb);
    o.cdram_free_kb = freeKb;
    o.gpu_wait_ms_last = g_gpuWaitMs;
    o.msaa_active = MsaaActive();
    DrawPipelineCounts(o.pipelines_vertex, o.pipelines_fragment);
    PerfInfoFill(o);
}
float GpuWaitMs() { return g_gpuWaitMs; }
void WaitCounters(MlGxmWait& o) {
    o.fence_waits = g_waitFence; o.fence_us = g_waitFenceUs; o.fence_max_us = g_waitFenceMaxUs;
    o.idle_waits = g_waitIdle; o.idle_us = g_waitIdleUs; o.frames = static_cast<uint32_t>(G.frame);
}

extern "C" void ml_gxm_on_power_suspend(void) {
    if (!G.up) return;
    // Purely lock-free atomic signal (never call sceGxmDisplayQueueFinish from the power callback thread).
    g_powerSuspended.store(true, std::memory_order_release);
    g_powerSuspendGen.fetch_add(1u, std::memory_order_acq_rel);
}

extern "C" void ml_gxm_on_power_resume(void) {
    if (!G.up) return;
    g_powerSuspended.store(false, std::memory_order_release);
    g_powerResumeGen.fetch_add(1u, std::memory_order_acq_rel);
}

extern "C" int ml_gxm_is_power_suspended(void) {
    return g_powerSuspended.load(std::memory_order_acquire) ? 1 : 0;
}

// The scene that begins: what the multisampling's results are kept by (gxm_msaa_policy.h).
extern "C" void ml_gxm_scene_match(int stage, int players, int items) { if (stage > 0) CoreSceneChanged(MsaaMatchId(stage, players, items)); }
extern "C" void ml_gxm_scene_screen(int kind) { CoreSceneChanged(MsaaScreenId(kind)); }

extern "C" int ml_gxm_scene_open(void) {
    return g_sceneOpen ? 1 : 0;
}

// 0 off; 1 Auto 60's rules; 2 Max Quality's: 4x unless the scene is too heavy for it (gxm_msaa_policy.h). Called once, after ml_gxm_init.
extern "C" void ml_gxm_set_autoq(int on) {
    if (!G.up) return;
    if (const char* e = ML_TEST_ENV("GXM_AUTOQ")) if (std::atoi(e) == 0) on = 0;
    const bool can4x = g_policy.maxLevel >= 4, enable = (on == 1 || on == 2) && can4x && !PinnedMsaa();     // (without 4x there is nothing to decide, and the GPU need not be timed)
    g_policy.quality = on == 2;
    g_policy.start4 = on == 1 && can4x;      // (Auto 60 with the memory for 4x, or the player's own 4x)
    g_autoqOn = enable;
    if (enable && on == 1) MsaaLoad();
    MsaaTwin(can4x ? static_cast<int>(SCE_GXM_MULTISAMPLE_2X) : -1);
    const SceGxmMultisampleMode keep = (!enable && G.msaa == SCE_GXM_MULTISAMPLE_4X) ? SCE_GXM_MULTISAMPLE_2X : G.msaa;   // no 4x without its guard
    __atomic_store_n(&g_wantMsaa, static_cast<int>(keep), __ATOMIC_RELEASE);
    PerfAutoQEnable(enable);
}

} } // namespace vgx::gxm
