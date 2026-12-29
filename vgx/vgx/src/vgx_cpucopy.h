// readback1: the GX texture encoder for EFB copies that the CPU reads (port_gx_cpu_copy). The back end's copy texture holds the
// copy's values as RGBA8 (the copy matrix already applied: intensity formats carry the luma in R, alpha-less EFBs read 1); this packs
// them into the guest buffer in the GX tiled layout, big-endian, as the console's copy engine writes them. Pure functions (no GL),
// tests: tests/vgx_cpucopy_test.cpp (host).
//
// Layout (GX): a texture is a grid of tiles in row-major order, each tile 32 bytes (RGBA8: 64 bytes in two 32-byte halves, AR then GB):
//   I4              8x8 texels, 4 bit, high nibble first
//   I8, IA4         8x4 texels, 1 byte
//   IA8, RGB565, RGB5A3  4x4 texels, 2 bytes, big-endian
//   RGBA8           4x4 texels, 64 bytes: 16 x (A,R) then 16 x (G,B)
// The image is padded to whole tiles; the padding repeats the last row/column (what the console's copy leaves is unspecified).
#pragma once
#include <cstddef>
#include <cstdint>

namespace vgx {
namespace cpucopy {

struct Fmt { int tw, th, bytesPerTile; };

// GXCopyTexFmt numbering as QueueCopyTex gets it (g.texCopyFmt). false: a format that cannot be encoded here.
inline bool FmtInfo(uint32_t fmt, Fmt& f) {
    switch (fmt) {
    case 0x00: f = {8, 8, 32}; return true;                               // I4
    case 0x01: case 0x02: f = {8, 4, 32}; return true;                    // I8, IA4
    case 0x03: case 0x04: case 0x05: f = {4, 4, 32}; return true;         // IA8, RGB565, RGB5A3
    case 0x06: f = {4, 4, 64}; return true;                               // RGBA8
    case 0x27: case 0x28: case 0x29: case 0x2A: f = {8, 4, 32}; return true; // A8, R8, G8, B8 (8 bit, one channel)
    case 0x2B: case 0x2C: f = {4, 4, 32}; return true;                    // RG8, GB8 (two channels, 16 bit)
    default: return false;
    }
}

inline size_t BufferSize(uint32_t fmt, int w, int h) {
    Fmt f;
    if (!FmtInfo(fmt, f)) return 0;
    return static_cast<size_t>((w + f.tw - 1) / f.tw) * static_cast<size_t>((h + f.th - 1) / f.th) * static_cast<size_t>(f.bytesPerTile);
}

// rgba: srcW x srcH, RGBA8, row 0 first when flipY is false (else the last row is the picture's top). Nearest-texel sampling at texel
// centres from the (possibly render-scaled) source to the guest's dstW x dstH.
inline bool Encode(uint32_t fmt, const uint8_t* rgba, int srcW, int srcH, int dstW, int dstH, bool flipY, uint8_t* out) {
    Fmt f;
    if (!FmtInfo(fmt, f) || srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0) return false;
    const int tilesX = (dstW + f.tw - 1) / f.tw, tilesY = (dstH + f.th - 1) / f.th;
    // One to one (all of m505's photos): the sampling below is the texel itself. Two 64-bit divisions a texel are library calls on the Vita's CPU:
    // they were most of the 3.9 ms that reading back one 80x68 photo took.
    const bool oneToOne = srcW == dstW && srcH == dstH;
    auto px = [&](int x, int y) -> const uint8_t* {
        if (x >= dstW) x = dstW - 1;
        if (y >= dstH) y = dstH - 1;
        if (oneToOne) return rgba + (static_cast<size_t>(flipY ? srcH - 1 - y : y) * srcW + x) * 4;
        int sx = static_cast<int>((static_cast<int64_t>(2 * x + 1) * srcW) / (2 * dstW));
        int sy = static_cast<int>((static_cast<int64_t>(2 * y + 1) * srcH) / (2 * dstH));
        if (sx >= srcW) sx = srcW - 1;
        if (sy >= srcH) sy = srcH - 1;
        if (flipY) sy = srcH - 1 - sy;
        return rgba + (static_cast<size_t>(sy) * srcW + sx) * 4;
    };
    uint8_t* o = out;
    for (int ty = 0; ty < tilesY; ++ty)
        for (int tx = 0; tx < tilesX; ++tx) {
            const int x0 = tx * f.tw, y0 = ty * f.th;
            if (fmt == 0x06) { // RGBA8: AR half, then GB half
                for (int y = 0; y < 4; ++y)
                    for (int x = 0; x < 4; ++x) { const uint8_t* p = px(x0 + x, y0 + y); o[(y * 4 + x) * 2] = p[3]; o[(y * 4 + x) * 2 + 1] = p[0]; o[32 + (y * 4 + x) * 2] = p[1]; o[32 + (y * 4 + x) * 2 + 1] = p[2]; }
                o += 64;
                continue;
            }
            for (int y = 0; y < f.th; ++y)
                for (int x = 0; x < f.tw; ++x) {
                    const uint8_t* p = px(x0 + x, y0 + y);
                    const uint32_t r = p[0], g = p[1], b = p[2], a = p[3];
                    switch (fmt) {
                    case 0x00: { // I4 (the copy's luma is in R)
                        const int i = y * 8 + x;
                        const uint8_t v = static_cast<uint8_t>(r >> 4);
                        if (i & 1) o[i >> 1] = static_cast<uint8_t>((o[i >> 1] & 0xF0) | v); else o[i >> 1] = static_cast<uint8_t>(v << 4);
                        break;
                    }
                    case 0x01: o[y * 8 + x] = static_cast<uint8_t>(r); break;
                    case 0x02: o[y * 8 + x] = static_cast<uint8_t>(((a >> 4) << 4) | (r >> 4)); break;
                    case 0x03: o[(y * 4 + x) * 2] = static_cast<uint8_t>(a); o[(y * 4 + x) * 2 + 1] = static_cast<uint8_t>(r); break;
                    case 0x04: {
                        const uint32_t v = ((r >> 3) << 11) | ((g >> 2) << 5) | (b >> 3);
                        o[(y * 4 + x) * 2] = static_cast<uint8_t>(v >> 8); o[(y * 4 + x) * 2 + 1] = static_cast<uint8_t>(v);
                        break;
                    }
                    case 0x05: {
                        uint32_t v;
                        if (a >= 0xE0) v = 0x8000u | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3); // opaque: 1 RRRRR GGGGG BBBBB
                        else v = ((a >> 5) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4);    // 0 AAA RRRR GGGG BBBB
                        o[(y * 4 + x) * 2] = static_cast<uint8_t>(v >> 8); o[(y * 4 + x) * 2 + 1] = static_cast<uint8_t>(v);
                        break;
                    }
                    case 0x27: o[y * 8 + x] = static_cast<uint8_t>(a); break; // (the copy matrix put the channel in all four: R is as good)
                    case 0x28: case 0x29: case 0x2A: o[y * 8 + x] = static_cast<uint8_t>(r); break;
                    case 0x2B: case 0x2C: o[(y * 4 + x) * 2] = static_cast<uint8_t>(a); o[(y * 4 + x) * 2 + 1] = static_cast<uint8_t>(r); break; // (as IA8: QueueCopyTex puts the pair in A and RGB)
                    }
                }
            o += f.bytesPerTile;
        }
    return true;
}

} // namespace cpucopy
} // namespace vgx
