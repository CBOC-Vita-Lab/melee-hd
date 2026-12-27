/* host_gx_scene.c - the sdk-gx synthetic scene (sdk-gx/test/gx_synth_test.c) driven the way the GAME drives GX: through the aurora
 * TARGET_PC headers (extern vertex writers, 5-argument GXSETARRAY), the host OS layer (MEM1 arena, interrupts) and the melee_host_gx
 * adapter library. Proves the game-ABI path SDK <- adapters <- game-style calls draws the same picture as the SDK-header test:
 *   melee_host_gx_scene out.png   (exit 0 = pass: sync token 0x1235 and draw-done callbacks seen; compare out.png with
 *                                  sdk-gx/test/out/gx_synth.png: they must be pixel-identical)
 * Built only for MELEE_HOST_GX=sdk. */
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <dolphin/gx.h>
#include <dolphin/os.h>
#include <dolphin/vi.h>
#include "gxglue.h"
#include "host.h"

static uint8_t* g_arena;
static uint32_t g_used;
#define ARENA_BYTES (24u << 20)
static void* garena_alloc(uint32_t n) {
    void* p;
    g_used = (g_used + 31u) & ~31u;
    if (g_used + n > ARENA_BYTES) { fprintf(stderr, "arena full\n"); exit(2); }
    p = g_arena + g_used;
    g_used += n;
    memset(p, 0, n);
    return p;
}
static void arena_init(void) { OSInit(); g_arena = (uint8_t*) OSAllocFromArenaLo(ARENA_BYTES, 32); }
static void put_be32(uint8_t* p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void put_bef(uint8_t* p, float f) { uint32_t v; memcpy(&v, &f, 4); put_be32(p, v); }
static void put_be16(uint8_t* p, uint16_t v) { p[0] = v >> 8; p[1] = v; }
static volatile int g_token_seen, g_done_cb;
static void token_cb(u16 t) { g_token_seen = t; }
static void done_cb(void) { g_done_cb++; }

static void ortho(float m[4][4], float l, float r, float t, float b, float n, float f) {
    memset(m, 0, 64);
    m[0][0] = 2 / (r - l); m[0][3] = -(r + l) / (r - l);
    m[1][1] = 2 / (t - b); m[1][3] = -(t + b) / (t - b);
    m[2][2] = -1 / (f - n); m[2][3] = -f / (f - n);
    m[3][3] = 1;
}
static void persp(float m[4][4], float fovy_deg, float aspect, float n, float f) {
    float c = 1.0f / (float) __builtin_tan(fovy_deg * 3.14159265f / 360.0f);
    memset(m, 0, 64);
    m[0][0] = c / aspect; m[1][1] = c;
    m[2][2] = -n / (f - n); m[2][3] = -f * n / (f - n);
    m[3][2] = -1;
}
static void ident34(float m[3][4]) { memset(m, 0, 48); m[0][0] = m[1][1] = m[2][2] = 1; }

static uint16_t rgb5a3(int a, int r, int g, int b) {
    if (a >= 224) return 0x8000 | ((r >> 3) << 10) | ((g >> 3) << 5) | (b >> 3);
    return ((a >> 5) << 12) | ((r >> 4) << 8) | ((g >> 4) << 4) | (b >> 4);
}

int main(int argc, char** argv) {
    const char* out = argc > 1 ? argv[1] : "gx_synth.png";
    const int nframes = argc > 2 ? atoi(argv[2]) : 2;   /* >2 repeats the scene (timing CSV, --shots via MELEE_HOST_SHOTS) */
    arena_init();
    host_gx_init();   /* what host_main does: EGL context, MEM1 registered, auto_regions for the static array */

    /* ---- guest data ---- */
    void* fifoMem = garena_alloc(0x40000);
    uint8_t* xfb = garena_alloc(640 * 480 * 2);
    /* CI8 texture 32x32: 8-wide x 4-high tiles; index = checker (0/1) plus a transparent hole (index 2) in the middle */
    uint8_t* ci8 = garena_alloc(32 * 32);
    for (int ty = 0; ty < 8; ty++) for (int tx = 0; tx < 4; tx++) for (int y = 0; y < 4; y++) for (int x = 0; x < 8; x++) {
        int px = tx * 8 + x, py = ty * 4 + y;
        int idx = ((px >> 2) + (py >> 2)) & 1;
        int dx = px - 16, dy = py - 16;
        if (dx * dx + dy * dy < 36) idx = 2;
        ci8[(ty * 4 + tx) * 32 + y * 8 + x] = (uint8_t) idx;
    }
    uint8_t* tlut = garena_alloc(256 * 2);
    put_be16(tlut + 0, rgb5a3(255, 230, 60, 40));   /* red-ish */
    put_be16(tlut + 2, rgb5a3(255, 250, 230, 60));  /* yellow */
    put_be16(tlut + 4, rgb5a3(0, 0, 0, 0));         /* transparent */
    /* I4 texture 16x16: 8x8 tiles, a diagonal gradient */
    uint8_t* i4 = garena_alloc(16 * 16 / 2);
    for (int ty = 0; ty < 2; ty++) for (int tx = 0; tx < 2; tx++) for (int y = 0; y < 8; y++) for (int x = 0; x < 8; x += 2) {
        int a = ((tx * 8 + x) + (ty * 8 + y)) * 15 / 30, b = ((tx * 8 + x + 1) + (ty * 8 + y)) * 15 / 30;
        i4[(ty * 2 + tx) * 32 + y * 4 + x / 2] = (uint8_t) ((a << 4) | b);
    }
    /* indexed vertex arrays (big-endian, like game data): positions, colours, texcoords */
    uint8_t* posA = garena_alloc(12 * 8);
    uint8_t* clrA = garena_alloc(4 * 8);
    uint8_t* texA = garena_alloc(8 * 4);
    const float quad[4][3] = {{0, 0, 0}, {1, 0, 0}, {1, 1, 0}, {0, 1, 0}};
    for (int i = 0; i < 4; i++) for (int k = 0; k < 3; k++) put_bef(posA + i * 12 + k * 4, quad[i][k]);
    const uint8_t cols[4][4] = {{255, 255, 255, 255}, {255, 160, 160, 255}, {160, 255, 160, 255}, {160, 160, 255, 255}};
    memcpy(clrA, cols, 16);
    const float uv[4][2] = {{0, 0}, {1, 0}, {1, 1}, {0, 1}};
    for (int i = 0; i < 4; i++) { put_bef(texA + i * 8, uv[i][0]); put_bef(texA + i * 8 + 4, uv[i][1]); }
    /* a static array in the executable's data (not in the registered arena): auto_regions maps it */
    static uint8_t staticPos[12 * 3] __attribute__((aligned(32)));
    { const float tri[3][3] = {{0, 0, 0}, {1, 0, 0}, {0.5f, 1, 0}}; for (int i = 0; i < 3; i++) for (int k = 0; k < 3; k++) put_bef(staticPos + i * 12 + k * 4, tri[i][k]); }

    /* ---- GXInit, render state as HSD sets it ---- */
    GXInit(fifoMem, 0x40000);
    GXSetDrawSyncCallback(token_cb);
    GXSetDrawDoneCallback(done_cb);
    GXSetViewport(0, 0, 640, 480, 0, 1);
    GXSetScissor(0, 0, 640, 480);
    GXSetPixelFmt(GX_PF_RGB8_Z24, GX_ZC_LINEAR);
    GXColor clear = {24, 28, 60, 255};
    GXSetCopyClear(clear, 0x00FFFFFF);
    GXSetDispCopySrc(0, 0, 640, 480);
    GXSetDispCopyDst(640, 480);
    GXSetCopyFilter(GX_FALSE, NULL, GX_FALSE, NULL);
    GXSetCullMode(GX_CULL_NONE);
    GXSetNumChans(1);
    GXSetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);

    /* vertex formats: fmt0 = indexed (pos f32 xyz, clr rgba8, tex f32 st); immediate uses fmt1 (direct) */
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    GXSetVtxAttrFmt(GX_VTXFMT1, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GXSetVtxAttrFmt(GX_VTXFMT1, GX_VA_CLR0, GX_CLR_RGBA, GX_RGBA8, 0);
    GXSETARRAY(GX_VA_POS, posA, 0, 12, 0);
    GXSETARRAY(GX_VA_CLR0, clrA, 0, 4, 0);
    GXSETARRAY(GX_VA_TEX0, texA, 0, 8, 0);

    float P[4][4], M[3][4];
    ortho(P, 0, 640, 0, 480, 0, 1000);
    GXSetProjection(P, GX_ORTHOGRAPHIC);
    ident34(M); M[0][0] = 640; M[1][1] = 480; M[2][3] = -1;      /* unit quad -> full screen */
    GXLoadPosMtxImm(M, GX_PNMTX0);
    GXSetCurrentMtx(GX_PNMTX0);
    GXSetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
    GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);

    const uint32_t mark = g_used;
    for (int frame = 0; frame < nframes; frame++) {
        g_used = mark;   /* same buffers every frame: also exercises the texture / list caches on re-use */
        /* --- 1. background: immediate-mode gradient quad, vertex colours only (TEV passthrough of the rasterised colour) --- */
        GXClearVtxDesc();
        GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
        GXSetVtxDesc(GX_VA_CLR0, GX_DIRECT);
        GXSetNumTexGens(0);
        GXSetNumTevStages(1);
        GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
        GXSetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
        GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
        GXSetFog(GX_FOG_NONE, 0, 1, 0.1f, 1000, clear);
        GXSetCurrentMtx(GX_PNMTX0);
        ident34(M);
        GXLoadPosMtxImm(M, GX_PNMTX0);
        GXBegin(GX_QUADS, GX_VTXFMT1, 4);
        GXPosition3f32(0, 0, -10);   GXColor4u8(30, 40, 110, 255);
        GXPosition3f32(640, 0, -10); GXColor4u8(30, 40, 110, 255);
        GXPosition3f32(640, 480, -10); GXColor4u8(200, 120, 70, 255);
        GXPosition3f32(0, 480, -10); GXColor4u8(200, 120, 70, 255);
        GXEnd();

        /* --- 2. indexed (INDEX16 pos / INDEX8 colour + tex) quad with the CI8+TLUT texture: stage0 modulate, alpha compare --- */
        GXTlutObj tl; GXTexObj tex_ci;
        GXInitTlutObj(&tl, tlut, GX_TL_RGB5A3, 256);
        GXLoadTlut(&tl, GX_TLUT0);
        GXInitTexObjCI(&tex_ci, ci8, 32, 32, GX_TF_C8, GX_REPEAT, GX_REPEAT, GX_FALSE, GX_TLUT0);
        GXInitTexObjLOD(&tex_ci, GX_NEAR, GX_NEAR, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1);
        GXLoadTexObj(&tex_ci, GX_TEXMAP0);
        GXClearVtxDesc();
        GXSetVtxDesc(GX_VA_POS, GX_INDEX16);
        GXSetVtxDesc(GX_VA_CLR0, GX_INDEX8);
        GXSetVtxDesc(GX_VA_TEX0, GX_INDEX8);
        GXSetNumTexGens(1);
        GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
        GXSetNumTevStages(1);
        GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
        GXSetTevOp(GX_TEVSTAGE0, GX_MODULATE);
        GXSetAlphaCompare(GX_GREATER, 16, GX_AOP_AND, GX_ALWAYS, 0);
        ident34(M); M[0][0] = 200; M[1][1] = 200; M[0][3] = 40; M[1][3] = 40; M[2][3] = -5;
        GXLoadPosMtxImm(M, GX_PNMTX0);
        GXBegin(GX_QUADS, GX_VTXFMT0, 4);
        for (int i = 0; i < 4; i++) { GXPosition1x16(i); GXColor1x8(i); GXTexCoord1x8(i); }
        GXEnd();
        /* the same with a texture matrix scale (tiling x2) from the static array, in a second use of INDEX16 positions */
        GXSETARRAY(GX_VA_POS, staticPos, 0, 12, 0);
        GXSetVtxDesc(GX_VA_CLR0, GX_NONE);
        GXSetVtxDesc(GX_VA_TEX0, GX_NONE);
        GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR0A0);
        GXSetTevOp(GX_TEVSTAGE0, GX_PASSCLR);
        GXSetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
        GXSetChanMatColor(GX_COLOR0A0, (GXColor){90, 220, 120, 255});
        ident34(M); M[0][0] = 120; M[1][1] = 120; M[0][3] = 260; M[1][3] = 60; M[2][3] = -5;
        GXLoadPosMtxImm(M, GX_PNMTX0);
        GXBegin(GX_TRIANGLES, GX_VTXFMT0, 3);
        for (int i = 0; i < 3; i++) GXPosition1x16(i);
        GXEnd();
        GXSetChanCtrl(GX_COLOR0A0, GX_DISABLE, GX_SRC_REG, GX_SRC_VTX, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
        GXSETARRAY(GX_VA_POS, posA, 0, 12, 0);

        /* --- 3. draw sync token + EFB copy to a texture of what is on screen so far --- */
        GXSetDrawSync(0x1234 + (frame == nframes - 1));
        GXSetTexCopySrc(0, 0, 640, 480);
        GXSetTexCopyDst(160, 120, GX_TF_RGBA8, GX_TRUE);
        uint32_t csz = GXGetTexBufferSize(160, 120, GX_TF_RGBA8, GX_FALSE, 0);
        void* copyBuf = garena_alloc(csz);
        GXCopyTex(copyBuf, GX_FALSE);
        GXPixModeSync();
        GXInvalidateTexAll();

        /* --- 4. display list: tilted textured quads (3D, perspective, fog), 2-stage TEV: I4 * vertex colour, then lerp with CI8 by its alpha --- */
        persp(P, 50, 640.0f / 480.0f, 1, 1000);
        GXSetProjection(P, GX_PERSPECTIVE);
        GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
        GXSetCullMode(GX_CULL_NONE);
        GXTexObj tex_i4;
        GXInitTexObj(&tex_i4, i4, 16, 16, GX_TF_I4, GX_CLAMP, GX_CLAMP, GX_FALSE);
        GXInitTexObjLOD(&tex_i4, GX_LINEAR, GX_LINEAR, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1);
        GXLoadTexObj(&tex_i4, GX_TEXMAP1);
        GXLoadTexObj(&tex_ci, GX_TEXMAP0);
        GXClearVtxDesc();
        GXSetVtxDesc(GX_VA_POS, GX_INDEX16);
        GXSetVtxDesc(GX_VA_CLR0, GX_INDEX8);
        GXSetVtxDesc(GX_VA_TEX0, GX_INDEX8);
        GXSetNumTexGens(2);
        GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
        GXSetTexCoordGen(GX_TEXCOORD1, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
        GXSetNumTevStages(2);
        GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD1, GX_TEXMAP1, GX_COLOR0A0);
        GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_ZERO);   /* I4 * vertex colour */
        GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_2, GX_TRUE, GX_TEVPREV);
        GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_RASA);
        GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR_NULL);
        GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_CPREV, GX_CC_TEXC, GX_CC_TEXA, GX_CC_ZERO);   /* lerp(prev, ci8, ci8.a) */
        GXSetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO);
        GXSetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
        GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0);
        GXSetFog(GX_FOG_LIN, 4.0f, 14.0f, 1, 1000, (GXColor){24, 28, 60, 255});

        uint32_t dlSize = 0x400;
        void* dl = garena_alloc(dlSize);
        GXBeginDisplayList(dl, dlSize);
        GXBegin(GX_QUADS, GX_VTXFMT0, 4);
        for (int i = 0; i < 4; i++) { GXPosition1x16(i); GXColor1x8(i); GXTexCoord1x8(i); }
        GXEnd();
        uint32_t dlLen = GXEndDisplayList();
        if (!dlLen) { fprintf(stderr, "display list overflowed\n"); return 1; }

        for (int k = 0; k < 4; k++) {            /* a row of quads receding into the fog, each through GXCallDisplayList */
            memset(M, 0, 48);
            M[0][0] = 2.4f; M[1][1] = 2.4f; M[2][2] = 1;
            M[0][3] = -6.0f + k * 3.2f; M[1][3] = -1.2f - 0.0f; M[2][3] = -4.0f - k * 3.0f;
            GXLoadPosMtxImm(M, GX_PNMTX0);
            GXCallDisplayList(dl, dlLen);
        }
        GXSetFog(GX_FOG_NONE, 0, 1, 1, 1000, clear);

        /* --- 5. the EFB copy drawn back as a 2D inset (RGBA8 texture), blended --- */
        GXSetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
        ortho(P, 0, 640, 0, 480, 0, 1000);
        GXSetProjection(P, GX_ORTHOGRAPHIC);
        GXTexObj tex_cp;
        GXInitTexObj(&tex_cp, copyBuf, 160, 120, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
        GXInitTexObjLOD(&tex_cp, GX_LINEAR, GX_LINEAR, 0, 0, 0, GX_FALSE, GX_FALSE, GX_ANISO_1);
        GXLoadTexObj(&tex_cp, GX_TEXMAP2);
        GXSetNumTexGens(1);
        GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
        GXSetNumTevStages(1);
        GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP2, GX_COLOR0A0);
        GXSetTevOp(GX_TEVSTAGE0, GX_REPLACE);
        GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
        GXClearVtxDesc();
        GXSetVtxDesc(GX_VA_POS, GX_DIRECT);
        GXSetVtxDesc(GX_VA_TEX0, GX_DIRECT);
        GXSetVtxAttrFmt(GX_VTXFMT2, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
        GXSetVtxAttrFmt(GX_VTXFMT2, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
        ident34(M);
        GXLoadPosMtxImm(M, GX_PNMTX0);
        GXBegin(GX_QUADS, GX_VTXFMT2, 4);
        GXPosition3f32(450, 20, -1);  GXTexCoord2f32(0, 0);
        GXPosition3f32(620, 20, -1);  GXTexCoord2f32(1, 0);
        GXPosition3f32(620, 150, -1); GXTexCoord2f32(1, 1);
        GXPosition3f32(450, 150, -1); GXTexCoord2f32(0, 1);
        GXEnd();
        GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);

        /* --- 6. finish: draw done + XFB copy --- */
        GXSetDrawDone();
        GXWaitDrawDone();
        if (frame == nframes - 1 && !getenv("MELEE_HOST_SHOTS")) gxglue_request_png(out);
        GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
        GXSetDispCopySrc(0, 0, 640, 480);
        GXCopyDisp(xfb, GX_TRUE);
        GXDrawDone();
        GXSetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE);
        VIWaitForRetrace();   /* the host frame boundary: timing CSV row, screenshot arming */
    }
    printf("frames=%llu token=0x%x drawdone_cb=%d front-end %.2f ms for %llu stream bytes\n", (unsigned long long) gxglue_frames(), g_token_seen,
           g_done_cb, gxglue_frontend_ns() / 1e6, (unsigned long long) gxglue_stream_bytes());
    int w, h; const uint8_t* px;
    if (!gxglue_last_frame(&px, &w, &h)) printf("no picture (null back end: GX SDK + front end only)\n");
    else printf("last frame %dx%d, wrote %s\n", w, h, out);
    return g_token_seen == 0x1235 && g_done_cb >= 1 ? 0 : 3;
}
