/* Melee HD 1.2 VLink transport & I/O worker unit tests (ASan + UBSan):
 *  1. Lock-free SPSC VLinkIo::RxRing (FIFO, wraparound, full/drop accounting, arrivalUs, concurrent SPSC stress)
 *  2. 50 ms Wi-Fi PSM keepalive (zero overhead at 60 Hz, 50 ms ticks when idle) + arrival-timestamped microsecond RTT
 *  3. Fast initial hole-punch burst (180 ms for first 2 s, relaxing to 500 ms afterwards)
 *  4. Seamless direct P2P upgrade from TURN relay (one symmetric + one cone NAT, replay rejection, late UPnP candidate)
 *  5. Dedicated OnlineNet I/O worker thread (2 ms cadence off Core 0, clean join on Stop, SetMappedCandidate)
 *  6. hdsvc matchId handoff from POST /started via NpNetMatchId() suppressing mid-match K_ROOM_PEEK HTTP bursts */
#define friend friend_
#include "../contract/online_client.h"
#undef friend
#include "../hdsvc.h"
#include "../vlink/vlink_rx_ring.h"
#include "../vlink/online/np_online.h"
#include "../vlink/online/np_signal_http.h"
#include "../vlink/online/np_crypto.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <pthread.h>
#include <sys/socket.h>
#include <unistd.h>

#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <map>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

using namespace NpNet;

