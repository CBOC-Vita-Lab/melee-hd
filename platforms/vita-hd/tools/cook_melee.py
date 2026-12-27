#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
"""Cook the player's own Melee disc (GALE01 1.02, raw .iso) into the extracted layout the Vita port reads (platforms/vita-hd/docs/DISC.md).

    cook_melee.py GALE01.iso OUT_DIR            extract sys/ and files/, bucket large directories, write cook.json
    cook_melee.py GALE01.iso OUT_DIR --flat     no bucket folders (the layout Dolphin's "Extract Entire Disc" writes; the port reads it as well)
    cook_melee.py --verify OUT_DIR [GALE01.iso] check every file against the FST (sizes; with the ISO also the bytes)
    cook_melee.py --self-test                   build a tiny synthetic disc in a temp dir, cook it, verify it

Layout (same as Galaxy's cook step, tools/cook/vita_layout.py, and Dolphin's extraction):
    OUT_DIR/sys/boot.bin   first 0x440 bytes of the disc (game id, DOL and FST offsets)
    OUT_DIR/sys/bi2.bin    0x440..0x2440
    OUT_DIR/sys/apploader.img
    OUT_DIR/sys/main.dol   the executable (the port lifts the two font atlases out of it)
    OUT_DIR/sys/fst.bin    the file table, with the ORIGINAL disc offsets (the game addresses files by them)
    OUT_DIR/files/...      every file, in the FST's directory tree
A directory with MORE than 64 files is split into _bkNN sub-folders of about 32 files each (the memory card finds a name by reading the directory
from its start, so a flat folder with ~1000 files costs tens of ms per open): folder = FNV-1a(32 bit, lower-case name) % ceil(files / 32).
Melee keeps (EST, no disc here) nearly all of its ~1000 files in the disc's root directory, so the root is bucketed.
Keep BUCKET_MIN_FILES / BUCKET_FILES / the hash in step with src/disc.c.  No game data is shipped by this repository; this only reorganises the
player's own copy.
"""
import json
import os
import struct
import sys

BUCKET_MIN_FILES = 64
BUCKET_FILES = 32
CHUNK = 1 << 20
ISO_SIZE = 1459978240


def fnv1a_lower(name: bytes) -> int:
    h = 2166136261
    for c in name:
        if 65 <= c <= 90:
            c += 32
        h = ((h ^ c) * 16777619) & 0xFFFFFFFF
    return h


def be32(b, o=0):
    return struct.unpack(">I", b[o:o + 4])[0]


def read_fst(fst):
    count = be32(fst, 8)
    strings = count * 12
    entries = []
    for i in range(count):
        e = fst[i * 12:i * 12 + 12]
        off = be32(e) & 0xFFFFFF
        end = fst.index(b"\0", strings + off)
        entries.append((e[0] != 0, fst[strings + off:end] if i else b"", be32(e, 4), be32(e, 8)))
    return entries


def layout(entries):
    """-> [(fst_index, relative path in the cooked tree, disc offset, size)] for every file, and {directory path: number of bucket folders}."""
    count = len(entries)
    files_in = [0] * count
    dir_of = [0] * count
    stack = [(0, count)]
    for i in range(1, count):
        while len(stack) > 1 and i >= stack[-1][1]:
            stack.pop()
        dir_of[i] = stack[-1][0]
        if entries[i][0]:
            stack.append((i, entries[i][3]))
        else:
            files_in[stack[-1][0]] += 1
    paths = {0: b""}
    out = []
    dirs = {}
    for i in range(1, count):
        is_dir, name, a, b = entries[i]
        parent = paths[dir_of[i]]
        if is_dir:
            paths[i] = parent + b"/" + name
            continue
        n = files_in[dir_of[i]]
        if n > BUCKET_MIN_FILES:
            buckets = (n + BUCKET_FILES - 1) // BUCKET_FILES
            dirs[(parent or b"/").decode()] = buckets
            rel = b"files" + parent + (b"/_bk%02d" % (fnv1a_lower(name) % buckets)) + b"/" + name
        else:
            rel = b"files" + parent + b"/" + name
        out.append((i, rel, a, b))
    return out, dirs


