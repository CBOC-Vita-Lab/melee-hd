/* hdnet session driver, see hdnet_hub.h. Also implements the game's LAN lobby API (pc_lan_*, src/pc/net_lan.h) on hdnet, so the lobby
 * scene that melee-pc wrote for LAN play drives Same Wi-Fi / Nearby / internet-room sessions alike: Start, state 2 = lockstep running,
 * enter the CSS at pc_lan_start_frame(). */
#include "hdnet_hub.h"
#include "hdnet_internal.h"
#include "hdnet_tx.h"
#include "../../../src/pc/net_lan.h"
#include "vlink/np_glue.h"
#include "vlink/vlink.h"
#include "vlink/online/np_online.h"
#include "vlink/online/np_json.h"
#include "vlink/online/np_online_api.h"
#define friend friend_ /* OcBoardRow.friend is a C identifier; this file is C++ */
#if defined(__has_include)
#if __has_include("melee/mn/online_client.h")
#include "melee/mn/online_client.h"
#else
#include "contract/online_client.h"
#endif
#else
#include "contract/online_client.h"
#endif
#undef friend
#include "hdsvc.h"
#include "hdnet_rules.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace NpNet { bool SystemRandom(void*, void* out, size_t n); }

extern "C" {
__attribute__((weak)) bool melee_vita_is_pstv(void);
__attribute__((weak)) bool np_vita_radio_closing(void);
__attribute__((weak)) const char* hd_ime_username(void);
__attribute__((weak)) void NpLanWifiSetDirectPeer(uint32_t ip, uint16_t port);
__attribute__((weak)) void hdnet_game_session_closing(void);   /* hdnet_game.c: reports an abnormal end before the session is torn down */
__attribute__((weak)) uint32_t melee_disc_gameplay_mod_hash(void); /* disc.c: 0 for vanilla/visual-only, non-zero for Stage/Gameplay mods */
}

namespace {

enum Phase {
    P_IDLE, P_ATTACH, P_PATHS, P_HOST_LOBBY, P_JOINING, P_READY, P_RUN, P_FAIL,
    P_LAN_LINK, P_LAN_LIST, P_LAN_HOST, P_LAN_LOBBY, P_CLOSING
};

struct Hub {
    int mode = HDNET_LINK_ONLINE;
    int lan_mode = HDNET_LINK_WIFI;
    Phase ph = P_IDLE;
    char room[16] = {};
    char name[HDNET_NAME_MAX] = "Player";
    bool name_explicit = false;
    char why[128] = {};
    bool spec = false;
    uint32_t fp = 0x4d4c4844u;
    uint32_t base_fp = 0x4d4c4844u;
    bool fp_explicit = false;
    HdnetCallbacks cb = {};
    int delay = 0, relay_only = 0;
    int nplayers = 0, srv[HDNET_MAX_PLAYERS] = {-1, -1, -1, -1};
    int nspec = 0;
    int my_srv = -1, my_eng = -1;
    uint64_t t0 = 0, tnote = 0;
    int32_t start_frame = 0;
    bool started_sent = false;
    bool again = false;
    HdnetRules rules = {1, 1, {1, 1}};     /* the room's / local host's gameplay options of the match in play */
    bool rules_on = false;   /* the room was kept from the game before */
    bool lan_pressed = false;
    bool auto_start_2p = false;
    bool reopen_lan = false;
    bool direct_pending = false;
    bool radio_requested = false;
    uint32_t direct_ip = 0;
    uint16_t direct_port = 0;
    uint32_t seed = 0;
    char host_code[8] = {};     /* the code of the rooms this console opens with one: the same until somebody was removed, so friends find their way back */
    HdnetAddr last_host = {0, 0}; uint16_t last_direct = 0; bool last_was_direct = false;   /* the room of the last join, for a second try with a code */
    bool code_wanted = false;   /* that room asks for a code (hdnet_hub_lan_join_code) */
} H;

uint64_t now() { return hdnet_now_us(); }

/* Mix Stage/Gameplay mod hash into the session fingerprint so peers with identical custom stages or balance mods
 * automatically match & play in Rooms, Direct, Same Wi-Fi, and Nearby, while mismatched peers get HDNET_END_INCOMPATIBLE.
 * Pure vanilla and visual-only mods return hash 0, leaving the fingerprint 100% unchanged. */
uint32_t mix_mod_fp(uint32_t fp) {
    const uint32_t mh = melee_disc_gameplay_mod_hash ? melee_disc_gameplay_mod_hash() : 0u;
    if (mh == 0u) return fp;
    uint32_t h = fp ? fp : 2166136261u;
    for (int i = 0; i < 4; ++i) {
        h ^= (mh >> (i * 8)) & 0xFFu;
        h *= 16777619u;
    }
    if (h == 0u) h = 1u;
    if (h == fp) h ^= 1u;
    if (h == 0u) h = 2u;
    return h;
}

/* A match seed from the system RNG: a few retries, never 0 (a dead generator falls back to a clock mix; the seed is not a secret, the links are keyed
 * separately) */
uint32_t match_seed() {
    for (int tries = 0; tries < 3; tries++) {
        uint8_t r[4] = {};
        if (NpNet::SystemRandom(0, r, 4)) {
            uint32_t v = (uint32_t)r[0] | (uint32_t)r[1] << 8 | (uint32_t)r[2] << 16 | (uint32_t)r[3] << 24;
            if (v) return v;
        }
    }
    uint64_t t = hdnet_now_us();
    uint32_t v = (uint32_t)(t ^ (t >> 29)) * 2654435761u;
    hdnet_log("hdnet hub: the system RNG failed; match seed from the clock");
    return v ? v : 0x6d6c6864u;
}

/* Quick Join: the best room to join among the listed ones: same build, not full, not in a match; the most recently heard beacon wins (the LAN beacon
 * carries no signal strength; the freshest one is the host that answers best right now). -1 none. */
int best_lan_entry(const HdnetLanEntry* e, int n) {
    int best = -1;
    for (int i = 0; i < n; i++) {
        if (!e[i].compatible || e[i].in_match || e[i].locked) continue;
        if (e[i].max_players > 0 && e[i].players >= e[i].max_players) continue;
        if (best < 0 || e[i].age_ms < e[best].age_ms) best = i;
    }
    return best;
}

void rules_unlock();

void fail(const char* msg) {
    snprintf(H.why, sizeof H.why, "%s", msg);
    hdnet_log("hdnet hub: failed: %s", H.why);
    H.ph = P_FAIL;
    rules_unlock();
    hdsvc_set_match_active(false);
}

bool is_pstv_hw() {
    return melee_vita_is_pstv != nullptr && melee_vita_is_pstv();
}

void resolve_local_name() {
    if (H.name_explicit && H.name[0]) return;
    const char* cand = hdsvc_account_name();
    if (!cand || !cand[0]) cand = NpLanPlayerName();
    if ((!cand || !cand[0]) && hd_ime_username) cand = hd_ime_username();
    if (!cand || !cand[0]) {
        if (is_pstv_hw()) cand = "PS TV";
        else {
#if defined(__vita__) || defined(NP_TARGET_VITA)
            cand = "Vita";
#else
            cand = "Player";
#endif
        }
    }
    snprintf(H.name, sizeof H.name, "%s", cand);
}

bool parse_ipv4_port(const char* text, uint16_t default_port, uint32_t* out_ip, uint16_t* out_port) {
    if (!text) return false;
    while (*text == ' ' || *text == '\t' || *text == '\r' || *text == '\n') ++text;
    if (!text[0]) return false;
    char buf[64];
    snprintf(buf, sizeof buf, "%s", text);
    size_t len = strlen(buf);
    while (len > 0 && (buf[len - 1] == ' ' || buf[len - 1] == '\t' || buf[len - 1] == '\r' || buf[len - 1] == '\n'))
        buf[--len] = 0;
    if (len == 0) return false;
    uint16_t port = default_port;
    char* colon = strrchr(buf, ':');
    if (colon) {
        *colon = 0;
        char* end = nullptr;
        long p = strtol(colon + 1, &end, 10);
        if (!end || *end != 0 || p < 1 || p > 65535) return false;
        port = static_cast<uint16_t>(p);
    }
    unsigned a = 0, b = 0, c = 0, d = 0;
    char extra = 0;
    if (sscanf(buf, "%u.%u.%u.%u%c", &a, &b, &c, &d, &extra) != 4) return false;
    if (a > 255 || b > 255 || c > 255 || d > 255) return false;
    uint32_t ip = (a << 24) | (b << 16) | (c << 8) | d;
    if (ip == 0 || ip == 0xFFFFFFFFu) return false;
    if (out_ip) *out_ip = ip;
    if (out_port) *out_port = port;
    return true;
}

void json_escape(const char* src, char* dst, size_t cap) {
    if (!cap) return;
    size_t w = 0;
    if (!src) src = "";
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(src); *p && w + 1 < cap; ++p) {
        unsigned char c = *p;
        if (c == '"' || c == '\\') {
            if (w + 2 >= cap) break;
            dst[w++] = '\\';
            dst[w++] = static_cast<char>(c);
        } else if (c >= 0x20 && c != 0x7f) {
            dst[w++] = static_cast<char>(c);
        }
    }
    dst[w] = 0;
}

