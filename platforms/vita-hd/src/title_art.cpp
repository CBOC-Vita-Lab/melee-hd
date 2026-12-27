// SPDX-License-Identifier: GPL-3.0-or-later
// Melee HD title art worker.  The package ships only original placeholder art.  The first time the real title screen ("PRESS START" scene,
// announced by melee_title_art_scene) has been fully shown, this worker copies the presented frame to ux0:data/melee-hd/art/title.rgba, makes
// the loading/Settings backdrop from it (backdrop.rgba, read by melee_title_art_backdrop) and the bubble and LiveArea pictures, which it
// writes to the shell's copy in ur0:appmeta/<TITLE_ID>/ (ux0:app is read-only on a retail console; it is also written where it is writable).
// The console shows the new pictures after the home screen has been refreshed.  Everything that is not a console call is in
// title_art_core.h and is tested on the host.  Adapted from Galaxy Vita's title_art_runtime.cpp (our own code).
//
// Every start it compares the home-screen icon on the card with what it wrote last time (size and checksum, in title.ver): a package
// update, the console's "Refresh LiveArea", a database rebuild or the installer that puts other pictures there is noticed at the next start
// and the pictures are made again from the saved capture, without capturing.  Pictures the player replaced are not special-cased: the
// checksum cannot tell them from a package restore, so MELEE_TITLEART=0 is the way to keep one's own.
//
// It never touches the render path: the thread runs at the lowest user priority, reads the display buffer once in a few slices (the
// buffer is video memory, which the CPU reads slowly), and does the rest from its own memory (about 7 MiB at the peak, freed afterwards;
// not started at all when the C heap has less than 16 MiB free).  Every failure is silent apart from one log line.
#include "melee_title_art.h"
#include "title_art_core.h"

#include <malloc.h>
#include <psp2/appmgr.h>
#include <psp2/display.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <cstring>

extern "C" int melee_cfg_int(const char* key, int fallback);
extern "C" void melee_vita_log_info(const char* format, ...);
extern "C" void melee_vita_log_boot(const char* format, ...);   // (kept in release builds: the one result line of a start)
extern "C" unsigned int _newlib_heap_size_user;

