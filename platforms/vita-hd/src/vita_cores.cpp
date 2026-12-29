// SPDX-License-Identifier: Unlicense (probe code adapted from Galaxy Vita 3.1.2 vita/runtime/memory.cpp) / GPL-3.0-or-later (Melee roles)
// Thread placement table for Melee HD; see vita_cores.h and docs/CORES.md.
#include "vita_cores.h"
#include "vita_options.h"
#include "vita_fpu.h"
extern "C" {
#include "vita_log.h"
}

#include <port/core_layout.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#ifdef __vita__
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <exception>
#else
#include "host_kernel.h"   // tests/stubs: a scripted kernel so the table and the probe run on a PC
#endif

namespace {

using namespace port::cores;

struct RoleInfo {
    const char* name;
    int prioOffset;     // 0x10000100 + this; lower = more urgent (melee-Vita used -20 for audio out, -12 for the mixer, -10 for the movie reader)
};

constexpr RoleInfo kRoles[MELEE_ROLE_COUNT] = {
    {"game", 0},          {"vgx-front", 0},     {"vgx-back", 0},      {"vgx-finish", 0},
    {"audio-mix", -12},   {"audio-out", -20},   {"dvd", -4},          {"movie-read", -10},
    {"movie-decode", 8},  {"clock", -30},       {"helper", 10},       {"skin", -2},
    {"vgx-fe2", 12},
};

Switches gSwitches;
std::atomic<int> gSwitchesInit{0};   // 0 uninitialized, 1 initializing, 2 ready
bool gCore3Dvd = false;     // config core3_dvd=1: the disc reader may ask for the system core (Galaxy shipped this OFF, see core_layout.h GXV_CORE3_DISC)
bool gCore3Skin = false;    // config core3_skin=1: the skin worker may ask for the system core (default off: unmeasured on hardware, see docs/CORES.md)
bool gCore3Thp = true;      // config core3_thp=0 turns the movie decoders' use off
bool gCore3Fe2 = true;      // config fe2_core=3 (the default): GXV_FE_TWOCORE's second worker asks for the system core; fe2_core=1|2 puts it on that user core instead
bool gCore3AudioMix = false;    // config core3_audio_mix=1: the AX mixer may ask for the system core.  Default off (14 Dec): the mixer holds the game's interrupt lock for the AX callback, a snapshot and a write-back, and the OS may keep a thread on the system core for 10+ ms (lockmax 11-13 ms in the build 23 logs); Galaxy's default is the output thread only for the same reason
int gAudioMixCore = -1;        // config audio_mix_core=0|1|2: pin audio-mix to a specific user core (default -1 = shared helper mask 0x60000)
bool gThreeCore = false;   // melee_cores_init: no fourth core in use (core3=0, GXV_STOCK_SIM, or the probe failed)
bool gCore0Alone = true;    // the game thread keeps core 0 to itself (Galaxy GXV_CORE0_ALONE; default ON here, there default off)
std::atomic<int> gProven{-1};
std::atomic<int> gLock{0};
// Single-atomic post-resume reprobe state machine (Galaxy memory.cpp):
// 0 = idle, 1 = worker running, 2 = worker running + rerun requested.
std::atomic<int> gReprobeState{0};
std::atomic<int> gConsecutiveReprobeFailures{0};

struct Core3Pin { SceUID tid; int fallback; };
Core3Pin gCore3Pins[16];
std::atomic<int> gCore3PinLock{0};

void NoteCore3Pin(int fallback) {
    const SceUID tid = sceKernelGetThreadId();
    while (gCore3PinLock.exchange(1, std::memory_order_acquire) != 0) sceKernelDelayThread(100);
    int slotFree = -1;
    bool known = false;
    for (int i = 0; i < 16; ++i) {
        if (gCore3Pins[i].tid == tid) { gCore3Pins[i].fallback = fallback; known = true; break; }
        if (!gCore3Pins[i].tid && slotFree < 0) slotFree = i;
    }
    if (!known && slotFree < 0) {
        /* Prune finished/dead thread IDs so stale movie/worker TIDs never block rescue (D60/D69). */
        for (int i = 0; i < 16; ++i) {
            SceKernelThreadInfo info{};
            info.size = sizeof(info);
            if (sceKernelGetThreadInfo(gCore3Pins[i].tid, &info) < 0) {
                gCore3Pins[i].tid = 0;
                gCore3Pins[i].fallback = 0;
                if (slotFree < 0) slotFree = i;
            }
        }
    }
    if (!known && slotFree >= 0) gCore3Pins[slotFree] = {tid, fallback};
    gCore3PinLock.store(0, std::memory_order_release);
}

int MoveCore3PinsOff() {
    int moved = 0;
    while (gCore3PinLock.exchange(1, std::memory_order_acquire) != 0) sceKernelDelayThread(100);
    for (int i = 0; i < 16; ++i) {
        if (!gCore3Pins[i].tid) continue;
        const int fb = gCore3Pins[i].fallback ? gCore3Pins[i].fallback : (kUser1 | kUser2);
        if (sceKernelChangeThreadCpuAffinityMask(gCore3Pins[i].tid, fb) >= 0) ++moved;
        gCore3Pins[i].tid = 0;
    }
    gCore3PinLock.store(0, std::memory_order_release);
    return moved;
}

const char* CfgGet(const char* key) { return melee_cfg_get(key); }

void ReadSwitchesOnce() {
    if (gSwitchesInit.load(std::memory_order_acquire) == 2) return;
    int expected = 0;
    if (!gSwitchesInit.compare_exchange_strong(expected, 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
        while (gSwitchesInit.load(std::memory_order_acquire) != 2) sceKernelDelayThread(100);
        return;
    }
    gSwitches = ReadSwitches(CfgGet);
    // Melee defaults differ from Galaxy's where the work differs: audio mixer AND output may use core 3 (Galaxy: output only, mixer with
    // GXV_CORE3=1), movie decoders yes.  GXV_CORE3=0 (or core3=0) still turns every use off.
    const char* all = CfgGet("GXV_CORE3");
    if (!all) all = CfgGet("core3");
    // GXV_STOCK_SIM=1 (clocks.c asks for 444 MHz) also takes the fourth core away: a stock console without a core-3 plugin runs on cores 0-2 only,
    // and a "stock" measurement with core 3 in use is optimistic (Galaxy 3.2 audit B2/HW-1).
    const bool stockSim = melee_cfg_int("GXV_STOCK_SIM", 0) != 0;
    const bool off = stockSim || (all && *all == '0');
    if (!off) {
        if (!CfgGet("GXV_CORE3_AUDIO")) gSwitches.core3Audio = 1;
        gCore3Thp = melee_cfg_int("core3_thp", 1) != 0;
        gCore3Dvd = melee_cfg_int("core3_dvd", 0) == 1;
        // Run vgx-finish on Core 3 by default (core3_split=1; proven win alongside core3_skin=1 + audio-out);
        // still overridable via core3_split=0 in config.txt.
        gCore3Skin = melee_cfg_int("core3_skin", 1) == 1;
        gCore3Fe2 = melee_cfg_int("fe2_core", 3) == 3;
        gCore3AudioMix = melee_cfg_int("core3_audio_mix", 0) == 1;
        gSwitches.core3Split = melee_cfg_int("core3_split", 1) == 1;
    } else {
        gSwitches.core3Audio = 0; gSwitches.core3Split = false; gSwitches.core3Io = false;
        gCore3Thp = false; gCore3Dvd = false; gCore3Skin = false; gCore3Fe2 = false; gCore3AudioMix = false;
    }
    gCore0Alone = melee_cfg_int("core0_alone", 1) != 0;
    gSwitches.core0Alone = gCore0Alone;
    gAudioMixCore = melee_cfg_int("audio_mix_core", -1);
    if (gAudioMixCore < 0 || gAudioMixCore > 2) gAudioMixCore = -1;
    gSwitchesInit.store(2, std::memory_order_release);
}

bool RoleWantsCore3(MeleeRole role) {
    ReadSwitchesOnce();
    switch (role) {
    case MELEE_ROLE_AUDIO_MIX: return gAudioMixCore < 0 && gSwitches.core3Audio == 1 && gCore3AudioMix;
    case MELEE_ROLE_AUDIO_OUT: return gSwitches.core3Audio == 1 || gSwitches.core3Audio == 2;
    case MELEE_ROLE_MOVIE_DECODE: return gCore3Thp;
    case MELEE_ROLE_DVD: return gCore3Dvd;
    case MELEE_ROLE_SKIN: return gCore3Skin;
    case MELEE_ROLE_VGX_FINISH: return gSwitches.core3Split;
    case MELEE_ROLE_VGX_FE2: return gCore3Fe2;
    default: return false;
    }
}

// ---- the fourth core's proof: Galaxy's ProofApi, one slot ring so a late probe thread never writes into the next attempt's slot
struct ProofSlot {
    std::atomic<int> inUse{0}, done{0}, abort{0};
    int cpu = -1, mask = 0;
    unsigned long long wallUs = 0, cpuUs = 0;
};
constexpr unsigned kRing = 8u;
static_assert(kRing >= kBootProofTries, "one slot per attempt");
ProofSlot gRing[kRing];
unsigned gRingNext = 0;

bool ThreadCpuUs(unsigned long long& out) {
    SceKernelThreadInfo info{};
    info.size = sizeof(info);
    if (sceKernelGetThreadInfo(sceKernelGetThreadId(), &info) < 0) return false;
    out = static_cast<unsigned long long>(info.runClocks);
    return true;
}
struct ProofClock {
    bool Read(unsigned long long& r) { return ThreadCpuUs(r); }
    unsigned long long Wall() { return sceKernelGetProcessTimeWide(); }
    bool Yield() { return sceKernelDelayThread(50) >= 0; }
};
int ProofMain(SceSize args, void* argp) {
    if (args < sizeof(ProofSlot*) || !argp) return 0;
    ProofSlot* slot = *static_cast<ProofSlot* const*>(argp);
    if (!slot) return 0;
    const int first = sceKernelGetCpuId();
    const int mask = sceKernelGetThreadCpuAffinityMask(sceKernelGetThreadId());
    unsigned long long cpu0 = 0, cpuUs = 0, wallUs = 0;
    const bool sampled = ThreadCpuUs(cpu0);
    const unsigned long long wall0 = sceKernelGetProcessTimeWide();
    unsigned long long wall = wall0;
    while (wall - wall0 < kProofSpinUs) {
        if (slot->abort.load(std::memory_order_relaxed)) {
            slot->inUse.store(0, std::memory_order_release);
            return 0;
        }
        wall = sceKernelGetProcessTimeWide();
    }
    ProofClock clock;
    const bool valid = sampled && FinishSample(clock, cpu0, wall0, cpuUs, wallUs);
    const int last = sceKernelGetCpuId();
    slot->mask = mask;
    slot->cpuUs = valid ? cpuUs : 0;
    slot->wallUs = wallUs;
    slot->cpu = first == last ? first : -1;
    slot->done.store(valid ? 1 : 0, std::memory_order_release);
    slot->inUse.store(0, std::memory_order_release);
    return 0;
}
struct ProofApi {
    ProofSlot* slot = nullptr;
    bool started = false;
    bool timedOut = false;
    int Create(int mask) {
        if (started) { slot = nullptr; started = false; }
        timedOut = false;
        if (!slot) {
            for (unsigned i = 0; i < kRing; ++i) {
                const unsigned idx = (gRingNext + i) & (kRing - 1u);
                if (gRing[idx].inUse.load(std::memory_order_acquire) == 0) {
                    slot = &gRing[idx];
                    gRingNext = (idx + 1u) & (kRing - 1u);
                    break;
                }
            }
            if (!slot) return -1;
            slot->done.store(0, std::memory_order_relaxed);
            slot->abort.store(0, std::memory_order_relaxed);
            slot->cpu = -1; slot->mask = 0; slot->wallUs = 0; slot->cpuUs = 0;
        }
        return sceKernelCreateThread("melee_core3_proof", &ProofMain, 0x10000100, 64 * 1024, 0, mask, nullptr);
    }
    int Change(int id, int mask) { return sceKernelChangeThreadCpuAffinityMask(id, mask); }
    int Start(int id) {
        if (!slot) return -1;
        started = true;
        timedOut = false;
        slot->inUse.store(1, std::memory_order_release);
        ProofSlot* p = slot;
        const int rc = sceKernelStartThread(id, sizeof(ProofSlot*), &p);
        if (rc < 0) slot->inUse.store(0, std::memory_order_release);
        return rc;
    }
    int Wait(int id, unsigned timeoutUs) {
        SceUInt timeout = timeoutUs;
        const int rc = sceKernelWaitThreadEnd(id, nullptr, &timeout);
        if (rc < 0) {
            timedOut = true;
            return rc;
        }
        return 0;
    }
    void Delete(int id) {
        if (timedOut) {
            timedOut = false;
            // Do not call sceKernelDeleteThread on a still-running thread (fails with NOT_DORMANT / risks corruption):
            // signal abort, demote priority, move off Core 3 so it can exit, wait a 50 ms grace period, and only
            // delete once confirmed dormant/dead/deleted (Galaxy memory.cpp + Strikers SafeDeleteThreadAfterWait).
            if (slot) slot->abort.store(1, std::memory_order_release);
#ifdef __vita__
            sceKernelChangeThreadPriority(id, 191);
#endif
            sceKernelChangeThreadCpuAffinityMask(id, 0x10000 | 0x20000 | 0x40000);
            SceUInt grace = 50000u;
            if (sceKernelWaitThreadEnd(id, nullptr, &grace) >= 0) {
                sceKernelDeleteThread(id);
                return;
            }
#ifdef __vita__
            SceKernelThreadInfo info{};
            info.size = sizeof(info);
            if (sceKernelGetThreadInfo(id, &info) >= 0 &&
                (info.status & (SCE_THREAD_DORMANT | SCE_THREAD_DEAD | SCE_THREAD_DELETED))) {
                sceKernelDeleteThread(id);
            }
#endif
            return;
        }
        sceKernelDeleteThread(id);
    }
    void Sleep(unsigned us) { sceKernelDelayThread(us); }
    bool Reported() { return slot && slot->done.load(std::memory_order_acquire) != 0; }
    int Cpu() { return slot ? slot->cpu : -1; }
    int Mask() { return slot ? slot->mask : 0; }
    unsigned long long SpinWallUs() { return slot ? slot->wallUs : 0; }
    unsigned long long SpinCpuUs() { return slot ? slot->cpuUs : 0; }
};

struct SelfKernel {
    int Set(int mask) { return sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), mask); }
    int Get() { return sceKernelGetThreadCpuAffinityMask(sceKernelGetThreadId()); }
};

