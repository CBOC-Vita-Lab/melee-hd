# Known Issues

Melee HD plays great, but a few things are still being worked on. If you hit something that isn't here, please [open an issue](https://github.com/CBOC-Vita-Lab/melee-hd/issues) with `ux0:data/melee-hd/melee-hd.log` (and `melee-hd.log.prev` if you've restarted since), any `ux0:data/psp2core-*.psp2dmp` crash dump, your console (Vita 1000, 2000 or PS TV) and whether you use PSVshell and CapUnlocker. Check the log for anything personal first, and never attach game files.

## Fixed In 1.4

- **Adventure mode couldn't get past Icicle Mountain (1.0 to 1.3).** The Ice Climbers never appeared. They do now.
- **Coins in Coin Battle could hardly ever be picked up (1.0 to 1.3).**
- **The keyboard never appeared in the online screens (1.2 and 1.3),** so nobody could sign up, add a friend, join by code or chat, and only a restart got you out. The game now has its own.

## Fixed In 1.3

- **1.2 could close a few seconds after it started.** If a newer version still closes on you, please send us the crash file (see above): it tells us exactly where it stopped.

## Performance

- **The busiest scenes can dip.** Four players with many items on screen is the heaviest case. The game skips showing a picture now and then rather than slowing down.
- **Short pauses are possible** just after a match loads, or the first time something new is drawn. An effect or item can also appear a moment late that first time while the Direct-`sceGxm` shader cache saves it for future runs.
- **Stock 444 MHz / 3-core consoles use adaptive 60 FPS on Auto.** Light/medium stages and 1v1 run at 60 FPS on stock clocks, dropping smoothly to 30 FPS (two game steps per picture) on heavy 4-player stages. A 500 MHz overclock and the fourth core (PSVshell and CapUnlocker) keep **Auto** uncapped at 60 FPS everywhere. You can force 60 or 30 in HD Settings.
- **Some busy screens outside matches run at 30** on Auto.
- **Anti-Aliasing starts at `4×` now.** If a stage is too busy for that, **Auto 60** takes it to `2×` by itself, so you may see edges get a little rougher once in a match. If a stage feels less smooth than before 1.4, set Anti-Aliasing to `2×`. **Max Quality** holds on to `4×` for longer, so it can be less smooth on the heaviest stages.

## Gameplay

