/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test of the Frame Rate 30 input latch (src/pad_latch.h) and of the pacer rule that says when to latch (vita_pace_core.h).
 * Simulates a 30 Hz delivery (two ticks) against a 60 Hz button signal: a 20 ms tap must reach one of the two ticks, ticks must see samples in order,
 * 60 mode never latches, stale latches are dropped, a second thread can store while the game thread takes. */
#include "pad_latch.h"
#include "vita_pace_core.h"

#include <pthread.h>
#include <stdio.h>

static int failures;
#define CHECK(c, ...) do { if (!(c)) { printf("FAIL %s:%d: ", __FILE__, __LINE__); printf(__VA_ARGS__); printf("\n"); ++failures; } } while (0)

static MeleePadLatch L;
static void store(uint64_t t, uint32_t buttons, uint8_t lx)
{
    MeleePadLatchPort p[4]; memset(p, 0, sizeof p);
    p[0].present = 1; p[0].buttons = buttons; p[0].lx = lx; p[0].timestamp = t;
    p[2].present = 1; p[2].buttons = buttons << 1; p[2].lt = 77; p[2].timestamp = t + 5;
    CHECK(melee_pad_latch_store(&L, t, p, 1, 0xAu), "store");
}

/* one 30 Hz game: signal(t) = buttons held at time t; returns what tick A (latched) and tick B (fresh) saw */
static uint32_t signal_at(uint64_t t, uint64_t down_us, uint64_t up_us) { return (t >= down_us && t < up_us) ? 1u : 0u; }

static void* thread_store(void* arg)
{
    int i;
    (void) arg;
    for (i = 0; i < 200000; ++i) {
        MeleePadLatchPort p[4]; memset(p, 0, sizeof p);
        p[0].present = 1; p[0].buttons = (uint32_t) i; p[0].lx = (uint8_t) i; p[0].ly = (uint8_t) i;
        (void) melee_pad_latch_store(&L, 1000, p, 0, 0);
    }
    return NULL;
}

