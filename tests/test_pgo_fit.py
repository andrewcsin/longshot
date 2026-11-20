"""The play profile's fit to the hot pieces (nx2/build.py: PGO_FIT_FLAGS, pgo_fit, pgo_fit_lines, compile_one). A lifted
function whose shape changed since the profile was recorded is built without its counts, and the build said nothing of it.
Game-free.

  1. pgo_fit reads clang's own two lines (as clang 23 prints them, singular and plural) into functions, mismatched and
     without counts, and nothing said as every function fitting.
  2. pgo_fit_lines: what the build says. Every count matching; some not; most not, where it says to record the profile
     again; pieces compiled before the fit was noted; no hot piece built with a profile, nothing.
  3. compile_one, with a stand-in compiler: the two warning flags go to a hot piece built with a profile and to nothing
     else, after the job's own command; the object's key is the one its flags give without them, so no object is built
     again for them; the fit is kept under that key, and a second build that takes the object as it is still has it.
  4. pgo_fit.json: saved and read back; a file that is not one is no fit and no failure.
  5. With a clang here that has its profile runtime: it prints those lines for a changed source and nothing for the
     same source, and the two flags change no byte of the object (what leaving them out of the key rests on) but a
     COFF header's time stamp, which every Windows compile writes anew (two compiles a second apart differ there).

python -I -B tests/test_pgo_fit.py
"""
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "third_party" / "a64-kit" / d) for d in ("lift", "tools")] + [str(ROOT / "nx2")]
import build  # noqa: E402
import toolchain  # noqa: E402

# (the numbers of functions in these lines and in the records below are authored for the test, not taken from a build)
OUT_OF_DATE = "warning: profile data may be out of date: of 300 functions, 280 have mismatched data that will be ignored " \
              "[-Wprofile-instr-out-of-date]\n"
MISSING = "warning: profile data may be incomplete: of 300 functions, 4 have no data [-Wprofile-instr-missing]\n"
ONE_MISSING = "warning: profile data may be incomplete: of 5 functions, 1 has no data [-Wprofile-instr-missing]\n"
# (a compiler that writes the object it is asked for, notes its arguments, and says clang's lines when asked for them)
STAND_IN = """import sys
a = sys.argv[1:]
open(a[a.index("-o") + 1], "wb").write(b"object")
open(a[a.index("-o") + 1] + ".args", "w").write("\\n".join(a))
if "-Wprofile-instr-out-of-date" in a:
    sys.stderr.write(%r)
if "-Wprofile-instr-missing" in a:
    sys.stderr.write(%r)
""" % (OUT_OF_DATE, MISSING)


class Lines(unittest.TestCase):
    def test_clangs_lines(self):
        self.assertEqual(build.pgo_fit(OUT_OF_DATE + MISSING + "2 warnings generated.\n"), [300, 280, 4])
        self.assertEqual(build.pgo_fit(ONE_MISSING), [5, 0, 1])
        self.assertEqual(build.pgo_fit(""), [0, 0, 0])
        self.assertEqual(build.pgo_fit(None), [0, 0, 0])
        self.assertEqual(build.pgo_fit("warning: something else [-Wother]\n"), [0, 0, 0])

    def test_what_the_build_says(self):
        # (fresh: the shape of a profile recorded with the translation it is used on; old: of one left from another
        # translation; short: of a short recording, few functions with counts and all of them matching)
        fits = {"a": [0, 0, 0], "b": [0, 0, 0], "c": [210, 10, 5], "d": [300, 280, 4], "fresh": [1000, 0, 60],
                "old": [1000, 300, 560], "short": [250, 0, 220]}
        with mock.patch.dict(build.PGO_FIT, fits, clear=True):
            self.assertEqual(build.pgo_fit_lines([]), [])
            self.assertEqual(build.pgo_fit_lines(["a", "b"]),
                             ["build: the play profile fits the hot pieces: every function's counts match"])
            some = build.pgo_fit_lines(["a", "c"])
            self.assertEqual(len(some), 1)
            self.assertIn("10 functions no longer match it", some[0])
            self.assertIn("5 have none; 195 of the 210 functions", some[0])
            self.assertEqual(build.pgo_fit_lines(["fresh"]), [
                "build: the play profile and the hot pieces: 0 functions no longer match it and are built without their "
                "counts, 60 have none; 940 of the 1000 functions in the pieces that have such are built with it"])
            old = build.pgo_fit_lines(["old"])
            self.assertIn("300 functions no longer match it", old[0])
            self.assertIn("560 have none; 140 of the 1000 functions", old[0])
            self.assertEqual(len(old), 2)   # (300 of the 440 it has counts for: out of date, though under half of all 1000)
            self.assertIn("out of date for this translation", old[1])
            self.assertEqual(len(build.pgo_fit_lines(["short"])), 1)   # (few functions in it, all matching: not out of date)
            most = build.pgo_fit_lines(["a", "d"])
            self.assertEqual(len(most), 2)
            self.assertIn("280 functions no longer match it", most[0])
            self.assertIn("out of date for this translation", most[1])
            self.assertIn("assets/profiles/README.md", most[1])
            part = build.pgo_fit_lines(["a", "b", "x"])
            self.assertIn("every function's counts match; 1 of the 3 pieces were compiled before this was noted", part[0])
            self.assertEqual(build.pgo_fit_lines(["x", "y"]),
                             ["build: the play profile's fit to the 2 hot pieces is not known: they were compiled before it "
                              "was noted"])


