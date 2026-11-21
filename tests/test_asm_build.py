"""The build compiles the hand-written x86-64 kernels (nx2/build.py asm_jobs): every .S of a kernel folder becomes one compile
job, preprocessed as assembly with the build's CPU flags (which pick a kernel's AVX2 or SSE2 body), and keyed by the headers
its last compile read (its depfile: their names and contents, .inc too), or by every header of its folder and of gpu/asm
(lsasm.h) before it has one, so a header edit, rename or removal assembles its kernels again. A folder that is not there
gives no job. main()'s planner (plan_modules), run on synthetic kernels, gives the game host/asm's and gpu/asm's and the
renderer gpu/vk/asm's and gpu/asm's, an object each, in what each module links: in a full build, a game-only one and a
renderer-only one; main()'s compile-time breakdown counts the renderer's kernels as renderer time. A gpu/asm kernel's two
jobs publish one cache entry without writing into each other's object, and a renderer file that includes a gpu/asm
declaration is keyed by it. The sources' fingerprint (nx2/version.py) counts a .S, so a build whose kernels changed is
another build.

Nothing here runs a compiler or needs the game. nx2/build.py is imported as a build of fixed settings: the build's own
variables (RX_*, LONGSHOT_*, OOT_*) cleared and RX_MARCH=x86-64-v3, so it asks neither the CPU nor clang what to build
for, and no process may start while it loads (pkg-config, a compiler's probe): one that does fails the import. A Linux
build's pkg-config probe for FFmpeg's flags is answered as a machine without FFmpeg's development libraries. The import
is also checked as a Linux build's (toolchain.windows() false) on any system: it starts no process, and a process it
starts through subprocess.run (another library's pkg-config too), subprocess.Popen or os.system fails it.

python -I -B tests/test_asm_build.py
"""
import ast
import importlib.util
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "nx2"), str(ROOT / "third_party" / "a64-kit" / "tools")]
FIXED_MARCH = "x86-64-v3"


def import_build():
    """nx2/build.py imported with the build's own variables cleared, RX_MARCH fixed and no process allowed to start"""
    env = {k: v for k, v in os.environ.items() if not k.upper().startswith(("RX_", "LONGSHOT_", "OOT_"))}
    env["RX_MARCH"] = FIXED_MARCH

    def no_process(*args, **kwargs):
        raise AssertionError("importing nx2/build.py started a process: %r" % (args[:1],))

    def no_probe(*args, **kwargs):
        # (Linux's build asks pkg-config for FFmpeg's flags as it loads: answered as a machine without FFmpeg's
        # development libraries, so the import starts nothing and asks nothing of the machine's FFmpeg. Any other
        # command, another library's pkg-config too, is a process the import started)
        command = args[0] if args else kwargs.get("args")
        if isinstance(command, (list, tuple)) and list(command)[:1] == ["pkg-config"] and "libavcodec" in command:
            raise FileNotFoundError("pkg-config (the import's: no FFmpeg)")
        return no_process(*args, **kwargs)

    spec = importlib.util.spec_from_file_location("build_asm_jobs", ROOT / "nx2" / "build.py")
    module = importlib.util.module_from_spec(spec)
    with mock.patch.dict(os.environ, env, clear=True), mock.patch("subprocess.Popen", no_process), \
            mock.patch("subprocess.run", no_probe), mock.patch("os.system", no_process):
        spec.loader.exec_module(module)
    return module


build = import_build()
import version  # noqa: E402  (nx2/version.py, on the path above)
import toolchain  # noqa: E402  (a64-kit's, on the path above: build.LINUX is not toolchain.windows())


