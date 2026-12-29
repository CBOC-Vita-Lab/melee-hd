// The back end's one large-copy loop: cached main memory -> memory the GPU reads (uncached LPDDR or video memory).
// The sources (vertex arena, decoded texels) were written by another core and are mostly out of the cache by the time the back end reads them. The Cortex-A9 has
// 32-byte cache lines; the loop used until 22 Dec moved 64 bytes a turn and prefetched ONE line a turn, so every second line was waited for (measured on the
// console: 141-224 MB/s for the vertex arena). This one asks for both lines.
//   GXM_COPY=0         the old loop (one line a turn)
//   GXM_COPY_PLD=<n>   how far ahead, in bytes (default 256)
#pragma once
#include "gxm_test_env.h"
#include <cstdint>
#include <cstdlib>
#include <cstring>
#if defined(__ARM_NEON) || defined(__ARM_NEON__)
#include <arm_neon.h>
#endif

namespace vgx { namespace gxm {
struct CopyCfg {
    int mode = 1;
    uint32_t ahead = 256;
    CopyCfg() {
        if (const char* e = ML_TEST_ENV("GXM_COPY")) mode = std::atoi(e);
        if (const char* e = ML_TEST_ENV("GXM_COPY_PLD")) { const int v = std::atoi(e); if (v >= 32 && v <= 2048) ahead = static_cast<uint32_t>(v) & ~31u; }
    }
};
inline const CopyCfg& CopyConfig() { static const CopyCfg c; return c; }

inline void WriteCombineCopyEx(void* dst, const void* src, size_t bytes, int mode, uint32_t ahead) {
#if defined(__arm__) && (defined(__ARM_NEON) || defined(__ARM_NEON__))
    uint8_t* d = static_cast<uint8_t*>(dst);
    const uint8_t* s = static_cast<const uint8_t*>(src);
    if (bytes >= 64u) {
        size_t head = (32u - (reinterpret_cast<uintptr_t>(d) & 31u)) & 31u;
        if (head != 0u) {
            bytes -= head;
            while (head != 0u && (reinterpret_cast<uintptr_t>(d) & 3u) != 0u) { *d++ = *s++; --head; }
            while (head >= 4u) {
                uint32_t w;
                std::memcpy(&w, s, 4u);
                std::memcpy(d, &w, 4u);
                d += 4u; s += 4u; head -= 4u;
            }
            while (head != 0u) { *d++ = *s++; --head; }
        }
        size_t n = bytes >> 6;
        bytes &= 63u;
        if (n != 0u) {
            if (mode == 0) { ahead = 256u; }
            const uint32_t second = mode == 0 ? ahead : ahead + 32u;      // (the old loop: the same line twice)
            __asm__ volatile(
                "1:\n\t"
                "pld [%[s], %[a]]\n\t"
                "pld [%[s], %[b]]\n\t"
                "vld1.32 {d16, d17, d18, d19}, [%[s]]!\n\t"
                "vld1.32 {d20, d21, d22, d23}, [%[s]]!\n\t"
                "subs %[n], %[n], #1\n\t"
                "vst1.64 {d16, d17, d18, d19}, [%[d] :256]!\n\t"
                "vst1.64 {d20, d21, d22, d23}, [%[d] :256]!\n\t"
                "bne 1b\n\t"
                : [s] "+r"(s), [d] "+r"(d), [n] "+r"(n)
                : [a] "r"(ahead), [b] "r"(second)
                : "d16", "d17", "d18", "d19", "d20", "d21", "d22", "d23", "cc", "memory");
        }
    }
    while (bytes >= 4u) {
        uint32_t w;
        std::memcpy(&w, s, 4u);
        std::memcpy(d, &w, 4u);
        d += 4u; s += 4u; bytes -= 4u;
    }
    while (bytes != 0u) { *d++ = *s++; --bytes; }
#else
    (void)mode; (void)ahead;
    if (bytes != 0u) std::memcpy(dst, src, bytes);
#endif
}
inline void WriteCombineCopy(void* dst, const void* src, size_t bytes) {
    const CopyCfg& c = CopyConfig();
    WriteCombineCopyEx(dst, src, bytes, c.mode, c.ahead);
}
} } // namespace vgx::gxm