int Prove() {
    int cached = gProven.load(std::memory_order_acquire);
    if (cached >= 0) return cached;
    while (gLock.exchange(1, std::memory_order_acquire) != 0) sceKernelDelayThread(100);
    int proven = gProven.load(std::memory_order_acquire);
    if (proven < 0) {
        ProofApi api;
        int tries = 0;
        unsigned low = 0;
        const Proof r = ProveBootCore(api, tries, low);
        proven = r.proven ? 1 : 0;
        melee_vita_log_boot("[cores] fourth core %s (%s; cpu %d mask 0x%X share %u%% tries %d)", proven ? "available" : "not available",
                     r.why, r.cpu, static_cast<unsigned>(r.mask), r.sharePct, tries);
        gProven.store(proven, std::memory_order_release);
    }
    gLock.store(0, std::memory_order_release);
    return proven;
}

bool AnyRoleWantsCore3() {
    ReadSwitchesOnce();
    for (int r = 0; r < MELEE_ROLE_COUNT; ++r) {
        if (RoleWantsCore3(static_cast<MeleeRole>(r))) return true;
    }
    return false;
}

void RunOneCore3Reprobe() {
    if (!AnyRoleWantsCore3()) {
        while (gLock.exchange(1, std::memory_order_acquire) != 0) sceKernelDelayThread(100);
        gProven.store(0, std::memory_order_release);
        gLock.store(0, std::memory_order_release);
        (void) MoveCore3PinsOff();
        return;
    }

    while (gLock.exchange(1, std::memory_order_acquire) != 0) sceKernelDelayThread(100);
    ProofApi api;
    int tries = 0;
    Proof r = ProveSystemCoreRetry(api, &tries);
    gLock.store(0, std::memory_order_release);

    if (!r.proven && (r.lowShareOnly || r.waitRc < 0)) {
        /* Give wake-up / CapUnlocker contention 500 ms to settle before declaring Core 3 lost. */
        sceKernelDelayThread(500 * 1000);
        while (gLock.exchange(1, std::memory_order_acquire) != 0) sceKernelDelayThread(100);
        ProofApi retryApi;
        tries = 0;
        r = ProveSystemCoreRetry(retryApi, &tries);
        gLock.store(0, std::memory_order_release);
    }

    const int prev = gProven.load(std::memory_order_acquire);
    if (r.proven) {
        gConsecutiveReprobeFailures.store(0, std::memory_order_relaxed);
        gProven.store(1, std::memory_order_release);
        if (prev != 1) {
            melee_vita_log_boot("cores: post-resume fourth core available (mask 0x80000)");
        }
        return;
    }

    const int fails = gConsecutiveReprobeFailures.fetch_add(1, std::memory_order_relaxed) + 1;
    /* Two probe timeouts 500 ms apart (waitRc < 0) mean Core 3 is not scheduling us:
     * move pinned threads off immediately rather than deferring to a second sleep/resume (C79). */
    const bool transient = r.lowShareOnly && r.waitRc >= 0;
    if (transient && fails < 2) {
        melee_vita_log_warn("cores: post-resume fourth core probe transient failure (%s); keeping core 3 for next resume", r.why);
        return;
    }

    gProven.store(0, std::memory_order_release);
    const int moved = MoveCore3PinsOff();
    if (prev != 0 || moved > 0) {
        melee_vita_log_warn("cores: post-resume fourth core unavailable (%s; falling back to helper cores, %d thread(s) moved off core 3)",
                            r.why, moved);
    }
}

