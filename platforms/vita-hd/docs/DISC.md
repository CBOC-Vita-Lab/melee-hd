# Disc layer, cook step and RAM cache

`src/disc.c` gives dvd.c one absolute-offset read over two layouts of the player's own copy of the game:

1. Raw image: `ux0:data/melee-hd/GALE01.iso` (legacy `ux0:data/melee/GALE01.iso` accepted). Standard 1,459,978,240 byte or trimmed/scrubbed images, FST must be intact.
2. Cooked tree: `ux0:data/melee-hd/game/` with `sys/{boot.bin,bi2.bin,apploader.img,main.dol,fst.bin}` and `files/<path>`. Dolphin's "Extract Entire Disc" layout (flat `files/`) is accepted too.

Cooked wins when `sys/boot.bin` exists. `startAddr` stays the original disc offset (the game stores it in DVDFileInfo and computes with it), the FST is kept with original offsets, the file table is sorted by offset (binary search), and a read that crosses a gap reads zero for the padding (the drive's 32-byte rounding). Reads of unrelated pseudo-files (boot.bin, fst.bin, main.dol) are served from `sys/`.

## Why cook (design, same idea as Galaxy `tools/cook`)
A per-file read has no seek into a 1.4 GB image, the Vita card is exFAT (large files slow to open) and mods/HD replacements become a plain file drop. `tools/cook_melee.py <iso> <out>` extracts the FST; a directory with more than 64 files gets `_bkNN` bucket folders (n = ceil(files/32); bucket = FNV-1a32 of the lower-case name mod n; the same rule as Galaxy, so a directory never holds thousands of entries); `--flat` skips buckets; `--verify OUT [ISO]` compares every byte; `--self-test` builds a synthetic disc (`make_fake_iso`) and round-trips it. It writes `cook.json` with the rule parameters. Only the player's own copy is read; nothing game-derived is in this repo.

## Overlay
`ux0:data/melee-hd/overlay/<disc path>` replaces individual disc files at mount (up to 2,048 overlay entries, up to 2 GB per file). It generalises melee-Vita's Giga Bowser costume overlay for data-only file replacement; code mods that patch `main.dol` are not supported.

## RAM cache (`src/disc_cache.c`, hooks in `file_cache_hooks.c`)
Whole-file LRU keyed by disc offset; a pinned set (at most 60% of the budget, never evicted); budget `cache_mb` (default 48 MiB, EST for a 128 MiB-class process heap); a preload worker on the DVD role; hits tolerate the game's 32-byte rounding (zero-filled tail under 2048 bytes). The game-visible hooks are melee-pc's `pc_file_cache_get / _get_size / _put / _require / _start_prewarm` (put is capped at 16 MiB, refused when the size is not the disc's).

`melee_disc_cache_preload_menus()` (called after mount) pins melee-pc's menu set. Match-load prefetching is wired and verified directly from the game's file tables via `Player_PcPrefetch` -> `ftData_PcPrefetch` (called on CSS exit in `mncharsel.c`) and `Stage_PcPrefetch` -> `Ground_PcPrefetch` (called on SSS hover and exit in `mnstagesel.c`), warming `Pl<xx><costume>.dat`, `Pl<xx>.dat`, the stage `Gr*.dat`, `.usd` language files, and effect `Ef*.dat` into the RAM cache ahead of match load (`melee_disc_cache_preload_match` remains available as a direct platform hook; announcer `.hps` streams are not cached).

## Verified on retail hardware
Real FST path layout and sizes, root directory bucket counts, pinned set sizes against the budget, full-image cook + verify, and exFAT card read performance have been verified against retail GALE01 dumps on PS Vita.
