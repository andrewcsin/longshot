"""The offline builders: each release's Windows zip and Linux AppImage once more with every build tool inside, so nothing is
downloaded on the player's PC.

Windows: scripts/builder_package.py zip --offline puts each of tools.lock's windows-x64 archives in the zip as
tools/<sha256>.zip, and builder/setup/setup.c unpacks a tool from there when the archive's SHA-256 is its line's. Linux:
scripts/linux/appimage.sh copies each linux-x64 tool to its dest in the AppDir, where builder/linux/linux_tools.py looks
first. The release workflow ships both. No game data, no network: tools.fetch is a stand-in here.
python -I -B tests/test_offline_builder.py
"""
import contextlib
import importlib.util
import io
import shutil
import sys
import tempfile
import unittest
import zipfile
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]


def module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec)
    sys.path.insert(0, str(path.parent))
    try:
        spec.loader.exec_module(m)
    finally:
        sys.path.pop(0)
    return m


class Offline(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(prefix="offline-builder-"))
        self.addCleanup(shutil.rmtree, self.dir, True)
        self.package = module("builder_package_offline", ROOT / "scripts" / "builder_package.py")

    def make(self, offline):
        pkg = self.dir / "package"
        (pkg / "tools").mkdir(parents=True, exist_ok=True)
        (pkg / "LongshotBuilder.exe").write_bytes(b"MZ builder")
        (self.dir / "setup.exe").write_bytes(b"MZ setup")
        out = self.dir / ("offline.zip" if offline else "online.zip")
        fetched = []

        def fetch(tool, cache):
            fetched.append(tool.name)
            path = self.dir / (tool.sha256 + ".zip")
            path.write_bytes(tool.name.encode())
            return str(path)
        with mock.patch.object(self.package.tools, "fetch", side_effect=fetch), contextlib.redirect_stdout(io.StringIO()):
            self.package.make_zip(str(pkg), "v3.9.0-test", str(self.dir / "setup.exe"), str(out),
                                  str(self.dir / "cache") if offline else None)
        with zipfile.ZipFile(out) as z:
            return set(z.namelist()), fetched, {n: z.read(n) for n in z.namelist() if n.startswith("tools/")}

    def test_the_windows_zip_carries_every_tool_by_its_sha256(self):
        lock = [t for t in self.package.tools.of_system(self.package.tools.load(), "windows-x64")]
        names, fetched, carried = self.make(True)
        self.assertEqual(sorted(fetched), sorted(t.name for t in lock))
        self.assertEqual(set(carried), {"tools/%s.zip" % t.sha256 for t in lock})
        for t in lock:
            self.assertEqual(carried["tools/%s.zip" % t.sha256], t.name.encode())
        self.assertIn("tools.lock", names)
        online, fetched, none = self.make(False)
        self.assertEqual((fetched, none), ([], {}))
        self.assertEqual(names - online, set(carried))

    def test_the_setup_takes_a_carried_archive(self):
        setup = (ROOT / "builder" / "setup" / "setup.c").read_text(encoding="utf-8")
        self.assertIn('wcscpy(slash + 1, L"tools");', setup)   # (tools\ beside the setup)
        at = setup.index("if (!ready && g_bundled[0])")
        self.assertIn("file_sha256(bundled, have) && !strcmp(have, p->sha)", setup[at:at + 600])   # (only by its checksum)
        self.assertLess(at, setup.index("Downloading part %d of %d"))

    def test_the_linux_appimage_holds_every_tool_at_its_dest(self):
        appimage = (ROOT / "scripts" / "linux" / "appimage.sh").read_text(encoding="utf-8")
        self.assertIn('OFF=$B/Longshot-$VERSION-offline-x86_64.AppImage', appimage)
        self.assertIn('tools.of_system(tools.load(), "linux-x64")', appimage)
        self.assertIn('cp -a "$TOOLS/$d" "$APPDIR/$d"', appimage)
        tools_py = (ROOT / "builder" / "linux" / "linux_tools.py").read_text(encoding="utf-8")
        self.assertIn("if own and os.path.isdir(_at(own, tool)):", tools_py)   # (the builder's own first)

    def test_the_release_ships_both(self):
        release = (ROOT / ".forgejo" / "workflows" / "release.yml").read_text(encoding="utf-8")
        self.assertIn('files/Longshot-$TAG-offline-x86_64.AppImage', release)
        self.assertIn('files/LongshotBuilder-$TAG-windows-x64-offline.zip', release)
        windows = (ROOT / ".forgejo" / "workflows" / "build-windows.yml").read_text(encoding="utf-8")
        self.assertIn('--offline "$RUNNER_TEMP/tools-cache" --out "dist/LongshotBuilder-$TAG-windows-x64-offline.zip"', windows)


if __name__ == "__main__":
    unittest.main()
