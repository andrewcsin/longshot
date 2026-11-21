"""The play profile for the runtime's own files (RX_PGO_RT, nx2/build.py rt_profile_flags). Game-free.

The build's own job plan (build.main up to its compile, with no compiler run): off unless set; RX_PGO_RT=gen gives every
runtime file (host/*.c, and on Linux the executable's host/posix files) the counting flags with atomic adds, never the
counters' writer host/pgo_rt.c, which is in the executable then, as in a combined RX_PGO=gen build; a profile is read once
and every runtime file compiles from a copy of its bytes named by their hash, so a profile merged again at the same path
during the build cannot reach them; and a build that compiles no runtime file (the renderer alone, the release's
third-party objects) never opens it, a missing one included. Then what the build does after the compile (rt_profile_report:
how many of each file's functions clang's notes leave with counts; a file whose every function is out of date has none,
and none anywhere stops the build), and the same through build.main with a fake compiler: a profile of nothing in this
runtime, a first build stopped by another file's failure after the runtime's objects were stamped and cached, then the
build again, reusing them from the folder or from the cache, still refuses it; and a build with another profile, stopped
after it put its own object and notes in place of one runtime file's but before it stamped them, leaves the first
profile's old stamp nothing to vouch for: built with that profile again, every runtime object and its notes are that
profile's. Then the clang a counting build needs, that the lift key leaves it out, and that a dev.py pack with it builds
the game.

Then, with clang on Windows, the loop it is for, as the build compiles and links it: a program counting its branches with
RT_GEN beside host/pgo_rt.c, linked with the game's manifest and run with HOS_PGO=<file> under a folder with a UTF-8 name.
It calls one function 100,000 times, asks for <file>.reset, calls it 1,000,000 times on four threads at once, then asks
for <file>.dump: the merged profile has exactly the 1,000,000 (atomic adds, and nothing from before the reset). A run whose
profile cannot be put in place keeps <file>.dump and says why, then writes it once it can. The program built again with the
merged profile finds every function's counts; a changed function and a file the profile has nothing of are noted by clang
through the runtime files' -Wno-everything.

    python -I -B tests/test_rt_profile_build.py [--cc clang]
"""
import argparse
import ast
import contextlib
import hashlib
import importlib.util
import io
import os
from pathlib import Path
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
SOURCE = Path(os.environ.get("LONGSHOT_BUILD_TEST_SOURCE", ROOT / "nx2" / "build.py"))
CLEAN = ("RX_", "OOT_", "LONGSHOT_", "HOS_")


def clean_env(**extra):
    env = {k: v for k, v in os.environ.items() if not k.startswith(CLEAN) and k not in ("CC", "CXX")}
    env.update(extra)
    return env


# (imported with the build's switches cleared and RX_MARCH given: the import asks clang for the native CPU otherwise)
spec = importlib.util.spec_from_file_location("rt_profile_build", SOURCE)
build = importlib.util.module_from_spec(spec)
with mock.patch.dict(os.environ, clean_env(RX_MARCH="x86-64-v3"), clear=True):
    spec.loader.exec_module(build)
CC = None


def profiling(fl):
    """a job's profile flags: counting, using a profile and its hash, clang's notes on it"""
    return [f for f in fl if f.startswith(("-fprofile-", "-Wprofile-", "-DLONGSHOT_PROFILE_SHA1=", "-DLONGSHOT_VK_PROFILE_SHA1=",
                                           "-DLONGSHOT_RT_PROFILE_SHA1="))]


class Planned(Exception):
    pass


