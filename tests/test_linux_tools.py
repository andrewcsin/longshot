"""The Linux builder's build tools (builder/linux/tools.sh, sourced by builder/linux/AppRun: POSIX sh, no Python), with
authored archives served as file:// links and no network: the AppImage carries none of tools.lock's linux-x64 tools. They
are found where the Longshot Launcher unpacked them (beside the builder, or in its own copy of the version), else in the
builder's toolchains folder, where the first start downloads them, checked by their size and SHA-256, and where a later
start finds them with no connection. A tool another version has is linked, not downloaded again. AppRun's --cli gets them
first and runs longshot-build, or stops with longshot-build's own error event (tools_incomplete) without them; --play and
--launch need none, and anything else is a message: the AppImage has no window.

    python -I -B tests/test_linux_tools.py
"""
import hashlib
import json
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
import zipfile

RUN_ALL_SKIP = {"windows": "the Linux builder's start (sh, links)"}

ROOT = Path(__file__).resolve().parents[1]
TAG = "v3.1.0"


def archive(path, top, files):
    """A tool's archive as scripts/tools.py pack makes it: files under top/, executable ones 0755, a link as a link"""
    with zipfile.ZipFile(path, "w") as z:
        for name, data in sorted(files.items()):
            info = zipfile.ZipInfo(top + "/" + name)
            info.create_system = 3
            if isinstance(data, tuple):   # (a link: its target)
                info.external_attr = 0o120777 << 16
                z.writestr(info, data[0])
                continue
            info.external_attr = (0o100755 if name.endswith("clang") else 0o100644) << 16
            z.writestr(info, data)
    data = Path(path).read_bytes()
    return hashlib.sha256(data).hexdigest(), len(data)


def stamp(folder, name):
    try:
        return (Path(folder) / ".tools" / name).read_text().split()[0]
    except (OSError, IndexError):
        return None


@unittest.skipUnless(sys.platform.startswith("linux") and shutil.which("unzip") and shutil.which("curl"),
                     "the Linux builder (sh, curl, unzip)")
