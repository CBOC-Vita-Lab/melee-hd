// melee_host_gx (sdk variant): the game's GX calls run on the retail GameCube GX SDK (sdk/dolphin, built by sdk-gx as
// `gxsdk`), whose FIFO bytes are parsed by the vgx front end and drawn by a vgx back end (GL on surfaceless EGL, or the
// null back end for cost counting). This file is the host side of that boundary:
//   - the aurora-only GX entry points the game's headers declare (vertex writers, GXSetArray with size/endianness, ...),
//   - the Aurora* / aurora_* presentation stubs the game still calls,
//   - region registration, coherence hooks, frame boundary, screenshots, statistics.
// No dolphin or aurora headers are included here (they disagree with the SDK's): only plain types.
#include "port/melee_vgx_defaults.h"
#include "gxglue.h"
#include "gx_port.h"

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <cstdarg>

extern "C" {
extern uintptr_t OSBaseAddress;          // host_os.cpp: MEM1 base
uint32_t host_mem1_size(void);
void host_log(const char* fmt, ...);
}

namespace {
bool sInited;
unsigned long long sGxCalls, sGxCallsFrame, sDrawsFrame, sDraws, sCopies, sCopiesFrame;
uint64_t sPrevStream, sPrevFe, sPrevBe;
int sHashAlways = 1;
double sFeMs, sBeMs;
uint64_t sStreamKbFrame;
// screenshots
constexpr int kMaxShots = 256;
unsigned sShots[kMaxShots];
int sShotN;
char sShotPrefix[512] = "shot";
int sRenderW, sRenderH;
unsigned sAspectW = 640, sAspectH = 480;

long envLong(const char* k, long d) {
    const char* e = std::getenv(k);
    return e && *e ? std::strtol(e, nullptr, 0) : d;
}
}

