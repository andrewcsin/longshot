"""Game-free: scripts/longshot_ts.py, the game's TypeScript compiler's build script, and where its library goes.

- check's reading of an archive: a usable one (an ar archive with the three functions in its symbol table, objects of the
  target's format) passes, and each thing that makes one unusable is named;
- vendor-check: third_party/oxc/vendor holds exactly host/ts/Cargo.lock's crates, each with the lock's checksum, and a crate
  left out, one too many or one of another version is named;
- the licences that go with the library (licence_files): its note, oxc's licence, and a licence of every vendored crate that
  ships one;
- nx2/build.py links the library (and defines LONGSHOT_TS for host/modapi/ts.c) only when it is there, with the system
  libraries rustc names (NATIVE_LIBS); the Builder package carries the Windows library and not the vendored crates, the
  AppImage the Linux one; both workflows build it;
- build, with the pinned Rust and cargo stood in for: one --remap-path-prefix argument a folder in
  CARGO_ENCODED_RUSTFLAGS, whole when a path has a space in it ("C:\\Users\\Jane Doe"); two builds sharing a cache, one
  started while the other's cargo runs, each in a work folder of its own, none left after; the archive published whole
  (a copy failing half way leaves the one before); the pinned Rust installed once while two builds ask for it;
- no builder ships without it: scripts/linux/appimage.sh (before anything slow) and scripts/builder_package.py package
  stop without a usable archive of their system's (LONGSHOT_TS_A=none, --longshot-ts none: a local try's JavaScript-only
  one), and both CI systems' builder jobs, Forgejo's and CircleCI's, build it and hand it over.

    python -I tests/test_longshot_ts.py
"""
import argparse
import os
import re
import subprocess
import sys
import tempfile
import threading
import time
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import longshot_ts  # noqa: E402


def symtab(names):
    return len(names).to_bytes(4, "big") + b"\0\0\0\0" * len(names) + b"".join(n.encode() + b"\0" for n in names)


ELF = b"\x7fELF" + b"\0" * 14 + (62).to_bytes(2, "little") + b"\0" * 40
COFF = (0x8664).to_bytes(2, "little") + b"\0" * 60


def make(members):   # (an ar archive: GNU's member names, "/" its symbol table)
    out = b"!<arch>\n"
    for name, body in members:
        head = name.encode().ljust(16) + b"0".ljust(12) + b"0".ljust(6) + b"0".ljust(6) + b"644".ljust(8) + \
            str(len(body)).encode().ljust(10) + b"`\n"
        out += head + body + (b"\n" if len(body) & 1 else b"")
    return out


LINUX_ARCHIVE = make([("/", symtab(list(longshot_ts.EXPORTS))), ("a.o/", ELF)])   # (one that check() passes)


class Archive(unittest.TestCase):
    def test_names_what_is_wrong(self):
        good = [("/", symtab(list(longshot_ts.EXPORTS)))]
        self.assertEqual(longshot_ts.problems(make(good + [("a.o/", ELF)]), "linux"), [])
        self.assertEqual(longshot_ts.problems(make(good + [("a.o/", COFF)]), "windows"), [])
        self.assertIn("not an ar archive", longshot_ts.problems(b"MZ...", "windows")[0])
        bad = longshot_ts.problems(make(good + [("a.o/", ELF)]), "windows")
        self.assertTrue(any("not Windows (COFF)" in p for p in bad), bad)
        bad = longshot_ts.problems(make(good + [("a.o/", COFF)]), "linux")
        self.assertTrue(any("not Linux (ELF)" in p for p in bad), bad)
        bad = longshot_ts.problems(make([("/", symtab(["lsts_transform", "lsts_freeze"])), ("a.o/", ELF)]), "linux")
        self.assertEqual(sorted(bad), sorted("no %s in its symbol table (host/ts/longshot_ts.h)" % e
                                             for e in ("lsts_free", "lsts_version")))


