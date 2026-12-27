// stagelook (Melee HD): what the renderer may do better on a stage because the game says which stage is starting.
//
// The game thread calls vgx_melee_match(stage kind, players, item frequency) when a match scene is entered and (0, 0, 0) when a scene is left
// (gmvs.c, gm_1A3F.c; weak there, so a build without vgx links). Two readers:
//
//   GXV_STAGE_MSAA (back end)   more samples for the EFB on stages with GPU time to spare. The change is made between two pictures while the match is
//                               loading and undone when the match is left, never during a match:
//                                 0 (default)  every stage has GXV_RENDER_MSAA's samples
//                                 1            4 samples on the stages of kRoomy (measured GPU headroom), GXV_RENDER_MSAA's on the others
//                                 4            4 samples on every stage (the A/B arm that measures the headroom)
//                               Only over a 2x picture: Off, 4x and Low Latency are the player's and stay as they are. Costs 4 MiB of video memory
//                               (a depth buffer of 4 instead of 2 samples at 960x544; the colour samples live in the GPU's tile memory).
//   Loading() (front end)       the first pictures of a match: textures get their mip chains there (vgx_texcache.cpp GXV_AUTOMIP), not in play.
#pragma once
#include <atomic>
#include <cstdint>

namespace vgx::stagelook {
struct Match { std::atomic<int> stage{0}, players{0}, items{0}; std::atomic<uint32_t> serial{0}; };
inline Match g_match;

inline void Enter(int stage, int players, int items) {
    g_match.stage.store(stage, std::memory_order_relaxed);
    g_match.players.store(players, std::memory_order_relaxed);
    g_match.items.store(items, std::memory_order_relaxed);
    g_match.serial.fetch_add(1, std::memory_order_release);
}

// StKind values (src/melee/gr/forward.h) whose GPU time leaves room for 4 samples with four fighters. Filled from the console's numbers
// (GXV_GPU_SCENES=2 with the arms GXV_STAGE_MSAA=0 / 4): a stage belongs here when its busiest 2 s window stays under 12.5 ms at 4 samples.
inline bool Roomy(int stage) {
    switch (stage) {
    case 31: // Battlefield
    case 32: // Final Destination
        return true;
    default:
        return false;
    }
}
// The EFB's samples for the match (base: GXV_RENDER_MSAA; top: what the platform can do).
inline int Samples(int mode, int base, int top, int stage) {
    if (mode <= 0 || base != 2 || top < 4 || stage <= 0) return base;
    return mode >= 4 || Roomy(stage) ? 4 : base;
}

// (front end thread) whether a match was entered at most `pictures` front-end pictures ago: its load, the covered screen, "Ready". False in menus.
inline bool Loading(uint64_t picture, uint64_t pictures) {
    static uint32_t seen = 0;
    static uint64_t since = 0;
    const uint32_t s = g_match.serial.load(std::memory_order_acquire);
    if (s != seen) { seen = s; since = picture; }
    return g_match.stage.load(std::memory_order_relaxed) != 0 && picture - since < pictures;
}
} // namespace vgx::stagelook
