# Installing Melee HD (Manual)

This guide installs Melee HD by hand with VitaShell. The [CBOC Vita Installer](DESKTOP-INSTALL.md) can do all of it for you from a computer.

No game files are included. You need your own copy of *Super Smash Bros. Melee*.

## What You Need

- **A Vita or PS TV with homebrew enabled** (HENkaku / Ensō or h-encore) and **VitaShell**.
- **Enable Unsafe Homebrew** turned on in HENkaku Settings. Melee HD is "unsafe" homebrew because it reads the shader compiler from `ur0:data/` and writes its LiveArea art to `ur0:appmeta/`. VitaShell will mention this when you install; that's expected.
- **Your own game**: *Super Smash Bros. Melee*, GameCube, USA, version 1.02, game ID `GALE01`, as a plain `.iso` (rename a `.gcm` to `GALE01.iso`) or an extracted folder. [How to prepare it](PREPARE-GAME.md).
- **`libshacccg.suprx`** in `ur0:data/` (the Vita's shader compiler; see below).
- **About 1.6 GB free** on `ux0:` (or a USB drive on PS TV).

Optional, for the smoothest play: PSVshell (500 MHz), CapUnlocker (fourth CPU core) and kubridge. See [Optional plug-ins](#optional-plug-ins).

## 1. Check For The Shader Compiler

Most homebrew-ready Vitas already have `ur0:data/libshacccg.suprx`. Look in VitaShell, and don't replace a copy that works.

If it's missing, extract it from your own Vita's system files with a community tool such as **ShaRKBR33D**. USB and card readers only show `ux0:`, so if you copy it from a computer, put it in `ux0:` first, then in VitaShell use **Triangle → Copy**, go to `ur0:data/` and **Triangle → Paste**.

`libshacccg.suprx` is Sony system software. It isn't included with Melee HD.

## 2. Copy The Files

Put these on the Vita:

```text
ux0:VPK/Melee-HD-Vita.vpk
ux0:data/melee-hd/GALE01.iso
```

Or, for an extracted disc:

```text
ux0:data/melee-hd/game/sys/...
ux0:data/melee-hd/game/files/...
```

If both are there, the `game/` folder wins. Upgrading from melee-Vita? `ux0:data/melee/GALE01.iso` is found automatically, so you don't need a second copy.

Ways to copy:

- **USB:** in VitaShell press START, set the SELECT button to **USB**, choose your memory card or SD2Vita, then press SELECT with the cable plugged in. The drive you see is `ux0:`, so copy into `data/melee-hd/` and `VPK/` (don't make a `ux0` folder). Eject safely before leaving USB mode.
- **Wi-Fi (FTP):** set the SELECT button to **FTP**, press SELECT, and connect a plain FTP client (not SFTP) to the address VitaShell shows.
- **Memory card reader (SD2Vita):** power the Vita fully off before taking the card out. Copy to `data/melee-hd/` and `VPK/` on the card.

## 3. Install And Play

1. In VitaShell, open `ux0:VPK/`, select `Melee-HD-Vita.vpk` and confirm. Don't unzip the VPK.
2. Launch **Melee HD** from the LiveArea.

The first start prepares a few things and shows a progress bar with a percentage and what it's doing. After that it starts quickly. Now and then, a first start after an update takes a few minutes while graphics are prepared. If a start ever fails, the next one is a **Safe Start** that turns the risky extras off (hold **L + R** while launching to ask for it). On your first visit to the title screen, Melee HD makes LiveArea art from your own disc; it appears after the LiveArea refreshes or you reboot.

## Optional Plug-ins

Melee HD runs on a stock homebrew Vita. These popular plug-ins give it more headroom in the busiest scenes. None are bundled.

- **[PSVshell](https://github.com/Electry/PSVshell) or [PSVshellPlus](https://github.com/GrapheneCt/PSVshellPlus) (500 MHz).** Melee HD sets the graphics clocks itself and asks for 500 MHz (444 MHz on a stock Vita). If your PSVshell profile is already at 500 MHz, it leaves it alone.
- **[CapUnlocker](https://github.com/GrapheneCt/CapUnlocker) (fourth CPU core).** It's a kernel plugin: put it under `*KERNEL` in `ur0:tai/config.txt` and reboot.

  ```ini
  *KERNEL
  ur0:tai/capunlocker.skprx
  ```

  Melee HD checks that the fourth core really works before using it, and runs on three cores otherwise.
- **[kubridge](https://github.com/bythos14/kubridge).** Optional. Melee HD uses it for a couple of small speed-ups when it's there. Older kubridge versions (or none) are safe: the game checks what's available and skips what isn't.

## PS TV

- **Storage:** the PS TV's 1 GB internal storage can't hold the 1.46 GB disc image. Put it on a USB drive mounted as `uma0:`, as `uma0:data/melee-hd/GALE01.iso` (or an extracted folder as `uma0:data/melee-hd/game`). Melee HD finds it there by itself. Only if it's somewhere else, add a line to `ux0:data/melee-hd/config.txt`:

  ```ini
  disc_root=uma0:games/melee.iso
  ```

  A USB-as-`ux0:` plugin such as StorageMgr also works. Saves and settings are small and stay on `ux0:data/melee-hd/`.
- **Controllers:** pair up to four DualShock 3 (USB cable first) or DualShock 4 (Bluetooth) controllers. Players follow the system's pairing order.
- **TV:** use 720p output, and the PS TV's Display Area setting if your TV cuts off the edges.
- **Network:** wired Ethernet works for Online and Same Wi-Fi. Nearby play, touch and rear touch are handheld only.

## Saves

- **Where they live:** your Memory Card is `ux0:data/melee-hd/save/`. Your online account is `ux0:data/melee-hd/online/online.dat`, HD Settings are `settings.bin` and your buttons are `control-settings.bin`.
- **Back them up yourself:** Content Manager and PSN cloud saves don't see them. Copy `ux0:data/melee-hd/save/` (and `online/`) to your computer now and then.
- **Moving saves to another Vita:** every time the game saves, it also writes a copy to `ux0:data/melee-hd/save/export/` as a `.gci` file. Put that file in `ux0:data/melee-hd/save/import/` on the other Vita and start the game. It's copied in and renamed `.gci.imported`; if it replaces a save, the old one is exported first.
- **Dolphin and GameCube saves:** not yet. Melee HD's `.gci` files don't load in Dolphin, and Dolphin or GameCube saves are refused safely (renamed `.gci.unsupported`) without touching your save.

## Folder Map (`ux0:data/melee-hd/`)

| Path | What it is |
| --- | --- |
| `GALE01.iso` or `game/` | Your game |
| `save/` | Memory Card saves (back this up), with `import/` and `export/` |
| `online/online.dat` | Your online account and connect code |
| `settings.bin`, `control-settings.bin` | HD Settings and buttons |
| `shadercache/` | Rare shaders compiled on this Vita (safe to delete) |
| `textures/`, `hdtexcache/` | Optional HD texture pack and its converted copy (cache is safe to delete) |
| `overlay/` | Optional data-only file swaps, by disc path |
| `art/` | The title-screen picture used for your LiveArea art |
| `config.txt` | Optional switches (see [Known Issues](KNOWN-ISSUES.md#if-something-goes-wrong)) |
| `melee-hd.log`, `melee-hd.log.prev`, `melee-hd.log.crash` | Logs from this run, the previous run, and the last run that crashed or failed to start (attach them to bug reports) |
| `launch_guard.txt` | Counts starts that didn't get going, for Safe Start (the game removes it once play begins) |

## Updating And Uninstalling

- **Updating:** install the new `Melee-HD-Vita.vpk` over the old one. Your game, saves, settings and account stay put.
- **Uninstalling:** delete the Melee HD bubble from the LiveArea. That leaves `ux0:data/melee-hd/`; delete it in VitaShell too if you want everything gone (including your saves).

## If It Doesn't Start

- **"Wrong version" or "disc image cannot be used" screen:** only the USA 1.02 (`GALE01`) disc works, not 1.00, 1.01, PAL or Japanese.
- **"Damaged save index", "low space" or "disc read error" screens:** these explain themselves. For a read error, check your memory card or copy the ISO again. For a damaged index the game rebuilds it from your saves.
- **"No disc" or "not Melee":** check that it's a plain, uncompressed USA 1.02 (`GALE01`) `.iso` at `ux0:data/melee-hd/GALE01.iso`, or a `game/` folder with `sys/` and `files/` inside.
- **Back to the LiveArea straight away, or "shader compiler missing":** check `ur0:data/libshacccg.suprx`, and that Enable Unsafe Homebrew is on.
- **A setting didn't change:** Performance Mode, Anti-Aliasing and Texture Sharpness need a full restart. Close the game from the LiveArea (swipe the page away), then launch it.
- **Anything else:** see [Known Issues](KNOWN-ISSUES.md) for recovery switches, and [report it](https://github.com/CBOC-Vita-Lab/melee-hd/issues) with `ux0:data/melee-hd/melee-hd.log` and any `ux0:data/psp2core-*.psp2dmp` crash dump. Never attach game files.
