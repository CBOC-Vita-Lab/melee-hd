// SPDX-License-Identifier: Unlicense
// Melee HD 1.2 — GXM-Native Presentation, Post-FX & EFB Copy Cg Shaders.

#include "ml_gxm_postfx.h"

#include <algorithm>
#include <cstring>

namespace melee {
namespace gxm {
namespace {

// ============================================================================
// 1. Combined Single-Pass FXAA 3.11 Console EdgeAA + FP16 CAS Unsharp Sharpen
// ============================================================================
// Uniform mapping (DrawUtilQuad / sceGxmSetUniformDataF compatible):
//   VS u_a = rect (u0, v0, du, dv)
//   VS u_b = size (texW, texH, invW, invH)
//   FS u_a = size (texW, texH, invW, invH)
//   FS u_b = lim  (minU, minV, maxU, maxV) — sub-rect clamp (prevents AutoQ VRAM bleed)
//   FS u_c = p    (edgeThrMin, edgeThr, sharpness [0..1.5], debugTint)
//   FS u_d = q    (edgeSpanSharpness [default 8.0], debandAmp, 0, 0)
// REQUIRES SCE_GXM_TEXTURE_FILTER_LINEAR on u_src (half-texel diagonal taps).
static constexpr char kEdgeAaCasVs[] =
    "void main(\n"
    "    float4 a_pos,\n"
    "    uniform float4 u_a,\n"
    "    uniform float4 u_b,\n"
    "    out float4 v_pos : POSITION,\n"
    "    out float2 v_uv : TEXCOORD0,\n"
    "    out float2 v_tex1 : TEXCOORD1,\n"
    "    out float2 v_tex2 : TEXCOORD2,\n"
    "    out float2 v_tex3 : TEXCOORD3,\n"
    "    out float2 v_tex4 : TEXCOORD4\n"
    ") {\n"
    "    float2 uv = u_a.xy + (a_pos.xy * 0.5f + 0.5f) * u_a.zw;\n"
    "    float2 h = u_b.zw * 0.5f;\n"
    "    v_uv = uv;\n"
    "    v_tex1 = uv + float2(-h.x, -h.y);\n"
    "    v_tex2 = uv + float2( h.x, -h.y);\n"
    "    v_tex3 = uv + float2(-h.x,  h.y);\n"
    "    v_tex4 = uv + float2( h.x,  h.y);\n"
    "    v_pos = float4(a_pos.xy, 0.0f, 1.0f);\n"
    "}\n";

static constexpr char kEdgeAaCasFs[] =
    "fixed4 main(\n"
    "    float2 v_uv : TEXCOORD0,\n"
    "    float2 v_tex1 : TEXCOORD1,\n"
    "    float2 v_tex2 : TEXCOORD2,\n"
    "    float2 v_tex3 : TEXCOORD3,\n"
    "    float2 v_tex4 : TEXCOORD4,\n"
    "    float4 v_wpos : WPOS,\n"
    "    uniform sampler2D u_src : TEXUNIT0,\n"
    "    uniform float4 u_a,\n"
    "    uniform float4 u_b,\n"
    "    uniform float4 u_c,\n"
    "    uniform float4 u_d\n"
    ") : COLOR {\n"
    "    const half3 kLuma = half3(0.299h, 0.587h, 0.114h);\n"
    "    const half3 kOne = half3(1.0h, 1.0h, 1.0h);\n"
    "    const half3 kEps = half3(6.2e-5h, 6.2e-5h, 6.2e-5h);\n"
    "    float2 limLo = u_b.xy;\n"
    "    float2 limHi = u_b.zw;\n"
    "    float2 uvC = clamp(v_uv, limLo, limHi);\n"
    "    half3 m = half3(tex2Dlod(u_src, float4(uvC, 0.0f, 0.0f)).rgb);\n"
    "    half3 cNW = half3(tex2Dlod(u_src, float4(clamp(v_tex1, limLo, limHi), 0.0f, 0.0f)).rgb);\n"
    "    half3 cNE = half3(tex2Dlod(u_src, float4(clamp(v_tex2, limLo, limHi), 0.0f, 0.0f)).rgb);\n"
    "    half3 cSW = half3(tex2Dlod(u_src, float4(clamp(v_tex3, limLo, limHi), 0.0f, 0.0f)).rgb);\n"
    "    half3 cSE = half3(tex2Dlod(u_src, float4(clamp(v_tex4, limLo, limHi), 0.0f, 0.0f)).rgb);\n"
    "    half lM = dot(m, kLuma);\n"
    "    half lNW = dot(cNW, kLuma);\n"
    "    half lNE = dot(cNE, kLuma);\n"
    "    half lSW = dot(cSW, kLuma);\n"
    "    half lSE = dot(cSE, kLuma);\n"
    "    half lMin = min(min(lNW, lNE), min(lSW, lSE));\n"
    "    half lMax = max(max(lNW, lNE), max(lSW, lSE));\n"
    "    half hi = max(lMax, lM);\n"
    "    half lo = min(lMin, lM);\n"
    "    float thrMinF = u_c.x;\n"
    "    float thrRelF = u_c.y;\n"
    "    float sharpF = u_c.z;\n"
    "    half3 o;\n"
    "    if (hi - lo < max(half(thrMinF), hi * half(thrRelF))) {\n"
    "        if (sharpF <= 0.0f) {\n"
    "            o = m;\n"
    "        } else {\n"
    "            half3 mn = min(m, min(min(cNW, cNE), min(cSW, cSE)));\n"
    "            half3 mx = max(m, max(max(cNW, cNE), max(cSW, cSE)));\n"
    "            half3 dmn = min(mn, kOne - mx);\n"
    "            half3 amp = saturate(dmn / max(mx, kEps));\n"
    "            // 4/3 diagonal bilinear compensation: each half-texel diagonal tap\n"
    "            // already mixes 1/4 of m, so -0.125 * (4/3) = -0.16666667 matches\n"
    "            // cardinal 5-tap CAS response; clamp w >= -0.22h keeps denom >= 0.12h.\n"
    "            half peak = half(-0.16666667f * clamp(sharpF, 0.0f, 1.5f));\n"
    "            half3 w = max(sqrt(max(amp, kEps)) * peak, half3(-0.22h, -0.22h, -0.22h));\n"
    "            o = saturate((m + (cNW + cNE + cSW + cSE) * w) / (kOne + 4.0h * w));\n"
    "        }\n"
    "    } else {\n"
    "        float2 dir = float2(float((lSW + lSE) - (lNW + lNE)),\n"
    "                            float((lNW + lSW) - (lNE + lSE)));\n"
    "        dir = dir * rsqrt(max(dot(dir, dir), 6.2e-5f));\n"
    "        float2 d1 = dir * u_a.zw * 0.5f;\n"
    "        float dirMin = max(min(abs(dir.x), abs(dir.y)) * u_d.x, 1.0e-4f);\n"
    "        float2 d2 = clamp(dir / dirMin, float2(-2.0f, -2.0f), float2(2.0f, 2.0f)) * u_a.zw * 2.0f;\n"
    "        float2 uvA0 = clamp(uvC - d1, limLo, limHi);\n"
    "        float2 uvA1 = clamp(uvC + d1, limLo, limHi);\n"
    "        float2 uvB0 = clamp(uvC - d2, limLo, limHi);\n"
    "        float2 uvB1 = clamp(uvC + d2, limLo, limHi);\n"
    "        half3 a = half3(tex2Dlod(u_src, float4(uvA0, 0.0f, 0.0f)).rgb)\n"
    "                + half3(tex2Dlod(u_src, float4(uvA1, 0.0f, 0.0f)).rgb);\n"
    "        half3 b = (half3(tex2Dlod(u_src, float4(uvB0, 0.0f, 0.0f)).rgb)\n"
    "                 + half3(tex2Dlod(u_src, float4(uvB1, 0.0f, 0.0f)).rgb)) * 0.25h\n"
    "                + a * 0.25h;\n"
    "        half lb = dot(b, kLuma);\n"
    "        o = (lb < lMin || lb > lMax) ? (a * 0.5h) : b;\n"
    "        if (u_c.w > 0.5f) {\n"
    "            o = lerp(o, half3(1.0h, 0.0h, 0.0h), 0.5h);\n"
    "        }\n"
    "    }\n"
    "    if (u_d.y > 0.0f) {\n"
    "        float dn = frac(52.9829189f * frac(dot(v_wpos.xy, float2(0.06711056f, 0.00583715f)))) - 0.5f;\n"
    "        o = saturate(o + half(dn * u_d.y));\n"
    "    }\n"
    "    return fixed4(o, 1.0h);\n"
    "}\n";

static const char* const kEdgeAaCasVsUniforms[] = {"u_a", "u_b"};
static const char* const kEdgeAaCasFsUniforms[] = {"u_a", "u_b", "u_c", "u_d"};

// ============================================================================
// 2. CAS-Only 5-Tap FP16 Sharpen Present Shader (MSAA / EdgeAA-Off Fast Path)
// ============================================================================
// Uniform mapping:
//   VS u_a = rect (u0, v0, du, dv)
//   VS u_b = size (texW, texH, invW, invH)
//   FS u_a = lim  (minU, minV, maxU, maxV) — sub-rect clamp (prevents AutoQ VRAM bleed)
//   FS u_b = p    (sharpness [0..1.5], debandAmp, 0, 0)
static constexpr char kCasSharpenVs[] =
    "void main(\n"
    "    float4 a_pos,\n"
    "    uniform float4 u_a,\n"
    "    uniform float4 u_b,\n"
    "    out float4 v_pos : POSITION,\n"
    "    out float2 v_uv : TEXCOORD0,\n"
    "    out float2 v_tex1 : TEXCOORD1,\n"
    "    out float2 v_tex2 : TEXCOORD2,\n"
    "    out float2 v_tex3 : TEXCOORD3,\n"
    "    out float2 v_tex4 : TEXCOORD4\n"
    ") {\n"
    "    float2 uv = u_a.xy + (a_pos.xy * 0.5f + 0.5f) * u_a.zw;\n"
    "    v_uv = uv;\n"
    "    v_tex1 = uv - float2(u_b.z, 0.0f);\n"
    "    v_tex2 = uv + float2(u_b.z, 0.0f);\n"
    "    v_tex3 = uv - float2(0.0f, u_b.w);\n"
    "    v_tex4 = uv + float2(0.0f, u_b.w);\n"
    "    v_pos = float4(a_pos.xy, 0.0f, 1.0f);\n"
    "}\n";

static constexpr char kCasSharpenFs[] =
    "fixed4 main(\n"
    "    float2 v_uv : TEXCOORD0,\n"
    "    float2 v_tex1 : TEXCOORD1,\n"
    "    float2 v_tex2 : TEXCOORD2,\n"
    "    float2 v_tex3 : TEXCOORD3,\n"
    "    float2 v_tex4 : TEXCOORD4,\n"
    "    float4 v_wpos : WPOS,\n"
    "    uniform sampler2D u_src : TEXUNIT0,\n"
    "    uniform float4 u_a,\n"
    "    uniform float4 u_b\n"
    ") : COLOR {\n"
    "    const half3 kOne = half3(1.0h, 1.0h, 1.0h);\n"
    "    const half3 kEps = half3(6.2e-5h, 6.2e-5h, 6.2e-5h);\n"
    "    float2 limLo = u_a.xy;\n"
    "    float2 limHi = u_a.zw;\n"
    "    half3 c = half3(tex2Dlod(u_src, float4(clamp(v_uv, limLo, limHi), 0.0f, 0.0f)).rgb);\n"
    "    half3 l = half3(tex2Dlod(u_src, float4(clamp(v_tex1, limLo, limHi), 0.0f, 0.0f)).rgb);\n"
    "    half3 r = half3(tex2Dlod(u_src, float4(clamp(v_tex2, limLo, limHi), 0.0f, 0.0f)).rgb);\n"
    "    half3 u = half3(tex2Dlod(u_src, float4(clamp(v_tex3, limLo, limHi), 0.0f, 0.0f)).rgb);\n"
    "    half3 d = half3(tex2Dlod(u_src, float4(clamp(v_tex4, limLo, limHi), 0.0f, 0.0f)).rgb);\n"
    "    half3 mn = min(c, min(min(l, r), min(u, d)));\n"
    "    half3 mx = max(c, max(max(l, r), max(u, d)));\n"
    "    half3 amp = saturate(min(mn, kOne - mx) / max(mx, kEps));\n"
    "    float sharpF = u_b.x;\n"
    "    half peak = half(-0.125f * clamp(sharpF, 0.0f, 1.5f));\n"
    "    half3 w = sqrt(max(amp, kEps)) * peak;\n"
    "    half3 o = (sharpF <= 0.0f)\n"
    "            ? c\n"
    "            : saturate((c + (l + r + u + d) * w) / (kOne + 4.0h * w));\n"
    "    if (u_b.y > 0.0f) {\n"
    "        float dn = frac(52.9829189f * frac(dot(v_wpos.xy, float2(0.06711056f, 0.00583715f)))) - 0.5f;\n"
    "        o = saturate(o + half(dn * u_b.y));\n"
    "    }\n"
    "    return fixed4(o, 1.0h);\n"
    "}\n";

static const char* const kCasSharpenVsUniforms[] = {"u_a", "u_b"};
static const char* const kCasSharpenFsUniforms[] = {"u_a", "u_b"};

// ============================================================================
// 3. Widescreen / Pillarbox Blit + Overlay Shader (BootUI / THP / Plain Blit)
// ============================================================================
// Shared UV-rect VS used by BlitOverlay and EfbCopyMatrix:
//   VS u_a = rect (u0, v0, du, dv)
static constexpr char kUvRectVs[] =
    "void main(\n"
    "    float4 a_pos,\n"
    "    uniform float4 u_a,\n"
    "    out float4 v_pos : POSITION,\n"
    "    out float2 v_uv : TEXCOORD0\n"
    ") {\n"
    "    v_uv = u_a.xy + (a_pos.xy * 0.5f + 0.5f) * u_a.zw;\n"
    "    v_pos = float4(a_pos.xyz, 1.0f);\n"
    "}\n";

// Uniform mapping (FP32 FS — trivial fillrate, zero F16 uniform promotion):
//   FS u_a = color  (RGBA tint / fade multiplier)
//   FS u_b = params (forceOpaqueAlpha [0 or 1], 0, 0, 0)
static constexpr char kBlitOverlayFs[] =
    "fixed4 main(\n"
    "    float2 v_uv : TEXCOORD0,\n"
    "    uniform sampler2D u_src : TEXUNIT0,\n"
    "    uniform float4 u_a,\n"
    "    uniform float4 u_b\n"
    ") : COLOR {\n"
    "    float4 c = tex2D(u_src, v_uv);\n"
    "    float3 rgb = c.rgb * u_a.rgb;\n"
    "    float a = lerp(c.a * u_a.a, u_a.a, u_b.x);\n"
    "    return fixed4(saturate(float4(rgb, a)));\n"
    "}\n";

static const char* const kBlitOverlayVsUniforms[] = {"u_a"};
static const char* const kBlitOverlayFsUniforms[] = {"u_a", "u_b"};

// ============================================================================
// 4. 4x4 Color-Conversion Matrix EFB Copy Shader (Shadow Maps / GX CopyTex)
// ============================================================================
// Uniform mapping (exact DrawUtilQuad layout, FP32 FS):
//   VS u_a = rect (u0, v0, du, dv)
//   FS u_a..u_d = CopyTexCmd::mat rows 0..3
//   FS u_e      = CopyTexCmd::add bias
static constexpr char kEfbCopyMatrixFs[] =
    "fixed4 main(\n"
    "    float2 v_uv : TEXCOORD0,\n"
    "    uniform sampler2D u_src : TEXUNIT0,\n"
    "    uniform float4 u_a,\n"
    "    uniform float4 u_b,\n"
    "    uniform float4 u_c,\n"
    "    uniform float4 u_d,\n"
    "    uniform float4 u_e\n"
    ") : COLOR {\n"
    "    float4 c = tex2D(u_src, v_uv);\n"
    "    float4 o = float4(\n"
    "        dot(u_a, c),\n"
    "        dot(u_b, c),\n"
    "        dot(u_c, c),\n"
    "        dot(u_d, c)\n"
    "    ) + u_e;\n"
    "    return fixed4(saturate(o));\n"
    "}\n";

static const char* const kEfbCopyMatrixVsUniforms[] = {"u_a"};
static const char* const kEfbCopyMatrixFsUniforms[] = {"u_a", "u_b", "u_c", "u_d", "u_e"};

// ============================================================================
// 5. Solid Color Fill Shader (Pillarbox Bars / EFB Clears)
// ============================================================================
// Uniform mapping (exact DrawUtilQuad layout, FP32 FS):
//   FS u_a = RGBA fill colour
// Note: Depth clears place nz = 2.0f * depth - 1.0f in a_pos.z (for viewport
// zOffset = 0.5f, zScale = 0.5f).
static constexpr char kSolidColorVs[] =
    "void main(\n"
    "    float4 a_pos,\n"
    "    out float4 v_pos : POSITION\n"
    ") {\n"
    "    v_pos = float4(a_pos.xyz, 1.0f);\n"
    "}\n";

static constexpr char kSolidColorFs[] =
    "fixed4 main(\n"
    "    uniform float4 u_a\n"
    ") : COLOR {\n"
    "    return fixed4(saturate(u_a));\n"
    "}\n";

static const char* const kSolidColorFsUniforms[] = {"u_a"};

// ============================================================================
// 6. Edge Smoothing at the screen's own size (Anti-Aliasing Off, 960x544 1:1)
// ============================================================================
// What EdgeAaCas does for the picture, with far less work. EdgeAaCas costs 8.8 to 9.2 ms on the console at 960x544: all five of its first reads are
// dependent (each coordinate is clamped in the fragment program), and 15 to 33 % of a Melee picture's pixels count as edges at strength 6, in every corner
// of it, so nearly every group of pixels runs the long side of the branch with its four further dependent reads.
// Here every read is at a coordinate the vertex program made (the unit reads it before the fragment program starts), nothing branches, and there are about
// twelve instructions: the pixel moves towards the mean of four reads half a texel away along the axes (through the bilinear filter: half the pixel, half
// its four neighbours) where those differ. By the costs measured in the Galaxy port (0.9 ms for a full-screen blit, 0.15 ms an instruction) that is about
// 3 ms; it has not been measured in Melee yet. It is closer to a 4x supersampled picture than EdgeAaCas (Battlefield 1.5 dB, Peach's Castle 0.4 dB), and
// thin lines and the damage numbers stay cleaner.
// Only for a whole texture with no sharpening and no debanding (the sampler's own clamp is the limit); EdgeAaCas is there for the rest, and when this
// one does not compile. Uniforms:
//   VS u_a = rect (u0, v0, du, dv)
//   VS u_b = size (texW, texH, invW, invH)
//   FS u_a = (luma weights / ramp, -threshold / ramp)
// REQUIRES SCE_GXM_TEXTURE_FILTER_LINEAR on u_src.
static constexpr char kEdgeSmoothVs[] =
    "void main(\n"
    "    float4 a_pos,\n"
    "    uniform float4 u_a,\n"
    "    uniform float4 u_b,\n"
    "    out float4 v_pos : POSITION,\n"
    "    out float2 v_uv : TEXCOORD0,\n"
    "    out float2 v_tex1 : TEXCOORD1,\n"
    "    out float2 v_tex2 : TEXCOORD2,\n"
    "    out float2 v_tex3 : TEXCOORD3,\n"
    "    out float2 v_tex4 : TEXCOORD4\n"
    ") {\n"
    "    float2 uv = u_a.xy + (a_pos.xy * 0.5f + 0.5f) * u_a.zw;\n"
    "    float2 h = u_b.zw * 0.5f;\n"
    "    v_uv = uv;\n"
    "    v_tex1 = uv - float2(h.x, 0.0f);\n"
    "    v_tex2 = uv + float2(h.x, 0.0f);\n"
    "    v_tex3 = uv - float2(0.0f, h.y);\n"
    "    v_tex4 = uv + float2(0.0f, h.y);\n"
    "    v_pos = float4(a_pos.xy, 0.0f, 1.0f);\n"
    "}\n";

static constexpr char kEdgeSmoothFs[] =
    "fixed4 main(\n"
    "    float2 v_uv : TEXCOORD0,\n"
    "    float2 v_tex1 : TEXCOORD1,\n"
    "    float2 v_tex2 : TEXCOORD2,\n"
    "    float2 v_tex3 : TEXCOORD3,\n"
    "    float2 v_tex4 : TEXCOORD4,\n"
    "    uniform sampler2D u_src : TEXUNIT0,\n"
    "    uniform float4 u_a\n"
    ") : COLOR {\n"
    "    half3 c = half3(tex2D(u_src, v_uv).rgb);\n"
    "    half3 l = half3(tex2D(u_src, v_tex1).rgb);\n"
    "    half3 r = half3(tex2D(u_src, v_tex2).rgb);\n"
    "    half3 u = half3(tex2D(u_src, v_tex3).rgb);\n"
    "    half3 d = half3(tex2D(u_src, v_tex4).rgb);\n"
    "    half3 e = abs(l - r) + abs(u - d);\n"
    "    half w = saturate(dot(e, half3(u_a.xyz)) + half(u_a.w));\n"
    "    half3 o = c + ((l + r + u + d) * 0.25h - c) * w;\n"
    "    return fixed4(o, 1.0h);\n"
    "}\n";

static const char* const kEdgeSmoothVsUniforms[] = {"u_a", "u_b"};
static const char* const kEdgeSmoothFsUniforms[] = {"u_a"};

static const PostFxShaderDesc kDescs[static_cast<uint32_t>(PostFxId::Count)] = {
    {
        PostFxId::EdgeAaCas,
        "ml12.postfx.edge_aa_cas",
        "ml12.postfx.edge_aa_cas.vs",
        "ml12.postfx.edge_aa_cas.fs",
        kEdgeAaCasVs,
        static_cast<uint32_t>(sizeof(kEdgeAaCasVs) - 1u),
        kEdgeAaCasFs,
        static_cast<uint32_t>(sizeof(kEdgeAaCasFs) - 1u),
        kEdgeAaCasVsUniforms,
        static_cast<uint32_t>(sizeof(kEdgeAaCasVsUniforms) / sizeof(kEdgeAaCasVsUniforms[0])),
        kEdgeAaCasFsUniforms,
        static_cast<uint32_t>(sizeof(kEdgeAaCasFsUniforms) / sizeof(kEdgeAaCasFsUniforms[0])),
        kPostFxSamplerName,
        kPostFxSamplerUnit,
        false,
        true,
        true,
    },
    {
        PostFxId::CasSharpen,
        "ml12.postfx.cas_sharpen",
        "ml12.postfx.cas_sharpen.vs",
        "ml12.postfx.cas_sharpen.fs",
        kCasSharpenVs,
        static_cast<uint32_t>(sizeof(kCasSharpenVs) - 1u),
        kCasSharpenFs,
        static_cast<uint32_t>(sizeof(kCasSharpenFs) - 1u),
        kCasSharpenVsUniforms,
        static_cast<uint32_t>(sizeof(kCasSharpenVsUniforms) / sizeof(kCasSharpenVsUniforms[0])),
        kCasSharpenFsUniforms,
        static_cast<uint32_t>(sizeof(kCasSharpenFsUniforms) / sizeof(kCasSharpenFsUniforms[0])),
        kPostFxSamplerName,
        kPostFxSamplerUnit,
        false,
        true,
        false,
    },
    {
        PostFxId::BlitOverlay,
        "ml12.postfx.blit_overlay",
        "ml12.postfx.blit_overlay.vs",
        "ml12.postfx.blit_overlay.fs",
        kUvRectVs,
        static_cast<uint32_t>(sizeof(kUvRectVs) - 1u),
        kBlitOverlayFs,
        static_cast<uint32_t>(sizeof(kBlitOverlayFs) - 1u),
        kBlitOverlayVsUniforms,
        static_cast<uint32_t>(sizeof(kBlitOverlayVsUniforms) / sizeof(kBlitOverlayVsUniforms[0])),
        kBlitOverlayFsUniforms,
        static_cast<uint32_t>(sizeof(kBlitOverlayFsUniforms) / sizeof(kBlitOverlayFsUniforms[0])),
        kPostFxSamplerName,
        kPostFxSamplerUnit,
        false,
        false,
        false,
    },
    {
        PostFxId::EfbCopyMatrix,
        "ml12.postfx.efb_copy_matrix",
        "ml12.postfx.efb_copy_matrix.vs",
        "ml12.postfx.efb_copy_matrix.fs",
        kUvRectVs,
        static_cast<uint32_t>(sizeof(kUvRectVs) - 1u),
        kEfbCopyMatrixFs,
        static_cast<uint32_t>(sizeof(kEfbCopyMatrixFs) - 1u),
        kEfbCopyMatrixVsUniforms,
        static_cast<uint32_t>(sizeof(kEfbCopyMatrixVsUniforms) / sizeof(kEfbCopyMatrixVsUniforms[0])),
        kEfbCopyMatrixFsUniforms,
        static_cast<uint32_t>(sizeof(kEfbCopyMatrixFsUniforms) / sizeof(kEfbCopyMatrixFsUniforms[0])),
        kPostFxSamplerName,
        kPostFxSamplerUnit,
        false,
        false,
        false,
    },
    {
        PostFxId::SolidColor,
        "ml12.postfx.solid_color",
        "ml12.postfx.solid_color.vs",
        "ml12.postfx.solid_color.fs",
        kSolidColorVs,
        static_cast<uint32_t>(sizeof(kSolidColorVs) - 1u),
        kSolidColorFs,
        static_cast<uint32_t>(sizeof(kSolidColorFs) - 1u),
        nullptr,
        0u,
        kSolidColorFsUniforms,
        static_cast<uint32_t>(sizeof(kSolidColorFsUniforms) / sizeof(kSolidColorFsUniforms[0])),
        nullptr,
        0u,
        false,
        false,
        false,
    },
    {
        PostFxId::EdgeSmooth,
        "ml14.postfx.edge_smooth",
        "ml14.postfx.edge_smooth.vs",
        "ml14.postfx.edge_smooth.fs",
        kEdgeSmoothVs,
        static_cast<uint32_t>(sizeof(kEdgeSmoothVs) - 1u),
        kEdgeSmoothFs,
        static_cast<uint32_t>(sizeof(kEdgeSmoothFs) - 1u),
        kEdgeSmoothVsUniforms,
        static_cast<uint32_t>(sizeof(kEdgeSmoothVsUniforms) / sizeof(kEdgeSmoothVsUniforms[0])),
        kEdgeSmoothFsUniforms,
        static_cast<uint32_t>(sizeof(kEdgeSmoothFsUniforms) / sizeof(kEdgeSmoothFsUniforms[0])),
        kPostFxSamplerName,
        kPostFxSamplerUnit,
        false,
        true,
        true,
    },
};

} // namespace

const PostFxShaderDesc* GetPostFxDesc(PostFxId id) noexcept {
    const uint32_t idx = static_cast<uint32_t>(id);
    if (idx >= static_cast<uint32_t>(PostFxId::Count)) {
        return nullptr;
    }
    return &kDescs[idx];
}

uint32_t GetPostFxCount() noexcept {
    return static_cast<uint32_t>(PostFxId::Count);
}

void ComputePostFxUvRect(int srcX, int srcY, int srcW, int srcH,
                         int texW, int texH, bool flipY,
                         float outRect[4], float outLim[4]) noexcept {
    const float tw = texW > 0 ? static_cast<float>(texW) : 1.0f;
    const float th = texH > 0 ? static_cast<float>(texH) : 1.0f;
    const float u0 = static_cast<float>(srcX) / tw;
    const float du = static_cast<float>(srcW) / tw;
    const float v0 = static_cast<float>(srcY) / th;
    const float dv = static_cast<float>(srcH) / th;

    if (outRect) {
        outRect[0] = u0;
        outRect[1] = flipY ? (v0 + dv) : v0;
        outRect[2] = du;
        outRect[3] = flipY ? -dv : dv;
    }
    if (outLim) {
        const float minU = (static_cast<float>(srcX) + 0.5f) / tw;
        const float minV = (static_cast<float>(srcY) + 0.5f) / th;
        const float maxU = (static_cast<float>(srcX + srcW) - 0.5f) / tw;
        const float maxV = (static_cast<float>(srcY + srcH) - 0.5f) / th;
        outLim[0] = std::min(minU, maxU);
        outLim[1] = std::min(minV, maxV);
        outLim[2] = std::max(minU, maxU);
        outLim[3] = std::max(minV, maxV);
    }
}

void ComputeDisplayRect(int dispW, int dispH, bool wide,
                        int outDispRect[4]) noexcept {
    if (!outDispRect) {
        return;
    }
    if (wide || dispW <= 0 || dispH <= 0) {
        outDispRect[0] = 0;
        outDispRect[1] = 0;
        outDispRect[2] = dispW;
        outDispRect[3] = dispH;
        return;
    }
    // Melee HD 1.1 exact 73:60 pillarbox (662x544 centered at x=149 on 960x544).
    const int picW = std::min(dispW, (dispH * 73 + 30) / 60);
    const int picX = (dispW - picW) / 2;
    outDispRect[0] = picX;
    outDispRect[1] = 0;
    outDispRect[2] = picW;
    outDispRect[3] = dispH;
}

float ComputeAutoCasSharpness(int srcW, int srcH, int dstW, int dstH) noexcept {
    if (srcW <= 0 || srcH <= 0 || dstW <= 0 || dstH <= 0) {
        return 0.0f;
    }
    const float sx = static_cast<float>(dstW) / static_cast<float>(srcW);
    const float sy = static_cast<float>(dstH) / static_cast<float>(srcH);
    const float m = std::max(sx, sy);
    if (m <= 1.005f) {
        return 0.0f;
    }
    return std::clamp(0.35f + (m - 1.0f) * 1.45f, 0.0f, 0.85f);
}

float ComputeEdgeAaThreshold(int strength_1_to_10) noexcept {
    static constexpr uint16_t kPerMille[10] = {
        250u, 220u, 190u, 160u, 140u, 125u, 110u, 95u, 80u, 65u
    };
    const int clamped = std::clamp(strength_1_to_10, 1, 10);
    return static_cast<float>(kPerMille[clamped - 1]) / 1000.0f;
}

void PackEdgeAaCasUniforms(int srcX, int srcY, int srcW, int srcH,
                           int texW, int texH, bool flipY,
                           float sharpness,
                           float edgeThreshold,
                           float edgeThresholdMin,
                           float edgeSpanSharpness,
                           bool deband,
                           bool debugTint,
                           EdgeAaCasUniforms& out) noexcept {
    ComputePostFxUvRect(srcX, srcY, srcW, srcH, texW, texH, flipY, out.vs_u_a, out.fs_u_b);
    const float tw = texW > 0 ? static_cast<float>(texW) : 1.0f;
    const float th = texH > 0 ? static_cast<float>(texH) : 1.0f;
    out.vs_u_b[0] = tw;
    out.vs_u_b[1] = th;
    out.vs_u_b[2] = 1.0f / tw;
    out.vs_u_b[3] = 1.0f / th;
    std::memcpy(out.fs_u_a, out.vs_u_b, sizeof(out.fs_u_a));
    out.fs_u_c[0] = std::clamp(edgeThresholdMin, 0.0f, 1.0f);
    out.fs_u_c[1] = std::clamp(edgeThreshold, 0.0f, 1.0f);
    out.fs_u_c[2] = std::clamp(sharpness, 0.0f, 1.5f);
    out.fs_u_c[3] = debugTint ? 1.0f : 0.0f;
    out.fs_u_d[0] = std::clamp(edgeSpanSharpness, 1.0f, 16.0f);
    out.fs_u_d[1] = deband ? (1.0f / 255.0f) : 0.0f;
    out.fs_u_d[2] = 0.0f;
    out.fs_u_d[3] = 0.0f;
}

void PackEdgeSmoothUniforms(int texW, int texH, float edgeThreshold, EdgeSmoothUniforms& out) noexcept {
    ComputePostFxUvRect(0, 0, texW, texH, texW, texH, false, out.vs_u_a, nullptr);
    const float tw = texW > 0 ? static_cast<float>(texW) : 1.0f;
    const float th = texH > 0 ? static_cast<float>(texH) : 1.0f;
    out.vs_u_b[0] = tw;
    out.vs_u_b[1] = th;
    out.vs_u_b[2] = 1.0f / tw;
    out.vs_u_b[3] = 1.0f / th;
    // (0.32: about as many pixels change as with EdgeAaCas at the same slider position; full strength 0.05 above the threshold)
    constexpr float kRamp = 0.05f;
    out.fs_u_a[0] = 0.299f / kRamp;
    out.fs_u_a[1] = 0.587f / kRamp;
    out.fs_u_a[2] = 0.114f / kRamp;
    out.fs_u_a[3] = -0.32f * std::clamp(edgeThreshold, 0.0f, 1.0f) / kRamp;
}

void PackCasSharpenUniforms(int srcX, int srcY, int srcW, int srcH,
                            int texW, int texH, bool flipY,
                            float sharpness,
                            bool deband,
                            CasSharpenUniforms& out) noexcept {
    ComputePostFxUvRect(srcX, srcY, srcW, srcH, texW, texH, flipY, out.vs_u_a, out.fs_u_a);
    const float tw = texW > 0 ? static_cast<float>(texW) : 1.0f;
    const float th = texH > 0 ? static_cast<float>(texH) : 1.0f;
    out.vs_u_b[0] = tw;
    out.vs_u_b[1] = th;
    out.vs_u_b[2] = 1.0f / tw;
    out.vs_u_b[3] = 1.0f / th;
    out.fs_u_b[0] = std::clamp(sharpness, 0.0f, 1.5f);
    out.fs_u_b[1] = deband ? (1.0f / 255.0f) : 0.0f;
    out.fs_u_b[2] = 0.0f;
    out.fs_u_b[3] = 0.0f;
}

void PackBlitOverlayUniforms(int srcX, int srcY, int srcW, int srcH,
                             int texW, int texH, bool flipY,
                             const float rgbaTint[4],
                             bool forceOpaqueAlpha,
                             BlitOverlayUniforms& out) noexcept {
    ComputePostFxUvRect(srcX, srcY, srcW, srcH, texW, texH, flipY, out.vs_u_a, nullptr);
    if (rgbaTint) {
        std::memcpy(out.fs_u_a, rgbaTint, sizeof(out.fs_u_a));
    } else {
        out.fs_u_a[0] = 1.0f;
        out.fs_u_a[1] = 1.0f;
        out.fs_u_a[2] = 1.0f;
        out.fs_u_a[3] = 1.0f;
    }
    out.fs_u_b[0] = forceOpaqueAlpha ? 1.0f : 0.0f;
    out.fs_u_b[1] = 0.0f;
    out.fs_u_b[2] = 0.0f;
    out.fs_u_b[3] = 0.0f;
}

void PackEfbCopyMatrixUniforms(int srcX, int srcY, int srcW, int srcH,
                               int texW, int texH, bool flipY,
                               const float mat[4][4],
                               const float add[4],
                               EfbCopyMatrixUniforms& out) noexcept {
    ComputePostFxUvRect(srcX, srcY, srcW, srcH, texW, texH, flipY, out.vs_u_a, nullptr);
    if (mat) {
        std::memcpy(out.fs_u_a, mat[0], sizeof(out.fs_u_a));
        std::memcpy(out.fs_u_b, mat[1], sizeof(out.fs_u_b));
        std::memcpy(out.fs_u_c, mat[2], sizeof(out.fs_u_c));
        std::memcpy(out.fs_u_d, mat[3], sizeof(out.fs_u_d));
    } else {
        static constexpr float kId[4][4] = {
            {1.0f, 0.0f, 0.0f, 0.0f},
            {0.0f, 1.0f, 0.0f, 0.0f},
            {0.0f, 0.0f, 1.0f, 0.0f},
            {0.0f, 0.0f, 0.0f, 1.0f},
        };
        std::memcpy(out.fs_u_a, kId[0], sizeof(out.fs_u_a));
        std::memcpy(out.fs_u_b, kId[1], sizeof(out.fs_u_b));
        std::memcpy(out.fs_u_c, kId[2], sizeof(out.fs_u_c));
        std::memcpy(out.fs_u_d, kId[3], sizeof(out.fs_u_d));
    }
    if (add) {
        std::memcpy(out.fs_u_e, add, sizeof(out.fs_u_e));
    } else {
        out.fs_u_e[0] = 0.0f;
        out.fs_u_e[1] = 0.0f;
        out.fs_u_e[2] = 0.0f;
        out.fs_u_e[3] = 0.0f;
    }
}

void PackSolidColorUniforms(float r, float g, float b, float a,
                            SolidColorUniforms& out) noexcept {
    out.fs_u_a[0] = r;
    out.fs_u_a[1] = g;
    out.fs_u_a[2] = b;
    out.fs_u_a[3] = a;
}

} // namespace gxm
} // namespace melee
