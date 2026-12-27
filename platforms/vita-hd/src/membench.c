/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Memory micro-benchmark for the console (test builds; MELEE_MEMBENCH=1 in config.txt, off by default).
 *
 * Runs once, on the game thread, when the game makes its heap (heap.c OSInitAlloc): the renderer is up, the match has not started.  It takes under
 * MB_BUDGET_US, frees everything it took and the start goes on, so it needs no launch of its own.  Results are "[MEM]" lines in the ordinary log.
 * It draws nothing and lights nothing.
 *
 * It answers:
 *   lat     cost of one dependent load by working-set size, on each core (L1, L2, RAM), and with the other cores streaming
 *   pages   how each kind of block is mapped: 4 KiB, 64 KiB or 1 MiB pages (membench_core.h mb_classify), with two positive controls: runs of
 *           separate 4 KiB and 64 KiB blocks, which cannot be mapped with anything bigger.  Also over the game heap and the program's code.
 *   mlp     how many misses the core has in flight (ns a line against the prefetch distance)
 *   stream  copy / fill / read / uncached and video memory writes, MB/s
 * Every number is the best of three laps, because an interrupted lap only looks slower. */
#include <stdint.h>
#include <string.h>

#include "membench_core.h"

int melee_membench_requested(void);
void melee_membench_run(const void* heap_lo, const void* heap_hi);

#if defined(__vita__) && !defined(MELEE_VITA_RELEASE)

#include "vita_cores.h"
#include "vita_log.h"
#include "vita_options.h"

#include <stdio.h>
#include <psp2/kernel/cpu.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

#define MB_BUDGET_US 4500000ull
#define MB_LAPS 3
#define KIB(n) ((uint32_t) (n) << 10)
#define MIB(n) ((uint32_t) (n) << 20)

extern void kuKernelFlushCaches(const void* ptr, SceSize len) __attribute__((weak));
extern int kuPowerGetSysClockFrequency(void) __attribute__((weak));
/* bigpages.c, when it is part of the link: how the big blocks were asked for */
extern void melee_bigpages_log(void) __attribute__((weak));

static uint64_t s_t0;
static double s_mhz = 444.0;
static uint32_t s_state = 1;
static volatile uint32_t s_sink;
static int s_skipped;

static uint64_t now_us(void) { return sceKernelGetProcessTimeWide(); }
static int late(void)
{
    if (now_us() - s_t0 < MB_BUDGET_US) return 0;
    ++s_skipped;
    return 1;
}
static double cycles(uint64_t us, uint32_t n) { return n ? (double) us * s_mhz / (double) n : 0.0; }

static double measure_mhz(void)
{
    double best = 0.0;
    int lap;
    for (lap = 0; lap < 4; ++lap) {
        uint32_t n = 500000u;
        const uint64_t t0 = now_us();
        uint64_t t1;
        __asm__ volatile(".balign 8\n1: subs %0, %0, #1\n\tbne 1b" : "+r"(n) : : "cc");
        t1 = now_us();
        if (t1 > t0 && 500000.0 / (double) (t1 - t0) > best) best = 500000.0 / (double) (t1 - t0);
    }
    return best > 1.0 ? best : 444.0;
}

