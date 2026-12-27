// Melee HD: the helper thread of GXV_BE_PREP (vgx/vgx/src/vgx_be_prep.h: a draw's uniform images made ahead of the back end).
// It exists only when the fourth core is proven, is made at the first picture that asks for it, and does nothing until it is woken. On three cores every core
// is taken by a stage of the pipeline, so the back end is told "no helper" there.
#include "vita_cores.h"
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <atomic>
#include <cstdint>

extern "C" void port_log_summary(const char* fmt, ...) __attribute__((format(printf, 1, 2)));

namespace {
SceUID g_sema = -1;
void (*g_work)(void) = nullptr;
std::atomic<int> g_state{0}; // 0 not tried, 1 starting, 2 on core 3, -1 none

int PrepMain(SceSize, void*) {
    const int mask = melee_cores_place_self(MELEE_ROLE_SKIN); // (the skin worker's placement: core 3, moved off it with the others when a resume loses that core)
    const bool on3 = (mask & 0x80000) != 0;
    port_log_summary(on3 ? "be-prep: helper thread on the fourth core (mask 0x%x)" : "be-prep: no fourth core for the helper thread (mask 0x%x): the back end works alone", static_cast<unsigned>(mask));
    g_state.store(on3 ? 2 : -1, std::memory_order_release);
    if (!on3) return sceKernelExitDeleteThread(0);
    for (;;) {
        if (sceKernelWaitSema(g_sema, 1, nullptr) < 0) break;
        g_work();
    }
    g_state.store(-1, std::memory_order_release);
    return sceKernelExitDeleteThread(0);
}
} // namespace

// Render thread. 1: a helper is there to be woken; 0: not (yet).
extern "C" int vgx_be_prep_helper(void (*work)(void)) {
    const int s = g_state.load(std::memory_order_acquire);
    if (s == 2) return melee_cores_fourth_available(); // (0 after a resume that lost the core)
    if (s != 0) return 0;
    if (!melee_cores_fourth_available()) { // (the proof is made at boot; it may still be running at the first pictures)
        static int pictures = 0;
        if (++pictures > 600) {
            port_log_summary("be-prep: no fourth core: the back end works alone");
            g_state.store(-1, std::memory_order_release);
        }
        return 0;
    }
    g_work = work;
    g_state.store(1, std::memory_order_release);
    g_sema = sceKernelCreateSema("melee_beprep", 0, 0, 8, nullptr);
    const SceUID t = g_sema < 0 ? g_sema : sceKernelCreateThread("melee_beprep", PrepMain, melee_cores_priority(MELEE_ROLE_VGX_BACK), 64 * 1024, 0, 0x60000, nullptr);
    if (t < 0 || sceKernelStartThread(t, 0, nullptr) < 0) {
        port_log_summary("be-prep: the helper thread did not start (0x%08x): the back end works alone", static_cast<unsigned>(t));
        if (t >= 0) sceKernelDeleteThread(t);
        g_state.store(-1, std::memory_order_release);
    }
    return 0;
}
extern "C" void vgx_be_prep_wake(void) { sceKernelSignalSema(g_sema, 1); }
extern "C" uint32_t vgx_be_prep_us(void) { return static_cast<uint32_t>(sceKernelGetProcessTimeWide()); }
// While the back end waits for the helper to leave a command buffer (it is inside one draw: microseconds): spin first, then let go of the core.
// 0 when it has not come back for 100 ms (its core was taken away in the middle).
extern "C" int vgx_be_prep_turn(uint32_t k) {
    if (k < 4000) { __asm__ volatile("yield"); return 1; }
    if (k >= 4000 + 1000) return 0;
    sceKernelDelayThread(100);
    return 1;
}
