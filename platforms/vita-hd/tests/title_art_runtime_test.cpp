// SPDX-License-Identifier: GPL-3.0-or-later
// The worker (src/title_art.cpp) run as it is against a fake console: a clock that only the worker's sleeps advance, an in-memory card, a
// display whose buffer changes with the clock, a game that enters the title scene at a set time.  One scenario per process: title_art_runtime_test <mode>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <map>
#include <set>
#include <string>
#include <vector>

#include <psp2/appmgr.h>
#include <psp2/display.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include "melee_title_art.h"
#include "title_art_fixture.h"

#define Check(cond, what) do { if (!(cond)) { std::fprintf(stderr, "FAIL (line %d): %s\n", __LINE__, what); std::exit(1); } } while (0)

namespace world {
uint64_t clockUs = 0;
std::map<std::string, std::vector<uint8_t>> files;
struct Handle { std::string path; size_t offset; bool write; };
std::map<int, Handle> handles;
std::vector<std::string> denied;  // path prefixes that cannot be opened for writing
std::vector<std::string> log;
std::set<std::string> directories;
double stopAt = 1e9;                  // the fake run ends here (a worker waiting for a title scene never ends by itself)
struct Stop {};
double titleAt = 5.0, leaveAt = 1e9;   // the game is in the title scene from titleAt to leaveAt
int sceneState = -1;
std::vector<uint8_t> frameA, frameB;   // 1024-pixel pitch (the renderer's), RGBA
std::function<const std::vector<uint8_t>&(double)> content;
std::vector<uint8_t> shown;
unsigned format = 0, pitch = 1024;
unsigned displayQueries = 0, threadsCreated = 0, threadsStarted = 0;
std::string titleId = "MLHD00001";
int titleIdResult = 0;
double Now() { return double(clockUs) / 1e6; }
}  // namespace world

