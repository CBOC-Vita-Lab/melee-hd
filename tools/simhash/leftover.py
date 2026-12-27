#!/usr/bin/env python3
"""Which block of memory does the simulation read before anyone set it?

leftover.py <exe> <disc> <out dir> <stage> <fighter group> <frames> [byte] [jobs]     (inside the host image)

Runs the same match with every block filled with 00 and with <byte> (default a5). When the simulations differ, it closes in on the first block that makes the
difference and then on the bytes in it, and prints who took the block (tools/simhash/symbolize.py names the addresses).
"""
import os, re, subprocess, sys
from concurrent.futures import ThreadPoolExecutor

exe, disc, out, stage, group, frames = sys.argv[1:7]
byte = sys.argv[7] if len(sys.argv) > 7 else "a5"
jobs = int(sys.argv[8]) if len(sys.argv) > 8 else 5
os.makedirs(out, exist_ok=True)
ITEMS = os.environ.get("SIMHASH_ITEMS", "4")


def run(name, spec):
    h, log = f"{out}/{name}.hash", f"{out}/{name}.log"
    env = dict(os.environ, MELEE_HOST_SIMHASH=h, MELEE_DEBUG_VS_ITEMS=ITEMS, MELEE_HOST_FIGHTER_BASE=group, MELEE_NO_ATTRACT="1", MELEE_TEST_DETERMINISTIC="1",
               MELEE_HOST_HEAP_FILL="00", MELEE_HOST_HEAP_FILL_B=spec, EGL_PLATFORM="surfaceless", LIBGL_ALWAYS_SOFTWARE="1", LP_NUM_THREADS="1")
    with open(log, "w") as f:
        subprocess.run([exe, disc, "--vs", "cpu4", "--stage", stage, "--frames", frames], env=env, stdout=f, stderr=subprocess.STDOUT, timeout=900)
    return [x for x in open(h).read().splitlines() if x.startswith("f")], open(log, errors="replace").read()


def first_diff(a, b):
    return next((i for i in range(min(len(a), len(b))) if a[i] != b[i]), None if len(a) == len(b) else min(len(a), len(b)))


ref, log = run("ref", "00:0:0")
counts = [int(x) for x in re.findall(r"\[leftover\] frame \d+ count (\d+)", log)]
lo, hi = 0, max(counts) + 100000
full, _ = run("all", f"{byte}:{lo}:{hi}")
d = first_diff(ref, full)
if d is None:
    print(f"stage {stage} group {group}: no difference in {len(ref)} frames")
    sys.exit(0)
print(f"stage {stage} group {group}: differs at {ref[d][:60]} | {full[d][:60]}; {hi} blocks", flush=True)
limit = d + 1


def split(a, b):
    n = min(jobs, b - a)
    e = [a + (b - a) * i // n for i in range(n + 1)]
    return [(e[i], e[i + 1]) for i in range(n)]


def narrow(a, b, spec):
    while b - a > 1:
        parts = split(a, b)
        with ThreadPoolExecutor(jobs) as ex:
            res = list(ex.map(lambda p: run(f"p{p[0]}-{p[1]}", spec(*p))[0], parts))
        hits = [(first_diff(ref, r), p) for p, r in zip(parts, res)]
        hits = [(x, p) for x, p in hits if x is not None]
        if not hits:
            print(f"  no single part of {a}..{b} makes the difference", flush=True)
            return a, b
        x, (a, b) = min(hits)
        print(f"  {a}..{b} (first at {ref[min(x, len(ref) - 1)].split()[0]}, {len(hits)} part(s) differ)", flush=True)
    return a, b


a, b = narrow(lo, hi, lambda p, q: f"{byte}:{p}:{q}")
if b - a == 1:
    r, log = run("block", f"{byte}:{a}:{b}")
    print(re.search(r"\[leftover\] block .*", log).group(0))
    size = int(re.search(r"block \d+ of (\d+) bytes", log).group(1))
    print("\n".join(re.findall(r"\[crash\] pc .*", log)))
    o, e = narrow(0, size, lambda p, q: f"{byte}:{a}:{b}:{p}:{q}")
    print(f"bytes {o:#x}..{e:#x} of the block")
for f in os.listdir(out):
    if re.match(r"p\d+-\d+\.", f):
        os.remove(f"{out}/{f}")
