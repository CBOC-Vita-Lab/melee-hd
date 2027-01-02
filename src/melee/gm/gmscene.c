#include "gmscene.h"
#ifdef TARGET_PC
#include "pc/net.h"
#include "pc/pc.h"
#include "pc/file_cache.h"
#include "pc/slp.h"
#include "pc/widescreen.h"
#endif

#include "gm_1A36.h"
#include "gm_1A3F.h"
#include "gm_unsplit.h"
#include "gmmain_lib.h"
#include "gmscdata.h"
#include "gmprewarm.h"
#include <dolphin/os/OSThread.h>
#include <melee/db/db.h>
#include <melee/if/ifcoget.h>
#include <melee/lb/lb_013B.h>
#include <melee/lb/lb_0195.h>
#include <melee/lb/lbaudio_ax.h>
#include <melee/lb/lbcardgame.h>
#include <melee/lb/lbheap.h>
#include <sysdolphin/baselib/class.h>
#include <sysdolphin/baselib/controller.h>
#include <sysdolphin/baselib/gobjproc.h>
#include <sysdolphin/baselib/hsdprof.h>
#include <sysdolphin/baselib/tobj.h>
#include <sysdolphin/baselib/hsd_3924.h>
#include <sysdolphin/baselib/hsd_392C.h>
#include <sysdolphin/baselib/initialize.h>
#include <sysdolphin/baselib/leak.h>
#include <sysdolphin/baselib/perf.h>
#include <sysdolphin/baselib/skin_worker.h>
#include <sysdolphin/baselib/draw_prep.h>
#include <sysdolphin/baselib/dobj.h>
#include <sysdolphin/baselib/matrk.h>
#include <sysdolphin/baselib/sobjlib.h>
#ifdef TARGET_PC
#include <melee/cm/camera.h>
#include <melee/mn/mntouch.h>
#endif

/* 479D30 */ static HSD_GObjLibInitDataType gobj_init_data;
/* 479D58 */ static struct gm_80479D58_t gm_80479D58;
/* 4D672C */ HSD_GObj* gm_804D672C;
/* 4D6728 */ UNK_T gm_804D6728;
/* 4D6724 */ void (*gm_804D6724)(void);
/* 4D6720 */ struct GameSceneInfo* gm_804D6720;

static u64 gm_803DA888[8] = {
    0, 0x82FFFA, 0, 0x8EFFFA, 0x800FFA, 0x808FFA, 0x800FFA, 0,
};

u64 gm_803DA8C8[2] = { -1, -1 };

bool gm_GetDbPauseFlag(int bit)
{
    return gm_80479D58.unk_10.x0 & (1ULL << bit);
}

int gm_801A4624(void)
{
    return gm_80479D58.unk_10.x0;
}

void gm_SetDbPauseFlag(int bit)
{
    gm_80479D58.unk_10.x0 |= 1ULL << bit;
}

void gm_ClearDbPauseFlag(int bit)
{
    gm_80479D58.unk_10.x0 &= ~(1ULL << bit);
}

bool gm_801A46B8(int bit)
{
    return gm_80479D58.unk_10.x2 & (1ULL << bit);
}

bool fn_801A46F4(void)
{
    int i;
    for (i = 0; i < PAD_MAX_CONTROLLERS; i++) {
        HSD_PadStatus* pad = &HSD_PadMasterStatus[(u8) i];
        if (pad->err == 0 && (pad->trigger & HSD_PAD_DPADUP) &&
            (pad->button & HSD_PAD_X))
        {
            return true;
        }
    }
    return false;
}

bool fn_801A47E4(void)
{
    int i;
    for (i = 0; i < PAD_MAX_CONTROLLERS; i++) {
        HSD_PadStatus* pad = &HSD_PadMasterStatus[(u8) i];
        if (pad->err == 0 && (pad->trigger & HSD_PAD_Z)) {
            return true;
        }
    }
    return false;
}

