/* hdnet datagram authentication for the direct paths (plain UDP / same Wi-Fi / ad hoc "Nearby").
 *
 * Phase A sent lockstep packets in the clear: anybody who could guess the session id could inject inputs. This wrapper sits between the
 * engine and any HdTx and makes every game datagram an XChaCha20-Poly1305 message (monocypher), keyed per pair of consoles:
 *   HELLO  0xE0 | ver=2 | pub[32] | nonce[8] | echo[8]   X25519 key of the sender, the sender's FRESH per-establishment nonce, and the
 *                                                        nonce of ours it has keyed with (0 = none yet); repeated until the other side answers
 *   DATA   0xE1 | ctr[8] | cipher | mac[16]                the engine datagram, associated data = the 9-byte header
 *   BEACON 0xE2 | payload                                  unauthenticated, ONLY engine beacons (LAN discovery) are accepted in this form
 * Key = BLAKE2b(X25519(my_sk, peer_pk) | lower_pk | higher_pk | nonce of lower_pk | nonce of higher_pk | passcode). Every establishment (the first
 * one and every re-key) draws a new random nonce on THIS side, so a re-handshake always yields a new key and the counter restarting at 1 can never
 * repeat an (key, nonce) pair (H6). The two directions use different nonce prefixes, a 64-packet replay window rejects duplicates and old frames.
 * A HELLO that only repeats what we already keyed with (same key, same nonce, echo = our nonce) is not answered (no ping-pong); a HELLO that asks for
 * a NEW key on an address we already talk to is unauthenticated, so it is honoured only when that session has been idle >= 10 s (a restarted
 * console, a peer that evicted us) - an attacker on the network cannot reset a live session. Eviction of the 12 address slots never takes an
 * established peer that sent valid data in the last 30 s.
 * Result: a third party that is not on the path cannot inject, alter or replay game datagrams, and cannot learn the inputs. What it does NOT give
 * is protection against someone who answers the very first HELLO (an active man in the middle on the same network).
 * Room code (hdnet_set_passcode, the 4 digits the host shows): part of the key, so a console without it cannot be read and never gets in. The host tells it
 * so (NOKEY 0xE3 | the nonce of its HELLO) and lets nobody try codes in bulk: three wrong datagrams close a session for 3 s, and all
 * strangers together get 12 tries and one more every two seconds. It keeps uninvited people out; four digits do not stop the man in the middle above.
 * The internet path does not use this wrapper: it is keyed per pair by the service inside np_peer (vlink/online). */
#include "hdnet_tx.h"
#include "vlink/online/third_party/monocypher/monocypher.h"

#include <string.h>
#include <stdlib.h>

namespace NpNet { bool SystemRandom(void*, void* out, size_t n); }

