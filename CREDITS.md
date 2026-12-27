# Credits

*Copyright (C) 2026 CBOC-Vita (for new PS Vita & PS TV port, VGX HD renderer
integration, HD Settings, Boot UI, title-art, and multiplayer layers).*

## Project

Melee HD was made with AI assistance and is published as **CBOC-Vita**: a
human directed it, did hands-on work and play-tested it, and AI agents (Claude and
Gemini/Antigravity) wrote much of the code. That covers the PS Vita & PS TV platform
layer, the VGX HD renderer integration, HD Settings, the Boot UI, the
online, Same Wi-Fi and Nearby multiplayer client and its service
(`melee.psvita.dev`), the shader-pack pipeline, PGO tuning and release
engineering, all on top of the upstream projects below.

## Upstream Decompilation & Port Foundations

- **[doldecomp/melee](https://github.com/doldecomp/melee) and contributors:**
  The GameCube decompilation of *Super Smash Bros. Melee* that made native
  ports possible.
- **[melee-pc](https://github.com/999sian/melee-pc) and contributors:**
  The native source-level port foundation, deterministic math layer, and
  cross-platform architecture (`Copyright (C) 2026 the melee-pc contributors`).
- **melee-Vita (`zm2283145/melee-Vita`) and contributors:**
  The initial PS Vita OS, disc, controller, audio, and movie platform services
  adapted into `platforms/vita-hd/src/` (per-file provenance in
  [`platforms/vita-hd/src/PROVENANCE.txt`](platforms/vita-hd/src/PROVENANCE.txt)).

## Vita Toolchain, Graphics & Third-Party Libraries

- **[VitaSDK](https://vitasdk.org/) and contributors:** PS Vita cross-compiler
  toolchain, system stubs, and packaging tools.
- **[vitaGL](https://github.com/Rinnegatamante/vitaGL) &
  [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK)**
  (Rinnegatamante & contributors): OpenGL/GLES2 hardware acceleration and
  runtime shader compilation wrapper (`LGPL-3.0-or-later`).
- **[SceShaccCgExt](https://github.com/bythos14/SceShaccCgExt) &
  [kubridge](https://github.com/bythos14/kubridge)**
  (bythos14 & contributors): Cg shader extension helper (`GPL-3.0`) and weak
  interface definitions (plugin not bundled).
- **[taiHEN](https://github.com/yifanlu/taiHEN)** (Yifan Lu): Import stubs
  (`MIT`).
- **[math-neon](https://github.com/Rinnegatamante/math-neon)**
  (Lachlan Tychsen-Smith): ARMv7 NEON math library (`MIT`).
- **[Mbed TLS](https://github.com/Mbed-TLS/mbedtls)** (The Mbed TLS Project &
  contributors): TLS 1.3 / HTTPS transport (`Apache-2.0`).
- **[Monocypher](https://monocypher.org/)** (Loup Vaillant, Michael Savage,
  Fabio Scotoni): X25519 and XChaCha20-Poly1305 session cryptography
  (`BSD-2-Clause / CC0-1.0`).
- **[Aurora](https://github.com/encounter/aurora)** (Luke Street &
  contributors): Matrix math (`mtx`) and GX compatibility headers (`MIT`).
- **[stb_vorbis](https://github.com/nothings/stb)** (Sean Barrett &
  contributors): Ogg Vorbis audio decoder (`Public Domain / MIT`).
- **[DejaVu Sans Mono](https://dejavu-fonts.github.io/)** (Bitstream, Inc. &
  the DejaVu contributors): source of the 12x24 bitmap glyphs on the boot and
  error screens (Bitstream Vera / DejaVu license).
- **[xxHash](https://github.com/Cyan4973/xxHash)** (Yann Collet): Fast
  hashing for VGX state and shader-pack lookup (`BSD-2-Clause`).
- **[musl libc](https://musl.libc.org/)** (Rich Felker et al.): Deterministic
  math routines in `src/pc/libm/` (`MIT`).

See [`THIRD_PARTY_NOTICES.md`](THIRD_PARTY_NOTICES.md) and
[`licenses/LICENSE.md`](licenses/LICENSE.md) for complete license texts and
directory-level terms. Credits do not replace those notices or claim ownership
of third-party work.

---

## Non-Affiliation & Trademark Disclaimer

*Super Smash Bros. Melee*, Nintendo GameCube, and all associated characters,
stages, names, and marks are trademarks and copyrights of **Nintendo** and
**HAL Laboratory, Inc.** PlayStation, PlayStation Vita, PlayStation TV,
DualShock, and LiveArea are trademarks of **Sony Interactive Entertainment
Inc.**

This is an **unofficial fan project** and is **not affiliated with, sponsored
by, or endorsed by Nintendo, HAL Laboratory, or Sony**. **No Nintendo game
files, ROMs, or disc assets are included in this repository or VPK**; players
must supply their own legally dumped disc image. `libshacccg.suprx` is Sony
system software supplied by the user and is not distributed with this project.
