/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Frame Rate 30 input latch.  At 30 a delivery carries two game ticks (two PADRead calls, back to back).  Both would peek the same newest
 * controller state (input at 30 Hz: a tap shorter than 33 ms can be missed, the second tick sees nothing new).  pace.c therefore takes a raw sample
 * at the in-between (odd) refresh (melee_vita_pad_latch) and the first PADRead of the next delivery serves it; the second reads fresh.  Each tick
 * then has its own sample, 16.7 ms apart, in order.  Pure data + a try-lock (no kernel calls) so tests/pad_latch_test.c runs on a PC.
 * Thread safety: producer and consumer only TRY the lock; a consumer that loses reads the controller fresh (as without a latch), a producer that
 * loses skips the latch.  Nothing ever waits.  A latch older than MELEE_PAD_LATCH_MAX_AGE_US is dropped (a stalled frame must not replay old input). */
#ifndef MELEE_HD_PAD_LATCH_H
#define MELEE_HD_PAD_LATCH_H

#include <stdint.h>
#include <string.h>

#define MELEE_PAD_LATCH_PORTS 4
#define MELEE_PAD_LATCH_MAX_AGE_US 40000u   /* ~2.4 refreshes: the odd refresh to the delivery is 1 (up to 3 when one is late) */

typedef struct MeleePadLatchPort {
    uint8_t present;                 /* 1: a sample was taken for this port (else the reader peeks fresh) */
    uint8_t lx, ly, rx, ry, lt, rt;  /* sticks and analog triggers exactly as SceCtrlData reports them */
    uint32_t buttons;                /* SceCtrlData.buttons, the "intercepted" bit included (PADRead neutralises it) */
} MeleePadLatchPort;

typedef struct MeleePadLatch {
    int lock;
    int valid;
    uint64_t at_us;
    uint32_t rear_mask;              /* touch-derived buttons: rear panel halves (bit 0 left, bit 1 right) */
    int rear_present;
    MeleePadLatchPort port[MELEE_PAD_LATCH_PORTS];
    uint32_t stored, taken, expired, contended;
} MeleePadLatch;

static inline int melee_pad_latch_trylock(MeleePadLatch* l) { return !__atomic_exchange_n(&l->lock, 1, __ATOMIC_ACQUIRE); }
static inline void melee_pad_latch_unlock(MeleePadLatch* l) { __atomic_store_n(&l->lock, 0, __ATOMIC_RELEASE); }

/* Producer (any thread).  Replaces an unconsumed latch.  Returns 0 when the lock was busy (nothing stored). */
static inline int melee_pad_latch_store(MeleePadLatch* l, uint64_t now_us, const MeleePadLatchPort ports[MELEE_PAD_LATCH_PORTS],
                                        int rear_present, uint32_t rear_mask)
{
    if (!melee_pad_latch_trylock(l)) { __atomic_fetch_add(&l->contended, 1u, __ATOMIC_RELAXED); return 0; }
    memcpy(l->port, ports, sizeof(l->port));
    l->rear_present = rear_present;
    l->rear_mask = rear_mask;
    l->at_us = now_us;
    l->valid = 1;
    ++l->stored;
    melee_pad_latch_unlock(l);
    return 1;
}

/* Consumer (the game thread's PADRead).  1 = a fresh enough latch was copied to *out and is consumed (served once). */
static inline int melee_pad_latch_take(MeleePadLatch* l, uint64_t now_us, MeleePadLatch* out)
{
    int got = 0;
    if (!__atomic_load_n(&l->valid, __ATOMIC_RELAXED)) return 0;     /* the 60 Hz path: one relaxed load, no lock */
    if (!melee_pad_latch_trylock(l)) return 0;
    if (l->valid) {
        l->valid = 0;
        if (now_us >= l->at_us && now_us - l->at_us <= MELEE_PAD_LATCH_MAX_AGE_US) {
            memcpy(out->port, l->port, sizeof(l->port));
            out->rear_present = l->rear_present;
            out->rear_mask = l->rear_mask;
            ++l->taken;
            got = 1;
        } else {
            ++l->expired;
        }
    }
    melee_pad_latch_unlock(l);
    return got;
}

#endif
