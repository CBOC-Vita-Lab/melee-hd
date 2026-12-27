# Melee HD shader pack

Goal: no shader-compile stutter. vitaGL compiles every new GLSL text with libshacccg at run time (200-750 ms each); a console that has
never seen a TEV combination stalls the frame. The cure is Galaxy 3.1.2's: compiled programs are looked up by the XXH3 of the shader text
(vitaGL's own cache key) and served from a pack read into RAM once.

## Parts
| piece | file |
|---|---|
| host dump of every shader text and program pair (`GXV_SHADER_DUMP=<file>`) | `vgx/vgx/src/vgx_shader_dump.h` (hooks in `vgx_backend_gl.cpp` `Compile`, `CompileCg`, program creation) |
| automated tour | `tools/shaderpack/harvest.sh` (the legs), `merge.sh` (the list and the table), `host/src/host_tour.c` (takes the harness to any mode, state, item, Pokemon, copy ability; random pads; harness only) |
| GL driver that draws nothing | `tools/shaderpack/nullgl.c`, `LD_PRELOAD`ed: the harness makes every text and draws nothing (7,200 frames in about 11 s; on llvmpipe a 1,500-frame run took minutes) |
| shader keys and predicted texts | `host/gxsdk/host_keys.cpp` (`MELEE_HOST_KEY_DUMP`, `--close-keys`; harness only) |
| merge / list / curve / diff / logs / info / pack tool | `tools/shaderpack/mhs_tool.cpp` |
| console side (cache folder, RAM pack, lazy compiler, miss log, compile mode, user pack) | `platforms/vita-hd/src/vgx_shaderpack_hd.cpp`, `hd_shaderpack.h`, call sites in `vgx_host_vita_hd.cpp` |

## Files on the console
* `ux0:data/melee-hd/shaderpack.vsp` - the pack (read first); else `app0:shaderpack/melee-hd.vsp` (packaged); plus
  `ux0:data/melee-hd/shaderpack-user.vsp` (what this console's own play compiled, see MERGE) as a second pack.
* `ux0:data/melee-hd/shadercache/<key>/v3/{v,f}/<HH>/<hash>.gxp` - vitaGL's write-back cache: every miss is compiled once and written here.
  `<key>` is the FNV-1a of the ABI identity below **plus the vitaGL build id** (`HD_VGL_BUILD_ID`, from a generated `vgl_build_id.h` or `-D`), so a rebuilt `libvitaGL.a` never reuses entries the old one compiled; a stale folder is simply not used (and can be deleted). The user pack's ABI carries the same id. The shipped pack's ABI does not, so `app0:shaderpack/melee-hd.vsp` stays valid across vitaGL rebuilds that change nothing in its programs.
* `ux0:data/melee-hd/shaderlist.mhs` - the merged list the COMPILE mode reads.

## ABI (stale packs are ignored)
`hd_shaderpack.h: HD_SHADERPACK_ABI_REV` + the identity string logged as `shaderpack: abi <hex> (...)`:
revision, vitaGL id (`kVglId`, bump with a new vdeps/libvitaGL.a), the semantic bindings (`kBindings`, `StartVitaGl`), the fog binding mode/slot,
`vgx::kShaderGenVersion`, `vgx::ProfileWord()` (every switch that changes a shader text) and the libshacccg options (`HD_SHARK_*`, used by `StartVitaGl`).
The pack header holds XXH3(identity); a pack with another value is logged `STALE ... ignored`. Compile options live in `hd_shaderpack.h` on purpose: change them
there and the pack and the cache folder follow.
Text changes need no bump (the hash is of the text): a text no pack has is a miss, never a wrong shader.

## Config keys (`ux0:data/melee-hd/config.txt`, key=value)
| key | |
|---|---|
| `MELEE_SHADERPACK_COMPILE=1` | compile every shader of the list with libshacccg, write `shaderpack.vsp`, then boot on (`=2`: exit when done) |
| `MELEE_SHADERPACK_LIST=<path>` | the list (default `ux0:data/melee-hd/shaderlist.mhs`, value at most 39 characters) |
| `MELEE_SHADERPACK_FORCE=1` | compile a list whose text word differs from this build's (normally refused) |
| `MELEE_SHADERPACK_MERGE=1` | at start, pack the card cache folder into `shaderpack-user.vsp` (loaded from the next start on) |
| `MELEE_SHADERPACK_OFF=1` | ignore the packs (A/B tests) |
| `MELEE_SHADERPACK_LAZY=0` | load libshacccg at start even with a pack |
| `GXV_SHADER_DUMP=<path>` | the console dumps the texts it creates (same file format as the host's): catches anything the host harvest missed |

## Log lines (`ux0:data/melee-hd/melee-hd.log`)
The log file is `melee-hd.log` (earlier drafts said `log.txt`).
`shaderpack: abi ...` / `card cache ...; pack present|absent; compiler loaded lazily|at start` (start), `shaderpack: card pack ... loaded: N programs, K KiB`,
`shaderpack: miss #n v|f <HASH> -> read from the card's cache | COMPILED` (first 400, then every 16th; once per text), `shaderpack: summary: ...` (shutdown).
`mhs_tool list shaderlist.mhs | grep <HASH>` gives the text behind a miss.

## Procedure
On any Linux box or Docker container with the disc (read-only). About 65 minutes with 3 runs at a time. After a change to a tree that was harvested before, run only the legs the change can touch, put the
kept keys of the earlier passes through the new tree's generator (step 3) and merge everything.
1. build the host harness (`cmake -S /src/host -B /out/x64-gx -G Ninja -DMELEE_HOST_GX=sdk -DMELEE_HOST_GX_BACKEND=gl && ninja -C /out/x64-gx melee_host64_gx`), the null driver
   (`gcc -O2 -shared -fPIC -o nullgl.so tools/shaderpack/nullgl.c`) and `mhs_tool`
   (`g++ -std=c++17 -O2 -I vgx/vgx/vita -I vgx/vgx/third_party -I vgx/include tools/shaderpack/mhs_tool.cpp -o mhs_tool`);
2. `NULLGL=nullgl.so harvest.sh melee_host64_gx GALE01.iso out all 3` (the legs are listed at the head of the script). A finished run is not repeated, so a new source tree needs a new
   folder; a few runs may crash or abort (`runs.txt`): what they had dumped counts;
3. `melee_host64_gx GALE01.iso --close-keys out/closure.rules.mhs out/keys/*.keys` with `MELEE_HOST_CLOSE_MASK=736` (see "Closure");
4. `merge.sh mhs_tool out shaderlist.mhs [older pack.vsp]`: the list, what each leg added, the tail of the curve, an estimate of what is still unseen, and the comparison with an older pack.
   `mhs_tool logs shaderlist.mhs <console logs>` answers whether every shader a console ever missed is in the list.
   **No switches have to be passed**: with `MELEE_HOST_GX_RENDER=960x544` (the script sets it) the harness calls the console's own `melee_options_gfx_env`, `MeleeGfxDefaults` and
   `melee_vgx_defaults`, so the list follows the tree's defaults. Check that the word `merge` prints equals the console's `text word` (abi line). A branch that sets a `GXV_*` text default,
   changes the generator or the geometry (stage bake, vertex layouts) needs a new harvest.

### Closure: texts no run met
The front end's keys are kept, and `--close-keys` writes the texts of their likely neighbours: the other matrix palette sizes (rule 32), without fog (64), with the fog the harvest met (128)
and the light facts other draws with the same light masks had (512). Tested by hiding half of the runs: the rules found 20-45 % of the texts only the other half had. In the real test, 150 texts the
second pass met and the first had not, 53 were predicted. The rules do not combine (a palette size on a predicted light fact was right 2 times in 674); `MELEE_HOST_CLOSE_LIGHTS=<n>` is how often a light fact must
have been met to count (3). Rules 1-16
(render-state variants) found next to nothing in that test (at most 2 texts of several hundred) and are off.

### Settings
None of the settings a player can change (multisampling off / 2x / 4x, edge smoothing, sharpness, Standard / Wide / Wide HUD, Low Latency, Max Quality, 30 fps, native HUD) needs a shader text
the default settings do not make: the `options` leg runs a short tour under each. (The present programs are built at every start and are in the list, `GXV_EDGE_KERNEL=1`'s too.)

Console:
5. copy `shaderlist.mhs` to `ux0:data/melee-hd/`; config.txt `MELEE_SHADERPACK_COMPILE=2`; start the app. A progress bar shows; the log shows `shaderpack: COMPILE n/N`
   every 50 shaders and ends `COMPILE RESULT: SUCCESS`. It is restartable (done shaders come from the card cache).
6. remove the config line, start normally: the log shows the pack loaded and the lazy compiler; play a match: `shaderpack: miss` lines name what was left.
7. ship: the release VPK carries the pack as `app0:shaderpack/melee-hd.vsp` (the packaging step of `platforms/vita-hd/build-hd/`, see `docs/BUILDING-VITA.md`). Check the pack's ABI against the release `eboot.bin`: its `shaderpack: abi <hex>` log line must not say `STALE`.

## Current pack
The 1.0 list (22 December 2026): **3,650 texts (1,767 vertex, 1,883 fragment)**, text word `d35f6a56cdb05b0a`, `kShaderGenVersion = 3`; console abi `f4bf7086d4684672`. It holds everything two full passes of the
harness and a run on the final code met (2,441 texts), the predicted variants (771 that no run met and no pack had), and 438 texts only the v15 pack had. All 1,823 texts of the v15 pack are in it.
Compiled it is **4,249,856 bytes** (3,651 records: the list plus one menu shader a last tour found; SHA-256 `cdf02eeeaad2e3cc56b03a8c683ba1596ae56955aacb72745190e74736f983eb`); the limits are 8,192 entries and 8 MiB. Every console miss known so far is in the
list: the 13 shaders v15 lacked on 22 December and the 63 of a full play session without a pack. With it, 45 minutes on the console (29 stages with all fighters and items, menus, Classic, Training) asked for nothing that is not in the pack.
Cost: 0.37 s to read at the start, and it stays in RAM (4 MiB). Making it on the console took about 30 minutes in all (0.3-0.7 s a shader); it can be interrupted, and what the card cache holds is not compiled again.
A `COMPILE FAILED` line for a predicted text does no harm: the rest is packed. Look at the `COMPILE done` line: its "invalid" count must be 0.

`7c90bbaa88215390`, given here earlier as v15's text word, is the checksum of that pack's contents. With `GXV_ASYNC_SHADERS=1` and `GXV_MISS_STANDIN=2`, unseen shaders of blended 3D and
CPU-transformed draws that are not fighters (effects, particles, items) compile on a background worker, with a look-alike or nothing drawn until ready. Fighters, HUD/2D, render-to-texture passes,
stencil draws and opaque static draws still compile on the render thread and can stall it. Every compile is written to the card cache. A change to a `GXV_*` text switch, `kShaderGenVersion`,
vitaGL or the libshacccg options changes the text word or the ABI and needs a new harvest and a new compile (steps 1-6). Safe Start's `GXV_ATOC=0` changes the word but no text; the console
accepts the pack there by its fallback ABI, and the `safe` leg covers the texts of Safe Start's other fog cut.

The pack the first-start screen counts toward: a console with no usable pack (a test VPK carries none, and the card pack goes stale on every ABI change) compiles shaders at the first start; the loading screen follows the shader count to 97 %. A release VPK must carry a pack that matches its ABI.

## First harvest (history: 14 Dec 2026, host harness, text word `df18a5da5098c71c`, gen 2, all text switches at their defaults)
Unique programs (vertex shaders / fragment shaders / linked pairs), 1200 frames per run, 4 CPUs, items on (`MELEE_DEBUG_VS_ITEMS`):
| scene type | runs | vs | fs | programs |
|---|---|---|---|---|
| one stage (range over 29 stages) | 1 each | 25-43 | 47-88 | 54-100 |
| all stages (2-32 minus 21, 26) | 29 | 138 | 372 | 566 |
| characters (all 26, 7+6 four-CPU matches on stages 31, 2, 32) | 13 | 105 | 261 | 449 |
| menus: title / Classic CSS / credits / training | 4 | 11 / 22 / 34 / 22 | 23 / 48 / 53 / 25 | 22 / 53 / 66 / 27 |
| results (one-stock match to GAME!) | 1 | 31 | 70 | 83 |
| **merged** | 48 | **179** | **508** | **850** |
Stage 21 (Akaneia) and one stage-32 run crash the host harness (SIGSEGV) after dumping what they had, stage 26 is not a playable stage (the game
hangs, nothing to dump). The curve was still rising at the end (the last six runs added 0-1 vs and 2-10 fs each): the pack covers the bulk, the
write-back cache and `shaderpack-user.vsp` take the tail. Expected pack: Galaxy's real compiled programs average 0.94 KB (vertex) and 0.58 KB
(fragment); 179 + 508 programs are about 0.5 MB, at most 1 MB. The list itself is 1.4 MB (host only).