u64 gm_801A48A4(u8 arg0)
{
    int i;
    u64 result = 0;

    for (i = 0; i < ARRAY_SIZE(gm_803DA888); i++) {
        if (arg0 & 1) {
            result |= gm_803DA888[i];
        }
        arg0 >>= 1;
    }

    return result;
}

void gm_801A4970(struct gm_DbPauseInputHandlers* db_input)
{
    HSD_PadStatus* temp_r3;
    s8 var_r26;
    s8* temp_r4;
    u64 temp_ret;
    int i;
    PAD_STACK(8);

    var_r26 = 0;
    for (i = 0; i < PAD_MAX_CONTROLLERS; i++) {
        temp_r3 = &HSD_PadMasterStatus[(u8) i];
        if ((temp_r3->trigger & HSD_PAD_DPADRIGHT) &&
            (temp_r3->button & HSD_PAD_X))
        {
            lbHeap_80015DF8();
            OSReport("[hsdDumpClassStat] -- Report --\n");
            hsdDumpClassStat(NULL, 0, 1);
            OSReport("\n");
            OSReport("[HSD_ObjDumpStat] -- Report --\n");
            HSD_ObjDumpStat();
            OSReport("\n");
            db_PrintEntityCounts();
            db_PrintThreadInfo();
            HSD_Leak_80387DF8(0);
            if (gm_804D6728 != NULL) {
                gm_801653C8(gm_804D6728);
                gm_804D6728 = NULL;
            } else {
                gm_804D6728 = gm_80165388(0x19, 0x3F, 0, 0xFE);
                if (gm_804D6724 != NULL) {
                    gm_804D6724();
                }
            }
        }
    }

    if (db_input->check_pause != NULL && db_input->check_pause()) {
        if (gm_GetDbPauseFlag(0)) {
            gm_80479D58.unk_10.x0 &= ~1;
        } else {
            gm_80479D58.unk_10.x0 |= 1;
        }
    }
    if (gm_GetDbPauseFlag(0)) {
        if (db_input->check_framestep != NULL && db_input->check_framestep()) {
            gm_80479D58.unk_10.x2 |= 1;
        }
    }
}

void gm_SetDbPauseInputHandlers(Predicate check_db_pause,
                                Predicate check_db_framestep)
{
    gm_80479D58.unk_10.db_input.check_pause = check_db_pause;
    gm_80479D58.unk_10.db_input.check_framestep = check_db_framestep;
}

void gm_801A4B1C(void)
{
    gm_SetDbPauseInputHandlers(fn_801A46F4, fn_801A47E4);
}

void gm_SetPreGObjProcCallback(Event cb)
{
    gm_80479D58.unk_10.pre_gobj_proc = cb;
}

void gm_801A4B50(int arg0)
{
    gm_80479D58.unk_10.unk_34 = arg0;
}

void gm_801A4B60(void)
{
    gm_80479D58.unk_C = 1;
}

void gm_801A4B74(void)
{
    gm_80479D58.unk_C = 2;
}

void gm_801A4B88(struct GameSceneInfo* info)
{
    gm_804D6720 = info;
#ifdef TARGET_PC
    pc_file_cache_mark("scene", info ? (int) info->scene_kind : -1);
    /* Every mode fights in a VS scene: Classic, Adventure, All-Star, Event,
     * Stadium and Special Smash all arrive here with GS_VS. Menus, results and
     * cutscenes keep the original aspect. */
    pc_widescreen_set_scene(info && (info->scene_kind == GS_VS ||
        info->scene_kind == GS_SUDDEN_DEATH || info->scene_kind == GS_TRAINING ||
        info->scene_kind == GS_CAMERA_VS ||
        pc_widescreen_menu_wide(info->scene_kind)));
#endif
}

/// @brief returns a pointer to the current scenes enter data
void* gm_GetCurrentSceneEnterData(void)
{
    return gm_804D6720->enter_data;
}

/// @brief returns a pointer to the current scenes exit data
void* gm_GetCurrentSceneExitData(void)
{
    return gm_804D6720->exit_data;
}

u32 gm_801A4BA8(void)
{
    return gm_80479D58.unk_0;
}

