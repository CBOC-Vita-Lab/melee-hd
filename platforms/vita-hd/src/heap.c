/* SPDX-License-Identifier: GPL-3.0-or-later */
/* 32-byte aligned O(1) segregated-bin / boundary-tag Dolphin arena heap for Vita. */
#include <psp2/kernel/threadmgr.h>
#include <dolphin/os.h>

#include <stdint.h>
#include <string.h>

#include "heap.h"
#include "vita_renderer_link.h"

#define HEAP_ALIGNMENT   32u
#define HEAP_CELL_HEADER 32u
#define HEAP_MIN_CELL    64u

#define HEAP_SL_BITS     2u
#define HEAP_SL_COUNT    (1u << HEAP_SL_BITS)
#define HEAP_FL_MIN_BIT  6
#define HEAP_FL_COUNT    22
#define HEAP_MAX_REGIONS 8u

#define CELL_PREV_FREE   (1u << 0)
#define CELL_IS_LAST     (1u << 1)

typedef struct HeapDesc HeapDesc;

#if UINTPTR_MAX > 0xffffffffu
/* 64-bit hosts: the same 32-byte header with wider pointers. */
typedef struct HeapCell {
    struct HeapCell* prev;
    struct HeapCell* next;
    HeapDesc* owner;
    s32 size;
    u32 flags;
} HeapCell;
#else
typedef struct HeapCell {
    struct HeapCell* prev;
    struct HeapCell* next;
    s32 size;
    HeapDesc* owner;
    u32 flags;
    u8 padding[12];
} HeapCell;
#endif

typedef struct HeapRegion {
    u8* start;
    u8* end;
} HeapRegion;

struct HeapDesc {
    s32 size;
    s32 free_bytes;
    u32 fl_bitmap;
    u8 sl_bitmap[HEAP_FL_COUNT];
    HeapCell* bins[HEAP_FL_COUNT][HEAP_SL_COUNT];
    u32 region_count;
    HeapRegion regions[HEAP_MAX_REGIONS];
};

_Static_assert(sizeof(HeapCell) == HEAP_CELL_HEADER, "heap cell ABI");

volatile OSHeapHandle __OSCurrHeap = -1;
static HeapDesc* s_heaps;
static s32 s_heap_count;
static u8* s_heap_arena_start;
static u8* s_heap_arena_end;

static SceKernelLwMutexWork s_heap_lock;
static int s_heap_lock_ready;
static void heap_lock(void)
{
    if (s_heap_lock_ready) sceKernelLockLwMutex(&s_heap_lock, 1, NULL);
}
static void heap_unlock(void)
{
    if (s_heap_lock_ready) sceKernelUnlockLwMutex(&s_heap_lock, 1);
}

static uintptr_t round_up(uintptr_t value)
{
    return (value + HEAP_ALIGNMENT - 1u) & ~(uintptr_t) (HEAP_ALIGNMENT - 1u);
}

static uintptr_t round_down(uintptr_t value)
{
    return value & ~(uintptr_t) (HEAP_ALIGNMENT - 1u);
}

static BOOL valid_heap(OSHeapHandle heap)
{
    return s_heaps != NULL && heap >= 0 && heap < s_heap_count &&
           s_heaps[heap].size >= 0;
}

static inline void cell_write_footer(HeapCell* cell)
{
    *((u32*) ((u8*) cell + (u32) cell->size - sizeof(u32))) = (u32) cell->size;
}

static inline u32 cell_read_prev_size(const HeapCell* cell)
{
    return *((const u32*) ((const u8*) cell - sizeof(u32)));
}

static void mapping_insert(u32 size, int* fl, int* sl)
{
    int b, f;
    if (size < HEAP_MIN_CELL) size = HEAP_MIN_CELL;
    b = 31 - __builtin_clz(size);
    f = b - HEAP_FL_MIN_BIT;
    if (f >= HEAP_FL_COUNT) {
        *fl = HEAP_FL_COUNT - 1;
        *sl = (int) (HEAP_SL_COUNT - 1u);
        return;
    }
    *fl = f;
    *sl = (int) ((size >> (b - (int) HEAP_SL_BITS)) - (1u << HEAP_SL_BITS));
}

