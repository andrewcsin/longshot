"""The Linux build's sysroot (scripts/linux/deps.sh), packed as tools.lock's archive (scripts/tools.py pack and unpack):
its system libraries' aliases carried as their bytes, its one relative link kept. (The game folder's launcher and bin/
went with the old builder: longshot-builder puts the game in the folder itself; the sysroot's place is named by what it is
in the object keys, builder/crates/build-compile/src/key.rs.)

python -I -B tests/test_linux_update.py
"""
import contextlib
import importlib.util
import io
import os
import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

# (Linux only)
RUN_ALL_SKIP = {"windows": "the Linux sysroot, POSIX files and shell scripts"}

ROOT = Path(__file__).resolve().parents[1]


class SysrootTests(unittest.TestCase):
    @unittest.skipUnless(sys.platform.startswith("linux"), "the Linux sysroot copy loop")
    def test_sysroot_system_aliases_round_trip_as_library_bytes(self):
        # (the sysroot is made by deps.sh tools, then packed as tools.lock's archive: scripts/tools.py pack and unpack, the
        # builder's first start and the launcher, carry it)
        script = (ROOT / "scripts" / "linux" / "deps.sh").read_text(encoding="utf-8")
        start = script.index("for f in crt1.o ")
        loop = script[start:script.index("\n    done", start) + len("\n    done")]
        with tempfile.TemporaryDirectory(prefix="longshot-sysroot-") as tmp:
            root = Path(tmp)
            system = root / "system"
            system.mkdir()
            real = system / "libmvec.so.1"
            real.write_bytes(b"private library bytes")
            alias = system / "libmvec.so"
            alias.symlink_to(real)
            source = root / "sysroot"
            (source / "usr" / "lib" / "x86_64-linux-gnu").mkdir(parents=True)
            (source / "lib").symlink_to("usr/lib")
            env = dict(os.environ, M=str(system), S=str(source))
            subprocess.run(["bash", "-euo", "pipefail", "-c", loop], env=env, check=True)
            copied = source / "usr" / "lib" / "x86_64-linux-gnu" / alias.name
            self.assertFalse(copied.is_symlink(), "the sysroot must carry the alias's bytes, not an absolute target")
            spec = importlib.util.spec_from_file_location("tools", ROOT / "scripts" / "tools.py")
            tools = importlib.util.module_from_spec(spec)
            spec.loader.exec_module(tools)
            with contextlib.redirect_stdout(io.StringIO()):
                tools.pack(str(source), str(root / "sysroot.tar.zst"))
            # (a tool's archive holds its files at the top: tools.py's docstring, prefix "-")
            tools.unpack(str(root / "sysroot.tar.zst"), "-", str(root / "tool"))
            self.assertEqual(os.readlink(root / "tool" / "lib"), "usr/lib")   # (the one link: relative, as packed)
            self.assertEqual((root / "tool" / "lib" / "x86_64-linux-gnu" / alias.name).read_bytes(), real.read_bytes())
            self.assertEqual(os.readlink(alias), str(real))
            self.assertEqual(real.read_bytes(), b"private library bytes")


if __name__ == "__main__":
    unittest.main()
