#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Did a placeholder get linked instead of the real function?

usage: <nm -A of the archives> | check_weak_link.py <link map>

A weak definition in one object of an archive satisfies the linker, so a real definition in another object is never looked at. That is how the Vita build once
shipped without its network link: hdnet_tx_vlink_create() was the empty one. Reads `nm -A lib*.a` and the map of the link and lists every symbol whose weak
definition is in the program while another object holds a strong one. Exit status 0 = none, 1 = found, 2 = usage.
"""
import collections
import re
import sys


def main(argv):
    if len(argv) != 2:
        print(__doc__)
        return 2
    weak, strong = collections.defaultdict(set), collections.defaultdict(set)
    for line in sys.stdin:
        m = re.match(r"(?:.*/)?[^/:]+\.a:([^:]+):[0-9a-f]+ ([WVTDBR]) (\S+)", line)
        if m:
            (weak if m[2] in "WV" else strong)[m[3]].add(m[1])
    with open(argv[1], errors="replace") as f:
        text = f.read()
    text = text[text.find("Memory Configuration"):]
    # " .text.<symbol>\n   0x<address>  0x<size> <archive>(<object>)": sections are one function or variable each; discarded ones have address 0
    linked = collections.defaultdict(set)
    for m in re.finditer(r"^ \.(?:text|data|bss|rodata)(?:\.(?:hot|unlikely|startup))?\.(\S+)\s+0x0*([0-9a-f]+)\s+0x[0-9a-f]+ \S*?\(([^)]+)\)", text, re.M):
        if m[2]:
            linked[m[1]].add(m[3])
    both = [s for s in weak if s in strong]
    bad = [s for s in sorted(both) if linked[s] & weak[s] and not linked[s] & strong[s]]
    for s in bad:
        print(f"check_weak_link: {s} is the placeholder of {sorted(linked[s] & weak[s])[0]}, not the one of {sorted(strong[s])[0]}")
    if not weak or not linked:
        print("check_weak_link: nothing to compare (wrong map or nm output?)")
        return 2
    print(f"check_weak_link: {len(both)} functions have a placeholder and a real definition, {len(bad)} use the placeholder")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
