// SPDX-License-Identifier: GPL-3.0-or-later
// Profile recording on the console for Clang PGO (TC_VGX_PGO=gen, compiled with -DMELEE_VGX_PGO_GEN=1).
// Adapted from Galaxy 3.1.2 (vita/pgo/vita_pgo.cpp): vgx + glue units are compiled with -fprofile-generate;
// this file writes their counters to the memory card as a raw clang profile (vita_pgo_core.c) while the game keeps running:
//   * a helper thread at the lowest user priority, every GXV_PGO_DUMP_S seconds (config.txt; default 120; 0 = no timer),
//     and at once when the marker file ux0:data/melee-hd/pgo.dump exists;
//   * at exit (port_pgo_at_exit, from exit_trace.c's sceKernelExitProcess / exit / abort wraps), on the calling thread.
// Files (written under a temporary name and renamed atomically):
//   ux0:data/melee-hd/pgo/default-<n>.profraw   snapshots of this run (last three kept)
//   ux0:data/melee-hd/pgo.profraw               newest snapshot, flat for quick FTP pull
//   ux0:data/melee-hd/pgo/last.txt              summary of the newest dump
#ifdef MELEE_VGX_PGO_GEN

#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" {
#include "vita_log.h"
#include "vita_paths.h"
}
#include "vita_pgo_core.h"

#define PGO_DIR MELEE_HD_ROOT "/pgo"
#define PGO_FLAT MELEE_HD_ROOT "/pgo.profraw"
#define PGO_MARKER MELEE_HD_ROOT "/pgo.dump"

