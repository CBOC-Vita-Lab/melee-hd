/* gx_ring_limit.h - how much of a native packet segment is used before the writer goes on in the other one (gx_fifo_gc.c).
 *
 * The two segments are 2 MiB each and hold several pictures, so every picture was written to memory last touched some pictures (and up to 4 MiB of
 * other packets) ago: out of the 2 MiB L2 cache, each line a trip to RAM on the game's core.  Going back to the other segment sooner writes into lines
 * that are still cached.  A segment is only reused when the front end is done with it (gxglue_pipe_acquire), whatever the limit; a limit under about one
 * picture would make the game wait for the front end, so the automatic limit is one and a half times the biggest recent picture.
 *   MELEE_HSDN_SEG_KIB = 0 whole segments (default, as before)   n: n KiB (at least 64)   -1: automatic */
#ifndef GX_RING_LIMIT_H
#define GX_RING_LIMIT_H
#include <stdint.h>

#define GX_RING_MIN (64u << 10)
#define GX_RING_WINDOW 64u
typedef struct GxRingLimit {
    uint32_t cap, limit;
    int mode;
    uint32_t peak, last_peak, pics;   /* the biggest picture of this window and of the one before */
} GxRingLimit;

static inline uint32_t gx_ring_clamp(const GxRingLimit* r, uint32_t v)
{
    if (v < GX_RING_MIN) v = GX_RING_MIN;
    return v > r->cap ? r->cap : v;
}
static inline void gx_ring_set(GxRingLimit* r, uint32_t cap, int mode)
{
    r->cap = cap;
    r->mode = mode;
    r->limit = mode == 0 ? cap : mode > 0 ? gx_ring_clamp(r, mode >= (int) (cap >> 10) ? cap : (uint32_t) mode << 10) : gx_ring_clamp(r, 512u << 10);
    r->peak = r->last_peak = r->pics = 0;
}
/* the end of a picture that put `bytes` into the segments */
static inline void gx_ring_picture(GxRingLimit* r, uint32_t bytes)
{
    uint32_t p;
    if (bytes > r->peak) r->peak = bytes;
    p = r->peak > r->last_peak ? r->peak : r->last_peak;
    if (r->mode < 0) r->limit = gx_ring_clamp(r, p > r->cap / 2 ? r->cap : (p + p / 2 + 0xFFFFu) & ~0xFFFFu);
    if (++r->pics >= GX_RING_WINDOW) { r->last_peak = r->peak; r->peak = 0; r->pics = 0; }
}
/* whether `bytes` more at `pos` belong into the other segment; a packet bigger than the limit still gets an empty segment to itself */
static inline int gx_ring_switch(const GxRingLimit* r, uint32_t pos, uint32_t bytes)
{
    return pos + bytes > r->cap || (pos != 0 && pos + bytes > r->limit);
}
/* Fetch a line for writing.  GCC turns __builtin_prefetch(p, 1) into a plain PLD for -mcpu=cortex-a9; the console's MPCore has PLDW, which also takes
 * the line away from the front end's core that read it last. */
static inline void gx_ring_fetch(const void* p)
{
#if defined(__vita__) && defined(__arm__)
    __asm__ volatile(".arch_extension mp\n\tpldw [%0]" : : "r"(p));
#else
    __builtin_prefetch(p, 1, 3);
#endif
}
#endif
