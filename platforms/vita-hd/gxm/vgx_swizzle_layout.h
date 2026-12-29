// gxm23: the memory plan of a texture uploaded SWIZZLED (GXV_TEX_SWIZZLE; vgx_host_galaxy_vita.cpp vgxvita_uploadSwizzled).
// Header-only and free of sceGxm so that tests/vgx_swizzle_layout.cpp can check it on the host.
//
// The texels are first laid out exactly as vitaGL lays out a linear texture and its generated levels (utils/gpu_utils.c:
// gpu_alloc_texture's rows of VGL_ALIGN(w, 8) texels, gpu_alloc_mipmaps' level offsets MAX(w, 8) * h * bpp and its chain of
// log2(min(w, h)) levels, made by sceGxmTransferDownscale from each level to the next with those strides), so the levels the GPU makes
// are the ones vitaGL would make. Each level is then copied by the transfer unit, bits unchanged (RAW16 / RAW32), into a swizzled
// chain: level l is (w >> l) x (h >> l) texels, packed one after the other with no padding (the layout sceGxm samples for
// SCE_GXM_TEXTURE_SWIZZLED with a mip count: Vita3K renderer/src/texture/cache.cpp, mip_size = layout w * h * bpp for swizzled types).
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#if defined(__ARM_NEON)
#include <arm_neon.h>
#endif

