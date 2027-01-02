/* Online play with one key per pair of players: who holds which key, what a member, a kicked member and a recorder can do with theirs, and whose address a frame
 * may carry.  The transport (np_online, np_peer) runs in virtual time over an in-memory network with the memory fake of the service; `http PORT MODE` talks to
 * pair_service_fake.py through the real HTTP signaling instead.  net/tests/run_pair_tests.sh */
#include "vlink/online/np_online.h"
#include "vlink/online/np_signal_http.h"
#include "vlink/online/np_crypto.h"
#include "vlink/np_glue.h"
#include "vlink/vlink.h"
#include <deque>
#include <map>
#include <stdlib.h>
#include <string>
#include <unistd.h>
#include <vector>
using namespace NpNet;

namespace NpNet { struct PeerTestAccess { static const uint8_t* DataKey(const Peer& p) { return p.dataKey_; } static size_t Retired(const Peer& p) { return p.nRetired_; } }; }
bool NpNetStartWith(const OnlineConfig& config, const char* invite, const char* playerName);
extern "C" void NpNetLeave(void);
OnlineNet* NpNetController();

static int fails = 0;
#define CHECK(c) do { if (!(c)) { printf("FAIL line %d: %s\n", __LINE__, #c); fails++; } } while (0)

static uint64_t g_ms = 1000;
static uint64_t Now(void*) { return g_ms; }
struct Dg { Addr from; std::vector<uint8_t> b; };
static std::map<uint32_t, std::deque<Dg>> g_net;             /* by the receiver's ip */
struct Rec { Addr from, to; std::vector<uint8_t> b; };
static std::vector<Rec> g_rec;
struct MemUdp : Udp {
    Addr me; bool open = false;
    /* what a Wi-Fi drop may leave behind: dead = every send and receive fails, deaf = sends go out, nothing comes in. Open() makes a good socket. */
    bool dead = false, deaf = false; int opens = 0; unsigned errs = 0;
    unsigned SendErrors() const override { return errs; }
    explicit MemUdp(uint32_t ip) : me(ip, 24505) {}
    bool Open(uint16_t) override { open = true; dead = deaf = false; ++opens; g_net[me.ip].clear(); return true; }
    void Close() override { open = false; }
    bool IsOpen() const override { return open; }
    int SendTo(const Addr& to, const void* d, size_t n) override { if (dead) { ++errs; return -1; } Dg g; g.from = me; g.b.assign((const uint8_t*)d, (const uint8_t*)d + n); g_net[to.ip].push_back(g); Rec r = {me, to, g.b}; g_rec.push_back(r); return int(n); }
    int RecvFrom(Addr* f, void* b, size_t cap) override { if (dead) return -1; if (deaf) { g_net[me.ip].clear(); return 0; } std::deque<Dg>& q = g_net[me.ip]; if (q.empty()) return 0; Dg g = q.front(); q.pop_front(); size_t n = g.b.size() < cap ? g.b.size() : cap; memcpy(b, g.b.data(), n); *f = g.from; return int(n); }
    uint32_t LocalIp() override { return me.ip; }
    uint16_t LocalPort() override { return me.port; }
};
static uint32_t Ip(int k) { return MakeAddr(192, 0, 2, k, 0).ip; }
static OnlineConfig Cfg(SignalMemoryHub* hub, int ip) {
    OnlineConfig c;
    c.udp = new MemUdp(Ip(ip)); c.signal = CreateMemorySignal(hub); c.env.now = Now; c.stunAddrs[0] = MakeAddr(198, 51, 100, 1, 3478); c.nStunAddrs = 1;
    c.relayEnabled = false; c.topology = TOPOLOGY_MESH; c.forceTryLocal = true; c.statsLogMs = 0; c.signalPollMs = 50;
    return c;
}
static void Run(std::vector<OnlineNet*> n, int ms) { for (int t = 0; t < ms; t += 10) { g_ms += 10; for (OnlineNet* x : n) x->Tick(); } }
static int Linked(OnlineNet& n) { OnlineInfo i; n.GetInfo(&i); return i.connectedCount; }
static bool Frame(OnlineNet& a, OnlineNet& b) { uint8_t f[8] = {1, 2, 3}, o[64]; int s = -1; while (b.RecvFrame(&s, o, sizeof o) > 0) {} a.SendFrame(b.MySlot(), f, 8); g_ms += 10; for (int k = 0; k < 4; k++) if (b.RecvFrame(&s, o, sizeof o) == 8 && s == a.MySlot()) return true; return false; }
/* somebody at address `ip` with key/cookie of his choice says he is member `as` and talks to `victim`: does the victim take a packet of his? */
static bool Intrudes(OnlineNet& victim, int as, int ip, const SigMember& k, std::vector<OnlineNet*> all) {
    MemUdp u(Ip(ip)); u.open = true;
    Env e; e.udp = &u; e.now = Now; e.random = SystemRandom;
    PeerParams p; p.mySlot = uint8_t(as); p.peerSlot = uint8_t(victim.MySlot()); memcpy(p.key, k.key, 32); p.cookie = k.cookie; p.tryLocal = true;
    uint32_t ipv = 0; uint16_t port = 0; victim.LocalEndpoint(&ipv, &port);
    p.cands[p.nCands++] = Candidate(Addr(ipv, port), CAND_PUBLIC);
    Peer x; x.Begin(&e, p);
    bool in = false;
    for (int t = 0; t < 3000; t += 10) {
        Run(all, 10);
        uint8_t b[1300]; Addr f; int n;
        while ((n = u.RecvFrom(&f, b, sizeof b)) > 0) x.OnPacket(f, b, size_t(n));
        x.Tick();
        if (x.Connected()) in = true;
    }
    return in;
}
/* a console that lost its link comes back: until it knocks at the others' doors (its STUN has to run first) */
static void Reopen(OnlineNet& a) { a.OnLinkStart(); OnlineInfo i; for (int t = 0; t < 2000; t++) { Run({&a}, 10); a.GetInfo(&i); if (i.peers[1].state == Peer::PUNCHING) return; } CHECK(!"punching again"); }
static const SigMember& Mem(OnlineNet& n, int slot) { return n.GetSignal()->Room().members[slot]; }

