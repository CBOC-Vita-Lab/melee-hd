#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Pre-package check of a Melee HD RELEASE ELF (H11): fail when test-only code or local paths are still inside.

usage: check_release_elf.py <melee_hd.elf or melee_hd_stripped.elf> [--allow NAME ...]

The release build (TC_PLAYER=1, -DMELEE_VITA_RELEASE=1) must not carry:
  MLH_NET_SELFTEST   the HTTPS self-test hook (fetches a URL from config.txt)
  exit_trace         the exit-path tracer of test builds (exit_trace.c)
  __wrap_abort       the test-build link wraps (sceKernelExitProcess / abort / __assert_func / exit)
  HDNET_TEST_        netplay test-harness switches
  /Users/ /home/     local build paths (file names baked in by __FILE__, debug info, logs)
Every byte of the file is searched (sections, string tables, the symbol table), so a name that survives only as a symbol is found too.
build-hd/hd-link.sh runs this on the stripped ELF before vita-elf-create whenever TC_PLAYER=1.  Exit status 0 = clean, 1 = found, 2 = usage.
"""
import sys

FORBIDDEN = ["MLH_NET_SELFTEST", "exit_trace", "__wrap_abort", "HDNET_TEST_", "/Users/", "/home/"]


def contexts(data, needle, limit=4):
    out, start = [], 0
    while len(out) < limit:
        i = data.find(needle, start)
        if i < 0:
            break
        a, b = i, i + len(needle)
        while a > 0 and a > i - 48 and 0x20 <= data[a - 1] < 0x7F:
            a -= 1
        while b < len(data) and b < i + len(needle) + 48 and 0x20 <= data[b] < 0x7F:
            b += 1
        out.append((i, data[a:b].decode("ascii", "replace")))
        start = i + 1
    return out


def main(argv):
    args = [a for a in argv[1:]]
    allow = set()
    while "--allow" in args:
        k = args.index("--allow")
        if k + 1 >= len(args):
            print(__doc__)
            return 2
        allow.add(args[k + 1])
        del args[k:k + 2]
    if len(args) != 1:
        print(__doc__)
        return 2
    path = args[0]
    with open(path, "rb") as f:
        data = f.read()
    if data[:4] != b"\x7fELF":
        print(f"check_release_elf: {path} is not an ELF file")
        return 2
    bad = 0
    for name in FORBIDDEN:
        if name in allow:
            continue
        n = data.count(name.encode())
        if n == 0:
            continue
        bad += 1
        print(f"check_release_elf: FOUND {name!r} {n}x in {path}")
        for off, ctx in contexts(data, name.encode()):
            print(f"    @0x{off:08x}: {ctx}")
    if bad:
        print(f"check_release_elf: {bad} forbidden name(s): this is not a release build (TC_PLAYER=1 and the release #ifdefs)")
        return 1
    print(f"check_release_elf: {path}: clean ({', '.join(FORBIDDEN)})")
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
