/* hdnet engine: deterministic lockstep for 2-4 players (+ spectators) over an unreliable datagram transport.
 *
 * Model
 *   Every console samples its own pad each tick and writes the sample into slot (frame + delay) of its input ring; the
 *   ring is streamed to every other player (full mesh) with redundancy until acknowledged. Tick f runs when the slots
 *   of frame f of ALL players are present: a missing remote input makes the tick WAIT (bounded, with the stall callback
 *   so the UI can keep presenting), never run ahead. Same binary + same inputs + same seed -> same result.
 *   Beyond the pads the stream carries a scene-exit mark per slot, so "all players' scenes asked to end" is a pure
 *   function of the stream (hdnet_scene_hold), identical on every peer and on spectators, however long each machine
 *   took to load.
 *   Desync detection: every packet carries the newest (frame, checksum) the sender computed; mismatches end the match.
 *   Time sync: Slippi-style trimmed mean of "how far ahead am I of the peer" samples; the ahead console stretches its
 *   frame time slightly (hdnet_pace_adjust_ns) instead of stalling. Adaptive delay: from RTT + jitter, Auto/1/2/3/4/6.
 *   Reconnect: a silent peer puts the session in RECONNECTING for up to 30 s; the rings still hold what is unacked.
 *   Spectators: the host streams every confirmed frame (all players' pads) to them and they simulate locally.
 *   Chat and application messages ride a small reliable (stop-and-wait-window) channel per peer.
 *
 * Phase B (rollback for 1v1) is not here: see the report for the measured design. */
#include "hdnet.h"
#include "hdnet_internal.h"
#include "hdnet_rules.h"
#include "hdnet_tx.h"
#include "vlink/mp_name_filter.h"

#include <new>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace NpNet { bool SystemRandom(void*, void* out, size_t n); }

extern "C" void pc_log_line(const char* fmt, ...) __attribute__((weak));
extern "C" int hdnet_hub_mode(void) __attribute__((weak));

extern "C" void hdnet_log_v(const char* fmt, va_list ap) {
    char line[256];
    vsnprintf(line, sizeof line, fmt, ap);
    if (pc_log_line) pc_log_line("%s", line);
    else fprintf(stderr, "%s\n", line);
}
extern "C" void hdnet_log(const char* fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    hdnet_log_v(fmt, ap);
    va_end(ap);
}

namespace {

struct Peer;
void reset_peer(Peer* p);
double fabs_d(double v) { return v < 0 ? -v : v; }

enum { RING = 1024, MAXP = HDNET_MAX_PLAYERS, MAXS = HDNET_MAX_SPECTATORS, MAXPEER = MAXP + MAXS };
enum { CKN = 64, LEADN = 48, HDR = 28, MAXPKT = 1400, WINDOW = 64 };
enum PktType : uint8_t { P_INPUT = 1, P_REL = 2, P_SPEC = 3, P_SPECACK = 4, P_JOIN = 5, P_PING = 6, P_BEACON = 7, P_REJECT = 8,
                         P_RELAY = 9, P_RELAYREQ = 10 };
enum RelType : uint8_t { R_ACK = 0, R_WELCOME = 1, R_ROSTER = 2, R_START = 3, R_BEGIN = 4, R_BYE = 5, R_CHAT_PHRASE = 6,
                         R_CHAT_TEXT = 7, R_KICK = 8, R_APP = 0x10 };
enum { RELQ = 16, RELMAX = 200 };
const uint8_t kNeutralSx = 0;
const double kFrameMs = 1000.0 / 60.0;

struct RelMsg {
    uint16_t seq;
    uint8_t type, len;
    uint8_t data[RELMAX];
    uint64_t sent_at;
    int sends;
};

struct Peer {
    int begin_round = -1;
    uint8_t fixes = 0;           /* host: the level this console joined with */
    bool present = false, spectator = false, gone = false, bye_rx = false, left_notified = false, reconnecting = false;
    char name[HDNET_NAME_MAX] = {};
    HdnetAddr addr = {0, 0};
    /* inbound input stream of this player */
    int32_t have = -1;           /* newest contiguous frame stored */
    int32_t gone_after = INT32_MAX; /* BYE: frames after this are neutral */
    int32_t acked = -1;          /* newest frame of MY stream this peer acknowledged */
    HdPad ring[RING];
    /* spectator stream progress (host side) */
    int32_t spec_ack = -1, spec_sim = 0;
    /* link */
    uint64_t last_rx = 0, last_tx = 0, last_ping = 0, join_sent = 0;
    uint32_t last_rx_ts = 0;
    uint64_t last_rx_ts_at = 0;
    uint16_t pseq_tx = 0;
    int32_t pseq_rx = -1;
    uint32_t pk_total = 0, pk_lost = 0;
    int loss_permille = 0;
    double rtt = -1, jit = 0;
    double rtt_lo = -1;           /* the quickest trip of late: what the way itself takes, without waiting */
    double rtt_win[5] = {};       /* recent non-spike RTT samples for trimmed mean */
    int rtt_win_n = 0, rtt_win_i = 0;
    int rtt_spike_run = 0;        /* consecutive isolated spike samples (require >= 3 before moving EWMA) */
    double rtt_spike_sum = 0;
    uint32_t last_echo_ts = 0;    /* avoid double-counting identical echoed timestamps */
    bool joined = false;
    /* reliable channel */
    RelMsg q[RELQ];
    int qn = 0;
    uint16_t tx_seq = 1, rx_expect = 1;
    bool ack_dirty = false;
    /* checksum rings of the peer's reports */
    uint32_t ck[CKN];
    int32_t ckf[CKN];
    /* time sync */
    double lead[LEADN];
    int lead_n = 0, lead_i = 0;
    int32_t tx_hi = -1; /* newest input frame sent to this peer (loss-recovery statistics) */
    /* H7: a gone player's last frames we still lack: when we last asked the others to forward them, when the wait began */
    uint64_t relay_req_at = 0, gone_wait_since = 0;
};

struct Roster {
    bool present[MAXP];
    char name[MAXP][HDNET_NAME_MAX];
    HdnetAddr addr[MAXP];
};

uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24; }
uint16_t rd16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
void wr32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
void wr16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }

void pad_put(uint8_t* p, const HdPad& d) {
    wr16(p, d.button);
    p[2] = (uint8_t)d.sx; p[3] = (uint8_t)d.sy; p[4] = (uint8_t)d.cx; p[5] = (uint8_t)d.cy;
    p[6] = d.lt; p[7] = d.rt; p[8] = d.ex;
}
void pad_get(const uint8_t* p, HdPad* d) {
    d->button = rd16(p);
    d->sx = (int8_t)p[2]; d->sy = (int8_t)p[3]; d->cx = (int8_t)p[4]; d->cy = (int8_t)p[5];
    d->lt = p[6]; d->rt = p[7]; d->ex = p[8];
}

/* wrap-safe "a is newer than b" for the 16-bit reliable sequence */
bool seq_after(uint16_t a, uint16_t b) { return (int16_t)(a - b) > 0; }

const char* end_sentence(int r) {
    switch (r) {
    case HDNET_END_LEFT: return "The other player left the match.";
    case HDNET_END_TIMEOUT: return "Connection lost - the other player stopped answering.";
    case HDNET_END_DESYNC: return "The two games stopped matching (out of sync), so the match was ended.";
    case HDNET_END_INCOMPATIBLE: return "Version or mod mismatch - both consoles need the same Melee HD version and gameplay/stage mods";
    case HDNET_END_RESUME: return "The connection could not be resumed.";
    case HDNET_END_FULL: return "That room is full.";
    case HDNET_END_CANCELLED: return "You left the match.";
    case HDNET_END_PASSCODE: return "That is not the code of this room.";
    case HDNET_END_REMOVED: return "The host removed you from the room.";
    default: return "";
    }
}

struct Engine {
    bool up = false;
    int lockstep_active = 0; /* atomic mirror of (up && lockstep_on()) for cross-thread readers (e.g. gx_glue FE) */
    HdnetConfig cfg;
    HdnetCallbacks cb;
    char my_name[HDNET_NAME_MAX];
    HdTx* tx = NULL;
    uint16_t port = 0;
    HdnetState state = HDNET_IDLE;
    int end_reason = 0;
    uint32_t session = 0;
    uint32_t seed = 0;
    uint8_t round = 0;
    uint8_t fixes = 0;     /* gameplay fixes level of the match (HDNET_FIXES_LEVEL) */
    bool host = false;
    bool spec = false;
    int me = -1;           /* slot (players) or spectator index */
    int nplayers = 0;      /* in the match / lobby */
    int max_players = 2, max_spec = 0;
    Peer pl[MAXP];         /* players by slot (pl[me] is this console: ring = my own stream) */
    Peer sp[MAXS];         /* spectators (host side), or unused */
    int32_t frame = -1;    /* frame about to be simulated (lockstep) */
    int32_t written = -1;  /* newest slot written to my own ring */
    int delay = 2;         /* frames in force */
    int delay_want = 2;
    int32_t delay_up = 0, delay_stable = 0, delay_idle_wait = 0;
    int delay_down_backoff = 0; /* 0 -> 105f, 1 -> 210f, 2 -> 420f after stall-triggered step-ups */
    bool stall_triggered = false;
    int32_t last_real_stall_frame = -1;
    int32_t stall_window_start = -1;
    int stall_window_count = 0;
    uint64_t last_adapt_us = 0;
    uint64_t begin_us = 0;
    /* scene hand-off */
    uint32_t scene_seq = 0;
    bool want_exit = false;
    int32_t first_flag[MAXP];
    int32_t hold_since = -1;
    /* checksums */
    uint32_t my_ck[CKN];
    int32_t my_ckf[CKN];
    int32_t last_ck_frame = -1;
    uint32_t last_ck = 0;
    int desync_frame = -1;
    /* spectator side stream */
    int32_t sp_have = -1;
    HdPad sp_ring[RING][MAXP];
    uint8_t sp_present[MAXP];
    uint64_t sp_last_ack = 0;
    /* spectator host history */
    uint8_t* hist = NULL;
    uint32_t hist_frames = 0, hist_cap = 0;
    uint8_t hist_np = 0, hist_mask = 0;
    /* stats */
    HdnetStats st;
    uint64_t stall_start = 0;
    uint64_t last_stall_end = 0;
    uint32_t stall_ms_recent = 0;
    uint64_t stall_cb_at = 0;
    int stalled_ms_cur = 0;
    /* app messages */
    struct App { uint8_t type; uint8_t len; uint8_t data[RELMAX]; };
    App app[16];
    int app_n = 0;
    /* chat */
    uint64_t last_chat_us = 0;
    /* lan */
    bool lan_on = false;
    struct Lan { bool used; HdnetLanEntry e; uint64_t at; };
    Lan lan[8];
    uint64_t last_beacon = 0;
    /* join */
    HdnetAddr host_addr = {0, 0};
    uint64_t join_started = 0;
    int want_slot = -1;   /* preferred player slot of the next JOIN (the service's rank order), -1 = any */
    char end_text[160];
    /* players the host removed from this room: by address and by the key their link proved (hdnet_kick) */
    enum { MAX_BANNED = 64 };
    struct Banned { HdnetAddr addr; bool has_key; uint8_t key[32]; } banned[MAX_BANNED];
    int nbanned = 0;
    int ban_next = 0; /* ring-buffer write index */
    int roster_dirty = 0;
    uint32_t tick_recv_seq = 0;
    uint8_t buf[2048];
    bool in_stall_cb = false;
    int idle_frames = 0;
    int ping_ms_hint = -1;
    /* diag */
    int32_t delay_hist[8]; int delay_hist_n = 0;
    /* session rules exchanged during LAN/Nearby handshake (B12) */
    HdnetRules session_rules = {1, 1, {1, 1}, 0};
    bool has_session_rules = false;
    /* D33: delayed BYE end so slower peer finishes frames up to gone_after before ending */
    int32_t pending_bye_end_after = -1;
    int pending_bye_reason = 0;
    /* after a session ended with a BYE: keep re-sending the unacknowledged BYE (and anything queued before it) for a short while, from the
     * ordinary poll, so one lost burst does not leave a peer waiting out its reconnect window */
    uint64_t bye_linger_until = 0;
};

Engine E;
int g_manual_delay = -1; /* -1 = unset (use cfg.delay / env), 0 = Auto, 1..6 = fixed manual delay */

void update_lockstep_flag() {
    int active = (E.up && (E.state == HDNET_RUNNING || E.state == HDNET_RECONNECTING)) ? 1 : 0;
    __atomic_store_n(&E.lockstep_active, active, __ATOMIC_RELEASE);
}

uint64_t now_us() { return hdnet_now_us(); }

bool is_player(int slot) { return slot >= 0 && slot < MAXP; }
bool is_me_player(int slot) { return !E.spec && slot == E.me; }

