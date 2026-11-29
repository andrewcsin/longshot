"""The kernel checks' shared kit (tests/asm_kit.py) builds and reports what it says it does, without a compiler: every command
it would run is recorded instead.

- The optimized fixture runs only where the CPU runs the whole x86-64-v3 level (MOVBE and LZCNT too, not just AVX2, BMI2
  and FMA, and the OS saving the ymm registers), and a CPU probe that crashed is a failure, not "no AVX2".
- Two kernels of one name in two folders (gpu/asm/hash.S, gpu/vk/asm/hash.S) are two objects, natively and in the cross
  assembly.
- The cross assembly with clang (the build's assembler) is not skipped: a run with no clang found fails, and an explicit
  --clang is the one used. tests/test_asm_abi.py takes CXX when --cxx is not given.

python -I -B tests/test_asm_kit.py
"""
import os
from pathlib import Path
import subprocess
import sys
import tempfile
import unittest
from unittest import mock

sys.path.insert(0, str(Path(__file__).resolve().parent))
import asm_kit  # noqa: E402
import test_asm_abi  # noqa: E402


class Recorder:
    """subprocess.run's stand-in: records each command and answers with the exit status the test gives the probe"""
    def __init__(self, probe_status=0):
        self.commands, self.probe_status = [], probe_status

    def __call__(self, cmd, *args, **kwargs):
        self.commands.append([str(c) for c in cmd])
        status = self.probe_status if Path(str(cmd[0])).stem == "cpu_probe" else 0
        return subprocess.CompletedProcess(cmd, status, "", "")

    def outputs(self):
        return [c[c.index("-o") + 1] for c in self.commands if "-o" in c]


class CpuLevel(unittest.TestCase):
    def probe(self, status):
        with tempfile.TemporaryDirectory(prefix="asm-kit-") as work, \
                mock.patch.object(asm_kit.subprocess, "run", Recorder(status)):
            result = asm_kit.runs_v3("c++", work)
            text = (Path(work) / "cpu_probe.cpp").read_text(encoding="utf-8")
        return result, text

    def test_the_whole_level_and_the_os(self):
        ok, text = self.probe(0)
        self.assertTrue(ok)
        self.assertFalse(self.probe(1)[0])
        for what in ("xgetbv", "__get_cpuid_count", "0x80000001"):
            self.assertIn(what, text, "the probe does not read %s: MOVBE, LZCNT or the OS's ymm state unchecked" % what)

    def test_a_crashed_probe_is_a_failure(self):
        for status in (0xC000001D, -4, 3):   # (Windows' illegal instruction, a signal, anything but 0 and 1)
            with self.assertRaises(SystemExit, msg="exit %d taken for a CPU without the level" % status):
                self.probe(status)


class ObjectNames(unittest.TestCase):
    def test_same_stem_kernels_are_two_objects(self):
        sources = [asm_kit.ROOT / "gpu" / "asm" / "hash.S", asm_kit.ROOT / "gpu" / "vk" / "asm" / "hash.S"]
        with tempfile.TemporaryDirectory(prefix="asm-kit-") as work:
            rec = Recorder()
            with mock.patch.object(asm_kit.subprocess, "run", rec):
                asm_kit.build("c++", Path(work) / "fixture.cpp", sources, Path(work) / "fixture_sse2_native", "x86-64", [])
            objs = rec.outputs()[:-1]   # (the last -o: the executable)
            self.assertEqual(len(set(objs)), 2, "one object written twice: %s" % objs)
            link = rec.commands[-1]
            self.assertEqual([c for c in link if c.endswith(".o")], objs, "the link does not take both objects once each")
            rec = Recorder()
            with mock.patch.object(asm_kit.subprocess, "run", rec):
                asm_kit.cross_assemble("clang", sources, work)
            self.assertEqual(len(set(rec.outputs())), 8, "a cross-assembled object written twice: %s" % rec.outputs())


class Clang(unittest.TestCase):
    def run_fixture(self, clang=None, environ=None):
        rec = Recorder(probe_status=1)
        with tempfile.TemporaryDirectory(prefix="asm-kit-") as work, mock.patch.object(asm_kit.subprocess, "run", rec), \
                mock.patch.object(asm_kit.shutil, "which", lambda name: None), \
                mock.patch.dict(os.environ, environ or {}):
            asm_kit.run_fixture("g++", "f", "int main() { return 0; }\n", [asm_kit.ROOT / "gpu" / "asm" / "k.S"], work,
                                clang=clang)
        return rec

    def test_no_clang_fails(self):
        with self.assertRaises(SystemExit, msg="the cross assembly was skipped without a word"):
            self.run_fixture()

    def test_an_explicit_clang_is_used(self):
        clang = str(asm_kit.ROOT / "authored-tools" / "clang")
        cross = [c for c in self.run_fixture(clang=clang).commands if any(a.startswith("--target=") for a in c)]
        self.assertEqual(len(cross), 4)
        self.assertTrue(all(c[0] == clang for c in cross), "the cross assembly ran another clang")

    def test_the_abi_check_takes_cxx(self):
        seen = []
        with mock.patch.dict(os.environ, {"CXX": "authored-clang++"}), \
                mock.patch.object(sys, "argv", ["test_asm_abi.py"]), mock.patch.object(asm_kit, "x86_64", lambda: True), \
                mock.patch.object(test_asm_abi.asm_kit, "run_fixture", lambda cxx, *a, **k: seen.append(cxx)), \
                mock.patch.object(test_asm_abi, "frame_bound", lambda cxx, work: None):
            test_asm_abi.main()
        self.assertEqual(seen, ["authored-clang++"], "CXX was not the compiler without --cxx")


if __name__ == "__main__":
    unittest.main()
