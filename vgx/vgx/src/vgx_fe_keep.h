// ---- GXV_FE_KEEP: the uniform blocks of materials, kept by content (front end; used by vgx_hsdnative.cpp).
//
// A native material's TEV block (about 36 words) and texture-matrix block (about 110) are the same picture after picture. The front end used to read
// both from the material's cold half at every material's first draw of a picture, to hash or compare them with the last ones: in Fountain of Dreams 400
// materials a picture, 7,000 cache lines from main memory, to find about 60 different TEV blocks and 95 different texture-matrix blocks.
// Here a block is looked up ONCE, when a material is made or changes, in a table of contents: equal blocks get the same number, by comparing
// all their words. A draw then needs only the number: the block goes into the picture's uniform arena the first time the picture uses the number.
//
//   - Two materials with one number have the same words, so what a draw's shader reads is what it read before.
//   - A number lives as long as a material holds it (Release); `serial` tells a reader that kept a number without holding it (vgx_fe_fast.inc)
//     whether it still names what it named.
//   - One thread (the front end). No GL, no console calls: vgx/tests/vgx_fe_keep.cpp runs all of it.
#pragma once
#include "vgx_common.h"
#include <cstdint>
#include <cstring>
#include <vector>

namespace vgx::fekeep {

constexpr uint32_t kMaxWords = 192, kGrain = 16, kClasses = kMaxWords / kGrain, kMaxIds = 2048, kBuckets = 1024;

// What a draw looks at (one small array).
struct Hot {
    uint32_t serial = 0; // of the content, never used twice; 0: no block
    uint32_t epoch = 0;  // the arena (low half of the uniform epoch) that holds it ...
    uint32_t off = 0;    // ... and where
    uint32_t live = 0;   // (blocks with a tag) what `off` was completed with: the live fog's hash
    uint16_t words = 0, refs = 0;
    uint8_t tag = 0;     // told apart like the words: here the fog type whose live values the reader still has to put in (0: none)
    uint8_t spare[3] = {};
};

class Store {
public:
    Store() = default;
    Store(const Store&) = delete;
    Store& operator=(const Store&) = delete;
    ~Store() { Drop(); }

    // The number of these words, held once more; 0 when there is none left (the caller goes on without).
    uint16_t Intern(const float* data, uint32_t words, uint8_t tag = 0) {
        if (!words || words > kMaxWords) return 0;
        if (hot_.empty()) { hot_.resize(1); cold_.resize(1); std::memset(head_, 0, sizeof head_); }
        const uint32_t h = Hash(data, words);
        for (uint16_t id = head_[h & (kBuckets - 1)]; id; id = cold_[id].next) {
            Hot& x = hot_[id];
            if (cold_[id].hash == h && x.words == words && x.tag == tag && x.refs != 0xFFFFu && SameWords(cold_[id].data, data, words)) { ++x.refs; return id; }
        }
        uint16_t id = freeIds_;
        if (id) freeIds_ = cold_[id].next;
        else {
            if (hot_.size() >= kMaxIds) return 0;
            id = static_cast<uint16_t>(hot_.size());
            hot_.emplace_back();
            cold_.emplace_back();
        }
        Cold& c = cold_[id];
        c.data = Cell((words + kGrain - 1u) / kGrain - 1u);
        CopyWords(c.data, data, words);
        c.hash = h;
        c.next = head_[h & (kBuckets - 1)];
        head_[h & (kBuckets - 1)] = id;
        Hot& x = hot_[id];
        x = Hot{};
        x.serial = NextSerial();
        x.words = static_cast<uint16_t>(words);
        x.tag = tag;
        x.refs = 1;
        ++live_;
        return id;
    }
    void Release(uint16_t id) {
        if (!id || id >= hot_.size() || !hot_[id].refs) return;
        if (--hot_[id].refs) return;
        Cold& c = cold_[id];
        uint16_t* at = &head_[c.hash & (kBuckets - 1)];
        while (*at && *at != id) at = &cold_[*at].next;
        if (*at) *at = c.next;
        const uint32_t cls = (hot_[id].words + kGrain - 1u) / kGrain - 1u;
        std::memcpy(static_cast<void*>(c.data), &freeCells_[cls], sizeof(float*));
        freeCells_[cls] = c.data;
        hot_[id] = Hot{};
        c = Cold{};
        c.next = freeIds_;
        freeIds_ = id;
        --live_;
    }
    Hot& At(uint16_t id) { return hot_[id]; }
    const float* Words(uint16_t id) const { return cold_[id].data; }
    uint32_t Live() const { return live_; }
    uint32_t Bytes() const { return static_cast<uint32_t>(blocks_.size() * kBlockWords * sizeof(float) + hot_.capacity() * sizeof(Hot) + cold_.capacity() * sizeof(Cold)); }
    // Forgets everything (every number is void; serials go on, so no reader takes a new block for an old one).
    void Drop() {
        for (float* b : blocks_) delete[] b;
        std::vector<float*>().swap(blocks_);
        std::vector<Hot>().swap(hot_);
        std::vector<Cold>().swap(cold_);
        for (float*& f : freeCells_) f = nullptr;
        blockUsed_ = kBlockWords;
        freeIds_ = 0;
        live_ = 0;
    }

private:
    struct Cold { float* data = nullptr; uint32_t hash = 0; uint16_t next = 0; };
    static constexpr uint32_t kBlockWords = 4096; // 16 KiB at a time
    static uint32_t Hash(const float* data, uint32_t words) {
        uint32_t h = words * 2654435761u;
        for (uint32_t i = 0; i < words; ++i) {
            uint32_t w;
            std::memcpy(&w, data + i, 4);
            h = (h ^ w) * 0x01000193u;
            h ^= h >> 15;
        }
        return h ^ (h >> 11);
    }
    uint32_t NextSerial() { if (++serial_ == 0) serial_ = 1; return serial_; }
    float* Cell(uint32_t cls) {
        if (float* f = freeCells_[cls]) { std::memcpy(&freeCells_[cls], static_cast<const void*>(f), sizeof(float*)); return f; }
        const uint32_t n = (cls + 1u) * kGrain;
        if (blockUsed_ + n > kBlockWords) { blocks_.push_back(new float[kBlockWords]); blockUsed_ = 0; } // (what is left of the old block stays unused)
        float* const f = blocks_.back() + blockUsed_;
        blockUsed_ += n;
        return f;
    }
    std::vector<Hot> hot_;   // [0] is nobody's
    std::vector<Cold> cold_;
    std::vector<float*> blocks_;
    float* freeCells_[kClasses] = {};
    uint32_t blockUsed_ = kBlockWords, serial_ = 0, live_ = 0;
    uint16_t freeIds_ = 0;
    uint16_t head_[kBuckets] = {};
};

} // namespace vgx::fekeep
