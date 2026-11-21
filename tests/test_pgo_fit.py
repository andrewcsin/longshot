"""The play profile's fit to the hot pieces (nx2/build.py: PGO_FIT_FLAGS, pgo_fit, pgo_fit_lines, pgo_fit_report, the kept
file, compile_one and main). A lifted function whose shape changed since the profile was recorded is built without its
counts, and the build said nothing of it. Game-free: every source, profile and diagnostic here is authored.

  1. pgo_fit reads clang's own lines (as clang 23 prints them, singular and plural) into a piece's record: its numbers,
     no profile data for the file at all, or nothing said (no function that differs, their number not said).
  2. pgo_fit_lines: what the build says. Every piece fitting; pieces with counts, with no data at all, said nothing of,
     not known; out of date only where clang gave every piece's number of functions.
  3. compile_one, with a stand-in compiler: the warning flags go to a hot piece built with a profile and to nothing else,
     after the job's own command; the object's key is the one its flags give without them.
  4. pgo_fit.json: saved and read back; records of the wrong shape, types or ranges, another stamp's file, a bigger or a
     deeply nested file are no records and no failure.
  5. build.main itself, with authored jobs and a stand-in compiler that says clang's lines as clang would for the flags it
     is given: a mixed build (one piece with counts, one said nothing of) gives no verdict on the whole profile; a piece
     with no data at all is not called a fit; a cache hit says the fit again; an unrelated file that fails twice leaves the
     hot pieces' records saved, so the next build says them; a malformed kept file does not stop the build; a build
     without a pieces profile neither reads nor writes the kept file and says nothing.
  6. With a clang here that has its profile runtime and llvm-profdata (--cc, else CC, else the build's own clang; the
     llvm-profdata clang itself names, so a ccache shim on PATH finds the real one): its lines for a changed source and
     nothing for the same source, its line for a source none of whose functions is in the profile, all of them warnings
     under -Werror, and the same object bytes with and without the flags but a COFF header's time stamp, which every
     Windows compile writes anew. Given --cc (as tests/run_all.py gives it) a clang without them fails the check instead
     of skipping it.

nx2/build.py is imported with the build's switches cleared, RX_MARCH set (no CPU probe with clang) and no child process
(no pkg-config on Linux): an import that starts a tool fails here.

python -I -B tests/test_pgo_fit.py [--cc CLANG]
"""
import contextlib
import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

RUN_ALL_ARGS = ["--cc", "clang"]

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "third_party" / "a64-kit" / d) for d in ("lift", "tools")] + [str(ROOT / "nx2")]
SWITCHES = ("RX_", "OOT_", "LONGSHOT_", "A64_", "HOS_")
CLEAN_ENV = {k: v for k, v in os.environ.items() if not k.startswith(SWITCHES)}


def no_child(*a, **k):
    raise AssertionError("a child process started while importing nx2/build.py: %r" % (a[:1],))


with mock.patch.dict(os.environ, dict(CLEAN_ENV, RX_MARCH="x86-64-v3"), clear=True), \
        mock.patch.object(subprocess, "run", side_effect=no_child), mock.patch.object(subprocess, "Popen", side_effect=no_child):
    import build  # noqa: E402

ASKED_CC = None   # (--cc: set in __main__)

# (the numbers of functions in these lines and in the records below are authored for the test, not taken from a build)
OUT_OF_DATE = "warning: profile data may be out of date: of 300 functions, 280 have mismatched data that will be ignored " \
              "[-Wprofile-instr-out-of-date]\n"
MISSING = "warning: profile data may be incomplete: of 300 functions, 4 have no data [-Wprofile-instr-missing]\n"
ONE_MISSING = "warning: profile data may be incomplete: of 5 functions, 1 has no data [-Wprofile-instr-missing]\n"
UNPROFILED = 'warning: no profile data available for file "code_hot_2.c" [-Wprofile-instr-unprofiled]\n'


