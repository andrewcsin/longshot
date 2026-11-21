"""The build compiles the hand-written x86-64 kernels (nx2/build.py asm_jobs): every .S of a kernel folder becomes one compile
job, preprocessed as assembly with the build's CPU flags (which pick a kernel's AVX2 or SSE2 body), and keyed by the headers
its last compile read (its depfile: their names and contents, .inc too), or by every header of its folder and of gpu/asm
(lsasm.h) before it has one, so a header edit, rename or removal assembles its kernels again. A folder that is not there
gives no job. The game takes host/asm's and gpu/asm's, the renderer gpu/vk/asm's and gpu/asm's; a gpu/asm kernel's two
jobs publish one cache entry without writing into each other's object, and a renderer file that includes a gpu/asm
declaration is keyed by it. The sources' fingerprint (nx2/version.py) counts a .S, so a build whose kernels changed is
another build.

Nothing here runs a compiler or needs the game.

python -I -B tests/test_asm_build.py
"""
import ast
import importlib.util
import os
from pathlib import Path
import sys
import tempfile
import unittest
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path[:0] = [str(ROOT / "nx2"), str(ROOT / "third_party" / "a64-kit" / "tools")]
spec = importlib.util.spec_from_file_location("build_asm_jobs", ROOT / "nx2" / "build.py")
build = importlib.util.module_from_spec(spec)
spec.loader.exec_module(build)
import version  # noqa: E402  (nx2/version.py, on the path above)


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

    def test_the_modules_take_their_folders(self):
        """main() gives the game host/asm's and gpu/asm's kernels, the renderer gpu/vk/asm's and gpu/asm's"""
        src = (ROOT / "nx2" / "build.py").read_text(encoding="utf-8")
        main = src[src.index("\ndef main("):]
        host = main[main.index("    for s in host_srcs:"):main.index("    # (LONGSHOT_TRACY) the lifted game code's own zones")]
        self.assertIn('asm_jobs(cc, os.path.join(HOST, "asm"), obj_dir, "host_asm_")', host)
        self.assertIn('asm_jobs(cc, os.path.join(GPU, "asm"), obj_dir, "host_lsasm_")', host)
        vk = main[main.index("        for src in vk_sources():"):main.index("        jobs += vk_jobs\n")]
        self.assertIn('vk_jobs += asm_jobs(cc, os.path.join(vk, "asm"), obj_dir, "vk_asm_")', vk)
        self.assertIn('asm_jobs(cc, os.path.join(GPU, "asm"), obj_dir, "vk_lsasm_")', vk)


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
