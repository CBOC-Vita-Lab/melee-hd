// gxm_msaa_policy.h: how many samples each scene gets. Auto 60 takes 4x only where it cannot cost its 60 pictures a second; Max Quality holds 4x unless that costs too much.
#include "../gxm/gxm_msaa_policy.h"
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <string>
using namespace vgx::gxm;
static int fails = 0;
#define CHECK(c, ...) do { const bool ok_ = (c); if (!ok_) ++fails; std::printf("%s ", ok_ ? "ok  " : "FAIL"); std::printf(__VA_ARGS__); std::printf("\n"); } while (0)

static float g_real4 = MsaaPolicy::kScale4;        // what 4x really costs on this "console"
struct Seen { int steps = 0, ups = 0, late = 0; };
// `n` pictures of a scene that costs `at2` ms at 2x (as the GPU reports them: three pictures after they were asked for); the level at the end
template <class F> static int runf(MsaaPolicy& p, int n, Seen* s, F at2) {
    int inflight[3] = {p.level, p.level, p.level};
    for (int i = 0; i < n; ++i) {
        const int was = p.level, drawn = inflight[i % 3];
        inflight[i % 3] = was;
        const float ms = at2(i) * (drawn == 4 ? g_real4 : 1.f);
        if (s && ms > 16.6f) ++s->late;
        p.picture(ms, drawn);
        if (p.level != was && s) { ++s->steps; if (p.level > was) ++s->ups; }
    }
    return p.level;
}
static int run(MsaaPolicy& p, float at2, int n, Seen* s = nullptr) { return runf(p, n, s, [&](int) { return at2; }); }

