// How many samples (1, 2, 4) the EFB gets in each scene (game overlay). Pure logic, host-testable (tests/msaa_policy_test.cpp).
//
// Measured on the console, 22 Dec, first real pictures (same route at a fixed level): 2x costs 4 - 10 % more GPU time than 1x (title 13.3 / 14.2 ms, mode select
// 16.7 / 17.3, board 21.6 / 23.2, mg78 27.0 / 29.1), 4x about 14 - 23 % more than 2x.
//
// Rules (aim: 60 pictures a second, so a picture has to cost less than kBudgetMs):
//  * a scene starts at 2x, or at what it last held; 4x is only reached by measurement (kMinUp pictures whose worst stretch predicts under kUpMs);
//  * a step down comes after kOverPics more late than good pictures (a fifth of a second);
//  * 1x is only for a scene that it brings under the budget: a scene far over it gains a millisecond or two and no 60, so it keeps its smooth edges;
//  * no way back in the same visit: at most one step up, and none after a step down. The level that failed is not tried again in that scene, except
//    once on a later visit when a whole visit was clearly light (kRetryMs).
#pragma once
#include <cstdint>

namespace vgx { namespace gxm {

struct MsaaPolicy {
    static constexpr float kBudgetMs = 14.5f; // a picture above this does not hold 60 with the display's own jitter
    static constexpr float kUpMs = 12.0f;     // the next level's predicted worst stretch must stay under this
    static constexpr float kRetryMs = 9.5f;   // ... under this to try a level again that failed before
    static constexpr float kScale4 = 1.22f;   // 4x / 2x
    static constexpr float kScale2 = 1.08f;   // 2x / 1x
    static constexpr float kReachMs = 15.5f;  // 1x is worth it when it is predicted under this
    static constexpr float kSplitMs = 0.3f;   // each depth load or store of a split picture moves twice the memory at the next level
    static constexpr int kSettle = 8;         // pictures ignored after a scene change or a step (still in flight with the old level, first use of programs)
    static constexpr int kSkipUp = 120;       // pictures of a scene that do not count for a step up (loads, shader compiles, fades)
    static constexpr int kMinUp = 900;        // measured pictures (15 s) needed for a step up: the logos before the title are light, the title is not
    static constexpr int kOverPics = 12;
    static constexpr int kScenes = 192;

    struct Entry { uint32_t id = 0; uint8_t hold = 2, cap = 4, retried = 0; } tab[kScenes];
    uint32_t cur = 0;
    int level = 2;                            // what the scene is meant to run at now
    int maxLevel = 4;                         // 2 without the 4x tier
    int seen = 0, settle = 0, measured = 0, over = 0;
    bool stepped = false;                     // this visit has had its step up, or a step down
    float ema = 0.f, fast = 0.f, splitEma = 0.f, peak = 0.f, peakPred = 0.f;

    Entry& entry(uint32_t id) {
        for (int i = 0; i < kScenes; ++i) {
            Entry& e = tab[(id + static_cast<uint32_t>(i)) % kScenes];
            if (e.id == id || e.id == 0) { e.id = id; return e; }
        }
        Entry& e = tab[id % kScenes];
        e = Entry{}; e.id = id;               // table full: the other scene's verdict is dropped, never inherited
        return e;
    }
    void restart(int lv) { level = lv; settle = 0; measured = 0; over = 0; ema = fast = splitEma = peak = peakPred = 0.f; }
    float scale(int from) const { return from >= 2 ? kScale4 : kScale2; }

    // One measured picture, drawn with `samples`; `splits`: its depth loads + stores. Returns the level the scene should have now (== level: no change).
    int picture(float gpuMs, int samples, float splits = 0.f) {
        if (!cur) return level;
        ++seen;
        if (samples != level || ++settle <= kSettle) return level;      // (drawn before the last step)
        const bool bad = gpuMs > kBudgetMs;
        if (gpuMs > 40.f) gpuMs = 40.f;                                  // (one hitch must not fill the averages)
        fast = measured ? fast + (gpuMs - fast) / 6.f : gpuMs;
        ema = measured ? ema + (gpuMs - ema) / 16.f : gpuMs;
        splitEma = measured ? splitEma + (splits - splitEma) / 16.f : splits;
        ++measured;
        over = bad ? over + 1 : (over > 0 ? over - 1 : 0);
        if (level > 1 && over >= kOverPics) {
            const float at2 = level == 4 ? fast / kScale4 : fast;
            const int to = (at2 > kBudgetMs && at2 / kScale2 <= kReachMs) ? 1 : 2;
            if (over > 2 * kOverPics) over = 2 * kOverPics;               // (a scene that stays at 2x however heavy: a lighter stretch is noticed soon)
            if (to == level) return level;
            Entry& e = entry(cur);
            e.hold = e.cap = static_cast<uint8_t>(to);
            stepped = true;
            restart(to);
            return level;
        }
        if (seen <= kSkipUp) return level;
        if (measured >= 30) {
            if (ema > peak) peak = ema;
            const float pred = ema * scale(level) + splitEma * kSplitMs;
            if (pred > peakPred) peakPred = pred;
        }
        if (!stepped && measured >= kMinUp && level < maxLevel && peakPred <= kUpMs) {
            Entry& e = entry(cur);
            if (level < e.cap) {
                stepped = true;
                restart(level * 2);
                e.hold = static_cast<uint8_t>(level);
            }
        }
        return level;
    }
    // A new scene (id != 0); returns the level it starts at.
    int enter(uint32_t id) {
        if (cur) {                                                       // the scene left: may the level that failed there be tried once more?
            Entry& e = entry(cur);
            if (e.cap < 4 && e.cap == level && !e.retried && measured >= 2 * kMinUp && peakPred <= kRetryMs) { e.cap = static_cast<uint8_t>(e.cap * 2); e.retried = 1; }
        }
        cur = id; seen = 0; stepped = false;
        const Entry& e = entry(id);
        int lv = e.hold < e.cap ? e.hold : e.cap;
        if (lv > maxLevel) lv = maxLevel;
        restart(lv);
        return lv;
    }
    // The step asked for cannot be made (no memory, no room for its programs): stay at `now` in this scene.
    void refused(int now) {
        restart(now);
        stepped = true;
        if (cur) { Entry& e = entry(cur); e.hold = static_cast<uint8_t>(now); if (e.cap > now) e.cap = static_cast<uint8_t>(now); }
    }
};

inline uint32_t MsaaSceneId(const char* name) {      // FNV-1a, never 0
    uint32_t h = 2166136261u;
    for (; name && *name; ++name) h = (h ^ static_cast<unsigned char>(*name)) * 16777619u;
    return h ? h : 1u;
}

} } // namespace vgx::gxm
