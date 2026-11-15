"""The game build task in mise.toml forwards every argument to nx2/make_game.py unchanged."""

import json
import os
import shutil
import subprocess
import tempfile
import tomllib
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
RUN = "python3 -I nx2/make_game.py \"$@\""


class MiseBuildTest(unittest.TestCase):

    def test_task_declaration(self):
        with (ROOT / "mise.toml").open("rb") as f:
            tasks = tomllib.load(f)["tasks"]
        build = tasks["build"]
        self.assertEqual(build["depends"], ["build-deps"])
        self.assertIn("-r requirements.txt", tasks["build-deps"]["run"])
        self.assertEqual(build["shell"], "bash -c")
        self.assertEqual(build["run"], RUN)
        self.assertIn("nx2/make_game.py", build["description"])

    @unittest.skipUnless(shutil.which("mise") and shutil.which("bash") and shutil.which("python3"),
                         "the mise build task needs mise, bash and python3")
    def test_arguments_arrive_unchanged(self):
        """Run a fake builder via mise, with no dump or real build, covering spaces and a trailing backslash."""
        with tempfile.TemporaryDirectory() as td:
            root = Path(td)
            (root / "nx2").mkdir()
            (root / "mise.toml").write_text(
                '[tasks.build]\ndescription = "argv recorder"\nshell = "bash -c"\nrun = \'%s\'\n' % RUN,
                encoding="utf-8")
            (root / "nx2" / "make_game.py").write_text(
                "import json, sys\nprint(json.dumps(sys.argv[1:]))\n", encoding="utf-8")
            expected = ["--nup", "Game [v131072] with spaces.nup", "--out", "C:\\Fake Folder\\", "--language", "en-US"]
            done = subprocess.run(["mise", "run", "--yes", "build", *expected], cwd=root, env=os.environ.copy(),
                                  text=True, stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=60)
            output = done.stdout.strip().splitlines()
            self.assertEqual(done.returncode, 0, done.stdout)
            self.assertTrue(output, "mise produced no argv to check")
            try:
                actual = json.loads(output[-1])
            except json.JSONDecodeError:
                self.fail("the fake builder did not print JSON argv: " + done.stdout)
            self.assertEqual(actual, expected)


if __name__ == "__main__":
    unittest.main()