bool start_direct_join(uint32_t ip, uint16_t port) {
    if (VLink::Default().IsUp() && ip == VLink::Default().LocalVip()) {
        snprintf(H.why, sizeof H.why, "That is this console's own IP address.");
        return false;
    }
    H.why[0] = 0;
    if (NpLanWifiSetDirectPeer) NpLanWifiSetDirectPeer(ip, port);
    HdnetAddr host = { ip, HDNET_PORT };
    H.last_host = host; H.last_direct = port; H.last_was_direct = true;
    if (hdnet_join(&host, 0) != 0) {
        snprintf(H.why, sizeof H.why, "Could not start direct connection.");
        return false;
    }
    H.ph = P_JOINING;
    H.t0 = now();
    hdnet_log("hdnet hub: direct join %u.%u.%u.%u (udp port %u)", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255, unsigned(port));
    return true;
}

int start_lan_host_room(int max_players, bool auto_start, bool with_code = false) {
    if (H.ph != P_LAN_LIST) return -1;
    if (with_code && !H.host_code[0]) {
        uint32_t r = 0;
        do { if (!NpNet::SystemRandom(0, &r, sizeof r)) { snprintf(H.why, sizeof H.why, "Could not open room."); return -1; } } while (r >= 4294960000u);
        snprintf(H.host_code, sizeof H.host_code, "%04u", (unsigned)(r % 10000u));
        if (const char* e = HDNET_DEVENV("HDNET_TEST_ROOM_CODE")) snprintf(H.host_code, sizeof H.host_code, "%.4s", e);
    }
    hdnet_set_passcode(with_code ? H.host_code : "");
    H.code_wanted = false;
    if (max_players < 2) max_players = 2;
    if (max_players > HDNET_MAX_PLAYERS) max_players = HDNET_MAX_PLAYERS;
    H.nplayers = max_players;
    H.auto_start_2p = auto_start;
    H.why[0] = 0;
    if (hdnet_state() != HDNET_IDLE) hdnet_reset();
    if (hdnet_host() != 0) {
        snprintf(H.why, sizeof H.why, "Could not open room.");
        return -1;
    }
    /* B12 / B4 / B8: publish host's gameplay options (with frozen_stadium=1 & unlock_all=1 forced) in R_WELCOME / R_START. */
    hdnet_rules_local(&H.rules);
    hdnet_rules_enforce_net(&H.rules);
    hdnet_core_set_session_rules(&H.rules);
    H.ph = P_LAN_HOST;
    H.t0 = now();
    hdnet_log("hdnet hub: hosting a local room (up to %d players%s)", max_players, with_code ? ", with a code" : "");
    return 0;
}

int begin_lan_host_match() {
    if (H.ph != P_LAN_HOST || hdnet_player_count() < 2) return -1;
    H.nplayers = hdnet_player_count();
    H.seed = match_seed();
    if (hdnet_host_start(H.seed) == 0) {
        H.ph = P_READY;
        return 0;
    }
    fail("The match could not be started.");
    return -1;
}

HdnetConfig make_cfg() {
    HdnetConfig c;
    memset(&c, 0, sizeof c);
    c.fingerprint = H.fp;
    c.name = H.name;
    c.transport = HDNET_TX_VLINK;
    c.delay = H.delay;
    c.reconnect_ms = 30000;
    c.max_players = H.nplayers < 2 ? 2 : H.nplayers;
    c.max_spectators = 0; /* B16: spectators disabled for v1.0 */
    return c;
}

/* the room's gameplay options pin the simulation on this console for the match (options.c / widescreen.c); absent in builds without them */
extern "C" __attribute__((weak)) void melee_options_net_lock(int ucf, int widescreen_wide, int frozen_stadium, int unlock_all);
extern "C" __attribute__((weak)) void melee_options_net_unlock(void);
void rules_lock(const HdnetRules* r) {
    if (melee_options_net_lock) melee_options_net_lock(r->ucf, r->wide, 1, 1);
}
void rules_unlock() {
    if (H.rules_on && melee_options_net_unlock) melee_options_net_unlock();
    H.rules_on = false;
}

/* The room as the transport sees it: players 0..3, spectators 4..5 (service slots). */
void read_room(int* connected_all, uint32_t vips[6]) {
    H.nplayers = 0; H.nspec = 0;
    for (int i = 0; i < HDNET_MAX_PLAYERS; ++i) H.srv[i] = -1;
    int allc = 1;
    for (int s = 0; s < 6; s++) {
        unsigned int vip = 0; char nm[16]; int con = 0;
        if (!NpNetSlotInfo(s, &vip, nm, sizeof nm, &con)) { vips[s] = 0; continue; }
        vips[s] = vip;
        if (s < 4) { H.srv[H.nplayers++] = s; } else H.nspec++;
        if (!con && s != NpNetMySlot()) {
            /* spectators connect to the players only; players to everybody: a missing path matters when it is between this console and a player,
             * or between two players (every player needs the others' inputs) */
            bool needed = s < 4 || (NpNetMySlot() >= 4 ? false : true);
            if (s >= 4 && NpNetMySlot() < 4) needed = false; /* a spectator joining later does not hold the match back */
            if (needed) allc = 0;
        }
    }
    *connected_all = allc;
}

