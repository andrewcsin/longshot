"""tools.lock and scripts/tools.py (docs/dev/reference/releases.md, "tools.lock"), with archives made here and no network:
the lock in the repository reads, names every tool a builder carries at tools/<name>, only from Longshot's store (the
edge's copy, then the forge's), as .tar.zst; a bad line is refused; a tool comes from the first URL that gives the bytes
the lock names; only the archive's prefix is unpacked, and nothing outside the folder; a changed line is unpacked again;
an archive packed from a folder is deterministic and keeps its modes and relative links; an older zip repacks to the same
files; `publish` takes only the archive a line names; `check --require` asks the store for each line. Needs the zstd
program (scripts/linux/deps.sh builds the pinned one: $ZSTD).

    python -I tests/test_tools_lock.py
"""
import contextlib
import importlib.util
import io
import os
from pathlib import Path
import shutil
import tempfile
import unittest
from unittest import mock
import zipfile

ROOT = Path(__file__).resolve().parents[1]
spec = importlib.util.spec_from_file_location("tools", ROOT / "scripts" / "tools.py")
tools = importlib.util.module_from_spec(spec)
spec.loader.exec_module(tools)
HAVE_ZSTD = bool(os.environ.get("ZSTD") or shutil.which("zstd"))


def lock_line(name, version, system, sha, size, dest=None, prefix="-"):
    """A tools.lock line with the store's URLs, as `tools.py add` writes one"""
    t = tools.Tool(name, version, system, sha, size, dest or "tools/" + name, prefix, [])
    t.urls = tools.store_urls(t)
    return t.line()


class Quiet(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp(prefix="tools-lock-"))
        self.addCleanup(shutil.rmtree, self.dir, True)
        ctx = contextlib.redirect_stdout(io.StringIO())
        ctx.__enter__()
        self.addCleanup(ctx.__exit__, None, None, None)

    def archive(self, name, files):
        """files {path: text} packed as a tool's archive: (path, sha256, size)"""
        src = self.dir / ("src-" + name)
        for rel, text in files.items():
            (src / rel).parent.mkdir(parents=True, exist_ok=True)
            (src / rel).write_text(text)
        out = self.dir / (name + tools.EXT)
        sha, size = tools.pack(str(src), str(out))
        return out, sha, size


