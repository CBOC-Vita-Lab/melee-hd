// SPDX-License-Identifier: Unlicense
// Melee HD: the Vita host of vgx.  Starts vitaGL (960x544), is the present of the back end, and implements the renderer link point of
// platforms/vita-hd/src/vita_renderer_link.h (init/shutdown, texture invalidation, CPU video images for the MTH/THP movies).
//
// Reduced from Galaxy 3.1.2's vgx_host_galaxy_vita.cpp (5.5k lines of loading screen, pacing, shader packs, MP dialogs): what is kept is the
// vitaGL start-up (pools sized from the free memory, fixed semantic bindings, shader patcher, collector thread) and the present
// (glBlitFramebuffer of the finished EFB into the display, vglSwapBuffers).  vgx runs as a pipeline (gx_glue.cpp, MELEE_VGX_THREADS): the game thread
// writes the GX stream, a front end thread parses it and a back end thread draws it; this host's present runs on the back end thread, which owns
// vitaGL's context (with MELEE_VGX_THREADS=0 all three are the game thread).  What the present needs to know about a picture that only the game
// thread can say (the widescreen shape, a movie overlay) is tagged on the picture at its display copy (CopyHook below), not read when it is shown.
//
// NOT RUN: compiled and linked only.
#define VGX_VITA_NO_GL_ROUTING 1
#include <GLES2/gl2.h>
#include <vitaGL.h>

#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/types.h>

#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <memory>
#include <new>
#include <unordered_set>

#define XXH_INLINE_ALL
#include <xxhash.h>

#include "gxglue.h"
#include "hd_shaderpack.h"
#include "port/core_layout.h"
#include "port/vita_fastclock.h"
#include "vgx_boot_watch.h"
#include "vgx_cmd.h"
#include "vgx_directdisplay.h"
#include "vgx_fesplit.h"
#include "vgx_menu60.h"  // vgx::menu60::g_flatNow (flat 2D menu detection for active lag governor)
#include "vgx_shadergen.h"
#include "vgx_state.h"   // vgx::SetTextureBudget
#include "vgx_swizzle_layout.h"
#include "vgx_texup_scratch.h"
#include "vgx_twocore.h"  // vgx::two::SetThreadInit (GXV_FE_TWOCORE)
#include "vgx_prewarm.h"  // GXV_PREWARM (pictures drawn, not shown), MELEE_HITCH
#include "vita_cores.h"
#include "vita_fpu.h"
extern "C" {
#include "vita_log.h"
#include "vita_options.h"
}
#include "vita_options.h"
#include "vita_pace.h"
#include "vita_lag_core.h"
#include "vita_renderer_link.h"
#include "bootui_ctl.h"
#include "bootui_vita.h"

// vitaGL entry points of Galaxy's patched libvitaGL.a (vdeps; the same archive is linked here).  Weak, as in Galaxy's host: an archive without one
// leaves the pointer null and the switch is logged as absent instead of failing the link.  Some of these are also declared (non-weak) by vitaGL.h.
extern "C" {
void vglSetMaskKeep(GLboolean on) __attribute__((weak));              // patches/0018 (MASK_KEEP)
void vglSetMaskKeepDisplay(GLboolean on) __attribute__((weak));       // patches/0022
GLboolean vglColorLoadSkip(GLboolean arm) __attribute__((weak));      // patches/0021
GLboolean vglColorLoadSkipColor(GLboolean arm, uint32_t rgba) __attribute__((weak));   // patches/0028 (vp26)
GLboolean vglColorLoadFrom(GLuint tex) __attribute__((weak));         // patches/0019 (COLOR_LOAD_FROM)
GLboolean vglSetNextSceneValidRegion(GLint xMax, GLint yMax) __attribute__((weak));    // patches/0028 (VP26_VALID_REGION)
void vglUseVramForUSSE(GLboolean usage) __attribute__((weak));
void vglSetFramebufferDetachKeep(GLboolean on) __attribute__((weak));  // vp34 patches 0040/0041/0043
void vglSetWriteCopy(int mode) __attribute__((weak));
void vglSetWriteCopyFallback(int on) __attribute__((weak));
void vglSetTextureCopyDma(int mode) __attribute__((weak));
void vglSetRenderTargetPool(uint32_t count, uint32_t kib) __attribute__((weak));
void vglSetTiledTargets(int mode) __attribute__((weak));               // wave7 patches 0044/0047
void vglSetTiledOffscreenDepth(GLboolean enable) __attribute__((weak));
void vglReserveCompressedMips(GLboolean enable) __attribute__((weak));
void vglPrecompDirectDraws(int enable, uint32_t max_records) __attribute__((weak));
void vglSetupCachedStream(uint32_t slice_bytes, void (*flush)(void*, uint32_t)) __attribute__((weak));
void vglSetStreamFlushAtScene(GLboolean on) __attribute__((weak));
void vglSetCircularPoolSize(uint32_t size) __attribute__((weak));
void vglSetDisplayCallback(void (*cb)(void*)) __attribute__((weak));   // vitaGL: called on the display queue thread with each buffer as the panel takes it
int vglSetNextFlip(GLuint name) __attribute__((weak));                 // vitaGL patch 0030 (GXV_DIRECT_DISPLAY)
uint32_t vglGetDisplayFailure(uint32_t* out) __attribute__((weak));
void vglGetPrecompDirectStats(uint32_t* out8) __attribute__((weak));   // draws, records, fallbacks, flushes, evictions, too big, init errors, draw errors
void vglSetNextSceneDepthModes(GLboolean load, GLboolean store) __attribute__((weak)); // DEPTH_HINT
uint32_t vglSetStateCache(uint32_t mask) __attribute__((weak));
void vglSetLazyClear(GLboolean on) __attribute__((weak));
void vglSetUniformRingMem(int cdram) __attribute__((weak));
void vglSetAllowKubridgeFlush(GLboolean allow) __attribute__((weak));
void vglFlushCacheIfNeeded(const void* addr, size_t size) __attribute__((weak));
void vglSetMaskClip(GLboolean enable) __attribute__((weak));
void vglSetupTexture(GLenum target, void* data, SceGxmTextureFormat format, SceGxmTextureType type, GLsizei width, GLsizei height, GLsizei mip_count) __attribute__((weak));
void* vglForceAllocAligned(uint32_t alignment, uint32_t size, GLboolean for_gpu) __attribute__((weak));
void vglFree(void* addr) __attribute__((weak));
uint32_t vglSpillSetKind(uint32_t kind) __attribute__((weak));
int vglEnableAsyncCompiler(void) __attribute__((weak));
int vglCompileShaderPairToCache(const char* vs_src, const char* fs_src, GLboolean fs_low_precision, int* compiled) __attribute__((weak));
extern char vgl_shader_cache_path[256] __attribute__((weak));
extern unsigned char is_shark_online __attribute__((weak));
extern GLboolean vgl_lazy_shader_compiler __attribute__((weak));
extern unsigned int _newlib_heap_size_user;
// kubridge (libkubridge_stub_weak.a): without kubridge.skprx the stubs answer -1 instead of failing the load (Galaxy's probe, StartGl).
// These two are STRONG references on purpose (becut): a weak undefined reference never makes ld extract a member from an archive, so with
// __attribute__((weak)) both stayed NULL and the probe below always said "missing" (build 23: "-> -2", ordinary stream allocations), even on a console
// with kubridge.skprx.  The archive's own imports are weak, so without the module the stubs answer -1 and the load still works (Galaxy links them with
// --require-defined for the same reason; hd-link.sh gets the same through becut.patch).
// An OLDER kubridge (before 0.3.1) is loaded but does not export kuPowerGetSysClockFrequency: that import stays unlinked and a direct call
// jumps to address 0.  Every reference to these functions (here and in vitaGL) is therefore wrapped at link time (-Wl,--wrap, build-hd/hd-link.sh)
// and goes through kubridge_guard.cpp, which calls kubridge only when the import stub holds the kernel-call code (-1 otherwise).
void kuKernelFlushCaches(const void* ptr, SceSize len);
int kuPowerGetSysClockFrequency(void);
}

// CPU time the calling thread has used (the back end's GXV_BE_PROF "ms CPU" column, the controller's load estimate): weak in vgx, never defined here before, so
// be-prof printed 0.00 for CPU.  runClocks is brought up to date when a thread leaves its core: over a 5 s window the sums hold (Galaxy's definition).
extern "C" int64_t port_thread_cpu_us(void) {
    SceKernelThreadInfo info{};
    info.size = sizeof(info);
    if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) < 0) return 0;
    return static_cast<int64_t>(info.runClocks);
}

// Native 3-state atomic SceKernelLwMutexWork wrapper (no libpthread on native SceKernel threads, no __cxa_guard).
namespace {
struct LazyLwMutex {
    std::atomic<int> state{0}; // 0 = uninit, 1 = initing, 2 = ready, -1 = failed
    alignas(8) SceKernelLwMutexWork work{};

    bool EnsureInit(const char* name) {
        int st = state.load(std::memory_order_acquire);
        if (__builtin_expect(st == 2, 1)) return true;
        if (st < 0) return false;
        int expected = 0;
        if (state.compare_exchange_strong(expected, 1, std::memory_order_acq_rel)) {
            int rc = sceKernelCreateLwMutex(&work, name, SCE_KERNEL_ATTR_THREAD_PRIO, 0, nullptr);
            if (rc < 0) rc = sceKernelCreateLwMutex(&work, name, 0, 0, nullptr);
            const bool ok = rc >= 0;
            state.store(ok ? 2 : -1, std::memory_order_release);
            return ok;
        }
        while ((st = state.load(std::memory_order_acquire)) == 1) {
            sceKernelDelayThread(10);
        }
        return st == 2;
    }
    void Lock(const char* name) {
        if (EnsureInit(name)) sceKernelLockLwMutex(&work, 1, nullptr);
    }
    void Unlock() {
        if (state.load(std::memory_order_relaxed) == 2) sceKernelUnlockLwMutex(&work, 1);
    }
};
struct LazyLwLockGuard {
    LazyLwMutex& m;
    LazyLwLockGuard(LazyLwMutex& mu, const char* name) : m(mu) { m.Lock(name); }
    ~LazyLwLockGuard() { m.Unlock(); }
    LazyLwLockGuard(const LazyLwLockGuard&) = delete;
    LazyLwLockGuard& operator=(const LazyLwLockGuard&) = delete;
};
} // namespace

