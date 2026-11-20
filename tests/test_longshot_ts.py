"""Game-free: scripts/longshot_ts.py, the game's TypeScript compiler's build script, and where its library goes.

- check's reading of an archive: a usable one (an ar archive with the three functions in its symbol table, objects of the
  target's format) passes, and each thing that makes one unusable is named;
- vendor-check: third_party/oxc/vendor holds exactly host/ts/Cargo.lock's crates, each with the lock's checksum, and a crate
  left out, one too many or one of another version is named;
- the licences that go with the library (licence_files): its note, oxc's licence, and a licence of every vendored crate that
  ships one;
- nx2/build.py links the library (and defines LONGSHOT_TS for host/modapi/ts.c) only when it is there, with the system
  libraries rustc names (NATIVE_LIBS); the Builder package carries the Windows library and not the vendored crates, the
  AppImage the Linux one; both workflows build it.

    python -I tests/test_longshot_ts.py
"""
import os
import sys
import tempfile
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "scripts"))
import longshot_ts  # noqa: E402


def symtab(names):
    return len(names).to_bytes(4, "big") + b"\0\0\0\0" * len(names) + b"".join(n.encode() + b"\0" for n in names)


ELF = b"\x7fELF" + b"\0" * 14 + (62).to_bytes(2, "little") + b"\0" * 40
COFF = (0x8664).to_bytes(2, "little") + b"\0" * 60


class Archive(unittest.TestCase):
    def test_names_what_is_wrong(self):
        good = [("/", symtab(list(longshot_ts.EXPORTS)))]

        def make(members):   # (an ar archive: GNU's member names, "/" its symbol table)
            out = b"!<arch>\n"
            for name, body in members:
                head = name.encode().ljust(16) + b"0".ljust(12) + b"0".ljust(6) + b"0".ljust(6) + b"644".ljust(8) + \
                    str(len(body)).encode().ljust(10) + b"`\n"
                out += head + body + (b"\n" if len(body) & 1 else b"")
            return out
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
        self.assertIn('"liblongshot_ts.a"', build)
        self.assertIn('["-DLONGSHOT_TS"] if in_modapi and os.path.basename(s) == "ts.c" and ts_library()', build)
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


if __name__ == "__main__":
    unittest.main()
