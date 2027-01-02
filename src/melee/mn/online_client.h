#ifndef MELEE_MN_ONLINE_CLIENT_H
#define MELEE_MN_ONLINE_CLIENT_H

/* The C interface the online screens (mnonlinehub.c and friends) talk to.
 *
 * It mirrors reports/online-api.md (melee-online HTTPS API v1) one to one, but
 * hides HTTP, threads and polling: the screens only ever
 *   - ask for something (oc_*_request / an action) and then
 *   - read the cached answer (oc_*) every frame; it never blocks.
 * Every cached view has an OcState. `OC_LOADING` shows a spinner, `OC_ERROR`
 * a one-line message (`oc_error()`), `OC_READY` the data.
 *
 * online_client_stub.c implements all of it against fake data (plausible
 * rooms, players, boards) so the screens can be built and screenshot on the
 * host harness without a network. Its functions are WEAK: the real client
 * (onlinenet) provides strong definitions of the same names and replaces the
 * stub without touching the screens. Anything the real client does not have
 * yet can simply stay on the stub.
 *
 * Strings are plain ASCII (the SIS font); names are 3-12 characters. */

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum OcState {
    OC_IDLE,    /* nothing asked yet */
    OC_LOADING, /* a request is in flight */
    OC_READY,   /* data is valid */
    OC_ERROR,   /* oc_error() says why */
} OcState;

/* Called once per frame by the screens (the stub advances its fake latency
 * here; the real client may pump held polls). Cheap, never blocks. */
void oc_tick(void);

/* The last error sentence, plain English, <= 90 chars. Valid while the state
 * that reported OC_ERROR is current. */
const char* oc_error(void);

/* ---- service status (GET /v1/status, edge-memoized: cheap) ------------- */
typedef struct OcStatus {
    OcState state;
    bool maintenance; /* everything is switched off */
    char message[96]; /* maintenance text, or "" */
    int online;
    int searching_ranked, searching_unranked, searching_ffa;
    int in_match;
    int rooms_public, rooms_open;
    uint32_t kill; /* bit per switched-off feature, OC_FEATURE_* */
} OcStatus;
enum {
    OC_FEATURE_QUICK = 1, OC_FEATURE_RANKED = 2, OC_FEATURE_ROOMS = 4,
    OC_FEATURE_FRIENDS = 8, OC_FEATURE_CHAT = 16, OC_FEATURE_SOLO = 32,
};
void oc_status_request(void);
const OcStatus* oc_status(void);

/* ---- account ----------------------------------------------------------- */
typedef struct OcAccount {
    bool registered;
    char name[16];
    char code[20]; /* connect code: KIRA#482 */
    int region;    /* bit: 1 JP 2 NA 4 EU 8 KR 16 OCE 32 SA */
    bool relay_only;
    int input_delay; /* 0 auto, else 1..6 */
    bool ping_hud;   /* corner ping/delay readout in a match */
    bool replays;    /* record .slp replays */
    int64_t rename_allowed_ms; /* 0 = now */
} OcAccount;
const OcAccount* oc_account(void);
void oc_register(const char* name); /* result: oc_op() */
void oc_rename(const char* name);
void oc_set_relay_only(bool on);
int oc_input_delay(void); /* offline-safe saved delay: 0..6, or -1 if absent/unreadable */
void oc_set_input_delay(int delay);
void oc_set_ping_hud(bool on);
void oc_set_replays(bool on);
void oc_delete_account(void);

/* The one write-type action in flight (register, rename, create room, join,
 * add friend, ...). OC_READY: it worked. OC_ERROR: oc_error(). */
OcState oc_op(void);