class Vendor(unittest.TestCase):
    def test_the_checkout(self):
        self.assertEqual(longshot_ts.vendor_problems(), [])

    def test_names_differences(self):
        lock = ('version = 4\n\n[[package]]\nname = "a"\nversion = "1.0.0"\nsource = '
                '"registry+https://github.com/rust-lang/crates.io-index"\nchecksum = "%s"\n\n'
                '[[package]]\nname = "b"\nversion = "2.0.0"\nsource = '
                '"registry+https://github.com/rust-lang/crates.io-index"\nchecksum = "%s"\n\n'
                '[[package]]\nname = "longshot_ts"\nversion = "1.0.0"\n' % ("1" * 64, "2" * 64))
        with tempfile.TemporaryDirectory() as t:
            for d, package in (("a-1.0.0", "1" * 64), ("c-3.0.0", "3" * 64)):
                os.makedirs(os.path.join(t, d))
                with open(os.path.join(t, d, ".cargo-checksum.json"), "w") as f:
                    f.write('{"files": {}, "package": "%s"}' % package)
            got = longshot_ts.vendor_problems(t, lock)
        self.assertEqual(len(got), 2, got)
        self.assertTrue(any("c-3.0.0: not in host/ts/Cargo.lock" in p for p in got), got)
        self.assertTrue(any("has no b-2.0.0" in p for p in got), got)


class Shipped(unittest.TestCase):
    def test_licences(self):
        files = longshot_ts.licence_files()
        self.assertIn("PROVENANCE.md", files)
        self.assertIn("licenses/oxc.LICENSE", files)
        crates = {f.split("/")[1] for f in files if f.startswith("vendor/")}
        vendored = set(os.listdir(longshot_ts.VENDOR))
        # (every crate with a licence file of its own; the oxc crates, oxc-browserslist, base64-simd and vsimd ship none:
        # licenses/ has theirs)
        without = {d for d in vendored - crates}
        self.assertTrue(all(d.startswith(("oxc", "base64-simd", "vsimd")) for d in without), sorted(without))

    def test_build_links_it(self):
        build = (ROOT / "nx2/build.py").read_text(encoding="utf-8")
        self.assertIn("ts_compiler.for_build(", build)   # (nx2/ts_compiler.py: scripts/longshot_ts.py ensure)
        self.assertIn('["-DLONGSHOT_TS"] if in_modapi and os.path.basename(s) in ("ts.c", "natives.c") and ts_library()',
                      build)   # (host/modapi/ts.c, and host/modtool/natives.c: the mod tool's TypeScript)
        for system, libs in longshot_ts.NATIVE_LIBS.items():
            self.assertIn(repr(libs).replace("'", '"'), build, "nx2/build.py TS_LIBS lacks %s's %s" % (system, libs))
        mod_ts = (ROOT / "nx2/mod_ts.py").read_text(encoding="utf-8")
        for libs in longshot_ts.NATIVE_LIBS.values():
            self.assertIn(repr(libs).replace("'", '"'), mod_ts)

    def test_packages_carry_it(self):
        pkg = (ROOT / "scripts/builder_package.py").read_text(encoding="utf-8")
        self.assertIn('"host", "ts", "lib", "windows"', pkg)
        self.assertIn('f.startswith("third_party/oxc/vendor/") and f not in keep', pkg)
        sh = (ROOT / "scripts/linux/appimage.sh").read_text(encoding="utf-8")
        self.assertIn('cp "$LONGSHOT_TS_A" "$T/host/ts/lib/linux/liblongshot_ts.a"', sh)
        self.assertIn("scripts/longshot_ts.py licences", sh)
        win = (ROOT / ".forgejo/workflows/build-windows.yml").read_text(encoding="utf-8")
        self.assertIn("scripts/longshot_ts.py build --target windows", win)
        self.assertIn('--longshot-ts "$RUNNER_TEMP/longshot_ts/liblongshot_ts.a"', win)
        lin = (ROOT / ".forgejo/workflows/build-linux.yml").read_text(encoding="utf-8")
        self.assertIn("scripts/longshot_ts.py build --target linux", lin)
        self.assertIn("LONGSHOT_TS_A:", lin)


