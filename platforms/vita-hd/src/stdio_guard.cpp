// SPDX-License-Identifier: GPL-3.0-or-later
// newlib stdio + pthread stack hardening on the Vita: one recursive bounded lock around opening/closing FILEs and
// newlib's internal __sfp FILE-slot allocator, safe _lseek_r on closed descriptors, and a 128 KiB pthread stack floor.
// Ported from Galaxy 3.2 (fd_guard.cpp, vita_runtime_hardening.cpp) and Strikers v2.2 (np_stdio_lock.cpp).
//
// 1. fopen / freopen / fdopen / tmpfile / fclose / __sfp / __sfp_lock_{acquire,release}.  The VitaSDK C library's
//    __sfp takes no lock, and fclose gives a slot back in two steps under a lock that __sfp never takes.  Every call
//    takes one pre-constructor-safe recursive SceKernelLwMutexWork with a 3-second timeout so a crash inside fopen/fclose
//    can never deadlock crash logging.
// 2. _lseek_r (under fseek / ftell) reads the descriptor record of __vita_fd_grab without a NULL check: a seek on a
//    closed or never-opened handle is a data abort at address 4.  The wrapper answers -1 / EBADF instead.
// 3. remove() on a directory falls back to rmdir (newlib's remove only calls sceIoRemove).
// 4. pthread_create enforces a 128 KiB minimum stack size (preserving caller attributes and custom stacks) and logs
//    sceKernelGetFreeMemorySize on failure.
//
// The wraps are link-time (-Wl,--wrap=... in build-hd/hd-link.sh, only when this file is in the tree; HD_STDIO_GUARD=0
// links without them for an A/B).  Nothing inside the stdio lock writes to the log file (the log writer itself opens
// files under its own lock): refused seeks are counted (melee_stdio_guard_bad_seeks) and printed via sceClibPrintf.
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <reent.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#include <psp2/io/fcntl.h>
#include <psp2/kernel/clib.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>

extern "C" {
void* __vita_fd_grab(int fd);
void __vita_fd_drop(void* descriptor);
int __vita_sce_errno_to_errno(int code, int is_net);
void melee_vita_log_err(const char* format, ...) __attribute__((weak, format(printf, 1, 2)));
}

