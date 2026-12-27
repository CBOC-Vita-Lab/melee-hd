// ---- GXV_FE_ORDER (front end; used by vgx_hsdnative.cpp): the native materials' and geometries' small heap blocks laid out in the order they are first drawn in.
//
// A material's variants and a geometry's chunk list are vectors made at their first draw. From the heap they lie wherever a hole is, in a rematch in the holes the last
// match left. Host heap, Fountain of Dreams three times in a row, draws whose next block starts within 2 KiB after the last one's: variants 24-27 % in the first
// match, 11-15 % in the second and third; chunk lists 20-24 %, then 7-12 %. With these cells: 76-83 % and 81-92 %.
// Here they are cut from 128 KiB blocks front to back; the blocks go back to the heap when the scene is left. A freed cell is used again by the next one of
// its size. One thread (the front end). Plain C++: vgx/tests/vgx_fe_keep.cpp runs it.
#pragma once
#include <cstddef>
#include <cstdint>
#include <new>
#include <vector>

namespace vgx::feorder {

class Arena {
public:
    static constexpr size_t kBlock = 128u << 10, kLine = 32, kMaxCell = 8192;
    ~Arena() { Reset(); }
    Arena() = default;
    Arena(const Arena&) = delete;
    Arena& operator=(const Arena&) = delete;
    void* Take(size_t n) { // null: too big for a cell, or no memory (the heap is asked then)
        const size_t lines = (n + kLine - 1) / kLine;
        if (!on || !lines || lines * kLine > kMaxCell) return nullptr;
        if (Free* f = free_[lines - 1]) { free_[lines - 1] = f->next; return f; }
        if (used_ + lines * kLine > room_) {
            char* b = static_cast<char*>(::operator new(kBlock + kLine, std::nothrow));
            if (!b) return nullptr;
            blocks_.push_back(b);
            at_ = b + (kLine - reinterpret_cast<uintptr_t>(b) % kLine) % kLine;
            used_ = 0;
            room_ = kBlock;
        }
        void* const p = at_ + used_;
        used_ += lines * kLine;
        return p;
    }
    bool Give(void* p, size_t n) { // false: not from here
        const char* c = static_cast<const char*>(p);
        for (const char* b : blocks_)
            if (c >= b && c < b + kBlock + kLine) {
                Free* const f = static_cast<Free*>(p);
                Free*& head = free_[(n + kLine - 1) / kLine - 1];
                f->next = head;
                head = f;
                return true;
            }
        return false;
    }
    void Reset() { // only when nothing is held any more
        for (char* b : blocks_) ::operator delete(b);
        blocks_.clear();
        for (Free*& f : free_) f = nullptr;
        used_ = room_ = 0;
    }
    size_t Blocks() const { return blocks_.size(); }
    bool on = false; // new cells only; what was taken is given back whatever it says
private:
    struct Free { Free* next; };
    std::vector<char*> blocks_;
    Free* free_[kMaxCell / kLine] = {};
    char* at_ = nullptr;
    size_t used_ = 0, room_ = 0;
};
inline Arena& Cells() { static Arena& a = *new Arena; return a; } // (never destroyed: the tables that hold its cells are destroyed in an order of their own)

template <typename T> struct Alloc {
    using value_type = T;
    Alloc() = default;
    template <typename U> Alloc(const Alloc<U>&) {}
    T* allocate(size_t n) {
        void* p = Cells().Take(n * sizeof(T));
        return static_cast<T*>(p ? p : ::operator new(n * sizeof(T)));
    }
    void deallocate(T* p, size_t n) { if (!Cells().Give(p, n * sizeof(T))) ::operator delete(p); }
    template <typename U> bool operator==(const Alloc<U>&) const { return true; }
    template <typename U> bool operator!=(const Alloc<U>&) const { return false; }
};
template <typename T> using Vec = std::vector<T, Alloc<T>>;

} // namespace vgx::feorder
