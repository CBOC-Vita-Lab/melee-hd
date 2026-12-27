// SPDX-License-Identifier: GPL-3.0-or-later
// Host test of platforms/vita-hd/src/kubridge_guard.cpp (modeled on Galaxy 3.2.1's tests/kubridge_guard_test.cpp).
//
//   Mode A (default)        : single-file compile & run; __real_ku* are counting functions testing the ARM syscall stub
//                             decoder, every (kFlush, kClock) linked-state combination, GXV_KUBRIDGE_OFF, and concurrent
//                             multi-threaded first-call probing.
//   Mode B (-DSTUBS_AS_DATA): link with a second object built from this same file with -DSTUBS_DATA_ONLY so __real_ku*
//                             are raw ARM instruction words in data (kFlush = linked syscall stub from a real Vita core
//                             dump, kClock = unlinked import record); verifies Linked() decodes the live stubs and
//                             refuses unlinked calls without jumping into data.
#ifdef STUBS_DATA_ONLY
#include <stdint.h>
extern "C" {
// Sample words from a real Vita console core dump (SceLibKernel syscall stub: movw r12,#0x49 / svc #0 / bx lr)
alignas(16) extern const uint32_t __real_kuKernelFlushCaches[4] = {0xE300C049u, 0xEF000000u, 0xE12FFF1Eu, 0xE320F000u};
// Unlinked import record (as written by the linker when an older kubridge does not export kuPowerGetSysClockFrequency)
alignas(16) extern const uint32_t __real_kuPowerGetSysClockFrequency[4] = {0x00010008u, 0x6DB9389Bu, 0xF9025D19u, 0xE320F000u};
void melee_vita_log_boot(const char*, ...) {}
}
#else

#include "../src/kubridge_guard.cpp"

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <thread>

