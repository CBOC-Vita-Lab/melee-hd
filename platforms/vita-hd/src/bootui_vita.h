/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Platform API of the boot / loading / error screens (docs/BOOTUI.md).  On the Vita these drive bootui_vita.c; elsewhere they are empty so game and
 * platform code can call them unconditionally. */
#ifndef MELEE_HD_BOOTUI_VITA_H
#define MELEE_HD_BOOTUI_VITA_H

#include <stddef.h>
#include "bootui.h"

#ifdef __cplusplus
extern "C" {
#endif

#if defined(__vita__)
void melee_bootui_start(void);                       /* first thing after melee_cores_init(): the screen's buffers and thread; the loading screen is up from here */
void melee_bootui_stage(int stage);                  /* BUI_STAGE_* */
void melee_bootui_shader_compiled(unsigned total);   /* the shader pack missed and libshacccg compiled one (count so far) */
void melee_bootui_shaders_expected(int n);           /* how many shaders a first start compiles (the bar's estimate): few with a pack, many without one */
void melee_bootui_no_shader_pack(void);              /* no usable shader pack in this start: the loading screen says so at once */
void melee_bootui_step_text(const char* text);       /* the loading screen after the boot says what it waits for ("Preparing stage..."); NULL clears.  Any thread. */
void melee_boot_preload(int when);                   /* 1 right after the disc mount (main.c), 2 when the shader pack is loaded; MELEE_BOOT_EARLY_PRELOAD picks (default 1, 0 = DVDInit) */
void melee_boot_mark(const char* what);              /* "[boot-t] +NNN ms: what" in the log (all builds): the boot timeline */
void melee_bootui_game_ready(void);                  /* the game runs its own pictures: finish the loading screen */
int melee_bootui_present_filter(void);               /* every game picture: 1 = the screen still owns the display, drop the picture */
int melee_bootui_owned(void);
void melee_bootui_scene(int in_match);               /* from pc_bootui_scene: 1 while a match's frame loop runs */
/* A modal error screen: blocks until a button; 1 = continue chosen, 0 = exit.  Falls back to the log alone when the screens are off. */
int melee_bootui_error(int err, const char* detail, int can_continue);
/* A fatal message (OSPanic / OSFatal): shows the out-of-memory or fatal screen and returns when it is dismissed (the caller exits). */
void melee_bootui_fatal(const char* message);
/* Start-up checks, no side effects: 0 = fine, else the BUI_ERR_* with a short detail (file name, game ID). */
int melee_bootui_probe_disc(char* detail, size_t cap);
int melee_bootui_probe_save(char* detail, size_t cap);
int melee_bootui_probe_compiler(char* detail, size_t cap);   /* libshacccg missing and no shader pack */
/* The disc's banner (opening.bnr) for the picture: bytes as read from the disc layer.  Call once the disc is mounted. */
void melee_bootui_set_banner_bytes(const unsigned char* bytes, unsigned size);
void melee_bootui_load_banner(void);                 /* reads opening.bnr through the disc layer (vita_disc.h) */
#else
static inline void melee_bootui_start(void) {}
static inline void melee_bootui_stage(int s) { (void) s; }
static inline void melee_bootui_shader_compiled(unsigned t) { (void) t; }
static inline void melee_bootui_shaders_expected(int n) { (void) n; }
static inline void melee_bootui_step_text(const char* t) { (void) t; }
static inline void melee_bootui_no_shader_pack(void) {}
static inline void melee_boot_mark(const char* w) { (void) w; }
static inline void melee_boot_preload(int w) { (void) w; }
static inline void melee_bootui_game_ready(void) {}
static inline int melee_bootui_present_filter(void) { return 0; }
static inline int melee_bootui_owned(void) { return 0; }
static inline void melee_bootui_scene(int m) { (void) m; }
static inline int melee_bootui_error(int e, const char* d, int c) { (void) e; (void) d; (void) c; return 0; }
static inline void melee_bootui_fatal(const char* m) { (void) m; }
#endif

#ifdef __cplusplus
}
#endif
#endif
