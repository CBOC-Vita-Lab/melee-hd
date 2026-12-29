// Shader subsystem: vgx's generated GLSL ES 1.0 text -> (vitaGL's GLSL->Cg translator, fixed semantic table) -> libshacccg (via libvitashark) -> GXP,
// registered with the shader patcher. A GXP is cached by the hash of the vgx text, first in the VPK's read-only pack, then in the memory-card cache;
// only a miss in both runs the translator and the on-device compiler (0.3 - 1.4 s per shader), and the result is appended to the card cache.
#include "gxm_test_env.h"
#include "gxm_internal.h"
#include "shaderc/glsl_shim.h"
extern "C" {
#include "shaderc/glsl_utils.h"
}
#define XXH_INLINE_ALL
#include "xxhash.h"
#include "vgx_shader_dump.h"
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <deque>
#include <mutex>
#include <malloc.h>
#include <cstdarg>
#include <algorithm>
#include <unordered_set>
#include <map>
#if !ML_GXM_ON_VITA
#include <thread>
#endif

#if ML_GXM_ON_VITA
#include <psp2/kernel/processmgr.h>
extern "C" unsigned int _newlib_heap_size_user __attribute__((weak));
#endif

// ---- the translator's C hooks (shaderc/glsl_shim.h, prefixed ml_shaderc_* so zero vgl* symbols exist in the ELF)
extern "C" {
void* ml_shaderc_malloc(size_t n) { return std::malloc(n); }
void ml_shaderc_free(void* p) { std::free(p); }
void* ml_shaderc_realloc(void* p, size_t n) { return std::realloc(p, n); }
void ml_shaderc_log(const char* fmt, ...) {
    char line[512];
    va_list ap;
    va_start(ap, fmt);
    std::vsnprintf(line, sizeof line, fmt, ap);
    va_end(ap);
    vgx::gxm::Log("[glsl] %s", line);
}
void ml_shaderc_add_semantic_binding(const GLchar* varying, GLint index, GLenum type) {
    if (glsl_custom_bindings_num >= MAX_CUSTOM_BINDINGS) return;
    std::strncpy(glsl_custom_bindings[glsl_custom_bindings_num].name, varying, 63);
    glsl_custom_bindings[glsl_custom_bindings_num].name[63] = 0;
    glsl_custom_bindings[glsl_custom_bindings_num].idx = index;
    glsl_custom_bindings[glsl_custom_bindings_num].type = type;
    glsl_custom_bindings[glsl_custom_bindings_num++].ref_idx = 0;
}
}

#if ML_GXM_ON_VITA
extern "C" void melee_vita_log_warn(const char* format, ...) __attribute__((weak));   // vita/src/vita_log.c
#endif

