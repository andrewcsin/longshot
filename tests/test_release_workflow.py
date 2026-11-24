"""Game-free checks of the release's workflows (.forgejo/workflows/release.yml, build-linux.yml, build-windows.yml;
docs/dev/reference/releases.md): the jobs on the deploy runner, which opens the sealed secrets, compile no Rust and run no
program the checkout builds, and give each secret to the steps that use it only; the jobs that make the release's files
restore no cache and upload them before any build check runs; the version is decided before tools.lock is read; and
scripts/ci_tools_publish.py refuses an archive that is not its tools.lock line's before it uploads anything. Reads the
files, runs nothing over the network.

Run with: python -I tests/test_release_workflow.py
"""
import contextlib
import hashlib
import importlib.util
import io
import os
from pathlib import Path
import re
import shutil
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
WORKFLOWS = ROOT / ".forgejo" / "workflows"


def text(name):
    return (WORKFLOWS / name).read_text(encoding="utf-8")


def jobs(workflow):
    """{job id: its text} of a workflow's jobs: block"""
    body = workflow[workflow.index("\njobs:\n"):]
    starts = [(m.start(), m.group(1)) for m in re.finditer(r"^  ([a-z][a-z0-9-]*):\n", body, re.M)]
    return {name: body[at:(starts[i + 1][0] if i + 1 < len(starts) else len(body))] for i, (at, name) in enumerate(starts)}


def job_env(job):
    """The job's own env: block (not a step's)"""
    m = re.search(r"^    env:\n((?:      .*\n)+)", job, re.M)
    return m.group(1) if m else ""


