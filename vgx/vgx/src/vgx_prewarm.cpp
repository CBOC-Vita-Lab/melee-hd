// vgx_prewarm.cpp - see vgx_prewarm.h.
#include "vgx_prewarm.h"
#include "vgx_state.h"

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#ifdef __vita__
#include <psp2/kernel/processmgr.h>
#endif

extern "C" void port_log_summary(const char* fmt, ...) __attribute__((weak, format(printf, 1, 2)));

static std::atomic<int> g_hold{0};
extern "C" int melee_prewarm_mode(void) {
    const char* e = std::getenv("GXV_PREWARM");   // (asked once a match, on the game thread: a MELEE_AB arm can change it between matches)
    return e && *e ? static_cast<int>(std::strtol(e, nullptr, 0)) : 3;
}
extern "C" void melee_prewarm_hold(int on) { g_hold.store(on ? 1 : 0, std::memory_order_relaxed); }
extern "C" int melee_prewarm_holding(void) { return g_hold.load(std::memory_order_relaxed); }

#if defined(PORT_LOGGING) && !PORT_LOGGING
extern "C" void melee_hitch_mark(const char*) {}
extern "C" void melee_hitch_scene(int) {}
extern "C" void melee_hitch_game(int) {}
extern "C" void melee_hitch_copy(void) {}
extern "C" void melee_hitch_poll(void) {}
#else

extern "C" uint64_t vgx_tex_decode_us(void);
extern "C" int64_t port_thread_cpu_us(void) __attribute__((weak));
extern "C" uint64_t melee_vita_disc_wait_us(void) __attribute__((weak));   // (os.c: what the game thread has waited for the disc and the sound memory so far)

