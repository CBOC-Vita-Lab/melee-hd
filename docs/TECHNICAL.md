# Technical Notes

Engineering detail for Melee HD on PS Vita & PS TV: how it runs, the `config.txt` switches, how performance is measured, and the full change list for each version. Player docs are in the top folder.

| Topic | Where |
|---|---|
| Building, toolchain, PGO, packaging | [BUILDING-VITA.md](BUILDING-VITA.md) |
| CPU cores and threads | [platforms/vita-hd/docs/CORES.md](../platforms/vita-hd/docs/CORES.md) |
| Frame pacing | [platforms/vita-hd/docs/PACING.md](../platforms/vita-hd/docs/PACING.md) |
| Disc layer and RAM cache | [platforms/vita-hd/docs/DISC.md](../platforms/vita-hd/docs/DISC.md) |
| Shader pack | [SHADERPACK.md](SHADERPACK.md) |
| Skin worker | [SKIN_WORKER.md](SKIN_WORKER.md) |
| Loading and error screens | [BOOTUI.md](BOOTUI.md) |
| Online service data | [PRIVACY.md](PRIVACY.md) |
| What each release was built from | [SOURCE.md](SOURCE.md) |

## How It Runs

- **Game code:** `src/melee/` and `src/sysdolphin/` (doldecomp) built with VitaSDK GCC 15.2 for ARMv7 (`scalar_storage_order` keeps the big-endian data layout). Lockstep determinism relies on `-ffp-contract=off -fno-fast-math` and the musl-derived `src/pc/libm/` trig.
- **Renderer:** the game's GX FIFO is parsed by VGX (`vgx/`, Clang 18 ThinLTO) on core 2 and submitted directly through the custom Direct-`sceGxm` backend (`platforms/vita-hd/gxm/`, **0 `vitaGL` symbols**) on core 1. The game thread has core 0 to itself. Precompiled shaders ship in `app0:shaderpack/melee-hd.gxp` (`MLHG` shader pack) with a resilient runtime cache in `ux0:data/melee-hd/gxm_shaders.gxc`. Direct-`sceGxm` uses 1-byte `U8_R` direct shadow passes, MP4 SGX543 HSR / alpha-test (`discard`) and blend elimination, hardware anisotropic filtering, and a tight sub-rect Cloaking Device capture on Kongo Jungle. The front-end split (a separate finishing thread, `GXV_SPLIT`) is off in both core layouts by default: the back end is the limit, and on three cores the finisher shared core 1 with it (v1.0 `vitaGL` FoD 4P, 3 cores, 498 MHz: 42.8 fps with the split, 59.0 without). `fe_split=1` / `GXV_SPLIT=1` (test builds) keep it. See CORES.md for every thread.
- **Picture:** a fixed `960×544` EFB with `2×` hardware MSAA (`GXV_RENDER_MSAA`) resolving in-tile directly to the display surface (0 ms display pass). Post-present Edge Smoothing (`GXV_EDGE_AA`, threshold from the 0–10 setting) is active when Anti-Aliasing is **Off** (`1×`); when Anti-Aliasing is **2×** or **4×**, Direct-`sceGxm` defaults `GXV_EDGE_WITH_MSAA=0` to keep the 0 ms direct display resolve and HD Settings shows Edge Smoothing as disabled (`OFF (MSAA)`). Fighter shadows render via direct 1-byte `U8_R` shadow passes at the original's resolution (`GXV_SHADOW_SCALE_X100=100`; `200` showed no visible gain for 0.4–0.8 ms of GPU in v1.0 testing), paired with hardware anisotropic filtering and Fountain of Dreams reflections and bump mapping (`GXV_BUMP=1`). Defaults live in `vgx/include/port/melee_vgx_defaults.h` and `platforms/vita-hd/src/options.c` (`melee_options_gfx_env`).
- **Clocks:** at start the game sets 222 MHz GPU and bus and 166 MHz XBAR. After one second, if the ARM clock already measures 470 MHz or more (a PSVshell profile), it is left alone; otherwise 500 MHz is requested (444 MHz on a stock console). `MELEE_ARM_MHZ=444` caps the request; `GXV_VITA_CLOCKS=0` leaves every clock alone.
- **kubridge:** `kuKernelFlushCaches` and `kuPowerGetSysClockFrequency` are called through link-time wraps that first check the loader really bound the import stub (`movw/mov r12` + `svc #0` + `bx lr`). An older kubridge (before 0.3.1) or none at all no longer crashes at start.
- **Saves:** the Memory Card is emulated per file under `ux0:data/melee-hd/save/` (`card.index` + `slot-NNN.dat`), each write through `vita_safe_replace.h` (`.tmp`, sync, old file to `.bak`, rename). `.gci` import (`save/import/`) and export (`save/export/`) use the GameCube directory-entry header, but the save body is the port's little-endian layout: big-endian GameCube/Dolphin saves are refused (`.gci.unsupported`) and exported files don't load in Dolphin.