int main() {
    const uint32_t bf4 = MsaaMatchId(31, 4, 4), bf2 = MsaaMatchId(31, 2, -1), fd4 = MsaaMatchId(32, 4, 4), menu = MsaaScreenId(1), css = MsaaScreenId(8);
    CHECK(MsaaMatchId(31, 2, 255) == bf2, "no items: -1 or the game's own byte 255, the same scene");
    {   // Auto 60 when it has to wait for a measurement (start4 off)
        auto P = std::make_unique<MsaaPolicy>(); MsaaPolicy& p = *P;
        Seen s;
        CHECK(p.enter(bf4) == 2 && run(p, 8.2f, 6000, &s) == 2 && s.steps == 0, "Auto 60, a stage never seen: 2x for the whole match, however light");
        CHECK(p.enter(css) == 2, "... a menu");
        CHECK(p.enter(bf4) == 4 && run(p, 8.2f, 6000, &s) == 4 && s.steps == 0, "... the next match there: 4x from its first picture to its last");
        p.enter(css);
        CHECK(p.enter(bf2) == 4, "... and a smaller match there as well");
        p.enter(css);
        CHECK(p.enter(fd4) == 2 && run(p, 12.4f, 6000, &s) == 2, "a stage that takes 12.4 ms at 2x: 2x");
        p.enter(css);
        CHECK(p.enter(fd4) == 2 && run(p, 8.f, 6000) == 2, "... the next match there too");
        p.enter(css);
        CHECK(p.enter(fd4) == 2, "... and after a light match still: the worst visit counts");
        p.enter(css);
        CHECK(p.enter(MsaaMatchId(32, 2, -1)) == 2 && run(p, 7.f, 3000) == 2 && p.enter(css) && p.enter(MsaaMatchId(32, 2, -1)) == 4, "... but two players there are measured for themselves, and get 4x");
        CHECK(p.enter(menu) == 2 && run(p, 6.f, 1000) == 2 && p.enter(css) && p.enter(menu) == 2, "a visit too short to judge: nothing is concluded");
        // kept on the card
        std::string t(8192, '\0'); t.resize(p.text(&t[0], t.size()));
        auto Q = std::make_unique<MsaaPolicy>(); MsaaPolicy& q = *Q;
        CHECK(q.read(t.c_str()) && q.enter(bf4) == 4 && q.enter(css) && q.enter(fd4) == 2, "the next start of the game knows all that (%u characters)", static_cast<unsigned>(t.size()));
        auto R = std::make_unique<MsaaPolicy>();
        CHECK(!R->read("melee-hd msaa 0\n011f0405 4 0 80\n") && R->enter(bf4) == 2, "results of another version are dropped");
        CHECK(R->read("melee-hd msaa 1\nzz\n011f0405 7 0 80\n011f0405 4 9 80\n\n00000000 4 0 1\n011f0405 4 0") && R->enter(css) && R->enter(bf4) == 2, "a damaged file: bad lines are left out");
        auto N = std::make_unique<MsaaPolicy>(); N->maxLevel = 2;
        CHECK(N->idle() && N->enter(bf4) == 2 && run(*N, 5.f, 6000) == 2 && N->enter(css) == 2 && N->enter(bf4) == 2, "without the 4x memory: 2x, and nothing to measure");
    }
    {   // Auto 60: a scene at 4x that turns out too heavy
        auto P = std::make_unique<MsaaPolicy>(); MsaaPolicy& p = *P;
        p.enter(bf4); run(p, 8.f, 3000); p.enter(css); p.enter(bf4); run(p, 8.f, 3000);
        Seen s;
        CHECK(run(p, 15.f, 600, &s) == 2 && s.steps == 1 && s.late <= 5, "a sudden 18 ms at 4x: 2x after %d late pictures", s.late);
        p.enter(css);
        CHECK(p.enter(bf4) == 2 && p.enter(css) && p.enter(MsaaMatchId(31, 5, 4)) == 2, "... remembered, also for a busier match");
        CHECK(p.enter(css) && p.enter(bf2) == 4 - 2, "... and a quieter one starts at 2x until it has been measured itself");
        run(p, 7.f, 3000); p.enter(css);
        CHECK(p.enter(bf2) == 4, "... which gives it 4x again");
        p.enter(css); p.enter(bf4); run(p, 8.f, 3000); p.enter(css);
        CHECK(p.enter(bf4) == 4 && run(p, 15.f, 600) == 2 && p.enter(css) && p.enter(bf4) == 2 && run(p, 6.f, 9000) == 2 && p.enter(css) && p.enter(bf4) == 2, "one second try after a light match, and no third");
        s = Seen{};
        auto Q = std::make_unique<MsaaPolicy>(); MsaaPolicy& q = *Q;
        q.enter(bf4); run(q, 8.f, 3000); q.enter(css); q.enter(bf4); run(q, 8.f, 200);
        CHECK(runf(q, 4000, &s, [](int i) { return i % 120 == 7 ? 20.f : 8.f; }) == 4, "a single long picture now and then (a load) is no reason to step");
        s = Seen{};
        CHECK(runf(q, 4000, &s, [](int i) { return 8.f + 2.7f * static_cast<float>(i) / 2000.f; }) == 2 && s.late == 0, "a scene that grows heavy slowly leaves 4x before a picture is late (%d late)", s.late);
        auto L = std::make_unique<MsaaPolicy>(); MsaaPolicy& l = *L;
        l.enter(bf4); run(l, 8.f, 3000); l.enter(css); l.enter(bf4);
        CHECK(runf(l, 2000, nullptr, [](int i) { return i < 40 ? 30.f : 8.f; }) == 4, "the heavy pictures behind the loading screen do not count");
    }
    {   // Auto 60, every load and every true price of 4x: never a step up on the screen, at most one step down, and few late pictures that 2x would not have had
        bool up = false, two = false, latePics = false, floor = false;
        int worst = 0;
        for (float real = 1.05f; real < 1.61f; real += 0.05f)
            for (float base = 4.f; base < 16.f; base += 0.5f) {
                g_real4 = real;
                auto P = std::make_unique<MsaaPolicy>();
                unsigned rnd = 12345;
                int lateAll = 0;
                for (int visit = 0; visit < 12; ++visit) {
                    P->enter(css); P->enter(bf4);
                    Seen s;
                    int plain = 0;
                    runf(*P, 4000, &s, [&](int i) {
                        rnd = rnd * 1103515245u + 12345u;
                        const float wave = 1.f + 0.12f * static_cast<float>((i / 300) % 3) + 0.04f * static_cast<float>(rnd >> 16 & 7) / 7.f;     // busy and quiet stretches of a match
                        const float ms = base * wave;
                        if (ms > 16.6f) ++plain;
                        return ms;
                    });
                    if (s.ups) up = true;
                    if (s.steps > 1) two = true;
                    if (P->level < 2) floor = true;
                    lateAll += s.late - plain > 0 ? s.late - plain : 0;
                }
                if (lateAll > worst) worst = lateAll;
                if (lateAll > 12) latePics = true;
            }
        g_real4 = MsaaPolicy::kScale4;
        CHECK(!up, "any load, any price of 4x from 1.05 to 1.6: never a step up while the scene is shown");
        CHECK(!two && !floor, "... at most one step in a visit, never under 2x");
        CHECK(!latePics, "... and over twelve matches at most %d pictures later than 2x would have been", worst);
    }
    {   // Auto 60 as it ships: every scene starts at 4x
        auto P = std::make_unique<MsaaPolicy>(); MsaaPolicy& p = *P; p.start4 = true;
        Seen s;
        CHECK(p.enter(bf4) == 4 && run(p, 7.7f, 3000, &s) == 4 && s.steps == 0, "Auto 60 starting at 4x: Battlefield from the first picture to the last");
        CHECK(p.enter(fd4) == 4 && run(p, 11.2f, 3000, &s) == 4 && s.steps == 0, "... Final Destination with four players and items too (12.2 ms measured)");
        CHECK(p.enter(MsaaMatchId(5, 4, 4)) == 4 && run(p, 14.f, 3000, &s) == 2 && s.steps == 1, "... down to 2x where it costs the 60");
        CHECK(p.enter(css) == 4 && p.enter(MsaaMatchId(5, 4, 4)) == 2 && p.enter(MsaaMatchId(5, 2, -1)) == 4, "... and that is remembered, for matches as busy as that one");
        std::string t(8192, '\0'); t.resize(p.text(&t[0], t.size()));
        auto Q = std::make_unique<MsaaPolicy>(); Q->start4 = true;
        CHECK(Q->read(t.c_str()) && Q->enter(MsaaMatchId(5, 4, 4)) == 2 && Q->enter(bf4) == 4, "... at the next start of the game as well");
        auto N = std::make_unique<MsaaPolicy>(); N->start4 = true; N->maxLevel = 2;
        CHECK(N->enter(bf4) == 2 && run(*N, 5.f, 3000) == 2, "... and without the 4x memory it is 2x");
        bool up = false, two = false, floor = false;
        int worst = 0, worstVisit = 0;
        for (float real = 1.05f; real < 1.61f; real += 0.05f)
            for (float base = 4.f; base < 16.f; base += 0.5f) {
                g_real4 = real;
                auto F = std::make_unique<MsaaPolicy>(); F->start4 = true;
                unsigned rnd = 777;
                int all = 0;
                for (int visit = 0; visit < 12; ++visit) {
                    F->enter(css); F->enter(bf4);
                    Seen v;
                    int plain = 0;
                    runf(*F, 4000, &v, [&](int i) {
                        rnd = rnd * 1103515245u + 12345u;
                        const float ms = base * (1.f + 0.12f * static_cast<float>((i / 300) % 3) + 0.04f * static_cast<float>(rnd >> 16 & 7) / 7.f);
                        if (ms > 16.6f) ++plain;
                        return ms;
                    });
                    if (v.ups) up = true;
                    if (v.steps > 1) two = true;
                    if (F->level < 2) floor = true;
                    const int more = v.late - plain > 0 ? v.late - plain : 0;
                    all += more;
                    if (more > worstVisit) worstVisit = more;
                }
                if (all > worst) worst = all;
            }
        g_real4 = MsaaPolicy::kScale4;
        CHECK(!up && !two && !floor, "any load, any price: never a step up on the screen, at most one down, never under 2x");
        CHECK(worstVisit <= 60 && worst <= 120, "... and at most %d pictures later than at 2x in a match, %d over twelve", worstVisit, worst);
    }
    {   // Max Quality
        auto P = std::make_unique<MsaaPolicy>(); MsaaPolicy& p = *P; p.quality = true;
        Seen s;
        CHECK(p.enter(1) == 4 && run(p, 10.f, 3000, &s) == 4 && s.steps == 0, "Max Quality: 4x from the first picture, and it stays");
        s = Seen{};
        CHECK(p.enter(2) == 4 && run(p, 13.5f, 3000, &s) == 2 && s.steps == 1, "a scene that 4x takes off 60 and 2x puts back: one step to 2x");
        s = Seen{};
        CHECK(p.enter(3) == 4 && run(p, 20.f, 3000, &s) == 4 && s.steps == 0, "a scene that misses 60 either way keeps 4x");
        s = Seen{};
        CHECK(p.enter(4) == 4 && run(p, 29.f, 3000, &s) == 2 && s.steps == 1, "a scene that 4x takes over two refreshes: 2x");
        CHECK(p.enter(1) == 4, "back in the light scene: 4x at once");
        CHECK(p.enter(2) == 2 && run(p, 13.5f, 3000) == 2, "back in the heavy one: 2x at once, no second try");
        bool under = false, over = false;
        for (float at2 = 4.f; at2 < 60.f; at2 += 0.5f) {
            auto R = std::make_unique<MsaaPolicy>(); R->quality = true;
            for (int visit = 0; visit < 3; ++visit) { R->enter(7); s = Seen{}; if (run(*R, at2, 4000, &s) < 2) under = true; if (s.steps > 1) over = true; }
        }
        CHECK(!under, "Max Quality never goes under 2x, whatever the load");
        CHECK(!over, "at most one step in a visit");
        auto T = std::make_unique<MsaaPolicy>(); T->quality = true; T->enter(1); T->refused(2);
        CHECK(T->level == 2 && T->enter(1) == 2 && run(*T, 8.f, 5000) == 2, "no memory for 4x: it is not asked for again in that scene");
        auto F = std::make_unique<MsaaPolicy>(); F->quality = true;
        for (unsigned id = 1; id < 600; ++id) { F->enter(id); run(*F, 13.5f, 100); }
        CHECK(F->enter(9999) == 4, "more scenes than the table holds: a new one still starts at 4x");
    }
    std::printf("msaa_policy_test: %d failure(s)\n", fails);
    return fails ? 1 : 0;
}
