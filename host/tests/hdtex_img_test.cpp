// Unit test of vgx_hdtex_img (the HD texture pack's PNG decoder): IDAT chunks read in place, every row filter, stored and compressed streams,
// and DecodePngFit's reduction of an oversized picture while it is decoded (a 4096 x 4096 source to 2048 x 2048, checked against a box
// filter of the full-size decode), plus the refusals (interlaced / over the stream cap / damaged). Build alone (zlib only makes the test files):
//   g++ -std=c++17 -O2 -I<vgx/vgx/src> hdtex_img_test.cpp <vgx/vgx/src>/vgx_hdtex_img.cpp -lz -o hdtex_img_test && ./hdtex_img_test
#include "vgx_hdtex_img.h"
#include <zlib.h>
#include <cstdio>
#include <cstring>
#include <vector>
using namespace vgx::hdtex::img;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)

static void Put32(std::vector<uint8_t>& v, uint32_t x) { v.push_back(x >> 24); v.push_back(x >> 16); v.push_back(x >> 8); v.push_back(x); }
static void Chunk(std::vector<uint8_t>& v, const char* t, const uint8_t* body, size_t n) {
    Put32(v, static_cast<uint32_t>(n));
    const size_t at = v.size();
    v.insert(v.end(), t, t + 4);
    v.insert(v.end(), body, body + n);
    Put32(v, static_cast<uint32_t>(crc32(0, v.data() + at, static_cast<uInt>(n + 4))));
}
static int Paeth(int a, int b, int c) { int p = a + b - c, pa = std::abs(p - a), pb = std::abs(p - b), pc = std::abs(p - c); return (pa <= pb && pa <= pc) ? a : (pb <= pc ? b : c); }
// A PNG of `rows` (each rowBytes of pixels in the file's layout), every row filtered (types 0..4 in turn), zlib level `level`,
// IDAT chunks of `idatSize` bytes; ctype/depth as given; `plte` (n*3 bytes) and `trns` optional; `interlace` only written into the header.
static std::vector<uint8_t> MakePng(uint32_t w, uint32_t h, int ctype, int depth, const std::vector<uint8_t>& px, size_t rowBytes, int level, size_t idatSize,
                                    const std::vector<uint8_t>& plte = {}, const std::vector<uint8_t>& trns = {}, int interlace = 0) {
    const int bpp = std::max(1, (depth * (ctype == 6 ? 4 : ctype == 2 ? 3 : ctype == 4 ? 2 : 1)) / 8);
    std::vector<uint8_t> raw;
    raw.reserve(h * (rowBytes + 1));
    for (uint32_t y = 0; y < h; ++y) {
        const int f = static_cast<int>(y % 5);
        raw.push_back(static_cast<uint8_t>(f));
        const uint8_t* cur = &px[y * rowBytes];
        const uint8_t* prev = y ? &px[(y - 1) * rowBytes] : nullptr;
        for (size_t i = 0; i < rowBytes; ++i) {
            const int a = i >= static_cast<size_t>(bpp) ? cur[i - bpp] : 0, b = prev ? prev[i] : 0, c = (prev && i >= static_cast<size_t>(bpp)) ? prev[i - bpp] : 0;
            int pred = 0;
            if (f == 1) pred = a; else if (f == 2) pred = b; else if (f == 3) pred = (a + b) >> 1; else if (f == 4) pred = Paeth(a, b, c);
            raw.push_back(static_cast<uint8_t>(cur[i] - pred));
        }
    }
    uLongf zn = compressBound(static_cast<uLong>(raw.size()));
    std::vector<uint8_t> z(zn);
    compress2(z.data(), &zn, raw.data(), static_cast<uLong>(raw.size()), level);
    z.resize(zn);
    std::vector<uint8_t> v = {137, 80, 78, 71, 13, 10, 26, 10};
    uint8_t ihdr[13] = {static_cast<uint8_t>(w >> 24), static_cast<uint8_t>(w >> 16), static_cast<uint8_t>(w >> 8), static_cast<uint8_t>(w),
                        static_cast<uint8_t>(h >> 24), static_cast<uint8_t>(h >> 16), static_cast<uint8_t>(h >> 8), static_cast<uint8_t>(h),
                        static_cast<uint8_t>(depth), static_cast<uint8_t>(ctype), 0, 0, static_cast<uint8_t>(interlace)};
    Chunk(v, "IHDR", ihdr, 13);
    if (!plte.empty()) Chunk(v, "PLTE", plte.data(), plte.size());
    if (!trns.empty()) Chunk(v, "tRNS", trns.data(), trns.size());
    Chunk(v, "tEXt", reinterpret_cast<const uint8_t*>("Comment\0x"), 9);
    for (size_t o = 0; o < z.size(); o += idatSize) Chunk(v, "IDAT", z.data() + o, std::min(idatSize, z.size() - o));
    Chunk(v, "IEND", nullptr, 0);
    return v;
}
// The test's own reduction of a full-size RGBA picture: the same box mean (alpha-weighted colour, rounded as the decoder rounds).
static std::vector<uint8_t> Box(const Image& im, uint32_t f, uint32_t& ow, uint32_t& oh) {
    ow = (im.w + f - 1) / f; oh = (im.h + f - 1) / f;
    std::vector<uint8_t> o(static_cast<size_t>(ow) * oh * 4);
    for (uint32_t by = 0; by < oh; ++by)
        for (uint32_t bx = 0; bx < ow; ++bx) {
            uint64_t s[4] = {0, 0, 0, 0}, n = 0;
            for (uint32_t y = by * f; y < std::min(im.h, by * f + f); ++y)
                for (uint32_t x = bx * f; x < std::min(im.w, bx * f + f); ++x, ++n) {
                    const uint8_t* p = im.rgba.p + (static_cast<size_t>(y) * im.w + x) * 4;
                    s[0] += p[0] * p[3]; s[1] += p[1] * p[3]; s[2] += p[2] * p[3]; s[3] += p[3];
                }
            uint8_t* d = &o[(static_cast<size_t>(by) * ow + bx) * 4];
            if (!s[3]) { d[0] = d[1] = d[2] = d[3] = 0; continue; }
            for (int c = 0; c < 3; ++c) d[c] = static_cast<uint8_t>((s[c] + s[3] / 2) / s[3]);
            d[3] = static_cast<uint8_t>((s[3] + n / 2) / n);
        }
    return o;
}
static uint32_t rng = 12345;
static uint8_t R() { rng ^= rng << 13; rng ^= rng >> 17; rng ^= rng << 5; return static_cast<uint8_t>(rng); }