static int g_fails = 0;
#define CHECK(cond, ...)                                                                                   \
    do {                                                                                                   \
        if (!(cond)) {                                                                                     \
            ++g_fails;                                                                                     \
            printf("FAIL %s:%d (%s): ", __FILE__, __LINE__, #cond);                                        \
            printf(__VA_ARGS__);                                                                           \
            printf("\n");                                                                                  \
        }                                                                                                  \
    } while (0)

/* ========================================================================
 * 1. Lock-free SPSC RxRing tests
 * ======================================================================== */
static void TestRxRing() {
    VLinkIo::RxRing<16, 64> ring;
    CHECK(ring.Alloc(), "RxRing::Alloc succeeded");
    CHECK(ring.Size() == 0 && ring.Dropped() == 0 && ring.Peak() == 0, "fresh ring empty");

    // Push 16 packets (full), then verify 17th drops and increments Dropped().
    for (uint32_t i = 0; i < 16; ++i) {
        uint8_t payload[8];
        memcpy(payload, &i, 4);
        memset(payload + 4, int(i + 1), 4);
        CHECK(ring.Push(0x0A000001u + i, uint16_t(24100 + i), payload, sizeof payload, 100000ull + i * 500ull),
              "push slot %u", i);
    }
    uint8_t extra[4] = {1, 2, 3, 4};
    CHECK(!ring.Push(0x0A000099u, 24199, extra, sizeof extra, 999999ull), "push when full rejected");
    CHECK(!ring.Push(0x0A000099u, 24199, extra, 0, 999999ull), "zero-length push rejected");
    uint8_t huge[65] = {};
    CHECK(!ring.Push(0x0A000099u, 24199, huge, sizeof huge, 999999ull), "oversized push rejected");
    CHECK(ring.Dropped() == 3 && ring.Peak() == 16 && ring.Size() == 16,
          "ring accounting dropped=%u peak=%u size=%u", ring.Dropped(), ring.Peak(), ring.Size());

    // Pop half, push more (wraparound), pop all and verify FIFO + timestamps.
    for (uint32_t i = 0; i < 8; ++i) {
        uint32_t ip = 0;
        uint16_t port = 0;
        uint64_t ts = 0;
        uint8_t out[16] = {};
        const int n = ring.Pop(&ip, &port, out, sizeof out, &ts);
        uint32_t seq = 0;
        memcpy(&seq, out, 4);
        CHECK(n == 8 && seq == i && ip == 0x0A000001u + i && port == uint16_t(24100 + i) && ts == 100000ull + i * 500ull,
              "pop %u matched FIFO and arrivalUs", i);
    }
    for (uint32_t i = 16; i < 24; ++i) {
        uint8_t payload[8];
        memcpy(payload, &i, 4);
        memset(payload + 4, 0x5A, 4);
        CHECK(ring.Push(0x0A000001u + i, uint16_t(24100 + i), payload, sizeof payload, 100000ull + i * 500ull),
              "wraparound push %u", i);
    }
    for (uint32_t i = 8; i < 24; ++i) {
        uint32_t ip = 0;
        uint16_t port = 0;
        uint64_t ts = 0;
        uint8_t out[16] = {};
        const int n = ring.Pop(&ip, &port, out, sizeof out, &ts);
        uint32_t seq = 0;
        memcpy(&seq, out, 4);
        CHECK(n == 8 && seq == i && ts == 100000ull + i * 500ull, "wraparound pop %u", i);
    }
    CHECK(ring.Size() == 0, "ring drained after wraparound");

    // Concurrent SPSC stress test: 40,000 packets across two real threads (ASan/UBSan clean).
    VLinkIo::RxRing<128, 1500> bigRing;
    CHECK(bigRing.Alloc(), "128x1500 ring alloc");
    const uint32_t kTotal = 40000;
    std::atomic<bool> producerDone{false};
    std::thread producer([&]() {
        uint8_t pkt[32] = {};
        for (uint32_t i = 0; i < kTotal; ++i) {
            memcpy(pkt, &i, 4);
            pkt[4] = uint8_t(i & 0xFF);
            pkt[31] = uint8_t((i >> 8) & 0xFF);
            const uint64_t ts = VLinkIo::NowUs();
            while (!bigRing.Push(0xC0A80102u, 24110, pkt, sizeof pkt, ts)) {
                sched_yield();
            }
        }
        producerDone.store(true, std::memory_order_release);
    });
    uint32_t expected = 0;
    uint64_t lastTs = 0;
    bool orderOk = true;
    while (expected < kTotal) {
        uint32_t ip = 0;
        uint16_t port = 0;
        uint64_t ts = 0;
        uint8_t buf[64] = {};
        const int n = bigRing.Pop(&ip, &port, buf, sizeof buf, &ts);
        if (n <= 0) {
            if (producerDone.load(std::memory_order_acquire) && bigRing.Size() == 0) break;
            sched_yield();
            continue;
        }
        uint32_t seq = 0;
        memcpy(&seq, buf, 4);
        if (n != 32 || seq != expected || ip != 0xC0A80102u || port != 24110 ||
            buf[4] != uint8_t(expected & 0xFF) || buf[31] != uint8_t((expected >> 8) & 0xFF) || ts < lastTs) {
            orderOk = false;
            break;
        }
        lastTs = ts;
        ++expected;
    }
    producer.join();
    CHECK(orderOk && expected == kTotal, "concurrent SPSC stress received %u/%u in exact order", expected, kTotal);
    bigRing.Free();
    printf("ok   TestRxRing\n");
}

/* ========================================================================
 * Virtual-time UDP helper for Peer tests
 * ======================================================================== */
struct VirtDg {
    Addr from, to;
    std::vector<uint8_t> bytes;
    uint64_t deliverAtUs = 0;
};

struct VirtNet {
    uint64_t nowUs = 1000000ull;   // start at 1000 ms
    std::map<uint32_t, std::deque<VirtDg>> queues;
    std::vector<std::pair<uint64_t, VirtDg>> log;
    bool blockDirect = false;
    uint32_t blockDirectToIp = 0;  // optional asymmetric NAT simulation: drop direct packets to this IP only
    uint64_t extraDelayUs = 0;

    static uint64_t NowMsFn(void* ctx) { return static_cast<VirtNet*>(ctx)->nowUs / 1000ull; }
    static uint64_t NowUsFn(void* ctx) { return static_cast<VirtNet*>(ctx)->nowUs; }
};

struct VirtUdp : Udp {
    VirtNet* net;
    Addr me;
    bool open = true;
    VirtUdp(VirtNet* n, Addr a) : net(n), me(a) {}
    bool Open(uint16_t) override { open = true; return true; }
    void Close() override { open = false; }
    bool IsOpen() const override { return open; }
    int SendTo(const Addr& to, const void* d, size_t n) override {
        VirtDg g;
        g.from = me;
        g.to = to;
        g.bytes.assign(static_cast<const uint8_t*>(d), static_cast<const uint8_t*>(d) + n);
        g.deliverAtUs = net->nowUs + net->extraDelayUs;
        net->log.push_back({net->nowUs, g});
        const bool isDirect = (to.port != 3478);
        const bool blocked = isDirect && (net->blockDirect || (net->blockDirectToIp && to.ip == net->blockDirectToIp));
        if (!blocked) {
            net->queues[to.ip].push_back(g);
        }
        return int(n);
    }
    int RecvFrom(Addr* f, void* b, size_t cap) override { return RecvFromTimed(f, b, cap, nullptr); }
    int RecvFromTimed(Addr* f, void* b, size_t cap, uint64_t* arrivalUs) override {
        auto& q = net->queues[me.ip];
        if (q.empty() || q.front().deliverAtUs > net->nowUs) return 0;
        VirtDg g = q.front();
        q.pop_front();
        const size_t n = g.bytes.size() < cap ? g.bytes.size() : cap;
        memcpy(b, g.bytes.data(), n);
        *f = g.from;
        if (arrivalUs) *arrivalUs = g.deliverAtUs;
        return int(n);
    }
    uint32_t LocalIp() override { return me.ip; }
    uint16_t LocalPort() override { return me.port; }
};

/* ========================================================================
 * 2. 50 ms Wi-Fi PSM keepalive & arrival-timestamped microsecond RTT
 * ======================================================================== */
static void TestPsmKeepaliveAndRttUs() {
    PunchConfig def;
    CHECK(def.keepaliveMs == 50, "default keepaliveMs is 50 (got %u)", def.keepaliveMs);
    CHECK(def.fastIntervalMs == 180 && def.fastDurationMs == 2000,
          "default fast punch burst is %u ms for %u ms", def.fastIntervalMs, def.fastDurationMs);

    VirtNet net;
    VirtUdp ua(&net, MakeAddr(203, 0, 113, 10, 24110));
    VirtUdp ub(&net, MakeAddr(203, 0, 113, 20, 24110));
    Env ea, eb;
    ea.udp = &ua; ea.now = VirtNet::NowMsFn; ea.nowUs = VirtNet::NowUsFn; ea.nowCtx = &net; ea.random = SystemRandom;
    eb.udp = &ub; eb.now = VirtNet::NowMsFn; eb.nowUs = VirtNet::NowUsFn; eb.nowCtx = &net; eb.random = SystemRandom;

    PeerParams pa, pb;
    pa.mySlot = 0; pa.peerSlot = 1; pa.cookie = 0x11223344u; memset(pa.key, 0x42, 32);
    pb.mySlot = 1; pb.peerSlot = 0; pb.cookie = 0x11223344u; memset(pb.key, 0x42, 32);
    pa.cands[pa.nCands++] = Candidate(ub.me, CAND_PUBLIC);
    pb.cands[pb.nCands++] = Candidate(ua.me, CAND_PUBLIC);

    Peer a, b;
    CHECK(a.Begin(&ea, pa) && b.Begin(&eb, pb), "Peer::Begin succeeded");

    auto pump = [&](uint64_t stepUs) {
        net.nowUs += stepUs;
        uint8_t buf[1500];
        Addr from;
        uint64_t arrUs = 0;
        int n = 0;
        while ((n = ua.RecvFromTimed(&from, buf, sizeof buf, &arrUs)) > 0) a.OnPacket(from, buf, size_t(n), false, arrUs);
        while ((n = ub.RecvFromTimed(&from, buf, sizeof buf, &arrUs)) > 0) b.OnPacket(from, buf, size_t(n), false, arrUs);
        a.Tick();
        b.Tick();
    };

    for (int i = 0; i < 100 && (!a.Established() || !b.Established()); ++i) pump(10000);
    CHECK(a.Established() && b.Established(), "peers established direct link");

    // Phase A: Active 60 Hz gameplay (16 ms per frame for 1600 ms) -> ZERO keepalive packets!
    const uint64_t ctrlBeforeActive = b.Stats().ctrlRecv;
    const uint64_t pingsBeforeActive = a.Stats().pingsSent;
    uint8_t frame[12] = {1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12};
    for (int f = 0; f < 100; ++f) {
        a.SendFrame(frame, sizeof frame);
        b.SendFrame(frame, sizeof frame);
        pump(16000);
        uint8_t out[64];
        while (a.PopFrame(out, sizeof out) > 0) {}
        while (b.PopFrame(out, sizeof out) > 0) {}
    }
    const uint64_t ctrlDuringActive = b.Stats().ctrlRecv - ctrlBeforeActive;
    const uint64_t pingsDuringActive = a.Stats().pingsSent - pingsBeforeActive;
    // Only pings/pongs (~1-2 per second) should appear in ctrlRecv during 60 Hz play — zero keepalives!
    CHECK(ctrlDuringActive <= pingsDuringActive * 2 + 2,
          "active 60 Hz sends zero extra keepalives (ctrl=%u, pings=%u)",
          unsigned(ctrlDuringActive), unsigned(pingsDuringActive));

    // Phase B: Idle gap (CSS/pause) of 500 ms with no gameplay frames -> 50 ms PSM keepalives fire (~9-10 times)!
    const uint64_t ctrlBeforeIdle = b.Stats().ctrlRecv;
    for (int t = 0; t < 50; ++t) pump(10000);
    const uint64_t ctrlDuringIdle = b.Stats().ctrlRecv - ctrlBeforeIdle;
    CHECK(ctrlDuringIdle >= 8 && ctrlDuringIdle <= 14,
          "idle 500 ms gap fires ~10 PSM keepalives at 50 ms cadence (got %u)", unsigned(ctrlDuringIdle));

    // Phase C: Arrival-timestamped microsecond RTT accuracy even if consumer drains 16 ms late!
    Peer c, d;
    VirtNet net2;
    VirtUdp uc(&net2, MakeAddr(203, 0, 113, 30, 24110));
    VirtUdp ud(&net2, MakeAddr(203, 0, 113, 40, 24110));
    Env ec, ed;
    ec.udp = &uc; ec.now = VirtNet::NowMsFn; ec.nowUs = VirtNet::NowUsFn; ec.nowCtx = &net2; ec.random = SystemRandom;
    ed.udp = &ud; ed.now = VirtNet::NowMsFn; ed.nowUs = VirtNet::NowUsFn; ed.nowCtx = &net2; ed.random = SystemRandom;
    PeerParams pc = pa, pd = pb;
    pc.cands[0] = Candidate(ud.me, CAND_PUBLIC);
    pd.cands[0] = Candidate(uc.me, CAND_PUBLIC);
    c.Begin(&ec, pc);
    d.Begin(&ed, pd);
    // Connect c & d, then send 12 pings with 6,250 us one-way delay (12,500 us = 12.5 ms true RTT)
    // while simulating Core 0 draining every pong 15 ms LATE: arrival-stamped RTT MUST stay 12 ms (not 27 ms)!
    for (int i = 0; i < 60 && (!c.Connected() || !d.Connected()); ++i) {
        net2.nowUs += 10000;
        uint8_t buf[1500]; Addr f; uint64_t arr = 0; int n;
        while ((n = uc.RecvFromTimed(&f, buf, sizeof buf, &arr)) > 0) c.OnPacket(f, buf, size_t(n), false, arr);
        while ((n = ud.RecvFromTimed(&f, buf, sizeof buf, &arr)) > 0) d.OnPacket(f, buf, size_t(n), false, arr);
        c.Tick(); d.Tick();
    }
    net2.extraDelayUs = 6250;
    for (int k = 0; k < 2; ++k) {
        net2.nowUs += 10000;
        uint8_t buf[1500]; Addr f; uint64_t arr = 0; int n;
        while ((n = uc.RecvFromTimed(&f, buf, sizeof buf, &arr)) > 0) c.OnPacket(f, buf, size_t(n), false, arr);
        while ((n = ud.RecvFromTimed(&f, buf, sizeof buf, &arr)) > 0) d.OnPacket(f, buf, size_t(n), false, arr);
    }
    for (int round = 0; round < 24; ++round) {
        net2.nowUs += 1000000;
        c.Tick();
        net2.nowUs += 6250;
        uint8_t buf[1500]; Addr f; uint64_t arr = 0; int n;
        while ((n = ud.RecvFromTimed(&f, buf, sizeof buf, &arr)) > 0) d.OnPacket(f, buf, size_t(n), false, arr);
        net2.nowUs += 21250;   // T0 + 27500 us (15 ms after actual socket arrival at T0 + 12500 us)
        while ((n = uc.RecvFromTimed(&f, buf, sizeof buf, &arr)) > 0) c.OnPacket(f, buf, size_t(n), false, arr);
    }
    CHECK(c.RttMinMs() == 12 && c.RttMs() == 12,
          "arrival-stamped RTT is 12 ms despite 15 ms consumer delay (srtt=%d ms, min=%d ms)", c.RttMs(), c.RttMinMs());
    printf("ok   TestPsmKeepaliveAndRttUs\n");
}

/* ========================================================================
 * 3. Fast initial hole-punch burst (180 ms for first 2 s, then 500 ms)
 * ======================================================================== */
static void TestFastInitialPunchBurst() {
    VirtNet net;
    VirtUdp ua(&net, MakeAddr(203, 0, 113, 1, 24110));
    Env ea;
    ea.udp = &ua; ea.now = VirtNet::NowMsFn; ea.nowUs = VirtNet::NowUsFn; ea.nowCtx = &net; ea.random = SystemRandom;
    PeerParams pa;
    pa.mySlot = 0; pa.peerSlot = 1; pa.cookie = 0x55667788u; memset(pa.key, 0x11, 32);
    pa.cands[pa.nCands++] = Candidate(MakeAddr(203, 0, 113, 99, 24110), CAND_PUBLIC);

    Peer p;
    CHECK(p.Begin(&ea, pa), "Peer::Begin for punch burst test");
    const uint64_t t0 = net.nowUs;
    int fastProbes = 0, slowProbes = 0;
    size_t seen = 0;
    for (int ms = 0; ms < 3500; ms += 10) {
        p.Tick();
        while (seen < net.log.size()) {
            const uint64_t relMs = (net.log[seen].first - t0) / 1000ull;
            if (relMs < 2000) ++fastProbes;
            else ++slowProbes;
            ++seen;
        }
        net.nowUs += 10000;
    }
    // 0, 180, 360, ..., 1980 ms = 12 fast rounds; then 2160, 2660, 3160 = 3 slow rounds
    CHECK(fastProbes >= 11 && fastProbes <= 13, "first 2s fast burst fired %d rounds (expected ~12 at 180 ms)", fastProbes);
    CHECK(slowProbes >= 2 && slowProbes <= 4, "next 1.5s relaxed to 500 ms fired %d rounds (expected ~3)", slowProbes);
    printf("ok   TestFastInitialPunchBurst\n");
}

/* ========================================================================
 * 4. Seamless direct P2P upgrade from TURN relay + replay protection + late UPnP candidate
 * ======================================================================== */
static void TestDirectUpgradeFromTurn() {
    VirtNet net;
    const Addr relaySrv = MakeAddr(198, 51, 100, 50, 3478);
    const uint16_t kChanA = 0x4001, kChanB = 0x4002;
    VirtUdp ua(&net, MakeAddr(203, 0, 113, 11, 24110));
    VirtUdp ub(&net, MakeAddr(203, 0, 113, 22, 24110));
    Env ea, eb;
    ea.udp = &ua; ea.now = VirtNet::NowMsFn; ea.nowUs = VirtNet::NowUsFn; ea.nowCtx = &net; ea.random = SystemRandom;
    eb.udp = &ub; eb.now = VirtNet::NowMsFn; eb.nowUs = VirtNet::NowUsFn; eb.nowCtx = &net; eb.random = SystemRandom;

    PeerParams pa, pb;
    pa.mySlot = 0; pa.peerSlot = 1; pa.cookie = 0xAABBCCDDu; memset(pa.key, 0x77, 32);
    pa.myNat = NAT_SYMMETRIC; pa.peerNat = NAT_CONE;
    pa.cfg.symmetricRelay = false;
    pa.cands[pa.nCands++] = Candidate(ub.me, CAND_PUBLIC);

    pb.mySlot = 1; pb.peerSlot = 0; pb.cookie = 0xAABBCCDDu; memset(pb.key, 0x77, 32);
    pb.myNat = NAT_CONE; pb.peerNat = NAT_SYMMETRIC;
    pb.cfg.symmetricRelay = false;
    pb.cands[pb.nCands++] = Candidate(ua.me, CAND_PUBLIC);

    Peer a, b;
    CHECK(a.Begin(&ea, pa) && b.Begin(&eb, pb), "symmetric+cone Begin");
    a.SetRelay(relaySrv, kChanA);
    b.SetRelay(relaySrv, kChanB);

    // Block direct initially so both connect over TURN relay first!
    net.blockDirect = true;
    auto pumpRelay = [&](int ms) {
        for (int t = 0; t < ms; t += 10) {
            net.nowUs += 10000;
            // Forward TURN ChannelData between relaySrv queues and peers
            auto& rq = net.queues[relaySrv.ip];
            while (!rq.empty() && rq.front().deliverAtUs <= net.nowUs) {
                VirtDg g = rq.front();
                rq.pop_front();
                if (g.bytes.size() < 4) continue;
                const uint16_t ch = uint16_t((g.bytes[0] << 8) | g.bytes[1]);
                const size_t len = size_t((g.bytes[2] << 8) | g.bytes[3]);
                if (len + 4 > g.bytes.size()) continue;
                if (ch == kChanA) b.OnPacket(relaySrv, g.bytes.data() + 4, len, true, g.deliverAtUs);
                else if (ch == kChanB) a.OnPacket(relaySrv, g.bytes.data() + 4, len, true, g.deliverAtUs);
            }
            uint8_t buf[1500]; Addr f; uint64_t arr = 0; int n;
            while ((n = ua.RecvFromTimed(&f, buf, sizeof buf, &arr)) > 0) a.OnPacket(f, buf, size_t(n), false, arr);
            while ((n = ub.RecvFromTimed(&f, buf, sizeof buf, &arr)) > 0) b.OnPacket(f, buf, size_t(n), false, arr);
            a.Tick();
            b.Tick();
        }
    };

    pumpRelay(600);
    CHECK(a.Connected() && b.Connected(), "both connected over TURN fallback");
    CHECK(a.Path().kind == CAND_RELAY && b.Path().kind == CAND_RELAY, "initial path is CAND_RELAY");

    // Security check 1: a replayed PUNCH from an earlier session (wrong peerHello_) arriving directly while on TURN MUST be rejected!
    {
        uint8_t punchKey[32];
        Kdf(punchKey, pa.key, "MSCN punch v1", 13);
        uint8_t forged[Peer::kPunchSize] = {};
        forged[0] = kTypePunch;
        forged[1] = 1; // from peerSlot 1
        forged[2] = 0; // to mySlot 0
        forged[3] = 1; // ACK
        memset(forged + 4, 0xEE, 8);  // stale hello != current peerHello_
        memset(forged + 12, 0xDD, 8);
        forged[20] = 0xAA; forged[21] = 0xBB; forged[22] = 0xCC; forged[23] = 0xDD;
        Mac16(forged + 24, punchKey, forged, 24);
        const uint64_t staleBefore = a.Stats().punchStale;
        CHECK(!a.OnPacket(MakeAddr(198, 51, 100, 99, 55555), forged, sizeof forged, false, net.nowUs),
              "stale-hello direct punch rejected while on TURN");
        CHECK(a.Stats().punchStale == staleBefore + 1 && a.Path().kind == CAND_RELAY,
              "path stayed CAND_RELAY after stale direct punch");
    }

    // Security check 2 (C1): even an ACTIVE-SESSION authentic PUNCH carrying valid MAC + current hello_ + peerHello_
    // spoofed from an attacker IP MUST NOT hijack path_ off TURN (path_ only migrates on bidirectional AEAD kCtrlPong)!
    {
        std::vector<uint8_t> livePunchFromB;
        for (size_t i = net.log.size(); i > 0; --i) {
            const VirtDg& dg = net.log[i - 1].second;
            if (dg.from == ub.me && dg.bytes.size() == Peer::kPunchSize + 4 && dg.bytes[4] == kTypePunch) {
                livePunchFromB.assign(dg.bytes.begin() + 4, dg.bytes.end());
                // Ensure echo bytes [12..19] are non-zero (echoing A's live hello)
                bool hasEcho = false;
                for (int k = 12; k < 20; ++k) if (livePunchFromB[size_t(k)] != 0) hasEcho = true;
                if (hasEcho) break;
                livePunchFromB.clear();
            }
        }
        CHECK(livePunchFromB.size() == Peer::kPunchSize, "captured live-session PUNCH from B for spoof test");
        if (livePunchFromB.size() == Peer::kPunchSize) {
            const Addr spoofed = MakeAddr(198, 51, 100, 88, 44444);
            a.OnPacket(spoofed, livePunchFromB.data(), livePunchFromB.size(), false, net.nowUs);
            CHECK(a.Path().kind == CAND_RELAY,
                  "live-session spoofed direct PUNCH CANNOT hijack path_ off TURN (path=%d)", int(a.Path().kind));
        }
    }

    // Asymmetric NAT check (C1): if direct traffic only flows B -> A (A -> B blocked), NEITHER side may drop TURN!
    net.blockDirect = false;
    net.blockDirectToIp = ub.me.ip;   // drop direct packets A -> B; allow B -> A only
    pumpRelay(600);
    CHECK(a.Path().kind == CAND_RELAY && b.Path().kind == CAND_RELAY,
          "asymmetric one-way direct path keeps both peers safely on TURN (a=%d b=%d)",
          int(a.Path().kind), int(b.Path().kind));

    // Now unblock bidirectional direct path: authenticated AEAD kCtrlPing/kCtrlPong proves bidirectional reachability
    // and upgrades BOTH peers seamlessly off TURN!
    net.blockDirectToIp = 0;
    pumpRelay(800);
    CHECK(a.Path().kind == CAND_PUBLIC && b.Path().kind == CAND_PUBLIC,
          "bidirectional AEAD kCtrlPing/kCtrlPong upgraded both peers off TURN (a=%d b=%d)",
          int(a.Path().kind), int(b.Path().kind));
    CHECK(a.Stats().roams >= 1 && b.Stats().roams >= 1,
          "roams recorded (a=%u b=%u)", unsigned(a.Stats().roams), unsigned(b.Stats().roams));

    // Verify encrypted gameplay frame flows over the upgraded direct path!
    const uint8_t msg[8] = {'M', 'E', 'L', 'E', 'E', '1', '.', '2'};
    CHECK(a.SendFrame(msg, sizeof msg), "SendFrame on upgraded direct path");
    pumpRelay(40);
    uint8_t got[32] = {};
    const int gn = b.PopFrame(got, sizeof got);
    CHECK(gn == 8 && memcmp(got, msg, 8) == 0, "direct upgraded frame received intact");

    // Test B: Late UPnP-mapped candidate added via AddCandidate() while on TURN triggers direct upgrade!
    Peer c, d;
    PeerParams pc = pa, pd = pb;
    pc.nCands = 0; // initially NO direct candidate!
    pd.nCands = 0;
    c.Begin(&ea, pc); d.Begin(&eb, pd);
    c.SetRelay(relaySrv, kChanA); d.SetRelay(relaySrv, kChanB);
    auto pumpCD = [&](int ms) {
        for (int t = 0; t < ms; t += 10) {
            net.nowUs += 10000;
            auto& rq = net.queues[relaySrv.ip];
            while (!rq.empty() && rq.front().deliverAtUs <= net.nowUs) {
                VirtDg g = rq.front(); rq.pop_front();
                if (g.bytes.size() < 4) continue;
                const uint16_t ch = uint16_t((g.bytes[0] << 8) | g.bytes[1]);
                const size_t len = size_t((g.bytes[2] << 8) | g.bytes[3]);
                if (len + 4 > g.bytes.size()) continue;
                if (ch == kChanA) d.OnPacket(relaySrv, g.bytes.data() + 4, len, true, g.deliverAtUs);
                else if (ch == kChanB) c.OnPacket(relaySrv, g.bytes.data() + 4, len, true, g.deliverAtUs);
            }
            uint8_t buf[1500]; Addr f; uint64_t arr = 0; int n;
            while ((n = ua.RecvFromTimed(&f, buf, sizeof buf, &arr)) > 0) c.OnPacket(f, buf, size_t(n), false, arr);
            while ((n = ub.RecvFromTimed(&f, buf, sizeof buf, &arr)) > 0) d.OnPacket(f, buf, size_t(n), false, arr);
            c.Tick(); d.Tick();
        }
    };
    pumpCD(600);
    CHECK(c.Connected() && d.Connected() && c.Path().kind == CAND_RELAY && d.Path().kind == CAND_RELAY,
          "c/d connected via TURN with no initial direct candidates");
    // Late UPnP mapping arrives for d!
    c.AddCandidate(Candidate(ub.me, CAND_PUBLIC));
    pumpCD(800);
    CHECK(c.Path().kind == CAND_PUBLIC && d.Path().kind == CAND_PUBLIC,
          "late UPnP candidate upgraded c/d off TURN to direct (c=%d d=%d)",
          int(c.Path().kind), int(d.Path().kind));
    printf("ok   TestDirectUpgradeFromTurn\n");
}

/* ========================================================================
 * 5. Dedicated OnlineNet I/O worker thread (2 ms cadence) + clean Stop() + SetMappedCandidate
 * ======================================================================== */
struct TsMemNet {
    std::mutex mu;
    std::map<uint32_t, std::deque<VirtDg>> queues;
};

struct TsMemUdp : Udp {
    TsMemNet* net;
    Addr me;
    std::atomic<bool> open{false};
    TsMemUdp(TsMemNet* n, Addr a) : net(n), me(a) {}
    bool Open(uint16_t) override { open.store(true); return true; }
    void Close() override { open.store(false); }
    bool IsOpen() const override { return open.load(); }
    int SendTo(const Addr& to, const void* d, size_t n) override {
        if (!open.load()) return -1;
        VirtDg g;
        g.from = me;
        g.to = to;
        g.bytes.assign(static_cast<const uint8_t*>(d), static_cast<const uint8_t*>(d) + n);
        g.deliverAtUs = SteadyNowUs(0);
        std::lock_guard<std::mutex> lk(net->mu);
        net->queues[to.ip].push_back(std::move(g));
        return int(n);
    }
    int RecvFrom(Addr* f, void* b, size_t cap) override { return RecvFromTimed(f, b, cap, nullptr); }
    int RecvFromTimed(Addr* f, void* b, size_t cap, uint64_t* arrivalUs) override {
        if (!open.load()) return -1;
        std::lock_guard<std::mutex> lk(net->mu);
        auto& q = net->queues[me.ip];
        if (q.empty()) return 0;
        VirtDg g = std::move(q.front());
        q.pop_front();
        const size_t n = g.bytes.size() < cap ? g.bytes.size() : cap;
        memcpy(b, g.bytes.data(), n);
        *f = g.from;
        if (arrivalUs) *arrivalUs = g.deliverAtUs;
        return int(n);
    }
    uint32_t LocalIp() override { return me.ip; }
    uint16_t LocalPort() override { return me.port; }
};

static void TestDedicatedOnlineIoThread() {
    TsMemNet net;
    SignalMemoryHub* hub = CreateSignalMemoryHub(123);

    auto makeCfg = [&](uint32_t ip) {
        OnlineConfig c;
        c.udp = new TsMemUdp(&net, Addr(ip, 24110));
        c.signal = CreateMemorySignal(hub);
        c.stunAddrs[0] = MakeAddr(198, 51, 100, 1, 3478);
        c.nStunAddrs = 1;
        memset(c.stunTiming.retransmitMs, 0, sizeof c.stunTiming.retransmitMs);
        c.stunTiming.retransmitMs[0] = 50;
        c.relayEnabled = false;
        c.topology = TOPOLOGY_MESH;
        c.forceTryLocal = true;
        c.statsLogMs = 0;
        c.signalPollMs = 20;
        c.ioThread = true;
        c.ioPollMs = 2;
        c.portMap = false;
        return c;
    };

    OnlineNet host, guest;
    CHECK(host.Start(makeCfg(MakeAddr(192, 0, 2, 10, 0).ip), nullptr, "Host"), "host Start");
    CHECK(host.IoThreadRunning(), "host dedicated I/O worker running");

    // Wait for invite code purely driven by host's background I/O worker (NEVER calling host.Tick() on main thread!).
    std::string invite;
    for (int i = 0; i < 200; ++i) {
        OnlineInfo info;
        host.GetInfo(&info);
        if (info.invite[0]) { invite = info.invite; break; }
        usleep(5000);
    }
    CHECK(!invite.empty(), "host got invite code '%s' autonomously from I/O worker", invite.c_str());

    CHECK(guest.Start(makeCfg(MakeAddr(192, 0, 2, 20, 0).ip), invite.c_str(), "Guest"), "guest Start");
    CHECK(guest.IoThreadRunning(), "guest dedicated I/O worker running");

    // Wait for both sides to reach READY autonomously!
    bool ready = false;
    for (int i = 0; i < 400; ++i) {
        if (host.GetPhase() == OnlineNet::READY && guest.GetPhase() == OnlineNet::READY) { ready = true; break; }
        usleep(5000);
    }
    CHECK(ready, "host & guest reached READY via 2 ms I/O worker threads (host=%d guest=%d)",
          int(host.GetPhase()), int(guest.GetPhase()));

    // Exchange 20 frames across both directions with Core 0 ONLY calling SendFrame / RecvFrame (zero Tick on main thread).
    int received = 0;
    for (int i = 0; i < 20; ++i) {
        uint8_t tx[16];
        memset(tx, i + 1, sizeof tx);
        host.SendFrame(guest.MySlot(), tx, sizeof tx);
        for (int tries = 0; tries < 50; ++tries) {
            int slot = -1;
            uint8_t rx[64] = {};
            const int n = guest.RecvFrame(&slot, rx, sizeof rx);
            if (n == 16 && slot == host.MySlot() && rx[0] == uint8_t(i + 1)) { ++received; break; }
            usleep(2000);
        }
    }
    CHECK(received == 20, "exchanged %d/20 frames via I/O worker without main-thread Tick()", received);

    // Feed mapped candidate (UPnP/NAT-PMP path) and verify thread-safe propagation.
    const Addr mapped = MakeAddr(203, 0, 113, 77, 24110);
    host.SetMappedCandidate(mapped);
    bool mappedSeen = false;
    for (int i = 0; i < 100; ++i) {
        if (guest.MemberMapped(host.MySlot()) == mapped) { mappedSeen = true; break; }
        usleep(5000);
    }
    CHECK(mappedSeen, "SetMappedCandidate propagated cleanly under I/O worker");

    host.Stop();
    guest.Stop();
    CHECK(!host.IoThreadRunning() && !guest.IoThreadRunning(), "I/O worker threads joined cleanly on Stop()");
    DestroySignalMemoryHub(hub);
    printf("ok   TestDedicatedOnlineIoThread\n");
}

/* ========================================================================
 * 6. hdsvc matchId handoff from POST /started suppressing K_ROOM_PEEK bursts
 * ======================================================================== */
struct FakeMatchServer {
    int srvFd = -1;
    uint16_t port = 0;
    std::atomic<bool> stop{false};
    std::atomic<int> startedPosts{0};
    std::atomic<int> roomGetsDuringMatch{0};
    std::atomic<bool> countMatchPeeks{false};
    std::thread th;

    bool Start() {
        srvFd = ::socket(AF_INET, SOCK_STREAM, 0);
        if (srvFd < 0) return false;
        int one = 1;
        setsockopt(srvFd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        sockaddr_in a{};
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
        a.sin_port = 0;
        if (::bind(srvFd, reinterpret_cast<sockaddr*>(&a), sizeof a) != 0) return false;
        socklen_t len = sizeof a;
        getsockname(srvFd, reinterpret_cast<sockaddr*>(&a), &len);
        port = ntohs(a.sin_port);
        if (::listen(srvFd, 16) != 0) return false;
        th = std::thread([this]() { Run(); });
        return true;
    }

    void Stop() {
        stop.store(true);
        if (th.joinable()) th.join();
        if (srvFd >= 0) { ::shutdown(srvFd, SHUT_RDWR); ::close(srvFd); srvFd = -1; }
    }

    void Run() {
        while (!stop.load()) {
            fd_set rfds;
            FD_ZERO(&rfds);
            FD_SET(srvFd, &rfds);
            timeval tv{0, 50000};
            if (select(srvFd + 1, &rfds, nullptr, nullptr, &tv) <= 0) continue;
            int fd = ::accept(srvFd, nullptr, nullptr);
            if (fd < 0) continue;
            Handle(fd);
            ::close(fd);
        }
    }

    void Handle(int fd) {
        timeval tv{1, 0};
        setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
        char buf[4096];
        const ssize_t n = ::recv(fd, buf, sizeof buf - 1, 0);
        if (n <= 0) return;
        buf[n] = 0;
        std::string req(buf, size_t(n));
        size_t sp1 = req.find(' '), sp2 = sp1 == std::string::npos ? std::string::npos : req.find(' ', sp1 + 1);
        if (sp1 == std::string::npos || sp2 == std::string::npos) return;
        std::string method = req.substr(0, sp1);
        std::string path = req.substr(sp1 + 1, sp2 - sp1 - 1);
        size_t q = path.find('?');
        if (q != std::string::npos) path.resize(q);

        std::string body = "{}";
        if (path == "/v1/info") {
            body = "{\"serverMs\":1790000000000,\"features\":{\"turn\":true},\"stun\":[]}";
        } else if (path == "/v1/register") {
            body = "{\"token\":\"tok_io_test\",\"code\":\"VLINK#123\",\"name\":\"LinkTest\",\"region\":2}";
        } else if (path == "/v1/me") {
            body = "{\"code\":\"VLINK#123\",\"name\":\"LinkTest\",\"region\":2,\"relayOnly\":false}";
        } else if (path == "/v1/rooms" && method == "POST") {
            body = "{\"code\":\"RTEST1\",\"name\":\"IO Test\",\"state\":\"open\",\"mode\":\"1v1\","
                   "\"visibility\":\"code\",\"maxPlayers\":2,\"maxSpectators\":0,\"ruleset\":\"competitive\","
                   "\"version\":1,\"role\":\"host\",\"slot\":0,\"hostSlot\":0,\"nextWaitSec\":0,\"nextPollMs\":5000,"
                   "\"you\":{\"slot\":0,\"name\":\"LinkTest\",\"vip\":\"10.0.0.1\"},"
                   "\"members\":[{\"slot\":0,\"name\":\"LinkTest\",\"code\":\"VLINK#123\",\"host\":true,\"role\":\"player\"}],"
                   "\"peers\":[],\"chat\":[]}";
        } else if (path == "/v1/rooms/RTEST1/started" && method == "POST") {
            const int nStart = startedPosts.fetch_add(1) + 1;
            const char* mid = (nStart == 1) ? "M_FAST_99" : "M_FAST_100";
            char b[256];
            snprintf(b, sizeof b,
                     "{\"code\":\"RTEST1\",\"state\":\"started\",\"version\":%d,\"slot\":0,\"hostSlot\":0,"
                     "\"matchId\":\"%s\","
                     "\"you\":{\"slot\":0,\"name\":\"LinkTest\",\"vip\":\"10.0.0.1\"},"
                     "\"peers\":[]}", nStart + 1, mid);
            body = b;
        } else if (path == "/v1/rooms/RTEST1" && method == "GET") {
            if (countMatchPeeks.load()) roomGetsDuringMatch.fetch_add(1);
            body = "{\"code\":\"RTEST1\",\"state\":\"open\",\"version\":1,\"slot\":0,\"hostSlot\":0,"
                   "\"nextWaitSec\":0,\"nextPollMs\":5000,"
                   "\"you\":{\"slot\":0,\"name\":\"LinkTest\",\"vip\":\"10.0.0.1\"},"
                   "\"members\":[{\"slot\":0,\"name\":\"LinkTest\",\"code\":\"VLINK#123\",\"host\":true,\"role\":\"player\"}],"
                   "\"peers\":[],\"chat\":[]}";
        } else if (path == "/v1/rooms/RTEST1/join" && method == "POST") {
            body = "{\"code\":\"RTEST1\",\"state\":\"open\",\"version\":1,\"slot\":0,\"hostSlot\":0,"
                   "\"you\":{\"slot\":0,\"name\":\"LinkTest\",\"vip\":\"10.0.0.1\"},"
                   "\"peers\":[]}";
        } else if (path == "/v1/friends") {
            body = "{\"friends\":[],\"requests\":[],\"invites\":[],\"nextWaitSec\":0,\"nextPollMs\":60000}";
        } else if (path == "/v1/friends/recent") {
            body = "{\"recent\":[]}";
        }

        char hdr[256];
        snprintf(hdr, sizeof hdr, "HTTP/1.1 200 OK\r\nContent-Type: application/json\r\nContent-Length: %zu\r\nConnection: close\r\n\r\n",
                 body.size());
        std::string resp = std::string(hdr) + body;
        (void)::send(fd, resp.data(), resp.size(), 0);
    }
};

static void TestMatchIdHandoffSuppressesRoomPeek() {
    FakeMatchServer srv;
    CHECK(srv.Start(), "FakeMatchServer started");
    char base[64];
    snprintf(base, sizeof base, "http://127.0.0.1:%u", unsigned(srv.port));
    char dir[64];
    snprintf(dir, sizeof dir, "/tmp/vlink-io-acct-%d", int(getpid()));

    hdsvc_configure(base, "1.2.0", "0123456789abcdef", dir);
    oc_register("LinkTest");
    for (int i = 0; i < 200 && oc_op() == OC_LOADING; ++i) { oc_tick(); usleep(5000); }
    CHECK(oc_op() == OC_READY && oc_account()->registered, "registered account for matchId test");

    OcRoomCreate rc{};
    rc.visibility = OC_PUBLIC;
    rc.mode = OC_MODE_1V1;
    rc.max_players = 2;
    oc_room_create(&rc);
    for (int i = 0; i < 200 && oc_op() == OC_LOADING; ++i) { oc_tick(); usleep(5000); }
    CHECK(oc_room()->state == OC_READY && strcmp(hdsvc_room_code(), "RTEST1") == 0,
          "created room RTEST1 (code=%s)", hdsvc_room_code());
    CHECK(hdsvc_match_id()[0] == 0, "no matchId before match starts");

    // Configure & attach OnlineNet (with portMap off and local HTTP signal) so NpNetMatchId() is active!
    CHECK(hdsvc_prepare_transport(), "hdsvc_prepare_transport");
    setenv("MLH_NET_PORTMAP", "0", 1);
    setenv("MLH_NET_IO_THREAD", "1", 1);
    setenv("MLH_NET_POLL_WAIT", "0", 1);
    CHECK(NpNetAttach("RTEST1", 0, "LinkTest") == 1, "NpNetAttach succeeded");

    // Wait for OnlineNet's HttpSignal to enter IN_ROOM.
    for (int i = 0; i < 200; ++i) {
        if (NpNetController() && NpNetController()->GetSignal() &&
            NpNetController()->GetSignal()->GetStatus() == Signal::IN_ROOM) break;
        usleep(5000);
    }
    CHECK(NpNetController() && NpNetController()->GetSignal()->GetStatus() == Signal::IN_ROOM,
          "OnlineNet HttpSignal in room");

    // Activate match in hdsvc and fire POST /v1/rooms/RTEST1/started (as hdnet_hub does on match launch).
    srv.countMatchPeeks.store(true);
    hdsvc_set_match_active(true);
    NpNetController()->GetSignal()->Started();

    // Pump oc_tick() for 400 ms; NpNetMatchId() hands "M_FAST_99" directly to hdsvc without ANY K_ROOM_PEEK!
    for (int i = 0; i < 80; ++i) {
        oc_tick();
        if (strcmp(hdsvc_match_id(), "M_FAST_99") == 0 && i >= 20) break;
        usleep(5000);
    }
    CHECK(srv.startedPosts.load() >= 1, "POST /started sent (%d)", srv.startedPosts.load());
    char midBuf[64] = {};
    CHECK(NpNetMatchId(midBuf, int(sizeof midBuf)) == 1 && strcmp(midBuf, "M_FAST_99") == 0,
          "NpNetMatchId returned M_FAST_99 (got '%s')", midBuf);
    CHECK(strcmp(hdsvc_match_id(), "M_FAST_99") == 0,
          "hdsvc adopted matchId M_FAST_99 directly (got '%s')", hdsvc_match_id());
    // Wait another 250 ms pumping oc_tick() and confirm ZERO K_ROOM_PEEK GETs were fired by hdsvc!
    const int getsAtHandoff = srv.roomGetsDuringMatch.load();
    for (int i = 0; i < 50; ++i) { oc_tick(); usleep(5000); }
    // Note: OnlineNet's own signal poll may run on its poll interval (1.7 s / 8 s), so within 650 ms total GETs should be 0!
    CHECK(srv.roomGetsDuringMatch.load() == 0 && getsAtHandoff == 0,
          "ZERO mid-match K_ROOM_PEEK GET requests sent (got %d)", srv.roomGetsDuringMatch.load());

    // M2 check: NextMatch() clears stale matchId immediately and rematch adopts M_FAST_100 cleanly!
    NpNetController()->GetSignal()->NextMatch();
    char clearedBuf[64] = {};
    const int hasImmediate = NpNetMatchId(clearedBuf, int(sizeof clearedBuf));
    CHECK(hasImmediate == 0 || strcmp(clearedBuf, "M_FAST_100") == 0,
          "NextMatch() cleared stale M_FAST_99 (immediate=%d val='%s')", hasImmediate, clearedBuf);
    for (int i = 0; i < 80; ++i) {
        oc_tick();
        if (strcmp(hdsvc_match_id(), "M_FAST_100") == 0) break;
        usleep(5000);
    }
    CHECK(strcmp(hdsvc_match_id(), "M_FAST_100") == 0,
          "rematch adopted new matchId M_FAST_100 (got '%s')", hdsvc_match_id());

    hdsvc_set_match_active(false);
    NpNetLeave();
    hdsvc_shutdown();
    srv.Stop();
    printf("ok   TestMatchIdHandoffSuppressesRoomPeek\n");
}

int main() {
    setvbuf(stdout, nullptr, _IONBF, 0);
    TestRxRing();
    TestPsmKeepaliveAndRttUs();
    TestFastInitialPunchBurst();
    TestDirectUpgradeFromTurn();
    TestDedicatedOnlineIoThread();
    TestMatchIdHandoffSuppressesRoomPeek();
    printf(g_fails ? "vlink_io_test: %d FAILURE(S)\n" : "vlink_io_test: ALL PASSED\n", g_fails);
    return g_fails ? 1 : 0;
}
