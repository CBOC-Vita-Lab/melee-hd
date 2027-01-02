/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Host test of options.c's release config.txt path (built with MELEE_OPTIONS_FORCE_RELEASE_CFG):
 *   - every switch documented in KNOWN-ISSUES.md "Recovery Switches" is accepted and reaches its reader (config table, and the environment
 *     for the getenv readers), simulation / tester switches are refused, and the environment gets exactly the explicit list;
 *   - Max Quality's 4x multisampling only while the player never chose a level (msaa_user), Auto 60 keeps a fixed size.
 * usage: options_release_test <KNOWN-ISSUES.md> <config.txt path the binary was built with> */
#include "vita_options.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

/* Pull in hdset.c and pc_stubs.c directly so run_tests.sh exercises HDS_CAMERA_ZOOM and pc_get_camera_zoom() without extra link args. */
bool hdset_rumble_capable(void) { return false; }
#include "../src/hdset.c"
#include "../src/pc_stubs.c"
static bool s_fake_net_active;
static bool s_fake_net_det;
bool pc_net_active(void) { return s_fake_net_active; }
bool pc_net_deterministic(void) { return s_fake_net_det; }

static int s_fail;
#define CHECK(c, what) do { if (!(c)) { fprintf(stderr, "FAIL: %s (%s:%d)\n", what, __FILE__, __LINE__); ++s_fail; } } while (0)

/* keys whose reader uses getenv() (vgx), so a release build must put them in the environment */
static int env_reader(const char* key)
{
    return !strcmp(key, "GXV_HDTEX") || !strcmp(key, "GXV_CORE3") || !strcmp(key, "GXV_VITA_CLOCKS") || !strcmp(key, "GXV_CLOCK_KEEP") ||
           !strcmp(key, "MELEE_SHADERPACK_OFF") || !strcmp(key, "MELEE_SHADERPACK_MERGE");
}

/* Write an authentic legacy 40-byte settings.bin of format version 1, 2 or 3 (32-byte payload) with camera_zoom == 0. */
static void write_legacy_settings(const char* root, uint32_t version, uint8_t msaa, uint8_t msaa_user, uint8_t perf_mode)
{
    struct { uint32_t magic, version; uint8_t opts[32]; uint32_t check; } f;
    MeleeOptions tmp;
    char path[512];
    uint32_t h = 2166136261u;
    size_t i;
    FILE* out;
    memset(&f, 0, sizeof f);
    melee_options_defaults(&tmp);
    tmp.msaa = msaa;
    tmp.msaa_user = msaa_user;
    tmp.performance_mode = perf_mode;
    tmp.camera_zoom = 0;       /* pre-zoom settings.bin had reserved[0] == 0 */
    memcpy(f.opts, &tmp, 29);  /* offsets 0..28 were the v1..v3 fields; 29..31 were reserved[3] == 0 */
    f.magic = 0x3150444Du;
    f.version = version;
    for (i = 0; i < sizeof(f.opts); ++i) h = (h ^ f.opts[i]) * 16777619u;
    f.check = h ^ f.version;
    snprintf(path, sizeof path, "%s/settings.bin", root);
    out = fopen(path, "wb");
    if (out) { fwrite(&f, sizeof f, 1, out); fclose(out); }
}

