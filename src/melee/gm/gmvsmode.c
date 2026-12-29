#include "gmvsmode.h"

#include <stdlib.h>
#include <string.h>
#include <melee/lb/forward.h>

#include "forward.h"
#include "gm_1A3F.h"
#include "gm_unsplit.h"
#include "gmapproach.h"
#include "gmmovieend.h"
#include "gmresult.h"
#include "gmvsmelee.h"
#include "types.h"
#include <melee/if/if_2FD9.h>
#include <melee/lb/types.h>
#include <melee/mn/types.h>

/* 1B13B8 */ static void onEnterDebugVs(GameModeState*);
/* 1B14A0 */ static void onEnterCss(GameModeState*);
/* 1B14DC */ static void onExitCss(GameModeState*);
/* 1B1514 */ static void onEnterSss(GameModeState*);
/* 1B154C */ static void onExitSss(GameModeState*);
/* 1B1588 */ static void onEnterVs(GameModeState*);
/* 1B15C8 */ static void onExitVs(GameModeState*);
/* 1B1648 */ static void onEnterSuddenDeath(GameModeState*);
/* 1B1688 */ static void onExitSuddenDeath(GameModeState*);
/* 1B16A8 */ static void onEnterResults(GameModeState*);
/* 1B16C8 */ static void onExitResults(GameModeState*);

GameModeState gm_Mode_Vs_States[] = {
    {
        gmVsMode_State_Css,
        lbDvdPreload_3,
        0,
        onEnterCss,
        onExitCss,
        {
            GS_CSS,
            &gmVsMelee_CssData,
            &gmVsMelee_CssData,
        },
    },
    {
        gmVsMode_State_Sss,
        lbDvdPreload_3,
        0,
        onEnterSss,
        onExitSss,
        {
            GS_SSS,
            &gmVsMelee_SssData,
            &gmVsMelee_SssData,
        },
    },
    {
        gmVsMode_State_Vs,
        lbDvdPreload_3,
        0,
        onEnterVs,
        onExitVs,
        {
            GS_VS,
            &gmVsMelee_StartData,
            &gmVsMelee_VsExitInfo,
        },
    },
    {
        gmVsMode_State_SuddenDeath,
        lbDvdPreload_3,
        0,
        onEnterSuddenDeath,
        onExitSuddenDeath,
        {
            GS_SUDDEN_DEATH,
            &gmVsMelee_StartData,
            &gmVsMelee_SuddenDeathExitInfo,
        },
    },
    {
        gmVsMode_State_Results,
        lbDvdPreload_3,
        0,
        onEnterResults,
        onExitResults,
        {
            GS_RESULTS,
            &gmVsMelee_ResultsEnterData,
            NULL,
        },
    },
    {
        gmVsMode_State_Approach,
        lbDvdPreload_2,
        0,
        gm_ModeState_Approach_OnEnter,
        NULL,
        {
            GS_APPROACH,
            &gmVsMelee_ApproachData,
            &gmVsMelee_ApproachData,
        },
    },
    {
        gmVsMode_State_ApproachVs,
        lbDvdPreload_2,
        0,
        gm_ModeState_ApproachVs_OnEnter,
        gm_ModeState_ApproachVs_OnExit,
        {
            GS_VS,
            &gmVsMelee_StartData,
            &gmVsMelee_VsExitInfo,
        },
    },
    {
        gmVsMode_State_Prize,
        lbDvdPreload_2,
        0,
        gm_ModeState_Prize_OnEnter,
        gm_ModeState_Prize_OnExit,
        {
            GS_PRIZE_INTERFACE,
            &if_Scene_Prize_EnterData,
            NULL,
        },
    },
    { GM_GAMEMODESTATE_TERMINATE },
};

enum state_debug {
    state_debug_vs = 1,
    state_debug_results = 3,
};

