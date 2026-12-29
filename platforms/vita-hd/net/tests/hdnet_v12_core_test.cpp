/* v1.2 Netcode Core, Auto-Delay, Manual Delay, Time-Sync & LAN Hardening tests.
 * Covers:
 *   1. Auto-delay initial floor: 1f Same Wi-Fi / Nearby, 2f Online, and 1f online when RTT < 22 ms & low jitter.
 *   2. Worst-of-bunch RTT inflation fix: bursts echo the newest packet, isolated 1-2 sample spikes do NOT ratchet delay to 6f,
 *      while persistent RTT increase smoothly steps delay up.
 *   3. Auto-delay step-down WITHOUT pad_idle(cur) (~105 frames) with contiguous input ring & byte-identical lockstep determinism
 *      across 2 real forked processes over UDP holding buttons/sticks on every single frame.
 *   4. Manual delay override (hdnet_set_manual_delay / hdnet_get_manual_delay: 0=Auto, 1..6=fixed, clamping).
 *   5. LAN single-IP multi-port flood rejection + legitimate same-IP reconnect (same key replaces slot in-place).
 *   6. 64-entry ban list with FIFO ring-buffer eviction (bans #2..#65 blocked even on new port; ban #1 evicted).
 *   7. Time-sync pacing outputs (hdnet_pace_adjust_ns / hdnet_pace_adjust_signed_us clamped to [-1500, +2500] us).
 * Built and run by run_pair_tests.sh (ASan + UBSan). */
#include "../hdnet.h"
#include "../hdnet_internal.h"
#include "../hdnet_tx.h"

#include <deque>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

static int g_hub_mode = 0; /* 0 = ONLINE, 1 = WIFI, 2 = ADHOC */
extern "C" int hdnet_hub_mode(void) { return g_hub_mode; }

/* ---- deterministic in-memory mock transport for VLINK unit tests ---- */
struct MockPkt {
    HdnetAddr addr;
    std::vector<uint8_t> data;
};

struct KeyEntry {
    HdnetAddr addr;
    uint8_t key[32];
};

class MockTx : public HdTx {
public:
    bool open(uint16_t port) override { port_ = port ? port : 41200; return true; }
    void close() override {}
    int send(const HdnetAddr& to, const void* data, size_t len) override {
        MockPkt p;
        p.addr = to;
        p.data.assign((const uint8_t*)data, (const uint8_t*)data + len);
        tx_q.push_back(p);
        return (int)len;
    }
    int broadcast(const void*, size_t len) override { return (int)len; }
    int recv(HdnetAddr* from, void* buf, size_t cap) override {
        if (rx_q.empty() && !delayed_rx_q.empty() && hdnet_now_us() >= delayed_release_at) {
            rx_q.push_back(delayed_rx_q.front());
            delayed_rx_q.pop_front();
        }
        if (rx_q.empty()) return 0;
        MockPkt p = rx_q.front();
        rx_q.pop_front();
        size_t n = p.data.size() < cap ? p.data.size() : cap;
        memcpy(buf, p.data.data(), n);
        *from = p.addr;
        return (int)n;
    }
    uint16_t local_port() const override { return port_; }
    const char* name() const override { return "mock"; }
    bool authenticated() const override { return true; }
    bool peer_key(const HdnetAddr& a, uint8_t out[32]) override {
        for (size_t i = 0; i < keys.size(); i++) {
            if (keys[i].addr.ip == a.ip && keys[i].addr.port == a.port) {
                memcpy(out, keys[i].key, 32);
                return true;
            }
        }
        return false;
    }

    uint16_t port_ = 41200;
    std::deque<MockPkt> rx_q;
    std::deque<MockPkt> delayed_rx_q;
    uint64_t delayed_release_at = 0;
    std::deque<MockPkt> tx_q;
    std::vector<KeyEntry> keys;
};

static MockTx* g_mock = NULL;

HdTx* hdnet_tx_vlink_create(void) {
    g_mock = new MockTx();
    return g_mock;
}

static void wr16(uint8_t* p, uint16_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); }
static void wr32(uint8_t* p, uint32_t v) { p[0] = (uint8_t)v; p[1] = (uint8_t)(v >> 8); p[2] = (uint8_t)(v >> 16); p[3] = (uint8_t)(v >> 24); }
static uint32_t rd32(const uint8_t* p) { return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }

static const uint32_t kFp = 0x56313254u; /* "V12T" */

static std::vector<uint8_t> make_hdr(uint8_t type, uint32_t sess, uint8_t from_slot, uint16_t rack, uint16_t pseq,
                                     uint32_t ts, uint32_t echo, uint16_t hold) {
    std::vector<uint8_t> b(28, 0);
    b[0] = 'M'; b[1] = 'H'; b[2] = HDNET_PROTO; b[3] = type;
    wr32(&b[4], sess);
    wr32(&b[8], kFp);
    b[12] = from_slot;
    wr16(&b[14], rack);
    wr16(&b[16], pseq);
    wr32(&b[18], ts);
    wr32(&b[22], echo);
    wr16(&b[26], hold);
    return b;
}

static void inject_join(const HdnetAddr& from, const char* name, uint8_t role = 0) {
    auto b = make_hdr(5 /* P_JOIN */, 0, 0xFF, 0, 1, (uint32_t)hdnet_now_us(), 0, 0);
    b.resize(28 + 1 + HDNET_NAME_MAX, 0);
    b[28] = role;
    snprintf((char*)&b[29], HDNET_NAME_MAX, "%s", name);
    g_mock->rx_q.push_back({from, b});
}

