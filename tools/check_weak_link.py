#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Did a placeholder get linked instead of the real function?

usage: <nm -A of the archives> | check_weak_link.py <link map>

A weak definition in one object of an archive satisfies the linker, so a real definition in another object is never looked at. That is how the Vita build once
shipped without its network link: hdnet_tx_vlink_create() was the empty one. Reads `nm -A lib*.a` and the map of the link and lists every symbol whose weak
definition is in the program while another object holds a strong one.

The other half: a weak *reference* never pulls an object out of an archive. When every use of a function is weak, the program links without it and the
feature is silently gone (1.2 and 1.3 had no keyboard in the online screens that way: ime_vita.cpp). Lists every symbol that some linked object refers to
weakly, that an archive member defines, and that is not in the program. LEFT_OUT_OK names the ones that are meant to stay out.

Exit status 0 = none, 1 = found, 2 = usage.
"""
import collections
import re
import sys

LEFT_OUT_OK = {
    # np_online_ime_vita.cpp: the second keyboard path, not used (hdsvc.cpp HDSVC_KEYBOARD 0: the screens use hd_ime_*)
    "NpOnlineImeAbort", "np_vita_ime_dialog_active", "np_vita_ime_dialog_render",
}


def main(argv):
    if len(argv) != 2:
        print(__doc__)
        return 2
    weak, strong = collections.defaultdict(set), collections.defaultdict(set)
    wanted = collections.defaultdict(set)   # weak references: symbol -> the objects that ask
    for line in sys.stdin:
        m = re.match(r"(?:.*/)?[^/:]+\.a:([^:]+):\s+[wv] (\S+)", line)
        if m:
            wanted[m[2]].add(m[1])
            continue
        m = re.match(r"(?:.*/)?[^/:]+\.a:([^:]+):[0-9a-f]+ ([WVTDBR]) (\S+)", line)
        if m:
            (weak if m[2] in "WV" else strong)[m[3]].add(m[1])
    with open(argv[1], errors="replace") as f:
        text = f.read()
    text = text[text.find("Memory Configuration"):]
    # " .text.<symbol>\n   0x<address>  0x<size> <archive>(<object>)", or "<folder>/<object>" for a file the link names itself (the renderer,
    # vgx_glue_thinlto.o): sections are one function or variable each; discarded ones have address 0
    linked = collections.defaultdict(set)
    for m in re.finditer(r"^ \.(?:text|data|bss|rodata)(?:\.(?:hot|unlikely|startup))?\.(\S+)\s+0x0*([0-9a-f]+)\s+0x[0-9a-f]+ (?:\S*?\(([^)]+)\)|(?:\S*/)?([^/\s()]+\.o)$)", text, re.M):
        if int(m[2], 16):
            linked[m[1]].add(m[3] or m[4])
    both = [s for s in weak if s in strong]
    bad = [s for s in sorted(both) if linked[s] & weak[s] and not linked[s] & strong[s]]
    for s in bad:
        print(f"check_weak_link: {s} is the placeholder of {sorted(linked[s] & weak[s])[0]}, not the one of {sorted(strong[s])[0]}")
    objects = set().union(*linked.values()) if linked else set()   # every object with something in the program
    out = [s for s in sorted(wanted) if s in strong and not linked[s] and not strong[s] & objects and wanted[s] & objects]
    gone = [s for s in out if s not in LEFT_OUT_OK]
    for s in gone:
        print(f"check_weak_link: {s} ({sorted(strong[s])[0]}) is only asked for weakly, by {sorted(wanted[s] & objects)[0]}: it was left out of the program")
    if not weak or not linked:
        print("check_weak_link: nothing to compare (wrong map or nm output?)")
        return 2
    print(f"check_weak_link: {len(both)} functions have a placeholder and a real definition, {len(bad)} use the placeholder; "
          f"{len(gone)} left out by weak references only")
    return 1 if bad or gone else 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
