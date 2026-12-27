// GXV_FE_HSDNPF (front end): read-ahead hints for the native HSD draw packets. Included by vgx_hsdnative.cpp, inside its anonymous namespace,
// after g_mobjs / g_mobjCold / g_pobjs.
//
// The native packets lie back to back (4-byte aligned) in one segment, so when a draw packet is taken up the next one's address is known.
// A draw's own time on the console is mostly first touches of its material, geometry and packet lines, one after the other; these hints ask
// for the NEXT draw's lines while this draw is being made. Hints only: no value read here is used for anything but another hint, every handle
// is bounds-checked, so a stale or not yet published packet costs a wasted hint and nothing else. The picture cannot change.
//
//   GXV_FE_HSDNPF=<mask>  default 0 (off).  1: next draw's material and geometry entries, and the packet after it.  2: (after this draw) what
//   those entries point to (variants, chunk list, row boxes, the textures' cache entries).  4: the draw record this draw is followed by.
//   7 = all.  Re-read between matches (MELEE_AB).  Log: "[fepar] hsdnpf=m: draws d, next draw found n" every 2^17 draws and at a change.

port::AbKnob g_fePfKnob("GXV_FE_HSDNPF", 0);
int g_fePfMode = 0;
uint32_t g_fePfDraws = 0, g_fePfFound = 0;
MobjEntry* g_fePfMe = nullptr;       // the next draw's (stage 2 reads them a whole draw's work after stage 1 asked for them)
const MobjCold* g_fePfMc = nullptr;
const PobjEntry* g_fePfPe = nullptr;

inline void FePf(const void* p, uint32_t bytes) {
    if (!p) return;
    const char* c = static_cast<const char*>(p);
    for (uint32_t i = 0; i < bytes; i += 32u) __builtin_prefetch(c + i, 0, 3);
}

void FePfReport(int mode) {
    if (port_log_summary && g_fePfDraws)
        port_log_summary("[fepar] hsdnpf=%d: draws %u, next draw found %u", mode, unsigned(g_fePfDraws), unsigned(g_fePfFound));
    g_fePfDraws = g_fePfFound = 0;
}

// (at a draw packet, before it is handled) stage 1
void FePfAhead(const uint8_t* base, uint32_t off) {
    const int mode = g_fePfKnob.get();
    if (__builtin_expect(mode != g_fePfMode, 0)) { FePfReport(g_fePfMode); g_fePfMode = mode; }
    g_fePfMe = nullptr;
    g_fePfMc = nullptr;
    g_fePfPe = nullptr;
    if (mode & 4) hsdn_bridge::PrefetchDrawRec(); // (the record after this draw's: its lines are written next)
    if (!(mode & 3)) return;
    if (++g_fePfDraws >= (1u << 17)) FePfReport(mode);
    uint32_t at = off;
    for (int hop = 0; hop < 3; ++hop) { // (material patches lie between some draws)
        const auto* h = reinterpret_cast<const HsdNativePktHdr*>(base + at);
        const uint32_t step = (static_cast<uint32_t>(h->bytes) + 3u) & ~3u;
        if (!step || at + step + sizeof(HsdNativeDrawPobjPkt) > HSDN_NATIVE_SEG_SIZE) return;
        at += step;
        const auto* n = reinterpret_cast<const HsdNativeDrawPobjPkt*>(base + at);
        if (n->hdr.tag != HSDN_DRAW_POBJ) { __builtin_prefetch(base + at + 64, 0, 3); continue; }
        ++g_fePfFound;
        const uint32_t mh = n->mobj_handle, ph = n->buf_handle;
        if (mh < g_mobjs.size() && mh < g_mobjCold.size()) {
            g_fePfMe = g_mobjs.data() + mh;
            g_fePfMc = g_mobjCold.data() + mh;
        }
        if (ph < g_pobjs.size()) g_fePfPe = g_pobjs.data() + ph;
        if (mode & 1) {
            if (g_fePfMe) {
                FePf(g_fePfMe, sizeof(MobjEntry));
                FePf(&g_fePfMc->texEntry, sizeof(g_fePfMc->texEntry));
            }
            if (g_fePfPe) FePf(g_fePfPe, sizeof(PobjEntry));
            // the packet after the next one: header and the first matrices
            const uint32_t nstep = (static_cast<uint32_t>(n->hdr.bytes) + 3u) & ~3u;
            if (nstep && at + nstep + 256u <= HSDN_NATIVE_SEG_SIZE) FePf(base + at + nstep, 256u);
        }
        return;
    }
}

// (after the draw was handled) stage 2
void FePfDeeper() {
    if (!(g_fePfMode & 2)) return;
    if (const MobjEntry* me = g_fePfMe) {
        const size_t i = me->lastVarIdx;
        if (i < me->variants.size()) {
            FePf(me->variants.data() + i, sizeof(MobjVariant));
            if (i < g_fePfMc->variantsCold.size()) FePf(&g_fePfMc->variantsCold[i].fsKey, 64u);
        }
        for (uint32_t bits = me->texMask; bits != 0; bits &= bits - 1u) FePf(g_fePfMc->texEntry[__builtin_ctz(bits)], 64u);
    }
    if (const PobjEntry* pe = g_fePfPe) {
        FePf(pe->chunks.data(), 64u);
        FePf(pe->rowBoxes.data(), 64u);
    }
}