int main() {
    // 1. RGBA8, every filter, IDATs of 100 bytes (the reader crosses chunk boundaries everywhere), compressed and stored streams
    for (int level : {6, 0}) {
        const uint32_t w = 37, h = 23;
        std::vector<uint8_t> px(w * h * 4);
        for (auto& b : px) b = R();
        const auto png = MakePng(w, h, 6, 8, px, w * 4, level, 100);
        Image im;
        CHECK(DecodePng(png.data(), png.size(), 1u << 20, im) == Status::Ok && im.w == w && im.h == h && std::memcmp(im.rgba.p, px.data(), px.size()) == 0);
        uint32_t f = 0;
        Image im2;
        CHECK(DecodePngFit(png.data(), png.size(), 1u << 20, 1u << 24, im2, &f) == Status::Ok && f == 1 && std::memcmp(im2.rgba.p, px.data(), px.size()) == 0);
        // over maxPixels: reduced by 2 while decoding, equal to the box of the full decode
        Image s;
        CHECK(DecodePngFit(png.data(), png.size(), 400, 1u << 24, s, &f) == Status::Ok && f == 2 && s.w == 19 && s.h == 12);
        uint32_t ow, oh;
        const auto ref = Box(im, 2, ow, oh);
        CHECK(ow == s.w && oh == s.h && std::memcmp(ref.data(), s.rgba.p, ref.size()) == 0);
        // truncated stream / chunk length past the end of the file
        auto cut = png;
        cut.resize(cut.size() / 2);
        CHECK(DecodePng(cut.data(), cut.size(), 1u << 20, im) == Status::BadData);
        CHECK(DecodePngFit(cut.data(), cut.size(), 400, 1u << 24, s, &f) == Status::BadData);
        auto bad = png;
        bad[8 + 25 + 12 + 9 + 3] = 0xFF; // (the IDAT after tEXt: its length's low byte; walks past the file)
        Image t;
        const Status st = DecodePng(bad.data(), bad.size(), 1u << 20, t);
        CHECK(st == Status::BadData);
    }
    // 2. 16-bit grey+alpha (bpp 4) and a palette with tRNS (1 byte a pixel), reduced by 3
    {
        const uint32_t w = 50, h = 31;
        std::vector<uint8_t> px(w * h * 4);
        for (auto& b : px) b = R();
        const auto png = MakePng(w, h, 4, 16, px, w * 4, 9, 77);
        Image full, s;
        uint32_t f = 0, ow, oh;
        CHECK(DecodePng(png.data(), png.size(), 1u << 20, full) == Status::Ok);
        CHECK(DecodePngFit(png.data(), png.size(), 200, 1u << 24, s, &f) == Status::Ok && f == 3);
        const auto ref = Box(full, f, ow, oh);
        CHECK(ow == s.w && oh == s.h && std::memcmp(ref.data(), s.rgba.p, ref.size()) == 0);
        std::vector<uint8_t> plte(16 * 3), trns(16), idx(w * h);
        for (auto& b : plte) b = R();
        for (auto& b : trns) b = R();
        trns[0] = 0;
        for (auto& b : idx) b = R() & 15;
        const auto pp = MakePng(w, h, 3, 8, idx, w, 6, 64, plte, trns);
        CHECK(DecodePng(pp.data(), pp.size(), 1u << 20, full) == Status::Ok);
        CHECK(full.rgba.p[3] == trns[idx[0]] && full.rgba.p[0] == plte[idx[0] * 3]);
        CHECK(DecodePngFit(pp.data(), pp.size(), 300, 1u << 24, s, &f) == Status::Ok && f == 3);
        const auto ref2 = Box(full, f, ow, oh);
        CHECK(ow == s.w && oh == s.h && std::memcmp(ref2.data(), s.rgba.p, ref2.size()) == 0);
    }
    // 3. the pack case: a 4096 x 4096 RGBA8 source (4x of a 1024 texture) under the console's 4.3 megapixel cap -> 2048 x 2048
    {
        const uint32_t w = 4096, h = 4096;
        std::vector<uint8_t> px(static_cast<size_t>(w) * h * 4);
        for (uint32_t y = 0; y < h; ++y)
            for (uint32_t x = 0; x < w; ++x) {
                uint8_t* p = &px[(static_cast<size_t>(y) * w + x) * 4];
                p[0] = static_cast<uint8_t>(x); p[1] = static_cast<uint8_t>(y); p[2] = static_cast<uint8_t>(x ^ y);
                p[3] = ((x >> 4) & 1) ? 255 : static_cast<uint8_t>((x + y) & 0x7F); // (transparent and opaque stripes: alpha weighting matters)
            }
        const auto png = MakePng(w, h, 6, 8, px, w * 4, 6, 8192);
        const uint64_t consoleMax = 4000000ull + 304000ull;
        Image s, full;
        uint32_t f = 0, ow, oh;
        CHECK(DecodePng(png.data(), png.size(), consoleMax, s) == Status::TooBig);                        // (the old behaviour: refused)
        CHECK(DecodePngFit(png.data(), png.size(), consoleMax, 4096ull * 4096ull, s, &f) == Status::Ok && f == 2 && s.w == 2048 && s.h == 2048);
        CHECK(DecodePngFit(png.data(), png.size(), consoleMax, 4096ull * 4096ull - 1, full, &f) == Status::TooBig); // (over the stream cap)
        CHECK(DecodePng(png.data(), png.size(), 1ull << 26, full) == Status::Ok && full.w == w && std::memcmp(full.rgba.p, px.data(), px.size()) == 0);
        const auto ref = Box(full, 2, ow, oh);
        CHECK(std::memcmp(ref.data(), s.rgba.p, ref.size()) == 0);
        std::printf("4096x4096 RGBA8 PNG (%zu bytes) -> %ux%u (factor 2) matches the box filter of the full decode\n", png.size(), s.w, s.h);
        // interlaced and oversized: refused before anything large is allocated
        auto il = MakePng(64, 64, 6, 8, std::vector<uint8_t>(64 * 64 * 4, 7), 64 * 4, 6, 4096, {}, {}, 1);
        CHECK(DecodePngFit(il.data(), il.size(), 1000, 1u << 24, s, &f) == Status::TooBig);
    }
    std::printf(fails ? "hdtex_img_test: %d FAILED\n" : "hdtex_img_test: all passed\n", fails);
    return fails ? 1 : 0;
}