// The basic log line sink the vgx back end calls through a weak symbol (vgx_backend_gl.cpp, vgx_autoq.cpp): this port never defined it, so every
// "gpu-scenes:", "pace23:", "autoq" summary line, ... was silently dropped (build 23: GXV_GPU_SCENES=1 printed nothing).  Forwards to the platform log.
extern "C" void port_log_summary(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
extern "C" void port_log_summary(const char* fmt, ...) {
    // melee_vita_log_info has a 512-byte line buffer: a longer line (be-census, be-prof, gpu-scenes, fecut's) is written in pieces of at most 440 bytes,
    // the later ones starting with "+ " so a reader can join them.  Pieces are cut at a space where there is one.
    // Which lines: the vgx back end writes dozens of kinds (some every few hundred pictures: "maskfull-fix:" was a fifth of the build-23 log).  By default a line
    // goes to the log when it starts with one of kShown (the ones the owner's tests read) or "[" (tagged subsystem lines); MELEE_LOG_SUMMARY=1 (config.txt)
    // writes every line.
    static char line[4096];
    static LazyLwMutex mu;
    static int all = -1;
    LazyLwLockGuard lock(mu, "vgx_logsum");
    va_list ap;
    va_start(ap, fmt);
    const int n = std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (all < 0) { const char* e = std::getenv("MELEE_LOG_SUMMARY"); all = (e && *e == '1') ? 1 : 0; }
    if (!all && line[0] != '[') {
        static const char* const kShown[] = {"gpu-scenes", "gpucensus", "be-", "stutter", "autoq", "pace", "present", "fetwo", "feprof", "fecut", "shaderpack", "async", "vram",
                                             "loading", "load-split", "boot", "warn", "error", "fatal", "scene", "hitch", "texbudget", "tex-", "uni-", "sharp", "npot-wrap"};
        bool shown = false;
        for (const char* p : kShown) if (std::strncmp(line, p, std::strlen(p)) == 0) { shown = true; break; }
        if (!shown) return;
    }
    size_t len = n < 0 ? 0 : (static_cast<size_t>(n) < sizeof line ? static_cast<size_t>(n) : sizeof line - 1);
    constexpr size_t kPiece = 440;
    size_t at = 0;
    bool first = true;
    while (at < len || first) {
        size_t take = len - at;
        if (take > kPiece) {
            take = kPiece;
            for (size_t k = take; k > kPiece / 2; --k)
                if (line[at + k] == ' ') { take = k; break; }
        }
        melee_vita_log_info("%s%.*s", first ? "" : "+ ", static_cast<int>(take), line + at);
        at += take;
        while (at < len && line[at] == ' ') ++at;
        first = false;
    }
}
// The online net stack's system dialogs (Wi-Fi / NetCheck, the keyboard) are drawn by the display swap: weak so a build without the net objects still links.
extern "C" {
void np_vita_radio_dialog_render(void) __attribute__((weak));
bool np_vita_radio_dialog_active(void) __attribute__((weak));
int np_vita_radio_dialog_prepare(bool surface_ready) __attribute__((weak));
void melee_bootui_refresh_backdrop(void) __attribute__((weak));
void melee_bootui_gl_progress_active(int active) __attribute__((weak));
}
extern "C" int hd_ime_swap_mode(void);   // ime_vita.cpp: runs the keyboard dialog's state and says whether it is on screen

namespace {

constexpr int kScreenW = 960, kScreenH = 544;

// ---- the movie overlay (opening movie, THP): CPU pixels owned by the decoder, a GL texture made on the GX thread --------------------
struct Image {
    MeleeVideoImage pub;       // pixels / width / height / stride as the platform asked
    GLuint tex = 0, fbo = 0;   // made lazily on the thread that presents (GL calls never come from the decoder's threads)
    bool dead = false;
};
LazyLwMutex g_imgMutex;
Image* g_overlay = nullptr;          // shown instead of the EFB while non-null
bool g_overlayBlack = false;         // show(NULL): a black picture
int g_overlayFull = 0;
Image* g_graveyard[16];
int g_graveN = 0;

void FreeGl(Image* i) {
    if (i->fbo) glDeleteFramebuffers(1, &i->fbo);
    if (i->tex) glDeleteTextures(1, &i->tex);
    std::free(i->pub.pixels);
    delete i;
}

void DrainGraveyard() {
    Image* dead[16];
    int n = 0;
    {
        LazyLwLockGuard lock(g_imgMutex, "vgx_img");
        n = g_graveN;
        for (int i = 0; i < n; ++i) dead[i] = g_graveyard[i];
        g_graveN = 0;
    }
    for (int i = 0; i < n; ++i) FreeGl(dead[i]);
}

void BlitRect(GLuint readFbo, int sx, int sy, int sw, int sh, int dx, int dy, int dw, int dh) {
    glBindFramebuffer(GL_READ_FRAMEBUFFER, readFbo);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    // rows are given bottom-up: GL row 0 holds the top row of the picture (EFB and uploaded CPU images alike)
    glBlitFramebuffer(sx, sy + sh, sx + sw, sy, dx, dy, dx + dw, dy + dh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
}

// HOOK POINT for a screen-space smoothing pass (edge smoothing / sharpen): called once per presented 3D picture, after the EFB is complete
// and before the final blit to the display.  `efb` is the framebuffer holding the finished picture (region x,y,w,h, rows bottom-up);
// return the framebuffer to blit from: `efb` itself (no pass) or an off-screen target the pass wrote the same region into (same size and
// origin, so the blits below need no change).  `wide` tells the shape the picture will take (true: 16:9 over the whole screen, false:
// 73:60 in the centred 662-column box), so the pass can bound its work to the visible area.  GL state on entry: scissor off, EFB bound.
// Movie overlays (opening movie, THP) bypass it.
GLuint PresentSource(GLuint efb, int x, int y, int w, int h, bool wide) {
    (void) x; (void) y; (void) w; (void) h; (void) wide;
    return efb;
}

extern "C" int melee_vita_present_is_wide(void);   // widescreen.c: the picture being finished was drawn with widened projections (reads and clears; game thread)
extern "C" int melee_vita_os_on_game_thread(void); // os.c

// The picture tag (gxglue_tag_picture): written on the game thread by GXCopyDisp's hook, read by the present hook with the picture.
constexpr uint32_t kTagWide = 1, kTagBlack = 2, kTagFull = 4, kTagOverlay = 8, kTagHold = 16;   // (Hold: a prewarm picture, gmprewarm.c: drawn, never shown)
void CopyHook() {
    uint32_t flags = 0;
    Image* overlay = nullptr;
    {
        LazyLwLockGuard lock(g_imgMutex, "vgx_img");
        overlay = g_overlay;      // per picture: the platform queues it every frame while the movie is on screen
        if (overlay) flags |= kTagOverlay;
        if (g_overlayBlack) flags |= kTagBlack;
        if (g_overlayFull) flags |= kTagFull;
        g_overlay = nullptr;
        g_overlayBlack = false;
    }
    if (melee_vita_present_is_wide()) flags |= kTagWide;
    if (melee_prewarm_holding()) flags |= kTagHold;
    gxglue_tag_picture(flags, overlay);
}

// Present governor (vita_lag_core.h).  MELEE_LAG_GOV: 0 off, 1 measure and log only (default: the display callback counts the pictures the panel has taken,
// the log line says how many swaps found a picture still waiting and how many the governor would have given up), 2 give up pictures while a queue stands.
std::atomic<uint32_t> g_swaps{0}, g_taken{0};   // pictures swapped (back end thread) / taken by the panel (display queue thread)
MeleeLagGov g_lag;                              // back end thread only
uint32_t g_lagLastSwapVc = 0;                   // display count at the last swap (back end thread): a pause of 3 refreshes means the display drained
int g_lagMode = 0;
bool g_lagCallback = false;
uint32_t g_lagWould = 0, g_lagPresents = 0, g_lagStanding = 0;
// vitaGL's display callback (display queue thread, before sceDisplaySetFrameBuf): Frame Rate 30's two-refresh hold first (pace.c), then the count.
void LagDisplayTaken(void*) {
    melee_pace_display_gate();
    g_taken.fetch_add(1, std::memory_order_relaxed);
    vgx::prewarm::PanelTook(static_cast<uint32_t>(sceDisplayGetVcount()));   // (MELEE_HITCH)
}

void PresentPicture(unsigned efb, int x, int y, int w, int h, bool wide, int& outDx, int& outDw) {
    if (wide) {
        outDx = 0;
        outDw = kScreenW;
        const float sharpen = vgx::backend::SharpenAmount(w, h, outDw, kScreenH);
        const float sharpArg = sharpen < 0.05f ? 0.0f : sharpen;
        const GLuint src = PresentSource(efb, x, y, w, h, true);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (vglSetNextSceneDepthModes) vglSetNextSceneDepthModes(GL_FALSE, GL_FALSE);
        if (!vgx::backend::PresentEdgeAA(0, x, y, w, h, 0, 0, kScreenW, kScreenH, sharpArg, true)) {
            if (sharpArg <= 0.0f || !vgx::backend::PresentSharpened(0, x, y, w, h, 0, 0, kScreenW, kScreenH, sharpArg, true))
                BlitRect(src, x, y, w, h, 0, 0, kScreenW, kScreenH);
        }
    } else {
        constexpr int kPicW = (kScreenH * 73 + 30) / 60, kPicX = (kScreenW - kPicW) / 2;
        outDx = kPicX;
        outDw = kPicW;
        const float sharpen = vgx::backend::SharpenAmount(w, h, outDw, kScreenH);
        const float sharpArg = sharpen < 0.05f ? 0.0f : sharpen;
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        if (vglSetNextSceneDepthModes) vglSetNextSceneDepthModes(GL_FALSE, GL_FALSE);
        glClearColor(0.f, 0.f, 0.f, 1.f);
        glClear(GL_COLOR_BUFFER_BIT);   // every buffer of the swap chain: a widened picture may have been in it before
        const GLuint src = PresentSource(efb, x, y, w, h, false);
        if (!vgx::backend::PresentEdgeAA(0, x, y, w, h, kPicX, 0, kPicW, kScreenH, sharpArg, true)) {
            if (sharpArg <= 0.0f || !vgx::backend::PresentSharpened(0, x, y, w, h, kPicX, 0, kPicW, kScreenH, sharpArg, true))
                BlitRect(src, x, y, w, h, kPicX, 0, kPicW, kScreenH);
        }
    }
}

// The back end's present hook (vgx_cmd.h): called at every display copy with the EFB framebuffer still bound.
// vitaGL's precomputed draws (GXV_VGL_PRECOMP): a failed record init or draw falls back silently, so a bad precomp (garbage geometry, Galaxy
// audit VGL-3/VGL-8) would leave no trace in a player's log.  Every 600 pictures (~10 s), a boot-level line when either error count moved.
void LogPrecompErrors() {
    if (!vglGetPrecompDirectStats) return;
    static uint32_t lastInit = 0, lastDraw = 0;
    uint32_t st[8] = {0, 0, 0, 0, 0, 0, 0, 0};
    vglGetPrecompDirectStats(st);
    if (st[6] == lastInit && st[7] == lastDraw) return;
    melee_vita_log_boot("[vgx-vita] precomp: init errors %u (+%u), draw errors %u (+%u); draws %u, records %u, fallbacks %u, evictions %u",
                        static_cast<unsigned>(st[6]), static_cast<unsigned>(st[6] - lastInit), static_cast<unsigned>(st[7]),
                        static_cast<unsigned>(st[7] - lastDraw), static_cast<unsigned>(st[0]), static_cast<unsigned>(st[1]),
                        static_cast<unsigned>(st[2]), static_cast<unsigned>(st[4]));
    lastInit = st[6];
    lastDraw = st[7];
}

long EnvL(const char* name, long def, long lo, long hi);

// ---- Mid-session shader-compile progress overlay on the vitaGL render thread (mirrors Galaxy's playprogress) ------------------------
// Renders the exact same crisp bootui_compose() backdrop + SDF capsule bar via SetPicture/DrawPicture/vglSwapBuffers right on the
// vitaGL render thread so mid-session shader compiles (e.g. Adventure Mode) never fight sceDisplaySetFrameBuf or flash black.
namespace playprogress {
uint32_t* g_frame = nullptr;
bool g_failed = false;
bool g_lit = false;
bool g_fullValid = false;
bool g_glPresentingNoted = false;
uint64_t g_firstUs = 0, g_lastUs = 0;
uint32_t g_done = 0, g_total = 0;

uint64_t NowUs() { return static_cast<uint64_t>(sceKernelGetProcessTimeWide()); }

GLboolean DialogSwapMode() {
    const bool imeOn = hd_ime_swap_mode() != 0;
    const bool radioOn = (np_vita_radio_dialog_active && np_vita_radio_dialog_active());
    return (imeOn || radioOn) ? GL_TRUE : GL_FALSE;
}

void NoteGlPresenting() {
    if (!g_glPresentingNoted) {
        g_glPresentingNoted = true;
        bootui_ctl_set_gl_presenting(1);
    }
}

bool Enabled() {
    static int cached = -1;
    if (cached < 0) cached = EnvL("GXV_PROGRESS_BRANDED", 1, 0, 1) != 0 ? 1 : 0;
    return cached != 0 && !g_failed;
}

bool Ready() {
    if (melee_bootui_refresh_backdrop) melee_bootui_refresh_backdrop();
    if (g_frame) return true;
    g_frame = static_cast<uint32_t*>(std::malloc(static_cast<size_t>(kScreenW) * kScreenH * 4u));
    if (!g_frame) { g_failed = true; return false; }
    g_fullValid = false;
    return true;
}

void Draw(uint32_t done, uint32_t total, float fade) {
    BootUiModel m;
    std::memset(&m, 0, sizeof m);
    m.mode = 0;
    const uint64_t now = NowUs();
    m.t = now >= g_firstUs ? static_cast<double>(now - g_firstUs) / 1e6 : 0.0;
    m.progress = total ? static_cast<float>(done < total ? done : total) / static_cast<float>(total) : -1.f;
    m.label = "Preparing graphics...";
    m.hint = (m.t >= 90.0) ? 1 : 0;
    int fadeByte = static_cast<int>(fade * 255.0f + 0.5f);
    if (fadeByte < 0) fadeByte = 0;
    if (fadeByte > 255) fadeByte = 255;
    m.fade = fadeByte;
    if (g_fullValid && m.fade == 0) {
        bootui_compose_bar(g_frame, &m, nullptr, nullptr);
    } else {
        bootui_compose(g_frame, &m);
        g_fullValid = (m.fade == 0);
    }
    if (!vgx::backend::SetPicture(g_frame, kScreenW, kScreenH) || !vgx::backend::DrawPicture()) return;
    vglSwapBuffers(DialogSwapMode());
    g_swaps.fetch_add(1, std::memory_order_relaxed);
    g_lagLastSwapVc = static_cast<uint32_t>(sceDisplayGetVcount());
    NoteGlPresenting();
    bootui_ctl_note_progress_frame();
    melee_keep_awake_note_frame();
    g_lastUs = NowUs();
    g_lit = true;
}

void Show(uint32_t done, uint32_t total) {
    if (melee_bootui_owned() || melee_pace_display_stalled()) return;
    if (!Enabled() || !Ready()) return;
    g_done = done;
    g_total = total;
    const uint64_t now = NowUs();
    if (!g_lit) {
        if (melee_bootui_gl_progress_active) melee_bootui_gl_progress_active(1);
        g_firstUs = now;
        g_fullValid = false;
        Draw(done, total, 0.75f);
        sceKernelDelayThread(22000u);
        Draw(done, total, 0.50f);
        sceKernelDelayThread(22000u);
        Draw(done, total, 0.25f);
        sceKernelDelayThread(22000u);
        Draw(done, total, 0.0f);
        melee_vita_log_info("[vgx-vita] in-play shader progress: branded screen up (%u of %u units)", done, total);
        return;
    }
    // At most ~8 updates/s so the render thread spends its time compiling shaders.
    if (now - g_lastUs < 120000u) return;
    Draw(done, total, 0.0f);
}

void Leave() {
    if (!g_lit) return;
    if (melee_bootui_owned() || melee_pace_display_stalled()) {
        g_lit = false;
        g_fullValid = false;
        if (melee_bootui_gl_progress_active) melee_bootui_gl_progress_active(0);
        return;
    }
    if (g_total) Draw(g_total, g_total, 0.0f);
    const uint64_t now = NowUs();
    const uint64_t until1 = g_firstUs + 700000u, until2 = g_lastUs + 300000u;
    const uint64_t until = until1 > until2 ? until1 : until2;
    if (until > now && until - now < 1500000u) {
        sceKernelDelayThread(static_cast<SceUInt>(until - now));
        bootui_ctl_note_progress_frame();
    }
    for (int i = 1; i <= 4; ++i) {
        Draw(g_total, g_total, 0.25f * static_cast<float>(i));
        sceKernelDelayThread(20000u);
    }
    g_lit = false;
    g_fullValid = false;
    if (melee_bootui_gl_progress_active) melee_bootui_gl_progress_active(0);
    melee_vita_log_info("[vgx-vita] in-play shader progress: faded out cleanly (%u of %u units)", g_done, g_total);
}

void Shutdown() {
    std::free(g_frame);
    g_frame = nullptr;
    g_lit = false;
    g_fullValid = false;
    g_glPresentingNoted = false;
    if (melee_bootui_gl_progress_active) melee_bootui_gl_progress_active(0);
    vgx::backend::ReleasePicture();
}
} // namespace playprogress

void ShowProgressBar(uint32_t done, uint32_t total) {
    if (melee_bootui_owned() || melee_pace_display_stalled()) return;
    if (playprogress::Enabled()) {
        const bool ready = playprogress::Ready();
        vgx::backend::SetProgressHostDraws(ready);
        if (ready) {
            playprogress::Show(done, total);
            return;
        }
    }
    vglSwapBuffers(playprogress::DialogSwapMode());
    g_swaps.fetch_add(1, std::memory_order_relaxed);
    g_lagLastSwapVc = static_cast<uint32_t>(sceDisplayGetVcount());
    playprogress::NoteGlPresenting();
    bootui_ctl_note_progress_frame();
}

bool PresentDisplayCopy(unsigned efb, int x, int y, int w, int h) {
    DrainGraveyard();   // reclaim destroyed overlay GL resources even when early returns drop the present
    const int phase = vgx::backend::PresentPhase(); // GXV_HUD_NATIVE: 0 whole present, 1 picture only (leave FBO 0 bound), 2 swap only
    if (phase == 1) {
        if (melee_bootui_owned() || melee_pace_display_stalled()) return false;
        playprogress::Leave();
        uint32_t tag = 0;
        void* tagPtr = nullptr;
        gxglue_picture_tag(&tag, &tagPtr);
        if ((tag & (kTagOverlay | kTagBlack | kTagHold)) != 0) return false;
        const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
        if (scissor) glDisable(GL_SCISSOR_TEST);
        int px = 0, pw = kScreenW;
        PresentPicture(efb, x, y, w, h, (tag & kTagWide) != 0, px, pw);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
        vgx::backend::SetHudNativeTarget(0, px, 0, pw, kScreenH, true);
        return true; // display stays bound and scissor is the back end's to set
    }
    static uint64_t presented = 0;
    ++presented;
    {   // (GXV_PREWARM: a picture made before the match's first tick: everything it needed is in place now, and it is not shown)
        uint32_t holdTag = 0;
        gxglue_picture_tag(&holdTag, nullptr);
        if (holdTag & kTagHold) {
            // No swap: what is on the panel stays.  The GPU finishes the picture here, so two prewarm pictures never stand in one frame's parameter memory and the
            // match's first picture finds the GPU free.  (Stream data past the frame's pool slice takes vitaGL's own temporary buffers: vgl_reserve_data_pool.)
            vglSubmitWithoutSwap();
            return true;
        }
    }
    if (melee_bootui_present_filter()) return true;   // the loading screen owns the display (boot, a long load): the game's pictures wait behind it
    // The panel is off or the system stopped scanning (the refresh count has not moved for two refresh times): nothing can be shown and the
    // display queue's callback may not return until it scans again, so a swap could block the game.  Drop the picture; the game keeps its speed.
    if (melee_pace_display_stalled()) return true;
    playprogress::Leave();
    melee_keep_awake_note_frame();
    const GLboolean scissor = glIsEnabled(GL_SCISSOR_TEST);
    if (scissor) glDisable(GL_SCISSOR_TEST);
    uint32_t tag = 0;
    void* tagPtr = nullptr;
    gxglue_picture_tag(&tag, &tagPtr);   // what the game thread knew when it finished THIS picture (the game is a frame or two ahead by now)
    Image* overlay = (tag & kTagOverlay) ? static_cast<Image*>(tagPtr) : nullptr;
    const bool black = (tag & kTagBlack) != 0;
    const int full = (tag & kTagFull) ? 1 : 0;
    // Pump common-dialog state (keyboard and Wi-Fi / Ad-Hoc NetCheck) before the present governor so flat 2D menus never drop a swap while a dialog is open.
    if (np_vita_radio_dialog_render) np_vita_radio_dialog_render();
    // hd_ime_swap_mode() runs the keyboard dialog's state every frame (never short-circuited), then the net stack's Wi-Fi / NetCheck dialog is asked.
    const bool imeOn = hd_ime_swap_mode() != 0;   // GL_TRUE while the system keyboard (ime_vita.cpp) is on screen
    const bool radioOn = (np_vita_radio_dialog_active && np_vita_radio_dialog_active());
    if (g_lagMode > 0 && g_lagCallback) {
        // pictures swapped that the panel has not taken yet (a movie frame, a black screen, a GXV_HUD_NATIVE swap-only phase 2, or an active system dialog is never given up)
        // A pause without a swap proves the display drained: whatever the counts say, nothing is waiting (a callback that was missed is forgotten).
        // At 30 FPS (two refreshes per presented frame), draining two queued buffers takes >= 6 vblanks rather than 3.
        const bool hz30 = melee_pace_target_hz() == 30;
        const bool flatMenu = vgx::menu60::g_flatNow.load(std::memory_order_acquire);
        // Mode 2 always drops standing frames; mode 1 (Auto 60 default) actively drops during 30 FPS or flat 2D menus
        // so triple-buffered display queues never add +33..67 ms of standing input lag there.
        const bool activeDrop = (g_lagMode >= 2) || (g_lagMode == 1 && (hz30 || flatMenu));
        const bool canDrop = activeDrop && !overlay && !black && phase != 2 && !imeOn && !radioOn;
        const int32_t drainVblanks = hz30 ? 6 : 3;
        const uint32_t vcNow = static_cast<uint32_t>(sceDisplayGetVcount());
        if (g_swaps.load(std::memory_order_relaxed) != 0 && static_cast<int32_t>(vcNow - g_lagLastSwapVc) >= drainVblanks) {
            g_taken.store(g_swaps.load(std::memory_order_relaxed), std::memory_order_relaxed);
            g_lag.ghost = 0;
        }
        const int32_t waiting = static_cast<int32_t>(g_swaps.load(std::memory_order_relaxed) - g_taken.load(std::memory_order_relaxed));
        const uint32_t pending = waiting > 0 ? static_cast<uint32_t>(waiting) : 0u;
        const uint32_t clampedPending = pending < 8u ? pending : 8u;
        bool doDrop = false;
        if (!activeDrop) {
            // Observe-only (60 FPS 3D matches under mode 1): never mutate drops_run or ghost so returning to menus/30 Hz cannot inherit poisoned ghost.
            g_lag.drops_run = 0;
            const uint32_t standing = g_lag.want_drop;
            (void)melee_lag_should_drop(&g_lag, clampedPending, 0);
            if (!standing && g_lag.want_drop) ++g_lagStanding;
            if (g_lag.want_drop && !overlay && !black && phase != 2 && !imeOn && !radioOn) {
                ++g_lagWould;
                g_lag.want_drop = 0;
            }
        } else {
            const uint32_t standing = g_lag.want_drop;
            doDrop = melee_lag_should_drop(&g_lag, clampedPending, canDrop ? 1 : 0) != 0;
            if (!standing && g_lag.want_drop) ++g_lagStanding;
        }
        if (++g_lagPresents % 1200u == 0)
            melee_vita_log_info("[LAG] mode %d: %u pictures, swaps that found one waiting (max %u), standing queues %u, given up %u, would give up %u", g_lagMode, g_lagPresents,
                                g_lag.max_pending, g_lagStanding, g_lag.dropped, g_lagWould);
        if (doDrop) {
            glBindFramebuffer(GL_FRAMEBUFFER, efb);
            if (scissor) glEnable(GL_SCISSOR_TEST);
            return true;   // drawn, not shown: the queue in front of the panel is one picture shorter
        }
    }
    if (overlay) {
        LazyLwLockGuard lock(g_imgMutex, "vgx_img");
        Image* o = overlay;
        if (!o->tex) {
            glGenTextures(1, &o->tex);
            glBindTexture(GL_TEXTURE_2D, o->tex);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, static_cast<GLsizei>(o->pub.width), static_cast<GLsizei>(o->pub.height), 0, GL_RGBA, GL_UNSIGNED_BYTE, o->pub.pixels);
            glGenFramebuffers(1, &o->fbo);
            glBindFramebuffer(GL_FRAMEBUFFER, o->fbo);
            glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, o->tex, 0);
        } else {
            glBindTexture(GL_TEXTURE_2D, o->tex);
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, static_cast<GLsizei>(o->pub.width), static_cast<GLsizei>(o->pub.height), GL_RGBA, GL_UNSIGNED_BYTE, o->pub.pixels);
        }
    }
    bool directFlip = false, directOffered = false;
    if (phase == 0) {
        if (overlay || black) {
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            if (vglSetNextSceneDepthModes) vglSetNextSceneDepthModes(GL_FALSE, GL_FALSE);
            glClearColor(0.f, 0.f, 0.f, 1.f);
            glClear(GL_COLOR_BUFFER_BIT);
            if (overlay) {
                const int srcW = static_cast<int>(overlay->pub.width), srcH = static_cast<int>(overlay->pub.height);
                int sx = 0, sy = 0, sw = srcW, sh = srcH;
                int dw = kScreenW, dh = kScreenH, dx = 0, dy = 0;
                if (!full) {   // keep the movie's aspect: pillarbox
                    dw = static_cast<int>(static_cast<uint64_t>(kScreenH) * overlay->pub.width / overlay->pub.height);
                    if (dw > kScreenW) dw = kScreenW;
                    dx = (kScreenW - dw) / 2;
                } else if (srcW > 0 && srcH > 0) {
                    // Clean 16:9 cover crop (zero black bars, zero horizontal stretching) when a narrower (e.g. 4:3) movie fills 960x544.
                    // Native 960x544 (or wider) overlays keep srcAspect >= dstAspect - 0.02f and draw 1:1 untouched.
                    const float srcAspect = static_cast<float>(srcW) / static_cast<float>(srcH);
                    const float dstAspect = static_cast<float>(kScreenW) / static_cast<float>(kScreenH);
                    if (srcAspect < dstAspect - 0.02f) {
                        const float visibleHFrac = srcAspect / dstAspect;
                        const float vPad = 0.5f * (1.0f - visibleHFrac);
                        sy = static_cast<int>(vPad * static_cast<float>(srcH) + 0.5f);
                        if (sy < 0) sy = 0;
                        sh = srcH - 2 * sy;
                        if (sh < 1) { sy = 0; sh = srcH; }
                    }
                }
                BlitRect(overlay->fbo, sx, sy, sw, sh, dx, dy, dw, dh);
            }
        } else {
            const bool wide = (tag & kTagWide) != 0;
            constexpr int kPicW = (kScreenH * 73 + 30) / 60, kPicX = (kScreenW - kPicW) / 2;
            if (vgx::backend::DirectDisplayMode() == 1 && vglSetNextFlip != nullptr && !imeOn && !radioOn) {
                const int dx0 = wide ? 0 : kPicX, dx1 = wide ? kScreenW : (kPicX + kPicW);
                const unsigned id = vgx::backend::DirectDisplayOffer(x, y, w, h, dx0, dx1, kScreenW, kScreenH, true);
                directOffered = id != 0;
                directFlip = directOffered && vglSetNextFlip(id) != 0;
            }
            if (!directFlip) {
                int px = 0, pw = kScreenW;
                PresentPicture(efb, x, y, w, h, wide, px, pw);
            }
        }
    }
    vglSwapBuffers((imeOn || radioOn) ? GL_TRUE : GL_FALSE);
    playprogress::NoteGlPresenting();
    if (((g_swaps.fetch_add(1, std::memory_order_relaxed) + 1) % 600u) == 0) LogPrecompErrors();
    vgx::prewarm::BeSwapped();   // (MELEE_HITCH)
    g_lagLastSwapVc = static_cast<uint32_t>(sceDisplayGetVcount());
    if (directOffered) vgx::backend::DirectDisplayResult(directFlip, directFlip ? vgx::dd::kDirect : vgx::dd::kRefused);
    vgx::backend::AutoQualitySwapped();
    glBindFramebuffer(GL_FRAMEBUFFER, efb);
    if (scissor) glEnable(GL_SCISSOR_TEST);
    return true;
}

