// GXV_CULL_EARLY: plane-major affine P-vertex box-outside-scissor test with temporal plane coherence.
// Header-only so unit tests can exercise it directly. Ported from Strikers v2.2 with conservative
// Melee HD guards (flipped/degenerate reflection viewports, 8 px EFB margin, relative FP tolerance).
#pragma once
#include <cmath>
#include <cstdint>

namespace vgx {

struct CullViewport {
    float x = 0.0f, y = 0.0f, w = 0.0f, h = 0.0f;
};

struct CullSides {
    bool left = true, right = true, top = true, bottom = true;
    bool Any() const { return left | right | top | bottom; }
};

inline bool CullBoxSides(CullSides& sd, const float* box, const float* mtx, const float* proj, bool ortho, float vpX, float vpY, float vpW, float vpH, float scX,
                         float scY, float scW, float scH, float margin) {
    if (!(vpW >= 16.0f && vpH >= 16.0f && vpW < 1e5f && vpH < 1e5f && scW >= 1.0f && scH >= 1.0f)) return false;
    const float* m0 = mtx;
    const float* m1 = mtx + 4;
    const float* m2 = mtx + 8;
    const float hs = vpW * 0.5f, vh = vpH * 0.5f;
    const float cxp = vpX + hs, cyp = vpY + vh;
    const float L = scX - margin, R = scX + scW + margin;
    const float T = scY - margin, B = scY + scH + margin;
    for (int c = 0; c < 8; ++c) {
        const float x = box[(c & 1) ? 3 : 0], y = box[(c & 2) ? 4 : 1], z = box[(c & 4) ? 5 : 2];
        const float xe = m0[0] * x + m0[1] * y + m0[2] * z + m0[3];
        const float ye = m1[0] * x + m1[1] * y + m1[2] * z + m1[3];
        const float ze = m2[0] * x + m2[1] * y + m2[2] * z + m2[3];
        float xc, yc, w;
        if (!ortho) { xc = proj[0] * xe + proj[1] * ze; yc = proj[2] * ye + proj[3] * ze; w = -ze; }
        else { xc = proj[0] * xe + proj[1]; yc = proj[2] * ye + proj[3]; w = 1.0f; }
        const float fx = hs * xc, fy = -vh * yc;
        sd.left = sd.left && (fx + (cxp - L) * w < 0.0f);
        sd.right = sd.right && (fx + (cxp - R) * w > 0.0f);
        sd.top = sd.top && (fy + (cyp - T) * w < 0.0f);
        sd.bottom = sd.bottom && (fy + (cyp - B) * w > 0.0f);
        if (!sd.Any()) return false;
    }
    return true;
}

inline bool CullBoxOutsideScissor(const float* box, const float* mtx, const float* proj, bool ortho, float vpX, float vpY, float vpW, float vpH, float scX, float scY,
                                  float scW, float scH, float margin) {
    CullSides sd;
    return CullBoxSides(sd, box, mtx, proj, ortho, vpX, vpY, vpW, vpH, scX, scY, scW, scH, margin);
}

// Plane-major affine P-vertex box-outside-scissor test using direct GX projection parameters (XF 0x20..0x25, ortho)
// and 3 model-view row pointers (4 floats each).
// planeHint: optional cached culling plane (0:left, 1:right, 2:top, 3:bottom, 4:behind-eye w<=0, 7:visible/none).
// Tests *planeHint first when < 5; writes the winning culling plane (0..4) or 7 (visible) into *planeHint.
// Conservative guards:
//   - Inverted/NaN/non-finite box -> visible (false).
//   - Flipped/degenerate viewport or scissor (e.g. Fountain of Dreams reflections) -> side planes skipped; only behind-eye (w<=0) tested.
//   - Widens scissor by `margin` EFB pixels (default 8.0 px) and requires maxVal < -eps (relative FP rounding tolerance).
inline bool CullBoxCoherent(const float mn[3], const float mx[3], const float* const m[3], const float proj[6], bool ortho,
                            const CullViewport& vp, float scX, float scY, float scW, float scH, uint8_t* planeHint, float margin = 8.0f) {
    const float cx = 0.5f * mn[0] + 0.5f * mx[0];
    const float cy = 0.5f * mn[1] + 0.5f * mx[1];
    const float cz = 0.5f * mn[2] + 0.5f * mx[2];
    const float ex = 0.5f * mx[0] - 0.5f * mn[0];
    const float ey = 0.5f * mx[1] - 0.5f * mn[1];
    const float ez = 0.5f * mx[2] - 0.5f * mn[2];
    if (!(ex >= 0.0f && ey >= 0.0f && ez >= 0.0f) || !std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cz)) {
        if (planeHint) *planeHint = 7;
        return false;
    }

