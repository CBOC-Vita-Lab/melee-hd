/* SPDX-License-Identifier: Unlicense */
/* Melee HD: the few OS / PPC services the retail GX SDK sources (sdk/dolphin gx/*.c, PORT_GX) call that platforms/vita-hd does not provide, and the
 * aurora-isms of the game tree.  Plain C99 with no Dolphin headers (the prototypes are the SDK's, spelled out), so it links against either
 * header set.  One GX (game) thread.  Inline, the finish / token interrupts are raised synchronously by the glue from inside GXFlush; with the threaded
 * renderer (MELEE_VGX_THREADS) the front end queues them and the game thread runs the handlers (gxglue_deliver / gxglue_irq_wait; sdk-gx/README.md). */
#include <stdarg.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include "vita_log.h"

typedef void (*hd_irq_handler)(int16_t irq, void* context);
extern void gxglue_irq_register(int irq, hd_irq_handler h);   /* sdk-gx/include/gxglue.h */
extern int gxglue_threaded(void);
extern void gxglue_irq_wait(void);

/* ---- interrupts: the PE token / finish handlers the SDK installs go to the glue -------------------------------------------------- */
hd_irq_handler __OSSetInterruptHandler(int irq, hd_irq_handler handler)
{
    gxglue_irq_register(irq, handler);
    return 0;
}
uint32_t __OSUnmaskInterrupts(uint32_t mask) { return mask; }

/* ---- threads: there is one GX thread.  Inline the draw-done flag is set synchronously, so nobody sleeps on a queue; threaded, the one sleep
 * (GXWaitDrawDone) waits for the front end's finish interrupt in gxglue_irq_wait ------------------ */
void OSInitThreadQueue(void* queue) { memset(queue, 0, 8); }
void OSSleepThread(void* queue)
{
    (void) queue;
    if (gxglue_threaded()) { gxglue_irq_wait(); return; }   /* threaded pipeline: the finish interrupt comes from the front end's thread */
    melee_vita_log_info("hd_gx_os: OSSleepThread would block (a GX wait that never completes)");
    __builtin_trap();
}
void OSWakeupThread(void* queue) { (void) queue; }
void* OSGetCurrentThread(void) { return 0; }
int32_t OSSuspendThread(void* thread) { (void) thread; return 0; }
int32_t OSResumeThread(void* thread) { (void) thread; return 0; }
void OSClearContext(void* context) { (void) context; }
void OSSetCurrentContext(void* context) { (void) context; }

/* ---- PPC special registers (GXInit and the write-gather setup): no hardware behind them ----------------------------------------- */
void PPCSync(void) {}
uint32_t PPCMfhid2(void) { return 0; }
void PPCMthid2(uint32_t value) { (void) value; }
uint32_t PPCMfwpar(void) { return 0; }
void PPCMtwpar(uint32_t value) { (void) value; }

/* ---- aurora-isms of the game tree (sdk-gx/README.md trap 4) ---------------------------------------------------------------------- */
void GXInsertDebugMarker(const char* label) { (void) label; }

/* ---- clocks the SDK's OS layer owns on the console (os.c assigns them in OSInit) ------------------------------------------------------- */
uint32_t __OSBusClock = 162000000u;
uint32_t __OSCoreClock = 486000000u;

/* ---- logging: the vgx back end's port_log, vitaGL's msc_vgl_printf, the game's pc_log_line all go to the platform log file ------------------ */
static void hd_vlog(const char* format, va_list args)
{
    char line[512];
    vsnprintf(line, sizeof line, format, args);
    melee_vita_log_info("%s", line);
}
void port_log(const char* format, ...) { va_list a; va_start(a, format); hd_vlog(format, a); va_end(a); }
#ifndef MELEE_HD_BACKEND_GXM
int msc_vgl_printf(const char* format, ...)
{
    /* vitaGL logs "Circular pool overrun on frame N (Total of ~K KB)" once per frame while the picture's slice of the circular pool is too small (the data then
     * comes from the heap and the frame still renders).  The first three are logged, then one in 600. */
    static unsigned s_overrun;
    va_list a;
    if (format && strstr(format, "Circular pool overrun") && (++s_overrun > 3u && (s_overrun % 600u) != 0u)) return 0;
    va_start(a, format);
    hd_vlog(format, a);
    va_end(a);
    return 0;
}
#endif
void pc_log_line(const char* format, ...) { va_list a; va_start(a, format); hd_vlog(format, a); va_end(a); }
uint64_t pc_monotonic_ns(void) { return (uint64_t) sceKernelGetProcessTimeWide() * 1000u; }
void melee_vita_prof_add(int zone, uint64_t microseconds) { (void) zone; (void) microseconds; }   /* melee-Vita's profiler zones: not carried over */

