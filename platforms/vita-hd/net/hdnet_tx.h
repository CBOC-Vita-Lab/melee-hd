/* hdnet transport interface: unreliable datagrams between peers addressed by (ip, port) in host byte order.
 * ip is a real IPv4 address on the UDP transport and the VLink virtual IP on the VLink transport. Polled, never blocks. */
#ifndef HDNET_TX_H
#define HDNET_TX_H

#include "hdnet.h"

#include <stdint.h>
#include <stddef.h>
#include <stdio.h>

struct HdTx {
    virtual ~HdTx() {}
    virtual bool open(uint16_t port) = 0;
    virtual void close() = 0;
    /* bytes sent or <0; a full buffer counts as sent (UDP) */
    virtual int send(const HdnetAddr& to, const void* data, size_t len) = 0;
    virtual int broadcast(const void* data, size_t len) = 0;
    /* one datagram: its length, 0 when nothing is waiting, <0 when the socket is broken */
    virtual int recv(HdnetAddr* from, void* buf, size_t cap) = 0;
    /* releases delayed (simulated) datagrams; called every pump */
    virtual void service() {}
    virtual uint16_t local_port() const = 0;
    virtual const char* name() const = 0;
    /* how the path to a peer runs, for the UI badge: 0 unknown, 1 LAN/direct, 2 internet P2P, 3 relay, 4 ad hoc */
    virtual int path_kind(const HdnetAddr&) const { return 0; }
    /* the engine's build+ruleset fingerprint, for transports that filter by it (VLink) */
    virtual void set_fingerprint(uint32_t) {}
    /* true when every datagram is already authenticated and encrypted by the path itself (the internet path, np_peer, keyed per pair by the service) */
    virtual bool authenticated() const { return false; }
    /* true for the hdnet_auth.cpp wrapper (no RTTI on the Vita build) */
    virtual bool is_auth_wrapper() const { return false; }
    /* hdnet_auth.cpp: that console could not open what we sent, so its room code is another one */
    virtual bool refused(const HdnetAddr&) { return false; }
    /* hdnet_auth.cpp: the public key a console has proven to hold (the same until it reopens the link); false when there is none */
    virtual bool peer_key(const HdnetAddr&, uint8_t[32]) { return false; }
};

extern "C" uint64_t hdnet_now_us(void);
extern "C" void hdnet_sleep_us(unsigned us);
HdTx* hdnet_tx_udp_create(void);
/* VLink builds only (hdnet_tx_vlink.cpp); null elsewhere. */
HdTx* hdnet_tx_vlink_create(void);
/* hdnet_auth.cpp: wraps a transport so every datagram is authenticated and encrypted (X25519 + XChaCha20-Poly1305). Takes ownership. */
HdTx* hdnet_tx_auth_wrap(HdTx* inner);
/* hdnet_auth.cpp test hooks (host tests; not in release builds) */
bool hdnet_auth_test_peek(HdTx* t, const HdnetAddr* a, uint8_t key[32], uint64_t* tx_ctr, uint32_t* gen);
void hdnet_auth_test_forget(HdTx* t, const HdnetAddr* a);
void hdnet_auth_test_set_idle_ms(int rekey_ms, int evict_ms);

#endif
