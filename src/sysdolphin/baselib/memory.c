#include "memory.h"

#include <string.h>

#include <Runtime/platform.h>

#include "debug.h"
#include "initialize.h"
#include <dolphin/os/OSAlloc.h>

#ifdef TARGET_PC
__attribute__((weak)) extern bool pc_net_deterministic(void);
#endif

void HSD_Free(void* ptr)
{
    OSFreeToHeap(HSD_GetHeap(), ptr);
}

void* HSD_MemAlloc(ssize_t size)
{
    void* adr;

    if (size <= 0) {
        return NULL;
    }

    adr = OSAllocFromHeap(HSD_GetHeap(), size);
    HSD_ASSERT(52, adr);
#ifdef TARGET_PC
    /* The same for blocks of the heap, see HSD_ObjAlloc. The large ones are file and picture buffers, which are filled whole. */
    if (size <= 0x10000 && pc_net_deterministic != NULL && pc_net_deterministic()) {
        memset(adr, 0, size);
    }
#endif

    return adr;
}
