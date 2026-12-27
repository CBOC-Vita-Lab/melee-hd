// tevfold (Melee HD, GXV_FOGCUT=3): a flat menu layer's whole TEV program, its fog included, as one small sum of products.
//
// The menus' layers are chains of 1-5 TEV stages over one texture T and the lit vertex colours V0 (material) and V1 (specular): mixes of constants by the
// texture, products with constants and with V0, plus a constant times V1. Every such chain is, exactly,
//     rgb = (C0 + C1 T) V0 + C2 V1 + C3          a = (A0 + A1 T.a) V0.a          (without V0: C0 + C1 T, A0 + A1 T.a)
// with coefficients that are functions of the draw's TEV and konst registers alone. The CPU works them out once a draw; the fragment shader is left with one to
// three multiply-adds instead of the 13-24 instructions of the stages. The fog, rgb (1 - f) + F f, only changes the coefficients when f is one number for the
// draw (no instruction at all); with a factor that is linear over the draw it is one more mix.
// Exact: the stages are evaluated in the shader's own semantics (GenerateFragmentShaderAs: a stage's clamp, and no other rounding), and a program is taken only
// when every clamp on the way is proven idle for all T, V0, V1 in 0..1 with THIS draw's register values (the sums are linear in each of them, so the extremes are
// at the corners); the last clamp's upper side may act, it is then kept (kSat). Everything else keeps its normal shader.
// Pure functions, no state: vgx/tests/vgx_tevfold.cpp.
#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include "vgx_shadergen.h"

