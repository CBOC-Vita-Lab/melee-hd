// GXV_FE_FAST (front end; default 1, 0 in Safe Start; needs GXV_FE_KEEP's numbers and turns them on): native draws kept from picture to picture. Included by
// vgx_hsdnative.cpp, inside its anonymous namespace, after HandleDrawPobj's helpers.
//
// Nine draws in ten are last picture's draw with other matrices: same material, same geometry, same state, same place in the order. The ordinary path finds
// that out again each time from some 30 cache lines spread over six tables (material, its cold half, its variant, geometry, chunk list, texture cache
// entries), nearly all of them out of the console's 2 MiB cache by then. Here the first run leaves the finished record in one place (fefast::Draw, 5 lines,
// pool in drawing order), with what it was made from; the next run checks that with a dozen compares against small tables that stay in the cache, asks
// for the light, matrix and kept blocks, and writes the record.
//
// What a record depends on, and how a change is seen:
//   material registers, textures, variants      MobjHot::gen: a new number at every packet that changes them and at every texture found changed
//   material / ambient colour                   not in the record: MobjHot::chan, current by itself (the light block)
//   geometry, its buffer                        g_pobjGen, the same way
//   fog type, light trim, EFB alpha, MSAA       FastContext (compared by value)
//   TEV and texture-matrix values               MobjHot::blocks and the serial of the kept block (the live fog's values are put in per picture: KeepOffset)
//   texture contents                            the guest write epoch and the texture cache's generations; when either moved, and every 8th picture anyway
//                                               (the cache's "last used" stamp; every picture near a texture budget), EnsureMobjTextures itself is asked
//   viewport, scissor, projection, lights       read live, by the same code
// Not kept: draws with matrices from the register file, texture matrices from the packet, global palettes as textures, textures waiting
// for an HD replacement, more than one chunk or more than four textures.
//
//   GXV_FE_FAST=0  off   =1  on    =2  check: the kept record is made too, compared with the ordinary one field by field and block by block, thrown away ("wrong" must be 0)
//   GXV_FE_FASTPF=<n>  (default 3) how many draws ahead the next draws' lines are asked for; 0: not at all
//
// GXV_NATIVECULL (default 1): a kept draw whose box (a skinned part's: every matrix's box) lies outside the view is not sent on at all: pieces of the stage, and
// the fighters' mirror images at Fountain of Dreams. vgx's own test for that, GXV_STATICCULL (_PAL), never saw a native draw ("static runs culled 0.0 of 0.0" in every
// console log), so they went through the rest of the front end, the back end and the GPU's vertex stage to be clipped away there. The picture is the same bit for
// bit (GXV_STATICCULL has the reasons). Only kept draws: a part's first draw, and the one after its material changed, goes the ordinary way wherever it is, so that its programs are there when it comes into view. Its
// textures are stamped as used like a drawn one's. Not between the HUD markers, not with GXV_FE_FAST=2.
// Re-read between matches (MELEE_AB). Log: "[fe2] fast" every 600 pictures (test builds).

struct MobjHot { uint32_t gen = 0, blocks = 0; uint32_t chan[4] = {}; }; // [mobj handle]; gen 0: no material
std::vector<MobjHot> g_mobjHot;
std::vector<uint32_t> g_pobjGen; // [buf handle]; 0: no geometry
struct NativeBox {
    float mn[3], mx[3];   // the geometry's box
    const RowBox* rows;   // not null: its vertices name their matrix, and these are the boxes of each (PobjEntry::rowBoxes from [1])
    uint32_t n;           // boxes; 0: not known
};
std::vector<NativeBox> g_pobjBox; // [buf handle]; a line each on the console
port::AbKnob g_nativeCullKnob("GXV_NATIVECULL", 1);
bool g_nativeCull = false;
uint32_t g_hotGen = 0;
inline uint32_t NewHotGen() { if (++g_hotGen == 0) g_hotGen = 1; return g_hotGen; }
void TouchMobj(uint32_t h) { if (h < g_mobjHot.size()) g_mobjHot[h].gen = NewHotGen(); }
inline void TouchBlocks(uint32_t h) { if (h < g_mobjHot.size()) g_mobjHot[h].blocks = NewHotGen(); }
inline void TouchPobj(uint32_t h, bool valid) {
    if (h >= g_pobjGen.size()) g_pobjGen.resize(h + 1u, 0u);
    g_pobjGen[h] = valid ? NewHotGen() : 0u;
    if (h >= g_pobjBox.size()) g_pobjBox.resize(h + 1u, NativeBox{});
    NativeBox& b = g_pobjBox[h];
    b = NativeBox{};
    if (!valid) return;
    const PobjEntry& pe = g_pobjs[h];
    if (pe.rowBoxes.size() < 2u) return;
    std::memcpy(b.mn, pe.rowBoxes[0].mn, sizeof b.mn);
    std::memcpy(b.mx, pe.rowBoxes[0].mx, sizeof b.mx);
    b.rows = (pe.vcdMtxMask & 1u) ? &pe.rowBoxes[1] : nullptr; // (the entry's until its geometry is replaced or freed, and then this is called)
    b.n = static_cast<uint32_t>(pe.rowBoxes.size()) - 1u;
}

