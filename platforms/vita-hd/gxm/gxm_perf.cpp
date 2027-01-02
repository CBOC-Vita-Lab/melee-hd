// Instrumentation of the GXM back end: per-picture counters, a GPU time estimate from scene-completion notifications, one "[gxm-perf]" log line every
// perf_log_frames pictures (through MlGxmConfig::log, i.e. ux0:data/melee-hd/log.txt on the Vita), and the measured uniform-ring need that sizes the context's
// rings on the next run (gxm_sizing.txt).
//
// GPU time. GXM has no timestamp query, so every scene ends with a SceGxmNotification (a word the GPU sets when the scene's fragment work is done). The words
// are polled (inside Execute, while the render thread waits for a frame fence, and in the display queue callback). A scene's GPU time is taken as
// (time its completion was seen) - max(time it was submitted, time the previous scene's completion was seen); the sum over a picture's scenes is the
// picture's GPU time. Time the GPU is held back by the display
// (a scene that draws into a buffer the panel has not let go of) would be taken out and shown as "held"; it has read 0.0 in every scene measured so far
// (22 Dec: title, menus, a board, two minigames), so the GPU numbers are work. A completion is only seen when somebody looks: without a looker a light picture reads up to a whole frame long ("2 draws,
// 15.3 ms"). The watcher thread (PerfWatchStart, GXM_GPUWATCH=0 off) looks every 0.4 ms while scenes are outstanding.
#include "gxm_test_env.h"
#include "gxm_internal.h"
#include <atomic>
#include <deque>
#include <cstdio>
#include <cstdlib>
#include <algorithm>