static void mapping_search(u32 size, int* fl, int* sl)
{
    int b, f;
    u32 mask, rounded;
    if (size < HEAP_MIN_CELL) size = HEAP_MIN_CELL;
    b = 31 - __builtin_clz(size);
    f = b - HEAP_FL_MIN_BIT;
    if (f >= HEAP_FL_COUNT) {
        *fl = HEAP_FL_COUNT - 1;
        *sl = (int) (HEAP_SL_COUNT - 1u);
        return;
    }
    mask = (1u << (b - (int) HEAP_SL_BITS)) - 1u;
    rounded = size + mask;
    if (rounded >= (2u << b)) {
        b++;
        f++;
        if (f >= HEAP_FL_COUNT) {
            *fl = HEAP_FL_COUNT - 1;
            *sl = (int) (HEAP_SL_COUNT - 1u);
            return;
        }
    }
    *fl = f;
    *sl = (int) ((rounded >> (b - (int) HEAP_SL_BITS)) - (1u << HEAP_SL_BITS));
}

static void bin_insert(HeapDesc* d, HeapCell* cell)
{
    int fl, sl;
    HeapCell* head;
    mapping_insert((u32) cell->size, &fl, &sl);
    head = d->bins[fl][sl];
    cell->prev = NULL;
    cell->next = head;
    if (head != NULL) head->prev = cell;
    d->bins[fl][sl] = cell;
    d->sl_bitmap[fl] |= (u8) (1u << sl);
    d->fl_bitmap |= (1u << fl);
    d->free_bytes += cell->size - (s32) HEAP_CELL_HEADER;
}

static void bin_remove(HeapDesc* d, HeapCell* cell)
{
    int fl, sl;
    mapping_insert((u32) cell->size, &fl, &sl);
    if (cell->prev != NULL) {
        cell->prev->next = cell->next;
    } else {
        d->bins[fl][sl] = cell->next;
        if (cell->next == NULL) {
            d->sl_bitmap[fl] &= (u8) ~(1u << sl);
            if (d->sl_bitmap[fl] == 0) {
                d->fl_bitmap &= ~(1u << fl);
            }
        }
    }
    if (cell->next != NULL) {
        cell->next->prev = cell->prev;
    }
    d->free_bytes -= cell->size - (s32) HEAP_CELL_HEADER;
}

static HeapCell* find_suitable_block(HeapDesc* d, u32 required)
{
    int fl, sl;
    u32 sl_map, fl_map;

    mapping_search(required, &fl, &sl);
    sl_map = (u32) d->sl_bitmap[fl] & (~0u << sl);
    if (sl_map != 0) {
        HeapCell* cand = d->bins[fl][__builtin_ctz(sl_map)];
        if ((u32) cand->size >= required) return cand;
    }

    fl_map = (fl + 1 < HEAP_FL_COUNT) ? (d->fl_bitmap & (~0u << (fl + 1))) : 0u;
    if (fl_map != 0) {
        int next_fl = __builtin_ctz(fl_map);
        int next_sl = __builtin_ctz((u32) d->sl_bitmap[next_fl]);
        return d->bins[next_fl][next_sl];
    }

    /* Rare low-memory / top-bin fallback: scan only the exact floor bin. */
    mapping_insert(required, &fl, &sl);
    for (HeapCell* c = d->bins[fl][sl]; c != NULL; c = c->next) {
        if ((u32) c->size >= required) return c;
    }
    return NULL;
}

#if defined(__vita__) && !defined(MELEE_VITA_RELEASE)
/* Console measurements, off unless config.txt asks: membench.c (MELEE_MEMBENCH=1), pmu_stats.c (MELEE_PMU=1).  Strong references: nothing else names
 * these files, and a weak one would not bring them in from the platform archive. */
extern void melee_membench_run(const void* heap_lo, const void* heap_hi);
extern void melee_pmu_start(void);
#endif

void* OSInitAlloc(void* arena_start, void* arena_end, int max_heaps)
{
    uintptr_t descriptor_end;
    s32 i;
    if (arena_start == NULL || arena_end == NULL || max_heaps <= 0) return NULL;
#if defined(__vita__) && !defined(MELEE_VITA_RELEASE)
    melee_membench_run(arena_start, arena_end);
    melee_pmu_start();
#endif
    s_heaps = arena_start;
    if (!s_heap_lock_ready &&
        sceKernelCreateLwMutex(&s_heap_lock, "melee heap",
                               SCE_KERNEL_MUTEX_ATTR_RECURSIVE | SCE_KERNEL_ATTR_THREAD_PRIO, 0, NULL) >= 0)
        s_heap_lock_ready = 1;
    s_heap_count = max_heaps;
    for (i = 0; i < s_heap_count; ++i) {
        memset(&s_heaps[i], 0, sizeof(HeapDesc));
        s_heaps[i].size = -1;
    }
    descriptor_end = round_up((uintptr_t) arena_start +
                              sizeof(HeapDesc) * (uintptr_t) max_heaps);
    s_heap_arena_start = (u8*) descriptor_end;
    s_heap_arena_end = (u8*) round_down((uintptr_t) arena_end);
    __OSCurrHeap = -1;
    return s_heap_arena_start < s_heap_arena_end ? s_heap_arena_start : NULL;
}