namespace vgx {
namespace swz {

constexpr unsigned kMaxLevels = 11; // 1024 -> 1

inline bool IsPow2(uint32_t v) { return v != 0 && (v & (v - 1u)) == 0; }
inline uint32_t Log2(uint32_t v) { uint32_t r = 0; while (v > 1u) { v >>= 1; ++r; } return r; }
inline uint32_t Align8(uint32_t v) { return (v + 7u) & ~7u; }

struct Plan {
    unsigned levels = 0;                 // 0: not eligible (the caller keeps vitaGL's linear upload)
    uint32_t w[kMaxLevels] = {}, h[kMaxLevels] = {};
    uint32_t linOff[kMaxLevels] = {};    // byte offset of level l in the linear chain (vitaGL's)
    uint32_t linStride[kMaxLevels] = {}; // its row stride in bytes: VGL_ALIGN(w, 8) * bpp
    uint32_t swzOff[kMaxLevels] = {};    // byte offset of level l in the swizzled chain
    uint32_t linBytes = 0, swzBytes = 0;
};

// width x height (powers of two, 8..1024 each), bpp 1 (single-level TF_I8 CPU swizzle), 2, or 4, genMips: the chain vitaGL's glGenerateMipmap makes.
inline Plan MakePlan(uint32_t width, uint32_t height, uint32_t bpp, bool genMips) {
    Plan p;
    if (!IsPow2(width) || !IsPow2(height) || width < 8 || height < 8 || width > 1024 || height > 1024 || (bpp != 1 && bpp != 2 && bpp != 4)) return p;
    if (bpp == 1 && genMips) return p; // TF_I8 is single-level only (no U8 transfer downscale)
    // gpu_alloc_mipmaps(-1): `while (w > 1 && h > 1) { jumps[mips] = MAX(w, 8) * h * bpp; w /= 2; h /= 2; mips++; }` -> mip_count = mips
    const unsigned n = genMips ? Log2(width < height ? width : height) : 1u;
    if (n == 0 || n > kMaxLevels) return p;
    uint32_t lo = 0, so = 0;
    for (unsigned l = 0; l < n; ++l) {
        const uint32_t w = width >> l, h = height >> l;
        p.w[l] = w;
        p.h[l] = h;
        p.linOff[l] = lo;
        p.linStride[l] = Align8(w) * bpp;
        p.swzOff[l] = so;
        lo += (w > 8u ? w : 8u) * h * bpp;
        so += w * h * bpp;
    }
    p.levels = n;
    p.linBytes = lo;
    p.swzBytes = so;
    return p;
}

inline uint32_t Part1By1(uint32_t v) {
    v &= 0x0000FFFFu;
    v = (v | (v << 8)) & 0x00FF00FFu;
    v = (v | (v << 4)) & 0x0F0F0F0Fu;
    v = (v | (v << 2)) & 0x33333333u;
    v = (v | (v << 1)) & 0x55555555u;
    return v;
}

// Texel index (times bpp: the byte offset) of texel (x, y) inside a swizzled level of w x h texels (powers of two): Morton order over the min(w, h) square, the
// squares of a non-square level following each other along its longer side (Vita3K renderer/src/texture/format.cpp,
// swizzled_texture_to_linear_texture, the inverse).
inline uint32_t SwizzledIndex(uint32_t x, uint32_t y, uint32_t w, uint32_t h) {
    const uint32_t m = w < h ? w : h;
    const uint32_t k = Log2(m);
    const uint32_t code = Part1By1(y & (m - 1u)) | (Part1By1(x & (m - 1u)) << 1); // (y on the even bits, x on the odd ones)
    const uint32_t upper = (w >= h ? x : y) >> k;
    return code | (upper << (2u * k));
}

// The swizzle loops read four rows at once. The texels were decoded on another core and are mostly not in this core's cache: ask for the lines ahead in each row
// (in the next four rows when a row is short). One call per 32 bytes of a row.
inline size_t RowsAhead(size_t rowBytes) { return rowBytes >= 256u ? 128u : rowBytes * 4u; }
inline void PrefetchRows(const void* r0, const void* r1, const void* r2, const void* r3, size_t ahead) {
    __builtin_prefetch(static_cast<const char*>(r0) + ahead); __builtin_prefetch(static_cast<const char*>(r1) + ahead);
    __builtin_prefetch(static_cast<const char*>(r2) + ahead); __builtin_prefetch(static_cast<const char*>(r3) + ahead);
}

// CPU Morton swizzle for 1-byte U8_RRRR (TF_I8, single level, powers of two 8..1024).
// libSceGxm has no 8-bit transfer-unit copy format (RAW16 minimum), and SGX543 requires
// SCE_GXM_TEXTURE_SWIZZLED for MIRROR wrap (e.g. BlackHole.bdl IntTex_QuarterHalo 64x64 I8).
// Processes 2x2 texel blocks (4 contiguous Morton bytes: (x,y), (x,y+1), (x+1,y), (x+1,y+1))
// into cached RAM (`dst`) before sequential VRAM copy (~4x faster than per-texel stores).
inline void SwizzleU8(const uint8_t* src, uint8_t* dst, uint32_t w, uint32_t h) {
    if (!IsPow2(w) || !IsPow2(h) || w > 1024u || h > 1024u) return;
    if (w == 1u || h == 1u) { std::memcpy(dst, src, static_cast<size_t>(w) * h); return; }
    const uint32_t m = w < h ? w : h;
    const uint32_t k = Log2(m);
    const uint32_t mask = m - 1u;
    const uint32_t shift = 2u * k;
#if defined(__ARM_NEON)
    if (w >= 8u && h >= 4u) {
        const uint32_t qw = w >> 2;
        const size_t ahead = RowsAhead(w); (void)ahead;
        uint32_t xLut4[256];
        for (uint32_t xi = 0; xi < qw; ++xi) {
            const uint32_t x = xi << 2;
            xLut4[xi] = (Part1By1(x & mask) << 1) | (w >= h ? ((x >> k) << shift) : 0u);
        }
        for (uint32_t y = 0; y < h; y += 4u) {
            const uint32_t yBits = Part1By1(y & mask) | (w < h ? ((y >> k) << shift) : 0u);
            const uint8_t* r0 = src + static_cast<size_t>(y) * w;
            const uint8_t* r1 = r0 + w;
            const uint8_t* r2 = r1 + w;
            const uint8_t* r3 = r2 + w;
            for (uint32_t xi = 0; xi < qw; xi += 2u) {
                const uint32_t x = xi << 2;
                if ((x & 31u) == 0u) PrefetchRows(r0 + x, r1 + x, r2 + x, r3 + x, ahead);
                const uint8x8_t a0 = vld1_u8(r0 + x);
                const uint8x8_t a1 = vld1_u8(r1 + x);
                const uint8x8_t a2 = vld1_u8(r2 + x);
                const uint8x8_t a3 = vld1_u8(r3 + x);
                const uint8x8x2_t p01 = vzip_u8(a0, a1);
                const uint8x8x2_t p23 = vzip_u8(a2, a3);
                const uint32x2x2_t b0 = vzip_u32(vreinterpret_u32_u8(p01.val[0]), vreinterpret_u32_u8(p23.val[0]));
                const uint32x2x2_t b1 = vzip_u32(vreinterpret_u32_u8(p01.val[1]), vreinterpret_u32_u8(p23.val[1]));
                vst1q_u8(dst + (yBits | xLut4[xi]), vcombine_u8(vreinterpret_u8_u32(b0.val[0]), vreinterpret_u8_u32(b0.val[1])));
                vst1q_u8(dst + (yBits | xLut4[xi + 1u]), vcombine_u8(vreinterpret_u8_u32(b1.val[0]), vreinterpret_u8_u32(b1.val[1])));
            }
        }
        return;
    }
#endif
    const uint32_t hw = w >> 1;
    uint32_t xLut[512];
    for (uint32_t xi = 0; xi < hw; ++xi) {
        const uint32_t x = xi << 1;
        xLut[xi] = (Part1By1(x & mask) << 1) | (w >= h ? ((x >> k) << shift) : 0u);
    }
    for (uint32_t y = 0; y < h; y += 2u) {
        const uint32_t yBits = Part1By1(y & mask) | (w < h ? ((y >> k) << shift) : 0u);
        const uint8_t* r0 = src + static_cast<size_t>(y) * w;
        const uint8_t* r1 = r0 + w;
        for (uint32_t xi = 0; xi < hw; ++xi) {
            const uint32_t x = xi << 1;
            uint8_t* o = dst + (yBits | xLut[xi]);
            o[0] = r0[x];
            o[1] = r1[x];
            o[2] = r0[x + 1u];
            o[3] = r1[x + 1u];
        }
    }
}

// Fast 4x4/block LUT + NEON Morton swizzle for 16-bit (2 bytes/texel) and 32-bit (4 bytes/texel) textures.
inline void SwizzleU16(const uint8_t* src, uint8_t* dst, uint32_t w, uint32_t h) {
    if (!IsPow2(w) || !IsPow2(h) || w > 1024u || h > 1024u) return;
    if (w == 1u || h == 1u) { std::memcpy(dst, src, static_cast<size_t>(w) * h * 2u); return; }
    const uint16_t* s16 = reinterpret_cast<const uint16_t*>(src);
    uint16_t* d16 = reinterpret_cast<uint16_t*>(dst);
    const uint32_t m = w < h ? w : h;
    const uint32_t k = Log2(m);
    const uint32_t mask = m - 1u;
    const uint32_t shift = 2u * k;
    if (w >= 4u && h >= 4u) {
        const uint32_t qw = w >> 2;
        const size_t ahead = RowsAhead(w * 2u); (void)ahead;
        uint32_t xLut4[256];
        for (uint32_t xi = 0; xi < qw; ++xi) {
            const uint32_t x = xi << 2;
            xLut4[xi] = (Part1By1(x & mask) << 1) | (w >= h ? ((x >> k) << shift) : 0u);
        }
        for (uint32_t y = 0; y < h; y += 4u) {
            const uint32_t yBits = Part1By1(y & mask) | (w < h ? ((y >> k) << shift) : 0u);
            const uint16_t* r0 = s16 + static_cast<size_t>(y) * w;
            const uint16_t* r1 = r0 + w;
            const uint16_t* r2 = r1 + w;
            const uint16_t* r3 = r2 + w;
#if defined(__ARM_NEON)
            for (uint32_t xi = 0; xi < qw; ++xi) {
                const uint32_t x = xi << 2;
                if ((x & 15u) == 0u) PrefetchRows(r0 + x, r1 + x, r2 + x, r3 + x, ahead);
                const uint16x4_t a0 = vld1_u16(r0 + x);
                const uint16x4_t a1 = vld1_u16(r1 + x);
                const uint16x4_t a2 = vld1_u16(r2 + x);
                const uint16x4_t a3 = vld1_u16(r3 + x);
                const uint16x4x2_t p01 = vzip_u16(a0, a1);
                const uint16x4x2_t p23 = vzip_u16(a2, a3);
                uint16_t* o = d16 + (yBits | xLut4[xi]);
                vst1q_u16(o, vcombine_u16(p01.val[0], p23.val[0]));
                vst1q_u16(o + 8u, vcombine_u16(p01.val[1], p23.val[1]));
            }
#else
            for (uint32_t xi = 0; xi < qw; ++xi) {
                const uint32_t x = xi << 2;
                uint16_t* o = d16 + (yBits | xLut4[xi]);
                o[0] = r0[x];      o[1] = r1[x];      o[2] = r0[x + 1u];  o[3] = r1[x + 1u];
                o[4] = r2[x];      o[5] = r3[x];      o[6] = r2[x + 1u];  o[7] = r3[x + 1u];
                o[8] = r0[x + 2u]; o[9] = r1[x + 2u]; o[10] = r0[x + 3u]; o[11] = r1[x + 3u];
                o[12] = r2[x + 2u]; o[13] = r3[x + 2u]; o[14] = r2[x + 3u]; o[15] = r3[x + 3u];
            }
#endif
        }
        return;
    }
    const uint32_t hw = w >> 1;
    uint32_t xLut[512];
    for (uint32_t xi = 0; xi < hw; ++xi) {
        const uint32_t x = xi << 1;
        xLut[xi] = (Part1By1(x & mask) << 1) | (w >= h ? ((x >> k) << shift) : 0u);
    }
    for (uint32_t y = 0; y < h; y += 2u) {
        const uint32_t yBits = Part1By1(y & mask) | (w < h ? ((y >> k) << shift) : 0u);
        const uint16_t* r0 = s16 + static_cast<size_t>(y) * w;
        const uint16_t* r1 = r0 + w;
        for (uint32_t xi = 0; xi < hw; ++xi) {
            const uint32_t x = xi << 1;
            uint16_t* o = d16 + (yBits | xLut[xi]);
            o[0] = r0[x];
            o[1] = r1[x];
            o[2] = r0[x + 1u];
            o[3] = r1[x + 1u];
        }
    }
}

inline void SwizzleU32(const uint8_t* src, uint8_t* dst, uint32_t w, uint32_t h) {
    if (!IsPow2(w) || !IsPow2(h) || w > 1024u || h > 1024u) return;
    if (w == 1u || h == 1u) { std::memcpy(dst, src, static_cast<size_t>(w) * h * 4u); return; }
    const uint32_t* s32 = reinterpret_cast<const uint32_t*>(src);
    uint32_t* d32 = reinterpret_cast<uint32_t*>(dst);
    const uint32_t m = w < h ? w : h;
    const uint32_t k = Log2(m);
    const uint32_t mask = m - 1u;
    const uint32_t shift = 2u * k;
    if (w >= 4u && h >= 4u) {
        const uint32_t qw = w >> 2;
        const size_t ahead = RowsAhead(w * 4u); (void)ahead;
        uint32_t xLut4[256];
        for (uint32_t xi = 0; xi < qw; ++xi) {
            const uint32_t x = xi << 2;
            xLut4[xi] = (Part1By1(x & mask) << 1) | (w >= h ? ((x >> k) << shift) : 0u);
        }
        for (uint32_t y = 0; y < h; y += 4u) {
            const uint32_t yBits = Part1By1(y & mask) | (w < h ? ((y >> k) << shift) : 0u);
            const uint32_t* r0 = s32 + static_cast<size_t>(y) * w;
            const uint32_t* r1 = r0 + w;
            const uint32_t* r2 = r1 + w;
            const uint32_t* r3 = r2 + w;
#if defined(__ARM_NEON)
            for (uint32_t xi = 0; xi < qw; ++xi) {
                const uint32_t x = xi << 2;
                if ((x & 7u) == 0u) PrefetchRows(r0 + x, r1 + x, r2 + x, r3 + x, ahead);
                const uint32x4_t a0 = vld1q_u32(r0 + x);
                const uint32x4_t a1 = vld1q_u32(r1 + x);
                const uint32x4_t a2 = vld1q_u32(r2 + x);
                const uint32x4_t a3 = vld1q_u32(r3 + x);
                const uint32x4x2_t p01 = vzipq_u32(a0, a1);
                const uint32x4x2_t p23 = vzipq_u32(a2, a3);
                uint32_t* o = d32 + (yBits | xLut4[xi]);
                vst1q_u32(o + 0u, p01.val[0]);
                vst1q_u32(o + 4u, p23.val[0]);
                vst1q_u32(o + 8u, p01.val[1]);
                vst1q_u32(o + 12u, p23.val[1]);
            }
#else
            for (uint32_t xi = 0; xi < qw; ++xi) {
                const uint32_t x = xi << 2;
                uint32_t* o = d32 + (yBits | xLut4[xi]);
                o[0] = r0[x];      o[1] = r1[x];      o[2] = r0[x + 1u];  o[3] = r1[x + 1u];
                o[4] = r2[x];      o[5] = r3[x];      o[6] = r2[x + 1u];  o[7] = r3[x + 1u];
                o[8] = r0[x + 2u]; o[9] = r1[x + 2u]; o[10] = r0[x + 3u]; o[11] = r1[x + 3u];
                o[12] = r2[x + 2u]; o[13] = r3[x + 2u]; o[14] = r2[x + 3u]; o[15] = r3[x + 3u];
            }
#endif
        }
        return;
    }
    const uint32_t hw = w >> 1;
    uint32_t xLut[512];
    for (uint32_t xi = 0; xi < hw; ++xi) {
        const uint32_t x = xi << 1;
        xLut[xi] = (Part1By1(x & mask) << 1) | (w >= h ? ((x >> k) << shift) : 0u);
    }
    for (uint32_t y = 0; y < h; y += 2u) {
        const uint32_t yBits = Part1By1(y & mask) | (w < h ? ((y >> k) << shift) : 0u);
        const uint32_t* r0 = s32 + static_cast<size_t>(y) * w;
        const uint32_t* r1 = r0 + w;
        for (uint32_t xi = 0; xi < hw; ++xi) {
            const uint32_t x = xi << 1;
            uint32_t* o = d32 + (yBits | xLut[xi]);
            o[0] = r0[x];
            o[1] = r1[x];
            o[2] = r0[x + 1u];
            o[3] = r1[x + 1u];
        }
    }
}

// Morton order for whole blocks of N bytes (DXT1: 8, DXT5: 16), w x h blocks (powers of two, at most 512 wide).  Same result as SwizzledIndex per block.
template <unsigned N> inline void SwizzleBlocks(const uint8_t* src, uint8_t* dst, uint32_t w, uint32_t h) {
    if (!IsPow2(w) || !IsPow2(h) || w > 512u) return;
    const uint32_t m = w < h ? w : h;
    const uint32_t k = Log2(m);
    const uint32_t mask = m - 1u;
    const uint32_t shift = 2u * k;
    uint32_t xLut[512];
    for (uint32_t x = 0; x < w; ++x) xLut[x] = (Part1By1(x & mask) << 1) | (w >= h ? ((x >> k) << shift) : 0u);
    for (uint32_t y = 0; y < h; ++y) {
        const uint32_t yBits = Part1By1(y & mask) | (w < h ? ((y >> k) << shift) : 0u);
        const uint8_t* r = src + static_cast<size_t>(y) * w * N;
        for (uint32_t x = 0; x < w; ++x, r += N) {
            if ((x & (32u / N - 1u)) == 0u) __builtin_prefetch(r + 128);
            std::memcpy(dst + static_cast<size_t>(yBits | xLut[x]) * N, r, N);
        }
    }
}

} // namespace swz
} // namespace vgx
