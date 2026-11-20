"""The build compiles the hand-written x86-64 kernels (nx2/build.py asm_jobs): every .S of a kernel folder becomes one compile
job, preprocessed as assembly with the build's CPU flags (which pick a kernel's AVX2 or SSE2 body), and keyed by the headers
of its folder and of gpu/asm (lsasm.h), so a header edit assembles its kernels again. A folder that is not there gives no
job. The game takes host/asm's and gpu/asm's, the renderer gpu/vk/asm's and gpu/asm's. The sources' fingerprint
(nx2/version.py) counts a .S, so a build whose kernels changed is another build.

Nothing here runs a compiler or needs the game.

python -I -B tests/test_asm_build.py
"""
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

    def tearDown(self):
        self.temporary.cleanup()

    def jobs(self, folder):
        with mock.patch.object(build, "GPU", str(self.gpu)):
            return build.asm_jobs("cc", str(folder), "objs", "host_asm_")

    def test_every_kernel_is_one_job(self):
        jobs = self.jobs(self.kernels)
        self.assertEqual([os.path.basename(j[1]) for j in jobs], ["a.S", "b.S"], "not one job a .S, in name order")
        self.assertEqual([j[2] for j in jobs], [os.path.join("objs", "host_asm_a.o"), os.path.join("objs", "host_asm_b.o")])
        for cc, _, _, flags, deps in jobs:
            self.assertEqual(cc, "cc")
            self.assertEqual(flags[-2:], ["-x", "assembler-with-cpp"], "not preprocessed as assembly")
            for f in build.CPU:
                self.assertIn(f, flags, "the build's CPU flags pick a kernel's body: %s missing" % f)
            self.assertIn(b"macros v1", deps, "gpu/asm/lsasm.h is not in the key")
            self.assertIn(b"a's declarations v1", deps, "the folder's own header is not in the key")
            self.assertNotIn(b"not a kernel", deps)

    def test_a_header_edit_changes_the_key(self):
        before = [j[4] for j in self.jobs(self.kernels)]
        (self.gpu / "asm" / "lsasm.h").write_bytes(b"/* macros v2 */\n")
        self.assertTrue(all(a != b for a, b in zip(before, [j[4] for j in self.jobs(self.kernels)])),
                        "an lsasm.h edit kept a kernel's key")

    def test_gpu_asm_itself(self):
        (self.gpu / "asm" / "hash.S").write_bytes(b"kernel hash\n")
        jobs = self.jobs(self.gpu / "asm")
        self.assertEqual([os.path.basename(j[1]) for j in jobs], ["hash.S"])
        self.assertEqual(jobs[0][4].count(b"macros v1"), 1, "gpu/asm's headers counted twice")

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