constexpr uint32_t kFastMax = 1536, kFastSlots = 4096; // draws kept (a match has 750, the results 1,060); index slots
fefast::Draw* g_fast = nullptr;  // [0] is nobody's; made at the first picture that asks for it (2 x 240 KiB)
uint16_t* g_fastAt = nullptr;    // open hash table of indices into g_fast
fefast::Draw* g_fastOther = nullptr; // the pool's second half: FastRepack copies from one to the other
uint16_t* g_fastSeen = nullptr;  // the records of the picture being noted for it, in drawing order
uint32_t g_fastSeenN = 0, g_fastSeq = 0, g_fastSeqOf = 0, g_fastPackAt = 0;
bool g_fastNote = false, g_fastFull = false;
uint32_t g_fastPacks = 0;        // since the records were started
uint32_t g_fastN = 1, g_fastLast = 0;
int g_fastMode = 0, g_fastPf = 0;
unsigned g_fastGen = 0;
bool g_fastDead = false;         // (no memory: off for the run)
port::AbKnob g_fastPfKnob("GXV_FE_FASTPF", 3);
struct FastStats { uint32_t pics = 0, draws = 0, kept = 0, told = 0, moved = 0, tex = 0, state = 0, block = 0, made = 0, resets = 0, checked = 0, wrong = 0, not_[6] = {}, near_ = 0, packs = 0, boxes = 0, culled = 0, culledRows = 0; } g_fastStats;
uint64_t g_fastPic = 0;
uint32_t g_fastStamp = 0; // which pictures stamp a kept draw's textures as used: all (0) or every 8th (7)

// The texture cache's state as one number.
hsdn_tex::CacheGens g_texGens{};
uint32_t g_texCopyAddrs = 0, g_texGen = 1;
inline bool TexGensCurrent() { // false: the cache is being checked (GXV_TEXVERIFY)
    const hsdn_tex::CacheGens cg = hsdn_tex::GetCacheGens();
    if (__builtin_expect(cg.erase != g_texGens.erase || cg.copies != g_texGens.copies || cg.patch != g_texGens.patch || cg.verify != g_texGens.verify ||
                         g_texCopyAddrs != g_newCopyAddrEpoch, 0)) {
        g_texGens = cg;
        g_texCopyAddrs = g_newCopyAddrEpoch;
        if (++g_texGen == 0) g_texGen = 1;
    }
    return !cg.verify;
}