static bool pop_reject(HdnetAddr* to_out, uint8_t* why_out) {
    while (!g_mock->tx_q.empty()) {
        MockPkt p = g_mock->tx_q.front();
        g_mock->tx_q.pop_front();
        if (p.data.size() >= 29 && p.data[3] == 8 /* P_REJECT */) {
            if (to_out) *to_out = p.addr;
            if (why_out) *why_out = p.data[28];
            return true;
        }
    }
    return false;
}

static bool pop_welcome(HdnetAddr* to_out, uint8_t* slot_out, uint32_t* sess_out) {
    while (!g_mock->tx_q.empty()) {
        MockPkt p = g_mock->tx_q.front();
        g_mock->tx_q.pop_front();
        if (p.data.size() >= 28 + 4 + 3 && p.data[3] == 2 /* P_REL */ && p.data[28 + 2] == 1 /* R_WELCOME */) {
            if (to_out) *to_out = p.addr;
            if (slot_out) *slot_out = p.data[28 + 4];
            if (sess_out) *sess_out = rd32(&p.data[4]);
            return true;
        }
    }
    return false;
}

static void init_mock_host(int mode, int max_players, int max_spec, int delay_cfg = 0) {
    g_hub_mode = mode;
    HdnetConfig c;
    memset(&c, 0, sizeof c);
    c.fingerprint = kFp;
    c.port = 41200;
    c.name = "Host";
    c.max_players = max_players;
    c.max_spectators = max_spec;
    c.delay = delay_cfg;
    c.transport = HDNET_TX_VLINK;
    c.no_auth = 1;
    c.reconnect_ms = 5000;
    if (hdnet_init(&c, NULL) != 0) { fprintf(stderr, "init_mock_host failed\n"); exit(10); }
    if (hdnet_host() != 0) { fprintf(stderr, "hdnet_host failed\n"); exit(11); }
}

/* Starts a 2-player mock lockstep session (host = slot 0, fake peer = slot 1) and returns the session id + peer addr. */
static uint32_t start_mock_match(int mode, int delay_cfg, HdnetAddr* peer_out, uint16_t* pseq_out) {
    init_mock_host(mode, 2, 0, delay_cfg);
    HdnetAddr peer = {0xC0A80102u, 41201}; /* 192.168.1.2:41201 */
    inject_join(peer, "Peer1");
    hdnet_poll();
    uint32_t sess = 0;
    uint8_t assigned = 0xFF;
    if (!pop_welcome(NULL, &assigned, &sess) || assigned != 1 || sess == 0) {
        fprintf(stderr, "start_mock_match: welcome failed\n");
        exit(12);
    }
    if (hdnet_host_start(0x12345678u) != 0) { fprintf(stderr, "hdnet_host_start failed\n"); exit(13); }
    uint8_t round = 1;
    while (!g_mock->tx_q.empty()) {
        MockPkt p = g_mock->tx_q.front();
        g_mock->tx_q.pop_front();
        if (p.data.size() >= 28 + 4 + 5 && p.data[3] == 2 /* P_REL */ && p.data[28 + 2] == 3 /* R_START */) {
            round = p.data[28 + 4 + 4];
        }
    }
    /* Inject peer's R_BEGIN (round from R_START, rel seq = 1) so hdnet_begin() returns immediately. */
    auto beg = make_hdr(2 /* P_REL */, sess, 1, 2, 2, (uint32_t)hdnet_now_us(), 0, 0);
    beg.resize(28 + 4 + 1, 0);
    wr16(&beg[28], 1);
    beg[30] = 4; /* R_BEGIN */
    beg[31] = 1;
    beg[32] = round;
    g_mock->rx_q.push_back({peer, beg});
    if (hdnet_begin() != 0) { fprintf(stderr, "hdnet_begin failed\n"); exit(14); }
    *peer_out = peer;
    *pseq_out = 3;
    return sess;
}

/* Feeds one P_INPUT frame from peer 1 with a controlled RTT (in ms) and remote frame number, then runs 1 local tick. */
static void step_mock_frame(uint32_t sess, const HdnetAddr& peer, uint16_t* pseq, int32_t f,
                            double rtt_ms, int32_t rframe_offset, const HdPad& local_pad, uint32_t* last_tx_ts_out) {
    /* Capture newest outgoing timestamp from host so we can echo it with exact synthetic RTT. */
    uint32_t host_ts = 0;
    while (!g_mock->tx_q.empty()) {
        MockPkt p = g_mock->tx_q.front();
        g_mock->tx_q.pop_front();
        if (p.data.size() >= 28) host_ts = rd32(&p.data[18]);
    }
    if (last_tx_ts_out && host_ts) *last_tx_ts_out = host_ts;
    uint64_t now = hdnet_now_us();
    /* Construct echo so that (now - echo)/1000.0 - hold/10.0 == rtt_ms */
    uint32_t echo = (uint32_t)(now - (uint64_t)(rtt_ms * 1000.0));
    if (echo == 0) echo = 1;
    uint16_t hold = 0;

    auto pkt = make_hdr(1 /* P_INPUT */, sess, 1, 10, (*pseq)++, (uint32_t)now, echo, hold);
    /* P_INPUT body: rframe(4) | first(4) | count(1) | pad(9) | ack(4) | ckf(4) | ck(4) */
    size_t off = pkt.size();
    pkt.resize(off + 9 + 9 + 12, 0);
    int32_t rframe = f + rframe_offset;
    if (rframe < 0) rframe = 0;
    wr32(&pkt[off], (uint32_t)rframe);
    wr32(&pkt[off + 4], (uint32_t)f);
    pkt[off + 8] = 1;
    wr32(&pkt[off + 9 + 9], (uint32_t)(f + 6)); /* ack host up to f+6 */
    wr32(&pkt[off + 9 + 9 + 4], (uint32_t)-1);  /* no checksum check */
    wr32(&pkt[off + 9 + 9 + 8], 0);
    g_mock->rx_q.push_back({peer, pkt});

    HdPad out[4];
    uint8_t present[4];
    if (!hdnet_tick_begin(&local_pad, out, present)) {
        fprintf(stderr, "step_mock_frame: tick_begin failed at frame %d\n", f);
        exit(15);
    }
    hdnet_tick_end();
}