class Import(unittest.TestCase):
    def test_the_build_settings_are_the_tests_own(self):
        """RX_MARCH as the test set it, whatever the machine's environment says: no -march=native resolved by clang"""
        self.assertEqual(build.MARCH, FIXED_MARCH)
        self.assertEqual(build.CPU, ["-march=" + FIXED_MARCH, "-ffp-contract=off"])

    def test_a_linux_import_starts_no_process(self):
        """A Linux build asks pkg-config for FFmpeg's flags while it loads (FFMPEG_LX = ffmpeg_linux()): the import
        answers it as a machine without FFmpeg's libraries, on any system, and starts nothing"""
        with mock.patch.object(toolchain, "windows", return_value=False):
            linux = import_build()
        self.assertTrue(linux.LINUX, "the import did not take the Linux build's path: the check proves nothing")
        self.assertIsNone(linux.FFMPEG_LX, "FFmpeg's pkg-config probe was not answered as a machine without FFmpeg")

    def test_a_linux_import_that_starts_another_process_fails(self):
        """The guard still bites: a process the import starts, other than FFmpeg's pkg-config probe, fails it, through
        subprocess.run (another library's pkg-config too), subprocess.Popen or os.system"""
        python = [sys.executable, "-c", "pass"]
        for how, start in (("subprocess.run", lambda: subprocess.run(python)),
                           ("another library's pkg-config", lambda: subprocess.run(["pkg-config", "--cflags", "sdl2"])),
                           ("subprocess.Popen", lambda: subprocess.Popen(python).wait()),
                           ("os.system", lambda: os.system(subprocess.list2cmdline(python)))):
            def linux_build(start=start):
                start()   # (while nx2/build.py loads: its LINUX is not toolchain.windows())
                return False
            with self.subTest(how), mock.patch.object(toolchain, "windows", side_effect=linux_build), \
                    self.assertRaisesRegex(AssertionError, "importing nx2/build.py started a process"):
                import_build()


