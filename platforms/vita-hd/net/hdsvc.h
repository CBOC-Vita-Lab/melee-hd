/* hdsvc: the Melee HD online service client. It implements the C interface of the online screens (contract/online_client.h, the same names the
 * screens' weak stub defines; these definitions are strong and replace the stub) on top of the vendored HTTPS stack (vlink/np_https + mbedtls on
 * the Vita, a plain HTTP client for the host harness and tests), plus the few calls the netplay layer needs.
 *
 * Threading: nothing here blocks. Every request runs on the HTTP client's own worker (np_https' thread on the Vita, one thread per request on the host);
 * oc_tick() / hdsvc_pump(), called once per frame on the game thread, only moves finished answers into the cached views. Held polls
 * (room, queue, friends) are re-issued by the library with the server's pacing hints (nextWaitSec / nextPollMs / pollScale) and give way to a
 * request that is waiting. All strings are plain ASCII/UTF-8 and copied. Service address: build-time HDSVC_URL (default https://melee.psvita.dev),
 * overridden by hdsvc_configure(); the host tests use http://127.0.0.1:PORT (http is refused on the Vita). */
#ifndef HDSVC_H
#define HDSVC_H

#include <stddef.h>
#include <stdint.h>
#include <stdbool.h>

#ifdef __cplusplus
extern "C" {
#endif

/* base_url NULL = the build's default; app_version "1.2.3" (X-Msc-App); build_hex 8-64 hex (X-Msc-Build, the build + ruleset fingerprint: rooms and the
 * matchmaker only pair equal ones); data_dir = where the account file lives ("ux0:data/melee-hd/online" style, with or without a trailing slash). Any may be NULL. */
void hdsvc_configure(const char* base_url, const char* app_version, const char* build_hex, const char* data_dir);
void hdsvc_set_build(const char* build_hex);
/* The 32 bit form of the build fingerprint hdnet checks (FNV-1a of the hex text). */
uint32_t hdsvc_build_fingerprint(void);
const char* hdsvc_build_hex(void);
void hdsvc_pump(void); /* == oc_tick() */
void hdsvc_shutdown(void); /* cancels everything, saves the account file */

/* ---- what the netplay layer reads / does -------------------------------------------------------------------------------------- */
const char* hdsvc_room_code(void);  /* the service's room this account is in, "" none (valid once oc_room() is READY) */
const char* hdsvc_match_id(void);
const char* hdsvc_room_ruleset(void);   /* the room's ruleset token (gameplay options block, hdnet_rules.h) */   /* the pending / current match id of that room, "" none */
bool hdsvc_room_is_spectator(void); /* this account is a spectator in the room */
int hdsvc_room_player_count(void);
/* Tells the service the match ended: body = hdnet_hub_result_json(); build / attempt are added. Retries by itself ("too early", transport errors).
 * Returns false when there is no match id. hdsvc_result_state(): 0 none, 1 sending, 2 sent and the service answered (final=1 when both sides agree), -1 failed. */
bool hdsvc_report_result(const char* body_json);
int hdsvc_result_state(int* final_out, int* rating_change);
/* A problem report (POST /v1/report): note (<= 400 chars), log text (scrubbed of addresses by the service as well; cut to 24000 chars), conn = a
 * one-line connection summary. 0 started, <0 not possible (no account, one running, daily limit known). hdsvc_report_state like the above. */
int hdsvc_report_problem(const char* note, const char* log, const char* conn);
int hdsvc_report_state(void);
/* The name filter of the Galaxy client: 0 = fine, 1 = refused (a stranger's name from another console is shown as the character's name instead). */
int hdsvc_name_filtered(const char* utf8);
/* Tells the client a match is running: it stops its own room polling (hdnet's transport polls the room itself) and keeps only the result report going. */
void hdsvc_set_match_active(bool on);
bool hdsvc_match_active(void); /* the netplay layer pumps the client (hdsvc_pump) every frame while this is true or a result report is going */
bool hdsvc_keep_awake_active(void); /* lock-free: true while searching in queue, inside a room, spectating, or in a match */
/* For the transport (hdnet_hub_launch): hands the account (base URL, token, app version, build) to the vendored net stack (NpNetConfigureService), returns
 * false without an account. The account's name and its two match options (relay only, input delay 0 auto / 1 2 3 4 6). */
bool hdsvc_prepare_transport(void);
const char* hdsvc_account_name(void);
/* The service's answer to the last oc_friend_add / oc_friend_accept (valid once oc_op() is READY): 1 the two are friends now, 0 a request was sent,
 * -1 none. `name` gets the other player's name. */
int hdsvc_friend_added(char* name, int cap);
/* Direct connect by connect code (POST /v1/call): the caller's private room, answered like oc_room_join (oc_op(), then oc_room()); the callee gets a toast
 * "NAME is calling you" through the friends poll and joins that room. false without an account. Hang up = oc_room_leave(). */
bool hdsvc_call(const char* code);
/* Leave the room as a DELIBERATE concede: POST /v1/rooms/{code}/leave {"forfeit":true} (oc_room_leave sends "{}"). Only for a quit the player
 * confirmed (hdnet_game_concede calls it after reporting result 5); timeouts, a peer's leave, a desync and plain backing out use oc_room_leave(). */
void hdsvc_room_forfeit(void);
void hdsvc_hangup(void);
/* The room's start press (oc_room_start of the host, seen by the guests as oc_room()->starting) is consumed when the match is launched from it; and the
 * results-screen answers (oc_after) are cleared when the next game begins. */
void hdsvc_start_consume(void);
void hdsvc_game_begin(void);
void hdsvc_account_options(int* relay_only, int* input_delay);
/* Region selector (PUT /v1/me {region: bit}): valid bits 1 JP, 2 NA, 4 EU, 8 KR, 16 OCE, 32 SA. */
void hdsvc_set_region(int region);
/* Clear a completed ranked set summary once the player leaves the Set Complete screen. */
void hdsvc_clear_set(void);
/* Silent background refresh of public rooms (keeps current rows visible while updating). */
void hdsvc_rooms_poll(int mode, int region, bool open_only);
/* Connect code of leaderboard row idx ("" when unavailable, e.g. archived/all-time boards). */
const char* hdsvc_board_code(int idx);
/* Extra room metadata parsed from GET /v1/rooms/public for row idx. */
typedef struct HdsvcRoomMeta {
    char state[16];     /* "open", "ready", "started" */
    char ruleset[36];   /* e.g. "competitive.r101010100" */
    char host_code[20]; /* e.g. "KIRA#482" */
    int rotation;       /* OcRotation */
    bool items;
    bool full;
} HdsvcRoomMeta;
bool hdsvc_room_meta(int idx, HdsvcRoomMeta* out);
bool hdsvc_room_meta_get(int idx, char* state_out, size_t state_cap, char* ruleset_out, size_t ruleset_cap,
                         char* host_code_out, size_t host_cap, int* rotation_out, bool* items_out, bool* full_out);
/* Extra recent-player metadata parsed from GET /v1/friends/recent for row idx. */
typedef struct HdsvcRecentMeta {
    int64_t last_ms;
    int games;
    int age_min;
    bool is_friend;
} HdsvcRecentMeta;
bool hdsvc_recent_meta(int idx, HdsvcRecentMeta* out);
bool hdsvc_recent_meta_get(int idx, int64_t* last_ms_out, int* games_out, int* age_min_out, bool* is_friend_out);
/* The room's lobby chat is hidden-token based (see hdsvc.cpp): oc_room_chat_send / system lines are handled inside. */

#ifdef __cplusplus
}
#endif
#endif