/* ---- profile (GET /v1/me, /v1/players/{code}) -------------------------- */
#define OC_TIER_UNRANKED (-1)
enum { OC_BRONZE, OC_SILVER, OC_GOLD, OC_PLATINUM, OC_DIAMOND, OC_MASTER, OC_GRANDMASTER, OC_TIERS };
typedef struct OcMain {
    int ch; /* external character id 0..25, -1 = none */
    int games;
    int usage_pct, win_pct;
} OcMain;
typedef struct OcProfile {
    OcState state;
    char code[20], name[16];
    int region;
    bool placed;
    int placements_left;
    int rating;  /* valid when placed */
    int tier;    /* OC_TIER_UNRANKED until placed */
    int division; /* 1..3 */
    int next_tier_rating; /* rating needed for the next tier, 0 = top */
    int peak;
    int sets, wins, losses;
    int season_wins, season_losses;
    int streak, best_streak;
    int cooldown_sec;
    OcMain mains[3];
    int h2h_wins, h2h_losses; /* vs. you, for another player's profile */
    int64_t created_ms;
} OcProfile;
/* NULL code = my own profile */
void oc_profile_request(const char* code);
const OcProfile* oc_profile(void);

typedef struct OcMatch {
    char opp_name[16];
    int my_ch, opp_ch, stage;
    int result;         /* 1 win, 0 loss, 2 draw */
    int rating_change;  /* ranked sets only, else 0 */
    int kind;           /* 0 quick, 1 ranked, 2 custom */
    int age_min;        /* minutes ago */
} OcMatch;
#define OC_MAX_MATCHES 12
typedef struct OcMatches {
    OcState state;
    int count;
    OcMatch rows[OC_MAX_MATCHES];
} OcMatches;
void oc_matches_request(void);
const OcMatches* oc_matches(void);

/* ---- rooms ------------------------------------------------------------- */
typedef enum OcMode { OC_MODE_1V1, OC_MODE_TEAMS, OC_MODE_FFA, OC_MODE_TRAINING, OC_MODE_TOURNEY, OC_MODES } OcMode;
enum { /* badges */
    OC_BADGE_UCF = 1, OC_BADGE_FROZEN = 2, OC_BADGE_STOCKS = 4, OC_BADGE_TIMED = 8,
    OC_BADGE_ITEMS = 16, OC_BADGE_TEAMS = 32,
};
typedef struct OcRoomSummary {
    char code[8]; /* K7Q-M4D */
    char name[24], host[16];
    int mode, region;
    int players, max_players, spectators, max_spectators;
    int badges;
    int ping_ms; /* -1 unknown */
    bool joinable, compatible;
} OcRoomSummary;
#define OC_MAX_ROOMS 24
typedef struct OcRooms {
    OcState state;
    int count, total;
    OcRoomSummary rows[OC_MAX_ROOMS];
} OcRooms;
typedef struct OcRoomFilter {
    int mode;   /* -1 any, else OcMode */
    int region; /* 0 any, else region bit */
    bool open_only;
} OcRoomFilter;
void oc_rooms_request(const OcRoomFilter* f);
const OcRooms* oc_rooms(void);

typedef enum OcVisibility { OC_PUBLIC, OC_PRIVATE_CODE, OC_FRIENDS } OcVisibility;
typedef enum OcRotation { OC_ROT_NONE, OC_ROT_WINNER_STAYS, OC_ROT_LOSER_ROTATES, OC_ROT_FREE_QUEUE } OcRotation;
typedef struct OcRoomCreate {
    char name[24]; /* "" = a preset name chosen by the server */
    int visibility, mode, max_players, max_spectators, rotation;
    int ruleset; /* 0 competitive 1v1, 1 casual FFA, 2 2v2 teams, 3 custom */
    int badges;
} OcRoomCreate;
void oc_room_create(const OcRoomCreate* c);         /* then oc_op(), oc_room() */
void oc_room_join(const char* code, bool spectate);
void oc_room_quick(int mode);                       /* POST /v1/quick/room */