static void TestKeys() {
    SignalMemoryHub* hub = CreateSignalMemoryHub(42);
    OnlineNet a, b, c;
    CHECK(a.Start(Cfg(hub, 1), 0, "A")); Run({&a}, 200);
    OnlineInfo ia; a.GetInfo(&ia); const std::string code = ia.invite;
    CHECK(b.Start(Cfg(hub, 2), code.c_str(), "B")); CHECK(c.Start(Cfg(hub, 3), code.c_str(), "C"));
    std::vector<OnlineNet*> all = {&a, &b, &c};
    Run(all, 12000);
    CHECK(Linked(a) == 2 && Linked(b) == 2 && Linked(c) == 2);
    CHECK(Frame(a, b) && Frame(b, a) && Frame(a, c) && Frame(c, b));
    CHECK(!memcmp(Mem(a, 1).key, Mem(b, 0).key, 32) && !memcmp(Mem(b, 2).key, Mem(c, 1).key, 32));
    CHECK(memcmp(Mem(a, 1).key, Mem(a, 2).key, 32) && memcmp(Mem(a, 1).key, Mem(b, 2).key, 32));
    const SigMember ab = Mem(a, 1), ac = Mem(c, 0), bc = Mem(c, 1);
    /* C is a member and holds its two keys: with neither of them it is B for A. */
    a.OnLinkLost("test"); Run({&b, &c}, 200); Reopen(a);      /* A comes back: the moment in which anybody may be first */
    CHECK(!Intrudes(a, 1, 3 + 60, ac, {&a})); CHECK(!Intrudes(a, 1, 3 + 60, bc, {&a}));
    Run(all, 12000);
    CHECK(Linked(a) == 2);
    CHECK(Frame(a, b) && Frame(b, a) && Frame(c, a));               /* a link that was rebuilt with the same pair key */
    /* C is kicked; its keys open nothing any more, not for its own slot either, and not for the next one who gets that slot */
    const uint32_t vipC = Mem(a, 2).vip;
    SignalMemoryHubEvict(hub, code.c_str(), 2); Run(all, 1000);
    CHECK(!Mem(a, 2).present && Linked(a) == 1 && a.MemberVip(2) == 0);
    CHECK(!Intrudes(a, 2, 3 + 62, ac, {&a, &b}));
    OnlineNet d; CHECK(d.Start(Cfg(hub, 4), code.c_str(), "D")); Run({&a, &b, &d}, 200);
    CHECK(d.MySlot() == 2 && !Intrudes(a, 2, 3 + 62, ac, {&a, &b}));
    Run({&a, &b, &d}, 12000);
    CHECK(Linked(a) == 2 && Frame(a, d) && Frame(d, b) && memcmp(Mem(a, 2).key, ac.key, 32) && Mem(a, 2).keyEpoch != ac.keyEpoch && Mem(a, 2).vip == vipC);   /* same place, same address, another key */
    CHECK(Frame(a, b));                                            /* nobody else noticed */
    a.OnLinkLost("test"); Run({&b}, 200); Reopen(a);
    CHECK(Intrudes(a, 1, 3 + 61, ab, {&a}));                        /* the control: with the key of A and B the same program gets in, so the attack above is a real one */
    for (OnlineNet* x : {&a, &b, &c, &d}) x->Stop();
    DestroySignalMemoryHub(hub);
    /* the place changes hands between two looks at the room: same place, same address, another key. The old link ends at once and its frames are dropped */
    hub = CreateSignalMemoryHub(44);
    { OnlineNet x, y, z, w; CHECK(x.Start(Cfg(hub, 1), 0, "A")); Run({&x}, 200); OnlineInfo ix; x.GetInfo(&ix); const std::string cd = ix.invite;
      CHECK(y.Start(Cfg(hub, 2), cd.c_str(), "B")); CHECK(z.Start(Cfg(hub, 3), cd.c_str(), "C")); Run({&x, &y, &z}, 12000);
      const uint32_t old = x.MemberVip(2); CHECK(old != 0 && Frame(z, x));
      const SigMember was = Mem(x, 2); SignalMemoryHubEvict(hub, cd.c_str(), 2); CHECK(w.Start(Cfg(hub, 4), cd.c_str(), "D")); Run({&w}, 300); Run({&x, &y, &w}, 300);
      CHECK(Mem(x, 2).present && Mem(x, 2).vip == old && memcmp(Mem(x, 2).key, was.key, 32)); CHECK(!Frame(z, x));
      Run({&x, &y, &w}, 12000); CHECK(Linked(x) == 2 && Frame(w, x) && !Frame(z, x));
      for (OnlineNet* p : {&x, &y, &z, &w}) p->Stop(); }
    DestroySignalMemoryHub(hub);
    /* a service without pair keys: a sentence, no link */
    hub = CreateSignalMemoryHub(43); SignalMemoryHubPairKeys(hub, false);
    OnlineNet e, f; e.Start(Cfg(hub, 1), 0, "A"); Run({&e}, 200); OnlineInfo i; e.GetInfo(&i); f.Start(Cfg(hub, 2), i.invite, "B"); Run({&e, &f}, 15000);
    CHECK(e.GetPhase() == OnlineNet::FAILED && f.GetPhase() == OnlineNet::FAILED); e.GetInfo(&i); CHECK(strstr(i.error, "did not send the key") != 0);
    e.Stop(); f.Stop(); DestroySignalMemoryHub(hub);
}