#if defined(TARGET_PC) && !defined(MELEE_VITA_RELEASE)
/* MELEE_DEBUG_VS_LOOP=<n>: test soak (test builds only; release builds compile none of it). After each debug match the next
 * debug match starts on the next stage of a rotation, n matches in all, and one line per match reports the native-cache and
 * stage-bake counters, the C heap and (Vita) vitaGL's free video memory, so a console run proves scene changes do not leak
 * (launch audit A1/A2/A25). Pair it with MELEE_DEBUG_VS_TIME=<s> (and MELEE_DEBUG_VS=cpu4) so matches end by themselves; the
 * results screen is skipped between matches (it waits for a button) and shown only after the last one.
 * Inert unless the variable is set. */
#if defined(__vita__) || defined(__linux__)
#include <malloc.h>
#define DEBUGVS_HAVE_MALLINFO 1
#endif
#include <dolphin/os.h>
#include <melee/gr/grstaticbake.h>
extern void hsd_native_get_live_counts(uint32_t* out_mobj, uint32_t* out_pobj);
extern uint32_t HSD_MObjNativeGetPendingCount(void);
#ifdef __vita__
/* Backend-agnostic GPU pool free query (0 = CDRAM, 1 = RAM/LPDDR); implemented by vgx_host_gxm_hd.cpp / vgx_host_vita_hd.cpp. */
extern size_t melee_vita_gpu_mem_free(int type) __attribute__((weak));
#endif
extern void core3_anim_get_stats(uint32_t* max_events, uint32_t* max_vec_free, uint32_t* spills, uint32_t* drops,
                                 uint32_t* batches) __attribute__((weak));
static int debugvs_loop_done;
static bool debugvs_loop_continuing;
static int debugvs_loop_total(void)
{
    const char* e = getenv("MELEE_DEBUG_VS_LOOP");
    int n = e != NULL ? atoi(e) : 0;
    return n > 0 && n < 1000 ? n : 0;
}

/* MELEE_AB=<arm>|<arm>|... or MELEE_AB0=<arm>, MELEE_AB1=<arm>, ...: one launch compares switches (port/melee_ab.h).  Every loop match plays the same seeded match on the same stage with
 * the next arm's switches set; the generation counter tells cached knobs to read them again.  Runs while the next match is being built. */
