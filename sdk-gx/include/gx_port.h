/* gx_port.h - what the Dolphin GX SDK sources need from the host build (PORT_GX).
 *
 * Included by sdk/dolphin/src/dolphin/gx/__gx.h and by the GXVert.h inline vertex writers when PORT_GX is defined.
 * The console's write-gather pipe (a store to 0xCC008000) becomes an append to a host buffer
 * (__PortGXFifoPtr, vgx/include/port/gx_fifo.h): every "GXWGFifo.T = x" in the SDK is GX_WGPUT_T(x).
 * Game code that stores to GXWGFifo directly (src/dat_macros.h) must use the same macros.
 */
#ifndef GX_PORT_H
#define GX_PORT_H

#include <stdint.h>
#include "port/gx_fifo.h" /* vgx/include: __PortGXFifo_u8 ... (big-endian append to the stream) */
#include "gx_shadow.h"   /* the game side's shadow of the front end's registers (MELEE_GX_SHADOW) */

#ifdef __cplusplus
extern "C" {
#endif

/* ---- the write-gather pipe ------------------------------------------------------------------------------------ */
#define GX_WGPUT_u8(v) __PortGXFifo_u8((uint8_t)(v))
#define GX_WGPUT_s8(v) __PortGXFifo_s8((int8_t)(v))
#define GX_WGPUT_u16(v) __PortGXFifo_u16((uint16_t)(v))
#define GX_WGPUT_s16(v) __PortGXFifo_s16((int16_t)(v))
#define GX_WGPUT_u32(v) __PortGXFifo_u32((uint32_t)(v))
#define GX_WGPUT_s32(v) __PortGXFifo_s32((int32_t)(v))
#define GX_WGPUT_f32(v) __PortGXFifo_f32((float)(v))


/* ---- batched command writers (the SDK's commands of three or more elements: one room check, one write pointer) ----------
 * Same bytes, same final write pointer as the element-wise macros above (see vgx/include/port/gx_fifo.h, GXV_FIFO_BATCH);
 * the batch is taken only when the whole command ends before the limit, otherwise the element-wise form runs. */
static inline void __PortGXFifo_op_u32(uint8_t op, uint32_t v) {               /* BP register write (0x61) */
    uint8_t* p;
    if (__PortGXFifoRoom(&p, 5)) {
        p = __PortGXPut_u8(p, op);
        __PortGXFifoCommit(__PortGXPut_u32(p, v));
        return;
    }
    __PortGXFifo_u8(op);
    __PortGXFifo_u32(v);
}
static inline void __PortGXFifo_op_u8_u16(uint8_t op, uint16_t v) {            /* GXBegin: vertex format | primitive, count */
    uint8_t* p;
    if (__PortGXFifoRoom(&p, 3)) {
        p = __PortGXPut_u8(p, op);
        __PortGXFifoCommit(__PortGXPut_u16(p, v));
        return;
    }
    __PortGXFifo_u8(op);
    __PortGXFifo_u16(v);
}
extern uint8_t __PortGXNativeXfLive;      /* MELEE_GX_NATIVE_XF: emit native-LE 0x5D XF writes on the top-level linked stream */
void __PortGXFifoWriteBytes(const void* src, uint32_t n);

/* XF load (0x10 BE, or 0x5D native LE when __PortGXNativeXfLive) of floats m[0..n-1]; with `skip3` every fourth float of a 3x4 matrix is left out. */
static inline void __PortGXFifo_xf_f32(uint32_t reg, const float* m, uint32_t n, int skip3) {
    uint8_t* p;
    uint32_t i;
    if (__PortGXShLive && __PortGXShXm(reg, m, n, skip3)) return;   /* (MELEE_GX_SHADOW: the matrix memory already holds these words) */
    if (__PortGXNativeXfLive && n > 0 && n <= 16) {
        const uint16_t addr = (uint16_t) (reg & 0xFFFFu);
        const uint16_t cnt = (uint16_t) n;
        if (__PortGXFifoRoom(&p, 5u + 4u * cnt)) {
            p[0] = 0x5D;
            memcpy(p + 1, &addr, 2);
            memcpy(p + 3, &cnt, 2);
            if (skip3) {
                uint8_t* dst = p + 5;
                for (i = 0; i < n + n / 3; i++) if ((i & 3) != 3) { memcpy(dst, &m[i], 4); dst += 4; }
            } else {
                memcpy(p + 5, m, 4u * cnt);
            }
            __PortGXFifoCommit(p + 5u + 4u * cnt);
            return;
        }
        {
            uint8_t buf[5 + 64];
            buf[0] = 0x5D;
            memcpy(buf + 1, &addr, 2);
            memcpy(buf + 3, &cnt, 2);
            if (skip3) {
                uint8_t* dst = buf + 5;
                for (i = 0; i < n + n / 3; i++) if ((i & 3) != 3) { memcpy(dst, &m[i], 4); dst += 4; }
            } else {
                memcpy(buf + 5, m, 4u * cnt);
            }
            __PortGXFifoWriteBytes(buf, 5u + 4u * cnt);
            return;
        }
    }
    if (__PortGXFifoRoom(&p, 5 + 4 * n)) {
        p = __PortGXPut_u8(p, 0x10);
        p = __PortGXPut_u32(p, reg);
        if (skip3) { for (i = 0; i < n + n / 3; i++) if ((i & 3) != 3) p = __PortGXPut_f32(p, m[i]); }
        else for (i = 0; i < n; i++) p = __PortGXPut_f32(p, m[i]);
        __PortGXFifoCommit(p);
        return;
    }
    __PortGXFifo_u8(0x10);
    __PortGXFifo_u32(reg);
    if (skip3) { for (i = 0; i < n + n / 3; i++) if ((i & 3) != 3) __PortGXFifo_f32(m[i]); }
    else for (i = 0; i < n; i++) __PortGXFifo_f32(m[i]);
}
/* Raw XF word block (count in 1..16): native-LE 0x5D when __PortGXNativeXfLive, else standard BE 0x10. */
static inline void __PortGXFifo_xf_words(uint16_t addr, const void* words, uint16_t count) {
    uint8_t* p;
    uint16_t i;
    if (__PortGXNativeXfLive && count > 0 && count <= 16) {
        if (__PortGXFifoRoom(&p, 5u + 4u * count)) {
            p[0] = 0x5D;
            memcpy(p + 1, &addr, 2);
            memcpy(p + 3, &count, 2);
            memcpy(p + 5, words, 4u * count);
            __PortGXFifoCommit(p + 5u + 4u * count);
            return;
        }
        {
            uint8_t buf[5 + 64];
            buf[0] = 0x5D;
            memcpy(buf + 1, &addr, 2);
            memcpy(buf + 3, &count, 2);
            memcpy(buf + 5, words, 4u * count);
            __PortGXFifoWriteBytes(buf, 5u + 4u * count);
            return;
        }
    }
    {
        const uint32_t reg = (uint32_t) addr | ((uint32_t) (count - 1u) << 16);
        if (__PortGXFifoRoom(&p, 5u + 4u * count)) {
            p = __PortGXPut_u8(p, 0x10);
            p = __PortGXPut_u32(p, reg);
            for (i = 0; i < count; i++) {
                uint32_t v;
                memcpy(&v, (const uint8_t*) words + 4u * i, 4);
                p = __PortGXPut_u32(p, v);
            }
            __PortGXFifoCommit(p);
            return;
        }
        __PortGXFifo_u8(0x10);
        __PortGXFifo_u32(reg);
        for (i = 0; i < count; i++) {
            uint32_t v;
            memcpy(&v, (const uint8_t*) words + 4u * i, 4);
            __PortGXFifo_u32(v);
        }
    }
}

/* ---- register writes through the shadow (gx_shadow.h): a write the front end's register already holds is not written ------------- */
static inline void __PortGXShRas(uint32_t rv) {                       /* BP register write (0x61) */
    if (__PortGXShFast) { if (PortGxDdBp(&__PortGXSh, rv)) return; }
    else if (__PortGXShLive && __PortGXShBp(rv)) return;
    __PortGXFifo_op_u32(0x61, rv);
}
static inline void __PortGXShCpW(uint8_t reg, uint32_t v) {          /* CP register write (0x08) */
    if (__PortGXShFast) { if (PortGxDdCp(&__PortGXSh, reg, v)) return; }
    else if (__PortGXShLive && __PortGXShCp(reg, v)) return;
    __PortGXFifo_op_u8_u32(8, reg, v);
}
static inline void __PortGXShXfW(uint32_t addr, uint32_t v) {        /* XF register write (0x10 or 0x5D), addr = 0x1000 + register */
    if (__PortGXShFast) { if (PortGxDdXf(&__PortGXSh, addr, 1, &v)) return; }
    else if (__PortGXShLive && __PortGXShXf(addr, v)) return;
    if (__PortGXNativeXfLive) { __PortGXFifo_xf_words((uint16_t) addr, &v, 1u); return; }
    __PortGXFifo_op_u32_u32(0x10, addr, v);
}

/* ---- memory: host pointer <-> the "physical" address the GPU registers hold ------------------------------------ */
/* The SDK writes texture / array / display-list / EFB-copy addresses into BP, CP and XF commands. On the console
 * they are physical addresses (cached pointer & 0x3FFFFFFF). On the host the game's memory is registered with the
 * glue (gxglue_add_region) which hands out logical physical addresses below 64 MiB (the registers' 21-bit field). */
uint32_t port_host_to_phys(const void* p);
void* port_phys_to_host(uint32_t phys);
#define GX_PHYS(p) port_host_to_phys((const void*)(p))

/* ---- the CPU-side register files the SDK reads and writes through __piReg / __cpReg / __peReg / __memReg ---------- */
extern volatile uint32_t __PortGXPIRegs[0x400], __PortGXCPRegs[0x400], __PortGXPERegs[0x400], __PortGXMEMRegs[0x400];

/* ---- hooks the SDK calls (implemented in sdk-gx/port/gx_fifo_gc.cpp / gx_glue.cpp) ------------------------------- */
void __PortGXFifoFlush(void);              /* GXFlush: hand the bytes written so far to the renderer */
uint32_t __PortGXPeekARGB(uint16_t x, uint16_t y);
uint32_t __PortGXPeekZ(uint16_t x, uint16_t y);
int __PortGXFifoOverflowed(void);          /* the display list being recorded overflowed (GXEndDisplayList) */
void __PortGXFifoCopyHook(void);              /* GXCopyDisp: the platform's say about the picture the copy finishes (gxglue_set_copy_hook) */
/* GPU skinning side channel (gx_fifo_gc.c; vgx/vgx/src/vgx_skin.h): the mode word (XF register 0x1007: 0 off, 1 / 2 / 4 = bones a slot),
 * one slot's table entry (`n` floats into normal matrix memory at slot row `row` = 3 x slot), and one 3x4 bone matrix into virtual bone bank
 * XF 0x0800..0x0AFF (bone `bone` 0..63 at 0x0800 + 12 * bone). */
void __PortGXSkinMode(uint32_t n);
void __PortGXSkinSlot(uint32_t row, const float* words, uint32_t n);
void __PortGXSkinBone(uint32_t bone, const float* mtx12);

#ifdef __cplusplus
}
#endif
#endif