class Tools(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(prefix="longshot-linux-tools-"))
        self.addCleanup(shutil.rmtree, self.dir, True)
        self.app = self.dir / "AppDir"   # (the mounted AppImage: read-only on a player's PC)
        self.share = self.app / "usr/share/longshot"
        (self.share / "builder/linux").mkdir(parents=True)
        (self.share / "bin").mkdir()
        shutil.copy2(ROOT / "builder/linux/AppRun", self.app / "AppRun")
        for f in ("tools.sh", "longshot-launch"):
            shutil.copy2(ROOT / "builder/linux" / f, self.share / "builder/linux" / f)
        # (longshot-build stood in for: what it was given, and the variables the tools set)
        fake = self.share / "bin/longshot-build"
        fake.write_text('#!/bin/sh\necho "longshot-build $* EMSDK=$EMSDK SDL2=${LONGSHOT_SDL2:-}"\n')
        fake.chmod(0o755)
        (self.share / "VERSION").write_text(TAG + "\n")
        self.served = self.dir / "served"
        self.served.mkdir()
        self.env = {"PATH": "/usr/bin:/bin", "HOME": str(self.dir / "home"), "LANG": "C.UTF-8",
                    "LONGSHOT_BUILDER_HOME": str(self.dir / "data"), "LONGSHOT_LAUNCHER_HOME": str(self.dir / "launcher")}
        self.write_lock(emsdk="clang 1", sdl2="sdl 1")

    def write_lock(self, **contents):
        lines = []
        self.lock = {}
        for name, text in contents.items():
            files = {"emsdk": {"upstream/bin/clang": "#!/bin/sh\n" + text, "upstream/bin/clang++": ("clang",)},
                     "sdl2": {"libSDL2-2.0.so.0": text}}[name]
            path = self.served / ("%s-%s.zip" % (name, text.replace(" ", "")))
            sha, size = archive(path, name, files)
            dest = "usr/lib/longshot/" + name
            self.lock[name] = (sha, dest)
            # (a link no server answers first: the next is tried)
            lines.append("tool %s 1 linux-x64 %s %d %s %s file:///nowhere/%s.zip file://%s"
                         % (name, sha, size, dest, name, name, path))
        lines.append("tool emsdk 1 windows-x64 %s 10 LongshotBuilder/tools/emsdk emsdk https://tools.example/w" % ("c" * 64))
        (self.share / "tools.lock").write_text("\n".join(lines) + "\n")

    def build_tools(self):
        """build_tools as AppRun runs it: its environment, then the variables it exported"""
        script = ('HERE="$1"; LONGSHOT_TOOLS="$HERE/usr/share/longshot"; . "$LONGSHOT_TOOLS/builder/linux/tools.sh"; '
                  'if build_tools; then echo "ok EMSDK=${EMSDK:-} SDL2=${LONGSHOT_SDL2:-}"; else echo "failed $tools_error"; fi')
        r = subprocess.run(["sh", "-c", script, "sh", str(self.app)], env=self.env, capture_output=True, text=True, timeout=60)
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        return r.stdout.strip(), r.stderr

    def mine(self, tag=TAG):
        return self.dir / "data/longshot/builder/toolchains" / tag

    def ok(self, root):
        return "ok EMSDK=%s SDL2=%s" % (root / "usr/lib/longshot/emsdk", root / "usr/lib/longshot/sdl2/libSDL2-2.0.so.0")

    def test_the_first_start_downloads_them_and_the_next_needs_no_connection(self):
        out, said = self.build_tools()
        mine = self.mine()
        self.assertEqual(out, self.ok(mine), said)
        self.assertTrue(os.access(mine / "usr/lib/longshot/emsdk/upstream/bin/clang", os.X_OK))
        self.assertEqual(os.readlink(mine / "usr/lib/longshot/emsdk/upstream/bin/clang++"), "clang")   # (a link stays one)
        self.assertEqual(stamp(mine, "emsdk"), self.lock["emsdk"][0])
        self.assertIn("Downloading the build tools (1 of 2, emsdk", said)
        self.assertIn("The build tools are ready", said)
        self.assertFalse(list((mine.parent / ".downloads").glob("*.zip")))   # (the archives go once unpacked)
        shutil.rmtree(self.served)   # (no connection)
        self.assertEqual(self.build_tools(), (out, ""))
        # (nothing written into the image)
        self.assertEqual(sorted(p.relative_to(self.app).as_posix() for p in self.app.rglob("*") if p.is_file()),
                         ["AppRun", "usr/share/longshot/VERSION", "usr/share/longshot/bin/longshot-build",
                          "usr/share/longshot/builder/linux/longshot-launch", "usr/share/longshot/builder/linux/tools.sh",
                          "usr/share/longshot/tools.lock"])

    def test_another_version_links_what_it_shares_and_downloads_what_changed(self):
        self.build_tools()
        old = self.mine() / "usr/lib/longshot/sdl2/libSDL2-2.0.so.0"
        (self.share / "VERSION").write_text("v3.2.0\n")
        self.write_lock(emsdk="clang 2", sdl2="sdl 1")
        out, said = self.build_tools()
        new = self.mine("v3.2.0")
        self.assertEqual(out, self.ok(new), said)
        self.assertIn("sdl2: kept from " + TAG, said)
        self.assertIn("Downloading the build tools (1 of 2, emsdk", said)
        self.assertNotIn(", sdl2,", said)
        self.assertEqual(os.stat(new / "usr/lib/longshot/sdl2/libSDL2-2.0.so.0").st_ino, os.stat(old).st_ino)
        self.assertIn("clang 2", (new / "usr/lib/longshot/emsdk/upstream/bin/clang").read_text())

    def test_the_launchers_tools_are_used_as_they_are(self):
        # (the launcher unpacked the AppImage into toolchains/<version>/ and each tool beside it, at its dest)
        for _, dest in self.lock.values():
            (self.app / dest).mkdir(parents=True)
        shutil.rmtree(self.served)
        self.assertEqual(self.build_tools()[0], self.ok(self.app))
        self.assertFalse((self.dir / "data").exists())

    def test_the_launchers_copy_of_this_version_is_used(self):
        theirs = self.dir / "launcher/toolchains" / TAG
        for _, dest in self.lock.values():
            (theirs / dest).mkdir(parents=True)
        shutil.rmtree(self.served)
        # (only once its record names the archive: a version the launcher is still unpacking has none)
        out, _ = self.build_tools()
        self.assertTrue(out.startswith("failed The build tools could not be installed"), out)
        (theirs / "toolchain.json").write_text(json.dumps({"Tag": TAG, "Parts": [{"Sha": s} for s, _ in self.lock.values()]}))
        self.assertEqual(self.build_tools()[0], self.ok(theirs))

    def test_a_download_that_differs_installs_nothing(self):
        for f in self.served.iterdir():
            f.write_bytes(b"changed on the server")
        out, _ = self.build_tools()
        self.assertTrue(out.startswith("failed The build tools could not be installed"), out)
        self.assertFalse((self.mine() / "usr/lib/longshot/emsdk").exists())
        self.assertIsNone(stamp(self.mine(), "emsdk"))

    def test_a_tool_with_another_stamp_is_installed_again(self):
        self.build_tools()
        self.write_lock(emsdk="clang 3", sdl2="sdl 1")   # (a rebuilt dev AppImage with the same name)
        out, said = self.build_tools()
        self.assertEqual(out, self.ok(self.mine()), said)
        self.assertIn("clang 3", (self.mine() / "usr/lib/longshot/emsdk/upstream/bin/clang").read_text())

    def run_app(self, *args):
        return subprocess.run([str(self.app / "AppRun"), *args], env=self.env, capture_output=True, text=True, timeout=60)

    def test_cli_runs_longshot_build_with_the_tools(self):
        r = self.run_app("--cli", "build", "--game", "/nowhere", "--json")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("longshot-build build --game /nowhere --json EMSDK=%s" % (self.mine() / "usr/lib/longshot/emsdk"),
                      r.stdout)

    def test_cli_stops_without_the_tools_with_an_error_event(self):
        shutil.rmtree(self.served)
        r = self.run_app("--cli", "build", "--game", "/nowhere", "--json")
        self.assertEqual(r.returncode, 1, r.stdout + r.stderr)
        self.assertNotIn("longshot-build", r.stdout)
        event = json.loads(r.stdout)
        self.assertEqual((event["v"], event["type"], event["code"]), (1, "error", "tools_incomplete"))
        self.assertIn("could not be installed", event["text"])
        self.assertIn("could not be installed", r.stderr)

    def test_play_needs_no_build_tool(self):
        r = self.run_app("--play", str(self.dir / "no-game"))
        self.assertEqual(r.returncode, 1)
        self.assertIn("no built game to start", r.stderr)
        self.assertNotIn("build tools", r.stderr)
        self.assertFalse((self.dir / "data").exists())

    def test_launch_plays_that_folder_with_no_build_tool(self):
        # (a game folder's longshot starts the AppImage that built it with --launch <folder>: builder/linux/longshot-folder)
        folder = self.dir / "no-game"
        folder.mkdir()
        r = self.run_app("--launch", str(folder))
        self.assertEqual(r.returncode, 1)
        self.assertIn("no built game to start", r.stderr)
        self.assertFalse((self.dir / "data").exists())

    def test_no_window_only_the_launcher_message(self):
        # (no display here: the message on stderr, no dialog. Nothing downloaded, longshot-build not run)
        for args in ((), ("--update", str(self.dir)), ("--repair",), ("--launch",)):
            r = self.run_app(*args)
            self.assertEqual(r.returncode, 1, args)
            self.assertIn("Longshot Launcher", r.stderr, args)
            self.assertIn("https://longshot.magicbean.dev/download", r.stderr, args)
            self.assertEqual(r.stdout, "", args)
        self.assertFalse((self.dir / "data").exists())


