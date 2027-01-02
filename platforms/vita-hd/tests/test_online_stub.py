#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Every function of the online screens' stand-in client (online_client_stub.c, for building the screens without a network) has a real one in hdsvc.cpp.

A stand-in that is the only one goes into the release, and its clock doesn't run there (the real oc_tick replaces the stand-in's): 1.2 and 1.3 waited for
ever for the stand-in keyboard. usage: test_online_stub.py [stub.c hdsvc.cpp]
"""
import re
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[3]
stub, real = (Path(a) for a in sys.argv[1:3]) if len(sys.argv) > 2 else (ROOT / "src/melee/mn/online_client_stub.c", ROOT / "platforms/vita-hd/net/hdsvc.cpp")
body = re.sub(r"#if HDSVC_KEYBOARD.*?#endif", "", real.read_text(encoding="utf-8"), flags=re.S)
stand_ins = set(re.findall(r"^WEAK [^\n(]*?\b(oc_\w+)\(", stub.read_text(encoding="utf-8"), re.M))
have = set(re.findall(r"^(?:const )?[\w*]+[ *]+(oc_\w+)\(", body, re.M))
missing = sorted(stand_ins - have)
print(f"online stand-ins: {len(stand_ins)}, " + (f"only the stand-in: {', '.join(missing)}" if missing else "each has a real one"))
sys.exit(1 if missing or not stand_ins else 0)
