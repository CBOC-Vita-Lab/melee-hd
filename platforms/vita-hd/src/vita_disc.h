/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The disc layer under dvd.c: one read interface over two layouts of the player's own game, plus the RAM file cache.  docs/DISC.md. */
#ifndef MELEE_HD_VITA_DISC_H
#define MELEE_HD_VITA_DISC_H

#include <stdint.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { MELEE_DISC_NONE = 0, MELEE_DISC_ISO = 1, MELEE_DISC_COOKED = 2 } MeleeDiscMode;

/* One file of the disc's file table (or one of the three system pseudo-files: boot.bin, fst.bin, main.dol). */
typedef struct MeleeDiscFile {
    uint32_t offset;       /* absolute offset on the original disc: the number the game's DVDFileInfo.startAddr holds */
    uint32_t size;
    uint32_t fst_index;    /* index in the FST; 0xFFFFFFFF for a system pseudo-file */
    uint32_t path_hash;    /* FNV-1a of the lower-case path: cache key and lookup */
    int32_t cache_slot;    /* disc_cache.c bookkeeping (-1 = not cached) */
} MeleeDiscFile;

/* Mount: the cooked tree (MELEE_HD_GAME_DIR/sys/boot.bin present) wins over the raw ISO.  Returns the mode, or MELEE_DISC_NONE.
 * `root_override` (tests, config.txt disc_root=) replaces the default locations: a directory (cooked) or an .iso file. */
MeleeDiscMode melee_disc_mount(const char* root_override);
void melee_disc_unmount(void);
MeleeDiscMode melee_disc_mode(void);
const char* melee_disc_mode_name(void);
const char* melee_disc_source_path(void);   /* the mounted ISO file or cooked folder ("" when nothing is mounted): for the boot log line */

int melee_disc_header(uint8_t out[0x440]);                 /* 0 ok */
const uint8_t* melee_disc_fst(uint32_t* size_out);          /* the whole FST, owned by the layer */
uint8_t* melee_disc_read_dol(uint32_t* size_out);           /* malloc'd main.dol (fonts are lifted from it), caller frees */

/* Thread-safe absolute read: `len` bytes at disc offset `offset`.  The range may cross file ends and gaps: bytes that belong to no file read
 * as zero (the DVD drive's 32-byte rounding reads the padding between files).  Returns len or < 0.  Serves from the RAM cache when it can. */
int32_t melee_disc_read(void* out, uint32_t len, uint32_t offset);

/* The file that holds this offset, or NULL.  Valid until unmount. */
const MeleeDiscFile* melee_disc_file_at(uint32_t offset);
const MeleeDiscFile* melee_disc_file_by_path(const char* path);   /* "/MvOpen.mth" or "MvOpen.mth", case-insensitive, no overlay */
uint32_t melee_disc_file_count(void);

/* For streaming readers that own a descriptor (the opening movie / audio): where does this file live as a plain host file?  ISO: the ISO path
 * with the file's offset as `base`; cooked: the file itself with base 0.  `overlay` files resolve to the overlay file. */
typedef struct MeleeDiscExtent { char path[200]; uint64_t base; uint32_t size; } MeleeDiscExtent;
int melee_disc_locate(const char* name, MeleeDiscExtent* out);   /* 0 ok */

/* Overlay / drop-in mods: ux0:data/melee-hd/mods/<path> (and uma0:.../mods/, with legacy fallback overlay/) replaces the disc's file of that path. */
const char* melee_disc_overlay_path(const char* disc_path, char* buffer, size_t size);
/* The mod / overlay folders are listed ONCE (at mount, or by rescan): a lookup is a table search, and an empty folder costs no syscall at all.
 * `dir` NULL = the default folders (mods/, uma0:mods/, overlay/; tests pass their own).  MELEE_MODS=0 skips scanning (Safe Start bypass). */
void melee_disc_overlay_rescan(const char* dir);
uint32_t melee_disc_overlay_count(void);
int melee_disc_has_overlay(const char* disc_path);          /* 1 when an overlay file replaces this disc path (the RAM cache must not serve the disc's copy) */

/* Indexed overlay lookup & reading: backed by an 8-slot LRU refcounted FD cache (up to 2048 files, up to 2 GiB each). */
int32_t melee_disc_overlay_find_index(const char* disc_path, uint32_t* size_out); /* >= 0 overlay index, or -1 */
int32_t melee_disc_overlay_read(uint32_t idx, void* out, uint32_t len, uint32_t file_offset);
uint32_t melee_disc_overlay_size(uint32_t idx);                                   /* 0 if out of range */