#include <port/melee_ab.h>
#include <sysdolphin/baselib/random.h>
#include <stdio.h>
#ifdef __vita__
extern int setenv(const char* name, const char* value, int overwrite);
extern int unsetenv(const char* name);
#endif
#define AB_ARMS 32
#define AB_KEYS 64
volatile unsigned melee_ab_gen = 1;
static struct {
    int init, arms, stages;
    char text[1536];
    char* arm[AB_ARMS];
    int stage[32];
    int keys;
    char key[AB_KEYS][48];
    char orig[AB_KEYS][64];
    unsigned char had[AB_KEYS];
} ab;
static void ab_init(void)
{
    const char* e = getenv("MELEE_AB");
    const char* st = getenv("MELEE_AB_STAGES");
    char* p;
    int i;
    if (ab.init) {
        return;
    }
    ab.init = 1;
    if (e != NULL && *e != '\0') {
        snprintf(ab.text, sizeof ab.text, "%s", e);
    } else {
        /* one config.txt line per arm (its values are limited to 127 characters): MELEE_AB0, MELEE_AB1, ...; "-" = the defaults */
        size_t len = 0;
        for (i = 0; i < AB_ARMS; i++) {
            char name[16];
            const char* v;
            snprintf(name, sizeof name, "MELEE_AB%d", i);
            v = getenv(name);
            if (v == NULL || *v == '\0' || len + strlen(v) + 2 > sizeof ab.text) {
                break;
            }
            len += (size_t) snprintf(ab.text + len, sizeof ab.text - len, "%s%s", i > 0 ? "|" : "", strcmp(v, "-") == 0 ? "" : v);
        }
        if (i == 0) {
            return;
        }
    }
    for (p = ab.text; ab.arms < AB_ARMS;) {
        char* bar = strchr(p, '|');
        ab.arm[ab.arms++] = p;
        if (bar == NULL) {
            break;
        }
        *bar = '\0';
        p = bar + 1;
    }
    while (st != NULL && *st != '\0' && ab.stages < 32) {
        ab.stage[ab.stages++] = atoi(st);
        st = strchr(st, ',');
        if (st != NULL) {
            st++;
        }
    }
    /* every key any arm names, with the value it had at the start: an arm that does not name it gets that value back */
    for (i = 0; i < ab.arms; i++) {
        const char* q = ab.arm[i];
        while (*q != '\0') {
            const char* eq = strchr(q, '=');
            const char* end = strchr(q, ';');
            size_t n;
            int k;
            if (end == NULL) {
                end = q + strlen(q);
            }
            if (eq != NULL && eq < end && (n = (size_t) (eq - q)) > 0 && n < sizeof ab.key[0]) {
                for (k = 0; k < ab.keys; k++) {
                    if (strlen(ab.key[k]) == n && memcmp(ab.key[k], q, n) == 0) {
                        break;
                    }
                }
                if (k == ab.keys && k < AB_KEYS) {
                    const char* v;
                    memcpy(ab.key[k], q, n);
                    ab.key[k][n] = '\0';
                    v = getenv(ab.key[k]);
                    ab.had[k] = v != NULL;
                    snprintf(ab.orig[k], sizeof ab.orig[k], "%s", v != NULL ? v : "");
                    ab.keys++;
                }
            }
            q = *end != '\0' ? end + 1 : end;
        }
    }
}
/* returns the StKind to play, or -1 when no arms are set */
static int ab_match(int match, int total)
{
    const char* sd = getenv("MELEE_AB_SEED");
    u32 seed = sd != NULL && *sd != '\0' ? (u32) strtoul(sd, NULL, 0) : 0x5EED1234u;
    const char* q;
    int arm, stage, k;
    ab_init();
    if (ab.arms == 0) {
        return -1;
    }
    arm = match % ab.arms;
    stage = ab.stages > 0 ? ab.stage[match / ab.arms % ab.stages] : 2;
    for (k = 0; k < ab.keys; k++) {
        if (ab.had[k]) {
            setenv(ab.key[k], ab.orig[k], 1);
        } else {
            unsetenv(ab.key[k]);
        }
    }
    for (q = ab.arm[arm]; *q != '\0';) {
        const char* eq = strchr(q, '=');
        const char* end = strchr(q, ';');
        if (end == NULL) {
            end = q + strlen(q);
        }
        if (eq != NULL && eq < end && eq - q < 48 && end - eq < 64) {
            char name[48], value[64];
            memcpy(name, q, (size_t) (eq - q));
            name[eq - q] = '\0';
            memcpy(value, eq + 1, (size_t) (end - eq - 1));
            value[end - eq - 1] = '\0';
            setenv(name, value, 1);
        }
        q = *end != '\0' ? end + 1 : end;
    }
    melee_ab_gen++;
    *HSD_RandSeedPtr = seed;
    OSReport("[AB] match %d/%d arm %d stage %d seed 0x%08X: %s\n", match + 1, total, arm, stage, (unsigned) seed,
             ab.arm[arm][0] != '\0' ? ab.arm[arm] : "(defaults)");
    return stage;
}
static void onExitDebugVsLoop(GameModeState* state)
{
    int total = debugvs_loop_total();
    (void) state;
    if (total <= 0) {
        return;
    }
    debugvs_loop_done++;
    {
        uint32_t mobj = 0, pobj = 0;
        unsigned heap_used = 0, heap_free = 0, cdram_free = 0, ram_free = 0;
        uint32_t c3_ev = 0, c3_vf = 0, c3_sp = 0, c3_dr = 0;
#ifdef DEBUGVS_HAVE_MALLINFO
        struct mallinfo mi = mallinfo();
        heap_used = (unsigned) (mi.uordblks / 1024);
        heap_free = (unsigned) (mi.fordblks / 1024);
#endif
#ifdef __vita__
        if (melee_vita_gpu_mem_free != NULL) {
            cdram_free = (unsigned) (melee_vita_gpu_mem_free(0) / 1024);
            ram_free = (unsigned) (melee_vita_gpu_mem_free(1) / 1024);
        }
#endif
        if (core3_anim_get_stats != NULL) {
            core3_anim_get_stats(&c3_ev, &c3_vf, &c3_sp, &c3_dr, NULL);
        }
        hsd_native_get_live_counts(&mobj, &pobj);
        OSReport("[loop] match %d/%d done: native mobj=%u (pending %u) pobj=%u bake_slots=%u heap_used=%u KiB "
                 "heap_free=%u KiB vgl_cdram_free=%u KiB vgl_ram_free=%u KiB core3 max_ev=%u max_vf=%u spills=%u drops=%u\n",
                 debugvs_loop_done, total, (unsigned) mobj, (unsigned) HSD_MObjNativeGetPendingCount(), (unsigned) pobj,
                 (unsigned) grStaticBake_GetLiveSlotCount(), heap_used, heap_free, cdram_free, ram_free,
                 (unsigned) c3_ev, (unsigned) c3_vf, (unsigned) c3_sp, (unsigned) c3_dr);
    }
    if (debugvs_loop_done < total) {
        /* straight into the next match: the results screen would wait for a button */
        debugvs_loop_continuing = true;
        gm_SetNextGameModeStateId(state_debug_vs);
    } else {
        OSReport("[loop] all %d matches finished\n", total);
    }
}
#define DEBUG_VS_EXIT onExitDebugVsLoop
#else
#define DEBUG_VS_EXIT NULL
#endif

