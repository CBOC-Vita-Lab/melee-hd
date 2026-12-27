// SPDX-License-Identifier: Unlicense
// hd_shader_record.h: a compiled-shader cache file in glCompileShader's layout passes untouched, one in the background worker's layout (vitaGL patch 0020:
// a bindings block between the matrix indices and the program) is brought to it, and nothing else is accepted.
#include <cassert>
#include <cstdio>
#include <cstring>
#include <vector>

#include "hd_shader_record.h"
#include "hd_shader_sums.h"

namespace {
void P32(std::vector<uint8_t>& v, size_t at, uint32_t x) { std::memcpy(v.data() + at, &x, 4); }
// A minimal GXP image ShaderPack::ValidRecord accepts: magic, size at +8, stage bit at +20, `params` parameters in a table at +156.
std::vector<uint8_t> Gxp(uint32_t stage, uint32_t params, uint32_t extra) {
    const uint32_t size = 156u + params * 16u + extra;   // (extra: code bytes after the table; a multiple of 4)
    std::vector<uint8_t> g(size, 0x5A);
    std::memcpy(g.data(), "GXP", 4);
    P32(g, 4, 0x01050003u);
    P32(g, 8, size);
    P32(g, 20, stage - 1u);
    P32(g, 36, params);
    P32(g, 40, 156u - 40u);
    return g;
}
std::vector<uint8_t> Record(const std::vector<uint32_t>& matrices, const std::vector<uint8_t>& gxp, size_t bindsBytes) {
    std::vector<uint8_t> r(4u + matrices.size() * 4u);
    P32(r, 0, static_cast<uint32_t>(matrices.size()));
    for (size_t i = 0; i < matrices.size(); ++i) P32(r, 4u + i * 4u, matrices[i]);
    if (bindsBytes) {   // vitaGL's binds_map: 10 + 2 names of 64 bytes, then 12 flags (780 bytes with this vitaGL)
        std::vector<uint8_t> b(bindsBytes, 0);
        static const char* const names[] = {"v_tex0", "v_tex1", "v_tex2", "v_tex3", "v_tex4", "v_tex5", "v_tex6", "v_tex7", "v_col0", "v_col1"};
        for (size_t i = 0; i < 10 && (i + 1) * 64 <= bindsBytes; ++i) std::strcpy(reinterpret_cast<char*>(b.data() + i * 64), names[i]);
        if (bindsBytes >= 780) for (size_t i = 768; i < 780; ++i) b[i] = 1;
        r.insert(r.end(), b.begin(), b.end());
    }
    r.insert(r.end(), gxp.begin(), gxp.end());
    return r;
}
int g_fail = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); ++g_fail; } } while (0)
} // namespace