u32 gm_801A4BB8(void)
{
    return gm_80479D58.unk_8;
}

HSD_GObj* gm_801A4BC8(void)
{
    return gm_804D672C;
}

void fn_801A4BD0(HSD_GObj* gobj) {}

void gm_801A4BD4(void)
{
    PAD_STACK(0x18);

    gm_SetDbPauseInputHandlers(fn_801A46F4, fn_801A47E4);
    gm_SetPreGObjProcCallback(NULL);
    gm_801A4B50(0);

    lb_80019880(OSSecondsToTicks(1.0F / GM_FPS));
    HSD_GObjSetInitDefaults(&gobj_init_data);
    gobj_init_data.gproc_pri_max = 0x18;
    HSD_SObjLib_804D7960 =
        HSD_GObj_803912A8(&gobj_init_data, &HSD_SObjLib_8040C3A4);
    HSD_SObjLib_803A44A4();
    gobj_init_data.unk_2 = &gm_80479D58.unk_10.unk_28;
    HSD_GObjInit(&gobj_init_data);
#ifdef TARGET_PC
    Camera_ClearGObj();
#endif
    hsd_80392474();
    un_802FF78C();
    gm_804D672C = GObj_Create(14, 0, 0);
    if (gm_804D672C != NULL) {
        HSD_GObj_SetupProc(gm_804D672C, fn_801A4BD0, 0);
    }
    gm_804D6728 = NULL;
    gm_804D6724 = NULL;
    gm_801A3E88();
    lbAudioAx_8002835C();
    lb_80014534();
}

GameScene* gm_FindGameSceneHandler(u8 kind)
{
    GameScene* cur;
    for (cur = gm_GetAllGameScenes(); cur->kind != GS_COUNT; cur++) {
        if (cur->kind == kind) {
            return cur;
        }
    }
    return NULL;
}

static inline u64 maybe_gm_801A48A4(u8 i)
{
    u64 temp_ret = gm_801A48A4(i);
    if (gm_80479D58.unk_10.unk_38_0) {
        return temp_ret;
    } else {
        return -1ULL;
    }
}

/// One simulation tick. Returns true when the scene asked to end.

/* MELEE_HSD_PROF=1: game-thread milliseconds per 600 pictures split into the simulation tick and the draw walk, plus the
 * render-walk counters of hsdprof.h. */
