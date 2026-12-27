// HD texture pack images (vgx_hdtex.cpp): a small, dependency-free PNG decoder (zlib inflate included) and a resampler, so that a
// player's PNG pack is read on the console itself. Memory is allocated with malloc and checked (the builds run without exceptions: a
// failed allocation is a returned status, never an abort). Pure functions, host-testable.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstdlib>

namespace vgx::hdtex::img {

// An owned byte buffer (malloc; empty on failure to allocate).
struct Buf {
    uint8_t* p = nullptr;
    size_t n = 0;
    Buf() = default;
    Buf(const Buf&) = delete;
    Buf& operator=(const Buf&) = delete;
    Buf(Buf&& o) noexcept : p(o.p), n(o.n) { o.p = nullptr; o.n = 0; }
    Buf& operator=(Buf&& o) noexcept { if (this != &o) { std::free(p); p = o.p; n = o.n; o.p = nullptr; o.n = 0; } return *this; }
    ~Buf() { std::free(p); }
    bool Alloc(size_t bytes) { std::free(p); p = static_cast<uint8_t*>(std::malloc(bytes ? bytes : 1)); n = p ? bytes : 0; return p != nullptr; }
    void Reset() { std::free(p); p = nullptr; n = 0; }
};

enum class Status { Ok, BadData, Unsupported, TooBig, NoMem };
const char* StatusName(Status s);

struct Image {
    uint32_t w = 0, h = 0;
    Buf rgba; // w * h * 4, R first, top row first, straight (not premultiplied) alpha
};

// PNG (all colour types and depths, Adam7 interlace, tRNS). Fails with TooBig when w * h exceeds `maxPixels` (checked before any large
// allocation). Chunk CRCs are not checked; a damaged stream is caught by the inflate and the row filters, or gives a damaged picture.
// The compressed data is read in place from the IDAT chunks (no copy of the stream is made).
Status DecodePng(const uint8_t* data, size_t size, uint64_t maxPixels, Image& out);

// As DecodePng, but a picture of more than `maxPixels` (and at most `maxStreamPixels`, not interlaced; sides up to 16384) is not refused: it is
// reduced WHILE it is decoded by the smallest whole factor f (2, 3, ... at most 64) that brings ceil(w / f) * ceil(h / f) within maxPixels,
// each output pixel the alpha-weighted mean of its f x f box. Memory: the output, two rows of the file and a 32 KiB window, never the full
// picture. `factor` (may be null) gets f (1: decoded at full size). maxStreamPixels 0: DecodePng's behaviour.
Status DecodePngFit(const uint8_t* data, size_t size, uint64_t maxPixels, uint64_t maxStreamPixels, Image& out, uint32_t* factor);

// zlib stream (RFC 1950/1951) into exactly `outSize` bytes. False for a corrupt stream, one that ends early or holds more.
bool InflateZlib(const uint8_t* in, size_t n, uint8_t* out, size_t outSize);

// Resamples with an area filter (down) or a triangle filter (up), alpha-weighted so that transparent texels do not bleed their colour.
bool Resize(const Image& src, uint32_t dw, uint32_t dh, Image& dst);

// The power of two nearest to n in the log scale (n >= 1).
uint32_t Pow2Near(uint32_t n);

} // namespace vgx::hdtex::img