namespace {

enum { T_HELLO = 0xE0, T_DATA = 0xE1, T_BEACON = 0xE2, T_NOKEY = 0xE3, HELLO_VER = 2, HELLO_LEN = 1 + 1 + 32 + 8 + 8, DATA_OVERHEAD = 1 + 8 + 16, MAXS = 12 };

char g_pass[32];
uint32_t g_pass_gen = 1;                  /* sessions keyed with another code are not used any more */
const uint64_t kStrangerRekeyUs = 3000000ull; /* a session that never carried valid data may start over after this */
const int kGuessBurst = 12;
const uint64_t kGuessEveryUs = 2000000ull;
uint64_t g_rekey_idle_us = 10000000ull;   /* an established session is re-keyed by an unauthenticated HELLO only after this much silence */
uint64_t g_evict_idle_us = 30000000ull;   /* an established session that sent valid data more recently than this is never evicted */
const uint64_t kYoungUs = 5000000ull;     /* a fresh session that has not sent data yet is kept this long (its first DATA may be in flight) */

struct Sess {
    bool used = false;
    HdnetAddr addr{};
    uint8_t peer_pub[32];
    uint8_t my_nonce[8];          /* fresh random per establishment; never reused for another key */
    uint8_t peer_nonce[8];
    bool have_nonce = false, est = false, verified = false, low = false;
    uint8_t key[32];
    uint64_t tx_ctr = 1, rx_max = 0, rx_mask = 0;
    uint64_t last_hello_tx = 0, last_data_rx = 0, est_at = 0;
    uint32_t key_gen = 0;         /* how many keys this slot has had (tests) */
    uint32_t pass_gen = 0;
    int bad = 0;                  /* datagrams that did not open, before the first one that did */
    uint64_t bad_at = 0;
    bool refused = false;         /* the other side could not open ours: it uses another room code */
    uint64_t nokey_tx = 0;
};

uint64_t nowus() { return hdnet_now_us(); }
bool zero8(const uint8_t* p) { static const uint8_t z[8] = {}; return memcmp(p, z, 8) == 0; }

class AuthTx : public HdTx {
public:
    explicit AuthTx(HdTx* in) : in_(in) {}
    ~AuthTx() override { delete in_; crypto_wipe(sk_, sizeof sk_); for (Sess& s : s_) crypto_wipe(s.key, sizeof s.key); }
    bool open(uint16_t port) override {
        if (!in_->open(port)) return false;
        /* a dead RNG must never give a predictable key: refuse to open (the caller reports "could not open the link") */
        if (!NpNet::SystemRandom(0, sk_, 32)) { in_->close(); return false; }
        static const uint8_t z32[32] = {};
        if (!memcmp(sk_, z32, 32)) { in_->close(); return false; }
        crypto_x25519_public_key(pk_, sk_);
        return true;
    }
    void close() override { in_->close(); for (Sess& s : s_) { crypto_wipe(s.key, sizeof s.key); s = Sess(); } }
    void set_fingerprint(uint32_t fp) override { in_->set_fingerprint(fp); }
    int send(const HdnetAddr& to, const void* data, size_t len) override {
        if (len > 1400) return -1;
        Sess* s = find(to, true);
        if (!s) return -1;
        if (!s->est) { hello(s, false); return (int)len; } /* dropped until the key exists; the engine repeats everything */
        uint8_t b[1500];
        b[0] = T_DATA;
        uint64_t c = s->tx_ctr++;
        for (int i = 0; i < 8; i++) b[1 + i] = (uint8_t)(c >> (56 - 8 * i));
        uint8_t nonce[24];
        make_nonce(nonce, s->low, c);
        crypto_aead_lock(b + 9, b + 9 + len, s->key, nonce, b, 9, (const uint8_t*)data, len);
        return in_->send(to, b, len + DATA_OVERHEAD) >= 0 ? (int)len : -1;
    }
    int broadcast(const void* data, size_t len) override {
        uint8_t b[1500];
        if (len > 1400) return -1;
        b[0] = T_BEACON;
        memcpy(b + 1, data, len);
        return in_->broadcast(b, len + 1) >= 0 ? (int)len : -1;
    }
    int recv(HdnetAddr* from, void* buf, size_t cap) override {
        for (int guard = 0; guard < 16; guard++) {
            uint8_t b[1600];
            HdnetAddr f;
            int n = in_->recv(&f, b, sizeof b);
            if (n <= 0) return n;
            if (b[0] == T_BEACON) {
                /* only the engine's beacon type may travel unauthenticated: "MH" proto type 7 */
                if (n >= 5 && b[1] == 'M' && b[2] == 'H' && b[4] == 7 && (size_t)(n - 1) <= cap) { memcpy(buf, b + 1, n - 1); *from = f; return n - 1; }
                continue;
            }
            if (b[0] == T_NOKEY && n == 9) {
                Sess* s = find(f, false);
                if (s && s->est && s->last_data_rx == 0 && !memcmp(b + 1, s->my_nonce, 8)) s->refused = true;
                continue;
            }
            if (b[0] == T_HELLO && n == HELLO_LEN && b[1] == HELLO_VER) { on_hello(f, b + 2, b + 34, b + 42); continue; }
            if (b[0] == T_DATA && n > DATA_OVERHEAD) {
                Sess* s = find(f, false);
                if (!s || !s->est) continue;
                uint64_t c = 0;
                for (int i = 0; i < 8; i++) c = (c << 8) | b[1 + i];
                if (c == 0 || replay(s, c)) continue;
                size_t len = (size_t)n - DATA_OVERHEAD;
                if (len > cap) continue;
                const bool stranger = g_pass[0] && s->last_data_rx == 0;   /* has not shown yet that it knows the room code */
                if (stranger && s->bad >= 3 && nowus() - s->bad_at >= kStrangerRekeyUs) s->bad = 0;
                if (stranger && (s->bad >= 3 || !may_guess())) { nokey(s); continue; }
                uint8_t nonce[24];
                make_nonce(nonce, !s->low, c); /* the sender's direction */
                if (crypto_aead_unlock((uint8_t*)buf, b + 9 + len, s->key, nonce, b, 9, b + 9, len) != 0) {
                    if (stranger) { guesses_--; s->bad_at = nowus(); if (++s->bad >= 2) nokey(s); }
                    continue;
                }
                s->verified = true;
                mark(s, c);
                s->last_data_rx = nowus();
                *from = f;
                return (int)len;
            }
        }
        return 0;
    }
    void service() override { in_->service(); }
    uint16_t local_port() const override { return in_->local_port(); }
    const char* name() const override { return "udp+auth"; }
    int path_kind(const HdnetAddr& a) const override { return in_->path_kind(a); }
    bool authenticated() const override { return true; }
    bool is_auth_wrapper() const override { return true; }
    /* told once: the link starts over, so the player can try again */
    bool refused(const HdnetAddr& a) override {
        Sess* s = find(a, false);
        if (!s || !s->refused) return false;
        crypto_wipe(s->key, 32);
        *s = Sess();
        return true;
    }
    bool peer_key(const HdnetAddr& a, uint8_t out[32]) override {
        Sess* s = find(a, false);
        if (!s || !s->est || s->last_data_rx == 0) return false;
        memcpy(out, s->peer_pub, 32);
        return true;
    }

