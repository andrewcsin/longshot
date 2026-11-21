"""The play profile for the runtime's own files (RX_PGO_RT, nx2/build.py rt_profile_flags). Game-free.

The build's own job plan (build.main up to its compile, with no compiler run): off unless set; RX_PGO_RT=gen gives every
runtime file (host/*.c, and on Linux the executable's host/posix files) the counting flags with atomic adds, never the
counters' writer host/pgo_rt.c, which is in the executable then, as in a combined RX_PGO=gen build; a profile is read once
and every runtime file compiles from a copy of its bytes named by their hash, so a profile merged again at the same path
during the build cannot reach them; and a build that compiles no runtime file (the renderer alone, the release's
third-party objects) never opens it, a missing one included. Then what the build does after the compile (rt_profile_report:
the files that found their counts; none found stops it and drops those objects), the clang it needs for a counting build,
that the lift key leaves it out, and that a dev.py pack with it builds the game.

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
        with tempfile.TemporaryDirectory(prefix="longshot-rt-report-") as d:
            objs = {s: os.path.join(d, os.path.basename(s) + ".o") for s in notes}
            cache = os.path.join(d, "cache")
            os.makedirs(cache)
            planned = {}
            for s, obj in objs.items():
                planned[(s, obj)] = "key-" + os.path.basename(s)
                for f in (obj, obj + ".sha1", os.path.join(cache, planned[(s, obj)] + ".o")):
                    open(f, "w").close()
            jobs = [("cc", s, obj, [], b"") for s, obj in objs.items()]
            out = io.StringIO()
            with mock.patch.object(build, "RT_NOTES", dict(notes)), mock.patch.object(build, "OBJ_CACHE", cache), \
                    mock.patch.object(build, "PLANNED", planned), contextlib.redirect_stdout(out):
                try:
                    build.rt_profile_report("rt.profdata", jobs)
                    stopped = None
                except SystemExit as e:
                    stopped = str(e)
            left = {s: os.path.exists(obj + ".sha1") or os.path.exists(os.path.join(cache, planned[(s, obj)] + ".o"))
                    for s, obj in objs.items()}
        return out.getvalue(), stopped, left

    def test_files_that_found_their_counts_and_those_clang_noted(self):
        said, stopped, left = self.report({
            "host/hos_thread.c": [],
            "host/hos_sync.c": ['host/hos_sync.c: warning: profile data may be out of date: of 12 functions, 2 have mismatched '
                                'data that will be ignored [-Wprofile-instr-out-of-date]'],
            "host/new_file.c": ['warning: no profile data available for file "new_file.c" [-Wprofile-instr-unprofiled]'],
        })
        self.assertIsNone(stopped)
        self.assertIn("2 of the 3 runtime files compiled now found their counts", said)
        self.assertIn("hos_sync.c: profile data may be out of date: of 12 functions, 2 have mismatched", said)
        self.assertIn("no counts for: new_file.c", said)
        self.assertTrue(all(left.values()))

    def test_none_found_stops_the_build_and_drops_those_objects(self):
        unprofiled = '[-Wprofile-instr-unprofiled]'
        said, stopped, left = self.report({"host/a.c": ["warning: no profile data available " + unprofiled],
                                           "host/b.c": ["warning: no profile data available " + unprofiled]})
        self.assertIn("RX_PGO_RT=rt.profdata: none of the runtime's files found its counts", stopped)
        self.assertFalse(any(left.values()), "the next build compiles them again")

    def test_from_the_cache(self):
        said, stopped, _ = self.report({})
        self.assertIsNone(stopped)
        self.assertIn("from the object cache", said)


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
