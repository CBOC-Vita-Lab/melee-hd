// SPDX-License-Identifier: Unlicense
// Melee HD: check sums of the card's compiled-shader files (<cache>/sums.bin). The packs carry their own; a file of the card's write-back cache was checked only
// for its structure, so a program damaged inside (a failing card) went to the GPU. Pure (no kernel, no GL): tests/shader_record_test.cpp.
//   file: records of 24 bytes, only ever appended: u32 kMagic | stage, u32 length, u64 text hash, u64 XXH3 of the file's bytes. The last record of a shader counts.
// A file without a record is used as before and gets one; a file that differs from its record is not used: it is removed and the shader compiled again.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <unordered_map>
#include <vector>

#define XXH_INLINE_ALL
#include <xxhash.h>

namespace hd {
class ShaderSums {
public:
    enum Answer { UNKNOWN, GOOD, DAMAGED };
    static constexpr size_t kRecord = 24, kMaxFile = 1u << 20;
    static constexpr uint32_t kMagic = 0x4d485300u; // "\0SHM" | stage

    // the file's bytes; a cut-off or foreign tail ends the reading. Returns how many bytes were used (append there only when it is all of them).
    size_t Load(const uint8_t* b, size_t n) {
        size_t at = 0;
        for (; at + kRecord <= n; at += kRecord) {
            uint32_t head, len; uint64_t hash, sum;
            std::memcpy(&head, b + at, 4); std::memcpy(&len, b + at + 4, 4); std::memcpy(&hash, b + at + 8, 8); std::memcpy(&sum, b + at + 16, 8);
            const uint32_t stage = head ^ kMagic;
            if (stage != 1 && stage != 2) break;
            if (len) map_[stage - 1][hash] = Val{len, sum};
            else map_[stage - 1].erase(hash);   // (Forget)
        }
        return at;
    }
    Answer Check(uint32_t stage, uint64_t hash, uint32_t len, uint64_t sum) const {
        if (stage != 1 && stage != 2) return UNKNOWN;
        const auto it = map_[stage - 1].find(hash);
        if (it == map_[stage - 1].end()) return UNKNOWN;
        return it->second.len == len && it->second.sum == sum ? GOOD : DAMAGED;
    }
    static uint64_t Sum(const uint8_t* b, size_t n) { return XXH3_64bits(b, n); }
    // remembers the file and queues its record for the next append; nothing when it is known already
    void Note(uint32_t stage, uint64_t hash, uint32_t len, uint64_t sum) {
        if ((stage != 1 && stage != 2) || !len) return;
        const auto it = map_[stage - 1].find(hash);
        if (it != map_[stage - 1].end() && it->second.len == len && it->second.sum == sum) return;
        map_[stage - 1][hash] = Val{len, sum};
        Queue(stage, hash, len, sum);
    }
    // the file was removed: the next one of this shader is new
    void Forget(uint32_t stage, uint64_t hash) {
        if ((stage == 1 || stage == 2) && map_[stage - 1].erase(hash)) Queue(stage, hash, 0, 0);
    }
    std::vector<uint8_t> TakePending() { std::vector<uint8_t> p; p.swap(pending_); return p; }
    size_t Known() const { return map_[0].size() + map_[1].size(); }
private:
    struct Val { uint32_t len; uint64_t sum; };
    void Queue(uint32_t stage, uint64_t hash, uint32_t len, uint64_t sum) {
        uint8_t r[kRecord];
        const uint32_t head = kMagic | stage;
        std::memcpy(r, &head, 4); std::memcpy(r + 4, &len, 4); std::memcpy(r + 8, &hash, 8); std::memcpy(r + 16, &sum, 8);
        pending_.insert(pending_.end(), r, r + kRecord);
    }
    std::unordered_map<uint64_t, Val> map_[2];
    std::vector<uint8_t> pending_;
};
} // namespace hd
