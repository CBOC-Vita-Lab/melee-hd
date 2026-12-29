# Melee HD 1.2 — EFB & Depth Copy (`GXCopyTex` / `GXCopyDisp`) Audit for Direct GXM

This audit inventories **every** `GXCopyTex`, `GXSetTexCopySrc`, `GXSetTexCopyDst`, `GXCopyDisp`, and Z-texture (`GX_TF_Z*` / `GX_CTF_Z*` / `GXSetZTexture`) call site in Super Smash Bros. Melee (`src/melee/` and `src/sysdolphin/`) to define exact `libSceGxm` requirements for 100% visual accuracy in Melee HD 1.2.

---

## Executive Verdict: Depth Copies & Z-Textures on GXM

**Direct GXM in Melee HD 1.2 does NOT require EFB depth-to-texture readback or depth-buffer texture sampling for 100% visual accuracy.**

Only **two** Z-format (`GX_TF_Z24X8` / `0x16`) `GXCopyTex` call sites exist in the entire Melee codebase:
1. **1P VS Team Intro Splash (`src/melee/gm/gm_1832.c:626, 920`)**: **Compiled out under `#ifdef TARGET_PC`** (defined on Vita HD). Replaced by `gmIntro_TeamDraw()` (`gm_1832.c:777`), which re-renders the 3D fighter models directly into 10 shifted viewports with zero `GXCopyTex` or `GX_TF_Z24X8` calls.
2. **Classic / Adventure / All-Star Game Over Trophy Fall (`src/melee/gm/gmregtyfall.c:262, 330, 367`)**: Copies `490×480` at `(60, 0)` with format `0x16` (`GX_TF_Z24X8`) and **`clear = 1`**. Crucially, the resulting depth texture `gm_804808F8.x0[i][1]` is **never bound or sampled** (`fn_801A6664` line 126 passes `use_secondary = 0` to `HSD_SObjLib_803A477C`). The call exists strictly to trigger GX's attached EFB color+depth clear after the preceding `RGB5A3` copy (`clear = 0`).

### `GXSetZTexture` Call Sites (Not EFB Depth Copies)
- **`src/sysdolphin/baselib/sobjlib.c:317, 542`**: Calls `GXSetZTexture(GX_ZT_REPLACE, GX_TF_Z24X8, pc_sobj_ztex_bias())` (and disables it at line 542) **only** when `sobj->x40 & 4` (`use_secondary != 0` in `HSD_SObjLib_803A477C`). In Melee, `use_secondary = 1` was used exclusively by `gm_1832.c` (`#ifndef TARGET_PC`), so this path is unreachable on Vita HD.
- **`src/sysdolphin/baselib/displayfunc.c:643–701` (`HSD_CObjEraseScreen`)**: Binds a static 4×4 CPU `0xFF` `GX_TF_Z8` texture with `GXSetZTexture(GX_ZT_REPLACE, GX_TF_Z8, 0)` to draw a depth-clearing quad (`GX_ALWAYS` + depth write). This is a standard draw call, **not** a `GXCopyTex`.

