// Unit test of vgx_hdtex_names.h (name parsing, wildcards, _arb, _mipN, Dolphin's used-range palette hash). Build alone:
//   g++ -std=c++20 -I<vgx/vgx/src> -I<vgx/vgx/third_party> hdtex_names_test.cpp -o hdtex_names_test && ./hdtex_names_test
#include "vgx_hdtex_names.h"
#include <algorithm>
#include <cstdio>
#include <vector>
using namespace vgx::hdtex::names;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL line %d: %s\n", __LINE__, #c); ++fails; } } while (0)
int main() {
    Name n;
    CHECK(Parse("tex1_64x32_0123456789abcdef_14.png", n) && n.w == 64 && n.h == 32 && n.hash == 0x0123456789abcdefull && n.fmt == 14 && !n.mips && !n.wild && !n.tlut && n.isDds == 0);
    CHECK(Parse("tex1_64x32_0123456789abcdef_14.PNG", n) && n.isDds == 0);
    CHECK(Parse("tex1_64x32_m_0123456789abcdef_14.png", n) && n.mips == 1 && n.isDds == 0);
    CHECK(Parse("tex1_128x128_00000000000000aa_00000000000000bb_9.png", n) && n.hash == 0xaa && n.tlut == 0xbb && n.fmt == 9 && !n.wild && n.isDds == 0);
    CHECK(Parse("tex1_64x32_0123456789abcdef_$_14.png", n) && n.wild == 1 && n.hash == 0x0123456789abcdefull && n.tlut == 0);          // palette wildcard
    CHECK(Parse("tex1_64x32_$_00000000000000bb_9.png", n) && n.wild == 2 && n.hash == 0 && n.tlut == 0xbb && n.fmt == 9);            // texture wildcard
    CHECK(Parse("tex1_64x64_$_14.png", n) && n.wild == 2 && n.hash == 0 && n.tlut == 0 && n.fmt == 14);                              // every 64x64 CMPR
    CHECK(Parse("tex1_64x32_m_$_14.png", n) && n.wild == 2 && n.mips == 1);
    CHECK(Parse("tex1_64x32_0123456789abcdef_14_arb.png", n) && n.fmt == 14 && !n.wild && n.isDds == 0);                              // _arb dropped
    CHECK(Parse("tex1_64x32_0123456789abcdef_14_ARB.png", n) == false);                                                               // (only the lowercase marker)
    CHECK(Parse("tex1_64x32_0123456789abcdef_14_mip1.png", n) == false && IsMipFile("tex1_64x32_0123456789abcdef_14_mip1.png"));      // a mip level, not a texture
    CHECK(IsMipFile("tex1_64x32_0123456789abcdef_14_arb_mip12.png") && !IsMipFile("tex1_64x32_0123456789abcdef_14.png"));
    CHECK(Parse("tex1_64x32_0123456789ABCDEF_14.png", n) == false);                                                                   // uppercase hex does not match in Dolphin
    CHECK(Parse("TEX1_64x32_0123456789abcdef_14.png", n) == false);
    CHECK(Parse("tex1_64x32_0123456789abcdef_7.png", n) == false && Parse("tex1_64x32_0123456789abcdef_15.png", n) == false);
    // Direct .dds support (case-insensitive extension, wildcards, _m, _arb, _mipN)
    CHECK(Parse("tex1_64x32_0123456789abcdef_14.dds", n) && n.w == 64 && n.h == 32 && n.hash == 0x0123456789abcdefull && n.fmt == 14 && !n.mips && !n.wild && !n.tlut && n.isDds == 1);
    CHECK(Parse("tex1_64x32_0123456789abcdef_14.DDS", n) && n.isDds == 1);
    CHECK(Parse("tex1_64x32_0123456789abcdef_14.DdS", n) && n.isDds == 1);
    CHECK(Parse("tex1_128x128_m_00000000000000aa_00000000000000bb_9_arb.DDS", n) && n.w == 128 && n.h == 128 && n.mips == 1 && n.hash == 0xaa && n.tlut == 0xbb && n.fmt == 9 && n.isDds == 1);
    CHECK(Parse("tex1_64x32_0123456789abcdef_$_14.dds", n) && n.wild == 1 && n.isDds == 1);
    CHECK(Parse("tex1_64x32_$_00000000000000bb_9.dds", n) && n.wild == 2 && n.tlut == 0xbb && n.isDds == 1);
    CHECK(Parse("tex1_64x32_0123456789abcdef_14_mip1.dds", n) == false && IsMipFile("tex1_64x32_0123456789abcdef_14_mip1.dds"));
    CHECK(IsMipFile("tex1_64x32_0123456789abcdef_14_arb_mip12.DDS") && !IsMipFile("tex1_64x32_0123456789abcdef_14.dds"));
    CHECK(!IsMipFile("tex1_64x32_0123456789abcdef_14_mip1.txt") && !IsMipFile("tex1_64x32_0123456789abcdef_14_mip.dds"));
    CHECK(Parse("tex1_64x32_0123456789abcdef_14.jpg", n) == false && Parse("readme.txt", n) == false && Parse("tex1_oops.png", n) == false && Parse("tex1_oops.dds", n) == false);
    // .dds-over-.png precedence for the same key (regardless of directory scan order)
    {
        Name png1, dds1, png2, dds2, pngOnly;
        CHECK(Parse("tex1_64x64_0000000000000001_14.png", png1));
        CHECK(Parse("tex1_64x64_0000000000000001_14.dds", dds1));
        CHECK(Parse("tex1_64x64_0000000000000002_14.dds", dds2));
        CHECK(Parse("tex1_64x64_0000000000000002_14.png", png2));
        CHECK(Parse("tex1_64x64_0000000000000003_14.png", pngOnly));
        CHECK(SameKey(png1, dds1) && SortLess(dds1, png1) && !SortLess(png1, dds1));
        std::vector<Name> recs = {png1, dds1, dds2, png2, pngOnly};
        std::sort(recs.begin(), recs.end(), SortLess);
        recs.erase(std::unique(recs.begin(), recs.end(), SameKey), recs.end());
        CHECK(recs.size() == 3);
        CHECK(recs[0].hash == 1 && recs[0].isDds == 1);
        CHECK(recs[1].hash == 2 && recs[1].isDds == 1);
        CHECK(recs[2].hash == 3 && recs[2].isDds == 0);
    }
    // palette hash: only the used index range counts
    uint8_t tlut[512];
    for (int i = 0; i < 512; ++i) tlut[i] = static_cast<uint8_t>(i * 7 + 3);
    // C4: indices 3..9 used (padding included), 8x8 block = 32 bytes
    uint8_t c4[32];
    for (int i = 0; i < 32; ++i) c4[i] = static_cast<uint8_t>(((3 + (i % 7)) << 4) | (3 + ((i + 3) % 7)));
    c4[0] = 0x39; // has 3 and 9
    uint32_t mn, mx;
    IndexRange(8, c4, 32, mn, mx);
    CHECK(mn == 3 && mx == 9);
    const uint64_t h1 = PaletteHash(8, c4, 32, tlut, 32);
    uint8_t tlut2[512];
    std::memcpy(tlut2, tlut, sizeof tlut);
    for (int i = 0; i < 6; ++i) tlut2[i] ^= 0xFF;                // entries 0..2: unused
    for (int i = 20; i < 32; ++i) tlut2[i] ^= 0xFF;              // entries 10..15: unused
    CHECK(PaletteHash(8, c4, 32, tlut2, 32) == h1);              // changing unused entries keeps the hash (and so the pack file name)
    tlut2[2 * 5] ^= 1;                                           // entry 5: used
    CHECK(PaletteHash(8, c4, 32, tlut2, 32) != h1);
    CHECK(h1 == XXH64(tlut + 6, 14, 0));                         // the recipe itself: offset 2*min, length 2*(max+1-min)
    // C8: indices 10..200
    uint8_t c8[64];
    for (int i = 0; i < 64; ++i) c8[i] = static_cast<uint8_t>(10 + (i * 3) % 191);
    c8[1] = 200; c8[2] = 10;
    IndexRange(9, c8, 64, mn, mx);
    CHECK(mn == 10 && mx == 200);
    CHECK(PaletteHash(9, c8, 64, tlut, 512) == XXH64(tlut + 20, 2 * 191, 0));
    // a TLUT shorter than the used range: the missing entries read as zero
    const uint64_t hs = PaletteHash(9, c8, 64, tlut, 100);
    uint8_t padded[512] = {};
    std::memcpy(padded, tlut, 100);
    CHECK(hs == XXH64(padded + 20, 2 * 191, 0));
    // C14X2 quirk: (byte0 & 0x3f) << 8
    uint8_t c14[8] = {0x01, 0x00, 0x3F, 0xFF, 0x02, 0x00, 0xC1, 0x00};
    IndexRange(10, c14, 8, mn, mx);
    CHECK(mn == 0x100 && mx == 0x3F00);
    // name builder round trip
    const std::string s = Make(64, 32, true, 0x1234, 0x5678, true, 9) + ".png";
    CHECK(Parse(s.c_str(), n) && n.hash == 0x1234 && n.tlut == 0x5678 && n.mips && n.fmt == 9 && n.w == 64 && n.h == 32);
    std::printf(fails ? "hdtex_names_test: %d FAILED\n" : "hdtex_names_test: all passed\n", fails);
    return fails != 0;
}
