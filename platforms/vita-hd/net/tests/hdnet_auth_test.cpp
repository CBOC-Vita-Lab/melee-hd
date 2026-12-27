/* Host test of the direct-path authentication (hdnet_auth.cpp): round trip, forged plaintext, forged DATA, replay of a captured datagram,
 * passcode mismatch, H6 re-handshake (a re-HELLO always gives a new key, no (key, counter) pair repeats, a live session is not re-keyed by an
 * unauthenticated HELLO, no HELLO ping-pong on an established session). Native, two UDP sockets on 127.0.0.1 and a raw "attacker" socket. Exit 0 = pass. */
#include "../hdnet_tx.h"
#include <arpa/inet.h>
#include <netinet/in.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <unistd.h>
#include <vector>

extern "C" void hdnet_set_passcode(const char*);
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) { fails++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } else { printf("ok   "); printf(__VA_ARGS__); printf("\n"); } } while (0)

/* records every datagram the wrapped (authenticating) layer hands to the wire */
struct Tap : HdTx {
    HdTx* in; std::vector<std::vector<uint8_t>> sent;
    explicit Tap(HdTx* i) : in(i) {}
    ~Tap() override { delete in; }
    bool open(uint16_t p) override { return in->open(p); }
    void close() override { in->close(); }
    int send(const HdnetAddr& to, const void* d, size_t n) override { sent.emplace_back((const uint8_t*)d, (const uint8_t*)d + n); return in->send(to, d, n); }
    int broadcast(const void* d, size_t n) override { return in->broadcast(d, n); }
    int recv(HdnetAddr* f, void* b, size_t c) override { return in->recv(f, b, c); }
    void service() override { in->service(); }
    uint16_t local_port() const override { return in->local_port(); }
    const char* name() const override { return "tap"; }
};

static bool pump_until(HdTx* a, HdTx* b, const HdnetAddr& to_b, const char* msg, int ms, std::vector<uint8_t>* got) {
    uint64_t t0 = hdnet_now_us();
    while (hdnet_now_us() - t0 < (uint64_t)ms * 1000) {
        a->send(to_b, msg, strlen(msg));
        a->service(); b->service();
        uint8_t buf[256]; HdnetAddr from;
        int n;
        while ((n = a->recv(&from, buf, sizeof buf)) > 0) {}
        if ((n = b->recv(&from, buf, sizeof buf)) > 0) {
            if (got) got->assign(buf, buf + n);
            while (a->recv(&from, buf, sizeof buf) > 0) {}
            while (b->recv(&from, buf, sizeof buf) > 0) {}
            return true;
        }
        hdnet_sleep_us(2000);
    }
    return false;
}

static int raw_send(uint16_t port, const void* d, size_t n) {
    int s = socket(AF_INET, SOCK_DGRAM, 0);
    sockaddr_in a; memset(&a, 0, sizeof a); a.sin_family = AF_INET; a.sin_port = htons(port); a.sin_addr.s_addr = htonl(0x7F000001);
    int r = (int)sendto(s, d, n, 0, (sockaddr*)&a, sizeof a);
    close(s);
    return r;
}

