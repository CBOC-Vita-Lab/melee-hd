# Skin worker: envelope matrix blending off the game thread

Branch `hd/skin`. Code: `src/sysdolphin/baselib/skin_worker.{c,h}`, `skin_math.h`, `skin_worker_ops.h`; hooks in `pobj.c`
(`SetupEnvelopeModelMtx`), `jobj.c` (`HSD_JObjSetupMatrixSub`), `gm/gmscene.c` (begin/end around the draw walk),
`cm/camera.c` (`Camera_GetSkinView`); Vita glue `platforms/vita-hd/src/skin_worker_vita.c`; test `host/tests/run_skin_test.sh`.

## Switch

`MELEE_SKIN_WORKER` (environment on the host harness, `config.txt` on the Vita):

| value | meaning |
|---|---|
| `0` (default) | off: the original path, byte for byte as before |
| `1` | on: envelope PObjs of fighters are blended by a worker thread, the draw uses the results |
| `2` | verify: the worker runs, the draw still uses the ORIGINAL path, and every matrix the original loads into the GX is compared bit for bit with the worker's. Mismatches are logged (`skin VERIFY MISMATCH ...`, first 32), counts are in the periodic `skin[2]:` line |

Other switches: `MELEE_SKIN_PLINKS=<hex>` (GObj `p_link` bit mask to pre-blend; default `100` = p_link 8 = fighters, `300` adds items,
the stage is p_link 5 = `20`), `core3_skin=1` (Vita: ask for the fourth core; default off). Compile-time off: `-DMELEE_NO_SKIN_WORKER`.
The default stays 0 until mode 2 has been run on the real disc (see "What needs the disc").

## What it does

The original path (`pobj.c` `SetupEnvelopeModelMtx`, one call per envelope PObj per draw) builds up to 10 matrices: for each envelope
the single joint `mtx * envelopemtx`, or the weighted sum of up to N such products; then `* right` (the inverse of the skeleton node,
`_HSD_mkEnvelopeModelNodeMtx`); then `view * that` for the position matrix and `HSD_MtxInverseTranspose` of it for the normal matrix;
three GX matrix loads. About 146 such PObjs and 1000-1500 matrices per frame in 4P (drawwalk.md, from melee-Vita measurements).

The worker takes everything up to and including the inverse transpose. The game thread keeps the GX loads (they write the FIFO).

### Frame protocol

```
gm_801A4D34 render:   HSD_StartRender
                      melee_skin_begin_frame()                 <- game thread
                      HSD_GObj_80390FC0()   draw walk          <- HSD_PObjDisp -> SetupEnvelopeModelMtx -> melee_skin_lookup
                      melee_skin_end_frame()
```

`melee_skin_begin_frame` (game thread, before the draw walk):
1. picks a slot of a ring of two (so the previous frame's slot never has to be waited for; if the slot of two frames ago is still busy
   after 2 ms the frame simply runs without the worker);
2. **publishes the camera view**: `Camera_GetSkinView` runs what the camera's render callback runs first (`Camera_8002A4AC`, then
   `HSD_CObjSetupViewingMtx`) and copies the CObj's `view_mtx`. Melee-Vita waited for the first draw to learn the view; here it is
   known before any job exists. Returns 0 (and the jobs are world-only) when there is no live game camera or it is not linked for the walk;
3. walks the joint trees of the selected `p_link`s: `HSD_JObjSetupMatrix` on every joint (the original does the same lazily at draw time),
   and for each envelope PObj of a visible, non-hidden DObj builds a **job**;
4. publishes the slot (release store) and wakes the worker.

A job is a snapshot, not a pointer into the game:
- `SkinJoint`: copy of `jobj->mtx` and `*jobj->envelopemtx` of every joint the PObj reads, taken after `HSD_JObjSetupMatrix`;
  plus the skeleton node and the owner JObj that `_HSD_mkEnvelopeModelNodeMtx` reads;
- per envelope: single-joint form or the weighted chain (joint index + weight), exactly the `weight >= 1 - FLT_EPSILON` split of the original;
- the view matrix of the slot.

