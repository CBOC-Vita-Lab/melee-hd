#!/usr/bin/env python3
"""Cross-binary sim-hash compare (L-simperf): every <tag>.hash in BASE vs the same name in NEW -> EXACT or first divergent frame.
usage: xcompare.py BASE_DIR NEW_DIR      (both made by run_matrix.sh with the same combos/configs/frames from two different binaries)
Exit status 0 only if every pair is EXACT and no file is missing."""
import glob, os, sys
base, new = sys.argv[1], sys.argv[2]
ok = bad = miss = 0
rows = []
for p in sorted(glob.glob(os.path.join(base, '*.hash'))):
    name = os.path.basename(p)
    q = os.path.join(new, name)
    a = [l for l in open(p).read().splitlines() if l.startswith('f')]
    if not os.path.exists(q):
        rows.append((name, 'MISSING')); miss += 1; continue
    b = [l for l in open(q).read().splitlines() if l.startswith('f')]
    if not a:
        rows.append((name, 'no-fight in base')); bad += 1; continue
    n = min(len(a), len(b))
    d = next((i for i in range(n) if a[i] != b[i]), None)
    if d is None and len(a) == len(b):
        rows.append((name, 'EXACT %d' % len(a))); ok += 1
    elif d is None:
        rows.append((name, 'LEN %d/%d' % (len(b), len(a)))); bad += 1
    else:
        rows.append((name, 'DIFF@%s base[%s] new[%s]' % (a[d].split()[0], a[d][:120], b[d][:120]))); bad += 1
for r in rows:
    if not r[1].startswith('EXACT') or '-v' in sys.argv:
        print('%-34s %s' % r)
print('xcompare %s vs %s: exact=%d diff/len=%d missing=%d (of %d)' % (base, new, ok, bad, miss, ok + bad + miss))
sys.exit(0 if bad == 0 and miss == 0 and ok > 0 else 1)
