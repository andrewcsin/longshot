"""scripts/pr_builders.py: the pull requests' builders as the publish job makes them (each json the run's, each program
split into parts the forge's tunnel takes, the parts its bytes again) and the builder releases pruned (the newest of
each open pull request and branch; a closed pull request's after 7 days; nothing else touched). No forge.

    python -I -B tests/test_pr_builders.py
"""
import datetime
import hashlib
import importlib.util
import json
from pathlib import Path
import tempfile
import unittest

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("pr_builders_under_test", ROOT / "scripts" / "pr_builders.py")
pb = importlib.util.module_from_spec(spec)
spec.loader.exec_module(pb)

C = "0123456789abcdef0123456789abcdef01234567"
NOW = datetime.datetime(2026, 12, 1, tzinfo=datetime.timezone.utc)


def artifacts(d, **change):
    for platform, file in pb.PLATFORMS.items():
        data = ("program for %s " % platform).encode() * 50
        Path(d, file).write_bytes(data)
        meta = {"v": 1, "commit": C, "version": "pr-7-01234567", "platform": platform, "file": file, "protocol": 2,
                "sha256": hashlib.sha256(data).hexdigest(), "size": len(data), "pr": 7, "ref": "refs/pull/7/head"}
        meta.update(change.get(platform, {}))
        Path(d, "builder-%s.json" % platform).write_text(json.dumps(meta))


class Publish(unittest.TestCase):
    def test_split_parts_are_the_file(self):
        with tempfile.TemporaryDirectory() as d:
            f = Path(d, "x")
            f.write_bytes(bytes(range(256)) * 10)
            out = Path(d, "out")
            out.mkdir()
            parts = pb.split(str(f), str(out), size=1000)
            self.assertEqual([p["name"] for p in parts], ["x.part00", "x.part01", "x.part02"])
            self.assertEqual(b"".join(Path(out, p["name"]).read_bytes() for p in parts), f.read_bytes())
            self.assertTrue(all(p["sha256"] == hashlib.sha256(Path(out, p["name"]).read_bytes()).hexdigest() for p in parts))
            exact = Path(d, "y")
            exact.write_bytes(b"a" * 2000)
            self.assertEqual([p["size"] for p in pb.split(str(exact), str(out), size=1000)], [1000, 1000])

    def test_prepare_names_the_parts_in_each_json(self):
        with tempfile.TemporaryDirectory() as d:
            artifacts(d)
            out = Path(d, "out")
            out.mkdir()
            files = pb.prepare(d, str(out), C, "pr-7-01234567", "refs/pull/7/head", 7)
            self.assertIn("builder-linux-x64.json", files)
            meta = json.loads(Path(out, "builder-windows-x64.json").read_text())
            self.assertEqual(meta["parts"][0]["name"], "longshot-builder-windows-x64.exe.part00")
            whole = b"".join(Path(out, p["name"]).read_bytes() for p in meta["parts"])
            self.assertEqual(hashlib.sha256(whole).hexdigest(), meta["sha256"])

    def test_a_json_not_the_run_s_is_refused(self):
        for change in ({"commit": "f" * 40}, {"version": "pr-8-01234567"}, {"pr": 8}, {"sha256": "0" * 64},
                       {"size": 1}, {"ref": "refs/heads/main"}, {"platform": "linux-x64"}):
            with self.subTest(change=change), tempfile.TemporaryDirectory() as d:
                artifacts(d, **{"windows-x64": change})
                out = Path(d, "out")
                out.mkdir()
                with self.assertRaises(SystemExit):
                    pb.prepare(d, str(out), C, "pr-7-01234567", "refs/pull/7/head", 7)


def rel(id, commit, name, created):
    return {"id": id, "tag_name": "builder-" + commit, "name": name, "created_at": created}


class Prune(unittest.TestCase):
    def test_the_newest_of_each_open_pull_request_and_branch(self):
        a, b, c, d = "a" * 40, "b" * 40, "c" * 40, "d" * 40
        rels = [rel(1, a, "pr-7-aaaaaaaa", "2026-11-01T00:00:00Z"), rel(2, b, "pr-7-bbbbbbbb", "2026-11-02T00:00:00Z"),
                rel(3, c, "mod-api-cccccccc", "2026-11-01T00:00:00Z"), rel(4, d, "mod-api-dddddddd", "2026-11-03T00:00:00Z"),
                {"id": 5, "tag_name": "nightly-70-aaaaaaaa", "name": "nightly-70-aaaaaaaa", "created_at": "2026-01-01T00:00:00Z"},
                rel(6, a, "something else", "2026-01-01T00:00:00Z")]
        gone = [r["id"] for r in pb.prune_choice(rels, {7: {"state": "open"}}, NOW)]
        self.assertEqual(sorted(gone), [1, 3])

    def test_a_closed_pull_request_s_after_7_days(self):
        a = "a" * 40
        rels = [rel(1, a, "pr-7-aaaaaaaa", "2026-11-01T00:00:00Z")]
        recent = {7: {"state": "closed", "closed_at": "2026-11-28T00:00:00Z"}}
        old = {7: {"state": "closed", "closed_at": "2026-11-20T00:00:00Z"}}
        self.assertEqual(pb.prune_choice(rels, recent, NOW), [])
        self.assertEqual([r["id"] for r in pb.prune_choice(rels, old, NOW)], [1])
        self.assertEqual([r["id"] for r in pb.prune_choice(rels, {7: None}, NOW)], [1], "no such pull request")

    def test_a_name_that_does_not_match_its_tag_is_left(self):
        rels = [rel(1, "a" * 40, "pr-7-bbbbbbbb", "2026-11-01T00:00:00Z")]
        self.assertEqual(pb.prune_choice(rels, {7: None}, NOW), [])


if __name__ == "__main__":
    unittest.main()