class Source(unittest.TestCase):
    def test_the_order_in_apprun_and_no_python(self):
        text = (ROOT / "builder/linux/AppRun").read_text(encoding="utf-8")
        cli = text[text.index('if [ "${1:-}" = "--cli" ]'):text.index('if [ "${1:-}" = "--play" ]')]
        self.assertLess(cli.index("build_tools ||"), cli.index('"$LONGSHOT_TOOLS/bin/longshot-build"'))
        play = text[text.index('if [ "${1:-}" = "--play" ]'):]
        self.assertNotIn("build_tools", play)
        for f in ("AppRun", "tools.sh", "longshot-launch", "longshot-folder"):
            body = (ROOT / "builder/linux" / f).read_text(encoding="utf-8")
            self.assertNotIn("python3", body, f)
            self.assertNotIn("make_game", body, f)
        self.assertFalse((ROOT / "builder/linux/linux_tools.py").exists())

    def test_the_variables_are_the_builders(self):
        # (what build-compile's options.rs reads for each tool)
        tools = (ROOT / "builder/linux/tools.sh").read_text(encoding="utf-8")
        options = (ROOT / "rust/crates/build-compile/src/options.rs").read_text(encoding="utf-8")
        for var in ("EMSDK", "LONGSHOT_SYSROOT", "LONGSHOT_FFMPEG", "LONGSHOT_SDL2", "RX_CPM"):
            self.assertIn(var, tools)
            self.assertIn('"%s"' % var, options, var)


if __name__ == "__main__":
    unittest.main()
