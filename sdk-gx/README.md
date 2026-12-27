# sdk-gx: retail GameCube GX SDK driving the vgx renderer

A self-contained library (no Melee game code) in which the decompiled Dolphin GX SDK (`sdk/dolphin/src/dolphin/gx`) writes its normal big-endian
command stream into a host staging buffer, and the generic vgx front end/back end (`vgx/vgx/src`) parses and renders it.
Same scheme as Galaxy's Wii port (`__PortGXFifo_*` in `vgx/include/port/gx_fifo.h`), adapted for the GC SDK.

## Build and run (host: x86-64 Linux, Mesa EGL + GLES2)

    cmake -S sdk-gx -B build-gx -G Ninja && ninja -C build-gx
    build-gx/gx_synth_test out.png        # exit 0 = pass (token 0x1235 seen, draw-done callbacks delivered); verified image: sdk-gx/test/out/gx_synth.png
    build-gx/gx_cache_test [hash]         # stale-cache demonstration (see "Cache coherence"); exit 0 = pass
    build-gx/gx_bench [frames] [draws] [full|min] [imm_pct] [le|be]

Options: `-DSDKGX_BACKEND=gl|null` (`null` = vgx_backend_null.cpp, no GL: used by the armhf/qemu cost-counting host build), `-DSDKGX_TESTS=OFF` (library only).
The game-side use of this library (melee host harness, x86-64 GL and armhf null variants) is documented in `host/README.md` ("Variants").
Headless works through EGL surfaceless (llvmpipe here). armhf/Vita was NOT built or run (this container has no armhf libc/EGL); see "Pointer size".

## What the game build links