class AsmJobs(unittest.TestCase):
    def setUp(self):
        self.temporary = tempfile.TemporaryDirectory(prefix="asm-jobs-")
        self.gpu = Path(self.temporary.name) / "gpu"
        (self.gpu / "asm").mkdir(parents=True)
        (self.gpu / "asm" / "lsasm.h").write_bytes(b"/* macros v1 */\n")
        self.kernels = Path(self.temporary.name) / "host" / "asm"
        self.kernels.mkdir(parents=True)
        for name, data in (("b.S", b"kernel b\n"), ("a.S", b"kernel a\n"), ("a.h", b"/* a's declarations v1 */\n"),
                           ("notes.txt", b"not a kernel\n")):
            (self.kernels / name).write_bytes(data)
        self.objs = Path(self.temporary.name) / "objs"
        self.objs.mkdir()

    def tearDown(self):
        self.temporary.cleanup()

    def jobs(self, folder):
        # (a build's run: the headers' digests are taken once a run, renderer_deps)
        with mock.patch.object(build, "GPU", str(self.gpu)), mock.patch.dict(build._HEADER_DIGESTS, clear=True), \
                mock.patch.dict(build.DEPFILE_JOBS, clear=True):
            jobs = build.asm_jobs("cc", str(folder), str(self.objs), "host_asm_")
            self.rekeyed = dict(build.DEPFILE_JOBS)
            return jobs

    def keys(self, folder):
        """Each kernel's object key, as compile_one names its object"""
        return [build.object_key(src, flags, deps) for _, src, _, flags, deps in self.jobs(folder)]

    def test_every_kernel_is_one_job(self):
        jobs = self.jobs(self.kernels)
        self.assertEqual([os.path.basename(j[1]) for j in jobs], ["a.S", "b.S"], "not one job a .S, in name order")
        self.assertEqual([j[2] for j in jobs], [str(self.objs / "host_asm_a.o"), str(self.objs / "host_asm_b.o")])
        for cc, _, _, flags, _ in jobs:
            self.assertEqual(cc, "cc")
            self.assertEqual(flags[-2:], ["-x", "assembler-with-cpp"], "not preprocessed as assembly")
            for f in build.CPU:
                self.assertIn(f, flags, "the build's CPU flags pick a kernel's body: %s missing" % f)

    def test_a_header_edit_changes_the_key(self):
        for header in (self.gpu / "asm" / "lsasm.h", self.kernels / "a.h"):
            before = self.keys(self.kernels)
            header.write_bytes(header.read_bytes() + b"/* v2 */\n")
            self.assertTrue(all(a != b for a, b in zip(before, self.keys(self.kernels))), "%s's edit kept a key" % header.name)
        before = self.keys(self.kernels)
        (self.kernels / "notes.txt").write_bytes(b"still not a kernel\n")
        self.assertEqual(before, self.keys(self.kernels), "a file no kernel includes changed the keys")

    def test_a_renamed_or_removed_header_changes_the_key(self):
        """A clean build of a kernel that includes a.h fails once a.h is b.h: the key must not name the old object"""
        before = self.keys(self.kernels)
        (self.kernels / "a.h").rename(self.kernels / "b.h")
        renamed = self.keys(self.kernels)
        self.assertTrue(all(a != b for a, b in zip(before, renamed)), "a header renamed with its contents kept a key")
        (self.kernels / "b.h").unlink()
        self.assertTrue(all(a != b for a, b in zip(renamed, self.keys(self.kernels))), "a header removed kept a key")

    def test_an_inc_edit_changes_the_key(self):
        (self.kernels / "tables.inc").write_bytes(b"/* table v1 */\n")
        before = self.keys(self.kernels)
        (self.kernels / "tables.inc").write_bytes(b"/* table v2 */\n")
        self.assertTrue(all(a != b for a, b in zip(before, self.keys(self.kernels))), "a .inc edit kept a key")

    def test_the_depfile_names_the_headers_read(self):
        """Each kernel is compiled with -MD and keyed, as the host's and the renderer's own C, by the headers its last
        compile read (renderer_deps), their names and contents; rekey_depfiles stamps it by its new depfile's"""
        (self.kernels / "tables.inc").write_bytes(b"/* table v1 */\n")
        (self.objs / "host_asm_a.d").write_text("%s: %s %s %s\n" % (
            (self.objs / "host_asm_a.o").as_posix(), (self.kernels / "a.S").as_posix(),
            (self.kernels / "tables.inc").as_posix(), (self.gpu / "asm" / "lsasm.h").as_posix()), encoding="utf-8")
        jobs = self.jobs(self.kernels)
        for _, _, obj, flags, _ in jobs:
            self.assertIn("-MD", flags, "no depfile written")
            self.assertIn(obj, self.rekeyed, "rekey_depfiles does not key it by its depfile")
        self.assertTrue(jobs[0][4].startswith(build.DEPFILE_DEPS), "a's depfile not read")
        before = self.keys(self.kernels)
        (self.kernels / "a.h").write_bytes(b"/* read by b alone */\n")
        after = self.keys(self.kernels)
        self.assertEqual(before[0], after[0], "a header a.S does not read changed its key")
        (self.kernels / "tables.inc").write_bytes(b"/* table v2 */\n")
        self.assertNotEqual(after[0], self.keys(self.kernels)[0], "the .inc a.S read kept its key")

    def test_gpu_asm_itself(self):
        (self.gpu / "asm" / "hash.S").write_bytes(b"kernel hash\n")
        jobs = self.jobs(self.gpu / "asm")
        self.assertEqual([os.path.basename(j[1]) for j in jobs], ["hash.S"])
        before = self.keys(self.gpu / "asm")
        (self.gpu / "asm" / "lsasm.h").write_bytes(b"/* macros v2 */\n")
        self.assertNotEqual(before, self.keys(self.gpu / "asm"), "an lsasm.h edit kept gpu/asm's kernel's key")

    def test_no_folder_no_job(self):
        self.assertEqual(self.jobs(self.kernels.parent / "missing"), [])