def module(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    m = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(m)
    return m


class ReleaseWorkflowTests(unittest.TestCase):
    def test_the_deploy_runner_builds_nothing(self):
        release = jobs(text("release.yml"))
        for name in ("publish", "tools-publish"):
            job = release[name]
            with self.subTest(name):
                self.assertIn("runs-on: deploy", job)
                self.assertNotIn("cargo", job)
                self.assertNotIn("ci_rust.sh", job)
                self.assertNotIn("target/debug", job)
                self.assertNotIn("longshot-builder dev", job)
                # (the secrets in the steps that open or use them, not the job's env, which every step sees)
                env = job_env(job)
                self.assertNotIn("secrets.", env)
                self.assertNotIn("forgejo.token", env)
                self.assertNotIn("RELEASE_TOKEN", env)
        self.assertIn("python3 -I scripts/ci_tools_publish.py made --lock tools.lock", release["tools-publish"])

    def test_the_builds_restore_no_cache_and_upload_before_the_checks(self):
        for name, artifact in (("build-linux.yml", "longshot-builder-linux"), ("build-windows.yml", "longshot-builder-windows")):
            workflow = text(name)
            with self.subTest(name):
                self.assertNotIn("actions/cache", workflow)
                upload = workflow.index("name: " + artifact)
                for made in ("dev release files", "dev release recomplauncher"):
                    self.assertLess(workflow.index(made), upload)
                # (every build check after the upload: what it runs can't change what ships)
                for check in re.finditer(r"compile --only renderer", workflow):
                    if name == "build-linux.yml":
                        self.assertGreater(check.start(), upload)
        # (the Windows back end's job runs beside the package job in the same run: it uploads nothing)
        vulkan = jobs(text("build-windows.yml"))["vulkan"]
        self.assertNotIn("upload-artifact", vulkan)

    def test_the_version_comes_first(self):
        version = jobs(text("release.yml"))["version"]
        name = version.index("      - id: name\n")
        for step in ("- name: longshot-builder for the tools", "- name: The tools"):
            at = version.index(step)
            self.assertLess(name, at)
            self.assertTrue(version[at:].split("\n      - ")[0].count("if: steps.name.outputs.tag != ''"), step)


class ToolsPublishTests(unittest.TestCase):
    def setUp(self):
        self.p = module("ci_tools_publish_under_test", ROOT / "scripts" / "ci_tools_publish.py")
        self.dir = tempfile.mkdtemp(prefix="ci-tools-publish-")
        self.addCleanup(shutil.rmtree, self.dir, True)

    def lock(self, name, system, sha, size):
        t = {"name": name, "version": "1.0", "system": system, "sha256": sha, "size": size}
        path = self.p.store_path(t)
        lock = os.path.join(self.dir, "tools.lock")
        with open(lock, "w", encoding="utf-8") as f:
            f.write("# a comment\ntool %s 1.0 %s %s %d tools/%s - %s %s\n" % (
                name, system, sha, size, name, self.p.CDN + path, self.p.SERVER + path))
        return lock

    def made(self, system, name, data):
        d = os.path.join(self.dir, "made", system)
        os.makedirs(d, exist_ok=True)
        with open(os.path.join(d, name + ".tar.zst"), "wb") as f:
            f.write(data)
        return os.path.join(self.dir, "made")

    def run_it(self, *args):
        out = io.StringIO()
        with contextlib.redirect_stdout(out), mock.patch.object(self.p, "put") as put, \
                mock.patch.object(self.p, "listed", return_value=None), \
                mock.patch.dict(os.environ, {"RELEASE_TOKEN": "t"}):
            try:
                rc = self.p.main(list(args))
            except SystemExit as e:
                rc = e.code
        return rc, out.getvalue(), put

    def test_an_archive_not_its_lines_is_refused_before_any_upload(self):
        lock = self.lock("sdl", "windows-x64", "0" * 64, 3)
        rc, out, put = self.run_it(self.made("windows-x64", "sdl", b"abc"), "--lock", lock)
        self.assertEqual(rc, 1)
        self.assertIn("tools.lock names 3 bytes", out)
        put.assert_not_called()

    def test_its_line_s_archive_is_uploaded_then_checked(self):
        data = b"abc"
        lock = self.lock("sdl", "windows-x64", hashlib.sha256(data).hexdigest(), len(data))
        rc, out, put = self.run_it(self.made("windows-x64", "sdl", data), "--lock", lock)
        put.assert_called_once()
        self.assertEqual(rc, 1, "listed() answers none: the copy is not in the store")
        self.assertIn("its copy is not in the store", out)

    def test_the_upload_goes_to_the_upload_api(self):
        with mock.patch.dict(os.environ, {"FORGEJO_UPLOAD_API": "http://10.0.0.2:3000/api/v1"}):
            self.assertEqual(self.p.upload_server(), "http://10.0.0.2:3000")
        with mock.patch.dict(os.environ, {"FORGEJO_UPLOAD_API": ""}):
            self.assertEqual(self.p.upload_server(), "https://git.magicbean.dev")

    def test_the_store_path_is_lock_rs(self):
        # (build-driver's tools/lock.rs Tool::store_url: the same address)
        rs = (ROOT / "builder" / "crates" / "build-driver" / "src" / "tools" / "lock.rs").read_text(encoding="utf-8")
        self.assertIn('"{server}/api/packages/{OWNER}/generic/{}-{}/{}/{}-{}{EXT}"', rs)
        self.assertIn('pub const OWNER: &str = "MagicBeanDev";', rs)
        t = {"name": "llvm", "version": "23.1.5-x64-1", "system": "linux-x64", "sha256": "a" * 64}
        self.assertEqual(self.p.store_path(t),
                         "/api/packages/MagicBeanDev/generic/llvm-linux-x64/23.1.5-x64-1/%s-llvm.tar.zst" % ("a" * 64))

    def test_the_real_lock_reads(self):
        tools = self.p.read_lock(str(ROOT / "tools.lock"))
        self.assertTrue(tools)
        self.assertTrue(all(self.p.in_store(t) for t in tools), "every line's first URLs are the store's")


if __name__ == "__main__":
    unittest.main()
