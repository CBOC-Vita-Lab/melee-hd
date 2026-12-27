// ---- L-gxm (Melee HD launch round, 18 Dec 2026): back-end CPU fixes measured with the render-thread sampler (GXV_SAMPLER=1)
// Included once by vgx_backend_gl.cpp, inside its anonymous namespace, just before LateDirect. Render only: nothing here changes a pixel.
//
// FoD 4P + items (round-gxm r1, b2 = hd/launch): of the render thread's running samples, 15.9 % were the uniform shadow copy
// (DrawBody's shadowBlock / compareCopy), stalled on the loads of the front end's uniform arena (buf.uni: written by the other core,
// cold here) and on vitaGL's per-program shadow buffers; 3.8 % were LateDirect walking the whole command list once per pass.
//
// GXV_BE_UPF=1 (default 1 since round-gxm r3/r4: back end -1.0 ms on FoD 4P + items; 0 = off): as a draw command is executed, the uniform blocks the NEXT draw will copy (the
// blocks whose arena offset differs from what its program last applied, each the size that program actually uploads) and the vitaGL
// shadow rows they go to are hinted to the cache (PLD / PLDW), plus the draw record after that. The A9 then has those line fills in flight
// while this draw finishes, instead of taking them one by one in the copy loop. GXV_BE_UPF_LINES (default 32) caps the lines per draw.
// Hints only: the same bytes are read and written either way.
//
// GXV_LATEDIRECT_MEMO=1 (default 1; 0 = as before): LateDirect's "does anything read this texture's alpha" question (the r4r8 mono
// case) walked every command of the buffer for every pass; the answer is the same OR over the same records each time, so it is made
// once per command buffer for every texture (one walk) and looked up. Same answer bit for bit.
namespace gxmeng {
bool g_upf = false;
uint32_t g_upfLines = 48;
uint64_t g_upfHints = 0;
bool g_ldMemo = true;
bool g_planPf = false;
uint64_t g_epoch = 0; // (++ at every ExecuteFrame)
void Configure() {
    g_upf = EnvInt("GXV_BE_UPF", 1) != 0;
    g_upfLines = static_cast<uint32_t>(std::clamp<long>(EnvInt("GXV_BE_UPF_LINES", 32), 4, 128));
    g_ldMemo = EnvInt("GXV_LATEDIRECT_MEMO", 1) != 0;
    g_planPf = EnvInt("GXV_BE_PLANPF", 1) != 0;
    autoq::Log("[gxm-be] uniform prefetch GXV_BE_UPF=%d (lines %u), plan-walk prefetch GXV_BE_PLANPF=%d, LateDirect memo GXV_LATEDIRECT_MEMO=%d", g_upf ? 1 : 0, g_upfLines, g_planPf ? 1 : 0, g_ldMemo ? 1 : 0);
}
inline void Pld(const void* p) { __builtin_prefetch(p, 0, 3); }
inline void Pldw(const void* p) { __builtin_prefetch(p, 1, 3); }
// The lines of [p, p + bytes), at most `budget` of them (counted down).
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
    g_upfHints += n;
}
// The words a program uploads from block b (DrawBody's shadowBlock / glUniform sizes), and the shadow stage(s) they go to.
inline uint32_t BlockWords(const Program& p, int b, uint32_t& skip) {
    skip = 0;
    switch (b) {
    case UB_PROJ: return 16;
    case UB_MV: return static_cast<uint32_t>(p.nMv) * 4u;
    case UB_TEXM: { const uint32_t tm = static_cast<uint32_t>(p.nTm) * 4u, ptm = p.nPtm ? 96u + static_cast<uint32_t>(p.nPtm) * 4u : 0u; return tm > ptm ? tm : ptm; }
    case UB_PAL: return static_cast<uint32_t>(p.nPal) * 4u;
    case UB_LIGHT: return p.ltGather ? (static_cast<uint32_t>(p.ltMaxRow) + 1u) * 4u : static_cast<uint32_t>(p.nLt) * 4u;
    case UB_TEV: return p.tevGather ? (static_cast<uint32_t>(p.tevMaxRow) + 1u) * 4u : static_cast<uint32_t>(p.nTev) * 4u;
    default: return 0;
    }
}
inline Program* ProgramFor(const DrawRec& d) {
    const uint32_t key = (static_cast<uint32_t>(d.vsId) << 16) | d.fsId;
    if (g_programLast.p && g_programLast.key == key) return g_programLast.p;
    const ProgramFront& fr = g_programFront[((d.vsId * 7u + d.fsId) * 2654435761u) >> 22];
    return fr.p && fr.key == key ? fr.p : nullptr;
}
// The draw commands after `ci` (at most three, skipping a few non-draw commands), as indices into buf.draws; ~0u = none.
inline void NextDraws(const CmdBuf& buf, size_t ci, uint32_t (&out)[3]) {
    const size_t n = buf.cmds.size(), nd = buf.draws.size();
    int k = 0;
    for (size_t j = ci + 1; j < n && j < ci + 9 && k < 3; ++j)
        if (buf.cmds[j].type == CMD_DRAW && buf.cmds[j].arg < nd) out[k++] = buf.cmds[j].arg;
    for (; k < 3; ++k) out[k] = ~0u;
}
// Called for the draw command at `ci` before it is executed: a three-stage software pipeline, so that each stage reads only lines an
// earlier call already asked for: the record three draws ahead is hinted; the program of the record two ahead (its ids are in a hinted
// line now) is hinted; the uniform blocks (and shadow rows) of the next draw are hinted (its record and program are warm now).
void Ahead(const CmdBuf& buf, size_t ci) {
    uint32_t nx[3];
    NextDraws(buf, ci, nx);
    if (nx[2] != ~0u) { uint32_t b = 6; Range(&buf.draws[nx[2]], sizeof(DrawRec), b, false); }
    if (nx[1] != ~0u) { if (Program* p2 = ProgramFor(buf.draws[nx[1]])) { Pld(p2); Pld(reinterpret_cast<const char*>(p2) + 64); Pld(&p2->sh[0]); Pld(reinterpret_cast<const char*>(&p2->sh[0]) + 32); Pld(reinterpret_cast<const char*>(&p2->sh[0]) + 64); } }
    if (nx[0] == ~0u) return;
    if (beprepx::Ready(nx[0])) return; // (GXV_BE_PREP: its uniforms are in the ring already)
    const DrawRec& d = buf.draws[nx[0]];
    Program* p = ProgramFor(d);
    if (!p || !p->ok) return;
    const float* u = buf.uni.data();
    const size_t un = buf.uni.size();
    const bool fresh = p->serial != g_serial || p->uniformBuffer != &buf;
    uint32_t budget = g_upfLines;
    static const int kStage[UB_COUNT][2] = {{US_PROJ, -1}, {US_MV, -1}, {US_TM, US_PTM}, {US_PAL, -1}, {US_LT, -1}, {US_TEV, -1}};
    for (int b = 0; b < UB_COUNT && budget; ++b) {
        const uint32_t off = d.ublock[b];
        if (off == kNoBlock || off >= un) continue;
        if (!fresh && p->applied[b] == off) continue;   // (DrawBody copies nothing for it)
        uint32_t skip = 0;
        uint32_t words = BlockWords(*p, b, skip);
        if (!words) continue;
        if (off + words > un) words = static_cast<uint32_t>(un - off);
        Range(u + off, words * 4u, budget, false);
        for (int s : kStage[b]) {
            if (s < 0 || !p->sh[s].ok) continue;
            const uint32_t sw = s == US_PTM ? static_cast<uint32_t>(p->nPtm) * 4u : s == US_TM ? static_cast<uint32_t>(p->nTm) * 4u : (b == UB_LIGHT ? static_cast<uint32_t>(p->nLt) * 4u : b == UB_TEV ? static_cast<uint32_t>(p->nTev) * 4u : words);
            if (p->sh[s].v) Range(p->sh[s].v, sw * 4u, budget, true);
            if (p->sh[s].f) Range(p->sh[s].f, sw * 4u, budget, true);
        }
    }
}

