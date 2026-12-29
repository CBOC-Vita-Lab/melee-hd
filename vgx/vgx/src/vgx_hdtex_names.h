// Dolphin's custom-texture name recipe (TextureInfo::CalculateTextureName, HiresTextures.cpp), the pure parts: parsing a pack file's name, the palette hash,
// `_arb` and `_mipN` handling. Header only so that a host test builds it alone (host/tests/hdtex_names_test.cpp).
//
// Name = tex1_<W>x<H>[_m]_<XXH64 of the level-0 bytes>[_<XXH64 of the used palette range>]_<GX format>, plus optional _arb, plus .png or .dds.
// Wildcards (Dolphin's lookup order after the exact name): tex1_<W>x<H>[_m]_<texhash>_$_<fmt> (any palette), then tex1_<W>x<H>[_m]_$[_<palhash>]_<fmt>
// (any texture of that size, format and palette; without a palette field: every texture of the shape).
#pragma once
#define XXH_INLINE_ALL
#include <xxhash.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>

namespace vgx::hdtex::names {

struct Name {
    uint64_t hash = 0;  // texture hash (0 for a texture wildcard)
    uint64_t tlut = 0;  // palette hash (0: none, or a palette wildcard)
    uint16_t w = 0, h = 0;
    uint8_t fmt = 0;
    uint8_t mips = 0;   // _m: the sampler had a mip filter
    uint8_t wild = 0;   // 0 exact, 1 palette wildcard (hash given), 2 texture wildcard (palette hash given or none)
    uint8_t isDds = 0;  // 1 for .dds, 0 for .png
};

inline bool IsHex(char c) { return (c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'); } // (Dolphin's lookup is case-sensitive: lowercase only)
inline bool Hex16(const char* s) {
    for (int i = 0; i < 16; ++i) if (!IsHex(s[i])) return false;
    return true;
}
inline uint64_t ToHex64(const char* s) { return std::strtoull(std::string(s, 16).c_str(), nullptr, 16); }
inline char ToLowerAscii(char c) { return (c >= 'A' && c <= 'Z') ? static_cast<char>(c + ('a' - 'A')) : c; }
inline bool CaseEq(const char* a, const char* b, size_t n) {
    for (size_t i = 0; i < n; ++i) if (ToLowerAscii(a[i]) != ToLowerAscii(b[i])) return false;
    return true;
}

// True for `<stem>_mip<N>.png` or `<stem>_mip<N>.dds` (case-insensitive): a mip level of another file, never a texture (Dolphin's LoadMips).
inline bool IsMipFile(const char* file) {
    if (!file) return false;
    const char* dot = std::strrchr(file, '.');
    if (!dot || dot == file) return false;
    if (std::strlen(dot) != 4 || (!CaseEq(dot, ".png", 4) && !CaseEq(dot, ".dds", 4))) return false;
    const char* p = dot;
    while (p > file && p[-1] >= '0' && p[-1] <= '9') --p;
    return p != dot && p - file >= 4 && !std::strncmp(p - 4, "_mip", 4);
}

// Parses a pack file name (.png or .dds, case-insensitive). The last "_arb" of the stem is dropped first, as Dolphin does.
inline bool Parse(const char* file, Name& r) {
    if (!file) return false;
    std::string stem(file);
    if (stem.size() < 5) return false;
    const char* ext = stem.c_str() + stem.size() - 4;
    const bool isDds = CaseEq(ext, ".dds", 4);
    if (!isDds && !CaseEq(ext, ".png", 4)) return false;
    stem.resize(stem.size() - 4);
    if (const size_t a = stem.rfind("_arb"); a != std::string::npos) stem.erase(a, 4);
    if (stem.compare(0, 5, "tex1_") != 0) return false; // (case-sensitive, as Dolphin's)
    const char* p = stem.c_str() + 5;
    char* e;
    const unsigned long w = std::strtoul(p, &e, 10);
    if (e == p || *e != 'x') return false;
    p = e + 1;
    const unsigned long h = std::strtoul(p, &e, 10);
    if (e == p || *e != '_' || !w || !h || w > 8192 || h > 8192) return false;
    p = e + 1;
    r = Name{};
    r.isDds = isDds ? 1 : 0;
    if (p[0] == 'm' && p[1] == '_') { r.mips = 1; p += 2; }
    if (p[0] == '$' && p[1] == '_') { // texture wildcard
        r.wild = 2;
        p += 2;
        if (Hex16(p) && p[16] == '_') { r.tlut = ToHex64(p); p += 17; }
    } else {
        if (!Hex16(p) || p[16] != '_') return false;
        r.hash = ToHex64(p);
        p += 17;
        if (p[0] == '$' && p[1] == '_') { r.wild = 1; p += 2; }
        else if (Hex16(p) && p[16] == '_') { r.tlut = ToHex64(p); p += 17; }
    }
    char* fe;
    const unsigned long fmt = std::strtoul(p, &fe, 10);
    if (fe == p || *fe != 0 || fmt > 14 || fmt == 7 || (fmt >= 11 && fmt <= 13)) return false;
    r.fmt = static_cast<uint8_t>(fmt);
    r.w = static_cast<uint16_t>(w);
    r.h = static_cast<uint16_t>(h);
    return true;
}

inline bool SameKey(const Name& a, const Name& b) {
    return a.wild == b.wild && a.hash == b.hash && a.tlut == b.tlut &&
           a.fmt == b.fmt && a.w == b.w && a.h == b.h && a.mips == b.mips;
}

// Strict weak ordering for sorting parsed pack entries before deduplication:
// for identical keys, .dds precedes .png so std::unique(..., SameKey) keeps .dds.
inline bool SortLess(const Name& a, const Name& b) {
    if (a.wild != b.wild) return a.wild < b.wild;
    if (a.hash != b.hash) return a.hash < b.hash;
    if (a.tlut != b.tlut) return a.tlut < b.tlut;
    if (a.fmt != b.fmt) return a.fmt < b.fmt;
    if (a.w != b.w) return a.w < b.w;
    if (a.h != b.h) return a.h < b.h;
    if (a.mips != b.mips) return a.mips < b.mips;
    return a.isDds > b.isDds;
}

inline bool IsPaletted(uint32_t fmt) { return fmt == 8 || fmt == 9 || fmt == 10; }

// The used index range of a paletted texture's level-0 bytes (`size` = the block-padded size in bytes), as Dolphin scans it: C4 both nibbles of every byte,
// C8 every byte, C14X2 `(byte0 & 0x3f) << 8` of every halfword (Dolphin's current code reads a single byte per entry; matching it matches packs made by it).
inline void IndexRange(uint32_t fmt, const uint8_t* data, uint32_t size, uint32_t& mn, uint32_t& mx) {
    mn = 0xFFFF;
    mx = 0;
    if (fmt == 8) {
        for (uint32_t i = 0; i < size; ++i) {
            const uint32_t a = data[i] & 0xF, b = data[i] >> 4;
            if (a < mn) mn = a;
            if (a > mx) mx = a;
            if (b < mn) mn = b;
            if (b > mx) mx = b;
        }
    } else if (fmt == 9) {
        for (uint32_t i = 0; i < size; ++i) {
            const uint32_t v = data[i];
            if (v < mn) mn = v;
            if (v > mx) mx = v;
        }
    } else {
        for (uint32_t i = 0; i < size; i += 2) {
            const uint32_t v = (static_cast<uint32_t>(data[i]) & 0x3F) << 8;
            if (v < mn) mn = v;
            if (v > mx) mx = v;
        }
    }
}

// Dolphin's palette hash: XXH64 over the TLUT entries from the lowest to the highest index the texture uses (2 bytes each, as loaded, big-endian), seed 0.
// `tlut`/`tlutBytes` are the TLUT as the game loaded it; entries it did not load read as zero (Dolphin reads TMEM).
inline uint64_t PaletteHash(uint32_t fmt, const uint8_t* data, uint32_t size, const uint8_t* tlut, uint32_t tlutBytes) {
    uint32_t mn, mx;
    IndexRange(fmt, data, size, mn, mx);
    if (mx < mn) { mn = 0; mx = 0; }
    const size_t off = static_cast<size_t>(mn) * 2, len = static_cast<size_t>(mx + 1 - mn) * 2;
    uint64_t h;
    if (off + len <= tlutBytes) {
        h = XXH64(tlut + off, len, 0);
    } else {
        std::string tmp(len, '\0');
        if (off < tlutBytes) std::memcpy(&tmp[0], tlut + off, tlutBytes - off);
        h = XXH64(tmp.data(), len, 0);
    }
    return h ? h : 1;
}

// The base name Dolphin would write for a texture, e.g. for logs: tex1_64x64_m_<hash>[_<palette hash>]_<fmt> (no extension).
inline std::string Make(uint32_t w, uint32_t h, bool mips, uint64_t hash, uint64_t tlut, bool paletted, uint32_t fmt) {
    char b[160];
    int n = std::snprintf(b, sizeof b, "tex1_%ux%u%s_%016llx", w, h, mips ? "_m" : "", static_cast<unsigned long long>(hash));
    if (paletted) n += std::snprintf(b + n, sizeof b - static_cast<size_t>(n), "_%016llx", static_cast<unsigned long long>(tlut));
    std::snprintf(b + n, sizeof b - static_cast<size_t>(n), "_%u", fmt);
    return b;
}

} // namespace vgx::hdtex::names
