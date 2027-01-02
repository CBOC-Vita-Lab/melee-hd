// SPDX-License-Identifier: Unlicense
// Melee HD 1.2: Direct-sceGxm Vita host of vgx (zero vitaGL).
// Owns the direct-GXM lifecycle (ml_gxm_init / ml_gxm_shutdown), thread affinity placement,
// widescreen/pillarbox picture tagging, active lag governor + 2/3-buffer presentation,
// mid-session shader progress overlay (SetPicture / DrawPicture), and CPU video overlays (THP/MTH).
#include <psp2/display.h>
#include <psp2/gxm.h>
#include <psp2/io/dirent.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/types.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <malloc.h>
#include <new>

#include "gxm_backend.h"
#include "gxm_internal.h"
#include "ml_gxm_postfx.h"
#include "gxglue.h"
#include "port/core_layout.h"
#include "port/vita_fastclock.h"
#include "vgx_cmd.h"
#include "vgx_fesplit.h"
#include "vgx_menu60.h"
#include "vgx_prewarm.h"
#include "vgx_state.h"
#include "vgx_twocore.h"
#include "vita_cores.h"
#include "vita_fpu.h"
#include "vita_lag_core.h"
extern "C" {
#include "bootui_ctl.h"
#include "bootui_vita.h"
#include "vita_log.h"
#include "vita_options.h"
#include "vita_pace.h"
#include "vita_paths.h"
#include "vita_renderer_link.h"
}

extern "C" {
// Strong kubridge references (wrapped through kubridge_guard.cpp so missing/older kubridge returns -1 safely).
void kuKernelFlushCaches(const void* ptr, SceSize len);
int kuPowerGetSysClockFrequency(void);

// Weak platform / net / dialog hooks.
void np_vita_radio_dialog_render(void) __attribute__((weak));
bool np_vita_radio_dialog_active(void) __attribute__((weak));
int np_vita_radio_dialog_prepare(bool surface_ready) __attribute__((weak));
void melee_bootui_refresh_backdrop(void) __attribute__((weak));
void melee_bootui_gl_progress_active(int active) __attribute__((weak));
void melee_vita_watchdog_note_swap(void) __attribute__((weak));
int hd_ime_swap_mode(void) __attribute__((weak));
int melee_vita_present_is_wide(void);
int melee_vita_os_on_game_thread(void);
#ifndef MELEE_VITA_RELEASE
void melee_pmu_note_thread(const char* name);
#endif
}

// CPU time the calling thread has used (for vgx timing / profiling).
extern "C" int64_t port_thread_cpu_us(void) {
    SceKernelThreadInfo info{};
    info.size = sizeof(info);
    if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) < 0) return 0;
    return static_cast<int64_t>(info.runClocks);
}

