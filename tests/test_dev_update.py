"""`dev.py update` (scripts/devtools/update.py) with no build, no network and no game: a temporary repository stands for
upstream and a stand-in for the build writes the game folder. What is new since the folder's commit; an update that builds,
records the commit and the history and keeps the backups to three; one that is up to date builds nothing; a failed, a
stopped and an interrupted build put the folder back; --rollback; the settings remembered; --pick (only the picked
pull requests onto the folder's commit, a pick that needs one left out refused and named, every one picked = the newest);
the window's JSON list; --with (open pull requests' heads merged on top, with --pick too; one that conflicts refused and
named; an update without it leaves them out); the window's search; the forge's API from the remote's URL; --logs (logs and
crash records zipped, the minidumps and profiles left out); a launcher-built folder (bin/, the installed-file note, files a
build added) put back whole; backups and --rollback per folder; one update at a time (the lock), a check beside a running
one; recovery waiting for a stopped update's build job; the running check by the program's own path (bin/ too); the build
environment of a tree other than this checkout read from that tree's own devtools; make_game.py's command for a
folder that keeps its game files and for one that doesn't; the build handed to a newer tree's own dev.py; a dirty worktree
refused; a running game refused; recovery waiting for the stopped update's own folder's game, its child and its own
job (in the queue folder its record names); a fetch reading its own result; settings remembered only with the lock;
half-made backups never listed; #1932's backups and pending records; an explicit rollback keeping the options and
environment; a restore staged beside the live file.

    python -I -B tests/test_dev_update.py
"""
import argparse
import json
import os
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
from devtools import build, common, update  # noqa: E402

EXE = update.GAME_EXE


def git(cwd, *args):
    return subprocess.run(["git", "-C", cwd] + list(args), check=True, capture_output=True, text=True).stdout.strip()


def args(**kw):
    a = dict(game=None, remote=None, branch=None, check=False, rollback=False, gui=False, build_here=False, force=False,
             commit=None, pick=None, logs=False, list_json=False, open=False, with_=None)
    a.update(kw)
    return argparse.Namespace(**a)


