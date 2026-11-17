"""Extraction mapping is part of tools install reuse; authored ZIPs, no downloads.

    python -I -B tests/test_tools_stamp_mapping.py
"""
import hashlib
import importlib.util
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("tools", ROOT / "scripts/tools.py")
tools = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tools)


class Mapping(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="tools-mapping-")
        self.addCleanup(self.tmp.cleanup)
        self.dir = Path(self.tmp.name)
        self.cache = self.dir / "cache"
        self.cache.mkdir()
        archive = self.dir / "tiny.zip"
        with zipfile.ZipFile(archive, "w") as z:
            for prefix in ("a", "b"):
                info = zipfile.ZipInfo(prefix + "/tool.txt", (2026, 1, 1, 0, 0, 0))
                info.external_attr = 0o100644 << 16
                z.writestr(info, prefix.upper())
        data = archive.read_bytes()
        self.sha = hashlib.sha256(data).hexdigest()
        self.size = len(data)
        self.cached = self.cache / (self.sha + ".zip")
        self.cached.write_bytes(data)
        self.folder = self.dir / "install"
        self.lock = self.dir / "tools.lock"
        self.dest = self.folder / "tools/t"
        self.stamp = self.folder / ".tools/t"
        self.calls = []
        self.addCleanup(self.receipt)

    def receipt(self):
        target = os.environ.get("TOOLS_MAPPING_RECEIPTS")
        if target:
            Path(target).mkdir(parents=True, exist_ok=True)
            (Path(target) / (self.id() + ".json")).write_text(json.dumps(self.calls, indent=2) + "\n")

    def snapshot(self):
        return {str(p.relative_to(self.dir)): [hashlib.sha256(p.read_bytes()).hexdigest(),
                p.stat().st_mtime_ns, p.stat().st_ino, p.stat().st_mode]
                for p in self.dir.rglob("*") if p.is_file()}

    def install(self, prefix="a", dest="tools/t"):
        self.lock.write_text("tool t 1 linux-x64 %s %d %s %s https://example.invalid/not-fetched.zip\n" %
                             (self.sha, self.size, dest, prefix))
        self.assertEqual(hashlib.sha256(self.cached.read_bytes()).hexdigest(), self.sha)
        argv = [sys.executable, "-I", "-B", str(ROOT / "scripts/tools.py"), "--lock", str(self.lock),
                "install", str(self.folder), "--system", "linux-x64", "--cache", str(self.cache)]
        before = self.snapshot()
        run = subprocess.run(argv, capture_output=True, text=True, timeout=10)
        self.calls.append(dict(argv=argv, returncode=run.returncode, stdout=run.stdout, stderr=run.stderr,
                               before=before, after=self.snapshot(), stamp=self.stamp.read_text() if self.stamp.exists() else None,
                               output=(self.dest / "tool.txt").read_text() if (self.dest / "tool.txt").exists() else None))
        self.assertEqual(run.returncode, 0, run.stderr)
        self.assertEqual(run.stderr, "")
        return run.stdout

    def test_same_archive_changed_prefix_reinstalls(self):
        self.install()
        self.assertEqual((self.dest / "tool.txt").read_text(), "A")
        self.install("b")
        self.assertEqual((self.dest / "tool.txt").read_text(), "B")
        self.assertEqual(self.stamp.read_text(), "%s b tools/t\n" % self.sha)

    def test_identical_mapping_preserves_installation_and_stamp(self):
        self.install()
        (self.dest / "owned-marker").write_text("keep")
        before = self.snapshot()
        self.assertIn("there already", self.install())
        after = self.snapshot()
        # The lock is rewritten by the fixture; no installation or cache file is rewritten.
        self.assertEqual({k: v for k, v in before.items() if k != "tools.lock"},
                         {k: v for k, v in after.items() if k != "tools.lock"})

    def test_destination_is_part_of_mapping_even_when_target_exists(self):
        self.install()
        other = self.folder / "tools/other"
        other.mkdir()
        (other / "stale.txt").write_text("owned stale fixture")
        self.install(dest="tools/other")
        self.assertEqual(sorted(p.name for p in other.iterdir()), ["tool.txt"])
        self.assertEqual((other / "tool.txt").read_text(), "A")
        self.assertEqual((self.dest / "tool.txt").read_text(), "A")
        self.assertEqual(self.stamp.read_text(), "%s a tools/other\n" % self.sha)

    def test_missing_and_empty_stamps_keep_legacy_directories(self):
        for stamp in (None, "", " \n\t"):
            with self.subTest(stamp=stamp):
                shutil.rmtree(self.folder, ignore_errors=True)
                self.dest.mkdir(parents=True)
                (self.dest / "legacy.txt").write_text("keep legacy")
                if stamp is not None:
                    self.stamp.parent.mkdir()
                    self.stamp.write_text(stamp)
                before = self.snapshot()
                self.assertIn("there already", self.install("b"))
                after = self.snapshot()
                self.assertEqual({k: v for k, v in before.items() if k != "tools.lock"},
                                 {k: v for k, v in after.items() if k != "tools.lock"})
                self.assertEqual(sorted(p.name for p in self.dest.iterdir()), ["legacy.txt"])

    def test_nonempty_mismatched_stamps_reinstall(self):
        for stamp in ("broken", "%s a tools/t\n" % ("0" * 64), self.sha,
                      "%s a\n" % self.sha, "%s a tools/t extra\n" % self.sha):
            with self.subTest(stamp=stamp):
                self.install()
                (self.dest / "stale.txt").write_text("owned fixture")
                self.stamp.write_text(stamp)
                self.install()
                self.assertFalse((self.dest / "stale.txt").exists())
                self.assertEqual(self.stamp.read_text(), "%s a tools/t\n" % self.sha)

    def test_sha_only_reader_contract_is_preserved(self):
        self.install()
        self.assertEqual(tools.stamp_of(str(self.folder), "t"), self.sha)
        self.assertEqual(tools.stamp_of(str(self.folder), "t", full=True), (self.sha, "a", "tools/t"))
        self.assertIsNone(tools.stamp_of(str(self.folder), "missing"))
        self.stamp.write_text("")
        self.assertIsNone(tools.stamp_of(str(self.folder), "t"))
        self.assertIsNone(tools.stamp_of(str(self.folder), "t", full=True))


if __name__ == "__main__":
    unittest.main()
