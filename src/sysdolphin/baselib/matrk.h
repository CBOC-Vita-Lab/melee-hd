#ifndef SYSDOLPHIN_BASELIB_MATRK_H
#define SYSDOLPHIN_BASELIB_MATRK_H

/* Material write tracking: who changed a material, texture, image description, palette, LOD or pixel-engine object since the native material
 * cache (mobj.c) last compared it.  Without it every draw compares some twenty cache lines to find that nothing changed.
 *
 * THE RULE: code that writes a field marked HSD_MATRK (mobj.h, tobj.h) calls HSD_MatTouch() with the object that holds the field, in the same
 * function.  tools/matrk/audit.sh makes the compiler list every such write and tools/matrk/check.py fails on one without its call.
 *
 * A touch adds one to a counter picked by the object's address; the cache keeps the sum of its objects' counters.  Counters only grow, so an
 * equal sum means that none of them moved; two objects sharing a counter only cost a comparison that was not needed.  Touches from the two
 * threads that animate fighters may lose an addition, never the change: each stores the value it read plus one, so the counter ends above
 * what it was before (the sums are taken and compared during the draw, when nobody animates). */
#include <stdint.h>

#define HSD_MATRK_BITS 10
extern uint32_t g_hsd_matrk[1u << HSD_MATRK_BITS];
extern uint32_t g_hsd_matrk_all;
extern int g_hsd_matrk_mode;    /* MELEE_MATRK (mobj.c): 0 off, 1 on, 2 on and checked against the complete comparison */
void hsd_matrk_begin(void);     /* once a picture, before the draw walk: reads the switch, logs the counters (test builds) */

static inline unsigned HSD_MatBucket(const void* obj)
{
    return (((uint32_t) (uintptr_t) obj >> 2) * 2654435761u) >> (32 - HSD_MATRK_BITS);
}
static inline void HSD_MatTouch(const void* obj)
{
    uint32_t* c = &g_hsd_matrk[HSD_MatBucket(obj)];
    __atomic_store_n(c, __atomic_load_n(c, __ATOMIC_RELAXED) + 1u, __ATOMIC_RELAXED);
}
/* lhs = val, a field of *obj; a touch only when the value is another one (an animation that holds its value is no change). */
#define HSD_MatSet(obj, lhs, val)                                                                                                          \
    do {                                                                                                                                   \
        __typeof__(lhs) hsd_mat_v = (val);                                                                                                 \
        if ((lhs) != hsd_mat_v) {                                                                                                          \
            HSD_MatTouch(obj);                                                                                                             \
        }                                                                                                                                  \
        (lhs) = hsd_mat_v;                                                                                                                 \
    } while (0)
/* Anything may have changed (state put back from a snapshot). */
static inline void HSD_MatTouchAll(void)
{
    g_hsd_matrk_all++;
}

#endif
