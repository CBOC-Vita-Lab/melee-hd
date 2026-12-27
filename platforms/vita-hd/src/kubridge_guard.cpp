// SPDX-License-Identifier: GPL-3.0-or-later
// kubridge calls must not run when the console's kubridge cannot answer them (ported from the Galaxy port's 3.2.1 fix).
//
// The game links kubridge through its weak stub library (libkubridge_stub_weak.a), so a console without kubridge.skprx still starts: the
// stubs answer an error.  A console WITH an older kubridge is different: the plug-in is loaded, but a function it does not export
// (kuPowerGetSysClockFrequency is new in kubridge 0.3.1) leaves that import unlinked, and calling it jumps to address 0 (prefetch abort at
// PC 0 on the first boot).  Checking the function's address does not help: the stub is always there.  Two callers probe it at start-up:
// vgx_host_vita_hd.cpp (StartVitaGl, the cached stream arena) and vitaGL's cache-flush helper (vgl_dcache_flush, first buffer update).
//
// Every reference to these two functions (this port's and vitaGL's) is wrapped at link time (-Wl,--wrap in build-hd/hd-link.sh and
// platforms/vita-hd/CMakeLists.txt; only when this file is part of the tree).  A wrapper calls kubridge only after reading the import stub
// and finding the code the system writes there for a kernel call (mov/movw r12, #number / svc #0 / bx lr).  Anything else counts as not
// linked: the clock probe answers -1, which every caller already treats as "no usable kubridge" (no cached stream arena: ordinary stream
// allocations; vitaGL flushes with sceKernelSyncVMDomain).
//
// GXV_KUBRIDGE_OFF=1 (config.txt in test builds) forces the "not linked" answer for both, to test those paths on a console that has
// a current kubridge.  (kuKernelRegisterExceptionHandler, also new-ish, is not referenced anywhere in Melee HD or its vitaGL; wrap it
// here the same way if it ever is.)  The result of each check is logged once at boot level (kept in release logs): "kubridge: 1 kuKernelFlushCaches ...".
#include <stdint.h>
#include <stdlib.h>

extern "C" {
void __real_kuKernelFlushCaches(const void* ptr, unsigned int len);
int __real_kuPowerGetSysClockFrequency(void);
// vita_log.c (weak: a link without the platform log still works, it just says nothing)
void melee_vita_log_boot(const char* format, ...) __attribute__((weak, format(printf, 1, 2)));
}

namespace {

enum Fn { kFlush = 0, kClock = 1, kCount = 2 };
const char* const kNames[kCount] = {"kuKernelFlushCaches", "kuPowerGetSysClockFrequency"};
int g_state[kCount] = {-1, -1};   // -1 not looked at yet, 0 not linked, 1 linked
int g_logged = 0;

const void* StubOf(int fn) {
    // volatile: the addresses are link-time constants, and the compiler must still read the code behind them
    const void* volatile stubs[kCount] = {reinterpret_cast<const void*>(&__real_kuKernelFlushCaches),
                                          reinterpret_cast<const void*>(&__real_kuPowerGetSysClockFrequency)};
    return stubs[fn];
}

bool SyscallStub(const void* fn, uint32_t w[3]) {
    const uintptr_t p = reinterpret_cast<uintptr_t>(fn) & ~uintptr_t(3);
    if (p == 0) return false;
    const volatile uint32_t* code = reinterpret_cast<const volatile uint32_t*>(p);
    w[0] = code[0];
    w[1] = code[1];
    w[2] = code[2];
    const bool movw = (w[0] & 0xFFF0F000u) == 0xE300C000u;   // movw r12, #imm16
    const bool mov = (w[0] & 0xFFFFF000u) == 0xE3A0C000u;    // mov r12, #imm
    return (movw || mov) && w[1] == 0xEF000000u /* svc #0 */ && w[2] == 0xE12FFF1Eu /* bx lr */;
}

bool ForcedOff() {
    const char* off = getenv("GXV_KUBRIDGE_OFF");   // test switch: 1 = behave as if kubridge could answer nothing
    if (off && *off && atoi(off) != 0) return true;
    const char* ku = getenv("GXV_KUBRIDGE");        // Safe Start / config: 0 = disable all ku* calls
    if (ku && *ku && atoi(ku) == 0) return true;
    return false;
}

bool Linked(int fn) {
    int s = __atomic_load_n(&g_state[fn], __ATOMIC_ACQUIRE);
    if (s >= 0) return s != 0;
    uint32_t w[3] = {0, 0, 0};
    bool ok = SyscallStub(StubOf(fn), w);
    const bool forced = ForcedOff();
    if (forced) ok = false;
    __atomic_store_n(&g_state[fn], ok ? 1 : 0, __ATOMIC_RELEASE);
    if (__atomic_fetch_or(&g_logged, 1 << fn, __ATOMIC_ACQ_REL) & (1 << fn)) return ok;
    if (melee_vita_log_boot)
        melee_vita_log_boot("kubridge: %d %s (import stub %08x %08x %08x)%s", ok ? 1 : 0, kNames[fn], static_cast<unsigned>(w[0]),
                            static_cast<unsigned>(w[1]), static_cast<unsigned>(w[2]), forced ? " [GXV_KUBRIDGE_OFF]" : "");
    return ok;
}

}  // namespace

extern "C" int __wrap_kuPowerGetSysClockFrequency(void) {
    // "Usable kubridge" for every caller means the clock AND the cache flush answer (vitaGL and StartVitaGl flush through kubridge after
    // this probe says yes), so the probe says no unless both are linked.
    if (!Linked(kClock) || !Linked(kFlush)) return -1;
    return __real_kuPowerGetSysClockFrequency();
}

extern "C" void __wrap_kuKernelFlushCaches(const void* ptr, unsigned int len) {
    if (Linked(kFlush)) __real_kuKernelFlushCaches(ptr, len);
}
