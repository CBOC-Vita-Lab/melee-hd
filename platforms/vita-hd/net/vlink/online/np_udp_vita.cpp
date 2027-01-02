// Vita UDP socket of the online transport (sceNet), and DNS. Same network bring-up as the Wi-Fi LAN backend (vlink_vita.cpp WifiOpen: the
// net module, sceNetInit with a pool, sceNetCtl, a connected check), then one non-blocking datagram socket bound to the VLink port.
// Every call checks its result (the order and checks follow vitaQuake's net_udp_psp2.c); the Wi-Fi watch in vlink_vita.cpp (np_vita_lan_frame)
// closes the link through OnlineNet::OnLinkLost when the access point or the address changes.
#if defined(NP_TARGET_VITA)

#include "np_net.h"
#include "../vlink_rx_ring.h"
#include "../vlink_vita_radio.h"

#include <psp2/kernel/cpu.h>
#include <psp2/kernel/error.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/sysmodule.h>

#include <atomic>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace NpNet {
namespace {

struct NetState {
    bool moduleLoaded, netOwned, netReady, netctlOwned;
    void* pool;
    uint32_t ip;   // our address when the socket was opened
    NetState() : moduleLoaded(false), netOwned(false), netReady(false), netctlOwned(false), pool(0), ip(0) {}
} g_state;

uint32_t ParseDotted(const char* text) {
    unsigned p[4];
    if (sscanf(text, "%u.%u.%u.%u", &p[0], &p[1], &p[2], &p[3]) != 4) return 0;
    for (unsigned v : p)
        if (v > 255) return 0;
    return (p[0] << 24) | (p[1] << 16) | (p[2] << 8) | p[3];
}

// The network stack up (idempotent, shares what the Wi-Fi LAN backend started). The console's own address, or 0 when Wi-Fi is not connected.
// triage-5 bug 11: the game thread (VitaUdp::Open) and the resolver thread (ResolveIpv4) both come here, and the first-time steps (module load, sceNetInit with its
// malloc'd pool, sceNetCtlInit, the g_state flags) were unsynchronised: a double sceNetInit / a leaked pool. One lock around the whole body (a few syscalls, rarely contended).
// Spinlock instead of pthread_mutex_t: NetUp() is called from both the game thread and resolver threads (no pthread_t TLS required).
static volatile int g_netUpLock = 0;
uint32_t NetUpLocked();
uint32_t NetUp() {
    while (__atomic_test_and_set(&g_netUpLock, __ATOMIC_ACQUIRE)) sceKernelDelayThread(50);
    const uint32_t ip = NetUpLocked();
    __atomic_clear(&g_netUpLock, __ATOMIC_RELEASE);
    return ip;
}
uint32_t NetUpLocked() {
    if (sceSysmoduleIsLoaded(SCE_SYSMODULE_NET) != SCE_SYSMODULE_LOADED) {
        const int rc = sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
        if (rc < 0 && sceSysmoduleIsLoaded(SCE_SYSMODULE_NET) != SCE_SYSMODULE_LOADED) { NPN_LOG("net module not loaded (0x%08X)\n", unsigned(rc)); return 0; }   // rev32 F3: re-test: another thread may have loaded it meanwhile
        if (sceSysmoduleIsLoaded(SCE_SYSMODULE_NET) != SCE_SYSMODULE_LOADED) { NPN_LOG("net module not loaded after load\n"); return 0; }
        if (rc >= 0) g_state.moduleLoaded = true;
    }
    if (!g_state.netReady) {
        const int kPool = int(NP_NET_POOL_BYTES);   // C2: 1 MiB (Galaxy: the stack-wide size, vlink_vita_radio.h) (the Wi-Fi LAN backend uses the same when it started the stack first: EBUSY below is then fine)
        void* pool = malloc(kPool);
        if (!pool) return 0;
        SceNetInitParam param;
        memset(&param, 0, sizeof param);
        param.memory = pool;
        param.size = kPool;
        const int rc = sceNetInit(&param);
        NPN_LOG("sceNetInit (online, pool %d KiB): 0x%08X\n", kPool / 1024, unsigned(rc));
        if (rc >= 0) {
            g_state.netOwned = true;
            g_state.netReady = true;
            g_state.pool = pool;
        } else {
            free(pool);
            if (unsigned(rc) != unsigned(SCE_NET_ERROR_EBUSY)) { NPN_LOG("sceNetInit failed 0x%08X\n", unsigned(rc)); return 0; }
            g_state.netReady = true;   // borrowed: someone else (the Wi-Fi LAN backend, ad hoc) started the stack
        }
    }
    // D22-11: a borrowed stack (EBUSY above, netOwned false) can be terminated by its owner (NP_NET_KEEP_STACK=0 radio path). When anything
    // below fails on a borrowed stack, forget it so the next call probes sceNetInit again instead of trusting a stack that may be gone.
    if (!g_state.netctlOwned) {
        const int rc = sceNetCtlInit();
        if (rc >= 0) g_state.netctlOwned = true;
        else if (unsigned(rc) != 0x80412102u) {
            NPN_LOG("sceNetCtlInit failed 0x%08X\n", unsigned(rc));
            if (!g_state.netOwned) g_state.netReady = false;
            return 0;
        }
    }
    int state = 0;
    if (sceNetCtlInetGetState(&state) < 0 || state != SCE_NETCTL_STATE_CONNECTED) {
        NPN_LOG("Wi-Fi is not connected (state %d)\n", state);
        if (!g_state.netOwned) g_state.netReady = false;
        return 0;
    }
    SceNetCtlInfo info;
    memset(&info, 0, sizeof info);
    if (sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_IP_ADDRESS, &info) < 0) return 0;
    info.ip_address[sizeof(info.ip_address) - 1] = 0;
    return ParseDotted(info.ip_address);
}

