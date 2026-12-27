/* SPDX-License-Identifier: Unlicense */
/* Melee HD shader pack (see docs/SHADERPACK.md): the compiled shaders vitaGL would otherwise compile at run time with libshacccg (hundreds of ms
 * each).  vitaGL looks every shader up by the XXH3 of its source text; a pack file is a table (stage, hash) -> compiled program, read into RAM
 * once and answered from the vgxvita_shaderCacheRead_v1 hook.  A miss is compiled as before and written to the card's cache folder, so a console
 * builds its own cache over time.  The pack, the card cache folder and the compiler's options all carry the ABI below: change anything that
 * changes how a text compiles and the old pack / folder are ignored. */
#ifndef MELEE_HD_SHADERPACK_H
#define MELEE_HD_SHADERPACK_H

/* The compiler options vitaGL is set up with (vglSetupRuntimeShaderCompilerFrag): part of the ABI. */
#define HD_SHARK_OPT 3           /* SHARK_OPT_FAST */
#define HD_SHARK_FASTMATH 1
#define HD_SHARK_FRAG_FASTPREC 1
#define HD_SHARK_FRAG_FASTINT 1

/* Bump when the way shaders are compiled or bound changes (semantic bindings, compiler options, a new vitaGL in vdeps) and the text alone does
 * not change: the pack file's ABI hash and the cache folder's key both include it. */
#define HD_SHADERPACK_ABI_REV 2   /* 2: gpufix: the shader text switches of melee_vgx_defaults.h groups 16 and 64 (the profile word covers them too) */

#ifdef __cplusplus
extern "C" {
#endif
/* Before vglInit*: the cache folder (vglSetShaderCachePath) and whether the compiler is loaded lazily (a pack is there). */
void hd_shaderpack_early(void);
/* After vglInit* on the GL thread: reads the pack, and runs the console-side modes (MELEE_SHADERPACK_COMPILE / MELEE_SHADERPACK_MERGE). */
void hd_shaderpack_late(void);
/* The summary line (hits / misses / compiles) for the log; called at shutdown or whenever the platform wants. */
void hd_shaderpack_log_summary(void);
/* Fast read-only RAM pack lookup (no SD I/O, does not mutate hit/miss stats): 1 if path is in any loaded pack, else 0. */
int hd_shaderpack_has_path(const char* path);
/* The same for a shader text exactly as glShaderSource receives it (fragment: 0 vertex, 1 fragment): 1 when a pack or this run's background compiles hold
 * its compiled form in RAM. Any thread. A text answered here is never compiled or written by the background worker. */
int hd_shaderpack_has_text(const char* joined, int fragment);
/* Worker thread, after vglCompileShaderPairToCache succeeded for this pair: reads the files it wrote back into RAM (in the layout glCompileShader reads),
 * so the render thread's link of the program reads no file. Either text may be NULL. */
void hd_shaderpack_worker_compiled(const char* vsJoined, const char* fsJoined);
#ifdef __cplusplus
}
#endif
#endif
