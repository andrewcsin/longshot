"""Read-only real-CLI fault recovery; fixtures model an interrupted append, not a real crash.

python -I -B tests/test_job_queue_history.py
"""
import json
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest


SCRIPT = Path(__file__).resolve().parents[1] / "scripts" / "job_queue.py"


def record(i):
    # Same fields and JSON serialization as run()/history_append(), without running a job.
    return dict(name="history-fixture-%d" % i, mode="timing-cpu", cmd="not executed",
                cwd="owned-fixture", queued=1000 + i * 10, started=1001 + i * 10,
                ended=1003 + i * 10, waited=1.0, ran=2.0, status=0,
                noise=dict(cpu_pressure_max=0.0, load_max=0.0, builds_outside=0))


def line(rec):
    return (json.dumps(rec) + "\n").encode("utf-8")


class HistoryCLI(unittest.TestCase):
    def invoke(self, content, n=2, as_json=True):
        with tempfile.TemporaryDirectory(prefix="job-history-") as root:
            root = Path(root)
            env = {k: v for k, v in os.environ.items()
                   if not k.startswith(("LONGSHOT_", "OOT_", "XDG_"))}
            for key in ("HOME", "TMPDIR", "TMP", "TEMP", "APPDATA", "LOCALAPPDATA",
                        "XDG_CONFIG_HOME", "XDG_CACHE_HOME", "XDG_RUNTIME_DIR"):
                directory = root / key.lower()
                directory.mkdir()
                env[key] = str(directory)
            state = root / "state"
            state.mkdir()
            env["LONGSHOT_QUEUE_STATE"] = str(state)
            env["LONGSHOT_QUEUE_DIR"] = str(root / "unused-queue")
            env["LONGSHOT_QUEUE_LEGACY"] = str(root / "unused-legacy")
            history = state / "history.jsonl"
            if content is not None:
                history.write_bytes(content)
            before = {str(p.relative_to(root)): p.read_bytes()
                      for p in root.rglob("*") if p.is_file()}
            argv = [sys.executable, "-I", "-B", str(SCRIPT), "history", "-n", str(n)]
            if as_json:
                argv.append("--json")
            result = subprocess.run(argv, cwd=root, env=env, capture_output=True, timeout=10)
            after = {str(p.relative_to(root)): p.read_bytes()
                     for p in root.rglob("*") if p.is_file()}
            proof_root = os.environ.get("JOB_HISTORY_PROOFS")
            if proof_root:
                proof = Path(proof_root)
                proof.mkdir(parents=True, exist_ok=True)
                case = proof / ("%02d-" % len(list(proof.iterdir())) + self.id().split(".")[-1] + "-%s" % n)
                case.mkdir(exist_ok=True)
                (case / "stdout.raw").write_bytes(result.stdout)
                (case / "stderr.raw").write_bytes(result.stderr)
                if content is not None:
                    (case / "history.jsonl").write_bytes(content)
                (case / "execution.json").write_text(json.dumps(dict(
                    argv=argv, cwd=str(root), returncode=result.returncode,
                    file_bytes_unchanged=before == after, env_overrides={k: env[k] for k in env
                    if k in ("HOME", "TMPDIR", "TMP", "TEMP", "APPDATA", "LOCALAPPDATA")
                    or k.startswith(("XDG_", "LONGSHOT_"))}), indent=2) + "\n")
            self.assertEqual(before, after, "history must not repair files or create queue state")
            self.assertEqual(result.returncode, 0, result.stderr)
            return (json.loads(result.stdout) if as_json else result.stdout.decode(),
                    result.stderr.decode())

    def test_partial_append_preserves_last_complete_records(self):
        rows = [record(i) for i in range(1, 5)]
        content = b"".join(line(r) for r in rows[:3]) + line(rows[3])[:47]
        actual, stderr = self.invoke(content)
        with self.subTest("complete records"):
            self.assertEqual(actual, rows[1:3])
        with self.subTest("explicit corruption warning"):
            self.assertIn("warning", stderr.lower())
            self.assertIn("1 malformed history line", stderr)


    def test_all_valid_is_quiet_and_keeps_last_n_in_append_order(self):
        rows = [record(i) for i in range(1, 4)]
        content = b"".join(line(r) for r in rows)
        for n in (1, 2, 10, 0, -1):
            with self.subTest(n=n):
                actual, stderr = self.invoke(content, n=n)
                self.assertEqual(actual, rows[-n:])  # Preserve existing slicing semantics, including zero/negative.
                self.assertEqual(stderr, "")

    def test_partial_middle_does_not_hide_later_complete_record(self):
        rows = [record(i) for i in range(1, 4)]
        content = line(rows[0]) + line(record(4))[:47] + b"\n" + line(rows[1]) + line(rows[2])
        actual, stderr = self.invoke(content)
        self.assertEqual(actual, rows[1:])
        self.assertIn("1 malformed history line", stderr)

    def test_warning_counts_each_malformed_nonblank_line(self):
        rows = [record(i) for i in range(1, 4)]
        content = b"bad\n\n" + line(rows[0]) + b'{"name":\n' + line(rows[1]) + line(rows[2])
        actual, stderr = self.invoke(content)
        self.assertEqual(actual, rows[1:])
        self.assertIn("2 malformed history lines", stderr)
        self.assertEqual(len(stderr.splitlines()), 1)

    def test_empty_missing_and_blank_only_are_quiet(self):
        for content in (None, b"", b"\n  \n\t\n"):
            with self.subTest(content=content):
                actual, stderr = self.invoke(content)
                self.assertEqual(actual, [])
                self.assertEqual(stderr, "")

    def test_blank_lines_do_not_count_as_corruption(self):
        rows = [record(i) for i in range(1, 4)]
        actual, stderr = self.invoke(b"\n" + b" \n".join(line(r) for r in rows) + b"\t\n")
        self.assertEqual(actual, rows[1:])
        self.assertEqual(stderr, "")

    def test_complete_final_json_without_newline_is_preserved(self):
        rows = [record(i) for i in range(1, 4)]
        actual, stderr = self.invoke(b"".join(line(r) for r in rows).rstrip(b"\n"))
        self.assertEqual(actual, rows[1:])
        self.assertEqual(stderr, "")

    def test_text_history_also_recovers_without_warning_on_stdout(self):
        rows = [record(i) for i in range(1, 4)]
        actual, stderr = self.invoke(b"".join(line(r) for r in rows) + b'{"name":', as_json=False)
        self.assertNotIn(rows[0]["name"], actual)
        self.assertIn(rows[1]["name"], actual)
        self.assertIn(rows[2]["name"], actual)
        self.assertLess(actual.index(rows[1]["name"]), actual.index(rows[2]["name"]))
        self.assertNotIn("warning", actual)
        self.assertIn("1 malformed history line", stderr)


if __name__ == "__main__":
    unittest.main()