extern "C" { unsigned int _newlib_heap_size_user = 160u * 1024u * 1024u; }
extern "C" int melee_cfg_int(const char* key, int fallback) {
    const char* v = std::getenv(key);
    return v ? std::atoi(v) : fallback;
}
extern "C" void melee_vita_log_info(const char* fmt, ...) {
    char text[400];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    world::log.push_back(text);
}
extern "C" void melee_vita_log_boot(const char* fmt, ...) {
    char text[400];
    va_list args;
    va_start(args, fmt);
    std::vsnprintf(text, sizeof text, fmt, args);
    va_end(args);
    world::log.push_back(text);
}
extern "C" SceUInt64 sceKernelGetProcessTimeWide() { return world::clockUs; }
extern "C" void melee_title_art_scene(int);
extern "C" int sceKernelDelayThread(SceUInt us) {
    world::clockUs += us;
    if (world::Now() >= world::stopAt) throw world::Stop();
    Check(world::clockUs < 400u * 1000000u, "the worker must finish (or give up) within 400 fake seconds");
    const int want = world::Now() >= world::titleAt && world::Now() < world::leaveAt ? 0 : 1;  // GS_TITLE, then a menu
    if (want != world::sceneState) { world::sceneState = want; melee_title_art_scene(want); }
    return 0;
}
extern "C" int sceKernelExitDeleteThread(int) { return 0; }
extern "C" SceUID sceKernelCreateThread(const char* name, SceKernelThreadEntry, int priority, SceSize, SceUInt, int cpu, const void*) {
    Check(std::strcmp(name, "melee_titleart") == 0 && priority == 0xB0 && cpu == 0x70000, "background user priority 0xB0, user cores");
    ++world::threadsCreated;
    return 77;
}
extern "C" int sceKernelStartThread(SceUID, SceSize, void*) { ++world::threadsStarted; return 0; }
extern "C" int sceKernelDeleteThread(SceUID) { return 0; }
extern "C" int sceAppMgrAppParamGetString(int, int param, char* out, SceSize size) {
    Check(param == 12, "the title id is parameter 12");
    if (world::titleIdResult < 0) return world::titleIdResult;
    std::snprintf(out, size, "%s", world::titleId.c_str());
    return 0;
}
extern "C" int sceDisplayWaitVblankStart() { return 0; }
extern "C" int sceDisplayGetFrameBuf(SceDisplayFrameBuf* fb, SceDisplaySetBufSync sync) {
    Check(sync == SCE_DISPLAY_SETBUF_NEXTFRAME, "the next-frame buffer is read");
    ++world::displayQueries;
    world::shown = world::content(world::Now());
    std::memset(fb, 0, sizeof *fb);
    fb->size = sizeof *fb;
    fb->base = world::shown.data();
    fb->pitch = world::pitch;
    fb->pixelformat = world::format;
    fb->width = 960;
    fb->height = 544;
    return 0;
}
extern "C" int sceIoMkdir(const char* path, SceMode) { world::directories.insert(path); return 0; }
extern "C" int sceIoGetstat(const char* path, SceIoStat* st) {
    std::memset(st, 0, sizeof *st);
    if (world::directories.count(path)) { st->st_mode = SCE_S_IFDIR; return 0; }
    auto it = world::files.find(path);
    if (it == world::files.end()) return int(0x80010002u);
    st->st_mode = SCE_S_IFREG;
    st->st_size = it->second.size();
    return 0;
}
static bool Denied(const std::string& path) {
    for (const auto& prefix : world::denied) if (path.rfind(prefix, 0) == 0) return true;
    return false;
}
extern "C" SceUID sceIoOpen(const char* path, int flags, SceMode) {
    static int next = 200;
    const bool write = (flags & SCE_O_WRONLY) != 0;
    if (write) {
        if (Denied(path)) return int(0x80010001u);
        world::files[path].clear();
    } else if (!world::files.count(path)) {
        return int(0x80010002u);
    }
    world::handles[++next] = {path, 0, write};
    return next;
}
extern "C" int sceIoWrite(SceUID fd, const void* data, SceSize n) {
    auto& h = world::handles.at(fd);
    Check(h.write, "only write handles are written");
    auto& file = world::files[h.path];
    file.insert(file.end(), static_cast<const uint8_t*>(data), static_cast<const uint8_t*>(data) + n);
    return int(n);
}
extern "C" int sceIoRead(SceUID fd, void* out, SceSize n) {
    auto& h = world::handles.at(fd);
    const auto& file = world::files.at(h.path);
    const size_t count = std::min<size_t>(n, file.size() - h.offset);
    std::memcpy(out, file.data() + h.offset, count);
    h.offset += count;
    return int(count);
}
extern "C" int sceIoClose(SceUID fd) { Check(world::handles.erase(fd) == 1, "closing an open handle"); return 0; }
extern "C" int sceIoRemove(const char* path) { return world::files.erase(path) ? 0 : int(0x80010002u); }
extern "C" int sceIoRename(const char* from, const char* to) {
    if (!world::files.count(from) || world::files.count(to) || Denied(to)) return int(0x80010011u);  // (the console's rename does not replace)
    world::files[to] = std::move(world::files[from]);
    world::files.erase(from);
    return 0;
}

#include "../src/title_art.cpp"

using namespace melee::titleart;

