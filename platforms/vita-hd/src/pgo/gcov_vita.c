/* SPDX-License-Identifier: GPL-3.0-or-later */
/* GCC PGO profile dumper for PS Vita (-fprofile-arcs -fprofile-info-section).
 * VitaSDK's libgcov.a has a stub __gcov_dump(), while __gcov_info_to_gcda() is real.
 * Iterates .gcov_info pointers [__gcov_info_start, __gcov_info_end) and writes one flat archive
 * ux0:data/melee-hd/gcov.bin:
 *   repeated [u32 filename_len][filename bytes][u32 data_len][gcda bytes]
 * Compiled ONLY when TC_PGO=gen (-DMELEE_PGO_GEN=1), without -fprofile-arcs. */
#ifdef MELEE_PGO_GEN

#include "vita_log.h"
#include "vita_paths.h"

#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define GCOV_BIN_PATH MELEE_HD_ROOT "/gcov.bin"
#define GCOV_TMP_PATH MELEE_HD_ROOT "/gcov.bin.tmp"
#define GCOV_IO_BUF_SIZE (128u << 10)
#define GCOV_TU_INIT_CAP (64u << 10)

struct gcov_info;

extern const struct gcov_info* const __gcov_info_start[] __attribute__((weak));
extern const struct gcov_info* const __gcov_info_end[] __attribute__((weak));

extern void __gcov_info_to_gcda(const struct gcov_info* info,
                                void (*filename_fn)(const char*, void*),
                                void (*dump_fn)(const void*, unsigned, void*),
                                void* (*allocate_fn)(unsigned, void*),
                                void* arg);

typedef struct {
    SceUID fd;
    int err;
    const char* filename;
    uint8_t* tu_buf;
    size_t tu_len;
    size_t tu_cap;
    uint8_t* io_buf;
    size_t io_pos;
} GcovCtx;

static int io_flush(GcovCtx* c)
{
    size_t off = 0;
    while (off < c->io_pos) {
        const int w = sceIoWrite(c->fd, c->io_buf + off, c->io_pos - off);
        if (w <= 0) {
            c->err = 1;
            return -1;
        }
        off += (size_t) w;
    }
    c->io_pos = 0;
    return 0;
}

static void io_write_all(GcovCtx* c, const void* data, size_t size)
{
    const uint8_t* p = (const uint8_t*) data;
    if (c->err || size == 0) return;
    if (!c->io_buf) {
        size_t off = 0;
        while (off < size) {
            const int w = sceIoWrite(c->fd, p + off, size - off);
            if (w <= 0) { c->err = 1; return; }
            off += (size_t) w;
        }
        return;
    }
    while (size > 0) {
        const size_t avail = GCOV_IO_BUF_SIZE - c->io_pos;
        const size_t take = size < avail ? size : avail;
        memcpy(c->io_buf + c->io_pos, p, take);
        c->io_pos += take;
        p += take;
        size -= take;
        if (c->io_pos == GCOV_IO_BUF_SIZE && io_flush(c) != 0) return;
    }
}

static void filename_cb(const char* filename, void* arg)
{
    GcovCtx* c = (GcovCtx*) arg;
    c->filename = filename;
}

static void dump_cb(const void* data, unsigned size, void* arg)
{
    GcovCtx* c = (GcovCtx*) arg;
    if (c->err || size == 0) return;
    if (c->tu_len + size > c->tu_cap) {
        size_t new_cap = c->tu_cap ? c->tu_cap : GCOV_TU_INIT_CAP;
        while (new_cap < c->tu_len + size) new_cap *= 2u;
        uint8_t* nb = (uint8_t*) realloc(c->tu_buf, new_cap);
        if (!nb) {
            c->err = 1;
            return;
        }
        c->tu_buf = nb;
        c->tu_cap = new_cap;
    }
    memcpy(c->tu_buf + c->tu_len, data, size);
    c->tu_len += size;
}

static void* alloc_cb(unsigned size, void* arg)
{
    (void) arg;
    return malloc(size);
}

static volatile int s_dumped = 0;