class Plan(unittest.TestCase):
    """build.main's jobs, captured where it plans them, before anything is compiled"""

    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="longshot-rt-plan-")
        self.addCleanup(temporary.cleanup)
        self.work = Path(temporary.name)
        for gen in (self.work / "gen", self.work / "sa" / "gen"):
            gen.mkdir(parents=True)
            for name in ("code_000.c", "code_hot_0.c", "a64_table.c", "a64_hooks.c", "a64_suyu.c", "a64_stubs.c", "hos_image.c",
                         "nvn2_exports.c"):
                (gen / name).write_text("/* authored planning fixture, not lifted game code */\n", encoding="utf-8")

    def plan(self, pgo_rt=None, pgo="", game_only=True, vk_only=False, third_party=False, headers=None):
        """(jobs by source path, the build's output, whether it checked the clang for a counting build)"""
        jobs = {}

        def capture(planned):
            jobs.update({os.path.normpath(job[1]): job for job in planned})
            raise Planned()

        env = clean_env(LONGSHOT_TIMES="authored-build-times.json", LONGSHOT_MEM_GATE="0")
        if pgo_rt is not None:
            env["RX_PGO_RT"] = pgo_rt
        if game_only:
            env["RX_GAME_ONLY"] = "1"
        if vk_only:
            env["RX_VK_ONLY"] = "1"
        argv = ["build.py", "--standalone"] + (["--third-party-objects", str(self.work / "tp")] if third_party else [])
        out, writer = io.StringIO(), mock.Mock()
        with contextlib.ExitStack() as stack:
            stack.enter_context(mock.patch.dict(os.environ, env, clear=True))
            stack.enter_context(mock.patch.object(build.kit, "WORK", str(self.work)))
            stack.enter_context(mock.patch.object(build.kit, "wait_for_quiet"))
            stack.enter_context(mock.patch.object(build, "OBJ_CACHE", str(self.work / "objcache")))
            stack.enter_context(mock.patch.object(build, "OBJ_STORE", None))
            stack.enter_context(mock.patch.object(build, "KEPT", {}))
            stack.enter_context(mock.patch.object(build, "PLANNED", {}))
            stack.enter_context(mock.patch.object(build, "RT_NOTES", {}, create=True))   # (create: the plan runs on any build.py)
            stack.enter_context(mock.patch.object(build, "PGO", pgo))
            stack.enter_context(mock.patch.object(build, "target", return_value=["--target=x86_64-fixture"]))
            stack.enter_context(mock.patch.object(build.toolchain, "find", return_value="authored-clang"))
            stack.enter_context(mock.patch.object(build.toolchain, "need", side_effect=lambda path: path))
            stack.enter_context(mock.patch.object(build.third_party_objects, "stamp", return_value="authored-tool-stamp"))
            stack.enter_context(mock.patch.object(build.third_party_objects, "folder", return_value=None))
            stack.enter_context(mock.patch.object(build.third_party_objects, "is_third_party", return_value=True))
            stack.enter_context(mock.patch.object(build, "ffmpeg_version_key", return_value=b""))
            stack.enter_context(mock.patch.object(build, "dav1d_windows", return_value=None))
            stack.enter_context(mock.patch.object(build, "light_flags_work", return_value=True))
            stack.enter_context(mock.patch.object(build, "vulkan_headers", return_value=headers or [None, None, None]))
            stack.enter_context(mock.patch.object(build.version, "define", return_value="-DLONGSHOT_VERSION=fixture"))
            stack.enter_context(mock.patch.object(build.version, "describe", return_value="authored-fixture"))
            if hasattr(build, "pgo_writer_supported"):
                stack.enter_context(mock.patch.object(build, "pgo_writer_supported", writer))
            stack.enter_context(mock.patch.object(build, "plan_jobs", side_effect=capture))
            stack.enter_context(mock.patch.object(build.subprocess, "Popen", side_effect=AssertionError("unexpected child")))
            stack.enter_context(mock.patch.object(build.subprocess, "run", side_effect=AssertionError("unexpected child")))
            stack.enter_context(mock.patch.object(sys, "argv", argv))
            stack.enter_context(contextlib.redirect_stdout(out))
            try:
                result = build.main()
            except Planned:
                result = "planned"
        return result, jobs, out.getvalue(), writer.called

    def runtime(self, jobs):
        """the runtime's own files' jobs (host/*.c, host/posix/*.c), the counters' writer apart"""
        host = str(ROOT / "host")
        return {s: j for s, j in jobs.items() if s.startswith(host) and os.path.basename(s) != "pgo_rt.c"}

    def writer(self, jobs):
        return [j for s, j in jobs.items() if os.path.basename(s) == "pgo_rt.c"]

    def test_off_unless_set(self):
        for value in (None, ""):
            with self.subTest(value=value):
                result, jobs, said, checked = self.plan(value)
                self.assertEqual(result, "planned")
                self.assertTrue(self.runtime(jobs))
                for job in jobs.values():
                    self.assertFalse(profiling(job[3]), job[1])
                self.assertEqual(self.writer(jobs), [])
                self.assertFalse(checked)
                self.assertNotIn("RX_PGO_RT", said)

    def test_counting_build(self):
        for pgo in ("", "gen"):   # (alone, and with the hot pieces counting too: one writer for both)
            with self.subTest(pgo=pgo):
                result, jobs, said, checked = self.plan("gen", pgo=pgo)
                self.assertEqual(result, "planned")
                self.assertIn("HOS_PGO=<file>", said)
                gen = ["-fprofile-instr-generate", "-fprofile-update=atomic", "-mllvm", "-disable-vp=true"]
                self.assertEqual(build.RT_GEN, gen)
                for src, job in self.runtime(jobs).items():
                    fl = job[3]
                    self.assertTrue(any(fl[i:i + len(gen)] == gen for i in range(len(fl))), (src, fl))
                writer, = self.writer(jobs)
                self.assertFalse(profiling(writer[3]))   # (the writer counts nothing)
                for src, job in jobs.items():
                    if not src.startswith(str(ROOT / "host")):   # (the lifted code: the hot pieces' own RX_PGO, nothing else)
                        has = "-fprofile-instr-generate" in job[3]
                        self.assertEqual(has, pgo == "gen" and "code_hot" in src, src)
                        self.assertNotIn("-fprofile-update=atomic", job[3], src)
                self.assertTrue(checked, "a counting build checks its clang")

    def test_profile_is_read_once_and_compiled_from_a_copy(self):
        profile = self.work / "rt.profdata"
        profile.write_bytes(b"authored profile one")
        result, jobs, said, checked = self.plan(str(profile))
        self.assertEqual(result, "planned")
        self.assertFalse(checked)
        self.assertEqual(self.writer(jobs), [])
        sha = hashlib.sha1(b"authored profile one").hexdigest()[:16]
        copy = self.work / "sa" / "build" / "rt_profile" / (sha + ".profdata")
        for src, job in self.runtime(jobs).items():
            fl = job[3]
            uses = [f for f in fl if f.startswith("-fprofile-instr-use=")]
            self.assertEqual(uses, ["-fprofile-instr-use=" + str(copy)], src)
            self.assertIn("-DLONGSHOT_RT_PROFILE_SHA1=" + sha, fl)
            # (clang's notes on the profile come after the files' -Wno-everything, which would hide them)
            for note in ("-Wprofile-instr-unprofiled", "-Wprofile-instr-out-of-date", "-Wprofile-instr-missing"):
                self.assertGreater(fl.index(note), fl.index("-Wno-everything"), src)
        for src, job in jobs.items():
            if not src.startswith(str(ROOT / "host")):
                self.assertFalse(profiling(job[3]), src)
        self.assertEqual(copy.read_bytes(), b"authored profile one")
        # (merged again at the same path while that build runs: its compiles still read the bytes their hash names)
        profile.write_bytes(b"authored profile two")
        self.assertEqual(copy.read_bytes(), b"authored profile one")
        result, jobs, said, checked = self.plan(str(profile))
        sha2 = hashlib.sha1(b"authored profile two").hexdigest()[:16]
        for job in self.runtime(jobs).values():
            self.assertIn("-DLONGSHOT_RT_PROFILE_SHA1=" + sha2, job[3])
        self.assertEqual(copy.read_bytes(), b"authored profile one")
        # (another work folder's path to the same bytes: the same object keys, flag_text)
        one = profiling(next(iter(self.runtime(jobs).values()))[3])
        other = [f.replace(str(self.work), "/elsewhere") for f in one]
        self.assertEqual(build.flag_text(one), build.flag_text(other))

    def test_a_missing_profile_stops_a_build_that_compiles_the_runtime(self):
        with self.assertRaises(SystemExit) as stop:
            self.plan(str(self.work / "missing.profdata"))
        self.assertIn("RX_PGO_RT=", str(stop.exception))

    def test_the_renderer_alone_never_opens_it(self):
        missing = str(self.work / "missing.profdata")
        headers = []
        for name in ("vulkan", "spirv", "vma"):
            (self.work / "headers" / name).mkdir(parents=True)
            headers.append(str(self.work / "headers" / name))
        for value in (missing, "gen"):
            with self.subTest(value=value):
                result, jobs, said, checked = self.plan(value, game_only=False, vk_only=True, headers=headers)
                self.assertNotIn("RX_PGO_RT", said)
                self.assertFalse(checked)
                self.assertEqual(result, "planned", said[-2000:])
                self.assertTrue(jobs)
                for src, job in jobs.items():
                    self.assertFalse(profiling(job[3]), src)

    def test_the_third_party_objects_never_open_it(self):
        result, jobs, said, checked = self.plan(str(self.work / "missing.profdata"), third_party=True)
        self.assertNotIn("RX_PGO_RT", said)
        self.assertFalse(checked)
        self.assertEqual(result, "planned", said[-2000:])


