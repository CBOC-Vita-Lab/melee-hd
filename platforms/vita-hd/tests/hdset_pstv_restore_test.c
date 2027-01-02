/* SPDX-License-Identifier: GPL-3.0-or-later */
/* Regression test for:
 *   - Finding E(2): PS TV Controls -> Restore Defaults must reset ONLY the targeted port (P1..P4)
 *     and never clobber P1 (or any other port) when resetting P2/P3/P4.
 *   - Finding B: hdset_edge_blocked_by_msaa() reports blocked when MSAA 2x/4x is active on direct-GXM
 *     and unblocked when Anti-Aliasing is set to Off (1x). */
#define _PSP2COMMON_CTRL_H_ 1
#define SCE_KERNEL_MODEL_VITATV 0x20000
int sceKernelGetModelForCDialog(void);

#include <pc/hdset.h>
#include "vita_options.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "../src/pad.c"
void melee_pad_script(PADStatus* st) { (void) st; }
int melee_pad_script_touch(int* x, int* y) { (void) x; (void) y; return 0; }
void mnTouch_Pads(PADStatus* st) { (void) st; }
#include "../src/hdset_pad.c"

static SceCtrlData f_pad[6];
static uint8_t f_type[5];
static int f_pstv = 1;
static uint64_t f_now;

int sceKernelGetModelForCDialog(void) { return f_pstv ? SCE_KERNEL_MODEL_VITATV : 0; }
int sceKernelIsPSVitaTV(void) { return f_pstv; }
uint64_t sceKernelGetProcessTimeWide(void) { return f_now += 16667; }
int sceKernelDelayThread(SceUInt us) { (void) us; return 0; }
int sceCtrlSetSamplingMode(int m) { (void) m; return 0; }
int sceCtrlSetSamplingModeExt(int m) { (void) m; return 0; }
static int peek_pad(int port, SceCtrlData* d, int n)
{
    if (port < 0 || port >= 6 || n <= 0) return 0;
    *d = f_pad[port];
    return 1;
}
int sceCtrlPeekBufferPositive(int p, SceCtrlData* d, int n) { return peek_pad(p, d, n); }
int sceCtrlPeekBufferPositive2(int p, SceCtrlData* d, int n) { return peek_pad(p, d, n); }
int sceCtrlPeekBufferPositiveExt2(int p, SceCtrlData* d, int n) { return peek_pad(p, d, n); }
int sceCtrlSetActuator(int p, const SceCtrlActuator* a) { (void) p; (void) a; return 0; }
int sceCtrlGetControllerPortInfo(SceCtrlPortInfo* i) { memcpy(i->port, f_type, sizeof(f_type)); return 0; }
int sceTouchSetSamplingState(int a, int b) { (void) a; (void) b; return -1; }
int sceTouchGetPanelInfo(int a, SceTouchPanelInfo* p) { (void) a; (void) p; return -1; }
int sceTouchPeek(int a, SceTouchData* d, unsigned n) { (void) a; (void) d; (void) n; return 0; }

static int s_fail;
#define CHECK(c, what) do { if (!(c)) { fprintf(stderr, "FAIL: %s (%s:%d)\n", what, __FILE__, __LINE__); ++s_fail; } } while (0)

static void snapshot_port(int port, int out[MELEE_VITA_BUTTON_COUNT])
{
    int p;
    for (p = 0; p < MELEE_VITA_BUTTON_COUNT; ++p)
        out[p] = hdset_map_get_phys_port(port, p);
}

static bool maps_equal(const int a[MELEE_VITA_BUTTON_COUNT], const int b[MELEE_VITA_BUTTON_COUNT])
{
    return memcmp(a, b, sizeof(int) * MELEE_VITA_BUTTON_COUNT) == 0;
}

static void restore_controls_layout_for_port(int map_port)
{
    /* Matches src/melee/mn/mnhdset.c page_sel == 3 RK_RESTORE branch. */
    if (hdset_map_per_port_supported()) hdset_map_reset_port(map_port);
    else hdset_map_reset();
}

static void setup_distinct_port_layout(int port)
{
    switch (port) {
    case 0: /* P1 */
        CHECK(hdset_map_assign_port(0, MELEE_VITA_ACTION_A, MELEE_VITA_BUTTON_SQUARE), "P1 custom A -> Square");
        CHECK(hdset_map_assign_port(0, MELEE_VITA_ACTION_SHORT_HOP, MELEE_VITA_BUTTON_L3), "P1 custom Short Hop -> L3");
        break;
    case 1: /* P2 */
        CHECK(hdset_map_assign_port(1, MELEE_VITA_ACTION_A, MELEE_VITA_BUTTON_CIRCLE), "P2 custom A -> Circle");
        CHECK(hdset_map_assign_port(1, MELEE_VITA_ACTION_FULL_HOP, MELEE_VITA_BUTTON_R3), "P2 custom Full Hop -> R3");
        break;
    case 2: /* P3 */
        CHECK(hdset_map_assign_port(2, MELEE_VITA_ACTION_A, MELEE_VITA_BUTTON_TRIANGLE), "P3 custom A -> Triangle");
        CHECK(hdset_map_assign_port(2, MELEE_VITA_ACTION_LIGHT_SHIELD, MELEE_VITA_BUTTON_L3), "P3 custom Light Shield -> L3");
        break;
    case 3: /* P4 */
        CHECK(hdset_map_assign_port(3, MELEE_VITA_ACTION_B, MELEE_VITA_BUTTON_SQUARE), "P4 custom B -> Square");
        CHECK(hdset_map_assign_port(3, MELEE_VITA_ACTION_LIGHT_SHIELD_MOD, MELEE_VITA_BUTTON_R3), "P4 custom LS Mod -> R3");
        break;
    default:
        break;
    }
}