class VitaUdp : public Udp {
public:
    VitaUdp() : sock_(-1), port_(0), epoll_(-1), rxThread_(-1), rxRun_(false), wantRxThread_(false), rxWorkerActive_(false) {}
    ~VitaUdp() override { Close(); }

    void EnableRxThread(bool on) override { wantRxThread_ = on; }

    bool Open(uint16_t port) override {
        if (sock_ >= 0) return true;
        // C1: infrastructure Wi-Fi and the ad hoc radio cannot run at once; whoever got the radio first keeps it
        NpRadioSnapshot snap;
        memset(&snap, 0, sizeof snap);
        np_vita_radio_snapshot(&snap);
        if (snap.phase != NP_RADIO_DOWN) {
            err_ = "The ad hoc radio is in use. Leave the ad hoc game first, then try again.";
            NPN_LOG("refused: the ad hoc radio is active (phase %d)\n", int(snap.phase));
            return false;
        }
        np_vita_radio_note_leftovers("Online play");
        err_ = "";
        // Open() runs on the game thread, on purpose and briefly: the heavy part of NetUp (loading SCE_SYSMODULE_NET, sceNetInit with its 1 MiB pool,
        // sceNetCtlInit) happens once per run, and only when nothing else did it first (the Wi-Fi LAN backend and the ad hoc code share the stack:
        // IsLoaded / EBUSY make those steps no-ops); every later Open (a second room, a link rebuild) only reads the connection state, a few
        // syscalls. Moving the socket setup to the resolver thread would add a hand-over of a half-open socket for a stall nobody has measured.
        // The time is logged when it is not tiny, so a console log shows whether that assumption holds (if it does not, this is the place to move).
        const uint64_t t0 = SteadyNowMs(0);
        const uint32_t ip = NetUp();
        const uint64_t took = SteadyNowMs(0) - t0;
        if (took >= 20) NPN_LOG("network bring-up on the game thread took %u ms\n", unsigned(took));
        if (!ip) {
            err_ = "Wi-Fi is not connected. Connect to a network and try again.";
            return false;
        }
        g_state.ip = ip;
        sock_ = sceNetSocket("mlh_online", SCE_NET_AF_INET, SCE_NET_SOCK_DGRAM, 0);
        if (sock_ < 0) {
            NPN_LOG("socket failed 0x%08X\n", unsigned(sock_));
            sock_ = -1;
            return false;
        }
        int one = 1;
        if (sceNetSetsockopt(sock_, SCE_NET_SOL_SOCKET, SCE_NET_SO_NBIO, &one, sizeof one) < 0) {
            NPN_LOG("cannot make the socket non-blocking\n");   // (checked in Strikers already)
            Close();
            return false;
        }
        int tos = 0xB8;   // DSCP EF (46 << 2) -> WMM Voice (AC_VO) for low-latency Wi-Fi queueing
        if (const int trc = sceNetSetsockopt(sock_, SCE_NET_IPPROTO_IP, SCE_NET_IP_TOS, &tos, sizeof tos); trc < 0)
            NPN_LOG("IP_TOS 0x%02X refused 0x%08X (ignored)\n", unsigned(tos), unsigned(trc));
        else
            NPN_LOG("IP_TOS 0x%02X set (WMM Voice)\n", unsigned(tos));
        int rcv = 128 * 1024;   // room for bursts of datagrams; fall back to 64 KiB if pool is tight
        if (const int rc = sceNetSetsockopt(sock_, SCE_NET_SOL_SOCKET, SCE_NET_SO_RCVBUF, &rcv, sizeof rcv); rc < 0) {
            NPN_LOG("SO_RCVBUF %d KiB refused 0x%08X: trying 64 KiB\n", rcv / 1024, unsigned(rc));
            rcv = 64 * 1024;
            if (const int rc2 = sceNetSetsockopt(sock_, SCE_NET_SOL_SOCKET, SCE_NET_SO_RCVBUF, &rcv, sizeof rcv); rc2 < 0)
                NPN_LOG("SO_RCVBUF 64 KiB refused 0x%08X: the system default is used\n", unsigned(rc2));
        }
        SceNetSockaddrIn local;
        bool bound = false;
        for (int t = 0; t < kPortTries && !bound; ++t) {   // C3
            memset(&local, 0, sizeof local);
            local.sin_len = sizeof local;
            local.sin_family = SCE_NET_AF_INET;
            local.sin_port = sceNetHtons(uint16_t(port + t));
            local.sin_addr.s_addr = 0;
            const int rc = sceNetBind(sock_, reinterpret_cast<SceNetSockaddr*>(&local), sizeof local);
            if (rc >= 0) {
                bound = true;
                port = uint16_t(port + t);
            } else {
                NPN_LOG("bind to UDP port %u failed (0x%08X)\n", unsigned(port + t), unsigned(rc));
            }
        }
        // Galaxy (mp73): the console refuses a bind to a chosen port with 0x8041010D (EACCES) while a bind to port 0 may work (the Same Wi-Fi socket
        // was refused on all of 41200..41107). Next: SO_REUSEADDR on the chosen ports, then port 0 and let the system choose: the room's address
        // carries the port actually bound (LocalPort), the router mapping and STUN use it too. Every result is logged.
        if (!bound) {
            int reuse = 1;
            const int rrc = sceNetSetsockopt(sock_, SCE_NET_SOL_SOCKET, SCE_NET_SO_REUSEADDR, &reuse, sizeof reuse);
            NPN_LOG("bind fallback: SO_REUSEADDR 0x%08X\n", unsigned(rrc));
            for (int t = 0; t < kPortTries + 1 && !bound; ++t) {
                const uint16_t want = t < kPortTries ? uint16_t(port + t) : uint16_t(0);
                memset(&local, 0, sizeof local);
                local.sin_len = sizeof local;
                local.sin_family = SCE_NET_AF_INET;
                local.sin_port = sceNetHtons(want);
                const int rc = sceNetBind(sock_, reinterpret_cast<SceNetSockaddr*>(&local), sizeof local);
                if (rc < 0) {
                    NPN_LOG("bind fallback: port %u (SO_REUSEADDR) failed 0x%08X\n", unsigned(want), unsigned(rc));
                    continue;
                }
                bound = true;
                port = want;
                if (!want) {
                    SceNetSockaddrIn got;
                    memset(&got, 0, sizeof got);
                    unsigned int len = sizeof got;
                    const int grc = sceNetGetsockname(sock_, reinterpret_cast<SceNetSockaddr*>(&got), &len);
                    port = grc >= 0 ? __builtin_bswap16(got.sin_port) : uint16_t(0);
                    NPN_LOG("bind fallback: the system chose UDP port %u (getsockname 0x%08X)\n", unsigned(port), unsigned(grc));
                    if (!port) { bound = false; break; }
                } else {
                    NPN_LOG("bind fallback: UDP port %u bound with SO_REUSEADDR\n", unsigned(port));
                }
            }
        }
        if (!bound) {
            err_ = "The network port is busy. Restart the game and try again.";
            Close();
            return false;
        }
        port_ = port;
        NPN_LOG("UDP socket bound to port %u\n", unsigned(port));   // mp74: the log never showed which port a successful online bind got
        if (wantRxThread_) StartRxWorker();
        return true;
    }
    void Close() override {
        StopRxWorker();
        if (sock_ >= 0) sceNetSocketClose(sock_);
        sock_ = -1;
    }
    bool IsOpen() const override { return sock_ >= 0; }