void FastForget() {
    if (g_fastAt) std::memset(g_fastAt, 0, kFastSlots * sizeof(uint16_t));
    if (g_fast) g_fast[0].next = 0;
    g_fastN = 1;
    g_fastLast = 0;
    g_fastNote = g_fastFull = false;
    g_fastSeq = g_fastSeqOf = 0;
    g_fastPackAt = g_fastPacks = 0;
    ++g_fastStats.resets;
}
inline uint32_t FastHash(uint32_t mh, uint32_t ph, uint32_t w) {
    uint32_t h = mh * 2654435761u ^ ph * 2246822519u ^ w * 3266489917u;
    return (h ^ (h >> 15)) & (kFastSlots - 1u);
}
uint32_t FastFind(uint32_t mh, uint32_t ph, uint32_t w) {
    for (uint32_t s = FastHash(mh, ph, w);; s = (s + 1u) & (kFastSlots - 1u)) {
        const uint32_t i = g_fastAt[s];
        if (!i) return 0;
        if (g_fast[i].mobj == mh && g_fast[i].pobj == ph && g_fast[i].word == w) return i;
    }
}
// The records in the order one picture drew them, the ones it did not draw after them. They are made in the order draws first appear in, over the match's first
// seconds; once the picture has settled, neighbours in the picture are not neighbours in memory any more. (About 100 KiB, at most four times a scene for that.)
// Also when the pool is full (items that came and went leave theirs behind): then only what that picture drew stays.
void FastRepack() {
    static uint16_t to[kFastMax];
    std::memset(to, 0, sizeof to);
    uint32_t n = 1;
    for (uint32_t i = 0; i < g_fastSeenN; ++i) if (!to[g_fastSeen[i]]) to[g_fastSeen[i]] = static_cast<uint16_t>(n++);
    if (!g_fastFull) for (uint32_t i = 1; i < g_fastN; ++i) if (!to[i]) to[i] = static_cast<uint16_t>(n++);
    for (uint32_t i = 0; i < g_fastN; ++i) {
        if (i && !to[i]) continue;
        g_fastOther[to[i]] = g_fast[i];
        g_fastOther[to[i]].next = to[g_fast[i].next];
    }
    std::swap(g_fast, g_fastOther);
    g_fastN = n;
    g_fastFull = false;
    g_fastLast = to[g_fastLast];
    std::memset(g_fastAt, 0, kFastSlots * sizeof(uint16_t));
    for (uint32_t i = 1; i < g_fastN; ++i) {
        uint32_t s = FastHash(g_fast[i].mobj, g_fast[i].pobj, g_fast[i].word);
        while (g_fastAt[s]) s = (s + 1u) & (kFastSlots - 1u);
        g_fastAt[s] = static_cast<uint16_t>(i);
    }
    ++g_fastStats.packs;
}
// At the start of a picture. Out of order for a while (fewer than 7 of 8 next draws are the next record): note one picture's order, then pack.
void FastPicture() {
    if (g_fastNote) {
        g_fastNote = false;
        if (g_fastSeenN > 32u) FastRepack();
        else if (g_fastFull) FastForget();
        g_fastPackAt = 0;
        g_fastSeq = g_fastSeqOf = 0;
        return;
    }
    if (__builtin_expect(g_fastFull, 0)) { g_fastNote = true; g_fastSeenN = 0; return; }
    if (g_fastPacks >= 4u) return;
    if (++g_fastPackAt < 120u) { if (g_fastPackAt == 90u) g_fastSeq = g_fastSeqOf = 0; return; } // (the last 30 of 120 pictures are judged)
    if (g_fastSeqOf > 32u * 30u && g_fastSeq * 8u < g_fastSeqOf * 7u) { g_fastNote = true; g_fastSeenN = 0; ++g_fastPacks; }
    g_fastPackAt = 0;
}
void FastReport() {
#if !defined(MELEE_VITA_RELEASE)
    const FastStats& s = g_fastStats;
    if (port_log_summary && s.pics && (g_fastMode || g_keepMode)) {
        const double n = s.pics;
        if (g_fastMode)
            port_log_summary("[fe2] fast=%d pf=%d, %u pictures; a picture: native draws %.0f, kept %.0f (in order %.0f, next record in memory %.0f, values moving %.0f), not: material or geometry changed %.1f, textures %.1f, state %.1f, "
                             "no record %.1f (palette %.1f, hd %.1f, many textures %.1f, state %.1f, matrices %.1f); records %u, started over %u, packed %u; checked %u, WRONG %u", g_fastMode, g_fastPf, s.pics, s.draws / n,
                             s.kept / n, s.told / n, s.near_ / n, s.block / n, s.moved / n, s.tex / n, s.state / n, (s.draws - s.kept - s.culled - s.moved - s.tex - s.state) / n, s.not_[1] / n, s.not_[2] / n, s.not_[3] / n,
                             s.not_[4] / n, s.not_[5] / n, g_fastN - 1u, s.resets, s.packs, s.checked, s.wrong);
        if (g_nativeCull) port_log_summary("[fe2] cull=1: a picture: draws looked at %.0f, outside the view %.0f (skinned %.0f)", s.boxes / n, s.culled / n, s.culledRows / n);
        port_log_summary("[fe2] keep=%d: a picture: blocks written %.0f, looked up %.1f, moving %.1f; %u different ones kept, %u KiB; table full %u, WRONG %u", g_keepMode, g_keepStats.written / n,
                         g_keepStats.looked / n, g_keepStats.moving / n, g_keep.Live(), g_keep.Bytes() >> 10, g_keepStats.full, g_keepStats.wrong);
    }
#endif
    g_fastStats = FastStats{};
    g_keepStats = KeepStats{};
}
// Once per draw: the switches (a change starts over) and the picture count.
inline int FastMode(uint64_t frame) {
    if (__builtin_expect(g_fastGen != melee_ab_generation(), 0)) {
        g_fastGen = melee_ab_generation();
        FastReport();
        g_fastMode = g_fastDead ? 0 : g_fastKnob.get();
        g_fastPf = std::clamp(g_fastPfKnob.get(), 0, 6);
        g_nativeCull = g_nativeCullKnob.get() != 0 && g_fastMode == 1;
        if (g_fastMode && !g_fast) {
            g_fast = static_cast<fefast::Draw*>(std::malloc(2u * kFastMax * sizeof(fefast::Draw) + 32u));
            g_fastSeen = static_cast<uint16_t*>(std::malloc(kFastMax * sizeof(uint16_t)));
            g_fastAt = static_cast<uint16_t*>(std::calloc(kFastSlots, sizeof(uint16_t)));
            if (!g_fast || !g_fastAt || !g_fastSeen) { std::free(g_fast); std::free(g_fastAt); std::free(g_fastSeen); g_fast = nullptr; g_fastAt = g_fastSeen = nullptr; g_fastDead = true; g_fastMode = 0; }
            else {
                g_fast = reinterpret_cast<fefast::Draw*>((reinterpret_cast<uintptr_t>(g_fast) + 31u) & ~static_cast<uintptr_t>(31u)); // (whole lines; never freed)
                g_fastOther = g_fast + kFastMax;
                std::memset(static_cast<void*>(g_fast), 0, sizeof(fefast::Draw));
            }
        }
        if (g_fastMode) FastForget(); // (what the records were made with may have changed: GXV_HSDN_VCACHE ...)
    }
    if (__builtin_expect(g_fastPic != frame, 0)) {
        g_fastPic = frame;
        if (++g_fastStats.pics >= 600) FastReport();
        if (g_fastMode) FastPicture();
        g_fastStamp = hsdn_tex::StampEveryPicture() ? 0u : 7u;
    }
    return g_fastMode;
}