int main(void)
{
    int def_map[MELEE_VITA_BUTTON_COUNT];
    int custom[4][MELEE_VITA_BUTTON_COUNT];
    int cur[MELEE_VITA_BUTTON_COUNT];
    PADStatus st[PAD_MAX_CONTROLLERS];
    int port, i;

    /* 1. PS TV environment + 4 controllers */
    setenv("MELEE_HOST_PSTV", "1", 1);
    unsetenv("GXV_EDGE_WITH_MSAA");
    unsetenv("GXV_RENDER_MSAA");
    f_pstv = 1;
    melee_options_load();
    melee_options_gfx_env();

    memset(f_pad, 0, sizeof(f_pad));
    for (i = 0; i < 6; ++i) {
        f_pad[i].lx = 128; f_pad[i].ly = 128;
        f_pad[i].rx = 128; f_pad[i].ry = 128;
    }
    memset(f_type, 0, sizeof(f_type));
    f_type[1] = SCE_CTRL_TYPE_DS4;
    f_type[2] = SCE_CTRL_TYPE_DS4;
    f_type[3] = SCE_CTRL_TYPE_DS3;
    f_type[4] = SCE_CTRL_TYPE_DS3;

    PADInit();
    melee_vita_pad_scene(1);

    CHECK(hdset_is_pstv(), "PS TV mode active under MELEE_HOST_PSTV=1");
    CHECK(hdset_map_per_port_supported(), "per-port mapping supported on PS TV");

    snapshot_port(0, def_map);
    for (port = 1; port < 4; ++port) {
        snapshot_port(port, cur);
        CHECK(maps_equal(cur, def_map), "all 4 PS TV ports start at default layout");
    }

    /* Customize all 4 ports distinctly */
    for (port = 0; port < 4; ++port) {
        setup_distinct_port_layout(port);
        snapshot_port(port, custom[port]);
        CHECK(!maps_equal(custom[port], def_map), "custom port layout differs from PS TV default");
    }
    for (port = 0; port < 4; ++port) {
        for (i = port + 1; i < 4; ++i) {
            CHECK(!maps_equal(custom[port], custom[i]), "P1..P4 custom layouts are pairwise distinct");
        }
    }

    /* Resetting P2 resets ONLY P2 and leaves P1, P3, P4 intact */
    restore_controls_layout_for_port(1);
    snapshot_port(0, cur); CHECK(maps_equal(cur, custom[0]), "reset P2 keeps P1 intact");
    snapshot_port(1, cur); CHECK(maps_equal(cur, def_map), "reset P2 restores P2 to defaults");
    snapshot_port(2, cur); CHECK(maps_equal(cur, custom[2]), "reset P2 keeps P3 intact");
    snapshot_port(3, cur); CHECK(maps_equal(cur, custom[3]), "reset P2 keeps P4 intact");

    /* Live PADRead check: P1 still has custom Square->A while P2 has PS TV default Cross->A */
    for (i = 0; i < 4; ++i) PADRead(st);
    f_pad[1].buttons = SCE_CTRL_SQUARE;
    f_pad[2].buttons = SCE_CTRL_CROSS;
    PADRead(st);
    CHECK(st[0].button == PAD_BUTTON_A, "live PADRead: P1 custom Square->A survived P2 reset");
    CHECK(st[1].button == PAD_BUTTON_A, "live PADRead: P2 default Cross->A works after P2 reset");
    f_pad[1].buttons = 0;
    f_pad[2].buttons = 0;

    /* Resetting P3 resets ONLY P3 and leaves P1 and P4 intact */
    restore_controls_layout_for_port(2);
    snapshot_port(0, cur); CHECK(maps_equal(cur, custom[0]), "reset P3 keeps P1 intact");
    snapshot_port(2, cur); CHECK(maps_equal(cur, def_map), "reset P3 restores P3 to defaults");
    snapshot_port(3, cur); CHECK(maps_equal(cur, custom[3]), "reset P3 keeps P4 intact");

    /* Resetting P4 resets ONLY P4 and leaves P1 intact */
    restore_controls_layout_for_port(3);
    snapshot_port(0, cur); CHECK(maps_equal(cur, custom[0]), "reset P4 keeps P1 intact");
    snapshot_port(3, cur); CHECK(maps_equal(cur, def_map), "reset P4 restores P4 to defaults");

    /* Re-customize P2..P4, then reset P1: ONLY P1 resets; P2..P4 stay intact */
    for (port = 1; port < 4; ++port) {
        setup_distinct_port_layout(port);
        snapshot_port(port, custom[port]);
    }
    restore_controls_layout_for_port(0);
    snapshot_port(0, cur); CHECK(maps_equal(cur, def_map), "reset P1 restores P1 to defaults");
    snapshot_port(1, cur); CHECK(maps_equal(cur, custom[1]), "reset P1 keeps P2 intact");
    snapshot_port(2, cur); CHECK(maps_equal(cur, custom[2]), "reset P1 keeps P3 intact");
    snapshot_port(3, cur); CHECK(maps_equal(cur, custom[3]), "reset P1 keeps P4 intact");

    /* 2. Finding B: hdset_edge_blocked_by_msaa() logic (MSAA 2x/4x blocked; MSAA Off unblocked) */
    {
        MeleeOptions o;
        melee_options_defaults(&o);
        melee_options_set(&o);
        hdset_begin();

        /* Auto 60 default (scenes start at 4x) -> blocked */
        CHECK(hdset_get(HDS_PERF_MODE) == 0 && hdset_get(HDS_MSAA) == 2, "default is Auto 60 starting at MSAA 4x");
        CHECK(hdset_edge_blocked_by_msaa(), "Auto 60 + MSAA blocks Edge Smoothing");
        hdset_set(HDS_MSAA, 1);
        CHECK(hdset_get(HDS_MSAA) == 1 && hdset_edge_blocked_by_msaa(), "... 2x picked by the player is 2x, and blocks it too");
        hdset_restore(HDS_MSAA);
        CHECK(hdset_get(HDS_MSAA) == 2, "... and Restore Defaults gives the 4x start back");
        setenv("MELEE_AUTO_4X", "0", 1);
        CHECK(hdset_get(HDS_MSAA) == 1, "MELEE_AUTO_4X=0: Auto 60 is 2x, and says so");
        unsetenv("MELEE_AUTO_4X");
        melee_options_note_texture_pack(1);
        CHECK(hdset_get(HDS_MSAA) == 1, "with an HD texture pack too");
        melee_options_note_texture_pack(0);

        /* Auto 60 + MSAA 4x -> blocked */
        hdset_set(HDS_MSAA, 2);
        CHECK(hdset_edge_blocked_by_msaa(), "Auto 60 + MSAA 4x blocks Edge Smoothing");

        /* Explicit GXV_EDGE_WITH_MSAA=1 override -> unblocked */
        setenv("GXV_EDGE_WITH_MSAA", "1", 1);
        CHECK(!hdset_edge_blocked_by_msaa(), "GXV_EDGE_WITH_MSAA=1 overrides MSAA block");
        unsetenv("GXV_EDGE_WITH_MSAA");

        /* Auto 60 + MSAA Off (1x) -> unblocked */
        hdset_set(HDS_MSAA, 0);
        CHECK(!hdset_edge_blocked_by_msaa(), "Auto 60 + MSAA Off allows Edge Smoothing");

        /* Max Quality default (effective 4x when msaa_user cleared) -> blocked */
        hdset_set(HDS_PERF_MODE, 1);
        hdset_restore(HDS_MSAA);
        CHECK(hdset_get(HDS_MSAA) == 2, "Max Quality default resolves to 4x MSAA");
        CHECK(hdset_edge_blocked_by_msaa(), "Max Quality + MSAA 4x blocks Edge Smoothing");

        /* Max Quality + explicit MSAA Off -> unblocked */
        hdset_set(HDS_MSAA, 0);
        CHECK(!hdset_edge_blocked_by_msaa(), "Max Quality + MSAA Off allows Edge Smoothing");

        /* Low Latency -> not reported as MSAA-blocked (handled by lowLatencyForcedOff) */
        hdset_set(HDS_MSAA, 1);
        hdset_set(HDS_PERF_MODE, 2);
        CHECK(!hdset_edge_blocked_by_msaa(), "Low Latency defers to lowLatencyForcedOff");

        /* Restore defaults -> Auto 60 + MSAA 2x -> blocked again */
        hdset_restore(HDS_PERF_MODE);
        hdset_restore(HDS_MSAA);
        CHECK(hdset_edge_blocked_by_msaa(), "restored defaults (MSAA 2x) block Edge Smoothing");

        hdset_end();
    }

    if (s_fail) {
        fprintf(stderr, "hdset_pstv_restore_test: FAILED (%d failures)\n", s_fail);
        return 1;
    }
    printf("hdset_pstv_restore_test: PS TV per-port restore & Edge-MSAA gating OK\n");
    return 0;
}