    int SendTo(const Addr& to, const void* data, size_t len) override {
        if (sock_ < 0) return -1;
        SceNetSockaddrIn sa;
        memset(&sa, 0, sizeof sa);
        sa.sin_len = sizeof sa;
        sa.sin_family = SCE_NET_AF_INET;
        sa.sin_port = sceNetHtons(to.port);
        sa.sin_addr.s_addr = __builtin_bswap32(to.ip);
        const int n = sceNetSendto(sock_, data, unsigned(len), 0, reinterpret_cast<SceNetSockaddr*>(&sa), sizeof sa);
        if (n >= 0) return n;
        if (unsigned(n) != unsigned(SCE_NET_ERROR_EAGAIN) && unsigned(n) != unsigned(SCE_NET_ERROR_ENOBUFS)) ++sendErrors_;
        // a full send buffer or a transient route error is a lost datagram, not a dead socket
        return (unsigned(n) == unsigned(SCE_NET_ERROR_EAGAIN) || unsigned(n) == unsigned(SCE_NET_ERROR_ENOBUFS) || unsigned(n) == unsigned(SCE_NET_ERROR_EHOSTUNREACH) ||
                unsigned(n) == unsigned(SCE_NET_ERROR_ENETUNREACH))
                   ? 0
                   : -1;
    }

