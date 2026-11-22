"""The build tools a build finds or installs itself (scripts/tools_store.py), with authored archives and no network: the
caller's (a variable naming a folder that holds the tool: an older Longshot Launcher's, a developer's) first, then the
builder's own (carried at its dest with its stamp, or put there by a Launcher whose toolchain.json names the archive), then
the store, one folder per archive shared by every version, where a first build downloads them, checked, with progress, and
where a later one, or another version with the same archive, finds them with no connection. gc removes only what no lock
names and no build used lately. AppRun's --cli hands the build to nx2/make_game.py, whose tools stage does all this;
--play and --launch need no tool, and anything else is a message.

    python -I -B tests/test_tools_store.py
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
import time
import unittest
import zipfile

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
spec = importlib.util.spec_from_file_location("tools_store", ROOT / "scripts" / "tools_store.py")
tools_store = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tools_store)
tools = tools_store.tools
LINUX, WINDOWS = "linux-x64", "windows-x64"


def archive(path, top, files):
    """A tool's archive as scripts/tools.py pack makes it: files under top/, executable ones 0755"""
    with zipfile.ZipFile(path, "w") as z:
        for name, data in sorted(files.items()):
            info = zipfile.ZipInfo(top + "/" + name)
            info.create_system = 3
            info.external_attr = (0o100755 if name.endswith("clang") else 0o100644) << 16
            z.writestr(info, data)
    data = Path(path).read_bytes()
    return hashlib.sha256(data).hexdigest(), len(data), data


