// vgx_hsdnative.cpp — Phase 2 pre-resolved DrawRec & static geometry bypass.
#include "vgx_state.h"
#include "vgx_j3n2.h"
#include "vgx_rowbounds.h"
#include "vgx_fesplit.h"
#include "vgx_guestmem.h"
#include "vgx_vcache.h"
#include "vgx_fe_keep.h"
#include "vgx_fe_fast.h"
#include "vgx_fe_order.h"
#include "vgx_workload.h"
#include "../../include/port/diagnostics.h" // (PORT_RUNTIME_DIAGNOSTICS)
#include "vgx_menu60.h"  // (GXV_FOGCUT=3: FogPlan)
#include "vgx_tevfold.h" // (GXV_FOGCUT=3: folded menu layers)
#include "../../include/port/melee_ab.h"
#include "../../../sdk-gx/include/hsd_native.h"

#define XXH_INLINE_ALL
#include <xxhash.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <memory>
#include <unordered_map>
#include <utility>
#include <vector>

extern "C" int port_vgx_efb_samples(void) __attribute__((weak));

namespace vgx {
namespace hsdn_bridge {
void ResolveFromSnapshotTexSize(const MobjSnapshot& snap, uint16_t vcdMtxMask, uint8_t palCls, uint16_t fogOverride,
                                const uint16_t texW[8], const uint16_t texH[8],
                                uint16_t& outFsId, uint16_t& outVsId, FsKey& outFsKey, VsKey& outVsKey,
                                RenderState& outRs, float outTev[128], float outTexm[192], uint32_t& outTexmLen);
void FillLodSamplerFromSnapshot(const MobjSnapshot& snap, const FsKey& fs, TexBind tex[8]);
uint64_t UniEpoch();
uint64_t LiveLightSigN(uint32_t nLights);
void PrefetchOut(uint32_t uniLines); // (GXV_FE_OUTPF)
void PatchFogWords(uint8_t fog, float* tb); // (a key's fog type)
void ClearFogWords(uint8_t fog, float* tb);
uint32_t LiveLightMeta(const VsKey& vs, uint32_t& outNvec);
const uint32_t* LiveLightWordsPtr(int i);
void BuildLightBlockMeta(uint32_t meta, const uint32_t* xfChan4, const uint32_t* lightWords13, uint32_t& outOff);
void BuildMtxBlocksFromGWithId(uint16_t vsId, const VsKey& vs, uint32_t& outMvOff, uint32_t& outTexmOff, uint32_t& outPalOff);
void BuildLocalHsdnMtx(split::HsdnMtxState& st,
                       uint32_t k, bool hasNrm, const float* posPtr, const float* nrmPtr,
                       bool needMv, bool needPal, uint8_t posRows, uint8_t nrmRows, bool nrmTexOn,
                       const float* directTexmBase, uint32_t texmLen, uint64_t texmDynPlan,
                       uint32_t& outMvOff, uint32_t& outTexmOff, uint32_t& outPalOff);
bool EmitPreResolvedDrawFast(uint16_t vsId, uint16_t fsId, uint8_t texMask, uint32_t layoutMask, uint32_t vbuf,
                             const RenderState& rs, const TexBind tex[8], const uint32_t ublock[UB_COUNT],
                             const FsKey* fsForDiag, const VsKey* vsForDiag,
                             const Chunk* chunks, uint32_t nChunks,
                             const void* rowBoxes, uint32_t nRowBoxes, bool skipNote,
                             const float* posPtr, uint32_t posMatCount, bool mtxFromG);
void RebuildTevColorsFromSnapshot(const MobjSnapshot& snap, const FsKey& fs, float tb[128]);
void PatchAtFastTev(const FsKey& fs, float* tb);
bool FlatFogCutFrame();
bool FoldFrame(); // (GXV_FOGCUT=3: vgx_draw.cpp)
void FoldFog(const float* pos, uint32_t k, bool rigid, const void* boxes, uint32_t nBoxes, menu60::FogPlan& out, float color[3], float zRange[2]);
bool FoldBaseKey(const MobjSnapshot& snap, FsKey& out);
void PrefetchDrawRec(); // (GXV_FE_HSDNPF bit 4: vgx_draw.cpp)
} // namespace hsdn_bridge

namespace hsdn_tex {
struct CacheGens {
    uint32_t erase;
    uint32_t copies;
    uint32_t patch;
    bool verify;
};
CacheGens GetCacheGens();
bool StampEveryPicture(); // (GXV_FE_FAST) near a texture budget: "last used" has to be exact
bool EntryHasHdWait(void* entryPtr);
bool EntryHdWaitReady(void* entryPtr, bool expectedHd);
bool TouchEntryFenced(void* entryPtr, const void* data, uint32_t size, bool expectedHd, uint64_t frame, uint64_t writeEpoch, bool alreadyFenced);
void TouchCopyTexId(uint32_t texId, uint64_t frame);
bool ResolveSavedTexture(const uint32_t regs[5], bool isCi, uint32_t tlut64, uint32_t tlut65,
                         TexBind& outBind, uint16_t& outW, uint16_t& outH,
                         void*& outEntry, const void*& outData, uint32_t& outSize,
                         bool& outHd, bool& outIsCopy,
                         const void*& outTlutData, uint32_t& outTlutBytes);
} // namespace hsdn_tex

namespace hsdn {

namespace {

constexpr uint32_t kHsdnBufIdBase = 1024u;

uint8_t* g_seg[2] = {nullptr, nullptr};
uint32_t g_copyEpoch = 1;
uint32_t g_newCopyAddrEpoch = 1;
std::vector<uint32_t> g_copyAddrs;

uint32_t g_nextBufId = kHsdnBufIdBase;
std::deque<std::pair<uint64_t, uint32_t>> g_quarBufIds;

inline uint32_t AllocHsdnBufId() {
    const uint64_t curFrame = hsdn_bridge::CurrentFrame();
    if (!g_quarBufIds.empty() && curFrame >= g_quarBufIds.front().first + 4u) {
        const uint32_t id = g_quarBufIds.front().second;
        g_quarBufIds.pop_front();
        return id;
    }
    return g_nextBufId++;
}

inline void FreeHsdnBufId(uint32_t id) {
    if (id >= kHsdnBufIdBase) {
        g_quarBufIds.emplace_back(hsdn_bridge::CurrentFrame(), id);
    }
}

inline uint16_t be16(const uint8_t* p) {
    return static_cast<uint16_t>((static_cast<uint16_t>(p[0]) << 8) | p[1]);
}

// ---- Static PObj buffers (decoded once from .dat, indexed by buf_handle) ----
struct PobjEntry {
    bool valid = false;
    uint32_t vgxBufId = 0;
    uint32_t layoutMask = 0;
    uint16_t vcdMtxMask = 0;
    uint8_t  maxMtxRow = 0;
    feorder::Vec<hsdn_bridge::Chunk> chunks; // (GXV_FE_ORDER)
    feorder::Vec<hsdn_bridge::Chunk> optChunks; // Tipsify-reordered indices for opaque order-independent draws
    std::vector<RowBox> rowBoxes;
};

std::vector<PobjEntry> g_pobjs;
// GXV_FE_ORDER (default 1, 0 in Safe Start, a MELEE_AB arm; vgx_fe_order.h): read when a material or geometry is made (a scene's tables are emptied before the next arm is set).
void OrderReset() { feorder::Cells().Reset(); } // (with every table empty)
inline void OrderLatch() {
    static port::AbKnob k("GXV_FE_ORDER", 1);
    feorder::Cells().on = k.get() != 0;
}
PlanCache g_planCache;
bool g_planDirty = true;

// ---- Resolved MObj materials (hot/cold split, indexed by mobj_handle) ----
struct MobjVariantCold {
    FsKey fsKey{};
    VsKey vsKey{};
    float tevBlock[128] = {};
    float texmBlock[192] = {};
};

struct MobjVariant {
    RenderState baseRs{};
    uint64_t tevFrame = 0;
    uint64_t texmFrame = 0;
    uint64_t lightFrame = 0;
    uint64_t lightSig = 0;
    uint32_t notedLayoutMask = 0;
    uint32_t tevLen = 0;
    uint32_t texmLen = 0;
    uint32_t tevOff = kNoBlock;
    uint32_t fogHash = 0;
    uint32_t fogGen = 0;
    uint32_t texmOff = kNoBlock;
    uint32_t lightGen = 0;
    uint32_t lightOff = kNoBlock;
    uint32_t lightMeta = 0;
    uint32_t persistTevId = kNoBlock;
    uint32_t persistTexmId = kNoBlock;
    uint32_t tevChg = 0, texmChg = 0; // (GXV_FE_KEEP) the picture the block last changed in
    uint16_t tevKeep = 0, texmKeep = 0; // (GXV_FE_KEEP) the block's number in g_keep; 0: none
    uint16_t vcdMtxMask = 0;
    uint16_t ltTrim = 0;
    uint16_t fsId = 0;
    uint16_t vsId = 0;
    uint16_t resolvedFs[4] = {0xFFFFu, 0xFFFFu, 0xFFFFu, 0xFFFFu};
    uint16_t fogBits = 0; // (LiveFogBits, 0 without fog; GXV_FOGCUT=3: the tevfold code)
    uint8_t  palCls = 0;
    uint8_t  texMask = 0;
    uint8_t  ciMask = 0;
    uint8_t  palPosRows = 0;
    uint8_t  palNrmRows = 0;
    uint8_t  notedCullMask[4] = {};
    bool     texMaskReady = false;
    bool     fsHasFog = false;
    bool     fsHasInd = false;
    bool     fsIndPre = false;
    bool     needMv = true;
    bool     needPal = false;
    bool     lightHasVecs = false;
    bool     tevSlotValid = false;
    bool     texmSlotValid = false;
    bool     indSizeDirty = false;
};
static_assert(sizeof(MobjVariant) <= 256, "hot MobjVariant must stay <= 256 B");

// GXV_FOGCUT=3 (vgx_tevfold.h): an object's material as a folded sum; made at its first draw on a flat screen.
struct FoldState {
    bool planned = false;             // plan is the current material's (false after a change that can change the key)
    bool evaluated = false;           // coef is for the register values in regs
    bool plainTexGens = false;        // no texture coordinate is made from a normal
    uint8_t numTexGens = 0;
    tevfold::Plan plan;
    tevfold::Coef coef;
    int regs[32] = {};
};

struct MobjCold {
    hsdn_bridge::MobjSnapshot snap{};
    std::unique_ptr<FoldState> fold;
    uint16_t texW[8] = {};
    uint16_t texH[8] = {};
    void*    texEntry[8] = {};
    const void* texData[8] = {};
    uint32_t texSize[8] = {};
    const void* tlutData[8] = {};
    uint32_t tlutBytes[8] = {};
    uint64_t tlutWriteGen[8] = {~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull, ~0ull};
    uint64_t tlutCheckedEpoch = ~0ull;
    uint8_t  texHdMask = 0;
    uint8_t  texHdWaitMask = 0;
    uint8_t  texIsCopyMask = 0;
    feorder::Vec<MobjVariantCold> variantsCold;
};

struct MobjEntry {
    TexBind  tex[8];
    feorder::Vec<MobjVariant> variants;
    uint64_t texFrame = 0;
    uint64_t texWriteEpoch = ~0ull;
    uint32_t xfChan[4] = {};
    uint32_t copiesGen = 0;
    uint32_t copyAddrScanEpoch = 0;
    uint32_t texCacheEraseGen = 0;
    uint32_t texCacheCopiesGen = 0;
    uint32_t texPatchGen = 0;
    uint32_t tlutGen = 0;
    uint16_t lastVarIdx = 0;
    uint8_t  numTexGens = 0;
    uint8_t  texMask = 0;
    uint8_t  ciMask = 0;
    uint8_t  texIsCiMask = 0;
    uint8_t  texmDynCode[8] = {};
    bool     valid = false;
    bool     texResolved = false;
    bool     usesCopyTex = false;
    bool     usesGlobalTlut = false;
    bool     tevDirty = true;
    bool     texmDirty = true;
    bool     lightDirty = true;
    bool     texmHasDyn = false;
};
static_assert(sizeof(MobjEntry) <= 512, "hot MobjEntry must stay <= 512 B");

std::vector<MobjEntry> g_mobjs;
std::vector<MobjCold> g_mobjCold;

#include "vgx_fe_hsdnpf.inc"

uint32_t g_nextPersistTevId = 0;
std::vector<uint32_t> g_freePersistTevIds;
uint32_t g_nextPersistTexmId = 0;
std::vector<uint32_t> g_freePersistTexmIds;
uint32_t g_liveMobjCount = 0;
fekeep::Store g_keep; // (GXV_FE_KEEP, below)

inline uint32_t AllocPersistTevId() {
    if (!g_freePersistTevIds.empty()) {
        const uint32_t id = g_freePersistTevIds.back();
        g_freePersistTevIds.pop_back();
        return id;
    }
    return g_nextPersistTevId++;
}
inline void FreePersistTevId(uint32_t id) {
    if (id != kNoBlock) g_freePersistTevIds.push_back(id);
}
inline uint32_t AllocPersistTexmId() {
    if (!g_freePersistTexmIds.empty()) {
        const uint32_t id = g_freePersistTexmIds.back();
        g_freePersistTexmIds.pop_back();
        return id;
    }
    return g_nextPersistTexmId++;
}
inline void FreePersistTexmId(uint32_t id) {
    if (id != kNoBlock) g_freePersistTexmIds.push_back(id);
}
inline void ReleaseMobjPersistSlots(MobjEntry& me) {
    for (MobjVariant& v : me.variants) {
        FreePersistTevId(v.persistTevId);
        v.persistTevId = kNoBlock;
        FreePersistTexmId(v.persistTexmId);
        v.persistTexmId = kNoBlock;
        g_keep.Release(v.tevKeep);
        g_keep.Release(v.texmKeep);
        v.tevKeep = v.texmKeep = 0;
    }
}
inline void ResetAllPersistPools() {
    g_freePersistTevIds.clear();
    g_nextPersistTevId = 0;
    g_freePersistTexmIds.clear();
    g_nextPersistTexmId = 0;
    split::PreResetPersist();
}

// ---- Frame-level caches for live state shared across native draws ----
uint64_t g_projFrame = 0;
uint32_t g_projGen = 0;
uint32_t g_projOff = kNoBlock;

uint64_t g_vpScFrame = 0;
uint32_t g_vpScGen = 0;
RenderState g_liveVpSc{};
bool g_liveEfbAlpha = false;

uint64_t g_lastTevEpoch = 0;
uint32_t g_lastTevLen = 0;
float g_lastTevWords[128] = {};
uint32_t g_lastTevOff = kNoBlock;

struct EpochTevCacheEntry {
    uint64_t epoch = 0;
    uint64_t hash = 0;
    uint32_t len = 0;
    uint32_t off = kNoBlock;
    float words[128] = {};
};
EpochTevCacheEntry g_epochTevCache[64];

uint64_t g_localMtxEpoch = 0;
split::HsdnMtxState g_localMtxState;

uint64_t g_lastLightEpoch = 0;
uint32_t g_lastLightGen = 0;
uint32_t g_lastLightMeta = 0;
uint32_t g_lastLightChan[4] = {};
uint32_t g_lastLightWords[8 * 13] = {};
uint32_t g_lastLightOff = kNoBlock;
uint64_t g_lastLightSig = 0;
uint32_t g_lastLightSigNL = 0;

struct EpochLightCacheEntry {
    uint64_t epoch = 0;
    uint32_t lightGen = 0;
    uint32_t lightMeta = 0;
    uint32_t chan[4] = {};
    uint32_t lightOff = kNoBlock;
    uint64_t lightSig = 0;
};
EpochLightCacheEntry g_epochLightCache[64];

struct LightSigCacheEntry {
    uint32_t gen = 0;
    uint64_t sig = 0;
};
LightSigCacheEntry g_lightSigCache[9];

inline uint32_t HashLightKey(uint32_t meta, const uint32_t chan[4]) {
    uint32_t h = meta * 2654435761u;
    h ^= chan[0] * 2246822519u;
    h ^= chan[1] * 3266489917u;
    h ^= chan[2] * 668265263u;
    h ^= chan[3] * 374761393u;
    return h ^ (h >> 16);
}

MobjEntry* GetMobj(uint32_t h) {
    return (h < g_mobjs.size() && g_mobjs[h].valid) ? &g_mobjs[h] : nullptr;
}
PobjEntry* GetPobj(uint32_t h) {
    return (h < g_pobjs.size() && g_pobjs[h].valid) ? &g_pobjs[h] : nullptr;
}

bool DecodePobjGeometry(const HsdNativeBufUploadPkt* pkt, const HsdNativeAttrDesc* attrs,
                        NoInitBytes& outVtx, std::vector<uint16_t>& outIdx, PobjEntry& pe) {
    const uint8_t* dl = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(pkt->dl_ptr));
    const uint32_t dlBytes = pkt->dl_bytes;
    if (!dl || !dlBytes) return false;

