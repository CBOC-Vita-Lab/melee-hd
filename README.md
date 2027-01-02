# Super Smash Bros. Melee HD for PS Vita & PS TV

**Four stocks, no items, Final Destination.** Or put four players on Fountain of Dreams and crank the items up to Very High. That's how we tested it.

Melee HD runs natively on PS Vita and PS TV. Take a shot at your Target Test record on the bus, play a ranked set online, or grab three friends and settle it on the couch. No emulator, no streaming.

**[Download Melee HD](https://github.com/CBOC-Vita-Lab/melee-hd/releases/latest)** · [Install guide](INSTALL.md) · [Controls](CONTROLS.md) · [Mods & HD Textures](MODS.md) · [What's new](CHANGELOG.md) · [Leaderboard](https://melee.psvita.dev/leaderboard)

![Four players on Fountain of Dreams at 960×544, with the fighters reflected in the water](store/screenshots/fountain-of-dreams.png)

*Fountain of Dreams on PS Vita. Four players, reflections intact, [59.9 FPS on average](#performance).*

You'll need your own **GameCube USA 1.02 disc** (`GALE01`). No game data is included. [Get started](#install)

**New in 1.4:** faster, steadier, and a long list of fixes. [What's new](CHANGELOG.md)

- **Performance:** all 29 stages now run at 59 to 60 FPS with four players and items on Very High, Kongo Jungle included (about 57 before). Each picture is prepared up to a quarter faster, matches have fewer hitches, and the results screen holds 60.
- **Bug fixes:** you can type online again, the Ice Climbers show up in Adventure mode, you can pick up the coins in Coin Battle, Kirby's hats look right, and your music volume stays where you set it.
- **Improvements:** smoother edges by default (`4×` anti-aliasing), a short Wi-Fi drop no longer ends your match, a better friends list, hitboxes in Training, and your match pauses when you come back from the LiveArea.

Still on 1.2? Please update: it can crash a few seconds after start-up. 1.3 and later don't.

**New in 1.2:** custom Direct-`sceGxm` rendering engine (native `960×544` `2×` MSAA, 0 ms direct display pass), full controls & Smash mechanics overhaul, faster online multiplayer response times, drop-in mods & direct `.dds` HD texture packs, and adaptive 60 FPS on stock clocks. [What's new](CHANGELOG.md)

## Highlights

- **Native 960×544 Direct-`sceGxm` engine.** Hardware `2×`/`4×` MSAA resolves in-tile straight to the screen in widescreen or Melee's original 4:3 view.
- **60 FPS on Vita — including stock-clock adaptive 60.** Overclocked 500 MHz + 4-core consoles stay uncapped at 60 FPS; stock 444 MHz / 3-core consoles run 60 FPS on light/medium stages and 1v1, dropping smoothly to 30 FPS on heavy 4-player stages.
- **Four ways to play together.** Go online with lower input delay, share a Wi-Fi network, connect two nearby handhelds, or pair up to four controllers with a PS TV (each with its own button layout).
- **Drop-in mods & HD textures.** Add fighter skins, custom `.hps` music, stage/gameplay archives and Dolphin `.dds`/`.png` HD packs with automatic online desync protection. [Mods guide](MODS.md)

| [![A four-player match on Yoshi's Story](store/screenshots/yoshis-story.png)](store/screenshots/yoshis-story.png) | [![A fight on the main platform of Pokémon Stadium](store/screenshots/pokemon-stadium.png)](store/screenshots/pokemon-stadium.png) | [![Four fighters on Final Destination](store/screenshots/final-destination.png)](store/screenshots/final-destination.png) |
|:---:|:---:|:---:|
| Yoshi's Story | Pokémon Stadium | Final Destination |

## Features

### Make it feel like your controller

On the handheld, **Square** attacks, **Circle** uses specials, **Cross** and **Triangle** jump, **R** shields and **L** grabs. In menus, **Cross** confirms and **Circle** goes back.

If your thumb keeps reaching for **Cross** to attack, press **Triangle** in **Button Layout** and pick **Classic**. You can also unbind the second shield to free **SELECT**, bind **Short Hop**, **Full Hop**, **Light Shield Mod**, **Shield + Jump Grab**, remappable match D-pad keys, or 4-zone rear touch pads, tune analog stick curves and Vanilla + UCF shield-drop/wavedash notches, and verify everything in the **Live Stick & Trigger Visualizer**. Offline matches also support **Tap Jump Off** and **Right Stick Tilt**.

On PS TV, squeeze **L2** or **R2** gently for a light shield or all the way for a full shield (with configurable trigger mode and hard-press threshold), and set independent button layouts for each of the four controller ports. DualShock 3 and 4 support rumble, too. [All controls, presets and HD Settings](CONTROLS.md)

### Mods & HD texture packs

Drop fighter skins, custom `.hps` music, UI/trophy swaps, stages, or gameplay archives into `ux0:data/melee-hd/mods/` (or `uma0:data/melee-hd/mods/`), and Dolphin-format `.dds` (direct BC1/DXT1 & BC3/DXT5 with zero recompression) or `.png` HD texture packs into `ux0:data/melee-hd/textures/`. Visual/audio skins and HD textures work everywhere including Ranked; stage and gameplay mods auto-match hashes in custom Rooms, Direct Connect, Same Wi-Fi and Nearby. [Mods & HD textures guide](MODS.md)

### Tap to play

On a handheld, tap a menu entry to open it and the page's name to go back. Tap a fighter, tap a stage, and you're in. Matches use the buttons and sticks. Prefer buttons everywhere? Turn off **Touch in Menus** under **HD Settings → Controls**. [What you can tap](CONTROLS.md#touch-in-menus)

### Set up the match you want

- **Playing with friends on a fresh save?** Turn on **Unlock All** for every fighter and stage. Turn it off and you're back to your own unlocks. Your records and trophies still count.
- **Practicing for a set?** Enable **Frozen Stadium** to skip Pokémon Stadium's transformations. Universal Controller Fix (UCF) is on by default for dashbacks and shield drops. In Training, turn on **Show Hitboxes** to see exactly where a move hits.
- **Playing solo?** Use the right stick for smash attacks in Classic, Adventure and Event Match. Zoom in for a closer look on the handheld, or pull the camera back to see more of the stage.
- **Prefer the original view?** Standard keeps Melee's 4:3 boundaries. Wide + HUD opens up the sides and moves the damage meters into the corners.

Open **Options → HD Settings** from the main menu. You can also pause an offline match and press **SELECT** to fine-tune the camera or controls. On the Classic layout, use **L + R + SELECT**.

| ![HD Settings showing the display options and camera zoom](store/screenshots/hd-settings.png) | ![Online menu with Quick Join, Rooms, Direct Connect, Friends and Ranked](store/screenshots/online-hub.png) |
|:---:|:---:|
| HD Settings | Online & local play |

## Multiplayer

**On the couch** · Pair up to four DualShock 3 or 4 controllers with one PS TV. Everyone plays on the same screen, no network needed.

**Online** · Share a connect code with a friend, open a room for **2–4 players**, or play a ranked set and check the [leaderboard](https://melee.psvita.dev/leaderboard). Ranked always uses the original 4:3 stage boundaries.

**Same Wi-Fi** · Choose **Direct Connect → Same Wi-Fi** to play on your local network without an online account. Set a four-digit room code to keep the match between friends.

**Nearby (experimental)** · No router handy? This mode is designed to connect two handheld Vitas directly.

Network play is **one player per console**. Versions 1.0 to 1.4 are compatible and play together. Melee HD uses delay-based netplay (starting at 1 frame on LAN / 2 frames online, down to 1 frame under 22 ms RTT, or manual `1–6` frames), not rollback. A slow connection can briefly pause the action for everyone. Putting the Vita to sleep disconnects you.

> **A note on network play:** We tested network play with one real Vita and a second console simulated on a computer. We haven't verified a match between two physical Vitas yet. We'd especially like to hear how Nearby and three- or four-player rooms work for you. [Share your experience](https://github.com/CBOC-Vita-Lab/melee-hd/issues) · [Network limitations](KNOWN-ISSUES.md#online-and-local-play) · [Privacy](docs/PRIVACY.md)

## Performance

We tested **all 29 stages** on a PS Vita at **500 MHz** with the **fourth CPU core enabled** using PSVshell and CapUnlocker. Four players, items set to **Very High**, and the picture stayed at **960×544** throughout.

| Four-player test on PS Vita | Average frame rate |
|---|---:|
| All 29 stages | 59.4 FPS or better on each |
| Kongo Jungle, the heaviest in older versions | 59.9 FPS (about 57 before) |

These are averages, not a locked 60. Big effects can cause brief dips. In offline matches, the game can skip drawing a frame to keep the action moving at normal speed.

**No overclock?** Leave **HD Settings → Display → Frame Rate** on **Auto**. On stock 444 MHz / 3-core consoles, Auto runs at 60 FPS on light/medium stages and 1v1 and shifts smoothly to 30 FPS on heavy 4-player stages while still reading your inputs **60 times a second**. You can also select **30 FPS** to save battery.

Most shaders come ready in the download. A new effect may still appear a moment late the first time you see it. [Known issues](KNOWN-ISSUES.md) · [Technical notes](docs/TECHNICAL.md)

## Install

You'll need a homebrew-enabled PS Vita or PS TV with VitaShell, **Enable Unsafe Homebrew** turned on, `ur0:data/libshacccg.suprx`, about **1.6 GB free**, and your own USA 1.02 copy of Melee (`GALE01`).

**Is my disc the right one?** In Dolphin, right-click the game → **Properties** → **Info**: the game ID must be `GALE01` and the revision `2`. Revision 0 or 1, PAL and Japanese discs don't work, and the game tells you which one it found.

**How big is it?** The game download is about **6 MB**. Your own disc image is 1.46 GB. The newest version is always on the [latest release](https://github.com/CBOC-Vita-Lab/melee-hd/releases/latest) page.

### With CBOC Vita Installer

On Windows, Mac or Linux, open [CBOC Vita Installer](https://github.com/CBOC-Vita-Lab/vita-installer/releases/latest). Click **Get** next to **Super Smash Bros. Melee HD**, choose your game file and press **Install**. The installer checks your disc version and copies the files for you. [Desktop setup guide](DESKTOP-INSTALL.md)

### On the Vita

1. Download **[Melee-HD-Vita.vpk](https://github.com/CBOC-Vita-Lab/melee-hd/releases/latest/download/Melee-HD-Vita.vpk)**.
2. [Prepare your disc](PREPARE-GAME.md) as a plain `GALE01.iso`.
3. Copy the ISO to `ux0:data/melee-hd/GALE01.iso` and the VPK to `ux0:VPK/`.
4. Install the VPK in VitaShell and launch **Melee HD** from the LiveArea.

The [full install guide](INSTALL.md) covers extracted folders, PS TV USB storage, optional plug-ins and transfers.

**Updating?** Install the new VPK over the old one. Your game file, saves, settings and online account stay put. The game keeps a backup of your save, and you can [move saves between Vitas](INSTALL.md#saves).

**Trouble starting?** Hold **L + R** at launch for Safe Start, or try the [troubleshooting guide](KNOWN-ISSUES.md#if-something-goes-wrong).

## Download Contents

| File | What it is |
|---|---|
| `Melee-HD-Vita.vpk` | The game app. Install it with VitaShell or CBOC Vita Installer. |
| `Melee-HD-Vita-install.zip` | The VPK, guides, [checksums](docs/CHECK-DOWNLOAD.md) and full source as they were at release. |

## For Developers

| | |
|---|---|
| [Building for Vita](docs/BUILDING-VITA.md) | Toolchain, build scripts, PGO and packaging |
| [Technical notes](docs/TECHNICAL.md) | Renderer, CPU cores, frame pacing, config switches, version notes |
| [Source record](docs/SOURCE.md) | What each release was built from |
| [Privacy](docs/PRIVACY.md) | What the online service stores |
| [Roadmap](docs/ROADMAP.md) | What's next |

The game code is in `src/` (from the doldecomp decompilation), the Vita platform layer in `platforms/vita-hd/`, and the HD renderer in `vgx/` and `sdk-gx/`.

## Credits

Melee HD was made with AI assistance and is published as **CBOC-Vita**: a human directed it, did hands-on work and play-tested it, and AI agents (Claude and Gemini/Antigravity) wrote much of the code.

It stands on the [doldecomp/melee](https://github.com/doldecomp/melee) decompilation, the [melee-pc](https://github.com/999sian/melee-pc) native port and melee-Vita's original platform services, with a custom Direct-`sceGxm` rendering engine, SceShaccCgExt, VitaSDK, Mbed TLS, Monocypher and the other projects listed in [CREDITS.md](CREDITS.md) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

This is an unofficial fan project, not affiliated with Nintendo, HAL Laboratory or Sony. No game files are included; you supply your own.
