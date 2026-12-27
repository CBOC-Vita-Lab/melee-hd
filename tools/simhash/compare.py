#!/usr/bin/env python3
"""Summarise a run_matrix.sh output dir: per combo, each config vs 'ref' -> EXACT or first divergent frame."""
import glob, os, re, sys, collections
out = sys.argv[1]
runs = collections.defaultdict(dict)
stats = {}
for p in glob.glob(os.path.join(out, '*.hash')):
    tag = os.path.basename(p)[:-5]
    combo, cfg = tag.rsplit('-', 1)
    lines = open(p).read().splitlines()
    runs[combo][cfg] = [l for l in lines if l.startswith('f')]
    for l in lines:
        if l.startswith('core3'):
            stats[tag] = l
cfgs = sorted({c for v in runs.values() for c in v if c != 'ref'})
summary = collections.Counter()
rows = []
for combo in sorted(runs):
    r = runs[combo].get('ref')
    row = [combo, str(len(r)) if r is not None else 'missing']
    for c in cfgs:
        x = runs[combo].get(c)
        if r is None or x is None:
            row.append('missing'); summary[(c, 'missing')] += 1; continue
        if not r:
            row.append('no-fight'); summary[(c, 'nofight')] += 1; continue
        n = min(len(r), len(x))
        d = next((i for i in range(n) if r[i] != x[i]), None)
        if d is None and len(r) == len(x):
            row.append('EXACT'); summary[(c, 'exact')] += 1
        elif d is None:
            row.append('len %d/%d' % (len(x), len(r))); summary[(c, 'len')] += 1
        else:
            row.append('DIFF@' + r[d].split()[0]); summary[(c, 'diff')] += 1
    rows.append(row)
print('combo'.ljust(22), 'frames'.rjust(6), *[c.ljust(12) for c in cfgs])
for row in rows:
    print(row[0].ljust(22), row[1].rjust(6), *[v.ljust(12) for v in row[2:]])
print()
for c in cfgs:
    print('%-6s exact=%d diff=%d len=%d missing=%d nofight=%d' % (c, summary[(c, 'exact')], summary[(c, 'diff')], summary[(c, 'len')],
                                                                  summary[(c, 'missing')], summary[(c, 'nofight')]))
me = max((int(re.search(r'max_events=(\d+)', v).group(1)) for v in stats.values()), default=0)
mv = max((int(re.search(r'max_vec_free=(\d+)', v).group(1)) for v in stats.values()), default=0)
sp = sum(int(re.search(r'spills=(\d+)', v).group(1)) for v in stats.values())
dr = sum(int(re.search(r'drops=(\d+)', v).group(1)) for v in stats.values())
print('core3 queues over all runs: max events/fighter/batch=%d max vec_free=%d spills=%d drops=%d' % (me, mv, sp, dr))
# mean game tick per config (host x64, null GX: game logic + GX SDK + vgx front end; relative numbers only, runs share CPUs)
ticks = collections.defaultdict(list)
for p in glob.glob(os.path.join(out, '*.log')):
    tag = os.path.basename(p)[:-4]
    cfg = tag.rsplit('-', 1)[1]
    m = re.search(r'tick mean ([0-9.]+) ms', open(p, errors='replace').read())
    if m:
        ticks[cfg].append(float(m.group(1)))
for c in sorted(ticks):
    v = ticks[c]
    print('tick mean %-6s %.3f ms over %d runs' % (c, sum(v) / len(v), len(v)))