    int RecvFrom(Addr* from, void* buffer, size_t capacity) override {
        return RecvFromTimed(from, buffer, capacity, nullptr);
    }

    int RecvFromTimed(Addr* from, void* buffer, size_t capacity, uint64_t* arrivalUs) override {
        if (arrivalUs) *arrivalUs = 0;
        if (sock_ < 0) return -1;
        if (rxWorkerActive_) {
            uint32_t ip = 0;
            uint16_t port = 0;
            const int n = rxRing_.Pop(&ip, &port, buffer, capacity, arrivalUs);
            if (n <= 0) return 0;
            from->ip = ip;
            from->port = port;
            return n;
        }
        for (int tries = 0; tries < 16; ++tries) {
            SceNetSockaddrIn src;
            memset(&src, 0, sizeof src);
            unsigned int srcLen = sizeof src;
            const int n = sceNetRecvfrom(sock_, buffer, unsigned(capacity), SCE_NET_MSG_DONTWAIT, reinterpret_cast<SceNetSockaddr*>(&src), &srcLen);
            if (n < 0) return (unsigned(n) == unsigned(SCE_NET_ERROR_EAGAIN) || unsigned(n) == 0x80410104u) ? 0 : -1;
            if (n == 0) continue;
            if (arrivalUs) *arrivalUs = sceKernelGetProcessTimeWide();
            from->ip = __builtin_bswap32(src.sin_addr.s_addr);
            from->port = __builtin_bswap16(src.sin_port);
            return n;
        }
        return 0;
    }

