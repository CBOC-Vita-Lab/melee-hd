#!/usr/bin/env python3
# SPDX-License-Identifier: Unlicense
"""Comprehensive unit tests for Melee HD 1.2 GXM shader pack tooling & Cg post-FX shaders.

Run:
  python3 -m unittest platforms/vita-hd/tests/test_gxm_pack.py
"""

from __future__ import annotations

import contextlib
import io
import os
import re
import shutil
import struct
import subprocess
import sys
import tempfile
import unittest

REPO_ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", "..", ".."))
TOOLS_DIR = os.path.join(REPO_ROOT, "tools", "shaderpack")
GXM_EXTRAS_DIR = os.path.join(REPO_ROOT, "platforms", "vita-hd", "gxm_extras")

if TOOLS_DIR not in sys.path:
    sys.path.insert(0, TOOLS_DIR)

import gxm_pack  # noqa: E402


def make_synthetic_gxp(
    *,
    is_fragment: bool,
    params: list[tuple[str, int, int, int, int, int, int]] | None = None,
    uniform_words: int = 4,
    extra_tail: bytes = b"",
) -> bytes:
    """Build a minimal structurally valid SceGxmProgram (GXP) binary for testing.

    params entries: (name, category, ptype, components, container, array_size, res_index)
    """
    params = params or []
    header = bytearray(0x68)
    header[0:4] = b"GXP\x00"
    header[4] = 1  # major version
    header[5] = 0  # minor version
    struct.pack_into("<I", header, 0x14, 1 if is_fragment else 0)
    struct.pack_into("<I", header, 0x24, len(params))
    struct.pack_into("<I", header, 0x64, uniform_words)

    param_base = 0x68
    if params:
        struct.pack_into("<I", header, 0x28, param_base - 0x28)
    else:
        struct.pack_into("<I", header, 0x28, 0)

    table = bytearray(16 * len(params))
    strings = bytearray()
    str_base = param_base + len(table)

    for i, (name, cat, ptype, comps, container, arr_sz, res_idx) in enumerate(params):
        entry_off = param_base + 16 * i
        name_off = str_base + len(strings)
        strings.extend(name.encode("ascii") + b"\x00")
        word = (cat & 0xF) | ((ptype & 0xF) << 4) | ((comps & 0xF) << 8) | ((container & 0xF) << 12)
        struct.pack_into("<iHBBII", table, 16 * i, name_off - entry_off, word, 0, 0, arr_sz, res_idx)

    body = bytes(header) + bytes(table) + bytes(strings) + extra_tail
    out = bytearray(body)
    struct.pack_into("<I", out, 0x08, len(out))
    return bytes(out)


def run_cli(*argv: str) -> tuple[int, str, str]:
    stdout_buf = io.StringIO()
    stderr_buf = io.StringIO()
    with contextlib.redirect_stdout(stdout_buf), contextlib.redirect_stderr(stderr_buf):
        try:
            rc = gxm_pack.main(list(argv))
        except SystemExit as exc:
            rc = exc.code if isinstance(exc.code, int) else 1
    return rc, stdout_buf.getvalue(), stderr_buf.getvalue()


