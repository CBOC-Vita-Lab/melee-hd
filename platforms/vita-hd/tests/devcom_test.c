/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test of the game's DevCom queue (src/sysdolphin/baselib/devcom.c) with the Vita's RAM-cache fast path for DVD->ARAM reads: every request's
 * callback runs exactly once, with its bytes in ARAM, whatever mix of cached and uncached files is queued, also when a callback issues the next
 * request (the preload chain, lbdvd.c).  DVD and ARQ completions are delivered later and in order, as on the console. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../../../src/sysdolphin/baselib/devcom.c"

static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); ++failures; } } while (0)

#define ARAM_BYTES (16u << 20)
#define FILES 8
static u8 aram[ARAM_BYTES];
static u8* disc[FILES];
static u32 disc_len[FILES] = { 0x40000, 0x200000, 0x20, 0x80000, 0x80020, 0x1000, 0x180000, 0x60000 };
static int cached[FILES];

/* ---- stubs ---- */
BOOL OSDisableInterrupts(void) { return 1; }
BOOL OSRestoreInterrupts(BOOL level) { return level; }
void OSReport(const char* msg, ...) { (void) msg; }
void __assert(const char* file, u32 line, const char* expr) { printf("FAIL assert %s:%u %s\n", file, (unsigned) line, expr ? expr : ""); exit(1); }
void DCStoreRange(void* addr, u32 n) { (void) addr; (void) n; }
void DCInvalidateRange(void* addr, u32 n) { (void) addr; (void) n; }
bool AXDriverCheck(void) { return true; }
void* HSD_AudioMalloc(size_t size) { return calloc(1, size); }
void pc_net_note_io(void) {}

BOOL DVDFastOpen(s32 entry, DVDFileInfo* info)
{
    if (entry < 0 || entry >= FILES) return 0;
    memset(info, 0, sizeof *info);
    info->startAddr = (u32) (entry + 1) << 24;
    info->length = disc_len[entry];
    return 1;
}
static struct { void* out; u32 len, start; DVDCallback cb; int live; } dvd;
BOOL DVDReadAsyncPrio(DVDFileInfo* info, void* addr, s32 length, s32 offset, DVDCallback callback, s32 prio)
{
    (void) prio;
    CHECK(!dvd.live, "two DevCom reads in flight");
    dvd.out = addr; dvd.len = (u32) length; dvd.start = info->startAddr + (u32) offset; dvd.cb = callback; dvd.live = 1;
    return 1;
}
static void copy_disc(void* out, u32 offset, u32 len)
{
    const int f = (int) (offset >> 24) - 1;
    const u32 at = offset & 0xFFFFFFu;
    CHECK(f >= 0 && f < FILES && at + len <= disc_len[f], "read outside file %d: %u+%u", f, (unsigned) at, (unsigned) len);
    memcpy(out, disc[f] + at, len);
}
int melee_disc_cache_contains_offset(u32 offset) { return cached[(offset >> 24) - 1]; }
int melee_disc_cache_read(u32 offset, u32 len, void* out)
{
    if (!cached[(offset >> 24) - 1]) return 0;
    copy_disc(out, offset, len);
    return 1;
}
u8* aurora_aram_base(void) { return aram; }
u32 ARGetSize(void) { return ARAM_BYTES; }

#define ARQ_N 64
static struct { ARQRequest* req; u32 type; uintptr_t src, dst; u32 len; ARQCallback cb; } arq[ARQ_N];
static unsigned arq_r, arq_w;
void ARQPostRequest(ARQRequest* request, uintptr_t owner, u32 type, u32 priority, uintptr_t source, uintptr_t dest, u32 length, ARQCallback callback)
{
    (void) owner; (void) priority;
    CHECK(arq_w - arq_r < ARQ_N, "ARQ ring full");
    arq[arq_w % ARQ_N].req = request; arq[arq_w % ARQ_N].type = type; arq[arq_w % ARQ_N].src = source; arq[arq_w % ARQ_N].dst = dest;
    arq[arq_w % ARQ_N].len = length; arq[arq_w % ARQ_N].cb = callback; ++arq_w;
}
/* one completion: the ARQ first (as poll_arq, which runs often), then the DVD reader */
static int step(void)
{
    if (arq_r != arq_w) {
        const unsigned i = arq_r++ % ARQ_N;
        if (arq[i].len && arq[i].type == 0) memcpy(aram + arq[i].dst, (const void*) arq[i].src, arq[i].len);
        if (arq[i].cb) arq[i].cb(arq[i].req);
        return 1;
    }
    if (dvd.live) {
        dvd.live = 0;
        copy_disc(dvd.out, dvd.start, dvd.len);
        dvd.cb((s32) dvd.len, &fileinfo);
        return 1;
    }
    return 0;
}

