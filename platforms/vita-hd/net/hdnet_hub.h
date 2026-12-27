/* hdnet session driver ("hub"): brings a link up (internet room, same Wi-Fi, Nearby) and runs the hdnet lobby handshake on it, so a match starts
 * from a quick join, a ranked pairing, a room code, a public room, an invite, or a LAN lobby with the same few calls.
 * Everything is polled from the game thread (hdnet_hub_poll, also called by pc_lan_poll()); nothing here blocks.
 *
 * The internet case: the service (hdsvc / oc_*) has put this account in a room; hdnet_ticket_open() attaches the transport to THAT room
 * (it never creates or leaves rooms: the menus own the room's life). The transport then does STUN, hole punching, TURN relay fallback,
 * relay-only, with the keys the service minted for the room; the hub waits until every player of the room has a working path, starts
 * hdnet on top (the service's slot order maps to hdnet's: the lowest present player slot hosts) and reports the match start to the service. */
#ifndef HDNET_HUB_H
#define HDNET_HUB_H

#include "hdnet.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum HdnetLinkMode {
    HDNET_LINK_ONLINE = 0, /* the internet, through the service's room (hdnet_ticket_open) */
    HDNET_LINK_WIFI = 1,   /* same Wi-Fi (UDP broadcast discovery) */
    HDNET_LINK_ADHOC = 2   /* PS Vita ad hoc "Nearby", no router (group MLHDMP01) */
} HdnetLinkMode;

typedef enum HdnetHubState {
    HDNET_HUB_IDLE = 0,
    HDNET_HUB_CONNECTING = 1, /* link / paths / lobby handshake */
    HDNET_HUB_RUNNING = 2,    /* lockstep is running (the game may enter the CSS at hdnet_hub_start_frame()) */
    HDNET_HUB_FAILED = 3,     /* hdnet_hub_why() says why; hdnet_hub_stop() to leave */
    HDNET_HUB_READY = 4       /* link up, waiting for the other players / for Start (LAN) */
} HdnetHubState;

/* ---- configuration (before the first session) --------------------------------------------------------------------------- */
void hdnet_hub_set_fingerprint(uint32_t fp);                       /* build + ruleset; peers with another one are refused */
void hdnet_hub_set_callbacks(const HdnetCallbacks* cb);            /* on_chat / on_event / on_stall for the engine (copied) */
void hdnet_hub_set_options(int input_delay, int relay_only);       /* input delay 0 auto / 1 2 3 4 6; relay only = "Connection: Relay only" */
void hdnet_hub_set_lan_mode(int mode);                             /* HDNET_LINK_WIFI or HDNET_LINK_ADHOC for pc_lan_* */
void hdnet_hub_set_name(const char* name);

/* ---- internet: the service's session ticket ---------------------------------------------------------------------------------
 * json = {"room":"K7QM4D","spectate":false,"name":"KIRA"}  (room code from the service's room view; name = the display name sent to peers).
 * The service account itself (base URL, token, app version, build) is given to the transport by hdsvc (NpNetConfigureService).
 * <0 on a bad ticket or when the transport cannot start. hdnet_ticket_update() accepts a refreshed ticket for the same room (the transport polls
 * the room itself, so this only validates and returns 0). hdnet_ticket_outbox(): the transport posts its own endpoint / punch / started /
 * TURN calls to the service; there is never anything to send, it returns 0. Kept for the Phase A header. */
int hdnet_ticket_open(const char* json);
int hdnet_ticket_update(const char* json);
size_t hdnet_ticket_outbox(char* buf, size_t cap);

/* ---- the online screens' launch seam (gmOnline_HubLaunch) -------------------------------------------------------------------
 * what = the screens' HubLaunch value (HDNET_LAUNCH_*, same numbers as enum HubLaunch in mn/mnonlinehub.h), arg = a room / connect code.
 * UNRANKED / RANKED / FFA / ROOM: the service account is in a room (oc_room() READY: a matchmade room, a created or joined room, a spectated
 * one): the transport is attached to it and the hub starts the match as soon as every player has a path, then hdnet_hub_state() == RUNNING and
 * pc_lan_state() == 2 at hdnet_hub_start_frame() (the screens then enter the CSS as they do for LAN). LAN is the screens' own (pc_lan_start).
 * CALL (Direct Connect by code) has no service endpoint: -2. Returns 0 when the launch was taken, <0 otherwise (hdnet_hub_why() may say why). */
enum { HDNET_LAUNCH_UNRANKED = 0, HDNET_LAUNCH_RANKED = 1, HDNET_LAUNCH_FFA = 2, HDNET_LAUNCH_ROOM = 3, HDNET_LAUNCH_LAN = 4, HDNET_LAUNCH_CALL = 5 };
int hdnet_hub_launch(int what, const char* arg);

/* ---- state ------------------------------------------------------------------------------------------------------------------ */
void hdnet_hub_poll(void);
int hdnet_hub_state(void);               /* HdnetHubState */
const char* hdnet_hub_why(void);         /* one plain sentence when FAILED, else "" */
int hdnet_hub_mode(void);
int32_t hdnet_hub_start_frame(void);     /* the synced frame at which every console enters the CSS (valid when RUNNING) */
int hdnet_hub_server_slot(int engine_slot); /* the service's slot of an hdnet player slot (for result reports), -1 unknown */
int hdnet_hub_engine_slot(void);         /* this console's hdnet slot (0x80 | n for spectators), -1 */
int hdnet_hub_path_kind(void);           /* worst path to the other players: 0 unknown, 1 LAN, 2 internet P2P, 3 relay, 4 ad hoc */
const char* hdnet_hub_room(void);        /* the service's room code of the current online session, "" */
void hdnet_hub_end_game(void);           /* ends lockstep & releases room rules after a game while keeping NpNet / room paths alive for Rematch */
void hdnet_hub_stop(void);               /* leaves the hdnet session and closes the link (online: the service's room is NOT left) */

