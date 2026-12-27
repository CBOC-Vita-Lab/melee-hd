#!/usr/bin/env python3
"""symbolize.py <binary> <log>: map "[crash] pc 0x..." lines (host/src/host_state.c) to function+offset via `nm -n`
(non-PIE host build: addresses are absolute)."""
import bisect, re, subprocess, sys
syms = []
for line in subprocess.run(['nm', '-n', '-C', sys.argv[1]], capture_output=True, text=True).stdout.splitlines():
    p = line.split(None, 2)
    if len(p) == 3 and p[1] in 'tTwW':
        syms.append((int(p[0], 16), p[2]))
addrs = [a for a, _ in syms]
for line in open(sys.argv[2], errors='replace'):
    m = re.search(r'\[crash\] pc (0x[0-9a-f]+)', line)
    if not m:
        continue
    a = int(m.group(1), 16)
    i = bisect.bisect_right(addrs, a) - 1
    print('%s  %s+0x%x' % (m.group(1), syms[i][1] if i >= 0 else '?', a - syms[i][0] if i >= 0 else 0))