int main() {
    hdnet_set_passcode("");
    Tap* ta = new Tap(hdnet_tx_udp_create());
    Tap* tb = new Tap(hdnet_tx_udp_create());
    HdTx* A = hdnet_tx_auth_wrap(ta);
    HdTx* B = hdnet_tx_auth_wrap(tb);
    CHECK(A->open(41501) && B->open(41502), "both open");
    HdnetAddr toB = {0x7F000001u, 41502}, toA = {0x7F000001u, 41501};
    std::vector<uint8_t> got;
    const char* msg = "MH\x01\x05 engine datagram";
    CHECK(pump_until(A, B, toB, msg, 3000, &got) && got.size() == strlen(msg) && !memcmp(got.data(), msg, got.size()), "authenticated round trip delivers the datagram intact");
    /* on the wire nothing is readable */
    bool plain = false;
    for (auto& p : ta->sent) if (p.size() >= 8 && memmem(p.data(), p.size(), "engine datagram", 15)) plain = true;
    CHECK(!plain, "the datagram is not on the wire in clear (%zu packets sent)", ta->sent.size());
    /* drain any remaining in-flight datagrams from pump_until before testing forged packets */
    uint8_t buf[256]; HdnetAddr from; int n = 0;
    for (int i = 0; i < 25; i++) {
        A->service(); B->service();
        while (A->recv(&from, buf, sizeof buf) > 0) {}
        while (B->recv(&from, buf, sizeof buf) > 0) {}
        hdnet_sleep_us(2000);
    }
    /* forged plaintext engine packet and a forged DATA packet are dropped */
    uint8_t forged[64]; memset(forged, 0, sizeof forged); forged[0] = 'M'; forged[1] = 'H'; forged[2] = 1; forged[3] = 5;
    raw_send(41502, forged, 40);
    uint8_t fdata[64]; memset(fdata, 0x41, sizeof fdata); fdata[0] = 0xE1;
    raw_send(41502, fdata, 48);
    for (int i = 0; i < 50; i++) { B->service(); hdnet_sleep_us(2000); }
    n = B->recv(&from, buf, sizeof buf);
    CHECK(n <= 0, "forged plaintext / forged DATA are not delivered (recv=%d)", n);
    /* replay of a captured, genuine DATA datagram */
    std::vector<uint8_t> cap;
    for (auto& p : ta->sent) if (!p.empty() && p[0] == 0xE1) cap = p;
    CHECK(!cap.empty(), "captured a genuine DATA datagram");
    for (int i = 0; i < 20; i++) { B->service(); while (B->recv(&from, buf, sizeof buf) > 0) {} hdnet_sleep_us(2000); }
    raw_send(41502, cap.data(), cap.size());
    for (int i = 0; i < 50; i++) { B->service(); hdnet_sleep_us(2000); }
    n = B->recv(&from, buf, sizeof buf);
    CHECK(n <= 0, "a replayed datagram is dropped (recv=%d)", n);
    /* SEC-NET #5: unknown T_DATA must NOT trigger T_HELLO or allocate a session,
     * zero/reflected T_HELLO must be rejected, and flooding T_HELLO must NOT evict an active session! */
    std::vector<uint8_t> b_hello;
    for (auto& p : tb->sent) if (p.size() == 50 && p[0] == 0xE0 && p[1] == 2) { b_hello = p; break; }
    CHECK(!b_hello.empty(), "captured B's 50-byte T_HELLO for reflection check");
    size_t sent_before_unknown_data = tb->sent.size();
    for (int k = 0; k < 24; k++) {
        uint8_t udata[48]; memset(udata, 0x55, sizeof udata); udata[0] = 0xE1;
        raw_send(41502, udata, sizeof udata);
    }
    for (int i = 0; i < 20; i++) { B->service(); while (B->recv(&from, buf, sizeof buf) > 0) {} hdnet_sleep_us(2000); }
    CHECK(tb->sent.size() == sent_before_unknown_data, "SEC-NET #5: unknown T_DATA sent zero T_HELLO replies (sent delta=%zu)",
          tb->sent.size() - sent_before_unknown_data);
    /* Flood bogus 42-byte T_HELLO packets: low-order all-zero pubkey and reflected self-pubkey */
    uint8_t zero_hello[50]; memset(zero_hello, 0, sizeof zero_hello); zero_hello[0] = 0xE0; zero_hello[1] = 2;
    size_t sent_before_bad_hello = tb->sent.size();
    for (int k = 0; k < 12; k++) raw_send(41502, zero_hello, sizeof zero_hello);
    if (!b_hello.empty()) for (int k = 0; k < 12; k++) raw_send(41502, b_hello.data(), b_hello.size());
    for (int i = 0; i < 20; i++) { B->service(); while (B->recv(&from, buf, sizeof buf) > 0) {} hdnet_sleep_us(2000); }
    CHECK(tb->sent.size() == sent_before_bad_hello, "SEC-NET #5: zero-pubkey & self-reflected T_HELLO rejected with zero replies");
    /* Flood 24 valid-looking 50-byte T_HELLO packets from fresh ephemeral ports -> must NOT evict live established A */
    for (int k = 0; k < 24; k++) {
        uint8_t rand_hello[50]; rand_hello[0] = 0xE0; rand_hello[1] = 2;
        for (int j = 2; j < 50; j++) rand_hello[j] = (uint8_t)((k * 37 + j * 13 + 7) & 0xff);
        raw_send(41502, rand_hello, sizeof rand_hello);
    }
    for (int i = 0; i < 20; i++) { B->service(); while (B->recv(&from, buf, sizeof buf) > 0) {} hdnet_sleep_us(2000); }
    const char* after_flood = "MH\x01\x05 still-alive";
    size_t a_hellos_before = 0;
    for (auto& p : ta->sent) if (!p.empty() && p[0] == 0xE0) a_hellos_before++;
    CHECK(pump_until(A, B, toB, after_flood, 1000, &got) && got.size() == strlen(after_flood) &&
          !memcmp(got.data(), after_flood, got.size()),
          "SEC-NET #5: established A<->B survived 24-peer T_HELLO flood without eviction");
    size_t a_hellos_after = 0;
    for (auto& p : ta->sent) if (!p.empty() && p[0] == 0xE0) a_hellos_after++;
    CHECK(a_hellos_after == a_hellos_before, "SEC-NET #5: no re-handshake triggered after flood (%zu -> %zu)", a_hellos_before, a_hellos_after);
    /* ---- H6: re-handshake ------------------------------------------------------------------------------------------------- */
    {
        uint8_t k1[32], kb1[32]; uint64_t c1 = 0; uint32_t g1 = 0;
        CHECK(hdnet_auth_test_peek(A, &toB, k1, &c1, &g1) && hdnet_auth_test_peek(B, &toA, kb1, NULL, NULL) && !memcmp(k1, kb1, 32),
              "A and B hold the same key (gen %u, A's counter %llu)", g1, (unsigned long long)c1);
        /* no HELLO ping-pong: an idle established pair sends no HELLOs at all */
        size_t ha = 0, hb = 0;
        for (auto& p : ta->sent) if (!p.empty() && p[0] == 0xE0) ha++;
        for (auto& p : tb->sent) if (!p.empty() && p[0] == 0xE0) hb++;
        for (int i = 0; i < 150; i++) { A->service(); B->service(); while (A->recv(&from, buf, sizeof buf) > 0) {} while (B->recv(&from, buf, sizeof buf) > 0) {} hdnet_sleep_us(2000); }
        size_t ha2 = 0, hb2 = 0;
        for (auto& p : ta->sent) if (!p.empty() && p[0] == 0xE0) ha2++;
        for (auto& p : tb->sent) if (!p.empty() && p[0] == 0xE0) hb2++;
        CHECK(ha2 == ha && hb2 == hb, "no HELLO ping-pong on an established session (A %zu->%zu, B %zu->%zu)", ha, ha2, hb, hb2);
        /* A forgets B (an eviction / a restarted session on A's side) while B's session is live: B must NOT re-key at once */
        hdnet_auth_test_set_idle_ms(400, 0);
        CHECK(pump_until(A, B, toB, "MH\x01\x05 live", 1000, &got), "A->B live just before A forgets B");
        hdnet_auth_test_forget(A, &toB);
        const char* m2 = "MH\x01\x05 after re-key";
        bool early = false;
        { uint64_t t0 = hdnet_now_us(); uint8_t kb[32];
          while (hdnet_now_us() - t0 < 150000) { A->send(toB, m2, strlen(m2)); A->service(); B->service(); while (A->recv(&from, buf, sizeof buf) > 0) {}
            while (B->recv(&from, buf, sizeof buf) > 0) {} if (hdnet_auth_test_peek(B, &toA, kb, NULL, NULL) && memcmp(kb, kb1, 32)) early = true; hdnet_sleep_us(5000); } }
        CHECK(!early, "a live session is not re-keyed by an unauthenticated HELLO inside the idle window");
        /* after the idle window the re-handshake goes through, with a NEW key on both sides, and B accepts A's counter starting at 1 again
         * (before the fix: same key rebuilt, counter reset -> nonce reuse and B rejected everything as a replay) */
        CHECK(pump_until(A, B, toB, m2, 3000, &got) && got.size() == strlen(m2), "re-HELLO after idle: datagrams flow again (no replay-reject)");
        uint8_t k2[32], kb2[32]; uint64_t c2 = 0; uint32_t g2 = 0;
        CHECK(hdnet_auth_test_peek(A, &toB, k2, &c2, &g2) && hdnet_auth_test_peek(B, &toA, kb2, NULL, NULL) && !memcmp(k2, kb2, 32),
              "after the re-HELLO A and B agree on the key");
        CHECK(memcmp(k1, k2, 32) != 0, "the re-HELLO derived a DIFFERENT key (same public keys, fresh nonces)");
        /* a second forced re-handshake: a third key, and no key ever repeats -> no (key, counter) nonce pair can repeat */
        hdnet_auth_test_forget(A, &toB);
        for (int i = 0; i < 120; i++) { A->service(); B->service(); while (B->recv(&from, buf, sizeof buf) > 0) {} hdnet_sleep_us(5000); }
        const char* m3 = "MH\x01\x05 third key";
        CHECK(pump_until(A, B, toB, m3, 3000, &got) && got.size() == strlen(m3), "second re-HELLO: datagrams flow again");
        uint8_t k3[32];
        CHECK(hdnet_auth_test_peek(A, &toB, k3, NULL, NULL) && memcmp(k3, k1, 32) && memcmp(k3, k2, 32), "the third key differs from both earlier keys");
        /* every DATA datagram A ever sent: (key epoch, counter) never repeats. Epochs are split where the counter drops back. */
        {
            std::vector<std::pair<int, uint64_t>> seen; int epoch = 0; uint64_t prev = 0; bool dup = false;
            for (auto& p : ta->sent) {
                if (p.size() < 9 || p[0] != 0xE1) continue;
                uint64_t c = 0; for (int i = 0; i < 8; i++) c = (c << 8) | p[1 + i];
                if (c <= prev) epoch++;
                prev = c;
                for (auto& q : seen) if (q.first == epoch && q.second == c) dup = true;
                seen.push_back({epoch, c});
            }
            CHECK(!dup && epoch >= 2, "no AEAD nonce (key epoch, counter) repeats over %d key epochs (%zu DATA datagrams)", epoch + 1, seen.size());
        }
        hdnet_auth_test_set_idle_ms(0, 0);
    }
    (void)toA;
    delete A; delete B;
    /* passcode mismatch: two processes, different codes, nothing is delivered; same code: delivered */
    for (int same = 0; same < 2; same++) {
        pid_t pid = fork();
        if (pid == 0) {
            hdnet_set_passcode(same ? "4711" : "9999");
            HdTx* D = hdnet_tx_auth_wrap(hdnet_tx_udp_create());
            D->open(41512);
            uint64_t t0 = hdnet_now_us(); int got2 = 0;
            while (hdnet_now_us() - t0 < 2500000) { D->service(); uint8_t b[256]; HdnetAddr f; if (D->recv(&f, b, sizeof b) > 0) got2 = 1; hdnet_sleep_us(2000); }
            _exit(got2);
        }
        hdnet_set_passcode("4711");
        HdTx* C = hdnet_tx_auth_wrap(hdnet_tx_udp_create());
        C->open(41511);
        HdnetAddr toD = {0x7F000001u, 41512};
        uint64_t t0 = hdnet_now_us();
        while (hdnet_now_us() - t0 < 2300000) { C->send(toD, "hello", 5); C->service(); uint8_t b[64]; HdnetAddr f; while (C->recv(&f, b, sizeof b) > 0) {} hdnet_sleep_us(5000); }
        delete C;
        int st = 0; waitpid(pid, &st, 0);
        int delivered = WIFEXITED(st) ? WEXITSTATUS(st) : -1;
        CHECK(delivered == (same ? 1 : 0), "%s passcodes: delivered=%d", same ? "equal" : "different", delivered);
    }
    printf("%d failure(s)\n", fails);
    return fails ? 1 : 0;
}
