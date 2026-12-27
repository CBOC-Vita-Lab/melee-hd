/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Vita entry of Melee HD.  Adapted from melee-Vita's game/main.c (529f377): the live profiler, the updater and the debugger wait are gone,
 * the log goes to a file, and the renderer comes from vita_renderer_link.h. */
#include "vita_platform.h"
#include "vita_log.h"
#include "vita_cores.h"
#include "clocks.h"
#include "vita_options.h"
#include "vita_disc.h"
#include "bootui_vita.h"
#include "launch_guard.h"
#include "melee_title_art.h"

#include <psp2/ctrl.h>
#include <psp2/kernel/sysmem.h>

#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/power.h>

#include <stdio.h>
#include <string.h>

#ifndef MELEE_HD_LIBC_HEAP_MB
#define MELEE_HD_LIBC_HEAP_MB 208   /* MEM1 24 + ARAM 16 + disc cache 48 + game/vgx/HD headroom (~76 MiB free for Vita system modules, dialogs, stacks) */
#endif
#ifndef MELEE_APP_VERSION
#define MELEE_APP_VERSION "dev"
#endif
unsigned int _newlib_heap_size_user = MELEE_HD_LIBC_HEAP_MB * 1024u * 1024u;
/* The runtime shader compiler (libshacccg) recurses deeply; the default 256 KiB main-thread stack is not enough for it. */
int sceUserMainThreadStackSize = 4 * 1024 * 1024;

int melee_main(void);

/* fast_tls.c (Galaxy 3.1.2's fast thread-local storage): linked, and live, only when the link line has the three TLS wraps (see that file); weak so that
 * a link without them neither pulls it in nor fails.  Init runs first, on the main thread, before any other thread exists. */
extern void port_fast_tls_init(void) __attribute__((weak));
extern void port_fast_tls_env(void) __attribute__((weak));
extern int port_fast_tls_status(void) __attribute__((weak));
extern int port_fast_tls_emutls_on(void) __attribute__((weak));
extern const char* port_fast_tls_reason(void) __attribute__((weak));
extern void melee_vita_install_terminate_handler(void) __attribute__((weak));
extern void melee_bootui_note_log_open(int open) __attribute__((weak));
extern int melee_disc_last_error(void);
extern const char* melee_disc_last_error_detail(void);

/* The core table: every line at info level (test builds), and one boot-level summary for every build: which parts asked for the fourth core. */
static char s_core3_parts[160];
/* L+R held while the game starts (and neither START nor SELECT: START+SELECT is the controls reset, pad.c): Safe Start.  Handheld L/R or a PS TV
 * pad's L1/R1 (or L2/R2). */
/* One look at the pads; *alive is set when a real sample (a time stamp) came back. */
static int lr_look(const int tv, int* alive)
{
    const unsigned l = SCE_CTRL_LTRIGGER | SCE_CTRL_L1, r = SCE_CTRL_RTRIGGER | SCE_CTRL_R1, bad = SCE_CTRL_START | SCE_CTRL_SELECT;
    int now = 0;
    SceCtrlData pad;
    int port;
    if (tv) {
        for (port = 0; port <= 4; ++port) {
            memset(&pad, 0, sizeof pad);
            if (sceCtrlPeekBufferPositiveExt2(port, &pad, 1) >= 1) {
                const unsigned b = pad.buttons;
                if (pad.timeStamp != 0) *alive = 1;
                if ((b & l) && (b & r) && !(b & bad)) now = 1;
            }
        }
    } else {
        memset(&pad, 0, sizeof pad);
        if (sceCtrlPeekBufferPositive(0, &pad, 1) >= 1) {
            if (pad.timeStamp != 0) *alive = 1;
            if ((pad.buttons & l) && (pad.buttons & r) && !(pad.buttons & bad)) now = 1;
        }
    }
    return now;
}

/* The first read after start-up can be an empty buffer, and a PS TV pad may not be awake yet: look again for up to 300 ms.
 * When an early sample was already live before log + config I/O (`pre_alive`), a handheld only needs one confirming sample (0 ms sleep);
 * a PS TV still checks for up to 300 ms because Bluetooth pads wake late. */
static int boot_lr_held_after(const int tv, const int pre_alive)
{
    int alive = pre_alive, samples = pre_alive ? 1 : 0, ms;
    for (ms = 0; ms <= 300; ms += 15) {
        const int was_alive = alive;
        if (lr_look(tv, &alive)) return 1;
        if (!tv && alive && was_alive && ++samples >= 2) break;
        sceKernelDelayThread(15 * 1000);
    }
    return 0;
}