#include <stdlib.h>
#include <time.h>
unsigned hsdprof_cnt[HSDPROF_N];
unsigned hsd_opt_state;
unsigned hsd_opt_read(void)
{
    const char* e = getenv("MELEE_HSD_OPT");
    unsigned m = e != NULL ? (unsigned) strtoul(e, NULL, 0) : HSDOPT_ALL;
    hsd_opt_state = m | 0x80000000u;   /* never 0: "read" */
    return hsd_opt_state;
}
static int s_prof_on = -1;
static double s_prof_upd, s_prof_draw;
static unsigned s_prof_pics, s_prof_prev[HSDPROF_N];
static double prof_now(void)
{
    struct timespec ts;
#ifdef CLOCK_THREAD_CPUTIME_ID
    clock_gettime(CLOCK_THREAD_CPUTIME_ID, &ts);   /* the game thread's own CPU time: waits on the renderer are not counted */
#else
    clock_gettime(CLOCK_MONOTONIC, &ts);
#endif
    return (double) ts.tv_sec * 1e3 + (double) ts.tv_nsec / 1e6;
}
static int prof_on(void)
{
    if (s_prof_on < 0) {
        const char* e = getenv("MELEE_HSD_PROF");
        s_prof_on = e != NULL && e[0] != '0';
    }
    return s_prof_on;
}
static void prof_picture_done(void)
{
    if (++s_prof_pics % 600 == 0) {
        unsigned d[HSDPROF_N];
        int i;
        for (i = 0; i < HSDPROF_N; i++) {
            d[i] = hsdprof_cnt[i] - s_prof_prev[i];
            s_prof_prev[i] = hsdprof_cnt[i];
        }
        OSReport("[HSDPROF] pic %u: update %.3f ms, draw walk %.3f ms (per picture, last 600); per picture: invalidate %u (all %u) "
                 "tobj setup %u load %u skip %u | ps quads %u begin %u texload %u | lod walk %u skip %u | shadowchk %u skip %u\n",
                 s_prof_pics, s_prof_upd / 600.0, s_prof_draw / 600.0, d[HSDPROF_INVALIDATE] / 600, d[HSDPROF_INVALIDATE_ALL] / 600,
                 d[HSDPROF_TOBJ_SETUP] / 600, d[HSDPROF_TOBJ_LOAD] / 600, d[HSDPROF_TOBJ_SKIP] / 600, d[HSDPROF_PS_QUAD] / 600,
                 d[HSDPROF_PS_BEGIN] / 600, d[HSDPROF_PS_TEXLOAD] / 600, d[HSDPROF_LOD_WALK] / 600, d[HSDPROF_LOD_SKIP] / 600,
                 d[HSDPROF_SHADOWCHK] / 600, d[HSDPROF_SHADOWCHK_SKIP] / 600);
        OSReport("[HSDPROF] quad batch cuts per picture: blend %u acmp %u tev %u chanctl %u chanreg %u tevreg %u zmode %u fog %u mirror %u lut %u tex %u texlod %u mtx %u nonquad %u end %u fmt/full %u\n",
                 d[HSDPROF_PS_FL0] / 600, d[HSDPROF_PS_FL0 + 1] / 600, d[HSDPROF_PS_FL0 + 2] / 600, d[HSDPROF_PS_FL0 + 3] / 600,
                 d[HSDPROF_PS_FL0 + 4] / 600, d[HSDPROF_PS_FL0 + 5] / 600, d[HSDPROF_PS_FL0 + 6] / 600, d[HSDPROF_PS_FL0 + 7] / 600,
                 d[HSDPROF_PS_FL0 + 8] / 600, d[HSDPROF_PS_FL0 + 9] / 600, d[HSDPROF_PS_FL0 + 10] / 600, d[HSDPROF_PS_FL0 + 11] / 600,
                 d[HSDPROF_PS_FL0 + 12] / 600, d[HSDPROF_PS_FL0 + 13] / 600, d[HSDPROF_PS_FL0 + 14] / 600, d[HSDPROF_PS_FL0 + 15] / 600);
        s_prof_upd = s_prof_draw = 0.0;
    }
}

#ifdef TARGET_PC
static int s_scene_kind = -1;
/* Stage intros, cutscenes and other pages that only wait for START: a tap does it too. */
static void scene_tap(void)
{
    switch (s_scene_kind) {
    case GS_INTRO_NORMAL: case GS_REGEND_CONGRATS: case GS_CUTSCENE_LUIGI: case GS_CUTSCENE_BRINSTAR: case GS_CUTSCENE_EXPLOSION: case GS_CUTSCENE_3KIRBYS:
    case GS_CUTSCENE_GIANTKIRBY: case GS_CUTSCENE_STARFOX: case GS_CUTSCENE_FZERO: case GS_CUTSCENE_METAL: case GS_CUTSCENE_BOWSERTOY: case GS_CUTSCENE_GIGATRANSFORM:
    case GS_CUTSCENE_GIGADEFEATED: case GS_MOVIE_END: case GS_MOVIE_OMAKE15:
        mnTouch_Anywhere(PAD_BUTTON_START);
        break;
    default: break;
    }
}
#endif