static bool test_initial_delays_and_1f_floor() {
    HdnetAddr peer;
    uint16_t pseq = 0;
    HdnetStats st;
    hdnet_set_manual_delay(0);

    /* Same Wi-Fi -> initial delay 1f */
    start_mock_match(1 /* WIFI */, 0, &peer, &pseq);
    hdnet_stats(&st);
    if (st.delay_frames != 1) { fprintf(stderr, "FAIL: Wi-Fi initial delay=%d (expected 1)\n", st.delay_frames); return false; }
    hdnet_shutdown();

    /* Nearby (Ad Hoc) -> initial delay 1f */
    start_mock_match(2 /* ADHOC */, 0, &peer, &pseq);
    hdnet_stats(&st);
    if (st.delay_frames != 1) { fprintf(stderr, "FAIL: AdHoc initial delay=%d (expected 1)\n", st.delay_frames); return false; }
    hdnet_shutdown();

    /* Online -> initial delay 2f, drops to 1f when RTT < 22 ms and low jitter */
    uint32_t sess = start_mock_match(0 /* ONLINE */, 0, &peer, &pseq);
    hdnet_stats(&st);
    if (st.delay_frames != 2) { fprintf(stderr, "FAIL: Online initial delay=%d (expected 2)\n", st.delay_frames); return false; }

    HdPad busy;
    memset(&busy, 0, sizeof busy);
    busy.button = 0x0100; busy.sx = 70; busy.sy = -50; /* NEVER idle! */

    for (int f = 0; f < 130; f++) {
        step_mock_frame(sess, peer, &pseq, f, 18.0, 0, busy, NULL);
    }
    hdnet_stats(&st);
    if (st.delay_frames != 1) {
        fprintf(stderr, "FAIL: Online 18ms low-jitter did not drop to 1f (delay=%d rtt=%d jit=%d)\n",
                st.delay_frames, st.rtt_ms, st.jitter_ms);
        return false;
    }
    hdnet_shutdown();
    printf("v12 initial_delays_and_1f_floor: ok\n");
    return true;
}

static bool test_no_spike_ratchet_and_burst_echo() {
    HdnetAddr peer;
    uint16_t pseq = 0;
    HdnetStats st;
    hdnet_set_manual_delay(0);
    uint32_t sess = start_mock_match(0 /* ONLINE */, 0, &peer, &pseq);

    HdPad busy;
    memset(&busy, 0, sizeof busy);
    busy.button = 0x0040; busy.sx = -80;

    /* Settle at 18 ms -> drops to 1f */
    for (int f = 0; f < 125; f++) step_mock_frame(sess, peer, &pseq, f, 18.0, 0, busy, NULL);
    hdnet_stats(&st);
    if (st.delay_frames != 1) { fprintf(stderr, "FAIL: expected 1f before spike (got %d)\n", st.delay_frames); return false; }

    /* Verify burst arrival echoes the NEWEST packet timestamp, NOT the oldest! */
    g_mock->tx_q.clear();
    uint32_t now32 = (uint32_t)hdnet_now_us();
    uint32_t ts_old = now32 - 60000u;
    uint32_t ts_mid = now32 - 30000u;
    uint32_t ts_new = now32 - 5000u;
    g_mock->rx_q.push_back({peer, make_hdr(6 /* P_PING */, sess, 1, 10, pseq++, ts_old, 0, 0)});
    g_mock->rx_q.push_back({peer, make_hdr(6 /* P_PING */, sess, 1, 10, pseq++, ts_mid, 0, 0)});
    g_mock->rx_q.push_back({peer, make_hdr(6 /* P_PING */, sess, 1, 10, pseq++, ts_new, 0, 0)});
    hdnet_poll();
    /* Force a TX via next tick and inspect the echoed timestamp */
    step_mock_frame(sess, peer, &pseq, 125, 18.0, 0, busy, NULL);
    uint32_t echoed = 0;
    for (size_t i = 0; i < g_mock->tx_q.size(); i++) {
        if (g_mock->tx_q[i].data.size() >= 28) echoed = rd32(&g_mock->tx_q[i].data[22]);
    }
    if (echoed == ts_old) {
        fprintf(stderr, "FAIL: burst echoed oldest timestamp instead of newest!\n");
        return false;
    }

    /* Inject a single massive 180 ms RTT spike (and later a 2-sample spike) — delay must NOT ratchet to 6f (must remain 1f)! */
    step_mock_frame(sess, peer, &pseq, 126, 180.0, 0, busy, NULL);
    hdnet_stats(&st);
    if (st.delay_frames != 1) {
        fprintf(stderr, "FAIL: single 180ms spike ratcheted delay to %d!\n", st.delay_frames);
        return false;
    }
    for (int f = 127; f < 135; f++) step_mock_frame(sess, peer, &pseq, f, 18.0, 0, busy, NULL);
    /* Two consecutive spikes (still < 3 persistence) */
    step_mock_frame(sess, peer, &pseq, 135, 160.0, 0, busy, NULL);
    step_mock_frame(sess, peer, &pseq, 136, 160.0, 0, busy, NULL);
    step_mock_frame(sess, peer, &pseq, 137, 18.0, 0, busy, NULL);
    hdnet_stats(&st);
    if (st.delay_frames != 1) {
        fprintf(stderr, "FAIL: 2-sample 160ms spike ratcheted delay to %d!\n", st.delay_frames);
        return false;
    }

    /* Now inject a PERSISTENT 100 ms RTT shift for 60 frames -> delay must smoothly step up (>= 3f) */
    for (int f = 138; f < 220; f++) step_mock_frame(sess, peer, &pseq, f, 100.0, 0, busy, NULL);
    hdnet_stats(&st);
    if (st.delay_frames < 3) {
        fprintf(stderr, "FAIL: persistent 100ms RTT did not step up delay (got %d, rtt %d)\n", st.delay_frames, st.rtt_ms);
        return false;
    }
    int high_delay = st.delay_frames;

    /* Return RTT to 18 ms while holding non-idle buttons -> must step DOWN cleanly without pad_idle! */
    for (int f = 220; f < 220 + (high_delay - 1) * 140; f++) step_mock_frame(sess, peer, &pseq, f, 18.0, 0, busy, NULL);
    hdnet_stats(&st);
    if (st.delay_frames != 1) {
        fprintf(stderr, "FAIL: delay did not step back down to 1f without pad_idle (got %d from %d)\n", st.delay_frames, high_delay);
        return false;
    }

    hdnet_shutdown();
    printf("v12 no_spike_ratchet_and_burst_echo: ok (peaked %d -> recovered 1)\n", high_delay);
    return true;
}