class Build(unittest.TestCase):
    """build with the pinned Rust and cargo stood in for (no Rust is downloaded and nothing is compiled): what it hands
    cargo, the folders it works in and the archive it publishes"""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="longshot-ts-build-")
        self.top = Path(self.tmp.name) / "Jane Doe"   # (a checkout or cache under a folder with a space in its name)
        self.cache = self.top / "cache"
        (self.top / "bin").mkdir(parents=True)
        self.runs = []
        env = mock.patch.dict(os.environ)   # (cc, not the tools' clang: no LONGSHOT_SYSROOT but a test's own)
        env.start()
        self.addCleanup(env.stop)
        os.environ.pop("LONGSHOT_SYSROOT", None)

    def tearDown(self):
        self.tmp.cleanup()

    def args(self, out):
        return argparse.Namespace(target="linux", llvm_mingw=None, linker="cc", cache=str(self.cache), out=str(out))

    def cargo(self, during=None):
        """subprocess.run as cargo: the archive it would make, in its CARGO_TARGET_DIR; during(env) first"""
        def run(cmd, cwd=None, env=None, **kw):
            self.runs.append({"cmd": cmd, "cwd": cwd, "env": env})
            if during:
                during(env)
            if not (Path(cwd) / "Cargo.toml").is_file() or not (Path(cwd) / "src").is_dir():
                return subprocess.CompletedProcess(cmd, 101, stdout="", stderr="error: could not find `Cargo.toml`\n")
            built = Path(env["CARGO_TARGET_DIR"]) / longshot_ts.TARGETS["linux"] / "release" / longshot_ts.NAME
            built.parent.mkdir(parents=True, exist_ok=True)
            built.write_bytes(LINUX_ARCHIVE)
            return subprocess.CompletedProcess(cmd, 0, stdout="", stderr="")
        return run

    def build(self, out, during=None):
        with open(os.devnull, "w") as quiet, mock.patch.object(longshot_ts.renhdrum, "host", lambda: "linux"), \
                mock.patch.object(longshot_ts, "toolchain", lambda cache, target: str(self.top / "bin")), \
                mock.patch.object(longshot_ts.shutil, "which", lambda name: "/usr/bin/" + name), \
                mock.patch.object(longshot_ts.subprocess, "run", self.cargo(during)), \
                mock.patch.object(sys, "stdout", quiet):
            return longshot_ts.cmd_build(self.args(out))

    def test_rustflags_one_argument_a_remap(self):
        out = self.top / "out" / longshot_ts.NAME
        self.assertEqual(self.build(out), 0)
        run = self.runs[0]
        flags = run["env"]["CARGO_ENCODED_RUSTFLAGS"].split("\x1f")
        self.assertTrue(all(f.startswith("--remap-path-prefix=") for f in flags), flags)
        home = run["env"]["CARGO_HOME"]
        for folder, to in ((run["cwd"], "longshot_ts"), (longshot_ts.VENDOR, "vendor"), (home, "cargo")):
            self.assertIn("--remap-path-prefix=%s=%s" % (folder, to), flags)
        self.assertIn(" ", run["cwd"], "the crate's folder is under the one with a space")
        self.assertEqual(out.read_bytes(), LINUX_ARCHIVE)

    def test_stamped_with_the_sources_key(self):
        # (nx2/ts_compiler.py uses an archive only when its stamp is these sources' key)
        out = self.top / "out" / longshot_ts.NAME
        self.assertEqual(self.build(out), 0)
        self.assertEqual(longshot_ts.read_stamp(str(out)), longshot_ts.source_key("linux"))

    def test_sysroot_linker(self):
        # (a player's Linux PC may have no cc: the tools' clang against LONGSHOT_SYSROOT links the build scripts, through
        # a program of the work folder's, as cargo's linker is a path alone)
        clang = self.top / "emsdk/upstream/bin/clang"
        clang.parent.mkdir(parents=True)
        clang.write_text("")
        sysroot = self.top / "sys root"
        sysroot.mkdir()
        seen = []
        os.environ.update(EMSDK=str(self.top / "emsdk"), LONGSHOT_SYSROOT=str(sysroot))

        def during(env):
            linker = env["CARGO_TARGET_X86_64_UNKNOWN_LINUX_GNU_LINKER"]
            seen.append(Path(linker).read_text())
            self.assertTrue(os.access(linker, os.X_OK))
        out = self.top / "out" / longshot_ts.NAME
        self.assertEqual(self.build(out), 0)   # (--linker cc: that one, as CI passes --linker gcc)
        self.assertEqual(self.runs[-1]["env"]["CARGO_TARGET_X86_64_UNKNOWN_LINUX_GNU_LINKER"], "/usr/bin/cc")
        args = self.args(out)
        args.linker = None
        with open(os.devnull, "w") as quiet, mock.patch.object(longshot_ts.renhdrum, "host", lambda: "linux"), \
                mock.patch.object(longshot_ts, "toolchain", lambda cache, target: str(self.top / "bin")), \
                mock.patch.object(longshot_ts.subprocess, "run", self.cargo(during)), mock.patch.object(sys, "stdout", quiet):
            self.assertEqual(longshot_ts.cmd_build(args), 0)
        self.assertEqual(len(seen), 1)
        self.assertIn(str(clang), seen[0])
        self.assertIn("--sysroot='%s'" % sysroot, seen[0])
        self.assertIn("-fuse-ld=lld", seen[0])

    def built(self, out, during=None):
        """build's exit code, a fail() (SystemExit) included"""
        try:
            return self.build(out, during)
        except SystemExit as e:
            return e.code

    def test_builds_sharing_a_cache(self):
        # (CI's Linux and Windows builds, or two agents' builds, with one --cache: the second starts while the first's
        # cargo runs, and neither takes the other's source or output away)
        first, second = self.top / "linux" / longshot_ts.NAME, self.top / "other" / longshot_ts.NAME
        nested = []

        def during(env):
            if not nested:
                nested.append(self.built(second))
        self.assertEqual(self.built(first, during), 0)
        self.assertEqual(nested, [0])
        self.assertEqual(first.read_bytes(), LINUX_ARCHIVE)
        self.assertEqual(second.read_bytes(), LINUX_ARCHIVE)
        self.assertEqual(len({r["env"]["CARGO_TARGET_DIR"] for r in self.runs}), 2, "the two builds shared a work folder")
        left = [p.name for p in self.cache.iterdir() if p.name.startswith("work")]
        self.assertEqual(left, [], "a build's work folder outlived it")

    def test_archive_published_whole(self):
        # (the archive goes where it is used, a CI step's or nx2/build.py's: a copy that fails half way leaves the one
        # there before whole, and nothing half written beside it)
        out = self.top / "lib" / longshot_ts.NAME
        out.parent.mkdir(parents=True)
        out.write_bytes(b"the archive before")
        real = longshot_ts.shutil.copyfile

        def copyfile(src, dst, **kw):
            if Path(dst).parent != out.parent:
                return real(src, dst, **kw)
            with open(dst, "wb") as f:
                f.write(Path(src).read_bytes()[:10])
            raise OSError(28, "No space left on device")
        with mock.patch.object(longshot_ts.shutil, "copyfile", copyfile):
            with self.assertRaises((OSError, SystemExit)):
                self.build(out)
        self.assertEqual(out.read_bytes(), b"the archive before")
        self.assertEqual(sorted(p.name for p in out.parent.iterdir()), [longshot_ts.NAME])


