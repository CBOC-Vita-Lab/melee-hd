// SPDX-License-Identifier: Unlicense
// Melee HD (T-async): the two layouts of a compiled-shader cache file, and the one reader for both. Pure (no kernel, no GL): tests/shader_record_test.cpp.
#pragma once
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <vector>

#include "vgx_shader_pack.h"

namespace hd {
using vgx::vita::ShaderPack;
// glCompileShader (GLOBAL semantic mode, what this port runs) reads and writes   [u32 n][n x u32 matrix index][GXP program].
// The background worker (vitaGL patch 0020, vglCompileShaderPairToCache) writes   [u32 n][n x u32][binds_map][GXP program]: it passes save_bindings =
// GL_TRUE, the layout glLinkProgram reads in POSTPONED mode. glCompileShader finds no "GXP" where it expects one, refuses the file, and compiles the
// shader again on the render thread: the stall the worker was meant to remove, only later. Until vitaGL itself writes the right layout, every reader
// on this side takes both: the bindings block (names and flags of the varyings; in GLOBAL mode the bindings are the fixed ones of StartVitaGl, nothing
// reads the block) is dropped. The block's size is not assumed: the program is found by its magic and proven by ShaderPack::ValidRecord (the GXP's own
// size field must account for every byte that follows, the stage bit and the matrix indices must fit).
// Returns the record's length in the first layout (the bytes are moved in place), or 0 when it is neither. *fixed: it was the worker's layout.
inline uint32_t NormalizeRecord(uint8_t* b, uint32_t n, uint32_t stage, bool* fixed) {
    if (fixed) *fixed = false;
    if (!b || n < 8) return 0;
    if (ShaderPack::ValidRecord(b, n, stage)) return n;
    uint32_t matrices;
    std::memcpy(&matrices, b, 4);
    if (matrices > 4096u) return 0;
    const uint32_t prefix = 4u + matrices * 4u;
    if (prefix >= n || n - prefix < 160u) return 0;
    const uint32_t last = std::min<uint32_t>(n - 156u, prefix + 8192u);
    for (uint32_t at = prefix + 4u; at <= last; at += 4u) {
        if (std::memcmp(b + at, "GXP", 4) != 0) continue;
        uint32_t size;
        std::memcpy(&size, b + at + 8, 4);
        if (((static_cast<uint64_t>(size) + 3u) & ~static_cast<uint64_t>(3)) != n - at) continue;   // (the record's last part is exactly this program)
        std::vector<uint8_t> t(b, b + prefix);
        t.insert(t.end(), b + at, b + n);
        if (!ShaderPack::ValidRecord(t.data(), static_cast<uint32_t>(t.size()), stage)) continue;
        std::memcpy(b, t.data(), t.size());
        if (fixed) *fixed = true;
        return static_cast<uint32_t>(t.size());
    }
    return 0;
}

} // namespace hd
