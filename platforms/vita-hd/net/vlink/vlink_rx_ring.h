// Lock-free single-producer / single-consumer (SPSC) UDP receive ring, arrival clock, and native mutex helper
// shared by Vita Same Wi-Fi (vlink_vita.cpp), Online UDP (np_udp_vita.cpp), OnlineNet I/O worker (np_online.cpp),
// and host unit tests (vlink_io_test.cpp). Header-only so no build-script changes are required.
#ifndef NP_VLINK_RX_RING_H
#define NP_VLINK_RX_RING_H

#include <atomic>
#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#if defined(NP_TARGET_VITA)
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#else
#include <pthread.h>
#include <time.h>
#endif

namespace VLinkIo {

inline uint64_t NowUs() {
#if defined(NP_TARGET_VITA)
    return sceKernelGetProcessTimeWide();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return uint64_t(ts.tv_sec) * 1000000ull + uint64_t(ts.tv_nsec / 1000);
#endif
}

// Lightweight native mutex: SceKernelLwMutexWork on Vita (works safely on native sceKernelCreateThread workers
// without needing a pthread_t TLS block) and pthread_mutex_t on host (ASan/TSan friendly).
class Mutex {
public:
    Mutex() {
#if defined(NP_TARGET_VITA)
        memset(&work_, 0, sizeof work_);
        ready_ = sceKernelCreateLwMutex(&work_, "mlh_nio", SCE_KERNEL_ATTR_THREAD_PRIO, 0, nullptr) >= 0;
        if (!ready_) ready_ = sceKernelCreateLwMutex(&work_, "mlh_nio", 0, 0, nullptr) >= 0;
#else
        ready_ = pthread_mutex_init(&mu_, nullptr) == 0;
#endif
    }
    ~Mutex() {
#if defined(NP_TARGET_VITA)
        if (ready_) sceKernelDeleteLwMutex(&work_);
#else
        if (ready_) pthread_mutex_destroy(&mu_);
#endif
    }
    Mutex(const Mutex&) = delete;
    Mutex& operator=(const Mutex&) = delete;

    void Lock() {
        if (!ready_) return;
#if defined(NP_TARGET_VITA)
        sceKernelLockLwMutex(&work_, 1, nullptr);
#else
        pthread_mutex_lock(&mu_);
#endif
    }
    void Unlock() {
        if (!ready_) return;
#if defined(NP_TARGET_VITA)
        sceKernelUnlockLwMutex(&work_, 1);
#else
        pthread_mutex_unlock(&mu_);
#endif
    }

private:
#if defined(NP_TARGET_VITA)
    alignas(8) SceKernelLwMutexWork work_;
#else
    pthread_mutex_t mu_;
#endif
    bool ready_;
};

class LockGuard {
public:
    explicit LockGuard(Mutex& m) : m_(m) { m_.Lock(); }
    ~LockGuard() { m_.Unlock(); }
    LockGuard(const LockGuard&) = delete;
    LockGuard& operator=(const LockGuard&) = delete;
private:
    Mutex& m_;
};

// Lock-free SPSC packet ring. Capacity MUST be a power of two.
// Producer thread calls Push() exclusively; consumer thread calls Pop() exclusively.
template <uint32_t kCapacity = 128, size_t kMaxBytes = 1500>
class RxRing {
    static_assert((kCapacity & (kCapacity - 1u)) == 0 && kCapacity >= 2, "RxRing capacity must be a power of 2 >= 2");
    static_assert(kMaxBytes > 0 && kMaxBytes <= 65535, "RxRing max bytes out of range");

public:
    struct Slot {
        uint32_t ip;
        uint16_t port;
        uint16_t len;
        uint64_t arrivalUs;
        uint8_t data[kMaxBytes];
    };

    static constexpr uint32_t Capacity = kCapacity;
    static constexpr size_t MaxBytes = kMaxBytes;

    RxRing() : slots_(nullptr), head_(0), tail_(0), dropped_(0), peak_(0) {}
    ~RxRing() { Free(); }
    RxRing(const RxRing&) = delete;
    RxRing& operator=(const RxRing&) = delete;

    bool Alloc() {
        if (slots_) {
            Reset();
            return true;
        }
        slots_ = static_cast<Slot*>(calloc(kCapacity, sizeof(Slot)));
        Reset();
        return slots_ != nullptr;
    }

    void Free() {
        if (slots_) {
            free(slots_);
            slots_ = nullptr;
        }
        Reset();
    }

    bool Allocated() const { return slots_ != nullptr; }

    void Reset() {
        head_.store(0, std::memory_order_relaxed);
        tail_.store(0, std::memory_order_relaxed);
        dropped_.store(0, std::memory_order_relaxed);
        peak_.store(0, std::memory_order_relaxed);
    }

    // Producer only.
    bool Push(uint32_t ip, uint16_t port, const void* data, size_t len, uint64_t arrivalUs) {
        if (!slots_ || !data || len == 0 || len > kMaxBytes) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        const uint32_t head = head_.load(std::memory_order_relaxed);
        const uint32_t tail = tail_.load(std::memory_order_acquire);
        const uint32_t used = head - tail;
        if (used >= kCapacity) {
            dropped_.fetch_add(1, std::memory_order_relaxed);
            return false;
        }
        Slot& s = slots_[head & (kCapacity - 1u)];
        s.ip = ip;
        s.port = port;
        s.len = uint16_t(len);
        s.arrivalUs = arrivalUs;
        memcpy(s.data, data, len);
        head_.store(head + 1u, std::memory_order_release);
        const uint32_t nextUsed = used + 1u;
        uint32_t prevPeak = peak_.load(std::memory_order_relaxed);
        if (nextUsed > prevPeak) peak_.store(nextUsed, std::memory_order_relaxed);
        return true;
    }

    // Consumer only. Returns bytes copied (0 when empty).
    int Pop(uint32_t* ip, uint16_t* port, void* out, size_t capacity, uint64_t* arrivalUs = nullptr) {
        if (!slots_) return 0;
        const uint32_t tail = tail_.load(std::memory_order_relaxed);
        const uint32_t head = head_.load(std::memory_order_acquire);
        if (head == tail) return 0;
        const Slot& s = slots_[tail & (kCapacity - 1u)];
        const size_t n = size_t(s.len) < capacity ? size_t(s.len) : capacity;
        if (n && out) memcpy(out, s.data, n);
        if (ip) *ip = s.ip;
        if (port) *port = s.port;
        if (arrivalUs) *arrivalUs = s.arrivalUs;
        tail_.store(tail + 1u, std::memory_order_release);
        return int(n);
    }

    uint32_t Size() const {
        const uint32_t h = head_.load(std::memory_order_acquire);
        const uint32_t t = tail_.load(std::memory_order_acquire);
        return h - t;
    }
    uint32_t Dropped() const { return dropped_.load(std::memory_order_relaxed); }
    uint32_t Peak() const { return peak_.load(std::memory_order_relaxed); }

private:
    Slot* slots_;
    std::atomic<uint32_t> head_;
    std::atomic<uint32_t> tail_;
    std::atomic<uint32_t> dropped_;
    std::atomic<uint32_t> peak_;
};

}  // namespace VLinkIo

#endif  // NP_VLINK_RX_RING_H