    unsigned SendErrors() const override { return sendErrors_; }
    const char* Error() const override { return err_; }
    uint32_t LocalIp() override { return g_state.ip; }
    uint32_t GatewayIp() override {
        SceNetCtlInfo info;
        memset(&info, 0, sizeof info);
        if (sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_DEFAULT_ROUTE, &info) < 0) return 0;
        info.default_route[sizeof(info.default_route) - 1] = 0;
        return ParseDotted(info.default_route);
    }
    uint16_t LocalPort() override { return port_; }

private:
    static int RxWorkerEntry(SceSize args, void* argp) {
        VitaUdp* self = nullptr;
        if (args >= sizeof self && argp) memcpy(&self, argp, sizeof self);
        if (self) self->RxWorkerLoop();
        return 0;
    }

    void RxWorkerLoop() {
        uint8_t scratch[VLinkIo::RxRing<128, 1500>::MaxBytes];
        bool epollBroken = false;
        while (rxRun_.load(std::memory_order_acquire)) {
            if (epoll_ >= 0 && !epollBroken) {
                SceNetEpollEvent ev;
                memset(&ev, 0, sizeof ev);
                const int rc = sceNetEpollWait(epoll_, &ev, 1, 2000);   // 2 ms timeout (microseconds)
                if (!rxRun_.load(std::memory_order_acquire)) break;
                if (rc == 0) continue;
                if (rc < 0) {
                    if (unsigned(rc) == unsigned(SCE_NET_ERROR_EBADF)) epollBroken = true;
                    sceKernelDelayThread(1000);   // never hot-spin Core 2 on epoll error
                    continue;
                }
            }
            bool gotAny = false;
            for (int burst = 0; burst < 64 && rxRun_.load(std::memory_order_acquire); ++burst) {
                SceNetSockaddrIn src;
                memset(&src, 0, sizeof src);
                unsigned int srcLen = sizeof src;
                const int n = sceNetRecvfrom(sock_, scratch, unsigned(sizeof scratch), SCE_NET_MSG_DONTWAIT,
                                             reinterpret_cast<SceNetSockaddr*>(&src), &srcLen);
                if (n < 0) {
                    const unsigned u = unsigned(n);
                    if (u == unsigned(SCE_NET_ERROR_EAGAIN) || u == 0x80410104u) break;
                    // Avoid spinning on a transient/closed socket error
                    sceKernelDelayThread(1000);
                    break;
                }
                if (n == 0) continue;
                gotAny = true;
                const uint64_t arrivalUs = sceKernelGetProcessTimeWide();
                const uint32_t ip = __builtin_bswap32(src.sin_addr.s_addr);
                const uint16_t port = __builtin_bswap16(src.sin_port);
                rxRing_.Push(ip, port, scratch, size_t(n), arrivalUs);
            }
            if ((epoll_ < 0 || epollBroken) && !gotAny) sceKernelDelayThread(1000);   // 1 ms non-blocking poll slice fallback
        }
    }

    void StartRxWorker() {
        if (rxWorkerActive_ || sock_ < 0) return;
        if (!rxRing_.Alloc()) {
            NPN_LOG("online RX ring allocation failed: falling back to direct recv\n");
            return;
        }
        epoll_ = sceNetEpollCreate("mlh_onl_ep", 0);
        if (epoll_ >= 0) {
            SceNetEpollEvent ev;
            memset(&ev, 0, sizeof ev);
            ev.events = SCE_NET_EPOLLIN;
            ev.data.fd = sock_;
            if (sceNetEpollControl(epoll_, SCE_NET_EPOLL_CTL_ADD, sock_, &ev) < 0) {
                sceNetEpollDestroy(epoll_);
                epoll_ = -1;
            }
        }
        rxThread_ = sceKernelCreateThread("mlh_onl_rx", RxWorkerEntry, 0x90, 32 * 1024, 0, SCE_KERNEL_CPU_MASK_USER_2, nullptr);
        if (rxThread_ < 0) {
            NPN_LOG("online RX thread create failed 0x%08X: falling back to direct recv\n", unsigned(rxThread_));
            rxThread_ = -1;
            if (epoll_ >= 0) { sceNetEpollDestroy(epoll_); epoll_ = -1; }
            rxRing_.Free();
            return;
        }
        rxRun_.store(true, std::memory_order_release);
        VitaUdp* self = this;
        const int rc = sceKernelStartThread(rxThread_, sizeof self, &self);
        if (rc < 0) {
            NPN_LOG("online RX thread start failed 0x%08X: falling back to direct recv\n", unsigned(rc));
            rxRun_.store(false, std::memory_order_release);
            sceKernelDeleteThread(rxThread_);
            rxThread_ = -1;
            if (epoll_ >= 0) { sceNetEpollDestroy(epoll_); epoll_ = -1; }
            rxRing_.Free();
            return;
        }
        rxWorkerActive_ = true;
        NPN_LOG("online UDP RX thread started (core 2, prio 0x90, epoll %s)\n", epoll_ >= 0 ? "on" : "poll-fallback");
    }

    void StopRxWorker() {
        if (rxWorkerActive_) {
            rxRun_.store(false, std::memory_order_release);
            if (epoll_ >= 0) sceNetEpollAbort(epoll_, 0);
            if (sock_ >= 0) sceNetSocketAbort(sock_, 0);
            for (;;) {
                SceUInt slice = 500000;   // wait until thread actually exits before deleting thread / freeing rxRing_
                const int wrc = sceKernelWaitThreadEnd(rxThread_, nullptr, &slice);
                if (wrc >= 0 || uint32_t(wrc) != uint32_t(SCE_KERNEL_ERROR_WAIT_TIMEOUT)) break;
                if (epoll_ >= 0) sceNetEpollAbort(epoll_, 0);
                if (sock_ >= 0) sceNetSocketAbort(sock_, 0);
            }
            sceKernelDeleteThread(rxThread_);
            NPN_LOG("online UDP RX thread stopped (ring peak %u/%u, dropped %u)\n",
                    unsigned(rxRing_.Peak()), unsigned(rxRing_.Capacity), unsigned(rxRing_.Dropped()));
            rxThread_ = -1;
            rxWorkerActive_ = false;
        }
        if (epoll_ >= 0) {
            sceNetEpollDestroy(epoll_);
            epoll_ = -1;
        }
        rxRing_.Free();
    }

    int sock_;
    uint16_t port_;
    const char* err_ = "";
    unsigned sendErrors_ = 0;
    int epoll_;
    SceUID rxThread_;
    std::atomic<bool> rxRun_;
    bool wantRxThread_;
    bool rxWorkerActive_;
    VLinkIo::RxRing<128, 1500> rxRing_;
};

}  // namespace

