// SPDX-License-Identifier: GPL-3.0-or-later
// gx_free_slots.h (the empty frame buffers between the back end and the front end) and gx_ring_limit.h (the native packet segments' limit).
#include "../../../sdk-gx/port/gx_free_slots.h"
#include "../../../sdk-gx/port/gx_ring_limit.h"

#include <atomic>
#include <cstdio>
#include <thread>

static int bad;
#define CHECK(c, ...) do { if (!(c)) { ++bad; std::printf("FAIL %d: ", __LINE__); std::printf(__VA_ARGS__); std::printf("\n"); } } while (0)

struct Buf { int id = 0; std::atomic<int> owner{0}; };

// The hand-over as gx_glue.cpp does it: a job ring one way, the free slots the other; no buffer may be in two hands at once.
static void Stress(bool newest, unsigned depth, unsigned pictures, unsigned long long* reuse) {
    gxglue::FreeSlots<Buf, 8> slots;
    Buf bufs[6];
    Buf* jobs[8] = {};
    std::atomic<uint32_t> freeHead{0}, jobHead{0};
    for (unsigned i = 0; i < depth; ++i) { bufs[i].id = static_cast<int>(i); slots.Put(&bufs[i]); }
    freeHead = depth;
    std::atomic<int> clash{0}, none{0};
    std::thread be([&] {
        for (uint32_t t = 0; t < pictures; ++t) {
            while (jobHead.load(std::memory_order_acquire) == t) std::this_thread::yield();
            Buf* b = jobs[t & 7];
            if (b->owner.exchange(2) != 1) ++clash;
            if (b->owner.exchange(0) != 2) ++clash;
            slots.Put(b);
            freeHead.fetch_add(1, std::memory_order_release);
        }
    });
    int last = -1;
    for (uint32_t t = 0; t < pictures; ++t) {
        while (freeHead.load(std::memory_order_acquire) == t) std::this_thread::yield();
        Buf* b = slots.Take(newest && (t & 64) == 0 ? true : newest);   // (the order may change at any time)
        if (!b) { ++none; break; }
        if (b->owner.exchange(1) != 0) ++clash;
        if (b->id == last) ++*reuse;
        last = b->id;
        jobs[t & 7] = b;
        jobHead.store(t + 1, std::memory_order_release);
    }
    if (none) jobHead.store(pictures);
    be.join();
    CHECK(!clash, "a buffer in two hands %d times", clash.load());
    CHECK(!none, "a counted buffer was not there");
}

int main() {
    Buf a, b, c;
    a.id = 1; b.id = 2; c.id = 3;
    gxglue::FreeSlots<Buf, 8> s;
    s.Put(&a); s.Put(&b); s.Put(&c);
    CHECK(s.Take(true) == &c, "newest first");
    CHECK(s.Take(false) == &a, "oldest first");
    s.Put(&a);
    CHECK(s.Take(false) == &b, "oldest after reuse of a slot");
    CHECK(s.Take(true) == &a, "last one");
    CHECK(s.Take(true) == nullptr, "empty");
    unsigned long long same = 0, dummy = 0;
    Stress(true, 3, 20000, &same);
    Stress(false, 3, 20000, &dummy);
    Stress(true, 1, 2000, &dummy);
    Stress(false, 6, 20000, &dummy);

    GxRingLimit r;
    const uint32_t cap = 2u << 20;
    gx_ring_set(&r, cap, 0);
    CHECK(r.limit == cap && !gx_ring_switch(&r, cap - 100, 100) && gx_ring_switch(&r, cap - 100, 104), "off = the whole segment");
    gx_ring_set(&r, cap, 384);
    CHECK(r.limit == (384u << 10) && gx_ring_switch(&r, 384u << 10, 4) && !gx_ring_switch(&r, 0, 1u << 20), "fixed; a big packet gets an empty segment");
    gx_ring_set(&r, cap, 1);
    CHECK(r.limit == GX_RING_MIN, "never under the minimum");
    gx_ring_set(&r, cap, 9999);
    CHECK(r.limit == cap, "never over the segment");
    gx_ring_set(&r, cap, -1);
    for (int i = 0; i < 200; ++i) gx_ring_picture(&r, 200u << 10);
    CHECK(r.limit == (320u << 10), "automatic: 1.5 pictures, got %u KiB", r.limit >> 10);
    gx_ring_picture(&r, 1500u << 10);
    CHECK(r.limit == cap, "a loading picture opens it at once");
    for (int i = 0; i < 200; ++i) gx_ring_picture(&r, 100u << 10);
    CHECK(r.limit == (192u << 10), "and it closes again, got %u KiB", r.limit >> 10);
    std::printf("mem_ring_test: %s\n", bad ? "FAILED" : "ok");
    return bad != 0;
}
