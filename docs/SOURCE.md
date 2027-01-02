# Source Record

Versions are plain numbers: the game's `APP_VER` is `01.40` for 1.4, `cboc-release.json` says `"version": "1.4"`, and the release is tagged `v1.4`. Every release is one VPK, `Melee-HD-Vita.vpk` (title ID `MLHD00001`), and one install ZIP, `Melee-HD-Vita-install.zip` (the VPK, the guides, `SHA256SUMS` and the full source from `git archive`).

## Version 1.4 (`melee-v1.4`)

| Item | Value |
| --- | --- |
| Package | `Melee-HD-Vita.vpk` |
| Title ID | `MLHD00001` |
| `APP_VER` | `01.40` |
| Source commit | the one tagged `v1.4` |
| Executable SHA-256 (`eboot.bin`) | 0dc4dddc5ce1d8aa0a39645df10bffcdc4f1e1d13c4dc170f43464b939f729c3 |
| VPK SHA-256 | a8449f8490252873961f02c667e198556a2d04d9ac954e07c51fa4dc88b53c40 |
| Shader pack | `app0:shaderpack/melee-hd.gxp`: 3,659 programs, generation 3, text word `d35f6a56cdb05b0a`, SHA-256 301e7635102ad313abccceaa3b3e1ca1cdc2d0d8c8f44643bd38611a4d635096 (the 1.2 pack, unchanged) |
| Player build | `TC_PLAYER=1` (`MELEE_VITA_RELEASE=1`), `HD_BACKEND=gxm`, GCC + Clang ThinLTO with PGO profiles taken from 1.4 on a PS Vita, scripts in `platforms/vita-hd/build-hd/` |
| Toolchain | VitaSDK GCC 15.2.0, Clang 18.1.3 |

An update to 1.0, 1.1, 1.2 and 1.3: `appUpdateFrom` holds their executables.

Hardware verification: on a PS Vita (PSVshell 500 MHz profile, CapUnlocker, fourth core) on 2 January 2027, with the release build unless named otherwise: 1.2 was installed and started, 1.4 installed over it, and 14 of 14 starts with no settings file and the launch guard on went past the 300th picture, where 1.2 crashed, with no crash dump. With a test build of the same source: all 29 stages at the default settings (four computer players, items on Very High, 18-second matches, the first 5 seconds after each load left out) averaged 59.4 to 60 pictures a second, 21 stages at 4x multisampling and eight at 2x; 12 more matches in one start with level memory use; two lockstep matches against a PC build, 4,513 frames with 1.4 and 4,481 with 1.3, with the same checksum for every frame. Not tested on real hardware: a match between two Vitas, a PS TV, stock clocks, a real controller, and the Wi-Fi drop, sleep and charger fixes (those ran in simulation)

## Version 1.3 (`melee-v1.3`)

| Item | Value |
| --- | --- |
| Package | `Melee-HD-Vita.vpk` |
| Title ID | `MLHD00001` |
| `APP_VER` | `01.30` |
| Source commit | the one tagged `v1.3` |
| Executable SHA-256 (`eboot.bin`) | 00b5d7873660a19f9b1d34a23771cf7f7dcbdbd04c1c09a288dc249a60a6bc50 |
| VPK SHA-256 | cfe867c9713b68faa0253dc65c9487781d19046162db2ba2d80a99b4491d7ed8 |
| Shader pack | `app0:shaderpack/melee-hd.gxp`: 3,659 programs, generation 3, text word `d35f6a56cdb05b0a`, SHA-256 301e7635102ad313abccceaa3b3e1ca1cdc2d0d8c8f44643bd38611a4d635096 (the 1.2 pack, unchanged) |
| Player build | `TC_PLAYER=1` (`MELEE_VITA_RELEASE=1`), `HD_BACKEND=gxm`, GCC + Clang ThinLTO with the PGO profiles taken from 1.2, scripts in `platforms/vita-hd/build-hd/` |
| Toolchain | VitaSDK GCC 15.2.0, Clang 18.1.3 |

An update to 1.0, 1.1 and 1.2: `appUpdateFrom` holds their executables.

Hardware verification: on a PS Vita (PSVshell 500 MHz profile, CapUnlocker) on 29 December 2026: the release build started 6 times (40 seconds each) with no crash. On this console the launch guard is switched off early at every start, so the crash was tested with copies of 1.2 and 1.3 in which only that switch-off was blanked out (2 bytes): 1.2 crashed on 3 of 3 starts, 1.3 passed the same point on 10 of 10. The rumble fix was checked by running the finished program with simulated DualShock 3 and 4 input, not with a real controller. Speed and online play were not measured again; apart from the changes listed in TECHNICAL.md the renderer and the game code are those of 1.2, and the network build id is the same

## Version 1.2 (`melee-v1.2`)

| Item | Value |
| --- | --- |
| Package | `Melee-HD-Vita.vpk` |
| `APP_VER` | `01.20` |
| Source commit | the one tagged `v1.2` |
| Executable SHA-256 (`eboot.bin`) | ebf5df062c51b2ce2c2757e3386f0872f40e5ce7a8589c5c43b5cee49e06f14b |
| VPK SHA-256 | e7899c0c862984f8a3c523d83c10db456233eeaeb839533fd5c6592acdb48a46 |

