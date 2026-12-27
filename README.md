# Super Smash Bros. Melee HD for PS Vita & PS TV

**The GameCube classic, running natively on your PS Vita and PS TV.** No emulator and no streaming: Melee's own game code, rebuilt for the Vita, with a sharp `960×544` widescreen picture, a new HD Settings menu and four ways to play with friends.

![Four players on Fountain of Dreams at 960×544](store/screenshots/fountain-of-dreams.png)

**[Download the latest version](https://github.com/CBOC-Vita-Lab/melee-hd/releases/latest)** · [Install guide](INSTALL.md) · [Controls](CONTROLS.md) · [What's new](CHANGELOG.md)

You'll need your own copy of the game: *Super Smash Bros. Melee*, GameCube, USA, version 1.02 (`GALE01`).

---

## New In Version 1.0

The first release: the whole game on your Vita.

- **A sharp, full picture.** Matches and menus are drawn at the Vita's own `960×544` with smoothed edges, and the resolution never drops.
- **True widescreen.** Fill the screen from the title to the results, or keep the original 4:3 look.
- **60 fps.** Full matches with four players and items. If a moment ever gets too heavy, it skips showing a picture before it slows your match.
- **Play your friends.** Online with ranked sets and a [leaderboard](https://melee.psvita.dev/leaderboard), over the same Wi-Fi, between two nearby Vitas, or with up to four controllers on PS TV.
- **Feels like a GameCube pad.** Tuned sticks, shield pressure on PS TV and full button remapping.
- **Smooth first matches.** Graphics come prepared inside the download, so there is little to build while you play.
- **Safe saves.** Saves are written carefully with a backup copy, and can move between Vitas.
- **Quick to recover.** If a start ever fails, the next one turns the extras off by itself.

## What To Expect

| | |
|---|---|
| **Matches** | 60 fps. With four players and items on Very High, 28 of the 29 stages averaged 59.7 fps or more on a Vita, and Kongo Jungle about 57 |
| **Heavy scenes** | Four players on Fountain of Dreams: 59.9 fps, items included. A few big screen effects can dip for a moment |
| **Menus** | 59.9 fps on the main menu. A busy screen may settle at an even 30 |
| **Picture** | `960×544`, smoothed edges |
| **Without overclock plug-ins** | Auto picks a steady 30 and the game keeps its normal speed |
| **Saves** | Kept on the Vita with a backup; move them between Vitas as `.gci` files |

*Figures are for a PS Vita overclocked to 500 MHz with the fourth core enabled (PSVshell and CapUnlocker).*

To lock a steady 30 on any Vita (it also saves battery), open **HD Settings > Display** and set **Frame Rate** to **30 FPS**. A few things are still being worked on: see [Known Issues](KNOWN-ISSUES.md).

## Install

You need:

- a Vita or PS TV with homebrew enabled and VitaShell;
- your own **Super Smash Bros. Melee, GameCube, USA, version 1.02** (`GALE01`) as a plain `.iso` or an extracted folder;
- the Vita's shader compiler module, `libshacccg.suprx` (most homebrew-ready Vitas already have it);
- about 1.6 GB of free space.

### On the Vita

1. Download **[Melee-HD-Vita.vpk](https://github.com/CBOC-Vita-Lab/melee-hd/releases/latest/download/Melee-HD-Vita.vpk)**.
2. Turn your disc into a plain `GALE01.iso` with Dolphin ([how](PREPARE-GAME.md)).
3. Copy the ISO to `ux0:data/melee-hd/GALE01.iso` on the Vita, and the VPK to `ux0:VPK/`.
4. Install the VPK in VitaShell and launch the bubble.

The [full install guide](INSTALL.md) covers USB, FTP and memory card transfers, PS TV storage, optional plug-ins and what to do if something doesn't start.

### With CBOC Vita Installer

[CBOC Vita Installer](https://github.com/CBOC-Vita-Lab/vita-installer/releases/latest) for Windows, Mac and Linux does these steps for you: click **Get** next to Melee HD, choose your game file and press **Install**. [Step-by-step guide](DESKTOP-INSTALL.md).

**Updating? Just install the new VPK over the old one.** Your game file, saves, settings and online account stay put. Online play needs everyone on this version: older builds can't match with it.

**Stuck at start?** Hold **L + R** while the game launches for a Safe Start, or see [Known Issues](KNOWN-ISSUES.md#if-something-goes-wrong).

## Playing

On a handheld Vita:

- **Square** attacks (A), **Circle** uses specials (B), **Cross** and **Triangle** jump.
- **R** shields and **L** grabs (Z).
- In menus, **Cross** confirms and **Circle** goes back.
- Prefer the GameCube-style layout (Cross attacks, SELECT grabs)? Press **Triangle** in Button Layout and pick **Classic**, or the **Competitive** or **Rear Grab** preset.

On PS TV with DualShock 3 or 4, it's laid out like a GameCube pad: **L2** and **R2** are analog shields (press gently for a light shield), **R1** is Grab (Z), and **L1** holds a light shield. **L1** and **R1** also switch menu tabs. Prefer a different layout? Press **Triangle** in Button Layout for the **Swapped Face** preset. DualShock 3 rumble works too.

Open **Options → HD SETTINGS** from the main menu, or pause a match and press **SELECT**, to change the picture, rules and controls, then jump straight back into your match. [All controls and settings](CONTROLS.md).

## Download Contents

| File | What it is |
|---|---|
| `Melee-HD-Vita.vpk` | The game app. Install it with VitaShell or CBOC Vita Installer. |
| `Melee-HD-Vita-install.zip` | The VPK plus these guides, checksums ([how to check](docs/CHECK-DOWNLOAD.md)) and the full source. |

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

It stands on the [doldecomp/melee](https://github.com/doldecomp/melee) decompilation, the [melee-pc](https://github.com/999sian/melee-pc) native port and melee-Vita's original platform services, and on vitaGL, vitaShaRK, SceShaccCgExt, VitaSDK, Mbed TLS, Monocypher and the other projects listed in [CREDITS.md](CREDITS.md) and [THIRD_PARTY_NOTICES.md](THIRD_PARTY_NOTICES.md).

This is an unofficial fan project, not affiliated with Nintendo, HAL Laboratory or Sony. No game files are included; you supply your own.