static bool gm_RunSimTick_inner(void (*on_frame)(void), struct gm_80479D58_t* temp_r25)
{
    lb_800198E0();
    if (DbLevel >= DbLKind_DebugRom) {
        gm_801A4970(&temp_r25->unk_10.db_input);
    }
    if (gm_801A46B8(0) || !gm_GetDbPauseFlag(0)) {
        temp_r25->unk_10.unk_38_0 = true;
    } else {
        temp_r25->unk_10.unk_38_0 = false;
    }
    if (gm_80479D58.unk_10.unk_38_0) {
        lb_80019900();
        if (lb_80019A30(0)) {
            gm_EvaluateAllControllerInputs();
        }
        if (lb_80019A30(0) && on_frame != NULL) {
#ifdef TARGET_PC
            scene_tap();
#endif
            on_frame();
        }
    }
    if (gm_80479D58.unk_10.x0 != gm_80479D58.unk_10.x1 ||
        temp_r25->unk_10.x2 != temp_r25->unk_10.x3)
    {
        temp_r25->unk_10.unk_20 = maybe_gm_801A48A4(temp_r25->unk_10.x0);
        temp_r25->unk_10.x1 = temp_r25->unk_10.x0;
        temp_r25->unk_10.x3 = temp_r25->unk_10.x2;
        temp_r25->unk_10.x2 = 0;
    }
    temp_r25->unk_10.unk_28 = temp_r25->unk_10.unk_20;
    if (!lb_80019A30(0)) {
        temp_r25->unk_10.unk_28 |= gm_803DA8C8[temp_r25->unk_10.unk_34];
    }
    if (!lb_80019A30(1)) {
        temp_r25->unk_10.unk_28 |= ~gm_803DA8C8[temp_r25->unk_10.unk_34];
    }
    if (DbLevel >= DbLKind_DebugRom) {
        db_CheckScreenshot();
    }
    lbAudioAx_80027DF8();
    if (temp_r25->unk_10.pre_gobj_proc != NULL) {
        temp_r25->unk_10.pre_gobj_proc();
    }
#ifdef TARGET_PC
    pc_slp_tick_begin();
#endif
    HSD_GObj_RunProcs();
#ifdef TARGET_PC
    pc_slp_tick_end(temp_r25->unk_10.unk_28);
#endif
    if (temp_r25->unk_0 != -2) {
        temp_r25->unk_0++;
    }
    if (gm_80479D58.unk_10.unk_38_0 && lb_80019A30(0)) {
        if (temp_r25->unk_8 != -2) {
            temp_r25->unk_8++;
        }
    }
    HSD_PerfSetCPUTime();
    if (DbLevel >= DbLKind_DebugRom) {
        OSCheckActiveThreads();
    }
    gmMainLib_8046B0F0.xC = false;
    return temp_r25->unk_C != 0;
}

/* PORT (L-simperf): what the game thread is doing, for the on-device sampler's split (vgx_gxm_sampler.cpp):
 * 1 = simulation tick, 2 = draw walk, 0 = the rest of the scene loop. Two stores a tick; never read by the game. */
volatile int melee_game_phase;
#ifndef MELEE_VITA_RELEASE
#define MELEE_GAME_PHASE(v) (melee_game_phase = (v))
#else
#define MELEE_GAME_PHASE(v) ((void) 0)   /* (release builds: no profiling stores) */
#endif

static bool gm_RunSimTick(void (*on_frame)(void), struct gm_80479D58_t* temp_r25)
{
    bool r;
    double t0;
    if (!prof_on()) {
        MELEE_GAME_PHASE(1);
        r = gm_RunSimTick_inner(on_frame, temp_r25);
        MELEE_GAME_PHASE(0);
        return r;
    }
    t0 = prof_now();
    MELEE_GAME_PHASE(1);
    r = gm_RunSimTick_inner(on_frame, temp_r25);
    MELEE_GAME_PHASE(0);
    s_prof_upd += prof_now() - t0;
    return r;
}

#ifdef TARGET_PC
/* The scene-end request while the netcode agrees a frame for it; 0 = none.
 * One scene loop runs at a time, so one slot is the whole state. */
static int s_scene_end_held;

/* True when the scene may end on this tick. A scene ends when its own code
 * asks to, and how many ticks that takes depends on how fast the machine
 * loaded, so under netplay the request is latched here and released on the
 * frame both peers agreed (src/pc/net.c pc_net_scene_hold). */