// ---- vitaGL start-up -----------------------------------------------------------------------------------------------------------------
bool g_started = false;

long EnvL(const char* name, long def, long lo, long hi) {
    const char* e = std::getenv(name);
    if (!e || !*e) return def;
    long v = std::atol(e);
    return v < lo ? lo : (v > hi ? hi : v);
}

// One log line with what the system has left and what newlib's heap (the 160 MiB _newlib_heap_size_user) holds: the numbers for the memory budget.
void LogMemory(const char* when) {
    SceKernelFreeMemorySizeInfo f;
    std::memset(&f, 0, sizeof f);
    f.size = sizeof f;
    sceKernelGetFreeMemorySize(&f);
    const struct mallinfo mi = mallinfo();
    melee_vita_log_boot("[vgx-vita] memory %s: free user %u KiB, cdram %u KiB, phycont %u KiB; newlib heap: arena %u KiB, in use %u KiB, free %u KiB",
                        when, static_cast<unsigned>(f.size_user / 1024), static_cast<unsigned>(f.size_cdram / 1024), static_cast<unsigned>(f.size_phycont / 1024),
                        static_cast<unsigned>(mi.arena / 1024), static_cast<unsigned>(mi.uordblks / 1024), static_cast<unsigned>(mi.fordblks / 1024));
}

void (*g_kuFlush)(const void*, SceSize) = nullptr;   // set by the kubridge probe only when kubridge answered

