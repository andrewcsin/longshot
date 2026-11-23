"""dev.py's build commands (scripts/devtools/build.py: base, pack, rt, game, vk, env, bases) on both systems, with no build, no network and no game: where its shared and
per-checkout folders go (the development folder, common.dev_home: $XDG_DATA_HOME/longshot-dev, %LOCALAPPDATA%\\longshot-dev,
read from the old places while they are there and the new ones are not; build-linux/ and build-windows/, which git
ignores), the build tools of tools.lock's lines for the system (the variables the builders set), the game dev.py
builds from, the renderer's name and the Windows check of its exports, the development folder's NGX SDK, the shell lines `env` prints, the
prebuilt third_party files a Windows tree gets, and the commands' options.

    python -I -B tests/test_dev_build.py
"""
import contextlib
import hashlib
import importlib.util
import io
import os
import shutil
import sys
import tempfile
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
SCRIPT = os.path.join(ROOT, "scripts", "devtools", "build.py")
sys.path.insert(0, os.path.join(ROOT, "scripts"))
from devtools import build as db, common, jobqueue, packs  # noqa: E402


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


tools = load("tools_under_test", os.path.join(ROOT, "scripts", "tools.py"))


def lock_key(system):
    with open(os.path.join(ROOT, "tools.lock"), encoding="utf-8") as f:
        lines = [l for l in f if l.startswith("tool ") and " %s " % system in l]
    return hashlib.sha1("".join(lines).encode()).hexdigest()[:12]


class OnSystem(unittest.TestCase):
    windows = False

    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="dev_build_test_")
        self.addCleanup(shutil.rmtree, self.tmp, True)
        p = mock.patch.object(common, "WINDOWS", self.windows)
        p.start()
        self.addCleanup(p.stop)
        env = {k: v for k, v in os.environ.items() if not k.startswith(("LONGSHOT_", "XDG_"))}
        env.update(XDG_CACHE_HOME=os.path.join(self.tmp, "xdg"), XDG_CONFIG_HOME=os.path.join(self.tmp, "config"),
                   XDG_DATA_HOME=os.path.join(self.tmp, "data"), LOCALAPPDATA=os.path.join(self.tmp, "local"),
                   APPDATA=os.path.join(self.tmp, "roaming"))
        e = mock.patch.dict(os.environ, env, clear=True)
        e.start()
        self.addCleanup(e.stop)


