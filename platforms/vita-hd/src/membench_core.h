/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The measuring kernels of the memory micro-benchmark (membench.c), portable C so that tests/membench_test.c can check them on the host.
 *
 * Every latency walk is READ-ONLY and needs no list written into the memory under test, so it can also run over the game's own heap, the program's
 * code and other memory that is in use.  The next address is a full-period generator over a power-of-two number of slots; the value that was loaded
 * is folded in as zero, so the next address waits for the load (a true dependent chain) and the hardware prefetcher sees no stride. */
#ifndef MELEE_MEMBENCH_CORE_H
#define MELEE_MEMBENCH_CORE_H

#include <stdint.h>

#define MB_LINE 32u
#define MB_PAGE 4096u
/* a % 4 == 1 and c odd: full period for every power of two (Hull-Dobell) */
#define MB_LCG_A 0x41C64E6Du
#define MB_LCG_C 0x3039u

static inline uint32_t mb_next(uint32_t x) { return x * MB_LCG_A + MB_LCG_C; }

/* Byte offset of slot i.  shift 5, offmask 0: a dense set of lines.  shift 12, offmask 0xFE0: one line in each 4 KiB page, on lines that spread
 * over the L1 sets (page bit 0 gives the set's top bit), so the two walks load the same caches and differ only in the pages they touch. */
static inline uint32_t mb_offset(uint32_t i, uint32_t shift, uint32_t offmask) { return (i << shift) + (((i >> 1) * MB_LINE) & offmask); }

/* `steps` dependent loads over `slots` (a power of two) slots.  *state goes on from call to call: a long run never repeats early. */
__attribute__((noinline)) static uint32_t mb_chase(const uint8_t* base, uint32_t slots, uint32_t shift, uint32_t offmask, uint32_t steps, uint32_t* state)
{
    const uint32_t mask = slots - 1u;
    uint32_t x = *state, zero = 0, v = 0;
    __asm__ volatile("" : "+r"(zero));   /* the compiler must not know that it is zero */
    while (steps--) {
        x = mb_next(x) + (v & zero);
        v = *(const volatile uint32_t*) (base + mb_offset(x & mask, shift, offmask));
    }
    *state = x;
    return v;
}

/* The same walk with independent addresses and a hint `ahead` lines before each load: how many misses the core can have in flight. */
__attribute__((noinline)) static uint32_t mb_scatter(const uint8_t* base, uint32_t slots, uint32_t steps, uint32_t ahead, uint32_t* state)
{
    const uint32_t mask = slots - 1u;
    uint32_t x = *state, y = x, sum = 0, k;
    for (k = 0; k < ahead; ++k) y = mb_next(y);
    if (ahead == 0) {
        while (steps--) {
            x = mb_next(x);
            sum += *(const volatile uint32_t*) (base + ((x & mask) << 5));
        }
    } else {
        while (steps--) {
            x = mb_next(x);
            y = mb_next(y);
            __builtin_prefetch(base + ((y & mask) << 5), 0, 3);
            sum += *(const volatile uint32_t*) (base + ((x & mask) << 5));
        }
    }
    *state = x;
    return sum;
}

/* What the page walk adds per access (cycles x 10; page walk minus dense walk) over 512 and over 4096 pages of 4 KiB says how the block is mapped:
 * the main TLB has 128 entries, so 512 small pages miss it, 4096 small pages = 256 pages of 64 KiB miss it too, and 16 sections of 1 MiB never do. */
enum { MB_PAGES_UNKNOWN = 0, MB_PAGES_4K = 1, MB_PAGES_64K = 2, MB_PAGES_1M = 3 };
static inline int mb_classify(int extra512, int extra4096, int walk)
{
    if (extra512 >= walk) return MB_PAGES_4K;
    if (extra4096 >= walk) return MB_PAGES_64K;
    if (extra4096 >= -walk && extra512 >= -walk) return MB_PAGES_1M;
    return MB_PAGES_UNKNOWN;
}
static inline const char* mb_pages_name(int c)
{
    return c == MB_PAGES_4K ? "4 KiB" : c == MB_PAGES_64K ? "64 KiB" : c == MB_PAGES_1M ? "1 MiB or more" : "unclear";
}

#endif
