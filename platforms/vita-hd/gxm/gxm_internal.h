// Shared internal declarations of the Melee HD direct-GXM back end (namespace vgx::gxm).
#pragma once
#include "gxm_sys.h"
#include "gxm_backend.h"
#include "vgx_cmd.h"
#include <cstdint>
#include <cstddef>
#include <cstring>
#include <string>
#include <vector>
#include <unordered_map>
#include <atomic>

namespace vgx { namespace gxm {

// ------------------------------------------------------------------------------------------------------------- logging
void Log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
double NowMs();

// ------------------------------------------------------------------------------------------------------------- config / globals
struct Globals {
    MlGxmConfig cfg{};
    bool up = false;
    SceGxmContext* ctx = nullptr;
    SceGxmShaderPatcher* patcher = nullptr;
    int dispW = 960, dispH = 544, rtW = 960, rtH = 544;
    SceGxmMultisampleMode msaa = SCE_GXM_MULTISAMPLE_NONE;
    int dispRect[4] = {0, 0, 960, 544};
    uint64_t frame = 0;          // pictures begun
    uint64_t presented = 0;
};
extern Globals G;

// ------------------------------------------------------------------------------------------------------------- plan + counters
struct PlanCmd {
    uint8_t type; uint32_t arg; uint32_t idxCount;
    const uint16_t* idx = nullptr;     // GXM_MERGE_REBASE: merged draw's own index list (rebased, in frame ring)
};
enum CpuPhase : int { CP_WALL, CP_BEGIN, CP_SHADER, CP_PLAN, CP_ARENA, CP_UPLOAD, CP_COPY, CP_SCENE_BEGIN, CP_SCENE_END, CP_DISP,
                      CP_BUFUP, CP_REG, CP_PATCH, CP_RT, CP_COUNT };
struct PerfCounters {
    uint32_t draws = 0, drawsSkipped = 0, mergedAway = 0, precomputed = 0, sorted = 0, atReordered = 0;
    uint32_t scenes = 0, scenesEfb = 0, scenesCopy = 0, scenesDisplay = 0, swaps = 0, copies = 0;
    uint32_t uploads = 0, uploadBytes = 0, bufUploads = 0;
    uint32_t uniV = 0, uniF = 0;
    uint32_t stateSets = 0, stateSkipped = 0;
    uint32_t rebased = 0, targetNew = 0, arenaBytes = 0, arenaSkip = 0, bufBytes = 0, shaderRegs = 0, patched = 0, pcMade = 0, rtMade = 0;
    uint32_t depthStores = 0, depthLoads = 0, depthStoresAvoided = 0, copyNoDepth = 0, clearFwd = 0, copyBatched = 0;
    double ph[CP_COUNT] = {};
};
extern PerfCounters PC;
extern bool g_cpuSplit;
struct DrawProf { uint32_t n = 0; double ms[6] = {}; uint32_t pairs = 0, why[10] = {}; double made = 0; };
extern DrawProf g_drawProf;
inline double CpT() { return g_cpuSplit ? NowMs() : 0.0; }
inline void CpAdd(CpuPhase p, double t0) { if (g_cpuSplit) PC.ph[p] += NowMs() - t0; }
extern uint32_t g_totalSwaps, g_totalCopies;
enum SceneKind : uint8_t { SK_EFB = 0, SK_COPY = 1, SK_DISPLAY = 2 };

// gxm_perf.cpp
void PerfInit(const MlGxmConfig& cfg);
void PerfShutdown();
bool PerfOn();
uint32_t PerfLines();                           // "[gxm-perf]" lines written so far
void PerfFrameBegin();
void PerfFrameEnd(double cpuMs);
void PerfPoll();
void PerfWatchStart();
void PerfWatchStop();
void PerfHold(bool on);
volatile uint32_t* PerfNoteWord(uint32_t& expected);
void PerfSceneSubmitted(SceneKind kind, bool finalOfFrame, volatile uint32_t* word, uint32_t expected, volatile uint32_t* vtxWord, uint32_t vtxExpected);
volatile uint32_t* PerfVtxWord(uint32_t& expected);
void PerfNoteUniform(bool vertex, uint32_t bytes);
void PerfInfoFill(MlGxmInfo& o);
uint32_t PerfSuggestedRingKb(bool vertex);
void PerfSizingLoad(const char* path);
void PerfSizingSave();
uint32_t PerfSizingKb(bool vertex);
volatile uint32_t* PerfVtxWordBase();
volatile uint32_t* PerfWordBase();
unsigned PerfWordCount();
void WaitCounters(MlGxmWait& o);
float GpuWaitMs();

// ------------------------------------------------------------------------------------------------------------- memory (gxm_mem.cpp)
enum PoolKind : uint8_t { POOL_CDRAM = 0, POOL_LPDDR = 1, POOL_COUNT };
struct Mem {
    void* ptr = nullptr;
    uint32_t off = 0, size = 0;
    uint8_t pool = 0;
    uint8_t bin = 0;
    explicit operator bool() const { return ptr != nullptr; }
};
constexpr unsigned kFramesInFlight = 3;
constexpr unsigned kFreeLag = kFramesInFlight + 1;
bool MemInit(uint32_t cdramMb, uint32_t lpddrMb);
void MemShutdown();
bool MemAlloc(PoolKind pool, size_t size, size_t align, Mem& out);
void MemFreeLater(Mem& m);
void MemFreeNow(Mem& m);
void MemCollect(uint64_t completedFrame);
void MemStats(uint32_t& cdramUsedKb, uint32_t& lpddrUsedKb, uint32_t& cdramFreeKb);
uint32_t MemLargestFreeKb(PoolKind pool);
void ArenaInit();
void ArenaShutdown();
bool ArenaOwns(const void* p, size_t bytes);
void ArenaFlush(const void* p, size_t bytes);
void ArenaRecycle(NoInitBytes& v, unsigned slot);
void ArenaRestore(NoInitBytes& v);
void BigCopy(void* dst, const void* src, size_t bytes, const uint32_t* want = nullptr);
float BigCopyShare();
void CopyBench();
unsigned FrameSlot();
void* UsseAlloc(bool fragment, uint32_t size, uint32_t& offset);

// ------------------------------------------------------------------------------------------------------------- shaders (gxm_shader.cpp)
struct UniformSlot {
    int16_t wordOffset = -1;
    uint16_t rows = 0;
    bool half = false;
};
enum : int { US_PROJ, US_MV, US_TM, US_PTM, US_PAL, US_LT, US_TEV, US_COUNT };
inline uint16_t NextShaderUid() { static uint16_t n = 0; if (++n == 0) n = 1; return n; }
struct Shader {
    const SceGxmProgram* prog = nullptr;
    SceGxmShaderPatcherId id = nullptr;
    bool fragment = false;
    uint16_t vgxId = 0xFFFF;
    uint16_t uid = NextShaderUid();
    uint32_t uniformBytes = 0;
    UniformSlot slot[US_COUNT];
    int8_t samplerUnit[8];
    int16_t attrReg[AT_COUNT];
    uint32_t attrNeed = 0;
    std::vector<uint32_t> shadow;
    uint32_t applied[UB_COUNT];
    uint64_t lastBufStamp = 0;
    bool failed = false;
    bool retryable = false;
    uint8_t tries = 0;
    uint64_t retryAt = 0;
    std::string failText;
    bool hasDiscard = false;
    int16_t util[8];
    bool utilHalf[8] = {};
    int8_t srcUnit = -1;
    uint8_t nMv = 0, nTm = 0, nPtm = 0, nPal = 0, nLt = 0, nTev = 28, texMask = 0;
    bool tevGather = false, ltGather = false;
    uint8_t tevSrc[32] = {}, ltSrc[44] = {};
    bool pending = false;
    uint64_t standInStamp = 0;
    uint64_t cacheHash = 0;
    std::atomic<uint32_t> pendingAsks{0};
    std::atomic<uint32_t> pendingLastMs{0};
};
bool ShaderInit(const MlGxmConfig& cfg);
void ShaderShutdown();
Shader* ShaderGet(const ShaderSource& src);
Shader* ShaderPreload(bool fragment, uint64_t hash);
void ShaderSceneName(char (&out)[64]);
bool ShaderRetry(Shader* sh);
void ShaderNotePendingDraw(Shader* sh);
void ShaderDrainCompleted(double budgetMs = 4.0);
Shader* ShaderGetUtility(const char* name, bool fragment, const char* glslText);
Shader* ShaderGetUtilityCg(const char* name, bool fragment, const char* cgText, bool fastPrec = false);
int ShaderExportPack(const char* path);
int ShaderPrecompileDump(const char* path, void (*progress)(uint32_t done, uint32_t total));
void ShaderStats(uint32_t& compiled, uint32_t& fromCache, uint32_t& fromPack, uint32_t& failed);
// Pack / cache file format: little-endian, 'MLHG' magic (Melee HD GXM).
constexpr uint32_t kCacheMagic = 0x47484C4Du;   // "MLHG"
constexpr uint32_t kCacheVersion = 2;
uint64_t ShaderHash(bool fragment, const char* text, size_t len);

// ------------------------------------------------------------------------------------------------------------- core (gxm_core.cpp)
struct RenderTargetPool;
struct Surface {
    Mem mem;
    SceGxmColorSurface cs;
    SceGxmRenderTarget* rt = nullptr;
    SceGxmTexture tex;
    SceGxmSyncObject* sync = nullptr;
    int w = 0, h = 0, stride = 0;
    bool swizzled = false;
    bool r8 = false;
};
bool CoreInit(const MlGxmConfig& cfg);
void CoreShutdown();
void CoreBeginFrame();
void CoreSceneChanged(uint32_t id);              // game thread: another scene begins (MsaaMatchId / MsaaScreenId, gxm_msaa_policy.h)
void CoreIdleScene();
bool CoreRtWarm(int w, int h, unsigned count, bool efb);
bool CorePatcherRoom();
void EfbDepthLost();
uint8_t* RingAlloc(size_t bytes, size_t align, uint32_t& gpuOffset);
void* RingBase();
bool SceneBegin(bool loadDepth, bool storeDepth);
void SceneEnd(bool finalOfFrame);
bool SceneOpen();
bool SceneIsEfb();
bool SceneHasDepth();
bool CoreIsPowerSuspended();
volatile uint32_t* ReadbackWord(unsigned i);
bool SceneEndNotify(volatile uint32_t* word, uint32_t value);
bool WaitNotificationIrq(const volatile uint32_t* word, uint32_t expected, const char* what);
void CpuRbFlush();
bool SurfaceCreate(Surface& s, int w, int h);
bool SurfaceR8Supported();
void SurfaceDestroy(Surface& s);
bool SceneBeginSurface(Surface& s);
bool SceneBeginSurfaceDepth(Surface& s, bool loadDepth, bool storeDepth);
bool EfbSwapColorTo(Surface& out);
bool EfbSpareFits();
int  MsaaActive();
int  MsaaMax();                                    // the most multisampling this run can use (1 = off for good)
void DisplayBegin();
void DisplayEndAndQueue();
void DisplayRequeueLast();
void WaitIdle();
SceGxmColorSurface* EfbColor();
const SceGxmTexture* EfbTexture();
const SceGxmDepthStencilSurface* EfbDepthSurface();
const void* EfbDepthPtr();
int EfbDepthStride();
bool EfbDepthTiled();
int EfbW();
int EfbH();
void EfbCreate(int efbW, int efbH);
void NoteDrawCounts(uint32_t draws, uint32_t skipped);
void CoreInfo(MlGxmInfo& out);

// ------------------------------------------------------------------------------------------------------------- textures (gxm_tex.cpp)
struct Tex {
    SceGxmTexture gxm;
    Mem mem;
    uint16_t w = 0, h = 0;
    uint8_t levels = 1;
    uint8_t format = 0;
    bool swizzled = false, hasMips = false, autoMip = false, valid = false, alphaOne = false;
    Surface* surf = nullptr;
    uint64_t lastFrame = 0;
    SceGxmTexture drawn, drawnBase;
    uint32_t drawnBits = 0;
    bool drawnOk = false;
};
void TexUploadCmd(const vgx::TexUpload& u);
void TexFree(uint32_t id);
Tex* TexGet(uint32_t id);
Tex* TexCreateTarget(uint32_t id, int w, int h, bool r8 = false);
bool TexReadAlphaOne(Tex& t);
Surface* TexCreateTargetStack(const uint32_t* ids, const int* hs, int n, int w);
Tex* TexSwapTarget(uint32_t id);
void TexShutdown();
const SceGxmTexture* TexWhite();

// ------------------------------------------------------------------------------------------------------------- drawing (gxm_draw.cpp)
void DrawInit();
void DrawShutdown();
void DrawFrameBegin(const CmdBuf& buf);
void DrawFrameEnd(CmdBuf& buf);
void Draw(const CmdBuf& buf, const DrawRec& r, uint32_t idxCountOverride = 0, const uint16_t* idxData = nullptr);
// Active target transform for isolated offscreen passes (CMD_PASS_BEGIN): remaps EFB viewport/scissor to the pass surface.
struct DrawTargetXform {
    bool active = false;
    bool msaa = true;
    int targetW = 0, targetH = 0;
    float ox = 0.f, oy = 0.f;    // EFB origin subtracted before scaling
    float sx = 1.f, sy = 1.f;    // EFB -> target pixel scale
    float dx = 0.f, dy = 0.f;    // target pixel offset (atlas cell origin)
    int clipX0 = 0, clipY0 = 0, clipX1 = 0, clipY1 = 0; // clamp rect in target pixels
};
void DrawSetTargetXform(const DrawTargetXform& xf);
void DrawResetTargetXform();
bool DrawsMergeable(const CmdBuf& buf, const DrawRec& a, uint32_t aIdxCount, const DrawRec& b);
int DrawPairDiffers(const CmdBuf& buf, const DrawRec& a, const DrawRec& b);
bool DrawsSameState(const CmdBuf& buf, const DrawRec& a, const DrawRec& b);
int32_t DrawRebaseDelta(const CmdBuf& buf, const DrawRec& head, const DrawRec& b);
uint16_t* DrawIdxScratch(size_t count);
// What the plan asks of a draw, in one look at its record (DrawClassBegin first, once a plan: it forgets what the programs were)
enum DrawClassBits : uint32_t { DC_REORDER = 1, DC_DISCARD = 2, DC_SORT = 4, DC_ALPHA_READ = 8, DC_COVERS = 16 };
void DrawClassBegin();
uint32_t DrawClass(const DrawRec& r, bool reorder, bool sort);
bool DrawCoversAlpha(const DrawRec& r, int efbW, int efbH);
void DrawSortKey(const DrawRec& r, uint64_t out[2]);
void BufUploadCmd(const vgx::BufUpload& b);
void BufFree(uint32_t id);
bool WarmWaiting();
void WarmNoteRt(int w, int h, unsigned count, bool efb);
extern uint16_t g_warmSerial;
void WarmIdleStep();
void ProgramWarm(const CmdBuf& buf, uint16_t vsId, uint16_t fsId);
void MsaaTwin(int mode);                         // every program made for a 4x picture is also made for this mode (-1: no): the step down then costs nothing
void VariantWarm(const CmdBuf& buf, const VariantCmd& v);
void SetEfbRenderState();
void InvalidateState();
void ScissorMaskBegin();
void ScissorMaskWant(const int c[4]);
void ScissorMaskRestore();
struct UtilQuad {
    Shader* vs = nullptr;
    Shader* fs = nullptr;
    int tw = 0, th = 0;
    float x0 = 0, y0 = 0, x1 = 0, y1 = 0;
    float z = 0;
    float uv[4] = {0, 0, 1, 1};
    const SceGxmTexture* src = nullptr;
    bool linear = true;
    float vsU[2][4] = {};
    float fsU[8][4] = {};
    unsigned fsUCount = 0;
    bool msaa = false;
    bool colorMask = true, alphaMask = true;
    bool depthWrite = false, depthAlways = true;
    bool blend = false;
};
void DrawPipelineCounts(uint32_t& vertex, uint32_t& fragment);
bool DrawAnisoOn();
void UtilInit();
void DrawUtilQuad(const UtilQuad& q);
void RegisterShaderSource(const ShaderSource* s);
Shader* UtilVs(); Shader* UtilFsCopy(); Shader* UtilFsPlain(); Shader* UtilFsPassthrough(); Shader* UtilFsColor();

// ------------------------------------------------------------------------------------------------------------- EFB copies, passes, overlays & Agent 2 extension hooks (gxm_efb.cpp)
// Extension hooks for post-present shaders (EdgeAA + CAS sharpen) and depth copies (Agent 2).
using PresentPostActiveFn = bool (*)(bool wide);
using PresentPostDrawFn = bool (*)(const SceGxmTexture* efbTex, int rtW, int rtH, const float uv[4], int dstX, int dstY, int dstW, int dstH, bool wide);
using DepthCopyFn = bool (*)(const CmdBuf& buf, const CopyTexCmd& c, size_t cmdIndex,
                             const SceGxmDepthStencilSurface* efbDs, const void* efbDepthPtr, int rtW, int rtH, int msaa);
void SetPresentPostHooks(PresentPostActiveFn activeFn, PresentPostDrawFn drawFn);
void SetDepthCopyHook(DepthCopyFn fn);

void PassBegin(const CmdBuf& buf, const PassCmd& ps, size_t cmdIndex);
bool PassActive();
void PassCloseIfOpen();
void CopyTex(const CmdBuf& buf, const CopyTexCmd& c, size_t cmdIndex);
void CopyDisp(const CmdBuf& buf, const CopyDispCmd& c, size_t cmdIndex);
void EfbSetPlan(const CmdBuf& buf, const PlanCmd* cmds, size_t n);
void EfbBeginIfNeeded(const CmdBuf& buf, size_t cmdIndex);
void EfbEndScene();
void EfbSetTarget(const SetTargetCmd& t);
void EfbPresent(const CmdBuf& buf);
void EfbShutdown();
void EfbSchedulePendingClear(const ClearSpec& c, const EfbRect& r);
bool EfbHasPendingClear();
bool EfbSceneFailed();
// Direct-GXM picture & video overlay presentation (BootUI / mid-session shader progress / THP opening movie).
bool PictureSet(const uint32_t* rgba, int w, int h);
bool PictureDraw();
void PictureRelease();
bool PresentVideoOverlay(const MlGxmOverlayDesc& ov);

} } // namespace vgx::gxm