class Store(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(prefix="longshot-tools-store-"))
        self.addCleanup(shutil.rmtree, self.dir, True)
        self.data, self.asked = {}, []
        self.app = self.dir / "AppDir"   # (an installed Linux builder: ROOT is usr/share/longshot)
        self.share = self.app / "usr/share/longshot"
        self.share.mkdir(parents=True)
        self.store = self.dir / "store"
        self.env = {"LONGSHOT_TOOLS_STORE": str(self.store), "HOME": str(self.dir / "home")}
        self.write_lock(llvm="clang 1", sdl2="sdl 1")

    def write_lock(self, **contents):
        lines = []
        for name, text in contents.items():
            files = {"llvm": {"bin/clang": "#!/bin/sh\n" + text}, "sdl2": {"libSDL2-2.0.so.0": text}}[name]
            sha, size, data = archive(self.dir / ("%s-%s.zip" % (name, text.replace(" ", ""))), name, files)
            self.data["https://tools.example/" + sha] = data
            lines.append("tool %s 1 linux-x64 %s %d usr/lib/longshot/%s %s https://tools.example/%s"
                         % (name, sha, size, name, name, sha))
        lines.append("tool llvm-mingw 1 windows-x64 %s 10 LongshotBuilder/tools/llvm-mingw m https://tools.example/w" % ("c" * 64))
        (self.share / "tools.lock").write_text("\n".join(lines) + "\n")

    def lock(self):
        return tools_store.lock(str(self.share), LINUX)

    def getter(self, url):
        self.asked.append(url)
        if url not in self.data:
            raise OSError("no connection")
        return self.data[url]

    def offline(self, url):
        self.asked.append(url)
        raise OSError("no connection")

    def ensure(self, getter=None, env=None):
        said = []
        found, error = tools_store.ensure(True, str(self.share), env or self.env, LINUX,
                                          lambda text, fraction: said.append((text, fraction)), getter or self.getter)
        return found, error, said

    def test_only_this_systems_lines(self):
        self.assertEqual(sorted(t.name for t in self.lock()), ["llvm", "sdl2"])
        self.assertEqual(tools_store.installed_root(str(self.share), LINUX), str(self.app).replace("\\", "/"))
        self.assertIsNone(tools_store.installed_root(str(ROOT), LINUX))   # (a checkout carries none)

    def test_the_first_build_downloads_them_and_the_next_needs_no_connection(self):
        found, error, said = self.ensure()
        self.assertIsNone(error)
        llvm, sdl2 = self.lock()
        self.assertEqual(found, {"llvm": str(self.store / llvm.sha256), "sdl2": str(self.store / sdl2.sha256)})
        self.assertTrue(os.access(self.store / llvm.sha256 / "bin/clang", os.X_OK))
        self.assertEqual(len(self.asked), 2)
        self.assertTrue(any(text and "Downloading the build tools (1 of 2" in text for text, _ in said), said)
        self.assertEqual(said[-1], ("The build tools are ready", 1.0))
        self.assertFalse(list((self.store / ".downloads").glob("*.zip")))   # (the archives go once unpacked)
        env = tools_store.environment(found, LINUX)
        self.assertEqual(env["LONGSHOT_LLVM"], str(self.store / llvm.sha256))
        self.assertEqual(env["LONGSHOT_SDL2"], str(self.store / sdl2.sha256 / "libSDL2-2.0.so.0"))
        self.asked.clear()
        again, error, said = self.ensure(self.offline)
        self.assertEqual((again, error, self.asked, said), (found, None, [], []))
        self.assertEqual(sorted(p.name for p in self.app.rglob("*")), ["longshot", "share", "tools.lock", "usr"])

    def test_another_version_shares_what_it_has_and_downloads_what_changed(self):
        self.ensure()
        sdl = self.lock()[1]
        self.write_lock(llvm="clang 2", sdl2="sdl 1")
        self.asked.clear()
        found, error, _ = self.ensure()
        self.assertIsNone(error)
        self.assertEqual(len(self.asked), 1)   # (llvm only: SDL2 is the same archive, the same folder)
        self.assertEqual(found["sdl2"], str(self.store / sdl.sha256))
        self.assertIn("clang 2", (Path(found["llvm"]) / "bin/clang").read_text())

    def test_the_callers_are_used_as_they_are(self):
        mine = self.dir / "given-llvm"
        mine.mkdir()
        (self.dir / "given-sdl").mkdir()
        (self.dir / "given-sdl/libSDL2-2.0.so.0").write_text("")
        env = dict(self.env, LONGSHOT_LLVM=str(mine), LONGSHOT_SDL2=str(self.dir / "given-sdl/libSDL2-2.0.so.0"))
        found, error, _ = self.ensure(self.offline, env)
        self.assertEqual((found, error, self.asked), ({"llvm": str(mine), "sdl2": str(self.dir / "given-sdl")}, None, []))
        self.assertFalse(self.store.exists())

    def test_carried_with_its_stamp(self):
        for t in self.lock():   # (an offline builder: each tool at its dest, its stamp in <tools>/.tools)
            (self.app / t.dest).mkdir(parents=True)
            tools.write_stamp(str(self.share), t)
        found, error, _ = self.ensure(self.offline)
        self.assertEqual((found, error, self.asked),
                         ({t.name: str(self.app / t.dest) for t in self.lock()}, None, []))

    def test_a_dest_with_another_stamp_or_none_is_not_taken(self):
        for t in self.lock():
            (self.app / t.dest).mkdir(parents=True)
        tools.write_stamp(str(self.share), tools.Tool("llvm", "0", LINUX, "e" * 64, 1, "usr/lib/longshot/llvm", "llvm", []))
        found, error, _ = self.ensure()
        self.assertIsNone(error)
        self.assertTrue(all(f.startswith(str(self.store)) for f in found.values()), found)

    def test_an_older_launchers_tools_by_its_record(self):
        # (a Launcher from before the builder owned its tools: each at its dest, and its toolchain.json (camelCase) names it)
        for t in self.lock():
            (self.app / t.dest).mkdir(parents=True)
        # (as Core/ToolsLock.cs records a part with a prefix: the folder it was unpacked into, and its folder's name)
        (self.app / "toolchain.json").write_text(json.dumps({"format": 1, "parts": [
            {"sha": t.sha256, "dest": t.dest.rsplit("/", 1)[0], "from": t.prefix, "to": t.dest.rsplit("/", 1)[1]}
            for t in self.lock()]}))
        found, error, _ = self.ensure(self.offline)
        self.assertEqual((found, error, self.asked),
                         ({t.name: str(self.app / t.dest) for t in self.lock()}, None, []))

    def test_an_older_launchers_record_by_another_dest_is_not_taken(self):
        for t in self.lock():
            (self.app / t.dest).mkdir(parents=True)
        (self.app / "toolchain.json").write_text(json.dumps({"format": 1, "parts": [
            {"sha": t.sha256, "dest": "usr/lib/longshot", "from": t.prefix, "to": "elsewhere"} for t in self.lock()]}))
        found, error, _ = self.ensure()
        self.assertIsNone(error)
        self.assertTrue(all(f.startswith(str(self.store)) for f in found.values()), found)

    def test_tools_only_and_stamps_need_nothing_else(self):
        # (a front end's --tools-only and --stamps: no game, no --out, no work folder)
        text = (ROOT / "nx2/make_game.py").read_text(encoding="utf-8")
        main = text[text.index("def main(a=None):"):]
        self.assertLess(main.index("if a.stamps:"), main.index("os.makedirs(a.work"))
        self.assertLess(main.index("if a.tools_only:"), main.index("os.makedirs(a.work"))
        self.assertIn("a.tools_only or a.stamps):", text)   # (--prepare with no game is not an --update then)

    def test_no_connection_says_so(self):
        found, error, _ = self.ensure(self.offline)
        self.assertIn("could not be installed", error)
        self.assertEqual(found, {"llvm": None, "sdl2": None})
        self.assertFalse(list(self.store.glob("*/" + tools_store.DONE)))

    def test_gc_keeps_what_a_lock_names_or_a_build_used_lately(self):
        self.ensure()
        keep = self.dir / "keep.lock"
        keep.write_text("\n".join(l for l in (self.share / "tools.lock").read_text().splitlines() if "tool llvm " in l) + "\n")
        self.assertEqual(tools_store.gc([str(keep)], 30, self.env, LINUX), [])   # (sdl2 used just now: kept)
        sdl = self.lock()[1]
        old = time.time() - 40 * 86400
        os.utime(self.store / sdl.sha256 / tools_store.DONE, (old, old))
        self.assertEqual(tools_store.gc([str(keep)], 30, self.env, LINUX), [sdl.sha256])
        self.assertTrue((self.store / self.lock()[0].sha256).is_dir())

    def test_the_variables_are_one_table(self):
        self.assertEqual(set(tools_store.VARIABLES[WINDOWS]), {"llvm-mingw", "cpm", "sdl"})
        self.assertEqual(set(tools_store.VARIABLES[LINUX]), {"llvm", "sysroot", "ffmpeg", "sdl2", "cpm"})
        real = {s: {t.name for t in tools.of_system(tools.load(tools.LOCK), s)} for s in (WINDOWS, LINUX)}
        self.assertEqual(real, {s: set(tools_store.VARIABLES[s]) for s in real})   # (every tool of tools.lock has its variable)
        for rel in ("nx2/build.py", "nx2/make_game.py", "third_party/a64-kit/tools/toolchain.py"):
            text = (ROOT / rel).read_text(encoding="utf-8")
            for var in ("LONGSHOT_SDL_DIR",) if rel == "nx2/build.py" else ():
                self.assertIn(var, text, rel)


