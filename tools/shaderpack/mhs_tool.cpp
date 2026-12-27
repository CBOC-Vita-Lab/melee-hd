// SPDX-License-Identifier: Unlicense
// mhs_tool: the host-side tool of Melee HD's shader pack (docs/SHADERPACK.md).
//   mhs_tool merge <out.mhs> <in.mhs>...   merge shader dumps (GXV_SHADER_DUMP) into one list; prints the per-input table
//   mhs_tool stats <in.mhs>...             the same table, nothing written
//   mhs_tool list  <in.mhs>                kind, hash (as vitaGL names the cache file), length, first line: finds the text behind a "shaderpack: miss" log line
//   mhs_tool info  <pack.vsp>              what a pack holds
//   mhs_tool curve <in.mhs>...             new texts a leg (inputs named <leg>.<run>.mhs) and the tail of the curve; inputs are taken in the order given
//   mhs_tool diff  <list.mhs> <pack.vsp|other.mhs>   what the second has and the first has not, and the other way round (pack records are known by their hash only)
//   mhs_tool logs  <list.mhs> <console log>...       every "shaderpack: miss" hash of console logs: is it in the list?
//   mhs_tool pack  <cache-v3-folder> <abi-hex> <out.vsp>   packs a card cache folder pulled from a console (the console writes its own pack in COMPILE mode; this is the manual route)
// Build: g++ -std=c++17 -O2 -I vgx/vgx/vita -I vgx/vgx/third_party -I vgx/include tools/shaderpack/mhs_tool.cpp -o mhs_tool
#include "vgx_shader_pack.h"
#include <algorithm>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <unordered_map>

extern "C" void port_log_summary(const char*, ...) {}

