// host_keys.cpp: the shader harvest's view of the front end's shader keys (host harness only; docs/SHADERPACK.md "Closure").
//   MELEE_HOST_KEY_DUMP=<file>   every shader key the front end turns into a text, drawn or not: file format of vgx_shader_dump.h with two more record kinds,
//                                4 = VsKey bytes, 5 = FsKey bytes (the text follows from the key: GenerateVertexShader / GenerateFragmentShader)
//   melee_host64_gx --close-keys <out.mhs> <in.keys>...   no game: reads key files, adds the variants of each key that the front end can also ask for
//                                (ClosureOf below) and writes the texts of all of them
// Linked with -Wl,--wrap on the two generator functions.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include "vgx_shadergen.h"

using namespace vgx;
extern "C" {
void __real__ZN3vgx22GenerateFragmentShaderERKNS_5FsKeyERNS_12ShaderSourceE(const FsKey&, ShaderSource&);
void __real__ZN3vgx20GenerateVertexShaderERKNS_5VsKeyERNS_12ShaderSourceE(const VsKey&, ShaderSource&);
}
namespace {
std::mutex g_mu;
FILE* g_f;
bool g_tried;
void Put(FILE* f, uint32_t kind, const void* p, uint32_t n) {
    const uint32_t head[2] = {kind, n};
    std::fwrite(head, sizeof head, 1, f);
    std::fwrite(p, 1, n, f);
    static const char zero[4] = {};
    if (n & 3u) std::fwrite(zero, 1, 4u - (n & 3u), f);
}
FILE* OpenOut(const char* path) {
    FILE* f = std::fopen(path, "wb");
    if (!f) return nullptr;
    const uint64_t word = ProfileWord();
    const uint32_t tail[2] = {static_cast<uint32_t>(kShaderGenVersion), 0};
    std::fwrite("MHSHTXT1", 1, 8, f);
    std::fwrite(&word, sizeof word, 1, f);
    std::fwrite(tail, sizeof tail, 1, f);
    return f;
}
void Dump(uint32_t kind, const void* key, uint32_t n) {
    std::lock_guard<std::mutex> lock(g_mu);
    if (!g_tried) {
        g_tried = true;
        const char* e = std::getenv("MELEE_HOST_KEY_DUMP");
        if (e && *e) g_f = OpenOut(e);
    }
    if (!g_f) return;
    Put(g_f, kind, key, n);
    std::fflush(g_f);
}
struct Less { template <class K> bool operator()(const K& a, const K& b) const { return std::memcmp(&a, &b, sizeof(K)) < 0; } };
using FsSet = std::set<FsKey, Less>;
using VsSet = std::set<VsKey, Less>;

// The key without what the render state added to it (vgx_draw.cpp ColorDeadFs, AlphaDeadFs, RejectZeroFs, AtocFs).
FsKey BaseOf(FsKey k) {
    k.setRejectZero(0); k.setAtoc(0); k.setColorDead(0); k.setAlphaDead(0);
    return k;
}
//   512 the light facts other draws with the same light masks had (which lights have a flat cone / no distance falloff: a flash, an item's glow, a stage's lamps)
uint32_t LightMasks(const VsKey& k) { return k.chan[0].lightMask | (k.chan[1].lightMask << 8) | (k.chan[2].lightMask << 16) | (static_cast<uint32_t>(k.chan[3].lightMask) << 24); }
void LightsOf(const VsSet& base, unsigned minMet, VsSet& out) {
    std::map<uint32_t, std::map<uint16_t, unsigned>> met;
    for (const VsKey& k : base) if (k.ltTrim()) ++met[LightMasks(k)][static_cast<uint16_t>(k.ltCos1() | (k.ltDist1() << 8))];
    for (const VsKey& k : base) {
        if (!k.ltTrim()) continue;
        for (const auto& f : met[LightMasks(k)]) if (f.second >= minMet) { VsKey v = k; v.setLtTrim(static_cast<uint8_t>(f.first), static_cast<uint8_t>(f.first >> 8)); out.insert(v); }
    }
}
// The variants the front end can ask for with the same TEV program under another render state (mask: which rules; host tests of each rule's worth).
//   0 (always) every key the front end made, drawn or not: the plain key is among them whenever a variant was drawn
//   1 the plain key (MSAA off, Safe Start and draws that write alpha: no alpha-to-coverage)       2 alpha-to-coverage
//   4 the failed test written as nothing (blended, no depth write)      8 alpha unused      16 colour masked (alone and with 4)
void ClosureOf(const FsKey& in, unsigned mask, FsSet& out) {
    const FsKey b = BaseOf(in);
    if (b.fold() || b.silhFuse() || b.preAlpha()) return;
    if (mask & 1) out.insert(b);
    if (b.alphaTestOn) {
        if ((mask & 2) && FsAtocMode() && !b.dstAlpha && !b.ztex && !b.logicSrc && FsAtFastKey(b) && AtFastKind(b.alphaTest) == 1) { FsKey v = b; v.setAtoc(1); out.insert(v); }
        if ((mask & 4) && DiscardBlend()) { FsKey v = b; v.setRejectZero(1); out.insert(v); }
    } else if ((mask & 8) && FsAlphaDeadMode() && !b.dstAlpha) { FsKey v = b; v.setAlphaDead(1); out.insert(v); }
    if ((mask & 16) && FsNoColorMode() && !b.logicSrc) {
        FsKey v = b; v.setColorDead(1); out.insert(v);
        if (b.alphaTestOn && DiscardBlend()) { v.setRejectZero(1); out.insert(v); }
    }
}
//   32 the matrix palette's other sizes (the same material on a mesh with fewer or more bones: 12 / 24 / 36 / 60 / 96 rows)
void PaletteOf(const VsKey& in, unsigned mask, VsSet& out) {
    if (!(mask & 32) || (in.perVtxPos != 1 && !IsCompactPal(in.perVtxPos))) return;
    for (const uint8_t c : {uint8_t(7), uint8_t(3), uint8_t(8), uint8_t(2), uint8_t(1)}) {
        if (c == 1 && !(mask & 256)) continue;   // (the full palette, rows above 27: rare)
        VsKey v = in; v.perVtxPos = c; out.insert(v);
    }
}
//   64 without fog      128 with each fog the harvest met (a stage's fog on a material met without it)
void FogOf(const FsKey& in, unsigned mask, const std::set<uint8_t>& fogs, FsSet& out) {
    if (in.fold() || in.silhFuse() || in.preAlpha()) return;
    auto put = [&](uint8_t fog) {
        FsKey v = in; v.fog = fog;
        if (fog && v.atoc()) v.setAtoc(0);   // (AtocFs: a key with fog is no AtFast key)
        out.insert(v);
    };
    if ((mask & 64) && in.fog) put(0);
    if ((mask & 128) && !in.fog) for (const uint8_t f : fogs) put(f);
}
bool ReadKeys(const char* path, FsSet& fs, VsSet& vs) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return false;
    uint64_t word = 0; char magic[8]; uint32_t tail[2];
    if (std::fread(magic, 1, 8, f) != 8 || std::memcmp(magic, "MHSHTXT1", 8) != 0 || std::fread(&word, 8, 1, f) != 1 || std::fread(tail, 8, 1, f) != 1) { std::fclose(f); return false; }
    if (word != ProfileWord()) { std::fprintf(stderr, "%s: made under another text profile (%016llx): left out\n", path, static_cast<unsigned long long>(word)); std::fclose(f); return false; }
    uint32_t head[2];
    while (std::fread(head, 8, 1, f) == 1) {
        std::vector<char> b((head[1] + 3u) & ~3u);
        if (std::fread(b.data(), 1, b.size(), f) != b.size()) break;
        if (head[0] == 5 && head[1] == sizeof(FsKey)) { FsKey k; std::memcpy(static_cast<void*>(&k), b.data(), sizeof k); fs.insert(k); }
        if (head[0] == 4 && head[1] == sizeof(VsKey)) { VsKey k; std::memcpy(static_cast<void*>(&k), b.data(), sizeof k); vs.insert(k); }
    }
    std::fclose(f);
    return true;
}
} // namespace

