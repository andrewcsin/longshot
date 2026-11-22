"""A compile never writes the file the object cache and the object store share (nx2/build.py compile_one, nx2/object_store.py).

compile_one gave the compiler the object's own path (-o <obj>); cache_put then hard-linked that file into <work>/objcache
under its key, and object_store.share links the cache's object into the store every work folder takes objects from. The three
names are one file, so a later compile of the same source, edited and so a new key, to the same object path wrote over it:
the cache and the store kept the new object's bytes under the old key. A build that reused the old key (the source put back,
or another work folder with the same source and flags) then linked the wrong object, and its stamp said the key matched, so
no compiler ran to notice. build.py compiles to <obj>.part and renames it over the object, as object_store.py's invariant
says: nothing writes an object in place.

Executes compile_one, cache_put, flag_text and object_key cut out of nx2/build.py with ast, with a stand-in compiler that
writes its output at -o as a compiler does (the file there opened for writing, truncated); --cc's real compiler shows that
premise where there is one. No game, no game data.

    python -I -B tests/test_compile_object_in_place.py [--cc clang]
"""
import argparse
import ast
import hashlib
import os
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import time
from types import SimpleNamespace
import unittest
from unittest import mock

RUN_ALL_ARGS = ["--cc", "{cc}"]

ROOT = Path(__file__).resolve().parents[1]
BUILD = ROOT / "nx2/build.py"
CC = None   # (--cc: the real compiler that shows the premise where there is one; see __main__)
sys.path.insert(0, str(ROOT / "nx2"))
import object_store  # noqa: E402

WANTED = ("compile_one", "cache_put", "flag_text", "object_key")
CONSTANTS = ("DEPFILE_DEPS", "DEPFILE_PENDING")

STAND_IN = '''import hashlib, sys
from pathlib import Path
args = sys.argv[1:]
src = args[args.index("-c") + 1]
out = args[args.index("-o") + 1]
Path(out).write_bytes(b"object of " + hashlib.sha1(Path(src).read_bytes()).hexdigest().encode())
with open(sys.argv[0] + ".runs", "a") as f:
    f.write("x")
'''


def object_of(text):
    """The bytes the stand-in compiler writes for a source"""
    return b"object of " + hashlib.sha1(text).hexdigest().encode()


def output_object(path):
    """The job's object path a compiler argument names (the .part, while a compile is writing it)"""
    return path[:-len(".part")] if path.endswith(".part") else path


def build_scope(cache, work):
    """compile_one and what it calls, as nx2/build.py has them"""
    tree = ast.parse(BUILD.read_text(encoding="utf-8"))
    functions = [node for node in tree.body if isinstance(node, ast.FunctionDef) and node.name in WANTED]
    assert len(functions) == len(WANTED), sorted(node.name for node in functions)
    constants = [node for node in tree.body if isinstance(node, ast.Assign)
                 and any(isinstance(t, ast.Name) and t.id in CONSTANTS for t in node.targets)]
    assert len(constants) == len(CONSTANTS)
    scope = dict(os=os, hashlib=hashlib, subprocess=subprocess, time=time, GATE=None, PLANNED={}, OBJ_CACHE=str(cache),
                 no_throttle=lambda handle: None, kit=SimpleNamespace(ROOT=str(work)))
    exec(compile(ast.Module(body=constants + functions, type_ignores=[]), str(BUILD), "exec"), scope)
    return scope