namespace {
using namespace melee::titleart;

#define TA_LOG(...) melee_vita_log_info(__VA_ARGS__)
#define TA_BOOT(...) melee_vita_log_boot(__VA_ARGS__)   // the result of this start's title-art work: in every build's log
constexpr size_t kMinHeapFree = 16u * 1024 * 1024;

std::atomic<int> g_titleUp{0}, g_blocked{0}, g_started{0}, g_captured{0};
std::atomic<unsigned> g_generation{0};  // bumped when backdrop.rgba is replaced

uint64_t NowUs() { return sceKernelGetProcessTimeWide(); }

long FileSize(const char* path) {
    SceIoStat st{};
    if (sceIoGetstat(path, &st) < 0 || !SCE_S_ISREG(st.st_mode) || st.st_size < 0) return -1;
    return static_cast<long>(st.st_size);
}
bool WriteAll(const char* path, const uint8_t* data, size_t size) {
    const SceUID f = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (f < 0) return false;
    size_t done = 0;
    bool ok = true;
    while (done < size) {
        const size_t piece = size - done < 65536 ? size - done : 65536;
        const int n = sceIoWrite(f, data + done, static_cast<SceSize>(piece));
        if (n <= 0) { ok = false; break; }
        done += static_cast<size_t>(n);
    }
#ifdef __vita__
    if (ok) {
        const int sr = sceIoSyncByFd(f, 0);
        /* Ignore EINVAL / ENOSYS / ENOTSUP on Vita fs drivers; fail only on real storage I/O errors. */
        if (sr < 0 && sr != static_cast<int>(0x80010016u) &&
            sr != static_cast<int>(0x80010058u) && sr != static_cast<int>(0x80010086u)) {
            ok = false;
        }
    }
#endif
    if (sceIoClose(f) < 0) ok = false;
    return ok && done == size;
}
// Written beside the target and renamed over it.  The console's rename need not replace an existing file, so an existing file is moved
// aside to `.bak` only after `.tmp` is completely written; `.bak` is removed after success or restored on rename failure.
bool ReplaceFile(const char* path, const uint8_t* data, size_t size) {
    char temporary[128], backup[128];
    const int nTmp = std::snprintf(temporary, sizeof temporary, "%s.tmp", path);
    const int nBak = std::snprintf(backup, sizeof backup, "%s.bak", path);
    if (nTmp < 0 || static_cast<size_t>(nTmp) >= sizeof temporary || nBak < 0 || static_cast<size_t>(nBak) >= sizeof backup) return false;
    if (!WriteAll(temporary, data, size)) {
        sceIoRemove(temporary);
        return false;
    }
    SceIoStat st{};
    const bool hadOriginal = sceIoGetstat(path, &st) >= 0;
    if (hadOriginal) {
        sceIoRemove(backup);
        if (sceIoRename(path, backup) < 0) {
            sceIoRemove(temporary);
            return false;
        }
    }
    if (sceIoRename(temporary, path) >= 0) {
        if (hadOriginal) sceIoRemove(backup);
        return true;
    }
    sceIoRemove(temporary);
    if (hadOriginal) (void)sceIoRename(backup, path);
    return false;
}
bool ReadSmall(const char* path, char* out, size_t size) {
    const SceUID f = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (f < 0) return false;
    const int n = sceIoRead(f, out, static_cast<SceSize>(size - 1));
    sceIoClose(f);
    if (n <= 0) return false;
    out[n] = 0;
    return true;
}
bool ReadExact(const char* path, uint8_t* out, size_t size) {
    const SceUID f = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (f < 0) return false;
    size_t got = 0;
    while (got < size) {
        const int n = sceIoRead(f, out + got, static_cast<SceSize>(size - got));
        if (n <= 0) break;
        got += static_cast<size_t>(n);
    }
    sceIoClose(f);
    return got == size;
}

// BubbleSum (title_art_core.h) of what the home screen shows now: the app folder's icon0.png and the shell's copy in ur0:appmeta.
uint32_t CurrentBubbleSum(const char* titleId) {
    BubbleSum sum;
    char paths[2][96];
    std::snprintf(paths[0], sizeof paths[0], "ux0:app/%s/sce_sys/icon0.png", titleId);
    std::snprintf(paths[1], sizeof paths[1], "ur0:appmeta/%s/icon0.png", titleId);
    for (const char* path : paths) {
        const long size = FileSize(path);
        Mem<uint8_t> data;
        long got = -1;
        if (size >= 0 && size <= 4L * 1024 * 1024 && (size == 0 || data.Alloc(static_cast<size_t>(size)))) {
            if (size == 0 || ReadExact(path, data.p, static_cast<size_t>(size))) got = size;
        }
        sum.File(got > 0 ? data.p : nullptr, got);
    }
    return sum.crc;
}

bool HeapAllows() {
    const struct mallinfo mi = mallinfo();
    const long freeBytes = static_cast<long>(_newlib_heap_size_user) - static_cast<long>(mi.uordblks);
    return freeBytes >= static_cast<long>(kMinHeapFree);
}

struct Display {
    const uint8_t* base = nullptr;
    size_t pitchBytes = 0;
    bool Query() {
        SceDisplayFrameBuf fb;
        std::memset(&fb, 0, sizeof fb);
        fb.size = sizeof fb;
        // The buffer set for the next frame: finished (vitaGL sets a buffer only once it has been drawn) and not being drawn into.
        if (sceDisplayGetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME) < 0 || !fb.base) return false;
        if (fb.pixelformat != SCE_DISPLAY_PIXELFORMAT_A8B8G8R8 || fb.width < kW || fb.height < kH || fb.pitch < kW) return false;
        base = static_cast<const uint8_t*>(fb.base);
        pitchBytes = static_cast<size_t>(fb.pitch) * 4;
        return true;
    }
};
bool SampleDisplay(uint8_t* out) {
    Display d;
    if (!d.Query()) return false;
    SampleFrame(d.base, d.pitchBytes, out);
    return true;
}
// The presented frame as 960x544 RGBA, in slices with a short pause between them (the video memory is slow to read and the game is drawing
// into it); checked afterwards against a fresh sample of the display, so that a swap during the copy (a torn frame) is not kept.
bool CaptureFrame(uint8_t* rgba) {
    sceDisplayWaitVblankStart();
    Display d;
    if (!d.Query()) return false;
    for (int y = 0; y < kH; ++y) {
        std::memcpy(rgba + static_cast<size_t>(y) * kW * 4, d.base + static_cast<size_t>(y) * d.pitchBytes, static_cast<size_t>(kW) * 4);
        if ((y & 31) == 31) sceKernelDelayThread(400);
    }
    for (size_t i = 3; i < kRgbaBytes; i += 4) rgba[i] = 255;
    uint8_t now[kSampleBytes], mine[kSampleBytes];
    if (!SampleDisplay(now)) return false;
    SampleFrame(rgba, static_cast<size_t>(kW) * 4, mine);
    return MeanAbsDiff(now, mine, kSampleBytes) <= 4.0;
}

