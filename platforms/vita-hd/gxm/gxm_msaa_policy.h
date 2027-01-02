// How many samples (2 or 4) the EFB gets in each scene. Pure logic, host-testable (tests/msaa_policy_test.cpp).
//
// A scene is a match (stage, fighters, item frequency) or a screen (MsaaMatchId / MsaaScreenId; the game says which one begins: vgx_melee_match, vgx_melee_screen).
// 4x costs about 15 % more GPU time than 2x: on a PS Vita, 1.4, four CPUs with items on Very High, the two levels in turn (GXM_MSAA_AB, 1 Jan 2027):
// results screen 9.9 to 8.6 ms, Battlefield 8.7 to 7.7, Final Destination 12.2 to 11.2, Stadium 9.9 to 8.5, Fountain 11.7 to 9.7, Kongo 14.5 to 13.2,
// and 59.7 pictures a second or more on all of them at either level.
//
// Auto 60 (`start4`): every scene starts at 4x and goes to 2x where that could cost the 60 pictures a second.
//  * at 4x, two late pictures in a row (kLateMs), or kOverPics more pictures over the budget than under it, and the scene goes on at 2x from the next
//    picture: nothing waits, the 2x programs exist (gxm_draw.cpp makes them together). At most one step in a visit, and it is always this one:
//    never a step up while the scene is on the screen;
//  * a scene that failed starts at 2x, and so does a busier match on the same stage (covers());
//  * it is tried once more, after a visit that was clearly light (kAutoRetryMs); failed twice, it stays at 2x for good;
//  * the results are kept on the card (gxm_msaa.txt: text() / read());
//  * without `start4` a scene runs at 2x until a whole visit has been measured at 2x (kAutoPics pictures) and its worst stretch times kAutoScale4
//    stays under kAutoUpMs; the next visit then starts at 4x.
//
// Max Quality (`quality`): a scene starts at 4x and keeps it, whatever the 60 does, except where 2x is predicted to give the 60 pictures a second back
// (kReachMs), or where a picture at 4x takes longer than two refreshes (kHeavyMs).
//
// Never under 2x: 1x gains 4 - 10 % over it, and every stage measured at 2x holds its 60 (docs/TECHNICAL.md).
#pragma once
#include <cstdint>
#include <cstdio>

namespace vgx { namespace gxm {

inline uint32_t MsaaMatchId(int stage, int players, int items) {       // items: -1 (none) .. 4 (very high)
    return 1u << 24 | (static_cast<uint32_t>(stage) & 255u) << 16 | (static_cast<uint32_t>(players) & 255u) << 8 | (static_cast<uint32_t>(items + 1) & 255u);
}
inline uint32_t MsaaScreenId(int kind) { return 2u << 24 | (static_cast<uint32_t>(kind) & 255u) << 16; }

struct MsaaPolicy {
    static constexpr float kBudgetMs = 14.5f; // a picture above this does not hold 60 with the display's own jitter
    static constexpr float kScale4 = 1.15f;   // 4x / 2x, as measured (Max Quality)
    static constexpr float kReachMs = 15.5f;  // (Max Quality) 2x is worth it when it is predicted under this
    static constexpr float kHeavyMs = 31.f;   // (Max Quality) above this 4x costs the 30 as well
    static constexpr float kSplitMs = 0.3f;   // each depth load or store of a split picture moves twice the memory at 4x
    static constexpr float kAutoScale4 = 1.20f; // (Auto 60) 4x / 2x, on the high side
    static constexpr float kAutoUpMs = 14.0f; // (Auto 60) the predicted worst stretch at 4x must stay under this
    static constexpr float kAutoRetryMs = 12.5f; // ... under this after a failure
    static constexpr float kLateMs = 15.8f;   // (Auto 60) a picture over this is as good as late
    static constexpr int kSettle = 8;         // pictures ignored after a scene change or a step (still in flight with the old level, first use of programs)
    static constexpr int kSkip = 120;         // pictures of a scene that do not count for its result (loads, shader compiles, fades)
    static constexpr int kSkipLate = 45;      // ... for the step down (the pictures drawn behind the loading screen)
    static constexpr int kAutoPics = 1200;    // measured pictures (20 s) needed for a result
    static constexpr int kOverPics = 12;
    static constexpr int kLatePics = 2;
    static constexpr int kScenes = 256;
    static constexpr int kFile = 1;           // gxm_msaa.txt's version: older results are dropped

