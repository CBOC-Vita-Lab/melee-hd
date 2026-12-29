#pragma once
// GXV_SHADER_DUMP=<file>: every distinct shader text this process hands to glShaderSource (the exact bytes vitaGL hashes for its compiled-shader
// cache: "#version 100\n" + the text), and every (vertex, fragment) program pair that is linked, written to one file as they first appear.
// For Melee HD's shader pack (tools/shaderpack): the host harness plays the game on GL and dumps; the console compiles the merged list with
// libshacccg (which exists only there) into the pack. Nothing here changes a shader, a key or a draw; with the variable unset every call is one
// predictable branch. (Same switches on the host as on the console: the file's header carries vgx::ProfileWord() and the console refuses a list
// made under another word.)
//
// File format (little endian):
//   header  8 bytes "MHSHTXT1", u64 profile word, u32 vgx::kShaderGenVersion, u32 0
//   record  u32 kind (1 vertex text, 2 fragment text, 3 program pair), u32 length, payload, zero pad to 4
//           kind 1 / 2: the shader text; kind 3: u64 hash of the vertex text, u64 hash of the fragment text (XXH3_64bits of the joined texts)
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <string>
#include <unordered_set>
#define XXH_INLINE_ALL
#include <xxhash.h>
#include "vgx_shadergen.h"

namespace vgx::shaderdump {
struct State {
    std::mutex mu;
    FILE* f = nullptr;
    bool tried = false;
    std::unordered_set<uint64_t> seen[2];
    std::unordered_set<uint64_t> pairs;   // hash of the two hashes
    unsigned nShader[2] = {0, 0}, nPairs = 0;
    FILE* scenes = nullptr;
    char scene[64] = "boot";
};
inline State& St() { static State s; return s; }
inline bool On() {
    static const bool on = [] { const char* e = std::getenv("GXV_SHADER_DUMP"); return e && *e; }();
    return on;
}
inline void SetScene(const char* name) {
    State& s = St();
    std::lock_guard<std::mutex> lock(s.mu);
    std::snprintf(s.scene, sizeof s.scene, "%s", name && *name ? name : "?");
}
inline void PutRecord(State& s, uint32_t kind, const void* p, uint32_t n) {
    const uint32_t head[2] = {kind, n};
    std::fwrite(head, sizeof head, 1, s.f);
    std::fwrite(p, 1, n, s.f);
    static const char zero[4] = {0, 0, 0, 0};
    if (n & 3u) std::fwrite(zero, 1, 4u - (n & 3u), s.f);
    std::fflush(s.f);
}
inline bool Open(State& s) {
    if (s.tried) return s.f != nullptr;
    s.tried = true;
    const char* path = std::getenv("GXV_SHADER_DUMP");
    s.f = path ? std::fopen(path, "wb") : nullptr;
    if (!s.f) return false;
    std::fwrite("MHSHTXT1", 1, 8, s.f);
    const uint64_t word = ProfileWord();
    const uint32_t tail[2] = {static_cast<uint32_t>(kShaderGenVersion), 0};
    std::fwrite(&word, sizeof word, 1, s.f);
    std::fwrite(tail, sizeof tail, 1, s.f);
    std::fflush(s.f);
    s.scenes = std::fopen((std::string(path) + ".scenes").c_str(), "w");
    return true;
}
// stage: 1 vertex, 2 fragment. The text is the concatenation of `parts` (what glShaderSource joins).
inline void Shader(int stage, const char* const* parts, int nParts) {
    std::string joined;
    for (int i = 0; i < nParts; ++i) if (parts[i]) joined += parts[i];
    const uint64_t h = XXH3_64bits(joined.data(), joined.size());
    State& s = St();
    std::lock_guard<std::mutex> lock(s.mu);
    if (!Open(s)) return;
    if (!s.seen[stage - 1].insert(h).second) return;
    ++s.nShader[stage - 1];
    PutRecord(s, static_cast<uint32_t>(stage), joined.data(), static_cast<uint32_t>(joined.size()));
    if (s.scenes) { std::fprintf(s.scenes, "%016llx %c %s\n", static_cast<unsigned long long>(h), stage == 1 ? 'V' : 'F', s.scene); std::fflush(s.scenes); }
}
inline void Pair(const std::string& vs, const std::string& fs) {
    const uint64_t v = XXH3_64bits(vs.data(), vs.size()), f = XXH3_64bits(fs.data(), fs.size());
    const uint64_t both = XXH3_64bits(&v, 8) ^ (XXH3_64bits(&f, 8) * 0x9E3779B97F4A7C15ull);
    State& s = St();
    std::lock_guard<std::mutex> lock(s.mu);
    if (!Open(s)) return;
    if (!s.pairs.insert(both).second) return;
    ++s.nPairs;
    const uint64_t payload[2] = {v, f};
    PutRecord(s, 3u, payload, sizeof payload);
}
} // namespace vgx::shaderdump
