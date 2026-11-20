"""`dev.py game-tests` (scripts/devtools/gametests.py), its parts that need no game, build or queue: which mods a target holds
(a mod, a folder of mods, the repository suite tests/game-features/), the plan (the runtime, the save, the switches the game's
test mode is started with, the queue's description, the test files it runs as they are), `--dry-run`, the arguments it refuses, and the results
printed as `longshot-mod test` prints a fake-game run. The run itself is the game's (docs/dev/game-tests.md): asked for,
never made here.

    python -I -B tests/test_dev_game_tests.py
"""
import io
import json
import os
import subprocess
import sys
import tempfile
import unittest
from contextlib import redirect_stdout
from types import SimpleNamespace

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, os.path.join(ROOT, "scripts"))
from devtools import gametests  # noqa: E402

DEV = [sys.executable, "-I", "-B", os.path.join(ROOT, "scripts", "dev.py")]


def make_mod(folder, mod_id):
    os.makedirs(folder, exist_ok=True)
    with open(os.path.join(folder, "mod.json"), "w", encoding="utf-8") as f:
        json.dump({"id": mod_id, "name": mod_id, "version": "1.0.0", "api": "0.1", "runtime": "js", "entry": "main.js"}, f)
    return folder


class GameTests(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="longshot-game-tests-")
        self.dir = self.tmp.name

    def tearDown(self):
        self.tmp.cleanup()

    def test_mods_of(self):
        one = make_mod(os.path.join(self.dir, "one"), "a/one")
        self.assertEqual(gametests.mods_of(one), [one])
        suite = os.path.join(self.dir, "suite")
        b, a = make_mod(os.path.join(suite, "b"), "s/b"), make_mod(os.path.join(suite, "a"), "s/a")
        make_mod(os.path.join(suite, "_off"), "s/off")   # (a name the game's mods folder leaves off is left off here too)
        os.makedirs(os.path.join(suite, "not-a-mod"))
        self.assertEqual(gametests.mods_of(suite), [a, b])
        self.assertEqual(gametests.mods_of(os.path.join(self.dir, "none")), [])

    def test_plan(self):
        mod = make_mod(os.path.join(self.dir, "m"), "a/m")
        a = SimpleNamespace(target=mod, runtime=os.path.join(self.dir, "rt"), save="kokiri-start", window=False,
                            timeout=900)
        p = gametests.plan_of(a)
        self.assertEqual(p["mods"], [mod])
        self.assertEqual(p["env"]["HOS_MOD_TESTS"], os.path.abspath(mod))
        self.assertEqual(p["env"]["HOS_MOD_TESTS_SAVE"], "kokiri-start")
        self.assertEqual(p["env"]["HOS_MOD_TESTS_TIMEOUT"], "900")
        self.assertTrue(p["headless"], "headless unless --window")
        self.assertFalse(gametests.plan_of(SimpleNamespace(**dict(vars(a), window=True)))["headless"])
        self.assertIn("mod tests:", p["desc"])
        self.assertIn("save kokiri-start", p["desc"])
        self.assertTrue(p["folder"].endswith("-m"))
        self.assertEqual(gametests.test_files(mod), [], "no test/: no test files")
        for rel in ("test/a.test.ts", "test/deep/b.test.js", "test/c.ts", "test/.d.test.ts", "test/node_modules/e.test.ts",
                    "test/f.test.mts", "test/g.d.ts"):
            os.makedirs(os.path.dirname(os.path.join(mod, rel)), exist_ok=True)
            open(os.path.join(mod, rel), "w").close()
        self.assertEqual(gametests.test_files(mod), ["test/a.test.ts", "test/deep/b.test.js", "test/f.test.mts"],
                         "the test files the game runs as they are (nothing is built: no dist/)")
        self.assertNotIn("build:", gametests.plan_text(p), "nothing is built before a run")
        default = gametests.plan_of(SimpleNamespace(target=None, runtime=None, save="kokiri-start", window=False,
                                                    timeout=1800))
        self.assertEqual(default["target"], gametests.SUITE)

    def test_dry_run_and_refusals(self):
        mod = make_mod(os.path.join(self.dir, "m"), "a/m")
        r = subprocess.run(DEV + ["game-tests", mod, "--dry-run", "--save", "kokiri-start"], capture_output=True, text=True)
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("HOS_MOD_TESTS=%s" % mod, r.stdout)
        self.assertIn("queue: shared", r.stdout)
        self.assertIn("window: none (HOS_HEADLESS=1)", r.stdout)
        r = subprocess.run(DEV + ["game-tests", mod, "--save", "Not A Save"], capture_output=True, text=True)
        self.assertEqual(r.returncode, 2)
        self.assertIn("a repository save's name", r.stderr)
        r = subprocess.run(DEV + ["game-tests", mod, "--timeout", "5"], capture_output=True, text=True)
        self.assertEqual(r.returncode, 2)
        r = subprocess.run(DEV + ["game-tests", os.path.join(self.dir, "empty"), "--dry-run"], capture_output=True, text=True)
        self.assertEqual(r.returncode, 3)
        self.assertIn("no mod in", r.stderr)
        r = subprocess.run(DEV + ["game-tests", mod, "--runtime", os.path.join(self.dir, "no-rt")], capture_output=True,
                           text=True, env=dict(os.environ, PATH=os.environ.get("PATH", "")))
        self.assertEqual(r.returncode, 2)
        self.assertTrue("no runtime at" in r.stderr or "no node" in r.stderr, r.stderr)

    def test_suite_is_there(self):
        self.assertTrue(gametests.mods_of(gametests.SUITE), "tests/game-features/ holds no mod")

    def test_results_printed(self):
        results = {"passed": 1, "failed": 2, "skipped": 1, "mods": [
            {"mod": "a/m", "tests": [{"file": "test/a.test.ts", "name": "x", "status": "passed"},
                                     {"file": "test/a.test.ts", "name": "y", "status": "failed",
                                      "message": "AssertionError: no", "stack": "AssertionError: no\n    at y"},
                                     {"file": "test/a.test.ts", "name": "z", "status": "skipped",
                                      "message": "fake game only"}]},
            {"mod": "a/n", "error": "the mod did not start: boom", "tests": []}]}
        out = io.StringIO()
        with redirect_stdout(out):
            gametests.print_results(results)
        text = out.getvalue()
        self.assertIn("ok - test/a.test.ts: x\n", text)
        self.assertIn("not ok - test/a.test.ts: y\n    AssertionError: no\n        at y\n", text)
        self.assertIn("ok - test/a.test.ts: z # skip fake game only\n", text)
        self.assertIn("not ok - a/n: the mod did not start: boom\n", text)
        self.assertIn("1 passed, 2 failed, 1 skipped (in the game)", text)


if __name__ == "__main__":
    unittest.main()
