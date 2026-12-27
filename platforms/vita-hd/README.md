# Melee HD — PS Vita & PS TV Platform Layer

The OS / DVD / PAD / CARD / VI / AX / THP / Boot UI / HD Settings / Title Art /
Multiplayer services of **Super Smash Bros. Melee HD** (`platforms/vita-hd/`),
initially derived from `melee-Vita` (`GPL-3.0-or-later`; per-file provenance in
[`src/PROVENANCE.txt`](src/PROVENANCE.txt)) and rebuilt around the **VGX HD**
renderer (`vgx/` + `sdk-gx/`), the **VLink / HDNet** multiplayer stack
(`net/`), and CBOC-Vita's multi-core policy.

## Platform Docs

- [Cores & Thread Table](docs/CORES.md)
- [Frame Pacing](docs/PACING.md)
- [Disc Layer, Cook Tool & RAM Cache](docs/DISC.md)
- [Building Melee HD for PS Vita](../../docs/BUILDING-VITA.md)
- [Boot UI](../../docs/BOOTUI.md)
- [Shader Pack Pipeline](../../docs/SHADERPACK.md)
- [Skin Worker](../../docs/SKIN_WORKER.md)

## Layout

- `src/`: OS & frame-clock alarms (`os.c`), vcount pacer (`pace.c`, `vita_pace_core.h`), display (`vi.c`), disc/ISO/cooked reader & RAM cache (`dvd.c`, `disc.c`, `disc_cache.c`, `file_cache_hooks.c`), heap (`heap.c`), hardware-paced AX audio mixer (`audio.c`), Vita/PS TV pad mapping & stick pipeline (`pad.c`, `pad_mapping.h`), Memory Card store (`card.c`), THP/hardware JPEG movie decode (`thp.c`, `jpeg_hw.c`), widescreen camera/bounds (`widescreen.c`), persistent options & `config.txt` (`options.c`, `hdset.c`), core placement & CapUnlocker probe (`vita_cores.cpp`), clocks & sleep/resume power callbacks (`clocks.c`), Boot UI (`bootui*.c`), LiveArea title-art worker (`title_art.cpp`, `title_art_core.h`), and VGX Vita host/shaderpack glue (`vgx_host_vita_hd.cpp`, `vgx_shaderpack_hd.cpp`).
- `net/`: Delay-based lockstep netplay engine (`hdnet_*`), online service client (`hdsvc.cpp`), and vendored VLink / STUN / TURN / Ad-Hoc / TLS 1.3 stack (`net/vlink/`).
- `game_compat/vita_compat.h`: Force-included compatibility shim for game translation units.
- `tools/cook_melee.py`: Disc extraction/cooking and verification utility.
- `tests/`: Host unit tests (`tests/run_tests.sh`) and ARM cross-syntax check (`tests/syntax_check.sh`).
- `livearea/`: Placeholder LiveArea packaging directory (no Nintendo artwork committed).

## Building & Testing

See [`docs/BUILDING-VITA.md`](../../docs/BUILDING-VITA.md) for the full
dual-compiler (VitaSDK GCC + Clang ThinLTO + PGO + shaderpack) VPK build
workflow. Host tests run without a Vita or game disc:

```sh
platforms/vita-hd/tests/run_tests.sh
platforms/vita-hd/tests/syntax_check.sh
```
