// melee_host32: GameCube OS memory, arena, clock and cache services without aurora.
// Behaviour follows aurora's lib/dolphin/os (MEM1 mapped below 4 GB so 32-bit disc slots hold
// real addresses) with a deterministic virtual clock option.
#include <dolphin/os.h>
#include <dolphin/ar.h>
#include <dolphin/arq.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <deque>
#include <sys/mman.h>

#include "host.h"

#ifndef MAP_FIXED_NOREPLACE
#define MAP_FIXED_NOREPLACE 0x100000
#endif

uintptr_t OSBaseAddress = 0;
static void* MEM1Start;
static void* MEM1End;
static u32 s_mem1_size;
static u32 s_aram_size = 16u * 1024 * 1024;
static void* s_arena_lo;
static void* s_arena_hi;

u32 host_mem1_size(void) {
    if (s_mem1_size == 0) {
        // Console MEM1 is 24 MB. The 64-bit melee-pc build uses 96 MB because its structs are
        // larger; on a 32-bit host the real value can be tried with MELEE_HOST_MEM1_MB=24.
        const char* e = getenv("MELEE_HOST_MEM1_MB");
        u32 mb = e ? (u32)atoi(e) : 96;
        if (mb < 16) mb = 16;
        s_mem1_size = mb * 1024u * 1024u;
    }
    return s_mem1_size;
}