typedef struct Block { SceUID uid; uint8_t* p; uint32_t size; } Block;
/* align / unit 0: the plain call every allocator in the game makes */
static Block block_get(const char* name, SceKernelMemBlockType type, uint32_t size, uint32_t align, uint32_t unit)
{
    Block b = { -1, NULL, 0 };
    SceKernelAllocMemBlockOpt opt;
    void* base = NULL;
    memset(&opt, 0, sizeof opt);
    opt.size = sizeof opt;
    if (align) { opt.attr |= SCE_KERNEL_ALLOC_MEMBLOCK_ATTR_HAS_ALIGNMENT; opt.alignment = align; }
    if (unit) { opt.attr |= 0x2000u; /* ..._ATTR_HAS_ROUNDUP: not in every VitaSDK header */ opt.reserved[8] = (int) unit; }   /* word 0x38: the round-up unit */
    b.uid = sceKernelAllocMemBlock(name, type, size, &opt);   /* (never NULL: bigpages.c changes only calls without options) */
    if (b.uid < 0) {
        melee_vita_log_boot("[MEM] block %s: not given (0x%08X)", name, (unsigned) b.uid);
        return b;
    }
    if (sceKernelGetMemBlockBase(b.uid, &base) < 0 || !base) {
        sceKernelFreeMemBlock(b.uid);
        b.uid = -1;
        return b;
    }
    b.p = (uint8_t*) base;
    b.size = size;
    return b;
}
static void block_free(Block* b)
{
    if (b->uid >= 0) sceKernelFreeMemBlock(b->uid);
    b->uid = -1;
    b->p = NULL;
}

/* cycles x 10 a step, best lap; one untimed pass first (at most `warm` steps) */
static int walk(const uint8_t* p, uint32_t slots, uint32_t shift, uint32_t offmask, uint32_t steps, uint32_t warm)
{
    uint64_t best = ~0ull;
    int lap;
    s_sink += mb_chase(p, slots, shift, offmask, slots < warm ? slots : warm, &s_state);
    for (lap = 0; lap < MB_LAPS; ++lap) {
        const uint64_t t0 = now_us();
        uint64_t dt;
        s_sink += mb_chase(p, slots, shift, offmask, steps, &s_state);
        dt = now_us() - t0;
        if (dt < best) best = dt;
    }
    return (int) (cycles(best, steps) * 10.0 + 0.5);
}

/* Moves the game thread; the caller puts it back.  Core 3 only when the fourth core was proven. */
static int go_core(int core)
{
    const SceUID self = sceKernelGetThreadId();
    if (core == 3 && !melee_cores_fourth_available()) return 0;
    if (sceKernelChangeThreadCpuAffinityMask(self, 0x10000 << core) < 0) return 0;
    sceKernelDelayThread(200);
    return sceKernelGetCpuId() == core;
}
static void go_home(void)
{
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), melee_cores_mask(MELEE_ROLE_GAME));
    sceKernelDelayThread(200);
}

/* ---- latency ladder ---- */
static void lat_line(const char* what, const uint8_t* p, uint32_t bytes, int full)
{
    static const uint32_t kFull[] = { 16, 64, 256, 1024, 2048, 4096, 8192, 32768 };
    static const uint32_t kShort[] = { 16, 256, 32768 };
    const uint32_t* ws = full ? kFull : kShort;
    const int n = full ? 8 : 3;
    char line[320];
    int at = snprintf(line, sizeof line, "[MEM] lat %s cycles/load:", what), i;
    for (i = 0; i < n && at < (int) sizeof line - 40; ++i) {
        const uint32_t sz = KIB(ws[i]) > bytes ? bytes : KIB(ws[i]);
        int c;
        if (late()) break;
        c = walk(p, sz / MB_LINE, 5, 0, sz <= MIB(1) ? 8192 : 4096, 65536);
        at += snprintf(line + at, sizeof line - (size_t) at, " %uK=%d.%d", (unsigned) (sz >> 10), c / 10, c % 10);
    }
    melee_vita_log_boot("%s (1 cycle = %.2f ns)", line, 1000.0 / s_mhz);
}