// The parts the ordinary path and a kept draw share.
inline void LiveVpSc(uint64_t frame) {
    const uint32_t cur = g.vpScGen;
    if (g_vpScFrame != frame || g_vpScGen != cur) {
        hsdn_bridge::BuildLiveVpSc(g_liveVpSc, g_liveEfbAlpha);
        g_vpScFrame = frame;
        g_vpScGen = cur;
    }
}
inline void LiveProj(uint64_t epoch) {
    const uint32_t cur = g.projGen;
    if (g_projFrame != epoch || g_projOff == kNoBlock || g_projGen != cur) {
        hsdn_bridge::BuildProjBlock(g_projOff);
        g_projFrame = epoch;
        g_projGen = cur;
    }
}
// The light block of (what the shader reads, the channel colours, the lights of the moment): the picture's one, or a new one.
uint32_t LightBlock(uint32_t meta, const uint32_t chan[4], uint64_t epoch) {
    const uint32_t gen = g.lightGen, n = meta & 0xFFu;
    EpochLightCacheEntry& lc = g_epochLightCache[HashLightKey(meta, chan) & 63u];
    if (lc.epoch == epoch && lc.lightGen == gen && lc.lightMeta == meta && lc.lightOff != kNoBlock && SameWords(lc.chan, chan, 4)) return lc.lightOff;
    uint32_t lw[8 * 13];
    for (uint32_t i = 0; i < n && i < 8u; ++i) std::memcpy(lw + i * 13u, hsdn_bridge::LiveLightWordsPtr(static_cast<int>(i)) + 3, 13u * sizeof(uint32_t));
    uint32_t off = kNoBlock;
    hsdn_bridge::BuildLightBlockMeta(meta, chan, lw, off);
    lc.epoch = epoch;
    lc.lightGen = gen;
    lc.lightMeta = meta;
    std::memcpy(lc.chan, chan, 4u * sizeof(uint32_t));
    lc.lightOff = off;
    lc.lightSig = LightSig(n); // (the ordinary path takes it over with the entry)
    return off;
}