static std::vector<uint8_t> Pitched(const std::vector<uint8_t>& rgba) {  // 960-wide RGBA to a 1024-pixel pitch
    std::vector<uint8_t> out(size_t(1024) * 4 * kH, 0xEE);
    for (int y = 0; y < kH; ++y) std::memcpy(&out[size_t(y) * 1024 * 4], &rgba[size_t(y) * kW * 4], size_t(kW) * 4);
    return out;
}
static std::vector<uint8_t> Unpitch(const std::vector<uint8_t>& pitched) {
    std::vector<uint8_t> out(kRgbaBytes);
    for (int y = 0; y < kH; ++y) std::memcpy(&out[size_t(y) * kW * 4], &pitched[size_t(y) * 1024 * 4], size_t(kW) * 4);
    return out;
}
static bool Logged(const char* part) {
    for (const auto& line : world::log) if (line.find(part) != std::string::npos) return true;
    return false;
}
static std::vector<std::string> PictureFiles(const std::string& id = "MLHD00001") {
    const std::string app = "ux0:app/" + id + "/sce_sys/", meta = "ur0:appmeta/" + id + "/";
    return {app + "icon0.png", app + "pic0.png", app + "livearea/contents/bg0.png", app + "livearea/contents/startup.png",
            meta + "icon0.png", meta + "pic0.png", meta + "livearea/contents/bg0.png", meta + "livearea/contents/startup.png"};
}
static void Setup(bool liveAreaFolder = true) {
    world::frameA = Pitched(fixture::MakeTitle());
    world::frameB = std::vector<uint8_t>(size_t(1024) * 4 * kH, 0);  // the loading screen
    for (size_t i = 3; i < world::frameB.size(); i += 4) world::frameB[i] = 255;
    world::content = [](double t) -> const std::vector<uint8_t>& { return t >= world::titleAt ? world::frameA : world::frameB; };
    world::files["ux0:app/MLHD00001/sce_sys/icon0.png"] = std::vector<uint8_t>(5239, 1);   // the package's placeholder
    world::files["ur0:appmeta/MLHD00001/icon0.png"] = std::vector<uint8_t>(5239, 1);
    if (liveAreaFolder) world::directories.insert("ur0:appmeta/MLHD00001/livearea/contents");
    melee_title_art_start();  // (as the first scene hook does: the thread is a counter here; the tests call Main themselves)
    world::threadsCreated = world::threadsStarted = 0;
}
static void ExpectEverything(const char* why) {
    for (const auto& path : PictureFiles()) {
        Check(world::files.count(path) && world::files[path].size() > 100, why);
        Check(world::files[path].size() != 5239, "the placeholder was replaced");
        Check(std::memcmp(world::files[path].data(), "\x89PNG", 4) == 0, "a PNG");
    }
    for (const auto& [path, data] : world::files) Check(path.size() < 4 || path.compare(path.size() - 4, 4, ".tmp") != 0, "no temporary file is left");
    Check(world::handles.empty(), "every file is closed");
}
static void ExpectCapture(const std::vector<uint8_t>& frame) {
    Check(world::files.count(kTitlePath) && world::files[kTitlePath].size() == kRgbaBytes, "title.rgba has the exact size");
    Check(world::files[kTitlePath] == Unpitch(frame), "title.rgba is the presented frame, row by row, with the display's pitch dropped");
    Check(world::files.count(kBackdropPath) && world::files[kBackdropPath].size() == kBackdropBytes, "backdrop.rgba is made with it");
}
// A run: the game is in the title scene at titleAt; Main polls.  Resets the world's clock.
static void Run() { world::clockUs = 0; world::sceneState = -1; try { Main(0, nullptr); } catch (const world::Stop&) {} }

