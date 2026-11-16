"""Checksum names identify one asset: reject every duplicate, even identical hashes.

Game-free, network-free checks of the real sums CLI and SHA256SUMS reader.
    python -I -B tests/test_release_manifest_names.py
"""
import hashlib
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("release", ROOT / "scripts" / "release.py")
release = importlib.util.module_from_spec(spec)
spec.loader.exec_module(release)


class ManifestNames(unittest.TestCase):
    def sums(self, *args):
        return subprocess.run([sys.executable, "-I", "-B", str(ROOT / "scripts" / "release.py"),
                               "sums", *map(str, args)], capture_output=True, text=True)

    def test_duplicate_asset_basenames_preserve_existing_output(self):
        with tempfile.TemporaryDirectory(prefix="release-names-") as directory:
            root = Path(directory)
            left, right = root / "left" / "Builder.zip", root / "right" / "Builder.zip"
            left.parent.mkdir()
            right.parent.mkdir()
            left.write_bytes(b"first builder")
            right.write_bytes(b"second builder")
            output = root / "SHA256SUMS"
            original = b"existing manifest\r\n"
            output.write_bytes(original)
            result = self.sums(left, right, "--out", output)
            self.assertNotEqual(result.returncode, 0, result.stdout + result.stderr)
            self.assertIn("duplicate SHA256SUMS name: Builder.zip", result.stderr)
            self.assertEqual(output.read_bytes(), original)

    def test_reader_rejects_duplicate_names_even_with_identical_hashes(self):
        first = hashlib.sha256(b"first").hexdigest()
        for second in (hashlib.sha256(b"second").hexdigest(), first):
            with self.subTest(second=second):
                text = "%s  Builder.zip\n%s *Builder.zip\n" % (first, second)
                with self.assertRaisesRegex(SystemExit, "duplicate SHA256SUMS name: Builder.zip"):
                    release.read_sums(text)

    def test_writer_rejects_identical_names_without_creating_output(self):
        with tempfile.TemporaryDirectory(prefix="release-names-") as directory:
            root = Path(directory)
            left, right = root / "left" / "Builder.zip", root / "right" / "Builder.zip"
            left.parent.mkdir()
            right.parent.mkdir()
            left.write_bytes(b"same")
            right.write_bytes(b"same")
            output = root / "SHA256SUMS"
            for other in (left, right):
                with self.subTest(other=other):
                    result = self.sums(left, other, "--out", output)
                    self.assertNotEqual(result.returncode, 0)
                    self.assertIn("duplicate SHA256SUMS name: Builder.zip", result.stderr)
                    self.assertFalse(output.exists())
            result = self.sums(left, right, "--out", left)
            self.assertNotEqual(result.returncode, 0)
            self.assertEqual(left.read_bytes(), b"same")

    def test_reader_keeps_malformed_line_diagnostics(self):
        digest = hashlib.sha256(b"asset").hexdigest()
        for line in ("not a checksum", digest + "  path/Builder.zip", digest + "  path\\\\Builder.zip"):
            with self.subTest(line=line):
                with self.assertRaises(SystemExit) as caught:
                    release.read_sums(line)
                self.assertIn("not a SHA256SUMS line: " + repr(line), str(caught.exception))

    def test_unique_assets_keep_sorted_output_and_skip_manifest_files(self):
        with tempfile.TemporaryDirectory(prefix="release-names-") as directory:
            root = Path(directory)
            z, a = root / "Z.zip", root / "A.zip"
            z.write_bytes(b"last")
            a.write_bytes(b"first")
            output = root / "SHA256SUMS"
            output.write_bytes(b"old manifest")
            signature = root / "SHA256SUMS.sig"
            signature.write_bytes(b"not an asset")
            result = self.sums(z, output, a, signature, "--out", output)
            self.assertEqual(result.returncode, 0, result.stderr)
            expected = "".join("%s  %s\n" % (hashlib.sha256(data).hexdigest(), name)
                               for name, data in [("A.zip", b"first"), ("Z.zip", b"last")])
            self.assertEqual(output.read_bytes(), expected.encode())
            self.assertEqual(release.read_sums(expected), {
                "A.zip": hashlib.sha256(b"first").hexdigest(),
                "Z.zip": hashlib.sha256(b"last").hexdigest()})


if __name__ == "__main__":
    os.environ.setdefault("PYTHONDONTWRITEBYTECODE", "1")
    unittest.main()