class Toolchain(unittest.TestCase):
    def test_one_install_at_a_time(self):
        # (two builds asking for the same pinned Rust in one cache: the second waits for the first's install and uses it,
        # rather than emptying the folder the first is unpacking into)
        with tempfile.TemporaryDirectory(prefix="longshot-ts-rust-") as cache, open(os.devnull, "w") as quiet:
            first_in, seen, unpacked, bins = threading.Event(), [], [], []

            def download(url, path, want, timeout=None):
                Path(path).write_bytes(b"a part")

            def unpack(archive, name, prefix):
                unpacked.append(name)
                mark = Path(prefix) / ("unpacked-" + name)
                mark.parent.mkdir(parents=True, exist_ok=True)
                mark.write_text("x")
                if not first_in.is_set():
                    first_in.set()
                    time.sleep(0.5)   # (the other build asks for the same Rust meanwhile)
                seen.append(mark.is_file())
            rust = SimpleNamespace(host=lambda: "linux", RUST={"linux": [("rustc-1-x", "a" * 64)]},
                                   RUST_STD={"linux": ("rust-std-1-x", "b" * 64)}, RUST_VERSION="1",
                                   DIST="https://example.invalid/", unpack_component=unpack)
            fake_helpers = SimpleNamespace(download=download, sha256_file=lambda path: "")
            with mock.patch.object(longshot_ts, "renhdrum", rust), mock.patch.object(longshot_ts, "helpers", fake_helpers), \
                    mock.patch.object(sys, "stdout", quiet):
                a = threading.Thread(target=lambda: bins.append(longshot_ts.toolchain(cache, "linux")))
                b = threading.Thread(target=lambda: bins.append(longshot_ts.toolchain(cache, "linux")))
                a.start()
                self.assertTrue(first_in.wait(10))
                b.start()
                a.join(30)
                b.join(30)
            self.assertEqual(len(bins), 2)
            self.assertEqual(bins[0], bins[1])
            self.assertTrue(seen and all(seen), "the other build emptied the folder an install was unpacking into")
            self.assertEqual(sorted(unpacked), ["rust-std-1-x", "rustc-1-x"], "the Rust was unpacked twice")
            self.assertTrue(os.path.isfile(os.path.join(os.path.dirname(bins[0]), ".complete")))