class Linux(OnSystem):
    windows = False

    def test_folders(self):
        home, x = os.path.join(self.tmp, "data", "longshot-dev"), os.path.join(self.tmp, "xdg")
        self.assertEqual(common.dev_home(), home)
        self.assertEqual(db.base_dir("0123456789abcdef"), os.path.join(home, "bases", "0123456789ab"))
        self.assertEqual(packs.store(), os.path.join(home, "store"))
        self.assertEqual(jobqueue.state_dir(dict(jobqueue.DEFAULTS)), os.path.join(home, "queue"))
        self.assertEqual(common.config_file(db.CONFIG), os.path.join(home, "config", "dev_build.json"))
        # (not migrated yet: each old place read while it is there and its new one is not)
        old = {"bases": os.path.join(x, "longshot-dev", "bases"), "queue": os.path.join(x, "longshot-queue")}
        for p in old.values():
            os.makedirs(p)
        os.makedirs(os.path.join(self.tmp, "config", "longshot"))
        with open(os.path.join(self.tmp, "config", "longshot", db.CONFIG), "w") as f:
            f.write('{"fsr": true}')
        self.assertEqual(db.base_dir("0123456789abcdef"), os.path.join(old["bases"], "0123456789ab"))
        self.assertEqual(jobqueue.state_dir(dict(jobqueue.DEFAULTS)), old["queue"])
        self.assertEqual(db.config(), {"fsr": True})
        self.assertEqual(common.dev_path("work"), os.path.join(home, "work"))   # (no old place)
        os.environ["LONGSHOT_STORE"] = "/elsewhere"
        self.assertEqual(packs.store(), "/elsewhere")
        os.environ["LONGSHOT_DEV_HOME"] = "rel/home"   # (taken as it is: the folder of bases/ and builder/, as before)
        self.assertEqual(common.dev_home(), "rel/home")
        self.assertEqual(db.base_dir("0123456789abcdef"), os.path.join("rel/home", "bases", "0123456789ab"))
        self.assertEqual(db.own_dir(), os.path.join(db.ROOT, "build-linux"))
        self.assertEqual(db.renderer_name(), "longshot_vk.so")
        self.assertEqual(db.game_roots(), [os.path.expanduser("~/Games")])

    def test_tools_lock_linux_lines(self):
        self.assertEqual(db.system(), "linux-x64")
        self.assertEqual(db.tools_lock_key(), lock_key("linux-x64"))
        self.assertEqual(db.builder_dir(), os.path.join(common.dev_home(), "builder", lock_key("linux-x64")))

    def test_toolchain_env(self):
        """tools.lock's linux-x64 tools as the variables builder/linux/tools.sh exports for longshot-build"""
        dirs = db.tool_dirs()
        for d in dirs.values():
            os.makedirs(d)
        with mock.patch.object(tools, "install") as inst, mock.patch.object(db, "tools_module", return_value=tools):
            env = db.toolchain()
        inst.assert_called_once()
        self.assertEqual(env, {"EMSDK": dirs["emsdk"], "LONGSHOT_SYSROOT": dirs["sysroot"], "LONGSHOT_FFMPEG": dirs["ffmpeg"],
                               "LONGSHOT_SDL2": os.path.join(dirs["sdl2"], "libSDL2-2.0.so.0"), "RX_CPM": dirs["cpm"]})
        with open(os.path.join(ROOT, "builder", "linux", "tools.sh"), encoding="utf-8") as f:
            sh = f.read()
        for var in env:
            self.assertIn(var, sh)

    def test_the_game(self):
        """The game: LONGSHOT_DEV_GAME, else dev_build.json's "game", else the newest .nup in ~/Games, two folders down"""
        games = os.path.join(self.tmp, "Games")
        os.makedirs(os.path.join(games, "OoT [NUP]"))
        nup = os.path.join(games, "OoT [NUP]", "game.nup")
        open(nup, "wb").close()
        with mock.patch.object(db, "game_roots", return_value=[games]):
            self.assertEqual(db.game_source({}), nup)
            dump = os.path.join(self.tmp, "dump")
            for d in ("romfs", "exefs"):
                os.makedirs(os.path.join(dump, d))
            self.assertEqual(db.game_source({"game": dump}), dump)
            os.environ["LONGSHOT_DEV_GAME"] = nup
            self.assertEqual(db.game_source({"game": dump}), nup)
            os.environ["LONGSHOT_DEV_GAME"] = self.tmp
            with self.assertRaises(SystemExit):
                db.game_source({})
            del os.environ["LONGSHOT_DEV_GAME"]
            os.remove(nup)
            with self.assertRaises(SystemExit):
                db.game_source({})

    def test_upscalers(self):
        with mock.patch.object(db, "config", return_value={}):
            self.assertEqual(db.upscalers({}), "none")
            self.assertEqual(db.upscalers({"LONGSHOT_NGX_SDK": "/sdk"}, fsr=True), "dlss,fsr4")
        with mock.patch.object(db, "config", return_value={"fsr": True}):
            self.assertEqual(db.upscalers({}), "fsr4")

    def test_ngx_and_shell(self):
        ngx, lib = db.ngx_sdk()
        self.assertEqual(ngx, os.path.join(common.dev_home(), "sdk", "ngx-linux"))   # (scripts/fetch.py dlss's default)
        self.assertEqual(lib, "libnvsdk_ngx.a")
        self.assertEqual(db.shell_line("A", "b c'd"), "export A='b c'\"'\"'d'")

    def test_vk_keeps_the_exported_jobs(self):
        """An exported LONGSHOT_JOBS goes through environment() to the build's environment (longshot-build reads it there),
        while the queue's own LONGSHOT_JOB and LONGSHOT_JOB_* are dropped: a job that kept an outer job's LONGSHOT_JOB would
        take itself for that job"""
        ran = []

        class Queued(Exception):
            pass

        def queued(name, mode, cmd, env, cwd=None):
            ran.append((cmd, env))
            raise Queued

        os.environ.update(LONGSHOT_JOB="4242", LONGSHOT_JOB_NAME="outer", LONGSHOT_JOB_MODE="build", LONGSHOT_JOBS="14")
        with mock.patch.object(db, "own_dir", return_value=self.tmp), mock.patch.object(db, "not_on_ram"), \
                mock.patch.object(db, "config", return_value={}), mock.patch.object(db, "toolchain", return_value={}), \
                mock.patch.object(db, "queued", queued), self.assertRaises(Queued):
            db.cmd_vk(mock.Mock())
        cmd, env = ran[-1]
        self.assertEqual(env.get("LONGSHOT_JOBS"), "14")
        for name in ("LONGSHOT_JOB", "LONGSHOT_JOB_NAME", "LONGSHOT_JOB_MODE"):
            self.assertNotIn(name, env)