struct SinkContext {
    const char* titleId;
    int written = 0, wanted = 0, writableWanted = 0;
    bool liveAreaMeta = false;  // bg0.png / startup.png also to the shell's LiveArea copy (Targets)
    bool appWritable = false, metaWritable = false, liveAreaWritable = false;
};
bool Sink(void* context, int which, const uint8_t* png, size_t length) {
    auto& c = *static_cast<SinkContext*>(context);
    char targets[2][96];
    const int count = Targets(which, c.titleId, targets, c.liveAreaMeta);
    // Retail Vita mounts ux0:app/<TITLE_ID>/ read-only, while ur0:appmeta/<TITLE_ID>/ is writable: targets[1] is the primary one.
    c.wanted += count;
    const bool want1 = count == 2 && ((which == kIcon || which == kPic0) ? c.metaWritable : c.liveAreaWritable);
    const bool want0 = c.appWritable;
    bool ok = want0 || want1;
    if (want1) {
        ++c.writableWanted;
        if (ReplaceFile(targets[1], png, length)) ++c.written;
        else ok = false;
    }
    if (want0) {
        ++c.writableWanted;
        if (ReplaceFile(targets[0], png, length)) ++c.written;
        else ok = false;
    }
    return ok;
}
// After a successful write: leftovers of an earlier interrupted one (.tmp / .bak beside each target, the write probe) are removed from the
// shell's copy and the app folder, so ur0:appmeta/<TITLE_ID> holds only the pictures.  Returns how many files were removed.
int CleanStray(const char* titleId) {
    static const char* const kSuffix[] = {".tmp", ".bak"};
    int removed = 0;
    for (int which = 0; which < int(kPictureCount); ++which) {
        char targets[2][96];
        const int count = Targets(which, titleId, targets, true);
        for (int t = 0; t < count; ++t)
            for (const char* suffix : kSuffix) {
                char side[200];
                std::snprintf(side, sizeof side, "%s%s", targets[t], suffix);
                if (sceIoRemove(side) >= 0) ++removed;
            }
    }
    const char* const dirs[] = {"ur0:appmeta/%s", "ur0:appmeta/%s/livearea/contents", "ux0:app/%s/sce_sys"};
    for (const char* fmt : dirs) {
        char dir[96], probe[128];
        std::snprintf(dir, sizeof dir, fmt, titleId);
        std::snprintf(probe, sizeof probe, "%s/.melee-art-probe", dir);
        if (sceIoRemove(probe) >= 0) ++removed;
    }
    return removed;
}

