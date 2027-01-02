// Texture upload: vgx TexUpload -> GXM texture memory. Power-of-two textures >= 8 texels go in swizzled (Morton) layout with their authored mip chain
// (the layout the GPU samples fastest and the only one MIRROR wrap works with); every other size is linear, level 0 only, rows padded to 8 texels.
// Formats: RGBA8 U8U8U8U8_ABGR, RGB565 U5U6U5_RGB, RGBA5551, RGBA4444, I8 U8_RRRR, DXT1/DXT5 UBC1/UBC3 (swizzled), LA88 native A8L8 (U8U8_GRRR).
#include "gxm_test_env.h"
#include "gxm_internal.h"
#include "gxm_copy.h"
#include "vgx_swizzle_layout.h"
#include <algorithm>
#include <cmath>
#include <malloc.h>
#include <cstdlib>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

namespace vgx { namespace gxm {
bool SurfaceNextCpuRead();
bool SurfaceWantsSwizzled(int w, int h, bool cpuRead);
bool SurfaceCreateEx(Surface& s, int w, int h, bool cpuRead, bool display, bool clear, bool r8 = false);
namespace {
// GXM_COPY_NOCLEAR: a new copy target is not zeroed by the CPU (video memory, uncached: ~1 MB per large copy): the copy's quad writes every
// texel right after. Matters whenever a destination changes size between copies (the surface is then made again each time).
bool CopyNoClear() {
    static const bool on = [] { const char* e = ML_TEST_ENV("GXM_COPY_NOCLEAR"); return !e || std::atoi(e) != 0; }();
    return on;
}
std::vector<Tex*> g_tex;
std::vector<uint8_t> g_targetTiled;
std::vector<uint8_t> g_tmp;
void EnsureTexSlot(uint32_t id) {
    if (g_tex.size() <= id) g_tex.resize(id + 256u, nullptr);
    if (g_targetTiled.size() <= id) g_targetTiled.resize(id + 256u, 0);
}
Tex* g_white = nullptr;
SceGxmTexture g_whiteTex;
Mem g_whiteMem;
bool g_whiteOk = false;

uint32_t Align8(uint32_t v) { return (v + 7u) & ~7u; }

// Morton-swizzle one level of bpp 1/2/4 texels (src tightly packed, dst the swizzled level)
void SwizzleLevel(const uint8_t* src, uint8_t* dst, uint32_t w, uint32_t h, uint32_t bpp) {
    if (bpp == 1) { swz::SwizzleU8(src, dst, w, h); return; }
    if (bpp == 2) { swz::SwizzleU16(src, dst, w, h); return; }
    if (bpp == 4) { swz::SwizzleU32(src, dst, w, h); return; }
    if (bpp == 8 && swz::IsPow2(w) && swz::IsPow2(h) && w <= 512u) { swz::SwizzleBlocks<8>(src, dst, w, h); return; }
    if (bpp == 16 && swz::IsPow2(w) && swz::IsPow2(h) && w <= 512u) { swz::SwizzleBlocks<16>(src, dst, w, h); return; }
    for (uint32_t y = 0; y < h; ++y)
        for (uint32_t x = 0; x < w; ++x) {
            const uint32_t i = swz::SwizzledIndex(x, y, w, h);
            std::memcpy(dst + static_cast<size_t>(i) * bpp, src + (static_cast<size_t>(y) * w + x) * bpp, bpp);
        }
}

// Cached staging buffer for one upload. Video memory is write-combined: a store of a few bytes at a time (the swizzle's pattern) is its slowest case, so each
// texture is built here in ordinary cached memory and then moved to video memory in one linear pass of 64-byte stores (what write-combining merges best).
// No DMA (Melee ships it off). Grows on demand; a very large one is not kept.
uint8_t* g_stage = nullptr;
size_t g_stageCap = 0;
constexpr size_t kStageKeep = 4u << 20;
uint8_t* StageGet(size_t bytes) {
    if (bytes > g_stageCap) {
        std::free(g_stage);
        g_stageCap = (bytes + 65535u) & ~static_cast<size_t>(65535);
        g_stage = static_cast<uint8_t*>(memalign(64, g_stageCap));
        if (!g_stage) g_stageCap = 0;
    }
    return g_stage;
}
void StageRelease() { if (g_stageCap > kStageKeep) { std::free(g_stage); g_stage = nullptr; g_stageCap = 0; } }
void CopyToGpu(void* dst, const void* src, size_t bytes) {
    BigCopy(dst, src, bytes);
}

bool CrispLodEnabled() {
    static const bool on = [] {
        const char* e = ML_TEST_ENV("GXM_CRISP_LOD");
        return !e || std::atoi(e) != 0;
    }();
    return on;
}

// GXM lod_bias is a 6-bit unsigned field (0..63) in 1/8-LOD steps where 31 == 0.0.
unsigned int EncodeGxmLodBias(float lodBias) {
    const int steps = static_cast<int>(std::lround(lodBias * 8.0f));
    return static_cast<unsigned int>(std::clamp(31 + steps, 0, 63));
}
}

const SceGxmTexture* TexWhite() {
    if (!g_white) {
        g_white = new Tex();
        if (MemAlloc(POOL_CDRAM, 256, 256, g_whiteMem)) {
            std::memset(g_whiteMem.ptr, 0xFF, 256);
            // 8x8 all-0xFF has identical bytes in swizzled layout, and swizzled supports REPEAT/MIRROR/CLAMP on retail GXM.
            g_whiteOk = sceGxmTextureInitSwizzled(&g_whiteTex, g_whiteMem.ptr, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, 8, 8, 0) >= 0;
            if (!g_whiteOk) MemFreeNow(g_whiteMem);
        }
    }
    return g_whiteOk ? &g_whiteTex : nullptr;
}

Tex* TexGet(uint32_t id) { return id < g_tex.size() ? g_tex[id] : nullptr; }

// Several EFB copies made in one scene (TexCreateTargetStack): their textures lie below each other in one linear surface, so each is a plain linear texture
// at an offset. The surface goes when the last texture that lies in it goes.
struct Stack { Surface s; std::vector<uint32_t> ids; std::vector<int> hs; int live = 0; };
static std::unordered_map<uint32_t, Stack*> g_stackOf;
static void StackLeave(uint32_t id) {
    auto it = g_stackOf.find(id);
    if (it == g_stackOf.end()) return;
    Stack* k = it->second;
    g_stackOf.erase(it);
    if (--k->live == 0) { SurfaceDestroy(k->s); delete k; }
}
Surface* TexCreateTargetStack(const uint32_t* ids, const int* hs, int n, int w) {
    if (n < 1) return nullptr;
    auto it = g_stackOf.find(ids[0]);
    if (it != g_stackOf.end()) {                       // the same copies as in the last picture: the same surface
        Stack* k = it->second;
        bool same = k->live == n && k->s.w == w && static_cast<int>(k->ids.size()) == n;
        for (int i = 0; same && i < n; ++i) same = k->ids[i] == ids[i] && k->hs[i] == hs[i];
        if (same) return &k->s;
    }
    int total = 0;
    for (int i = 0; i < n; ++i) total += hs[i];
    Stack* k = new Stack();
    if (!SurfaceCreateEx(k->s, w, total, true, false, false)) { delete k; return nullptr; }     // (true: never tiled, the parts are addressed by row)
    k->ids.assign(ids, ids + n); k->hs.assign(hs, hs + n);
    int y = 0;
    for (int i = 0; i < n; ++i) {
        EnsureTexSlot(ids[i]);
        TexFree(ids[i]);
        Tex* t = new Tex();
        t->w = static_cast<uint16_t>(w); t->h = static_cast<uint16_t>(hs[i]);
        t->valid = sceGxmTextureInitLinear(&t->gxm, static_cast<uint8_t*>(k->s.mem.ptr) + static_cast<size_t>(y) * k->s.stride * 4u, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, w, hs[i], 0) >= 0;
        g_tex[ids[i]] = t;
        g_stackOf[ids[i]] = k;
        ++k->live;
        y += hs[i];
    }
    ++PC.targetNew;
    return &k->s;
}
void TexFree(uint32_t id) {
    if (id >= g_tex.size() || !g_tex[id]) return;
    Tex* t = g_tex[id];
    StackLeave(id);
    if (t->surf) { SurfaceDestroy(*t->surf); delete t->surf; }
    MemFreeLater(t->mem);
    delete t;
    g_tex[id] = nullptr;
    if (id < g_targetTiled.size()) g_targetTiled[id] = 0;
}

void TexShutdown() {
    std::free(g_stage); g_stage = nullptr; g_stageCap = 0;
    for (uint32_t i = 0; i < g_tex.size(); ++i) TexFree(i);
    g_tex.clear();
    g_targetTiled.clear();
    std::vector<uint8_t>().swap(g_tmp);
    delete g_white; g_white = nullptr;
    MemFreeNow(g_whiteMem);
    g_whiteOk = false;
}

Tex* TexCreateTarget(uint32_t id, int w, int h, bool r8) {
    EnsureTexSlot(id);
    const bool cpuRead = SurfaceNextCpuRead();
    const bool wantSwizzled = SurfaceWantsSwizzled(w, h, cpuRead);
    if (g_tex[id] && g_tex[id]->surf && g_tex[id]->surf->w == w && g_tex[id]->surf->h == h && g_tex[id]->surf->swizzled == wantSwizzled &&
        g_tex[id]->surf->r8 == r8 && !(cpuRead && g_targetTiled[id])) {
        if (g_tex[id]->alphaOne) { g_tex[id]->gxm = g_tex[id]->surf->tex; g_tex[id]->alphaOne = false; }      // (TexReadAlphaOne was for the picture before)
        return g_tex[id];
    }
    Surface* s = new Surface();
    if (!SurfaceCreateEx(*s, w, h, cpuRead, false, cpuRead || !CopyNoClear(), r8)) { delete s; return nullptr; }
    TexFree(id);
    Tex* t = new Tex();
    t->surf = s;
    ++PC.targetNew;
    t->gxm = t->surf->tex;
    t->w = static_cast<uint16_t>(w); t->h = static_cast<uint16_t>(h);
    t->valid = true;
    t->swizzled = t->surf->swizzled;    // BindTexture keeps REPEAT / MIRROR for it
    g_tex[id] = t;
#if ML_GXM_ON_VITA
    g_targetTiled[id] = (!t->swizzled && !cpuRead &&(w & 31) == 0 && (h & 31) == 0 && w >= 32 && h >= 32 && w <= 4096 && h <= 4096) ? 1 : 0;
#else
    g_targetTiled[id] = 0;
#endif
    return t;
}

// A copy target drawn into directly for a copy whose only conversion is alpha = 1: its readers get the 1 from the texture's format. False: not with this surface.
bool TexReadAlphaOne(Tex& t) {
    if (!t.surf || t.surf->r8) return false;
    SceGxmTexture tex = t.surf->tex;
    if (sceGxmTextureSetFormat(&tex, SCE_GXM_TEXTURE_FORMAT_X8U8U8U8_1BGR) < 0) return false;
    t.gxm = tex;
    t.alphaOne = true;
    return true;
}

Tex* TexSwapTarget(uint32_t id) {
    EnsureTexSlot(id);
    Surface* s = new Surface();
    if (!EfbSwapColorTo(*s)) { delete s; return nullptr; }
    TexFree(id);
    Tex* t = new Tex();
    t->surf = s;
    t->gxm = s->tex;
    t->w = static_cast<uint16_t>(s->w); t->h = static_cast<uint16_t>(s->h);
    t->valid = true;
    g_tex[id] = t;
    return t;
}

void TexUploadCmd(const vgx::TexUpload& u) {
    if (u.levels.empty() || !u.width || !u.height) return;
    EnsureTexSlot(u.texId);
    uint32_t bpp = 4;
    SceGxmTextureFormat fmt = SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
    bool compressed = false, expandLa = false;
    switch (u.format) {
    case TF_RGBA8: break;
    case TF_DXT1: fmt = SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR; compressed = true; break;
    case TF_DXT5: fmt = SCE_GXM_TEXTURE_FORMAT_UBC3_ABGR; compressed = true; break;
#if ML_GXM_ON_VITA
    case TF_LA88: fmt = SCE_GXM_TEXTURE_FORMAT_A8L8; bpp = 2; break;       // native 2-bpp U8U8_GRRR: (L, A) -> (L, L, L, A)
#else
    case TF_LA88: expandLa = true; break;                                   // host stub fallback
#endif
    case TF_RGB565: fmt = SCE_GXM_TEXTURE_FORMAT_U5U6U5_RGB; bpp = 2; break;
    case TF_RGBA5551: fmt = SCE_GXM_TEXTURE_FORMAT_U5U5U5U1_RGBA; bpp = 2; break;
    case TF_RGBA4444: fmt = SCE_GXM_TEXTURE_FORMAT_U4U4U4U4_RGBA; bpp = 2; break;
    case TF_I8: fmt = SCE_GXM_TEXTURE_FORMAT_U8_RRRR; bpp = 1; break;
    default: return;
    }
    const uint32_t w = u.width, h = u.height;
    const uint32_t minDim = compressed ? 4u : 8u;
    const uint32_t maxDim = compressed ? 2048u : 1024u;
    const bool pot = swz::IsPow2(w) && swz::IsPow2(h) && w >= minDim && h >= minDim && w <= maxDim && h <= maxDim;
    const bool arbCompressed = compressed && !pot && w >= 4u && h >= 4u && w <= 2048u && h <= 2048u;
    const bool swizzle = pot || arbCompressed;
    auto nextPow2 = [](uint32_t v) {
        uint32_t p = 1;
        while (p < v) p <<= 1;
        return p;
    };
    unsigned nLevels = static_cast<unsigned>(u.levels.size());
    if (nLevels > swz::kMaxLevels) nLevels = swz::kMaxLevels;
    if (!swizzle || arbCompressed) nLevels = 1;

    // total bytes
    size_t total = 0;
    uint32_t off[swz::kMaxLevels] = {};
    uint32_t lw[swz::kMaxLevels], lh[swz::kMaxLevels];
    const uint32_t blockBytes = (fmt == SCE_GXM_TEXTURE_FORMAT_UBC1_ABGR) ? 8u : 16u;
    for (unsigned l = 0; l < nLevels; ++l) {
        lw[l] = (w >> l) ? (w >> l) : 1; lh[l] = (h >> l) ? (h >> l) : 1;
        off[l] = static_cast<uint32_t>(total);
        if (compressed) {
            const uint32_t bw = (lw[l] + 3u) / 4u, bh = (lh[l] + 3u) / 4u;
            const uint32_t sbw = arbCompressed ? nextPow2(bw) : (swizzle ? bw : ((bw + 1u) & ~1u));
            const uint32_t sbh = arbCompressed ? nextPow2(bh) : bh;
            total += static_cast<size_t>(sbw) * sbh * blockBytes;
        }
        else if (swizzle) total += static_cast<size_t>(lw[l]) * lh[l] * bpp;
        else total += static_cast<size_t>(Align8(lw[l])) * lh[l] * bpp;
    }
    ++PC.uploads; PC.uploadBytes += static_cast<uint32_t>(total);
    Mem mem;
    if (!MemAlloc(POOL_CDRAM, total, 256, mem)) { Log("[gxm] texture %u (%ux%u): out of GPU memory", u.texId, w, h); return; }

    // 1) build every level in cached staging memory (direct into video memory only if the staging buffer cannot be had)
    uint8_t* stage = StageGet(total);
    uint8_t* const base = stage ? stage : static_cast<uint8_t*>(mem.ptr);
    auto fillLevel = [&](unsigned l, uint8_t* dst, bool swz) {
        const uint8_t* src = u.levels[l].data();
        const size_t have = u.levels[l].size();
        if (expandLa) {
            const size_t npix = static_cast<size_t>(lw[l]) * lh[l];
            g_tmp.assign(npix * 4u, 0u);
            const size_t safePix = std::min(npix, have / 2u);
            const uint8_t* s = src;
            for (size_t i = 0; i < safePix; ++i) { const uint8_t L = s[2 * i], A = s[2 * i + 1]; g_tmp[4 * i] = g_tmp[4 * i + 1] = g_tmp[4 * i + 2] = L; g_tmp[4 * i + 3] = A; }
            src = g_tmp.data();
        }
        const size_t srcHave = expandLa ? g_tmp.size() : have;
        if (compressed) {
            const uint32_t bw = (lw[l] + 3u) / 4u, bh = (lh[l] + 3u) / 4u;
            const uint32_t sbw = swz ? (arbCompressed ? nextPow2(bw) : bw) : ((bw + 1u) & ~1u);
            const uint32_t sbh = (swz && arbCompressed) ? nextPow2(bh) : bh;
            const size_t need = static_cast<size_t>(sbw) * sbh * blockBytes;
            if (sbw != bw || sbh != bh || srcHave < need) {
                g_tmp.assign(need, 0u);
                const size_t rowBytes = static_cast<size_t>(bw) * blockBytes;
                const size_t dstRowBytes = static_cast<size_t>(sbw) * blockBytes;
                for (uint32_t y = 0; y < bh; ++y) {
                    const size_t roff = static_cast<size_t>(y) * rowBytes;
                    if (roff >= srcHave) break;
                    const size_t cp = std::min(rowBytes, srcHave - roff);
                    std::memcpy(g_tmp.data() + static_cast<size_t>(y) * dstRowBytes, src + roff, cp);
                }
                src = g_tmp.data();
            }
            if (swz) SwizzleLevel(src, dst, sbw, sbh, blockBytes);
            else std::memcpy(dst, src, need);
        } else if (swz) {
            const size_t need = static_cast<size_t>(lw[l]) * lh[l] * bpp;
            if (srcHave < need) {
                g_tmp.assign(need, 0u);
                if (srcHave) std::memcpy(g_tmp.data(), src, srcHave);
                src = g_tmp.data();
            }
            SwizzleLevel(src, dst, lw[l], lh[l], bpp);
        } else {
            const uint32_t rowB = lw[l] * bpp, stride = Align8(lw[l]) * bpp;
            for (uint32_t y = 0; y < lh[l]; ++y) {
                const size_t roff = static_cast<size_t>(y) * rowB;
                const size_t cp = roff < srcHave ? std::min<size_t>(rowB, srcHave - roff) : 0u;
                if (cp) std::memcpy(dst + static_cast<size_t>(y) * stride, src + roff, cp);
                if (cp < stride) std::memset(dst + static_cast<size_t>(y) * stride + cp, 0, stride - cp);
            }
        }
    };
    for (unsigned l = 0; l < nLevels; ++l) fillLevel(l, base + off[l], swizzle);
    // 2) one pass into video memory
    if (stage) CopyToGpu(mem.ptr, stage, total);

    // 3) texture descriptor: the result is checked. A refused swizzled init falls back to a linear level 0 (rows padded to 8 texels, as for any non-pot texture)
    if (expandLa) fmt = SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR;
    SceGxmTexture gt;
    bool usedSwizzle = swizzle;
    int rc = 0;
    if (arbCompressed) {
#if ML_GXM_ON_VITA
        rc = sceGxmTextureInitSwizzledArbitrary(&gt, mem.ptr, fmt, w, h, 0);
#else
        rc = sceGxmTextureInitSwizzled(&gt, mem.ptr, fmt, w, h, 0);
#endif
    } else if (swizzle) {
        rc = sceGxmTextureInitSwizzled(&gt, mem.ptr, fmt, w, h, nLevels > 1 ? nLevels : 0);
        if (rc < 0 && compressed && nLevels > 1) {
            nLevels = 1;
            rc = sceGxmTextureInitSwizzled(&gt, mem.ptr, fmt, w, h, 0);
        }
    } else {
        rc = sceGxmTextureInitLinear(&gt, mem.ptr, fmt, w, h, 0);
    }
    if (rc < 0 && swizzle) {
        const uint32_t bw0 = (lw[0] + 3u) / 4u, bh0 = (lh[0] + 3u) / 4u;
        const size_t linBytes = compressed
            ? static_cast<size_t>((bw0 + 1u) & ~1u) * bh0 * blockBytes
            : static_cast<size_t>(Align8(lw[0])) * lh[0] * bpp;
        if (linBytes <= total) {
            Log("[gxm] texture %u (%ux%u fmt %d): %s failed 0x%08x; falling back to linear, no mip chain", u.texId, w, h, static_cast<int>(u.format),
                arbCompressed ? "sceGxmTextureInitSwizzledArbitrary" : "sceGxmTextureInitSwizzled", static_cast<unsigned>(rc));
            nLevels = 1; usedSwizzle = false;
            fillLevel(0, base, false);
            if (stage) CopyToGpu(mem.ptr, stage, linBytes);
            rc = sceGxmTextureInitLinear(&gt, mem.ptr, fmt, w, h, 0);
        } else {
            Log("[gxm] texture %u (%ux%u fmt %d): %s failed 0x%08x; skipping linear fallback (%u > %u)", u.texId, w, h, static_cast<int>(u.format),
                arbCompressed ? "sceGxmTextureInitSwizzledArbitrary" : "sceGxmTextureInitSwizzled", static_cast<unsigned>(rc), static_cast<unsigned>(linBytes), static_cast<unsigned>(total));
        }
    }
    StageRelease();
    if (rc < 0) {
        Log("[gxm] texture %u (%ux%u fmt %d): sceGxmTextureInit failed 0x%08x; the upload is dropped (the previous texture, if any, stays)", u.texId, w, h, static_cast<int>(u.format), static_cast<unsigned>(rc));
        MemFreeNow(mem);
        return;
    }

    const bool hasMips = nLevels > 1;
    sceGxmTextureSetMinFilter(&gt, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMagFilter(&gt, SCE_GXM_TEXTURE_FILTER_LINEAR);
    sceGxmTextureSetMipFilter(&gt, hasMips ? SCE_GXM_TEXTURE_MIP_FILTER_ENABLED : SCE_GXM_TEXTURE_MIP_FILTER_DISABLED);
#if ML_GXM_ON_VITA
    if (hasMips) {
        sceGxmTextureSetLodBias(&gt, CrispLodEnabled() ? EncodeGxmLodBias(-0.5f) : 31u);
    }
#endif

    Tex* t = g_tex[u.texId] ? g_tex[u.texId] : new Tex();
    if (g_tex[u.texId]) { StackLeave(u.texId); if (t->surf) { SurfaceDestroy(*t->surf); delete t->surf; t->surf = nullptr; } MemFreeLater(t->mem); }
    g_tex[u.texId] = t;
    g_targetTiled[u.texId] = 0;
    t->mem = mem;
    t->gxm = gt;
    t->w = static_cast<uint16_t>(w); t->h = static_cast<uint16_t>(h);
    t->levels = static_cast<uint8_t>(nLevels);
    t->hasMips = nLevels > 1;
    t->autoMip = u.autoMip;
    t->swizzled = usedSwizzle;
    t->valid = true;
    t->format = u.format;
    t->drawnOk = false;
}

} }