Libraries (CMake targets): `gxsdk` (SDK gx/*.c with PORT_GX=1 plus `port/gx_fifo_gc.c`), `gxglue` (`port/gx_glue.cpp`), `vgxcore`
(`vgx/vgx/src/*.cpp` except `vgx_backend_null.cpp`, plus `vgx/vgx/host/vgx_host_egl.cpp`; on Vita replace the host file with the Vita GLES host).
Not compiled: `vgx/src/gx/*` (Galaxy orchestrator, RVL FIFO), Galaxy platform/os/port/vita code. `vgx_j3native*.inc`/hot-profile .inc files are
compiled into vgx_state/draw but are inert unless Galaxy env switches are set.
Compile flags: `-DPORT_GX=1`, `-include sdk-gx/port/gx_prelude.h` for SDK C files, includes `sdk-gx/include`, `sdk/dolphin/include`, and `vgx/include` as -idirafter.
The game's own `src/sdk_include/dolphin/gx/GXVert.h` / `GXGeometry.h` must take `patches/game-sdk_include.patch` (stores go through `GX_WGPUT_*`; `GXSETARRAY` also sets array endianness). Not applied to src/.
Public API: `include/gxglue.h`.

## Platform must provide

- Memory: `gxglue_add_region(host, size, track)` for MEM1 (and any bank holding GX data); every SDK pointer goes through `GX_PHYS(p)` (see below).
- OS (see `port/os_shim.c` for a working test version): OSDisableInterrupts/RestoreInterrupts, OSGetTime, OSReport, OSPanic, OSClearContext/OSSetCurrentContext,
  thread queue calls (OSInitThreadQueue/OSSleepThread/OSWakeupThread/OSSuspend/ResumeThread/OSGetCurrentThread), `__OSSetInterruptHandler` (forward to `gxglue_irq_register`),
  `__OSUnmaskInterrupts`, variables `__OSBusClock`/`__OSCoreClock`, VIGetTvFormat, PPC* stubs.
- Draw done / tokens: vgx raises PE interrupts 0x13 (finish) and 0x12 (token) synchronously inside the GXFlush that submits them, calling handlers registered through `gxglue_irq_register`.
  SDK patch: GXSetDrawDone clears the DrawDone flag BEFORE GXFlush (hardware order clears after, which a synchronous emulation would break). GXDrawDone therefore never sleeps on real interrupts.
- Hardware pokes: `__piReg/__cpReg/__peReg/__memReg` point at shadow arrays (no 0xCC00xxxx access). GXFifo.c is replaced by `port/gx_fifo_gc.c` (linked CPU/GP FIFO = staging buffer drained at GXFlush/overflow).
- Frame output: every GXCopyDisp calls vgx FrontPresent; the glue keeps the frame (`gxglue_last_frame`, `gxglue_request_png`). The platform swaps/presents.

## Traps from the plan review, and how they are handled

1. Address masking. Retail SDK packs `(u32)ptr & 0x3FFFFFFF` into 21-bit (addr>>5) register fields. Decision: registered-region table. Each region gets a logical "physical"
   base (<64 MiB, 32-byte aligned) and `GX_PHYS(p)` maps host pointer -> logical address; vgx's resolve hook maps back. Full host addresses (any top bits, 64-bit) never enter registers.
   Patched sites: GXAttr.c GXSetArray; GXFrameBuf.c GXCopyDisp/GXCopyTex dest; GXTexture.c GXInitTexObj/GXInitTexObjData/GXInitTlutObj; GXDisplayList.c GXCallDisplayList. Limits: 256 regions, 64 MiB total logical space.
2. Memory outside MEM1 (static arrays such as lbColl_SphereDisplayList, stack/heap). Either register it, or set `auto_regions=1`: an unknown pointer gets a 1 MiB window (clipped against neighbours) mapped on first use.
   With auto_regions=0 an unmapped pointer is fatal (loud, not silent). Unregistered-for-tracking memory is content-hashed by vgx (correct, slower). vgx tracks at most 16 write-tracked banks (RegisterGuestRam); more regions must use track=0.
   The test uses a static array through auto_regions (green triangle).
3. Cache coherence. vgx trusts write notifications for tracked memory; Melee reloads archives at the same address and rarely calls DCFlushRange/DCStoreRange (11 files, none in pobj.c).
   `gx_cache_test` demonstrates it: tracked mode shows the OLD texture after an in-place rewrite until `gxglue_notify_write(ptr,size)`; `hash_always=1` shows the new one with no hooks (exact, costs hashing per use).
   GXInvalidateTexAll / GXInvalidateVtxCache only write BP/CP commands that vgx ignores: they do NOT invalidate. Hooks the game platform must call `gxglue_notify_write` from: DVD read completion (into the destination),
   heap free/realloc (OSFreeToHeap / HSD free), archive parse and relocation (HSD_ArchiveParse, texture/vertex byte swaps), DCFlushRange/DCStoreRange/DCInvalidateRange, any CPU build of arrays/textures/lists.
   `gxglue_invalidate_all()` is the blunt fallback (scene change). Until the hooks exist, start with hash_always=1.
4. Aurora-isms in the game tree. `GXSETARRAY(attr,data,size,stride,le)` (sdk_include GXGeometry.h:11; users pobj.c, psdisp.c, lbcollision.c x ~12, le=false note at lbcollision.c:79): patched to call GXSetArray + `gxglue_set_array_le`
   (arrays default big-endian; LE only for CPU-built arrays). `GXAurora.h` in mobj.c and grmaterial.c only needs `GXInsertDebugMarker` (calls mobj.c:470, grmaterial.c:447): provide an empty stub. gobj.c `aurora_draw_tag`,
   gmmain_lib.c `aurora_card_is_present`, pc/widescreen.c Aurora* viewport/size calls: replace with glue render size or stubs. lb_01F8.c:29 only a comment about a 64-byte TexObj; sdk_include GXTexObj is 32 bytes = retail size (nothing to do).
   The retail SDK otherwise covers all 117 distinct GX* functions used by src/melee and src/sysdolphin (checked by grep against SDK symbols/inlines).
5. Immediate mode every frame (pobj.c:734/967). Cost: see benchmark; immediate writes cost ~0.7 us/draw in the SDK and ~0.6 ms/frame front end at 800 draws of 24-vertex strips (x86).
6. Hardware pokes and GXDrawDone: handled as above.
7. Cost micro-benchmark (`gx_bench`, 800 draws/frame, ~38 GX calls per draw, x86-64 desktop, back end excluded):
   SDK calls 0.33 ms/frame, front end parse 0.86 ms/frame (BE arrays, 20% immediate); 100% immediate: 0.56 + 0.61 ms. Display lists hit the vgx DL cache (this lowers front end cost).
   On Vita estimate several times higher (3-10x, NOT measured). Galaxy's quoted Vita figures differ in scope (J3D materials).

## Known gaps

GXPeekARGB/Z return "visible"/far stubs, GXPoke* no-ops; GXPerf/metric calls only write regs; breakpoint/overflow interrupts not emulated; GXAbortFrame/__GXCleanGPFifo approximated; GXVerify/GXSave units not built;
single GX thread only (front/back end run inline, no two-core split, pacing or shader packs wired); vgx's per-draw BE-array path is the general one (fast paths need LE arrays).

## Pointer size

Built and tested as x86-64, and (with `SDKGX_BACKEND=null`) cross-built for armhf (gcc 13, `-mcpu=cortex-a9 -mfpu=neon`) inside the melee host harness, where the synthetic scene runs under qemu-arm
with the same FIFO byte count as on x86-64 (5481 bytes per frame pair). The GLES back end is not built for armhf (no armhf EGL here).
