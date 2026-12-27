// vgx_stagelook.h (which samples a stage gets, the load window) and the level-0 conversions of GXV_AUTOMIP_FORMATS (vgx_automip.h).
// g++ -std=c++17 -I vgx/vgx/src -I vgx/include vgx/vgx/tests/stagelook_test.cpp -o /tmp/stagelook && /tmp/stagelook
#include "vgx_automip.h"
#include "vgx_stagelook.h"
#include <cstdio>
static int g_bad;
#define CHECK(...) do { if (!(__VA_ARGS__)) { ++g_bad; std::printf("FAIL line %d: %s\n", __LINE__, #__VA_ARGS__); } } while (0)
int main() {
    using namespace vgx;
    // off, and every picture the player chose: never touched
    for (int base : {1, 2, 4}) for (int st : {0, 2, 31}) CHECK(stagelook::Samples(0, base, 4, st) == base);
    for (int mode : {1, 4}) for (int st : {0, 2, 31}) { CHECK(stagelook::Samples(mode, 1, 4, st) == 1); CHECK(stagelook::Samples(mode, 4, 4, st) == 4); }
    CHECK(stagelook::Samples(1, 2, 4, 31) == 4);
    CHECK(stagelook::Samples(1, 2, 4, 2) == 2);   // Fountain of Dreams is never raised by the table
    CHECK(stagelook::Samples(4, 2, 4, 2) == 4);   // ... only by the A/B arm
    CHECK(stagelook::Samples(4, 2, 4, 0) == 2);   // menus
    CHECK(stagelook::Samples(4, 2, 2, 31) == 2);  // a platform without 4 samples
    // the load window: closed in menus, open for n pictures from the match's entry, closed again after it is left
    CHECK(!stagelook::Loading(100, 60));
    stagelook::Enter(31, 4, 0);
    CHECK(stagelook::Loading(1000, 60)); CHECK(stagelook::Loading(1059, 60)); CHECK(!stagelook::Loading(1060, 60)); CHECK(stagelook::Loading(1060, 300));
    stagelook::Enter(0, 0, 0);
    CHECK(!stagelook::Loading(1070, 300));
    stagelook::Enter(31, 4, 0); // the same stage again is a new load
    CHECK(stagelook::Loading(5000, 60));
    // conversions: every 16-bit word is the bit replica it came from, I8 is (I, I)
    std::vector<uint8_t> w(2 * 65536);
    for (uint32_t v = 0; v < 65536; ++v) { w[v * 2] = static_cast<uint8_t>(v); w[v * 2 + 1] = static_cast<uint8_t>(v >> 8); }
    std::vector<uint8_t> a = w, b = w;
    automip::Unpack16(a, true); automip::Unpack16(b, false);
    for (uint32_t v = 0; v < 65536 && g_bad < 5; ++v) {
        const uint8_t *p = &a[v * 4], *q = &b[v * 4];
        CHECK(static_cast<uint32_t>((p[0] >> 3) << 11 | (p[1] >> 3) << 6 | (p[2] >> 3) << 1 | p[3] >> 7) == v && (p[0] & 7) == p[0] >> 5 && (p[3] == 0 || p[3] == 255));
        CHECK(static_cast<uint32_t>((q[0] >> 4) << 12 | (q[1] >> 4) << 8 | (q[2] >> 4) << 4 | q[3] >> 4) == v && q[1] % 17 == 0);
    }
    CHECK(automip::Opaque16({1, 0, 0x3F, 7}, true)); CHECK(!automip::Opaque16({1, 0, 0x3E, 7}, true));
    CHECK(automip::Opaque16({0xF, 0, 0x3F, 7}, false)); CHECK(!automip::Opaque16({0xF, 0, 0x37, 7}, false));
    std::vector<uint8_t> i8 = {0, 7, 255};
    automip::I8ToLA88(i8);
    CHECK(i8 == std::vector<uint8_t>{0, 0, 7, 7, 255, 255}); CHECK(!automip::OpaqueLA88(i8)); CHECK(automip::OpaqueLA88({3, 255}));
    if (g_bad) std::printf("stagelook_test: %d FAILED\n", g_bad); else std::printf("stagelook_test: ok\n");
    return g_bad != 0;
}
