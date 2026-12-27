# Third-Party Notices

This document lists the upstream bases, vendored third-party components, and
statically linked PS Vita libraries used by **Super Smash Bros. Melee HD for
PS Vita & PS TV**.

There is no blanket license covering the entire mixed-source repository or
combined binary (see [`licenses/LICENSE.md`](licenses/LICENSE.md)). Keep all
copyright notices and license texts intact with any permitted redistribution.

---

## Upstream Bases

| Component | Upstream / Provenance | License / Status |
| --- | --- | --- |
| **doldecomp/melee** | [github.com/doldecomp/melee](https://github.com/doldecomp/melee) (`src/melee/`, `src/sysdolphin/`) | **Unlicensed** Nintendo / HAL Laboratory decompilation. No license granted or implied; GPL does not apply. |
| **Dolphin / GameCube SDK decompilation** | `sdk/dolphin/` | **Unlicensed** decompiled SDK code. Same status as `src/melee/` and `src/sysdolphin/`. |
| **melee-pc** | [github.com/999sian/melee-pc](https://github.com/999sian/melee-pc) (`src/pc/`, upstream docs/tools/platforms) | **GPL-3.0-or-later** ([`LICENSE`](LICENSE), [`licenses/COPYING`](licenses/COPYING)) for port code. |
| **melee-Vita** | `zm2283145/melee-Vita` (platform services provenance in [`platforms/vita-hd/src/PROVENANCE.txt`](platforms/vita-hd/src/PROVENANCE.txt)) | **GPL-3.0-or-later** ([`LICENSE`](LICENSE)). |

---

## Third-Party Components Linked into the PS Vita Binary (`eboot.bin`)

| Component | Authors / Upstream | License | License Text & Notes |
| --- | --- | --- | --- |
| **vitaGL** *(patched)* | Rinnegatamante & contributors ([github.com/Rinnegatamante/vitaGL](https://github.com/Rinnegatamante/vitaGL)) | **LGPL-3.0-or-later** (plus bundled `utils/` notices) | [`licenses/LGPL-3.0.txt`](licenses/LGPL-3.0.txt), [`licenses/COPYING`](licenses/COPYING), [`licenses/vitaGL-bundled-notices.txt`](licenses/vitaGL-bundled-notices.txt), [`licenses/Apache-2.0.txt`](licenses/Apache-2.0.txt) (`etc1_utils.c`). Statically linked with CBOC-Vita stability and direct-draw patches (modifications remain under vitaGL's LGPL-3.0-or-later terms; see [`docs/BUILDING-VITA.md`](docs/BUILDING-VITA.md) for relinking/build details). |
| **vitaShaRK** | Rinnegatamante ([github.com/Rinnegatamante/vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK)) | **LGPL-3.0-or-later** | [`licenses/LGPL-3.0.txt`](licenses/LGPL-3.0.txt). Statically linked shader-compiler wrapper; includes xxHash under BSD-2-Clause. |
| **libSceShaccCgExt** | bythos14 & contributors ([github.com/bythos14/SceShaccCgExt](https://github.com/bythos14/SceShaccCgExt)) | **GPL-3.0** | [`licenses/COPYING`](licenses/COPYING). Statically linked helper enabling Cg shader extensions with the user's `libshacccg.suprx`. |
| **Mbed TLS 3.6.8** | The Mbed TLS Project & contributors ([github.com/Mbed-TLS/mbedtls](https://github.com/Mbed-TLS/mbedtls), tag `mbedtls-3.6.8`, commit `82e69999f91126589a28b70dd75b69fbcabe2711`) | **Apache-2.0** *(dual-licensed Apache-2.0 OR GPL-2.0-or-later; used under Apache-2.0)* | [`licenses/Apache-2.0.txt`](licenses/Apache-2.0.txt). Pinned in [`platforms/vita-hd/net/vlink/deps/lock.json`](platforms/vita-hd/net/vlink/deps/lock.json); statically linked for HTTPS / TLS 1.3 online matchmaking. Public root CAs (Google Trust Services, ISRG / Let's Encrypt, SSL.com) are embedded from `ca-certificates` in `platforms/vita-hd/net/vlink/np_https_roots.h`. |
| **Monocypher 4.0.3** | Loup Vaillant, Michael Savage, Fabio Scotoni ([monocypher.org](https://monocypher.org/)) | **BSD-2-Clause OR CC0-1.0** | [`licenses/Monocypher-BSD-2-or-CC0.txt`](licenses/Monocypher-BSD-2-or-CC0.txt). Vendored in `platforms/vita-hd/net/vlink/online/third_party/monocypher/` (and `extern/monocypher/`) for X25519 key exchange and XChaCha20-Poly1305 session encryption. |
| **math-neon** | Lachlan Tychsen-Smith ([github.com/Rinnegatamante/math-neon](https://github.com/Rinnegatamante/math-neon)) | **MIT** | [`licenses/math-neon-MIT.txt`](licenses/math-neon-MIT.txt). Statically linked ARMv7 NEON math library. |
| **stb_vorbis 1.22** | Sean Barrett & contributors ([github.com/nothings/stb](https://github.com/nothings/stb)) | **Public Domain (Unlicense) OR MIT** | Notice retained in `src/pc/stb_vorbis.c`. Linked via `libpcsup.a` for Ogg Vorbis audio decoding. |
| **stb_image 2.29** | Sean Barrett & contributors ([github.com/nothings/stb](https://github.com/nothings/stb)) | **Public Domain (Unlicense) OR MIT** | Notice retained in `src/pc/stb_image.h`. Used by `src/pc/thp_jpeg.cpp` for software JPEG decoding of THP movie frames. |
| **DejaVu Sans Mono** *(rasterised 12x24 bitmap glyphs)* | Bitstream, Inc. & the DejaVu fonts contributors ([dejavu-fonts.github.io](https://dejavu-fonts.github.io/)) | **Bitstream Vera / DejaVu font license** ([`licenses/DejaVu.txt`](licenses/DejaVu.txt)) | Glyph bitmaps embedded in `platforms/vita-hd/src/bootui_font.h` for the boot and error screens. Copyright (c) 2003 Bitstream, Inc.; DejaVu changes are in the public domain. |
| **taiHEN import stubs** | Yifan Lu ([github.com/yifanlu/taiHEN](https://github.com/yifanlu/taiHEN)) | **MIT** | [`licenses/taiHEN-MIT.txt`](licenses/taiHEN-MIT.txt). Statically linked import stubs (`libtaihen_stub.a`). |
| **kubridge** *(weak import stubs only)* | bythos14 & contributors ([github.com/bythos14/kubridge](https://github.com/bythos14/kubridge)) | Attribution retained *(no license file present at pinned upstream commit)* | Weak import stubs (`libkubridge_stub_weak.a`) linked for optional cache/clock helpers; each call checks that the import is really bound first, so a missing or older plugin is safe. The `kubridge.skprx` kernel plugin is **not** bundled. |
| **Aurora (`mtx` math helpers)** | Luke Street & Aurora contributors ([github.com/encounter/aurora](https://github.com/encounter/aurora)) | **MIT** | [`extern/aurora/LICENSE`](extern/aurora/LICENSE). Used for matrix math (`libmtx.a`) and GX headers. |
| **xxHash** | Yann Collet ([github.com/Cyan4973/xxHash](https://github.com/Cyan4973/xxHash)) | **BSD-2-Clause** | [`vgx/vgx/third_party/LICENSE`](vgx/vgx/third_party/LICENSE). Used by VGX and the shader pack key cache. |
| **musl libm (`src/pc/libm/`)** | Rich Felker et al. (with Sun Microsystems & Bruce D. Evans permissive math notices) | **MIT** | [`src/pc/libm/LICENSE`](src/pc/libm/LICENSE). Deterministic trig/math functions (`pc_sinf`, `pc_cosf`, `pc_tanf`, `pc_atanf`, etc.) ensuring cross-console simulation parity. |
| **VitaSDK runtime libraries** | VitaSDK & upstream GNU/newlib/Pthreads-embedded contributors ([vitasdk.org](https://vitasdk.org/)) | **LGPL-2.1-or-later** (`libpthread`), **GPL-3.0 + GCC Runtime Library Exception** (`libstdc++`, `libgcc`), permissive notices (`newlib` `libc`/`libm`), generated `Sce*` stubs | [`licenses/LGPL-2.1.txt`](licenses/LGPL-2.1.txt), [`licenses/GCC-runtime-exception.txt`](licenses/GCC-runtime-exception.txt). Statically linked from the VitaSDK GCC 15.2.0 toolchain. |

---

## Optional / Build-Time & Non-Vita Repository Components

These components are present in the source repository but are **not** linked
into the shipping PS Vita release `eboot.bin`:

| Component | Location | License | Notes |
| --- | --- | --- | --- |
| **LLVM compiler-rt 18.1.3** *(profile runtime)* | `platforms/vita-hd/src/pgo/compiler-rt/` | **Apache-2.0 WITH LLVM-exception** | [`licenses/LLVM-compiler-rt-LICENSE.TXT`](licenses/LLVM-compiler-rt-LICENSE.TXT). Opt-in PGO capture builds only (`TC_VGX_PGO=gen`); never linked into release builds. Provenance in [`platforms/vita-hd/src/pgo/compiler-rt/SOURCE.txt`](platforms/vita-hd/src/pgo/compiler-rt/SOURCE.txt). |
| **jech/dht & Steve Reid SHA-1** | `extern/dht/` | **MIT** (`dht.c`/`.h`) & **Public Domain** (`sha1.c`/`.h`) | Inherited from `melee-pc` for PC serverless netplay; not built on PS Vita. |
| **mDNS (`src/pc/mdns/`)** | `src/pc/mdns/` | **Unlicense** ([`src/pc/mdns/LICENSE`](src/pc/mdns/LICENSE)) | Inherited from `melee-pc`; not built on PS Vita. |
| **Liberation Sans & Noto Sans SemiCondensed** | `resources/*.ttf` | **SIL Open Font License 1.1** ([`resources/FONT-LICENSE.txt`](resources/FONT-LICENSE.txt)) | Inherited PC launcher fonts; not bundled in the PS Vita VPK. |

---

## User-Supplied Sony System Software (Not Distributed)

* **`libshacccg.suprx`** (PlayStation Vita runtime shader compiler) is
  proprietary Sony Interactive Entertainment software. It is **not** included
  in this repository or VPK and must already be installed in `ur0:data/` on the
  user's console.
* **No Nintendo game files, ROMs, or disc assets** are included in this
  repository or VPK.
