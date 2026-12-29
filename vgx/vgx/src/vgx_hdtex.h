// HD texture packs for Melee HD, converted on the console: the player drops a Dolphin-format pack (the PNG files of Dolphin's Load/Textures/GALE01
// folder, GameCube texture-hash names) into ux0:data/melee-hd/textures/; the game matches its textures by Dolphin's texture hash, converts the PNGs
// to DXT1/DXT5 with mip chains in a background thread the first time a texture is used, keeps the results in a card cache, and shows them at the
// texture's next use. Nothing is shipped or downloaded, no PC step. Design and robustness rules: vgx_hdtex.cpp.
//
// Names follow Dolphin's recipe exactly (Source/Core/VideoCommon/TextureInfo.cpp, HiresTextures.cpp; vgx_hdtex_names.h):
//   tex1_<w>x<h>[_m]_<XXH64 of the level-0 texels>[_<XXH64 of the palette's used range>]_<GX format number>[_arb].png, 16 lowercase hex digits each
//   * the hash covers the level-0 bytes as the GameCube holds them (tiled, big-endian, block-padded size), seed 0;
//   * a paletted texture (C4 8, C8 9, C14X2 10) also carries the hash of the TLUT entries from the lowest to the highest index it uses (not the whole TLUT);
//   * _m: the sampler had a mip filter; _arb is dropped (the last one in the name); no other spelling is tried;
//   * wildcards, tried after the exact name: tex1_<w>x<h>[_m]_<texhash>_$_<fmt> (any palette), then tex1_<w>x<h>[_m]_$[_<palhash>]_<fmt> (any texture of that
//     size and format, with that palette if given);
//   * <stem>_mip1.png, _mip2.png ... beside <stem>.png are the texture's own mip levels (used while each is exactly half the one before and the picture
//     was not rescaled; the rest of the chain is filtered). Direct .dds files (DXT1/DXT5 zero-recompression pass-through with top-mip skipping;
//     DXT3 and uncompressed RGBA8/BGRA8/RGBX8/BGRX8/RGB8/BGR8 decoded and cached; .dds preferred over .png with automatic fallback to sibling .png).
//   Files are found in the folder and below it (Load/Textures/GALE01 layouts work as they are).

// Switches (config.txt / environment; all read once at Install):
//   GXV_HDTEX=0             off (default 1: on when a pack folder exists; 2: dry run, look every texture up and log the matches, upload the originals)
//   GXV_HDTEX_PATH=<dir>    the pack folder (default ux0:data/melee-hd/textures, then uma0:data/melee-hd/textures; on the host none)
//   GXV_HDTEX_CACHE=<dir>   converted textures (default ux0:data/melee-hd/hdtexcache; "0" none; on the host <pack folder>.cache)
//   GXV_HDTEX_BUDGET=<MiB>  most HD texture bytes alive on the GPU at once; past it the game's own texture is used (default 48)
//   GXV_HDTEX_RAM=<MiB>     converted textures kept in memory for re-uploads (default 32); the rest is read back from the cache
//   GXV_HDTEX_MAXDIM=<px>   largest side of a converted texture (default 2048): bigger sources are scaled down while converting
//   GXV_HDTEX_SRCMAX=<MP>   largest source picture decoded at full size, in megapixels (default 4 on the console, 16 on the host): a bigger one is reduced by a
//                           whole factor (2, 3, ...) while it is decoded (box filter, row by row: never held at full size), then scaled as any other
//   GXV_HDTEX_SRCFIT=<MP>   largest source reduced that way (default 67 = 8192 x 8192 on the console, 268 on the host; 0: bigger than SRCMAX is refused);
//                           an interlaced PNG over SRCMAX, a side over 16384 or a file over 32 MiB is refused (one log line; counted in the summary line)
//   GXV_HDTEX_TRILINEAR=1   sample HD textures with GL_LINEAR_MIPMAP_LINEAR (default 0: nearest level, one bilinear fetch)
//   GXV_HDTEX_LOG=<n>       log the first n conversions / matches by name (default 64)
//   GXV_HDTEX_NAMES=1       log the pack name Dolphin would give each distinct texture the game uploads (first 4096): to check a pack against the game
//   GXV_HDTEX_SYNC=1        host tests: convert in the asking thread, so that a run is the same every time
#pragma once
#include <cstddef>
#include <cstdint>

namespace vgx::hdtex {

// Lists the pack folder (names only) and installs the texture cache's hooks. Call once, before the first frame (the host's gxglue_init does).
// `log` is the platform's line logger, may be null. With no pack folder (and GXV_HDTEX_NAMES off) nothing is installed and nothing costs anything.
void Install(void (*log)(const char* fmt, ...));

struct Counters {
    uint64_t hashed = 0;    // uploads whose format and size occur in the pack (their texels were hashed)
    uint64_t hits = 0;      // HD textures handed to the cache (or, GXV_HDTEX=2, matched)
    uint64_t refused = 0;   // ready but over GXV_HDTEX_BUDGET
    uint64_t bytesRead = 0; // bytes of HD levels handed over
    uint64_t lookupNs = 0;  // hashing + index search of the hashed uploads
    uint64_t peakLive = 0;  // most HD bytes alive at once
    uint32_t entries = 0;   // textures in the pack (0: no pack / off)
    uint64_t converted = 0, fromCache = 0, failed = 0, convertNs = 0, convertMaxNs = 0, pending = 0;
    uint64_t rejectedBig = 0, rejectedBad = 0, rejectedIo = 0; // (failed, by reason: too large / damaged or unsupported / unreadable or no memory)
    uint64_t downscaled = 0;                                   // sources over GXV_HDTEX_SRCMAX reduced while decoded
};
void GetCounters(Counters& c);

// One log line about what happened since the previous call (uploads of HD textures, how many alive, candidates, conversions). False when nothing happened.
bool SceneLine(char* buf, size_t n);

} // namespace vgx::hdtex