void rank_slots(uint32_t vips[6]) {
    H.my_srv = NpNetMySlot();
    H.my_eng = -1;
    if (H.my_srv >= 4) { H.my_eng = 0x80 | (H.my_srv - 4); return; }
    for (int i = 0; i < H.nplayers; i++) if (H.srv[i] == H.my_srv) H.my_eng = i;
    (void)vips;
}

void begin_run() {
    /* B12 / B4 / B8: lock agreed simulation options on every LAN/Nearby console (and re-enforce frozen+unlock). */
    if (H.mode != HDNET_LINK_ONLINE) {
        HdnetRules r;
        if (!hdnet_core_get_session_rules(&r)) hdnet_rules_default(&r);
        hdnet_rules_enforce_net(&r);
        H.rules = r;
        H.rules_on = true;
        hdnet_log("hdnet rules: local match -> ucf %d wide %d frozen %d unlock %d",
                  (int) r.ucf, (int) r.wide, (int) r.opt[0], (int) r.opt[1]);
        rules_lock(&H.rules);
    }
    if (hdnet_begin() != 0) {
        rules_unlock();
        hdsvc_set_match_active(false);
        fail(hdnet_end_text()[0] ? hdnet_end_text() : "The match could not start.");
        return;
    }
    H.start_frame = hdnet_frame() + 30;
    H.ph = P_RUN;
    hdnet_log("hdnet hub: running, engine slot %d, start frame %d", hdnet_my_slot(), H.start_frame);
    if (H.mode == HDNET_LINK_ONLINE && !H.spec && !H.started_sent) {
        H.started_sent = true;
        if (NpNet::OnlineNet* n = NpNetController()) if (NpNet::Signal* sg = n->GetSignal()) { if (H.again) sg->NextMatch(); else sg->Started(); }   /* POST /v1/rooms/{code}/started (the second call is the next game of a kept room; the first one only sends once) */
    }
}

void poll_online() {
    uint64_t t = now();
    int rc = NpLanRadioPoll(0);
    if (rc < 0 && H.ph != P_FAIL) {
        const char* e = NpNetError();
        fail(e && e[0] ? e : "The online connection failed.");
        return;
    }
    switch (H.ph) {
    case P_ATTACH:
    case P_PATHS: {
        if (NpNetMySlot() < 0) { if (t - H.t0 > 30000000ull) fail("The online service did not answer."); return; }
        uint32_t vips[6]; int allc = 0;
        read_room(&allc, vips);
        rank_slots(vips);
        H.ph = P_PATHS;
        if (H.nplayers < 2 && !H.spec) { if (t - H.t0 > 60000000ull) fail("Nobody else joined the room."); return; }
        if (H.nplayers < 1 || H.srv[0] < 0) {
            if (t - H.t0 > 60000000ull) fail("No host in the room.");
            return;
        }
        if (!allc) { if (t - H.t0 > 60000000ull) fail("Could not reach the other players. Try the relay (Settings, Connection: Relay only)."); return; }
        HdnetConfig c = make_cfg();
        if (hdnet_init(&c, H.cb.on_event || H.cb.on_chat || H.cb.on_stall ? &H.cb : NULL) != 0) { fail("The network link could not be opened."); return; }
        if (!H.spec && H.my_eng == 0) {
            hdnet_host();
            hdnet_core_set_session_rules(&H.rules);
            H.ph = P_HOST_LOBBY;
        } else {
            HdnetAddr host = { vips[H.srv[0]], HDNET_PORT };
            hdnet_join_slot(&host, H.spec, H.my_eng);
            H.ph = P_JOINING;
        }
        H.t0 = t;
        break;
    }
    case P_HOST_LOBBY: {
        hdnet_poll();
        if (hdnet_player_count() >= H.nplayers) {
            H.seed = match_seed();
            if (hdnet_host_start(H.seed) == 0) H.ph = P_READY; else fail("The match could not be started.");
        } else if (t - H.t0 > 40000000ull) fail("A player did not arrive in time.");
        else if (hdnet_state() == HDNET_ENDED) fail(hdnet_end_text());
        break;
    }
    case P_JOINING: {
        hdnet_poll();
        if (hdnet_state() == HDNET_READY) H.ph = P_READY;
        else if (hdnet_state() == HDNET_ENDED) fail(hdnet_end_text()[0] ? hdnet_end_text() : "Could not join the match.");
        else if (t - H.t0 > 45000000ull) fail("The host did not answer.");
        break;
    }
    default: break;
    }
}

void poll_lan() {
    uint64_t t = now();
    switch (H.ph) {
    case P_LAN_LINK: {
        /* Pump the Vita ad-hoc radio / Wi-Fi link state machine every frame before VlinkTx exists. */
        H.radio_requested = true;
        NpNetFrame();
        int rc = NpLanRadioPoll(1);
        if (rc < 0) { const char* w = ""; NpLanRadioFailKind(&w); fail(w && w[0] ? w : "The local link could not be opened."); return; }
        if (rc != 2) { if (t - H.t0 > 75000000ull) fail("The local link did not come up."); return; }
        H.nplayers = HDNET_MAX_PLAYERS;
        resolve_local_name();
        HdnetConfig c = make_cfg();
        c.max_players = HDNET_MAX_PLAYERS;
        c.max_spectators = 0;
        if (hdnet_init(&c, H.cb.on_event || H.cb.on_chat || H.cb.on_stall ? &H.cb : NULL) != 0) { fail("The network link could not be opened."); return; }
        hdnet_lan_listen(1);
        H.ph = P_LAN_LIST;
        if (H.direct_pending) {
            H.direct_pending = false;
            start_direct_join(H.direct_ip, H.direct_port);
        }
        break;
    }
    case P_LAN_LIST:
        hdnet_poll();
        if (VLink::Default().IsLost()) {
            hdnet_shutdown();
            fail(H.mode == HDNET_LINK_ADHOC ? "Nearby connection lost." : "Wi-Fi connection lost.");
            return;
        }
        if (H.lan_pressed && hdnet_state() == HDNET_IDLE) {
            H.lan_pressed = false;
            HdnetLanEntry e[PC_LAN_MAX_PEERS];
            int n = hdnet_lan_list(e, PC_LAN_MAX_PEERS);
            int pick = best_lan_entry(e, n);
            if (pick >= 0) {
                H.why[0] = 0;
                hdnet_set_passcode("");
                hdnet_join(&e[pick].addr, 0);
                H.ph = P_JOINING;
                H.t0 = t;
            } else {
                start_lan_host_room(HDNET_MAX_PLAYERS, true);
            }
        }
        break;
    case P_LAN_HOST:
        hdnet_poll();
        if (VLink::Default().IsLost()) {
            hdnet_shutdown();
            fail(H.mode == HDNET_LINK_ADHOC ? "Nearby connection lost." : "Wi-Fi connection lost.");
            return;
        }
        if (const char* e = HDNET_DEVENV("HDNET_TEST_AUTOSTART"))   /* harness: START by itself with that many players in the room */
            if (atoi(e) > 1 && hdnet_player_count() >= atoi(e)) { begin_lan_host_match(); break; }
        if (H.auto_start_2p && hdnet_player_count() >= 2) {
            H.auto_start_2p = false;
            begin_lan_host_match();
        } else if (hdnet_state() == HDNET_ENDED) {
            fail(hdnet_end_text()[0] ? hdnet_end_text() : "The room closed.");
        }
        break;
    case P_JOINING:
        hdnet_poll();
        if (VLink::Default().IsLost()) {
            if (NpLanWifiSetDirectPeer) NpLanWifiSetDirectPeer(0, 0);
            hdnet_shutdown();
            fail(H.mode == HDNET_LINK_ADHOC ? "Nearby connection lost." : "Wi-Fi connection lost.");
            return;
        }
        if (hdnet_state() == HDNET_READY) {
            H.ph = P_READY;
        } else if (hdnet_state() == HDNET_LOBBY) {
            H.why[0] = 0;
            H.ph = P_LAN_LOBBY;
        } else if (hdnet_state() == HDNET_ENDED) {
            const char* et = hdnet_end_text();
            snprintf(H.why, sizeof H.why, "%s", et && et[0] ? et : "Could not join the room.");
            if (hdnet_end_reason() == HDNET_END_PASSCODE) {
                H.code_wanted = true;
                if (!hdnet_passcode_set()) H.why[0] = 0;   /* it asks for one: nothing went wrong yet */
            }
            if (NpLanWifiSetDirectPeer) NpLanWifiSetDirectPeer(0, 0);
            hdnet_reset();
            hdnet_lan_listen(1);
            H.ph = P_LAN_LIST;
        } else if (t - H.t0 > 12000000ull) {
            snprintf(H.why, sizeof H.why, "Host did not answer - check same Wi-Fi (no guest/client isolation).");
            if (NpLanWifiSetDirectPeer) NpLanWifiSetDirectPeer(0, 0);
            hdnet_reset();
            hdnet_lan_listen(1);
            H.ph = P_LAN_LIST;
        }
        break;
    case P_LAN_LOBBY:
        hdnet_poll();
        if (VLink::Default().IsLost()) {
            hdnet_shutdown();
            fail(H.mode == HDNET_LINK_ADHOC ? "Nearby connection lost." : "Wi-Fi connection lost.");
            return;
        }
        if (hdnet_state() == HDNET_READY) {
            H.ph = P_READY;
        } else if (hdnet_state() == HDNET_ENDED) {
            const char* et = hdnet_end_text();
            snprintf(H.why, sizeof H.why, "%s", et && et[0] ? et : "The host closed the room.");
            if (NpLanWifiSetDirectPeer) NpLanWifiSetDirectPeer(0, 0);
            hdnet_reset();
            hdnet_lan_listen(1);
            H.ph = P_LAN_LIST;
        }
        break;
    default: break;
    }
}

} // namespace

