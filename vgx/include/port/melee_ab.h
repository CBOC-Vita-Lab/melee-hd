// In-process A/B arms (test builds only): one launch plays the same seeded match again and again and changes switches between matches, so one
// console session compares many settings without a relaunch each.  Implementation: src/melee/gm/gmvsmode.c (debug VS loop).
//
//   MELEE_BOOT_SCENE=vs  MELEE_DEBUG_VS=cpu4  MELEE_DEBUG_VS_LOOP=<matches>  MELEE_DEBUG_VS_TIME=<seconds>  MELEE_DEBUG_VS_ITEMS=4
//   MELEE_AB0=-   MELEE_AB1=GXV_X=1   MELEE_AB2=GXV_X=1;GXV_Y=2     one arm per line, assignments separated by ';', "-" = the defaults
//   (or all in one value, up to 127 characters: MELEE_AB=GXV_X=0|GXV_X=1)
//   MELEE_AB_STAGES=2,31                            StKind list; every arm plays stage 1, then every arm plays stage 2, ... then again
//   MELEE_AB_SEED=1592594996                        the same random seed at the start of every match (default: this value)
// Log: "[AB] match m/n arm a stage s seed x: <assignments>" at every match start; the analyzer splits the run at these lines.
//
// A switch takes part when its reader notices the change.  Any getenv made per match does already.  A cached knob should use one of:
//   C++:  static port::AbKnob k("GXV_X", 1);   if (k.get()) ...     release builds: read once, then a plain int
//   C:    static int v; static unsigned g;  if (melee_ab_changed(&g)) v = read_switch();
// Latch it once per picture (or per match) where a change in the middle of a picture would be wrong; the generation only moves between matches,
// while the next match is being built.  A switch that decides start-up allocations cannot take part: note it as "needs a boot".
#pragma once

#ifdef __cplusplus
extern "C" {
#endif
#if defined(MELEE_VITA_RELEASE)
static inline unsigned melee_ab_generation(void) { return 1; }
#else
extern volatile unsigned melee_ab_gen;          // 1 at start, +1 whenever an arm was applied
static inline unsigned melee_ab_generation(void) { return melee_ab_gen; }
#endif
// true the first time and after every change; stores the generation seen
static inline int melee_ab_changed(unsigned* seen) {
    const unsigned g = melee_ab_generation();
    if (*seen == g) return 0;
    *seen = g;
    return 1;
}
#ifdef __cplusplus
}
#include <cstdlib>
namespace port {
class AbKnob {
public:
    constexpr AbKnob(const char* name, int def) : name_(name), def_(def) {}
    int get() {
        const unsigned g = melee_ab_generation();
        if (__builtin_expect(seen_ != g, 0)) {
            const char* e = std::getenv(name_);
            value_ = (e && *e) ? static_cast<int>(std::strtol(e, nullptr, 0)) : def_;
            seen_ = g;
        }
        return value_;
    }
private:
    const char* name_;
    int def_;
    int value_ = 0;
    unsigned seen_ = 0;
};
}  // namespace port
#endif
