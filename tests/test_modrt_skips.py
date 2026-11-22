"""Game-free: the script runtime's two fixture checks, tests/test_modrt.py and tests/test_mod_tests_runner.py, never pass
without running. What each says it needs (tests/run_all.py reads it): the C compiler from $CC ({cc}), and a skip on
Windows with its reason, so the runner's table shows it skipped there rather than passed. Run by hand where it cannot run
(a compiler that is not there; on Windows) a check says why and exits 2, not 0; and test_modrt.py --require-ts with no
TypeScript compiler archive (the game's host/ts library) stops before it builds anything, so a CI run that is meant to
check TypeScript loading cannot quietly leave it out. No compiler is run here.

    python -I tests/test_modrt_skips.py
"""
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "tests"))
import run_all  # noqa: E402

CHECKS = ("tests/test_modrt.py", "tests/test_mod_tests_runner.py")


def run(rel, *args, env=None):
    clean = {k: v for k, v in os.environ.items() if k not in ("CC", "LONGSHOT_TS_A")}
    return subprocess.run([sys.executable, "-I", str(ROOT / rel)] + list(args), capture_output=True, text=True,
                          env=dict(clean, **(env or {})), timeout=120)


class Skips(unittest.TestCase):
    def test_declared(self):
        for rel in CHECKS:
            d = run_all.read_declarations(str(ROOT / rel), rel, {"cc": "gcc"})
            self.assertIn("{cc}", d["args"], "%s: its compiler is not $CC's" % rel)
            self.assertTrue(d["skip"].get("windows"), "%s: no reason it is skipped on Windows" % rel)

    def test_not_run_is_not_a_pass(self):
        for rel in CHECKS:
            r = run(rel, "--cc", "no-such-compiler-here")
            self.assertEqual(r.returncode, 2, "%s: exited %d without running: %s" % (rel, r.returncode, r.stdout + r.stderr))
            self.assertIn("not run", r.stdout + r.stderr, rel)

    @unittest.skipIf(os.name == "nt", "the checks are skipped on Windows (test_not_run_is_not_a_pass covers it there)")
    def test_cc_from_the_environment(self):
        for rel in CHECKS:
            r = run(rel, env={"CC": "no-such-cc-named-by-CC"})
            self.assertIn("no-such-cc-named-by-CC", r.stdout + r.stderr, "%s: $CC was not the compiler" % rel)
            self.assertEqual(r.returncode, 2, rel)

    @unittest.skipIf(os.name == "nt", "the checks are skipped on Windows (test_not_run_is_not_a_pass covers it there)")
    def test_require_ts(self):
        with tempfile.TemporaryDirectory(prefix="longshot-modrt-skips-") as d:
            missing = os.path.join(d, "liblongshot_ts.a")
            # (a compiler that is there, so only the archive is missing: sys.executable stands in, never run as one)
            r = run("tests/test_modrt.py", "--cc", sys.executable, "--require-ts", "--ts-lib", missing)
            self.assertEqual(r.returncode, 2, r.stdout + r.stderr)
            self.assertIn("TypeScript", r.stdout + r.stderr)
            r = run("tests/test_modrt.py", "--cc", sys.executable, "--require-ts", env={"LONGSHOT_TS_A": missing})
            self.assertEqual(r.returncode, 2, "LONGSHOT_TS_A does not name the archive: " + r.stdout + r.stderr)


if __name__ == "__main__":
    unittest.main()
