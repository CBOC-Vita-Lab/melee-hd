// SPDX-License-Identifier: Unlicense
// Melee HD: the shader pack on the console (hd_shaderpack.h; docs/SHADERPACK.md).  Built with the vgx glue (clang, vitaGL headers).
//
//  * hd_shaderpack_early (before vglInit*): the card cache folder ux0:data/melee-hd/shadercache/<key> (vitaGL appends /v3 and writes every
//    shader it compiles there: the write-back cache), and vglSetLazyShaderCompiler when a pack file is present, so a start that finds all its
//    shaders in the pack never loads libshacccg.
//  * vgxvita_shaderCacheRead_v1: vitaGL's lookup hook (glCompileShader, GLOBAL semantic mode): the RAM pack, then the user pack (what this
//    console's own play compiled, merged by MELEE_SHADERPACK_MERGE=1), else a miss: logged ("shaderpack: miss ...").
//  * MELEE_SHADERPACK_COMPILE=1 (config.txt): compile every shader of ux0:data/melee-hd/shaderlist.mhs (made by the host harvest,
//    tools/shaderpack) with libshacccg, then write ux0:data/melee-hd/shaderpack.vsp (=2: and exit).  Restartable: a shader already in the card cache is read, not compiled.
//  * MELEE_SHADERPACK_MERGE=1: pack the card's cache folder into ux0:data/melee-hd/shaderpack-user.vsp (loaded as the second pack at the next start).
#define VGX_VITA_NO_GL_ROUTING 1
#include <GLES2/gl2.h>
#include <vitaGL.h>

#include <psp2/gxm.h>
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include "bootui_vita.h"
#include "hd_shaderpack.h"
#include "hd_shader_record.h"
#include "hd_shader_sums.h"
#include "vgx_shader_pack.h"
#include "vgx_shader_reader.h"
#include "vgx_swizzle_layout.h"
#include "vgx_shadergen.h"
extern "C" {
#include "vita_log.h"
#include "vita_options.h"
#include "vita_safe_replace.h"
}

extern "C" char vgl_shader_cache_path[256] __attribute__((weak));
// vitaGL's colour-surface counters (patches 0021 / 0028: GXV_COLOR_LOADSKIP, VP26_SURFACE_RETRY); weak: a vitaGL without them reports nothing.
extern "C" uint32_t vglGetColorLoadSkips(void) __attribute__((weak));
extern "C" uint32_t vglGetColorSurfaceRefusals(void) __attribute__((weak));
extern "C" uint32_t vglGetSceneBeginFailures(void) __attribute__((weak));

// launch (Dec 18): the identity of the vitaGL library linked in. The build may provide it as HD_VGL_BUILD_ID (a string: e.g. the first 16 hex digits
// of the SHA-256 of vdeps/lib/libvitaGL.a, with the compile flags of build_melee_vgl.sh) through -DHD_VGL_BUILD_ID=... or a generated
// vdeps/include/vgl_build_id.h. It keys the card's write-back cache folder and the user pack (both hold programs THIS vitaGL compiled), not the
// shipped pack's ABI: a rebuilt vitaGL starts a fresh card cache and ignores an old shaderpack-user.vsp, while app0:shaderpack/melee-hd.vsp stays
// valid (its ABI is the hand-kept kVglId and the switches below). Without it nothing changes (the folder key is what it was).
#if !defined(HD_VGL_BUILD_ID) && defined(__has_include)
#if __has_include("vgl_build_id.h")
#include "vgl_build_id.h"
#endif
#endif
#ifndef HD_VGL_BUILD_ID
#define HD_VGL_BUILD_ID ""
#endif

