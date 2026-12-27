// GXV_FEPROF: a readable profile of the front end (the thread that runs ProcessStream), for the console log and the host.
//
//   GXV_FEPROF=1   (default off; with it off every hook below is the knob test FeScope already made: no extra cost)
//                  SAMPLING profile, for the console: the front end only stores which class it is in (a few instructions per scope or command class
//                  change, no clock read); a sampler thread looks at that every ~100 us and counts. Time per class (EXCLUSIVE: charged to the innermost
//                  class), counts per class, the display-list cache's outcomes and refusals, draw-merge reasons, the 10 display lists / draws that took the
//                  longest. It keeps the console's own paths (runs of state commands go through StateRun / the no-op loops as they always do).
//   GXV_FEPROF=2   =1 plus the repeat-write census: every BP / CP / XF write is compared with what the register holds (how many changed nothing); for that
//                  every command goes through the general loop (no StateRun, no no-op loops), so the times are those of the slower path: use =1 for time.
//   GXV_FEPROF=3   EXACT profile: the clock is read at every class change (vgx_feprof.h Open / Close / Cmd). The numbers are exact but the profiler is not
//                  free (the first line says how many reads a frame and what one costs): for the host, and for checking =1 against it. =4: =3 plus the census.
//   GXV_FEPROF_SEC=<n>  seconds between reports (default 2).  GXV_FEPROF_US=<n>  the sampler's period (default 100 us).
//
// Clock (=3): port::SteadyNow() (vita_fastclock.h: sceKernelGetProcessTimeWide on the console, 1 us ticks; steady_clock on the host).
// Lines go through port_log (the console's log file; stderr when there is none), at most ~480 characters each, all starting "feprof:".
// The sampler thread places itself through port_feprof_sampler_place() when the platform has one (weak).
// The classes are the FeSlot values of vgx_workload.h (FeNames); GXV_FE_SPLIT's scopes are the same scopes.
// The front end's thread only: the second worker's clone (VGX_CLONE_B) never profiles.
#pragma once
#include <atomic>
#include <pthread.h>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "port/vita_fastclock.h"

extern "C" void port_log(const char* fmt, ...) __attribute__((weak, format(printf, 1, 2)));
extern "C" void port_feprof_sampler_place(void) __attribute__((weak));

namespace vgx { void DlCacheBranchCounts(uint64_t out[7]); }