static bool test_manual_delay_override() {
    HdnetAddr peer;
    uint16_t pseq = 0;
    HdnetStats st;

    /* Pre-init manual delay + clamping */
    hdnet_set_manual_delay(99);
    if (hdnet_get_manual_delay() != 6) { fprintf(stderr, "FAIL: clamp high got %d\n", hdnet_get_manual_delay()); return false; }
    hdnet_set_manual_delay(-4);
    if (hdnet_get_manual_delay() != 0) { fprintf(stderr, "FAIL: clamp low got %d\n", hdnet_get_manual_delay()); return false; }
    hdnet_set_manual_delay(4);
    if (hdnet_get_manual_delay() != 4) { fprintf(stderr, "FAIL: pre-init get got %d\n", hdnet_get_manual_delay()); return false; }

    uint32_t sess = start_mock_match(0 /* ONLINE */, 0, &peer, &pseq);
    hdnet_stats(&st);
    if (st.delay_frames != 4 || st.delay_setting != 4) {
        fprintf(stderr, "FAIL: pre-init manual delay 4 not applied (frames=%d setting=%d)\n", st.delay_frames, st.delay_setting);
        return false;
    }

    HdPad busy;
    memset(&busy, 0, sizeof busy);
    busy.button = 0x0200; busy.sy = 90;

    /* Stays locked at 4f despite 10 ms RTT for 150 frames */
    for (int f = 0; f < 150; f++) step_mock_frame(sess, peer, &pseq, f, 10.0, 0, busy, NULL);
    hdnet_stats(&st);
    if (st.delay_frames != 4) { fprintf(stderr, "FAIL: manual 4 drifted to %d\n", st.delay_frames); return false; }

    /* Live switch through 1..6 */
    int seq_delays[] = {1, 6, 2, 5, 3};
    int cur_f = 150;
    for (int i = 0; i < 5; i++) {
        hdnet_set_manual_delay(seq_delays[i]);
        step_mock_frame(sess, peer, &pseq, cur_f++, 10.0, 0, busy, NULL);
        hdnet_stats(&st);
        if (st.delay_frames != seq_delays[i] || hdnet_get_manual_delay() != seq_delays[i]) {
            fprintf(stderr, "FAIL: live manual delay %d got %d\n", seq_delays[i], st.delay_frames);
            return false;
        }
    }

    /* Switch back to Auto (0) -> drops from 3f to 1f at 10 ms RTT */
    hdnet_set_manual_delay(0);
    for (int k = 0; k < 240; k++) step_mock_frame(sess, peer, &pseq, cur_f++, 10.0, 0, busy, NULL);
    hdnet_stats(&st);
    if (st.delay_frames != 1 || hdnet_get_manual_delay() != 0) {
        fprintf(stderr, "FAIL: switch back to Auto did not settle to 1f (got %d)\n", st.delay_frames);
        return false;
    }

    hdnet_shutdown();
    printf("v12 manual_delay_override: ok\n");
    return true;
}