class Windows(OnSystem):
    windows = True

    def test_folders(self):
        local = os.path.join(self.tmp, "local")
        home = os.path.normpath(os.path.join(local, "longshot-dev"))
        self.assertEqual(common.dev_home(), home)
        self.assertEqual(packs.store(), os.path.join(home, "store"))
        self.assertEqual(jobqueue.state_dir(dict(jobqueue.DEFAULTS)), os.path.join(home, "queue"))
        self.assertEqual(common.config_file(db.CONFIG), os.path.join(home, "config", "dev_build.json"))
        # (the old places, in %LOCALAPPDATA%\Longshot beside the player's and %APPDATA%\Longshot, until migrated)
        os.makedirs(os.path.join(local, "Longshot", "dev", "bases"))
        os.makedirs(os.path.join(self.tmp, "roaming", "Longshot"))
        open(os.path.join(self.tmp, "roaming", "Longshot", db.CONFIG), "w").close()
        self.assertEqual(db.base_dir("0123456789abcdef"), os.path.join(local, "Longshot", "dev", "bases", "0123456789ab"))
        self.assertEqual(common.config_file(db.CONFIG), os.path.join(self.tmp, "roaming", "Longshot", "dev_build.json"))
        self.assertEqual(db.own_dir(), os.path.join(db.ROOT, "build-windows"))
        self.assertEqual(db.renderer_name(), "longshot_vk.dll")
        self.assertIn(os.path.expanduser(os.path.join("~", "Games", "Longshot")), db.game_roots())

    def test_build_windows_ignored(self):
        with open(os.path.join(ROOT, ".gitignore"), encoding="utf-8") as f:
            self.assertIn("build-windows/", f.read().split())

    def test_tools_lock_windows_lines(self):
        self.assertEqual(db.system(), "windows-x64")
        self.assertEqual(db.tools_lock_key(), lock_key("windows-x64"))
        self.assertNotEqual(db.tools_lock_key(), lock_key("linux-x64"))
        dirs = db.tool_dirs()
        for t in tools.of_system(tools.load(), "windows-x64"):
            self.assertEqual(dirs[t.name], os.path.join(db.builder_dir(), *t.dest.split("/")))
        # (every variable the Windows builder sets comes from a tool its setup requires)
        names = list(db.TOOL_ENV["windows-x64"])
        self.assertEqual([v for v, _ in db.TOOL_ENV["windows-x64"].values()], ["LONGSHOT_MINGW", "RX_CPM"])
        self.assertTrue(set(names + ["third-party"]) <= set(tools.REQUIRED["windows-x64"]))
        self.assertNotIn("python", tools.REQUIRED["windows-x64"])
        with open(os.path.join(ROOT, "builder", "LongshotBuilder", "Runner.cs"), encoding="utf-8") as f:
            runner = f.read()
        for var in ("LONGSHOT_MINGW", "RX_CPM"):
            self.assertIn('"%s"' % var, runner)

    def test_windows_toolchain_env(self):
        dirs = db.tool_dirs()
        for d in dirs.values():
            os.makedirs(d)
        with mock.patch.object(tools, "install") as inst, mock.patch.object(db, "tools_module", return_value=tools):
            env = db.toolchain()
        inst.assert_called_once()
        self.assertEqual(env, {"LONGSHOT_MINGW": dirs["llvm-mingw"], "RX_CPM": dirs["cpm"]})

    def test_ngx_and_shell(self):
        ngx, lib = db.ngx_sdk()
        self.assertEqual(ngx, os.path.join(common.dev_home(), "sdk", "ngx-windows"))
        with open(os.path.join(ROOT, "rust", "crates", "build-compile", "src", "packages.rs"), encoding="utf-8") as f:
            self.assertIn('"%s"' % lib, f.read())
        self.assertEqual(db.shell_line("A", r"C:\x y\it's"), r"$env:A = 'C:\x y\it''s'")

    def test_prebuilt_into_the_tree(self):
        src = db.tool_dirs()["third-party"]
        for rel in db.WINDOWS_PREBUILT:
            p = os.path.join(src, *rel.split("/"))
            os.makedirs(os.path.dirname(p), exist_ok=True)
            with open(p, "wb") as f:
                f.write(b"MZ " + rel.encode())
        tree = os.path.join(self.tmp, "tree")
        with contextlib.redirect_stdout(io.StringIO()):
            db.windows_prebuilt(tree)
        for rel in db.WINDOWS_PREBUILT:
            with open(os.path.join(tree, "third_party", *rel.split("/")), "rb") as f:
                self.assertEqual(f.read(), b"MZ " + rel.encode())
            self.assertTrue(rel.endswith(".dll"))   # (git ignores *.dll: a pack or a base sees no change)
        # (the names the third-party archive holds: scripts/tools.py assemble third-party)
        with open(os.path.join(ROOT, "scripts", "tools.py"), encoding="utf-8") as f:
            text = f.read()
        for rel in db.WINDOWS_PREBUILT:
            self.assertIn(os.path.basename(rel), text)

    def test_dll_exports(self):
        text = ("\nThe Data Directory\n\nExport Table:\n DLL name: longshot_vk.dll\n Ordinal base: 1\n"
                " Ordinal      RVA  Name\n       1 0x27cf70  mkwvk_close_asked\n       2 0x27cff0  mkwvk_init\n\n"
                "The Import Tables:\n  lookup 0x1 time 0x0 fwd 0x0 name 0x2 addr 0x3\n")
        self.assertEqual(db.dll_exports(text), {"mkwvk_close_asked", "mkwvk_init"})
        self.assertEqual(db.dll_exports(text.replace("mkwvk_init", "other")), {"mkwvk_close_asked", "other"})
        with open(os.path.join(ROOT, "host", "rx_backend.c"), encoding="utf-8") as f:
            host = f.read()
        for name in db.RENDERER_EXPORTS:
            self.assertIn('GetProcAddress(m, "%s")' % name, host)


