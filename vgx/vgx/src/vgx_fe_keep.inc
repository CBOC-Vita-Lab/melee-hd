// GXV_FE_KEEP (front end; default 0, but on with GXV_FE_FAST): the native draws' TEV and texture-matrix blocks by content number (vgx_fe_keep.h). Included by vgx_hsdnative.cpp, inside
// its anonymous namespace. 1: on; 2: on, and every block handed out is compared with the material's own (counted as "wrong", must stay 0).
// Re-read between matches (MELEE_AB). GXV_FE_FAST needs it and turns it on. Log: "[fe2] keep" every 600 pictures (test builds).
port::AbKnob g_keepKnob("GXV_FE_KEEP", 0);
port::AbKnob g_fastKnob("GXV_FE_FAST", 1); // (vgx_fe_fast.inc)
int g_keepMode = 0;
unsigned g_keepGen = 0;
constexpr uint32_t kKeepCalm = 8; // a block that changed in one of the last 8 pictures is written straight into the arena, as without the switch
struct KeepStats { uint32_t looked = 0, moving = 0, written = 0, full = 0, wrong = 0; } g_keepStats;

// The switch, latched where no block is half way: a change (between two matches) makes every material look its blocks up again.
bool KeepOn() {
    if (__builtin_expect(g_keepGen != melee_ab_generation(), 0)) {
        g_keepGen = melee_ab_generation();
        const int mode = split::g_on ? 0 : (g_fastKnob.get() != 0 && g_keepKnob.get() == 0) ? 1 : g_keepKnob.get();
        if (mode != g_keepMode) {
            for (MobjEntry& me : g_mobjs)
                for (MobjVariant& v : me.variants) {
                    g_keep.Release(v.tevKeep);
                    g_keep.Release(v.texmKeep);
                    v.tevKeep = v.texmKeep = 0;
                    v.tevSlotValid = v.texmSlotValid = false;
                    v.tevFrame = v.texmFrame = 0;
                }
            g_keepMode = mode;
        }
    }
    return g_keepMode != 0 && !split::g_on;
}

int KeepMode() { return g_keepMode; }

inline uint32_t FogHashNow() { // (one a state of the fog registers)
    static uint32_t gen = 0, hash = 0;
    if (gen != g.fogGen || !gen) { hash = hsdn_bridge::LiveFogHash(); gen = g.fogGen; }
    return hash;
}
// This picture's copy of a TEV block, one for equal blocks (as the ordinary path has it).
uint32_t EpochTev(const float* block, uint32_t words, uint64_t epoch) {
    if (g_lastTevEpoch == epoch && g_lastTevOff != kNoBlock && g_lastTevLen == words && SameWords(g_lastTevWords, block, words)) return g_lastTevOff;
    const uint64_t th = XXH3_64bits(block, static_cast<size_t>(words) * 4u);
    EpochTevCacheEntry& tc = g_epochTevCache[th & 63u];
    if (!(tc.epoch == epoch && tc.off != kNoBlock && tc.len == words && tc.hash == th && SameWords(tc.words, block, words))) {
        tc.off = hsdn_bridge::PushUniBlock(UB_TEV, block, words);
        tc.epoch = epoch;
        tc.hash = th;
        tc.len = words;
        CopyWords(tc.words, block, words);
    }
    CopyWords(g_lastTevWords, block, words);
    g_lastTevLen = words;
    g_lastTevOff = tc.off;
    g_lastTevEpoch = epoch;
    return tc.off;
}

// Where this picture's arena has block `id`.
inline uint32_t KeepOffset(uint16_t id, int block, uint32_t epoch) {
    fekeep::Hot& h = g_keep.At(id);
    if (__builtin_expect(h.tag != 0, 0)) {
        // a fogged TEV block is kept without the fog's values: all materials that differ in nothing else share it, and a fog that moves (six stages move it
        // every picture) is written into these few copies
        const uint32_t now = FogHashNow();
        if (h.epoch == epoch && h.live == now) return h.off;
        float tb[fekeep::kMaxWords];
        CopyWords(tb, g_keep.Words(id), h.words);
        hsdn_bridge::PatchFogWords(h.tag, tb);
        h.off = hsdn_bridge::PushUniBlock(block, tb, h.words);
        h.epoch = epoch;
        h.live = now;
        ++g_keepStats.written;
        return h.off;
    }
    if (h.epoch == epoch) return h.off;
    h.off = hsdn_bridge::PushUniBlock(block, g_keep.Words(id), h.words);
    h.epoch = epoch;
    ++g_keepStats.written;
    return h.off;
}
// Whether to look the block's number up now: after it changed, unless it changes all the time, or once it has been still for a while.
inline bool KeepLook(uint16_t& id, uint32_t& chg, bool changed, uint32_t picture) {
    if (!changed) return !id && picture - chg >= kKeepCalm;
    g_keep.Release(id);
    id = 0;
    const bool moving = chg != 0 && picture - chg < kKeepCalm;
    chg = picture ? picture : 1u;
    if (moving) ++g_keepStats.moving;
    return !moving;
}
inline void KeepLooked(uint16_t id) { ++g_keepStats.looked; if (!id) ++g_keepStats.full; }

