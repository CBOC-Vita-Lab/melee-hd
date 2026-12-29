/* SPDX-License-Identifier: Unlicense */
/* Melee HD: the vgx speed switches Galaxy 3.1.2 turns on at boot (its vita/vgx-game/entry.cpp + port/perf312.h + docs/TECHNICAL.md) that vgx's own code
 * leaves OFF unless the environment says otherwise, restricted to the ones that are generic (nothing about Galaxy's ocean / marine / fur / Mario content) and
 * that keep every pixel of the host harness' screenshots (stages 2, 3, 31, 32 and the menus, reports/p1-perfenv.md).  Header-only and plain C so options.c
 * (Vita, after config.txt is in the environment) and host_gx_sdk.cpp (host harness, before the renderer starts) call the same function.
 *
 * Every key is setenv(key, value, 0): a config.txt line (or a real environment variable on the host) always wins, including a 0.
 * MELEE_VGX_DEFAULTS=<mask> (config.txt) picks the groups, default 319 (15 + 16 + 32 + 256); 0 = none (the behaviour before this file):
 *   1  front end      decode / state-list / display-list-cache / culling shortcuts (all exact: same vertices, same state, same records)
 *   2  back end       uniform-block, merge, clear and upload shortcuts (exact)
 *   4  shadow / EFB   shadow-stencil, indirect-capture and clear-quad cuts of Galaxy's per-mode table (exact; not used by every scene)
 *   8  Vita GL        vitaGL-only switches (host-invisible: they are not compiled into the host build): UNI_SMALL, UNI_SHADOW, GXV_ASYNC_SHADERS=1, GXV_MISS_STANDIN=2
 *  16  shader text    (gpufix) the fragment / vertex shader generator's cuts: dead alpha / colour, register pressure, duplicate texture reads, mix folds, projective
 *                     reads, vertex output pruning, half precision with its final clamp, early alpha test (every texture read stays before the discard), full colour
 *                     mask where the EFB alpha is dead, nodiscard, discard-blend, texvec2, palrows, ind-vs, fs/vs trim, atfast=2.
 *                     Changes the shader texts: the shader pack must be harvested with the same switches (docs/SHADERPACK.md; the host harness calls this too).
 *  32  present / data (gpufix) fighter shadows at the render scale (GXV_SHADOW_SCALE_X100), texture budget 44 MiB, the present pass without its +-0.5/255 dither (GXV_DEBAND=0: FP16 present), the HUD cut of the edge pass, free video memory in O(1) (vitaGL patch 0031).
 *  64  fog moves      (gpufix) vertex fog (GXV_FOGVTX=2) with its own varying slot (GXV_FOG_BIND=2): only linear fog; OFF by default: Jungle Japes (stage 12) host proof showed it changes 384,193 px (max 4 levels); set MELEE_VGX_DEFAULTS=383 to try it on the console.
 * 128  TEV wrap       (gpufix, default OFF) GXV_FIX_TEVIN + GXV_TEVIN_CANON=2 + GXV_TEVIN_PREWRAP: GameCube's byte wrap of TEV register inputs (costs ALU; no stage showed a difference).
 * 256  subtle-exact   (default ON) player-imperceptible GPU cuts: GXV_FS_HALF_MINOR=1 (<=2/255 levels, keeping GXV_FS_FINCLAMP=1), GXV_TEX16=2 (exact bit-replicated 16-bit formats, <=1/255 LSB), GXV_VITA_USSE_CDRAM=1.
 * Not here, on purpose (see the report): Galaxy-content keys, pacing / auto-quality keys, warm-up / shader-pack keys. */
#ifndef MELEE_VGX_DEFAULTS_H
#define MELEE_VGX_DEFAULTS_H
#include <stdlib.h>