class AfterTheCompile(unittest.TestCase):
    def report(self, notes):
        out = io.StringIO()
        with mock.patch.object(build, "RT_NOTES", dict(notes)), contextlib.redirect_stdout(out):
            try:
                build.rt_profile_report("rt.profdata")
                stopped = None
            except SystemExit as e:
                stopped = str(e)
        return out.getvalue(), stopped

    STALE = ("warning: profile data may be out of date: of %d functions, %d have mismatched data that will be ignored "
             "[-Wprofile-instr-out-of-date]")
    MISSING = "warning: profile data may be incomplete: of %d functions, %d have no data [-Wprofile-instr-missing]"
    UNPROFILED = 'warning: no profile data available for file "%s" [-Wprofile-instr-unprofiled]'

    def test_how_many_functions_each_file_has_counts_for(self):
        said, stopped = self.report({
            "host/hos_thread.c": [],
            "host/hos_sync.c": ["host/hos_sync.c: " + self.STALE % (12, 2), "host/hos_sync.c: " + self.MISSING % (12, 3)],
            "host/new_file.c": [self.UNPROFILED % "new_file.c"],
            # (a mismatch warning is no sign that any count applies: every function out of date is none)
            "host/all_changed.c": [self.STALE % (5, 5)],
        })
        self.assertIsNone(stopped)
        self.assertIn("2 of the 4 runtime files have counts in the profile that apply to at least one function", said)
        self.assertIn("hos_sync.c: counts apply to 7 of 12 functions", said)
        self.assertIn("no counts apply: all_changed.c new_file.c", said)
        self.assertNotIn("hos_thread.c:", said)

    def test_none_apply_stops_the_build(self):
        for notes in ({"host/a.c": [self.UNPROFILED % "a.c"], "host/b.c": [self.UNPROFILED % "b.c"]},
                      {"host/a.c": [self.UNPROFILED % "a.c"], "host/b.c": [self.STALE % (9, 9)]},
                      {"host/b.c": [self.STALE % (9, 4), self.MISSING % (9, 5)]}):
            with self.subTest(notes=notes):
                said, stopped = self.report(notes)
                self.assertIn("RX_PGO_RT=rt.profdata: the counts apply to no function of the runtime's files", stopped or "")


