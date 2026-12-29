// HD texture pack images (vgx_hdtex.cpp): a small, dependency-free PNG decoder (zlib inflate included), DDS parser/decoder, and resampler,
// so that a player's PNG or DDS pack is read on the console itself. Memory is allocated with malloc and checked (the builds run without
// exceptions: a failed allocation is a returned status, never an abort). Pure functions, host-testable.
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

// ------------------------------------------------------------------------------------------------------------------ DDS
enum class DdsFormat : uint8_t {
    Dxt1,   // BC1 (native TF_DXT1)
    Dxt3,   // BC2 (decoded to RGBA8 -> MakeBlob)
    Dxt5,   // BC3 (native TF_DXT5)
    Rgba8,  // R8G8B8A8
    Bgra8,  // B8G8R8A8
    Rgbx8,  // R8G8B8X8 (alpha = 255)
    Bgrx8,  // B8G8R8X8 (alpha = 255)
    Rgb8,   // R8G8B8   (alpha = 255)
    Bgr8,   // B8G8R8   (alpha = 255)
};

constexpr uint32_t kMaxDdsMips = 16;
constexpr size_t kMaxDdsFileBytes = 64ull << 20;

struct DdsMip {
    size_t offset = 0; // byte offset from start of DDS buffer
    size_t size = 0;   // byte size of this mip level
    uint32_t w = 0, h = 0;
};

struct DdsInfo {
    uint32_t w = 0, h = 0;
    uint32_t mipCount = 0;
    DdsFormat format = DdsFormat::Dxt1;
    uint8_t alphaMode = 0; // DX10 miscFlags2 & 7 (0 unknown, 1 straight, 2 premultiplied, 3 opaque, 4 custom)
    size_t dataOffset = 0;
    size_t totalBytes = 0;
    DdsMip mips[kMaxDdsMips]{};
};

// Parses and strictly bounds-checks a 2D DDS header ("DDS " + 124-byte DDS_HEADER + optional 20-byte DDS_HEADER_DXT10)
// against `fileSize`, reading only the leading <= 148 header bytes so callers can fseek/fread only needed mip bytes.
// Rejects > 64 MiB, 0x0, > 16384 dims, cubemaps, volume textures, arrays > 1, premultiplied alpha, truncated mip chains,
// and unsupported formats (e.g. BC7).
Status ParseDdsHeader(const uint8_t* hdr, size_t hdrBytes, uint64_t fileSize, DdsInfo& out);

// Convenience wrapper over ParseDdsHeader for an in-memory DDS buffer.
Status ParseDds(const uint8_t* data, size_t size, DdsInfo& out);

// Zero-recompression fast-path plan for DXT1/DXT5 power-of-two DDS textures.
// Skips oversized top mip levels (> maxDim) directly inside the DDS buffer when present, and verifies the remaining
// chain starts at >= 4x4 and reaches <= 4x4 (when requireFullChain is false, matching Vita's mipClamp) or 1x1 (when true).
struct DdsDirectPlan {
    uint32_t baseLevel = 0;
    uint32_t w = 0, h = 0;
    uint32_t levels = 0;
    size_t offset = 0;
    size_t bytes = 0;
    bool isDxt5 = false;
};
bool PlanDdsDirect(const DdsInfo& info, uint32_t maxDim, DdsDirectPlan& plan, bool requireFullChain = false);

// Returns true if any 8-byte DXT1 block in `data` uses 3-color+transparent mode (c0 <= c1) with at least one texel
// referencing index 3 (transparent black on UBC1_ABGR / S3TC DXT1a, opaque black on DX10 alphaMode == 3).
bool Dxt1HasTransparentIndex(const uint8_t* data, size_t bytes);

// Decodes a DXT3 (BC2) mip level (row-major 16-byte blocks) to straight RGBA8 (`w * h * 4` bytes).
void DecodeDxt3(const uint8_t* src, uint32_t w, uint32_t h, uint8_t* rgba);

// Unpacks an uncompressed DDS mip level (Rgba8/Bgra8/Rgbx8/Bgrx8/Rgb8/Bgr8) to straight RGBA8 (`w * h * 4` bytes).
bool UnpackDdsRgba(DdsFormat fmt, const uint8_t* src, uint32_t w, uint32_t h, uint8_t* rgba);

} // namespace vgx::hdtex::img
