// The front end's block store (vgx_fe_keep.h) and cells (vgx_fe_order.h) against plain models, with random work.
//   g++ -O2 -std=gnu++17 -fsanitize=address,undefined -Ivgx/vgx/src vgx/tests/vgx_fe_keep.cpp -o /tmp/vgx_fe_keep && /tmp/vgx_fe_keep
#include "vgx_fe_keep.h"
#include "vgx_fe_order.h"
#include <cstdio>
#include <map>
#include <random>
#include <set>
#include <vector>

using namespace vgx;
static int bad = 0;
#define CHECK(c) do { if (!(c)) { if (++bad < 10) std::printf("line %d: %s\n", __LINE__, #c); } } while (0)

int main() {
    std::mt19937 rng(7);
    fekeep::Store st;
    struct Held { uint16_t id; std::vector<float> v; uint8_t tag; uint32_t serial; };
    std::vector<Held> held;
    std::set<uint32_t> dead; // serials whose block went away
    std::map<uint32_t, uint16_t> alive;
    long made = 0, shared = 0, full = 0;
    for (int it = 0; it < 400000; ++it) {
        if (it == 250000) { // a scene ends
            for (Held& h : held) dead.insert(h.serial);
            held.clear();
            alive.clear();
            st.Drop();
            CHECK(st.Live() == 0);
        }
        if (held.size() < 1500 && (held.empty() || rng() % 100 < 55)) {
            const uint32_t n = 1 + rng() % fekeep::kMaxWords;
            Held h;
            // (half of the time a block that is held already, or one that differs from it in one bit)
            if (!held.empty() && rng() % 2) {
                const Held& o = held[rng() % held.size()];
                h.v = o.v; h.tag = o.tag;
                if (rng() % 4 == 0) { uint32_t w; float& f = h.v[rng() % h.v.size()]; std::memcpy(&w, &f, 4); w ^= 1u << (rng() % 32); std::memcpy(&f, &w, 4); }
                else if (rng() % 8 == 0) h.tag ^= 1;
            } else {
                h.v.resize(n);
                for (float& f : h.v) f = static_cast<float>(rng() % 16);
                h.tag = rng() % 8 == 0 ? 2 : 0;
            }
            h.id = st.Intern(h.v.data(), static_cast<uint32_t>(h.v.size()), h.tag);
            if (!h.id) { ++full; continue; }
            h.serial = st.At(h.id).serial;
            CHECK(!dead.count(h.serial));
            const bool known = alive.count(h.serial) != 0;
            known ? ++shared : ++made;
            alive[h.serial] = h.id;
            held.push_back(std::move(h));
        } else {
            const size_t i = rng() % held.size();
            const Held h = held[i];
            held[i] = held.back();
            held.pop_back();
            st.Release(h.id);
            bool still = false;
            for (const Held& o : held) still |= o.serial == h.serial;
            if (still) CHECK(st.At(h.id).serial == h.serial);
            else { CHECK(st.At(h.id).serial != h.serial); dead.insert(h.serial); alive.erase(h.serial); }
        }
        if (it % 64 == 0)
            for (const Held& h : held) { // every number still names its words; equal blocks have equal numbers
                CHECK(st.At(h.id).serial == h.serial && st.At(h.id).words == h.v.size() && st.At(h.id).tag == h.tag);
                CHECK(std::memcmp(st.Words(h.id), h.v.data(), h.v.size() * 4) == 0);
            }
    }
    for (size_t i = 0; i < held.size(); ++i)
        for (size_t k = i + 1; k < held.size(); ++k) {
            const bool same = held[i].tag == held[k].tag && held[i].v.size() == held[k].v.size() && std::memcmp(held[i].v.data(), held[k].v.data(), held[i].v.size() * 4) == 0;
            CHECK(same == (held[i].id == held[k].id));
        }
    CHECK(st.Live() == alive.size());

    // cells: vectors that grow, move and go, over switch changes and scene ends
    struct Row { float x[13]; };
    long cells = 0;
    for (int scene = 0; scene < 40; ++scene) {
        feorder::Cells().Reset();
        feorder::Cells().on = scene % 3 != 0;
        std::vector<feorder::Vec<Row>> v;
        for (int it = 0; it < 4000; ++it) {
            if (it == 2000) feorder::Cells().on = !feorder::Cells().on; // (an arm changes in the middle: old cells still go back where they came from)
            const uint32_t r = rng() % 10;
            if (r < 5 || v.empty()) v.emplace_back(1 + rng() % 4, Row{{static_cast<float>(it)}});
            else if (r < 8) { auto& w = v[rng() % v.size()]; const Row f = w[0]; for (uint32_t k = rng() % 200; k; --k) w.push_back(f); }
            else v.erase(v.begin() + static_cast<long>(rng() % v.size()));
            ++cells;
        }
        for (const auto& w : v) for (const Row& q : w) CHECK(q.x[0] == w[0].x[0]);
        std::vector<feorder::Vec<Row>>().swap(v);
    }
    feorder::Cells().Reset();
    // in order: the blocks of a fresh scene follow each other
    feorder::Cells().on = true;
    std::vector<feorder::Vec<Row>> v(600);
    int near = 0;
    for (size_t i = 0; i < v.size(); ++i) { v[i].reserve(3); if (i && reinterpret_cast<char*>(v[i].data()) - reinterpret_cast<char*>(v[i - 1].data()) == 160) ++near; }
    CHECK(near == 599);
    std::vector<feorder::Vec<Row>>().swap(v);
    feorder::Cells().Reset();
    std::printf("blocks: %ld made, %ld shared, %ld refused; cells: %ld steps; %d wrong\n", made, shared, full, cells, bad);
    return bad != 0;
}