static int g_checks = 0, g_fail = 0;
#define CHECK(cond)                                                                             \
    do {                                                                                        \
        ++g_checks;                                                                             \
        if (!(cond)) {                                                                          \
            ++g_fail;                                                                           \
            std::fprintf(stderr, "FAILED %s:%d: %s\n", __FILE__, __LINE__, #cond);              \
        }                                                                                       \
    } while (0)

#ifndef STUBS_AS_DATA
static int g_calls[kCount];
static int g_clockResult = 333;
extern "C" void __real_kuKernelFlushCaches(const void*, unsigned int) { ++g_calls[kFlush]; }
extern "C" int __real_kuPowerGetSysClockFrequency(void) {
    ++g_calls[kClock];
    return g_clockResult;
}
extern "C" void melee_vita_log_boot(const char*, ...) {}
#endif

static bool Decode(const uint32_t (&w)[3]) {
    alignas(16) static uint32_t buf[4];
    std::memcpy(buf, w, sizeof w);
    uint32_t seen[3] = {0, 0, 0};
    const bool r = SyscallStub(buf, seen);
    CHECK(seen[0] == w[0] && seen[1] == w[1] && seen[2] == w[2]);
    return r;
}

static void ResetState() {
    for (int& s : g_state) s = -1;
    g_logged = 0;
}

int main() {
    // ---- ARM syscall stub decoder: valid linked stubs
    CHECK(Decode({0xE300C049u, 0xEF000000u, 0xE12FFF1Eu}));   // real console sample: movw r12,#0x49 / svc #0 / bx lr
    CHECK(Decode({0xE300C25Cu, 0xEF000000u, 0xE12FFF1Eu}));   // another real console sample (syscall 0x25c)
    CHECK(Decode({0xE301C234u, 0xEF000000u, 0xE12FFF1Eu}));   // movw with non-zero imm4 (syscall >= 0x1000)
    CHECK(Decode({0xE30FCFFFu, 0xEF000000u, 0xE12FFF1Eu}));   // largest 16-bit syscall immediate
    CHECK(Decode({0xE3A0C0FFu, 0xEF000000u, 0xE12FFF1Eu}));   // mov r12,#imm form

    // ---- unlinked or foreign stubs (every one must read as "not linked")
    CHECK(!Decode({0x00000000u, 0x00000000u, 0x00000000u}));  // zero page (prefetch abort at pc 0)
    CHECK(!Decode({0x00010008u, 0x6DB9389Bu, 0x13371337u}));  // unpatched linker import record
    CHECK(!Decode({0xE3E00000u, 0xE12FFF1Eu, 0xE320F000u}));  // mvn r0,#0 / bx lr
    CHECK(!Decode({0xE3A00000u, 0xE12FFF1Eu, 0xE320F000u}));  // mov r0,#0 / bx lr
    CHECK(!Decode({0xE300B049u, 0xEF000000u, 0xE12FFF1Eu}));  // movw r11 (not r12)
    CHECK(!Decode({0xE340C000u, 0xEF000000u, 0xE12FFF1Eu}));  // movt r12 instead of movw
    CHECK(!Decode({0xE300C049u, 0xEF000001u, 0xE12FFF1Eu}));  // svc #1 (not svc #0)
    CHECK(!Decode({0xE300C049u, 0xEF000000u, 0xE12FFF1Cu}));  // bx r12 instead of bx lr
    CHECK(!Decode({0xE300C049u, 0xE12FFF1Eu, 0xEF000000u}));  // wrong instruction order
    CHECK(!Decode({0x0300C049u, 0xEF000000u, 0xE12FFF1Eu}));  // movweq (condition != AL)
    CHECK(!Decode({0xE300C049u, 0x0F000000u, 0xE12FFF1Eu}));  // svceq (condition != AL)

    {   // null address, low addresses rounding down to 0, and Thumb-bit address alignment
        uint32_t seen[3] = {0, 0, 0};
        CHECK(!SyscallStub(nullptr, seen));
        CHECK(!SyscallStub(reinterpret_cast<const void*>(uintptr_t(3)), seen));
        alignas(16) static uint32_t buf[4] = {0xE300C049u, 0xEF000000u, 0xE12FFF1Eu, 0};
        CHECK(SyscallStub(reinterpret_cast<const char*>(buf) + 1, seen));
    }

#ifdef STUBS_AS_DATA
    // ---- Mode B: Linked() reads raw stub data: kFlush linked, kClock UNLINKED
    ResetState();
    unsetenv("GXV_KUBRIDGE_OFF");
    CHECK(Linked(kFlush));
    CHECK(!Linked(kClock));
    CHECK(g_state[kFlush] == 1 && g_state[kClock] == 0);
    CHECK(g_logged == 3);
    // Unlinked clock import must return -1 without jumping into data (which would crash)
    CHECK(__wrap_kuPowerGetSysClockFrequency() == -1);
    // Test switch GXV_KUBRIDGE_OFF forces both off
    ResetState();
    setenv("GXV_KUBRIDGE_OFF", "1", 1);
    CHECK(!Linked(kFlush) && !Linked(kClock));
    ResetState();
    setenv("GXV_KUBRIDGE_OFF", "0", 1);
    CHECK(Linked(kFlush) && !Linked(kClock));
    ResetState();
    setenv("GXV_KUBRIDGE_OFF", "", 1);
    CHECK(Linked(kFlush) && !Linked(kClock));
    unsetenv("GXV_KUBRIDGE_OFF");
#else
    // ---- Mode A: wrapper results & call counts across all 4 (kFlush, kClock) states
    for (int mask = 0; mask < 4; ++mask) {
        const bool flush = (mask & 1) != 0;
        const bool clock = (mask & 2) != 0;
        ResetState();
        g_state[kFlush] = flush ? 1 : 0;
        g_state[kClock] = clock ? 1 : 0;
        std::memset(g_calls, 0, sizeof g_calls);
        g_clockResult = 333;

        // Clock probe reports usable kubridge ONLY when both kClock AND kFlush are linked
        const int clk = __wrap_kuPowerGetSysClockFrequency();
        if (clock && flush) {
            CHECK(clk == 333);
            CHECK(g_calls[kClock] == 1);
        } else {
            CHECK(clk == -1);
            CHECK(g_calls[kClock] == 0);
        }
        CHECK(clk > 0 || clk == -1);

        __wrap_kuKernelFlushCaches(nullptr, 0);
        CHECK(g_calls[kFlush] == (flush ? 1 : 0));

        // Real clock values <= 0 pass through unchanged when both are linked
        if (clock && flush) {
            g_clockResult = 0;
            CHECK(__wrap_kuPowerGetSysClockFrequency() == 0);
            g_clockResult = -1;
            CHECK(__wrap_kuPowerGetSysClockFrequency() == -1);
        }
    }

    // ---- Unlooked-at state on host: native host function code is not a Vita ARM syscall stub
    ResetState();
    unsetenv("GXV_KUBRIDGE_OFF");
    CHECK(__wrap_kuPowerGetSysClockFrequency() == -1);
    CHECK(g_state[kClock] == 0);

    // ---- GXV_KUBRIDGE_OFF test switch forces off even before probing
    ResetState();
    setenv("GXV_KUBRIDGE_OFF", "1", 1);
    CHECK(!Linked(kFlush) && !Linked(kClock));
    unsetenv("GXV_KUBRIDGE_OFF");

    // ---- Concurrent first-call probing (main thread + render thread race at boot)
    for (int round = 0; round < 200; ++round) {
        ResetState();
        std::atomic<int> go{0};
        std::atomic<int> bad{0};
        std::thread t[4];
        for (auto& th : t) {
            th = std::thread([&] {
                while (!go.load(std::memory_order_acquire)) {}
                if (__wrap_kuPowerGetSysClockFrequency() != -1) ++bad;
                __wrap_kuKernelFlushCaches(nullptr, 0);
            });
        }
        go.store(1, std::memory_order_release);
        for (auto& th : t) th.join();
        CHECK(bad.load() == 0);
        CHECK(g_state[kFlush] == 0 && g_state[kClock] == 0);
        CHECK(g_logged == 3);
    }
#endif

    std::printf("kubridge_guard_test%s: %d checks, %d failed\n",
#ifdef STUBS_AS_DATA
                " (stubs-as-data)",
#else
                "",
#endif
                g_checks, g_fail);
    return g_fail ? 1 : 0;
}
#endif