def copy_range(src, dst_path, offset, size):
    os.makedirs(os.path.dirname(dst_path), exist_ok=True)
    with open(dst_path, "wb") as out:
        src.seek(offset)
        left = size
        while left:
            data = src.read(min(left, CHUNK))
            if not data:
                raise SystemExit("disc ends early while copying %s" % dst_path)
            out.write(data)
            left -= len(data)


def dol_size(dol_head):
    end = 0
    for i in range(18):
        off, size = be32(dol_head, i * 4), be32(dol_head, 0x90 + i * 4)
        if off and size:
            end = max(end, off + size)
    return end


def cook(iso_path, out_dir, flat=False):
    with open(iso_path, "rb") as iso:
        head = iso.read(0x2460)
        if head[:6] != b"GALE01" or be32(head, 0x1C) != 0xC2339F3D:
            raise SystemExit("%s is not a Melee NTSC-U disc image (GALE01, DVD magic C2339F3D)" % iso_path)
        rev = head[7]
        size = os.path.getsize(iso_path)
        if rev != 2:
            print("note: disc revision %d (the port targets 1.02 = revision 2)" % rev)
        if size != ISO_SIZE:
            print("note: image size %d differs from the standard 1,459,978,240 (trimmed or scrubbed images work if the FST is intact)" % size)
        dol_off, fst_off, fst_size = be32(head, 0x420), be32(head, 0x424), be32(head, 0x428)
        iso.seek(fst_off)
        fst = iso.read(fst_size)
        entries = read_fst(fst)
        sysd = os.path.join(out_dir, "sys")
        os.makedirs(sysd, exist_ok=True)
        copy_range(iso, os.path.join(sysd, "boot.bin"), 0, 0x440)
        copy_range(iso, os.path.join(sysd, "bi2.bin"), 0x440, 0x2000)
        app_size = be32(head, 0x2454) + be32(head, 0x2458) + 0x20
        copy_range(iso, os.path.join(sysd, "apploader.img"), 0x2440, app_size)
        iso.seek(dol_off)
        dsz = dol_size(iso.read(0x100)) or (fst_off - dol_off)
        copy_range(iso, os.path.join(sysd, "main.dol"), dol_off, dsz)
        with open(os.path.join(sysd, "fst.bin"), "wb") as f:
            f.write(fst)
        files, dirs = layout(entries)
        total = 0
        for _i, rel, off, sz in files:
            path = os.path.join(out_dir, rel.decode("latin-1", "replace"))
            if flat:
                path = os.path.join(out_dir, "files", *[p for p in rel.decode("latin-1").split("/")[1:] if not p.startswith("_bk")])
            copy_range(iso, path, off, sz)
            total += sz
    meta = {
        "tool": "cook_melee.py", "version": 1, "game_id": "GALE01", "revision": rev, "iso_size": size, "files": len(files), "bytes": total,
        "layout": "flat" if flat else "bucketed",
        "bucket": {"min_files": BUCKET_MIN_FILES, "per_bucket": BUCKET_FILES, "hash": "fnv1a32-lowercase-name", "dirs": dirs if not flat else {}},
    }
    with open(os.path.join(out_dir, "cook.json"), "w") as f:
        json.dump(meta, f, indent=1)
    print("cooked %d files, %d bytes, %s layout -> %s" % (len(files), total, meta["layout"], out_dir))


def verify(out_dir, iso_path=None):
    with open(os.path.join(out_dir, "sys", "fst.bin"), "rb") as f:
        entries = read_fst(f.read())
    files, _dirs = layout(entries)
    bad = 0
    iso = open(iso_path, "rb") if iso_path else None
    for _i, rel, off, sz in files:
        path = os.path.join(out_dir, rel.decode("latin-1"))
        if not os.path.exists(path):  # flat layout
            path = os.path.join(out_dir, "files", *[p for p in rel.decode("latin-1").split("/")[1:] if not p.startswith("_bk")])
        if not os.path.exists(path) or os.path.getsize(path) != sz:
            print("BAD size/missing:", rel.decode("latin-1", "replace"))
            bad += 1
            continue
        if iso:
            iso.seek(off)
            with open(path, "rb") as f:
                left = sz
                while left:
                    n = min(left, CHUNK)
                    if f.read(n) != iso.read(n):
                        print("BAD bytes:", rel.decode("latin-1", "replace"))
                        bad += 1
                        break
                    left -= n
    print("verify: %d files, %d bad" % (len(files), bad))
    return 1 if bad else 0