void melee_gcov_vita_start(void)
{
    const unsigned tu_count = (__gcov_info_start && __gcov_info_end && __gcov_info_end >= __gcov_info_start)
                                  ? (unsigned) (__gcov_info_end - __gcov_info_start)
                                  : 0u;
    sceIoMkdir(MELEE_HD_ROOT, 0777);
    sceIoRemove(GCOV_TMP_PATH);
    sceIoRemove(GCOV_BIN_PATH);
    melee_vita_log_info("[pgo-gcc] INSTRUMENTED build (-fprofile-arcs -fprofile-info-section): %u TUs -> " GCOV_BIN_PATH, tu_count);
}

void melee_gcov_vita_dump(void)
{
    GcovCtx ctx;
    const uint64_t t0 = sceKernelGetProcessTimeWide();
    unsigned total_tus = 0, dumped_tus = 0;
    size_t total_bytes = 0;

    if (__atomic_exchange_n(&s_dumped, 1, __ATOMIC_ACQ_REL)) return;
    if (!__gcov_info_start || !__gcov_info_end || __gcov_info_start >= __gcov_info_end) {
        melee_vita_log_info("[pgo-gcc] no .gcov_info entries; nothing to dump");
        return;
    }

    sceIoMkdir(MELEE_HD_ROOT, 0777);
    memset(&ctx, 0, sizeof(ctx));
    ctx.fd = sceIoOpen(GCOV_TMP_PATH, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (ctx.fd < 0) {
        melee_vita_log_info("[pgo-gcc] cannot create " GCOV_TMP_PATH " (0x%08X)", (unsigned) ctx.fd);
        return;
    }
    ctx.tu_cap = GCOV_TU_INIT_CAP;
    ctx.tu_buf = (uint8_t*) malloc(ctx.tu_cap);
    ctx.io_buf = (uint8_t*) malloc(GCOV_IO_BUF_SIZE);
    if (!ctx.tu_buf) {
        melee_vita_log_info("[pgo-gcc] out of memory allocating TU buffer");
        sceIoClose(ctx.fd);
        free(ctx.io_buf);
        sceIoRemove(GCOV_TMP_PATH);
        return;
    }

    total_tus = (unsigned) (__gcov_info_end - __gcov_info_start);
    for (const struct gcov_info* const* p = __gcov_info_start; p < __gcov_info_end; ++p) {
        if (!*p) continue;
        ctx.filename = NULL;
        ctx.tu_len = 0;
        __gcov_info_to_gcda(*p, filename_cb, dump_cb, alloc_cb, &ctx);
        if (ctx.err) break;
        if (ctx.filename && ctx.tu_len > 0) {
            const uint32_t fn_len = (uint32_t) strlen(ctx.filename);
            const uint32_t data_len = (uint32_t) ctx.tu_len;
            io_write_all(&ctx, &fn_len, 4u);
            io_write_all(&ctx, ctx.filename, fn_len);
            io_write_all(&ctx, &data_len, 4u);
            io_write_all(&ctx, ctx.tu_buf, data_len);
            if (ctx.err) break;
            ++dumped_tus;
            total_bytes += 8u + fn_len + data_len;
        }
    }

    if (!ctx.err && ctx.io_buf && ctx.io_pos > 0) (void) io_flush(&ctx);
    sceIoClose(ctx.fd);
    free(ctx.tu_buf);
    free(ctx.io_buf);

    int ok = 0;
    if (!ctx.err && dumped_tus > 0) {
        sceIoRemove(GCOV_BIN_PATH);
        ok = (sceIoRename(GCOV_TMP_PATH, GCOV_BIN_PATH) >= 0);
    } else {
        sceIoRemove(GCOV_TMP_PATH);
    }

    const unsigned ms = (unsigned) ((sceKernelGetProcessTimeWide() - t0) / 1000u);
    melee_vita_log_info("[pgo-gcc] dump (%s): %u/%u TUs, %u bytes, %u ms -> " GCOV_BIN_PATH,
                        ok ? "ok" : "FAILED", dumped_tus, total_tus, (unsigned) total_bytes, ms);
    melee_vita_log_flush();
}

#endif /* MELEE_PGO_GEN */