namespace vgx::prewarm {
int g_report = -1;
uint64_t g_beFrame = 0;
bool ReportSlow() {
    const char* e = std::getenv("MELEE_HITCH");
#ifdef __vita__
    g_report = e && *e ? std::atoi(e) : 1;   // (console test builds: always in the log)
#else
    g_report = e && *e ? std::atoi(e) : 0;
#endif
    if (g_report < 0) g_report = 0;
    return g_report > 0;
}
namespace {
int64_t NowUs() {
#ifdef __vita__
    return static_cast<int64_t>(sceKernelGetProcessTimeWide());
#else
    timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
#endif
}
int64_t CpuUs() {
    if (port_thread_cpu_us) return port_thread_cpu_us();
#ifdef __vita__
    return 0;
#else
    timespec ts;
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);
    return static_cast<int64_t>(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
#endif
}
__attribute__((format(printf, 1, 2))) void Say(const char* fmt, ...) {
    char b[1000];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (port_log_summary) port_log_summary("%s", b);
    else std::fprintf(stderr, "%s\n", b);
}

// ---- one picture's three records.  A record is written by one thread and read by the back end's when the picture has been shown (all three are older then).
constexpr uint32_t kRing = 256;   // pictures: four seconds at 60 (the report is written every two)
struct GameRec { std::atomic<uint64_t> frame{0}; uint32_t ticks = 0, tickUs = 0, drawUs = 0, otherUs = 0, discUs = 0; uint8_t held = 0; };
struct FeRec { std::atomic<uint64_t> frame{0}; uint32_t cpuUs = 0, decUs = 0, dlUs = 0; uint16_t tex = 0, dl = 0, shaders = 0, bufs = 0; uint32_t texKiB = 0, bufKiB = 0; };
struct BeRec { std::atomic<uint64_t> frame{0}; BeCost c; };
GameRec g_game[kRing];
FeRec g_fe[kRing];
BeRec g_be[kRing];

// ---- the game thread
uint64_t s_copies = 0;            // display copies written so far (the next picture's number is s_copies + 1: vgx's g_frame counts them from 1)
uint32_t s_ticks = 0, s_tickUs = 0, s_drawUs = 0;
int64_t s_phaseT0 = 0, s_lastCopy = 0;
uint64_t s_disc0 = 0;
struct Mark { const char* what; int64_t us; };
constexpr int kMarks = 48;
Mark s_marks[kMarks];
std::atomic<int> s_markN{0};
std::atomic<int64_t> g_sceneT0{0};   // the match's loop started (0: no match runs)
std::atomic<uint32_t> g_sceneSerial{0};

// ---- pictures on their way to the panel (back end -> display queue thread) and late ones on their way to the report
std::atomic<uint32_t> g_qHead{0}, g_qTail{0};
uint64_t g_q[16];
struct Late { uint64_t frame; uint32_t gap; int64_t us; };
constexpr uint32_t kLate = 128;
std::atomic<uint32_t> g_lateHead{0}, g_lateTail{0};
Late g_late[kLate];
std::atomic<uint32_t> g_gaps[4];     // pictures shown for 1 / 2 / 3 / 4+ refreshes' distance since the match began

// ---- the first-use work, summed by the back end's thread: [0] the match's own pictures, [1] the prewarm pictures
struct Sums {
    uint32_t pics = 0, prog = 0, shad = 0, tex = 0, buf = 0, dl = 0, objs = 0;
    double progMs = 0, shadMs = 0, texMs = 0, bufMs = 0, decMs = 0, dlMs = 0, texKiB = 0, beMs = 0;
    void Add(const FeRec* f, const BeCost& c) {
        ++pics; prog += c.progs; shad += c.shaders; tex += c.texs; buf += c.bufs; objs += c.objs;
        progMs += c.progMs; shadMs += c.shaderMs; texMs += c.texMs; bufMs += c.bufMs; texKiB += c.texKiB; beMs += c.ms;
        if (f) { dl += f->dl; decMs += f->decUs / 1000.0; dlMs += f->dlUs / 1000.0; }
    }
};
Sums g_sums[2];
uint32_t g_beScene = 0;
// a finished match's totals, kept for the report's thread (the next match's may have begun by then)
struct Done { uint32_t gaps[4]; Sums sums[2]; };
Done g_done;
std::atomic<int> g_doneSet{0};
// ---- the report's thread only (the watchdog's on the console: a line goes to the memory card, which no render thread may wait for)
uint32_t s_repScene = 0, s_lines2 = 0, s_lines3 = 0, s_said = 0;
uint32_t s_cause[4] = {0, 0, 0, 0};   // late pictures by the stage that took longest: game thread, front end, back end, none over a refresh

template <class R> const R* Find(const R* ring, uint64_t frame) {
    const R& r = ring[frame % kRing];
    return r.frame.load(std::memory_order_acquire) == frame ? &r : nullptr;
}
void Describe(char* out, size_t cap, uint64_t frame) {
    const GameRec* g = Find(g_game, frame);
    const FeRec* f = Find(g_fe, frame);
    const BeRec* b = Find(g_be, frame);
    size_t n = 0;
    const auto add = [&](const char* fmt, auto... a) {
        if (n < cap) { const int k = std::snprintf(out + n, cap - n, fmt, a...); if (k > 0) n += static_cast<size_t>(k); }
    };
    if (g) add("game %.1f ms (%u ticks %.1f, draw %.1f, waits and rest %.1f, disc wait %.1f)", (g->tickUs + g->drawUs + g->otherUs) / 1000.0, g->ticks, g->tickUs / 1000.0, g->drawUs / 1000.0,
               g->otherUs / 1000.0, g->discUs / 1000.0);
    if (f) add(" | front end cpu %.1f ms (textures %u: decode %.1f; lists built %u: %.1f; shader texts %u; static buffers %u, %u KiB)", f->cpuUs / 1000.0, f->tex, f->decUs / 1000.0, f->dl,
               f->dlUs / 1000.0, f->shaders, f->bufs, f->bufKiB);
    if (b) {
        const BeCost& c = b->c;
        const double other = c.ms - c.progMs - c.shaderMs - c.texMs - c.bufMs - c.presentMs - c.beginMs;
        add(" | back end %.1f ms (programs %u: %.1f; shaders %u: %.1f; textures %u, %u KiB: %.1f; buffers %u, %u KiB: %.1f; targets %u: %.1f; compiler %.1f; frees %u; present %.1f; frame start %.1f; "
            "GPU waits %.1f; %u draws and the rest %.1f)", c.ms, c.progs, c.progMs, c.shaders, c.shaderMs, c.texs, c.texKiB, c.texMs, c.bufs, c.bufKiB, c.bufMs, c.objs, c.objMs, c.compilerMs, c.frees,
            c.presentMs, c.beginMs, c.waitMs, c.draws, other > 0 ? other : 0.0);
    }
    if (n >= cap && cap) out[cap - 1] = 0;
}
int CauseOf(uint64_t frame) {
    const GameRec* g = Find(g_game, frame);
    const FeRec* f = Find(g_fe, frame);
    const BeRec* b = Find(g_be, frame);
    const double ms[3] = {g ? (g->tickUs + g->drawUs) / 1000.0 : 0.0, f ? f->cpuUs / 1000.0 : 0.0, b ? b->c.ms - b->c.presentMs : 0.0};
    int k = 0;
    if (ms[1] > ms[k]) k = 1;
    if (ms[2] > ms[k]) k = 2;
    return ms[k] >= 15.5 ? k : 3;
}
void Summary(const char* when, const uint32_t gaps[4], const Sums sums[2]) {
    Say("[HITCH] %s: pictures that came 1 / 2 / 3 / 4+ refreshes after the one before: %u / %u / %u / %u; the late ones' slowest part: game thread %u, front end %u, back end %u, none over a "
        "refresh %u", when, gaps[0], gaps[1], gaps[2], gaps[3], s_cause[0], s_cause[1], s_cause[2], s_cause[3]);
    for (int k = 1; k >= 0; --k) {
        const Sums& s = sums[k];
        if (s.pics)
            Say("[HITCH] %s: first-use work in the %u %s: programs %u (%.0f ms), shaders %u (%.0f ms), textures %u (%.0f KiB; decode %.0f ms, upload %.0f ms), lists built %u (%.0f ms), static buffers "
                "%u (%.0f ms), render targets %u; back end %.0f ms in all", when, s.pics, k ? "prewarm pictures" : "pictures of the match", s.prog, s.progMs, s.shad, s.shadMs, s.tex, s.texKiB,
                s.decMs, s.texMs, s.dl, s.dlMs, s.buf, s.bufMs, s.objs, s.beMs);
    }
}
void Timeline() {
    const int n = s_markN.load(std::memory_order_acquire);
    if (n <= 0) return;
    const int64_t t0 = s_marks[0].us;
    char b[900];
    size_t k = 0;
    for (int i = 0; i < n && k + 80 < sizeof b; ++i)
        k += static_cast<size_t>(std::snprintf(b + k, sizeof b - k, "%s%s +%.0f", i ? ", " : "", s_marks[i].what, (s_marks[i].us - t0) / 1000.0));
    Say("[HITCH] match start timeline (ms): %s", b);
}
} // namespace

void FePictureSlow(uint64_t frame) {
    static int64_t cpu0 = 0;
    static uint64_t dec0 = 0, dl0[2] = {0, 0};
    const stats::Frame& s = stats::Cur();
    FeRec& r = g_fe[frame % kRing];
    r.frame.store(0, std::memory_order_relaxed);
    const int64_t cpu = CpuUs();
    const uint64_t dec = vgx_tex_decode_us();
    uint64_t dl[2] = {0, 0};
    DlBuildCounters(dl);
    r.cpuUs = static_cast<uint32_t>(cpu - cpu0);
    r.decUs = static_cast<uint32_t>(dec - dec0);
    r.dlUs = static_cast<uint32_t>((dl[0] - dl0[0]) / 1000u);
    r.dl = static_cast<uint16_t>(s.dlBuild ? s.dlBuild : dl[1] - dl0[1]);
    r.tex = static_cast<uint16_t>(s.texUploads);
    r.texKiB = s.texUploadBytes >> 10;
    r.shaders = static_cast<uint16_t>(s.shadersVs + s.shadersFs);
    r.bufs = static_cast<uint16_t>(s.bufUploads);
    r.bufKiB = s.bufUploadBytes >> 10;
    cpu0 = cpu; dec0 = dec; dl0[0] = dl[0]; dl0[1] = dl[1];
    r.frame.store(frame, std::memory_order_release);
}

void BeSwappedSlow() {
    const uint32_t h = g_qHead.load(std::memory_order_relaxed);
    if (h - g_qTail.load(std::memory_order_acquire) >= 16u) return;
    g_q[h % 16u] = g_beFrame;
    g_qHead.store(h + 1u, std::memory_order_release);
}
void PanelTookSlow(uint32_t vc) {
    static uint32_t lastVc = 0;
    static bool have = false;
    const uint32_t t = g_qTail.load(std::memory_order_relaxed);
    if (t == g_qHead.load(std::memory_order_acquire)) { have = false; return; }   // (not a picture of the game's: a loading screen)
    const uint64_t frame = g_q[t % 16u];
    g_qTail.store(t + 1u, std::memory_order_release);
    static uint32_t scene = 0;
    const uint32_t nowScene = g_sceneSerial.load(std::memory_order_relaxed);
    if (nowScene != scene) { scene = nowScene; have = false; }   // (a match's first picture follows the load)
    const uint32_t gap = have ? vc - lastVc : 1u;
    have = true;
    lastVc = vc;
    if (!g_sceneT0.load(std::memory_order_relaxed)) return;
    g_gaps[gap <= 1u ? 0 : gap == 2u ? 1 : gap == 3u ? 2 : 3].fetch_add(1, std::memory_order_relaxed);
    if (gap <= 1u) return;
    const uint32_t h = g_lateHead.load(std::memory_order_relaxed);
    if (h - g_lateTail.load(std::memory_order_acquire) >= kLate) return;
    g_late[h % kLate] = Late{frame, gap, NowUs()};
    g_lateHead.store(h + 1u, std::memory_order_release);
}

void BePictureSlow(uint64_t frame, const BeCost& c) {
    BeRec& r = g_be[frame % kRing];
    r.frame.store(0, std::memory_order_relaxed);
    r.c = c;
    r.frame.store(frame, std::memory_order_release);
    const uint32_t scene = g_sceneSerial.load(std::memory_order_relaxed);
    if (scene != g_beScene) { g_beScene = scene; g_sums[0] = g_sums[1] = Sums(); }
    if (!g_sceneT0.load(std::memory_order_acquire)) return;
    const GameRec* g = Find(g_game, frame);
    const FeRec* f = Find(g_fe, frame);
    g_sums[g && g->held ? 1 : 0].Add(f, c);
#ifndef __vita__
    if (g_report >= 2)
        Say("[HITCHCSV] %llu,%d,%u,%.2f,%.2f,%.2f,%u,%.2f,%u,%.2f,%u,%u,%u,%.2f,%u,%.2f,%u,%.2f,%u,%u,%.2f,%u,%u,%.2f,%u,%u", static_cast<unsigned long long>(frame), g ? g->held : 0,
            g ? g->ticks : 0u, g ? g->tickUs / 1000.0 : 0.0, g ? g->drawUs / 1000.0 : 0.0, f ? f->cpuUs / 1000.0 : 0.0, f ? f->tex : 0u, f ? f->decUs / 1000.0 : 0.0, f ? f->dl : 0u,
            f ? f->dlUs / 1000.0 : 0.0, f ? f->shaders : 0u, f ? f->bufs : 0u, f ? f->bufKiB : 0u, c.ms, c.progs, c.progMs, c.shaders, c.shaderMs, c.texs, c.texKiB, c.texMs, c.bufs, c.bufKiB,
            c.bufMs, c.objs, c.draws);
#endif
}
} // namespace vgx::prewarm