namespace {
SceKernelLwMutexWork g_dumpMtx;
std::atomic<int> g_dumpMtxState{0}; // 0=uninit, 1=initing, 2=ready, -1=spin fallback
std::atomic<int> g_dumpSpin{0};
struct DumpLockGuard {
    DumpLockGuard() {
        int st = g_dumpMtxState.load(std::memory_order_acquire);
        if (st == 0) {
            int expected = 0;
            if (g_dumpMtxState.compare_exchange_strong(expected, 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
                const int rc = sceKernelCreateLwMutex(&g_dumpMtx, "melee_pgo_dump", SCE_KERNEL_ATTR_THREAD_PRIO, 0, nullptr);
                g_dumpMtxState.store(rc >= 0 ? 2 : -1, std::memory_order_release);
            }
        }
        while (g_dumpMtxState.load(std::memory_order_acquire) == 1) sceKernelDelayThread(100);
        if (g_dumpMtxState.load(std::memory_order_acquire) == 2) {
            (void)sceKernelLockLwMutex(&g_dumpMtx, 1, nullptr);
            return;
        }
        while (g_dumpSpin.exchange(1, std::memory_order_acquire) != 0) sceKernelDelayThread(100);
    }
    ~DumpLockGuard() {
        if (g_dumpMtxState.load(std::memory_order_acquire) == 2) {
            (void)sceKernelUnlockLwMutex(&g_dumpMtx, 1);
            return;
        }
        g_dumpSpin.store(0, std::memory_order_release);
    }
};
std::atomic<int> g_started{0};
std::atomic<int> g_seq{0};
std::atomic<int> g_exitDone{0};

struct Sink {
    SceUID fd;
};

int FileSink(void* ctx, const void* data, size_t size) {
    const SceUID fd = static_cast<Sink*>(ctx)->fd;
    const char* p = static_cast<const char*>(data);
    while (size) {
        const size_t n = size > (256u << 10) ? (256u << 10) : size;
        const int w = sceIoWrite(fd, p, n);
        if (w <= 0) return 1;
        p += w;
        size -= static_cast<size_t>(w);
    }
    return 0;
}

bool ReplaceFile(const char* from, const char* to) {
    sceIoRemove(to);
    return sceIoRename(from, to) >= 0;
}

bool CopyFile(const char* from, const char* to) {
    const SceUID in = sceIoOpen(from, SCE_O_RDONLY, 0);
    if (in < 0) return false;
    const SceUID out = sceIoOpen(to, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (out < 0) { sceIoClose(in); return false; }
    static char buf[128 << 10];
    bool ok = true;
    for (;;) {
        const int n = sceIoRead(in, buf, sizeof buf);
        if (n < 0) { ok = false; break; }
        if (n == 0) break;
        if (sceIoWrite(out, buf, static_cast<SceSize>(n)) != n) { ok = false; break; }
    }
    sceIoClose(in);
    sceIoClose(out);
    return ok;
}

void CleanOld() {
    const SceUID d = sceIoDopen(PGO_DIR);
    if (d >= 0) {
        SceIoDirent e;
        for (;;) {
            std::memset(&e, 0, sizeof e);
            if (sceIoDread(d, &e) <= 0) break;
            if (!std::strncmp(e.d_name, "default-", 8)) {
                char path[300];
                std::snprintf(path, sizeof path, PGO_DIR "/%s", e.d_name);
                sceIoRemove(path);
            }
        }
        sceIoDclose(d);
    }
    sceIoRemove(PGO_FLAT);
}

void Note(const char* text) {
    const SceUID fd = sceIoOpen(PGO_DIR "/last.txt", SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (fd < 0) return;
    sceIoWrite(fd, text, static_cast<SceSize>(std::strlen(text)));
    sceIoClose(fd);
}

bool Dump(const char* why) {
    DumpLockGuard lock;
    const uint64_t t0 = sceKernelGetProcessTimeWide();
    const int n = ++g_seq;
    char tmp[128], path[128], line[256];
    std::snprintf(tmp, sizeof tmp, PGO_DIR "/default-%d.profraw.tmp", n);
    std::snprintf(path, sizeof path, PGO_DIR "/default-%d.profraw", n);
    const SceUID fd = sceIoOpen(tmp, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0777);
    if (fd < 0) {
        melee_vita_log_info("[pgo-vgx] cannot create %s (0x%08X)", tmp, static_cast<unsigned>(fd));
        return false;
    }
    Sink s{fd};
    const int rc = vita_pgo_write(FileSink, &s);
    sceIoClose(fd);
    if (rc) {
        sceIoRemove(tmp);
        melee_vita_log_info("[pgo-vgx] writing %s failed (card full?)", tmp);
        return false;
    }
    bool ok = ReplaceFile(tmp, path);
    char flatTmp[] = PGO_FLAT ".tmp";
    ok = ok && CopyFile(path, flatTmp) && ReplaceFile(flatTmp, PGO_FLAT);
    if (n > 3) {
        char old[128];
        std::snprintf(old, sizeof old, PGO_DIR "/default-%d.profraw", n - 3);
        sceIoRemove(old);
    }
    const unsigned ms = static_cast<unsigned>((sceKernelGetProcessTimeWide() - t0) / 1000);
    std::snprintf(line, sizeof line, "[pgo-vgx] dump %d (%s): %u functions, %u counters, %u bytes, %u ms, process time %u s%s", n, why,
                  static_cast<unsigned>(vita_pgo_num_functions()), static_cast<unsigned>(vita_pgo_num_counters()),
                  static_cast<unsigned>(vita_pgo_size()), ms, static_cast<unsigned>(sceKernelGetProcessTimeWide() / 1000000), ok ? "" : " (FAILED to place)");
    melee_vita_log_info("%s", line);
    Note(line);
    return ok;
}

int DumpThread(SceSize, void*) {
    const char* e = std::getenv("GXV_PGO_DUMP_S");
    const long period = e && *e ? std::atol(e) : 120;
    uint64_t next = sceKernelGetProcessTimeWide() + static_cast<uint64_t>(period > 0 ? period : 0) * 1000000ull;
    for (;;) {
        sceKernelDelayThread(1000 * 1000);
        if (g_exitDone.load(std::memory_order_relaxed)) break;
        SceIoStat st;
        const bool marker = sceIoGetstat(PGO_MARKER, &st) >= 0;
        if (marker) sceIoRemove(PGO_MARKER);
        const bool due = period > 0 && sceKernelGetProcessTimeWide() >= next;
        if (marker || due) {
            Dump(marker ? "marker" : "timer");
            next = sceKernelGetProcessTimeWide() + static_cast<uint64_t>(period > 0 ? period : 0) * 1000000ull;
        }
    }
    return sceKernelExitDeleteThread(0);
}
}  // namespace

extern "C" void port_pgo_start(void) {
    if (g_started.exchange(1)) return;
    sceIoMkdir(MELEE_HD_ROOT, 0777);
    sceIoMkdir(PGO_DIR, 0777);
    CleanOld();
    const char* e = std::getenv("GXV_PGO_DUMP_S");
    melee_vita_log_info("[pgo-vgx] INSTRUMENTED build (-fprofile-generate): %u functions, %u counters, %u bytes; dump every %s s, marker " PGO_MARKER
                        ", at exit -> " PGO_FLAT,
                        static_cast<unsigned>(vita_pgo_num_functions()), static_cast<unsigned>(vita_pgo_num_counters()), static_cast<unsigned>(vita_pgo_size()),
                        e && *e ? e : "120");
    const SceUID t = sceKernelCreateThread("melee_pgodump", DumpThread, 191, 0x10000, 0, 0, nullptr);
    if (t < 0 || sceKernelStartThread(t, 0, nullptr) < 0) {
        if (t >= 0) sceKernelDeleteThread(t);
        melee_vita_log_info("[pgo-vgx] cannot start dump thread (0x%08X): only exit dump will be written", static_cast<unsigned>(t));
    }
}

extern "C" void port_pgo_at_exit(const char* why) {
    if (!g_started.load() || g_exitDone.exchange(1)) return;
    Dump(why ? why : "exit");
    melee_vita_log_flush();
}

#endif  // MELEE_VGX_PGO_GEN
