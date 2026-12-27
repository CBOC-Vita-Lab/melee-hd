/* hdnet VLink transport: hdnet datagrams over Galaxy's VLink (a virtual IPv4 network). The backend under VLink::Default() decides how they travel:
 * the internet room (STUN hole punch, TURN relay fallback, np_peer-encrypted), Same Wi-Fi (UDP), or PS Vita ad hoc "Nearby" (PDP). hdnet_hub.cpp
 * brings the backend up (NpLanRadioPoll) before hdnet_init() opens this transport. Addresses are virtual: HdnetAddr.ip is the member's vip. */
#include "hdnet_tx.h"
#include "hdnet_hub.h"
#include "vlink/vlink.h"
#include "vlink/np_glue.h"
#include "vlink/online/np_online.h"

#include <string.h>

namespace {

/* VLink carries Melee HD's shared protocol magic so P_JOIN / P_REJECT version checks always reach hdnet_core.cpp
 * (even over Direct IP where broadcasts are blocked) instead of being silently dropped at the VLink frame layer. */
const uint32_t kVlinkProtoFp = 0x4d4c4844u;

class VlinkTx : public HdTx {
public:
    bool open(uint16_t port) override {
        VLink::Link& L = VLink::Default();
        L.SetFingerprint(kVlinkProtoFp);
        if (L.IsUp() && L.IsLost()) L.Stop();
        if (!L.IsUp() && !L.Start()) return false;
        sock_ = L.OpenSocket();
        if (sock_ <= 0) { L.Stop(); return false; }
        if (!L.Bind(sock_, port)) { L.Close(sock_); sock_ = -1; L.Stop(); return false; }
        port_ = port;
        return true;
    }
    void close() override {
        if (sock_ > 0) VLink::Default().Close(sock_);
        sock_ = -1;
        VLink::Default().Stop();
    }
    void set_fingerprint(uint32_t fp) override { fp_ = fp; VLink::Default().SetFingerprint(kVlinkProtoFp); }
    int send(const HdnetAddr& to, const void* data, size_t len) override {
        if (sock_ <= 0) return -1;
        int r = VLink::Default().SendTo(sock_, to.ip, to.port, data, len);
        return r < 0 ? 0 : r; /* a lost link / a full queue is packet loss for the engine; recv() surfaces dead links immediately */
    }
    int broadcast(const void* data, size_t len) override {
        if (sock_ <= 0) return -1;
        return VLink::Default().SendTo(sock_, VLink::kBroadcastVip, port_, data, len);
    }
    int recv(HdnetAddr* from, void* buf, size_t cap) override {
        if (sock_ <= 0) return -1;
        if (VLink::Default().IsLost()) return -2;
        if (hdnet_hub_mode() == HDNET_LINK_ONLINE && NpNetActive()) {
            int ph = NpNetPhase();
            if (ph == NpNet::OnlineNet::LOST || ph == NpNet::OnlineNet::FAILED) return -2;
        }
        uint32_t vip = 0; uint16_t p = 0;
        int n = VLink::Default().RecvFrom(sock_, buf, cap, &vip, &p);
        if (n < 0) return 0;
        from->ip = vip; from->port = p;
        return n;
    }
    void service() override {
        NpNetFrame();               /* the radio / the online controller (STUN, punching, keep-alives, the room poll) */
        VLink::Default().Pump();
    }
    uint16_t local_port() const override { return port_; }
    const char* name() const override { return "vlink"; }
    bool authenticated() const override { return hdnet_hub_mode() == HDNET_LINK_ONLINE; } /* np_peer encrypts and authenticates with the pair's key */
    int path_kind(const HdnetAddr& a) const override {
        if (hdnet_hub_mode() == HDNET_LINK_ADHOC) return 4;
        if (hdnet_hub_mode() == HDNET_LINK_WIFI) return 1;
        NpNet::OnlineInfo info;
        NpNetGetInfo(&info);
        for (int s = 0; s < NpNet::kMaxSlots; s++) {
            if (info.peers[s].present && info.peers[s].vip == a.ip && info.peers[s].state == NpNet::Peer::CONNECTED)
                return info.peers[s].pathKind == NpNet::CAND_RELAY ? 3 : (info.peers[s].pathKind == NpNet::CAND_LOCAL ? 1 : 2);
        }
        return 0;
    }

private:
    int sock_ = -1;
    uint16_t port_ = 0;
    uint32_t fp_ = 0;
};

} // namespace

HdTx* hdnet_tx_vlink_create(void) { return new VlinkTx(); }