class ObjectWrittenInPlaceTests(unittest.TestCase):
    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="longshot-object-in-place-")
        self.addCleanup(temporary.cleanup)
        self.top = Path(temporary.name).resolve()
        self.work = self.top / "work"
        self.cache = self.work / "objcache"
        self.obj_dir = self.work / "sa" / "build" / "obj"
        self.gen = self.work / "gen"
        self.obj_dir.mkdir(parents=True)
        self.gen.mkdir()
        (self.work / object_store.NOTE).write_text("0123456789abcdef" + "0" * 24 + "\n")
        self.store = self.top / "store"
        self.compiler = self.top / "compiler.py"
        self.compiler.write_text(STAND_IN, encoding="utf-8")
        self.runs = Path(str(self.compiler) + ".runs")
        self.scope = build_scope(self.cache, self.work)
        self.src = self.gen / "code_001.c"
        self.obj = self.obj_dir / "code_001.o"
        self.stamp = Path(str(self.obj) + ".sha1")
        self.flags = ["-O2", "-DLONGSHOT_AUTHORED=1"]

    def source(self, text):
        self.src.write_bytes(text)

    def compile(self):
        """One build's compile of the job: the plan is new each build (build.py's PLANNED is filled by the build's own
        planning, so a second build of the same source and object works its key out again)"""
        self.scope["PLANNED"].clear()
        return self.scope["compile_one"]((sys.executable, str(self.src), str(self.obj), [str(self.compiler)],
                                          b"authored headers"))

    def runs_made(self):
        return len(self.runs.read_text()) if self.runs.exists() else 0

    def key(self):
        return self.stamp.read_text()

    def cache_object(self, key):
        return self.cache / (key + ".o")

    def stored_object(self, key):
        return self.store / (key + ".o")

    def share(self):
        """What main does after the compile: the folder's objects into the store every work folder reads"""
        with mock.patch.dict(os.environ, {object_store.STORE_ENV: str(self.store)}):
            store = object_store.folder(str(self.work))
        self.assertTrue(store, "the work folder's store, from its note")
        object_store.share(str(self.cache), store)
        return Path(store)

    def test_the_file_under_a_key_is_not_rewritten_by_another_key(self):
        first = b"int f(void) { return 1; }\n"
        self.source(first)
        _, _, error = self.compile()
        self.assertIsNone(error)
        key = self.key()
        stored = self.share()
        # (the chain's premise: the object, its cache entry and the store's are one file)
        self.assertTrue(os.path.samefile(self.cache_object(key), self.obj))
        self.assertTrue(os.path.samefile(stored / (key + ".o"), self.obj))
        self.assertEqual(self.cache_object(key).read_bytes(), object_of(first))

        second = b"int f(void) { return 2; }\n"
        self.source(second)
        _, _, error = self.compile()
        self.assertIsNone(error)
        self.assertNotEqual(self.key(), key, "the edited source has a key of its own")
        self.assertEqual(self.obj.read_bytes(), object_of(second))
        self.assertEqual(self.cache_object(key).read_bytes(), object_of(first),
                         "the object under key %s was rewritten by the second source's compile: a build reusing that key "
                         "gets the wrong object" % key)
        self.assertEqual((stored / (key + ".o")).read_bytes(), object_of(first),
                         "the store's object under key %s was rewritten by another source's compile" % key)

    def test_a_build_reusing_a_key_links_that_key_s_object(self):
        first = b"int f(void) { return 1; }\n"
        self.source(first)
        self.assertIsNone(self.compile()[2])
        key = self.key()
        self.source(b"int f(void) { return 2; }\n")   # (the same object path, a new key: the cache keeps key's object)
        self.assertIsNone(self.compile()[2])
        self.source(first)                             # (the first source comes back: its key is the one it had)
        os.remove(self.obj)
        ran = self.runs_made()
        self.assertIsNone(self.compile()[2])
        self.assertEqual(self.runs_made(), ran, "the key's object was not reused: the cache lost it")
        self.assertEqual(self.key(), key)
        self.assertEqual(self.obj.read_bytes(), object_of(first),
                         "the build linked the object under key %s, and it is another source's object" % key)


class CompilerWritesThePathItIsGivenTests(unittest.TestCase):
    """The premise above: given -o <path>, a compiler writes the file at that path, it does not make a new one and rename it
    over the path. So an object path with other names (the cache's, the store's) is rewritten under them."""

    def test_the_compiler_writes_the_object_path_in_place(self):
        cc = CC or shutil.which("cc") or shutil.which("clang")
        if not cc:
            self.skipTest("no C compiler (--cc)")
        with tempfile.TemporaryDirectory(prefix="longshot-object-compiler-") as temporary:
            folder = Path(temporary)
            (folder / "one.c").write_text("int one(void) { return 1; }\n", encoding="ascii")
            (folder / "two.c").write_text("int one(void) { return 2; }\n", encoding="ascii")
            obj, kept = folder / "one.o", folder / "kept.o"
            subprocess.run([cc, "-c", str(folder / "one.c"), "-o", str(obj)], check=True)
            try:
                os.link(obj, kept)   # (another name for the object, as the cache and the store have)
            except OSError as e:
                self.skipTest("no hard links here: %s" % e)
            first = kept.read_bytes()
            subprocess.run([cc, "-c", str(folder / "two.c"), "-o", str(obj)], check=True)
            self.assertNotEqual(obj.read_bytes(), first, "the two sources' objects are the same: nothing to tell")
            if kept.read_bytes() != obj.read_bytes():
                self.skipTest("%s writes a new file and renames it over -o: it writes no object in place, so the premise "
                              "above is not shown with it" % cc)


if __name__ == "__main__":
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--build", type=Path, default=BUILD, help="the nx2/build.py to cut compile_one out of")
    parser.add_argument("--cc", default=None, help="a C compiler for the premise check")
    args, rest = parser.parse_known_args()
    BUILD = args.build
    CC = args.cc
    unittest.main(argv=[sys.argv[0], *rest])