static bool scene_end_gate(struct gm_80479D58_t* st)
{
    if (st->unk_C != 0) {
        if (!pc_net_scene_hold()) {
            s_scene_end_held = 0;
            return true;
        }
        s_scene_end_held = st->unk_C;
        st->unk_C = 0;
    } else if (s_scene_end_held != 0 && !pc_net_scene_hold()) {
        st->unk_C = s_scene_end_held;
        s_scene_end_held = 0;
        return true;
    }
    return false;
}
#endif

#ifdef TARGET_PC
/* The hitch report (vgx/vgx/src/vgx_prewarm.h, MELEE_HITCH, test builds); weak: the stub GX build has no renderer */
extern void melee_hitch_mark(const char* what) __attribute__((weak));
extern void melee_hitch_scene(int in_match) __attribute__((weak));
extern void melee_hitch_game(int phase) __attribute__((weak));
#if !defined(MELEE_VITA_RELEASE)
#define HITCH_GAME(phase) ((void) (melee_hitch_game != NULL ? melee_hitch_game(phase) : (void) 0))
#else
#define HITCH_GAME(phase) ((void) 0)
#endif
#endif

void gm_801A4D34(void (*on_frame)(void), GameSceneInfo* info)
{
    int pad_queue_count;
    int i;
    struct gm_80479D58_t* temp_r25;
#ifdef TARGET_PC
    bool in_match, prewarm_due;
    u32 ticks = 0;
#endif

    PAD_STACK(28);

#ifdef TARGET_PC
    s_scene_kind = info == NULL ? -1 : (int) info->scene_kind;
    /* v1.2 Direct-GXM: let menu_cadence auto-measure Title & Stage Select at 60 FPS (auto-falls back to 30 if frames miss). */
    pc_bootui_scene(info == NULL ? 0 : (info->scene_kind == GS_VS || info->scene_kind == GS_SUDDEN_DEATH || info->scene_kind == GS_TRAINING ||
                                        info->scene_kind == GS_CAMERA_VS) ? 1 : 0);
#endif
    {
        extern void gmDrawPrep_Init(void);
        gmDrawPrep_Init();
    }
    temp_r25 = &gm_80479D58;
    gm_801677C0(&temp_r25->unk_10);
    gm_80479D58.unk_0 = 0;
    gm_80479D58.unk_4 = 0;
    gm_80479D58.unk_8 = 0;
    gm_80479D58.unk_C = 0;
#ifdef TARGET_PC
    {
        in_match =
            info != NULL &&
            (info->scene_kind == GS_VS || info->scene_kind == GS_SUDDEN_DEATH ||
             info->scene_kind == GS_TRAINING || info->scene_kind == GS_CAMERA_VS);
        prewarm_due = in_match;
        if (melee_hitch_scene != NULL) {
            melee_hitch_scene(in_match);
        }
        {
            /* the renderer keeps what it measured by scene; a match has said so itself (gmvs.c, vgx_melee_match) */
            extern void vgx_melee_screen(int kind) __attribute__((weak));
            if (!in_match && info != NULL && vgx_melee_screen != NULL) {
                vgx_melee_screen((int) info->scene_kind);
            }
        }
    }
#endif
    HSD_PadFlushQueue(HSD_PAD_FLUSH_QUEUE_LEAVE1);
    lb_8001CF18();

    while (temp_r25->unk_C == 0) {
        hsd_80392E80();
        gmMainLib_8046B0F0.xC = false;

        while ((pad_queue_count = lb_80019894()) == 0) {
            lb_800195D0();
#ifdef TARGET_PC
            /* PORT: sleep until the pad alarm is due instead of spinning a
             * core against the workers this frame waits on (src/pc/os.c). */
            pc_os_wait_alarm();
#endif
        }
        lb_800195D0();

        if (HSD_PadGetResetSwitch()) {
            gmMainLib_8046B0F0.resetting = true;
            break;
        }

#ifdef TARGET_PC
        if (gm_GetCurrentGameMode() == GM_ONLINE &&
            pc_net_peer_status() != PC_NET_PEER_OK &&
            info != NULL && info->scene_kind != GS_ONLINE_LOBBY) {
            s_scene_end_held = 0;
            temp_r25->unk_C = 1;
            break;
        }
#endif

#ifdef TARGET_PC
        HITCH_GAME(0);
#endif
        for (i = 0; i < pad_queue_count; i++) {
            HSD_PerfSetStartTime();
#ifdef TARGET_PC
            /* A scene that has asked to end does not get its frame function
             * again: it would re-run the exit path once per held frame
             * (measured: seven "lobby: entering CSS" lines and seven re-seeds
             * from one hand-off). The tick still runs, so pads are consumed
             * and GObjs animate, but the decision is made once. */
            void (*frame_fn)(void) = s_scene_end_held != 0 ? NULL : on_frame;
            pc_net_sync();
            HITCH_GAME(3);
            gm_RunSimTick(frame_fn, temp_r25);
#if !defined(MELEE_VITA_RELEASE)
            if (in_match) {
                gmPrewarm_SimCheck(++ticks);
            }
#endif
            /* Finish rollback / sync-test re-simulation before gating the exit,
             * but never insert
             * a fresh tick past an exit request or its agreed boundary. */
            while (pc_net_after_tick(temp_r25->unk_C != 0 || s_scene_end_held != 0)) {
                /* (a rollback put older game state back without going through the code that writes it) */
                HSD_MatTouchAll();
                HSD_AnimAdded();
#ifdef MELEE_DPREP
                hsd_dprep_forget();
#endif
                gm_RunSimTick(frame_fn, temp_r25);
            }
            /* Per TICK, not per pad batch: a batch is however many pad
             * periods the last load let pile up, so checking once per batch
             * ends the scene a whole batch late on the peer that loaded
             * slower -- the very gap this is here to close. */
            if (scene_end_gate(temp_r25)) {
                break;
            }
#else
            if (gm_RunSimTick(on_frame, temp_r25)) {
                break;
            }
#endif
        }
        if (temp_r25->unk_C == 2) {
            break;
        }

#ifdef TARGET_PC
        pc_net_render_audit(false); /* (before the pre-warm: its pictures are drawing too) */
        if (prewarm_due) {
            prewarm_due = false;
            gmPrewarm_MatchStart();
        }
        HITCH_GAME(1);
#endif
        lb_800195D0();
        {
            double prof_t0 = prof_on() ? prof_now() : 0.0;
        MELEE_GAME_PHASE(2);
        GXInvalidateVtxCache();
        GXInvalidateTexAll();
        HSD_TObjCacheInvalidate();
        HSD_StartRender(HSD_RP_SCREEN);
#ifdef MELEE_SKIN_WORKER
        melee_skin_begin_frame();
#endif
        hsd_matrk_begin();
#ifdef MELEE_DPREP
        hsd_dprep_begin();
#endif
        HSD_GObj_80390FC0();
#ifdef MELEE_DPREP
        hsd_dprep_end();
#endif
#ifdef MELEE_SKIN_WORKER
        melee_skin_end_frame();
#endif
        HSD_Init_803755A8();
        HSD_PerfSetDrawTime();
#ifdef TARGET_PC
        HITCH_GAME(2);
#endif
        HSD_VICopyXFBAsync(HSD_RP_SCREEN);
        MELEE_GAME_PHASE(0);
            if (prof_on()) {
                s_prof_draw += prof_now() - prof_t0;
                prof_picture_done();
            }
        }
#ifdef TARGET_PC
        pc_net_render_audit(true);
#endif
        if (temp_r25->unk_4 != -2U) {
            temp_r25->unk_4++;
        }
        db_TakeScreenshotIfPending();
        HSD_PerfSetTotalTime();
        HSD_PerfInitStat();
    }
#ifdef TARGET_PC
    if (melee_hitch_scene != NULL) {
        melee_hitch_scene(0);
    }
    pc_bootui_scene(0);
#endif
    HSD_VIWaitXFBFlush();
}
