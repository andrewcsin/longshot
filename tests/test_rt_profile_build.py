"""The play profile for the runtime's own files (RX_PGO_RT, nx2/build.py rt_profile_flags): off unless set, which files take
it, that its contents and not its path name their objects, that it never translates the game again, and that a dev.py pack
with it builds the game. Then, with a C compiler on Windows, the loop it is for, as the build compiles it: a file counting
its branches with RT_GEN beside host/pgo_rt.c (the writer RX_PGO=gen uses, linked as build.py links it), a run with
HOS_PGO=<file> that asks for <file>.dump, llvm-profdata merge, and the file compiled again with the merged profile with
clang's out-of-date and unprofiled warnings as errors. Game-free.

    python -I -B tests/test_rt_profile_build.py [--cc clang]
"""
import argparse
import ast
import contextlib
import hashlib
import io
import os
import re
from pathlib import Path
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

RUN_ALL_ARGS = ["--cc", "clang"]

ROOT = Path(__file__).resolve().parents[1]
BUILD = (ROOT / "nx2" / "build.py").read_text(encoding="utf-8")
NAMES = ("rt_profile_flags", "flag_text", "object_key")
CC = "clang"


def namespace():
    """nx2/build.py's functions for this switch, compiled from its text by themselves (no build.py import: no toolchain)"""
    tree = ast.parse(BUILD)
    body = [n for n in tree.body if isinstance(n, ast.FunctionDef) and n.name in NAMES]
    assert {n.name for n in body} == set(NAMES)
    body += [n for n in tree.body if isinstance(n, ast.Assign) and [getattr(t, "id", None) for t in n.targets] == ["RT_GEN"]]
    ns = {"os": os, "hashlib": hashlib, "kit": type("kit", (), {"ROOT": "/nowhere"})}
    exec(compile(ast.Module(body=body, type_ignores=[]), "build.py", "exec"), ns)
    return ns


def said(fn, pgo_rt):
    out = io.StringIO()
    env = {k: v for k, v in os.environ.items() if k != "RX_PGO_RT"}
    if pgo_rt is not None:
        env["RX_PGO_RT"] = pgo_rt
    with mock.patch.dict(os.environ, env, clear=True), contextlib.redirect_stdout(out):
        got = fn()
    return got, out.getvalue()


