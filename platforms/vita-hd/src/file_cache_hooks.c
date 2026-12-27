/* SPDX-License-Identifier: GPL-3.0-or-later */
/* The game's file-cache hooks (src/pc/file_cache.h, called by lbfile.c under TARGET_PC) on the Vita: backed by the disc layer's RAM cache
 * (vita_disc.h) instead of melee-pc's host cache.  melee-Vita stubbed these to "never cached" (pc_stubs.c), so every load streamed from the
 * memory card.  A hit here skips the DVD request entirely (lbfile.c returns early). */
#include "vita_disc.h"
#include "vita_renderer_link.h"
#include "melee_title_art.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdint.h>

/* Files the game loads into an ARAM heap arrive here with an ARAM offset (< 16 MiB) instead of a pointer (fighter data via
 * lbFile_800168A0 -> loadFile): they are not cacheable here, and copying from or to them crashed the first console match. */
static bool is_aram_offset(const void* p) { return (uintptr_t) p < 0x01000000u; }

bool pc_file_cache_get(const char* filename, void* dst, size_t* size)
{
    if (is_aram_offset(dst)) return false;
    if (melee_disc_cache_get_file(filename, dst, size) == 0) return false;
    melee_hd_renderer_notify_write(dst, *size);   /* GPU-visible memory rewritten (vgx write tracking) */
    return true;
}

bool pc_file_cache_get_size(const char* filename, size_t* size)
{
    return melee_disc_cache_get_size(filename, size) != 0;
}

void pc_file_cache_put(const char* filename, const void* data, size_t size)
{
    if (is_aram_offset(data)) return;
    melee_disc_cache_put_file(filename, data, size);
}

bool pc_file_cache_require(const char* filename)
{
    return melee_disc_cache_load_now(filename, 0) == 0;
}

void pc_file_cache_start_prewarm(void)
{
    melee_disc_cache_preload_menus();
}

/* Character / stage select: queue the file for the cache worker (unpinned: a match's files are the first thing the LRU gives back). */
void pc_file_cache_preload(const char* filename)
{
    if (filename) melee_disc_cache_preload(filename, 0);
}

/* "scene" arms the next "vs_frame": the line then reports the whole load of a match scene, from its start to its first simulated frame. */
void pc_file_cache_mark(const char* tag, int arg)
{
    static int s_armed;
    if (!tag) return;
    if (!strcmp(tag, "scene")) { s_armed = 1; melee_title_art_scene(arg); }   /* the title scene arms the title art capture (title_art.cpp) */
    else if (!strcmp(tag, "vs_frame")) { if (!s_armed) return; s_armed = 0; }
    melee_disc_cache_mark(tag, arg);
}
