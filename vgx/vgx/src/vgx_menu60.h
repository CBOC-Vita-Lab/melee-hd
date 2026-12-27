// menu60 (Melee HD, Dec 2026): a cheaper but visually equivalent path for flat (all-2D, all-blended) screens.
//
// Why: the main menu is GPU-bound at ~40 fps (round36/round-menu, console): its one EFB scene is ~166 blended, textured quads (~5.7 screens of
// blended pixels) and the GPU's 3D time grows with pixels x fragment instructions (~0.2 ms per instruction per 960x544 screen), 21.7 ms in all,
// plus 3.5 ms for the present's edge smoothing pass (2.7 ms of it the edge filter). On such a screen every visible edge is a texture's alpha
// edge, which neither multisampling nor the polygon-edge filter changes much; matches, the results screen (fighters) and every 3D scene are
// left exactly as they are.
//
// Classification: a picture is "flat" when its draw list holds at most kMaxOpaque opaque colour draws (full-target cover / clear quads not
// counted) and at least kMinBlended blended draws. The path turns on after kEnterRun flat pictures in a row and off at the first picture that
// is not flat (that picture already draws the normal way). Nothing is allocated or resized here: the size never changes.
//
// GXV_MENU60=<mask> (default 0 in vgx; Melee's options.c sets its own default): bit 0 the present's edge smoothing is left out on flat screens,
// bit 1 the EFB renders with one sample a pixel on flat screens (vitaGL keeps its render target pool; the first switch makes the 1x target),
// bit 2 classify only (arms GXV_FOGCUT=1 / 3 without changing anything else). GXV_MENU60_LOG=1 (default): a line at every change.
#pragma once
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstring>
#include "vgx_cmd.h"

