"""scripts/longshot_builder.py build: the flags rustc is given for longshot-builder, read as cargo reads them (no
network, no Rust, nothing compiled: the toolchain, the crates and cargo are stubbed).

rustc gets each flag whole: the checkout's builder/ (RUST_DIR) and the work folder's crates each by a name of their own
(`--remap-path-prefix`), the Linux sysroot in the link, for Windows the C runtime linked in and no time stamp, for Linux
no build id; and so when any of those paths has a space in it (a developer's checkout, cache or sysroot under
`C:\\Portable Programs\\...`), as cargo splits RUSTFLAGS at every space. The PC's own RUSTFLAGS and
CARGO_ENCODED_RUSTFLAGS reach nothing.

    python -I -B tests/test_longshot_builder.py
"""
import contextlib
import importlib.util
import io
import os
from pathlib import Path
import shutil
import sys
import subprocess
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


lb = load("longshot_builder_under_test", ROOT / "scripts" / "longshot_builder.py")


def rustc_flags(env):
    """rustc's flags for the target, as cargo reads them from env: CARGO_ENCODED_RUSTFLAGS, each flag whole between
    \\x1f; else RUSTFLAGS, split at every space (cargo reads no quotes there)"""
    if "CARGO_ENCODED_RUSTFLAGS" in env:
        return env["CARGO_ENCODED_RUSTFLAGS"].split("\x1f") if env["CARGO_ENCODED_RUSTFLAGS"] else []
    return env.get("RUSTFLAGS", "").split()


def pairs(flags):
    return [flags[i:i + 2] for i in range(len(flags) - 1)]


class Build(unittest.TestCase):
    def setUp(self):
        self.dir = tempfile.mkdtemp(prefix="longshot-builder-")
        self.addCleanup(shutil.rmtree, self.dir, True)

    def build(self, target, folder):
        """`build --target <target>` with everything it reads (the checkout's builder/, llvm-mingw or the linker and the
        sysroot, the cache and the work folder) under folder; the one cargo run and its environment"""
        exe = ".exe" if os.name == "nt" else ""
        mingw = os.path.join(folder, "llvm-mingw")
        clang = os.path.join(folder, "llvm", "bin", "clang" + exe)   # (linux: the bundle's clang, which links with lld)
        sysroot = os.path.join(folder, "sysroot")
        for f in (os.path.join(mingw, "bin", "x86_64-w64-mingw32-clang" + exe), clang):
            os.makedirs(os.path.dirname(f), exist_ok=True)
            open(f, "wb").close()
            os.chmod(f, 0o755)
        os.makedirs(os.path.join(sysroot, "usr", "lib"), exist_ok=True)
        work = os.path.join(folder, "work")
        calls = []

        def run(cmd, cwd=None, env=None, **kw):
            calls.append((cmd, dict(env)))
            made = os.path.join(work, "target", lb.TARGETS[target], "dist", lb.NAMES[target])
            os.makedirs(os.path.dirname(made), exist_ok=True)
            with open(made, "wb") as f:
                f.write(b"program")
            return subprocess.CompletedProcess(cmd, 0)
        with mock.patch.object(lb, "RUST_DIR", os.path.join(folder, "checkout", "builder")), \
                mock.patch.object(lb.renhdrum, "toolchain", lambda cache, std: os.path.join(folder, "rust", "bin")), \
                mock.patch.object(lb, "offline_cargo_home", lambda cache, work: os.path.join(work, "cargo-home")), \
                mock.patch.object(lb, "problems", lambda data, target, this_pc=False: []), \
                mock.patch.object(lb.subprocess, "run", run), \
                contextlib.redirect_stdout(io.StringIO()), contextlib.redirect_stderr(io.StringIO()):
            rc = lb.main(["build", "--target", target, "--llvm-mingw", mingw, "--linker", clang, "--sysroot", sysroot,
                          "--cache", os.path.join(folder, "cache"), "--work", work,
                          "--out", os.path.join(folder, "out", lb.NAMES[target])])
        self.assertEqual(rc, 0)
        (cmd, env), = calls
        return rustc_flags(env), os.path.join(folder, "checkout", "builder"), work, sysroot

    def check(self, target, folder):
        flags, rust, work, sysroot = self.build(target, folder)
        self.assertIn("--remap-path-prefix=%s=rust" % rust, flags)
        self.assertIn("--remap-path-prefix=%s=crates" % os.path.join(work, "crates"), flags)
        if target == "windows":
            for want in (["-C", "target-feature=+crt-static"], ["-C", "link-arg=-Wl,--no-insert-timestamp"],
                         ["-C", "link-arg=-l:libc++.a"], ["-C", "link-arg=-l:libc++abi.a"]):
                self.assertIn(want, pairs(flags))
        else:
            for want in (["-C", "link-arg=-Wl,--build-id=none"], ["-C", "link-arg=--sysroot=%s" % sysroot],
                         ["-C", "link-arg=-fuse-ld=lld"], ["-C", "link-arg=-l:libstdc++.a"]):
                self.assertIn(want, pairs(flags))
        # (each flag whole: a string added to the list one character at a time is not rustc's)
        self.assertEqual([f for f in flags if len(f) < 2], [], "flags of one character")
        return flags

    def test_the_flags(self):
        for target in ("windows", "linux"):
            with self.subTest(target):
                self.check(target, os.path.join(self.dir, target))

    def test_a_folder_with_a_space(self):
        # (the checkout, the work folder and the sysroot in a folder with a space, a quote and a shell's characters in
        # its name: each of rustc's flags whole)
        for target in ("windows", "linux"):
            with self.subTest(target):
                self.check(target, os.path.join(self.dir, "Portable Programs & (Jane's) " + target))

    def test_the_pcs_own_flags_are_not_read(self):
        with mock.patch.dict(os.environ, {"RUSTFLAGS": "--cfg pc", "CARGO_ENCODED_RUSTFLAGS": "--cfg=pc"}):
            flags = self.check("windows", os.path.join(self.dir, "pc"))
        self.assertNotIn("pc", flags)
        self.assertNotIn("--cfg=pc", flags)



