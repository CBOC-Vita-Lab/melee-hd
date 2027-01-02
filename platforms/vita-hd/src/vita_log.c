/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Melee HD log: ux0:data/melee-hd/melee-hd.log (previous run rotated to melee-hd.log.prev).
 * Release builds (MELEE_VITA_RELEASE) compile verbose melee_vita_log_info() out to a 0-cost inline no-op,
 * while keeping a hard-capped 128 KiB log for boot banner, warnings, errors, resume notices, and fatal crashes. */
#define MELEE_VITA_LOG_IMPL 1
#include "vita_log.h"
#include "vita_run_end.h"
#include "vita_paths.h"
#include "vita_io.h"
#ifdef __vita__
#include <psp2/io/fcntl.h>
#include <psp2/kernel/threadmgr.h>
#endif
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

#define MELEE_VITA_LOG_RELEASE_CAP (128u * 1024u)
#define MELEE_VITA_LOG_FATAL_RESERVE 2048u
#define MELEE_HD_LOG_FATAL_MARK MELEE_HD_ROOT "/melee-hd.fatal"

static FILE* s_log;
/* Lines go to one of two RAM buffers under lock(), which is never held across a card write: a thread that logs while the watchdog writes the
 * other buffer out does not wait for the card.  s_io (held around every use of s_log's file) keeps the writers in order. */
/* The player build's log takes only boot lines, warnings and errors, each written at once: the buffers there just hold what other threads log while
 * a write is in flight. */
#if defined(MELEE_VITA_RELEASE) && !defined(MELEE_VITA_RENDER_TRACE)
#define MELEE_VITA_LOG_BUF (8u * 1024u)
#else
#define MELEE_VITA_LOG_BUF (64u * 1024u)
#endif
#define MELEE_VITA_LOG_IO_WAIT_MS 500u   /* the most a line waits for a card that has stopped answering */
static char s_pend[2][MELEE_VITA_LOG_BUF];
static size_t s_fill;
static unsigned s_cur;
static volatile int s_io;
/* Host tests only: 1 = this write fails, as on a file that died in the console's sleep. */
extern int melee_vita_test_log_write_fail(void) __attribute__((weak));
static unsigned s_lines;
static size_t s_bytes;
static int s_capped;
static int s_fatal_marked;

#ifdef __vita__
#define MELEE_LOG_LOCK_TIMEOUT_US 500000u
static SceKernelLwMutexWork s_log_mtx;
static volatile int s_log_mtx_state; /* 0 = uninit, 1 = initing, 2 = ready, -1 = spin fallback */
static volatile int s_lock;