bool is_sis_safe_char(unsigned char c) {
    return (c >= '0' && c <= '9') || (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') ||
           c == ' ' || c == '-' || c == '.' || c == '_' || c == '#';
}

void sanitize_peer_name(char* dst, size_t cap, const char* src, int slot) {
    if (!dst || !cap) return;
    size_t w = 0;
    if (src) {
        for (const unsigned char* p = reinterpret_cast<const unsigned char*>(src); *p && w + 1 < cap; ++p) {
            if (!is_sis_safe_char(*p)) continue;
            if (*p == ' ' && w == 0) continue;
            dst[w++] = static_cast<char>(*p);
        }
    }
    while (w > 0 && dst[w - 1] == ' ') --w;
    dst[w] = 0;
    if (w == 0 || mp_nf::Reason(dst, w) != mp_nf::OK) {
        if (slot >= 0 && slot < MAXP) snprintf(dst, cap, "P%d", slot + 1);
        else snprintf(dst, cap, "Player");
    }
}

void event(int ev, int arg) {
    if (E.cb.on_event) E.cb.on_event(ev, arg, E.cb.ud);
}

void set_state(HdnetState s) {
    if (E.state == s) return;
    E.state = s;
    update_lockstep_flag();
    event(HDNET_EV_STATE, (int)s);
}

void send_bye_burst(uint8_t reason);

void end_session(int reason, bool notify_peers = false, const char* text = NULL) {
    if (E.state == HDNET_ENDED) return;
    if (notify_peers) {
        send_bye_burst((uint8_t)reason);
    }
    E.end_reason = reason;
    snprintf(E.end_text, sizeof E.end_text, "%s", text && text[0] ? text : end_sentence(reason));
    hdnet_log("hdnet: session ended (%d) %s", reason, E.end_text);
    set_state(HDNET_ENDED);
}

/* ---- packet building -------------------------------------------------------------------------------------------------- */
int put_hdr(uint8_t* b, uint8_t type, Peer* to, uint8_t flags = 0) {
    b[0] = 'M'; b[1] = 'H'; b[2] = HDNET_PROTO; b[3] = type;
    wr32(b + 4, E.session);
    wr32(b + 8, E.cfg.fingerprint);
    b[12] = E.spec ? (uint8_t)(0x80 | E.me) : (uint8_t)(E.me < 0 ? 0xFF : E.me);
    b[13] = flags;
    wr16(b + 14, to ? (uint16_t)(to->rx_expect - 1) : 0);
    wr16(b + 16, to ? to->pseq_tx++ : 0);
    uint64_t now = now_us();
    wr32(b + 18, (uint32_t)now);
    wr32(b + 22, to ? to->last_rx_ts : 0);
    uint32_t hold = 0;
    if (to && to->last_rx_ts_at) hold = (uint32_t)((now - to->last_rx_ts_at) / 100);
    wr16(b + 26, hold > 0xFFFF ? 0xFFFF : (uint16_t)hold);
    return HDR;
}

#ifndef MELEE_VITA_RELEASE
unsigned g_test_mute; /* hdnet_test_mute_peer: player slots this console stops sending to (selftest of the H7 relay) */
#endif

void tx_to(Peer* p, const uint8_t* b, int n) {
    if (!E.tx || !p) return;
#ifndef MELEE_VITA_RELEASE
    if (g_test_mute && p >= &E.pl[0] && p < &E.pl[MAXP] && (g_test_mute >> (p - &E.pl[0]) & 1)) { p->ack_dirty = false; return; }
#endif
    E.tx->send(p->addr, b, (size_t)n);
    p->last_tx = now_us();
    E.st.bytes_tx += (uint64_t)n;
    p->ack_dirty = false;
}

void send_simple(Peer* p, PktType t, const uint8_t* body = NULL, int blen = 0) {
    uint8_t b[HDR + 64];
    int n = put_hdr(b, t, p);
    if (blen > 0 && blen <= 64) { memcpy(b + n, body, (size_t)blen); n += blen; }
    tx_to(p, b, n);
}

/* ---- reliable channel ------------------------------------------------------------------------------------------------- */
bool rel_send(Peer* p, uint8_t type, const void* data, int len) {
    if (!p || !p->present || len < 0 || len > RELMAX || p->qn >= RELQ) return false;
    RelMsg& m = p->q[p->qn++];
    m.seq = p->tx_seq++;
    m.type = type;
    m.len = (uint8_t)len;
    if (len) memcpy(m.data, data, (size_t)len);
    m.sent_at = 0;
    m.sends = 0;
    return true;
}

void rel_flush(Peer* p, uint64_t now) {
    double rto = p->rtt > 0 ? p->rtt * 1.6 + 20 : 120;
    if (rto < 60) rto = 60;
    if (rto > 600) rto = 600;
    int sent = 0;
    for (int i = 0; i < p->qn && sent < 3; i++) {
        RelMsg& m = p->q[i];
        if (m.sends == 0 || now - m.sent_at > (uint64_t)(rto * 1000)) {
            uint8_t b[HDR + 4 + RELMAX];
            int n = put_hdr(b, P_REL, p);
            wr16(b + n, m.seq); b[n + 2] = m.type; b[n + 3] = m.len;
            memcpy(b + n + 4, m.data, m.len);
            tx_to(p, b, n + 4 + m.len);
            m.sent_at = now;
            m.sends++;
            sent++;
        }
    }
}

void rel_acked(Peer* p, uint16_t ack) {
    int w = 0;
    for (int i = 0; i < p->qn; i++)
        if (seq_after(p->q[i].seq, ack)) p->q[w++] = p->q[i];
    p->qn = w;
}

void rel_all(uint8_t type, const void* data, int len, bool include_spec) {
    if (E.spec) {
        if (E.pl[0].present) rel_send(&E.pl[0], type, data, len);
        return;
    }
    for (int i = 0; i < MAXP; i++)
        if (!is_me_player(i) && E.pl[i].present) rel_send(&E.pl[i], type, data, len);
    if (include_spec)
        for (int i = 0; i < MAXS; i++)
            if (E.sp[i].present) rel_send(&E.sp[i], type, data, len);
}

void send_inputs_upto_all(Peer* p);

void send_bye_burst(uint8_t reason) {
    if (!E.up || !E.tx || E.state == HDNET_IDLE || E.state == HDNET_ENDED || E.state == HDNET_JOINING) return;
    uint8_t b[5];
    b[0] = reason;
    wr32(b + 1, (uint32_t)E.written);
    rel_all(R_BYE, b, 5, true);
    E.bye_linger_until = now_us() + 1500000ull;
    bool inputs = (E.state == HDNET_RUNNING || E.state == HDNET_RECONNECTING) && !E.spec && E.me >= 0 && E.written >= 0;
    for (int r = 0; r < 3; r++) {
        uint64_t now = now_us();
        /* H7: every input frame up to gone_after (= E.written) that a player has not acknowledged goes out with the BYE, so nobody has to wait for
         * frames that will never come (the remaining players also forward them to each other, P_RELAY) */
        if (inputs)
            for (int i = 0; i < MAXP; i++) if (!is_me_player(i) && E.pl[i].present && !E.pl[i].gone) send_inputs_upto_all(&E.pl[i]);
        if (E.spec) {
            if (E.pl[0].present) {
                if (E.pl[0].qn > 0) E.pl[0].q[E.pl[0].qn - 1].sent_at = 0;
                rel_flush(&E.pl[0], now);
            }
        } else {
            for (int i = 0; i < MAXP; i++) if (!is_me_player(i) && E.pl[i].present) {
                if (E.pl[i].qn > 0) E.pl[i].q[E.pl[i].qn - 1].sent_at = 0;
                rel_flush(&E.pl[i], now);
            }
            for (int i = 0; i < MAXS; i++) if (E.sp[i].present) {
                if (E.sp[i].qn > 0) E.sp[i].q[E.sp[i].qn - 1].sent_at = 0;
                rel_flush(&E.sp[i], now);
            }
        }
        E.tx->service();
        if (r < 2) hdnet_sleep_us(4000);
    }
}

/* ---- gameplay fixes level ---------------------------------------------------------------------------------------------- */
uint8_t my_fixes() {
    const char* e = HDNET_DEVENV("HDNET_FIXES"); /* tests: a console without the fixes */
    return e ? (uint8_t)atoi(e) : (uint8_t)HDNET_FIXES_LEVEL;
}

/* ---- roster / start messages ------------------------------------------------------------------------------------------ */
int roster_put(uint8_t* o) {
    int n = 0;
    o[n++] = (uint8_t)E.nplayers;
    for (int i = 0; i < MAXP; i++) {
        o[n++] = E.pl[i].present ? 1 : 0;
        memcpy(o + n, E.pl[i].name, HDNET_NAME_MAX); n += HDNET_NAME_MAX;
        wr32(o + n, E.pl[i].addr.ip); n += 4;
        wr16(o + n, E.pl[i].addr.port); n += 2;
    }
    return n; /* 1 + 4 * 23 = 93 */
}

void roster_get(const uint8_t* o, int len) {
    if (len < 93) return;
    int n = 1;
    for (int i = 0; i < MAXP; i++) {
        bool pr = o[n++] != 0;
        char raw[HDNET_NAME_MAX], name[HDNET_NAME_MAX];
        memcpy(raw, o + n, HDNET_NAME_MAX); n += HDNET_NAME_MAX;
        raw[HDNET_NAME_MAX - 1] = 0;
        sanitize_peer_name(name, sizeof name, raw, i);
        uint32_t ip = rd32(o + n); n += 4;
        uint16_t port = rd16(o + n); n += 2;
        if (is_me_player(i)) {
            E.pl[i].present = pr;
            continue;
        }
        Peer& p = E.pl[i];
        if (!pr) { p.present = false; continue; }
        if (!p.present) {
            /* somebody new in this slot (a console that joins always starts from zero): the message counters, begin mark and link times of whoever sat
             * here before must not be used on them, or their first messages count as old ones and the match never begins */
            if (i != 0) reset_peer(&p);
            p.present = true;
            p.last_rx = now_us();
            if (i != 0) { /* the host's own address is the one we reached; others are as the host saw them */
                p.addr.ip = ip; p.addr.port = port;
            }
            p.have = -1; p.acked = -1;
            event(HDNET_EV_PEER_JOINED, i);
        }
        memcpy(p.name, name, HDNET_NAME_MAX);
        if (i != 0 && p.addr.ip == 0) { p.addr.ip = ip; p.addr.port = port; }
    }
    int count = 0;
    for (int i = 0; i < MAXP; i++) if (E.pl[i].present) count++;
    E.nplayers = count;
}

void broadcast_roster() {
    uint8_t o[RELMAX];
    int n = roster_put(o);
    for (int i = 1; i < MAXP; i++)
        if (E.pl[i].present) rel_send(&E.pl[i], R_ROSTER, o, n);
}

void stream_reset() {
    for (int i = 0; i < MAXP; i++) {
        E.pl[i].have = -1; E.pl[i].acked = -1; E.pl[i].gone = false; E.pl[i].bye_rx = false; E.pl[i].gone_after = INT32_MAX;
        E.pl[i].lead_n = E.pl[i].lead_i = 0;
        for (int k = 0; k < CKN; k++) E.pl[i].ckf[k] = -1;
    }
    for (int k = 0; k < CKN; k++) { E.my_ckf[k] = -1; }
    E.frame = -1; E.written = -1; E.scene_seq = 0; E.want_exit = false; E.sp_have = -1;
    for (int i = 0; i < MAXP; i++) E.first_flag[i] = -1;
    E.hist_frames = 0;
    E.hist_np = 0;
    E.hist_mask = 0;
    E.last_ck_frame = -1;
    E.desync_frame = -1;
    E.pending_bye_end_after = -1;
    E.pending_bye_reason = 0;
    E.delay_up = 0;
    E.delay_stable = 0;
    E.delay_down_backoff = 0;
    E.stall_triggered = false;
    E.last_real_stall_frame = -1;
    E.stall_window_start = -1;
    E.stall_window_count = 0;
}

/* ---- delay ---------------------------------------------------------------------------------------------------------- */
double worst_rtt() {
    if (E.spec) return E.pl[0].present ? E.pl[0].rtt : -1;
    double w = -1;
    for (int i = 0; i < MAXP; i++)
        if (!is_me_player(i) && E.pl[i].present && !E.pl[i].gone && E.pl[i].rtt > w) w = E.pl[i].rtt;
    return w;
}
double worst_jit() {
    if (E.spec) return E.pl[0].present ? E.pl[0].jit : 0;
    double w = 0;
    for (int i = 0; i < MAXP; i++)
        if (!is_me_player(i) && E.pl[i].present && !E.pl[i].gone && E.pl[i].jit > w) w = E.pl[i].jit;
    return w;
}
bool is_local_link() {
    if (E.cfg.transport == HDNET_TX_UDP) return true;
    if (hdnet_hub_mode != NULL) {
        int m = hdnet_hub_mode();
        return m == 1 || m == 2; /* HDNET_LINK_WIFI or HDNET_LINK_ADHOC */
    }
    return false;
}

/* how long an input can be under way: half the baseline trip plus smoothed jitter/queueing headroom */
double worst_way() {
    double w = 0;
    for (int i = 0; i < MAXP; i++) {
        const Peer* p = &E.pl[i];
        if ((!E.spec && is_me_player(i)) || !p->present || p->gone || p->rtt < 0) continue;
        double lo = p->rtt_lo >= 0 && p->rtt_lo < p->rtt ? p->rtt_lo : p->rtt;
        double wait = p->rtt - lo;
        double margin = wait > 1.5 * p->jit ? wait : 1.5 * p->jit;
        double v = lo / 2.0 + margin;
        if (v > w) w = v;
        if (E.spec) break;
    }
    return w;
}
int worst_loss() {
    if (E.spec) return E.pl[0].present ? E.pl[0].loss_permille : 0;
    int w = 0;
    for (int i = 0; i < MAXP; i++)
        if (!is_me_player(i) && E.pl[i].present && E.pl[i].loss_permille > w) w = E.pl[i].loss_permille;
    return w;
}

int auto_delay() {
    double rtt = worst_rtt();
    if (rtt < 0) return is_local_link() ? 1 : 2;
    double need = worst_way() + 2.5 + (worst_loss() > 30 ? 8.0 : 0.0);
    int d = (int)(need / kFrameMs + 0.999);
    double max_1f_jit = is_local_link() ? 6.0 : 4.0;
    int lo = (rtt < 22.0 && worst_jit() <= max_1f_jit) ? 1 : 2;
    if (d < lo) d = lo;
    if (d > 6) d = 6;
    return d;
}

int setting_to_delay(int s) { return s <= 0 ? 0 : (s > 6 ? 6 : s); }

/* ---- stats / quality ---------------------------------------------------------------------------------------------------- */
double lead_avg(Peer* p) {
    if (p->lead_n < 8) return 0;
    double a[LEADN];
    int n = p->lead_n;
    for (int i = 0; i < n; i++) a[i] = p->lead[i];
    for (int i = 1; i < n; i++) { double v = a[i]; int j = i - 1; while (j >= 0 && a[j] > v) { a[j + 1] = a[j]; j--; } a[j + 1] = v; }
    int lo = n / 3, hi = n - n / 3;
    double s = 0;
    for (int i = lo; i < hi; i++) s += a[i];
    return s / (hi - lo);
}

double lead_max() {
    double m = -99;
    bool any = false;
    for (int i = 0; i < MAXP; i++) {
        if (is_me_player(i) || !E.pl[i].present || E.pl[i].gone) continue;
        double v = lead_avg(&E.pl[i]);
        if (!any || v > m) m = v;
        any = true;
    }
    return any ? m : 0;
}

/* ---- inbound ------------------------------------------------------------------------------------------------------------ */
Peer* peer_by_addr(const HdnetAddr& a) {
    for (int i = 0; i < MAXP; i++)
        if (E.pl[i].present && !is_me_player(i) && E.pl[i].addr.ip == a.ip && E.pl[i].addr.port == a.port) return &E.pl[i];
    for (int i = 0; i < MAXS; i++)
        if (E.sp[i].present && E.sp[i].addr.ip == a.ip && E.sp[i].addr.port == a.port) return &E.sp[i];
    return NULL;
}

void note_link(Peer* p, const uint8_t* b, uint64_t now) {
    p->last_rx = now;
    uint32_t ts = rd32(b + 18);
    /* Echo the newest timestamp received in a burst (not the oldest/most-queued packet) so Wi-Fi DTIM
     * bunching does not systematically inflate RTT estimates. Out-of-order older packets are ignored. */
    if (!p->last_rx_ts_at || (int32_t)(ts - p->last_rx_ts) >= 0) {
        p->last_rx_ts = ts;
        p->last_rx_ts_at = now;
    }
    uint32_t echo = rd32(b + 22);
    uint16_t hold = rd16(b + 26);
    if (echo && hold < 0xFFFF && echo != p->last_echo_ts) {
        p->last_echo_ts = echo;
        uint32_t el = (uint32_t)now - echo; /* wraps correctly in 32 bits (71 min) */
        double sample = (double)el / 1000.0 - (double)hold / 10.0;
        if (sample >= 0 && sample < 5000) {
            if (p->rtt < 0) {
                p->rtt = sample;
                p->rtt_lo = sample;
                p->jit = 0;
                p->rtt_win[0] = sample;
                p->rtt_win_n = 1;
                p->rtt_win_i = 1;
                p->rtt_spike_run = 0;
                p->rtt_spike_sum = 0;
            } else {
                double thresh = p->jit * 2.5;
                if (thresh < 15.0) thresh = 15.0;
                if (sample > p->rtt + thresh) {
                    p->rtt_spike_run++;
                    p->rtt_spike_sum += sample;
                    if (p->rtt_spike_run < 3) {
                        /* Exclude isolated 1-2 sample spikes from rtt, while feeding a damped deviation into jit
                         * so periodic Wi-Fi interference is recognized without ratcheting on a single blip. */
                        double spike_dev = sample - p->rtt;
                        if (spike_dev > 60.0) spike_dev = 60.0;
                        p->jit += (spike_dev - p->jit) * 0.03125;
                        sample = -1.0;
                    } else if (p->rtt_spike_run == 3) {
                        sample = p->rtt_spike_sum / 3.0;
                    }
                } else {
                    p->rtt_spike_run = 0;
                    p->rtt_spike_sum = 0;
                }
                if (sample >= 0) {
                    p->rtt_win[p->rtt_win_i] = sample;
                    p->rtt_win_i = (p->rtt_win_i + 1) % 5;
                    if (p->rtt_win_n < 5) p->rtt_win_n++;
                    double a[5];
                    int wn = p->rtt_win_n;
                    for (int i = 0; i < wn; i++) a[i] = p->rtt_win[i];
                    for (int i = 1; i < wn; i++) {
                        double v = a[i];
                        int j = i - 1;
                        while (j >= 0 && a[j] > v) { a[j + 1] = a[j]; j--; }
                        a[j + 1] = v;
                    }
                    double est = sample;
                    if (wn >= 5) est = (a[1] + a[2] + a[3]) / 3.0;
                    else if (wn >= 3) est = a[wn / 2];
                    if (sample < p->rtt_lo) p->rtt_lo = sample;
                    else p->rtt_lo += (est - p->rtt_lo) * 0.002;
                    double d = est - p->rtt;
                    double ad = fabs_d(sample - p->rtt);
                    p->jit += (ad - p->jit) * 0.125;
                    p->rtt += d * 0.125;
                }
            }
        }
    }
    /* inbound loss from the per-peer packet counter */
    uint16_t ps = rd16(b + 16);
    if (p->pseq_rx >= 0) {
        int16_t gap = (int16_t)(ps - (uint16_t)p->pseq_rx);
        if (gap > 1) p->pk_lost += (uint32_t)(gap - 1);
        if (gap > 0) { p->pk_total += (uint32_t)gap; p->pseq_rx = ps; }
    } else {
        p->pseq_rx = ps;
        p->pk_total = 1;
    }
    if (p->pk_total >= 240) {
        p->loss_permille = (int)(p->pk_lost * 1000 / p->pk_total);
        p->pk_total = p->pk_lost = 0;
    }
}

void do_desync(int32_t f) {
    if (E.desync_frame >= 0) return;
    E.desync_frame = f;
    E.st.desyncs++;
    hdnet_log("hdnet: DESYNC at frame %d", f);
    event(HDNET_EV_DESYNC, f);
    end_session(HDNET_END_DESYNC, true);
}

/* harness: HDNET_TEST_KEEP_GOING=1 prints the first difference and plays on (a console against a simulated one: other compiler, other math library) */
bool ck_keep_going(int32_t f) {
#ifndef MELEE_VITA_RELEASE
    static int on = -1, told;
    if (on < 0) { const char* e = HDNET_DEVENV("HDNET_TEST_KEEP_GOING"); on = e && e[0] == '1'; }
    if (on && !told) { told = 1; event(HDNET_EV_DESYNC, f); }
    return on == 1;
#else
    (void)f;
    return false;
#endif
}

void ck_compare(Peer* p, int32_t f, uint32_t ck) {
    int idx = f & (CKN - 1);
    p->ckf[idx] = f; p->ck[idx] = ck;
    if (E.my_ckf[idx] == f && E.my_ck[idx] != ck && (E.state == HDNET_RUNNING || E.state == HDNET_RECONNECTING)) {
        if (ck_keep_going(f)) return;
        hdnet_log("hdnet: checksum mismatch at frame %d (local %08x remote %08x)", f, E.my_ck[idx], ck);
        do_desync(f);
    }
}

void on_input(Peer* p, int slot, const uint8_t* b, int n, uint64_t now) {
    const uint8_t* q = b + HDR;
    int left = n - HDR;
    if (left < 4 + 4 + 1 + 4 + 4 + 4) return;
    int32_t rframe = (int32_t)rd32(q); q += 4;
    int32_t first = (int32_t)rd32(q); q += 4;
    int count = *q++;
    left -= 9;
    if (left < count * 9 + 12) return;
    const uint8_t* pads = q;
    q += count * 9;
    int32_t ack = (int32_t)rd32(q); q += 4;
    int32_t ckf = (int32_t)rd32(q); q += 4;
    uint32_t ck = rd32(q);
    for (int i = 0; i < count; i++) {
        int32_t f = first + i;
        if (f <= p->have) continue;
        if (f != p->have + 1) break; /* gap: wait for the resend that starts at our ack */
        if (E.frame >= 0 && f > E.frame + RING - 16) break;
        if (E.frame < 0 && f > RING - 16) break;
        pad_get(pads + i * 9, &p->ring[f & (RING - 1)]);
        p->have = f;
    }
    if (p->gone && !p->bye_rx && p->have > p->gone_after) {
        p->gone = false;
        p->gone_after = -1;
        p->gone_wait_since = 0;
    }
    if (ack > p->acked) p->acked = ack;
    if (ckf >= 0) ck_compare(p, ckf, ck);
    /* time sync sample: how far ahead of that peer is this console, one-way latency removed */
    if (E.frame >= 0 && p->rtt >= 0) {
        double lead = (double)(E.frame - rframe) - ((p->rtt_lo >= 0 && p->rtt_lo < p->rtt ? p->rtt_lo : p->rtt) / 2.0) / kFrameMs;
        p->lead[p->lead_i] = lead;
        p->lead_i = (p->lead_i + 1) % LEADN;
        if (p->lead_n < LEADN) p->lead_n++;
    }
    (void)slot; (void)now;
}

void on_spec(const uint8_t* b, int n) {
    const uint8_t* q = b + HDR;
    int left = n - HDR;
    if (left < 4 + 1 + 1 + 8) return;
    int32_t first = (int32_t)rd32(q); q += 4;
    int count = *q++;
    uint8_t np_byte = *q++;
    int np = np_byte & 0x0f;
    uint8_t pmask = (uint8_t)(np_byte >> 4);
    left -= 6;
    if (np < 1 || np > MAXP || left < count * np * 9 + 8) return;
    { static int32_t last_log = -100000; if (first - last_log >= 600 || first < last_log) { last_log = first; hdnet_log("hdnet: spectator stream: frames %d+%d, have %d, frame %d", first, count, E.sp_have, E.frame); } }
    for (int i = 0; i < MAXP; i++)
        E.sp_present[i] = pmask ? (uint8_t)((pmask >> i) & 1u) : (uint8_t)(i < np ? 1 : 0);
    for (int i = 0; i < count; i++) {
        int32_t f = first + i;
        if (f <= E.sp_have) continue;
        if (f != E.sp_have + 1) break;
        int32_t cur = E.frame < 0 ? 0 : E.frame;
        if (f > cur + RING - 16) break;
        for (int p = 0; p < np; p++) pad_get(q + (i * np + p) * 9, &E.sp_ring[f & (RING - 1)][p]);
        E.sp_have = f;
    }
    q += count * np * 9;
    int32_t ckf = (int32_t)rd32(q); q += 4;
    uint32_t ck = rd32(q);
    if (ckf >= 0) ck_compare(&E.pl[0], ckf, ck);
}

void send_reject(const HdnetAddr& to, uint8_t why) {
    uint8_t b[HDR + 1];
    int n = put_hdr(b, P_REJECT, NULL);
    b[n++] = why;
    if (E.tx) E.tx->send(to, b, (size_t)n);
}

Peer* peer_by_ip(uint32_t ip, int* out_slot) {
    /* IP-only dedup applies strictly to local Same Wi-Fi / Nearby links (never Online VLink virtual slot VIPs,
     * and loopback 127.0.0.0/8 is exempt for multi-process local tests). */
    if (!is_local_link() || ip == 0 || (ip >> 24) == 127) return NULL;
    for (int i = 0; i < MAXP; i++)
        if (E.pl[i].present && !is_me_player(i) && E.pl[i].addr.ip == ip) {
            if (out_slot) *out_slot = i;
            return &E.pl[i];
        }
    for (int i = 0; i < MAXS; i++)
        if (E.sp[i].present && E.sp[i].addr.ip == ip) {
            if (out_slot) *out_slot = 0x80 | i;
            return &E.sp[i];
        }
    return NULL;
}

bool is_banned(const HdnetAddr& a) {
    uint8_t key[32];
    bool has = E.nbanned > 0 && E.tx && E.tx->peer_key(a, key);
    bool local = is_local_link();
    bool local_lan_ip = local && a.ip != 0 && (a.ip >> 24) != 127;
    for (int i = 0; i < E.nbanned; i++) {
        if (has && E.banned[i].has_key && !memcmp(E.banned[i].key, key, 32)) return true;
        if (local) {
            if (E.banned[i].addr.ip == a.ip && (E.banned[i].addr.port == a.port || local_lan_ip)) return true;
        } else if (!E.banned[i].has_key && !has) {
            /* Online VLink reuses fixed virtual slot VIPs across different players: never ban IP-wide
             * or override a distinct link key on Online links. */
            if (E.banned[i].addr.ip == a.ip && E.banned[i].addr.port == a.port) return true;
        }
    }
    return false;
}

void on_join(const HdnetAddr& from, const uint8_t* b, int n, uint64_t now) {
    if (!E.host || n < HDR + 1 + HDNET_NAME_MAX) return;
    uint8_t role = b[HDR] & 15;
    int pref = (b[HDR] >> 4) - 1;
    char raw[HDNET_NAME_MAX], name[HDNET_NAME_MAX];
    memcpy(raw, b + HDR + 1, HDNET_NAME_MAX);
    raw[HDNET_NAME_MAX - 1] = 0;
    if (rd32(b + 8) != E.cfg.fingerprint || b[2] != HDNET_PROTO) { send_reject(from, HDNET_END_INCOMPATIBLE); return; }
    const uint8_t level = n > HDR + 1 + HDNET_NAME_MAX ? b[HDR + 1 + HDNET_NAME_MAX] : 0; /* 1.0 to 1.3 send no such byte */
    Peer* have = peer_by_addr(from);
    if (have) { rel_flush(have, now); return; } /* a repeated JOIN */
    if (is_banned(from)) { send_reject(from, HDNET_END_REMOVED); return; }
    bool spectator = role == 1;
    if (!spectator && E.state != HDNET_HOSTING) { send_reject(from, HDNET_END_FULL); return; }
    if (E.state == HDNET_ENDED || E.state == HDNET_IDLE) return;
    /* a spectator without the fixes cannot follow a match that already uses them */
    if (spectator && E.state != HDNET_HOSTING && level < E.fixes) { send_reject(from, HDNET_END_INCOMPATIBLE); return; }
    /* LAN hardening: prevent a single non-loopback IP from occupying multiple slots via different UDP source ports.
     * Allow legitimate reconnect from the same IP (matching link key or stale >= 2 s) by replacing its slot in-place. */
    int same_ip_slot = -1;
    Peer* same_ip = peer_by_ip(from.ip, &same_ip_slot);
    if (same_ip) {
        uint8_t k_new[32], k_old[32];
        bool same_key = E.tx && E.tx->peer_key(from, k_new) && E.tx->peer_key(same_ip->addr, k_old) &&
                        memcmp(k_new, k_old, 32) == 0;
        bool stale = same_ip->last_rx != 0 && now >= same_ip->last_rx && (now - same_ip->last_rx >= 2000000ull);
        if ((same_key || stale) && same_ip->spectator == spectator) {
            sanitize_peer_name(name, sizeof name, raw, spectator ? -1 : same_ip_slot);
            reset_peer(same_ip);
            same_ip->present = true; same_ip->spectator = spectator; same_ip->joined = true;
            same_ip->addr = from;
            same_ip->fixes = level;
            memcpy(same_ip->name, name, HDNET_NAME_MAX);
            same_ip->last_rx = now;
            hdnet_log("hdnet: %s %d reconnected from same IP (replaced slot in-place)", spectator ? "spectator" : "player", same_ip_slot & 0x7f);
            uint8_t w[3 + HDNET_NAME_MAX + 5];
            w[0] = (uint8_t)same_ip_slot; w[1] = (uint8_t)E.max_players; w[2] = (uint8_t)E.max_spec;
            memcpy(w + 3, E.my_name, HDNET_NAME_MAX);
            w[3 + HDNET_NAME_MAX + 0] = E.session_rules.ucf;
            w[3 + HDNET_NAME_MAX + 1] = E.session_rules.wide;
            w[3 + HDNET_NAME_MAX + 2] = 1;
            w[3 + HDNET_NAME_MAX + 3] = 1;
            w[3 + HDNET_NAME_MAX + 4] = E.session_rules.match_flags;
            rel_send(same_ip, R_WELCOME, w, (int)sizeof w);
            if (!spectator) broadcast_roster();
            if (spectator && (E.state == HDNET_READY || E.state == HDNET_RUNNING || E.state == HDNET_RECONNECTING)) {
                uint8_t s[RELMAX];
                wr32(s, E.seed);
                s[4] = E.round;
                int k = 5 + roster_put(s + 5);
                s[k++] = E.session_rules.ucf;
                s[k++] = E.session_rules.wide;
                s[k++] = 1;
                s[k++] = 1;
                s[k++] = E.session_rules.match_flags;
                s[k++] = E.fixes;
                rel_send(same_ip, R_START, s, k);
            }
            return;
        }
        hdnet_log("hdnet: rejected duplicate join from same IP");
        send_reject(from, HDNET_END_FULL);
        return;
    }
    Peer* p = NULL;
    int slot = -1;
    if (spectator) {
        for (int i = 0; i < E.max_spec; i++) if (!E.sp[i].present) { p = &E.sp[i]; slot = 0x80 | i; break; }
    } else {
        if (pref >= 1 && pref < E.max_players && !E.pl[pref].present) { p = &E.pl[pref]; slot = pref; }
        else for (int i = 1; i < E.max_players; i++) if (!E.pl[i].present) { p = &E.pl[i]; slot = i; break; }
    }
    if (!p) { send_reject(from, HDNET_END_FULL); return; }
    sanitize_peer_name(name, sizeof name, raw, spectator ? -1 : slot);
    reset_peer(p);
    p->present = true; p->spectator = spectator; p->joined = true;
    p->addr = from;
    p->fixes = level;
    memcpy(p->name, name, HDNET_NAME_MAX);
    p->last_rx = now;
    if (!spectator) E.nplayers++;
    hdnet_log("hdnet: a console joined as %s %d", spectator ? "spectator" : "player", slot & 0x7f); /* (no names in the log: players attach it to reports) */
    uint8_t w[3 + HDNET_NAME_MAX + 5];
    w[0] = (uint8_t)slot; w[1] = (uint8_t)E.max_players; w[2] = (uint8_t)E.max_spec;
    memcpy(w + 3, E.my_name, HDNET_NAME_MAX);
    w[3 + HDNET_NAME_MAX + 0] = E.session_rules.ucf;
    w[3 + HDNET_NAME_MAX + 1] = E.session_rules.wide;
    w[3 + HDNET_NAME_MAX + 2] = 1;
    w[3 + HDNET_NAME_MAX + 3] = 1;
    w[3 + HDNET_NAME_MAX + 4] = E.session_rules.match_flags;
    rel_send(p, R_WELCOME, w, (int)sizeof w);
    event(HDNET_EV_PEER_JOINED, slot);
    if (!spectator) broadcast_roster();
    /* a spectator joining a running or starting match gets the start message at once */
    if (spectator && (E.state == HDNET_READY || E.state == HDNET_RUNNING || E.state == HDNET_RECONNECTING)) {
        uint8_t s[RELMAX];
        wr32(s, E.seed);
        s[4] = E.round;
        int k = 5 + roster_put(s + 5);
        s[k++] = E.session_rules.ucf;
        s[k++] = E.session_rules.wide;
        s[k++] = 1;
        s[k++] = 1;
        s[k++] = E.session_rules.match_flags;
        s[k++] = E.fixes;
        rel_send(p, R_START, s, k);
    }
}

bool lockstep_on();
void on_rel(Peer* p, int slot, const uint8_t* b, int n, uint64_t now) {
    if (n < HDR + 4) return;
    uint16_t seq = rd16(b + HDR);
    uint8_t type = b[HDR + 2], len = b[HDR + 3];
    if (len > RELMAX || n < HDR + 4 + len) return;
    p->ack_dirty = true;
    if (seq != p->rx_expect) return; /* old (re-ack) or future (the sender resends in order) */
    if (type >= R_APP && E.app_n >= 16) return; /* the app queue is full: leave it unacknowledged, the sender resends it later */
    p->rx_expect++;
    const uint8_t* d = b + HDR + 4;
    switch (type) {
    case R_ACK: break;
    case R_WELCOME:
        if (!E.host && slot == 0 && E.state == HDNET_JOINING && len >= 3 + HDNET_NAME_MAX) {
            int s = d[0];
            bool is_spec = (s & 0x80) != 0;
            int me = s & 0x7f;
            if (is_spec ? (me >= MAXS) : (me < 1 || me >= MAXP)) break;
            E.spec = is_spec;
            E.me = me;
            E.max_players = (d[1] >= 2 && d[1] <= (int)MAXP) ? (int)d[1] : (int)MAXP;
            E.max_spec = (d[2] <= (int)MAXS) ? (int)d[2] : (int)MAXS;
            char raw_host[HDNET_NAME_MAX];
            memcpy(raw_host, d + 3, HDNET_NAME_MAX);
            raw_host[HDNET_NAME_MAX - 1] = 0;
            sanitize_peer_name(E.pl[0].name, HDNET_NAME_MAX, raw_host, 0);
            E.pl[0].present = true;
            if (len >= 3 + HDNET_NAME_MAX + 4) {
                E.session_rules.ucf = d[3 + HDNET_NAME_MAX + 0] != 0 ? 1 : 0;
                E.session_rules.wide = d[3 + HDNET_NAME_MAX + 1] != 0 ? 1 : 0;
                E.session_rules.match_flags = (len >= 3 + HDNET_NAME_MAX + 5) ? (uint8_t)(d[3 + HDNET_NAME_MAX + 4] & 7u) : 0;
                hdnet_rules_enforce_net(&E.session_rules);
                E.has_session_rules = true;
            }
            if (!E.spec) { E.pl[E.me].present = true; memcpy(E.pl[E.me].name, E.my_name, HDNET_NAME_MAX); }
            hdnet_log("hdnet: joined the host as %s %d", E.spec ? "spectator" : "player", E.me);
            set_state(HDNET_LOBBY);
        }
        break;
    case R_ROSTER:
        if (!E.host && slot == 0) roster_get(d, len);
        break;
    case R_START:
        if (!E.host && slot == 0 && (E.state == HDNET_LOBBY || E.state == HDNET_JOINING) && len >= 5 + 93) {
            E.seed = rd32(d);
            E.round = d[4];
            roster_get(d + 5, len - 5);
            if (len >= 5 + 93 + 4) {
                E.session_rules.ucf = d[5 + 93 + 0] != 0 ? 1 : 0;
                E.session_rules.wide = d[5 + 93 + 1] != 0 ? 1 : 0;
                E.session_rules.match_flags = (len >= 5 + 93 + 5) ? (uint8_t)(d[5 + 93 + 4] & 7u) : 0;
                hdnet_rules_enforce_net(&E.session_rules);
                E.has_session_rules = true;
            }
            /* the host's decision; a 1.0 to 1.3 host sends none */
            E.fixes = len >= 5 + 93 + 6 ? d[5 + 93 + 5] : 0;
            if (E.fixes > my_fixes()) E.fixes = my_fixes();
            stream_reset();
            hdnet_log("hdnet: START seed %08x players %d, fixes %d", E.seed, E.nplayers, E.fixes);
            set_state(HDNET_READY);
            event(HDNET_EV_START, 0);
        }
        break;
    case R_BEGIN:
        if (is_player(slot) && len >= 1) E.pl[slot].begin_round = d[0];
        break;
    case R_BYE: {
        int reason = len >= 1 ? (int)d[0] : (int)HDNET_END_LEFT;
        int32_t last = len >= 5 ? (int32_t)rd32(d + 1) : -1;
        /* Hardening (B16 / SEC-NET #4): never allow a spectator to end the players' match (even with DESYNC). */
        if (slot >= 0x80 || p->spectator) {
            p->gone = true;
            p->bye_rx = true;
            p->gone_after = last;
            p->present = false;
            event(HDNET_EV_PEER_LEFT, slot);
            break;
        }
        /* (before the first frame there is nothing that could have come apart: a guest that says so only leaves) */
        if (reason == HDNET_END_DESYNC && lockstep_on()) { end_session(HDNET_END_DESYNC); break; }
        p->gone = true;
        p->bye_rx = true;
        p->gone_after = last;
        event(HDNET_EV_PEER_LEFT, slot);
        if (E.state == HDNET_LOBBY || E.state == HDNET_HOSTING || E.state == HDNET_READY) {
            if (E.host) { p->present = false; E.nplayers--; broadcast_roster(); }
            else if (slot == 0) end_session(reason == HDNET_END_TIMEOUT ? HDNET_END_TIMEOUT : HDNET_END_LEFT);
        } else {
            int alive = 0;
            int32_t hold_until = -1;
            for (int i = 0; i < MAXP; i++) {
                if (!E.pl[i].present) continue;
                if (!E.pl[i].gone) alive++;
                else if (E.pl[i].gone_after > hold_until) hold_until = E.pl[i].gone_after;
            }
            if (alive < 2) {
                int end_r = reason == HDNET_END_TIMEOUT ? HDNET_END_TIMEOUT : HDNET_END_LEFT;
                /* D33: hold until E.frame passes gone_after so a slower Vita finishes simulating into REMATCH. */
                if (end_r == HDNET_END_LEFT && hold_until >= 0 && E.frame >= 0 && E.frame <= hold_until) {
                    E.pending_bye_end_after = hold_until;
                    E.pending_bye_reason = end_r;
                } else {
                    end_session(end_r);
                }
            }
        }
        break;
    }
    case R_KICK:
        if (!E.host && slot == 0 && !lockstep_on()) end_session(HDNET_END_REMOVED);
        break;
    case R_CHAT_PHRASE:
        if (len >= 1 && d[0] < HDNET_PHRASE_COUNT && E.cb.on_chat) E.cb.on_chat(slot, d[0], NULL, E.cb.ud);
        break;
    case R_CHAT_TEXT: {
        char t[HDNET_TEXT_MAX + 1];
        int l = len > HDNET_TEXT_MAX ? HDNET_TEXT_MAX : len;
        memcpy(t, d, (size_t)l);
        t[l] = 0;
        if (E.cb.on_chat) E.cb.on_chat(slot, -1, t, E.cb.ud);
        break;
    }
    default:
        if (type >= R_APP) {
            Engine::App& a = E.app[E.app_n++];
            a.type = type; a.len = len;
            memcpy(a.data, d, len);
        }
        break;
    }
    (void)now;
}

void on_beacon(const HdnetAddr& from, const uint8_t* b, int n, uint64_t now) {
    if (!E.lan_on || n < HDR + HDNET_NAME_MAX + 4) return;
    if (b[2] != HDNET_PROTO) return; /* another protocol generation: not listed at all */
    Engine::Lan* slot = NULL;
    for (int i = 0; i < 8; i++)
        if (E.lan[i].used && E.lan[i].e.addr.ip == from.ip && E.lan[i].e.addr.port == from.port) slot = &E.lan[i];
    if (!slot) for (int i = 0; i < 8; i++) if (!E.lan[i].used) { slot = &E.lan[i]; break; }
    if (!slot) return;
    slot->used = true;
    slot->at = now;
    slot->e.addr = from;
    char raw_b[HDNET_NAME_MAX];
    memcpy(raw_b, b + HDR, HDNET_NAME_MAX);
    raw_b[HDNET_NAME_MAX - 1] = 0;
    sanitize_peer_name(slot->e.name, HDNET_NAME_MAX, raw_b, -1);
    slot->e.players = b[HDR + HDNET_NAME_MAX];
    slot->e.max_players = b[HDR + HDNET_NAME_MAX + 1];
    slot->e.spectators_ok = b[HDR + HDNET_NAME_MAX + 2] & 1;
    slot->e.locked = b[HDR + HDNET_NAME_MAX + 2] >> 1 & 1;
    slot->e.in_match = b[HDR + HDNET_NAME_MAX + 3];
    slot->e.compatible = rd32(b + 8) == E.cfg.fingerprint ? 1 : 0; /* listed (so the player sees it) but Quick Join skips it */
}

/* ---- H7: forwarding a gone player's last input frames between the remaining players --------------------------------------
 * P_RELAYREQ  slot | have(int32)                       "player <slot> is gone (or silent) for me and I hold its frames up to <have>"
 * P_RELAY     slot | gone_after(int32) | first(int32) | count | pads[count*9]
 * A player that knows <slot> left (its BYE arrived) answers a request with the frames it holds beyond <have>, up to gone_after; the receiver learns
 * gone_after from it as well, so a lost BYE does not leave it waiting either. The checksums still guard every frame. */
void send_relay(Peer* to, int g, int32_t from_have) {
    Peer& gp = E.pl[g];
    if (!gp.gone || gp.gone_after < 0) return;
    int32_t first = from_have + 1;
    if (first < 0) first = 0;
    int32_t last = gp.have < gp.gone_after ? gp.have : gp.gone_after;
    if (E.frame >= 0 && first < E.frame - (RING - 64)) return; /* not in our ring any more */
    for (int k = 0; k < 4 && first <= last; k++) {
        int count = last - first + 1;
        if (count > WINDOW) count = WINDOW;
        uint8_t b[HDR + 10 + WINDOW * 9];
        int n = put_hdr(b, P_RELAY, to);
        b[n++] = (uint8_t)g;
        wr32(b + n, (uint32_t)gp.gone_after); n += 4;
        wr32(b + n, (uint32_t)first); n += 4;
        b[n++] = (uint8_t)count;
        for (int i = 0; i < count; i++) { pad_put(b + n, gp.ring[(first + i) & (RING - 1)]); n += 9; }
        tx_to(to, b, n);
        first += count;
    }
}

void on_relayreq(Peer* p, const uint8_t* b, int n) {
    if (n < HDR + 5) return;
    int g = b[HDR];
    if (!is_player(g) || is_me_player(g) || &E.pl[g] == p || !E.pl[g].present) return;
    send_relay(p, g, (int32_t)rd32(b + HDR + 1));
}

void on_relay(Peer* p, const uint8_t* b, int n) {
    if (n < HDR + 10) return;
    int g = b[HDR];
    int32_t gone_after = (int32_t)rd32(b + HDR + 1);
    int32_t first = (int32_t)rd32(b + HDR + 5);
    int count = b[HDR + 9];
    if (!is_player(g) || is_me_player(g) || &E.pl[g] == p || !E.pl[g].present || n < HDR + 10 + count * 9 || gone_after < -1) return;
    Peer& gp = E.pl[g];
    if (gone_after < gp.have) return;
    if (!gp.gone) {
        if (!(E.frame > gp.have && now_us() - gp.last_rx >= 1500000ull)) return;
        hdnet_log("hdnet: player %d left (learned from another player, last frame %d)", g, gone_after);
        gp.gone = true;
        gp.gone_after = gone_after;
        gp.reconnecting = false; /* it left: nobody waits for it to come back */
        if (E.state == HDNET_RECONNECTING) {
            bool still = false;
            for (int i = 0; i < MAXP; i++) if (E.pl[i].reconnecting) still = true;
            if (!still) set_state(HDNET_RUNNING);
        }
        event(HDNET_EV_PEER_LEFT, g);
    } else if (!gp.bye_rx && gone_after < gp.gone_after) {
        gp.gone_after = gone_after;
    }
    for (int i = 0; i < count; i++) {
        int32_t f = first + i;
        if (f <= gp.have) continue;
        if (f != gp.have + 1 || f > gp.gone_after) break;
        if (E.frame >= 0 && f > E.frame + RING - 16) break;
        pad_get(b + HDR + 10 + i * 9, &gp.ring[f & (RING - 1)]);
        gp.have = f;
    }
}

void send_relayreq(int g) {
    uint8_t body[5];
    body[0] = (uint8_t)g;
    wr32(body + 1, (uint32_t)E.pl[g].have);
    for (int i = 0; i < MAXP; i++)
        if (!is_me_player(i) && i != g && E.pl[i].present && !E.pl[i].gone) send_simple(&E.pl[i], P_RELAYREQ, body, 5);
}

void handle_datagram(const HdnetAddr& from, const uint8_t* b, int n, uint64_t now) {
    if (n < HDR || b[0] != 'M' || b[1] != 'H') return;
    E.st.bytes_rx += (uint64_t)n;
    uint8_t type = b[3];
    if (type == P_BEACON) { on_beacon(from, b, n, now); return; }
    if (type == P_JOIN) { on_join(from, b, n, now); return; }
    uint32_t sess = rd32(b + 4);
    if (type == P_REJECT) {
        if (E.state == HDNET_JOINING && from.ip == E.host_addr.ip && from.port == E.host_addr.port && n > HDR) {
            /* a host only ever refuses for these reasons; anything else is not a refusal we understand (ignore it, the join times out) */
            uint8_t why = b[HDR];
            if (why == HDNET_END_FULL || why == HDNET_END_INCOMPATIBLE || why == HDNET_END_REMOVED) end_session(why);
            else hdnet_log("hdnet: ignored a P_REJECT with unknown reason %u", (unsigned)why);
        } else if (E.state == HDNET_LOBBY && !E.host && n > HDR && b[HDR] == HDNET_END_REMOVED && from.ip == E.pl[0].addr.ip && from.port == E.pl[0].addr.port)
            end_session(HDNET_END_REMOVED); /* the kick itself was lost */
        return;
    }
    if (rd32(b + 8) != E.cfg.fingerprint || b[2] != HDNET_PROTO) return;
    uint8_t fromb = b[12];
    Peer* p = NULL;
    int slot = -1;
    if (E.state == HDNET_JOINING) {
        /* the host's reply: learn the session id (must come from host slot 0) */
        if (fromb == 0 && from.ip == E.host_addr.ip && from.port == E.host_addr.port && sess != 0) {
            E.session = sess;
            p = &E.pl[0];
            slot = 0;
        } else return;
    } else {
        if (sess != E.session) return;
        if (E.host && (fromb & 0x80) && (fromb & 0x7f) < MAXS) { slot = fromb; p = &E.sp[fromb & 0x7f]; }
        else if (E.spec) { if (fromb == 0) { slot = 0; p = &E.pl[0]; } }
        else if (fromb < MAXP && !is_me_player(fromb)) { slot = fromb; p = &E.pl[fromb]; }
        if (!p || !p->present) {
            if (E.state == HDNET_HOSTING && E.nbanned && is_banned(from)) send_reject(from, HDNET_END_REMOVED); /* removed, but does not know it yet */
            return;
        }
        if (p->addr.ip != from.ip || p->addr.port != from.port) {
            /* SEC-NET #4: forbid roaming across virtual IPs on VLink and forbid hijacking another peer's address. */
            if (E.cfg.transport == HDNET_TX_VLINK && p->addr.ip != 0 && p->addr.ip != from.ip) return;
            Peer* owner = peer_by_addr(from);
            if (owner && owner != p) return;
            hdnet_log("hdnet: peer %d moved to a new address", slot);
            p->addr = from;
        }
    }
    note_link(p, b, now);
    uint16_t rack = rd16(b + 14);
    if (p->qn) rel_acked(p, rack);
    if (p->reconnecting) {
        p->reconnecting = false;
        event(HDNET_EV_RECONNECTED, slot);
        if (E.state == HDNET_RECONNECTING) {
            bool still = false;
            for (int i = 0; i < MAXP; i++) if (E.pl[i].reconnecting) still = true;
            if (!still) set_state(HDNET_RUNNING);
        }
    }
    switch (type) {
    case P_INPUT:
        if (is_player(slot)) on_input(p, slot, b, n, now);
        break;
    case P_REL: on_rel(p, slot, b, n, now); break;
    case P_SPEC:
        if (E.spec) on_spec(b, n);
        break;
    case P_SPECACK:
        if (E.host && (slot & 0x80) != 0 && n >= HDR + 8) {
            int32_t a = (int32_t)rd32(b + HDR);
            int32_t sim = (int32_t)rd32(b + HDR + 4);
            if (a >= -1 && a < (int32_t)E.hist_frames && a > p->spec_ack) p->spec_ack = a;
            if (sim >= 0 && sim <= (int32_t)E.hist_frames) p->spec_sim = sim;
        }
        break;
    case P_PING: break;
    case P_RELAY:
        if (is_player(slot) && !E.spec) on_relay(p, b, n);
        break;
    case P_RELAYREQ:
        if (is_player(slot) && !E.spec) on_relayreq(p, b, n);
        break;
    default: break;
    }
}

/* ---- pump ----------------------------------------------------------------------------------------------------------------- */
void send_beacon(uint64_t now) {
    if (!E.host || E.state != HDNET_HOSTING || now - E.last_beacon < 1000000) return;
    E.last_beacon = now;
    uint8_t b[HDR + HDNET_NAME_MAX + 4];
    int n = put_hdr(b, P_BEACON, NULL);
    wr32(b + 4, 0); /* the session id is not broadcast: a joiner learns it from the host's first reply, and LAN neighbours never see it */
    memcpy(b + n, E.my_name, HDNET_NAME_MAX); n += HDNET_NAME_MAX;
    b[n++] = (uint8_t)E.nplayers; b[n++] = (uint8_t)E.max_players; b[n++] = (uint8_t)((E.max_spec > 0) | (hdnet_passcode_set() ? 2 : 0)); b[n++] = 0;
    if (E.tx) E.tx->broadcast(b, (size_t)n);
}

void service_peers(uint64_t now) {
    auto svc = [&](Peer* p, int slot) {
        if (!p->present) return;
        rel_flush(p, now);
        bool idle = now - p->last_tx > 250000;
        if (p->ack_dirty || idle) {
            if (E.state == HDNET_RUNNING || E.state == HDNET_RECONNECTING || E.state == HDNET_READY || E.state == HDNET_LOBBY ||
                E.state == HDNET_HOSTING) {
                send_simple(p, P_PING);
                p->last_ping = now;
            }
        }
        if (E.state == HDNET_LOBBY || E.state == HDNET_HOSTING || E.state == HDNET_READY) {
            if (now - p->last_rx > 12000000ull && p->last_rx) { /* lobby timeout */
                if (E.host && slot != 0) {
                    hdnet_log("hdnet: lobby peer %d timed out", slot);
                    p->present = false; E.nplayers -= (slot < 0x80);
                    event(HDNET_EV_PEER_LEFT, slot);
                    if (slot < 0x80) broadcast_roster();
                } else if (!E.host && slot == 0) end_session(HDNET_END_TIMEOUT, true);
            }
        }
    };
    if (E.spec) {
        svc(&E.pl[0], 0);
        return;
    }
    for (int i = 0; i < MAXP; i++) if (!is_me_player(i)) svc(&E.pl[i], i);
    for (int i = 0; i < MAXS; i++) svc(&E.sp[i], 0x80 | i);
}

void service(uint64_t now) {
    if (E.state == HDNET_JOINING) {
        /* the hub gives up first, with its own sentence (same Wi-Fi / Nearby 12 s, online 45 s: another player may still be on the results screen) */
        if (now - E.join_started > 50000000ull) { end_session(HDNET_END_TIMEOUT); return; }
        if (E.tx && E.tx->refused(E.host_addr)) { end_session(HDNET_END_PASSCODE); return; }
        if (now - E.pl[0].join_sent > 250000) {
            E.pl[0].join_sent = now;
            uint8_t b[HDR + 2 + HDNET_NAME_MAX];
            int n = put_hdr(b, P_JOIN, NULL);
            b[n++] = (uint8_t)((E.spec ? 1 : 0) | (E.want_slot >= 0 ? ((E.want_slot + 1) << 4) : 0)); /* low nibble role, high nibble preferred slot + 1 */
            memcpy(b + n, E.my_name, HDNET_NAME_MAX); n += HDNET_NAME_MAX;
            b[n++] = my_fixes();
            if (E.tx) E.tx->send(E.host_addr, b, (size_t)n);
        }
        return;
    }
    if (E.state == HDNET_ENDED && now < E.bye_linger_until) {
        if (E.spec) {
            if (E.pl[0].present && E.pl[0].qn > 0) rel_flush(&E.pl[0], now);
        } else {
            for (int i = 0; i < MAXP; i++) if (!is_me_player(i) && E.pl[i].present && E.pl[i].qn > 0) rel_flush(&E.pl[i], now);
            for (int i = 0; i < MAXS; i++) if (E.sp[i].present && E.sp[i].qn > 0) rel_flush(&E.sp[i], now);
        }
        return;
    }
    if (E.state == HDNET_IDLE || E.state == HDNET_ENDED) return;
    send_beacon(now);
    service_peers(now);
}


/* ---- pump ----------------------------------------------------------------------------------------------------------- */
void pump() {
    if (!E.tx) return;
    E.tx->service();
    HdnetAddr from;
    uint64_t now = now_us();
    for (int i = 0; i < 96; i++) {
        int n = E.tx->recv(&from, E.buf, sizeof E.buf);
        if (n < 0) {
            if (E.state == HDNET_RUNNING || E.state == HDNET_RECONNECTING || E.state == HDNET_READY) {
                hdnet_log("hdnet: underlying transport link lost; ending session immediately");
                /* H8: there is no resume of a broken link (Wi-Fi dropped, the console slept): say so plainly */
                end_session(HDNET_END_TIMEOUT, false, "Connection lost - this console's network connection dropped (Wi-Fi off or sleep mode).");
            }
            break;
        }
        if (n == 0) break;
        handle_datagram(from, E.buf, n, now);
    }
    service(now_us());
}

bool lockstep_on() { return E.state == HDNET_RUNNING || E.state == HDNET_RECONNECTING; }

/* ---- input send -------------------------------------------------------------------------------------------------------- */
void send_inputs_to(Peer* p) {
    int32_t first = p->acked + 1;
    if (first < 0) first = 0;
    if (first > E.written) first = E.written;
    if (E.written < 0) return;
    int count = E.written - first + 1;
    if (count > WINDOW) count = WINDOW;
    if (count < 1) return;
    uint8_t b[HDR + 9 + WINDOW * 9 + 12];
    int n = put_hdr(b, P_INPUT, p);
    wr32(b + n, (uint32_t)(E.frame < 0 ? 0 : E.frame)); n += 4;
    wr32(b + n, (uint32_t)first); n += 4;
    b[n++] = (uint8_t)count;
    const HdPad* ring = E.pl[E.me].ring;
    for (int i = 0; i < count; i++) { pad_put(b + n, ring[(first + i) & (RING - 1)]); n += 9; }
    wr32(b + n, (uint32_t)p->have); n += 4;
    wr32(b + n, (uint32_t)E.last_ck_frame); n += 4;
    wr32(b + n, E.last_ck); n += 4;
    if (p->tx_hi >= first) E.st.resent += (uint32_t)((p->tx_hi < first + count - 1 ? p->tx_hi : first + count - 1) - first + 1);
    if (first + count - 1 > p->tx_hi) p->tx_hi = first + count - 1;
    tx_to(p, b, n);
}

/* all my unacknowledged input frames up to E.written, in as many packets as needed (the BYE burst: nothing may stay behind) */
void send_inputs_upto_all(Peer* p) {
    int32_t a0 = p->acked;
    for (int k = 0; k < 16; k++) {
        int32_t first = p->acked + 1;
        if (first > E.written) break;
        send_inputs_to(p);
        p->acked = first + WINDOW - 1; /* local cursor only, so the next packet starts after this one; restored below */
    }
    p->acked = a0;
}

void send_inputs() {
    for (int i = 0; i < MAXP; i++)
        if (!is_me_player(i) && E.pl[i].present && !E.pl[i].gone) send_inputs_to(&E.pl[i]);
}

void send_specack() {
    Peer* h = &E.pl[0];
    if (!h->present) return;
    uint8_t b[HDR + 8];
    int n = put_hdr(b, P_SPECACK, h);
    wr32(b + n, (uint32_t)E.sp_have); n += 4;
    wr32(b + n, (uint32_t)(E.frame < 0 ? 0 : E.frame)); n += 4;
    tx_to(h, b, n);
}

void hist_put(const HdPad pads[4]) {
    if (!E.hist_np) {
        uint8_t mask = 0;
        uint32_t max_slot = 0;
        for (int q = 0; q < MAXP; q++) {
            if (E.pl[q].present) {
                mask |= (uint8_t)(1u << q);
                max_slot = (uint32_t)(q + 1);
            }
        }
        if (max_slot == 0) max_slot = (uint32_t)E.nplayers;
        E.hist_np = (uint8_t)max_slot;
        E.hist_mask = mask;
    }
    uint32_t np = E.hist_np;
    if (np < 1 || np > MAXP) return;
    uint32_t need = (E.hist_frames + 1) * np * 9;
    if (need > E.hist_cap) {
        uint32_t cap = E.hist_cap ? E.hist_cap * 2 : 64 * 1024;
        while (cap < need) cap *= 2;
        if (cap > 12u * 1024 * 1024) return; /* about an hour of 4 players: later frames are not kept */
        uint8_t* nb = (uint8_t*)realloc(E.hist, cap);
        if (!nb) return;
        E.hist = nb;
        E.hist_cap = cap;
    }
    for (uint32_t p = 0; p < np; p++) pad_put(E.hist + (E.hist_frames * np + p) * 9, pads[p]);
    E.hist_frames++;
}

void hist_append(int32_t f, const HdPad pads[4]) {
    if (E.max_spec <= 0 || !E.host) return;
    if (f != (int32_t)E.hist_frames) {
        if (f < (int32_t)E.hist_frames) { if (f == 0) E.hist_frames = 0; else return; }   /* a new game on this object: restart the history */
        /* frames the game ran without passing here (a game's first tick after a spectator joined early): the players' rings still hold them */
        while ((int32_t)E.hist_frames < f && f - (int32_t)E.hist_frames < RING - 8) {
            int32_t g = (int32_t)E.hist_frames;
            HdPad fill[4];
            memset(fill, 0, sizeof fill);
            for (int q = 0; q < 4 && q < MAXP; q++) if (E.pl[q].present) fill[q] = E.pl[q].ring[g & (RING - 1)];
            uint32_t before = E.hist_frames;
            hist_put(fill);
            if (E.hist_frames == before) return;
        }
        if ((int32_t)E.hist_frames != f) return;
        hdnet_log("hdnet: spectator history refilled up to frame %d", f);
    }
    hist_put(pads);
}

void send_spectators() {
    if (!E.host || E.max_spec <= 0 || !E.hist || !E.hist_np) return;
    int np = E.hist_np;
    if (np < 1 || np > MAXP) return;
    int per = (MAXPKT - HDR - 6 - 8) / (np * 9);
    if (per < 1) return;
    if (per > 255) per = 255;
    for (int si = 0; si < MAXS; si++) {
        Peer* p = &E.sp[si];
        if (!p->present) continue;
        int64_t first = (int64_t)p->spec_ack + 1;
        { static uint32_t logged_session; static int32_t last_log; if (logged_session != E.session || (int32_t)E.hist_frames - last_log >= 600) { logged_session = E.session; last_log = (int32_t)E.hist_frames; hdnet_log("hdnet: stream to spectator %d: ack %d sim %d, frames held %d", si, p->spec_ack, p->spec_sim, (int) E.hist_frames); } }
        for (int k = 0; k < 3; k++) {
            if (first < 0 || first >= (int64_t)E.hist_frames) break;
            int64_t lastf = (int64_t)E.hist_frames - 1;
            int64_t lim = (int64_t)p->spec_sim + (int64_t)(RING - 32); /* the spectator's ring window */
            if (lastf > lim) lastf = lim;
            if (first > lastf) break;
            int64_t count = lastf - first + 1;
            if (count <= 0) break;
            if (count > per) count = per;
            if (first + count > (int64_t)E.hist_frames) count = (int64_t)E.hist_frames - first;
            if (count <= 0) break;
            uint8_t b[MAXPKT];
            int n = put_hdr(b, P_SPEC, p);
            wr32(b + n, (uint32_t)first); n += 4;
            b[n++] = (uint8_t)count; b[n++] = (uint8_t)((E.hist_mask << 4) | (np & 0x0f));
            size_t pay = (size_t)count * (size_t)np * 9u;
            if ((size_t)n + pay + 8u > sizeof b) break;
            memcpy(b + n, E.hist + (size_t)first * (size_t)np * 9u, pay); n += (int)pay;
            wr32(b + n, (uint32_t)E.last_ck_frame); n += 4;
            wr32(b + n, E.last_ck); n += 4;
            tx_to(p, b, n);
            first += count;
        }
    }
}

/* ---- lockstep ------------------------------------------------------------------------------------------------------------ */
bool avail(Peer* p, int32_t f) { return f <= p->have || (p->gone && f > p->gone_after); }

bool stall_ui(uint64_t t0, uint64_t now) {
    int ms = (int)((now - t0) / 1000);
    E.stalled_ms_cur = ms;
    if (ms >= 40 && now - E.stall_cb_at > 16000 && E.cb.on_stall && !E.in_stall_cb) {
        E.stall_cb_at = now;
        E.in_stall_cb = true;
        E.cb.on_stall(ms, E.cb.ud);
        E.in_stall_cb = false;
        return true;
    }
    return false;
}

/* Wait (bounded) until every input of frame f is here. False: the session ended while waiting. */
bool wait_frame(int32_t f) {
    uint64_t t0 = now_us();
    uint64_t last_send = t0;
    int fast_resends = 0;
    bool waited = false;
    uint64_t limit = (uint64_t)(E.cfg.reconnect_ms ? E.cfg.reconnect_ms : 30000) * 1000ull;
    for (;;) {
        pump();
        if (E.state == HDNET_ENDED) return false;
        int missing = -1;
        if (E.spec) {
            if (E.sp_have < f) missing = 0;
        } else {
            for (int i = 0; i < MAXP; i++)
                if (!is_me_player(i) && E.pl[i].present && !avail(&E.pl[i], f)) { missing = i; break; }
        }
        if (missing < 0) break;
        uint64_t now = now_us();
        if (!waited) { waited = true; E.st.stalls++; }
        /* Fast 4 ms resend during initial stall burst (capped at 6 per frame to avoid flooding),
         * then back off to 16 ms (50 ms during long reconnects). */
        uint64_t resend_iv = (fast_resends < 6) ? 4000ull : ((now - t0 < 500000ull) ? 16000ull : 50000ull);
        if (now - last_send >= resend_iv) {
            last_send = now;
            if (fast_resends < 6) fast_resends++;
            if (E.spec) send_specack();
            else send_inputs();
        }
        Peer* mp = &E.pl[missing];
        uint64_t silent = now - (mp->last_rx ? mp->last_rx : t0);
        if (!E.spec && E.nplayers > 2 && (mp->gone || silent > 500000ull) && now - mp->relay_req_at > 100000ull) {
            /* H7: ask the other players for the frames of the gone (or silent) player they hold; who knows it left forwards them */
            mp->relay_req_at = now;
            send_relayreq(missing);
        }
        if (mp->gone) {
            if (!mp->gone_wait_since) mp->gone_wait_since = now;
            if (now - mp->gone_wait_since > (E.nplayers > 2 ? 3000000ull : 500000ull)) {
                /* Peer already sent BYE and its final frames never arrived, not even through another player: leave, and SAY so (BYE) so the
                 * remaining players carry on without this console instead of waiting for it (no silent split of the room) */
                hdnet_log("hdnet: frames of player %d up to %d never arrived (have %d); leaving the match", missing, mp->gone_after, mp->have);
                end_session(E.pending_bye_reason ? E.pending_bye_reason : HDNET_END_LEFT, true);
                return false;
            }
        } else mp->gone_wait_since = 0;
        if (silent > 1500000ull && !mp->reconnecting && !mp->gone) {
            mp->reconnecting = true;
            hdnet_log("hdnet: peer %d silent for %d ms, waiting for it to come back", missing, (int)(silent / 1000));
            event(HDNET_EV_RECONNECTING, missing);
            if (E.state == HDNET_RUNNING) set_state(HDNET_RECONNECTING);
        }
        if (silent > limit || now - t0 > limit) {
            hdnet_log("hdnet: gave up waiting for peer %d at frame %d (%d ms)", missing, f, (int)((now - t0) / 1000));
            end_session(HDNET_END_TIMEOUT, true);
            return false;
        }
        stall_ui(t0, now);
        hdnet_sleep_us(250);
    }
    if (waited) {
        uint64_t now = now_us();
        uint32_t ms = (uint32_t)((now - t0) / 1000);
        E.st.stall_ms += ms;
        if (ms > E.st.max_stall_ms) E.st.max_stall_ms = ms;
        if (ms > 500) E.last_stall_end = now;
        if (ms >= 8) {
            E.stall_triggered = true;
            E.last_real_stall_frame = f;
            if (E.stall_window_start < 0 || f - E.stall_window_start > 60) {
                E.stall_window_start = f;
                E.stall_window_count = 1;
            } else {
                E.stall_window_count++;
            }
        }
    }
    return true;
}

void adapt_delay(const HdPad& cur) {
    (void)cur;
    enum { DELAY_UP_FRAMES = 16, DELAY_DOWN_FRAMES = 105, DELAY_STALL_COOLDOWN = 60, DELAY_BACKOFF_CLEAN_FRAMES = 600 };
    int s = E.cfg.delay;
    if (s > 0) {
        int want = setting_to_delay(s);
        E.stall_triggered = false;
        E.delay_up = 0;
        E.delay_stable = 0;
        E.delay_down_backoff = 0;
        if (want != E.delay) {
            int prev = E.delay;
            E.delay = want;
            hdnet_log("hdnet: manual input delay %s to %d", want > prev ? "up" : "down", E.delay);
            event(HDNET_EV_DELAY, E.delay);
            if (E.delay_hist_n < 8) E.delay_hist[E.delay_hist_n++] = (E.frame << 4) | E.delay;
        }
        return;
    }
    /* Reset step-down backoff after a clean 10 s (600-frame) stall-free stretch. */
    if (E.delay_down_backoff > 0 &&
        (E.last_real_stall_frame < 0 || E.frame - E.last_real_stall_frame >= DELAY_BACKOFF_CLEAN_FRAMES)) {
        E.delay_down_backoff = 0;
    }
    int want = auto_delay();
    bool stalled = E.stall_triggered;
    E.stall_triggered = false;
    if (stalled && ((want > E.delay) || (E.stall_window_count >= 2 && E.delay < 6))) {
        E.delay++;
        E.delay_up = 0;
        E.delay_stable = 0;
        if (E.delay_down_backoff < 2) E.delay_down_backoff++;
        if (want <= E.delay) E.stall_window_count = 0;
        hdnet_log("hdnet: input delay up to %d (stall, rtt %.0f ms, jitter %.1f ms)", E.delay, worst_rtt(), worst_jit());
        event(HDNET_EV_DELAY, E.delay);
        if (E.delay_hist_n < 8) E.delay_hist[E.delay_hist_n++] = (E.frame << 4) | E.delay;
        return;
    }
    if (want > E.delay) {
        E.delay_stable = 0;
        if (++E.delay_up >= DELAY_UP_FRAMES) {
            E.delay++;
            E.delay_up = 0;
            hdnet_log("hdnet: input delay up to %d (rtt %.0f ms, jitter %.1f ms)", E.delay, worst_rtt(), worst_jit());
            event(HDNET_EV_DELAY, E.delay);
            if (E.delay_hist_n < 8) E.delay_hist[E.delay_hist_n++] = (E.frame << 4) | E.delay;
        }
    } else if (want < E.delay) {
        E.delay_up = 0;
        bool cool = E.last_real_stall_frame < 0 || (E.frame - E.last_real_stall_frame >= DELAY_STALL_COOLDOWN);
        int down_frames = DELAY_DOWN_FRAMES << E.delay_down_backoff; /* 105 -> 210 -> 420 */
        if (cool && ++E.delay_stable >= down_frames) {
            /* Stepping down by 1 never mutates self.ring[0..E.written]: frame (f + E.delay) was
             * already written on the prior tick, so the write loop naturally skips 1 tick while
             * keeping self.ring contiguous and wire-identical across all peers. */
            E.delay--;
            E.delay_stable = 0;
            hdnet_log("hdnet: input delay down to %d", E.delay);
            event(HDNET_EV_DELAY, E.delay);
            if (E.delay_hist_n < 8) E.delay_hist[E.delay_hist_n++] = (E.frame << 4) | E.delay;
        }
    } else {
        E.delay_up = 0;
        E.delay_stable = 0;
    }
}

void reset_peer(Peer* p) { new (p) Peer(); }

void reset_session() {
    for (int i = 0; i < MAXP; i++) reset_peer(&E.pl[i]);
    for (int i = 0; i < MAXS; i++) reset_peer(&E.sp[i]);
    E.me = -1; E.spec = false; E.host = false; E.nplayers = 0; E.seed = 0; E.fixes = 0; E.session = 0; E.end_reason = 0; E.end_text[0] = 0;
    E.bye_linger_until = 0;
    E.app_n = 0;
    stream_reset();
    memset(&E.st, 0, sizeof E.st);
    E.delay_hist_n = 0;
    E.delay = is_local_link() ? 1 : 2;
    E.delay_up = 0;
    E.delay_stable = 0;
    E.stall_triggered = false;
    E.last_real_stall_frame = -1;
    E.stall_window_start = -1;
    E.stall_window_count = 0;
    free(E.hist); E.hist = NULL; E.hist_cap = 0; E.hist_np = 0; E.hist_mask = 0;
    E.stall_cb_at = 0; E.last_stall_end = 0;
    hdnet_rules_default(&E.session_rules);
    E.has_session_rules = false;
}

uint32_t random_session() {
    uint32_t v = 0;
    for (int tries = 0; tries < 3; tries++)
        if (NpNet::SystemRandom(0, &v, sizeof v) && v != 0) return v;
    hdnet_log("hdnet: the system RNG failed; session id from the clock (the link itself stays keyed by hdnet_auth)");
    uint64_t t = now_us();
    v = (uint32_t)(t ^ (t >> 32) ^ ((uintptr_t)&E >> 4) * 2654435761u);
    v ^= v << 13; v ^= v >> 17; v ^= v << 5;
    return v ? v : 1;
}

void hex8(char* o, uint32_t v) { static const char h[] = "0123456789abcdef"; for (int i = 7; i >= 0; i--) { o[i] = h[v & 15]; v >>= 4; } o[8] = 0; }

} // namespace