The worker therefore never dereferences a game object. The game thread may rotate joints, rebuild matrices, hide DObjs or free things while
the worker runs; the worker only reads memory that the game thread finished writing before the release store. This is the main change from
melee-Vita's `vita_skin.c`, which read the live `jobj->mtx` and had to stop the worker (`skin_wait_idle`, an abort and a spin) whenever
a joint was found dirty.

`melee_skin_lookup` (game thread, from `SetupEnvelopeModelMtx`, after `HSD_PObjClearMtxMark` and before the original code):
1. no job for this (PObj, owner): original path (counted `miss_not_queued`; the pair is remembered, see "hidden parts");
2. **inputs changed**: any joint the job depends on (owner, skeleton node, every envelope joint) is flagged dirty now, was rebuilt after the
   snapshot (`melee_skin_joint_hook` in `HSD_JObjSetupMatrixSub` marks the snapshot stale), or is a `JOBJ_USER_DEF_MTX` joint whose
   bits differ from the snapshot: original path (`miss_stale`);
3. job still `PENDING` (the worker has not reached it): the game thread claims it with a compare-and-swap and blends it itself from
   the snapshot (`done_by_main`; same code, same bits). Job `WORKING`: bounded spin of 30 us, then a private blend from the snapshot (`spin_timeout`);
4. job `DONE`: if the draw's `vmtx` equals the published view bit for bit, the worker's `pos`/`nrm` are loaded straight into the GX
   (`hit_pos`); otherwise only the worker's world matrices are used and the game thread does `view * world` and the inverse transpose itself (`hit_world`).

`melee_skin_end_frame` marks the slot aborted (the worker skips jobs it has not started) and does not wait.

### Hidden parts

Fighters hide and show DObjs while they draw (`ftParts_800750C8`: normal/metal/low-poly sets), so a part about to be drawn can still be
hidden at prepass time. As in melee-Vita (1b58eeaf) a hidden DObj's PObj is queued if it was drawn in the last two frames
(small table of (PObj, owner) pairs, only compared as pointers, never dereferenced). The first frame a part appears it takes the original path.

## Threading and cores

`skin_worker.c` needs a thread that sleeps until woken: `MeleeSkinThreadOps { start, sleep, wake, now_us }` (`skin_worker_ops.h`, no game headers).
- Host harness / PC: default pthreads + a POSIX semaphore (compiled in under `__unix__`, not `__vita__`/emscripten).
- Vita: `platforms/vita-hd/src/skin_worker_vita.c` registers `sceKernel` thread + semaphore from `melee_hd_skin_init()` (called in `melee_vita_platform_init`
  after `melee_cores_init`). New role `MELEE_ROLE_SKIN` in `vita_cores.{h,cpp}`: **cores 1+2 (helpers), priority 0x10000100 - 2**, never core 0
  (the game thread), core 3 only with `core3_skin=1` and a proven fourth core (Galaxy's core-3 evidence is for the disc reader and the shader worker, which froze
  launches; the skin worker is pure CPU in short bursts, but nothing has measured it on hardware, so it is opt-in). Priority is slightly more urgent than the vgx
  threads (+0) because its output is due before the draw, and less urgent than audio (-12/-20). It runs for a few hundred microseconds a frame, so it takes about that
  from the vgx front or back end when it lands on the same core.
- One wake per frame; the worker drains `submitted - processed` slots, so a lost or doubled wake costs nothing.
- Memory: two slots of 640 jobs + 1536 joint snapshots + 8192 contributions, about 2.1 MB, `calloc`ed on first use.

## Fallbacks (every path ends in the original code)

| situation | result |
|---|---|
| mode 0, no thread (no ops registered on a non-POSIX platform, thread/alloc failure) | original path |
| ring slot of two frames ago still busy after 2 ms | that frame original (`skipped_frames`) |
| more than 640 envelope PObjs, 1536 joints or 8192 weights in a frame | the overflow PObjs are not queued: original |
| NULL envelope, NULL joint, missing `envelopemtx` where the original would read it, no skeleton node | PObj not queued: original (the original would assert or crash) |
| a joint changed after the snapshot (dirty flag, rebuild, user matrix bits) | that PObj takes the original path (`miss_stale`) |
| draw's view differs from the published one | worker's world matrices + game-thread view and inverse transpose |
| PObj drawn twice (shadow/reflection pass with another camera) | both times served; the second only world-only if the view differs |
| worker not scheduled in time | the game thread claims or privately blends the job from the snapshot, never waits more than 30 us |