extern "C" {

void hdnet_hub_set_fingerprint(uint32_t fp) { H.base_fp = fp; H.fp = mix_mod_fp(fp); H.fp_explicit = true; }
void hdnet_hub_set_callbacks(const HdnetCallbacks* cb) { if (cb) H.cb = *cb; else memset(&H.cb, 0, sizeof H.cb); }
void hdnet_hub_set_options(int d, int r) { H.delay = d; H.relay_only = r; NpNetSetRelayOnly(r); }
void hdnet_hub_set_lan_mode(int m) { H.lan_mode = m == HDNET_LINK_ADHOC ? HDNET_LINK_ADHOC : HDNET_LINK_WIFI; }
void hdnet_hub_set_name(const char* n) {
    if (n && n[0]) {
        snprintf(H.name, sizeof H.name, "%s", n);
        H.name_explicit = true;
    } else {
        H.name_explicit = false;
        resolve_local_name();
    }
}

/* The link mode the vendored stack asks for (vlink_vita.cpp, np_glue.cpp). */
int NpMenuLinkMode(void) { return H.mode == HDNET_LINK_ONLINE ? kNpMenuOnline : (H.lan_mode == HDNET_LINK_ADHOC ? kNpMenuNearby : kNpMenuWifi); }

int hdnet_ticket_open(const char* json) {
    if (!json) return -1;
    NpNet::Json d;
    if (!d.Parse(json, strlen(json))) return -1;
    int r = d.Root();
    const std::string& room = d.GetStr(r, "room");
    if (room.empty() || room.size() > 12) return -2;
    for (char ch : room) if (!((ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') || ch == '-')) return -2;
    bool spec = d.GetBool(r, "spectate", false);
    if (spec) {
        fail("Spectating is not available in this version.");
        return -2;
    }
    const std::string& nm = d.GetStr(r, "name");
    if (!nm.empty()) hdnet_hub_set_name(nm.c_str());
    /* the same room again (the next game of a set, a rematch): keep the paths, only hdnet starts over */
    bool same = H.ph != P_FAIL && NpNetActive() && !strcmp(H.room, room.c_str()) &&
                H.spec == spec && NpNetPhase() == NpNet::OnlineNet::READY;
    if (hdnet_state() != HDNET_IDLE) hdnet_shutdown();
    H.mode = HDNET_LINK_ONLINE;
    snprintf(H.room, sizeof H.room, "%s", room.c_str());
    H.spec = spec;
    H.why[0] = 0;
    H.started_sent = false;
    H.again = same;
    H.t0 = now();
    if (!same) {
        if (NpNetActive()) NpNetLeave();
        NpNetSetRelayOnly(H.relay_only);
        if (!NpNetAttach(room.c_str(), spec ? 1 : 0, H.name)) { fail("The online room could not be opened."); return -3; }
    }
    H.ph = P_ATTACH;
    hdnet_log("hdnet hub: ticket for room %s (%s)", H.room, spec ? "spectator" : "player");
    return 0;
}

int hdnet_ticket_update(const char* json) {
    if (!json) return -1;
    NpNet::Json d;
    if (!d.Parse(json, strlen(json))) return -1;
    const std::string& room = d.GetStr(d.Root(), "room");
    return !room.empty() && !strcmp(room.c_str(), H.room) ? 0 : -2;
}
size_t hdnet_ticket_outbox(char*, size_t) { return 0; }

int hdnet_hub_launch(int what, const char* arg) {
    if (what == HDNET_LAUNCH_LAN) return -1;       /* the screens' LAN flow: pc_lan_start */
    if (what == HDNET_LAUNCH_CALL) {
        /* Direct connect: the service opens (or finds) the private room of the call (POST /v1/call); the match then starts through the room like any
         * private room (the caller hosts and starts it when the callee has answered; the callee launches on oc_room()->starting). NULL = hang up. */
        if (!arg || !arg[0]) { hdsvc_hangup(); return 0; }
        if (!hdsvc_prepare_transport()) { snprintf(H.why, sizeof H.why, "Register an online name first."); return -4; }
        return hdsvc_call(arg) ? 0 : -3;
    }
    if (what < HDNET_LAUNCH_UNRANKED || what > HDNET_LAUNCH_ROOM) return -1;
    if ((what == HDNET_LAUNCH_RANKED || what == HDNET_LAUNCH_UNRANKED || what == HDNET_LAUNCH_FFA) &&
        melee_disc_gameplay_mod_hash && melee_disc_gameplay_mod_hash() != 0u) {
        snprintf(H.why, sizeof H.why, "Gameplay/stage mods active: remove them from mods/ for Ranked & Quick Join");
        hdnet_log("hdnet hub: launch %d blocked (gameplay/stage mods active, hash=0x%08x)", what, melee_disc_gameplay_mod_hash());
        return -5;
    }
    const char* room = hdsvc_room_code();
    if (!room || !room[0]) { snprintf(H.why, sizeof H.why, "You are not in a room."); return -3; }
    if (!hdsvc_prepare_transport()) { snprintf(H.why, sizeof H.why, "Register an online name first."); return -4; }
    int relay = 0, delay = 0;
    hdsvc_account_options(&relay, &delay);
    {   /* the ROOM'S gameplay options decide, not this console's settings; they are part of the fingerprint.
         * B4 / B8: force frozen_stadium = 1 and unlock_all = 1 unconditionally AFTER parsing the room token! */
        HdnetRules r;
        int carried = hdnet_rules_parse(hdsvc_room_ruleset(), &r);
        hdnet_rules_enforce_net(&r);
        if (what == HDNET_LAUNCH_RANKED) r.wide = 0;   /* Ranked keeps the GameCube offscreen/magnifier test (4:3 sim); the picture stays 16:9 */
        if (what == HDNET_LAUNCH_ROOM) {
            const OcRoomView* rv = oc_room();
            if (rv && rv->state == OC_READY) {
                unsigned char mf = 0;
                if ((rv->badges & OC_BADGE_TIMED) && !(rv->badges & OC_BADGE_STOCKS)) mf |= HDNET_MATCH_TIMED;
                if (rv->badges & OC_BADGE_ITEMS) mf |= HDNET_MATCH_ITEMS;
                if (rv->mode == OC_MODE_TEAMS || (rv->badges & OC_BADGE_TEAMS)) mf |= HDNET_MATCH_TEAMS;
                r.match_flags = mf;
            }
        }
        H.rules = r; H.rules_on = true;
        HdnetRules mine;
        hdnet_rules_local(&mine);
        hdnet_log("hdnet rules: room '%s' -> ucf %d wide %d frozen %d unlock %d flags 0x%x (%s; this console's own settings %d %d %d %d)",
                  hdsvc_room_ruleset(), (int) r.ucf, (int) r.wide, (int) r.opt[0], (int) r.opt[1], (unsigned) r.match_flags,
                  carried ? "carried by the room" : "defaults",
                  (int) mine.ucf, (int) mine.wide, (int) mine.opt[0], (int) mine.opt[1]);
        rules_lock(&r);
        H.fp = mix_mod_fp(hdnet_rules_fp(hdsvc_build_fingerprint(), &r));
        if (melee_disc_gameplay_mod_hash) {
            const uint32_t mh = melee_disc_gameplay_mod_hash();
            if (mh != 0u) hdnet_log("hdnet hub: gameplay/stage mod hash 0x%08x mixed into room fingerprint 0x%08x", mh, H.fp);
        }
    }
    hdnet_hub_set_options(delay, relay);
    char room_esc[40], name_esc[48], json[192];
    json_escape(room, room_esc, sizeof room_esc);
    json_escape(hdsvc_account_name(), name_esc, sizeof name_esc);
    int jlen = snprintf(json, sizeof json, "{\"room\":\"%s\",\"spectate\":%s,\"name\":\"%s\"}",
                        room_esc, hdsvc_room_is_spectator() ? "true" : "false", name_esc);
    if (jlen <= 0 || (size_t)jlen >= sizeof json) { rules_unlock(); return -2; }
    hdsvc_set_match_active(true);
    int rc = hdnet_ticket_open(json);
    if (rc != 0) { hdsvc_set_match_active(false); rules_unlock(); }
    return rc;
}

void hdnet_hub_poll(void) {
    switch (H.ph) {
    case P_IDLE: case P_FAIL: return;
    case P_CLOSING: {
        NpNetFrame();
        const bool still = np_vita_radio_closing != nullptr && np_vita_radio_closing();
        if (!still || now() - H.t0 > 10000000ull) {
            if (still) hdnet_log("hdnet hub: ad hoc teardown safety timeout reached");
            if (H.reopen_lan) {
                H.reopen_lan = false;
                H.mode = H.lan_mode;
                H.fp = mix_mod_fp(H.fp_explicit ? H.base_fp : hdsvc_build_fingerprint());
                H.why[0] = 0;
                H.ph = P_LAN_LINK;
                H.t0 = now();
            } else {
                H.ph = P_IDLE;
            }
        }
        return;
    }
    case P_ATTACH: case P_PATHS: case P_HOST_LOBBY: poll_online(); break;
    case P_JOINING: if (H.mode == HDNET_LINK_ONLINE) poll_online(); else poll_lan(); break;
    case P_LAN_LINK: case P_LAN_LIST: case P_LAN_HOST: case P_LAN_LOBBY: poll_lan(); break;
    case P_READY:
        hdnet_poll();
        if (hdnet_state() == HDNET_READY) begin_run();
        else if (hdnet_state() == HDNET_ENDED) fail(hdnet_end_text()[0] ? hdnet_end_text() : "The match ended before it began.");
        break;
    case P_RUN:
        if (H.mode == HDNET_LINK_ONLINE) NpNetFrame();
        if (hdnet_state() == HDNET_ENDED) {
            if (hdnet_end_reason() == HDNET_END_CANCELLED) H.ph = P_IDLE;
            else { snprintf(H.why, sizeof H.why, "%s", hdnet_end_text()); H.ph = P_FAIL; }
        }
        break;
    }
    if (H.ph == P_RUN && hdnet_state() == HDNET_RUNNING) hdnet_poll();
}

int hdnet_hub_state(void) {
    switch (H.ph) {
    case P_IDLE: return HDNET_HUB_IDLE;
    case P_FAIL: return HDNET_HUB_FAILED;
    case P_RUN: return HDNET_HUB_RUNNING;
    case P_LAN_LIST: case P_LAN_HOST: case P_LAN_LOBBY: return HDNET_HUB_READY;
    default: return HDNET_HUB_CONNECTING;
    }
}
const char* hdnet_hub_why(void) { return H.why; }
int hdnet_hub_mode(void) { return H.mode; }
int32_t hdnet_hub_start_frame(void) { return H.start_frame; }
int hdnet_hub_engine_slot(void) { return H.my_eng; }
const char* hdnet_hub_room(void) { return H.mode == HDNET_LINK_ONLINE ? H.room : ""; }
int hdnet_hub_server_slot(int e) {
    if (e >= 0 && e < H.nplayers) return H.srv[e];
    if (e >= 0x80) return 4 + (e & 0x7f);
    return -1;
}
int hdnet_hub_path_kind(void) {
    int worst = 0;
    for (int i = 0; i < HDNET_MAX_PLAYERS; i++) {
        HdnetPeerInfo pi;
        if (i == hdnet_my_slot() || !hdnet_peer_info(i, &pi)) continue;
        int k = H.mode == HDNET_LINK_ADHOC ? 4 : H.mode == HDNET_LINK_WIFI ? 1 : 0;
        if (H.mode == HDNET_LINK_ONLINE) {
            NpNet::OnlineInfo info; NpNetGetInfo(&info);
            for (int s = 0; s < NpNet::kMaxSlots; s++)
                if (info.peers[s].present && info.peers[s].state == NpNet::Peer::CONNECTED && (int)info.peers[s].slot == H.srv[i < H.nplayers ? i : 0])
                    k = info.peers[s].pathKind == NpNet::CAND_RELAY ? 3 : (info.peers[s].pathKind == NpNet::CAND_LOCAL ? 1 : 2);
        }
        if (k > worst) worst = k;
    }
    return worst;
}

/* the game's own (local) options that change the simulation: the weak hook is replaced by the options screen of the controls work; until then UCF is on
 * (HDNET_RULE_UCF=0 / 1 overrides it for the harness) */
extern "C" __attribute__((weak)) void melee_net_local_rules(HdnetRules* out) { hdnet_rules_default(out); }
extern "C" void hdnet_hub_rules_release(void);
extern "C" void hdnet_rules_local(HdnetRules* out) {
    melee_net_local_rules(out);
    if (const char* e = HDNET_DEVENV("HDNET_RULE_UCF")) out->ucf = (unsigned char) (atoi(e) != 0);
    const char* role = HDNET_DEVENV("HDNET_TEST_ROLE");   /* harness: different local settings per console */
    if (role && !strcmp(role, "host")) { if (const char* e = HDNET_DEVENV("HDNET_RULE_UCF_HOST")) out->ucf = (unsigned char) (atoi(e) != 0); }
    if (role && !strcmp(role, "join")) { if (const char* e = HDNET_DEVENV("HDNET_RULE_UCF_JOIN")) out->ucf = (unsigned char) (atoi(e) != 0); }
    if (const char* e = HDNET_DEVENV("HDNET_RULE_WIDE")) out->wide = (unsigned char) (atoi(e) != 0);
    if (role && !strcmp(role, "host")) { if (const char* e = HDNET_DEVENV("HDNET_RULE_WIDE_HOST")) out->wide = (unsigned char) (atoi(e) != 0); }
    if (role && !strcmp(role, "join")) { if (const char* e = HDNET_DEVENV("HDNET_RULE_WIDE_JOIN")) out->wide = (unsigned char) (atoi(e) != 0); }
    if (const char* e = HDNET_DEVENV("HDNET_RULE_FROZEN")) out->opt[0] = (unsigned char) (atoi(e) != 0);
    if (role && !strcmp(role, "host")) { if (const char* e = HDNET_DEVENV("HDNET_RULE_FROZEN_HOST")) out->opt[0] = (unsigned char) (atoi(e) != 0); }
    if (role && !strcmp(role, "join")) { if (const char* e = HDNET_DEVENV("HDNET_RULE_FROZEN_JOIN")) out->opt[0] = (unsigned char) (atoi(e) != 0); }
    if (const char* e = HDNET_DEVENV("HDNET_RULE_UNLOCK")) out->opt[1] = (unsigned char) (atoi(e) != 0);
    if (role && !strcmp(role, "host")) { if (const char* e = HDNET_DEVENV("HDNET_RULE_UNLOCK_HOST")) out->opt[1] = (unsigned char) (atoi(e) != 0); }
    if (role && !strcmp(role, "join")) { if (const char* e = HDNET_DEVENV("HDNET_RULE_UNLOCK_JOIN")) out->opt[1] = (unsigned char) (atoi(e) != 0); }
}
/* the options of the online match in play (the room's), or NULL: then the game uses its own settings */
extern "C" const HdnetRules* hdnet_rules_active(void) { return H.rules_on ? &H.rules : NULL; }
extern "C" void hdnet_hub_rules_release(void) { rules_unlock(); }

void hdnet_hub_end_game(void) {
    if (hdnet_game_session_closing) hdnet_game_session_closing();
    hdnet_shutdown();
    hdnet_hub_rules_release();
    hdsvc_set_match_active(false);
    if (H.ph == P_RUN || H.ph == P_READY) H.ph = P_IDLE;
}

void hdnet_hub_stop(void) {
    if (hdnet_game_session_closing) hdnet_game_session_closing();
    rules_unlock();
    hdsvc_set_match_active(false);
    hdnet_shutdown();
    VLink::Default().Stop();
    if (NpLanWifiSetDirectPeer) NpLanWifiSetDirectPeer(0, 0);
    H.fp = mix_mod_fp(H.base_fp);
    H.room[0] = 0;
    H.why[0] = 0;
    H.lan_pressed = false;
    H.auto_start_2p = false;
    H.direct_pending = false;
    H.reopen_lan = false;
    H.code_wanted = false;
    hdnet_set_passcode("");
    if (H.mode == HDNET_LINK_ONLINE) {
        if (NpNetActive()) NpNetLeave();
        H.radio_requested = false;
        H.ph = P_IDLE;
        return;
    }
    if (H.radio_requested) {
        H.radio_requested = false;
        NpLanRadioStop();
    }
    if (np_vita_radio_closing != nullptr && np_vita_radio_closing()) {
        if (H.ph != P_CLOSING) {
            H.ph = P_CLOSING;
            H.t0 = now();
            hdnet_log("hdnet hub: pumping ad hoc radio teardown (P_CLOSING)");
        }
        return;
    }
    H.ph = P_IDLE;
}

bool hdnet_hub_closing(void) {
    return H.ph == P_CLOSING;
}

void hdnet_hub_background_pump(void) {
    if (H.ph == P_CLOSING) hdnet_hub_poll();
    else if (H.ph == P_IDLE && H.mode == HDNET_LINK_ONLINE && NpNetActive()) NpNetFrame(); /* C20: keep P2P paths alive on REMATCH panel */
}

int hdnet_hub_keep_awake(void) {
    const Phase ph = __atomic_load_n(&H.ph, __ATOMIC_ACQUIRE);
    if (ph != P_IDLE && ph != P_FAIL && ph != P_CLOSING) return 1;
    return hdsvc_keep_awake_active() ? 1 : 0;
}

int hdnet_hub_lan_open(void) {
    resolve_local_name();
    if (H.lan_mode == HDNET_LINK_ADHOC && is_pstv_hw()) {
        H.mode = HDNET_LINK_ADHOC;
        H.reopen_lan = false;
        fail("PS TV has no Ad-Hoc Wi-Fi. Use Same Wi-Fi (LAN) or Online.");
        return -1;
    }
    if (H.ph == P_CLOSING) {
        /* Re-entered Nearby or Same Wi-Fi while the previous ad-hoc close is finishing: queue cleanly. */
        H.reopen_lan = true;
        return 0;
    }
    if (H.ph != P_IDLE && H.ph != P_FAIL) return 0;
    if (H.mode == HDNET_LINK_ONLINE && NpNetActive()) return 0;   /* an online session owns the link (a hub launch): nothing to open */
    if (H.ph == P_FAIL) hdnet_shutdown(); /* D30: tear down old session before re-entering P_LAN_LINK so VlinkTx::close() doesn't kill the new socket */
    H.mode = H.lan_mode;
    H.fp = mix_mod_fp(H.fp_explicit ? H.base_fp : hdsvc_build_fingerprint()); /* B12: check Melee HD build/app + gameplay mod fingerprint on LAN/Nearby */
    if (melee_disc_gameplay_mod_hash) {
        const uint32_t mh = melee_disc_gameplay_mod_hash();
        if (mh != 0u) hdnet_log("hdnet hub: gameplay/stage mod hash 0x%08x mixed into local fingerprint 0x%08x", mh, H.fp);
    }
    H.why[0] = 0;
    H.lan_pressed = false;
    H.auto_start_2p = false;
    H.direct_pending = false;
    H.reopen_lan = false;
    H.ph = P_LAN_LINK;
    H.t0 = now();
    if (H.mode == HDNET_LINK_WIFI) {
        const char* env_direct = getenv("MELEE_LAN_DIRECT");
        if (env_direct && env_direct[0]) {
            uint32_t dip = 0;
            uint16_t dport = 0;
            if (parse_ipv4_port(env_direct, 0, &dip, &dport)) {
                H.direct_ip = dip;
                H.direct_port = dport;
                H.direct_pending = true;
            }
        }
    }
    return 0;
}

int hdnet_hub_lan_start(void) {
    if (H.ph == P_LAN_HOST) return begin_lan_host_match();
    H.lan_pressed = true;
    return 0;
}

int hdnet_hub_lan_host(int max_players) {
    return start_lan_host_room(max_players, false);
}
int hdnet_hub_lan_host_code(int max_players) {
    return start_lan_host_room(max_players, false, true);
}
const char* hdnet_hub_lan_code(void) {
    return H.ph == P_LAN_HOST && hdnet_passcode_set() ? H.host_code : "";
}
bool hdnet_hub_lan_code_wanted(void) { return H.ph == P_LAN_LIST && H.code_wanted; }
void hdnet_hub_lan_code_cancel(void) { H.code_wanted = false; H.why[0] = 0; }
int hdnet_hub_lan_join_code(const char* code) {
    if (H.ph != P_LAN_LIST || !H.code_wanted) return -1;
    H.code_wanted = false;
    H.why[0] = 0;
    hdnet_set_passcode(code);
    if (hdnet_state() != HDNET_IDLE) hdnet_reset();
    if (H.last_was_direct) return start_direct_join(H.last_host.ip, H.last_direct) ? 0 : -1;
    if (hdnet_join(&H.last_host, 0) != 0) {
        snprintf(H.why, sizeof H.why, "Could not join the room.");
        return -1;
    }
    H.ph = P_JOINING;
    H.t0 = now();
    hdnet_log("hdnet hub: joining a room with a code");
    return 0;
}
int hdnet_hub_lan_entry_locked(int index) {
    HdnetLanEntry e[PC_LAN_MAX_PEERS];
    int n = H.ph == P_LAN_LIST ? hdnet_lan_list(e, PC_LAN_MAX_PEERS) : 0;
    return index >= 0 && index < n && e[index].locked;
}
/* the host removes the index-th player of hdnet_hub_room_player_info from his room */
int hdnet_hub_lan_remove_player(int index) {
    if (H.ph != P_LAN_HOST || index < 0) return -1;
    int count = 0;
    for (int s = 0; s < HDNET_MAX_PLAYERS; ++s) {
        HdnetPeerInfo pi;
        if (!hdnet_peer_info(s, &pi) || !pi.present) continue;
        if (count++ != index) continue;
        if (s == hdnet_my_slot()) return -1;
        hdnet_log("hdnet hub: the host removes player %d", s);
        hdnet_kick(s);
        H.host_code[0] = 0;   /* he knows it: the next room gets another one */
        return 0;
    }
    return -1;
}

int hdnet_hub_lan_join_entry(int index) {
    if (H.ph != P_LAN_LIST || index < 0) return -1;
    HdnetLanEntry e[PC_LAN_MAX_PEERS];
    int n = hdnet_lan_list(e, PC_LAN_MAX_PEERS);
    if (index >= n) return -1;
    H.why[0] = 0;
    H.last_host = e[index].addr; H.last_was_direct = false;
    if (e[index].locked) { H.code_wanted = true; return 0; }   /* the screen asks for it, then hdnet_hub_lan_join_code */
    hdnet_set_passcode("");
    if (hdnet_state() != HDNET_IDLE) hdnet_reset();
    if (hdnet_join(&e[index].addr, 0) != 0) {
        snprintf(H.why, sizeof H.why, "Could not join %s.", e[index].name);
        return -1;
    }
    H.ph = P_JOINING;
    H.t0 = now();
    hdnet_log("hdnet hub: joining a listed room");
    return 0;
}

int hdnet_hub_lan_leave_room(void) {
    if (H.ph != P_LAN_HOST && H.ph != P_JOINING && H.ph != P_LAN_LOBBY) return 0;
    if (NpLanWifiSetDirectPeer) NpLanWifiSetDirectPeer(0, 0);
    if (hdnet_state() != HDNET_IDLE) {
        hdnet_leave();
        hdnet_reset();
    }
    hdnet_lan_listen(1);
    H.why[0] = 0;
    H.lan_pressed = false;
    H.auto_start_2p = false;
    H.ph = P_LAN_LIST;
    return 0;
}

int hdnet_hub_lan_begin_match(void) {
    return begin_lan_host_match();
}

int hdnet_hub_lan_phase(void) {
    switch (H.ph) {
    case P_IDLE: return HDNET_LAN_IDLE;
    case P_LAN_LINK: return HDNET_LAN_LINKING;
    case P_LAN_LIST: return HDNET_LAN_BROWSE;
    case P_LAN_HOST: return HDNET_LAN_HOSTING;
    case P_JOINING: return HDNET_LAN_JOINING;
    case P_LAN_LOBBY: return HDNET_LAN_IN_ROOM;
    case P_READY: case P_RUN: return HDNET_LAN_RUNNING;
    case P_FAIL: return HDNET_LAN_FAILED;
    case P_CLOSING: return HDNET_LAN_CLOSING;
    default: return HDNET_LAN_LINKING;
    }
}

int hdnet_hub_lan_mode(void) {
    return H.lan_mode;
}

const char* hdnet_hub_local_ip(void) {
    static char buf[20];
    if (H.mode == HDNET_LINK_WIFI && VLink::Default().IsUp()) {
        uint32_t ip = VLink::Default().LocalVip();
        if (ip != 0 && ip != VLink::kBroadcastVip) {
            snprintf(buf, sizeof buf, "%u.%u.%u.%u", ip >> 24, (ip >> 16) & 255, (ip >> 8) & 255, ip & 255);
            return buf;
        }
    }
    return "";
}

int hdnet_hub_lan_entry_info(int index, char* name_out, int name_cap, char* ip_out, int ip_cap, int* players, int* max_players) {
    if (H.ph != P_LAN_LIST) return 0;
    HdnetLanEntry e[PC_LAN_MAX_PEERS];
    int n = hdnet_lan_list(e, PC_LAN_MAX_PEERS);
    if (index < 0) return n;
    if (index >= n) return 0;
    if (name_out && name_cap > 0) snprintf(name_out, (size_t) name_cap, "%s", e[index].name);
    if (ip_out && ip_cap > 0)
        snprintf(ip_out, (size_t) ip_cap, "%u.%u.%u.%u", e[index].addr.ip >> 24, (e[index].addr.ip >> 16) & 255,
                 (e[index].addr.ip >> 8) & 255, e[index].addr.ip & 255);
    if (players) *players = e[index].players;
    if (max_players) *max_players = e[index].max_players > 0 ? e[index].max_players : HDNET_MAX_PLAYERS;
    return 1;
}

int hdnet_hub_room_player_info(int index, char* name_out, int name_cap, int* is_host, int* is_local, int* rtt_ms) {
    int count = 0;
    int my = hdnet_my_slot();
    for (int s = 0; s < HDNET_MAX_PLAYERS; ++s) {
        HdnetPeerInfo pi;
        if (!hdnet_peer_info(s, &pi) || !pi.present) continue;
        if (index == count) {
            if (name_out && name_cap > 0) snprintf(name_out, (size_t) name_cap, "%s", pi.name[0] ? pi.name : H.name);
            if (is_host) *is_host = (s == 0) ? 1 : 0;
            if (is_local) *is_local = (s == my) ? 1 : 0;
            if (rtt_ms) *rtt_ms = (s == my) ? -1 : pi.rtt_ms;
            return 1;
        }
        ++count;
    }
    return index < 0 ? count : 0;
}

size_t hdnet_hub_result_json(const HdnetMatchResult* r, char* buf, size_t cap) {
    if (!r || !buf || H.nplayers < 2 || cap < 64) return 0;
    size_t n = 0;
    auto ws = [&](int e) { return e >= 0 && e < H.nplayers ? H.srv[e] : -1; };
    auto append = [&](const char* fmt, ...) -> bool {
        if (n >= cap) return false;
        va_list ap;
        va_start(ap, fmt);
        int w = vsnprintf(buf + n, cap - n, fmt, ap);
        va_end(ap);
        if (w < 0 || (size_t)w >= cap - n) return false;
        n += (size_t)w;
        return true;
    };
    if (!append("{\"result\":%d,\"winner\":%d,\"placements\":[", r->result, ws(r->winner))) return 0;
    bool first = true;
    for (int i = 0; i < H.nplayers; i++) {
        if (r->placements[i] >= 0) {
            if (!append("%s%d", first ? "" : ",", ws(r->placements[i]))) return 0;
            first = false;
        }
    }
    if (!append("],\"stocks\":[")) return 0;
    /* ascending service slot order == ascending engine slot order (the lowest present service slot is engine slot 0) */
    for (int i = 0; i < H.nplayers; i++) {
        if (!append("%s%d", i ? "," : "", r->stocks[i])) return 0;
    }
    if (!append("],\"chars\":[")) return 0;
    for (int i = 0; i < H.nplayers; i++) {
        if (!append("%s%d", i ? "," : "", r->chars[i])) return 0;
    }
    if (!append("],\"stage\":%d,\"frames\":%d,\"checksum\":\"%08x%08x\"}", r->stage, r->frames, r->checksum, r->checksum)) return 0;
    return n;
}

/* ================================ the game's LAN lobby API on hdnet ================================ */
void pc_lan_start(void) { hdnet_hub_lan_open(); }
void pc_lan_stop(void) { hdnet_hub_stop(); }
void pc_lan_poll(void) { hdnet_hub_poll(); }
int pc_lan_peers(PcLanPeer* out, int max) {
    if (!out || max <= 0) return 0;
    if (H.ph == P_LAN_HOST || H.ph == P_LAN_LOBBY || H.ph == P_READY || H.ph == P_RUN) {
        int count = 0;
        int my = hdnet_my_slot();
        for (int s = 0; s < HDNET_MAX_PLAYERS && count < max; ++s) {
            HdnetPeerInfo pi;
            if (s == my || !hdnet_peer_info(s, &pi) || !pi.present) continue;
            memset(&out[count], 0, sizeof out[count]);
            snprintf(out[count].name, sizeof out[count].name, "%.*s", (int)(sizeof(out[count].name) - 1), pi.name);
            snprintf(out[count].ip, sizeof out[count].ip, "%u.%u.%u.%u", pi.addr.ip >> 24, (pi.addr.ip >> 16) & 255,
                     (pi.addr.ip >> 8) & 255, pi.addr.ip & 255);
            out[count].port = pi.addr.port;
            out[count].host = (s == 0);
            out[count].compatible = true;
            ++count;
        }
        return count;
    }
    HdnetLanEntry e[PC_LAN_MAX_PEERS];
    int n = H.ph == P_LAN_LIST ? hdnet_lan_list(e, PC_LAN_MAX_PEERS) : 0;
    if (n > max) n = max;
    for (int i = 0; i < n; i++) {
        memset(&out[i], 0, sizeof out[i]);
        snprintf(out[i].name, sizeof out[i].name, "%.*s", (int)(sizeof(out[i].name) - 1), e[i].name);
        snprintf(out[i].ip, sizeof out[i].ip, "%u.%u.%u.%u", e[i].addr.ip >> 24, (e[i].addr.ip >> 16) & 255, (e[i].addr.ip >> 8) & 255, e[i].addr.ip & 255);
        out[i].port = e[i].addr.port;
        out[i].host = true;
        out[i].compatible = e[i].compatible != 0;
    }
    return n;
}
bool pc_lan_full(void) { return H.ph == P_LAN_HOST && hdnet_player_count() >= HDNET_MAX_PLAYERS; }
bool pc_lan_discovery_unavailable(void) { return H.ph == P_FAIL; }
const char* pc_lan_local_name(void) {
    if (!H.name_explicit && (!H.name[0] || !strcmp(H.name, "Player"))) resolve_local_name();
    return H.name;
}
const char* pc_lan_disc_id(void) { return pc_lan_local_name(); }
bool pc_lan_start_match(void) {
    if (H.ph == P_FAIL) {
        hdnet_shutdown();
        H.ph = P_IDLE;
        if (hdnet_hub_lan_open() != 0) return false;
    }
    if (H.ph == P_LAN_HOST) return begin_lan_host_match() == 0;
    hdnet_hub_lan_start();
    return true;
}
bool pc_lan_connect_direct(const char* ip, uint16_t port) {
    uint32_t parsed_ip = 0;
    uint16_t parsed_port = 0;
    if (!parse_ipv4_port(ip, port, &parsed_ip, &parsed_port)) {
        snprintf(H.why, sizeof H.why, "Invalid IP address (use e.g. 192.168.1.42).");
        return false;
    }
    if (H.mode == HDNET_LINK_ADHOC && H.ph != P_IDLE && H.ph != P_FAIL) {
        snprintf(H.why, sizeof H.why, "Direct IP requires Same Wi-Fi (LAN).");
        return false;
    }
    H.direct_ip = parsed_ip;
    H.direct_port = parsed_port;
    hdnet_set_passcode("");   /* a room with a code says so */
    if (H.ph == P_IDLE || H.ph == P_FAIL) {
        H.lan_mode = HDNET_LINK_WIFI;
        if (hdnet_hub_lan_open() != 0) return false;
        H.direct_pending = true;
        return true;
    }
    if (H.ph == P_LAN_LINK || H.ph == P_CLOSING) {
        H.direct_pending = true;
        return true;
    }
    if (H.ph == P_LAN_LIST) {
        return start_direct_join(parsed_ip, parsed_port);
    }
    return false;
}
int pc_lan_state(const char** why) {
    if (why) *why = H.why;
    switch (H.ph) {
    case P_IDLE: return 0;
    case P_FAIL: return 3;
    case P_RUN: return 2;
    case P_LAN_LINK: case P_LAN_LIST: return H.lan_pressed ? 4 : 0;
    case P_LAN_HOST: case P_LAN_LOBBY: return 4;
    default: return 1;
    }
}
bool pc_lan_is_host(void) { return hdnet_my_slot() == 0; }
uint32_t pc_lan_seed(void) { return hdnet_seed(); }
int32_t pc_lan_start_frame(void) { return H.start_frame; }

} // extern "C"