/* ======================================================================================================================== */
extern "C" {

int hdnet_init(const HdnetConfig* cfg, const HdnetCallbacks* cb) {
    if (E.up) hdnet_shutdown();
    E.cfg = *cfg;
    E.cfg.delay = setting_to_delay(E.cfg.delay);
    if (E.cfg.delay == 0) {
        const char* env_d = HDNET_DEVENV("HDNET_DELAY");
        if (env_d && env_d[0]) E.cfg.delay = setting_to_delay(atoi(env_d));
        else if (g_manual_delay >= 0) E.cfg.delay = g_manual_delay;
    }
    if (cb) E.cb = *cb; else memset(&E.cb, 0, sizeof E.cb);
    memset(E.my_name, 0, sizeof E.my_name);
    snprintf(E.my_name, sizeof E.my_name, "%s", cfg->name && cfg->name[0] ? cfg->name : "Player");
    E.port = cfg->port ? cfg->port : (uint16_t)HDNET_PORT;
    E.tx = cfg->transport == HDNET_TX_VLINK ? hdnet_tx_vlink_create() : hdnet_tx_udp_create();
    if (!E.tx) return -2;
    if (!cfg->no_auth && !E.tx->authenticated() && !HDNET_DEVENV("HDNET_NOAUTH")) E.tx = hdnet_tx_auth_wrap(E.tx);   /* the direct paths: X25519 + XChaCha20-Poly1305 per pair */
    E.tx->set_fingerprint(cfg->fingerprint);
    if (!E.tx->open(E.port)) { delete E.tx; E.tx = NULL; return -1; }
    E.port = E.tx->local_port();
    E.max_players = cfg->max_players >= 2 && cfg->max_players <= 4 ? cfg->max_players : 2;
    E.max_spec = cfg->max_spectators < 0 ? 0 : (cfg->max_spectators > MAXS ? MAXS : cfg->max_spectators);
    reset_session();
    E.state = HDNET_IDLE;
    E.up = true;
    update_lockstep_flag();
    hdnet_log("hdnet: up on %s port %u (fingerprint %08x)", E.tx->name(), E.port, cfg->fingerprint);
    return 0;
}

void hdnet_shutdown(void) {
    if (!E.up) return;
    if (E.state != HDNET_IDLE && E.state != HDNET_ENDED) hdnet_leave();
    if (E.tx) { E.tx->close(); delete E.tx; E.tx = NULL; }
    free(E.hist); E.hist = NULL; E.hist_cap = 0;
    E.up = false;
    update_lockstep_flag();
}

void hdnet_poll(void) {
    if (!E.up) return;
    pump();
}

int hdnet_host(void) {
    if (!E.up) return -1;
    reset_session();
    E.nbanned = 0;
    E.ban_next = 0;
    E.host = true; E.me = 0;
    E.session = random_session();
    E.state = HDNET_HOSTING;
    update_lockstep_flag();
    E.pl[0].present = true;
    snprintf(E.pl[0].name, HDNET_NAME_MAX, "%s", E.my_name);
    E.pl[0].addr.ip = 0; E.pl[0].addr.port = E.port;
    E.nplayers = 1;
    event(HDNET_EV_STATE, (int)E.state);
    hdnet_log("hdnet: hosting (session %08x, up to %d players, %d spectators)", E.session, E.max_players, E.max_spec);
    return 0;
}

int hdnet_join_slot(const HdnetAddr* host, int as_spectator, int want_slot) {
    if (!E.up || !host) return -1;
    reset_session();
    E.want_slot = want_slot >= 1 && want_slot < HDNET_MAX_PLAYERS ? want_slot : -1;
    E.host = false;
    E.spec = as_spectator != 0; /* until the welcome says otherwise; used by the JOIN role byte */
    E.host_addr = *host;
    E.pl[0].addr = *host;
    E.state = HDNET_JOINING;
    update_lockstep_flag();
    E.join_started = now_us();
    E.pl[0].join_sent = 0;
    event(HDNET_EV_STATE, (int)E.state);
    hdnet_log("hdnet: joining %u.%u.%u.%u:%u", host->ip >> 24, (host->ip >> 16) & 255, (host->ip >> 8) & 255, host->ip & 255, host->port);
    pump();
    return 0;
}

int hdnet_join(const HdnetAddr* host, int as_spectator) { return hdnet_join_slot(host, as_spectator, -1); }

int hdnet_host_start(uint32_t seed) {
    if (!E.up || !E.host || E.state != HDNET_HOSTING) return -1;
    int n = 0;
    for (int i = 0; i < MAXP; i++) if (E.pl[i].present) n++;
    if (n < 2) return -2;
    E.nplayers = n;
    E.seed = seed;
    E.fixes = my_fixes(); /* the lowest level of everyone in the room */
    for (int i = 0; i < MAXP; i++) if (!is_me_player(i) && E.pl[i].present && E.pl[i].fixes < E.fixes) E.fixes = E.pl[i].fixes;
    for (int i = 0; i < MAXS; i++) if (E.sp[i].present && E.sp[i].fixes < E.fixes) E.fixes = E.sp[i].fixes;
    stream_reset();
    uint8_t s[RELMAX];
    E.round++;
    wr32(s, seed);
    s[4] = E.round;
    int k = 5 + roster_put(s + 5);
    s[k++] = E.session_rules.ucf;
    s[k++] = E.session_rules.wide;
    s[k++] = 1;
    s[k++] = 1;
    s[k++] = E.session_rules.match_flags;
    s[k++] = E.fixes;
    rel_all(R_START, s, k, true);
    set_state(HDNET_READY);
    event(HDNET_EV_START, 0);
    hdnet_log("hdnet: START sent (seed %08x, %d players, fixes %d)", seed, n, E.fixes);
    pump();
    return 0;
}

int hdnet_begin(void) {
    if (!E.up || E.state != HDNET_READY) return -1;
    uint64_t t0 = now_us();
    if (E.spec) {
        E.frame = 0;
        E.begin_us = now_us();
        set_state(HDNET_RUNNING);
        return 0;
    }
    /* initial delay from what the lobby measured */
    E.delay = E.cfg.delay > 0 ? setting_to_delay(E.cfg.delay) : auto_delay();
    E.delay_up = 0;
    E.delay_stable = 0;
    E.delay_down_backoff = 0;
    E.stall_triggered = false;
    E.last_real_stall_frame = -1;
    E.stall_window_start = -1;
    E.stall_window_count = 0;
    HdPad neutral;
    memset(&neutral, 0, sizeof neutral);
    Peer& self = E.pl[E.me];
    for (int w = 0; w < E.delay; w++) self.ring[w] = neutral;
    E.written = E.delay - 1;
    self.begin_round = E.round;
    uint8_t br = E.round;
    rel_all(R_BEGIN, &br, 1, false);
    uint64_t last = 0;
    for (;;) {
        pump();
        if (E.state == HDNET_ENDED) return -2;
        bool all = true;
        for (int i = 0; i < MAXP; i++)
            if (E.pl[i].present && !E.pl[i].gone && E.pl[i].begin_round != E.round) all = false;
        if (all) break;
        uint64_t now = now_us();
        if (now - t0 > 20000000ull) {
            for (int i = 0; i < MAXP; i++)
                if (E.pl[i].present) hdnet_log("hdnet: begin barrier: peer %d begin_round=%d queued=%d tx_seq=%u rx_expect=%u last_rx %d ms ago", i,
                    E.pl[i].begin_round, E.pl[i].qn, E.pl[i].tx_seq, E.pl[i].rx_expect, (int)((now - E.pl[i].last_rx) / 1000));
            end_session(HDNET_END_TIMEOUT, true);
            return -3;
        }
        if (now - last > 8000) { last = now; for (int i = 0; i < MAXP; i++) if (!is_me_player(i) && E.pl[i].present) rel_flush(&E.pl[i], now); }
        stall_ui(t0, now);
        hdnet_sleep_us(500);
    }
    int others = 0;
    for (int i = 0; i < MAXP; i++) if (!is_me_player(i) && E.pl[i].present && !E.pl[i].gone) others++;
    if (others == 0) {   /* everybody left or was dropped between START and now: no match with nobody */
        end_session(HDNET_END_LEFT);
        return -2;
    }
    /* make sure our BEGIN is acknowledged-or-in-flight before we start sending inputs on top of it */
    E.frame = 0;
    E.begin_us = now_us();
    E.last_ck_frame = -1;
    set_state(HDNET_RUNNING);
    hdnet_log("hdnet: lockstep begins (delay %d, %d players, seed %08x)", E.delay, E.nplayers, E.seed);
    return 0;
}

void hdnet_leave(void) {
    if (!E.up) return;
    if (E.state == HDNET_IDLE || E.state == HDNET_ENDED) return;
    send_bye_burst(HDNET_END_LEFT);
    end_session(HDNET_END_CANCELLED, false);
}

void hdnet_kick(int slot) {
    if (!E.up || !E.host || E.state != HDNET_HOSTING) return;
    Peer* p = (slot >= 0x80 && (slot & 0x7f) < MAXS) ? &E.sp[slot & 0x7f] : (is_player(slot) && slot != 0 ? &E.pl[slot] : NULL);
    if (!p || !p->present) return;
    rel_send(p, R_KICK, NULL, 0);
    rel_flush(p, now_us());
    Engine::Banned& ban = E.banned[E.ban_next];
    E.ban_next = (E.ban_next + 1) % Engine::MAX_BANNED;
    if (E.nbanned < Engine::MAX_BANNED) E.nbanned++;
    ban.addr = p->addr;
    ban.has_key = E.tx && E.tx->peer_key(p->addr, ban.key);
    p->present = false;
    if (slot < 0x80) { E.nplayers--; broadcast_roster(); }
    event(HDNET_EV_PEER_LEFT, slot);
}

void hdnet_reset(void) {
    if (!E.up) return;
    reset_session();
    E.state = HDNET_IDLE;
    update_lockstep_flag();
}

HdnetState hdnet_state(void) { return E.state; }
int32_t hdnet_desync_frame(void) { return E.desync_frame; }
int hdnet_end_reason(void) { return E.end_reason; }
const char* hdnet_end_text(void) { return E.end_text; }
int hdnet_my_slot(void) { return E.me < 0 ? -1 : (E.spec ? (0x80 | E.me) : E.me); }
int hdnet_player_count(void) {
    int n = 0;
    for (int i = 0; i < MAXP; i++) if (E.pl[i].present) n++;
    return n;
}
uint32_t hdnet_seed(void) { return E.seed; }
int hdnet_fixes_level(void) { return E.fixes; }
/* Is a player still in the match, as the game may use it: the same answer on every console at the same frame. Judged on the frame before the one in work, whose
 * inputs every console has: whoever got past the last frame of a player who left knows that he left. (peer_info().present stays true for him.) */
int hdnet_slot_active(int slot) {
    if (!is_player(slot) || !E.pl[slot].present) return 0;
    if (!lockstep_on()) return 1;
    return !(E.pl[slot].gone && E.frame - 1 > E.pl[slot].gone_after);
}
int32_t hdnet_frame(void) { return lockstep_on() ? E.frame : -1; }
bool hdnet_is_spectator(void) { return E.spec; }

int hdnet_peer_info(int slot, HdnetPeerInfo* out) {
    Peer* p = slot >= 0x80 ? (slot - 0x80 < MAXS ? &E.sp[slot - 0x80] : NULL) : (is_player(slot) ? &E.pl[slot] : NULL);
    memset(out, 0, sizeof *out);
    if (!p || !p->present) return 0;
    out->present = 1; out->slot = slot; out->spectator = slot >= 0x80;
    out->connected = (slot == hdnet_my_slot()) || (now_us() - p->last_rx < 1000000ull);
    memcpy(out->name, p->name, HDNET_NAME_MAX);
    out->addr = p->addr;
    out->rtt_ms = p->rtt < 0 ? -1 : (int)(p->rtt + 0.5);
    out->jitter_ms = (int)(p->jit + 0.5);
    out->loss_permille = p->loss_permille;
    return 1;
}

void hdnet_stats(HdnetStats* o) {
    HdnetStats s = E.st;
    s.delay_setting = E.cfg.delay;
    s.delay_frames = E.delay;
    double r = worst_rtt();
    s.rtt_ms = r < 0 ? -1 : (int)(r + 0.5);
    s.jitter_ms = (int)(worst_jit() + 0.5);
    s.loss_permille = worst_loss();
    s.frame = lockstep_on() ? E.frame : -1;
    uint64_t now = now_us();
    int q = 0;
    if (E.state == HDNET_RECONNECTING) q = 3;
    else if (E.last_stall_end && now - E.last_stall_end < 2000000ull) q = 2;
    else if (s.loss_permille > 20 || s.jitter_ms > 30 || (E.stalled_ms_cur > 100 && now - E.stall_cb_at < 1000000ull)) q = 1;
    s.quality = q;
    s.lead_x100 = (int)(lead_max() * 100.0);
    *o = s;
}

void hdnet_set_manual_delay(int frames) {
    int d = setting_to_delay(frames);
    g_manual_delay = d;
    E.cfg.delay = d;
    E.delay_up = 0;
    E.delay_stable = 0;
    E.delay_down_backoff = 0;
}

int hdnet_get_manual_delay(void) {
    if (E.up) return E.cfg.delay;
    return g_manual_delay >= 0 ? g_manual_delay : 0;
}

void hdnet_set_delay(int setting) { hdnet_set_manual_delay(setting); }

int hdnet_chat_phrase(int id) {
    if (!E.up || id < 0 || id >= HDNET_PHRASE_COUNT) return -1;
    if (E.state == HDNET_IDLE || E.state == HDNET_ENDED || E.state == HDNET_JOINING) return -2;
    uint64_t now = now_us();
    if (E.last_chat_us && now - E.last_chat_us < 700000ull) return -3;
    E.last_chat_us = now;
    uint8_t b = (uint8_t)id;
    rel_all(R_CHAT_PHRASE, &b, 1, false);
    if (E.state == HDNET_LOBBY && !E.host && E.pl[0].present) {} /* roster peers are reached directly */
    return 0;
}

int hdnet_chat_text(const char* utf8) {
    if (!E.up || !utf8) return -1;
    size_t l = strlen(utf8);
    if (l == 0 || l > HDNET_TEXT_MAX) return -1;
    if (E.state == HDNET_IDLE || E.state == HDNET_ENDED || E.state == HDNET_JOINING) return -2;
    uint64_t now = now_us();
    if (E.last_chat_us && now - E.last_chat_us < 700000ull) return -3;
    E.last_chat_us = now;
    rel_all(R_CHAT_TEXT, utf8, (int)l, false);
    return 0;
}

int hdnet_lan_listen(int on) {
    E.lan_on = on != 0;
    if (!on) memset(E.lan, 0, sizeof E.lan);
    return 0;
}

int hdnet_lan_list(HdnetLanEntry* out, int max) {
    if (!E.up) return 0;
    pump();
    uint64_t now = now_us();
    int n = 0;
    for (int i = 0; i < 8; i++) {
        if (!E.lan[i].used) continue;
        if (now - E.lan[i].at > 4000000ull) { E.lan[i].used = false; continue; }
        if (n < max) { out[n] = E.lan[i].e; out[n].age_ms = (int)((now - E.lan[i].at) / 1000); n++; }
    }
    return n;
}

size_t hdnet_report_json(char* buf, size_t cap) {
    if (!E.up || !buf || cap < 64) return 0;
    char fp[9];
    hex8(fp, E.cfg.fingerprint);
    HdnetStats s;
    hdnet_stats(&s);
    size_t n = 0;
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
    if (!append("{\"v\":1,\"proto\":%d,\"fp\":\"%s\",\"frame\":%d,\"delay\":%d,\"rtt\":%d,\"jitter\":%d,\"loss\":%d,"
                "\"stalls\":%u,\"stall_ms\":%u,\"max_stall_ms\":%u,\"resent\":%u,\"desyncs\":%u,\"desync_frame\":%d,\"end\":%d,"
                "\"players\":%d,\"fixes\":%d,\"delays\":[",
                HDNET_PROTO, fp, s.frame, s.delay_frames, s.rtt_ms, s.jitter_ms, s.loss_permille, s.stalls, s.stall_ms,
                s.max_stall_ms, s.resent, s.desyncs, E.desync_frame, E.end_reason, E.nplayers, E.fixes)) return 0;
    for (int i = 0; i < E.delay_hist_n; i++) {
        if (n + 40 >= cap) break;
        if (!append("%s[%d,%d]", i ? "," : "", E.delay_hist[i] >> 4, E.delay_hist[i] & 15)) return 0;
    }
    if (!append("],\"ck\":[")) return 0;
    bool first = true;
    for (int k = 0; k < CKN; k++) {
        if (E.my_ckf[k] < 0) continue;
        if (n + 40 >= cap) break;
        char h[9];
        hex8(h, E.my_ck[k]);
        if (!append("%s[%d,\"%s\"]", first ? "" : ",", E.my_ckf[k], h)) return 0;
        first = false;
    }
    if (!append("]}")) return 0;
    return n;
}

void hdnet_core_set_session_rules(const HdnetRules* r) {
    if (r) {
        E.session_rules = *r;
        hdnet_rules_enforce_net(&E.session_rules);
        E.has_session_rules = true;
    } else {
        hdnet_rules_default(&E.session_rules);
        E.has_session_rules = false;
    }
}

int hdnet_core_get_session_rules(HdnetRules* out) {
    if (out) {
        *out = E.session_rules;
        hdnet_rules_enforce_net(out);
    }
    return E.has_session_rules ? 1 : 0;
}


/* ---- game-facing per-tick API ------------------------------------------------------------------------------------------- */
bool hdnet_lockstep(void) { return __atomic_load_n(&E.lockstep_active, __ATOMIC_ACQUIRE) != 0; }

bool hdnet_tick_begin(const HdPad* local, HdPad out[4], uint8_t present[4]) {
    HdPad neutral;
    memset(&neutral, 0, sizeof neutral);
    for (int i = 0; i < 4; i++) { out[i] = neutral; present[i] = 0; }
    if (!hdnet_lockstep()) return false;
    int32_t f = E.frame;
    pump();
    if (E.state == HDNET_ENDED) return false;
    if (E.pending_bye_end_after >= 0 && f > E.pending_bye_end_after) {
        int r = E.pending_bye_reason ? E.pending_bye_reason : HDNET_END_LEFT;
        E.pending_bye_end_after = -1;
        end_session(r, false);
        return false;
    }
    if (!E.spec) {
        adapt_delay(*local);
        Peer& self = E.pl[E.me];
        HdPad s = *local;
        s.ex = E.want_exit ? (uint8_t)(0x80 | (E.scene_seq & 0x7f)) : 0;
        for (int32_t w = E.written + 1; w <= f + E.delay; w++) { self.ring[w & (RING - 1)] = s; E.written = w; }
        send_inputs();
    } else {
        send_specack();
    }
    if (!wait_frame(f)) return false;
    const uint8_t mark = (uint8_t)(0x80 | (E.scene_seq & 0x7f));
    HdPad all[4];
    for (int p = 0; p < 4; p++) {
        HdPad v = neutral;
        if (E.spec) {
            if (p < MAXP && E.sp_present[p]) { v = E.sp_ring[f & (RING - 1)][p]; present[p] = 1; }
        } else if (E.pl[p].present) {
            present[p] = 1;
            if (p == E.me) v = E.pl[p].ring[f & (RING - 1)];
            else if (f <= E.pl[p].have) v = E.pl[p].ring[f & (RING - 1)];
            else { v.ex = mark; } /* the player left: neutral pad, counts as "scene exit asked" */
        }
        if (present[p] && v.ex == mark && E.first_flag[p] < 0) E.first_flag[p] = f;
        /* for the game a player who left is an unplugged controller: the character select frees the seat, the results do not wait for his START */
        if (!E.spec && E.pl[p].gone && f > E.pl[p].gone_after) present[p] = 0;
        all[p] = v;
        out[p] = v;
        out[p].ex = 0;
    }
    if (E.host && E.max_spec > 0) { hist_append(f, all); send_spectators(); }
    return true;
}

void hdnet_tick_checksum(int32_t frame, uint32_t ck) {
    int idx = frame & (CKN - 1);
    E.my_ck[idx] = ck; E.my_ckf[idx] = frame;
    E.last_ck_frame = frame; E.last_ck = ck;
    for (int i = 0; i < MAXP; i++) {
        Peer* p = &E.pl[i];
        if ((i == E.me && !E.spec) || !p->present) continue;
        if (E.spec && i != 0) continue;
        if (p->ckf[idx] == frame && p->ck[idx] != ck && !ck_keep_going(frame)) {
            hdnet_log("hdnet: checksum mismatch at frame %d vs peer %d (local %08x remote %08x)", frame, i, ck, p->ck[idx]);
            do_desync(frame);
            return;
        }
    }
    hdnet_ck_log(frame, ck);
}

bool hdnet_tick_end(void) {
    if (!hdnet_lockstep()) return false;
    E.frame++;
    if (E.spec) return E.sp_have - E.frame >= 4; /* behind the stream: run the next tick at once */
    return false;
}

bool hdnet_scene_hold(void) {
    if (!hdnet_lockstep()) return false;
    if (!E.want_exit) { E.want_exit = true; E.hold_since = 0; }
    bool all = true;
    for (int i = 0; i < MAXP; i++) {
        if (!E.pl[i].present) continue;
        if (E.spec ? !E.sp_present[i] : false) continue;
        if (E.first_flag[i] < 0) all = false;
    }
    if (all) {
        E.scene_seq++;
        E.want_exit = false;
        E.hold_since = -1;
        for (int i = 0; i < MAXP; i++) E.first_flag[i] = -1;
        return false;
    }
    if (++E.hold_since > 900) {
        hdnet_log("hdnet: scene hand-off never completed (frame %d); ending the match", E.frame);
        end_session(HDNET_END_TIMEOUT, true);
        return false;
    }
    return true;
}

uint64_t hdnet_pace_adjust_ns(void) {
    if (!hdnet_lockstep() || E.spec) return 0;
    double lead = lead_max();
    if (lead <= 0.5) return 0;
    double ns = (lead - 0.4) * 1.2e6;
    if (ns > 2.5e6) ns = 2.5e6;
    return (uint64_t)ns;
}

int32_t hdnet_pace_adjust_signed_us(void) {
    if (!hdnet_lockstep() || E.spec) return 0;
    double lead = lead_max();
    if (lead > 0.5) {
        double us = (lead - 0.4) * 1200.0;
        if (us > 2500.0) us = 2500.0;
        return (int32_t)us;
    }
    if (lead < -0.5) {
        double us = (-lead - 0.4) * 1000.0;
        if (us > 1500.0) us = 1500.0;
        return -(int32_t)us;
    }
    return 0;
}

bool hdnet_app_send(uint8_t type, const void* payload, int len) {
    if (!E.up || type < R_APP || len < 0 || len > RELMAX) return false;
    if (!lockstep_on() && E.state != HDNET_READY && E.state != HDNET_LOBBY && E.state != HDNET_HOSTING) return false;
    if (E.spec) {
        if (!E.pl[0].present || E.pl[0].qn >= RELQ - 2) return false;
    } else {
        for (int i = 0; i < MAXP; i++)
            if (!is_me_player(i) && E.pl[i].present && E.pl[i].qn >= RELQ - 2) return false;
    }
    rel_all(type, payload, len, false);
    return true;
}

int hdnet_app_recv(uint8_t* type, void* payload, int max) {
    if (E.app_n == 0 || !type || !payload || max < 0) return -1;
    Engine::App a = E.app[0];
    memmove(&E.app[0], &E.app[1], sizeof(Engine::App) * (size_t)(E.app_n - 1));
    E.app_n--;
    *type = a.type;
    int l = (int)a.len > (int)RELMAX ? (int)RELMAX : (int)a.len;
    if (l > max) l = max;
    if (l > 0) memcpy(payload, a.data, (size_t)l);
    return l;
}

} // extern "C"

#ifndef MELEE_VITA_RELEASE
extern "C" void hdnet_test_mute_peer(int slot, int on) {
    if (slot >= 0 && slot < MAXP) { if (on) g_test_mute |= 1u << slot; else g_test_mute &= ~(1u << slot); }
}
#endif

extern "C" void hdnet_ck_log(int32_t frame, uint32_t ck) {
    static FILE* f;
    static int init;
    if (!init) {
        init = 1;
        const char* p = HDNET_DEVENV("HDNET_CK_LOG");
        if (p && p[0]) f = fopen(p, "w");
    }
    if (!f) return;
    fprintf(f, "%d %08x\n", frame, ck);
    if ((frame & 31) == 0) fflush(f);
}
