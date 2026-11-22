"""tests/run_all.py's --jobs default counts the memory free to the runner as well as its CPUs: the smallest of the
process's cgroup v2 limit, the RAM available now and the total, then one check per 2 GiB after 4 GiB kept for the OS and
the desktop, at most eight and at least two. With no memory readable at all it is the CPU count, capped at eight.

The rule is checked from the numbers it is given (no check is started, nothing is compiled), so it holds on any PC. The
reserve and the cgroup read are not padding: an 8 GiB systemd scope in which the earlier estimate chose seven checks was
OOM-killed in 8 seconds, and seven compiling checks exceed 8 GiB.

python -I -B tests/test_run_all_default_jobs.py
"""
import importlib.util
import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("run_all", ROOT / "tests" / "run_all.py")
run_all = importlib.util.module_from_spec(spec)
spec.loader.exec_module(run_all)

GIB = 1 << 30
THIS_PC = 16664219648   # (32 threads in 15.5 GiB: the PC whose 32-at-once run swapped)


class DefaultJobs(unittest.TestCase):
    def test_memory_sets_the_count(self):
        # (16 GiB to spend with the 4 GiB reserve: two GiB a check, so six, not the eight 16 GiB alone would allow)
        self.assertEqual(run_all.default_jobs(cpus=32, memory=16 * GIB), 6)
        # (the cap, not the 30 the memory would allow)
        self.assertEqual(run_all.default_jobs(cpus=32, memory=64 * GIB), 8)
        # (the CPUs win when there are fewer of them than the memory allows)
        self.assertEqual(run_all.default_jobs(cpus=4, memory=64 * GIB), 4)
        # (8 GiB: 4 GiB after the reserve, so two)
        self.assertEqual(run_all.default_jobs(cpus=8, memory=8 * GIB), 2)
        # (the floor: two checks, however little there is; and 2 GiB a check rounds down)
        self.assertEqual(run_all.default_jobs(cpus=32, memory=2 * GIB), 2)
        self.assertEqual(run_all.default_jobs(cpus=32, memory=10 * GIB), 3)
        # (this PC's total, 15.5 GiB: 11.5 GiB after the reserve, so five)
        self.assertEqual(run_all.default_jobs(cpus=32, memory=THIS_PC), 5)
        # (a run of one CPU is one check)
        self.assertEqual(run_all.default_jobs(cpus=1, memory=64 * GIB), 1)

    def test_a_cgroup_limit_is_the_budget(self):
        # (an 8 GiB systemd scope on this 15.5 GiB PC: the host's free RAM is not the limit the checks hit)
        with mock.patch.object(run_all, "cgroup_limit", return_value=8 * GIB), \
                mock.patch.object(run_all, "available_memory", return_value=9 * GIB), \
                mock.patch.object(run_all, "total_memory", return_value=THIS_PC):
            self.assertEqual(run_all.memory_budget(), 8 * GIB)
            self.assertEqual(run_all.default_jobs(cpus=32), 2)   # (4 GiB after the reserve)

    def test_available_memory_is_the_budget(self):
        # (32 GiB of RAM but 5 GiB free: eight compiling checks would take the desktop's memory)
        with mock.patch.object(run_all, "cgroup_limit", return_value=None), \
                mock.patch.object(run_all, "available_memory", return_value=5 * GIB), \
                mock.patch.object(run_all, "total_memory", return_value=32 * GIB):
            self.assertEqual(run_all.memory_budget(), 5 * GIB)
            self.assertEqual(run_all.default_jobs(cpus=32), 2)

    def test_cgroup_limit_is_the_tightest_level(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            (root / "user.slice" / "run-1.scope").mkdir(parents=True)
            (root / "user.slice" / "run-1.scope" / "memory.max").write_text("8589934592\n", encoding="ascii")   # 8 GiB
            (root / "user.slice" / "memory.max").write_text("max\n", encoding="ascii")
            (root / "memory.max").write_text("4294967296\n", encoding="ascii")   # (the root, tighter: 4 GiB)
            entry = root / "cgroup"
            entry.write_text("0::/user.slice/run-1.scope\n", encoding="ascii")
            with mock.patch.object(run_all, "CGROUP_ROOT", str(root)), \
                    mock.patch.object(run_all, "CGROUP_ENTRY", str(entry)):
                self.assertEqual(run_all.cgroup_limit(), 4 * GIB)
            (root / "memory.max").write_text("max\n", encoding="ascii")
            with mock.patch.object(run_all, "CGROUP_ROOT", str(root)), \
                    mock.patch.object(run_all, "CGROUP_ENTRY", str(entry)):
                self.assertEqual(run_all.cgroup_limit(), 8 * GIB)

    def test_unknown_memory_is_the_cpu_count_capped(self):
        # (a 12-core Mac must not pick 12: the cap holds when nothing can be read)
        self.assertEqual(run_all.default_jobs(cpus=32, memory=None), 8)
        self.assertEqual(run_all.default_jobs(cpus=12, memory=None), 8)
        self.assertEqual(run_all.default_jobs(cpus=4, memory=None), 4)
        self.assertEqual(run_all.default_jobs(cpus=1, memory=None), 1)

    def test_a_passed_jobs_wins(self):
        for given in (1, 3, 32, 0):
            self.assertEqual(run_all.check_jobs(given, cpus=32, memory=16 * GIB), given)
        # (nothing passed: the memory-aware default)
        self.assertEqual(run_all.check_jobs(None, cpus=32, memory=16 * GIB), 6)
        self.assertEqual(run_all.check_jobs(None, cpus=8, memory=8 * GIB), 2)

    def test_the_parser_leaves_the_default_to_the_rule(self):
        # (a default of os.cpu_count() in argparse would bypass default_jobs: --jobs unset must stay None until main asks)
        self.assertIsNone(run_all.parser().parse_args([]).jobs)
        self.assertEqual(run_all.parser().parse_args(["--jobs", "3"]).jobs, 3)

    def test_this_pc(self):
        total = run_all.total_memory()
        if total is not None:
            self.assertGreater(total, 0)
        budget = run_all.memory_budget()
        if budget is not None:
            self.assertGreater(budget, 0)
            self.assertLessEqual(budget, total or budget)
        if os.path.isdir("/sys/fs/cgroup"):
            limit = run_all.cgroup_limit()
            self.assertTrue(limit is None or limit > 0)
        jobs = run_all.default_jobs()
        self.assertGreaterEqual(jobs, 1)
        self.assertLessEqual(jobs, run_all.JOBS_CAP)


if __name__ == "__main__":
    unittest.main(verbosity=1)
