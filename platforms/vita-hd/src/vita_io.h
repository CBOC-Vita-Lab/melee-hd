/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Tiny file API over sceIo (Vita) or POSIX (host tests), so the disc code runs in both. */
#ifndef MELEE_HD_VITA_IO_H
#define MELEE_HD_VITA_IO_H

#include <stdint.h>
#include <stddef.h>

#ifdef __vita__
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/io/dirent.h>
#include <psp2/kernel/processmgr.h>
#include <stdio.h>
#include <string.h>
typedef int mio_fd;
static inline mio_fd mio_open(const char* path) { return sceIoOpen(path, SCE_O_RDONLY, 0); }
static inline int64_t mio_pread(mio_fd fd, void* out, size_t n, uint64_t off)
{
    return sceIoPread(fd, out, n, (SceOff) off);
}
static inline void mio_close(mio_fd fd) { if (fd >= 0) sceIoClose(fd); }
static inline int64_t mio_size(const char* path)
{
    SceIoStat st;
    return sceIoGetstat(path, &st) < 0 ? -1 : (int64_t) st.st_size;
}
static inline void mio_mkdir(const char* path) { sceIoMkdir(path, 0777); }
/* directory listing (overlay scan at mount) and a microsecond clock (load timing) */
typedef SceUID mio_dir;
static inline mio_dir mio_dir_open(const char* path) { return sceIoDopen(path); }
static inline int mio_dir_next(mio_dir d, char* name, size_t n, int* is_dir, int64_t* size)
{
    SceIoDirent e;
    if (d < 0) return 0;
    memset(&e, 0, sizeof e);
    if (sceIoDread(d, &e) <= 0) return 0;
    snprintf(name, n, "%s", e.d_name);
    *is_dir = SCE_S_ISDIR(e.d_stat.st_mode) ? 1 : 0;
    *size = (int64_t) e.d_stat.st_size;
    return 1;
}
static inline void mio_dir_close(mio_dir d) { if (d >= 0) sceIoDclose(d); }
static inline uint64_t mio_now_us(void) { return (uint64_t) sceKernelGetProcessTimeWide(); }
#else
#include <dirent.h>
#include <fcntl.h>
#include <stdio.h>
#include <time.h>
#include <sys/stat.h>
#include <unistd.h>
typedef int mio_fd;
static inline mio_fd mio_open(const char* path) { return open(path, O_RDONLY); }
static inline int64_t mio_pread(mio_fd fd, void* out, size_t n, uint64_t off)
{
    return pread(fd, out, n, (off_t) off);
}
static inline void mio_close(mio_fd fd) { if (fd >= 0) close(fd); }
static inline int64_t mio_size(const char* path)
{
    struct stat st;
    return stat(path, &st) < 0 ? -1 : (int64_t) st.st_size;
}
static inline void mio_mkdir(const char* path) { mkdir(path, 0777); }
typedef DIR* mio_dir;
static inline mio_dir mio_dir_open(const char* path) { return opendir(path); }
static inline int mio_dir_next(mio_dir d, char* name, size_t n, int* is_dir, int64_t* size)
{
    struct dirent* e;
    struct stat st;
    if (!d) return 0;
    while ((e = readdir(d)) != NULL) {
        if (fstatat(dirfd(d), e->d_name, &st, 0) != 0) continue;
        snprintf(name, n, "%s", e->d_name);
        *is_dir = S_ISDIR(st.st_mode) ? 1 : 0;
        *size = (int64_t) st.st_size;
        return 1;
    }
    return 0;
}
static inline void mio_dir_close(mio_dir d) { if (d) closedir(d); }
static inline uint64_t mio_now_us(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t) ts.tv_sec * 1000000u + (uint64_t) ts.tv_nsec / 1000u;
}
#endif

#endif
