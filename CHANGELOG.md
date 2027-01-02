# What's New

## Version 1.4 — January 2, 2027

Fixes for things you reported, and a lot of polish we found while we were in there.

### Online

- **You can type online again.** In 1.2 and 1.3 the keyboard never appeared, so you couldn't pick a name, sign in, add a friend, join by code or chat, and had to restart the game. Melee HD now has its own on-screen keyboard. Use the touch screen or the buttons; the Vita's own keyboard is one tap away.
- **A short Wi-Fi drop no longer ends your match.** The game waits up to 15 seconds for your Wi-Fi to come back and then carries on where you were. The message on screen now says whether it's your Wi-Fi or who you're waiting for.
- **See who's around.** The bar at the top of the Online screen shows players online, players searching, players in a match and the public rooms you can really join. Private rooms are no longer counted as open.
- **Inviting friends.** Press **R** in your room to invite a friend. An invite no longer has to be caught within five seconds: it waits in your friends list.
- **A friends list that behaves.** Your cursor stays on the same player when the list changes, and Accept, Block and Remove wait for the answer and tell you if it didn't work. Every request is listed, blocked players have their own tab with **Unblock**, recent players no longer disappear, and you can clear your status.
- **Connect codes are easier to type.** KIRA482 works as KIRA#482, and hanging up a call really hangs up.

### Gameplay