class FakeClang:
    """The compiler as build.main starts it (subprocess.Popen): it writes the object, says of a profile what clang says of
    one that holds nothing of the file (the file's name in no record), unless fits (nothing to say: every function's counts
    apply), and fails the files named in fail"""

    def __init__(self, fail=(), fits=False):
        self.fail, self.fits, self.compiled = set(fail), fits, []

    def __call__(self, cmd, **kw):
        return FakeCompile(self, cmd)


class FakeCompile:
    def __init__(self, clang, cmd):
        self.args = cmd
        src, obj = cmd[cmd.index("-c") + 1], cmd[cmd.index("-o") + 1]
        name = os.path.basename(src)
        clang.compiled.append(name)
        self.out, self.err, self.returncode = "", "", 0
        if name in clang.fail:
            self.err, self.returncode = "%s: error: an authored failure, not of the runtime's files\n" % src, 1
            return
        use = "".join(f for f in cmd if f.startswith("-fprofile-instr-use="))
        # (as clang writes it: a file of its own, put in the object's place once whole, so the object hard-linked into the
        # object cache stays the cache's; its bytes name the profile it was built with)
        with open(obj + ".tmp", "wb") as f:
            f.write(b"authored object" + use.encode())
        os.replace(obj + ".tmp", obj)
        if use and not clang.fits:
            self.err = '%s: warning: no profile data available for file "%s" [-Wprofile-instr-unprofiled]\n' % (src, name)

    def __enter__(self):
        return self

    def __exit__(self, *exc):
        return False

    def communicate(self):
        return self.out, self.err


class Linked(Exception):
    pass


class Interrupted(Exception):
    pass