- **The game starts over after a trip to the LiveArea.** One player told us about this, and we haven't been able to make it happen. The Vita itself closes a game in the background when another app needs its memory, and Melee HD can't prevent that. If it happens without opening anything else, please tell us your version and send the crash file (`ux0:data/psp2core-…`).
- **Unlock All doesn't change your save.** It's read-only: it opens everything while it's on and never writes those unlocks, so your Memory Card keeps your real progress. Unlock events (challenger fights and "unlocked" messages) are suppressed while it's on, so turn it off if you want to unlock fighters and stages the original way. Records, trophies and play time you earn still save. Online and Same Wi-Fi matches always use Unlock All so every console has the same roster; your save isn't changed.
- **Wide modes widen the screen edges.** Offline, Wide and Wide + HUD move the off-screen bubble and boundary to match the 16:9 view. Pick Standard for the GameCube's 4:3 limits. Online rooms use the room's setting for everyone, and **Ranked always uses the 4:3 limits** so every console plays by the same rules.
- **Exported saves don't load in Dolphin.** You can move saves between Vitas (see [INSTALL.md](INSTALL.md#saves)), but `.gci` files from Melee HD don't work in Dolphin, and GameCube or Dolphin saves can't be imported yet. Melee HD refuses them safely and renames them to `.gci.unsupported`; your save isn't touched.
- **Some display settings need a restart.** Performance Mode, Anti-Aliasing and Texture Sharpness apply after a restart: use the **Apply & Restart** option in HD Settings (or press **START** twice) to save and relaunch cleanly.
- **HD texture packs and drop-in mods have memory limits.** Direct BC1/DXT1 and BC3/DXT5 `.dds` packs load with zero recompression (max `2048×2048` on Vita, with automatic top-mip skipping for 4K/8K `.dds` packs); BC7 `.dds` textures are not natively supported on the Vita GPU and require a sibling `.png` fallback (or conversion to DXT5). Individual files over **32 MiB per `.png` file** or **64 MiB per `.dds` file** are skipped, live HD textures stay within a 48 MiB GPU budget (oldest textures drop back to disc originals), and very large `.dat` mods (over 4 MiB) can pressure GameCube `MEM1` in 4-player matches. See [MODS.md](MODS.md).
- **Not every screen takes taps.** Name entry, name tags, the item and random stage switches, sound and rumble settings, Event Match, records, snapshots, the trophy screens and the pause menu need the buttons (on most of them a tap on the page's name still goes back).
- **Not included:** rollback netcode, Slippi `.slp` replays, online spectators, PAL, Japanese or USA 1.00/1.01 discs, and code mods such as 20XX, Akaneia, UnclePunch or Gecko codes. Data-only file swaps and HD textures work through `ux0:data/melee-hd/mods/` (`uma0:data/melee-hd/mods/`, legacy `overlay/`) and `ux0:data/melee-hd/textures/` — see [MODS.md](MODS.md).

## Online And Local Play

- **Netplay is delay-based, not rollback.** Both consoles wait for each other's inputs a few frames ahead (Auto, or 1–6 frames). A bad connection shows as a short pause, not a jump. In networked matches both consoles stay in step, so a slow moment is a brief slowdown rather than skipped pictures. Play in your region, close to the router, or wired on PS TV.
- **How the automatic delay recovers.** When the connection stutters, Auto adds one frame of delay at a time. Once it has been calm for about two seconds it takes one frame off again, then the next. If the connection keeps stuttering it waits longer before each step down, up to about seven seconds, so the delay doesn't bounce. Prefer it constant? Pick 1–6 frames in **Online → Settings → Input Delay**.
- **Sleep or a longer Wi-Fi drop ends a networked match.** In a running match the game waits up to 15 seconds for your Wi-Fi to come back. If it stays away, or the Vita sleeps or goes to the LiveArea for longer than the others wait, the match ends with "Connection lost". There's no way back into that match yet. In three- and four-player matches the others carry on when one player leaves, the host too: the next player then picks the stages.
- **Ranked:** quitting a ranked set on purpose counts as a loss. A dropped connection doesn't count against you, but players who disconnect often are flagged. If the two consoles ever disagree about what happened (a desync), the match shows **DESYNC**, a problem report is sent for you, and neither player is charged.
- **Saves wait until you're out of an online match.** While a networked session is running, the game holds back Memory Card writes and saves them when it ends.
- **Test builds from before 1.0 can't join.** Versions 1.0 to 1.4 play together online, over Same Wi-Fi and Nearby. When everyone in a match has 1.4, its fix for reading moves is used online too; with an older version in the match, everybody plays by the old rules. A player with 1.3 or older can't start watching a 1.4-only match that is already running.
- **An open Same Wi-Fi or Nearby room lets anybody nearby in.** Choose **HOST ROOM WITH A CODE** to keep others out, or pick a player in the room list to remove them before the match. Four digits stop uninvited guests, not an expert on the same network, so play on networks you trust.
- **Your opponent can see your IP address** in a direct match. Turn on **Relay Only** in Online → Settings to route through the relay instead (the free relay has a daily limit). See [Privacy](docs/PRIVACY.md).
- **Two-console testing is still growing.** Network play in this version was checked with one real Vita playing against a second console simulated on a computer, not yet between two real Vitas. Same Wi-Fi with 3–4 consoles, Nearby, three- and four-player online rooms and the relay have had little or no real-hardware testing. Nearby is handheld only and marked experimental. Reports are very welcome.
- **One controller per console** online and over Same Wi-Fi. Four-pad play is for offline matches (PS TV, or handheld with Bluetooth controllers via **Extra Controllers**).

## Install

- **PS TV storage.** The 1 GB internal storage can't hold the 1.46 GB disc image. Put it on a USB drive as `uma0:data/melee-hd/GALE01.iso` and the game finds it (see [INSTALL.md](INSTALL.md#ps-tv)).
- **PS TV picture.** Use 720p output, and the PS TV's Display Area setting if your TV cuts off the edges.
- **Wrong game version.** Only the USA 1.02 disc works; other versions stop at a screen that says so.
- **Plain ISO only.** `.rvz`, `.gcz`, `.ciso` and NKit files must be converted to a plain `.iso` (or extracted) in Dolphin first ([how](PREPARE-GAME.md)).
- **"Save data cannot be read right now"** means the memory card didn't hand over a file. Nothing has been changed. If you use an SD2Vita, check that the card is seated, then choose **Try again**.
- **"An older copy will be used"** means a save or settings file is damaged or missing, and the copy from the save before it is there. Your latest change may be gone. Choose **Exit** if you want to copy your files off first.
- **Saves aren't in Content Manager or PSN backups.** Copy `ux0:data/melee-hd/save/` yourself. If the save index is ever damaged, the game rebuilds it from your save files; if it can't, it tells you and stays read-only rather than wiping anything. Low free space and disc read errors (check your card, or copy the ISO again) also get their own screens.
- **A first start after an update can take a few minutes.** Upgrading from 1.0 or 1.1 builds the Direct-`sceGxm` (`MLHG`) shader cache once, with a progress bar. A start that gets nowhere shows a "not getting anywhere" screen with **Keep waiting** and **Exit**.
- **Safe Start notice after a crash or an L + R hold.** A Safe Start notice appears after a crash, a force-closed start or an L + R hold, and the next start is normal (see below).
- **LiveArea art** is written to `ur0:appmeta/MLHD00001/` after your first visit to the title screen and shows after the LiveArea refreshes or the Vita reboots.

## If Something Goes Wrong

Add one of these lines to `ux0:data/melee-hd/config.txt` (create the file if it's missing) and start the game again:

| Line | What it does |
| --- | --- |
| `GXV_VITA_CLOCKS=0` | Leave the Vita's clocks alone (use this if your overclock plug-in fights with the game) |
| `MELEE_ARM_MHZ=444` | Don't ask for more than 444 MHz |
| `core3=0` | Don't use the fourth CPU core, even with CapUnlocker |
| `MELEE_SAFE_START=1` | Make every start a Safe Start (`0` turns the automatic Safe Start off) |
| `MELEE_MODS=0` | Turn off drop-in mods (`mods/` and `overlay/`) |
| `GXV_HDTEX=0` | Turn HD texture packs off |
| `MELEE_SHADERPACK_OFF=1` | Ignore the prepared graphics and build them on your Vita |
| `GXV_ASYNC_SHADERS=0` | Wait for new graphics to be built instead of showing effects and items a moment late |
| `GXV_FE_FAST=0`, `GXV_BE_PREP=0`, `MELEE_DPREP=0` (a line each) | Turn off the renderer's shortcuts if the picture ever looks wrong. Slower, so only to find out what helps |
| `MELEE_TITLEART=0` | Don't make LiveArea art from your disc |
| `disc_root=uma0:games/melee.iso` | Load the game from another place |

**Safe Start** turns the risky extras off for one start: drop-in mods, HD textures, the optional plug-in features, the fourth core, LiveArea art and the overclock. It happens by itself after one or two starts that didn't get as far as playing (automatic crash-recovery Safe Start still respects explicit `config.txt` overrides), and you can ask for it by holding **L + R** while the game starts; the loading screen says so. Holding **L + R** at boot bypasses `mods/` and HD textures for that launch (even if `MELEE_MODS=1` or `GXV_HDTEX=1` is set in `config.txt`) without modifying `config.txt` on disk. Three failed starts in a row and the game starts normally again so you're never locked out. If a start crashes, its log is kept as `melee-hd.log.crash`; after a crash while playing, `melee-hd.log.prev` is the one to attach to your report.

To reset HD Settings, delete `ux0:data/melee-hd/settings.bin` and `settings.bin.bak`. To reset the buttons, hold **START + SELECT** while the game starts (about half a second), or delete both `ux0:data/melee-hd/control-settings.bin` and `control-settings.bin.bak` (with only the first one gone, the old layout comes back from the second).
