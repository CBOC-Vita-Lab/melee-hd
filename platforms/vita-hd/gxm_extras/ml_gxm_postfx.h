// SPDX-License-Identifier: Unlicense
// Melee HD 1.2 — GXM-Native Presentation, Post-FX & EFB Copy Cg Shaders.
//
// Self-contained PlayStation Vita Cg (libvitashark / libshacccg) shader sources,
// uniform parameter descriptors, vertex attribute layout, and deterministic
// uniform-packing helpers for Agent 1's direct libSceGxm backend
// (gxm_efb.cpp / vgx_host_gxm_hd.cpp).
//
// Coordinate & Viewport Contract (Direct libSceGxm):
//   * Direct GXM uses TOP-DOWN viewports:
//       sceGxmSetViewport(ctx, w * 0.5f, w * 0.5f, h * 0.5f, h * 0.5f, 0.5f, 0.5f)
//     where a_pos.y = -1.0 maps to screen row 0 (TOP) and v = 0.0 is row 0 (TOP)
//     of linear GXM EFB / display / CPU textures.
//   * Therefore `flipY = false` is the upright DEFAULT for all GXM surfaces!
//     Pass `flipY = true` ONLY when rendering with a bottom-up GL-style viewport
//     (yScale = -h * 0.5f) or a vertically inverted source surface.
//   * Depth mapping with zOffset = 0.5f, zScale = 0.5f (e.g. SolidColor clears):
//     NDC z = 2.0f * depth - 1.0f maps depth in [0, 1] to hardware depth [0, 1].
//
// Uniform Naming & F16 Safety:
//   * Every shader uses standard `u_a..u_e` vec4 uniforms in the default uniform
//     buffer (container 14), so they work seamlessly with BOTH DrawUtilQuad
//     (vsU[0..1] -> u_a..u_b, fsU[0..7] -> u_a..u_h) AND direct
//     sceGxmProgramFindParameterByName() + sceGxmSetUniformDataF().
//   * Vertex shaders ALWAYS compile at FP32 (vs_fast_precision = false) so
//     960x544 sub-texel UVs never quantize to FP16 (~1/1024 near 1.0).
//   * BlitOverlay, EfbCopyMatrix, and SolidColor compile FS at FP32
//     (fs_fast_precision = false) — trivial fillrate with zero F16 uniform
//     promotion risk.
//   * EdgeAaCas and CasSharpen compile FS with SGX543 half-precision ALU
//     (fs_fast_precision = true) using explicit `half` literals & `fixed4 : COLOR`
//     output while keeping all UVs and uniform reads in FP32 float before
//     narrowing.
//
// Texture Sampler Requirements:
//   * EdgeAaCas REQUIRES `SCE_GXM_TEXTURE_FILTER_LINEAR` on `u_src` (half-texel
//     diagonal taps rely on 2x2 bilinear averaging and FXAA sub-pixel taps rely
//     on bilinear interpolation).
//   * Both EdgeAaCas and CasSharpen clamp all 5 initial taps against `lim` so
//     AutoQ sub-rect viewports never bleed stale VRAM from outside `srcRect`.
#pragma once

#include <cstddef>
#include <cstdint>

namespace melee {
namespace gxm {

enum class PostFxId : uint32_t {
    // Combined single-pass FXAA 3.11 Console EdgeAA + FP16 CAS Unsharp Sharpen
    // with guarded 1-LSB IGN debanding. Flat pixels (~85-95%) take 0 extra
    // texture reads and run CAS directly on the 5 diagonal taps (with the 4/3
    // diagonal bilinear compensation factor). REQUIRES bilinear filter on u_src.
    EdgeAaCas = 0,

    // Pure FP16 5-tap Contrast Adaptive Sharpening (CAS) with 5 sub-rect clamped
    // cardinal taps (center + L/R/U/D) and guarded IGN debanding. Used when
    // hardware 2x/4x MSAA is active or EdgeAA is disabled.
    CasSharpen = 1,

    // Widescreen (16:9) / Pillarbox (73:60) display blit and crisp UI/video
    // overlay shader (BootUI progress backdrop/bar, THP/opening movie frames).
    // Supports UV crop/scale/Y-flip (VS u_a), RGBA fade/tint (FS u_a), and
    // opaque-alpha override vs alpha-blended overlay (FS u_b). Filter mode
    // (POINT vs LINEAR) is chosen on the bound SceGxmTexture.
    BlitOverlay = 2,

    // 4x4 colour-conversion matrix + additive bias EFB copy shader for GX
    // CopyTex intensity, alpha, and channel-swizzle conversions (shadow maps
    // GX_CTF_R4 -> RRRR, RGB565 -> RGB1, I4/I8/IA4/IA8, A8, RG8, GB8).
    // FS u_a..u_d = mat rows 0..3, FS u_e = add bias (exact DrawUtilQuad layout).
    EfbCopyMatrix = 3,

