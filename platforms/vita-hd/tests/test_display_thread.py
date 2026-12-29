#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""The display queue's callback runs on a system thread with a 4 KiB stack. 1.2 let it count pictures for the launch guard, and the last one deleted a
file there: about 5.4 KiB of stack, and the game crashed a few seconds after it started. This keeps files, logs and printf out of that call chain."""
import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[1]


def code(path):
    text = (ROOT / path).read_text()
    text = re.sub(r"/\*.*?\*/", " ", text, flags=re.S)
    return re.sub(r"//[^\n]*", " ", text)


def body(text, head):
    at = text.index(head)
    start = text.index("{", at)
    depth = 0
    for i in range(start, len(text)):
        depth += {"{": 1, "}": -1}.get(text[i], 0)
        if depth == 0:
            return text[start:i + 1]
    raise SystemExit(f"{head}: no end")


BAD = re.compile(r"\b(Log|melee_vita_log_\w+|OSReport|v?s?n?printf|fopen|fclose|fwrite|remove|rename|sceIo\w+|melee_bootui_present_filter|melee_launch_guard_\w+)\s*\(")
fails = []

host = code("src/vgx_host_gxm_hd.cpp")
got = re.findall(r"cfg\.present_filter\s*=\s*&?(\w+)\s*;", host)
if got != ["melee_bootui_owned"]:
    fails.append(f"cfg.present_filter is {got}: only melee_bootui_owned (reads a flag) may run on the display thread")

for path, head in (("gxm/gxm_core.cpp", "void DisplayCb("), ("src/vgx_host_gxm_hd.cpp", "void LagDisplayTaken("),
                   ("src/bootui_vita.c", "int melee_bootui_owned("), ("src/bootui_ctl.c", "int bootui_ctl_owned(")):
    hit = BAD.search(body(code(path), head))
    if hit:
        fails.append(f"{path} {head}...): {hit.group(1)}() on the display thread")

# the pictures are still counted, on the render thread
if "melee_bootui_present_filter()" not in body(host, "int PrePresentCb("):
    fails.append("PrePresentCb no longer calls melee_bootui_present_filter: the launch guard would never clear")

for f in fails:
    print("FAIL", f)
print("display thread: %s" % ("FAILED" if fails else "ok"))
sys.exit(1 if fails else 0)