/* ---- requests ---- */
typedef struct { int file; u32 dst; int done; int then; } Req;
static Req req[64];
static int nreq;
static void on_done(int dcreq, uintptr_t args, void* buf, bool cancelflag);
static Req* issue(int file, int pri, int then)
{
    Req* r = &req[nreq];
    static u32 at;
    if (nreq == 0) at = 0x4000;
    r->file = file; r->dst = at; r->done = 0; r->then = then;
    at += (disc_len[file] + 31u) & ~31u;
    ++nreq;
    HSD_DevComRequest(file, 0, r->dst, disc_len[file], 0x23, pri, on_done, r);
    return r;
}
static void on_done(int dcreq, uintptr_t args, void* buf, bool cancelflag)
{
    Req* r = (Req*) args;
    (void) dcreq; (void) buf;
    CHECK(!cancelflag, "cancelled");
    ++r->done;
    if (r->then >= 0) issue(r->then, 2, -1);
}
static void finish(const char* what)
{
    int i, guard = 0;
    while (step() && ++guard < 10000) {}
    for (i = 0; i < nreq; ++i) {
        CHECK(req[i].done == 1, "%s: request %d (file %d) completed %d times", what, i, req[i].file, req[i].done);
        CHECK(!memcmp(aram + req[i].dst, disc[req[i].file], disc_len[req[i].file]), "%s: request %d wrong bytes", what, i);
    }
    for (i = 0; i < 4; ++i) CHECK(!HSD_DevComIsBusy(i), "%s: queue %d still busy", what, i);
    CHECK(!devComRelayBufFlag[0] && !devComRelayBufFlag[1], "%s: relay buffer leaked", what);
    nreq = 0;
}

int main(void)
{
    int f, i;
    unsigned seed = 1;
    for (f = 0; f < FILES; ++f) {
        disc[f] = malloc(disc_len[f]);
        for (i = 0; i < (int) disc_len[f]; ++i) disc[f][i] = (u8) (i * 31 + f * 7 + (i >> 11));
    }
    /* the preload chain: each completion asks for the next cached file */
    for (f = 0; f < FILES; ++f) cached[f] = 1;
    issue(0, 2, 3); finish("chain");
    /* three cached requests waiting at once */
    issue(0, 2, -1); issue(3, 2, -1); issue(5, 2, -1); issue(2, 1, -1); finish("burst");
    /* multi-chunk, cached and not */
    issue(1, 2, -1); issue(6, 1, 4); issue(4, 1, -1); finish("chunks");
    /* random mixes */
    for (i = 0; i < 3000 && !failures; ++i) {
        int n = 1 + (int) ((seed = seed * 1103515245u + 12345u) >> 16) % 5, k;
        for (f = 0; f < FILES; ++f) cached[f] = ((seed = seed * 1103515245u + 12345u) >> 16) & 1;
        for (k = 0; k < n; ++k) {
            const int file = (int) (((seed = seed * 1103515245u + 12345u) >> 16) % FILES);
            const int pri = (int) (((seed = seed * 1103515245u + 12345u) >> 16) % 3);
            const int then = ((seed = seed * 1103515245u + 12345u) >> 16) % 3 ? -1 : (int) ((seed >> 20) % FILES);
            issue(file, pri, then);
            if ((seed >> 9) & 1) step();
        }
        finish("random");
    }
    if (failures) { printf("devcom_test: %d failure(s)\n", failures); return 1; }
    printf("devcom_test: all passed\n");
    return 0;
}
