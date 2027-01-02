/* hdnet: Melee HD netplay engine (deterministic lockstep, 2-4 players + spectators).
 *
 * Public C API for the UI (onlineui), the service layer (onlineserver) and the game hooks. Everything here is called
 * from the GAME THREAD (the thread that runs the scene loop); there is no internal thread. The engine is polled:
 * hdnet_poll() while in menus, and automatically from inside the per-tick hooks once a match is running.
 *
 * Layers (see reports/p1-onlinenet.md):
 *   game hooks   platforms/vita-hd/net/hdnet_game.c     pc_net_* (src/pc/net.h) for the game's scene loop
 *   engine       platforms/vita-hd/net/hdnet_core.cpp   sessions, lockstep, adaptive delay, time sync, chat, spectators
 *   transport    platforms/vita-hd/net/hdnet_tx_*.cpp   datagrams between peers: UDP (LAN / tests), VLink (Wi-Fi LAN,
 *                                                        ad hoc, internet with STUN/TURN: Galaxy's stack)
 *
 * Identity: UDP port 41200, VLink magic "MLHK"/"MLHF", ad hoc group "MLHDMP01", User-Agent "MeleeVita". */
#ifndef HDNET_H
#define HDNET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define HDNET_PORT 41200
#define HDNET_MAX_PLAYERS 4
#define HDNET_MAX_SPECTATORS 2
#define HDNET_PHRASE_COUNT 16 /* net_chat.c ids 0..15 (4 D-pad groups x 4) */
#define HDNET_TEXT_MAX 80
#define HDNET_NAME_MAX 16 /* bytes incl. NUL */
/* Gameplay fixes a match may use (melee_game_fixes). Each console adds its level to P_JOIN; the host puts the lowest of all into R_START. Both are extra
 * trailing bytes that 1.0 to 1.3 neither send nor read, so any match with one of them is level 0. A later change to what a level fixes needs a new level. */
#define HDNET_FIXES_LEVEL 1
#define HDNET_PROTO 2 /* 2: launch-fix round (wider frame checksum, P_RELAY of a gone player's inputs, sessionless beacons) */

/* Session state. */
typedef enum HdnetState {
    HDNET_IDLE = 0,     /* nothing open */
    HDNET_HOSTING,      /* host lobby open, peers may join */
    HDNET_JOINING,      /* join sent, waiting for the host's welcome */
    HDNET_LOBBY,        /* joined; waiting for the host to start */
    HDNET_READY,        /* START received/sent; call hdnet_begin() */
    HDNET_RUNNING,      /* lockstep running (frame counter counts) */
    HDNET_RECONNECTING, /* a peer went silent mid-match; waiting (up to reconnect_ms) for it to come back */
    HDNET_ENDED         /* over: see hdnet_end_reason() */
} HdnetState;

/* Why a session ended. Values 0..5 equal PC_NET_PEER_* (src/pc/net.h) on purpose. */
typedef enum HdnetEnd {
    HDNET_END_NONE = 0,
    HDNET_END_LEFT = 1,         /* the peer(s) left */
    HDNET_END_TIMEOUT = 2,      /* nobody heard for reconnect_ms */
    HDNET_END_DESYNC = 3,       /* frame checksums disagreed */
    HDNET_END_INCOMPATIBLE = 4, /* build / ruleset fingerprint or protocol differs */
    HDNET_END_RESUME = 5,       /* could not resume after an interruption */
    HDNET_END_FULL = 6,         /* the room is full */
    HDNET_END_CANCELLED = 7,    /* this console left (hdnet_leave) */
    HDNET_END_PASSCODE = 8,     /* the room asks for a code, or the code was another one */
    HDNET_END_REMOVED = 9       /* the host removed this player from the room */
} HdnetEnd;

/* Events delivered through HdnetCallbacks.on_event. */
typedef enum HdnetEvent {
    HDNET_EV_STATE = 1,        /* arg = new HdnetState */
    HDNET_EV_PEER_JOINED = 2,  /* arg = slot (spectators: 0x80 | index) */
    HDNET_EV_PEER_LEFT = 3,    /* arg = slot */
    HDNET_EV_DELAY = 4,        /* arg = new input delay in frames (this console) */
    HDNET_EV_DESYNC = 5,       /* arg = frame */
    HDNET_EV_RECONNECTING = 6, /* arg = slot that went silent */
    HDNET_EV_RECONNECTED = 7,  /* arg = slot */
    HDNET_EV_START = 8         /* the host started the match (state is HDNET_READY) */
} HdnetEvent;