bool StartVitaGl() {
    if (g_started) return true;
    LogMemory("before vitaGL");
    SceKernelFreeMemorySizeInfo fr;
    std::memset(&fr, 0, sizeof fr);
    fr.size = sizeof fr;
    sceKernelGetFreeMemorySize(&fr);
    // Stream-buffer strategy, decided before vitaGL's pools are sized (Galaxy StartGl).  The shipped libvitaGL.a is built with HAVE_SCRATCH_MEMORY and both
    // vgl_dynamic_wants_scratch and vgl_stream_wants_scratch default to 1: GL_DYNAMIC_DRAW and GL_STREAM_DRAW buffers then live in the per-picture
    // circular pool and are overwritten two to three pictures later - wrong for any buffer that must outlive the picture (GXV_STATIC_USAGE=dynamic gives vgx's
    // static display-list buffers that hint).  So: dynamic never uses it; stream uses it only through a cached arena (cacheable memory written fast on the
    // A9, one kuKernelFlushCaches per scene), which needs kubridge.skprx (probed: its stubs answer -1 without it).
    // GXV_GXM_DIRECT=1 by default (becut; config.txt wins, 0 = the ordinary GL path).  The vgx back end reads it at the first draw.  Each scene draw is then ONE
    // vglDrawElementsDirect call (tools/vitagl patch 0013, in the linked libvitaGL.a) instead of SetLayout's glBindBuffer / glEnableVertexAttribArray /
    // up to fourteen glVertexAttribPointer calls and a vertex-program lookup keyed on the whole attribute set, and a draw's first-vertex offset is a parameter
    // of that call.  This build compiles vgx with GXV_ABSIDX_DEFAULT=0 (draw indices relative to the draw's own first vertex, a byte offset per draw), which on
    // the ordinary path made SetLayout re-point every attribute at (almost) every draw and kept GXV_BE_MERGE's draws apart; the direct call is what that profile
    // was meant to run with (Galaxy 3.1.2 ships it: GXV_GXM_DIRECT=1).  Host pictures cannot show it (no vitaGL there): see reports/p1-becut.md.
    setenv("GXV_GXM_DIRECT", "1", 0);
    setenv("GXV_TEX_SWIZZLE", "1", 0);
    long streamCached = 1, streamCachedKib = 1024;
    streamCached = EnvL("GXV_VGL_STREAM_CACHED", streamCached, 0, 1);
    streamCachedKib = EnvL("GXV_VGL_STREAM_CACHED_KIB", streamCachedKib, 256, 8192);
    // The two ku* calls are made ONLY when GXV_KUBRIDGE (default 1) allows it; GXV_KUBRIDGE=0 is the "no kubridge.skprx" path with no ku* call at all
    // (a way to test it without touching the tai config).  The function pointers go through an empty asm so that the compiler cannot fold the
    // null tests (the references are strong now, -Waddress): a stub that the loader left unresolved would still be seen as null here.
    // A weak import whose module is missing answers an error (Galaxy's probe relies on the same; <= 0 means absent).  An import that an older
    // kubridge left unlinked answers -1 through kubridge_guard.cpp (the call below is __wrap_kuPowerGetSysClockFrequency in the link).
    // GXV_VGL_STREAM_CACHED=0 needs no kubridge at all here: no ku* call then (Galaxy 3.1.3), the probe is skipped.
    const bool kuAllowed = EnvL("GXV_KUBRIDGE", 1, 0, 1) != 0 && streamCached != 0;
    void (*kuFlushP)(const void*, SceSize) = &kuKernelFlushCaches;
    int (*kuClockP)(void) = &kuPowerGetSysClockFrequency;
    __asm__ volatile("" : "+r"(kuFlushP), "+r"(kuClockP));
    const int kuClock = (kuAllowed && kuClockP != nullptr) ? kuClockP() : -2;
    const bool kubridgeReady = kuAllowed && kuFlushP != nullptr && kuClock > 0;
    g_kuFlush = kubridgeReady ? kuFlushP : nullptr;
    if (vglSetAllowKubridgeFlush && (!kuAllowed || !kubridgeReady)) {
        vglSetAllowKubridgeFlush(GL_FALSE);
    }
    melee_vita_log_boot("[vgx-vita] kubridge probe (GXV_KUBRIDGE=%d): kuKernelFlushCaches %s, kuPowerGetSysClockFrequency %s -> %d",
                        kuAllowed ? 1 : 0, kuFlushP != nullptr ? "linked" : "missing", kuClockP != nullptr ? "linked" : "missing", kuClock);
    const bool useCachedStream = streamCached && vglSetupCachedStream && kubridgeReady;
    const long scratchStream = EnvL("GXV_VITA_SCRATCH", useCachedStream ? 1 : 0, 0, 1);
    // vitaGL's default circular pool is 32 MiB of VGL_MEM_RAM, mostly unused when the stream buffers come from the cached arena or ordinary allocations;
    // Galaxy ships 6 MiB (a 2 MiB slice per display buffer) because its picture's vertex data goes to the cached arena.  Melee HD's first console match (hd-link-10,
    // the library's default of stream data in the pool, 6 MiB) logged "Circular pool overrun on frame N (Total of ~584 KB)" on EVERY frame: a picture needs about
    // 2.6 MiB of the pool, over the 2 MiB slice.  So 12 MiB (a 4 MiB slice per display buffer; GXV_VITA_CIRCULAR_MIB) unless the stream is driven from the pool
    // itself (16, as Galaxy).  Watch "Circular pool overrun" in the log (rate-limited by msc_vgl_printf: the first three, then every 600th).
    const bool circularDrivesStream = scratchStream != 0 && !useCachedStream;
    const long circularMib = EnvL("GXV_VITA_CIRCULAR_MIB", (circularDrivesStream || !useCachedStream) ? 16 : 12, 2, 64);
    if (vglSetCircularPoolSize) vglSetCircularPoolSize(static_cast<uint32_t>(circularMib) * 1024u * 1024u);
    else melee_vita_log_info("[vgx-vita] vglSetCircularPoolSize missing in this vitaGL: the default circular pool stays");

    // vitaGL's general pool: free main memory minus a reserve for the system, capped (Galaxy: 48 MiB, reserve 40).
    // Without the cached stream arena (no kubridge, an older kubridge through kubridge_guard.cpp, GXV_KUBRIDGE=0 or GXV_VGL_STREAM_CACHED=0) the
    // stream buffers are ordinary allocations from this pool, so it gets 64 MiB as Galaxy 3.1.3 keeps for that path (3.0.4's proven size; Melee's
    // budget: ~127 MiB user memory free after vitaGL with 48, so 16 more still leave the 40 MiB reserve), and the circular pool 16 MiB (above).
    // Safe Start (GXV_KUBRIDGE=0 + GXV_VGL_STREAM_CACHED=0) boots with exactly these sizes.
    // MELEE_VGL_RAM_MIB / MELEE_VGL_RAM_RESERVE_MIB are this port's names (Galaxy: GXV_VITA_VGL_RAM_MIB / GXV_VITA_RAM_RESERVE_MIB, also read).
    const long ramLimitMib = EnvL("GXV_VITA_VGL_RAM_MIB", EnvL("MELEE_VGL_RAM_MIB", (circularDrivesStream || !useCachedStream) ? 64 : 48, 16, 192), 16, 192),
               reserveMib = EnvL("GXV_VITA_RAM_RESERVE_MIB", EnvL("MELEE_VGL_RAM_RESERVE_MIB", 40, 4, 200), 4, 200);
    int64_t ram = static_cast<int64_t>(fr.size_user) - reserveMib * 1024 * 1024;
    if (ram > ramLimitMib * 1024 * 1024) ram = ramLimitMib * 1024 * 1024;
    if (ram < 16ll * 1024 * 1024) ram = 16ll * 1024 * 1024;
    // video memory: what is free minus what sceGxm takes for itself (16 MiB parameter buffer + 2), minus what the hardware JPEG decoder takes when a movie
    // starts: jpeg_hw.c allocates its probe block (512 KiB) and its decode block (JPEG stream + YUV + coefficient buffers) from CDRAM
    // (SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW), after vitaGL has taken every other byte of it, and the 2 MiB spare above is thin for that.  So the decoder's
    // share is left out of vitaGL's request (GXV_THPHW_CDRAM_MIB, default 4, 0 = as before; GXV_VITA_CDRAM_RESERVE_MIB = Galaxy's name for the whole reserve).
    // MELEE_THPHW_CDRAM_MIB_DEFAULT: 0 once the decoder's buffers are confirmed in phycont on hardware ("[THP] hardware JPEG decoder: buffers in
    // phycont"); +4 MiB of video memory for vitaGL then.  One-line flip here, or HD_EXTRA=-DMELEE_THPHW_CDRAM_MIB_DEFAULT=0 for a test build.
#ifndef MELEE_THPHW_CDRAM_MIB_DEFAULT
#define MELEE_THPHW_CDRAM_MIB_DEFAULT 4
#endif
    const long jpegCdramMib = EnvL("GXV_THPHW_CDRAM_MIB", MELEE_THPHW_CDRAM_MIB_DEFAULT, 0, 32);
    const long cdramReserveMib = EnvL("GXV_VITA_CDRAM_RESERVE_MIB", 18 + jpegCdramMib, 1, 100);
    int64_t cdram = static_cast<int64_t>(fr.size_cdram) - cdramReserveMib * 1024 * 1024;
    cdram &= ~static_cast<int64_t>(256 * 1024 - 1);
    if (cdram < 0) cdram = 0;
    int64_t phycont = fr.size_phycont > 0 ? fr.size_phycont : 0;
    // The hardware JPEG decoder (opening movie) wants physically contiguous memory of its own: leave 8 MiB out of vitaGL's request.
    const int64_t keep = EnvL("GXV_THPHW_PHYCONT_MIB", 8, 0, 64) * 1024ll * 1024ll;
    phycont = phycont > keep ? phycont - keep : 0;
    const unsigned freeUserKib = static_cast<unsigned>(fr.size_user / 1024u);
    const unsigned needUserKib = static_cast<unsigned>((reserveMib + ramLimitMib) * 1024);
    const char* const shortNote = freeUserKib < needUserKib ? " - SHORT: less than 40 MiB reserve plus pool, the pool is cut" : "";
    melee_vita_log_boot("[vgx-vita] vitaGL pools requested: ram %u KiB, cdram %u KiB, phycont %u KiB (free: user %u KiB, cdram %u KiB, phycont %u KiB), circular pool %ld MiB, stream: %s%s",
                        static_cast<unsigned>(ram / 1024), static_cast<unsigned>(cdram / 1024), static_cast<unsigned>(phycont / 1024),
                        freeUserKib, static_cast<unsigned>(fr.size_cdram / 1024), static_cast<unsigned>(fr.size_phycont / 1024),
                        circularMib, useCachedStream && scratchStream ? "cached arena (kuKernelFlushCaches)" : (scratchStream ? "per-picture pool" : "ordinary allocations"),
                        shortNote);

    // vgx compiles vertex and fragment shaders independently and links them in many combinations: fixed varying semantics (Galaxy StartGl).
    melee_vita_log_info("[vgx-vita] start: semantic bindings");
    vglSetSemanticBindingMode(VGL_MODE_GLOBAL);
    static const char* const kTex[8] = {"v_tex0", "v_tex1", "v_tex2", "v_tex3", "v_tex4", "v_tex5", "v_tex6", "v_tex7"};
    for (int i = 0; i < 8; ++i) vglAddSemanticBinding(reinterpret_cast<const GLchar* const*>(kTex[i]), i, VGL_TYPE_TEXCOORD);
    vglAddSemanticBinding(reinterpret_cast<const GLchar* const*>("v_col0"), 8, VGL_TYPE_TEXCOORD);
    vglAddSemanticBinding(reinterpret_cast<const GLchar* const*>("v_col1"), 9, VGL_TYPE_TEXCOORD);
    vglAddSemanticBinding(reinterpret_cast<const GLchar* const*>("v_uv"), 0, VGL_TYPE_TEXCOORD);
    vglAddSemanticBinding(reinterpret_cast<const GLchar* const*>("v_fogc"), 0, VGL_TYPE_FOG);
    if (vgx::FogBindMode() == 2)
        vglAddSemanticBinding(reinterpret_cast<const GLchar* const*>(vgx::FogVaryingName()), vgx::FogBindSlot(), VGL_TYPE_TEXCOORD);

    melee_vita_log_info("[vgx-vita] start: scenes");
    // display: one scene per swap; framebuffer objects: the maximum (the EFB returns after every copy).  Galaxy: GXV_VITA_DISPLAY_SCENES / _FBO_SCENES.
    vglSetupRenderTargetScenesNum(static_cast<uint8_t>(EnvL("GXV_VITA_DISPLAY_SCENES", 1, 1, 8)), static_cast<uint8_t>(EnvL("GXV_VITA_FBO_SCENES", 8, 1, 8)));
    const long patcherMib = EnvL("GXV_VITA_PATCHER_MIB", 8, 1, 16);
    // GXV_VITA_USSE_CDRAM=1 (default 0; console A/B): the shader code pools and the fragment USSE ring in video memory (before vglInit).
    if (EnvL("GXV_VITA_USSE_CDRAM", 0, 0, 1)) {
        if (vglUseVramForUSSE) { vglUseVramForUSSE(GL_TRUE); melee_vita_log_info("[vgx-vita] GXV_VITA_USSE_CDRAM=1: shader code pools and the fragment USSE ring in video memory"); }
        else melee_vita_log_info("[vgx-vita] GXV_VITA_USSE_CDRAM=1 ignored: this vitaGL has no vglUseVramForUSSE");
    }
    {
        // Default flip without config.txt (release builds read no GXV_* keys): HD_EXTRA=-DMELEE_VGL_RING_CDRAM_DEFAULT=0 (Galaxy 3.2 ships 0)
#ifndef MELEE_VGL_RING_CDRAM_DEFAULT
#define MELEE_VGL_RING_CDRAM_DEFAULT 0
#endif
        const long ringCdram = EnvL("GXV_VGL_RING_MEM_CDRAM", MELEE_VGL_RING_CDRAM_DEFAULT, 0, 1);
        if (vglSetUniformRingMem) {
            vglSetUniformRingMem(ringCdram != 0 ? 1 : 0);
            melee_vita_log_boot("[vgx-vita] GXV_VGL_RING_MEM_CDRAM=%ld: vglSetUniformRingMem(%d)", ringCdram, ringCdram != 0 ? 1 : 0);
        } else {
            melee_vita_log_info("[vgx-vita] GXV_VGL_RING_MEM_CDRAM=%ld ignored: this vitaGL has no vglSetUniformRingMem", ringCdram);
        }
    }
    // The vitaGL scene features of Galaxy's host (vgx_host_galaxy_vita.cpp StartGl), each behind Galaxy's own switch and with Galaxy's shipped default.
    // All are weak symbols: a vitaGL without one logs "ignored".
    //  GXV_VGL_MASKKEEP=1 (Galaxy ships 1): a framebuffer-object scene that loads no depth begins with its scissor mask set instead of drawing a full-target
    //    mask quad (the EFB scenes of vgx's depth plan, pass and copy scenes).  GXV_VGL_MASKKEEP_DISPLAY=1 (default 1) does the same for the display's own
    //    scene, but only when that scene was hinted vglSetNextSceneDepthModes(load = GL_FALSE): without the hint it does nothing (patch 0022, gxm.c).
    //  GXV_VGL_LOADFROM / GXV_VGL_VALIDREGION / GXV_COLOR_LOADSKIP: all default to 0 (retail libSceGxm rejects color load-skip
    //    with 0x805B0000 and latches it off after the first frames; wired here for explicit opt-in console A/B only).
    {
        const long maskKeep = EnvL("GXV_VGL_MASKKEEP", 1, 0, 1);
        if (maskKeep && vglSetMaskKeep) {
            vglSetMaskKeep(GL_TRUE);
            const long maskKeepDisplay = EnvL("GXV_VGL_MASKKEEP_DISPLAY", 1, 0, 1);
            if (maskKeepDisplay && vglSetMaskKeepDisplay) vglSetMaskKeepDisplay(GL_TRUE);
            melee_vita_log_info("[vgx-vita] GXV_VGL_MASKKEEP=1 (display %ld): unloaded framebuffer-object scenes start with their scissor mask set", maskKeepDisplay);
        } else if (maskKeep) {
            melee_vita_log_info("[vgx-vita] GXV_VGL_MASKKEEP=1 ignored: this vitaGL has no vglSetMaskKeep");
        }
        const long maskClip = EnvL("GXV_VGL_MASKCLIP", 1, 0, 1);
        if (vglSetMaskClip) {
            vglSetMaskClip(maskClip ? GL_TRUE : GL_FALSE);
            melee_vita_log_info("[vgx-vita] GXV_VGL_MASKCLIP=%ld: scissor-clear quads clipped to previous scissor region", maskClip);
        } else if (maskClip) {
            melee_vita_log_info("[vgx-vita] GXV_VGL_MASKCLIP=1 ignored: this vitaGL has no vglSetMaskClip");
        }
        const long loadFrom = EnvL("GXV_VGL_LOADFROM", 0, 0, 1);
        setenv("GXV_VGL_LOADFROM", loadFrom ? "1" : "0", 0);
        if (loadFrom) {
            if (vglColorLoadFrom) {
                vgx::backend::SetColorLoadHook([](unsigned tex) { return vglColorLoadFrom(static_cast<GLuint>(tex)) == GL_TRUE; });
                melee_vita_log_info("[vgx-vita] GXV_VGL_LOADFROM=1: a swapped EFB colour buffer is loaded by the next EFB scene");
            } else melee_vita_log_info("[vgx-vita] GXV_VGL_LOADFROM=1 ignored: this vitaGL has no vglColorLoadFrom");
        }
        const long skip = EnvL("GXV_COLOR_LOADSKIP", 0, 0, 31);
        if (skip) {
            if (vglColorLoadSkip) {
                vgx::backend::SetColorSkipHook([](bool arm) { return vglColorLoadSkip(arm ? GL_TRUE : GL_FALSE) == GL_TRUE; });
                if ((skip & 16) && vglColorLoadSkipColor)
                    vgx::backend::SetColorSkipColorHook([](bool arm, uint32_t rgba) { return vglColorLoadSkipColor(arm ? GL_TRUE : GL_FALSE, rgba) == GL_TRUE; });
                melee_vita_log_info("[vgx-vita] GXV_COLOR_LOADSKIP=%ld (bits 1 EFB, 2 passes, 4 display, 8 copy scenes, 16 clear colour)%s", skip,
                                    (skip & 16) && !vglColorLoadSkipColor ? " - no vglColorLoadSkipColor: bits 1, 2 off" : "");
            } else melee_vita_log_info("[vgx-vita] GXV_COLOR_LOADSKIP=%ld ignored: this vitaGL has no vglColorLoadSkip", skip);
        }
        if (EnvL("GXV_VGL_VALIDREGION", 0, 0, 1)) {
            if (vglSetNextSceneValidRegion) {
                vgx::backend::SetValidRegionHook([](int, int, int x1, int y1) { return vglSetNextSceneValidRegion(x1, y1) == GL_TRUE; });
                melee_vita_log_info("[vgx-vita] GXV_VGL_VALIDREGION=1: small isolated passes begin with a GXM valid region");
            } else melee_vita_log_info("[vgx-vita] GXV_VGL_VALIDREGION=1 ignored: this vitaGL has no vglSetNextSceneValidRegion");
        }
    }
    vglSetupShaderPatcher(static_cast<unsigned>(patcherMib) * 1024u * 1024u, static_cast<unsigned>((patcherMib + 1) / 2) * 1024u * 1024u,
                          static_cast<unsigned>((patcherMib + 1) / 2) * 1024u * 1024u);
    // vitaGL's collector thread on the helper cores (not the game's core 0)
    melee_vita_log_info("[vgx-vita] start: patcher set; garbage collector");
    // The priority must stay inside the user range (0x40..0xBF absolute): 0x10000100 + 0x40 = 224 made vitaGL's thread creation fail, and
    // vitaGL then ends the process from gc_failure (sceKernelExitProcess(1), no dump) - the first console boot of 13 Dec.  Galaxy uses the default.
    vglSetupGarbageCollector(0x10000100, melee_cores_mask(MELEE_ROLE_HELPER));
    // The game paces itself (VIWaitForRetrace waits on the display's vblank counter): no second wait in the swap.
    vglWaitVblankStart(GL_FALSE);
    // Display buffers: vitaGL's default is three (two pictures may wait for the scan-out: up to two refreshes more input latency when the GPU is the
    // slower side).  config.txt MELEE_VITA_BUFFERS=2 asks for double buffering (the CPU then waits for the GPU at the swap): a tester switch to
    // measure the latency / frame time trade-off on the console; the default stays three until that is measured.
    if (melee_cfg_int("MELEE_VITA_BUFFERS", 3) == 2) vglUseTripleBuffering(GL_FALSE);
    g_lagMode = static_cast<int>(melee_cfg_int("MELEE_LAG_GOV", 1));
    melee_lag_init(&g_lag);
    // the callback is installed whatever MELEE_LAG_GOV says: Frame Rate 30 needs it (pace.c melee_pace_display_gate)
    if (vglSetDisplayCallback) vglSetDisplayCallback(LagDisplayTaken);
    else melee_vita_log_boot("[vgx-vita] this vitaGL has no vglSetDisplayCallback: Frame Rate 30 pictures are not held to every second refresh");
    if (g_lagMode > 0) {
        if (vglSetDisplayCallback) g_lagCallback = true;
        melee_vita_log_info("[LAG] present governor mode %d (MELEE_LAG_GOV 0 off, 1 measure, 2 give up pictures while a queue stands)%s", g_lagMode,
                            g_lagCallback ? "" : ": this vitaGL has no vglSetDisplayCallback, off");
    }
    vglSetupScratchMemory(GL_FALSE, scratchStream ? GL_TRUE : GL_FALSE);   // (circular pool: sized above, before the RAM pool)
    if (useCachedStream && scratchStream) {
        vglSetupCachedStream(static_cast<uint32_t>(streamCachedKib) * 1024u,
                             +[](void* addr, uint32_t size) { if (g_kuFlush) g_kuFlush(addr, static_cast<SceSize>(size)); });
        if (vglSetStreamFlushAtScene) vglSetStreamFlushAtScene(GL_TRUE);
    }
    melee_vita_log_info("[vgx-vita] stream buffers: %s (kubridge %s, GXV_VITA_SCRATCH=%ld, GXV_VGL_STREAM_CACHED=%ld/%ld KiB)",
                        (useCachedStream && scratchStream) ? "cached stream arena" : (scratchStream ? "vitaGL's per-picture pool" : "ordinary allocations"),
                        kubridgeReady ? "ready" : "absent", scratchStream, streamCached, streamCachedKib);
    // fragment-only fast precision, as Galaxy 3.1.2 (GXV_FS_FASTPREC, default 1; the call only stores the compiler's options, it works before or after vglInit)
    melee_vita_log_info("[vgx-vita] start: shader compiler options");
    // (the options are part of the shader pack's ABI: hd_shaderpack.h)
    vglSetupRuntimeShaderCompilerFrag(static_cast<shark_opt>(HD_SHARK_OPT), HD_SHARK_FASTMATH, HD_SHARK_FRAG_FASTPREC, HD_SHARK_FRAG_FASTINT);
    hd_shaderpack_early();   // the card's cache folder, the lazy compiler when a pack is there (before vglInit*)
    // sceGxm context rings and parameter buffer (Galaxy's GXV_VITA_*_KIB, for A/B; 0 = vitaGL's default, which is what ships): a ring that is too
    // small makes sceGxmReserve* / Draw wait for the GPU to drain it (the back end's be-split "reserve" / "draw" columns show it first).
    // Defaults by compile-time define too (release builds read no GXV_* keys): HD_EXTRA=-DMELEE_VITA_PARAM_KIB_DEFAULT=<KiB> etc.
#ifndef MELEE_VITA_PARAM_KIB_DEFAULT
#define MELEE_VITA_PARAM_KIB_DEFAULT 0
#endif
#ifndef MELEE_VITA_VDM_KIB_DEFAULT
#define MELEE_VITA_VDM_KIB_DEFAULT 0
#endif
#ifndef MELEE_VITA_VERTEX_KIB_DEFAULT
#define MELEE_VITA_VERTEX_KIB_DEFAULT 0
#endif
#ifndef MELEE_VITA_FRAGMENT_KIB_DEFAULT
#define MELEE_VITA_FRAGMENT_KIB_DEFAULT 0
#endif
#ifndef MELEE_VITA_USSE_KIB_DEFAULT
#define MELEE_VITA_USSE_KIB_DEFAULT 0
#endif
    {
        const long paramKib = EnvL("GXV_VITA_PARAM_KIB", MELEE_VITA_PARAM_KIB_DEFAULT, 0, 65536), vdmKib = EnvL("GXV_VITA_VDM_KIB", MELEE_VITA_VDM_KIB_DEFAULT, 0, 65536),
                   vertexKib = EnvL("GXV_VITA_VERTEX_KIB", MELEE_VITA_VERTEX_KIB_DEFAULT, 0, 16384),
                   fragmentKib = EnvL("GXV_VITA_FRAGMENT_KIB", MELEE_VITA_FRAGMENT_KIB_DEFAULT, 0, 8192),
                   usseKib = EnvL("GXV_VITA_USSE_KIB", MELEE_VITA_USSE_KIB_DEFAULT, 0, 1024);
        if (paramKib) vglSetParamBufferSize(static_cast<uint32_t>(paramKib) * 1024u);
        if (vdmKib) vglSetVDMBufferSize(static_cast<uint32_t>(vdmKib) * 1024u);
        if (vertexKib) vglSetVertexBufferSize(static_cast<uint32_t>(vertexKib) * 1024u);
        if (fragmentKib) vglSetFragmentBufferSize(static_cast<uint32_t>(fragmentKib) * 1024u);
        if (usseKib) vglSetUSSEBufferSize(static_cast<uint32_t>(usseKib) * 1024u);
        if (paramKib || vdmKib || vertexKib || fragmentKib || usseKib)
            melee_vita_log_boot("[vgx-vita] sceGxm buffers: parameter %ld KiB, VDM %ld, vertex %ld, fragment %ld, USSE %ld (0 = vitaGL's default)", paramKib, vdmKib,
                                vertexKib, fragmentKib, usseKib);
    }
    melee_vita_log_info("[vgx-vita] start: vglInitWithCustomSizes");
    const GLboolean fellBack = vglInitWithCustomSizes(0, kScreenW, kScreenH, static_cast<int>(ram), static_cast<int>(cdram), static_cast<int>(phycont), 0,
                                                       SCE_GXM_MULTISAMPLE_NONE);
    melee_vita_log_boot("[vgx-vita] start: vglInit returned %d (vram %d KiB, ram %d KiB)", static_cast<int>(fellBack),
                        static_cast<int>(vglMemTotal(VGL_MEM_VRAM) / 1024), static_cast<int>(vglMemTotal(VGL_MEM_RAM) / 1024));
    if (fellBack) {
        // vitaGL took a smaller framebuffer than 960x544 (sceDisplayGetMaximumFrameBufResolution said less).  Every size in this file, the EFB
        // scale-out and the boot screen assume 960x544, so going on would draw a wrong-sized picture: stop with the fatal screen instead.
        char msg[160];
        std::snprintf(msg, sizeof msg, "The display could not be set to %dx%d (vitaGL fell back to a smaller mode). Melee HD needs the native 960x544 screen.",
                      kScreenW, kScreenH);
        melee_bootui_fatal(msg);
        return false;
    }
    if (vglMemTotal(VGL_MEM_VRAM) == 0 && vglMemTotal(VGL_MEM_RAM) == 0) {
        melee_bootui_fatal("vitaGL started without any memory pool (out of memory at start-up)");
        return false;
    }
    // vitaGL vp34 / wave7 settings (Galaxy StartGl, "vp34 wins" and "vitaGL wave7"; Galaxy's shipped defaults, each switch as there):
    //   GXV_VGL_FBO_KEEP=1      detaching a framebuffer's colour texture keeps its render target and depth surface (no sceGxmCreateRenderTarget churn)
    //   GXV_VGL_RT_POOL=16/_KIB=8192   render-target pool: slot cap (0 = off) and driver KiB cap
    //   GXV_VGL_WRCOPY=3        write-combining copies into the uncached stream / uniform pools (3 = DMA from 8 KiB, NEON below); _FB=1 the fallback
    //   GXV_VGL_TEXCOPY_DMA=1   DMA engine for contiguous level-0 texture uploads of 8 KiB or more (2 = verify)
    //   GXV_VGL_TILED_RT=1      the framebuffer objects' colour targets in the GPU's tiled layout (0 off, 2 other mode); GXV_VGL_TILED_DEPTH=1 the same for
    //                           offscreen depth that is never sampled
    // vglReserveCompressedMips is armed per multi-level compressed upload by the library itself, so Galaxy leaves it off here too.
    {
        long fboKeep = EnvL("GXV_VGL_FBO_KEEP", 1, 0, 1), rtPool = EnvL("GXV_VGL_RT_POOL", 16, 0, 48), rtPoolKib = EnvL("GXV_VGL_RT_POOL_KIB", 8192, 0, 32768);
        long wrCopy = EnvL("GXV_VGL_WRCOPY", 3, 0, 3), wrCopyFb = EnvL("GXV_VGL_WRCOPY_FB", 1, 0, 1), texDma = EnvL("GXV_VGL_TEXCOPY_DMA", 1, 0, 2);
        long tiledRt = EnvL("GXV_VGL_TILED_RT", 1, 0, 2), tiledDepth = EnvL("GXV_VGL_TILED_DEPTH", 1, 0, 1), precomp = EnvL("GXV_VGL_PRECOMP", 1, 0, 1);
        long stateCache = EnvL("GXV_VGL_STATE_CACHE", 0x3F, 0, 0x3F), lazyClear = EnvL("GXV_VGL_LAZYCLEAR", 1, 0, 1);
        if (vglSetFramebufferDetachKeep) vglSetFramebufferDetachKeep(fboKeep ? GL_TRUE : GL_FALSE);
        if (vglSetRenderTargetPool) vglSetRenderTargetPool(static_cast<uint32_t>(rtPool), static_cast<uint32_t>(rtPoolKib));
        if (vglSetWriteCopyFallback) vglSetWriteCopyFallback(static_cast<int>(wrCopyFb));
        if (vglSetWriteCopy) vglSetWriteCopy(static_cast<int>(wrCopy));
        if (vglSetTextureCopyDma) vglSetTextureCopyDma(static_cast<int>(texDma));
        if (vglSetTiledTargets) vglSetTiledTargets(static_cast<int>(tiledRt));
        if (vglSetTiledOffscreenDepth) vglSetTiledOffscreenDepth(tiledDepth ? GL_TRUE : GL_FALSE);
        if (vglReserveCompressedMips) vglReserveCompressedMips(GL_FALSE);
        if (vglPrecompDirectDraws) vglPrecompDirectDraws(static_cast<int>(precomp), 4096u);
        if (vglSetStateCache) vglSetStateCache(static_cast<uint32_t>(stateCache));
        if (vglSetLazyClear) vglSetLazyClear(lazyClear ? GL_TRUE : GL_FALSE);
        melee_vita_log_info("[vgx-vita] vp34/wave7 vitaGL: fboKeep=%ld(%s) rtPool=%ld/%ldKiB(%s) wrcopy=%ld/fb=%ld(%s) texDma=%ld(%s) tiledRt=%ld(%s) tiledDepth=%ld(%s) precomp=%ld/4096(%s) stateCache=0x%lX(%s) lazyClear=%ld(%s) fsFastPrec=%ld",
                            fboKeep, vglSetFramebufferDetachKeep ? "on" : "absent", rtPool, rtPoolKib, vglSetRenderTargetPool ? "on" : "absent",
                            wrCopy, wrCopyFb, vglSetWriteCopy ? "on" : "absent", texDma, vglSetTextureCopyDma ? "on" : "absent",
                            tiledRt, vglSetTiledTargets ? "on" : "absent", tiledDepth, vglSetTiledOffscreenDepth ? "on" : "absent",
                            precomp, vglPrecompDirectDraws ? "on" : "absent", stateCache, vglSetStateCache ? "on" : "absent",
                            lazyClear, vglSetLazyClear ? "on" : "absent", static_cast<long>(HD_SHARK_FRAG_FASTPREC));
    }
    LogMemory("after vitaGL");
    melee_vita_log_info("[vgx-vita] GL: %s / %s / %s", reinterpret_cast<const char*>(glGetString(GL_VENDOR)), reinterpret_cast<const char*>(glGetString(GL_RENDERER)),
                        reinterpret_cast<const char*>(glGetString(GL_VERSION)));
    hd_shaderpack_late();   // reads the pack; MELEE_SHADERPACK_COMPILE / _MERGE run here (GL context is up, the game has not started)
    glClearColor(0.f, 0.f, 0.f, 1.f);
    for (int i = 0; i < 3; ++i) {   // every buffer of the swap chain starts black (not while the loading screen holds the display: it would flash black over it)
        glClear(GL_COLOR_BUFFER_BIT);
        if (!melee_bootui_owned()) {
            vglSwapBuffers(GL_FALSE);
            g_swaps.fetch_add(1, std::memory_order_relaxed);
        }
    }
    // Texture memory: the cache otherwise only grows (menus, both teams' models, every stage visited) until video memory is gone.  Galaxy keeps 32 MiB of
    // RGBA8-equivalent guest textures (kTextureBudget); the least recently bound go first at a frame's end and a texture bound in the last few frames is never
    // freed, so a working set larger than the budget wins.  GXV_TEXBUDGET=<MiB> (0 = unlimited) is the renderer's own switch and wins over the default.
    if (!std::getenv("GXV_TEXBUDGET")) vgx::SetTextureBudget(32ull * 1024 * 1024);
    // vgx's static display-list buffers (GXV_STATICBUF; only with a display-list cache) take their memory from the pool the usage hint picks: Galaxy gives them
    // GL_DYNAMIC_DRAW (main memory) because the video pool is the scarcer one.  Nothing is created with it while hash_always keeps the cache off.
    setenv("GXV_STATIC_USAGE", "dynamic", 0);
    if (np_vita_radio_dialog_prepare) np_vita_radio_dialog_prepare(true);
    vgx::backend::SetPresentHook(PresentDisplayCopy);
    vgx::backend::SetProgressDisplay(0, kScreenW, kScreenH, ShowProgressBar);
    vgx::backend::SetProgressPolicy(90, 1500);
    vgx::backend::SetProgressHostDraws(playprogress::Enabled());
    vgx::backend::SetHudNativeHost(kScreenW, kScreenH);
    vgx::backend::SetHudNativeDepth(true);
    g_started = true;
    return true;
}

} // namespace