static void log_mtx_ensure(void)
{
    int st = __atomic_load_n(&s_log_mtx_state, __ATOMIC_ACQUIRE);
    unsigned waited = 0u;
    if (st == 2 || st == -1) return;
    if (st == 0) {
        int expected = 0;
        if (__atomic_compare_exchange_n(&s_log_mtx_state, &expected, 1, 0, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            int rc = sceKernelCreateLwMutex(&s_log_mtx, "melee_log",
                                            SCE_KERNEL_MUTEX_ATTR_RECURSIVE | SCE_KERNEL_ATTR_THREAD_PRIO,
                                            0, NULL);
            if (rc < 0)
                rc = sceKernelCreateLwMutex(&s_log_mtx, "melee_log", SCE_KERNEL_MUTEX_ATTR_RECURSIVE, 0, NULL);
            __atomic_store_n(&s_log_mtx_state, rc >= 0 ? 2 : -1, __ATOMIC_RELEASE);
            return;
        }
    }
    while (__atomic_load_n(&s_log_mtx_state, __ATOMIC_ACQUIRE) == 1 && waited < 5000u) {
        sceKernelDelayThread(100u);
        ++waited;
    }
}

/* Returns 2 when s_log_mtx was acquired, 1 when s_lock spinlock was acquired, 0 on timeout. */
static int lock(void)
{
    unsigned waited = 0u;
    log_mtx_ensure();
    if (__atomic_load_n(&s_log_mtx_state, __ATOMIC_ACQUIRE) == 2) {
        SceUInt timeout = MELEE_LOG_LOCK_TIMEOUT_US;
        return sceKernelLockLwMutex(&s_log_mtx, 1, &timeout) >= 0 ? 2 : 0;
    }
    while (__atomic_exchange_n(&s_lock, 1, __ATOMIC_ACQUIRE)) {
        if (++waited >= 5000u) return 0;
        sceKernelDelayThread(100u);
    }
    return 1;
}

static void unlock(int held)
{
    if (held == 2) {
        (void) sceKernelUnlockLwMutex(&s_log_mtx, 1);
    } else if (held == 1) {
        __atomic_store_n(&s_lock, 0, __ATOMIC_RELEASE);
    }
}
#else
static volatile int s_lock;
static int lock(void) { while (__atomic_exchange_n(&s_lock, 1, __ATOMIC_ACQUIRE)) {} return 1; }
static void unlock(int held) { if (held == 1) __atomic_store_n(&s_lock, 0, __ATOMIC_RELEASE); }
#endif

static int io_lock(void)
{
    unsigned waited = 0u;
    while (__atomic_exchange_n(&s_io, 1, __ATOMIC_ACQUIRE)) {
        if (++waited >= MELEE_VITA_LOG_IO_WAIT_MS) return 0;   /* (a stuck card must not stop a crash report or the exit) */
#ifdef __vita__
        sceKernelDelayThread(1000u);
#else
        { const struct timespec ms = {0, 1000000}; (void) nanosleep(&ms, NULL); }
#endif
    }
    return 1;
}
static void io_unlock(void) { __atomic_store_n(&s_io, 0, __ATOMIC_RELEASE); }

static int write_all(FILE* fp, const char* data, size_t n)
{
    if (melee_vita_test_log_write_fail != NULL && melee_vita_test_log_write_fail()) return 0;
    return fwrite(data, 1, n, fp) == n && fflush(fp) == 0;
}

/* Writes what is buffered.  A file that no longer takes it (it dies in the console's sleep: every line after a wake was lost) is opened again. */
static int drain(void)
{
    const char* buf;
    size_t n;
    FILE* fp;
    int held;
    if (!io_lock()) return 0;
    held = lock();
    if (!held) { io_unlock(); return 1; }
    buf = s_pend[s_cur];
    n = s_fill;
    s_cur ^= 1u;
    s_fill = 0u;
    unlock(held);
    fp = __atomic_load_n(&s_log, __ATOMIC_ACQUIRE);
    if (n != 0u && fp != NULL && !write_all(fp, buf, n)) {
        FILE* again = fopen(MELEE_HD_LOG, "ab");
        if (again != NULL) {
            (void) setvbuf(again, NULL, _IONBF, 0);
            __atomic_store_n(&s_log, again, __ATOMIC_RELEASE);
            fclose(fp);
            (void) write_all(again, buf, n);
        }
    }
    io_unlock();
    return 1;
}

/* lock() held.  0 = the buffer is full. */
static int append(const char* data, size_t n)
{
    if (s_fill + n > MELEE_VITA_LOG_BUF) return 0;
    memcpy(s_pend[s_cur] + s_fill, data, n);
    s_fill += n;
    return 1;
}

static void mark_fatal_file(void)
{
    if (s_fatal_marked) return;
    s_fatal_marked = 1;
#ifdef __vita__
    {
        const SceUID fd = sceIoOpen(MELEE_HD_LOG_FATAL_MARK, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (fd >= 0) {
            static const char one = '1';
            (void) sceIoWrite(fd, &one, 1);
            (void) sceIoClose(fd);
        }
    }
#else
    {
        FILE* f = fopen(MELEE_HD_LOG_FATAL_MARK, "wb");
        if (f != NULL) {
            fputc('1', f);
            fclose(f);
        }
    }
#endif
}

#define MELEE_VITA_LOG_CRASH_KEEP 3
#define MELEE_VITA_LOG_CRASH_COPY_MAX (512u * 1024u)   /* the tail of a long test-build log is what matters */
#define MELEE_VITA_LOG_FATAL_SCAN_MAX (64u * 1024u)

extern int melee_launch_guard_previous(void) __attribute__((weak));   /* launch_guard.c */
static char s_crash_note[160];
static int s_away;

/* 1 when the log at `path` (the previous run's) holds a FATAL line in its last 64 KiB (only called on unclean launch). */
static int log_has_fatal(const char* path)
{
    char buf[4096 + 5];
    FILE* f = fopen(path, "rb");
    long size;
    size_t remain, carry = 0u;
    if (f == NULL) return 0;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    if (size <= 0) { fclose(f); return 0; }
    remain = (size_t) size > MELEE_VITA_LOG_FATAL_SCAN_MAX ? MELEE_VITA_LOG_FATAL_SCAN_MAX : (size_t) size;
    fseek(f, size - (long) remain, SEEK_SET);
    while (remain > 0u) {
        const size_t want = remain < 4096u ? remain : 4096u;
        const size_t got = fread(buf + carry, 1, want, f);
        size_t total, i;
        if (got == 0u) break;
        total = carry + got;
        for (i = carry; i < total; ++i)
            if (buf[i] == '\0') buf[i] = ' ';
        buf[total] = '\0';
        if (strstr(buf, "FATAL") != NULL) {
            fclose(f);
            return 1;
        }
        carry = total >= 4u ? 4u : total;
        memmove(buf, buf + total - carry, carry);
        remain -= got;
    }
    fclose(f);
    return 0;
}

/* Galaxy 3.2.1 / NHL XPORT-11: one .prev is not enough evidence.  When the previous run crashed (the launch guard was still armed: it never
 * showed its first pictures, or a FATAL marker was written), its log is also kept as melee-hd.log.crash (older ones .crash.1, .crash.2).
 * Clean launches skip scanning 64 KiB of the previous log. */
static void keep_crash_log(void)
{
    char from[96], to[96];
    static char chunk[16 * 1024];
    const int guard = melee_launch_guard_previous ? melee_launch_guard_previous() : 0;
    const int had_fatal_mark = mio_size(MELEE_HD_LOG_FATAL_MARK) >= 0;
    int fatal = had_fatal_mark;
    FILE* in;
    FILE* out;
    long size;
    int i;
    if (had_fatal_mark) {
#ifdef __vita__
        sceIoRemove(MELEE_HD_LOG_FATAL_MARK);
#else
        remove(MELEE_HD_LOG_FATAL_MARK);
#endif
    }
    if (guard <= 0 && !had_fatal_mark) return;
    if (!fatal) fatal = log_has_fatal(MELEE_HD_LOG);
    in = fopen(MELEE_HD_LOG, "rb");
    if (in == NULL) return;
    for (i = MELEE_VITA_LOG_CRASH_KEEP - 1; i >= 1; --i) {
        if (i == 1) snprintf(from, sizeof from, "%s.crash", MELEE_HD_LOG);
        else snprintf(from, sizeof from, "%s.crash.%d", MELEE_HD_LOG, i - 1);
        snprintf(to, sizeof to, "%s.crash.%d", MELEE_HD_LOG, i);
        remove(to);
        rename(from, to);
    }
    snprintf(to, sizeof to, "%s.crash", MELEE_HD_LOG);
    out = fopen(to, "wb");
    if (out == NULL) { fclose(in); return; }
    fseek(in, 0, SEEK_END);
    size = ftell(in);
    fseek(in, size > (long) MELEE_VITA_LOG_CRASH_COPY_MAX ? size - (long) MELEE_VITA_LOG_CRASH_COPY_MAX : 0, SEEK_SET);
    for (;;) {
        const size_t n = fread(chunk, 1, sizeof chunk, in);
        if (n == 0 || fwrite(chunk, 1, n, out) != n) break;
    }
    fclose(in);
    fclose(out);
    snprintf(s_crash_note, sizeof s_crash_note, "[log] the previous run %s: its log is kept as %s",
             fatal ? "ended with a FATAL error" : "did not finish starting (launch guard)", to);
}

/* Looked at before the rotation: did the previous run end while the game was in the background? */
static void note_ended_away(void)
{
    static char tail[4096 + 1];
    FILE* f = fopen(MELEE_HD_LOG, "rb");
    long size;
    size_t n, i;
    if (f == NULL) return;
    fseek(f, 0, SEEK_END);
    size = ftell(f);
    fseek(f, size > 4096 ? size - 4096 : 0, SEEK_SET);
    n = fread(tail, 1, 4096, f);
    fclose(f);
    for (i = 0; i < n; ++i)
        if (tail[i] == '\0') tail[i] = ' ';
    tail[n] = '\0';
    s_away = melee_run_ended_away(tail);
}

static void rotate_previous_log(void)
{
    s_away = 0;
    note_ended_away();
    keep_crash_log();
#ifdef __vita__
    sceIoRemove(MELEE_HD_LOG_PREV);
    sceIoRename(MELEE_HD_LOG, MELEE_HD_LOG_PREV);
#else
    remove(MELEE_HD_LOG_PREV);
    rename(MELEE_HD_LOG, MELEE_HD_LOG_PREV);
#endif
}

int melee_vita_log_start(void)
{
    char crash_note[sizeof s_crash_note];
    FILE* opened;
    int held;
    crash_note[0] = '\0';
    mio_mkdir(MELEE_HD_ROOT);
    drain();
    if (!io_lock()) return -1;
    held = lock();
    if (!held) { io_unlock(); return -1; }
    {
        FILE* old = __atomic_load_n(&s_log, __ATOMIC_ACQUIRE);
        if (old != NULL) {
            fclose(old);
            __atomic_store_n(&s_log, NULL, __ATOMIC_RELEASE);
        }
    }
    rotate_previous_log();
    opened = fopen(MELEE_HD_LOG, "wb");
    if (opened != NULL) (void) setvbuf(opened, NULL, _IONBF, 0);   /* buffered above, in s_pend */
    s_fill = 0u;
    __atomic_store_n(&s_log, opened, __ATOMIC_RELEASE);
    s_lines = 0u;
    s_bytes = 0u;
    s_capped = 0;
    s_fatal_marked = 0;
    if (s_crash_note[0]) {
        memcpy(crash_note, s_crash_note, sizeof crash_note);
        s_crash_note[0] = '\0';
    }
    unlock(held);
    io_unlock();
    if (crash_note[0]) melee_vita_log_boot("%s", crash_note);
    if (s_away)
        melee_vita_log_boot("[log] the previous run was closed while in the background (PS button or sleep): by the player, for another app, or by the system");
    return opened != NULL ? 0 : -1;
}

static void log_write_v(const char* prefix, const char* format, va_list args,
                        int force_flush, int is_critical)
{
    char line[520];             /* prefix, text, newline: one buffer, small-stack threads log too */
    char* message;
    size_t plen, mlen, total;
    int is_fatal, held, stuck = 0;
    if (__atomic_load_n(&s_log, __ATOMIC_ACQUIRE) == NULL) return;
    plen = prefix != NULL ? strlen(prefix) : 0u;
    if (plen > 7u) plen = 7u;
    if (plen != 0u) memcpy(line, prefix, plen);
    message = line + plen;
    vsnprintf(message, 512u, format, args);
    mlen = strlen(message);
    total = plen + mlen + 1u;
    is_fatal = strstr(message, "FATAL") != NULL;
    {
        int tries, put = 0;
        line[plen + mlen] = '\n';
        total = plen + mlen + 1u;
        for (tries = 0; tries < 3 && !put; ++tries) {
            if (tries != 0 && !drain()) { stuck = 1; break; }   /* the buffer is full: this thread writes it out */
            held = lock();
            if (!held) break;
#if defined(MELEE_VITA_RELEASE) && !defined(MELEE_VITA_RENDER_TRACE)
            {
                const size_t limit = (is_critical || is_fatal)
                    ? MELEE_VITA_LOG_RELEASE_CAP
                    : (MELEE_VITA_LOG_RELEASE_CAP - MELEE_VITA_LOG_FATAL_RESERVE);
                if (s_bytes + total > limit) {
                    if (!s_capped && !is_critical && !is_fatal) {
                        static const char kTrunc[] = "[log] 128 KiB cap reached; further warnings omitted\n";
                        if (s_bytes + sizeof(kTrunc) - 1u <= MELEE_VITA_LOG_RELEASE_CAP && append(kTrunc, sizeof(kTrunc) - 1u))
                            s_bytes += sizeof(kTrunc) - 1u;
                        s_capped = 1;
                    }
                    unlock(held);
                    break;
                }
            }
#else
            (void) is_critical;
#endif
            put = append(line, total);
            if (put) {
                s_bytes += total;
                ++s_lines;
            }
            unlock(held);
        }
    }
    /* Ordinary lines only go to the buffer: a card write on a render or game thread is a late picture, and a match's first pictures print about
     * twenty lines.  The watchdog writes them out every 2 s; boot lines, warnings and errors are written at once. */
    if ((force_flush || is_fatal) && !stuck)   /* (one wait a line) */
        (void) drain();
    if (is_fatal) mark_fatal_file();
}

void melee_vita_log_boot(const char* format, ...)
{
    va_list args;
    if (__atomic_load_n(&s_log, __ATOMIC_ACQUIRE) == NULL) return;
    va_start(args, format);
    log_write_v(NULL, format, args, 1, 0);
    va_end(args);
}

void melee_vita_log_warn(const char* format, ...)
{
    va_list args;
    if (__atomic_load_n(&s_log, __ATOMIC_ACQUIRE) == NULL) return;
    va_start(args, format);
    log_write_v("[WARN] ", format, args, 1, 0);
    va_end(args);
}

void melee_vita_log_err(const char* format, ...)
{
    va_list args;
    if (__atomic_load_n(&s_log, __ATOMIC_ACQUIRE) == NULL) return;
    va_start(args, format);
    log_write_v("[ERR] ", format, args, 1, 1);
    va_end(args);
}

#if !(defined(MELEE_VITA_RELEASE) && !defined(MELEE_VITA_RENDER_TRACE))
void melee_vita_log_info(const char* format, ...)
{
    va_list args;
    if (__atomic_load_n(&s_log, __ATOMIC_ACQUIRE) == NULL) return;
    va_start(args, format);
    log_write_v(NULL, format, args, 0, 0);
    va_end(args);
}
#else
/* Release-mode out-of-line no-op stub so any TU that forward-declares
 * melee_vita_log_info without including vita_log.h still links cleanly. */
void melee_vita_log_info(const char* format, ...) { (void) format; }
#endif

int melee_vita_debugger_wait(void) { return -1; }

void melee_vita_log_flush(void) { drain(); }

void melee_vita_log_stop(void)
{
    FILE* fp;
    drain();
    if (!io_lock()) {
        __atomic_store_n(&s_log, NULL, __ATOMIC_RELEASE);
        return;
    }
    fp = __atomic_exchange_n(&s_log, NULL, __ATOMIC_ACQ_REL);
    if (fp != NULL) fclose(fp);
    io_unlock();
}