/* Online determinism classification of active overlays:
 *   NONE / VISUAL: online & Ranked safe (audio, movies, UI/HUD, trophies, fighter costume skins Pl<XX><CC>.dat != AJ)
 *   STAGE:         custom stage files (Gr*.dat) — allowed in Rooms / LAN / Nearby with matching peers, blocked in Ranked & Quick Join
 *   GAMEPLAY:      fighter/item/common/effect/AJ or unrecognized .dat — allowed in Rooms / LAN / Nearby with matching peers, blocked in Ranked & Quick Join */
typedef enum MeleeModClass {
    MELEE_MOD_NONE = 0,
    MELEE_MOD_VISUAL = 1,
    MELEE_MOD_STAGE = 2,
    MELEE_MOD_GAMEPLAY = 3
} MeleeModClass;

int melee_disc_mod_class(void);              /* highest MeleeModClass among active overlays */
uint32_t melee_disc_gameplay_mod_hash(void); /* 0 when vanilla or visual-only; non-zero 32-bit FNV-1a hash of sorted Stage/Gameplay paths + contents */

/* Load-time diagnostics: bytes and wall time the disc layer spent on reads that missed the RAM cache (the SD card / ISO), and a log line sink
 * ("[disc] ..." in the platform log on the Vita, stderr on the host when MELEE_DISC_LOG is set). */
typedef struct MeleeDiscIoStats { uint64_t reads, bytes, us; } MeleeDiscIoStats;
void melee_disc_io_stats(MeleeDiscIoStats* out);
void melee_disc_log(const char* format, ...);

/* ---- RAM cache (disc_cache.c).  Whole files, LRU, a pinned set that is never evicted, filled by a preload worker. */
typedef struct MeleeDiscCacheStats {
    uint32_t hits, misses, preloaded_files, evictions, pinned_files;
    uint64_t bytes_used, budget, hit_bytes, miss_bytes;
} MeleeDiscCacheStats;

void melee_disc_cache_init(uint64_t budget_bytes);
void melee_disc_cache_shutdown(void);
/* Queue a file for loading (asynchronous, on the DVD role thread).  pinned = never evicted.  Unknown names are ignored. */
void melee_disc_cache_preload(const char* path, int pinned);
void melee_disc_cache_preload_list(const char* const* paths, int count, int pinned);
/* The set a menu session needs (the files melee-pc's file_cache.cpp pins), and the set a match needs given the file names the game derives from
 * the chosen fighters, costumes and stage (see docs/DISC.md "what a match needs"). */
void melee_disc_cache_preload_menus(void);
void melee_disc_cache_preload_match(const char* const* fighter_files, int fighter_count, const char* stage_file);
/* Load-time marks (game scene changes: pc_file_cache_mark): one log line with the time since the previous mark, the cache hit / miss bytes and the
 * SD read rate since the previous mark.  tag is free text ("css_exit", "sss_exit", "scene 3", "vs_frame"). */
void melee_disc_cache_mark(const char* tag, int arg);
/* Synchronous variants for tests and for the loading screen ("wait until the match files are in RAM"). */
int melee_disc_cache_load_now(const char* path, int pinned);
int melee_disc_cache_busy(void);                                  /* preload jobs still queued or running */
void melee_disc_cache_set_heap_probe(uint64_t (*probe)(void));   /* tests: replace the libc-heap free-bytes probe */
uint64_t melee_disc_cache_headroom_limit(void);                   /* bytes the cache may still take from the libc heap (UINT64_MAX when not limited) */
int melee_disc_cache_contains(const MeleeDiscFile* file);
void melee_disc_cache_stats(MeleeDiscCacheStats* out);
/* Whole-file access for the game's own cache hooks (src/pc/file_cache.h: pc_file_cache_get / _get_size / _put / _require, called from lbfile.c).
 * `path` is the name the game uses ("PlFxNr.dat"), relative to the disc root.  put stores a copy of data the game has just loaded (unpinned, LRU). */
int melee_disc_cache_get_size(const char* path, size_t* size_out);                  /* 1 when the whole file is in RAM */
int melee_disc_cache_get_file(const char* path, void* dst, size_t* size_out);       /* 1 when copied */
void melee_disc_cache_put_file(const char* path, const void* data, size_t size);

/* Used by melee_disc_read: copies from the cache and returns 1 when [offset, offset+len) lies inside one cached file. */
int melee_disc_cache_read(uint32_t offset, uint32_t len, void* out);

#ifdef __cplusplus
}
#endif
#endif
