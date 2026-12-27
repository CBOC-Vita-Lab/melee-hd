/* gx_cache_test.c - the stale-cache trap: vgx trusts write notifications for memory it has decoded. A texture rewritten in place
 * (an archive reloaded at the same address) shows the OLD picture until gxglue_notify_write is called, unless hash_always is set.
 * Prints the centre pixel after: 1 first draw (red), 2 rewrite without notification, 3 rewrite + notify.  Usage: gx_cache_test [hash]  */
#include "gx_scene.h"
static void fill(uint8_t* t, uint8_t r, uint8_t g, uint8_t b) { /* RGBA8 4x4 tiles: AR block then GB block per tile (8x8 texture = 4 tiles) */
    for (int tile = 0; tile < 4; tile++) for (int i = 0; i < 16; i++) { uint8_t* q = t + tile * 64; q[i * 2] = 255; q[i * 2 + 1] = r; q[32 + i * 2] = g; q[32 + i * 2 + 1] = b; }
}
static int frame(GXTexObj* tex, const uint8_t* xfb) {
    GXClearVtxDesc(); GXSetVtxDesc(GX_VA_POS, GX_DIRECT); GXSetVtxDesc(GX_VA_TEX0, GX_DIRECT);
    GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_POS, GX_POS_XYZ, GX_F32, 0); GXSetVtxAttrFmt(GX_VTXFMT0, GX_VA_TEX0, GX_TEX_ST, GX_F32, 0);
    GXLoadTexObj(tex, GX_TEXMAP0);
    GXSetNumTexGens(1); GXSetTexCoordGen(GX_TEXCOORD0, GX_TG_MTX2x4, GX_TG_TEX0, GX_IDENTITY);
    GXSetNumTevStages(1); GXSetTevOrder(GX_TEVSTAGE0, GX_TEXCOORD0, GX_TEXMAP0, GX_COLOR0A0); GXSetTevOp(GX_TEVSTAGE0, GX_REPLACE);
    GXBegin(GX_QUADS, GX_VTXFMT0, 4);
    GXPosition3f32(0, 0, -1); GXTexCoord2f32(0, 0); GXPosition3f32(640, 0, -1); GXTexCoord2f32(1, 0);
    GXPosition3f32(640, 480, -1); GXTexCoord2f32(1, 1); GXPosition3f32(0, 480, -1); GXTexCoord2f32(0, 1);
    GXEnd();
    gxglue_request_png("gx_cache_test.png"); /* a PNG request also keeps the frame for gxglue_last_frame */
    GXCopyDisp((void*) xfb, GX_TRUE);
    GXDrawDone();
    const uint8_t* px; int w, h;
    if (!gxglue_last_frame(&px, &w, &h)) return -1;
    const uint8_t* c = px + ((h / 2) * w + w / 2) * 4;
    return (c[0] << 16) | (c[1] << 8) | c[2];
}
int main(int argc, char** argv) {
    gxglue_config cfg = {0}; cfg.efb_width = 640; cfg.efb_height = 480; cfg.hash_always = argc > 1;
    if (gxglue_init(&cfg)) return 1;   /* init first: hash_always must be known before regions are registered */
    arena_init();
    void* fifo = garena_alloc(0x40000); uint8_t* xfb = garena_alloc(640 * 480 * 2); uint8_t* tx = garena_alloc(256);
    GXInit(fifo, 0x40000);
    float P[4][4] = {{2.0f / 640, 0, 0, -1}, {0, -2.0f / 480, 0, 1}, {0, 0, -0.001f, -1}, {0, 0, 0, 1}};
    GXSetCullMode(GX_CULL_NONE);
    GXSetPixelFmt(GX_PF_RGB8_Z24, GX_ZC_LINEAR); GXSetNumChans(1); GXSetZMode(GX_FALSE, GX_ALWAYS, GX_FALSE); GXSetBlendMode(GX_BM_NONE, GX_BL_ONE, GX_BL_ZERO, GX_LO_CLEAR);
    GXSetAlphaCompare(GX_ALWAYS, 0, GX_AOP_AND, GX_ALWAYS, 0); GXSetCopyFilter(GX_FALSE, NULL, GX_FALSE, NULL);
    GXSetProjection(P, GX_ORTHOGRAPHIC); GXSetViewport(0, 0, 640, 480, 0, 1); GXSetScissor(0, 0, 640, 480); GXSetCullMode(GX_CULL_NONE);
    GXSetDispCopySrc(0, 0, 640, 480); GXSetDispCopyDst(640, 480);
    float M[3][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}}; GXLoadPosMtxImm(M, GX_PNMTX0);
    GXTexObj tex; GXInitTexObj(&tex, tx, 8, 8, GX_TF_RGBA8, GX_CLAMP, GX_CLAMP, GX_FALSE);
    fill(tx, 255, 0, 0);
    int a = frame(&tex, xfb);
    fill(tx, 0, 255, 0);
    int b = frame(&tex, xfb);
    gxglue_notify_write(tx, 256);
    int c = frame(&tex, xfb);
    printf("mode %s: first %06x, rewritten w/o notify %06x, after notify %06x\n", cfg.hash_always ? "hash_always" : "tracked", a, b, c);
    return c == 0x00ff00 ? 0 : 1;
}
