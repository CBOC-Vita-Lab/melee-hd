#!/usr/bin/env python3
"""A minimal STUN binding responder for the host harness (instances of one container share 127.0.0.1): answers every binding request with the
sender's own address as XOR-MAPPED-ADDRESS. usage: stun_responder.py [port] [bind-ip]  (default 3478, 127.0.0.1). The service refuses loopback endpoints, so the harness binds the container's own address."""
import socket, struct, sys
port = int(sys.argv[1]) if len(sys.argv) > 1 else 3478
s = socket.socket(socket.AF_INET, socket.SOCK_DGRAM)
s.bind((sys.argv[2] if len(sys.argv) > 2 else "127.0.0.1", port))
MAGIC = 0x2112A442
while True:
    d, a = s.recvfrom(2048)
    if len(d) < 20 or struct.unpack(">I", d[4:8])[0] != MAGIC or struct.unpack(">H", d[0:2])[0] != 0x0001:
        continue
    ip = struct.unpack(">I", socket.inet_aton(a[0]))[0] ^ MAGIC
    val = struct.pack(">BBHI", 0, 1, a[1] ^ (MAGIC >> 16), ip)
    attr = struct.pack(">HH", 0x0020, 8) + val
    s.sendto(struct.pack(">HHI", 0x0101, len(attr), MAGIC) + d[8:20] + attr, a)
