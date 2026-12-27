#!/usr/bin/env python3
"""Random pad script for one harness instance (host/src/host_pad.c format). usage: gen_pads.py <seed> <frames> > file"""
import random, sys
seed, frames = int(sys.argv[1]), int(sys.argv[2])
r = random.Random(seed)
f = 0
items = ["A", "B", "X", "Y", "L", "R", "Z", "UP", "DOWN", "LEFT", "RIGHT"]  # no START: a pause would not stop the other players' game
while f < frames:
    n = r.randint(3, 10)
    it = []
    if r.random() < 0.8:
        it.append("SX=%.2f" % r.uniform(-1, 1)); it.append("SY=%.2f" % r.uniform(-1, 1))
    if r.random() < 0.15:
        it.append("CX=%.2f" % r.uniform(-1, 1)); it.append("CY=%.2f" % r.uniform(-1, 1))
    for b in r.sample(items[:7], r.choice([0, 0, 1, 1, 2])):
        it.append(b)
    if it:
        print("%d-%d:%s" % (f, f + n - 1, "|".join(it)))
    f += n + r.randint(0, 6)