static OSHeapHandle OSCreateHeap_unlocked(void* start, void* end)
{
    uintptr_t first = round_up((uintptr_t) start);
    uintptr_t last = round_down((uintptr_t) end);
    OSHeapHandle heap;
    if (first < (uintptr_t) s_heap_arena_start ||
        last > (uintptr_t) s_heap_arena_end || last <= first ||
        last - first < HEAP_MIN_CELL)
        return -1;
    for (heap = 0; heap < s_heap_count; ++heap) {
        HeapDesc* d = &s_heaps[heap];
        HeapCell* cell;
        if (d->size >= 0) continue;
        memset(d, 0, sizeof(*d));
        cell = (HeapCell*) first;
        cell->prev = NULL;
        cell->next = NULL;
        cell->size = (s32) (last - first);
        cell->owner = NULL;
        cell->flags = CELL_IS_LAST;
        cell_write_footer(cell);
        d->size = cell->size;
        d->region_count = 1u;
        d->regions[0].start = (u8*) first;
        d->regions[0].end = (u8*) last;
        bin_insert(d, cell);
        return heap;
    }
    return -1;
}

static void OSDestroyHeap_unlocked(OSHeapHandle heap)
{
    if (!valid_heap(heap)) return;
    memset(&s_heaps[heap], 0, sizeof(HeapDesc));
    s_heaps[heap].size = -1;
    if (__OSCurrHeap == heap) __OSCurrHeap = -1;
}

static void* OSAllocFromHeap_unlocked(OSHeapHandle heap, u32 size)
{
    HeapDesc* descriptor;
    HeapCell* cell;
    u32 required, orig_size, flags;
    if (!valid_heap(heap) || size == 0) return NULL;
    if (size > (u32) INT32_MAX - HEAP_CELL_HEADER - HEAP_ALIGNMENT) return NULL;
    descriptor = &s_heaps[heap];
    required = (u32) round_up((uintptr_t) size + HEAP_CELL_HEADER);
    cell = find_suitable_block(descriptor, required);
    if (cell == NULL) return NULL;

    orig_size = (u32) cell->size;
    flags = cell->flags;
    bin_remove(descriptor, cell);

    if (orig_size >= required + HEAP_MIN_CELL) {
        HeapCell* remainder = (HeapCell*) ((u8*) cell + required);
        remainder->prev = NULL;
        remainder->next = NULL;
        remainder->size = (s32) (orig_size - required);
        remainder->owner = NULL;
        remainder->flags = flags & CELL_IS_LAST;
        cell_write_footer(remainder);
        if (!(remainder->flags & CELL_IS_LAST)) {
            HeapCell* after = (HeapCell*) ((u8*) remainder + remainder->size);
            after->flags |= CELL_PREV_FREE;
        }
        bin_insert(descriptor, remainder);
        cell->size = (s32) required;
        cell->flags = flags & ~CELL_IS_LAST;
    } else {
        if (!(flags & CELL_IS_LAST)) {
            HeapCell* after = (HeapCell*) ((u8*) cell + orig_size);
            after->flags &= ~CELL_PREV_FREE;
        }
    }
    cell->owner = descriptor;
    return (u8*) cell + HEAP_CELL_HEADER;
}

static size_t OSFreeToHeap_unlocked(OSHeapHandle heap, void* pointer)
{
    HeapDesc* descriptor;
    HeapCell* cell;
    size_t notify_size;
    if (!valid_heap(heap) || pointer == NULL) return 0;
    descriptor = &s_heaps[heap];
    cell = (HeapCell*) ((u8*) pointer - HEAP_CELL_HEADER);
    if (cell->owner != descriptor) return 0;
    notify_size = (size_t) (cell->size - (s32) HEAP_CELL_HEADER);
    cell->owner = NULL;

    if (!(cell->flags & CELL_IS_LAST)) {
        HeapCell* right = (HeapCell*) ((u8*) cell + cell->size);
        if (right->owner == NULL) {
            bin_remove(descriptor, right);
            cell->size += right->size;
            cell->flags = (cell->flags & ~CELL_IS_LAST) | (right->flags & CELL_IS_LAST);
        }
    }
    if (cell->flags & CELL_PREV_FREE) {
        u32 prev_size = cell_read_prev_size(cell);
        HeapCell* left = (HeapCell*) ((u8*) cell - (size_t) prev_size);
        bin_remove(descriptor, left);
        left->size += cell->size;
        left->flags = (left->flags & ~CELL_IS_LAST) | (cell->flags & CELL_IS_LAST);
        cell = left;
    }

    cell_write_footer(cell);
    if (!(cell->flags & CELL_IS_LAST)) {
        HeapCell* next_phys = (HeapCell*) ((u8*) cell + cell->size);
        next_phys->flags |= CELL_PREV_FREE;
    }
    bin_insert(descriptor, cell);
    return notify_size;
}

