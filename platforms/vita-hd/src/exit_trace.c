/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Test builds: log every way out of the process (link with -Wl,--wrap=sceKernelExitProcess,--wrap=abort,--wrap=__assert_func,--wrap=exit).
 * vitaGL, vitaShaRK and newlib can end the process without a crash dump; each exit leaves a FATAL line with its caller's address
 * (and main's, to turn the address into a symbol with melee_hd.map). */
#include "vita_log.h"

#include <stdlib.h>

#if defined(MELEE_PGO_GEN) || defined(MELEE_VGX_PGO_GEN) || !(defined(MELEE_VITA_RELEASE) && !defined(MELEE_VITA_RENDER_TRACE))
int main(void);

#ifdef MELEE_PGO_GEN
extern void melee_gcov_vita_dump(void);
#define GCOV_PGO_DUMP() melee_gcov_vita_dump()
#else
#define GCOV_PGO_DUMP() ((void) 0)
#endif

#ifdef MELEE_VGX_PGO_GEN
extern void port_pgo_at_exit(const char* why);
#define VGX_PGO_DUMP(why) port_pgo_at_exit(why)
#else
#define VGX_PGO_DUMP(why) ((void) (why))
#endif

#define PGO_DUMP(why)                                                                                                                      \
    do {                                                                                                                                   \
        GCOV_PGO_DUMP();                                                                                                                   \
        VGX_PGO_DUMP(why);                                                                                                                 \
        melee_vita_log_flush();                                                                                                            \
    } while (0)

#define EXIT_TRACE(what, fmt, ...)                                                                                                         \
    melee_vita_log_info("FATAL exit-trace %s from %p (main at %p)" fmt, what, __builtin_return_address(0), (void*) &main, ##__VA_ARGS__)

int __real_sceKernelExitProcess(int res);
int __wrap_sceKernelExitProcess(int res)
{
    EXIT_TRACE("sceKernelExitProcess", " res=0x%08X", (unsigned) res);
    PGO_DUMP(res ? "exit-error" : "exit");
    return __real_sceKernelExitProcess(res);
}

void __real_abort(void) __attribute__((noreturn));
void __wrap_abort(void)
{
    EXIT_TRACE("abort", "");
    PGO_DUMP("abort");
    __real_abort();
}

void __real___assert_func(const char* file, int line, const char* func, const char* expr) __attribute__((noreturn));
void __wrap___assert_func(const char* file, int line, const char* func, const char* expr)
{
    EXIT_TRACE("assert", ": %s:%d %s: %s", file ? file : "?", line, func ? func : "?", expr ? expr : "?");
    PGO_DUMP("assert");
    __real___assert_func(file, line, func, expr);
}

void __real_exit(int code) __attribute__((noreturn));
void __wrap_exit(int code)
{
    EXIT_TRACE("exit", " code=%d", code);
    PGO_DUMP(code ? "exit-error" : "exit");
    __real_exit(code);
}
#endif
