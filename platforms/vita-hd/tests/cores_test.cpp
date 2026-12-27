// SPDX-License-Identifier: GPL-3.0-or-later
// Host test of the role table and the fourth-core decision (docs/CORES.md).  The kernel is scripted (host_kernel.cpp).
// The probe is one per process, so each scenario runs in a child process: usage: cores_test [scenario]; no argument runs them all.
#include "vita_cores.h"
#include "vita_options.h"
#include "host_kernel.h"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/wait.h>
#include <unistd.h>

static int failures;
#define CHECK(c, ...) do { if (!(c)) { std::printf("FAIL %s:%d: ", __FILE__, __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); ++failures; } } while (0)

static void Emit(const char* l) { std::printf("   %s\n", l); }

static int ShortPinWorker(SceSize, void*) {
    (void) melee_cores_place_self(MELEE_ROLE_MOVIE_DECODE);
    return 0;
}

static std::atomic<int> gLivePinned{0};
static std::atomic<int> gLiveStop{0};

static int LivePinWorker(SceSize, void*) {
    const int mask = melee_cores_place_self(MELEE_ROLE_AUDIO_OUT);
    gLivePinned.store((mask & 0x80000) ? 1 : -1, std::memory_order_release);
    while (!gLiveStop.load(std::memory_order_acquire)) sceKernelDelayThread(1000);
    return 0;
}

static int ResumeRescueScenario() {
    host_kernel_set_core3(HK_CORE3_OK);
    melee_cores_init();
    std::printf("-- scenario resume_rescue\n");
    CHECK((melee_cores_place_self(MELEE_ROLE_AUDIO_OUT) & 0x80000) != 0, "initial core3 placement failed");
    CHECK(melee_cores_fourth_available() == 1, "initial core3 should be available");

    /* Fill and exceed the 16-slot gCore3Pins table with short-lived workers that exit and are deleted (D60/D69). */
    for (int i = 0; i < 18; ++i) {
        const SceUID tid = sceKernelCreateThread("short_movie", &ShortPinWorker, 0x10000100, 16 * 1024, 0, 0x60000, nullptr);
        CHECK(tid > 0, "create short worker %d", i);
        if (tid > 0) {
            CHECK(sceKernelStartThread(tid, 0, nullptr) == 0, "start short worker %d", i);
            CHECK(sceKernelWaitThreadEnd(tid, nullptr, nullptr) == 0, "wait short worker %d", i);
            sceKernelDeleteThread(tid);
        }
    }

    /* Spawn a live worker after 18 dead TIDs; pruning must free a slot so this thread gets recorded & rescued. */
    gLivePinned.store(0);
    gLiveStop.store(0);
    const SceUID liveTid = sceKernelCreateThread("live_audio", &LivePinWorker, 0x10000100, 16 * 1024, 0, 0x60000, nullptr);
    CHECK(liveTid > 0, "create live worker");
    if (liveTid > 0) {
        CHECK(sceKernelStartThread(liveTid, 0, nullptr) == 0, "start live worker");
        for (int i = 0; i < 500 && gLivePinned.load(std::memory_order_acquire) == 0; ++i) sceKernelDelayThread(1000);
        CHECK(gLivePinned.load(std::memory_order_acquire) == 1, "live worker should be pinned on core 3");
        CHECK((sceKernelGetThreadCpuAffinityMask(liveTid) & 0x80000) != 0, "live worker mask before resume");
    }

    /* Simulate post-resume Core 3 stall (both probe attempts time out): must rescue on FIRST resume (C79). */
    host_kernel_set_core3(HK_CORE3_STALLED);
    melee_vita_cores_on_resume();
    for (int i = 0; i < 1500 && melee_cores_fourth_available() != 0; ++i) sceKernelDelayThread(1000);
    CHECK(melee_cores_fourth_available() == 0, "core 3 must be declared unavailable immediately after double probe timeout (C79)");
    if (liveTid > 0) {
        /* Give MoveCore3PinsOff a moment to complete after gProven=0 */
        for (int i = 0; i < 200 && (sceKernelGetThreadCpuAffinityMask(liveTid) & 0x80000) != 0; ++i) sceKernelDelayThread(1000);
        const int rescuedMask = sceKernelGetThreadCpuAffinityMask(liveTid);
        CHECK((rescuedMask & 0x80000) == 0, "live worker must be moved off core 3 after dead-TID pruning (mask 0x%X)", rescuedMask);
        gLiveStop.store(1, std::memory_order_release);
        sceKernelWaitThreadEnd(liveTid, nullptr, nullptr);
        sceKernelDeleteThread(liveTid);
    }
    CHECK((sceKernelGetThreadCpuAffinityMask(sceKernelGetThreadId()) & 0x80000) == 0, "main thread also moved off core 3");
    std::printf(failures ? "   scenario resume_rescue: %d FAILURES\n" : "   scenario resume_rescue: ok\n", failures);
    return failures != 0;
}

