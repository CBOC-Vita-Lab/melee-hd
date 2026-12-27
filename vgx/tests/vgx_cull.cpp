// CullBoxCoherent (vgx_cull.h) is conservative: a box it calls "outside" has no point, in front of the eye, that lands inside the scissor.
//   g++ -O2 -std=gnu++17 -Ivgx/vgx/src vgx/tests/vgx_cull.cpp -o /tmp/vgx_cull && /tmp/vgx_cull
#include "vgx_cull.h"
#include <cstdio>
#include <random>

int main() {
    std::mt19937 rng(1);
    auto u = [&](float a, float b) { return std::uniform_real_distribution<float>(a, b)(rng); };
    long culled = 0, visible = 0, bad = 0;
    for (int it = 0; it < 600000; ++it) {
        const bool ortho = it % 7 == 0;
        float mn[3], mx[3], rows[3][4], p[6];
        for (int a = 0; a < 3; ++a) { mn[a] = u(-60, 60); mx[a] = mn[a] + (it % 5 == 0 ? 0.0f : u(0, 50)); }
        for (int r = 0; r < 3; ++r) {
            for (int c = 0; c < 3; ++c) rows[r][c] = u(-1.5f, 1.5f);
            rows[r][3] = u(-200, 200);
        }
        if (ortho) { p[0] = u(0.002f, 0.02f); p[1] = u(-1, 1); p[2] = u(0.002f, 0.02f); p[3] = u(-1, 1); }
        else { p[0] = u(0.5f, 3); p[1] = u(-0.3f, 0.3f); p[2] = u(0.5f, 3); p[3] = u(-0.3f, 0.3f); }
        const float* m[3] = {rows[0], rows[1], rows[2]};
        const vgx::CullViewport vp{u(-20, 100), u(-20, 100), u(20, 640), u(20, 528)};
        // half of the time the scissor is the viewport (the game's 3D passes), else any rectangle
        const float sx = it & 1 ? vp.x : u(0, 500), sy = it & 1 ? vp.y : u(0, 400);
        const float sw = it & 1 ? vp.w : u(1, 640), sh = it & 1 ? vp.h : u(1, 528);
        uint8_t hint = static_cast<uint8_t>(rng() % 8);
        if (!vgx::CullBoxCoherent(mn, mx, m, p, ortho, vp, sx, sy, sw, sh, &hint, 8.0f)) { ++visible; continue; }
        ++culled;
        for (int s = 0; s < 72; ++s) {
            float q[3]; // the eight corners, then random points of the box
            for (int a = 0; a < 3; ++a) q[a] = s < 8 ? (((s >> a) & 1) ? mx[a] : mn[a]) : u(mn[a], mx[a] + 1e-6f);
            double e[3];
            for (int r = 0; r < 3; ++r) e[r] = double(rows[r][0]) * q[0] + double(rows[r][1]) * q[1] + double(rows[r][2]) * q[2] + rows[r][3];
            const double w = ortho ? 1.0 : -e[2];
            if (w <= 0) continue;
            const double xc = ortho ? p[0] * e[0] + p[1] : p[0] * e[0] + p[1] * e[2];
            const double yc = ortho ? p[2] * e[1] + p[3] : p[2] * e[1] + p[3] * e[2];
            const double px = vp.x + vp.w * 0.5 + vp.w * 0.5 * xc / w, py = vp.y + vp.h * 0.5 - vp.h * 0.5 * yc / w;
            if (px >= sx && px <= sx + sw && py >= sy && py <= sy + sh) { ++bad; break; }
        }
    }
    std::printf("vgx_cull: %ld culled, %ld visible, %ld wrongly culled\n", culled, visible, bad);
    return bad != 0 || culled < 1000 || visible < 1000;
}
