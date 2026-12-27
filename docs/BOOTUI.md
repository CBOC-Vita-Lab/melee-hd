# Loading, first-run and error screens

What the player sees instead of black or a frozen picture. Code: `platforms/vita-hd/src/bootui.c` (pixels, portable), `bootui_ctl.c` (who owns the display, progress, stall detector; portable),
`bootui_vita.c` (CDRAM buffers, thread, start-up probes, glue). The host harness draws the same pictures: `MELEE_HOST_BOOTUI_SHOTS=<dir>` writes every screen as PPM.

- **Picture**: made at run time from the disc's own `opening.bnr` (96x32 banner) over a dark gradient; nothing of the game is stored or shipped. No banner: a plain "MELEE HD" title.
- **Boot screen**: up from the first moment of start-up (right after the disc is checked and mounted, a few ms) until the game runs its own pictures. It shows the **step in words** left of the bar
  ("Checking the game disc image...", "Starting graphics...", "Loading shaders...", "Starting the game...", "Loading menus and fighters...", "Almost ready..."), a **percentage** at the bar's
  right end (99 at most until the bar is full), and a detail line under it ("21 of 24 files", "38 shaders compiled so far"), on a soft dark panel (taller when a hint line shows) over the player's own title picture. After the boot, the loading screen names what loads from the cache file being read (Gr* "Preparing stage...", Pl* "Loading fighters...", Mn* "Loading menu...", Mv* "Loading movie...").
  The bar is a sum of **weighted steps** (`bootui.c k_weight`, seconds of a typical start with a shader pack, measured from the `[boot-t]` lines of the console log): a step's share of the bar is its
  share of the whole start, the bar creeps inside the step and an honest fraction (files read) lifts it; it never goes back and never stands still. Shader compiling is an overlay: the first shader a
  pack misses gives the bar a compile phase that follows the count (an estimate: 60 expected with a pack, 450 without one; never above 97 %); when no usable shader pack is found the screen says so at once
  ("the first start compiles shaders (a few minutes)").
- **Boot timeline** (every build's log): `[boot-t] +NNN ms: ...` lines (process time) for process entered, config read, clocks, disc check, disc mounted, banner, loading screen up, disc-cache preload
  queued, graphics start, shader packs loaded, game start, and one line per bar step with the bar's value; then `[bootui] game ready at`, `boot screen done at`. Release boot UI renders at full `960×544` over the disc title picture with a smooth scrim, anti-aliased proportional typography and a capsule progress bar.
- **Early preload**: the menu and fighter data the game asks for first (24 files, about 25 MB) is read into the disc cache on its own thread as soon as the disc is mounted, while the graphics start;
  DVDInit finds it queued (`MELEE_BOOT_EARLY_PRELOAD=0` restores the old order; `MELEE_DISC_CHUNK_KB` sets the read size, default 128 KiB: measured on the console, game ready after 4.74 s with 128 KiB reads, 4.97 s with 512 KiB, 5.28 s with 1 MiB, 5.81 s without the early preload).
- **No progress**: when nothing at all moves (no step, shader, file or picture) for 45 s (`MELEE_BOOT_SLOW_S`) the screen says "Waiting... 0:45 without progress" with a clock and a line pointing at the
  log; after 240 s (`MELEE_BOOT_STUCK_S`, below 20 = never) it shows "Melee HD is not getting anywhere" with the step it stood at: X keeps waiting (the clock starts again), O exits. The same watch covers a
  loading screen after the boot. Both are logged (`[bootui] no progress for`, `[bootui] STUCK`). Test hooks (not in release builds): `MELEE_TEST_BOOT_FREEZE_S=<s>` holds the start-up,
  `MELEE_TEST_SHADER_SALT=<n>` makes this a first start of the version (new pack ABI and card cache folder: every shader compiles).
- **Hand-off without flicker**: while the screen owns the display the renderer's present hook drops the game's pictures (`melee_bootui_present_filter`); the screen fades to black over 0.3 s and the
  first real swap replaces it. Pictures go out with `sceDisplaySetFrameBuf` + wait, double buffered, composed in cached memory (the Strikers port's lesson).
- **Stall screen**: after the boot, a stretch of 1 s (`MELEE_BOOTUI_STALL_MS`) without a game picture while no match runs (`pc_bootui_scene`, GS_VS / sudden death / training / camera VS) shows
  "Loading..." (or the step text the game sets with `melee_bootui_step_text`, e.g. "Preparing stage...") with an indeterminate bar, a clock after 6 s (or the shader count when shaders were just compiled); it fades in and out, stays at least 0.6 s. Never during a match. `MELEE_BOOTUI_STALL=0` turns it off.
- **Safe Start notice**: shown on the loading screen when Safe Start is on (L + R, a failed previous start, or `MELEE_SAFE_START=1`), with why and what was turned off (`melee_launch_guard_detail`).
- **Error screens** (modal, ✕ / ○, the default answer after 10 minutes, after 4 s for an unattended test run): no disc image, not a Melee image (game ID shown), wrong revision (unsupported; ✕ try anyway), damaged save index, low free space, a disc read error that survives the retries (check the card or copy the ISO again; Try again / Exit),
  save folder not writable (✕ play without saving), sound output refused (✕ continue without sound), shader compiler missing and no shader pack (✕ continue anyway), out of memory and fatal (OSPanic / OSFatal; log path shown).
- **Keep-awake**: while a loading picture is up the screen ticks `sceKernelPowerTick` once a second (`MELEE_COMPILE_AWAKE=0` off); an error screen never does (`melee_keep_awake_set_fatal`).
- `MELEE_BOOTUI=0` turns all of it off (errors then only reach the log).