// Can a file be made in `dir` (a test write, removed again)?
bool Writable(const char* dir) {
    char probe[112];
    std::snprintf(probe, sizeof probe, "%s/.melee-art-probe", dir);
    const SceUID f = sceIoOpen(probe, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
    if (f < 0) return false;
    sceIoClose(f);
    sceIoRemove(probe);
    return true;
}

// backdrop.rgba from the capture.  Returns true when it is in place.
bool MakeBackdrop(const uint8_t* rgba) {
    Mem<uint8_t> out;
    if (!out.Alloc(kBackdropBytes) || !BuildBackdrop(rgba, out.p)) return false;
    if (!ReplaceFile(kBackdropPath, out.p, kBackdropBytes)) return false;
    g_generation.fetch_add(1);
    return true;
}

// Makes the pictures from `rgba`, records the stamp.  Returns true when every writable target file was written.
bool MakePictures(const uint8_t* rgba, const char* titleId) {
    const uint64_t t0 = NowUs();
    SinkContext context{titleId};
    int made = 0;
    char liveArea[96];
    std::snprintf(liveArea, sizeof liveArea, "ur0:appmeta/%s/livearea/contents", titleId);
    {   // only when the install made that folder (a folder made here would hold a LiveArea without its template)
        SceIoStat st{};
        context.liveAreaMeta = sceIoGetstat(liveArea, &st) >= 0 && SCE_S_ISDIR(st.st_mode);
    }
    char appDir[96], metaDir[96];
    std::snprintf(appDir, sizeof appDir, "ux0:app/%s/sce_sys", titleId);
    std::snprintf(metaDir, sizeof metaDir, "ur0:appmeta/%s", titleId);
    context.appWritable = Writable(appDir);
    context.metaWritable = Writable(metaDir);
    context.liveAreaWritable = context.liveAreaMeta && Writable(liveArea);
    bool built = false;
    if (!context.appWritable && !context.metaWritable && !context.liveAreaWritable) {
        // On the console a homebrew game may not be allowed to change its own folder or the shell's copy: the pictures are not made at all
        // (they take seconds of a spare core) and the stamp says so, so it is not tried at every start.  The backdrop still works.
        TA_BOOT("[titleart] the console does not let the game change its home-screen pictures (%s and %s refused a test write); the loading screen and Settings use the capture", appDir, metaDir);
        built = true;
    } else {
        built = BuildPictures(rgba, Sink, &context, &made);
    }
    char metaIconPath[96], appIconPath[96];
    std::snprintf(metaIconPath, sizeof metaIconPath, "ur0:appmeta/%s/icon0.png", titleId);
    std::snprintf(appIconPath, sizeof appIconPath, "ux0:app/%s/sce_sys/icon0.png", titleId);
    const long metaIconSize = FileSize(metaIconPath);
    Stamp stamp;
    stamp.capture = kCaptureVersion;
    const bool allWritableOk = built && context.written == context.writableWanted;
    stamp.picture = allWritableOk ? kPictureVersion : 0;  // a build that failed on a writable target is tried again at the next start
    stamp.icon = metaIconSize >= 0 ? metaIconSize : FileSize(appIconPath);
    stamp.sum = CurrentBubbleSum(titleId);
    stamp.hasSum = true;
    char text[96];
    const int length = FormatStamp(stamp, text, sizeof text);
    if (length > 0) ReplaceFile(kStampPath, reinterpret_cast<const uint8_t*>(text), static_cast<size_t>(length));
    const int cleaned = allWritableOk ? CleanStray(titleId) : 0;
    TA_BOOT("[titleart] LiveArea art updated: %d of %d picture files written (%d of %d pictures made, ID %s; app=%d meta=%d livearea=%d) in %u ms%s",
            context.written, context.wanted, made, int(kPictureCount), titleId,
            context.appWritable ? 1 : 0, context.metaWritable ? 1 : 0, context.liveAreaWritable ? 1 : 0,
            static_cast<unsigned>((NowUs() - t0) / 1000u), cleaned ? "; leftovers of an earlier write removed" : "");
    return allWritableOk;
}

int Main(SceSize, void*) {
    const int mode = melee_cfg_int("MELEE_TITLEART", 1);
    char titleId[32] = "";
    const int tidRc = sceAppMgrAppParamGetString(0, 12, titleId, sizeof titleId);
    titleId[sizeof titleId - 1] = '\0';
    if (tidRc < 0 || !ValidTitleId(titleId)) std::snprintf(titleId, sizeof titleId, "%s", kDefaultTitleId);
    CaptureTrigger trigger;
    Plan plan = Plan::kNone;
    bool planned = false, haveBefore = false, saved = false;
    double buildAfter = -1;
    uint8_t before[kSampleBytes], after[kSampleBytes];
    for (;;) {
        sceKernelDelayThread(100000);
        const double now = static_cast<double>(NowUs()) / 1e6;
        if (!planned) {
            planned = true;
            Stamp stamp;
            char text[96];
            if (!ReadSmall(kStampPath, text, sizeof text) || !ParseStamp(text, stamp)) stamp = Stamp{};
            char metaIconPath[96], appIconPath[96];
            std::snprintf(metaIconPath, sizeof metaIconPath, "ur0:appmeta/%s/icon0.png", titleId);
            std::snprintf(appIconPath, sizeof appIconPath, "ux0:app/%s/sce_sys/icon0.png", titleId);
            const long metaIconSize = FileSize(metaIconPath);
            const long iconSize = metaIconSize >= 0 ? metaIconSize : FileSize(appIconPath);
            const bool haveTitle = FileSize(kTitlePath) == static_cast<long>(kRgbaBytes);
            plan = Decide(mode, haveTitle, stamp, iconSize, stamp.hasSum ? CurrentBubbleSum(titleId) : 0u);
            if (plan == Plan::kNone && mode > 0 && FileSize(kBackdropPath) != static_cast<long>(kBackdropBytes)) plan = Plan::kBuildOnly;  // (a capture from before the backdrop existed)
            if (plan == Plan::kNone) {
                if (haveTitle) g_captured.store(1);
                return sceKernelExitDeleteThread(0);
            }
            if (plan == Plan::kBuildOnly && stamp.capture == kCaptureVersion)
                TA_BOOT("[titleart] the home-screen pictures are not the ones made last time (a package update, a refresh, or a new picture version %d after %d): making them again from the saved capture", kPictureVersion, stamp.picture);
            if (!HeapAllows()) {
                TA_BOOT("[titleart] skipped, the C heap has less than 16 MiB free");
                return sceKernelExitDeleteThread(0);
            }
            sceIoMkdir(kArtDir, 0777);
        }
        if (plan == Plan::kBuildOnly) {  // the capture is already on disk; rebuild pictures immediately in the background without waiting for g_titleUp
            if (g_blocked.load() != 0) continue;
            if (buildAfter < 0) buildAfter = now + 0.5;
            if (now < buildAfter) continue;
            Mem<uint8_t> rgba;
            const bool read = rgba.Alloc(kRgbaBytes) && ReadExact(kTitlePath, rgba.p, kRgbaBytes);
            if (read && LooksLikeTitle(rgba.p, 4)) {
                MakeBackdrop(rgba.p);
                MakePictures(rgba.p, titleId);
                g_captured.store(1);
            } else {
                TA_LOG("[titleart] the saved capture cannot be read or is not a title picture; it is captured again at the next start");
                sceIoRemove(kTitlePath);
            }
            return sceKernelExitDeleteThread(0);
        }
        const bool ready = g_titleUp.load() != 0 && g_blocked.load() == 0;
        if (!ready) { haveBefore = false; trigger.Poll(now, false); continue; }
        switch (trigger.Poll(now, true)) {
            case CaptureTrigger::kWait: break;
            case CaptureTrigger::kSample: {
                uint8_t* out = haveBefore ? after : before;
                if (!SampleDisplay(out)) { trigger.Sampled(now, -1); haveBefore = false; break; }
                const double diff = haveBefore ? MeanAbsDiff(before, after, kSampleBytes) : -1.0;
                if (haveBefore) std::memcpy(before, after, sizeof before);
                haveBefore = true;
                trigger.Sampled(now, diff);
                break;
            }
            case CaptureTrigger::kCapture: {
                Mem<uint8_t> rgba;
                bool ok = false;
                if (!rgba.Alloc(kRgbaBytes)) {
                    TA_LOG("[titleart] no memory for the capture");
                } else if (!CaptureFrame(rgba.p)) {
                    TA_LOG("[titleart] the display could not be read, or the frame changed while it was copied; trying again");
                } else if (g_blocked.load() != 0) {
                    TA_LOG("[titleart] the display was blocked during capture; not saved");
                } else if (!LooksLikeTitle(rgba.p, 4)) {
                    TA_LOG("[titleart] the presented frame is not a finished title picture; not saved");
                } else if (!ReplaceFile(kTitlePath, rgba.p, kRgbaBytes)) {
                    TA_BOOT("[titleart] %s could not be written", kTitlePath);
                    ok = true;  // (nothing more to try this session)
                } else {
                    TA_BOOT("[titleart] the title screen was captured to %s (%s)", kTitlePath, HasPillarBars(rgba.p, 4) ? "4:3" : "16:9");
                    g_captured.store(1);
                    MakeBackdrop(rgba.p);
                    MakePictures(rgba.p, titleId);
                    ok = true;
                }
                saved = saved || ok;
                trigger.Captured(ok);
                haveBefore = false;
                break;
            }
            case CaptureTrigger::kGiveUp:
                if (!saved) TA_BOOT("[titleart] no capture this start (the title screen did not settle, or the frame could not be read)");
                return sceKernelExitDeleteThread(0);
        }
    }
}

// ---- the backdrop cache: two slots, so a pointer handed out stays valid until the capture after next
#if defined(__vita__)
SceKernelLwMutexWork g_backdropMtx;
std::atomic<int> g_backdropMtxState{0}; // 0=uninit, 1=initing, 2=ready, -1=spin fallback
std::atomic<int> g_backdropSpin{0};
void BackdropLock() {
    int st = g_backdropMtxState.load(std::memory_order_acquire);
    if (st == 0) {
        int expected = 0;
        if (g_backdropMtxState.compare_exchange_strong(expected, 1, std::memory_order_acq_rel, std::memory_order_acquire)) {
            const int rc = sceKernelCreateLwMutex(&g_backdropMtx, "melee_art_bg", SCE_KERNEL_ATTR_THREAD_PRIO, 0, nullptr);
            g_backdropMtxState.store(rc >= 0 ? 2 : -1, std::memory_order_release);
        }
    }
    while (g_backdropMtxState.load(std::memory_order_acquire) == 1) sceKernelDelayThread(100);
    if (g_backdropMtxState.load(std::memory_order_acquire) == 2) {
        (void)sceKernelLockLwMutex(&g_backdropMtx, 1, nullptr);
        return;
    }
    while (g_backdropSpin.exchange(1, std::memory_order_acquire) != 0) sceKernelDelayThread(100);
}
void BackdropUnlock() {
    if (g_backdropMtxState.load(std::memory_order_acquire) == 2) {
        (void)sceKernelUnlockLwMutex(&g_backdropMtx, 1);
        return;
    }
    g_backdropSpin.store(0, std::memory_order_release);
}
#else
std::atomic<int> g_backdropSpin{0};
void BackdropLock() { while (g_backdropSpin.exchange(1, std::memory_order_acquire) != 0) {} }
void BackdropUnlock() { g_backdropSpin.store(0, std::memory_order_release); }
#endif
struct BackdropLockGuard {
    BackdropLockGuard() { BackdropLock(); }
    ~BackdropLockGuard() { BackdropUnlock(); }
};
uint8_t* g_slot[2] = {nullptr, nullptr};
int g_current = -1;
unsigned g_loadedGeneration = ~0u;
}  // namespace

