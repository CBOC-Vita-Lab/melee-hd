/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Frame Rate 30 input latch + multi-sample tap latching (ported from Strikers LatchTaps).
 *
 * At 30 a delivery carries two game ticks (two PADRead calls, back to back).  Both would peek the same newest controller state (input at
 * 30 Hz: a tap shorter than 33 ms can be missed, the second tick sees nothing new).  pace.c therefore takes a raw sample at the in-between
 * (odd) refresh (melee_vita_pad_latch, including rear touch) and the first PADRead of the next delivery serves it; the second reads fresh.
 * Pure data + a try-lock (no kernel calls) so tests/pad_latch_test.c runs on a PC.
 *
 * Multi-sample LatchTaps (count=4): peeks up to 4 buffered SceCtrlData samples using their microsecond timeStamp so frame-skip catch-up
 * ticks and 30 Hz never drop a 1-frame tap or duplicate stale edges across pause/suspend stalls. */
#ifndef MELEE_HD_PAD_LATCH_H
#define MELEE_HD_PAD_LATCH_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define MELEE_PAD_LATCH_PORTS 4
#define MELEE_PAD_LATCH_MAX_AGE_US 40000u   /* ~2.4 refreshes: the odd refresh to the delivery is 1 (up to 3 when one is late) */
#define MELEE_PAD_TAP_SAMPLES 4
#define MELEE_PAD_TAP_MAX_GAP_US 250000u    /* 250 ms: ignore older samples after pause/suspend/loading stalls */

typedef struct MeleePadLatchPort {
    uint8_t present;                 /* 1: a sample was taken for this port (else the reader peeks fresh) */
    uint8_t lx, ly, rx, ry, lt, rt;  /* sticks and analog triggers exactly as SceCtrlData reports them */
    uint32_t buttons;                /* SceCtrlData.buttons, the "intercepted" bit included (PADRead neutralises it) */
    uint64_t timestamp;              /* SceCtrlData.timeStamp (microseconds) for LatchTaps handoff */
} MeleePadLatchPort;

typedef struct MeleePadLatch {
    int lock;
    int valid;
    uint64_t at_us;
    uint32_t rear_mask;              /* raw 4-quadrant rear touch mask (bits 0..3: TL, TR, BL, BR) */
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

/* Multi-sample LatchTaps(count=4) ported from Strikers np_controls.h:
 * Given `count` buffered SceCtrlData samples (in any order, with microsecond `stamps`):
 *   - Picks the newest sample index (`*out_newest`) for analog sticks/triggers.
 *   - Returns newest's buttons OR every button down in any sample strictly newer than `*last_stamp`,
 *     unless the gap `stamps[newest] - *last_stamp > max_gap_us` (suspend/loading stall: never replay old presses).
 *   - Advances `*last_stamp` to `stamps[newest]` (if non-zero). */
static inline uint32_t melee_pad_latch_taps(
    const uint32_t* buttons, const uint64_t* stamps, int count,
    uint64_t* last_stamp, uint64_t max_gap_us, int* out_newest)
{
    int i, newest = 0;
    uint32_t out;
    uint64_t since;
    int gap;
    if (count <= 0 || buttons == NULL || stamps == NULL) {
        if (out_newest != NULL) *out_newest = 0;
        return 0u;
    }
    for (i = 1; i < count; ++i) {
        if (stamps[i] > stamps[newest])
            newest = i;
    }
    if (out_newest != NULL)
        *out_newest = newest;
    out = buttons[newest];
    if (stamps[newest] == 0u)
        return out;
    since = last_stamp != NULL ? *last_stamp : 0u;
    gap = (max_gap_us != 0u && since != 0u && stamps[newest] > since &&
           (stamps[newest] - since) > max_gap_us);
    if (last_stamp != NULL && since != 0u && !gap) {
        for (i = 0; i < count; ++i) {
            if (i != newest && stamps[i] > since)
                out |= buttons[i];
        }
    }
    if (last_stamp != NULL)
        *last_stamp = stamps[newest];
    return out;
}

#endif