    struct Entry { uint32_t id = 0; uint16_t at4 = 0; uint8_t hold = 0, fails = 0; } tab[kScenes];  // at4: worst stretch predicted or seen at 4x (tenths of a ms); hold: 0 not known, 2, 4
    uint32_t cur = 0;
    int level = 2;                            // what the scene is meant to run at now
    int maxLevel = 4;                         // 2 without the memory for 4x
    int seen = 0, settle = 0, measured = 0, over = 0, late = 0;
    bool quality = false;                     // Max Quality's rules; set before the first scene
    bool start4 = false;                      // Auto 60: scenes start at 4x
    bool stepped = false;                     // this visit has had its step down
    bool dirty = false;                       // results to write to the card
    float ema = 0.f, fast = 0.f, splitEma = 0.f, peak = 0.f, peakPred = 0.f;

    bool idle() const { return maxLevel < 4; }          // nothing to decide: no need to time the GPU

    const Entry* find(uint32_t id) const {
        for (int i = 0; i < kScenes; ++i) {
            const Entry& e = tab[(id * 2654435761u + static_cast<uint32_t>(i)) % kScenes];
            if (e.id == id) return &e;
            if (e.id == 0) return nullptr;
        }
        return nullptr;
    }
    Entry& entry(uint32_t id) {
        for (int i = 0; i < kScenes; ++i) {
            Entry& e = tab[(id * 2654435761u + static_cast<uint32_t>(i)) % kScenes];
            if (e.id == id) return e;
            if (e.id == 0) { e.id = id; return e; }
        }
        Entry& e = tab[id * 2654435761u % kScenes];
        e = Entry{}; e.id = id;                          // table full: the other scene's result is dropped, never inherited
        return e;
    }
    // is a at least as heavy as b? (the same stage with as many fighters and items, or more)
    static bool covers(uint32_t a, uint32_t b) {
        if (a == b) return true;
        return a >> 24 == 1u && a >> 16 == b >> 16 && (a >> 8 & 255u) >= (b >> 8 & 255u) && (a & 255u) >= (b & 255u);
    }
    int start(uint32_t id) const {
        if (maxLevel < 4) return 2;
        if (quality) { const Entry* e = find(id); return e && e->hold == 2 ? 2 : 4; }
        bool good = start4, bad = false;
        for (const Entry& e : tab) {
            if (!e.id || !e.hold) continue;
            if (e.hold == 4 && covers(e.id, id)) good = true;
            if (e.hold == 2 && covers(id, e.id) && (e.fails || !start4)) bad = true;
        }
        return good && !bad ? 4 : 2;
    }
    void restart(int lv) { level = lv; settle = 0; measured = 0; over = 0; late = 0; ema = fast = splitEma = peak = peakPred = 0.f; }