@unittest.skipUnless(sys.platform.startswith("linux"), "AppRun is the Linux builder's")
class AppRun(unittest.TestCase):
    """AppRun itself, in a stand-in image: its Python is this one, nx2/make_game.py prints what it was given"""

    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(prefix="longshot-apprun-"))
        self.addCleanup(shutil.rmtree, self.dir, True)
        app = self.app = self.dir / "AppDir"
        share = app / "usr/share/longshot"
        (share / "builder/linux").mkdir(parents=True)
        shutil.copy2(ROOT / "builder/linux/longshot-launch", share / "builder/linux/longshot-launch")
        shutil.copy2(ROOT / "builder/linux/AppRun", app / "AppRun")
        (app / "usr/python/bin").mkdir(parents=True)
        os.symlink(sys.executable, app / "usr/python/bin/python3")
        (share / "nx2").mkdir()
        (share / "nx2/make_game.py").write_text("import os, sys\nprint('make_game', sys.argv[1:])\n")
        self.env = {"PATH": "/usr/bin:/bin", "HOME": str(self.dir / "home"), "LANG": "C.UTF-8",
                    "LONGSHOT_TOOLS_STORE": str(self.dir / "store")}

    def run_app(self, *args):
        return subprocess.run([str(self.app / "AppRun"), *args], env=self.env, capture_output=True, text=True, timeout=60)

    def test_cli_hands_the_build_to_make_game(self):
        # (RecompLauncher's prepare: --cli --prepare --game <copy>. make_game.py's tools stage finds or fetches the tools)
        r = self.run_app("--cli", "--prepare", "--game", "/nowhere")
        self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
        self.assertIn("make_game ['--prepare', '--game', '/nowhere']", r.stdout)

    def test_play_needs_no_build_tool(self):
        r = self.run_app("--play", str(self.dir / "no-game"))
        self.assertEqual(r.returncode, 1)
        self.assertIn("no built game to start", r.stderr)
        self.assertFalse((self.dir / "store").exists())

    def test_launch_plays_that_folder_with_no_build_tool(self):
        folder = self.dir / "no-game"
        folder.mkdir()
        r = self.run_app("--launch", str(folder))
        self.assertEqual(r.returncode, 1)
        self.assertIn("no built game to start", r.stderr)
        self.assertFalse((self.dir / "store").exists())

    def test_no_window_only_the_launcher_message(self):
        for args in ((), ("--update", str(self.dir)), ("--repair",), ("--launch",)):
            r = self.run_app(*args)
            self.assertEqual(r.returncode, 1, args)
            self.assertIn("Longshot Launcher", r.stderr, args)
            self.assertIn("https://longshot.magicbean.dev/download", r.stderr, args)
            self.assertEqual(r.stdout, "", args)

    def test_apprun_installs_no_tool_itself(self):
        text = (ROOT / "builder/linux/AppRun").read_text(encoding="utf-8")
        self.assertNotIn("linux_tools", text)
        self.assertNotIn("tools_store", text)   # (make_game.py's tools stage: one place for every front end)
        self.assertFalse((ROOT / "builder/linux/linux_tools.py").exists())


if __name__ == "__main__":
    unittest.main()