class TestHashesAndAbi(unittest.TestCase):
    def test_magic_parsing_and_default_mlhg(self) -> None:
        self.assertEqual(gxm_pack.MAGIC, 0x47484C4D)
        self.assertEqual(gxm_pack.parse_magic("MLHG"), 0x47484C4D)
        self.assertEqual(gxm_pack.parse_magic("mlhg"), 0x47484C4D)
        self.assertEqual(gxm_pack.parse_magic("MP5G"), 0x4735504D)
        self.assertEqual(gxm_pack.parse_magic("0x47484C4D"), 0x47484C4D)
        self.assertIn("MLHG", gxm_pack.format_magic(gxm_pack.MAGIC_MLHG))
        self.assertIn("MP5G", gxm_pack.format_magic(gxm_pack.MAGIC_MP5G))
        with self.assertRaises(ValueError):
            gxm_pack.parse_magic("not_a_magic")

    def test_xxh32_xxh64_golden_vectors_match_c_xxhash(self) -> None:
        # Verified bit-for-bit against vgx/vgx/third_party/xxhash.h
        self.assertEqual(gxm_pack.xxh32(b"", 0), 0x02CC5D05)
        self.assertEqual(gxm_pack.xxh32(b"abc", 0), 0x32D153FF)
        self.assertEqual(gxm_pack.xxh64(b"", 0), 0xEF46DB3751D8E999)
        self.assertEqual(gxm_pack.xxh64(b"abc", 0), 0x44BC2CF5AD770999)

        s1 = b"translator=3 gen=3 cache=2 opt=3 fastmath=1 vsprec=0 fsprec=1 vsint=0 fsint=1"
        s2 = b"0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdefXYZ"
        s3 = b"precision mediump float;\nuniform sampler2D u_src;\nvarying vec2 v_tex0;\nvoid main(){ gl_FragColor = texture2D(u_src, v_tex0); }\n"

        self.assertEqual(gxm_pack.xxh32(s1, gxm_pack.ENTRY_SUM_SEED), 0x1DB101A7)
        self.assertEqual(gxm_pack.xxh32(s2, gxm_pack.ENTRY_SUM_SEED), 0xDEC7F08F)
        self.assertEqual(gxm_pack.xxh64(s1, gxm_pack.ABI_SEED), 0xA4D8002447140797)
        self.assertEqual(gxm_pack.xxh64(s2, gxm_pack.SHADER_HASH_SEED_BASE), 0xB160B77D82672864)
        self.assertEqual(gxm_pack.shader_hash(True, s3, 2), 0x850D69ECFE0487B8)
        self.assertEqual(gxm_pack.shader_hash(False, s3, 2), 0x135F9BFFDA666F64)

    def test_abi_word_nonzero_and_sensitive(self) -> None:
        base_str = gxm_pack.abi_string()
        base_word = gxm_pack.abi_word(base_str)
        self.assertEqual(base_word, 0x47140797)
        self.assertEqual(base_word & 1, 1)

        variants = [
            gxm_pack.abi_string(translator=4),
            gxm_pack.abi_string(gen=4),
            gxm_pack.abi_string(cache=3),
            gxm_pack.abi_string(opt=1),
            gxm_pack.abi_string(fastmath=0),
            gxm_pack.abi_string(vsprec=1),
            gxm_pack.abi_string(fsprec=0),
            gxm_pack.abi_string(vsint=1),
            gxm_pack.abi_string(fsint=0),
        ]
        for v in variants:
            w = gxm_pack.abi_word(v)
            self.assertEqual(w & 1, 1)
            self.assertNotEqual(w, base_word)

    def test_shader_hash_stage_and_version_separation(self) -> None:
        text = b"void main(){ gl_FragColor = vec4(1.0); }\n"
        h_v2 = gxm_pack.shader_hash(False, text, 2)
        h_f2 = gxm_pack.shader_hash(True, text, 2)
        h_f1 = gxm_pack.shader_hash(True, text, 1)
        self.assertEqual(len({h_v2, h_f2, h_f1}), 3)

    def test_entry_sum_always_odd(self) -> None:
        for payload in (b"", b"a", b"GXP\x00" + bytes(range(64))):
            s = gxm_pack.entry_sum(payload)
            self.assertEqual(s & 1, 1)
            self.assertNotEqual(s, 0)