## Performance Modes

Set in `options.c` (`melee_options_gfx_env`) from the HD Settings choice (or `MELEE_PERF_MODE`):

| Mode | Render size | Key switches |
|---|---|---|
| **Auto 60** (default) | fixed `960×544` | Auto 60 keeps `960×544` and never changes resolution; in the busiest moments it skips a picture to keep game speed (catch-up, at most 2 ticks per picture at 60). (Locked-rung AutoQ block: `GXV_AUTOQ=1` with `GXV_AUTOQ_MIN = START = MAX` = the MSAA setting's rung, `GXV_RUNG_PREBUILD=0`, `GXV_AUTOQ_TARGET=60`, `GXV_AUTOQ_EDGESTEP=1`, `GXV_AUTOQ_FXSTEP=3`, `GXV_AUTOQ_OVERLOAD=1`, `GXV_AUTOQ_RECOVER=1`, `GXV_AUTOQ_BUDGET_MS=15`, `GXV_WIDE_RUNGS=1`, `GXV_ANAMORPHIC=1`) |
| **Max Quality** | fixed `960×544` | MSAA 4× unless the player changed MSAA in HD Settings (Restore Defaults restores 4×; settings saved by pre-release builds (settings.bin v1–v2) keep their own MSAA choice), `GXV_AUTOQ=0`, `GXV_HUD_NATIVE=1`, `GXV_SHARPEN_CAS=1`, `GXV_EDGE_WITH_MSAA=0` on Direct-`sceGxm` (hardware MSAA resolves directly to the display; Edge Smoothing remains active when MSAA is Off), no cosmetic cuts (`MELEE_COSMETIC_DYN_30HZ=0`, `MELEE_REFRACT_GHOST=0`, `MELEE_4P_LEAN_SPEC=0`) |
| **Low Latency** | fixed `960×544` | MSAA 1×, Edge AA off, `GXV_DIRECT_DISPLAY=1`, `MELEE_LAG_GOV=2`, `MELEE_ASYNC_XFB=1`, `GXV_AUTOQ=0` |

No mode ever changes the render size at run time: dynamic resolution stuttered on hardware (resolution changes were visible as hitches), so it is off for good.

## Frame Rate (Auto / 60 / 30)

`options.frame_rate` (HD Settings > Display; 0 Auto, 1 60, 2 30; old `settings.bin` files read 0 = Auto). Auto resolves about 1.5 s into the process (and again after a resume; re-checked at about 6 s and 20 s for upgrades only) and logs `[FPS] Auto frame rate at boot: ...`:

- **4-core + overclock tier** (fourth core usable and ARM >= 470 MHz): uncapped **60 FPS** in matches (`stock_tier == 0`; `menu_cadence.h` never caps matches).
- **Stock-444 / 3-core adaptive 60 tier** (ARM >= 420 MHz, covering stock 444 MHz, when without the fourth core or < 470 MHz): starts at **60 FPS** (`stock_tier == 1`) so 1v1, 2-player, and light/medium stages run at 60 FPS, while `menu_cadence.h` (`melee_menu30_picture_ex`, match hysteresis: `settle = 90`, `window = 60`, `slow_max = 10` missed refreshes) steps genuinely overloaded 4-player matches down smoothly to an even **30 FPS** (two game ticks per picture, full 60 Hz game speed), resetting to 60 FPS on the next scene.
- **Underclocked tier** (ARM < 420 MHz, e.g. 333 MHz power-save): steady **30 FPS**.

**30** divides the pacer by two: a delivery every second refresh carries two pad samples, the scene loop runs two game ticks (the first does no render work) and draws once, and the display callback holds each picture for exactly two refreshes, so game speed is unchanged. Late deliveries carry up to 3 ticks (`MAX_BATCH + div − 1`), stalls 2. Input: `pace.c` takes a raw pad sample at the odd refresh, from a thread that waits for vblank (`melee_vita_pad_latch`, try-lock, 40 ms maximum age) and the first `PADRead` of the next delivery serves it, so input is still sampled at 60 Hz. Netplay: each console keeps its own rate, lockstep ticks unchanged.

**Menu & adaptive cadence (menu30).** Outside a match (`gmscene.c` `in_match`, never while hdnet owns the ticks), on Auto only: after a 45-picture settle, a 60-picture window with five or more pictures held 2–3 refreshes caps the scene at 30 until the next scene (`menu_cadence.h`). On the Stock-444 / 3-core tier (`allow_match != 0`), matches use the wider match hysteresis above (`90` / `60` / `10`). `MELEE_MENU30=0` (test builds) turns it off. Flat screens (at most 4 opaque and 16 or more blended draws, 20 pictures in a row) also get `GXV_MENU60=4` + `GXV_FOGCUT=3` (folded fog), the default: a draw whose fog factor is provably 0 at every depth it can reach (checked from its position matrices, the projection, the depth range and the fog registers, with a precision margin) is resolved without fog, with no change to the picture (v1.0 main menu EFB scene 21.7 to 19.3 ms). The no-fog variants are new shader texts: harvest with these switches (SHADERPACK.md). Test-build switches left off: `GXV_MENU60` bits 0 (no edge pass) and 1 (1x EFB).

Test builds: `MELEE_FRAME_RATE=auto|60|30` forces the setting, `MELEE_FPS_AUTO_TEST=3core444|4core444|3core500|4core500` replaces Auto's inputs.

## Frame Pacing

The game tick is locked to the display's refresh count. A turn that overruns by one refresh runs the missed tick and skips one picture (`options.frame_skip = 1`, the default); at most 2 ticks are run per picture at 60 (3 at Frame Rate 30: the cap is `MAX_BATCH + div − 1`) and anything beyond is forgiven, so there is no spiral. Stalls over 5 refreshes (loads, shader compiles, suspend) are forgiven outright. Networked matches never catch up: the lockstep layer owns the tick. Details: PACING.md.

## `config.txt` Switches

`ux0:data/melee-hd/config.txt`, one `key=value` per line, `#` for comments.

**Release builds** (`TC_PLAYER=1` → `MELEE_VITA_RELEASE`) accept only an allowlist (`options.c` `release_cfg_allowed`), so stray test switches can't change play:

| Key | Effect |
|---|---|
| `disc_root=<path>` | Game location (ISO or extracted folder) |
| `cache_mb` / `MELEE_CACHE_MB` | Disc RAM cache size (default 48) |
| `MELEE_PERF_MODE` | 0 Auto 60, 1 Max Quality, 2 Low Latency |
| `MELEE_SAFE_START` | 1 = this start is a Safe Start, 0 = no launch guard |
| `GXV_CLOCK_KEEP`, `MELEE_SHADERPACK_MERGE` | Re-apply clocks after resume; merge the card shader cache into a user pack |
| `MELEE_ARM_MHZ` | Cap the ARM clock request |
| `GXV_VITA_CLOCKS=0` | Leave all clocks alone |
| `core3=0` (`GXV_CORE3=0`) | Never use the fourth core |
| `MELEE_MODS=0` | Turn off drop-in mods (`mods/` and `overlay/`) |
| `GXV_HDTEX=0` | HD texture packs off |
| `MELEE_SHADERPACK_OFF=1` | Ignore the shader packs |
| `MELEE_TITLEART=0` | No LiveArea art from the disc |
| `MELEE_BOOTUI`, `MELEE_BOOT_HINT` | Loading screens, first-start hint delay |
| `MELEE_KEEP_AWAKE`, `MELEE_MOVIE_AWAKE`, `MELEE_ONLINE_AWAKE`, `MELEE_ONLINE_IDLE_CAP_S`, `MELEE_COMPILE_AWAKE` | Keep-awake behaviour |
| `MELEE_AUDIO_LATENCY_MS`, `MELEE_AUDIO_LATENCY_MAX_MS`, `MELEE_AUDIO_LATENCY_FIXED`, `MELEE_AUDIO_GRAIN` | Audio output buffering |
| `MELEE_VITA_BUFFERS` | Display buffer count |

## Safe Start (Launch Guard)

`platforms/vita-hd/src/launch_guard.c`. `ux0:data/melee-hd/launch_guard.txt` counts starts that did not reach 300 shown pictures: it is read and written back plus one at start and removed after 300 pictures, so closing the game during play never counts, while a crash or hang while starting does. With a previous count of 1–2, **L + R** held at start (without START or SELECT), or `MELEE_SAFE_START=1`, the start is a Safe Start: it disables drop-in mods (`MELEE_MODS=0`), HD textures (`GXV_HDTEX=0`), optional plug-in/renderer extras (`GXV_KUBRIDGE=0`, `GXV_FAST_TLS=0`, `GXV_CORE3=0`, `GXV_SPLIT=0`, `GXV_ATOC=0`, `GXV_ASYNC_SHADERS=0`, `GXV_FE_FAST=0`, `GXV_BE_PREP=0`, `MELEE_DPREP=0`, etc.), LiveArea art (`MELEE_TITLEART=0`), and caps the ARM clock request (`MELEE_ARM_MHZ=444`). Holding **L + R** at boot bypasses `mods/` and HD textures for that launch even if `MELEE_MODS=1` or `GXV_HDTEX=1` is set in `config.txt` (without modifying `config.txt` on disk); automatic crash-recovery Safe Start still respects explicit `config.txt` overrides (an empty `KEY=` counts as unset). The shader pack stays on. A count of 3 or more makes the guard give up (normal start) so no console is trapped; `MELEE_SAFE_START=0` turns it off. One boot-level log line records the decision and the loading screen shows a notice. `vita_log.c` keeps the previous run's log as `melee-hd.log.crash` (`.1`, `.2`) when the guard was still armed or the log has a FATAL line. Harnesses should set `MELEE_SAFE_START=0` or run 300+ pictures, or killed runs trigger Safe Start.

## Recovery switches

| Key | Effect | Note |
|---|---|---|
| `core3=0` | Nothing on the fourth core, no probe | The parallel fighter worker (`core3_anim`) stays on, on cores 1–2; `core3_anim=0` (test builds) makes it serial |
| `GXV_VITA_CLOCKS=0` | No clock requests | |
| `MELEE_ARM_MHZ=444` | Cap the ARM request | |
| `MELEE_MODS=0` | Drop-in mods (`mods/` and `overlay/`) off | |
| `GXV_HDTEX=0` | HD texture packs off | |
| `MELEE_SHADERPACK_OFF=1` | Ignore the shader packs | |
| `MELEE_SAFE_START=1` / `0` | Force / disable Safe Start | L + R at boot also forces it (and bypasses `mods/` + HD textures even if enabled in `config.txt`) |
| START + SELECT at boot | Reset the control layout | held about 0.5 s in the first 15 s of polling |

The recovery keys (`core3`, `GXV_HDTEX`, `GXV_VITA_CLOCKS`, `MELEE_SHADERPACK_OFF`, `GXV_FE_FAST`, `GXV_BE_PREP`, `MELEE_DPREP` and the others in `melee_options_release_cfg_env`) are copied into the environment by release builds so the renderer's `getenv` sees them.

**Test builds** (no `TC_PLAYER`) also turn every `MELEE_*`, `GXV_*` and `MLH_*` line into an environment variable, plus the core keys in CORES.md (`core3_anim`, `core3_split`, `fe2_core`, ...), shader-pack keys in SHADERPACK.md and renderer A/B switches. Those are for development only; never ship a test build.

## Measuring Frame Rate

Frame rate from a log is **pictures per display refresh**, not pictures per assumed wall time:

    fps = swaps / retraces × 59.94

On a console whose PSVshell profile pins the ARM clock, `GXV_STOCK_SIM=1` still measures 498 MHz, so true 444 MHz numbers need that profile disabled for the title.

Report the average and the worst 2-second window, and the `[PACE]` counters (late, caught_up, stalls) beside them. Older notes that divided swaps by a fixed 2 s overstate every figure: the window is about 2.02 s (121 retraces).

### v1.2 (`Direct-sceGxm`) Hardware Status

- **4-core / 498 MHz (PSVshell + CapUnlocker, measured on hardware):** `960×544` `2×` MSAA resolves directly to the display surface (0 ms display pass), leaving ~55–61 MB of free CDRAM, with Auto keeping matches uncapped at 60 FPS.
- **3-core / 493–498 MHz (measured on hardware) & stock 444 MHz (mathematically scaled):** 3-core workloads were measured on hardware at 493–498 MHz and mathematically scaled to 444 MHz to tune Stock-444 adaptive 60 (`menu_cadence.h`). True un-overclocked stock 444 MHz hardware benchmarks have not yet been measured on-device.

### v1.0 / v1.1 (`vitaGL` backend) Baseline Measurements

Measured on 22 December 2026 on v1.0's `vitaGL` code before its last fixes (the row with all 29 stages: 27 December, final v1.0/v1.1 code), with its shader pack and profile: PS Vita, 500 MHz PSVshell profile, CapUnlocker, Auto 60, 2× MSAA, Edge Smoothing 6. Four CPU players, 30-second matches after their first seconds. Milliseconds are the mean time a picture took on the game thread / front end / back end.

| Scene (v1.0 / v1.1 `vitaGL`) | fps (avg) | ms a picture |
|---|---|---|
| Main menu | 59.9 | |
| Battlefield, items Very High | 59.9 (worst 2 s: 58.9) | 7.0 / 4.2 / 5.8 |
| Final Destination, items Very High | 59.9 (worst 59.4) | 8.0 / 4.6 / 6.5 |
| Pokémon Stadium, items Very High | 59.9 (worst 59.0) | 8.4 / 5.0 / 6.9 |
| Fountain of Dreams | 59.9 | 10.4 / 7.6 / 11.1 |
| Fountain of Dreams, items Very High | 59.9 | 11.5 / 7.7 / 10.9 |
| All 29 stages once, all fighters in turn, items Very High | 28 at 59.71-59.94, Kongo Jungle 57.2 (58.4-58.5 in earlier runs) | the longest: 13.8 / 8.6 / 12.1 |
| Three cores (`core3=0`), Auto = 30, Fountain of Dreams, items Very High | 30.0 | |
| Safe Start (three cores, no plug-in features), same | 29.9 | |

In that v1.0/v1.1 `vitaGL` baseline, the Kongo Jungle match had about seven seconds in which the GPU needed 17–18 ms a picture due to the full-screen Cloaking Device copy (replaced in v1.2 by a tight sub-rect capture). True stock 444 MHz has never been measured on hardware. From the start of the process to the start of the game (v1.0/v1.1): 3.3 s.

## Logs And Diagnostics

- `ux0:data/melee-hd/melee-hd.log`, previous run in `melee-hd.log.prev`. Release builds log at info level.
- Crash dumps: `ux0:data/psp2core-*.psp2dmp`.
- Shader-pack lines (`shaderpack: ...`) are described in SHADERPACK.md.

## Online

- **Netcode:** delay-based lockstep (`platforms/vita-hd/net/`), input delay **Auto** or **1–6 frames** (parity across both HD Settings → Gameplay and Online → Settings; Auto starts at 1f on LAN / 2f online with a 1f floor under 22 ms RTT), Low-Lag Queue Drain, dedicated Core 2 UDP receive/IO threads (`WMM Voice` QoS, 50 ms Wi-Fi PSM keepalive), X25519 key exchange and XChaCha20-Poly1305 per session, STUN hole punching with a Cloudflare TURN relay fallback and AEAD-verified TURN → direct P2P upgrade. Every networked match forces Unlock All, Frozen Stadium, Tap Jump On, Right Stick Smash, and 100% Camera Zoom so differing saves or local settings can't desync. Visual/audio skins and HD textures stay allowed everywhere; stage and gameplay mods disable Ranked/Quick Join and auto-verify matching hashes in Rooms, Direct Connect, Same Wi-Fi, and Nearby.
- **Connection loss:** sleep, a trip to the LiveArea or a lost link ends the match with a plain "Connection lost"; there is no resume in 1.0. In 3-4 player sessions a player who leaves sends a BYE (unacknowledged input frames flushed first, re-sent for 1.5 s; a player missing a gone player's last frames asks the others to relay them) and the rest carry on.
- **Results to the service:** `hdnet_game.c` watches every lockstep end: desync reports code 2 plus an automatic problem report, connection lost 4, a confirmed ranked forfeit 5 (leave with `forfeit:true`), a plain local leave nothing. `HDNET_PROTO 2` and build header `4d4c48440005` never pair with 1.0.0 builds; the frame checksum also covers RNG state, Nana, shield HP, items and the match timer. Release builds contain no `HDNET_TEST_*` names.
- **Ranked:** quitting a set on purpose is recorded as a loss; a dropped connection doesn't count against either player, but frequent disconnecting is flagged. Desyncs are not charged to either player. Ranked forces the Standard (4:3) offscreen test (`wide=0`) for every console in the match.
- **Saves:** Memory Card writes are deferred while a networked session runs and flushed when it ends; the card is also flushed on suspend.
- **Service:** `melee.psvita.dev`, a Cloudflare Worker with a SQLite Durable Object (separate repository). What it stores: PRIVACY.md.

## Version 1.3 Changes

- **Crash a few seconds after start-up (stack overflow on the display queue's thread).** `sceGxm` runs the display queue's callback (`DisplayCb`, `gxm_core.cpp`) on a system thread with a 4 KiB stack. In 1.2 that callback called `melee_bootui_present_filter`, which also counts shown pictures for the launch guard; the 300th count deletes `launch_guard.txt`, and newlib's `remove()` needs about 5.4 KiB of stack for its path buffers (`__realpath`, `__resolve_path`). The render thread counts the same pictures, so whether a start crashed depended on which of the two threads made the 300th count. The callback now reads one flag (`melee_bootui_owned`); the counting and the file stay on the render thread, as in 1.1. The callback no longer logs either. `tests/test_display_thread.py` keeps files, logs and printf out of that thread. Confirmed on a PS Vita: with the early switch-off described below blanked out, 1.2 crashed on 3 of 3 starts, each time before the 300th picture was logged, and the first crash dump has thread `SceGxmDisplayQueue`, a 0x1000-byte stack and the stack pointer 1,344 bytes below its end, inside `remove()` called from `melee_launch_guard_frame`.
- **Why the 1.2 checks missed it:** most test runs set `MELEE_SAFE_START=0`, which switches the launch guard off. In the others the console's own power message at boot (`power_thread`, `clocks.c`) arrived about 100 ms before the loading screen was up and was taken for a deliberate exit, which also switches the guard off. Either way the 300th count never came. On a console where the loading screen is up first, the guard stays on. That early switch-off is still there in 1.3: it does no harm, but Safe Start can't notice a failed start on such a console.
- **Rumble was the wrong way round** (all versions): `pad.c` compared the game's motor command with 2 (`PAD_MOTOR_STOP_HARD`, sent while idle) instead of 1 (`PAD_MOTOR_RUMBLE`). `tests/rumble_cmd_test.c`.
- **A guard, not a fix for anything seen:** `Camera_800307D0` returns "no edges known" when there is no match camera. No scene is known to ask without one.
- The simulation is unchanged, and so is the network build id: 1.0 to 1.3 play together.

## Version 1.2 Changes

- **Direct-`sceGxm` rendering engine (`platforms/vita-hd/gxm/`):** replaces `vitaGL` completely (**0 `vitaGL` symbols**), resolving hardware `2×`/`4×` MSAA in-tile directly to the display surface (0 ms display pass, ~55–61 MB free CDRAM measured on 4-core/498 MHz hardware). Edge Smoothing runs when Anti-Aliasing is Off (`1×`) and shows as `OFF (MSAA)` with `2×`/`4×` MSAA. Ships the `app0:shaderpack/melee-hd.gxp` (`MLHG`) shader pack with resilient runtime cache (`gxm_shaders.gxc`), 1-byte `U8_R` direct shadow passes, MP4 SGX543 HSR / alpha-test (`discard`) and blend elimination, hardware anisotropic filtering, and a tight sub-rect Cloaking Device capture on Kongo Jungle.
- **Stock-444 / 3-core adaptive 60 FPS:** `pace.c` and `menu_cadence.h` (`melee_menu30_picture_ex`, match hysteresis `90` / `60` / `10`) enable adaptive 60 FPS on Auto for ARM >= 420 MHz without a fourth core or overclock, keeping light/medium scenes and 1v1 at 60 FPS while stepping overloaded 4-player matches down smoothly to an even 30 FPS (full 60 Hz game speed).
- **Controls overhaul (`settings.bin` v4, per-port PS TV layouts):** L/R and X/Y twin rules, duplicate bindings, remappable match D-pad, 4-zone rear touch (`TL`/`TR`/`BL`/`BR`) with debounce (`Fast 1f` / `Balanced 2f` / `Safe 3f`), Short Hop / Full Hop / Light Shield Mod / Shield+Jump Grab (`Off` / `Grab` / `JC Grab`), stick curves, independent C-Stick deadzone/reach, Vanilla + UCF shield-drop and wavedash diagonal notches, DS3/DS4 Trigger Mode and Trigger Click, offline-only Tap Jump and Right Stick Tilt, per-port PS TV layouts (`P1`–`P4` with per-port Restore Defaults), handheld Extra Controllers routing, Live Stick & Trigger Visualizer, and 2-step Apply & Restart.
- **Netcode responsiveness (100% wire-compatible with 1.0/1.1):** Online Delay `Auto / 1–6` parity across both HD Settings → Gameplay and Online → Settings, fixed auto-delay ratcheting (1f LAN / 2f online start, 1f floor < 22 ms RTT), Low-Lag Queue Drain, fractional-credit time-sync pacing, dedicated Core 2 UDP receive/IO threads, async UPnP/NAT-PMP, 180 ms hole-punch burst, and AEAD-verified TURN → direct P2P upgrade.
- **Drop-in mods & direct `.dds` HD texture packs:** `ux0:data/melee-hd/mods/` (with `uma0:` and legacy `overlay/` fallback, up to 2,048 files / 2 GiB each via an 8-FD LRU pool, flat audio auto-mapping) and automatic online classification/hash-matching; `vgx_hdtex.cpp` scans `ux0:data/melee-hd/textures/` and falls back to `uma0:data/melee-hd/textures/` when absent or empty, supporting zero-recompression BC1/DXT1 and BC3/DXT5 `.dds` reads (32 MiB `.png` / 64 MiB `.dds` per-file caps, max `2048×2048` on Vita with automatic 4K/8K top-mip skip, sibling `.png` fallback for BC7 `.dds`). Holding **L + R** at boot bypasses `mods/` and HD textures for that launch even if enabled in `config.txt` (without modifying `config.txt` on disk).

## Version 1.1 Changes

- **Touch in the menus** (`src/melee/mn/mntouch.c`): a tap never changes the game's state by itself. It becomes d-pad steps, stick movement and button presses on the local pad, at the end of `PADRead`, so sounds, rules and lockstep sessions work as with a pad in the hand. List pages register their rows and prompts each frame; the character and stage select steer the hand to the finger and press there, allowing for the input delay of a networked session. A press or a stick movement on the pad cancels it. The last eight touch samples are read, so a short tap isn't lost at Frame Rate 30. Option: `touch_off` in `settings.bin` (a byte that was reserved).
- **READY TO FIGHT in the one-player character selects:** the original draws that bar for Versus only.
- The simulation is unchanged, and so is the network build id (`4d4c48440005`): 1.0 and 1.1 play together.

## Version 1.0 Changes

The first release. Engineering summary:

- **Platform:** native Vita platform layer (`platforms/vita-hd/`): disc layer with RAM cache and data overlay, per-file Memory Card with crash-safe replace and `.gci` interchange, AX audio mixer, hardware JPEG THP movies, Boot UI (loading, first start, error screens), title-art generator, keep-awake, sleep/resume recovery (clocks, audio port, disc handles, fourth-core re-proof, network links).
- **Renderer:** VGX HD renderer with fixed `960×544` EFB, MSAA, Edge Smoothing, Fountain of Dreams reflections and bump mapping, widescreen with Wide HUD, experimental Dolphin PNG texture packs; textures with one power-of-two side that ask to repeat are enlarged once to power-of-two sizes so they repeat as GX does (the Vita's GPU repeats only power-of-two textures; `GXV_NPOT_WRAP=0` brings back the old clamp).
- **Performance:** display-locked pacer with one-picture catch-up (max 2 ticks per picture at 60, 3 at 30; stall forgiveness), fixed render size in every mode, fourth-core proof with threads placed per CORES.md and parallel fighter animation (`core3_anim`), dual-compiler PGO (GCC + Clang ThinLTO + hot-section ordering), 4-slot fog linear cache, NEON memory copy and fill routines, audio mixing beside the back end on core 1 (core 2 without the fourth core), 3,650-record shader pack (gen 3), and background compilation of unseen effect and item shaders with a look-alike (`GXV_ASYNC_SHADERS=1`, `GXV_MISS_STANDIN=2`, worker isolated to newlib's C heap on Cores 1–2 via `--wrap=vgl*`).
- **Controls:** per-device default layouts (PS TV: L2/R2 analog shields, R1 Z, L1 held light shield, SELECT for HD Settings; handheld "Brawler": Square A, Cross X, Triangle Y, Circle B, L Z, R R-shield, SELECT L-shield, where a SELECT tap in a paused match opens HD Settings on release and SELECT held with R/A/START is the quit combo's L) with handheld Default / Classic (the pre-Brawler layout) / Competitive / Rear Grab and PS TV Default / Swapped Face presets; on a handheld every scene outside a match (and HD Settings over a pause) reads fixed menu buttons (Cross A, Circle B, Square X, Triangle Y, L/R, SELECT Z: `pad_mapping.h` `melee_vita_pad_mapping_menu_handheld`, switched by the scene loop through `pc_bootui_scene`); `control-settings.bin` version 4 moves an unchanged old default to Brawler and keeps custom layouts (also reads the 24-byte padded version-3 files that 1.0 candidates wrote and then refused), START + SELECT at boot resets the layout, one global rumble strength, Melee stick range, gates, snap and snapback filter, UCF.
- **Gameplay options:** Unlock All as a read-time override (unlock predicates answer true; the save's unlock bits, the "all characters / all clones / Sound Test" trophy checks and the feature-unlock entries 0x16, 0x18, 0x1B–0x1D are left alone), Frozen Stadium, C-Stick in 1P (Classic, Adventure, All-Star, Event, Training, Target Test, Home-Run, Multi-Man; replaces the 1P C-stick camera).
- **Online:** Ranked best-of-three with stage striking and Glicko-2, rooms for 2–4 players with rotations, connect codes, friends, quick chat, ping HUD, Relay Only, LAN with Direct IP and optional 4-digit room codes (part of the link key, with a limit on tries), Nearby ad-hoc.
- **Launch hardening:** Safe Start, crash-log copies, a save index that is never wiped (an unreadable index moves to `card.index.bad-N` and is rebuilt from the `.gci` copies in `save/export`, else the card goes read-only with a screen), recoverable disc read errors (the movie reader drains cancelled reads before freeing buffers), case-insensitive `.iso`/`.gcm` detection for `disc_root`, FST depth and path-length checks, a low-space warning, and a wrong-revision screen that says the disc is unsupported.
- **Frame Rate and menus:** Auto / 60 / 30, a 60 Hz pad latch at 30, steady-30 menus and results, the exact fog cut (see Frame Rate above).
- **Threads:** front-end split off by default, Core 3 fighter worker also splitting one-on-one matches, kubridge calls guarded, hardware JPEG decoder buffers in phycont (CDRAM only as fallback).
- **Release hygiene:** release builds accept only allowlisted `config.txt` keys (the four recovery switches included); kubridge calls are guarded; logs at `melee-hd.log`.