// ---- thread placement (vita_cores.h: one table for every thread of the platform) ------------------------------------------------------
// The threaded pipeline's front end (role 0) and back end (role 1), and vgx's finishing thread, place themselves first thing.  A role that the table lets
// onto the fourth core (CapUnlocker, proven: melee_cores_place_self, the core-3 policy of vita_cores.cpp) goes there; otherwise it gets its user core.
void PlaceRole(MeleeRole role, const char* what) {
    int mask = melee_cores_place_self(role);
    const bool core3 = mask != 0;
    int rc = 0;
    if (!mask) {
        mask = melee_cores_mask(role);
        rc = sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), mask);
    }
    if (role != MELEE_ROLE_VGX_FINISH) {   // (the finisher's priority is set by PlaceFinisher)
        if (const int ov = melee_cores_priority_override(role)) sceKernelChangeThreadPriority(0, ov);   // config.txt prio_vgx_front / prio_vgx_back (test builds)
    }
    melee_vita_log_info("[vgx-vita] %s thread: affinity 0x%05X%s%s, priority 0x%X", what, static_cast<unsigned>(mask), core3 ? " (the fourth core)" : "", rc < 0 ? " (REFUSED)" : "",
                        static_cast<unsigned>(sceKernelGetThreadCurrentPriority()));
}
#ifndef MELEE_VITA_RELEASE
extern "C" void melee_pmu_note_thread(const char* name);   // pmu_stats.c (MELEE_PMU=1: per-thread stall counters)
#endif
void PlaceGxThread(int role) {
    PlaceRole(role == 0 ? MELEE_ROLE_VGX_FRONT : MELEE_ROLE_VGX_BACK, role == 0 ? "vgx front end" : "vgx back end");
#ifndef MELEE_VITA_RELEASE
    melee_pmu_note_thread(role == 0 ? "fe" : "be");
#endif
}
void PlaceFinisher(int /*core*/) {
    PlaceRole(MELEE_ROLE_VGX_FINISH, "vgx finishing");
    // one step above the back end that shares its core (Galaxy 3.1.2 SplitThreadInit): its records are waited for at the end of the picture.
    // config.txt prio_vgx_finish=0xNN (test builds) sets an absolute one instead.
    const int cur = sceKernelGetThreadCurrentPriority();
    const int ov = melee_cores_priority_override(MELEE_ROLE_VGX_FINISH);
    const int want = ov ? ov : cur - 1;
    if (want >= 0x40 && want <= 0xBF) sceKernelChangeThreadPriority(0, want);
    melee_vita_log_info("[vgx-vita] vgx finishing thread: priority 0x%X%s", static_cast<unsigned>(sceKernelGetThreadCurrentPriority()), ov ? " (prio_vgx_finish)" : "");
}