/* ---- page size ---- */
static int s_walk_ref = 100;   /* 10 cycles until the 4 KiB control says what a page walk costs */
static void pages_line(const char* what, const uint8_t* p, uint32_t bytes)
{
    int extra[3] = { 0, 0, 0 }, n = 0, i;
    static const uint32_t kPages[3] = { 64, 512, 4096 };
    char line[240];
    int at = snprintf(line, sizeof line, "[MEM] pages %-22s %p %5u KiB:", what, (const void*) p, (unsigned) (bytes >> 10));
    if (late()) return;
    for (i = 0; i < 3; ++i) {
        uint32_t pages = kPages[i];
        int dense, page;
        while (pages > 16 && pages * MB_PAGE > bytes) pages >>= 1;
        if (i > 0 && pages <= kPages[i - 1]) break;
        page = walk(p, pages, 12, 0xFE0u, 8192, 8192);
        dense = walk(p, pages, 5, 0, 8192, 8192);
        extra[i] = page - dense;
        ++n;
        at += snprintf(line + at, sizeof line - (size_t) at, " %up %d.%d+%d.%d", (unsigned) pages, dense / 10, dense % 10, extra[i] / 10, extra[i] < 0 ? -extra[i] % 10 : extra[i] % 10);
    }
    if (n == 3) melee_vita_log_boot("%s -> %s", line, mb_pages_name(mb_classify(extra[1], extra[2], s_walk_ref)));
    else if (n == 2) melee_vita_log_boot("%s -> %s", line, extra[1] >= s_walk_ref ? "4 KiB" : "64 KiB or more");
    else melee_vita_log_boot("%s", line);
}

/* A run of separate small blocks at consecutive addresses: the control for "4 KiB pages" and "64 KiB pages". */
#define MB_CTL_MAX 512
static SceUID s_ctl[MB_CTL_MAX];
static void pages_control(uint32_t unit, uint32_t count, const char* what)
{
    uint8_t *lo = NULL, *prev = NULL;
    uint32_t i, run = 0, best_run = 0, got = 0;
    uint8_t *run_lo = NULL, *best_lo = NULL;
    const uint64_t t0 = now_us();
    if (late()) return;
    for (i = 0; i < count; ++i) {
        void* p = NULL;
        s_ctl[i] = sceKernelAllocMemBlock("membench_ctl", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, unit, NULL);
        if (s_ctl[i] < 0) break;
        ++got;
        if (sceKernelGetMemBlockBase(s_ctl[i], &p) < 0) p = NULL;
        if (p && prev && (uint8_t*) p == prev + unit) ++run;
        else { run = p ? 1 : 0; run_lo = (uint8_t*) p; }
        if (run > best_run) { best_run = run; best_lo = run_lo; }
        prev = (uint8_t*) p;
        if (now_us() - t0 > 400000ull) break;   /* the system is slow with these: enough */
    }
    lo = best_lo;
    if (best_run * unit >= KIB(1024)) {
        uint32_t bytes = KIB(1024);
        while (bytes * 2 <= best_run * unit) bytes *= 2;
        if (unit == MB_PAGE) {
            /* what a walk costs: the other blocks are judged against half of it */
            const uint32_t pages = bytes / MB_PAGE;
            const int extra = walk(lo, pages, 12, 0xFE0u, 8192, 8192) - walk(lo, pages, 5, 0, 8192, 8192);
            if (extra >= 60) s_walk_ref = extra / 2;
            melee_vita_log_boot("[MEM] pages control: %u blocks of 4 KiB in a row, a page walk adds %d.%d cycles a load (threshold %d.%d)", (unsigned) best_run, extra / 10, extra < 0 ? 0 : extra % 10,
                                s_walk_ref / 10, s_walk_ref % 10);
        }
        pages_line(what, lo, bytes);
    } else {
        melee_vita_log_boot("[MEM] pages control %s: only %u of %u blocks in a row, no control", what, (unsigned) best_run, (unsigned) got);
    }
    while (got) sceKernelFreeMemBlock(s_ctl[--got]);
}

/* ---- in-flight misses ---- */
static void mlp_line(const uint8_t* p, uint32_t bytes)
{
    static const uint8_t kAhead[] = { 0, 1, 2, 3, 4, 6, 8, 12 };
    char line[240];
    int at = snprintf(line, sizeof line, "[MEM] mlp ns/line by prefetch distance (random, %u MiB):", (unsigned) (bytes >> 20));
    unsigned i;
    for (i = 0; i < sizeof kAhead && !late(); ++i) {
        uint64_t best = ~0ull;
        int lap;
        for (lap = 0; lap < MB_LAPS; ++lap) {
            const uint64_t t0 = now_us();
            uint64_t dt;
            s_sink += mb_scatter(p, bytes / MB_LINE, 8192, kAhead[i], &s_state);
            dt = now_us() - t0;
            if (dt < best) best = dt;
        }
        at += snprintf(line + at, sizeof line - (size_t) at, " %u:%.0f", kAhead[i], (double) best * 1000.0 / 8192.0);
    }
    melee_vita_log_boot("%s", line);
}