namespace vgx { namespace gxm {
namespace {
constexpr uint32_t kMaxAttrRegister = 64;           // a vertex attribute's resource index is a primary attribute REGISTER (4 per vec4: the fifth attribute is at 16), not an attribute number. (Both read by port/tools/release/check_gxp_pack.py)
constexpr uint32_t kDefaultUniformContainer = 14;   // container index of the default uniform buffer (vitaGL: UBOS_NUM; 0-13 are the bindable ones). With a wrong number every uniform stays 0: a black picture

// ------------------------------------------------------------------------------------------------ pack / cache files
struct Entry { uint32_t fileIdx; uint32_t off, size; };
struct CacheFile {
    std::string path;
    std::unordered_map<uint64_t, Entry> index;
    FILE* f = nullptr;
    std::vector<uint8_t> ram;
    bool writable = false;
};
CacheFile g_pack, g_cache;
std::vector<uint8_t> g_scratch;
#if ML_GXM_ON_VITA
struct FastMtx {
    SceKernelLwMutexWork work;
    bool ready = false;
    void Init(const char* name) { if (!ready) ready = sceKernelCreateLwMutex(&work, name, 0, 0, nullptr) >= 0; }
    void Destroy() { if (ready) { sceKernelDeleteLwMutex(&work); ready = false; } }
    void lock() { if (ready) sceKernelLockLwMutex(&work, 1, nullptr); }
    void unlock() { if (ready) sceKernelUnlockLwMutex(&work, 1); }
};
#else
struct FastMtx : std::mutex {
    void Init(const char*) {}
    void Destroy() {}
};
#endif
FastMtx g_cacheMtx;               // protects g_cache (file handle + index)
FastMtx g_compileMtx;             // protects StartCompiler + glsl_translator_process + shark_* globals
FastMtx g_queueMtx;               // protects g_compileQueue, g_completedQueue, g_workerStop
#if ML_GXM_ON_VITA
SceUID g_workerSema = -1;
#else
std::condition_variable g_compileCv;
#endif
std::atomic<bool> g_sharkUp{false};
std::atomic<bool> g_canCompile{false};
std::atomic<bool> g_lazyPending{false};   // the shader compiler (libshacccg) is loaded on the first shader that misses the pack and the card cache
std::atomic<bool> g_compilerStarting{false}; // true while StartCompiler() is running on the first miss
std::string g_shaccPath;
bool g_haveShaccPath = false;
std::atomic<uint32_t> g_lazyMisses{0};
int g_regErr = 0;                 // the last sceGxm error of Register
std::atomic<uint32_t> g_compiled{0}, g_fromCache{0}, g_fromPack{0}, g_failed{0};
std::vector<Shader*> g_vs, g_fs;
std::unordered_map<uint64_t, Shader*> g_preloaded;   // text hash -> the program made from it (ahead by ShaderPreload, or for the game by ShaderGet)
std::unordered_set<Shader*> g_unadopted;             // of those, the ones ShaderGet has not taken over yet
std::unordered_map<uint64_t, Shader*> g_util;
FILE* g_harvest = nullptr;
FILE* g_missLog = nullptr;                       // cfg.miss_log_path: the first miss of each shader against the pack (key + scene), test builds
std::unordered_set<uint64_t> g_missSeen;

// Async background compiler worker (GXM_ASYNC_SHADERS): compiles misses on helper cores while render thread skips pending draws.
struct CompileJob {
    uint16_t id = 0xFFFF;
    bool fragment = false;
    uint64_t hash = 0;
    uint64_t queuedAtMs = 0;
    Shader* owner = nullptr;
    std::string text;
};
struct CompletedGxp {
    uint64_t hash = 0;
    bool fragment = false;
    uint8_t* gxp = nullptr;
    uint32_t size = 0;
    bool fresh = false;
    bool cached = false;
    std::string text;
};
bool g_asyncOn = false;
bool g_workerStop = false;
bool g_workerRunning = false;
std::atomic<bool> g_cacheDirty{false};
std::vector<CompileJob> g_compileQueue;
std::deque<CompletedGxp> g_completedQueue;
std::atomic<uint32_t> g_completedCount{0};
std::unordered_set<Shader*> g_pendingShaders;                   // render thread only
std::unordered_map<uint64_t, std::vector<Shader*>> g_pendingByHash; // render thread only
#if ML_GXM_ON_VITA
SceUID g_workerTid = -1;
constexpr int64_t kMinCompileHeapBytes = 8ll * 1024ll * 1024ll;
double g_heapCheckLastMs = -1000.0;
bool g_heapCheckOk = true;
double g_heapWarnLastMs = -10000.0;
#else
std::thread g_workerThread;
#endif

// ---- the ABI of a pack / card cache: everything that changes how a vgx text becomes a GXP. A file stamped with another value is rejected as a whole (and logged).
// Bump kTranslatorVersion whenever shaderc/ (the GLSL->Cg rewriter, its header of macros) or SetupTranslator's semantic table changes; kShaderGenVersion (vgx_shadergen.h) and
// kCacheVersion (gxm_internal.h) are bumped by their own owners.
constexpr uint32_t kTranslatorVersion = 3;
struct CompilerOpts { int opt, fastmath, vsFastPrec, fsFastPrec, vsFastInt, fsFastInt; };
constexpr CompilerOpts kCompilerOpts = {SHARK_OPT_FAST, SHARK_ENABLE, SHARK_DISABLE, SHARK_ENABLE, SHARK_DISABLE, SHARK_ENABLE};   // vertex shaders at full precision/int; fragments use fast precision & fast int
std::string AbiString() {
    char b[160];
    std::snprintf(b, sizeof b, "translator=%u gen=%u cache=%u opt=%d fastmath=%d vsprec=%d fsprec=%d vsint=%d fsint=%d", kTranslatorVersion, static_cast<unsigned>(vgx::kShaderGenVersion),
                  kCacheVersion, kCompilerOpts.opt, kCompilerOpts.fastmath, kCompilerOpts.vsFastPrec, kCompilerOpts.fsFastPrec, kCompilerOpts.vsFastInt, kCompilerOpts.fsFastInt);
    return b;
}
uint32_t AbiWord() {
    const std::string a = AbiString();
    return static_cast<uint32_t>(XXH64(a.data(), a.size(), 0x41424921ull) & 0xFFFFFFFFu) | 1u;   // never 0: files from before the stamp (reserved = 0) are rejected too
}

#pragma pack(push, 1)
struct FileHeader { uint32_t magic, version, count, reserved; };
struct EntryHeader { uint64_t hash; uint32_t size, flags; };     // flags: the check sum of the bytes (card cache; 0 = none: the pack, files of older builds)
#pragma pack(pop)
uint32_t EntrySum(const void* data, uint32_t size) { return XXH32(data, size, 0x53484452u) | 1u; }
size_t g_cacheSafe = 0;           // so many bytes of g_cache.ram are known to be on the card

void ScanFile(CacheFile& c, bool writable) {
    c.f = std::fopen(c.path.c_str(), writable ? "r+b" : "rb");
    if (!c.f && writable && errno != ENOENT) {   // there, but the card does not give it: not to be started again as an empty one
        Log("[gxm] %s cannot be opened (errno %d): the shaders made in this run are not kept", c.path.c_str(), errno);
        return;
    }
    if (!c.f && writable) {
        c.f = std::fopen(c.path.c_str(), "w+b");
        if (c.f) {
            FileHeader h{kCacheMagic, kCacheVersion, 0, AbiWord()};
            std::fwrite(&h, sizeof h, 1, c.f);
            std::fflush(c.f);
        }
    }
    if (!c.f) return;
    c.writable = writable;

    std::fseek(c.f, 0, SEEK_END);
    const long end = std::ftell(c.f);
    std::fseek(c.f, 0, SEEK_SET);

    // Single-read RAM buffering for both read-only pack files and writable card caches so ScanFile and FetchFromFile do zero disk I/O at draw time.
    // Guard against absurdly large / corrupt files (> 64 MiB) so a damaged cache never causes an OOM or refuses to boot.
    constexpr long kMaxCacheFileBytes = 64L * 1024L * 1024L;
    const bool sizeSane = (end >= static_cast<long>(sizeof(FileHeader)) && end <= kMaxCacheFileBytes);
    if (sizeSane) {
        std::vector<uint8_t> buf(static_cast<size_t>(end));
        const size_t got = std::fread(buf.data(), 1, buf.size(), c.f);
        if (got == buf.size()) {
            if (!writable) {
                std::fclose(c.f);
                c.f = nullptr;
            }
            c.ram.swap(buf);
        } else if (writable) {                             // (it would be taken for a bad header below and started again as an empty file)
            Log("[gxm] %s cannot be read (%u of %ld bytes): left as it is, the shaders made in this run are not kept", c.path.c_str(), static_cast<unsigned>(got), end);
            std::fclose(c.f); c.f = nullptr; c.writable = false;
            return;
        } else {
            std::fseek(c.f, 0, SEEK_SET);
        }
    }

    FileHeader h{};
    bool headOk = false;
    if (sizeSane) {
        if (!c.ram.empty()) {
            if (c.ram.size() >= sizeof h) {
                std::memcpy(&h, c.ram.data(), sizeof h);
                headOk = (h.magic == kCacheMagic);
            }
        } else if (c.f) {
            headOk = std::fread(&h, sizeof h, 1, c.f) == 1 && h.magic == kCacheMagic;
        }
    }
    if (!headOk || h.version != kCacheVersion || h.reserved != AbiWord()) {
        // A pack / cache made by another port, translator, shader generator, compiler options, or corrupted on disk is rejected cleanly
        // (never hangs or refuses to render). For the writable card cache, move the incompatible file aside and start fresh.
        const char* why = !sizeSane ? "invalid/corrupt size" : (headOk ? "built with other shader settings" : "bad magic/header");
        Log("[gxm] %s REJECTED as a whole (%s): file cache version %u abi %08x, this build %u abi %08x [%s]%s", c.path.c_str(), why,
            headOk ? h.version : 0u, headOk ? h.reserved : 0u, kCacheVersion, AbiWord(), AbiString().c_str(),
            writable ? "; moving aside and starting fresh card cache" : "; ignoring pack, falling back to runtime/async compile");
        c.ram.clear();
        c.ram.shrink_to_fit();
        if (c.f) { std::fclose(c.f); c.f = nullptr; }
        if (writable) {
            const std::string bak = c.path + ".corrupt";
            std::remove(bak.c_str());
            std::rename(c.path.c_str(), bak.c_str());
            c.f = std::fopen(c.path.c_str(), "w+b");
            if (c.f) {
                FileHeader n{kCacheMagic, kCacheVersion, 0, AbiWord()};
                std::fwrite(&n, sizeof n, 1, c.f);
                std::fflush(c.f);
                h = n;
                c.ram.resize(sizeof n);
                std::memcpy(c.ram.data(), &n, sizeof n);
            } else {
                c.writable = false;
                Log("[gxm] %s could not be recreated (errno %d); continuing with runtime compile only", c.path.c_str(), errno);
                return;
            }
        } else return;
    }

    if (h.count > 0 && h.count < 100000u) c.index.reserve(h.count);
    if (!c.ram.empty()) {
        uint64_t pos = sizeof h;
        const uint64_t ramSz = c.ram.size();
        while (pos <= ramSz && ramSz - pos >= sizeof(EntryHeader)) {
            EntryHeader e;
            std::memcpy(&e, c.ram.data() + pos, sizeof e);
            const uint64_t alignedSize = (static_cast<uint64_t>(e.size) + 15ull) & ~15ull;
            if (ramSz - pos - sizeof e < alignedSize) break;
            const uint64_t next = pos + sizeof e + alignedSize;
            if (next > 0x7FFFFFFFull) break;
            if (e.flags && e.flags != EntrySum(c.ram.data() + pos + sizeof e, e.size)) break;   // (a damaged program can take the GPU down with it)
            c.index[e.hash] = Entry{0, static_cast<uint32_t>(pos + sizeof e), e.size};
            pos = next;
        }
        if (writable && pos != ramSz) {                    // torn or damaged tail (power loss, a full card): truncate/rewrite clean prefix on disk too
            Log("[gxm] %s: whole up to %u of %u bytes (truncating torn tail)", c.path.c_str(), static_cast<unsigned>(pos), static_cast<unsigned>(ramSz));
            c.ram.resize(static_cast<size_t>(pos));
            if (c.ram.size() >= sizeof(FileHeader)) {
                FileHeader fixedH;
                std::memcpy(&fixedH, c.ram.data(), sizeof fixedH);
                fixedH.count = static_cast<uint32_t>(c.index.size());
                std::memcpy(c.ram.data(), &fixedH, sizeof fixedH);
            }
            if (c.f) { std::fclose(c.f); c.f = nullptr; }
            FILE* wf = std::fopen(c.path.c_str(), "wb");
            if (wf) {
                const bool ok = std::fwrite(c.ram.data(), 1, c.ram.size(), wf) == c.ram.size();
                std::fflush(wf);
                std::fclose(wf);
                if (ok) c.f = std::fopen(c.path.c_str(), "r+b");
            }
            if (!c.f) c.writable = false;
        }
        if (writable) g_cacheSafe = c.ram.size();
        Log("[gxm] %s buffered in RAM (%u KB, %u entries)", c.path.c_str(), static_cast<unsigned>(c.ram.size() >> 10), static_cast<unsigned>(c.index.size()));
        return;
    }

    uint64_t pos = sizeof h;
    const uint64_t fileEnd = end > 0 ? static_cast<uint64_t>(end) : 0ull;
    while (pos <= fileEnd && fileEnd - pos >= sizeof(EntryHeader)) {
        EntryHeader e;
        std::fseek(c.f, static_cast<long>(pos), SEEK_SET);
        if (std::fread(&e, sizeof e, 1, c.f) != 1) break;
        const uint64_t alignedSize = (static_cast<uint64_t>(e.size) + 15ull) & ~15ull;
        if (fileEnd - pos - sizeof e < alignedSize) break;  // torn last entry (power loss while appending): dropped, rewritten next time
        const uint64_t next = pos + sizeof e + alignedSize;
        if (next > 0x7FFFFFFFull) break;
        c.index[e.hash] = Entry{0, static_cast<uint32_t>(pos + sizeof e), e.size};
        pos = next;
    }
    if (writable && pos != fileEnd) {                      // torn tail (power loss while appending): rewrite the file with the whole entries only
        std::vector<uint8_t> keep(static_cast<size_t>(pos));
        std::fseek(c.f, 0, SEEK_SET);
        const bool got = std::fread(keep.data(), 1, keep.size(), c.f) == keep.size();
        std::fclose(c.f);
        c.f = std::fopen(c.path.c_str(), "wb");
        if (c.f && got) std::fwrite(keep.data(), 1, keep.size(), c.f);
        if (c.f) { std::fclose(c.f); c.f = std::fopen(c.path.c_str(), "r+b"); }
        if (!c.f) c.writable = false;
    }
}

bool ReadEntry(CacheFile& c, const Entry& e, std::vector<uint8_t>& out) {
    if (!c.ram.empty()) {
        if (e.off > c.ram.size() || c.ram.size() - e.off < e.size) return false;
        out.resize(e.size);
        std::memcpy(out.data(), c.ram.data() + e.off, e.size);
        return true;
    }
    if (!c.f) return false;
    out.resize(e.size);
    std::fseek(c.f, e.off, SEEK_SET);
    return std::fread(out.data(), 1, e.size, c.f) == e.size;
}

// Writes what the card does not have yet (g_cacheMtx held). The open file can be dead (the console slept) or the card full: the file is opened again once and the same bytes
// go to the same place; if that fails too, this run writes no more shaders (they stay in memory), and the next start cuts the file at the first incomplete entry.
void WriteCacheLocked() {
    g_cacheDirty.store(false, std::memory_order_release);
    if (!g_cache.f) return;
    if (g_cache.ram.empty()) { std::fflush(g_cache.f); return; }
    for (int tries = 0; tries < 2 && g_cache.writable; ++tries) {
        const size_t n = g_cache.ram.size() - g_cacheSafe;
        if (tries) { std::fclose(g_cache.f); g_cache.f = std::fopen(g_cache.path.c_str(), "r+b"); }
        if (g_cache.f && std::fseek(g_cache.f, static_cast<long>(g_cacheSafe), SEEK_SET) == 0 &&
            std::fwrite(g_cache.ram.data() + g_cacheSafe, 1, n, g_cache.f) == n && std::fflush(g_cache.f) == 0) {
            g_cacheSafe += n;
            return;
        }
        if (!g_cache.f) break;
    }
    g_cache.writable = false;
    Log("[gxm] %s cannot be written (card full or removed?): shaders made from now on are made again at the next start", g_cache.path.c_str());
}

void AppendEntry(uint64_t hash, const void* data, uint32_t size) {
    if (g_cache.index.count(hash)) return;
    if (!g_cache.ram.empty()) {                             // the usual way: into the copy in memory, from there to the card (WriteCacheLocked)
        const EntryHeader e{hash, size, EntrySum(data, size)};
        const size_t at = g_cache.ram.size();
        g_cache.ram.resize(at + sizeof e + ((size + 15u) & ~static_cast<size_t>(15)), 0);
        std::memcpy(g_cache.ram.data() + at, &e, sizeof e);
        std::memcpy(g_cache.ram.data() + at + sizeof e, data, size);
        g_cache.index[hash] = Entry{0, static_cast<uint32_t>(at + sizeof e), size};
        if (!g_cache.writable) return;
        g_cacheDirty.store(true, std::memory_order_release);
        if (!g_asyncOn) WriteCacheLocked();                 // (with the worker: when it has nothing to compile)
        return;
    }
    if (!g_cache.f || !g_cache.writable) return;
    std::fseek(g_cache.f, 0, SEEK_END);
    const long pos = std::ftell(g_cache.f);
    if (pos < 0) return;
    EntryHeader e{hash, size, EntrySum(data, size)};
    const uint32_t pad = ((size + 15u) & ~15u) - size;
    std::fwrite(&e, sizeof e, 1, g_cache.f);
    std::fwrite(data, 1, size, g_cache.f);
    static const uint8_t zeros[16] = {};
    if (pad) std::fwrite(zeros, 1, pad, g_cache.f);
    g_cacheDirty.store(true, std::memory_order_release);
    g_cache.index[hash] = Entry{0, static_cast<uint32_t>(pos + sizeof e), size};
}

// ------------------------------------------------------------------------------------------------ translator + compiler
void SetupTranslator() {
    glsl_sema_mode = VGL_MODE_GLOBAL;
    glsl_precision_low = GL_FALSE;
    glsl_custom_bindings_num = 0;
    vglAddSemanticBinding("v_col0", 0, VGL_TYPE_COLOR);
    vglAddSemanticBinding("v_col1", 1, VGL_TYPE_COLOR);
    char n[16];
    for (int i = 0; i < 8; ++i) {
        std::snprintf(n, sizeof n, "v_tex%d", i);
        vglAddSemanticBinding(n, i, VGL_TYPE_TEXCOORD);
    }
    // the fog varying (vgx_shadergen.h FogVaryingName: v_fog, v_fogc, v_fogt<slot>): always TEXCOORD8
    vglAddSemanticBinding("v_uv", 0, VGL_TYPE_TEXCOORD);
    vglAddSemanticBinding("v_fog", 8, VGL_TYPE_TEXCOORD);
    vglAddSemanticBinding("v_fogc", 8, VGL_TYPE_TEXCOORD);
    for (int i = 0; i < 8; ++i) {
        std::snprintf(n, sizeof n, "v_fogt%d", i);
        vglAddSemanticBinding(n, 8, VGL_TYPE_TEXCOORD);
    }
}

#if ML_GXM_ON_VITA
void SharkLogCb(const char* msg, shark_log_level level, int line) {
    if (level == SHARK_LOG_ERROR) Log("[shacc] line %d: %s", line, msg ? msg : "");
}
#endif

// libshacccg's working memory. It used to come from the newlib heap, which on a board has less than 8 MiB free: the compile guard then held every
// job back and missed shaders were never made. A block of its own (physically contiguous memory first, which nothing else here uses; else user
// memory) keeps the compiler out of the game's heap. GXM_SHACC_ARENA_MB=0 goes back to the heap.
#if ML_GXM_ON_VITA
SceClibMspace g_shaccSpace = nullptr;
SceUID g_shaccBlock = -1;
uintptr_t g_shaccLo = 0, g_shaccHi = 0;
void ShaccArenaInit() {
    if (g_shaccSpace) return;
    const char* e = std::getenv("GXM_SHACC_ARENA_MB");
    const int want = e && *e ? std::atoi(e) : 12;
    for (int mb = want; mb >= 4 && !g_shaccSpace; mb -= 4) {
        for (int kind = 0; kind < 2 && !g_shaccSpace; ++kind) {
            const uint32_t size = static_cast<uint32_t>(mb) << 20;
            const SceUID b = sceKernelAllocMemBlock("ml_shacc", kind == 0 ? SCE_KERNEL_MEMBLOCK_TYPE_USER_MAIN_PHYCONT_RW : SCE_KERNEL_MEMBLOCK_TYPE_USER_RW, size, nullptr);
            if (b < 0) continue;
            void* base = nullptr;
            if (sceKernelGetMemBlockBase(b, &base) < 0 || !base) { sceKernelFreeMemBlock(b); continue; }
            g_shaccSpace = sceClibMspaceCreate(base, size);
            if (!g_shaccSpace) { sceKernelFreeMemBlock(b); continue; }
            g_shaccBlock = b;
            g_shaccLo = reinterpret_cast<uintptr_t>(base);
            g_shaccHi = g_shaccLo + size;
            Log("[gxm] shader compiler arena: %d MiB %s", mb, kind == 0 ? "physically contiguous" : "user memory");
        }
    }
    if (!g_shaccSpace && want > 0) Log("[gxm] no memory block for the shader compiler: it uses the game heap (compiles wait when that is low)");
}
void* ShaccAlloc(size_t n) {
    if (g_shaccSpace) if (void* p = sceClibMspaceMalloc(g_shaccSpace, n)) return p;
    return std::malloc(n);
}
void ShaccFree(void* p) {
    const uintptr_t a = reinterpret_cast<uintptr_t>(p);
    if (a >= g_shaccLo && a < g_shaccHi) sceClibMspaceFree(g_shaccSpace, p);
    else std::free(p);
}
void ShaccArenaEnd() {
    if (g_shaccSpace) sceClibMspaceDestroy(g_shaccSpace);
    if (g_shaccBlock >= 0) sceKernelFreeMemBlock(g_shaccBlock);
    g_shaccSpace = nullptr; g_shaccBlock = -1; g_shaccLo = g_shaccHi = 0;
}
bool HasShaccArena() { return g_shaccSpace != nullptr; }
#else
void ShaccArenaInit() {}
void* ShaccAlloc(size_t n) { return std::malloc(n); }
void ShaccFree(void* p) { std::free(p); }
void ShaccArenaEnd() {}
#endif

bool StartCompiler() {
    ShaccArenaInit();
    shark_set_allocators(ShaccAlloc, ShaccFree);
    const char* path = g_haveShaccPath ? g_shaccPath.c_str() : nullptr;
    const bool up = shark_init(path) >= 0 || (!path && shark_init("ur0:data/external/libshacccg.suprx") >= 0);
    g_sharkUp.store(up, std::memory_order_release);
    g_canCompile.store(up, std::memory_order_release);
    if (!up) Log("[gxm] libshacccg not found: only pre-compiled shaders (pack / cache) can be used");
    else {
#if ML_GXM_ON_VITA
        shark_install_log_cb(SharkLogCb);
#endif
        SetupTranslator();
    }
    return up;
}

// returns a malloc'ed GXP image (size in `size`), or nullptr; caller holds g_compileMtx
uint8_t* CompileGlsl(bool fragment, const char* glsl, uint32_t& size) {
    if (g_lazyPending.load(std::memory_order_acquire)) {
        g_compilerStarting.store(true, std::memory_order_release);
        if (g_lazyPending.exchange(false, std::memory_order_acq_rel)) { // first miss of this run: load the compiler now (a complete pack never pays for it)
            const double t0 = NowMs();
            const bool up = StartCompiler();
            g_compilerStarting.store(false, std::memory_order_release);
            Log("[gxm] compiler loaded lazily on the first shader miss (%s, %.0f ms)", up ? "ok" : "unavailable", NowMs() - t0);
        } else {
            g_compilerStarting.store(false, std::memory_order_release);
        }
    }
    if (!g_canCompile.load(std::memory_order_relaxed)) return nullptr;
    g_lazyMisses.fetch_add(1, std::memory_order_relaxed);
    shader s;
    std::memset(&s, 0, sizeof s);
    s.type = fragment ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER;
    s.is_glsl = GL_TRUE;
    const size_t n = std::strlen(glsl);
    s.source = static_cast<char*>(std::malloc(n + 1));
    if (!s.source) return nullptr;
    std::memcpy(s.source, glsl, n + 1);
    glsl_current_ref_idx = 0;
    glsl_translator_process(&s);       // GLSL ES 1.0 text -> Cg (vitaGL's rewriter)
    if (!s.source) return nullptr;
    const shark_type stype = fragment ? SHARK_FRAGMENT_SHADER : SHARK_VERTEX_SHADER;
    const int32_t useFp = fragment ? kCompilerOpts.fsFastPrec : kCompilerOpts.vsFastPrec;
    const int32_t useFi = fragment ? kCompilerOpts.fsFastInt : kCompilerOpts.vsFastInt;
    const uint32_t srcLen = static_cast<uint32_t>(std::strlen(s.source));
    uint32_t sz = srcLen;
    SceGxmProgram* prog = shark_compile_shader_extended(s.source, &sz, stype, static_cast<shark_opt>(kCompilerOpts.opt), kCompilerOpts.fastmath, useFp, useFi);   // options = kCompilerOpts (part of the pack ABI)
    char* prefixed = nullptr;
    if (!prog || !sz) {
        static const char kDisable7203[] = "#pragma warning (disable:7203)\n";
        const char* retrySrc = s.source;
        uint32_t retryLen = srcLen;
        if (std::strncmp(s.source, kDisable7203, sizeof(kDisable7203) - 1) != 0) {
            retryLen = srcLen + static_cast<uint32_t>(sizeof(kDisable7203) - 1);
            prefixed = static_cast<char*>(std::malloc(retryLen + 1));
            if (prefixed) {
                std::memcpy(prefixed, kDisable7203, sizeof(kDisable7203) - 1);
                std::memcpy(prefixed + sizeof(kDisable7203) - 1, s.source, srcLen + 1);
                retrySrc = prefixed;
            } else {
                retryLen = srcLen;
            }
        }
        if (prefixed) {
            shark_clear_output();
            sz = retryLen;
            prog = shark_compile_shader_extended(retrySrc, &sz, stype, static_cast<shark_opt>(kCompilerOpts.opt), kCompilerOpts.fastmath, useFp, useFi);
            if (prog && sz) Log("[gxm] %s shader compiled on retry (#pragma disable:7203)", fragment ? "fragment" : "vertex");
        }
        const bool isHalf = fragment && (useFp != SHARK_DISABLE || std::strstr(glsl, "#define hfloat half") != nullptr || std::strstr(s.source, "half") != nullptr);
        if ((!prog || !sz) && (kCompilerOpts.opt == SHARK_OPT_FAST || isHalf)) {
            shark_clear_output();
            sz = retryLen;
            prog = shark_compile_shader_extended(retrySrc, &sz, stype, SHARK_OPT_SAFE, kCompilerOpts.fastmath, SHARK_DISABLE, SHARK_DISABLE);
            if (prog && sz) Log("[gxm] %s shader compiled on retry (SHARK_OPT_SAFE%s)", fragment ? "fragment" : "vertex", isHalf ? ", fp32" : "");
            else if (isHalf) Log("[gxm] fragment half-precision shader failed at SHARK_OPT_SAFE");
        }
    }
    if (!prog || !sz) {
        Log("[gxm] %s shader failed to compile; Cg text follows\n%.2048s", fragment ? "fragment" : "vertex", s.source ? s.source : "");
        std::free(prefixed);
        std::free(s.source);
        shark_clear_output();
        return nullptr;
    }
    std::free(prefixed);
    std::free(s.source);
    uint8_t* copy = static_cast<uint8_t*>(memalign(16, (sz + 15u) & ~15u));
    if (!copy) { shark_clear_output(); return nullptr; }
    std::memcpy(copy, prog, sz);
    shark_clear_output();
    size = sz;
    return copy;
}

// Compile raw Cg source directly through libvitashark (no GLSL translation) for hand-tuned utility shaders (e.g. EdgeAA+CAS). Caller holds g_compileMtx.
uint8_t* CompileCg(bool fragment, const char* cgSrc, uint32_t& size, bool fastPrec) {
    if (g_lazyPending.load(std::memory_order_acquire)) {
        g_compilerStarting.store(true, std::memory_order_release);
        if (g_lazyPending.exchange(false, std::memory_order_acq_rel)) {
            const double t0 = NowMs();
            const bool up = StartCompiler();
            g_compilerStarting.store(false, std::memory_order_release);
            Log("[gxm] compiler loaded lazily for Cg utility shader (%s, %.0f ms)", up ? "ok" : "unavailable", NowMs() - t0);
        } else {
            g_compilerStarting.store(false, std::memory_order_release);
        }
    }
    if (!g_canCompile.load(std::memory_order_relaxed)) return nullptr;
    const shark_type stype = fragment ? SHARK_FRAGMENT_SHADER : SHARK_VERTEX_SHADER;
    const int32_t useFp = (fragment && fastPrec) ? SHARK_ENABLE : SHARK_DISABLE;
    const int32_t useFi = fragment ? kCompilerOpts.fsFastInt : kCompilerOpts.vsFastInt;
    const uint32_t srcLen = static_cast<uint32_t>(std::strlen(cgSrc));
    uint32_t sz = srcLen;
    SceGxmProgram* prog = shark_compile_shader_extended(cgSrc, &sz, stype, static_cast<shark_opt>(kCompilerOpts.opt), kCompilerOpts.fastmath, useFp, useFi);
    if (!prog || !sz) {
        shark_clear_output();
        sz = srcLen;
        prog = shark_compile_shader_extended(cgSrc, &sz, stype, SHARK_OPT_SAFE, kCompilerOpts.fastmath, SHARK_DISABLE, SHARK_DISABLE);
    }
    if (!prog || !sz) {
        Log("[gxm] %s Cg utility shader failed to compile", fragment ? "fragment" : "vertex");
        shark_clear_output();
        return nullptr;
    }
    uint8_t* copy = static_cast<uint8_t*>(memalign(16, (sz + 15u) & ~15u));
    if (!copy) { shark_clear_output(); return nullptr; }
    std::memcpy(copy, prog, sz);
    shark_clear_output();
    size = sz;
    return copy;
}

bool Register(Shader& sh, uint8_t* gxp) {
    const SceGxmProgram* p = reinterpret_cast<const SceGxmProgram*>(gxp);
    g_regErr = 0;
    if ((g_regErr = sceGxmProgramCheck(p)) < 0) { std::free(gxp); return false; }
    if ((g_regErr = sceGxmShaderPatcherRegisterProgram(G.patcher, p, &sh.id)) < 0) { std::free(gxp); return false; }
    sh.prog = sceGxmShaderPatcherGetProgramFromId(sh.id);
    sh.uniformBytes = sceGxmProgramGetDefaultUniformBufferSize(sh.prog);
    sh.shadow.assign((sh.uniformBytes + 3) / 4, 0u);
    for (uint32_t& a : sh.applied) a = kNoBlock;
    for (int8_t& u : sh.samplerUnit) u = -1;
    for (int16_t& r : sh.attrReg) r = -1;
    for (int16_t& r : sh.util) r = -1;
    for (bool& h : sh.utilHalf) h = false;
    static const char* const kUni[US_COUNT] = {"u_proj", "u_mv", "u_tm", "u_ptm", "u_pal", "u_lt", "u_tev"};
    const uint32_t count = sceGxmProgramGetParameterCount(sh.prog);
    unsigned placed = 0;                                           // uniforms this back end found a home for
    for (uint32_t i = 0; i < count; ++i) {
        const SceGxmProgramParameter* par = sceGxmProgramGetParameter(sh.prog, i);
        const char* name = sceGxmProgramParameterGetName(par);
        const SceGxmParameterCategory cat = sceGxmProgramParameterGetCategory(par);
        if (cat == SCE_GXM_PARAMETER_CATEGORY_ATTRIBUTE) {
            static const char* const kAt[AT_COUNT] = {"a_pos", "a_nrm", "a_col0", "a_col1", "a_tex0", "a_tex1", "a_tex2", "a_tex3", "a_tex4", "a_tex5", "a_tex6", "a_tex7", "a_tmi0", "a_tmi1"};
            const uint32_t reg = sceGxmProgramParameterGetResourceIndex(par);   // a register number, four an attribute: the fifth attribute is at 16
            for (int a = 0; a < AT_COUNT; ++a)
                if (!std::strcmp(name, kAt[a]) && reg < kMaxAttrRegister) { sh.attrReg[a] = static_cast<int16_t>(reg); sh.attrNeed |= 1u << a; }
        } else if (cat == SCE_GXM_PARAMETER_CATEGORY_SAMPLER) {
            const uint32_t unit = sceGxmProgramParameterGetResourceIndex(par);
            if (unit < 16u) {
                if (!std::strncmp(name, "u_tex", 5) && name[5] >= '0' && name[5] <= '7' && !name[6]) sh.samplerUnit[name[5] - '0'] = static_cast<int8_t>(unit);
                else if (!std::strcmp(name, "u_src")) sh.srcUnit = static_cast<int8_t>(unit);
            }
        } else if (cat == SCE_GXM_PARAMETER_CATEGORY_UNIFORM && sceGxmProgramParameterGetContainerIndex(par) == kDefaultUniformContainer) {
            const uint32_t off = sceGxmProgramParameterGetResourceIndex(par);
            ++placed;
            if (name[0] == 'u' && name[1] == '_' && name[2] >= 'a' && name[2] <= 'h' && !name[3] && off < sh.shadow.size()) {
                sh.util[name[2] - 'a'] = static_cast<int16_t>(off);
                sh.utilHalf[name[2] - 'a'] = (sceGxmProgramParameterGetType(par) == SCE_GXM_PARAMETER_TYPE_F16);
            }
            for (int u = 0; u < US_COUNT; ++u) {
                if (std::strcmp(name, kUni[u])) continue;
                UniformSlot& s = sh.slot[u];
                if (off < sh.shadow.size()) s.wordOffset = static_cast<int16_t>(off);
                const uint32_t arr = sceGxmProgramParameterGetArraySize(par);
                s.rows = static_cast<uint16_t>(u == US_PROJ ? 4 : (arr ? arr : 1));
                s.half = sceGxmProgramParameterGetType(par) == SCE_GXM_PARAMETER_TYPE_F16;
            }
        }
    }
    if (sh.uniformBytes && !placed) {                              // never silent: such a shader draws with zeros
        static uint32_t logs = 0;
        if (logs < 4u) {
            ++logs;
            static const char* const msg = "[gxm] shader with %u uniform bytes and no default-buffer uniform found: it will draw black";
#if ML_GXM_ON_VITA
            if (melee_vita_log_warn) melee_vita_log_warn(msg, static_cast<unsigned>(sh.uniformBytes));   // in every build: the player build drops Log()
            else
#endif
                Log(msg, static_cast<unsigned>(sh.uniformBytes));
        }
    }
    return true;
}

uint8_t* FetchFromFile(CacheFile& c, uint64_t h, std::atomic<uint32_t>& counter, uint32_t& size, std::vector<uint8_t>& scratch) {
    auto it = c.index.find(h);
    if (it == c.index.end()) return nullptr;
    const Entry& e = it->second;
    if (!c.ram.empty()) {
        if (e.off > c.ram.size() || c.ram.size() - e.off < e.size) return nullptr;
        size = e.size;
        uint8_t* gxp = static_cast<uint8_t*>(memalign(16, (size + 15u) & ~15u));
        if (!gxp) return nullptr;
        std::memcpy(gxp, c.ram.data() + e.off, size);
        counter.fetch_add(1, std::memory_order_relaxed);
        return gxp;
    }
    if (!ReadEntry(c, e, scratch)) return nullptr;
    size = e.size;
    uint8_t* gxp = static_cast<uint8_t*>(memalign(16, (size + 15u) & ~15u));
    if (!gxp) return nullptr;
    std::memcpy(gxp, scratch.data(), size);
    counter.fetch_add(1, std::memory_order_relaxed);
    return gxp;
}

uint8_t* FetchCachedGxp(uint64_t h, bool& inPack, bool& inCache, uint32_t& size) {
    inPack = false;
    inCache = false;
    uint8_t* gxp = FetchFromFile(g_pack, h, g_fromPack, size, g_scratch);
    if (gxp) { inPack = true; return gxp; }
    std::lock_guard<FastMtx> clk(g_cacheMtx);
    gxp = FetchFromFile(g_cache, h, g_fromCache, size, g_scratch);
    if (gxp) inCache = true;
    return gxp;
}

void LogPackMiss(uint64_t h, bool fragment, uint16_t vgxId, bool inCache, const char* viaFile, const char* viaLog) {
    if (!g_missLog || !g_missSeen.insert(h).second) return;
    std::fprintf(g_missLog, "%016llx %c id=%u scene=%s frame=%llu via=%s\n", static_cast<unsigned long long>(h), fragment ? 'F' : 'V',
                 static_cast<unsigned>(vgxId), vgx::shaderdump::St().scene, static_cast<unsigned long long>(G.frame), inCache ? "card-cache" : viaFile);
    std::fflush(g_missLog);    // a game closed from the LiveArea never reaches ShaderShutdown: the lines would be lost
    Log("[gxm] pack-miss %016llx %c scene=%s (%s)", static_cast<unsigned long long>(h), fragment ? 'F' : 'V',
        vgx::shaderdump::St().scene, inCache ? "card cache" : viaLog);
}

void FlushCacheIfDirty() {
    if (!g_cacheDirty.load(std::memory_order_acquire)) return;
    std::lock_guard<FastMtx> clk(g_cacheMtx);
    if (g_cacheDirty.load(std::memory_order_relaxed)) WriteCacheLocked();
}

#if ML_GXM_ON_VITA
bool HasCompileHeapHeadroom(bool forceCheck = false) {
    if (&_newlib_heap_size_user == nullptr || _newlib_heap_size_user == 0u) return true;
    const double now = NowMs();
    if (!forceCheck && g_heapCheckOk && (now - g_heapCheckLastMs) < 500.0) return true;
    g_heapCheckLastMs = now;
    const struct mallinfo mi = mallinfo();
    const int64_t freeBytes = static_cast<int64_t>(_newlib_heap_size_user) - static_cast<int64_t>(mi.uordblks);
    // with the compiler in its own arena the heap only holds the translator's text work
    const int64_t need = HasShaccArena() ? kMinCompileHeapBytes / 4 : kMinCompileHeapBytes;
    g_heapCheckOk = (freeBytes >= need);
    if (!g_heapCheckOk && (now - g_heapWarnLastMs) >= 2000.0) {
        g_heapWarnLastMs = now;
        Log("[gxm] async shader compile guard: low heap (%.1f MiB free < %.1f MiB)",
            static_cast<double>(freeBytes) / (1024.0 * 1024.0), static_cast<double>(need) / (1024.0 * 1024.0));
    }
    return g_heapCheckOk;
}
#else
bool HasCompileHeapHeadroom(bool = false) { return true; }
#endif

// Caller holds g_queueMtx and g_compileQueue is non-empty.
// Priority order (Galaxy/Melee pattern):
//   1. Highest lastAskBucket = pendingLastMs / 100u (what is on screen right now compiles first)
//   2. Highest pendingAsks (most-drawn shader compiles before 1-draw particles)
//   3. Oldest queuedAtMs tie-breaker
CompileJob PickCompileJobLocked() {
    size_t bestIdx = 0;
    uint32_t bestBucket = 0;
    uint32_t bestAsks = 0;
    uint64_t bestQueued = UINT64_MAX;
    for (size_t i = 0; i < g_compileQueue.size(); ++i) {
        const CompileJob& j = g_compileQueue[i];
        const uint32_t lastMs = j.owner ? j.owner->pendingLastMs.load(std::memory_order_relaxed) : 0u;
        const uint32_t bucket = lastMs / 100u;
        const uint32_t asks = j.owner ? j.owner->pendingAsks.load(std::memory_order_relaxed) : 0u;
        const bool better = (i == 0) ||
                            (bucket > bestBucket) ||
                            (bucket == bestBucket && asks > bestAsks) ||
                            (bucket == bestBucket && asks == bestAsks && j.queuedAtMs < bestQueued);
        if (better) {
            bestIdx = i;
            bestBucket = bucket;
            bestAsks = asks;
            bestQueued = j.queuedAtMs;
        }
    }
    CompileJob picked = std::move(g_compileQueue[bestIdx]);
    if (bestIdx + 1 < g_compileQueue.size()) {
        g_compileQueue[bestIdx] = std::move(g_compileQueue.back());
    }
    g_compileQueue.pop_back();
    return picked;
}

void WorkerLoop() {
    for (;;) {
        CompileJob job;
#if ML_GXM_ON_VITA
        for (;;) {
            bool stopNow = false;
            bool gotJob = false;
            {
                std::lock_guard<FastMtx> lk(g_queueMtx);
                if (g_workerStop) {
                    stopNow = true;
                } else if (!g_compileQueue.empty()) {
                    job = PickCompileJobLocked();
                    gotJob = true;
                }
            }
            if (gotJob) break;
            FlushCacheIfDirty();
            if (stopNow) return;
            if (g_workerSema >= 0) {
                SceUInt timeout = 15u * 1000u * 1000u;
                sceKernelWaitSema(g_workerSema, 1, &timeout);
            } else {
                sceKernelDelayThread(1000);
            }
        }
#else
        {
            std::unique_lock<FastMtx> lk(g_queueMtx);
            for (;;) {
                if (g_workerStop) {
                    lk.unlock();
                    FlushCacheIfDirty();
                    return;
                }
                if (!g_compileQueue.empty()) {
                    job = PickCompileJobLocked();
                    break;
                }
                lk.unlock();
                FlushCacheIfDirty();
                lk.lock();
                if (g_workerStop) {
                    lk.unlock();
                    FlushCacheIfDirty();
                    return;
                }
                if (!g_compileQueue.empty()) {
                    job = PickCompileJobLocked();
                    break;
                }
                g_compileCv.wait_for(lk, std::chrono::seconds(15), [] { return g_workerStop || !g_compileQueue.empty(); });
            }
        }
#endif
        uint8_t* gxp = nullptr;
        uint32_t size = 0;
        bool fresh = false;
        bool cached = false;
        {
            std::lock_guard<FastMtx> clk(g_cacheMtx);
            auto it = g_cache.index.find(job.hash);
            if (it != g_cache.index.end()) {
                std::vector<uint8_t> tmp;
                if (ReadEntry(g_cache, it->second, tmp)) {
                    size = it->second.size;
                    gxp = static_cast<uint8_t*>(memalign(16, (size + 15u) & ~15u));
                    if (gxp) {
                        std::memcpy(gxp, tmp.data(), size);
                        cached = true;
                    }
                }
            }
        }
        if (!gxp) {
            bool heapOk = HasCompileHeapHeadroom();
#if ML_GXM_ON_VITA
            if (!heapOk) {
                sceKernelDelayThread(100u * 1000u);
                {
                    std::lock_guard<FastMtx> lk(g_queueMtx);
                    if (g_workerStop) {
                        FlushCacheIfDirty();
                        return;
                    }
                }
                heapOk = HasCompileHeapHeadroom(true);
            }
#endif
            if (!heapOk) {
                std::lock_guard<FastMtx> lk(g_queueMtx);
                if (g_workerStop) break;
                g_compileQueue.push_back(std::move(job));
                continue;
            }
            {
                std::lock_guard<FastMtx> mlk(g_compileMtx);
                gxp = CompileGlsl(job.fragment, job.text.c_str(), size);
            }
            if (gxp) {
                fresh = true;
                std::lock_guard<FastMtx> clk(g_cacheMtx);
                AppendEntry(job.hash, gxp, size);
            }
        }
        {
            std::lock_guard<FastMtx> lk(g_queueMtx);
            if (g_workerStop) {
                std::free(gxp);
                break;
            }
            g_completedQueue.push_back(CompletedGxp{job.hash, job.fragment, gxp, size, fresh, cached, std::move(job.text)});
            g_completedCount.fetch_add(1, std::memory_order_release);
        }
    }
    FlushCacheIfDirty();
}

#if ML_GXM_ON_VITA
int WorkerThreadEntry(SceSize, void*) {
    // Hard Galaxy/Melee Vita safety guard: libshacccg MUST run on Cores 1-2 (0x60000), NEVER Core 0 or Core 3 (0x80000 freezes the Vita).
    sceKernelChangeThreadCpuAffinityMask(0, 0x60000);
    const int mask = sceKernelGetThreadCpuAffinityMask(0);
    if (mask < 0 || (mask & 0x80000) != 0) {
        Log("[gxm] async shader worker refused to run: unsafe CPU affinity mask 0x%x (Core 3 forbidden)",
            static_cast<unsigned>(mask));
        std::lock_guard<FastMtx> lk(g_queueMtx);
        g_asyncOn = false;
        g_workerRunning = false;
        g_compileQueue.clear();
        return -1;
    }
    WorkerLoop();
    return 0;
}
#endif

void StartAsyncWorker() {
    g_workerStop = false;
    g_completedCount.store(0, std::memory_order_relaxed);
    g_cacheMtx.Init("ml_shc_c");
    g_compileMtx.Init("ml_shc_m");
    g_queueMtx.Init("ml_shc_q");
#if ML_GXM_ON_VITA
    g_heapCheckLastMs = -1000.0;
    g_heapCheckOk = true;
    g_heapWarnLastMs = -10000.0;
    g_workerSema = sceKernelCreateSema("ml_shc_sem", 0, 0, 1024, nullptr);
    constexpr int kMask = 0x60000;       // strictly Cores 1-2 (never Core 0 or Core 3)
    constexpr int kPrio = 0xBF;          // lowest user priority (never preempts vgx-back / vgx-front / audio-mix)
    constexpr int kStack = 512 * 1024;   // 512 KiB for deep libshacccg recursion
    g_workerTid = sceKernelCreateThread("ml_gxm_shc", WorkerThreadEntry, kPrio, kStack, 0, kMask, nullptr);
    if (g_workerTid < 0 || sceKernelStartThread(g_workerTid, 0, nullptr) < 0) {
        if (g_workerTid >= 0) { sceKernelDeleteThread(g_workerTid); g_workerTid = -1; }
        if (g_workerSema >= 0) { sceKernelDeleteSema(g_workerSema); g_workerSema = -1; }
        Log("[gxm] async shader worker failed to start; falling back to synchronous compile");
        g_asyncOn = false;
        return;
    }
    g_workerRunning = true;
    Log("[gxm] async shader worker started (mask 0x%05x, prio 0x%x, stack %u KiB)",
        static_cast<unsigned>(kMask), static_cast<unsigned>(kPrio), static_cast<unsigned>(kStack >> 10));
#else
    g_workerThread = std::thread(WorkerLoop);
    g_workerRunning = true;
    Log("[gxm] async shader worker started");
#endif
}

void StopAsyncWorker() {
    if (g_workerRunning) {
        {
            std::lock_guard<FastMtx> lk(g_queueMtx);
            g_workerStop = true;
            g_compileQueue.clear();
        }
#if ML_GXM_ON_VITA
        if (g_workerSema >= 0) sceKernelSignalSema(g_workerSema, 1);
        if (g_workerTid >= 0) {
            sceKernelWaitThreadEnd(g_workerTid, nullptr, nullptr);
            sceKernelDeleteThread(g_workerTid);
            g_workerTid = -1;
        }
        if (g_workerSema >= 0) { sceKernelDeleteSema(g_workerSema); g_workerSema = -1; }
#else
        g_compileCv.notify_all();
        if (g_workerThread.joinable()) g_workerThread.join();
#endif
        g_workerRunning = false;
    }
    {
        std::lock_guard<FastMtx> lk(g_queueMtx);
        for (CompletedGxp& c : g_completedQueue) std::free(c.gxp);
        g_completedQueue.clear();
        g_completedCount.store(0, std::memory_order_release);
        g_compileQueue.clear();
        g_workerStop = false;
    }
    for (Shader* sh : g_pendingShaders) sh->pending = false;
    g_pendingShaders.clear();
    g_pendingByHash.clear();
    g_asyncOn = false;
}

} // namespace

uint64_t ShaderHash(bool fragment, const char* text, size_t len) {
    return XXH64(text, len, 0x4D503547ull + (fragment ? 1 : 0) + (static_cast<uint64_t>(kCacheVersion) << 8));
}

bool ShaderInit(const MlGxmConfig& cfg) {
    if (cfg.shader_pack_path) { g_pack.path = cfg.shader_pack_path; ScanFile(g_pack, false); }
    if (cfg.shader_cache_path) { g_cache.path = cfg.shader_cache_path; ScanFile(g_cache, true); }
    if (cfg.harvest_log && cfg.shader_cache_path) g_harvest = std::fopen((std::string(cfg.shader_cache_path) + ".log").c_str(), "a");
    if (cfg.miss_log_path) { g_missLog = std::fopen(cfg.miss_log_path, "a"); if (g_missLog) { std::fprintf(g_missLog, "# run start; abi %08x [%s]; pack %u entries\n", AbiWord(), AbiString().c_str(), static_cast<unsigned>(g_pack.index.size())); std::fflush(g_missLog); } }
    Log("[gxm] shader abi %08x [%s]", AbiWord(), AbiString().c_str());
    Log("[gxm] shader pack %u entries, card cache %u entries", static_cast<unsigned>(g_pack.index.size()), static_cast<unsigned>(g_cache.index.size()));
    if (cfg.compile_shaders) {
        g_haveShaccPath = cfg.shacccg_path != nullptr;
        if (g_haveShaccPath) g_shaccPath = cfg.shacccg_path;
        // lazy while a pack / cache exists (and no harvest run): a complete pack never loads the compiler; with nothing to load from, start it now
        if (!cfg.harvest_log && (!g_pack.index.empty() || !g_cache.index.empty())) {
            g_lazyPending.store(true, std::memory_order_release);
            Log("[gxm] shader compiler deferred until the first miss");
        } else StartCompiler();
    }
#if ML_GXM_ON_VITA
    bool wantAsync = cfg.compile_shaders != 0 && cfg.harvest_log == 0;
#else
    bool wantAsync = false;
#endif
    // Honour both GXM_ASYNC_SHADERS and Safe Start / release config.txt GXV_ASYNC_SHADERS.
    if (const char* e = std::getenv("GXV_ASYNC_SHADERS")) {
        wantAsync = (std::atoi(e) != 0) && (cfg.compile_shaders != 0) && (cfg.harvest_log == 0);
    }
    if (const char* e = std::getenv("GXM_ASYNC_SHADERS")) {
        wantAsync = (std::atoi(e) != 0) && (cfg.compile_shaders != 0) && (cfg.harvest_log == 0);
    }
    g_asyncOn = wantAsync;
    if (g_asyncOn) StartAsyncWorker();
    else Log("[gxm] async shader worker off (synchronous)");
    return g_sharkUp.load(std::memory_order_relaxed) || g_lazyPending.load(std::memory_order_relaxed) || !g_pack.index.empty() || !g_cache.index.empty();
}

void ShaderShutdown() {
    StopAsyncWorker();
    FlushCacheIfDirty();
    const bool up = g_sharkUp.load(std::memory_order_relaxed);
    const bool lazy = g_lazyPending.load(std::memory_order_relaxed);
    if (up || lazy) Log("[gxm] shader compiler %s; %u compiles through it", up ? "loaded" : "never loaded", g_lazyMisses.load(std::memory_order_relaxed));
    g_lazyPending.store(false, std::memory_order_relaxed);
    g_compilerStarting.store(false, std::memory_order_relaxed);
    g_lazyMisses.store(0, std::memory_order_relaxed);
    if (up) shark_end();
    ShaccArenaEnd();
    if (g_pack.f) std::fclose(g_pack.f);
    if (g_cache.f) std::fclose(g_cache.f);
    g_cacheDirty.store(false, std::memory_order_relaxed);
    if (g_harvest) std::fclose(g_harvest);
    if (g_missLog) { std::fflush(g_missLog); std::fclose(g_missLog); }
    g_missLog = nullptr; g_missSeen.clear();
    g_pack = CacheFile{}; g_cache = CacheFile{};
    for (Shader* s : g_vs) delete s;
    for (Shader* s : g_fs) delete s;
    for (auto& kv : g_util) delete kv.second;
    for (Shader* s : g_unadopted) delete s;
    g_unadopted.clear(); g_preloaded.clear();
    g_vs.clear(); g_fs.clear(); g_util.clear();
    g_sharkUp.store(false, std::memory_order_relaxed);
    g_canCompile.store(false, std::memory_order_relaxed);
    g_cacheMtx.Destroy();
    g_compileMtx.Destroy();
    g_queueMtx.Destroy();
}

enum FailWhy { F_OK, F_NOCOMPILER, F_COMPILE, F_REGISTER };

static void MarkFailed(Shader& sh, uint64_t h, FailWhy why, const char* text, size_t len) {
    sh.failed = true;
    sh.retryable = false;
    g_failed.fetch_add(1, std::memory_order_relaxed);
    // logged once here; every later draw with this program is dropped (counted as skipped) until a retry brings it back
    Log("[gxm] %s shader %u (hash %016llx) FAILED: %s; its draws are dropped (counted as skipped)",
        sh.fragment ? "fragment" : "vertex", static_cast<unsigned>(sh.vgxId), static_cast<unsigned long long>(h),
        why == F_NOCOMPILER ? "not in the pack/cache and no shader compiler" : why == F_COMPILE ? "the compiler rejected it" : "the GPU library refused the program");
    if (why == F_REGISTER) {
        Log("[gxm]   register error 0x%08x; retrying after 300 pictures (3 tries)", static_cast<unsigned>(g_regErr));
        sh.retryable = true;
        sh.retryAt = G.frame + 300;
        sh.failText.assign(text, len);
    }
}

static void FinishCompleted(CompletedGxp& item) {
    if (item.fresh) {
        const uint32_t total = g_compiled.fetch_add(1, std::memory_order_relaxed) + 1u;
        if (G.cfg.shader_compiled_hook) G.cfg.shader_compiled_hook(total);
    } else if (item.cached) {
        g_fromCache.fetch_add(1, std::memory_order_relaxed);
    }
    auto pit = g_pendingByHash.find(item.hash);
    if (pit == g_pendingByHash.end() || pit->second.empty()) {
        std::free(item.gxp);
        item.gxp = nullptr;
        return;
    }
    std::vector<Shader*> waiters = std::move(pit->second);
    g_pendingByHash.erase(pit);
    for (size_t i = 0; i < waiters.size(); ++i) {
        Shader* sh = waiters[i];
        g_pendingShaders.erase(sh);
        sh->pending = false;
        uint8_t* gxpForSh = nullptr;
        if (item.gxp) {
            if (i + 1 == waiters.size()) {
                gxpForSh = item.gxp;
                item.gxp = nullptr;
            } else {
                gxpForSh = static_cast<uint8_t*>(memalign(16, (item.size + 15u) & ~15u));
                if (gxpForSh) std::memcpy(gxpForSh, item.gxp, item.size);
            }
        }
        if (!gxpForSh) {
            MarkFailed(*sh, item.hash, g_canCompile.load(std::memory_order_relaxed) ? F_COMPILE : F_NOCOMPILER, nullptr, 0);
            continue;
        }
        if (!Register(*sh, gxpForSh)) {
            MarkFailed(*sh, item.hash, F_REGISTER, item.text.c_str(), item.text.size());
            continue;
        }
        sh->failed = false;
        sh->retryable = false;
        sh->failText.clear();
    }
    if (item.gxp) {
        std::free(item.gxp);
        item.gxp = nullptr;
    }
}

void ShaderNotePendingDraw(Shader* sh) {
    if (!sh || !sh->pending) return;
    sh->pendingAsks.fetch_add(1u, std::memory_order_relaxed);
    sh->pendingLastMs.store(static_cast<uint32_t>(NowMs()), std::memory_order_relaxed);
}

void ShaderDrainCompleted(double budgetMs) {
    if (!g_asyncOn || g_completedCount.load(std::memory_order_acquire) == 0) return;
    const double startMs = (budgetMs > 0.0) ? NowMs() : 0.0;
    for (;;) {
        CompletedGxp item;
        {
            std::lock_guard<FastMtx> lk(g_queueMtx);
            if (g_completedQueue.empty()) {
                g_completedCount.store(0, std::memory_order_release);
                break;
            }
            item = std::move(g_completedQueue.front());
            g_completedQueue.pop_front();
            g_completedCount.store(static_cast<uint32_t>(g_completedQueue.size()), std::memory_order_release);
        }
        FinishCompleted(item);
        if (budgetMs > 0.0 && (NowMs() - startMs) >= budgetMs) break;
    }
}

static void DrainCompleted() {
    ShaderDrainCompleted(4.0);
}

static void EvictBadCachedGxp(uint64_t h, bool inPack, bool inCache) {
    if (inPack) g_pack.index.erase(h);
    if (inCache) {
        std::lock_guard<FastMtx> clk(g_cacheMtx);
        g_cache.index.erase(h);
    }
}

static FailWhy TryBuild(Shader& sh, bool fragment, const char* text, size_t len) {
    const uint64_t h = ShaderHash(fragment, text, len);
    uint32_t size = 0;
    bool fresh = false;
    bool inPack = false, inCache = false;
    uint8_t* gxp = FetchCachedGxp(h, inPack, inCache, size);
    if (!inPack) LogPackMiss(h, fragment, sh.vgxId, inCache, "compile", "compiles now");
    if (gxp) {
        if (Register(sh, gxp)) return F_OK;
        // Cached/packed GXP failed sceGxmProgramCheck or patcher register: evict the bad entry and fall back cleanly to runtime compile!
        Log("[gxm] cached %s shader %016llx rejected (0x%08x); evicting and falling back to runtime compile",
            fragment ? "fragment" : "vertex", static_cast<unsigned long long>(h), static_cast<unsigned>(g_regErr));
        EvictBadCachedGxp(h, inPack, inCache);
        gxp = nullptr;
        inPack = inCache = false;
    }
    // with the worker running, a retry from a draw (patcher refusal) never compiles here: that would hold a picture for a second
    // (the back end's own shaders, id 0xFFFF, are asked for once, at start, before any picture: those are compiled here)
    if (!inPack && !inCache && (!g_asyncOn || sh.vgxId == 0xFFFF)) {
        {
            std::lock_guard<FastMtx> mlk(g_compileMtx);
            gxp = CompileGlsl(fragment, text, size);
        }
        if (gxp) {
            const uint32_t total = g_compiled.fetch_add(1, std::memory_order_relaxed) + 1u;
            if (G.cfg.shader_compiled_hook) G.cfg.shader_compiled_hook(total);
            fresh = true;
        }
    }
    if (!gxp) return g_canCompile.load(std::memory_order_relaxed) ? F_COMPILE : F_NOCOMPILER;
    if (!Register(sh, gxp)) return F_REGISTER;
    if (fresh) {
        {
            std::lock_guard<FastMtx> clk(g_cacheMtx);
            AppendEntry(h, sh.prog, size);
        }
        if (g_harvest) { std::fprintf(g_harvest, "%016llx %c %u %u\n", static_cast<unsigned long long>(h), fragment ? 'F' : 'V', sh.vgxId, size); std::fflush(g_harvest); }
    }
    return F_OK;
}

static Shader* Build(bool fragment, const char* text, size_t len, uint16_t vgxId) {
    if (vgx::shaderdump::On()) { const char* parts[2] = {"#version 100\n", text}; vgx::shaderdump::Shader(fragment ? 2 : 1, parts, 2); }   // GXV_SHADER_DUMP=<file>: the texts this run needs (harvest list)
    Shader* sh = new Shader();
    sh->fragment = fragment;
    sh->vgxId = vgxId;
    sh->hasDiscard = fragment && text && std::strstr(text, "discard") != nullptr;
    const FailWhy why = TryBuild(*sh, fragment, text, len);
    if (why != F_OK) MarkFailed(*sh, ShaderHash(fragment, text, len), why, text, len);
    return sh;
}

bool ShaderRetry(Shader* sh) {
    DrainCompleted();
    if (!sh->failed) return true;
    if (g_pendingShaders.count(sh)) return false;
    if (!sh->retryable || G.frame < sh->retryAt) return false;
    const FailWhy why = TryBuild(*sh, sh->fragment, sh->failText.c_str(), sh->failText.size());
    ++sh->tries;
    if (why == F_OK) {
        sh->failed = false; sh->retryable = false; sh->failText.clear(); sh->failText.shrink_to_fit();
        uint32_t cur = g_failed.load(std::memory_order_relaxed);
        while (cur && !g_failed.compare_exchange_weak(cur, cur - 1, std::memory_order_relaxed)) {}
        Log("[gxm] %s shader %u recovered on retry %u", sh->fragment ? "fragment" : "vertex", static_cast<unsigned>(sh->vgxId), static_cast<unsigned>(sh->tries));
        return true;
    }
    Log("[gxm] %s shader %u retry %u failed (0x%08x)", sh->fragment ? "fragment" : "vertex", static_cast<unsigned>(sh->vgxId), static_cast<unsigned>(sh->tries), static_cast<unsigned>(g_regErr));
    if (why != F_REGISTER || sh->tries >= 3) { sh->retryable = false; sh->failText.clear(); sh->failText.shrink_to_fit(); }
    else sh->retryAt = G.frame + 300;
    return false;
}

static void CopyShaderMeta(Shader& sh, const ShaderSource& src) {
    sh.hasDiscard = src.fragment && std::strstr(src.text.c_str(), "discard") != nullptr;
    sh.nMv = src.nMv; sh.nTm = src.nTm; sh.nPtm = src.nPtm; sh.nPal = src.nPal; sh.nLt = src.nLt; sh.nTev = src.nTev;
    sh.texMask = src.texMask;
    sh.tevGather = src.tevGather; sh.ltGather = src.ltGather;
    std::memcpy(sh.tevSrc, src.tevSrc, sizeof sh.tevSrc);
    std::memcpy(sh.ltSrc, src.ltSrc, sizeof sh.ltSrc);
}

Shader* ShaderPreload(bool fragment, uint64_t h) {
    auto it = g_preloaded.find(h);
    if (it != g_preloaded.end()) return it->second->fragment == fragment ? it->second : nullptr;
    uint32_t size = 0;
    bool inPack = false, inCache = false;
    uint8_t* gxp = FetchCachedGxp(h, inPack, inCache, size);
    if (!gxp) return nullptr;
    static uint16_t nextId = 0xF000;            // program-cache keys need an id that no vgx shader has
    Shader* sh = new Shader();
    sh->fragment = fragment;
    sh->vgxId = nextId < 0xFFFE ? nextId++ : 0xFFFE;
    if (!Register(*sh, gxp)) { delete sh; return nullptr; }
    g_preloaded[h] = sh;
    g_unadopted.insert(sh);
    return sh;
}

Shader* ShaderGet(const ShaderSource& src) {
    DrainCompleted();
    std::vector<Shader*>& v = src.fragment ? g_fs : g_vs;
    if (v.size() <= src.id) v.resize(src.id + 64u, nullptr);
    if (v[src.id]) return v[src.id];
    if (!g_unadopted.empty()) {
        auto it = g_preloaded.find(ShaderHash(src.fragment, src.text.c_str(), src.text.size()));
        if (it != g_preloaded.end() && it->second->fragment == src.fragment && g_unadopted.erase(it->second)) {
            Shader* sh = it->second;
            sh->vgxId = src.id;
            CopyShaderMeta(*sh, src);
            v[src.id] = sh;
            return sh;
        }
    }
    if (!g_asyncOn) {
        Shader* sh = Build(src.fragment, src.text.c_str(), src.text.size(), src.id);
        g_preloaded.emplace(ShaderHash(src.fragment, src.text.c_str(), src.text.size()), sh);
        CopyShaderMeta(*sh, src);
        v[src.id] = sh;
        return sh;
    }
    if (vgx::shaderdump::On()) { const char* parts[2] = {"#version 100\n", src.text.c_str()}; vgx::shaderdump::Shader(src.fragment ? 2 : 1, parts, 2); }
    Shader* sh = new Shader();
    sh->fragment = src.fragment;
    sh->vgxId = src.id;
    CopyShaderMeta(*sh, src);

    const uint64_t h = ShaderHash(src.fragment, src.text.c_str(), src.text.size());
    g_preloaded.emplace(h, sh);          // (the warm list finds it: no second copy)
    uint32_t size = 0;
    bool inPack = false, inCache = false;
    uint8_t* gxp = FetchCachedGxp(h, inPack, inCache, size);
    if (!inPack) LogPackMiss(h, src.fragment, src.id, inCache, "async-compile", "queued async");
    if (gxp) {
        if (Register(*sh, gxp)) {
            v[src.id] = sh;
            return sh;
        }
        // Corrupt or incompatible cached/packed GXP: evict and fall through cleanly to async runtime compile!
        Log("[gxm] cached %s shader %016llx rejected (0x%08x); evicting and queueing async compile",
            src.fragment ? "fragment" : "vertex", static_cast<unsigned long long>(h), static_cast<unsigned>(g_regErr));
        EvictBadCachedGxp(h, inPack, inCache);
    }
    if (!g_lazyPending.load(std::memory_order_acquire) && !g_compilerStarting.load(std::memory_order_acquire) && !g_canCompile.load(std::memory_order_acquire)) {
        MarkFailed(*sh, h, F_NOCOMPILER, nullptr, 0);
        v[src.id] = sh;
        return sh;
    }
    sh->failed = true;
    sh->retryable = false;
    sh->pending = true;
    sh->cacheHash = h;
    const uint64_t nowMs = static_cast<uint64_t>(NowMs());
    sh->pendingAsks.store(1u, std::memory_order_relaxed);
    sh->pendingLastMs.store(static_cast<uint32_t>(nowMs), std::memory_order_relaxed);
    g_pendingShaders.insert(sh);
    std::vector<Shader*>& waiters = g_pendingByHash[h];
    const bool firstForHash = waiters.empty();
    waiters.push_back(sh);
    if (firstForHash) {
        {
            std::lock_guard<FastMtx> qlk(g_queueMtx);
            g_compileQueue.push_back(CompileJob{src.id, src.fragment, h, nowMs, sh, src.text});
        }
#if ML_GXM_ON_VITA
        if (g_workerSema >= 0) sceKernelSignalSema(g_workerSema, 1);
#else
        g_compileCv.notify_one();
#endif
    }
    v[src.id] = sh;
    return sh;
}

Shader* ShaderGetUtility(const char* name, bool fragment, const char* text) {
    const uint64_t key = ShaderHash(fragment, name, std::strlen(name));
    auto it = g_util.find(key);
    if (it != g_util.end()) return it->second->failed ? nullptr : it->second;
    Shader* sh = Build(fragment, text, std::strlen(text), 0xFFFF);
    g_util[key] = sh;
    return sh->failed ? nullptr : sh;
}

Shader* ShaderGetUtilityCg(const char* name, bool fragment, const char* cgText, bool fastPrec) {
    const char* safeName = name ? name : "";
    const uint64_t precMix = (fragment && fastPrec) ? 0x9E3779B97F4A7C15ull : 0ull;
    const uint64_t key = ShaderHash(fragment, safeName, std::strlen(safeName)) ^ precMix;
    auto it = g_util.find(key);
    if (it != g_util.end()) return it->second->failed ? nullptr : it->second;
    Shader* sh = new Shader();
    sh->fragment = fragment;
    sh->vgxId = 0xFFFF;
    const size_t len = std::strlen(cgText);
    const uint64_t h = ShaderHash(fragment, cgText, len) ^ precMix;
    uint32_t size = 0;
    bool inPack = false, inCache = false;
    uint8_t* gxp = FetchCachedGxp(h, inPack, inCache, size);
    if (!gxp && precMix != 0ull && !g_canCompile.load(std::memory_order_relaxed) && !g_lazyPending.load(std::memory_order_relaxed)) {
        gxp = FetchCachedGxp(h ^ precMix, inPack, inCache, size);
        if (gxp) Log("[gxm] utility Cg shader %s: using FP32 pack fallback (no runtime compiler)", safeName);
    }
    bool registered = false;
    if (gxp) {
        registered = Register(*sh, gxp);
        if (!registered) {
            Log("[gxm] cached utility Cg shader %s rejected (0x%08x); evicting and recompiling",
                name ? name : "?", static_cast<unsigned>(g_regErr));
            EvictBadCachedGxp(h, inPack, inCache);
            gxp = nullptr;
        }
    }
    if (!registered) {
        {
            std::lock_guard<FastMtx> mlk(g_compileMtx);
            gxp = CompileCg(fragment, cgText, size, fastPrec);
        }
        if (gxp) {
            const uint32_t total = g_compiled.fetch_add(1, std::memory_order_relaxed) + 1u;
            if (G.cfg.shader_compiled_hook) G.cfg.shader_compiled_hook(total);
            if (Register(*sh, gxp)) {
                registered = true;
                {
                    std::lock_guard<FastMtx> clk(g_cacheMtx);
                    AppendEntry(h, sh->prog, size);
                }
                FlushCacheIfDirty();
            }
        }
    }
    if (!registered) {
        sh->failed = true;
        g_failed.fetch_add(1, std::memory_order_relaxed);
    }
    g_util[key] = sh;
    return sh->failed ? nullptr : sh;
}

// Compile every shader text of a GXV_SHADER_DUMP file ("MHSHTXT1": 24-byte header, then {u32 kind (1 vertex, 2 fragment, other: skipped), u32 bytes, text padded to 4}) that the
// pack and the card cache do not have yet. The dump's texts start with "#version 100\n", which the runtime path does not hash, so it is dropped here.
int ShaderPrecompileDump(const char* path, void (*progress)(uint32_t done, uint32_t total)) {
    FILE* f = std::fopen(path, "rb");
    if (!f) return -1;
    char head[24];
    if (std::fread(head, 1, 24, f) != 24 || std::memcmp(head, "MHSHTXT1", 8)) { std::fclose(f); return -2; }
    {   // the list is only valid for the text switches (and generator) it was harvested under: a text made under other switches would be dead weight in the pack
        uint64_t word = 0; uint32_t gen = 0;
        std::memcpy(&word, head + 8, 8); std::memcpy(&gen, head + 16, 4);
        if (word != vgx::ProfileWord() || gen != vgx::kShaderGenVersion) {
            Log("[gxm] shader list %s REFUSED: harvested under profile word %016llx gen %u, this run is %016llx gen %u (re-harvest on the host with the console's GXV_* switches)", path,
                static_cast<unsigned long long>(word), gen, static_cast<unsigned long long>(vgx::ProfileWord()), static_cast<unsigned>(vgx::kShaderGenVersion));
            std::fclose(f);
            return -3;
        }
    }
    struct Rec { bool frag; std::string text; };
    std::vector<Rec> recs;
    for (;;) {
        uint32_t h[2];
        if (std::fread(h, 4, 2, f) != 2) break;
        std::string t(h[1], '\0');
        if (h[1] && std::fread(&t[0], 1, h[1], f) != h[1]) break;
        if (h[1] & 3u) std::fseek(f, static_cast<long>(4u - (h[1] & 3u)), SEEK_CUR);
        if (h[0] != 1 && h[0] != 2) continue;
        static const char kV[] = "#version 100\n";
        if (t.compare(0, sizeof kV - 1, kV) == 0) t.erase(0, sizeof kV - 1);
        recs.push_back({h[0] == 2, std::move(t)});
    }
    std::fclose(f);
    // Resume: every finished shader is flushed to the card cache at once, and the one being compiled is named in <dump>.now. A run that dies (crash,
    // hang, power) finds that name on the next start, adds it to <dump>.bad and goes on past it, so one text cannot stop the job for good.
    const std::string nowPath = std::string(path) + ".now", badPath = std::string(path) + ".bad";
    std::unordered_set<uint64_t> bad;
    auto readHashes = [](const std::string& p, std::unordered_set<uint64_t>& out) {
        FILE* h = std::fopen(p.c_str(), "r");
        if (!h) return;
        unsigned long long v = 0;
        while (std::fscanf(h, "%llx", &v) == 1) out.insert(v);
        std::fclose(h);
    };
    readHashes(badPath, bad);
    {
        std::unordered_set<uint64_t> died;
        readHashes(nowPath, died);
        for (uint64_t v : died) if (bad.insert(v).second) {
            if (FILE* h = std::fopen(badPath.c_str(), "a")) { std::fprintf(h, "%016llx\n", static_cast<unsigned long long>(v)); std::fclose(h); }
            Log("[harvest] the last run died in shader %016llx: skipped from now on (%s)", static_cast<unsigned long long>(v), badPath.c_str());
        }
    }
    const char* wdEnv = std::getenv("GXM_HARVEST_WATCHDOG");
    const bool useNowWatch = !(wdEnv && *wdEnv == '0');
    const bool traceEach = (std::getenv("GXM_HARVEST_TRACE") && std::atoi(std::getenv("GXM_HARVEST_TRACE")) != 0);
    uint32_t done = 0, built = 0, failed = 0, skipped = 0, had = 0;
    for (const Rec& r : recs) {
        const uint64_t hsh = ShaderHash(r.frag, r.text.c_str(), r.text.size());
        bool have = g_pack.index.count(hsh) != 0;
        if (!have) {
            std::lock_guard<FastMtx> clk(g_cacheMtx);
            have = g_cache.index.count(hsh) != 0;
        }
        if (have) ++had;
        else if (bad.count(hsh)) ++skipped;
        else {            // compile and cache only; nothing is registered with the patcher
            if (traceEach) Log("[harvest] compile #%u %c %016llx (%u B)", done + 1u, r.frag ? 'F' : 'V', static_cast<unsigned long long>(hsh), static_cast<unsigned>(r.text.size()));
            if (useNowWatch) {
                if (FILE* h = std::fopen(nowPath.c_str(), "w")) { std::fprintf(h, "%016llx\n", static_cast<unsigned long long>(hsh)); std::fclose(h); }
            }
            uint32_t sz = 0;
            uint8_t* gxp = nullptr;
            {
                std::lock_guard<FastMtx> mlk(g_compileMtx);
                gxp = CompileGlsl(r.frag, r.text.c_str(), sz);
            }
            if (gxp) {
                {
                    std::lock_guard<FastMtx> clk(g_cacheMtx);
                    AppendEntry(hsh, gxp, sz);
                }
                std::free(gxp);
                ++built;
                g_compiled.fetch_add(1, std::memory_order_relaxed);
                if ((built % 10u) == 0u) FlushCacheIfDirty();
            } else {
                ++failed;
                g_failed.fetch_add(1, std::memory_order_relaxed);
                Log("[harvest] shader %016llx %c did not compile", static_cast<unsigned long long>(hsh), r.frag ? 'F' : 'V');
            }
            if (useNowWatch) std::remove(nowPath.c_str());
#if ML_GXM_ON_VITA
            if ((built % 10u) == 0u) {
                sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT);
                sceKernelDelayThread(1000);
            }
#endif
        }
        if (progress) progress(++done, static_cast<uint32_t>(recs.size()));
    }
    FlushCacheIfDirty();
    Log("[harvest] done: %u texts, %u already there, %u compiled, %u failed, %u skipped as bad", done, had, built, failed, skipped);
    return static_cast<int>(built);
}

// Write a pack (same format as the card cache) holding the pack's and the card cache's entries, stamped with this build's ABI. Returns the entry count, or -1.
int ShaderExportPack(const char* path) {
    std::map<uint64_t, std::vector<uint8_t>> all;
    std::vector<uint8_t> tmp;
    for (const auto& kv : g_pack.index)
        if (ReadEntry(g_pack, kv.second, tmp)) all[kv.first] = tmp;
    {
        std::lock_guard<FastMtx> clk(g_cacheMtx);
        for (const auto& kv : g_cache.index)
            if (ReadEntry(g_cache, kv.second, tmp)) all[kv.first] = tmp;
    }
    const std::string part = std::string(path) + ".part";
    FILE* f = std::fopen(part.c_str(), "wb");
    if (!f) return -1;
    FileHeader h{kCacheMagic, kCacheVersion, static_cast<uint32_t>(all.size()), AbiWord()};
    bool ok = std::fwrite(&h, sizeof h, 1, f) == 1;
    static const uint8_t zeros[16] = {};
    for (const auto& kv : all) {
        EntryHeader e{kv.first, static_cast<uint32_t>(kv.second.size()), 0};
        ok = ok && std::fwrite(&e, sizeof e, 1, f) == 1 && std::fwrite(kv.second.data(), 1, kv.second.size(), f) == kv.second.size();
        ok = ok && std::fwrite(zeros, 1, ((kv.second.size() + 15u) & ~15u) - kv.second.size(), f) == ((kv.second.size() + 15u) & ~15u) - kv.second.size();
    }
    ok = (std::fclose(f) == 0) && ok;
    if (!ok || std::rename(part.c_str(), path) != 0) { std::remove(part.c_str()); return -1; }
    Log("[gxm] pack written: %s, %u shaders, abi %08x [%s]", path, static_cast<unsigned>(all.size()), AbiWord(), AbiString().c_str());
    return static_cast<int>(all.size());
}

void ShaderSceneName(char (&out)[64]) {
    vgx::shaderdump::State& s = vgx::shaderdump::St();
    std::lock_guard<std::mutex> lock(s.mu);
    std::memcpy(out, s.scene, sizeof out);
}

void ShaderStats(uint32_t& compiled, uint32_t& fromCache, uint32_t& fromPack, uint32_t& failed) {
    compiled = g_compiled.load(std::memory_order_relaxed);
    fromCache = g_fromCache.load(std::memory_order_relaxed);
    fromPack = g_fromPack.load(std::memory_order_relaxed);
    failed = g_failed.load(std::memory_order_relaxed);
}

} } // namespace vgx::gxm

// the scene name for the miss log and the host harvest (the module table's host_ovl_enter calls it for every overlay, weakly)
extern "C" void vgx_shaderdump_set_scene(const char* name) { vgx::shaderdump::SetScene(name); vgx::gxm::CoreSceneChanged(name); }
