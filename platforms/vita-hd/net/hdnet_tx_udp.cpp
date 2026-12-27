/* hdnet UDP transport: one non-blocking IPv4 socket, with an optional link simulator (loss, duplication, delay, jitter,
 * reordering) for the host harness: HDNET_SIM="delay=40,jitter=15,loss=3,dup=1,reorder=5,seed=7" (percent / ms).
 * On the Vita the same class runs on the sceNet socket layer (see the #ifdef __vita__ block). */
#include "hdnet_tx.h"
#include "hdnet_internal.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#ifdef __vita__
#include <psp2/net/net.h>
#include <psp2/net/netctl.h>
#include <psp2/sysmodule.h>
#include <psp2/kernel/processmgr.h>
#include <psp2/kernel/threadmgr.h>
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
#endif

uint64_t hdnet_now_us(void) {
#ifdef __vita__
    return sceKernelGetProcessTimeWide();
#else
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000ull + (uint64_t)ts.tv_nsec / 1000u;
#endif
}

void hdnet_sleep_us(unsigned us) {
#ifdef __vita__
    sceKernelDelayThread(us);
#else
    struct timespec ts = {0, (long)us * 1000};
    nanosleep(&ts, NULL);
#endif
}

namespace {

struct Sim {
    bool on = false;
    double delay_ms = 0, jitter_ms = 0, loss = 0, dup = 0, reorder = 0, bunch_ms = 0; /* bunch=100: handed over ten times a second, as Wi-Fi with power saving does */
    uint64_t rng = 0x9e3779b97f4a7c15ull;
    double rnd() { /* xorshift64*, 0..1 */
        rng ^= rng >> 12; rng ^= rng << 25; rng ^= rng >> 27;
        return (double)((rng * 0x2545F4914F6CDD1Dull) >> 11) / 9007199254740992.0;
    }
    void parse(const char* s) {
        on = true;
        char buf[200];
        strncpy(buf, s, sizeof buf - 1);
        buf[sizeof buf - 1] = 0;
        for (char* tok = strtok(buf, ","); tok; tok = strtok(NULL, ",")) {
            char* eq = strchr(tok, '=');
            if (!eq) continue;
            *eq = 0;
            double v = atof(eq + 1);
            if (!strcmp(tok, "delay")) delay_ms = v;
            else if (!strcmp(tok, "jitter")) jitter_ms = v;
            else if (!strcmp(tok, "bunch")) bunch_ms = v;
            else if (!strcmp(tok, "loss")) loss = v / 100.0;
            else if (!strcmp(tok, "dup")) dup = v / 100.0;
            else if (!strcmp(tok, "reorder")) reorder = v / 100.0;
            else if (!strcmp(tok, "seed")) rng = (uint64_t)v * 0x9e3779b97f4a7c15ull + 12345;
        }
    }
};

struct Held {
    uint64_t at;
    HdnetAddr to;
    uint16_t len;
    uint8_t data[1500];
    bool used;
};

class UdpTx : public HdTx {
public:
    UdpTx() : fd_(-1), port_(0), held_(NULL), nheld_(0) {
        const char* s = HDNET_DEVENV("HDNET_SIM");
        if (s && s[0]) {
            sim_.parse(s);
            held_ = (Held*)calloc(512, sizeof(Held)); /* only a simulated link needs the hold queue */
        }
    }
    ~UdpTx() override { close(); free(held_); }