inline uint32_t PktWord(const HsdNativeDrawPobjPkt* pkt) {
    return static_cast<uint32_t>(pkt->cull & 3u) | (static_cast<uint32_t>(pkt->mtx_mode) << 8) | (static_cast<uint32_t>(pkt->pal_count) << 16) | (static_cast<uint32_t>(pkt->hdr.flags) << 24);
}
inline void FastPld(const void* p, uint32_t bytes) {
    const char* c = static_cast<const char*>(p);
    for (uint32_t i = 0; i < bytes; i += 32u) __builtin_prefetch(c + i, 0, 3);
}

// Which kept draw this packet is; 0: none. The draw that followed the last one the last time is nearly always it.
inline uint32_t FastIndex(const HsdNativeDrawPobjPkt* pkt, uint32_t w) {
    const uint32_t mh = pkt->mobj_handle, ph = pkt->buf_handle;
    const uint32_t guess = g_fast[g_fastLast].next;
    const fefast::Draw& f = g_fast[guess];
    if (__builtin_expect(guess != 0 && f.mobj == mh && f.pobj == ph && f.word == w, 1)) { ++g_fastStats.told; return guess; }
    return FastFind(mh, ph, w);
}
inline void FastTook(uint32_t at) {
    g_fast[g_fastLast].next = static_cast<uint16_t>(at);
    ++g_fastSeqOf;
    if (at == g_fastLast + 1u) { ++g_fastSeq; ++g_fastStats.near_; }
    if (__builtin_expect(g_fastNote, 0) && g_fastSeenN < kFastMax) g_fastSeen[g_fastSeenN++] = static_cast<uint16_t>(at);
    g_fastLast = at;
}
// The kept draw's blocks and record; kMoved: something moved, the ordinary path draws it (nothing was recorded); kUnseen: outside the view, nothing to draw.
enum FastResult : int { kMoved = 0, kDraw = 1, kUnseen = 2 };
FastResult FastDraw(const HsdNativeDrawPobjPkt* pkt, uint32_t at, uint64_t frame, uint64_t epoch, uint32_t ub[UB_COUNT]) {
    fefast::Draw& f = g_fast[at];
    const uint32_t mh = f.mobj;
    if (mh >= g_mobjHot.size() || f.pobj >= g_pobjGen.size() || g_mobjHot[mh].gen != f.mobjGen || g_pobjGen[f.pobj] != f.pobjGen) { ++g_fastStats.moved; return kMoved; }
    LiveVpSc(frame);
    uint32_t ctx;
    if (!hsdn_bridge::FastContext(ctx, g_liveEfbAlpha) || ctx != f.ctx) { ++g_fastStats.state; return kMoved; }
    if (!TexGensCurrent()) { ++g_fastStats.tex; return kMoved; }
    if (__builtin_expect(f.texGen != g_texGen || f.texEpoch != static_cast<uint32_t>(GuestWriteEpochFe()) || ((static_cast<uint32_t>(frame) + at) & g_fastStamp) == 0, 0)) {
        MobjEntry& me = g_mobjs[mh];
        MobjCold& mc = g_mobjCold[mh];
        if (f.var >= me.variants.size()) { ++g_fastStats.moved; return kMoved; }
        MobjVariant& v = me.variants[f.var];
        EnsureMobjTextures(me, mc, v, mc.variantsCold[f.var]);
        if (g_mobjHot[mh].gen != f.mobjGen || me.usesGlobalTlut || (mc.texHdWaitMask & v.texMask) || me.texWriteEpoch == ~0ull || !TexGensCurrent()) { ++g_fastStats.tex; return kMoved; }
        f.texGen = g_texGen;
        f.texEpoch = static_cast<uint32_t>(me.texWriteEpoch);
    }
    if (g_nativeCull && g_pobjBox[f.pobj].n && !IsSkinPal(f.perVtxPos) && !hsdn_bridge::InHud()) { // (IsSkinPal: the shader blends its matrices)
        const NativeBox& b = g_pobjBox[f.pobj];
        const float* const at0 = reinterpret_cast<const float*>(pkt + 1);
        ++g_fastStats.boxes;
        if (!b.rows) {
            if (hsdn_bridge::NativeOutside(b.mn, b.mx, at0)) { ++g_fastStats.culled; return kUnseen; }
        } else if (hsdn_bridge::NativeOutsideRows(b.rows, b.n, at0, pkt->mtx_mode == HSDN_MTX_RIGID ? 1u : std::min<uint32_t>(pkt->pal_count, HSDN_MAX_PAL_MTX))) {
            ++g_fastStats.culled; ++g_fastStats.culledRows;
            return kUnseen;
        }
    }
    // The two blocks by their numbers, while nothing wrote the material's values; else from the material, as the ordinary path has them.
    if (__builtin_expect(f.blocks == g_mobjHot[mh].blocks && f.tevId && g_keep.At(f.tevId).serial == f.tevSerial && (!(f.flags & fefast::kTexm) || (f.texmId && g_keep.At(f.texmId).serial == f.texmSerial)), 1)) {
        ub[UB_TEV] = KeepOffset(f.tevId, UB_TEV, static_cast<uint32_t>(epoch));
        ub[UB_TEXM] = f.texmId ? KeepOffset(f.texmId, UB_TEXM, static_cast<uint32_t>(epoch)) : kNoBlock;
    } else {
        ++g_fastStats.block;
        MobjEntry& me = g_mobjs[mh];
        MobjCold& mc = g_mobjCold[mh];
        if (f.var >= me.variants.size()) { ++g_fastStats.moved; return kMoved; }
        MobjVariant& v = me.variants[f.var];
        MobjVariantCold& vc = mc.variantsCold[f.var];
        v.tevOff = ub[UB_TEV] = KeepTev(mc, v, vc, epoch, static_cast<uint32_t>(frame));
        v.tevFrame = epoch;
        ub[UB_TEXM] = kNoBlock;
        if (f.flags & fefast::kTexm) {
            v.texmOff = ub[UB_TEXM] = KeepTexm(v, vc, epoch, static_cast<uint32_t>(frame));
            v.texmFrame = epoch;
        }
        f.blocks = g_mobjHot[mh].blocks;
        f.tevId = v.tevKeep;
        f.tevSerial = f.tevId ? g_keep.At(f.tevId).serial : 0u;
        f.texmId = (f.flags & fefast::kTexm) ? v.texmKeep : 0;
        f.texmSerial = f.texmId ? g_keep.At(f.texmId).serial : 0u;
    }

    LiveProj(epoch);
    ub[UB_PROJ] = g_projOff;
    ub[UB_LIGHT] = (f.flags & fefast::kLit) ? LightBlock(f.lightMeta, g_mobjHot[mh].chan, epoch) : kNoBlock;
    if (g_localMtxEpoch != epoch) {
        g_localMtxState.ResetFrame();
        g_localMtxEpoch = epoch;
    }
    const bool hasNrm = (pkt->hdr.flags & HSDN_DRAW_FLAG_HAS_NRM) != 0;
    const uint32_t k = pkt->mtx_mode == HSDN_MTX_RIGID ? 1u : std::min<uint32_t>(pkt->pal_count, HSDN_MAX_PAL_MTX);
    const float* const pos = reinterpret_cast<const float*>(pkt + 1);
    uint32_t noTexm = kNoBlock;
    hsdn_bridge::BuildLocalHsdnMtx(g_localMtxState, k, hasNrm, pos, hasNrm ? pos + k * 12u : nullptr, (f.flags & fefast::kNeedMv) != 0, (f.flags & fefast::kNeedPal) != 0,
                                   f.posRows, f.nrmRows, (f.flags & fefast::kNrmTex) != 0, nullptr, 0u, 0ull, ub[UB_MV], noTexm, ub[UB_PAL]);
    return kDraw;
}