namespace {

constexpr SceUInt kStdioLockTimeoutUs = 3000000u;
constexpr size_t kMinPthreadStackBytes = 128u * 1024u;

alignas(8) SceKernelLwMutexWork sStdioMutex{};
int sGate = 0;     // 0 = not created, 1 = creating, 2 = ready, 3 = failed
int sOwner = 0;    // thread id of the holder (0 = free)
int sDepth = 0;    // only the holder reads / writes it
bool sKernelLocked = false;
int sBadSeeks = 0;
int sLockTimeouts = 0;
int sLseekSelfTestState = 0;  // 0 = not run, 1 = running, 2 = fast path verified, 3 = fallback to __real__lseek_r

bool LockReady() noexcept {
    const int s = __atomic_load_n(&sGate, __ATOMIC_ACQUIRE);
    if (__builtin_expect(s == 2, 1)) return true;
    if (s == 3) return false;
    int zero = 0;
    if (s == 0 && __atomic_compare_exchange_n(&sGate, &zero, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
        // SCE_KERNEL_ATTR_THREAD_PRIO: the highest-priority waiter first (no FIFO priority inversion behind a low-priority writer)
        int rc = sceKernelCreateLwMutex(&sStdioMutex, "mlh_stdio", SCE_KERNEL_ATTR_THREAD_PRIO, 0, nullptr);
        if (rc < 0) rc = sceKernelCreateLwMutex(&sStdioMutex, "mlh_stdio", 0, 0, nullptr);
        __atomic_store_n(&sGate, rc >= 0 ? 2 : 3, __ATOMIC_RELEASE);
        return rc >= 0;
    }
    const SceUInt64 spinStart = sceKernelGetProcessTimeWide();
    while (__atomic_load_n(&sGate, __ATOMIC_ACQUIRE) == 1) {
        if (sceKernelGetProcessTimeWide() - spinStart >= kStdioLockTimeoutUs) return false;
        sceKernelDelayThread(100);
    }
    return __atomic_load_n(&sGate, __ATOMIC_ACQUIRE) == 2;
}

bool Lock() noexcept {
    const int me = sceKernelGetThreadId();
    if (__atomic_load_n(&sOwner, __ATOMIC_ACQUIRE) == me) {
        ++sDepth;
        return true;
    }
    bool locked = false;
    const SceUInt64 startUs = sceKernelGetProcessTimeWide();
    if (LockReady()) {
        if (sceKernelTryLockLwMutex(&sStdioMutex, 1) >= 0) {
            locked = true;
        } else {
            SceUInt timeout = kStdioLockTimeoutUs;
            if (sceKernelLockLwMutex(&sStdioMutex, 1, &timeout) >= 0) {
                locked = true;
            } else {
                __atomic_fetch_add(&sLockTimeouts, 1, __ATOMIC_RELAXED);
                return false;
            }
        }
    }
    // Claim the single atomic owner CAS word (bounded to 3 s) so a failed kernel lock still serialises
    // against active holders without deadlocking if a holder crashed while holding the lock.
    int none = 0;
    while (!__atomic_compare_exchange_n(&sOwner, &none, me, false, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) {
        if (sceKernelGetProcessTimeWide() - startUs >= kStdioLockTimeoutUs) {
            if (locked) sceKernelUnlockLwMutex(&sStdioMutex, 1);
            __atomic_fetch_add(&sLockTimeouts, 1, __ATOMIC_RELAXED);
            return false;
        }
        none = 0;
        sceKernelDelayThread(50);
    }
    sKernelLocked = locked;
    sDepth = 1;
    return true;
}

void Unlock() noexcept {
    if (__atomic_load_n(&sOwner, __ATOMIC_RELAXED) != sceKernelGetThreadId()) return;
    if (--sDepth > 0) return;
    const bool locked = sKernelLocked;
    sKernelLocked = false;
    __atomic_store_n(&sOwner, 0, __ATOMIC_RELEASE);
    if (locked) sceKernelUnlockLwMutex(&sStdioMutex, 1);
}

struct Hold {
    bool held = false;
    Hold() noexcept : held(Lock()) {}
    ~Hold() { if (held) Unlock(); }
};

void CopyPthreadAttr(const pthread_attr_t* src, pthread_attr_t* dst) noexcept {
    int val = 0;
    if (pthread_attr_getdetachstate(src, &val) == 0) pthread_attr_setdetachstate(dst, val);
    sched_param sp{};
    if (pthread_attr_getschedparam(src, &sp) == 0) pthread_attr_setschedparam(dst, &sp);
    pthread_attr_t* mutSrc = const_cast<pthread_attr_t*>(src);
    if (pthread_attr_getschedpolicy(mutSrc, &val) == 0) pthread_attr_setschedpolicy(dst, val);
    if (pthread_attr_getinheritsched(mutSrc, &val) == 0) pthread_attr_setinheritsched(dst, val);
    if (pthread_attr_getscope(src, &val) == 0) pthread_attr_setscope(dst, val);
    size_t guardSz = 0u;
    if (pthread_attr_getguardsize(src, &guardSz) == 0) pthread_attr_setguardsize(dst, guardSz);
}

}  // namespace

extern "C" {

// For anyone else that must not race fopen / fclose (newlib's FILE table)
void melee_stdio_lock_acquire(void) { (void) Lock(); }
void melee_stdio_lock_release(void) { Unlock(); }
int melee_stdio_guard_bad_seeks(void) { return __atomic_load_n(&sBadSeeks, __ATOMIC_RELAXED); }
int melee_stdio_guard_lock_timeouts(void) { return __atomic_load_n(&sLockTimeouts, __ATOMIC_RELAXED); }

void __wrap___sfp_lock_acquire(void) { (void) Lock(); }
void __wrap___sfp_lock_release(void) { Unlock(); }

FILE* __real___sfp(struct _reent* r);
FILE* __wrap___sfp(struct _reent* r) {
    Hold hold;
    return __real___sfp(r);
}

off_t __real__lseek_r(struct _reent* reent, int fd, off_t offset, int whence);

// Runtime verification of VitaSDK newlib's __vita_fd_grab descriptor layout (ported from Galaxy 3.2.3 fd_guard.cpp).
// If a future VitaSDK ever changes the descriptor struct offsets, _lseek_r safely falls back to __real__lseek_r.
static void RunLseekLayoutSelfTest(struct _reent* callerReent) {
    static const char* const kProbePaths[] = {
        "app0:eboot.bin",
        "ux0:data/melee-hd/melee-hd.log",
    };
    int fd = -1;
    const char* usedPath = nullptr;
    for (const char* path : kProbePaths) {
        fd = open(path, O_RDONLY);
        if (fd >= 0) {
            usedPath = path;
            break;
        }
    }
    if (fd < 0) {
        __atomic_store_n(&sLseekSelfTestState, 3, __ATOMIC_RELEASE);
        return;
    }
    bool ok = false;
    void* descriptor = __vita_fd_grab(fd);
    if (descriptor) {
        const unsigned char* raw = static_cast<const unsigned char*>(descriptor);
        SceUID uid = -1;
        memcpy(&uid, raw, sizeof(uid));
        const bool isFile = (raw[4] == 0u);
        const long posCur = isFile ? sceIoLseek32(uid, 0, SEEK_CUR) : -1;
        const long posEnd = isFile ? sceIoLseek32(uid, 0, SEEK_END) : -1;
        const long pos4 = (isFile && posEnd >= 4) ? sceIoLseek32(uid, 4, SEEK_SET) : 4;
        __vita_fd_drop(descriptor);
#ifdef _REENT
        struct _reent* r = _REENT;
        (void) callerReent;
#else
        struct _reent* r = callerReent;
#endif
        const off_t realEnd = __real__lseek_r(r, fd, 0, SEEK_END);
        ok = isFile && posCur == 0 && posEnd >= 0 && pos4 == 4 && realEnd == static_cast<off_t>(posEnd);
    }
    close(fd);
    if (!ok) {
        __atomic_store_n(&sLseekSelfTestState, 3, __ATOMIC_RELEASE);
        sceClibPrintf("[stdio] lseek newlib descriptor layout self-test FAILED on %s; falling back to __real__lseek_r\n",
                      usedPath ? usedPath : "probe");
    } else {
        __atomic_store_n(&sLseekSelfTestState, 2, __ATOMIC_RELEASE);
    }
}

off_t __wrap__lseek_r(struct _reent* reent, int fd, off_t offset, int whence) {
    int st = __atomic_load_n(&sLseekSelfTestState, __ATOMIC_ACQUIRE);
    if (__builtin_expect(st == 0, 0)) {
        int zero = 0;
        if (__atomic_compare_exchange_n(&sLseekSelfTestState, &zero, 1, false, __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            RunLseekLayoutSelfTest(reent);
        }
        st = __atomic_load_n(&sLseekSelfTestState, __ATOMIC_ACQUIRE);
    }
    void* descriptor = (fd >= 0) ? __vita_fd_grab(fd) : nullptr;
    if (!descriptor) {
        if (__atomic_fetch_add(&sBadSeeks, 1, __ATOMIC_RELAXED) < 3) sceClibPrintf("[stdio] seek on file handle %d, which is not open: refused (EBADF)\n", fd);
        if (reent) reent->_errno = EBADF;
        else errno = EBADF;
        return static_cast<off_t>(-1);
    }
    if (__builtin_expect(st != 2, 0)) {
        __vita_fd_drop(descriptor);
        return __real__lseek_r(reent, fd, offset, whence);
    }
    // VitaSDK's newlib _lseek_r reads the SceUID at offset 0 of the record and the 1-byte descriptor type
    // (short enum, ldrb r3, [r0, #4]) at offset 4; bytes 5..7 are padding and must not be read.
    // One grabbed reference is kept across sceIoLseek32, so a close / reopen of the same number on another thread
    // cannot slip in between a drop and a second grab.
    static_assert(sizeof(SceUID) == 4 && sizeof(off_t) == sizeof(long), "newlib descriptor layout");
    const unsigned char* raw = static_cast<const unsigned char*>(descriptor);
    SceUID uid;
    memcpy(&uid, raw, sizeof(uid));
    const bool file = (raw[4] == 0u);
    const long result = file ? sceIoLseek32(uid, offset, whence) : -1;
    __vita_fd_drop(descriptor);
    if (result >= 0) return static_cast<off_t>(result);
    const int code = file ? __vita_sce_errno_to_errno(static_cast<int>(result), 0) : EBADF;
    if (reent) reent->_errno = code ? code : EBADF;
    else errno = code ? code : EBADF;
    return static_cast<off_t>(-1);
}

FILE* __real_fopen(const char* path, const char* mode);
FILE* __wrap_fopen(const char* path, const char* mode) {
    Hold hold;
    return __real_fopen(path, mode);
}

FILE* __real_freopen(const char* path, const char* mode, FILE* stream);
FILE* __wrap_freopen(const char* path, const char* mode, FILE* stream) {
    Hold hold;
    return __real_freopen(path, mode, stream);
}

FILE* __real_fdopen(int fd, const char* mode);
FILE* __wrap_fdopen(int fd, const char* mode) {
    Hold hold;
    return __real_fdopen(fd, mode);
}

FILE* __real_tmpfile(void);
FILE* __wrap_tmpfile(void) {
    Hold hold;
    return __real_tmpfile();
}

int __real_fclose(FILE* stream);
int __wrap_fclose(FILE* stream) {
    Hold hold;
    return __real_fclose(stream);
}

int __real_remove(const char* path);
int __wrap_remove(const char* path) {
    if (__real_remove(path) == 0) return 0;
    const int saved = errno;
    struct stat st{};
    if (path && stat(path, &st) == 0 && S_ISDIR(st.st_mode)) {
        if (rmdir(path) == 0) return 0;
        errno = EISDIR;
        return -1;
    }
    errno = saved;
    return -1;
}

int __real_pthread_create(pthread_t* thread, const pthread_attr_t* attr,
                          void* (*start_routine)(void*), void* arg);
int __wrap_pthread_create(pthread_t* thread, const pthread_attr_t* attr,
                          void* (*start_routine)(void*), void* arg) {
    bool needOverride = (attr == nullptr);
    size_t stackSz = 0u;
    if (attr != nullptr) {
        void* customAddr = nullptr;
        bool hasCustomStack = false;
        if (pthread_attr_getstack(attr, &customAddr, &stackSz) == 0 && customAddr != nullptr) {
            hasCustomStack = true;
        }
        if (!hasCustomStack) {
            if (pthread_attr_getstacksize(attr, &stackSz) != 0 || stackSz < kMinPthreadStackBytes) {
                needOverride = true;
            }
        }
    }
    int rc = 0;
    size_t logStack = kMinPthreadStackBytes;
    if (!needOverride) {
        if (stackSz != 0u) logStack = stackSz;
        rc = __real_pthread_create(thread, attr, start_routine, arg);
    } else {
        pthread_attr_t localAttr;
        if (pthread_attr_init(&localAttr) != 0) {
            if (attr != nullptr && pthread_attr_getstacksize(attr, &stackSz) == 0 && stackSz != 0u) {
                logStack = stackSz;
            }
            rc = __real_pthread_create(thread, attr, start_routine, arg);
        } else {
            if (attr != nullptr) {
                CopyPthreadAttr(attr, &localAttr);
            }
            pthread_attr_setstacksize(&localAttr, kMinPthreadStackBytes);
            rc = __real_pthread_create(thread, &localAttr, start_routine, arg);
            pthread_attr_destroy(&localAttr);
        }
    }
    if (rc != 0) {
        SceKernelFreeMemorySizeInfo fm{};
        fm.size = sizeof(fm);
        const int krc = sceKernelGetFreeMemorySize(&fm);
        const unsigned userKib = krc >= 0 ? static_cast<unsigned>(fm.size_user >> 10) : 0u;
        const unsigned cdramKib = krc >= 0 ? static_cast<unsigned>(fm.size_cdram >> 10) : 0u;
        if (melee_vita_log_err) {
            melee_vita_log_err("[pthread] create failed r=%d stack=%u kfree(rc=%d u=%uKiB c=%uKiB)",
                               rc, static_cast<unsigned>(logStack), krc, userKib, cdramKib);
        } else {
            sceClibPrintf("[pthread] create failed r=%d stack=%u kfree(rc=%d u=%uKiB c=%uKiB)\n",
                          rc, static_cast<unsigned>(logStack), krc, userKib, cdramKib);
        }
    }
    return rc;
}

// Direct blocking wait for pthread-embedded semaphores (ported from psp-universal vita_runtime_fixes.cpp):
// eliminates VitaSDK pthread-embedded's 0.5-10 ms cancel polling loop.
int __wrap_pte_osSemaphoreCancellablePend(SceUID semaphore, unsigned int* timeoutMs) {
    int result;
    if (timeoutMs) {
        SceUInt us = *timeoutMs > 4000000u ? 4000000000u : *timeoutMs * 1000u;
        result = sceKernelWaitSema(semaphore, 1, &us);
    } else {
        result = sceKernelWaitSema(semaphore, 1, nullptr);
    }
    if (result >= 0) return 0;
    return result == static_cast<int>(0x80028005) ? 3 : 2;  // SCE_KERNEL_ERROR_WAIT_TIMEOUT -> PTE_OS_TIMEOUT (3)
}

}  // extern "C"