## Math: bit-exactness

`skin_math.h`. Kernels are `MTXConcat` and `HSD_MtxScaledAdd` equivalents; `MTXInverse`, `HSD_MtxInverseConcat` and `HSD_MtxInverseTranspose` are the real
functions (pure, thread safe). The game is built with `-ffp-contract=off`; nothing is fused.
- Without NEON, or on a build that does not define `MELEE_SKIN_NEON`: `skin_mtx_concat` **is** the platform `MTXConcat`; exact by construction.
- ARM with NEON (`TARGET_VITA` or `-DMELEE_SKIN_NEON=1`): the same sums in the same order as **aurora's** `C_MTXConcat` (`(0 + p2) + (p0 + p1)`, lane 3
  `a03 + (p2 + (p0 + p1))`, with a `+0/-0` addend vector that gives the "0 +" its sign behaviour), four columns per instruction. Aurora's is the `MTXConcat` the
  Vita HD link uses (reports/vita-link.md: "mtx calls go through aurora's mtx"; the SDK mtx is built but not selected). `-DMELEE_SKIN_NEON_VGX=1` selects vgx's order
  (`(p0 + p1) + p2`) for a build that swaps in vgx's `C_MTXConcat`; the two orders differ only in the sign of an exact zero (4% of 400k raw pairs full of 0/-0 differ, none by
  more than that).
- `skin_mtx_scaled_add`: `acc + w * t`, one multiply and one add per element, NEON or plain C (GCC may vectorise it, still exact).
- Not exact on a denormal: NEON flushes denormals to zero, scalar VFP may not. A matrix element below 1.2e-38 in magnitude is needed; mode 2 would show it.

Tests (see below) compare against the original code, not against a copy of it.

## Tests (no disc)

`host/tests/run_skin_test.sh [x64|x64-tsan|armhf|all]`, source `host/tests/skin_worker_test.c`. It `#include`s `pobj.c` so the real static `SetupEnvelopeModelMtx`
runs, with the GX load calls captured, and builds 4 synthetic fighters (36 joints each, 189 envelope PObjs, all four owner kinds of `_HSD_mkEnvelopeModelNodeMtx`,
single-joint, boundary `1 - FLT_EPSILON`, blended chains, 1 to 10 envelopes, axis-aligned bones with exact zeros).

| test | result |
|---|---|
| kernels: 400,000 random pairs (half with 0, -0, 1e6, 1e-3 entries): concat vs platform `MTXConcat` (NEON build: vs aurora's, vgx order: vs vgx's loop), concat aliasing, scaled add vs `HSD_MtxScaledAdd` | bit-exact in every build |
| A: 60 frames, worker thread live, views matching and not matching, camera published and not, with and without a pause (worker done / game thread claims) | every GX matrix load identical to the original path (6180 PObj setups) |
| B: verify mode, 40 frames | 25k matrices compared, 0 differ |
| C: fallbacks: dirty flag, rebuild after snapshot, user-defined matrix written directly | dependent PObjs fall back (stale misses counted), all results still identical |
| D: 600 back-to-back frames, no pauses (ring, claim race, abort) | identical; TSan clean |
| E: hidden part | misses first, queued after it was drawn |
| F: mode 0 | no jobs, original path |
| builds | x86-64 (scalar), x86-64 ThreadSanitizer (no report), armhf Cortex-A9 under qemu-arm: scalar, NEON (aurora order), NEON (vgx order) |

`SKIN_BENCH=1` also prints game-thread time per frame for the 189-mesh scene. Host numbers, not Vita: x86-64 original 87 us vs worker-path 137 us on the game thread
(the matrix math is cheap on a desktop core and the lookup/snapshot cost is not); under qemu-arm (instruction-count proxy only, VFP is emulated) 2.4 ms vs 0.7-0.8 ms.
Neither says anything about the A9; see the estimate below.

## Expected saving (ESTIMATES, nothing measured on a Vita)