    uint8_t vcd[26] = {};
    VtxAttrFmt vat[8][26] = {};
    ArrayRef savedArrays[26];
    std::memcpy(savedArrays, g.arrays, sizeof savedArrays);

    for (uint32_t i = 0; i < pkt->n_attrs; ++i) {
        const HsdNativeAttrDesc& a = attrs[i];
        int slot = a.attr;
        if (slot == 25) slot = 10; // GX_VA_NBT folds into A_NRM (10)
        if (slot < 0 || slot > 20) continue;
        vcd[slot] = a.attr_type;
        if (slot >= 9) {
            vat[0][slot] = VtxAttrFmt{a.comp_cnt, a.comp_type, a.frac};
            if (a.attr_type != 1 /* GX_DIRECT */) {
                const uint8_t* base = reinterpret_cast<const uint8_t*>(static_cast<uintptr_t>(a.data_ptr));
                if (!base) {
                    std::memcpy(g.arrays, savedArrays, sizeof savedArrays);
                    return false;
                }
                const uint32_t bytes = a.array_bytes ? a.array_bytes : 0x7FFFFFFFu;
                g.arrays[slot] = ArrayRef{base, bytes, a.stride, a.is_le != 0};
            }
        }
    }

    g_planDirty = true;
    const Plan& plan = GetPlanIn(g_planCache, g_planDirty, vcd, vat, 0, false);
    if (!plan.valid || plan.streamSize == 0 || plan.layout.stride == 0) {
        std::memcpy(g.arrays, savedArrays, sizeof savedArrays);
        return false;
    }

    const uint32_t stride = plan.layout.stride;
    pe.layoutMask = plan.layoutMask;
    pe.vcdMtxMask = pkt->vcd_mtx_mask;
    pe.chunks.clear();
    pe.optChunks.clear();
    pe.rowBoxes.clear();

    RowBounds rowBounds(pe.rowBoxes, (pkt->vcd_mtx_mask & 1u) == 0);
    std::vector<uint8_t> tmpVtx;
    std::vector<uint16_t> tmpIdx;
    uint8_t maxRow = pkt->max_mtx_row;

    // Weld vertices per <= 65535-vertex chunk using an open-addressed hash table on vertex bytes.
    struct WeldTable {
        uint32_t stride = 0;
        std::vector<uint8_t> vtx;
        std::vector<uint32_t> buckets;
        std::vector<uint32_t> next;
        std::vector<uint64_t> hashes;

        void Reset(uint32_t s) {
            stride = s;
            vtx.clear();
            buckets.assign(1024, ~0u);
            next.clear();
            hashes.clear();
        }
        uint32_t Count() const { return static_cast<uint32_t>(hashes.size()); }
        void Rehash(uint32_t newCap) {
            buckets.assign(newCap, ~0u);
            const uint32_t mask = newCap - 1u;
            for (uint32_t i = 0; i < hashes.size(); ++i) {
                const uint32_t b = static_cast<uint32_t>(hashes[i]) & mask;
                next[i] = buckets[b];
                buckets[b] = i;
            }
        }
        uint16_t Insert(const uint8_t* v) {
            const uint64_t h = XXH3_64bits(v, stride);
            if (hashes.size() * 2u >= buckets.size()) {
                Rehash(static_cast<uint32_t>(buckets.size()) * 2u);
            }
            const uint32_t mask = static_cast<uint32_t>(buckets.size()) - 1u;
            const uint32_t b = static_cast<uint32_t>(h) & mask;
            for (uint32_t idx = buckets[b]; idx != ~0u; idx = next[idx]) {
                if (hashes[idx] == h && std::memcmp(vtx.data() + static_cast<size_t>(idx) * stride, v, stride) == 0) {
                    return static_cast<uint16_t>(idx);
                }
            }
            const uint32_t id = static_cast<uint32_t>(hashes.size());
            const size_t off = vtx.size();
            vtx.resize(off + stride);
            std::memcpy(vtx.data() + off, v, stride);
            hashes.push_back(h);
            next.push_back(buckets[b]);
            buckets[b] = id;
            return static_cast<uint16_t>(id);
        }
    } weld;
    weld.Reset(stride);

    static const bool vcacheOn = EnvInt("GXV_HSDN_VCACHE", 1) != 0;
    static vcache::Scratch s_vcacheScratch;
    static std::vector<uint16_t> s_nonDeg, s_optIdx;
    bool chunkAllTris = true;
    bool anyOptGain = false;

    std::vector<uint16_t> chunkIdx;
    auto FlushChunk = [&]() {
        if (chunkIdx.empty() || weld.Count() == 0) return;
        const size_t vOff = outVtx.size();
        const size_t iOff = outIdx.size();
        outVtx.resize(vOff + weld.vtx.size());
        std::memcpy(outVtx.data() + vOff, weld.vtx.data(), weld.vtx.size());
        outIdx.insert(outIdx.end(), chunkIdx.begin(), chunkIdx.end());
        const hsdn_bridge::Chunk origChunk{static_cast<uint32_t>(vOff), weld.Count(),
                                           static_cast<uint32_t>(iOff), static_cast<uint32_t>(chunkIdx.size())};
        pe.chunks.push_back(origChunk);
        hsdn_bridge::Chunk optChunk = origChunk;
        if (vcacheOn && chunkAllTris && chunkIdx.size() >= 12u && (chunkIdx.size() % 3u) == 0u && weld.Count() <= 65535u) {
            s_nonDeg.clear();
            s_nonDeg.reserve(chunkIdx.size());
            for (size_t k = 0; k < chunkIdx.size(); k += 3u) {
                const uint16_t a = chunkIdx[k], b = chunkIdx[k + 1u], c = chunkIdx[k + 2u];
                if (a != b && b != c && a != c) {
                    s_nonDeg.push_back(a);
                    s_nonDeg.push_back(b);
                    s_nonDeg.push_back(c);
                }
            }
            if (!s_nonDeg.empty()) {
                s_optIdx.resize(s_nonDeg.size());
                if (vcache::Tipsify(s_nonDeg.data(), static_cast<uint32_t>(s_nonDeg.size()), weld.Count(), 16u,
                                    s_optIdx.data(), s_vcacheScratch)) {
                    const uint32_t beforeMiss = vcache::FifoMisses(chunkIdx.data(), static_cast<uint32_t>(chunkIdx.size()), 16u);
                    const uint32_t afterMiss = vcache::FifoMisses(s_optIdx.data(), static_cast<uint32_t>(s_optIdx.size()), 16u);
                    if (afterMiss < beforeMiss || s_optIdx.size() < chunkIdx.size()) {
                        const size_t optIOff = outIdx.size();
                        outIdx.insert(outIdx.end(), s_optIdx.begin(), s_optIdx.end());
                        optChunk.idxOffset = static_cast<uint32_t>(optIOff);
                        optChunk.idxCount = static_cast<uint32_t>(s_optIdx.size());
                        anyOptGain = true;
                    }
                }
            }
        }
        pe.optChunks.push_back(optChunk);
        weld.Reset(stride);
        chunkIdx.clear();
        chunkAllTris = true;
    };

