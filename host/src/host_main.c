/* melee_host32: headless entry point. No window, no audio device, pads from a script.
 * See host/README.md for the environment variables. */
#include <dolphin/card.h>
#include <dolphin/os.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "host.h"
#include "vita_options.h"
#include "pc/discfont.h"
#include "pc/pc.h"
#include "pc/widescreen.h"

extern int melee_main(void);
const char* pc_app_version(void);

static double s_boot_t0;
static double boot_now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1e3 + (double)ts.tv_nsec / 1e6;
}
void host_boot_mark(const char* name) {
    static double last;
    const char* off = getenv("MELEE_HOST_BOOT_LOG");
    const double t = boot_now_ms() - s_boot_t0;
    if (s_boot_t0 == 0.0 || (off && off[0] == '0')) return;
    fprintf(stderr, "[boot +%.0f ms] %s (+%.0f ms)\n", t, name, t - last);
    last = t;
}
/* the game's scene frame loops (gmscene.c): the platform side tells its loading screens about matches; here it only marks the timeline */
void pc_bootui_scene(int in_match) {
    static int first = 1;
    (void)in_match;
    if (first) { first = 0; host_boot_mark("first scene frame loop (the game is up)"); }
}

static void usage(const char* argv0) {
    fprintf(stderr,
            "usage: %s [options] <GALE01.iso | extracted-disc-folder>\n"
            "  disc may also be given as MELEE_DISC. Options:\n"
            "  --frames N     exit after N frames (MELEE_EXIT_AFTER_FRAMES)\n"
            "  --vs [mode]    boot straight into a VS match; mode: 1 (default, you vs idle), cpu, cpu4\n"
            "  --stage N      VS stage (StKind number, MELEE_DEBUG_VS_STAGE)\n"
            "  --timing FILE  per-frame tick time CSV (MELEE_HOST_TIMING)\n"
            "  --input SPEC   pad script (MELEE_HOST_INPUT)\n"
            "  --wide         16:9 widescreen projection\n"
            "  --shots N,M,.. save the display copy of those frames as PNG (MELEE_HOST_SHOTS; GX sdk/gl variant only)\n"
            "  --shot-prefix P  PNG file name prefix, P_<frame>.png (MELEE_HOST_SHOT_PREFIX, default 'shot')\n"
            "environment: see host/README.md\n",
            argv0);
    exit(2);
}

extern int host_close_keys(const char* out, char** in, int n) __attribute__((weak));
/* MELEE_HOST_OPT="msaa=0,performance_mode=2,...": a fresh install's options with these changed, in memory only (the shader harvest; "" = the defaults,
 * whatever an earlier run left in the settings file) */
static void host_options_hook(void) {
    const char* e = getenv("MELEE_HOST_OPT");
    MeleeOptions o;
    if (!e) return;
    melee_options_defaults(&o);
    while (*e) {
        const char* eq = strchr(e, '=');
        const size_t n = eq ? (size_t) (eq - e) : 0;
        if (!eq) break;
#define OPT(f) if (n == sizeof #f - 1 && !memcmp(e, #f, n)) o.f = strtol(eq + 1, NULL, 0); else
        OPT(widescreen) OPT(menus_pillar) OPT(msaa) OPT(msaa_user) OPT(aniso) OPT(edge_aa) OPT(edge_str) OPT(hud_native) OPT(show_fps) OPT(unlock_all)
        OPT(frozen_stadium) OPT(performance_mode) OPT(frame_rate) OPT(camera_zoom) OPT(frame_skip)
        fprintf(stderr, "MELEE_HOST_OPT: unknown option at '%s'\n", e);
#undef OPT
        e = strchr(eq, ',');
        if (!e) break;
        e++;
    }
    *(MeleeOptions*) melee_options_get() = o;
}

static void setenv_default(const char* k, const char* v) { setenv(k, v, 0); }

