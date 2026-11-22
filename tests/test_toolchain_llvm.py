"""Where the build finds its LLVM (third_party/a64-kit/tools/toolchain.py llvm_bin).

tools.lock's Linux compiler is llvm, an LLVM release's layout (bin/), at usr/lib/longshot/llvm; it was emsdk, with
upstream/bin, at usr/lib/longshot/emsdk. LONGSHOT_LLVM names it (builder/linux/linux_tools.py prints it). An emsdk
checkout still works through EMSDK, and a Longshot Launcher from before the rename sets EMSDK to the builder's
usr/lib/longshot/emsdk, which a new version doesn't have: the llvm beside it is taken then, so that launcher still builds
new versions.
python -I -B tests/test_toolchain_llvm.py
"""
import os
import sys
import tempfile
import unittest
from pathlib import Path
from unittest import mock

ROOT = Path(__file__).resolve().parents[1]
sys.path.insert(0, str(ROOT / "third_party" / "a64-kit" / "tools"))
import toolchain  # noqa: E402


class LlvmBin(unittest.TestCase):
    def setUp(self):
        self.dir = Path(tempfile.mkdtemp())
        self.addCleanup(__import__("shutil").rmtree, self.dir, True)
        self.lib = self.dir / "usr/lib/longshot"
        (self.lib / "llvm/bin").mkdir(parents=True)

    def bin(self, **env):
        clean = {k: v for k, v in os.environ.items() if k not in ("LONGSHOT_LLVM", "EMSDK")}
        with mock.patch.dict(os.environ, {**clean, **env}, clear=True):
            return Path(toolchain.llvm_bin())

    def test_longshot_llvm_first(self):
        emsdk = self.dir / "emsdk"
        (emsdk / "upstream/bin").mkdir(parents=True)
        self.assertEqual(self.bin(LONGSHOT_LLVM=str(self.lib / "llvm"), EMSDK=str(emsdk)), self.lib / "llvm/bin")

    def test_an_emsdk_checkout(self):
        emsdk = self.dir / "my-emsdk"
        (emsdk / "upstream/bin").mkdir(parents=True)
        self.assertEqual(self.bin(EMSDK=str(emsdk)), emsdk / "upstream/bin")

    def test_an_older_launcher_s_emsdk(self):
        # (it sets EMSDK=<lib>/emsdk, which a version with tools.lock's llvm doesn't have)
        self.assertEqual(self.bin(EMSDK=str(self.lib / "emsdk")), self.lib / "llvm/bin")

    def test_an_emsdk_that_is_there_is_kept(self):
        (self.lib / "emsdk/upstream/bin").mkdir(parents=True)
        self.assertEqual(self.bin(EMSDK=str(self.lib / "emsdk")), self.lib / "emsdk/upstream/bin")

    def test_find_uses_it(self):
        clang = self.lib / "llvm/bin" / ("clang.exe" if os.name == "nt" else "clang")
        clang.write_bytes(b"")
        clean = {k: v for k, v in os.environ.items() if k not in ("LONGSHOT_LLVM", "EMSDK", "LONGSHOT_MINGW", "RX_TARGET")}
        with mock.patch.dict(os.environ, {**clean, "LONGSHOT_LLVM": str(self.lib / "llvm")}, clear=True):
            self.assertEqual(Path(toolchain.find("clang")), clang)


if __name__ == "__main__":
    unittest.main()