namespace {
using vgx::vita::ShaderPack;
using hd::NormalizeRecord;   // (T-async) the cache file layouts: hd_shader_record.h, tests/shader_record_test.cpp
using hd::ShaderSums;        // the check sums of the card cache: hd_shader_sums.h

// The pieces of the ABI that live outside this file: the library, the cache layout, the semantic bindings of StartVitaGl.
constexpr const char* kVglId = "vitaGL g30 SHADER_CACHE magic3 GXV_SHADER_CACHE_READER FP16FS";
constexpr const char* kBindings = "tex0-7 on TEXCOORD0-7, col0/1 on TEXCOORD8/9, uv on TEXCOORD0, fogc on FOG; mode GLOBAL";
constexpr const char* kCacheParent = "ux0:data/melee-hd/shadercache";
constexpr const char* kPackCard = "ux0:data/melee-hd/shaderpack.vsp";
constexpr const char* kPackApp = "app0:shaderpack/melee-hd.vsp";
constexpr const char* kPackUser = "ux0:data/melee-hd/shaderpack-user.vsp";
constexpr const char* kListDefault = "ux0:data/melee-hd/shaderlist.mhs";
constexpr const char* kVglVersionDir = "v3";    // "v<SHADER_CACHE_MAGIC>" of the vitaGL linked in (checked against vgl_shader_cache_path after init)

char g_identity[512], g_cacheIdentity[600], g_root[160], g_vglPath[200];
uint64_t g_abi = 0;           // the shipped / card pack's ABI (g_identity)
uint64_t g_fallbackAbi = 0;   // Safe Start (GXV_ATOC=0): standard release ABI (GXV_ATOC=1) so unchanged shaders still hit the shipped pack
uint64_t g_userAbi = 0;       // the user pack's ABI (g_cacheIdentity: g_identity + the vitaGL build id when the build gives one)
ShaderPack* g_cardPack = nullptr;    // card override / hotfix pack (ux0:data/melee-hd/shaderpack.vsp)
ShaderPack* g_appPack = nullptr;     // packaged VPK pack (app0:shaderpack/melee-hd.vsp)
ShaderPack* g_user = nullptr;        // this console's own compiles, merged
std::atomic<unsigned> g_hits{0}, g_userHits{0}, g_misses{0}, g_missCompiles{0};
std::atomic_flag g_missLock = ATOMIC_FLAG_INIT;
struct SpinGuard {
    std::atomic_flag& flag;
    explicit SpinGuard(std::atomic_flag& f) : flag(f) {
        while (flag.test_and_set(std::memory_order_acquire)) sceKernelDelayThread(10);
    }
    ~SpinGuard() { flag.clear(std::memory_order_release); }
    SpinGuard(const SpinGuard&) = delete;
    SpinGuard& operator=(const SpinGuard&) = delete;
};
std::unordered_set<uint64_t> g_missSeen[2];
bool g_compilerLazy = false;
// (T-async) What the background shader worker compiled in this run, kept in RAM in the layout glCompileShader reads, so the render thread's later
// glCompileShader of that text touches no file. Worker thread adds, render thread reads; entries are never removed (a node's bytes never move).
std::unordered_map<uint64_t, std::vector<uint8_t>> g_session[2];
std::atomic_flag g_sessionLock = ATOMIC_FLAG_INIT;
ShaderSums g_sums;                                   // check sums of the card cache's files, under g_sumsLock (render thread and worker)
std::atomic_flag g_sumsLock = ATOMIC_FLAG_INIT;
std::atomic<unsigned> g_cardDamaged{0};
size_t g_sessionBytes = 0;                           // under g_sessionLock
constexpr size_t kSessionMaxBytes = 4u << 20;        // (a compiled shader is 0.5-4 KiB: thousands of them)
std::atomic<unsigned> g_sessionHits{0}, g_cardHits{0}, g_cardFixed{0}, g_workerAdds{0};
std::vector<uint8_t> g_cardScratch;                  // render thread only: the card file vgxvita_shaderCacheRead_v1 last answered with
int g_testDrop = 0;                                  // test builds: MELEE_TEST_SHADER_DROP

uint64_t NowUs() { return sceKernelGetProcessTimeWide(); }

void Identity() {
    const uint64_t word = vgx::ProfileWord();
    int testSalt = 0;
    std::snprintf(g_identity, sizeof g_identity, "melee-hd shader pack abi%d|%s|%s|fog %d slot %d|gen %u|text word %016llx|shark opt %d fm %d fp %d fi %d",
                  HD_SHADERPACK_ABI_REV, kVglId, kBindings, static_cast<int>(vgx::FogBindMode()), static_cast<int>(vgx::FogBindSlot()),
                  static_cast<unsigned>(vgx::kShaderGenVersion), static_cast<unsigned long long>(word), HD_SHARK_OPT, HD_SHARK_FASTMATH,
                  HD_SHARK_FRAG_FASTPREC, HD_SHARK_FRAG_FASTINT);
#ifndef MELEE_VITA_RELEASE
    {   // test hook: a different salt = another pack ABI and another card cache folder = a first start of this version (every shader compiles), without touching the real cache
        testSalt = melee_cfg_int("MELEE_TEST_SHADER_SALT", 0);
        if (testSalt) { const size_t n = std::strlen(g_identity); std::snprintf(g_identity + n, sizeof g_identity - n, "|test salt %d", testSalt); }
    }
#endif
    g_abi = XXH3_64bits(g_identity, std::strlen(g_identity));
    g_fallbackAbi = 0;
    if (testSalt == 0) {
        // Safe Start sets GXV_ATOC=0 while the shipped melee-hd.vsp was built with standard release GXV_ATOC=1.
        // ShaderPack::Find keys strictly by (stage, XXH3(shader_source)), so adopting the GXV_ATOC=1 pack lets
        // 100% of non-ATOC shaders (including all 8 present shaders) hit in ~1 ms instead of recompiling.
        const uint64_t defaultAtocWord = vgx::ProfileWord([](const char* name) -> const char* {
            return std::strcmp(name, "GXV_ATOC") == 0 ? "1" : std::getenv(name);
        });
        if (defaultAtocWord != word) {
            char fbIdentity[512];
            std::snprintf(fbIdentity, sizeof fbIdentity, "melee-hd shader pack abi%d|%s|%s|fog %d slot %d|gen %u|text word %016llx|shark opt %d fm %d fp %d fi %d",
                          HD_SHADERPACK_ABI_REV, kVglId, kBindings, static_cast<int>(vgx::FogBindMode()), static_cast<int>(vgx::FogBindSlot()),
                          static_cast<unsigned>(vgx::kShaderGenVersion), static_cast<unsigned long long>(defaultAtocWord), HD_SHARK_OPT, HD_SHARK_FASTMATH,
                          HD_SHARK_FRAG_FASTPREC, HD_SHARK_FRAG_FASTINT);
            g_fallbackAbi = XXH3_64bits(fbIdentity, std::strlen(fbIdentity));
        }
    }
    if (HD_VGL_BUILD_ID[0]) std::snprintf(g_cacheIdentity, sizeof g_cacheIdentity, "%s|vgl build %s", g_identity, HD_VGL_BUILD_ID);
    else std::snprintf(g_cacheIdentity, sizeof g_cacheIdentity, "%s", g_identity);
#ifndef MELEE_VITA_RELEASE
    {   // test hooks for the background compiler (docs/SHADERPACK.md "Forcing misses"). MELEE_TEST_CACHE_SALT=<n>: another card cache folder (and user pack
        // ABI) with the SAME pack ABI, so the shipped pack still loads and only the write-back cache starts empty. MELEE_TEST_SHADER_DROP=<n> (n >= 2): the
        // packs answer "absent" for every shader whose text hash is a multiple of n (1 in n shaders misses; which ones is the same on every start).
        const int cacheSalt = melee_cfg_int("MELEE_TEST_CACHE_SALT", 0);
        if (cacheSalt) { const size_t n = std::strlen(g_cacheIdentity); std::snprintf(g_cacheIdentity + n, sizeof g_cacheIdentity - n, "|test cache salt %d", cacheSalt); }
        g_testDrop = melee_cfg_int("MELEE_TEST_SHADER_DROP", 0);
        if (g_testDrop < 2) g_testDrop = 0;
    }
#endif
    g_userAbi = XXH3_64bits(g_cacheIdentity, std::strlen(g_cacheIdentity));
    uint32_t h = 2166136261u;   // FNV-1a: the card folder's key (programs this vitaGL compiled)
    for (const char* c = g_cacheIdentity; *c; ++c) h = (h ^ static_cast<uint8_t>(*c)) * 16777619u;
    std::snprintf(g_root, sizeof g_root, "%s/%08x", kCacheParent, static_cast<unsigned>(h));
}

constexpr int kSceEnoent = static_cast<int>(0x80010002);
constexpr int kSceEio = static_cast<int>(0x80010005);
constexpr int kSceEnxio = static_cast<int>(0x80010006);
constexpr int kSceEnodev = static_cast<int>(0x80010013);
constexpr int kSceNotImpl = static_cast<int>(0x80020002);
constexpr uint64_t kIoRetryBudgetUs = 3000000ull; // 3 s bounded wait for slow SD2Vita wakeup
constexpr unsigned kIoRetryStepUs = 25000u;       // 25 ms between retries
constexpr int kIoReadMaxRetries = 40;             // up to 1 s of read retries (matches ShaderPack::LoadFile)

bool IsTransientIoErr(int err) {
    return err == kSceEnodev || err == kSceEio || err == kSceEnxio;
}

bool Exists(const char* path) {
    SceIoStat st;
    const uint64_t t0 = NowUs();
    unsigned retries = 0;
    for (;;) {
        const int r = sceIoGetstat(path, &st);
        if (r >= 0) {
            if (retries) melee_vita_log_info("shaderpack: stat %s recovered after %u transient I/O retries", path, retries);
            return true;
        }
        if (!IsTransientIoErr(r) || NowUs() - t0 >= kIoRetryBudgetUs) return false;
        ++retries;
        sceKernelDelayThread(kIoRetryStepUs);
    }
}

SceUID OpenReadWithRetry(const char* path, bool retryMissing, unsigned* outRetries) {
    const uint64_t t0 = NowUs();
    unsigned retries = 0;
    for (;;) {
        const SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
        if (fd >= 0) {
            if (outRetries) *outRetries = retries;
            return fd;
        }
        const int err = static_cast<int>(fd);
        const bool missing = (err == kSceEnoent || err == kSceNotImpl);
        const bool canRetry = IsTransientIoErr(err) || (missing && retryMissing);
        if (!canRetry || NowUs() - t0 >= kIoRetryBudgetUs) {
            if (retries) melee_vita_log_warn("shaderpack: open %s failed (0x%08x) after %u retries", path, static_cast<unsigned>(err), retries);
            if (outRetries) *outRetries = retries;
            return fd;
        }
        ++retries;
        sceKernelDelayThread(kIoRetryStepUs);
    }
}

// Reads a whole file (malloc'ed, caller owns); nullptr when absent or too big.
// Retries bounded transient SD2Vita errors (ENODEV/EIO/ENXIO) on open/seek/read so slow card wakeups never drop a pack.
uint8_t* ReadAll(const char* path, size_t* size, size_t maxBytes, bool retryMissing = false) {
    unsigned openRetries = 0;
    SceUID fd = OpenReadWithRetry(path, retryMissing, &openRetries);
    if (fd < 0) return nullptr;
    SceOff len = -1;
    for (int tries = 0; tries <= kIoReadMaxRetries; ++tries) {
        len = sceIoLseek(fd, 0, SCE_SEEK_END);
        if (len >= 0) break;
        if (!IsTransientIoErr(static_cast<int>(len)) || tries == kIoReadMaxRetries) break;
        sceKernelDelayThread(kIoRetryStepUs);
    }
    if (len <= 0 || static_cast<uint64_t>(len) > maxBytes) {
        sceIoClose(fd);
        return nullptr;
    }
    SceOff pos = -1;
    for (int tries = 0; tries <= kIoReadMaxRetries; ++tries) {
        pos = sceIoLseek(fd, 0, SCE_SEEK_SET);
        if (pos == 0) break;
        if (pos >= 0 || !IsTransientIoErr(static_cast<int>(pos)) || tries == kIoReadMaxRetries) break;
        sceKernelDelayThread(kIoRetryStepUs);
    }
    if (pos != 0) {
        sceIoClose(fd);
        return nullptr;
    }
    const size_t n = static_cast<size_t>(len);
    uint8_t* b = static_cast<uint8_t*>(std::malloc(n));
    size_t got = 0;
    int readRetries = 0;
    while (b && got < n) {
        const int r = sceIoRead(fd, b + got, static_cast<SceSize>(n - got));
        if (r > 0) {
            if (static_cast<size_t>(r) > n - got) { std::free(b); b = nullptr; break; }
            got += static_cast<size_t>(r);
            continue;
        }
        if (r < 0 && IsTransientIoErr(r) && readRetries < kIoReadMaxRetries) {
            ++readRetries;
            sceKernelDelayThread(kIoRetryStepUs);
            if ((readRetries % 4) == 0) {
                const SceUID nfd = sceIoOpen(path, SCE_O_RDONLY, 0);
                if (nfd >= 0) {
                    if (sceIoLseek(nfd, static_cast<SceOff>(got), SCE_SEEK_SET) == static_cast<SceOff>(got)) {
                        sceIoClose(fd);
                        fd = nfd;
                    } else {
                        sceIoClose(nfd);
                    }
                }
            }
            continue;
        }
        if (r < 0 && IsTransientIoErr(r))
            melee_vita_log_warn("shaderpack: read %s failed (0x%08x) at %u/%u bytes after %d retries", path, static_cast<unsigned>(r),
                                static_cast<unsigned>(got), static_cast<unsigned>(n), readRetries);
        std::free(b);
        b = nullptr;
        break;
    }
    sceIoClose(fd);
    if (b) {
        if (openRetries || readRetries)
            melee_vita_log_info("shaderpack: read %s recovered after %u open / %d read transient I/O retries", path, openRetries, readRetries);
        *size = n;
    }
    return b;
}

// A pack file: absent / stale (another ABI) / damaged / loaded, each logged once. Returns the pack or nullptr.
ShaderPack* LoadPack(const char* path, const char* what, uint64_t abi, bool retryMissing = false, uint64_t fallbackAbi = 0) {
    size_t n = 0;
    uint8_t* b = ReadAll(path, &n, ShaderPack::kMaxBytes, retryMissing);
    if (!b) return nullptr;
    uint64_t abiInFile = 0;
    if (n >= ShaderPack::kHeaderBytes && std::memcmp(b, "VGXRAM01", 8) == 0) std::memcpy(&abiInFile, b + 24, 8);
    uint64_t adoptAbi = abi;
    if (abiInFile && abiInFile != abi) {
        if (fallbackAbi && abiInFile == fallbackAbi) {
            adoptAbi = fallbackAbi;
            melee_vita_log_boot("shaderpack: %s %s matched default-ATOC fallback abi %016llx (current %016llx)", what, path,
                                static_cast<unsigned long long>(fallbackAbi), static_cast<unsigned long long>(abi));
        } else {
            melee_vita_log_info("shaderpack: %s %s is STALE (abi %016llx, this build %016llx): ignored", what, path, static_cast<unsigned long long>(abiInFile),
                                static_cast<unsigned long long>(abi));
            std::free(b);
            return nullptr;
        }
    }
    ShaderPack* p = new ShaderPack();
    if (!p->Adopt(b, n, g_vglPath, adoptAbi)) {
        melee_vita_log_info("shaderpack: %s %s is damaged (%u bytes): ignored", what, path, static_cast<unsigned>(n));
        std::free(b);
        delete p;
        return nullptr;
    }
    melee_vita_log_boot("shaderpack: %s %s loaded: %u programs, %u KiB", what, path, p->Entries(), static_cast<unsigned>(n / 1024));
    return p;
}

bool ExistsOrBak(const char* path) {
    if (Exists(path)) return true;
    char bak[320];
    return std::snprintf(bak, sizeof bak, "%s.bak", path) < static_cast<int>(sizeof bak) && Exists(bak);
}

// Loads `path`, falling back to `<path>.bak` if the primary file is missing, stale, or corrupt.
ShaderPack* LoadPackWithBak(const char* path, const char* what, uint64_t abi, bool retryMissing = false, uint64_t fallbackAbi = 0) {
    if (ShaderPack* p = LoadPack(path, what, abi, retryMissing, fallbackAbi)) return p;
    char bak[320];
    if (std::snprintf(bak, sizeof bak, "%s.bak", path) >= static_cast<int>(sizeof bak)) return nullptr;
    if (!Exists(bak)) return nullptr;
    melee_vita_log_warn("shaderpack: %s %s unusable; trying backup %s", what, path, bak);
    return LoadPack(bak, what, abi, false, fallbackAbi);
}

// ---- the list made by the host harvest ---------------------------------------------------------------------------------------------
struct ListShader { uint32_t stage; std::string text; uint64_t hash; };
bool ReadList(const char* path, std::vector<ListShader>& out, uint64_t* word, uint32_t* gen, unsigned* pairs) {
    size_t n = 0;
    uint8_t* b = ReadAll(path, &n, 64u << 20);
    if (!b) return false;
    bool ok = n >= 24 && std::memcmp(b, "MHSHTXT1", 8) == 0;
    if (ok) {
        std::memcpy(word, b + 8, 8);
        std::memcpy(gen, b + 16, 4);
        size_t p = 24;
        std::unordered_set<uint64_t> seen[2];
        while (p + 8 <= n) {
            uint32_t kind, len;
            std::memcpy(&kind, b + p, 4);
            std::memcpy(&len, b + p + 4, 4);
            p += 8;
            if (len > n - p) { ok = false; break; }
            if (kind == 1 || kind == 2) {
                ListShader s;
                s.stage = kind;
                s.text.assign(reinterpret_cast<const char*>(b + p), len);
                s.hash = XXH3_64bits(s.text.data(), s.text.size());
                if (seen[kind - 1].insert(s.hash).second) out.push_back(std::move(s));
            } else if (kind == 3) {
                ++*pairs;
            }
            p += (static_cast<size_t>(len) + 3u) & ~static_cast<size_t>(3);
        }
    }
    std::free(b);
    return ok;
}

void CachePathOf(char* out, size_t size, uint32_t stage, uint64_t hash) {
    std::snprintf(out, size, "%s/%s/%02X/%llX.gxp", g_vglPath, stage == 1 ? "v" : "f", static_cast<unsigned>(hash >> 56), static_cast<unsigned long long>(hash));
}

bool WriteFileAtomic(const char* path, const void* data, size_t n) {
    return melee_safe_write_file(path, data, n) != 0;
}

struct Rec { uint32_t stage; uint64_t hash; std::vector<uint8_t> bytes; };
// Builds, verifies and writes a pack from records; logs the result.
bool WritePack(std::vector<Rec>& recs, const char* path, uint64_t abi) {
    std::sort(recs.begin(), recs.end(), [](const Rec& a, const Rec& b) { return a.stage < b.stage || (a.stage == b.stage && a.hash < b.hash); });
    std::vector<ShaderPack::Record> r;
    r.reserve(recs.size());
    for (const Rec& x : recs) r.push_back({x.stage, x.hash, x.bytes.data(), static_cast<uint32_t>(x.bytes.size())});
    std::vector<uint8_t> image;
    if (!ShaderPack::Build(r.data(), r.size(), abi, image)) {
        melee_vita_log_info("shaderpack: cannot build a pack of %u programs (limit %u entries / %u MiB)", static_cast<unsigned>(r.size()), ShaderPack::kMaxEntries,
                            static_cast<unsigned>(ShaderPack::kMaxBytes >> 20));
        return false;
    }
    if (!ShaderPack::ValidImage(image.data(), image.size(), abi)) { melee_vita_log_info("shaderpack: the built image failed validation"); return false; }
    if (!WriteFileAtomic(path, image.data(), image.size())) { melee_vita_log_info("shaderpack: cannot write %s", path); return false; }
    melee_vita_log_info("shaderpack: WROTE %s: %u programs, %u bytes, abi %016llx", path, static_cast<unsigned>(r.size()), static_cast<unsigned>(image.size()),
                        static_cast<unsigned long long>(abi));
    return true;
}

// A bar in the lower part of the screen, drawn with scissored clears only (no shader), so that the display stays alive and the system does not suspend.
void Progress(unsigned done, unsigned total) {
    static uint64_t last = 0;
    const uint64_t now = NowUs();
    if (done != total && now - last < 250000u) return;
    last = now;
    sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
    glDisable(GL_SCISSOR_TEST);
    glClearColor(0.f, 0.f, 0.f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    glEnable(GL_SCISSOR_TEST);
    glScissor(80, 250, 800, 44);
    glClearColor(0.25f, 0.25f, 0.25f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    glScissor(84, 254, total ? static_cast<int>(792ull * done / total) : 0, 36);
    glClearColor(0.15f, 0.7f, 0.25f, 1.f);
    glClear(GL_COLOR_BUFFER_BIT);
    glDisable(GL_SCISSOR_TEST);
    vglSwapBuffers(GL_FALSE);
}

void CompileEverything() {
    const char* listPath = melee_cfg_get("MELEE_SHADERPACK_LIST");
    if (!listPath || !*listPath) listPath = kListDefault;
    std::vector<ListShader> list;
    uint64_t word = 0;
    uint32_t gen = 0;
    unsigned pairs = 0;
    if (!ReadList(listPath, list, &word, &gen, &pairs)) { melee_vita_log_info("shaderpack: COMPILE: cannot read the list %s", listPath); return; }
    const uint64_t mine = vgx::ProfileWord();
    melee_vita_log_info("shaderpack: COMPILE: %s: %u shaders (%u programs), list text word %016llx gen %u, this build word %016llx gen %u", listPath,
                        static_cast<unsigned>(list.size()), pairs, static_cast<unsigned long long>(word), gen, static_cast<unsigned long long>(mine),
                        static_cast<unsigned>(vgx::kShaderGenVersion));
    if ((word != mine || gen != vgx::kShaderGenVersion) && melee_cfg_int("MELEE_SHADERPACK_FORCE", 0) == 0) {
        melee_vita_log_info("shaderpack: COMPILE REFUSED: the list was made with other text switches / generator version (the game would never ask for these texts). "
                            "Harvest again on the host with this build's switches, or set MELEE_SHADERPACK_FORCE=1");
        return;
    }
    const uint64_t t0 = NowUs();
    unsigned ok = 0, failed = 0, fromCache = 0;
    std::vector<Rec> recs;
    recs.reserve(list.size());
    for (size_t i = 0; i < list.size(); ++i) {
        const ListShader& s = list[i];
        char path[320];
        CachePathOf(path, sizeof path, s.stage, s.hash);
        const bool had = Exists(path);
        const GLuint sh = glCreateShader(s.stage == 1 ? GL_VERTEX_SHADER : GL_FRAGMENT_SHADER);
        if (!sh || sh == ~0u) { ++failed; melee_vita_log_info("shaderpack: no shader object for %s %llX", s.stage == 1 ? "v" : "f", static_cast<unsigned long long>(s.hash)); continue; }
        const char* src = s.text.c_str();
        glShaderSource(sh, 1, &src, nullptr);
        glCompileShader(sh);
        GLint status = 0;
        glGetShaderiv(sh, GL_COMPILE_STATUS, &status);
        glDeleteShader(sh);
        if (!status) {
            ++failed;
            melee_vita_log_info("shaderpack: COMPILE FAILED %s %llX (%u bytes of text)", s.stage == 1 ? "v" : "f", static_cast<unsigned long long>(s.hash), static_cast<unsigned>(s.text.size()));
        } else {
            ++ok;
            if (had) ++fromCache;
        }
        if ((i % 50) == 49 || i + 1 == list.size())
            melee_vita_log_info("shaderpack: COMPILE %u/%u (ok %u, of which %u already in the card cache, failed %u) %u s", static_cast<unsigned>(i + 1),
                                static_cast<unsigned>(list.size()), ok, fromCache, failed, static_cast<unsigned>((NowUs() - t0) / 1000000u));
        Progress(static_cast<unsigned>(i + 1), static_cast<unsigned>(list.size()));
    }
    // the pack: the card cache's file of every listed shader
    unsigned missing = 0, invalid = 0;
    for (const ListShader& s : list) {
        char path[320];
        CachePathOf(path, sizeof path, s.stage, s.hash);
        size_t n = 0;
        uint8_t* b = ReadAll(path, &n, ShaderPack::kMaxRecordBytes);
        if (!b) { ++missing; continue; }
        const uint32_t len = NormalizeRecord(b, static_cast<uint32_t>(n), s.stage, nullptr); // (the background compiler's files too: 13 were left out of a pack)
        if (!len) { ++invalid; std::free(b); continue; }
        Rec r{s.stage, s.hash, std::vector<uint8_t>(b, b + len)};
        std::free(b);
        recs.push_back(std::move(r));
    }
    melee_vita_log_info("shaderpack: COMPILE done in %u s: %u compiled ok, %u failed; %u records for the pack (%u files missing, %u invalid)",
                        static_cast<unsigned>((NowUs() - t0) / 1000000u), ok, failed, static_cast<unsigned>(recs.size()), missing, invalid);
    if (!recs.empty() && WritePack(recs, kPackCard, g_abi)) melee_vita_log_info("shaderpack: COMPILE RESULT: SUCCESS (pack %s)", kPackCard);
    else melee_vita_log_info("shaderpack: COMPILE RESULT: NO PACK WRITTEN");
}

// Packs the card cache folder (every .gxp under <v3>/v and <v3>/f) as the user pack.
void MergeCard() {
    std::vector<Rec> recs;
    unsigned skipped = 0;
    for (uint32_t stage = 1; stage <= 2; ++stage) {
        char dir[220];
        std::snprintf(dir, sizeof dir, "%s/%s", g_vglPath, stage == 1 ? "v" : "f");
        const SceUID d = sceIoDopen(dir);
        if (d < 0) continue;
        for (;;) {
            SceIoDirent e;
            std::memset(&e, 0, sizeof e);
            if (sceIoDread(d, &e) <= 0) break;
            if (!SCE_S_ISDIR(e.d_stat.st_mode)) continue;
            char sub[240];
            std::snprintf(sub, sizeof sub, "%s/%s", dir, e.d_name);
            const SceUID d2 = sceIoDopen(sub);
            if (d2 < 0) continue;
            for (;;) {
                SceIoDirent f;
                std::memset(&f, 0, sizeof f);
                if (sceIoDread(d2, &f) <= 0) break;
                if (SCE_S_ISDIR(f.d_stat.st_mode)) continue;
                char file[300];
                std::snprintf(file, sizeof file, "%s/%s", sub, f.d_name);
                uint32_t st;
                uint64_t hash;
                if (!ShaderPack::ParsePath(g_vglPath, std::strlen(g_vglPath), file, st, hash) || st != stage) { ++skipped; continue; }
                size_t n = 0;
                uint8_t* b = ReadAll(file, &n, ShaderPack::kMaxRecordBytes);
                // (T-async: a file the background compiler wrote is brought to the pack's layout first)
                const uint32_t len = b ? NormalizeRecord(b, static_cast<uint32_t>(n), stage, nullptr) : 0;
                if (len && recs.size() < ShaderPack::kMaxEntries)
                    recs.push_back(Rec{stage, hash, std::vector<uint8_t>(b, b + len)});
                else ++skipped;
                std::free(b);
            }
            sceIoDclose(d2);
        }
        sceIoDclose(d);
    }
    melee_vita_log_info("shaderpack: MERGE: %u cache files read, %u skipped", static_cast<unsigned>(recs.size()), skipped);
    if (!recs.empty()) WritePack(recs, kPackUser, g_userAbi);
}

// One attempt, no waiting (the render thread calls this where vitaGL would have opened the file itself). Fills `out`; false: absent or unreadable.
bool ReadSmallNoRetry(const char* path, std::vector<uint8_t>& out) {
    out.clear();
    const SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) return false;
    const SceOff len = sceIoLseek(fd, 0, SCE_SEEK_END);
    bool ok = len >= 8 && static_cast<uint64_t>(len) <= ShaderPack::kMaxRecordBytes && sceIoLseek(fd, 0, SCE_SEEK_SET) == 0;
    if (ok) {
        out.resize(static_cast<size_t>(len));
        size_t got = 0;
        while (got < out.size()) {
            const int r = sceIoRead(fd, out.data() + got, static_cast<SceSize>(out.size() - got));
            if (r <= 0 || static_cast<size_t>(r) > out.size() - got) break;
            got += static_cast<size_t>(r);
        }
        ok = got == out.size();
    }
    sceIoClose(fd);
    if (!ok) out.clear();
    return ok;
}

// The three packs, in their order. (test builds) MELEE_TEST_SHADER_DROP hides 1 shader in n from them.
bool PackFind(const char* path, const void** bytes, size_t* size, bool* user) {
    if (user) *user = false;
#ifndef MELEE_VITA_RELEASE
    if (g_testDrop) {
        uint32_t stage = 0;
        uint64_t hash = 0;
        if (ShaderPack::ParsePath(g_vglPath, std::strlen(g_vglPath), path, stage, hash) && hash % static_cast<uint64_t>(g_testDrop) == 0) return false;
    }
#endif
    if (g_cardPack && g_cardPack->Find(path, bytes, size)) return true;
    if (g_appPack && g_appPack->Find(path, bytes, size)) return true;
    if (g_user && g_user->Find(path, bytes, size)) { if (user) *user = true; return true; }
    return false;
}

void SumsPath(char* out, size_t size) { std::snprintf(out, size, "%s/sums.bin", g_vglPath); }

void LoadSums() {
    char path[320];
    SumsPath(path, sizeof path);
    size_t n = 0;
    uint8_t* b = ReadAll(path, &n, ShaderSums::kMaxFile);
    if (!b) return;
    size_t used;
    {
        SpinGuard lock(g_sumsLock);
        used = g_sums.Load(b, n);
    }
    std::free(b);
    if (used != n || n > ShaderSums::kMaxFile / 2) sceIoRemove(path);   // a cut-off append, or grown too long: it starts again (what was read stays in use for this run)
    melee_vita_log_info("shaderpack: check sums of %u card cache files", static_cast<unsigned>(g_sums.Known()));
}

// Appends what was learned since the last time. Not on the render thread, but for a damaged file.
void FlushSums() {
    std::vector<uint8_t> p;
    {
        SpinGuard lock(g_sumsLock);
        p = g_sums.TakePending();
    }
    if (p.empty()) return;
    char path[320];
    SumsPath(path, sizeof path);
    const SceUID fd = sceIoOpen(path, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_APPEND, 0777);
    if (fd < 0) return;
    (void)sceIoWrite(fd, p.data(), static_cast<SceSize>(p.size()));
    sceIoClose(fd);
}

bool SessionFind(uint32_t stage, uint64_t hash, const void** bytes, size_t* size) {
    SpinGuard lock(g_sessionLock);
    const auto& m = g_session[stage - 1];
    const auto it = m.find(hash);
    if (it == m.end()) return false;
    if (bytes) *bytes = it->second.data();
    if (size) *size = it->second.size();
    return true;
}

// onCard: the card's cache file answered (read here); else the caller's glCompileShader compiles it now.
void LogMiss(const char* path, bool onCard, bool fixed) {
    uint32_t stage = 0;
    uint64_t hash = 0;
    if (!ShaderPack::ParsePath(g_vglPath, std::strlen(g_vglPath), path, stage, hash)) return;
    {
        SpinGuard lock(g_missLock);
        if (!g_missSeen[stage - 1].insert(hash).second) return;
    }
    const unsigned n = g_misses.fetch_add(1, std::memory_order_relaxed) + 1;
    if (!onCard) melee_bootui_shader_compiled(g_missCompiles.fetch_add(1, std::memory_order_relaxed) + 1);   // the loading screen counts them
    if (n <= 400 || (n % 16) == 0)
        melee_vita_log_info("shaderpack: miss #%u %s %llX -> %s", n, stage == 1 ? "v" : "f", static_cast<unsigned long long>(hash),
                            onCard ? (fixed ? "read from the card's cache (background compiler's file)" : "read from the card's cache")
                                   : "COMPILED (libshacccg, will be cached on the card)");
}
} // namespace

extern "C" int hd_shaderpack_has_path(const char* path) {
    if (!path || !*path) return 0;
    const void* bytes = nullptr;
    size_t size = 0;
    if (PackFind(path, &bytes, &size, nullptr)) return 1;
    uint32_t stage = 0;
    uint64_t hash = 0;
    if (ShaderPack::ParsePath(g_vglPath, std::strlen(g_vglPath), path, stage, hash) && SessionFind(stage, hash, nullptr, nullptr)) return 1;   // (its file is on the card)
    return 0;
}

// (T-async) Is the compiled form of this shader text (as glShaderSource gets it) in RAM: a pack, or this run's background compiles? Any thread, no file
// access. The back end asks before it treats a text as "being written by the worker": a text answered here is never written by anyone.
extern "C" int hd_shaderpack_has_text(const char* joined, int fragment) {
    if (!joined || !g_vglPath[0]) return 0;
    char path[320];
    CachePathOf(path, sizeof path, fragment ? 2u : 1u, XXH3_64bits(joined, std::strlen(joined)));
    return hd_shaderpack_has_path(path);
}

// (T-async) The background worker has just written the cache files of this pair (worker thread). Each file that no pack holds is read back here, off the
// render thread, brought to glCompileShader's layout and kept in RAM, so the program's link on the render thread reads no file and never meets the
// worker's layout.
extern "C" void hd_shaderpack_worker_compiled(const char* vsJoined, const char* fsJoined) {
    if (!g_vglPath[0]) return;
    const char* const text[2] = {vsJoined, fsJoined};
    for (uint32_t stage = 1; stage <= 2; ++stage) {
        if (!text[stage - 1]) continue;
        const uint64_t hash = XXH3_64bits(text[stage - 1], std::strlen(text[stage - 1]));
        char path[320];
        CachePathOf(path, sizeof path, stage, hash);
        const void* bytes = nullptr;
        size_t size = 0;
        if (PackFind(path, &bytes, &size, nullptr) || SessionFind(stage, hash, nullptr, nullptr)) continue;
        size_t n = 0;
        uint8_t* b = ReadAll(path, &n, ShaderPack::kMaxRecordBytes);
        if (!b) continue;
        const uint64_t sum = ShaderSums::Sum(b, n);
        const uint32_t fileBytes = static_cast<uint32_t>(n);
        bool fixed = false;
        const uint32_t len = NormalizeRecord(b, static_cast<uint32_t>(n), stage, &fixed);
        bool kept = false;
        if (len) {
            SpinGuard lock(g_sessionLock);
            if (g_sessionBytes + len <= kSessionMaxBytes && g_session[stage - 1].emplace(hash, std::vector<uint8_t>(b, b + len)).second) {
                g_sessionBytes += len;
                kept = true;
            }
        }
        std::free(b);
        if (len) {
            SpinGuard lock(g_sumsLock);
            g_sums.Note(stage, hash, fileBytes, sum);
        }
        if (fixed) g_cardFixed.fetch_add(1, std::memory_order_relaxed);
        const unsigned k = kept ? g_workerAdds.fetch_add(1, std::memory_order_relaxed) + 1 : 0;
        if (!len) melee_vita_log_warn("shaderpack: background compile %s %llX: its cache file is not a valid record (%u bytes): the render thread will compile it",
                                      stage == 1 ? "v" : "f", static_cast<unsigned long long>(hash), static_cast<unsigned>(n));
        else if (k && (k <= 400 || (k % 16) == 0))
            melee_vita_log_info("shaderpack: background compile #%u %s %llX ready (%u bytes%s)", k, stage == 1 ? "v" : "f", static_cast<unsigned long long>(hash),
                                static_cast<unsigned>(len), fixed ? ", bindings block dropped" : "");
    }
    FlushSums();
}

extern "C" int vgxvita_shaderCacheRead_v1(const char* path, const void** bytes, size_t* size) {
    if (bytes) *bytes = nullptr;
    if (size) *size = 0;
    if (!bytes || !size) return 0;
    bool user = false;
    if (PackFind(path, bytes, size, &user)) { (user ? g_userHits : g_hits).fetch_add(1, std::memory_order_relaxed); return 1; }
    *bytes = nullptr;
    *size = 0;
    uint32_t stage = 0;
    uint64_t hash = 0;
    if (!ShaderPack::ParsePath(g_vglPath, std::strlen(g_vglPath), path, stage, hash)) return 0;   // (not a cache name of ours: vitaGL's own loader decides)
    if (SessionFind(stage, hash, bytes, size)) { g_sessionHits.fetch_add(1, std::memory_order_relaxed); return 1; }
    // The card's write-back cache, read here instead of by vitaGL (the same single read) so that a file in the worker's layout is usable.
    // A file this cannot prove is left to vitaGL's own loader (it answers 0: the behaviour before).
    bool fixed = false;
    if (ReadSmallNoRetry(path, g_cardScratch)) {
        const uint32_t fileBytes = static_cast<uint32_t>(g_cardScratch.size());
        const uint64_t sum = ShaderSums::Sum(g_cardScratch.data(), g_cardScratch.size());
        ShaderSums::Answer known;
        {
            SpinGuard lock(g_sumsLock);
            known = g_sums.Check(stage, hash, fileBytes, sum);
            if (known == ShaderSums::DAMAGED) g_sums.Forget(stage, hash);
        }
        if (known == ShaderSums::DAMAGED) {   // structurally it may look fine: never give it to the GPU
            g_cardDamaged.fetch_add(1, std::memory_order_relaxed);
            melee_vita_log_warn("shaderpack: %s %llX: the card's file differs from its check sum: removed, compiled again", stage == 1 ? "v" : "f",
                                static_cast<unsigned long long>(hash));
            sceIoRemove(path);
            char bak[330];
            std::snprintf(bak, sizeof bak, "%s.bak", path);
            sceIoRemove(bak);
            FlushSums();
            LogMiss(path, false, false);
            return 0;
        }
        const uint32_t len = NormalizeRecord(g_cardScratch.data(), static_cast<uint32_t>(g_cardScratch.size()), stage, &fixed);
        if (len) {
            if (known == ShaderSums::UNKNOWN) {
                SpinGuard lock(g_sumsLock);
                g_sums.Note(stage, hash, fileBytes, sum);
            }
            *bytes = g_cardScratch.data();
            *size = len;
            g_cardHits.fetch_add(1, std::memory_order_relaxed);
            if (fixed) g_cardFixed.fetch_add(1, std::memory_order_relaxed);
            LogMiss(path, true, fixed);
            return 1;
        }
        return 0;
    }
    LogMiss(path, false, false);
    return 0;
}

extern "C" void hd_shaderpack_early(void) {
    Identity();
    sceIoMkdir("ux0:data/melee-hd", 0777);
    sceIoMkdir(kCacheParent, 0777);
    vglSetShaderCachePath(g_root);   // vitaGL makes <root>, <root>/v3, .../v, .../f and the buckets it writes
    std::snprintf(g_vglPath, sizeof g_vglPath, "%s/%s", g_root, kVglVersionDir);
    melee_safe_recover_file(kPackCard);
    melee_safe_recover_file(kPackUser);
    const bool havePack = ExistsOrBak(kPackCard) || Exists(kPackApp) || ExistsOrBak(kPackUser);
    const bool modes = melee_cfg_int("MELEE_SHADERPACK_COMPILE", 0) != 0;
    g_compilerLazy = havePack && !modes && melee_cfg_int("MELEE_SHADERPACK_LAZY", 1) != 0;
    vglSetLazyShaderCompiler(g_compilerLazy ? GL_TRUE : GL_FALSE);
    melee_vita_log_info("shaderpack: abi %016llx (%s)", static_cast<unsigned long long>(g_abi), g_identity);
    melee_vita_log_info("shaderpack: vitaGL build %s: card cache and user pack abi %016llx", HD_VGL_BUILD_ID[0] ? HD_VGL_BUILD_ID : "(not given by the build: folder keyed as before)",
                        static_cast<unsigned long long>(g_userAbi));
    melee_vita_log_info("shaderpack: card cache %s; pack %s; compiler loaded %s", g_root, havePack ? "present" : "absent", g_compilerLazy ? "lazily (only for a miss)" : "at start");
#ifndef MELEE_VITA_RELEASE
    if (g_testDrop || melee_cfg_int("MELEE_TEST_CACHE_SALT", 0))
        melee_vita_log_info("shaderpack: TEST: MELEE_TEST_SHADER_DROP=%d (the packs hide 1 shader in n), MELEE_TEST_CACHE_SALT=%d (its own card cache folder)", g_testDrop,
                            melee_cfg_int("MELEE_TEST_CACHE_SALT", 0));
#endif
}

extern "C" void hd_shaderpack_late(void) {
    if (&vgl_shader_cache_path[0] != nullptr && vgl_shader_cache_path[0] && std::strcmp(vgl_shader_cache_path, g_vglPath) != 0) {
        melee_vita_log_info("shaderpack: vitaGL's cache path is %s, not %s (its version folder changed): using vitaGL's", vgl_shader_cache_path, g_vglPath);
        std::snprintf(g_vglPath, sizeof g_vglPath, "%s", vgl_shader_cache_path);
    }
    LoadSums();
    const bool compile = melee_cfg_int("MELEE_SHADERPACK_COMPILE", 0) != 0;
    melee_bootui_stage(BUI_STAGE_PACK);   // the loading screen: "Loading shaders..."
    melee_boot_mark("shader packs: loading");
    melee_boot_preload(2);
    if (melee_cfg_int("MELEE_SHADERPACK_OFF", 0) == 0 && !compile) {
        g_cardPack = LoadPackWithBak(kPackCard, "card pack", g_abi, false, g_fallbackAbi);
        if (!g_cardPack) g_appPack = LoadPack(kPackApp, "package pack", g_abi, false, g_fallbackAbi);
        g_user = LoadPackWithBak(kPackUser, "user pack", g_userAbi, false, 0);
        if (!g_cardPack && !g_appPack && !g_user)
            melee_vita_log_warn("shaderpack: no usable pack: every shader the game asks for is read from the card's cache or compiled");
    }
    // how many shaders the loading screen should expect to compile: a few misses with a pack, hundreds without one (the bar's percentage)
    melee_bootui_shaders_expected((g_cardPack || g_appPack || g_user) ? 60 : 450);
    if (!g_cardPack && !g_appPack && !g_user && melee_cfg_int("MELEE_SHADERPACK_OFF", 0) == 0 && !compile) melee_bootui_no_shader_pack();
    melee_boot_mark((g_cardPack || g_appPack || g_user) ? "shader packs: loaded (a pack is in use)" : "shader packs: NONE usable: shaders will be compiled or read from the card cache");
    if (compile) {
        CompileEverything();
        if (melee_cfg_int("MELEE_SHADERPACK_COMPILE", 0) == 2) {   // =2: leave when done (the log and the pack are on the card)
            melee_vita_log_info("shaderpack: COMPILE=2: exiting");
            melee_vita_log_stop();
            sceKernelExitProcess(0);
        }
    }
    else if (melee_cfg_int("MELEE_SHADERPACK_MERGE", 0) != 0) MergeCard();
}

extern "C" void hd_shaderpack_log_summary(void) {
    FlushSums();
    if (g_cardDamaged.load()) melee_vita_log_info("shaderpack: %u damaged files of the card's cache were compiled again", g_cardDamaged.load());
    melee_vita_log_info("shaderpack: summary: %u answered by the pack, %u by the user pack, %u misses (%u of them compiled)", g_hits.load(), g_userHits.load(), g_misses.load(),
                        g_missCompiles.load());
    melee_vita_log_info("shaderpack: background compiler: %u shaders kept in RAM for the render thread, %u answered from there, %u read from the card's cache, "
                        "%u files were in the worker's layout (bindings block dropped)", g_workerAdds.load(), g_sessionHits.load(), g_cardHits.load(), g_cardFixed.load());
    // (P10: GXV_COLOR_LOADSKIP on retail libSceGxm. vitaGL is built without LOG_ERRORS, so its "refused a changed colour surface" line never reaches the
    // log: these counters are the evidence. refusals > 0: sceGxmBeginScene rejected the cheap load and VP26_SURFACE_RETRY latched it off.)
    if (vglGetColorLoadSkips || vglGetColorSurfaceRefusals || vglGetSceneBeginFailures)
        melee_vita_log_info("vgl-surface: colour load skips %u, colour-surface refusals %u, scene begin failures %u (GXV_COLOR_LOADSKIP=%s)",
                            vglGetColorLoadSkips ? vglGetColorLoadSkips() : 0u, vglGetColorSurfaceRefusals ? vglGetColorSurfaceRefusals() : 0u,
                            vglGetSceneBeginFailures ? vglGetSceneBeginFailures() : 0u, std::getenv("GXV_COLOR_LOADSKIP") ? std::getenv("GXV_COLOR_LOADSKIP") : "unset");
}

// ---- GXV_LA88_MIPS probe (gpufix): Galaxy's vgx_host_galaxy_vita.cpp is not part of this build, so the weak vgxvita_la88MipsExact the back end asks was NULL and
// every mipmapped I4 / I8 / IA4 / IA8 texture silently went back to its 32-bit RGBA8 twin ("RGBA8 as before").  The probe is Galaxy's, unchanged but for the wait;
// it lives here because this file is linked for certain (the back end's reference to the probe is weak and pulls nothing out of an archive).
extern "C" void port_log(const char* fmt, ...) __attribute__((format(printf, 1, 2)));
// ---- GXV_LA88_MIPS (revisit23; vgx_texcache.cpp, vgx_backend_gl.cpp La88MipsExactHere): is the transfer unit's U8U8_GR downscale, which
// vitaGL's glGenerateMipmap (gpu_alloc_mipmaps) and the swizzled upload above use for an A8L8 texture, the same per channel as its
// U8U8U8U8_ABGR downscale, which they use for the RGBA8 texture (L, L, L, A) the old path made? A 64x64 level of random (L, A) bytes and
// its RGBA8 twin are each downscaled to the driver's last 2x2 level with its actual padded strides. Every texel of every level is
// compared. 1: exact (mipmapped I/IA textures may go as LA88), 0: not (or a call refused, or out of memory): RGBA8 as before. Once,
// on the render thread (the back end's first such upload); about 1 ms.
extern "C" int vgxvita_la88MipsExact(void) {
    if (!vglForceAllocAligned || !vglFree) return 0;
    const unsigned kW = 64;
    const auto p2 = vgx::swz::MakePlan(kW, kW, 2, true), p4 = vgx::swz::MakePlan(kW, kW, 4, true);
    const unsigned kLevels = p2.levels;
    uint8_t* la = static_cast<uint8_t*>(vglForceAllocAligned(16, p2.linBytes, GL_TRUE));
    uint8_t* rgba = la ? static_cast<uint8_t*>(vglForceAllocAligned(16, p4.linBytes, GL_TRUE)) : nullptr;
    if (!rgba) {
        if (la) vglFree(la);
        port_log("[vgx-vita] GXV_LA88_MIPS: no memory for the downscale check: RGBA8 as before");
        return 0;
    }
    std::memset(la, 0x35, p2.linBytes);
    std::memset(rgba, 0xCE, p4.linBytes);
    uint32_t x = 0x9E3779B9u;
    for (unsigned i = 0; i < kW * kW; ++i) {
        x ^= x << 13; x ^= x >> 17; x ^= x << 5;
        const bool witness = i % kW < kW / 2 && i / kW < kW / 2;
        const uint8_t l = witness ? 37 : static_cast<uint8_t>(x), a = witness ? 213 : static_cast<uint8_t>(x >> 8);
        la[2 * i] = l;
        la[2 * i + 1] = a;
        rgba[4 * i] = rgba[4 * i + 1] = rgba[4 * i + 2] = l;
        rgba[4 * i + 3] = a;
    }
    bool ok = true;
    for (unsigned j = 0; ok && j + 1 < kLevels; ++j) {
        const unsigned w = kW >> j;
        ok = sceGxmTransferDownscale(SCE_GXM_TRANSFER_FORMAT_U8U8_GR, la + p2.linOff[j], 0, 0, w, w, p2.linStride[j], SCE_GXM_TRANSFER_FORMAT_U8U8_GR,
                                     la + p2.linOff[j + 1], 0, 0, p2.linStride[j + 1], nullptr, 0, nullptr) >= 0 &&
             sceGxmTransferDownscale(SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR, rgba + p4.linOff[j], 0, 0, w, w, p4.linStride[j],
                                     SCE_GXM_TRANSFER_FORMAT_U8U8U8U8_ABGR, rgba + p4.linOff[j + 1], 0, 0, p4.linStride[j + 1], nullptr, 0, nullptr) >= 0;
    }
    sceGxmTransferFinish();
    unsigned diff = 0, first = 0xFFFFFFFFu;
    for (unsigned l = 1; ok && l < kLevels; ++l) {
        const unsigned n = (kW >> l) * (kW >> l);
        for (unsigned i = 0; i < n; ++i) {
            const unsigned row = i / p2.w[l], col = i % p2.w[l];
            const auto* a2 = la + p2.linOff[l] + row * p2.linStride[l] + col * 2;
            const auto* a4 = rgba + p4.linOff[l] + row * p4.linStride[l] + col * 4;
            const bool same = a2[0] == a4[0] && a2[0] == a4[1] && a2[0] == a4[2] && a2[1] == a4[3] &&
                              (i != 0 || (a2[0] == 37 && a2[1] == 213));
            if (!same) {
                if (first == 0xFFFFFFFFu) first = l << 16 | i;
                ++diff;
            }
        }
    }
    vglFree(rgba);
    vglFree(la);
    if (!ok) port_log("[vgx-vita] GXV_LA88_MIPS: the transfer unit refused a U8U8 or U8U8U8U8 downscale: RGBA8 as before");
    else if (diff) port_log("[vgx-vita] GXV_LA88_MIPS: U8U8 downscale differs from U8U8U8U8 in %u texels (first: level %u texel %u): RGBA8 as before", diff,
                            first >> 16, first & 0xFFFFu);
    else port_log("[vgx-vita] GXV_LA88_MIPS: exact from 64x64 through 2x2 including padded rows and transfer witness");
    return ok && !diff ? 1 : 0;
}