    const bool sidesOk = vp.w >= 16.0f && vp.h >= 16.0f && vp.w < 1e5f && vp.h < 1e5f &&
                         scW >= 1.0f && scH >= 1.0f && std::isfinite(vp.x) && std::isfinite(vp.y);
    if (!sidesOk && ortho) {
        if (planeHint) *planeHint = 7;
        return false;
    }

    // Clip-space W = -ze (perspective) or 1.0 (ortho).
    const float w0 = ortho ? 0.0f : -m[2][0];
    const float w1 = ortho ? 0.0f : -m[2][1];
    const float w2 = ortho ? 0.0f : -m[2][2];
    const float w3 = ortho ? 1.0f : -m[2][3];

    const float hs = vp.w * 0.5f, vh = vp.h * 0.5f;
    const float cxp = vp.x + hs, cyp = vp.y + vh;
    const float L = scX - margin, R = scX + scW + margin;
    const float T = scY - margin, B = scY + scH + margin;

    bool haveX = false, haveY = false;
    float x0 = 0.0f, x1 = 0.0f, x2 = 0.0f, x3 = 0.0f;
    float y0 = 0.0f, y1 = 0.0f, y2 = 0.0f, y3 = 0.0f;

    auto ensureX = [&]() {
        if (haveX) return;
        haveX = true;
        if (!ortho) {
            x0 = proj[0] * m[0][0] + proj[1] * m[2][0];
            x1 = proj[0] * m[0][1] + proj[1] * m[2][1];
            x2 = proj[0] * m[0][2] + proj[1] * m[2][2];
            x3 = proj[0] * m[0][3] + proj[1] * m[2][3];
        } else {
            x0 = proj[0] * m[0][0];
            x1 = proj[0] * m[0][1];
            x2 = proj[0] * m[0][2];
            x3 = proj[0] * m[0][3] + proj[1];
        }
    };
    auto ensureY = [&]() {
        if (haveY) return;
        haveY = true;
        // BuildProjC flips Y: clip_y = -(p[2]*ye + p[3]*ze) for perspective, -(p[2]*ye + p[3]) for ortho.
        if (!ortho) {
            y0 = -(proj[2] * m[1][0] + proj[3] * m[2][0]);
            y1 = -(proj[2] * m[1][1] + proj[3] * m[2][1]);
            y2 = -(proj[2] * m[1][2] + proj[3] * m[2][2]);
            y3 = -(proj[2] * m[1][3] + proj[3] * m[2][3]);
        } else {
            y0 = -proj[2] * m[1][0];
            y1 = -proj[2] * m[1][1];
            y2 = -proj[2] * m[1][2];
            y3 = -(proj[2] * m[1][3] + proj[3]);
        }
    };