// GXV_FE_TWOCORE's second worker ("B", vgx_twocore_b*.cpp): vgx starts its thread when GXV_FE_TWOCORE=1|2 and asks here for the core.  Config picks it:
//   fe2_core=3 (default)  the fourth core (CapUnlocker, proven), shared with the finisher / skin worker / audio when those asked for it
//   fe2_core=1 | 2        that user core (1 = the back end's, 2 = the front end's "player" core)
// Returns 1 when placed, 0 when the core is not to be had: vgx then leaves the switch off ("the second worker could not have core N").  B runs below every
// thread whose work someone waits for: at least 0xA0 and two steps under the priority it started with (GXV_FE_TWOCORE_PRIO=0xNN sets an absolute one).
std::atomic<int> g_feTwoTid{-1};
int g_feTwoPrio = 0xA0, g_feTwoBoost = 0x8E;
int PlaceFeTwo(int core) {
    const int want = melee_cfg_int("fe2_core", core);
    int mask = 0;
    if (want == 3) {
        mask = melee_cores_place_self(MELEE_ROLE_VGX_FE2);
        if (!mask) { melee_vita_log_info("[vgx-vita] fe2: fe2_core=3 but the fourth core is not available (GXV_CORE3=0 or the probe failed)"); return 0; }
    } else if (want == 1 || want == 2) {
        melee_fpu_thread_init();
        mask = want == 1 ? 0x20000 : 0x40000;
        if (sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), mask) < 0) { melee_vita_log_info("[vgx-vita] fe2: core %d REFUSED", want); return 0; }
    } else {
        melee_vita_log_info("[vgx-vita] fe2: fe2_core=%d is not 1, 2 or 3", want);
        return 0;
    }
    int prio = sceKernelGetThreadCurrentPriority() + 2;
    if (prio < 0xA0) prio = 0xA0;   // (Galaxy's value: below the back end and the finisher, which run at the renderer threads' class)
    if (const char* e = std::getenv("GXV_FE_TWOCORE_PRIO")) if (*e) prio = static_cast<int>(std::strtol(e, nullptr, 0));
    if (prio > 0xBF) prio = 0xBF;
    int rc = 0;
    if (prio >= 0x40) rc = sceKernelChangeThreadPriority(0, prio);
    g_feTwoPrio = sceKernelGetThreadCurrentPriority();
    int boost = 0x8E;   // while the player waits for B's lock (port_vgx2_boost)
    if (const char* e = std::getenv("GXV_FE_TWOCORE_BOOST")) if (*e) boost = static_cast<int>(std::strtol(e, nullptr, 0));
    g_feTwoBoost = boost >= 0x40 && boost <= 0xBF ? boost : g_feTwoPrio;
    g_feTwoTid.store(sceKernelGetThreadId(), std::memory_order_relaxed);
    melee_vita_log_info("[vgx-vita] vgx second front-end worker (B): affinity 0x%05X%s, priority 0x%X%s, raised to 0x%X while the player waits for its lock", static_cast<unsigned>(mask),
                        want == 3 ? " (the fourth core)" : "", static_cast<unsigned>(g_feTwoPrio), rc < 0 ? " (GXV_FE_TWOCORE_PRIO REFUSED)" : "", static_cast<unsigned>(g_feTwoBoost));
    return 1;
}
// (vgx_twocore_impl.h) 1: the player raises B while it waits for the tables' lock B holds (priority inversion on the shared fourth core); 0: B gives the raise back at its next unlock
extern "C" void port_vgx2_boost(int on) {
    const int tid = g_feTwoTid.load(std::memory_order_relaxed);
    if (tid < 0) return;
    if (on) sceKernelChangeThreadPriority(tid, g_feTwoBoost);
    else sceKernelChangeThreadPriority(0, g_feTwoPrio);
}

// GXV_FEPROF=1|2 (vgx_feprof.h): the sampler thread wakes every ~100 us and reads two words; it goes on the fourth core when that is proven (the role of B), else on the
// helper cores, where its wake-ups cost the front end and the back end a context switch now and then.  Priority: the helpers'.
extern "C" void port_feprof_sampler_place(void) {
    int mask = melee_cores_place_self(MELEE_ROLE_VGX_FE2);
    const bool core3 = mask != 0;
    int rc = 0;
    if (!mask) { mask = melee_cores_mask(MELEE_ROLE_HELPER); rc = sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), mask); }
    // fecut: the thread is created at the default user priority (0x9F is what the console log of build 23 showed for it) and nothing lowered it, so a 10 kHz sleeper
    // (sceKernelDelayThread(100) = a timer interrupt and a switch every 100 us) competed with the threads that share its core, and the game hung at match start with
    // GXV_FEPROF=2.  It now sits at the lowest priority a thread can have here (it only counts; a late sample costs nothing) and wakes at 5 kHz unless GXV_FEPROF_US says
    // otherwise (config.txt GXV_FEPROF_US=100 restores the old rate).
    const int cur = sceKernelGetThreadCurrentPriority();
    int prc = 0;
    if (cur >= 0x40 && cur < 0xBF) prc = sceKernelChangeThreadPriority(0, 0xBF);
    if (!std::getenv("GXV_FEPROF_US")) setenv("GXV_FEPROF_US", "200", 0);
    melee_vita_log_info("[vgx-vita] GXV_FEPROF sampler thread: affinity 0x%05X%s%s, priority 0x%X -> 0x%X%s", static_cast<unsigned>(mask), core3 ? " (the fourth core)" : "", rc < 0 ? " (REFUSED)" : "",
                        static_cast<unsigned>(cur), static_cast<unsigned>(sceKernelGetThreadCurrentPriority()), prc < 0 ? " (REFUSED)" : "");
}

// vgx_host_egl.cpp's counterpart: gxglue_init asks for the context on the calling (GX) thread.
namespace vgx::host {
bool CreateContext() { return StartVitaGl(); }
} // namespace vgx::host

// ---- the renderer link point -----------------------------------------------------------------------------------------------------------
extern "C" int melee_hd_renderer_init(void) {
    melee_options_gfx_env();
    gxglue_config c;
    std::memset(&c, 0, sizeof c);
    int rw = kScreenW, rh = kScreenH;
    if (const char* rs = std::getenv("GXV_RENDER_SIZE")) {
        int pw = 0, ph = 0;
        if (std::sscanf(rs, "%dx%d", &pw, &ph) == 2 && pw >= 0 && ph >= 0) {
            rw = pw;
            rh = ph;
        }
    } else if (const char* aq = std::getenv("GXV_AUTOQ"); aq && std::atoi(aq) == 1) {
        rw = 0;
        rh = 0;
    }
    c.render_width = rw;
    c.render_height = rh;
    c.efb_width = 640;     // every Melee render mode (GXNtsc480IntDf, gmMainLib_803D4A80) has a 640 x 480 EFB; the host harness uses the same
    c.efb_height = 480;
    c.auto_regions = 1;    // statics of the program (display lists, arrays in .data) get a 1 MiB window on first use; MEM1 is registered up front
    // 1: content-hash textures / lists on every use (exact, slow); 0: write-tracked through melee_hd_renderer_notify_write (DVD / ARQ / heap
    // free / archive parse / DC*Range): vgx's display-list cache, static VBOs, draw replay and texture generations work.  Default 1 until tested.
    c.hash_always = melee_cfg_int("MELEE_GX_HASH_ALWAYS", 0) != 0;
    c.headless = 0;
    gxglue_set_thread_init(&PlaceGxThread);
    gxglue_set_game_thread_check(&melee_vita_os_on_game_thread);
    gxglue_set_copy_hook(&CopyHook);
    vgx::split::SetThreadInit(&PlaceFinisher);
    vgx::two::SetThreadInit(&PlaceFeTwo);
    const int rc = gxglue_init(&c);
    if (rc != 0) {
        melee_vita_log_info("[vgx-vita] gxglue_init failed: %d", rc);
        return -1;
    }
    if (gxglue_threaded())
        melee_vita_log_info("[vgx-vita] renderer up: game thread -> vgx front end (core 2) -> vgx back end (core 1), %dx%d, hash_always=%d (MELEE_VGX_THREADS=0 runs them inline)", c.render_width, c.render_height, c.hash_always);
    else
        melee_vita_log_info("[vgx-vita] renderer up: vgx front end + back end inline on the game thread, %dx%d, hash_always=%d", c.render_width, c.render_height, c.hash_always);
    return 0;
}

extern "C" void melee_hd_renderer_shutdown(void) { playprogress::Shutdown(); hd_shaderpack_log_summary(); gxglue_shutdown(); }

extern "C" void melee_hd_renderer_deliver_irqs(void) { gxglue_deliver(); }

extern "C" void melee_hd_renderer_register_memory(void* base, uint32_t size) {
    const uint32_t phys = gxglue_add_region(base, size);
    melee_vita_log_info("[vgx-vita] GX region %p + 0x%X -> logical 0x%08X", base, static_cast<unsigned>(size), static_cast<unsigned>(phys));
}

extern "C" void melee_hd_renderer_notify_write(const void* p, size_t n) { gxglue_notify_write(p, n); }

extern "C" void melee_hd_renderer_textures_dirty(void) { gxglue_invalidate_all(); }

extern "C" MeleeVideoImage* melee_hd_video_image_create(uint32_t width, uint32_t height) {
    Image* i = new Image();
    i->pub.width = width;
    i->pub.height = height;
    i->pub.stride = width * 4u;
    i->pub.pixels = ::memalign(64, (static_cast<size_t>(i->pub.stride) * height + 63u) & ~static_cast<size_t>(63));
    if (!i->pub.pixels) { delete i; return nullptr; }
    std::memset(i->pub.pixels, 0, static_cast<size_t>(i->pub.stride) * height);
    i->pub.renderer_handle = i;
    return &i->pub;
}