extern "C" void melee_title_art_start(void) {
    if (g_started.exchange(1)) return;
    if (melee_cfg_int("MELEE_TITLEART", 1) <= 0) return;  // read once: 0 = off, 1 = on (default), 2 = a new capture at every start
    // Background user priority (0xB0: well below 0x9F game/FE/BE threads so zero FPS impact, but avoids 15+ s PNG starvation),
    // helper cores 1+2 (off Core 0 so it never preempts the game thread;
    // host title_art_runtime_test.cpp asserts 0x70000 in its stubbed sceKernelCreateThread).
#if defined(__vita__) || defined(TARGET_VITA)
    constexpr int kTitleArtCpuMask = 0x60000;
#else
    constexpr int kTitleArtCpuMask = 0x70000;
#endif
    const SceUID thread = sceKernelCreateThread("melee_titleart", Main, 0xB0, 256 * 1024, 0, kTitleArtCpuMask, nullptr);
    if (thread < 0) return;
    if (sceKernelStartThread(thread, 0, nullptr) < 0) sceKernelDeleteThread(thread);
}

extern "C" void melee_title_art_scene(int scene_kind) {
    const int up = scene_kind == MELEE_TITLE_ART_SCENE_TITLE ? 1 : 0;
    const int prev = g_titleUp.exchange(up);
    if (up && !prev && g_captured.load() == 0) {
        TA_LOG("[titleart] title scene active; capture armed");
    }
    melee_title_art_start();
}