/* ---- streaming ---- */
typedef enum StreamOp { ST_READ, ST_READ_PLD, ST_FILL, ST_FILL_PLDW, ST_COPY, ST_COPY_CLEAN } StreamOp;
__attribute__((noinline)) static void stream_run(StreamOp op, uint8_t* d, const uint8_t* s, uint32_t n)
{
    uint32_t i;
    switch (op) {
    case ST_READ:
    case ST_READ_PLD:
        for (i = 0; i < n; i += 64) {
            if (op == ST_READ_PLD) { __asm__ volatile("pld [%0, #256]\n\tpld [%0, #288]" : : "r"(s + i)); }
            __asm__ volatile("vld1.8 {d0-d3}, [%0]!\n\tvld1.8 {d4-d7}, [%0]" : : "r"(s + i) : "d0", "d1", "d2", "d3", "d4", "d5", "d6", "d7");
        }
        break;
    case ST_FILL:
    case ST_FILL_PLDW:
        for (i = 0; i < n; i += 64) {
            uint8_t* q = d + i;
            if (op == ST_FILL_PLDW) { __asm__ volatile(".arch_extension mp\n\tpldw [%0, #256]\n\tpldw [%0, #288]" : : "r"(q)); }
            __asm__ volatile("vst1.8 {d0-d3}, [%0]!\n\tvst1.8 {d4-d7}, [%0]" : "+r"(q) : : "memory");
        }
        break;
    default:
        memcpy(d, s, n);
        if (op == ST_COPY_CLEAN && kuKernelFlushCaches && kuPowerGetSysClockFrequency && kuPowerGetSysClockFrequency() > 0) kuKernelFlushCaches(d, n);
        break;
    }
}
static int stream_mbs(StreamOp op, uint8_t* d, const uint8_t* s, uint32_t n)
{
    uint64_t best = ~0ull;
    int lap;
    if (late()) return -1;
    for (lap = 0; lap < MB_LAPS; ++lap) {
        const uint64_t t0 = now_us();
        uint64_t dt;
        stream_run(op, d, s, n);
        dt = now_us() - t0;
        if (dt && dt < best) best = dt;
    }
    return (int) ((double) n / (double) best);
}

/* ---- helpers on the other cores ---- */
typedef struct Helper {
    SceUID tid;
    int kind;                 /* 0 stream copy until stop; 1 the writer of the ring test */
    uint8_t* p;
    uint32_t bytes;
    volatile int stop, up;
    /* ring: pictures written / read, one writer and one reader */
    volatile uint32_t wrote, seen;
    uint32_t bufs, pics;
    uint32_t step;
    uint64_t busy;
} Helper;