typedef struct HdnetAddr {
    uint32_t ip; /* host byte order: IPv4 on the UDP transport, the virtual IP on VLink */
    uint16_t port;
} HdnetAddr;

typedef struct HdnetCallbacks {
    /* A quick-chat phrase (phrase >= 0, text NULL) or a typed line (phrase == -1). from = player slot. The text is
     * UTF-8, NUL terminated, already length-limited; the UI applies the profanity filter and the mute list. */
    void (*on_chat)(int from, int phrase, const char* text, void* ud);
    void (*on_event)(int event, int arg, void* ud);
    /* Called about every 16 ms from INSIDE a blocking wait (waiting for a peer's input, the begin barrier): the UI may
     * draw and present one frame ("Waiting for player 2...", "Reconnecting 12 s"). stalled_ms counts this wait. */
    void (*on_stall)(int stalled_ms, void* ud);
    void* ud;
} HdnetCallbacks;

typedef enum HdnetTransportKind {
    HDNET_TX_UDP = 0,   /* plain UDP (tests, same Wi-Fi by IP, ports forwarded) */
    HDNET_TX_VLINK = 1  /* Galaxy VLink: Wi-Fi LAN / ad hoc / internet (Vita builds; see hdnet_tx_vlink.cpp) */
} HdnetTransportKind;

typedef struct HdnetConfig {
    uint32_t fingerprint; /* build + gameplay ruleset; peers with another one are refused (HDNET_END_INCOMPATIBLE) */
    uint16_t port;        /* 0 = HDNET_PORT */
    const char* name;     /* display name, up to 15 bytes UTF-8 */
    int max_players;      /* host: 2..4 (default 2) */
    int max_spectators;   /* host: 0..2 */
    int delay;            /* 0 = Auto, else 1..6 (frames) */
    int reconnect_ms;     /* 0 = 30000 */
    int transport;        /* HdnetTransportKind */
    int no_auth;          /* 1 = no datagram authentication on the direct paths (tests only; env HDNET_NOAUTH=1 does the same) */
} HdnetConfig;

/* ---- lifecycle ---------------------------------------------------------------------------------------------------- */
int hdnet_init(const HdnetConfig* cfg, const HdnetCallbacks* cb); /* 0 ok, <0 error (transport down, no Wi-Fi) */
void hdnet_shutdown(void);
void hdnet_poll(void); /* once per frame in menus; cheap; also called by the engine itself during a match */

/* ---- rooms ---------------------------------------------------------------------------------------------------------
 * Host: hdnet_host() opens a lobby (HDNET_HOSTING); peers join; hdnet_host_start(seed) starts the match for everyone
 * (state -> HDNET_READY on all of them, events HDNET_EV_START). Every console then calls hdnet_begin() when it is at
 * the same logical point (the lobby's "go" moment); begin blocks (bounded, with on_stall) until all players are there and
 * then frame 0 of lockstep starts. Joining: by address (LAN / direct / VLink vip) or through a service ticket (below). */
int hdnet_host(void);
int hdnet_join(const HdnetAddr* host, int as_spectator);
/* The same with the player slot this console wants (the service's rank order, 1..3; the host grants it when free, else the lowest free slot). */
int hdnet_join_slot(const HdnetAddr* host, int as_spectator, int want_slot);
/* Room code of Same Wi-Fi / Nearby (4 digits the host shows, "" = open room): part of the direct path's key. Set before hosting or joining; a change drops every link. */
void hdnet_set_passcode(const char* code);
int hdnet_passcode_set(void);
int hdnet_host_start(uint32_t seed); /* host only; needs >= 2 players; 0 ok */
int hdnet_begin(void);               /* 0 ok, <0 failed (state HDNET_ENDED) */
void hdnet_leave(void);              /* tells the peers, ends the session (state HDNET_ENDED, reason CANCELLED) */
void hdnet_kick(int slot);           /* host only, lobby only; that console cannot come back while the room is open */
void hdnet_reset(void);              /* after an ended session: back to IDLE (clears the end reason); the transport stays up */

/* ---- queries (safe any time) ---------------------------------------------------------------------------------------- */
HdnetState hdnet_state(void);
int hdnet_end_reason(void);          /* HdnetEnd */
const char* hdnet_end_text(void);    /* plain-English sentence for the end screen ("" when none) */
int hdnet_my_slot(void);             /* 0..3 players, 0x80|n spectator, -1 none */
int hdnet_player_count(void);        /* players present in the room (lobby) or in the match */
uint32_t hdnet_seed(void);
int hdnet_fixes_level(void);         /* this match's agreed level; set with START, the same on every console until the next one */
int hdnet_slot_active(int slot);     /* 1 while this player is in the match; the same answer on every console at the same frame */
int32_t hdnet_frame(void);           /* lockstep frame about to be simulated, -1 before begin */

