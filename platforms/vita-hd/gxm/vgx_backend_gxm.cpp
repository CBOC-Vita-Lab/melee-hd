// vgx back end on direct GXM (sceGxm without vitaGL). Implements the same vgx::backend interface as vgx_backend_gl.cpp / vgx_backend_null.cpp
// (vgx_cmd.h); everything the front end's optional features ask for beyond the core (HRW warp, HUD-native tails, edge AA, silhouette passes, ...)
// answers like the null back end: "not available", so those switches must stay off for this back end (port/vita sets them).
#include "gxm_test_env.h"
#include "gxm_internal.h"
#include "vgx_maskfull.h"
#include "vgx_menu60.h"
#include <cstdlib>
#include <algorithm>

extern "C" {
void vgx_gxm_frame_hook(void) __attribute__((weak));
void vgx_gxm_warm_kick(const void* a, uint32_t aBytes, const void* b, uint32_t bBytes) __attribute__((weak));
}

namespace vgx {

namespace gxm {
Shader* ShaderPeek(bool fragment, uint16_t id);
uint64_t DrawBufSerial();
void DrawSetMaskFull(bool on);
void SurfaceSetNextCpuRead(bool cpuRead);
void SurfaceSetNextRepeat(bool repeat);
}

namespace backend {

namespace {
Stats g_stats;
std::vector<uint8_t> g_none;
bool g_warnedUnsupported[CMD_TYPE_COUNT] = {};
}

bool Init(int renderWidth, int renderHeight) {
    (void)renderWidth; (void)renderHeight;   // the render size is fixed by ml_gxm_init (MlGxmConfig::render_width/height)
    return gxm::G.up;
}
int ExportCountLog() { return 0; }
uint64_t Cache24Hints() { return 0; }

const Caps& GetCaps() {
    static const Caps caps = [] {
        Caps c;
        const char* ubc = ML_TEST_ENV("GXM_UBC");
        c.dxt1 = !ubc || std::atoi(ubc) != 0;      // UBC1 (S3TC DXT1) as the GPU samples it
        c.dxt5 = c.dxt1;
        c.mipGen = false;                           // the front end sends the authored levels
        c.mipClamp = true;
        c.la88 = true;                              // expanded to RGBA8 at upload (LA swizzle formats unverified)
        c.i8 = true;                                // U8_RRRR
        c.tex16 = true;
        return c;
    }();
    return caps;
}

// ---- the picture's plan: vgx's command list with runs of consecutive opaque draws sorted by pipeline / texture (fewer program, uniform and texture changes) and
// consecutive compatible draws merged into one sceGxmDraw. Only draws that are adjacent in vgx's list are touched; nothing moves across a copy, an upload, a
// scene boundary or a draw that blends / alpha-tests, so the picture is the same one (the GL back end has the same two passes: GXV_BE_OPA_SORT, GXV_BE_MERGE).
namespace {
std::vector<gxm::PlanCmd> g_plan;
std::vector<uint8_t> g_alphaDead;
std::vector<uint8_t> g_alphaRd;
std::vector<uint8_t> g_alphaKl;
struct SortItem { uint64_t k[2]; uint32_t arg; uint32_t ord; };
std::vector<SortItem> g_run;
bool CpuSplitWanted() {   // GXM_CPU_SPLIT (on where [gxm-perf] is): the [gxm-cpu] phase times; a few clock reads per picture and two per scene
    static int on = -1;
    if (on < 0) { on = 1; if (const char* e = ML_TEST_ENV("GXM_CPU_SPLIT")) on = std::atoi(e) != 0; }
    return on != 0;
}
int g_sortMode = -1, g_atReorderMode = -1, g_mergeMode = -1, g_maskFullMode = -1, g_rebaseMode = -1;
int g_upfMode = -1, g_planPfMode = -1;
constexpr uint32_t kUpfLines = 32;

inline void Pld(const void* p) { __builtin_prefetch(p, 0, 3); }
inline void Pldw(const void* p) { __builtin_prefetch(p, 1, 3); }
inline void Range(const void* p, uint32_t bytes, uint32_t& budget, bool write) {
    if (!bytes || !budget) return;
    const uintptr_t a = reinterpret_cast<uintptr_t>(p) & ~static_cast<uintptr_t>(31);
    uint32_t n = static_cast<uint32_t>(((reinterpret_cast<uintptr_t>(p) & 31u) + bytes + 31u) >> 5);
    if (n > budget) n = budget;
    budget -= n;
    for (uint32_t i = 0; i < n; ++i) {
        const void* q = reinterpret_cast<const void*>(a + i * 32u);
        if (write) Pldw(q); else Pld(q);
    }
}
inline void PlanAhead(const CmdBuf& buf, size_t i) {
    const size_t k = i + 6;
    if (k < buf.cmds.size() && buf.cmds[k].type == CMD_DRAW && buf.cmds[k].arg < buf.draws.size()) {
        const char* r = reinterpret_cast<const char*>(&buf.draws[buf.cmds[k].arg]);
        Pld(r); Pld(r + 32); Pld(r + 64); Pld(r + 96);
    }
}
inline void NextDraws(const std::vector<gxm::PlanCmd>& plan, size_t ci, size_t nd, uint32_t (&out)[3]) {
    const size_t n = plan.size();
    int k = 0;
    for (size_t j = ci + 1; j < n && j < ci + 9 && k < 3; ++j)
        if (plan[j].type == CMD_DRAW && plan[j].arg < nd) out[k++] = plan[j].arg;
    for (; k < 3; ++k) out[k] = ~0u;
}
inline void PrefetchShader(const gxm::Shader* sh) {
    if (!sh) return;
    const char* p = reinterpret_cast<const char*>(sh);
    Pld(p); Pld(p + 32); Pld(p + 64); Pld(p + 96); Pld(p + 128);
    if (!sh->shadow.empty()) {
        const char* s = reinterpret_cast<const char*>(sh->shadow.data());
        Pldw(s); Pldw(s + 32); Pldw(s + 64);
    }
}
inline void Ahead(const CmdBuf& buf, const std::vector<gxm::PlanCmd>& plan, size_t ci) {
    using namespace gxm;
    uint32_t nx[3];
    NextDraws(plan, ci, buf.draws.size(), nx);
    if (nx[2] != ~0u) { uint32_t b = 8; Range(&buf.draws[nx[2]], sizeof(DrawRec), b, false); }
    if (nx[1] != ~0u) {
        const DrawRec& d2 = buf.draws[nx[1]];
        PrefetchShader(ShaderPeek(false, d2.vsId));
        PrefetchShader(ShaderPeek(true, d2.fsId));
    }
    if (nx[0] == ~0u) return;
    const DrawRec& d = buf.draws[nx[0]];
    const Shader* vs = ShaderPeek(false, d.vsId);
    const Shader* fs = ShaderPeek(true, d.fsId);
    if (!vs || !fs || vs->failed || fs->failed) return;
    const float* u = buf.uni.data();
    const size_t un = buf.uni.size();
    const uint64_t serial = DrawBufSerial();
    const bool vFresh = vs->lastBufStamp != serial;
    const bool fFresh = fs->lastBufStamp != serial;
    uint32_t budget = kUpfLines;
    auto pfBlock = [&](const Shader* sh, int slot, uint32_t off, uint32_t maxWords) {
        if (!budget) return;
        const UniformSlot& us = sh->slot[slot];
        if (us.wordOffset < 0) return;
        uint32_t words = std::min<uint32_t>(static_cast<uint32_t>(us.rows) * 4u, maxWords);
        if (!words || off >= un) return;
        if (off + words > un) words = static_cast<uint32_t>(un - off);
        Range(u + off, words * 4u, budget, false);
        const uint32_t sw = us.half ? ((words + 1u) >> 1) : words;
        if (static_cast<size_t>(us.wordOffset) + sw <= sh->shadow.size())
            Range(sh->shadow.data() + us.wordOffset, sw * 4u, budget, true);
    };
    if (d.ublock[UB_PROJ] != kNoBlock && (vFresh || vs->applied[UB_PROJ] != d.ublock[UB_PROJ]))
        pfBlock(vs, US_PROJ, d.ublock[UB_PROJ], 16u);
    if (d.ublock[UB_MV] != kNoBlock && (vFresh || vs->applied[UB_MV] != d.ublock[UB_MV]))
        pfBlock(vs, US_MV, d.ublock[UB_MV], 24u);
    if (d.ublock[UB_TEXM] != kNoBlock && (vFresh || vs->applied[UB_TEXM] != d.ublock[UB_TEXM])) {
        pfBlock(vs, US_TM, d.ublock[UB_TEXM], 96u);
        pfBlock(vs, US_PTM, d.ublock[UB_TEXM] + 96u, 96u);
    }
    if (d.ublock[UB_PAL] != kNoBlock && (vFresh || vs->applied[UB_PAL] != d.ublock[UB_PAL]))
        pfBlock(vs, US_PAL, d.ublock[UB_PAL], std::min<uint32_t>(vs->slot[US_PAL].rows * 4u, 384u));
    if (d.ublock[UB_LIGHT] != kNoBlock && (vFresh || vs->applied[UB_LIGHT] != d.ublock[UB_LIGHT])) {
        if (vs->ltGather && vs->slot[US_LT].wordOffset >= 0 && d.ublock[UB_LIGHT] + 176u <= un) {
            Range(u + d.ublock[UB_LIGHT], 176u * 4u, budget, false);
            const uint32_t sw = std::min<uint32_t>(vs->slot[US_LT].rows, 44u) * 4u;
            if (static_cast<size_t>(vs->slot[US_LT].wordOffset) + sw <= vs->shadow.size())
                Range(vs->shadow.data() + vs->slot[US_LT].wordOffset, sw * 4u, budget, true);
        } else {
            pfBlock(vs, US_LT, d.ublock[UB_LIGHT], 176u);
        }
    }
    if (d.ublock[UB_TEV] != kNoBlock && (fFresh || fs->applied[UB_TEV] != d.ublock[UB_TEV])) {
        if (fs->tevGather && fs->slot[US_TEV].wordOffset >= 0 && d.ublock[UB_TEV] < un) {
            const uint32_t avail = static_cast<uint32_t>(un - d.ublock[UB_TEV]);
            Range(u + d.ublock[UB_TEV], std::min<uint32_t>(112u, avail) * 4u, budget, false);
            const uint32_t rows = std::min<uint32_t>(fs->slot[US_TEV].rows, fs->nTev);
            const uint32_t sw = fs->slot[US_TEV].half ? (rows * 2u) : (rows * 4u);
            if (static_cast<size_t>(fs->slot[US_TEV].wordOffset) + sw <= fs->shadow.size())
                Range(fs->shadow.data() + fs->slot[US_TEV].wordOffset, sw * 4u, budget, true);
        } else {
            pfBlock(fs, US_TEV, d.ublock[UB_TEV], 112u);
        }
    }
}

void BuildPlan(const CmdBuf& buf) {
    using namespace gxm;
    if (g_sortMode < 0) {
        g_sortMode = G.cfg.disable_sort ? 0 : 1;
        if (const char* e = ML_TEST_ENV("GXM_SORT")) g_sortMode = std::atoi(e) != 0 ? 1 : 0;
        g_atReorderMode = g_sortMode;
        if (const char* e = ML_TEST_ENV("GXM_AT_REORDER")) g_atReorderMode = std::atoi(e) != 0 ? 1 : 0;
        g_mergeMode = G.cfg.disable_merge ? 0 : 1;
        if (const char* e = ML_TEST_ENV("GXM_MERGE")) g_mergeMode = std::atoi(e) != 0 ? 1 : 0;
        g_rebaseMode = g_mergeMode;
        if (const char* e = ML_TEST_ENV("GXM_MERGE_REBASE")) g_rebaseMode = g_mergeMode && std::atoi(e) != 0 ? 1 : 0;
        g_maskFullMode = 1;
        if (const char* e = ML_TEST_ENV("GXV_MASKFULL")) g_maskFullMode = std::atoi(e) != 0 ? 1 : 0;
        g_upfMode = 1;
        if (const char* e = ML_TEST_ENV("GXV_BE_UPF")) g_upfMode = std::atoi(e) != 0 ? 1 : 0;
        g_planPfMode = 1;
        if (const char* e = ML_TEST_ENV("GXV_BE_PLANPF")) g_planPfMode = std::atoi(e) != 0 ? 1 : 0;
        Log("[gxm] draw plan: opaque sort %s, at_reorder %s, merge %s, maskfull %s",
            g_sortMode ? "on" : "off", g_atReorderMode ? "on" : "off", g_mergeMode ? "on" : "off", g_maskFullMode ? "on" : "off");
    }
    const size_t n = buf.cmds.size();
    if (g_cpuSplit && (G.frame & 63u) == 0) {      // [gxm-draw]: why neighbouring draws stay apart, one picture in 64
        for (size_t i = 1; i < n; ++i)
            if (buf.cmds[i].type == CMD_DRAW && buf.cmds[i - 1].type == CMD_DRAW) {
                ++g_drawProf.pairs;
                ++g_drawProf.why[DrawPairDiffers(buf, buf.draws[buf.cmds[i - 1].arg], buf.draws[buf.cmds[i].arg])];
            }
    }
    g_plan.clear();
    g_plan.reserve(n);
    // GXM_MERGE_REBASE: index space for merged draws whose vertices are at different offsets (GXV_ABSIDX=0: every dynamic draw). Each draw's
    // indices are written at most once, so buf.idx.size() covers a picture.
    uint16_t* scratch = nullptr;
    size_t scratchUsed = 0;
    bool scratchTried = false;
    bool inPass = false;
    for (size_t i = 0; i < n;) {
        if (g_planPfMode) PlanAhead(buf, i);
        const Cmd& c = buf.cmds[i];
        if (c.type != CMD_DRAW) {
            if (c.type == CMD_PASS_BEGIN) inPass = true;
            else if (c.type == CMD_COPY_TEX && c.arg < buf.copyTex.size() && buf.copyTex[c.arg].fromPass && !buf.copyTex[c.arg].passMore) inPass = false;
            else if (c.type == CMD_COPY_DISP || c.type == CMD_SET_TARGET) inPass = false;
            g_plan.push_back(PlanCmd{c.type, c.arg, 0});
            ++i;
            continue;
        }
        size_t j = i;
        while (j < n && buf.cmds[j].type == CMD_DRAW) {
            if (g_planPfMode) PlanAhead(buf, j);
            ++j;
        }                      // the run of consecutive draws [i, j)
        g_run.clear();
        for (size_t k = i; k < j; ++k) {
            SortItem it;
            it.arg = buf.cmds[k].arg;
            it.ord = static_cast<uint32_t>(k - i);
            it.k[0] = it.k[1] = 0;
            g_run.push_back(it);
        }
        // FIFA Street / vgx_hsrorder.h HSR win (GXM_AT_REORDER): within each eligible stretch of plain
        // depth-tested+written unblended draws (outside offscreen passes), stable-partition opaque non-discard
        // draws ahead of alpha-tested/discard draws while pinning any alpha-tested draw whose transform
        // (UB_PROJ, UB_MV, zNear, zFar) or CMP_LEQUAL static buffer matches a later opaque draw (coplanar tie safety).
        if (g_atReorderMode && !inPass && j - i >= 2) {
            auto xformHash = [&](const DrawRec& d) -> uint64_t {
                uint64_t h = 1469598103934665603ull;
                static const int blks[2] = {UB_PROJ, UB_MV};
                for (int b = 0; b < 2; ++b) {
                    const uint32_t off = d.ublock[blks[b]];
                    const uint32_t len = kUbSize[blks[b]] > 24u ? 24u : kUbSize[blks[b]];
                    if (off == kNoBlock || off > buf.uni.size() || buf.uni.size() - off < len) {
                        h = (h ^ 0xFFull) * 1099511628211ull;
                        continue;
                    }
                    const uint32_t* w = reinterpret_cast<const uint32_t*>(buf.uni.data() + off);
                    for (uint32_t m = 0; m < len; ++m) h = (h ^ w[m]) * 1099511628211ull;
                }
                uint32_t zn = 0, zf = 0;
                std::memcpy(&zn, &d.rs.zNear, 4);
                std::memcpy(&zf, &d.rs.zFar, 4);
                h = (h ^ zn) * 1099511628211ull;
                h = (h ^ zf) * 1099511628211ull;
                return h ? h : 1ull;
            };
            static std::vector<uint64_t> s_xf;
            static std::vector<uint8_t> s_isAt;
            static std::vector<uint8_t> s_pinned;
            for (size_t a0 = 0; a0 < g_run.size();) {
                if (!DrawAtReorderEligible(buf, buf.draws[g_run[a0].arg], inPass)) { ++a0; continue; }
                size_t a1 = a0 + 1;
                bool hasOpa = !DrawHasDiscard(buf.draws[g_run[a0].arg]);
                bool hasAt = !hasOpa;
                while (a1 < g_run.size() && DrawAtReorderEligible(buf, buf.draws[g_run[a1].arg], inPass)) {
                    if (DrawHasDiscard(buf.draws[g_run[a1].arg])) hasAt = true; else hasOpa = true;
                    ++a1;
                }
                if (hasOpa && hasAt) {
                    const size_t len = a1 - a0;
                    s_xf.resize(len);
                    s_isAt.resize(len);
                    s_pinned.assign(len, 0u);
                    for (size_t idx = 0; idx < len; ++idx) {
                        const DrawRec& d = buf.draws[g_run[a0 + idx].arg];
                        s_xf[idx] = xformHash(d);
                        s_isAt[idx] = DrawHasDiscard(d) ? 1u : 0u;
                    }
                    // Pin any alpha-tested draw that shares a transform (or CMP_LEQUAL static buffer) with a later opaque draw.
                    for (size_t idx = 0; idx < len; ++idx) {
                        if (!s_isAt[idx]) continue;
                        const DrawRec& atD = buf.draws[g_run[a0 + idx].arg];
                        const bool leq = (atD.rs.depthFunc == CMP_LEQUAL);
                        for (size_t later = idx + 1; later < len; ++later) {
                            if (s_isAt[later]) continue;
                            const DrawRec& opD = buf.draws[g_run[a0 + later].arg];
                            if (s_xf[idx] == s_xf[later] || (leq && atD.vbuf != 0 && atD.vbuf == opD.vbuf)) {
                                s_pinned[idx] = 1u;
                                break;
                            }
                        }
                    }
                    // Partition each unpinned sub-stretch [sub0, sub1) so no draw crosses a pinned tie barrier.
                    for (size_t sub0 = 0; sub0 < len;) {
                        if (s_pinned[sub0]) { ++sub0; continue; }
                        size_t sub1 = sub0 + 1;
                        bool subOpa = !s_isAt[sub0], subAt = s_isAt[sub0] != 0;
                        while (sub1 < len && !s_pinned[sub1]) {
                            if (s_isAt[sub1]) subAt = true; else subOpa = true;
                            ++sub1;
                        }
                        if (subOpa && subAt) {
                            auto mid = std::stable_partition(g_run.begin() + a0 + sub0, g_run.begin() + a0 + sub1, [&](const SortItem& s) {
                                return !DrawHasDiscard(buf.draws[s.arg]);
                            });
                            PC.atReordered += static_cast<uint32_t>((g_run.begin() + a0 + sub1) - mid);
                        }
                        sub0 = sub1;
                    }
                }
                a0 = a1;
            }
        }
        if (g_sortMode && j - i >= 2) {                                          // sort each stretch of sortable draws inside the run
            for (size_t s0 = 0; s0 < g_run.size();) {
                if (g_planPfMode && s0 + 4 < g_run.size()) {
                    const char* r = reinterpret_cast<const char*>(&buf.draws[g_run[s0 + 4].arg]);
                    Pld(r); Pld(r + 32); Pld(r + 64); Pld(r + 96);
                }
                if (!DrawSortable(buf, buf.draws[g_run[s0].arg])) { ++s0; continue; }
                size_t s1 = s0 + 1;
                while (s1 < g_run.size()) {
                    if (g_planPfMode && s1 + 4 < g_run.size()) {
                        const char* r = reinterpret_cast<const char*>(&buf.draws[g_run[s1 + 4].arg]);
                        Pld(r); Pld(r + 32); Pld(r + 64); Pld(r + 96);
                    }
                    if (!DrawSortable(buf, buf.draws[g_run[s1].arg])) break;
                    ++s1;
                }
                if (s1 - s0 >= 2) {
                    bool sorted = true;
                    for (size_t k = s0; k < s1; ++k) {
                        if (g_planPfMode && k + 4 < s1) {
                            const char* r = reinterpret_cast<const char*>(&buf.draws[g_run[k + 4].arg]);
                            Pld(r + 128); Pld(r + 160); Pld(r + 192);
                        }
                        DrawSortKey(buf.draws[g_run[k].arg], g_run[k].k);
                        if (k > s0 && (g_run[k].k[0] < g_run[k - 1].k[0] || (g_run[k].k[0] == g_run[k - 1].k[0] && g_run[k].k[1] < g_run[k - 1].k[1]))) sorted = false;
                    }
                    if (!sorted) {
                        std::sort(g_run.begin() + s0, g_run.begin() + s1, [](const SortItem& a, const SortItem& b) {
                            if (a.k[0] != b.k[0]) return a.k[0] < b.k[0];
                            if (a.k[1] != b.k[1]) return a.k[1] < b.k[1];
                            return a.ord < b.ord;
                        });
                        PC.sorted += static_cast<uint32_t>(s1 - s0);
                    }
                }
                s0 = s1;
            }
        }
        // merge neighbours
        size_t first = g_plan.size();
        const DrawRec* head = nullptr;
        uint32_t headCount = 0;
        for (size_t ri = 0; ri < g_run.size(); ++ri) {
            if (g_planPfMode && ri + 4 < g_run.size()) {
                const char* r = reinterpret_cast<const char*>(&buf.draws[g_run[ri + 4].arg]);
                Pld(r); Pld(r + 32); Pld(r + 64); Pld(r + 96); Pld(r + 128);
            }
            const SortItem& it = g_run[ri];
            const DrawRec& d = buf.draws[it.arg];
            if (g_mergeMode && head && !g_plan[first].idx && DrawsMergeable(buf, *head, headCount, d)) {
                headCount += d.idxCount;
                g_plan[first].idxCount = headCount;
                ++PC.mergedAway;
                continue;
            }
            if (g_rebaseMode && head) {
                const int32_t delta = DrawRebaseDelta(buf, *head, d);
                if (delta >= 0 && headCount % 3u == 0 && static_cast<size_t>(head->idxOffset) + (g_plan[first].idx ? 0u : headCount) <= buf.idx.size() &&
                    DrawsSameState(buf, *head, d)) {
                    if (!scratchTried) { scratchTried = true; scratch = DrawIdxScratch(buf.idx.size()); }
                    PlanCmd& p = g_plan[first];
                    const size_t need = (p.idx ? 0u : headCount) + d.idxCount;
                    if (scratch && scratchUsed + need <= buf.idx.size()) {
                        if (!p.idx) {                              // the group's list starts with what it holds so far (contiguous in buf.idx)
                            std::memcpy(scratch + scratchUsed, buf.idx.data() + head->idxOffset, static_cast<size_t>(headCount) * 2u);
                            p.idx = scratch + scratchUsed;
                            scratchUsed += headCount;
                        }
                        const uint16_t* src = buf.idx.data() + d.idxOffset;
                        uint16_t* dst = scratch + scratchUsed;
                        for (uint32_t k = 0; k < d.idxCount; ++k) dst[k] = static_cast<uint16_t>(src[k] + delta);
                        scratchUsed += d.idxCount;
                        headCount += d.idxCount;
                        p.idxCount = headCount;
                        ++PC.mergedAway; ++PC.rebased;
                        continue;
                    }
                }
            }
            first = g_plan.size();
            g_plan.push_back(PlanCmd{CMD_DRAW, it.arg, 0});
            head = &d;
            headCount = d.idxCount;
        }
        i = j;
    }
    // GXV_MASKFULL: backward alpha-liveness pass over the planned command stream so unblended opaque RGB-only draws
    // widen to RGBA (0xF -> blendInfo=nullptr) whenever destination alpha is dead before the next whole-EFB clear/frame end.
    const size_t pn = g_plan.size();
    if (g_maskFullMode && pn > 0) {
        g_alphaRd.assign(pn, 0);
        g_alphaKl.assign(pn, 0);
        int efbW = EfbW(), efbH = EfbH();
        auto wholeClear = [&](const ClearSpec& cl, bool elided, const EfbRect& r) {
            return cl.enable && !elided && cl.alpha && r.x <= 0 && r.y <= 0 && r.w >= efbW && r.h >= efbH;
        };
        for (size_t pi = 0; pi < pn; ++pi) {
            const PlanCmd& pc = g_plan[pi];
            if (pc.type == CMD_DRAW) {
                const DrawRec& d = buf.draws[pc.arg];
                const RenderState& rs = d.rs;
                if (rs.blend) {
                    const bool dstAlpha = rs.blendSrc == BF_DST_ALPHA || rs.blendSrc == BF_INV_DST_ALPHA ||
                                          rs.blendDst == BF_DST_ALPHA || rs.blendDst == BF_INV_DST_ALPHA;
                    if (vgx::maskfull::DrawReadsAlpha(true, rs.alphaWrite != 0, rs.dstAlphaZero != 0, dstAlpha)) g_alphaRd[pi] = 1;
                } else if ((d.cover || d.coverCull) && d.idxCount > 0 && (!rs.depthTest || (rs.depthFunc & 7) == CMP_ALWAYS) &&
                           (rs.alphaWrite || rs.dstAlphaZero) && d.exX <= 0 && d.exY <= 0 && d.exX + d.exW >= efbW && d.exY + d.exH >= efbH &&
                           rs.scX <= 0 && rs.scY <= 0 && rs.scX + rs.scW >= efbW && rs.scY + rs.scH >= efbH && !d.stOp) {
                    const Shader* fs = ShaderPeek(true, d.fsId);
                    if (fs && !fs->failed && !fs->hasDiscard) g_alphaKl[pi] = 1;
                }
            } else if (pc.type == CMD_COPY_TEX) {
                const CopyTexCmd& ct = buf.copyTex[pc.arg];
                const bool readsEfb = !ct.skip && !ct.depth && !ct.fromPass && !ct.srcTex && !ct.dstTexW && ct.dstW && ct.dstH && !ct.fill;
                if (readsEfb) {
                    for (int r = 0; r < 4; ++r) {
                        if (ct.mat[r][3] != 0.0f) { g_alphaRd[pi] = 1; break; }
                    }
                }
                if (wholeClear(ct.clear, ct.clearElided, ct.src)) g_alphaKl[pi] = 1;
            } else if (pc.type == CMD_COPY_DISP) {
                if (buf.presentAllowed) {
                    const CopyDispCmd& cd = buf.copyDisp[pc.arg];
                    if (wholeClear(cd.clear, cd.clearElided, cd.src)) g_alphaKl[pi] = 1;
                }
            } else if (pc.type == CMD_SET_TARGET) {
                efbW = buf.targets[pc.arg].efbW;
                efbH = buf.targets[pc.arg].efbH;
            }
        }
        g_alphaDead.assign(pn, 0);
        uint8_t live = 1;
        for (size_t pi = pn; pi-- > 0;) {
            g_alphaDead[pi] = live ? 0 : 1;
            if (g_alphaKl[pi]) live = 0;
            if (g_alphaRd[pi]) live = 1;
            if (g_plan[pi].type == CMD_SET_TARGET) live = 1;
        }
    } else {
        g_alphaDead.clear();
    }
}
} // namespace

void Execute(const CmdBuf& buf) {
    using namespace gxm;
    if (!G.up) return;
    if (vgx_gxm_frame_hook) vgx_gxm_frame_hook();
    if (vgx_gxm_warm_kick && !buf.draws.empty())
        vgx_gxm_warm_kick(buf.draws.data(), static_cast<uint32_t>(buf.draws.size() * sizeof(DrawRec)),
                          buf.uni.data(), static_cast<uint32_t>(buf.uni.size() * sizeof(float)));
    {
        static menu60::State flat = [] { menu60::State s; s.mask = static_cast<unsigned>(EnvInt("GXV_MENU60", 0)); return s; }();
        menu60::Step(flat, buf);
    }
    const double t0 = NowMs();
    PerfFrameBegin();
    g_cpuSplit = PerfOn() && CpuSplitWanted();
    double t = CpT();
    CoreBeginFrame();
    CpAdd(CP_BEGIN, t); t = CpT();
    DrawFrameBegin(buf);
    CpAdd(CP_ARENA, t); t = CpT();
    ShaderDrainCompleted(4.0);
    CpAdd(CP_SHADER, t); t = CpT();
    BuildPlan(buf);
    CpAdd(CP_PLAN, t);
    EfbSetPlan(buf, g_plan.data(), g_plan.size());
    g_stats.drawCallsThisFrame = 0;
    uint32_t polled = 0;
    double cpuEndMs = -1.0;
    for (size_t i = 0; i < g_plan.size(); ++i) {
        const PlanCmd& c = g_plan[i];
        switch (c.type) {
        case CMD_DRAW:
            if (g_upfMode) Ahead(buf, g_plan, i);
            EfbBeginIfNeeded(buf, i);
            if (!EfbSceneFailed()) {
                DrawSetMaskFull(g_maskFullMode != 0 && i < g_alphaDead.size() && g_alphaDead[i] != 0);
                Draw(buf, buf.draws[c.arg], c.idxCount, c.idx);
                ++g_stats.drawCallsThisFrame;
            }
            if ((++polled & 63u) == 0) PerfPoll();
            break;
        case CMD_TEX_UPLOAD: {
            const TexUpload& u = buf.uploads[c.arg];
            t = CpT();
            TexUploadCmd(u);
            CpAdd(CP_UPLOAD, t);
            ++g_stats.textures;
            for (const auto& l : u.levels) { g_stats.textureBytes += l.size(); }
            break;
        }
        case CMD_TEX_FREE: TexFree(c.arg); break;
        case CMD_SHADER:
            t = CpT();
            RegisterShaderSource(buf.shaders[c.arg]);
            CpAdd(CP_REG, t); ++PC.shaderRegs;
            if (buf.shaders[c.arg]->fragment) ++g_stats.fragmentShaders; else ++g_stats.vertexShaders;
            break;
        case CMD_COPY_TEX: {
            const CopyTexCmd& ct = buf.copyTex[c.arg];
            SurfaceSetNextCpuRead(ct.cpuRead != 0);
            SurfaceSetNextRepeat(ct.gxFmt == 0x2C);   // GX_CTF_GB8: the game's warp ramps, sampled with GX_REPEAT
            t = CpT();
            CopyTex(buf, ct, i);
            CpAdd(CP_COPY, t);
            SurfaceSetNextRepeat(false);
            SurfaceSetNextCpuRead(false);
            break;
        }
        case CMD_COPY_DISP:
            if (buf.presentAllowed) {
                if (cpuEndMs < 0.0) cpuEndMs = NowMs();
                t = CpT();
                CopyDisp(buf, buf.copyDisp[c.arg], i);
                CpAdd(CP_DISP, t);
            } else {
                EfbEndScene();
                // the picture is not shown, but the clear of its display copy still belongs to the next one
                const CopyDispCmd& cd = buf.copyDisp[c.arg];
                if (cd.clear.enable && !cd.clearElided) EfbSchedulePendingClear(cd.clear, cd.src);
            }
            break;
        case CMD_PRESENT: break;                       // the display copy already queued the picture
        case CMD_SET_TARGET: EfbSetTarget(buf.targets[c.arg]); break;
        case CMD_BUF_UPLOAD:
            t = CpT();
            BufUploadCmd(buf.bufUploads[c.arg]);
            CpAdd(CP_UPLOAD, t); CpAdd(CP_BUFUP, t);
            break;
        case CMD_BUF_FREE: BufFree(c.arg); break;
        case CMD_VARIANT: VariantWarm(buf, buf.variants[c.arg]); break;
        case CMD_PROGRAM: break;
        case CMD_PASS_BEGIN:
            if (c.arg < buf.passes.size()) PassBegin(buf, buf.passes[c.arg], i);
            break;
        default: break;
        }
    }
    if (cpuEndMs < 0.0) cpuEndMs = NowMs();
    DrawSetMaskFull(false);
    PassCloseIfOpen();
    EfbEndScene();
    DrawFrameEnd(const_cast<CmdBuf&>(buf)); // (the glue's own buffer; it is cleared right after)
    CpuRbFlush(); // (readback1: only marked copies; waits for their scenes' notification)
    uint32_t comp, cache, pack, failed;
    ShaderStats(comp, cache, pack, failed);
    g_stats.shaderCompiles = comp;
    g_stats.shaderCreateFails = failed;
    if (g_cpuSplit) PC.ph[CP_WALL] = cpuEndMs - t0;
    PerfFrameEnd(cpuEndMs - t0);
}

const std::vector<uint8_t>& LastDisplayCopy(int& width, int& height) {
    width = height = 0;
    return g_none;
}
void RequestCapture(bool) {}
void SetPresentHook(PresentHook) {}
void SetHudNativeHost(int, int) {}
int PresentPhase() { return 0; }
void SetHudNativeDepth(bool) {}
void SetHudNativeTarget(unsigned, int, int, int, int, bool) {}
void TailFoldCounters(uint64_t out[4]) { for (int i = 0; i < 4; ++i) out[i] = 0; }
void HudNativeCounters(uint64_t out[kHudNativeReasons + 4]) { for (int i = 0; i < kHudNativeReasons + 4; ++i) out[i] = 0; }
const char* HudNativeReasonName(int) { return "?"; }
int PresentCharaAA(unsigned, int, int, int, int, int, int, int, int, float, bool) { return 0; }
void CharaAACounters(uint64_t& a, uint64_t& b, uint64_t& c, uint64_t& d) { a = b = c = d = 0; }
bool PresentEdgeAA(unsigned, int, int, int, int, int, int, int, int, float, bool) { return false; }
void WarmEdgeAA() {}
void EdgeAACounters(uint64_t& a, uint64_t& b, uint64_t& c, uint64_t& d) { a = b = c = d = 0; }
void PresentFastCounters(uint64_t& a, uint64_t& b, uint64_t& c) { a = b = c = 0; }
void UpscaleCounters(uint64_t& a, uint64_t& b, uint64_t& c) { a = b = c = 0; }
void PlayerPassCounters(uint64_t& a, uint64_t& b, uint64_t& c) { a = b = c = 0; }
int PlayerLookText(char* buf, size_t n) { if (n) buf[0] = 0; return 0; }
void QualityRungSize(int& w, int& h, int& samples) {
    if (gxm::G.up) { w = gxm::G.rtW; h = gxm::G.rtH; samples = gxm::MsaaActive(); }
    else { w = h = 0; samples = 1; }
}
void DebugSetQualitySteps(bool, bool) {}
void DebugSetEdgeStep(bool) {}
void SetAnisotropicHook(AnisoHook) {}
void DebugSetAnisotropic(bool, unsigned) {}
void SetSmallPassScale(float) {}
float SmallPassScale() { return 1.0f; }
bool AnisotropicOn() { return gxm::DrawAnisoOn(); }
unsigned DebugLastFrameScenes() { return 0; }
void DebugHsr(uint64_t out[4]) { out[0] = out[1] = out[2] = out[3] = 0; }
void DebugHsrGeo(uint64_t out[8]) { for (int i = 0; i < 8; ++i) out[i] = 0; }
void DebugAtpp(uint64_t out[5]) { out[0] = out[1] = out[2] = out[3] = out[4] = 0; }
unsigned TextureSlots() { return 0; }
void NoteSceneGone() {}
void DebugPxCuts(uint64_t& a, uint64_t& b, uint64_t& c, uint64_t& d, uint64_t& e) { a = b = c = d = e = 0; }
void SetProgressDisplay(unsigned, int, int, ProgressShowHook) {}
bool SetPicture(const uint32_t* rgba, int w, int h) { return gxm::PictureSet(rgba, w, h); }
bool SetBootPicture(const uint32_t* rgba, int w, int h, bool) { return gxm::PictureSet(rgba, w, h); }
bool DrawPicture() { return gxm::PictureDraw(); }
void ReleasePicture() { gxm::PictureRelease(); }
void SetProgressHostDraws(bool) {}
bool PlayStarted() { return false; }
uint32_t PlayStage() { return 0; }
bool PlayScreenLive() { return false; }
void SetWarmBudget(double) {}
unsigned WarmPending() { return gxm::G.up && gxm::WarmWaiting() ? 1u : 0u; }
void WarmIdle() { if (gxm::G.up) gxm::WarmIdleStep(); }
unsigned StageWarmPending() { return 0; }
void SetColorLoadHook(ColorLoadHook) {}
unsigned DebugEfbLoadFroms() { return 0; }
bool StageWarmIdleWanted() { return false; }
void StageWarmIdle() {}
unsigned WarmTotal() { return 0; }
void WarmSliceStats(unsigned& slices, double& worstMs, double& totalMs) { slices = 0; worstMs = totalMs = 0.0; }
void EndWaitCumulative(EndWaitCum& out) { out = EndWaitCum{}; }
void EndWaitTag(uint64_t) {}
void SetProgressPolicy(uint64_t, unsigned) {}
void SetSkipDraws(bool) {}
Stats GetStats() { return g_stats; }

} // namespace backend
} // namespace vgx