class Lock(Quiet):
    def test_the_repository_lock(self):
        lock = tools.load()
        for s in tools.SYSTEMS:
            self.assertEqual(sorted(t.name for t in tools.of_system(lock, s)), sorted(tools.REQUIRED[s]), s)
        for t in lock:
            # (at tools/<name> in the builder's bundle, where build-driver's tools.rs finds it; the archive's files at
            # its top; only Longshot's store, the edge's copy first)
            self.assertEqual((t.dest, t.prefix), ("tools/" + t.name, "-"), t.name)
            self.assertEqual(t.urls, tools.store_urls(t), t.name)
            self.assertTrue(t.urls[0].startswith(tools.CDN + "/api/packages/"), t.name)
        # (no emsdk, no third-party, no Python: llvm, the SDL DLLs from libsdl's releases, longshot-builder in Rust)
        names = {t.name for t in lock}
        self.assertFalse(names & {"emsdk", "third-party", "python"})
        self.assertNotIn("profile", names)   # (play profiles are committed in assets/profiles/, not tools)

    def test_a_bad_line_is_refused(self):
        good = lock_line("zstd", "1.0", "windows-x64", "a" * 64, 10)
        self.assertEqual(tools.parse(good)[0].prefix, "-")
        self.assertEqual(len(tools.parse(good + " https://mirror/z.tar.zst")[0].urls), 3, "a mirror after the store's")
        for bad in (good.replace("https://", "http://"), good.replace(".tar.zst", ".zip"), good.replace("a" * 64, "A" * 64),
                    good.replace("https://git-cdn.magicbean.dev", "https://elsewhere.example"),
                    good.replace(" tools/zstd - https", " tools/zstd - https://elsewhere.example/z.tar.zst https"),
                    good.replace(" 10 ", " -1 "), good.replace("tools/zstd", "../zstd"), good.replace("tools/zstd", "/etc"),
                    good.replace(" - ", " a/../b "), good.replace("windows-x64", "mac"), good + "\n" + good, "part x"):
            with self.assertRaises(SystemExit, msg=bad):
                tools.parse(bad)

    def test_systems_are_apart_and_a_line_is_replaced_in_place(self):
        lock = self.dir / "tools.lock"
        lines = ["# a comment",
                 lock_line("cpm", "1", "windows-x64", "a" * 64, 10),
                 lock_line("cpm", "1", "linux-x64", "b" * 64, 11)]
        lock.write_text("\n".join(lines) + "\n")
        both = tools.load(str(lock))
        self.assertEqual((tools.named(both, "cpm").size, tools.named(both, "cpm", "linux-x64").size), (10, 11))
        t = tools.named(both, "cpm", "linux-x64")
        t.version = "2"
        with self.assertRaises(SystemExit, msg="a new version at the old version's URLs"):
            tools.write_line(t, str(lock))
        t.urls = tools.store_urls(t)
        tools.write_line(t, str(lock))
        self.assertEqual([(x.system, x.version) for x in tools.load(str(lock))], [("windows-x64", "1"), ("linux-x64", "2")])
        self.assertTrue(lock.read_text().startswith("# a comment\n"))

    def test_the_store_is_the_package_registry(self):
        t = tools.parse(lock_line("llvm", "23.1.5-x64-1", "linux-x64", "a" * 64, 10))[0]
        url = "https://git.magicbean.dev/api/packages/MagicBeanDev/generic/llvm-linux-x64/23.1.5-x64-1/%s-llvm.tar.zst" % ("a" * 64)
        self.assertEqual(tools.store_url(t), url)
        archive = self.dir / "e.tar.zst"
        archive.write_bytes(b"0123456789")
        sent = []

        class Answer(object):
            def __enter__(self):
                return self

            def __exit__(self, *a):
                return False

        def urlopen(req, timeout):
            sent.append((req.get_method(), req.full_url))
            return Answer()
        with mock.patch.dict(os.environ, {"RELEASE_TOKEN": "t", "FORGEJO_UPLOAD_API": "http://forgejo:3000/api/v1"}), \
                mock.patch.object(tools.urllib.request, "urlopen", urlopen):
            self.assertEqual(tools.store(str(archive), t), url)
        self.assertEqual(sent, [("PUT", url.replace("https://git.magicbean.dev", "http://forgejo:3000"))])

    def test_check_requires_every_tool_and_its_copy(self):
        lock = self.dir / "tools.lock"
        full = [(s, n) for s in tools.SYSTEMS for n in tools.REQUIRED[s]]

        def line(s, n):
            t = tools.Tool(n, "1", s, "a" * 64, 10, "tools/" + n, "-", [])
            t.urls = tools.store_urls(t)
            return t.line() + "\n"
        lock.write_text("".join(line(s, n) for s, n in full if (s, n) != ("linux-x64", "sysroot")))
        with contextlib.redirect_stderr(io.StringIO()) as err:
            self.assertEqual(tools.main(["--lock", str(lock), "check", "--require"]), 1)
        self.assertIn("sysroot (linux-x64)", err.getvalue())
        lock.write_text("".join(line(s, n) for s, n in full))
        self.assertEqual(tools.main(["--lock", str(lock), "check"]), 0)
        for answer, rc in (((True, 10, "a" * 64), 0), ((False, None, None), 1), ((True, 9, "a" * 64), 1)):
            with mock.patch.object(tools, "exists", lambda u, answer=answer: answer), \
                    contextlib.redirect_stderr(io.StringIO()):
                self.assertEqual(tools.main(["--lock", str(lock), "check", "--require"]), rc, answer)