GameModeState gm_Mode_DebugVs_States[] = {
    {
        state_debug_vs,
        lbDvdPreload_2,
        0,
        onEnterDebugVs,
        DEBUG_VS_EXIT,
        {
            GS_VS,
            &gmVsMelee_StartData,
            &gmVsMelee_VsExitInfo,
        },
    },
    {
        state_debug_results,
        lbDvdPreload_2,
        0,
        onEnterResults,
        NULL,
        {
            GS_RESULTS,
            &gmVsMelee_ResultsEnterData,
            NULL,
        },
    },
    { GM_GAMEMODESTATE_TERMINATE },
};

#ifdef TARGET_PC
/* hdnet host harness (platforms/vita-hd/net/hdnet_game.c): weak so builds without the Vita/host netplay layer still link. */
extern int pc_net_test_players(void) __attribute__((weak));
extern void pc_net_test_begin(void) __attribute__((weak));
#endif

void onEnterDebugVs(GameModeState* state)
{
    StartMeleeData* start = gm_GetGameModeStateEnterData(state);
    ssize_t i;

    gm_SetupRulesDefaults(&start->rules);
    start->rules.stkind = St_Kind_Last;
    start->rules.item_freq = -1;
    start->rules.sd_penalty = -1;
    start->rules.match_kind = MatchKind_Time;

    for (i = 0; i < Gm_Player_NumMax; i++) {
        gm_SetupPlayerDefaults(&start->players[i]);
        start->players[i].stocks = 0;
        start->players[i].cpu_kind = 4;
    }

    start->players[0].ckind = CKind_Link;
    start->players[1].ckind = CKind_Mario;
    start->players[2].ckind = CKind_Link;
    start->players[3].ckind = CKind_Link;

    start->players[0].slot_type = Gm_PKind_Human;
    start->players[1].slot_type = Gm_PKind_Human;
    start->players[2].slot_type = Gm_PKind_NA;
    start->players[3].slot_type = Gm_PKind_NA;
#ifdef TARGET_PC
    /* MELEE_DEBUG_VS_STAGE=<StKind>: the debug match on one stage instead of
     * the last-used one, so the harness can reach a stage's mid-match loads
     * (3 is Pokemon Stadium, whose transformations load from disc). */
    if (getenv("MELEE_DEBUG_VS_STAGE") != NULL) {
        int st = atoi(getenv("MELEE_DEBUG_VS_STAGE"));
        if (st > St_Kind_Test && st <= St_Kind_Last) {
            start->rules.stkind = (StKind) st;
        }
    }
    if (getenv("MELEE_DEBUG_VS") != NULL && strcmp(getenv("MELEE_DEBUG_VS"), "cpu") == 0) {
        start->players[1].slot_type = Gm_PKind_Cpu;
    } else if (getenv("MELEE_DEBUG_VS") != NULL &&
               (strcmp(getenv("MELEE_DEBUG_VS"), "cpu4") == 0 ||
                strcmp(getenv("MELEE_DEBUG_VS"), "human4") == 0)) {
        /* Four fighters (CPUs for frame-time gates, or Humans for scripted all-character move tests). */
        bool const is_human4 = strcmp(getenv("MELEE_DEBUG_VS"), "human4") == 0;
        static const CharacterKind kinds[4] = {
            CKind_Link, CKind_Mario, CKind_Fox, CKind_Donkey,
        };
        const char* base_env = getenv("MELEE_DEBUG_VS_FIGHTER_BASE");
        char* end;
        long base = base_env ? strtol(base_env, &end, 10) : -1;
        bool selected = base_env && end != base_env && *end == '\0' &&
                        base >= 0 && base < CKind_Playable_Count;
        for (i = 0; i < 4; i++) {
            start->players[i].ckind = selected ?
                (CharacterKind) ((base + i) % CKind_Playable_Count) : kinds[i];
            start->players[i].slot_type = is_human4 ? Gm_PKind_Human : Gm_PKind_Cpu;
        }
        /* MELEE_DEBUG_VS_PLAYERS=<2..4>: fewer than four fighters (HUD layouts). */
        if (getenv("MELEE_DEBUG_VS_PLAYERS") != NULL) {
            int n = atoi(getenv("MELEE_DEBUG_VS_PLAYERS"));
            if (n >= 2 && n <= 4) {
                start->rules.x0_3 = n; /* the HUD layout is chosen by the player count (ifStatus_802F665C) */
            }
            for (i = (n >= 2 && n <= 4) ? n : 4; i < 4; i++) {
                start->players[i].slot_type = Gm_PKind_NA;
            }
        }
    }
    /* MELEE_DEBUG_VS_ITEMS=<0..4>: items on at that frequency (the debug match has them off), so the shader harvest (tools/shaderpack) meets
     * the item, metal / cloak / hit-flash and effect shaders. */
    if (getenv("MELEE_DEBUG_VS_ITEMS") != NULL) {
        int freq = atoi(getenv("MELEE_DEBUG_VS_ITEMS"));
        if (freq >= 0 && freq <= 4) {
            start->rules.item_freq = freq;
        }
    }
    /* MELEE_DEBUG_VS_STOCKS=<n>: a stock match instead of an untimed time
     * one, so a run can end on GAME! with stocks the replay (src/pc/slp.c)
     * must carry. */
    if (getenv("MELEE_DEBUG_VS_STOCKS") != NULL) {
        int stocks = atoi(getenv("MELEE_DEBUG_VS_STOCKS"));
        if (stocks > 0 && stocks < 100) {
            start->rules.match_kind = MatchKind_Stock;
            start->rules.is_stock = true;
            for (i = 0; i < Gm_Player_NumMax; i++) {
                start->players[i].stocks = stocks;
            }
        }
    }
    /* MELEE_DEBUG_VS_TIME=<seconds>: a timed match that ends by itself (the soak loop needs matches to finish). */
    if (getenv("MELEE_DEBUG_VS_TIME") != NULL) {
        int secs = atoi(getenv("MELEE_DEBUG_VS_TIME"));
        if (secs > 0 && secs < 3600) {
            start->rules.match_kind = MatchKind_Time;
            start->rules.timer_enabled = true;
            start->rules.timer_counts_up = false;
            start->rules.time_limit = (u32) secs;
        }
    }
#endif
#if defined(TARGET_PC) && !defined(MELEE_VITA_RELEASE)
    /* MELEE_DEBUG_VS_LOOP: rotate stages so the soak crosses stage loads (FoD, Stadium, Battlefield, FD, Yoshi's Story, Poke Floats).
     * A debug VS entered any other way than from the previous loop match is a fresh start: the count starts again. */
    if (!debugvs_loop_continuing) {
        debugvs_loop_done = 0;
    }
    debugvs_loop_continuing = false;
    if (debugvs_loop_total() > 0) {
        static const StKind rot[] = {
            St_Kind_Izumi, St_Kind_PStadium, St_Kind_Battle, St_Kind_Last, St_Kind_Story, St_Kind_Pura,
        };
        start->rules.stkind = rot[debugvs_loop_done % (int) (sizeof rot / sizeof rot[0])];
        {
            int ab_stage = ab_match(debugvs_loop_done, debugvs_loop_total());
            if (ab_stage >= 0) {
                start->rules.stkind = (StKind) ab_stage;
            }
        }
        /* MELEE_DEBUG_VS_ROTATE=1: the next four fighters in every loop match, so one start meets all of them */
        if (getenv("MELEE_DEBUG_VS_ROTATE") != NULL && atoi(getenv("MELEE_DEBUG_VS_ROTATE")) != 0) {
            for (i = 0; i < 4; i++) {
                start->players[i].ckind = (CharacterKind) ((debugvs_loop_done * 4 + (int) i) % CKind_Playable_Count);
            }
        }
        OSReport("[loop] match %d/%d starting on stage %u\n", debugvs_loop_done + 1, debugvs_loop_total(), (unsigned) start->rules.stkind);
    }
#endif

#ifdef TARGET_PC
    /* HDNET_TEST_PLAYERS=n: a netplay test match, n human ports (2-4), connect and agree the seed before the match is built. */
    if (pc_net_test_players != NULL && pc_net_test_players() > 0) {
        static const CharacterKind kinds[4] = { CKind_Fox, CKind_Mario, CKind_Link, CKind_Donkey };
        int n = pc_net_test_players();
        for (i = 0; i < 4; i++) {
            start->players[i].ckind = kinds[i];
            start->players[i].slot_type = i < n ? Gm_PKind_Human : Gm_PKind_NA;
            start->players[i].stocks = 4;
        }
        start->rules.match_kind = MatchKind_Stock;
        start->rules.is_stock = true;
        pc_net_test_begin();
    }
#endif

    start->players[0].rumble_enabled = false;
    start->players[1].rumble_enabled = false;
    start->players[2].rumble_enabled = false;
    start->players[3].rumble_enabled = false;

    gm_LoadAnnouncer();
}