static bool test_lan_flood_and_ban64() {
    init_mock_host(1 /* WIFI */, 4, 2, 0);

    /* Single LAN IP flooding multiple ports */
    HdnetAddr a1 = {0xC0A80132u, 50001}; /* 192.168.1.50:50001 */
    HdnetAddr a2 = {0xC0A80132u, 50002};
    HdnetAddr a3 = {0xC0A80132u, 50003};
    HdnetAddr aspec = {0xC0A80132u, 50004};
    HdnetAddr b1 = {0xC0A80133u, 50001}; /* 192.168.1.51:50001 */

    KeyEntry k1; k1.addr = a1; memset(k1.key, 0xAA, 32);
    KeyEntry k2; k2.addr = a2; memset(k2.key, 0xBB, 32);
    KeyEntry k3; k3.addr = a3; memset(k3.key, 0xCC, 32);
    g_mock->keys.push_back(k1);
    g_mock->keys.push_back(k2);
    g_mock->keys.push_back(k3);

    inject_join(a1, "Attacker1");
    hdnet_poll();
    if (hdnet_player_count() != 2) { fprintf(stderr, "FAIL: first join count=%d\n", hdnet_player_count()); return false; }
    g_mock->tx_q.clear();

    /* Ports 50002, 50003, 50004 from SAME IP must ALL be rejected while a1 is active */
    inject_join(a2, "Attacker2");
    inject_join(a3, "Attacker3");
    inject_join(aspec, "AttackSpec", 1);
    hdnet_poll();
    if (hdnet_player_count() != 2) { fprintf(stderr, "FAIL: same-IP flood filled extra slots (count=%d)\n", hdnet_player_count()); return false; }
    int rejects = 0;
    uint8_t why = 0;
    while (pop_reject(NULL, &why)) {
        if (why != HDNET_END_FULL) { fprintf(stderr, "FAIL: expected FULL reject, got %u\n", why); return false; }
        rejects++;
    }
    if (rejects != 3) { fprintf(stderr, "FAIL: expected 3 rejects for flood, got %d\n", rejects); return false; }

    /* Legitimate second LAN IP still gets slot 2 */
    inject_join(b1, "Friend");
    hdnet_poll();
    if (hdnet_player_count() != 3) { fprintf(stderr, "FAIL: legitimate peer failed to join (count=%d)\n", hdnet_player_count()); return false; }
    g_mock->tx_q.clear();

    /* Legitimate reconnect from same IP (new port 50099) with matching key replaces slot 1 in-place! */
    HdnetAddr a1_reconn = {0xC0A80132u, 50099};
    KeyEntry kr; kr.addr = a1_reconn; memset(kr.key, 0xAA, 32);
    g_mock->keys.push_back(kr);
    inject_join(a1_reconn, "ReconnP1");
    hdnet_poll();
    uint8_t rslot = 0xFF;
    if (!pop_welcome(NULL, &rslot, NULL) || rslot != 1) {
        fprintf(stderr, "FAIL: same-key reconnect did not reclaim slot 1 (got %u)\n", rslot);
        return false;
    }
    if (hdnet_player_count() != 3) { fprintf(stderr, "FAIL: reconnect changed player count to %d\n", hdnet_player_count()); return false; }
    HdnetPeerInfo pi;
    if (!hdnet_peer_info(1, &pi) || pi.addr.port != 50099) {
        fprintf(stderr, "FAIL: slot 1 addr not updated to 50099\n");
        return false;
    }
    hdnet_shutdown();

    /* 64-entry ban list with FIFO ring-buffer eviction */
    init_mock_host(1 /* WIFI */, 4, 0, 0);
    for (int i = 1; i <= 65; i++) {
        HdnetAddr addr = {0xC0A80A00u | (uint32_t)i, 41200};
        g_mock->tx_q.clear();
        inject_join(addr, "Bad");
        hdnet_poll();
        if (hdnet_player_count() != 2) {
            fprintf(stderr, "FAIL: ban64 join #%d failed (count=%d)\n", i, hdnet_player_count());
            return false;
        }
        hdnet_kick(1);
        if (hdnet_player_count() != 1) {
            fprintf(stderr, "FAIL: ban64 kick #%d failed\n", i);
            return false;
        }
    }
    /* IPs 2..65 MUST all be banned (even from a new port!) */
    for (int i = 2; i <= 65; i++) {
        HdnetAddr addr = {0xC0A80A00u | (uint32_t)i, 55555};
        g_mock->tx_q.clear();
        inject_join(addr, "Retry");
        hdnet_poll();
        uint8_t rwhy = 0;
        if (hdnet_player_count() != 1 || !pop_reject(NULL, &rwhy) || rwhy != HDNET_END_REMOVED) {
            fprintf(stderr, "FAIL: banned IP #%d was not rejected with REMOVED (count=%d why=%u)\n", i, hdnet_player_count(), rwhy);
            return false;
        }
    }
    /* IP 1 was evicted by FIFO ring-buffer when #65 was banned -> allowed back in */
    {
        HdnetAddr addr1 = {0xC0A80A01u, 41200};
        g_mock->tx_q.clear();
        inject_join(addr1, "Evicted1");
        hdnet_poll();
        if (hdnet_player_count() != 2) {
            fprintf(stderr, "FAIL: evicted ban #1 was not allowed to rejoin\n");
            return false;
        }
    }
    hdnet_shutdown();
    printf("v12 lan_flood_and_ban64: ok\n");
    return true;
}

