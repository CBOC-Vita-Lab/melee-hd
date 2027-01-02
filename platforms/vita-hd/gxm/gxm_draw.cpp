// Draw submission: pipeline cache (vertex programs per (vs, layout), fragment programs per (vs, fs, blend key)), render state, uniform blocks, textures,
// vertex/index memory and the back end's own utility quads. One sceGxmDraw per DrawRec; no hashing of attribute sets per draw (vitaGL does that).
#include "gxm_test_env.h"
#include "gxm_internal.h"
#include "gxm_copy.h"
#include "vgx_keys27.h"
#include "vgx_maskfull.h"
#include <algorithm>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

namespace vgx { namespace gxm {
uint16_t g_warmSerial = 1;           // counts the scenes (WarmSceneCheck)
namespace {

// ---- shader tables by vgx id
std::vector<Shader*> g_vsById, g_fsById;

// ---- smart 3-tier fallback stand-in index (per-VS ready FS list, Melee/Galaxy pattern)
struct StandInEntry {
    Shader* fs = nullptr;
    uint8_t texMask = 0;
    uint8_t nTev = 0;
    bool hasDiscard = false;
    uint64_t lastFrame = 0;
};
std::unordered_map<uint16_t, std::vector<StandInEntry>> g_standInByVs;
// What a draw whose program is not there yet (or never will be: no compiler) shows.  GXM_SMART_FALLBACK:
//   0  nothing
//   1  (default) the exact general form of the same key if one is loaded; else, for a solid (not blended, not alpha-tested) textured draw, its first
//      texture as it is (no tint or lighting); else nothing.  A blended or alpha-tested draw gets its shape from alpha its own TEV program computes
//      (constants, vertex alpha, another texture, the test's reference), which no stand-in knows: it is left out for those pictures, so it can never
//      show as a square.  GXM_STANDIN_CUT=1: those draws get their first texture too (the behaviour before 22 Dec).
//      Never another TEV program and never a flat colour.
//   2  the v1.0 behaviour: also another program of the same vertex shader (its colours are computed from this draw's constants: wrong
//      colours), and a grey flat stand-in.
int g_smartFallbackMode = -1;
int SmartFallbackMode() {
    if (g_smartFallbackMode < 0) {
        g_smartFallbackMode = 1;
        // Honour both GXM_SMART_FALLBACK and Safe Start / release config.txt GXV_MISS_STANDIN.
        if (const char* e = std::getenv("GXV_MISS_STANDIN")) g_smartFallbackMode = std::atoi(e);
        if (const char* e = std::getenv("GXM_SMART_FALLBACK")) g_smartFallbackMode = std::atoi(e);
    }
    return g_smartFallbackMode;
}
int g_standInMemo = -1;    // GXM_STANDIN_MEMO: a (vs, fs) pair already recorded this picture is not looked up again (same record either way)
bool StandInMemoOn() {
    if (g_standInMemo < 0) {
        g_standInMemo = 1;
        if (const char* e = ML_TEST_ENV("GXM_STANDIN_MEMO")) g_standInMemo = std::atoi(e) != 0 ? 1 : 0;
    }
    return g_standInMemo != 0;
}
// The flat grey proxy can stand for a solid surface only: a blended or alpha-tested draw (particle, glow, shadow, sprite)
// would show as a grey rectangle, so it is left out until its shader is ready. GXM_PROXY_ALL=1: proxy those too.
bool ProxyMayStandFor(const DrawRec& r, const Shader& fs) {
    static const bool all = [] { const char* e = ML_TEST_ENV("GXM_PROXY_ALL"); return e && std::atoi(e) != 0; }();
    return all || (!r.rs.blend && !fs.hasDiscard);
}
bool TexMayStandFor(const DrawRec& r, const Shader& fs) {
    static const bool cut = [] { const char* e = ML_TEST_ENV("GXM_STANDIN_CUT"); return e && std::atoi(e) != 0; }();
    return cut || (!r.rs.blend && !fs.hasDiscard);
}
bool TevRowsSafe(const Shader& fs, uint32_t ubRows) {
    if (fs.slot[US_TEV].wordOffset < 0 || fs.nTev == 0) return true;
    if (fs.tevGather) {
        const uint32_t n = std::min<uint32_t>(std::min<uint32_t>(fs.slot[US_TEV].rows, fs.nTev), 32u);
        for (uint32_t i = 0; i < n; ++i) {
            if (static_cast<uint32_t>(fs.tevSrc[i]) >= ubRows) return false;
        }
        return true;
    }
    return fs.nTev <= ubRows;
}
void StandInRecord(uint16_t vsId, Shader* fs) {
    if (SmartFallbackMode() < 2) return;      // (only mode 2's StandInPick reads the list)
    if (!fs || fs->failed || !fs->prog || fs->vgxId == 0xFFFF) return;
    const uint64_t stamp = ((G.frame + 1u) << 16) | vsId;
    if (fs->standInStamp == stamp && StandInMemoOn()) return;
    fs->standInStamp = stamp;
    std::vector<StandInEntry>& list = g_standInByVs[vsId];
    for (StandInEntry& e : list) {
        if (e.fs == fs) {
            e.lastFrame = G.frame;
            return;
        }
    }
    list.push_back(StandInEntry{fs, fs->texMask, fs->nTev, fs->hasDiscard, G.frame});
}
// one log line per fragment shader that a stand-in replaced (first 32): a picture with a stand-in in it can be told from a wrong picture
void NoteStandIn(uint16_t vsId, uint16_t fsId, const Shader& sub) {
    static std::unordered_map<uint32_t, uint8_t> seen;
    const uint32_t k = (static_cast<uint32_t>(vsId) << 16) | fsId;
    if (seen.size() >= 32u || !seen.emplace(k, 1).second) return;
    Log("[gxm] stand-in: picture %llu, vertex shader %u, fragment shader %u is not ready, drawn with %s", static_cast<unsigned long long>(G.frame), vsId, fsId, sub.vgxId == 0xFFFF ? "its first texture" : "its general form");
}
Shader* StandInPick(uint16_t vsId, const Shader* wantFs, uint32_t ubRows) {
    if (!wantFs) return nullptr;
    auto it = g_standInByVs.find(vsId);
    if (it == g_standInByVs.end()) return nullptr;
    Shader* best = nullptr;
    bool bestDiscardMatch = false;
    uint8_t bestGap = 0xFF;
    uint64_t bestFrame = 0;
    for (const StandInEntry& cand : it->second) {
        if (!cand.fs || cand.fs->failed || !cand.fs->prog || cand.fs == wantFs) continue;
        if (cand.texMask != wantFs->texMask) continue;
        if (cand.nTev > wantFs->nTev) continue;
        if (!TevRowsSafe(*cand.fs, ubRows)) continue;
        const bool discardMatch = (cand.hasDiscard == wantFs->hasDiscard);
        const uint8_t gap = static_cast<uint8_t>(wantFs->nTev - cand.nTev);
        bool better = false;
        if (!best) better = true;
        else if (discardMatch != bestDiscardMatch) better = discardMatch;
        else if (gap != bestGap) better = (gap < bestGap);
        else if (cand.lastFrame > bestFrame) better = true;
        if (better) {
            best = cand.fs;
            bestDiscardMatch = discardMatch;
            bestGap = gap;
            bestFrame = cand.lastFrame;
        }
    }
    return best;
}

// ---- pipelines
constexpr size_t kFrontCacheSize = 1024;
// The maps behind the front tables need a hash of their own: std::hash<uint64_t> is the value cut to size_t, 32 bits on the console, and the low 32 bits of these keys
// hold no shader id at all (VpKey, FpKey: layout / blend bits). Every program of a blend state stood in one bucket, and a look-up that missed the front table walked
// that list, with a software division a step (melee_hd.elf of 1.2 to 1.4: __aeabi_uidivmod on the low word).
struct ProgKeyHash {
    size_t operator()(uint64_t k) const noexcept {
        uint32_t h = (static_cast<uint32_t>(k) * 0x9E3779B1u) ^ (static_cast<uint32_t>(k >> 32) * 0x85EBCA6Bu);
        return static_cast<size_t>(h ^ (h >> 15));      // (32-bit: a 64-bit multiply is three on this core)
    }
};
inline size_t FrontIdx64(uint64_t k) { return ProgKeyHash{}(k) & (kFrontCacheSize - 1u); }
struct VpFront { uint64_t key = 0; SceGxmVertexProgram* vp = nullptr; };
struct FpFront { uint64_t key = 0; SceGxmFragmentProgram* fp = nullptr; };
VpFront g_vpFront[kFrontCacheSize];
FpFront g_fpFront[kFrontCacheSize];
std::unordered_map<uint64_t, SceGxmVertexProgram*, ProgKeyHash> g_vp;
std::unordered_map<uint64_t, SceGxmFragmentProgram*, ProgKeyHash> g_fp;
// A program the patcher refused is NOT cached as null: it is logged once per key (with the sceGxm error) and tried again after kProgRetryPictures pictures,
// so a transient refusal (patcher memory) does not remove the draw for the rest of the run. Until then its draws are dropped (counted as skipped).
std::unordered_map<uint64_t, uint64_t, ProgKeyHash> g_progFail;      // (key, kind bit) -> picture of the last failure
constexpr uint64_t kProgRetryPictures = 300;
bool ProgThrottled(uint64_t key) {
    auto it = g_progFail.find(key);
    return it != g_progFail.end() && G.frame < it->second + kProgRetryPictures;
}
void ProgFailed(uint64_t key, const char* what, int err) {
    if (g_progFail.find(key) == g_progFail.end()) Log("[gxm] %s program (key %016llx) refused by the shader patcher: 0x%08x; its draws are dropped, retry every %u pictures", what, static_cast<unsigned long long>(key), static_cast<unsigned>(err), static_cast<unsigned>(kProgRetryPictures));
    g_progFail[key] = G.frame;
}
Mem g_constMem;            // 64 bytes: the values of attributes a layout does not supply (nrm 0,0,1; colours 1,1,1,1; tex 0,0; tmi 60)
constexpr uint32_t kConstStride = 0;

struct PcRec;
struct StaticBuf {
    Mem vtx, idx; uint32_t gen = 0;
    // the precomputed draw this buffer was drawn with last, and what makes it that one (PcGet): a model part is a buffer with one draw, the same one every picture
    PcRec* pc = nullptr;
    const void* pcVp = nullptr;
    uint32_t pcVtxOff = 0, pcIdxOff = 0, pcIdxCnt = 0, pcPrim = 0;
};
std::vector<StaticBuf> g_static;

// ---- precomputed draws for static buffers (cached display lists): the vertex-stream / draw-parameter words of a (buffer, range, program) are encoded once
// (sceGxmPrecomputedDraw*) and replayed with sceGxmDrawPrecomputed, which skips sceGxmSetVertexStream + sceGxmDraw's encoding. The record holds the pointers of
// its buffer: a buffer that is replaced / freed gets a new generation, so its old records are never found again (they are dropped at the cap).
struct PcKey {
    uint32_t vbuf, gen, vtxOff, idxOff, idxCnt, prim;
    const void* vp;
    bool operator==(const PcKey& o) const { return vbuf == o.vbuf && gen == o.gen && vtxOff == o.vtxOff && idxOff == o.idxOff && idxCnt == o.idxCnt && prim == o.prim && vp == o.vp; }
};
struct PcKeyHash {
    size_t operator()(const PcKey& k) const {
        uint32_t h = k.vbuf * 0x9E3779B1u;
        h = (h ^ k.gen) * 0x85EBCA6Bu;
        h = (h ^ (h >> 15) ^ k.vtxOff) * 0xC2B2AE35u;
        h = (h ^ (h >> 13) ^ k.idxOff) * 0x9E3779B1u;
        h = (h ^ (h >> 15) ^ k.idxCnt) * 0x85EBCA6Bu;
        h = (h ^ (h >> 13) ^ static_cast<uint32_t>(reinterpret_cast<uintptr_t>(k.vp) >> 2) ^ (k.prim << 28)) * 0xC2B2AE35u;
        return static_cast<size_t>(h ^ (h >> 16));
    }
};
struct PcRec { SceGxmPrecomputedDraw pd; Mem mem; };
struct PcFront { PcKey key{}; PcRec* rec = nullptr; };
PcFront g_pcFront[kFrontCacheSize];
std::unordered_map<PcKey, PcRec*, PcKeyHash> g_pc;
constexpr size_t kPcMax = 4096;       // Melee 4096
int g_pcMode = -1;                    // 1 on, 0 off (config / GXM_PRECOMP / an error from the GPU library)
void PcClear() {
    for (PcFront& f : g_pcFront) f = PcFront{};
    for (StaticBuf& b : g_static) b.pc = nullptr;
    for (auto& kv : g_pc) { MemFreeLater(kv.second->mem); delete kv.second; }
    g_pc.clear();
}

// ---- per-picture memory
uint8_t* g_dynVtx = nullptr; uint8_t* g_dynIdx = nullptr;
size_t g_dynVtxBytes = 0, g_dynIdxBytes = 0;
uint64_t g_bufSerial = 0;
bool g_ringOk = false;
bool g_vtxInPlace = false;     // this picture's vertices are drawn from the front end's own arena (GXM_ARENA=1)

// ---- state cache
struct State {
    bool valid = false;
    const SceGxmVertexProgram* vp = nullptr;
    const SceGxmFragmentProgram* fp = nullptr;
    const Shader* vs = nullptr; const Shader* fs = nullptr;
    int cull = -1, depthTest = -1, depthFunc = -1, depthWrite = -1;
    float vp6[6] = {-1, -1, -1, -1, -1, -1};
    int clip[4] = {-9, -9, -9, -9};
    uint64_t texKey[16] = {};
    int prim = PRIM_TRIANGLES; int lineW = -1;                    // sceGxm draws lines / points only with the polygon mode set to match
    SceGxmTexture texBase[16] = {};     // the texture descriptor (address, size, format) the unit was bound from
    uint32_t texId[16] = {}, texBits[16] = {}; bool texSet[16] = {};
    const void* strm0 = nullptr; const void* strm1 = nullptr;     // vertex streams bound since the last program change
    // the programs the previous draw used (skips the two hash lookups of a draw that repeats them)
    const Shader* cvVs = nullptr; uint32_t cvLayout = 0; SceGxmVertexProgram* cvVp = nullptr;
    const Shader* cfVs = nullptr; const Shader* cfFs = nullptr; uint32_t cfKey = 0; SceGxmFragmentProgram* cfFp = nullptr;
    bool vtxDirty = true, fragDirty = true;
    RenderState rs; uint8_t rsPrim = 0; bool rsOk = false;        // the render state the fields above were set from: a draw with the very same one sets nothing
} S;

inline uint64_t VpKey(uint16_t vs, uint32_t layout, bool util) { return (static_cast<uint64_t>(vs) << 40) | (static_cast<uint64_t>(layout) << 8) | (util ? 1 : 0); }
inline uint64_t FpKey(uint16_t vs, uint16_t fs, uint32_t blend, SceGxmMultisampleMode ms, bool util) {
    const uint64_t msBits = static_cast<uint64_t>(ms) & 3ull;
    return (static_cast<uint64_t>(vs) << 48) | (static_cast<uint64_t>(fs) << 32) | (static_cast<uint64_t>(blend & 0x3FFF) << 8) | (msBits << 1) | (util ? 1 : 0);
}

SceGxmBlendFactor Factor(uint8_t f) {
    switch (f) {
    case BF_ZERO: return SCE_GXM_BLEND_FACTOR_ZERO;
    case BF_ONE: return SCE_GXM_BLEND_FACTOR_ONE;
    case BF_SRC_COLOR: return SCE_GXM_BLEND_FACTOR_SRC_COLOR;
    case BF_INV_SRC_COLOR: return SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_COLOR;
    case BF_SRC_ALPHA: return SCE_GXM_BLEND_FACTOR_SRC_ALPHA;
    case BF_INV_SRC_ALPHA: return SCE_GXM_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    case BF_DST_ALPHA: return SCE_GXM_BLEND_FACTOR_DST_ALPHA;
    case BF_INV_DST_ALPHA: return SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_ALPHA;
    case BF_DST_COLOR: return SCE_GXM_BLEND_FACTOR_DST_COLOR;
    default: return SCE_GXM_BLEND_FACTOR_ONE_MINUS_DST_COLOR;
    }
}
SceGxmDepthFunc DepthFn(uint8_t f) {
    switch (f) {
    case CMP_NEVER: return SCE_GXM_DEPTH_FUNC_NEVER;
    case CMP_LESS: return SCE_GXM_DEPTH_FUNC_LESS;
    case CMP_EQUAL: return SCE_GXM_DEPTH_FUNC_EQUAL;
    case CMP_LEQUAL: return SCE_GXM_DEPTH_FUNC_LESS_EQUAL;
    case CMP_GREATER: return SCE_GXM_DEPTH_FUNC_GREATER;
    case CMP_NEQUAL: return SCE_GXM_DEPTH_FUNC_NOT_EQUAL;
    case CMP_GEQUAL: return SCE_GXM_DEPTH_FUNC_GREATER_EQUAL;
    default: return SCE_GXM_DEPTH_FUNC_ALWAYS;
    }
}

// the vertex attribute descriptions of a (shader, layout) pair
SceGxmVertexProgram* GetVertexProgram(Shader& vs, uint32_t layoutMask, bool utility = false, const SceGxmVertexAttribute* uAttr = nullptr, unsigned uAttrN = 0, const SceGxmVertexStream* uStr = nullptr, unsigned uStrN = 0) {
    const uint64_t key = VpKey(vs.uid, layoutMask, utility);
    VpFront& fc = g_vpFront[FrontIdx64(key)];
    if (fc.vp && fc.key == key) return fc.vp;
    auto it = g_vp.find(key);
    if (it != g_vp.end()) { fc.key = key; fc.vp = it->second; return it->second; }
    if (ProgThrottled(key)) return nullptr;
    SceGxmVertexProgram* vp = nullptr;
    int err = 0;
    const double tp = CpT();
    if (utility) {
        if ((err = sceGxmShaderPatcherCreateVertexProgram(G.patcher, vs.id, uAttr, uAttrN, uStr, uStrN, &vp)) < 0) vp = nullptr;
    } else {
        const VtxLayout L = MakeLayout(layoutMask);
        SceGxmVertexAttribute a[AT_COUNT + 2];
        unsigned n = 0;
        auto add = [&](int loc, bool inLayout, uint16_t off, SceGxmAttributeFormat fmt, uint8_t comps, uint16_t constOff) {
            if (vs.attrReg[loc] < 0) return;
            SceGxmVertexAttribute& v = a[n++];
            v.streamIndex = inLayout ? 0 : 1;
            v.offset = inLayout ? off : constOff;
            v.format = static_cast<uint8_t>(fmt);
            v.componentCount = comps;
            v.regIndex = static_cast<uint16_t>(vs.attrReg[loc]);
        };
        add(AT_POS, true, 0, (L.mask & VL_QPOS) ? SCE_GXM_ATTRIBUTE_FORMAT_S16 : SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, 0);
        add(AT_NRM, (L.mask & VL_NRM) != 0, L.offNrm, (L.mask & VL_QNRM8) ? SCE_GXM_ATTRIBUTE_FORMAT_S8 : (L.mask & VL_QNRM) ? SCE_GXM_ATTRIBUTE_FORMAT_S16 : SCE_GXM_ATTRIBUTE_FORMAT_F32, 3, 0);
        add(AT_COL0, (L.mask & VL_COL0) != 0, L.offCol0, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 12);
        add(AT_COL1, (L.mask & VL_COL1) != 0, L.offCol1, SCE_GXM_ATTRIBUTE_FORMAT_U8N, 4, 16);
        for (int t = 0; t < 8; ++t)
            add(AT_TEX0 + t, (L.mask & (VL_TEX0 << t)) != 0, L.offTex[t], (t < 2 && (L.mask & VL_QTEX)) ? SCE_GXM_ATTRIBUTE_FORMAT_S16 : SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 24);
        add(AT_TMI0, (L.mask & VL_TMI) != 0, L.offTmi, SCE_GXM_ATTRIBUTE_FORMAT_U8, 4, 32);
        add(AT_TMI1, (L.mask & VL_TMI) != 0, static_cast<uint16_t>(L.offTmi + 4), SCE_GXM_ATTRIBUTE_FORMAT_U8, 4, 36);
        SceGxmVertexStream st[2];
        st[0].stride = L.stride; st[0].indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
        st[1].stride = kConstStride; st[1].indexSource = SCE_GXM_INDEX_SOURCE_INDEX_16BIT;
        if ((err = sceGxmShaderPatcherCreateVertexProgram(G.patcher, vs.id, a, n, st, 2, &vp)) < 0) vp = nullptr;
    }
    CpAdd(CP_PATCH, tp); ++PC.patched;
    if (!vp) { ProgFailed(key, "vertex", err); return nullptr; }
    g_progFail.erase(key);
    g_vp[key] = vp;
    fc.key = key; fc.vp = vp;
    return vp;
}

int g_twinMode = -1;             // MsaaTwin
SceGxmFragmentProgram* FragmentProgramFor(Shader& vs, Shader& fs, uint32_t blendKey, SceGxmMultisampleMode ms, bool utility) {
    const uint64_t key = FpKey(vs.uid, fs.uid, blendKey, ms, utility);
    FpFront& fc = g_fpFront[FrontIdx64(key)];
    if (fc.fp && fc.key == key) return fc.fp;
    auto it = g_fp.find(key);
    if (it != g_fp.end()) { fc.key = key; fc.fp = it->second; return it->second; }
    if (ProgThrottled(key ^ 0x8000000000000000ull)) return nullptr;
    // blendKey as vgx::BlendKey() packs it
    const bool blend = blendKey & 1;
    SceGxmBlendInfo bi;
    std::memset(&bi, 0, sizeof bi);
    uint8_t mask = 0;
    if (blendKey & (1u << 10)) mask |= SCE_GXM_COLOR_MASK_R | SCE_GXM_COLOR_MASK_G | SCE_GXM_COLOR_MASK_B;
    if (blendKey & (1u << 11)) mask |= SCE_GXM_COLOR_MASK_A;
    bi.colorMask = static_cast<SceGxmColorMask>(mask);
    if (blend) {
        const SceGxmBlendFunc fn = ((blendKey >> 1) & 1) ? SCE_GXM_BLEND_FUNC_REVERSE_SUBTRACT : SCE_GXM_BLEND_FUNC_ADD;
        const SceGxmBlendFactor s = Factor((blendKey >> 2) & 15), d = Factor((blendKey >> 6) & 15);
        bi.colorFunc = bi.alphaFunc = fn;
        bi.colorSrc = bi.alphaSrc = s;
        bi.colorDst = bi.alphaDst = d;
        const unsigned za = (blendKey >> 12) & 1;       // dstAlphaZero: 1 bit in the key (vgx: ZERO/ZERO or ONE/ZERO alpha factors; the shader writes the constant)
        if (za) {                                        // vgx RenderState::dstAlphaZero: 1 alpha factors ZERO/ZERO, 2 (bit 13 here) ONE/ZERO
            bi.alphaSrc = (blendKey & (1u << 13)) ? SCE_GXM_BLEND_FACTOR_ONE : SCE_GXM_BLEND_FACTOR_ZERO;
            bi.alphaDst = SCE_GXM_BLEND_FACTOR_ZERO;
        }
    } else {
        bi.colorFunc = bi.alphaFunc = SCE_GXM_BLEND_FUNC_NONE;
        bi.colorSrc = bi.alphaSrc = SCE_GXM_BLEND_FACTOR_ONE;
        bi.colorDst = bi.alphaDst = SCE_GXM_BLEND_FACTOR_ZERO;
    }
    SceGxmFragmentProgram* fp = nullptr;
    const double tp = CpT();
    const int err = sceGxmShaderPatcherCreateFragmentProgram(G.patcher, fs.id, SCE_GXM_OUTPUT_REGISTER_FORMAT_UCHAR4, ms,
                                                             (mask == 0xF && !blend) ? nullptr : &bi, vs.prog, &fp);
    CpAdd(CP_PATCH, tp); ++PC.patched;
    if (err < 0 || !fp) { ProgFailed(key ^ 0x8000000000000000ull, "fragment", err); return nullptr; }
    g_progFail.erase(key ^ 0x8000000000000000ull);
    g_fp[key] = fp;
    fc.key = key; fc.fp = fp;
    // (about 15 us a program; the scene that has to leave 4x finds all of them there: gxm_core.cpp SceneMsaaStep)
    if (ms == SCE_GXM_MULTISAMPLE_4X && g_twinMode >= 0 && CorePatcherRoom()) FragmentProgramFor(vs, fs, blendKey, static_cast<SceGxmMultisampleMode>(g_twinMode), utility);
    return fp;
}

SceGxmFragmentProgram* GetFragmentProgram(Shader& vs, Shader& fs, uint32_t blendKey, bool msaa, bool utility = false) {
    return FragmentProgramFor(vs, fs, blendKey, msaa ? G.msaa : SCE_GXM_MULTISAMPLE_NONE, utility);
}

// ---- uniforms
inline uint16_t F32ToF16(uint32_t x) {
    const uint32_t sign = (x >> 16) & 0x8000u;
    const uint32_t a = x & 0x7fffffffu;
    if (a >= 0x47800000u)
        return static_cast<uint16_t>(sign | (a > 0x7f800000u ? (0x7e00u | ((a & 0x7fffffu) >> 13)) : 0x7c00u));
    if (a >= 0x38800000u)
        return static_cast<uint16_t>(sign | ((a - 0x38000000u + 0xfffu + ((a >> 13) & 1u)) >> 13));
    if (a < 0x33000000u)
        return static_cast<uint16_t>(sign);
    const uint32_t m = (a & 0x7fffffu) | 0x800000u;
    const uint32_t sh = 126u - (a >> 23);
    return static_cast<uint16_t>(sign | ((m + (1u << (sh - 1)) - 1u + ((m >> sh) & 1u)) >> sh));
}

inline void F32ToF16Array(uint16_t* dst, const float* src, uint32_t countFloats) {
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    const uint32_t vecs = countFloats >> 2;
    if (vecs) {
        const uint32x4_t absmask = vdupq_n_u32(0x7fffffffu);
        const uint32x4_t signmask = vdupq_n_u32(0x80000000u);
        const uint32x4_t lo = vdupq_n_u32(0x38800000u);
        const uint32x4_t span = vdupq_n_u32(0x47800000u - 0x38800000u);
        const uint32x4_t rebias = vdupq_n_u32(0x38000000u - 0xfffu);
        const uint32x4_t one = vdupq_n_u32(1u);
        uint32x4_t bad = vdupq_n_u32(0u);
        uint16_t* d = dst;
        const uint32_t* s = reinterpret_cast<const uint32_t*>(src);
        for (uint32_t i = 0; i < vecs; ++i, s += 4, d += 4) {
            const uint32x4_t x = vld1q_u32(s);
            const uint32x4_t a = vandq_u32(x, absmask);
            const uint32x4_t sign = vshrq_n_u32(vandq_u32(x, signmask), 16);
            const uint32x4_t nz = vtstq_u32(a, a);
            const uint32x4_t out = vcgeq_u32(vsubq_u32(a, lo), span);
            bad = vorrq_u32(bad, vandq_u32(nz, out));
            const uint32x4_t odd = vandq_u32(vshrq_n_u32(a, 13), one);
            uint32x4_t r = vshrq_n_u32(vaddq_u32(vsubq_u32(a, rebias), odd), 13);
            r = vorrq_u32(vandq_u32(r, nz), sign);
            vst1_u16(d, vmovn_u32(r));
        }
        const uint32x2_t b2 = vorr_u32(vget_low_u32(bad), vget_high_u32(bad));
        if (__builtin_expect((vget_lane_u32(b2, 0) | vget_lane_u32(b2, 1)) != 0, 0)) {
            for (uint32_t i = 0; i < vecs * 4u; ++i) {
                uint32_t w;
                std::memcpy(&w, src + i, 4);
                dst[i] = F32ToF16(w);
            }
        }
    }
    for (uint32_t i = vecs << 2; i < countFloats; ++i) {
        uint32_t w;
        std::memcpy(&w, src + i, 4);
        dst[i] = F32ToF16(w);
    }
#else
    for (uint32_t i = 0; i < countFloats; ++i) {
        uint32_t w;
        std::memcpy(&w, src + i, 4);
        dst[i] = F32ToF16(w);
    }
#endif
}

inline void PutBlock(Shader& sh, int slot, const float* src, uint32_t floats) {
    const UniformSlot& s = sh.slot[slot];
    if (s.wordOffset < 0) return;
    const uint32_t cap = static_cast<uint32_t>(s.rows) * 4u;
    const uint32_t n = std::min(cap, floats);
    uint32_t* dst = sh.shadow.data() + s.wordOffset;
    if (s.half) {
        const uint32_t dstWords = (n + 1u) >> 1;
        if (static_cast<size_t>(s.wordOffset) + dstWords > sh.shadow.size()) return;
        F32ToF16Array(reinterpret_cast<uint16_t*>(dst), src, n);
        return;
    }
    if (static_cast<size_t>(s.wordOffset) + n > sh.shadow.size()) return;
    std::memcpy(dst, src, n * 4);
}
inline void PutGatheredBlock(Shader& sh, int slot, const float* uBase, size_t avail, const uint8_t* srcRows, uint32_t maxRows) {
    const UniformSlot& s = sh.slot[slot];
    if (s.wordOffset < 0) return;
    const uint32_t n = std::min<uint32_t>(s.rows, maxRows);
    if (!n) return;
    uint32_t* dst = sh.shadow.data() + s.wordOffset;
    if (s.half) {
        if (static_cast<size_t>(s.wordOffset) + static_cast<size_t>(n) * 2u > sh.shadow.size()) return;
        uint16_t* dst16 = reinterpret_cast<uint16_t*>(dst);
        for (uint32_t i = 0; i < n; ++i) {
            const size_t off = static_cast<size_t>(srcRows[i]) * 4u;
            if (off + 4u <= avail) F32ToF16Array(dst16 + i * 4u, uBase + off, 4u);
            else std::memset(dst16 + i * 4u, 0, 8);
        }
        return;
    }
    if (static_cast<size_t>(s.wordOffset) + static_cast<size_t>(n) * 4u > sh.shadow.size()) return;
    for (uint32_t i = 0; i < n; ++i) {
        const size_t off = static_cast<size_t>(srcRows[i]) * 4u;
        if (off + 4u <= avail) std::memcpy(dst + i * 4u, uBase + off, 16);
        else std::memset(dst + i * 4u, 0, 16);
    }
}
inline bool Changed(Shader& sh, int ub, uint32_t off) {
    if (sh.applied[ub] == off) return false;
    sh.applied[ub] = off;
    return true;
}
void UpdateVertexUniforms(Shader& vs, const CmdBuf& buf, const DrawRec& r, bool& dirty) {
    if (vs.lastBufStamp != g_bufSerial) { vs.lastBufStamp = g_bufSerial; for (uint32_t& a : vs.applied) a = kNoBlock; }
    const float* u = buf.uni.data();
    const size_t usize = buf.uni.size();
    auto ok = [&](int b, uint32_t words) { return r.ublock[b] != kNoBlock && static_cast<size_t>(r.ublock[b]) + words <= usize; };
    if (ok(UB_PROJ, 16) && vs.slot[US_PROJ].wordOffset >= 0 && Changed(vs, UB_PROJ, r.ublock[UB_PROJ])) { PutBlock(vs, US_PROJ, u + r.ublock[UB_PROJ], 16); dirty = true; }
    // (the front end stores only the rows the program reads, so a block near the end of the picture's values is shorter than its largest size. Asking for all of it
    //  left the last draws of a picture with the texture matrix of an earlier one: the water of m563 during its opening, sampled from where the camera had been)
    auto left = [&](int b) { return static_cast<uint32_t>(std::min<size_t>(usize - r.ublock[b], 4096)); };
    if (ok(UB_MV, 1) && vs.slot[US_MV].wordOffset >= 0 && Changed(vs, UB_MV, r.ublock[UB_MV])) { PutBlock(vs, US_MV, u + r.ublock[UB_MV], std::min(24u, left(UB_MV))); dirty = true; }
    if (ok(UB_TEXM, 1)) {
        if (vs.slot[US_TM].wordOffset >= 0 || vs.slot[US_PTM].wordOffset >= 0) {
            if (Changed(vs, UB_TEXM, r.ublock[UB_TEXM])) {
                const uint32_t n = left(UB_TEXM);
                PutBlock(vs, US_TM, u + r.ublock[UB_TEXM], std::min(96u, n));
                if (n > 96u) PutBlock(vs, US_PTM, u + r.ublock[UB_TEXM] + 96, std::min(96u, n - 96u));
                dirty = true;
            }
        }
    }
    // (as many rows as the program declares: 12 .. 192, the last for a skinned HSF mesh of up to 64 bones)
    const uint32_t palWords = vs.slot[US_PAL].wordOffset >= 0 ? vs.slot[US_PAL].rows * 4u : 0u;
    if (palWords && ok(UB_PAL, palWords) && Changed(vs, UB_PAL, r.ublock[UB_PAL])) { PutBlock(vs, US_PAL, u + r.ublock[UB_PAL], palWords); dirty = true; }
    if (r.ublock[UB_LIGHT] != kNoBlock && static_cast<size_t>(r.ublock[UB_LIGHT]) < usize && vs.slot[US_LT].wordOffset >= 0 && Changed(vs, UB_LIGHT, r.ublock[UB_LIGHT])) {
        const size_t base = r.ublock[UB_LIGHT];
        const size_t avail = usize - base;
        if (vs.ltGather) {
            PutGatheredBlock(vs, US_LT, u + base, avail, vs.ltSrc, 44u);
        } else {
            PutBlock(vs, US_LT, u + base, std::min<uint32_t>(176u, static_cast<uint32_t>(avail)));
        }
        dirty = true;
    }
}
void UpdateFragmentUniforms(Shader& fs, const CmdBuf& buf, const DrawRec& r, bool& dirty) {
    if (fs.lastBufStamp != g_bufSerial) { fs.lastBufStamp = g_bufSerial; for (uint32_t& a : fs.applied) a = kNoBlock; }
    if (r.ublock[UB_TEV] == kNoBlock || fs.slot[US_TEV].wordOffset < 0) return;
    const float* u = buf.uni.data();
    const size_t base = r.ublock[UB_TEV];
    if (base >= buf.uni.size()) return;
    const size_t avail = buf.uni.size() - base;
    if (!Changed(fs, UB_TEV, r.ublock[UB_TEV])) return;
    if (fs.tevGather) {
        PutGatheredBlock(fs, US_TEV, u + base, avail, fs.tevSrc, std::min<uint32_t>(fs.nTev, 32u));
    } else {
        PutBlock(fs, US_TEV, u + base, std::min<uint32_t>(112u, static_cast<uint32_t>(avail)));
    }
    dirty = true;
}
inline bool FlushUniforms(Shader& sh, bool vertex) {
    if (!sh.uniformBytes) return true;
    if (sh.shadow.size() * 4u < sh.uniformBytes) return false;
    void* buf = nullptr;
    const int r = vertex ? sceGxmReserveVertexDefaultUniformBuffer(G.ctx, &buf) : sceGxmReserveFragmentDefaultUniformBuffer(G.ctx, &buf);
    if (r < 0 || !buf) {
        static uint32_t logs = 0;
        if (logs < 8u) { ++logs; Log("[gxm] sceGxmReserve%sDefaultUniformBuffer failed 0x%08x (buf=%p)", vertex ? "Vertex" : "Fragment", static_cast<unsigned>(r), buf); }
        return false;
    }
    WriteCombineCopy(buf, sh.shadow.data(), sh.uniformBytes);
    PerfNoteUniform(vertex, sh.uniformBytes);
    return true;
}

// ---- textures
// A unit is left alone only when the very same texture (id and descriptor, so also its memory) with the same wrap / filter bits is bound. Until 22 Dec one 64-bit
// key was (id << 32) ^ (address << 20): two textures with ids i, i+1 whose memory lies 4096 bytes apart got the same key, the second one was never bound and
// its draw showed the first one. GXM_TEXKEY=0: that old test (to see the difference); the log names the first 16 pairs the old test would have mixed up.
bool TexKeyExact() {
    static const bool on = [] { const char* e = ML_TEST_ENV("GXM_TEXKEY"); return !e || std::atoi(e) != 0; }();
    return on;
}
inline bool EqWords(const void* a, const void* b, size_t words) {
    const uint32_t *x = static_cast<const uint32_t*>(a), *y = static_cast<const uint32_t*>(b);
    uint32_t d = 0;
    for (size_t i = 0; i < words; ++i) d |= x[i] ^ y[i];
    return d == 0;
}
// GXM_DRAWMEMO=0: neither the repeated render state nor a texture's finished descriptor is remembered (same calls either way, only worked out again)
bool DrawMemoOn() {
    static const bool on = [] { const char* e = ML_TEST_ENV("GXM_DRAWMEMO"); return !e || std::atoi(e) != 0; }();
    return on;
}
// SGX543 hardware anisotropic filtering (GXV_ANISO=0|2|3, GXV_VGL_ANISO_SCOPE=1, GXV_ANISO_MINSIZE=64).
uint32_t g_anisoFilter = 0;
bool g_anisoScope = true;
uint16_t g_anisoMinSize = 64;
bool g_anisoInited = false;
void AnisoInit() {
    if (g_anisoInited) return;
    g_anisoInited = true;
    g_anisoFilter = 0;
    g_anisoScope = true;
    g_anisoMinSize = 64;
    if (const char* e = std::getenv("GXV_ANISO"); e && *e) {
        const int v = std::atoi(e);
        g_anisoFilter = (v == 2 || v == 3) ? static_cast<uint32_t>(v) : 0u;
    }
    if (const char* e = std::getenv("GXV_VGL_ANISO_SCOPE"); e && *e) {
        g_anisoScope = std::atoi(e) != 0;
    }
    if (const char* e = std::getenv("GXV_ANISO_MINSIZE"); e && *e) {
        g_anisoMinSize = static_cast<uint16_t>(std::clamp(std::atoi(e), 0, 4096));
    }
    if (g_anisoFilter) {
        Log("[gxm] SGX543 hardware AF: mode %u (scope=%d, minSize=%u)",
            g_anisoFilter, g_anisoScope ? 1 : 0, static_cast<unsigned>(g_anisoMinSize));
    }
}
void BindTexture(Shader& fs, int map, const TexBind& tb, bool allowAniso) {
    const int unit = fs.samplerUnit[map];
    if (unit < 0 || unit >= 16) return;
    const Tex* t = tb.texId ? TexGet(tb.texId) : nullptr;
    const SceGxmTexture* baseTex = (t && t->valid) ? &t->gxm : TexWhite();
    if (!baseTex) return;
    const bool swiz = (t && t->valid) ? t->swizzled : true;
    if (!swiz && (tb.wrapS == WRAP_MIRROR || tb.wrapT == WRAP_MIRROR)) {
        static uint32_t logs = 0;       // a texture that GX would mirror and this draw clamps: which one (only twiddled ones can mirror)
        if (logs < 8u) { ++logs; Log("[gxm] texture %u (%ux%u) asks for mirror but is not twiddled: clamped", tb.texId, t->w, t->h); }
    }
    const bool autoMip = t && t->valid && t->hasMips && t->autoMip && (tb.minFilter == FILT_LINEAR || tb.minFilter == FILT_NEAR);
    uint64_t key = (static_cast<uint64_t>(tb.texId) << 32) | (tb.wrapS) | (tb.wrapT << 2) | (tb.minFilter << 4) | (tb.magFilter << 8) | (static_cast<uint32_t>(static_cast<uint8_t>(tb.lodSteps)) << 12);
    if (t && t->valid) key ^= static_cast<uint64_t>(reinterpret_cast<uintptr_t>(t->mem.ptr)) << 20;
    const uint32_t bits = static_cast<uint32_t>(tb.wrapS) | (static_cast<uint32_t>(tb.wrapT) << 2) | (static_cast<uint32_t>(tb.minFilter) << 4) | (static_cast<uint32_t>(tb.magFilter) << 8) |
                          (static_cast<uint32_t>(static_cast<uint8_t>(tb.lodSteps)) << 12) | (autoMip ? (1u << 20) : 0u) | (allowAniso ? (1u << 21) : 0u);
    const bool same = S.texSet[unit] && S.texId[unit] == tb.texId && S.texBits[unit] == bits && EqWords(&S.texBase[unit], baseTex, sizeof(SceGxmTexture) / 4);
    const bool oldSame = S.texKey[unit] == key && key;
    if (TexKeyExact() ? same : oldSame) return;
    if (oldSame && !same) {
        static uint32_t logs = 0;
        if (logs < 16u) { ++logs; Log("[gxm] texkey: unit %d wants texture %u (%ux%u); the old test would have left texture %u there", unit, tb.texId, t ? t->w : 0u, t ? t->h : 0u, S.texId[unit]); }
    }
    SceGxmTexture tex;
    Tex* const memo = t && t->valid && DrawMemoOn() ? const_cast<Tex*>(t) : nullptr;
    if (memo && memo->drawnOk && memo->drawnBits == bits && EqWords(&memo->drawnBase, baseTex, sizeof(SceGxmTexture) / 4)) tex = memo->drawn;
    else {
        tex = *baseTex;
        auto addr = [&](uint8_t w) {
            if (!swiz && w == WRAP_MIRROR) return SCE_GXM_TEXTURE_ADDR_CLAMP;      // (REPEAT is valid on a linear texture; the front end asks for it only where GX does: GXV_NPOT_REPEAT)
            return w == WRAP_REPEAT ? SCE_GXM_TEXTURE_ADDR_REPEAT : w == WRAP_MIRROR ? SCE_GXM_TEXTURE_ADDR_MIRROR : SCE_GXM_TEXTURE_ADDR_CLAMP;
        };
        if (sceGxmTextureSetUAddrMode(&tex, addr(tb.wrapS)) < 0) sceGxmTextureSetUAddrMode(&tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
        if (sceGxmTextureSetVAddrMode(&tex, addr(tb.wrapT)) < 0) sceGxmTextureSetVAddrMode(&tex, SCE_GXM_TEXTURE_ADDR_CLAMP);
        const bool minLin = tb.minFilter == FILT_LINEAR || tb.minFilter == FILT_LIN_MIP_NEAR || tb.minFilter == FILT_LIN_MIP_LIN;
        const bool mip = t && t->valid && t->hasMips && (tb.minFilter >= FILT_NEAR_MIP_NEAR || autoMip);
        sceGxmTextureSetMinFilter(&tex, minLin ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetMagFilter(&tex, tb.magFilter == FILT_NEAR ? SCE_GXM_TEXTURE_FILTER_POINT : SCE_GXM_TEXTURE_FILTER_LINEAR);
        // The mip filter blends two levels (a second fetch); without it the nearest level is used. GXM_TRILINEAR: 1 (default) blends where the game asks for it
        // (GX_*_MIP_LIN) or on GXV_AUTOMIP chains, 0 never (a little cheaper, a level's edge can show on floors), 2 for every texture with levels (as until 22 Dec).
        static const int tri = [] { const char* e = ML_TEST_ENV("GXM_TRILINEAR"); return e ? std::atoi(e) : 1; }();
        const bool blend = mip && tri != 0 && (tri == 2 || autoMip || tb.minFilter == FILT_NEAR_MIP_LIN || tb.minFilter == FILT_LIN_MIP_LIN);
        sceGxmTextureSetMipFilter(&tex, blend ? SCE_GXM_TEXTURE_MIP_FILTER_ENABLED : SCE_GXM_TEXTURE_MIP_FILTER_DISABLED);
#if ML_GXM_ON_VITA
        if (g_anisoFilter && blend && minLin && (!g_anisoScope || allowAniso) && t && std::max(t->w, t->h) >= g_anisoMinSize) {
            // Control Word 0 bits 11:10 (generic.min_filter): 2 or 3 selects SGX543 hardware anisotropic minification.
            tex.generic.min_filter = g_anisoFilter & 3u;
        }
        if (mip && tb.lodSteps != 0) {
            const int baseBias = static_cast<int>(sceGxmTextureGetLodBias(&tex));
            const int biased = std::clamp(baseBias + static_cast<int>(tb.lodSteps), 0, 63);
            sceGxmTextureSetLodBias(&tex, static_cast<uint32_t>(biased));
        }
#endif
        if (memo) { memo->drawn = tex; memo->drawnBase = *baseTex; memo->drawnBits = bits; memo->drawnOk = true; }
    }
    const int sr = sceGxmSetFragmentTexture(G.ctx, static_cast<unsigned>(unit), &tex);
    if (sr < 0) {
        static uint32_t logs = 0;
        if (logs < 8u) { ++logs; Log("[gxm] sceGxmSetFragmentTexture(unit=%d) failed 0x%08x", unit, static_cast<unsigned>(sr)); }
        S.texKey[unit] = 0; S.texSet[unit] = false;
        return;
    }
    S.texKey[unit] = key; S.texSet[unit] = true; S.texId[unit] = tb.texId; S.texBits[unit] = bits; S.texBase[unit] = *baseTex;
}

DrawTargetXform g_xform;

// ---- state
bool SetRenderState(const RenderState& rs, uint8_t prim) {
    static_assert(sizeof(RenderState) % 4 == 0 && alignof(RenderState) >= 4, "compared as words");
    if (S.rsOk && S.rsPrim == prim && EqWords(&rs, &S.rs, sizeof rs / 4)) return true;    // (EFB size, scene and scissor mask changes all go through InvalidateState)
    // viewport (EFB pixels -> render target or isolated pass surface pixels), GL-style depth range
    const int ew = EfbW(), eh = EfbH();
    const int tw = g_xform.active ? g_xform.targetW : G.rtW;
    const int th = g_xform.active ? g_xform.targetH : G.rtH;
    if (ew <= 0 || eh <= 0 || tw <= 0 || th <= 0) return false;
    const float sx = g_xform.active ? g_xform.sx : (static_cast<float>(G.rtW) / static_cast<float>(ew));
    const float sy = g_xform.active ? g_xform.sy : (static_cast<float>(G.rtH) / static_cast<float>(eh));
    const float ox = g_xform.active ? g_xform.ox : 0.f;
    const float oy = g_xform.active ? g_xform.oy : 0.f;
    const float dx = g_xform.active ? g_xform.dx : 0.f;
    const float dy = g_xform.active ? g_xform.dy : 0.f;
    const int minX = g_xform.active ? g_xform.clipX0 : 0;
    const int minY = g_xform.active ? g_xform.clipY0 : 0;
    const int maxX = g_xform.active ? g_xform.clipX1 : (G.rtW - 1);
    const int maxY = g_xform.active ? g_xform.clipY1 : (G.rtH - 1);
    int c[4] = {
        static_cast<int>((rs.scX - ox) * sx + dx),
        static_cast<int>((rs.scY - oy) * sy + dy),
        static_cast<int>((rs.scX + rs.scW - ox) * sx + dx + 0.5f) - 1,
        static_cast<int>((rs.scY + rs.scH - oy) * sy + dy + 0.5f) - 1
    };
    c[0] = std::max(minX, c[0]); c[1] = std::max(minY, c[1]); c[2] = std::min(maxX, c[2]); c[3] = std::min(maxY, c[3]);
    if (c[2] < c[0] || c[3] < c[1] || c[0] >= tw || c[1] >= th) return false;
#ifndef MELEE_VITA_RELEASE
    // GXM_DIAG=1 (a measurement, the picture is gone): every draw is clipped to one tile, so what is left of the GPU time is vertex work, tiling and the scenes themselves
    static const bool diagClip = [] { const char* e = ML_TEST_ENV("GXM_DIAG"); return e && std::atoi(e) == 1; }();
    if (diagClip) { c[0] = c[1] = 0; c[2] = c[3] = 31; }
#endif
    ScissorMaskWant(c);         // first: it resets the cached state below when it has to draw
    // cull: GX front = clockwise on screen; vgx's projection already flips Y for the GL back end, and this back end keeps that convention
    // (positive viewport Y scale), so GL's "front = CCW, cull BACK" becomes SCE_GXM_CULL_CCW
    int cull = rs.cull == CULL_BACK ? SCE_GXM_CULL_CCW : rs.cull == CULL_FRONT ? SCE_GXM_CULL_CW : SCE_GXM_CULL_NONE;
    if (prim != PRIM_TRIANGLES) cull = SCE_GXM_CULL_NONE;
    if (S.cull != cull) { sceGxmSetCullMode(G.ctx, static_cast<SceGxmCullMode>(cull)); S.cull = cull; }
    const int dt = rs.depthTest ? 1 : 0;
    const int df = dt ? static_cast<int>(rs.depthFunc) : static_cast<int>(CMP_ALWAYS);
    const int dw = (dt && rs.depthWrite) ? 1 : 0;
    if (S.depthFunc != df) { sceGxmSetFrontDepthFunc(G.ctx, DepthFn(static_cast<uint8_t>(df))); sceGxmSetBackDepthFunc(G.ctx, DepthFn(static_cast<uint8_t>(df))); S.depthFunc = df; }
    if (S.depthWrite != dw) {
        const SceGxmDepthWriteMode m = dw ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED;
        sceGxmSetFrontDepthWriteEnable(G.ctx, m); sceGxmSetBackDepthWriteEnable(G.ctx, m);
        S.depthWrite = dw;
    }
    const float xs = rs.vpW * sx * 0.5f, ys = rs.vpH * sy * 0.5f;
    const float v[6] = {(rs.vpX - ox) * sx + dx + xs, xs, (rs.vpY - oy) * sy + dy + ys, ys, (rs.zFar + rs.zNear) * 0.5f, (rs.zFar - rs.zNear) * 0.5f};
    if (std::memcmp(v, S.vp6, sizeof v)) { sceGxmSetViewport(G.ctx, v[0], v[1], v[2], v[3], v[4], v[5]); std::memcpy(S.vp6, v, sizeof v); }
    if (std::memcmp(c, S.clip, sizeof c)) { sceGxmSetRegionClip(G.ctx, SCE_GXM_REGION_CLIP_OUTSIDE, static_cast<uint32_t>(c[0]), static_cast<uint32_t>(c[1]), static_cast<uint32_t>(c[2]), static_cast<uint32_t>(c[3])); std::memcpy(S.clip, c, sizeof c); }
    S.rs = rs; S.rsPrim = prim; S.rsOk = DrawMemoOn();
    return true;
}

// Lines and points need the polygon mode set to match the primitive (vitaGL does it for every such draw, shared.h gl_primitive_to_gxm) and a width of their
// own (GX: 1/6 EFB pixel; whole pixels 1..16 here). Rare in this game: the front end widens the lines it decodes itself to quads.
void SetPrimState(const DrawRec& r) {
    if (S.prim != r.prim) {
        const SceGxmPolygonMode m = r.prim == PRIM_LINES ? SCE_GXM_POLYGON_MODE_LINE : r.prim == PRIM_POINTS ? SCE_GXM_POLYGON_MODE_POINT_01UV : SCE_GXM_POLYGON_MODE_TRIANGLE_FILL;
        sceGxmSetFrontPolygonMode(G.ctx, m); sceGxmSetBackPolygonMode(G.ctx, m);
        S.prim = r.prim;
    }
    if (r.prim == PRIM_TRIANGLES) return;
    const int w = std::clamp(static_cast<int>(r.rs.lineWidth6 / 6.0f * static_cast<float>(G.rtH) / static_cast<float>(std::max(1, EfbH())) + 0.5f), 1, 16);
    if (S.lineW != w) { sceGxmSetFrontPointLineWidth(G.ctx, static_cast<unsigned>(w)); sceGxmSetBackPointLineWidth(G.ctx, static_cast<unsigned>(w)); S.lineW = w; }
}

const char* kUtilVsPass =
    "attribute vec4 a_pos;\nattribute vec2 a_tex0;\nvarying vec2 v_tex0;\n"
    "void main(){ gl_Position = vec4(a_pos.xyz, 1.0); v_tex0 = a_tex0; }\n";
const char* kUtilFsCopy =    // out = M * c + add (vgx CopyTexCmd::mat rows in u_a..u_d, add in u_e)
    "precision mediump float;\nuniform sampler2D u_src;\nuniform vec4 u_a;\nuniform vec4 u_b;\nuniform vec4 u_c;\nuniform vec4 u_d;\nuniform vec4 u_e;\nvarying vec2 v_tex0;\n"
    "void main(){ vec4 c = texture2D(u_src, v_tex0); gl_FragColor = vec4(dot(u_a, c), dot(u_b, c), dot(u_c, c), dot(u_d, c)) + u_e; }\n";
const char* kUtilFsPlain = "precision mediump float;\nuniform sampler2D u_src;\nvarying vec2 v_tex0;\nvoid main(){ gl_FragColor = vec4(texture2D(u_src, v_tex0).rgb, 1.0); }\n";
const char* kUtilFsPassthrough = "precision mediump float;\nuniform sampler2D u_src;\nvarying vec2 v_tex0;\nvoid main(){ gl_FragColor = texture2D(u_src, v_tex0); }\n";
const char* kUtilFsColor = "precision mediump float;\nuniform vec4 u_a;\nvarying vec2 v_tex0;\nvoid main(){ gl_FragColor = u_a; }\n";
const char* kProxyFsFlat = "precision mediump float;\nvoid main(){ gl_FragColor = vec4(0.55, 0.55, 0.55, 1.0); }\n";
const char* kProxyVsPos =
    "attribute vec4 a_pos;\nuniform mat4 u_proj;\nuniform vec4 u_mv[3];\n"
    "void main(){ vec4 p = vec4(a_pos.xyz, 1.0); vec3 eye = vec3(dot(u_mv[0], p), dot(u_mv[1], p), dot(u_mv[2], p)); gl_Position = u_proj * vec4(eye, 1.0); }\n";
const char* kStandInFsTex = "precision mediump float;\nuniform sampler2D u_tex0;\nvarying vec2 v_tex0;\nvoid main(){ gl_FragColor = texture2D(u_tex0, v_tex0); }\n";
const char* kStandInFsTexCut = "precision mediump float;\nuniform sampler2D u_tex0;\nvarying vec2 v_tex0;\n"
    "void main(){ vec4 c = texture2D(u_tex0, v_tex0); if (c.a < 0.5) discard; gl_FragColor = c; }\n";
Shader *g_standInTex, *g_standInTexCut;
bool g_maskFull = false;
void WarmLoad();   // the pre-warm list, below
Shader *g_uVs, *g_uFsCopy, *g_uFsPlain, *g_uFsPassthrough, *g_uFsColor;
Shader *g_proxyFsFlat, *g_proxyVsPos;
SceGxmFragmentProgram* g_maskFp = nullptr;      // the mask-update program of the pixel-exact scissor (below)
} // namespace

void DrawSetMaskFull(bool on) { g_maskFull = on; }
void DrawSetTargetXform(const DrawTargetXform& xf) { g_xform = xf; InvalidateState(); }
void DrawResetTargetXform() { if (g_xform.active) { g_xform = DrawTargetXform{}; InvalidateState(); } }
void MsaaTwin(int mode) { g_twinMode = mode; }

// ============================================================================================================================ public
void UtilInit() {
    if (g_uVs) return;
    g_uVs = ShaderGetUtility("ml.util.vs.pass", false, kUtilVsPass);
    g_uFsCopy = ShaderGetUtility("ml.util.fs.copy", true, kUtilFsCopy);
    g_uFsPlain = ShaderGetUtility("ml.util.fs.plain", true, kUtilFsPlain);
    g_uFsPassthrough = ShaderGetUtility("ml.util.fs.passthrough", true, kUtilFsPassthrough);
    g_uFsColor = ShaderGetUtility("ml.util.fs.color", true, kUtilFsColor);
    g_proxyFsFlat = ShaderGetUtility("ml.proxy.fs.flat", true, kProxyFsFlat);
    g_proxyVsPos = ShaderGetUtility("ml.proxy.vs.pos", false, kProxyVsPos);
    g_standInTex = ShaderGetUtility("ml.standin.fs.tex", true, kStandInFsTex);
    g_standInTexCut = ShaderGetUtility("ml.standin.fs.texcut", true, kStandInFsTexCut);
    const char* sm = ML_TEST_ENV("GXM_SCISSOR_MASK");
    if ((!sm || std::atoi(sm) != 0) && g_uVs && !g_uVs->failed && g_uVs->attrReg[AT_POS] >= 0) {
        const int r = sceGxmShaderPatcherCreateMaskUpdateFragmentProgram(G.patcher, &g_maskFp);
        if (r < 0) { g_maskFp = nullptr; Log("[gxm] no mask-update program (0x%08x): scissor is tile granular", static_cast<unsigned>(r)); }
    }
}
Shader* UtilVs() { return g_uVs; }
Shader* UtilFsCopy() { return g_uFsCopy; }
Shader* UtilFsPlain() { return g_uFsPlain; }
Shader* UtilFsPassthrough() { return g_uFsPassthrough; }
Shader* UtilFsColor() { return g_uFsColor; }

// ---- pixel-exact scissor. sceGxmSetRegionClip works on whole 32x32 tiles, so a scissor that does not lie on tile edges (split-screen minigames, text
// windows, the shadow map's clear border) let up to 31 pixels of drawing through. The technique is vitaGL's (tests.c update_scissor_test): the depth
// surface has a mask bit, a "mask update" program clears it over the whole target (stencil test NEVER) and sets it inside the rectangle (ALWAYS).
// A tile-aligned rectangle needs no mask. The mask is made full again before the scene ends, before the back end's own quads and at every new scene.
// GXM_SCISSOR_MASK=0: region clip only.
namespace {
bool g_maskIsFull = true;
int g_maskRect[4] = {0, 0, 0, 0};
// GXM_MASKCLIP=1 (default; tests/run_gxm_bench.sh compares the pixels with 0): from one rectangle to the next only the old rectangle's tiles are cleared (the bit is clear everywhere else already), not the whole
// target. The same mask. Strikers v2.2 (vitaGL patch 0055), on a console in its heaviest stadium: GPU 15.81 -> 15.12 ms. 0: the whole target.
bool MaskClipOn() {
    static const bool on = [] { const char* e = ML_TEST_ENV("GXM_MASKCLIP"); return !e || std::atoi(e) != 0; }();
    return on;
}

void ScissorMaskWrite(const int c[4], bool full) {
    struct V { float x, y, z, w, u, v; };
    static SceGxmVertexAttribute ua[2];
    static SceGxmVertexStream us[1];
    ua[0] = {0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, 0};
    ua[1] = {0, 16, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 0};
    us[0] = {sizeof(V), SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
    ua[0].regIndex = static_cast<uint16_t>(g_uVs->attrReg[AT_POS]);
    const unsigned uaCount = g_uVs->attrReg[AT_TEX0] >= 0 ? 2u : 1u;
    if (uaCount == 2u) ua[1].regIndex = static_cast<uint16_t>(g_uVs->attrReg[AT_TEX0]);
    SceGxmVertexProgram* vp = GetVertexProgram(*g_uVs, uaCount == 2u ? 0u : 1u, true, ua, uaCount, us, 1);
    uint32_t off;
    uint8_t* mem = RingAlloc(sizeof(V) * 8 + 16, 16, off);
    if (!vp || !mem) return;
    V* v = reinterpret_cast<V*>(mem);
    const int tw = g_xform.active ? g_xform.targetW : G.rtW;
    const int th = g_xform.active ? g_xform.targetH : G.rtH;
    auto quad = [&](V* q, float x0, float y0, float x1, float y1) {      // target pixels, row 0 first (as DrawUtilQuad)
        const float nx0 = x0 / tw * 2.f - 1.f, nx1 = x1 / tw * 2.f - 1.f;
        const float ny0 = y0 / th * 2.f - 1.f, ny1 = y1 / th * 2.f - 1.f;
        q[0] = {nx0, ny0, 0.f, 1.f, 0.f, 0.f}; q[1] = {nx1, ny0, 0.f, 1.f, 0.f, 0.f};
        q[2] = {nx0, ny1, 0.f, 1.f, 0.f, 0.f}; q[3] = {nx1, ny1, 0.f, 1.f, 0.f, 0.f};
    };
    quad(v, 0.f, 0.f, static_cast<float>(tw), static_cast<float>(th));
    quad(v + 4, static_cast<float>(c[0]), static_cast<float>(c[1]), static_cast<float>(c[2] + 1), static_cast<float>(c[3] + 1));
    uint16_t* idx = reinterpret_cast<uint16_t*>(mem + sizeof(V) * 8);
    idx[0] = 0; idx[1] = 1; idx[2] = 2; idx[3] = 2; idx[4] = 1; idx[5] = 3;
    if (S.prim != PRIM_TRIANGLES) InvalidateState();       // (filled triangles)
    sceGxmSetViewportEnable(G.ctx, SCE_GXM_VIEWPORT_ENABLED);
    sceGxmSetViewport(G.ctx, tw * 0.5f, tw * 0.5f, th * 0.5f, th * 0.5f, 0.5f, 0.5f);
    sceGxmSetRegionClip(G.ctx, SCE_GXM_REGION_CLIP_OUTSIDE, 0, 0, static_cast<uint32_t>(tw - 1), static_cast<uint32_t>(th - 1));
    sceGxmSetCullMode(G.ctx, SCE_GXM_CULL_NONE);
    sceGxmSetFrontDepthFunc(G.ctx, SCE_GXM_DEPTH_FUNC_ALWAYS); sceGxmSetBackDepthFunc(G.ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
    sceGxmSetFrontDepthWriteEnable(G.ctx, SCE_GXM_DEPTH_WRITE_DISABLED); sceGxmSetBackDepthWriteEnable(G.ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
    sceGxmSetVertexProgram(G.ctx, vp);
    sceGxmSetFragmentProgram(G.ctx, g_maskFp);
    if (sceGxmSetVertexStream(G.ctx, 0, mem) >= 0) {
        auto func = [&](SceGxmStencilFunc f) {
            sceGxmSetFrontStencilFunc(G.ctx, f, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0, 0);
            sceGxmSetBackStencilFunc(G.ctx, f, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0, 0);
        };
        if (!full) {
            const bool part = !g_maskIsFull && MaskClipOn();                // (the clip takes whole tiles, rounded outwards: what is added is clear already)
            const auto lim = [](int v, int top) { return static_cast<uint32_t>(std::clamp(v, 0, top)); };
            if (part) sceGxmSetRegionClip(G.ctx, SCE_GXM_REGION_CLIP_OUTSIDE, lim(g_maskRect[0], tw - 1), lim(g_maskRect[1], th - 1), lim(g_maskRect[2], tw - 1), lim(g_maskRect[3], th - 1));
            func(SCE_GXM_STENCIL_FUNC_NEVER);
            sceGxmDraw(G.ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 6);
            if (part) sceGxmSetRegionClip(G.ctx, SCE_GXM_REGION_CLIP_OUTSIDE, 0, 0, static_cast<uint32_t>(tw - 1), static_cast<uint32_t>(th - 1));
        }
        func(SCE_GXM_STENCIL_FUNC_ALWAYS);                                  // (also what every other draw runs with)
        sceGxmSetVertexStream(G.ctx, 0, full ? mem : mem + sizeof(V) * 4);
        sceGxmDraw(G.ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 6);
        g_maskIsFull = full;
        std::memcpy(g_maskRect, c, sizeof g_maskRect);
    }
    InvalidateState();                                                      // viewport, clip, cull, depth, programs and streams changed
}
} // namespace

void ScissorMaskBegin() { g_maskIsFull = true; }
void ScissorMaskWant(const int c[4]) {
    if (!g_maskFp || !SceneHasDepth()) return;
    const int tw = g_xform.active ? g_xform.targetW : G.rtW;
    const int th = g_xform.active ? g_xform.targetH : G.rtH;
    const bool aligned = !(c[0] & 31) && !(c[1] & 31) && (!((c[2] + 1) & 31) || c[2] == tw - 1) && (!((c[3] + 1) & 31) || c[3] == th - 1);
    if (aligned) { ScissorMaskRestore(); return; }
    if (!g_maskIsFull && std::memcmp(c, g_maskRect, sizeof g_maskRect) == 0) return;
    ScissorMaskWrite(c, false);
}
void ScissorMaskRestore() {
    if (g_maskIsFull || !g_maskFp || !SceneHasDepth()) return;
    const int tw = g_xform.active ? g_xform.targetW : G.rtW;
    const int th = g_xform.active ? g_xform.targetH : G.rtH;
    const int all[4] = {0, 0, tw - 1, th - 1};
    ScissorMaskWrite(all, true);
}

void DrawInit() {
    if (!MemAlloc(POOL_LPDDR, 64, 64, g_constMem)) return;
    uint8_t* p = static_cast<uint8_t*>(g_constMem.ptr);
    std::memset(p, 0, 64);
    const float nrm[3] = {0.f, 0.f, 1.f};
    std::memcpy(p, nrm, 12);
    std::memset(p + 12, 255, 8);       // col0, col1 = (1,1,1,1) normalised
    std::memset(p + 32, 60, 8);        // tmi: 60 (the identity row of the texture-matrix memory)
    g_ringOk = true;
    AnisoInit();
    WarmLoad();
}
void DrawShutdown() {
    g_anisoInited = false;
    g_anisoFilter = 0;
    g_anisoScope = true;
    g_anisoMinSize = 64;
    g_maskFull = false;
    g_maskFp = nullptr;       // (the patcher that owns it goes with the back end)
    g_maskIsFull = true;
    PcClear();
    for (VpFront& f : g_vpFront) f = VpFront{};
    for (FpFront& f : g_fpFront) f = FpFront{};
    g_vp.clear(); g_fp.clear(); g_progFail.clear(); g_vsById.clear(); g_fsById.clear();
    g_standInByVs.clear();
    g_smartFallbackMode = -1;
    g_standInMemo = -1;
    for (StaticBuf& b : g_static) { MemFreeNow(b.vtx); MemFreeNow(b.idx); }
    g_static.clear();
    MemFreeNow(g_constMem);
    g_uVs = g_uFsCopy = g_uFsPlain = g_uFsPassthrough = g_uFsColor = nullptr;
    g_proxyFsFlat = g_proxyVsPos = nullptr;
    g_standInTex = g_standInTexCut = nullptr;
}
void InvalidateState() {
    if (S.prim != PRIM_TRIANGLES && G.ctx) {       // the fresh state (and the back end's own quads) mean filled triangles
        sceGxmSetFrontPolygonMode(G.ctx, SCE_GXM_POLYGON_MODE_TRIANGLE_FILL); sceGxmSetBackPolygonMode(G.ctx, SCE_GXM_POLYGON_MODE_TRIANGLE_FILL);
    }
    S = State{};
}
Shader* ShaderPeek(bool fragment, uint16_t id) {
    const std::vector<Shader*>& v = fragment ? g_fsById : g_vsById;
    return id < v.size() ? v[id] : nullptr;
}
uint64_t DrawBufSerial() { return g_bufSerial; }

void RegisterShaderSource(const ShaderSource* s) {
    if (s->enumOnly) return;
    Shader* sh = ShaderGet(*s);
    std::vector<Shader*>& v = s->fragment ? g_fsById : g_vsById;
    if (v.size() <= s->id) v.resize(s->id + 64u, nullptr);
    v[s->id] = sh;
}

void BufUploadCmd(const vgx::BufUpload& b) {
    if (g_static.size() <= b.bufId) g_static.resize(b.bufId + 64u);
    StaticBuf& sb = g_static[b.bufId];
    ++sb.gen; sb.pc = nullptr;
    ++PC.bufUploads; PC.bufBytes += static_cast<uint32_t>(b.vtx.size() + b.idx.size() * 2);
    MemFreeLater(sb.vtx); MemFreeLater(sb.idx);
    // Vertices of static buffers of 4 KB and more live in video memory, which the GPU reads faster (OpenSK's hardware bench: 5.5 against 7.2 ms for 500k triangles)
    // and the CPU writes faster (12 % on the console), and main memory is left to the CPU. At least 24 MB stay free for textures. The CPU never reads them back.
    // GXM_BUF_CDRAM=0: main memory, as before (not measured in this game yet). Indices stay in main memory.
    static const bool vram = [] { const char* e = ML_TEST_ENV("GXM_BUF_CDRAM"); return !e || std::atoi(e) != 0; }();
    bool inVram = false;
    if (vram && b.vtx.size() >= 4096u) { uint32_t u, l, f; MemStats(u, l, f); inVram = f > (24u << 10); }
    if (!b.vtx.empty() && (MemAlloc(inVram ? POOL_CDRAM : POOL_LPDDR, b.vtx.size(), 16, sb.vtx) || MemAlloc(POOL_CDRAM, b.vtx.size(), 16, sb.vtx)))   // (main memory full: video memory)
        WriteCombineCopy(sb.vtx.ptr, b.vtx.data(), b.vtx.size());
    if (!b.idx.empty() && (MemAlloc(POOL_LPDDR, b.idx.size() * 2, 16, sb.idx) || MemAlloc(POOL_CDRAM, b.idx.size() * 2, 16, sb.idx))) WriteCombineCopy(sb.idx.ptr, b.idx.data(), b.idx.size() * 2);
    if ((!b.vtx.empty() && !sb.vtx) || (!b.idx.empty() && !sb.idx)) {
        if (b.arrived) __atomic_store_n(b.arrived, static_cast<uint8_t>(0), __ATOMIC_RELEASE);   // hsfdirect draws the object the old way again
        static uint32_t logs = 0;
        if (logs < 8u) { ++logs; Log("[gxm] static buffer %u (%u + %u bytes): no memory, its draws are left out", b.bufId, static_cast<unsigned>(b.vtx.size()), static_cast<unsigned>(b.idx.size() * 2)); }
    }
}
void BufFree(uint32_t id) {
    if (id >= g_static.size()) return;
    ++g_static[id].gen; g_static[id].pc = nullptr;
    MemFreeLater(g_static[id].vtx); MemFreeLater(g_static[id].idx);
}

// Pre-warm (GXM_WARM=0: off). Registering a program and patching it costs time, and it used to be paid by a scene's first draws.
// shaders/mp5_warm.txt (beside the pack; made by the host harvest) lists, per overlay, the (vertex, fragment, vertex layout, blend) combinations the
// scene draws with. When the overlay changes (the game is loading then) they are built one after the other while there is no picture to draw (WarmIdleStep),
// and a few with each picture; nothing is compiled.
namespace {
// "<scene> rt <width> <height> <count> <samples>" lines name the sizes of the surfaces the scene draws to (samples 0: a copy of its picture; 1: the picture itself,
// at the level the scene has now) and how many render targets of that size one picture needs (each takes 7 scenes): a render target of a new size is by far the dearest thing a
// scene start asks for (measured 22 Dec: 16 - 42 ms in one picture; 36 programs take 2.5 ms). The console adds the sizes it meets to its own file,
// mp5_targets_seen.txt beside the card cache (GXM_RT_LEARN=0: off), so that from the second visit on, in any later run, they are made during the load.
struct WarmRec { uint64_t vs, fs; uint32_t layout, blend; };
struct WarmRt { uint16_t w, h; uint8_t count; bool efb; };
struct WarmScene { std::vector<WarmRec> list; std::vector<WarmRt> rt; };
std::unordered_map<std::string, WarmScene> g_warmList;
const WarmScene* g_warmNow = nullptr;
size_t g_warmAt = 0, g_warmRtAt = 0;
uint32_t g_warmBuilt = 0, g_warmRts = 0, g_warmIdle = 0;
double g_warmMs = 0.0, g_warmWorstMs = 0.0;
char g_warmScene[64] = "";
std::string g_seenPath, g_seenNew;                      // the console's own file; lines not in it yet
constexpr size_t kRtPerScene = 12;
// The sizes many scenes share (the half-size copy of the picture, the shadow maps of 192, 240, 200 and 64 points at the render scale, the whole picture, the stacks of
// small portraits): made once a run, during the first loads, after the scene's own list. GXM_RT_COMMON=0: off.
const WarmRt kCommonRt[] = {{480, 272, 1, false}, {288, 218, 1, false}, {360, 272, 1, false}, {960, 544, 1, false}, {96, 657, 1, false}, {120, 364, 1, false}, {96, 730, 1, false}, {300, 227, 1, false}, {96, 73, 1, false}};
size_t g_commonAt = sizeof kCommonRt / sizeof kCommonRt[0];
double g_lastPicMs = 0.0;                               // when the last picture was finished: a render target takes 15 - 25 ms, so none is made between two pictures
constexpr double kRtQuietMs = 40.0;
bool g_meleeRtMade = false;                             // (MeleeRtStep)
bool WarmAddRt(const char* scene, unsigned w, unsigned h, unsigned count, bool efb) {
    if (!w || !h || w > 2048 || h > 2048 || !count || count > 8) return false;
    std::vector<WarmRt>& v = g_warmList[scene].rt;
    for (WarmRt& r : v)
        if (r.w == w && r.h == h && r.efb == efb) {
            if (r.count >= count) return false;
            r.count = static_cast<uint8_t>(count);
            return true;
        }
    if (v.size() >= kRtPerScene) return false;
    v.push_back(WarmRt{static_cast<uint16_t>(w), static_cast<uint16_t>(h), static_cast<uint8_t>(count), efb});
    return true;
}
void WarmRead(const char* path, size_t& programs, size_t& targets) {
    FILE* f = std::fopen(path, "r");
    if (!f) return;
    char line[160], scene[64];
    unsigned long long vs, fs;
    unsigned layout, blend, w, h, count, efb;
    while (std::fgets(line, sizeof line, f)) {
        if (std::sscanf(line, "%63s rt %u %u %u %u", scene, &w, &h, &count, &efb) == 5) { if (WarmAddRt(scene, w, h, count, efb != 0)) ++targets; }
        else if (std::sscanf(line, "%63s %llx %llx %x %x", scene, &vs, &fs, &layout, &blend) == 5) { g_warmList[scene].list.push_back(WarmRec{vs, fs, layout, blend}); ++programs; }
    }
    std::fclose(f);
}
void WarmLoad() {
    g_warmList.clear(); g_warmNow = nullptr; g_warmScene[0] = 0;
    g_seenPath.clear(); g_seenNew.clear();
    g_meleeRtMade = false; g_lastPicMs = 0.0;
    const char* e = ML_TEST_ENV("GXM_WARM");
    if (e && std::atoi(e) == 0) return;
    auto beside = [](const char* file, const char* name) {
        std::string path = file;
        const size_t slash = path.find_last_of('/');
        return (slash == std::string::npos ? std::string() : path.substr(0, slash + 1)) + name;
    };
    size_t n = 0, rt = 0, own = 0, none = 0;
    if (G.cfg.shader_pack_path) WarmRead(beside(G.cfg.shader_pack_path, "melee_warm.txt").c_str(), n, rt);
    const char* l = ML_TEST_ENV("GXM_RT_LEARN");
    if ((!l || std::atoi(l) != 0) && G.cfg.shader_cache_path) {
        g_seenPath = beside(G.cfg.shader_cache_path, "melee_targets_seen.txt");
        WarmRead(g_seenPath.c_str(), none, own);
    }
    { const char* c = ML_TEST_ENV("GXM_RT_COMMON"); if (!c || std::atoi(c) != 0) g_commonAt = 0; }
    Log("[gxm] warm list: %u programs, %u copy sizes, %u more learned on this console; %u scenes", static_cast<unsigned>(n), static_cast<unsigned>(rt), static_cast<unsigned>(own), static_cast<unsigned>(g_warmList.size()));
}
void SeenSave() {
    if (g_seenNew.empty() || g_seenPath.empty()) return;
    const double t0 = NowMs();
    FILE* f = std::fopen(g_seenPath.c_str(), "a");
    if (f) { std::fwrite(g_seenNew.data(), 1, g_seenNew.size(), f); std::fclose(f); }
    else g_seenPath.clear();                            // (no card: not asked again)
    Log("[gxm] warm list: new copy sizes %s (%.1f ms)", f ? "saved" : "NOT saved", NowMs() - t0);
    g_seenNew.clear();
}
void WarmSceneCheck() {                                 // has the game entered another overlay?
    char scene[64];
    ShaderSceneName(scene);
    scene[63] = 0;
    if (!std::strcmp(scene, g_warmScene)) return;
    std::memcpy(g_warmScene, scene, sizeof g_warmScene);
    auto it = g_warmList.find(scene);
    g_warmNow = it == g_warmList.end() ? nullptr : &it->second;
    if (++g_warmSerial == 0) g_warmSerial = 1;
    g_warmAt = g_warmRtAt = 0; g_warmBuilt = g_warmRts = g_warmIdle = 0; g_warmMs = g_warmWorstMs = 0.0;
}
bool WarmOne(bool idle) {                               // the next thing that is not there yet; false: the list is done
    while (g_warmNow) {
        const double t0 = NowMs();
        bool made = false;
        const bool rtLeft = idle && g_warmRtAt < g_warmNow->rt.size();
        if (rtLeft && t0 - g_lastPicMs > kRtQuietMs) {          // (only while nothing waits to be drawn: a picture that needs one makes it itself)
            const WarmRt k = g_warmNow->rt[g_warmRtAt];
            made = CoreRtWarm(k.w, k.h, k.count, k.efb);           // (one of them)
            if (made) ++g_warmRts; else ++g_warmRtAt;
        } else if (g_warmAt < g_warmNow->list.size()) {
            const WarmRec& r = g_warmNow->list[g_warmAt++];
            const size_t before = g_vp.size() + g_fp.size();
            Shader* vs = ShaderPreload(false, r.vs);
            Shader* fs = ShaderPreload(true, r.fs);
            if (vs && fs && !vs->failed && !fs->failed && CorePatcherRoom()) {
                GetVertexProgram(*vs, r.layout);
                FragmentProgramFor(*vs, *fs, r.blend, G.msaa, false);
                // (GXV_MASKFULL draws most opaque colour-only draws with alpha as well: that program too)
                if ((r.blend & 0x1C01u) == 0x400u) FragmentProgramFor(*vs, *fs, r.blend | 1u << 11, G.msaa, false);
            }
            made = g_vp.size() + g_fp.size() != before;
            if (made) ++g_warmBuilt;
        } else if (g_warmRtAt < g_warmNow->rt.size()) return false;      // (render targets are left for a quiet moment)
        else break;
        const double d = NowMs() - t0;
        g_warmMs += d;
        g_warmWorstMs = std::max(g_warmWorstMs, d);
        if (made) { if (idle) ++g_warmIdle; return true; }
    }
    if (g_warmNow && (g_warmBuilt || g_warmRts))
        Log("[gxm] warm %s: %u of %u programs and %u render targets made (%u with nothing to draw), %.1f ms in all, worst %.1f ms", g_warmScene, g_warmBuilt, static_cast<unsigned>(g_warmNow->list.size()), g_warmRts, g_warmIdle, g_warmMs, g_warmWorstMs);
    g_warmNow = nullptr;
    return false;
}
// Melee's own copy sizes (shadows, reflections, the Stadium screen). A new render target costs 13 - 19 ms, and the console met these in the middle of
// matches (v1.2 logs: one late picture each). The lists above never run here (no shader scene names, since gmscene.c's go to the
// multisampling rules only, and nothing calls the idle step), so they are all made once,
// on the first picture that follows a pause in drawing: a load.
const WarmRt kMeleeRt[] = {{384, 290, 2, false}, {480, 272, 1, false}, {375, 181, 1, false}, {128, 91, 1, false}, {330, 231, 1, false}};
constexpr double kRtLoadGapMs = 300.0;
void MeleeRtStep() {
    if (g_meleeRtMade || g_lastPicMs == 0.0 || NowMs() - g_lastPicMs < kRtLoadGapMs) return;
    g_meleeRtMade = true;
    if (G.rtW != 960 || G.rtH != 544) return;           // (the sizes above are this picture's)
    for (const WarmRt& k : kMeleeRt)
        while (CoreRtWarm(k.w, k.h, k.count, k.efb)) {}
}
void WarmStep() {                                       // once a picture: at most about 4 ms
    MeleeRtStep();
    WarmSceneCheck();
    if (!g_warmNow) return;
    const double start = NowMs();
    while (WarmOne(false) && NowMs() - start < 4.0) {}
}
} // namespace
bool WarmWaiting() {
    if (g_warmNow && (g_warmAt < g_warmNow->list.size() || g_warmRtAt >= g_warmNow->rt.size())) return true;
    if ((g_warmNow || g_commonAt < sizeof kCommonRt / sizeof kCommonRt[0]) && g_warmScene[0] && NowMs() - g_lastPicMs > kRtQuietMs) return true;      // (render targets are left)
    if (g_warmList.empty() && g_seenPath.empty()) return false;
    char scene[64];
    ShaderSceneName(scene);
    scene[63] = 0;
    return std::strcmp(scene, g_warmScene) != 0;
}
void WarmIdleStep() {
    CoreIdleScene();
    char old[64];
    std::memcpy(old, g_warmScene, sizeof old);
    WarmSceneCheck();
    if (std::strcmp(old, g_warmScene) && !g_seenNew.empty()) { SeenSave(); return; }      // (the game is loading: the one moment a write to the card disturbs nobody)
    g_cpuSplit = false;
    if (g_warmNow) { WarmOne(true); return; }
    if (g_commonAt < sizeof kCommonRt / sizeof kCommonRt[0] && NowMs() - g_lastPicMs > kRtQuietMs) {
        const WarmRt& k = kCommonRt[g_commonAt++];
        CoreRtWarm(k.w, k.h, k.count, k.efb);
    }
}
void WarmNoteRt(int w, int h, unsigned count, bool efb) {
    if (g_seenPath.empty() || !g_warmScene[0] || !WarmAddRt(g_warmScene, static_cast<unsigned>(w), static_cast<unsigned>(h), count, efb)) return;
    char line[128];
    std::snprintf(line, sizeof line, "%s rt %d %d %u %d\n", g_warmScene, w, h, count, efb ? 1 : 0);
    g_seenNew += line;
}

// GXM_VTXUSED=1: only the parts of the vertex arena that a draw's indices reach are copied (draws the front end dropped after decoding, or found
// off the screen, leave their vertices behind). The reach is read from the indices themselves, whatever the record says.
namespace {
std::vector<uint32_t> g_vtxWant;
inline void IdxRange(const uint16_t* p, uint32_t n, uint32_t& lo, uint32_t& hi) {
    uint32_t i = 0;
    lo = 0xFFFFu; hi = 0;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    if (n >= 16u) {
        uint16x8_t a = vdupq_n_u16(0xFFFFu), b = vdupq_n_u16(0);
        for (; i + 16u <= n; i += 16u) {
            __builtin_prefetch(p + i + 128);
            const uint16x8_t x = vld1q_u16(p + i), y = vld1q_u16(p + i + 8);
            a = vminq_u16(a, vminq_u16(x, y)); b = vmaxq_u16(b, vmaxq_u16(x, y));
        }
        uint16x4_t m = vmin_u16(vget_low_u16(a), vget_high_u16(a)), M = vmax_u16(vget_low_u16(b), vget_high_u16(b));
        m = vpmin_u16(m, m); m = vpmin_u16(m, m); M = vpmax_u16(M, M); M = vpmax_u16(M, M);
        lo = vget_lane_u16(m, 0); hi = vget_lane_u16(M, 0);
    }
#endif
    for (; i < n; ++i) { lo = std::min<uint32_t>(lo, p[i]); hi = std::max<uint32_t>(hi, p[i]); }
}
const uint32_t* VtxWanted(const CmdBuf& buf) {
    static const bool on = [] { const char* e = ML_TEST_ENV("GXM_VTXUSED"); return !e || std::atoi(e) != 0; }();
    if (!on || buf.vtx.size() < (64u << 10)) return nullptr;
    const size_t total = buf.vtx.size();
    g_vtxWant.assign((total >> 15) + 1u, 0u);
    uint32_t mask = ~0u, stride = 0;
    for (const Cmd& c : buf.cmds) {
        if (c.type != CMD_DRAW) continue;
        const DrawRec& d = buf.draws[c.arg];
        if (d.vbuf || !d.idxCount || d.rs.cull == CULL_ALL || static_cast<size_t>(d.idxOffset) + d.idxCount > buf.idx.size()) continue;
        if (d.layoutMask != mask) { mask = d.layoutMask; stride = MakeLayout(mask).stride; }
        uint32_t lo, hi;
        IdxRange(buf.idx.data() + d.idxOffset, d.idxCount, lo, hi);
        const size_t base = ((!buf.vtxChunks.empty() && d.vchunk < buf.vtxChunks.size()) ? buf.vtxChunks[d.vchunk] : 0u) + d.vtxOffset;
        const size_t a = base + static_cast<size_t>(lo) * stride, e = std::min(total, base + (static_cast<size_t>(hi) + 1u) * stride);
        for (size_t k = a >> 10; k << 10 < e; ++k) g_vtxWant[k >> 5] |= 1u << (k & 31u);
    }
    uint32_t got = 0;
    for (uint32_t w : g_vtxWant) got += static_cast<uint32_t>(__builtin_popcount(w));
    PC.arenaSkip = static_cast<uint32_t>(total) - std::min(static_cast<uint32_t>(total), got << 10);
    return g_vtxWant.data();
}
}

// A picture's vertices or indices: from its ring; a picture too big for that gets a block of the pool for its own time (it used to lose all its draws).
static uint8_t* RingOrPool(size_t bytes, const char* what) {
    uint32_t off;
    if (uint8_t* p = RingAlloc(bytes, 16, off)) return p;
    Mem m;
    uint8_t* p = nullptr;
    if (MemAlloc(POOL_LPDDR, bytes, 16, m) || MemAlloc(POOL_CDRAM, bytes, 16, m)) { p = static_cast<uint8_t*>(m.ptr); MemFreeLater(m); }
    static uint32_t logs = 0;
    if (logs < 8u) { ++logs; Log("[gxm] picture ring full (%u bytes of %s): %s", static_cast<unsigned>(bytes), what, p ? "taken from the pool" : "no memory, the picture's draws are left out"); }
    return p;
}

void DrawFrameBegin(const CmdBuf& buf) {
    WarmStep();
    ++g_bufSerial;
    PC.arenaBytes = static_cast<uint32_t>(buf.vtx.size() + buf.idx.size() * 2);
    g_dynVtx = g_dynIdx = nullptr;
    g_dynVtxBytes = g_dynIdxBytes = 0;
    g_vtxInPlace = !buf.vtx.empty() && ArenaOwns(buf.vtx.data(), buf.vtx.size());
    if (g_vtxInPlace) {
        ArenaFlush(buf.vtx.data(), buf.vtx.size());
        g_dynVtx = const_cast<uint8_t*>(buf.vtx.data());
        g_dynVtxBytes = buf.vtx.size();
    } else if (!buf.vtx.empty()) {
        g_dynVtx = RingOrPool(buf.vtx.size(), "vertices");
        if (g_dynVtx) { BigCopy(g_dynVtx, buf.vtx.data(), buf.vtx.size(), VtxWanted(buf)); g_dynVtxBytes = buf.vtx.size(); }
    }
    if (!buf.idx.empty()) {
        g_dynIdx = RingOrPool(buf.idx.size() * 2, "indices");
        if (g_dynIdx) { BigCopy(g_dynIdx, buf.idx.data(), buf.idx.size() * 2); g_dynIdxBytes = buf.idx.size() * 2; }
    }
}

void DrawFrameEnd(CmdBuf& buf) {
    g_lastPicMs = NowMs();
    if (!g_vtxInPlace) { ArenaRestore(buf.vtx); return; }
    g_vtxInPlace = false;
    ArenaRecycle(buf.vtx, FrameSlot());      // (its contents are the GPU's now: the front end gets another one)
}

void VariantWarm(const CmdBuf&, const VariantCmd& v) {
    Shader* vs = v.vsId < g_vsById.size() ? g_vsById[v.vsId] : nullptr;
    Shader* fs = v.fsId < g_fsById.size() ? g_fsById[v.fsId] : nullptr;
    if (!vs || !fs || vs->failed || fs->failed) return;
    GetVertexProgram(*vs, v.layoutMask);
    GetFragmentProgram(*vs, *fs, v.blendKey, true);
}
void ProgramWarm(const CmdBuf&, uint16_t, uint16_t) {}

void DrawPipelineCounts(uint32_t& vertex, uint32_t& fragment) { vertex = static_cast<uint32_t>(g_vp.size()); fragment = static_cast<uint32_t>(g_fp.size()); }
bool DrawAnisoOn() { AnisoInit(); return g_anisoFilter != 0; }

// ---- sorting and merging (the plan is made in vgx_backend_gxm.cpp; the rules follow vgx's own GXV_BE_OPA_SORT / GXV_BE_MERGE for the GL back end)
// DC_SORT: a solid draw whose place among its solid neighbours cannot be seen (depth LESS: no ties; an alpha-tested fragment may only be drawn after what it
// must be tested against). DC_REORDER: FIFA Street / vgx_hsrorder.h HSR win (at_reorder): plain draws (depth test+write, unblended, both colour+alpha
// written, outside offscreen passes) that may be partitioned opaque before alpha-tested (DC_DISCARD) when the coplanar tie pinning of the plan guarantees
// no depth-tie order change. DC_ALPHA_READ / DC_COVERS: GXV_MASKFULL's liveness of the EFB's alpha.
namespace {
// per program id: what the plan reads of its Shader, looked up once a plan (a Shader is big and there are fewer of them than draws)
constexpr uint32_t kProgOk = 1, kProgDiscard = 2;
std::vector<uint32_t> g_progMemo[2];      // stamp << 2 | bits
uint32_t g_progStamp = 0;
inline uint32_t ProgBits(bool fragment, uint16_t id) {
    std::vector<uint32_t>& m = g_progMemo[fragment ? 1 : 0];
    if (id < m.size() && (m[id] >> 2) == g_progStamp) return m[id] & 3u;
    const std::vector<Shader*>& v = fragment ? g_fsById : g_vsById;
    const Shader* s = id < v.size() ? v[id] : nullptr;
    const uint32_t bits = s ? (s->failed ? 0u : kProgOk) | (s->hasDiscard ? kProgDiscard : 0u) : 0u;
    if (id >= m.size()) m.resize(static_cast<size_t>(id) + 64u, 0u);
    m[id] = (g_progStamp << 2) | bits;
    return bits;
}
}
void DrawClassBegin() {
    if (++g_progStamp >= (1u << 30)) { g_progStamp = 1; for (auto& m : g_progMemo) std::fill(m.begin(), m.end(), 0u); }
}
uint32_t DrawClass(const DrawRec& r, bool reorder, bool sort) {
    const RenderState& rs = r.rs;
    uint32_t c = 0;
    if (rs.blend) {
        const bool dstAlpha = rs.blendSrc == BF_DST_ALPHA || rs.blendSrc == BF_INV_DST_ALPHA || rs.blendDst == BF_DST_ALPHA || rs.blendDst == BF_INV_DST_ALPHA;
        return vgx::maskfull::DrawReadsAlpha(true, rs.alphaWrite != 0, rs.dstAlphaZero != 0, dstAlpha) ? DC_ALPHA_READ : 0u;
    }
    if (r.cover || r.coverCull) return DC_COVERS;
    if (!rs.depthTest || !rs.depthWrite || !rs.colorWrite) return 0;
    sort = sort && rs.depthFunc == CMP_LESS;
    reorder = reorder && (rs.alphaWrite || rs.rgb8Efb) && (rs.depthFunc == CMP_LESS || rs.depthFunc == CMP_LEQUAL) && r.idxCount != 0;
    if (!sort && !reorder) return 0;
    if (r.prim != PRIM_TRIANGLES || r.stOp || r.occ || r.clearQ || r.depthMark || r.hud || r.fuseFs) return 0;
    const uint32_t fs = ProgBits(true, r.fsId);
    if (!(fs & kProgOk) || !(ProgBits(false, r.vsId) & kProgOk)) return 0;
    if (fs & kProgDiscard) c |= DC_DISCARD;
    else if (sort) c |= DC_SORT;
    if (reorder) c |= DC_REORDER;
    return c;
}
// An unblended DC_COVERS draw that leaves a known alpha on every pixel of the EFB.
bool DrawCoversAlpha(const DrawRec& d, int efbW, int efbH) {
    const RenderState& rs = d.rs;
    if (!(d.idxCount > 0 && (!rs.depthTest || (rs.depthFunc & 7) == CMP_ALWAYS) &&
          (rs.alphaWrite || rs.dstAlphaZero) && d.exX <= 0 && d.exY <= 0 && d.exX + d.exW >= efbW && d.exY + d.exH >= efbH &&
          rs.scX <= 0 && rs.scY <= 0 && rs.scX + rs.scW >= efbW && rs.scY + rs.scH >= efbH && !d.stOp)) return false;
    const Shader* fs = ShaderPeek(true, d.fsId);
    return fs && !fs->failed && !fs->hasDiscard;
}
void DrawSortKey(const DrawRec& r, uint64_t out[2]) {
    const uint32_t* w = reinterpret_cast<const uint32_t*>(&r.rs);
    uint32_t h = w[0];
    for (unsigned i = 1; i < sizeof(RenderState) / 4; ++i) h = (h * 0x9e3779b1u) ^ w[i];
    h ^= h >> 15; h *= 0x85ebca6bu; h ^= h >> 13;
    out[0] = (static_cast<uint64_t>(r.fsId) << 48) | (static_cast<uint64_t>(r.vsId) << 32) | (static_cast<uint64_t>(h & 0xFFFFu) << 16) | ((r.texMask & 1u) ? (r.tex[0].texId & 0xFFFFu) : 0u);
    out[1] = (static_cast<uint64_t>(r.layoutMask) << 32) | r.vbuf;
}
static bool BlockSame(const CmdBuf& buf, const DrawRec& a, const DrawRec& b, int blk) {
    const uint32_t x = a.ublock[blk], y = b.ublock[blk];
    if (x == y) return true;
    if (x == kNoBlock || y == kNoBlock) return false;
    if (blk == UB_PAL) return false; // (its length is the program's: up to twice kUbSize; an unchanged palette is the same block anyway)
    const size_t n = kUbSize[blk], total = buf.uni.size();
    if (x > total || y > total || n > total - x || n > total - y) return false;
    const uint32_t* px = reinterpret_cast<const uint32_t*>(buf.uni.data() + x);
    const uint32_t* py = reinterpret_cast<const uint32_t*>(buf.uni.data() + y);
    if (!n) return true;
    if (px[0] != py[0]) return false;
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
    size_t rem = n;
    while (rem >= 16u) {
        const uint32x4_t d0 = veorq_u32(vld1q_u32(px), vld1q_u32(py));
        const uint32x4_t d1 = veorq_u32(vld1q_u32(px + 4), vld1q_u32(py + 4));
        const uint32x4_t d2 = veorq_u32(vld1q_u32(px + 8), vld1q_u32(py + 8));
        const uint32x4_t d3 = veorq_u32(vld1q_u32(px + 12), vld1q_u32(py + 12));
        const uint32x4_t acc = vorrq_u32(vorrq_u32(d0, d1), vorrq_u32(d2, d3));
        const uint32x2_t folded = vorr_u32(vget_low_u32(acc), vget_high_u32(acc));
        if ((vget_lane_u32(folded, 0) | vget_lane_u32(folded, 1)) != 0u) return false;
        px += 16u; py += 16u; rem -= 16u;
    }
    while (rem >= 4u) {
        const uint32x4_t d0 = veorq_u32(vld1q_u32(px), vld1q_u32(py));
        const uint32x2_t folded = vorr_u32(vget_low_u32(d0), vget_high_u32(d0));
        if ((vget_lane_u32(folded, 0) | vget_lane_u32(folded, 1)) != 0u) return false;
        px += 4u; py += 4u; rem -= 4u;
    }
    for (size_t i = 0; i < rem; ++i) if (px[i] != py[i]) return false;
    return true;
#else
    return std::memcmp(px + 1, py + 1, (n - 1) * sizeof(uint32_t)) == 0;
#endif
}
bool DrawsMergeable(const CmdBuf& buf, const DrawRec& a, uint32_t aIdxCount, const DrawRec& b) {
    if (a.vtxOffset != b.vtxOffset) return false;
    if (b.idxOffset != a.idxOffset + aIdxCount || !aIdxCount || !b.idxCount) return false;
    if (static_cast<uint64_t>(aIdxCount) + b.idxCount > 0x7FFFFFFFull) return false;
    return DrawsSameState(buf, a, b);
}
// Dynamic draws only (their indices are in buf.idx, cached memory): the same vertex chunk and layout, b's vertices after head's by a whole number
// of strides and still within 16-bit index reach.
int32_t DrawRebaseDelta(const CmdBuf& buf, const DrawRec& head, const DrawRec& b) {
    if (head.vbuf || b.vbuf || head.vchunk != b.vchunk || head.layoutMask != b.layoutMask || b.vtxOffset < head.vtxOffset) return -1;
    if (!b.vtxCount || !b.idxCount || b.idxCount % 3u || head.idxCount % 3u) return -1;
    const uint32_t stride = MakeLayout(head.layoutMask).stride;
    const uint32_t diff = b.vtxOffset - head.vtxOffset;
    if (!stride || diff % stride) return -1;
    const uint32_t delta = diff / stride;
    if (static_cast<uint64_t>(delta) + b.vtxFirst + b.vtxCount > 0x10000u) return -1;
    if (static_cast<size_t>(b.idxOffset) + b.idxCount > buf.idx.size() || static_cast<size_t>(head.idxOffset) + head.idxCount > buf.idx.size()) return -1;
    return static_cast<int32_t>(delta);
}
uint16_t* DrawIdxScratch(size_t count) {
    uint32_t off;
    return reinterpret_cast<uint16_t*>(RingAlloc(count * 2u, 16, off));
}
bool DrawsSameState(const CmdBuf& buf, const DrawRec& a, const DrawRec& b) {
    if (a.vsId != b.vsId || a.fsId != b.fsId) return false;
    if (a.prim != PRIM_TRIANGLES || b.prim != PRIM_TRIANGLES) return false;
    if (a.vbuf != b.vbuf || a.layoutMask != b.layoutMask || a.vchunk != b.vchunk) return false;
    const uint32_t* rsa = reinterpret_cast<const uint32_t*>(&a.rs);
    const uint32_t* rsb = reinterpret_cast<const uint32_t*>(&b.rs);
    if (rsa[0] != rsb[0]) return false;
    if (std::memcmp(rsa + 1, rsb + 1, sizeof(a.rs) - sizeof(uint32_t)) != 0) return false;
    if (a.texMask != b.texMask) return false;
    for (int m = 0; m < 8; ++m) {
        if (!(a.texMask & (1u << m))) continue;
        const TexBind &x = a.tex[m], &y = b.tex[m];
        if (x.texId != y.texId || x.wrapS != y.wrapS || x.wrapT != y.wrapT || x.minFilter != y.minFilter || x.magFilter != y.magFilter || x.lodSteps != y.lodSteps) return false;
    }
    for (int k = 0; k < UB_COUNT; ++k) if (!BlockSame(buf, a, b, k)) return false;
    return true;
}

int DrawPairDiffers(const CmdBuf& buf, const DrawRec& a, const DrawRec& b) {
    if (a.vsId != b.vsId || a.fsId != b.fsId) return 1;
    if (a.vbuf != b.vbuf || a.layoutMask != b.layoutMask || a.vchunk != b.vchunk) return 2;
    if (a.prim != b.prim || std::memcmp(&a.rs, &b.rs, sizeof a.rs)) return 3;
    if (a.texMask != b.texMask) return 4;
    for (int m = 0; m < 8; ++m) if ((a.texMask >> m) & 1u && (a.tex[m].texId != b.tex[m].texId || a.tex[m].wrapS != b.tex[m].wrapS || a.tex[m].wrapT != b.tex[m].wrapT)) return 4;
    if (!BlockSame(buf, a, b, UB_MV) || !BlockSame(buf, a, b, UB_PAL)) return 5;
    if (!BlockSame(buf, a, b, UB_TEV)) return 6;
    if (!BlockSame(buf, a, b, UB_LIGHT)) return 7;
    if (!BlockSame(buf, a, b, UB_TEXM) || !BlockSame(buf, a, b, UB_PROJ)) return 8;
    if (a.vtxOffset != b.vtxOffset || b.idxOffset != a.idxOffset + a.idxCount) return 9;
    return 0;
}
// ---- precomputed draws
static bool PcOn() {
    if (g_pcMode < 0) {
        g_pcMode = G.cfg.disable_precompute ? 0 : 1;
        if (const char* e = ML_TEST_ENV("GXM_PRECOMP")) g_pcMode = std::atoi(e) != 0 ? 1 : 0;
    }
    return g_pcMode != 0;
}
static PcRec* PcGet(const DrawRec& r, SceGxmVertexProgram* vp, const void* vtxBase, const void* idxBase, uint32_t idxCount, SceGxmPrimitiveType prim) {
    StaticBuf& sb = g_static[r.vbuf];
    if (sb.pc && sb.pcVp == vp && sb.pcVtxOff == r.vtxOffset && sb.pcIdxOff == r.idxOffset && sb.pcIdxCnt == idxCount && sb.pcPrim == static_cast<uint32_t>(prim)) return sb.pc;
    const auto keep = [&](PcRec* rec) {
        sb.pc = rec; sb.pcVp = vp; sb.pcVtxOff = r.vtxOffset; sb.pcIdxOff = r.idxOffset; sb.pcIdxCnt = idxCount; sb.pcPrim = static_cast<uint32_t>(prim);
        return rec;
    };
    const PcKey key{r.vbuf, sb.gen, r.vtxOffset, r.idxOffset, idxCount, static_cast<uint32_t>(prim), vp};
    const size_t fidx = PcKeyHash{}(key) & (kFrontCacheSize - 1u);
    if (g_pcFront[fidx].rec && g_pcFront[fidx].key == key) return keep(g_pcFront[fidx].rec);
    auto it = g_pc.find(key);
    if (it != g_pc.end()) { g_pcFront[fidx].key = key; g_pcFront[fidx].rec = it->second; return keep(it->second); }
    // A buffer that is drawn once and rebuilt (meshes the game changes every picture) is not worth a record: memory block, map node, set-up calls, and the whole
    // table thrown away each time it is full. The first draw of a key goes the ordinary way; the second one makes the record. GXM_PC_LAZY=0: at once.
    static const bool lazy = [] { const char* e = ML_TEST_ENV("GXM_PC_LAZY"); return !e || std::atoi(e) != 0; }();
    if (lazy) {
        static uint32_t seen[2048][4];           // the last four new keys of each set
        const uint32_t h = static_cast<uint32_t>(PcKeyHash{}(key)) | 1u;
        uint32_t* const s = seen[(h >> 11) & 2047u];
        if (s[0] != h && s[1] != h && s[2] != h && s[3] != h) { s[3] = s[2]; s[2] = s[1]; s[1] = s[0]; s[0] = h; return nullptr; }
    }
    if (g_pc.size() >= kPcMax) PcClear();
    const unsigned sz = sceGxmGetPrecomputedDrawSize(vp);
    PcRec* rec = new PcRec();
    if (!sz || !MemAlloc(POOL_LPDDR, sz, 16, rec->mem)) { delete rec; return nullptr; }
    const void* streams[2] = {vtxBase, g_constMem.ptr};
    if (sceGxmPrecomputedDrawInit(&rec->pd, vp, rec->mem.ptr) < 0 || sceGxmPrecomputedDrawSetAllVertexStreams(&rec->pd, streams) < 0) {
        MemFreeNow(rec->mem); delete rec; g_pcMode = 0; Log("[gxm] precomputed draws refused by the GPU library: off"); return nullptr;
    }
    sceGxmPrecomputedDrawSetParams(&rec->pd, prim, SCE_GXM_INDEX_FORMAT_U16, idxBase, idxCount);
    ++PC.pcMade;
    g_pc[key] = rec;
    g_pcFront[fidx].key = key; g_pcFront[fidx].rec = rec;
    return keep(rec);
}

// [gxm-draw]: where a draw's time goes, from one draw in 16 (GXM_DRAWPROF=0 off; only where [gxm-cpu] is on).
namespace {
struct DrawSample {
    bool on; double t = 0.0;
    explicit DrawSample(bool o) : on(o) { if (__builtin_expect(on, 0)) { t = NowMs(); ++g_drawProf.n; } }
    void mark(int k) { if (__builtin_expect(on, 0)) { const double u = NowMs(); g_drawProf.ms[k] += u - t; t = u; } }
};
bool SampleThis() {
    static const bool want = [] { const char* e = ML_TEST_ENV("GXM_DRAWPROF"); return !e || std::atoi(e) != 0; }();
    static uint32_t c = 0;
    return g_cpuSplit && want && (++c & 15u) == 0;
}
}
void Draw(const CmdBuf& buf, const DrawRec& r, uint32_t idxOverride, const uint16_t* idxData) {
    DrawSample prof(SampleThis());
    uint32_t idxCount = idxOverride ? idxOverride : r.idxCount;
    Shader* vs = r.vsId < g_vsById.size() ? g_vsById[r.vsId] : nullptr;
    Shader* fs = r.fsId < g_fsById.size() ? g_fsById[r.fsId] : nullptr;
    if (vs && vs->failed) ShaderRetry(vs);          // a transient patcher failure is retried (throttled); anything else stays dropped (and was logged once)
    if (fs && fs->failed) ShaderRetry(fs);
    if (!SceneOpen() || !g_constMem.ptr || !vs || !fs || !idxCount || r.rs.cull == CULL_ALL) { NoteDrawCounts(0, 1); return; }
    if (!r.rs.colorWrite && !r.rs.alphaWrite && !(r.rs.depthTest && r.rs.depthWrite)) return;   // writes nothing
    Shader* drawVs = vs;
    Shader* drawFs = fs;
    if (vs->failed || fs->failed) {
        if (vs->pending) ShaderNotePendingDraw(vs);
        if (fs->pending) ShaderNotePendingDraw(fs);
        const int fb = SmartFallbackMode();
        if (fb <= 0) { NoteDrawCounts(0, 1); return; }
        const uint32_t ubRows = (r.ublock[UB_TEV] != kNoBlock && r.ublock[UB_TEV] < buf.uni.size())
            ? std::min<uint32_t>(kUbSize[UB_TEV] / 4u, static_cast<uint32_t>((buf.uni.size() - r.ublock[UB_TEV]) / 4u))
            : 0u;
        if (!vs->failed && vs->prog && fs->failed) {
            Shader* subFs = nullptr;
            // Tier 1: exact general-form sibling (vgx::keys27::GeneralChain)
            uint16_t chain[3];
            const int nChain = vgx::keys27::GeneralChain(r.fsId, chain);
            for (int ci = 0; ci < nChain; ++ci) {
                const uint16_t gid = chain[ci];
                if (gid < g_fsById.size()) {
                    Shader* genFs = g_fsById[gid];
                    if (genFs && !genFs->failed && genFs->prog && genFs->texMask == fs->texMask) {
                        const bool atPassFb = !fs->hasDiscard && genFs->hasDiscard &&
                                              r.fsId < vgx::keys27::kMaxIds && vgx::keys27::g_link[r.fsId].kind == vgx::keys27::kAtPass;
                        if ((genFs->hasDiscard == fs->hasDiscard || atPassFb) && (atPassFb || genFs->nTev <= fs->nTev) && TevRowsSafe(*genFs, ubRows)) {
                            subFs = genFs;
                            break;
                        }
                    }
                }
            }
            // Tier 2: per-VS stand-in index (same vsId, same texMask, safe nTev / tevSrc)
            if (!subFs && fb >= 2) subFs = StandInPick(r.vsId, fs, ubRows);
            // the draw's first texture, unshaded (mode 1)
            if (!subFs && fb == 1 && (fs->texMask & 1u) && TexMayStandFor(r, *fs)) {
                Shader* t = fs->hasDiscard ? g_standInTexCut : g_standInTex;
                if (t && !t->failed && t->prog) subFs = t;
            }
            // Tier 3: precompiled flat proxy FS (0 varyings, 0 samplers, 0 uniforms)
            if (!subFs && fb >= 2 && ProxyMayStandFor(r, *fs) && g_proxyFsFlat && !g_proxyFsFlat->failed && g_proxyFsFlat->prog) subFs = g_proxyFsFlat;
            if (!subFs) { NoteDrawCounts(0, 1); return; }
            drawFs = subFs;
            NoteStandIn(r.vsId, r.fsId, *subFs);
        } else if (vs->failed) {
            // Tier 3: precompiled rigid position-only proxy VS + flat proxy FS (rigid meshes with UB_PROJ + UB_MV only)
            const bool canProxyVs = fb >= 2 && g_proxyVsPos && !g_proxyVsPos->failed && g_proxyVsPos->prog && g_proxyVsPos->attrReg[AT_POS] >= 0 &&
                                    g_proxyFsFlat && !g_proxyFsFlat->failed && g_proxyFsFlat->prog &&
                                    vs->nPal == 0 && r.ublock[UB_PAL] == kNoBlock &&
                                    r.ublock[UB_PROJ] != kNoBlock && static_cast<size_t>(r.ublock[UB_PROJ]) + 16u <= buf.uni.size() &&
                                    r.ublock[UB_MV] != kNoBlock && static_cast<size_t>(r.ublock[UB_MV]) + 24u <= buf.uni.size();
            if (!canProxyVs || !ProxyMayStandFor(r, *fs)) { NoteDrawCounts(0, 1); return; }
            drawVs = g_proxyVsPos;
            drawFs = g_proxyFsFlat;
        } else {
            NoteDrawCounts(0, 1);
            return;
        }
    }
    if (!drawVs || !drawFs || drawVs->failed || drawFs->failed || !drawVs->prog || !drawFs->prog) { NoteDrawCounts(0, 1); return; }
    // test builds, to find out why a picture is black: GXM_PROBE_DRAW=1 flat fragment shader, 2 no depth test and no culling, 3 both
    static const int probe = [] { const char* e = ML_TEST_ENV("GXM_PROBE_DRAW"); return e ? std::atoi(e) : 0; }();
    if ((probe & 1) && g_proxyFsFlat && g_proxyFsFlat->prog) drawFs = g_proxyFsFlat;
    const bool usingProxy = (drawVs != vs || drawFs != fs);
    const SceGxmPrimitiveType prim = r.prim == PRIM_LINES ? SCE_GXM_PRIMITIVE_LINES : r.prim == PRIM_POINTS ? SCE_GXM_PRIMITIVE_POINTS : SCE_GXM_PRIMITIVE_TRIANGLES;
    if (prim == SCE_GXM_PRIMITIVE_TRIANGLES) idxCount -= idxCount % 3u;
    else if (prim == SCE_GXM_PRIMITIVE_LINES) idxCount -= idxCount % 2u;
    if (!idxCount) { NoteDrawCounts(0, 1); return; }
    const uint8_t* vtxBase;
    const uint8_t* idxBase;
    const size_t idxBytes = static_cast<size_t>(r.idxOffset) * 2u + static_cast<size_t>(idxCount) * 2u;
    if (r.vbuf) {
        if (r.vbuf >= g_static.size() || !g_static[r.vbuf].vtx || !g_static[r.vbuf].idx) { NoteDrawCounts(0, 1); return; }
        const StaticBuf& sb = g_static[r.vbuf];
        if (r.vtxOffset >= sb.vtx.size || idxBytes > sb.idx.size) { NoteDrawCounts(0, 1); return; }
        vtxBase = static_cast<const uint8_t*>(sb.vtx.ptr) + r.vtxOffset;
        idxBase = static_cast<const uint8_t*>(sb.idx.ptr) + static_cast<size_t>(r.idxOffset) * 2u;
    } else {
        if (!g_dynVtx || !g_dynIdx) { NoteDrawCounts(0, 1); return; }
        const size_t chunk = (!buf.vtxChunks.empty() && r.vchunk < buf.vtxChunks.size()) ? buf.vtxChunks[r.vchunk] : 0;
        if (chunk + r.vtxOffset >= g_dynVtxBytes || (!idxData && idxBytes > g_dynIdxBytes)) { NoteDrawCounts(0, 1); return; }
        vtxBase = g_dynVtx + chunk + r.vtxOffset;
        idxBase = idxData ? reinterpret_cast<const uint8_t*>(idxData) : g_dynIdx + static_cast<size_t>(r.idxOffset) * 2u;
    }
    // the programs: the same (vs, layout) / (vs, fs, blend) as the previous draw is the usual case, so the hash lookups are skipped
    const bool maskFull = (g_maskFull || r.rs.rgb8Efb) && !r.rs.blend && r.rs.colorWrite && !r.rs.alphaWrite && !r.rs.dstAlphaZero && !r.stOp;
    const uint32_t bk = BlendKey(r.rs) | (r.rs.dstAlphaZero == 2 ? 1u << 13 : 0u) | (maskFull ? (1u << 11) : 0u);
    const bool useMsaa = !g_xform.active || g_xform.msaa;
    const bool fpUtil = (drawVs->vgxId == 0xFFFF || drawFs->vgxId == 0xFFFF);
    SceGxmVertexProgram* vp = (S.cvVs == drawVs && S.cvLayout == r.layoutMask) ? S.cvVp : GetVertexProgram(*drawVs, r.layoutMask);
    SceGxmFragmentProgram* fp = (S.cfVs == drawVs && S.cfFs == drawFs && S.cfKey == bk) ? S.cfFp : GetFragmentProgram(*drawVs, *drawFs, bk, useMsaa, fpUtil);
    if (!vp || !fp) { NoteDrawCounts(0, 1); return; }
    S.cvVs = drawVs; S.cvLayout = r.layoutMask; S.cvVp = vp;
    S.cfVs = drawVs; S.cfFs = drawFs; S.cfKey = bk; S.cfFp = fp;
    prof.mark(0);
    if (__builtin_expect(probe & 2, 0)) {
        RenderState prs = r.rs;
        prs.depthTest = false; prs.cull = CULL_NONE;
        if (!SetRenderState(prs, r.prim)) return;
    } else if (!SetRenderState(r.rs, r.prim)) return;
    if (!S.valid) { sceGxmSetViewportEnable(G.ctx, SCE_GXM_VIEWPORT_ENABLED); S.valid = true; }
    prof.mark(1);
    bool vDirty = false, fDirty = false;
    UpdateVertexUniforms(*drawVs, buf, r, vDirty);
    UpdateFragmentUniforms(*drawFs, buf, r, fDirty);
    prof.mark(2);
    if (S.vp != vp) { sceGxmSetVertexProgram(G.ctx, vp); S.vp = vp; vDirty = true; S.strm0 = S.strm1 = nullptr; ++PC.stateSets; } else ++PC.stateSkipped;
    if (S.fp != fp) { sceGxmSetFragmentProgram(G.ctx, fp); S.fp = fp; fDirty = true; ++PC.stateSets; } else ++PC.stateSkipped;
    if (S.vs != drawVs) { S.vs = drawVs; vDirty = true; }
    if (S.fs != drawFs) { S.fs = drawFs; fDirty = true; }
    if (vDirty && !FlushUniforms(*drawVs, true)) { S.vs = nullptr; if (fDirty) S.fs = nullptr; NoteDrawCounts(0, 1); return; }
    if (fDirty && !FlushUniforms(*drawFs, false)) { S.fs = nullptr; NoteDrawCounts(0, 1); return; }
    prof.mark(3);
    const bool allowAniso = !r.rs.blend && r.rs.depthWrite;
    for (int m = 0; m < 8; ++m) if (r.texMask & (1u << m)) BindTexture(*drawFs, m, r.tex[m], allowAniso);
    SetPrimState(r);
    prof.mark(4);
    if (r.vbuf && !usingProxy && PcOn()) {
        if (PcRec* rec = PcGet(r, vp, vtxBase, idxBase, idxCount, prim)) {
            if (sceGxmDrawPrecomputed(G.ctx, &rec->pd) >= 0) {
                S.strm0 = S.strm1 = nullptr;                          // (what the precomputed words left bound is not tracked)
                ++PC.precomputed;
                StandInRecord(r.vsId, fs);
                NoteDrawCounts(1, 0);
                prof.mark(5);
                return;
            }
            g_pcMode = 0; Log("[gxm] sceGxmDrawPrecomputed failed: precomputed draws off");
        }
    }
    if (S.strm0 != vtxBase) {
        const int sr = sceGxmSetVertexStream(G.ctx, 0, vtxBase);
        if (sr < 0) { Log("[gxm] sceGxmSetVertexStream(0) failed 0x%08x", static_cast<unsigned>(sr)); S.strm0 = nullptr; NoteDrawCounts(0, 1); return; }
        S.strm0 = vtxBase; ++PC.stateSets;
    } else ++PC.stateSkipped;
    if (S.strm1 != g_constMem.ptr) {
        const int sr = sceGxmSetVertexStream(G.ctx, 1, g_constMem.ptr);
        if (sr < 0) { Log("[gxm] sceGxmSetVertexStream(1) failed 0x%08x", static_cast<unsigned>(sr)); S.strm1 = nullptr; NoteDrawCounts(0, 1); return; }
        S.strm1 = g_constMem.ptr;
    }
    const int dr = sceGxmDraw(G.ctx, prim, SCE_GXM_INDEX_FORMAT_U16, idxBase, idxCount);
    if (dr < 0) {
        static uint32_t logs = 0;
        if (logs < 8u) { ++logs; Log("[gxm] sceGxmDraw failed 0x%08x", static_cast<unsigned>(dr)); }
        NoteDrawCounts(0, 1);
        return;
    }
    if (!usingProxy) StandInRecord(r.vsId, fs);
    NoteDrawCounts(1, 0);
    prof.mark(5);
}

// ---- utility quads (own shaders, own tiny vertex stream from the ring)
void DrawUtilQuad(const UtilQuad& q) {
    ScissorMaskRestore();       // a clear in the middle of a scene covers what it says, not the last draw's scissor
    if (!SceneOpen() || q.tw <= 0 || q.th <= 0 || !q.vs || !q.fs || q.vs->failed || q.fs->failed || q.vs->attrReg[AT_POS] < 0) return;
    struct V { float x, y, z, w, u, v; };
    uint32_t off;
    uint8_t* mem = RingAlloc(sizeof(V) * 4 + 16, 16, off);
    if (!mem) return;
    V* v = reinterpret_cast<V*>(mem);
    // same viewport machinery as the vgx draws (a known-good path), set to the identity pixel mapping of the target: NDC x,y in -1..1 map to 0..tw, 0..th (row 0 first),
    // NDC z = 2 * depth - 1 maps to the depth value
    auto nx = [&](float px) { return px / q.tw * 2.f - 1.f; };
    auto ny = [&](float py) { return py / q.th * 2.f - 1.f; };
    const float nz = q.z * 2.f - 1.f;
    v[0] = {nx(q.x0), ny(q.y0), nz, 1.f, q.uv[0], q.uv[1]};
    v[1] = {nx(q.x1), ny(q.y0), nz, 1.f, q.uv[2], q.uv[1]};
    v[2] = {nx(q.x0), ny(q.y1), nz, 1.f, q.uv[0], q.uv[3]};
    v[3] = {nx(q.x1), ny(q.y1), nz, 1.f, q.uv[2], q.uv[3]};
    uint16_t* idx = reinterpret_cast<uint16_t*>(mem + sizeof(V) * 4);
    idx[0] = 0; idx[1] = 1; idx[2] = 2; idx[3] = 2; idx[4] = 1; idx[5] = 3;
    static SceGxmVertexAttribute ua[2];
    static SceGxmVertexStream us[1];
    if (!ua[0].componentCount) {
        ua[0] = {0, 0, SCE_GXM_ATTRIBUTE_FORMAT_F32, 4, 0};
        ua[1] = {0, 16, SCE_GXM_ATTRIBUTE_FORMAT_F32, 2, 0};
        us[0] = {sizeof(V), SCE_GXM_INDEX_SOURCE_INDEX_16BIT};
    }
    ua[0].regIndex = static_cast<uint16_t>(q.vs->attrReg[AT_POS]);
    const unsigned uaCount = q.vs->attrReg[AT_TEX0] >= 0 ? 2u : 1u;
    if (uaCount == 2u) ua[1].regIndex = static_cast<uint16_t>(q.vs->attrReg[AT_TEX0]);
    SceGxmVertexProgram* vp = GetVertexProgram(*q.vs, uaCount == 2u ? 0u : 1u, true, ua, uaCount, us, 1);
    uint32_t bk = (q.blend ? (1u | (static_cast<uint32_t>(BF_SRC_ALPHA) << 2) | (static_cast<uint32_t>(BF_INV_SRC_ALPHA) << 6)) : 0u) | (q.colorMask ? 1u << 10 : 0u) | (q.alphaMask ? 1u << 11 : 0u);
    SceGxmFragmentProgram* fp = GetFragmentProgram(*q.vs, *q.fs, bk, q.msaa, true);
    if (!vp || !fp) return;
    if (S.prim != PRIM_TRIANGLES) InvalidateState();       // (filled triangles)
    sceGxmSetViewportEnable(G.ctx, SCE_GXM_VIEWPORT_ENABLED);
    sceGxmSetViewport(G.ctx, q.tw * 0.5f, q.tw * 0.5f, q.th * 0.5f, q.th * 0.5f, 0.5f, 0.5f);
    sceGxmSetRegionClip(G.ctx, SCE_GXM_REGION_CLIP_OUTSIDE, 0, 0, static_cast<uint32_t>(q.tw - 1), static_cast<uint32_t>(q.th - 1));
    sceGxmSetCullMode(G.ctx, SCE_GXM_CULL_NONE);
    const SceGxmDepthFunc df = q.depthAlways ? SCE_GXM_DEPTH_FUNC_ALWAYS : SCE_GXM_DEPTH_FUNC_LESS_EQUAL;
    sceGxmSetFrontDepthFunc(G.ctx, df); sceGxmSetBackDepthFunc(G.ctx, df);
    const SceGxmDepthWriteMode dw = q.depthWrite ? SCE_GXM_DEPTH_WRITE_ENABLED : SCE_GXM_DEPTH_WRITE_DISABLED;
    sceGxmSetFrontDepthWriteEnable(G.ctx, dw); sceGxmSetBackDepthWriteEnable(G.ctx, dw);
    sceGxmSetVertexProgram(G.ctx, vp);
    sceGxmSetFragmentProgram(G.ctx, fp);
    auto writeUtilVec4 = [](Shader& sh, int idx, const float src[4]) {
        const int16_t off = sh.util[idx];
        if (off < 0) return;
        const size_t words = sh.utilHalf[idx] ? 2u : 4u;
        if (static_cast<size_t>(off) + words > sh.shadow.size()) return;
        if (sh.utilHalf[idx]) F32ToF16Array(reinterpret_cast<uint16_t*>(sh.shadow.data() + off), src, 4u);
        else std::memcpy(sh.shadow.data() + off, src, 16);
    };
    for (int i = 0; i < 2; ++i) writeUtilVec4(*q.vs, i, q.vsU[i]);
    for (unsigned i = 0; i < q.fsUCount && i < 8; ++i) writeUtilVec4(*q.fs, static_cast<int>(i), q.fsU[i]);
    if (!FlushUniforms(*q.vs, true) || !FlushUniforms(*q.fs, false)) { InvalidateState(); return; }
    if (q.src && q.fs->srcUnit >= 0 && q.fs->srcUnit < 16) {
        SceGxmTexture t = *q.src;
        sceGxmTextureSetUAddrMode(&t, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetVAddrMode(&t, SCE_GXM_TEXTURE_ADDR_CLAMP);
        sceGxmTextureSetMinFilter(&t, q.linear ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
        sceGxmTextureSetMagFilter(&t, q.linear ? SCE_GXM_TEXTURE_FILTER_LINEAR : SCE_GXM_TEXTURE_FILTER_POINT);
        const int sr = sceGxmSetFragmentTexture(G.ctx, static_cast<unsigned>(q.fs->srcUnit), &t);
        if (sr < 0) { Log("[gxm] util sceGxmSetFragmentTexture failed 0x%08x", static_cast<unsigned>(sr)); InvalidateState(); return; }
    }
    const int vsr = sceGxmSetVertexStream(G.ctx, 0, mem);
    if (vsr < 0) { Log("[gxm] util sceGxmSetVertexStream failed 0x%08x", static_cast<unsigned>(vsr)); InvalidateState(); return; }
    const int dr = sceGxmDraw(G.ctx, SCE_GXM_PRIMITIVE_TRIANGLES, SCE_GXM_INDEX_FORMAT_U16, idx, 6);
    if (dr < 0) Log("[gxm] util sceGxmDraw failed 0x%08x", static_cast<unsigned>(dr));
    InvalidateState();      // the next vgx draw re-sets viewport, clip, cull, depth, programs and textures
}

} } // namespace vgx::gxm
