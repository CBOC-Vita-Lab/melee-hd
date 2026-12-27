#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
# Copyright (c) 2026 CBOC-Vita contributors
"""Regenerate SHA256SUMS (every tracked file but itself) and docs/SOURCE-MANIFEST.json (the source folders).

Run from the repository root after `git add` (and after the release VPK is in place), before committing a release:

    python3 tools/update-checksums.py [YYYY-MM-DD]
"""
import datetime
import hashlib
import json
import subprocess
import sys
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
SOURCE_DIRS = ("src/", "platforms/", "vgx/", "sdk-gx/", "sdk/", "extern/", "host/")
MANIFEST = "docs/SOURCE-MANIFEST.json"
SUMS = "SHA256SUMS"


def tracked(root):
    out = subprocess.run(["git", "ls-files", "-z"], cwd=root, check=True, capture_output=True).stdout
    return sorted(p for p in out.decode("utf-8").split("\0")
                  if p and p != SUMS and (root / p).is_file() and not (root / p).is_symlink())


def sha(root, path):
    digest = hashlib.sha256()
    with (root / path).open("rb") as stream:
        for block in iter(lambda: stream.read(1024 * 1024), b""):
            digest.update(block)
    return digest.hexdigest()


def update(root, date):
    files = tracked(root)
    manifest = {
        "date": date,
        "scope": "Source folders (" + ", ".join(SOURCE_DIRS) + "); the packaged runtime is recorded in docs/RELEASE.json",
        "files": [{"path": p, "sha256": sha(root, p)} for p in files if p.startswith(SOURCE_DIRS)],
    }
    (root / MANIFEST).parent.mkdir(parents=True, exist_ok=True)
    (root / MANIFEST).write_text(json.dumps(manifest, indent=1) + "\n", encoding="utf-8")
    if MANIFEST not in files:
        files = sorted(files + [MANIFEST])
    # Hash after SOURCE-MANIFEST.json is rewritten, so SHA256SUMS covers its final contents.
    (root / SUMS).write_text("".join(f"{sha(root, p)}  {p}\n" for p in files), encoding="utf-8")
    return len(files), len(manifest["files"])


def main(argv):
    date = argv[1] if len(argv) > 1 else datetime.date.today().isoformat()
    total, sources = update(ROOT, date)
    print(f"{SUMS}: {total} files; {MANIFEST}: {sources} files")
    return 0


if __name__ == "__main__":
    raise SystemExit(main(sys.argv))
