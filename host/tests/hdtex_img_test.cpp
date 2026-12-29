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

static void PutLe32(uint8_t* p, uint32_t v) {
    p[0] = static_cast<uint8_t>(v);
    p[1] = static_cast<uint8_t>(v >> 8);
    p[2] = static_cast<uint8_t>(v >> 16);
    p[3] = static_cast<uint8_t>(v >> 24);
}
static uint32_t Fcc(const char s[4]) {
    return static_cast<uint32_t>(static_cast<uint8_t>(s[0])) | (static_cast<uint32_t>(static_cast<uint8_t>(s[1])) << 8) |
           (static_cast<uint32_t>(static_cast<uint8_t>(s[2])) << 16) | (static_cast<uint32_t>(static_cast<uint8_t>(s[3])) << 24);
}
static size_t DdsLevelSize(DdsFormat fmt, uint32_t w, uint32_t h) {
    switch (fmt) {
    case DdsFormat::Dxt1: return static_cast<size_t>((w + 3u) / 4u) * ((h + 3u) / 4u) * 8u;
    case DdsFormat::Dxt3:
    case DdsFormat::Dxt5: return static_cast<size_t>((w + 3u) / 4u) * ((h + 3u) / 4u) * 16u;
    case DdsFormat::Rgba8:
    case DdsFormat::Bgra8:
    case DdsFormat::Rgbx8:
    case DdsFormat::Bgrx8: return static_cast<size_t>(w) * h * 4u;
    case DdsFormat::Rgb8:
    case DdsFormat::Bgr8: return static_cast<size_t>(w) * h * 3u;
    }
    return 0;
}
static std::vector<uint8_t> MakeDdsHeader(uint32_t w, uint32_t h, uint32_t mips, uint32_t pfFlags, uint32_t fourCc,
                                          uint32_t rgbBits = 0, uint32_t rMask = 0, uint32_t gMask = 0, uint32_t bMask = 0, uint32_t aMask = 0,
                                          uint32_t dxgiFmt = 0, uint32_t resDim = 3, uint32_t miscFlag = 0, uint32_t arraySize = 1,
                                          uint32_t caps2 = 0, uint32_t depth = 0, uint32_t miscFlags2 = 0) {
    const bool dx10 = (pfFlags & 0x4u) != 0 && fourCc == Fcc("DX10");
    std::vector<uint8_t> v(dx10 ? 148u : 128u, 0);
    PutLe32(v.data() + 0, Fcc("DDS "));
    uint8_t* hdr = v.data() + 4;
    PutLe32(hdr + 0, 124u);
    uint32_t flags = 0x1u | 0x2u | 0x4u | 0x1000u;
    if (mips > 1) flags |= 0x20000u;
    if (depth > 1) flags |= 0x800000u;
    PutLe32(hdr + 4, flags);
    PutLe32(hdr + 8, h);
    PutLe32(hdr + 12, w);
    PutLe32(hdr + 20, depth);
    PutLe32(hdr + 24, mips);
    PutLe32(hdr + 72, 32u);
    PutLe32(hdr + 76, pfFlags);
    PutLe32(hdr + 80, fourCc);
    PutLe32(hdr + 84, rgbBits);
    PutLe32(hdr + 88, rMask);
    PutLe32(hdr + 92, gMask);
    PutLe32(hdr + 96, bMask);
    PutLe32(hdr + 100, aMask);
    PutLe32(hdr + 104, mips > 1 ? (0x1000u | 0x400000u | 0x8u) : 0x1000u);
    PutLe32(hdr + 108, caps2);
    if (dx10) {
        uint8_t* x = v.data() + 128;
        PutLe32(x + 0, dxgiFmt);
        PutLe32(x + 4, resDim);
        PutLe32(x + 8, miscFlag);
        PutLe32(x + 12, arraySize);
        PutLe32(x + 16, miscFlags2);
    }
    return v;
}
static std::vector<uint8_t> MakeDdsChain(uint32_t w, uint32_t h, uint32_t mips, DdsFormat fmt, bool useDx10 = false, uint32_t dxgiOverride = 0) {
    uint32_t pfFlags = 0x4u, fourCc = 0, dxgi = dxgiOverride;
    uint32_t rgbBits = 0, rM = 0, gM = 0, bM = 0, aM = 0;
    if (useDx10) {
        fourCc = Fcc("DX10");
        if (!dxgi) {
            switch (fmt) {
            case DdsFormat::Dxt1: dxgi = 71; break;
            case DdsFormat::Dxt3: dxgi = 74; break;
            case DdsFormat::Dxt5: dxgi = 77; break;
            case DdsFormat::Rgba8: dxgi = 28; break;
            case DdsFormat::Bgra8: dxgi = 87; break;
            case DdsFormat::Bgrx8: dxgi = 88; break;
            default: dxgi = 28; break;
            }
        }
    } else {
        switch (fmt) {
        case DdsFormat::Dxt1: fourCc = Fcc("DXT1"); break;
        case DdsFormat::Dxt3: fourCc = Fcc("DXT3"); break;
        case DdsFormat::Dxt5: fourCc = Fcc("DXT5"); break;
        case DdsFormat::Rgba8: pfFlags = 0x41u; rgbBits = 32; rM = 0x000000FFu; gM = 0x0000FF00u; bM = 0x00FF0000u; aM = 0xFF000000u; break;
        case DdsFormat::Bgra8: pfFlags = 0x41u; rgbBits = 32; rM = 0x00FF0000u; gM = 0x0000FF00u; bM = 0x000000FFu; aM = 0xFF000000u; break;
        case DdsFormat::Rgbx8: pfFlags = 0x40u; rgbBits = 32; rM = 0x000000FFu; gM = 0x0000FF00u; bM = 0x00FF0000u; break;
        case DdsFormat::Bgrx8: pfFlags = 0x40u; rgbBits = 32; rM = 0x00FF0000u; gM = 0x0000FF00u; bM = 0x000000FFu; break;
        case DdsFormat::Rgb8:  pfFlags = 0x40u; rgbBits = 24; rM = 0x000000FFu; gM = 0x0000FF00u; bM = 0x00FF0000u; break;
        case DdsFormat::Bgr8:  pfFlags = 0x40u; rgbBits = 24; rM = 0x00FF0000u; gM = 0x0000FF00u; bM = 0x000000FFu; break;
        }
    }
    auto v = MakeDdsHeader(w, h, mips, pfFlags, fourCc, rgbBits, rM, gM, bM, aM, dxgi);
    uint32_t lw = w, lh = h;
    for (uint32_t i = 0; i < mips; ++i) {
        const size_t n = DdsLevelSize(fmt, lw, lh);
        const size_t off = v.size();
        v.resize(off + n, static_cast<uint8_t>(0xA0u + i));
        v[off] = static_cast<uint8_t>(0x50u + i);
        v[off + n - 1] = static_cast<uint8_t>(0xE0u + i);
        lw = lw > 1u ? lw >> 1 : 1u;
        lh = lh > 1u ? lh >> 1 : 1u;
    }
    return v;
}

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
    // 4. DDS: DXT1 / DXT5 direct pass-through (legacy FourCC and DX10 SRGB/UNORM), mip-chain floor, non-PoT & mip-less fallback
    {
        DdsInfo info;
        DdsDirectPlan plan;
        // DXT1 64x64 full mip chain (7 levels: 64..1)
        const auto dxt1 = MakeDdsChain(64, 64, 7, DdsFormat::Dxt1, false);
        CHECK(ParseDds(dxt1.data(), dxt1.size(), info) == Status::Ok);
        CHECK(info.w == 64 && info.h == 64 && info.mipCount == 7 && info.format == DdsFormat::Dxt1 && info.dataOffset == 128);
        CHECK(PlanDdsDirect(info, 2048, plan) && !plan.isDxt5 && plan.baseLevel == 0 && plan.w == 64 && plan.h == 64 && plan.levels == 7);
        CHECK(plan.offset == 128 && plan.bytes == info.totalBytes && dxt1[plan.offset] == 0x50u);
        // DXT1 DX10 sRGB (72) stopping at 4x4 (5 levels: 64, 32, 16, 8, 4) -> matches Vita mipClamp, direct pass-through!
        const auto dxt1Clamp = MakeDdsChain(64, 64, 5, DdsFormat::Dxt1, true, 72);
        CHECK(ParseDds(dxt1Clamp.data(), dxt1Clamp.size(), info) == Status::Ok && info.format == DdsFormat::Dxt1 && info.dataOffset == 148);
        CHECK(PlanDdsDirect(info, 2048, plan) && plan.levels == 5 && plan.w == 64 && plan.h == 64);
        // Rectangular PoT 256x64 stopping at 16x4 (5 levels) -> direct pass-through; 4 levels (stopping at 32x8) -> fallback
        const auto rectOk = MakeDdsChain(256, 64, 5, DdsFormat::Dxt5, false);
        CHECK(ParseDds(rectOk.data(), rectOk.size(), info) == Status::Ok && PlanDdsDirect(info, 2048, plan) && plan.isDxt5 && plan.levels == 5);
        const auto rectShort = MakeDdsChain(256, 64, 4, DdsFormat::Dxt5, false);
        CHECK(ParseDds(rectShort.data(), rectShort.size(), info) == Status::Ok && !PlanDdsDirect(info, 2048, plan));
        // DXT5 DX10 sRGB (78) direct pass-through
        const auto dxt5 = MakeDdsChain(128, 128, 8, DdsFormat::Dxt5, true, 78);
        CHECK(ParseDds(dxt5.data(), dxt5.size(), info) == Status::Ok && info.format == DdsFormat::Dxt5);
        CHECK(PlanDdsDirect(info, 2048, plan) && plan.isDxt5 && plan.baseLevel == 0 && plan.w == 128 && plan.h == 128 && plan.levels == 8);
        // Mip-less > 4x4 -> fallback; 4x4 single-mip -> direct pass-through; non-PoT -> fallback
        const auto mipless = MakeDdsChain(64, 64, 1, DdsFormat::Dxt1);
        CHECK(ParseDds(mipless.data(), mipless.size(), info) == Status::Ok && !PlanDdsDirect(info, 2048, plan));
        const auto tiny4 = MakeDdsChain(4, 4, 1, DdsFormat::Dxt5);
        CHECK(ParseDds(tiny4.data(), tiny4.size(), info) == Status::Ok && PlanDdsDirect(info, 2048, plan) && plan.levels == 1 && plan.w == 4 && plan.h == 4);
        const auto npot = MakeDdsChain(100, 80, 7, DdsFormat::Dxt1);
        CHECK(ParseDds(npot.data(), npot.size(), info) == Status::Ok && !PlanDdsDirect(info, 2048, plan));
    }
    // 5. DDS: 4096x4096 DXT5 top-mip skip (zero decode/encode even on 4K Dolphin packs)
    {
        const auto dds4k = MakeDdsChain(4096, 4096, 13, DdsFormat::Dxt5, false);
        DdsInfo info;
        DdsDirectPlan plan;
        CHECK(ParseDds(dds4k.data(), dds4k.size(), info) == Status::Ok && info.w == 4096 && info.h == 4096 && info.mipCount == 13);
        // Skip level 0 (4096x4096 = 16 MiB) directly to level 1 (2048x2048)
        CHECK(PlanDdsDirect(info, 2048, plan) && plan.isDxt5 && plan.baseLevel == 1 && plan.w == 2048 && plan.h == 2048 && plan.levels == 12);
        CHECK(plan.offset == info.mips[1].offset && plan.bytes == info.totalBytes - info.mips[0].size);
        CHECK(dds4k[plan.offset] == 0x51u && dds4k[plan.offset + plan.bytes - 1] == static_cast<uint8_t>(0xE0u + 12));
        // Skip 2 top mips when maxDim == 1024
        CHECK(PlanDdsDirect(info, 1024, plan) && plan.baseLevel == 2 && plan.w == 1024 && plan.h == 1024 && plan.levels == 11);
        CHECK(dds4k[plan.offset] == 0x52u);
        std::printf("4096x4096 DXT5 DDS (%zu bytes) -> top-mip skip to %ux%u (%u levels, %zu bytes)\n",
                    dds4k.size(), plan.w, plan.h, plan.levels, plan.bytes);
        // Oversized 4096x4096 WITHOUT mipmaps -> PlanDdsDirect declines (falls back)
        const auto dds4kNoMips = MakeDdsChain(4096, 4096, 1, DdsFormat::Dxt1, false);
        CHECK(ParseDds(dds4kNoMips.data(), dds4kNoMips.size(), info) == Status::Ok && !PlanDdsDirect(info, 2048, plan));
    }
    // 6. DDS: DXT3 (BC2) parse + decode (explicit 4-bit alpha & 4-color interpolation even when c0 <= c1, plus non-PoT clamp)
    {
        auto dxt3 = MakeDdsChain(5, 3, 1, DdsFormat::Dxt3, true, 75); // BC2_UNORM_SRGB, 2x1 blocks = 32 bytes
        DdsInfo info;
        DdsDirectPlan plan;
        CHECK(ParseDds(dxt3.data(), dxt3.size(), info) == Status::Ok && info.format == DdsFormat::Dxt3 && info.mips[0].size == 32);
        CHECK(!PlanDdsDirect(info, 2048, plan)); // DXT3 always takes fallback path
        // Craft block (0,0) with c0 = 0x001F (pure blue: 0,0,255) < c1 = 0xF800 (pure red: 255,0,0)
        // BC2 must still use 4-color mode: e=0 -> (0,0,255), e=1 -> (255,0,0), e=2 -> (85,0,170), e=3 -> (170,0,85)
        uint8_t* b0 = dxt3.data() + info.mips[0].offset;
        for (int i = 0; i < 8; ++i) b0[i] = static_cast<uint8_t>((i * 2) | (((i * 2) + 1) << 4)); // alphas 0..15 across 16 texels
        b0[8] = 0x1F; b0[9] = 0x00;   // c0 = 0x001F
        b0[10] = 0x00; b0[11] = 0xF8; // c1 = 0xF800 (c0 < c1!)
        b0[12] = 0xE4; // row 0 indices: x=0->0, x=1->1, x=2->2, x=3->3 (11_10_01_00)
        b0[13] = 0x00; b0[14] = 0x55; b0[15] = 0xAA;
        // Block (1,0) solid white (0xFFFF), alpha 0xF at x=0 (px=4)
        uint8_t* b1 = b0 + 16;
        std::memset(b1, 0xFF, 16);
        std::vector<uint8_t> rgba(5 * 3 * 4, 0xCC);
        DecodeDxt3(b0, 5, 3, rgba.data());
        // Check row 0 pixels 0..4
        CHECK(rgba[0] == 0 && rgba[1] == 0 && rgba[2] == 255 && rgba[3] == 0);       // (0,0): c0, a4=0 -> 0
        CHECK(rgba[4] == 255 && rgba[5] == 0 && rgba[6] == 0 && rgba[7] == 17);      // (1,0): c1, a4=1 -> 17
        CHECK(rgba[8] == 85 && rgba[9] == 0 && rgba[10] == 170 && rgba[11] == 34);   // (2,0): 2/3 c0 + 1/3 c1, a4=2 -> 34
        CHECK(rgba[12] == 170 && rgba[13] == 0 && rgba[14] == 85 && rgba[15] == 51); // (3,0): 1/3 c0 + 2/3 c1, a4=3 -> 51
        CHECK(rgba[16] == 255 && rgba[17] == 255 && rgba[18] == 255 && rgba[19] == 255); // (4,0): block 1 white
        // Check (3,2) = texel index 11 in block 0 -> a4 = 11 -> 11*17 = 187, index = 1 (row 2 byte 0x55 -> all 1s -> c1 red)
        const uint8_t* p32 = &rgba[(2 * 5 + 3) * 4];
        CHECK(p32[0] == 255 && p32[1] == 0 && p32[2] == 0 && p32[3] == 187);
    }
    // 7. DDS: Uncompressed BGRA8 / RGBA8 / BGRX8 / RGBX8 / BGR8 / RGB8 (legacy DDPF_RGB + DX10)
    {
        auto bgra = MakeDdsChain(4, 2, 1, DdsFormat::Bgra8, false);
        DdsInfo info;
        DdsDirectPlan plan;
        CHECK(ParseDds(bgra.data(), bgra.size(), info) == Status::Ok && info.format == DdsFormat::Bgra8 && !PlanDdsDirect(info, 2048, plan));
        uint8_t* px = bgra.data() + info.mips[0].offset;
        // pixel 0 in BGRA: B=10, G=20, R=30, A=40
        px[0] = 10; px[1] = 20; px[2] = 30; px[3] = 40;
        // pixel 7 in BGRA: B=1, G=2, R=3, A=255
        px[28] = 1; px[29] = 2; px[30] = 3; px[31] = 255;
        std::vector<uint8_t> out(4 * 2 * 4, 0);
        CHECK(UnpackDdsRgba(info.format, px, info.w, info.h, out.data()));
        CHECK(out[0] == 30 && out[1] == 20 && out[2] == 10 && out[3] == 40);
        CHECK(out[28] == 3 && out[29] == 2 && out[30] == 1 && out[31] == 255);
        // DX10 BGRA8 sRGB (91) & RGBA8 (28/29) & legacy RGBX8 / BGRX8 / RGB8 / BGR8
        const auto bgraDx10 = MakeDdsChain(4, 4, 1, DdsFormat::Bgra8, true, 91);
        CHECK(ParseDds(bgraDx10.data(), bgraDx10.size(), info) == Status::Ok && info.format == DdsFormat::Bgra8);
        const auto rgbaDx10 = MakeDdsChain(4, 4, 1, DdsFormat::Rgba8, true, 29);
        CHECK(ParseDds(rgbaDx10.data(), rgbaDx10.size(), info) == Status::Ok && info.format == DdsFormat::Rgba8);
        auto bgrx = MakeDdsChain(2, 2, 1, DdsFormat::Bgrx8, false);
        CHECK(ParseDds(bgrx.data(), bgrx.size(), info) == Status::Ok && info.format == DdsFormat::Bgrx8);
        uint8_t* bpx = bgrx.data() + info.mips[0].offset;
        bpx[0] = 11; bpx[1] = 22; bpx[2] = 33; bpx[3] = 0;
        std::vector<uint8_t> out2(2 * 2 * 4, 0);
        CHECK(UnpackDdsRgba(info.format, bpx, 2, 2, out2.data()) && out2[0] == 33 && out2[1] == 22 && out2[2] == 11 && out2[3] == 255);
        auto bgr8 = MakeDdsChain(2, 1, 1, DdsFormat::Bgr8, false);
        CHECK(ParseDds(bgr8.data(), bgr8.size(), info) == Status::Ok && info.format == DdsFormat::Bgr8);
        uint8_t* b3 = bgr8.data() + info.mips[0].offset;
        b3[0] = 9; b3[1] = 8; b3[2] = 7;
        std::vector<uint8_t> out3(2 * 1 * 4, 0);
        CHECK(UnpackDdsRgba(info.format, b3, 2, 1, out3.data()) && out3[0] == 7 && out3[1] == 8 && out3[2] == 9 && out3[3] == 255);
        auto rgb8 = MakeDdsChain(2, 1, 1, DdsFormat::Rgb8, false);
        CHECK(ParseDds(rgb8.data(), rgb8.size(), info) == Status::Ok && info.format == DdsFormat::Rgb8);
        uint8_t* r3 = rgb8.data() + info.mips[0].offset;
        r3[0] = 5; r3[1] = 6; r3[2] = 7;
        CHECK(UnpackDdsRgba(info.format, r3, 2, 1, out3.data()) && out3[0] == 5 && out3[1] == 6 && out3[2] == 7 && out3[3] == 255);
    }
    // 8. DDS rejection tests: malformed, truncated, 0x0, >64MiB, cubemap, volume, array>1, BC7, unsupported FourCC
    {
        DdsInfo info;
        // Null / too short / bad magic
        CHECK(ParseDds(nullptr, 0, info) == Status::BadData);
        const uint8_t tiny[16] = {'D', 'D', 'S', ' '};
        CHECK(ParseDds(tiny, sizeof tiny, info) == Status::BadData);
        auto badMagic = MakeDdsChain(16, 16, 1, DdsFormat::Dxt1);
        badMagic[0] = 'X';
        CHECK(ParseDds(badMagic.data(), badMagic.size(), info) == Status::BadData);
        // Truncated by 1 byte
        auto trunc = MakeDdsChain(32, 32, 6, DdsFormat::Dxt5);
        CHECK(ParseDds(trunc.data(), trunc.size() - 1, info) == Status::BadData);
        // Truncated DX10 header (140 bytes instead of >= 148)
        auto dx10Trunc = MakeDdsChain(16, 16, 1, DdsFormat::Dxt1, true, 71);
        CHECK(ParseDds(dx10Trunc.data(), 140, info) == Status::BadData);
        // Wrong dwSize / pfSize
        auto badHdr = MakeDdsChain(16, 16, 1, DdsFormat::Dxt1);
        PutLe32(badHdr.data() + 4, 120u);
        CHECK(ParseDds(badHdr.data(), badHdr.size(), info) == Status::BadData);
        badHdr = MakeDdsChain(16, 16, 1, DdsFormat::Dxt1);
        PutLe32(badHdr.data() + 4 + 72, 28u);
        CHECK(ParseDds(badHdr.data(), badHdr.size(), info) == Status::BadData);
        // 0x0 and >16384 dimensions, >64 MiB size
        auto z = MakeDdsHeader(0, 64, 1, 0x4u, Fcc("DXT1"));
        CHECK(ParseDds(z.data(), z.size(), info) == Status::BadData);
        auto hugeDim = MakeDdsHeader(32768, 64, 1, 0x4u, Fcc("DXT1"));
        CHECK(ParseDds(hugeDim.data(), hugeDim.size(), info) == Status::TooBig);
        auto validHdr = MakeDdsChain(16, 16, 1, DdsFormat::Dxt1);
        CHECK(ParseDds(validHdr.data(), kMaxDdsFileBytes + 1u, info) == Status::TooBig);
        // Bogus mip count (overflow / > maxLevels)
        auto badMips = MakeDdsChain(16, 16, 1, DdsFormat::Dxt1);
        PutLe32(badMips.data() + 4 + 4, 0x20000u);
        PutLe32(badMips.data() + 4 + 24, 99u);
        CHECK(ParseDds(badMips.data(), badMips.size(), info) == Status::BadData);
        // Legacy cubemap & volume texture
        auto cube = MakeDdsHeader(16, 16, 1, 0x4u, Fcc("DXT1"), 0, 0, 0, 0, 0, 0, 3, 0, 1, 0xFE00u, 0);
        cube.resize(cube.size() + 128 * 6, 0);
        CHECK(ParseDds(cube.data(), cube.size(), info) == Status::Unsupported);
        auto vol = MakeDdsHeader(16, 16, 1, 0x4u, Fcc("DXT1"), 0, 0, 0, 0, 0, 0, 3, 0, 1, 0x200000u, 4);
        vol.resize(vol.size() + 512, 0);
        CHECK(ParseDds(vol.data(), vol.size(), info) == Status::Unsupported);
        // DX10 cubemap, 3D volume, arraySize > 1, arraySize == 0
        auto dx10Cube = MakeDdsHeader(16, 16, 1, 0x4u, Fcc("DX10"), 0, 0, 0, 0, 0, 71, 3, 0x4u, 1);
        dx10Cube.resize(dx10Cube.size() + 1024, 0);
        CHECK(ParseDds(dx10Cube.data(), dx10Cube.size(), info) == Status::Unsupported);
        auto dx10Vol = MakeDdsHeader(16, 16, 1, 0x4u, Fcc("DX10"), 0, 0, 0, 0, 0, 71, 4, 0, 1);
        dx10Vol.resize(dx10Vol.size() + 1024, 0);
        CHECK(ParseDds(dx10Vol.data(), dx10Vol.size(), info) == Status::Unsupported);
        auto dx10Arr = MakeDdsHeader(16, 16, 1, 0x4u, Fcc("DX10"), 0, 0, 0, 0, 0, 71, 3, 0, 2);
        dx10Arr.resize(dx10Arr.size() + 1024, 0);
        CHECK(ParseDds(dx10Arr.data(), dx10Arr.size(), info) == Status::Unsupported);
        auto dx10Arr0 = MakeDdsHeader(16, 16, 1, 0x4u, Fcc("DX10"), 0, 0, 0, 0, 0, 71, 3, 0, 0);
        dx10Arr0.resize(dx10Arr0.size() + 1024, 0);
        CHECK(ParseDds(dx10Arr0.data(), dx10Arr0.size(), info) == Status::BadData);
        // BC7 (DXGI 98 / 99) and unsupported FourCC ("ATI2")
        auto bc7 = MakeDdsHeader(16, 16, 1, 0x4u, Fcc("DX10"), 0, 0, 0, 0, 0, 98, 3, 0, 1);
        bc7.resize(bc7.size() + 256, 0);
        CHECK(ParseDds(bc7.data(), bc7.size(), info) == Status::Unsupported);
        auto bc7s = MakeDdsHeader(16, 16, 1, 0x4u, Fcc("DX10"), 0, 0, 0, 0, 0, 99, 3, 0, 1);
        bc7s.resize(bc7s.size() + 256, 0);
        CHECK(ParseDds(bc7s.data(), bc7s.size(), info) == Status::Unsupported);
        auto ati2 = MakeDdsHeader(16, 16, 1, 0x4u, Fcc("ATI2"));
        ati2.resize(ati2.size() + 256, 0);
        CHECK(ParseDds(ati2.data(), ati2.size(), info) == Status::Unsupported);
    }
    // 9. DDS adversarial edge cases: ParseDdsHeader header-only, requireFullChain, dwMipMapCount=0/0xFFFFFFFF,
    //    garbage dwDepth without DDSD_DEPTH, 16384 dims, tall 64x256, 4096x4, maxDim<4, DX10 alphaMode 2 & 3, Dxt1HasTransparentIndex
    {
        DdsInfo info;
        DdsDirectPlan plan;
        // Header-only ParseDdsHeader (128 bytes) for a 4096x4096 DXT5 13-mip file without allocating the 21 MiB body
        const auto hdr4k = MakeDdsHeader(4096, 4096, 13, 0x4u, Fcc("DXT5"));
        const uint64_t expected4kSize = 128ull + 22369648ull;
        CHECK(ParseDdsHeader(hdr4k.data(), hdr4k.size(), expected4kSize, info) == Status::Ok);
        CHECK(info.w == 4096 && info.h == 4096 && info.mipCount == 13 && info.mips[1].offset == 128u + 16777216u);
        CHECK(PlanDdsDirect(info, 2048, plan, false) && plan.baseLevel == 1 && plan.w == 2048 && plan.levels == 12);
        CHECK(PlanDdsDirect(info, 2048, plan, true) && plan.baseLevel == 1 && plan.w == 2048 && plan.levels == 12);
        CHECK(ParseDdsHeader(hdr4k.data(), hdr4k.size(), expected4kSize - 1u, info) == Status::BadData);

        // requireFullChain = true vs false: 64x64 stopping at 4x4 (5 levels) vs full 7 levels (to 1x1)
        const auto dxt1Clamp = MakeDdsChain(64, 64, 5, DdsFormat::Dxt1, false);
        CHECK(ParseDds(dxt1Clamp.data(), dxt1Clamp.size(), info) == Status::Ok);
        CHECK(PlanDdsDirect(info, 2048, plan, false) == true);
        CHECK(PlanDdsDirect(info, 2048, plan, true) == false);
        const auto dxt1Full = MakeDdsChain(64, 64, 7, DdsFormat::Dxt1, false);
        CHECK(ParseDds(dxt1Full.data(), dxt1Full.size(), info) == Status::Ok);
        CHECK(PlanDdsDirect(info, 2048, plan, true) == true);
        const auto tiny4 = MakeDdsChain(4, 4, 1, DdsFormat::Dxt1, false);
        CHECK(ParseDds(tiny4.data(), tiny4.size(), info) == Status::Ok);
        CHECK(PlanDdsDirect(info, 2048, plan, false) == true && PlanDdsDirect(info, 2048, plan, true) == false);

        // Tall rectangular 64x256 (5 mips: 64x256..4x16) -> direct when !requireFullChain, fallback when requireFullChain
        const auto tall = MakeDdsChain(64, 256, 5, DdsFormat::Dxt5, false);
        CHECK(ParseDds(tall.data(), tall.size(), info) == Status::Ok);
        CHECK(PlanDdsDirect(info, 2048, plan, false) == true && plan.w == 64 && plan.h == 256 && plan.levels == 5);
        CHECK(PlanDdsDirect(info, 2048, plan, true) == false);

        // 4096x4 with maxDim=2048: skipping mip 0 lands on 2048x2 (h < 4) -> PlanDdsDirect must decline
        const auto thin4k = MakeDdsHeader(4096, 4, 13, 0x4u, Fcc("DXT1"));
        CHECK(ParseDdsHeader(thin4k.data(), thin4k.size(), 128ull + 65536ull, info) == Status::Ok);
        CHECK(!PlanDdsDirect(info, 2048, plan, false));
        CHECK(!PlanDdsDirect(info, 2, plan, false)); // maxDim < 4 rejected

        // 16384x16384 (DXT1 level 0 = 128 MiB > 64 MiB -> TooBig; 16384x4096 = 32 MiB -> Ok header-only)
        const auto h16k = MakeDdsHeader(16384, 16384, 1, 0x4u, Fcc("DXT1"));
        CHECK(ParseDdsHeader(h16k.data(), h16k.size(), 128ull + (128ull << 20), info) == Status::TooBig);
        CHECK(ParseDdsHeader(h16k.data(), h16k.size(), 128ull + (32ull << 20), info) == Status::BadData);
        const auto h16x4 = MakeDdsHeader(16384, 4096, 1, 0x4u, Fcc("DXT1"));
        CHECK(ParseDdsHeader(h16x4.data(), h16x4.size(), 128ull + (32ull << 20), info) == Status::Ok && info.w == 16384 && info.h == 4096);

        // dwMipMapCount == 0xFFFFFFFF -> BadData; dwMipMapCount == 0 with DDSD_MIPMAPCOUNT -> treated as 1 mip
        auto maxMip = MakeDdsChain(16, 16, 1, DdsFormat::Dxt1);
        PutLe32(maxMip.data() + 4 + 4, 0x21007u);
        PutLe32(maxMip.data() + 4 + 24, 0xFFFFFFFFu);
        CHECK(ParseDds(maxMip.data(), maxMip.size(), info) == Status::BadData);
        PutLe32(maxMip.data() + 4 + 24, 0u);
        CHECK(ParseDds(maxMip.data(), maxMip.size(), info) == Status::Ok && info.mipCount == 1);

        // Garbage dwDepth without DDSD_DEPTH is ignored; with DDSD_DEPTH it is rejected as volume texture
        auto garbDepth = MakeDdsChain(16, 16, 1, DdsFormat::Dxt1);
        PutLe32(garbDepth.data() + 4 + 20, 4u); // dwDepth=4, DDSD_DEPTH NOT set
        CHECK(ParseDds(garbDepth.data(), garbDepth.size(), info) == Status::Ok);
        PutLe32(garbDepth.data() + 4 + 4, 0x801007u); // set DDSD_DEPTH
        CHECK(ParseDds(garbDepth.data(), garbDepth.size(), info) == Status::Unsupported);

        // DX10 alphaMode == 2 (premultiplied) rejected; alphaMode == 3 (opaque) parsed + Dxt1HasTransparentIndex check
        auto pm = MakeDdsHeader(16, 16, 1, 0x4u, Fcc("DX10"), 0, 0, 0, 0, 0, 77, 3, 0, 1, 0, 0, 2u);
        pm.resize(pm.size() + 256, 0);
        CHECK(ParseDds(pm.data(), pm.size(), info) == Status::Unsupported);
        auto opq = MakeDdsHeader(16, 16, 1, 0x4u, Fcc("DX10"), 0, 0, 0, 0, 0, 71, 3, 0, 1, 0, 0, 3u);
        opq.resize(opq.size() + 128, 0);
        CHECK(ParseDds(opq.data(), opq.size(), info) == Status::Ok && info.alphaMode == 3u);

        // Dxt1HasTransparentIndex: c0 > c1 with index 3 -> false; c0 <= c1 without index 3 -> false; c0 <= c1 with index 3 -> true
        uint8_t blk4[8] = {0xFF, 0xFF, 0x00, 0x00, 0xFF, 0xFF, 0xFF, 0xFF}; // c0 > c1
        CHECK(!Dxt1HasTransparentIndex(blk4, sizeof blk4));
        uint8_t blk3NoTrans[8] = {0x00, 0x00, 0xFF, 0xFF, 0xAA, 0x55, 0x00, 0xAA}; // c0 < c1, indices only 0,1,2
        CHECK(!Dxt1HasTransparentIndex(blk3NoTrans, sizeof blk3NoTrans));
        uint8_t blk3Trans[8] = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0C, 0x00}; // c0 == c1, one texel index 3 (bits 2..3 = 11)
        CHECK(Dxt1HasTransparentIndex(blk3Trans, sizeof blk3Trans));

        // Null/zero/overflow safety in DecodeDxt3 & UnpackDdsRgba
        DecodeDxt3(nullptr, 4, 4, nullptr);
        uint8_t dummy[16] = {};
        DecodeDxt3(dummy, 0, 4, dummy);
        DecodeDxt3(dummy, UINT32_MAX, 4, dummy);
        CHECK(!UnpackDdsRgba(DdsFormat::Rgba8, nullptr, 4, 4, dummy));
        CHECK(!UnpackDdsRgba(DdsFormat::Rgba8, dummy, 0, 4, dummy));
    }
    std::printf(fails ? "hdtex_img_test: %d FAILED\n" : "hdtex_img_test: all passed\n", fails);
    return fails ? 1 : 0;
}