def out_of_date(total, n):
    return "warning: profile data may be out of date: of %d functions, %d have mismatched data that will be ignored " \
           "[-Wprofile-instr-out-of-date]\n" % (total, n)


# (a compiler that writes the object it is asked for and notes its arguments; says.json gives, by object name, the lines
# clang would print, each with its warning group: printed only when the flags turn that group on, as clang does)
STAND_IN = """import json, os, sys
a = sys.argv[1:]
obj = a[a.index("-o") + 1]
here = os.path.dirname(os.path.abspath(__file__))
with open(os.path.join(here, "calls.log"), "a", encoding="utf-8") as f:
    f.write(os.path.basename(obj) + "\\n")
with open(obj + ".args", "w", encoding="utf-8") as f:
    f.write("\\n".join(a))
with open(os.path.join(here, "says.json"), encoding="utf-8") as f:
    says = json.load(f)
name = os.path.basename(obj)
if name in says.get("fail", []):
    sys.stderr.write("error: an authored failure\\n")
    sys.exit(1)
with open(obj, "wb") as f:
    f.write(b"object")
for group, line in says.get(name, []):
    if group in a:
        sys.stderr.write(line)
"""


class Lines(unittest.TestCase):
    def test_clangs_lines(self):
        self.assertEqual(build.pgo_fit(OUT_OF_DATE + MISSING + "2 warnings generated.\n"), ["counts", 300, 280, 4])
        self.assertEqual(build.pgo_fit(ONE_MISSING), ["counts", 5, 0, 1])
        self.assertEqual(build.pgo_fit(UNPROFILED + "1 warning generated.\n"), ["unprofiled"])
        self.assertEqual(build.pgo_fit(""), ["fit"])
        self.assertEqual(build.pgo_fit(None), ["fit"])
        self.assertEqual(build.pgo_fit("warning: something else [-Wother]\n"), ["fit"])

    def test_what_the_build_says(self):
        fits = {"a": ["fit"], "b": ["fit"], "c": ["counts", 210, 10, 5], "d": ["counts", 300, 280, 4],
                "fresh": ["counts", 1000, 0, 60], "old": ["counts", 1000, 300, 560], "short": ["counts", 250, 0, 220],
                "u": ["unprofiled"], "six": ["counts", 10, 6, 0]}
        with mock.patch.dict(build.PGO_FIT, fits, clear=True):
            self.assertEqual(build.pgo_fit_lines([]), [])
            self.assertEqual(build.pgo_fit_lines(["a", "b"]), [
                "build: the play profile fits the 2 hot pieces: in none of them does clang name a function that no longer "
                "matches it or has no counts in it"])
            self.assertEqual(build.pgo_fit_lines(["fresh"]), [
                "build: the play profile and the 1 hot pieces: 1 piece with functions built without their counts: of their "
                "1000 functions, 0 no longer match it and 60 have no counts in it"])
            old = build.pgo_fit_lines(["old"])   # (300 of the 440 it has counts for: out of date, though under half of 1000)
            self.assertIn("of their 1000 functions, 300 no longer match it and 560 have no counts in it", old[0])
            self.assertEqual(len(old), 2)
            self.assertIn("out of date for this translation", old[1])
            self.assertIn("assets/profiles/README.md", old[1])
            self.assertEqual(len(build.pgo_fit_lines(["short"])), 1)   # (few functions in it, all matching: not out of date)
            both = build.pgo_fit_lines(["c", "d"])   # (290 of the 501 it has counts for)
            self.assertIn("2 pieces with functions built without their counts: of their 510 functions, 290", both[0])
            self.assertIn("out of date for this translation", both[1])
            # (BeanBot's mixture: 6 of 10 in one piece, and one piece clang said nothing of, whose number is not known)
            mixed = build.pgo_fit_lines(["a", "six"])
            self.assertIn("1 piece with functions built without their counts: of their 10 functions, 6", mixed[0])
            self.assertIn("1 piece in which clang names no such function", mixed[0])
            self.assertEqual(len(mixed), 2)
            self.assertNotIn("out of date for this translation", mixed[1])
            self.assertIn("is not said: clang gave the number of functions of 1 of the 2 pieces", mixed[1])
            unprofiled = build.pgo_fit_lines(["a", "u"])
            self.assertEqual(unprofiled, [
                "build: the play profile and the 2 hot pieces: 1 piece with no counts in it at all (clang: no profile data "
                "for the file); 1 piece in which clang names no such function"])
            part = build.pgo_fit_lines(["a", "b", "x"])
            self.assertIn("2 pieces in which clang names no such function; 1 piece not known", part[0])
            self.assertEqual(len(part), 1)
            self.assertIn("4 pieces not known", build.pgo_fit_lines(["x", "y", "z", "w"])[0])
            stale_unknown = build.pgo_fit_lines(["d", "x"])   # (a cached piece with no record: no verdict either)
            self.assertIn("is not said: clang gave the number of functions of 1 of the 2 pieces", stale_unknown[1])