static inline void melee_vgx_defaults(void)
{
    static const char* const kFrontEnd[] = {
        "GXV_DECODE_NEON", "GXV_DECODE_X4", "GXV_STATE_BURST", "GXV_SL_BANK", "GXV_DYN_EARLY", "GXV_FEHOT", "GXV_FEPLAN", "GXV_FECUT_HINT", "GXV_FECUT_KEYID",
        "GXV_FECUT_SLHOT", "GXV_FE24_CLIP", "GXV_FE_STATEFAST", "GXV_POSDEFAULT", "GXV_DL_STRIP_RUN", "GXV_DLWELD", "GXV_HOTPROF_BOXCULL",
        "GXV_STATICCULL_PAL", "GXV_CULL_EARLY", "GXV_RIGIDMERGE", "GXV_TEXBAKE", "GXV_DYNCULL", "GXV_TINYLIST", "GXV_SLPOOL",
    };
    static const char* const kBackEnd[] = {
        "GXV_SLOW24_VRAMFREE", "GXV_MERGE_FAST", "GXV_BE_MERGE", "GXV_BE_OPA_SORT", "GXV_BE_USEPROG", "GXV_PX_NOOP", "GXV_PX_DEADCLEAR", "GXV_PX_SCISSOR", "GXV_FXSCANFAST", "GXV_CLEARQ",
        "GXV_GREY_LA88",
    };
    static const char* const kShadow[] = {
        /* Galaxy shadow-fill / indirect-capture / corner-pass keys (GXV_SS_*, INDCAP_*, SHADOW_STENCIL, CORNERPASS*, HOIST_GRID, SILH_GATE, SHADOW_CULLCOVER,
         * STAGEBUILD_FAST) are left off for Melee: every counter stayed 0 on stages 2, 3, 31 and 32 and the pictures are identical with them off (report p1-gpufix).
         * MELEE_VGX_DEFAULTS_GALAXY_SHADOW=1 in the environment turns them back on for an A/B. */
        "GXV_FIRSTCLEAR", "GXV_TAILDEPTH", "GXV_HUDN_NODEPTH",
    };
    static const char* const kShadowGalaxy[] = {
        "GXV_SS_TILEBOUND", "GXV_SS_ATRESET", "GXV_SS_FILLFOG", "GXV_SS_NOMASK", "GXV_INDCAP_PEEK", "GXV_INDCAP_VIS", "GXV_INDCAP_SKIP", "GXV_SHADOW_STENCIL",
        "GXV_CORNERPASS", "GXV_CORNERPASS_ALT", "GXV_HOIST_GRID", "GXV_STAGEBUILD_FAST", "GXV_SILH_GATE", "GXV_SHADOW_CULLCOVER",
    };
    static const char* const kVitaGl[] = { "GXV_UNI_SMALL", "GXV_UNI_SHADOW", "GXV_TEX_SWIZZLE" };
    static const char* const kShader[] = {
        "GXV_FS_ADEAD", "GXV_FS_NOCOLOR", "GXV_FS_REGS", "GXV_FS_TEXREUSE", "GXV_FS_MIXFOLD", "GXV_FS_PROJ", "GXV_VSOUT", "GXV_LTMERGE", "GXV_VS_LTSKIP",
        "GXV_FS_ATEARLY", "GXV_FS_HALF", "GXV_FS_HALF_FOG", "GXV_FS_FINCLAMP", "GXV_MASKFULL", "GXV_MASKFULL_RGB8",
        "GXV_NODISCARD", "GXV_DISCARD_BLEND", "GXV_PIX_ATPASS", "GXV_AT_TINY", "GXV_TEXVEC2", "GXV_PALROWS", "GXV_IND_VS", "GXV_FS_TRIM", "GXV_VS_TRIM",
    };
    static const char* const kPresent[] = {
        "GXV_EDGE_AA_HUDCUT", "GXV_SLOW24_VRAMFREE",   /* (GXV_LA88_MIPS=1 is gx_glue.cpp's; GXV_Q30_MSAA_STENCIL and GXV_CMPRA stay console A/Bs: CMPRA re-encodes the cut-out textures, 30 pixels up to 27 levels off in Stadium) */
    };
    static const char* const kTevWrap[] = { "GXV_FIX_TEVIN", "GXV_TEVIN_PREWRAP" };
    const char* m = getenv("MELEE_VGX_DEFAULTS");
    const int mask = m && *m ? atoi(m) : 15 + 16 + 32 + 256;
    unsigned i;
    if (mask & 1) for (i = 0; i < sizeof kFrontEnd / sizeof kFrontEnd[0]; ++i) setenv(kFrontEnd[i], "1", 0);
    if (mask & 2) for (i = 0; i < sizeof kBackEnd / sizeof kBackEnd[0]; ++i) setenv(kBackEnd[i], "1", 0);
    if (mask & 4) {
        for (i = 0; i < sizeof kShadow / sizeof kShadow[0]; ++i) setenv(kShadow[i], "1", 0);
        if (getenv("MELEE_VGX_DEFAULTS_GALAXY_SHADOW")) for (i = 0; i < sizeof kShadowGalaxy / sizeof kShadowGalaxy[0]; ++i) setenv(kShadowGalaxy[i], "1", 0);
        setenv("GXV_PIX_ZERO", "0", 0);   /* off: real Vita r25-s2-prof proved mode 3 culled 0.0 draws while costing ~2 ms FE */
        setenv("GXV_PASSHOIST", "0", 0);
        setenv("GXV_SHADOWFILL_BOUNDS", "0", 0);
    }
    if (mask & 1) setenv("GXV_DL_VARIANTS", "24", 0);   /* display-list cache: 24 variants of a list per entry (vgx's own default is 8) */
    if (mask & 16) {
        for (i = 0; i < sizeof kShader / sizeof kShader[0]; ++i) setenv(kShader[i], "1", 0);
        setenv("GXV_FS_ATFAST", "2", 0);
        setenv("GXV_FS_TRIM_PARTS", "47", 0);
    }
    if (mask & 32) {
        for (i = 0; i < sizeof kPresent / sizeof kPresent[0]; ++i) setenv(kPresent[i], "1", 0);
        setenv("GXV_DEBAND", "0", 0);
        setenv("GXV_BUMP", "1", 0);                  /* emboss (bump) texgens use the models' tangent / binormal (GX_VA_NBT); pictures change only where a bump map is drawn (Fountain of Dreams' spires) */
        setenv("GXV_FIGHTER_LODBIAS", "-50", 0);     /* -0.5 mip level on the fighters' mipmapped textures (the game marks their draws PORT_GX_MARK_PLAYER; ftdrawcommon.c) */
        setenv("GXV_SHADOW_SCALE_X100", "100", 0);   /* fighter shadow passes at the render scale: 2x changed at most 97 pixels of a picture and cost 0.4-0.8 ms of GPU time (22 Dec, console) */
        setenv("GXV_TEXBUDGET", "44", 0);            /* MiB of resident textures (the platform's own default is 32; 51.5 MiB of video memory were free at frame 1800 of a 4-player Fountain run) */
        setenv("GXV_FOGCUT", "3", 0);                /* menus: fog and colours folded into one cheap formula (vgx_tevfold.h) */
    }
    if (mask & 64) { setenv("GXV_FOGVTX", "2", 0); setenv("GXV_FOG_BIND", "2", 0); }
    if (mask & 128) { for (i = 0; i < sizeof kTevWrap / sizeof kTevWrap[0]; ++i) setenv(kTevWrap[i], "1", 0); setenv("GXV_TEVIN_CANON", "2", 0); }
    if (mask & 256) {
        setenv("GXV_FS_HALF_MINOR", "1", 0);
        setenv("GXV_TEX16", "2", 0);
        setenv("GXV_VITA_USSE_CDRAM", "1", 0);
        setenv("GXV_PIX_BLENDOFF", "2", 0);
    }
    if (mask & 8) {
        for (i = 0; i < sizeof kVitaGl / sizeof kVitaGl[0]; ++i) setenv(kVitaGl[i], "1", 0);
        setenv("GXV_ASYNC_SHADERS", "1", 0);   /* invisible background shader compilation on cores 1-2 (vgx_host_vita_hd.cpp + vgl_alloc_wrap.cpp) */
        setenv("GXV_MISS_STANDIN", "2", 0);    /* 2: waiting blended effects AND opaque map pieces with a linked look-alike render immediately while the worker compiles */
    }
}
#endif