/* A Wi-Fi drop the match waited out (OnNetworkBack): a socket that survived is left alone, a dead or deaf one is opened again, and the other console
 * (which does nothing of the kind: any older version) keeps its link, its keys and its view of us. */
static void TestWifiBack() {
    SignalMemoryHub* hub = CreateSignalMemoryHub(45);
    OnlineNet a, b;
    OnlineConfig ca = Cfg(hub, 1); MemUdp* ua = (MemUdp*)ca.udp; OnlineConfig cb = Cfg(hub, 2); MemUdp* ub = (MemUdp*)cb.udp;
    CHECK(a.Start(ca, 0, "A")); Run({&a}, 200);
    OnlineInfo i; a.GetInfo(&i);
    CHECK(b.Start(cb, i.invite, "B")); Run({&a, &b}, 12000);
    CHECK(Linked(a) == 1 && Frame(a, b) && Frame(b, a));
    const int opens = ua->opens, bopens = ub->opens;
    uint8_t key[32]; memcpy(key, PeerTestAccess::DataKey(a.PeerAt(1)), 32);
    for (int kind = 0; kind < 3; kind++) {                       /* 0 fine, 1 dead, 2 deaf */
        const int before = ua->opens;
        for (int t = 0; t < 10000; t += 10) { g_net.clear(); Run({&a, &b}, 10); }   /* ten seconds of nothing */
        ua->dead = kind == 1; ua->deaf = kind == 2;
        a.OnNetworkBack();
        Run({&a, &b}, 5000);
        CHECK(ua->opens == before + (kind ? 1 : 0));
        CHECK(Frame(a, b) && Frame(b, a) && Linked(a) == 1 && Linked(b) == 1);
        CHECK(!memcmp(key, PeerTestAccess::DataKey(a.PeerAt(1)), 32) && ub->opens == bopens);
    }
    CHECK(ua->opens == opens + 2);
    a.Stop(); b.Stop(); DestroySignalMemoryHub(hub);
}