static void* alloc_mem1(u32 size) {
    // Candidates mirror aurora's AllocMEM1: low-4GB fixed addresses first. On an armhf process the
    // whole address space is below 4 GB, so any hole works; fixed candidates keep addresses stable
    // between runs (reproducible logs).
    static const uintptr_t cand[] = {0x60000000u, 0x70000000u, 0x50000000u, 0x40000000u,
                                     0x30000000u, 0x20000000u, 0x80000000u, 0x90000000u};
    for (uintptr_t a : cand) {
        if ((uint64_t)a + size > 0x100000000ull) continue;
        void* r = mmap((void*)a, size, PROT_READ | PROT_WRITE,
                       MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
        if (r != MAP_FAILED && r == (void*)a) return r;
        if (r != MAP_FAILED) munmap(r, size);
    }
    void* r = mmap(nullptr, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (r == MAP_FAILED) {
        fprintf(stderr, "host: cannot allocate MEM1 (%u MB)\n", size >> 20);
        abort();
    }
    return r;
}

extern "C" {

void OSInit(void) {
    static bool done;
    if (done) return;
    done = true;
    u32 size = host_mem1_size();
    MEM1Start = alloc_mem1(size);
    MEM1End = (u8*)MEM1Start + size;
    OSBaseAddress = (uintptr_t)MEM1Start;
    OSBootInfo* info = (OSBootInfo*)MEM1Start;
    info->memorySize = size;
    __OSBusClock = OS_BUS_CLOCK;
    s_arena_lo = (u8*)MEM1Start + 0x4000;
    s_arena_hi = MEM1End;
    host_log("MEM1 %u MB at %p, ARAM %u MB", size >> 20, MEM1Start, s_aram_size >> 20);
}

/* FNV-1a-64 of all of MEM1 (determinism checks: MELEE_HOST_MEMHASH=N in host_vi.c). */
unsigned long long host_mem1_hash(void) {
    unsigned long long h = 1469598103934665603ull;
    const unsigned long long* p = (const unsigned long long*)MEM1Start;
    size_t n = s_mem1_size / 8;
    for (size_t i = 0; i < n; i++) { h ^= p[i]; h *= 1099511628211ull; }
    return h;
}

u32 OSGetPhysicalMemSize(void) { return s_mem1_size; }
u32 OSGetConsoleType(void) { return 0x10000002; }

void* OSGetArenaHi(void) { return s_arena_hi; }
void* OSGetArenaLo(void) { return s_arena_lo; }
void OSSetArenaHi(void* p) { s_arena_hi = p; }
void OSSetArenaLo(void* p) { s_arena_lo = p; }
void* OSAllocFromArenaLo(u32 size, u32 align) {
    uintptr_t p = ((uintptr_t)s_arena_lo + align - 1) & ~(uintptr_t)(align - 1);
    uintptr_t e = (p + size + align - 1) & ~(uintptr_t)(align - 1);
    s_arena_lo = (void*)e;
    return (void*)p;
}
void* OSAllocFromArenaHi(u32 size, u32 align) {
    uintptr_t h = (uintptr_t)s_arena_hi & ~(uintptr_t)(align - 1);
    h -= size;
    h &= ~(uintptr_t)(align - 1);
    s_arena_hi = (void*)h;
    return (void*)h;
}

#undef OSPhysicalToCached
#undef OSPhysicalToUncached
#undef OSCachedToPhysical
#undef OSUncachedToPhysical
#undef OSCachedToUncached
#undef OSUncachedToCached
void* OSPhysicalToCached(u32 p) { return (u8*)MEM1Start + p; }
void* OSPhysicalToUncached(u32 p) { return (u8*)MEM1Start + p; }
u32 OSCachedToPhysical(void* p) { return (u32)((uintptr_t)p - (uintptr_t)MEM1Start); }
u32 OSUncachedToPhysical(void* p) { return OSCachedToPhysical(p); }
void* OSCachedToUncached(void* p) { return p; }
void* OSUncachedToCached(void* p) { return p; }

/* ---- cache (no-ops on the host; DCZeroRange really zeroes) ---- */
/* The GX SDK -> vgx variant relies on these as write notifications (host_gx_notify_write is a no-op elsewhere). */
void DCInvalidateRange(void* a, u32 n) { host_gx_notify_write(a, n); }
void DCFlushRange(void* a, u32 n) { host_gx_notify_write(a, n); }
void DCStoreRange(void* a, u32 n) { host_gx_notify_write(a, n); }
void DCFlushRangeNoSync(void* a, u32 n) { host_gx_notify_write(a, n); }
void DCStoreRangeNoSync(void* a, u32 n) { host_gx_notify_write(a, n); }
void DCZeroRange(void* a, u32 n) { if (n) { memset(a, 0, n); host_gx_notify_write(a, n); } }
void DCTouchRange(void*, u32) {}
void ICInvalidateRange(void*, u32) {}

/* ---- clock ----
 * MELEE_HOST_CLOCK=virtual (default): OSGetTime is a counter the host advances: one 60 Hz period
 * per VIWaitForRetrace, plus jumps to the next alarm while the game waits for one. Runs are
 * reproducible and independent of host speed (qemu). MELEE_HOST_CLOCK=real: CLOCK_MONOTONIC. */
static OSTime s_vticks;
static int s_real_clock = -1;
static OSTime s_epoch_base; /* ticks since 2000-01-01 at t=0 */

static void clock_init(void) {
    if (s_real_clock >= 0) return;
    const char* e = getenv("MELEE_HOST_CLOCK");
    s_real_clock = e && strcmp(e, "real") == 0;
    // virtual: 2026-01-01 00:00:00 UTC; real: the wall clock at start-up.
    time_t base = s_real_clock ? time(nullptr) : (time_t)1767225600;
    s_epoch_base = (OSTime)(base - 946684800) * (OSTime)OS_TIMER_CLOCK;
}

int host_clock_is_virtual(void) { clock_init(); return !s_real_clock; }
void host_clock_advance(OSTime ticks) { s_vticks += ticks; }
void host_clock_set_min(OSTime ticks) { if (s_vticks < ticks) s_vticks = ticks; }
OSTime host_clock_now(void) { return s_vticks; }

OSTime OSGetTime(void) {
    clock_init();
    if (!s_real_clock) return s_epoch_base + s_vticks;
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return s_epoch_base + (OSTime)ts.tv_sec * OS_TIMER_CLOCK +
           (OSTime)ts.tv_nsec * (OS_TIMER_CLOCK / 125000) / 8000;
}
OSTick OSGetTick(void) { return (OSTick)(OSGetTime() & 0xFFFFFFFF); }
OSTime OSGetSystemTime(void) { return OSGetTime(); }

void OSTicksToCalendarTime(OSTime ticks, OSCalendarTime* td) {
    int64_t secs = (int64_t)(ticks / OS_TIMER_CLOCK);
    int64_t rem = (int64_t)(ticks % OS_TIMER_CLOCK);
    time_t t = (time_t)(secs + 946684800);
    struct tm tm;
    gmtime_r(&t, &tm);
    td->sec = tm.tm_sec;
    td->min = tm.tm_min;
    td->hour = tm.tm_hour;
    td->mday = tm.tm_mday;
    td->mon = tm.tm_mon;
    td->year = tm.tm_year + 1900;
    td->wday = tm.tm_wday;
    td->yday = tm.tm_yday;
    int64_t us = rem * 1000000 / OS_TIMER_CLOCK;
    td->msec = (int)(us / 1000);
    td->usec = (int)(us % 1000);
}

/* ---- ARAM + ARQ ----
 * ARQ requests complete "asynchronously": the copy is done at the post, the callback is queued
 * and delivered from host_deliver() (the game posts while interrupts are masked and finishes its
 * bookkeeping afterwards, so the callback must not run inside ARQPostRequest). */
static u8* s_aram;
static u32 AR_StackPointer, AR_FreeBlocks;
static u32* AR_BlockLength;
static BOOL AR_init_flag;
#define ARAM_STACK_START 0x4000

u8* aurora_aram_base(void) { return s_aram; }
u32 ARGetSize(void) { return s_aram_size; }
BOOL ARCheckInit(void) { return AR_init_flag; }

u32 ARInit(u32* stack_index_addr, u32 num_entries) {
    if (AR_init_flag) return ARAM_STACK_START;
    s_aram = (u8*)calloc(1, s_aram_size);
    if (!s_aram) { fprintf(stderr, "host: ARAM alloc failed\n"); abort(); }
    AR_StackPointer = ARAM_STACK_START;
    AR_FreeBlocks = num_entries;
    AR_BlockLength = stack_index_addr;
    AR_init_flag = TRUE;
    return AR_StackPointer;
}
u32 ARAlloc(u32 length) {
    u32 tmp = AR_StackPointer;
    AR_StackPointer += length;
    *AR_BlockLength = length;
    AR_BlockLength += 1;
    AR_FreeBlocks -= 1;
    return tmp;
}
u32 ARFree(u32* length) {
    AR_BlockLength -= 1;
    if (length) *length = *AR_BlockLength;
    AR_StackPointer -= *AR_BlockLength;
    AR_FreeBlocks += 1;
    return AR_StackPointer;
}

static u8* aram_ptr(u32 addr, u32 len) {
    if (!s_aram || addr >= s_aram_size || len > s_aram_size - addr) return nullptr;
    return s_aram + addr;
}

struct ArqJob { ARQRequest* req; ARQCallback cb; };
static std::deque<ArqJob> s_arq;
static bool s_arq_delivering;

void ARQInit(void) {}
void ARQPostRequest(ARQRequest* request, uintptr_t owner, u32 type, u32 priority, uintptr_t source,
                    uintptr_t dest, u32 length, ARQCallback callback) {
    request->next = nullptr;
    request->owner = owner;
    request->type = type;
    request->priority = priority;
    request->source = source;
    request->dest = dest;
    request->length = length;
    request->callback = callback;
    if (type == ARAM_DIR_MRAM_TO_ARAM) {
        u8* d = aram_ptr((u32)dest, length);
        if (d && source) memcpy(d, (void*)source, length);
    } else {
        u8* s = aram_ptr((u32)source, length);
        if (s && dest) { memcpy((void*)dest, s, length); host_gx_notify_write((void*)dest, length); }
    }
    s_arq.push_back({request, callback});
}

int host_arq_pending(void) { return (int)s_arq.size(); }
void host_arq_deliver(void) {
    if (s_arq_delivering) return;
    s_arq_delivering = true;
    size_t n = s_arq.size();
    while (n-- && !s_arq.empty()) {
        ArqJob j = s_arq.front();
        s_arq.pop_front();
        if (j.cb) j.cb(j.req);
    }
    s_arq_delivering = false;
}

} // extern "C"
