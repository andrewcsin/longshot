#!/usr/bin/env python3
"""nx2/fsr4_linux.py and scripts/fetch.py's FSR4UP (make_game.py --build-fsr-linux): the commands the Linux FSR 4 library is
built with, what makes it be built again, what is put in the game folder, and that a library the player put there is never
replaced. No compiler, no AMD file and no network: the two tools are stood in for.

    python -I tests/test_fsr4_linux.py
"""
import importlib.util
import os
import sys
import tempfile
import types
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent


def load(name, path):
    spec = importlib.util.spec_from_file_location(name, path)
    module = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(module)
    return module


fsr4_linux = load("fsr4_linux", ROOT / "nx2" / "fsr4_linux.py")
fetch = load("longshot_fetch", ROOT / "scripts" / "fetch.py")


class Fsr4LinuxTests(unittest.TestCase):
    def setUp(self):
        self.temp = tempfile.TemporaryDirectory(prefix="longshot-fsr4-linux-")
        self.addCleanup(self.temp.cleanup)
        self.root = Path(self.temp.name)
        self.src = self.root / "src"
        self.game = self.root / "game"
        self.work = self.root / "work"
        for rel, text in (("LICENSE", "MIT"), ("THIRD_PARTY_NOTICES.md", "notices")):
            (self.src / rel).parent.mkdir(parents=True, exist_ok=True)
            (self.src / rel).write_text(text, encoding="utf-8")
        self.amd = self.root / "LICENSE-AMD-FSR-SDK.md"
        self.amd.write_text("AMD's", encoding="utf-8")
        self.ran = []

    def run_ok(self, cmd, **kw):
        """Stands in for both tools: the compile leaves its output where -o says"""
        self.ran.append(cmd)
        if "-o" in cmd:
            Path(cmd[cmd.index("-o") + 1]).write_bytes(b"\x7fELF library")
        return types.SimpleNamespace(returncode=0, stdout="", stderr="")

    def build(self, run=None):
        return fsr4_linux.build(str(self.src), "amd.dll", str(self.work), "clang++", ["--sysroot=/s"], "/vk/include",
                                python="python3", run=run or self.run_ok, say=lambda line: None)

    def test_the_table_has_every_file_the_two_commands_read(self):
        names = {name for _, _, name in fetch.FSR4UP.files}
        for cmd in (fsr4_linux.setup_cmd("python3", "", "amd.dll", "gen"),
                    fsr4_linux.compile_cmd("clang++", [], "", "gen", "/vk/include", "out.so")):
            for arg in cmd:
                if arg.replace(os.sep, "/").startswith(("tools/", "src/")):
                    self.assertIn(arg.replace(os.sep, "/"), names)
        # (setup.py's own imports and data, the headers fsr4up.cpp includes, and what goes beside the library)
        for rel in ("tools/carve.py", "tools/reflect.py", "data/model.json", "LICENSE", "THIRD_PARTY_NOTICES.md",
                    "third_party/amd-fidelityfx-api/ffx/api/include/ffx_api.h",
                    "third_party/amd-fidelityfx-api/ffx/api/include/ffx_api_types.h",
                    "third_party/amd-fidelityfx-api/ffx/api/include/vk/ffx_api_vk.h",
                    "third_party/amd-fidelityfx-api/ffx/upscalers/include/ffx_upscale.h"):
            self.assertIn(rel, names)

    def test_every_file_is_pinned_by_a_sha256_at_one_commit(self):
        self.assertRegex(fetch.FSR4UP.commit, r"^[0-9a-f]{40}$")
        self.assertTrue(fetch.FSR4UP.base.endswith("/auz466/fsr4up-vk/" + fetch.FSR4UP.commit))
        for path, digest, name in fetch.FSR4UP.files:
            self.assertRegex(digest, r"^[0-9a-f]{64}$", path)
            self.assertEqual(path, name)
        # (the DLL it is made from is the one a Windows build fetches: one pinned file for both)
        self.assertIn("amd_fidelityfx_upscaler_vk.dll", [name for _, _, name in fetch.FSR.files])
        self.assertEqual(fetch.FSR4UP.flag, "--accept-amd-license")

    def test_the_asset_step_reads_the_dll_in_an_isolated_python(self):
        cmd = fsr4_linux.setup_cmd("python3", "src", "amd.dll", "gen")
        self.assertEqual(cmd[:2], ["python3", "-I"])
        self.assertEqual(cmd[3:], ["--dll", "amd.dll", "--out", "gen"])

    def test_the_library_is_one_link_with_the_builders_target_and_its_runtime_inside(self):
        cmd = fsr4_linux.compile_cmd("clang++", ["--sysroot=/s"], "src", "gen", "/vk/include", "out.so")
        self.assertEqual(cmd[:2], ["clang++", "--sysroot=/s"])
        for flag in ("-std=c++20", "-shared", "-fPIC", "-fvisibility=hidden", "-ffp-contract=off", "-static-libstdc++",
                     "-static-libgcc", "-Wl,--no-undefined", "-Wa,-Igen"):
            self.assertIn(flag, cmd)
        self.assertEqual(cmd[-2:], ["-o", "out.so"])
        self.assertEqual(cmd[cmd.index("/vk/include") - 1], "-I")

    def test_build_runs_the_asset_step_then_the_compile(self):
        so = self.build()
        self.assertEqual(Path(so), self.work / fsr4_linux.LIBRARY)
        self.assertEqual(Path(so).read_bytes(), b"\x7fELF library")
        self.assertEqual([c[0] for c in self.ran], ["python3", "clang++"])
        self.assertFalse((self.work / (fsr4_linux.LIBRARY + ".part")).exists())

    def test_a_failed_step_says_which_and_leaves_no_library(self):
        def failing(cmd, **kw):
            return types.SimpleNamespace(returncode=1, stdout="", stderr="not the DLL this was made for")
        with self.assertRaises(RuntimeError) as e:
            self.build(run=failing)
        self.assertIn("reading AMD's shaders", str(e.exception))
        self.assertIn("not the DLL this was made for", str(e.exception))
        self.assertFalse((self.work / fsr4_linux.LIBRARY).exists())

    def test_install_puts_the_library_the_notices_and_amds_license_then_the_stamp(self):
        stamp = fsr4_linux.stamp_text("c" * 40, "d" * 64, "clang 20")
        self.assertFalse(fsr4_linux.current(str(self.game), stamp))
        dst = fsr4_linux.install(self.build(), str(self.src), str(self.amd), str(self.game), stamp)
        self.assertEqual(Path(dst), self.game / fsr4_linux.LIBRARY)
        self.assertEqual(sorted(p.name for p in self.game.iterdir()),
                         sorted([fsr4_linux.LIBRARY, fsr4_linux.NOTICES, fsr4_linux.LICENSE, fsr4_linux.STAMP, self.amd.name]))
        self.assertTrue(fsr4_linux.current(str(self.game), stamp))
        self.assertFalse(fsr4_linux.foreign(str(self.game)))

    def test_another_commit_dll_or_compiler_is_built_again(self):
        stamp = fsr4_linux.stamp_text("c" * 40, "d" * 64, "clang 20")
        fsr4_linux.install(self.build(), str(self.src), str(self.amd), str(self.game), stamp)
        for other in (fsr4_linux.stamp_text("e" * 40, "d" * 64, "clang 20"), fsr4_linux.stamp_text("c" * 40, "f" * 64, "clang 20"),
                      fsr4_linux.stamp_text("c" * 40, "d" * 64, "clang 21")):
            self.assertFalse(fsr4_linux.current(str(self.game), other))

    def test_a_library_the_player_put_there_is_theirs(self):
        self.game.mkdir()
        (self.game / fsr4_linux.LIBRARY).write_bytes(b"the player's own")
        self.assertTrue(fsr4_linux.foreign(str(self.game)))
        self.assertFalse(fsr4_linux.current(str(self.game), "anything"))


if __name__ == "__main__":
    unittest.main(argv=[sys.argv[0]])