// After the ordinary path drew it: the record for next time. `rs`, `useFs`, `chunk` are what it was drawn with.
void FastKeep(const HsdNativeDrawPobjPkt* pkt, uint32_t w, uint32_t at, const MobjEntry& me, const MobjCold& mc, uint32_t varIdx, const PobjEntry& pe, const RenderState& rs, uint16_t useFs,
              const hsdn_bridge::Chunk& chunk, bool nrmTexOn) {
    const uint32_t mh = pkt->mobj_handle;
    const MobjVariant& v = me.variants[varIdx];
    uint32_t ctx;
    if (!TexGensCurrent()) return;
    if (me.texCacheEraseGen != g_texGens.erase || me.texCacheCopiesGen != g_texGens.copies || me.texPatchGen != g_texGens.patch) { ++g_fastStats.not_[4]; return; }
    const uint32_t why = me.usesGlobalTlut ? 1u : (mc.texHdWaitMask & v.texMask) || me.texWriteEpoch == ~0ull ? 2u : __builtin_popcount(me.texMask) > static_cast<int>(fefast::kMaxTex) ? 3u
        : varIdx > 0xFFFFu || me.texMask != v.texMask || mh >= g_mobjHot.size() || pkt->buf_handle >= g_pobjGen.size() || !hsdn_bridge::FastContext(ctx, g_liveEfbAlpha) ? 4u : 5u;
    if (why != 5u) { ++g_fastStats.not_[why]; return; }
    for (uint32_t b = v.texMask; b; b &= b - 1u) { // (a texture in memory whose writes nobody notes is compared by content in every picture: the ordinary path)
        const int m = __builtin_ctz(b);
        if (mc.texEntry[m] && GuestWriteGenerationFe(mc.texData[m], mc.texSize[m]) == ~0ull) { ++g_fastStats.not_[2]; return; }
    }
    if (!at) {
        if (g_fastN >= kFastMax) { g_fastFull = true; return; } // (made room for at the next picture but one)
        at = g_fastN++;
        uint32_t s = FastHash(mh, pkt->buf_handle, w);
        while (g_fastAt[s]) s = (s + 1u) & (kFastSlots - 1u);
        g_fastAt[s] = static_cast<uint16_t>(at);
        g_fast[at].next = 0;
    }
    fefast::Draw& f = g_fast[at];
    f.mobj = mh;
    f.pobj = pkt->buf_handle;
    f.word = w;
    f.var = static_cast<uint16_t>(varIdx);
    f.mobjGen = g_mobjHot[mh].gen;
    f.blocks = g_mobjHot[mh].blocks;
    f.pobjGen = g_pobjGen[pkt->buf_handle];
    f.ctx = ctx;
    f.texGen = g_texGen;
    f.texEpoch = static_cast<uint32_t>(me.texWriteEpoch);
    f.tevId = v.tevKeep;
    f.tevSerial = f.tevId ? g_keep.At(v.tevKeep).serial : 0u;
    f.texmId = v.texmLen > 0 ? v.texmKeep : 0;
    f.texmSerial = f.texmId ? g_keep.At(f.texmId).serial : 0u;
    f.vsId = v.vsId;
    f.fsId = useFs;
    f.layoutMask = pe.layoutMask;
    f.vbuf = pe.vgxBufId;
    f.vtxOffset = chunk.vtxOffset;
    f.vtxCount = chunk.vtxCount;
    f.idxOffset = chunk.idxOffset;
    f.idxCount = chunk.idxCount;
    std::memcpy(f.rs, &rs, sizeof f.rs);
    f.texMask = me.texMask;
    f.posRows = v.needPal ? v.palPosRows : 0;
    f.nrmRows = v.needPal ? v.palNrmRows : 0;
    f.flags = static_cast<uint8_t>((v.needMv ? fefast::kNeedMv : 0) | (v.needPal ? fefast::kNeedPal : 0) | (nrmTexOn ? fefast::kNrmTex : 0) | (v.lightHasVecs ? fefast::kLit : 0) | (v.texmLen > 0 ? fefast::kTexm : 0));
    f.lightMeta = v.lightMeta;
    f.perVtxPos = mc.variantsCold[varIdx].vsKey.perVtxPos;
    uint8_t* t = f.tex[0];
    for (uint32_t bits = me.texMask; bits; bits &= bits - 1u, t += sizeof(TexBind)) std::memcpy(t, &me.tex[__builtin_ctz(bits)], sizeof(TexBind));
    if (at != g_fastLast) FastTook(at);
    ++g_fastStats.made;
}

