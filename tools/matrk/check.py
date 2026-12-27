#!/usr/bin/env python3
"""tools/matrk/check.py <audit.sh's ALL file>: every function that writes a tracked material field must call HSD_MatTouch / HSD_MatSet
(sysdolphin/baselib/matrk.h), or say why not in a comment "HSD_MATRK-OK: <reason>" inside the function. Exit code 1 lists the ones that do not."""
import re, sys

sites = {}
for line in open(sys.argv[1]):
    m = re.match(r"([^:]+):(\d+):\d+: (.*)", line)
    if m:
        sites.setdefault(m.group(1), []).append((int(m.group(2)), m.group(3)))
bad = excused = ok = 0
for path, where in sorted(sites.items()):
    src = open(path, encoding="utf-8", errors="replace").read().split("\n")
    for no, text in sorted(set(where)):
        lo = no - 1
        while lo > 0 and not src[lo].startswith("}"):
            lo -= 1
        hi = no - 1
        while hi < len(src) - 1 and not src[hi].startswith("}"):
            hi += 1
        body = "\n".join(src[lo + 1 : hi + 1])
        if re.search(r"\bHSD_Mat(Touch|Set)\w*\(", body):
            ok += 1
        elif "HSD_MATRK-OK:" in body:
            excused += 1
        else:
            bad += 1
            print("%s:%d: writes a tracked material field without HSD_MatTouch: %s" % (path, no, text))
print("matrk check: %d sites with a touch, %d excused, %d without" % (ok, excused, bad))
sys.exit(1 if bad else 0)
