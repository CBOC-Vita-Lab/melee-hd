/* SPDX-License-Identifier: GPL-3.0-or-later */
/* membench_core.h: the walks visit every slot exactly once a period, stay inside the block and touch the pages they claim to; the page-size verdict;
 * and bigpages.c's config.txt reader (it runs before main, so it has its own). */
#include "../src/membench_core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int melee_bigpages_parse(const char* text, unsigned len, const char* key, int def);

static int bad;
#define CHECK(c, ...) do { if (!(c)) { ++bad; printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static void walk_check(uint32_t slots, uint32_t shift, uint32_t offmask, uint32_t bytes)
{
    uint8_t* seen = calloc(bytes / MB_LINE, 1);
    uint32_t x = 12345u, i, distinct = 0, pages = 0, sets[256] = { 0 }, worst = 0;
    for (i = 0; i < slots; ++i) {
        uint32_t off;
        x = mb_next(x);
        off = mb_offset(x & (slots - 1u), shift, offmask);
        CHECK(off + 4 <= bytes && off % MB_LINE == 0, "offset %u outside %u", off, bytes);
        if (!seen[off / MB_LINE]) ++distinct;
        seen[off / MB_LINE] = 1;
        if (++sets[(off / MB_LINE) & 255] > worst) worst = sets[(off / MB_LINE) & 255];
    }
    CHECK(distinct == slots, "%u slots, %u distinct lines", slots, distinct);
    for (i = 0; i < bytes / MB_PAGE; ++i) if (memchr(seen + i * 128, 1, 128)) ++pages;
    if (shift == 12) CHECK(pages == slots, "%u slots on %u pages", slots, pages);
    /* both walks must fit the L1 (256 sets, 4 ways) the same way, or the difference would be cache misses and not page walks */
    if (slots <= 1024) CHECK(worst <= (slots + 255) / 256, "%u slots, shift %u: %u lines in one L1 set", slots, shift, worst);
    free(seen);
}

int main(void)
{
    static uint8_t mem[1 << 16] __attribute__((aligned(4096)));
    uint32_t st = 1, a, b;
    unsigned n;
    for (n = 16; n <= 4096; n *= 2) {
        walk_check(n, 5, 0, n * MB_LINE);
        walk_check(n, 12, 0xFE0u, n * MB_PAGE);
    }
    walk_check(1u << 20, 5, 0, 32u << 20);
    /* the kernels end in the state the generator says, whatever is in the memory */
    memset(mem, 0xA5, sizeof mem);
    mb_chase(mem, 2048, 5, 0, 1000, &st);
    for (a = 1, n = 0; n < 1000; ++n) a = mb_next(a);
    CHECK(st == a, "chase state %08x, want %08x", st, a);
    st = 1;
    mb_scatter(mem, 2048, 1000, 0, &st);
    b = st;
    st = 1;
    mb_scatter(mem, 2048, 1000, 8, &st);
    CHECK(b == a && st == a, "scatter state");
    CHECK(mb_classify(400, 450, 150) == MB_PAGES_4K, "4K");
    CHECK(mb_classify(20, 400, 150) == MB_PAGES_64K, "64K");
    CHECK(mb_classify(20, 30, 150) == MB_PAGES_1M, "1M");
    {
        const char t[] = "# x\r\nMELEE_HEAP_PAGES=1\nGXV_A=2\n  MELEE_HEAP_PAGES=16\r\nMELEE_HEAP_PAGESX=3\n";
        CHECK(melee_bigpages_parse(t, sizeof t - 1, "MELEE_HEAP_PAGES", 0) == 16, "last line wins");
        CHECK(melee_bigpages_parse(t, 24, "MELEE_HEAP_PAGES", 0) == 1, "cut text");
        CHECK(melee_bigpages_parse("MELEE_HEAP_PAGES=", 17, "MELEE_HEAP_PAGES", 0) == 0, "empty value = default");
        CHECK(melee_bigpages_parse("#MELEE_HEAP_PAGES=16", 20, "MELEE_HEAP_PAGES", 0) == 0, "comment");
        CHECK(melee_bigpages_parse("", 0, "MELEE_HEAP_PAGES", 0) == 0, "no text");
    }
    printf("membench_test: %s\n", bad ? "FAILED" : "ok");
    return bad != 0;
}