class ModulePlan(unittest.TestCase):
    """main()'s planner (plan_modules) run on synthetic kernels: what the build compiles and what each module links, in a
    full build, a game-only one (RX_GAME_ONLY: main() passes no renderer folder) and a renderer-only one (RX_VK_ONLY)"""
    GAME_KERNELS = ["host_asm_crc.o", "host_asm_hash.o", "host_lsasm_hash.o"]
    VK_KERNELS = ["vk_asm_hash.o", "vk_lsasm_hash.o"]

    def setUp(self):
        temporary = tempfile.TemporaryDirectory(prefix="asm-plan-")
        self.addCleanup(temporary.cleanup)
        self.root = Path(temporary.name)
        self.host, self.gpu = self.root / "host", self.root / "gpu"
        self.vk = self.gpu / "vk"
        for folder, names in ((self.host / "asm", ("crc.S", "hash.S")), (self.gpu / "asm", ("hash.S", "lsasm.h")),
                              (self.vk / "asm", ("hash.S", "hash.h"))):
            folder.mkdir(parents=True)
            for name in names:
                (folder / name).write_bytes(b"/* %s */\n" % name.encode())
        self.objs = self.root / "objs"
        # (the other jobs: a lifted chunk and a runtime file for the game, a back-end file for the renderer)
        self.game = [("cc", str(self.root / "gen" / "code_0.c"), str(self.objs / "code_0.o"), [], b""),
                     ("cc", str(self.host / "hos.c"), str(self.objs / "host_hos.o"), [], b"")]
        self.renderer = [("c++", str(self.vk / "vk_draw.cpp"), str(self.objs / "vk_vk_draw.o"), [], b"")]

    def plan(self, renderer, vk_only):
        """(the jobs' objects, the game's link inputs, the renderer's, each object's source relative to the root). renderer:
        the renderer is built, as main() has it: its other jobs and its folder, or neither (RX_GAME_ONLY)"""
        with mock.patch.object(build, "HOST", str(self.host)), mock.patch.object(build, "GPU", str(self.gpu)), \
                mock.patch.dict(build._HEADER_DIGESTS, clear=True), mock.patch.dict(build.DEPFILE_JOBS, clear=True):
            jobs, game, vk = build.plan_modules("cc", str(self.objs), list(self.game),
                                                list(self.renderer) if renderer else [], True,
                                                str(self.vk) if renderer else None, vk_only)
        names = lambda paths: [os.path.basename(p) for p in paths]
        return names(j[2] for j in jobs), names(game), names(vk), \
            {os.path.basename(j[2]): Path(j[1]).relative_to(self.root).as_posix() for j in jobs}

    def test_a_full_build(self):
        jobs, game, vk, sources = self.plan(renderer=True, vk_only=False)
        self.assertEqual(game, ["code_0.o", "host_hos.o"] + self.GAME_KERNELS)
        self.assertEqual(vk, ["vk_vk_draw.o"] + self.VK_KERNELS)
        self.assertEqual(jobs, game + vk, "a link input the build does not compile, or a job no module links")
        self.assertEqual({o: sources[o] for o in self.GAME_KERNELS + self.VK_KERNELS},
                         {"host_asm_crc.o": "host/asm/crc.S", "host_asm_hash.o": "host/asm/hash.S",
                          "host_lsasm_hash.o": "gpu/asm/hash.S", "vk_asm_hash.o": "gpu/vk/asm/hash.S",
                          "vk_lsasm_hash.o": "gpu/asm/hash.S"})

    def test_a_game_only_build(self):
        jobs, game, vk, _ = self.plan(renderer=False, vk_only=False)
        self.assertEqual(game, ["code_0.o", "host_hos.o"] + self.GAME_KERNELS)
        self.assertEqual(vk, [])
        self.assertEqual(jobs, game)

    def test_a_renderer_only_build(self):
        jobs, game, vk, _ = self.plan(renderer=True, vk_only=True)
        self.assertEqual(game, [])
        self.assertEqual(vk, ["vk_vk_draw.o"] + self.VK_KERNELS)
        self.assertEqual(jobs, vk, "RX_VK_ONLY compiles the renderer's jobs alone")

    def test_a_kernel_left_out(self):
        """leave_out (host/asm/fpx.S with RX_FPX_ASM off): that kernel neither compiled nor linked, the others as before"""
        with mock.patch.object(build, "HOST", str(self.host)), mock.patch.object(build, "GPU", str(self.gpu)), \
                mock.patch.dict(build._HEADER_DIGESTS, clear=True), mock.patch.dict(build.DEPFILE_JOBS, clear=True):
            jobs, game, vk = build.plan_modules("cc", str(self.objs), list(self.game), list(self.renderer), True,
                                                str(self.vk), False, ("crc.S",))
        names = lambda paths: [os.path.basename(p) for p in paths]
        self.assertEqual(names(game), ["code_0.o", "host_hos.o", "host_asm_hash.o", "host_lsasm_hash.o"])
        self.assertEqual(names(vk), ["vk_vk_draw.o"] + self.VK_KERNELS)
        self.assertEqual(names(j[2] for j in jobs), names(game) + names(vk))

    def test_main_plans_and_links_through_it(self):
        """main() plans with it (the runtime when it compiles host/, the renderer's folder when it builds the renderer, fpx.S
        left out unless fpx_asm_on) and writes the two link lists it gives"""
        src = (ROOT / "nx2" / "build.py").read_text(encoding="utf-8")
        main = src[src.index("\ndef main("):]
        self.assertEqual(main.count("plan_modules("), 1)
        self.assertIn("    jobs, objs, vk_objs = plan_modules(cc, obj_dir, jobs, vk_jobs, bool(host_srcs), "
                      "vk if build_vk else None, vk_only,\n"
                      "                                       () if fpx_asm else (\"fpx.S\",))", main)
        self.assertIn("    fpx_asm = fpx_asm_on(gen, a.standalone)", main)
        self.assertEqual(main.count("asm_jobs("), 0, "a kernel planned outside plan_modules")
        self.assertIn("for o in objs))", main[main.index('rsp = os.path.join(out, "objs.rsp")'):])
        self.assertIn("for o in vk_objs))", main[main.index('vrsp = os.path.join(out, "vk_objs.rsp")'):])

    def test_the_compile_time_breakdown_counts_the_renderer_kernels(self):
        """main()'s compile-time breakdown ("renderer" against "host and game"), its own statement run on the plan: every
        object the renderer links is renderer time, the kernels plan_modules joined to its jobs too"""
        main = next(n for n in ast.parse((ROOT / "nx2" / "build.py").read_text(encoding="utf-8")).body
                    if isinstance(n, ast.FunctionDef) and n.name == "main")
        found = [n for n in ast.walk(main) if isinstance(n, ast.Assign) and len(n.targets) == 1
                 and isinstance(n.targets[0], ast.Name) and n.targets[0].id == "vk_job_objects"]
        self.assertEqual(len(found), 1, "main() sets the renderer's objects of the breakdown once")
        with mock.patch.object(build, "HOST", str(self.host)), mock.patch.object(build, "GPU", str(self.gpu)), \
                mock.patch.dict(build._HEADER_DIGESTS, clear=True), mock.patch.dict(build.DEPFILE_JOBS, clear=True):
            _, _, vk_objs = build.plan_modules("cc", str(self.objs), list(self.game), list(self.renderer), True,
                                               str(self.vk), False)
        scope = {"vk_jobs": list(self.renderer), "vk_objs": vk_objs}   # (main()'s: its renderer jobs before the plan)
        exec(compile(ast.Module(body=found, type_ignores=[]), "nx2/build.py", "exec"), scope)
        self.assertEqual({os.path.basename(o) for o in scope["vk_job_objects"]}, {"vk_vk_draw.o"} | set(self.VK_KERNELS))