int main() {
    using hd::NormalizeRecord;
    using vgx::vita::ShaderPack;
    for (uint32_t stage = 1; stage <= 2; ++stage) {
        for (const std::vector<uint32_t>& mats : {std::vector<uint32_t>{}, std::vector<uint32_t>{0}, std::vector<uint32_t>{2, 0, 1}}) {
            const std::vector<uint8_t> gxp = Gxp(stage, 3, 64);
            const std::vector<uint8_t> good = Record(mats, gxp, 0);
            CHECK(ShaderPack::ValidRecord(good.data(), static_cast<uint32_t>(good.size()), stage));
            // 1. glCompileShader's layout: untouched
            std::vector<uint8_t> a = good;
            bool fixed = true;
            CHECK(NormalizeRecord(a.data(), static_cast<uint32_t>(a.size()), stage, &fixed) == good.size() && !fixed && a == good);
            // 2. the worker's layout (780-byte block, and another size: a vitaGL with other limits): the block goes, the rest is the good record
            for (size_t binds : {size_t{780}, size_t{1040}}) {
                std::vector<uint8_t> w = Record(mats, gxp, binds);
                CHECK(!ShaderPack::ValidRecord(w.data(), static_cast<uint32_t>(w.size()), stage));   // (what glCompileShader's reader and MERGE saw: refused)
                fixed = false;
                const uint32_t n = NormalizeRecord(w.data(), static_cast<uint32_t>(w.size()), stage, &fixed);
                CHECK(n == good.size() && fixed && std::memcmp(w.data(), good.data(), good.size()) == 0);
            }
            // 3. the other stage's program is not accepted in either layout
            std::vector<uint8_t> o = good, ow = Record(mats, gxp, 780);
            CHECK(NormalizeRecord(o.data(), static_cast<uint32_t>(o.size()), 3 - stage, nullptr) == 0);
            CHECK(NormalizeRecord(ow.data(), static_cast<uint32_t>(ow.size()), 3 - stage, nullptr) == 0);
            // 4. a file cut short (a torn write) is refused, and left as it was
            std::vector<uint8_t> t = Record(mats, gxp, 780);
            t.resize(t.size() - 8);
            const std::vector<uint8_t> before = t;
            CHECK(NormalizeRecord(t.data(), static_cast<uint32_t>(t.size()), stage, &fixed) == 0 && !fixed && t == before);
            // 5. trailing bytes after the program: refused
            std::vector<uint8_t> x = Record(mats, gxp, 780);
            x.insert(x.end(), 4, 0);
            CHECK(NormalizeRecord(x.data(), static_cast<uint32_t>(x.size()), stage, nullptr) == 0);
        }
        // 6. a matrix index beyond the program's parameters: refused in both layouts
        const std::vector<uint8_t> gxp = Gxp(stage, 1, 32);
        std::vector<uint8_t> bad = Record({5}, gxp, 0), badw = Record({5}, gxp, 780);
        CHECK(NormalizeRecord(bad.data(), static_cast<uint32_t>(bad.size()), stage, nullptr) == 0);
        CHECK(NormalizeRecord(badw.data(), static_cast<uint32_t>(badw.size()), stage, nullptr) == 0);
    }
    // 7. noise and tiny inputs
    std::vector<uint8_t> z(4096, 0x47);
    CHECK(NormalizeRecord(z.data(), static_cast<uint32_t>(z.size()), 1, nullptr) == 0);
    CHECK(NormalizeRecord(z.data(), 4, 1, nullptr) == 0);
    CHECK(NormalizeRecord(nullptr, 100, 1, nullptr) == 0);
    // 8. check sums of the card's files (hd_shader_sums.h)
    {
        using hd::ShaderSums;
        ShaderSums a;
        std::vector<uint8_t> f(500, 3), g(900, 4);
        const uint64_t sf = ShaderSums::Sum(f.data(), f.size()), sg = ShaderSums::Sum(g.data(), g.size());
        CHECK(a.Check(1, 77, 500, sf) == ShaderSums::UNKNOWN);
        a.Note(1, 77, 500, sf); a.Note(2, 77, 900, sg); a.Note(1, 77, 500, sf);
        CHECK(a.Check(1, 77, 500, sf) == ShaderSums::GOOD && a.Check(2, 77, 900, sg) == ShaderSums::GOOD);
        std::vector<uint8_t> file = a.TakePending();
        CHECK(file.size() == 2 * ShaderSums::kRecord && a.TakePending().empty());
        f[250] ^= 1;
        ShaderSums b;
        CHECK(b.Load(file.data(), file.size()) == file.size() && b.Known() == 2);
        CHECK(b.Check(1, 77, 500, ShaderSums::Sum(f.data(), f.size())) == ShaderSums::DAMAGED && b.Check(1, 77, 499, sf) == ShaderSums::DAMAGED);
        b.Forget(1, 77); b.Forget(1, 78);
        CHECK(b.Check(1, 77, 500, sf) == ShaderSums::UNKNOWN);
        const std::vector<uint8_t> more = b.TakePending();
        CHECK(more.size() == ShaderSums::kRecord);
        file.insert(file.end(), more.begin(), more.end());
        file.insert(file.end(), 10, 0xEE);   // a cut-off append
        ShaderSums c;
        CHECK(c.Load(file.data(), file.size()) == 3 * ShaderSums::kRecord && c.Known() == 1 && c.Check(1, 77, 1, 1) == ShaderSums::UNKNOWN && c.Check(2, 77, 900, sg) == ShaderSums::GOOD);
    }
    std::printf("shader_record_test: %s\n", g_fail ? "FAILED" : "ok");
    return g_fail ? 1 : 0;
}