int main(int argc, char** argv) {
    const char* disc = getenv("MELEE_DISC");
    int close_at = 0;
#if defined(__aarch64__)
    /* MELEE_HOST_FZ=1: FPCR flush-to-zero + default-NaN (bits 24, 25) before any thread exists (children inherit it), like platforms/vita-hd/src/vita_fpu.h
     * does for every thread of the Vita build: the host proof for that switch. */
    if (getenv("MELEE_HOST_FZ")) {
        unsigned long long v;
        __asm__ volatile("mrs %0, fpcr" : "=r"(v));
        v |= (1ull << 24) | (1ull << 25);
        __asm__ volatile("msr fpcr, %0" : : "r"(v));
    }
#endif
    int wide = 0;
    s_boot_t0 = boot_now_ms();
    host_boot_mark("main()");
    for (int i = 1; i < argc; i++) {
        const char* a = argv[i];
        if (!strcmp(a, "-h") || !strcmp(a, "--help")) usage(argv[0]);
        else if (!strcmp(a, "--frames") && i + 1 < argc) setenv("MELEE_EXIT_AFTER_FRAMES", argv[++i], 1);
        else if (!strcmp(a, "--vs")) {
            const char* mode = "1";
            if (i + 1 < argc && (!strcmp(argv[i + 1], "cpu") || !strcmp(argv[i + 1], "cpu4") || !strcmp(argv[i + 1], "1"))) mode = argv[++i];
            setenv("MELEE_HOST_VS", mode, 1);
        } else if (!strcmp(a, "--stage") && i + 1 < argc) setenv("MELEE_HOST_STAGE", argv[++i], 1);
        else if (!strcmp(a, "--timing") && i + 1 < argc) setenv("MELEE_HOST_TIMING", argv[++i], 1);
        else if (!strcmp(a, "--input") && i + 1 < argc) setenv("MELEE_HOST_INPUT", argv[++i], 1);
        else if (!strcmp(a, "--wide")) wide = 1;
        else if (!strcmp(a, "--close-keys") && i + 2 < argc) { close_at = i + 1; break; }   /* shader keys -> texts, no game (gxsdk/host_keys.cpp) */
        else if (!strcmp(a, "--shots") && i + 1 < argc) setenv("MELEE_HOST_SHOTS", argv[++i], 1);
        else if (!strcmp(a, "--shot-prefix") && i + 1 < argc) setenv("MELEE_HOST_SHOT_PREFIX", argv[++i], 1);
        else if (a[0] == '-') { fprintf(stderr, "%s: unknown option %s\n", argv[0], a); usage(argv[0]); }
        else disc = a;
    }
    if (getenv("MELEE_HOST_WIDESCREEN") && getenv("MELEE_HOST_WIDESCREEN")[0] == '1') wide = 1;

    /* VS shortcut: the game's own debug-VS switches (src/melee/gm/gmvsmode.c, gmboot.c). */
    const char* vs = getenv("MELEE_HOST_VS");
    if (vs && vs[0]) {
        setenv_default("MELEE_BOOT_SCENE", "vs");
        if (!strcmp(vs, "cpu") || !strcmp(vs, "cpu4")) setenv_default("MELEE_DEBUG_VS", vs);
    }
    if (getenv("MELEE_HOST_STAGE")) setenv_default("MELEE_DEBUG_VS_STAGE", getenv("MELEE_HOST_STAGE"));
    if (getenv("MELEE_HOST_FIGHTER_BASE")) setenv_default("MELEE_DEBUG_VS_FIGHTER_BASE", getenv("MELEE_HOST_FIGHTER_BASE"));
    if (getenv("MELEE_HOST_STOCKS")) setenv_default("MELEE_DEBUG_VS_STOCKS", getenv("MELEE_HOST_STOCKS"));
    /* the title attract-mode demo would otherwise start matches by itself */
    if (!getenv("MELEE_HOST_ATTRACT")) setenv_default("MELEE_NO_ATTRACT", "1"); /* MELEE_HOST_ATTRACT=1: let it run */

#ifdef MELEE_HOST_GXSDK
    /* GX registers hold 26-bit logical addresses (64 MiB): MEM1 beyond 56 MiB would need auto_regions windows. 56 MiB is already
     * more than twice the console's 24 MB; MELEE_HOST_MEM1_MB=24 gives the console size, larger values work but cost auto windows. */
    setenv_default("MELEE_HOST_MEM1_MB", "56");
#endif
    if (close_at) {
        if (!host_close_keys) { fprintf(stderr, "--close-keys: needs the GX SDK variant\n"); return 2; }
        host_options_hook();
        OSInit();
        host_gx_init();
        return host_close_keys(argv[close_at], argv + close_at + 1, argc - close_at - 1);
    }
    OSInit(); /* MEM1 below 4 GB before anything else touches the address space */
    host_boot_mark("OSInit (MEM1)");
    if (host_disc_open(disc) != 0) return 2;
    melee_options_load(); /* the player's options (HD Settings): the glue's MeleeGfxDefaults reads them */
    if (getenv("MELEE_HOST_OPT_FPS")) { /* test hook: the frame-time display on */
        MeleeOptions o = *melee_options_get();
        o.show_fps = 1;
        melee_options_set(&o);
    }
    host_options_hook();
    host_boot_mark("disc opened (FST)");
    if (getenv("MELEE_HOST_BOOTUI_SHOTS")) { host_bootui_shots(getenv("MELEE_HOST_BOOTUI_SHOTS")); return 0; }
    host_gx_init(); /* the SDK -> vgx variant creates its EGL context and registers MEM1 here; the stub does nothing */
    host_boot_mark("GX / EGL init");
    if (!pc_load_disc_fonts(disc)) {
        fprintf(stderr, "melee_host32: warning: could not read font atlases from main.dol "
                        "(folder without sys/main.dol?); text glyphs will be blank\n");
    }
    host_boot_mark("disc fonts");
    host_pad_init_script();
    pc_platform_init();
    host_boot_mark("platform init");
    if (wide) pc_widescreen_set_mode(1);
    host_log("melee_host32 %s: booting (MELEE_BOOT_SCENE=%s, clock=%s)", pc_app_version(),
             getenv("MELEE_BOOT_SCENE") ? getenv("MELEE_BOOT_SCENE") : "title",
             host_clock_is_virtual() ? "virtual" : "real");
    host_boot_mark("entering melee_main");
    int rc = melee_main();
    return rc;
}
