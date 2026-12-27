/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Crash-safe .bak file replacement & recovery for Vita (sceIo) and POSIX host builds (adapted from vgx/include/port/safe_replace.h).
 *
 * On Vita, newlib rename() does remove(dst) + sceIoRename() and sceIoRename() refuses to overwrite an existing destination.
 * Removing the target before renaming .tmp onto it leaves a power-loss / card-glitch window where neither file exists.
 * Instead:
 *   1. Write complete contents to <path>.tmp, flush/fsync (ignoring EINVAL/ENOSYS/ENOTSUP on Vita fs drivers), and close.
 *      Any write/sync/close error removes only .tmp; the existing <path> is untouched.
 *   2. If <path> exists (or always on Vita): move <path> -> <path>.bak (removing any older .bak first).
 *   3. Rename <path>.tmp -> <path>. If that fails, restore <path>.bak -> <path>; never delete .tmp while <path> is missing.
 *   4. On load, melee_safe_recover_file(<path>) restores a missing <path>: from <path>.tmp when that is the complete newer copy, else from
 *      <path>.bak (the last committed version).  <path> is only ever missing between steps 2 and 3, and step 1 finished and synced .tmp
 *      before step 2 began, so a .tmp beside a .bak is the newer complete file; it is still checked (the caller's validator, or without
 *      one: non-empty and the same size as .bak, which holds for every fixed-size file of the port) before it is preferred. */
#ifndef MELEE_VITA_SAFE_REPLACE_H
#define MELEE_VITA_SAFE_REPLACE_H

#include <errno.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>

#ifdef __vita__
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#ifdef __cplusplus
extern "C" {
#endif
extern uint32_t melee_vita_resume_epoch(void) __attribute__((weak));
#ifdef __cplusplus
}
#endif
#else
#include <sys/stat.h>
#include <unistd.h>
#endif

static inline int melee_safe_exists(const char* path)
{
#ifdef __vita__
    SceIoStat st;
    return path != NULL && sceIoGetstat(path, &st) >= 0;
#else
    struct stat st;
    return path != NULL && stat(path, &st) == 0;
#endif
}

/* Size of a regular file in bytes, or -1 when it does not exist. */
static inline long long melee_safe_file_size(const char* path)
{
#ifdef __vita__
    SceIoStat st;
    if (path == NULL || sceIoGetstat(path, &st) < 0) return -1;
    return (long long) st.st_size;
#else
    struct stat st;
    if (path == NULL || stat(path, &st) != 0) return -1;
    return (long long) st.st_size;
#endif
}

static inline void melee_safe_remove_file(const char* path)
{
    if (path == NULL) return;
#ifdef __vita__
    (void) sceIoRemove(path);
#else
    (void) remove(path);
#endif
}

static inline void melee_safe_remove_sidecars(const char* path)
{
    char side[320];
    if (path == NULL) return;
    if (snprintf(side, sizeof(side), "%s.bak", path) < (int) sizeof(side))
        melee_safe_remove_file(side);
    if (snprintf(side, sizeof(side), "%s.tmp", path) < (int) sizeof(side))
        melee_safe_remove_file(side);
}

/* Replaces `path` with the already-complete, synced file `tmp`, preserving the old `path` in `<path>.bak` on Vita (and fallback on POSIX).
 * Returns 1 on success, 0 on failure (leaving `path` or `<path>.bak` intact). */
