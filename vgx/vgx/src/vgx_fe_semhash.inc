// GXV_FE_SEMHASH (test builds): one hash a picture of what the finished command buffer MEANS. Included by vgx_draw.cpp, just before FrontPresent.
//
// HashBuf (GXV_HASH) mixes the uniform arena byte for byte, so it changes when a block merely lies somewhere else or is written once instead of twice.
// Here every draw is hashed with the VALUES its shaders read: the record without its arena offsets, then of each block exactly the rows the vertex and
// fragment shader declare. Everything else in the buffer goes through HashBuf as it is. Two runs of the same scene that print the same lines gave the
// back end the same work, draw by draw, in the same order: the proof the front-end switches (GXV_FE_KEEP, GXV_FE_FAST, GXV_FE_PALJOB) are held to.
//   GXV_FE_SEMHASH=1        "[semhash] picture n: h (draws d)" on stderr, every picture
//   GXV_FE_SEMHASH_DUMP=n   and for picture n one line a draw (what differs, where)
#if !defined(MELEE_VITA_RELEASE)
static void FeSemHashPicture() {
    static const long on = EnvInt("GXV_FE_SEMHASH", 0), dump = EnvInt("GXV_FE_SEMHASH_DUMP", -1);
    if (!on) return;
    const bool say = dump >= 0 && static_cast<uint64_t>(dump) == g_frame;
    uint64_t h = 0;
    const UniArena& uni = g_buf.uni;
    uint32_t n = 0;
    for (const Cmd& c : g_buf.cmds) {
        if (c.type != CMD_DRAW) { const uint32_t t = c.type; h = XXH3_64bits_withSeed(&t, sizeof t, h); continue; }
        const DrawRec& d = g_buf.draws[c.arg];
        const ShaderSource* const vs = d.vsId < g_vsReg.sources.size() ? g_vsReg.sources[d.vsId].get() : nullptr;
        const ShaderSource* const fs = d.fsId < g_fsReg.sources.size() ? g_fsReg.sources[d.fsId].get() : nullptr;
        DrawRec z = d;
        for (uint32_t& o : z.ublock) o = o == kNoBlock ? 0u : 1u;
        // (field by field where the record has padding: the value-initialised copy keeps the padding of the original, which is not part of it)
        const uint32_t a[] = {z.vsId, z.fsId, z.prim, z.texMask, z.cover, z.ab, z.joined, z.playerMark, static_cast<uint32_t>(static_cast<uint16_t>(z.exX)), static_cast<uint32_t>(static_cast<uint16_t>(z.exY)),
                              static_cast<uint32_t>(static_cast<uint16_t>(z.exW)), static_cast<uint32_t>(static_cast<uint16_t>(z.exH)), z.layoutMask, z.vbuf, z.vtxOffset, z.vtxCount, z.idxOffset, z.idxCount, z.vtxFirst, z.vchunk,
                              z.coverCull, z.hud, z.stOp, z.occ, z.clearQ, z.depthMark, z.clearRgba, z.fuseFs, z.owner};
        uint64_t r = XXH3_64bits(a, sizeof a);
        r = XXH3_64bits_withSeed(&z.rs, sizeof z.rs, r);
        const uint64_t rRec = r;
        r = XXH3_64bits_withSeed(z.tex, sizeof z.tex, r);
        const uint64_t rTex = r;
        uint64_t hb[7] = {};
        auto part = [&](int k, int b, uint32_t skip, uint32_t rows) {
            if (!rows) return;
            const uint32_t o = d.ublock[b];
            if (o == kNoBlock) { hb[k] = 1; return; }
            if (o > uni.size() || uni.size() - o < skip) { hb[k] = 2; return; }
            hb[k] = XXH3_64bits(uni.data() + o + skip, std::min<size_t>(rows * 4u, uni.size() - o - skip) * 4u); // (texm blocks may end before the declared rows: what is there)
        };
        part(0, UB_PROJ, 0, 4);
        if (vs) {
            part(1, UB_MV, 0, vs->nMv);
            part(2, UB_TEXM, 0, vs->nTm);
            part(3, UB_TEXM, 96, vs->nPtm);
            part(4, UB_PAL, 0, vs->nPal);
            part(5, UB_LIGHT, 0, vs->nLtCanon ? vs->nLtCanon : vs->nLt);
        }
        if (fs) part(6, UB_TEV, 0, fs->nTevCanon);
        r = XXH3_64bits_withSeed(hb, sizeof hb, r);
        h = XXH3_64bits_withSeed(&r, sizeof r, h);
        if (say)
            for (uint32_t m = d.texMask; m; m &= m - 1) {
                const TexBind& t = d.tex[__builtin_ctz(m)];
                std::fprintf(stderr, "[semhash] draw %u unit %d: texture %u wrap %u%u filter %u%u lod %d %u\n", n, __builtin_ctz(m), t.texId, t.wrapS, t.wrapT, t.minFilter, t.magFilter, t.lodSteps, t.lodWhy);
            }
        if (say)
            std::fprintf(stderr, "[semhash] draw %u: vs %u fs %u vbuf %u idx %u+%u rec %08x tex %08x proj %08x mv %08x tm %08x ptm %08x pal %08x lt %08x tev %08x\n", n, d.vsId, d.fsId, d.vbuf, d.idxOffset, d.idxCount,
                         static_cast<uint32_t>(rRec), static_cast<uint32_t>(rTex), static_cast<uint32_t>(hb[0]), static_cast<uint32_t>(hb[1]), static_cast<uint32_t>(hb[2]), static_cast<uint32_t>(hb[3]),
                         static_cast<uint32_t>(hb[4]), static_cast<uint32_t>(hb[5]), static_cast<uint32_t>(hb[6]));
        ++n;
    }
    // the rest: vertices, indices, uploads, shaders, copies, passes (HashBuf without the draws and the arena)
    std::vector<DrawRec> draws;
    UniArena arena;
    draws.swap(g_buf.draws);
    arena.swap(g_buf.uni);
    h = HashBuf(g_buf, h, false);
    draws.swap(g_buf.draws);
    arena.swap(g_buf.uni);
    std::fprintf(stderr, "[semhash] picture %llu: %016llx (draws %u)\n", static_cast<unsigned long long>(g_frame), static_cast<unsigned long long>(h), n);
}
#else
static inline void FeSemHashPicture() {}
#endif