    for (uint32_t pos = 0; pos < dlBytes;) {
        const uint8_t op = dl[pos++];
        if (op == 0x00) continue;
        if (op < 0x80 || (op & 7u) != 0) {
            std::memcpy(g.arrays, savedArrays, sizeof savedArrays);
            return false;
        }
        if (dlBytes - pos < 2) break;
        const uint32_t cnt = be16(dl + pos);
        pos += 2;
        const uint32_t needBytes = cnt * plan.streamSize;
        if (dlBytes - pos < needBytes) break;
        if (cnt > 0) {
            const uint32_t nIdx = PrimIndices(op & 0xF8u, cnt, 0, nullptr);
            if (nIdx > 0) {
                tmpVtx.resize(static_cast<size_t>(cnt) * stride);
                std::memset(tmpVtx.data(), 0, tmpVtx.size());
                DecodeVertices(plan, dl + pos, cnt, tmpVtx.data(), nullptr);
                const uint32_t decMax = (pkt->vcd_mtx_mask & 1u) ? LastDecodedPosMtxMax() : 0u;
                if (decMax > maxRow) maxRow = static_cast<uint8_t>(std::min<uint32_t>(decMax, 63u));
                rowBounds.Add(tmpVtx.data(), cnt, stride);

                tmpIdx.resize(nIdx);
                PrimIndices(op & 0xF8u, cnt, 0, tmpIdx.data());

                if (weld.Count() + cnt > 65535u) {
                    FlushChunk();
                }
                if ((op & 0xF8u) > 0xA0u) chunkAllTris = false;
                std::vector<uint16_t> remap(cnt);
                for (uint32_t v = 0; v < cnt; ++v) {
                    remap[v] = weld.Insert(tmpVtx.data() + static_cast<size_t>(v) * stride);
                }
                chunkIdx.reserve(chunkIdx.size() + nIdx);
                for (uint32_t k = 0; k < nIdx; ++k) {
                    chunkIdx.push_back(remap[tmpIdx[k]]);
                }
            }
        }
        pos += needBytes;
    }
    FlushChunk();
    if (!anyOptGain) pe.optChunks.clear();
    rowBounds.Finish();
    pe.maxMtxRow = maxRow;