static inline int melee_safe_replace_tmp(const char* tmp, const char* path)
{
    char bak[320];
    int had;
    if (tmp == NULL || path == NULL) return 0;
    if (snprintf(bak, sizeof(bak), "%s.bak", path) >= (int) sizeof(bak)) return 0;
#ifdef __vita__
    had = melee_safe_exists(path);
    if (had) {
        (void) sceIoRemove(bak);
        if (sceIoRename(path, bak) < 0) {
            if (melee_safe_exists(path)) (void) sceIoRemove(tmp);
            return 0;
        }
    }
    if (sceIoRename(tmp, path) < 0) {
        if (had && !melee_safe_exists(path)) (void) sceIoRename(bak, path);
        if (melee_safe_exists(path)) (void) sceIoRemove(tmp);
        return 0;
    }
    return 1;
#else
    if (rename(tmp, path) == 0) return 1;
    had = melee_safe_exists(path);
    if (!had) {
        (void) remove(tmp);
        return 0;
    }
    (void) remove(bak);
    if (rename(path, bak) != 0) {
        if (melee_safe_exists(path)) (void) remove(tmp);
        return 0;
    }
    if (rename(tmp, path) != 0) {
        if (!melee_safe_exists(path)) (void) rename(bak, path);
        if (melee_safe_exists(path)) (void) remove(tmp);
        return 0;
    }
    return 1;
#endif
}

/* Single-attempt crash-safe write to `<path>.tmp`, sync to storage, and .bak-safe replace of `path`. Returns 1 on success, 0 on failure. */
static inline int melee_safe_write_file_once(const char* path, const void* data, size_t len)
{
    char tmp[320];
    int ok = 1;
    if (path == NULL || (len > 0u && data == NULL)) return 0;
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int) sizeof(tmp)) return 0;
#ifdef __vita__
    {
        const SceUID fd = sceIoOpen(tmp, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        size_t put = 0u;
        if (fd < 0) return 0;
        while (ok && put < len) {
            const size_t chunk = (len - put) > (1u << 20) ? (1u << 20) : (len - put);
            const int r = sceIoWrite(fd, (const uint8_t*) data + put, (SceSize) chunk);
            if (r <= 0) ok = 0;
            else put += (size_t) r;
        }
        if (ok) {
            const int sr = sceIoSyncByFd(fd, 0);
            /* Some Vita card drivers answer EINVAL / ENOSYS / ENOTSUP to sceIoSyncByFd; only real I/O errors fail the save. */
            if (sr < 0 && sr != (int) 0x80010016 && sr != (int) 0x80010058 && sr != (int) 0x80010086)
                ok = 0;
        }
        if (sceIoClose(fd) < 0) ok = 0;
    }
#else
    {
        FILE* f = fopen(tmp, "wb");
        if (f == NULL) return 0;
        if (len > 0u && fwrite(data, 1u, len, f) != len) ok = 0;
        if (ok && fflush(f) != 0) ok = 0;
        if (ok && fsync(fileno(f)) != 0) {
            const int err = errno;
            if (err != EINVAL && err != ENOSYS && err != ENOTSUP) ok = 0;
        }
        if (fclose(f) != 0) ok = 0;
    }
#endif
    if (!ok) {
        melee_safe_remove_file(tmp);
        return 0;
    }
    return melee_safe_replace_tmp(tmp, path);
}

/* Writes `data[0..len)` to `<path>.tmp`, syncs to storage, and .bak-safely replaces `path`.
 * On Vita when `allow_retry` is nonzero, retries across transient post-resume SD2Vita remounts (bounded: 5 x 50 ms normally,
 * up to 40 x 50 ms = 2.0 s within 5 s of a system resume).  Pass `allow_retry = 0` from power-suspend callbacks. */
