// melee_host32 GX boundary, stub implementation (MELEE_HOST_GX=stub).
//
// The game calls ~230 GX entry points (the aurora GX API, extern/aurora/include/dolphin/gx*). This
// file and gx_stub_gen.cpp define every one of them; nothing is rendered. Each call is counted by
// name (MELEE_HOST_GX_STATS=1 prints the table at exit, and per-frame call/draw counts go into the
// MELEE_HOST_TIMING csv). A few entry points keep real state because game logic reads it back:
// texture-object size/format, viewport, projection, GXProject, GXGetTexBufferSize, the render-size
// queries used for widescreen, and the draw-done token/callback the XFB logic in video.c depends on.
//
// Swapping in the real GX path (SDK GX -> vgx, gx-glue): build the replacement as a static library
// that defines the same symbols plus the four host_gx_* hooks below, and select it with
// -DMELEE_HOST_GX=external -DMELEE_HOST_GX_CMAKE=<file defining target melee_host_gx>.
//   host_gx_count(id)            - only used by the stub's generated bodies
//   host_gx_deliver_drawdone()   - called once per frame boundary: fire the draw-done callback if a
//                                  GXSetDrawDone token is pending and the GPU work is complete
//   host_gx_stats_frame()/host_gx_stats_dump()/host_gx_draw_calls() - optional statistics
#include <dolphin/gx.h>
#include <dolphin/vi.h>

#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cmath>

extern "C" {
extern const char* const host_gx_names[];
extern const unsigned host_gx_names_count;
}

namespace {
unsigned long long g_counts[512];
unsigned long long g_total, g_draws, g_frame_draws, g_copies;
GXDrawDoneCallback g_dd_cb;
bool g_dd_pending;
u16 g_dd_token;
float g_viewport[6] = {0, 0, 640, 480, 0, 1};
float g_proj[7] = {0, 1, 0, 1, 0, -1, -1};
unsigned g_render_w = 640, g_render_h = 480;
float g_aspect = 0;
}

