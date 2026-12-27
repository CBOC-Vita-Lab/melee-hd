/* os_shim.c - the OS / PPC / VI services the GX SDK sources call, for the standalone test. A game build supplies its own
 * (the list is in README "Platform hooks"). Nothing here is timing- or picture-relevant. */
#include <stdint.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <dolphin/types.h>
#include <dolphin/os.h>
#include <dolphin/vi.h>
#include "gxglue.h"

u32 __OSBusClock = 162000000;
u32 __OSCoreClock = 486000000;

BOOL OSDisableInterrupts(void) { return 0; }
BOOL OSRestoreInterrupts(BOOL l) { return l; }
OSTime OSGetTime(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (OSTime)t.tv_sec * 40500000ll + t.tv_nsec * 405 / 10000; }
void OSReport(char* f, ...) { va_list a; va_start(a, f); vfprintf(stderr, f, a); va_end(a); }
void OSPanic(const char* file, int line, const char* msg, ...) { fprintf(stderr, "OSPanic %s:%d %s\n", file, line, msg); abort(); }
void OSClearContext(OSContext* c) { (void)c; }
void OSSetCurrentContext(OSContext* c) { (void)c; }
OSThread* OSGetCurrentThread(void) { return 0; }
s32 OSResumeThread(OSThread* t) { (void)t; return 0; }
s32 OSSuspendThread(OSThread* t) { (void)t; return 0; }
void OSInitThreadQueue(OSThreadQueue* q) { memset(q, 0, sizeof *q); }
void OSSleepThread(OSThreadQueue* q) { (void)q; if (gxglue_threaded()) { gxglue_irq_wait(); return; } fprintf(stderr, "os_shim: OSSleepThread would block (draw done never arrived)\n"); abort(); }
void OSWakeupThread(OSThreadQueue* q) { (void)q; }
/* interrupts: forwarded to the glue, which raises them synchronously from inside GXFlush */
__OSInterruptHandler __OSSetInterruptHandler(__OSInterrupt irq, __OSInterruptHandler h) { gxglue_irq_register((int)irq, (gxglue_irq_handler)h); return 0; }
u32 __OSUnmaskInterrupts(u32 m) { return m; }
u32 VIGetTvFormat(void) { return VI_NTSC; }
void PPCSync(void) {}
u32 PPCMfhid2(void) { return 0; }
void PPCMthid2(u32 v) { (void)v; }
u32 PPCMfwpar(void) { return 0; }
void PPCMtwpar(u32 v) { (void)v; }