class RuntimeProfile(unittest.TestCase):
    def test_off_unless_set(self):
        ns = namespace()
        self.assertEqual(said(ns["rt_profile_flags"], None), ([], ""))
        self.assertEqual(said(ns["rt_profile_flags"], ""), ([], ""))

    def test_counting_build(self):
        ns = namespace()
        flags, line = said(ns["rt_profile_flags"], "gen")
        # (as the hot pieces' and the renderer's counting builds: no value profiling, which host/pgo_rt.c does not write)
        self.assertEqual(flags, ["-fprofile-instr-generate", "-mllvm", "-disable-vp=true"])
        self.assertEqual(flags, ns["RT_GEN"])
        self.assertIsNot(flags, ns["RT_GEN"])   # (a copy: a caller adding to it leaves RT_GEN as it is)
        self.assertIn("HOS_PGO=<file>", line)

    def test_profile_contents_are_in_the_object_keys(self):
        ns = namespace()
        with tempfile.TemporaryDirectory(prefix="longshot-rt-profile-") as d:
            prof, src = os.path.join(d, "rt.profdata"), os.path.join(d, "hos_thread.c")
            with open(src, "w") as f:
                f.write("int f(void);\n")

            def key(contents, path=prof):
                with open(path, "wb") as f:
                    f.write(contents)
                flags, line = said(ns["rt_profile_flags"], path)
                self.assertEqual(flags, ["-fprofile-instr-use=" + path,
                                         "-DLONGSHOT_RT_PROFILE_SHA1=" + hashlib.sha1(contents).hexdigest()[:16]])
                self.assertIn("built with the profile", line)
                return ns["object_key"](src, ["-O2"] + flags, b"headers")
            plain = ns["object_key"](src, ["-O2"], b"headers")
            one = key(b"profile one")
            self.assertEqual(key(b"profile one"), one)                  # (the same profile: nothing compiles again)
            self.assertNotEqual(key(b"profile two"), one)               # (a new profile at the same path: these files do)
            os.makedirs(os.path.join(d, "other work"))
            self.assertEqual(key(b"profile one", os.path.join(d, "other work", "rt.profdata")), one)   # (another work folder)
            self.assertNotEqual(one, plain)
            self.assertEqual(ns["object_key"](src, ["-O2"], b"headers"), plain)   # (and no object without it changes)
            gone = os.path.join(d, "missing.profdata")
            with self.assertRaises(SystemExit) as stop:
                said(ns["rt_profile_flags"], gone)
            self.assertIn("RX_PGO_RT=", str(stop.exception))

    def test_the_lift_key_leaves_it_out(self):
        tree = ast.parse((ROOT / "nx2" / "make_game.py").read_text(encoding="utf-8"))
        value, = [n.value for n in tree.body if isinstance(n, ast.Assign)
                  and [getattr(t, "id", None) for t in n.targets] == ["COMPILE_ONLY_ENV"]]
        self.assertIn("RX_PGO_RT", ast.literal_eval(value))
        tree = ast.parse((ROOT / "scripts" / "devtools" / "build.py").read_text(encoding="utf-8"))
        value, = [n.value for n in tree.body if isinstance(n, ast.Assign)
                  and [getattr(t, "id", None) for t in n.targets] == ["COMPILE_ONLY_ENV"]]
        self.assertIn("RX_PGO_RT", ast.literal_eval(value))   # (dev.py's note of what enters the lift key agrees)

    def test_a_pack_with_it_builds_the_game(self):
        sys.path.insert(0, str(ROOT / "scripts"))
        try:
            from devtools import packs
        finally:
            sys.path.remove(str(ROOT / "scripts"))
        self.assertEqual(packs.pack_route(None, {"RX_PGO_RT": "gen"}), "game")
        self.assertEqual(packs.pack_route("renderer", {"RX_PGO_RT": "x.profdata"}), "game")
        self.assertIsNone(packs.pack_route(None, {}))
        # (the renderer is not built with it: a pack of host/ files alone keeps the base's renderer)
        self.assertTrue(packs.renderer_untouched(["host/hos_thread.c"], set(), {"RX_PGO_RT": "gen"}))

    def test_the_build_gives_it_to_the_runtimes_files_alone(self):
        # (main()'s lines, as they are: the flags only on host/*.c's jobs and never on the counters' writer; the writer in
        # the executable, and its link without clang's profile library, whenever something counts)
        self.assertIn('rt_fl = rt_profile_flags() if a.standalone else []', BUILD)
        self.assertIn('counting = PGO == "gen" or rt_fl == RT_GEN', BUILD)
        self.assertIn('(f != "pgo_rt.c" or counting)', BUILD)
        self.assertIn('(rt_fl if os.path.basename(s) != "pgo_rt.c" else [])', BUILD)
        # (no other job takes it: not the lifted code, not the renderer; a64_rt_fl is the shared helpers' own)
        self.assertEqual(len(re.findall(r"(?<!\w)rt_fl(?!\w)", BUILD)), 3)
        self.assertIn('(["-fprofile-instr-generate"] if counting else [])', BUILD)   # (Linux's link)
        self.assertIn('([toolchain.link_opt("/nodefaultlib:clang_rt.profile.lib")] if counting else [])', BUILD)
        self.assertNotIn('if PGO == "gen" else', BUILD)


def run(cmd, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, **kw)
    if r.returncode:
        raise AssertionError("%s: exit %d\n%s%s" % (" ".join(map(str, cmd)), r.returncode, r.stdout, r.stderr))
    return r


