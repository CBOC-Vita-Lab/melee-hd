/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Vita side of the boot / loading / error screens: display buffers and thread, start-up probes (disc, save folder), the glue the rest of the platform calls.
 * Pixels and logic are bootui.c / bootui_ctl.c (also run by the host tests).  Design: docs/BOOTUI.md.
 *
 * How the screen holds the display: it owns two CDRAM framebuffers and shows them with sceDisplaySetFrameBuf (one picture per vblank, waiting for it,
 * the Strikers port's flicker lesson).  While it owns the display the renderer's present hook drops the game's pictures (melee_bootui_present_filter),
 * so vitaGL never swaps a black frame over the loading picture; at the end the picture fades to black and the first real swap replaces it. */
#include "bootui_vita.h"
#include "vita_pace.h"
#include "bootui_ctl.h"
#include "launch_guard.h"
#include "vita_cores.h"
#include "vita_disc.h"
#include "vita_log.h"
#include "vita_options.h"
#include "vita_paths.h"

#include <psp2/appmgr.h>
#include <psp2/ctrl.h>
#include <psp2/display.h>
#include <psp2/io/dirent.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/sysmem.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>

#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

void melee_keep_awake_set_fatal(int on);   /* pace.c */
/* title_art.cpp (hd/titleart) & vgx scene hook: weak, so this file links with or without them */
const uint8_t* melee_title_art_backdrop(int* width, int* height) __attribute__((weak));
unsigned melee_title_art_backdrop_dim(unsigned screen_row) __attribute__((weak));
int melee_title_art_ready(void) __attribute__((weak));
void melee_title_art_set_blocked(int blocked) __attribute__((weak));
extern void melee_vgx_clear_flat_menu(void) __attribute__((weak));
extern int melee_vita_log_is_open(void) __attribute__((weak));

static const char kTitleRgbaPath[] = MELEE_HD_ROOT "/art/title.rgba";
#define kTitleRgbaBytes ((size_t) BOOTUI_W * (size_t) BOOTUI_H * 4u)

static void* s_buf[2];
static SceUID s_blk[2] = { -1, -1 };
static int s_cur;
static SceUID s_thread = -1;
static SceUID s_wake_sema = -1;
static volatile int s_stop;
static int s_up;
static int s_test_run;                 /* an unattended run (boot-scene / debug switches): an error screen must not wait for a button forever */
static int s_log_writable;             /* main.c notes melee_vita_log_start() == 0 so probe_save skips redundant bootui.tmp I/O */
static unsigned s_buttons_prev;
static int s_cache_peak;
static atomic_int s_art_blocked;
static atomic_int s_gl_progress_active;
static atomic_int s_game_ready;
static atomic_int s_bufs_held;
static atomic_uint s_game_presents;
static atomic_int s_back_source;       /* 0 = none, 1 = fallback backdrop.rgba, 2 = full-res 960x544 title.rgba */
static atomic_flag s_back_lock = ATOMIC_FLAG_INIT;

static void bootui_wake(void)
{
    if (s_wake_sema >= 0) (void) sceKernelSignalSema(s_wake_sema, 1);
}

static void bootui_free_buffers(void)
{
    int j;
    for (j = 0; j < 2; ++j) {
        if (s_blk[j] >= 0) {
            sceKernelFreeMemBlock(s_blk[j]);
            s_blk[j] = -1;
        }
        s_buf[j] = NULL;
    }
    atomic_store_explicit(&s_bufs_held, 0, memory_order_release);
}

static int bootui_alloc_buffers(int allow_single)
{
    const SceSize size = (BOOTUI_W * BOOTUI_H * 4 + 0x3FFFF) & ~0x3FFFFu;   /* CDRAM blocks come in 256 KiB steps */
    int i;
    if (s_buf[0] && (s_buf[1] || allow_single)) return 1;
    for (i = 0; i < 2; ++i) {
        SceUID blk;
        void* base = NULL;
        int rc;
        if (s_blk[i] >= 0 && s_buf[i]) continue;
        blk = sceKernelAllocMemBlock("melee_bootui_fb", SCE_KERNEL_MEMBLOCK_TYPE_USER_CDRAM_RW, size, NULL);
        rc = (blk >= 0) ? sceKernelGetMemBlockBase(blk, &base) : (int) blk;
        if (blk < 0 || rc < 0 || !base) {
            if (blk >= 0) sceKernelFreeMemBlock(blk);
            if (i == 1 && allow_single && s_buf[0]) {
                melee_vita_log_info("[bootui] display buffer 1: 0x%08X: using single CDRAM buffer", (unsigned) rc);
                atomic_store_explicit(&s_bufs_held, 1, memory_order_release);
                return 1;
            }
            melee_vita_log_info("[bootui] display buffer %d: 0x%08X: no loading or error screens", i, (unsigned) rc);
            bootui_free_buffers();
            return 0;
        }
        s_blk[i] = blk;
        s_buf[i] = base;
        /* ops_show() overwrites the entire 960x544 framebuffer before displaying it; skip zeroing 4.5 MiB of uncached CDRAM here. */
    }
    atomic_store_explicit(&s_bufs_held, 1, memory_order_release);
    return 1;
}

static void bootui_sync_art_blocked(int want_blocked)
{
    int want = want_blocked ? 1 : 0;
    if (!melee_title_art_set_blocked) return;
    if (atomic_exchange(&s_art_blocked, want) != want) {
        melee_title_art_set_blocked(want);
    }
}

void melee_bootui_note_log_open(int open) { s_log_writable = open ? 1 : 0; }

static int bootui_try_load_title_rgba(void)
{
    SceIoStat st;
    SceUID fd;
    uint8_t* tmp;
    size_t got = 0u;
    int ok = 0;
    memset(&st, 0, sizeof st);
    if (sceIoGetstat(kTitleRgbaPath, &st) < 0 || !SCE_S_ISREG(st.st_mode) || st.st_size != (SceOff) kTitleRgbaBytes)
        return 0;
    tmp = (uint8_t*) malloc(kTitleRgbaBytes);
    if (!tmp) return 0;
    fd = sceIoOpen(kTitleRgbaPath, SCE_O_RDONLY, 0);
    if (fd >= 0) {
        while (got < kTitleRgbaBytes) {
            const size_t chunk = (kTitleRgbaBytes - got) > (256u * 1024u) ? (256u * 1024u) : (kTitleRgbaBytes - got);
            const int n = sceIoRead(fd, tmp + got, (SceSize) chunk);
            if (n <= 0) break;
            got += (size_t) n;
        }
        sceIoClose(fd);
    }
    if (got == kTitleRgbaBytes && bootui_set_backdrop(tmp, BOOTUI_W, BOOTUI_H, NULL)) ok = 1;
    free(tmp);
    return ok;
}

static int bootui_try_load_backdrop(void)
{
    int src;
    if (atomic_load(&s_back_source) >= 2) return 1;
    while (atomic_flag_test_and_set_explicit(&s_back_lock, memory_order_acquire)) {
        sceKernelDelayThread(100u);
    }
    src = atomic_load(&s_back_source);
    if (src < 2) {
        if (bootui_try_load_title_rgba()) {
            atomic_store(&s_back_source, 2);
            src = 2;
            melee_vita_log_info("[bootui] backdrop from full-res title capture (%dx%d)", BOOTUI_W, BOOTUI_H);
        } else if (src == 0 && melee_title_art_backdrop) {
            /* Fallback: 480x272 backdrop.rgba at full crisp brightness (bottom scrim handles legibility). */
            int bw = 0, bh = 0;
            const uint8_t* bd = melee_title_art_backdrop(&bw, &bh);
            if (bd && bootui_set_backdrop(bd, bw, bh, NULL)) {
                atomic_store(&s_back_source, 1);
                src = 1;
                melee_vita_log_info("[bootui] backdrop from fallback title capture (%dx%d)", bw, bh);
            }
        }
    }
    atomic_flag_clear_explicit(&s_back_lock, memory_order_release);
    return src > 0;
}

void melee_bootui_refresh_backdrop(void)
{
    if (atomic_load(&s_back_source) < 2) (void) bootui_try_load_backdrop();
}

void melee_bootui_gl_progress_active(int active)
{
    const int on = active ? 1 : 0;
    atomic_store(&s_gl_progress_active, on);
    bootui_sync_art_blocked((bootui_ctl_owned() || on) ? 1 : 0);
}

static double ops_now(void) { return (double) sceKernelGetProcessTimeWide() / 1e6; }
static void ops_sleep(unsigned ms) { sceKernelDelayThread(ms * 1000u); }
static void ops_power(void) { sceKernelPowerTick(SCE_KERNEL_POWER_TICK_DEFAULT); }
static void ops_log(const char* line) { melee_vita_log_info("%s", line); }

static void ops_show(const uint32_t* px)
{
    SceDisplayFrameBuf fb;
    if (!s_buf[0] && !bootui_alloc_buffers(1)) return;
    bootui_sync_art_blocked(1);   /* block title capture before presenting any BootUI frame */
    if (s_buf[1]) {
        s_cur ^= 1;
    } else {
        s_cur = 0;
        sceDisplayWaitVblankStart();
    }
    memcpy(s_buf[s_cur], px, (size_t) BOOTUI_W * BOOTUI_H * 4u);   /* one write-only copy from cached memory into the display buffer */
    memset(&fb, 0, sizeof fb);
    fb.size = sizeof fb;
    fb.base = s_buf[s_cur];
    fb.pitch = BOOTUI_W;
    fb.pixelformat = SCE_DISPLAY_PIXELFORMAT_A8B8G8R8;
    fb.width = BOOTUI_W;
    fb.height = BOOTUI_H;
    sceDisplaySetFrameBuf(&fb, SCE_DISPLAY_SETBUF_NEXTFRAME);
    sceDisplayWaitSetFrameBuf();
}

static int ops_buttons(void)
{
    static int s_pstv = -1;
    SceCtrlData pad;
    unsigned down, now = 0;
    if (s_pstv < 0) s_pstv = sceKernelIsPSVitaTV() > 0 ? 1 : 0;
    if (s_pstv) {
        int port, any = 0;
        for (port = 1; port <= 4; ++port) {
            memset(&pad, 0, sizeof pad);
            if (sceCtrlPeekBufferPositiveExt2(port, &pad, 1) >= 1) {
                if ((pad.buttons & 0x00010000u) == 0u) now |= pad.buttons;
                any = 1;
            }
        }
        if (!any) {
            memset(&pad, 0, sizeof pad);
            if (sceCtrlPeekBufferPositiveExt2(0, &pad, 1) >= 1 && (pad.buttons & 0x00010000u) == 0u)
                now |= pad.buttons;
        }
    } else {
        memset(&pad, 0, sizeof pad);
        if (sceCtrlPeekBufferPositive(0, &pad, 1) < 1) return 0;
        if ((pad.buttons & 0x00010000u) == 0u) now = pad.buttons;
    }
    down = now & ~s_buttons_prev;
    s_buttons_prev = now;
    return ((down & SCE_CTRL_CROSS) ? 1 : 0) | ((down & SCE_CTRL_CIRCLE) ? 2 : 0);
}

static float ops_cache_fraction(void)
{
    const int busy = melee_disc_cache_busy();
    if (busy <= 0) return -1.f;
    if (busy > s_cache_peak) s_cache_peak = busy;
    return 1.f - (float) busy / (float) s_cache_peak;
}

/* the warm-up's files: queued so far (the most it has had waiting at once is the whole list, which is queued in one go) and how many are done */
static void ops_cache_counts(int* done, int* total)
{
    const int busy = melee_disc_cache_busy();
    if (busy > s_cache_peak) s_cache_peak = busy;
    *total = s_cache_peak;
    *done = s_cache_peak > busy ? s_cache_peak - busy : 0;
}

static void ops_abort(const char* why)
{
    melee_vita_log_err("[bootui] %s: exiting", why ? why : "aborted");
    melee_launch_guard_disarm();   /* the player chose Exit on the stuck screen */
    melee_vita_log_stop();
    sceKernelExitProcess(-1);
}

static const BootUiOps k_ops = { ops_now, ops_show, ops_buttons, ops_sleep, ops_power, melee_keep_awake_set_fatal, ops_cache_fraction, ops_log, ops_cache_counts, ops_abort };

static int screen_thread(SceSize args, void* argp)
{
    int was_owned = 1, backdrop_tried = 0;
    unsigned presents_at_release = 0;
    (void) args; (void) argp;
    while (!s_stop) {
        const unsigned presents_before = atomic_load_explicit(&s_game_presents, memory_order_acquire);
        int owned_now = bootui_ctl_owned();
        if (owned_now) {
            bootui_sync_art_blocked(1);   /* block title capture before bootui_ctl_tick() can present a newly-owned frame */
            if (!was_owned && atomic_load(&s_back_source) < 2) (void) bootui_try_load_backdrop();
        }
        bootui_ctl_tick();
        if (!backdrop_tried && owned_now) {   /* once, with the first frame already on screen */
            backdrop_tried = 1;
            (void) bootui_try_load_backdrop();
        }
        owned_now = bootui_ctl_owned();
        if (was_owned && !owned_now) {
            presents_at_release = presents_before;
        }
        was_owned = owned_now;
        bootui_sync_art_blocked((owned_now || atomic_load(&s_gl_progress_active)) ? 1 : 0);   /* no title capture while a loading/error screen holds the display */
        if (!owned_now) {
            if ((s_buf[0] || s_buf[1]) && atomic_load_explicit(&s_game_ready, memory_order_acquire) &&
                atomic_load_explicit(&s_game_presents, memory_order_acquire) != presents_at_release) {
                /* Wait 2 vblanks after GXM/GL has presented so SceDisplay has finished scanning BootUI's framebuffer, then reclaim 4.5 MiB CDRAM. */
                sceDisplayWaitVblankStart();
                sceDisplayWaitVblankStart();
                if (!bootui_ctl_owned()) {
                    bootui_free_buffers();
                    melee_vita_log_info("[bootui] reclaimed 4.5 MiB display CDRAM after game takeover");
                }
            }
            if (!bootui_ctl_owned()) {
                /* Sleep on semaphore with 250 ms timeout once CDRAM is freed (< 0.5 s suspend/resume gap guard in bootui_ctl.c). */
                const SceUInt wait_us = (s_buf[0] || s_buf[1]) ? (50u * 1000u) : (250u * 1000u);
                if (s_wake_sema >= 0) {
                    SceUInt to = wait_us;
                    (void) sceKernelWaitSema(s_wake_sema, 1, &to);
                } else {
                    sceKernelDelayThread(wait_us);
                }
            }
        }
    }
    bootui_sync_art_blocked(0);
    return 0;
}

void melee_bootui_start(void)
{
    BootUiConfig cfg;
    if (s_up) return;
    s_test_run = melee_cfg_get("MELEE_BOOT_SCENE") != NULL || melee_cfg_get("MELEE_DEBUG_VS") != NULL || melee_cfg_int("MELEE_KEEP_AWAKE", 0) != 0;
    if (melee_cfg_int("MELEE_BOOTUI", 1) == 0) { melee_vita_log_info("[bootui] off (MELEE_BOOTUI=0): no loading or error screens"); return; }
    if (!bootui_alloc_buffers(0)) return;
    s_wake_sema = sceKernelCreateSema("melee_bootui_w", 0, 0, 1, NULL);
    (void) bootui_try_load_backdrop();
    bootui_ctl_defaults(&cfg);
    { const int v = melee_cfg_int("MELEE_BOOT_HINT", 90); cfg.hint_after_s = v > 0 ? (double) v : 1e9; }
    cfg.compile_awake = melee_cfg_int("MELEE_COMPILE_AWAKE", 1) != 0;
    cfg.stalls = melee_cfg_int("MELEE_BOOTUI_STALL", 1) != 0;
    { const int v = melee_cfg_int("MELEE_BOOTUI_STALL_MS", 1000); if (v >= 300) cfg.stall_after_s = (double) v / 1000.0; }
    { const int v = melee_cfg_int("MELEE_BOOT_SLOW_S", 45); cfg.slow_note_s = v > 0 ? (double) v : 0.0; }
    { const int v = melee_cfg_int("MELEE_BOOT_STUCK_S", 240); cfg.stuck_after_s = v >= 20 ? (double) v : 0.0; }   /* 0 / below 20: never */
    cfg.stuck_answer_s = s_test_run ? 6.0 : 600.0;
    bootui_ctl_init(&k_ops, &cfg);
    s_thread = sceKernelCreateThread("melee_bootui", screen_thread, melee_cores_priority(MELEE_ROLE_HELPER), 0x10000, 0, melee_cores_mask(MELEE_ROLE_HELPER), NULL);
    if (s_thread < 0 || sceKernelStartThread(s_thread, 0, NULL) < 0) {
        melee_vita_log_info("[bootui] thread: 0x%08X: no loading or error screens", (unsigned) s_thread);
        if (s_thread >= 0) {
            sceKernelDeleteThread(s_thread);
            s_thread = -1;
        }
        if (s_wake_sema >= 0) {
            sceKernelDeleteSema(s_wake_sema);
            s_wake_sema = -1;
        }
        bootui_ctl_shutdown();
        bootui_free_buffers();
        return;
    }
    s_up = 1;
    melee_vita_log_info("[bootui] up at +%u ms (hint after %.0f s, stall screens %s)", (unsigned) (sceKernelGetProcessTimeWide() / 1000u), cfg.hint_after_s, cfg.stalls ? "on" : "off");
}

void melee_bootui_stage(int stage) { if (s_up) bootui_ctl_stage(stage); }
void melee_bootui_shaders_expected(int n) { if (s_up) bootui_ctl_shaders_expected(n); }
void melee_bootui_step_text(const char* text) { if (s_up) bootui_ctl_step_text(text); }
void melee_bootui_no_shader_pack(void) { if (s_up) bootui_ctl_no_pack(); }

/* The disc-cache warm-up of the menu and fighter data (the biggest I/O of a start, about 25 MB).  MELEE_BOOT_EARLY_PRELOAD: 1 = right after the disc is mounted (main.c, overlaps the
 * graphics start; default), 2 = when the shader pack is loaded (after vitaGL), 0 = in the game's DVDInit (the old order).  Idempotent: DVDInit asks again. */
void melee_boot_preload(int when)
{
    if (melee_cfg_int("MELEE_BOOT_EARLY_PRELOAD", 1) != when || melee_disc_mode() == MELEE_DISC_NONE) return;
    melee_disc_cache_init(0);
    melee_disc_cache_preload_menus();
    melee_boot_mark("disc cache: menu data queued (reads start now)");
}

/* The boot timeline: one log line per step with the process time, in every build ("[boot-t] +NNN ms what"; docs/BOOTUI.md).  Callable from any thread, before the screen is up. */
void melee_boot_mark(const char* what)
{
    melee_vita_log_boot("[boot-t] +%u ms: %s", (unsigned) (sceKernelGetProcessTimeWide() / 1000u), what ? what : "");
}
void melee_bootui_shader_compiled(unsigned total) { if (s_up) bootui_ctl_shader_compiled(total); }

void melee_bootui_game_ready(void)
{
    static int said;
    if (!s_up) return;
    if (!said) { said = 1; melee_vita_log_info("[bootui] game ready at +%u ms", (unsigned) (sceKernelGetProcessTimeWide() / 1000u)); }
    atomic_store_explicit(&s_game_ready, 1, memory_order_release);
    bootui_ctl_game_ready();
    bootui_wake();
}

int melee_bootui_present_filter(void)
{
    const int dropped = s_up ? bootui_ctl_present_filter() : 0;
    if (!dropped) {
        melee_launch_guard_frame();   /* a picture really shown: the launch guard clears after the first few hundred */
        atomic_fetch_add_explicit(&s_game_presents, 1u, memory_order_release);
        if (atomic_load_explicit(&s_bufs_held, memory_order_relaxed)) bootui_wake();
    }
    return dropped;
}
int melee_bootui_owned(void) { return s_up ? bootui_ctl_owned() : 0; }
void melee_bootui_scene(int in_match)
{
    if (melee_vgx_clear_flat_menu != NULL) melee_vgx_clear_flat_menu();
    if (s_up) { bootui_ctl_scene(in_match); melee_bootui_game_ready(); }
}

void melee_bootui_set_banner_bytes(const unsigned char* bytes, unsigned size)
{
    if (bootui_set_banner(bytes, size)) melee_vita_log_info("[bootui] banner decoded (%u bytes)", size);
    else melee_vita_log_info("[bootui] banner not usable (%u bytes): plain title", size);
}

void melee_bootui_load_banner(void)
{
    const MeleeDiscFile* f;
    unsigned char buf[0x2000];
    /* The backdrop (title.rgba, 2 MB) is read by the screen thread after its first frame: here it held the whole start back by ~200 ms. */
    f = melee_disc_file_by_path("opening.bnr");
    if (!f || f->size < 0x1820 || f->size > sizeof buf) { melee_vita_log_info("[bootui] opening.bnr not found on the disc: plain title"); return; }
    if (melee_disc_read(buf, f->size, f->offset) == (int32_t) f->size) melee_bootui_set_banner_bytes(buf, f->size);
}

int melee_bootui_error(int err, const char* detail, int can_continue)
{
    melee_vita_log_err("[bootui] error screen %d (%s): %s", err, bootui_err_title(err), detail ? detail : "");
    melee_vita_log_flush();
    if (!s_up) return can_continue ? 1 : 0;   /* no screen: the caller goes on as it would have without us (a continuable problem continues) */
    /* an unattended run (a tester with vitacompanion) must not wait for a button: it gets the default answer after 4 s; a person gets 10 minutes */
    {
        const int counted = err == BUI_ERR_FATAL || err == BUI_ERR_OUT_OF_MEMORY;
        int answer;
        if (!counted) melee_launch_guard_hold(1);   /* (PS button and close, copy the game, start again: a normal start) */
        bootui_wake();
        answer = bootui_ctl_error(err, detail, can_continue, s_test_run ? 4.0 : 600.0);
        /* the player chose Exit (or no answer came): that is not a start that failed; a real fatal error or running out of memory stays counted */
        if (!counted) {
            if (answer) melee_launch_guard_hold(0);
            else melee_launch_guard_disarm();
        }
        return answer;
    }
}

void melee_bootui_fatal(const char* message)
{
    int err = BUI_ERR_FATAL;
    melee_vita_log_err("FATAL: %s", message ? message : "(no message)");
    melee_vita_log_flush();
    if (message && (strstr(message, "unable to allocate") || strstr(message, "out of memory") || strstr(message, "Out of memory") || strstr(message, "malloc")))
        err = BUI_ERR_OUT_OF_MEMORY;
    (void) melee_bootui_error(err, message, 0);
}

/* ---------------------------------------------------------------- start-up probes */
static int read_header(const char* path, unsigned char* out, int n)
{
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    int got;
    if (fd < 0) return -1;
    got = sceIoRead(fd, out, (SceSize) n);
    sceIoClose(fd);
    return got == n ? 0 : -2;
}

static int exists(const char* path)
{
    SceIoStat st;
    return sceIoGetstat(path, &st) >= 0;
}

static int be32_magic_ok(const unsigned char* h)
{
    return h[0x1C] == 0xC2 && h[0x1D] == 0x33 && h[0x1E] == 0x9F && h[0x1F] == 0x3D;
}

static int check_header(const unsigned char* h, const char* where, char* detail, size_t cap)
{
    if (memcmp(h, "GALE01", 6) != 0) {
        char id[8];
        int i;
        for (i = 0; i < 6; ++i) id[i] = (h[i] >= 32 && h[i] < 127) ? (char) h[i] : '?';
        id[6] = 0;
        if (!memcmp(h, "GAL", 3) && (h[3] == 'P' || h[3] == 'J')) snprintf(detail, cap, "this is the %s version (%s): only the USA disc (GALE01) works", h[3] == 'P' ? "PAL" : "Japanese", id);
        else snprintf(detail, cap, "found game ID %s in %s", id, where);
        return BUI_ERR_BAD_DISC;
    }
    if (h[7] != 2) {
        snprintf(detail, cap, "game ID GALE01, revision %d (need 2)", (int) h[7]);
        return BUI_ERR_WRONG_REV;
    }
    return 0;
}

static uint32_t probe_be32(const unsigned char* p)
{
    return ((uint32_t) p[0] << 24) | ((uint32_t) p[1] << 16) |
           ((uint32_t) p[2] << 8) | p[3];
}

/* disc_root names a disc image (not a folder) when it ends in .iso or .gcm, in any letter case (as disc.c decides) */
static int root_is_image(const char* root)
{
    const size_t n = root ? strlen(root) : 0u;
    return n > 4u && (strcasecmp(root + n - 4u, ".iso") == 0 || strcasecmp(root + n - 4u, ".gcm") == 0);
}

int melee_bootui_probe_disc(char* detail, size_t cap)
{
    unsigned char h[0x440];
    const char* root = melee_cfg_get("disc_root");
    const char* cooked_dirs[4];
    const char* iso[6];
    char cooked[260];
    int ci = 0, i, r;
    detail[0] = 0;

    if (root) {
        if (!root_is_image(root)) cooked_dirs[ci++] = root;
    } else {
        cooked_dirs[ci++] = MELEE_HD_GAME_DIR;
        cooked_dirs[ci++] = MELEE_HD_GAME_DIR_UMA0;
        cooked_dirs[ci++] = MELEE_HD_GAME_DIR_IMC0;
    }
    cooked_dirs[ci] = NULL;
    for (i = 0; cooked_dirs[i]; ++i) {
        snprintf(cooked, sizeof cooked, "%s/sys/boot.bin", cooked_dirs[i]);
        if (read_header(cooked, h, 0x440) == 0) {
            r = check_header(h, cooked_dirs[i], detail, cap);
            if (r != BUI_ERR_BAD_DISC) return r;
        }
    }

    ci = 0;
    if (root) {
        if (root_is_image(root)) iso[ci++] = root;
    } else {
        iso[ci++] = MELEE_HD_DISC_ISO;
        iso[ci++] = MELEE_HD_DISC_ISO_UMA0;
        iso[ci++] = MELEE_HD_DISC_ISO_IMC0;
        iso[ci++] = MELEE_HD_DISC_ISO_LEGACY;
        iso[ci++] = MELEE_HD_DISC_ISO_UMA0_LEGACY;
    }
    iso[ci] = NULL;
    for (i = 0; iso[i]; ++i) {
        SceIoStat st;
        if (sceIoGetstat(iso[i], &st) < 0) continue;
        if (read_header(iso[i], h, 0x440) != 0) { snprintf(detail, cap, "%s cannot be read", iso[i]); return BUI_ERR_BAD_DISC; }
        if (be32_magic_ok(h)) {
            r = check_header(h, iso[i], detail, cap);
            if (r == 0 || r == BUI_ERR_WRONG_REV) {
                const uint32_t fst_off = probe_be32(h + 0x424);
                const uint32_t fst_size = probe_be32(h + 0x428);
                if (st.st_size < 0 || (uint64_t) fst_off + (uint64_t) fst_size > (uint64_t) st.st_size) {
                    snprintf(detail, cap, "ISO is incomplete (%u MB) - copy it again",
                             (unsigned) (st.st_size > 0 ? (uint64_t) st.st_size / (1024ull * 1024ull) : 0ull));
                    return BUI_ERR_BAD_DISC;
                }
            }
            return r;
        }
        r = check_header(h, iso[i], detail, cap);
        if (r == BUI_ERR_BAD_DISC) return r;
        snprintf(detail, cap, "%s is not a Melee disc image", iso[i]);
        return BUI_ERR_BAD_DISC;
    }
    return BUI_ERR_NO_DISC;
}

int melee_bootui_probe_save(char* detail, size_t cap)
{
    static const char kTmp[] = MELEE_HD_ROOT "/bootui.tmp";
    uint64_t max_bytes = 0u, free_bytes = 0u;
    const int dev_ok = sceAppMgrGetDevInfo("ux0:", &max_bytes, &free_bytes) >= 0;
    const int log_open = (melee_vita_log_is_open && melee_vita_log_is_open()) || s_log_writable;
    detail[0] = 0;
    /* When melee-hd.log is already open for writing inside ux0:data/melee-hd and the card is not completely full, skip the redundant bootui.tmp write/delete. */
    if (!log_open || (dev_ok && free_bytes < 4096ull)) {
        SceUID fd;
        int w;
        sceIoMkdir(MELEE_HD_ROOT, 0777);
        fd = sceIoOpen(kTmp, SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC, 0666);
        if (fd < 0) { snprintf(detail, cap, "cannot create a file (0x%08X)", (unsigned) fd); return BUI_ERR_SAVE; }
        w = sceIoWrite(fd, "melee-hd", 8);
        sceIoClose(fd);
        sceIoRemove(kTmp);
        if (w != 8) { snprintf(detail, cap, "write failed (0x%08X): the card may be full", (unsigned) w); return BUI_ERR_SAVE; }
    }
    if (dev_ok && free_bytes < (64ull * 1024ull * 1024ull)) {
        snprintf(detail, cap, "ux0: has only %u MB free (at least 64 MB recommended)",
                 (unsigned) (free_bytes / (1024ull * 1024ull)));
        return BUI_ERR_LOW_SPACE;   /* saving works: its own warning, not "nothing will be saved" */
    }
    return 0;
}

int melee_bootui_probe_compiler(char* detail, size_t cap)
{
    detail[0] = 0;
    if (exists("ur0:data/libshacccg.suprx") || exists("ur0:/data/libshacccg.suprx") || exists("ur0:data/external/libshacccg.suprx")) return 0;
    snprintf(detail, cap, "Some graphics may be missing without libshacccg.suprx");
    return BUI_ERR_NO_COMPILER;
}

/* The game's scene loops (gmscene.c) tell the screen when a match's frame loop runs; the first call also means the game is up and drawing. */
extern void melee_vita_pad_scene(int in_match); /* pad.c: menu buttons outside a match, the player's layout in one */
void pc_bootui_scene(int kind) { melee_pace_scene(kind); melee_bootui_scene(kind == 1); melee_vita_pad_scene(kind == 1); } /* 1 a match, 2 the title or stage select, 0 the rest (menu30: pace.c) */