class WarmRetry(unittest.TestCase):
    """A profile of nothing in this runtime, a build that stops on a late compile failure of another file after the runtime's
    objects were stamped and cached, then the build again: it must still refuse the profile, from the objects it reuses.
    And a build with another profile, stopped after it replaced a runtime object and its notes but before it stamped it:
    a build with the first profile again must not take that object and those notes for its own by the old stamp"""

    setUp = Plan.setUp   # (the same authored lift)

    def build(self, profile, clang, stop_at_stamp=None):
        """build.main to its compile's end (its report on the profile; write_kept, after it, stands for the link). With
        stop_at_stamp, a list: the build stops where it stamps a runtime object (as a build closed or killed there), and
        the list gets the stamp's path"""
        out = io.StringIO()
        env = clean_env(LONGSHOT_MEM_GATE="0", RX_GAME_ONLY="1", RX_PGO_RT=profile)

        def stamping(path, mode="r", *args, **kw):
            if "w" in mode and os.path.basename(path).startswith("host_") and path.endswith(".o.sha1"):
                stop_at_stamp.append(path)
                raise Interrupted(path)
            return open(path, mode, *args, **kw)

        with contextlib.ExitStack() as stack:
            if stop_at_stamp is not None:
                stack.enter_context(mock.patch.object(build, "open", stamping, create=True))
            stack.enter_context(mock.patch.dict(os.environ, env, clear=True))
            stack.enter_context(mock.patch.object(build.kit, "WORK", str(self.work)))
            stack.enter_context(mock.patch.object(build.kit, "wait_for_quiet"))
            stack.enter_context(mock.patch.object(build, "OBJ_CACHE", str(self.work / "objcache")))
            stack.enter_context(mock.patch.object(build, "OBJ_STORE", None))
            for name in ("KEPT", "PLANNED", "DEPFILE_JOBS"):   # (a new process each build)
                stack.enter_context(mock.patch.object(build, name, {}))
            stack.enter_context(mock.patch.object(build, "RT_NOTES", {}, create=True))
            stack.enter_context(mock.patch.object(build, "PGO", ""))
            stack.enter_context(mock.patch.object(build, "target", return_value=["--target=x86_64-fixture"]))
            stack.enter_context(mock.patch.object(build.toolchain, "find", return_value="authored-clang"))
            stack.enter_context(mock.patch.object(build.toolchain, "need", side_effect=lambda path: path))
            stack.enter_context(mock.patch.object(build.third_party_objects, "stamp", return_value="authored-tool-stamp"))
            stack.enter_context(mock.patch.object(build.third_party_objects, "folder", return_value=None))
            stack.enter_context(mock.patch.object(build, "ffmpeg_version_key", return_value=b""))
            stack.enter_context(mock.patch.object(build, "dav1d_windows", return_value=None))
            stack.enter_context(mock.patch.object(build, "light_flags_work", return_value=True))
            stack.enter_context(mock.patch.object(build, "vulkan_headers", return_value=[None, None, None]))
            stack.enter_context(mock.patch.object(build.version, "define", return_value="-DLONGSHOT_VERSION=fixture"))
            stack.enter_context(mock.patch.object(build.version, "describe", return_value="authored-fixture"))
            stack.enter_context(mock.patch.object(build, "no_throttle"))
            stack.enter_context(mock.patch.object(build.subprocess, "Popen", side_effect=clang))
            stack.enter_context(mock.patch.object(build.subprocess, "run", side_effect=Linked("a child after the compile")))
            stack.enter_context(mock.patch.object(build, "run_link", side_effect=Linked("linked")))
            stack.enter_context(mock.patch.object(build, "write_kept", side_effect=Linked("after the report")))
            stack.enter_context(mock.patch.object(sys, "argv", ["build.py", "--standalone"]))
            stack.enter_context(contextlib.redirect_stdout(out))
            try:
                result = build.main()
            except Linked as e:
                result = "went on to link (%s)" % e
            except SystemExit as e:
                result = "stopped: %s" % e
            except Interrupted as e:
                result = "interrupted at %s" % e
        return result, out.getvalue()

    def test_a_profile_of_nothing_here_is_refused_after_a_failed_build(self):
        profile = self.work / "other.profdata"
        profile.write_bytes(b"authored profile of another program")
        host = sorted(f for f in os.listdir(ROOT / "host") if f.endswith(".c") and f != "pgo_rt.c")
        for reuse in ("stamped", "cached"):
            with self.subTest(reuse=reuse):
                first = FakeClang(fail={"code_000.c"})
                result, said = self.build(str(profile), first)
                self.assertEqual(result, 1, said[-3000:])   # (the late failure: the build stops before its report)
                self.assertIn(host[0], first.compiled)
                obj_dir = self.work / "sa" / "build" / "obj"
                if reuse == "cached":   # (the objects gone from this folder: the cache's, as another work folder finds them)
                    for f in obj_dir.glob("host_*"):
                        f.unlink()
                again = FakeClang()
                result, said = self.build(str(profile), again)
                self.assertNotIn(host[0], again.compiled, "the runtime's objects are reused, not compiled again")
                self.assertEqual(result[:8], "stopped:", said[-3000:])
                self.assertIn("the counts apply to no function of the runtime's files", result)
                shutil.rmtree(self.work / "sa" / "build", ignore_errors=True)
                shutil.rmtree(self.work / "objcache", ignore_errors=True)

    def test_a_build_with_another_profile_stopped_before_its_stamp(self):
        """Profile A (its counts apply), then profile B (nothing of this runtime) stopped where it stamps the first runtime
        object it compiled: that object and its notes are B's, its stamp still A's key. A again must not reuse them by it"""
        a, b = self.work / "a.profdata", self.work / "b.profdata"
        a.write_bytes(b"authored profile A")
        b.write_bytes(b"authored profile B")
        obj_dir = self.work / "sa" / "build" / "obj"
        runtime = lambda: {p.name: p.read_bytes() for p in obj_dir.glob("host_*") if p.suffix in (".o", ".rtfit")}
        all_apply = re.compile(r"RX_PGO_RT: (\d+) of the (\d+) runtime files have counts")

        result, said = self.build(str(a), FakeClang(fits=True))
        self.assertEqual(result, "went on to link (after the report)", said[-3000:])
        counted = all_apply.search(said)
        self.assertTrue(counted and counted.group(1) == counted.group(2), said[-3000:])
        with_a = runtime()

        stopped = []
        result, said = self.build(str(b), FakeClang(), stop_at_stamp=stopped)
        self.assertTrue(stopped, said[-3000:])
        self.assertTrue(str(result).startswith("interrupted at "), said[-3000:])
        replaced = [os.path.basename(s)[:-len(".sha1")] for s in stopped]
        for name in replaced:   # (B's object and notes in place)
            self.assertNotEqual((obj_dir / name).read_bytes(), with_a[name])
            self.assertNotEqual((obj_dir / (name + ".rtfit")).read_bytes(), with_a[name + ".rtfit"])

        result, said = self.build(str(a), FakeClang(fits=True))
        self.assertEqual(result, "went on to link (after the report)", said[-3000:])
        self.assertNotIn("no counts apply", said)
        counted = all_apply.search(said)
        self.assertTrue(counted and counted.group(1) == counted.group(2), said[-3000:])
        self.assertEqual(runtime(), with_a, "every runtime object and its notes are A's again")


