/* gx_scene.h - shared by gx_synth_test.c and gx_bench.c: a tiny "guest memory" (registered with the glue) and big-endian
 * helpers, so the test feeds the SDK data laid out as the console's memory would be (texture bytes, TLUT and vertex arrays
 * are big-endian in guest memory; the front end reads them as such). */
#ifndef GX_SCENE_H
#define GX_SCENE_H
#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <stdio.h>
#include <dolphin/gx.h>
#include "gxglue.h"

#define ARENA_BYTES (24u << 20)
static uint8_t* g_arena;
static uint32_t g_used;
static void* garena_alloc(uint32_t n) {
    void* p;
    g_used = (g_used + 31u) & ~31u;
    if (g_used + n > ARENA_BYTES) { fprintf(stderr, "arena full\n"); exit(2); }
    p = g_arena + g_used;
    g_used += n;
    memset(p, 0, n);
    return p;
}
static void arena_init(void) {
    g_arena = (uint8_t*) aligned_alloc(4096, ARENA_BYTES);
    gxglue_add_region(g_arena, ARENA_BYTES);
}
static void put_be32(uint8_t* p, uint32_t v) { p[0] = v >> 24; p[1] = v >> 16; p[2] = v >> 8; p[3] = v; }
static void put_bef(uint8_t* p, float f) { uint32_t v; memcpy(&v, &f, 4); put_be32(p, v); }
static void put_be16(uint8_t* p, uint16_t v) { p[0] = v >> 8; p[1] = v; }
#endif