> **Mandatory GXM Contract (`gxm_efb.cpp::CopyTex`)**: When `c.depth == true`, skipping the depth pixel copy is 100% visually exact in Melee **provided `ScheduleClear(c.clear, c.src, ...)` is still executed** (matching MP4's `gxm_efb.cpp:583, 619–621`). Because `gm_804808F8.x0[i][1]` has no texture readers, `vgx`'s dead-copy pass also marks `c.skip = true`.

---

## Complete `GXCopyTex` Call-Site Inventory

All EFB-to-texture copies in Melee funnel through **4** low-level `GXCopyTex` wrappers:
- `src/sysdolphin/baselib/tobj.c:1969` (`HSD_ImageDescCopyFromEFB`, wrapped by `lb_800122C8` and `pc_widescreen_copy_efb`)
- `src/sysdolphin/baselib/shadow.c:115, 370` (`HSD_ShadowInit` / `HSD_ShadowEndRender`)
- `src/melee/gr/grpstadium.c:1378–1382` (Pokémon Stadium half-res Jumbotron fast path)
- `src/melee/lb/lbrefract.c:553–556` (Cloaking Device / refraction capture)

| # | Feature / Scene | Source Location | EFB Source Rect `(x,y,w,h)` | Dest Size | GX Format | Clear | Box Filter (`mipmap`) | Copy Type & Matrix | GXM Requirement |
|---|---|---|---|---|---|---|---|---|---|
| 1 | **Fighter / Object Shadow Maps** | `src/sysdolphin/baselib/shadow.c:115,370`<br>(via `src/melee/lb/lbshadow.c:726`) | `(0, 0, 256, 256)` *(or custom size)* | `256×256` | `0x20` (`GX_CTF_R4`, sampled as `I4`) | `GX_TRUE` | `0` | **Color** — Non-identity `RRRR` (`mat` col 0 = 1) | **4×4 Matrix copy shader** (`ml_gxm_postfx.h::EfbCopyMatrix`). Ideal for MP4 `ForwardCopy` + `FlatDepth` (saves depth store+load per shadow). |
| 2 | **Fountain of Dreams Reflection** | `src/melee/gr/grizumi.c:751, 838` | `(0, 0, 80, 60)` | `80×60` | `0x04` (`GX_TF_RGB565`) | `1` | `0` | **Color** — `RGB1` (`mat=diag(1,1,1,0)`, `add=(0,0,0,1)`) | 4×4 Matrix copy shader (forces `a=1.0`); `clear=1` clears `(0,0,80,60)`. Scaled to render-target ratio (`CopyFullRes`) keeps reflection crisp. |
| 3 | **Cloaking Device / Refraction** *(Kongo Jungle / items)* | `src/melee/lb/lbrefract.c:553–556` | `(0, 0, 640, 480)` | `320×240` *(or `640×480`)* | `0x04` (`GX_TF_RGB565`) | `0` | `1` *(when `320×240`)* | **Color** — `RGB1` (`a=1.0`) | Bilinear filter (`SCE_GXM_TEXTURE_FILTER_LINEAR`) for 2×2 box downsample; EFB scene split (cannot swap since `clear=0` and main scene continues). |
| 4 | **Pokémon Stadium Jumbotron Text** | `src/melee/gr/grpstadium.c:1261, 1342` | `(0, 0, 250, 160)` | `250×160` | `0x04` (`GX_TF_RGB565`) | `1` | `0` | **Color** — `RGB1` (`a=1.0`) | 4×4 Matrix copy shader; corner copy + `clear=1` eligible for `ForwardCopy`. |
| 5 | **Pokémon Stadium Jumbotron Feed** | `src/melee/gr/grpstadium.c:1289, 1357–1392` | Half-res (`desc.width == 320`): `(src_x, 36, src_w, 408)` where widescreen computes `dst_w = (((right-left+0.5)/2)+2)&~3`, `src_w = dst_w*2`, `src_x = ((640-src_w)/2)&~1`.<br>Full-res (`640×406`): `pc_widescreen_copy_efb(..., 0, 36, 320.0f, 0)`. | `dst_w×204` (`≤320×204`) or `640×406` | `0x04` (`GX_TF_RGB565`) | `0` | `GX_TRUE` *(at half-res)* | **Color** — `RGB1` (`a=1.0`) | Bilinear filter for half-size box filter; arbitrary UV crop (`u_a` rect) required for widescreen `src_x`/`src_w` contraction. |
| 6 | **Pokémon Stadium Jumbotron Sub-Window** | `src/melee/gr/grpstadium.c:1303, 1417–1420` | `(x1A, x1C, 124, 80)` *(widescreen-contracted around `x=320`)* | `124×80` | `0x04` (`GX_TF_RGB565`) | `0` | `0` | **Color** — `RGB1` (`a=1.0`) | Arbitrary UV crop (`u_a` rect) + 4×4 Matrix copy shader. |
| 7 | **Off-Screen Fighter Magnifying Glass** | `src/melee/if/ifmagnify.c:512, 550–569` | `(0, 0, w, h)` *(from `IfAll.dat`, typically `64×64`)* | `w×h` | `RGB565` / `RGB5A3` | `true` | `0` | **Color** — `RGB1` or Identity | Up to 4 copies/frame (1 per off-screen fighter). Corner copy + `clear=true` benefits from `ForwardCopy` / `FlatDepth`. |
| 8 | **VS / 1P Results Fighter Portraits** | `src/melee/gm/gm_1798.c:129, 137, 187, 216, 587, 629` | Center-cropped player rects & `(270, 124, 100, 152)` | `w×h` & `100×152` | `0x05` (`GX_TF_RGB5A3`) | `0` (portraits)<br>`1` (`shared_img`) | `0` | **Color** — Identity *(or `a=1` if EFB has no alpha)* | Passthrough or Matrix copy shader; `shared_img` (`clear=1`) wipes sub-rect. Consecutive portraits eligible for `CopyBatch` if un-cleared. |
| 9 | **1P Stage Clear Photo / Motion-Blur / Sepia** | `src/melee/gm/gmregclear.c:638, 1109`<br>(rendered via `src/melee/lb/lbspdisplay.c:560–645`) | `(0, 0, 640, 480)` | `640×480` | `0x05` (`GX_TF_RGB5A3`) | `1` | `0` | **Color** — Identity *(when EFB has alpha)* | Whole-EFB 1:1 copy with `clear=1` — **eligible for zero-copy EFB buffer swap (`TexSwapTarget`)!** |
| 10 | **Camera Mode Snapshot** | `src/melee/cm/cmsnap.c:40, 59`<br>(consumed by `gmcamera.c:293` → `lbsnap.c:349`) | `(0, 0, 640, 480)` | `640×480` | `0x04` (`GX_TF_RGB565`) | `0` | `0` | **Color (CPU Readback)** — `RGB1` | **Only CPU-read EFB copy in Melee.** `cmsnap.c` waits **4 frames** (`Unk1→Unk2→Unk3→Unk4→Unk5`) before `cmSnap_80031618()` hands the buffer to `lbSnap_8001DC0C` for CPU JPEG/thumbnail encoding. **Note**: `port_gx_cpu_copy` is currently **unwired** in `cmsnap.c`; it must be tagged before `lb_800122C8` at `cmsnap.c:40` to activate GXM `CpuRbEndScene`/`CpuRbFlush` (`RGB565` encode) if Camera Mode saving is enabled. |
| 11a | **1P Game Over Trophy Fall — Background Copy** | `src/melee/gm/gmregtyfall.c:241, 423` (`fn_801A6A48`) | `(60, 0, 490, 480)` | `490×480` | `0x05` (`GX_TF_RGB5A3`) | `0` | `0` | **Color** — Identity *(or `a=1`)* | `gm_804809D0[slot]` background/fade capture (`clear=0, sync=1`). Standard color copy. |
| 11b | **1P Game Over Trophy Fall — Fighter Color + Depth Clear** | `src/melee/gm/gmregtyfall.c:260, 262, 329–330` (`fn_801A6ACC`) | `(60, 0, 490, 480)` | `490×480` | `0x05` (`RGB5A3`) + **`0x16` (`GX_TF_Z24X8`)** | `0` (color)<br>**`1` (depth)** | `0` | Color + **Depth (clear-only, unread)** | Line 260 copies color (`gm_804808F8[slot][0]`, `clear=0`); line 262 copies `GX_TF_Z24X8` (`gm_804808F8[slot][1]`, `clear=1`, never sampled). Skip depth pixel readback (`c.depth == true`) but **MUST execute `ScheduleClear`** over `(60, 0, 490, 480)`. |
| 12 | **1P VS Team Intro Splash** *(GC retail only)* | `src/melee/gm/gm_1832.c:625–626, 917–920` | `(130, 0, 380, 400)` | `380×400` | `RGB5A3` + `GX_TF_Z24X8` | `0` / `1` | `0` | **Compiled out on Vita HD** (`#ifdef TARGET_PC`) | Replaced by direct multi-viewport 3D draw (`gmIntro_TeamDraw`). Zero runtime GXM impact. |

---

## `GXCopyDisp` (Main Display Present)

- **Call Sites (`src/sysdolphin/baselib/video.c:238, 246, 257, 260`)**: All 4 branches submit `GXCopyDisp(buf, GX_TRUE)` (`clear = GX_TRUE` — wipes EFB color + depth for the next picture).
- **Host Hook & Picture Tagging (`platforms/vita-hd/src/vgx_host_vita_hd.cpp:281–297`)**: Tags each display copy with `kTagWide` (16:9 full `960×544` vs 73:60 centered `662×544` pillarbox), `kTagOverlay` / `kTagFull` / `kTagBlack` (THP / opening movie overlay), and `kTagHold` (prewarm frame, never shown).
- **Direct GXM Present Path**:
  - When `kTagWide`, `960×544` native, no post-FX/overlay, and `clear.color`: eligible for zero-copy direct display swap (`DisplayPresentEfbDirect`).
  - Otherwise: ends the EFB scene and renders a single display pass using `ml_gxm_postfx.h` (`EdgeAaCas`, `CasSharpen`, or `BlitOverlay` + `SolidColor` pillarbox bars), then schedules the display copy's `GX_TRUE` EFB clear for the next frame.

---

## Summary of GXM Backend Requirements

1. **No EFB Depth Texture Support Required**: Melee HD never samples a copied EFB depth texture at runtime (`gm_1832.c` is replaced under `TARGET_PC`; `gmregtyfall.c:262` is clear-only; `sobjlib.c:317` is unreachable). Keeping MP4's `c.depth` no-op-copy + `ScheduleClear` path is 100% visually exact and preserves full SGX543 TBDR depth-store elision (`DepthStoreNeeded` / `FlatDepth` / `ForwardCopy`).
2. **4×4 Color-Conversion Matrix Copy Shader Required**: Essential for `GX_CTF_R4` (`0x20`) ground shadows (`RRRR` swizzle) and `GX_TF_RGB565` (`0x04`) forced-alpha (`RGB1`) copies (`ml_gxm_postfx.h::EfbCopyMatrix`, uniforms `u_a..u_e`). Pure identity copies (`RGB5A3` with EFB alpha) can fast-path to passthrough blit or zero-copy EFB buffer swap (`TexSwapTarget`).
3. **Bilinear Box Downsample + Arbitrary Sub-Rect `u_a`**: Required for Cloaking Device (`320×240`) and Pokémon Stadium Jumbotron (`dst_w×204`, widescreen crop).
4. **Single CPU Readback Site**: Only Camera Mode Snapshot (`cmsnap.c`, 4-frame delayed read) reads copied EFB pixels on the CPU; wiring `port_gx_cpu_copy` at `cmsnap.c:40` enables GXM `CpuRbEndScene`/`CpuRbFlush` with zero overhead during normal gameplay.
