#!/usr/bin/env bash
# history.sh <exe> <disc> <new out dir> [jobs]   (inside the host image)
# Does a match depend on what was played before it? Plays the same seeded matches on all 29 stages forwards and backwards, with other leftovers in memory each
# time, and compares each stage's two matches frame by frame: two consoles that meet online have different matches behind them.
set -u
EXE=$1; ISO=$2; O=$3; J=${4:-5}; mkdir "$O" || exit 1
F=2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,18,19,20,22,23,24,25,27,28,29,30,31,32
R=$(echo $F | tr , '\n' | tac | paste -sd,)
export EGL_PLATFORM=surfaceless LIBGL_ALWAYS_SOFTWARE=1 LP_NUM_THREADS=1 MELEE_NO_ATTRACT=1 MELEE_TEST_DETERMINISTIC=1 MELEE_BOOT_SCENE=vs MELEE_DEBUG_VS=cpu4 MELEE_AB0=- \
  MELEE_DEBUG_VS_ITEMS=${SIMHASH_ITEMS:-4} MELEE_DEBUG_VS_TIME=${SECONDS_A_MATCH:-25} MELEE_DEBUG_VS_LOOP=29
for b in ${BASES:-0 5 11 16 21}; do for d in f r; do
  while [ "$(jobs -rp | wc -l)" -ge "$J" ]; do wait -n; done
  [ $d = f ] && { S=$F; B=00; } || { S=$R; B=a5; }
  ( MELEE_AB_STAGES=$S MELEE_HOST_HEAP_FILL=$B MELEE_HOST_FIGHTER_BASE=$b MELEE_DEBUG_VS_FIGHTER_BASE=$b MELEE_HOST_SIMHASH=$O/b$b-$d.hash timeout 3000 "$EXE" "$ISO" --vs cpu4 --frames 90000 > $O/b$b-$d.log 2>&1; echo "b$b-$d rc=$?" ) &
done; done; wait
python3 - "$O" <<'P'
import glob, re, sys
o = sys.argv[1]; same = bad = 0
def matches(p):
    st = [int(x) for x in re.findall(r"\[AB\] match \d+/\d+ arm \d+ stage (\d+)", open(p + '.log', errors='replace').read())]
    L = [l.partition(' ')[2].strip() for l in open(p + '.hash') if l[0] == 'f']
    n = len(L) // max(1, len(st))      # timed matches: all of one length, one straight after the other
    return st, [L[i * n:(i + 1) * n] for i in range(len(st))]
def first_diff(x, y):                  # the first frames of a match still belong to its loading
    best = -1
    for sh in range(-3, 4):
        u, v = x[max(0, sh) + 10:], y[max(0, -sh) + 10:]
        d = next((i for i in range(min(len(u), len(v))) if u[i] != v[i]), None)
        if d is None: return None
        best = max(best, d)
    return best if best < len(x) - 140 else None
for p in sorted(glob.glob(o + '/b*-f.hash')):
    p = p[:-7]; (sa, a), (sb, b) = matches(p + '-f'), matches(p + '-r')
    print(p.split('/')[-1], len(sa), len(a), 'matches forwards,', len(sb), len(b), 'backwards')
    B = dict(zip(sb, b))
    for s, x in zip(sa, a):
        y = B.get(s)
        if y is None: continue
        d = first_diff(x, y)
        if d is None and x and len(x) == len(y): same += 1
        else: bad += 1; print(f"  stage {s}: differs at frame {d} of {len(x)}/{len(y)}: {x[d][:110] if d is not None else ''} | {y[d][:110] if d is not None else ''}")
print('matches with another past: same', same, 'different', bad)
P