- drawwalk.md estimated envelope matrices at 1.5-3 ms of the game thread for ~1000-1500 matrices (~1 us each). The Vita HD link uses aurora's scalar C
  `MTXConcat` (about 36 mul + 27 add per call on a non-pipelined VFP), and a matrix costs 3-5 of them plus an inverse transpose (one divide), so 1.5-2.5 us per matrix is
  plausible and the range of the original path is EST 2-4 ms in a 4P match.
- Cost that stays on the game thread: prepass joint snapshot and job build (EST 0.2-0.4 ms: hash probes, 96 B copy per joint, envelope list walk), lookup + dirty checks
  (EST 0.1-0.2 ms) and the GX loads (unchanged). **EST net: 1-2.5 ms per 4P frame off core 0**, about 1-2 ms when only fighters are queued, nothing in 1P menus.
  Treat 1 ms as the planning number until mode 1 is measured.
- Worker thread: EST 0.3-0.8 ms per frame on an A9 with NEON (host x86: 0.1 ms; qemu proxy not usable).
- Hit rate: melee-Vita reported ~100 of 146 jobs finished by its worker and ~0.5 misses a frame. Ours should be higher for `done_by_worker` because the worker starts at the
  prepass and does view+normals in the same pass, but this depends on the gap between prepass and the first fighter draw (stage, background and effects draw first), which is
  only known on the console. Both numbers are in the `skin[...]` log line every 600 frames.

Follow-up outside this change: `MTXConcat` is also the hot function of every joint matrix and collision call on the game thread. The NEON concat here (aurora order) is
bit-identical to aurora's, so it can replace aurora's scalar `C_MTXConcat` on the Vita build outright (EST several hundred microseconds on its own).

## What needs the disc (and a console)

1. Mode 2 on real match data: no `skin VERIFY MISMATCH`, `verify_bad` 0 over a few thousand frames of 4P matches on several stages. This is the exactness test of the real thing
   (real joint hierarchies, `JOBJ_USER_DEF_MTX` joints, shape-anim and IK joints, item models). Any mismatch would point at a game write to `jobj->mtx` that neither sets the dirty flag
   nor goes through `HSD_JObjSetupMatrixSub`.
2. The camera: `Camera_GetSkinView` assumes `Camera_8002A4AC` + `HSD_CObjSetupViewingMtx` early gives the same view the camera callback computes later. `view published` / `hit pos` vs `hit world`
   in the log shows it (all `hit world` in a scene where the camera draws the fighters = wrong prediction). Fighters drawn by another camera (CSS, results, cutscenes) fall to world-only by design.
3. Which `p_link`s are worth queueing (`MELEE_SKIN_PLINKS`): items (p_link 9) and the stage (5) are untested; 100 (fighters) is the melee-Vita-proven set.
4. Timing on the Vita: `worker us/frame`, `done_by_worker` vs `done_by_main`, game-thread time of `gobj_render` with mode 0 vs 1, cores 1+2 vs `core3_skin=1`.
5. Then flip the default to 1 (one line in `skin_read_env` / the Vita `melee_cfg_int` default).

## Differences from melee-Vita's `vita_skin.c` (f2a6a22, 221b6d31, c95988e2, 1b58eeaf)

| melee-Vita | here |
|---|---|
| worker reads live `jobj->mtx`; any dirty joint aborts the worker and spins the game thread (`skin_wait_idle`) | worker reads a snapshot only; no abort, no wait; a changed joint costs just that PObj |
| view published by the first skinned draw, worker applies it in a second pass from the back of the queue (worker woken twice) | view published before the walk by `Camera_GetSkinView`; one pass, one wake |
| `HSD_JObjMtxIsDirty` is the only change test | dirty flag + rebuild hook + user-matrix bit compare |
| PThread-free, `sceKernel` only, hard-wired core 2 | thread seam (pthreads on host, role-table thread on Vita), cores from `vita_cores.cpp` |
| scalar `MTXConcat` | NEON concat/scaled-add, bit-identical to the platform MTXConcat |
| one buffer set; idle-wait at end of frame | ring of two slots, no wait at end of frame |
| no verification | mode 2 compares every matrix against the original path |
| fighters only | `p_link` mask; fighters by default |
| compile-time `MELEE_VITA_NO_SKIN_JOBS` | runtime `MELEE_SKIN_WORKER`, compile-time `MELEE_NO_SKIN_WORKER` |