class CountingClang(unittest.TestCase):
    def check(self, version):
        done = subprocess.CompletedProcess([], 0, version + "\n", "")
        with mock.patch.object(build.subprocess, "run", return_value=done):
            build.pgo_writer_supported("clang")

    def test_the_writer_needs_clang_19_or_newer(self):
        for version in ("19.1.0", "22.1.8", "23.1.5"):
            self.check(version)
        for version in ("18.1.8", "17", "4.2.1", "not a version"):
            with self.subTest(version=version), self.assertRaises(SystemExit):
                self.check(version)


class Routes(unittest.TestCase):
    def test_the_lift_key_leaves_it_out(self):
        for path in (ROOT / "nx2" / "make_game.py", ROOT / "scripts" / "devtools" / "build.py"):
            tree = ast.parse(path.read_text(encoding="utf-8"))
            value, = [n.value for n in tree.body if isinstance(n, ast.Assign)
                      and [getattr(t, "id", None) for t in n.targets] == ["COMPILE_ONLY_ENV"]]
            self.assertIn("RX_PGO_RT", ast.literal_eval(value), path)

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


def run(cmd, ok=True, **kw):
    r = subprocess.run(cmd, capture_output=True, text=True, errors="replace", **kw)
    if ok and r.returncode:
        raise AssertionError("%s: exit %d\n%s%s" % (" ".join(map(str, cmd)), r.returncode, r.stdout, r.stderr))
    return r