OSHeapHandle OSSetCurrentHeap(OSHeapHandle heap)
{
    OSHeapHandle previous = __OSCurrHeap;
    if (heap == -1 || valid_heap(heap)) __OSCurrHeap = heap;
    return previous;
}

s32 OSCheckHeap(OSHeapHandle heap)
{
    s32 free_bytes;
    heap_lock();
    free_bytes = valid_heap(heap) ? s_heaps[heap].free_bytes : -1;
    heap_unlock();
    return free_bytes;
}

u32 OSReferentSize(void* pointer)
{
    HeapCell* cell;
    if (pointer == NULL) return 0;
    cell = (HeapCell*) ((u8*) pointer - HEAP_CELL_HEADER);
    return cell->owner != NULL ? (u32) cell->size - HEAP_CELL_HEADER : 0;
}

u32 melee_vita_heap_allocation_generation(const void* pointer)
{
    return pointer != NULL ? 1u : 0u;
}

static void OSAddToHeap_unlocked(OSHeapHandle heap, void* start, void* end)
{
    HeapDesc* d;
    HeapCell* cell;
    uintptr_t first = round_up((uintptr_t) start);
    uintptr_t last = round_down((uintptr_t) end);
    if (!valid_heap(heap) || last <= first || last - first < HEAP_MIN_CELL) return;
    d = &s_heaps[heap];
    cell = (HeapCell*) first;
    cell->prev = NULL;
    cell->next = NULL;
    cell->size = (s32) (last - first);
    cell->owner = NULL;
    cell->flags = CELL_IS_LAST;
    cell_write_footer(cell);
    d->size += cell->size;
    if (d->region_count < HEAP_MAX_REGIONS) {
        d->regions[d->region_count].start = (u8*) first;
        d->regions[d->region_count].end = (u8*) last;
        d->region_count++;
    }
    bin_insert(d, cell);
}

void* OSAllocFixed(void* start, void* end)
{
    (void) start;
    (void) end;
    return NULL;
}

void OSDumpHeap(OSHeapHandle heap) { (void) heap; }

void OSVisitAllocated(void (*visitor)(void*, u32))
{
    s32 heap;
    if (visitor == NULL) return;
    heap_lock();
    for (heap = 0; heap < s_heap_count; ++heap) {
        HeapDesc* d;
        u32 r;
        if (!valid_heap(heap)) continue;
        d = &s_heaps[heap];
        for (r = 0; r < d->region_count; ++r) {
            u8* p = d->regions[r].start;
            u8* end = d->regions[r].end;
            while (p < end) {
                HeapCell* cell = (HeapCell*) p;
                if (cell->size < (s32) HEAP_MIN_CELL) break;
                if (cell->owner != NULL) {
                    visitor(p + HEAP_CELL_HEADER,
                            (u32) cell->size - HEAP_CELL_HEADER);
                }
                p += (u32) cell->size;
            }
        }
    }
    heap_unlock();
}

/* Locked entry points. */
OSHeapHandle OSCreateHeap(void* start, void* end)
{
    OSHeapHandle result;
    heap_lock();
    result = OSCreateHeap_unlocked(start, end);
    heap_unlock();
    return result;
}

void OSDestroyHeap(OSHeapHandle heap)
{
    heap_lock();
    OSDestroyHeap_unlocked(heap);
    heap_unlock();
}

void* OSAllocFromHeap(OSHeapHandle heap, u32 size)
{
    void* result;
    heap_lock();
    result = OSAllocFromHeap_unlocked(heap, size);
    heap_unlock();
    return result;
}

void OSFreeToHeap(OSHeapHandle heap, void* pointer)
{
    size_t notify_size;
    heap_lock();
    notify_size = OSFreeToHeap_unlocked(heap, pointer);
    heap_unlock();
    /* Notify outside s_heap_lock so a >= 256 KiB free calling WaitFeIdle() never holds the heap mutex while sleeping. */
    if (notify_size != 0) {
        melee_hd_renderer_notify_free(pointer, notify_size);
    }
}

void OSAddToHeap(OSHeapHandle heap, void* start, void* end)
{
    heap_lock();
    OSAddToHeap_unlocked(heap, start, end);
    heap_unlock();
}