typedef struct OcMember {
    int slot;
    char name[16], code[20];
    bool host, you, muted, ready;
    int link;  /* 0 ok, 1 quiet, 2 lost */
    int ping_ms; /* -1 unknown */
    int ch;      /* chosen character, -1 */
    bool spectator;
} OcMember;
typedef struct OcChatLine { char name[16]; char text[84]; bool system; } OcChatLine;
#define OC_MAX_MEMBERS 6
#define OC_MAX_CHAT 8
typedef struct OcRoomView {
    OcState state; /* READY while you are in a room */
    char code[8], name[24];
    int mode, visibility, rotation, max_players, max_spectators, badges;
    char ruleset_token[36]; /* the service's ruleset token; custom rooms carry the gameplay options block (hdnet_rules.h) */
    bool you_host;
    int member_count;
    OcMember members[OC_MAX_MEMBERS];
    int chat_count;
    OcChatLine chat[OC_MAX_CHAT];
    bool p2p; /* link kind to the others: direct (true) or relay */
    int rtt_ms, jitter_ms; /* the pre-match ping gate */
    bool starting; int countdown_sec;
} OcRoomView;
const OcRoomView* oc_room(void);
void oc_room_leave(void);
void oc_room_kick(int slot);
void oc_room_mute(int slot, bool on);
void oc_room_block(int slot);
void oc_room_chat_send(const char* text);
void oc_room_start(void); /* host: begin the match */

/* ---- quick play / matchmaker ------------------------------------------ */
typedef enum OcQueueMode { OC_Q_UNRANKED, OC_Q_RANKED, OC_Q_FFA } OcQueueMode;
typedef struct OcQueue {
    OcState state; /* OC_READY = a queue ticket is live */
    int mode;
    int waited_sec;
    int searching;     /* players searching in this queue */
    bool matched;      /* a room was made: oc_room() is valid */
    bool widened;      /* region widened after 20 s */
    char opponent[16];
    int cooldown_sec;  /* ranked cooldown on a 429 */
} OcQueue;
void oc_queue_start(int mode);
void oc_queue_cancel(void);
const OcQueue* oc_queue(void);

/* ---- ranked set (best of 3), stage strike / counterpick ---------------- */
typedef enum OcSetPhase { OC_SET_NONE, OC_SET_STRIKE, OC_SET_PICK, OC_SET_READY, OC_SET_DONE } OcSetPhase;
#define OC_MAX_POOL 8
typedef struct OcSet {
    OcState state;
    int phase;
    int game;       /* 1..3 */
    int wins[2];    /* you, opponent */
    bool your_turn;
    char opponent[16];
    int opp_tier, opp_rating;
    int pool[OC_MAX_POOL], pool_n; /* stage ids you may strike / pick */
    bool banned[OC_MAX_POOL];
    int stage;      /* chosen, -1 */
    int deadline_sec; /* seconds left for the strike / pick */
    int rating_change; /* after the set */
    bool you_won_set;
} OcSet;
const OcSet* oc_set(void);
void oc_set_strike(int stage);
void oc_set_pick(int stage);

/* ---- results screen: rematch / switch character / new opponent --------- */
typedef enum OcAfter { OC_AFTER_NONE, OC_AFTER_REMATCH, OC_AFTER_SWITCH, OC_AFTER_NEW } OcAfter;
typedef struct OcRematch {
    int mine, theirs; /* OcAfter */
    bool opponent_left;
    bool can_add_friend, is_friend;
    char opponent[16];
} OcRematch;
void oc_after_choose(int choice);
const OcRematch* oc_after(void);
void oc_after_add_friend(void);

/* ---- friends, presence, invites ---------------------------------------- */
typedef enum OcPresence { OC_OFFLINE, OC_ONLINE, OC_SEARCHING, OC_IN_ROOM, OC_IN_MATCH } OcPresence;
typedef struct OcFriend {
    char name[16], code[20], status[44];
    int presence, rating, tier; /* tier -1 = unranked */
    char room[8];               /* a joinable room code, or "" */
} OcFriend;
typedef struct OcInvite { char from_name[16], from_code[20], room[8]; int age_sec; } OcInvite;
#define OC_MAX_FRIENDS 64
#define OC_MAX_REQUESTS 50 /* the service keeps at most this many unanswered */
#define OC_MAX_BLOCKED 100 /* the service's block list limit */
typedef struct OcFriends {
    OcState state;
    int count;
    OcFriend friends[OC_MAX_FRIENDS];
    int request_count;
    OcFriend requests[OC_MAX_REQUESTS];
    int recent_count;
    OcFriend recent[10]; /* recently played with; status = "" */
    int invite_count;
    OcInvite invites[4];
    int blocked_count;
    OcFriend blocked[OC_MAX_BLOCKED]; /* name and code only, newest first */
    int sent_count;      /* requests sent and not answered yet; the first few names */
    char sent[4][16];
    uint32_t rev; /* increments when anything changes: toasts key off it */
} OcFriends;
void oc_friends_request(void);
const OcFriends* oc_friends(void);
void oc_friend_add(const char* code);
void oc_friend_accept(const char* code);
void oc_friend_decline(const char* code);
void oc_friend_remove(const char* code);
void oc_friend_block(const char* code);
void oc_friend_unblock(const char* code);
void oc_friend_invite(const char* code);
void oc_friend_set_status(const char* text);
/* A pending toast ("KIRA invited you to a 1v1 room"), consumed once. */
bool oc_toast_take(char* out, int out_size, char* room_out /* 8, or "" */);

