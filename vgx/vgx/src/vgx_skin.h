// vgx_skin.h: GPU skinning of the game's envelope (multi-bone) draws (Melee HD; src/sysdolphin/baselib/skin_gpu.h is the sending side).
//
// Wire protocol (everything is ordinary GX stream content: XF loads, so the register file, the keys, the front-end split and the replay
// all carry it without a new opcode):
//   XF register 0x1007 (an unused one)    skin mode word of the next draw: 0 off, 1 / 2 / 4 = bones per matrix slot (elided between consecutive skinned PObjs).
//                                         It is part of the vertex key register set (IsKeyXF): BuildVsKey turns a draw with a matrix index per vertex
//                                         (VCD PNMTXIDX) into perVtxPos 4 / 5 / 6 (1 / 2 / 4 bones), always the whole palette.
//   XF 0x0800..0x0AFF                     dedicated 64-entry virtual bone matrix bank (bone b at 0x0800 + 12b, 3x4 floats), no collision with GX_PNMTX / GX_TEXMTX.
//   normal matrix memory 0x400 + 9 * slot the slot table entry of matrix slot `slot` (the vertex's PNMTXIDX is 3 x slot): floats
//                                         [packed 6-bit bone numbers, w0, w1, w2, w3]; 1 / 3 / 5 of them for 1 / 2 / 4 bones.
// PushPaletteSkin compacts the draw's <=21 distinct bones into u_pal[0..62] (remapping bone IDs to 5-bit local indices) and writes the slot table
// into u_pal[64..95] (u_pal[64 + 3 * slot]).
// The vertex shader blends the bones' rows with the weights (matrix blending, the sum the CPU made), transforms the position, and makes the normal with
// the inverse transpose (cofactors, sign of the determinant kept; |det| < 1e-10 falls back to direct rows; the length is normalised afterwards).
//
// Where the front end used the slot matrices (g.xfPos[row] by the vertex's row) it now blends them itself for the bounds (PalRowsFor in vgx_draw.cpp).
// Not skinned this way: draws with per-vertex texture matrices (the game keeps those on the CPU path).
#pragma once