    auto testPlane = [&](uint8_t pl) -> bool {
        if (pl < 4u && !sidesOk) return false;
        if (pl == 4u && ortho) return false;
        float ax, ay, az, d;
        switch (pl) {
        case 0: { // left: hs * clip_x + (cxp - L) * w < 0
            ensureX();
            const float kw = cxp - L;
            ax = hs * x0 + kw * w0;
            ay = hs * x1 + kw * w1;
            az = hs * x2 + kw * w2;
            d  = hs * x3 + kw * w3;
            break;
        }
        case 1: { // right: -hs * clip_x + (R - cxp) * w < 0
            ensureX();
            const float kw = R - cxp;
            ax = -hs * x0 + kw * w0;
            ay = -hs * x1 + kw * w1;
            az = -hs * x2 + kw * w2;
            d  = -hs * x3 + kw * w3;
            break;
        }
        case 2: { // top: vh * clip_y + (cyp - T) * w < 0 (clip_y already has Y flipped)
            ensureY();
            const float kw = cyp - T;
            ax = vh * y0 + kw * w0;
            ay = vh * y1 + kw * w1;
            az = vh * y2 + kw * w2;
            d  = vh * y3 + kw * w3;
            break;
        }
        case 3: { // bottom: -vh * clip_y + (B - cyp) * w < 0
            ensureY();
            const float kw = B - cyp;
            ax = -vh * y0 + kw * w0;
            ay = -vh * y1 + kw * w1;
            az = -vh * y2 + kw * w2;
            d  = -vh * y3 + kw * w3;
            break;
        }
        default: { // 4: behind-eye (w <= 0)
            ax = w0;
            ay = w1;
            az = w2;
            d  = w3;
            break;
        }
        }
        const float tx = ax * cx, ty = ay * cy, tz = az * cz;
        const float rx = std::fabs(ax) * ex, ry = std::fabs(ay) * ey, rz = std::fabs(az) * ez;
        const float maxVal = (tx + rx) + (ty + ry) + (tz + rz) + d;
        const float mag = std::fabs(tx) + std::fabs(ty) + std::fabs(tz) + rx + ry + rz + std::fabs(d);
        const float eps = 1e-4f * mag + 1e-5f;
        if (!(maxVal < -eps) || !std::isfinite(eps)) return false;
        return true;
    };

    // Most runs are on screen: a box whose centre passes all five planes cannot lie wholly beyond any of them (maxVal >= the value at
    // the centre), so those are answered here without the plane coefficients. "Visible" is always pixel-safe. The hint is left alone.
    if (sidesOk) {
        const float xe = m[0][0] * cx + m[0][1] * cy + m[0][2] * cz + m[0][3];
        const float ye = m[1][0] * cx + m[1][1] * cy + m[1][2] * cz + m[1][3];
        const float ze = m[2][0] * cx + m[2][1] * cy + m[2][2] * cz + m[2][3];
        const float xc = ortho ? proj[0] * xe + proj[1] : proj[0] * xe + proj[1] * ze;
        const float yc = ortho ? proj[2] * ye + proj[3] : proj[2] * ye + proj[3] * ze;
        const float wc = ortho ? 1.0f : -ze;
        const float fx = hs * xc, fy = -vh * yc;
        if (wc > 0.0f && fx + (cxp - L) * wc >= 0.0f && (R - cxp) * wc - fx >= 0.0f && fy + (cyp - T) * wc >= 0.0f &&
            (B - cyp) * wc - fy >= 0.0f)
            return false;
    }

    const uint8_t hint = (planeHint && *planeHint < 5u) ? *planeHint : 7u;
    if (hint < 5u && testPlane(hint)) return true;
    for (uint8_t pl = 0; pl < 5u; ++pl) {
        if (pl == hint) continue;
        if (testPlane(pl)) {
            if (planeHint) *planeHint = pl;
            return true;
        }
    }
    if (planeHint) *planeHint = 7u;
    return false;
}