class CargoConfig(unittest.TestCase):
    """offline_cargo_home's config: crates.io and each pinned git source replaced by the one directory of vendored crates,
    so cargo checks nothing out"""

    def test_each_source_is_the_directory(self):
        c = "f799f174b5db10f1fa9e136594e53de82d4f4f83"
        text = lb.cargo_config("/w/crates", [("git+https://github.com/oxc-project/oxc?rev=" + c,
                                              "https://github.com/oxc-project/oxc", c)])
        self.assertIn('[source.crates-io]\nreplace-with = "pinned"', text)
        self.assertIn('[source.pinned]\ndirectory = "/w/crates"', text)
        self.assertIn('[source."git+https://github.com/oxc-project/oxc?rev=%s"]\ngit = "https://github.com/oxc-project/oxc"'
                      '\nrev = "%s"\nreplace-with = "pinned"' % (c, c), text)
        self.assertEqual(lb.cargo_config("C:\\w\\crates", []).count("C:/w/crates"), 1)


class Program(unittest.TestCase):
    """`program`: the release's steps in the release's order, for both systems, from this checkout; the last release's
    objects taken only when there are some (a pull request's run has none: all compiled)"""

    def whats(self, steps):
        return [w for w, _, _ in steps]

    def test_linux_runs_the_release_s_steps_in_order(self):
        steps = lb.program_steps("linux", "pr-1-0123abcd", "/t", "/o/b", 4)
        self.assertEqual(self.whats(steps)[:5], ["the linker and sysroot", "longshot-packager",
                                                 "tools.lock has every tool, each in Longshot's store",
                                                 "tools.lock's archives in Longshot's store",
                                                 "longshot-builder, before its pack"])
        self.assertEqual(self.whats(steps)[-3:], ["the pack", "the program with its pack", "its headers"])
        build = dict((w, a) for w, a, _ in steps)["longshot-builder, before its pack"]
        self.assertIn("/t/link-tools/sysroot", build)
        self.assertEqual(build[build.index("--profile") + 1], "dist")
        third = [e for w, _, e in steps if w == "the third-party objects"][0]
        self.assertEqual(third["LONGSHOT_THIRD_PARTY_OBJECTS"], "0", "no last release: everything compiled")
        pack = dict((w, a) for w, a, _ in steps)["the pack"]
        self.assertNotIn("--reuse", pack)
        self.assertIn("pr-1-0123abcd", pack)
        self.assertIn("third_party/renhdrum/renhdrum.so=/t/renhdrum/renhdrum.so", pack)
        renhdrum = dict((w, a) for w, a, _ in steps)["RenHDrum"]
        self.assertEqual(renhdrum[2], os.path.join(ROOT, "scripts", "renhdrum.py"), "the scripts' own, never the tree's")

    def test_windows_compiles_for_windows_with_llvm_mingw(self):
        steps = lb.program_steps("windows", "v1.2.3", "/t", "/o/b.exe", 4, llvm_mingw="/m")
        self.assertNotIn("the linker and sysroot", self.whats(steps))
        third = [e for w, _, e in steps if w == "the third-party objects"][0]
        self.assertEqual((third["RX_TARGET"], third["LONGSHOT_MINGW"]), ("windows", "/m"))
        args = dict((w, a) for w, a, _ in steps)
        self.assertIn("/m", args["longshot-builder, before its pack"])
        self.assertIn("windows-x64", args["the build tools"])
        self.assertEqual(args["the program with its pack"][-1], "/o/b.exe")
        self.assertIn("/m", args["liblongshot_rs.a"], "QuickJS-ng's C compiled by llvm-mingw")

    def test_the_last_release_s_objects_and_pack_are_reused_when_there(self):
        with tempfile.TemporaryDirectory() as d:
            objects = os.path.join(d, "objects", "third_party_objects")
            os.makedirs(objects)
            Path(objects, "set.json").write_text("{}")
            Path(d, "sources.pack").write_bytes(b"pack")
            steps = lb.program_steps("linux", "nightly-1", "/t", "/o/b", 4, last=d)
            third = [e for w, _, e in steps if w == "the third-party objects"][0]
            self.assertEqual(third["LONGSHOT_THIRD_PARTY_OBJECTS"], objects)
            pack = dict((w, a) for w, a, _ in steps)["the pack"]
            self.assertEqual(pack[pack.index("--reuse") + 1], os.path.join(d, "sources.pack"))

    def test_describe_names_what_the_launcher_checks(self):
        with tempfile.TemporaryDirectory() as d:
            f = Path(d, "longshot-builder-linux-x64")
            f.write_bytes(b"program")
            c = "0123456789abcdef0123456789abcdef01234567"
            j = lb.describe(str(f), "linux", "pr-7-01234567", c, "refs/pull/7/head", lb.builder_protocol(), 7, 99)
            import hashlib
            self.assertEqual(j["sha256"], hashlib.sha256(b"program").hexdigest())
            self.assertEqual((j["commit"], j["platform"], j["program"], j["size"], j["pr"]),
                             (c, "linux-x64", lb.PROGRAMS["linux"], 7, 7))
            self.assertEqual(j["protocol"], 2)
            self.assertEqual(j["built_by"]["scripts_sha256"], lb.scripts_sha256())
            self.assertEqual(len(lb.scripts_sha256()), 64)
            with self.assertRaises(SystemExit):
                lb.describe(str(f), "linux", "v", "abc", "r", 2)


class SourceTree(unittest.TestCase):
    """LONGSHOT_SOURCE_TREE: the scripts build another checkout as data (pr-builder.yml: main's scripts, a pull
    request's tree), every path of the tree read from it"""

    def test_the_tree_is_the_one_named(self):
        with tempfile.TemporaryDirectory() as d:
            code = "import re, sys; sys.path.append(%r); import longshot_builder as lb; print(lb.ROOT); print(lb.RUST_DIR)" % str(ROOT / "scripts")
            out = subprocess.run([sys.executable, "-I", "-c", code], env=dict(os.environ, LONGSHOT_SOURCE_TREE=d),
                                 capture_output=True, text=True, check=True).stdout.split()
            self.assertEqual(out, [d, os.path.join(d, "builder")])
            steps = dict((w, a) for w, a, _ in lb.program_steps("linux", "v", "/t", "/o", 1))
            self.assertIn(str(ROOT), steps["the build tools"], "without it, the scripts' own checkout")

if __name__ == "__main__":
    unittest.main()
