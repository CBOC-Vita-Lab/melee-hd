#include "objalloc.h"

#include <string.h>

#include "initialize.h"
#include "memory.h"
#include <dolphin/os/OSAlloc.h>

/* Host sanitizer builds only: a freed object (all but its free-list link) is poisoned until it is handed out again. */
#if defined(MELEE_HOST_ASAN)
#include <sanitizer/asan_interface.h>
#define OBJ_POISON(o, n)                                                      \
    ASAN_POISON_MEMORY_REGION((u8*) (o) + sizeof(HSD_ObjAllocLink),           \
                              (n) - sizeof(HSD_ObjAllocLink))
#define OBJ_UNPOISON(o, n) ASAN_UNPOISON_MEMORY_REGION((o), (n))
#else
#define OBJ_POISON(o, n) ((void) 0)
#define OBJ_UNPOISON(o, n) ((void) 0)
#endif

static objheap obj_heap = { 0, 0, -1, -1 };

static HSD_ObjAllocData* alloc_datas;

void HSD_ObjSetHeap(u32 size, void* ptr)
{
    obj_heap.curr = (uintptr_t) ptr;
    obj_heap.top = (uintptr_t) ptr;
    obj_heap.remain = size;
    obj_heap.size = size;
    OBJ_UNPOISON(ptr, size);
}

s32 HSD_ObjAllocAddFree(HSD_ObjAllocData* data, u32 num)
{
    uintptr_t computed_start;
    uintptr_t pool_end;
    uintptr_t pool_size;
    u8* pool_start;

    u8 _[4];

    HSD_ASSERT(0xEE, data);
    pool_size = (uintptr_t) data->size * num;
    if (obj_heap.top != 0) {
        pool_end = obj_heap.top + obj_heap.size;
        computed_start = (obj_heap.curr + data->align) & ~((uintptr_t) data->align);
        pool_start = (void*) computed_start;
        if (computed_start > pool_end) {
            return 0;
        }
        if (pool_end - (uintptr_t) pool_start < pool_size) {
            pool_size = pool_end - (uintptr_t) pool_start -
                        (pool_end - (uintptr_t) pool_start) % data->size;
        }
        num = pool_size / data->size;
        if (num == 0) {
            return 0;
        }
        obj_heap.curr = (uintptr_t) pool_start + pool_size;
        obj_heap.remain = pool_end - obj_heap.curr;
    } else {
        pool_start = HSD_MemAlloc(pool_size);
        if (pool_start == 0) {
            return 0;
        }
        obj_heap.remain -= pool_size;
    }

    {
        int i;
        HSD_ObjAllocLink* link;
        for (i = 0; (unsigned) i < num - 1; i++) {
            link = (HSD_ObjAllocLink*) (pool_start + data->size * i);
            link->next =
                (HSD_ObjAllocLink*) (pool_start + data->size * (i + 1));
        }
        link = (HSD_ObjAllocLink*) (pool_start + data->size * i);
        link->next = data->freehead;
    }

    data->freehead = (HSD_ObjAllocLink*) pool_start;
    data->free += num;
    return num;
}

#ifdef MELEE_HOST32
extern void host_heap_fill(void* p, unsigned long n);
#endif
#ifdef TARGET_PC
/* A pool hands out blocks as their last user left them, and some game code reads a field before anything set it (a byte of Item, for one: found by filling every
 * block with a test value, tools/simhash/leftover.py). Offline that is the GameCube's own behaviour. Two consoles hold different leftovers, so their match
 * would drift apart: in a network match every block starts from 0. */
__attribute__((weak)) extern bool pc_net_deterministic(void);
#endif

void* HSD_ObjAlloc(HSD_ObjAllocData* data)
{
    HSD_ObjAllocLink* cur;
    u32 size;

    if (data->num_limit_flag && data->used >= data->num_limit) {
        return NULL;
    }
    if (data->heap_limit_flag) {
        if (data->heap_limit_num == (unsigned) -1) {
            if (obj_heap.top != 0) {
                size = obj_heap.remain;
            } else {
                size = OSCheckHeap(HSD_GetHeap());
            }
            if (size <= data->heap_limit_size) {
                data->heap_limit_num = data->used + data->free;
            }
        } else {
            if (obj_heap.top != 0) {
                size = obj_heap.remain;
            } else {
                size = OSCheckHeap(HSD_GetHeap());
            }
            if (size > data->heap_limit_size) {
                data->heap_limit_num = -1;
            }
        }
        if (data->used >= data->heap_limit_num) {
            return NULL;
        }
    }
    if (data->free == 0) {
        /* Grow in batches (about 1 KiB, at most 16 objects) when the pool comes from the general heap: one heap
         * allocation (lock + header + search) per batch instead of per object. A fixed object heap keeps one at a time. */
        u32 batch = 1;
        if (obj_heap.top == 0 && data->size < 1024) {
            batch = 1024 / data->size;
            if (batch > 16) {
                batch = 16;
            }
        }
        if (HSD_ObjAllocAddFree(data, batch) == 0 && batch > 1) {
            HSD_ObjAllocAddFree(data, 1);
        }
        if (data->free == 0) {
            return NULL;
        }
    }
    cur = data->freehead;
    data->freehead = cur->next;
    OBJ_UNPOISON(cur, data->size);
    data->used += 1;
    data->free -= 1;
    if (data->used > data->peak) {
        data->peak = data->used;
    }
#ifdef MELEE_HOST32
    host_heap_fill(cur, data->size); /* a test of the host build (host_state.c) */
#endif
#ifdef TARGET_PC
    if (pc_net_deterministic != NULL && pc_net_deterministic()) {
        memset(cur, 0, data->size);
    }
#endif
    return cur;
}

void HSD_ObjFree(HSD_ObjAllocData* data, void* obj)
{
    HSD_ObjAllocLink* link = obj;
    link->next = data->freehead;
    data->freehead = link;
    data->free += 1;
    data->used -= 1;
    OBJ_POISON(obj, data->size);
}

static inline void removeAll(HSD_ObjAllocData* data)
{
    HSD_ObjAllocData** cur = &alloc_datas;
    while (*cur != NULL) {
        if (*cur == data) {
            *cur = (*cur)->next;
        } else {
            cur = &(*cur)->next;
        }
    }
}

void HSD_ObjAllocInit(HSD_ObjAllocData* data, size_t size, u32 align)
{
    HSD_ASSERT(0x185, data);
    if (data != NULL) {
        removeAll(data);
    } else {
        alloc_datas = NULL;
    }
    memset(data, 0, sizeof(HSD_ObjAllocData));
    data->num_limit = -1;
    data->heap_limit_size = 0;
    data->heap_limit_num = -1;
    /* Free objects are threaded through an HSD_ObjAllocLink written into the
     * object itself, so every slot must hold and align a pointer. The callers
     * ask for 4, which is short of that once pointers are 8 bytes. */
    if (align < (u32) _Alignof(HSD_ObjAllocLink)) {
        align = (u32) _Alignof(HSD_ObjAllocLink);
    }
    data->align = align - 1;
    data->size = (size + data->align) & ~data->align;
    data->next = alloc_datas;
    alloc_datas = data;
}

void _HSD_ObjAllocForgetMemory(void* low, void* high)
{
    alloc_datas = NULL;
}