/* replay: the same pair, the same key, one side starting over again and again: no data key ever comes back, so nothing recorded is accepted again */
static void TestReplay() {
    MemUdp ua(Ip(1)), ub(Ip(2)); ua.open = ub.open = true;
    Env ea, eb; ea.udp = &ua; eb.udp = &ub; ea.now = eb.now = Now; ea.random = eb.random = SystemRandom;
    PeerParams pa, pb; pa.mySlot = 0; pa.peerSlot = 1; pb.mySlot = 1; pb.peerSlot = 0; memset(pa.key, 7, 32); memcpy(pb.key, pa.key, 32); pa.tryLocal = pb.tryLocal = true;
    pa.cands[pa.nCands++] = Candidate(ub.me, CAND_PUBLIC); pb.cands[pb.nCands++] = Candidate(ua.me, CAND_PUBLIC);
    Peer a, b; a.Begin(&ea, pa);
    uint8_t buf[1300]; Addr f; int n;
    auto run = [&](int ms) { for (int t = 0; t < ms; t += 10) { g_ms += 10; while ((n = ua.RecvFrom(&f, buf, sizeof buf)) > 0) a.OnPacket(f, buf, size_t(n)); while ((n = ub.RecvFrom(&f, buf, sizeof buf)) > 0) b.OnPacket(f, buf, size_t(n)); a.Tick(); b.Tick(); } };
    g_rec.clear();
    std::vector<std::vector<Rec>> tapes;
    std::map<std::string, int> keys;
    for (int k = 0; k < 14; k++) {      /* B starts over (its console lost the link), A stays */
        b = Peer(); b.Begin(&eb, pb); run(4000);
        CHECK(a.Connected() && b.Connected());
        b.SendFrame("SECRET", 6); run(20);
        CHECK(a.PopFrame(buf, sizeof buf) == 6);
        CHECK(++keys[std::string((const char*)PeerTestAccess::DataKey(a), 32)] == 1);
        tapes.push_back(g_rec); g_rec.clear();
        CHECK(PeerTestAccess::Retired(a) <= 8);
    }
    /* every recording, played to A from B's address: while they talk, and after B went silent */
    for (int pass = 0; pass < 2; pass++) {
        for (auto& t : tapes) for (int rep = 0; rep < 2; rep++) for (Rec& r : t) if (r.from.ip == ub.me.ip) { a.OnPacket(r.from, r.b.data(), r.b.size()); }
        CHECK(a.PopFrame(buf, sizeof buf) == 0);
        g_ms += 30000; a.Tick();
    }
}