// A kept draw between the HUD markers: its rectangle for the edge pass.
__attribute__((noinline)) void FastHudRect(const HsdNativeDrawPobjPkt* pkt, const fefast::Draw& f) {
    RenderState rs = g_liveVpSc;
    std::memcpy(static_cast<void*>(&rs), f.rs, sizeof f.rs);
    const PobjEntry& pe = g_pobjs[f.pobj];
    hsdn_bridge::NoteHudRect(rs, f.perVtxPos, f.texMask, pe.rowBoxes.data(), static_cast<uint32_t>(pe.rowBoxes.size()), reinterpret_cast<const float*>(pkt + 1),
                             pkt->mtx_mode == HSDN_MTX_RIGID ? 1u : std::min<uint32_t>(pkt->pal_count, HSDN_MAX_PAL_MTX));
}
__attribute__((noinline, cold)) void FastCheck(uint32_t at, const uint32_t ub[UB_COUNT]) {
    ++g_fastStats.checked;
    const int why = hsdn_bridge::CheckFastDraw(g_fast[at], g_liveVpSc, ub);
    if (!why) return;
    ++g_fastStats.wrong;
    static unsigned said = 0;
    if (said < 12 && port_log_summary) {
        ++said;
        port_log_summary("[WARN] [fe2] fast: WRONG record: material %u geometry %u: %s", static_cast<unsigned>(g_fast[at].mobj), static_cast<unsigned>(g_fast[at].pobj),
                         why == 1 ? "no draw" : why == 2 ? "shader" : why == 3 ? "geometry" : why == 4 ? "marks" : why == 5 ? "render state" : why == 6 ? "textures" : why == 7 ? "projection" : why == 8 ? "matrix"
                         : why == 9 ? "texture matrices" : why == 10 ? "post texture matrices" : why == 11 ? "palette" : why == 12 ? "lights" : "TEV values");
    }
}