static int helper_main(SceSize args, void* argp)
{
    Helper* h = *(Helper**) argp;
    (void) args;
    __atomic_store_n(&h->up, 1, __ATOMIC_RELEASE);
    if (h->kind == 0) {
        while (!__atomic_load_n(&h->stop, __ATOMIC_ACQUIRE) && now_us() - s_t0 < MB_BUDGET_US + 200000ull) memcpy(h->p, h->p + h->bytes / 2, h->bytes / 2);
    } else {
        uint32_t k;
        for (k = 0; k < h->pics && !h->stop; ++k) {
            const uint64_t wait0 = now_us();
            uint64_t t0;
            /* at most one picture ahead of the reader, as the front end is of the back end */
            while (k - __atomic_load_n(&h->seen, __ATOMIC_ACQUIRE) > 1u && now_us() - wait0 < 50000ull) __asm__ volatile("yield");
            t0 = now_us();
            stream_run(ST_FILL, h->p + (k % h->bufs) * h->step, NULL, h->bytes);
            if (k >= 4) h->busy += now_us() - t0;
            __atomic_store_n(&h->wrote, k + 1u, __ATOMIC_RELEASE);
        }
    }
    return sceKernelExitThread(0);
}
static int helper_start(Helper* h, int core)
{
    Helper* arg = h;
    const uint64_t t0 = now_us();
    h->stop = h->up = 0;
    h->tid = sceKernelCreateThread("membench_help", helper_main, 0x10000100, 16 * 1024, 0, 0x10000 << core, NULL);
    if (h->tid < 0) return 0;
    if (sceKernelStartThread(h->tid, sizeof arg, &arg) < 0) { sceKernelDeleteThread(h->tid); h->tid = -1; return 0; }
    while (!__atomic_load_n(&h->up, __ATOMIC_ACQUIRE) && now_us() - t0 < 20000ull) sceKernelDelayThread(100);
    return 1;
}
static void helper_join(Helper* h)
{
    if (h->tid < 0) return;
    __atomic_store_n(&h->stop, 1, __ATOMIC_RELEASE);
    sceKernelWaitThreadEnd(h->tid, NULL, NULL);
    sceKernelDeleteThread(h->tid);
    h->tid = -1;
}

int melee_membench_requested(void) { return melee_cfg_int("MELEE_MEMBENCH", 0) != 0; }

static void info_line(const char* what, const void* p)
{
    SceKernelMemBlockInfo i;
    memset(&i, 0, sizeof i);
    i.size = sizeof i;
    if (sceKernelGetMemBlockInfoByAddr((void*) p, &i) >= 0)
        melee_vita_log_boot("[MEM] block of %-10s base %p size %u KiB type 0x%08X", what, i.mappedBase, (unsigned) (i.mappedSize >> 10), (unsigned) i.type);
}