class ObjectCache(unittest.TestCase):
    def test_a_second_publication_leaves_the_first_object(self):
        """A gpu/asm kernel is compiled for each module with the same key, and on a cold build both jobs can publish it.
        The entry the first puts in the cache is its own object (a hard link): the second must not write into it"""
        with tempfile.TemporaryDirectory(prefix="asm-cache-") as tmp:
            first, second, cache = Path(tmp) / "host_lsasm_k.o", Path(tmp) / "vk_lsasm_k.o", Path(tmp) / "objcache"
            first.write_bytes(b"the first job's object\n")
            second.write_bytes(b"the second job's object\n")
            exists = os.path.exists
            with mock.patch.object(build, "OBJ_CACHE", str(cache)):
                build.cache_put(str(first), "k")
                # (the race: the second job looked for the entry before the first made it)
                with mock.patch.object(build.os.path, "exists", side_effect=lambda p: exists(p) and Path(p).name != "k.o"):
                    build.cache_put(str(second), "k")
            self.assertEqual(first.read_bytes(), b"the first job's object\n", "the second publication wrote into an object")
            self.assertEqual((cache / "k.o").read_bytes(), b"the first job's object\n")


def vdeps_roots(gpu):
    """main()'s own statement of the folders whose headers key the back end's own objects, run for this gpu folder"""
    tree = ast.parse((ROOT / "nx2" / "build.py").read_text(encoding="utf-8"))
    found = [n for n in ast.walk(tree) if isinstance(n, ast.Assign)
             and any(isinstance(t, ast.Name) and t.id == "vdeps_roots" for t in n.targets)]
    assert len(found) == 1, "main() names the renderer's roots once"
    scope = {"os": os, "GPU": str(gpu), "vk": os.path.join(str(gpu), "vk")}
    exec(compile(ast.Module(body=found, type_ignores=[]), "nx2/build.py", "exec"), scope)
    return scope["vdeps_roots"]