namespace {

constexpr int kScreenW = 960, kScreenH = 544;

// Native 3-state atomic SceKernelLwMutexWork wrapper (safe on native SceKernel threads without pthread TLS).
struct LazyLwMutex {
    std::atomic<int> state{0};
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
        while ((st = state.load(std::memory_order_acquire)) == 1) sceKernelDelayThread(10);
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

long EnvL(const char* name, long def, long lo, long hi) {
    const char* e = std::getenv(name);
    if (!e || !*e) return def;
    long v = std::atol(e);
    return v < lo ? lo : (v > hi ? hi : v);
}

} // namespace

extern "C" void port_log_summary(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
extern "C" void port_log_summary(const char* fmt, ...) {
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
        static const char* const kShown[] = {
            "gxm", "gpu-scenes", "gpucensus", "be-", "stutter", "autoq", "pace", "present", "fetwo",
            "feprof", "fecut", "shaderpack", "async", "vram", "loading", "load-split", "boot", "warn",
            "error", "fatal", "scene", "hitch", "texbudget", "tex-", "uni-", "sharp", "npot-wrap"
        };
        bool shown = false;
        for (const char* p : kShown) if (std::strncmp(line, p, std::strlen(p)) == 0) { shown = true; break; }
        if (!shown) return;
    }
    const size_t len = n < 0 ? 0 : (static_cast<size_t>(n) < sizeof line ? static_cast<size_t>(n) : sizeof line - 1);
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

namespace {

// ---- Movie overlay (opening movie / THP): CPU RGBA8888 buffers owned by decoder, uploaded on render thread ----
struct Image {
    MeleeVideoImage pub{};
};
LazyLwMutex g_imgMutex;
Image* g_overlay = nullptr;
bool g_overlayBlack = false;
int g_overlayFull = 0;

// Picture tag bits (game thread -> render thread via gxglue_tag_picture).
constexpr uint32_t kTagWide = 1, kTagBlack = 2, kTagFull = 4, kTagOverlay = 8, kTagHold = 16;

void CopyHook() {
    uint32_t flags = 0;
    Image* overlay = nullptr;
    {
        LazyLwLockGuard lock(g_imgMutex, "vgx_img");
        overlay = g_overlay;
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

// ---- Active lag governor + display queue tracking (vita_lag_core.h) ----
std::atomic<uint32_t> g_swaps{0}, g_taken{0};
std::atomic<uint32_t> g_lagResumeEpoch{0};
uint32_t g_lagSeenResumeEpoch = 0;
MeleeLagGov g_lag;
uint32_t g_lagLastSwapVc = 0;
int g_lagMode = 0;
bool g_bootLowLagDrain = true;
std::atomic<int> g_lowLagDrain{-1};       // -1 = boot/options default, 0 = off, 1 = on
uint32_t g_lagWould = 0, g_lagPresents = 0, g_lagStanding = 0;

// ---- Direct-GXM post-present FX (FP16 EdgeSmooth / EdgeAaCas / CasSharpen via ml_gxm_postfx) ----
std::atomic<int> g_edgeAaLiveOn{-1};      // -1 = boot/env default, 0 = off, 1 = on
std::atomic<int> g_edgeAaLiveStr{-1};     // -1 = boot/env default, 1..10 = live strength

namespace postfx {

struct Pipeline {
    vgx::gxm::Shader* vs = nullptr;
    vgx::gxm::Shader* fs = nullptr;
    SceGxmVertexProgram* vp = nullptr;
    SceGxmFragmentProgram* fp = nullptr;
    const SceGxmProgramParameter* vsParam[2] = {};
    const SceGxmProgramParameter* fsParam[4] = {};
    uint32_t samplerUnit = melee::gxm::kPostFxSamplerUnit;
    bool tried = false;
    bool ready = false;
};

Pipeline g_edgeSmooth;           // edge smoothing of a whole picture at its own size (what Melee HD shows); g_edgeAaCas: anything else, and its stand-in
Pipeline g_edgeAaCas;
Pipeline g_casSharpen;
bool g_edgeSmoothOn = true;      // GXV_EDGE_AA_FAST=0 (test builds): always the older shader
bool g_directDisplayMode = false;
int g_bootEdgeAaMode = 0;
bool g_edgeWithMsaa = true;
bool g_casEnabled = true;
float g_fixedSharpen = -1.0f;
float g_bootEdgeThr = 0.125f;
float g_bootEdgeThrMin = 0.031f;
float g_bootEdgeSpanSharp = 8.0f;
bool g_deband = true;

void Init(const MeleeOptions* opt) {
    g_directDisplayMode = (opt && opt->performance_mode == 2) || (EnvL("GXV_DIRECT_DISPLAY", 0, 0, 1) != 0);
    g_bootEdgeAaMode = static_cast<int>(EnvL("GXV_EDGE_AA", (opt && opt->edge_aa) ? 1 : 0, 0, 3));
    g_edgeWithMsaa = EnvL("GXV_EDGE_WITH_MSAA", 0, 0, 1) != 0;
    g_casEnabled = EnvL("GXV_SHARPEN_CAS", 1, 0, 1) != 0;
    g_fixedSharpen = -1.0f;
    if (const char* e = std::getenv("GXV_SHARPEN"); e && *e && std::strcmp(e, "auto") != 0) {
        if (std::strcmp(e, "off") == 0) g_fixedSharpen = 0.0f;
        else g_fixedSharpen = std::clamp(static_cast<float>(std::atof(e)), 0.0f, 1.5f);
    }
    const int defStr = (opt && opt->edge_str >= 1 && opt->edge_str <= 10) ? static_cast<int>(opt->edge_str) : 6;
    g_bootEdgeThr = melee::gxm::ComputeEdgeAaThreshold(defStr);
    if (const char* e = std::getenv("GXV_EDGE_AA_THRESHOLD"); e && *e) {
        const long pm = std::clamp<long>(std::atol(e), 1, 1000);
        g_bootEdgeThr = static_cast<float>(pm) / 1000.0f;
    }
    g_bootEdgeThrMin = static_cast<float>(EnvL("GXV_EDGE_AA_MIN", 31, 0, 250)) / 1000.0f;
    g_bootEdgeSpanSharp = static_cast<float>(EnvL("GXV_EDGE_AA_SHARPNESS", 8, 1, 16));
    g_deband = EnvL("GXV_DEBAND", 0, 0, 1) != 0;
    g_edgeSmoothOn = EnvL("GXV_EDGE_AA_FAST", 1, 0, 1) != 0 && !g_deband && g_bootEdgeAaMode != 2;      // (the tint shows what the older shader changes)
    melee_vita_log_boot("[gxm-postfx] config: direct_disp=%d edge_aa=%d edge_with_msaa=%d cas=%d fixed_sharp=%.2f thr=%.3f deband=%d",
                        g_directDisplayMode ? 1 : 0, g_bootEdgeAaMode, g_edgeWithMsaa ? 1 : 0,
                        g_casEnabled ? 1 : 0, g_fixedSharpen, g_bootEdgeThr, g_deband ? 1 : 0);
}

bool EdgeAaWanted() {
    if (g_directDisplayMode) return false;
    // Off means off for the whole run: a scene that Auto 60 has taken from 2x to 1x for its 60 pictures a second must not get this pass instead (it costs more
    // than the step gives, and the picture would no longer go straight to the display)
    if (!g_edgeWithMsaa && vgx::gxm::MsaaMax() > 1) return false;
    const int live = g_edgeAaLiveOn.load(std::memory_order_acquire);
    return live >= 0 ? (live != 0) : (g_bootEdgeAaMode != 0);
}

float EdgeThreshold() {
    const int liveStr = g_edgeAaLiveStr.load(std::memory_order_acquire);
    if (liveStr >= 1) return melee::gxm::ComputeEdgeAaThreshold(liveStr);
    return g_bootEdgeThr;
}

float ComputeSharpness(int srcW, int srcH, int dstW, int dstH) {
    if (!g_casEnabled) return 0.0f;
    if (g_fixedSharpen >= 0.0f) return g_fixedSharpen;
    return melee::gxm::ComputeAutoCasSharpness(srcW, srcH, dstW, dstH);
}

bool EnsurePipeline(Pipeline& p, melee::gxm::PostFxId id) {
    if (p.tried) return p.ready;
    p.tried = true;
    const melee::gxm::PostFxShaderDesc* desc = melee::gxm::GetPostFxDesc(id);
    if (!desc || !vgx::gxm::G.patcher) return false;
    p.vs = vgx::gxm::ShaderGetUtilityCg(desc->vs_name, false, desc->vs_cg, desc->vs_fast_precision);
    p.fs = vgx::gxm::ShaderGetUtilityCg(desc->fs_name, true, desc->fs_cg, desc->fs_fast_precision);
    if (!p.vs || !p.fs || p.vs->failed || p.fs->failed || !p.vs->prog || !p.fs->prog) {
        melee_vita_log_info("[gxm-postfx] %s unavailable; falling back to plain blit", desc->name);
        return false;
    }
    const SceGxmProgramParameter* posAttr = sceGxmProgramFindParameterByName(p.vs->prog, melee::gxm::kPostFxAttrPosName);
    if (!posAttr) {
        melee_vita_log_info("[gxm-postfx] %s missing attribute '%s'", desc->name, melee::gxm::kPostFxAttrPosName);
        return false;
    }
    SceGxmVertexAttribute attr{};
    attr.streamIndex = 0;
    attr.offset = melee::gxm::kPostFxPosAttr.offset;
    attr.format = SCE_GXM_ATTRIBUTE_FORMAT_F32;
    attr.componentCount = melee::gxm::kPostFxPosAttr.component_count;
    attr.regIndex = static_cast<uint16_t>(sceGxmProgramParameterGetResourceIndex(posAttr));
    SceGxmVertexStream strm{};
    strm.stride = melee::gxm::kPostFxPosAttr.stride;
    strm.indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
    int rc = sceGxmShaderPatcherCreateVertexProgram(vgx::gxm::G.patcher, p.vs->id, &attr, 1, &strm, 1, &p.vp);
    if (rc < 0 || !p.vp) {
        melee_vita_log_info("[gxm-postfx] %s CreateVertexProgram failed 0x%08x", desc->name, static_cast<unsigned>(rc));
        p.vp = nullptr;
        return false;
    }
    rc = sceGxmShaderPatcherCreateFragmentProgram(
        vgx::gxm::G.patcher, p.fs->id,
        SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4,
        SCE_GXM_MULTISAMPLE_NONE,
        nullptr,
        p.vs->prog,
        &p.fp);
    if (rc < 0 || !p.fp) {
        melee_vita_log_info("[gxm-postfx] %s CreateFragmentProgram failed 0x%08x", desc->name, static_cast<unsigned>(rc));
        sceGxmShaderPatcherReleaseVertexProgram(vgx::gxm::G.patcher, p.vp);
        p.vp = nullptr;
        p.fp = nullptr;
        return false;
    }
    for (uint32_t i = 0; i < desc->vs_uniform_count && i < 2u; ++i)
        p.vsParam[i] = sceGxmProgramFindParameterByName(p.vs->prog, desc->vs_uniforms[i]);
    for (uint32_t i = 0; i < desc->fs_uniform_count && i < 4u; ++i)
        p.fsParam[i] = sceGxmProgramFindParameterByName(p.fs->prog, desc->fs_uniforms[i]);
    p.samplerUnit = desc->sampler_unit;
    if (desc->sampler_name) {
        if (const SceGxmProgramParameter* samp = sceGxmProgramFindParameterByName(p.fs->prog, desc->sampler_name))
            p.samplerUnit = sceGxmProgramParameterGetResourceIndex(samp);
    }
    p.ready = true;
    melee_vita_log_boot("[gxm-postfx] %s pipeline ready (sampler unit %u)", desc->name, static_cast<unsigned>(p.samplerUnit));
    return true;
}

// Which edge smoothing for this picture; nullptr: none of them could be made.
Pipeline* EdgePipeline(bool whole, float sharpness) {
    if (g_edgeSmoothOn && whole && sharpness <= 0.0f && EnsurePipeline(g_edgeSmooth, melee::gxm::PostFxId::EdgeSmooth)) return &g_edgeSmooth;
    return EnsurePipeline(g_edgeAaCas, melee::gxm::PostFxId::EdgeAaCas) ? &g_edgeAaCas : nullptr;
}

// The edge smoothing's programs are not in the shipped shader pack: with Anti-Aliasing off they are made here, behind the loading screen, and not at the first
// picture or when the player moves the slider in HD Settings. Once per console: the card's shader cache keeps them.
void Prepare() {
    if (g_directDisplayMode || (!g_edgeWithMsaa && vgx::gxm::MsaaMax() > 1)) return;
    EdgePipeline(true, ComputeSharpness(vgx::gxm::G.rtW, vgx::gxm::G.rtH, vgx::gxm::G.dispW, vgx::gxm::G.dispH));
}

bool PostActive(bool wide) {
    if (g_directDisplayMode) return false;
    if (EdgeAaWanted()) return g_edgeSmooth.ready || !(g_edgeAaCas.tried && !g_edgeAaCas.ready);
    int dst[4] = {};
    melee::gxm::ComputeDisplayRect(vgx::gxm::G.dispW, vgx::gxm::G.dispH, wide, dst);
    if (ComputeSharpness(vgx::gxm::G.rtW, vgx::gxm::G.rtH, dst[2], dst[3]) > 0.0f) {
        return !(g_casSharpen.tried && !g_casSharpen.ready);
    }
    return false;
}

bool PostDraw(const SceGxmTexture* efbTex, int rtW, int rtH, const float uv[4],
              int dstX, int dstY, int dstW, int dstH, bool /*wide*/) {
    SceGxmContext* const ctx = vgx::gxm::G.ctx;
    if (!ctx || !efbTex || !uv || rtW <= 0 || rtH <= 0 || dstW <= 0 || dstH <= 0) return false;
    const int srcX = std::clamp(static_cast<int>(uv[0] * static_cast<float>(rtW) + 0.5f), 0, rtW);
    const int srcY = std::clamp(static_cast<int>(uv[1] * static_cast<float>(rtH) + 0.5f), 0, rtH);
    const int srcX1 = std::clamp(static_cast<int>(uv[2] * static_cast<float>(rtW) + 0.5f), srcX, rtW);
    const int srcY1 = std::clamp(static_cast<int>(uv[3] * static_cast<float>(rtH) + 0.5f), srcY, rtH);
    const int srcW = std::max(1, srcX1 - srcX);
    const int srcH = std::max(1, srcY1 - srcY);

    const bool useEdgeAa = EdgeAaWanted();
    const float sharpness = ComputeSharpness(srcW, srcH, dstW, dstH);
    if (!useEdgeAa && sharpness <= 0.0f) return false;

    Pipeline* const use = useEdgeAa ? EdgePipeline(srcX == 0 && srcY == 0 && srcW == rtW && srcH == rtH, sharpness)
                                    : EnsurePipeline(g_casSharpen, melee::gxm::PostFxId::CasSharpen) ? &g_casSharpen : nullptr;
    if (!use) return false;
    Pipeline& pipe = *use;

    constexpr size_t kVtxBytes = sizeof(melee::gxm::kUnitQuadVertices);
    constexpr size_t kIdxBytes = sizeof(melee::gxm::kUnitQuadIndices);
    uint32_t gpuOff = 0;
    uint8_t* mem = vgx::gxm::RingAlloc(kVtxBytes + kIdxBytes, 16, gpuOff);
    if (!mem) return false;
    std::memcpy(mem, melee::gxm::kUnitQuadVertices, kVtxBytes);
    uint16_t* idx = reinterpret_cast<uint16_t*>(mem + kVtxBytes);
    std::memcpy(idx, melee::gxm::kUnitQuadIndices, kIdxBytes);

    // Map [-1,+1] unit quad onto (dstX, dstY, dstW, dstH) so 4:3 pillarbox never crops UVs.
    sceGxmSetViewportEnable(ctx, SCE_GXM_VIEWPORT_ENABLED);
    sceGxmSetViewport(ctx,
                      static_cast<float>(dstX) + static_cast<float>(dstW) * 0.5f,
                      static_cast<float>(dstW) * 0.5f,
                      static_cast<float>(dstY) + static_cast<float>(dstH) * 0.5f,
                      static_cast<float>(dstH) * 0.5f,
                      0.5f, 0.5f);
    sceGxmSetVertexProgram(ctx, pipe.vp);
    sceGxmSetFragmentProgram(ctx, pipe.fp);

    void* vsBuf = nullptr;
    void* fsBuf = nullptr;
    if (sceGxmReserveVertexDefaultUniformBuffer(ctx, &vsBuf) < 0 || !vsBuf) return false;
    if (sceGxmReserveFragmentDefaultUniformBuffer(ctx, &fsBuf) < 0 || !fsBuf) return false;

    if (use == &g_edgeSmooth) {
        melee::gxm::EdgeSmoothUniforms u{};
        melee::gxm::PackEdgeSmoothUniforms(rtW, rtH, EdgeThreshold(), u);
        if (pipe.vsParam[0]) sceGxmSetUniformDataF(vsBuf, pipe.vsParam[0], 0, 4, u.vs_u_a);
        if (pipe.vsParam[1]) sceGxmSetUniformDataF(vsBuf, pipe.vsParam[1], 0, 4, u.vs_u_b);
        if (pipe.fsParam[0]) sceGxmSetUniformDataF(fsBuf, pipe.fsParam[0], 0, 4, u.fs_u_a);
    } else if (useEdgeAa) {
        melee::gxm::EdgeAaCasUniforms u{};
        melee::gxm::PackEdgeAaCasUniforms(srcX, srcY, srcW, srcH, rtW, rtH, false,
                                          sharpness, EdgeThreshold(), g_bootEdgeThrMin,
                                          g_bootEdgeSpanSharp, g_deband, g_bootEdgeAaMode == 2, u);
        if (pipe.vsParam[0]) sceGxmSetUniformDataF(vsBuf, pipe.vsParam[0], 0, 4, u.vs_u_a);
        if (pipe.vsParam[1]) sceGxmSetUniformDataF(vsBuf, pipe.vsParam[1], 0, 4, u.vs_u_b);
        if (pipe.fsParam[0]) sceGxmSetUniformDataF(fsBuf, pipe.fsParam[0], 0, 4, u.fs_u_a);
        if (pipe.fsParam[1]) sceGxmSetUniformDataF(fsBuf, pipe.fsParam[1], 0, 4, u.fs_u_b);
        if (pipe.fsParam[2]) sceGxmSetUniformDataF(fsBuf, pipe.fsParam[2], 0, 4, u.fs_u_c);
        if (pipe.fsParam[3]) sceGxmSetUniformDataF(fsBuf, pipe.fsParam[3], 0, 4, u.fs_u_d);
    } else {
        melee::gxm::CasSharpenUniforms u{};
        melee::gxm::PackCasSharpenUniforms(srcX, srcY, srcW, srcH, rtW, rtH, false,
                                           sharpness, g_deband, u);
        if (pipe.vsParam[0]) sceGxmSetUniformDataF(vsBuf, pipe.vsParam[0], 0, 4, u.vs_u_a);
        if (pipe.vsParam[1]) sceGxmSetUniformDataF(vsBuf, pipe.vsParam[1], 0, 4, u.vs_u_b);
        if (pipe.fsParam[0]) sceGxmSetUniformDataF(fsBuf, pipe.fsParam[0], 0, 4, u.fs_u_a);
        if (pipe.fsParam[1]) sceGxmSetUniformDataF(fsBuf, pipe.fsParam[1], 0, 4, u.fs_u_b);
    }

    SceGxmTexture tex = *efbTex;
    sceGxmTextureSetUAddrMode(&tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetVAddrMode(&tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
    sceGxmTextureSetMinFilter(&tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMagFilter(&tex, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMipFilter(&tex, SCE_GXM_TEXTURE_MIP_FILTER_DISABLED);
    if (sceGxmSetFragmentTexture(ctx, pipe.samplerUnit, &tex) < 0) return false;
    if (sceGxmSetVertexStream(ctx, 0, mem) < 0) return false;
    return sceGxmDraw(ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 6) >= 0;
}

void Shutdown() {
    vgx::gxm::SetPresentPostHooks(nullptr, nullptr);
    auto release = [](Pipeline& p) {
        if (vgx::gxm::G.patcher) {
            if (p.vp) sceGxmShaderPatcherReleaseVertexProgram(vgx::gxm::G.patcher, p.vp);
            if (p.fp) sceGxmShaderPatcherReleaseFragmentProgram(vgx::gxm::G.patcher, p.fp);
        }
        p = Pipeline{};
    };
    release(g_edgeSmooth);
    release(g_edgeAaCas);
    release(g_casSharpen);
}

} // namespace postfx

// Called on GXM display queue thread right before sceDisplaySetFrameBuf.
void LagDisplayTaken(void*) {
    melee_pace_display_gate();
    g_taken.fetch_add(1, std::memory_order_relaxed);
    vgx::prewarm::PanelTook(static_cast<uint32_t>(sceDisplayGetVcount()));
}

// ---- Mid-session shader-compile progress overlay on the direct-GXM render thread ----
namespace playprogress {
uint32_t* g_frame = nullptr;
bool g_failed = false;
bool g_lit = false;
bool g_fullValid = false;
bool g_gxmPresentingNoted = false;
uint64_t g_firstUs = 0, g_lastUs = 0;
uint32_t g_done = 0, g_total = 0;

uint64_t NowUs() { return static_cast<uint64_t>(sceKernelGetProcessTimeWide()); }

void NotePresenting() {
    if (!g_gxmPresentingNoted) {
        g_gxmPresentingNoted = true;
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
    g_swaps.fetch_add(1, std::memory_order_relaxed);
    if (melee_vita_watchdog_note_swap) melee_vita_watchdog_note_swap();
    g_lagLastSwapVc = static_cast<uint32_t>(sceDisplayGetVcount());
    NotePresenting();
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
        melee_vita_log_info("[gxm-host] in-play shader progress: branded screen up (%u of %u)", done, total);
        return;
    }
    if (now - g_lastUs < 120000u) return;
    Draw(done, total, 0.0f);
}

void Leave() {
    if (!g_lit) return;
    if (melee_bootui_owned() || melee_pace_display_stalled()) {
        g_lit = false;
        g_fullValid = false;
        std::free(g_frame);
        g_frame = nullptr;
        vgx::backend::ReleasePicture();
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
    std::free(g_frame);
    g_frame = nullptr;
    vgx::backend::ReleasePicture();
    if (melee_bootui_gl_progress_active) melee_bootui_gl_progress_active(0);
    melee_vita_log_info("[gxm-host] in-play shader progress: faded out cleanly (%u of %u)", g_done, g_total);
}

void Shutdown() {
    std::free(g_frame);
    g_frame = nullptr;
    g_lit = false;
    g_fullValid = false;
    g_gxmPresentingNoted = false;
    if (melee_bootui_gl_progress_active) melee_bootui_gl_progress_active(0);
    vgx::backend::ReleasePicture();
}
} // namespace playprogress

// Render thread hook at CMD_COPY_DISP: decides normal 3D present vs drop (lag governor / bootui / stalled) vs prewarm hold vs video overlay.
int PrePresentCb(uint32_t tag, void* tagPtr, MlGxmOverlayDesc* outOverlay) {
    if (ml_gxm_is_power_suspended()) return ML_GXM_PRESENT_DROP;
    if (tag & kTagHold) return ML_GXM_PRESENT_HOLD;
    if (melee_bootui_present_filter()) return ML_GXM_PRESENT_DROP;
    if (melee_pace_display_stalled()) return ML_GXM_PRESENT_DROP;
    playprogress::Leave();
    melee_keep_awake_note_frame();

    // Handle power/LiveArea resume lag-governor resync cleanly on the render thread (race-free).
    const uint32_t rep = g_lagResumeEpoch.load(std::memory_order_acquire);
    if (rep != g_lagSeenResumeEpoch) {
        g_lagSeenResumeEpoch = rep;
        g_taken.store(g_swaps.load(std::memory_order_relaxed), std::memory_order_relaxed);
        g_lag.ghost = 0;
        g_lagLastSwapVc = static_cast<uint32_t>(sceDisplayGetVcount());
    }

    Image* overlay = (tag & kTagOverlay) ? static_cast<Image*>(tagPtr) : nullptr;
    const bool black = (tag & kTagBlack) != 0;
    const int full = (tag & kTagFull) ? 1 : 0;

    const bool imeOn = hd_ime_swap_mode && hd_ime_swap_mode() != 0;
    const bool radioOn = np_vita_radio_dialog_active && np_vita_radio_dialog_active();

    // Active lag governor: live low_lag_drain toggle or active netplay drains standing display queues;
    // when drain is off, Mode 1 only drains during 30 FPS or flat 2D menus and observes during 60 FPS matches.
    const bool netActive = melee_options_net_locked() != 0;
    const int liveDrain = g_lowLagDrain.load(std::memory_order_acquire);
    const bool drainOn = liveDrain >= 0 ? (liveDrain != 0) : g_bootLowLagDrain;
    if (g_lagMode > 0 || netActive) {
        const bool hz30 = melee_pace_target_hz() == 30;
        const bool flatMenu = vgx::menu60::g_flatNow.load(std::memory_order_acquire);
        const bool activeDrop = netActive || (drainOn && g_lagMode >= 1) || (!drainOn && g_lagMode == 1 && (hz30 || flatMenu));
        const bool canDrop = activeDrop && !overlay && !black && !imeOn && !radioOn;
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
            g_lag.drops_run = 0;
            const uint32_t standing = g_lag.want_drop;
            (void)melee_lag_should_drop(&g_lag, clampedPending, 0);
            if (!standing && g_lag.want_drop) ++g_lagStanding;
            if (g_lag.want_drop && !overlay && !black && !imeOn && !radioOn) {
                ++g_lagWould;
                g_lag.want_drop = 0;
            }
        } else {
            const uint32_t standing = g_lag.want_drop;
            doDrop = melee_lag_should_drop(&g_lag, clampedPending, canDrop ? 1 : 0) != 0;
            if (!standing && g_lag.want_drop) ++g_lagStanding;
        }
        if (++g_lagPresents % 1200u == 0) {
            melee_vita_log_info("[LAG] mode %d (net=%d): %u pictures, max waiting %u, standing %u, dropped %u, would drop %u",
                                g_lagMode, netActive ? 1 : 0, g_lagPresents, g_lag.max_pending, g_lagStanding, g_lag.dropped, g_lagWould);
        }
        if (doDrop) return ML_GXM_PRESENT_DROP;
    }

    if (overlay || black) {
        if (outOverlay) {
            if (overlay) {
                outOverlay->pixels = overlay->pub.pixels;
                outOverlay->width = static_cast<int>(overlay->pub.width);
                outOverlay->height = static_cast<int>(overlay->pub.height);
                outOverlay->stride_bytes = static_cast<int>(overlay->pub.stride);
                outOverlay->full_width = full;
            } else {
                std::memset(outOverlay, 0, sizeof *outOverlay);
            }
        }
        return ML_GXM_PRESENT_OVERLAY;
    }
    return ML_GXM_PRESENT_NORMAL;
}

void PostPresentCb(int /*directFlip*/) {
    playprogress::NotePresenting();
    g_swaps.fetch_add(1, std::memory_order_relaxed);
    if (melee_vita_watchdog_note_swap) melee_vita_watchdog_note_swap();
    vgx::prewarm::BeSwapped();
    g_lagLastSwapVc = static_cast<uint32_t>(sceDisplayGetVcount());
}

// ---- Direct GXM startup ----
bool g_started = false;
void (*g_kuFlush)(const void*, SceSize) = nullptr;

void GxmCacheFlush(const void* p, uint32_t bytes) {
    if (g_kuFlush && p && bytes) g_kuFlush(p, static_cast<SceSize>(bytes));
}

[[maybe_unused]] void OnShaderCompiled(uint32_t total) {
    // Only present the branded progress overlay when no mid-frame EFB scene is open (e.g. boot / sync compile bursts).
    if (!ml_gxm_scene_open()) playprogress::Show(total, total);
}

void GxmLogSink(const char* line) {
    if (!line) return;
    if (std::strstr(line, "failed") || std::strstr(line, "REFUSED") || std::strstr(line, "[gxm] up:") || std::strstr(line, "MSAA gate:"))
        melee_vita_log_boot("%s", line);
    else
        melee_vita_log_info("%s", line);
}

void LogMemory(const char* when) {
    SceKernelFreeMemorySizeInfo f{};
    f.size = sizeof f;
    sceKernelGetFreeMemorySize(&f);
    const struct mallinfo mi = mallinfo();
    melee_vita_log_boot("[gxm-host] memory %s: free user %u KiB, cdram %u KiB, phycont %u KiB; newlib heap: arena %u KiB, in use %u KiB, free %u KiB",
                        when, static_cast<unsigned>(f.size_user / 1024), static_cast<unsigned>(f.size_cdram / 1024),
                        static_cast<unsigned>(f.size_phycont / 1024), static_cast<unsigned>(mi.arena / 1024),
                        static_cast<unsigned>(mi.uordblks / 1024), static_cast<unsigned>(mi.fordblks / 1024));
}

// A texture pack (ux0: or uma0:data/melee-hd/textures) may fill the video memory: Auto 60 stays at 2x then (its 4x takes 6 MB and more time for each texel).
bool HasTexturePack() {
    for (const char* dir : {MELEE_HD_ROOT "/textures", "uma0:data/melee-hd/textures"}) {
        const SceUID d = sceIoDopen(dir);
        if (d < 0) continue;
        SceIoDirent e;
        std::memset(&e, 0, sizeof e);
        const bool any = sceIoDread(d, &e) > 0;
        sceIoDclose(d);
        if (any) return true;
    }
    return false;
}

bool StartGxm() {
    if (g_started) return true;
    LogMemory("before direct GXM");
    SceKernelFreeMemorySizeInfo fr{};
    fr.size = sizeof fr;
    sceKernelGetFreeMemorySize(&fr);

    // Ensure ux0:data/melee-hd exists for shader cache & ring sizing.
    sceIoMkdir(MELEE_HD_ROOT, 0777);

    // Probe kubridge (via kubridge_guard.cpp wraps) for optional zero-copy cached vertex arena flush (GXM_ARENA=1).
    const bool kuAllowed = EnvL("GXV_KUBRIDGE", 1, 0, 1) != 0;
    void (*kuFlushP)(const void*, SceSize) = &kuKernelFlushCaches;
    int (*kuClockP)(void) = &kuPowerGetSysClockFrequency;
    __asm__ volatile("" : "+r"(kuFlushP), "+r"(kuClockP));
    const int kuClock = (kuAllowed && kuClockP != nullptr) ? kuClockP() : -2;
    const bool kubridgeReady = kuAllowed && kuFlushP != nullptr && kuClock > 0;
    g_kuFlush = kubridgeReady ? kuFlushP : nullptr;
    melee_vita_log_boot("[gxm-host] kubridge probe (GXV_KUBRIDGE=%d): clock -> %d (%s)",
                        kuAllowed ? 1 : 0, kuClock, kubridgeReady ? "ready" : "absent");

    MlGxmConfig cfg;
    ml_gxm_config_defaults(&cfg);
    cfg.display_width = kScreenW;
    cfg.display_height = kScreenH;

    // Render resolution & MSAA from Melee options / environment.
    int rw = kScreenW, rh = kScreenH;
    if (const char* rs = std::getenv("GXV_RENDER_SIZE")) {
        int pw = 0, ph = 0;
        if (std::sscanf(rs, "%dx%d", &pw, &ph) == 2 && pw > 0 && ph > 0) { rw = pw; rh = ph; }
    }
    cfg.render_width = rw;
    cfg.render_height = rh;
    cfg.msaa = melee_options_effective_msaa();
    melee_options_note_texture_pack(HasTexturePack() ? 1 : 0);
    cfg.tier_4x = melee_options_auto_4x() ? 1 : 0;

    // Display buffers: 2 for Low Latency (performance_mode == 2) or explicit MELEE_VITA_BUFFERS=2; 3 for Auto 60 / Max Quality.
    const MeleeOptions* opt = melee_options_get();
    const int defaultBufs = (opt && opt->performance_mode == 2) ? 2 : 3;
    cfg.display_buffers = melee_cfg_int("MELEE_VITA_BUFFERS", defaultBufs) == 2 ? 2 : 3;
    // Flip pacing: Melee's display_taken_cb (melee_pace_display_gate) handles 30 Hz hold + 60 Hz flip gate; default vsync_interval=0.
    cfg.vsync_interval = melee_cfg_int("MELEE_GXM_VSYNC", 0);

    // Lag governor initialization.
    g_lagMode = static_cast<int>(melee_cfg_int("MELEE_LAG_GOV", 1));
    g_bootLowLagDrain = melee_options_low_lag_drain() != 0;
    melee_lag_init(&g_lag);

    // Lean CDRAM/LPDDR pool sizing for PS Home / LiveArea suspend-resume coexistence:
    // Leave param_buffer_mb (16) + 6 MiB system/LiveArea headroom + hardware JPEG reserve (GXV_THPHW_CDRAM_MIB, default 4 MiB).
    const uint32_t paramMb = static_cast<uint32_t>(EnvL("GXM_PARAM_MB", 16, 4, 32));
    cfg.param_buffer_mb = paramMb;
    const long jpegCdramMib = EnvL("GXV_THPHW_CDRAM_MIB", 4, 0, 32);
    const long cdramReserveMib = EnvL("GXV_VITA_CDRAM_RESERVE_MIB", static_cast<long>(paramMb) + 6 + jpegCdramMib, 8, 100);
    int64_t cdramMb = (static_cast<int64_t>(fr.size_cdram) >> 20) - cdramReserveMib;
    if (cdramMb < 48) cdramMb = 48;
    if (cdramMb > 88) cdramMb = 88;
    cfg.cdram_mb = static_cast<uint32_t>(EnvL("GXM_CDRAM_MB", static_cast<long>(cdramMb), 32, 112));
    cfg.lpddr_mb = static_cast<uint32_t>(EnvL("GXM_LPDDR_MB", 32, 16, 96));
    cfg.dyn_vertex_mb = static_cast<uint32_t>(EnvL("GXM_DYN_VERTEX_MB", 4, 2, 12));
    cfg.min_texture_headroom_mb = static_cast<uint32_t>(EnvL("GXM_TEX_HEADROOM_MB", 32, 16, 64));

    // Shader pack (card override in test builds, else read-only VPK), writable card cache, and uniform ring sizing file.
    if (melee_cfg_int("MELEE_SHADERPACK_OFF", 0) == 0) {
#ifndef MELEE_VITA_RELEASE
        FILE* ov = std::fopen(MELEE_HD_ROOT "/shaderpack.gxp", "rb");
        if (ov) {
            std::fclose(ov);
            cfg.shader_pack_path = MELEE_HD_ROOT "/shaderpack.gxp";
        } else {
            cfg.shader_pack_path = "app0:shaderpack/melee-hd.gxp";
        }
#else
        cfg.shader_pack_path = "app0:shaderpack/melee-hd.gxp";
#endif
    }
    cfg.shader_cache_path = MELEE_HD_ROOT "/gxm_shaders.gxc";
    cfg.sizing_path = MELEE_HD_ROOT "/gxm_sizing.txt";
    cfg.compile_shaders = 1;
#ifndef MELEE_VITA_RELEASE
    if (melee_cfg_int("MELEE_SHADER_HARVEST", 0) != 0) cfg.harvest_log = 1;
#endif

    // Callbacks into Melee platform / host.
    // Note: Do NOT wire playprogress::Show() to shader_compiled_hook during normal gameplay — async compiles
    // run on ml_gxm_shc with stand-ins and must never flash a 900 ms fullscreen fade-in/out mid-match.
    cfg.log = &GxmLogSink;
    // The display queue's callback runs on a system thread with a 4 KiB stack: only a flag may be read there. PrePresentCb (render thread) calls
    // melee_bootui_present_filter for every picture: it counts them for the launch guard, and the 300th deletes a file (about 5.4 KiB of stack in newlib).
    cfg.present_filter = &melee_bootui_owned;
    cfg.display_taken_cb = &LagDisplayTaken;
    cfg.pre_present_cb = &PrePresentCb;
    cfg.post_present_cb = &PostPresentCb;
    cfg.shader_compiled_hook = nullptr;
    cfg.cache_flush = kubridgeReady ? &GxmCacheFlush : nullptr;

    melee_vita_log_boot("[gxm-host] init direct sceGxm: %dx%d render, %dx%d display, MSAA %dx, buffers=%d, vsync=%d, cdram=%u MiB, lpddr=%u MiB, lag_gov=%d",
                        cfg.render_width, cfg.render_height, cfg.display_width, cfg.display_height, cfg.msaa,
                        cfg.display_buffers, cfg.vsync_interval, cfg.cdram_mb, cfg.lpddr_mb, g_lagMode);

    const int rc = ml_gxm_init(&cfg);
    if (rc < 0) {
        char msg[192];
        if (rc == -3)
            std::snprintf(msg, sizeof msg, "Direct GXM could not load libshacccg.suprx or app0:shaderpack/melee-hd.gxp (rc=%d). Install libshacccg.suprx via ShaRKBR33D.", rc);
        else
            std::snprintf(msg, sizeof msg, "Direct GXM initialization failed (rc=%d).", rc);
        melee_bootui_fatal(msg);
        return false;
    }

    LogMemory("after direct GXM");
    if (!std::getenv("GXV_TEXBUDGET")) vgx::SetTextureBudget(44ull * 1024 * 1024);
    if (np_vita_radio_dialog_prepare) np_vita_radio_dialog_prepare(true);

#ifndef MELEE_VITA_RELEASE
    // Offline shader pack compilation mode (MELEE_SHADERPACK_COMPILE=2): precompile ux0:data/melee-hd/shaderlist.mhs
    // into gxm_shaders.gxc and export clean ux0:data/melee-hd/shaderpack.gxp, then exit cleanly.
    if (melee_cfg_int("MELEE_SHADERPACK_COMPILE", 0) >= 2) {
        melee_vita_log_boot("[gxm-host] MELEE_SHADERPACK_COMPILE=2: compiling %s/shaderlist.mhs", MELEE_HD_ROOT);
        const int prc = ml_gxm_precompile_dump(MELEE_HD_ROOT "/shaderlist.mhs", [](uint32_t done, uint32_t total) {
            melee_bootui_shader_compiled(static_cast<unsigned>(done));
            melee_keep_awake_note_frame();
            if (done == total || (done % 50u) == 0u) {
                melee_vita_log_boot("[gxm-pack] visited %u / %u", done, total);
            }
        });
        const int erc = ml_gxm_export_pack(MELEE_HD_ROOT "/shaderpack.gxp");
        melee_vita_log_boot("[gxm-host] shaderpack: compile=2: exiting (precompile=%d export=%d)", prc, erc);
        if (melee_vita_log_stop) melee_vita_log_stop();
        sceKernelExitProcess(0);
    }
#endif

    // The multisampling's rules per performance mode (gxm_msaa_policy.h): Auto 60 takes 4x only where it cannot cost its 60 (or where the player chose it);
    // Max Quality holds 4x (its default) and gives it up only where it costs too much; any other level stays as it is.
    ml_gxm_set_autoq(melee_options_msaa_rules());

    // Register FP16 post-present EdgeAA+CAS / CAS-sharpen hooks.
    postfx::Init(opt);
    postfx::Prepare();
    vgx::gxm::SetPresentPostHooks(&postfx::PostActive, &postfx::PostDraw);

    g_started = true;
    return true;
}

// ---- Thread placement (vita_cores.h) ----
void PlaceRole(MeleeRole role, const char* what) {
    int mask = melee_cores_place_self(role);
    const bool core3 = mask != 0;
    int rc = 0;
    if (!mask) {
        mask = melee_cores_mask(role);
        rc = sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), mask);
    }
    if (role != MELEE_ROLE_VGX_FINISH) {
        if (const int ov = melee_cores_priority_override(role)) sceKernelChangeThreadPriority(0, ov);
    }
    melee_vita_log_info("[gxm-host] %s thread: affinity 0x%05X%s%s, priority 0x%X", what, static_cast<unsigned>(mask),
                        core3 ? " (the fourth core)" : "", rc < 0 ? " (REFUSED)" : "",
                        static_cast<unsigned>(sceKernelGetThreadCurrentPriority()));
}

void PlaceGxThread(int role) {
    PlaceRole(role == 0 ? MELEE_ROLE_VGX_FRONT : MELEE_ROLE_VGX_BACK, role == 0 ? "vgx front end" : "vgx back end");
#ifndef MELEE_VITA_RELEASE
    melee_pmu_note_thread(role == 0 ? "fe" : "be");
#endif
}

void PlaceFinisher(int /*core*/) {
    PlaceRole(MELEE_ROLE_VGX_FINISH, "vgx finishing");
    const int cur = sceKernelGetThreadCurrentPriority();
    const int ov = melee_cores_priority_override(MELEE_ROLE_VGX_FINISH);
    const int want = ov ? ov : cur - 1;
    if (want >= 0x40 && want <= 0xBF) sceKernelChangeThreadPriority(0, want);
    melee_vita_log_info("[gxm-host] vgx finishing thread: priority 0x%X%s",
                        static_cast<unsigned>(sceKernelGetThreadCurrentPriority()), ov ? " (prio_vgx_finish)" : "");
}

std::atomic<int> g_feTwoTid{-1};
int g_feTwoPrio = 0xA0, g_feTwoBoost = 0x8E;

int PlaceFeTwo(int core) {
    const int want = melee_cfg_int("fe2_core", core);
    int mask = 0;
    if (want == 3) {
        mask = melee_cores_place_self(MELEE_ROLE_VGX_FE2);
        if (!mask) { melee_vita_log_info("[gxm-host] fe2: fe2_core=3 unavailable"); return 0; }
    } else if (want == 1 || want == 2) {
        melee_fpu_thread_init();
        mask = want == 1 ? 0x20000 : 0x40000;
        if (sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), mask) < 0) return 0;
    } else {
        return 0;
    }
    int prio = sceKernelGetThreadCurrentPriority() + 2;
    if (prio < 0xA0) prio = 0xA0;
    if (const char* e = std::getenv("GXV_FE_TWOCORE_PRIO")) if (*e) prio = static_cast<int>(std::strtol(e, nullptr, 0));
    if (prio > 0xBF) prio = 0xBF;
    if (prio >= 0x40) sceKernelChangeThreadPriority(0, prio);
    g_feTwoPrio = sceKernelGetThreadCurrentPriority();
    int boost = 0x8E;
    if (const char* e = std::getenv("GXV_FE_TWOCORE_BOOST")) if (*e) boost = static_cast<int>(std::strtol(e, nullptr, 0));
    g_feTwoBoost = boost >= 0x40 && boost <= 0xBF ? boost : g_feTwoPrio;
    g_feTwoTid.store(sceKernelGetThreadId(), std::memory_order_relaxed);
    return 1;
}

} // namespace

extern "C" void port_vgx2_boost(int on) {
    const int tid = g_feTwoTid.load(std::memory_order_relaxed);
    if (tid < 0) return;
    if (on) sceKernelChangeThreadPriority(tid, g_feTwoBoost);
    else sceKernelChangeThreadPriority(0, g_feTwoPrio);
}

extern "C" void port_feprof_sampler_place(void) {
    int mask = melee_cores_place_self(MELEE_ROLE_VGX_FE2);
    if (!mask) {
        mask = melee_cores_mask(MELEE_ROLE_HELPER);
        sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), mask);
    }
    const int cur = sceKernelGetThreadCurrentPriority();
    if (cur >= 0x40 && cur < 0xBF) sceKernelChangeThreadPriority(0, 0xBF);
    if (!std::getenv("GXV_FEPROF_US")) setenv("GXV_FEPROF_US", "200", 0);
}

namespace vgx::host {
bool CreateContext() { return StartGxm(); }
} // namespace vgx::host

// ---- Public renderer link point (vita_renderer_link.h) ----
extern "C" int melee_hd_renderer_init(void) {
    melee_options_gfx_env();
    gxglue_config c{};
    int rw = kScreenW, rh = kScreenH;
    if (const char* rs = std::getenv("GXV_RENDER_SIZE")) {
        int pw = 0, ph = 0;
        if (std::sscanf(rs, "%dx%d", &pw, &ph) == 2 && pw >= 0 && ph >= 0) { rw = pw; rh = ph; }
    }
    c.render_width = rw;
    c.render_height = rh;
    c.efb_width = 640;
    c.efb_height = 480;
    c.auto_regions = 1;
    c.hash_always = melee_cfg_int("MELEE_GX_HASH_ALWAYS", 0) != 0;
    c.headless = 0;
    gxglue_set_thread_init(&PlaceGxThread);
    gxglue_set_game_thread_check(&melee_vita_os_on_game_thread);
    gxglue_set_copy_hook(&CopyHook);
    vgx::split::SetThreadInit(&PlaceFinisher);
    vgx::two::SetThreadInit(&PlaceFeTwo);
    const int rc = gxglue_init(&c);
    if (rc != 0) {
        melee_vita_log_boot("[gxm-host] gxglue_init failed: %d", rc);
        return -1;
    }
    melee_vita_log_boot("[gxm-host] direct-GXM renderer up (%s), %dx%d, hash_always=%d",
                        gxglue_threaded() ? "threaded FE(core2)->BE(core1)" : "inline", c.render_width, c.render_height, c.hash_always);
    return 0;
}

extern "C" void melee_hd_renderer_shutdown(void) {
    playprogress::Shutdown();
    gxglue_shutdown();
    if (g_started) {
        ml_gxm_wait_idle();
        postfx::Shutdown();
        ml_gxm_shutdown();
        g_started = false;
    }
}

extern "C" void melee_hd_renderer_deliver_irqs(void) { gxglue_deliver(); }

extern "C" void melee_hd_renderer_register_memory(void* base, uint32_t size) {
    const uint32_t phys = gxglue_add_region(base, size);
    melee_vita_log_info("[gxm-host] GX region %p + 0x%X -> logical 0x%08X", base, static_cast<unsigned>(size), static_cast<unsigned>(phys));
}

extern "C" void melee_hd_renderer_notify_write(const void* p, size_t n) { gxglue_notify_write(p, n); }
extern "C" void melee_hd_renderer_notify_free(const void* p, size_t n) { gxglue_notify_free(p, n); }
extern "C" void melee_hd_renderer_textures_dirty(void) { gxglue_invalidate_all(); }

extern "C" MeleeVideoImage* melee_hd_video_image_create(uint32_t width, uint32_t height) {
    Image* i = new (std::nothrow) Image();
    if (!i) return nullptr;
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
    if (gxglue_threaded()) gxglue_drain();
    else ml_gxm_wait_idle();
    {
        LazyLwLockGuard lock(g_imgMutex, "vgx_img");
        if (g_overlay == i) g_overlay = nullptr;
    }
    std::free(i->pub.pixels);
    delete i;
}

extern "C" void melee_hd_video_overlay_show(const MeleeVideoImage* image, int force_full_width) {
    LazyLwLockGuard lock(g_imgMutex, "vgx_img");
    g_overlay = image ? static_cast<Image*>(image->renderer_handle) : nullptr;
    g_overlayBlack = image == nullptr;
    g_overlayFull = force_full_width;
    if (image) melee_keep_awake_note_movie();
}

extern "C" void melee_hd_video_wait_idle(void) {
    if (gxglue_threaded()) gxglue_drain();
    else ml_gxm_wait_idle();
}

extern "C" void melee_vita_fastclock_note_resume(void) {
#if defined(__vita__)
    port::NoteSteadyClockResume();
#endif
}

extern "C" void melee_vita_gxm_power_suspend(void) {
    ml_gxm_on_power_suspend();
}

extern "C" void melee_vita_gxm_power_resume(void) {
    ml_gxm_on_power_resume();
    // Signal render thread via atomic epoch so PrePresentCb resyncs lag-governor state without data races.
    g_lagResumeEpoch.fetch_add(1u, std::memory_order_acq_rel);
}

extern "C" size_t melee_vita_gpu_mem_free(int type) {
    if (type == 0) {
        MlGxmInfo info{};
        ml_gxm_get_info(&info);
        return static_cast<size_t>(info.cdram_free_kb) * 1024u;
    }
    SceKernelFreeMemorySizeInfo f{};
    f.size = sizeof f;
    sceKernelGetFreeMemorySize(&f);
    return static_cast<size_t>(f.size_user);
}

// The game says which scene begins (gmvs.c fn_8016E730 for a match, gmscene.c gm_801A4D34 for the rest): the multisampling's results are kept by it.
// (0, 0, 0): a scene was left and the next one is not known yet.
// gmprewarm.c: how long the match's start waited for the prewarm pictures, and what the renderer still had then. One line a match, in release builds too.
extern "C" __attribute__((used)) void melee_prewarm_report(unsigned waitedMs, int done, unsigned feMs, unsigned beMs) {
    unsigned chunks = 0, jobs = 0;
    int fe = 0, be = 0;
    gxglue_busy(&chunks, &fe, &jobs, &be);
    melee_vita_log_warn("[prewarm] waited %u ms, %s (front end ran %u ms, back end %u ms; left: %u chunks, %u jobs, front %d, back %d)",
                        waitedMs, done ? "done" : "STILL BUSY", feMs, beMs, chunks, jobs, fe, be);
}
extern "C" __attribute__((used)) void vgx_melee_match(int stage, int players, int items) { ml_gxm_scene_match(stage, players, items); }
extern "C" __attribute__((used)) void vgx_melee_screen(int kind) { ml_gxm_scene_screen(kind); }

extern "C" void melee_vgx_clear_flat_menu(void) {
    vgx::menu60::g_flatNow.store(false, std::memory_order_release);
    vgx::menu60::g_resetReq.store(true, std::memory_order_release);
}

extern "C" void vgx_set_edge_aa_live(int on, int strength_1_to_10) {
    g_edgeAaLiveOn.store(on < 0 ? -1 : (on != 0 ? 1 : 0), std::memory_order_release);
    if (strength_1_to_10 < 0) {
        g_edgeAaLiveStr.store(-1, std::memory_order_release);
    } else {
        const int clamped = strength_1_to_10 < 1 ? 1 : (strength_1_to_10 > 10 ? 10 : strength_1_to_10);
        g_edgeAaLiveStr.store(clamped, std::memory_order_release);
    }
}

extern "C" void melee_vita_set_low_lag_drain(int on) {
    g_lowLagDrain.store(on ? 1 : 0, std::memory_order_release);
}