/* ---- LAN (Wi-Fi / Nearby): the game's LAN lobby calls these through pc_lan_* ------------------------------------------------- */
typedef enum HdnetLanPhase {
    HDNET_LAN_IDLE = 0,
    HDNET_LAN_LINKING = 1,
    HDNET_LAN_BROWSE = 2,
    HDNET_LAN_HOSTING = 3,
    HDNET_LAN_JOINING = 4,
    HDNET_LAN_IN_ROOM = 5,
    HDNET_LAN_RUNNING = 6,
    HDNET_LAN_FAILED = 7,
    HDNET_LAN_CLOSING = 8
} HdnetLanPhase;

int hdnet_hub_lan_open(void);            /* brings the chosen link up and lists beacons; 0 ok, <0 error */
int hdnet_hub_lan_start(void);           /* Start pressed: join a listed host, else host; if already hosting with >=2 players, begin match */
int hdnet_hub_lan_host(int max_players); /* open a local 2..4 player room immediately (broadcasts beacon) */
int hdnet_hub_lan_host_code(int max_players);     /* the same with a 4-digit code (hdnet_hub_lan_code): only consoles that type it get in */
const char* hdnet_hub_lan_code(void);             /* the code of the room this console hosts, "" = open room */
int hdnet_hub_lan_join_entry(int index); /* join the index-th discovered host from hdnet_lan_list(); a room with a code only sets code_wanted */
int hdnet_hub_lan_entry_locked(int index);        /* 1: that room asks for a code */
bool hdnet_hub_lan_code_wanted(void);             /* the room picked last (list or Direct IP) asks for a code: join_code(digits) or code_cancel() */
int hdnet_hub_lan_join_code(const char* code);
void hdnet_hub_lan_code_cancel(void);
int hdnet_hub_lan_remove_player(int index);       /* host only, before the match: index as in hdnet_hub_room_player_info */
int hdnet_hub_lan_leave_room(void);      /* leave a hosted/joined room back to discovery without closing the radio */
int hdnet_hub_lan_begin_match(void);     /* host only: start the match for all 2..4 players currently in the room */
int hdnet_hub_lan_phase(void);           /* HdnetLanPhase */
int hdnet_hub_lan_mode(void);            /* HDNET_LINK_WIFI or HDNET_LINK_ADHOC */
const char* hdnet_hub_local_ip(void);    /* dotted IPv4 address while Same Wi-Fi link is up, else "" */
int hdnet_hub_lan_entry_info(int index, char* name_out, int name_cap, char* ip_out, int ip_cap, int* players, int* max_players);
int hdnet_hub_room_player_info(int index, char* name_out, int name_cap, int* is_host, int* is_local, int* rtt_ms);
bool hdnet_hub_closing(void);            /* true while ad hoc radio teardown (P_CLOSING) is still running */
void hdnet_hub_background_pump(void);    /* cheap per-frame pump called from PADRead when P_CLOSING is active */
int hdnet_hub_keep_awake(void);          /* 1 while an online queue/room/spectate or LAN session should inhibit Vita auto-suspend */

/* ---- match report to the service ----------------------------------------------------------------------------------------------- */
/* Result codes of POST /v1/matches/{id}/result: the SERVICE's table (melee-online-server src/core/matches.js RESULT_CODES = [0, 2, 3, 4, 5]).
 * The client sends 0 (the game ended normally; winner -1 = true draw), 2 (this console detected / was told of a checksum mismatch), 4 (the link was
 * lost or the other player vanished), 5 (this player deliberately conceded, confirmed in the UI: hdnet_game_concede). 3 ("agreed draw / link replay")
 * is the service's own and is never sent by this client. */
enum HdnetResultCode {
    HDNET_RESULT_NORMAL = 0,
    HDNET_RESULT_DESYNC = 2,
    HDNET_RESULT_DRAW_REPLAY = 3,
    HDNET_RESULT_LOST = 4,
    HDNET_RESULT_CONCEDE = 5
};

typedef struct HdnetMatchResult {
    int result;            /* enum HdnetResultCode */
    int winner;            /* hdnet player slot, -1 none */
    int placements[4];     /* hdnet player slots, best first, -1 unused */
    int stocks[4], chars[4];
    int stage, frames;
    uint32_t checksum;     /* the final state checksum (hdnet_stats / the last frame checksum) */
} HdnetMatchResult;
/* Builds the service's result body (slots mapped to the service's, arrays in ascending service slot order) into buf: the JSON of
 * POST /v1/matches/{id}/result. Returns its length, 0 when there is no match. hdsvc_report_result() sends it. */
size_t hdnet_hub_result_json(const HdnetMatchResult* r, char* buf, size_t cap);

/* The local player DELIBERATELY quits / concedes (a "FORFEIT? YES" confirm in the UI; never for timeouts, a peer's leave or a desync):
 * reports result 5 for the online match in progress (only when the service's match has started and has no result from this console yet) and
 * leaves the service's room with {"forfeit":true} (hdsvc_room_forfeit). Every other way out keeps oc_room_leave(), which sends "{}". hdnet_game.c. */
void hdnet_game_concede(void);

#ifdef __cplusplus
}
#endif
#endif
