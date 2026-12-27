// SPDX-License-Identifier: GPL-3.0-or-later
// Scripted stand-in for the kernel calls vita_cores.cpp makes, so the role table and the fourth-core probe run on a PC.
// A thread's "cpu" is the highest core of its affinity mask.  The run time a thread reads about itself is the monotonic clock (every scripted
// core is a free one): with the host's real CPU time, the probe's share depended on how busy the PC was and the suite failed on a loaded runner.
#include "host_kernel.h"

#include <chrono>
#include <ctime>
#include <map>
#include <mutex>
#include <pthread.h>
#include <thread>
#include <unistd.h>

namespace {
struct KThread {
    SceKernelThreadEntry entry = nullptr;
    int mask = 0;
    pthread_t th{};
    bool started = false, done = false, stalled = false;
    clockid_t cpuclock = 0;
    unsigned long long cpuUs = 0;
    unsigned char arg[16];
    SceSize argLen = 0;
};
std::mutex gMu;
std::map<int, KThread*> gThreads;
int gNextId = 2;
HostCore3Mode gMode = HK_CORE3_OK;
thread_local int tId = 1;   // the main thread is thread 1
KThread gMain;

KThread* Find(int id) {
    std::lock_guard<std::mutex> l(gMu);
    if (id == 1) return &gMain;
    auto it = gThreads.find(id);
    return it == gThreads.end() ? nullptr : it->second;
}
int Cpu(const KThread* t) {
    for (int core = 3; core >= 0; --core)
        if (t->mask & (0x10000 << core)) return core;
    return 0;
}
void* Trampoline(void* p) {
    KThread* t = static_cast<KThread*>(p);
    {
        std::lock_guard<std::mutex> l(gMu);
        for (auto& kv : gThreads) if (kv.second == t) tId = kv.first;
    }
    t->entry(t->argLen, t->arg);
    t->done = true;
    return nullptr;
}
}  // namespace

extern "C" {
void host_kernel_set_core3(HostCore3Mode mode) { gMode = mode; gMain.mask = 0x10000; }

uint64_t sceKernelGetProcessTimeWide(void) {
    return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count();
}
uint32_t sceKernelGetProcessTimeLow(void) { return static_cast<uint32_t>(sceKernelGetProcessTimeWide()); }
int sceKernelDelayThread(SceUInt us) { usleep(us); return 0; }
SceUID sceKernelGetThreadId(void) { return tId; }
int sceKernelGetCpuId(void) {
    KThread* t = Find(tId);
    if (gMode == HK_CORE3_THREAD_SHARES_CORE0 && t && (t->mask & 0x80000)) return 0;   // the kernel "accepted" the mask but ran it on core 0
    return t ? Cpu(t) : 0;
}
SceUID sceKernelCreateThread(const char*, SceKernelThreadEntry e, int, SceSize, SceUInt, int cpu, const void*) {
    if ((cpu & 0x80000) && gMode == HK_CORE3_REFUSED) return static_cast<int>(0x80020000);
    KThread* t = new KThread();
    t->entry = e;
    t->mask = cpu ? cpu : 0x70000;
    std::lock_guard<std::mutex> l(gMu);
    gThreads[gNextId] = t;
    return gNextId++;
}
int sceKernelChangeThreadCpuAffinityMask(SceUID id, int mask) {
    KThread* t = Find(id);
    if (!t) return -1;
    if ((mask & 0x80000) && gMode == HK_CORE3_REFUSED) return static_cast<int>(0x80020000);
    t->mask = mask;
    return 0;
}
int sceKernelGetThreadCpuAffinityMask(SceUID id) {
    KThread* t = Find(id);
    if (!t) return -1;
    if (gMode == HK_CORE3_READBACK_DROPS) return t->mask & ~0x80000;
    return t->mask;
}
int sceKernelStartThread(SceUID id, SceSize len, void* arg) {
    KThread* t = Find(id);
    if (!t || t->started) return -1;
    t->argLen = len > sizeof(t->arg) ? sizeof(t->arg) : len;
    if (arg) __builtin_memcpy(t->arg, arg, t->argLen);
    t->started = true;
    if (gMode == HK_CORE3_STALLED && (t->mask & 0x80000)) {
        t->stalled = true;
        return 0;
    }
    pthread_create(&t->th, nullptr, Trampoline, t);
    pthread_getcpuclockid(t->th, &t->cpuclock);
    return 0;
}
int sceKernelWaitThreadEnd(SceUID id, int*, SceUInt* timeout) {
    KThread* t = Find(id);
    if (!t) return -1;
    if (t->stalled) {
        usleep(1000);
        return static_cast<int>(0x80020005);
    }
    const unsigned long long limit = timeout ? *timeout : 5000000u;
    const unsigned long long t0 = sceKernelGetProcessTimeWide();
    while (t->started && !t->done) {
        if (sceKernelGetProcessTimeWide() - t0 > limit) return static_cast<int>(0x80020005);
        usleep(200);
    }
    return 0;
}
int sceKernelDeleteThread(SceUID id) {
    KThread* t = nullptr;
    { std::lock_guard<std::mutex> l(gMu); auto it = gThreads.find(id); if (it != gThreads.end()) { t = it->second; gThreads.erase(it); } }
    if (t) { if (t->started && !t->stalled) pthread_join(t->th, nullptr); delete t; }
    return 0;
}
int sceKernelGetThreadInfo(SceUID id, SceKernelThreadInfo* info) {
    KThread* t = Find(id);
    if (!t || !info) return -1;
    timespec ts{};
    if (id == tId) clock_gettime(CLOCK_MONOTONIC, &ts);
    else if (t->started && !t->done) clock_gettime(t->cpuclock, &ts);
    info->runClocks = static_cast<SceUInt64>(ts.tv_sec) * 1000000ull + ts.tv_nsec / 1000;
    info->currentCpuAffinityMask = t->mask;
    return 0;
}
}