class Compile(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.d = Path(self.tmp.name)
        (self.d / "cc.py").write_text(STAND_IN, encoding="utf-8")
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
        # (kept under the key the job's own flags give: the two flags are in no key, so no object is built again for them)
        key = build.object_key(hot[1], hot[3], hot[4])
        self.assertEqual(Path(hot[2] + ".sha1").read_text(), key)
        self.assertEqual(dict(build.PGO_FIT), {key: [300, 280, 4]})
        self.assertFalse(set(build.PGO_FIT_FLAGS) & set(hot[3]))

    def test_a_cached_piece_still_says_it(self):
        hot = self.job("code_hot_0.c")
        build.compile_one(hot)
        key = build.PLANNED[(hot[1], hot[2])]
        path = str(self.d / "pgo_fit.json")
        build.pgo_fit_save(path)
        os.remove(hot[2] + ".args")
        with mock.patch.dict(build.PGO_FIT, {}, clear=True), mock.patch.dict(build.PLANNED, {}, clear=True):
            build.pgo_fit_load(path)
            self.assertEqual(build.compile_one(hot), (hot[1], 0.0, None))   # (the object as it is: nothing compiled)
            self.assertFalse(os.path.exists(hot[2] + ".args"))
            lines = build.pgo_fit_lines([build.PLANNED[(hot[1], hot[2])]])
        self.assertEqual(build.PLANNED.get((hot[1], hot[2])), key)
        self.assertIn("280 functions no longer match it", lines[0])
        self.assertEqual(len(lines), 2)

    def test_the_kept_file(self):
        path = str(self.d / "pgo_fit.json")
        build.PGO_FIT.update({"k1": [10, 1, 0], "k2": [0, 0, 0]})
        build.pgo_fit_save(path)
        with mock.patch.dict(build.PGO_FIT, {}, clear=True):
            build.pgo_fit_load(path)
            self.assertEqual(dict(build.PGO_FIT), {"k1": [10, 1, 0], "k2": [0, 0, 0]})
        for text in ("", "not json", "[1, 2]", '{"k": "x", "j": [1, 2]}'):
            Path(path).write_text(text, encoding="utf-8")
            with mock.patch.dict(build.PGO_FIT, {}, clear=True):
                build.pgo_fit_load(path)
                self.assertEqual(dict(build.PGO_FIT), {}, text)
        with mock.patch.dict(build.PGO_FIT, {}, clear=True):
            build.pgo_fit_load(str(self.d / "none.json"))
            self.assertEqual(dict(build.PGO_FIT), {})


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

# A Windows object's COFF header starts with its machine (x86-64, arm64); its TimeDateStamp is bytes 4 to 7
COFF_MACHINES = (b"\x64\x86", b"\x64\xaa")


def without_time_stamp(data):
    """an object's bytes with a COFF header's TimeDateStamp zeroed (the compile's time, nothing its flags choose)"""
    return data[:4] + bytes(4) + data[8:] if data[:2] in COFF_MACHINES and len(data) >= 20 else data


class RealClang(unittest.TestCase):
    """clang's own lines and the object's bytes, where a clang with its profile runtime and llvm-profdata is at hand"""

    def test_the_lines_and_the_same_object(self):
        cc = toolchain.find("clang")
        profdata = os.path.join(os.path.dirname(cc), "llvm-profdata" + (".exe" if os.name == "nt" else ""))
        with tempfile.TemporaryDirectory() as d:
            run = lambda cmd, **k: subprocess.run(cmd, cwd=d, capture_output=True, text=True, **k)
            Path(d, "a.c").write_text(SAME, encoding="utf-8")
            Path(d, "b.c").write_text(CHANGED, encoding="utf-8")
            exe = os.path.join(d, "a.exe")
            try:
                made = run([cc, "-O1", "-fprofile-instr-generate", "a.c", "-o", exe]).returncode == 0 and \
                    run([exe], env=dict(os.environ, LLVM_PROFILE_FILE=os.path.join(d, "a.profraw"))).returncode == 0 and \
                    run([profdata, "merge", "-o", "a.profdata", "a.profraw"]).returncode == 0
            except OSError:
                made = False
            if not made:
                self.skipTest("no clang with its profile runtime and llvm-profdata here")
            use = [cc, "-O2", "-Wno-everything", "-fprofile-instr-use=a.profdata"]
            same = run(use + ["-c", "a.c", "-o", "a.o"] + build.PGO_FIT_FLAGS)
            self.assertEqual((same.returncode, build.pgo_fit(same.stderr)), (0, [0, 0, 0]), same.stderr)
            asked = run(use + ["-c", "b.c", "-o", "b1.o"] + build.PGO_FIT_FLAGS)
            # (f2 and f3 changed shape: built without their counts; f4 is new: none)
            self.assertEqual((asked.returncode, build.pgo_fit(asked.stderr)), (0, [5, 2, 1]), asked.stderr)
            quiet = run(use + ["-c", "b.c", "-o", "b2.o"])
            self.assertEqual((quiet.returncode, quiet.stderr), (0, ""))
            self.assertEqual(without_time_stamp(Path(d, "b1.o").read_bytes()),
                             without_time_stamp(Path(d, "b2.o").read_bytes()))


if __name__ == "__main__":
    unittest.main()
