# Installing With CBOC Vita Installer

[CBOC Vita Installer](https://github.com/CBOC-Vita-Lab/vita-installer/releases/latest) is a free desktop app for Windows, Mac and Linux. It downloads Melee HD, checks your game file, copies everything to the Vita and installs the VPK for you.

## You Need

- a Vita or PS TV with homebrew enabled, VitaShell, and **Enable Unsafe Homebrew** on in HENkaku Settings;
- your own *Super Smash Bros. Melee*, GameCube, USA, version 1.02 (`GALE01`) as an ISO, RVZ, CISO, GCZ or extracted folder;
- `libshacccg.suprx` in `ur0:data/` (the installer checks for it);
- the Vita and the computer on the same Wi-Fi network, or a USB cable.

## Steps

1. Download and open **CBOC Vita Installer**.
2. On the Vita, open VitaShell and press **SELECT** to start its FTP server (or USB mode). The installer finds the Vita.
3. Click **Get** next to **Super Smash Bros. Melee HD**.
4. Choose your game file and click **Install**. The installer checks that it's the right disc and copies the game's files to `ux0:data/melee-hd/game/`.
5. When it's done, launch **Melee HD** from the LiveArea.

Your saves (`ux0:data/melee-hd/save/`), settings and online account are never overwritten. Updating works the same way: click **Get** again when a new version is out.

If anything goes wrong, use the [manual install](INSTALL.md); it takes about the same time.