class RendererRoots(unittest.TestCase):
    def test_a_shared_declaration_edit_compiles_its_vulkan_caller_again(self):
        """A renderer file that includes a gpu/asm kernel's declaration is keyed by it (renderer_deps over the renderer's
        roots), so a changed signature compiles the caller again with the kernel"""
        with tempfile.TemporaryDirectory(prefix="asm-roots-") as tmp:
            gpu = Path(tmp) / "gpu"
            (gpu / "asm").mkdir(parents=True)
            (gpu / "vk").mkdir()
            decl = gpu / "asm" / "hash.h"
            obj = Path(tmp) / "vk_draw.o"
            obj.with_suffix(".d").write_text("%s: %s %s\n" % (obj.as_posix(), (gpu / "vk" / "vk_draw.cpp").as_posix(),
                                                              decl.as_posix()), encoding="utf-8")
            keys = []
            for text in (b"uint64_t lsasm_hash(const void* p, size_t n);\n", b"uint64_t lsasm_hash(const void* p);\n"):
                decl.write_bytes(text)
                with mock.patch.dict(build._HEADER_DIGESTS, clear=True):
                    keys.append(build.renderer_deps(b"the folders' blob", vdeps_roots(gpu), str(obj)))
            self.assertNotEqual(keys[0], keys[1], "a gpu/asm declaration edit kept its Vulkan caller's key")


class Fingerprint(unittest.TestCase):
    def test_a_kernel_edit_changes_the_fingerprint(self):
        with tempfile.TemporaryDirectory(prefix="asm-fingerprint-") as tmp:
            kernel = Path(tmp) / "gpu" / "vk" / "asm" / "draw.S"
            kernel.parent.mkdir(parents=True)
            kernel.write_bytes(b"v1\n")
            first = version.fingerprint(tmp)
            kernel.write_bytes(b"v2\n")
            self.assertNotEqual(version.fingerprint(tmp), first, "a .S edit kept the sources' fingerprint")
            old = tuple(x for x in version.SOURCE_EXT if x != ".S")
            with mock.patch.object(version, "SOURCE_EXT", old):
                before = version.fingerprint(tmp)
                kernel.write_bytes(b"v3\n")
                self.assertEqual(version.fingerprint(tmp), before, "the broken variant saw the edit: the check proves nothing")


if __name__ == "__main__":
    unittest.main()
