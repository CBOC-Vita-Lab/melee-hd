# Draw preparation on another core (MELEE_DPREP) and material write tracking (MELEE_MATRK)

Both take work off the game thread's draw walk. Both are switches; with them off the original code runs, byte for byte.
Code: `src/sysdolphin/baselib/draw_prep.{c,h}`, the kernel in `pobj.c` (`hsd_PObjPrepPalette`), hooks in `jobj.c`, views in
`src/melee/gm/gmdrawprep.c`, worker in `platforms/vita-hd/src/core3_anim.c` (`core3_anim_async`), stream calls in `sdk-gx/port/gx_fifo_gc.c`;
`matrk.h` and `mobj.c` (`HsdMobjKnown`). Tests: `host/tests/run_draw_prep_test.sh`, `host/tests/run_matrk_test.sh`, `tools/matrk/audit.sh`.

| switch (test builds, config.txt; can change between `MELEE_AB` arms) | meaning |
|---|---|
| `MELEE_DPREP=0` | off |
| `MELEE_DPREP=1` | on, if the fourth core is usable (else off: the worker would share the renderer's cores) |
| `MELEE_DPREP=2` | verify: the worker runs, the draw makes every palette itself, compares all bits, counts and logs differences |
| `MELEE_DPREP=3` | on, also with three cores |
| `MELEE_MATRK=0 / 1 / 2` | off / on / on and every "unchanged" answer checked against the complete comparison |

Release builds use the compiled defaults `MELEE_DPREP_DEFAULT` (draw_prep.c) and `MELEE_MATRK_DEFAULT` (mobj.c).

## Skinned palettes

A skinned PObj's draw is a native packet: 16 header bytes, up to ten 3x4 position matrices, up to ten 3x3 normal matrices. Making the matrices
is about 40 % of a fighter's draw. The worker that evaluates half of the fighters during the simulation has nothing to do during the draw; it
makes them.

* **The plan is the last picture's draw list.** While drawing, the game thread notes each skinned PObj (PObj, owner joint, camera, header).
  The next picture's worker goes through that list in the same order. So nothing walks the trees to find the work, and whatever is drawn is
  covered as it is drawn: metal and low-poly part sets, the Fountain of Dreams reflection (its own PObjs, its own camera), Ice Climbers, Kirby's
  own body, held items with skinned parts. A part drawn twice is in the list twice. A PObj that goes away takes itself out.
* **The worker reads the HSD tree directly** and writes the finished packet into a block of the native stream segment reserved with one
  allocation. The draw then only checks a flag, compares the view (12 words) and emits the packet's token: it does not touch the matrices.
* **Never waits.** Not finished: the draw makes the palette itself, as always, and tells the worker to go on further ahead.
* Views: the game camera, the mirrored camera of Fountain of Dreams and the shaken views of fighters in hitlag are computed before the walk by the
  same functions the draw calls later. They are predictions: a palette is used only if the draw's view has the same twelve bit patterns.
* Joints left dirty by the simulation (hair, capes and tails after every tick): the worker refuses a dirty joint. A part refused for that reason
  has its dirty joints rebuilt by the game thread right before the next hand-over: the rebuild its draw would do first anyway. Not done where the
  order of rebuilds could matter (a clean owner under a dirty skeleton node, constraints, paths).
* Not covered, original path: Kirby's hats and Jigglypuff's bows (placed in the middle of the draw), shadow maps (one fighter a picture in 4P, raw GX path), cloaked fighters and other custom set-ups, fighters with a
  z scale, menus (no match camera).

### Hand-over

1. `hsd_dprep_begin` writes the plan, views and arena address, then posts the worker's semaphore. `hsd_dprep_end` takes its "done" semaphore.
   Outside these two calls the worker is not running, so the simulation, loading and freeing never meet it.
2. Per job: the worker writes the packet, then `state[i]` (release). The draw loads `state[i]` (acquire) before it looks at the packet or emits its
   token. The token reaches the front end through the stream's own release / acquire.
3. During the walk the trees may be written by the game thread only. Every write a palette could depend on goes through `jobj.c` and calls a hook
   **before** it happens:
   * a joint is marked dirty, or one of the flags the kernel reads changes: no job of that model counts any more in this picture;
   * a dirty joint is rebuilt: jobs already finished still count (they cannot have read it: a dirty joint is refused; the acquire on `s_done`
     orders their reads before the write), unfinished ones of that model do not;
   * a tree changes shape or a node or PObj is freed: the worker is stopped (it finishes the PObj in hand) before the edit, and nothing counts.
   So a palette that is used was made from joints that nobody has written since the simulation ended. The worker may read a matrix while it
   is being rebuilt; what it makes of it is thrown away by the rule above, and it never follows a pointer that is being changed.
   This is the one race ThreadSanitizer is told about (`host/tests/draw_prep_tsan.supp`, named by the writers).
   `tools/matrk/audit.sh <out> 1 jmtx` lists every place that writes a joint's matrix or passes it on as writable. The writers (21 Dec 2026):
   `jobj.c`; `HSD_JObjCopyMtx` (`jobj.h`, hooked: it places Kirby's hats and Jigglypuff's bows during the draw); two shortcuts of the simulation
   in `fighter.c`; new joints set to identity when an item or stage part is loaded; the links of chains, ropes and the yo-yo
   (`itseakchain.c`, `itclimbersstring.c`, `itnessyoyo.c`), which are `JOBJ_USER_DEF_MTX` joints, and those the worker refuses.
4. Stream segments: a token may only name a packet of the segment it is written in (that is what keeps a segment from being recycled too early).
   If the stream has moved on, the packet is copied instead; before a segment is written over the worker is stopped (`__PortGXHsdnSetSegHook`).
5. All joints of a job must be in its owner's tree (checked by the worker), so rule 3 can be kept per model.

### Reading the log

`[dprep] mode 1, 600 pictures, per 100: jobs J served S (copied C patched P) late L stale T view V refused R (dirty D) cleaned N unplanned U; worker W us/picture, wait ...`

`served / jobs` is the share of palettes the game thread did not make. `late`: the worker is the limit. `stale`, `refused`: joints written or dirty.
`copied`: only right after a segment change. `verify ... bad` must be 0.

## Material write tracking

Each draw used to compare about twenty cache lines (material, textures, image descriptions, palettes, LOD, pixel engine, and the copy of all of them)
to find that a material had not changed. Now every write of one of those fields calls `HSD_MatTouch(object)`, which bumps a counter picked by the
object's address. The material's cache keeps the sum of its objects' counters from the last complete comparison that found no difference. Same sum
and same lighting / camera globals: nothing was written, the comparison would say the same.

**Why it is complete.** The fields carry the marker `HSD_MATRK` (`mobj.h`, `tobj.h`), empty in every build. `tools/matrk/audit.sh` compiles the game with
the marker as `const`: the compiler itself then reports every assignment, every writable pointer and every cast. `check.py` fails unless the
function with the write calls `HSD_MatTouch` / `HSD_MatSet` or says in a comment why it need not. Run it after any change that writes a material.
Whole objects are only cleared where they are allocated. A rollback, which puts memory back without running any of this, calls `HSD_MatTouchAll`.
Mode 2 is the check at run time.