@unittest.skipUnless(HAVE_ZSTD, "the zstd program")
class Archives(Quiet):
    def test_fetch_tries_the_next_url(self):
        path, sha, size = self.archive("t", {"x.txt": "x"})
        data = path.read_bytes()
        t = tools.parse(lock_line("t", "1", "windows-x64", sha, size))[0]
        asked = []

        def getter(url):
            asked.append(url)
            return b"changed" if "git-cdn" in url else data
        got = tools.fetch(t, str(self.dir / "cache"), getter)
        self.assertEqual((Path(got).read_bytes(), len(asked)), (data, 2))
        self.assertEqual(tools.fetch(t, str(self.dir / "cache"), lambda url: self.fail("downloaded again")), got)

    def test_install_stamps_and_unpacks_a_changed_line_again(self):
        a, sha, size = self.archive("a", {"old.txt": "1"})
        old = tools.parse(lock_line("t", "1", "linux-x64", sha, size))[0]
        tools.install(str(self.dir / "b"), [old], str(self.dir / "cache"), lambda url: a.read_bytes())
        self.assertEqual(tools.stamp_of(str(self.dir / "b"), "t"), sha)
        tools.install(str(self.dir / "b"), [old], str(self.dir / "cache"), lambda url: self.fail("again"))
        b, sha2, size2 = self.archive("b", {"new.txt": "2"})
        new = tools.parse(lock_line("t", "2", "linux-x64", sha2, size2))[0]
        tools.install(str(self.dir / "b"), [new], str(self.dir / "cache"), lambda url: b.read_bytes())
        self.assertEqual(sorted(p.name for p in (self.dir / "b/tools/t").iterdir()), ["new.txt"])

    @unittest.skipUnless(os.name == "posix", "modes and links")
    def test_pack_is_deterministic_with_modes_and_links(self):
        src = self.dir / "llvm"
        (src / "bin").mkdir(parents=True)
        (src / "bin/clang").write_text("#!/bin/sh\n")
        (src / "bin/clang").chmod(0o755)
        (src / "LICENSE.TXT").write_text("license")
        os.symlink("bin", src / "b")
        first = tools.pack(str(src), str(self.dir / "1.tar.zst"))
        os.utime(src / "LICENSE.TXT", (1, 1))
        self.assertEqual(tools.pack(str(src), str(self.dir / "2.tar.zst")), first)   # (times are not in it)
        tools.unpack(str(self.dir / "1.tar.zst"), "-", str(self.dir / "out"))
        self.assertTrue(os.access(self.dir / "out/bin/clang", os.X_OK))
        self.assertFalse(os.access(self.dir / "out/LICENSE.TXT", os.X_OK))
        self.assertEqual(os.readlink(self.dir / "out/b"), "bin")
        for target in ("/usr/bin/clang", "../../outside"):
            os.symlink(target, src / "bad")
            with self.assertRaises(SystemExit, msg=target):
                tools.pack(str(src), str(self.dir / "bad.tar.zst"))
            os.remove(src / "bad")

    def test_a_zip_repacks_to_its_files(self):
        with zipfile.ZipFile(self.dir / "old.zip", "w") as z:
            z.writestr("cpm/vulkanheaders/1/include/vulkan/vulkan.h", "h")
            z.writestr("other/x", "not the prefix")
        tools.repack(str(self.dir / "old.zip"), "cpm", str(self.dir / "cpm.tar.zst"))
        tools.unpack(str(self.dir / "cpm.tar.zst"), "-", str(self.dir / "cpm"))
        self.assertEqual([p.relative_to(self.dir / "cpm").as_posix() for p in (self.dir / "cpm").rglob("*") if p.is_file()],
                         ["vulkanheaders/1/include/vulkan/vulkan.h"])

    def test_publish_takes_only_the_line_s_archive(self):
        path, sha, size = self.archive("sdl", {"SDL3.dll": "dll"})
        lock = self.dir / "tools.lock"
        lock.write_text(lock_line("sdl", "1", "windows-x64", sha, size) + "\n")
        self.assertEqual(tools.main(["--lock", str(lock), "publish", "sdl", str(path), "--system", "windows-x64",
                                     "--check-only"]), 0)
        other, _, _ = self.archive("sdl2", {"SDL3.dll": "another"})
        with self.assertRaises(SystemExit):
            tools.main(["--lock", str(lock), "publish", "sdl", str(other), "--system", "windows-x64", "--check-only"])


if __name__ == "__main__":
    os.environ.setdefault("PYTHONDONTWRITEBYTECODE", "1")
    unittest.main()