PROGRAM = r"""
#include <stdio.h>
#include <stdlib.h>
#include <windows.h>
__attribute__((noinline)) int pick(int x) { if (x % 3 == 0) return x * 7; if (x & 1) return x / 2; return -x; }
int main(void) {
    const char *f = getenv("HOS_PGO");
    char dump[MAX_PATH];
    long s = 0;
    for (int i = 0; i < 100000; i++) s += pick(i);
    if (!f) return 2;
    snprintf(dump, sizeof dump, "%s.dump", f);
    FILE *d = fopen(dump, "w");   /* (as a developer does when the play is done: host/pgo_rt.c's watcher writes, then deletes it) */
    if (!d) return 3;
    fclose(d);
    for (int k = 0; k < 200 && GetFileAttributesA(dump) != INVALID_FILE_ATTRIBUTES; k++) Sleep(50);
    printf("%ld\n", s);
    return GetFileAttributesA(dump) == INVALID_FILE_ATTRIBUTES ? 0 : 4;
}
"""


@unittest.skipUnless(os.name == "nt", "host/pgo_rt.c's Windows writer: the round trip runs on Windows")
class RoundTrip(unittest.TestCase):
    def test_counts_written_merged_and_used(self):
        cc = shutil.which(CC)
        if not cc:
            self.skipTest("no %s" % CC)
        profdata = shutil.which("llvm-profdata", path=os.path.dirname(cc))
        if not profdata:
            self.skipTest("no llvm-profdata beside %s" % cc)
        mingw = "mingw" in run([cc, "-dumpmachine"]).stdout
        nodefault = ("-Wl,-Xlink=" if mingw else "-Wl,") + "/nodefaultlib:clang_rt.profile.lib"
        # (toolchain.native_target()'s: without -fms-extensions, host/pgo_rt.c's #pragma section and __declspec(allocate)
        # mean nothing on the MinGW target, and its section ends are not the counters')
        target = ["-fms-extensions", "-D_CRT_SECURE_NO_WARNINGS"]
        ns = namespace()
        gen, _ = said(ns["rt_profile_flags"], "gen")
        with tempfile.TemporaryDirectory(prefix="longshot-rt-pgo-") as d:
            src, exe = os.path.join(d, "prog.c"), os.path.join(d, "prog.exe")
            with open(src, "w") as f:
                f.write(PROGRAM)
            # (as nx2/build.py: the runtime's file with RT_GEN, host/pgo_rt.c without, linked with no profile library)
            run([cc, "-O2", "-c", src, "-o", os.path.join(d, "prog.o")] + target + gen)
            run([cc, "-O2", "-g0", "-Wno-everything", "-c", str(ROOT / "host" / "pgo_rt.c"), "-o", os.path.join(d, "pgo_rt.o")]
                + target)
            run([cc, "-fuse-ld=lld", "-static", os.path.join(d, "prog.o"), os.path.join(d, "pgo_rt.o"), "-o", exe, nodefault])
            raw = os.path.join(d, "rt.profraw")
            r = run([exe], env=dict(os.environ, HOS_PGO=raw), timeout=60)
            self.assertTrue(r.stdout.strip())
            with open(raw, "rb") as f:
                head = f.read(48)
            self.assertEqual(head[:8], (0xff6c70726f667281).to_bytes(8, "little"))   # (LLVM's raw profile)
            self.assertGreaterEqual(int.from_bytes(head[24:32], "little"), 2, "the records written: main and pick at least")
            merged = os.path.join(d, "rt.profdata")
            run([profdata, "merge", "-o", merged, raw])
            shown = run([profdata, "show", "--all-functions", "--counts", merged]).stdout
            self.assertIn("pick", shown)
            self.assertIn("main", shown)
            # (the same file built with it, as RX_PGO_RT=<file> builds it: clang finds every function's counts, none out of date)
            with mock.patch.dict(os.environ, {"RX_PGO_RT": merged}):
                use = ns["rt_profile_flags"]()
            run([cc, "-O2", "-c", src, "-o", os.path.join(d, "prog_used.o"),
                 "-Werror=profile-instr-out-of-date", "-Werror=profile-instr-unprofiled"] + target + use)


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--cc", default=os.environ.get("CC", "clang"))
    a, rest = p.parse_known_args()
    CC = a.cc
    raise SystemExit(unittest.main(argv=[sys.argv[0]] + rest, verbosity=2))