/* Fork a clean process (before parent loads options) to verify v1/v3 settings.bin migrates camera_zoom -> 100 and all v4 fields to defaults. */
static int check_legacy_migration_in_child(const char* root, uint32_t version)
{
    pid_t pid;
    int status = 0;
    write_legacy_settings(root, version, 1, version == 3u ? 1 : 0, 0);
    fflush(NULL);
    pid = fork();
    if (pid == 0) {
        const MeleeOptions* o;
        melee_options_load();
        o = melee_options_get();
        int ok = o->camera_zoom == 100 &&
                 o->stick_curve == 0 &&
                 o->cstick_deadzone == 4 &&
                 o->cstick_reach == 5 &&
                 o->stick_diag_notch == 0 &&
                 o->trigger_mode == 0 &&
                 o->trigger_hard_press == 175 &&
                 o->rear_debounce == 2 &&
                 o->extra_pads == 0 &&
                 o->tap_jump == 1 &&
                 o->rstick_mode == 0 &&
                 o->net_delay == 0 &&
                 o->low_lag_drain == 1 &&
                 o->shield_jump_grab == 0;
        _exit(ok ? 0 : 1);
    }
    if (pid < 0) return 0;
    if (waitpid(pid, &status, 0) != pid) return 0;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

/* A settings.bin as v1.0.0 wrote it (version 2, msaa_user a reserved zero byte): Off multisampling and Max Quality must survive the upgrade. */
static void write_v100_settings(const char* root)
{
    write_legacy_settings(root, 2u, 0, 0, 1);
}

int main(int argc, char** argv)
{
    char keys[32][48], vals[32][128];
    int nkeys = 0, in_table = 0;
    char line[512];
    FILE* doc;
    FILE* cfg;
    if (argc < 3) { fprintf(stderr, "usage: %s KNOWN-ISSUES.md config.txt\n", argv[0]); return 2; }
    doc = fopen(argv[1], "r");
    if (!doc) { perror(argv[1]); return 2; }
    while (fgets(line, sizeof line, doc)) {
        if (strstr(line, "## Recovery Switches") || strstr(line, "## If Something Goes Wrong")) { in_table = 1; continue; }
        if (in_table && line[0] == '#') break;
        if (in_table && line[0] == '|' && line[1] == ' ' && line[2] == '`') {
            char* k = line + 3;
            char* eq = strchr(k, '=');
            char* tick = strchr(k, '`');
            if (!eq || !tick || eq > tick || nkeys >= 32) continue;
            *eq = 0;
            snprintf(keys[nkeys], sizeof keys[0], "%.47s", k);
            /* the documented value, or a stand-in for a placeholder like <path> */
            *tick = 0;
            snprintf(vals[nkeys], sizeof vals[0], "%.127s", eq[1] == '<' ? "uma0:data/melee-hd/GALE01.ISO" : eq + 1);
            ++nkeys;
        }
    }
    fclose(doc);
    CHECK(nkeys >= 7, "the Recovery Switches table was found and parsed");

    cfg = fopen(argv[2], "w");
    if (!cfg) { perror(argv[2]); return 2; }
    for (int i = 0; i < nkeys; ++i) fprintf(cfg, "%s=%s\n", keys[i], vals[i]);
    /* refused in a player build: simulation, tester and network switches, renderer switches outside the explicit list */
    fputs("core3_anim=0\ncore3_dyn=0\nMELEE_CORE3_ANIM=0\nfpu_fz=0\nMELEE_DEBUG_VS=1\nMELEE_BOOT_SCENE=3\nMLH_NET_SELFTEST=https://example.invalid/\n"
          "MELEE_HTTPS_SELFTEST=1\nGXV_RENDER_SIZE=640x480\nGXV_AUTOQ=1\nGXV_CORE3_AUDIO=0\n", cfg);
    fclose(cfg);

    unsetenv("GXV_HDTEX"); unsetenv("GXV_CORE3"); unsetenv("GXV_VITA_CLOCKS"); unsetenv("GXV_CLOCK_KEEP");
    unsetenv("MELEE_SHADERPACK_OFF"); unsetenv("MELEE_SHADERPACK_MERGE"); unsetenv("GXV_RENDER_SIZE"); unsetenv("GXV_AUTOQ");
    unsetenv("GXV_MENU60"); unsetenv("GXV_FOGCUT");
    CHECK(sizeof(MeleeOptions) == 48, "MeleeOptions v4 on-disk layout is 48 bytes");
    {   /* an upgrader's v1/v2/v3 settings.bin (beside config.txt = the test's MELEE_HD_ROOT), written before the first load */
        char root[400];
        char* slash;
        snprintf(root, sizeof root, "%s", argv[2]);
        slash = strrchr(root, '/');
        if (slash) *slash = 0;
        CHECK(check_legacy_migration_in_child(root, 1u), "v1 settings.bin with reserved[0]==0 migrates camera_zoom to 100");
        CHECK(check_legacy_migration_in_child(root, 3u), "v3 settings.bin with reserved[0]==0 migrates camera_zoom to 100");
        write_v100_settings(root);
    }
    melee_options_load();
    CHECK(melee_options_get()->msaa == 0 && melee_options_get()->msaa_user == 1, "v1.0.0 settings: Off is kept as the player's own choice");
    CHECK(melee_options_get()->camera_zoom == 100, "v2 settings.bin with reserved[0]==0 migrates camera_zoom to 100");
    {
        unsetenv("GXV_RENDER_MSAA");
        unsetenv("GXV_MENU60"); unsetenv("GXV_FOGCUT");
        melee_options_gfx_env();
        CHECK(melee_options_get()->performance_mode == 1 && melee_options_effective_msaa() == 1, "v1.0.0 Max Quality + MSAA Off stays Off, not 4x");
        CHECK(getenv("GXV_MENU60") && !strcmp(getenv("GXV_MENU60"), "4"), "menus keep edge smoothing: GXV_MENU60=4");
        CHECK(getenv("GXV_FOGCUT") && !strcmp(getenv("GXV_FOGCUT"), "3"), "menus keep their fog, the cheap way: GXV_FOGCUT=3");
        unsetenv("GXV_RENDER_MSAA"); unsetenv("GXV_RENDER_SIZE"); unsetenv("GXV_AUTOQ");
    }

    for (int i = 0; i < nkeys; ++i) {
        char what[200];
        snprintf(what, sizeof what, "documented switch %.47s is allowed in release", keys[i]);
        CHECK(melee_options_release_cfg_allowed(keys[i]), what);
        snprintf(what, sizeof what, "documented switch %.47s reaches melee_cfg_get", keys[i]);
        CHECK(melee_cfg_get(keys[i]) && !strcmp(melee_cfg_get(keys[i]), vals[i]), what);
        if (env_reader(keys[i])) {
            snprintf(what, sizeof what, "documented switch %.47s (a getenv reader) reaches the environment", keys[i]);
            CHECK(getenv(keys[i]) && !strcmp(getenv(keys[i]), vals[i]), what);
        } else if (strncmp(keys[i], "GXV_", 4) != 0 && strncmp(keys[i], "MELEE_SHADERPACK_", 17) != 0) {
            snprintf(what, sizeof what, "%.47s stays out of the environment (explicit list only)", keys[i]);
            CHECK(getenv(keys[i]) == NULL, what);
        }
    }
    {
        static const char* const refused[] = { "core3_anim", "core3_dyn", "MELEE_CORE3_ANIM", "fpu_fz", "MELEE_DEBUG_VS", "MELEE_BOOT_SCENE",
                                               "MLH_NET_SELFTEST", "MELEE_HTTPS_SELFTEST", "GXV_RENDER_SIZE", "GXV_AUTOQ", "GXV_CORE3_AUDIO" };
        for (size_t i = 0; i < sizeof refused / sizeof refused[0]; ++i) {
            char what[200];
            snprintf(what, sizeof what, "%s is refused in release", refused[i]);
            CHECK(!melee_options_release_cfg_allowed(refused[i]) && melee_cfg_get(refused[i]) == NULL && getenv(refused[i]) == NULL, what);
        }
        CHECK(!melee_options_release_cfg_env("MELEE_TITLEART") && !melee_options_release_cfg_env("GXV_RENDER_SIZE") && !melee_options_release_cfg_env(NULL),
              "the environment list is explicit");
    }

    /* Max Quality: 4x only while the player has not chosen a multisampling level */
    {
        MeleeOptions o;
        melee_options_defaults(&o);
        CHECK(o.frame_skip == 1, "frame_skip default stays 1 (keeps game speed)");
        CHECK(o.msaa_user == 0 && o.msaa == 1, "fresh options: 2x, not chosen by the player");
        o.performance_mode = 1;
        melee_options_set(&o);
        CHECK(melee_options_get()->msaa_user == 0, "a save without an msaa change keeps msaa_user 0");
        unsetenv("GXV_RENDER_MSAA"); unsetenv("GXV_RENDER_SIZE"); unsetenv("GXV_AUTOQ");
        melee_options_gfx_env();
        CHECK(melee_options_effective_msaa() == 4, "Max Quality runs 4x when msaa is the default");
        CHECK(melee_options_msaa_rules() == 2, "... and the renderer is told to hold it");
        CHECK(getenv("GXV_AUTOQ") && !strcmp(getenv("GXV_AUTOQ"), "0") && getenv("GXV_RENDER_SIZE") && !strcmp(getenv("GXV_RENDER_SIZE"), "960x544"),
              "Max Quality: AutoQ off, fixed size");
        o = *melee_options_get();
        o.msaa = 2; melee_options_set(&o);
        o = *melee_options_get();
        o.msaa = 1; melee_options_set(&o);   /* back to 2x: now an explicit choice */
        CHECK(melee_options_get()->msaa_user == 1 && melee_options_get()->msaa == 1, "a changed msaa marks it as the player's");
        unsetenv("GXV_RENDER_MSAA"); unsetenv("GXV_RENDER_SIZE"); unsetenv("GXV_AUTOQ");
        melee_options_gfx_env();
        CHECK(melee_options_effective_msaa() == 2, "Max Quality keeps an explicit 2x");
        CHECK(melee_options_msaa_rules() == 0, "... as a fixed level");
        melee_options_defaults(&o);
        o.performance_mode = 0;
        melee_options_set(&o);
        CHECK(melee_options_get()->msaa_user == 0, "restoring the defaults clears msaa_user");
        unsetenv("GXV_RENDER_MSAA"); unsetenv("GXV_RENDER_SIZE"); unsetenv("GXV_AUTOQ");
        melee_options_gfx_env();
        CHECK(melee_options_effective_msaa() == 2 && getenv("GXV_RENDER_SIZE") && !strcmp(getenv("GXV_RENDER_SIZE"), "960x544"),
              "Auto 60: 2x at a fixed 960x544");
        CHECK(melee_options_msaa_rules() == 1, "... by Auto 60's rules");
        unsetenv("MELEE_AUTO_4X");
        CHECK(melee_options_auto_4x() == 1, "Auto 60 starts scenes at 4x");
        setenv("MELEE_AUTO_4X", "0", 1);
        CHECK(melee_options_auto_4x() == 0, "Auto 60's 4x can be turned off (MELEE_AUTO_4X=0)");
        setenv("MELEE_AUTO_4X", "1", 1);
        CHECK(melee_options_auto_4x() == 1, "... and on");
        CHECK(melee_options_release_cfg_allowed("MELEE_AUTO_4X"), "... in a player build too");
        o = *melee_options_get();
        o.msaa = 2; melee_options_set(&o);
        o = *melee_options_get();
        o.msaa = 1; melee_options_set(&o);
        CHECK(melee_options_auto_4x() == 0, "... but 2x picked in HD Settings stays 2x");
        melee_options_defaults(&o);
        o.performance_mode = 1;
        melee_options_set(&o);
        CHECK(melee_options_auto_4x() == 0, "... and it is Auto 60's only");
        melee_options_defaults(&o);
        melee_options_set(&o);
        unsetenv("MELEE_AUTO_4X");
    }

    /* Camera Zoom: sanitization/clamping, HDS_CAMERA_ZOOM round-trip, live apply, and online net-lock safety */
    {
        MeleeOptions o;
        int idx;
        melee_options_defaults(&o);
        CHECK(o.camera_zoom == 100, "camera_zoom default is 100");
        o.camera_zoom = 0; melee_options_set(&o);
        CHECK(melee_options_get()->camera_zoom == 100, "camera_zoom 0 sanitizes to 100");
        o.camera_zoom = 1; melee_options_set(&o);
        CHECK(melee_options_get()->camera_zoom == 85, "camera_zoom <85 (1) clamps to 85");
        o.camera_zoom = 84; melee_options_set(&o);
        CHECK(melee_options_get()->camera_zoom == 85, "camera_zoom <85 (84) clamps to 85");
        o.camera_zoom = 85; melee_options_set(&o);
        CHECK(melee_options_get()->camera_zoom == 85, "camera_zoom 85 preserved");
        o.camera_zoom = 135; melee_options_set(&o);
        CHECK(melee_options_get()->camera_zoom == 135, "camera_zoom 135 preserved");
        o.camera_zoom = 136; melee_options_set(&o);
        CHECK(melee_options_get()->camera_zoom == 135, "camera_zoom >135 (136) clamps to 135");
        o.camera_zoom = 255; melee_options_set(&o);
        CHECK(melee_options_get()->camera_zoom == 135, "camera_zoom >135 (255) clamps to 135");

        melee_options_defaults(&o);
        melee_options_set(&o);
        s_boot_captured = false;
        hdset_begin();
        CHECK(hdset_default(HDS_CAMERA_ZOOM) == 3, "HDS_CAMERA_ZOOM default index is 3 (100%)");
        CHECK(hdset_get(HDS_CAMERA_ZOOM) == 3, "HDS_CAMERA_ZOOM initial index is 3");
        for (idx = 0; idx <= 10; ++idx) {
            int expected_pct = 85 + idx * 5;
            hdset_set(HDS_CAMERA_ZOOM, idx);
            CHECK(hdset_get(HDS_CAMERA_ZOOM) == idx, "HDS_CAMERA_ZOOM index round-trip");
            CHECK(melee_options_get()->camera_zoom == (uint8_t) expected_pct, "HDS_CAMERA_ZOOM live store matches 85 + idx*5");
            CHECK(pc_get_camera_zoom() == (float) expected_pct / 100.0f, "pc_get_camera_zoom matches offline option");
            CHECK(!hdset_needs_restart(), "HDS_CAMERA_ZOOM applies live without restart");
        }
        hdset_set(HDS_CAMERA_ZOOM, -3);
        CHECK(hdset_get(HDS_CAMERA_ZOOM) == 0 && melee_options_get()->camera_zoom == 85, "HDS_CAMERA_ZOOM negative index clamps to 0 (85%)");
        hdset_set(HDS_CAMERA_ZOOM, 42);
        CHECK(hdset_get(HDS_CAMERA_ZOOM) == 10 && melee_options_get()->camera_zoom == 135, "HDS_CAMERA_ZOOM overflow index clamps to 10 (135%)");

        /* Online lock must force exact 1.0f and lock the HD Settings row */
        melee_options_net_lock(1, 1, 0, 1);
        CHECK(hdset_locked(HDS_CAMERA_ZOOM), "HDS_CAMERA_ZOOM is locked online");
        CHECK(pc_get_camera_zoom() == 1.0f, "pc_get_camera_zoom returns exact 1.0f while net-locked");
        melee_options_net_unlock();
        CHECK(!hdset_locked(HDS_CAMERA_ZOOM), "HDS_CAMERA_ZOOM unlocks when offline");
        CHECK(pc_get_camera_zoom() == 1.35f, "pc_get_camera_zoom restores player zoom after net unlock");

        hdset_restore(HDS_CAMERA_ZOOM);
        CHECK(hdset_get(HDS_CAMERA_ZOOM) == 3 && melee_options_get()->camera_zoom == 100 && pc_get_camera_zoom() == 1.0f,
              "hdset_restore resets HDS_CAMERA_ZOOM to 100% (1.0f)");
        hdset_end();
    }

    /* v1.2 (settings.bin v4): sanitization, getters, net-lock determinism for tap_jump / rstick_mode, and on-disk round-trip */
    {
        MeleeOptions o;
        melee_options_defaults(&o);
        o.stick_curve = 9;
        o.cstick_deadzone = 0;
        o.cstick_reach = 99;
        o.stick_diag_notch = 5;
        o.trigger_mode = 7;
        o.trigger_hard_press = 50;
        o.rear_debounce = 9;
        o.extra_pads = 4;
        o.tap_jump = 3;
        o.rstick_mode = 2;
        o.net_delay = 9;
        o.low_lag_drain = 5;
        o.shield_jump_grab = 7;
        melee_options_set(&o);
        CHECK(melee_options_stick_curve() == 0, "stick_curve >3 sanitizes to 0");
        CHECK(melee_options_cstick_deadzone() == 4, "cstick_deadzone 0 sanitizes to 4");
        CHECK(melee_options_cstick_reach() == 5, "cstick_reach >10 sanitizes to 5");
        CHECK(melee_options_stick_diag_notch() == 0, "stick_diag_notch >2 sanitizes to 0");
        CHECK(melee_options_trigger_mode() == 0, "trigger_mode >2 sanitizes to 0");
        CHECK(melee_options_trigger_hard_press() == 120, "trigger_hard_press <120 clamps to 120");
        CHECK(melee_options_rear_debounce() == 3, "rear_debounce >3 clamps to 3");
        CHECK(melee_options_extra_pads() == 0, "extra_pads >2 sanitizes to 0");
        CHECK(melee_options_tap_jump() == 1, "tap_jump >1 sanitizes to 1");
        CHECK(melee_options_rstick_mode() == 0, "rstick_mode >1 sanitizes to 0");
        CHECK(melee_options_net_delay() == 6, "net_delay >6 clamps to 6");
        CHECK(melee_options_low_lag_drain() == 1, "low_lag_drain >1 sanitizes to 1");
        CHECK(melee_options_shield_jump_grab() == 0, "shield_jump_grab >2 sanitizes to 0");

        /* Valid non-default v4 values + online net-lock & pc_net_active/deterministic defense-in-depth */
        melee_options_defaults(&o);
        o.stick_curve = 2;
        o.cstick_deadzone = 6;
        o.cstick_reach = 8;
        o.stick_diag_notch = 2;
        o.trigger_mode = 1;
        o.trigger_hard_press = 155;
        o.rear_debounce = 1;
        o.extra_pads = 2;
        o.tap_jump = 0;
        o.rstick_mode = 1;
        o.net_delay = 3;
        o.low_lag_drain = 0;
        o.shield_jump_grab = 2;
        melee_options_set(&o);
        CHECK(melee_options_stick_curve() == 2 && melee_options_cstick_deadzone() == 6 && melee_options_cstick_reach() == 8, "v4 stick getters");
        CHECK(melee_options_stick_diag_notch() == 2 && melee_options_trigger_mode() == 1 && melee_options_trigger_hard_press() == 155, "v4 diag/trigger getters");
        CHECK(melee_options_rear_debounce() == 1 && melee_options_extra_pads() == 2 && melee_options_net_delay() == 3 && melee_options_low_lag_drain() == 0 && melee_options_shield_jump_grab() == 2, "v4 rear/extra/net/sjg getters");
        CHECK(melee_options_tap_jump() == 0 && melee_options_rstick_mode() == 1, "offline tap_jump=0, rstick_mode=1");
        melee_options_net_lock(1, 1, 0, 1);
        CHECK(melee_options_tap_jump() == 1 && melee_options_rstick_mode() == 0, "net-lock forces vanilla tap_jump=1, rstick_mode=0");
        melee_options_net_unlock();
        CHECK(melee_options_tap_jump() == 0 && melee_options_rstick_mode() == 1, "net-unlock restores local tap_jump/rstick_mode");
        s_fake_net_active = true;
        CHECK(melee_options_tap_jump() == 1 && melee_options_rstick_mode() == 0, "H4 pc_net_active forces vanilla tap_jump/rstick_mode");
        s_fake_net_active = false;
        s_fake_net_det = true;
        CHECK(melee_options_tap_jump() == 1 && melee_options_rstick_mode() == 0, "H4 pc_net_deterministic forces vanilla tap_jump/rstick_mode");
        s_fake_net_det = false;
        CHECK(melee_options_tap_jump() == 0 && melee_options_rstick_mode() == 1, "offline restored after pc_net flags clear");
    }
    if (s_fail) { fprintf(stderr, "options_release_test: %d failure(s)\n", s_fail); return 1; }
    printf("options release config: %d documented switches OK\n", nkeys);
    return 0;
}
