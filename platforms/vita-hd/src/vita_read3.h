/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Three answers for a save or settings file: read / not there / the card does not give it.
 * A card that has just woken up (or an SD2Vita that is slow or loose) can refuse one open or read.  That is neither "damaged" nor "no file": judged that
 * way, an older .bak took the place of a good file for good, or a new one was written over it.  Only the folder's listing says that a file is not there,
 * only bytes that were all read are judged, and on "cannot read" nothing is changed. */
#ifndef MELEE_VITA_READ3_H
#define MELEE_VITA_READ3_H

#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <strings.h>

#ifdef __vita__
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#else
#include <dirent.h>
#include <errno.h>
#include <time.h>
#endif

#include "bootui_vita.h"
#include "vita_log.h"

#define MELEE_READ_OK 1
#define MELEE_READ_ABSENT 0
#define MELEE_READ_CANNOT (-1)

/* Host tests only (never defined in the game): force an open to fail, and skip the waits. */
extern int melee_vita_test_read_fail(const char* path) __attribute__((weak));
extern void melee_vita_test_sleep(unsigned ms) __attribute__((weak));

/* OK = the folder has `path`, ABSENT = the folder was listed completely and does not have it, CANNOT = the folder cannot be listed. */
static inline int melee_read3_listed(const char* path)
{
    char dir[320];
    const char* name = path != NULL ? strrchr(path, '/') : NULL;
    int found = 0;
    if (name == NULL || (size_t) (name - path) >= sizeof(dir)) return MELEE_READ_CANNOT;
    memcpy(dir, path, (size_t) (name - path));
    dir[name - path] = '\0';
    ++name;
#ifdef __vita__
    {
        SceIoDirent e;
        int r;
        const SceUID d = sceIoDopen(dir);
        if (d < 0) return MELEE_READ_CANNOT;
        for (;;) {
            memset(&e, 0, sizeof(e));
            r = sceIoDread(d, &e);
            if (r <= 0) break;
            if (strcasecmp(e.d_name, name) == 0) found = 1;
        }
        sceIoDclose(d);
        if (r < 0 && !found) return MELEE_READ_CANNOT;
    }
#else
    {
        struct dirent* e;
        DIR* d = opendir(dir);
        if (d == NULL) return errno == ENOENT ? MELEE_READ_ABSENT : MELEE_READ_CANNOT;
        while ((e = readdir(d)) != NULL)
            if (strcasecmp(e->d_name, name) == 0) found = 1;
        closedir(d);
    }
#endif
    return found ? MELEE_READ_OK : MELEE_READ_ABSENT;
}

/* Reads the first min(size, cap) bytes of `path` into buf and sets *size to the file's length.  OK only when all of those bytes came.  With buf == NULL
 * the whole file is read and discarded (is it readable at all?).  One attempt: the caller waits and tries again (melee_read3_wait). */
static inline int melee_read3(const char* path, void* buf, size_t cap, long long* size)
{
    uint8_t scratch[4096];
    long long len = -1, want, got = 0;
    int ok = 0;
    const int listed = melee_read3_listed(path);
    if (size != NULL) *size = 0;
    if (listed != MELEE_READ_OK) return listed;
    if (melee_vita_test_read_fail != NULL && melee_vita_test_read_fail(path)) return MELEE_READ_CANNOT;
#ifdef __vita__
    {
        const SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
        if (fd < 0) return MELEE_READ_CANNOT;
        len = (long long) sceIoLseek(fd, 0, SCE_SEEK_END);
        if (len >= 0 && sceIoLseek(fd, 0, SCE_SEEK_SET) == 0) {
            want = buf != NULL && len > (long long) cap ? (long long) cap : len;
            while (got < want) {
                const size_t chunk = buf != NULL || want - got < (long long) sizeof(scratch) ? (size_t) (want - got) : sizeof(scratch);
                const int r = sceIoRead(fd, buf != NULL ? (void*) ((uint8_t*) buf + got) : (void*) scratch, (SceSize) chunk);
                if (r <= 0) break;
                got += r;
            }
            ok = got == want;
        }
        sceIoClose(fd);
    }
#else
    {
        FILE* f = fopen(path, "rb");
        if (f == NULL) return MELEE_READ_CANNOT;
        if (fseek(f, 0, SEEK_END) == 0 && (len = ftell(f)) >= 0 && fseek(f, 0, SEEK_SET) == 0) {
            want = buf != NULL && len > (long long) cap ? (long long) cap : len;
            while (got < want) {
                const size_t chunk = buf != NULL || want - got < (long long) sizeof(scratch) ? (size_t) (want - got) : sizeof(scratch);
                const size_t r = fread(buf != NULL ? (void*) ((uint8_t*) buf + got) : (void*) scratch, 1, chunk, f);
                if (r == 0u) break;
                got += (long long) r;
            }
            ok = got == want && !ferror(f);
        }
        fclose(f);
    }
#endif
    if (!ok) return MELEE_READ_CANNOT;
    if (size != NULL) *size = len;
    return MELEE_READ_OK;
}

/* Waits before the next try (50, 150, 300, then 500 ms), about 12 s in all.  0 = the time is up.  Start with *step = 0. */
static inline int melee_read3_wait(int* step)
{
    static const unsigned k_ms[3] = { 50u, 150u, 300u };
    const unsigned ms = *step < 3 ? k_ms[*step] : 500u;
    if (*step >= 26) return 0;
    ++*step;
    if (melee_vita_test_sleep != NULL) { melee_vita_test_sleep(ms); return 1; }
#ifdef __vita__
    sceKernelDelayThread(ms * 1000u);
#else
    {
        const struct timespec ts = { 0, (long) ms * 1000000L };
        nanosleep(&ts, NULL);
    }
#endif
    return 1;
}

/* Tells the player and waits for the answer.  Exit ends the program with nothing changed.  1 = go on; 0 = asked often enough (without a screen the answer
 * is always "go on": the caller must then leave the file alone). */
static inline int melee_read3_ask(int err, const char* detail, int* asks)
{
    if (*asks >= 8) return 0;
    ++*asks;
    if (!melee_bootui_error(err, detail, 1)) {
        melee_vita_log_stop();
#ifdef __vita__
        sceKernelExitProcess(0);
#endif
        return 0;
    }
    return 1;
}

#endif /* MELEE_VITA_READ3_H */