namespace {
struct Item { uint32_t kind; std::string payload; };
struct Mhs { uint64_t word = 0; uint32_t gen = 0; std::vector<Item> items; };

bool Load(const std::string& path, Mhs& m) {
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) { std::fprintf(stderr, "cannot open %s\n", path.c_str()); return false; }
    std::vector<uint8_t> b;
    uint8_t buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) b.insert(b.end(), buf, buf + n);
    std::fclose(f);
    if (b.size() < 24 || std::memcmp(b.data(), "MHSHTXT1", 8) != 0) { std::fprintf(stderr, "%s: not a shader dump\n", path.c_str()); return false; }
    std::memcpy(&m.word, b.data() + 8, 8);
    std::memcpy(&m.gen, b.data() + 16, 4);
    size_t p = 24;
    while (p + 8 <= b.size()) {
        uint32_t kind, len;
        std::memcpy(&kind, &b[p], 4);
        std::memcpy(&len, &b[p + 4], 4);
        p += 8;
        if (len > b.size() - p) { std::fprintf(stderr, "%s: truncated record (the run was cut off): the complete records are kept\n", path.c_str()); break; }
        m.items.push_back({kind, std::string(reinterpret_cast<const char*>(&b[p]), len)});
        p += (static_cast<size_t>(len) + 3) & ~size_t(3);
    }
    return true;
}
bool Save(const std::string& path, const Mhs& m) {
    FILE* f = std::fopen(path.c_str(), "wb");
    if (!f) return false;
    std::fwrite("MHSHTXT1", 1, 8, f);
    std::fwrite(&m.word, 8, 1, f);
    const uint32_t tail[2] = {m.gen, 0};
    std::fwrite(tail, 8, 1, f);
    for (const Item& it : m.items) {
        const uint32_t head[2] = {it.kind, static_cast<uint32_t>(it.payload.size())};
        std::fwrite(head, 8, 1, f);
        std::fwrite(it.payload.data(), 1, it.payload.size(), f);
        static const char zero[4] = {};
        if (it.payload.size() & 3) std::fwrite(zero, 1, 4 - (it.payload.size() & 3), f);
    }
    return std::fclose(f) == 0;
}
int Merge(const std::string& out, const std::vector<std::string>& ins) {
    Mhs all;
    std::set<std::pair<uint32_t, std::string>> seen;
    std::printf("%-46s %7s %7s %7s | %6s %6s %6s\n", "input", "vs", "fs", "progs", "+vs", "+fs", "+progs");
    bool first = true;
    for (const std::string& in : ins) {
        Mhs m;
        if (!Load(in, m)) return 1;
        if (first) { all.word = m.word; all.gen = m.gen; first = false; }
        else if (m.word != all.word || m.gen != all.gen) { std::fprintf(stderr, "%s: text profile word %016llx / gen %u differs from the first input's %016llx / %u: refused\n", in.c_str(), (unsigned long long) m.word, m.gen, (unsigned long long) all.word, all.gen); return 1; }
        unsigned n[4] = {}, nw[4] = {};
        std::set<std::pair<uint32_t, std::string>> mine;
        for (const Item& it : m.items) {
            if (it.kind < 1 || it.kind > 3) continue;
            if (!mine.insert({it.kind, it.payload}).second) continue;
            ++n[it.kind];
            if (seen.insert({it.kind, it.payload}).second) { ++nw[it.kind]; all.items.push_back(it); }
        }
        std::printf("%-46s %7u %7u %7u | %6u %6u %6u\n", std::filesystem::path(in).filename().string().c_str(), n[1], n[2], n[3], nw[1], nw[2], nw[3]);
    }
    unsigned t[4] = {};
    for (const Item& it : all.items) ++t[it.kind];
    std::printf("%-46s %7u %7u %7u   (unique, merged)\n", "TOTAL", t[1], t[2], t[3]);
    if (!out.empty()) {
        std::stable_sort(all.items.begin(), all.items.end(), [](const Item& a, const Item& b) { return a.kind < b.kind; });
        if (!Save(out, all)) { std::fprintf(stderr, "cannot write %s\n", out.c_str()); return 1; }
        std::printf("wrote %s (text word %016llx, gen %u)\n", out.c_str(), (unsigned long long) all.word, all.gen);
    }
    return 0;
}
int List(const std::string& in) {
    Mhs m;
    if (!Load(in, m)) return 1;
    for (const Item& it : m.items) {
        if (it.kind == 3) {
            if (it.payload.size() < 16) continue;
            uint64_t v, f;
            std::memcpy(&v, it.payload.data(), 8);
            std::memcpy(&f, it.payload.data() + 8, 8);
            std::printf("pair   v %llX  f %llX\n", (unsigned long long) v, (unsigned long long) f);
            continue;
        }
        const uint64_t h = XXH3_64bits(it.payload.data(), it.payload.size());
        const size_t nl = it.payload.find('\n');
        const size_t a = nl == std::string::npos ? 0 : nl + 1;
        const size_t e = it.payload.find('\n', a);
        std::printf("%-6s %c %llX  %zu bytes  %s\n", it.kind == 1 ? "vertex" : "frag", it.kind == 1 ? 'v' : 'f', (unsigned long long) h, it.payload.size(),
                    a < it.payload.size() ? it.payload.substr(a, e == std::string::npos ? e : e - a).c_str() : "");
    }
    return 0;
}
using HashSet = std::set<std::pair<uint32_t, uint64_t>>;   // (stage 1 vertex / 2 fragment, vitaGL's name of the text)
bool Hashes(const std::string& path, HashSet& out) {
    if (path.size() > 4 && path.compare(path.size() - 4, 4, ".vsp") == 0) {
        FILE* f = std::fopen(path.c_str(), "rb");
        if (!f) { std::fprintf(stderr, "cannot open %s\n", path.c_str()); return false; }
        std::vector<uint8_t> b;
        uint8_t buf[65536];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) b.insert(b.end(), buf, buf + n);
        std::fclose(f);
        vgx::vita::ShaderPack p;
        if (b.size() < 40) return false;
        uint64_t abi; std::memcpy(&abi, &b[24], 8);
        uint8_t* image = static_cast<uint8_t*>(std::malloc(b.size()));
        if (!image) return false;
        std::memcpy(image, b.data(), b.size());
        if (!p.Adopt(image, b.size(), "x", abi)) { std::fprintf(stderr, "%s: damaged\n", path.c_str()); std::free(image); return false; }
        for (uint32_t i = 0; i < p.Entries(); ++i) { uint32_t st, len; uint64_t h; const uint8_t* d; p.At(i, st, h, d, len); out.insert({st, h}); }
        return true;
    }
    Mhs m;
    if (!Load(path, m)) return false;
    for (const Item& it : m.items) if (it.kind == 1 || it.kind == 2) out.insert({it.kind, XXH3_64bits(it.payload.data(), it.payload.size())});
    return true;
}
int Diff(const std::string& a, const std::string& b) {
    HashSet x, y;
    if (!Hashes(a, x) || !Hashes(b, y)) return 1;
    unsigned onlyB[3] = {}, onlyA[3] = {}, both[3] = {};
    for (const auto& k : y) if (x.count(k)) ++both[k.first]; else { ++onlyB[k.first]; std::printf("only in %s: %c %llX\n", std::filesystem::path(b).filename().string().c_str(), k.first == 1 ? 'v' : 'f', (unsigned long long) k.second); }
    for (const auto& k : x) if (!y.count(k)) ++onlyA[k.first];
    std::printf("DIFF %s: %zu texts; %s: %zu texts; in both %u (v %u f %u); only in the first %u (v %u f %u); only in the second %u (v %u f %u)\n", a.c_str(), x.size(), b.c_str(), y.size(),
                both[1] + both[2], both[1], both[2], onlyA[1] + onlyA[2], onlyA[1], onlyA[2], onlyB[1] + onlyB[2], onlyB[1], onlyB[2]);
    return 0;
}
int Logs(const std::string& list, const std::vector<std::string>& logs) {
    HashSet x;
    if (!Hashes(list, x)) return 1;
    unsigned in = 0, out = 0;
    for (const std::string& l : logs) {
        FILE* f = std::fopen(l.c_str(), "rb");
        if (!f) continue;
        char line[1024];
        while (std::fgets(line, sizeof line, f)) {
            const char* p = std::strstr(line, "shaderpack: miss #");
            unsigned n; char st; unsigned long long h;
            if (!p || std::sscanf(p, "shaderpack: miss #%u %c %llx", &n, &st, &h) != 3) continue;
            if (x.count({st == 'v' ? 1u : 2u, h})) ++in;
            else { ++out; std::printf("not in the list: %c %llX (%s)\n", st, h, l.c_str()); }
        }
        std::fclose(f);
    }
    std::printf("LOGS: %u misses of the console logs are in the list, %u are not\n", in, out);
    return 0;
}
int Curve(const std::vector<std::string>& ins) {
    struct Leg { std::string name; unsigned runs = 0, nw[4] = {}, lateRuns = 0; };
    std::vector<Leg> legs;
    std::set<std::pair<uint32_t, std::string>> seen;
    std::vector<unsigned> tail;
    std::map<std::pair<uint32_t, std::string>, unsigned> runsWith;
    for (const std::string& in : ins) {
        Mhs m;
        if (!Load(in, m)) return 1;
        const std::string file = std::filesystem::path(in).filename().string(), leg = file.substr(0, file.find('.'));
        if (legs.empty() || legs.back().name != leg) { legs.push_back({}); legs.back().name = leg; }
        Leg& L = legs.back();
        ++L.runs;
        unsigned nw = 0;
        std::set<std::pair<uint32_t, std::string>> mine;
        for (const Item& it : m.items) if (it.kind >= 1 && it.kind <= 3) {
            if (mine.insert({it.kind, it.payload}).second && it.kind < 3) ++runsWith[{it.kind, it.payload}];
            if (seen.insert({it.kind, it.payload}).second) { ++L.nw[it.kind]; nw += it.kind < 3; }
        }
        tail.push_back(nw);
    }
    std::printf("%-12s %5s %6s %6s %7s %8s\n", "leg", "runs", "+vs", "+fs", "+texts", "texts");
    unsigned total = 0;
    for (const Leg& L : legs) { total += L.nw[1] + L.nw[2]; std::printf("%-12s %5u %6u %6u %7u %8u\n", L.name.c_str(), L.runs, L.nw[1], L.nw[2], L.nw[1] + L.nw[2], total); }
    std::printf("new texts of the last 60 runs:");
    for (size_t i = tail.size() > 60 ? tail.size() - 60 : 0; i < tail.size(); ++i) std::printf(" %u", tail[i]);
    unsigned once = 0, twice = 0;
    for (const auto& r : runsWith) { once += r.second == 1; twice += r.second == 2; }
    // (Good-Turing / Chao1: texts met by one run only say how many are still unseen)
    std::printf("\n%u texts in %zu runs; met by one run only %u, by two %u: estimated still unseen %.0f\n", total, ins.size(), once, twice, twice ? once * static_cast<double>(once) / (2.0 * twice) : 0.0);
    return 0;
}
int Info(const std::string& path) {
    vgx::vita::ShaderPack p;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (!f) return 1;
    std::vector<uint8_t> b;
    uint8_t buf[65536];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof buf, f)) > 0) {
        if (b.size() + n > vgx::vita::ShaderPack::kMaxBytes) {
            std::fclose(f);
            std::fprintf(stderr, "%s: exceeds maximum shader pack size (%zu bytes)\n", path.c_str(), static_cast<size_t>(vgx::vita::ShaderPack::kMaxBytes));
            return 1;
        }
        b.insert(b.end(), buf, buf + n);
    }
    std::fclose(f);
    if (b.size() < 40 || std::memcmp(b.data(), "VGXRAM01", 8) != 0) { std::fprintf(stderr, "not a pack\n"); return 1; }
    uint64_t abi; std::memcpy(&abi, &b[24], 8);
    uint8_t* image = static_cast<uint8_t*>(std::malloc(b.size()));
    if (!image) { std::fprintf(stderr, "out of memory\n"); return 1; }
    std::memcpy(image, b.data(), b.size());
    if (!p.Adopt(image, b.size(), "x", abi)) { std::fprintf(stderr, "%s: damaged\n", path.c_str()); std::free(image); return 1; }
    uint64_t bytes[3] = {}; unsigned cnt[3] = {};
    for (uint32_t i = 0; i < p.Entries(); ++i) { uint32_t st, len; uint64_t h; const uint8_t* d; p.At(i, st, h, d, len); ++cnt[st]; bytes[st] += len; }
    std::printf("%s: %zu bytes, %u programs (%u vertex, avg %llu B; %u fragment, avg %llu B), abi %016llx\n", path.c_str(), b.size(), p.Entries(), cnt[1],
                cnt[1] ? (unsigned long long) (bytes[1] / cnt[1]) : 0ull, cnt[2], cnt[2] ? (unsigned long long) (bytes[2] / cnt[2]) : 0ull, (unsigned long long) abi);
    return 0;
}
int Pack(const std::string& root, const std::string& abiHex, const std::string& out) {
    namespace fs = std::filesystem;
    struct R { uint32_t stage; uint64_t hash; std::vector<uint8_t> bytes; };
    std::vector<R> recs;
    for (uint32_t stage = 1; stage <= 2; ++stage) {
        const fs::path dir = fs::path(root) / (stage == 1 ? "v" : "f");
        std::error_code ec;
        for (fs::recursive_directory_iterator it(dir, ec), end; !ec && it != end; it.increment(ec)) {
            if (!it->is_regular_file()) continue;
            std::error_code sz_ec;
            const auto fsz = it->file_size(sz_ec);
            if (sz_ec || fsz == 0 || fsz > vgx::vita::ShaderPack::kMaxRecordBytes) continue;
            uint32_t st; uint64_t hash;
            const std::string name = it->path().string();
            if (!vgx::vita::ShaderPack::ParsePath(root.c_str(), root.size(), name.c_str(), st, hash) || st != stage) continue;
            FILE* f = std::fopen(name.c_str(), "rb");
            if (!f) continue;
            std::vector<uint8_t> b(static_cast<size_t>(fsz));
            const bool ok = std::fread(b.data(), 1, b.size(), f) == b.size();
            std::fclose(f);
            if (ok && vgx::vita::ShaderPack::ValidRecord(b.data(), static_cast<uint32_t>(b.size()), stage)) recs.push_back({stage, hash, std::move(b)});
        }
    }
    std::sort(recs.begin(), recs.end(), [](const R& a, const R& b) { return a.stage < b.stage || (a.stage == b.stage && a.hash < b.hash); });
    std::vector<vgx::vita::ShaderPack::Record> r;
    for (const R& x : recs) r.push_back({x.stage, x.hash, x.bytes.data(), static_cast<uint32_t>(x.bytes.size())});
    std::vector<uint8_t> image;
    const uint64_t abi = std::strtoull(abiHex.c_str(), nullptr, 16);
    if (!vgx::vita::ShaderPack::Build(r.data(), r.size(), abi, image)) { std::fprintf(stderr, "cannot build (empty, or over the limits)\n"); return 1; }
    FILE* f = std::fopen(out.c_str(), "wb");
    if (!f || std::fwrite(image.data(), 1, image.size(), f) != image.size() || std::fclose(f) != 0) { std::fprintf(stderr, "cannot write %s\n", out.c_str()); return 1; }
    std::printf("packed %zu programs, %zu bytes -> %s\n", r.size(), image.size(), out.c_str());
    return 0;
}
} // namespace

int main(int argc, char** argv) {
    if (argc < 3) { std::fprintf(stderr, "usage: see the head of tools/shaderpack/mhs_tool.cpp\n"); return 2; }
    const std::string cmd = argv[1];
    if (cmd == "merge" && argc >= 4) return Merge(argv[2], std::vector<std::string>(argv + 3, argv + argc));
    if (cmd == "stats") return Merge("", std::vector<std::string>(argv + 2, argv + argc));
    if (cmd == "curve") return Curve(std::vector<std::string>(argv + 2, argv + argc));
    if (cmd == "diff" && argc == 4) return Diff(argv[2], argv[3]);
    if (cmd == "logs" && argc >= 4) return Logs(argv[2], std::vector<std::string>(argv + 3, argv + argc));
    if (cmd == "list") return List(argv[2]);
    if (cmd == "info") return Info(argv[2]);
    if (cmd == "pack" && argc == 5) return Pack(argv[2], argv[3], argv[4]);
    std::fprintf(stderr, "bad arguments\n");
    return 2;
}