/* ---- vgx / vitaGL hooks this build does not use ---------------------------------------------------------------------------------------- */
unsigned char vgxvita_maskGuardDue;   /* Vita3K-only mask guard (GL routing is off: VGX_VITA_NO_GL_ROUTING) */
/* vgxvita_shaderCacheRead_v1 (vitaGL's precompiled-shader lookup) lives in vgx_shaderpack_hd.cpp */

/* ---- game ---------------------------------------------------------------------------------------------------------------------------------- */
/* The memory card is emulated in ux0:data/melee-hd (card.c): it is always "present" (melee-pc's host asked the aurora launcher). */
_Bool aurora_card_is_present(void) { return 1; }

/* THP software fallback (aurora THPDec.cpp / sdk THPDec.c are not built): thp.c uses the hardware JPEG decoder; a failed decode is reported as an error. */
int32_t THPInit(void) { return 1; }
int32_t THPVideoDecode(const void* file, void* tile_y, void* tile_u, void* tile_v, void* work)
{
    (void) file; (void) tile_y; (void) tile_u; (void) tile_v; (void) work;
    return -1;
}

/* Weak fallback stubs for THP helpers defined strongly in thp.c, so links without thp.c still resolve cleanly. */
__attribute__((weak)) void pc_thp_note_frame_size(const void* buffer, unsigned int packed_size)
{
    (void) buffer; (void) packed_size;
}
__attribute__((weak)) void pc_thp_reset(unsigned int width, unsigned int height)
{
    (void) width; (void) height;
}
__attribute__((weak)) void pc_thp_decode_still(const void* jpeg, uint32_t size, int w, int h,
                                               void* y, void* u, void* v)
{
    (void) jpeg; (void) size; (void) w; (void) h; (void) y; (void) u; (void) v;
}

/* ---- the environment lock (ported from Galaxy 3.1.2, vita/vgx-game/entry.cpp) -------------------------------------------------------------
 * newlib's getenv / setenv / unsetenv call __env_lock / __env_unlock around every walk and every change of the environment array, and the
 * VitaSDK's newlib leaves both EMPTY (two `bx lr`).  setenv reallocs the array for every new name and then mallocs the "NAME=value" string, which
 * usually lands in the block the realloc just freed: a thread inside getenv at that moment walks string bytes as pointers (Galaxy: a data abort at
 * boot, about 1 launch in 10).  Melee HD sets several hundred names from config.txt (GXV_* / MELEE_*) while the helper threads are starting, and
 * vgx / the game call getenv on several threads.  These definitions replace the library's (this file is always in the link: the platform's
 * other symbols live here).  Recursive, as newlib requires (setenv walks with the lock held).  The owner is the thread's own TLS register
 * (TPIDRURO: one instruction, no system call); a waiter naps, it never spins on another thread's core. */
struct _reent;
static volatile uintptr_t s_env_owner;   /* 0 = free; only changed with the compare-and-swap below or by the owner */
static int s_env_depth;                  /* only touched by the owner */
static inline uintptr_t env_self(void)
{
    uintptr_t p;
    __asm__ volatile("mrc p15, 0, %0, c13, c0, 3" : "=r"(p));   /* TPIDRURO: this thread's TLS block, unique per thread, never 0 */
    return p;
}
void __env_lock(struct _reent* r)
{
    const uintptr_t me = env_self();
    (void) r;
    if (__atomic_load_n(&s_env_owner, __ATOMIC_ACQUIRE) == me) { ++s_env_depth; return; }
    for (unsigned tries = 0;; ++tries) {
        uintptr_t expected = 0;
        if (__atomic_compare_exchange_n(&s_env_owner, &expected, me, 0, __ATOMIC_ACQUIRE, __ATOMIC_RELAXED)) break;
        if (tries >= 32) sceKernelDelayThread(50);
    }
    s_env_depth = 1;
}
void __env_unlock(struct _reent* r)
{
    (void) r;
    if (__atomic_load_n(&s_env_owner, __ATOMIC_RELAXED) != env_self()) return;   /* not the holder */
    if (--s_env_depth <= 0) { s_env_depth = 0; __atomic_store_n(&s_env_owner, 0, __ATOMIC_RELEASE); }
}