void RefreshIndTexSizeIfDirty(const MobjCold& mc, MobjVariant& v, MobjVariantCold& vc);

// UB_TEV of a draw. When the block changes is decided as for the finishing thread's persistent slots (tevSlotValid; HandleDrawPobj, split::g_on), but for the
// live fog, which is no part of what is kept.
uint32_t KeepTev(const MobjCold& mc, MobjVariant& v, MobjVariantCold& vc, uint64_t epoch, uint32_t picture) {
    const uint32_t words = v.tevLen <= 128u ? v.tevLen : 128u;
    const uint8_t fog = v.fsHasFog ? vc.fsKey.fog : 0;
    const bool changed = !v.tevSlotValid || v.indSizeDirty;
    if (__builtin_expect(changed, 0)) {
        RefreshIndTexSizeIfDirty(mc, v, vc);
        v.tevSlotValid = true;
        v.tevFrame = 0;
    }
    if ((changed || !v.tevKeep) && KeepLook(v.tevKeep, v.tevChg, changed, picture)) {
        if (fog) {
            float tb[128];
            CopyWords(tb, vc.tevBlock, words);
            hsdn_bridge::ClearFogWords(fog, tb);
            v.tevKeep = g_keep.Intern(tb, words, fog);
        } else v.tevKeep = g_keep.Intern(vc.tevBlock, words);
        KeepLooked(v.tevKeep);
    }
    if (v.tevKeep) {
        const uint32_t off = KeepOffset(v.tevKeep, UB_TEV, static_cast<uint32_t>(epoch));
        if (__builtin_expect(g_keepMode == 2, 0)) {
            float a[128], b[128];
            CopyWords(a, vc.tevBlock, words);
            CopyWords(b, g_keep.Words(v.tevKeep), words);
            if (fog) { hsdn_bridge::PatchFogWords(fog, a); hsdn_bridge::PatchFogWords(fog, b); }
            if (!SameWords(a, b, words)) ++g_keepStats.wrong;
        }
        return off;
    }
    if (v.tevFrame == epoch && v.tevOff != kNoBlock && (!fog || v.fogHash == FogHashNow())) return v.tevOff;
    if (fog) {
        hsdn_bridge::PatchFogWords(fog, vc.tevBlock);
        v.fogHash = FogHashNow();
        v.fogGen = g.fogGen;
    }
    return EpochTev(vc.tevBlock, words, epoch);
}
// UB_TEXM of a draw whose texture matrices do not come from its own packet.
uint32_t KeepTexm(MobjVariant& v, const MobjVariantCold& vc, uint64_t epoch, uint32_t picture) {
    const bool changed = !v.texmSlotValid;
    if (changed) { v.texmSlotValid = true; v.texmFrame = 0; }
    if ((changed || !v.texmKeep) && KeepLook(v.texmKeep, v.texmChg, changed, picture)) {
        v.texmKeep = g_keep.Intern(vc.texmBlock, v.texmLen);
        KeepLooked(v.texmKeep);
    }
    if (v.texmKeep) {
        if (__builtin_expect(g_keepMode == 2, 0) && !SameWords(g_keep.Words(v.texmKeep), vc.texmBlock, v.texmLen)) ++g_keepStats.wrong;
        return KeepOffset(v.texmKeep, UB_TEXM, static_cast<uint32_t>(epoch));
    }
    if (v.texmFrame == epoch && v.texmOff != kNoBlock) return v.texmOff;
    return hsdn_bridge::PushUniBlock(UB_TEXM, vc.texmBlock, v.texmLen);
}