Could close a few seconds after start-up; replaced by 1.3 the same day (see [TECHNICAL.md](TECHNICAL.md#version-13-changes)).

## Version 1.1 (`melee-v1.1`)

| Item | Value |
| --- | --- |
| Package | `Melee-HD-Vita.vpk` |
| Title ID | `MLHD00001` |
| `APP_VER` | `01.10` |
| Source commit | the one tagged `v1.1` |
| Executable SHA-256 (`eboot.bin`) | 536392d25c3660220b97b562b476810bdff70c9828f34f30ebd8fa353888b836 |
| VPK SHA-256 | 59ac17b497fa0559107f0089346d832e3ac415cf4d0b95a58dfa70f2be6ae04b |
| Shader pack | `app0:shaderpack/melee-hd.vsp`: 3,651 records, generation 3, text word `d35f6a56cdb05b0a`, SHA-256 cdf02eeeaad2e3cc56b03a8c683ba1596ae56955aacb72745190e74736f983eb |
| Player build | `TC_PLAYER=1` (`MELEE_VITA_RELEASE=1`), GCC + Clang ThinLTO with PGO profiles, scripts in `platforms/vita-hd/build-hd/` |
| Toolchain | VitaSDK GCC 15.2.0, Clang 18.1.3 |

An update to 1.0: `appUpdateFrom` holds 1.0's executable. The shader pack and the PGO profiles are made on a console and are not in the repository.

Hardware verification: on a PS Vita (PSVshell 500 MHz profile, CapUnlocker) on 27 December 2026: a test build of this code went by taps alone from the main menu through the Versus character select (own fighter, a computer player) and the stage select into a match, at Frame Rate 60 and 30, and from a one-player character select into its mode; items (capsule, crate, barrel, egg, party ball and others) were picked up and thrown; a Same Wi-Fi match against the released 1.0, simulated on a desktop, ran into a second match with the checksums of 10,304 shared frames equal on both sides; the release build itself was installed and started on a card with saves from an earlier build and left them unchanged. The 29-stage speed run was made with 1.0, whose game and renderer code this version keeps

## Version 1.0 (`melee-v1.0`)

| Item | Value |
| --- | --- |
| Package | `Melee-HD-Vita.vpk` |
| Title ID | `MLHD00001` |
| `APP_VER` | `01.00` |
| Source commit | the one tagged `v1.0` |
| Executable SHA-256 (`eboot.bin`) | e5e026908b790b018e869cb4f49747cc7f0be78b5c506364a92162094ab77f1c |
| VPK SHA-256 | b509d2bec5f32e14bcbbc8780cfde4eec3435aebf40d35f26e4137a49c242cbc |
| Shader pack | `app0:shaderpack/melee-hd.vsp`: 3,651 records, generation 3, text word `d35f6a56cdb05b0a`, SHA-256 cdf02eeeaad2e3cc56b03a8c683ba1596ae56955aacb72745190e74736f983eb |
| Player build | `TC_PLAYER=1` (`MELEE_VITA_RELEASE=1`), GCC + Clang ThinLTO with PGO profiles, scripts in `platforms/vita-hd/build-hd/` |
| Toolchain | VitaSDK GCC 15.2.0, Clang 18.1.3 |

The first release. `appUpdateFrom` is empty: no earlier build was published. The shader pack and the PGO profiles are made on a console and are not in the repository.

Hardware verification: on a PS Vita (PSVshell 500 MHz profile, CapUnlocker) on 27 December 2026: a test build of the release code played all 29 stages in one start with four computer players and items on Very High (28 at 59.7 fps or more, Kongo Jungle 57.4), opened the title, the main menu, the online hub (signed in to the live service twice) and the Same Wi-Fi lobby; it played Same Wi-Fi matches over a home network against a simulated console on a desktop, as the guest and as the host of a room with a code, from the character select through the results into a second match, with the checksums of about 20,000 shared frames equal on both sides, and an online match against a local copy of the online service; the release build itself was installed and started on a card with saves from an earlier build and left them unchanged. Matches between two real consoles were not part of these checks

## Making A Release

1. Bump `APP_VER` and the version in `cboc-release.json`, `docs/RELEASE.json` and this file. Add the previous release's `eboot.bin` SHA-256 to `appUpdateFrom`.
2. Build with `TC_PLAYER=1` and put the VPK at the top of the repository as `Melee-HD-Vita.vpk`. Its SHA-256 must match `cboc-release.json`.
3. `git add` everything, then run `python3 tools/update-checksums.py` (writes `SHA256SUMS` and `docs/SOURCE-MANIFEST.json`) and `python3 -m unittest discover -s tests -p "test_release*.py"`.
4. Commit, tag `vX.Y`, and attach `Melee-HD-Vita.vpk`, `Melee-HD-Vita-install.zip` (`git archive --format=zip HEAD`), `cboc-release.json` and `SHA256SUMS` to the GitHub release.