/* the virtual address inside a frame */
struct FakeMed { std::deque<std::pair<VLink::PeerAddr, std::vector<uint8_t>>> in; } g_med;
static uint32_t MVip(void*) { return 0x0A000001u; }
static int MSend(void*, const VLink::PeerAddr*, bool, const void*, size_t n) { return int(n); }
static int MRecv(void*, VLink::PeerAddr* f, void* b, size_t cap) { if (g_med.in.empty()) return 0; auto p = g_med.in.front(); g_med.in.pop_front(); *f = p.first; size_t n = p.second.size() < cap ? p.second.size() : cap; memcpy(b, p.second.data(), n); return int(n); }
static void MClose(void*) {}
static uint32_t Strict(void*, const VLink::PeerAddr* f, uint32_t claimed) { const uint32_t v = 0x0A000000u + f->bytes[0]; return v == claimed ? v : 0; }
static uint32_t BySource(void*, const VLink::PeerAddr* f, uint32_t) { return 0x0A000000u + f->bytes[0]; }
static std::vector<uint8_t> VFrame(uint32_t src, uint32_t dst, uint32_t fp, char what) {
    std::vector<uint8_t> v = {'M', 'L', 'H', 'K', 1, 0, 0, 1}; for (uint32_t x : {fp, src, dst}) for (int s = 24; s >= 0; s -= 8) v.push_back(uint8_t(x >> s));
    v.push_back(0x5F); v.push_back(0xB9); v.push_back(0x5F); v.push_back(0xB9); v.push_back(uint8_t(what)); return v;
}
static int Got(VLink::Link& l, int s, uint32_t* vip) { char b[8]; uint16_t p; int n = l.RecvFrom(s, b, sizeof b, vip, &p); return n == 1 ? b[0] : -1; }
static void TestVip() {
    const VLink::Backend be[2] = {{"strict", 0, MVip, MSend, MRecv, MClose, 0, Strict}, {"source", 0, MVip, MSend, MRecv, MClose, 0, BySource}};
    for (int k = 0; k < 2; k++) {
        VLink::Link l; l.SetBackend(&be[k]); l.SetFingerprint(9); g_med.in.clear(); CHECK(l.Start()); int s = l.OpenSocket(); CHECK(l.Bind(s, 0x5FB9));
        VLink::PeerAddr p2, p3; memset(&p2, 0, sizeof p2); memset(&p3, 0, sizeof p3); p2.bytes[0] = 2; p3.bytes[0] = 3; uint32_t vip = 0;
        /* console 2 speaks as console 3, which nobody has heard yet */
        g_med.in.push_back(std::make_pair(p2, VFrame(0x0A000003u, 0x0A000001u, 9, 'x')));
        const int g = Got(l, s, &vip);
        if (k == 0) CHECK(g == -1 && l.GetStats().droppedForged == 1); else CHECK(g == 'x' && vip == 0x0A000002u);
        g_med.in.push_back(std::make_pair(p3, VFrame(0x0A000003u, 0x0A000001u, 9, 'y')));
        CHECK(Got(l, s, &vip) == 'y' && vip == 0x0A000003u);        /* the real one keeps its address */
        if (k == 1) {   /* behind another router: its own idea of its address is not the one it is seen at; a second console behind the same one stays apart */
            p2.bytes[0] = 7; g_med.in.push_back(std::make_pair(p2, VFrame(0xC0A80005u, 0x0A000001u, 9, 'a'))); CHECK(Got(l, s, &vip) == 'a' && vip == 0x0A000007u);
            p2.bytes[4] = 1; g_med.in.push_back(std::make_pair(p2, VFrame(0xC0A80006u, 0x0A000001u, 9, 'b'))); CHECK(Got(l, s, &vip) == 'b' && vip != 0x0A000007u);
        }
        l.Stop();
    }
    /* the online backend itself: B, with a perfectly good link to A, writes C's address into a frame */
    SignalMemoryHub* hub = CreateSignalMemoryHub(44);
    CHECK(NpNetStartWith(Cfg(hub, 1), 0, "A")); OnlineNet& a = *NpNetController(); Run({&a}, 200); OnlineInfo i; a.GetInfo(&i);
    OnlineNet b, c; b.Start(Cfg(hub, 2), i.invite, "B"); c.Start(Cfg(hub, 3), i.invite, "C"); Run({&a, &b, &c}, 12000); CHECK(Linked(a) == 2);
    VLink::Link& l = VLink::Default(); l.SetFingerprint(9); CHECK(l.Start()); int s = l.OpenSocket(); CHECK(l.Bind(s, 0x5FB9)); uint32_t vip = 0;
    std::vector<uint8_t> f = VFrame(c.MyVip(), a.MyVip(), 9, 'x'); b.SendFrame(0, f.data(), f.size()); g_ms += 10;
    CHECK(Got(l, s, &vip) == -1);
    f = VFrame(b.MyVip(), a.MyVip(), 9, 'b'); b.SendFrame(0, f.data(), f.size()); g_ms += 10; CHECK(Got(l, s, &vip) == 'b' && vip == b.MyVip());
    f = VFrame(c.MyVip(), a.MyVip(), 9, 'c'); c.SendFrame(0, f.data(), f.size()); g_ms += 10; CHECK(Got(l, s, &vip) == 'c' && vip == c.MyVip());
    l.Stop(); b.Stop(); c.Stop(); NpNetLeave(); DestroySignalMemoryHub(hub);
}