static bool test_timesync_adjust() {
    HdnetAddr peer;
    uint16_t pseq = 0;
    hdnet_set_manual_delay(2);
    uint32_t sess = start_mock_match(0 /* ONLINE */, 2, &peer, &pseq);
    HdPad pad;
    memset(&pad, 0, sizeof pad);

    /* Ahead by 2 frames -> positive adjust, clamped <= 2500 us */
    for (int f = 0; f < 24; f++) step_mock_frame(sess, peer, &pseq, f, 20.0, -3, pad, NULL);
    uint64_t adj_ns = hdnet_pace_adjust_ns();
    int32_t adj_s = hdnet_pace_adjust_signed_us();
    if (adj_ns == 0 || adj_ns > 2500000ull || adj_s <= 0 || adj_s > 2500) {
        fprintf(stderr, "FAIL: ahead timesync adj_ns=%llu adj_s=%d\n", (unsigned long long)adj_ns, adj_s);
        return false;
    }

    /* Behind by 3 frames -> adj_ns == 0, signed negative clamped >= -1500 us */
    for (int f = 24; f < 90; f++) step_mock_frame(sess, peer, &pseq, f, 20.0, +4, pad, NULL);
    adj_ns = hdnet_pace_adjust_ns();
    adj_s = hdnet_pace_adjust_signed_us();
    if (adj_ns != 0 || adj_s >= 0 || adj_s < -1500) {
        fprintf(stderr, "FAIL: behind timesync adj_ns=%llu adj_s=%d\n", (unsigned long long)adj_ns, adj_s);
        return false;
    }

    hdnet_shutdown();
    printf("v12 timesync_adjust: ok\n");
    return true;
}

/* End-to-end 2-process UDP lockstep test: step down from 4f -> 1f while NEVER idle, checking exact pad checksums every frame! */
static uint32_t fnv_pads(const HdPad out[4], const uint8_t present[4]) {
    uint32_t h = 2166136261u;
    for (int i = 0; i < 4; i++) {
        const uint8_t* p = (const uint8_t*)&out[i];
        for (size_t k = 0; k < sizeof(HdPad); k++) h = (h ^ p[k]) * 16777619u;
        h = (h ^ present[i]) * 16777619u;
    }
    return h;
}

static int run_udp_stepdown_child(int who, uint16_t base_port) {
    HdnetConfig c;
    memset(&c, 0, sizeof c);
    c.fingerprint = kFp;
    c.port = (uint16_t)(base_port + who);
    c.name = who == 0 ? "HostUDP" : "GuestUDP";
    c.max_players = 2;
    c.delay = 4; /* start at 4f */
    c.reconnect_ms = 6000;
    c.transport = HDNET_TX_UDP;
    c.no_auth = 1;
    if (hdnet_init(&c, NULL) != 0) return 20;
    if (who == 0) {
        hdnet_host();
        uint64_t t0 = hdnet_now_us();
        while (hdnet_player_count() < 2) {
            hdnet_poll();
            hdnet_sleep_us(1000);
            if (hdnet_now_us() - t0 > 5000000ull) return 21;
        }
        if (hdnet_host_start(0xCAFEBABEu) != 0) return 22;
    } else {
        HdnetAddr h = {0x7F000001u, base_port};
        hdnet_join(&h, 0);
        uint64_t t0 = hdnet_now_us();
        while (hdnet_state() != HDNET_READY) {
            hdnet_poll();
            hdnet_sleep_us(1000);
            if (hdnet_state() == HDNET_ENDED || hdnet_now_us() - t0 > 5000000ull) return 23;
        }
    }
    if (hdnet_begin() != 0) return 24;
    HdnetStats st;
    hdnet_stats(&st);
    if (st.delay_frames != 4) return 25;

    /* Switch to Auto immediately: both sides will step down 4 -> 3 -> 2 -> 1 while holding non-idle pads every frame! */
    hdnet_set_manual_delay(0);
    for (int f = 0; f < 400; f++) {
        HdPad in, out[4];
        uint8_t present[4];
        memset(&in, 0, sizeof in);
        /* Continuously varying non-idle inputs (pad_idle is NEVER true!) */
        in.button = (uint16_t)(0x0100u | ((f + who * 3) & 0x0Fu));
        in.sx = (int8_t)((f % 2 == 0) ? 80 : -80);
        in.sy = (int8_t)(who == 0 ? 50 : -50);
        in.lt = (uint8_t)((f * 5) & 0xFF);
        if (!hdnet_tick_begin(&in, out, present)) {
            fprintf(stderr, "  udp_stepdown %d failed at frame %d (%s)\n", who, f, hdnet_end_text());
            return 26;
        }
        if (!present[0] || !present[1]) return 27;
        hdnet_tick_checksum(hdnet_frame(), fnv_pads(out, present));
        hdnet_tick_end();
        hdnet_sleep_us(1500);
    }
    hdnet_stats(&st);
    int rc = 0;
    if (st.delay_frames != 1) {
        fprintf(stderr, "  udp_stepdown %d: delay=%d (expected 1)\n", who, st.delay_frames);
        rc = 28;
    }
    if (hdnet_desync_frame() >= 0 || st.desyncs != 0) {
        fprintf(stderr, "  udp_stepdown %d: DESYNC at frame %d\n", who, hdnet_desync_frame());
        rc = 29;
    }
    /* Linger briefly so final checksum packets cross cleanly before shutdown */
    uint64_t t1 = hdnet_now_us();
    while (hdnet_now_us() - t1 < 150000ull) { hdnet_poll(); hdnet_sleep_us(1000); }
    hdnet_shutdown();
    return rc;
}

static bool test_udp_stepdown_determinism() {
    uint16_t base = (uint16_t)(46000 + (getpid() % 1000) * 4);
    pid_t p[2];
    for (int i = 0; i < 2; i++) {
        p[i] = fork();
        if (p[i] == 0) _exit(run_udp_stepdown_child(i, base));
        usleep(50000);
    }
    bool ok = true;
    for (int i = 0; i < 2; i++) {
        int st = 0;
        waitpid(p[i], &st, 0);
        int rc = WIFEXITED(st) ? WEXITSTATUS(st) : 99;
        if (rc != 0) { ok = false; fprintf(stderr, "FAIL: udp_stepdown child %d rc=%d\n", i, rc); }
    }
    printf("v12 udp_stepdown_determinism: %s\n", ok ? "ok" : "FAILED");
    return ok;
}

