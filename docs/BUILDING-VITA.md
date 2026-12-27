# Building Melee HD for PS Vita & PS TV

This document describes the reproducible build workflow used to compile,
profile-optimize, and package **Super Smash Bros. Melee HD** (`MLHD00001`) for
PlayStation Vita and PlayStation TV. Building from source requires **no
Nintendo game data or disc assets**.

> **Note:** [`docs/building.md`](building.md) and
> [`docs/architecture.md`](architecture.md) are inherited documentation for the
> upstream `melee-pc` PC/Vulkan port. Use this guide for the PS Vita build.

---

## 0. Build Scripts (Start Here)

The scripts that produce the release VPK live in the repository under
[`platforms/vita-hd/build-hd/`](../platforms/vita-hd/build-hd/):

| Step | What it does |
| --- | --- |
| Ninja generation (`gen_ninja.py`) | Writes `build.ninja` for the GCC archives (`libgame.a`, `libplatform.a`, ...) and the Clang ThinLTO renderer object, with the flags in Section 4 |
| Container build (`hd-inner.sh`) | Runs inside the build container: Ninja, then the link step |
| Link and package (`hd-link.sh`) | Final link, `eboot.bin`, `param.sfo` (`TITLE_ID=MLHD00001`, `APP_VER=01.00`, title "Melee HD") and the VPK with the shader pack (Section 7) |
| Host wrapper (`run-hd.sh`) | Starts the container with the repository, `/vdeps` and `/tls` mounted |
| Release recipe (`release.sh [name]`) | Pins the release set: `TC_PLAYER=1 HD_RELEASE=1 HD_LDEXTRA=""`, GCC and Clang PGO (`TC_PGO=use TC_PGO_DIR=/profile/gcc TC_VGX_PGO=use TC_VGX_PROFDATA=/profile/vgx.profdata`) and the shader pack (`MELEE_HD_SHADERPACK`), then builds `Melee-HD-Vita.vpk`. `HD_RELEASE=1` stops the build on a missing pack, a failed `tools/check_release_elf.py` or an unguarded `ku*` call |