extern "C" {

unsigned int aurora_draw_tag;

void host_gx_count(unsigned id) {
    g_counts[id]++;
    g_total++;
}
void host_gx_init(void) {}
void host_gx_notify_write(const void*, size_t) {}
void host_gx_frame_boundary(unsigned) {}
const char* host_gx_csv_columns(void) { return ""; }
int host_gx_csv_row(char*, int) { return 0; }
unsigned long long host_gx_total_calls(void) { return g_total; }
unsigned long long host_gx_draw_calls(void) { return g_frame_draws; }
void host_gx_stats_frame(void) { g_frame_draws = 0; }

void host_gx_stats_dump(void) {
    const char* e = getenv("MELEE_HOST_GX_STATS");
    fprintf(stderr, "[host] gx(stub): %llu calls total, %llu GXBegin (draws), %llu GXCopyDisp\n", g_total, g_draws, g_copies);
    if (!e || e[0] != '1') return;
    for (unsigned i = 0; i < host_gx_names_count && i < 512; i++) {
        if (g_counts[i]) fprintf(stderr, "[host] gx  %10llu  %s\n", g_counts[i], host_gx_names[i]);
    }
}

/* ---- init / draw-done ---- */
GXFifoObj* GXInit(void* base, u32 size) {
    static GXFifoObj fifo;
    (void)base; (void)size;
    return &fifo;
}

void GXBegin(GXPrimitive type, GXVtxFmt fmt, u16 nverts) {
    (void)type; (void)fmt; (void)nverts;
    g_draws++;
    g_frame_draws++;
    g_total++;
}
void GXEnd(void) { g_total++; }

void GXCopyDisp(void* dest, GXBool clear) { (void)dest; (void)clear; g_copies++; g_total++; }

void GXSetDrawDone(void) { g_dd_pending = true; g_total++; }
void GXWaitDrawDone(void) {
    // Hardware blocks until the GPU is idle; here the GPU work is nil, so complete immediately and
    // let the callback run (video.c clears its waiting flag in it).
    if (g_dd_pending) {
        g_dd_pending = false;
        if (g_dd_cb) g_dd_cb();
    }
    g_total++;
}
GXDrawDoneCallback GXSetDrawDoneCallback(GXDrawDoneCallback cb) {
    GXDrawDoneCallback o = g_dd_cb;
    g_dd_cb = cb;
    return o;
}
void host_gx_deliver_drawdone(void) {
    if (g_dd_pending) {
        g_dd_pending = false;
        if (g_dd_cb) g_dd_cb();
    }
}

/* ---- state the game reads back ---- */
void GXInitTexObj(GXTexObj* obj, const void* data, u16 w, u16 h, GXTexFmt fmt, GXTexWrapMode ws,
                  GXTexWrapMode wt, GXBool mip) {
    (void)ws; (void)wt; (void)mip;
    memset(obj, 0, sizeof *obj);
    uint32_t* d = reinterpret_cast<uint32_t*>(obj);
    d[0] = w; d[1] = h; d[2] = (uint32_t)fmt; d[3] = (uint32_t)(uintptr_t)data;
    g_total++;
}
void GXInitTexObjCI(GXTexObj* obj, const void* data, u16 w, u16 h, GXCITexFmt fmt, GXTexWrapMode ws,
                    GXTexWrapMode wt, GXBool mip, u32 tlut) {
    (void)tlut;
    GXInitTexObj(obj, data, w, h, (GXTexFmt)fmt, ws, wt, mip);
}
u16 GXGetTexObjWidth(const GXTexObj* o) { return (u16)reinterpret_cast<const uint32_t*>(o)[0]; }
u16 GXGetTexObjHeight(const GXTexObj* o) { return (u16)reinterpret_cast<const uint32_t*>(o)[1]; }
GXTexFmt GXGetTexObjFmt(const GXTexObj* o) { return (GXTexFmt)reinterpret_cast<const uint32_t*>(o)[2]; }

u32 GXGetTexBufferSize(u16 width, u16 height, u32 fmt, GXBool mips, u8 maxLod) {
    s32 sx = 0, sy = 0;
    switch (fmt) {
    case GX_TF_I4: case GX_TF_C4: case GX_TF_CMPR: case GX_CTF_R4: case GX_CTF_Z4:
        sx = 3; sy = 3; break;
    case GX_TF_I8: case GX_TF_IA4: case GX_TF_C8: case GX_TF_Z8: case GX_CTF_RA4: case GX_CTF_A8:
    case GX_CTF_R8: case GX_CTF_G8: case GX_CTF_B8: case GX_CTF_Z8M: case GX_CTF_Z8L:
        sx = 3; sy = 2; break;
    case GX_TF_IA8: case GX_TF_RGB565: case GX_TF_RGB5A3: case GX_TF_RGBA8: case GX_TF_C14X2:
    case GX_TF_Z16: case GX_TF_Z24X8: case GX_CTF_RA8: case GX_CTF_RG8: case GX_CTF_GB8: case GX_CTF_Z16L:
        sx = 2; sy = 2; break;
    default: break;
    }
    u32 bits = (fmt == GX_TF_RGBA8 || fmt == GX_TF_Z24X8) ? 64 : 32;
    u32 len = 0;
    if (mips) {
        while (maxLod != 0) {
            u32 tx = (width + (1u << sx) - 1) >> sx, ty = (height + (1u << sy) - 1) >> sy;
            len += bits * tx * ty;
            if (width == 1 && height == 1) return len;
            width = width < 2 ? 1 : width / 2;
            height = height < 2 ? 1 : height / 2;
            --maxLod;
        }
    } else {
        u32 tx = (width + (1u << sx) - 1) >> sx, ty = (height + (1u << sy) - 1) >> sy;
        len = bits * tx * ty;
    }
    return len;
}

void GXSetViewport(f32 x, f32 y, f32 w, f32 h, f32 n, f32 f) {
    g_viewport[0] = x; g_viewport[1] = y; g_viewport[2] = w; g_viewport[3] = h; g_viewport[4] = n; g_viewport[5] = f;
    g_total++;
}
void GXSetViewportJitter(f32 x, f32 y, f32 w, f32 h, f32 n, f32 f, u32 field) { (void)field; GXSetViewport(x, y, w, h, n, f); }
void GXGetViewportv(f32* vp) { memcpy(vp, g_viewport, sizeof g_viewport); }

void GXSetProjection(const void* mtx_, GXProjectionType type) {
    const f32 (*mtx)[4] = reinterpret_cast<const f32 (*)[4]>(mtx_);
    g_proj[0] = (float)type;
    g_proj[1] = mtx[0][0];
    g_proj[3] = mtx[1][1];
    g_proj[5] = mtx[2][2];
    g_proj[6] = mtx[2][3];
    if (type == GX_ORTHOGRAPHIC) { g_proj[2] = mtx[0][3]; g_proj[4] = mtx[1][3]; }
    else { g_proj[2] = mtx[0][2]; g_proj[4] = mtx[1][2]; }
    g_total++;
}
void GXGetProjectionv(f32* p) { memcpy(p, g_proj, sizeof g_proj); }

void GXProject(f32 x, f32 y, f32 z, const f32 mtx[3][4], const f32* pm, const f32* vp, f32* sx, f32* sy, f32* sz) {
    float ex = mtx[0][3] + mtx[0][2] * z + mtx[0][0] * x + mtx[0][1] * y;
    float ey = mtx[1][3] + mtx[1][2] * z + mtx[1][0] * x + mtx[1][1] * y;
    float ez = mtx[2][3] + mtx[2][2] * z + mtx[2][0] * x + mtx[2][1] * y;
    float xc, yc, zc, wc;
    if (pm[0] == 0.0f) {
        xc = ex * pm[1] + ez * pm[2];
        yc = ey * pm[3] + ez * pm[4];
        zc = pm[6] + ez * pm[5];
        wc = 1.0f / -ez;
    } else {
        xc = pm[2] + ex * pm[1];
        yc = pm[4] + ey * pm[3];
        zc = pm[6] + ez * pm[5];
        wc = 1.0f;
    }
    *sx = vp[2] / 2.0f + (vp[0] + wc * (xc * vp[2] / 2.0f));
    *sy = vp[3] / 2.0f + (vp[1] + wc * (-yc * vp[3] / 2.0f));
    *sz = vp[5] + wc * (zc * (vp[5] - vp[4]));
}

/* ---- aurora-specific presentation queries (widescreen path) ---- */
void AuroraSetViewportPolicy(AuroraViewportPolicy) {}
void AuroraSetPresentationAspect(float aspect) {
    // The stub "framebuffer" takes the requested aspect so the widescreen projection scale
    // (pc_widescreen_scale) is exercised exactly as on a real window.
    if (aspect > 0.1f && aspect != g_aspect) {
        g_aspect = aspect;
        g_render_h = 480;
        g_render_w = (unsigned)(480.0f * aspect + 0.5f);
    }
}
void AuroraGetRenderSize(u32* w, u32* h) { *w = g_render_w; *h = g_render_h; }
void AuroraGetWindowSize(u32* w, u32* h) { *w = g_render_w; *h = g_render_h; }

/* ---- render modes ---- */
GXRenderModeObj GXNtsc480IntDf = {
    VI_TVMODE_NTSC_INT, 640, 480, 480, 40, 0, 640, 480, VI_XFBMODE_DF, 0, 0,
    {6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6},
    {8, 8, 10, 12, 10, 8, 8},
};
GXRenderModeObj GXNtsc480Int = {
    VI_TVMODE_NTSC_INT, 640, 480, 480, 40, 0, 640, 480, VI_XFBMODE_SF, 0, 0,
    {6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6, 6},
    {0, 0, 21, 22, 21, 0, 0},
};

} // extern "C"