namespace vgx::menu60 {
// (fogcut) the flat-screen state as the front end sees it (set by the back end's Step; cleared immediately on scene exit via g_resetReq)
inline std::atomic<bool> g_flatNow{false};
inline std::atomic<bool> g_resetReq{false};
inline std::atomic<uint64_t> g_fogCutYes{0}, g_fogCutNo{0}; // (GXV_FOGCUT: draws resolved without fog / checked and kept; atomic counters, for the log)
// (GXV_FOGCUT=3) flat-screen object draws: folded with one fog factor (0 included) / with a linear one / left with their own shader; of the folded ones, with
// their colour masked (alpha exactly 0)
inline std::atomic<uint64_t> g_foldConst{0}, g_foldLinear{0}, g_foldKept{0}, g_foldUnseen{0};

// ---- GXV_FOGCUT (fogcut, exact): a draw whose fog factor is 0 at every depth it can have is drawn with a fragment shader without the fog.
// Measured on the console (round-menu rm2): the fog's per-pixel code is ~40 % of the main menu's GPU time (21.8 -> 13.2 ms with no fog at all);
// most of the menu's draws are in front of where its fog starts. The shader's factor is clamp(a / max(b - z, 1e-6) - c, 0, 1) (perspective
// fog) or clamp(a * z - c, 0, 1) (orthographic fog), z = gl_FragCoord.z; types 2 (linear), 4 (exp) and 5 (exp2) give a colour of exactly the
// unfogged one when that factor is 0 (types 6 / 7 do not: never cut). The draw's model-space boxes (vgx_rowbounds.h) through its position
// matrices give its eye-space depth range; the projection and the viewport's depth range give the window depths the GPU can produce.
struct FogIn {
    float a, b, c;        // the shader's u_tev fog row (BuildTevC: a * 2^shift, b * 2^shift / 2^24 for perspective fog; a, 0 for orthographic fog)
    bool fogOrtho;        // fog type bit 3
    float p4, p5;         // GX projection z parameters (xf 0x24, 0x25)
    bool projOrtho;       // xf 0x26 bit 0
    float zn, zf;         // glDepthRange (the viewport's)
};
// Window depth of an eye-space z (BuildProjC's z row, then the depth range); false behind the eye.
inline bool WinZ(const FogIn& f, float ze, float& zw) {
    float zndc;
    if (f.projOrtho) zndc = 2.0f * f.p4 * ze + 2.0f * f.p5 + 1.0f;
    else {
        if (!(ze < -1e-6f)) return false;
        zndc = ((2.0f * f.p4 - 1.0f) * ze + 2.0f * f.p5) / -ze;
    }
    zndc = std::clamp(zndc, -1.0f, 1.0f); // (clipped: the GPU produces nothing outside)
    zw = f.zn + (f.zf - f.zn) * 0.5f * (zndc + 1.0f);
    return std::isfinite(zw);
}
// Whether the fog factor is 0 (with a margin for the GPU's precision) at both ends of [zw0, zw1] and, being monotonic there, between.
inline bool FactorZero(const FogIn& f, float zw0, float zw1) {
    const float lo = std::min(zw0, zw1), hi = std::max(zw0, zw1);
    float g0, g1, mag;
    if (f.fogOrtho) {
        g0 = f.a * lo - f.c; g1 = f.a * hi - f.c;
        mag = std::fabs(f.a) + std::fabs(f.c);
    } else {
        if (!(f.b - hi > 1e-4f) || !(f.b - lo > 1e-4f)) return false; // (b inside the range: the curve is not monotonic there)
        const float t0 = f.a / (f.b - lo), t1 = f.a / (f.b - hi);
        g0 = t0 - f.c; g1 = t1 - f.c;
        mag = std::max(std::fabs(t0), std::fabs(t1)) + std::fabs(f.c);
    }
    const float margin = 0.004f + 0.002f * mag;
    return std::isfinite(g0) && std::isfinite(g1) && g0 <= -margin && g1 <= -margin;
}
// The eye-space depth range of a model-space box through a 3x4 position matrix (rows r0, r1, r2: only r2 matters).
inline void BoxEyeZ(const float* r2, const float mn[3], const float mx[3], float& zMin, float& zMax) {
    float lo = r2[3], hi = r2[3];
    for (int a = 0; a < 3; ++a) {
        const float u = r2[a] * mn[a], v = r2[a] * mx[a];
        lo += std::min(u, v);
        hi += std::max(u, v);
    }
    zMin = std::min(zMin, lo);
    zMax = std::max(zMax, hi);
}
// Over an eye-space depth range [zMin, zMax] (visible points have ze < 0 in a perspective view): whether the factor is 0 at every visible depth.
inline bool RangeZero(const FogIn& f, float zMin, float zMax) {
    if (!(zMin <= zMax) || !std::isfinite(zMin) || !std::isfinite(zMax)) return false;
    float w0, w1;
    if (f.projOrtho) {
        if (!WinZ(f, zMin, w0) || !WinZ(f, zMax, w1)) return false;
    } else {
        if (!(zMin < -1e-6f)) return true;               // (the whole box at or behind the eye: nothing drawn)
        if (!WinZ(f, zMin, w0)) return false;
        const float zNear = std::min(zMax, -1e-5f);      // (the nearest visible depth; the near plane clips what is closer)
        if (!WinZ(f, zNear, w1)) return false;
    }
    return FactorZero(f, w0, w1);
}
// ---- GXV_FOGCUT=3 (exact cheap fog): the fog factor of a whole draw as one number, or as a straight line in clip w (which the rasteriser interpolates exactly).
// The factor is monotonic in the depth, so its values at the two ends of the draw's depth range bound it everywhere between. kFogTol: the largest error allowed,
// in the factor (half of an 8-bit level of the largest possible colour difference).
constexpr double kFogTol = 0.5 / 255.0;
// The factor GenerateFragmentShaderAs computes at window depth zw (type: 2 linear, 4 exp, 5 exp2, 6 reverse exp, 7 reverse exp2).
inline double FactorAt(const FogIn& f, unsigned type, double zw) {
    double g = f.fogOrtho ? static_cast<double>(f.a) * zw : static_cast<double>(f.a) / std::max(static_cast<double>(f.b) - zw, 1e-6);
    g = std::clamp(g - static_cast<double>(f.c), 0.0, 1.0);
    switch (type & 7u) {
    case 4: return 1.0 - std::exp2(-8.0 * g);
    case 5: return 1.0 - std::exp2(-8.0 * g * g);
    case 6: return std::exp2(-8.0 * (1.0 - g));
    case 7: return std::exp2(-8.0 * (1.0 - g) * (1.0 - g));
    default: return g;
    }
}
// The window depth at clip w = w of a perspective view (visible: between its near and far plane).
inline double WinZofW(const FogIn& f, double w) {
    const double zndc = std::clamp((1.0 - 2.0 * static_cast<double>(f.p4)) + 2.0 * static_cast<double>(f.p5) / w, -1.0, 1.0);
    return f.zn + (static_cast<double>(f.zf) - f.zn) * 0.5 * (zndc + 1.0);
}
struct FogPlan {
    enum Kind : uint8_t { kPixel, kConst, kLinear } kind = kPixel; // kPixel: neither: the per-pixel code stays
    float f = 0.0f;                  // kConst
    float line[2] = {0.0f, 0.0f};    // kLinear: f = clamp(line[0] * w + line[1], 0, 1); both exact half precision values
    bool lo = false, hi = false;     // kLinear: the line goes below 0 / above 1 inside the draw
    float f0 = 0.0f, f1 = 0.0f;      // the factor at the two ends (log)
};
inline float ToHalf(double x) { // the nearest half precision value of a normal magnitude (0 below 2^-14)
    const double a = std::fabs(x);
    if (!(a >= 6.103515625e-05)) return 0.0f;
    if (a > 65504.0) return x < 0 ? -65504.0f : 65504.0f;
    int e = 0;
    std::frexp(a, &e);
    const double q = std::ldexp(1.0, e - 11), r = std::nearbyint(a / q) * q;
    return static_cast<float>(x < 0 ? -r : r);
}
// The straight line in clip w for a perspective view over [a, b] (visible depths): through the factor's values at the two ends of the part that is strictly between
// 0 and 1 (monotonic: two bisections, only for an end that is clamped), lowered by half of the largest gap. False: somewhere off by more than kFogTol.
inline bool FitFogLine(const FogIn& f, unsigned type, double a, double b, int samples, float line[2]) {
    auto F = [&](double w) { return FactorAt(f, type, WinZofW(f, w)); };
    const double g0 = F(a), g1 = F(b);
    double wa = a, wb = b;
    auto inside = [](double g) { return g > 0.0 && g < 1.0; };
    if (!inside(g0)) { double lo = a, hi = b; for (int i = 0; i < 32; ++i) { const double m = 0.5 * (lo + hi); if (F(m) == g0) lo = m; else hi = m; } wa = lo; }
    if (!inside(g1)) { double lo = wa, hi = b; for (int i = 0; i < 32; ++i) { const double m = 0.5 * (lo + hi); if (F(m) == g1) hi = m; else lo = m; } wb = hi; }
    if (!(wb > wa)) return false;
    const double fa = F(wa), fb = F(wb), c1 = (fb - fa) / (wb - wa);
    double c0 = fa - c1 * wa, lo = 0.0, hi = 0.0;
    for (int i = 1; i < samples; ++i) { const double w = wa + (wb - wa) * i / samples, gap = c1 * w + c0 - F(w); lo = std::min(lo, gap); hi = std::max(hi, gap); }
    c0 -= 0.5 * (lo + hi);
    line[0] = ToHalf(c1);
    line[1] = ToHalf(c0);
    double worst = 0.0;
    auto test = [&](double w) { worst = std::max(worst, std::fabs(std::clamp(static_cast<double>(line[0]) * w + line[1], 0.0, 1.0) - F(w))); };
    for (int i = 0; i <= 2 * samples; ++i) test(a + (b - a) * i / (2 * samples));
    for (int i = 0; i <= 2 * samples; ++i) test(wa + (wb - wa) * i / (2 * samples));
    return worst <= kFogTol;
}
// One line for the whole view (near to far plane), kept while the fog and the projection stay the same: GX's linear fog is all but linear in the eye depth, so one fit
// serves every layer of the menu.
struct FogRamp {
    bool made = false, ok = false;
    unsigned type = 0;
    FogIn f{};
    float line[2] = {0.0f, 0.0f};
};
// The plan of a draw whose points have eye-space depths in [zMin, zMax].
inline FogPlan PlanFog(const FogIn& f, unsigned type, float zMin, float zMax, FogRamp* ramp = nullptr) {
    FogPlan p;
    if (!(zMin <= zMax) || !std::isfinite(zMin) || !std::isfinite(zMax) || !std::isfinite(f.a) || !std::isfinite(f.b) || !std::isfinite(f.c)) return p;
    if (f.projOrtho) {
        float w0, w1;
        if (!WinZ(f, zMin, w0) || !WinZ(f, zMax, w1)) return p;
        const double g0 = FactorAt(f, type, w0), g1 = FactorAt(f, type, w1);
        p.f0 = static_cast<float>(g0); p.f1 = static_cast<float>(g1);
        if (std::fabs(g1 - g0) <= 2.0 * kFogTol) { p.kind = FogPlan::kConst; p.f = static_cast<float>(0.5 * (g0 + g1)); }
        return p;
    }
    // (the part of the range between the near and the far plane: what is outside is clipped)
    const double wn = static_cast<double>(f.p5) / (static_cast<double>(f.p4) - 1.0), wf = static_cast<double>(f.p5) / static_cast<double>(f.p4);
    double a = -static_cast<double>(zMax), b = -static_cast<double>(zMin);
    if (!std::isfinite(wn) || !(wn > 0.0)) return p;
    a = std::max(a, wn);
    if (std::isfinite(wf) && wf > wn) b = std::min(b, wf);
    if (!(a <= b)) { p.kind = FogPlan::kConst; return p; } // (nothing of it is drawn)
    const double g0 = FactorAt(f, type, WinZofW(f, a)), g1 = FactorAt(f, type, WinZofW(f, b));
    p.f0 = static_cast<float>(g0); p.f1 = static_cast<float>(g1);
    if (!std::isfinite(g0) || !std::isfinite(g1)) return p;
    if (std::fabs(g1 - g0) <= 2.0 * kFogTol) { p.kind = FogPlan::kConst; p.f = static_cast<float>(0.5 * (g0 + g1)); return p; }
    bool ok = false;
    if (ramp && std::isfinite(wf) && wf > wn) {
        if (!ramp->made || ramp->type != type || std::memcmp(&ramp->f, &f, sizeof f) != 0) {
            ramp->made = true;
            ramp->type = type;
            std::memcpy(&ramp->f, &f, sizeof f);
            ramp->ok = FitFogLine(f, type, wn, wf, 64, ramp->line);
        }
        if (ramp->ok) { p.line[0] = ramp->line[0]; p.line[1] = ramp->line[1]; ok = true; }
    }
    if (!ok && !FitFogLine(f, type, a, b, 8, p.line)) return p;
    p.kind = FogPlan::kLinear;
    const double l0 = static_cast<double>(p.line[0]) * a + p.line[1], l1 = static_cast<double>(p.line[0]) * b + p.line[1];
    p.lo = std::min(l0, l1) < -0.25 / 255.0;
    p.hi = std::max(l0, l1) > 1.0 + 0.25 / 255.0;
    return p;
}
// The clip-w range of the part of a flat box (one of its sides 0 long: a layer's quad, or a mesh in one plane) that a perspective view shows: the box's rectangle
// clipped to the sides of the view and to its near plane. m: the 3x4 position matrix, xp: the projection's x and y parameters (XF 0x20..0x23). False: not a flat
// box (the caller keeps the whole box's range). w0 > w1: nothing of it is in view. A border of 1 % of the view is kept for the rasteriser's rounding.
inline bool PlanarVisibleW(const float* m, const float mn[3], const float mx[3], const float xp[4], double wNear, double& w0, double& w1) {
    int flat = -1;
    for (int i = 0; i < 3; ++i) if (mx[i] - mn[i] == 0.0f) flat = i;
    if (flat < 0) return false;
    const int u = flat == 0 ? 1 : 0, v = flat == 2 ? 1 : 2;
    struct P { double x, y, w; };
    P a[12], b[12];
    int n = 4;
    for (int i = 0; i < 4; ++i) {
        double q[3];
        q[flat] = mn[flat];
        q[u] = (i == 1 || i == 2) ? mx[u] : mn[u];
        q[v] = i >= 2 ? mx[v] : mn[v];
        double e[3];
        for (int r = 0; r < 3; ++r) e[r] = m[r * 4] * q[0] + m[r * 4 + 1] * q[1] + m[r * 4 + 2] * q[2] + m[r * 4 + 3];
        a[i] = {xp[0] * e[0] + xp[1] * e[2], xp[2] * e[1] + xp[3] * e[2], -e[2]};
    }
    for (int side = 0; side < 5 && n; ++side) {
        auto dist = [&](const P& p) {
            const double k = 1.01 * p.w;
            switch (side) { case 0: return p.w - wNear; case 1: return k - p.x; case 2: return k + p.x; case 3: return k - p.y; default: return k + p.y; }
        };
        int o = 0;
        for (int i = 0; i < n; ++i) {
            const P& c = a[i]; const P& d = a[(i + 1) % n];
            const double dc = dist(c), dd = dist(d);
            if (dc >= 0) b[o++] = c;
            if ((dc >= 0) != (dd >= 0)) { const double t = dc / (dc - dd); b[o++] = {c.x + (d.x - c.x) * t, c.y + (d.y - c.y) * t, c.w + (d.w - c.w) * t}; }
        }
        n = o;
        for (int i = 0; i < n; ++i) a[i] = b[i];
    }
    w0 = 1e30; w1 = -1e30;
    for (int i = 0; i < n; ++i) { if (!std::isfinite(a[i].w)) return false; w0 = std::min(w0, a[i].w); w1 = std::max(w1, a[i].w); }
    return true;
}
inline bool FogTypeCuttable(uint8_t fogBits) {
    const unsigned t = fogBits & 7u;
    return t == 2 || t == 4 || t == 5;
}

constexpr unsigned kMaxOpaque = 4, kMinBlended = 16, kEnterRun = 20;

struct State {
    unsigned mask = 0;
    unsigned run = 0;          // flat pictures in a row
    bool on = false;           // the path is in force for this picture
    uint64_t enters = 0, leaves = 0, flatPics = 0, pics = 0;
};

// Pure: whether this picture's draw list is a flat screen.
inline bool Flat(const CmdBuf& buf) {
    unsigned opaque = 0, blended = 0;
    for (const DrawRec& d : buf.draws) {
        if (d.rs.blend || (!d.rs.colorWrite && d.rs.blendSrc == BF_SRC_ALPHA)) { ++blended; continue; } // (the second: a layer GXV_FOGCUT=3 found unseen, its colour masked)
        if (!d.rs.colorWrite || d.cover || d.coverCull) continue;
        if (++opaque > kMaxOpaque) return false;
    }
    return blended >= kMinBlended;
}

// Called once a picture, before it is drawn. Returns true when on changed.
inline bool Step(State& s, const CmdBuf& buf) {
    if (!s.mask) return false;
    ++s.pics;
    const bool was = s.on;
    const bool reset = g_resetReq.exchange(false, std::memory_order_acq_rel);
    if (reset) {
        s.run = 0;
        s.on = false;
    }
    const bool flat = Flat(buf);
    if (flat) ++s.flatPics;
    if (!flat) { s.run = 0; s.on = false; }
    else if (!reset && ++s.run >= kEnterRun) s.on = true;
    g_flatNow.store(s.on, std::memory_order_release);
    if (s.on != was) { if (s.on) ++s.enters; else ++s.leaves; return true; }
    return false;
}
} // namespace vgx::menu60