using namespace vgx::prewarm;
extern "C" void melee_hitch_mark(const char* what) {
    if (!ReportOn()) return;
    const int n = s_markN.load(std::memory_order_relaxed);
    if (n >= kMarks) return;
    s_marks[n] = Mark{what, NowUs()};
    s_markN.store(n + 1, std::memory_order_release);
}
extern "C" void melee_hitch_scene(int in_match) {
    if (!ReportOn()) return;
    if (!in_match) {
        if (g_sceneT0.load(std::memory_order_relaxed) && !g_doneSet.load(std::memory_order_acquire)) {
            for (int i = 0; i < 4; ++i) g_done.gaps[i] = g_gaps[i].load(std::memory_order_relaxed);
            g_done.sums[0] = g_sums[0];
            g_done.sums[1] = g_sums[1];
            g_doneSet.store(1, std::memory_order_release);
        }
        g_sceneT0.store(0, std::memory_order_release);
        s_markN.store(0, std::memory_order_relaxed);
        return;
    }
    for (auto& g : g_gaps) g.store(0, std::memory_order_relaxed);
    g_sceneSerial.fetch_add(1, std::memory_order_relaxed);
    g_sceneT0.store(NowUs(), std::memory_order_release);
}
extern "C" void melee_hitch_game(int phase) {
    if (!ReportOn()) return;
    if (phase == 3) { ++s_ticks; return; }
    const int64_t now = NowUs();
    if (phase == 1) s_tickUs += static_cast<uint32_t>(now - s_phaseT0);
    else if (phase == 2) s_drawUs += static_cast<uint32_t>(now - s_phaseT0);
    s_phaseT0 = now;
}
extern "C" void melee_hitch_copy(void) {
    if (!ReportOn()) { ++s_copies; return; }
    const int64_t now = NowUs();
    const uint64_t disc = melee_vita_disc_wait_us ? melee_vita_disc_wait_us() : 0;
    const uint64_t frame = ++s_copies;
    GameRec& r = g_game[frame % kRing];
    r.frame.store(0, std::memory_order_relaxed);
    const uint32_t all = static_cast<uint32_t>(now - s_lastCopy);
    r.ticks = s_ticks;
    r.tickUs = s_tickUs;
    r.drawUs = s_drawUs;
    r.otherUs = all > s_tickUs + s_drawUs ? all - s_tickUs - s_drawUs : 0u;
    r.discUs = static_cast<uint32_t>(disc - s_disc0);
    r.held = static_cast<uint8_t>(melee_prewarm_holding());
    r.frame.store(frame, std::memory_order_release);
    s_ticks = s_tickUs = s_drawUs = 0;
    s_lastCopy = now;
    s_disc0 = disc;
}
// The report's thread (the console's watchdog, every 2 s): what the others left is put into words here.
extern "C" void melee_hitch_poll(void) {
    if (!ReportOn()) return;
    const int64_t t0 = g_sceneT0.load(std::memory_order_acquire);
    const uint32_t scene = g_sceneSerial.load(std::memory_order_relaxed);
    char text[900];
    uint32_t t = g_lateTail.load(std::memory_order_relaxed);
    while (t != g_lateHead.load(std::memory_order_acquire)) {
        const Late l = g_late[t % kLate];
        g_lateTail.store(++t, std::memory_order_release);
        ++s_cause[CauseOf(l.frame)];
        uint32_t& used = l.gap >= 3u ? s_lines3 : s_lines2;
        if (++used > 40u) continue;   // (a match's log stays readable; the summary has the counts)
        Describe(text, sizeof text, l.frame);
        Say("[HITCH] +%.2f s: picture %llu came %u refreshes after the one before: %s", t0 ? (l.us - t0) / 1e6 : 0.0, static_cast<unsigned long long>(l.frame), l.gap, text);
    }
    if (g_doneSet.load(std::memory_order_acquire)) {
        Summary("match over", g_done.gaps, g_done.sums);
        g_doneSet.store(0, std::memory_order_release);
        s_cause[0] = s_cause[1] = s_cause[2] = s_cause[3] = 0;
        s_lines2 = s_lines3 = s_said = 0;
    }
    if (scene != s_repScene) { s_repScene = scene; s_lines2 = s_lines3 = s_said = 0; }
    if (!t0) return;
    const int64_t sec = (NowUs() - t0) / 1000000;
    const uint32_t due = sec < 10 ? 0u : 1u + static_cast<uint32_t>((sec - 10) / 30);   // (at +10 s, then every 30 s)
    if (due <= s_said) return;
    if (s_said == 0) Timeline();
    s_said = due;
    uint32_t gaps[4];
    for (int i = 0; i < 4; ++i) gaps[i] = g_gaps[i].load(std::memory_order_relaxed);
    std::snprintf(text, sizeof text, "the match's first %lld s", static_cast<long long>(sec));
    const Sums sums[2] = {g_sums[0], g_sums[1]};
    Summary(text, gaps, sums);
}
#endif