namespace vgx { namespace gxm {
void CoreAutoQStep(float gpuMs, int samples, unsigned splits);
const void* SceneHeldBuf();                  // gxm_core.cpp: the display buffer the scene being ended waits for
double BufFreeMs(const void* buf);           // ... when the panel let go of it
namespace {
struct Note { volatile uint32_t* w; uint32_t expect; volatile uint32_t* vw; uint32_t vexpect; double vDone; uint32_t draws; double submitMs; uint8_t kind; bool final; uint8_t samples; uint32_t splits; const void* held; };   // splits: the picture's depth loads + stores (final note)
std::deque<Note> g_notes;
std::atomic<uint32_t> g_noteCount{0};
volatile int g_lock = 0;
std::atomic<bool> g_on{false};
std::atomic<bool> g_autoqTiming{false};
unsigned g_wordNext = 0;
uint32_t g_expectCounter = 0;
double g_prevDone = 0.0, g_frameGpu = 0.0;
double g_kindMs[3] = {0, 0, 0};
// GXM_SCENELOG (test builds: 1): the "[gxm-scenes]" line, GPU ms of each scene of a picture and how much of it went by before the scene's vertex half was done
bool g_sceneLog = false;
unsigned g_vtxNext = 0, g_sceneNo = 0;
constexpr unsigned kSceneMax = 14;
struct SceneRow { double ms = 0, vtx = 0; uint32_t n = 0, draws = 0; uint8_t kind = 0; };
SceneRow g_rows[kSceneMax];
uint32_t g_drawsSeen = 0;
double g_heldMs = 0.0;         // the picture's time on hold for the display (not in the numbers above)
bool g_takeHold = true;        // GXM_GPUHOLD=0: the hold counts as GPU time, as before
double g_gpuLast = 0.0;
std::atomic<uint32_t> g_totBeUs{0}, g_totGpuUs{0}, g_totGpuPics{0};   // since the start, for the picture rate (ml_gxm_stage_us)
// window accumulators (since the last log line)
struct Win {
    uint32_t pics = 0;
    double startMs = 0.0;
    double cpu = 0, cpuMax = 0, gpu = 0, gpuMax = 0, wait = 0, waitMax = 0;
    double kind[3] = {0, 0, 0};
    double held = 0, heldMax = 0;
    uint64_t draws = 0, merged = 0, precomp = 0, sorted = 0, atReordered = 0, skipped = 0, scenes = 0, swaps = 0, copies = 0, uploads = 0, upBytes = 0, uniV = 0, uniF = 0;
    uint64_t depthLoads = 0, depthStores = 0, noDepthScenes = 0, depthSkips = 0, gpuPics = 0;
    uint64_t bufs = 0, bufBytes = 0;
    uint64_t rebased = 0, targetNew = 0, arenaBytes = 0, arenaSkip = 0, clearFwd = 0, copyBatched = 0;
    double ph[CP_COUNT] = {};
    double worstMs = 0; uint64_t worstPic = 0; PerfCounters worst;        // [gxm-peak]: the window's longest picture, and how many were long
    uint32_t over16 = 0, over33 = 0;
} W;
double g_cpuLast = 0, g_cpuAvgShown = 0, g_cpuMaxShown = 0, g_gpuAvgShown = 0, g_gpuMaxShown = 0;
PerfCounters g_lastPc;
uint32_t g_peakV = 0, g_peakF = 0;           // peak bytes of uniform ring one picture reserved
uint32_t g_loadedV = 0, g_loadedF = 0, g_savedV = 0, g_savedF = 0;
std::string g_sizingPath;
int g_logEvery = 300;
uint32_t g_lines = 0;                        // "[gxm-perf]" lines written (PerfLines)

inline void Lock() { while (__sync_lock_test_and_set(&g_lock, 1)) {} }
inline void Unlock() { __sync_lock_release(&g_lock); }

#if ML_GXM_ON_VITA
SceUID g_watchTid = -1;
std::atomic<bool> g_watchRun{false};
int WatchEntry(SceSize, void*) {
    // PerfPoll only try-locks, so this thread (higher priority than the render thread) never spins on a lock its owner cannot release
    while (g_watchRun.load(std::memory_order_relaxed)) {
        const bool active = g_on.load(std::memory_order_relaxed) || g_autoqTiming.load(std::memory_order_relaxed);
        const bool idle = !active || g_noteCount.load(std::memory_order_acquire) == 0u;
        if (!idle) PerfPoll();
        sceKernelDelayThread(!active ? 20000 : (idle ? 1000 : 400));
    }
    return 0;
}
#endif

uint32_t RingKbFor(uint32_t peakBytes, bool vertex) {
    if (!peakBytes) return 0;
    uint64_t kb = (static_cast<uint64_t>(peakBytes) * kFramesInFlight * 5 / 4 + 1023) >> 10;      // a picture's need x frames in flight + 25 %
    kb = (kb + 63) & ~63ull;
    const uint32_t lo = vertex ? 1024u : 512u;
    if (kb < lo) kb = lo;
    if (kb > 8192) kb = 8192;
    return static_cast<uint32_t>(kb);
}
} // namespace

void PerfWatchStart() {
#if ML_GXM_ON_VITA
    const char* e = std::getenv("GXM_GPUWATCH");
    if ((e && std::atoi(e) == 0) || g_watchTid >= 0) return;
    if (!g_on.load(std::memory_order_relaxed) && !g_autoqTiming.load(std::memory_order_relaxed)) return;   // never spawn a 1000 Hz poll thread when neither perf nor AutoQ needs GPU timings
    // core 1 (the back end's): the game's core 0 and the front end's core 2 are the busy ones
    g_watchTid = sceKernelCreateThread("ml_gxm_gpuwatch", WatchEntry, 96, 0x1000, 0, SCE_KERNEL_CPU_MASK_USER_1, nullptr);
    g_watchRun.store(true);
    if (g_watchTid >= 0 && sceKernelStartThread(g_watchTid, 0, nullptr) < 0) { sceKernelDeleteThread(g_watchTid); g_watchTid = -1; }
    if (g_watchTid < 0) Log("[gxm] GPU time watcher thread not started: GPU times are upper bounds");
#endif
}
void PerfWatchStop() {
#if ML_GXM_ON_VITA
    if (g_watchTid < 0) return;
    g_watchRun.store(false);
    sceKernelWaitThreadEnd(g_watchTid, nullptr, nullptr);
    sceKernelDeleteThread(g_watchTid);
    g_watchTid = -1;
#endif
}

void PerfHold(bool on) { if (on) Lock(); else Unlock(); }
uint32_t PerfLines() { return g_lines; }
bool PerfOn() { return g_on.load(std::memory_order_relaxed); }
void PerfAutoQEnable(bool on) {
    g_autoqTiming.store(on, std::memory_order_release);
    if (on) PerfWatchStart();
}

void PerfSizingLoad(const char* path) {
    g_sizingPath = path ? path : "";
    if (g_sizingPath.empty()) return;
    FILE* f = std::fopen(g_sizingPath.c_str(), "r");
    if (!f) return;
    unsigned v = 0, fr = 0;
    char line[128];
    while (std::fgets(line, sizeof line, f)) {
        if (std::sscanf(line, "vertex_kb=%u", &v) == 1) g_loadedV = v;
        if (std::sscanf(line, "fragment_kb=%u", &fr) == 1) g_loadedF = fr;
    }
    std::fclose(f);
    g_savedV = g_loadedV; g_savedF = g_loadedF;
}
uint32_t PerfSizingKb(bool vertex) { return vertex ? g_loadedV : g_loadedF; }
uint32_t PerfSuggestedRingKb(bool vertex) { return RingKbFor(vertex ? g_peakV : g_peakF, vertex); }
void PerfSizingSave() {
    if (g_sizingPath.empty()) return;
    const uint32_t v = std::max(PerfSuggestedRingKb(true), g_loadedV), f = std::max(PerfSuggestedRingKb(false), g_loadedF);   // only ever grows: a quiet scene must not shrink what a busy one needed
    if (!v && !f) return;
    if (v == g_savedV && f == g_savedF) return;
    FILE* fp = std::fopen(g_sizingPath.c_str(), "w");
    if (!fp) return;
    std::fprintf(fp, "vertex_kb=%u\nfragment_kb=%u\n", v, f);
    std::fclose(fp);
    g_savedV = v; g_savedF = f;
}

void PerfInit(const MlGxmConfig& cfg) {
    g_on = cfg.perf_level >= 0;
#ifndef MELEE_VITA_RELEASE      // release: perf stays as configured (off); the env name is not compiled in
    if (const char* p = ML_TEST_ENV("GXM_PROF")) {
        if (*p && *p != '0') g_on = true;
    }
    if (const char* e = ML_TEST_ENV("GXM_PERF")) g_on = std::atoi(e) != 0;
    { const char* e = ML_TEST_ENV("GXM_SCENELOG"); g_sceneLog = g_on && (!e || std::atoi(e) != 0); }
#endif
    g_logEvery = cfg.perf_log_frames > 0 ? cfg.perf_log_frames : 300;
    if (const char* e = ML_TEST_ENV("GXM_PERF_EVERY")) if (std::atoi(e) > 0) g_logEvery = std::atoi(e);      // (test builds: pictures a "[gxm-perf]" line, for the short runs of tools/gpu/vita_bench.txt)
    std::string path = cfg.sizing_path ? cfg.sizing_path : "";
    if (path.empty() && cfg.shader_cache_path) {
        path = cfg.shader_cache_path;
        const size_t slash = path.find_last_of("/:");
        path = slash == std::string::npos ? std::string("gxm_sizing.txt") : path.substr(0, slash + 1) + "gxm_sizing.txt";
    }
    PerfSizingLoad(path.empty() ? nullptr : path.c_str());
    g_notes.clear();
    g_noteCount.store(0u, std::memory_order_release);
    g_wordNext = 0;
    g_prevDone = 0.0;
    g_frameGpu = 0.0;
    g_gpuLast = 0.0;
    for (int k = 0; k < 3; ++k) g_kindMs[k] = 0.0;
    g_autoqTiming.store(false, std::memory_order_release);
    g_heldMs = 0.0;
    if (const char* e = ML_TEST_ENV("GXM_GPUHOLD")) g_takeHold = std::atoi(e) != 0;
    W = Win{};
}
void PerfShutdown() { PerfWatchStop(); PerfSizingSave(); g_notes.clear(); g_noteCount.store(0u, std::memory_order_release); W = Win{}; g_on.store(false, std::memory_order_release); g_autoqTiming.store(false, std::memory_order_release); g_prevDone = 0.0; g_frameGpu = 0.0; g_gpuLast = 0.0; g_heldMs = 0.0; }

volatile uint32_t* PerfNoteWord(uint32_t& expected) {
    if (!g_on.load(std::memory_order_relaxed) && !g_autoqTiming.load(std::memory_order_relaxed)) return nullptr;
    volatile uint32_t* const base = PerfWordBase();
    const unsigned count = PerfWordCount();
    if (!base || !count) return nullptr;
    Lock();
    volatile uint32_t* w = nullptr;
    if (g_notes.size() < count / 2) {         // a word is reused only after as many notes as the ring has: plenty of room
        g_wordNext %= count;
        w = base + g_wordNext;
        g_wordNext = (g_wordNext + 1u) % count;
        expected = ++g_expectCounter | 0x80000000u;      // never 0 (the reset value)
        *w = 0;
    }
    Unlock();
    return w;
}

volatile uint32_t* PerfVtxWord(uint32_t& expected) {
    if (!g_sceneLog || g_noteCount.load(std::memory_order_acquire) >= 28u) return nullptr;       // 56 words: one is used again long after its note is gone
    volatile uint32_t* const w = PerfVtxWordBase() + (g_vtxNext++ % 56u);
    expected = g_vtxNext | 0x40000000u;
    *w = 0;
    return w;
}
void PerfSceneSubmitted(SceneKind kind, bool finalOfFrame, volatile uint32_t* word, uint32_t expected, volatile uint32_t* vtxWord, uint32_t vtxExpected) {
    if (!g_on.load(std::memory_order_relaxed) && !g_autoqTiming.load(std::memory_order_relaxed)) return;
    Lock();
    g_notes.push_back(Note{word, expected, vtxWord, vtxExpected, 0.0, PC.draws - std::min(PC.draws, g_drawsSeen), NowMs(), static_cast<uint8_t>(kind), finalOfFrame, static_cast<uint8_t>(MsaaActive()), PC.depthLoads + PC.depthStores, SceneHeldBuf()});
    g_noteCount.store(static_cast<uint32_t>(g_notes.size()), std::memory_order_release);
    g_drawsSeen = PC.draws;
    Unlock();
}

void PerfPoll() {
    if ((!g_on.load(std::memory_order_relaxed) && !g_autoqTiming.load(std::memory_order_relaxed)) || g_noteCount.load(std::memory_order_acquire) == 0u) return;
    if (__sync_lock_test_and_set(&g_lock, 1)) return;          // somebody else is looking: skip
    double now = -1.0;
    if (g_sceneLog)
        for (Note& n : g_notes) {
            if (!n.vw || n.vDone > 0.0) continue;
            if (*n.vw != n.vexpect) break;
            if (now < 0) now = NowMs();
            n.vDone = now;
        }
    while (!g_notes.empty()) {
        const Note& n = g_notes.front();
        if (!n.w || *n.w != n.expect) break;
        if (now < 0) now = NowMs();
        double start = n.submitMs > g_prevDone ? n.submitMs : g_prevDone;
        if (n.held && g_takeHold) {              // the scene could only start when the panel let go of its buffer
            const double freed = BufFreeMs(n.held);
            if (freed > start && freed < now) { g_heldMs += freed - start; start = freed; }
        }
        double d = now - start;
        if (d < 0) d = 0;
        g_frameGpu += d;
        g_kindMs[n.kind] += d;
        if (g_sceneLog) {
            SceneRow& r = g_rows[std::min(g_sceneNo, kSceneMax - 1)];
            r.ms += d; r.vtx += n.vDone > start ? std::min(d, n.vDone - start) : 0.0; r.draws += n.draws; r.kind = n.kind; ++r.n;
            g_sceneNo = n.final ? 0 : g_sceneNo + 1;
        }
        g_prevDone = now;
        if (n.final) {
            g_gpuLast = g_frameGpu;
            g_totGpuUs.fetch_add(static_cast<uint32_t>(g_frameGpu * 1000.0), std::memory_order_relaxed);
            g_totGpuPics.fetch_add(1, std::memory_order_relaxed);
            const double autoqMs = g_kindMs[SK_EFB] + g_kindMs[SK_COPY];
            if (g_on) {
                W.gpu += g_frameGpu; if (g_frameGpu > W.gpuMax) W.gpuMax = g_frameGpu;
                for (int k = 0; k < 3; ++k) { W.kind[k] += g_kindMs[k]; g_kindMs[k] = 0; }
                W.held += g_heldMs; if (g_heldMs > W.heldMax) W.heldMax = g_heldMs;
                ++W.gpuPics;
            } else {
                for (int k = 0; k < 3; ++k) g_kindMs[k] = 0;
            }
            if (g_autoqTiming) {
                CoreAutoQStep(static_cast<float>(autoqMs), n.samples, n.splits);
            }
            g_frameGpu = 0; g_heldMs = 0;
        }
        g_notes.pop_front();
    }
    g_noteCount.store(static_cast<uint32_t>(g_notes.size()), std::memory_order_release);
    __sync_lock_release(&g_lock);
}

void PerfNoteUniform(bool vertex, uint32_t bytes) { if (vertex) PC.uniV += bytes; else PC.uniF += bytes; }

void PerfFrameBegin() {
    PC = PerfCounters{};
    g_drawsSeen = 0;
    if (g_on && W.pics == 0 && W.startMs <= 0.0) W.startMs = NowMs();
}

void PerfFrameEnd(double cpuMs) {
    g_lastPc = PC;
    g_cpuLast = cpuMs;
    { const double w = cpuMs - GpuWaitMs(); if (w > 0.0) g_totBeUs.fetch_add(static_cast<uint32_t>(w * 1000.0), std::memory_order_relaxed); }
    if (PC.uniV > g_peakV) g_peakV = PC.uniV;
    if (PC.uniF > g_peakF) g_peakF = PC.uniF;
    if (!g_on) return;
    PerfPoll();
    ++W.pics;
    W.cpu += cpuMs; if (cpuMs > W.cpuMax) W.cpuMax = cpuMs;
    g_drawProf.made += PC.pcMade;
    if (cpuMs > 16.7) ++W.over16;
    if (cpuMs > 33.3) ++W.over33;
    if (g_cpuSplit && cpuMs > W.worstMs) { W.worstMs = cpuMs; W.worstPic = G.frame; W.worst = PC; }
    const double wait = GpuWaitMs();
    W.wait += wait; if (wait > W.waitMax) W.waitMax = wait;
    W.draws += PC.draws; W.merged += PC.mergedAway; W.precomp += PC.precomputed; W.sorted += PC.sorted; W.atReordered += PC.atReordered; W.skipped += PC.drawsSkipped;
    W.scenes += PC.scenes; W.swaps += PC.swaps; W.copies += PC.copies; W.uploads += PC.uploads; W.upBytes += PC.uploadBytes;
    W.uniV += PC.uniV; W.uniF += PC.uniF; W.depthLoads += PC.depthLoads; W.depthStores += PC.depthStores; W.noDepthScenes += PC.copyNoDepth; W.depthSkips += PC.depthStoresAvoided;
    W.rebased += PC.rebased; W.targetNew += PC.targetNew; W.arenaBytes += PC.arenaBytes; W.arenaSkip += PC.arenaSkip; W.bufs += PC.bufUploads; W.bufBytes += PC.bufBytes; W.clearFwd += PC.clearFwd; W.copyBatched += PC.copyBatched;
    for (int k = 0; k < CP_COUNT; ++k) W.ph[k] += PC.ph[k];
    if (static_cast<int>(W.pics) < g_logEvery) return;
    const double nowMs = NowMs();
    const double wallMs = W.startMs > 0.0 ? (nowMs - W.startMs) : 0.0;
    const double n = W.pics, g = W.gpuPics ? static_cast<double>(W.gpuPics) : 1.0;
    const double fps = wallMs > 0.0 ? (n * 1000.0 / wallMs) : 0.0;
    uint32_t usedKb, lpKb, freeKb;
    MemStats(usedKb, lpKb, freeKb);
    char line[500];
    std::snprintf(line, sizeof line,
        "[gxm-perf] %u pics (%.1f fps): cpu %.1f avg %.1f max ms | gpu %.1f avg %.1f max ms (efb %.1f copy %.1f disp %.1f), wait %.1f avg %.1f max | draws %.0f (-%.0f merged, %.0f precomp, %.0f sorted, %.0f at-hsr, %.1f skipped) scenes %.1f (swaps %.2f, copies %.1f, no-depth %.1f, depth ld/st/skip %.2f/%.2f/%.2f) | uploads %.1f/%.0fKB | uni v%.0f f%.0fKB | cdram free %uMB msaa %dx | held %.1f avg %.1f max, clears forwarded %.2f, copies batched %.1f",
        W.pics, fps, W.cpu / n, W.cpuMax, W.gpu / g, W.gpuMax, W.kind[0] / g, W.kind[1] / g, W.kind[2] / g, W.wait / n, W.waitMax,
        W.draws / n, W.merged / n, W.precomp / n, W.sorted / n, W.atReordered / n, W.skipped / n, W.scenes / n, W.swaps / n, W.copies / n, W.noDepthScenes / n, W.depthLoads / n, W.depthStores / n, W.depthSkips / n,
        W.uploads / n, W.upBytes / n / 1024.0, W.uniV / n / 1024.0, W.uniF / n / 1024.0, freeKb >> 10, MsaaActive(), W.held / g, W.heldMax, W.clearFwd / n, W.copyBatched / n);
    Log("%s", line);
    ++g_lines;
    if (g_sceneLog) {
        int o = std::snprintf(line, sizeof line, "[gxm-scenes] GPU ms a picture (of it before the vertex half was done), draws:");
        Lock();
        for (unsigned i = 0; i < kSceneMax && o > 0 && o < static_cast<int>(sizeof line) - 60; ++i) {
            const SceneRow& r = g_rows[i];
            if (r.n) o += std::snprintf(line + o, sizeof line - static_cast<size_t>(o), " | %s %.2f (%.2f) %.0f", r.kind == SK_EFB ? "efb" : r.kind == SK_COPY ? "copy" : "disp", r.ms / g, r.vtx / g, r.draws / static_cast<double>(r.n));
        }
        for (SceneRow& r : g_rows) r = SceneRow{};
        Unlock();
        Log("%s", line);
    }
    if (g_cpuSplit) {   // CPU ms per picture (wall time: preemption on the shared core counts); draws = what the other phases leave of exec (copy holds its own scenes)
        const double* p = W.ph;
        const double rest = p[CP_WALL] - p[CP_BEGIN] - p[CP_SHADER] - p[CP_PLAN] - p[CP_ARENA] - p[CP_UPLOAD] - p[CP_COPY];
        std::snprintf(line, sizeof line,
            "[gxm-cpu] exec %.2f = begin %.2f + arena %.2f (%.0fKB, %.0f left out, helper %.0f%%) + shaders %.2f + plan %.2f + upload %.2f (of it %.0f mesh buffers, %.0fKB: %.2f) + copy %.2f (%.1f new targets) + draws+efb %.2f | all scenes: begin %.2f end %.2f | disp %.2f | rebased %.1f",
            p[CP_WALL] / n, p[CP_BEGIN] / n, p[CP_ARENA] / n, W.arenaBytes / n / 1024.0, W.arenaSkip / n / 1024.0, BigCopyShare(), p[CP_SHADER] / n, p[CP_PLAN] / n, p[CP_UPLOAD] / n, W.bufs / n, W.bufBytes / n / 1024.0, p[CP_BUFUP] / n, p[CP_COPY] / n, W.targetNew / n,
            rest / n, p[CP_SCENE_BEGIN] / n, p[CP_SCENE_END] / n, p[CP_DISP] / n, W.rebased / n);
        Log("%s", line);
    }
    if (g_cpuSplit && W.worstMs > 0.0) {      // what the longest picture was made of (ms), so that a scene start's peak has a name
        const PerfCounters& c = W.worst;
        const double* p = c.ph;
        const double rest = p[CP_WALL] - p[CP_BEGIN] - p[CP_SHADER] - p[CP_PLAN] - p[CP_ARENA] - p[CP_UPLOAD] - p[CP_COPY] - p[CP_REG] - p[CP_PATCH];
        std::snprintf(line, sizeof line,
            "[gxm-peak] longest %.1f ms (picture %llu; over 16.7 ms: %u, over 33 ms: %u): begin %.1f arena %.1f (%u KB) shaders %.1f plan %.1f | textures %.1f (%u, %u KB) buffers %.1f (%u, %u KB) | new shaders %.1f (%u) programs %.1f (%u) | copy %.1f, of it render targets %.1f (%u), new surfaces %u | %u draws and the rest %.1f",
            W.worstMs, static_cast<unsigned long long>(W.worstPic), W.over16, W.over33, p[CP_BEGIN], p[CP_ARENA], c.arenaBytes >> 10, p[CP_SHADER], p[CP_PLAN],
            std::max(0.0, p[CP_UPLOAD] - p[CP_BUFUP]), c.uploads, c.uploadBytes >> 10, p[CP_BUFUP], c.bufUploads, c.bufBytes >> 10, p[CP_REG], c.shaderRegs, p[CP_PATCH], c.patched, p[CP_COPY], p[CP_RT], c.rtMade, c.targetNew, c.draws, rest);
        Log("%s", line);
    }
    if (g_cpuSplit && g_drawProf.n) {
        const DrawProf& d = g_drawProf;
        const double k = 1000.0 / d.n;
        std::snprintf(line, sizeof line, "[gxm-draw] us per draw (%u sampled): look-up %.2f state %.2f uniform values %.2f programs+upload %.2f textures %.2f submit %.2f", d.n,
                      d.ms[0] * k, d.ms[1] * k, d.ms[2] * k, d.ms[3] * k, d.ms[4] * k, d.ms[5] * k);
        Log("%s", line);
        const double q = d.pairs ? 100.0 / d.pairs : 0.0;
        std::snprintf(line, sizeof line, "[gxm-draw] neighbours apart by (%%): shader %.0f, vertex buffer %.0f, render state %.0f, texture %.0f, matrix %.0f, TEV constants %.0f, light %.0f, texture matrix %.0f, indices only %.0f; nothing %.0f | draw records made %.1f a picture",
                      d.why[1] * q, d.why[2] * q, d.why[3] * q, d.why[4] * q, d.why[5] * q, d.why[6] * q, d.why[7] * q, d.why[8] * q, d.why[9] * q, d.why[0] * q, d.made / n);
        Log("%s", line);
        g_drawProf = DrawProf{};
    }
    g_cpuAvgShown = W.cpu / n; g_cpuMaxShown = W.cpuMax; g_gpuAvgShown = W.gpu / g; g_gpuMaxShown = W.gpuMax;
    W = Win{};
    W.startMs = nowMs;
    PerfSizingSave();
}

void PerfInfoFill(MlGxmInfo& o) {
    o.draws_last_frame = g_lastPc.draws;
    o.scenes_last_frame = g_lastPc.scenes;
    o.draws_skipped_last_frame = g_lastPc.drawsSkipped;
    o.cpu_ms_last = static_cast<float>(g_cpuLast); o.cpu_ms_avg = static_cast<float>(g_cpuAvgShown); o.cpu_ms_max = static_cast<float>(g_cpuMaxShown);
    o.gpu_ms_last = static_cast<float>(g_gpuLast); o.gpu_ms_avg = static_cast<float>(g_gpuAvgShown); o.gpu_ms_max = static_cast<float>(g_gpuMaxShown);
    o.uploads_last_frame = g_lastPc.uploads; o.upload_kb_last_frame = g_lastPc.uploadBytes >> 10;
    o.merged_draws_last_frame = g_lastPc.mergedAway; o.precomputed_draws_last_frame = g_lastPc.precomputed; o.sorted_draws_last_frame = g_lastPc.sorted;
    o.uniform_vertex_kb_last_frame = g_lastPc.uniV >> 10; o.uniform_fragment_kb_last_frame = g_lastPc.uniF >> 10;
    o.swaps_total = g_totalSwaps; o.copies_total = g_totalCopies;
}

} } // namespace vgx::gxm

// Any thread; sums since the start: the back end's own time, the GPU's (its waits for the panel taken out) and the pictures the GPU's was measured on.
extern "C" void ml_gxm_stage_us(uint32_t* backEnd, uint32_t* gpu, uint32_t* gpuPics) {
    *backEnd = vgx::gxm::g_totBeUs.load(std::memory_order_relaxed);
    *gpu = vgx::gxm::g_totGpuUs.load(std::memory_order_relaxed);
    *gpuPics = vgx::gxm::g_totGpuPics.load(std::memory_order_relaxed);
}