int ReprobeThreadMain(SceSize, void*) {
    for (;;) {
        RunOneCore3Reprobe();
        int expected = 1;
        if (gReprobeState.compare_exchange_strong(expected, 0, std::memory_order_acq_rel, std::memory_order_acquire)) {
            break;
        }
        gReprobeState.store(1, std::memory_order_release);
    }
#ifdef __vita__
    return sceKernelExitDeleteThread(0);
#else
    return 0;
#endif
}

// ---- per-role overrides for placement experiments (cores3, 18 Dec): config.txt mask_<role>=0xN / prio_<role>=0xNN, role names as in kRoles with
// '-' written '_' (mask_vgx_finish=0x60000, prio_skin=0x9C).  A mask must name user cores only (0x10000..0x70000); a priority is absolute (0x40..0xBF).
// Read once per role.  Test builds only in practice: release builds read only allowlisted config.txt keys (options.c), so these are unset there.
std::atomic<int> gMaskOv[MELEE_ROLE_COUNT];
std::atomic<int> gPrioOv[MELEE_ROLE_COUNT];
std::atomic<int> gOvRead{0};
int ParseNum(const char* v) {
    if (!v || !*v) return 0;
    char* end = nullptr;
    const long n = std::strtol(v, &end, 0);
    return end && end != v && !*end ? static_cast<int>(n) : 0;
}
void ReadOverridesOnce() {
    if (gOvRead.load(std::memory_order_acquire) == 2) return;
    int expected = 0;
    if (!gOvRead.compare_exchange_strong(expected, 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
        while (gOvRead.load(std::memory_order_acquire) != 2) sceKernelDelayThread(100);
        return;
    }
    for (int r = 0; r < MELEE_ROLE_COUNT; ++r) {
        char key[40], name[24];
        std::snprintf(name, sizeof(name), "%s", kRoles[r].name);
        for (char* c = name; *c; ++c) if (*c == '-') *c = '_';
        std::snprintf(key, sizeof(key), "mask_%s", name);
        const int m = ParseNum(CfgGet(key));
        gMaskOv[r].store((m & ~0x70000) == 0 && m != 0 ? m : 0, std::memory_order_relaxed);
        std::snprintf(key, sizeof(key), "prio_%s", name);
        const int p = ParseNum(CfgGet(key));
        gPrioOv[r].store(p >= 0x40 && p <= 0xBF ? p : 0, std::memory_order_relaxed);
    }
    gOvRead.store(2, std::memory_order_release);
}
int MaskOverride(MeleeRole role) { ReadOverridesOnce(); return role < MELEE_ROLE_COUNT ? gMaskOv[role].load(std::memory_order_relaxed) : 0; }
int PrioOverride(MeleeRole role) { ReadOverridesOnce(); return role < MELEE_ROLE_COUNT ? gPrioOv[role].load(std::memory_order_relaxed) : 0; }

#if defined(__vita__) && !defined(MELEE_VITA_RELEASE)
// ---- MELEE_CORES_PROF (cores3, 18 Dec; test builds only): who uses which core.  =1: every 2 s one "[cores-prof]" block: each thread's CPU (kernel
// runClocks, us) in ms per 1/60 s, with its affinity mask and priority, summed per mask (Galaxy sched24 "cores-5s", vita/runtime/memory.cpp: the process's
// thread UIDs are scanned from 0x40010001).  (=2 once added a spinning lowest-priority thread per user core to read idle time
// (it runs only when nothing else wants the core).  REMOVED: on the console a boot with the spinners never got past melee_cores_init.  Threads made with pthread_create are all called "pthread" by the kernel: a thread that places itself (melee_cores_place_self)
// is listed under its role's name instead.
struct ProfName { std::atomic<SceUID> uid{0}; const char* name = nullptr; };
ProfName gProfNames[40];
std::atomic<int> gProfNameCount{0};
void ProfRegisterSelf(const char* name) {
    const SceUID me = sceKernelGetThreadId();
    const int n = gProfNameCount.load(std::memory_order_acquire);
    for (int i = 0; i < n && i < 40; ++i) if (gProfNames[i].uid.load(std::memory_order_acquire) == me) return;
    const int at = gProfNameCount.fetch_add(1, std::memory_order_acq_rel);
    if (at >= 40) return;
    gProfNames[at].name = name;
    gProfNames[at].uid.store(me, std::memory_order_release);
}
const char* ProfNameOf(SceUID uid, const char* kernelName) {
    const int n = gProfNameCount.load(std::memory_order_acquire);
    for (int i = 0; i < n && i < 40; ++i)
        if (gProfNames[i].uid.load(std::memory_order_acquire) == uid && gProfNames[i].name) return gProfNames[i].name;
    return kernelName;
}
int ProfMain(SceSize, void*) {
    struct Seen { SceUID uid; unsigned long long run; };
    static Seen before[160], after[160];
    int beforeCount = 0;
    unsigned long long lastUs = 0;
    struct Row { char name[28]; unsigned mask; int prio; unsigned long long us; };
    static Row rows[48];
    const SceUID me = sceKernelGetThreadId();
    for (;;) {
        sceKernelDelayThread(2 * 1000 * 1000);
        const unsigned long long nowUs = sceKernelGetProcessTimeWide();
        int afterCount = 0, rowCount = 0, misses = 0;
        unsigned long long byMask[5] = {};   // core 0, 1, 2, 1-2, other
        SceKernelThreadInfo info;
        for (SceUID uid = 0x40010001; uid < 0x40020000 && misses < 500 && afterCount < 160; ++uid) {
            if (sceKernelGetThreadmgrUIDClass(uid) != SCE_KERNEL_TMID_Thread) { ++misses; continue; }
            std::memset(&info, 0, sizeof(info));
            info.size = sizeof(info);
            if (sceKernelGetThreadInfo(uid, &info) != 0) { ++misses; continue; }
            misses = 0;
            const unsigned long long run = static_cast<unsigned long long>(info.runClocks);
            after[afterCount++] = {uid, run};
            unsigned long long was = 0;
            bool known = false;
            for (int i = 0; i < beforeCount; ++i) if (before[i].uid == uid) { was = before[i].run; known = true; break; }
            if (lastUs == 0 || !known || run < was || uid == me) continue;
            const unsigned long long us = run - was;
            const unsigned mask = static_cast<unsigned>(info.currentCpuAffinityMask);
            byMask[mask == 0x10000u ? 0 : mask == 0x20000u ? 1 : mask == 0x40000u ? 2 : mask == 0x60000u ? 3 : 4] += us;
            if (us < 100 || rowCount >= 48) continue;
            Row& r = rows[rowCount++];
            std::snprintf(r.name, sizeof(r.name), "%s", ProfNameOf(uid, info.name));
            r.mask = mask; r.prio = info.currentPriority; r.us = us;
        }
        if (lastUs != 0 && nowUs > lastUs) {
            const double per = (nowUs - lastUs) / (1e6 / 60.0);   // sixtieths in the window
            melee_vita_log_info("[cores-prof] %.2f s, ms per 1/60 s: core0-only %.2f, core1-only %.2f, core2-only %.2f, cores1-2 %.2f, other %.2f; idle c0 0 c1 0 c2 0",
                                (nowUs - lastUs) / 1e6, byMask[0] / 1e3 / per, byMask[1] / 1e3 / per, byMask[2] / 1e3 / per, byMask[3] / 1e3 / per, byMask[4] / 1e3 / per);
            // costliest first, 6 to a line
            for (int k = 0; k < rowCount; ++k) {
                int best = k;
                for (int i = k + 1; i < rowCount; ++i) if (rows[i].us > rows[best].us) best = i;
                const Row t = rows[best]; rows[best] = rows[k]; rows[k] = t;
            }
            char line[480];
            for (int k = 0; k < rowCount; k += 6) {
                int o = std::snprintf(line, sizeof(line), "[cores-prof]  ");
                for (int i = k; i < rowCount && i < k + 6 && o < static_cast<int>(sizeof(line)) - 80; ++i)
                    o += std::snprintf(line + o, sizeof(line) - o, "%s%s 0x%X/0x%X %.2f", i > k ? "; " : "", rows[i].name, rows[i].mask >> 16, rows[i].prio, rows[i].us / 1e3 / per);
                melee_vita_log_info("%s", line);
            }
        }
        std::memcpy(before, after, sizeof(Seen) * static_cast<size_t>(afterCount));
        beforeCount = afterCount;
        lastUs = nowUs;
    }
    return 0;
}
void ProfStart() {
    const int mode = melee_cfg_int("MELEE_CORES_PROF", 0);
    if (mode <= 0) return;
    const SceUID t = sceKernelCreateThread("melee_cores_prof", &ProfMain, 0x10000100 - 20, 64 * 1024, 0, kHelpers, nullptr);
    int rc = t;
    if (t >= 0) {
        rc = sceKernelStartThread(t, 0, nullptr);
        if (rc < 0) sceKernelDeleteThread(t);
    }
    melee_vita_log_boot("[cores-prof] MELEE_CORES_PROF=%d: thread 0x%X rc 0x%X", mode, static_cast<unsigned>(t), static_cast<unsigned>(rc));
}
#else
inline void ProfRegisterSelf(const char*) {}
inline void ProfStart() {}
#endif

int HelpersMaskFor(MeleeRole role) {
    ReadSwitchesOnce();
    // Without the fourth core (or when a part is off) the helper threads share cores 1+2.  The clock-class threads follow ClockMask.
    if (role == MELEE_ROLE_CLOCK) return ClockMask(gSwitches);
    return HelperMask(gSwitches);
}

}  // namespace

