/* OS services the retail GX SDK calls that the host's OS layer (host_os.cpp + src/pc/os.c) does not provide. Plain C, no dolphin
 * headers (the SDK's and the game's disagree): only the symbol names and ABI matter. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include "gxglue.h"

/* interrupt handlers for the PE token (0x12) and finish (0x13) interrupts: the glue raises them synchronously from inside GXFlush */
void* __OSSetInterruptHandler(int irq, void* handler) {
    gxglue_irq_register(irq, (gxglue_irq_handler) handler);
    return 0;
}
uint32_t __OSUnmaskInterrupts(uint32_t mask) { return mask; }
uint32_t __OSMaskInterrupts(uint32_t mask) { return mask; }
/* The handlers run on the game thread inside GXFlush; there is no exception context to switch. */
void OSClearContext(void* ctx) { (void) ctx; }
void OSSetCurrentContext(void* ctx) { (void) ctx; }

/* clocks the SDK reads (the game's os.h turns these names into memory at 0x800000F8, so the SDK needs its own variables) */
uint32_t __OSBusClock = 162000000;
uint32_t __OSCoreClock = 486000000;

/* PowerPC special registers / barriers the SDK touches in GXInit (write-gather setup): nothing to do on the host */
uint32_t PPCMfhid2(void) { return 0; }
void PPCMthid2(uint32_t v) { (void) v; }
uint32_t PPCMfwpar(void) { return 0; }
void PPCMtwpar(uint32_t v) { (void) v; }
void PPCSync(void) { __sync_synchronize(); }

/* thread queue calls: the SDK sleeps in GXWaitDrawDone / GXDrawDone only when the finish interrupt has not run, which the
 * synchronous glue prevents; a sleep here means draw-done never arrived (a bug), so fail loudly instead of hanging */
void OSInitThreadQueue(void* q) { void** p = (void**) q; p[0] = 0; p[1] = 0; }
void OSSleepThread(void* q) {
    (void) q;
    if (gxglue_threaded()) { gxglue_irq_wait(); return; }   /* threaded pipeline: the interrupts come from the front end's thread */
    fprintf(stderr, "melee_host_gx: OSSleepThread: the GX draw-done interrupt did not run before GXWaitDrawDone\n");
    abort();
}
void OSWakeupThread(void* q) { (void) q; }
void* OSGetCurrentThread(void) { return 0; }
