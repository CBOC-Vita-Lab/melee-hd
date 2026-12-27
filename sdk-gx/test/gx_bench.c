/* gx_bench.c - per-call cost of the path SDK call -> FIFO -> front-end parse for typical HSD draws, to estimate core-0 and
 * front-end milliseconds per frame (~800 draws).  Usage: gx_bench [frames=30] [draws=800] [full|min] [imm_pct=20] [le|be]
 *   draw kinds: retained display list (indexed, ~48 tris) after the state HSD sets per object, or an immediate-mode strip
 *   (shape animation: GXBegin + pos/nrm/tex per vertex, 24 vertices).
 *   full = ~30 state calls per draw (TEV 2 stages, texgen, chan, blend, z, cull...), min = matrix + texture + list only.
 * Host numbers are x86-64 at this container's clock; scale by the CPU ratio to the Vita's A9 (est. 3-5x slower: not measured). */
#include "gx_scene.h"
#include <time.h>
static uint64_t now_ns(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t) t.tv_sec * 1000000000ull + t.tv_nsec; }

int main(int argc, char** argv) {
    int frames = argc > 1 ? atoi(argv[1]) : 30, draws = argc > 2 ? atoi(argv[2]) : 800;
    int full = !(argc > 3 && !strcmp(argv[3], "min")), imm_pct = argc > 4 ? atoi(argv[4]) : 20;
    int le = argc > 5 && !strcmp(argv[5], "le");
    gxglue_config cfg = {0}; cfg.efb_width = 640; cfg.efb_height = 480; cfg.auto_regions = 1;
    arena_init();
    if (gxglue_init(&cfg)) { fprintf(stderr, "gxglue_init failed\n"); return 1; }
    gxglue_set_all_arrays_le(le);
    void* fifoMem = garena_alloc(0x40000);
    uint8_t* xfb = garena_alloc(640 * 480 * 2);
    enum { NV = 2000, NT = 8, NDL = 16 };
    uint8_t* pos = garena_alloc(NV * 12); uint8_t* nrm = garena_alloc(NV * 12); uint8_t* tc = garena_alloc(NV * 8);
    for (int i = 0; i < NV; i++) {
        float p[3] = {(i % 50) * 0.02f, (i / 50) * 0.02f, 0.1f * (i % 7)}, n[3] = {0, 0, 1}, t[2] = {(i % 50) / 50.0f, (i / 50) / 40.0f};
        for (int k = 0; k < 3; k++) { float v = p[k], w = n[k]; if (le) { memcpy(pos + i * 12 + k * 4, &v, 4); memcpy(nrm + i * 12 + k * 4, &w, 4); } else { put_bef(pos + i * 12 + k * 4, v); put_bef(nrm + i * 12 + k * 4, w); } }
        for (int k = 0; k < 2; k++) { if (le) memcpy(tc + i * 8 + k * 4, &t[k], 4); else put_bef(tc + i * 8 + k * 4, t[k]); }
    }
    uint8_t* texd[NT]; GXTexObj tex[NT];
    GXInit(fifoMem, 0x40000);
    GXSetViewport(0, 0, 640, 480, 0, 1); GXSetScissor(0, 0, 640, 480);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_NRM, GX_NRM_XYZ, GX_F32, 0);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    GXSetArray(GX_VA_POS, pos, 12); gxglue_set_array_le(GXGLUE_ARRAY_INDEX(GX_VA_POS), le);
    GXSetArray(GX_VA_NRM, nrm, 12); gxglue_set_array_le(GXGLUE_ARRAY_INDEX(GX_VA_NRM), le);
    GXSetArray(GX_VA_TEX0, tc, 8); gxglue_set_array_le(GXGLUE_ARRAY_INDEX(GX_VA_TEX0), le);
    for (int i = 0; i < NT; i++) {
        texd[i] = garena_alloc(64 * 64 * 4);
        for (int k = 0; k < 64 * 64 * 4; k++) texd[i][k] = (uint8_t) (k * 7 + i * 31);
        GXInitTexObj(&tex[i], texd[i], 64, 64, GX_TF_RGBA8, GX_REPEAT, GX_REPEAT, GX_FALSE);
    }
    /* retained display lists: indexed triangles, 16-bit indices, 144 vertices each */
    GXClearVtxDesc(); GXSetVtxDesc(GX_VA_POS, GX_INDEX16); GXSetVtxDesc(GX_VA_NRM, GX_INDEX16); GXSetVtxDesc(GX_VA_TEX0, GX_INDEX16);
    void* dl[NDL]; uint32_t dlLen[NDL];
    for (int d = 0; d < NDL; d++) {
        dl[d] = garena_alloc(0x1000);
        GXBeginDisplayList(dl[d], 0x1000);
        GXBegin(GX_TRIANGLES, GX_VTXFMT0, 144);
        for (int v = 0; v < 144; v++) { int i = (d * 97 + v * 3) % NV; GXPosition1x16(i); GXNormal1x16(i); GXTexCoord1x16(i); }
        GXEnd();
        dlLen[d] = GXEndDisplayList();
    }
    float P[4][4] = {{2.0f/640,0,0,-1},{0,-2.0f/480,0,1},{0,0,-0.001f,-1},{0,0,0,1}};
    GXSetProjection(P, GX_ORTHOGRAPHIC);
    float M[3][4] = {{300,0,0,100},{0,300,0,100},{0,0,1,-5}};
    GXSetCullMode(GX_CULL_NONE);
    GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE);
    uint64_t sdkNs = 0, flushNs = 0, calls = 0;
    gxglue_reset_stats();
    for (int f = 0; f < frames + 2; f++) {
        if (f == 2) { gxglue_reset_stats(); sdkNs = flushNs = 0; }
        uint64_t t0 = now_ns();
        for (int d = 0; d < draws; d++) {
            M[0][3] = (d % 20) * 25; M[1][3] = (d / 20 % 20) * 20;
            int imm = (d * 100 / draws) % 100 < imm_pct;
            GXLoadPosMtxImm(M, GX_PNMTX0);
            GXLoadNrmMtxImm(M, GX_PNMTX0);
            if (full) {
                GXLoadPosMtxImm(M, GX_PNMTX1); GXLoadPosMtxImm(M, GX_PNMTX2);   /* skin palette */
                GXSetTevColor(GX_TEVREG0, (GXColor){200, 100, 50, 255}); GXSetTevColor(GX_TEVREG1, (GXColor){20, 40, 60, 255});
                GXLoadTexObj(&tex[d % NT], GX_TEXMAP0);
                GXSetNumChans(1); GXSetChanCtrl(GX_COLOR0A0, GX_ENABLE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT0, GX_DF_CLAMP, GX_AF_NONE);
                GXSetChanCtrl(GX_COLOR1A1, GX_DISABLE, GX_SRC_REG, GX_SRC_REG, GX_LIGHT_NULL, GX_DF_NONE, GX_AF_NONE);
                GXSetChanAmbColor(GX_COLOR0A0, (GXColor){40, 40, 40, 255}); GXSetChanMatColor(GX_COLOR0A0, (GXColor){255, 255, 255, 255});
                GXSetNumTexGens(1); GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
                GXSetNumTevStages(2);
                GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0);
                GXSetTevColorIn(GX_TEVSTAGE0, GX_CC_ZERO, GX_CC_TEXC, GX_CC_RASC, GX_CC_ZERO);
                GXSetTevColorOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaIn(GX_TEVSTAGE0, GX_CA_ZERO, GX_CA_TEXA, GX_CA_RASA, GX_CA_ZERO);
                GXSetTevAlphaOp(GX_TEVSTAGE0, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevOrder(GX_TEVSTAGE1, GX_TEXCOORD_NULL, GX_TEXMAP_NULL, GX_COLOR_NULL);
                GXSetTevColorIn(GX_TEVSTAGE1, GX_CC_ZERO, GX_CC_CPREV, GX_CC_C0, GX_CC_ZERO);
                GXSetTevColorOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetTevAlphaIn(GX_TEVSTAGE1, GX_CA_ZERO, GX_CA_ZERO, GX_CA_ZERO, GX_CA_APREV);
                GXSetTevAlphaOp(GX_TEVSTAGE1, GX_TEV_ADD, GX_TB_ZERO, GX_CS_SCALE_1, GX_TRUE, GX_TEVPREV);
                GXSetBlendMode(GX_BM_BLEND, GX_BL_SRCALPHA, GX_BL_INVSRCALPHA, GX_LO_CLEAR);
                GXSetAlphaCompare(GX_GREATER, 8, GX_AOP_AND, GX_ALWAYS, 0);
                GXSetZMode(GX_TRUE, GX_LEQUAL, GX_TRUE); GXSetCullMode(GX_CULL_BACK);
                GXSetFog(GX_FOG_NONE, 0, 1, 0.1f, 1000, (GXColor){0, 0, 0, 0});
                GXSetColorUpdate(GX_TRUE); GXSetAlphaUpdate(GX_TRUE);
            } else GXLoadTexObj(&tex[d % NT], GX_TEXMAP0);
            if (imm) {
                GXClearVtxDesc(); GXSetVtxDesc(GX_VA_POS, GX_DIRECT); GXSetVtxDesc(GX_VA_NRM, GX_DIRECT); GXSetVtxDesc(GX_VA_TEX0, GX_DIRECT);
                GXBegin(GX_TRIANGLESTRIP, GX_VTXFMT0, 24);
                for (int v = 0; v < 24; v++) { GXPosition3f32(v * 0.5f, (v & 1) * 10.0f, 0); GXNormal3f32(0, 0, 1); GXTexCoord2f32(v * 0.04f, v & 1); }
                GXEnd();
                GXClearVtxDesc(); GXSetVtxDesc(GX_VA_POS, GX_INDEX16); GXSetVtxDesc(GX_VA_NRM, GX_INDEX16); GXSetVtxDesc(GX_VA_TEX0, GX_INDEX16);
            } else GXCallDisplayList(dl[d % NDL], dlLen[d % NDL]);
        }
        uint64_t t1 = now_ns();
        GXFlush();
        uint64_t t2 = now_ns();
        sdkNs += (t1 - t0) - 0; flushNs += t2 - t1;
        GXSetDispCopySrc(0, 0, 640, 480); GXSetDispCopyDst(640, 480);
        GXCopyDisp(xfb, GX_TRUE);
        GXDrawDone();
    }
    /* sdkNs includes the front-end time of overflow-triggered drains inside the loop (the staging FIFO is 4 MiB: normally none) */
    double fe = gxglue_frontend_ns() / 1e6 / frames, be = gxglue_backend_ns() / 1e6 / frames, sdk = (sdkNs - 0) / 1e6 / frames;
    printf("%s state, %d draws/frame (%d%% immediate), arrays %s-endian, %d frames\n", full ? "full" : "min", draws, imm_pct, le ? "little" : "big", frames);
    printf("  GX SDK calls on the game thread: %.3f ms/frame = %.2f us/draw  (stream %.0f KiB/frame)\n", sdk, sdk * 1000 / draws, gxglue_stream_bytes() / 1024.0 / frames);
    printf("  front end (vgx::ProcessStream)  : %.3f ms/frame = %.2f us/draw\n", fe, fe * 1000 / draws);
    printf("  back end (GL on llvmpipe, not representative): %.3f ms/frame\n", be);
    return 0;
}
