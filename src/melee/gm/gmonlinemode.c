#include "gmonlinemode.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <melee/lb/forward.h>

#include "forward.h"
#include "gm_1601.h"
#include "gm_1A36.h"
#include "gm_1A3F.h"
#include "gm_unsplit.h"
#include "gmmain_lib.h"
#include "gmresult.h"
#include "gmscene.h"
#include "gmvsmelee.h"
#include "types.h"
#include <dolphin/pad.h>
#include <melee/if/if_2FD9.h>
#include <melee/lb/types.h>
#include <melee/mn/inlines.h>
#include <melee/mn/types.h>
#include <sysdolphin/baselib/controller.h>
#include <sysdolphin/baselib/random.h>
#ifdef TARGET_PC
#include "pc/net.h"
#include "pc/net_lan.h"
#include "pc/net_identity.h"
#include "pc/net_match.h"
#include "pc/net_rank_session.h"
extern const char* pc_get_net_target(void);
extern void pc_set_net_target(const char* code);
#include "pc/pc.h"
#include <melee/mn/mnonlinehub.h>
#include <melee/mn/mnvitaui.h>
#include <melee/mn/online_client.h>
#endif

/* GM_ONLINE: lobby -> CSS -> SSS -> VS -> (sudden death) -> results -> CSS,
 * the vanilla VS flow (gmvsmode.c) on a private VsModeData that both peers
 * reset identically on entering the lobby. The lobby is the Double Dash LAN
 * counter screen (docs/netcode-plan.md §8): pc_lan_* announces us, counts
 * peers, and the first Start elects the host; once pc_lan_state() reports
 * the match (2) both peers leave for the CSS on the same synced frame. From
 * there every scene runs on synced inputs: the local player is P1 when
 * hosting and P2 as guest, ports 3/4 report no controller, and the RULES
 * handshake (net.c) has made GameRules/GamePrefs/unlock/frozen-stadium
 * identical on both sides. B on the CSS goes back to the lobby. */

enum {
    state_lobby = 0,
    state_css = 1,
    state_sss = 2,
    state_vs = 3,
    state_sudden_death = 4,
    state_after = 5,   /* the hub-style "what next?" screen after an online match (REMATCH / SWITCH CHARACTER / NEW OPPONENT) */
    state_results = 6, /* last: gmVsMelee_ExitResults skips challengers */
};

static bool awaiting_rank_result;
static unsigned lobby_frame_n;
#ifdef TARGET_PC
/* The Vita HD netplay layer (platforms/vita-hd/net, hdnet_hub / hdsvc): weak, so a build without it (tests) still links and the hub's launches just fail. */
extern int hdnet_hub_launch(int what, const char* arg) __attribute__((weak));
extern void hdnet_hub_set_lan_mode(int mode) __attribute__((weak));
extern int hdnet_hub_state(void) __attribute__((weak));
extern int hdnet_hub_lan_open(void) __attribute__((weak));
extern int hdnet_hub_lan_host(int max_players) __attribute__((weak));
extern int hdnet_hub_lan_join_entry(int index) __attribute__((weak));
extern int hdnet_hub_lan_host_code(int max_players) __attribute__((weak));
extern const char* hdnet_hub_lan_code(void) __attribute__((weak));
extern int hdnet_hub_lan_entry_locked(int index) __attribute__((weak));
extern bool hdnet_hub_lan_code_wanted(void) __attribute__((weak));
extern int hdnet_hub_lan_join_code(const char* code) __attribute__((weak));
extern void hdnet_hub_lan_code_cancel(void) __attribute__((weak));
extern int hdnet_hub_lan_remove_player(int index) __attribute__((weak));
extern int hdnet_hub_lan_leave_room(void) __attribute__((weak));
extern int hdnet_hub_lan_begin_match(void) __attribute__((weak));
extern int hdnet_hub_lan_phase(void) __attribute__((weak));
extern int hdnet_hub_lan_mode(void) __attribute__((weak));
extern const char* hdnet_hub_local_ip(void) __attribute__((weak));
extern int hdnet_hub_lan_entry_info(int index, char* name_out, int name_cap, char* ip_out, int ip_cap, int* players, int* max_players) __attribute__((weak));
extern int hdnet_hub_room_player_info(int index, char* name_out, int name_cap, int* is_host, int* is_local, int* rtt_ms) __attribute__((weak));
extern bool hdnet_hub_closing(void) __attribute__((weak));
extern int hdnet_player_count(void) __attribute__((weak));
extern int hdnet_game_slot_present(int slot) __attribute__((weak));
extern void hdnet_game_report_match_end(const MatchEnd* vs_end, const MatchEnd* sd_end) __attribute__((weak));
extern const char* hdnet_end_text(void) __attribute__((weak));
extern int hdnet_end_reason(void) __attribute__((weak));
extern bool melee_vita_is_pstv(void) __attribute__((weak));
extern int hd_ime_available(void) __attribute__((weak));
extern int hd_ime_open(const char* title, const char* initial, int max_chars, int kind) __attribute__((weak));
extern int hd_ime_poll(char* out, int cap) __attribute__((weak));
extern void hd_ime_abort(void) __attribute__((weak));
extern void hdsvc_start_consume(void) __attribute__((weak));
extern void hdsvc_game_begin(void) __attribute__((weak));
extern void hdsvc_set_match_active(bool on) __attribute__((weak));
extern void hdnet_hub_end_game(void) __attribute__((weak));
extern u32 melee_disc_gameplay_mod_hash(void) __attribute__((weak));
#define HDNET_LINK_WIFI_ 1
#define HDNET_LINK_ADHOC_ 2
#define HDNET_HUB_FAILED_ 3
#define HDNET_LAN_IDLE_ 0
#define HDNET_LAN_LINKING_ 1
#define HDNET_LAN_BROWSE_ 2
#define HDNET_LAN_HOSTING_ 3
#define HDNET_LAN_JOINING_ 4
#define HDNET_LAN_IN_ROOM_ 5
#define HDNET_LAN_RUNNING_ 6
#define HDNET_LAN_FAILED_ 7
#define HDNET_LAN_CLOSING_ 8
#define HDNET_END_CANCELLED_ 7
/* A hub-launched online session (quick join, ranked, rooms): the LAN-style lobby shows its connection, then the CSS, the fights, the results and the hub's
 * "what next?" panel; leaving it leaves the service's room. hub_what = the HubLaunch value it started with. */
static bool hub_session;
static int hub_what;
static int launch_pending = -1;   /* a HubLaunch the hub asked for during its own frame: the hand-over happens after the frame */
static bool rematch_relaunch;     /* the next lobby entry keeps the transport (the results panel's rematch / switch character) */
static bool ranked_continue;      /* the next lobby entry is the hub's stage pick of a ranked set that goes on */
static bool lan_from_hub;         /* Nearby / Same Wi-Fi entered from the Online Hub: B returns to the hub */
static bool lan_exiting;          /* waiting for ad-hoc radio P_CLOSING teardown before leaving the lobby scene */
static int lan_cursor;            /* cursor in the LAN / Nearby Room Browser */
static bool lan_ip_entry;         /* Direct IP keypad sub-screen active (Same Wi-Fi) */
static bool lan_ip_ime_open;      /* system IME open for Direct IP entry */
static char lan_ip_buf[24];
static char lan_ip_err[ONLINE_LOBBY_MSG_LEN];
static int lan_ip_row;
static int lan_ip_col;
static char lan_code_buf[5];      /* the room code being typed */
static int lan_code_key;          /* the key under the cursor, 0..9 */
static int lan_player_cursor;     /* host: the player picked in the room list + 1, 0 none */
static bool lan_remove_ask;       /* host: "Remove NAME?" is up */
static unsigned lan_browse_empty_frames; /* B13: frames spent browsing an empty LAN/Nearby list */
static char hub_end_notice[ONLINE_LOBBY_MSG_LEN]; /* C52: preserved match-end reason shown before returning to Hub */
static char lan_end_notice[ONLINE_LOBBY_MSG_LEN]; /* C52: preserved match-end reason shown on LAN/Nearby lobby */
static int lan_end_notice_frames;
static bool online_rules_saved;   /* B3: local GameRules snapshot saved while networked CSS/VS runs */
static GameRules saved_game_rules;
typedef struct LatchedRoomRules {
    bool valid;
    bool is_teams;
    bool timed;
    bool items;
} LatchedRoomRules;
static LatchedRoomRules latched_room_rules;
static bool hubRanked(void) { return hub_session && hub_what == HUB_LAUNCH_RANKED; }
static bool hubRoomLatched(void) { return hub_session && hub_what == HUB_LAUNCH_ROOM && latched_room_rules.valid; }

static void latchRoomRules(int what)
{
    memset(&latched_room_rules, 0, sizeof(latched_room_rules));
    if (what == HUB_LAUNCH_ROOM) {
        const OcRoomView* rv = oc_room();
        if (rv != NULL && rv->state == OC_READY) {
            latched_room_rules.valid = true;
            latched_room_rules.is_teams = (rv->mode == OC_MODE_TEAMS || (rv->badges & OC_BADGE_TEAMS)) ? true : false;
            latched_room_rules.timed = ((rv->badges & OC_BADGE_TIMED) && !(rv->badges & OC_BADGE_STOCKS)) ? true : false;
            latched_room_rules.items = (rv->badges & OC_BADGE_ITEMS) ? true : false;
        }
    }
}

static void onlineRulesApplyRam(void)
{
    GameRules* gr = gmMainLib_GetGameRules();
    bool timed = hubRoomLatched() && latched_room_rules.timed;
    if (!online_rules_saved) {
        saved_game_rules = *gr;
        online_rules_saved = true;
    }
    /* B3: align RAM GameRules across all consoles so CSS top bar, handicap sliders, and SSS stage_sel match. */
    gr->mode = timed ? 0 : 1;
    gr->time_limit = timed ? 3 : 8;
    gr->stock_count = 4;
    gr->stock_time_limit = 8;
    gr->handicap = 0;
    gr->damage_ratio = 10;
    gr->stage_sel = 0;
    gr->friendly_fire = 1;
    gr->pause = 0;
    gr->score_display = 0;
}

static void onlineRulesRestoreRam(void)
{
    if (online_rules_saved) {
        *gmMainLib_GetGameRules() = saved_game_rules;
        online_rules_saved = false;
    }
}
#endif
static void onEnterLobby(GameModeState*);
static void onEnterCss(GameModeState*);
static void onExitCss(GameModeState*);
static void onEnterSss(GameModeState*);
static void onExitSss(GameModeState*);
static void onEnterVs(GameModeState*);
static void onExitVs(GameModeState*);
static void onEnterSuddenDeath(GameModeState*);
static void onExitSuddenDeath(GameModeState*);
static void onEnterAfter(GameModeState*);
static void onExitAfter(GameModeState*);
static void onEnterResults(GameModeState*);
static void onExitResults(GameModeState*);