// ---------------------------------------------------------------------------------------------------------------------
// Aurora-only GX entry points (the game is compiled against aurora's TARGET_PC headers; the retail SDK has no such symbols).
// The vertex writers append big-endian to the FIFO exactly like the inline writers of retail GXVert.h.
// ---------------------------------------------------------------------------------------------------------------------
extern "C" {

void GXEnd(void) {}
void GXPosition3f32(float x, float y, float z) { GX_WGPUT_f32(x); GX_WGPUT_f32(y); GX_WGPUT_f32(z); }
void GXPosition3u16(uint16_t x, uint16_t y, uint16_t z) { GX_WGPUT_u16(x); GX_WGPUT_u16(y); GX_WGPUT_u16(z); }
void GXPosition3s16(int16_t x, int16_t y, int16_t z) { GX_WGPUT_s16(x); GX_WGPUT_s16(y); GX_WGPUT_s16(z); }
void GXPosition3u8(uint8_t x, uint8_t y, uint8_t z) { GX_WGPUT_u8(x); GX_WGPUT_u8(y); GX_WGPUT_u8(z); }
void GXPosition3s8(int8_t x, int8_t y, int8_t z) { GX_WGPUT_s8(x); GX_WGPUT_s8(y); GX_WGPUT_s8(z); }
void GXPosition2f32(float x, float y) { GX_WGPUT_f32(x); GX_WGPUT_f32(y); }
void GXPosition2u16(uint16_t x, uint16_t y) { GX_WGPUT_u16(x); GX_WGPUT_u16(y); }
void GXPosition2s16(int16_t x, int16_t y) { GX_WGPUT_s16(x); GX_WGPUT_s16(y); }
void GXPosition2u8(uint8_t x, uint8_t y) { GX_WGPUT_u8(x); GX_WGPUT_u8(y); }
void GXPosition2s8(int8_t x, int8_t y) { GX_WGPUT_s8(x); GX_WGPUT_s8(y); }
void GXPosition1x16(uint16_t i) { GX_WGPUT_u16(i); }
void GXPosition1x8(uint8_t i) { GX_WGPUT_u8(i); }
void GXNormal3f32(float x, float y, float z) { GX_WGPUT_f32(x); GX_WGPUT_f32(y); GX_WGPUT_f32(z); }
void GXNormal3s16(int16_t x, int16_t y, int16_t z) { GX_WGPUT_s16(x); GX_WGPUT_s16(y); GX_WGPUT_s16(z); }
void GXNormal3s8(int8_t x, int8_t y, int8_t z) { GX_WGPUT_s8(x); GX_WGPUT_s8(y); GX_WGPUT_s8(z); }
void GXNormal1x16(uint16_t i) { GX_WGPUT_u16(i); }
void GXNormal1x8(uint8_t i) { GX_WGPUT_u8(i); }
void GXColor4u8(uint8_t r, uint8_t g, uint8_t b, uint8_t a) { GX_WGPUT_u8(r); GX_WGPUT_u8(g); GX_WGPUT_u8(b); GX_WGPUT_u8(a); }
void GXColor3u8(uint8_t r, uint8_t g, uint8_t b) { GX_WGPUT_u8(r); GX_WGPUT_u8(g); GX_WGPUT_u8(b); }
void GXColor1u32(uint32_t c) { GX_WGPUT_u32(c); }
void GXColor1u16(uint16_t c) { GX_WGPUT_u16(c); }
void GXColor1x16(uint16_t i) { GX_WGPUT_u16(i); }
void GXColor1x8(uint8_t i) { GX_WGPUT_u8(i); }
void GXTexCoord2f32(float s, float t) { GX_WGPUT_f32(s); GX_WGPUT_f32(t); }
void GXTexCoord2u16(uint16_t s, uint16_t t) { GX_WGPUT_u16(s); GX_WGPUT_u16(t); }
void GXTexCoord2s16(int16_t s, int16_t t) { GX_WGPUT_s16(s); GX_WGPUT_s16(t); }
void GXTexCoord2u8(uint8_t s, uint8_t t) { GX_WGPUT_u8(s); GX_WGPUT_u8(t); }
void GXTexCoord2s8(int8_t s, int8_t t) { GX_WGPUT_s8(s); GX_WGPUT_s8(t); }
void GXTexCoord1f32(float s) { GX_WGPUT_f32(s); }
void GXTexCoord1u16(uint16_t s) { GX_WGPUT_u16(s); }
void GXTexCoord1s16(int16_t s) { GX_WGPUT_s16(s); }
void GXTexCoord1u8(uint8_t s) { GX_WGPUT_u8(s); }
void GXTexCoord1s8(int8_t s) { GX_WGPUT_s8(s); }
void GXTexCoord1x16(uint16_t i) { GX_WGPUT_u16(i); }
void GXTexCoord1x8(uint8_t i) { GX_WGPUT_u8(i); }
void GXCmd1u8(uint8_t x) { GX_WGPUT_u8(x); }
void GXCmd1u16(uint16_t x) { GX_WGPUT_u16(x); }
void GXCmd1u32(uint32_t x) { GX_WGPUT_u32(x); }
void GXCmd1u64(uint64_t x) { GX_WGPUT_u32((uint32_t) (x >> 32)); GX_WGPUT_u32((uint32_t) x); }
void GXParam1u8(uint8_t x) { GX_WGPUT_u8(x); }
void GXParam1u16(uint16_t x) { GX_WGPUT_u16(x); }
void GXParam1u32(uint32_t x) { GX_WGPUT_u32(x); }
void GXParam1s8(int8_t x) { GX_WGPUT_s8(x); }
void GXParam1s16(int16_t x) { GX_WGPUT_s16(x); }
void GXParam1s32(int32_t x) { GX_WGPUT_s32(x); }
void GXParam1f32(float x) { GX_WGPUT_f32(x); }
void GXParam3f32(float x, float y, float z) { GX_WGPUT_f32(x); GX_WGPUT_f32(y); GX_WGPUT_f32(z); }
void GXParam4f32(float x, float y, float z, float w) { GX_WGPUT_f32(x); GX_WGPUT_f32(y); GX_WGPUT_f32(z); GX_WGPUT_f32(w); }

// The game's GXSETARRAY(attr, data, size, stride, le) expands (TARGET_PC aurora header) to GXSetArray with five arguments; the
// build renames that identifier for the game with -DGXSetArray=host_aurora_GXSetArray so it cannot reach the SDK's 3-argument
// symbol. The byte order flag is the data owner's: disc model data stays big-endian (le = false), CPU-built arrays are host order.
void GXSetArray(int attr, const void* data, uint8_t stride);   // the SDK's (sdk/dolphin GXAttr.c)
void host_aurora_GXSetArray(int attr, const void* data, uint32_t size, uint8_t stride, bool le) {
    (void) size;
    GXSetArray(attr, data, stride);
    gxglue_set_array_le(GXGLUE_ARRAY_INDEX(attr), le ? 1 : 0);
}

// ---- debug markers / aurora_* state the game still touches ------------------------------------------------------------
void GXInsertDebugMarker(const char*) {}
unsigned int aurora_draw_tag;

// ---- aurora presentation queries (src/pc/widescreen.c). The EFB stays 640x480 (the console picture); the widescreen
// projection scale is the game's, the picture is then shown anamorphic, as on a console in 16:9 mode. These only keep the
// aspect the game asked for so pc_widescreen_scale() sees a framebuffer of that shape (as the stub library does).
void AuroraSetViewportPolicy(int) {}
void AuroraSetPresentationAspect(float aspect) {
    if (aspect > 0.1f) { sAspectH = 480; sAspectW = (unsigned) (480.0f * aspect + 0.5f); }
}
void AuroraGetRenderSize(uint32_t* w, uint32_t* h) { *w = sAspectW; *h = sAspectH; }
void AuroraGetWindowSize(uint32_t* w, uint32_t* h) { *w = sAspectW; *h = sAspectH; }

// ---------------------------------------------------------------------------------------------------------------------
// Host hooks (host/src/host.h)
// ---------------------------------------------------------------------------------------------------------------------
void host_gx_count(unsigned) { ++sGxCalls; ++sGxCallsFrame; }
unsigned long long host_gx_total_calls(void) { return sGxCalls; }
unsigned long long host_gx_draw_calls(void) { return sDrawsFrame; }
void host_gx_note_draw(void) { ++sDraws; ++sDrawsFrame; }
void host_gx_note_copy(void) { ++sCopies; ++sCopiesFrame; }

void host_gx_notify_write(const void* p, size_t n) { if (sInited && !sHashAlways && n) gxglue_notify_write(p, n); }

void host_gx_init(void) {
    if (sInited) return;
    melee_vgx_defaults();   // vgx's speed switches (setenv(..., 0): the environment wins; MELEE_VGX_DEFAULTS=0 = none)
    sHashAlways = (int) envLong("MELEE_HOST_GX_HASH", 1) != 0;       // 1 = content-hash textures/lists on every use (safe default)
    gxglue_config cfg{};
    cfg.efb_width = 640;
    cfg.efb_height = 480;
    cfg.auto_regions = (int) envLong("MELEE_HOST_GX_AUTO_REGIONS", 1);   // ELF statics (lbColl_Sphere*, tables), ARAM, stack
    cfg.hash_always = sHashAlways;
    cfg.headless = 1;
    if (const char* r = std::getenv("MELEE_HOST_GX_RENDER")) std::sscanf(r, "%dx%d", &cfg.render_width, &cfg.render_height);
    sRenderW = cfg.render_width; sRenderH = cfg.render_height;
    int rc = gxglue_init(&cfg);
    if (rc) { std::fprintf(stderr, "melee_host_gx: gxglue_init failed (%d): no EGL/GLES context? (use the null back end build, or Mesa llvmpipe)\n", rc); std::exit(3); }
    // MEM1: the registers hold 26-bit logical addresses (64 MiB of logical space in total, shared with the auto windows).
    // Register at most 56 MiB of MEM1 explicitly; the rest and everything else maps on first use through auto_regions.
    uint32_t sz = host_mem1_size();
    const uint32_t cap = 56u << 20;
    uint32_t reg = sz < cap ? sz : cap;
    uint32_t phys = gxglue_add_region(reinterpret_cast<void*>(OSBaseAddress), reg);
    if (phys == 0xFFFFFFFFu) { std::fprintf(stderr, "melee_host_gx: cannot register MEM1\n"); std::exit(3); }
    host_log("gx: SDK GX -> vgx; MEM1 %u MB registered (logical base %#x)%s, auto_regions=%d, coherence=%s",
             reg >> 20, phys, sz > reg ? " (+ the rest by auto_regions)" : "", cfg.auto_regions,
             sHashAlways ? "hash_always" : "write-tracked (hooks)");
    if (const char* s = std::getenv("MELEE_HOST_SHOTS")) {
        for (const char* p = s; *p && sShotN < kMaxShots;) {
            char* e; unsigned long v = std::strtoul(p, &e, 10);
            if (e == p) { ++p; continue; }
            sShots[sShotN++] = (unsigned) v; p = e;
        }
    }
    if (const char* s = std::getenv("MELEE_HOST_SHOT_PREFIX")) std::snprintf(sShotPrefix, sizeof sShotPrefix, "%s", s);
    if (const char* t = std::getenv("MELEE_HOST_GX_TAGTEST"); t && *t == '1') {   // the picture-tag path of the threaded pipeline (the console's present hook uses it): tags counted per copy must come out in order
        gxglue_tag_selftest(1);
        gxglue_set_copy_hook([] { static uint32_t n; gxglue_tag_picture(++n, nullptr); });
    }
    sInited = true;
}

// The SDK delivers PE finish synchronously inside GXFlush (gx-glue README), so draw-done callbacks have already run; nothing
// is pending at the boundary. A GXFlush here would only add work.
void host_gx_deliver_drawdone(void) { gxglue_pace(); gxglue_deliver(); }   // (threaded pipeline: the interrupts the front end's thread raised run here, a game thread's interrupt point)

// Called at the frame boundary after the frame counter advanced to `frame`: arm a screenshot of the display copy that frame makes.
void host_gx_frame_boundary(unsigned frame) {
    if (!sInited) return;
    for (int i = 0; i < sShotN; ++i) {
        if (sShots[i] == frame) {
            char path[640];
            std::snprintf(path, sizeof path, "%s_%05u.png", sShotPrefix, frame);
            gxglue_request_png(path);
            host_log("gx: screenshot armed for frame %u -> %s (presentation aspect %ux%u)", frame, path, sAspectW, sAspectH);
        }
    }
}

void host_gx_stats_frame(void) {
    sDrawsFrame = 0; sGxCallsFrame = 0; sCopiesFrame = 0;
}
const char* host_gx_csv_columns(void) { return ",stream_kb,fe_ms,be_ms"; }
// Per-frame extras for the timing CSV (call before host_gx_stats_frame): stream KB, front-end ms and back-end ms since the last row.
int host_gx_csv_row(char* buf, int n) {
    uint64_t s = gxglue_stream_bytes(), f = gxglue_frontend_ns(), b = gxglue_backend_ns();
    int w = std::snprintf(buf, n, ",%.1f,%.4f,%.4f", (double) (s - sPrevStream) / 1024.0, (double) (f - sPrevFe) / 1e6, (double) (b - sPrevBe) / 1e6);
    sFeMs += (double) (f - sPrevFe) / 1e6; sBeMs += (double) (b - sPrevBe) / 1e6; sStreamKbFrame += (s - sPrevStream);
    sPrevStream = s; sPrevFe = f; sPrevBe = b;
    return w;
}

// Called before exit(): the pipeline's threads end while every static they use is still alive (the C library destroys those in exit()).
void host_gx_prepare_exit(void) {
    if (sInited) gxglue_shutdown();
}

void host_gx_stats_dump(void) {
    const char* e = std::getenv("MELEE_HOST_GX_STATS");
    if (sInited) gxglue_drain();   // (threaded pipeline: the last pictures and the counters are complete)
    if (sInited)
        std::fprintf(stderr, "[host] gx(sdk->vgx): %llu GX calls (wrapped), %llu GXBegin, %llu GXCopyDisp; %llu display copies drawn; stream %.1f MB; front end %.1f ms total, back end %.1f ms total\n",
                     sGxCalls, sDraws, sCopies, (unsigned long long) gxglue_frames(), (double) gxglue_stream_bytes() / 1048576.0,
                     (double) gxglue_frontend_ns() / 1e6, (double) gxglue_backend_ns() / 1e6);
    (void) e;
    if (sInited && std::getenv("MELEE_HOST_GX_TAGTEST")) std::fprintf(stderr, "[host] gx: picture tags: %d mismatches\n", gxglue_tag_selftest(-1));

}

// The back end's basic-log line sink and thread CPU clock, as the Vita platform defines them (platforms/vita-hd/src/vgx_host_vita_hd.cpp): without them every
// "be-merge:", "be-prof:", "gpu-scenes:" line the back end writes through port_log_summary was dropped on the host, and be-prof's CPU column read 0.
// Lines go to stderr; pictures are not affected.
void port_log_summary(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(stderr, fmt, ap);
    va_end(ap);
    std::fputc('\n', stderr);
}
int64_t port_thread_cpu_us(void) {
    timespec ts{};
    if (clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts) != 0) return 0;
    return static_cast<int64_t>(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
}

} // extern "C"