void melee_membench_run(const void* heap_lo, const void* heap_hi)
{
    static int done;
    Block big, b;
    SceKernelMemBlockInfo ti;
    SceKernelFreeMemorySizeInfo fr;
    int core;
    if (done || !melee_membench_requested()) return;
    done = 1;
    s_t0 = now_us();
    s_mhz = measure_mhz();
    memset(&fr, 0, sizeof fr);
    fr.size = sizeof fr;
    sceKernelGetFreeMemorySize(&fr);
    melee_vita_log_boot("[MEM] benchmark: ARM %.0f MHz; free user %u KiB, cdram %u KiB, phycont %u KiB", s_mhz, (unsigned) fr.size_user >> 10, (unsigned) fr.size_cdram >> 10, (unsigned) fr.size_phycont >> 10);
    info_line("code", (const void*) &melee_membench_run);
    info_line("data", (const void*) &s_t0);
    info_line("game heap", heap_lo);
    info_line("stack", (const void*) &big);
    if (melee_bigpages_log) melee_bigpages_log();

    /* 1. page sizes: the controls first, they set the threshold */
    pages_control(MB_PAGE, 512, "control 4K blocks");
    pages_control(KIB(64), 256, "control 64K blocks");
    {
        uintptr_t lo = ((uintptr_t) heap_lo + MIB(1) - 1u) & ~(uintptr_t) (MIB(1) - 1u);
        if (lo + MIB(16) <= (uintptr_t) heap_hi) pages_line("game heap", (const uint8_t*) lo, MIB(16));
    }
    memset(&ti, 0, sizeof ti);
    ti.size = sizeof ti;
    if (sceKernelGetMemBlockInfoByAddr((void*) &melee_membench_run, &ti) >= 0 && ti.mappedSize >= MIB(2)) pages_line("program code", (const uint8_t*) ti.mappedBase, ti.mappedSize >= MIB(4) ? MIB(4) : MIB(2));
    big = block_get("mb_plain", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, MIB(32), 0, 0);
    if (big.p) pages_line("USER_RW plain", big.p, MIB(16));
    b = block_get("mb_unit1M", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, MIB(16), MIB(1), MIB(1));
    if (b.p) pages_line("USER_RW align+unit 1M", b.p, b.size);
    block_free(&b);
    b = block_get("mb_unit16M", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, MIB(16), MIB(16), MIB(16));
    if (b.p) pages_line("USER_RW align+unit 16M", b.p, b.size);
    block_free(&b);
    b = block_get("mb_phycont", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_RW, MIB(2), 0, 0);
    if (b.p) pages_line("PHYCONT_RW", b.p, b.size);
    block_free(&b);

    /* 2. latency: one full ladder, the short one on the other cores, then with two cores streaming */
    if (big.p) {
        lat_line("core0", big.p, big.size, 1);
        for (core = 1; core <= 3; ++core) {
            char name[16];
            if (late() || !go_core(core)) continue;
            snprintf(name, sizeof name, "core%d", core);
            lat_line(name, big.p, big.size, 0);
        }
        go_home();
        if (!late()) {
            static Helper h1, h2;
            memset(&h1, 0, sizeof h1);
            memset(&h2, 0, sizeof h2);
            h1.tid = h2.tid = -1;
            h1.p = big.p + MIB(24); h1.bytes = MIB(4);
            h2.p = big.p + MIB(28); h2.bytes = MIB(4);
            helper_start(&h1, 1);
            helper_start(&h2, 2);
            lat_line("core0 loaded (1+2 copy)", big.p, MIB(16), 0);
            helper_join(&h1);
            helper_join(&h2);
        }
        mlp_line(big.p, MIB(16));

        /* 3. streaming */
        {
            const int r = stream_mbs(ST_READ, NULL, big.p, MIB(4)), rp = stream_mbs(ST_READ_PLD, NULL, big.p, MIB(4)), f = stream_mbs(ST_FILL, big.p, NULL, MIB(4)),
                      fp = stream_mbs(ST_FILL_PLDW, big.p, NULL, MIB(4)), c = stream_mbs(ST_COPY, big.p, big.p + MIB(8), MIB(4)), cl = stream_mbs(ST_COPY_CLEAN, big.p, big.p + MIB(8), MIB(4)),
                      f2 = stream_mbs(ST_FILL, big.p, NULL, KIB(512));
            melee_vita_log_boot("[MEM] stream MB/s cached 4 MiB: read %d (pld %d), fill %d (pldw %d), memcpy %d, memcpy+clean %d; fill of 512 KiB again %d", r, rp, f, fp, c, cl, f2);
        }
        {
            static const struct { const char* name; SceKernelMemBlockType type; } kNc[] = {
                { "user NC", SCE_KERNEL_MEMBLOCK_TYPE_USER_RW_UNCACHE }, { "phycont NC", SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_NC_RW },
                { "cdram", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW }, { "cdram L1", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_L1WBWA_RW },
            };
            unsigned i;
            for (i = 0; i < sizeof kNc / sizeof kNc[0] && !late(); ++i) {
                b = block_get(kNc[i].name, kNc[i].type, MIB(1), 0, 0);
                if (!b.p) continue;
                {
                    const int f = stream_mbs(ST_FILL, b.p, NULL, MIB(1)), c = stream_mbs(ST_COPY, b.p, big.p, MIB(1)), r = stream_mbs(ST_READ, NULL, b.p, KIB(64));
                    melee_vita_log_boot("[MEM] stream MB/s %s: fill %d, memcpy into %d, read %d", kNc[i].name, f, c, r);
                }
                block_free(&b);
            }
        }

        go_home();
    }
    block_free(&big);
    go_home();
    melee_vita_log_boot("[MEM] benchmark done in %u ms%s", (unsigned) ((now_us() - s_t0) / 1000u), s_skipped ? " (time limit: some lines left out)" : "");
}

#else

int melee_membench_requested(void) { return 0; }
void melee_membench_run(const void* heap_lo, const void* heap_hi) { (void) heap_lo; (void) heap_hi; }

#endif