namespace vgx::feprof {

#if defined(VGX_CLONE_B)
inline int EnvLevel() { return 0; }
#else
inline int EnvLevel() {
    const char* e = std::getenv("GXV_FEPROF");
    return (e && e[0] >= '1' && e[0] <= '4' && !e[1]) ? e[0] - '0' : 0;
}
#endif
inline int g_level = 0;   // set by FeSplitMode's first evaluation (vgx_workload.h)
inline int Level() { return g_level; }
inline bool Detail() { return g_level == 2 || g_level == 4; }   // the repeat-write census
inline bool Exact() { return g_level >= 3; }                      // clock reads at every class change

constexpr unsigned kSlots = 64;
static_assert((kSlots & (kSlots - 1)) == 0, "kSlots must be power of 2 for sampler mask");
inline int64_t Now() { return port::SteadyNow().time_since_epoch().count(); }   // ns (the console's ticks are 1 us)

// The open scopes of the front end thread, innermost first. Each FeScope holds one Link.
struct Link {
    Link* prev;
    int* slotp;               // the scope's slot (a class may be changed while the scope is open)
    int64_t t0;               // opened at
    const void* ip;           // Info(): what the scope is about (a display list's address)
    uint32_t ia, ib;          // ... and its size / vertex count
    uint8_t orig;             // 1: parsing a display list's commands (ProcessStream in a list), 0: the top-level stream or anything else
    uint8_t ik;               // Info(): 0 none, 1 display list call, 2 immediate draw
    uint8_t cmd;              // a command class was set in it (its closing is not a scope count)
    int16_t key, prevKey;     // (sampling) the Info() key, and the one to go back to
};

enum Red : unsigned { RBp, RBpTex, RCp, RXfMtx, RXfLight, RXfReg, RCount };
inline const char* const kRedNames[RCount] = {"BP", "BP-texture", "CP", "XF-matrix", "XF-light", "XF-reg"};

struct Row { const void* p; uint32_t a, b, calls; uint64_t ns, maxNs; uint8_t kind, slot; };
constexpr unsigned kRows = 1024;

struct Acc {
    uint64_t ns[kSlots][2];
    uint32_t n[kSlots][2];          // scopes closed (command classes: commands)
    uint64_t reads, bytes, nestErr;
    uint32_t frames;
    uint64_t red[RCount][2];        // writes seen, of them repeats (=2)
    uint64_t redWords[2];           // XF words loaded, of them in loads that repeat
    uint32_t bypassWhy[6];          // the bypass table's entries when a list was sent round the cache (vgx_dlcache.cpp BwXxx)
    uint32_t uncWhy[12];            // lists the cache refused to build (BrXxx)
    uint32_t uncCmd[8];             // ... the command that stopped it: 0 BP, 1 CP, 2 XF, 3 indexed, 4 call, 5 other, 6 end
    uint64_t bypassBytes, uncBytes;
    uint32_t rowsUsed, rowsDropped;
    Row rows[kRows];
};
inline Acc S;
// ---- the sampler (=1, =2): the front end stores, the sampler thread counts
struct Ident { const void* p; uint32_t a, b; uint8_t kind, slot; };
constexpr unsigned kKeys = 4096;
inline volatile int g_cur = -1;         // slot * 2 + orig of the innermost open scope, -1 outside ProcessStream
inline volatile int g_key = -1;         // the innermost Info() key, -1 none
inline std::atomic<uint32_t> g_samp[kSlots * 2];
inline std::atomic<uint32_t> g_sampAll{0}, g_sampIdle{0};
inline std::atomic<uint32_t> g_keySamp[kKeys];
inline Ident g_ident[kKeys];
inline uint32_t g_identCalls[kKeys];    // (front end thread only)
inline bool g_sampStarted = false;
inline Link* g_top = nullptr;
inline int64_t g_last = 0;          // the time of the last boundary (a scope opened or closed, a class set)
inline int64_t g_winStart = 0;
inline double g_readNs = 0.0;       // measured cost of one clock read
inline uint64_t g_prevDl[7] = {};
inline uint32_t g_prevMerge[16] = {};

inline void Charge(int64_t now) {
    if (g_top) S.ns[*g_top->slotp][g_top->orig] += static_cast<uint64_t>(now - g_last);
    g_last = now;
}
inline void StartSampler();
inline void Open(int& slot, int64_t& t, Link& l, unsigned s) {
    if (s >= kSlots) { slot = -1; return; }
    if (__builtin_expect(!g_sampStarted, 0)) StartSampler();
    if (Exact()) {
        const int64_t now = Now();
        ++S.reads;
        Charge(now);
        t = now;
    }
    slot = static_cast<int>(s);
    l.prev = g_top; l.slotp = &slot; l.orig = 0; l.ik = 0; l.cmd = 0; l.key = -1;
    g_top = &l;
    g_cur = static_cast<int>(s) * 2;
}
inline void NoteRow(const Link& l, int slot, int64_t ns);
inline void Close(int& slot, int64_t t, Link& l) {
    if (g_top != &l) { ++S.nestErr; while (g_top && g_top != &l) g_top = g_top->prev; }   // (a scope closed out of order: cannot happen on one thread)
    if (Exact()) {
        const int64_t now = Now();
        ++S.reads;
        Charge(now);
        if (l.ik) NoteRow(l, slot, now - t);
    }
    if (!l.cmd) ++S.n[slot][l.orig];
    if (l.ik) { g_ident[l.key].slot = static_cast<uint8_t>(slot); g_key = l.prevKey; }
    g_top = l.prev;
    g_cur = l.prev ? *l.prev->slotp * 2 + l.prev->orig : -1;
}
// A command of class `slot` starts: the innermost scope goes on in the new class (=3: after being charged up to now for what it was doing; only a change reads the clock).
inline void Cmd(unsigned slot, unsigned orig) {
    Link* const l = g_top;
    if (!l) return;
    ++S.n[slot][orig];
    l->cmd = 1;
    if (*l->slotp == static_cast<int>(slot) && l->orig == orig) return;
    if (Exact()) {
        const int64_t now = Now();
        ++S.reads;
        Charge(now);
    }
    *l->slotp = static_cast<int>(slot);
    l->orig = static_cast<uint8_t>(orig);
    g_cur = static_cast<int>(slot) * 2 + static_cast<int>(orig);
}
// The scope went on in another class (the outcome of a lookup)
inline void Moved(Link& l, int slot) {
    if (Exact()) { const int64_t now = Now(); ++S.reads; Charge(now); }
    *l.slotp = slot;
    if (g_top == &l) g_cur = slot * 2 + l.orig;
}
inline void AddCmds(unsigned slot, unsigned orig, uint32_t n) { S.n[slot][orig] += n; }
inline void SetInfo(Link& l, unsigned kind, const void* p, uint32_t a, uint32_t b) {
    l.ik = static_cast<uint8_t>(kind); l.ip = p; l.ia = a; l.ib = b;
    uint32_t h = (kind * 0x9E3779B1u) ^ static_cast<uint32_t>(reinterpret_cast<uintptr_t>(p) >> 4) ^ (a * 0x85EBCA6Bu) ^ (b * 0xC2B2AE35u);
    h ^= h >> 15; h *= 0x2C1B3C6Du; h ^= h >> 13;
    const unsigned k = h & (kKeys - 1);
    g_ident[k].p = p; g_ident[k].a = a; g_ident[k].b = b; g_ident[k].kind = static_cast<uint8_t>(kind);
    ++g_identCalls[k];
    l.key = static_cast<int16_t>(k); l.prevKey = static_cast<int16_t>(g_key);
    g_key = static_cast<int>(k);
}
inline void AddBytes(uint32_t n) { S.bytes += n; }
// (GXV_FEPROF=2) a register write: `same` = it changed nothing
// (fecut: the per-register histogram, cumulative since the start: [list parse?][class][register key][0 written, 1 repeat]; the key is the BP / CP register,
// the XF register - 0x1000, or the matrix memory word address / 4)
inline uint64_t g_regHist[2][RCount][512][2] = {};
inline void Repeat(unsigned cls, bool same, uint32_t words = 1, uint32_t key = 0, unsigned inList = 0) {
    ++S.red[cls][0];
    if (same) ++S.red[cls][1];
    if (cls >= RXfMtx) { S.redWords[0] += words; if (same) S.redWords[1] += words; }
    uint64_t* const h = g_regHist[inList & 1][cls][key & 511];
    ++h[0];
    if (same) ++h[1];
}
inline void RegHistReport(void (*say)(const char*, ...)) {
    char buf[600];
    for (unsigned ls = 0; ls < 2; ++ls)
        for (unsigned c = 0; c < RCount; ++c) {
            uint64_t tw = 0, tr = 0;
            for (unsigned k = 0; k < 512; ++k) { tw += g_regHist[ls][c][k][0]; tr += g_regHist[ls][c][k][1]; }
            if (!tw) continue;
            unsigned top[10]; unsigned nt = 0;
            bool used[512] = {};
            for (; nt < 10; ++nt) {
                int best = -1;
                for (unsigned k = 0; k < 512; ++k)
                    if (!used[k] && g_regHist[ls][c][k][1] && (best < 0 || g_regHist[ls][c][k][1] > g_regHist[ls][c][best][1])) best = static_cast<int>(k);
                if (best < 0) break;
                used[best] = true;
                top[nt] = static_cast<unsigned>(best);
            }
            int at = std::snprintf(buf, sizeof buf, "feprof: %s %s cumulative: %llu written, %llu repeats (%llu changed); top repeating keys:", ls ? "list-parse" : "top-level", kRedNames[c],
                                   (unsigned long long)tw, (unsigned long long)tr, (unsigned long long)(tw - tr));
            for (unsigned i = 0; i < nt && at < 520; ++i)
                at += std::snprintf(buf + at, sizeof buf - at, " %03X=%llu/%llu", top[i], (unsigned long long)g_regHist[ls][c][top[i]][1], (unsigned long long)g_regHist[ls][c][top[i]][0]);
            say("%s", buf);
        }
}

// ---- the display-list cache's refusals (vgx_dlcache.cpp, FeProf only)
inline void NoteBypass(unsigned why, uint32_t nbytes) { ++S.bypassWhy[why < 6 ? why : 0]; S.bypassBytes += nbytes; }
inline void NoteUncacheable(unsigned why, uint8_t cmd, uint32_t nbytes) {
    ++S.uncWhy[why < 12 ? why : 0];
    S.uncBytes += nbytes;
    unsigned c = 5;
    if (cmd == 0x61) c = 0; else if (cmd == 0x08) c = 1; else if (cmd == 0x10) c = 2; else if (cmd >= 0x20 && cmd <= 0x38) c = 3; else if (cmd == 0x40) c = 4;
    ++S.uncCmd[c];
}

// ---- the rows: lists and draws by what they are, accumulated over the window
inline void NoteRow(const Link& l, int slot, int64_t ns) {
    uint32_t h = (l.ik * 0x9E3779B1u) ^ static_cast<uint32_t>(reinterpret_cast<uintptr_t>(l.ip) >> 4) ^ (l.ia * 0x85EBCA6Bu) ^ (l.ib * 0xC2B2AE35u);
    h ^= h >> 15;
    for (unsigned k = 0; k < 8; ++k) {
        Row& r = S.rows[(h + k) & (kRows - 1)];
        if (r.calls == 0) {
            r.p = l.ip; r.a = l.ia; r.b = l.ib; r.kind = l.ik; r.ns = 0; r.maxNs = 0;
            ++S.rowsUsed;
        } else if (!(r.kind == l.ik && r.p == l.ip && r.a == l.ia && r.b == l.ib)) {
            continue;
        }
        ++r.calls;
        r.ns += static_cast<uint64_t>(ns);
        if (static_cast<uint64_t>(ns) > r.maxNs) r.maxNs = static_cast<uint64_t>(ns);
        r.slot = static_cast<uint8_t>(slot);
        return;
    }
    ++S.rowsDropped;
}

inline void Say(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
inline void Say(const char* fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    if (port_log) port_log("%s", line);
    else std::fprintf(stderr, "%s\n", line);
}

// ---- the sampler thread (=1, =2): every GXV_FEPROF_US it counts the class and the list / draw the front end is in
inline void* SamplerMain(void*) {
    if (port_feprof_sampler_place) port_feprof_sampler_place();
    static long us = -1;
    if (us < 0) { const char* e = std::getenv("GXV_FEPROF_US"); us = e && *e ? std::strtol(e, nullptr, 0) : 100; if (us < 20) us = 20; }
    for (;;) {
        port::NapUs(static_cast<uint32_t>(us));
        const int c = g_cur, k = g_key;
        g_sampAll.fetch_add(1, std::memory_order_relaxed);
        if (c < 0) g_sampIdle.fetch_add(1, std::memory_order_relaxed);
        else g_samp[c & (kSlots * 2 - 1)].fetch_add(1, std::memory_order_relaxed);
        if (k >= 0) g_keySamp[k & (kKeys - 1)].fetch_add(1, std::memory_order_relaxed);
    }
    return nullptr;
}
inline void StartSampler() {
    g_sampStarted = true;
    if (Exact()) return;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setstacksize(&attr, 64u << 10);
    pthread_t th;
    if (pthread_create(&th, &attr, &SamplerMain, nullptr) == 0) pthread_detach(th);
    pthread_attr_destroy(&attr);
}

// The report. names[i] is the class of slot i (vgx_workload.h FeNames).
inline void Report(const char* const* names, unsigned nslots, int64_t now, const uint32_t* merge, const char* const* mergeNames, unsigned nMerge) {
    const double fr = S.frames ? S.frames : 1;
    const double wallNs = static_cast<double>(now - g_winStart);
    const double secs = wallNs / 1e9;
    const bool exact = Exact();
    const double all = g_sampAll.load(std::memory_order_relaxed) ? g_sampAll.load(std::memory_order_relaxed) : 1.0;
    const double idle = g_sampIdle.load(std::memory_order_relaxed);
    double T[kSlots][2];   // ns of the window, by class and origin
    double total = 0;
    for (unsigned i = 0; i < kSlots; ++i)
        for (unsigned o = 0; o < 2; ++o) {
            T[i][o] = exact ? static_cast<double>(S.ns[i][o]) : g_samp[i * 2 + o].load(std::memory_order_relaxed) / all * wallNs;
            if (i < nslots) total += T[i][o];
        }
    if (g_readNs <= 0.0 && exact) {
        const int64_t a = Now();
        for (int i = 0; i < 400; ++i) (void)Now();
        g_readNs = static_cast<double>(Now() - a) / 401.0;
    }
    if (exact)
        Say("feprof: EXACT %.1f s, %.0f frames (%.1f fps): front end in ProcessStream %.2f ms/frame (%.0f KB of FIFO/frame); profiler: %.0f clock reads/frame x %.2f us = %.2f ms/frame inside it",
            secs, fr, fr / secs, total / 1e6 / fr, S.bytes / 1024.0 / fr, S.reads / fr, g_readNs / 1000.0, S.reads / fr * g_readNs / 1e6);
    else
        Say("feprof: %.1f s, %.0f frames (%.1f fps): front end in ProcessStream %.2f ms/frame (%.0f KB of FIFO/frame, %.1f%% of the wall time; the rest it waits for the game); sampled %.0f times (%.0f us apart)",
            secs, fr, fr / secs, total / 1e6 / fr, S.bytes / 1024.0 / fr, 100.0 * (all - idle) / all, all, wallNs / all / 1000.0);
    unsigned order[kSlots];
    unsigned no = 0;
    double col[kSlots];
    for (unsigned i = 0; i < nslots && i < kSlots; ++i) { col[i] = T[i][0] + T[i][1]; if (col[i] > 0 || S.n[i][0] || S.n[i][1]) order[no++] = i; }
    for (unsigned i = 1; i < no; ++i) { const unsigned v = order[i]; unsigned j = i; while (j > 0 && col[order[j - 1]] < col[v]) { order[j] = order[j - 1]; --j; } order[j] = v; }
    char buf[480];
    int at = 0;
    unsigned shown = 0;
    for (unsigned k = 0; k < no; ++k) {
        const unsigned i = order[k];
        char item[112];
        const uint32_t nl = S.n[i][1], nt = S.n[i][0];
        int m;
        if (T[i][1] > 0 && T[i][0] > 0) m = std::snprintf(item, sizeof item, " %s=%.2f(%.0f+%.0f/f; of it in lists %.2f)", names[i], col[i] / 1e6 / fr, nt / fr, nl / fr, T[i][1] / 1e6 / fr);
        else m = std::snprintf(item, sizeof item, " %s=%.2f(%.0f%s)", names[i], col[i] / 1e6 / fr, (nt + nl) / fr, T[i][1] > 0 ? " in lists" : "");
        if (at + m >= static_cast<int>(sizeof buf) - 1) { Say("feprof: ms/frame%s (count/frame):%s", shown ? " (cont.)" : " exclusive", buf); at = 0; shown = 1; }
        std::memcpy(buf + at, item, static_cast<size_t>(m) + 1);
        at += m;
    }
    if (at) Say("feprof: ms/frame%s (count/frame):%s", shown ? " (cont.)" : " exclusive", buf);
    if (S.red[RBp][0] || S.red[RCp][0] || S.red[RXfMtx][0]) {
        at = 0;
        for (unsigned c = 0; c < RCount; ++c) {
            if (!S.red[c][0]) continue;
            at += std::snprintf(buf + at, sizeof buf - at, " %s %.0f (%.0f%% repeat)%s", kRedNames[c], S.red[c][0] / fr, 100.0 * S.red[c][1] / S.red[c][0], c + 1 < RCount ? "," : "");
        }
        Say("feprof: register writes per frame (=2 / =4, written vs already held):%s; XF words %.0f, %.0f%% in repeating loads", buf, S.redWords[0] / fr,
            S.redWords[0] ? 100.0 * S.redWords[1] / S.redWords[0] : 0.0);
        RegHistReport(Say);
    }
    // display-list cache
    uint64_t dl[7], d[7];
    DlCacheBranchCounts(dl);
    for (int i = 0; i < 7; ++i) { d[i] = dl[i] - g_prevDl[i]; g_prevDl[i] = dl[i]; }
    {
        const double geo = static_cast<double>(d[0] + d[1] + d[2] + d[3] + d[4] + d[5]);
        Say("feprof: display-list cache per frame: geometry calls %.1f = hit %.1f (%.1f%%) + rehash-equal %.1f + rehash-changed %.1f + bypassed %.1f + built %.1f + uncacheable %.1f; promoted to static buffers %.1f",
            geo / fr, d[0] / fr, geo > 0 ? 100.0 * d[0] / geo : 0.0, d[1] / fr, d[2] / fr, d[3] / fr, d[4] / fr, d[5] / fr, d[6] / fr);
        static const char* const kBw[6] = {"none", "list rewritten", "arrays rewritten", "new variant every frame", "uncacheable", "?"};
        static const char* const kBr[10] = {"ok", "list outside guest RAM", "state command in the list", "cut", "no plan for the format", "truncated", "vertex bytes", "indexed data out of bounds",
                                            "array outside guest RAM", "no segments"};
        static const char* const kCm[8] = {"BP", "CP", "XF", "indexed XF", "nested call", "other", "end", "?"};
        at = 0;
        for (unsigned i = 1; i < 5; ++i) if (S.bypassWhy[i]) at += std::snprintf(buf + at, sizeof buf - at, " %s %.1f,", kBw[i], S.bypassWhy[i] / fr);
        Say("feprof: lists parsed by the general parser per frame: bypass-table calls %.1f (%.1f KB) [why:%s]; refused builds %.1f (%.1f KB)", (S.bypassWhy[0] + S.bypassWhy[1] + S.bypassWhy[2] + S.bypassWhy[3] + S.bypassWhy[4]) / fr,
            S.bypassBytes / 1024.0 / fr, at ? buf : " -", (S.uncWhy[1] + S.uncWhy[2] + S.uncWhy[3] + S.uncWhy[4] + S.uncWhy[5] + S.uncWhy[6] + S.uncWhy[7] + S.uncWhy[8] + S.uncWhy[9] + S.uncWhy[0]) / fr, S.uncBytes / 1024.0 / fr);
        at = 0;
        for (unsigned i = 1; i < 10; ++i) if (S.uncWhy[i]) at += std::snprintf(buf + at, sizeof buf - at, " %s %.1f,", kBr[i], S.uncWhy[i] / fr);
        if (at) {
            Say("feprof: refused builds per frame, by reason:%s", buf);
            at = 0;
            for (unsigned i = 0; i < 6; ++i) if (S.uncCmd[i]) at += std::snprintf(buf + at, sizeof buf - at, " %s %.1f,", kCm[i], S.uncCmd[i] / fr);
            Say("feprof: ... of them \"state command in the list\" stopped by:%s", buf);
        }
    }
    if (merge) {
        at = 0;
        for (unsigned i = 0; i < nMerge && i < 16; ++i) at += std::snprintf(buf + at, sizeof buf - at, " %s %.1f,", mergeNames[i], (merge[i] - g_prevMerge[i]) / fr);
        for (unsigned i = 0; i < nMerge && i < 16; ++i) g_prevMerge[i] = merge[i];
        Say("feprof: dynamic draws per frame by how they joined the draw record before them:%s", buf);
    }
    // the ten that took the longest: (=3) accumulated rows, else the sampler's counts per key
    struct Top { const void* p; uint32_t a, b, calls; double ns, maxNs; uint8_t kind, slot; };
    Top top[10];
    unsigned nt = 0;
    auto offer = [&](const Top& t) {
        unsigned j = nt < 10 ? nt++ : 10;
        if (j == 10) { if (t.ns <= top[9].ns) return; j = 9; }
        top[j] = t;
        while (j > 0 && top[j - 1].ns < top[j].ns) { const Top x = top[j]; top[j] = top[j - 1]; top[j - 1] = x; --j; }
    };
    if (exact) {
        for (unsigned i = 0; i < kRows; ++i) if (S.rows[i].calls) offer(Top{S.rows[i].p, S.rows[i].a, S.rows[i].b, S.rows[i].calls, static_cast<double>(S.rows[i].ns), static_cast<double>(S.rows[i].maxNs), S.rows[i].kind, S.rows[i].slot});
    } else {
        for (unsigned k = 0; k < kKeys; ++k) {
            const uint32_t ks = g_keySamp[k].load(std::memory_order_relaxed);
            if (ks) offer(Top{g_ident[k].p, g_ident[k].a, g_ident[k].b, g_identCalls[k], ks / all * wallNs, 0.0, g_ident[k].kind, g_ident[k].slot});
        }
    }
    for (unsigned k = 0; k < nt; ++k) {
        const Top& r = top[k];
        char mx[40] = "";
        if (r.maxNs > 0) std::snprintf(mx, sizeof mx, ", max %.0f us", r.maxNs / 1000.0);
        if (r.kind == 1) Say("feprof: top %u: list %p %u bytes: %.1f calls/frame, %.3f ms/frame (avg %.0f us%s), last outcome %s", k + 1, r.p, r.a, r.calls / fr, r.ns / 1e6 / fr,
                             r.calls ? r.ns / 1000.0 / r.calls : 0.0, mx, r.slot < nslots ? names[r.slot] : "?");
        else Say("feprof: top %u: immediate draws, vertex format %u, %u vertices: %.1f calls/frame, %.3f ms/frame (avg %.1f us%s)", k + 1, r.a, r.b, r.calls / fr, r.ns / 1e6 / fr,
                 r.calls ? r.ns / 1000.0 / r.calls : 0.0, mx);
    }
    if (S.rowsDropped) Say("feprof: %u list/draw rows did not fit the table (top-10 may miss them)", S.rowsDropped);
    if (S.nestErr) Say("feprof: %llu scopes closed out of order", static_cast<unsigned long long>(S.nestErr));
}

// Once a picture (FrontPresent): count it; every GXV_FEPROF_SEC seconds report and start a new window.
inline void Frame(const char* const* names, unsigned nslots, const uint32_t* merge, const char* const* mergeNames, unsigned nMerge) {
    static long sec = -1;
    if (sec < 0) { const char* e = std::getenv("GXV_FEPROF_SEC"); sec = e && *e ? std::strtol(e, nullptr, 0) : 2; if (sec < 1) sec = 1; }
    ++S.frames;
    const int64_t now = Now();
    auto reset = [&] {
        std::memset(&S, 0, sizeof S);
        for (auto& c : g_samp) c.store(0, std::memory_order_relaxed);
        for (auto& c : g_keySamp) c.store(0, std::memory_order_relaxed);
        std::memset(g_identCalls, 0, sizeof g_identCalls);
        g_sampAll.store(0, std::memory_order_relaxed);
        g_sampIdle.store(0, std::memory_order_relaxed);
        g_winStart = g_last = now;
    };
    if (!g_winStart) { reset(); return; }
    if (now - g_winStart < sec * 1000000000ll) return;
    Report(names, nslots, now, merge, mergeNames, nMerge);
    reset();
}

}  // namespace vgx::feprof