Udp* CreatePlatformUdp() { return new VitaUdp; }

int ResolveIpv4(const char* host, uint32_t* out, int max) {
    if (!host || !*host || !out || max < 1 || NetUp() == 0) return 0;
    const int rid = sceNetResolverCreate("mlh_dns", 0, 0);
    if (rid < 0) return 0;
    SceNetInAddr addr;
    memset(&addr, 0, sizeof addr);
    const int rc = sceNetResolverStartNtoa(rid, host, &addr, 2 * 1000 * 1000, 3, 0);   // 2 s per try, 3 tries
    sceNetResolverDestroy(rid);
    if (rc < 0) return 0;
    out[0] = __builtin_bswap32(addr.s_addr);
    return out[0] ? 1 : 0;
}

}  // namespace NpNet

// The Wi-Fi watch (vlink_vita.cpp): did the console's address change since the socket was opened?
extern "C" int np_vita_online_ip_changed(void) {
    if (!NpNet::g_state.ip) return 0;
    SceNetCtlInfo info;
    memset(&info, 0, sizeof info);
    if (sceNetCtlInetGetInfo(SCE_NETCTL_INFO_GET_IP_ADDRESS, &info) < 0) return 0;
    info.ip_address[sizeof(info.ip_address) - 1] = 0;
    const uint32_t now = NpNet::ParseDotted(info.ip_address);
    return now != NpNet::g_state.ip ? 1 : 0;
}

#endif  // NP_TARGET_VITA