int main(int argc, char** argv) {
    Check(argc == 2, "one mode");
    const std::string mode = argv[1];
    unsetenv("MELEE_TITLEART");
    Setup(mode != "no-livearea-folder");
    if (mode == "disabled" || mode == "enabled-start") {
        setenv("MELEE_TITLEART", mode == "disabled" ? "0" : "1", 1);
        // fresh module state: this process has already called start once in Setup (counters reset), so only the enabled path can be seen again via the flag
        world::threadsCreated = 0;
        Check(melee_title_art_ready() == 0, "no capture yet");
        std::puts(("PASS: " + mode).c_str());
        return 0;
    }
    if (mode == "titleart-off-in-worker") {
        setenv("MELEE_TITLEART", "0", 1);
        Run();
        Check(!world::files.count(kTitlePath) && world::displayQueries == 0, "mode 0: no capture, no pictures");
        std::puts("PASS: titleart-off-in-worker");
        return 0;
    }
    if (mode == "first-run" || mode == "write-once" || mode == "package-update" || mode == "same-size-update" || mode == "old-picture-version" || mode == "no-backdrop") {
        Check(melee_title_art_backdrop(nullptr, nullptr) == nullptr && melee_title_art_ready() == 0, "before any capture: no backdrop, the banner stays the fallback");
        if (mode == "first-run") {   // leftovers of an earlier interrupted write in the shell's copy
            world::files["ur0:appmeta/MLHD00001/icon0.png.bak"] = std::vector<uint8_t>(10, 2);
            world::files["ur0:appmeta/MLHD00001/livearea/contents/bg0.png.tmp"] = std::vector<uint8_t>(10, 2);
            world::files["ur0:appmeta/MLHD00001/.melee-art-probe"] = std::vector<uint8_t>();
        }
        Run();
        if (mode == "first-run")
            Check(!world::files.count("ur0:appmeta/MLHD00001/icon0.png.bak") && !world::files.count("ur0:appmeta/MLHD00001/livearea/contents/bg0.png.tmp") &&
                      !world::files.count("ur0:appmeta/MLHD00001/.melee-art-probe"),
                  "stray .tmp / .bak / probe files are cleaned after a successful write");
        ExpectCapture(world::frameA);
        ExpectEverything("first start makes the pictures");
        Check(world::files.count(kStampPath), "the stamp is written");
        Check(world::clockUs / 1e6 >= 5.3 && world::clockUs / 1e6 < 6.5, "captured quickly once the title scene has dwelled 0.35 s and settled");
        Check(world::directories.count(kArtDir), "the folder is made");
        Check(Logged("captured") && Logged("8 of 8 picture files written") && Logged("4 of 4 pictures made"), "one line each for the capture and the pictures");
        Check(world::files["ux0:app/MLHD00001/sce_sys/icon0.png"] == world::files["ur0:appmeta/MLHD00001/icon0.png"], "app folder and shell cache get the same icon");
        Check(melee_title_art_ready() == 1, "ready after the capture");
        {   // the backdrop API
            int w = 0, h = 0;
            const uint8_t* bd = melee_title_art_backdrop(&w, &h);
            Check(bd && w == kBackdropW && h == kBackdropH && std::memcmp(bd, world::files[kBackdropPath].data(), kBackdropBytes) == 0, "the backdrop API returns the file's pixels");
            Check(melee_title_art_backdrop(nullptr, nullptr) == bd, "and the same buffer again (cached)");
            Check(melee_title_art_backdrop_dim(0) == 96 && melee_title_art_backdrop_dim(200) == 62, "dim helper");
        }
        Stamp stamp;
        Check(ParseStamp(std::string(world::files[kStampPath].begin(), world::files[kStampPath].end()).c_str(), stamp) && stamp.capture == kCaptureVersion &&
              stamp.picture == kPictureVersion && stamp.icon == long(world::files["ur0:appmeta/MLHD00001/icon0.png"].size()), "the stamp records the versions and the icon size");
        {
            BubbleSum expect;
            const auto& app = world::files["ux0:app/MLHD00001/sce_sys/icon0.png"];
            const auto& meta = world::files["ur0:appmeta/MLHD00001/icon0.png"];
            expect.File(app.data(), long(app.size()));
            expect.File(meta.data(), long(meta.size()));
            Check(stamp.hasSum && stamp.sum == expect.crc, "the stamp records the checksum of the two icons as written");
        }
        if (mode == "first-run") {
            // Also verify 16:9 widescreen title frames (default install: menus_pillar=0, no pillarbox bars).
            const auto wide = fixture::MakeTitle(3, false, true);
            Check(LooksLikeTitle(wide.data(), 4), "16:9 full-width title frame passes LooksLikeTitle");
            Check(!HasPillarBars(wide.data(), 4), "16:9 full-width title frame has no pillarbox bars");
            Check(!LooksLikeTitle(fixture::Flat(128).data(), 4), "flat grey 16:9 frame still rejected");
            Check(!LooksLikeTitle(fixture::MakeTitle(3, false, false).data(), 4), "dark 16:9 frame still rejected");
            {
                std::vector<uint8_t> bdWide(kBackdropBytes);
                Check(BuildBackdrop(wide.data(), bdWide.data()), "16:9 BuildBackdrop succeeds");
                int madeWide = 0;
                Check(BuildPictures(wide.data(), [](void*, int, const uint8_t* png, size_t n) {
                    return n > 100 && std::memcmp(png, "\x89PNG", 4) == 0;
                }, nullptr, &madeWide) && madeWide == kPictureCount, "16:9 BuildPictures produces all 4 PNGs");
            }
            std::puts("PASS: first-run");
            return 0;
        }
        const auto snapshot = world::files;
        world::log.clear();
        world::displayQueries = 0;
        if (mode == "write-once") {
            Run();
            Check(world::files == snapshot && world::displayQueries == 0 && world::log.empty(), "second start: nothing read from the display, nothing written, nothing logged");
            Check(world::clockUs / 1e6 < 1.0, "and the worker decides immediately without waiting for the title scene");
        } else if (mode == "package-update") {  // the package's placeholder is back: made again from the saved capture, no display read
            world::files["ux0:app/MLHD00001/sce_sys/icon0.png"] = std::vector<uint8_t>(5239, 1);
            world::files["ur0:appmeta/MLHD00001/icon0.png"] = std::vector<uint8_t>(5239, 1);
            world::frameA = Pitched(fixture::MakeTitle(9));  // (nothing on the display is read)
            Run();
            Check(world::displayQueries == 0, "rebuilt from title.rgba without reading the display");
            Check(world::files[kTitlePath] == snapshot.at(kTitlePath), "the capture is untouched");
            ExpectEverything("the pictures are rebuilt after a package update");
            Check(world::files["ur0:appmeta/MLHD00001/icon0.png"] == snapshot.at("ur0:appmeta/MLHD00001/icon0.png"), "same capture, same picture (deterministic)");
            Check(world::clockUs / 1e6 >= 0.5 && world::clockUs / 1e6 < 2.0, "rebuilt immediately in the background without waiting for titleAt (5.0 s)");
        } else if (mode == "same-size-update") {  // other pictures of exactly the generated icon's size: the checksum notices
            const size_t size = world::files["ur0:appmeta/MLHD00001/icon0.png"].size();
            world::files["ux0:app/MLHD00001/sce_sys/icon0.png"].assign(size, 7);
            world::files["ur0:appmeta/MLHD00001/icon0.png"].assign(size, 7);
            Run();
            Check(world::displayQueries == 0 && Logged("not the ones made last time"), "rebuilt without the display, one line says why");
            Check(world::files.at("ur0:appmeta/MLHD00001/icon0.png") == snapshot.at("ur0:appmeta/MLHD00001/icon0.png"), "the generated icon is back");
        } else if (mode == "old-picture-version") {
            Stamp old{kCaptureVersion, kPictureVersion - 1, long(snapshot.at("ur0:appmeta/MLHD00001/icon0.png").size())};
            char text[96];
            const int n = FormatStamp(old, text, sizeof text);
            world::files[kStampPath] = std::vector<uint8_t>(text, text + n);
            world::files["ur0:appmeta/MLHD00001/livearea/contents/bg0.png"] = std::vector<uint8_t>(10, 3);
            Run();
            Check(world::displayQueries == 0 && world::files["ur0:appmeta/MLHD00001/livearea/contents/bg0.png"].size() > 100, "an older picture version rebuilds from the capture");
        } else {  // no-backdrop: a capture made before the backdrop existed gets one, nothing else changes
            world::files.erase(kBackdropPath);
            Run();
            Check(world::files.count(kBackdropPath) && world::files[kBackdropPath] == snapshot.at(kBackdropPath), "the backdrop is made from the saved capture");
            Check(world::displayQueries == 0 && world::files[kTitlePath] == snapshot.at(kTitlePath), "no capture");
        }
        std::puts(("PASS: " + mode).c_str());
        return 0;
    }
    if (mode == "force") {
        setenv("MELEE_TITLEART", "1", 1);
        Run();
        const auto first = world::files[kTitlePath];
        world::frameA = Pitched(fixture::MakeTitle(99));
        world::displayQueries = 0;
        setenv("MELEE_TITLEART", "2", 1);
        Run();
        Check(world::displayQueries > 0 && world::files[kTitlePath] != first, "MELEE_TITLEART=2 captures again");
        ExpectCapture(world::frameA);
        ExpectEverything("forced start rewrites the pictures");
        int w, h;
        Check(std::memcmp(melee_title_art_backdrop(&w, &h), world::files[kBackdropPath].data(), kBackdropBytes) == 0, "the backdrop API follows the new capture");
        std::puts("PASS: force");
        return 0;
    }
    if (mode == "no-livearea-folder") {  // the install did not make the shell's LiveArea folder: icon+pic0 to appmeta, LiveArea pictures to the app folder if writable
        Run();
        Check(Logged("6 of 6 picture files written") && !world::files.count("ur0:appmeta/MLHD00001/livearea/contents/bg0.png") &&
              world::files.count("ur0:appmeta/MLHD00001/pic0.png"), "no folder is made in the shell's copy; pic0 goes to appmeta");
        std::puts("PASS: no-livearea-folder");
        return 0;
    }
    if (mode == "leaves-title" || mode == "blocked") {
        if (mode == "leaves-title") world::leaveAt = 5.05;  // leaves before the title has been up long enough to sample
        else melee_title_art_set_blocked(1);                // an overlay covers the display
        world::stopAt = 40.0;
        Run();
        Check(!world::files.count(kTitlePath) && world::displayQueries == 0, "no capture while the title is not (fully) up or something covers it");
        if (mode == "leaves-title") {
            world::leaveAt = 1e9; world::titleAt = 20.0;  // it comes back, later: captured then
            world::stopAt = 1e9;
            Run();
            ExpectCapture(world::frameA);
            Check(world::clockUs / 1e6 >= 20.3, "the dwell starts again at each entry");
        }
        std::puts(("PASS: " + mode).c_str());
        return 0;
    }
    if (mode == "unsettled") {  // a title whose picture keeps changing: taken anyway after forceAfter (0.55 s)
        world::content = [](double t) -> const std::vector<uint8_t>& {
            static std::vector<uint8_t> a, b;
            if (a.empty()) { a = world::frameA; b = world::frameA; for (int y = 60; y < 340; ++y) for (int x = 230; x < 720; ++x) b[(size_t(y) * 1024 + x) * 4 + 1] ^= 0x30; }
            if (t < world::titleAt) return world::frameB;
            return int(t * 4.0) % 2 ? a : b;
        };
        Run();
        Check(world::clockUs / 1e6 >= 5.55 && world::clockUs / 1e6 < 6.5 && world::files.count(kTitlePath), "not taken before forceAfter (0.55 s) in the scene, taken after");
        std::puts("PASS: unsettled");
        return 0;
    }
    if (mode == "not-a-title") {  // an overlay or a dark frame is presented in the title scene: tried, nothing kept
        world::content = [](double) -> const std::vector<uint8_t>& { return world::frameB; };
        Run();
        Check(!world::files.count(kTitlePath) && !world::files.count(kStampPath), "nothing saved");
        Check(Logged("not a finished title picture"), "said so");
        Check(world::files.count("ur0:appmeta/MLHD00001/icon0.png") && world::files["ur0:appmeta/MLHD00001/icon0.png"].size() == 5239, "the placeholder is untouched");
        std::puts("PASS: not-a-title");
        return 0;
    }
    if (mode == "unsupported-format") {
        world::format = 1;
        Run();
        Check(!world::files.count(kTitlePath) && Logged("no capture this start"), "an unknown pixel format is not captured");
        std::puts("PASS: unsupported-format");
        return 0;
    }
    if (mode == "tear") {  // the display changes during the first copy: that capture is dropped, the next one kept
        world::content = [](double t) -> const std::vector<uint8_t>& {
            static std::vector<uint8_t> moved;
            if (moved.empty()) { moved = world::frameA; for (int y = 60; y < 340; ++y) for (int x = 230; x < 720; ++x) moved[(size_t(y) * 1024 + x) * 4] ^= 0x40; }
            if (t < world::titleAt) return world::frameB;
            return world::displayQueries == 4 ? moved : world::frameA;  // (query 4 is the verification read after the first copy)
        };
        Run();
        Check(Logged("changed while it was copied"), "the torn copy was noticed");
        ExpectCapture(world::frameA);
        ExpectEverything("and the next capture made the pictures");
        std::puts("PASS: tear");
        return 0;
    }
    if (mode == "both-denied" || mode == "appmeta-denied" || mode == "app-denied") {
        if (mode != "appmeta-denied") world::denied.push_back("ux0:app/");
        if (mode != "app-denied") world::denied.push_back("ur0:appmeta/");
        Run();
        ExpectCapture(world::frameA);
        Check(world::files.count(kStampPath), "the stamp is written");
        if (mode == "both-denied") Check(Logged("does not let the game change"), "both folders refused: said once");
        else Check(Logged("4 of 8 picture files written"), "the count of what could be written is logged");
        const auto snapshot = world::files;
        world::displayQueries = 0;
        Run();
        Check(world::files == snapshot && world::displayQueries == 0, "a refused folder is not retried at every start");
        std::puts(("PASS: " + mode).c_str());
        return 0;
    }
    if (mode == "low-heap") {
        _newlib_heap_size_user = 4u * 1024u * 1024u;
        Run();
        Check(!world::files.count(kTitlePath) && world::displayQueries == 0 && Logged("less than 16 MiB"), "a short heap: nothing is done, one line says so");
        std::puts("PASS: low-heap");
        return 0;
    }
    if (mode == "title-id" || mode == "title-id-invalid" || mode == "title-id-failed") {
        if (mode == "title-id") world::titleId = "ABCD12345";
        if (mode == "title-id-invalid") world::titleId = "bad/id";
        if (mode == "title-id-failed") world::titleIdResult = -1;
        world::directories.insert("ur0:appmeta/ABCD12345/livearea/contents");
        Run();
        const std::string id = mode == "title-id" ? "ABCD12345" : "MLHD00001";
        for (const auto& path : PictureFiles(id)) Check(world::files.count(path), "the pictures go under the running title id (or the default)");
        if (mode == "title-id") Check(world::files["ur0:appmeta/MLHD00001/icon0.png"].size() == 5239, "and not under the default id");
        std::puts(("PASS: " + mode).c_str());
        return 0;
    }
    if (mode == "corrupt-capture") {  // the saved capture is junk of the right size: removed, captured again at the next start
        Run();
        world::files[kTitlePath] = std::vector<uint8_t>(kRgbaBytes, 0x55);
        world::files["ur0:appmeta/MLHD00001/icon0.png"] = std::vector<uint8_t>(5239, 1);
        world::log.clear();
        Run();
        Check(!world::files.count(kTitlePath) && Logged("not a title picture"), "a saved picture that is not a title is dropped");
        Run();
        ExpectCapture(world::frameA);
        std::puts("PASS: corrupt-capture");
        return 0;
    }
    if (mode == "first-run-16x9") {
        world::frameA = Pitched(fixture::MakeTitle(7, false, true));
        Run();
        ExpectCapture(world::frameA);
        ExpectEverything("16:9 widescreen first start captures and builds all LiveArea/icon/pic0 PNGs");
        Check(world::files.count(kStampPath), "16:9 stamp is written");
        Check(Logged("captured") && Logged("8 of 8 picture files written") && Logged("4 of 4 pictures made"),
              "16:9 capture and picture logs");
        std::puts("PASS: first-run-16x9");
        return 0;
    }
    if (mode == "build-only-no-title") {  // VPK reinstall when title.rgba already exists: rebuilds immediately without ever entering title
        Run();
        const auto snapshot = world::files;
        world::files["ux0:app/MLHD00001/sce_sys/icon0.png"] = std::vector<uint8_t>(5239, 1);
        world::files["ur0:appmeta/MLHD00001/icon0.png"] = std::vector<uint8_t>(5239, 1);
        world::files.erase("ur0:appmeta/MLHD00001/pic0.png");
        world::log.clear();
        world::displayQueries = 0;
        world::titleAt = 1e9;  // player never visits the title screen
        Run();
        Check(world::displayQueries == 0, "no display read during kBuildOnly");
        Check(world::clockUs / 1e6 < 1.5, "rebuilt immediately after short boot settle without waiting for title");
        ExpectEverything("all 8 LiveArea/icon/pic0 PNGs rebuilt without g_titleUp");
        Check(world::files["ur0:appmeta/MLHD00001/pic0.png"] == snapshot.at("ur0:appmeta/MLHD00001/pic0.png"), "pic0 rebuilt deterministically");
        std::puts("PASS: build-only-no-title");
        return 0;
    }
    if (mode == "start-during-capture") {  // player presses Start during CaptureFrame readback: valid title frame is still kept
        world::content = [](double t) -> const std::vector<uint8_t>& {
            if (world::displayQueries == 3) {
                world::sceneState = 1;
                melee_title_art_scene(1);  // Start pressed mid-CaptureFrame readback
            }
            return t >= world::titleAt ? world::frameA : world::frameB;
        };
        Run();
        ExpectCapture(world::frameA);
        ExpectEverything("valid title frame kept even when Start pressed mid-readback");
        std::puts("PASS: start-during-capture");
        return 0;
    }
    std::fprintf(stderr, "unknown mode %s\n", mode.c_str());
    return 2;
}
