// SPDX-License-Identifier: GPL-3.0-or-later
// Synthetic "title screens" for the title art tests: generated gradients and rectangles, nothing from the game.
#pragma once
#include <cstdint>
#include <cstring>
#include <vector>

namespace fixture {
constexpr int W = 960, H = 544, PicX = 149, PicW = 662;
// A 960x544 RGBA frame the way the display shows a menu picture: black bars, a lit varied picture between them.  `seed` changes the picture.
inline std::vector<uint8_t> MakeTitle(unsigned seed = 1, bool bars = true, bool lit = true) {
    std::vector<uint8_t> f(size_t(W) * H * 4, 0);
    for (int y = 0; y < H; ++y)
        for (int x = 0; x < W; ++x) {
            uint8_t* p = &f[(size_t(y) * W + x) * 4];
            p[3] = 255;
            const bool inside = x >= PicX && x < PicX + PicW;
            if (!inside && bars) continue;
            if (!lit) { p[0] = p[1] = p[2] = 3; continue; }
            const int gx = x - PicX;
            p[0] = uint8_t(30 + y / 4 + (seed * 7) % 20);
            p[1] = uint8_t(40 + y / 3 + gx / 16);
            p[2] = uint8_t(90 + y / 5 + (seed * 13) % 40);
            // a bright block and a dark block (a "logo" and a "prompt"), at seed-dependent places
            if (gx > 180 && gx < 480 && y > 60 + int(seed % 7) * 3 && y < 250) { p[0] = 235; p[1] = uint8_t(200 - (gx % 31)); p[2] = 40; }
            if (gx > 230 && gx < 430 && y > 420 && y < 450) { p[0] = p[1] = p[2] = 245; }
        }
    return f;
}
inline std::vector<uint8_t> Flat(uint8_t v) {
    std::vector<uint8_t> f(size_t(W) * H * 4, v);
    for (size_t i = 3; i < f.size(); i += 4) f[i] = 255;
    return f;
}
}  // namespace fixture