PROGRAM = r"""
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <windows.h>
__attribute__((noinline)) int64_t pick(int64_t x) { if (x % 3 == 0) return x * 7; if (x & 1) return x / 2; return -x; }
static int64_t sink;
static DWORD WINAPI worker(void *arg) {
    int64_t s = 0;
    for (int64_t i = 0, n = (int64_t)(intptr_t)arg; i < n; i++) s += pick(i);
    __atomic_add_fetch(&sink, s, __ATOMIC_RELAXED);
    return 0;
}
static int calls(int threads, int64_t each) {   /* (threads calling pick at once) */
    HANDLE h[8];
    for (int i = 0; i < threads; i++)
        if (!(h[i] = CreateThread(NULL, 0, worker, (void *)(intptr_t)each, 0, NULL))) return 1;
    WaitForMultipleObjects((DWORD)threads, h, TRUE, INFINITE);
    for (int i = 0; i < threads; i++) CloseHandle(h[i]);
    return 0;
}
static char *named(const char *path, const char *suffix) {
    char *s = malloc(strlen(path) + strlen(suffix) + 1);
    if (s) strcat(strcpy(s, path), suffix);
    return s;
}
static int gone(const char *marker, int ms) {   /* (host/pgo_rt.c deletes a marker when it has done what it asks) */
    for (int k = 0; k < ms / 50; k++) {
        if (GetFileAttributesA(marker) == INVALID_FILE_ATTRIBUTES) return 1;
        Sleep(50);
    }
    return GetFileAttributesA(marker) == INVALID_FILE_ATTRIBUTES;
}
static int ask(const char *marker) {   /* (as a developer does: the marker made, then wait for it to go) */
    FILE *d = fopen(marker, "w");
    if (!d) return 0;
    fclose(d);
    return gone(marker, 20000);
}
int main(int argc, char **argv) {
    const char *f = getenv("HOS_PGO");
    if (!f) return 2;
    char *reset = named(f, ".reset"), *dump = named(f, ".dump");
    if (!reset || !dump) return 3;
    if (calls(1, 100000)) return 4;            /* (before the reset: none of these may be in the profile) */
    if (!ask(reset)) return 5;
    if (calls(4, 250000)) return 6;            /* (after it: 1,000,000 calls on four threads at once) */
    if (argc > 1) {                            /* (<f> is a folder: the profile cannot be put in place) */
        FILE *d = fopen(dump, "w");
        if (!d) return 7;
        fclose(d);
        Sleep(2000);
        if (gone(dump, 0)) return 8;           /* (the marker must stay while the write fails) */
        if (!RemoveDirectoryA(f)) return 9;    /* (then it can, and the marker goes) */
        if (!gone(dump, 20000)) return 10;
    } else if (!ask(dump)) {
        return 11;
    }
    printf("%lld\n", (long long)sink);
    return 0;
}
"""
OTHER = "int other(int x) { return x > 3 ? x * 2 : x - 1; }\n"


def compiler(given):
    """--cc, else $CC, else LONGSHOT_MINGW's clang (the build's), else clang on PATH"""
    for c in (given, os.environ.get("CC")):
        if c:
            return shutil.which(c) or (c if os.path.isfile(c) else None)
    mingw = os.environ.get("LONGSHOT_MINGW")
    if mingw:
        c = os.path.join(mingw, "bin", "clang.exe")
        if os.path.isfile(c):
            return c
    return shutil.which("clang")


