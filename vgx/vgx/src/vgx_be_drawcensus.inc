// ---- GXV_BE_DRAWCENSUS=<n> (default 0, diagnostics only): what the back end's draws repeat from picture to picture, a line block every n pictures.
// Included once by vgx_backend_gl.cpp inside its anonymous namespace (after vgx_gxm_engine.inc). Reads the command buffer, changes nothing.
// For every draw: is it the draw of the picture before (same shaders, layout, static buffer range, prim)? Then which of its parts changed: render state,
// textures, each uniform block (by value). And what a recorder that works on whole runs of draws needs: the runs of draw commands between other commands,
// the draws whose program reads a block the record does not carry (their values depend on an earlier draw), the bytes of the uniform images.
namespace drawcensus {
long g_every = -1;
struct Prev { uint32_t rs = 0, tex = 0, ub[UB_COUNT] = {}; };
std::unordered_map<uint64_t, std::vector<Prev>> g_prev, g_now;
struct Sum {
    uint64_t pics = 0, draws = 0, stat = 0, dyn = 0, seen = 0, statSeen = 0, sameAll = 0, sameButXf = 0, sameState = 0, blk[UB_COUNT] = {}, blkSame[UB_COUNT] = {}, blkBytes[UB_COUNT] = {}, blkSameBytes[UB_COUNT] = {};
    uint64_t missing = 0, noProg = 0, nonTri = 0, sten = 0, runs = 0, runDraws[6] = {}, runN[6] = {}, imgV = 0, imgF = 0, texBinds = 0, progSwitch = 0, stateSwitch = 0, offSame[UB_COUNT] = {}, idx = 0, pal = 0, longest = 0, missB[UB_COUNT] = {};
} g_s;
inline uint32_t H(const void* p, size_t n, uint32_t h = 2166136261u) { const uint8_t* b = static_cast<const uint8_t*>(p); for (size_t i = 0; i < n; ++i) h = (h ^ b[i]) * 16777619u; return h; }
void Picture(const CmdBuf& buf) {
    if (g_every < 0) g_every = EnvInt("GXV_BE_DRAWCENSUS", 0);
    if (g_every <= 0 || buf.draws.size() < 100) return;
    Sum& s = g_s;
    ++s.pics;
    g_now.clear();
    size_t run = 0;
    auto endRun = [&] { if (!run) return; const int k = run < 8 ? 0 : run < 16 ? 1 : run < 32 ? 2 : run < 64 ? 3 : run < 128 ? 4 : 5; ++s.runN[k]; s.runDraws[k] += run; ++s.runs; s.longest = std::max<uint64_t>(s.longest, run); run = 0; };
    const DrawRec* last = nullptr;
    uint32_t lastBy[UB_COUNT];
    for (uint32_t& v : lastBy) v = kNoBlock;
    for (const Cmd& c : buf.cmds) {
        if (c.type != CMD_DRAW) { endRun(); continue; }
        const DrawRec& d = buf.draws[c.arg];
        if (!d.idxCount) continue;
        ++run; ++s.draws; s.idx += d.idxCount;
        (d.vbuf ? s.stat : s.dyn)++;
        if (d.prim != PRIM_TRIANGLES) ++s.nonTri;
        if (d.stOp) ++s.sten;
        s.texBinds += static_cast<uint64_t>(__builtin_popcount(d.texMask));
        if (!last || last->vsId != d.vsId || last->fsId != d.fsId) ++s.progSwitch;
        if (!last || std::memcmp(&last->rs, &d.rs, sizeof d.rs) != 0) ++s.stateSwitch;
        last = &d;
        auto pit = g_programs.find((static_cast<uint32_t>(d.vsId) << 16) | d.fsId);
        const Program* p = pit != g_programs.end() && pit->second.ok ? &pit->second : nullptr;
        if (!p) ++s.noProg;
        Prev n;
        n.rs = H(&d.rs, sizeof d.rs);
        for (int m = 0; m < 8; ++m) if (d.texMask & (1u << m)) n.tex = H(&d.tex[m], sizeof(uint32_t) + 6, n.tex + 1u);
        bool miss = false;
        uint32_t words[UB_COUNT] = {};
        for (int b = 0; b < UB_COUNT; ++b) {
            uint32_t skip = 0;
            words[b] = p ? gxmeng::BlockWords(*p, b, skip) : 0;
            if (b == UB_PROJ && p && p->proj == -1) words[b] = 0;
            if (!words[b]) continue;
            if (d.ublock[b] == kNoBlock) { miss = true; ++s.missB[b]; continue; }
            if (d.ublock[b] + words[b] <= buf.uni.size()) n.ub[b] = H(buf.uni.data() + d.ublock[b], words[b] * 4u);
            ++s.blk[b]; s.blkBytes[b] += words[b] * 4u;
            if (lastBy[b] == d.ublock[b]) ++s.offSame[b];
            lastBy[b] = d.ublock[b];
        }
        if (miss) ++s.missing;
        if (p) { s.imgV += p->vsBytes; s.imgF += p->fsBytes; if (words[UB_PAL]) ++s.pal; }
        uint64_t key = (static_cast<uint64_t>(d.vsId) << 48) ^ (static_cast<uint64_t>(d.fsId) << 32) ^ d.layoutMask;
        if (d.vbuf) { const uint32_t g[5] = {d.vbuf, d.vtxOffset, d.idxOffset, d.idxCount, d.prim}; key = key * 1099511628211ull ^ H(g, sizeof g); }
        else { const uint32_t g[3] = {0xFFFFFFFFu, d.idxCount, d.vtxCount}; key = key * 1099511628211ull ^ H(g, sizeof g); }
        std::vector<Prev>& nv = g_now[key];
        const size_t occ = nv.size();
        nv.push_back(n);
        auto it = g_prev.find(key);
        if (it == g_prev.end() || it->second.size() <= occ) continue;
        const Prev& o = it->second[occ];
        ++s.seen;
        if (d.vbuf) ++s.statSeen; else continue;
        const bool st = o.rs == n.rs && o.tex == n.tex;
        if (st) ++s.sameState;
        bool all = st, xf = st;
        for (int b = 0; b < UB_COUNT; ++b) {
            if (!words[b] || d.ublock[b] == kNoBlock) continue;
            if (o.ub[b] == n.ub[b]) { ++s.blkSame[b]; s.blkSameBytes[b] += words[b] * 4u; continue; }
            all = false;
            if (b != UB_PROJ && b != UB_MV && b != UB_TEXM) xf = false;
        }
        if (all) ++s.sameAll;
        if (xf) ++s.sameButXf;
    }
    endRun();
    g_prev.swap(g_now);
    if (s.pics < static_cast<uint64_t>(g_every)) return;
    const double q = static_cast<double>(s.pics);
    char l[900];
    std::snprintf(l, sizeof l, "drawcensus: picture %llu, a picture of %.0f: draws %.1f (static buffer %.1f, stream %.1f), %.1fk indices, %.1f program / %.1f state switches, %.1f texture units; not triangles %.1f, "
                  "stencil %.1f, no program %.1f, a block missing %.1f (proj %.1f mv %.1f texm %.1f pal %.1f light %.1f tev %.1f); uniform images %.1f KB vertex + %.1f KB fragment",
                  static_cast<unsigned long long>(buf.frame), q, s.draws / q, s.stat / q, s.dyn / q, s.idx / q / 1000.0, s.progSwitch / q, s.stateSwitch / q, s.texBinds / q, s.nonTri / q, s.sten / q, s.noProg / q, s.missing / q,
                  s.missB[0] / q, s.missB[1] / q, s.missB[2] / q, s.missB[3] / q, s.missB[4] / q, s.missB[5] / q, s.imgV / q / 1024.0, s.imgF / q / 1024.0);
    std::fprintf(stderr, "%s\n", l);
    std::snprintf(l, sizeof l, "drawcensus:   repeated from the picture before %.1f (static-buffer ones %.1f): same state+textures %.1f, everything same %.1f, only proj/mv/texm changed %.1f", s.seen / q, s.statSeen / q, s.sameState / q, s.sameAll / q, s.sameButXf / q);
    std::fprintf(stderr, "%s\n", l);
    static const char* const nm[UB_COUNT] = {"proj", "mv", "texm", "pal", "light", "tev"};
    for (int b = 0; b < UB_COUNT; ++b)
        std::fprintf(stderr, "drawcensus:   block %-5s given %.1f (%.1f KB), offset of the draw before %.1f, value of the picture before %.1f (%.1f KB)\n", nm[b], s.blk[b] / q, s.blkBytes[b] / q / 1024.0, s.offSame[b] / q, s.blkSame[b] / q, s.blkSameBytes[b] / q / 1024.0);
    std::fprintf(stderr, "drawcensus:   runs of draws between other commands %.1f, longest %llu; draws in runs <8 %.1f (%.1f runs), <16 %.1f (%.1f), <32 %.1f (%.1f), <64 %.1f (%.1f), <128 %.1f (%.1f), 128+ %.1f (%.1f)\n", s.runs / q,
                 static_cast<unsigned long long>(s.longest), s.runDraws[0] / q, s.runN[0] / q, s.runDraws[1] / q, s.runN[1] / q, s.runDraws[2] / q, s.runN[2] / q, s.runDraws[3] / q, s.runN[3] / q, s.runDraws[4] / q, s.runN[4] / q, s.runDraws[5] / q, s.runN[5] / q);
    s = Sum{};
}
} // namespace drawcensus