    std::memcpy(g.arrays, savedArrays, sizeof savedArrays);
    return !pe.chunks.empty();
}

void TouchMobj(uint32_t h); // (vgx_fe_fast.inc)
int KeepMode();             // (vgx_fe_keep.inc)
void EnsureMobjTextures(MobjEntry& me, MobjCold& mc, MobjVariant& v, const MobjVariantCold& vc) {
    if (!v.texMaskReady) {
        const FsKey& fs = vc.fsKey;
        uint8_t mask = 0;
        for (int s = 0; s < fs.numStages; ++s) {
            if (fs.stage[s].texEnable) mask |= static_cast<uint8_t>(1u << (fs.stage[s].texMap & 7));
        }
        for (int i = 0; i < fs.numIndStages; ++i) {
            mask |= static_cast<uint8_t>(1u << (fs.ind[i].texMap & 7));
        }
        v.texMask = mask;
        v.ciMask = static_cast<uint8_t>(mask & me.texIsCiMask);
        v.texMaskReady = true;
    }
    if (!g_copyAddrs.empty() && me.copyAddrScanEpoch != g_newCopyAddrEpoch) {
        bool uses = false;
        for (int m = 0; m < 8 && !uses; ++m) {
            const uint32_t addr3 = mc.snap.texRegs[m][3];
            if (!addr3) continue;
            for (uint32_t ca : g_copyAddrs) {
                if (ca == addr3) { uses = true; break; }
            }
        }
        me.usesCopyTex = uses;
        me.copyAddrScanEpoch = g_newCopyAddrEpoch;
    }
    const uint8_t mask = v.texMask;
    const uint8_t ci = v.ciMask;
    const uint64_t frame = hsdn_bridge::CurrentFrame();
    const hsdn_tex::CacheGens cg = hsdn_tex::GetCacheGens();
    const bool haveGuest = HaveGuestRam();
    const bool fastCacheOk = me.texResolved && me.texMask == mask &&
                             (!me.usesCopyTex || me.copiesGen == g_copyEpoch || KeepMode() != 0) && // (GXV_FE_KEEP: which texture an address names changes only with
                                                                                                     // the set of copies or a copy's size, texCacheCopiesGen below; not with every copy)
                             me.texCacheEraseGen == cg.erase &&
                             me.texCacheCopiesGen == cg.copies &&
                             me.texPatchGen == cg.patch &&
                             !cg.verify;
    if (fastCacheOk && me.texFrame == frame && haveGuest) {
        const uint64_t ep = GuestWriteEpochFe();
        if (ep != ~0ull && ep == me.texWriteEpoch) {
            bool hdReady = false;
            if (mc.texHdWaitMask & mask) {
                for (uint8_t bits = static_cast<uint8_t>(mc.texHdWaitMask & mask); bits != 0; bits &= static_cast<uint8_t>(bits - 1u)) {
                    const int m = __builtin_ctz(bits);
                    if (hsdn_tex::EntryHdWaitReady(mc.texEntry[m], (mc.texHdMask & (1u << m)) != 0)) {
                        hdReady = true;
                        break;
                    }
                }
            }
            if (!hdReady) {
                if (!ci) return;
                if (!me.usesGlobalTlut || hsdn_bridge::TlutLoadGen() == me.tlutGen) {
                    if (mc.tlutCheckedEpoch == ep) return;
                    GuestFenceAfterEpoch();
                    bool tlutOk = true;
                    for (uint8_t bits = ci; bits != 0; bits &= static_cast<uint8_t>(bits - 1u)) {
                        const int m = __builtin_ctz(bits);
                        if (mc.snap.tlut65[m] != 0) {
                            if (!mc.tlutData[m]) { tlutOk = false; break; }
                            const uint64_t tg = GuestWriteGenerationFe(mc.tlutData[m], mc.tlutBytes[m]);
                            if (tg == ~0ull || tg != mc.tlutWriteGen[m]) { tlutOk = false; break; }
                        }
                    }
                    if (tlutOk) {
                        mc.tlutCheckedEpoch = ep;
                        return;
                    }
                }
            }
        }
    }

    uint8_t validMask = 0;
    if (fastCacheOk) {
        const uint64_t writeEpoch = haveGuest ? GuestWriteEpochFe() : ~0ull;
        const bool epochSame = (writeEpoch != ~0ull && me.texWriteEpoch == writeEpoch);
        const bool globalTlutOk = (!me.usesGlobalTlut || hsdn_bridge::TlutLoadGen() == me.tlutGen);
        const bool didFence = (!epochSame && haveGuest);
        if (didFence) GuestFenceAfterEpoch();
        bool allOk = true;
        for (uint8_t bits = mask; bits != 0; bits &= static_cast<uint8_t>(bits - 1u)) {
            const int m = __builtin_ctz(bits);
            if (mc.texEntry[m]) {
                if (me.texIsCiMask & (1u << m)) {
                    if (mc.snap.tlut65[m] == 0) {
                        if (!globalTlutOk) { allOk = false; continue; }
                    } else if (!epochSame || mc.tlutCheckedEpoch != writeEpoch) {
                        if (!mc.tlutData[m]) { allOk = false; continue; }
                        const uint64_t tGen = GuestWriteGenerationFe(mc.tlutData[m], mc.tlutBytes[m]);
                        if (tGen == ~0ull || tGen != mc.tlutWriteGen[m]) { allOk = false; continue; }
                    }
                }
                if (hsdn_tex::TouchEntryFenced(mc.texEntry[m], mc.texData[m], mc.texSize[m],
                                               (mc.texHdMask & (1u << m)) != 0, frame, writeEpoch, didFence)) {
                    validMask |= static_cast<uint8_t>(1u << m);
                    continue;
                }
            } else if (mc.texIsCopyMask & (1u << m)) {
                hsdn_tex::TouchCopyTexId(me.tex[m].texId, frame);
                validMask |= static_cast<uint8_t>(1u << m);
                continue;
            }
            allOk = false;
        }
        if (allOk) {
            me.texFrame = frame;
            me.texWriteEpoch = writeEpoch;
            mc.tlutCheckedEpoch = writeEpoch;
            return;
        }
    }

    TouchMobj(static_cast<uint32_t>(&me - g_mobjs.data())); // (a texture is looked up again: the draws kept with the old ones are void)
    bool sizeChanged = false;
    bool anyResolved = false;
    const bool maskChanged = (!me.texResolved || me.texMask != mask);
    if (maskChanged) {
        for (int m = 0; m < 8; ++m) {
            if (!(mask & (1u << m))) {
                me.tex[m] = TexBind{};
                mc.texW[m] = mc.texH[m] = 0;
                mc.texEntry[m] = nullptr;
                mc.texData[m] = nullptr;
                mc.texSize[m] = 0;
                mc.texHdMask &= static_cast<uint8_t>(~(1u << m));
                mc.texHdWaitMask &= static_cast<uint8_t>(~(1u << m));
                mc.texIsCopyMask &= static_cast<uint8_t>(~(1u << m));
                mc.tlutData[m] = nullptr;
                mc.tlutBytes[m] = 0;
                mc.tlutWriteGen[m] = ~0ull;
            }
        }
    }
    const uint64_t preResolveEpoch = haveGuest ? GuestWriteEpochFe() : ~0ull;
    if (haveGuest) GuestFenceAfterEpoch();
    for (uint8_t bits = mask; bits != 0; bits &= static_cast<uint8_t>(bits - 1u)) {
        const int m = __builtin_ctz(bits);
        if (!maskChanged && (validMask & (1u << m))) continue;
        mc.texEntry[m] = nullptr;
        mc.texData[m] = nullptr;
        mc.texSize[m] = 0;
        mc.texHdMask &= static_cast<uint8_t>(~(1u << m));
        mc.texHdWaitMask &= static_cast<uint8_t>(~(1u << m));
        mc.texIsCopyMask &= static_cast<uint8_t>(~(1u << m));
        mc.tlutData[m] = nullptr;
        mc.tlutBytes[m] = 0;
        mc.tlutWriteGen[m] = ~0ull;

        const uint16_t prevW = mc.texW[m], prevH = mc.texH[m];
        bool isHd = false, isCopy = false;
        const void* tlutData = nullptr;
        uint32_t tlutBytes = 0;
        hsdn_tex::ResolveSavedTexture(mc.snap.texRegs[m], (me.texIsCiMask & (1u << m)) != 0,
                                      mc.snap.tlut64[m], mc.snap.tlut65[m],
                                      me.tex[m], mc.texW[m], mc.texH[m],
                                      mc.texEntry[m], mc.texData[m], mc.texSize[m],
                                      isHd, isCopy, tlutData, tlutBytes);
        if (isHd) mc.texHdMask |= static_cast<uint8_t>(1u << m);
        if (hsdn_tex::EntryHasHdWait(mc.texEntry[m])) mc.texHdWaitMask |= static_cast<uint8_t>(1u << m);
        if (isCopy) mc.texIsCopyMask |= static_cast<uint8_t>(1u << m);
        if (tlutData && tlutBytes > 0) {
            mc.tlutData[m] = tlutData;
            mc.tlutBytes[m] = tlutBytes;
            mc.tlutWriteGen[m] = haveGuest ? GuestWriteGenerationFe(tlutData, tlutBytes) : ~0ull;
        }
        anyResolved = true;
        if (mc.texW[m] != prevW || mc.texH[m] != prevH) sizeChanged = true;
    }
    bool usesGlobal = false;
    for (uint8_t bits = ci; bits != 0; bits &= static_cast<uint8_t>(bits - 1u)) {
        const int m = __builtin_ctz(bits);
        if (mc.snap.tlut65[m] == 0) { usesGlobal = true; break; }
    }
    me.usesGlobalTlut = usesGlobal;
    if (sizeChanged) {
        bool anyInd = false;
        for (MobjVariant& mv : me.variants) {
            if (mv.fsHasInd) {
                mv.tevFrame = 0;
                mv.tevSlotValid = false;
                mv.indSizeDirty = true;
                anyInd = true;
            }
        }
        if (anyInd) me.tevDirty = true;
    }
    if ((anyResolved || maskChanged) && LodSamplerMode() != 0) {
        hsdn_bridge::FillLodSamplerFromSnapshot(mc.snap, vc.fsKey, me.tex);
    }
    const hsdn_tex::CacheGens cgAfter = hsdn_tex::GetCacheGens();
    me.texResolved = true;
    me.texMask = mask;
    me.ciMask = ci;
    me.texFrame = frame;
    me.texWriteEpoch = preResolveEpoch;
    mc.tlutCheckedEpoch = preResolveEpoch;
    me.copiesGen = g_copyEpoch;
    me.texCacheEraseGen = cgAfter.erase;
    me.texCacheCopiesGen = cgAfter.copies;
    me.texPatchGen = cgAfter.patch;
    me.tlutGen = usesGlobal ? hsdn_bridge::TlutLoadGen() : 0u;
}

#include "vgx_fe_keep.inc"
// The signature of the first n lights of the moment (one per count and light generation).
uint64_t LightSig(uint32_t n) {
    if (n == 0) return 0x9E3779B97F4A7C15ull;
    if (n <= 8u && g_lightSigCache[n].gen == g.lightGen) return g_lightSigCache[n].sig;
    const uint64_t sig = hsdn_bridge::LiveLightSigN(n);
    if (n <= 8u) {
        g_lightSigCache[n].gen = g.lightGen;
        g_lightSigCache[n].sig = sig;
    }
    return sig;
}
#include "vgx_fe_fast.inc"

inline void RefreshTexmDynPlan(MobjEntry& me, const hsdn_bridge::MobjSnapshot& snap) {
    bool any = false;
    for (int i = 0; i < 8; ++i) {
        me.texmDynCode[i] = 0;
        if (i < snap.numTexGens) {
            const uint8_t ti = snap.tgTi[i];
            if (ti < 30u && (ti % 3u) == 0 && (ti / 3u) < HSDN_MAX_PAL_MTX) {
                me.texmDynCode[i] = static_cast<uint8_t>(1u + (ti / 3u));
                any = true;
            } else if (ti >= 30u && ti < 60u && ((ti - 30u) % 3u) == 0 && ((ti - 30u) / 3u) < HSDN_MAX_PAL_MTX) {
                me.texmDynCode[i] = static_cast<uint8_t>(11u + ((ti - 30u) / 3u));
                any = true;
            }
        }
    }
    me.texmHasDyn = any;
}

inline void PopulateVariantHotMeta(MobjVariant& v, const MobjVariantCold& vc) {
    v.fsHasFog = (vc.fsKey.fog != 0);
    v.fsHasInd = (vc.fsKey.numIndStages > 0);
    v.fsIndPre = vc.fsKey.indPre();
    uint32_t lightVecs = 0;
    v.lightMeta = hsdn_bridge::LiveLightMeta(vc.vsKey, lightVecs);
    v.lightHasVecs = (lightVecs > 0);
    bool needPal = (vc.vsKey.perVtxPos != 0);
    for (int i = 0; i < vc.vsKey.numTexGens; ++i) needPal |= (vc.vsKey.tg[i].perVtxMtx != 0);
    v.needMv = (vc.vsKey.perVtxPos == 0);
    v.needPal = needPal;
    if (needPal) {
        uint32_t pr = 64, nr = 32;
        hsdn_bridge::PalDimsOf(vc.vsKey, pr, nr);
        v.palPosRows = static_cast<uint8_t>(pr);
        v.palNrmRows = static_cast<uint8_t>(nr);
    } else {
        v.palPosRows = 0;
        v.palNrmRows = 0;
    }
}

inline void RefreshIndTexSizeIfDirty(const MobjCold& mc, MobjVariant& v, MobjVariantCold& vc) {
    if (!(v.fsHasInd && v.indSizeDirty)) return;
    if (v.fsIndPre) {
        uint16_t fsId2 = 0, vsId2 = 0;
        FsKey fs2{}; VsKey vs2{}; RenderState rs2{};
        float texm2[192]; uint32_t tmLen2 = 0;
        hsdn_bridge::ResolveFromSnapshotTexSize(mc.snap, v.vcdMtxMask, v.palCls, v.fogBits,
                                                mc.texW, mc.texH,
                                                fsId2, vsId2, fs2, vs2, rs2, vc.tevBlock, texm2, tmLen2);
    } else {
        for (int m = 0; m < 8; ++m) {
            vc.tevBlock[TEV_TEXSIZE + m * 2]     = mc.texW[m] ? static_cast<float>(mc.texW[m]) : 1.0f;
            vc.tevBlock[TEV_TEXSIZE + m * 2 + 1] = mc.texH[m] ? static_cast<float>(mc.texH[m]) : 1.0f;
        }
    }
    v.indSizeDirty = false;
}

uint32_t GetOrResolveVariant(MobjEntry& me, MobjCold& mc, uint16_t vcdMtxMask, uint8_t palCls, uint16_t fogBits) {
    const uint16_t liveTrim = VsTrimTracked()
        ? static_cast<uint16_t>((static_cast<uint16_t>(g.ltCos1) << 8) | g.ltDist1)
        : 0u;
    if (me.lastVarIdx < me.variants.size()) {
        const MobjVariant& v = me.variants[me.lastVarIdx];
        if (v.vcdMtxMask == vcdMtxMask && v.palCls == palCls && v.fogBits == fogBits && v.ltTrim == liveTrim) {
            return me.lastVarIdx;
        }
    }
    for (size_t i = 0; i < me.variants.size(); ++i) {
        const MobjVariant& v = me.variants[i];
        if (v.vcdMtxMask == vcdMtxMask && v.palCls == palCls && v.fogBits == fogBits && v.ltTrim == liveTrim) {
            me.lastVarIdx = static_cast<uint16_t>(i);
            return static_cast<uint32_t>(i);
        }
    }
    const uint32_t varIdx = static_cast<uint32_t>(me.variants.size());
    me.lastVarIdx = static_cast<uint16_t>(varIdx);
    me.variants.emplace_back();
    mc.variantsCold.emplace_back();
    MobjVariant& v = me.variants.back();
    MobjVariantCold& vc = mc.variantsCold.back();
    v.vcdMtxMask = vcdMtxMask;
    v.palCls = palCls;
    v.fogBits = fogBits;
    v.ltTrim = liveTrim;
    v.persistTevId = AllocPersistTevId();
    hsdn_bridge::ResolveFromSnapshot(mc.snap, vcdMtxMask, palCls, fogBits,
                                     v.fsId, v.vsId, vc.fsKey, vc.vsKey,
                                     v.baseRs, vc.tevBlock, vc.texmBlock, v.texmLen);
    v.tevLen = static_cast<uint32_t>(FsTevCount(vc.fsKey)) * 4u;
    if (v.texmLen > 0) v.persistTexmId = AllocPersistTexmId();
    PopulateVariantHotMeta(v, vc);
    EnsureMobjTextures(me, mc, v, vc);
    if (v.fsHasInd) {
        v.indSizeDirty = true;
        RefreshIndTexSizeIfDirty(mc, v, vc);
    }
    return varIdx;
}

void HandleBufUpload(const uint8_t* pktBytes) {
    const auto* pkt = reinterpret_cast<const HsdNativeBufUploadPkt*>(pktBytes);
    const auto* attrs = reinterpret_cast<const HsdNativeAttrDesc*>(pkt + 1);
    const uint32_t h = pkt->buf_handle;
    if (h == 0) return;
    OrderLatch();
    if (h >= g_pobjs.size()) g_pobjs.resize(h + 1);
    PobjEntry& pe = g_pobjs[h];
    if (pe.valid && pe.vgxBufId) {
        hsdn_bridge::EmitStaticBufFree(pe.vgxBufId);
        FreeHsdnBufId(pe.vgxBufId);
    }
    pe = PobjEntry{};
    TouchPobj(h, false);
    const uint32_t newBufId = AllocHsdnBufId();

    NoInitBytes vtx;
    std::vector<uint16_t> idx;
    if (!DecodePobjGeometry(pkt, attrs, vtx, idx, pe)) {
        pe.valid = false;
        FreeHsdnBufId(newBufId);
        return;
    }
    pe.vgxBufId = newBufId;
    pe.valid = true;
    TouchPobj(h, true);
    hsdn_bridge::EmitStaticBufUpload(pe.vgxBufId, std::move(vtx), std::move(idx));
}

void HandleBufFree(const uint8_t* pktBytes) {
    const auto* pkt = reinterpret_cast<const HsdNativeBufFreePkt*>(pktBytes);
    if (PobjEntry* pe = GetPobj(pkt->buf_handle)) {
        if (pe->vgxBufId) {
            hsdn_bridge::EmitStaticBufFree(pe->vgxBufId);
            FreeHsdnBufId(pe->vgxBufId);
        }
        *pe = PobjEntry{};
        TouchPobj(pkt->buf_handle, false);
    }
}

void SyncMobjHotSummary(uint32_t h, MobjEntry& me, const hsdn_bridge::MobjSnapshot& snap) {
    std::memcpy(me.xfChan, &snap.xfReg[0x0A], 4u * sizeof(uint32_t));
    if (h >= g_mobjHot.size()) g_mobjHot.resize(h + 1u);
    g_mobjHot[h].gen = NewHotGen();
    std::memcpy(g_mobjHot[h].chan, me.xfChan, sizeof me.xfChan);
    me.numTexGens = snap.numTexGens;
    uint8_t ciBits = 0;
    for (int m = 0; m < 8; ++m) {
        if (snap.texIsCi[m]) ciBits |= static_cast<uint8_t>(1u << m);
    }
    me.texIsCiMask = ciBits;
}

void HandleMobjReg(const uint8_t* pktBytes) {
    const auto* pkt = reinterpret_cast<const HsdNativeMobjRegPkt*>(pktBytes);
    const uint32_t h = pkt->mobj_handle;
    if (h == 0) return;
    OrderLatch();
    if (h >= g_mobjs.size()) {
        g_mobjs.resize(h + 1);
        g_mobjCold.resize(h + 1);
    }
    MobjEntry& me = g_mobjs[h];
    MobjCold& mc = g_mobjCold[h];
    const bool wasValid = me.valid;
    ReleaseMobjPersistSlots(me);
    me = MobjEntry{};
    mc = MobjCold{};
    if (h < g_mobjHot.size()) g_mobjHot[h] = MobjHot{};

    const uint8_t* p = reinterpret_cast<const uint8_t*>(pkt + 1);
    const uint32_t metaBytes = (static_cast<uint32_t>(pkt->n_tobj) * 2u + 3u) & ~3u;
    const uint8_t* scratch = p + metaBytes;
    if (!hsdn_bridge::CaptureMobjSnapshot(scratch, pkt->scratch_bytes, mc.snap)) {
        me.valid = false;
        if (wasValid && g_liveMobjCount > 0 && --g_liveMobjCount == 0) ResetAllPersistPools();
        return;
    }
    SyncMobjHotSummary(h, me, mc.snap);
    RefreshTexmDynPlan(me, mc.snap);
    me.valid = true;
    if (!wasValid) ++g_liveMobjCount;
}

void SceneReset() {
    for (PobjEntry& pe : g_pobjs) {
        if (pe.valid && pe.vgxBufId) {
            hsdn_bridge::EmitStaticBufFree(pe.vgxBufId);
            FreeHsdnBufId(pe.vgxBufId);
        }
    }
    std::vector<PobjEntry>().swap(g_pobjs);
    for (MobjEntry& me : g_mobjs) {
        if (me.valid) {
            ReleaseMobjPersistSlots(me);
        }
    }
    std::vector<MobjEntry>().swap(g_mobjs);
    std::vector<MobjCold>().swap(g_mobjCold);
    OrderReset();
    g_liveMobjCount = 0;
    ResetAllPersistPools();
    g_copyAddrs.clear();
    ++g_copyEpoch;
    ++g_newCopyAddrEpoch;
    g_keep.Drop(); // (no material holds a number any more)
    g_mobjHot.clear();
    g_pobjGen.clear();
    FastForget();
    g_projFrame = 0;
    g_projGen = 0;
    g_projOff = kNoBlock;
    g_vpScFrame = 0;
    g_vpScGen = 0;
    g_lastTevEpoch = 0;
    g_lastTevLen = 0;
    g_lastTevOff = kNoBlock;
    for (EpochTevCacheEntry& t : g_epochTevCache) t.epoch = 0;
    g_localMtxEpoch = 0;
    g_localMtxState.Reset();
    g_lastLightEpoch = 0;
    g_lastLightGen = 0;
    g_lastLightOff = kNoBlock;
    for (EpochLightCacheEntry& e : g_epochLightCache) e = EpochLightCacheEntry{};
    for (LightSigCacheEntry& s : g_lightSigCache) s = LightSigCacheEntry{};
}

void HandleMobjFree(const uint8_t* pktBytes) {
    const auto* pkt = reinterpret_cast<const HsdNativeMobjFreePkt*>(pktBytes);
    const uint32_t h = pkt->mobj_handle;
    if (h == 0 && (pkt->hdr.flags & 1u)) {
        SceneReset();
        return;
    }
    if (MobjEntry* me = GetMobj(h)) {
        ReleaseMobjPersistSlots(*me);
        *me = MobjEntry{};
        g_mobjCold[h] = MobjCold{};
        if (h < g_mobjHot.size()) g_mobjHot[h] = MobjHot{};
        if (g_liveMobjCount > 0 && --g_liveMobjCount == 0) ResetAllPersistPools();
    }
}

void HandleMobjPatch(const uint8_t* pktBytes) {
    const auto* pkt = reinterpret_cast<const HsdNativeMobjPatchPkt*>(pktBytes);
    const uint32_t h = pkt->mobj_handle;
    MobjEntry* me = GetMobj(h);
    if (!me) return;
    MobjCold& mc = g_mobjCold[h];
    const uint8_t flags = pkt->hdr.flags;
    // (GXV_FE_FAST: the colours are in no kept record (MobjHot::chan); values of the two blocks move their number, not the record)
    if (flags & (HSDN_PATCH_PE_MISC | HSDN_PATCH_TEXMTX)) TouchBlocks(h);
    if (flags & HSDN_PATCH_MAT_COL) {
        mc.snap.xfReg[0x0C] = pkt->mat_rgba;
        me->xfChan[2] = g_mobjHot[h].chan[2] = pkt->mat_rgba;
        me->lightDirty = true;
        for (MobjVariant& v : me->variants) v.lightFrame = 0;
    }
    if (flags & HSDN_PATCH_AMB_COL) {
        mc.snap.xfReg[0x0A] = pkt->amb_rgba;
        me->xfChan[0] = g_mobjHot[h].chan[0] = pkt->amb_rgba;
        me->lightDirty = true;
        for (MobjVariant& v : me->variants) v.lightFrame = 0;
    }
    if (flags & HSDN_PATCH_PE_MISC) {
        const uint32_t prevAc = mc.snap.bp[0xF3];
        const uint32_t c0 = (prevAc >> 16) & 7u;
        const uint32_t c1 = (prevAc >> 19) & 7u;
        const uint32_t op = (prevAc >> 22) & 3u;
        const bool wasAtAlways = AlphaTestAlwaysPasses(
            c0, static_cast<int>(prevAc & 0xFFu), op, c1, static_cast<int>((prevAc >> 8) & 0xFFu));
        const bool nowAtAlways = AlphaTestAlwaysPasses(
            c0, static_cast<int>(pkt->ref0), op, c1, static_cast<int>(pkt->ref1));
        const uint32_t prevDst = mc.snap.bp[0x42];
        const bool wasDstZero = (prevDst & 0xFFu) == 0;
        const bool nowDstZero = pkt->dst_alpha == 0;
        mc.snap.bp[0xF3] = (prevAc & ~0xFFFFu) |
                           static_cast<uint32_t>(pkt->ref0) |
                           (static_cast<uint32_t>(pkt->ref1) << 8);
        mc.snap.bp[0x42] = (prevDst & ~0xFFu) | static_cast<uint32_t>(pkt->dst_alpha);
        if (wasDstZero != nowDstZero || wasAtAlways != nowAtAlways) {
            TouchMobj(h);
            if (mc.fold) mc.fold->planned = false;
            ReleaseMobjPersistSlots(*me);
            me->variants.clear();
            mc.variantsCold.clear();
            me->lastVarIdx = 0;
        } else {
            for (size_t i = 0; i < me->variants.size(); ++i) {
                MobjVariant& v = me->variants[i];
                MobjVariantCold& vc = mc.variantsCold[i];
                vc.tevBlock[TEV_MISC + 0] = static_cast<float>(pkt->ref0);
                vc.tevBlock[TEV_MISC + 1] = static_cast<float>(pkt->ref1);
                vc.tevBlock[TEV_MISC + 2] = static_cast<float>(pkt->dst_alpha) / 255.0f;
                hsdn_bridge::PatchAtFastTev(vc.fsKey, vc.tevBlock);
                v.tevFrame = 0;
                v.tevSlotValid = false;
            }
        }
        me->tevDirty = true;
    }
    if ((flags & HSDN_PATCH_TEXMTX) && pkt->n_texmtx > 0) {
        const auto* tm = reinterpret_cast<const HsdNativeMobjPatchTexMtx*>(pkt + 1);
        for (uint32_t i = 0; i < pkt->n_texmtx; ++i) {
            if (tm[i].is_post) {
                const uint32_t row = (tm[i].mtx_id >= 64u) ? (tm[i].mtx_id - 64u) : 0u;
                for (int r = 0; r < 3 && row + r < 64u; ++r) {
                    std::memcpy(mc.snap.xfPost[row + r], &tm[i].mtx[r * 4], 16);
                }
            } else {
                const uint32_t row = tm[i].mtx_id;
                for (int r = 0; r < 3 && row + r < 64u; ++r) {
                    std::memcpy(mc.snap.xfPos[row + r], &tm[i].mtx[r * 4], 16);
                }
            }
        }
        for (size_t i = 0; i < me->variants.size(); ++i) {
            MobjVariant& v = me->variants[i];
            MobjVariantCold& vc = mc.variantsCold[i];
            if (v.texmLen > 0) {
                for (int j = 0; j < mc.snap.numTexGens && j < 8; ++j) {
                    const uint32_t ti = mc.snap.tgTi[j];
                    const uint32_t po = mc.snap.tgPo[j];
                    for (int r = 0; r < 3; ++r) {
                        std::memcpy(&vc.texmBlock[j * 12 + r * 4], mc.snap.xfPos[ti + r < 64 ? ti + r : 63], 16);
                        if (v.texmLen > 96u) {
                            std::memcpy(&vc.texmBlock[96 + j * 12 + r * 4], mc.snap.xfPost[po + r < 64 ? po + r : 63], 16);
                        }
                    }
                }
                v.texmFrame = 0;
                v.texmSlotValid = false;
            }
        }
        me->texmDirty = true;
    }
}

void HandleMobjPatchScratch(const uint8_t* pktBytes) {
    const auto* pkt = reinterpret_cast<const HsdNativeMobjPatchScratchPkt*>(pktBytes);
    const uint32_t h = pkt->mobj_handle;
    MobjEntry* me = GetMobj(h);
    if (!me) return;
    MobjCold& mc = g_mobjCold[h];
    const uint8_t* scratch = reinterpret_cast<const uint8_t*>(pkt + 1);
    uint32_t flags = 0;
    if (!hsdn_bridge::PatchMobjSnapshotFromScratch(scratch, pkt->scratch_bytes, mc.snap, flags)) {
        return;
    }
    if (mc.fold) mc.fold->planned = false; // (GXV_FOGCUT=3: the material's key may be another one now)
    SyncMobjHotSummary(h, *me, mc.snap);
    RefreshTexmDynPlan(*me, mc.snap);
    const bool oorChanged = (flags & hsdn_bridge::kPatchOorChanged) != 0;
    const bool texChanged = (flags & hsdn_bridge::kPatchTexChanged) != 0;
    const bool fullChanged = (flags & hsdn_bridge::kPatchFullChanged) != 0;
    const bool tevColChanged = (flags & hsdn_bridge::kPatchTevColChanged) != 0;
    const bool lightChanged = (flags & hsdn_bridge::kPatchLightChanged) != 0;
    if (oorChanged) {
        ReleaseMobjPersistSlots(*me);
        me->variants.clear();
        mc.variantsCold.clear();
        me->lastVarIdx = 0;
    } else if (!texChanged && !fullChanged) {
        for (size_t i = 0; i < me->variants.size(); ++i) {
            MobjVariant& v = me->variants[i];
            MobjVariantCold& vc = mc.variantsCold[i];
            if (tevColChanged) {
                hsdn_bridge::RebuildTevColorsFromSnapshot(mc.snap, vc.fsKey, vc.tevBlock);
                v.tevFrame = 0;
                v.fogGen = 0;
                v.tevSlotValid = false;
            }
            if (lightChanged) {
                v.lightFrame = 0;
            }
        }
    } else {
        for (size_t i = 0; i < me->variants.size(); ++i) {
            MobjVariant& v = me->variants[i];
            MobjVariantCold& vc = mc.variantsCold[i];
            uint16_t dummyW[8] = {1, 1, 1, 1, 1, 1, 1, 1};
            uint16_t dummyH[8] = {1, 1, 1, 1, 1, 1, 1, 1};
            if (me->texResolved) {
                for (int m = 0; m < 8; ++m) {
                    if (mc.texW[m]) dummyW[m] = mc.texW[m];
                    if (mc.texH[m]) dummyH[m] = mc.texH[m];
                }
            }
            uint16_t fsId = 0, vsId = 0;
            FsKey fs{}; VsKey vs{}; RenderState rs{};
            float tev[128], texm[192]; uint32_t tmLen = 0;
            hsdn_bridge::ResolveFromSnapshotTexSize(mc.snap, v.vcdMtxMask, v.palCls, v.fogBits,
                                                    dummyW, dummyH,
                                                    fsId, vsId, fs, vs, rs, tev, texm, tmLen);
            std::memcpy(vc.tevBlock, tev, sizeof vc.tevBlock);
            std::memcpy(vc.texmBlock, texm, sizeof vc.texmBlock);
            v.texmLen = tmLen;
            if (v.texmLen > 0 && v.persistTexmId == kNoBlock) {
                v.persistTexmId = AllocPersistTexmId();
            }
            v.baseRs = rs;
            v.fsId = fsId;
            v.vsId = vsId;
            vc.fsKey = fs;
            vc.vsKey = vs;
            v.tevLen = static_cast<uint32_t>(FsTevCount(vc.fsKey)) * 4u;
            PopulateVariantHotMeta(v, vc);
            v.resolvedFs[0] = v.resolvedFs[1] = v.resolvedFs[2] = v.resolvedFs[3] = 0xFFFFu;
            v.texMaskReady = false;
            v.tevFrame = 0;
            v.fogGen = 0;
            v.tevSlotValid = false;
            v.texmFrame = 0;
            v.texmSlotValid = false;
            v.lightFrame = 0;
            v.lightGen = 0;
            v.notedCullMask[0] = v.notedCullMask[1] = v.notedCullMask[2] = v.notedCullMask[3] = 0;
            v.notedLayoutMask = 0;
            v.indSizeDirty = false;
        }
    }
    if (texChanged) {
        me->texResolved = false;
        me->texWriteEpoch = ~0ull;
        mc.tlutCheckedEpoch = ~0ull;
        me->copyAddrScanEpoch = 0;
    }
    if (oorChanged || fullChanged || texChanged || tevColChanged) me->tevDirty = true;
    if (oorChanged || fullChanged || texChanged || lightChanged) me->lightDirty = true;
}

void HandleMobjPatchTev(const uint8_t* pktBytes) {
    const auto* pkt = reinterpret_cast<const HsdNativeMobjPatchTevPkt*>(pktBytes);
    const uint32_t h = pkt->mobj_handle;
    MobjEntry* me = GetMobj(h);
    if (!me) return;
    MobjCold& mc = g_mobjCold[h];
    bool anyChanged = false;
    uint8_t mask = pkt->reg_mask & 0x7Fu;
    while (mask) {
        const int slot = __builtin_ctz(mask);
        mask &= static_cast<uint8_t>(mask - 1u);
        const uint32_t c = pkt->rgba[slot];
        const int r = static_cast<int>((c >> 24) & 0xFFu);
        const int g = static_cast<int>((c >> 16) & 0xFFu);
        const int b = static_cast<int>((c >> 8) & 0xFFu);
        const int a = static_cast<int>(c & 0xFFu);
        if (slot < 4) {
            int* d = mc.snap.tevKonst[slot];
            if (d[0] != r || d[1] != g || d[2] != b || d[3] != a) {
                d[0] = r;
                d[1] = g;
                d[2] = b;
                d[3] = a;
                anyChanged = true;
            }
            const int bpBase = 0xE0 + slot * 2;
            mc.snap.bp[bpBase + 0] = 0x800000u | (static_cast<uint32_t>(a) << 12) | static_cast<uint32_t>(r);
            mc.snap.bp[bpBase + 1] = 0x800000u | (static_cast<uint32_t>(g) << 12) | static_cast<uint32_t>(b);
        } else {
            const int regIdx = slot - 3;
            int* d = mc.snap.tevReg[regIdx];
            if (d[0] != r || d[1] != g || d[2] != b || d[3] != a) {
                d[0] = r;
                d[1] = g;
                d[2] = b;
                d[3] = a;
                anyChanged = true;
            }
            const int bpBase = 0xE0 + regIdx * 2;
            mc.snap.bp[bpBase + 0] = (static_cast<uint32_t>(a) << 12) | static_cast<uint32_t>(r);
            mc.snap.bp[bpBase + 1] = (static_cast<uint32_t>(g) << 12) | static_cast<uint32_t>(b);
        }
    }
    if (!anyChanged) return;
    TouchBlocks(h);
    if (mc.snap.tevOor) {
        uint8_t newOor = 0;
        for (int i = 0; i < 4; ++i) {
            for (int c = 0; c < 4; ++c) {
                if (static_cast<unsigned>(mc.snap.tevReg[i][c]) > 255u) newOor = 1;
            }
        }
        if (newOor != mc.snap.tevOor) {
            TouchMobj(h);
            mc.snap.tevOor = newOor;
            if (mc.fold) mc.fold->planned = false;
            ReleaseMobjPersistSlots(*me);
            me->variants.clear();
            mc.variantsCold.clear();
            me->lastVarIdx = 0;
            me->tevDirty = true;
            return;
        }
    }
    for (size_t i = 0; i < me->variants.size(); ++i) {
        MobjVariant& v = me->variants[i];
        MobjVariantCold& vc = mc.variantsCold[i];
        hsdn_bridge::RebuildTevColorsFromSnapshot(mc.snap, vc.fsKey, vc.tevBlock);
        v.tevFrame = 0;
        v.fogGen = 0;
        v.tevSlotValid = false;
    }
    me->tevDirty = true;
}

// GXV_FOGCUT=3: the folded form of this draw (0: it keeps its own shader): the value GetOrResolveVariant takes in place of the fog bits, and the draw's u_tev rows.
// unseen: the alpha is 0 whatever the texture and the vertex colours are (tevfold::AlphaZero).
// line: with tevfold::kVsLine, the factor's line for u_mv[3].
uint16_t FoldDraw(MobjCold& mc, const PobjEntry& pe, const HsdNativeDrawPobjPkt* pkt, uint8_t rawFog, float* tb, uint32_t& words, bool& unseen, float line[2]) {
    if (!mc.fold) mc.fold = std::make_unique<FoldState>();
    FoldState& fs = *mc.fold;
    if (!fs.planned) {
        FsKey base;
        fs.plainTexGens = hsdn_bridge::FoldBaseKey(mc.snap, base);
        tevfold::Analyse(base, fs.plan);
        fs.numTexGens = base.numTexGens;
        fs.planned = true;
        fs.evaluated = false;
    }
#if PORT_RUNTIME_DIAGNOSTICS
    // GXV_FOLD_CENSUS=<picture> (diagnostic, default none): one line for each object draw of that picture
    static const long census = EnvInt("GXV_FOLD_CENSUS", -1);
    const bool say = census >= 0 && hsdn_bridge::CurrentFrame() == static_cast<uint64_t>(census) && port_log_summary;
    static unsigned sayN = 0;
    if (__builtin_expect(say, 0) && !fs.plan.ok) port_log_summary("fold-census: draw %u kept: %s (fog %u)", sayN++, fs.plan.why, (rawFog >> 1) & 7u);
#endif
    if (!fs.plan.ok) return 0;
    static_assert(sizeof mc.snap.tevReg + sizeof mc.snap.tevKonst == sizeof fs.regs);
    if (!fs.evaluated || std::memcmp(fs.regs, mc.snap.tevReg, sizeof mc.snap.tevReg) != 0 ||
        std::memcmp(fs.regs + 16, mc.snap.tevKonst, sizeof mc.snap.tevKonst) != 0) {
        std::memcpy(fs.regs, mc.snap.tevReg, sizeof mc.snap.tevReg);
        std::memcpy(fs.regs + 16, mc.snap.tevKonst, sizeof mc.snap.tevKonst);
        float r[4][4], k[4][4];
        for (int i = 0; i < 4; ++i)
            for (int c = 0; c < 4; ++c) { // (the values BuildTevC gives the shader)
                r[i][c] = static_cast<float>(mc.snap.tevReg[i][c]) / 255.0f;
                k[i][c] = static_cast<float>(mc.snap.tevKonst[i][c] & 0xFF) / 255.0f;
            }
        tevfold::Evaluate(fs.plan, r, k, fs.coef);
        fs.evaluated = true;
    }
    menu60::FogPlan fp;
    float fogCol[3] = {0.0f, 0.0f, 0.0f}, zr[2] = {0.0f, 0.0f};
    hsdn_bridge::FoldFog(pkt->mtx_mode != HSDN_MTX_FROM_G ? reinterpret_cast<const float*>(pkt + 1) : nullptr,
                         pkt->mtx_mode == HSDN_MTX_RIGID ? 1u : std::min<uint32_t>(pkt->pal_count, HSDN_MAX_PAL_MTX),
                         pkt->mtx_mode == HSDN_MTX_RIGID || (pe.rowBoxes.size() == 2u && (pe.vcdMtxMask & 1u) == 0),
                         pe.rowBoxes.data(), static_cast<uint32_t>(pe.rowBoxes.size()), fp, fogCol, zr);
#if PORT_RUNTIME_DIAGNOSTICS
    if (__builtin_expect(say, 0)) {
        const tevfold::Coef& c = fs.coef;
        const uint32_t* x = mc.snap.xfReg;
        port_log_summary("fold-census: draw %u shape %x eval %d sat %d fog %u kind %d f %.4f..%.4f line %.5g %.5g clamp %d%d z %.2f..%.2f | 1 %.3f %.3f %.3f %.4g | T %.3f %.3f %.3f %.4g | V %.3f %.3f %.3f %.4g | "
                         "TV %.3f %.3f %.3f %.4g | S %.3f %.3f %.3f | chan %08x %08x %08x %08x mat %08x %08x amb %08x %08x | texfmt %u mtx %u boxes %u pe41 %06x",
                         sayN++, fs.plan.shape, c.ok, c.sat, (rawFog >> 1) & 7u, fp.kind, fp.f0, fp.f1, fp.line[0], fp.line[1], fp.lo, fp.hi, zr[0], zr[1],
                         c.c[0][0], c.c[0][1], c.c[0][2], c.c[0][3], c.c[1][0], c.c[1][1], c.c[1][2], c.c[1][3], c.c[2][0], c.c[2][1], c.c[2][2], c.c[2][3],
                         c.c[3][0], c.c[3][1], c.c[3][2], c.c[3][3], c.c[4][0], c.c[4][1], c.c[4][2], x[0x0E], x[0x0F], x[0x10], x[0x11], x[0x0C], x[0x0D], x[0x0A], x[0x0B],
                         (mc.snap.texRegs[0][2] >> 20) & 15u, pkt->mtx_mode, static_cast<unsigned>(pe.rowBoxes.size()), mc.snap.bp[0x41]);
    }
#endif
    if (!fs.coef.ok || fp.kind == menu60::FogPlan::kPixel) return 0;
    uint16_t code = fs.plan.shape;
    if (fs.coef.sat) code |= tevfold::kSat;
    if (fp.kind == menu60::FogPlan::kLinear) {
        if (fs.numTexGens > 7) return 0; // (the factor's clip w travels in TEXCOORD7)
        code |= tevfold::kFogLin;
        if (fp.lo) code |= tevfold::kFogLo;
        if (fp.hi) code |= tevfold::kFogHi;
        if (!(code & tevfold::kV0) && fs.plainTexGens && VsLtRegsMode() != 0 && pkt->mtx_mode == HSDN_MTX_RIGID && !(pe.vcdMtxMask & 1u) &&
            !(pkt->hdr.flags & HSDN_DRAW_FLAG_HAS_NRM_TEX)) {
            code |= tevfold::kVsLine;
            line[0] = fp.line[0];
            line[1] = fp.line[1];
        }
    }
    tevfold::Block(code, fs.coef, fp.f, fogCol, fp.line, tb);
    words = static_cast<uint32_t>(tevfold::RowsOf(code).n) * 4u;
    unseen = tevfold::AlphaZero(fs.coef);
    return static_cast<uint16_t>(tevfold::kOn | code);
}

void HandleDrawPobj(const uint8_t* pktBytes) {
    const auto* pkt = reinterpret_cast<const HsdNativeDrawPobjPkt*>(pktBytes);
    const uint32_t mh = pkt->mobj_handle;
    const uint64_t frame = hsdn_bridge::CurrentFrame();
    // (GXV_FE_FAST leaves a folded menu picture alone: whether and how a layer folds, its rows, its line and whether it can be seen at all are worked out for each
    // draw from its matrices and the colours of the moment, and most of them move every picture. The next other picture finds its records as they were.)
    const bool foldFrame = hsdn_bridge::FoldFrame();
    const int fast = foldFrame ? 0 : FastMode(frame);
    uint32_t fastWord = 0, fastAt = 0, fastUb[UB_COUNT];
    bool fastSame = false; // (GXV_FE_FAST=2: the kept record is to be compared with the ordinary one)
    if (fast) {
        ++g_fastStats.draws;
        fastWord = PktWord(pkt);
        fastAt = FastIndex(pkt, fastWord);
        if (fastAt) {
            workload::FeScope part(workload::FeHsdnState);
            FastTook(fastAt);
            if (g_fastPf) FastAhead(fastAt);
            const FastResult got = FastDraw(pkt, fastAt, frame, hsdn_bridge::UniEpoch(), fastUb);
            if (got == kUnseen) return; // (GXV_NATIVECULL)
            if (got == kDraw) {
                ++g_fastStats.kept;
                if (__builtin_expect(fast != 2, 1)) {
                    part.Move(workload::FeHsdnEmit);
                    if (__builtin_expect(hsdn_bridge::HudRectWanted(), 0)) FastHudRect(pkt, g_fast[fastAt]);
                    hsdn_bridge::EmitFastDraw(g_fast[fastAt], g_liveVpSc, fastUb);
                    return;
                }
                fastSame = true;
            }
        }
    }
    MobjEntry* me = GetMobj(mh);
    PobjEntry* pe = GetPobj(pkt->buf_handle);
    if (!me || !pe) return;
    MobjCold& mc = g_mobjCold[mh];
    // (GXV_FEPROF: the draw's parts as classes of their own: hsdn-tex, -state, -mtx, -emit; off: a load and a compare)
    workload::FeScope part(workload::FeHsdnTex);

    const uint8_t palCls = (pe->vcdMtxMask & ~1u) ? 0 : hsdn_bridge::PalClassOf(pe->maxMtxRow, (pe->vcdMtxMask & 1u) != 0);
    uint16_t fogBits = hsdn_bridge::LiveFogBits();
    // (GXV_FOGCUT=3) a flat menu layer as its folded shader
    float foldTb[32];
    uint32_t foldWords = 0;
    bool foldUnseen = false;
    float foldLine[9] = {}; // (in the place of the normal matrix: row 0 is u_mv[3])
    uint16_t fold = 0;
    if (foldFrame) {
        fold = FoldDraw(mc, *pe, pkt, static_cast<uint8_t>(fogBits), foldTb, foldWords, foldUnseen, foldLine);
        if (!fold) menu60::g_foldKept.fetch_add(1, std::memory_order_relaxed);
        else ((fold & tevfold::kFogLin) ? menu60::g_foldLinear : menu60::g_foldConst).fetch_add(1, std::memory_order_relaxed);
    }
    // (fogcut, GXV_FOGCUT) 1: exact RangeZero() on flat screens; 2: skip all fog on classified flat 2D menu screens (frame-latched, matching direct GX)
    if (fold) fogBits = fold;
    else if (fogBits & 0xEu) {
        if (hsdn_bridge::FlatFogCutFrame()
                ? hsdn_bridge::FogCutZero(nullptr, 0, false, nullptr, 0)
                : hsdn_bridge::FogCutZero(pkt->mtx_mode != HSDN_MTX_FROM_G ? reinterpret_cast<const float*>(pkt + 1) : nullptr,
                                          pkt->mtx_mode == HSDN_MTX_RIGID ? 1u : std::min<uint32_t>(pkt->pal_count, HSDN_MAX_PAL_MTX),
                                          pkt->mtx_mode == HSDN_MTX_RIGID || (pe->rowBoxes.size() == 2u && (pe->vcdMtxMask & 1u) == 0),
                                          pe->rowBoxes.data(), static_cast<uint32_t>(pe->rowBoxes.size())))
            fogBits = 0;
    }
    const uint32_t varIdx = GetOrResolveVariant(*me, mc, pe->vcdMtxMask, palCls, fogBits);
    MobjVariant& v = me->variants[varIdx];
    MobjVariantCold& vc = mc.variantsCold[varIdx];
    const uint64_t epoch = hsdn_bridge::UniEpoch();
    if (fold && std::memcmp(vc.tevBlock, foldTb, foldWords * 4u) != 0) { // (the block goes out like a changed material's below)
        std::memcpy(vc.tevBlock, foldTb, foldWords * 4u);
        v.tevSlotValid = false;
        v.tevFrame = 0;
    }
    EnsureMobjTextures(*me, mc, v, vc);
    part.Move(workload::FeHsdnState);

    const bool keepOn = KeepOn();

    // 1. Live viewport / scissor / EFB format
    LiveVpSc(frame);
    RenderState rs = v.baseRs;
    rs.scX = g_liveVpSc.scX; rs.scY = g_liveVpSc.scY; rs.scW = g_liveVpSc.scW; rs.scH = g_liveVpSc.scH;
    rs.vpX = g_liveVpSc.vpX; rs.vpY = g_liveVpSc.vpY; rs.vpW = g_liveVpSc.vpW; rs.vpH = g_liveVpSc.vpH;
    rs.zNear = g_liveVpSc.zNear; rs.zFar = g_liveVpSc.zFar;
    if (!g_liveEfbAlpha) rs.alphaWrite = 0;
    rs.rgb8Efb = (!g_liveEfbAlpha && VGX_KNOB(EnvInt("GXV_MASKFULL_RGB8", 0) != 0)) ? 1 : 0;
    static constexpr uint8_t kCullMap[4] = {CULL_NONE, CULL_FRONT, CULL_BACK, CULL_ALL};
    const uint8_t cullVal = pkt->cull & 3u;
    rs.cull = kCullMap[cullVal];
    if (rs.cull == CULL_ALL) return;

    const bool msaa2 = (port_vgx_efb_samples && port_vgx_efb_samples() >= 2);
    const uint8_t fsSlot = static_cast<uint8_t>((g_liveEfbAlpha ? 1u : 0u) | (msaa2 ? 2u : 0u));
    uint16_t useFs = v.resolvedFs[fsSlot];
    if (useFs == 0xFFFFu) {
        useFs = hsdn_bridge::ResolveVariantFs(v.fsId, rs);
        v.resolvedFs[fsSlot] = useFs;
    }

    // (GXV_FOGCUT=3) an alpha that is 0 for every pixel under the usual blend (source alpha; one minus it, or one) changes no colour: the
    // colour is masked, so that the back end leaves the draw out (GXV_PX_NOOP) or writes its depth alone (the factors stay in the record: menu60::Flat counts it by them)
    if (foldUnseen && rs.blend && rs.colorWrite && !rs.alphaWrite && rs.blendEq == BE_ADD && rs.blendSrc == BF_SRC_ALPHA &&
        (rs.blendDst == BF_INV_SRC_ALPHA || rs.blendDst == BF_ONE)) {
        menu60::g_foldUnseen.fetch_add(1, std::memory_order_relaxed);
        rs.blend = 0;
        rs.colorWrite = 0;
    }

    // 2. UB_PROJ
    LiveProj(epoch);

    // 3. UB_TEV (persistent Core 3 slot when split::g_on; only re-sent when tevBlock changes)
    bool fogChanged = false;
    uint32_t curFogHash = v.fogHash;
    const uint32_t curFogGen = g.fogGen;
    if (v.fsHasFog && !keepOn && v.fogGen != curFogGen) {
        curFogHash = hsdn_bridge::LiveFogHash();
        if (curFogHash != v.fogHash) fogChanged = true;
        else v.fogGen = curFogGen;
    }
    if (split::g_on) {
        if (!v.tevSlotValid || fogChanged || v.indSizeDirty) {
            if ((v.fsHasInd && v.indSizeDirty) || !v.tevSlotValid) {
                RefreshIndTexSizeIfDirty(mc, v, vc);
            }
            if (v.fsHasFog && (fogChanged || !v.tevSlotValid)) {
                hsdn_bridge::PatchLiveFogTev(vc.fsKey, vc.tevBlock);
                v.fogHash = curFogHash;
                v.fogGen = curFogGen;
            }
            split::PreSetTevSlot(v.persistTevId, vc.tevBlock, v.tevLen);
            v.tevSlotValid = true;
            v.tevFrame = 0;
        }
        if (me->tevDirty || v.tevFrame != epoch || v.tevOff == kNoBlock) {
            v.tevOff = split::PreUseTevSlot(v.persistTevId);
            v.tevFrame = epoch;
            me->tevDirty = false;
        }
    } else if (keepOn) {
        v.tevOff = KeepTev(mc, v, vc, epoch, static_cast<uint32_t>(frame));
        v.tevFrame = epoch;
        me->tevDirty = false;
    } else {
        const bool needTev = me->tevDirty || v.tevFrame != epoch || v.tevOff == kNoBlock || fogChanged || v.indSizeDirty;
        if (needTev) {
            RefreshIndTexSizeIfDirty(mc, v, vc);
            if (v.fsHasFog) {
                hsdn_bridge::PatchLiveFogTev(vc.fsKey, vc.tevBlock);
                v.fogHash = curFogHash;
                v.fogGen = curFogGen;
            }
            v.tevOff = EpochTev(vc.tevBlock, v.tevLen <= 128u ? v.tevLen : 128u, epoch);
            v.tevFrame = epoch;
            me->tevDirty = false;
        }
    }

    // 4. UB_LIGHT (epoch cache + cached LiveLightSig)
    const uint32_t lightMeta = v.lightMeta;
    const uint32_t nLights = lightMeta & 0xFFu;
    uint32_t lightOff = kNoBlock;
    if (v.lightHasVecs) {
        const uint32_t curLightGen = g.lightGen;
        if (!me->lightDirty && v.lightFrame == epoch && v.lightOff != kNoBlock && v.lightGen == curLightGen) {
            lightOff = v.lightOff;
        } else {
            const uint32_t lcIdx = HashLightKey(lightMeta, me->xfChan) & 63u;
            EpochLightCacheEntry& lc = g_epochLightCache[lcIdx];
            if (lc.epoch == epoch && lc.lightGen == curLightGen && lc.lightMeta == lightMeta &&
                SameWords(lc.chan, me->xfChan, 4)) {
                lightOff = lc.lightOff;
                v.lightOff = lightOff;
                v.lightFrame = epoch;
                v.lightSig = lc.lightSig;
                v.lightGen = curLightGen;
                me->lightDirty = false;
            } else {
                const uint64_t lSig = LightSig(nLights);
                if (me->lightDirty || v.lightFrame != epoch || v.lightOff == kNoBlock || v.lightSig != lSig) {
                    const bool sameLast = (g_lastLightEpoch == epoch && g_lastLightOff != kNoBlock &&
                                           g_lastLightSigNL == nLights && g_lastLightSig == lSig &&
                                           g_lastLightMeta == lightMeta &&
                                           SameWords(g_lastLightChan, me->xfChan, 4));
                    if (sameLast) {
                        lightOff = g_lastLightOff;
                    } else {
                        uint32_t lw[8 * 13];
                        for (uint32_t i = 0; i < nLights; ++i) {
                            std::memcpy(lw + i * 13u, hsdn_bridge::LiveLightWordsPtr(static_cast<int>(i)) + 3, 13u * sizeof(uint32_t));
                        }
                        hsdn_bridge::BuildLightBlockMeta(lightMeta, me->xfChan, lw, lightOff);
                        g_lastLightEpoch = epoch;
                        g_lastLightGen = curLightGen;
                        g_lastLightMeta = lightMeta;
                        g_lastLightSig = lSig;
                        g_lastLightSigNL = nLights;
                        std::memcpy(g_lastLightChan, me->xfChan, 4u * sizeof(uint32_t));
                        if (nLights > 0) std::memcpy(g_lastLightWords, lw, nLights * 13u * sizeof(uint32_t));
                        g_lastLightOff = lightOff;
                    }
                    v.lightOff = lightOff;
                    v.lightFrame = epoch;
                    v.lightSig = lSig;
                    v.lightGen = curLightGen;
                    me->lightDirty = false;
                } else {
                    v.lightGen = curLightGen;
                    lightOff = v.lightOff;
                }
                lc.epoch = epoch;
                lc.lightGen = curLightGen;
                lc.lightMeta = lightMeta;
                std::memcpy(lc.chan, me->xfChan, 4u * sizeof(uint32_t));
                lc.lightOff = lightOff;
                lc.lightSig = lSig;
            }
        }
    }

    // 5. UB_MV, UB_PAL, UB_TEXM
    part.Move(workload::FeHsdnMtx);
    uint32_t mvOff = kNoBlock, texmOff = kNoBlock, palOff = kNoBlock;
    const float* mtxData = reinterpret_cast<const float*>(pkt + 1);
    const bool foldVsLine = (fold & tevfold::kVsLine) != 0;
    const bool hasNrm = (pkt->hdr.flags & HSDN_DRAW_FLAG_HAS_NRM) != 0 || foldVsLine;
    const bool hasNrmTex = (pkt->hdr.flags & HSDN_DRAW_FLAG_HAS_NRM_TEX) != 0;
    const bool mtxFromG = (pkt->mtx_mode == HSDN_MTX_FROM_G);
    const float* passPosPtr = nullptr;
    uint32_t passPosCnt = 0u;
    bool drawnNrmTex = false, drawnDynTexm = false; // (what FastKeep has to know about the matrices)

    if (mtxFromG) {
        hsdn_bridge::BuildMtxBlocksFromGWithId(v.vsId, vc.vsKey, mvOff, texmOff, palOff);
    } else {
        const uint32_t k = (pkt->mtx_mode == HSDN_MTX_RIGID)
            ? 1u
            : std::min<uint32_t>(pkt->pal_count, HSDN_MAX_PAL_MTX);
        const float* posPtr = mtxData;
        const float* nrmPtr = foldVsLine ? foldLine : hasNrm ? (mtxData + k * 12u) : nullptr;
        passPosPtr = posPtr;
        passPosCnt = k;
        const bool needMv = v.needMv;
        bool needPal = false;
        uint8_t posRows = 0, nrmRows = 0;
        bool nrmTexOn = false;
        if (pkt->mtx_mode != HSDN_MTX_FROM_G && v.needPal) {
            needPal = true;
            posRows = v.palPosRows;
            nrmRows = v.palNrmRows;
            nrmTexOn = hasNrmTex && nrmPtr && (pe->vcdMtxMask & ~1u);
        }
        uint64_t texmDynPlan = 0;
        if (v.texmLen > 0 && me->texmHasDyn) {
            for (int i = 0; i < me->numTexGens && i < 8; ++i) {
                const uint8_t code = me->texmDynCode[i];
                if (!code) continue;
                if (code <= 10u) {
                    if ((code - 1u) < k) texmDynPlan |= static_cast<uint64_t>(code) << (i * 5);
                } else if (nrmPtr && hasNrmTex && k > 0 && (code - 11u) < k) {
                    texmDynPlan |= static_cast<uint64_t>(code) << (i * 5);
                }
            }
        }
        drawnNrmTex = nrmTexOn;
        drawnDynTexm = texmDynPlan != 0;
        if (split::g_on) {
            if (v.texmLen > 0) {
                if (texmDynPlan == 0 && !me->texmDirty && v.texmSlotValid && v.texmFrame == epoch && v.texmOff != kNoBlock) {
                    texmOff = v.texmOff;
                    uint32_t dummyTexm = kNoBlock;
                    split::PreHsdnMtx(k, hasNrm, posPtr, nrmPtr, needMv, needPal, posRows, nrmRows, nrmTexOn,
                                      kNoBlock, 0u, 0ull, mvOff, dummyTexm, palOff);
                } else {
                    if (!v.texmSlotValid) {
                        if (v.persistTexmId == kNoBlock) v.persistTexmId = AllocPersistTexmId();
                        split::PreSetTexmSlot(v.persistTexmId, vc.texmBlock, v.texmLen);
                        v.texmSlotValid = true;
                    }
                    split::PreHsdnMtx(k, hasNrm, posPtr, nrmPtr, needMv, needPal, posRows, nrmRows, nrmTexOn,
                                      v.persistTexmId, v.texmLen, texmDynPlan, mvOff, texmOff, palOff);
                    me->texmDirty = false;
                    if (texmDynPlan == 0) {
                        v.texmOff = texmOff;
                        v.texmFrame = epoch;
                    }
                }
            } else {
                uint32_t dummyTexm = kNoBlock;
                split::PreHsdnMtx(k, hasNrm, posPtr, nrmPtr, needMv, needPal, posRows, nrmRows, nrmTexOn,
                                  kNoBlock, 0u, 0ull, mvOff, dummyTexm, palOff);
            }
        } else {
            if (g_localMtxEpoch != epoch) {
                g_localMtxState.ResetFrame();
                g_localMtxEpoch = epoch;
            }
            if (v.texmLen > 0) {
                if (keepOn && texmDynPlan == 0) {
                    texmOff = v.texmOff = KeepTexm(v, vc, epoch, static_cast<uint32_t>(frame));
                    v.texmFrame = epoch;
                    me->texmDirty = false;
                    uint32_t dummyTexm = kNoBlock;
                    hsdn_bridge::BuildLocalHsdnMtx(g_localMtxState, k, hasNrm, posPtr, nrmPtr,
                                                   needMv, needPal, posRows, nrmRows, nrmTexOn,
                                                   nullptr, 0u, 0ull, mvOff, dummyTexm, palOff);
                } else if (texmDynPlan == 0 && !me->texmDirty && v.texmFrame == epoch && v.texmOff != kNoBlock) {
                    texmOff = v.texmOff;
                    uint32_t dummyTexm = kNoBlock;
                    hsdn_bridge::BuildLocalHsdnMtx(g_localMtxState, k, hasNrm, posPtr, nrmPtr,
                                                   needMv, needPal, posRows, nrmRows, nrmTexOn,
                                                   nullptr, 0u, 0ull, mvOff, dummyTexm, palOff);
                } else {
                    hsdn_bridge::BuildLocalHsdnMtx(g_localMtxState, k, hasNrm, posPtr, nrmPtr,
                                                   needMv, needPal, posRows, nrmRows, nrmTexOn,
                                                   vc.texmBlock, v.texmLen, texmDynPlan, mvOff, texmOff, palOff);
                    me->texmDirty = false;
                    if (texmDynPlan == 0) {
                        v.texmOff = texmOff;
                        v.texmFrame = epoch;
                    }
                }
            } else {
                uint32_t dummyTexm = kNoBlock;
                hsdn_bridge::BuildLocalHsdnMtx(g_localMtxState, k, hasNrm, posPtr, nrmPtr,
                                               needMv, needPal, posRows, nrmRows, nrmTexOn,
                                               nullptr, 0u, 0ull, mvOff, dummyTexm, palOff);
            }
        }
    }

    part.Move(workload::FeHsdnEmit);
    const uint32_t ub[UB_COUNT] = {g_projOff, mvOff, texmOff, palOff, lightOff, v.tevOff};
    const uint8_t cullBit = static_cast<uint8_t>(1u << cullVal);
    const bool skipNote = (v.notedCullMask[fsSlot] & cullBit) != 0 && v.notedLayoutMask == pe->layoutMask;

    static port::AbKnob vcacheDraw("GXV_HSDN_VCACHE", 1); // (decode follows the value at start; 0 in a later MELEE_AB arm draws the list's order)
    const bool useOptChunks = vcacheDraw.get() != 0 && !pe->optChunks.empty() && !rs.blend && rs.depthTest && rs.depthWrite &&
                              (rs.depthFunc == CMP_LESS || rs.depthFunc == CMP_LEQUAL ||
                               rs.depthFunc == CMP_GREATER || rs.depthFunc == CMP_GEQUAL);
    const auto& useChunks = useOptChunks ? pe->optChunks : pe->chunks;

    const bool noted = hsdn_bridge::EmitPreResolvedDrawFast(
        v.vsId, useFs, me->texMask, pe->layoutMask, pe->vgxBufId,
        rs, me->tex, ub, &vc.fsKey, &vc.vsKey,
        useChunks.data(), static_cast<uint32_t>(useChunks.size()),
        pe->rowBoxes.data(), static_cast<uint32_t>(pe->rowBoxes.size()),
        skipNote, passPosPtr, passPosCnt, mtxFromG);
    if (noted) {
        if (v.notedLayoutMask == 0 && v.notedCullMask[0] == 0 && v.notedCullMask[1] == 0 &&
            v.notedCullMask[2] == 0 && v.notedCullMask[3] == 0) {
            v.notedLayoutMask = pe->layoutMask;
        }
        if (v.notedLayoutMask == pe->layoutMask) {
            v.notedCullMask[fsSlot] |= cullBit;
        }
    }
    if (fastSame) FastCheck(fastAt, fastUb);
    else if (fast && noted && (mtxFromG || drawnDynTexm || useChunks.size() != 1u)) ++g_fastStats.not_[5];
    else if (fast && noted) FastKeep(pkt, fastWord, fastAt, *me, mc, varIdx, *pe, rs, useFs, useChunks[0], drawnNrmTex);
}

void HandleDrawRawMat(const uint8_t* pktBytes) {
    const auto* pkt = reinterpret_cast<const HsdNativeDrawRawMatPkt*>(pktBytes);
    PobjEntry* pe = GetPobj(pkt->buf_handle);
    if (!pe) return;
    const uint8_t palCls = (pe->vcdMtxMask & ~1u) ? 0 : hsdn_bridge::PalClassOf(pe->maxMtxRow, (pe->vcdMtxMask & 1u) != 0);
    hsdn_bridge::ResolveRawMatDraw(pe->vgxBufId, pkt->cull, pe->vcdMtxMask, palCls, pe->layoutMask,
                                   pe->chunks.data(), static_cast<uint32_t>(pe->chunks.size()),
                                   pe->rowBoxes.data(), static_cast<uint32_t>(pe->rowBoxes.size()));
}

void HandleDrawImmLe(const uint8_t* pktBytes) {
    const auto* pkt = reinterpret_cast<const HsdNativeDrawImmLePkt*>(pktBytes);
    if (pkt->count == 0) return;
    const VtxLayout lay = MakeLayout(pkt->layout_mask);
    const uint32_t needBytes = static_cast<uint32_t>(sizeof(HsdNativeDrawImmLePkt)) +
                               static_cast<uint32_t>(pkt->count) * lay.stride;
    if (pkt->hdr.bytes < needBytes) return;
    const uint8_t* verts = reinterpret_cast<const uint8_t*>(pkt + 1);
    uint8_t savedVcd[9];
    bool vcdDirty = false;
    for (int i = 0; i < 9; ++i) {
        savedVcd[i] = g.vcd[i];
        if (g.vcd[i] != 0) vcdDirty = true;
    }
    const uint8_t savedCol0 = g.vcd[11], savedCol1 = g.vcd[12];
    const uint8_t wantCol0 = (pkt->layout_mask & VL_COL0) ? 1 : 0;
    const uint8_t wantCol1 = (pkt->layout_mask & VL_COL1) ? 1 : 0;
    const bool colDirty = (savedCol0 != wantCol0 || savedCol1 != wantCol1);
    if (vcdDirty) std::memset(g.vcd, 0, 9);
    if (colDirty) {
        g.vcd[11] = wantCol0;
        g.vcd[12] = wantCol1;
    }
    if (vcdDirty || colDirty) ++g.vcdGen;
    DrawDecoded(pkt->prim, pkt->layout_mask, verts, pkt->count);
    if (vcdDirty) std::memcpy(g.vcd, savedVcd, 9);
    if (colDirty) {
        g.vcd[11] = savedCol0;
        g.vcd[12] = savedCol1;
    }
    if (vcdDirty || colDirty) ++g.vcdGen;
}

} // namespace

void SetSegments(uint8_t* s0, uint8_t* s1) {
    g_seg[0] = s0;
    g_seg[1] = s1;
}

void NoteCopyTrigger(uint32_t dstAddrShr5) {
    ++g_copyEpoch;
    if (dstAddrShr5) {
        for (uint32_t a : g_copyAddrs) {
            if (a == dstAddrShr5) return;
        }
        g_copyAddrs.push_back(dstAddrShr5);
    }
    ++g_newCopyAddrEpoch;
}
uint32_t CopyEpoch() { return g_copyEpoch; }

bool Active() {
    static const int envMode = []() {
        const char* e = std::getenv("MELEE_HSD_NATIVE");
        return (e && *e) ? std::atoi(e) : 2;
    }();
    return envMode == 2;
}

void Reset() {
    g_pobjs.clear();
    g_mobjs.clear();
    g_mobjCold.clear();
    OrderReset();
    g_liveMobjCount = 0;
    g_quarBufIds.clear();
    g_nextBufId = kHsdnBufIdBase;
    g_freePersistTevIds.clear();
    g_nextPersistTevId = 0;
    g_freePersistTexmIds.clear();
    g_nextPersistTexmId = 0;
    split::PreResetPersist();
    g_copyAddrs.clear();
    g_copyEpoch = 1;
    g_newCopyAddrEpoch = 1;
    g_keep.Drop(); // (no material holds a number any more)
    g_mobjHot.clear();
    g_pobjGen.clear();
    FastForget();
    g_projFrame = 0;
    g_projGen = 0;
    g_projOff = kNoBlock;
    g_vpScFrame = 0;
    g_vpScGen = 0;
    g_lastTevEpoch = 0;
    g_lastTevLen = 0;
    g_lastTevOff = kNoBlock;
    for (EpochTevCacheEntry& t : g_epochTevCache) t.epoch = 0;
    g_localMtxEpoch = 0;
    g_localMtxState.Reset();
    g_lastLightEpoch = 0;
    g_lastLightGen = 0;
    g_lastLightOff = kNoBlock;
    for (EpochLightCacheEntry& e : g_epochLightCache) e = EpochLightCacheEntry{};
    for (LightSigCacheEntry& s : g_lightSigCache) s = LightSigCacheEntry{};
}

void DispatchPacket(uint32_t token, const uint8_t* ahead, const uint8_t* end) {
    const uint32_t segIdx = (token >> 31) & 1u;
    const uint32_t off = token & 0x7FFFFFFFu;
    const uint8_t* base = g_seg[segIdx];
    if (!base || off + sizeof(HsdNativePktHdr) > HSDN_NATIVE_SEG_SIZE) return;

    const uint8_t* pktBytes = base + off;
    const auto* hdr = reinterpret_cast<const HsdNativePktHdr*>(pktBytes);
    if (off + hdr->bytes > HSDN_NATIVE_SEG_SIZE) return;

    switch (hdr->tag) {
    case HSDN_BUF_UPLOAD:
        HandleBufUpload(pktBytes);
        break;
    case HSDN_BUF_FREE:
        HandleBufFree(pktBytes);
        break;
    case HSDN_MOBJ_REGISTER:
        HandleMobjReg(pktBytes);
        break;
    case HSDN_MOBJ_FREE:
        HandleMobjFree(pktBytes);
        break;
    case HSDN_MOBJ_PATCH:
        HandleMobjPatch(pktBytes);
        break;
    case HSDN_DRAW_POBJ:
        FePfAhead(base, off); // (GXV_FE_HSDNPF: vgx_fe_hsdnpf.inc)
        if (g_fastMode && g_fastPf) FastAheadPackets(ahead, end);
        HandleDrawPobj(pktBytes);
        FePfDeeper();
        break;
    case HSDN_DRAW_POBJ_RAW_MAT:
        HandleDrawRawMat(pktBytes);
        break;
    case HSDN_SYNC_RAW:
        hsdn_bridge::SyncRawState();
        break;
    case HSDN_MOBJ_PATCH_SCRATCH:
        HandleMobjPatchScratch(pktBytes);
        break;
    case HSDN_MOBJ_PATCH_TEV:
        HandleMobjPatchTev(pktBytes);
        break;
    case HSDN_DRAW_IMM_LE:
        HandleDrawImmLe(pktBytes);
        break;
    default:
        break;
    }
}

} // namespace hsdn

extern "C" void vgx_hsdn_get_counts(uint32_t* outLiveMobjs, uint32_t* outMobjVecSize, uint32_t* outPobjVecSize) {
    if (outLiveMobjs) *outLiveMobjs = hsdn::g_liveMobjCount;
    if (outMobjVecSize) *outMobjVecSize = static_cast<uint32_t>(hsdn::g_mobjs.size());
    if (outPobjVecSize) *outPobjVecSize = static_cast<uint32_t>(hsdn::g_pobjs.size());
}

} // namespace vgx