class KeptFile(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="longshot-pgo-fit-\u00e9-")
        self.path = os.path.join(self.tmp.name, "pgo_fit.json")
        self.addCleanup(self.tmp.cleanup)
        p = mock.patch.dict(build.PGO_FIT, {}, clear=True)
        p.start()
        self.addCleanup(p.stop)

    def load(self, text, stamp="s1"):
        Path(self.path).write_text(text, encoding="utf-8")
        with mock.patch.dict(build.PGO_FIT, {}, clear=True):
            build.pgo_fit_load(self.path, stamp)
            return dict(build.PGO_FIT)

    def test_saved_and_read_back(self):
        recs = {"k1": ["counts", 10, 1, 0], "k2": ["fit"], "k3": ["unprofiled"]}
        build.PGO_FIT.update(recs)
        build.pgo_fit_save(self.path, "s1")
        self.assertEqual(self.load(Path(self.path).read_text(encoding="utf-8")), recs)
        self.assertEqual(self.load(Path(self.path).read_text(encoding="utf-8"), "another compiler"), {})
        self.assertEqual(os.listdir(self.tmp.name), ["pgo_fit.json"])   # (no temporary file left)

    def test_a_save_keeps_another_builds_records(self):
        build.PGO_FIT.update({"k1": ["fit"]})
        build.pgo_fit_save(self.path, "s1")
        with mock.patch.dict(build.PGO_FIT, {"k2": ["unprofiled"], "k1": ["counts", 4, 1, 0]}, clear=True):
            build.pgo_fit_save(self.path, "s1")
        self.assertEqual(self.load(Path(self.path).read_text(encoding="utf-8")),
                         {"k1": ["counts", 4, 1, 0], "k2": ["unprofiled"]})

    def test_what_is_not_a_record(self):
        def kept(fits, fmt=2, stamp="s1"):
            return json.dumps({"format": fmt, "stamp": stamp, "fits": fits})
        good = ["counts", 10, 1, 0]
        for bad in ([10, None, 0], ["counts", 10, None, 0], ["counts", 10, -1, 2], ["counts", 10, 8, 3],
                    ["counts", 10, 0, 0], ["counts", 10.0, 1, 0], ["counts", True, 1, 0], ["counts", "10", 1, 0],
                    ["counts", 10, 1], ["fit", 1], ["other"], "fit", 3, None, {"a": 1}):
            with self.subTest(bad=bad):
                self.assertEqual(self.load(kept({"bad": bad, "good": good})), {"good": good})
        for text in ("", "not json", "[1, 2]", '{"k": ["fit"]}', kept({"k": ["fit"]}, fmt=1), kept({"k": ["fit"]}, stamp="s2"),
                     kept([["fit"]]), "[" * 100000 + "]" * 100000,
                     kept({"k": ["fit"], "pad": "x" * (build.PGO_FIT_MAX_BYTES + 1)})):
            with self.subTest(text=text[:40]):
                self.assertEqual(self.load(text), {})
        with mock.patch.dict(build.PGO_FIT, {}, clear=True):
            build.pgo_fit_load(os.path.join(self.tmp.name, "none.json"), "s1")
            self.assertEqual(dict(build.PGO_FIT), {})


