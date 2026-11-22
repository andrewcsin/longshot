"""nx2/build.py compile_one replacing an object at its path (its source edited, then the edit reverted): the object
cache's entry under the old key stays the old object, and a stamp (<object>.sha1) vouches only for a finished object.

An object is a hard link to its entry in the work folder's object cache (cache_put, or a link from the cache), to the
PC's object store's (LONGSHOT_OBJ_STORE, nx2/object_store.py) and, in a developer pack's work folder, to the base's
(scripts/devtools/packs.py link_objects). A build back at an old key (an edit reverted, another pack or base) links that
entry with no compile, or takes the object when its stamp names that key.

compile_one runs a stand-in compiler here (a Python script given as the compiler), so no compiler's own behaviour is
assumed:
- one that writes its -o path in place (truncates the file there and writes it, as llvm-mingw's clang 23 assembler
  does for a .S): compiled again after an edit, the entry under the first key must still be the first object, and the
  revert must link it (the store's entry, the same file: tests/test_compile_object_in_place.py);
- one that writes a new file and renames it over the object (as that clang's C and C++ compiles do): the same steps, a
  control that passes whether or not compile_one removes the object first;
- a build that stops after the object was replaced and before its new stamp is written (the stamp's write raises, as in
  a build whose process tree ended there), then the edit reverted: compile_one must not take the replaced object under
  the stamp the stopped build left. Once after a compile, once after a link from the object cache;
- a compile that truncates its -o in place and fails: the cache's entry under the first key must still be the first
  object, and neither a revert nor the next build of the edited source may take the truncated object.
With a clang found as the build finds it (toolchain.find: LONGSHOT_MINGW's, emsdk's, PATH's), the edit and its revert
run again with it compiling a .S and a .c source; without one those two are skipped. Game-free; the work folder is
temporary.

    python -I -B tests/test_compile_one_replace.py
"""
import importlib.util
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "nx2"), str(ROOT / "third_party" / "a64-kit" / "tools")]
spec = importlib.util.spec_from_file_location("build_compile_one_replace", ROOT / "nx2" / "build.py")
build = importlib.util.module_from_spec(spec)
spec.loader.exec_module(build)
import toolchain  # noqa: E402

FIRST, SECOND = "compile_one_first", "compile_one_second"   # (the function each source defines: an object is told by it)
SOURCES = {".c": "int %s(void) { return 1; }\n", ".S": ".text\n.globl %s\n%s:\n    ret\n"}
DEPS = b"/* the headers */"
# (the stand-in compiler: [python, STAND_IN, how, "-c", source, "-o", object]; its object is the source's text. With
# <STAND_IN>.fails there it fails once instead, with the same flags, so the key is the one the next build works out)
STAND_IN = r'''import os, sys
how, args = sys.argv[1], sys.argv[2:]
src, out = args[args.index("-c") + 1], args[args.index("-o") + 1]
with open(src, "rb") as f:
    obj = b"object of " + f.read()
if os.path.exists(sys.argv[0] + ".fails"):   # (the file at -o truncated in place, as a failing compile leaves it)
    os.remove(sys.argv[0] + ".fails")
    with open(out, "r+b" if os.path.exists(out) else "wb") as f:
        f.truncate(0)
        f.write(b"part of an object")
    sys.exit("error: the stand-in compiler failed")
if how == "in-place" and os.path.exists(out):   # (the file at -o truncated and written: its hard links see this)
    with open(out, "r+b") as f:
        f.truncate(0)
        f.write(obj)
else:   # (a new file, renamed over the object: a hard link to the old one keeps it)
    with open(out + ".new", "wb") as f:
        f.write(obj)
    os.replace(out + ".new", out)
'''


def holds(path):
    """Which source's object the file is (FIRST or SECOND), by the function name in it"""
    data = Path(path).read_bytes()
    found = [n for n in (FIRST, SECOND) if n.encode() in data]
    return found[0] if len(found) == 1 else "neither: %r" % data[:80]


class Stopped(Exception):
    """The build stopped there (its process tree ended)"""


