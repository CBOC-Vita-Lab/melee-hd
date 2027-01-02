// GXV_FE_FAST: what vgx_hsdnative.cpp and vgx_draw.cpp share (vgx_fe_fast.inc has the story).
#pragma once
#include "vgx_cmd.h"
#include <cstddef>
#include <cstdint>

namespace vgx::fefast {

constexpr uint32_t kMaxTex = 4;

// A native draw as its last run through the ordinary path left it: everything about its record that does not change from picture to picture, and what has
// to be the same for that to be true. 160 bytes (5 cache lines), of which a draw with one texture reads the first 4; the pool is in drawing order.
struct Draw {
    // --- which draw
    uint32_t mobj, pobj;
    uint32_t word;       // the packet's cull, matrix mode, matrix count and flags
    uint16_t next;       // the draw that came after it the last time
    uint16_t var;        // the material's variant
    // --- what it stands on
    uint32_t mobjGen, pobjGen; // the material's and the geometry's state (MobjHot::gen, g_pobjGen)
    uint32_t blocks;           // the values of the material's blocks (MobjHot::blocks)
    uint32_t ctx;              // fog type, light trim, EFB alpha (hsdn_bridge::FastContext)
    uint32_t texGen, texEpoch; // texture cache state and guest write epoch at which its textures were last found current
    uint32_t tevSerial, texmSerial; // contents of its kept blocks (fekeep::Hot::serial)
    uint16_t tevId, texmId;
    // --- the record
    uint16_t vsId, fsId;
    uint32_t layoutMask, vbuf;
    uint32_t vtxOffset, vtxCount, idxOffset, idxCount;
    uint8_t rs[12];      // RenderState up to the scissor
    uint8_t texMask, posRows, nrmRows, flags; // kNeedMv ...
    uint32_t lightMeta;
    // (from here: the textures of the samplers in texMask, in order)
    uint8_t tex[kMaxTex][12];
    uint8_t perVtxPos, spare[11]; // the vertex key's palette class (the HUD's rectangles)
};
enum : uint8_t { kNeedMv = 1, kNeedPal = 2, kNrmTex = 4, kLit = 8, kTexm = 16 };
static_assert(sizeof(Draw) == 160 && offsetof(Draw, tex) == 100, "Draw: five lines, two textures inside the first four");
static_assert(offsetof(RenderState, scX) == sizeof(Draw::rs), "Draw::rs is RenderState up to the scissor");
static_assert(sizeof(TexBind) == 12, "Draw::tex holds TexBinds");

} // namespace vgx::fefast

namespace vgx::hsdn_bridge {
// The state outside a material that chooses its shaders: false when something is on that only the ordinary path knows (a rehearsal, the split, extent
// notes ...). `ctx`: what a kept draw must have been made with.
bool FastContext(uint32_t& ctx, bool efbAlpha);
// The record of a kept draw: `live` gives the scissor and the viewport, `ub` the blocks.
void EmitFastDraw(const fefast::Draw& f, const RenderState& live, const uint32_t ub[UB_COUNT]);
bool HudRectWanted(); // the draws of the moment need NoteHudRect (GXV_EDGE_AA, between the HUD markers)
bool InHud();         // between the HUD markers
bool NativeOutside(const float mn[3], const float mx[3], const float* pos); // (GXV_NATIVECULL) the box mn..mx through the 3x4 matrix pos: nothing of it can be seen
bool NativeOutsideRows(const RowBox* boxes, uint32_t n, const float* pos, uint32_t mats); // the same for n boxes, each through the matrix its row names
void NoteHudRect(const RenderState& rs, uint8_t perVtxPos, uint8_t texMask, const void* rowBoxes, uint32_t nRowBoxes, const float* pos, uint32_t posMats);
int CheckFastDraw(const fefast::Draw& f, const RenderState& live, const uint32_t ub[UB_COUNT]); // (GXV_FE_FAST=2)
uint32_t LiveFogHash();
uint8_t LiveFogBits();
} // namespace vgx::hsdn_bridge
