# Source Record

Versions are plain numbers: the game's `APP_VER` is `01.10` for 1.1, `cboc-release.json` says `"version": "1.1"`, and the release is tagged `v1.1`. Every release is one VPK, `Melee-HD-Vita.vpk` (title ID `MLHD00001`), and one install ZIP, `Melee-HD-Vita-install.zip` (the VPK, the guides, `SHA256SUMS` and the full source from `git archive`).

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