static inline int melee_safe_write_file_ex(const char* path, const void* data, size_t len, int allow_retry)
{
    if (melee_safe_write_file_once(path, data, len)) return 1;
#ifdef __vita__
    if (allow_retry) {
        static uint32_t s_sr_seen_epoch;
        static uint64_t s_sr_grace_until_us;
        int attempts = 5;
        int i;
        if (melee_vita_resume_epoch != NULL) {
            const uint32_t ep = melee_vita_resume_epoch();
            const uint64_t now = (uint64_t) sceKernelGetProcessTimeWide();
            if (ep != s_sr_seen_epoch) {
                s_sr_seen_epoch = ep;
                s_sr_grace_until_us = now + 5000000ull;
            }
            if (s_sr_grace_until_us != 0ull && now < s_sr_grace_until_us)
                attempts = 40;
        }
        for (i = 0; i < attempts; ++i) {
            sceKernelDelayThread(50u * 1000u);
            if (melee_vita_resume_epoch != NULL) {
                const uint32_t ep = melee_vita_resume_epoch();
                if (ep != s_sr_seen_epoch) {
                    s_sr_seen_epoch = ep;
                    s_sr_grace_until_us = (uint64_t) sceKernelGetProcessTimeWide() + 5000000ull;
                    if (attempts < 40) attempts = 40;
                }
            }
            if (melee_safe_write_file_once(path, data, len)) return 1;
        }
    }
#else
    (void) allow_retry;
#endif
    return 0;
}

/* Writes `data[0..len)` to `<path>.tmp`, syncs to storage, and .bak-safely replaces `path`. Returns 1 on success, 0 on failure. */
static inline int melee_safe_write_file(const char* path, const void* data, size_t len)
{
    return melee_safe_write_file_ex(path, data, len, 1);
}

static inline int melee_safe_rename(const char* from, const char* to)
{
#ifdef __vita__
    return sceIoRename(from, to) >= 0;
#else
    return rename(from, to) == 0;
#endif
}

/* A caller's check that a candidate file (`.tmp` or `.bak`) holds a complete, valid copy: 1 = usable. */
typedef int (*melee_safe_valid_fn)(const char* candidate, void* ctx);

/* Recovers `path` if it is missing or empty on load.  Order: a complete `.tmp` (newer: see 4. above), then `.bak`, then (no .bak at all)
 * any non-empty `.tmp` the validator accepts (never promoting an unvalidated `.tmp` over an existing non-empty primary file).
 * `valid` may be NULL: then a .tmp counts as complete when it is non-empty and, if a .bak exists, the same size as it (or primary is missing/empty).
 * Returns 1 if recovered from .bak, 2 if recovered from .tmp, 0 if `path` already existed and was non-empty or nothing usable was found. */
static inline int melee_safe_recover_file_ex(const char* path, melee_safe_valid_fn valid, void* ctx)
{
    char tmp[320], bak[320];
    long long primary_size, tmp_size, bak_size;
    int tmp_ok = 0;
    if (path == NULL) return 0;
    primary_size = melee_safe_file_size(path);
    if (primary_size > 0) return 0;
    if (snprintf(tmp, sizeof(tmp), "%s.tmp", path) >= (int) sizeof(tmp) || snprintf(bak, sizeof(bak), "%s.bak", path) >= (int) sizeof(bak)) return 0;
    tmp_size = melee_safe_file_size(tmp);
    bak_size = melee_safe_file_size(bak);
    if (tmp_size > 0) {
        if (valid != NULL) {
            tmp_ok = valid(tmp, ctx) != 0;
        } else {
            /* Without a validator: if a non-empty .bak exists, only prefer .tmp when it matches .bak's exact size
             * (prevents promoting a truncated .tmp over a complete .bak). */
            tmp_ok = bak_size > 0 ? (tmp_size == bak_size) : (bak_size < 0);
        }
        if (tmp_ok) {
            if (primary_size == 0) melee_safe_remove_file(path);
            if (melee_safe_rename(tmp, path)) return 2;
        }
    }
    if (bak_size > 0 && (valid != NULL ? (valid(bak, ctx) != 0) : 1)) {
        if (primary_size == 0) melee_safe_remove_file(path);
        if (melee_safe_rename(bak, path)) return 1;
    }
    return 0;
}

static inline int melee_safe_recover_file(const char* path)
{
    return melee_safe_recover_file_ex(path, NULL, NULL);
}

#endif /* MELEE_VITA_SAFE_REPLACE_H */
