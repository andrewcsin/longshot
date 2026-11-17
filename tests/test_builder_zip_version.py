"""Game-free release ZIP checks through the normal isolated packaging CLI.

Run: python -I -B -m unittest discover -s tests -p test_builder_zip_version.py -v
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[1]


class BuilderZipVersionTests(unittest.TestCase):
    def check_release(self, existing_version, version="v3.0.0-rc.2"):
        with tempfile.TemporaryDirectory() as tmp:
            tmp = Path(tmp)
            package = tmp / "package"
            (package / "tools" / "data").mkdir(parents=True)
            (package / "LongshotBuilder.exe").write_bytes(b"MZ builder stub")
            (package / "tools" / "data" / "payload.bin").write_bytes(b"\x00\xffunchanged\r\n")
            # A different basename/path must not be mistaken for the generated tag.
            (package / "tools" / "data" / "version.txt").write_bytes(b"payload version\n")
            if existing_version is not None:
                (package / "tools" / "version.txt").write_bytes(existing_version)
            setup = tmp / "setup.exe"
            setup.write_bytes(b"MZ setup stub")

            def snapshot():
                return {p.relative_to(package).as_posix():
                        (p.stat().st_mode, p.stat().st_mtime_ns, p.read_bytes() if p.is_file() else None)
                        for p in package.rglob("*")}

            before = snapshot()
            expected = {"LongshotBuilder/" + name: value[2]
                        for name, value in before.items() if value[2] is not None}
            expected.update({"LongshotBuilder.exe": setup.read_bytes(),
                             "tools.lock": (ROOT / "tools.lock").read_bytes(),
                             "recomplauncher.json": (ROOT / "recomplauncher.json").read_bytes(),
                             "VERSION": (version + "\n").encode(),
                             "LongshotBuilder/tools/version.txt": (version + "\n").encode()})
            outputs = []
            for name in ("first.zip", "second.zip"):
                out = tmp / name
                result = subprocess.run(
                    [sys.executable, "-I", "-B", str(ROOT / "scripts" / "builder_package.py"),
                     "zip", str(package), version, "--setup", str(setup), "--out", str(out)],
                    cwd=ROOT, capture_output=True, timeout=30)
                self.assertEqual(result.returncode, 0, (result.stdout, result.stderr))
                self.assertEqual(result.stderr, b"")
                self.assertIn(os.fsencode(out), result.stdout)
                with zipfile.ZipFile(out) as archive:
                    self.assertEqual(len(archive.namelist()), len(set(archive.namelist())))
                    self.assertEqual(set(archive.namelist()), set(expected))
                    for path, data in expected.items():
                        self.assertEqual(archive.read(path), data, path)
                self.assertEqual(snapshot(), before, "packaging changed the input tree")
                outputs.append(out.read_bytes())
            self.assertEqual(outputs[0], outputs[1], "distinct outputs must have deterministic bytes")

    def test_supplied_release_overrides_stale_package_version(self):
        self.check_release(b"v2.0.0\n")

    def test_fresh_package_gets_supplied_release(self):
        self.check_release(None)

    def test_matching_package_version_is_preserved(self):
        self.check_release(b"v3.0.0-rc.2\n")

    def test_another_supplied_release_is_authoritative(self):
        self.check_release(b"v3.0.0-rc.2\n", version="v9.8.7+build.6")


if __name__ == "__main__":
    unittest.main()