static void log_line(const char* line)
{
    const char* c3 = strstr(line, "core3 ");
    melee_vita_log_info("%s", line);
    if (c3 && strncmp(c3 + 6, "no", 2) != 0 && !strncmp(line, "cores: ", 7)) {
        char name[16];
        size_t n = 0, have = strlen(s_core3_parts);
        const char* p = line + 7;
        while (*p && *p != ' ' && n < sizeof name - 1) name[n++] = *p++;
        name[n] = 0;
        snprintf(s_core3_parts + have, sizeof s_core3_parts - have, "%s%s", have ? " " : "", name);
    }
}

int main(void)
{
    int is_tv, lr_alive_early = 0, lr_held_early, log_ok, result;
    if (port_fast_tls_init) port_fast_tls_init();
    is_tv = sceKernelIsPSVitaTV() > 0;
    lr_held_early = lr_look(is_tv, &lr_alive_early);
    log_ok = (melee_vita_log_start() == 0);
    if (melee_bootui_note_log_open) melee_bootui_note_log_open(log_ok);
    if (melee_vita_install_terminate_handler) melee_vita_install_terminate_handler();
    melee_vita_log_boot("Melee HD %s (Vita, built %s %s): process entered (heap=%u MiB)",
                        MELEE_APP_VERSION, __DATE__, __TIME__, (unsigned) MELEE_HD_LIBC_HEAP_MB);
    melee_boot_mark("process entered, log up");
    melee_options_load();
    melee_boot_mark("config.txt read");
    /* Launch Guard / Safe Start (launch_guard.h): before every reader of the switches it may turn off (clocks, cores, fast TLS, vgx) */
    (void) melee_launch_guard_begin(lr_held_early || boot_lr_held_after(is_tv, lr_alive_early));
#if !defined(MELEE_VITA_RELEASE) || defined(MELEE_VITA_RENDER_TRACE)
    { extern void melee_https_selftest_maybe_start(void) __attribute__((weak));
      if (melee_https_selftest_maybe_start) melee_https_selftest_maybe_start(); }
#endif
    if (port_fast_tls_env) port_fast_tls_env();   /* GXV_FAST_TLS=0 from config.txt */
#ifdef MELEE_PGO_GEN
    { extern void melee_gcov_vita_start(void); melee_gcov_vita_start(); }
#endif
#ifdef MELEE_VGX_PGO_GEN
    { extern void port_pgo_start(void); port_pgo_start(); }
#endif
    if (port_fast_tls_status) {
        const int st = port_fast_tls_status();
        melee_vita_log_boot("fasttls: %s%s%s", st == 1 ? (port_fast_tls_emutls_on && port_fast_tls_emutls_on() ? "on (__getreent, pte_osTlsGetValue, __emutls_get_address)" : "on (__getreent, pte_osTlsGetValue)")
                            : st == 2 ? "off (GXV_FAST_TLS=0)" : "off (layout check failed: ", st == 3 && port_fast_tls_reason ? port_fast_tls_reason() : "", st == 3 ? ")" : "");
    } else melee_vita_log_info("fasttls: not linked (no TLS wraps on the link line)");
    /* 500 MHz ARM (444 when it is refused), GPU 222, bus 222, crossbar 166, kept after a suspend: clocks.c (Galaxy 3.1.2's boot clock logic) */
    melee_clocks_start();
    melee_boot_mark("clocks set");
    melee_cores_init();
    { void melee_vita_watchdog_start(void); melee_vita_watchdog_start(); }
    melee_cores_log_table(log_line);
    melee_vita_log_boot("[boot] cores: parts that want the fourth core: %s (GXV_CORE3/core3=%s)", s_core3_parts[0] ? s_core3_parts : "none",
                        melee_cfg_get("GXV_CORE3") ? melee_cfg_get("GXV_CORE3") : melee_cfg_get("core3") ? melee_cfg_get("core3") : "default");

    /* The loading and error screens (docs/BOOTUI.md).  The disc is looked at first, with no side effects, so that a missing or wrong game is a clear screen and not
     * a hang further down; a good one is mounted here (the game's DVDInit finds it mounted) and its banner becomes the loading picture before the first one is shown. */
    {
        char detail[200];
        int disc_err, disc_mounted = 0;
        int mount_failed = 0;
        melee_boot_mark("disc check begins");
        disc_err = melee_bootui_probe_disc(detail, sizeof detail);
        melee_boot_mark("disc image header checked");
        if (disc_err == 0 || disc_err == BUI_ERR_WRONG_REV) {
            if (melee_disc_mount(NULL) == MELEE_DISC_NONE) {
                const char* reason = melee_disc_last_error_detail();
                mount_failed = 1;
                disc_err = BUI_ERR_BAD_DISC;
                snprintf(detail, sizeof detail, "%s",
                         (reason && reason[0]) ? reason : "disc image could not be mounted (incomplete or damaged)");
                melee_vita_log_err("[boot] disc mount failed (err=%d): %s",
                                   melee_disc_last_error(), detail);
            } else {
                disc_mounted = 1;
                melee_vita_log_boot("[boot] disc mounted (%s): %s", melee_disc_mode_name(), melee_disc_source_path());
                melee_boot_mark("disc mounted (file table read)");
                melee_bootui_load_banner();
                melee_boot_mark("disc banner read");
            }
        }
        melee_bootui_start();
        melee_bootui_stage(BUI_STAGE_DISC);
        melee_boot_mark("loading screen up");
        melee_title_art_start();
        melee_options_report();   /* settings.bin unreadable or restored from the backup: said before anything uses or writes it */
        if (melee_launch_guard_mode() == MELEE_LAUNCH_SAFE &&
            !melee_bootui_error(BUI_ERR_SAFE_START, melee_launch_guard_detail(), 1)) {
            melee_vita_log_stop();
            sceKernelExitProcess(0);
            return 0;
        }
        melee_vita_log_boot("[boot] disc probe: %d %s", disc_err, detail);
        if (disc_err != 0 && !melee_bootui_error(disc_err, detail, !mount_failed && disc_err == BUI_ERR_WRONG_REV)) {
            melee_vita_log_stop();
            sceKernelExitProcess(-1);
            return -1;
        }
        {
            const int save_err = melee_bootui_probe_save(detail, sizeof detail);   /* BUI_ERR_SAVE (cannot write) or BUI_ERR_LOW_SPACE (can, barely) */
            if (save_err != 0) {
                melee_vita_log_warn("[boot] save folder: %s", detail);
                if (!melee_bootui_error(save_err, detail, 1)) { melee_vita_log_stop(); sceKernelExitProcess(-1); return -1; }
            }
        }
        if (melee_bootui_probe_compiler(detail, sizeof detail) != 0) {
            melee_vita_log_warn("[boot] shader compiler: %s", detail);
            if (!melee_bootui_error(BUI_ERR_NO_COMPILER, detail, 1)) { melee_vita_log_stop(); sceKernelExitProcess(-1); return -1; }
        }
        /* The menu and fighter data the game asks for first (about 25 MB from the card) is read into the disc cache on its own thread from here, while the graphics
         * start below, instead of when the game's DVDInit asks (MELEE_BOOT_EARLY_PRELOAD, bootui_vita.c). */
        if (disc_mounted) melee_boot_preload(1);
        melee_bootui_stage(BUI_STAGE_GRAPHICS);
        melee_boot_mark("graphics start");
    }

    /* Core 0 is the game thread's; it pins itself before anything else runs (every other thread of the table asks melee_cores_mask). */
    sceKernelChangeThreadCpuAffinityMask(sceKernelGetThreadId(), melee_cores_mask(MELEE_ROLE_GAME));

    result = melee_vita_platform_init();
    if (result < 0) {
        melee_vita_log_err("Platform initialization failed: 0x%08X", (unsigned int) result);
        melee_vita_log_stop();
        sceKernelExitProcess(result);
        return result;
    }
    melee_vita_log_boot("Platform initialized; entering melee_main");
    melee_boot_mark("graphics and platform ready; the game starts");
    melee_bootui_stage(BUI_STAGE_GAME);
#ifndef MELEE_VITA_RELEASE
    {   /* test hook: hold the start-up for N seconds (the "no progress" note and the "not getting anywhere" screen are tested with it) */
        const int freeze = melee_cfg_int("MELEE_TEST_BOOT_FREEZE_S", 0);
        if (freeze > 0) { melee_vita_log_boot("[boot] TEST: freezing the start-up for %d s", freeze); sceKernelDelayThread((SceUInt) freeze * 1000000u); }
    }
#endif
    result = melee_main();
    melee_vita_log_boot("melee_main returned: %d", result);
    {   /* card.c buffers a save until the game closes it: write anything still buffered before the process ends */
        extern int melee_vita_card_flush(void);
        const int failed = melee_vita_card_flush();
        if (failed) melee_vita_log_err("[CARD] %d buffered save(s) could not be written at exit", failed);
    }
    {   /* (pad.c, branch hd/L-ctrl: weak so this links before that merge) */
        extern void melee_vita_pad_stop_all_rumble(void) __attribute__((weak));
        if (melee_vita_pad_stop_all_rumble) melee_vita_pad_stop_all_rumble();
    }
    melee_launch_guard_disarm();   /* the game ended by itself (the player quit, even within the first seconds): not a failed start */
    melee_vita_platform_shutdown();
    melee_vita_log_boot("Platform shutdown complete");
    melee_vita_log_stop();
    sceKernelExitProcess(result);
    return result;
}