    /* ---- test hooks (net/tests/hdnet_auth_test.cpp) ---- */
    bool peek(const HdnetAddr& a, uint8_t key[32], uint64_t* tx_ctr, uint32_t* gen) {
        Sess* s = find(a, false);
        if (!s || !s->est) return false;
        if (key) memcpy(key, s->key, 32);
        if (tx_ctr) *tx_ctr = s->tx_ctr;
        if (gen) *gen = s->key_gen;
        return true;
    }
    void forget(const HdnetAddr& a) { if (Sess* s = find(a, false)) { crypto_wipe(s->key, 32); *s = Sess(); } }

private:
    static void make_nonce(uint8_t n[24], bool dir, uint64_t c) {
        memset(n, 0, 24);
        n[0] = dir ? 1 : 2;
        for (int i = 0; i < 8; i++) n[16 + i] = (uint8_t)(c >> (56 - 8 * i));
    }
    /* a session slot draws its nonce when it is created and on every re-key: false when the RNG failed (nothing is keyed then) */
    static bool fresh_nonce(Sess* s) {
        for (int tries = 0; tries < 3; tries++) {
            if (NpNet::SystemRandom(0, s->my_nonce, 8) && !zero8(s->my_nonce)) return true;
        }
        memset(s->my_nonce, 0, 8);
        return false;
    }
    Sess* claim(Sess* v, const HdnetAddr& a) {
        uint32_t gen = v->key_gen;
        crypto_wipe(v->key, 32);
        *v = Sess();
        v->used = true; v->addr = a; v->key_gen = gen; v->pass_gen = g_pass_gen;
        if (!fresh_nonce(v)) { *v = Sess(); return NULL; }
        return v;
    }
    Sess* find(const HdnetAddr& a, bool create) {
        for (Sess& s : s_) if (s.used && s.pass_gen != g_pass_gen) { crypto_wipe(s.key, 32); s = Sess(); }   /* the room code changed */
        for (Sess& s : s_) if (s.used && s.addr.ip == a.ip && s.addr.port == a.port) return &s;
        if (!create) return NULL;
        for (Sess& s : s_) if (!s.used) return claim(&s, a);
        /* All 12 slots taken. Evict, in this order:
         *   1. An expired outbound handshake (!s.est && t - s.last_hello_tx >= kYoungUs), oldest last_hello_tx first;
         *   2. An unverified inbound session (s.est && !s.verified, e.g. one-way spoofed HELLO flood), oldest est_at first;
         *   3. A young outbound handshake (!s.est), oldest last_hello_tx first (protected ahead of unverified inbound slots);
         *   4. A verified session that never sent valid DATA and is older than kYoungUs (5 s);
         *   5. An established verified session silent for >= 30 s.
         * A peer that sent valid data in the last 30 s is never evicted: then nothing is evicted and the new address is ignored. */
        uint64_t t = nowus();
        Sess* v = NULL;
        for (Sess& s : s_)
            if (!s.est && (s.last_hello_tx == 0 || (t >= s.last_hello_tx && t - s.last_hello_tx >= kYoungUs)) &&
                (!v || s.last_hello_tx < v->last_hello_tx)) v = &s;
        if (!v) {
            for (Sess& s : s_)
                if (s.est && !s.verified && (!v || s.est_at < v->est_at)) v = &s;
        }
        if (!v) {
            for (Sess& s : s_)
                if (!s.est && (!v || s.last_hello_tx < v->last_hello_tx)) v = &s;
        }
        if (!v) {
            for (Sess& s : s_)
                if (s.est && s.verified && s.last_data_rx == 0 && t >= s.est_at && t - s.est_at >= kYoungUs &&
                    (!v || s.est_at < v->est_at)) v = &s;
        }
        if (!v) {
            for (Sess& s : s_)
                if (s.est && s.verified && s.last_data_rx != 0 && t >= s.last_data_rx && t - s.last_data_rx >= g_evict_idle_us &&
                    (!v || s.last_data_rx < v->last_data_rx)) v = &s;
        }
        if (!v) return NULL;
        return claim(v, a);
    }
    void hello(Sess* s, bool force) {
        uint64_t t = nowus();
        if (!force && t - s->last_hello_tx < 100000) return;
        s->last_hello_tx = t;
        uint8_t b[HELLO_LEN];
        b[0] = T_HELLO; b[1] = HELLO_VER;
        memcpy(b + 2, pk_, 32);
        memcpy(b + 34, s->my_nonce, 8);
        if (s->have_nonce) memcpy(b + 42, s->peer_nonce, 8); else memset(b + 42, 0, 8);
        in_->send(s->addr, b, sizeof b);
    }
    void on_hello(const HdnetAddr& f, const uint8_t* pub, const uint8_t* pnonce, const uint8_t* echo) {
        if (memcmp(pk_, pub, 32) == 0) return; /* reject self-key reflection */
        if (zero8(pnonce)) return;             /* a HELLO always carries a nonce */
        Sess* s = find(f, false);
        if (s && s->est && !memcmp(s->peer_pub, pub, 32) && !memcmp(s->peer_nonce, pnonce, 8)) {
            /* what we keyed with already: answer only when the peer does not have our nonce yet (its HELLO does not echo it) */
            if (memcmp(echo, s->my_nonce, 8) == 0) s->verified = true;
            else hello(s, false);
            return;
        }
        if (s && s->est) {
            /* a new key from an address we already talk to (another public key, or the same console starting over): unauthenticated, so honour it
             * only when the session has been idle long enough; the counter must never restart under the old key */
            uint64_t last = s->last_data_rx > s->est_at ? s->last_data_rx : s->est_at;
            uint64_t idle = s->last_data_rx == 0 && kStrangerRekeyUs < g_rekey_idle_us ? kStrangerRekeyUs : g_rekey_idle_us;
            if (nowus() - last < idle) return;
        }
        uint8_t shared[32];
        crypto_x25519(shared, sk_, pub);
        static const uint8_t zero32[32] = {};
        if (crypto_verify32(shared, zero32) == 0) {
            crypto_wipe(shared, 32);
            return; /* reject low-order / all-zero DH shared secret before allocating or evicting any slot */
        }
        const bool existed = (s != NULL);
        if (!s) {
            s = find(f, true);
            if (!s) { crypto_wipe(shared, 32); return; }
        }
        if (existed && (s->est || (!zero8(echo) && memcmp(echo, s->my_nonce, 8) != 0))) {
            /* re-key (or the peer answered a nonce of ours we no longer hold): a NEW nonce on this side, so the new key is new whatever the peer sent */
            uint32_t gen = s->key_gen;
            crypto_wipe(s->key, 32);
            *s = Sess();
            s->used = true; s->addr = f; s->key_gen = gen; s->pass_gen = g_pass_gen;
            if (!fresh_nonce(s)) { *s = Sess(); s = NULL; }
        }
        if (!s) { crypto_wipe(shared, 32); return; }
        memcpy(s->peer_pub, pub, 32);
        memcpy(s->peer_nonce, pnonce, 8);
        s->have_nonce = true;
        s->low = memcmp(pk_, pub, 32) < 0;
        const uint8_t* lo = s->low ? pk_ : pub;
        const uint8_t* hi = s->low ? pub : pk_;
        const uint8_t* lo_n = s->low ? s->my_nonce : pnonce;
        const uint8_t* hi_n = s->low ? pnonce : s->my_nonce;
        crypto_blake2b_ctx c;
        crypto_blake2b_init(&c, 32);
        crypto_blake2b_update(&c, shared, 32);
        crypto_blake2b_update(&c, lo, 32);
        crypto_blake2b_update(&c, hi, 32);
        crypto_blake2b_update(&c, lo_n, 8);
        crypto_blake2b_update(&c, hi_n, 8);
        crypto_blake2b_update(&c, (const uint8_t*)g_pass, strlen(g_pass));
        crypto_blake2b_final(&c, s->key);
        crypto_wipe(shared, 32);
        s->est = true; s->tx_ctr = 1; s->rx_max = 0; s->rx_mask = 0; s->last_data_rx = 0; s->est_at = nowus();
        s->verified = (memcmp(echo, s->my_nonce, 8) == 0);
        s->key_gen++;
        /* tell the peer which nonce of ours this key uses, unless it already echoed it (then it has keyed the same way) */
        if (!s->verified) hello(s, true);
    }
    /* tries of a room code that all consoles which have not shown it yet may still make */
    bool may_guess() {
        uint64_t t = nowus();
        if (guesses_ >= kGuessBurst) guess_at_ = t;
        while (guesses_ < kGuessBurst && t - guess_at_ >= kGuessEveryUs) { guesses_++; guess_at_ += kGuessEveryUs; }
        return guesses_ > 0;
    }
    void nokey(Sess* s) {
        uint64_t t = nowus();
        if (s->nokey_tx && t - s->nokey_tx < 200000) return;
        s->nokey_tx = t;
        uint8_t b[9];
        b[0] = T_NOKEY;
        memcpy(b + 1, s->peer_nonce, 8);
        in_->send(s->addr, b, sizeof b);
    }
    static bool replay(Sess* s, uint64_t c) {
        if (c > s->rx_max) return false;
        uint64_t d = s->rx_max - c;
        return d >= 64 || (s->rx_mask >> d & 1);
    }
    static void mark(Sess* s, uint64_t c) {
        if (c > s->rx_max) { uint64_t sh = c - s->rx_max; s->rx_mask = sh >= 64 ? 0 : s->rx_mask << sh; s->rx_mask |= 1; s->rx_max = c; }
        else s->rx_mask |= 1ull << (s->rx_max - c);
    }
    HdTx* in_;
    uint8_t sk_[32], pk_[32];
    Sess s_[MAXS];
    int guesses_ = kGuessBurst;
    uint64_t guess_at_ = 0;
};

} // namespace

