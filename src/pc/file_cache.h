/* SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef PC_FILE_CACHE_H
#define PC_FILE_CACHE_H

#include <stdbool.h>
#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Lookup a file in the host in-memory cache (or loose directory overlay).
 * If found, copies the raw file bytes into dst, writes length to *size, and returns true.
 * If not found, returns false. */
bool pc_file_cache_get(const char* filename, void* dst, size_t* size);

/* Queries cached file size without copying data. Returns true if cached, false otherwise. */
bool pc_file_cache_get_size(const char* filename, size_t* size);

/* Stores a pristine copy of raw file data in host memory cache. */
void pc_file_cache_put(const char* filename, const void* data, size_t size);

/* Loads a file into the cache now, on the calling thread, unless it is
 * already there; true once it is cached. For loads that must be served from
 * memory (see pc_net_pure_load). */
bool pc_file_cache_require(const char* filename);

/* Launches an adaptive background pre-warming worker thread. */
void pc_file_cache_start_prewarm(void);

/* Asks for a file to be read into the cache in the background (a hint: a platform without a cache ignores it). Used by the character and stage
 * select to have a match's files in memory before the load starts. */
void pc_file_cache_preload(const char* filename);

/* Load-time diagnostics: the game reports scene changes and load milestones ("css_exit", "sss_exit", "scene", "vs_frame"); the Vita logs the time
 * since the previous mark with the cache and card-read counters. Platforms without diagnostics ignore it. */
void pc_file_cache_mark(const char* tag, int arg);

#ifdef __cplusplus
}
#endif

#endif /* PC_FILE_CACHE_H */