// 4x4 column-major UB_PROJ overload (matching Strikers v2.2 signature for standalone tests).
inline bool CullBoxCoherent(const float b[6], const float mv[12], const float p[16], const CullViewport& vp,
                            int scX, int scY, int scW, int scH, uint8_t* planeHint, float margin = 8.0f) {
    const float cx = 0.5f * b[0] + 0.5f * b[3];
    const float cy = 0.5f * b[1] + 0.5f * b[4];
    const float cz = 0.5f * b[2] + 0.5f * b[5];
    const float ex = 0.5f * b[3] - 0.5f * b[0];
    const float ey = 0.5f * b[4] - 0.5f * b[1];
    const float ez = 0.5f * b[5] - 0.5f * b[2];
    if (!(ex >= 0.0f && ey >= 0.0f && ez >= 0.0f) || !std::isfinite(cx) || !std::isfinite(cy) || !std::isfinite(cz)) {
        if (planeHint) *planeHint = 7;
        return false;
    }
    const bool sidesOk = vp.w >= 16.0f && vp.h >= 16.0f && vp.w < 1e5f && vp.h < 1e5f &&
                         scW >= 1 && scH >= 1 && std::isfinite(vp.x) && std::isfinite(vp.y);

    const float w0 = p[3] * mv[0] + p[7] * mv[4] + p[11] * mv[8];
    const float w1 = p[3] * mv[1] + p[7] * mv[5] + p[11] * mv[9];
    const float w2 = p[3] * mv[2] + p[7] * mv[6] + p[11] * mv[10];
    const float w3 = p[3] * mv[3] + p[7] * mv[7] + p[11] * mv[11] + p[15];

    const float hs = vp.w * 0.5f, vh = vp.h * 0.5f;
    const float cxp = vp.x + hs, cyp = vp.y + vh;
    const float L = static_cast<float>(scX) - margin;
    const float R = static_cast<float>(scX + scW) + margin;
    const float T = static_cast<float>(scY) - margin;
    const float B = static_cast<float>(scY + scH) + margin;

    bool haveX = false, haveY = false;
    float x0 = 0.0f, x1 = 0.0f, x2 = 0.0f, x3 = 0.0f;
    float y0 = 0.0f, y1 = 0.0f, y2 = 0.0f, y3 = 0.0f;

    auto ensureX = [&]() {
        if (haveX) return;
        haveX = true;
        x0 = p[0] * mv[0] + p[4] * mv[4] + p[8] * mv[8];
        x1 = p[0] * mv[1] + p[4] * mv[5] + p[8] * mv[9];
        x2 = p[0] * mv[2] + p[4] * mv[6] + p[8] * mv[10];
        x3 = p[0] * mv[3] + p[4] * mv[7] + p[8] * mv[11] + p[12];
    };
    auto ensureY = [&]() {
        if (haveY) return;
        haveY = true;
        y0 = p[1] * mv[0] + p[5] * mv[4] + p[9] * mv[8];
        y1 = p[1] * mv[1] + p[5] * mv[5] + p[9] * mv[9];
        y2 = p[1] * mv[2] + p[5] * mv[6] + p[9] * mv[10];
        y3 = p[1] * mv[3] + p[5] * mv[7] + p[9] * mv[11] + p[13];
    };

    auto testPlane = [&](uint8_t pl) -> bool {
        if (pl < 4u && !sidesOk) return false;
        float ax, ay, az, d;
        switch (pl) {
        case 0: {
            ensureX();
            const float kw = cxp - L;
            ax = hs * x0 + kw * w0; ay = hs * x1 + kw * w1; az = hs * x2 + kw * w2; d = hs * x3 + kw * w3;
            break;
        }
        case 1: {
            ensureX();
            const float kw = R - cxp;
            ax = -hs * x0 + kw * w0; ay = -hs * x1 + kw * w1; az = -hs * x2 + kw * w2; d = -hs * x3 + kw * w3;
            break;
        }
        case 2: {
            ensureY();
            const float kw = cyp - T;
            ax = vh * y0 + kw * w0; ay = vh * y1 + kw * w1; az = vh * y2 + kw * w2; d = vh * y3 + kw * w3;
            break;
        }
        case 3: {
            ensureY();
            const float kw = B - cyp;
            ax = -vh * y0 + kw * w0; ay = -vh * y1 + kw * w1; az = -vh * y2 + kw * w2; d = -vh * y3 + kw * w3;
            break;
        }
        default: {
            ax = w0; ay = w1; az = w2; d = w3;
            break;
        }
        }
        const float tx = ax * cx, ty = ay * cy, tz = az * cz;
        const float rx = std::fabs(ax) * ex, ry = std::fabs(ay) * ey, rz = std::fabs(az) * ez;
        const float maxVal = (tx + rx) + (ty + ry) + (tz + rz) + d;
        const float mag = std::fabs(tx) + std::fabs(ty) + std::fabs(tz) + rx + ry + rz + std::fabs(d);
        const float eps = 1e-4f * mag + 1e-5f;
        if (!(maxVal < -eps) || !std::isfinite(eps)) return false;
        return true;
    };

    const uint8_t hint = (planeHint && *planeHint < 5u) ? *planeHint : 7u;
    if (hint < 5u && testPlane(hint)) return true;
    for (uint8_t pl = 0; pl < 5u; ++pl) {
        if (pl == hint) continue;
        if (testPlane(pl)) {
            if (planeHint) *planeHint = pl;
            return true;
        }
    }
    if (planeHint) *planeHint = 7u;
    return false;
}

} // namespace vgx