namespace vgx::tevfold {
// FsKey::fold bits (0: an ordinary key)
//   kFogLin: the fog factor is a line in clip w; kFogLo / kFogHi: the draw also reaches where it stays 0 / 1 (a max / a min); kVsLine: the vertex shader works the
//   line out (u_mv[3].xy: a shape without vertex colours needs no normal matrix) and v_tex7 is the factor, otherwise v_tex7 is clip w and the pixel does
enum : uint16_t { kV0 = 1, kV1 = 2, kSat = 4, kFogLin = 8, kNoTex = 0x20, kVsLine = 0x40, kOn = 0x80, kFogLo = 0x100, kFogHi = 0x200 };
// u_tev rows of a fold key: C0, C1 (with a texture), C2 (with V1), C3 (with V0), the ceiling (kSat), the fog colour and line (kFogLin)
struct Rows { int8_t c0 = 0, c1 = -1, c2 = -1, c3 = -1, sat = -1, fog = -1, line = -1; uint8_t n = 1; };
inline Rows RowsOf(uint16_t code) {
    Rows r;
    if (!(code & kNoTex)) r.c1 = static_cast<int8_t>(r.n++);
    if (code & kV1) r.c2 = static_cast<int8_t>(r.n++);
    if (code & kV0) r.c3 = static_cast<int8_t>(r.n++);
    if ((code & kSat) && !(code & kFogLin)) r.sat = static_cast<int8_t>(r.n++); // (with a linear fog the ceiling is 1, before the fog)
    if (code & kFogLin) { r.fog = static_cast<int8_t>(r.n++); if (!(code & kVsLine)) r.line = static_cast<int8_t>(r.n++); }
    return r;
}

// Monomials: 1, T, V0, T V0, V1.
enum : unsigned { M1 = 0, MT = 1, MV = 2, MTV = 3, MS = 4, kMono = 5 };
struct Plan {
    bool ok = false;
    const char* why = "";
    uint8_t shape = 0;              // kV0 | kV1 | kNoTex: what the program reads
    uint8_t texStage = 0;           // the stage whose texture read it is
    uint8_t n = 0;                  // stages
    struct St { uint32_t c, a; uint8_t kcsel, kasel, chan; bool tex; } st[16];
};
inline uint32_t B(uint32_t v, unsigned s, unsigned n) { return (v >> s) & ((1u << n) - 1u); }

namespace detail {
struct Mask { uint8_t m = 0; };
inline int MulMono(unsigned a, unsigned b) { // the product of two monomials, -1: not one of the five
    if (a == M1) return static_cast<int>(b);
    if (b == M1) return static_cast<int>(a);
    if ((a == MT && b == MV) || (a == MV && b == MT)) return MTV;
    return -1;
}
inline bool MulMask(uint8_t a, uint8_t b, uint8_t& out) {
    out = 0;
    for (unsigned i = 0; i < kMono; ++i)
        for (unsigned j = 0; j < kMono; ++j)
            if (((a >> i) & 1u) && ((b >> j) & 1u)) {
                const int p = MulMono(i, j);
                if (p < 0) return false;
                out |= static_cast<uint8_t>(1u << p);
            }
    return true;
}
} // namespace detail

// Which program a key is (from the key alone: the structure of its stages, no register values). The key's fog is not looked at.
inline void Analyse(const FsKey& k, Plan& p) {
    p = Plan{};
    auto No = [&](const char* w) { p.why = w; };
    if (k.fold()) return No("fold key");
    if (k.alphaTestOn) return No("alpha test");
    if (k.numIndStages || k.ztex || k.dstAlpha || k.logicSrc || k.regFromVtx || k.inWrap) return No("indirect / z texture / dst alpha / logic op / register range");
    if (k.rejectZero() || k.alphaDead() || k.colorDead() || k.silhFuse() || k.preAlpha() || k.atoc() || k.atPass()) return No("draw variant");
    if (k.numStages < 1 || k.numStages > 16) return No("stages");
    using detail::MulMask;
    uint8_t rgb[4], a[4];             // the monomials of each register part (a register's initial value is a constant)
    std::fill(rgb, rgb + 4, uint8_t{1u << M1});
    std::fill(a, a + 4, uint8_t{1u << M1});
    int texStage = -1;
    bool texLive = false;             // `tex` holds the texture (before the first read it is the constant 1)
    const uint8_t one = 1u << M1;
    for (int s = 0; s < k.numStages; ++s) {
        const FsKey::Stage& st = k.stage[s];
        if (st.ind || st.lodBias || st.texOff) return No("stage: indirect / lod bias / texture off");
        if (st.texEnable) {
            if (st.texSwap != 0xE4) return No("texture swap table");
            if ((k.texProjMask >> (st.texCoord & 7)) & 1u) return No("projective texture");
            if (st.texCoord >= k.numTexGens) return No("no texture coordinate");
            if (texStage >= 0 && (k.stage[texStage].texMap != st.texMap || k.stage[texStage].texCoord != st.texCoord)) return No("two textures");
            if (texStage < 0) texStage = s;
            texLive = true;
        }
        if (st.rasChan < 2 && st.rasSwap != 0xE4) return No("colour swap table");
        const uint32_t cc = st.color, ca = st.alpha;
        if (B(cc, 16, 2) == 3 || B(ca, 16, 2) == 3) return No("compare mode");
        bool bad = false;
        const uint8_t texM = texLive ? (1u << MT) : one;
        const uint8_t rasM = st.rasChan == 0 ? (1u << MV) : st.rasChan == 1 ? (1u << MS) : one;
        auto colArg = [&](uint32_t x) -> uint8_t {
            x &= 15;
            if (x < 8) {
                if (!(x & 1)) return rgb[x / 2];
                if (a[x / 2] & ~one) bad = true;   // (an alpha that is not a constant, read as a colour: T.a is not T.rgb)
                return one;
            }
            if (x == 8) return texM;
            if (x == 9) { if (texLive) bad = true; return one; }
            if (x == 10) return rasM;
            if (x == 11) { if (st.rasChan < 2) bad = true; return one; }
            return one;
        };
        auto alpArg = [&](uint32_t x) -> uint8_t {
            x &= 7;
            if (x < 4) return a[x];
            return x == 4 ? texM : x == 5 ? rasM : one;
        };
        auto combine = [&](uint8_t A, uint8_t Bv, uint8_t C, uint8_t D, uint8_t& out) {
            uint8_t ab = 0;
            if (!MulMask(static_cast<uint8_t>(A | Bv), C, ab)) return false;
            out = static_cast<uint8_t>(D | A | ab);
            return true;
        };
        // (an input that is the literal zero contributes no monomial: 15 for a colour, 7 for an alpha)
        auto zc = [&](uint32_t x) -> uint8_t { return (x & 15) == 15 ? 0 : colArg(x); };
        auto za = [&](uint32_t x) -> uint8_t { return (x & 7) == 7 ? 0 : alpArg(x); };
        uint8_t nc = 0, na = 0;
        const uint8_t cA = zc(B(cc, 12, 4)), cB = zc(B(cc, 8, 4)), cC = zc(B(cc, 4, 4)), cD = zc(B(cc, 0, 4));
        if (bad) return No("alpha read as a colour");
        if (!combine(cA, cB, cC, cD, nc)) return No("colour product");
        const uint8_t aA = za(B(ca, 13, 3)), aB = za(B(ca, 10, 3)), aC = za(B(ca, 7, 3)), aD = za(B(ca, 4, 3));
        if (!combine(aA, aB, aC, aD, na)) return No("alpha product");
        if (B(cc, 16, 2)) nc |= one; // (the bias)
        if (B(ca, 16, 2)) na |= one;
        rgb[B(cc, 22, 2)] = nc;
        a[B(ca, 22, 2)] = na;
        Plan::St& o = p.st[s];
        o.c = cc; o.a = ca; o.kcsel = st.kcsel; o.kasel = st.kasel; o.chan = st.rasChan; o.tex = texLive;
    }
    p.n = k.numStages;
    const FsKey::Stage& last = k.stage[k.numStages - 1];
    const uint8_t fc = rgb[B(last.color, 22, 2)], fa = a[B(last.alpha, 22, 2)];
    const uint8_t t = 1u << MT, v = 1u << MV, tv = 1u << MTV, sp = 1u << MS;
    if (fa & sp) return No("specular alpha");
    const bool v0 = ((fc | fa) & (v | tv)) != 0;
    if (v0) {
        if ((fc | fa) & t) return No("texture both with and without the vertex colour");
        if (fa & one) return No("alpha partly without the vertex colour"); // (the shader's one product covers rgb and alpha)
        if (!(fa & (v | tv)) && fa) return No("alpha without the vertex colour");
    } else if (fc & sp) return No("specular without the vertex colour");
    p.shape = static_cast<uint8_t>((v0 ? kV0 : 0) | ((fc & sp) ? kV1 : 0) | (((fc | fa) & (t | tv)) ? 0 : kNoTex));
    p.texStage = static_cast<uint8_t>(texStage < 0 ? 0 : texStage);
    p.ok = true;
}

// The coefficients of a draw. rgb in [0..2], alpha in [3].
struct Coef { float c[kMono][4]; bool sat = false; bool ok = false; };
// reg / konst: the draw's TEV and konst registers as the shader's u_tev holds them (value / 255).
inline void Evaluate(const Plan& p, const float reg[4][4], const float konst[4][4], Coef& out) {
    struct P { float v[kMono]; };
    P r[4][4];
    for (int i = 0; i < 4; ++i) for (int c = 0; c < 4; ++c) { r[i][c] = P{}; r[i][c].v[M1] = reg[i][c]; }
    out.ok = false; out.sat = false;
    auto cst = [](float x) { P q{}; q.v[M1] = x; return q; };
    auto mono = [](unsigned m) { P q{}; q.v[m] = 1.0f; return q; };
    // the smallest and largest value for T, V0, V1 in 0..1 (linear in each: at the corners)
    auto range = [](const P& q, float& lo, float& hi) {
        lo = 1e30f; hi = -1e30f;
        const float s0 = std::min(q.v[MS], 0.0f), s1 = std::max(q.v[MS], 0.0f);
        for (int i = 0; i < 4; ++i) {
            const float t = static_cast<float>(i & 1), v = static_cast<float>(i >> 1);
            const float x = q.v[M1] + q.v[MT] * t + q.v[MV] * v + q.v[MTV] * t * v;
            lo = std::min(lo, x + s0); hi = std::max(hi, x + s1);
        }
    };
    constexpr float kEps = 2e-6f; // (a mix of values in 0..1 leaves the range by a rounding at most)
    P fin[4];
    for (int s = 0; s < p.n; ++s) {
        const Plan::St& st = p.st[s];
        P res[4];
        for (int ch = 0; ch < 4; ++ch) {
            const bool al = ch == 3;
            const uint32_t w = al ? st.a : st.c;
            auto arg = [&](uint32_t x) -> P {
                if (!al) {
                    x &= 15;
                    if (x < 8) return (x & 1) ? r[x / 2][3] : r[x / 2][ch];
                    switch (x) {
                    case 8: case 9: return st.tex ? mono(MT) : cst(1.0f);
                    case 10: case 11: return st.chan == 0 ? mono(MV) : st.chan == 1 ? mono(MS) : P{};
                    case 12: return cst(1.0f);
                    case 13: return cst(0.5f);
                    case 14: {
                        const uint8_t k = st.kcsel;
                        if (k < 8) return cst(static_cast<float>(8 - k) / 8.0f);
                        if (k < 12) return P{};
                        const int comp = (k - 12) >> 2;
                        return cst(konst[k & 3][comp == 0 ? ch : comp - 1]);
                    }
                    default: return P{};
                    }
                }
                x &= 7;
                if (x < 4) return r[x][3];
                switch (x) {
                case 4: return st.tex ? mono(MT) : cst(1.0f);
                case 5: return st.chan == 0 ? mono(MV) : st.chan == 1 ? mono(MS) : P{};
                case 6: {
                    const uint8_t k = st.kasel;
                    if (k < 8) return cst(static_cast<float>(8 - k) / 8.0f);
                    return k < 16 ? P{} : cst(konst[k & 3][(k - 16) >> 2]);
                }
                default: return P{};
                }
            };
            const P A = al ? arg(B(w, 13, 3)) : arg(B(w, 12, 4)), Bv = al ? arg(B(w, 10, 3)) : arg(B(w, 8, 4)),
                    C = al ? arg(B(w, 7, 3)) : arg(B(w, 4, 4)), D = al ? arg(B(w, 4, 3)) : arg(B(w, 0, 4));
            // d +/- (a + (b - a) c)
            P m = A;
            for (unsigned i = 0; i < kMono; ++i) {
                const float d = Bv.v[i] - A.v[i];
                if (d == 0.0f) continue;
                for (unsigned j = 0; j < kMono; ++j) {
                    if (C.v[j] == 0.0f) continue;
                    const int q = detail::MulMono(i, j);
                    if (q < 0) return; // (Analyse refuses these programs)
                    m.v[q] += d * C.v[j];
                }
            }
            const uint32_t bias = B(w, 16, 2), op = B(w, 18, 1), clampOn = B(w, 19, 1), scale = B(w, 20, 2);
            static const float kScale[4] = {1.0f, 2.0f, 4.0f, 0.5f};
            P x;
            for (unsigned i = 0; i < kMono; ++i) x.v[i] = D.v[i] + (op ? -m.v[i] : m.v[i]);
            if (bias == 1) x.v[M1] += 0.5f; else if (bias == 2) x.v[M1] -= 0.5f;
            for (unsigned i = 0; i < kMono; ++i) x.v[i] *= kScale[scale];
            float lo, hi;
            range(x, lo, hi);
            const bool lastSt = s == p.n - 1;
            const float cl = clampOn ? 0.0f : -4.0f, chh = clampOn ? 1.0f : 4.0f;
            if (!(lo >= cl - kEps)) return;
            if (!(hi <= chh + kEps)) {
                // (the last stage's upper clamp, for the colour: kept as a min; the alpha has no such term)
                if (!lastSt || !clampOn || al) return;
                out.sat = true;
            }
            if (lastSt && !(lo >= -kEps)) return;                         // (the final 0..1)
            if (lastSt && !clampOn && !(hi <= 1.0f + kEps)) return;       // (the final wrap of an unclamped last stage)
            res[ch] = x;
        }
        const uint32_t dc = B(st.c, 22, 2), da = B(st.a, 22, 2);
        for (int ch = 0; ch < 3; ++ch) r[dc][ch] = res[ch];
        r[da][3] = res[3];
        if (s == p.n - 1) for (int ch = 0; ch < 4; ++ch) fin[ch] = res[ch];
    }
    for (unsigned i = 0; i < kMono; ++i) for (int ch = 0; ch < 4; ++ch) out.c[i][ch] = fin[ch].v[i];
    out.ok = true;
}

// The fold key of a base key (the varyings and the texture are read through ordinary stage fields, so FsTexCoordReadMask, VsOutPrune, FsTexChannels ... see what
// the text reads): stage 0 the texture and V0, stage 1 V1.
inline void MakeKey(const FsKey& base, const Plan& p, uint16_t code, FsKey& out) {
    std::memset(&out, 0, sizeof out);
    out.numTexGens = base.numTexGens;
    out.texProjMask = base.texProjMask;
    out.setTexVec2(base.texVec2());
    out.numStages = (code & kV1) ? 2 : 1;
    for (int s = 0; s < out.numStages; ++s) {
        FsKey::Stage& st = out.stage[s];
        st.rasChan = 7;
        st.rasSwap = st.texSwap = 0xE4;
        st.color = 0xFFFF | (1u << 19); // (all four inputs zero, clamp)
        st.alpha = 0xFFF0 | (1u << 19);
    }
    FsKey::Stage& s0 = out.stage[0];
    if (!(code & kNoTex)) {
        const FsKey::Stage& bt = base.stage[p.texStage];
        s0.texEnable = 1;
        s0.texMap = bt.texMap;
        s0.texCoord = bt.texCoord;
        s0.color = (s0.color & ~0xF000u) | (8u << 12);   // reads TEXC
        s0.alpha = (s0.alpha & ~0xE000u) | (4u << 13);   // and TEXA
    }
    if (code & kV0) {
        s0.rasChan = 0;
        s0.color = (s0.color & ~0x0F00u) | (10u << 8);   // RASC
        s0.alpha = (s0.alpha & ~0x1C00u) | (5u << 10);   // RASA
    }
    if (code & kV1) {
        FsKey::Stage& s1 = out.stage[1];
        s1.rasChan = 1;
        s1.color = (s1.color & ~0x0F00u) | (10u << 8);   // (rgb only)
    }
    out.setFold(static_cast<uint16_t>(kOn | code));
}

// The draw's u_tev block (RowsOf(code).n rows). f: the draw's one fog factor (0 without fog; ignored with kFogLin), F: the fog colour, line: the factor as
// line[0] * w + line[1] (kFogLin).
inline void Block(uint16_t code, const Coef& k, float f, const float F[3], const float line[2], float* tb) {
    const Rows r = RowsOf(code);
    std::memset(tb, 0, static_cast<size_t>(r.n) * 16u);
    const bool lin = (code & kFogLin) != 0, v0 = (code & kV0) != 0;
    const float g = lin ? 1.0f : 1.0f - f;
    const unsigned mc = v0 ? MV : M1, mt = v0 ? MTV : MT;
    for (int c = 0; c < 3; ++c) {
        const float add = lin ? 0.0f : F[c] * f;
        tb[r.c0 * 4 + c] = k.c[mc][c] * g + (v0 ? 0.0f : add);
        if (r.c1 >= 0) tb[r.c1 * 4 + c] = k.c[mt][c] * g;
        if (r.c2 >= 0) tb[r.c2 * 4 + c] = k.c[MS][c] * g;
        if (r.c3 >= 0) tb[r.c3 * 4 + c] = k.c[M1][c] * g + add;
        if (r.sat >= 0) tb[r.sat * 4 + c] = g + add; // (min(x, 1) g + F f = min(x g + F f, g + F f))
        if (r.fog >= 0) tb[r.fog * 4 + c] = F[c];
    }
    tb[r.c0 * 4 + 3] = k.c[mc][3];
    if (r.c1 >= 0) tb[r.c1 * 4 + 3] = k.c[mt][3];
    if (r.sat >= 0) tb[r.sat * 4 + 3] = 1.0f;
    if (r.line >= 0) { tb[r.line * 4 + 0] = line[0]; tb[r.line * 4 + 1] = line[1]; }
}

// Whether the draw's alpha is exactly 0 for every texel and vertex colour.
inline bool AlphaZero(const Coef& k) {
    for (unsigned i = 0; i < kMono; ++i) if (k.c[i][3] != 0.0f) return false;
    return true;
}
} // namespace vgx::tevfold