class TestPackBinaryLayoutAndTools(unittest.TestCase):
    def setUp(self) -> None:
        self.td = tempfile.TemporaryDirectory()
        self.dir = self.td.name
        self.abi = gxm_pack.abi_word(gxm_pack.abi_string())
        self.vs_gxp = make_synthetic_gxp(
            is_fragment=False,
            params=[
                ("a_pos", 0, 0, 4, 0, 1, 0),
                ("u_a", 1, 0, 4, 14, 1, 0),
            ],
            uniform_words=4,
            extra_tail=b"\xAA\xBB\xCC",  # non-16-aligned to test padding
        )
        self.fs_gxp = make_synthetic_gxp(
            is_fragment=True,
            params=[
                ("u_src", 2, 0, 0, 0, 1, 0),
                ("u_a", 1, 0, 4, 14, 1, 0),
            ],
            uniform_words=4,
            extra_tail=b"\x11\x22\x33\x44\x55",
        )

    def tearDown(self) -> None:
        self.td.cleanup()

    def _p(self, name: str) -> str:
        return os.path.join(self.dir, name)

    def test_gxp_parser_and_param_validation(self) -> None:
        vs_info = gxm_pack.parse_gxp(self.vs_gxp)
        self.assertFalse(vs_info.is_fragment)
        self.assertEqual(vs_info.default_uniform_words, 4)
        self.assertEqual([p.name for p in vs_info.params], ["a_pos", "u_a"])
        self.assertEqual(gxm_pack.validate_gxp_params(vs_info), [])

        fs_info = gxm_pack.parse_gxp(self.fs_gxp)
        self.assertTrue(fs_info.is_fragment)
        self.assertEqual(gxm_pack.validate_gxp_params(fs_info), [])

        # Reject bad magic, short payload, bad version, bad size
        with self.assertRaises(ValueError):
            gxm_pack.parse_gxp(b"NOPE" + b"\x00" * 120)
        with self.assertRaises(ValueError):
            gxm_pack.parse_gxp(b"GXP\x00" + b"\x00" * 16)
        bad_ver = bytearray(self.vs_gxp)
        bad_ver[4] = 9
        with self.assertRaises(ValueError):
            gxm_pack.parse_gxp(bytes(bad_ver))
        bad_size = bytearray(self.vs_gxp)
        struct.pack_into("<I", bad_size, 0x08, len(bad_size) + 64)
        with self.assertRaises(ValueError):
            gxm_pack.parse_gxp(bytes(bad_size))

        # Reject parameter table overlapping the 0x68-byte GXP header (base < 0x68)
        bad_base = bytearray(self.vs_gxp)
        struct.pack_into("<I", bad_base, 0x28, 0x10)  # base = 0x28 + 0x10 = 0x38 < 0x68
        with self.assertRaisesRegex(ValueError, "overlaps 0x68-byte header"):
            gxm_pack.parse_gxp(bytes(bad_base))

        # Validate GXP parameter contract violations
        bad_container = make_synthetic_gxp(
            is_fragment=True, params=[("u_a", 1, 0, 4, 3, 1, 0)], uniform_words=4
        )
        self.assertTrue(any("container 3" in m for m in gxm_pack.validate_gxp_params(gxm_pack.parse_gxp(bad_container))))

        bad_attr = make_synthetic_gxp(
            is_fragment=False, params=[("a_pos", 0, 0, 4, 0, 1, 64)], uniform_words=0
        )
        self.assertTrue(any("register 64" in m for m in gxm_pack.validate_gxp_params(gxm_pack.parse_gxp(bad_attr))))

        bad_sampler = make_synthetic_gxp(
            is_fragment=True, params=[("u_src", 2, 0, 0, 0, 1, 16)], uniform_words=0
        )
        self.assertTrue(any("unit 16" in m for m in gxm_pack.validate_gxp_params(gxm_pack.parse_gxp(bad_sampler))))

        bad_overflow = make_synthetic_gxp(
            is_fragment=True, params=[("u_a", 1, 0, 4, 14, 2, 2)], uniform_words=8
        )
        self.assertTrue(any("ends at word 10" in m for m in gxm_pack.validate_gxp_params(gxm_pack.parse_gxp(bad_overflow))))

    def test_binary_pack_layout_mlhg_and_mp5g_magic_switch(self) -> None:
        entries = {0x2000: (0, self.fs_gxp), 0x1000: (0, self.vs_gxp)}
        raw = gxm_pack.serialize_pack(2, self.abi, entries, checksum_mode="compute")
        magic, ver, count, abi = gxm_pack.HDR_STRUCT.unpack_from(raw, 0)
        self.assertEqual(magic, gxm_pack.MAGIC_MLHG)
        self.assertEqual(ver, 2)
        self.assertEqual(count, 2)
        self.assertEqual(abi, self.abi)

        # Deterministic sorted order: 0x1000 first, then 0x2000, 16-byte aligned
        h0, sz0, fl0 = gxm_pack.ENT_STRUCT.unpack_from(raw, 16)
        self.assertEqual(h0, 0x1000)
        self.assertEqual(sz0, len(self.vs_gxp))
        self.assertEqual(fl0, gxm_pack.entry_sum(self.vs_gxp))
        off1 = 16 + 16 + gxm_pack.align16(sz0)
        self.assertEqual(off1 % 16, 0)
        self.assertEqual(raw[32 + sz0 : off1], b"\x00" * (off1 - (32 + sz0)))

        # MP5G pack fails under default MLHG magic, passes with --magic MP5G
        p_mp5 = self._p("legacy.pack")
        with open(p_mp5, "wb") as f:
            f.write(gxm_pack.serialize_pack(2, self.abi, entries, magic=gxm_pack.MAGIC_MP5G))
        rc_fail, _, err_fail = run_cli("verify", p_mp5)
        self.assertNotEqual(rc_fail, 0)
        self.assertIn("bad magic", err_fail)
        rc_ok, _, _ = run_cli("verify", p_mp5, "--magic", "MP5G")
        self.assertEqual(rc_ok, 0)

    def test_merge_dedupe_later_wins_abi_mismatch_and_mutually_exclusive_flags(self) -> None:
        p1 = self._p("in1.gxc")
        p2 = self._p("in2.gxc")
        p_bad_abi = self._p("bad_abi.gxc")
        out = self._p("merged.pack")

        fs_v2 = make_synthetic_gxp(
            is_fragment=True,
            params=[("u_src", 2, 0, 0, 0, 1, 0), ("u_a", 1, 0, 4, 14, 1, 0)],
            uniform_words=4,
            extra_tail=b"\x99\x88",
        )
        with open(p1, "wb") as f:
            f.write(gxm_pack.serialize_pack(2, self.abi, {0x10: (0, self.vs_gxp), 0x20: (0, self.fs_gxp)}))
        with open(p2, "wb") as f:
            f.write(gxm_pack.serialize_pack(2, self.abi, {0x20: (0, fs_v2), 0x30: (0, self.vs_gxp)}))
        with open(p_bad_abi, "wb") as f:
            f.write(gxm_pack.serialize_pack(2, self.abi ^ 0x10, {0x40: (0, self.vs_gxp)}))

        rc, stdout, _ = run_cli("merge", out, p1, p2)
        self.assertEqual(rc, 0)
        self.assertIn("3 unique entries", stdout)

        scan = gxm_pack.scan_pack_file(out)
        self.assertEqual(scan.header_count, 3)
        self.assertEqual(scan.unique_entries[0x20][1], fs_v2)

        rc_v, _, _ = run_cli("verify", out, "--expected-version", "2", "--expected-abi", f"{self.abi:08x}")
        self.assertEqual(rc_v, 0)

        rc_bad, _, stderr_bad = run_cli("merge", self._p("fail.pack"), p1, p_bad_abi)
        self.assertNotEqual(rc_bad, 0)
        self.assertIn("refusing to mix incompatible shader ABIs", stderr_bad)

        # --checksums and --preserve-flags are mutually exclusive
        rc_me, _, _ = run_cli("merge", self._p("me.pack"), p1, "--checksums", "--preserve-flags")
        self.assertNotEqual(rc_me, 0)

        # Missing input returns clean error (no unhandled traceback)
        rc_miss, _, err_miss = run_cli("inspect", self._p("does_not_exist.gxc"))
        self.assertEqual(rc_miss, 1)
        self.assertIn("ERROR:", err_miss)

    def test_torn_tail_recovery_and_inplace_zero_entry_guard(self) -> None:
        clean_raw = gxm_pack.serialize_pack(
            2,
            self.abi,
            {0x100: (0, self.vs_gxp), 0x200: (0, self.fs_gxp)},
            checksum_mode="compute",
        )

        # Case A: truncated trailing entry header (7 stray bytes)
        torn_hdr = self._p("torn_hdr.gxc")
        with open(torn_hdr, "wb") as f:
            f.write(clean_raw + b"\x01\x02\x03\x04\x05\x06\x07")
        self.assertNotEqual(run_cli("verify", torn_hdr)[0], 0)

        rec_a = self._p("rec_a.gxc")
        self.assertEqual(run_cli("prune-torn", torn_hdr, rec_a)[0], 0)
        self.assertEqual(run_cli("verify", rec_a)[0], 0)
        self.assertEqual(len(gxm_pack.scan_pack_file(rec_a).unique_entries), 2)

        # Case B: truncated third entry payload
        third = gxm_pack.ENT_STRUCT.pack(0x300, len(self.vs_gxp), gxm_pack.entry_sum(self.vs_gxp)) + self.vs_gxp[:20]
        torn_pay = self._p("torn_pay.gxc")
        with open(torn_pay, "wb") as f:
            f.write(clean_raw + third)
        self.assertNotEqual(run_cli("merge", self._p("strict.pack"), torn_pay, "--strict")[0], 0)
        rc_m, _, stderr_m = run_cli("merge", self._p("relaxed.pack"), torn_pay)
        self.assertEqual(rc_m, 0)
        self.assertIn("dropped", stderr_m)
        self.assertEqual(len(gxm_pack.scan_pack_file(self._p("relaxed.pack")).unique_entries), 2)

        # Case C: corrupted checksum in appended 3rd entry -> pruned in-place
        bad_payload = bytearray(self.fs_gxp)
        bad_payload[-1] ^= 0xFF
        pad = b"\x00" * (gxm_pack.align16(len(bad_payload)) - len(bad_payload))
        bad_third = (
            gxm_pack.ENT_STRUCT.pack(0x300, len(bad_payload), gxm_pack.entry_sum(self.fs_gxp))
            + bytes(bad_payload)
            + pad
        )
        corrupt_path = self._p("corrupt_crc.gxc")
        with open(corrupt_path, "wb") as f:
            f.write(clean_raw + bad_third)
        self.assertNotEqual(run_cli("verify", corrupt_path)[0], 0)
        self.assertEqual(run_cli("prune-torn", corrupt_path, "--in-place")[0], 0)
        self.assertEqual(run_cli("verify", corrupt_path)[0], 0)
        self.assertEqual(set(gxm_pack.scan_pack_file(corrupt_path).unique_entries.keys()), {0x100, 0x200})

        # Case D: prune-torn --in-place refuses truncating non-empty file to 0 entries without --force
        all_torn = self._p("all_torn.gxc")
        with open(all_torn, "wb") as f:
            f.write(gxm_pack.HDR_STRUCT.pack(gxm_pack.MAGIC, 2, 1, self.abi) + b"\xDE\xAD\xBE\xEF")
        rc_refuse, _, err_refuse = run_cli("prune-torn", all_torn, "--in-place")
        self.assertNotEqual(rc_refuse, 0)
        self.assertIn("refusing --in-place truncation", err_refuse)
        rc_force, _, _ = run_cli("prune-torn", all_torn, "--in-place", "--force")
        self.assertEqual(rc_force, 0)
        self.assertEqual(len(gxm_pack.scan_pack_file(all_torn).unique_entries), 0)

    def test_verify_detects_duplicates_zero_abi_nonzero_pad_and_zero_count(self) -> None:
        raw_cache = bytearray(gxm_pack.serialize_pack(2, self.abi, {0x10: (0, self.vs_gxp)}, checksum_mode="compute"))
        struct.pack_into("<I", raw_cache, 8, 0)
        p_cache = self._p("card_cache.gxc")
        with open(p_cache, "wb") as f:
            f.write(raw_cache)
        self.assertNotEqual(run_cli("verify", p_cache)[0], 0)
        self.assertEqual(run_cli("verify", p_cache, "--allow-zero-count")[0], 0)

        entry_bytes = gxm_pack.serialize_pack(2, self.abi, {0x10: (0, self.vs_gxp)})[16:]
        dup_raw = gxm_pack.HDR_STRUCT.pack(gxm_pack.MAGIC, 2, 2, self.abi) + entry_bytes + entry_bytes
        p_dup = self._p("dup.pack")
        with open(p_dup, "wb") as f:
            f.write(dup_raw)
        rc_d, _, err_d = run_cli("verify", p_dup)
        self.assertNotEqual(rc_d, 0)
        self.assertIn("duplicate", err_d)

        bad_pad = bytearray(gxm_pack.serialize_pack(2, self.abi, {0x10: (0, self.vs_gxp)}))
        bad_pad[-1] = 0x42
        p_pad = self._p("bad_pad.pack")
        with open(p_pad, "wb") as f:
            f.write(bad_pad)
        rc_p, _, err_p = run_cli("verify", p_pad)
        self.assertNotEqual(rc_p, 0)
        self.assertIn("padding", err_p)

        p_zabi = self._p("zero_abi.pack")
        with open(p_zabi, "wb") as f:
            f.write(gxm_pack.serialize_pack(2, 0, {0x10: (0, self.vs_gxp)}))
        rc_z, _, err_z = run_cli("verify", p_zabi)
        self.assertNotEqual(rc_z, 0)
        self.assertIn("ABI word is 0", err_z)

    def test_from_mhs_verify_coverage_stage_mismatch_and_invalid_kind(self) -> None:
        profile = 0x1122334455667788
        gen = 3
        vs1 = b"attribute vec4 a_pos;\nvoid main(){ gl_Position = a_pos; }\n"
        fs1 = b"precision mediump float;\nvoid main(){ gl_FragColor = vec4(1.0); }\n"
        fs2 = b"precision mediump float;\nvoid main(){ gl_FragColor = vec4(0.5); }\n"
        pair_payload = struct.pack("<QQ", 0x1111, 0x2222)

        mhs1 = self._p("leg1.mhs")
        mhs2 = self._p("leg2.mhs")
        raw_mhs1 = gxm_pack.serialize_mhs(
            profile,
            gen,
            [(1, b"#version 100\n" + vs1), (2, fs1), (3, pair_payload)],
        )
        raw_mhs2 = gxm_pack.serialize_mhs(
            profile,
            gen,
            [(1, vs1), (2, b"#version 100\n" + fs2), (3, pair_payload)],
        ) + b"\x02\x00\x00\x00\xFF\x00\x00\x00trunc"

        with open(mhs1, "wb") as f:
            f.write(raw_mhs1)
        with open(mhs2, "wb") as f:
            f.write(raw_mhs2)

        out_full = self._p("gxm_full.mhs")
        manifest = self._p("gxm_full.manifest.txt")
        rc, stdout, stderr = run_cli("from-mhs", mhs1, mhs2, "-o", out_full, "--manifest", manifest)
        self.assertEqual(rc, 0)
        self.assertIn("3 shaders (1 VS, 2 FS)", stdout)
        self.assertIn("truncated tail record dropped", stderr)

        # Reject invalid MHS record kind (e.g. kind=99)
        bad_kind_mhs = self._p("bad_kind.mhs")
        with open(bad_kind_mhs, "wb") as f:
            f.write(gxm_pack.serialize_mhs(profile, gen, [(99, b"garbage")]))
        rc_bk, _, err_bk = run_cli("from-mhs", bad_kind_mhs, "-o", self._p("unused.mhs"))
        self.assertNotEqual(rc_bk, 0)
        self.assertIn("corrupt/unknown MHS record kind 99", err_bk)

        h_vs1 = gxm_pack.shader_hash(False, vs1, 2)
        h_fs1 = gxm_pack.shader_hash(True, fs1, 2)
        h_fs2 = gxm_pack.shader_hash(True, fs2, 2)
        partial_pack = self._p("partial.pack")
        with open(partial_pack, "wb") as f:
            f.write(gxm_pack.serialize_pack(2, self.abi, {h_vs1: (0, self.vs_gxp), h_fs1: (0, self.fs_gxp)}))

        # --texts prints coverage summary even without --require-complete
        rc_cov, out_cov, _ = run_cli("verify", partial_pack, "--texts", out_full)
        self.assertEqual(rc_cov, 0)
        self.assertIn("texts coverage: 2/3 shaders in pack (1 missing)", out_cov)

        # --texts flags truncated dump even without --require-complete
        rc_tr, _, err_tr = run_cli("verify", partial_pack, "--texts", mhs2)
        self.assertNotEqual(rc_tr, 0)
        self.assertIn("truncated tail record detected", err_tr)

        # --texts catches stage mismatch (vertex GXP stored under fragment hash)
        wrong_stage_pack = self._p("wrong_stage.pack")
        with open(wrong_stage_pack, "wb") as f:
            f.write(gxm_pack.serialize_pack(2, self.abi, {h_vs1: (0, self.vs_gxp), h_fs1: (0, self.vs_gxp)}))
        rc_st, _, err_st = run_cli("verify", wrong_stage_pack, "--texts", out_full)
        self.assertNotEqual(rc_st, 0)
        self.assertIn("stage mismatch", err_st)

        # Delta extraction via --existing-pack
        out_delta = self._p("gxm_delta.mhs")
        rc_d, stdout_d, _ = run_cli("from-mhs", mhs1, mhs2, "-o", out_delta, "--existing-pack", partial_pack)
        self.assertEqual(rc_d, 0)
        self.assertIn("1 shaders (0 VS, 1 FS)", stdout_d)
        self.assertEqual(gxm_pack.read_mhs_file(out_delta).records, [(2, b"#version 100\n" + fs2)])

        # Complete pack passes --require-complete
        complete_pack = self._p("complete.pack")
        with open(complete_pack, "wb") as f:
            f.write(
                gxm_pack.serialize_pack(
                    2,
                    self.abi,
                    {h_vs1: (0, self.vs_gxp), h_fs1: (0, self.fs_gxp), h_fs2: (0, self.fs_gxp)},
                )
            )
        self.assertEqual(run_cli("verify", complete_pack, "--texts", out_full, "--require-complete")[0], 0)