class Compile(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory(prefix="longshot-pgo-fit-\u00e9-")
        self.d = Path(self.tmp.name)
        (self.d / "cc.py").write_text(STAND_IN, encoding="utf-8")
        (self.d / "says.json").write_text(json.dumps({"code_hot_0.o": [["-Wprofile-instr-out-of-date", OUT_OF_DATE],
                                                                        ["-Wprofile-instr-missing", MISSING]]}),
                                          encoding="utf-8")
        self.patches = [mock.patch.object(build, "OBJ_CACHE", str(self.d / "objcache")),
                        mock.patch.object(build, "GATE", None), mock.patch.dict(build.PGO_FIT, {}, clear=True),
                        mock.patch.dict(build.PLANNED, {}, clear=True)]
        for p in self.patches:
            p.start()

    def tearDown(self):
        for p in self.patches:
            p.stop()
        self.tmp.cleanup()

    def job(self, name, profile=True):
        src = self.d / name
        src.write_text("void f_%s(void) {}\n" % name[:-2], encoding="utf-8")   # (its own text: the object key follows it)
        fl = [str(self.d / "cc.py"), "-O2"] + (["-fprofile-instr-use=" + str(self.d / "p.prof")] if profile else [])
        return sys.executable, str(src), str(self.d / (name[:-2] + ".o")), fl, b"deps"

    def args(self, job):
        return Path(job[2] + ".args").read_text(encoding="utf-8").split("\n")

    def test_asked_of_a_hot_piece_with_a_profile_only(self):
        hot, cold, plain = self.job("code_hot_0.c"), self.job("code_000.c"), self.job("code_hot_1.c", profile=False)
        for job in (hot, cold, plain):
            self.assertEqual(build.compile_one(job)[2], None)
        # (after the job's own command, which the compile database names)
        self.assertEqual(self.args(hot), hot[3][1:] + ["-c", hot[1], "-o", hot[2]] + build.PGO_FIT_FLAGS)
        self.assertEqual(self.args(cold), cold[3][1:] + ["-c", cold[1], "-o", cold[2]])
        self.assertEqual(self.args(plain), plain[3][1:] + ["-c", plain[1], "-o", plain[2]])
        # (kept under the key the job's own flags give: the flags are in no key, so no object is built again for them)
        key = build.object_key(hot[1], hot[3], hot[4])
        self.assertEqual(Path(hot[2] + ".sha1").read_text(), key)
        self.assertEqual(dict(build.PGO_FIT), {key: ["counts", 300, 280, 4]})
        self.assertFalse(set(build.PGO_FIT_FLAGS) & set(hot[3]))


class Reported(Exception):
    """main got past the compile and the fit's lines, to the objects' re-keying: the link would come next"""


class Coordinator(unittest.TestCase):
    """build.main with authored jobs: the lift's files, the profile and the compiler's lines are the test's own"""

    def setUp(self):
        tmp = tempfile.TemporaryDirectory(prefix="longshot-pgo-fit-\u00e9-")
        self.addCleanup(tmp.cleanup)
        self.work = Path(tmp.name)
        self.gen = self.work / "gen"
        self.gen.mkdir()
        for name in ("code_000.c", "code_hot_0.c", "code_hot_1.c", "code_hot_2.c", "a64_table.c", "a64_hooks.c", "a64_suyu.c"):
            (self.gen / name).write_text("/* authored fixture, not lifted game code: %s */\n" % name, encoding="utf-8")
        (self.work / "image").mkdir()
        (self.work / "image" / "image.json").write_text(json.dumps({
            "base": 0, "modules": [{"name": "main", "build_id": "authored-fixture"}]}), encoding="utf-8")
        self.profile = self.work / "authored.profdata"
        self.profile.write_bytes(b"authored profile bytes: hashed by the build, read by the stand-in compiler never")
        self.cc_py = self.work / "cc.py"
        self.cc_py.write_text(STAND_IN, encoding="utf-8")
        self.kept = self.work / "pgo_fit.json"

    def build(self, says, pgo=True, fail=()):
        """one build.main run as a new process would make it; (its status, or "linked" past the fit's lines; what it printed)"""
        (self.work / "says.json").write_text(json.dumps(dict(says, fail=list(fail))), encoding="utf-8")
        real_popen = subprocess.Popen

        def popen(args, **k):
            if args[0] != "authored-clang":
                raise AssertionError("unexpected child: %r" % (args[:1],))
            return real_popen([sys.executable, str(self.cc_py)] + list(args[1:]), **k)

        env = dict(CLEAN_ENV, LONGSHOT_MEM_GATE="0", RX_MARCH="x86-64-v3")
        out = io.StringIO()
        with contextlib.ExitStack() as stack:
            stack.enter_context(mock.patch.dict(os.environ, env, clear=True))
            stack.enter_context(mock.patch.object(build.kit, "WORK", str(self.work)))
            stack.enter_context(mock.patch.object(build.kit, "wait_for_quiet"))
            stack.enter_context(mock.patch.object(build, "OBJ_CACHE", str(self.work / "objcache")))
            stack.enter_context(mock.patch.object(build, "OBJ_STORE", None))
            stack.enter_context(mock.patch.object(build, "KEPT", {}))
            stack.enter_context(mock.patch.object(build, "PLANNED", {}))
            stack.enter_context(mock.patch.dict(build.PGO_FIT, {}, clear=True))
            stack.enter_context(mock.patch.object(build, "PGO", str(self.profile) if pgo else ""))
            stack.enter_context(mock.patch.object(build, "target", return_value=["--target=x86_64-fixture"]))
            stack.enter_context(mock.patch.object(build.toolchain, "find", return_value="authored-clang"))
            stack.enter_context(mock.patch.object(build.toolchain, "need", side_effect=lambda path: path))
            stack.enter_context(mock.patch.object(build.third_party_objects, "stamp", return_value="authored-tool-stamp"))
            stack.enter_context(mock.patch.object(build.third_party_objects, "folder", return_value=None))
            stack.enter_context(mock.patch.object(build, "ffmpeg_version_key", return_value=b""))
            stack.enter_context(mock.patch.object(build.version, "define", return_value="-DLONGSHOT_VERSION=fixture"))
            stack.enter_context(mock.patch.object(build.version, "describe", return_value="authored-fixture"))
            stack.enter_context(mock.patch.object(build, "light_flags_work", return_value=True))
            stack.enter_context(mock.patch.object(build, "rekey_depfiles", side_effect=Reported))
            stack.enter_context(mock.patch.object(build.subprocess, "Popen", side_effect=popen))
            stack.enter_context(mock.patch.object(build.subprocess, "run", side_effect=AssertionError("unexpected child")))
            stack.enter_context(mock.patch.object(sys, "argv", ["build.py"]))
            stack.enter_context(contextlib.redirect_stdout(out))
            try:
                status = build.main()
            except Reported:
                status = "linked"
        return status, [line for line in out.getvalue().splitlines() if line.startswith("build: ") and "play profile" in line]

    def calls(self):
        p = self.work / "calls.log"
        return p.read_text(encoding="utf-8").split() if p.exists() else []

    def test_a_mixed_build_gives_no_verdict_and_a_cache_hit_says_it_again(self):
        # (one piece with 6 of its 10 functions changed, one clang says nothing of, one with no function in the profile)
        says = {"code_hot_0.o": [["-Wprofile-instr-out-of-date", out_of_date(10, 6)]],
                "code_hot_2.o": [["-Wprofile-instr-unprofiled", UNPROFILED]]}
        status, lines = self.build(says)
        self.assertEqual(status, "linked")
        self.assertEqual(len(lines), 2, lines)
        self.assertIn("the 3 hot pieces: 1 piece with functions built without their counts: of their 10 functions, 6 no "
                      "longer match it", lines[0])
        self.assertIn("1 piece with no counts in it at all", lines[0])
        self.assertIn("1 piece in which clang names no such function", lines[0])
        self.assertNotIn("out of date for this translation", lines[1])
        self.assertIn("not said", lines[1])
        first = self.calls()
        self.assertIn("code_hot_0.o", first)
        self.assertTrue(self.kept.exists())
        again_status, again = self.build(says)   # (every object as it is: nothing compiled, the same lines)
        self.assertEqual((again_status, again), ("linked", lines))
        self.assertEqual(self.calls(), first)

    def test_a_stale_profile_and_one_that_fits(self):
        says = {"code_hot_%d.o" % i: [["-Wprofile-instr-out-of-date", out_of_date(20, 15)]] for i in range(3)}
        status, lines = self.build(says)
        self.assertEqual(status, "linked")
        self.assertIn("of their 60 functions, 45 no longer match it", lines[0])
        self.assertIn("out of date for this translation", lines[1])
        for name in ("code_hot_0.c", "code_hot_1.c", "code_hot_2.c"):   # (a new translation: the pieces' text changes)
            (self.gen / name).write_text("/* authored fixture, translated again: %s */\n" % name, encoding="utf-8")
        status, lines = self.build({})
        self.assertEqual(lines, ["build: the play profile fits the 3 hot pieces: in none of them does clang name a function "
                                 "that no longer matches it or has no counts in it"])

    def test_an_unrelated_failure_then_a_build_that_compiles(self):
        says = {"code_hot_0.o": [["-Wprofile-instr-out-of-date", out_of_date(10, 6)],
                                 ["-Wprofile-instr-missing", "warning: profile data may be incomplete: of 10 functions, 1 "
                                                             "has no data [-Wprofile-instr-missing]\n"]]}
        status, lines = self.build(says, fail=["a64_table.o"])
        self.assertEqual((status, lines), (1, []))   # (tried twice, then the build stops: the fit is not said)
        self.assertEqual(self.calls().count("a64_table.o"), 2)
        status, lines = self.build(says)   # (the hot pieces are taken as they are; their records were kept)
        self.assertEqual(status, "linked")
        self.assertEqual(self.calls().count("code_hot_0.o"), 1)
        self.assertIn("of their 10 functions, 6 no longer match it and 1 have no counts in it", lines[0])
        self.assertNotIn("not known", lines[0])

    def test_a_malformed_kept_file_does_not_stop_the_build(self):
        status, lines = self.build({})
        self.assertEqual(status, "linked")
        kept = json.loads(self.kept.read_text(encoding="utf-8"))
        keys = list(kept.get("fits", kept))   # (the hot pieces' object keys: the records below are theirs)
        self.assertEqual(len(keys), 3)
        made = self.calls()
        for bad in ([10, None, 0], ["counts", 10, None, 0], ["counts", 10, -1, 0], ["counts", 10, 9, 9], [1, 2, 3]):
            for text in (json.dumps({"format": 2, "stamp": "authored-tool-stamp", "fits": {k: bad for k in keys}}),
                         json.dumps({k: bad for k in keys})):
                with self.subTest(text=text[:60]):
                    self.kept.write_text(text, encoding="utf-8")
                    status, lines = self.build({})
                    self.assertEqual(status, "linked")
                    self.assertEqual(lines[0], "build: the play profile and the 3 hot pieces: 3 pieces not known (no record "
                                     "here of a compile with a profile: compiled before this was noted, or taken from "
                                     "another work folder's objects; not compiled again for this)")
        for text in ("[" * 100000, "{" * 3 + "x" * (2 << 20)):
            with self.subTest(text=text[:20]):
                self.kept.write_text(text, encoding="utf-8")
                status, lines = self.build({})
                self.assertEqual(status, "linked")
                self.assertIn("3 pieces not known", lines[0])
        self.assertEqual(self.calls(), made)   # (nothing compiled again for the report)

    def test_no_pieces_profile_no_line_and_no_kept_file(self):
        self.kept.write_text("[" * 100000, encoding="utf-8")   # (read, it would be no record: unread, it is left as it is)
        with mock.patch.object(build, "pgo_fit_read", side_effect=AssertionError("pgo_fit.json read")):
            status, lines = self.build({"code_hot_0.o": [["-Wprofile-instr-out-of-date", out_of_date(10, 6)]]}, pgo=False)
        self.assertEqual((status, lines), ("linked", []))
        self.assertEqual(self.kept.read_text(encoding="utf-8"), "[" * 100000)
        args = (self.work / "build" / "obj" / "code_hot_0.o.args").read_text(encoding="utf-8").split("\n")
        self.assertFalse(set(build.PGO_FIT_FLAGS) & set(args))


SAME = """int f1(int x) { return x > 3 ? x * 2 : x + 1; }
int f2(int x) { int s = 0; for (int i = 0; i < x; i++) s += i; return s; }
int f3(int x) { if (x & 1) return 7; return 9; }
int main(void) { return f1(5) + f2(10) + f3(2) > 0 ? 0 : 1; }
"""
CHANGED = """int f1(int x) { return x > 3 ? x * 2 : x + 1; }
int f2(int x) { int s = 0; for (int i = 0; i < x; i++) { if (i & 2) s += i; else s -= 1; } return s; }
int f3(int x) { if (x & 1) return 7; if (x & 4) return 8; return 9; }
int f4(int x) { return x ? 1 : 2; }
int main(void) { return f1(5) + f2(10) + f3(2) + f4(1) > 0 ? 0 : 1; }
"""
# (no function of it is in the profile: clang's whole-file line)
DISJOINT = """int g1(int x) { return x > 3 ? x * 2 : x + 1; }
int g2(int x) { if (x & 1) return 7; return 9; }
"""

# A Windows object's COFF header starts with its machine (x86-64, arm64); its TimeDateStamp is bytes 4 to 7
COFF_MACHINES = (b"\x64\x86", b"\x64\xaa")


def without_time_stamp(data):
    """an object's bytes with a COFF header's TimeDateStamp zeroed (the compile's time, nothing its flags choose)"""
    return data[:4] + bytes(4) + data[8:] if data[:2] in COFF_MACHINES and len(data) >= 20 else data


def find_clang():
    """(clang, its llvm-profdata, why not): --cc, else CC, else the build's own clang (toolchain.find: LONGSHOT_MINGW's
    llvm-mingw, else clang on PATH). llvm-profdata as clang names it (-print-prog-name: a ccache shim runs the real
    clang, which names the one beside itself), else on PATH, plain or with clang's major version, else beside clang"""
    import toolchain
    given = ASKED_CC or os.environ.get("CC") or toolchain.find("clang")
    cc = shutil.which(given) or (given if os.path.isfile(given) else None)
    if not cc:
        return None, None, "no compiler %s" % given
    try:
        version = subprocess.run([cc, "--version"], capture_output=True, text=True).stdout
        named = subprocess.run([cc, "-print-prog-name=llvm-profdata"], capture_output=True, text=True).stdout.strip()
    except OSError as e:
        return None, None, "%s does not run: %s" % (cc, e)
    if "clang" not in version.lower():
        return None, None, "%s is not clang" % cc
    major = re.search(r"clang version (\d+)", version)
    exe = ".exe" if os.name == "nt" else ""
    for c in [named, "llvm-profdata"] + (["llvm-profdata-" + major.group(1)] if major else []) + \
            [os.path.join(os.path.dirname(os.path.realpath(cc)), "llvm-profdata" + exe)]:
        found = shutil.which(c) if c else None
        if found or (c and os.path.isabs(c) and os.path.isfile(c)):
            return cc, found or c, None
    return cc, None, "no llvm-profdata for %s" % cc


class RealClang(unittest.TestCase):
    """clang's own lines and the object's bytes, where a clang with its profile runtime and llvm-profdata is at hand"""

    def missing(self, why):
        if ASKED_CC:   # (tests/run_all.py names the compiler: there, a clang without them is a failure, not a skip)
            self.fail(why + " (--cc %s given)" % ASKED_CC)
        self.skipTest(why)

    def test_the_lines_under_werror_and_the_same_object(self):
        cc, profdata, why = find_clang()
        if why:
            self.missing(why)
        with tempfile.TemporaryDirectory(prefix="longshot-pgo-fit-\u00e9-") as d:
            run = lambda cmd, **k: subprocess.run(cmd, cwd=d, capture_output=True, text=True, encoding="utf-8",
                                                  errors="replace", **k)
            Path(d, "a.c").write_text(SAME, encoding="utf-8")
            Path(d, "b.c").write_text(CHANGED, encoding="utf-8")
            Path(d, "c.c").write_text(DISJOINT, encoding="utf-8")
            exe = os.path.join(d, "a.exe")
            steps = [("the profile runtime", [cc, "-O1", "-fprofile-instr-generate", "a.c", "-o", exe], {}),
                     ("the instrumented program", [exe], {"env": dict(os.environ, LLVM_PROFILE_FILE=os.path.join(d, "a.profraw"))}),
                     ("llvm-profdata", [profdata, "merge", "-o", "a.profdata", "a.profraw"], {})]
            for what, cmd, k in steps:
                try:
                    r = run(cmd, **k)
                except OSError as e:
                    r = subprocess.CompletedProcess(cmd, -1, "", str(e))
                if r.returncode:
                    self.missing("%s: %s failed: %s" % (cc, what, (r.stderr or r.stdout)[-400:]))
            # (a -Werror in the job's own flags: the profile's lines stay warnings)
            use = [cc, "-O2", "-Wno-everything", "-Werror", "-fprofile-instr-use=a.profdata"]
            same = run(use + ["-c", "a.c", "-o", "a.o"] + build.PGO_FIT_FLAGS)
            self.assertEqual((same.returncode, same.stderr, build.pgo_fit(same.stderr)), (0, "", ["fit"]))
            asked = run(use + ["-c", "b.c", "-o", "b1.o"] + build.PGO_FIT_FLAGS)
            # (f2 and f3 changed shape: built without their counts; f4 is new: none)
            self.assertEqual((asked.returncode, build.pgo_fit(asked.stderr)), (0, ["counts", 5, 2, 1]), asked.stderr)
            alone = run(use + ["-c", "c.c", "-o", "c.o"] + build.PGO_FIT_FLAGS)
            self.assertEqual(alone.returncode, 0, alone.stderr)
            self.assertIn('no profile data available for file "c.c"', alone.stderr)
            self.assertEqual(build.pgo_fit(alone.stderr), ["unprofiled"])
            quiet = run(use + ["-c", "b.c", "-o", "b2.o"])
            self.assertEqual((quiet.returncode, quiet.stderr), (0, ""))
            self.assertEqual(without_time_stamp(Path(d, "b1.o").read_bytes()),
                             without_time_stamp(Path(d, "b2.o").read_bytes()))


if __name__ == "__main__":
    if "--cc" in sys.argv:
        i = sys.argv.index("--cc")
        ASKED_CC = sys.argv[i + 1]
        del sys.argv[i:i + 2]
    unittest.main()
