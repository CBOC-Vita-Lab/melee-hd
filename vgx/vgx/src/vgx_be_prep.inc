// ---- GXV_BE_PREP=<bits> (T-bepar; default 0 = off; a MELEE_AB arm): uniform images made ahead of the draws. Included once by vgx_backend_gl.cpp, inside its
// anonymous namespace, just before DrawBody (vgx_be_prep.h is included at the top of that file). The idea, the hand-over and what is exact about it: vgx_be_prep.h.
//   bit 0 (1)  a helper on the fourth core makes the images of a whole command buffer from the moment its execution starts
//   bit 1 (2)  the back end makes the image itself for a draw that has none yet (one copy straight into the ring in place of compare + copy + copy);
//              alone (GXV_BE_PREP=2) it needs no fourth core
//   bit 2 (4)  check: every draw goes the ordinary way and the values vitaGL then holds are compared with the image (the console's proof; the pictures are the
//              ordinary path's). Slow, for one match.
// Only the uniform part of DrawBody is replaced: program, render state, textures and the draw call are the ordinary code.
// "be-prep:" lines every 600 pictures and when the setting changes.
#ifdef __VGX_VITA__
extern "C" GLboolean vglGetUniformPlace(GLuint prog, GLint location, uint32_t* place4) __attribute__((weak));
extern "C" GLboolean vglGetUniformImages(GLuint prog, const void** v, uint32_t* vb, const void** f, uint32_t* fb) __attribute__((weak));
extern "C" void vglFloatToHalfRows(uint16_t* dst, const float* src, uint32_t rows) __attribute__((weak));
extern "C" void* vglReservePreparedUniforms(uint32_t bytes, uint32_t room, uint32_t* generation) __attribute__((weak));
extern "C" uint32_t vglUniformRingGeneration(void) __attribute__((weak));
extern "C" GLboolean vglUsePreparedUniforms(GLuint prog, const void* v, const void* f) __attribute__((weak));
extern "C" int vgx_be_prep_helper(void (*work)(void));
extern "C" void vgx_be_prep_wake(void);
extern "C" uint32_t vgx_be_prep_us(void);
extern "C" int vgx_be_prep_turn(uint32_t k);
#else
// The host's helper: a plain thread, so that the harness's pictures prove the images, the hand-over and what the back end does around them.
struct PrepHost { std::mutex m; std::condition_variable cv; unsigned wake = 0; };
PrepHost* g_prepHost = nullptr; // (never freed: its thread lives as long as the process)
int vgx_be_prep_helper(void (*work)(void)) {
    if (!g_prepHost) {
        g_prepHost = new PrepHost;
        std::thread([work] { for (;;) { { std::unique_lock<std::mutex> l(g_prepHost->m); g_prepHost->cv.wait(l, [] { return g_prepHost->wake > 0; }); --g_prepHost->wake; } work(); } }).detach();
    }
    return 1;
}
void vgx_be_prep_wake() { { std::lock_guard<std::mutex> l(g_prepHost->m); ++g_prepHost->wake; } g_prepHost->cv.notify_one(); }
uint32_t vgx_be_prep_us() { return static_cast<uint32_t>(NowMs() * 1000.0); }
int vgx_be_prep_turn(uint32_t) { std::this_thread::yield(); return 1; }
#endif
namespace beprepx {
using namespace vgx::beprep;
constexpr uint32_t kMinDraws = 48;          // smaller buffers (menus, loading) are not worth a wake-up
constexpr uint32_t kRingRoom = 1024 * 1024; // what the ordinary draws of a picture may still reserve before the ring turns over
port::AbKnob g_knob("GXV_BE_PREP", 1);
Table g_table;
Job g_job;
Builder g_self;
const CmdBuf* g_buf = nullptr;              // the buffer images are made for; null: nothing to take
int g_mode = 0, g_said = -1;
bool g_posted = false, g_dead = false;
uint32_t g_gen = 0, g_helpCap = 256 * 1024, g_selfCap = 128 * 1024;
std::vector<uint32_t> g_want;               // programs to describe before the next buffer
std::vector<uint32_t> g_ban;                // programs a draw left a block out for: that draw means the value of the draw before, so none of theirs may bypass vitaGL's buffers
std::atomic<uint32_t> g_workUs{0};
const Image* g_check = nullptr;
Image g_selfImage;
struct Sum { uint32_t pics = 0, late = 0, noRecipe = 0, missing = 0, range = 0, full = 0, stale = 0, none = 0, used = 0, self = 0, rolled = 0, noRing = 0, waits = 0, waitUs = 0, waitMax = 0, workMax = 0, checked = 0, wrong = 0;
             uint64_t draws = 0, workUs = 0, made = 0, shared = 0, bytes = 0; } g_s;
#ifndef __VGX_VITA__
std::vector<uint8_t> g_hostMem;
#endif

void Report() {
    const Sum& s = g_s;
    if (s.pics) {
        const double n = s.pics;
        uint32_t off = 0;
        for (uint32_t i = 0; i < g_table.Count(); ++i) off += g_table.At(i).off;
        char l[760];
        std::snprintf(l, sizeof l, "be-prep: GXV_BE_PREP=%d, %u pictures; a picture: draws %.0f, images used %.0f (made by the back end %.0f), not ready %.1f, no image: new program %.1f, program without %.1f, block missing %.2f, "
                      "range %.2f, no room %.1f, other program %.1f; %.0f made + %.0f shared, %.0f KB; helper %.2f ms (longest %.2f); waited for it %u times, %.1f us each (longest %u); programs %u (%u without images); "
                      "ring turned over inside a picture %u, no ring memory %u; checked %u draws, WRONG %u%s",
                      g_mode, s.pics, s.draws / n, s.used / n, s.self / n, s.late / n, s.noRecipe / n, s.none / n, s.missing / n, s.range / n, s.full / n, s.stale / n, s.made / n, s.shared / n, s.bytes / n / 1024.0,
                      s.workUs / n / 1000.0, s.workMax / 1000.0, s.waits, s.waits ? static_cast<double>(s.waitUs) / s.waits : 0.0, s.waitMax, g_table.Count(), off, s.rolled, s.noRing, s.checked, s.wrong,
                      g_dead ? " [WARN] helper lost: off" : "");
        if (port_log_summary) port_log_summary("%s", l);
        else std::fprintf(stderr, "%s\n", l);
    }
    g_s = Sum{};
}
void Work() { const uint32_t t0 = vgx_be_prep_us(); g_job.Work(); g_workUs.store(vgx_be_prep_us() - t0, std::memory_order_relaxed); }

// The recipe of a linked program: where each uniform array goes and which rows of its block it takes (DrawBody's own sizes and gathers).
void Describe(uint32_t key) {
    const auto it = g_programs.find(key);
    if (it == g_programs.end() || !it->second.ok || !it->second.id) return;
    const Program& p = it->second;
    Recipe* r = g_table.Put(key);
    if (!r) { g_table.Clear(); r = g_table.Put(key); } // (more programs than it holds: they come back as they are drawn)
    *r = Recipe{};
    r->key = key; r->owner = p.id; r->link = p.linkSerial;
    r->off = true;
    const GLint loc[US_COUNT] = {p.proj, p.mv, p.tm, p.ptm, p.pal, p.lt, p.tev};
    const GLint rows[US_COUNT] = {4, p.nMv, p.nTm, p.nPtm, p.nPal, p.nLt, p.nTev};
    static const uint8_t kBlock[US_COUNT] = {UB_PROJ, UB_MV, UB_TEXM, UB_TEXM, UB_PAL, UB_LIGHT, UB_TEV};
    static_assert(US_COUNT == kMaxPieces, "a piece per uniform");
    if (p.otherUniform || (p.ltGather && p.nLt > 44) || (p.tevGather && p.nTev > 32)) return;
    for (int us = 0; us < US_COUNT; ++us) {
        if (loc[us] == -1 || rows[us] <= 0) continue;
        Piece& c = r->pc[r->pieces++];
        c.us = static_cast<uint8_t>(us);
        c.block = kBlock[us];
        c.n = static_cast<uint16_t>(rows[us]);
        c.skip = us == US_PTM ? 96 : 0;
        c.span = static_cast<uint16_t>(c.skip + c.n * 4u);
        if (us == US_LT && p.ltGather) { std::memcpy(r->rowsLt, p.ltSrc, sizeof r->rowsLt); c.rows = r->rowsLt; }
        if (us == US_TEV && p.tevGather) { std::memcpy(r->rowsTev, p.tevSrc, sizeof r->rowsTev); c.rows = r->rowsTev; }
        if (c.rows) { uint32_t top = 0; for (uint32_t i = 0; i < c.n; ++i) top = std::max<uint32_t>(top, c.rows[i]); c.span = static_cast<uint16_t>((top + 1u) * 4u); }
#ifdef __VGX_VITA__
        uint32_t at[4];
        if (!vglGetUniformPlace(p.id, loc[us], at) || at[3] != c.n) return; // (every row of the array must come from the block)
        c.stage = static_cast<uint8_t>(at[0]); c.dst = static_cast<uint16_t>(at[1]); c.half = static_cast<uint8_t>(at[2]);
#else
        c.stage = us == US_TEV; c.dst = static_cast<uint16_t>(r->bytes[c.stage]);
        r->bytes[c.stage] += c.n * 16u;
#endif
    }
#ifdef __VGX_VITA__
    const void *v, *f;
    if (!vglGetUniformImages(p.id, &v, &r->bytes[0], &f, &r->bytes[1])) return;
    if (r->bytes[0] > 0xFFFFu || r->bytes[1] > 0xFFFFu) return;
#endif
    r->Seal();
    r->off = r->pieces == 0 || std::find(g_ban.begin(), g_ban.end(), key) != g_ban.end();
}

// At the start of ExecuteFrame, before anything of the picture is drawn.
void Begin(const CmdBuf& buf) {
    g_buf = nullptr;
    if (__builtin_expect(g_dead, 0)) {
        if (!g_job.Idle()) return; // (still inside the job it was left in)
        g_dead = false;
        if (port_log_summary) port_log_summary("be-prep: the helper came back: on again");
    }
    const int mode = g_knob.get();
    if (mode != g_said) {
        Report();
        g_said = mode;
#ifdef __VGX_VITA__
        const bool have = vglGetUniformPlace && vglGetUniformImages && vglFloatToHalfRows && vglReservePreparedUniforms && vglUniformRingGeneration && vglUsePreparedUniforms;
#else
        const bool have = true;
#endif
        g_mode = have ? mode : 0;
        if (port_log_summary) port_log_summary("be-prep: GXV_BE_PREP=%d%s", mode, have ? "" : ": this vitaGL has no prepared uniforms (patch 0014): off");
    }
    if (!(g_mode & 3) || buf.draws.size() < kMinDraws) return;
    if (!g_want.empty()) {
        for (uint32_t key : g_want) Describe(key);
        g_want.clear();
    }
    ++g_s.pics;
    g_s.draws += buf.draws.size();
    const bool helper = (g_mode & 1) && vgx_be_prep_helper(&Work);
    if (!helper && !(g_mode & 2)) return;
    const uint32_t a = helper ? g_helpCap : 0, b = (g_mode & 2) ? g_selfCap : 0;
#ifdef __VGX_VITA__
    uint8_t* const mem = static_cast<uint8_t*>(vglReservePreparedUniforms(a + b, kRingRoom, &g_gen));
    const HalfFn half = vglFloatToHalfRows;
#else
    if (g_hostMem.size() < a + b) g_hostMem.resize(a + b);
    uint8_t* const mem = g_hostMem.data();
    const HalfFn half = nullptr;
#endif
    if (!mem) { ++g_s.noRing; return; }
    if (b) g_self.Begin(g_table, buf.uni.data(), buf.uni.size(), mem + a, b, half);
    if (helper) {
        g_job.Post(g_table, buf.draws.data(), static_cast<uint32_t>(buf.draws.size()), buf.uni.data(), buf.uni.size(), mem, a, half);
        g_posted = true;
        vgx_be_prep_wake();
    }
    g_buf = &buf;
}
inline void Grow(uint32_t& cap, uint32_t used, bool full) { // (what this picture took and a third more, in steps; twice as much after one that ran out)
    const uint32_t want = full ? cap * 2 : used + used / 3 + 32 * 1024;
    if (want > cap) cap = std::min<uint32_t>((want + 0xFFFFu) & ~0xFFFFu, 1024 * 1024);
}
inline void Add(const PrepStats& st) { g_s.made += st.made; g_s.shared += st.reused; g_s.bytes += st.bytes; }
// Before the command buffer goes back to the front end.
void End() {
    if (g_posted) {
        g_posted = false;
        const uint32_t t0 = vgx_be_prep_us();
        if (!g_job.Finish([](uint32_t k) { return vgx_be_prep_turn(k) != 0; })) {
            g_dead = true; // (its core is gone with the thread inside a draw: handed nothing again before it is out of it, see Begin)
            g_buf = nullptr;
            if (port_log_summary) port_log_summary("[WARN] be-prep: the helper did not come back in time: GXV_BE_PREP is off until it does");
            return;
        }
        const uint32_t dt = vgx_be_prep_us() - t0;
        if (dt > 3) { ++g_s.waits; g_s.waitUs += dt; g_s.waitMax = std::max(g_s.waitMax, dt); }
        const uint32_t w = g_workUs.load(std::memory_order_relaxed); // (the last job that ended: at most one picture old)
        g_s.workUs += w;
        g_s.workMax = std::max(g_s.workMax, w);
        Add(g_job.WorkStats());
        Grow(g_helpCap, g_job.Used(), g_job.WorkStats().full != 0);
    }
    if (g_buf && (g_mode & 2)) { Add(g_self.st); Grow(g_selfCap, g_self.Used(), g_self.st.full != 0); }
    g_buf = nullptr;
    if (g_s.pics >= 600) Report();
}
struct Scope { explicit Scope(const CmdBuf& b) { Begin(b); } ~Scope() { End(); } };

// True when draw `i` of the buffer has its image already (the uniform prefetch has nothing to do for it).
inline bool Ready(uint32_t i) {
    bool late;
    if (!g_posted || !g_buf || (g_mode & 4)) return false;
    const Image* const im = g_job.Take(i, &late);
    return im && im->recipe;
}
// The draw's uniforms from its image: true when they are set (DrawBody's own uniform part is then left out).
inline bool Apply(const CmdBuf& buf, const DrawRec& r, Program& p) {
    if (__builtin_expect(g_buf != &buf, 1)) return false;
    g_check = nullptr;
    const uintptr_t first = reinterpret_cast<uintptr_t>(buf.draws.data()), at = reinterpret_cast<uintptr_t>(&r);
    if (at < first || at >= first + buf.draws.size() * sizeof(DrawRec)) return false; // (a merged or changed copy of a record)
    if (g_noCache || hudn::g_hud.active) return false;                                // (the native 2D tail gives another projection)
#if !defined(VGX_SLIM_MELEE) || !VGX_SLIM_MELEE
    if (__builtin_expect((g_ovX | g_ovY | p.ovsCode) != 0, 0)) return false;          // (GXV_OVERSCAN scales it)
#endif
    const uint32_t i = static_cast<uint32_t>((at - first) / sizeof(DrawRec));
    bool late = true, self = false;
    const Image* im = g_posted ? g_job.Take(i, &late) : nullptr;
    if (!im && (g_mode & 2)) { g_self.Build(r, g_selfImage); im = &g_selfImage; self = true; }
    if (!im) { ++g_s.late; return false; }
    if (!im->recipe) {
        const uint32_t key = (static_cast<uint32_t>(r.vsId) << 16) | r.fsId;
        switch (im->why & 0xFFu) {
        case kNoRecipe: ++g_s.noRecipe; if (g_want.size() < 64 && std::find(g_want.begin(), g_want.end(), key) == g_want.end()) g_want.push_back(key); break;
        case kMissing:
            ++g_s.missing;
            if (std::find(g_ban.begin(), g_ban.end(), key) == g_ban.end()) {
                g_ban.push_back(key);
                if (g_want.size() < 64) g_want.push_back(key); // (described again: without images)
                if (g_ban.size() <= 8 && port_log_summary) port_log_summary("[WARN] be-prep: vs %u fs %u: a draw without one of its uniform blocks: this program keeps the ordinary path", r.vsId, r.fsId);
            }
            break;
        case kRange: ++g_s.range; break;
        case kFull: ++g_s.full; break;
        default: ++g_s.none; break;
        }
        return false;
    }
    const Recipe& c = g_table.At(im->recipe - 1u);
    if (c.owner != p.id || c.link != p.linkSerial) { // (linked again since, or a look-alike draws for it)
        ++g_s.stale;
        if (g_want.size() < 64 && std::find(g_want.begin(), g_want.end(), c.key) == g_want.end()) g_want.push_back(c.key);
        return false;
    }
#ifdef __VGX_VITA__
    if (vglUniformRingGeneration() != g_gen) { ++g_s.rolled; g_buf = nullptr; return false; }
#endif
    if (__builtin_expect(g_mode & 4, 0)) { g_check = im; return false; }
#ifdef __VGX_VITA__
    if (!vglUsePreparedUniforms(p.id, im->img[0], im->img[1])) return false;
    if (S.program != p.id) { ++C.programUses; if (beprof::g_frame) ++beprof::g_progSwitches; S.program = p.id; }
#else
    UseProgram(p.id);
    const GLint loc[US_COUNT] = {p.proj, p.mv, p.tm, p.ptm, p.pal, p.lt, p.tev};
    for (uint32_t k = 0; k < c.pieces; ++k) {
        const Piece& u = c.pc[k];
        const float* const v = reinterpret_cast<const float*>(im->img[u.stage] + u.dst);
        if (u.us == US_PROJ) G(glUniformMatrix4fv(loc[u.us], 1, GL_FALSE, v));
        else G(glUniform4fv(loc[u.us], u.n, v));
    }
    p.lastTev.clear(); // (here the GL program itself holds the image's values now: GXV_TEV_CACHE's memory of them is not true any more. On the console vitaGL's buffer, which it describes, is untouched.)
#endif
    // vitaGL's own buffers of this program still hold its last ordinary draw's values: the next ordinary draw gives all of its blocks again.
    p.serial = 0;
    p.uniformBuffer = nullptr;
    ++g_s.used;
    g_s.self += self;
    return true;
}
// (bit 2) after the ordinary uniform part: what vitaGL holds for the program against the image.
__attribute__((noinline, cold)) void Check(const DrawRec& r, const Program& p) {
    const Image* const im = g_check;
    g_check = nullptr;
#ifdef __VGX_VITA__
    const void* own[2];
    uint32_t n[2];
    if (!vglGetUniformImages(p.id, &own[0], &n[0], &own[1], &n[1])) return;
    ++g_s.checked;
    const Recipe& c = g_table.At(im->recipe - 1u);
    for (uint32_t k = 0; k < c.pieces; ++k) {
        const Piece& u = c.pc[k];
        if (std::memcmp(static_cast<const uint8_t*>(own[u.stage]) + u.dst, im->img[u.stage] + u.dst, u.n * (u.half ? 8u : 16u)) == 0) continue;
        static unsigned said = 0;
        if (said < 12 && port_log_summary) { ++said; port_log_summary("[WARN] be-prep: WRONG image: vs %u fs %u uniform %u (stage %u, byte %u, %u rows, half %u)", r.vsId, r.fsId, u.us, u.stage, u.dst, u.n, u.half); }
        ++g_s.wrong;
        break;
    }
#else
    (void)im; (void)r; (void)p;
#endif
}
} // namespace beprepx