// The packets after this one, as far as the stream has been handed over (its tokens lie back to back): the first lines of the one g_fastPf ahead, the rest of the
// one before that, whose header has arrived by now. A published packet does not change any more. GXV_FE_OUTPF=<n> (default 0): write hints for the next draw
// record and for n lines of the uniform arena after its end.
port::AbKnob g_outPfKnob("GXV_FE_OUTPF", 0);
inline const uint8_t* TokenPacket(const uint8_t* t) {
    const uint32_t tok = static_cast<uint32_t>(t[1]) | (static_cast<uint32_t>(t[2]) << 8) | (static_cast<uint32_t>(t[3]) << 16) | (static_cast<uint32_t>(t[4]) << 24);
    const uint32_t off = tok & 0x7FFFFFFFu;
    const uint8_t* const base = g_seg[tok >> 31];
    return base && off + 96u <= HSDN_NATIVE_SEG_SIZE ? base + off : nullptr;
}
inline void FastAheadPackets(const uint8_t* ahead, const uint8_t* end) {
    if (const int out = g_outPfKnob.get()) hsdn_bridge::PrefetchOut(static_cast<uint32_t>(out));
    if (!ahead) return;
    const uint8_t* t = ahead;
    for (int d = 1; d <= g_fastPf; ++d, t += 5) {
        if (end - t < 5 || t[0] != kHsdNativeOp) return;
        if (d < g_fastPf - 1) continue;
        const uint8_t* const pk = TokenPacket(t);
        if (!pk) return;
        if (d == g_fastPf) { FastPld(pk, 96); return; }
        const uint32_t bytes = reinterpret_cast<const HsdNativePktHdr*>(pk)->bytes; // (asked for a draw ago)
        const uintptr_t from = (reinterpret_cast<uintptr_t>(pk) & ~static_cast<uintptr_t>(31u)) + 96u, to = reinterpret_cast<uintptr_t>(pk) + std::min<uint32_t>(bytes, 1024u);
        for (uintptr_t a = from; a < to; a += 32u) __builtin_prefetch(reinterpret_cast<const void*>(a), 0, 3);
    }
}

// The lines the draws after this one will read: their kept records (by the order of the last picture) one step ahead of their use.
inline void FastAhead(uint32_t at) {
    uint32_t i = at, before = 0;
    for (int d = 0; d < g_fastPf && i; ++d) { before = i; i = g_fast[i].next; } // (each step's first line was asked for a draw ago)
    if (i) FastPld(&g_fast[i], 128);
    if (g_nativeCull && before && g_fast[before].pobj < g_pobjBox.size()) __builtin_prefetch(&g_pobjBox[g_fast[before].pobj], 0, 3);
}