- **The Ice Climbers are back in Adventure mode.** On Icicle Mountain they never showed up, so the clock ran out and the stage started over (GitHub #2). They now drop in 52 seconds after the start, as they should. Climbing fast also moves the mountain along faster again.
- **Coin Battle works properly.** Coins could hardly ever be picked up. Now you get them when you touch them.
- **The game knows which move you used.** It often read the wrong move, which threw off end-of-match bonuses, attack records and details of a few special moves. That's now as in the original.
- **A possible crash fixed.** In the one-player modes, an enemy dropping a trophy could upset the game's memory.
- **See the hitboxes in Training.** Pause in Training, press **SELECT** (**L + R + SELECT** on the Classic layout) and turn on **Show Hitboxes** under **Gameplay**.
- **UCF was already there.** One of you asked for the Universal Controller Fix (reliable dash backs and shield drops). It has been on since 1.0: **Options → HD Settings → Gameplay → UCF**. It now has its full name there.

Online, the fix for reading moves is used when everyone in the match has 1.4. With an older version in the match, everybody plays by the old rules so the consoles stay in step.

### Smoother play

- **More room in busy matches.** Getting each picture ready takes up to a quarter less time (on Fountain of Dreams), so there's more to spare when everything happens at once.
- **Fewer hitches in a match.** More of what a match needs is loaded and prepared before it starts, including the results screen and the fighters Kirby can copy.
- **The results screen holds 60 FPS.** It no longer draws fighters nobody can see, which was about two thirds of its work.
- **Lighter Edge Smoothing.** With Anti-Aliasing off and Edge Smoothing on, a picture now takes the Vita less than half the time it did (7 ms instead of 16 on Battlefield), and there's no pause the first time it's used.
- **Fewer drops to 30.** On Auto, one slow moment no longer sends the game to 30 FPS; it takes two slow seconds.

### Picture and sound

- **Smoother edges by default.** **Auto 60** now plays with `4×` anti-aliasing instead of `2×`. On our Vita (500 MHz, fourth core on) **all 29 stages** ran at 59 to 60 FPS, with four computer players and items on Very High: 21 of them at `4×`, and the eight heaviest went to `2×` by themselves. **Max Quality** really uses `4×` now too; in 1.2 and 1.3 it quietly went back to `2×`.
- **Kirby's hats look right.** The ones from Captain Falcon, Ganondorf, Donkey Kong, Jigglypuff, Mewtwo and Falco had wrong or missing parts.
- **Pokémon Stadium's big screen** shows the right names again, and the tournament bracket is framed properly.
- **Your music volume stays put.** If you turned the music down in **Options → Sound**, the next track went back to full volume. It now keeps your setting.
- **The Hammer and Starman music** no longer stutters in online matches, and no longer plays twice when the game runs at 30.

### Everyday use

- **Coming back from the LiveArea or sleep pauses your match** (offline), so you don't return to a lost stock. The picture can no longer stay frozen, and time spent away no longer counts as "stuck" on the loading screens.
- **Plugging in the charger** can no longer freeze the picture for a few seconds or end an online match.
- **Your Vita no longer falls asleep** while you watch the computer players fight (for up to ten minutes; the screen may still dim).

Your saves, settings and button layouts stay as they are. 1.4 plays online, Same Wi-Fi and Nearby with 1.0, 1.1, 1.2 and 1.3.

Technical details: [docs/TECHNICAL.md](docs/TECHNICAL.md#version-14-changes)

## Version 1.3 — December 29, 2026

The crash fix. If 1.2 closed on you a few seconds after it started, this is the update to get. Just install it over the old one.

- **Fixed the crash shortly after start-up.** On some starts, 1.2 closed itself a few seconds after the loading screen, often around the intro or the first menus. The part of the game that puts pictures on the screen was given a job too big for it.
- **Fixed controllers that wouldn't stop rumbling.** A DualShock 3 or 4 on a PS TV, or paired to a handheld with a plug-in, could buzz from the moment the game started and go quiet when it should have rumbled. Rumble now follows the game.

Your saves, settings and button layouts stay as they are. 1.3 plays online, Same Wi-Fi and Nearby with 1.0, 1.1 and 1.2.

The first start after a 1.2 crash may show a **Safe Start** notice. That's normal, and the start after it goes back to your usual settings.

Technical details: [docs/TECHNICAL.md](docs/TECHNICAL.md#version-13-changes)

## Version 1.2 — December 29, 2026

Plays online, Same Wi-Fi and Nearby with 1.0 and 1.1. Your saves, settings and button layouts migrate automatically.

### Custom Direct-`sceGxm` rendering engine

- **Native `sceGxm` renderer.** Replaces `vitaGL` completely (zero `vitaGL` symbols) with a custom Direct-`sceGxm` rendering engine built for the Vita GPU.
- **0 ms direct display pass & Edge Smoothing.** Hardware `2×`/`4×` MSAA resolves in-tile directly to the display surface (0 ms display pass), leaving ~55–61 MB of free CDRAM (measured on 4-core / 498 MHz hardware at native `960×544` `2×` MSAA). Because hardware MSAA resolves straight to the display, **Edge Smoothing** is active when Anti-Aliasing is set to **Off** (`1×`) and shown as disabled (`OFF (MSAA)`) when Anti-Aliasing is **2×** or **4×**.
- **Faster GPU pipeline & cleaner effects.** Adds the `melee-hd.gxp` (`MLHG`) shader pack and resilient runtime shader cache, 1-byte `U8_R` direct shadow passes, MP4 SGX543 HSR / alpha-test (`discard`) and blend elimination, hardware anisotropic filtering, and a tight sub-rect Cloaking Device pass on Kongo Jungle.

### Controls & Smash mechanics overhaul

Built from community and DM feedback — see [CONTROLS.md](CONTROLS.md) for the full guide:

- **Smarter button layouts.** The L/R twin rule lets you unbind a second shield and free `SELECT`; duplicate bindings are now allowed; D-pad directions can be remapped in matches; and rear touch now supports 4 zones (`TL`, `TR`, `BL`, `BR`) with configurable debounce (`Fast 1f` / `Balanced 2f` / `Safe 3f`).
- **New online-safe actions.** Optional one-button **Short Hop** (1-tick), **Full Hop** (9-tick), **Light Shield Mod** (hold with L/R for analog light shield), and **Shield + Jump Grab** (`Off` / `Grab` / `JC Grab`).
- **Sticks & triggers.** Adds analog stick response curves (`Linear`, `Smooth`, `Precise`, `Fine`), independent **C-Stick Dead Zone** and **C-Stick Reach**, Vanilla + UCF `(±57, -55)` shield-drop and wavedash `(±76, -24)` diagonal notches, plus DS3/DS4 **Trigger Mode** (`Analog + Click` / `Digital Only` / `Analog Only`) and **Trigger Click** hard-press threshold (`120–240`).
- **Offline Smash mechanics.** Adds **Tap Jump** (`Off` / `On`) and **Right Stick** (`Smash` / `Tilt`) toggles for offline play (automatically locked to Melee standard online).
- **Multi-controller & quality of life.** Per-port PS TV layouts (4 independent slots `P1`–`P4`, with per-port Restore Defaults), handheld **Extra Controllers** routing (`Auto` / `Mirror P1` / `Own Players`), a **Live Stick & Trigger Visualizer**, safe 2-step **Apply & Restart**, and seamless migration from v1.0/v1.1 settings.

### Faster online multiplayer response times

- **100% wire-compatible with 1.0 and 1.1.** Fixed auto-delay ratcheting; matches now start at **1 frame** on LAN and **2 frames** online, with a **1-frame floor** under 22 ms RTT.
- **Lower input lag & steadier pacing.** Adds **Online Delay** (`Auto`, `1–6` frames — with full parity across both **HD Settings → Gameplay** and **Online → Settings**) and **Low-Lag Queue Drain**, paired with smooth fractional-credit time-sync frame pacing.
- **Dedicated network threads & faster NAT traversal.** Dedicated Core 2 UDP receive/IO threads with `WMM Voice` QoS and 50 ms Wi-Fi PSM keepalive, async UPnP/NAT-PMP port mapping, a fast 180 ms hole-punch burst, AEAD-verified TURN → direct P2P upgrade, LAN IP deduplication with a 64-entry ban ring, and latency-dominant server matchmaking improvements.

### Drop-in mod & HD texture support

- **Drop-in mods.** Drop files into `ux0:data/melee-hd/mods/` (or `uma0:data/melee-hd/mods/`, with legacy `overlay/` fallback) — up to 2,048 files / 2 GiB each via an 8-FD LRU pool, plus flat `.hps`/`.ssm`/`.sem` music auto-mapping. See [MODS.md](MODS.md).
- **Direct `.dds` HD texture packs.** Checks `ux0:data/melee-hd/textures/` first and falls back to `uma0:data/melee-hd/textures/` when absent or empty. BC1/DXT1 and BC3/DXT5 `.dds` packs load with zero recompression via header-only `fseek` reads (per-file limits: **32 MiB `.png`**, **64 MiB `.dds`**; capped at `2048×2048` on Vita with automatic 4K/8K top-mip skipping), plus automatic sibling `.png` fallback for BC7 `.dds` packs.
- **Safe Start & online guardrails.** Holding **L + R** at boot bypasses `mods/` and HD textures for that launch (even if `MELEE_MODS=1` or `GXV_HDTEX=1` is set in `config.txt`, without modifying `config.txt` on disk), while automatic crash-recovery Safe Start still respects explicit `config.txt` overrides. Visual/audio skins and HD textures work everywhere including Ranked; stage and gameplay mods disable Ranked/Quick Join and auto-verify matching hashes in Rooms, Direct Connect, Same Wi-Fi, and Nearby.

### Stock 444 MHz / 3-core support

- **Adaptive 60 FPS on stock clocks.** On **Auto**, **4-core / 498–500 MHz** consoles (PSVshell + CapUnlocker) stay uncapped at 60 FPS across matches. On **stock 444 MHz / 3-core** consoles (no overclock, no 4th core, no kubridge), **Auto** now runs adaptive 60 FPS (`menu_cadence.h`: targets 60 FPS and only steps smoothly to 30 FPS if a scene sustains dropped frames). Verified directly on physical Vita hardware at **442 MHz measured ARM / 222 MHz GPU / 3 cores** (`960×544` `2×` MSAA, 4P + Items Very High): **59.8–59.9 fps** Battlefield, **59.7–60.0 fps** Final Destination, **59.9–60.0 fps** Pokémon Stadium, **59.6–60.1 fps** Kongo Jungle, and **58.0–60.0 fps** Fountain of Dreams (0 step-downs to 30 fps).

### Community bug fixes

- Fixed Stage Select zoomed/off-screen camera after VS matches and Training (GitHub #1).
- Fixed the Name Entry overlay persisting over VS menus.
- Fixed 3–4 player online CSS/SSS leaver handling and 2v0/1P pruning.
- Fixed first-run analog stick sampling and Left Stick dropping to digital-only after closing the Vita system keyboard (room chat / name entry) or Wi-Fi/Nearby dialog.

## Version 1.1 — December 27, 2026

- **Tap to play.** On a handheld you can now use the touch screen from the title to the results: menus, rules, HD Settings, the online screens, fighters, computer players, stages. Matches still use the buttons. **HD Settings → Controls → Touch in Menus** switches it off.
- **"Press START" in single player.** Once you've picked your fighter, Classic, Adventure, All-Star, Training and the other one-player modes now show the same **READY TO FIGHT / PRESS START** bar as Versus.
- Plays online, Same Wi-Fi and Nearby with 1.0. Your saves and settings stay.

## Version 1.0 — December 27, 2026

All of Melee, native on the Vita.

### Smoother play

- **Normal game speed.** The game stays in step with the screen. In heavy moments it may skip showing a picture instead of slowing your match.
- **Frame Rate option.** **Auto** (the default) gives 60 with a 500 MHz overclock and the fourth core, and a steady 30 without. You can also pick 60 or 30 yourself.
- **Quick menus.** Menus answer straight away.
- **Less waiting on graphics.** Most graphics come ready inside the download. Something new can still cause a short pause, or an effect or item can appear a moment late, while the Vita builds it. It is then saved for next time.

### Better picture

- **`960×544`** with smoothed edges, an **Edge Smoothing** slider you can change mid-match, and sharper floors.
- **True widescreen.** **Wide + HUD** fills the screen everywhere; **Wide** keeps the original layout on screen; **Standard** is Melee's own 4:3.
- **Camera Zoom** for offline play, from 85% to 135%.
- **Fountain of Dreams** keeps its reflections.
- **Patterns repeat as they should.** Brinstar's platforms show their lights again, and small details such as an item's face are drawn: textures the Vita couldn't repeat now repeat like on the GameCube.
- **Your own LiveArea art**, made on the Vita from your disc's title screen.
- **HD texture packs** (experimental).

### Controls and gameplay

- **Four ways to play together.** Online (ranked, rooms for 2–4 players, connect codes, friends), Same Wi-Fi, Nearby (experimental) and up to four controllers on PS TV.
- **Fair online play.** Quitting a ranked set counts as a loss, a dropped connection does not, and ranked uses the 4:3 stage edges for everyone.
- **Analog sticks and triggers that match the original pad**, a button layout screen with presets, and rumble on DualShock 3.
- **Comfortable handheld layout:** Square attacks, Cross and Triangle jump, R shields, L grabs. The GameCube-style layout is one press away.
- **Rules your way:** UCF, Frozen Pokémon Stadium, Unlock All and C-Stick in single player.
- **Pause and tweak.** Press **SELECT** in the pause menu to open HD Settings.

### Under the hood

- Saves and settings are written with a backup copy and can be exported.
- **A memory card that doesn't answer can't cost you your save.** The game leaves your files alone, tries again, and tells you before it uses an older copy. An older save index can't hide a newer save, and your online account is protected the same way.
- Sleeping and waking the Vita is handled, and the screen stays on while loading.
- **No more endless "Loading" after disc read errors.** You can keep choosing **Try again** until the read works.
- Changing the Vita's clock no longer ends an online match.
- **Safer online play.** Every pair of players has its own key, and one console can't pose as another. Names and messages from outside are cleaned before they're shown.
- **Room codes for Same Wi-Fi and Nearby.** Host a room with a 4-digit code and only friends who type it get in. The host can also remove a player before the match.
- **Steadier rooms of three and four.** Somebody can leave, even the host, and the others play on. Luigi's first aerial Cyclone can't put two consoles out of step.
- **Smoother on uneven Wi-Fi.** The automatic input delay now covers networks that deliver in bursts.
- **Safe Start:** hold **L + R** while the game starts.
- New loading screens with clear progress.

The engineering list is in [docs/TECHNICAL.md](docs/TECHNICAL.md#version-10-changes).
