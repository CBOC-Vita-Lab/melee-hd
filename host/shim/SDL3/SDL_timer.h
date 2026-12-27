// Host shim: the few SDL timer calls src/pc/os.c uses, over POSIX.
#pragma once
#include <stdint.h>
#include <time.h>
#ifdef __cplusplus
extern "C" {
#endif
static inline uint64_t SDL_GetTicksNS(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static inline uint64_t SDL_GetTicks(void) { return SDL_GetTicksNS() / 1000000ull; }
static inline void SDL_DelayNS(uint64_t ns) {
    struct timespec ts = {(time_t)(ns / 1000000000ull), (long)(ns % 1000000000ull)};
    nanosleep(&ts, 0);
}
static inline void SDL_DelayPrecise(uint64_t ns) { SDL_DelayNS(ns); }
static inline void SDL_Delay(uint32_t ms) { SDL_DelayNS((uint64_t)ms * 1000000ull); }
#ifdef __cplusplus
}
#endif
