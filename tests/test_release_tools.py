# SPDX-License-Identifier: MIT
"""Tests for the release tools (tools/update-checksums.py, tools/check-files.py) and release metadata.

    python3 -m unittest discover -s tests -p "test_release*.py"

Set MELEE_RELEASE_FINAL=1 to also require that no {{...}} placeholder is left in the player docs and metadata.
"""
import contextlib
import hashlib
import importlib.util
import io
import json
import os
import re
import subprocess
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]


def load(name, rel):
    spec = importlib.util.spec_from_file_location(name, ROOT / rel)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


update_checksums = load("update_checksums", "tools/update-checksums.py")
check_files = load("check_files", "tools/check-files.py")


def sha(data):
    return hashlib.sha256(data).hexdigest()


class CheckFilesTest(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.dir = Path(self.tmp.name)
        (self.dir / "tools").mkdir()
        (self.dir / "Melee-HD-Vita.vpk").write_bytes(b"vpk bytes")
        (self.dir / "tools" / "x.py").write_bytes(b"print(1)\n")
        self.write_sums()

    def tearDown(self):
        self.tmp.cleanup()

    def write_sums(self, extra=""):
        lines = [f"{sha((self.dir / p).read_bytes())}  {p}\n" for p in ("Melee-HD-Vita.vpk", "tools/x.py")]
        (self.dir / "SHA256SUMS").write_text("".join(lines) + extra, encoding="utf-8")

    def test_pass(self):
        self.assertEqual(check_files.check(self.dir), (2, []))

    def test_changed_file(self):
        (self.dir / "Melee-HD-Vita.vpk").write_bytes(b"other")
        checked, problems = check_files.check(self.dir)
        self.assertEqual(checked, 1)
        self.assertEqual(problems, ["Changed or damaged: Melee-HD-Vita.vpk"])

    def test_missing_file(self):
        (self.dir / "tools" / "x.py").unlink()
        self.assertIn("Missing or not a regular file: tools/x.py", check_files.check(self.dir)[1])

    def test_missing_sums(self):
        (self.dir / "SHA256SUMS").unlink()
        self.assertEqual(check_files.check(self.dir)[0], 0)
        self.assertTrue(check_files.check(self.dir)[1])

    def test_empty_sums(self):
        (self.dir / "SHA256SUMS").write_text("\n", encoding="utf-8")
        self.assertIn("empty", check_files.check(self.dir)[1][0])

    def test_unsafe_names(self):
        for bad in ("../evil", "/abs", "a/./b", "c:\\x", "a//b"):
            self.write_sums(f"{'0' * 64}  {bad}\n")
            checked, problems = check_files.check(self.dir)
            self.assertEqual(checked, 0, bad)
            self.assertTrue(any("Unsafe filename" in p for p in problems), (bad, problems))

    def test_bad_digest_and_duplicate(self):
        self.write_sums("xyz  file\n")
        self.assertIn("Invalid checksum on line 3.", check_files.check(self.dir)[1])
        self.write_sums(f"{'0' * 64}  MELEE-HD-VITA.VPK\n")
        self.assertIn("Duplicate filename: MELEE-HD-VITA.VPK", check_files.check(self.dir)[1])

    @unittest.skipUnless(hasattr(os, "symlink"), "no symlinks")
    def test_symlink_refused(self):
        target = self.dir / "tools" / "x.py"
        target.unlink()
        try:
            os.symlink(self.dir / "Melee-HD-Vita.vpk", target)
        except OSError:
            self.skipTest("cannot create symlinks here")
        self.assertIn("Link not allowed: tools/x.py", check_files.check(self.dir)[1])

    def test_main_exit_codes(self):
        with contextlib.redirect_stdout(io.StringIO()):
            self.assertEqual(check_files.main(["--directory", str(self.dir)]), 0)
            (self.dir / "Melee-HD-Vita.vpk").write_bytes(b"other")
            self.assertEqual(check_files.main(["--directory", str(self.dir)]), 1)


class UpdateChecksumsTest(unittest.TestCase):
    def test_round_trip_with_checker(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            subprocess.run(["git", "init", "-q"], cwd=root, check=True)
            (root / "src").mkdir()
            (root / "src" / "a.c").write_text("int a;\n", encoding="utf-8")
            (root / "README.md").write_text("# hi\n", encoding="utf-8")
            (root / "SHA256SUMS").write_text("stale\n", encoding="utf-8")
            (root / "untracked.txt").write_text("not listed\n", encoding="utf-8")
            subprocess.run(["git", "add", "src/a.c", "README.md", "SHA256SUMS"], cwd=root, check=True)
            total, sources = update_checksums.update(root, "2026-12-18")
            self.assertEqual((total, sources), (3, 1))  # README.md, src/a.c, docs/SOURCE-MANIFEST.json
            sums = (root / "SHA256SUMS").read_text(encoding="utf-8")
            self.assertNotIn("SHA256SUMS", sums)
            self.assertNotIn("untracked.txt", sums)
            self.assertIn("  docs/SOURCE-MANIFEST.json\n", sums)
            manifest = json.loads((root / "docs/SOURCE-MANIFEST.json").read_text(encoding="utf-8"))
            self.assertEqual(manifest["date"], "2026-12-18")
            self.assertEqual([f["path"] for f in manifest["files"]], ["src/a.c"])
            self.assertEqual(check_files.check(root), (3, []))


PLACEHOLDER = re.compile(r"\{\{[A-Z_]+(:[^}]*)?\}\}")
PLAYER_FILES = ("README.md", "INSTALL.md", "DESKTOP-INSTALL.md", "PREPARE-GAME.md", "CONTROLS.md", "CHANGELOG.md",
                "KNOWN-ISSUES.md", "START-HERE.txt", "CREDITS.md", "THIRD_PARTY_NOTICES.md", "cboc-release.json",
                "docs/RELEASE.json", "docs/SOURCE.md", "docs/TECHNICAL.md", "docs/PRIVACY.md", "docs/CHECK-DOWNLOAD.md")


class ReleaseMetadataTest(unittest.TestCase):
    def test_metadata_agrees(self):
        cboc = json.loads((ROOT / "cboc-release.json").read_text(encoding="utf-8"))
        rel = json.loads((ROOT / "docs/RELEASE.json").read_text(encoding="utf-8"))
        self.assertRegex(cboc["version"], r"^\d+\.\d+$")
        self.assertEqual(cboc["version"], rel["version"])
        self.assertEqual(cboc["releaseId"], rel["releaseId"])
        self.assertEqual(cboc["releaseId"], "melee-v" + cboc["version"])
        self.assertEqual(cboc["titleId"], "MLHD00001")
        self.assertEqual(cboc["package"]["path"], "Melee-HD-Vita.vpk")
        self.assertEqual(cboc["package"], rel["package"])
        # vita-install.json is what CBOC Vita Installer 2.x reads (it does not know cboc-release.json's "melee-disc")
        inst = json.loads((ROOT / "vita-install.json").read_text(encoding="utf-8"))
        self.assertEqual((inst["vpk"], inst["vpkSha256"], inst["titleId"]), (cboc["package"]["path"], cboc["package"]["sha256"], cboc["titleId"]))
        self.assertEqual(inst["keep"], cboc["protectedPaths"])
        self.assertEqual((inst["needs"][0]["gameId"], inst["needs"][0]["to"]), ("GALE01", cboc["destinations"]["data"]))
        major, minor = cboc["version"].split(".")
        self.assertEqual(rel["appVer"], f"{int(major):02d}.{int(minor) * 10:02d}" if len(minor) == 1 else f"{int(major):02d}.{minor}")

    def test_player_files_exist_and_links_resolve(self):
        link = re.compile(r"\]\(((?!https?:|#|mailto:)[^)#\s]+)(#[^)]*)?\)")
        for rel in PLAYER_FILES:
            path = ROOT / rel
            self.assertTrue(path.is_file(), rel)
            if not rel.endswith(".md"):
                continue
            for target, _ in link.findall(path.read_text(encoding="utf-8")):
                self.assertTrue((path.parent / target).exists(), f"{rel}: broken link {target}")

    def test_no_internal_labels(self):
        banned = re.compile(r"vibecod|AI-assisted|MeleeHD-v1\.0|RELEASE_v1\.0|\(test\)", re.I)
        for rel in PLAYER_FILES:
            text = (ROOT / rel).read_text(encoding="utf-8")
            self.assertIsNone(banned.search(text), f"{rel}: {banned.search(text)}")

    @unittest.skipUnless(os.environ.get("MELEE_RELEASE_FINAL") == "1", "set MELEE_RELEASE_FINAL=1 before publishing")
    def test_no_placeholders_left(self):
        for rel in PLAYER_FILES:
            text = (ROOT / rel).read_text(encoding="utf-8")
            self.assertIsNone(PLACEHOLDER.search(text), f"{rel}: {PLACEHOLDER.search(text)}")


class WeakLinkTest(unittest.TestCase):
    """tools/check_weak_link.py: a placeholder in an archive that the linker took instead of the real function."""
    NM = "/w/liba.a:stub.o:00000000 W make_link\n/w/liba.a:real.o:00000000 T make_link\n/w/liba.a:main.o:00000000 T other\n"
    MAP = "Memory Configuration\n .text.make_link\n                0x81000000        0x4 /w/liba.a({0})\n                0x81000000                make_link\n"

    def run_with(self, obj):
        check = load("check_weak_link", "tools/check_weak_link.py")
        with tempfile.TemporaryDirectory() as tmp:
            path = Path(tmp) / "m.map"
            path.write_text(self.MAP.format(obj))
            old, check.sys.stdin = check.sys.stdin, io.StringIO(self.NM)
            try:
                with contextlib.redirect_stdout(io.StringIO()) as out:
                    return check.main(["x", str(path)]), out.getvalue()
            finally:
                check.sys.stdin = old

    def test_placeholder_found(self):
        rc, out = self.run_with("stub.o")
        self.assertEqual(rc, 1)
        self.assertIn("make_link is the placeholder", out)

    def test_real_function_passes(self):
        self.assertEqual(self.run_with("real.o")[0], 0)


if __name__ == "__main__":
    unittest.main()
