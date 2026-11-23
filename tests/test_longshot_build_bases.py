"""Game-free: scripts/longshot_builder.py fetch-bases, the earlier releases a release's deltas start from. One release whose
manifest cannot be read, is not JSON, names no full file or another one, or whose full file does not download is left
out and the next taken; a release list that cannot be read leaves no bases (the release has no deltas), never a failed
release. No network: the answers are stand-ins.

    python -I -B tests/test_longshot_build_bases.py
"""
import contextlib
import importlib.util
import io
import os
from pathlib import Path
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("longshot_build_under_test", ROOT / "scripts" / "longshot_builder.py")
lb = importlib.util.module_from_spec(spec)
spec.loader.exec_module(lb)

P = "linux-x64"


def release(tag):
    full, manifest = lb.full_name(tag, P), lb.MANIFEST % (tag, P)
    return {"tag_name": tag, "assets": [{"name": full, "browser_download_url": "full:" + tag},
                                        {"name": manifest, "browser_download_url": "manifest:" + tag}]}


class FetchBases(unittest.TestCase):
    def run_it(self, answers, downloads=()):
        def read_json(url, tries=3, wait=10):
            a = answers[url]
            if isinstance(a, Exception):
                raise a
            return a

        def download(urls, dst, sha256, size, tries=1):
            if urls[0] in downloads:
                raise OSError("no answer")
            with open(dst, "wb") as f:
                f.write(b"x")

        with tempfile.TemporaryDirectory() as d:
            args = mock.Mock(out=d, keep=5, not_="nightly-9-a", channel="nightly", platform=P, api="api", repo="r")
            out = io.StringIO()
            with mock.patch.object(lb, "read_json", read_json), mock.patch.object(lb.helpers, "download", download), \
                    contextlib.redirect_stdout(out):
                self.assertEqual(lb.cmd_fetch_bases(args), 0)
            return sorted(os.listdir(d)), out.getvalue()

    def page(self, releases):
        return {"api/repos/r/releases?draft=false&limit=50&page=1": releases,
                "api/repos/r/releases?draft=false&limit=50&page=2": []}

    def test_a_bad_release_is_left_out(self):
        tags = ["nightly-%d-a" % n for n in range(8, 1, -1)]
        answers = self.page([release("nightly-9-a"), release("v3.0.0")] + [release(t) for t in tags])
        good = {"full": {"name": None, "sha256": "0" * 64, "size": 1}}
        for t in tags:
            answers["manifest:" + t] = {"full": dict(good["full"], name=lb.full_name(t, P))}
        answers["manifest:nightly-8-a"] = OSError("no answer")
        answers["manifest:nightly-7-a"] = ValueError("not JSON")
        answers["manifest:nightly-6-a"] = {"version": "nightly-6-a"}                 # (no "full")
        answers["manifest:nightly-5-a"] = {"full": dict(good["full"], name="other")}
        files, said = self.run_it(answers, downloads={"full:nightly-4-a"})
        self.assertEqual(files, [lb.full_name(t, P) for t in ("nightly-2-a", "nightly-3-a")], said)
        for t in ("nightly-8-a", "nightly-7-a", "nightly-6-a", "nightly-5-a", "nightly-4-a"):
            self.assertIn("%s left out" % t, said)

    def test_an_unreadable_list_leaves_no_bases(self):
        files, said = self.run_it({"api/repos/r/releases?draft=false&limit=50&page=1": OSError("down")})
        self.assertEqual(files, [])
        self.assertIn("0 bases", said)


if __name__ == "__main__":
    unittest.main()
