// EFB handling: the EFB scene (one render target, MSAA 2x resolved when stored), scene splits at EFB copies, the copy-to-texture pass, the copy to the display
// (letterboxed, bilinear) and the clears that GX attaches to copies.
//
// P6 planning (the picture's command list is complete before it runs, so every decision looks ahead):
//  * depth: a scene force-LOADS depth only when one of its draws reads it and the EFB holds live depth; it force-STORES depth only when one of its draws or
//    its clear writes it and a later scene of the picture (or the next picture, when the display copy does not clear depth) reads it before a whole clear.
//    A scene that touches no depth neither loads nor stores (the buffer's memory keeps its content for a later scene).
//  * swap instead of copy: a whole-EFB 1:1 colour copy whose own clear then covers the whole EFB hands the EFB's colour buffer to the texture and continues
//    in a fresh buffer: no copy pass, no extra scene.
//  * copy targets are drawn without a depth surface (gxm_core.cpp).
//  * colour is always loaded/stored by the tile engine; there is never a colour load skip (retail GXM refuses it with 0x805B0000).
#include "gxm_test_env.h"
#include "gxm_internal.h"
#include "gxm_copy.h"
#include <algorithm>
#include "vgx_cpucopy.h"

extern "C" void gxglue_picture_tag(uint32_t* flags, void** ptr) __attribute__((weak));   // gx_glue.cpp: tag of picture being presented (bit 0: wide)
namespace vgx { namespace gxm {
bool DisplayCanDirectPresent();
void DisplayPresentEfbDirect();
void SceneSetDisplayEligible(bool on);
void SceneSetValidRegion(int xMin, int yMin, int xMax, int yMax);
void SceneClearValidRegion();
Shader* ShaderPeek(bool fragment, uint16_t id);
namespace {
// Agent 2 extension hooks (post-present EdgeAA+CAS sharpen and depth-copy helpers).
PresentPostActiveFn g_postActive = nullptr;
PresentPostDrawFn g_postDraw = nullptr;
DepthCopyFn g_depthCopy = nullptr;

// Isolated offscreen pass state (CMD_PASS_BEGIN -> CopyTex with fromPass): Fountain of Dreams reflection, shadows, etc.
struct PassState {
    bool active = false;       // currently drawing into pass surface
    bool hasSurface = false;   // pass surface still alive for passMore copies
    Surface* surf = nullptr;   // points to either a Tex::surf or &scratch
    Surface scratch;           // owned scratch surface when directTex == 0 && atlasTex == 0
    uint32_t directTex = 0;
    bool directR8 = false;     // directTex is a 1-byte U8_R / U8_RRRR shadow surface
    bool directRgb1 = false;   // directTex is read with alpha 1 (a copy to RGB565)
    uint32_t atlasTex = 0;
    EfbRect rect{};            // pass rect in EFB pixels
    int cellX = 0, cellY = 0, cellW = 0, cellH = 0;
} g_pass;

// CPU RGBA8888 texture upload ring (kFramesInFlight slots) for BootUI/shader-progress pictures and THP/MTH movie overlays.
struct CpuTexRing {
    Mem mem[kFramesInFlight];
    SceGxmTexture tex[kFramesInFlight];
    int w[kFramesInFlight] = {}, h[kFramesInFlight] = {}, stridePx[kFramesInFlight] = {};
    int lastSlot = -1;
    bool Upload(const void* pixels, int width, int height, int strideBytes) {
        if (!pixels || width <= 0 || height <= 0) return false;
        const unsigned slot = FrameSlot() % kFramesInFlight;
        const int alignedW = (width + 7) & ~7;
        const size_t bytes = (static_cast<size_t>(alignedW) * height * 4u + 255u) & ~static_cast<size_t>(255u);
        if (!mem[slot] || mem[slot].size < bytes || w[slot] != width || h[slot] != height || stridePx[slot] != alignedW) {
            if (mem[slot]) MemFreeLater(mem[slot]);
            if (!MemAlloc(POOL_LPDDR, bytes, 256, mem[slot])) return false;
            if (sceGxmTextureInitLinear(&tex[slot], mem[slot].ptr, SCE_GXM_TEXTURE_FORMAT_U8U8U8U8_ABGR, width, height, 0) < 0) {
                MemFreeNow(mem[slot]);
                return false;
            }
            w[slot] = width; h[slot] = height; stridePx[slot] = alignedW;
        }
        const int srcStride = strideBytes > 0 ? strideBytes : width * 4;
        if (alignedW == width && srcStride == width * 4) {
            WriteCombineCopy(mem[slot].ptr, pixels, static_cast<size_t>(width) * height * 4u);
        } else {
            const uint8_t* src = static_cast<const uint8_t*>(pixels);
            uint8_t* dst = static_cast<uint8_t*>(mem[slot].ptr);
            const size_t rowBytes = static_cast<size_t>(width) * 4u;
            const size_t dstStride = static_cast<size_t>(alignedW) * 4u;
            for (int y = 0; y < height; ++y)
                WriteCombineCopy(dst + y * dstStride, src + y * srcStride, rowBytes);
        }
        lastSlot = static_cast<int>(slot);
        return true;
    }
    const SceGxmTexture* CurrentTex(int& outW, int& outH) const {
        if (lastSlot < 0 || !mem[lastSlot]) return nullptr;
        outW = w[lastSlot]; outH = h[lastSlot];
        return &tex[lastSlot];
    }
    void Release() {
        for (unsigned i = 0; i < kFramesInFlight; ++i) {
            if (mem[i]) MemFreeLater(mem[i]);
            w[i] = h[i] = stridePx[i] = 0;
        }
        lastSlot = -1;
    }
};
CpuTexRing g_picRing;
CpuTexRing g_videoRing;
int g_directDispMode = -1;
bool DirectDispOn() {
    if (g_directDispMode < 0) {
        g_directDispMode = 1;
        if (const char* e = ML_TEST_ENV("GXM_DIRECT_DISP")) g_directDispMode = std::atoi(e) != 0 ? 1 : 0;
    }
    return g_directDispMode != 0;
}
const CmdBuf* g_buf = nullptr;
const PlanCmd* g_cmds = nullptr;
size_t g_n = 0;

bool g_open = false;          // an EFB scene is open
bool g_failed = false;        // sceGxmBeginScene refused: draws are dropped until the next attempt
bool g_hasContent = false;    // the EFB has held a picture (false only before the first scene: it then starts black, depth far)
bool g_depthLive = false;     // the EFB's depth memory holds depth a later scene may read
bool g_sceneWrites = false, g_sceneStores = false;
bool g_pendingClear = false;
ClearSpec g_clear;
EfbRect g_clearRect;
bool g_pendingClear2 = false; // clear forwarding: the copy's own clear, drawn after the forwarded whole one when their values differ
ClearSpec g_clear2;
EfbRect g_clearRect2;
size_t g_fwdAt = static_cast<size_t>(-1);   // the open scene's clear is forwarded: plan index of the copy that ends it (see ForwardCopy)
ClearSpec g_fwdClear;
size_t g_flatAt = static_cast<size_t>(-1);  // the open scene leaves the depth its clear made: plan index of the copy that ends it (see FlatDepth)
float g_flatZ = 1.f;
size_t g_batchFirst = 1, g_batchLast = 0;     // plan indices whose copies the scene of the first one has already made
bool g_warnedDepth = false, g_warnedAtlas = false;
int g_swapMode = -1;          // 1 on, 0 off

bool WholeEfb(const EfbRect& r) { return r.x <= 0 && r.y <= 0 && r.w >= EfbW() && r.h >= EfbH(); }
bool ClearsDepthWhole(const ClearSpec& c, bool elided, const EfbRect& r) { return c.enable && !elided && c.depth && WholeEfb(r); }

// a copy that really ends the EFB scene (a pass over the EFB into a texture; includes depth copies when a depth-copy hook is installed)
bool Splits(const CopyTexCmd& c) { return !c.skip && (!c.depth || g_depthCopy != nullptr) && !c.fromPass && !c.srcTex && !c.dstTexW && c.dstW && c.dstH; }

struct SceneUse {
    bool reads = false, writes = false;
    bool hasRect = false;
    int x0 = 0, y0 = 0, x1 = -1, y1 = -1;
};
// What the scene that starts at plan index `idx` does to depth and its union scissor/clear bounding box in RT pixels.
SceneUse ScanScene(size_t idx) {
    SceneUse u;
    const int ew = EfbW(), eh = EfbH();
    const float sx = ew > 0 ? static_cast<float>(G.rtW) / static_cast<float>(ew) : 0.f;
    const float sy = eh > 0 ? static_cast<float>(G.rtH) / static_cast<float>(eh) : 0.f;
    auto addRect = [&](int rx, int ry, int rw, int rh) {
        if (rw <= 0 || rh <= 0 || ew <= 0 || eh <= 0 || G.rtW <= 0 || G.rtH <= 0) return;
        const int a0 = std::max(0, static_cast<int>(rx * sx));
        const int b0 = std::max(0, static_cast<int>(ry * sy));
        const int a1 = std::min(G.rtW - 1, static_cast<int>((rx + rw) * sx + 0.5f));
        const int b1 = std::min(G.rtH - 1, static_cast<int>((ry + rh) * sy + 0.5f));
        if (a1 < a0 || b1 < b0) return;
        if (!u.hasRect) { u.x0 = a0; u.y0 = b0; u.x1 = a1; u.y1 = b1; u.hasRect = true; }
        else { u.x0 = std::min(u.x0, a0); u.y0 = std::min(u.y0, b0); u.x1 = std::max(u.x1, a1); u.y1 = std::max(u.y1, b1); }
    };
    if (g_pendingClear && (g_clear.color || g_clear.alpha || g_clear.depth)) {
        if (g_clearRect.w <= 0 || g_clearRect.h <= 0) addRect(0, 0, ew, eh);
        else addRect(g_clearRect.x, g_clearRect.y, g_clearRect.w, g_clearRect.h);
    }
    for (size_t i = idx; i < g_n; ++i) {
        const PlanCmd& p = g_cmds[i];
        if (p.type == CMD_DRAW) {
            const RenderState& rs = g_buf->draws[p.arg].rs;
            addRect(rs.scX, rs.scY, rs.scW, rs.scH);
            if (!rs.depthTest) continue;
            if (rs.depthFunc == CMP_ALWAYS && !rs.depthWrite) continue;
            u.reads = true;
            if (rs.depthWrite) u.writes = true;
        } else if (p.type == CMD_COPY_TEX) {
            const CopyTexCmd& c = g_buf->copyTex[p.arg];
            if (Splits(c)) break;
            if (c.clear.enable && !c.clearElided) {
                if (c.clear.color || c.clear.alpha || c.clear.depth) {
                    if (c.src.w <= 0 || c.src.h <= 0) addRect(0, 0, ew, eh);
                    else addRect(c.src.x, c.src.y, c.src.w, c.src.h);
                }
                if (c.clear.depth) { u.writes = true; if (!WholeEfb(c.src)) u.reads = true; }   // an in-scene clear (a copy that only clears)
            }
        } else if (p.type == CMD_COPY_DISP || p.type == CMD_SET_TARGET || p.type == CMD_PASS_BEGIN) break;
    }
    return u;
}

// Does this draw overwrite the whole EFB's colour (needAlpha: and alpha), whatever was there?
bool CoversWholeEfb(const DrawRec& d, bool needAlpha) {
    const int ew = EfbW(), eh = EfbH();
    const RenderState& rs = d.rs;
    if (!(d.cover || d.coverCull) || d.idxCount == 0 || d.stOp) return false;      // (coverCull: a rectangle whose cull mode keeps it)
    if (rs.blend || !rs.colorWrite || (needAlpha && !rs.alphaWrite)) return false;
    if (rs.depthTest && rs.depthFunc != CMP_ALWAYS) return false;
    if (!needAlpha && rs.depthTest && rs.depthWrite) return false;
    if (d.exX > 0 || d.exY > 0 || d.exX + d.exW < ew || d.exY + d.exH < eh) return false;
    if (rs.scX > 0 || rs.scY > 0 || rs.scX + rs.scW < ew || rs.scY + rs.scH < eh) return false;
    const Shader* fs = ShaderPeek(true, d.fsId);
    const Shader* vs = ShaderPeek(false, d.vsId);
    return fs && vs && !fs->failed && !vs->failed && !fs->hasDiscard;
}
// Does the next EFB-touching command after `cmdIndex` completely overwrite the whole EFB colour before anything reads it?
bool NextDrawCoversWholeEfb(size_t cmdIndex, bool needAlpha = true) {
    if (!g_buf || !g_cmds) return false;
    for (size_t i = cmdIndex + 1; i < g_n; ++i) {
        const PlanCmd& p = g_cmds[i];
        if (p.type == CMD_DRAW) return CoversWholeEfb(g_buf->draws[p.arg], needAlpha);
        if (p.type == CMD_COPY_TEX) {
            const CopyTexCmd& ct = g_buf->copyTex[p.arg];
            if (Splits(ct) && !ct.fill) return false;
            return ct.clear.enable && !ct.clearElided && ct.clear.color && ct.clear.alpha && WholeEfb(ct.src);
        }
        if (p.type == CMD_COPY_DISP || p.type == CMD_PRESENT || p.type == CMD_SET_TARGET || p.type == CMD_PASS_BEGIN) return false;
    }
    return false;
}

// Clear forwarding (GXM_CLEARFWD=0 off). The game's shadow map: the picture starts with a whole clear, the shadow is drawn into a corner of the EFB, copied to
// a texture, the copy clears that corner, and the 3D scene follows. Nothing of the first scene is left but the clear, so the second scene can begin with that
// whole clear again: no depth store and load (4 MB each at 2x), no colour load, and the first scene only runs the corner's tiles.
// Returns the plan index of the copy that ends the scene starting at `idx` when all of that holds, else size_t(-1).
size_t ForwardCopy(size_t idx) {
    static const bool on = [] { const char* e = ML_TEST_ENV("GXM_CLEARFWD"); return !e || std::atoi(e) != 0; }();
    constexpr size_t kNo = static_cast<size_t>(-1);
    if (!on || !g_pendingClear || !(g_clear.color && g_clear.depth) || !WholeEfb(g_clearRect)) return kNo;
    bool coverAfter = false, coverAlpha = false;       // a draw of the scene filled the whole EFB: the next scene must begin with one that does too
    size_t j = idx;
    for (; j < g_n; ++j) {
        const PlanCmd& p = g_cmds[j];
        if (p.type == CMD_COPY_TEX) break;
        if (p.type == CMD_COPY_DISP || p.type == CMD_SET_TARGET || p.type == CMD_PASS_BEGIN) return kNo;
    }
    if (j >= g_n) return kNo;
    const CopyTexCmd& c = g_buf->copyTex[g_cmds[j].arg];
    // What the scene leaves inside the copied rectangle must be wiped by the copy's clear, plane by plane, where the scene wrote the plane at all. (The shadow
    // map is drawn without depth, and its copy then clears none: asking for a depth clear kept this from ever happening on the console.)
    if (c.depth || !Splits(c) || !c.clear.enable || c.clearElided || !c.clear.color || (c.clear.alpha && !g_clear.alpha)) return kNo;
    if (c.src.w <= 0 || c.src.h <= 0 || c.src.x < 0 || c.src.y < 0 || WholeEfb(c.src)) return kNo;
    // a second small copy right after a forwarded one (m434: 200x200, then 320x240): this copy's clear must also cover what the earlier one's left
    if (g_pendingClear2 && ((g_clear2.color && !c.clear.color) || (g_clear2.alpha && !c.clear.alpha) || (g_clear2.depth && !c.clear.depth) ||
                            g_clearRect2.x < c.src.x || g_clearRect2.y < c.src.y || g_clearRect2.x + g_clearRect2.w > c.src.x + c.src.w ||
                            g_clearRect2.y + g_clearRect2.h > c.src.y + c.src.h)) return kNo;
    for (size_t i = idx; i < j; ++i) {
        if (g_cmds[i].type != CMD_DRAW) continue;
        const DrawRec& d = g_buf->draws[g_cmds[i].arg];
        if (d.exW <= 0 || d.exH <= 0) continue;
        if ((d.rs.alphaWrite && !c.clear.alpha) || (d.rs.depthTest && d.rs.depthWrite && !c.clear.depth)) return kNo;
        if (d.exX < c.src.x || d.exY < c.src.y || d.exX + d.exW > c.src.x + c.src.w || d.exY + d.exH > c.src.y + c.src.h) {
            // several views, a shadow map each (m506: four): the game fills the EFB with a colour after each map, before the next one
            if (!CoversWholeEfb(d, false)) return kNo;
            coverAfter = true; coverAlpha = coverAlpha || d.rs.alphaWrite;
        }
    }
    if (coverAfter && !NextDrawCoversWholeEfb(j, coverAlpha)) return kNo;
    return j;
}

// A scene that starts with a whole depth clear and in which nothing else writes depth (shadow maps, ramps drawn into a corner: m439, m455) leaves one value everywhere: the next
// scene makes it again by a clear, instead of this one storing 4 MB and the next one loading them. Returns the plan index of the copy that ends the scene, else size_t(-1).
// GXM_FLATZ=0 turns it off (test builds).
size_t FlatDepth(size_t idx) {
    static const bool on = [] { const char* e = ML_TEST_ENV("GXM_FLATZ"); return !e || std::atoi(e) != 0; }();
    constexpr size_t kNo = static_cast<size_t>(-1);
    if (!on || !g_pendingClear || !g_clear.depth || !WholeEfb(g_clearRect) || (g_pendingClear2 && g_clear2.depth && g_clear2.z != g_clear.z)) return kNo;
    for (size_t i = idx; i < g_n; ++i) {
        const PlanCmd& p = g_cmds[i];
        if (p.type == CMD_DRAW) {
            const RenderState& rs = g_buf->draws[p.arg].rs;
            if (rs.depthTest && rs.depthWrite) return kNo;
        } else if (p.type == CMD_COPY_TEX) {
            const CopyTexCmd& c = g_buf->copyTex[p.arg];
            if (c.depth && g_depthCopy != nullptr) return kNo;
            if (Splits(c)) return i;
            if (c.clear.enable && !c.clearElided && c.clear.depth && c.clear.z != g_clear.z) return kNo;
        } else if (p.type == CMD_COPY_DISP || p.type == CMD_SET_TARGET || p.type == CMD_PASS_BEGIN) return kNo;
    }
    return kNo;
}

// Does the scene starting at `idx` run straight to CMD_COPY_DISP (with present allowed)?
bool SceneEndsAtPresent(size_t idx) {
    if (!g_buf || !g_buf->presentAllowed) return false;
    for (size_t i = idx; i < g_n; ++i) {
        const PlanCmd& p = g_cmds[i];
        if (p.type == CMD_COPY_TEX && Splits(g_buf->copyTex[p.arg])) return false;
        if (p.type == CMD_SET_TARGET || p.type == CMD_PASS_BEGIN) return false;
        if (p.type == CMD_COPY_DISP) return true;
    }
    return false;
}

// Is this the game's own depth clear, a rectangle over the whole picture that writes depth with ALWAYS (m411, m423 after their small views)? Then no depth from before is
// left. Up to 8 lines at the edges count as covered (m423's rectangle leaves 4): the depth there starts as far, which is what the picture's clear had put there.
// GXM_ZKILL=0 turns it off (test builds).
bool KillsDepth(const DrawRec& d) {
    static const bool on = [] { const char* e = ML_TEST_ENV("GXM_ZKILL"); return !e || std::atoi(e) != 0; }();
    constexpr int kEdge = 8;
    const RenderState& rs = d.rs;
    if (!on || !(d.depthMark & 4) || d.stOp || !rs.depthTest || rs.depthFunc != CMP_ALWAYS || !rs.depthWrite) return false;
    if (d.exX > kEdge || d.exY > kEdge || d.exX + d.exW < EfbW() - kEdge || d.exY + d.exH < EfbH() - kEdge) return false;
    const Shader* fs = ShaderPeek(true, d.fsId);
    const Shader* vs = ShaderPeek(false, d.vsId);
    return fs && vs && !fs->failed && !vs->failed && !fs->hasDiscard;
}

// Does anything after the scene that starts at `idx` read the depth it leaves?
bool DepthStoreNeeded(size_t idx) {
    size_t i = idx;
    for (;;) {
        for (; i < g_n; ++i) {                                  // the scene's end
            const PlanCmd& p = g_cmds[i];
            if (p.type == CMD_COPY_TEX && Splits(g_buf->copyTex[p.arg])) break;
            if (p.type == CMD_COPY_DISP || p.type == CMD_SET_TARGET || p.type == CMD_PASS_BEGIN) break;
        }
        if (i >= g_n) return true;                              // the list ends inside the picture: the next list continues it
        const PlanCmd& p = g_cmds[i];
        if (p.type == CMD_PASS_BEGIN) return true;              // EFB pauses for an offscreen pass: keep depth live across it
        if (p.type == CMD_SET_TARGET) return false;             // the EFB is re-made
        if (p.type == CMD_COPY_DISP) {
            if (!g_buf->presentAllowed) return true;
            const CopyDispCmd& d = g_buf->copyDisp[p.arg];
            return !ClearsDepthWhole(d.clear, d.clearElided, d.src);   // the next picture starts clean when the display copy clears depth
        }
        const CopyTexCmd& c = g_buf->copyTex[p.arg];
        if (c.depth && g_depthCopy != nullptr) return true;     // depth-copy hook reads stored EFB depth
        if (ClearsDepthWhole(c.clear, c.clearElided, c.src)) return false;
        for (++i; i < g_n; ++i) {                               // the next scene: does it read depth before a whole clear?
            const PlanCmd& q = g_cmds[i];
            if (q.type == CMD_DRAW) {
                const RenderState& rs = g_buf->draws[q.arg].rs;
                if (KillsDepth(g_buf->draws[q.arg])) return false;
                if (rs.depthTest && !(rs.depthFunc == CMP_ALWAYS && !rs.depthWrite)) return true;
            } else if (q.type == CMD_COPY_TEX) {
                const CopyTexCmd& d = g_buf->copyTex[q.arg];
                if (d.depth && g_depthCopy != nullptr && !d.skip && d.dstW && d.dstH) return true;
                if (Splits(d)) break;
                if (ClearsDepthWhole(d.clear, d.clearElided, d.src)) return false;
            } else if (q.type == CMD_COPY_DISP || q.type == CMD_SET_TARGET || q.type == CMD_PASS_BEGIN) break;
        }
    }
}

void DrawClear(const ClearSpec& g_clear, const EfbRect& g_clearRect) {
    if (!(g_clear.color || g_clear.alpha || g_clear.depth)) return;
    const float sx = static_cast<float>(G.rtW) / EfbW(), sy = static_cast<float>(G.rtH) / EfbH();
    UtilQuad q;
    q.vs = UtilVs(); q.fs = UtilFsColor();
    q.tw = G.rtW; q.th = G.rtH;
    EfbRect r = g_clearRect;
    if (r.w <= 0 || r.h <= 0) r = EfbRect{0, 0, static_cast<int16_t>(EfbW()), static_cast<int16_t>(EfbH())};
    q.x0 = r.x * sx; q.y0 = r.y * sy; q.x1 = (r.x + r.w) * sx; q.y1 = (r.y + r.h) * sy;
    q.z = g_clear.depth ? g_clear.z : 0.f;
    std::memcpy(q.fsU[0], g_clear.rgba, 16);
    q.fsUCount = 1;
    q.msaa = true;
    q.colorMask = g_clear.color; q.alphaMask = g_clear.alpha;
    // test builds: GXM_PROBE_CLEAR=1 clears every picture to magenta (magenta on screen = scenes and the display work, the draws do not)
    static const bool probe = [] { const char* e = ML_TEST_ENV("GXM_PROBE_CLEAR"); return e && std::atoi(e) != 0; }();
    if (probe) { q.fsU[0][0] = 1.f; q.fsU[0][1] = 0.f; q.fsU[0][2] = 1.f; q.colorMask = q.alphaMask = true; }
    q.depthAlways = true; q.depthWrite = g_clear.depth;
    DrawUtilQuad(q);
}

void ApplyPendingClear() {
    if (!g_pendingClear) return;
    g_pendingClear = false;
    DrawClear(g_clear, g_clearRect);
    if (g_pendingClear2) { g_pendingClear2 = false; DrawClear(g_clear2, g_clearRect2); }
}

// a clear that GX attaches to a copy: pending until the next scene opens, or drawn at once when a scene is open (a copy that only clears)
// `cmdIndex`: the plan index of the command the clear belongs to when that command only clears (kNoCmd otherwise)
constexpr size_t kNoCmd = ~static_cast<size_t>(0);
void ScheduleClear(const ClearSpec& c, const EfbRect& r, size_t cmdIndex = kNoCmd) {
    if (!c.enable) return;
    if (g_pendingClear && !g_open) {                    // two clears with nothing drawn between them: the later one must not make the earlier one disappear
        const bool sameArea = (WholeEfb(r) && WholeEfb(g_clearRect)) || (r.x == g_clearRect.x && r.y == g_clearRect.y && r.w == g_clearRect.w && r.h == g_clearRect.h);
        const bool covers = sameArea || WholeEfb(r);
        const bool allChannels = (c.color || !g_clear.color) && (c.alpha || !g_clear.alpha) && (c.depth || !g_clear.depth);
        if (covers && allChannels) {}                   // nothing of the earlier one is left
        else if (sameArea && !g_pendingClear2) {        // one quad does both: each channel from the later clear that has it
            if (c.color) { std::memcpy(g_clear.rgba, c.rgba, 12); g_clear.color = true; }
            if (c.alpha) { g_clear.rgba[3] = c.rgba[3]; g_clear.alpha = true; }
            if (c.depth) { g_clear.z = c.z; g_clear.depth = true; }
            return;
        } else if (cmdIndex != kNoCmd && g_buf) EfbBeginIfNeeded(*g_buf, cmdIndex);      // draws the earlier one; this one follows in the open scene
    }
    g_pendingClear = true; g_clear = c; g_clearRect = r;
    g_pendingClear2 = false;
    if (g_open) ApplyPendingClear();                    // (ScanScene counted this clear's depth write when it planned the scene)
}

// The copy at the end of a scene whose clear is forwarded: the next scene starts with that whole clear, then the copy's own where its values differ.
void ScheduleForwarded(const CopyTexCmd& c) {
    g_pendingClear = true; g_clear = g_fwdClear;
    g_clearRect = EfbRect{0, 0, static_cast<int16_t>(EfbW()), static_cast<int16_t>(EfbH())};
    g_pendingClear2 = std::memcmp(c.clear.rgba, g_fwdClear.rgba, sizeof c.clear.rgba) != 0 || (c.clear.depth && c.clear.z != g_fwdClear.z);
    g_clear2 = c.clear; g_clearRect2 = c.src;
}

// The copy at the end of a scene of one depth (FlatDepth): the next scene starts with that depth, then the copy's own clear.
void ScheduleFlat(const CopyTexCmd& c) {
    const bool own = c.clear.enable && !c.clearElided;
    if (own && c.clear.depth && WholeEfb(c.src)) { ScheduleClear(c.clear, c.src); return; }
    ClearSpec z;
    z.enable = true; z.color = z.alpha = false; z.depth = true; z.z = g_flatZ;
    g_pendingClear = true; g_clear = z;
    g_clearRect = EfbRect{0, 0, static_cast<int16_t>(EfbW()), static_cast<int16_t>(EfbH())};
    g_pendingClear2 = own; g_clear2 = c.clear; g_clearRect2 = c.src;
}

bool SwapOn() {
    if (g_swapMode < 0) {
        g_swapMode = G.cfg.disable_swap ? 0 : 1;
        if (const char* e = ML_TEST_ENV("GXM_SWAP")) g_swapMode = std::atoi(e) != 0 ? 1 : 0;
    }
    return g_swapMode != 0;
}
bool CopyFullRes() {          // GXM_COPY_FULLRES=0: EFB copy textures at the guest's size (the older picture)
    static const bool on = [] {
        const char* e = std::getenv("GXM_COPY_FULLRES");
        return !e || std::atoi(e) != 0;
    }();
    return on;
}
bool Identity(const CopyTexCmd& c) {
    for (int i = 0; i < 4; ++i) {
        if (c.add[i] != 0.f) return false;
        for (int j = 0; j < 4; ++j) if (c.mat[i][j] != (i == j ? 1.f : 0.f)) return false;
    }
    return true;
}
// 1-byte red-replicated copy (GX_CTF_R4 = 0x20, GX_CTF_R8 = 0x28): out = (R, R, R, R).
// Matches SCE_GXM_COLOR_FORMAT_U8_R rendered directly and sampled as SCE_GXM_TEXTURE_FORMAT_U8_RRRR.
bool IsRrrr(const CopyTexCmd& c) {
    if (c.gxFmt != 0x20 && c.gxFmt != 0x28) return false;
    for (int r = 0; r < 4; ++r) {
        if (c.add[r] != 0.f || c.mat[r][0] != 1.f) return false;
        for (int k = 1; k < 4; ++k)
            if (c.mat[r][k] != 0.f) return false;
    }
    return true;
}
// The picture as it is with alpha 1: what a copy to GX_TF_RGB565 gives. A texture drawn into directly reads the same through X8U8U8U8_1BGR.
bool IsRgb1(const CopyTexCmd& c) {
    for (int i = 0; i < 4; ++i) {
        if (c.add[i] != (i == 3 ? 1.f : 0.f)) return false;
        for (int j = 0; j < 4; ++j) if (c.mat[i][j] != (i == j && i < 3 ? 1.f : 0.f)) return false;
    }
    return true;
}
// The copy that ends the isolated pass beginning at cmdIndex, when it is the only one, takes the whole pass one to one, and nothing in between reads, replaces
// or frees its texture; nullptr otherwise.
const CopyTexCmd* OnlyCopyOfPass(const CmdBuf& buf, const PassCmd& ps, size_t cmdIndex, size_t& at) {
    if (ps.directTex != 0 || ps.atlasTex != 0 || !g_cmds) return nullptr;
    size_t j = cmdIndex + 1;
    for (; j < g_n; ++j) {
        const uint8_t ty = g_cmds[j].type;
        if (ty == CMD_COPY_TEX) break;
        if (ty == CMD_PASS_BEGIN || ty == CMD_COPY_DISP || ty == CMD_SET_TARGET || ty == CMD_PRESENT) return nullptr;
    }
    if (j >= g_n) return nullptr;
    const CopyTexCmd& c = buf.copyTex[g_cmds[j].arg];
    if (!c.fromPass || c.passMore || c.skip || c.depth || c.fill || c.soft || c.cpuRead || c.srcTex || c.dstTexW || c.texId == 0) return nullptr;
    if (c.dstW != ps.rect.w || c.dstH != ps.rect.h) return nullptr;
    if (c.src.x != ps.rect.x || c.src.y != ps.rect.y || c.src.w != ps.rect.w || c.src.h != ps.rect.h) return nullptr;
    for (size_t i = cmdIndex + 1; i < j; ++i) {
        const uint8_t ty = g_cmds[i].type;
        if (ty == CMD_TEX_FREE && g_cmds[i].arg == c.texId) return nullptr;
        if (ty == CMD_TEX_UPLOAD && buf.uploads[g_cmds[i].arg].texId == c.texId) return nullptr;
        if (ty != CMD_DRAW) continue;
        const DrawRec& d = buf.draws[g_cmds[i].arg];
        for (int u = 0; u < 8; ++u)
            if ((d.texMask & (1u << u)) && d.tex[u].texId == c.texId) return nullptr;
    }
    at = j;
    return &c;
}
// A pass copied to RGB565 (Fountain of Dreams' reflection) is drawn straight into the copy's texture, which then reads as alpha 1: the same pixels
// without the copy's scene (0.54 to 0.69 ms of GPU time there). GXM_PASS_RGB1=0 (test builds): through the copy, as before.
uint32_t FindDirectRgb1Tex(const CmdBuf& buf, const PassCmd& ps, size_t cmdIndex) {
    static const bool on = [] { const char* e = ML_TEST_ENV("GXM_PASS_RGB1"); return !e || std::atoi(e) != 0; }();
    size_t at = 0;
    const CopyTexCmd* c = on && CopyFullRes() ? OnlyCopyOfPass(buf, ps, cmdIndex, at) : nullptr;
    return c && IsRgb1(*c) ? c->texId : 0;
}
// Direct 1-byte shadow pass (GXM_SHADOW_R8, default 1): when an isolated offscreen pass ends with a single 1:1
// GX_CTF_R4/R8 (R,R,R,R) copy and none of its draws sample the destination texture or rely on destination RGBA
// channels (dstAlphaZero or DST_ALPHA/DST_COLOR blend factors), render straight into a U8_R / U8_RRRR target
// and elide the copy scene altogether (1/4 CDRAM + zero copy pass).
uint32_t FindDirectR8Tex(const CmdBuf& buf, const PassCmd& ps, size_t cmdIndex) {
    static const bool on = [] {
        const char* e = ML_TEST_ENV("GXM_SHADOW_R8");
        return !e || std::atoi(e) != 0;
    }();
    if (!on || !SurfaceR8Supported()) return 0;
    size_t j = 0;
    const CopyTexCmd* const only = OnlyCopyOfPass(buf, ps, cmdIndex, j);
    if (!only || !IsRrrr(*only)) return 0;
    const CopyTexCmd& c = *only;
    auto usesDst = [](uint8_t f) {
        return f == BF_DST_ALPHA || f == BF_INV_DST_ALPHA || f == BF_DST_COLOR || f == BF_INV_DST_COLOR;
    };
    for (size_t i = cmdIndex + 1; i < j; ++i) {
        if (g_cmds[i].type != CMD_DRAW) continue;
        const DrawRec& d = buf.draws[g_cmds[i].arg];
        if (d.rs.dstAlphaZero != 0) return 0;
        if (d.rs.blend && (usesDst(d.rs.blendSrc) || usesDst(d.rs.blendDst))) return 0;
    }
    return c.texId;
}
// the EFB's colour buffer can stand for this copy's texture: the whole picture, unconverted, one to one, and either the copy's own clear
// wipes the whole EFB colour or the very next draw before any colour-reading draw/copy is a full-screen opaque cover draw.
bool CanSwap(const CopyTexCmd& c, size_t cmdIndex) {
    if (!SwapOn() || c.fill || c.cpuRead || c.dstW != c.src.w || c.dstH != c.src.h || !WholeEfb(c.src)) return false;
    if (!Identity(c)) return false;
    if (c.clear.enable && !c.clearElided && c.clear.color && c.clear.alpha) return true;
    return NextDrawCoversWholeEfb(cmdIndex);
}
} // namespace

// readback1 (port_gx_cpu_copy): the EFB copies the game's CPU reads. The copy's own scene ends with a notification word; after the picture's scenes are submitted the
// render thread waits for that word (the GPU runs scenes in order: no sceGxmFinish, no wait on the frames behind it), reads the copy's surface (CDRAM, A8B8G8R8
// linear = R,G,B,A bytes, row 0 = the picture's top), encodes it in the copy's GX format (vgx_cpucopy.h) into the guest buffer. Only marked copies pay.
// Cost note: the surface is CDRAM (uncached for the CPU, ~tens of MB/s): the marked copies of m505 are 56x60 / 80x68 RGB5A3, ~25 KB each.
namespace {
struct CpuRb { const uint8_t* ptr; int stride, w, h; uint32_t dest, fmt; volatile uint32_t* word; uint32_t value; };
std::vector<CpuRb> g_rb;
uint32_t g_rbSeq = 0;
bool CpuRbOn() {
    static int on = -1;
    if (on < 0) { on = sizeof(void*) == 4 ? 1 : 0; if (const char* e = ML_TEST_ENV("GXV_CPUCOPY")) on = on && std::atoi(e) != 0; }
    return on != 0;
}
// true: the open scene (the copy's) was ended here with a notification
bool CpuRbEndScene(const CopyTexCmd& c, const Tex& t) {
    vgx::cpucopy::Fmt f;
    if (!c.cpuRead || !CpuRbOn() || !t.surf || !t.surf->mem.ptr || !vgx::cpucopy::FmtInfo(c.gxFmt, f)) return false;
    for (size_t i = 0; i < g_rb.size(); ++i)
        if (g_rb[i].dest == c.gxDest) { g_rb.erase(g_rb.begin() + static_cast<long>(i)); break; }   // (copied again before the picture ended: the last one is what the buffer holds)
    if (g_rb.size() >= 64) return false;
    volatile uint32_t* w = ReadbackWord(g_rbSeq & 63u);
    const uint32_t value = ++g_rbSeq ? g_rbSeq : ++g_rbSeq;
    if (!SceneEndNotify(w, value)) return false;
    g_rb.push_back(CpuRb{static_cast<const uint8_t*>(t.surf->mem.ptr), t.surf->stride, t.surf->w, t.surf->h, c.gxDest, c.gxFmt, w, value});
    return true;
}
} // namespace

void CpuRbFlush() {
    if (g_rb.empty()) return;
    // readback2: this is the mid-picture stall of a port_gx_cpu_sync (the front end ended the buffer at the marked copy). Log: "[gxm] cpu read-back #n: k copies, wait x ms, read y ms".
    const double tStart = NowMs();
    double waitMs = 0;
    const size_t nCopies = g_rb.size();
    static std::vector<uint8_t> rgba, enc;
    for (const CpuRb& r : g_rb) {
        WaitNotificationIrq(r.word, r.value, "readback");
        if (waitMs == 0) waitMs = NowMs() - tStart;
        rgba.resize(static_cast<size_t>(r.w) * r.h * 4);
        for (int y = 0; y < r.h; ++y) std::memcpy(rgba.data() + static_cast<size_t>(y) * r.w * 4, r.ptr + static_cast<size_t>(y) * r.stride * 4, static_cast<size_t>(r.w) * 4);
        enc.assign(vgx::cpucopy::BufferSize(r.fmt, r.w, r.h), 0);
        if (vgx::cpucopy::Encode(r.fmt, rgba.data(), r.w, r.h, r.w, r.h, false, enc.data()))
            std::memcpy(reinterpret_cast<void*>(static_cast<uintptr_t>(r.dest)), enc.data(), enc.size());
    }
    g_rb.clear();
    static uint32_t n = 0;
    ++n;
    if (n <= 5 || (n % 600) == 0) Log("[gxm] cpu read-back #%u: %u copies, wait %.2f ms, read+encode %.2f ms", n, static_cast<unsigned>(nCopies), waitMs, NowMs() - tStart - waitMs);
}

bool EfbHasPendingClear() { return g_pendingClear; }

void EfbSetPlan(const CmdBuf& buf, const PlanCmd* cmds, size_t n) { g_buf = &buf; g_cmds = cmds; g_n = n; g_batchFirst = 1; g_batchLast = 0; }

void EfbSchedulePendingClear(const ClearSpec& c, const EfbRect& r) { ScheduleClear(c, r); }

void SetPresentPostHooks(PresentPostActiveFn activeFn, PresentPostDrawFn drawFn) {
    g_postActive = activeFn;
    g_postDraw = drawFn;
}
void SetDepthCopyHook(DepthCopyFn fn) { g_depthCopy = fn; }

bool PassActive() { return g_pass.active; }

static float PassScaleFactor(int rw, int rh) {
    // Honour Melee's GXV_REFLECT_SCALE_X100 (default 400 for tiny reflection passes like FoD 80x60) and GXV_SMALLPASS_SCALE_X100.
    static const float reflectMul = [] {
        const char* e = std::getenv("GXV_REFLECT_SCALE_X100");
        const int v = (e && *e) ? std::atoi(e) : 400;
        return std::clamp(v, 100, 800) / 100.0f;
    }();
    static const float smallMul = [] {
        const char* e = std::getenv("GXV_SMALLPASS_SCALE_X100");
        const int v = (e && *e) ? std::atoi(e) : 100;
        return std::clamp(v, 100, 400) / 100.0f;
    }();
    if (rw <= 160 && rh <= 120) return reflectMul;
    if (rw <= 320 && rh <= 240) return smallMul;
    return 1.0f;
}

void PassBegin(const CmdBuf& buf, const PassCmd& ps, size_t cmdIndex) {
    PassCloseIfOpen();
    EfbEndScene();
    const int ew = std::max(1, EfbW()), eh = std::max(1, EfbH());
    const float baseSx = static_cast<float>(G.rtW) / static_cast<float>(ew);
    const float baseSy = static_cast<float>(G.rtH) / static_cast<float>(eh);
    const int rx = ps.rect.x, ry = ps.rect.y;
    const int rw = std::max<int>(1, ps.rect.w), rh = std::max<int>(1, ps.rect.h);
    Surface* surf = nullptr;
    uint32_t directTex = ps.directTex;
    bool directR8 = false, directRgb1 = false;
    int targetW = 0, targetH = 0;
    int cellX = 0, cellY = 0, cellW = 0, cellH = 0;
    int clearX0 = 0, clearY0 = 0, clearX1 = 0, clearY1 = 0;
    if (ps.atlasTex != 0 && ps.atlasW > 0 && ps.atlasH > 0) {
        targetW = std::clamp<int>(ps.atlasW, 8, 1024);
        targetH = std::clamp<int>(ps.atlasH, 8, 1024);
        Tex* t = TexCreateTarget(ps.atlasTex, targetW, targetH);
        if (!t || !t->surf) return;
        surf = t->surf;
        const float asx = static_cast<float>(targetW) / static_cast<float>(ps.atlasW);
        const float asy = static_cast<float>(targetH) / static_cast<float>(ps.atlasH);
        cellX = static_cast<int>(ps.atlasX * asx + 0.5f);
        cellY = static_cast<int>(ps.atlasY * asy + 0.5f);
        cellW = std::max(1, static_cast<int>(rw * asx + 0.5f));
        cellH = std::max(1, static_cast<int>(rh * asy + 0.5f));
        const int gx = static_cast<int>(ps.atlasGutter * asx + 0.5f);
        const int gy = static_cast<int>(ps.atlasGutter * asy + 0.5f);
        clearX0 = std::max(0, cellX - gx);
        clearY0 = std::max(0, cellY - gy);
        clearX1 = std::min(targetW, cellX + cellW + gx);
        clearY1 = std::min(targetH, cellY + cellH + gy);
    } else {
        const float mul = PassScaleFactor(rw, rh);
        targetW = std::clamp(static_cast<int>(rw * baseSx * mul + 0.5f), 8, G.rtW);
        targetH = std::clamp(static_cast<int>(rh * baseSy * mul + 0.5f), 8, G.rtH);
        if (directTex == 0) {
            const uint32_t r8Tex = FindDirectR8Tex(buf, ps, cmdIndex);
            if (r8Tex != 0) {
                Tex* t = TexCreateTarget(r8Tex, targetW, targetH, true);
                if (t && t->surf) {
                    surf = t->surf;
                    directTex = r8Tex;
                    directR8 = true;
                }
            } else if (const uint32_t rgb1Tex = FindDirectRgb1Tex(buf, ps, cmdIndex)) {
                Tex* t = TexCreateTarget(rgb1Tex, targetW, targetH);
                if (t && t->surf && TexReadAlphaOne(*t)) {
                    surf = t->surf;
                    directTex = rgb1Tex;
                    directRgb1 = true;
                }
            }
        }
        if (!surf) {
            if (ps.directTex != 0) {
                Tex* t = TexCreateTarget(ps.directTex, targetW, targetH);
                if (!t || !t->surf) return;
                surf = t->surf;
            } else {
                if (!g_pass.scratch.mem || g_pass.scratch.w != targetW || g_pass.scratch.h != targetH) {
                    if (g_pass.scratch.mem) SurfaceDestroy(g_pass.scratch);
                    g_pass.scratch = Surface{};
                    if (!SurfaceCreate(g_pass.scratch, targetW, targetH)) return;
                }
                surf = &g_pass.scratch;
            }
        }
        cellX = 0; cellY = 0; cellW = targetW; cellH = targetH;
        clearX0 = 0; clearY0 = 0; clearX1 = targetW; clearY1 = targetH;
    }
    const bool needDepth = (ps.planes & 4u) != 0;
    const bool cellUnaligned = (cellX & 31) != 0 || (cellY & 31) != 0 ||
                               (((cellX + cellW) & 31) != 0 && cellX + cellW != targetW) ||
                               (((cellY + cellH) & 31) != 0 && cellY + cellH != targetH);
    const bool openWithDepth = needDepth || cellUnaligned;
    const bool began = openWithDepth ? SceneBeginSurfaceDepth(*surf, false, false) : SceneBeginSurface(*surf);
    if (!began) return;
    if (ps.known & 7u) {
        UtilQuad q;
        q.vs = UtilVs(); q.fs = UtilFsColor();
        q.tw = targetW; q.th = targetH;
        q.x0 = static_cast<float>(clearX0); q.y0 = static_cast<float>(clearY0);
        q.x1 = static_cast<float>(clearX1); q.y1 = static_cast<float>(clearY1);
        q.z = ps.z;
        std::memcpy(q.fsU[0], ps.rgba, 16);
        q.fsUCount = 1;
        q.msaa = false;
        q.colorMask = (ps.known & 1u) != 0;
        q.alphaMask = ((ps.known & 2u) != 0) || (directR8 && q.colorMask);
        q.depthAlways = true;
        q.depthWrite = needDepth && ((ps.known & 4u) != 0);
        DrawUtilQuad(q);
    }
    DrawTargetXform xf;
    xf.active = true;
    xf.msaa = false;
    xf.targetW = targetW;
    xf.targetH = targetH;
    xf.ox = static_cast<float>(rx);
    xf.oy = static_cast<float>(ry);
    xf.sx = static_cast<float>(cellW) / static_cast<float>(rw);
    xf.sy = static_cast<float>(cellH) / static_cast<float>(rh);
    xf.dx = static_cast<float>(cellX);
    xf.dy = static_cast<float>(cellY);
    xf.clipX0 = cellX;
    xf.clipY0 = cellY;
    xf.clipX1 = std::min(targetW - 1, cellX + cellW - 1);
    xf.clipY1 = std::min(targetH - 1, cellY + cellH - 1);
    DrawSetTargetXform(xf);
    g_pass.active = true;
    g_pass.hasSurface = true;
    g_pass.surf = surf;
    g_pass.directTex = directTex;
    g_pass.directR8 = directR8;
    g_pass.directRgb1 = directRgb1;
    g_pass.atlasTex = ps.atlasTex;
    g_pass.rect = ps.rect;
    g_pass.cellX = cellX; g_pass.cellY = cellY; g_pass.cellW = cellW; g_pass.cellH = cellH;
}

void PassCloseIfOpen() {
    if (g_pass.active) {
        SceneEnd(false);
        DrawResetTargetXform();
        g_pass.active = false;
    }
    g_pass.hasSurface = false;
    g_pass.surf = nullptr;
    g_pass.directTex = 0;
    g_pass.directR8 = g_pass.directRgb1 = false;
    g_pass.atlasTex = 0;
}

void EfbBeginIfNeeded(const CmdBuf& buf, size_t cmdIndex) {
    if (g_pass.active) return;  // draws inside an active CMD_PASS_BEGIN go straight into the open pass scene
    if (g_open) return;
    if (!g_hasContent && !g_pendingClear) {         // first scene after start-up: start from black, depth far
        g_pendingClear = true; g_clear = ClearSpec{}; g_clear.enable = true; g_clear.rgba[0] = g_clear.rgba[1] = g_clear.rgba[2] = 0.f; g_clear.rgba[3] = 1.f; g_clear.z = 1.f;
        g_clearRect = EfbRect{0, 0, static_cast<int16_t>(EfbW()), static_cast<int16_t>(EfbH())};
    }
    SceneUse u = ScanScene(cmdIndex);
    const bool pcDepth = g_pendingClear && g_clear.depth;
    const bool pcWhole = pcDepth && WholeEfb(g_clearRect);
    if (pcDepth) { u.writes = true; if (!pcWhole) u.reads = true; }
    const bool loadDepth = u.reads && g_depthLive && !pcWhole;
    const size_t fwd = ForwardCopy(cmdIndex);
    const bool forward = fwd != static_cast<size_t>(-1);
    bool storeDepth = !forward && u.writes && DepthStoreNeeded(cmdIndex);
    const size_t flat = storeDepth ? FlatDepth(cmdIndex) : static_cast<size_t>(-1);
    const float flatZ = g_clear.z;
    if (flat != static_cast<size_t>(-1)) storeDepth = false;
    if (u.writes && !storeDepth) ++PC.depthStoresAvoided;
    const bool postMaybe = g_postActive && g_postActive(true);
    SceneSetDisplayEligible(DirectDispOn() && !postMaybe && SceneEndsAtPresent(cmdIndex));
    // Depth that is stored but was not loaded is made by this scene alone: tiles outside the region would keep an older picture's depth, which a later scene
    // of this picture then loads (objects cut off along 32-pixel steps). Such a scene covers the whole target.
    if (forward) {      // only the copied corner is looked at again (its depth is not stored)
        const EfbRect& s = g_buf->copyTex[g_cmds[fwd].arg].src;
        SceneSetValidRegion(0, 0, std::min(G.rtW - 1, (s.x + s.w) * G.rtW / EfbW() + 1), std::min(G.rtH - 1, (s.y + s.h) * G.rtH / EfbH() + 1));
        if (!g_clear.alpha) { g_clear.alpha = true; g_clear.rgba[3] = 1.f; }      // (nothing writes or clears alpha here: a constant, so that nothing of the old picture is loaded)
        g_fwdClear = g_clear;
    } else if (u.hasRect && !(storeDepth && !loadDepth)) SceneSetValidRegion(u.x0, u.y0, u.x1, u.y1);
    else SceneClearValidRegion();
    g_failed = !SceneBegin(loadDepth, storeDepth);
    g_open = !g_failed;
    g_fwdAt = forward && g_open ? fwd : static_cast<size_t>(-1);
    g_flatAt = g_open ? flat : static_cast<size_t>(-1); g_flatZ = flatZ;
    if (g_open) {
        g_sceneWrites = u.writes; g_sceneStores = storeDepth;
        ApplyPendingClear();
        g_hasContent = true;
    }
    (void)buf;
}

void EfbEndScene() {
    if (!g_open) return;
    SceneEnd(false);
    g_open = false;
    if (g_sceneWrites) g_depthLive = g_sceneStores;        // a scene that wrote depth and did not store it left nothing a later scene needs (the planner checked)
}

bool EfbSceneFailed() { return g_failed; }

void EfbDepthLost() { g_depthLive = false; }
void EfbSetTarget(const SetTargetCmd& t) {
    EfbEndScene();
    EfbCreate(t.efbW, t.efbH);
    InvalidateState();
}

namespace {
// the quad that makes copy `c` as a tw x th picture (at 0,0 of its target)
UtilQuad CopyQuad(const CopyTexCmd& c, int tw, int th) {
    const float sx = static_cast<float>(G.rtW) / EfbW(), sy = static_cast<float>(G.rtH) / EfbH();
    UtilQuad q;
    q.vs = UtilVs();
    q.tw = tw; q.th = th;
    q.x0 = 0; q.y0 = 0; q.x1 = static_cast<float>(tw); q.y1 = static_cast<float>(th);
    if (c.fill) {
        q.fs = UtilFsColor();
        std::memcpy(q.fsU[0], c.fillRgba, 16);
        q.fsUCount = 1;
    } else {
        q.src = EfbTexture();
        const float ew = static_cast<float>(EfbW()), eh = static_cast<float>(EfbH());
        q.uv[0] = c.src.x / ew; q.uv[1] = c.src.y / eh; q.uv[2] = (c.src.x + c.src.w) / ew; q.uv[3] = (c.src.y + c.src.h) / eh;
        // point = one texel per pixel; linear otherwise (a half-size copy then samples the corner of 2x2 texels: the box filter).
        // A copy kept at the game's own size still shrinks the picture when the render target (960x544) is larger than the EFB.
        static const bool copyLinear = [] { const char* e = ML_TEST_ENV("GXM_COPY_LINEAR"); return !e || std::atoi(e) != 0; }();
        if (tw != c.dstW || th != c.dstH)
            q.linear = !(tw == static_cast<int>(c.src.w * sx + 0.5f) && th == static_cast<int>(c.src.h * sy + 0.5f));
        else
            q.linear = !(c.dstW == c.src.w && c.dstH == c.src.h) ||
                       (copyLinear && !c.cpuRead && (G.rtW != EfbW() || G.rtH != EfbH()));
        if (c.soft) {
            const float hx = 0.5f / static_cast<float>(G.rtW), hy = 0.5f / static_cast<float>(G.rtH);
            q.linear = true;
            q.uv[0] += hx; q.uv[2] += hx; q.uv[1] += hy; q.uv[3] += hy;
        }
        if (Identity(c) && UtilFsPassthrough()) {
            q.fs = UtilFsPassthrough();
            q.fsUCount = 0;
        } else {
            q.fs = UtilFsCopy();
            for (int i = 0; i < 4; ++i) std::memcpy(q.fsU[i], c.mat[i], 16);
            std::memcpy(q.fsU[4], c.add, 16);
            q.fsUCount = 5;
        }
    }
    return q;
}
// the size a copy's texture is made at (see CopyTex)
void CopySize(const CopyTexCmd& c, int& tw, int& th) {
    tw = c.dstW; th = c.dstH;
    if (CopyFullRes() && !c.cpuRead && c.gxFmt != 0x2C) {   // (GB8: the warp ramps are sampled with GX_REPEAT, which needs the power-of-two size)
        tw = std::min(4096, std::max(1, static_cast<int>(tw * (static_cast<float>(G.rtW) / EfbW()) + 0.5f)));
        th = std::min(4096, std::max(1, static_cast<int>(th * (static_cast<float>(G.rtH) / EfbH()) + 0.5f)));
    }
}
// Copies that follow each other without a draw between them (the file and party set-up screens: nine or ten 64x64 pictures a frame) are made in one scene.
// A scene costs about 0.3 ms of GPU time whatever its size. GXM_COPY_BATCH=0: a scene each. The EFB scene has ended. Returns true when they were made.
bool CopyBatch(size_t first) {
    static const bool on = [] { const char* e = ML_TEST_ENV("GXM_COPY_BATCH"); return !e || std::atoi(e) != 0; }();
    constexpr int kMax = 16;
    if (!on) return false;
    const CopyTexCmd* cs[kMax];
    uint32_t ids[kMax];
    int hs[kMax], n = 0, w = 0, total = 0;
    size_t last = first;
    for (size_t i = first; i < g_n && n < kMax && g_cmds[i].type == CMD_COPY_TEX; ++i) {
        const CopyTexCmd& c = g_buf->copyTex[g_cmds[i].arg];
        if (!Splits(c) || c.fill || c.cpuRead || c.gxFmt == 0x2C || !c.texId || WholeEfb(c.src)) break;
        int tw, th;
        CopySize(c, tw, th);
        if (n && tw != w) break;
        if (total + th > 2048) break;
        bool dup = false;
        for (int k = 0; k < n; ++k) dup = dup || ids[k] == c.texId;
        if (dup) break;
        cs[n] = &c; ids[n] = c.texId; hs[n] = th; w = tw; total += th; ++n;
        last = i;
        if (c.clear.enable && !c.clearElided) break;      // the next copy sees this one's clear
    }
    if (n < 2) return false;
    Surface* s = TexCreateTargetStack(ids, hs, n, w);
    if (!s || !SceneBeginSurface(*s)) return false;
    float y = 0.f;
    for (int k = 0; k < n; ++k) {
        UtilQuad q = CopyQuad(*cs[k], w, hs[k]);
        q.tw = w; q.th = total;
        q.y0 = y; q.y1 = y + static_cast<float>(hs[k]);
        y += static_cast<float>(hs[k]);
        DrawUtilQuad(q);
    }
    SceneEnd(false);
    g_batchFirst = first; g_batchLast = last;
    PC.copyBatched += static_cast<uint32_t>(n - 1);
    return true;
}
} // namespace

void CopyTex(const CmdBuf& buf, const CopyTexCmd& c, size_t cmdIndex) {
    const bool wantsPixels = !c.skip;
    // Handle copies ending an isolated offscreen pass (CMD_PASS_BEGIN -> CopyTex with fromPass).
    if (c.fromPass) {
        if (g_pass.active) {
            SceneEnd(false);
            DrawResetTargetXform();
            g_pass.active = false;
        }
        if (wantsPixels && c.dstW && c.dstH && g_pass.hasSurface && g_pass.surf) {
            const bool directHit = (g_pass.directTex != 0 && g_pass.directTex == c.texId && !c.cpuRead && (g_pass.directR8 ? IsRrrr(c) : g_pass.directRgb1 ? IsRgb1(c) : Identity(c)));
            if (!directHit) {
                ++PC.copies; ++g_totalCopies;
                const bool intoAtlas = (c.dstTexW != 0 && c.dstTexH != 0);
                int tw = intoAtlas ? c.dstTexW : c.dstW;
                int th = intoAtlas ? c.dstTexH : c.dstH;
                if (!intoAtlas && CopyFullRes() && !c.cpuRead && c.gxFmt != 0x2C) {
                    const float mul = PassScaleFactor(std::max<int>(1, g_pass.rect.w), std::max<int>(1, g_pass.rect.h));
                    const float sx = static_cast<float>(G.rtW) / std::max(1, EfbW());
                    const float sy = static_cast<float>(G.rtH) / std::max(1, EfbH());
                    tw = std::clamp(static_cast<int>(c.dstW * sx * mul + 0.5f), 1, G.rtW);
                    th = std::clamp(static_cast<int>(c.dstH * sy * mul + 0.5f), 1, G.rtH);
                }
                Tex* t = TexCreateTarget(c.texId, tw, th);
                if (t && t->surf && SceneBeginSurface(*t->surf)) {
                    UtilQuad q = CopyQuad(c, tw, th);
                    q.src = &g_pass.surf->tex;
                    const float prw = static_cast<float>(std::max<int>(1, g_pass.rect.w));
                    const float prh = static_cast<float>(std::max<int>(1, g_pass.rect.h));
                    const float u0 = (g_pass.cellX + ((c.src.x - g_pass.rect.x) / prw) * g_pass.cellW) / static_cast<float>(g_pass.surf->w);
                    const float v0 = (g_pass.cellY + ((c.src.y - g_pass.rect.y) / prh) * g_pass.cellH) / static_cast<float>(g_pass.surf->h);
                    const float u1 = (g_pass.cellX + ((c.src.x + c.src.w - g_pass.rect.x) / prw) * g_pass.cellW) / static_cast<float>(g_pass.surf->w);
                    const float v1 = (g_pass.cellY + ((c.src.y + c.src.h - g_pass.rect.y) / prh) * g_pass.cellH) / static_cast<float>(g_pass.surf->h);
                    q.uv[0] = u0; q.uv[1] = v0; q.uv[2] = u1; q.uv[3] = v1;
                    if (intoAtlas) {
                        q.x0 = static_cast<float>(c.dstX); q.y0 = static_cast<float>(c.dstY);
                        q.x1 = static_cast<float>(c.dstX + c.dstW); q.y1 = static_cast<float>(c.dstY + c.dstH);
                    }
                    q.linear = true;
                    DrawUtilQuad(q);
                    if (!CpuRbEndScene(c, *t)) SceneEnd(false);
                }
            }
        }
        if (!c.passMore) {
            g_pass.hasSurface = false;
            g_pass.surf = nullptr;
            g_pass.directTex = 0;
            g_pass.directR8 = g_pass.directRgb1 = false;
            g_pass.atlasTex = 0;
        }
        if (c.clear.enable && !c.clearElided) ScheduleClear(c.clear, c.src);
        return;
    }
    // Handle atlas texture-to-texture copies (srcTex != 0 or dstTexW != 0).
    if (c.srcTex || c.dstTexW) {
        if (wantsPixels && c.dstW && c.dstH) {
            const SceGxmTexture* srcTexPtr = nullptr;
            float srcW = static_cast<float>(std::max(1, EfbW())), srcH = static_cast<float>(std::max(1, EfbH()));
            if (c.srcTex) {
                Tex* st = TexGet(c.srcTex);
                if (!st || !st->valid) return;
                srcTexPtr = &st->gxm;
                srcW = static_cast<float>(c.srcTexW ? c.srcTexW : st->w);
                srcH = static_cast<float>(c.srcTexH ? c.srcTexH : st->h);
            } else {
                EfbEndScene();
                srcTexPtr = EfbTexture();
            }
            ++PC.copies; ++g_totalCopies;
            const int targetW = c.dstTexW ? c.dstTexW : c.dstW;
            const int targetH = c.dstTexH ? c.dstTexH : c.dstH;
            Tex* dt = TexCreateTarget(c.texId, targetW, targetH);
            if (dt && dt->surf && SceneBeginSurface(*dt->surf)) {
                UtilQuad q = CopyQuad(c, targetW, targetH);
                if (!c.fill) {
                    q.src = srcTexPtr;
                    q.uv[0] = c.src.x / srcW; q.uv[1] = c.src.y / srcH;
                    q.uv[2] = (c.src.x + c.src.w) / srcW; q.uv[3] = (c.src.y + c.src.h) / srcH;
                }
                if (c.dstTexW) {
                    q.x0 = static_cast<float>(c.dstX); q.y0 = static_cast<float>(c.dstY);
                    q.x1 = static_cast<float>(c.dstX + c.dstW); q.y1 = static_cast<float>(c.dstY + c.dstH);
                }
                DrawUtilQuad(q);
                if (!CpuRbEndScene(c, *dt)) SceneEnd(false);
            }
        }
        if (c.clear.enable && !c.clearElided && !c.srcTex) ScheduleClear(c.clear, c.src);
        return;
    }
    // The copy must see the clear that came before it; a depth clear alone (ScheduleFlat) changes nothing it reads and goes on waiting for the next scene.
    const bool depthOnly = g_pendingClear && !g_open && !g_pendingClear2 && !g_clear.color && !g_clear.alpha && g_clear.depth && WholeEfb(g_clearRect);
    if (g_pendingClear && !g_open && !depthOnly && Splits(c)) EfbBeginIfNeeded(buf, cmdIndex);
    const bool forwarded = g_open && g_fwdAt == cmdIndex;
    if (depthOnly && Splits(c)) g_flatZ = g_clear.z;
    const bool flat = (g_open && g_flatAt == cmdIndex) || (depthOnly && Splits(c));
    if (Splits(c)) g_fwdAt = g_flatAt = static_cast<size_t>(-1);
    if (forwarded) ++PC.clearFwd;
    if (c.depth) {
        if (wantsPixels) {
            if (g_depthCopy) {
                EfbEndScene();
                if (c.cpuRead) WaitIdle();   // ensure GPU has finished storing EFB depth before CPU reads EfbDepthPtr()
                g_depthCopy(buf, c, cmdIndex, EfbDepthSurface(), EfbDepthPtr(), G.rtW, G.rtH, MsaaActive());
            } else if (!g_warnedDepth) {
                g_warnedDepth = true;
                Log("[gxm] depth copy to texture: no depth-copy hook installed (texture left as it was)");
            }
        }
    } else if (wantsPixels && c.dstW && c.dstH) {
        EfbEndScene();                                         // the copy reads the resolved colour of the EFB
        ++PC.copies; ++g_totalCopies;
        const bool done = cmdIndex > g_batchFirst && cmdIndex <= g_batchLast;
        if (!done) { g_batchFirst = 1; g_batchLast = 0; }
        if (done || CopyBatch(cmdIndex)) {
            if (forwarded) ScheduleForwarded(c);
            else if (flat) ScheduleFlat(c);
            else if (c.clear.enable && !c.clearElided) ScheduleClear(c.clear, c.src);
            return;
        }
        if (CanSwap(c, cmdIndex) && EfbSpareFits()) {
            if (Tex* t = TexSwapTarget(c.texId)) {            // the texture IS the finished picture; no copy pass, no scene
                (void)t;
                ++PC.swaps; ++g_totalSwaps;
                if (flat) ScheduleFlat(c);
                else if (c.clear.enable && !c.clearElided) ScheduleClear(c.clear, c.src);
                return;
            }
        }
        // Copy textures at the render resolution, as the reference (GL) back end makes them (copy size x render/EFB scale): at the guest's size the
        // 960x544 EFB was point-sampled down to about 640x480 and stretched back by the wipe / blur / water draw that reads it (dropped columns).
        // Not for the copies the game's CPU reads (their pixels are encoded at the guest size, and must stay what they were).
        int tw, th;
        CopySize(c, tw, th);
        const bool scaled = tw != c.dstW || th != c.dstH;
        Tex* t = TexCreateTarget(c.texId, tw, th);
        if (!t && scaled) { tw = c.dstW; th = c.dstH; t = TexCreateTarget(c.texId, tw, th); }   // (no video memory for the large one)
        if (t && t->surf && SceneBeginSurface(*t->surf)) {
            const UtilQuad q = CopyQuad(c, tw, th);
            DrawUtilQuad(q);
            if (!CpuRbEndScene(c, *t)) SceneEnd(false);
        }
    }
    if (forwarded) ScheduleForwarded(c);
    else if (flat) ScheduleFlat(c);
    else if (c.clear.enable && !c.clearElided) ScheduleClear(c.clear, c.src, Splits(c) ? kNoCmd : cmdIndex);
}

bool g_picFrameBegun = false;

bool PictureSet(const uint32_t* rgba, int w, int h) {
    if (!G.up || !rgba || w <= 0 || h <= 0) return false;
    EfbEndScene();
    // Advance to the next idle frame slot and reset F[g_slot].ring so consecutive PictureSet/PictureDraw
    // calls never overwrite an in-flight SGX543 texture or leak dynamic ring space.
    CoreBeginFrame();
    g_picFrameBegun = true;
    return g_picRing.Upload(rgba, w, h, w * 4);
}

bool PictureDraw() {
    if (!G.up) return false;
    int pw = 0, ph = 0;
    const SceGxmTexture* tex = g_picRing.CurrentTex(pw, ph);
    if (!tex) return false;
    EfbEndScene();
    if (!g_picFrameBegun) CoreBeginFrame();
    g_picFrameBegun = false;
    DisplayBegin();
    if (!SceneOpen()) return false;
    UtilQuad q;
    q.vs = UtilVs();
    q.fs = UtilFsPlain();
    q.tw = G.dispW; q.th = G.dispH;
    q.x0 = 0.f; q.y0 = 0.f; q.x1 = static_cast<float>(G.dispW); q.y1 = static_cast<float>(G.dispH);
    q.src = tex;
    q.uv[0] = 0.f; q.uv[1] = 0.f; q.uv[2] = 1.f; q.uv[3] = 1.f;
    q.linear = true;
    DrawUtilQuad(q);
    DisplayEndAndQueue();
    return true;
}

void PictureRelease() { g_picFrameBegun = false; g_picRing.Release(); }

bool PresentVideoOverlay(const MlGxmOverlayDesc& ov) {
    if (!G.up) return false;
    EfbEndScene();
    const SceGxmTexture* tex = nullptr;
    int srcW = 0, srcH = 0;
    if (ov.pixels && ov.width > 0 && ov.height > 0) {
        if (g_videoRing.Upload(ov.pixels, ov.width, ov.height, ov.stride_bytes))
            tex = g_videoRing.CurrentTex(srcW, srcH);
    }
    DisplayBegin();
    if (!SceneOpen()) return false;
    // Always clear the display buffer black first (pillarbox bars or solid black overlay).
    {
        UtilQuad b;
        b.vs = UtilVs(); b.fs = UtilFsColor();
        b.tw = G.dispW; b.th = G.dispH;
        b.x0 = 0.f; b.y0 = 0.f; b.x1 = static_cast<float>(G.dispW); b.y1 = static_cast<float>(G.dispH);
        static const float black[4] = {0.f, 0.f, 0.f, 1.f};
        std::memcpy(b.fsU[0], black, 16);
        b.fsUCount = 1;
        DrawUtilQuad(b);
    }
    if (tex && srcW > 0 && srcH > 0) {
        int sx = 0, sy = 0, sw = srcW, sh = srcH;
        int dx = 0, dy = 0, dw = G.dispW, dh = G.dispH;
        if (!ov.full_width) {
            dw = static_cast<int>(static_cast<uint64_t>(G.dispH) * static_cast<uint32_t>(srcW) / static_cast<uint32_t>(srcH));
            if (dw > G.dispW) dw = G.dispW;
            dx = (G.dispW - dw) / 2;
        } else {
            // Clean 16:9 cover crop (zero black bars, zero horizontal stretching) when a narrower (4:3) movie fills 960x544.
            const float srcAspect = static_cast<float>(srcW) / static_cast<float>(srcH);
            const float dstAspect = static_cast<float>(G.dispW) / static_cast<float>(G.dispH);
            if (srcAspect < dstAspect - 0.02f) {
                const float visibleHFrac = srcAspect / dstAspect;
                const float vPad = 0.5f * (1.0f - visibleHFrac);
                sy = static_cast<int>(vPad * static_cast<float>(srcH) + 0.5f);
                if (sy < 0) sy = 0;
                sh = srcH - 2 * sy;
                if (sh < 1) { sy = 0; sh = srcH; }
            }
        }
        UtilQuad q;
        q.vs = UtilVs(); q.fs = UtilFsPlain();
        q.tw = G.dispW; q.th = G.dispH;
        q.x0 = static_cast<float>(dx); q.y0 = static_cast<float>(dy);
        q.x1 = static_cast<float>(dx + dw); q.y1 = static_cast<float>(dy + dh);
        q.src = tex;
        q.uv[0] = static_cast<float>(sx) / static_cast<float>(srcW);
        q.uv[1] = static_cast<float>(sy) / static_cast<float>(srcH);
        q.uv[2] = static_cast<float>(sx + sw) / static_cast<float>(srcW);
        q.uv[3] = static_cast<float>(sy + sh) / static_cast<float>(srcH);
        q.linear = true;
        DrawUtilQuad(q);
    }
    DisplayEndAndQueue();
    return true;
}

void CopyDisp(const CmdBuf& buf, const CopyDispCmd& c, size_t cmdIndex) {
    if (g_pass.active) { SceneEnd(false); DrawResetTargetXform(); g_pass.active = false; }
    if (g_pendingClear && !g_open) EfbBeginIfNeeded(buf, cmdIndex);   // a picture without draws shows the cleared EFB, not the last picture
    uint32_t flags = 0;
    void* tagPtr = nullptr;
    if (gxglue_picture_tag) gxglue_picture_tag(&flags, &tagPtr);
    if (G.cfg.pre_present_cb) {
        MlGxmOverlayDesc ov{};
        const int action = G.cfg.pre_present_cb(flags, tagPtr, &ov);
        if (action == ML_GXM_PRESENT_DROP) {
            EfbEndScene();
            if (c.clear.enable && !c.clearElided) ScheduleClear(c.clear, c.src);
            g_hasContent = true;
            return;
        }
        if (action == ML_GXM_PRESENT_HOLD) {
            if (g_open) {
                SceneEnd(true);
                g_open = false;
                if (g_sceneWrites) g_depthLive = g_sceneStores;
            }
            sceGxmFinish(G.ctx);
            if (c.clear.enable && !c.clearElided) ScheduleClear(c.clear, c.src);
            g_hasContent = true;
            return;
        }
        if (action == ML_GXM_PRESENT_OVERLAY) {
            PresentVideoOverlay(ov);
            if (G.cfg.post_present_cb) G.cfg.post_present_cb(0);
            if (c.clear.enable && !c.clearElided) ScheduleClear(c.clear, c.src);
            g_hasContent = true;
            return;
        }
    }
    const bool wide = (flags & 1u) != 0;
    const bool full = G.dispRect[0] == 0 && G.dispRect[1] == 0 && G.dispRect[2] == G.dispW && G.dispRect[3] == G.dispH;
    const bool fullSrc = c.src.x == 0 && c.src.y == 0 && c.src.w == EfbW() && c.src.h == EfbH();
    const bool postActive = g_postActive && g_postActive(wide);
    // Direct presentation hands the EFB's buffer to the display (0 ms present cost) when fullscreen wide and no post-present shader runs.
    if (g_open && !postActive && DirectDispOn() && c.clear.enable && !c.clearElided && c.clear.color && wide && full && fullSrc && G.rtW == G.dispW && G.rtH == G.dispH && DisplayCanDirectPresent()) {
        SceneEnd(true);
        g_open = false;
        if (g_sceneWrites) g_depthLive = g_sceneStores;
        DisplayPresentEfbDirect();
        if (G.cfg.post_present_cb) G.cfg.post_present_cb(1);
        ClearSpec cs = c.clear;
        cs.alpha = true;
        ScheduleClear(cs, c.src);
        g_hasContent = true;
        return;
    }
    EfbEndScene();
    DisplayBegin();
    if (!SceneOpen()) {
        if (c.clear.enable && !c.clearElided) ScheduleClear(c.clear, c.src);
        g_hasContent = true;
        return;
    }
    // Melee HD aspect: wide = full 960x544, non-wide = GameCube 73:60 pillarbox (662x544 centred at x=149) with black sidebars.
    int dst[4] = {G.dispRect[0], G.dispRect[1], G.dispRect[2], G.dispRect[3]};
    if (full && !wide) {
        const int pw = (G.dispH * 73 + 30) / 60;
        dst[0] = (G.dispW - pw) / 2;
        dst[2] = pw;
    }
    if (dst[0] != 0 || dst[1] != 0 || dst[2] != G.dispW || dst[3] != G.dispH) {
        UtilQuad b;
        b.vs = UtilVs(); b.fs = UtilFsColor();
        b.tw = G.dispW; b.th = G.dispH;
        b.x0 = 0.f; b.y0 = 0.f; b.x1 = static_cast<float>(G.dispW); b.y1 = static_cast<float>(G.dispH);
        static const float black[4] = {0.f, 0.f, 0.f, 1.f};
        std::memcpy(b.fsU[0], black, 16);
        b.fsUCount = 1;
        DrawUtilQuad(b);
    }
    const float ew = static_cast<float>(EfbW()), eh = static_cast<float>(EfbH());
    const float uv[4] = {c.src.x / ew, c.src.y / eh, (c.src.x + c.src.w) / ew, (c.src.y + c.src.h) / eh};
    bool drewPost = false;
    if (postActive && g_postDraw) {
        // Reset fullscreen 2D GXM hardware state before handing control to Agent 2's post-present shader pass,
        // and invalidate cached state immediately after it returns.
        sceGxmSetViewportEnable(G.ctx, SCE_GXM_VIEWPORT_ENABLED);
        sceGxmSetViewport(G.ctx, G.dispW * 0.5f, G.dispW * 0.5f, G.dispH * 0.5f, G.dispH * 0.5f, 0.5f, 0.5f);
        sceGxmSetRegionClip(G.ctx, SCE_GXM_REGION_CLIP_OUTSIDE, 0, 0, static_cast<uint32_t>(G.dispW - 1), static_cast<uint32_t>(G.dispH - 1));
        sceGxmSetCullMode(G.ctx, SCE_GXM_CULL_NONE);
        sceGxmSetFrontDepthFunc(G.ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
        sceGxmSetBackDepthFunc(G.ctx, SCE_GXM_DEPTH_FUNC_ALWAYS);
        sceGxmSetFrontDepthWriteEnable(G.ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
        sceGxmSetBackDepthWriteEnable(G.ctx, SCE_GXM_DEPTH_WRITE_DISABLED);
        sceGxmSetFrontStencilFunc(G.ctx, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0xFF, 0xFF);
        sceGxmSetBackStencilFunc(G.ctx, SCE_GXM_STENCIL_FUNC_ALWAYS, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, SCE_GXM_STENCIL_OP_KEEP, 0xFF, 0xFF);
        drewPost = g_postDraw(EfbTexture(), G.rtW, G.rtH, uv, dst[0], dst[1], dst[2], dst[3], wide);
        InvalidateState();
    }
    if (!drewPost) {
        UtilQuad q;
        q.vs = UtilVs(); q.fs = UtilFsPlain();
        q.tw = G.dispW; q.th = G.dispH;
        q.x0 = static_cast<float>(dst[0]); q.y0 = static_cast<float>(dst[1]);
        q.x1 = static_cast<float>(dst[0] + dst[2]); q.y1 = static_cast<float>(dst[1] + dst[3]);
        q.src = EfbTexture();
        std::memcpy(q.uv, uv, sizeof uv);
        q.linear = true;
        DrawUtilQuad(q);
    }
    DisplayEndAndQueue();
    if (G.cfg.post_present_cb) G.cfg.post_present_cb(0);
    if (c.clear.enable && !c.clearElided) ScheduleClear(c.clear, c.src);
    g_hasContent = true;
}

void EfbPresent(const CmdBuf&) {}
void EfbShutdown() {
    if (g_pass.active) { DrawResetTargetXform(); g_pass.active = false; }
    if (g_pass.scratch.mem) { SurfaceDestroy(g_pass.scratch); g_pass.scratch = Surface{}; }
    g_pass.hasSurface = false; g_pass.surf = nullptr; g_pass.directTex = 0; g_pass.directR8 = g_pass.directRgb1 = false; g_pass.atlasTex = 0;
    g_picRing.Release();
    g_videoRing.Release();
    g_open = false; g_pendingClear2 = false; g_fwdAt = static_cast<size_t>(-1); g_hasContent = false; g_pendingClear = false; g_depthLive = false; g_buf = nullptr; g_cmds = nullptr; g_n = 0;
}

} } // namespace vgx::gxm