// GXV_BE_PLANPF=1 (default 1 with GXV_BE_UPF; 0 = off): the per-picture walks over every command (opasort's run finder, PlanFrame) are where each draw
// record is first read; the record 6 commands ahead is hinted (its first 4 lines: ids, flags, state). Hints only.
inline void PlanAhead(const CmdBuf& buf, size_t i) {
    const size_t k = i + 6;
    if (k < buf.cmds.size() && buf.cmds[k].type == CMD_DRAW && buf.cmds[k].arg < buf.draws.size()) {
        const char* r = reinterpret_cast<const char*>(&buf.draws[buf.cmds[k].arg]);
        Pld(r); Pld(r + 32); Pld(r + 64); Pld(r + 96);
    }
}

// ---- GXV_LATEDIRECT_MEMO: the textures whose alpha some record of the buffer reads (LateDirect's r4r8 walk, for all textures at once)
struct AlphaReadMemo {
    const CmdBuf* buf = nullptr;
    uint64_t frame = ~0ull, epoch = ~0ull;
    size_t cmds = 0;
    unsigned shaderRegs = 0;
    std::vector<uint32_t> ids; // sorted, unique
};
AlphaReadMemo g_arm;
// findSrc as LateDirect's (fragment only)
inline const ShaderSource* FsFor(const CmdBuf& buf, uint16_t id) {
    if (id < g_fsSrc.size() && g_fsSrc[id]) return g_fsSrc[id];
    for (const ShaderSource* s : buf.shaders)
        if (s && s->fragment && s->id == id) return s;
    return nullptr;
}
bool TexAlphaRead(const CmdBuf& buf, uint32_t texId) {
    // (the set does not depend on the commands' order, so opasort's reordering keeps it; a new buffer, a new execution (g_epoch, ExecuteFrame) or new shaders make it again)
    if (g_arm.buf != &buf || g_arm.frame != buf.frame || g_arm.epoch != g_epoch || g_arm.cmds != buf.cmds.size() || g_arm.shaderRegs != g_shaderRegs) {
        g_arm.buf = &buf;
        g_arm.epoch = g_epoch;
        g_arm.frame = buf.frame;
        g_arm.cmds = buf.cmds.size();
        g_arm.shaderRegs = g_shaderRegs;
        g_arm.ids.clear();
        for (const Cmd& c : buf.cmds) {
            if (c.type == CMD_DRAW) {
                const DrawRec& dr = buf.draws[c.arg];
                const ShaderSource* fss = nullptr;
                bool looked = false;
                for (int m = 0; m < 8; ++m) {
                    if (!(dr.texMask & (1u << m))) continue;
                    if (!looked) { fss = FsFor(buf, dr.fsId); looked = true; }
                    const uint32_t chan = fss ? fss->texChan : 0xFFFFFFFFu;
                    if (((chan >> (4 * m)) & 8u) != 0) g_arm.ids.push_back(dr.tex[m].texId);
                }
            } else if (c.type == CMD_COPY_TEX) {
                const CopyTexCmd& u = buf.copyTex[c.arg];
                if (u.depth || u.mat[0][3] != 0 || u.mat[1][3] != 0 || u.mat[2][3] != 0 || u.mat[3][3] != 0) g_arm.ids.push_back(u.srcTex);
            }
        }
        std::sort(g_arm.ids.begin(), g_arm.ids.end());
        g_arm.ids.erase(std::unique(g_arm.ids.begin(), g_arm.ids.end()), g_arm.ids.end());
    }
    return std::binary_search(g_arm.ids.begin(), g_arm.ids.end(), texId);
}
// LateDirect's token tests on a shader's text (u_tev[k] for a fragment, u_lt[k] for a vertex shader), k = 0..7, made once per text.
// Keyed by the ShaderSource and its keyHash and length (a freed source whose address comes back with another text is not mistaken for it).
struct TokEntry { const ShaderSource* s; uint64_t hash; size_t len; uint8_t mask; };
TokEntry g_tok[256] = {};
uint32_t TokMask(const ShaderSource* s, bool tev) {
    TokEntry& e = g_tok[((reinterpret_cast<uintptr_t>(s) >> 4) ^ (tev ? 0x80u : 0u)) & 255u];
    if (e.s == s && e.hash == s->keyHash && e.len == s->text.size()) return e.mask;
    static const char* const kTev[8] = {"u_tev[0]", "u_tev[1]", "u_tev[2]", "u_tev[3]", "u_tev[4]", "u_tev[5]", "u_tev[6]", "u_tev[7]"};
    static const char* const kLt[8] = {"u_lt[0]", "u_lt[1]", "u_lt[2]", "u_lt[3]", "u_lt[4]", "u_lt[5]", "u_lt[6]", "u_lt[7]"};
    uint8_t m = 0;
    for (int k = 0; k < 8; ++k)
        if (s->text.find(tev ? kTev[k] : kLt[k]) != std::string::npos) m |= static_cast<uint8_t>(1u << k);
    e = TokEntry{s, s->keyHash, s->text.size(), m};
    return m;
}
} // namespace gxmeng
