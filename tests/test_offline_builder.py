"""The offline builders, and the Python every Windows zip carries: each release's Windows zip and Linux AppImage once more with
every build tool inside, so nothing is downloaded on the player's PC.

scripts/builder_package.py zip unpacks the builder's Python (builder/windows/python.lock) at LongshotBuilder/tools/python, and
with --offline each of tools.lock's windows-x64 tools at its dest, each stamped in LongshotBuilder/tools/.tools. Linux:
scripts/linux/appimage.sh copies each linux-x64 tool to its dest in the AppDir, stamped in usr/share/longshot/.tools. Either
way the build's tools stage (scripts/tools_store.py) takes a stamped tool as it is. The release workflow ships both. No game
data, no network: tools.fetch is a stand-in here.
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


def tool_zip(path, tool):
    """An archive as tools.py pack makes it: a file under the tool's prefix"""
    lead = "" if tool.prefix == "-" else tool.prefix + "/"
    with zipfile.ZipFile(path, "w") as z:
        z.writestr(lead + "bin/%s.txt" % tool.name, tool.name)
    return str(path)


class Offline(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(prefix="offline-builder-"))
        self.addCleanup(shutil.rmtree, self.dir, True)
        self.package = module("builder_package_offline", ROOT / "scripts" / "builder_package.py")
        self.tools = self.package.tools

    def make(self, offline):
        pkg = self.dir / "package"
        (pkg / "tools").mkdir(parents=True, exist_ok=True)
        (pkg / "LongshotBuilder.exe").write_bytes(b"MZ builder")
        (self.dir / "setup.exe").write_bytes(b"MZ setup")
        out = self.dir / ("offline.zip" if offline else "online.zip")
        fetched = []

        def fetch(tool, cache):
            fetched.append(tool.name)
            return tool_zip(self.dir / (tool.sha256 + ".zip"), tool)
        with mock.patch.object(self.tools, "fetch", side_effect=fetch), contextlib.redirect_stdout(io.StringIO()):
            self.package.make_zip(str(pkg), "v3.9.0-test", str(self.dir / "setup.exe"), str(out), offline, str(self.dir / "cache"))
        with zipfile.ZipFile(out) as z:
            z.extractall(self.dir / out.stem)
            return set(z.namelist()), fetched

    def lines(self):
        return self.tools.of_system(self.tools.load(), "windows-x64")

    def test_every_zip_carries_the_builders_python(self):
        names, fetched = self.make(False)
        py = self.tools.named(self.tools.load(self.tools.PACKAGE_LOCK), "python")
        self.assertEqual(fetched, ["python"])
        self.assertIn("LongshotBuilder/tools/python/bin/python.txt", names)
        self.assertIn("LongshotBuilder/tools/.tools/python", names)
        self.assertEqual(py.dest, "LongshotBuilder/tools/python")
        self.assertNotIn("python", [t.name for t in self.lines()])   # (not one of tools.lock's: an older Launcher never adds one)
        for n in ("tools.lock", "LongshotBuilder/tools/tools.lock", "LongshotBuilder/tools/builder.json"):
            self.assertIn(n, names)
        self.assertFalse([n for n in names if n.startswith("tools/")])   # (no archives beside the setup any more)

    def test_the_offline_zip_carries_every_tool_at_its_dest(self):
        names, fetched = self.make(True)
        self.assertEqual(sorted(fetched), sorted(["python"] + [t.name for t in self.lines()]))
        for t in self.lines():
            self.assertIn("%s/bin/%s.txt" % (t.dest, t.name), names)
            self.assertIn("LongshotBuilder/tools/.tools/" + t.name, names)
        # (and the build's tools stage takes each from there, nothing downloaded)
        sys.path.insert(0, str(ROOT / "scripts"))
        try:
            import tools_store
        finally:
            sys.path.pop(0)
        root = self.dir / "offline" / "LongshotBuilder" / "tools"
        env = {"LONGSHOT_TOOLS_STORE": str(self.dir / "empty-store")}
        for t in self.lines():
            self.assertEqual(tools_store.find(t, str(root), env, "windows-x64"),
                             (str(self.dir / "offline" / t.dest), "builder"), t.name)

    def test_the_setup_downloads_nothing(self):
        setup = (ROOT / "builder" / "setup" / "setup.c").read_text(encoding="utf-8")
        for gone in ("WinHttp", "reuse_part", "g_bundled", "tar.exe", "parts.txt"):
            self.assertNotIn(gone, setup)
        # (an offline zip over the online one of the same version: copied again, as the installed one lacks its tools)
        self.assertIn("!builder_ready(exe) || !carries_all(g_app, install)", setup)

    def test_the_linux_appimage_holds_every_tool_at_its_dest(self):
        appimage = (ROOT / "scripts" / "linux" / "appimage.sh").read_text(encoding="utf-8")
        self.assertIn('OFF=$B/Longshot-$VERSION-offline-x86_64.AppImage', appimage)
        self.assertIn('tools.of_system(tools.load(), "linux-x64")', appimage)
        self.assertIn('cp -a "$TOOLS/$d" "$APPDIR/$d"', appimage)
        self.assertIn('cp "$TOOLS/.tools/$n" "$T/.tools/$n"', appimage)   # (stamped: tools_store's carried)
        self.assertIn('builder.json', appimage)

    def test_the_release_ships_both(self):
        release = (ROOT / ".forgejo" / "workflows" / "release.yml").read_text(encoding="utf-8")
        self.assertIn('files/Longshot-$TAG-offline-x86_64.AppImage', release)
        self.assertIn('files/LongshotBuilder-$TAG-windows-x64-offline.zip', release)
        windows = (ROOT / ".forgejo" / "workflows" / "build-windows.yml").read_text(encoding="utf-8")
        self.assertIn('--offline --cache "$RUNNER_TEMP/tools-cache" --out "dist/LongshotBuilder-$TAG-windows-x64-offline.zip"', windows)


if __name__ == "__main__":
    unittest.main()