typedef struct HdnetPeerInfo {
    int present;
    int slot;
    int spectator;
    int connected;     /* heard within the last second */
    char name[HDNET_NAME_MAX];
    HdnetAddr addr;
    int rtt_ms;        /* -1 until measured */
    int jitter_ms;
    int loss_permille; /* inbound packet loss estimate */
} HdnetPeerInfo;
int hdnet_peer_info(int slot, HdnetPeerInfo* out); /* slot 0..3 or 0x80|n; 0 if absent */

typedef struct HdnetStats {
    int delay_setting;  /* 0 auto, else frames */
    int delay_frames;   /* in force on this console */
    int rtt_ms;         /* worst over players */
    int jitter_ms;
    int loss_permille;
    int quality;        /* 0 stable, 1 warning, 2 stalling, 3 reconnecting (pc_net_quality) */
    int32_t frame;
    uint32_t stalls;    /* ticks that had to wait for a remote input */
    uint32_t stall_ms;  /* total real time spent waiting */
    uint32_t max_stall_ms;
    uint32_t resent;    /* input frames re-sent (loss recovery) */
    uint32_t desyncs;
    uint32_t rollbacks; /* always 0 in Phase A (lockstep); reserved for Phase B */
    int lead_x100;      /* how far ahead of the slowest peer this console is, in frames x100 (time sync) */
    uint64_t bytes_tx, bytes_rx;
} HdnetStats;
void hdnet_stats(HdnetStats* out);

/* ---- input delay ---------------------------------------------------------------------------------------------------- */
void hdnet_set_delay(int setting);        /* alias of hdnet_set_manual_delay (0 = Auto, 1..6 = fixed frames) */
void hdnet_set_manual_delay(int frames);  /* 0 = Auto, 1..6 = fixed manual input delay (clamped); applies on next tick */
int hdnet_get_manual_delay(void);         /* current manual delay setting: 0 = Auto, 1..6 = fixed */

/* ---- chat (reliable channel, zero server cost) ---------------------------------------------------------------------- */
int hdnet_chat_phrase(int id);          /* 0..15; 0 ok, <0 rate-limited / not connected */
int hdnet_chat_text(const char* utf8);  /* <= 80 bytes; rate limited (1 per 700 ms) */

/* ---- same-Wi-Fi discovery (host broadcasts a beacon each second while its lobby is open) ------------------------------ */
typedef struct HdnetLanEntry {
    char name[HDNET_NAME_MAX];
    HdnetAddr addr;
    int players, max_players, spectators_ok, in_match;
    int age_ms;
    int locked;     /* the room asks for a code */
    int compatible; /* the beacon's build + ruleset fingerprint equals this console's (else joining fails with a version mismatch) */
} HdnetLanEntry;
int hdnet_lan_listen(int on);                          /* start/stop collecting beacons */
int hdnet_lan_list(HdnetLanEntry* out, int max);       /* fresh entries, newest first */

/* ---- diagnostics ----------------------------------------------------------------------------------------------------- */
/* Sanitized JSON for POST /v1/report after a desync or a bad link: counters, delay history, the last 64 frame
 * checksums, no names/addresses. Returns the length (0 when there is nothing to report). */
size_t hdnet_report_json(char* buf, size_t cap);
/* The frame of the last checksum mismatch of this session (-1 none); survives the end of the session until hdnet_reset / the next session. */
int32_t hdnet_desync_frame(void);

/* ---- service ticket (internet) -----------------------------------------------------------------------------------------
 * Implemented by hdnet_hub.cpp (see hdnet_hub.h, hdsvc.h). The ticket is {"room":"CODE","spectate":false,"name":"KIRA"}: the room the service put this
 * account in. The transport (VLink online backend: STUN, hole punching, TURN relay, keyed by the room's session key) attaches to THAT room, posts its
 * own endpoint / punch / started calls to the service, and the hub starts hdnet on top once every player has a path. <0 on a bad ticket or when
 * the transport cannot start. Update: validates a refreshed ticket of the same room (the transport polls the room itself). Outbox: always 0, there is
 * nothing for the UI's HTTPS layer to send (the calls are made by the transport). Kept for the Phase A header. */
int hdnet_ticket_open(const char* json);
int hdnet_ticket_update(const char* json);
size_t hdnet_ticket_outbox(char* buf, size_t cap);

#ifdef __cplusplus
}
#endif

#endif
