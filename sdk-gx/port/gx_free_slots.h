// gx_free_slots.h - the empty frame buffers on their way back from the back end to the front end (gx_glue.cpp).
//
// One thread puts, one thread takes, no lock: a slot is filled only by the putting thread (when it finds it empty) and emptied only by the taking
// thread.  The caller already knows that one is there (gx_glue.cpp counts them), so Take always finds one.
// Newest first (MELEE_VGX_FREE_LIFO=1): the buffer the back end has just read is the one most likely still in the L2 cache, so the next picture is written
// into cached lines, and in steady state two of the four buffers circulate instead of all four.  The locked hand-over always did this; the lock-free ring
// that replaced it returned the oldest buffer.  Oldest first (0) is that ring's order.
#pragma once
#include <atomic>
#include <cstdint>

namespace gxglue {
template <class T, unsigned N> class FreeSlots {
public:
    void Put(T* v) {
        for (unsigned i = 0; i < N; ++i) {
            if (slot_[i].load(std::memory_order_acquire) != nullptr) continue;
            stamp_[i] = ++puts_;
            slot_[i].store(v, std::memory_order_release);
            return;
        }
        // (cannot happen: never more buffers than slots)
    }
    T* Take(bool newest) {
        int best = -1;
        for (unsigned i = 0; i < N; ++i) {
            if (slot_[i].load(std::memory_order_acquire) == nullptr) continue;
            if (best < 0 || (newest ? static_cast<int32_t>(stamp_[i] - stamp_[best]) > 0 : static_cast<int32_t>(stamp_[i] - stamp_[best]) < 0)) best = static_cast<int>(i);
        }
        if (best < 0) return nullptr;
        T* const v = slot_[best].load(std::memory_order_relaxed);
        slot_[best].store(nullptr, std::memory_order_release);
        return v;
    }
private:
    std::atomic<T*> slot_[N]{};
    uint32_t stamp_[N]{};
    uint32_t puts_ = 0; // (the putting thread's)
};
} // namespace gxglue