extern "C" void hdnet_set_passcode(const char* code) {
    if (!code) code = "";
    if (!strncmp(g_pass, code, sizeof g_pass - 1)) return;
    snprintf(g_pass, sizeof g_pass, "%s", code);
    g_pass_gen++;
}
extern "C" int hdnet_passcode_set(void) { return g_pass[0] != 0; }
HdTx* hdnet_tx_auth_wrap(HdTx* inner) { return inner ? new AuthTx(inner) : NULL; }
#ifndef MELEE_VITA_RELEASE
/* test hooks: the key / counter / key generation of the session with addr (false when none is established), drop a session (an eviction on this side),
 * and the idle thresholds (ms) so a test need not wait 10 s / 30 s */
bool hdnet_auth_test_peek(HdTx* t, const HdnetAddr* a, uint8_t key[32], uint64_t* tx_ctr, uint32_t* gen) {
    if (!t || !a || !t->is_auth_wrapper()) return false;
    return static_cast<AuthTx*>(t)->peek(*a, key, tx_ctr, gen);
}
void hdnet_auth_test_forget(HdTx* t, const HdnetAddr* a) { if (t && a && t->is_auth_wrapper()) static_cast<AuthTx*>(t)->forget(*a); }
void hdnet_auth_test_set_idle_ms(int rekey_ms, int evict_ms) {
    g_rekey_idle_us = rekey_ms > 0 ? (uint64_t)rekey_ms * 1000ull : 10000000ull;
    g_evict_idle_us = evict_ms > 0 ? (uint64_t)evict_ms * 1000ull : 30000000ull;
}
#endif