int main(void)
{
    MeleePadLatch got;
    uint64_t base;
    int missed_without = 0, missed_with = 0, trials = 0;

    /* 1. store / take round trip, served once, all fields */
    memset(&L, 0, sizeof L);
    store(1000, 0x10u, 200);
    CHECK(melee_pad_latch_take(&L, 1000 + 16683, &got), "take fresh latch");
    CHECK(got.port[0].present && got.port[0].buttons == 0x10u && got.port[0].lx == 200 && got.port[0].timestamp == 1000, "port 0 fields");
    CHECK(got.port[2].present && got.port[2].buttons == 0x20u && got.port[2].lt == 77 && got.port[2].timestamp == 1005, "port 2 (PS TV pad) fields incl. analog trigger & timestamp");
    CHECK(!got.port[1].present && !got.port[3].present, "unpaired ports stay absent");
    CHECK(got.rear_present && got.rear_mask == 0xAu, "touch-derived 4-zone rear buttons (TR|BR)");
    CHECK(!melee_pad_latch_take(&L, 1000 + 16683, &got), "served once");

    /* 2. stale latch (a stall) is dropped, never replayed */
    store(1000, 1u, 1);
    CHECK(!melee_pad_latch_take(&L, 1000 + MELEE_PAD_LATCH_MAX_AGE_US + 1, &got), "stale latch dropped");
    CHECK(!melee_pad_latch_take(&L, 1000 + 20000, &got), "and gone");
    CHECK(L.expired == 1, "expired counted");

    /* 3. nothing latched (60 mode): take is a no-op and the lock is untouched */
    CHECK(!melee_pad_latch_take(&L, 5000, &got), "no latch at 60");

    /* 4. a newer latch replaces an unconsumed one (no queue) */
    store(1000, 1u, 1); store(17000, 2u, 2);
    CHECK(melee_pad_latch_take(&L, 18000, &got) && got.port[0].buttons == 2u, "newest latch wins");

    /* 5. a busy lock never blocks: consumer reads fresh, producer skips */
    store(1000, 1u, 1);
    CHECK(melee_pad_latch_trylock(&L), "lock");
    CHECK(!melee_pad_latch_take(&L, 2000, &got), "consumer does not wait");
    { MeleePadLatchPort p[4]; memset(p, 0, sizeof p); CHECK(!melee_pad_latch_store(&L, 3000, p, 0, 0), "producer skips"); }
    melee_pad_latch_unlock(&L);
    CHECK(melee_pad_latch_take(&L, 2000, &got), "still there after unlock");

    /* 6. taps: 30 Hz deliveries every 33366 us; tick A at delivery time t reads the latch taken at t-16683, tick B reads fresh at t.
     *    Without the latch both read at t.  Tap lengths 8..30 ms at every phase: with the latch a tap of >= 17 ms is never missed
     *    (without it, any tap that ends before the delivery instant is), and tick B sees newer state than tick A. */
    base = 1000000;
    for (uint64_t len = 8000; len <= 30000; len += 2000) {
        for (uint64_t ph = 0; ph < 33366; ph += 997) {
            uint64_t down = base + 5 * 33366 + ph, up = down + len;
            int seen_without = 0, seen_with = 0;
            memset(&L, 0, sizeof L);
            for (int d = 0; d < 12; ++d) {
                uint64_t t = base + (uint64_t) d * 33366;                 /* delivery instant */
                uint64_t odd = t - 16683;
                MeleePadLatchPort p[4]; memset(p, 0, sizeof p);
                p[0].present = 1; p[0].buttons = signal_at(odd, down, up);
                (void) melee_pad_latch_store(&L, odd, p, 0, 0);
                {
                    uint32_t a = melee_pad_latch_take(&L, t, &got) ? got.port[0].buttons : signal_at(t, down, up);
                    uint32_t b = signal_at(t, down, up);
                    seen_with |= (int) (a | b);
                    seen_without |= (int) signal_at(t, down, up);
                }
            }
            ++trials;
            if (!seen_without) ++missed_without;
            if (!seen_with) ++missed_with;
            if (len >= 17000) CHECK(seen_with, "tap %llu us phase %llu missed with latch", (unsigned long long) len, (unsigned long long) ph);
        }
    }
    printf("taps: %d trials, missed without latch %d, with latch %d\n", trials, missed_without, missed_with);
    CHECK(missed_with < missed_without, "the latch must reduce missed taps");

    /* 7. pacer rule: odd refresh only at div 2, one count past the last delivery */
    {
        MeleePace p; uint32_t vc;
        melee_pace_init(&p, 1);
        p.div = 1; (void) melee_pace_core_due(&p, 100);
        CHECK(!melee_pace_core_odd_refresh(&p, 101), "never at 60");
        melee_pace_init(&p, 1); p.div = 2;
        CHECK(!melee_pace_core_odd_refresh(&p, 100), "not before the anchor");
        (void) melee_pace_core_due(&p, 100);
        CHECK(!melee_pace_core_odd_refresh(&p, 100), "not on the delivery count");
        CHECK(melee_pace_core_odd_refresh(&p, 101), "odd refresh");
        CHECK(melee_pace_core_due(&p, 101) == 0, "not due at the odd refresh");
        CHECK(!melee_pace_core_odd_refresh(&p, 102), "not at the delivery refresh (delivery owed)");
        CHECK(melee_pace_core_due(&p, 102) == 2, "two ticks at the even refresh");
        for (vc = 103; vc < 3700; vc += 2) {
            CHECK(melee_pace_core_odd_refresh(&p, vc), "odd %u", vc);
            CHECK(melee_pace_core_due(&p, vc) == 0, "idle");
            CHECK(melee_pace_core_due(&p, vc + 1) == 2, "delivery");
        }
        p.div = 1;
        CHECK(!melee_pace_core_odd_refresh(&p, p.last_vc + 1), "switching to 60 stops latching at once");
    }

    /* 8. thread safety: a storing thread against takes; every take is a whole sample (buttons == lx == ly) */
    {
        pthread_t th; int takes = 0, torn = 0;
        memset(&L, 0, sizeof L);
        pthread_create(&th, NULL, thread_store, NULL);
        for (int i = 0; i < 400000; ++i) {
            if (melee_pad_latch_take(&L, 1000, &got)) {
                ++takes;
                if (got.port[0].buttons != (uint32_t) got.port[0].lx || got.port[0].lx != got.port[0].ly) {
                    uint32_t b = got.port[0].buttons; if ((b & 0xffu) != got.port[0].lx || got.port[0].lx != got.port[0].ly) ++torn;
                }
            }
        }
        pthread_join(th, NULL);
        printf("threads: %d takes, %d torn, %u stores, %u contended\n", takes, torn, L.stored, L.contended);
        CHECK(torn == 0, "torn samples");
    }

    /* 7. the vblank latch thread's rule (melee_pace_latch_due): one latch per picture, exactly at the odd refresh, whatever the game thread is doing */
    {
        MeleePace p;
        uint32_t hw, deliveries = 0, latches = 0, odd_wrong = 0;
        const int32_t off = 7;                         /* the display clock runs 7 counts ahead of the hardware count (made-up counts) */
        melee_pace_init(&p, 1);
        p.div = 2;
        CHECK(!melee_pace_latch_due(&p, 100, off, 0), "not before the first anchor");
        (void) melee_pace_core_due(&p, 100 + (uint32_t) off);
        for (hw = 101; hw < 101 + 600; ++hw) {
            const uint32_t clk = hw + (uint32_t) off;
            /* the latch thread runs at the vblank BEFORE the game thread's poll of the same count (it is the higher priority one) */
            if (melee_pace_latch_due(&p, hw, off, 0)) {
                ++latches;
                if (((clk - p.last_vc) & 1u) == 0u) ++odd_wrong;
            }
            if (melee_pace_core_due(&p, clk)) ++deliveries;
        }
        CHECK(deliveries == 300 && latches == 300 && odd_wrong == 0, "30 Hz: 300 deliveries, 300 latches, all at the odd refresh (%u/%u/%u)", deliveries, latches, odd_wrong);
        CHECK(!melee_pace_latch_due(&p, 1000, off, 1), "display clock dead (panel off): no latch");
        p.div = 1;
        latches = 0;
        for (hw = 2000; hw < 2200; ++hw) { if (melee_pace_latch_due(&p, hw, off, 0)) ++latches; (void) melee_pace_core_due(&p, hw + (uint32_t) off); }
        CHECK(latches == 0, "60 Hz: never latches (%u)", latches);
        /* a sample taken at the odd vblank is still fresh at the delivery one refresh later (and one late refresh after) */
        store(5000, 0x4u, 9);
        CHECK(melee_pace_latch_due != NULL && melee_pad_latch_take(&L, 5000 + 2 * MELEE_PACE_REFRESH_US, &got), "latch from the odd vblank serves the (even a refresh late) delivery");
    }

    /* 9. Multi-sample LatchTaps(count=4): catches 1-frame taps between reads, picks newest sample, never replays stale taps or post-stall presses */
    {
        uint64_t last_stamp = 0;
        int newest = -1;
        /* Initial poll establishes baseline timestamp 100000 */
        uint32_t b0[4] = { 0u, 0u, 0u, 0u };
        uint64_t t0[4] = { 83333u, 100000u, 66666u, 50000u };
        CHECK(melee_pad_latch_taps(b0, t0, 4, &last_stamp, MELEE_PAD_TAP_MAX_GAP_US, &newest) == 0u && newest == 1 && last_stamp == 100000u,
              "initial baseline picks newest out-of-order");
        /* Next poll at 133333: 1-frame tap (0x4000) arrived at 116667 and released by 133333 (still newer than 100000 -> caught!) */
        uint32_t b1[4] = { 0u, 0x4000u, 0u, 0x8000u /* older <= 100000: ignored! */ };
        uint64_t t1[4] = { 133333u, 116667u, 100000u, 83333u };
        CHECK(melee_pad_latch_taps(b1, t1, 4, &last_stamp, MELEE_PAD_TAP_MAX_GAP_US, &newest) == 0x4000u && newest == 0 && last_stamp == 133333u,
              "1-frame tap caught once, older sample <= last_stamp ignored");
        /* Back-to-back catch-up tick sees the exact same buffer: must NOT replay the tap! */
        CHECK(melee_pad_latch_taps(b1, t1, 4, &last_stamp, MELEE_PAD_TAP_MAX_GAP_US, &newest) == 0u && newest == 0,
              "catch-up tick does not duplicate already-consumed tap");
        /* Suspend / stall gap > 250 ms: older sample in buffer must NOT replay */
        uint32_t b2[4] = { 0u, 0x1000u };
        uint64_t t2[4] = { 133333u + MELEE_PAD_TAP_MAX_GAP_US + 50000u, 133333u + 16667u };
        CHECK(melee_pad_latch_taps(b2, t2, 2, &last_stamp, MELEE_PAD_TAP_MAX_GAP_US, &newest) == 0u && newest == 0,
              "post-stall gap ignores stale taps");
        /* Zero timestamps (simple test stub): graceful newest-only fallback */
        uint32_t bz[2] = { 0x2000u, 0x4000u };
        uint64_t tz[2] = { 0u, 0u };
        CHECK(melee_pad_latch_taps(bz, tz, 2, &last_stamp, MELEE_PAD_TAP_MAX_GAP_US, &newest) == 0x2000u && newest == 0,
              "zero timestamp fallback");
    }

    printf(failures ? "FAILED (%d)\n" : "pad_latch_test: all passed\n", failures);
    return failures != 0;
}