extern "C" {
void __wrap__ZN3vgx22GenerateFragmentShaderERKNS_5FsKeyERNS_12ShaderSourceE(const FsKey& k, ShaderSource& out) {
    Dump(5, &k, sizeof k);
    __real__ZN3vgx22GenerateFragmentShaderERKNS_5FsKeyERNS_12ShaderSourceE(k, out);
}
void __wrap__ZN3vgx20GenerateVertexShaderERKNS_5VsKeyERNS_12ShaderSourceE(const VsKey& k, ShaderSource& out) {
    Dump(4, &k, sizeof k);
    __real__ZN3vgx20GenerateVertexShaderERKNS_5VsKeyERNS_12ShaderSourceE(k, out);
}
// after host_gx_init (the switches are in the environment)
int host_close_keys(const char* outPath, char** in, int n) {
    const char* m = std::getenv("MELEE_HOST_CLOSE_MASK");
    const unsigned mask = m && *m ? static_cast<unsigned>(std::strtoul(m, nullptr, 0)) : 1u;
    FsSet fs, all;
    VsSet vs;
    unsigned files = 0;
    for (int i = 0; i < n; ++i) files += ReadKeys(in[i], fs, vs);
    all = fs;
    std::set<uint8_t> fogs;
    std::map<uint8_t, unsigned> fogCount;
    for (const FsKey& k : fs) if (k.fog) { fogs.insert(k.fog); ++fogCount[k.fog]; }
    std::map<uint8_t, unsigned> palCount;
    for (const VsKey& k : vs) ++palCount[k.perVtxPos];
    std::printf("fogs:"); for (const auto& c : fogCount) std::printf(" %u x%u", c.first, c.second);
    std::printf("; palettes:"); for (const auto& c : palCount) std::printf(" %u x%u", c.first, c.second);
    std::printf("\n");
    for (const FsKey& k : fs) ClosureOf(k, mask, all);
    if (mask & (64 | 128)) { const FsSet base = all; for (const FsKey& k : base) FogOf(k, mask, fogs, all); }
    const size_t vsMet = vs.size();
    // One step from a met key, not two: a palette size on a predicted light fact was right 2 times in 674 (hidden-runs test); 1024 brings the pairs back.
    const VsSet met = vs;
    const char* least = std::getenv("MELEE_HOST_CLOSE_LIGHTS");   // a light fact counts from this many met keys with the same light masks
    if (mask & 512) LightsOf(met, least && *least ? static_cast<unsigned>(std::atoi(least)) : 3u, vs);
    if (mask & 32) { const VsSet base = (mask & 1024) ? vs : met; for (const VsKey& k : base) PaletteOf(k, mask, vs); }
    FILE* f = OpenOut(outPath);
    if (!f) return 1;
    std::set<std::string> texts[2];
    const std::string ver = "#version 100\n";
    for (const VsKey& k : vs) { ShaderSource s; __real__ZN3vgx20GenerateVertexShaderERKNS_5VsKeyERNS_12ShaderSourceE(k, s); texts[0].insert(ver + s.text); }
    for (const FsKey& k : all) { ShaderSource s; s.fragment = true; __real__ZN3vgx22GenerateFragmentShaderERKNS_5FsKeyERNS_12ShaderSourceE(k, s); texts[1].insert(ver + s.text); }
    for (int st = 0; st < 2; ++st) for (const std::string& t : texts[st]) Put(f, static_cast<uint32_t>(st + 1), t.data(), static_cast<uint32_t>(t.size()));
    std::fclose(f);
    std::printf("close-keys: %u files, %zu vertex keys (%zu with the rules), %zu fragment keys (%zu with the rules %u) -> %zu + %zu texts in %s\n", files, vsMet, vs.size(), fs.size(), all.size(), mask,
                texts[0].size(), texts[1].size(), outPath);
    return 0;
}
}
