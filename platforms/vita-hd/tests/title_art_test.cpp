// SPDX-License-Identifier: GPL-3.0-or-later
// Host test of the title art pipeline (title_art_core.h): stamp and plan, the capture trigger, the "is it a title" check, the pictures
// (sizes, PNG validity, determinism), the backdrop and where everything goes.  No console, no game data.
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "title_art_core.h"
#include "title_art_fixture.h"

using namespace melee::titleart;
#define Check(cond, what) do { if (!(cond)) { std::fprintf(stderr, "FAIL (line %d): %s\n", __LINE__, what); std::exit(1); } } while (0)

struct Got { int which; std::vector<uint8_t> png; };
static bool Collect(void* ctx, int which, const uint8_t* png, size_t n) {
    static_cast<std::vector<Got>*>(ctx)->push_back({which, std::vector<uint8_t>(png, png + n)});
    return true;
}
static uint32_t Be32(const uint8_t* p) { return uint32_t(p[0]) << 24 | uint32_t(p[1]) << 16 | uint32_t(p[2]) << 8 | p[3]; }

int main() {
    // ---- stamp
    {
        Check(kCaptureVersion == 3 && kPictureVersion == 2, "capture version 3 (title arcs reach the 16:9 edges), picture version 2 (16:9 + pic0)");
        Stamp s{kCaptureVersion, kPictureVersion, 5239, 0xdeadbeef, true}, t;
        char text[96];
        Check(FormatStamp(s, text, sizeof text) > 0, "format");
        Check(ParseStamp(text, t) && t.capture == kCaptureVersion && t.picture == kPictureVersion && t.icon == 5239 && t.sum == 0xdeadbeef && t.hasSum, "round trip");
        Check(!ParseStamp("junk", t) && !ParseStamp(nullptr, t), "junk is refused");
        Check(ParseStamp("MELEEART capture=1 picture=1 icon=7\n", t) && !t.hasSum, "a stamp without a sum");
    }
    // ---- plan
    {
        Stamp good{kCaptureVersion, kPictureVersion, 100, 7, true};
        Check(Decide(0, true, good, 100, 7) == Plan::kNone, "0 is off");
        Check(Decide(0, false, Stamp{}, -1, 0) == Plan::kNone, "0 is off, even with nothing");
        Check(Decide(2, true, good, 100, 7) == Plan::kCapture, "2 captures every start");
        Check(Decide(1, false, good, 100, 7) == Plan::kCapture, "no capture file: capture");
        Check(Decide(1, true, Stamp{}, 100, 7) == Plan::kCapture, "no stamp: capture");
        Stamp oldCap = good; oldCap.capture = kCaptureVersion - 1;
        Check(Decide(1, true, oldCap, 100, 7) == Plan::kCapture, "older capture version (v1): re-capture");
        Check(Decide(1, true, good, 100, 7) == Plan::kNone, "everything as left: nothing");
        Check(Decide(1, true, good, 101, 7) == Plan::kBuildOnly, "another icon size: build again");
        Check(Decide(1, true, good, -1, 7) == Plan::kBuildOnly, "no icon: build again");
        Check(Decide(1, true, good, 100, 8) == Plan::kBuildOnly, "same size, other bytes: build again");
        Stamp old = good; old.picture = kPictureVersion - 1;
        Check(Decide(1, true, old, 100, 7) == Plan::kBuildOnly, "older picture version: build again");
        BubbleSum a, b;
        const uint8_t x[3] = {1, 2, 3}, y[3] = {1, 2, 4};
        a.File(x, 3); b.File(y, 3);
        Check(a.crc != b.crc, "the checksum sees one changed byte");
        BubbleSum c, d;
        c.File(nullptr, -1); d.File(nullptr, 0);
        Check(c.crc != d.crc, "an unreadable file differs from an empty one");
    }
    // ---- trigger
    {
        TriggerParams def;
        Check(def.minDwell == 0.35 && def.pairGap == 0.25 && def.forceAfter == 0.55, "fast title trigger defaults");
        CaptureTrigger t;
        Check(t.Poll(0, false) == CaptureTrigger::kWait, "not ready: wait");
        Check(t.Poll(10.0, true) == CaptureTrigger::kWait, "just ready: wait");
        Check(t.Poll(10.10, true) == CaptureTrigger::kSample, "first sample 0.25 s before the 0.35 s dwell is over");
        t.Sampled(10.10, -1);
        Check(t.Poll(10.20, true) == CaptureTrigger::kWait, "samples are 0.25 s apart");
        Check(t.Poll(10.35, true) == CaptureTrigger::kSample, "second sample");
        t.Sampled(10.35, 0.5);
        Check(t.Poll(10.35, true) == CaptureTrigger::kCapture, "settled and dwelled: capture");
        t.Captured(false);
        Check(!t.Done(), "a failed capture is tried again");
        Check(t.Poll(10.40, true) == CaptureTrigger::kSample, "after a failure it samples again");
        t.Sampled(10.40, -1);
        Check(t.Poll(10.45, true) == CaptureTrigger::kWait, "waits pairGap after failure sample");
        CaptureTrigger anim;
        Check(anim.Poll(10.0, true) == CaptureTrigger::kWait, "animated title: wait");
        Check(anim.Poll(10.10, true) == CaptureTrigger::kSample, "animated title: first sample");
        anim.Sampled(10.10, -1);
        Check(anim.Poll(10.35, true) == CaptureTrigger::kSample, "animated title: second sample");
        anim.Sampled(10.35, 40.0);
        Check(anim.Poll(10.45, true) == CaptureTrigger::kWait, "moving picture: not yet before forceAfter");
        Check(anim.Poll(10.55, true) == CaptureTrigger::kCapture, "animated title taken after forceAfter (0.55 s)");
        anim.Captured(true);
        Check(anim.Done() && anim.Poll(11.0, true) == CaptureTrigger::kGiveUp, "done after a good capture");
        CaptureTrigger u;
        u.Poll(0, true);
        Check(u.Poll(200, true) == CaptureTrigger::kGiveUp, "gives up after 120 s");
        CaptureTrigger v;
        v.Poll(0, true);
        v.Poll(0.2, false);
        Check(v.Poll(100, true) == CaptureTrigger::kWait, "leaving the scene restarts the dwell");
        TriggerParams p;
        CaptureTrigger w(p);
        for (int i = 0; i < p.maxTries; ++i) { Check(!w.Done(), "tries left"); w.Captured(false); }
        Check(w.Done(), "gives up after maxTries failed captures");
    }
    // ---- sampling
    {
        const auto f = fixture::MakeTitle();
        uint8_t a[kSampleBytes], b[kSampleBytes];
        SampleFrame(f.data(), size_t(kW) * 4, a);
        SampleFrame(f.data(), size_t(kW) * 4, b);
        Check(MeanAbsDiff(a, b, kSampleBytes) == 0, "same frame, no difference");
        const auto g = fixture::MakeTitle(9);
        SampleFrame(g.data(), size_t(kW) * 4, b);
        Check(MeanAbsDiff(a, b, kSampleBytes) > 2.5, "another picture is seen as a change");
    }
    // ---- is it a title
    {
        Check(LooksLikeTitle(fixture::MakeTitle().data(), 4), "the fixture title passes");
        Check(!LooksLikeTitle(fixture::Flat(0).data(), 4), "black fails");
        Check(!LooksLikeTitle(fixture::Flat(128).data(), 4), "flat grey fails (no bars)");
        Check(LooksLikeTitle(fixture::MakeTitle(1, false).data(), 4), "a full-width 16:9 title picture passes");
        Check(!LooksLikeTitle(fixture::MakeTitle(1, false, false).data(), 4), "dark full-width picture fails");
        Check(!LooksLikeTitle(fixture::MakeTitle(1, true, false).data(), 4), "dark picture between bars fails");
        // Dark 3D wireframe tunnel title screen (mean luma ~22, well above 18 floor, strong logo contrast): must pass.
        {
            std::vector<uint8_t> darkWire(size_t(kW) * kH * 4, 0);
            for (int y = 0; y < kH; ++y)
                for (int x = 0; x < kW; ++x) {
                    uint8_t* p = &darkWire[(size_t(y) * kW + x) * 4];
                    p[0] = 14; p[1] = 14; p[2] = 22; p[3] = 255;
                    if (x > 330 && x < 630 && y > 180 && y < 310) { p[0] = 160; p[1] = 150; p[2] = 180; }
                }
            Check(LooksLikeTitle(darkWire.data(), 4), "dark wireframe title (mean ~22) passes relaxed luma floor 18");
        }
        auto flatPic = fixture::MakeTitle();
        for (int y = 0; y < kH; ++y) for (int x = kPicX; x < kPicX + kPicW; ++x) { uint8_t* p = &flatPic[(size_t(y) * kW + x) * 4]; p[0] = p[1] = p[2] = 120; }
        Check(!LooksLikeTitle(flatPic.data(), 4), "a flat fade between bars fails");
        const auto f = fixture::MakeTitle();
        std::vector<uint8_t> rgb(size_t(kW) * kH * 3);
        for (size_t i = 0; i < size_t(kW) * kH; ++i) { rgb[i * 3] = f[i * 4]; rgb[i * 3 + 1] = f[i * 4 + 1]; rgb[i * 3 + 2] = f[i * 4 + 2]; }
        Check(LooksLikeTitle(rgb.data(), 3), "RGB input works too");
    }
    // ---- names
    {
        Check(ValidTitleId("MELEEHD01") && ValidTitleId(kDefaultTitleId) && !ValidTitleId("bad/id") && !ValidTitleId("SHORT") && !ValidTitleId(nullptr), "title ids");
        char t[2][96];
        Check(Targets(kIcon, "ABCD12345", t) == 2 && std::string(t[0]) == "ux0:app/ABCD12345/sce_sys/icon0.png" && std::string(t[1]) == "ur0:appmeta/ABCD12345/icon0.png", "icon targets");
        Check(Targets(kBackground, "ABCD12345", t) == 2 && std::string(t[1]) == "ur0:appmeta/ABCD12345/livearea/contents/bg0.png" &&
              std::string(t[0]) == "ux0:app/ABCD12345/sce_sys/livearea/contents/bg0.png", "bg0 targets (the template's name)");
        Check(Targets(kStartup, "ABCD12345", t) == 2 && std::string(t[1]) == "ur0:appmeta/ABCD12345/livearea/contents/startup.png", "startup targets");
        Check(Targets(kStartup, "ABCD12345", t, false) == 1, "no shell LiveArea folder: the app folder only");
        Check(Targets(kPic0, "ABCD12345", t) == 2 && std::string(t[0]) == "ux0:app/ABCD12345/sce_sys/pic0.png" && std::string(t[1]) == "ur0:appmeta/ABCD12345/pic0.png", "pic0 targets");
        Check(Targets(kPic0, "ABCD12345", t, false) == 2 && std::string(t[1]) == "ur0:appmeta/ABCD12345/pic0.png", "pic0 still goes to appmeta without livearea folder");
        Check(std::string(kTitlePath).find("melee-hd/art/") != std::string::npos, "art folder");
    }
    // ---- the pictures
    {
        Check(kPictureCount == 4, "four pictures (bg0, startup, icon0, pic0)");
        const auto f = fixture::MakeTitle();
        std::vector<Got> a, b;
        int made = 0;
        Check(BuildPictures(f.data(), Collect, &a, &made) && made == kPictureCount && a.size() == size_t(kPictureCount), "four pictures");
        Check(BuildPictures(f.data(), Collect, &b) && a.size() == b.size(), "again");
        const int sizes[kPictureCount][2] = {{840, 500}, {280, 158}, {128, 128}, {960, 544}};
        for (size_t i = 0; i < a.size(); ++i) {
            const auto& p = a[i].png;
            Check(p.size() > 100 && std::memcmp(p.data(), "\x89PNG\r\n\x1a\n", 8) == 0, "PNG signature");
            Check(std::memcmp(p.data() + 12, "IHDR", 4) == 0, "IHDR first");
            Check(Be32(&p[16]) == uint32_t(sizes[a[i].which][0]) && Be32(&p[20]) == uint32_t(sizes[a[i].which][1]), "the template's picture size");
            Check(p[24] == 8 && p[25] == 3, "8-bit palette PNG (the only kind the shell takes for these)");
            Check(a[i].png == b[i].png, "deterministic");
            Check(std::memcmp(p.data() + p.size() - 8, "IEND", 4) == 0, "IEND last");
        }
        Check(a[0].which == kBackground && a[1].which == kStartup && a[2].which == kIcon && a[3].which == kPic0, "order");
        // Verify 16:9 widescreen BuildPictures produces all 4 PNGs at exact sizes too.
        {
            const auto wide = fixture::MakeTitle(3, false, true);
            std::vector<Got> w;
            int wmade = 0;
            Check(BuildPictures(wide.data(), Collect, &w, &wmade) && wmade == kPictureCount && w.size() == size_t(kPictureCount), "16:9 four pictures");
            for (size_t i = 0; i < w.size(); ++i) {
                const auto& p = w[i].png;
                Check(Be32(&p[16]) == uint32_t(sizes[w[i].which][0]) && Be32(&p[20]) == uint32_t(sizes[w[i].which][1]), "16:9 picture size");
                Check(p[24] == 8 && p[25] == 3, "16:9 8-bit palette PNG");
            }
        }
        const auto g = fixture::MakeTitle(5);
        std::vector<Got> c;
        BuildPictures(g.data(), Collect, &c);
        Check(c[2].png != a[2].png, "another capture, another icon");
        // a sink that refuses: counted
        int refused = 1;
        Check(BuildPictures(f.data(), [](void*, int, const uint8_t*, size_t) { return false; }, nullptr, &refused) && refused == 0, "okCount counts accepted pictures");
        // the python reference check of the PNGs is in run_tests.sh (zlib / PIL decode when available)
        if (const char* dir = std::getenv("TITLEART_DUMP")) {
            static const char* names[kPictureCount] = {"bg0.png", "startup.png", "icon0.png", "pic0.png"};
            for (size_t i = 0; i < a.size(); ++i) {
                const std::string path = std::string(dir) + "/" + names[a[i].which];
                if (FILE* o = std::fopen(path.c_str(), "wb")) { std::fwrite(a[i].png.data(), 1, a[i].png.size(), o); std::fclose(o); }
            }
        }
    }
    // ---- the backdrop
    {
        const auto f = fixture::MakeTitle();
        std::vector<uint8_t> a(kBackdropBytes), b(kBackdropBytes);
        Check(BuildBackdrop(f.data(), a.data()) && BuildBackdrop(f.data(), b.data()) && a == b, "backdrop, deterministic");
        long sum = 0;
        for (size_t i = 0; i < a.size(); i += 4) { Check(a[i + 3] == 255, "opaque"); sum += a[i] + a[i + 1] + a[i + 2]; }
        Check(sum / (kBackdropW * kBackdropH) > 90, "the backdrop has the picture in it, not black bars");
        // the bars of the capture do not show: the left edge column is lit (fill), not black
        Check(a[(size_t(136) * kBackdropW) * 4] + a[(size_t(136) * kBackdropW) * 4 + 1] + a[(size_t(136) * kBackdropW) * 4 + 2] > 30, "the side fill is the blurred picture, not the bar");
        // fine detail (a one-pixel line, as text would be) is softened away
        auto g = f;
        for (int x = kPicX + 200; x < kPicX + 400; ++x) { uint8_t* p = &g[(size_t(300) * kW + x) * 4]; p[0] = p[1] = p[2] = 255; }
        std::vector<uint8_t> c(kBackdropBytes);
        BuildBackdrop(g.data(), c.data());
        Check(BackdropDim(0) == 96 && BackdropDim(100) == 62 && BackdropDim(543) == 96 && BackdropDim(32) < 96 && BackdropDim(32) > 62, "dim curve");
    }
    std::puts("title_art_test: all passed");
    return 0;
}
