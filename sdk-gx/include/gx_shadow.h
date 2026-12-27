/* gx_shadow.h - the game side's shadow of the front end's registers (MELEE_GX_SHADOW): a BP / CP / XF register write, or an XF matrix load, that
 * the front end's register already holds exactly is not written into the stream. Included by gx_port.h (PORT_GX builds of the GX SDK only).
 *
 * What it decides and why that is exact: vgx/include/port/gx_dedup_core.h (Galaxy's gate; its white lists of registers whose write is a pure
 * store in vgx_state.cpp, the BP mask, the matrix-index cell shared by CP 0x30 / 0x40 and XF 0x1018 / 0x1019, the invalidations). The matrix
 * memory words (XF 0x0000..0x05FF: position, normal and post matrices, which the GX library writes whole through __PortGXFifo_xf_f32) are kept
 * here the same way: one tag per word, valid while no invalidation came after it.
 * Live only while the FIFO writes into the staging buffer the front end reads: not while a display list is being recorded, not through
 * GXRedirectWriteGatherPipe, not after the front end found a display list that writes registers (the game calls only geometry lists).
 * Game thread only. Switches (config.txt / environment, read once at GXInit): MELEE_GX_SHADOW=0 off, 1 on (the default), 2 dry run, 3 verify; MELEE_GX_SHADOW_STATS=1 keeps the log line's counters in mode 1,
 * 2 dry run (decisions and counts made, every write still sent: for the census and for comparing with the front end's own repeat count);
 * MELEE_GX_SHADOW_DL=1 forgets everything at each display-list call (the conservative form); MELEE_GX_SHADOW_PICTURE=0 keeps the shadow
 * across a display copy (default 1: forgotten, as Galaxy's gate does). Lines "fecut:" in the log every 300 pictures.
 * Everything below is a few loads, compares and a call; the decisions live in gx_fifo_gc.c.
 */
#ifndef GX_SHADOW_H
#define GX_SHADOW_H

#include <stdint.h>
#include "port/gx_dedup_core.h"   /* the decision core (static inline): the plain BP / CP / XF compare is made in the caller, no call */

#ifdef __cplusplus
extern "C" {
#endif

extern PortGxDdShadow __PortGXSh;                /* the decision state; read only through the core's functions */
extern uint8_t __PortGXShFast;                  /* mode 1 without counters, census or verify, and live: the wrappers decide inline (gx_port.h) */
extern uint8_t __PortGXShLive;                  /* the shadow is deciding (switch on, the FIFO writes the staging buffer) */
int __PortGXShBp(uint32_t rv);                  /* 1: this BP write may be left out (and is left out: drop mode); else it is written */
int __PortGXShCp(uint32_t reg, uint32_t v);     /* the same for a CP register write */
int __PortGXShXf(uint32_t addr, uint32_t v);    /* ... an XF register write (addr: 0x1000 + register) */
int __PortGXShXm(uint32_t hdr, const float* m, uint32_t n, int skip3); /* ... an XF matrix load (hdr: the command's header word) */
void __PortGXShXmForget(void);                  /* an indexed XF load wrote matrix memory the shadow cannot see */
void __PortGXShListCall(const void* list, uint32_t nbytes); /* GXCallDisplayList: forgets everything unless the front end proved this list state-free */
void __PortGXShList(int recording);              /* GXCallDisplayList (0) / GXBeginDisplayList (1: lists with registers exist from now on) */
void __PortGXShInitDone(void);                  /* the end of GXInit: its direct writes are not in the shadow */

#ifdef __cplusplus
}
#endif
#endif
