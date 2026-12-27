/* SPDX-License-Identifier: GPL-3.0-or-later */
/* FPSCR flush-to-zero and default-NaN (bits 24 and 25) for every thread of the Vita build.
 *
 * Why: on the Cortex-A9 a denormal operand or result takes a slow path in the VFP (and the audio mixer's reverb tails, the particle fade-outs and
 * the camera easing all decay through the denormal range); with FZ=1 they are flushed to zero at full speed, and DN=1 makes every NaN result the
 * default NaN (no payload propagation, no extra work).  The NEON unit already behaves this way regardless of the FPSCR.
 * Determinism: the setting is per build and per thread role, identical on every Vita running the same build and config (online is Vita-to-Vita),
 * so the simulation stays deterministic.  It is NOT the GameCube's behaviour for denormals (the host proof in reports/p1-toolchain.md shows
 * whether it changes any state).  config.txt `fpu_fz=0` turns it off (read once by melee_cores_init, before the first thread is placed).
 * Every role thread reaches melee_fpu_thread_init() through melee_cores_place_self; main() calls it for the game thread. */
#ifndef MELEE_HD_VITA_FPU_H
#define MELEE_HD_VITA_FPU_H

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

extern int melee_fpu_fz; /* set by melee_cores_init from config.txt `fpu_fz` (default MELEE_FPU_FZ_DEFAULT) */

static inline void melee_fpu_apply(void)
{
#if defined(__arm__)
    uint32_t v;
    __asm__ volatile("vmrs %0, fpscr" : "=r"(v));
    v |= (1u << 24) | (1u << 25);
    __asm__ volatile("vmsr fpscr, %0" : : "r"(v));
#elif defined(__aarch64__)
    uint64_t v;
    __asm__ volatile("mrs %0, fpcr" : "=r"(v));
    v |= (1ull << 24) | (1ull << 25);
    __asm__ volatile("msr fpcr, %0" : : "r"(v));
#endif
}

static inline void melee_fpu_thread_init(void)
{
    if (melee_fpu_fz) melee_fpu_apply();
}

#ifdef __cplusplus
}
#endif
#endif