    // Solid RGBA fill shader for black pillarbox bars and EFB clears.
    // FS u_a = RGBA colour. Depth clears encode nz = 2*z - 1 in a_pos.z
    // (with viewport zOffset = 0.5f, zScale = 0.5f).
    SolidColor = 4,

    // Edge Smoothing of a whole picture shown at its own size: five reads the
    // hardware makes before the fragment program starts, no branch. Takes
    // EdgeAaCas's place there (see ml_gxm_postfx.cpp). REQUIRES bilinear filter.
    EdgeSmooth = 5,

    Count = 6
};

// Standard 16-byte NDC quad vertex shared by every PostFxId vertex shader.
// Attribute "a_pos": SCE_GXM_ATTRIBUTE_FORMAT_F32, 4 components, offset 0,
// stride 16 bytes. Unit quad spans [-1, +1] in X/Y; callers either position
// the destination rect via sceGxmSetViewport() with kUnitQuadVertices or write
// target NDC coordinates directly into the 4 vertices.
struct PostFxQuadVertex {
    float x;
    float y;
    float z;
    float w;
};

struct PostFxVertexAttrDesc {
    const char* name;
    uint16_t offset;
    uint8_t component_count; // 4 (F32x4)
    uint8_t stride;          // sizeof(PostFxQuadVertex) == 16
};

inline constexpr char kPostFxAttrPosName[] = "a_pos";
inline constexpr char kPostFxSamplerName[] = "u_src";
inline constexpr uint32_t kPostFxSamplerUnit = 0u;

inline constexpr PostFxVertexAttrDesc kPostFxPosAttr = {
    kPostFxAttrPosName,
    0u,
    4u,
    static_cast<uint8_t>(sizeof(PostFxQuadVertex)),
};

// Standard full-viewport NDC quad (2 triangles, 6 u16 indices, no cull).
// Under direct GXM's top-down viewport (yScale = +h * 0.5f):
//   vertex 0 (-1,-1) = top-left,    vertex 1 (+1,-1) = top-right,
//   vertex 2 (-1,+1) = bottom-left, vertex 3 (+1,+1) = bottom-right.
inline constexpr PostFxQuadVertex kUnitQuadVertices[4] = {
    {-1.0f, -1.0f, 0.0f, 1.0f},
    { 1.0f, -1.0f, 0.0f, 1.0f},
    {-1.0f,  1.0f, 0.0f, 1.0f},
    { 1.0f,  1.0f, 0.0f, 1.0f},
};
inline constexpr uint16_t kUnitQuadIndices[6] = {0u, 1u, 2u, 2u, 1u, 3u};

// Metadata returned for each shader pair so the GXM backend can compile via
// shark_compile_shader_extended(), register with SceGxmShaderPatcher, and
// bind via either DrawUtilQuad (u_a..u_e) or sceGxmProgramFindParameterByName().
struct PostFxShaderDesc {
    PostFxId id;
    const char* name;                // Stable shader-pack key prefix
    const char* vs_name;             // Stable vertex shader cache name
    const char* fs_name;             // Stable fragment shader cache name
    const char* vs_cg;               // Null-terminated PlayStation Vita Cg VS
    uint32_t vs_cg_len;              // Byte length (excluding NUL)
    const char* fs_cg;               // Null-terminated PlayStation Vita Cg FS
    uint32_t fs_cg_len;              // Byte length (excluding NUL)
    const char* const* vs_uniforms;  // Default-buffer vec4 names: u_a[, u_b]
    uint32_t vs_uniform_count;
    const char* const* fs_uniforms;  // Default-buffer vec4 names: u_a..u_e
    uint32_t fs_uniform_count;
    const char* sampler_name;        // "u_src" (TEXUNIT0) or nullptr
    uint32_t sampler_unit;           // 0
    bool vs_fast_precision;          // Always false (FP32 UV precision)
    bool fs_fast_precision;          // True for EdgeAaCas/CasSharpen/EdgeSmooth; false for Blit/Copy/Solid
    bool require_linear_filter;      // True for EdgeAaCas/EdgeSmooth (mandatory linear filter)
};

// Uniform blocks mapped 1-to-1 to DrawUtilQuad::vsU[0..1] and fsU[0..4] (u_a..u_e).
struct EdgeAaCasUniforms {
    // VS uniforms
    float vs_u_a[4]; // u_a: rect (u0, v0, du, dv)
    float vs_u_b[4]; // u_b: size (texW, texH, 1/texW, 1/texH)
    // FS uniforms
    float fs_u_a[4]; // u_a: size (texW, texH, 1/texW, 1/texH)
    float fs_u_b[4]; // u_b: lim  (minU, minV, maxU, maxV) half-texel inset clamp
    float fs_u_c[4]; // u_c: p    (edgeThrMin, edgeThr, sharpness [0..1.5], debugTint)
    float fs_u_d[4]; // u_d: q    (edgeSpanSharpness [default 8.0], debandAmp, 0, 0)
};

struct EdgeSmoothUniforms {
    // VS uniforms
    float vs_u_a[4]; // u_a: rect (u0, v0, du, dv)
    float vs_u_b[4]; // u_b: size (texW, texH, 1/texW, 1/texH)
    // FS uniforms
    float fs_u_a[4]; // u_a: (luma weights / ramp, -threshold / ramp)
};

struct CasSharpenUniforms {
    // VS uniforms
    float vs_u_a[4]; // u_a: rect (u0, v0, du, dv)
    float vs_u_b[4]; // u_b: size (texW, texH, 1/texW, 1/texH)
    // FS uniforms
    float fs_u_a[4]; // u_a: lim  (minU, minV, maxU, maxV) half-texel inset clamp
    float fs_u_b[4]; // u_b: p    (sharpness [0..1.5], debandAmp, 0, 0)
};

struct BlitOverlayUniforms {
    // VS uniforms
    float vs_u_a[4]; // u_a: rect   (u0, v0, du, dv)
    // FS uniforms
    float fs_u_a[4]; // u_a: color  (RGBA tint / fade multiplier, default 1,1,1,1)
    float fs_u_b[4]; // u_b: params (forceOpaqueAlpha [0 or 1], 0, 0, 0)
};

struct EfbCopyMatrixUniforms {
    // VS uniforms
    float vs_u_a[4]; // u_a: rect (u0, v0, du, dv)
    // FS uniforms: out = clamp(mat * c + add, 0, 1)
    float fs_u_a[4]; // u_a: mat row 0
    float fs_u_b[4]; // u_b: mat row 1
    float fs_u_c[4]; // u_c: mat row 2
    float fs_u_d[4]; // u_d: mat row 3
    float fs_u_e[4]; // u_e: add bias
};

struct SolidColorUniforms {
    // FS uniforms
    float fs_u_a[4]; // u_a: RGBA fill colour
};

// Descriptor lookup (returns nullptr if id >= PostFxId::Count).
const PostFxShaderDesc* GetPostFxDesc(PostFxId id) noexcept;
uint32_t GetPostFxCount() noexcept;

// Computes normalized UV rect (u0, v0, du, dv) and half-texel inset clamp
// bounds (minU, minV, maxU, maxV) for a source pixel rectangle inside a
// texW x texH texture.
// Default flipY = false matches direct GXM's top-down viewport (yScale = +h/2)
// and top-down linear textures (v=0 at top row).
void ComputePostFxUvRect(int srcX, int srcY, int srcW, int srcH,
                         int texW, int texH, bool flipY,
                         float outRect[4], float outLim[4]) noexcept;

// Computes Melee HD's display viewport rectangle (x, y, w, h) on a dispW x dispH
// screen: full screen for 16:9 widescreen, or centered 73:60 pillarbox
// (662x544 at x=149 on Vita's 960x544 OLED/LCD) matching Melee 1.1.
void ComputeDisplayRect(int dispW, int dispH, bool wide,
                        int outDispRect[4]) noexcept;

// Matches Melee 1.1's CasSharpenAmount(): returns 0.0 for 1:1 native output
// (m <= 1.005), otherwise clamp(0.35 + (m - 1.0) * 1.45, 0.0, 0.85).
float ComputeAutoCasSharpness(int srcW, int srcH, int dstW, int dstH) noexcept;

// Matches Melee 1.1's live EdgeAA strength slider (1..10 -> relative luma
// threshold 0.250 .. 0.065; default 0.125 at strength 6).
float ComputeEdgeAaThreshold(int strength_1_to_10) noexcept;

// Deterministic uniform-packing helpers (default flipY = false for top-down GXM).
void PackEdgeAaCasUniforms(int srcX, int srcY, int srcW, int srcH,
                           int texW, int texH, bool flipY,
                           float sharpness,
                           float edgeThreshold,
                           float edgeThresholdMin,
                           float edgeSpanSharpness,
                           bool deband,
                           bool debugTint,
                           EdgeAaCasUniforms& out) noexcept;

// The whole texW x texH texture; edgeThreshold as for EdgeAaCas (the slider's 0.250 .. 0.065).
void PackEdgeSmoothUniforms(int texW, int texH, float edgeThreshold, EdgeSmoothUniforms& out) noexcept;

void PackCasSharpenUniforms(int srcX, int srcY, int srcW, int srcH,
                            int texW, int texH, bool flipY,
                            float sharpness,
                            bool deband,
                            CasSharpenUniforms& out) noexcept;

void PackBlitOverlayUniforms(int srcX, int srcY, int srcW, int srcH,
                             int texW, int texH, bool flipY,
                             const float rgbaTint[4],
                             bool forceOpaqueAlpha,
                             BlitOverlayUniforms& out) noexcept;

void PackEfbCopyMatrixUniforms(int srcX, int srcY, int srcW, int srcH,
                               int texW, int texH, bool flipY,
                               const float mat[4][4],
                               const float add[4],
                               EfbCopyMatrixUniforms& out) noexcept;

void PackSolidColorUniforms(float r, float g, float b, float a,
                            SolidColorUniforms& out) noexcept;

} // namespace gxm
} // namespace melee