WINDOWS_ARCHIVE = make([("/", symtab(list(longshot_ts.EXPORTS))), ("a.o/", COFF)])


def job(config, name):
    """A CircleCI job's text in .circleci/shared.yml: from its line to the next job's"""
    start = config.index("\n  %s:\n" % name) + 1
    nxt = re.search(r"\n  [a-z0-9-]+:\n", config[start:])
    return config[start:start + nxt.start() if nxt else len(config)]


class Release(unittest.TestCase):
    """No builder ships without the compiler: the packaging stops without it (an explicit none aside, for a local try),
    and both CI systems' builder jobs build it and hand it over"""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="longshot-ts-release-")
        self.dir = Path(self.tmp.name)

    def tearDown(self):
        self.tmp.cleanup()

    @unittest.skipUnless(sys.platform.startswith("linux"), "the AppImage is made on Linux")
    def test_appimage_stops_without_it(self):
        script = (ROOT / "scripts/linux/appimage.sh").read_text(encoding="utf-8")
        start = script.index("# ---- the game's TypeScript compiler")
        end = script.index("# ---- end of the compiler's check ----", start)
        self.assertLess(start, script.index("# ---- the build tools"), "checked after the image's slow parts began")
        work = self.dir / "checkout"   # (scripts/ of this one, and no host/ts/lib/linux/ of its own)
        work.mkdir()
        (work / "scripts").symlink_to(ROOT / "scripts", target_is_directory=True)
        good, bad = self.dir / "good.a", self.dir / "windows.a"
        good.write_bytes(LINUX_ARCHIVE)
        bad.write_bytes(WINDOWS_ARCHIVE)

        def run(value=None):
            env = {k: v for k, v in os.environ.items() if k != "LONGSHOT_TS_A"}
            if value is not None:
                env["LONGSHOT_TS_A"] = str(value)
            return subprocess.run(["bash", "-eu", "-o", "pipefail", "-c", script[start:end]], cwd=work, env=env,
                                  capture_output=True, text=True)
        r = run()
        self.assertNotEqual(r.returncode, 0, "an AppImage was made without the TypeScript compiler")
        self.assertIn("LONGSHOT_TS_A", r.stderr)
        self.assertEqual(run(good).returncode, 0, run(good).stderr)
        self.assertNotEqual(run(bad).returncode, 0, "a Windows archive was taken for Linux")
        self.assertNotEqual(run(self.dir / "missing.a").returncode, 0)
        r = run("none")
        self.assertEqual(r.returncode, 0, r.stderr)
        self.assertIn("JavaScript mods only", r.stderr)
        built = work / "host/ts/lib/linux" / longshot_ts.NAME   # (scripts/longshot_ts.py build's own --out)
        built.parent.mkdir(parents=True)
        built.write_bytes(LINUX_ARCHIVE)
        self.assertEqual(run().returncode, 0, "the checkout's own build was not taken")

    def package(self, value, root=None):
        import builder_package as bp
        publish, setup, out = self.dir / "publish", self.dir / "setup.exe", self.dir / "package"
        publish.mkdir(exist_ok=True)
        setup.write_bytes(b"MZ")
        a = argparse.Namespace(out=str(out), publish=str(publish), setup=str(setup), third_party_objects=None,
                               renhdrum=None, longshot_ts=value)
        with mock.patch.object(bp, "tracked", lambda *p: []), mock.patch.object(bp, "state_list", lambda t: 0), \
                mock.patch.object(bp, "ROOT", str(root or ROOT)), open(os.devnull, "w") as quiet, \
                mock.patch.object(sys, "stdout", quiet), mock.patch.object(sys, "stderr", quiet):
            return bp.package(a), out / "tools" / "host" / "ts" / "lib" / "windows" / longshot_ts.NAME

    def test_builder_package_stops_without_it(self):
        empty = self.dir / "checkout"   # (no host/ts/lib/windows/ of its own)
        empty.mkdir()
        (empty / "LICENSE").write_text("license")
        rc, _ = self.package(None, root=empty)
        self.assertEqual(rc, 1, "the Builder's package was made without the TypeScript compiler")
        good, bad = self.dir / "good.a", self.dir / "linux.a"
        good.write_bytes(WINDOWS_ARCHIVE)
        bad.write_bytes(LINUX_ARCHIVE)
        rc, lib = self.package(str(good))
        self.assertEqual(rc, 0)
        self.assertEqual(lib.read_bytes(), WINDOWS_ARCHIVE)
        self.assertEqual(self.package(str(bad))[0], 1, "a Linux archive was taken for Windows")
        self.assertEqual(self.package(str(self.dir / "missing.a"))[0], 1)
        rc, lib = self.package("none")
        self.assertEqual(rc, 0)
        self.assertFalse(lib.exists())

    def test_both_ci_systems_build_and_hand_it_over(self):
        lin = (ROOT / ".forgejo/workflows/build-linux.yml").read_text(encoding="utf-8")
        self.assertIn("scripts/longshot_ts.py build --target linux", lin)
        self.assertIn("LONGSHOT_TS_A:", lin)
        win = (ROOT / ".forgejo/workflows/build-windows.yml").read_text(encoding="utf-8")
        self.assertIn("scripts/longshot_ts.py build --target windows", win)
        self.assertIn('--longshot-ts "$RUNNER_TEMP/longshot_ts/liblongshot_ts.a"', win)
        circle = (ROOT / ".circleci/shared.yml").read_text(encoding="utf-8")
        for name in ("linux-appimage", "release-linux"):
            text = job(circle, name)
            self.assertIn("scripts/longshot_ts.py build --target linux", text, name)
            self.assertLess(text.index("scripts/longshot_ts.py build"), text.index("scripts/linux/appimage.sh"), name)
            self.assertIn("LONGSHOT_TS_A=", text, name)
        for name in ("windows-builder", "release-windows"):
            text = job(circle, name)
            self.assertIn('scripts/longshot_ts.py build --target windows --llvm-mingw "$LLVM_MINGW"', text, name)
            self.assertLess(text.index("scripts/longshot_ts.py build"), text.index("builder_package.py package"), name)
            self.assertIn("--longshot-ts /tmp/longshot_ts/liblongshot_ts.a", text, name)


if __name__ == "__main__":
    unittest.main()
