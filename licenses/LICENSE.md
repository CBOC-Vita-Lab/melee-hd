# Licensing

This repository is a mixed-status tree combining unlicensed decompiled game/SDK
code, GPL-3.0-or-later native port code, Unlicense/MIT renderer modules, and
third-party libraries. Read the directory table below and
[THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md) before copying or
redistributing any part of this repository.

## Directory-by-Directory License Table

| Directory | Contents | License / Status | Copyright / Notice |
| --- | --- | --- | --- |
| `src/melee/`, `src/sysdolphin/` | Decompiled *Super Smash Bros. Melee* game and SysDolphin code (derived from [doldecomp/melee](https://github.com/doldecomp/melee) via [melee-pc](https://github.com/999sian/melee-pc)) | **Unlicensed** (Nintendo / HAL Laboratory derived; GPL does **not** apply) | No license is granted or implied |
| `sdk/` | Decompiled Nintendo GameCube / Dolphin SDK (`sdk/dolphin/`) | **Unlicensed** (Nintendo / Dolphin SDK derived; GPL does **not** apply) | No license is granted or implied |
| `sdk-gx/` | Melee HD GX command-layer glue (`port/`, `include/`, `test/`) driving `sdk/dolphin/src/dolphin/gx/` | **GPL-3.0-or-later** (`sdk-gx/` glue only; `sdk/` remains unlicensed) | `Copyright (C) 2026 CBOC-Vita` |
| `vgx/` | VGX GX-to-GLES2 renderer front end, back end, and Vita host bridge | **Unlicense** ([`vgx/LICENSE-vgx`](../vgx/LICENSE-vgx)) for files carrying Unlicense headers; **GPL-3.0-or-later** for files carrying `SPDX-License-Identifier: GPL-3.0-or-later`; `vgx/vgx/third_party/xxhash.h` is **BSD-2-Clause** ([`vgx/vgx/third_party/LICENSE`](../vgx/vgx/third_party/LICENSE)) | `Copyright (C) 2026 CBOC-Vita` (GPL/Unlicense files); Yann Collet (`xxHash`) |
| `platforms/vita-hd/` | PS Vita & PS TV platform layer (OS, disc, pad, audio, THP, Boot UI, HD Settings, title art, VLink/HDNet online & LAN stack) | **GPL-3.0-or-later** (plus vendored Monocypher 4.0.3 **BSD-2-Clause OR CC0-1.0** in `net/vlink/online/third_party/monocypher/`, and opt-in PGO-only LLVM compiler-rt 18.1.3 **Apache-2.0 WITH LLVM-exception** in `src/pgo/compiler-rt/`, never linked in release builds) | `Copyright (C) 2026 CBOC-Vita`; upstream Vita service provenance in [`platforms/vita-hd/src/PROVENANCE.txt`](../platforms/vita-hd/src/PROVENANCE.txt) |
| `host/` | Host verification, rendering, and netplay test harness | **GPL-3.0-or-later** | `Copyright (C) 2026 CBOC-Vita` |
| `src/pc/` | Inherited upstream `melee-pc` support layer (only `misc.c`, `region.c`, `stb_vorbis.c`, `net_sfx.c`, and `libm/` are linked on Vita; PC launcher/updater/rollback code is not built for Vita) | **GPL-3.0-or-later**, except `src/pc/libm/` (**MIT**, [`src/pc/libm/LICENSE`](../src/pc/libm/LICENSE)), `src/pc/mdns/` (**Unlicense**, [`src/pc/mdns/LICENSE`](../src/pc/mdns/LICENSE)), and `src/pc/stb_vorbis.c` (**Public Domain / MIT**) | `Copyright (C) 2026 the melee-pc contributors`, `Copyright (C) 2026 CBOC-Vita`, and upstream notices |
| `platforms/` *(non-Vita: `android/`, `ios/`, `macos/`, `web/`, `windows/`)* | Inherited upstream `melee-pc` target files (not built for PS Vita) | **GPL-3.0-or-later** (with upstream third-party files such as SDL3 Android bindings under **zlib**) | `Copyright (C) 2026 the melee-pc contributors` |
| `extern/` | Vendored third-party libraries: `extern/aurora/` (**MIT**, [`extern/aurora/LICENSE`](../extern/aurora/LICENSE); `mtx` math helpers linked on Vita), `extern/monocypher/` (**BSD-2-Clause OR CC0-1.0**), `extern/dht/` (**MIT** `jech/dht` + public-domain SHA-1, PC port only) | **MIT / BSD-2-Clause / CC0-1.0 / Public Domain** (per library) | Respective upstream authors (see [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md)) |
| `cmake/`, `tools/`, `tests/`, `docs/`, `store/` | Build definitions, shader-pack/disc tools, test scripts, documentation, and VitaDB listing metadata | **GPL-3.0-or-later** | `Copyright (C) 2026 CBOC-Vita` and `Copyright (C) 2026 the melee-pc contributors` |
| `resources/` | Inherited upstream `melee-pc` UI assets & fonts (not bundled in the PS Vita VPK) | **SIL Open Font License 1.1** for Liberation Sans & Noto Sans SemiCondensed ([`resources/FONT-LICENSE.txt`](../resources/FONT-LICENSE.txt)); remainder **GPL-3.0-or-later** | Red Hat / Noto Project / `melee-pc` contributors |
| `licenses/`, `LICENSE` | Full license texts and notices | Verbatim upstream license texts | Respective license stewards |
| `mods/` | Empty placeholder directory | — | — |

---

## 1. Decompiled Game & SDK Code — NOT Licensed

`src/melee/`, `src/sysdolphin/`, and `sdk/` contain decompiled code derived from
*Super Smash Bros. Melee* and the Nintendo GameCube / Dolphin SDK (upstream
[doldecomp/melee](https://github.com/doldecomp/melee)).

*Super Smash Bros. Melee* is copyright Nintendo and HAL Laboratory, Inc. Neither
the upstream decompilation project nor this repository can grant a license to
Nintendo/HAL-derived code. **No permission to copy, modify, or redistribute
those files is offered or implied.**

The GNU General Public License in [`../LICENSE`](../LICENSE) and
[`COPYING`](COPYING) does **not** apply to `src/melee/`, `src/sysdolphin/`, or
`sdk/`. Because those files cannot be relicensed under the GPL, no blanket GPL
license covers the repository or compiled binary as a whole — GPL-3.0-or-later
applies only to the original port, platform, glue, tooling, and documentation
code noted in the table above.

No Nintendo game assets, ROMs, or disc files are contained in this repository or
VPK. Textures, models, audio, text, and font atlases are loaded at runtime from
a legally dumped disc image supplied by the user.

---

## 2. Port, Platform & Tooling Code — GPL-3.0-or-later

Original Melee HD port work (`platforms/vita-hd/`, `sdk-gx/` glue, `host/`,
Vita build/shader tools, and GPL-marked files in `vgx/`) and inherited
`melee-pc` port layers are licensed under the GNU General Public License,
version 3 or later:

```text
Copyright (C) 2026 CBOC-Vita
Copyright (C) 2026 the melee-pc contributors

This program is free software: you can redistribute it and/or modify
it under the terms of the GNU General Public License as published by
the Free Software Foundation, either version 3 of the License, or
(at your option) any later version.

This program is distributed in the hope that it will be useful,
but WITHOUT ANY WARRANTY; without even the implied warranty of
MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
GNU General Public License for more details.

You should have received a copy of the GNU General Public License
along with this program.  If not, see <https://www.gnu.org/licenses/>.
```

The full GPL-3.0 text is in [`../LICENSE`](../LICENSE) and [`COPYING`](COPYING).

---

## 3. Third-Party & Statically Linked Vita Libraries

Prebuilt PS Vita libraries statically linked into `eboot.bin` (`vitaGL`
LGPL-3.0-or-later, `vitaShaRK` LGPL-3.0-or-later, `libSceShaccCgExt` GPL-3.0,
`Mbed TLS` 3.6.8 Apache-2.0, `math-neon` MIT, `taiHEN` MIT, `kubridge` weak
stubs, and VitaSDK runtime libraries) as well as vendored components
(`Monocypher`, `Aurora`, `xxHash`, `stb_vorbis`, `musl libm`, `LLVM compiler-rt`)
are documented in full in [THIRD_PARTY_NOTICES.md](../THIRD_PARTY_NOTICES.md),
with complete license texts stored in this `licenses/` directory.

`libshacccg.suprx` is proprietary Sony system software supplied by the user on
their own console and is never included in this repository or VPK.