extern "C" void melee_hd_video_image_destroy(MeleeVideoImage* image) {
    if (!image) return;
    Image* i = static_cast<Image*>(image->renderer_handle);
    if (gxglue_threaded()) gxglue_drain();   // (a picture still queued may carry this image: the back end must be done with it)
    bool freeNow = false;
    {
        LazyLwLockGuard lock(g_imgMutex, "vgx_img");
        if (g_overlay == i) g_overlay = nullptr;
        if (!i->tex && !i->fbo) {
            freeNow = true;
        } else if (g_graveN < 16) {
            g_graveyard[g_graveN++] = i;   // the GL objects (if any) are freed on the presenting thread
        }
    }
    if (freeNow) {
        std::free(i->pub.pixels);
        delete i;
    }
}

extern "C" void melee_hd_video_overlay_show(const MeleeVideoImage* image, int force_full_width) {
    LazyLwLockGuard lock(g_imgMutex, "vgx_img");
    g_overlay = image ? static_cast<Image*>(image->renderer_handle) : nullptr;
    g_overlayBlack = image == nullptr;
    g_overlayFull = force_full_width;
    if (image) melee_keep_awake_note_movie();   // keep-awake: a movie picture is on screen (vita_keep_awake.h)
}

// The decoder reuses an image's pixels after this: every picture the game wrote has been parsed and drawn, so the back end has uploaded them all.
extern "C" void melee_hd_video_wait_idle(void) { if (gxglue_threaded()) gxglue_drain(); }

// Fast steady clock resume notification for clocks.c (forces the next port::SteadyNow() to reseed from sceKernelGetProcessTimeWide()).
extern "C" void melee_vita_fastclock_note_resume(void) {
#if defined(__vita__)
    port::NoteSteadyClockResume();
#else
    (void)0;
#endif
}

extern "C" void melee_hd_renderer_notify_free(const void* p, size_t n) { gxglue_notify_free(p, n); }

extern "C" void melee_vgx_clear_flat_menu(void) {
    vgx::menu60::g_flatNow.store(false, std::memory_order_release);
    vgx::menu60::g_resetReq.store(true, std::memory_order_release);
}

// ---- GXV_TEX_SWIZZLE: uncompressed power-of-two textures uploaded in SGX543 Morton-swizzled layout ----
namespace {
struct SpillTexScope {
    uint32_t old = 0;
    SpillTexScope() { if (vglSpillSetKind) old = vglSpillSetKind(1); }
    ~SpillTexScope() { if (vglSpillSetKind) vglSpillSetKind(old); }
};

uint64_t g_swzMade = 0, g_swzBytes = 0, g_swzFallbacks = 0;
bool g_xferPending = false;
bool g_texupLastPending = false;
vgx::texupx::LinPool g_linPool;
vgx::texupx::Census g_texupCensus;
uint64_t g_texupVerifyFails = 0, g_texupVerified = 0;

int UploadSyncMode() {
    static std::atomic<int> mode{-1};
    int v = mode.load(std::memory_order_relaxed);
    if (__builtin_expect(v < 0, 0)) {
        const long e = EnvL("GXV_VITA_UPLOAD_SYNC", 2, 0, 2);
        v = static_cast<int>(e);
        mode.store(v, std::memory_order_relaxed);
    }
    return v;
}

void XferWait() {
    if (g_xferPending) {
        sceGxmTransferFinish();
        g_xferPending = false;
    }
    g_linPool.Flush();
}

const vgx::texupx::Config& TexupCfg() {
    static bool inited = false;
    static vgx::texupx::Config cfg;
    if (__builtin_expect(!inited, 0)) {
        cfg.census = EnvL("GXV_TEXUP_CENSUS", 0, 0, 1) != 0;
        cfg.lazy = EnvL("GXV_TEXUP_LAZYFENCE", 0, 0, 1) != 0 && UploadSyncMode() == 2;
        cfg.scratch = EnvL("GXV_TEXUP_SCRATCH", 1, 0, 1) != 0;
        cfg.verify = EnvL("GXV_TEXUP_VERIFY", 0, 0, 1) != 0;
        const long kib = EnvL("GXV_TEXUP_POOL_KIB", 2048, 64, 16384);
        cfg.poolBytes = static_cast<uint32_t>(kib << 10);
        inited = true;
    }
    return cfg;
}

void* TexupAlloc(uint32_t size) { return vglForceAllocAligned(16, size, GL_FALSE); }
void TexupFree(void* p) { vglFree(p); }
void TexupWaitAll() { XferWait(); }

void TexupVerifyBlock(const vgx::texupx::LinPool::Block& b, const void* lin) {
    uint32_t level = 0, texel = 0;
    ++g_texupVerified;
    if (!vgx::texupx::VerifyChain(b.meta.plan, b.meta.bpp, static_cast<const uint8_t*>(lin), b.meta.swz, &level, &texel)) {
        ++g_texupVerifyFails;
        static bool told = false;
        if (!told) {
            told = true;
            melee_vita_log_info("[vgx-vita] texup31 VERIFY: swizzled chain differs from linear (level %u texel %u, %u levels, bpp %u)",
                                level, texel, b.meta.plan.levels, b.meta.bpp);
        }
    }
}

void TexupInit() {
    static bool done = false;
    if (__builtin_expect(done, 1)) return;
    done = true;
    const vgx::texupx::Config& c = TexupCfg();
    vgx::texupx::Hooks h;
    h.alloc = &TexupAlloc;
    h.free = &TexupFree;
    h.waitAll = &TexupWaitAll;
    g_linPool.Setup(h, c);
    if (c.verify) g_linPool.SetVerify(&TexupVerifyBlock);
}
} // namespace

extern "C" int vgxvita_uploadSyncMode(void) { return UploadSyncMode(); }
extern "C" void vgxvita_xferFence(void) { XferWait(); }
extern "C" int vgxvita_swizzleLeftPending(void) { return g_texupLastPending ? 1 : 0; }
extern "C" void vgxvita_swizzleStats(uint64_t* made, uint64_t* bytes, uint64_t* fallbacks) {
    if (made) *made = g_swzMade;
    if (bytes) *bytes = g_swzBytes;
    if (fallbacks) *fallbacks = g_swzFallbacks;
}
extern "C" unsigned vgxvita_texupCensusLine(char* out, unsigned cap) {
    if (!out || !cap || !TexupCfg().census) return 0;
    vgx::texupx::Stats st = g_linPool.St();
    st.verified = g_texupVerified;
    st.verifyFails = g_texupVerifyFails;
    const int n = vgx::texupx::Line(out, cap, g_texupCensus, &st);
    return n < 0 ? 0u : (static_cast<unsigned>(n) >= cap ? cap - 1 : static_cast<unsigned>(n));
}

extern "C" unsigned vgxvita_uploadSwizzled(int kind, unsigned width, unsigned height, const void* level0, int genMips, int logEach) {
    if (!vglSetupTexture || !vglForceAllocAligned || !vglFree || !level0 || kind < 0 || kind > 5) return 0;
    g_texupLastPending = false;
    TexupInit();
    const vgx::texupx::Config& cfg = TexupCfg();
    uint64_t ph[vgx::texupx::kPhases] = {};
    uint64_t tc = cfg.census ? sceKernelGetProcessTimeWide() : 0;
#define TEXUP_LAP(i) do { if (cfg.census) { const uint64_t tn_ = sceKernelGetProcessTimeWide(); ph[i] += tn_ - tc; tc = tn_; } } while (0)
    if (kind == 5) {
        if (genMips) return 0;
        const vgx::swz::Plan p = vgx::swz::MakePlan(width, height, 1u, false);
        if (!p.levels) return 0;
        uint8_t* swz;
        { SpillTexScope spillTex; swz = static_cast<uint8_t*>(vglForceAllocAligned(16, p.swzBytes, GL_TRUE)); }
        if (!swz) { ++g_swzFallbacks; return 0; }
        TEXUP_LAP(vgx::texupx::kAlloc);
        alignas(16) uint8_t stackBuf[4096];
        std::unique_ptr<uint8_t[]> heapBuf;
        uint8_t* tmp = stackBuf;
        if (p.swzBytes > sizeof(stackBuf)) {
            heapBuf.reset(new (std::nothrow) uint8_t[p.swzBytes]);
            if (!heapBuf) { vglFree(swz); ++g_swzFallbacks; return 0; }
            tmp = heapBuf.get();
        }
        vgx::swz::SwizzleU8(static_cast<const uint8_t*>(level0), tmp, width, height);
#ifdef __vita__
        sceClibMemcpy(swz, tmp, p.swzBytes);
#else
        std::memcpy(swz, tmp, p.swzBytes);
#endif
        if (vglFlushCacheIfNeeded) vglFlushCacheIfNeeded(swz, p.swzBytes);
        TEXUP_LAP(vgx::texupx::kCopy);
        if (cfg.verify) {
            uint32_t badL = 0, badT = 0;
            ++g_texupVerified;
            if (!vgx::texupx::VerifyChain(p, 1u, static_cast<const uint8_t*>(level0), swz, &badL, &badT)) {
                ++g_texupVerifyFails;
                melee_vita_log_info("[vgx-vita] GXV_TEXUP_VERIFY: I8 %ux%u mismatch at level %u texel %u", width, height, badL, badT);
            }
            if (cfg.census) tc = sceKernelGetProcessTimeWide();
        }
        SceGxmTexture probe;
        if (sceGxmTextureInitSwizzled(&probe, swz, SCE_GXM_TEXTURE_FORMAT_U8_RRRR, width, height, 1) < 0) {
            vglFree(swz);
            ++g_swzFallbacks;
            static bool toldI8 = false;
            if (!toldI8) { toldI8 = true; melee_vita_log_info("[vgx-vita] GXV_TEX_SWIZZLE: sceGxmTextureInitSwizzled refused U8_RRRR %ux%u (logged once)", width, height); }
            return 0;
        }
        vglSetupTexture(GL_TEXTURE_2D, swz, SCE_GXM_TEXTURE_FORMAT_U8_RRRR, SCE_GXM_TEXTURE_SWIZZLED, static_cast<GLsizei>(width), static_cast<GLsizei>(height), 1);
        ++g_swzMade;
        g_swzBytes += p.swzBytes;
        TEXUP_LAP(vgx::texupx::kSetup);
        if (cfg.census) g_texupCensus.Note(kind, p.swzBytes, false, ph);
        if (logEach) melee_vita_log_info("[vgx-vita] GXV_TEX_SWIZZLE: %ux%u kind 5 (I8), 1 level, %u bytes CPU-swizzled", width, height, p.swzBytes);
        return 1u;
    }
    static const SceGxmTextureFormat kFmt[5] = {
        SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR,
        SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB,
        SCE_GXM_TEXTURE_FORMAT_U5U5U5U1_RGBA,
        SCE_GXM_TEXTURE_FORMAT_U4U4U4U4_RGBA,
        SCE_GXM_TEXTURE_FORMAT_A8L8
    };
    if (kind == 2 && genMips != 0) return 0;
    const SceGxmTextureFormat fmt = kFmt[kind];
    const uint32_t bpp = kind == 0 ? 4u : 2u;
    SceGxmTransferFormat down = static_cast<SceGxmTransferFormat>(0xFFFFFFFFu);
    switch (static_cast<uint32_t>(fmt) & 0x9F000000u) {
    case SCE_GXM_TEXTURE_BASE_FORMAT_U1U5U5U5: down = SCE_GXM_TRANSFER_FORMAT_U1U5U5U5_ABGR; break;
    case SCE_GXM_TEXTURE_BASE_FORMAT_U5U6U5:   down = SCE_GXM_TRANSFER_FORMAT_U5U6U5_BGR; break;
    case SCE_GXM_TEXTURE_BASE_FORMAT_U4U4U4U4: down = SCE_GXM_TRANSFER_FORMAT_U4U4U4U4_ABGR; break;
    case SCE_GXM_TEXTURE_BASE_FORMAT_U8U8:     down = SCE_GXM_TRANSFER_FORMAT_U8U8_GR; break;
    case SCE_GXM_TEXTURE_BASE_FORMAT_U8U8U8U8: down = SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR; break;
    default: break;
    }
    if (genMips && down == static_cast<SceGxmTransferFormat>(0xFFFFFFFFu)) return 0;
    const vgx::swz::Plan p = vgx::swz::MakePlan(width, height, bpp, genMips != 0);
    if (!p.levels) return 0;
    const SceGxmTransferFormat raw = bpp == 4 ? SCE_GXM_TRANSFER_FORMAT_RAW32 : SCE_GXM_TRANSFER_FORMAT_RAW16;
    const bool pooled = cfg.scratch || cfg.lazy || cfg.verify;
    uint8_t* lin = pooled ? static_cast<uint8_t*>(g_linPool.Acquire(p.linBytes))
                          : static_cast<uint8_t*>(vglForceAllocAligned(16, p.linBytes, GL_FALSE));
    if (!lin) { ++g_swzFallbacks; return 0; }
    uint8_t* swz;
    { SpillTexScope spillTex; swz = static_cast<uint8_t*>(vglForceAllocAligned(16, p.swzBytes, GL_TRUE)); }
    if (!swz) { if (pooled) g_linPool.Release(lin, false); else vglFree(lin); ++g_swzFallbacks; return 0; }
    TEXUP_LAP(vgx::texupx::kAlloc);
#ifdef __vita__
    sceClibMemcpy(lin, level0, static_cast<size_t>(width) * height * bpp);
#else
    std::memcpy(lin, level0, static_cast<size_t>(width) * height * bpp);
#endif
    if (vglFlushCacheIfNeeded) vglFlushCacheIfNeeded(lin, static_cast<size_t>(width) * height * bpp);
    TEXUP_LAP(vgx::texupx::kCopy);
    bool ok = true;
    for (unsigned j = 0; ok && j + 1 < p.levels; ++j)
        ok = sceGxmTransferDownscale(down, lin + p.linOff[j], 0, 0, p.w[j], p.h[j], static_cast<int>(p.linStride[j]),
                                     down, lin + p.linOff[j + 1], 0, 0, static_cast<int>(p.linStride[j + 1]),
                                     nullptr, 0, nullptr) >= 0;
    for (unsigned l = 0; ok && l < p.levels; ++l)
        ok = sceGxmTransferCopy(p.w[l], p.h[l], 0, 0, SCE_GXM_TRANSFER_COLORKEY_NONE, raw, SCE_GXM_TRANSFER_LINEAR,
                                lin + p.linOff[l], 0, 0, static_cast<int32_t>(p.linStride[l]),
                                raw, SCE_GXM_TRANSFER_SWIZZLED, swz + p.swzOff[l], 0, 0,
                                static_cast<int32_t>(p.w[l] * bpp), nullptr, 0, nullptr) >= 0;
    TEXUP_LAP(vgx::texupx::kXfer);
    const bool lazy = cfg.lazy && ok;
    vgx::texupx::VerifyMeta meta;
    if (cfg.verify && ok) { meta.set = true; meta.plan = p; meta.bpp = bpp; meta.swz = swz; }
    if (lazy) {
        g_xferPending = true;
        g_texupLastPending = true;
        if (g_linPool.Release(lin, true, &meta)) XferWait();
    } else {
        g_xferPending = true;
        XferWait();
        if (pooled) g_linPool.Release(lin, false, &meta);
        else vglFree(lin);
    }
    TEXUP_LAP(vgx::texupx::kWait);
    if (ok) {
        SceGxmTexture probe;
        ok = sceGxmTextureInitSwizzled(&probe, swz, fmt, width, height, p.levels) >= 0;
    }
    if (!ok) {
        if (g_texupLastPending) { XferWait(); g_texupLastPending = false; }
        vglFree(swz);
        ++g_swzFallbacks;
        static bool told = false;
        if (!told) { told = true; melee_vita_log_info("[vgx-vita] GXV_TEX_SWIZZLE: transfer/init refused %ux%u kind %d: linear fallback (logged once)", width, height, kind); }
        return 0;
    }
    vglSetupTexture(GL_TEXTURE_2D, swz, fmt, SCE_GXM_TEXTURE_SWIZZLED, static_cast<GLsizei>(width), static_cast<GLsizei>(height),
                    static_cast<GLsizei>(p.levels));
    ++g_swzMade;
    g_swzBytes += p.swzBytes;
    TEXUP_LAP(vgx::texupx::kSetup);
    if (cfg.census) g_texupCensus.Note(kind, width * height * bpp, genMips != 0, ph);
    if (logEach) melee_vita_log_info("[vgx-vita] GXV_TEX_SWIZZLE: %ux%u kind %d, %u level(s), %u bytes swizzled", width, height, kind, p.levels, p.swzBytes);
    return p.levels;
#undef TEXUP_LAP
}