class Update(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.mkdtemp(prefix="dev_update_test_")
        self.addCleanup(shutil.rmtree, self.tmp, True)
        env = {k: v for k, v in os.environ.items() if not k.startswith(("LONGSHOT_", "XDG_"))}
        env.update(LONGSHOT_DEV_HOME=os.path.join(self.tmp, "dev"), GIT_AUTHOR_NAME="t", GIT_AUTHOR_EMAIL="t@t",
                   GIT_COMMITTER_NAME="t", GIT_COMMITTER_EMAIL="t@t",
                   LONGSHOT_QUEUE_DIR=os.path.join(self.tmp, "tickets"))   # (no real queue's tickets)
        e = mock.patch.dict(os.environ, env, clear=True)
        e.start()
        self.addCleanup(e.stop)
        # (upstream: a repository with main; the checkout: a clone of it, as dev.py's ROOT)
        self.up = os.path.join(self.tmp, "upstream")
        os.makedirs(self.up)
        git(self.up, "init", "-q", "-b", "main")
        self.commit_up("first")
        self.repo = os.path.join(self.tmp, "checkout")
        subprocess.run(["git", "clone", "-q", self.up, self.repo], check=True, capture_output=True)
        p = mock.patch.object(update, "ROOT", self.repo)
        p.start()
        self.addCleanup(p.stop)
        self.game = os.path.join(self.tmp, "game")
        os.makedirs(self.game)
        self.write(EXE, "old game")
        self.write("longshot_env.txt", "RX_VK_FRAME_TRACE=1\n")
        self.builds = []
        r = mock.patch.object(update, "running_in", lambda g: False)
        r.start()
        self.addCleanup(r.stop)

    def commit_up(self, msg):
        with open(os.path.join(self.up, "f.txt"), "a") as f:
            f.write(msg + "\n")
        git(self.up, "add", "f.txt")
        git(self.up, "commit", "-q", "-m", msg)
        return git(self.up, "rev-parse", "HEAD")

    def commit_file(self, name, text, msg):
        with open(os.path.join(self.up, name), "w") as f:
            f.write(text)
        git(self.up, "add", name)
        git(self.up, "commit", "-q", "-m", msg)
        return git(self.up, "rev-parse", "HEAD")

    def tree_file(self, name):
        p = os.path.join(update.part("tree"), name)
        if not os.path.exists(p):
            return None
        with open(p) as f:
            return f.read()

    def pull(self, number, name, text, msg, base="main"):
        """An open pull request #number on upstream: a commit off base, its head at refs/pull/<number>/head"""
        git(self.up, "checkout", "-q", "-b", "pr%d" % number, base)
        sha = self.commit_file(name, text, msg)
        git(self.up, "checkout", "-q", "main")
        git(self.up, "update-ref", "refs/pull/%d/head" % number, sha)
        return sha

    def write(self, name, text):
        with open(os.path.join(self.game, name), "w", encoding="utf-8") as f:
            f.write(text)

    def read(self, name):
        with open(os.path.join(self.game, name), encoding="utf-8") as f:
            return f.read()

    def fake_build(self, rc=0, raise_=None):
        def run_build(tree, game, commit):
            self.builds.append((tree, game, commit))
            self.assertEqual(git(tree, "rev-parse", "HEAD"), commit)   # (the worktree is on the commit it builds)
            self.assertTrue(os.path.isfile(update.pending_file()))
            with open(os.path.join(game, EXE), "w", encoding="utf-8") as f:
                f.write("game " + commit[:8])
            if raise_:
                raise raise_
            return rc
        return mock.patch.object(update, "run_build", run_build)

    def test_update_records_and_keeps_three_backups(self):
        with self.fake_build():
            self.assertEqual(update.cmd_update(args(game=self.game)), 0)
            new = git(self.up, "rev-parse", "HEAD")
            self.assertEqual(self.read(EXE), "game " + new[:8])
            self.assertEqual(self.read(update.MARK), new)
            self.assertFalse(os.path.exists(update.pending_file()))
            self.assertEqual(len(update.backups(self.game)), 1)
            with open(os.path.join(update.backups(self.game)[0], "files", EXE), encoding="utf-8") as f:
                self.assertEqual(f.read(), "old game")
            # (up to date: nothing built)
            update.cmd_update(args())
            self.assertEqual(len(self.builds), 1)
            for i in range(4):
                c = self.commit_up("change %d" % i)
                update.cmd_update(args())
                self.assertEqual(self.read(update.MARK), c)
        self.assertEqual(len(self.builds), 5)
        self.assertEqual(len(update.backups(self.game)), update.KEEP)
        with open(update.part("history.md"), encoding="utf-8") as f:
            hist = f.read()
        self.assertIn("change 3", hist)
        self.assertEqual(self.read("longshot_env.txt"), "RX_VK_FRAME_TRACE=1\n")

    def test_check_lists_new_commits_and_builds_nothing(self):
        with self.fake_build():
            update.cmd_update(args(game=self.game))
            self.commit_up("second")
            self.commit_up("third")
            out = self.output(lambda: update.cmd_update(args(check=True)))
        self.assertEqual(len(self.builds), 1)
        self.assertIn("2 new commits", out)
        self.assertIn("second", out)
        self.assertIn("third", out)

    def test_force_builds_when_up_to_date(self):
        with self.fake_build():
            update.cmd_update(args(game=self.game))
            update.cmd_update(args(force=True))
        self.assertEqual(len(self.builds), 2)

    def test_failed_build_puts_the_folder_back(self):
        with self.fake_build(rc=1), self.assertRaises(SystemExit):
            update.cmd_update(args(game=self.game))
        self.assertEqual(self.read(EXE), "old game")
        self.assertFalse(os.path.exists(os.path.join(self.game, update.MARK)))
        self.assertFalse(os.path.exists(update.pending_file()))

    def test_interrupted_build_puts_the_folder_back(self):
        with self.fake_build(raise_=KeyboardInterrupt()), self.assertRaises(KeyboardInterrupt):
            update.cmd_update(args(game=self.game))
        self.assertEqual(self.read(EXE), "old game")
        self.assertFalse(os.path.exists(update.pending_file()))

    def test_stopped_update_is_put_back_by_the_next_command(self):
        bk = update.back_up(self.game, "first")
        self.write(EXE, "half built")
        with open(update.pending_file(), "w", encoding="utf-8") as f:   # (a process that is gone: pid 0 / no start)
            json.dump({"pid": 999999999, "start": 123, "backup": bk, "commit": "abc"}, f)
        update.cmd_update(args(game=self.game, check=True))
        self.assertEqual(self.read(EXE), "old game")
        self.assertFalse(os.path.exists(update.pending_file()))

    def test_running_update_is_not_put_back(self):
        bk = update.back_up(self.game, "first")
        with open(update.pending_file(), "w", encoding="utf-8") as f:   # (this process stands for an update under way)
            json.dump({"pid": os.getpid(), "start": update.procs.proc_start(os.getpid()), "backup": bk, "commit": "abc"}, f)
        self.write(EXE, "being built")
        with self.assertRaises(SystemExit):
            update.cmd_update(args(game=self.game, check=True))
        self.assertEqual(self.read(EXE), "being built")

    def test_rollback(self):
        with self.fake_build():
            update.cmd_update(args(game=self.game))
        update.cmd_update(args(rollback=True))
        self.assertEqual(self.read(EXE), "old game")
        self.assertFalse(os.path.exists(os.path.join(self.game, update.MARK)))   # (it had none before)

    def test_settings_remembered(self):
        with self.fake_build():
            update.cmd_update(args(game=self.game, branch="main"))
        c = common.read_config(build.CONFIG)
        self.assertEqual(c["update"], {"game": os.path.abspath(self.game), "remote": "origin", "branch": "main"})
        self.assertEqual(update.settings()["game"], os.path.abspath(self.game))

    def test_no_game_named(self):
        with self.assertRaises(SystemExit):
            update.cmd_update(args(check=True))

    def test_dirty_worktree_refused(self):
        with self.fake_build():
            update.cmd_update(args(game=self.game))
        with open(os.path.join(update.part("tree"), "f.txt"), "a") as f:
            f.write("edit\n")
        self.commit_up("next")
        with self.fake_build(), self.assertRaises(SystemExit):
            update.cmd_update(args())
        self.assertEqual(len(self.builds), 1)

    def test_running_game_refused(self):
        with mock.patch.object(update, "running_in", lambda g: True), self.fake_build(), self.assertRaises(SystemExit):
            update.cmd_update(args(game=self.game))
        self.assertEqual(self.builds, [])
        self.assertEqual(self.read(EXE), "old game")

    def test_build_command(self):
        tree = os.path.join(self.tmp, "tree")
        env = mock.patch.object(update, "tree_environment", lambda t: ("py", {}))
        files = mock.patch.object(build, "game_files", lambda c: ("R", "E"))
        with env, files:
            py, e, cmd = update.build_cmd(tree, self.game, "L")   # (no game files in the folder: dev.py's)
            self.assertEqual(cmd[:9], ["py", "-I", "nx2/make_game.py", "--romfs", "R", "--exefs", "E", "--out", self.game])
            self.assertEqual(e["LONGSHOT_KEEP_BUILD_FILES"], "1")
            os.makedirs(os.path.join(self.game, "romfs"))
            os.makedirs(os.path.join(self.game, ".longshot_exefs"))
            py, e, cmd = update.build_cmd(tree, self.game, "L")   # (the folder's own)
            self.assertEqual(cmd[:5], ["py", "-I", "nx2/make_game.py", "--update", self.game])
        self.assertEqual(cmd[cmd.index("--work") + 1], update.part("work"))

    def test_newer_tree_builds_with_its_own_dev_py(self):
        tree = os.path.join(self.tmp, "tree")
        os.makedirs(os.path.join(tree, "scripts", "devtools"))
        open(os.path.join(tree, "scripts", "devtools", "update.py"), "w").close()
        update.note_pending(new=True, pid=1)
        child = mock.Mock(pid=os.getpid())
        child.wait.return_value = 0
        with mock.patch.object(update.subprocess, "Popen", return_value=child) as popen:
            self.assertEqual(update.run_build(tree, self.game, "0123456789abcdef"), 0)
        cmd = popen.call_args[0][0]
        self.assertEqual(cmd[2], os.path.join(tree, "scripts", "dev.py"))
        self.assertEqual(cmd[3:], ["update", "--build-here", "--game", self.game, "--commit", "0123456789abcdef"])
        with open(update.pending_file(), encoding="utf-8") as f:   # (the child recorded before it could write)
            self.assertEqual(json.load(f)["child"], os.getpid())

    def test_running_in(self):
        os.makedirs(os.path.join(self.game, "bin"))
        with mock.patch.object(update.procs, "exes", lambda: {1: EXE, 2: "python"}):
            for path, running in ((os.path.join(self.game, EXE), True),
                                  (os.path.join(self.game, "bin", EXE), True),   # (a launcher-built folder's game)
                                  (os.path.join(self.tmp, "other", EXE), False),
                                  ("", True)):   # (unreadable: counted as running)
                with mock.patch.object(update, "exe_path", lambda pid: path):
                    self.assertEqual(self.real_running_in(self.game), running, path)
        with mock.patch.object(update.procs, "exes", lambda: {2: "python"}):
            self.assertFalse(self.real_running_in(self.game))

    def test_exe_path_of_this_process(self):
        self.assertEqual(os.path.normcase(os.path.realpath(update.exe_path(os.getpid()))),
                         os.path.normcase(os.path.realpath(sys.executable)))

    def test_pick_some(self):
        with self.fake_build():
            update.cmd_update(args(game=self.game))
            base = self.read(update.MARK)
            self.commit_file("a.txt", "a\n", "feat(x): a (#11)")
            b = self.commit_file("b.txt", "b\n", "fix(y): b (#12)")
            self.commit_file("c.txt", "c\n", "perf(z): c (#13)")
            update.cmd_update(args(pick="13,#11"))
            self.assertEqual(self.tree_file("a.txt"), "a\n")
            self.assertIsNone(self.tree_file("b.txt"))
            self.assertEqual(self.tree_file("c.txt"), "c\n")
            self.assertEqual(self.read(update.MARK), base)   # (the folder's branch commit stays; the picks beside it)
            self.assertEqual(len(json.loads(self.read(update.PICKS))), 2)
            rows = update.merged(base, b, json.loads(self.read(update.PICKS)))
            self.assertEqual([r["picked"] for r in rows], [True, False])
            # (every one picked: the newest commit itself, no picks left)
            update.cmd_update(args(pick="11,12,13"))
            self.assertEqual(self.read(update.MARK), git(self.up, "rev-parse", "HEAD"))
            self.assertFalse(os.path.exists(os.path.join(self.game, update.PICKS)))
        with open(update.part("history.md"), encoding="utf-8") as f:
            self.assertIn("with picks", f.read())

    def test_pick_that_needs_one_left_out(self):
        with self.fake_build():
            update.cmd_update(args(game=self.game))
            self.commit_file("a.txt", "one\n", "feat(x): a (#21)")
            self.commit_file("a.txt", "two\n", "fix(x): a again (#22)")
            before = len(self.builds)
            with self.assertRaises(SystemExit) as e:
                update.cmd_update(args(pick="22"))
        self.assertIn("#21", str(e.exception.code))
        self.assertEqual(len(self.builds), before)
        self.assertEqual(self.read(EXE).startswith("game "), True)   # (the folder as it was: not backed up, not built)
        self.assertEqual(update.git("status", "--porcelain", cwd=update.part("tree")), "")

    def test_pick_unknown(self):
        with self.fake_build():
            update.cmd_update(args(game=self.game))
            self.commit_file("a.txt", "a\n", "feat(x): a (#31)")
            with self.assertRaises(SystemExit):
                update.cmd_update(args(pick="99"))

    def test_list_json(self):
        with self.fake_build():
            update.cmd_update(args(game=self.game))
        self.commit_file("a.txt", "a\n", "feat(x): a (#41)")
        d = json.loads(self.output(lambda: update.cmd_update(args(list_json=True))))
        self.assertTrue(d["known"])
        self.assertEqual([(r["pr"], r["subject"]) for r in d["commits"]], [(41, "feat(x): a (#41)")])

    def test_logs(self):
        for rel, text in (("logs/longshot_log.txt", "line"), ("logs/longshot_frames.csv", "f"),
                          ("logs/profile-1/all.txt", "big"), ("bug-reports/pending/crash-1.txt", "crash"),
                          ("bug-reports/local-only/x.dmp", "private")):
            os.makedirs(os.path.dirname(os.path.join(self.game, rel)), exist_ok=True)
            self.write(rel, text)
        z = update.gather_logs(self.game)
        import zipfile
        with zipfile.ZipFile(z) as zf:
            names = [n.replace("\\", "/") for n in zf.namelist()]
            summary = zf.read("summary.txt").decode()
        for want in ("game/logs/longshot_log.txt", "game/logs/longshot_frames.csv", "game/bug-reports/pending/crash-1.txt",
                     "game/longshot_env.txt", "summary.txt"):
            self.assertIn(want, names)
        self.assertFalse([n for n in names if "local-only" in n or "profile-" in n], names)
        self.assertIn("game folder built from", summary)

    def test_with_open_pull_requests(self):
        no_forge = mock.patch.object(update, "open_prs", lambda s: ([{"pr": 51, "title": "feat: fifty-one", "author": "a",
                                                                      "sha": "", "draft": False, "mergeable": True}], ""))
        with self.fake_build(), no_forge:
            update.cmd_update(args(game=self.game))
            a = self.pull(51, "open.txt", "open\n", "feat: fifty-one")
            self.pull(52, "other.txt", "other\n", "fix: fifty-two")
            update.cmd_update(args(with_="#52, 51"))
            self.assertEqual(self.tree_file("open.txt"), "open\n")
            self.assertEqual(self.tree_file("other.txt"), "other\n")
            got = json.loads(self.read(update.OPEN))
            self.assertEqual([(o["pr"], o["sha"]) for o in got][0], (51, a))
            self.assertEqual(got[0]["title"], "feat: fifty-one")
            self.assertEqual(self.read(update.MARK), git(self.up, "rev-parse", "main"))   # (main's commit; the PRs beside it)
            d = json.loads(self.output(lambda: update.cmd_update(args(list_json=True))))
            self.assertEqual(d["open_in_build"], [51, 52])
            self.assertTrue(d["open"][0]["in_build"])
            # (an update without --with: built again, without them)
            out = self.output(lambda: update.cmd_update(args()))
            self.assertIn("left out", out)
            self.assertIsNone(self.tree_file("open.txt"))
            self.assertFalse(os.path.exists(os.path.join(self.game, update.OPEN)))
        with open(update.part("history.md"), encoding="utf-8") as f:
            self.assertIn("open #51 feat: fifty-one", f.read())

    def test_with_and_pick(self):
        with self.fake_build(), mock.patch.object(update, "open_prs", lambda s: ([], "")):
            update.cmd_update(args(game=self.game))
            base = self.read(update.MARK)
            self.commit_file("a.txt", "a\n", "feat(x): a (#61)")
            self.commit_file("b.txt", "b\n", "fix(y): b (#62)")
            self.pull(63, "c.txt", "c\n", "perf: c", base=base)   # (off the folder's commit: it brings no main commit)
            update.cmd_update(args(pick="61", with_="63"))
            self.assertEqual(self.tree_file("a.txt"), "a\n")
            self.assertIsNone(self.tree_file("b.txt"))
            self.assertEqual(self.tree_file("c.txt"), "c\n")
            self.assertEqual(len(json.loads(self.read(update.PICKS))), 1)
            self.assertEqual([o["pr"] for o in json.loads(self.read(update.OPEN))], [63])

    def test_with_that_conflicts(self):
        with self.fake_build(), mock.patch.object(update, "open_prs", lambda s: ([], "")):
            update.cmd_update(args(game=self.game))
            self.pull(71, "f.txt", "theirs\n", "fix: f")   # (f.txt, which main changes too)
            self.commit_up("main's change")
            before = len(self.builds)
            with self.assertRaises(SystemExit) as e:
                update.cmd_update(args(with_="71"))
            self.assertIn("#71", str(e.exception.code))
            self.assertIn("f.txt", str(e.exception.code))
            self.assertEqual(len(self.builds), before)
            self.assertEqual(update.git("status", "--porcelain", cwd=update.part("tree")), "")
            with self.assertRaises(SystemExit):   # (not a pull request there)
                update.cmd_update(args(with_="999"))

    def test_search(self):
        merged = {"pr": 1874, "subject": "perf(vk): faster (#1874)", "short": "abc1234"}
        opened = {"pr": 1932, "title": "WIP: feat(dev): dev.py update", "author": "GummiNaomi"}
        self.assertTrue(update.matches(merged, "187"))
        self.assertTrue(update.matches(merged, "#1874"))
        self.assertFalse(update.matches(merged, "1932"))
        self.assertTrue(update.matches(opened, " 193 "))
        self.assertTrue(update.matches(opened, "dev.py"))
        self.assertTrue(update.matches(opened, "gumminaomi"))
        self.assertTrue(update.matches(merged, ""))
        self.assertFalse(update.matches({"pr": None, "subject": "x", "short": "1234567"}, "12"))

    def test_forge_api(self):
        for url, want in (("https://git.magicbean.dev/MagicBeanDev/Longshot.git",
                           "https://git.magicbean.dev/api/v1/repos/MagicBeanDev/Longshot"),
                          ("git@git.magicbean.dev:MagicBeanDev/Longshot.git",
                           "https://git.magicbean.dev/api/v1/repos/MagicBeanDev/Longshot"),
                          ("https://github.com/someone/Longshot", "https://api.github.com/repos/someone/Longshot"),
                          ("ssh://git@example.org:2222/o/r.git", "https://example.org/api/v1/repos/o/r")):
            with mock.patch.object(update, "git", lambda *a, **k: url):
                self.assertEqual(update.forge_api({"remote": "origin"}), want, url)

    def test_launcher_folder_put_back_whole(self):
        vk = "bin/" + update._BESIDE[1]   # (longshot_vk.dll, or longshot_vk.so on Linux)
        for rel, text in (("bin/" + EXE, "old bin game"), (vk, "old renderer"),
                          (".longshot_installed.json", "old note"), ("texts/en.txt", "old text")):
            os.makedirs(os.path.dirname(os.path.join(self.game, rel)), exist_ok=True)
            self.write(rel, text)

        def run_build(tree, game, commit):   # (a finish that got half way: replaced, added, staged, then failed)
            for rel, text in (("bin/" + EXE, "new bin game"), ("bin/avcodec-61.dll", "new ffmpeg"),
                              ("bin/swscale-8.dll.new", "a first FFmpeg library staged, not swapped in"),
                              (".longshot_installed.json", "new note"), ("prompts/a.png", "new"), ("texts/en.txt", "new"),
                              ("image.bin", "new image"), (vk + ".new", "staged")):
                os.makedirs(os.path.dirname(os.path.join(game, rel)), exist_ok=True)
                with open(os.path.join(game, rel), "w", encoding="utf-8") as f:
                    f.write(text)
            return 1
        with mock.patch.object(update, "run_build", run_build), self.assertRaises(SystemExit):
            update.cmd_update(args(game=self.game))
        self.assertEqual(self.read("bin/" + EXE), "old bin game")
        self.assertEqual(self.read(vk), "old renderer")
        self.assertEqual(self.read(".longshot_installed.json"), "old note")
        self.assertEqual(self.read("texts/en.txt"), "old text")
        for gone in ("bin/avcodec-61.dll", "bin/swscale-8.dll.new", "prompts", "image.bin", vk + ".new", update.MARK):
            self.assertFalse(os.path.exists(os.path.join(self.game, gone)), gone)

    def test_backups_and_rollback_per_folder(self):
        other = os.path.join(self.tmp, "other-game")
        os.makedirs(other)
        with open(os.path.join(other, EXE), "w") as f:
            f.write("other old")
        with self.fake_build():
            update.cmd_update(args(game=self.game))
            update.cmd_update(args(game=other))
        self.assertEqual((len(update.backups(self.game)), len(update.backups(other))), (1, 1))
        update.cmd_update(args(game=self.game, rollback=True))   # (this folder's backup, not the newest of all)
        self.assertEqual(self.read(EXE), "old game")
        with open(os.path.join(other, EXE)) as f:
            self.assertTrue(f.read().startswith("game "))
        with mock.patch.object(update, "running_in", lambda g: g == other), self.assertRaises(SystemExit):
            update.cmd_update(args(game=other, rollback=True))   # (that folder's game is running)

    def test_one_update_at_a_time(self):
        with self.fake_build():
            update.cmd_update(args(game=self.game))
            self.commit_up("next")
            bk = update.back_up(self.game, "x")
            with open(update.pending_file(), "w", encoding="utf-8") as f:   # (a stopped update, its process gone)
                json.dump({"pid": 999999999, "start": 123, "backup": bk, "commit": "abc"}, f)
            with update.update_lock():   # (another update holds the lock)
                with self.assertRaises(SystemExit):
                    update.cmd_update(args())
                with self.assertRaises(SystemExit):
                    update.cmd_update(args(rollback=True))
                out = self.output(lambda: update.cmd_update(args(check=True)))   # (a check lists, recovers nothing)
                self.assertIn("1 new commits", out)
                self.assertTrue(os.path.exists(update.pending_file()))
            self.assertEqual(len(self.builds), 1)
            update.cmd_update(args(check=True))   # (the lock free: the stopped update put back)
            self.assertFalse(os.path.exists(update.pending_file()))

    def test_recovery_waits_for_the_build_job(self):
        bk = update.back_up(self.game, "first")
        self.write(EXE, "half built")
        with open(update.pending_file(), "w", encoding="utf-8") as f:
            json.dump({"pid": 999999999, "start": 123, "backup": bk, "commit": "abc"}, f)
        qdir = os.environ["LONGSHOT_QUEUE_DIR"]
        os.makedirs(qdir)
        me = {"pid": os.getpid(), "start": update.procs.proc_start(os.getpid()), "ns": update.procs.pidns()}
        with open(os.path.join(qdir, "1.json"), "w") as f:
            json.dump(dict(me, name="build-other"), f)   # (another job: no matter)
        self.assertEqual(update.build_jobs(), [])
        with open(os.path.join(qdir, "2.json"), "w") as f:
            json.dump(dict(me, name="update-abc12345"), f)   # (the stopped update's build, still alive)
        with self.assertRaises(SystemExit) as e:
            update.cmd_update(args(game=self.game, check=True))
        self.assertIn("still running", str(e.exception.code))
        self.assertEqual(self.read(EXE), "half built")
        self.assertTrue(os.path.exists(update.pending_file()))
        os.remove(os.path.join(qdir, "2.json"))
        update.cmd_update(args(game=self.game, check=True))
        self.assertEqual(self.read(EXE), "old game")

    def test_tree_environment(self):
        tree = os.path.join(self.tmp, "oldtree")
        d = os.path.join(tree, "scripts", "devtools")
        os.makedirs(d)
        for name, text in (("__init__.py", ""), ("common.py", "WINDOWS = False\n"),
                           ("build.py", "def environment():\n    print('noise')\n    return 'tree-py', {'X': 'tree'}\n")):
            with open(os.path.join(d, name), "w") as f:
                f.write(text)
        self.assertEqual(update.tree_environment(tree), ("tree-py", {"X": "tree"}))   # (its own, not this checkout's)
        with self.assertRaises(SystemExit):
            update.tree_environment(os.path.join(self.tmp, "no-devtools"))
        with mock.patch.object(build, "environment", lambda: ("here", {})), \
                mock.patch.object(build, "windows_prebuilt", lambda t: None):
            self.assertEqual(update.tree_environment(self.repo), ("here", {}))   # (this checkout: in this process)

    def test_recovery_waits_for_its_folders_game(self):
        other = os.path.join(self.tmp, "other-game")
        os.makedirs(other)
        with open(os.path.join(other, EXE), "w") as f:
            f.write("other old")
        bk = update.back_up(other, "x")
        with open(os.path.join(other, EXE), "w") as f:
            f.write("half built")
        update.note_pending(new=True, pid=999999999, start=123, backup=bk, commit="abc")
        with mock.patch.object(update, "running_in", lambda g: g == other), self.assertRaises(SystemExit) as e:
            update.cmd_update(args(game=self.game, check=True))   # (a check of this folder: the stopped one is other's)
        self.assertIn(other, str(e.exception.code))
        self.assertTrue(os.path.exists(update.pending_file()))
        with open(os.path.join(other, EXE)) as f:
            self.assertEqual(f.read(), "half built")
        update.cmd_update(args(game=self.game, check=True))   # (its game closed: put back)
        with open(os.path.join(other, EXE)) as f:
            self.assertEqual(f.read(), "other old")

    def test_recovery_waits_for_its_child_and_its_own_job(self):
        bk = update.back_up(self.game, "first")
        self.write(EXE, "half built")
        me = update.procs.proc_start(os.getpid())
        update.note_pending(new=True, pid=999999999, start=123, backup=bk, commit="abc", child=os.getpid(), child_start=me)
        with self.assertRaises(SystemExit):   # (the build's child, started by the stopped update, still alive)
            update.cmd_update(args(game=self.game, check=True))
        qdir = os.path.join(self.tmp, "other-queue")
        os.makedirs(qdir)
        with open(os.path.join(qdir, "1.json"), "w") as f:
            json.dump({"pid": os.getpid(), "start": me, "ns": update.procs.pidns(), "name": "update-abc"}, f)
        update.note_pending(new=True, pid=999999999, start=123, backup=bk, commit="abc", job="update-abc", queue=qdir)
        with self.assertRaises(SystemExit) as e:   # (its own job, in the queue folder the record names)
            update.cmd_update(args(game=self.game, check=True))
        self.assertIn("update-abc", str(e.exception.code))
        update.note_pending(new=True, pid=999999999, start=123, backup=bk, commit="abc", job="update-def", queue=qdir)
        update.cmd_update(args(game=self.game, check=True))   # (another update's job there: not this one's)
        self.assertEqual(self.read(EXE), "old game")

    def test_fetch_reads_its_own_result(self):
        git(self.up, "checkout", "-q", "-b", "other")
        other = self.commit_file("o.txt", "o\n", "on another branch")
        git(self.up, "checkout", "-q", "main")
        main = self.commit_up("later on main")
        real = update.git

        def racing(*a, **k):   # (another command's fetch of another branch lands between this fetch and its read)
            out = real(*a, **k)
            if a and a[0] == "fetch":
                real("fetch", "-q", "origin", "other")
            return out
        with mock.patch.object(update, "git", racing):
            self.assertEqual(update.fetch({"remote": "origin", "branch": "main"}), main)
        self.assertNotEqual(main, other)
        self.assertEqual(git(self.repo, "for-each-ref", "refs/dev-update"), "")   # (its private ref removed)

    def test_settings_written_only_with_the_lock(self):
        with self.fake_build():
            update.cmd_update(args(game=self.game))
        other = os.path.join(self.tmp, "other-game")
        os.makedirs(other)
        with update.update_lock():
            update.cmd_update(args(game=other, check=True))   # (a check beside a running update: read only)
            self.assertEqual(common.read_config(build.CONFIG)["update"]["game"], os.path.abspath(self.game))
            with self.assertRaises(SystemExit):
                update.cmd_update(args(game=other, rollback=True))
            self.assertEqual(common.read_config(build.CONFIG)["update"]["game"], os.path.abspath(self.game))
        update.cmd_update(args(game=other, check=True))
        self.assertEqual(common.read_config(build.CONFIG)["update"]["game"], os.path.abspath(other))

    def test_half_made_backup_never_listed(self):
        a = update.back_up(self.game, "a")
        b = update.back_up(self.game, "a")   # (the same second: still in order)
        self.assertEqual(update.backups(self.game), [b, a])
        root = update.backup_root(self.game)
        os.makedirs(os.path.join(root, ".partial-20990101-000000-x", "files"))
        os.makedirs(os.path.join(root, "20990101-000000-y"))   # (no backup.json: not complete)
        self.assertEqual(update.backups(self.game), [b, a])
        c = update.back_up(self.game, "c")
        self.assertFalse(os.path.exists(os.path.join(root, ".partial-20990101-000000-x")))
        self.assertEqual(update.backups(self.game)[0], c)

    def test_backups_from_1932(self):
        old = os.path.join(update.part("backups"), "20261120-232406-first")   # (#1932's layout)
        os.makedirs(os.path.join(old, "texts"))
        with open(os.path.join(old, "game.txt"), "w") as f:
            f.write(self.game)
        with open(os.path.join(old, EXE), "w") as f:
            f.write("1932 backup")
        with open(os.path.join(old, "texts", "en.txt"), "w") as f:
            f.write("old text")
        self.write(update.MARK, "abc")
        self.write(EXE, "half built")
        update.note_pending(new=True, pid=999999999, start=123, backup=old, commit="abc")
        update.cmd_update(args(game=self.game, check=True))   # (a stop under #1932, recovered here)
        self.assertEqual(self.read(EXE), "1932 backup")
        self.assertEqual(self.read("texts/en.txt"), "old text")
        self.assertFalse(os.path.exists(os.path.join(self.game, update.MARK)))
        self.assertEqual(update.backups(self.game), [old])   # (and listed for --rollback)

    def test_rollback_keeps_your_settings(self):
        self.write("longshot_options.ini", "vsync=on\n")
        with self.fake_build():
            update.cmd_update(args(game=self.game))
        self.write("longshot_options.ini", "vsync=off\n")   # (changed after the update)
        self.write("longshot_env.txt", "RX_VK_FRAME_TRACE=0\n")
        update.cmd_update(args(rollback=True))
        self.assertEqual(self.read(EXE), "old game")
        self.assertEqual(self.read("longshot_options.ini"), "vsync=off\n")
        self.assertEqual(self.read("longshot_env.txt"), "RX_VK_FRAME_TRACE=0\n")

        def run_build(tree, game, commit):   # (a build that changed the options, then failed: they go back)
            with open(os.path.join(game, "longshot_options.ini"), "w") as f:
                f.write("compile_shaders=all\n")
            return 1
        self.commit_up("next")
        with mock.patch.object(update, "run_build", run_build), self.assertRaises(SystemExit):
            update.cmd_update(args())
        self.assertEqual(self.read("longshot_options.ini"), "vsync=off\n")

    def test_restore_is_staged(self):
        bk = update.back_up(self.game, "x")
        self.write(EXE, "current")
        real = shutil.copy2

        def full_disk(src, dst, *a, **k):
            if dst.endswith(".restore"):
                with open(dst, "w") as f:
                    f.write("trunc")
                raise OSError(28, "No space left on device")
            return real(src, dst, *a, **k)
        with mock.patch.object(update.shutil, "copy2", full_disk), self.assertRaises(OSError):
            update.put_back(bk)
        self.assertEqual(self.read(EXE), "current")   # (the live file untouched by a failed copy)

    def test_rollback_waits_for_a_held_file_and_keeps_the_marks_true(self):
        with self.fake_build():
            update.cmd_update(args(game=self.game))
        new = self.read(update.MARK)
        real = os.replace
        held = {"n": 2}

        def briefly_held(src, dst):   # (Windows holding the just-built game for a moment, as Defender did here)
            if dst.endswith(EXE) and held["n"]:
                held["n"] -= 1
                raise PermissionError(32, "The process cannot access the file", dst)
            return real(src, dst)
        with mock.patch.object(update.os, "replace", briefly_held), mock.patch.object(update.time, "sleep", lambda s: None):
            update.cmd_update(args(rollback=True))
        self.assertEqual(self.read(EXE), "old game")
        self.assertFalse(os.path.exists(os.path.join(self.game, update.MARK)))
        # (held for good: the rollback stops with what held it, the game and its marks still the update's)
        with self.fake_build():
            update.cmd_update(args(force=True))
        built = self.read(EXE)

        def held_for_good(src, dst):
            if dst.endswith(EXE):
                raise PermissionError(32, "The process cannot access the file", dst)
            return real(src, dst)
        clock = iter(range(0, 10000, 30))
        with mock.patch.object(update.os, "replace", held_for_good), mock.patch.object(update.time, "sleep", lambda s: None), \
                mock.patch.object(update.time, "time", lambda: next(clock)), self.assertRaises(SystemExit) as e:
            update.cmd_update(args(rollback=True))
        self.assertIn(EXE, str(e.exception.code))
        self.assertEqual(self.read(EXE), built)
        self.assertEqual(self.read(update.MARK), new)   # (the marks were to go last: still the build that is there)
        self.assertFalse(os.path.exists(os.path.join(self.game, EXE + ".restore")))

    def real_running_in(self, game):
        return REAL_RUNNING_IN(game)

    def output(self, f):
        import contextlib
        import io
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf):
            f()
        return buf.getvalue()


REAL_RUNNING_IN = update.running_in

if __name__ == "__main__":
    unittest.main()