extern "C" {

#ifndef MELEE_FPU_FZ_DEFAULT
#define MELEE_FPU_FZ_DEFAULT 1   // FPSCR FZ=1 + DN=1 on by default (verified bit-identical across 11/11 screenshots and 26/26 state hashes; config.txt fpu_fz=0 overrides)
#endif
int melee_fpu_fz = MELEE_FPU_FZ_DEFAULT;   // (inside the extern "C" block above)

void melee_cores_init(void) {
    // Once per process: main() and melee_vita_platform_init() both call it, from the same (game) thread; the second call only repeated the
    // [cores] boot line and (with MELEE_CORES_PROF) started a second profiler thread.
    static std::atomic<int> sDone{0};
    if (sDone.exchange(1, std::memory_order_acq_rel) != 0) return;
    ReadSwitchesOnce();
    ReadOverridesOnce();
    ProfRegisterSelf("game");
    ProfStart();
    // cores3 (18 Dec, console rounds c3r2-c3r4, 498 MHz): the front-end split (GXV_SPLIT, vgx's default on the Vita) is off in BOTH layouts.
    //   Three cores: its finishing thread has to share core 1 with the back end (the bottleneck), and the front end waits for it at every picture's end:
    //   FoD 4P fe 21.4 / be 23.3 ms, 42.8 fps; split off (the front end finishes its own draws on core 2) fe 12.4 / be 14.5 ms, 59.9 fps (worst window 59.0).
    //   Other placements of the finishing thread: core 2 49.6, floating over cores 1-2 at 0xA0 48.7, core 0 43.9 (the game thread starved).
    //   Four cores: the back end is the limit, not the front end, so moving front-end work to core 3 buys nothing there and its hand-over costs:
    //   FoD 4P 59.8 / 59.8 fps (worst 58.0 / 57.5, repeated pictures 10-11/min) split off against 59.4 / 59.4 / 59.7 (worst 55.6-57.5, 15-35/min) on;
    //   FoD 4P + items 56.4 against 51.6.
    // config.txt GXV_SPLIT=1 (or fe_split=1) keeps the split.  The probe runs here so the boot line can name the layout (Galaxy proves the core at
    // boot too); vgx reads GXV_SPLIT later, when the renderer starts.
    const bool wants = AnyRoleWantsCore3();
    gThreeCore = !wants || !Prove();
    const char* splitCfg = CfgGet("GXV_SPLIT");
    if (melee_cfg_int("fe_split", 0) == 0 && !splitCfg) setenv("GXV_SPLIT", "0", 0);
    melee_vita_log_boot("[cores] %s layout (fourth core %s): front-end split %s", gThreeCore ? "three-core" : "four-core",
                        !wants ? "off" : gThreeCore ? "not available" : "proven",
                        splitCfg ? splitCfg : melee_cfg_int("fe_split", 0) ? "vgx default (fe_split=1)" : "off (GXV_SPLIT=0)");
    melee_fpu_fz = melee_cfg_int("fpu_fz", MELEE_FPU_FZ_DEFAULT) != 0;
    melee_fpu_thread_init();   // the calling (game) thread
}

static int CoresMaskTable(MeleeRole role);
int melee_cores_mask(MeleeRole role) {
    const int ov = MaskOverride(role);
    return ov ? ov : CoresMaskTable(role);
}

static int CoresMaskTable(MeleeRole role) {
    ReadSwitchesOnce();
    switch (role) {
    case MELEE_ROLE_GAME: return kUser0;
    case MELEE_ROLE_VGX_FRONT: return kUser2;
    case MELEE_ROLE_VGX_BACK: return kUser1;
    case MELEE_ROLE_VGX_FINISH: {
        // The finishing thread belongs on the BACK END's core (core 1, GXV_SPLIT_CORE's default: it is the core with idle time, and the front end's own core
        // is the one the finisher exists to relieve).  SplitCore maps a request for core 0 (the game's) to core 1 when core 0 is alone and returns the core NUMBER;
        // this used to compare that number with 0 and so put the finisher on the front end's core 2 whenever core 0 was alone.
        const char* req = CfgGet("GXV_SPLIT_CORE");
        const int want = req && *req ? std::atoi(req) : 1;
        if (want == 12) return kHelpers;   // (cores3) GXV_SPLIT_CORE=12: either user core 1 or 2, wherever the scheduler finds room
        int core = SplitCore(gSwitches, want < 0 ? 1 : want > 2 ? 2 : want);
        if (core < 0 || core > 2) core = 1;
        return kUser0 << core;
    }
    case MELEE_ROLE_CLOCK:
        // Keep high-priority clock/power/pad threads off Core 2 (vgx-front at 12.3 ms) onto Core 1 (vgx-back at 11.1 ms with slack) by default;
        // explicit GXV_CLOCK_CORE=1|2 or mask_clock still overrides.
        if (gSwitches.clockCore) return ClockMask(gSwitches);
        return (gSwitches.helperCores || gSwitches.core0Alone) ? kUser1 : 0;
    case MELEE_ROLE_AUDIO_MIX:
        // The mixer (prio -12, 2-3 ms a picture with four fighters and items) preempts whatever shares its core.
        // On 4-core, Core 1 (vgx-back) has slack on most stages while skin/dprep/audio-out run on Core 3.
        // On 3-core, draw-heavy stages like FoD 4P saturate Core 1 (~15.3 ms BE), while Core 2 (vgx-front) has
        // more headroom (~11-12 ms); pinning audio-mix to Core 2 on 3-core prevents Core 1 from tipping over 16.6 ms.
        // audio_mix_core=0|1|2 (test builds) and GXV_HELPER_CORE still override.
        if (gAudioMixCore >= 0) return kUser0 << gAudioMixCore;
        if (gSwitches.helperCore) return HelpersMaskFor(role);
        return (gSwitches.helperCores || gSwitches.core0Alone) ? (melee_cores_fourth_available() ? kUser1 : kUser2) : 0;
    case MELEE_ROLE_DVD:
    case MELEE_ROLE_HELPER:
        // Keep DVD/helper (pad_latch -50, fps_auto -30, GC, log) off Core 2 (vgx-front) onto Core 1 (vgx-back) by default;
        // explicit GXV_HELPER_CORE=1|2 or mask_<role> still overrides.
        if (gSwitches.helperCore) return HelpersMaskFor(role);
        return (gSwitches.helperCores || gSwitches.core0Alone) ? kUser1 : 0;
#ifdef MELEE_HD_BACKEND_GXM
    case MELEE_ROLE_SKIN:
        // On 4-core, skin/dprep uses Core 3 via place_self; on 3-core (or if Core 3 is lost on resume),
        // float across Cores 1+2 (HelpersMaskFor) so dprep doesn't stack on top of Core 1's vgx-back on 650+ draw stages.
        return HelpersMaskFor(role);
#endif
    case MELEE_ROLE_MOVIE_READ:
        if (gSwitches.helperCore) return HelpersMaskFor(role);
        return (gSwitches.helperCores || gSwitches.core0Alone) ? kUser2 : 0;
    default: return HelpersMaskFor(role);
    }
}

int melee_cores_priority(MeleeRole role) {
    const int ov = PrioOverride(role);
    return ov ? ov : 0x10000100 + kRoles[role].prioOffset;
}

int melee_cores_priority_override(MeleeRole role) { return PrioOverride(role); }

int melee_cores_role_wants_core3(MeleeRole role) { return RoleWantsCore3(role) ? 1 : 0; }

int melee_cores_fourth_usable(void) {
    // the Frame Rate's Auto decision (pace.c): runs the one probe now if no role has asked yet; 0 when nothing may use the fourth core (core3=0, stock sim)
    if (!AnyRoleWantsCore3()) return 0;
    return Prove();
}

int melee_cores_fourth_available(void) { return gProven.load(std::memory_order_acquire) == 1 ? 1 : 0; }

int melee_cores_dprep_allow_3core(void) {
#ifdef MELEE_HD_BACKEND_GXM
    return 1;
#else
    return 0;
#endif
}

int melee_cores_place_self(MeleeRole role) {
    melee_fpu_thread_init();
    ProfRegisterSelf(role < MELEE_ROLE_COUNT ? kRoles[role].name : "?");
    if (!RoleWantsCore3(role)) return 0;
    if (!Prove()) return 0;
    SelfKernel kernel;
    const int fallback = melee_cores_mask(role);
    const Placement p = PlaceOnSystemCore(kernel, fallback);
    if (p.onSystem) NoteCore3Pin(fallback);
    return p.mask;
}

void melee_vita_cores_on_resume(void) {
    if (gProven.load(std::memory_order_acquire) < 0) return;
    int st = gReprobeState.load(std::memory_order_acquire);
    for (;;) {
        if (st == 2) break;
        const int next = (st == 0) ? 1 : 2;
        if (gReprobeState.compare_exchange_weak(st, next, std::memory_order_acq_rel, std::memory_order_acquire)) {
            if (st == 0) {
                ReadSwitchesOnce();
                const int mask = HelperMask(gSwitches);
                const int aff = mask ? mask : (kUser1 | kUser2);
                const SceUID tid = sceKernelCreateThread("melee_core3_reprobe", &ReprobeThreadMain, 0x10000100, 64 * 1024, 0, aff, nullptr);
                if (tid < 0 || sceKernelStartThread(tid, 0, nullptr) < 0) {
                    if (tid >= 0) sceKernelDeleteThread(tid);
                    gReprobeState.store(0, std::memory_order_release);
                }
            }
            break;
        }
    }
}

const char* melee_cores_role_name(MeleeRole role) { return role < MELEE_ROLE_COUNT ? kRoles[role].name : "?"; }

void melee_cores_log_table(void (*emit)(const char* line)) {
    char line[96];
    for (int r = 0; r < MELEE_ROLE_COUNT; ++r) {
        const MeleeRole role = static_cast<MeleeRole>(r);
        std::snprintf(line, sizeof(line), "cores: %-12s mask 0x%05X prio %+d core3 %s", kRoles[r].name, static_cast<unsigned>(melee_cores_mask(role)),
                      kRoles[r].prioOffset, RoleWantsCore3(role) ? (melee_cores_fourth_available() ? "yes (proven)" : "wanted") : "no");
        emit(line);
    }
}

#ifdef __vita__
static void VitaTerminateHandler() {
    static volatile int g_inTerminate = 0;
    if (__atomic_exchange_n(&g_inTerminate, 1, __ATOMIC_ACQ_REL) != 0) {
        std::abort();
    }
    melee_vita_log_err("FATAL: std::terminate invoked (uncaught C++ failure or unjoined std::thread)");
    melee_vita_log_flush();
    std::abort();
}

void melee_vita_install_terminate_handler(void) {
    std::set_terminate(VitaTerminateHandler);
}
#endif

}  // extern "C"
