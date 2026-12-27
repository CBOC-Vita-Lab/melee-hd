// Host test of automip::Coverage (vgx_automip.h): coverage correction may raise the alpha of a level, never lower it (Galaxy #56: scaling a
// mostly-opaque cut-out down made opaque texels fail the alpha test - eyelids vanished).
//   g++ -std=c++17 -I vgx/vgx/src -I vgx/include vgx/vgx/tests/automip_coverage_test.cpp -o /tmp/automip_test && /tmp/automip_test
#include "vgx_automip.h"
#include <cstdio>
using Level = std::vector<uint8_t>;

static int fails = 0;
static void Check(bool ok, const char* what) { if (!ok) { std::printf("FAIL: %s\n", what); ++fails; } }
// n texels, the first `opaque` with alpha a1, the rest with a0
static Level Make(size_t n, size_t opaque, uint8_t a1, uint8_t a0) {
    Level l(n * 4, 200);
    for (size_t i = 0; i < n; ++i) l[i * 4 + 3] = i < opaque ? a1 : a0;
    return l;
}

int main() {
    // coverage above 50 %: level 1 covers more than level 0; its opaque texels must stay opaque
    std::vector<Level> lv{Make(64, 48, 255, 0), Make(16, 14, 255, 0)};
    const Level before = lv[1];
    vgx::automip::Coverage(lv);
    Check(lv[1] == before, "opaque texels are not scaled down");
    // thin cut-out fading out in the small level: alpha is raised so that about the same share passes 0.5
    lv = {Make(64, 16, 255, 0), Make(16, 4, 100, 0)};
    vgx::automip::Coverage(lv);
    Check(lv[1][3] >= 128, "faded texels are raised to the test reference");
    Check(lv[1][15 * 4 + 3] == 0, "clear texels stay clear");
    // degenerate inputs
    lv.clear();
    vgx::automip::Coverage(lv);
    lv = {Level{}};
    vgx::automip::Coverage(lv);
    std::printf(fails ? "%d failures\n" : "automip coverage: ok\n", fails);
    return fails ? 1 : 0;
}