// ---------------------------------------------------------------------------------------------------------------------------------- platform C API
extern "C" {
using namespace vgx;

void ml_gxm_config_defaults(MlGxmConfig* c) {
    std::memset(c, 0, sizeof *c);
    c->struct_size = sizeof *c;
    c->display_width = 960; c->display_height = 544;
    c->msaa = 2; c->vsync_interval = 0; c->display_buffers = 3;
    c->compile_shaders = 1;
#ifdef MELEE_VITA_RELEASE
    c->perf_level = -1;      // player build: no GPU scene notifications / [gxm-perf] polling
#endif
}

int ml_gxm_init(const MlGxmConfig* cfg) {
    using namespace gxm;
    if (G.up) return 0;
    if (!cfg) return -2;
    if (!gxm::CoreInit(*cfg)) { Log("[gxm] core init failed"); return -2; }
    const bool haveShaders = gxm::ShaderInit(*cfg);
    gxm::DrawInit();
    gxm::UtilInit();
    if (!gxm::UtilVs() || !gxm::UtilFsCopy() || !gxm::UtilFsPlain() || !gxm::UtilFsColor()) {
        Log("[gxm] utility shaders unavailable (%s)", haveShaders ? "compile failed" : "no shader compiler and no pack entry");
        ml_gxm_shutdown();
        return -3;
    }
    return 0;
}
int ml_gxm_precompile_dump(const char* p, void (*cb)(uint32_t, uint32_t)) { return gxm::G.up ? gxm::ShaderPrecompileDump(p, cb) : -1; }
int ml_gxm_export_pack(const char* p) { return gxm::G.up ? gxm::ShaderExportPack(p) : -1; }
int ml_gxm_is_active(void) { return gxm::G.up ? 1 : 0; }
void ml_gxm_begin_frame(void) {}
void ml_gxm_present(void) { if (gxm::G.up) gxm::DisplayRequeueLast(); }
void ml_gxm_wait_idle(void) { if (gxm::G.up) gxm::WaitIdle(); }
void ml_gxm_set_display_rect(int x, int y, int w, int h) { gxm::G.dispRect[0] = x; gxm::G.dispRect[1] = y; gxm::G.dispRect[2] = w; gxm::G.dispRect[3] = h; }
void ml_gxm_shutdown(void) {
    using namespace gxm;
    if (!G.up) return;
    WaitIdle();
    TexShutdown(); DrawShutdown(); EfbShutdown(); ShaderShutdown(); CoreShutdown();
}
void ml_gxm_wait_counters(MlGxmWait* o) {
    std::memset(o, 0, sizeof *o);
    if (gxm::G.up) gxm::WaitCounters(*o);
}
void ml_gxm_get_info(MlGxmInfo* o) {
    std::memset(o, 0, sizeof *o);
    if (!gxm::G.up) return;
    gxm::CoreInfo(*o);
    gxm::ShaderStats(o->shaders_compiled, o->shaders_from_cache, o->shaders_from_pack, o->shader_compile_failures);
}
}