    // One measured picture, drawn with `samples`; `splits`: its depth loads + stores. Returns the level the scene should have now (== level: no change).
    int picture(float gpuMs, int samples, float splits = 0.f) {
        if (!cur || idle()) return level;
        ++seen;
        if (samples != level || ++settle <= kSettle) return level;      // (drawn before the last step)
        const bool bad = gpuMs > kBudgetMs;
        late = gpuMs > kLateMs && seen > kSkipLate ? late + 1 : 0;
        if (gpuMs > 40.f) gpuMs = 40.f;                                  // (one hitch must not fill the averages)
        fast = measured ? fast + (gpuMs - fast) / 6.f : gpuMs;
        ema = measured ? ema + (gpuMs - ema) / 16.f : gpuMs;
        splitEma = measured ? splitEma + (splits - splitEma) / 16.f : splits;
        ++measured;
        over = seen <= kSkipLate ? 0 : bad ? over + 1 : (over > 0 ? over - 1 : 0);
        if (level == 4 && (over >= kOverPics || (!quality && late >= kLatePics))) {
            const float at2 = fast / kScale4;
            if (over > 2 * kOverPics) over = 2 * kOverPics;              // (a scene that stays at 4x however heavy: a lighter stretch is noticed soon)
            if (quality && at2 > kReachMs && fast <= kHeavyMs) return level;
            Entry& e = entry(cur);
            e.hold = 2;
            if (e.fails < 2) ++e.fails;
            note(e, fast);
            stepped = true; dirty = true;
            restart(2);
            return level;
        }
        if (seen > kSkip && measured >= 30) {
            if (ema > peak) peak = ema;
            const float pred = level == 4 ? ema : ema * kAutoScale4 + splitEma * kSplitMs;
            if (pred > peakPred) peakPred = pred;
        }
        return level;
    }
    static void note(Entry& e, float ms) { const int t = static_cast<int>(ms * 10.f + 0.5f); if (t > e.at4) e.at4 = static_cast<uint16_t>(t); }
    // The visit that ends: its result (Auto 60). The worst visit counts, so a scene that was too heavy once is not taken for light after a quiet match.
    void leave() {
        if (!cur || quality || idle() || stepped || measured < kAutoPics) return;
        Entry& e = entry(cur);
        const Entry was = e;
        if (level == 2 && e.fails == 1 && peakPred <= kAutoRetryMs) { e.hold = 4; e.at4 = 0; }          // (the one second try; its failure brings fails to 2)
        else if (e.fails) return;
        note(e, peakPred);
        if (level == 2 && !e.fails) e.hold = e.at4 <= static_cast<int>(kAutoUpMs * 10.f) ? 4 : 2;
        if (e.hold != was.hold || e.at4 != was.at4) dirty = true;
    }
    // A new scene (id != 0); returns the level it starts at.
    int enter(uint32_t id) {
        leave();
        cur = id; seen = 0; stepped = false;
        const int lv = start(id);
        restart(lv);
        return lv;
    }
    // The level asked for cannot be had now (no memory, no room for its programs): stay at `now` in this scene. Max Quality does not ask for it there again.
    void refused(int now) {
        restart(now);
        stepped = true;
        if (cur && quality) entry(cur).hold = static_cast<uint8_t>(now);
    }

    // gxm_msaa.txt: a line for each scene with a result. Returns the characters written (without the 0).
    size_t text(char* out, size_t n) const {
        size_t at = 0;
        auto add = [&](int k) { if (k > 0 && at + static_cast<size_t>(k) < n) at += static_cast<size_t>(k); else if (at < n) out[at] = 0; };
        if (n) out[0] = 0;
        add(std::snprintf(out, n, "melee-hd msaa %d\n", kFile));
        for (const Entry& e : tab)
            if (e.id && e.hold) add(std::snprintf(out + at, n - at, "%08x %u %u %u\n", static_cast<unsigned>(e.id), e.hold, e.fails, e.at4));
        return at;
    }
    bool read(const char* s) {
        int v = 0;
        if (!s || std::sscanf(s, "melee-hd msaa %d", &v) != 1 || v != kFile) return false;
        while (*s) {
            while (*s && *s != '\n') ++s;
            if (*s) ++s;
            unsigned id, hold, fails, at4;
            if (std::sscanf(s, "%8x %u %u %u", &id, &hold, &fails, &at4) != 4) continue;
            if (!id || (hold != 2 && hold != 4) || fails > 2 || at4 > 65535u) continue;
            Entry& e = entry(id);
            e.hold = static_cast<uint8_t>(hold); e.fails = static_cast<uint8_t>(fails); e.at4 = static_cast<uint16_t>(at4);
        }
        return true;
    }
};

} } // namespace vgx::gxm