The patched vitaGL used by the release (Section 2) is built by the same
folder's dependency scripts, so the LGPL relink path in Section 9 uses only
files from this repository. Shipping builds set `TC_PLAYER=1`, which defines
`MELEE_VITA_RELEASE=1`: `config.txt` then only accepts the allowlisted
player keys (see [`docs/TECHNICAL.md`](TECHNICAL.md#configtxt-switches)).

`HD_VGL_LIB=<path to libvitaGL.a>` links another vitaGL build (its own `include/` comes first, and a generated `vgl_build_id.h` keys the shader card cache). The shipped library is the in-tree recipe (all patches in `dependencies/vitagl`, built by `tools/build_vita_deps.sh`). `.github/workflows/ci.yml` runs the host tests on every push (`run_tests.sh`, the audio and hdnet suites, the release ELF checker self-test).

The sections below document what those scripts do, for anyone porting the
build to another setup.

---

## 1. Toolchain & Prerequisites

Melee HD uses a **dual-compiler** ARMv7-A hard-float build (`cortex-a9`, NEON):

| Tool | Version / Role | Why It Is Required |
| --- | --- | --- |
| **VitaSDK** (`arm-vita-eabi-gcc`, `arm-vita-eabi-g++`, `vita-elf-create`, `vita-make-fself`, `vita-mksfoex`, `vita-pack-vpk`) | GCC 15.2.0 (`VITASDK=/opt/vitasdk`) | Compiles `src/melee/`, `src/sysdolphin/`, `sdk-gx/`, `platforms/vita-hd/`, `mtx`, `libm`, and `pcsup`. **GCC is mandatory** for the decompiled game code because it relies on `__attribute__((scalar_storage_order("big-endian")))` and `-fexec-charset=CP932` (Clang silently ignores `scalar_storage_order`). |
| **Clang / LLVM** (`clang++`, `ld.lld`, `llvm-profdata`) | LLVM 18.x (`--target=arm-vita-eabi` against VitaSDK sysroot) | Compiles the C++20 VGX renderer (`vgx/`) and `sdk-gx/port/gx_glue.cpp` with `-O3 -flto=thin`, then merges them into a single relocatable ThinLTO object (`vgx_glue_thinlto.o`) via `ld.lld -r --lto-O3`. |
| **Ninja** & **CMake** | Ninja 1.10+, CMake 3.16+ | Fast parallel builds (`build.ninja` for the full Vita build; CMake for the host harness and standalone platform library). |
| **Python 3** | 3.10+ | Build/Ninja generation, `cook_melee.py`, LiveArea placeholder art generation, and verification scripts. |
| **Docker / Podman** *(recommended)* | Reproducible build container | Keeps VitaSDK, Clang 18, prebuilt Vita libraries, and Mbed TLS pinned and isolated from the host OS. |

---

## 2. Prebuilt Vita Library Dependencies

Before linking the Vita ELF, build and stage the following static libraries into
two prefixes (mounted inside the build container as `/vdeps` and `/tls`):

1. **Graphics & System Prefix (`/vdeps`):**
   - **`libvitaGL.a`** — Rinnegatamante's [vitaGL](https://github.com/Rinnegatamante/vitaGL) (`LGPL-3.0-or-later`) with CBOC-Vita stability and direct-draw (`GXV_GXM_DIRECT`) patches.
   - **`libvitashark.a`** — [vitaShaRK](https://github.com/Rinnegatamante/vitaShaRK) (`LGPL-3.0-or-later`).
   - **`libSceShaccCgExt.a`** — [SceShaccCgExt](https://github.com/bythos14/SceShaccCgExt) (`GPL-3.0`).
   - **`libmathneon.a`** — [math-neon](https://github.com/Rinnegatamante/math-neon) (`MIT`).
   - **`libtaihen_stub.a`** — [taiHEN](https://github.com/yifanlu/taiHEN) import stubs (`MIT`).
   - **`libkubridge_stub_weak.a`** — [kubridge](https://github.com/bythos14/kubridge) weak import stubs (plugin itself is not bundled).
2. **TLS Prefix (`/tls`):**
   - **`libmbedtls.a`, `libmbedx509.a`, `libmbedcrypto.a`** — **Mbed TLS 3.6.8** (`Apache-2.0`), pinned in [`platforms/vita-hd/net/vlink/deps/lock.json`](../platforms/vita-hd/net/vlink/deps/lock.json) (`commit 82e69999f91126589a28b70dd75b69fbcabe2711`). Build from the unmodified checkout using `platforms/vita-hd/net/vlink/deps/Makefile.mbedtls` and `np_user_config.h`.

See [`THIRD_PARTY_NOTICES.md`](../THIRD_PARTY_NOTICES.md) for complete license
attribution and texts.

---

## 3. Repository Layout (Vita Build Targets)

| Directory | Archive / Output | Compiler | Notes |
| --- | --- | --- | --- |
| `src/melee/`, `src/sysdolphin/` | `libgame.a` | VitaSDK GCC (`-std=gnu11`) | Decompiled game & SysDolphin; `-ffp-contract=off -fno-fast-math -fno-math-errno` + vendored `pc_trig.h` for lockstep determinism. |
| `sdk/dolphin/src/dolphin/gx/`, `sdk-gx/port/gx_fifo_gc.c` | `libsdkgx.a` | VitaSDK GCC (`-O3`) | Retail GX command encoding into the VGX staging FIFO (`-DPORT_GX=1`). |
| `extern/aurora/` (`mtx`) | `libmtx.a` | VitaSDK GCC (`-O3`) | Matrix math helpers. |
| `src/pc/libm/` | `liblibm.a` | VitaSDK GCC (`-O3`) | Deterministic musl-derived trig/math (`pc_sinf`, `pc_cosf`, etc.). |
| `src/pc/{misc,region,stb_vorbis,net_sfx}.c` | `libpcsup.a` | VitaSDK GCC (`-O2`) | Minimal shared support subset (PC launcher/updater/rollback are **not** linked). |
| `platforms/vita-hd/src/`, `platforms/vita-hd/net/` | `libplatform.a` | VitaSDK GCC / G++ | OS, disc, pad, card, audio, THP, Boot UI, HD Settings, title art, VLink/HDNet. |
| `vgx/vgx/src/`, `sdk-gx/port/gx_glue.cpp`, `platforms/vita-hd/src/vgx_host_vita_hd.cpp` | `vgx_glue_thinlto.o` *(or `libglue.a` + `libvgx.a`)* | Clang 18 (`-std=gnu++20 -O3 -flto=thin`) | VGX front end, Vita GLES2 back end (`-DVGX_SLIM_MELEE=1`), and host bridge. |

---

## 4. Docker + Ninja Compilation & Link Workflow

### Required Compiler & Linker Flags

* **Game & platform ABI flags (GCC):**
  ```text
  -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard
  -fsigned-char -fno-short-enums -fwrapv -fno-strict-aliasing
  -ffunction-sections -fdata-sections -fno-unwind-tables -fno-asynchronous-unwind-tables
  -ffp-contract=off -fno-fast-math -fno-math-errno -fno-trapping-math
  -fno-builtin-sinf -fno-builtin-cosf -fno-builtin-tanf -fno-builtin-atanf
  -fexec-charset=CP932 -Wno-scalar-storage-order
  -DTARGET_PC=1 -DTARGET_VITA=1 -DMELEE_PC=1 -DMELEE_PAD_STACK_NOP=1 -DPORT_GX=1
  ```
  Each game TU force-includes `platforms/vita-hd/game_compat/vita_compat.h` and
  `src/pc/libm/pc_trig.h`. Release builds add `-DNDEBUG` and (for shipping
  player builds) `-DMELEE_VITA_RELEASE=1`.

* **VGX renderer & glue flags (Clang 18):**
  ```text
  --target=arm-vita-eabi --sysroot=$VITASDK/arm-vita-eabi
  -mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -mthumb
  -std=gnu++20 -O3 -flto=thin -fomit-frame-pointer
  -fsigned-char -fno-short-enums -fno-strict-aliasing -fwrapv -femulated-tls -fno-pic -munaligned-access
  -fno-exceptions -fno-rtti -fno-unwind-tables -fno-asynchronous-unwind-tables
  -D__vita__ -D__VGX_VITA__ -DVGX_VITA_NO_GL_ROUTING -DVGX_SLIM_MELEE=1 -DNDEBUG
  ```
  Link all ThinLTO bitcode objects into a single relocatable object before the
  final VitaSDK GCC link:
  ```sh
  ld.lld -r --lto-O3 --lto-CGO3 -m armelf \
    -mllvm -emulated-tls -mllvm -function-sections -mllvm -data-sections \
    -o vgx_glue_thinlto.o obj/vgx/*.o obj/glue/*.o
  ```

* **Final VitaSDK link (`arm-vita-eabi-g++`):**
  Link `anchor.o` plus `--start-group libplatform.a libgame.a libsdkgx.a libmtx.a liblibm.a libpcsup.a vgx_glue_thinlto.o /tls/lib/libmbed{tls,x509,crypto}.a --end-group`, followed by `/vdeps/lib/{libvitaGL,libvitashark,libSceShaccCgExt,libmathneon,libtaihen_stub,libkubridge_stub_weak}.a` and the VitaSDK system stubs (`SceGxm`, `SceDisplay`, `SceCtrl`, `SceMotion`, `SceTouch`, `SceAudio`, `SceKernelThreadMgr`, `SceSysmem`, `SceIofilemgr`, `SceProcessmgr`, `SceShaccCg`, `SceCommonDialog`, `SceKernelDmacMgr`, `SceAppUtil`, `SceAppMgr`, `SceLibKernel`, `SceKernelModulemgr`, `SceRtc`, `ScePower`, `SceJpeg`, `SceSysmodule`, `SceNet`, `SceNetCtl`, `ScePspnetAdhoc_stub_weak`, `SceIme`, `pthread`, `m`).

  Required linker options:
  - `-Wl,-q -Wl,-z,nocopyreloc -Wl,--defsym=__sce_headroom=0x1000 -Wl,--gc-sections`
  - Fast TLS & env-cache wraps: `--wrap=__getreent`, `--wrap=pte_osTlsGetValue`, `--wrap=__emutls_get_address`, `--wrap=getenv`, `--wrap=setenv`, `--wrap=unsetenv`, `--wrap=putenv`
  - Test builds only (not the release): GXM wait-stats wraps (`--wrap=sceGxm{BeginScene,EndScene,Draw,Finish,...}`, `--wrap=sceKernelWaitSema`, `--wrap=sceKernelDelayThread`) and the exit-trace wraps
  - File, thread and allocator guards: `--wrap=fopen,freopen,fdopen,tmpfile,fclose,remove,_lseek_r,__sfp,__sfp_lock_acquire,__sfp_lock_release,pthread_create,pte_osSemaphoreCancellablePend` (`stdio_guard.cpp`) and `--wrap=vglMalloc,vglCalloc,vglMemalign,vglRealloc` (`vgl_alloc_wrap.cpp`)
  - NEON memory routines: `--wrap=memcpy,memmove,memset` and the `__aeabi_mem{move,clr,set}{,4,8}` forms (`pk_neon_memops.c`, `TC_NEON_MEMOPS=0` turns them off)
  - Hot-code ordering: `--section-ordering-file` with `$MELEE_HD_PGO/hot_order.ld` when present (`HD_HOT_ORDER=0` off)
  - Required-symbol guards: `--require-defined=pthread_cancel`, `--require-defined=kuKernelFlushCaches`, `--require-defined=kuPowerGetSysClockFrequency`, `--require-defined=sceImeDialog{Init,GetStatus,GetResult,Term,Abort}`
  - kubridge guard wraps: `--wrap=kuKernelFlushCaches`, `--wrap=kuPowerGetSysClockFrequency`. Each wrapper checks that the import stub was really bound by the loader before calling it, so a console with an older kubridge (without `kuPowerGetSysClockFrequency`, new in 0.3.1) or none at all starts normally (the Galaxy 3.2.1 fix).

### Standalone Platform Library Check (CMake)

You can also compile `platforms/vita-hd/` standalone via CMake (for library
verification or linking against prebuilt game/renderer archives):

```sh
cmake -S platforms/vita-hd -B build-vita \
  -DCMAKE_TOOLCHAIN_FILE="$VITASDK/share/vita.toolchain.cmake" \
  -DCMAKE_BUILD_TYPE=Release
cmake --build build-vita
```

---

## 5. Dual-Compiler Profile-Guided Optimization (PGO)

Release builds apply on-Vita PGO profiles to both the GCC groups and the Clang
VGX ThinLTO object:

Profiles belong to one version of the source. GCC and Clang drop the counts of any function whose code changed, and the release flags hide
the warnings (`-Wno-coverage-mismatch`, `-Wno-profile-instr-out-of-date`), so **capture again after the last code change** of a release.
The profiles (`gcc/`, `vgx.profdata`, `hot_order.ld`) are not in the repository; a build without them (`TC_PGO= TC_VGX_PGO=`) works and is slower.

1. **Capture build:** `TC_PLAYER=0 TC_PGO=gen TC_VGX_PGO=gen run-hd.sh all pgo-gen`.
2. **Capture on the Vita:** run a main-menu pass, a four-player Fountain of Dreams match with items and a loop over several stages
   (`MELEE_DEBUG_VS_LOOP`, `MELEE_EXIT_AFTER_FRAMES` so that each run exits by itself). The GCC counters are written to
   `ux0:data/melee-hd/gcov.bin` and the Clang counters to `ux0:data/melee-hd/pgo.profraw`; pull both after each run, before the next one overwrites them.
3. **Merge:**
   ```sh
   python3 platforms/vita-hd/build-hd/unpack_gcov.py gcov.bin $MELEE_HD_PGO/gcc    # the broadest run; arm-vita-eabi-gcov-tool merge can add more
   llvm-profdata merge -output=$MELEE_HD_PGO/vgx.profdata *.profraw
   ```
4. **Hot-code order:** remove any old `$MELEE_HD_PGO/hot_order.ld`, build once with `release.sh`, then
   ```sh
   python3 platforms/vita-hd/build-hd/make_hot_order.py make --profdata $MELEE_HD_PGO/vgx.profdata --map <out>/melee_hd.map --out $MELEE_HD_PGO/hot_order.ld
   ```
5. **Release build:** `release.sh` again. `hd-link.sh` checks the order file against the new map and stops a release if it does not match.
6. **Check for stale counts** (should be close to zero): compile the changed files with `-w` and `-Wno-coverage-mismatch` removed and look for
   `number of counters ... have changed`, `control flow of function ... does not match` (GCC) and `function control flow change detected` (Clang).

## 6. Precompiled Shader Pack Pipeline

To avoid long first-time runtime shader compiles on players' consoles, harvest
and precompile the SGX543 shader pack matching your exact build's text-switch
profile word. Full details live in [`docs/SHADERPACK.md`](SHADERPACK.md):

1. **Harvest on Host:** Build the host GX harness (`cmake -S host -B build-host-gx -G Ninja -DMELEE_HOST_GX=sdk -DMELEE_HOST_GX_BACKEND=gl && ninja -C build-host-gx`) and `tools/shaderpack/mhs_tool`, then run `tools/shaderpack/harvest.sh` with the exact same `GXV_*` switches used by the console build (the menus leg needs `GXV_MENU60=4 GXV_FOGCUT=1`; the final pack must cover items, menus, CSS, results, all stages and the 1P modes).
2. **Merge:** Combine per-scene `.mhs` dumps with `mhs_tool merge shaderlist.mhs *.mhs`.
3. **Compile on Retail Vita:** Copy `shaderlist.mhs` to `ux0:data/melee-hd/`, set `MELEE_SHADERPACK_COMPILE=2` in `ux0:data/melee-hd/config.txt`, and run once on a PS Vita with `libshacccg.suprx` to generate `ux0:data/melee-hd/shaderpack.vsp`.
4. **Verify ABI Match:** Confirm the pack header ABI hash matches the `shaderpack: abi <hex>` line of your release `eboot.bin` (any shader-text or `vitaGL` ABI change requires re-compiling the pack).

---

## 7. Packaging the VPK

Strip debug symbols, convert the ELF to a Vita FSELF (`eboot.bin`), build
`param.sfo`, and pack the VPK with original placeholder LiveArea PNGs
(8-bit indexed palette PNGs: `icon0.png` `128×128`, `bg0.png` `840×500`,
`startup.png` `280×158`, plus `template.xml`) and the compiled shader pack. `hd-link.sh` also packs the licence texts into `app0:licenses/`:

```sh
arm-vita-eabi-strip --strip-debug -o melee_hd_stripped.elf melee_hd.elf
vita-elf-create melee_hd_stripped.elf melee_hd.velf
vita-make-fself -c melee_hd.velf eboot.bin
vita-mksfoex -s TITLE_ID=MLHD00001 -s APP_VER=01.00 -d ATTRIBUTE2=12 "Melee HD" param.sfo

vita-pack-vpk -s param.sfo -b eboot.bin \
  -a sce_sys/icon0.png=sce_sys/icon0.png \
  -a sce_sys/livearea/contents/bg0.png=sce_sys/livearea/contents/bg0.png \
  -a sce_sys/livearea/contents/startup.png=sce_sys/livearea/contents/startup.png \
  -a sce_sys/livearea/contents/template.xml=sce_sys/livearea/contents/template.xml \
  -a shaderpack.vsp=shaderpack/melee-hd.vsp \
  Melee-HD-Vita.vpk
```

---

## 8. Host Verification & Unit Tests (No Vita Required)

Run the non-disc host suites after modifying platform, renderer, or netplay code:

```sh
platforms/vita-hd/tests/run_tests.sh          # pacer, disc/cook, cores, stick pipeline, title art, boot UI
platforms/vita-hd/tests/syntax_check.sh       # ARM cross-syntax check against stub psp2 headers
host/tests/run_skin_test.sh                   # bit-exact skin worker verification
platforms/vita-hd/net/tests/run_host_netplay.sh # deterministic lockstep netplay harness
```

---

## 9. Relinking LGPL Components (`vitaGL`, `vitaShaRK`)

To relink Melee HD against a modified `libvitaGL.a` or `libvitashark.a`:

1. Build your modified `libvitaGL.a` / `libvitashark.a` with VitaSDK GCC 15.2.0
   using matching ABI flags (`-mcpu=cortex-a9 -mfpu=neon -mfloat-abi=hard -fsigned-char -fno-short-enums`).
2. Place the replacement archive in `/vdeps/lib/`.
3. Re-run the final `arm-vita-eabi-g++` link and VPK packaging commands in
   Sections 4 and 7. (If your `vitaGL` modification changes shader binary
   compatibility, also rebuild `shaderpack.vsp` per Section 6.)

---

## Further Vita Technical Documentation

- [Boot UI & Error Screens](BOOTUI.md)
- [Shader Pack Pipeline](SHADERPACK.md)
- [Skin Worker](SKIN_WORKER.md)
- [Technical Notes & Switches](TECHNICAL.md)
- [CPU Cores & Thread Table](../platforms/vita-hd/docs/CORES.md)
- [Disc Layer, Cook Tool & RAM Cache](../platforms/vita-hd/docs/DISC.md)
- [Frame Pacing & Alarm Delivery](../platforms/vita-hd/docs/PACING.md)