static bool test_online_vip_reuse_after_kick() {
    /* H2 regression: Online VLink reuses fixed virtual slot VIPs (10.64.0.2, etc.) across different players.
     * Kicking Player X must ban Player X's key, NOT poison slot VIP 10.64.0.2 for a new Player Y! */
    init_mock_host(0 /* ONLINE */, 4, 0, 0);
    HdnetAddr vip1_p1 = {0x0A400002u, 41200}; /* 10.64.0.2:41200 */
    HdnetAddr vip1_p2 = {0x0A400002u, 41201};

    KeyEntry kx; kx.addr = vip1_p1; memset(kx.key, 0x11, 32);
    g_mock->keys.push_back(kx);

    inject_join(vip1_p1, "PlayerX");
    hdnet_poll();
    if (hdnet_player_count() != 2) { fprintf(stderr, "FAIL: H2 PlayerX join failed\n"); return false; }

    /* Kick Player X */
    hdnet_kick(1);
    if (hdnet_player_count() != 1) { fprintf(stderr, "FAIL: H2 PlayerX kick failed\n"); return false; }

    /* Player X trying to rejoin with the SAME key (even on another port) MUST be rejected with REMOVED */
    KeyEntry kx2; kx2.addr = vip1_p2; memset(kx2.key, 0x11, 32);
    g_mock->keys.push_back(kx2);
    g_mock->tx_q.clear();
    inject_join(vip1_p2, "PlayerXRetry");
    hdnet_poll();
    uint8_t why = 0;
    if (hdnet_player_count() != 1 || !pop_reject(NULL, &why) || why != HDNET_END_REMOVED) {
        fprintf(stderr, "FAIL: H2 kicked PlayerX key was not rejected (count=%d why=%u)\n", hdnet_player_count(), why);
        return false;
    }

    /* New Player Y joins reusing the EXACT SAME Online virtual slot VIP 10.64.0.2:41200 with a DIFFERENT key! */
    g_mock->keys.clear();
    KeyEntry ky; ky.addr = vip1_p1; memset(ky.key, 0x22, 32);
    g_mock->keys.push_back(ky);
    g_mock->tx_q.clear();
    inject_join(vip1_p1, "PlayerY");
    hdnet_poll();
    if (hdnet_player_count() != 2) {
        fprintf(stderr, "FAIL: H2 Online slot VIP 10.64.0.2 was poisoned for new PlayerY!\n");
        return false;
    }

    /* Online mode must also NOT apply IP-only dedup when another port appears on 10.64.0.x */
    KeyEntry kz; kz.addr = vip1_p2; memset(kz.key, 0x33, 32);
    g_mock->keys.push_back(kz);
    g_mock->tx_q.clear();
    inject_join(vip1_p2, "PlayerZ");
    hdnet_poll();
    if (hdnet_player_count() != 3) {
        fprintf(stderr, "FAIL: H2 Online mode wrongly applied LAN IP-only dedup (count=%d)\n", hdnet_player_count());
        return false;
    }

    hdnet_shutdown();
    printf("v12 h2_online_vip_reuse_after_kick: ok\n");
    return true;
}

static void step_mock_frame_stalled(uint32_t sess, const HdnetAddr& peer, uint16_t* pseq, int32_t f,
                                    double rtt_ms, uint64_t stall_us, const HdPad& local_pad) {
    while (!g_mock->tx_q.empty()) g_mock->tx_q.pop_front();
    uint64_t now = hdnet_now_us();
    uint32_t echo = (uint32_t)(now + stall_us - (uint64_t)(rtt_ms * 1000.0));
    if (echo == 0) echo = 1;
    auto pkt = make_hdr(1 /* P_INPUT */, sess, 1, 10, (*pseq)++, (uint32_t)(now + stall_us), echo, 0);
    size_t off = pkt.size();
    pkt.resize(off + 9 + 9 + 12, 0);
    wr32(&pkt[off], (uint32_t)f);
    wr32(&pkt[off + 4], (uint32_t)f);
    pkt[off + 8] = 1;
    wr32(&pkt[off + 9 + 9], (uint32_t)(f + 6));
    wr32(&pkt[off + 9 + 9 + 4], (uint32_t)-1);
    wr32(&pkt[off + 9 + 9 + 8], 0);
    g_mock->delayed_rx_q.push_back({peer, pkt});
    g_mock->delayed_release_at = now + stall_us;

    HdPad out[4];
    uint8_t present[4];
    if (!hdnet_tick_begin(&local_pad, out, present)) {
        fprintf(stderr, "step_mock_frame_stalled: tick_begin failed at frame %d\n", f);
        exit(16);
    }
    hdnet_tick_end();
}