static Signal* Http(int port, const char* token) {
    HttpSignalConfig c; snprintf(c.baseUrl, sizeof c.baseUrl, "http://127.0.0.1:%d", port); snprintf(c.token, sizeof c.token, "%s", token); snprintf(c.appVersion, sizeof c.appVersion, "1.0.0"); c.pollMs = 50;
    return CreateHttpSignal(c);
}
static void Wait(std::vector<Signal*> s, int ms) { for (int t = 0; t < ms; t += 5) { for (Signal* x : s) x->Poll(); usleep(5000); } }
static int TestHttp(int port, const std::string& mode) {
    Signal *a = Http(port, "ta"), *b = Http(port, "tb"), *c = Http(port, "tc");
    a->Host("A"); Wait({a}, 400); CHECK(a->GetStatus() == Signal::IN_ROOM);
    b->Join("TESTAB", "B"); Wait({a, b}, 500);
    if (mode == "roomkey") { CHECK(a->GetStatus() == Signal::IN_ROOM && a->Room().members[1].present && !a->Room().members[1].pairKey); }
    else if (mode == "short") { CHECK(a->GetStatus() == Signal::FAILED && b->GetStatus() == Signal::FAILED && strstr(a->Error(), "unusable key")); }
    else {
        c->Join("TESTAB", "C"); Wait({a, b, c}, 600);
        if (mode == "shared") { CHECK(a->GetStatus() == Signal::FAILED && b->GetStatus() == Signal::FAILED && c->GetStatus() == Signal::FAILED); }
        else {
            CHECK(a->GetStatus() == Signal::IN_ROOM && c->GetStatus() == Signal::IN_ROOM);
            const SigMember ab = a->Room().members[1], ac = a->Room().members[2], ba = b->Room().members[0], bc = b->Room().members[2], ca = c->Room().members[0], cb = c->Room().members[1];
            CHECK(ab.pairKey && !memcmp(ab.key, ba.key, 32) && !memcmp(ac.key, ca.key, 32) && !memcmp(bc.key, cb.key, 32) && ab.cookie == ba.cookie && ab.keyEpoch == ba.keyEpoch);
            CHECK(memcmp(ab.key, ac.key, 32) && memcmp(ab.key, bc.key, 32) && memcmp(ac.key, bc.key, 32));
            c->Leave(); Wait({a, b}, 500); CHECK(!a->Room().members[2].present && !memcmp(a->Room().members[1].key, ab.key, 32));
            Signal* c2 = Http(port, "tc"); c2->Join("TESTAB", "C"); Wait({a, b, c2}, 600);
            const SigMember n = a->Room().members[2]; CHECK(n.pairKey && memcmp(n.key, ac.key, 32) && n.keyEpoch != ac.keyEpoch && n.vip == ac.vip && !memcmp(c2->Room().members[0].key, n.key, 32));
            delete c2;
        }
    }
    delete a; delete b; delete c;
    return fails;
}

int main(int argc, char** argv) {
    setvbuf(stdout, NULL, _IONBF, 0);
    if (argc == 4 && !strcmp(argv[1], "http")) { TestHttp(atoi(argv[2]), argv[3]); printf("online_pair_test http %s: %s\n", argv[3], fails ? "FAILED" : "passed"); return fails != 0; }
    TestVip(); TestReplay(); TestKeys(); TestWifiBack();
    printf(fails ? "online_pair_test: %d FAILED\n" : "online_pair_test: all passed\n", fails);
    return fails != 0;
}