GameModeState gm_Mode_Online_States[] = {
    {
        state_lobby,
        lbDvdPreload_3,
        0,
        onEnterLobby,
        NULL,
        {
            GS_ONLINE_LOBBY,
            NULL,
            NULL,
        },
    },
    {
        state_css,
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
        state_sss,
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
        state_vs,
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
        state_sudden_death,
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
        state_after,
        lbDvdPreload_3,
        0,
        onEnterAfter,
        onExitAfter,
        {
            GS_ONLINE_LOBBY,
            NULL,
            NULL,
        },
    },
    {
        state_results,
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
    { GM_GAMEMODESTATE_TERMINATE },
};

static OnlineKind online_kind;
static bool after_scene; /* the lobby scene is showing the after-match screen */
static VsModeData online_vs;

void gmOnline_SetKind(OnlineKind kind)
{
    online_kind = kind;
}

OnlineKind gmOnline_GetKind(void)
{
    return online_kind;
}

void onEnterLobby(UNUSED GameModeState* state)
{
#ifdef TARGET_PC
    onlineRulesRestoreRam();
    {
        /* C52: capture hdnet_end_text() before pc_lan_stop() / hdnet_hub_stop() wipes the session. */
        const char* end_txt = hdnet_end_text != NULL ? hdnet_end_text() : "";
        int end_r = hdnet_end_reason != NULL ? hdnet_end_reason() : 0;
        bool unexpected = end_r != 0 && end_r != HDNET_END_CANCELLED_ && end_txt != NULL && end_txt[0] != '\0';

        if (hub_session && rematch_relaunch) {
            /* the next game of the same room: the transport was relaunched by the results panel (paths kept), the lobby only shows it connecting */
            rematch_relaunch = false;
            hub_end_notice[0] = '\0';
        } else if (hub_session) {
            /* Back from a hub-launched match (B on the CSS, NEW OPPONENT, the other player gone, the end of a ranked set): the lockstep session ends
             * (the service's room is NOT left by that), the room is left unless a ranked set goes on, and the hub opens again. */
            bool cont = ranked_continue;
            pc_lan_stop();
            if (!cont) {
                oc_room_leave();
                oc_queue_cancel();
            }
            mnOnlineHub_ResumeSet(cont);
            ranked_continue = false;
            hub_session = false;
            memset(&latched_room_rules, 0, sizeof(latched_room_rules));
            if (unexpected && !cont) {
                snprintf(hub_end_notice, sizeof hub_end_notice, "%s", end_txt);
                online_kind = ONLINE_KIND_LAN; /* show match-end reason on the lobby screen before entering the hub */
                pc_log_line("online: match ended (%d): %s", end_r, hub_end_notice);
            } else {
                hub_end_notice[0] = '\0';
                online_kind = ONLINE_KIND_HUB;
                pc_log_line("online: back to the hub");
            }
        } else if (unexpected) {
            snprintf(lan_end_notice, sizeof lan_end_notice, "%s", end_txt);
            lan_end_notice_frames = 300;
            pc_log_line("online: local match ended (%d): %s", end_r, lan_end_notice);
        }
    }
    if (!(hub_session && online_kind == ONLINE_KIND_LAN)) {
    /* Terminal sets leave Results deterministically. Keep transport alive
     * here while both peers finish signing and durable saving. */
    awaiting_rank_result = online_kind == ONLINE_KIND_RANKED &&
        (pc_rank_session_set_complete() ||
         pc_rank_session_state(NULL) == PC_RANK_SESSION_FAILED);
    if (!awaiting_rank_result) {
        pc_net_match_stop();
        pc_net_disconnect();
    }
    pc_lan_stop();
    }
#endif
    /* Same CSS start state on both peers: two human doors, nothing picked. */
    gm_InitVsMode(&online_vs);
    online_vs.start.players[0].slot_type = Gm_PKind_Human;
    online_vs.start.players[1].slot_type = Gm_PKind_Human;
    for (int i = 2; i < GM_MAX_PLAYERS; ++i)
        online_vs.start.players[i].slot_type = Gm_PKind_NA;
    for (int i = 0; i < GM_MAX_PLAYERS; ++i)
        online_vs.start.players[i].nametag = 0x78;
}

/* B9: safety-net unload callback for GM_ONLINE in case the mode is ever exited unexpectedly. */
void gm_Mode_Online_OnUnload(void)
{
#ifdef TARGET_PC
    onlineRulesRestoreRam();
    if (hd_ime_abort != NULL) hd_ime_abort();
    lan_ip_ime_open = false;
    if (hub_session) {
        pc_lan_stop();
        oc_room_leave();
        oc_queue_cancel();
        mnOnlineHub_ResumeSet(false);
        ranked_continue = false;
        rematch_relaunch = false;
        hub_session = false;
    }
    memset(&latched_room_rules, 0, sizeof(latched_room_rules));
    pc_net_match_stop();
    pc_net_disconnect();
    pc_lan_stop();
    after_scene = false;
    launch_pending = -1;
    lan_exiting = false;
    lan_from_hub = false;
    hub_end_notice[0] = '\0';
    lan_end_notice[0] = '\0';
    lan_end_notice_frames = 0;
#endif
}

#ifdef TARGET_PC
static bool rankedMode(void) { return online_kind == ONLINE_KIND_RANKED; }

/* A hub ranked game (best of 3 through the service): the set's rules, 4 stocks and 8 minutes, the stage the strike / pick decided, no items, no pausing. */
static void hubRankedRules(StartMeleeData* start)
{
    start->rules.match_kind = MatchKind_Stock;
    start->rules.is_stock = true;
    start->rules.is_teams = false;
    start->rules.timer_enabled = true;
    start->rules.timer_counts_up = false;
    start->rules.time_limit = 8 * 60;
    start->rules.friendly_fire = false;
    start->rules.sd_penalty = -1;
    start->rules.disable_pausing = true;
    start->rules.x3_0 = 0;
    start->rules.item_freq = -1;
    start->rules.x20 = 0;
    start->rules.x30 = 1.0f;
    start->rules.game_speed = 1.0f;
    if (oc_set()->stage >= 0) start->rules.stkind = (StKind) oc_set()->stage;
}

/* B3: deterministic synced match rules for EVERY networked mode (Ranked, Quick Join, Rooms, LAN, Nearby)
 * and Sudden Death so consoles with differing local VS rules / item prefs NEVER desync. */
static void onlineSyncRules(StartMeleeData* start, UNUSED StartMeleeData* previous)
{
    if (hubRanked()) { hubRankedRules(start); return; }
    if (rankedMode() && pc_rank_session_active()) {
        start->rules.match_kind = MatchKind_Stock;
        start->rules.is_stock = true;
        start->rules.is_teams = false;
        start->rules.timer_enabled = true;
        start->rules.timer_counts_up = false;
        start->rules.time_limit = pc_rank_session_seconds();
        start->rules.friendly_fire = false;
        start->rules.sd_penalty = -1;
        start->rules.disable_pausing = true;
        start->rules.x3_0 = 0;
        start->rules.item_freq = -1;
        start->rules.x20 = 0;
        start->rules.x30 = 1.0f;
        start->rules.game_speed = 1.0f;
        start->rules.stkind = pc_rank_session_stage();
        return;
    }
    if (!pc_net_active()) return;
    if (hubRoomLatched()) {
        bool timed = latched_room_rules.timed;
        bool items = latched_room_rules.items;
        start->rules.match_kind = timed ? MatchKind_Time : MatchKind_Stock;
        start->rules.is_stock = !timed;
        start->rules.timer_enabled = true;
        start->rules.timer_counts_up = false;
        start->rules.time_limit = timed ? (3 * 60) : (8 * 60);
        start->rules.item_freq = items ? 2 : -1;
        start->rules.x20 = items ? ~(u64) 0 : 0;
    } else {
        /* Quick Join, FFA, LAN (Same Wi-Fi), and Nearby: fixed 4-stock, 8-min, no-items tournament rules. */
        start->rules.match_kind = MatchKind_Stock;
        start->rules.is_stock = true;
        start->rules.timer_enabled = true;
        start->rules.timer_counts_up = false;
        start->rules.time_limit = 8 * 60;
        start->rules.item_freq = -1;
        start->rules.x20 = 0;
    }
    start->rules.friendly_fire = start->rules.is_teams ? true : false;
    start->rules.sd_penalty = -1;
    start->rules.disable_pausing = true;
    start->rules.x3_0 = 0;
    start->rules.x30 = 1.0f;
    start->rules.game_speed = 1.0f;
}

static void onlineSyncPlayer(PlayerInitData* start, PlayerInitData* previous)
{
    if (hubRanked()) {
        start->stocks = 4;
        start->handicap = 5;
        start->attack_ratio = start->defense_ratio = start->model_scale = 1.0f;
        start->damage = start->damage1 = 0;
        start->vs_metal = start->vs_invisible = false;
        start->nametag = 0x78;
        return;
    }
    if (rankedMode() && pc_rank_session_active()) {
        start->stocks = pc_rank_session_stocks();
        start->handicap = 5;
        start->attack_ratio = start->defense_ratio = start->model_scale = 1.0f;
        start->damage = start->damage1 = 0;
        start->vs_metal = start->vs_invisible = false;
        start->nametag = 0x78;
        if (previous == &online_vs.start.players[0] || previous == &online_vs.start.players[1])
            start->slot_type = Gm_PKind_Human;
        else
            start->slot_type = Gm_PKind_NA;
        return;
    }
    if (!pc_net_active()) return;
    start->stocks = 4;
    start->handicap = 5;
    start->attack_ratio = start->defense_ratio = start->model_scale = 1.0f;
    start->damage = start->damage1 = 0;
    start->vs_metal = start->vs_invisible = false;
    start->nametag = 0x78;
}
#endif

void onEnterCss(GameModeState* state)
{
#ifdef TARGET_PC
    onlineRulesApplyRam();
    if (hubRoomLatched()) {
        online_vs.start.rules.is_teams = latched_room_rules.is_teams;
    }
    /* D31: open CSS seat i based on whether slot i is actually present (handles gaps when a middle LAN player leaves). */
    if (hdnet_game_slot_present != NULL && !rankedMode()) {
        int present_n = 0;
        for (int i = 0; i < 4; ++i) {
            if (hdnet_game_slot_present(i)) present_n++;
        }
        if (present_n >= 2) {
            for (int i = 0; i < GM_MAX_PLAYERS; ++i)
                online_vs.start.players[i].slot_type = (i < 4 && hdnet_game_slot_present(i)) ? Gm_PKind_Human : Gm_PKind_NA;
        }
    } else if (hdnet_player_count != NULL && !rankedMode()) {
        int np = hdnet_player_count();
        if (np >= 2 && np <= GM_MAX_PLAYERS) {
            for (int i = 0; i < GM_MAX_PLAYERS; ++i)
                online_vs.start.players[i].slot_type = i < np ? Gm_PKind_Human : Gm_PKind_NA;
        }
    }
    /* B26: force nametag 0x78 (none) for all seats so per-save tag lists never split networked consoles. */
    for (int i = 0; i < GM_MAX_PLAYERS; ++i)
        online_vs.start.players[i].nametag = 0x78;
    pc_log_line("online: enter CSS at frame %d", pc_net_frame());
#endif
    gmVsMelee_EnterCss(state, &online_vs, VS_MELEE);
}

void onExitCss(GameModeState* state)
{
#ifdef TARGET_PC
    if (pc_net_peer_status() != PC_NET_PEER_OK) {
        gm_SetNextGameModeStateId(state_lobby);
        return;
    }
#endif
    CSSData* css = gm_GetGameModeStateExitData(state);
    if (css->pending_scene_change == CSSPendingSceneChange_2) {
        gm_SetNextGameModeStateId(state_lobby);
        return;
    }
#ifdef TARGET_PC
    if (rankedMode() && !pc_rank_session_active()) {
        gm_SetNextGameModeStateId(state_lobby);
        return;
    }
#endif
    gmVsMelee_ExitCss(state, &online_vs);
}

void onEnterSss(GameModeState* state)
{
#ifdef TARGET_PC
    pc_log_line("online: enter SSS at frame %d", pc_net_frame());
#endif
    gmVsMelee_EnterSss(state, &online_vs);
#ifdef TARGET_PC
    if (hubRanked() && oc_set()->stage >= 0) {
        SSSData* sss = gm_GetGameModeStateEnterData(state);
        sss->force_stage_id = oc_set()->stage;   /* chosen by the set's strike / pick */
        sss->no_lras = true;
    } else if (rankedMode() && pc_rank_session_active()) {
        SSSData* sss = gm_GetGameModeStateEnterData(state);
        pc_rank_session_stage_begin();
        sss->force_stage_id = pc_rank_session_stage() ? (int) pc_rank_session_stage() : -1;
        sss->no_lras = true;
    }
#endif
}

void onExitSss(GameModeState* state)
{
#ifdef TARGET_PC
    if (pc_net_peer_status() != PC_NET_PEER_OK) {
        gm_SetNextGameModeStateId(state_lobby);
        return;
    }
#endif
    gmVsMelee_ExitSss(state, &online_vs, state_css);
#ifdef TARGET_PC
    if (rankedMode() && !((SSSData*) gm_GetGameModeStateExitData(state))->start_game) {
        pc_rank_session_abort("ranked stage selection cancelled");
        gm_SetNextGameModeStateId(state_lobby);
    }
#endif
}

void onEnterVs(GameModeState* state)
{
#ifdef TARGET_PC
    /* Exclude any human slot that dropped during Stage Select (3-4P rooms) so they are
     * never spawned idle into the match. Only prune when the surviving roster remains
     * legal (>= 2 active fighters, and >= 2 distinct teams in Team Battle). */
    if (hdnet_game_slot_present != NULL && !rankedMode()) {
        int active_fighters = 0;
        u8 team_mask = 0;
        int distinct_teams = 0;
        for (int i = 0; i < 4; ++i) {
            u8 kind = online_vs.start.players[i].slot_type;
            if (kind == Gm_PKind_Human && !hdnet_game_slot_present(i)) {
                kind = Gm_PKind_NA;
            }
            if (kind != Gm_PKind_NA) {
                active_fighters++;
                u8 t = online_vs.start.players[i].team;
                if (t < 8 && (team_mask & (1u << t)) == 0) {
                    team_mask |= (u8) (1u << t);
                    distinct_teams++;
                }
            }
        }
        if (active_fighters >= 2 &&
            (!online_vs.start.rules.is_teams || distinct_teams >= 2)) {
            for (int i = 0; i < 4; ++i) {
                if (online_vs.start.players[i].slot_type == Gm_PKind_Human &&
                    !hdnet_game_slot_present(i)) {
                    online_vs.start.players[i].slot_type = Gm_PKind_NA;
                }
            }
        }
    }
    pc_log_line("online: enter VS at frame %d", pc_net_frame());
#endif
#ifdef TARGET_PC
    gmVsMelee_EnterVs(state, &online_vs, onlineSyncRules, onlineSyncPlayer);
#else
    gmVsMelee_EnterVs(state, &online_vs, NULL, NULL);
#endif
}

void onExitVs(GameModeState* state)
{
#ifdef TARGET_PC
    if (pc_net_peer_status() != PC_NET_PEER_OK) {
        if (rankedMode()) {
            pc_rank_session_abort("peer disconnected");
        }
        gm_SetNextGameModeStateId(state_lobby);
        return;
    }
#endif
    MatchExitInfo* mei;
    ssize_t i;

    gmVsMelee_ExitVs(state, state_results, state_sudden_death);
    mei = gm_GetGameModeStateExitData(state);
#ifdef TARGET_PC
    if (rankedMode()) {
        MatchEnd* end = &mei->match_end;
        if (gm_WasMatchCanceled(end->outcome) || end->is_teams ||
            end->player_standings[0].pkind != Gm_PKind_Human ||
            end->player_standings[1].pkind != Gm_PKind_Human) {
            pc_rank_session_abort("ranked game cancelled or invalid");
        } else {
            unsigned winner = end->n_winners == 1 ? end->winners[0] : PC_RANK_TIE;
            int a = end->player_standings[0].stocks;
            int b = end->player_standings[1].stocks;
            pc_rank_session_game(winner, a < 0 ? 0 : a, b < 0 ? 0 : b,
                                 gmVsMelee_StartData.rules.stkind, end->frame_count);
        }
        /* Ties return through CSS to a fresh one-stock, three-minute game;
         * vanilla sudden death would begin at 300 percent. */
        gm_SetNextGameModeStateId(state_results);
    }
    /* B10: report now ONLY when VS decided the winner; if tied and entering Sudden Death, wait for onExitSuddenDeath! */
    if (hdnet_game_report_match_end != NULL && (rankedMode() || !gm_MatchHasMultipleWinners(&mei->match_end))) {
        hdnet_game_report_match_end(&mei->match_end, NULL);
    }
#endif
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
#ifdef TARGET_PC
    gmVsMelee_EnterSuddenDeath(state, &online_vs, onlineSyncRules, onlineSyncPlayer);
#else
    gmVsMelee_EnterSuddenDeath(state, &online_vs, NULL, NULL);
#endif
}

void onExitSuddenDeath(GameModeState* state)
{
#ifdef TARGET_PC
    if (pc_net_peer_status() != PC_NET_PEER_OK) {
        gm_SetNextGameModeStateId(state_lobby);
        return;
    }
#endif
    gmVsMelee_ExitSuddenDeath(state);
#ifdef TARGET_PC
    if (hdnet_game_report_match_end != NULL) {
        MatchExitInfo* sd_mei = gm_GetGameModeStateExitData(state);
        hdnet_game_report_match_end(&gmVsMelee_VsExitInfo.match_end, &sd_mei->match_end);
    }
#endif
}

void onEnterResults(GameModeState* state)
{
#ifdef TARGET_PC
    pc_log_line("online: enter RESULTS at frame %d", pc_net_frame());
#endif
    gmVsMelee_EnterResults(state);
}

void onExitResults(GameModeState* state)
{
#ifdef TARGET_PC
    if (pc_net_peer_status() != PC_NET_PEER_OK) {
        gm_SetNextGameModeStateId(state_lobby);
        return;
    }
#endif
    gmVsMelee_ExitResults(state, &online_vs, state_css);
#ifdef TARGET_PC
    if (hubRanked()) {
        /* a ranked set: every game ends at the hub's stage pick (or the set's end); the next game is launched from there */
        if (!gm_WasMatchCanceled(gmVsMelee_ResultsEnterData.match_end.outcome)) ranked_continue = true;
        gm_SetNextGameModeStateId(state_lobby);
        return;
    }
    if (rankedMode()) {
        /* The results exit is driven by synchronized pads. Reliable-message
         * arrival and disk speed must never choose different next scenes.
         * Both peers leave a terminal set for the lobby; that scene keeps
         * the connection alive until signing/saving finishes. */
        if (pc_rank_session_set_complete() ||
            gm_WasMatchCanceled(gmVsMelee_ResultsEnterData.match_end.outcome))
            gm_SetNextGameModeStateId(state_lobby);
    }
#endif
    if (!gm_WasMatchCanceled(gmVsMelee_ResultsEnterData.match_end.outcome)) {
        gm_801623A4(&gmVsMelee_ResultsEnterData.match_end);
    }
#ifdef TARGET_PC
    /* An online match with a known opponent (hub matchmaking, rooms, calls): ask what next before the CSS. Ranked sets flow
     * game to game without it; LAN keeps the vanilla results -> CSS. */
    if (!rankedMode() && hub_session && oc_after()->opponent[0] &&
        !gm_WasMatchCanceled(gmVsMelee_ResultsEnterData.match_end.outcome))
        gm_SetNextGameModeStateId(state_after);
#endif
}

void onEnterAfter(UNUSED GameModeState* state)
{
    after_scene = true;
#ifdef TARGET_PC
    if (hdnet_hub_end_game != NULL) hdnet_hub_end_game();
    else if (hdsvc_set_match_active != NULL) hdsvc_set_match_active(false);
#endif
}

void onExitAfter(UNUSED GameModeState* state)
{
    after_scene = false;
}

/* ---- lobby scene ------------------------------------------------------- */
#ifdef TARGET_PC
static char profile_message[ONLINE_LOBBY_MSG_LEN];
static void profileRefresh(void) {
    const char* code = pc_net_match_local_code();
    if (!code || !*code) {
        snprintf(profile_message, sizeof profile_message, "Identity unavailable. Check your profile files.");
        return;
    }
    PcNetRankStoreResult result;
    PcNetRankStore* store = pc_rank_store_open(pc_net_match_profile_directory(),
        pc_net_match_identity()->public_key, &result);
    PcNetRating rating;
    unsigned count = 0;
    if (store && pc_rank_store_current(store, &rating, NULL, &count)) {
        double score = pc_rank_display(&rating);
        const char* tier = count < 5 ? "Placement" : score < 1050 ? "Bronze" :
            score < 1200 ? "Silver" : score < 1350 ? "Gold" : score < 1500 ? "Platinum" :
            score < 1650 ? "Diamond" : "Master";
        snprintf(profile_message, sizeof profile_message, "%s %.0f - %u sets. Community rating, unverified. %s: back", tier, score, count, melee_vita_ui_action_str(VUI_ACT_B));
    } else snprintf(profile_message, sizeof profile_message, "Rating history unavailable or damaged. %s: back", melee_vita_ui_action_str(VUI_ACT_B));
    pc_rank_store_close(store);
}
static bool internetLobby(void) {
    return online_kind != ONLINE_KIND_LAN && online_kind != ONLINE_KIND_PROFILE &&
           !(online_kind == ONLINE_KIND_DIRECT && getenv("MELEE_LAN_DIRECT"));
}

/* Direct Connect. From the online-UX research (2026-09): the code is
 * your identity but you should rarely have to type it. So the first screen
 * is a hub -- a code found on the clipboard, everyone you have played,
 * "enter a code", "wait for a friend" -- and typing, when it is needed, is
 * eight characters on a keyboard grid rather than seventeen slots on a
 * wheel. Only the part after the '#' is typed: it is derived from the
 * friend's key and is all that identifies them (net_match.c pairing_topic),
 * so the name can be wrong or missing and the call still connects. Both
 * players may dial each other; they meet on a topic both compute.
 *
 * States: HUB -> KEYS -> (call) ; HUB -> (call or wait). The call itself is
 * the internet lobby below, with a progress line and a clock. */
#define DIRECT_SUFFIX 8
enum { DIRECT_OFF, DIRECT_HUB, DIRECT_KEYS };
enum { ROW_PASTE, ROW_CONTACT, ROW_TYPE, ROW_WAIT };
static const char direct_keys[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
static int direct_screen;
static int direct_cursor;       /* hub row */
static int direct_key;          /* keyboard cell */
static char direct_suffix[DIRECT_SUFFIX + 1];
static char direct_error[ONLINE_LOBBY_MSG_LEN];
static char direct_clip[18];    /* a code seen on the clipboard, or "" */
static PcNetContact direct_contacts[ONLINE_LOBBY_MENU_ROWS];
static int direct_contact_n;
static int direct_row_kind[ONLINE_LOBBY_MENU_ROWS];
static int direct_row_arg[ONLINE_LOBBY_MENU_ROWS];
static int direct_rows;
static char direct_calling[18]; /* who the current call is to, "" hosting */
static bool direct_copied;

static void directHubBuild(void)
{
    direct_rows = 0;
    if (pc_net_match_clipboard_code(direct_clip)) {
        direct_row_kind[direct_rows++] = ROW_PASTE;
    } else {
        direct_clip[0] = '\0';
    }
    direct_contact_n = pc_net_match_contacts(direct_contacts, ONLINE_LOBBY_MENU_ROWS - 3);
    for (int i = 0; i < direct_contact_n; i++) {
        direct_row_kind[direct_rows] = ROW_CONTACT;
        direct_row_arg[direct_rows++] = i;
    }
    direct_row_kind[direct_rows++] = ROW_TYPE;
    direct_row_kind[direct_rows++] = ROW_WAIT;
    if (direct_cursor >= direct_rows) {
        direct_cursor = 0;
    }
}

static void directEntryBegin(void)
{
    direct_screen = DIRECT_HUB;
    direct_cursor = 0;
    direct_error[0] = '\0';
    direct_copied = false;
    directHubBuild();
    pc_log_line("lobby: direct connect hub, %d recent, clipboard %s", direct_contact_n,
                direct_clip[0] ? direct_clip : "-");
}

static void directCall(const char* code)
{
    snprintf(direct_calling, sizeof direct_calling, "%s", code ? code : "");
    direct_screen = DIRECT_OFF;
    if (code != NULL) {
        pc_set_net_target(code);
    }
    pc_log_line("lobby: direct connect %s '%s'", code ? "calling" : "waiting as",
                code ? code : pc_net_match_local_code());
    pc_net_match_start(PC_MATCH_DIRECT, code);
}

/* "RYAN#K3XQ2M7A" -> "RYAN #K3X-Q2M-7A": the suffix in groups of three is
 * how a person reads a code aloud and checks it against a friend's. */
static void directShow(char* out, size_t n, const char* code)
{
    const char* hash = strchr(code, '#');
    if (hash == NULL || strlen(hash + 1) != DIRECT_SUFFIX) {
        snprintf(out, n, "%s", code);
        return;
    }
    const char* s = hash + 1;
    snprintf(out, n, "%.*s#%.3s-%.3s-%.2s", (int) (hash - code), code, s, s + 3, s + 6);
}

static void directAgo(char* out, size_t n, int64_t when)
{
    int64_t d = (int64_t) time(NULL) - when;
    if (d < 3600) {
        snprintf(out, n, "%dm ago", (int) (d / 60));
    } else if (d < 86400) {
        snprintf(out, n, "%dh ago", (int) (d / 3600));
    } else {
        snprintf(out, n, "%dd ago", (int) (d / 86400));
    }
}

/* One frame of the hub or the keyboard; true while it owns the screen. */
static bool directEntryFrame(OnlineLobbyView* view, u64 input)
{
    u64 repeat = gm_801A36C0(PAD_MAX_CONTROLLERS);
    char buf[ONLINE_LOBBY_MSG_LEN], shown[40];

    directShow(shown, sizeof shown, pc_net_match_local_code());
    snprintf(view->subtitle, sizeof view->subtitle, "YOU %s", shown);
    view->phase = LOBBY_PHASE_FOUND;

    if (direct_screen == DIRECT_HUB) {
        /* The clipboard is read again as the player moves, so a code copied
         * from a chat while the hub is open shows up without leaving it. */
        if ((lobby_frame_n++ % 30) == 0) {
            int was = direct_rows;
            directHubBuild();
            if (direct_rows != was) {
                direct_cursor = 0;
            }
        }
        if (repeat & PAD_ANY_UP) {
            direct_cursor = (direct_cursor + direct_rows - 1) % direct_rows;
            sfxMove();
        } else if (repeat & PAD_ANY_DOWN) {
            direct_cursor = (direct_cursor + 1) % direct_rows;
            sfxMove();
        }
        view->screen = LOBBY_SCREEN_MENU;
        view->menu_count = direct_rows;
        view->cursor = direct_cursor;
        for (int i = 0; i < direct_rows; i++) {
            switch (direct_row_kind[i]) {
            case ROW_PASTE:
                directShow(shown, sizeof shown, direct_clip);
                snprintf(view->menu[i], sizeof view->menu[i], "Call %s  from clipboard", shown);
                break;
            case ROW_CONTACT: {
                const PcNetContact* c = &direct_contacts[direct_row_arg[i]];
                char ago[16];
                directShow(shown, sizeof shown, c->code);
                directAgo(ago, sizeof ago, c->last_played);
                snprintf(view->menu[i], sizeof view->menu[i], "%-22s played %s", shown, ago);
                break;
            }
            case ROW_TYPE:
                snprintf(view->menu[i], sizeof view->menu[i], "Enter a friend's code");
                break;
            default:
                snprintf(view->menu[i], sizeof view->menu[i], "Wait for a friend to call me");
                break;
            }
        }
        snprintf(view->message, sizeof view->message, "%s",
                 direct_error[0] ? direct_error :
                 direct_copied ? "Your code is copied - send it to a friend" :
                 "Pick who to play. Both of you can call each other.");
        view->hint = "{A}: select   {Y}: copy my code   {B}: back";
        if (input & HSD_PAD_Y) {
            direct_copied = pc_net_match_copy_code();
            sfxForward();
        }
        if (input & (HSD_PAD_A | HSD_PAD_START)) {
            sfxForward();
            switch (direct_row_kind[direct_cursor]) {
            case ROW_PASTE:
                directCall(direct_clip);
                break;
            case ROW_CONTACT:
                directCall(direct_contacts[direct_row_arg[direct_cursor]].code);
                break;
            case ROW_TYPE:
                direct_screen = DIRECT_KEYS;
                direct_suffix[0] = '\0';
                direct_key = 0;
                direct_error[0] = '\0';
                break;
            default:
                directCall(NULL);
                break;
            }
        }
        return direct_screen != DIRECT_OFF;
    }

    /* KEYS: eight characters, A-Z and 2-7 (the code alphabet has no 0, 1,
     * 8 or 9, so there is nothing to mistype them as). The grid wraps, so
     * any key is at most six moves away. */
    int len = (int) strlen(direct_suffix);
    if (repeat & PAD_ANY_LEFT) {
        direct_key = direct_key / ONLINE_LOBBY_KEY_COLS * ONLINE_LOBBY_KEY_COLS +
                     (direct_key + ONLINE_LOBBY_KEY_COLS - 1) % ONLINE_LOBBY_KEY_COLS;
        sfxMove();
    } else if (repeat & PAD_ANY_RIGHT) {
        direct_key = direct_key / ONLINE_LOBBY_KEY_COLS * ONLINE_LOBBY_KEY_COLS +
                     (direct_key + 1) % ONLINE_LOBBY_KEY_COLS;
        sfxMove();
    } else if (repeat & PAD_ANY_UP) {
        direct_key = (direct_key + (int) sizeof direct_keys - 1 - ONLINE_LOBBY_KEY_COLS) %
                     ((int) sizeof direct_keys - 1);
        sfxMove();
    } else if (repeat & PAD_ANY_DOWN) {
        direct_key = (direct_key + ONLINE_LOBBY_KEY_COLS) % ((int) sizeof direct_keys - 1);
        sfxMove();
    }
    if ((input & HSD_PAD_A) && len < DIRECT_SUFFIX) {
        direct_suffix[len++] = direct_keys[direct_key];
        direct_suffix[len] = '\0';
        direct_error[0] = '\0';
        sfxForward();
    } else if (input & HSD_PAD_B) {
        if (len > 0) {
            direct_suffix[--len] = '\0';
            sfxBack();
        } else {
            direct_screen = DIRECT_HUB; /* B on an empty code goes back a step */
            sfxBack();
            return true;
        }
    } else if (input & HSD_PAD_START) {
        if (len == DIRECT_SUFFIX) {
            char code[18];
            snprintf(code, sizeof code, "#%s", direct_suffix);
            sfxForward();
            directCall(code);
            return false;
        }
        snprintf(direct_error, sizeof direct_error, "A code has 8 characters after the #");
        sfxBack();
    }
    view->screen = LOBBY_SCREEN_KEYS;
    view->keys = direct_keys;
    view->key_cursor = direct_key;
    view->menu_count = 1;
    {
        char slots[DIRECT_SUFFIX + 1];
        for (int i = 0; i < DIRECT_SUFFIX; i++) {
            slots[i] = i < len ? direct_suffix[i] : '_';
        }
        slots[DIRECT_SUFFIX] = '\0';
        snprintf(buf, sizeof buf, "Friend's code   # %.3s-%.3s-%.2s", slots, slots + 3, slots + 6);
        snprintf(view->menu[0], sizeof view->menu[0], "%s", buf);
    }
    snprintf(view->message, sizeof view->message, "%s",
             direct_error[0] ? direct_error :
             "Type the 8 characters after the #");
    view->hint = "{A}: type   {B}: delete   {START}: call";
    return true;
}
#endif

#ifdef TARGET_PC
/* The hub asks the netplay layer to start something (the hub's own default is weak, this one is strong).
 *   UNRANKED / RANKED / FFA / ROOM: the account is in a room of the service; hdnet_hub_launch attaches the transport to it (paths, hole punching, relay,
 *     lockstep) and the LAN-style lobby shows it connecting, then the CSS opens at the agreed frame, like the LAN flow.
 *   LAN / NEARBY: same Wi-Fi or Nearby (ad hoc) with the existing LAN lobby.
 *   CALL: arg = a connect code (the service opens the call's room; the hub waits on it), NULL = hang up.
 * The hand-over to the lobby scene is done after the hub's frame (the hub may call this from inside one of its own screens). */
bool gmOnline_HubLaunch(int what, const char* arg)
{
    switch (what) {
    case HUB_LAUNCH_LAN:
    case HUB_LAUNCH_NEARBY:
        if (hdnet_hub_set_lan_mode) hdnet_hub_set_lan_mode(what == HUB_LAUNCH_NEARBY ? HDNET_LINK_ADHOC_ : HDNET_LINK_WIFI_);
        pc_log_line("online: %s", what == HUB_LAUNCH_NEARBY ? "Nearby (PS Vita ad hoc, group MLHDMP01)" : "same Wi-Fi (LAN)");
        hub_session = false;
        memset(&latched_room_rules, 0, sizeof(latched_room_rules));
        lan_from_hub = true;
        lan_exiting = false;
        lan_ip_entry = false;
        lan_ip_ime_open = false;
        lan_cursor = 0;
        launch_pending = what;
        return true;
    case HUB_LAUNCH_UNRANKED:
    case HUB_LAUNCH_RANKED:
    case HUB_LAUNCH_FFA:
    case HUB_LAUNCH_ROOM:
    case HUB_LAUNCH_CALL: {
        int rc;
        if ((what == HUB_LAUNCH_RANKED || what == HUB_LAUNCH_UNRANKED || what == HUB_LAUNCH_FFA) &&
            melee_disc_gameplay_mod_hash != NULL && melee_disc_gameplay_mod_hash() != 0u)
        {
            pc_log_line("online: launch %d blocked (gameplay/stage mods active: remove them from mods/ for Ranked & Quick Join; hash=0x%08x)",
                        what, (unsigned) melee_disc_gameplay_mod_hash());
            return false;
        }
        if (!hdnet_hub_launch) return false;
        if (what == HUB_LAUNCH_CALL) return hdnet_hub_launch(what, arg) == 0;
        rc = hdnet_hub_launch(what, arg);
        if (rc != 0) {
            pc_log_line("online: launch %d refused (%d)", what, rc);
            return false;
        }
        if (hdsvc_start_consume) hdsvc_start_consume();
        if (hdsvc_game_begin) hdsvc_game_begin();
        latchRoomRules(what);
        hub_session = true;
        hub_what = what;
        launch_pending = what;
        pc_log_line("online: launch %d, room %s", what, oc_room()->code);
        return true;
    }
    default:
        return false;
    }
}

/* the hand-over: the hub is closed and the lobby scene runs as the connection screen of the session */
static void hubHandOver(void)
{
    launch_pending = -1;
    mnOnlineHub_Destroy();
    online_kind = ONLINE_KIND_LAN;
    gm_Scene_OnlineLobby_OnEnter(NULL);
}
#endif

void gm_Scene_OnlineLobby_OnEnter(UNUSED void* unused)
{
#ifdef TARGET_PC
    if (after_scene) {
        mnOnlineAfter_Create();
        return;
    }
    if (online_kind == ONLINE_KIND_HUB) {
        mnOnlineHub_Create();
        return;
    }
#endif
    mnOnlineLobby_Create();
#ifdef TARGET_PC
    direct_screen = DIRECT_OFF;
    lan_exiting = false;
    lan_ip_entry = false;
    lan_ip_ime_open = false;
    lan_ip_err[0] = '\0';
    lan_code_buf[0] = '\0';
    lan_code_key = 0;
    lan_player_cursor = 0;
    lan_remove_ask = false;
    lan_cursor = 0;
    lan_browse_empty_frames = 0;
    if (hub_end_notice[0] != '\0') {
        /* Waiting on the match-end notice screen before returning to the Online Hub: do not open LAN. */
        return;
    }
    if (online_kind == ONLINE_KIND_PROFILE) {
        profileRefresh();
    } else if (internetLobby() && online_kind == ONLINE_KIND_DIRECT) {
        /* Ask for the code first: starting on a stale launcher pref is how
         * two players both ended up hosting their own codes forever. */
        directEntryBegin();
    } else if (internetLobby() && !awaiting_rank_result &&
               (online_kind != ONLINE_KIND_RANKED ||
                                  pc_net_match_publication(NULL) == 0)) {
        if (pc_net_peer_status() == PC_NET_PEER_OK) {
            pc_net_match_start(online_kind == ONLINE_KIND_UNRANKED ? PC_MATCH_UNRANKED :
                               PC_MATCH_RANKED, NULL);
        }
    } else if (!internetLobby()) pc_lan_start();
#endif
}

void gm_Scene_OnlineLobby_OnExit(UNUSED void* unused)
{
#ifdef TARGET_PC
    if (hd_ime_abort != NULL) hd_ime_abort();
    lan_ip_ime_open = false;
    if (after_scene) {
        mnOnlineAfter_Destroy();
        return;
    }
    if (online_kind == ONLINE_KIND_HUB) {
        mnOnlineHub_Destroy();
        return;
    }
#endif
    mnOnlineLobby_Destroy();
}

#ifdef TARGET_PC
static const char* const peer_word[] = { "", "Peer left",
                                         "Connection timed out", "Desync",
                                         "Version or mod mismatch",
                                         "Could not resume" };

static void lobbyCopyName(char* dst, const char* src)
{
    snprintf(dst, ONLINE_LOBBY_NAME_LEN, "%s", src);
}

/* Peers on our protocol and build: the only ones counted or started with. */
static int lobbyCompatible(const PcLanPeer* peers, int n)
{
    int i, nc = 0;
    for (i = 0; i < n; i++) {
        nc += peers[i].compatible;
    }
    return nc;
}

/* Fill the view from the LAN state; logs the status line when it changes. */
static void lobbyFillView(OnlineLobbyView* view, int state, const char* why,
                          const PcLanPeer* peers, int n)
{
    /* Indexed by pc_net_quality() 0..3 and pc_net_peer_status() 0..5;
     * anything outside stays blank. */
    static const char* const link_word[] = { "stable", "warning", "stalling",
                                             "reconnecting" };
    static char last_status[ONLINE_LOBBY_MSG_LEN];
    char status[ONLINE_LOBBY_MSG_LEN];
    bool connected = state == 1 || state == 2;
    bool host = connected && pc_lan_is_host();
    int ping = -1, delay;
    unsigned rollbacks;
    int quality, reason;
    int nc = lobbyCompatible(peers, n);
    int i;

    memset(view, 0, sizeof *view);
    view->title =
        online_kind == ONLINE_KIND_DIRECT ? "DIRECT CONNECT" : "LAN PLAY";
    if (connected && !pc_net_stats(&ping, &delay, &rollbacks)) {
        ping = -1;
    }
    quality = connected ? pc_net_quality() : -1;
    if (quality >= 0 && quality < (int) ARRAY_SIZE(link_word)) {
        view->link = link_word[quality];
    }

    lobbyCopyName(view->players[0].name, pc_lan_local_name());
    view->players[0].ping_ms = -1;
    view->players[0].is_host = host;
    view->players[0].is_local = true;
    view->player_count = 1;
    for (i = 0; i < n && view->player_count < ONLINE_LOBBY_MAX_PLAYERS; i++) {
        OnlineLobbyPlayer* p = &view->players[view->player_count++];
        lobbyCopyName(p->name, peers[i].name);
        p->is_host = peers[i].host;
        p->incompatible = !peers[i].compatible;
        /* The session peer: the host we joined, or our first peer as host. */
        p->ping_ms = connected && (peers[i].host || (host && i == 0)) ? ping : -1;
    }

    switch (state) {
    case 0:
        view->phase = nc == 0 ? LOBBY_PHASE_SEARCHING : LOBBY_PHASE_FOUND;
        if (nc == 0 && pc_lan_discovery_unavailable()) {
            /* Five seconds without even our own announce looping back:
             * this network (often guest or campus Wi-Fi) hides players
             * from each other, and waiting longer will not change it. */
            snprintf(status, sizeof status,
                     "This network hides other players - try DIRECT CONNECT");
        } else if (nc == 0) {
            snprintf(status, sizeof status, "LAN: searching...%s",
                     pc_lan_full() ? " - Lobby full" : "");
        } else {
            snprintf(status, sizeof status, "%d players found - press START%s",
                     nc + 1, pc_lan_full() ? " - Lobby full" : "");
        }
        break;
    case 1:
        view->phase = LOBBY_PHASE_CONNECTING;
        snprintf(status, sizeof status, "Connecting...");
        break;
    case 4:
        view->phase = LOBBY_PHASE_CONNECTING;
        snprintf(status, sizeof status, "Ready - waiting for host...");
        break;
    case 2:
        view->phase = LOBBY_PHASE_STARTING;
        view->countdown_frames = pc_lan_start_frame() - pc_net_frame();
        if (view->countdown_frames < 0) {
            view->countdown_frames = 0;
        }
        snprintf(status, sizeof status, "Starting...");
        break;
    default:
        view->phase = LOBBY_PHASE_ERROR;
        reason = pc_net_peer_status();
        if (reason <= 0 || reason >= (int) ARRAY_SIZE(peer_word)) {
            reason = 0;
        }
        /* Still in the lobby: Start elects again, and a peer's proposal is
         * still joined (net_lan.c), so leaving to retry is never needed. */
        snprintf(status, sizeof status, "Failed: %s%s%s%s",
                 why != NULL ? why : "unknown error", reason ? " - " : "",
                 peer_word[reason], nc ? " - START: retry" : "");
        break;
    }
    memcpy(view->message, status, sizeof view->message);
    if (strcmp(status, last_status) != 0) {
        memcpy(last_status, status, sizeof last_status);
        pc_log_line("lobby: %s", status);
    }
}

/* The lobby of a hub-launched session: the room's players, what the connection is doing, the countdown to the CSS. */
static void lobbyFillViewHub(OnlineLobbyView* view, int state, const char* why)
{
    static char last_status[ONLINE_LOBBY_MSG_LEN];
    const OcRoomView* rv = oc_room();
    int i;

    memset(view, 0, sizeof *view);
    view->title = hub_what == HUB_LAUNCH_RANKED ? "RANKED" : hub_what == HUB_LAUNCH_UNRANKED ? "UNRANKED" :
                  hub_what == HUB_LAUNCH_FFA ? "FREE FOR ALL" : "ROOM";
    for (i = 0; i < rv->member_count && view->player_count < ONLINE_LOBBY_MAX_PLAYERS; i++) {
        const OcMember* m = &rv->members[i];
        OnlineLobbyPlayer* p;
        if (m->spectator) continue;
        p = &view->players[view->player_count++];
        lobbyCopyName(p->name, m->name);
        p->is_host = m->host;
        p->is_local = m->you;
        p->ping_ms = m->ping_ms;
    }
    if (view->player_count == 0) {
        lobbyCopyName(view->players[0].name, oc_account()->name);
        view->players[0].is_local = true;
        view->players[0].ping_ms = -1;
        view->player_count = 1;
    }
    switch (state) {
    case 2:
        view->phase = LOBBY_PHASE_STARTING;
        view->countdown_frames = pc_lan_start_frame() - pc_net_frame();
        if (view->countdown_frames < 0) view->countdown_frames = 0;
        snprintf(view->message, sizeof view->message, "Starting...");
        break;
    case 3:
        view->phase = LOBBY_PHASE_ERROR;
        snprintf(view->message, sizeof view->message, "%s - START: retry", why != NULL && why[0] ? why : "The connection failed");
        break;
    default:
        view->phase = LOBBY_PHASE_CONNECTING;
        snprintf(view->message, sizeof view->message, "Connecting to the other players...");
        break;
    }
    if (strcmp(view->message, last_status) != 0) {
        memcpy(last_status, view->message, sizeof last_status);
        pc_log_line("lobby: %s", view->message);
    }
}

static void lanIpPrefillPrefix(void)
{
    const char* ip = hdnet_hub_local_ip != NULL ? hdnet_hub_local_ip() : "";
    const char* last_dot = ip[0] ? strrchr(ip, '.') : NULL;
    if (last_dot != NULL && (size_t) (last_dot - ip + 1) < sizeof(lan_ip_buf)) {
        size_t n = (size_t) (last_dot - ip + 1);
        memcpy(lan_ip_buf, ip, n);
        lan_ip_buf[n] = '\0';
    } else {
        lan_ip_buf[0] = '\0';
    }
    lan_ip_err[0] = '\0';
    lan_ip_row = 0;
    lan_ip_col = 0;
}

static void lanLobbyFinishExit(void)
{
    if (lan_ip_ime_open && hd_ime_abort != NULL) hd_ime_abort();
    lan_exiting = false;
    lan_ip_entry = false;
    lan_ip_ime_open = false;
    if (lan_from_hub) {
        lan_from_hub = false;
        online_kind = ONLINE_KIND_HUB;
        gm_SetNextGameModeStateId(state_lobby);
        gm_801A4B60();
    } else {
        gm_ChangeGameModeAfterCurrentScene(GM_MENU);
        gm_801A4B60();
    }
}

static void lanFillRoomPlayers(OnlineLobbyView* view)
{
    int i, count;
    view->player_count = 0;
    if (hdnet_hub_room_player_info != NULL) {
        count = hdnet_hub_room_player_info(-1, NULL, 0, NULL, NULL, NULL);
        for (i = 0; i < count && view->player_count < ONLINE_LOBBY_MAX_PLAYERS; ++i) {
            OnlineLobbyPlayer* p = &view->players[view->player_count];
            int host = 0, local = 0, rtt = -1;
            if (!hdnet_hub_room_player_info(i, p->name, sizeof(p->name), &host, &local, &rtt))
                continue;
            p->is_host = host != 0;
            p->is_local = local != 0;
            p->ping_ms = rtt;
            p->incompatible = false;
            view->player_count++;
        }
    }
    if (view->player_count == 0) {
        lobbyCopyName(view->players[0].name, pc_lan_local_name());
        view->players[0].is_local = true;
        view->players[0].is_host = false;
        view->players[0].ping_ms = -1;
        view->player_count = 1;
    }
}

/* Vita HD Nearby (Ad-Hoc) & Same Wi-Fi (LAN) lobby: effortless Host / Join / 2-4P room / Direct IP / clean radio close. */
static void vitaLanLobbyFrame(u64 input)
{
    static const char ip_keys[ONLINE_LOBBY_KEY_ROWS * ONLINE_LOBBY_KEY_COLS + 1] =
        "123456  "
        "7890.:  "
        "        "
        "        ";
    static const char code_keys[ONLINE_LOBBY_KEY_ROWS * ONLINE_LOBBY_KEY_COLS + 1] =
        "12345   "
        "67890   "
        "        "
        "        ";
    static char last_status[ONLINE_LOBBY_MSG_LEN];
    OnlineLobbyView view;
    const char* why = NULL;
    const int state = pc_lan_state(&why);
    const int phase = hdnet_hub_lan_phase();
    const bool is_adhoc = hdnet_hub_lan_mode != NULL && hdnet_hub_lan_mode() == HDNET_LINK_ADHOC_;
    const char* local_ip = (!is_adhoc && hdnet_hub_local_ip != NULL) ? hdnet_hub_local_ip() : "";
    const u64 repeat = gm_801A36C0(PAD_MAX_CONTROLLERS);

    if (lan_ip_ime_open && (lan_exiting || state == 2 || phase != HDNET_LAN_BROWSE_ || is_adhoc || !lan_ip_entry)) {
        if (hd_ime_abort != NULL) hd_ime_abort();
        lan_ip_ime_open = false;
    }

    memset(&view, 0, sizeof(view));
    view.title = is_adhoc ? "NEARBY" : "SAME WI-FI LAN";
    if (local_ip[0] != '\0')
        snprintf(view.subtitle, sizeof(view.subtitle), "IP %s", local_ip);
    else
        snprintf(view.subtitle, sizeof(view.subtitle), "YOU %s", pc_lan_local_name());

    if (lan_exiting || phase == HDNET_LAN_CLOSING_) {
        lanFillRoomPlayers(&view);
        view.screen = LOBBY_SCREEN_PLAYERS;
        view.phase = LOBBY_PHASE_CONNECTING;
        snprintf(view.message, sizeof(view.message), "Closing local link...");
        view.hint = "";
        mnOnlineLobby_Update(&view);
        if (lan_exiting && (hdnet_hub_closing == NULL || !hdnet_hub_closing())) {
            lanLobbyFinishExit();
        }
        return;
    }

    if (state == 2 || phase == HDNET_LAN_RUNNING_) {
        lanFillRoomPlayers(&view);
        view.screen = LOBBY_SCREEN_PLAYERS;
        view.phase = LOBBY_PHASE_STARTING;
        view.countdown_frames = pc_lan_start_frame() - pc_net_frame();
        if (view.countdown_frames < 0) view.countdown_frames = 0;
        snprintf(view.message, sizeof(view.message), "Starting...");
        mnOnlineLobby_Update(&view);
        if (state == 2 && pc_net_frame() >= pc_lan_start_frame()) {
            *HSD_RandSeedPtr = pc_lan_seed();
            pc_log_line("lobby: entering CSS at frame %d, seed %u", pc_net_frame(), pc_lan_seed());
            gm_801A4B60();
        }
        return;
    }

    switch (phase) {
    case HDNET_LAN_LINKING_:
        lanFillRoomPlayers(&view);
        view.screen = LOBBY_SCREEN_PLAYERS;
        view.phase = LOBBY_PHASE_CONNECTING;
        snprintf(view.message, sizeof(view.message), "%s",
                 is_adhoc ? "Opening Ad-Hoc link..." : "Connecting to Wi-Fi...");
        view.hint = "{B}: back";
        if (input & (HSD_PAD_B | PAD_CANCEL)) {
            sfxBack();
            pc_net_peer_status_clear();
            lan_exiting = true;
            pc_lan_stop();
            if (hdnet_hub_closing == NULL || !hdnet_hub_closing()) {
                lanLobbyFinishExit();
                return;
            }
        }
        break;

    case HDNET_LAN_BROWSE_:
        lan_player_cursor = 0;
        lan_remove_ask = false;
        if (hdnet_hub_lan_code_wanted != NULL && hdnet_hub_lan_code_wanted()) {
            int len = (int) strlen(lan_code_buf);
            if (repeat & PAD_ANY_LEFT) { lan_code_key = lan_code_key / 5 * 5 + (lan_code_key % 5 + 4) % 5; sfxMove(); }
            else if (repeat & PAD_ANY_RIGHT) { lan_code_key = lan_code_key / 5 * 5 + (lan_code_key % 5 + 1) % 5; sfxMove(); }
            else if (repeat & (PAD_ANY_UP | PAD_ANY_DOWN)) { lan_code_key = (lan_code_key + 5) % 10; sfxMove(); }

            if ((input & HSD_PAD_A) && len < 4) {
                lan_code_buf[len++] = code_keys[lan_code_key / 5 * ONLINE_LOBBY_KEY_COLS + lan_code_key % 5];
                lan_code_buf[len] = '\0';
                sfxForward();
            } else if (input & (HSD_PAD_B | PAD_CANCEL)) {
                sfxBack();
                if (len > 0 && (input & HSD_PAD_B)) {
                    lan_code_buf[--len] = '\0';
                } else {
                    lan_code_buf[0] = '\0';
                    hdnet_hub_lan_code_cancel();
                }
            } else if (input & HSD_PAD_START) {
                if (len == 4) {
                    sfxForward();
                    hdnet_hub_lan_join_code(lan_code_buf);
                    lan_code_buf[0] = '\0';
                } else {
                    sfxBack();
                }
            }
            view.screen = LOBBY_SCREEN_KEYS;
            view.keys = code_keys;
            view.key_cursor = lan_code_key / 5 * ONLINE_LOBBY_KEY_COLS + lan_code_key % 5;
            view.menu_count = 1;
            snprintf(view.menu[0], sizeof(view.menu[0]), "Room code   %s%s", lan_code_buf, len < 4 ? "-" : "");
            view.phase = why != NULL && why[0] != '\0' ? LOBBY_PHASE_ERROR : LOBBY_PHASE_FOUND;
            snprintf(view.message, sizeof(view.message), "%s",
                     why != NULL && why[0] != '\0' ? why : "Type the 4 digits shown on the host's screen");
            view.hint = "{A}: type    {B}: delete    {START}: join";
        } else if (!is_adhoc && lan_ip_entry) {
            const bool ime_ok = hd_ime_available != NULL && hd_ime_open != NULL && hd_ime_poll != NULL && hd_ime_available() != 0;
            if (lan_ip_ime_open) {
                char out[48];
                int r = hd_ime_poll(out, (int) sizeof(out));
                if (r == 1) {
                    lan_ip_ime_open = false;
                    snprintf(lan_ip_buf, sizeof(lan_ip_buf), "%s", out);
                    if (pc_lan_connect_direct(lan_ip_buf, 0)) {
                        sfxForward();
                        lan_ip_entry = false;
                        lan_ip_err[0] = '\0';
                    } else {
                        const char* dw = NULL;
                        (void) pc_lan_state(&dw);
                        snprintf(lan_ip_err, sizeof(lan_ip_err), "%s",
                                 dw && dw[0] ? dw : "Enter a valid IPv4 address (e.g. 192.168.1.42)");
                        sfxBack();
                    }
                } else if (r < 0) {
                    lan_ip_ime_open = false;
                }
            } else {
                int len = (int) strlen(lan_ip_buf);
                if (repeat & PAD_ANY_LEFT) { lan_ip_col = (lan_ip_col + 5) % 6; sfxMove(); }
                else if (repeat & PAD_ANY_RIGHT) { lan_ip_col = (lan_ip_col + 1) % 6; sfxMove(); }
                else if (repeat & (PAD_ANY_UP | PAD_ANY_DOWN)) { lan_ip_row ^= 1; sfxMove(); }

                if ((input & HSD_PAD_A) && len < (int) sizeof(lan_ip_buf) - 2) {
                    char ch = ip_keys[lan_ip_row * ONLINE_LOBBY_KEY_COLS + lan_ip_col];
                    if (ch != ' ') {
                        lan_ip_buf[len++] = ch;
                        lan_ip_buf[len] = '\0';
                        lan_ip_err[0] = '\0';
                        sfxForward();
                    }
                } else if (input & HSD_PAD_B) {
                    if (len > 0) {
                        lan_ip_buf[--len] = '\0';
                        lan_ip_err[0] = '\0';
                        sfxBack();
                    } else {
                        lan_ip_entry = false;
                        lan_ip_err[0] = '\0';
                        sfxBack();
                    }
                } else if ((input & HSD_PAD_Y) && ime_ok) {
                    if (hd_ime_open("Host IP Address", lan_ip_buf, 21, 0) == 0) {
                        lan_ip_ime_open = true;
                        sfxForward();
                    }
                } else if (input & HSD_PAD_START) {
                    if (pc_lan_connect_direct(lan_ip_buf, 0)) {
                        sfxForward();
                        lan_ip_entry = false;
                        lan_ip_err[0] = '\0';
                    } else {
                        const char* dw = NULL;
                        (void) pc_lan_state(&dw);
                        snprintf(lan_ip_err, sizeof(lan_ip_err), "%s",
                                 dw && dw[0] ? dw : "Enter a valid IPv4 address (e.g. 192.168.1.42)");
                        sfxBack();
                    }
                }
            }
            view.screen = LOBBY_SCREEN_KEYS;
            view.keys = ip_keys;
            view.key_cursor = lan_ip_row * ONLINE_LOBBY_KEY_COLS + lan_ip_col;
            view.menu_count = 1;
            snprintf(view.menu[0], sizeof(view.menu[0]), "Host IP   %s_", lan_ip_buf);
            view.phase = lan_ip_err[0] ? LOBBY_PHASE_ERROR : LOBBY_PHASE_FOUND;
            snprintf(view.message, sizeof(view.message), "%s",
                     lan_ip_err[0] ? lan_ip_err : "Type the host IP shown on the other console");
            view.hint = ime_ok ? "{A}: type  {B}: del  {Y}: keyboard  {START}: join" : "{A}: type  {B}: del  {START}: join";
        } else {
            int n_hosts = hdnet_hub_lan_entry_info != NULL ? hdnet_hub_lan_entry_info(-1, NULL, 0, NULL, 0, NULL, NULL) : 0;
            const int host_rows = hdnet_hub_lan_host_code != NULL ? 2 : 1;
            int max_hosts = ONLINE_LOBBY_MENU_ROWS - host_rows - (is_adhoc ? 0 : 1);
            int rows = 0;
            int i;
            if (n_hosts > max_hosts) n_hosts = max_hosts;
            if (n_hosts < 0) n_hosts = 0;

            snprintf(view.menu[rows++], sizeof(view.menu[0]), "HOST ROOM (2-4 PLAYERS)");
            if (host_rows > 1)
                snprintf(view.menu[rows++], sizeof(view.menu[0]), "HOST ROOM WITH A CODE");
            for (i = 0; i < n_hosts; ++i) {
                char hname[20] = "";
                char hip[24] = "";
                int hp = 1, hmax = 4;
                if (hdnet_hub_lan_entry_info(i, hname, (int) sizeof(hname), hip, (int) sizeof(hip), &hp, &hmax)) {
                    if (hdnet_hub_lan_entry_locked != NULL && hdnet_hub_lan_entry_locked(i))
                        snprintf(view.menu[rows++], sizeof(view.menu[0]), "JOIN %-12s  %d/%dP  NEEDS CODE", hname, hp, hmax);
                    else if (is_adhoc)
                        snprintf(view.menu[rows++], sizeof(view.menu[0]), "JOIN %-12s  %d/%dP", hname, hp, hmax);
                    else
                        snprintf(view.menu[rows++], sizeof(view.menu[0]), "JOIN %-12s  %d/%dP  %s", hname, hp, hmax, hip);
                }
            }
            if (!is_adhoc)
                snprintf(view.menu[rows++], sizeof(view.menu[0]), "JOIN BY DIRECT IP");

            if (lan_cursor >= rows) lan_cursor = rows - 1;
            if (lan_cursor < 0) lan_cursor = 0;
            if (repeat & PAD_ANY_UP) { lan_cursor = (lan_cursor + rows - 1) % rows; sfxMove(); }
            else if (repeat & PAD_ANY_DOWN) { lan_cursor = (lan_cursor + 1) % rows; sfxMove(); }

            view.screen = LOBBY_SCREEN_MENU;
            view.menu_count = rows;
            view.cursor = lan_cursor;
            if (lan_end_notice_frames > 0) {
                lan_end_notice_frames--;
                if (lan_end_notice_frames == 0) lan_end_notice[0] = '\0';
            }
            if (why != NULL && why[0] != '\0') {
                lan_browse_empty_frames = 0;
                view.phase = LOBBY_PHASE_ERROR;
                snprintf(view.message, sizeof(view.message), "%s", why);
            } else if (lan_end_notice[0] != '\0') {
                lan_browse_empty_frames = 0;
                view.phase = LOBBY_PHASE_ERROR;
                snprintf(view.message, sizeof(view.message), "%s", lan_end_notice);
            } else if (n_hosts > 0) {
                lan_browse_empty_frames = 0;
                view.phase = LOBBY_PHASE_FOUND;
                snprintf(view.message, sizeof(view.message), "%d room(s) found - pick one to join or host your own", n_hosts);
            } else {
                if (lan_browse_empty_frames < 36000u) lan_browse_empty_frames++;
                view.phase = LOBBY_PHASE_SEARCHING;
                if (lan_browse_empty_frames >= 30u * 60u) {
                    /* B13: after 30 s with no rooms seen, show concrete troubleshooting + Host/Join guidance. */
                    snprintf(view.message, sizeof(view.message), "%s",
                             is_adhoc ? "No Nearby Vita seen yet - HOST ROOM on 1 Vita, JOIN on others (or retry)"
                                      : "No rooms found yet - check same Wi-Fi (no guest isolation) or Direct IP");
                } else {
                    snprintf(view.message, sizeof(view.message), "%s",
                             is_adhoc ? "Nearby ready - HOST ROOM on one Vita, JOIN on others"
                                      : "Searching Wi-Fi - HOST ROOM or JOIN BY DIRECT IP");
                }
            }
            view.hint = "{A}: select    {B}: back";

            if (input & (HSD_PAD_A | HSD_PAD_START)) {
                sfxForward();
                lan_end_notice[0] = '\0';
                lan_end_notice_frames = 0;
                lan_browse_empty_frames = 0;
                if (lan_cursor == 0) {
                    if (hdnet_hub_lan_host != NULL) hdnet_hub_lan_host(4);
                } else if (lan_cursor < host_rows) {
                    hdnet_hub_lan_host_code(4);
                } else if (lan_cursor < host_rows + n_hosts) {
                    if (hdnet_hub_lan_join_entry != NULL) hdnet_hub_lan_join_entry(lan_cursor - host_rows);
                } else if (!is_adhoc) {
                    lan_ip_entry = true;
                    lanIpPrefillPrefix();
                }
            } else if (input & (HSD_PAD_B | PAD_CANCEL)) {
                sfxBack();
                lan_end_notice[0] = '\0';
                lan_end_notice_frames = 0;
                lan_browse_empty_frames = 0;
                pc_net_peer_status_clear();
                lan_exiting = true;
                pc_lan_stop();
                if (hdnet_hub_closing == NULL || !hdnet_hub_closing()) {
                    lanLobbyFinishExit();
                    return;
                }
            }
        }
        break;

    case HDNET_LAN_HOSTING_: {
        int np;
        const char* code = hdnet_hub_lan_code != NULL ? hdnet_hub_lan_code() : "";
        char code_part[24] = "";
        if (code[0] != '\0') {
            snprintf(code_part, sizeof(code_part), " - code %s", code);
            if (is_adhoc) snprintf(view.subtitle, sizeof(view.subtitle), "CODE %s", code);
        }
        lanFillRoomPlayers(&view);
        np = hdnet_player_count != NULL ? hdnet_player_count() : view.player_count;
        view.screen = LOBBY_SCREEN_PLAYERS;
        /* up and down pick a guest; the row of the host himself is skipped (he is the first one) */
        if (lan_player_cursor > view.player_count || np < 2 || hdnet_hub_lan_remove_player == NULL) {
            lan_player_cursor = 0;
            lan_remove_ask = false;
        }
        if (!lan_remove_ask && np >= 2 && hdnet_hub_lan_remove_player != NULL && (repeat & (PAD_ANY_UP | PAD_ANY_DOWN))) {
            const int guests = view.player_count - 1;   /* 0 = nobody picked, then player 2.. */
            int at = lan_player_cursor > 1 ? lan_player_cursor - 1 : 0;
            at = (at + ((repeat & PAD_ANY_DOWN) ? 1 : guests)) % (guests + 1);
            lan_player_cursor = at > 0 ? at + 1 : 0;
            sfxMove();
        }
        view.player_cursor = lan_player_cursor;
        if (np >= 2) {
            view.phase = LOBBY_PHASE_FOUND;
            if (lan_remove_ask) {
                snprintf(view.message, sizeof(view.message), "Remove %s from the room?", view.players[lan_player_cursor - 1].name);
                view.hint = "{A}: remove    {B}: keep";
            } else {
                snprintf(view.message, sizeof(view.message), "%d/4 players ready%s - press %s to begin", np, code_part, melee_vita_ui_action_str(VUI_ACT_START));
                view.hint = lan_player_cursor > 0 ? "{START}: begin match    {A}: remove player    {B}: leave room"
                                                  : "{START}: begin match    {B}: leave room";
            }
            if (lan_player_cursor > 0 && (input & HSD_PAD_A)) {
                if (lan_remove_ask) {
                    hdnet_hub_lan_remove_player(lan_player_cursor - 1);
                    lan_player_cursor = 0;
                    lan_remove_ask = false;
                    sfxBack();
                } else {
                    lan_remove_ask = true;
                    sfxForward();
                }
                break;
            }
            if (lan_remove_ask) {
                if (input & (HSD_PAD_B | PAD_CANCEL)) {
                    lan_remove_ask = false;
                    sfxBack();
                }
                break;
            }
            if (input & HSD_PAD_START) {
                sfxForward();
                if (hdnet_hub_lan_begin_match != NULL) hdnet_hub_lan_begin_match();
            }
        } else {
            view.phase = LOBBY_PHASE_SEARCHING;
            snprintf(view.message, sizeof(view.message), "%s (1/4)%s - waiting for players...",
                     is_adhoc ? "Hosting Nearby room" : "Hosting room", code_part);
            view.hint = "{B}: leave room";
        }
        if (input & (HSD_PAD_B | PAD_CANCEL)) {
            sfxBack();
            if (hdnet_hub_lan_leave_room != NULL) hdnet_hub_lan_leave_room();
        }
        break;
    }

    case HDNET_LAN_JOINING_:
        lanFillRoomPlayers(&view);
        view.screen = LOBBY_SCREEN_PLAYERS;
        view.phase = LOBBY_PHASE_CONNECTING;
        snprintf(view.message, sizeof(view.message), "Joining room...");
        view.hint = "{B}: cancel";
        if (input & (HSD_PAD_B | PAD_CANCEL)) {
            sfxBack();
            if (hdnet_hub_lan_leave_room != NULL) hdnet_hub_lan_leave_room();
        }
        break;

    case HDNET_LAN_IN_ROOM_: {
        int np;
        lanFillRoomPlayers(&view);
        np = hdnet_player_count != NULL ? hdnet_player_count() : view.player_count;
        view.screen = LOBBY_SCREEN_PLAYERS;
        view.phase = LOBBY_PHASE_CONNECTING;
        snprintf(view.message, sizeof(view.message), "In room (%d/4) - waiting for host to start...", np);
        view.hint = "{B}: leave room";
        if (input & (HSD_PAD_B | PAD_CANCEL)) {
            sfxBack();
            if (hdnet_hub_lan_leave_room != NULL) hdnet_hub_lan_leave_room();
        }
        break;
    }

    case HDNET_LAN_FAILED_:
    default: {
        bool pstv_adhoc = is_adhoc && melee_vita_is_pstv != NULL && melee_vita_is_pstv();
        lanFillRoomPlayers(&view);
        view.screen = LOBBY_SCREEN_PLAYERS;
        view.phase = LOBBY_PHASE_ERROR;
        snprintf(view.message, sizeof(view.message), "%s",
                 (why != NULL && why[0] != '\0') ? why : "The local link failed.");
        view.hint = pstv_adhoc ? "{B}: back" : "{START}: retry    {B}: back";
        if (input & (HSD_PAD_B | PAD_CANCEL)) {
            sfxBack();
            pc_net_peer_status_clear();
            lan_exiting = true;
            pc_lan_stop();
            if (hdnet_hub_closing == NULL || !hdnet_hub_closing()) {
                lanLobbyFinishExit();
                return;
            }
        } else if (!pstv_adhoc && (input & HSD_PAD_START)) {
            sfxForward();
            pc_net_peer_status_clear();
            if (hdnet_hub_lan_open != NULL) hdnet_hub_lan_open();
            else pc_lan_start();
        }
        break;
    }
    }

    if (strcmp(view.message, last_status) != 0) {
        memcpy(last_status, view.message, sizeof(last_status));
        /* (not the room code and no names: players attach the log to reports) */
        if (!lan_remove_ask && strstr(view.message, " - code ") == NULL)
            pc_log_line("lobby: %s", view.message);
    }
    mnOnlineLobby_Update(&view);
}
#endif

void gm_Scene_OnlineLobby_OnFrame(void)
{
#ifdef TARGET_PC
    PcLanPeer peers[PC_LAN_MAX_PEERS];
    OnlineLobbyView view;
    const char* why = NULL;
    int state;
    int n;
    u64 input = gm_GetButtonsTriggered(pc_net_active() ? pc_net_local_player() : PAD_MAX_CONTROLLERS);

    if (after_scene) {
        /* What next? Both players answer; REMATCH and SWITCH CHARACTER go to the CSS, NEW OPPONENT (or B / a player who left) to the hub. */
        const OcRematch* a;
        int mine = mnOnlineAfter_Frame();
        if ((input & (HSD_PAD_B | PAD_CANCEL)) && mine != OC_AFTER_NEW) {
            oc_after_choose(OC_AFTER_NEW);
            mine = OC_AFTER_NEW;
        }
        a = oc_after();
        if (mine == OC_AFTER_NEW || (mine != OC_AFTER_NONE && a->theirs == OC_AFTER_NEW) || a->opponent_left || oc_room()->state != OC_READY) {
            online_kind = ONLINE_KIND_HUB;   /* hub_session is still set: the lobby entry ends the session and leaves the room */
            gm_SetNextGameModeStateId(state_lobby);
            gm_801A4B60();
        } else if (mine != OC_AFTER_NONE && a->theirs != OC_AFTER_NONE) {
            /* REMATCH / SWITCH CHARACTER: the next game of the same room (hub_what = the ORIGINAL launch kind: Ranked must stay Ranked so the rules fingerprint (wide = 0) matches the first game and the peer). The lockstep session of the finished game is ended and started again over the
             * same paths (hdnet_hub_launch keeps them for the same room); the service opens a new match when the next game starts. */
            if (hub_session && hdnet_hub_launch && hdnet_hub_launch(hub_what, oc_room()->code) == 0) {
                latchRoomRules(hub_what);
                if (hdsvc_game_begin) hdsvc_game_begin();
                rematch_relaunch = true;
                online_kind = ONLINE_KIND_LAN;
                gm_SetNextGameModeStateId(state_lobby);
            } else {
                gm_SetNextGameModeStateId(state_css);
            }
            gm_801A4B60();
        }
        return;
    }

    if (online_kind == ONLINE_KIND_HUB) {
        /* The Online Hub owns its own input and screens (mnonlinehub.c). */
        mnOnlineHub_Frame();
        if (launch_pending >= 0) {
            hubHandOver();
            return;
        }
        if (mnOnlineHub_WantsExit()) {
            gm_ChangeGameModeAfterCurrentScene(GM_MENU);
            gm_801A4B60();
        }
        return;
    }

    /* C52: show preserved match-end reason cleanly before returning to the Online Hub. */
    if (hub_end_notice[0] != '\0') {
        memset(&view, 0, sizeof view);
        view.title = "ONLINE MATCH ENDED";
        view.screen = LOBBY_SCREEN_PLAYERS;
        view.phase = LOBBY_PHASE_ERROR;
        lobbyCopyName(view.players[0].name, oc_account()->name[0] ? oc_account()->name : pc_lan_local_name());
        view.players[0].is_local = true;
        view.players[0].ping_ms = -1;
        view.player_count = 1;
        snprintf(view.message, sizeof view.message, "%s", hub_end_notice);
        view.hint = "{A} / {B}: return to Online Hub";
        mnOnlineLobby_Update(&view);
        if (input & (HSD_PAD_A | HSD_PAD_B | HSD_PAD_START | PAD_CANCEL)) {
            sfxBack();
            hub_end_notice[0] = '\0';
            online_kind = ONLINE_KIND_HUB;
            gm_SetNextGameModeStateId(state_lobby);
            gm_801A4B60();
        }
        return;
    }

    if (online_kind == ONLINE_KIND_PROFILE || internetLobby()) {
        memset(&view, 0, sizeof view);
        view.title = online_kind == ONLINE_KIND_PROFILE ? "PROFILE" :
                     online_kind == ONLINE_KIND_UNRANKED ? "UNRANKED" :
                     online_kind == ONLINE_KIND_RANKED ? "RANKED" : "DIRECT CONNECT";
        view.player_count = 1;
        view.players[0].is_local = true;
        view.players[0].ping_ms = -1;
        lobbyCopyName(view.players[0].name, pc_net_match_local_code());
        if (online_kind == ONLINE_KIND_PROFILE) {
            view.phase = LOBBY_PHASE_FOUND;
            snprintf(view.message, sizeof view.message, "%s", profile_message);
        } else if (direct_screen != DIRECT_OFF && directEntryFrame(&view, input)) {
            /* the hub or the keyboard drew the screen and took the input */
            input &= ~(u64) (HSD_PAD_B | PAD_CANCEL);
        } else if (awaiting_rank_result && pc_net_match_publication(NULL) == 0) {
            pc_net_poll();
            pc_rank_session_poll();
            int result = pc_rank_session_state(&why);
            if (result == PC_RANK_SESSION_SAVED) {
                pc_net_match_publish_rank();
            }
            view.phase = result == PC_RANK_SESSION_FAILED ? LOBBY_PHASE_ERROR : LOBBY_PHASE_CONNECTING;
            snprintf(view.message, sizeof view.message, "%s",
                     why ? why : "Finishing signed result...");
            if (result == PC_RANK_SESSION_FAILED)
                snprintf(view.message, sizeof view.message, "%.54s - %s: retry",
                         why ? why : "Set could not be rated", melee_vita_ui_action_str(VUI_ACT_START));
            if (result == PC_RANK_SESSION_FAILED && (input & HSD_PAD_START)) {
                awaiting_rank_result = false;
                pc_net_match_start(PC_MATCH_RANKED, NULL);
            }
        } else if (online_kind == ONLINE_KIND_RANKED && pc_net_match_publication(NULL) != 0) {
            pc_net_match_poll_publication();
            int publication = pc_net_match_publication(&why);
            view.phase = publication < 0 ? LOBBY_PHASE_ERROR :
                         publication == 2 ? LOBBY_PHASE_FOUND : LOBBY_PHASE_CONNECTING;
            if (publication == 2)
                snprintf(view.message, sizeof view.message, "Rating saved and published. %s: next set", melee_vita_ui_action_str(VUI_ACT_START));
            else if (publication < 0)
                snprintf(view.message, sizeof view.message, "Rating saved locally. %s: retry publication", melee_vita_ui_action_str(VUI_ACT_START));
            else
                snprintf(view.message, sizeof view.message, "Rating saved. Publishing...");
            if ((input & HSD_PAD_START) && publication != 1) {
                if (publication < 0) pc_net_match_publish_rank();
                else {
                    awaiting_rank_result = false;
                    pc_net_match_start(PC_MATCH_RANKED, NULL);
                }
            }
        } else {
            pc_net_match_poll();
            state = pc_net_match_state(&why);
#ifdef ANDROID
            /* Build cached device shaders while Direct Connect is still waiting. */
            if (online_kind == ONLINE_KIND_DIRECT && state == PC_MATCH_SEARCH)
                pc_gfx_prewarm(8);
#endif
            int reason = pc_net_peer_status();
            view.phase = state == PC_MATCH_READY ? LOBBY_PHASE_STARTING :
                         (state == PC_MATCH_FAIL || reason != PC_NET_PEER_OK) ? LOBBY_PHASE_ERROR :
                         state == PC_MATCH_CONNECT ? LOBBY_PHASE_CONNECTING : LOBBY_PHASE_SEARCHING;
            if (reason != PC_NET_PEER_OK && reason < (int) ARRAY_SIZE(peer_word)) {
                snprintf(view.message, sizeof view.message, "%s - %s: search", peer_word[reason], melee_vita_ui_action_str(VUI_ACT_START));
            } else if (state == PC_MATCH_SEARCH && why == NULL) {
                /* Every wait shows what it is waiting on and for how long;
                 * "Searching..." alone looked the same whether the network
                 * was down, the friend was away or the code was wrong. */
                PcNetMatchProgress pr;
                pc_net_match_progress(&pr);
                unsigned secs = (unsigned) (pr.elapsed_ms / 1000);
                char who[40];
                directShow(who, sizeof who, direct_calling);
                if (!pr.network_ready) {
                    snprintf(view.message, sizeof view.message,
                             "Joining the online network...  %u:%02u", secs / 60, secs % 60);
                } else if (online_kind == ONLINE_KIND_DIRECT && pr.calling) {
                    snprintf(view.message, sizeof view.message,
                             secs < 45 ? "Calling %s  %u:%02u" :
                                         "%s isn't answering yet. Still calling  %u:%02u",
                             who, secs / 60, secs % 60);
                } else if (online_kind == ONLINE_KIND_DIRECT) {
                    snprintf(view.message, sizeof view.message,
                             "Waiting for a friend to call you  %u:%02u", secs / 60, secs % 60);
                } else {
                    snprintf(view.message, sizeof view.message,
                             "Looking for an opponent  %u:%02u", secs / 60, secs % 60);
                }
                if (online_kind == ONLINE_KIND_DIRECT) {
                    char me[40];
                    directShow(me, sizeof me, pc_net_match_local_code());
                    snprintf(view.subtitle, sizeof view.subtitle, "YOU %s", me);
                    view.player_count = 0; /* the subtitle already says who we are */
                    view.hint = "{Y}: copy my code   {B}: stop";
                    if (input & HSD_PAD_Y) {
                        pc_net_match_copy_code();
                        sfxForward();
                    }
                }
            } else {
                snprintf(view.message, sizeof view.message, "%s", why ? why : "Searching for an opponent...");
            }
            const char* peer = pc_net_match_opponent_code();
            if (peer && peer[0]) {
                view.player_count = 2;
                lobbyCopyName(view.players[1].name, peer);
                view.players[1].ping_ms = -1;
            }
            if (state == PC_MATCH_READY && pc_net_frame() >= pc_net_match_start_frame()) {
                *HSD_RandSeedPtr = pc_net_match_seed();
                pc_log_line("lobby: entering CSS at frame %d, seed %u", pc_net_frame(), pc_net_match_seed());
                gm_801A4B60();
            }
            if ((input & HSD_PAD_START) && (state == PC_MATCH_FAIL || reason != PC_NET_PEER_OK)) {
                pc_net_peer_status_clear();
                /* Retry the mode we are actually in: a direct session used to
                 * restart as public matchmaking, dropping the friend's code. */
                if (online_kind == ONLINE_KIND_DIRECT) {
                    directEntryBegin();
                } else {
                    pc_net_match_start(online_kind == ONLINE_KIND_RANKED ? PC_MATCH_RANKED :
                                       PC_MATCH_UNRANKED, NULL);
                }
            }
        }
        mnOnlineLobby_Update(&view);
        if (input & (HSD_PAD_B | PAD_CANCEL)) {
            sfxBack();
            pc_net_peer_status_clear();
            pc_net_match_stop();
            gm_ChangeGameModeAfterCurrentScene(GM_MENU);
            gm_801A4B60();
        }
        return;
    }
    pc_lan_poll();
    if (!hub_session && hdnet_hub_lan_phase != NULL) {
        vitaLanLobbyFrame(input);
        return;
    }
    state = pc_lan_state(&why);
    n = pc_lan_peers(peers, PC_LAN_MAX_PEERS);
    if (hub_session) lobbyFillViewHub(&view, state, why);
    else lobbyFillView(&view, state, why, peers, n);
    mnOnlineLobby_Update(&view);

    if (state == 2) {
        /* Both peers tick in lockstep once connected, so leaving on the
         * agreed frame puts the CSS on the same synced frame everywhere. */
        if (pc_net_frame() >= pc_lan_start_frame()) {
            *HSD_RandSeedPtr = pc_lan_seed();
            pc_log_line("lobby: entering CSS at frame %d, seed %u",
                        pc_net_frame(), pc_lan_seed());
            gm_801A4B60();
        }
        return;
    }
    if (hub_session) {
        if (input & (HSD_PAD_B | PAD_CANCEL)) {
            sfxBack();
            online_kind = ONLINE_KIND_HUB;   /* the lobby entry ends the session, leaves the room and opens the hub */
            gm_SetNextGameModeStateId(state_lobby);
            gm_801A4B60();
        } else if ((input & HSD_PAD_START) && state == 3 && hdnet_hub_launch) {
            sfxForward();   /* a failed connection: try the same room again (the paths are rebuilt) */
            if (hdnet_hub_launch(hub_what, oc_room()->code) == 0) latchRoomRules(hub_what);
        }
        return;
    }
    if (input & (HSD_PAD_B | PAD_CANCEL)) {
        sfxBack();
        pc_net_peer_status_clear();
        pc_lan_stop();
        gm_ChangeGameModeAfterCurrentScene(GM_MENU);
        gm_801A4B60();
    } else if ((input & HSD_PAD_START) && (state == 0 || state == 3) &&
               (lobbyCompatible(peers, n) || state == 3)) {
        sfxForward();
        pc_net_peer_status_clear(); /* a retry from 3 is not the last session's */
        pc_lan_start_match();
    }
#endif
}
