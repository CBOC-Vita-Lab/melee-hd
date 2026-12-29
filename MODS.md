# Mods & HD Texture Packs

Melee HD 1.2 supports drop-in disc file mods (fighter skins, custom music, UI, stages and gameplay archives) and Dolphin-format `.dds` / `.png` HD texture packs — with automatic online desync protection and Safe Start recovery.

Code mods that patch GameCube machine code (20XX, Akaneia, UnclePunch, Gecko codes) are not supported; Melee HD runs data-only file swaps and HD texture replacements.

---

## Folder Locations

Create the folder you need on your Vita or PS TV (using VitaShell or FTP/USB):

| Folder | What goes here | Priority |
| --- | --- | --- |
| `ux0:data/melee-hd/mods/` | Drop-in `.dat`, `.usd`, `.hps`, `.ssm`, `.sem`, `.mth`, `.thp` mods | 1st (highest) |
| `uma0:data/melee-hd/mods/` | Same as above on USB / secondary storage (ideal for PS TV) | 2nd |
| `ux0:data/melee-hd/overlay/` | Legacy v1.0/v1.1 mod folder (still supported) | 3rd |
| `ux0:data/melee-hd/textures/` | Dolphin-format HD texture packs (`.dds` and `.png`) | 1st; falls back to `uma0:data/melee-hd/textures/` when absent or empty |

Melee HD scans `mods/` and `overlay/` once at startup (up to **2,048 files**, up to **2 GiB** per file via an 8-descriptor LRU pool). An empty or missing folder costs nothing.

---

## What Works Out of the Box

### 1. Fighter skins & Kirby hats
Drop replacement costume archives straight into `ux0:data/melee-hd/mods/`:
- **Fighter costumes:** `Pl<XX><CC>.dat` or `.usd` (for example `PlFxNr.dat`, `PlCaRe.usd`, `PlFcGr.dat`).
- **Kirby copy-hat costumes:** `PlKb<CC>Cp<XX>.dat`.
- **UI, menus, trophies & movies:** `Mn*.dat`, `If*.dat`, `Sd*.dat`, `Ty*.dat`, `GmPause*.dat`, `Mv*.mth`, and `.thp` files.

### 2. Custom music & sound banks
Drop `.hps`, `.ssm`, or `.sem` files directly into `ux0:data/melee-hd/mods/` — you don't have to mirror the disc's folder tree. Root-level audio files automatically map to `audio/<name>` or `audio/us/<name>` on the disc (for example, `mods/castle.hps` automatically replaces `audio/castle.hps`). If you also place an explicit path such as `mods/audio/castle.hps`, the explicit path wins.

### 3. Stages & gameplay archives
- **Stages:** `Gr*.dat` (stage reskins, textures, or custom stage layouts).
- **Gameplay & character data:** `PlCo.dat`, `ItCo.dat`, `LbRb.dat`, `Pl<XX>.dat`, `Pl<XX>AJ.dat` (animations), `PlKbCp<XX>.dat`, `Ef*.dat`, or other disc archives.

### 4. Dolphin HD texture packs (`.dds` & `.png`)
Drop any Dolphin `Load/Textures/GALE01` pack (subfolders intact) into `ux0:data/melee-hd/textures/` (or `uma0:data/melee-hd/textures/` if `ux0:` is absent or empty). Files follow Dolphin's standard `tex1_<w>x<h>[_m]_<hash>[_<palette>]_<fmt>.dds` / `.png` naming (wildcards `_$_` and `_mipN` levels are supported).

- **Direct BC1/DXT1 & BC3/DXT5 `.dds` (recommended):** Loaded directly to the Vita GPU with **zero recompression** via header-only `fseek` reads and automatic 4K/8K top-mip skipping (capped at `2048×2048`). Fast startup and minimal memory card wear.
- **`.png` packs (and DXT3 / uncompressed `.dds`):** Converted to DXT1/DXT5 on a low-priority background thread the first time each texture appears and cached in `ux0:data/melee-hd/hdtexcache/`. Expect brief pop-in only on the first visit.
- **BC7 `.dds` packs:** When both `.dds` and `.png` exist for the same texture, `.dds` is preferred; if a `.dds` uses an unsupported format such as BC7, Melee HD automatically falls back to a sibling `.png` if present.

---

## Online & Local Multiplayer Rules

Melee HD automatically classifies every file in `mods/` and `overlay/` so you never accidentally desync an online match:

| Mod type | Ranked & Quick Join | Rooms, Direct Connect, Same Wi-Fi & Nearby |
| --- | --- | --- |
| **Visual / audio skins & HD textures** (`Pl<XX><CC>.dat`/`.usd`, `PlKb<CC>Cp<XX>.dat`, UI/trophies, `.hps`/`.ssm`/`.sem`, movies, `textures/`) | **Allowed** — play freely against vanilla or differently-skinned opponents | **Allowed** — no matching pack required |
| **Stage (`Gr*.dat`) & gameplay mods** (`PlCo.dat`, `Pl<XX>.dat`, `Pl<XX>AJ.dat`, `ItCo.dat`, `Ef*.dat`, etc.) | **Blocked** (automatically disables Ranked and Quick Join to prevent desyncs) | **Allowed with matching peers** — Melee HD computes a hash of your active stage/gameplay mods and automatically matches only peers running the exact same files |

---

## Safe Start & Recovery

If a broken or oversized mod ever causes a crash or freeze:

- **One-time bypass (Safe Start):** Hold **L + R** while launching Melee HD. Holding **L + R** at boot bypasses `mods/` and HD textures for that launch (even if `MELEE_MODS=1` or `GXV_HDTEX=1` is set in `config.txt`) without modifying `config.txt` on disk, and disables the fourth core and overclock for that launch only. Automatic crash-recovery Safe Start also triggers after an unfinished boot while still respecting explicit `config.txt` overrides.
- **Disable mods without deleting them:** Add `MELEE_MODS=0` to `ux0:data/melee-hd/config.txt`.
- **Disable HD texture packs only:** Add `GXV_HDTEX=0` to `ux0:data/melee-hd/config.txt`.

See [KNOWN-ISSUES.md](KNOWN-ISSUES.md#if-something-goes-wrong) for all recovery switches.

---

## Memory Budget & Tips

- **Keep `.dat` archives reasonably sized.** Fighter and stage `.dat` files load into Melee's 24 MiB GameCube `MEM1` (`lbHeap`). Melee HD logs a warning for `.dat` overlays larger than **4 MiB** — very high-poly skins or giant stage archives can run out of `MEM1` memory in 4-player matches.
- **Convert BC7 `.dds` packs to DXT5 (or include `.png` fallbacks).** The Vita's SGX543 GPU natively accelerates BC1/DXT1 (opaque) and BC3/DXT5 (alpha) but does not decode BC7 in hardware.
- **Large HD texture packs stay bounded.** Individual files over **32 MiB per `.png` file** or **64 MiB per `.dds` file** are skipped (max `2048×2048` on Vita, with automatic top-mip skipping for 4K/8K `.dds` packs), and live HD textures stay within a **48 MiB** GPU budget (evicting the least recently used HD textures back to disc originals if a scene exceeds it).