class Work(unittest.TestCase):
    """A temporary work folder for compile_one: its object cache, and one object path (no checks of its own)"""

    def setUp(self):
        self.work = tempfile.mkdtemp(prefix="compile-one-")
        self.addCleanup(shutil.rmtree, self.work, True)
        for patch in (mock.patch.object(build, "OBJ_CACHE", os.path.join(self.work, "objcache")),
                      mock.patch.object(build, "GATE", None), mock.patch.dict(build.PLANNED, clear=True)):
            patch.start()
            self.addCleanup(patch.stop)
        self.obj = os.path.join(self.work, "obj", "x.o")
        os.makedirs(os.path.dirname(self.obj))
        self.stand_in = os.path.join(self.work, "stand_in.py")
        Path(self.stand_in).write_text(STAND_IN, encoding="utf-8")

    def stand_in_cc(self, how):
        """(cc, flags, source suffix) for compile: the stand-in compiler, writing in place or renaming"""
        return sys.executable, [self.stand_in, how], ".c"

    def compile(self, cc, fl, ext, name, stop=False, fails=False):
        """compile_one of the source defining name, at the one object path, as a new build runs it (PLANNED is one
        build's). stop: the build stops where the object's stamp is written. fails: the compiler fails, this once.
        Whether a compiler was started"""
        src = os.path.join(self.work, "x" + ext)
        Path(src).write_text(SOURCES[ext].replace("%s", name), encoding="utf-8")
        build.PLANNED.clear()
        if fails:
            Path(self.stand_in + ".fails").write_bytes(b"")
        stamp, started = self.obj + ".sha1", []
        real_popen, real_open = build.subprocess.Popen, open

        def popen(cmd, *args, **kwargs):
            started.append(cmd)
            return real_popen(cmd, *args, **kwargs)

        def stopping_open(path, mode="r", *args, **kwargs):
            if stop and path == stamp and "w" in mode:
                raise Stopped("the build stopped before it wrote %s" % path)
            return real_open(path, mode, *args, **kwargs)
        with mock.patch.object(build.subprocess, "Popen", popen), \
                mock.patch.object(build, "open", stopping_open, create=True):
            if stop:
                with self.assertRaises(Stopped, msg="the build did not reach the object's stamp"):
                    build.compile_one((cc, src, self.obj, fl, DEPS))
            else:
                _, _, err = build.compile_one((cc, src, self.obj, fl, DEPS))
                if fails:
                    self.assertIsNotNone(err, "the failing compile did not fail")
                else:
                    self.assertIsNone(err, "the compile failed")
        return bool(started)

    def entry(self):
        """The object cache's entry under the key the object's stamp names"""
        return os.path.join(build.OBJ_CACHE, Path(self.obj + ".sha1").read_text() + ".o")

    def edit_and_revert(self, cc, fl, ext):
        self.assertTrue(self.compile(cc, fl, ext, FIRST), "the first source was not compiled")
        first = self.entry()
        if not os.path.samefile(self.obj, first):
            self.skipTest("cache_put copied the object (no hard links in %s): no link to write through" % self.work)
        self.assertTrue(self.compile(cc, fl, ext, SECOND), "the edited source was not compiled")
        self.assertEqual(holds(self.obj), SECOND, "the edited source's compile did not replace the object")
        self.assertEqual(holds(first), FIRST, "the object cache's entry under the first source's key is now the "
                         "edited source's object: the compiler wrote the object in place, through its link to that entry")
        self.assertFalse(self.compile(cc, fl, ext, FIRST), "the revert compiled again: the cache's entry was not linked")
        self.assertEqual(holds(self.obj), FIRST, "the revert linked the edited source's object from the cache")