void onEnterCss(GameModeState* state)
{
    gmVsMelee_EnterCss(state, gmVsMelee_GetVsData(), VS_MELEE);
}

void onExitCss(GameModeState* state)
{
    gmVsMelee_ExitCss(state, gmVsMelee_GetVsData());
}

void onEnterSss(GameModeState* state)
{
    gmVsMelee_EnterSss(state, gmVsMelee_GetVsData());
}

void onExitSss(GameModeState* state)
{
    gmVsMelee_ExitSss(state, gmVsMelee_GetVsData(), gmVsMode_State_Css);
}

void onEnterVs(GameModeState* state)
{
    gmVsMelee_EnterVs(state, gmVsMelee_GetVsData(), NULL, NULL);
}

void onExitVs(GameModeState* state)
{
    MatchExitInfo* mei;
    ssize_t i;

    gmVsMelee_ExitVs(state, gmVsMode_State_Results,
                     gmVsMode_State_SuddenDeath);
    mei = gm_GetGameModeStateExitData(state);
    for (i = 0; i < GM_MAX_PLAYERS; i++) {
        if (mei->match_end.player_standings[i].pkind != Gm_PKind_NA) {
            gm_80162A98(mei->match_end.player_standings[i].x20);
            gm_RecordSelfDestructs(
                mei->match_end.player_standings[i].self_destructs);
            gm_80162A4C(mei->match_end.player_standings[i].x44);
        }
    }
}

void onEnterSuddenDeath(GameModeState* state)
{
    gmVsMelee_EnterSuddenDeath(state, gmVsMelee_GetVsData(), NULL, NULL);
}

void onExitSuddenDeath(GameModeState* state)
{
    gmVsMelee_ExitSuddenDeath(state);
}

void onEnterResults(GameModeState* state)
{
    gmVsMelee_EnterResults(state);
}

void onExitResults(GameModeState* state)
{
    gmVsMelee_ExitResults(state, gmVsMelee_GetVsData(), gmVsMode_State_Css);
    if (!gm_WasMatchCanceled(gmVsMelee_ResultsEnterData.match_end.outcome)) {
        gm_801623A4(&gmVsMelee_ResultsEnterData.match_end);
    }
}