class Both(unittest.TestCase):
    def test_packs_of_a_checkout(self):
        """A base's checkout runs its own `dev.py packs`"""
        d = os.path.join("some", "checkout")
        self.assertEqual(db.packs_cmd(d, "rt", "b", "r"),
                         [sys.executable, "-I", os.path.join(d, "scripts", "dev.py"), "packs", "rt", "b", "r"])

    def test_commands(self):
        """dev.py's build commands and the few options each takes, and the `dev.py packs` command lines the Test Farm runs
        (Beanstalk: `packs base <dir> --game G --tree T [--seed S] [--upscaler U]`, `packs pack <dir> pr --tree T`,
        `packs rt <dir> <game> [pr]`), and `packs run [--tree T] -- ARGS`"""
        dev = load("dev_for_build_test", os.path.join(ROOT, "scripts", "dev.py"))
        p = dev.parser()
        for argv, func in ((["base"], db.cmd_base), (["base", "main"], db.cmd_base), (["pack"], db.cmd_pack),
                           (["rt", "--empty"], db.cmd_rt), (["game", "--quick", "--fsr"], db.cmd_game),
                           (["vk"], db.cmd_vk), (["env"], db.cmd_env), (["bases"], db.cmd_bases)):
            self.assertIs(p.parse_args(argv).func, func, argv)
        with contextlib.redirect_stderr(io.StringIO()), self.assertRaises(SystemExit):
            p.parse_args(["game", "--quick", "--timing"])   # (a -O1 build is never measured)
        a = p.parse_args(["packs", "base", "b", "--game", "g.nup", "--tree", "t", "--seed", "s", "--upscaler", "fsr4"])
        self.assertEqual((a.what, a.dir, a.game, a.tree, a.seed, a.upscaler), ("base", "b", "g.nup", "t", "s", "fsr4"))
        a = p.parse_args(["packs", "run", "--tree", "t"])
        self.assertEqual((a.what, a.tree, a.takes_command), ("run", "t", True))
        a = p.parse_args(["packs", "pack", "b", "pr", "--tree", "t"])
        self.assertEqual((a.what, a.dir, a.name, a.tree), ("pack", "b", "pr", "t"))
        for packs_given in ([], ["pr"]):
            a = p.parse_args(["packs", "rt", "b", "g"] + packs_given)
            self.assertEqual((a.what, a.dir, a.runtime, a.packs), ("rt", "b", "g", packs_given))
        self.assertEqual(p.parse_args(["packs", "warm", "b", "--run", "x {runtime}"]).run, ["x {runtime}"])
        for argv in (["base", "b", "--game", "g"], ["pack", "b", "pr"], ["rt", "b", "g"], ["warm", "b", "--run", "x"], ["run"]):
            self.assertIs(p.parse_args(["packs"] + argv).func, packs.command, argv)

    def test_no_refusal(self):
        with open(SCRIPT, encoding="utf-8") as f:
            self.assertNotIn("Linux only", f.read())

    def test_base_lock(self):
        d = tempfile.mkdtemp(prefix="dev_build_lock_")
        self.addCleanup(shutil.rmtree, d, True)
        with db.base_lock(os.path.join(d, "bases", "abc")) as l:
            self.assertTrue(l.path.endswith(os.path.join("bases", "abc.lock")))
        with db.base_lock(os.path.join(d, "bases", "abc") + os.sep):   # (again, after it was let go)
            pass

    def test_vk_is_the_renderer_alone(self):
        """`dev.py vk`: longshot-build's compile of the renderer alone (--only renderer), through `dev.py packs run`, in the
        queue's light mode"""
        ran = []

        class Queued(Exception):
            pass

        def queued(name, mode, cmd, env, cwd=None):
            ran.append((mode, cmd, env))
            raise Queued

        d = tempfile.mkdtemp(prefix="dev_build_vk_")
        self.addCleanup(shutil.rmtree, d, True)
        with mock.patch.object(db, "own_dir", return_value=d), mock.patch.object(db, "not_on_ram"), \
                mock.patch.object(db, "queued", queued), mock.patch.object(db, "config", return_value={}), \
                mock.patch.object(db, "environment", return_value={}), self.assertRaises(Queued):
            db.cmd_vk(mock.Mock())
        mode, cmd, env = ran[-1]
        self.assertEqual(mode, "light")
        self.assertEqual(cmd[:7], [sys.executable, "-I", os.path.join(db.ROOT, "scripts", "dev.py"), "packs", "run", "--",
                                   "compile"])
        self.assertEqual(cmd[cmd.index("--only") + 1], "renderer")
        self.assertEqual(env.get("RX_RELEASE"), "1")


if __name__ == "__main__":
    unittest.main()
