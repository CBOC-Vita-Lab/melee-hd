# Preparing Your Game

Melee HD reads your own *Super Smash Bros. Melee* disc: **GameCube, USA, version 1.02, game ID `GALE01`**. Other versions (USA 1.00 or 1.01, PAL, Japanese) and modded images (20XX, Akaneia, UnclePunch, Gecko codes) don't work.

It needs either a **plain `.iso`** or an **extracted folder**. Compressed formats (`.rvz`, `.gcz`, `.ciso`, NKit) must be converted first. Both ways use [Dolphin](https://dolphin-emu.org/), on any computer.

## Check The Version

In Dolphin, right-click the game → **Properties** → **Info**. The game ID should be `GALE01` and the revision `2` (that's version 1.02).

## Option 1: Make A Plain ISO (Simplest)

1. Right-click the game → **Convert File**.
2. Set **Format** to **ISO** and click **Convert**.
3. Name the result `GALE01.iso` and copy it to `ux0:data/melee-hd/GALE01.iso` on the Vita.

A full image is 1,459,978,240 bytes. A trimmed `.iso` also works as long as its file table is intact.

## Option 2: Extract The Disc

1. Right-click the game → **Properties** → **Filesystem**.
2. Right-click the disc at the top → **Extract Entire Disc**, and choose an empty folder.
3. You'll get `sys/` and `files/`. Copy both into `ux0:data/melee-hd/game/` on the Vita.

The extracted folder opens a little faster on the Vita. If both an ISO and a `game/` folder are present, the folder is used.

## For Tinkerers

`platforms/vita-hd/tools/cook_melee.py GALE01.iso OUT_DIR` (Python 3) makes the same extracted layout from an ISO, with large folders split for faster access on the memory card. You don't need it; Dolphin's extraction works just as well.