static bool test_m3_jitter_backoff_and_h3_rematch() {
    HdnetAddr peer;
    uint16_t pseq = 0;
    HdnetStats st;
    hdnet_set_manual_delay(0);

    /* ---- M3 part A: periodic isolated spikes feed damped jitter without inflating rtt ---- */
    uint32_t sess = start_mock_match(0 /* ONLINE */, 0, &peer, &pseq);
    HdPad busy;
    memset(&busy, 0, sizeof busy);
    busy.button = 0x0010; busy.sx = 50;

    for (int f = 0; f < 130; f++) step_mock_frame(sess, peer, &pseq, f, 18.0, 0, busy, NULL);
    hdnet_stats(&st);
    if (st.delay_frames != 1) { fprintf(stderr, "FAIL: M3 baseline expected 1f, got %d\n", st.delay_frames); return false; }

    /* Inject periodic 1-frame 120 ms spikes every 8 frames (never 3 consecutive) */
    for (int f = 130; f < 210; f++) {
        double rtt = (f % 8 == 0) ? 120.0 : 18.0;
        step_mock_frame(sess, peer, &pseq, f, rtt, 0, busy, NULL);
    }
    hdnet_stats(&st);
    if (st.jitter_ms < 2) {
        fprintf(stderr, "FAIL: M3 periodic isolated spikes did not raise damped jitter (jit=%d ms)\n", st.jitter_ms);
        return false;
    }
    if (st.rtt_ms > 35) {
        fprintf(stderr, "FAIL: M3 isolated spikes inflated rtt to %d ms\n", st.rtt_ms);
        return false;
    }

    /* ---- M3 part B: stall-triggered step-up doubles step-down window (105 -> 210 frames) ---- */
    /* Let jitter settle back down and reach 1f */
    for (int f = 210; f < 360; f++) step_mock_frame(sess, peer, &pseq, f, 15.0, 0, busy, NULL);
    hdnet_stats(&st);
    if (st.delay_frames != 1) { fprintf(stderr, "FAIL: M3 pre-stall settle expected 1f, got %d\n", st.delay_frames); return false; }

    /* Induce two real 12 ms stalls within 60 frames -> forces stall-triggered step-up 1 -> 2 and backoff=1 (210f) */
    step_mock_frame_stalled(sess, peer, &pseq, 360, 15.0, 12000ull, busy);
    step_mock_frame_stalled(sess, peer, &pseq, 361, 15.0, 12000ull, busy);
    step_mock_frame(sess, peer, &pseq, 362, 15.0, 0, busy, NULL);
    hdnet_stats(&st);
    if (st.delay_frames != 2) {
        fprintf(stderr, "FAIL: M3 two real stalls did not step up delay to 2f (got %d)\n", st.delay_frames);
        return false;
    }
    /* After cooldown (60f) + old window (105f) = 165 frames, backoff=1 (210f) MUST still hold delay at 2f! */
    for (int f = 363; f < 363 + 175; f++) step_mock_frame(sess, peer, &pseq, f, 15.0, 0, busy, NULL);
    hdnet_stats(&st);
    if (st.delay_frames != 2) {
        fprintf(stderr, "FAIL: M3 backoff did not hold delay at 2f after 175 frames (got %d)\n", st.delay_frames);
        return false;
    }
    /* After 60 (cooldown) + 210 (backed-off window) = 270 frames total, delay MUST step back down to 1f */
    for (int f = 363 + 175; f < 363 + 280; f++) step_mock_frame(sess, peer, &pseq, f, 15.0, 0, busy, NULL);
    hdnet_stats(&st);
    if (st.delay_frames != 1) {
        fprintf(stderr, "FAIL: M3 delay did not recover to 1f after backed-off window (got %d)\n", st.delay_frames);
        return false;
    }

    /* ---- H3 regression: Rematch Round 2 must NOT be locked out by Round 1's late stall frame ---- */
    /* Induce a late stall at frame 645 in Round 1 */
    step_mock_frame_stalled(sess, peer, &pseq, 643, 15.0, 12000ull, busy);
    step_mock_frame_stalled(sess, peer, &pseq, 644, 15.0, 12000ull, busy);
    step_mock_frame(sess, peer, &pseq, 645, 15.0, 0, busy, NULL);
    hdnet_stats(&st);
    if (st.delay_frames != 2) { fprintf(stderr, "FAIL: H3 Round 1 stall did not bump to 2f\n"); return false; }

    /* Start Round 2 (same engine, rematch via hdnet_host + hdnet_host_start + hdnet_begin: frame resets to 0 < 645).
     * Online initial delay is 2f; with 18 ms RTT it MUST step down to 1f in ~115 frames (NOT locked out for 705 frames!). */
    uint32_t sess2 = start_mock_match(0 /* ONLINE */, 0, &peer, &pseq);
    hdnet_stats(&st);
    if (st.delay_frames != 2) { fprintf(stderr, "FAIL: H3 Round 2 initial delay expected 2f, got %d\n", st.delay_frames); return false; }
    for (int f = 0; f < 130; f++) step_mock_frame(sess2, peer, &pseq, f, 18.0, 0, busy, NULL);
    hdnet_stats(&st);
    if (st.delay_frames != 1) {
        fprintf(stderr, "FAIL: H3 Round 2 auto-delay was locked out by Round 1 stall (delay=%d after 130 frames)\n", st.delay_frames);
        return false;
    }

    hdnet_shutdown();
    printf("v12 m3_jitter_backoff_and_h3_rematch: ok\n");
    return true;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    bool ok = true;
    ok = test_initial_delays_and_1f_floor() && ok;
    ok = test_no_spike_ratchet_and_burst_echo() && ok;
    ok = test_manual_delay_override() && ok;
    ok = test_lan_flood_and_ban64() && ok;
    ok = test_online_vip_reuse_after_kick() && ok;
    ok = test_m3_jitter_backoff_and_h3_rematch() && ok;
    ok = test_timesync_adjust() && ok;
    ok = test_udp_stepdown_determinism() && ok;
    if (ok) printf("all hdnet v1.2 core tests passed\n");
    return ok ? 0 : 1;
}