// ---- GXV_ASYNC_SHADERS (vgx_async_shaders.h, vgx_backend_gl.cpp AsyncEngine): Vita background shader compiler worker ------------------
// vitaGL patch 0020 compiles a GLSL pair into its cache files from a worker thread that owns no GL context (vglCompileShaderPairToCache)
// and takes a recursive lock around its translator and SceShaccCg (vglEnableAsyncCompiler). vgl_alloc_wrap.cpp isolates every worker
// allocation strictly to newlib's thread-safe C heap (matching vgxvita_asyncWorkerTid) so vitaGL's unlocked pools are never touched.
// Nothing here calls GL, the shader patcher, or any GXM function, and background compiles stay completely silent (no progress overlay).
extern "C" {
volatile int vgxvita_asyncWorkerTid = -1;
}

namespace {
std::unordered_set<uint64_t> g_asyncKnownHashes[2]; // render thread only: vertex / fragment texts known to be cached
std::unordered_set<uint64_t> g_asyncMissHashes[2];  // render thread only: bounded negative cache invalidated on cache write
uint32_t g_asyncMissGen = 0;                        // render thread only
std::atomic<uint32_t> g_asyncCacheWriteGen{0};      // incremented by worker after each cache compile
std::atomic<uint32_t> g_asyncInflight[2]{{0u}, {0u}}; // folded 32-bit hashes currently being compiled/written by worker (0 = none)
std::atomic<int> g_asyncMask{-1};                   // affinity mask reported by worker (-1: not placed yet)
std::atomic<SceUID> g_asyncTid{-1};
std::atomic<int> g_asyncBasePriority{0xBF};

struct AsyncStart { void (*fn)(void*); void* arg; };

inline uint32_t AsyncFold(uint64_t h) {
    return (static_cast<uint32_t>(h) ^ static_cast<uint32_t>(h >> 32)) | 1u;
}

inline const char* AsyncCachePath() {
    const char* p = vgl_shader_cache_path;
    __asm__ volatile("" : "+r"(p));
    return p;
}

inline unsigned AsyncNowMs() {
    return static_cast<unsigned>(sceKernelGetProcessTimeWide() / 1000ull);
}

// Worker compiles only while newlib's C heap has GXV_ASYNC_SHADERS_HEAP_MIB (default 8 MiB, 0 = disabled) of headroom.
// Cached for 500 ms so mallinfo() is cheap; called only on the worker thread.
bool AsyncHeapRoom() {
    static const long needMib = EnvL("GXV_ASYNC_SHADERS_HEAP_MIB", 8, 0, 128);
    if (needMib <= 0) return true;
    const unsigned long needBytes = static_cast<unsigned long>(needMib) * 1048576ul;
    static unsigned stampMs = 0;
    static bool lastOk = true, haveLast = false;
    const unsigned now = AsyncNowMs();
    if (haveLast && static_cast<unsigned>(now - stampMs) < 500u) return lastOk;
    const struct mallinfo mi = mallinfo();
    const unsigned long total = _newlib_heap_size_user;
    const unsigned long used = mi.uordblks > 0 ? static_cast<unsigned long>(mi.uordblks) : 0ul;
    const unsigned long freeBytes = total > used ? (total - used) : 0ul;
    lastOk = freeBytes >= needBytes;
    stampMs = now;
    // Only cache positive headroom for 500 ms when comfortably above 2x the threshold; re-check every job when tight.
    haveLast = !lastOk || freeBytes >= needBytes * 2ul;
    return lastOk;
}

int AsyncWorkerEntry(SceSize, void* argp) {
    const AsyncStart start = *static_cast<AsyncStart*>(argp);
    // Lowest user priority on Cores 1-2 (kHelpers = 0x60000); NEVER Core 0 (game) and NEVER Core 3 (system core).
    sceKernelChangeThreadPriority(0, 0xBF);
    int mask = port::cores::kHelpers;
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), port::cores::kHelpers);
    const int have = sceKernelGetThreadCpuAffinityMask(sceKernelGetThreadId());
    if (have > 0 && (have & port::cores::kSystem) != 0) {
        melee_vita_log_boot("[vgx-vita] async shaders: worker core mask is 0x%X after asking for cores 1-2 (system core bit set): worker does not run",
                            static_cast<unsigned>(have));
        g_asyncBasePriority.store(sceKernelGetThreadCurrentPriority(), std::memory_order_release);
        g_asyncMask.store(port::cores::kSystem, std::memory_order_release);
        return 0;
    }
    if (have > 0) mask = have;
    g_asyncBasePriority.store(sceKernelGetThreadCurrentPriority(), std::memory_order_release);
    __atomic_store_n(&vgxvita_asyncWorkerTid, sceKernelGetThreadId(), __ATOMIC_RELEASE);
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    g_asyncMask.store(mask, std::memory_order_release);
    start.fn(start.arg);
    return 0;
}
} // namespace

extern "C" unsigned vgxvita_asyncShaderSettle_v1(const char* vsJoined, const char* fsJoined, unsigned maxMs) {
    const uint32_t want[2] = {
        vsJoined ? AsyncFold(XXH3_64bits(vsJoined, std::strlen(vsJoined))) : 0u,
        fsJoined ? AsyncFold(XXH3_64bits(fsJoined, std::strlen(fsJoined))) : 0u,
    };
    unsigned waited = 0;
    while (waited < maxMs &&
           ((want[0] && g_asyncInflight[0].load(std::memory_order_acquire) == want[0]) ||
            (want[1] && g_asyncInflight[1].load(std::memory_order_acquire) == want[1]))) {
        sceKernelDelayThread(1000);
        ++waited;
    }
    return waited;
}

extern "C" int vgxvita_asyncShaderInCache_v1(const char* joined, int fragment) {
    const char* cachePath = AsyncCachePath();
    if (!joined || !cachePath || cachePath[0] == 0) return 0;
    const uint64_t hash = XXH3_64bits(joined, std::strlen(joined));
    const int idx = fragment ? 1 : 0;
    if (g_asyncInflight[idx].load(std::memory_order_acquire) == AsyncFold(hash)) return 0;
    const uint32_t wgen = g_asyncCacheWriteGen.load(std::memory_order_acquire);
    if (wgen != g_asyncMissGen) {
        g_asyncMissHashes[0].clear();
        g_asyncMissHashes[1].clear();
        g_asyncMissGen = wgen;
    }
    auto& known = g_asyncKnownHashes[idx];
    if (known.count(hash)) return 1;
    auto& miss = g_asyncMissHashes[idx];
    if (miss.count(hash)) return 0;
    char path[320];
    if (!vgx::bootwatch::ShaderCachePath(path, sizeof(path), cachePath, fragment != 0, hash)) return 0;
    // Fast zero-I/O RAM pack check first (answers all packed shaders in nanoseconds without touching SD card I/O).
    if (hd_shaderpack_has_path(path)) {
        if (known.size() < 16384u) known.insert(hash);
        return 1;
    }
    const SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0777);
    if (fd < 0) {
        if (miss.size() < 16384u) miss.insert(hash);
        return 0;
    }
    sceIoClose(fd);
    if (known.size() < 16384u) known.insert(hash);
    return 1;
}

extern "C" int vgxvita_asyncShaderCompile_v1(const char* vs, const char* fs, int fsHalf, int* compiled) {
    if (!vglCompileShaderPairToCache) return -1;
    if (!AsyncHeapRoom()) return -2;
    // a text the shader pack already holds is never "in flight": marking it made every packed program sharing it wait for this compile
    const bool vHave = vs && hd_shaderpack_has_text(vs, 0), fHave = fs && hd_shaderpack_has_text(fs, 1);
    g_asyncInflight[0].store(vs && !vHave ? AsyncFold(XXH3_64bits(vs, std::strlen(vs))) : 0u, std::memory_order_release);
    g_asyncInflight[1].store(fs && !fHave ? AsyncFold(XXH3_64bits(fs, std::strlen(fs))) : 0u, std::memory_order_release);
    const int rc = vglCompileShaderPairToCache(vs, fs, fsHalf ? GL_TRUE : GL_FALSE, compiled);
    g_asyncCacheWriteGen.fetch_add(1, std::memory_order_release);
    g_asyncInflight[0].store(0u, std::memory_order_release);
    g_asyncInflight[1].store(0u, std::memory_order_release);
    return rc;
}

extern "C" int vgxvita_asyncShaderStart_v1(void (*fn)(void*), void* arg, char* where, size_t whereSize) {
    static bool done = false;
    if (done || !fn) return 0;
    done = true;
    if (melee_cfg_int("MELEE_SHADERPACK_COMPILE", 0) > 0) {
        std::snprintf(where, whereSize, "offline MELEE_SHADERPACK_COMPILE mode");
        return 0;
    }
    if (!vglEnableAsyncCompiler || !vglCompileShaderPairToCache) {
        std::snprintf(where, whereSize, "this vitaGL has no patch 0020 (vglCompileShaderPairToCache)");
        return 0;
    }
    const bool sharkOnline = (&is_shark_online != nullptr) && (__atomic_load_n(&is_shark_online, __ATOMIC_ACQUIRE) != 0);
    const bool lazyCompiler = (&vgl_lazy_shader_compiler != nullptr) && (__atomic_load_n(&vgl_lazy_shader_compiler, __ATOMIC_ACQUIRE) != 0);
    if (!sharkOnline && !lazyCompiler) {
        std::snprintf(where, whereSize, "the shader compiler is not online");
        return 0;
    }
    const char* cachePath = AsyncCachePath();
    if (!cachePath || cachePath[0] == 0) {
        std::snprintf(where, whereSize, "vitaGL has no shader cache path");
        return 0;
    }
    const int lock = vglEnableAsyncCompiler();
    if (lock < 0) {
        std::snprintf(where, whereSize, "vitaGL's compiler lock failed: 0x%08X", static_cast<unsigned>(lock));
        return 0;
    }
    static AsyncStart start;
    start = AsyncStart{fn, arg};
    const long stackKb = EnvL("GXV_ASYNC_SHADERS_STACK_KB", 1024, 128, 4096);
    const SceUID tid = sceKernelCreateThread("melee_shaders", &AsyncWorkerEntry, 0xBF, static_cast<SceSize>(stackKb * 1024), 0,
                                             port::cores::kHelpers, nullptr);
    if (tid < 0) {
        std::snprintf(where, whereSize, "thread create failed: 0x%08X", static_cast<unsigned>(tid));
        return 0;
    }
    g_asyncTid.store(tid, std::memory_order_release);
    const int rc = sceKernelStartThread(tid, sizeof(start), &start);
    if (rc < 0) {
        g_asyncTid.store(-1, std::memory_order_release);
        std::snprintf(where, whereSize, "thread start failed: 0x%08X", static_cast<unsigned>(rc));
        sceKernelDeleteThread(tid);
        return 0;
    }
    for (int i = 0; i < 300 && g_asyncMask.load(std::memory_order_acquire) < 0; ++i) sceKernelDelayThread(1000);
    const int mask = g_asyncMask.load(std::memory_order_acquire);
    if (mask >= 0 && (mask & port::cores::kSystem) != 0) {
        g_asyncTid.store(-1, std::memory_order_release);
        sceKernelWaitThreadEnd(tid, nullptr, nullptr);
        sceKernelDeleteThread(tid);
        std::snprintf(where, whereSize, "the worker could not be kept off the system core (mask 0x%X): no worker", static_cast<unsigned>(mask));
        return 0;
    }
    if (mask < 0) {
        std::snprintf(where, whereSize, "started; its core mask not reported within 300 ms (it checks itself and stays off the system core)");
        return 1;
    }
    std::snprintf(where, whereSize, "on cores 1-2 (mask 0x%X) at the lowest priority (0x%X), never the system core", static_cast<unsigned>(mask),
                  static_cast<unsigned>(g_asyncBasePriority.load(std::memory_order_acquire)));
    return 1;
}

extern "C" void vgxvita_asyncShaderBoost_v1(int on) {
    const SceUID tid = g_asyncTid.load(std::memory_order_acquire);
    if (tid < 0) return;
    const int base = g_asyncBasePriority.load(std::memory_order_acquire);
    const int prio = on ? sceKernelGetThreadCurrentPriority() : (base >= 0x40 && base <= 0xBF ? base : 0xBF);
    sceKernelChangeThreadPriority(tid, prio);
}

extern "C" size_t melee_vita_gpu_mem_free(int type) {
    return vglMemFree(type == 0 ? VGL_MEM_VRAM : VGL_MEM_RAM);
}
