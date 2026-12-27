// vgx_tevfold.h and vgx_menu60.h's fog plan against the per-pixel arithmetic they replace (GXV_FOGCUT=3).
//   g++ -O2 -std=gnu++20 -Ivgx/vgx/src -Ivgx/vgx/third_party -Ivgx/include vgx/tests/vgx_tevfold.cpp vgx/vgx/src/vgx_shadergen.cpp -o /tmp/vgx_tevfold && /tmp/vgx_tevfold
#include "vgx_tevfold.h"
#include "vgx_menu60.h"
#include <cstdio>
#include <random>
#include <cctype>
#include <cstdarg>
#include <set>
#include <string>
extern "C" void port_log_summary(const char*, ...) {}
using namespace vgx;
namespace {
std::mt19937 rng(20261221);
unsigned R(unsigned n) { return static_cast<unsigned>(rng() % n); }
double U() { return (rng() >> 5) / 134217728.0; }
struct V4 { double c[4]; };
uint32_t bits(uint32_t v, unsigned s, unsigned n) { return (v >> s) & ((1u << n) - 1u); }

// GenerateFragmentShaderAs, untrimmed, in double.
V4 Tev(const FsKey& k, const float reg[4][4], const float konst[4][4], const V4& T, const V4& V0, const V4& V1) {
    double r[4][4];
    for (int i = 0; i < 4; ++i) for (int c = 0; c < 4; ++c) r[i][c] = reg[i][c];
    V4 tex{{1, 1, 1, 1}};
    double out[4] = {};
    for (int s = 0; s < k.numStages; ++s) {
        const FsKey::Stage& st = k.stage[s];
        if (st.texEnable) tex = T;
        V4 ras{{0, 0, 0, 0}};
        if (st.rasChan == 0) ras = V0; else if (st.rasChan == 1) ras = V1;
        double kc[3], ka;
        for (int c = 0; c < 3; ++c) kc[c] = st.kcsel < 8 ? (8 - st.kcsel) / 8.0 : st.kcsel < 12 ? 0.0 : konst[st.kcsel & 3][((st.kcsel - 12) >> 2) == 0 ? c : ((st.kcsel - 12) >> 2) - 1];
        ka = st.kasel < 8 ? (8 - st.kasel) / 8.0 : st.kasel < 16 ? 0.0 : konst[st.kasel & 3][(st.kasel - 16) >> 2];
        auto ca = [&](uint32_t a, int c) -> double {
            if (a < 8) return (a & 1) ? r[a / 2][3] : r[a / 2][c];
            switch (a) { case 8: return tex.c[c]; case 9: return tex.c[3]; case 10: return ras.c[c]; case 11: return ras.c[3]; case 12: return 1; case 13: return 0.5; case 14: return kc[c]; default: return 0; }
        };
        auto aa = [&](uint32_t a) -> double { return a < 4 ? r[a][3] : a == 4 ? tex.c[3] : a == 5 ? ras.c[3] : a == 6 ? ka : 0.0; };
        auto comb = [](uint32_t w, double a, double b, double c, double d) {
            static const double sc[4] = {1, 2, 4, 0.5};
            double m = a + (b - a) * c;
            double x = bits(w, 18, 1) ? d - m : d + m;
            if (bits(w, 16, 2) == 1) x += 0.5; else if (bits(w, 16, 2) == 2) x -= 0.5;
            x *= sc[bits(w, 20, 2)];
            return bits(w, 19, 1) ? std::clamp(x, 0.0, 1.0) : std::clamp(x, -4.0157, 4.0118);
        };
        double nc[4];
        for (int c = 0; c < 3; ++c) nc[c] = comb(st.color, ca(bits(st.color, 12, 4), c), ca(bits(st.color, 8, 4), c), ca(bits(st.color, 4, 4), c), ca(bits(st.color, 0, 4), c));
        nc[3] = comb(st.alpha, aa(bits(st.alpha, 13, 3)), aa(bits(st.alpha, 10, 3)), aa(bits(st.alpha, 7, 3)), aa(bits(st.alpha, 4, 3)));
        for (int c = 0; c < 3; ++c) r[bits(st.color, 22, 2)][c] = nc[c];
        r[bits(st.alpha, 22, 2)][3] = nc[3];
        for (int c = 0; c < 4; ++c) out[c] = nc[c];
    }
    V4 o;
    for (int c = 0; c < 4; ++c) o.c[c] = std::clamp(out[c], 0.0, 1.0);
    return o;
}
// GenerateFoldShader's text.
V4 Fold(uint16_t code, const float* tb, const V4& T, const V4& V0, const V4& V1, double w, const float vsLine[2]) {
    const tevfold::Rows r = tevfold::RowsOf(code);
    auto row = [&](int i, int c) { return static_cast<double>(tb[i * 4 + c]); };
    V4 o;
    for (int c = 0; c < 4; ++c) {
        double x = row(r.c0, c);
        if (r.c1 >= 0) x += T.c[c] * row(r.c1, c);
        if (code & tevfold::kV0) x = x * V0.c[c] + ((code & tevfold::kV1) ? (c < 3 ? V1.c[c] * row(r.c2, c) + row(r.c3, c) : 0.0) : row(r.c3, c));
        if ((code & tevfold::kFogLin) && c < 3) {
            if (code & tevfold::kSat) x = std::min(x, 1.0);
            double fg = r.line >= 0 ? w * row(r.line, 0) + row(r.line, 1) : w * vsLine[0] + vsLine[1];
            if (code & tevfold::kFogLo) fg = std::max(fg, 0.0);
            if (code & tevfold::kFogHi) fg = std::min(fg, 1.0);
            x = x + (row(r.fog, c) - x) * fg;
        }
        if (r.sat >= 0) x = std::min(x, row(r.sat, c));
        o.c[c] = std::clamp(x, 0.0, 1.0);
    }
    return o;
}
uint32_t Col(unsigned a, unsigned b, unsigned c, unsigned d, unsigned dest = 0, unsigned clampOn = 1, unsigned bias = 0, unsigned op = 0, unsigned scale = 0) {
    return d | (c << 4) | (b << 8) | (a << 12) | (bias << 16) | (op << 18) | (clampOn << 19) | (scale << 20) | (dest << 22);
}
uint32_t Alp(unsigned a, unsigned b, unsigned c, unsigned d, unsigned dest = 0, unsigned clampOn = 1, unsigned bias = 0, unsigned op = 0, unsigned scale = 0) {
    return (d << 4) | (c << 7) | (b << 10) | (a << 13) | (bias << 16) | (op << 18) | (clampOn << 19) | (scale << 20) | (dest << 22);
}
void Stage(FsKey& k, uint32_t c, uint32_t a, unsigned kc, unsigned ka, int tex, unsigned chan) {
    FsKey::Stage& s = k.stage[k.numStages++];
    s.color = c; s.alpha = a; s.kcsel = static_cast<uint8_t>(kc); s.kasel = static_cast<uint8_t>(ka); s.rasChan = static_cast<uint8_t>(chan);
    if (tex >= 0) { s.texEnable = 1; s.texMap = static_cast<uint8_t>(tex); }
}
// HSD's menu materials (stage shapes as the harness dumps them) and random programs
FsKey MakeProgram(int kind) {
    FsKey k; std::memset(&k, 0, sizeof k); k.numTexGens = 1;
    for (FsKey::Stage& s : k.stage) { s.rasChan = 7; s.rasSwap = s.texSwap = 0xE4; }
    const unsigned kk = 12 + R(4), ka = 28 + R(4);
    switch (kind) {
    case 0: // konst; mix(prev, konst, tex); konst * prev, alpha reg * tex
        Stage(k, Col(15, 15, 15, 14), Alp(7, 7, 7, 7), 12, 28, -1, 7);
        Stage(k, Col(0, 14, 8, 15), Alp(7, 7, 7, 0), 13, 28, 0, 7);
        Stage(k, Col(15, 14, 0, 15), Alp(7, R(2) ? 0 : 1, 4, 7), 14, 28, -1, 7);
        break;
    case 1: // konst * tex; * ras; + konst * specular
        Stage(k, Col(15, 14, 8, 15), Alp(7, 1, 4, 7), 12, 28, 0, 7);
        Stage(k, Col(15, 0, 10, 15), Alp(7, 0, 5, 7), 12, 28, -1, 0);
        Stage(k, Col(15, 14, 10, 0), Alp(7, 7, 7, 0), kk, 28, -1, 1);
        break;
    case 2: // konst; mix(prev, tex, konst alpha); * ras; + specular
        Stage(k, Col(15, 15, 15, 14), Alp(7, 7, 7, 7), 13, 28, -1, 7);
        Stage(k, Col(0, 8, 14, 15), Alp(1, 4, 6, 7), 29, 29, 0, 7);
        Stage(k, Col(15, 0, 10, 15), Alp(7, 0, 5, 7), 12, 28, -1, 0);
        if (R(2)) Stage(k, Col(15, 14, 10, 0), Alp(7, 7, 7, 0), kk, 28, -1, 1);
        break;
    case 3: // constant colour, no texture
        Stage(k, Col(15, 15, 15, 14), Alp(7, 7, 7, R(2) ? 6u : 1u), kk, ka, -1, 7);
        break;
    default: { // random
        const int n = 1 + static_cast<int>(R(4));
        for (int i = 0; i < n; ++i)
            Stage(k, Col(R(16), R(16), R(16), R(16), R(3) ? 0 : R(4), R(4) != 0, R(6) ? 0 : R(3), R(6) == 0, R(6) ? 0 : R(4)),
                  Alp(R(8), R(8), R(8), R(8), R(3) ? 0 : R(4), R(4) != 0, R(6) ? 0 : R(3), R(6) == 0, R(6) ? 0 : R(4)), R(32), R(32), R(2) ? 0 : -1, R(3) == 2 ? 7 : R(2));
    }
    }
    return k;
}
} // namespace
int main() {
    long bad = 0, folded = 0, kept = 0, sat = 0, zeros = 0, shapes[64] = {};
    double worst = 0;
    for (long it = 0; it < 400000; ++it) {
        const FsKey k = MakeProgram(it % 8 < 4 ? static_cast<int>(it % 8) : 4);
        tevfold::Plan p;
        tevfold::Analyse(k, p);
        if (!p.ok) { ++kept; continue; }
        float reg[4][4], kon[4][4];
        const bool ext = R(4) == 0;
        for (auto& r : reg) for (float& c : r) c = (ext && R(2) ? (R(2) ? 255 : 0) : static_cast<int>(R(256))) / 255.0f;
        for (auto& r : kon) for (float& c : r) c = (ext && R(2) ? (R(2) ? 255 : 0) : static_cast<int>(R(256))) / 255.0f;
        tevfold::Coef co;
        tevfold::Evaluate(p, reg, kon, co);
        if (!co.ok) { ++kept; continue; }
        const float F[3] = {static_cast<float>(U()), static_cast<float>(U()), static_cast<float>(U())};
        const bool lin = R(3) == 0;
        const float f = R(3) ? static_cast<float>(U()) : 0.0f, line[2] = {static_cast<float>(U() * 0.02 - 0.005), static_cast<float>(U() * 1.5 - 0.5)};
        const uint16_t code = static_cast<uint16_t>(p.shape | (co.sat ? tevfold::kSat : 0) | (lin ? tevfold::kFogLin | tevfold::kFogLo | tevfold::kFogHi | (!(p.shape & tevfold::kV0) && R(2) ? tevfold::kVsLine : 0) : 0));
        FsKey fk;
        tevfold::MakeKey(k, p, code, fk);
        float tb[32];
        tevfold::Block(code, co, f, F, line, tb);
        ++folded; sat += co.sat; ++shapes[p.shape & 63];
        const bool az = tevfold::AlphaZero(co);
        zeros += az;
        for (int q = 0; q < 12; ++q) {
            V4 T, V0, V1;
            for (int c = 0; c < 4; ++c) { T.c[c] = q < 4 ? (R(2) ? 1.0 : 0.0) : U(); V0.c[c] = q < 4 ? (R(2) ? 1.0 : 0.0) : U(); V1.c[c] = q < 4 ? (R(2) ? 1.0 : 0.0) : U(); }
            const double w = 100 * U();
            V4 a = Tev(k, reg, kon, T, V0, V1);
            const double fg = lin ? std::clamp(line[0] * w + line[1], 0.0, 1.0) : f;
            for (int c = 0; c < 3; ++c) a.c[c] += (F[c] - a.c[c]) * fg;
            const V4 b = Fold(fk.fold(), tb, T, V0, V1, w, line);
            for (int c = 0; c < 4; ++c) { const double e = std::fabs(a.c[c] - b.c[c]); worst = std::max(worst, e); if (e > 1e-5) { if (bad++ < 5) std::printf("differs: %g (shape %x code %x comp %d)\n", e, p.shape, code, c); } }
            if (az && a.c[3] != 0) { if (bad++ < 5) std::printf("alpha is not 0: %g\n", a.c[3]); }
        }
    }
    std::printf("vgx_tevfold: %ld programs folded (%ld with the last clamp kept, %ld with alpha 0), %ld left alone, largest difference %.2g, %ld wrong; shapes", folded, sat, zeros, kept, worst, bad);
    for (int i = 0; i < 64; ++i) if (shapes[i]) std::printf(" %x:%ld", i, shapes[i]);
    std::printf("\n");
    if (!folded || !sat || !zeros || !shapes[0] || !shapes[tevfold::kV0] || !shapes[tevfold::kV0 | tevfold::kV1] || !shapes[tevfold::kNoTex]) ++bad;

    // the fog plan: GXSetFog's registers for a perspective camera, any depth range
    long kinds[3] = {}, fbad = 0, ramps = 0;
    double fw = 0;
    for (int it = 0; it < 200000; ++it) {
        const double n = 0.1 + U() * 20, fa = n + 50 + U() * 4000, st = n + (fa - n) * U() * 0.8, en = st + (fa - st) * (0.05 + U());
        menu60::FogIn f;
        std::memset(&f, 0, sizeof f);
        f.fogOrtho = false; f.projOrtho = false;
        f.p4 = static_cast<float>(-n / (fa - n)); f.p5 = static_cast<float>(-fa * n / (fa - n));
        const double A = fa * n / ((fa - n) * (en - st)), Bv = fa / (fa - n), C = st / (en - st);
        f.a = static_cast<float>(A); f.b = static_cast<float>(Bv * (R(2) ? 8388638.0 / 8388608.0 : 1.0)); f.c = static_cast<float>(C);
        f.zn = 0.0f; f.zf = 1.0f;
        const unsigned type = R(4) ? 2 : 4 + R(4);
        const double w0 = n + (fa - n) * U() * (R(4) ? 1.0 : 1.2) - (R(8) ? 0 : n), dw = R(3) ? U() * 3 : U() * (fa - n) * 0.5;
        menu60::FogRamp ramp;
        const bool shared = R(2); // (as the front end calls it, or a line for this draw alone)
        const menu60::FogPlan p = menu60::PlanFog(f, type, static_cast<float>(-(w0 + dw)), static_cast<float>(-w0), shared ? &ramp : nullptr);
        ramps += ramp.ok;
        ++kinds[p.kind];
        if (p.kind == menu60::FogPlan::kPixel) continue;
        for (int q = 0; q <= 20; ++q) {
            const double w = w0 + dw * q / 20;
            if (w < n * 1.0001 || w > fa * 0.9999) continue; // (clipped)
            const double truth = menu60::FactorAt(f, type, menu60::WinZofW(f, w));
            double g = p.f;
            if (p.kind == menu60::FogPlan::kLinear) { g = p.line[0] * w + p.line[1]; if (p.lo) g = std::max(g, 0.0); if (p.hi) g = std::min(g, 1.0); }
            const double e = std::fabs(g - truth);
            fw = std::max(fw, e);
            if (e > 0.55 / 255.0) { if (fbad++ < 5) std::printf("fog differs: %.5f vs %.5f, kind %d type %u w %.2f [%.2f %.2f]\n", g, truth, p.kind, type, w, w0, w0 + dw); }
        }
    }
    std::printf("fog plan: per pixel %ld, one number %ld, a line %ld (%ld from one line for the whole view); largest error %.3f of an 8-bit level, %ld wrong\n", kinds[0], kinds[1], kinds[2], ramps, fw * 255.0, fbad);
    if (!kinds[1] || !kinds[2]) ++fbad;

    // every text of the family: no identifier vitaGL's translator defines away (s, t, st, ...: swizzles), as many u_tev rows as the block has, and the key's helpers
    // see what the text reads
    long texts = 0, tbad = 0;
    std::set<std::string> uniq;
    for (int shape : {0, 1, 3, 0x20, 0x21, 0x23})
        for (int opt = 0; opt < 32; ++opt) {
            const bool lin = opt & 1, vs = opt & 8;
            if (!lin && (opt & (2 | 4 | 8))) continue;
            if (vs && (shape & 1)) continue;
            const uint16_t code = static_cast<uint16_t>(tevfold::kOn | shape | (lin ? tevfold::kFogLin : 0) | ((opt & 2) ? tevfold::kFogLo : 0) | ((opt & 4) ? tevfold::kFogHi : 0) |
                                                        (vs ? tevfold::kVsLine : 0) | ((opt & 16) ? tevfold::kSat : 0));
            FsKey base = MakeProgram((shape & 0x20) ? 3 : 0), fk;
            tevfold::Plan p;
            tevfold::Analyse(base, p);
            tevfold::MakeKey(base, p, code, fk);
            ShaderSource src;
            GenerateFragmentShader(fk, src);
            ++texts;
            uniq.insert(src.text);
            if (src.nTev != tevfold::RowsOf(code).n || FsTevCount(fk) != src.nTev || src.tevGather || (src.texMask != 0) != !(shape & 0x20) ||
                (FsTexChannels(fk) != 0) != !(shape & 0x20)) { ++tbad; std::printf("key %x: rows or reads differ\n", code); }
            const std::string& t = src.text;
            for (size_t i = 0; i < t.size();) {
                if (!std::isalpha(static_cast<unsigned char>(t[i])) && t[i] != '_') { ++i; continue; }
                size_t e = i;
                while (e < t.size() && (std::isalnum(static_cast<unsigned char>(t[e])) || t[e] == '_')) ++e;
                const std::string id = t.substr(i, e - i);
                if (id == "s" || id == "t" || id == "st" || id == "ts" || id == "ss" || id == "tt" || id == "mod") { ++tbad; std::printf("key %x: identifier %s\n", code, id.c_str()); }
                i = e;
            }
        }
    std::printf("fold texts: %ld keys, %zu texts, %ld wrong\n", texts, uniq.size(), tbad);
    return bad || fbad || tbad ? 1 : 0;
}