def make_fake_iso(path, n_root=100):
    """A synthetic GALE01-shaped disc for tests: header, a DOL, an FST with a root of n_root files (so the root is bucketed) and a sub-directory."""
    names = [b"Pl%02dNr.dat" % i for i in range(n_root)] + [b"MvOpen.mth"]
    sub = [b"a.bin", b"b.bin"]
    n_entries = 1 + len(names) + 1 + len(sub)
    strings = b""
    offs = {}
    for nm in names + [b"stage"] + sub:
        offs[nm] = len(strings)
        strings += nm + b"\0"
    fst_off = 0x3000
    fst_len = n_entries * 12 + len(strings)
    data_off = 0x10000
    contents = {}
    cur = data_off
    ents = [struct.pack(">BBHII", 1, 0, 0, 0, n_entries)]
    for nm in names:
        body = bytes((i * 7 + len(nm)) & 0xFF for i in range(1000 + (nm[3] if len(nm) > 3 else 0) * 3 + 1))
        contents[nm] = (cur, body)
        ents.append(struct.pack(">I", offs[nm]) + struct.pack(">II", cur, len(body)))
        cur += (len(body) + 0x7FF) & ~0x7FF
    ents.append(struct.pack(">I", (1 << 24) | offs[b"stage"]) + struct.pack(">II", 0, n_entries))
    for nm in sub:
        body = bytes((i * 13 + 5) & 0xFF for i in range(333 + len(nm)))
        contents[nm] = (cur, body)
        ents.append(struct.pack(">I", offs[nm]) + struct.pack(">II", cur, len(body)))
        cur += (len(body) + 0x7FF) & ~0x7FF
    fst = b"".join(ents) + strings
    assert len(fst) == fst_len
    disc = bytearray(cur + 0x1000)
    disc[0:8] = b"GALE01\x00\x02"
    struct.pack_into(">I", disc, 0x1C, 0xC2339F3D)
    struct.pack_into(">I", disc, 0x420, 0x2600)   # DOL
    struct.pack_into(">I", disc, 0x424, fst_off)
    struct.pack_into(">I", disc, 0x428, fst_len)
    struct.pack_into(">I", disc, 0x42C, fst_len)
    struct.pack_into(">I", disc, 0x2454, 0x100)   # apploader size / trailer
    struct.pack_into(">I", disc, 0x2458, 0x10)
    # a DOL with one text section of 0x200 bytes at file offset 0x100
    struct.pack_into(">I", disc, 0x2600 + 0x00, 0x100)
    struct.pack_into(">I", disc, 0x2600 + 0x90, 0x200)
    disc[0x2600 + 0x100:0x2600 + 0x300] = bytes(range(256)) * 2
    disc[fst_off:fst_off + fst_len] = fst
    for off, body in contents.values():
        disc[off:off + len(body)] = body
    with open(path, "wb") as f:
        f.write(disc)
    return {nm.decode(): (off, body) for nm, (off, body) in contents.items()}


def self_test():
    import tempfile
    with tempfile.TemporaryDirectory() as tmp:
        iso = os.path.join(tmp, "fake.iso")
        expect = make_fake_iso(iso)
        out = os.path.join(tmp, "cooked")
        cook(iso, out)
        assert verify(out, iso) == 0
        # the root has 101 files: more than 64, so bucketed into ceil(101/32) = 4 folders
        buckets = sorted(d for d in os.listdir(os.path.join(out, "files")) if d.startswith("_bk"))
        assert buckets and len(buckets) <= 4, buckets
        assert os.path.exists(os.path.join(out, "files", "stage", "a.bin"))
        flat = os.path.join(tmp, "flat")
        cook(iso, flat, flat=True)
        assert verify(flat, iso) == 0
        assert os.path.exists(os.path.join(flat, "files", "MvOpen.mth"))
        print("self-test ok (%d files)" % len(expect))
    return 0


def main(argv):
    if "--self-test" in argv:
        return self_test()
    if "--verify" in argv:
        rest = [a for a in argv[1:] if a != "--verify"]
        return verify(rest[0], rest[1] if len(rest) > 1 else None)
    flat = "--flat" in argv
    rest = [a for a in argv[1:] if not a.startswith("--")]
    if len(rest) != 2:
        print(__doc__)
        return 2
    cook(rest[0], rest[1], flat)
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