    bool open(uint16_t port) override {
        if (fd_ >= 0) return true;
#ifdef __vita__
        if (!net_up()) return false;
        fd_ = sceNetSocket("hdnet", SCE_NET_AF_INET, SCE_NET_SOCK_DGRAM, 0);
        if (fd_ < 0) return false;
        int one = 1;
        if (sceNetSetsockopt(fd_, SCE_NET_SOL_SOCKET, SCE_NET_SO_NBIO, &one, sizeof one) < 0) {
            sceNetSocketClose(fd_);
            fd_ = -1;
            return false;
        }
        /* Galaxy's finding (vlink/vlink_vita_bind.h): consoles refuse a bind of a CHOSEN port (EACCES) on some networks, port 0 always works, and
         * SO_BROADCAST is set only AFTER the bind. Try the wanted ports first, then let the system pick one. */
        for (int i = 0; i <= 8; i++) {
            SceNetSockaddrIn a;
            memset(&a, 0, sizeof a);
            a.sin_len = sizeof a;
            a.sin_family = SCE_NET_AF_INET;
            uint16_t want = i < 8 ? (uint16_t)(port + i) : 0;
            a.sin_port = sceNetHtons(want);
            if (sceNetBind(fd_, (SceNetSockaddr*)&a, sizeof a) >= 0) {
                port_ = want;
                if (want == 0) {
                    SceNetSockaddrIn got;
                    unsigned int gl = sizeof got;
                    memset(&got, 0, sizeof got);
                    if (sceNetGetsockname(fd_, (SceNetSockaddr*)&got, &gl) >= 0) port_ = sceNetNtohs(got.sin_port);
                }
                sceNetSetsockopt(fd_, SCE_NET_SOL_SOCKET, SCE_NET_SO_BROADCAST, &one, sizeof one);
                return true;
            }
        }
        sceNetSocketClose(fd_);
        fd_ = -1;
        return false;
#else
        fd_ = socket(AF_INET, SOCK_DGRAM, 0);
        if (fd_ < 0) return false;
        int one = 1;
        setsockopt(fd_, SOL_SOCKET, SO_BROADCAST, &one, sizeof one);
        setsockopt(fd_, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
        int big = 1 << 18;
        setsockopt(fd_, SOL_SOCKET, SO_RCVBUF, &big, sizeof big);
        fcntl(fd_, F_SETFL, fcntl(fd_, F_GETFL, 0) | O_NONBLOCK);
        sockaddr_in a;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(INADDR_ANY);
        a.sin_port = htons(port);
        if (bind(fd_, (sockaddr*)&a, sizeof a) < 0) {
            ::close(fd_);
            fd_ = -1;
            return false;
        }
        port_ = port;
        return true;
#endif
    }

    void close() override {
        if (fd_ < 0) return;
#ifdef __vita__
        sceNetSocketClose(fd_);
#else
        ::close(fd_);
#endif
        fd_ = -1;
        nheld_ = 0;
        if (held_) memset(held_, 0, 512 * sizeof(Held));
    }

    int send(const HdnetAddr& to, const void* data, size_t len) override {
        if (fd_ < 0 || len > 1500) return -1;
        if (!sim_.on) return raw_send(to, data, len);
        flush(hdnet_now_us());
        if (sim_.rnd() < sim_.loss) return (int)len;
        int copies = sim_.rnd() < sim_.dup ? 2 : 1;
        for (int c = 0; c < copies; c++) {
            double d = sim_.delay_ms + sim_.rnd() * sim_.jitter_ms;
            if (sim_.rnd() < sim_.reorder) d += 5 + sim_.rnd() * 40;
            uint64_t due = hdnet_now_us() + (uint64_t)(d * 1000.0);
            const uint64_t bunch = (uint64_t)(sim_.bunch_ms * 1000.0);
            if (bunch) due += bunch - due % bunch;
            hold(to, data, len, due);
        }
        flush(hdnet_now_us());
        return (int)len;
    }

    int broadcast(const void* data, size_t len) override {
        HdnetAddr to;
        to.ip = 0xFFFFFFFFu;
        to.port = port_;
        return raw_send(to, data, len); /* beacons bypass the simulator */
    }

    int recv(HdnetAddr* from, void* buf, size_t cap) override {
        if (fd_ < 0) return -1;
        for (int tries = 0; tries < 16; ++tries) {
#ifdef __vita__
            SceNetSockaddrIn a;
            unsigned int al = sizeof a;
            int n = sceNetRecvfrom(fd_, buf, cap, SCE_NET_MSG_DONTWAIT, (SceNetSockaddr*)&a, &al);
            if (n < 0) return 0;
            if (n == 0) continue;
            from->ip = sceNetNtohl(a.sin_addr.s_addr);
            from->port = sceNetNtohs(a.sin_port);
            return n;
#else
            sockaddr_in a;
            socklen_t al = sizeof a;
            ssize_t n = recvfrom(fd_, buf, cap, 0, (sockaddr*)&a, &al);
            if (n < 0) return (errno == EAGAIN || errno == EWOULDBLOCK || errno == EINTR) ? 0 : -1;
            if (n == 0) continue;
            from->ip = ntohl(a.sin_addr.s_addr);
            from->port = ntohs(a.sin_port);
            return (int)n;
#endif
        }
        return 0;
    }

    void service() override {
        if (sim_.on) flush(hdnet_now_us());
    }
    uint16_t local_port() const override { return port_; }
    const char* name() const override { return sim_.on ? "udp+sim" : "udp"; }
    int path_kind(const HdnetAddr&) const override { return 1; }

private:
    int raw_send(const HdnetAddr& to, const void* data, size_t len) {
#ifdef __vita__
        SceNetSockaddrIn a;
        memset(&a, 0, sizeof a);
        a.sin_len = sizeof a;
        a.sin_family = SCE_NET_AF_INET;
        a.sin_addr.s_addr = sceNetHtonl(to.ip);
        a.sin_port = sceNetHtons(to.port);
        return sceNetSendto(fd_, data, len, 0, (SceNetSockaddr*)&a, sizeof a);
#else
        sockaddr_in a;
        memset(&a, 0, sizeof a);
        a.sin_family = AF_INET;
        a.sin_addr.s_addr = htonl(to.ip);
        a.sin_port = htons(to.port);
        return (int)sendto(fd_, data, len, 0, (sockaddr*)&a, sizeof a);
#endif
    }
    void hold(const HdnetAddr& to, const void* data, size_t len, uint64_t at) {
        if (!held_) return;
        for (int i = 0; i < 512; i++) {
            if (!held_[i].used) {
                held_[i].used = true;
                held_[i].at = at;
                held_[i].to = to;
                held_[i].len = (uint16_t)len;
                memcpy(held_[i].data, data, len);
                nheld_++;
                return;
            }
        }
    }
    void flush(uint64_t now) {
        if (!nheld_ || !held_) return;
        /* oldest first so equal delays keep order */
        for (;;) {
            int best = -1;
            for (int i = 0; i < 512; i++)
                if (held_[i].used && held_[i].at <= now && (best < 0 || held_[i].at < held_[best].at)) best = i;
            if (best < 0) break;
            raw_send(held_[best].to, held_[best].data, held_[best].len);
            held_[best].used = false;
            nheld_--;
        }
    }
#ifdef __vita__
    static bool net_up() {
        if (sceSysmoduleIsLoaded(SCE_SYSMODULE_NET) != SCE_SYSMODULE_LOADED) {
            const int lrc = sceSysmoduleLoadModule(SCE_SYSMODULE_NET);
            if (lrc < 0 && sceSysmoduleIsLoaded(SCE_SYSMODULE_NET) != SCE_SYSMODULE_LOADED) return false;
            if (sceSysmoduleIsLoaded(SCE_SYSMODULE_NET) != SCE_SYSMODULE_LOADED) return false;
        }
        static bool net_inited = false, ctl_inited = false;
        if (!net_inited) {
            const int kPool = 2 * 1024 * 1024; /* match NP_NET_POOL_BYTES so online/TLS isn't starved */
            void* pool = malloc(kPool);
            if (!pool) return false;
            SceNetInitParam p;
            memset(&p, 0, sizeof p);
            p.memory = pool;
            p.size = kPool;
            int rc = sceNetInit(&p);
            if (rc < 0) {
                free(pool);
                if ((unsigned)rc != (unsigned)SCE_NET_ERROR_EBUSY) return false;
            }
            net_inited = true;
        }
        if (!ctl_inited) {
            int crc = sceNetCtlInit();
            if (crc < 0 && (unsigned)crc != 0x80412102u) return false;
            ctl_inited = true;
        }
        int st = 0;
        return sceNetCtlInetGetState(&st) >= 0 && st == SCE_NETCTL_STATE_CONNECTED;
    }
#endif
    int fd_;
    uint16_t port_;
    Sim sim_;
    Held* held_;
    int nheld_;
};

} // namespace

HdTx* hdnet_tx_udp_create(void) {
    return new UdpTx();
}

#ifndef __vita__
/* Host tests without VLink. Never on the Vita: there the objects sit in an archive, this definition was enough for the linker, the real one
 * (hdnet_tx_vlink.cpp) stayed out, and no match could open its link ("The network link could not be opened"). tools/check_weak_link.py looks for the like. */
__attribute__((weak)) HdTx* hdnet_tx_vlink_create(void) {
    return NULL;
}
#endif