class TestPostFxCgShadersAndCppHelpers(unittest.TestCase):
    def setUp(self) -> None:
        self.cpp_path = os.path.join(GXM_EXTRAS_DIR, "ml_gxm_postfx.cpp")
        self.h_path = os.path.join(GXM_EXTRAS_DIR, "ml_gxm_postfx.h")
        with open(self.cpp_path, encoding="utf-8") as f:
            self.cpp_src = f.read()

    def _extract_cg_literals(self) -> dict[str, str]:
        pattern = re.compile(
            r'static constexpr char (k\w+)\[\]\s*=\s*((?:\s*"(?:[^"\\]|\\.)*"\s*)+);',
            re.S,
        )
        out: dict[str, str] = {}
        for name, body in pattern.findall(self.cpp_src):
            parts = re.findall(r'"((?:[^"\\]|\\.)*)"', body)
            text = "".join(parts).encode("utf-8").decode("unicode_escape")
            out[name] = text
        return out

    def test_all_expected_cg_shaders_exist_and_are_valid_vita_cg(self) -> None:
        shaders = self._extract_cg_literals()
        expected_vs = ["kEdgeAaCasVs", "kCasSharpenVs", "kUvRectVs", "kSolidColorVs"]
        expected_fs = ["kEdgeAaCasFs", "kCasSharpenFs", "kBlitOverlayFs", "kEfbCopyMatrixFs", "kSolidColorFs"]
        for name in expected_vs + expected_fs:
            self.assertIn(name, shaders, f"missing Cg shader literal {name}")

        glsl_forbidden = [
            r"\bvec2\b",
            r"\bvec3\b",
            r"\bvec4\b",
            r"\bmat4\b",
            r"\btexture2D\b",
            r"\bgl_Position\b",
            r"\bgl_FragColor\b",
            r"\bgl_FragCoord\b",
            r"\binversesqrt\b",
            r"\bfract\s*\(",
            r"\bmix\s*\(",
            r"\bprecision\s+\w+p\b",
            r"\battribute\s+",
            r"\bvarying\s+",
        ]

        for name, src in shaders.items():
            self.assertEqual(src.count("{"), src.count("}"), f"{name}: unbalanced braces")
            self.assertEqual(src.count("("), src.count(")"), f"{name}: unbalanced parens")
            for rx in glsl_forbidden:
                self.assertIsNone(re.search(rx, src), f"{name}: found GLSL token matching {rx}")

            # Every non-sampler uniform must use the DrawUtilQuad-compatible u_a..u_h convention
            uni_names = re.findall(r"uniform\s+float4\s+(\w+)", src)
            for un in uni_names:
                self.assertRegex(un, r"^u_[a-h]$", f"{name}: uniform {un!r} not in u_a..u_h")

            if name.endswith("Vs"):
                self.assertIn("void main(", src, f"{name}: VS must define void main(...)")
                self.assertIn(": POSITION", src, f"{name}: VS must output : POSITION")
                self.assertIn("float4 a_pos", src, f"{name}: VS must accept float4 a_pos")
                self.assertIsNone(
                    re.search(r"\bhalf[234]?\s+\w+\s*:\s*TEXCOORD", src),
                    f"{name}: TEXCOORD output must stay FP32 float",
                )
            else:
                self.assertRegex(src, r"(fixed4|float4)\s+main\(", f"{name}: FS must define fixed4/float4 main(...) : COLOR")
                self.assertIn(": COLOR", src, f"{name}: FS must have : COLOR output semantic")
                self.assertIsNone(
                    re.search(r"\bhalf[234]?\s+\w+\s*:\s*TEXCOORD", src),
                    f"{name}: TEXCOORD input must stay FP32 float",
                )
                if name != "kSolidColorFs":
                    self.assertIn("uniform sampler2D u_src : TEXUNIT0", src, f"{name}: missing u_src : TEXUNIT0")

        # Verify VS -> FS TEXCOORD semantic pairing for every shader pair
        pairs = [
            ("kEdgeAaCasVs", "kEdgeAaCasFs"),
            ("kCasSharpenVs", "kCasSharpenFs"),
            ("kUvRectVs", "kBlitOverlayFs"),
            ("kUvRectVs", "kEfbCopyMatrixFs"),
            ("kSolidColorVs", "kSolidColorFs"),
        ]
        for vs_name, fs_name in pairs:
            vs_outs = set(re.findall(r"out\s+float\d?\s+\w+\s*:\s*(TEXCOORD\d+)", shaders[vs_name]))
            fs_ins = set(re.findall(r"float\d?\s+\w+\s*:\s*(TEXCOORD\d+)", shaders[fs_name]))
            self.assertEqual(vs_outs, fs_ins, f"TEXCOORD mismatch between {vs_name} and {fs_name}")

        # Verify sub-rect clamping, 4/3 diagonal CAS compensation, half literals, guarded WPOS deband
        for fs_name in ("kEdgeAaCasFs", "kCasSharpenFs"):
            fs = shaders[fs_name]
            self.assertIn("clamp(v_tex1, limLo, limHi)", fs)
            self.assertIn("clamp(v_tex4, limLo, limHi)", fs)
            self.assertIn("4.0h", fs)
            self.assertIn("WPOS", fs)
            self.assertRegex(fs, r"if\s*\(u_[bd]\.y\s*>\s*0\.0f\)")
        self.assertIn("-0.16666667f", shaders["kEdgeAaCasFs"])
        self.assertIn("tex2Dlod(", shaders["kEdgeAaCasFs"])
        self.assertIn("rsqrt(", shaders["kEdgeAaCasFs"])
        # the cheap one stays cheap: five reads, each at a coordinate straight from the vertex program, and no branch
        fs = shaders["kEdgeSmoothFs"]
        self.assertEqual(sorted(re.findall(r"tex2D\(u_src, (\w+)\)", fs)), ["v_tex1", "v_tex2", "v_tex3", "v_tex4", "v_uv"])
        self.assertEqual(fs.count("tex2D"), 5)
        self.assertNotRegex(fs, r"\bif\b|\?")

    def test_cpp20_compile_and_helper_behavior(self) -> None:
        gxx = shutil.which("g++")
        if not gxx:
            self.skipTest("g++ not available on host")

        harness = r"""
#include "ml_gxm_postfx.h"
#include <cassert>
#include <cmath>
#include <cstring>

using namespace melee::gxm;

int main() {
    assert(GetPostFxCount() == static_cast<uint32_t>(PostFxId::Count));
    assert(GetPostFxDesc(PostFxId::Count) == nullptr);
    for (uint32_t i = 0; i < GetPostFxCount(); ++i) {
        const PostFxShaderDesc* d = GetPostFxDesc(static_cast<PostFxId>(i));
        assert(d != nullptr);
        assert(d->vs_cg != nullptr && d->vs_cg_len == std::strlen(d->vs_cg));
        assert(d->fs_cg != nullptr && d->fs_cg_len == std::strlen(d->fs_cg));
        assert(!d->vs_fast_precision);
    }

    // Verify precision & filter metadata flags
    assert(GetPostFxDesc(PostFxId::EdgeAaCas)->fs_fast_precision);
    assert(GetPostFxDesc(PostFxId::EdgeAaCas)->require_linear_filter);
    assert(GetPostFxDesc(PostFxId::CasSharpen)->fs_fast_precision);
    assert(GetPostFxDesc(PostFxId::EdgeSmooth)->fs_fast_precision);
    assert(GetPostFxDesc(PostFxId::EdgeSmooth)->require_linear_filter);
    assert(!GetPostFxDesc(PostFxId::BlitOverlay)->fs_fast_precision);
    assert(!GetPostFxDesc(PostFxId::EfbCopyMatrix)->fs_fast_precision);
    assert(!GetPostFxDesc(PostFxId::SolidColor)->fs_fast_precision);

    int rect[4] = {};
    ComputeDisplayRect(960, 544, true, rect);
    assert(rect[0] == 0 && rect[1] == 0 && rect[2] == 960 && rect[3] == 544);
    ComputeDisplayRect(960, 544, false, rect);
    assert(rect[0] == 149 && rect[1] == 0 && rect[2] == 662 && rect[3] == 544);

    assert(ComputeAutoCasSharpness(960, 544, 960, 544) == 0.0f);
    assert(ComputeAutoCasSharpness(640, 480, 960, 544) > 0.8f);
    assert(std::fabs(ComputeEdgeAaThreshold(6) - 0.125f) < 1e-6f);
    assert(std::fabs(ComputeEdgeAaThreshold(1) - 0.250f) < 1e-6f);
    assert(std::fabs(ComputeEdgeAaThreshold(10) - 0.065f) < 1e-6f);

    // Top-down GXM default: flipY = false -> v0 = 0, dv = +1 (upright linear surface)
    float uvRect[4] = {}, uvLim[4] = {};
    ComputePostFxUvRect(0, 0, 640, 480, 960, 544, false, uvRect, uvLim);
    assert(std::fabs(uvRect[0] - 0.0f) < 1e-6f);
    assert(std::fabs(uvRect[1] - 0.0f) < 1e-6f);
    assert(std::fabs(uvRect[2] - (640.0f / 960.0f)) < 1e-6f);
    assert(std::fabs(uvRect[3] - (480.0f / 544.0f)) < 1e-6f);
    assert(std::fabs(uvLim[2] - (639.5f / 960.0f)) < 1e-6f);
    assert(std::fabs(uvLim[3] - (479.5f / 544.0f)) < 1e-6f);

    // Bottom-up GL-style viewport: flipY = true -> v0 = +dv, dv = -dv
    EdgeAaCasUniforms eu{};
    PackEdgeAaCasUniforms(0, 0, 640, 480, 640, 480, true, 0.5f, 0.125f, 0.0625f, 8.0f, true, false, eu);
    assert(std::fabs(eu.vs_u_a[1] - 1.0f) < 1e-6f && std::fabs(eu.vs_u_a[3] + 1.0f) < 1e-6f);
    assert(std::fabs(eu.fs_u_d[1] - (1.0f / 255.0f)) < 1e-6f);

    // EdgeSmooth: the whole texture; a difference of 0.32 x the slider's threshold is where it starts, 0.05 more is full strength
    for (int strength = 1; strength <= 10; ++strength) {
        EdgeSmoothUniforms su{};
        PackEdgeSmoothUniforms(960, 544, ComputeEdgeAaThreshold(strength), su);
        assert(su.vs_u_a[0] == 0.0f && su.vs_u_a[1] == 0.0f && su.vs_u_a[2] == 1.0f && su.vs_u_a[3] == 1.0f);
        assert(std::fabs(su.vs_u_b[2] * 960.0f - 1.0f) < 1e-6f && std::fabs(su.vs_u_b[3] * 544.0f - 1.0f) < 1e-6f);
        const float start = 0.32f * ComputeEdgeAaThreshold(strength), sum = su.fs_u_a[0] + su.fs_u_a[1] + su.fs_u_a[2];
        assert(std::fabs(start * sum + su.fs_u_a[3]) < 1e-4f && std::fabs((start + 0.05f) * sum + su.fs_u_a[3] - 1.0f) < 1e-4f);
    }

    // CasSharpen packs sub-rect clamp bounds in fs_u_a (lim) and sharpness in fs_u_b.x
    CasSharpenUniforms cu{};
    PackCasSharpenUniforms(0, 0, 720, 404, 960, 544, false, 0.6f, true, cu);
    assert(std::fabs(cu.vs_u_a[1] - 0.0f) < 1e-6f && std::fabs(cu.vs_u_a[3] - (404.0f / 544.0f)) < 1e-6f);
    assert(std::fabs(cu.fs_u_a[2] - (719.5f / 960.0f)) < 1e-6f);
    assert(std::fabs(cu.fs_u_a[3] - (403.5f / 544.0f)) < 1e-6f);
    assert(std::fabs(cu.fs_u_b[0] - 0.6f) < 1e-6f);

    // EfbCopyMatrix packs mat rows 0..3 into fs_u_a..fs_u_d and add into fs_u_e
    const float shadowMat[4][4] = {
        {1, 0, 0, 0}, {1, 0, 0, 0}, {1, 0, 0, 0}, {1, 0, 0, 0}
    };
    const float zeroAdd[4] = {0, 0, 0, 0};
    EfbCopyMatrixUniforms mu{};
    PackEfbCopyMatrixUniforms(0, 0, 256, 256, 960, 544, false, shadowMat, zeroAdd, mu);
    assert(mu.fs_u_d[0] == 1.0f && mu.fs_u_d[3] == 0.0f && mu.fs_u_e[3] == 0.0f);
    return 0;
}
"""
        with tempfile.TemporaryDirectory() as td:
            driver = os.path.join(td, "test_driver.cpp")
            exe = os.path.join(td, "test_driver")
            with open(driver, "w", encoding="utf-8") as f:
                f.write(harness)
            subprocess.check_call(
                [
                    gxx,
                    "-std=c++20",
                    "-Wall",
                    "-Wextra",
                    "-Wpedantic",
                    "-Werror",
                    f"-I{GXM_EXTRAS_DIR}",
                    self.cpp_path,
                    driver,
                    "-o",
                    exe,
                ]
            )
            subprocess.check_call([exe])


if __name__ == "__main__":
    unittest.main()