static int Scenario(const char* name) {
    if (!std::strcmp(name, "resume_rescue")) return ResumeRescueScenario();
    if (!std::strcmp(name, "refused")) host_kernel_set_core3(HK_CORE3_REFUSED);
    else if (!std::strcmp(name, "readback")) host_kernel_set_core3(HK_CORE3_READBACK_DROPS);
    else if (!std::strcmp(name, "sharescore0")) host_kernel_set_core3(HK_CORE3_THREAD_SHARES_CORE0);
    else host_kernel_set_core3(HK_CORE3_OK);
    if (!std::strcmp(name, "off")) { melee_cfg_set("core3", "0"); }
    if (!std::strcmp(name, "dvd")) { melee_cfg_set("core3_dvd", "1"); }
    melee_cores_init();
    std::printf("-- scenario %s\n", name);
    melee_cores_log_table(Emit);

    /* policy, before any probe */
    CHECK((melee_cores_mask(MELEE_ROLE_GAME) & 0xF0000) == 0x10000, "game thread must be core 0 only (mask 0x%X)", melee_cores_mask(MELEE_ROLE_GAME));
    CHECK((melee_cores_mask(MELEE_ROLE_VGX_FRONT) & 0xF0000) == 0x40000, "vgx front end on core 2 (0x%X)", melee_cores_mask(MELEE_ROLE_VGX_FRONT));
    CHECK((melee_cores_mask(MELEE_ROLE_VGX_BACK) & 0xF0000) == 0x20000, "vgx back end on core 1 (0x%X)", melee_cores_mask(MELEE_ROLE_VGX_BACK));
    CHECK(melee_cores_priority(MELEE_ROLE_CLOCK) < melee_cores_priority(MELEE_ROLE_AUDIO_OUT), "clock more urgent than audio out");
    CHECK(melee_cores_priority(MELEE_ROLE_AUDIO_OUT) < melee_cores_priority(MELEE_ROLE_AUDIO_MIX), "audio out more urgent than the mixer");
    CHECK(melee_cores_priority(MELEE_ROLE_AUDIO_MIX) < melee_cores_priority(MELEE_ROLE_GAME), "mixer more urgent than the game thread");
    CHECK(melee_cores_priority(MELEE_ROLE_MOVIE_DECODE) > melee_cores_priority(MELEE_ROLE_GAME), "movie decode yields to the game");
    CHECK(melee_cores_priority(MELEE_ROLE_SKIN) < melee_cores_priority(MELEE_ROLE_VGX_FRONT), "skin worker is more urgent than the vgx front end: its result is due before the draw");
    CHECK(melee_cores_priority(MELEE_ROLE_SKIN) > melee_cores_priority(MELEE_ROLE_AUDIO_MIX), "audio mixer stays more urgent than the skin worker");
    CHECK((melee_cores_mask(MELEE_ROLE_SKIN) & 0x80000) == 0, "skin worker mask has no core 3 (it asks for the fourth core by place_self)");
    CHECK((melee_cores_mask(MELEE_ROLE_SKIN) & 0x10000) == 0, "skin worker never shares the game thread's core");
    CHECK(melee_cores_role_wants_core3(MELEE_ROLE_SKIN) == (std::strcmp(name, "off") != 0), "skin worker wants core 3 by default (core3_skin=1 since build 23) unless core3=0");
    for (int r = 0; r < MELEE_ROLE_COUNT; ++r) CHECK((melee_cores_mask((MeleeRole) r) & ~0xF0000) == 0, "role %d has bits outside the core field", r);

    const bool wantAudio = melee_cores_role_wants_core3(MELEE_ROLE_AUDIO_OUT);
    CHECK(!melee_cores_role_wants_core3(MELEE_ROLE_AUDIO_MIX), "the AX mixer holds the game's interrupt lock: not on core 3 by default (core3_audio_mix=1 asks for it)");
    CHECK((melee_cores_mask(MELEE_ROLE_AUDIO_MIX) & 0x80000) == 0, "the AX mixer mask has no core 3");
    const bool wantDvd = melee_cores_role_wants_core3(MELEE_ROLE_DVD);
    CHECK(wantAudio == (std::strcmp(name, "off") != 0), "audio wants core 3 unless core3=0 (%d)", (int) wantAudio);
    CHECK(wantDvd == !std::strcmp(name, "dvd"), "DVD wants core 3 only with core3_dvd=1 (%d)", (int) wantDvd);
    CHECK(!melee_cores_role_wants_core3(MELEE_ROLE_GAME), "game never wants core 3");
    CHECK(!melee_cores_role_wants_core3(MELEE_ROLE_VGX_FRONT) && !melee_cores_role_wants_core3(MELEE_ROLE_VGX_BACK), "vgx threads never want core 3");

    /* cores3: melee_cores_init runs the probe (the three-core layout turns the front-end split off before the renderer starts), so the claim is
     * already made here: proven only on the scripted kernels that prove it, never with core3=0 */
    CHECK(melee_cores_fourth_available() == ((!std::strcmp(name, "ok") || !std::strcmp(name, "dvd")) ? 1 : 0), "the probe at init decides the claim");
    CHECK((melee_cores_fourth_usable() != 0) == (melee_cores_fourth_available() != 0), "fourth_usable agrees with the cached proof");

    /* a role that wants it asks; the probe runs once; the thread keeps core 3 only if proven + read back */
    const int placed = melee_cores_place_self(MELEE_ROLE_AUDIO_OUT);
    const int avail = melee_cores_fourth_available();
    std::printf("   place_self(audio out) -> 0x%X, fourth core available: %d\n", placed, avail);
    if (!std::strcmp(name, "ok") || !std::strcmp(name, "dvd")) {
        CHECK(avail == 1, "fourth core should be proven by the scripted kernel");
        CHECK(placed & 0x80000, "audio output should be placed on core 3 (0x%X)", placed);
        CHECK(melee_cores_place_self(MELEE_ROLE_DVD) != 0 || !wantDvd, "dvd");
        /* the game thread and vgx roles are never moved to core 3 even when it exists */
        CHECK(!(melee_cores_place_self(MELEE_ROLE_GAME) & 0x80000), "game thread left on core 0");
    } else {
        CHECK(avail == 0, "fourth core must not be claimed (%s)", name);
        CHECK(!(placed & 0x80000), "no thread may be left on core 3 when it was not proven (0x%X)", placed);
        CHECK((melee_cores_mask(MELEE_ROLE_AUDIO_MIX) & 0x80000) == 0, "fallback mask has no core 3");
        CHECK((melee_cores_mask(MELEE_ROLE_AUDIO_MIX) & 0x60000) != 0, "fallback audio mixer shares helper cores 1+2 (0x%X)", melee_cores_mask(MELEE_ROLE_AUDIO_MIX));
    }
    /* repeat calls give the same answer without re-probing */
    CHECK(melee_cores_fourth_available() == avail, "stable answer");
    std::printf(failures ? "   scenario %s: %d FAILURES\n" : "   scenario %s: ok\n", name, failures);
    return failures != 0;
}

int main(int argc, char** argv) {
    static const char* const all[] = { "ok", "dvd", "refused", "readback", "sharescore0", "off", "resume_rescue" };
    if (argc > 1) return Scenario(argv[1]);
    int bad = 0;
    for (const char* s : all) {
        fflush(stdout);
        const pid_t pid = fork();
        if (pid == 0) { const int rc = Scenario(s); fflush(stdout); _exit(rc); }
        int st = 0;
        waitpid(pid, &st, 0);
        if (!WIFEXITED(st) || WEXITSTATUS(st) != 0) { std::printf("scenario %s failed\n", s); ++bad; }
    }
    std::printf(bad ? "cores_test: %d scenario(s) FAILED\n" : "cores_test: ok\n", bad);
    return bad != 0;
}
