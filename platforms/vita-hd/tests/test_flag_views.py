#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""No game code looks at a native bit field through UnkFlagStruct.

UnkFlagStruct numbers its bits the GameCube's way (b0 = the top bit; right for disc data). The game's own structs number them the compiler's way here
(b0 = the bottom bit), so a cast from one to the other sets another flag: Icicle Mountain's "the player touched a platform" set "the Ice Climbers have been
called in", and they never came (1.0 to 1.3).
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
bad = []
for path in sorted((ROOT / "src").rglob("*.c")):
    for n, line in enumerate(path.read_text(encoding="utf-8", errors="replace").splitlines(), 1):
        if re.search(r"\(\s*UnkFlagStruct\s*\*\s*\)", line):
            bad.append(f"{path.relative_to(ROOT)}:{n}: {line.strip()}")
for b in bad:
    print("flag views:", b)
print(f"flag views: {'ok' if not bad else str(len(bad)) + ' cast(s)'}")
sys.exit(1 if bad else 0)