class StandIn(Work):
    def test_the_stand_ins(self):
        """(the premise) the in-place stand-in writes through a hard link to its -o; the renaming one leaves it; told
        to fail, it truncates through it and exits nonzero"""
        for how, after in (("in-place", SECOND), ("renames", FIRST)):
            with self.subTest(how):
                cc, fl, ext = self.stand_in_cc(how)
                src, out, link = (os.path.join(self.work, how + n) for n in (ext, ".o", ".link.o"))
                for name in (FIRST, SECOND):
                    Path(src).write_text(SOURCES[ext].replace("%s", name), encoding="utf-8")
                    subprocess.run([cc] + fl + ["-c", src, "-o", out], check=True)
                    if name == FIRST:
                        os.link(out, link)
                self.assertEqual(holds(out), SECOND)
                self.assertEqual(holds(link), after)
        with self.subTest("fails"):
            cc, fl, ext = self.stand_in_cc("renames")
            src, out, link = (os.path.join(self.work, "fails" + n) for n in (ext, ".o", ".link.o"))
            Path(src).write_text(SOURCES[ext].replace("%s", SECOND), encoding="utf-8")
            Path(out).write_text(FIRST, encoding="utf-8")
            os.link(out, link)
            Path(self.stand_in + ".fails").write_bytes(b"")
            self.assertNotEqual(subprocess.run([cc] + fl + ["-c", src, "-o", out], capture_output=True).returncode, 0)
            self.assertEqual(Path(link).read_bytes(), b"part of an object")

    def test_a_compiler_that_writes_in_place(self):
        self.edit_and_revert(*self.stand_in_cc("in-place"))

    def test_a_compiler_that_renames(self):
        self.edit_and_revert(*self.stand_in_cc("renames"))

    def test_a_compile_stopped_before_its_stamp_then_reverted(self):
        cc = self.stand_in_cc("renames")
        self.compile(*cc, FIRST)
        self.assertTrue(self.compile(*cc, SECOND, stop=True), "the edited source was not compiled")
        self.assertEqual(holds(self.obj), SECOND, "the stopped build did not replace the object")
        self.compile(*cc, FIRST)
        self.assertEqual(holds(self.obj), FIRST, "the revert took the edited source's object, under the stamp of "
                         "the first source's key that the stopped build left")

    def test_a_link_from_the_cache_stopped_before_its_stamp_then_reverted(self):
        cc = self.stand_in_cc("renames")
        self.compile(*cc, FIRST)
        self.compile(*cc, SECOND)
        self.assertFalse(self.compile(*cc, FIRST, stop=True), "the first source was compiled, not linked from the cache")
        self.assertEqual(holds(self.obj), FIRST, "the stopped build did not link the first source's object")
        self.compile(*cc, SECOND)
        self.assertEqual(holds(self.obj), SECOND, "the revert took the first source's object, under the stamp of "
                         "the edited source's key that the stopped build left")

    def test_a_failed_compile_then_reverted(self):
        cc = self.stand_in_cc("renames")
        self.compile(*cc, FIRST)
        first = self.entry()
        self.assertTrue(self.compile(*cc, SECOND, fails=True), "the edited source was not compiled")
        self.assertEqual(holds(first), FIRST, "the failed compile truncated the object cache's entry under the first "
                         "source's key, through its link to the object")
        self.compile(*cc, FIRST)
        self.assertEqual(holds(self.obj), FIRST, "the revert took the failed compile's truncated object, under the "
                         "stamp of the first source's key that the failed compile left")

    def test_a_failed_compile_then_built_again(self):
        cc = self.stand_in_cc("renames")
        self.compile(*cc, FIRST)
        self.assertTrue(self.compile(*cc, SECOND, fails=True), "the edited source was not compiled")
        self.assertTrue(self.compile(*cc, SECOND), "the edited source was not compiled again after its compile failed: "
                        "a stamp vouched for the failed compile's object")
        self.assertEqual(holds(self.obj), SECOND, "the object is not the new compile's but the failed compile's")


class RealClang(Work):
    """The edit and its revert again, compiled by clang: its assembler (a .S) and its C compile (a .c)"""

    @classmethod
    def setUpClass(cls):
        cls.clang = toolchain.find("clang")
        if not os.path.isfile(cls.clang):
            raise unittest.SkipTest("no clang found (toolchain.find: %s): only the stand-in cases ran" % cls.clang)

    def test_clang_assembling_a_dot_S(self):
        self.edit_and_revert(self.clang, [], ".S")

    def test_clang_compiling_a_dot_c(self):
        self.edit_and_revert(self.clang, ["-O1"], ".c")


if __name__ == "__main__":
    unittest.main()
