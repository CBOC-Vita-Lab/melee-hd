# Cores and threads

Policy: `vgx/include/port/core_layout.h` (Galaxy 3.1.2, Unlicense). Roles: `src/vita_cores.h`, table and defaults in `src/vita_cores.cpp` (`ReadSwitchesOnce`, `RoleWantsCore3`). Every thread of the platform layer asks `melee_cores_mask(role)` / `melee_cores_priority(role)` and calls `melee_cores_place_self(role)` first thing.

| Role | Thread | Core with the 4th core proven (defaults) | Core without it | Priority (0x10000100 + n) |
|---|---|---|---|---|
| GAME | main: HSD, sim tick, GX FIFO writes | 0 (alone: `core0_alone=1`) | 0 | +0 |
| VGX_FRONT | vgx front end (FIFO parse, state, display lists) | 2 | 2 | +0 |
| VGX_BACK | vgx back end (vitaGL submit, present) | 1 | 1 | +0 |
| VGX_FINISH | vgx finishing thread (exists only with `GXV_SPLIT=1`; **off by default** in both layouts) | 3 (`core3_split=1`) | the back end's core (`GXV_SPLIT_CORE`, default 1; `12` floats it over cores 1-2) | +0 |
| VGX_FE2 | second front-end worker (exists only with `GXV_FE_TWOCORE`) | 3 (`fe2_core=3`, the default; `fe2_core=1\|2` pins it to that core) | 1+2 | +12 |
| AUDIO_MIX | AX voice mixer | 1+2 (3 only with `core3_audio_mix=1`; `audio_mix_core=0\|1\|2` pins it) | 1+2 | -12 |
| AUDIO_OUT | SceAudioOut feeder | 3 | 1+2 | -20 |
| DVD | disc reader + cache preload | 1+2 (3 only with `core3_dvd=1`) | 1+2 | -4 |
| MOVIE_READ | MTH/THP packet reader | 1+2 | 1+2 | -10 |
| MOVIE_DECODE | hardware JPEG / THP decode | 3 (`core3_thp=1`, the default) | 1+2 | +8 |
| CLOCK | tiny retrace/pad clocks | 1+2 | 1+2 | -30 |
| HELPER | card I/O, logging | 1+2 | 1+2 | +10 |
| SKIN | envelope/skin matrix worker (`docs/SKIN_WORKER.md`; the worker itself is off unless `MELEE_SKIN_WORKER` is set) | 3 (`core3_skin=1`, the default) | 1+2 | -2 |

Masks: core 0 = 0x10000, 1 = 0x20000, 2 = 0x40000, 3 = 0x80000 (CapUnlocker).

`src/core3_anim.c` uses the SKIN role for its worker: part of the per-fighter animation and dynamics work of a game tick runs on that worker in parallel with core 0 (`core3_anim=1` and `core3_dyn=1`, both default on; `=0` runs that work serially on core 0). The worker sits on the fourth core when it is proven and on cores 1+2 otherwise, so `core3=0` moves it off core 3 but does not make the work serial; use `core3_anim=0` for that. The worker splits one-on-one matches too (the fighter that runs the prepass is counted as eligible); Safe Start does turn it serial (`MELEE_CORE3_ANIM=0`). `core3=0` is the recovery switch; `GXV_STOCK_SIM=1` (test builds, with `core3=0`) simulates a stock console: it removes Core 3 and asks for 444 MHz (a plug-in profile can keep the clock higher).

## Front-end split is off by default
`melee_cores_init` sets `GXV_SPLIT=0` at boot (without overwriting a config value) in the three-core layout and, since the four-core A/B, in the four-core layout too. `fe_split=1` (or `GXV_SPLIT=1`, `split3=1` for three cores) keeps the split. Why: the back end, not the front end, is the limit. FoD 4P at 498 MHz, three cores: split on 42.8 fps (finisher shares core 1 with the back end: back end 15 ms + finisher 6.6 ms, front end waits at every picture end), off 59.0-59.9. Four cores: split on 59.4 vs off 59.8, FoD 4P + items 51.6 vs 56.4, and the game thread is ~0.5 ms faster with it off.

Test-build instrumentation: `MELEE_CORES_PROF=1` logs every thread's CPU per 1/60 s with its mask and priority every 2 s; `mask_<role>` / `prio_<role>` override a role's fallback mask and priority; `GXV_SPLIT_CORE=12`. Two layouts were tried and not taken: helpers and mixer pinned to core 2 (no gain), the AX mixer on core 3 (lock hold 3.4 ms against 0.25).

## The fourth core is a proof, not an assumption
The probe runs once at boot in `melee_cores_init` (not at the first core-3 thread). A launch that keeps core 3 busy can add up to about 1 s (`ProveBootCore` retries); a console without CapUnlocker fails at once. The result and the layout are logged as one boot-level line. `melee_cores_place_self` runs Galaxy's one-per-process probe (`ProveBootCore`): a probe thread is created for the system core, must run there for a spin and report a CPU share; the thread then keeps core 3 only if `PlaceOnSystemCore` read-back agrees. Any failure leaves the thread on its fallback mask. After a resume the proof is run again (`melee_core3_reprobe`); a thread pinned to core 3 is moved to its fallback mask if the re-proof fails. `tests/cores_test.cpp` drives six scripted kernels: proven, `core3_dvd=1`, refused, read-back drops the bit, thread runs elsewhere, `core3=0`.

## Switches (`ux0:data/melee-hd/config.txt`)
- `core3=0` (or `GXV_CORE3=0`): never use the fourth core, for any role. This one is a player-facing recovery switch and is honoured by release builds.
- `core3_split`, `core3_skin`, `core3_thp`, `fe2_core`: default to the fourth core; set `0` (or `fe2_core=1|2`) to keep that thread on the user cores.
- `core3_dvd`, `core3_audio_mix`: default off; `=1` lets that thread ask for the fourth core.
- `core0_alone=0`: let helper threads share core 0 (default keeps core 0 for the game).
- `audio_mix_core=0|1|2`: pin the mixer to one user core.
Galaxy's `GXV_*` names are honoured too. Frame Rate Auto uses this proof (`melee_cores_fourth_usable`): 60 only when core 3 is usable and the ARM core is at least 470 MHz. Only `core3` is on the release allowlist; the others (including `core3_anim`) are for test builds.

## Why the disc reader and the mixer stay off core 3
Galaxy's `core_layout.h` ships `GXV_CORE3_DISC` off (735 reads / 31 MiB at stage start; 6 ms per picture of CPU against 0.16; launches that froze the console), and its shader worker on core 3 froze the console as well. The platform follows that evidence for the disc reader (`core3_dvd=1` to try it). The AX mixer stays on cores 1+2 because it holds the game's interrupt lock for the AX callback, and a thread the OS keeps off the system core for 10+ ms while it holds that lock stalls core 0 (lockmax 11-13 ms in the build 23 logs).