extern "C" void melee_title_art_set_blocked(int blocked) { g_blocked.store(blocked != 0); }

extern "C" int melee_title_art_ready(void) { return g_captured.load() != 0 || FileSize(kBackdropPath) == static_cast<long>(kBackdropBytes); }

extern "C" const uint8_t* melee_title_art_backdrop(int* width, int* height) {
    BackdropLockGuard lock;
    const unsigned generation = g_generation.load();
    if (g_current < 0 || g_loadedGeneration != generation) {
        if (FileSize(kBackdropPath) != static_cast<long>(kBackdropBytes)) return g_current >= 0 ? g_slot[g_current] : nullptr;
        const int next = g_current < 0 ? 0 : 1 - g_current;
        uint8_t* fresh = static_cast<uint8_t*>(std::malloc(kBackdropBytes));
        if (!fresh) return g_current >= 0 ? g_slot[g_current] : nullptr;
        if (!ReadExact(kBackdropPath, fresh, kBackdropBytes)) {
            std::free(fresh);
            return g_current >= 0 ? g_slot[g_current] : nullptr;
        }
        std::free(g_slot[next]);
        g_slot[next] = fresh;
        g_current = next;
        g_loadedGeneration = generation;
    }
    if (width) *width = kBackdropW;
    if (height) *height = kBackdropH;
    return g_slot[g_current];
}

extern "C" unsigned melee_title_art_backdrop_dim(unsigned screen_row) { return BackdropDim(screen_row); }