/* ---- leaderboards ------------------------------------------------------ */
typedef enum OcBoardKind {
    OC_BOARD_SEASON, OC_BOARD_AROUND, OC_BOARD_FRIENDS, OC_BOARD_DAILY, OC_BOARD_WEEKLY,
    OC_BOARD_ALLTIME, OC_BOARD_TARGETS, OC_BOARD_HOMERUN, OC_BOARDS
} OcBoardKind;
typedef struct OcBoardRow {
    int rank;
    char name[16];
    int tier, rating, wins, losses; /* ladder boards */
    int value;                      /* solo boards: ms (targets) or 1/10 ft (home-run); daily: sets won */
    int ch;                         /* main character, -1 */
    bool me, friend;
} OcBoardRow;
#define OC_MAX_BOARD 50
typedef struct OcBoard {
    OcState state;
    int kind, ch;
    int count;
    int season;
    int my_rank; /* 0 = not on the board */
    int my_value;
    OcBoardRow rows[OC_MAX_BOARD];
} OcBoard;
void oc_board_request(int kind, int ch /* solo boards: character, else -1 */);
const OcBoard* oc_board(void);

/* ---- connection test --------------------------------------------------- */
enum { OC_CT_WIFI, OC_CT_CLOCK, OC_CT_SERVER, OC_CT_NAT, OC_CT_UPNP, OC_CT_RELAY, OC_CT_STEPS };
typedef enum OcStep { OC_STEP_WAIT, OC_STEP_RUN, OC_STEP_OK, OC_STEP_WARN, OC_STEP_FAIL } OcStep;
typedef struct OcConnTest {
    bool running, done;
    int step[OC_CT_STEPS];
    char detail[OC_CT_STEPS][40];
    char verdict[96]; /* the plain-English hint when done */
} OcConnTest;
void oc_conntest_start(void);
const OcConnTest* oc_conntest(void);

/* ---- misc -------------------------------------------------------------- */
/* Quick-chat banner text and a transport warning are in pc/net_chat.h; the
 * client only reports its own warnings here ("The match goes on."), consumed once. */
bool oc_notice_take(char* out, int out_size);

/* ---- additions of the second UI pass (the stub implements them; the real client may leave any of them on the stub) ---- */
/* Host: change the room's settings after it was created (same fields as oc_room_create; name "" keeps the name). oc_op() answers, oc_room() shows the result. */
void oc_room_update(const OcRoomCreate* c);
/* Past seasons: how many finished seasons the boards can show, and which one the next oc_board_request() reads (0 = the current season). */
int oc_board_seasons(void);
void oc_board_season(int season);
/* Spectator view: the match a spectator of the room is watching (valid while oc_room() says you are a spectator). */
typedef struct OcSpectate {
    OcState state;
    bool live;            /* a game is in progress (else: waiting for the next one) */
    char name[2][16];
    int ch[2];            /* characters, -1 unknown */
    int stocks[2];
    int stage;            /* external stage id, -1 unknown */
    int game, wins[2];    /* set score where there is one */
    int spectators;       /* people watching, you included */
    int delay_sec;        /* how far behind the live game the picture runs */
} OcSpectate;
const OcSpectate* oc_spectate(void);

#ifdef __cplusplus
}
#endif
#endif