@unittest.skipUnless(os.name == "nt", "host/pgo_rt.c's Windows writer; the ELF writer's round trip is not here yet")
class RoundTrip(unittest.TestCase):
    def test_counts_written_merged_and_used(self):
        cc = compiler(CC)
        if not cc or "clang" not in os.path.basename(cc).lower():
            self.skipTest("needs clang (-fprofile-instr-generate): %s" % (cc or "none found"))
        profdata = shutil.which("llvm-profdata", path=os.path.dirname(cc))
        self.assertTrue(profdata, "no llvm-profdata beside %s: the toolchain is incomplete" % cc)
        mingw = "mingw" in run([cc, "-dumpmachine"]).stdout
        nodefault = ("-Wl,-Xlink=" if mingw else "-Wl,") + "/nodefaultlib:clang_rt.profile.lib"
        # (toolchain.native_target()'s: without -fms-extensions, host/pgo_rt.c's #pragma section and __declspec(allocate)
        # mean nothing on the MinGW target, and its section ends are not the counters')
        target = ["-fms-extensions", "-D_CRT_SECURE_NO_WARNINGS"]
        with tempfile.TemporaryDirectory(prefix="longshot-rt-pgo-") as d:
            src, exe = os.path.join(d, "prog.c"), os.path.join(d, "prog.exe")
            with open(src, "w") as f:
                f.write(PROGRAM)
            # (as nx2/build.py: the runtime's file with RT_GEN, host/pgo_rt.c without, linked with no profile library and
            # with the game's manifest, which makes the program's file names UTF-8)
            run([cc, "-O2", "-c", src, "-o", os.path.join(d, "prog.o")] + target + build.RT_GEN)
            run([cc, "-O2", "-g0", "-Wno-everything", "-c", str(ROOT / "host" / "pgo_rt.c"), "-o", os.path.join(d, "pgo_rt.o")]
                + target)
            res = build.win_manifest.write(os.path.join(d, "longshot_manifest.res"))
            run([cc, "-fuse-ld=lld", "-static", os.path.join(d, "prog.o"), os.path.join(d, "pgo_rt.o"), res, "-o", exe,
                 nodefault])
            utf8 = os.path.join(d, "профиль ü")
            os.makedirs(utf8)
            raw = os.path.join(utf8, "rt.profraw")
            r = run([exe], env=dict(os.environ, HOS_PGO=raw), timeout=120)
            self.assertTrue(r.stdout.strip())
            with open(raw, "rb") as f:
                head = f.read(48)
            self.assertEqual(head[:8], (0xff6c70726f667281).to_bytes(8, "little"))   # (LLVM's raw profile)
            self.assertGreaterEqual(int.from_bytes(head[24:32], "little"), 2, "the records written: main and pick at least")
            self.assertEqual([n for n in os.listdir(utf8) if n != "rt.profraw"], [], "no marker or .tmp file left")
            merged = os.path.join(d, "rt.profdata")
            run([profdata, "merge", "-o", merged, raw])
            shown = run([profdata, "show", "--counts", "--function=pick", merged]).stdout
            # (exactly the calls after the reset: four threads' adds, none lost, none from before it)
            self.assertRegex(shown, r"Function count: 1000000\b", shown)

            # (a profile that cannot be put in place: the marker stays and the failure is said; then it is written)
            blocked = os.path.join(d, "blocked")
            os.makedirs(blocked)
            r = run([exe, "blocked"], ok=False, env=dict(os.environ, HOS_PGO=blocked), timeout=120)
            self.assertEqual(r.returncode, 0, r.stdout + r.stderr)
            self.assertIn("[pgo] %s: cannot put the file in place" % blocked, r.stderr)
            self.assertTrue(os.path.isfile(blocked))

            # (built with it, as RX_PGO_RT=<file> builds the runtime's files: every function's counts found, none out of date)
            out = os.path.join(d, "build")
            with mock.patch.dict(os.environ, {"RX_PGO_RT": merged}), contextlib.redirect_stdout(io.StringIO()):
                use = build.rt_profile_flags(out)
            run([cc, "-O2", "-c", src, "-o", os.path.join(d, "prog_used.o"), "-Wno-everything"] + use +
                ["-Werror=profile-instr-out-of-date", "-Werror=profile-instr-unprofiled"] + target)
            # (and what rt_profile_report reads, through -Wno-everything: a changed function, a file it has nothing of)
            changed = os.path.join(d, "prog_changed.c")
            with open(changed, "w") as f:
                f.write(PROGRAM.replace("if (x & 1) return x / 2;", "if (x & 1) return x / 2; if (x & 2) return x + 5;"))
            r = run([cc, "-O2", "-c", changed, "-o", os.path.join(d, "changed.o"), "-Wno-everything"] + use + target)
            self.assertIn("[-Wprofile-instr-out-of-date]", r.stderr)
            other = os.path.join(d, "other.c")
            with open(other, "w") as f:
                f.write(OTHER)
            r = run([cc, "-O2", "-c", other, "-o", os.path.join(d, "other.o"), "-Wno-everything"] + use + target)
            self.assertIn("[-Wprofile-instr-unprofiled]", r.stderr)


if __name__ == "__main__":
    p = argparse.ArgumentParser()
    p.add_argument("--cc")
    a, rest = p.parse_known_args()
    CC = a.cc
    raise SystemExit(unittest.main(argv=[sys.argv[0]] + rest, verbosity=2))
